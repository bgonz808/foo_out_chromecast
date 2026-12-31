#include "cast_session.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <exception>
#include <format>
#include <iterator>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "cast/media_messages.h"
#include "cast_message.h"
#include "diagnostics/holdings.h"
#include "json.h"
#include "json/view.h"
#include "json/writer.h"
#include "log.h"
#include "net.h"
#include "sync.h"
#include "thread_name.h"
#include "timing/stall_rules.h"
#include "timing/start_timeline.h"
#include "tls_client.h"
#include "trace.h"

// After Winsock and Windows (net.h): network change notifications.
#include <iphlpapi.h>

namespace foc {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kNamespaceConnection = "urn:x-cast:com.google.cast.tp.connection";
constexpr std::string_view kNamespaceHeartbeat = "urn:x-cast:com.google.cast.tp.heartbeat";
constexpr std::string_view kNamespaceReceiver = "urn:x-cast:com.google.cast.receiver";
constexpr std::string_view kNamespaceMedia = "urn:x-cast:com.google.cast.media";

constexpr std::string_view kSenderId = "sender-0";
constexpr std::string_view kPlatformReceiverId = "receiver-0";

constexpr auto kConnectTimeout = 5s;
constexpr auto kHandshakeTimeout = 10s;
constexpr auto kLaunchTimeout = 20s;
constexpr auto kPingInterval = 5s;
constexpr auto kLivenessTimeout = 20s;
// Position checks: frequent while playback is settling (after a load, a pause or
// resume, or any state change the device reports), rare once it is steady.
constexpr auto kSettlingStatusPoll = 1s;
constexpr auto kSettlingWindow = 5s;
// A position report within this many seconds of the running estimate nudges it by
// kPositionBlend of the difference; a larger disagreement replaces it.
constexpr double kPositionTolerance = 0.25;
constexpr double kPositionBlend = 0.25;
constexpr auto kCloseFlushBudget = 500ms;
// A seek arrives as "stop" immediately followed by "load". Holding the stop back
// this long lets the load replace it, so the device does one thing instead of two.
constexpr auto kStopGrace = 250ms;
// After a restart of foobar2000: how long the receiver's answer on what it plays is waited for
// before the first stream is loaded instead of queued.
constexpr auto kAdoptWait = 1500ms;
// Longest a new load waits for the device to answer the previous one. While a
// user scrubs, only the newest position matters; sending every intermediate load
// makes the device work through all of them one after another.
constexpr auto kSupersedeWait = 750ms;
// Granularity of the waits during connection set-up, and the longest the event loop
// sleeps when no deadline is nearer.
constexpr DWORD kLoopTickMs = 250;
constexpr auto kMaxIdleWait = 5000ms;
// A received message's JSON tree: a media status (~1-2 KB of text) makes ~40 strings and
// lists; a larger message takes the rest from the heap.
// After losing the connection: how long to keep trying to get back, and how often.
constexpr auto kReconnectBudget = 120s;
constexpr DWORD kReconnectPauseMs = 1000;
// Only the slow housekeeping waits (heartbeat, position check) get timer slack;
// anything a seek or stop is waiting on stays exact.
constexpr auto kMinTolerantWait = 1000ms;
constexpr auto kIdleBackstop = 250ms;
constexpr auto kMaxIdleTolerance = 500ms;
constexpr DWORD kCloseTickMs = 25;
constexpr std::size_t kReceiveChunk = std::size_t{16} * 1024;
// Volume steps smaller than this are not worth a message.
constexpr double kVolumeEpsilon = 0.004;

PlayerState parse_player_state(std::string_view text) noexcept {
  if (text == "PLAYING") {
    return PlayerState::Playing;
  }
  if (text == "PAUSED") {
    return PlayerState::Paused;
  }
  if (text == "BUFFERING" || text == "LOADING") {
    return PlayerState::Buffering;
  }
  if (text == "IDLE") {
    return PlayerState::Idle;
  }
  return PlayerState::Unknown;
}

std::string_view phase_name(SessionPhase phase) noexcept {
  switch (phase) {
    case SessionPhase::Connecting:
      return "connecting";
    case SessionPhase::Launching:
      return "launching";
    case SessionPhase::Ready:
      return "ready";
    case SessionPhase::Reconnecting:
      return "reconnecting";
    case SessionPhase::Failed:
      return "failed";
  }
  return "unknown";
}

IdleReason parse_idle_reason(std::string_view text) noexcept {
  if (text == "FINISHED") {
    return IdleReason::Finished;
  }
  if (text == "CANCELLED") {
    return IdleReason::Cancelled;
  }
  if (text == "INTERRUPTED") {
    return IdleReason::Interrupted;
  }
  if (text == "ERROR") {
    return IdleReason::Error;
  }
  return IdleReason::None;
}

}  // namespace

double MediaSnapshot::position_at(std::chrono::steady_clock::time_point now) const noexcept {
  if (player_state != PlayerState::Playing || now <= position_time) {
    return position_seconds;
  }
  return position_seconds + std::chrono::duration<double>(now - position_time).count();
}

// State shared between the owner's threads and the worker.
struct CastSession::Shared {
  Mutex mutex;
  // --- desired state, written by the owner
  std::optional<LoadRequest> pending_load FOC_GUARDED_BY(mutex);
  std::optional<DisplayMetadata> pending_metadata FOC_GUARDED_BY(mutex);
  std::vector<LoadRequest> pending_enqueue FOC_GUARDED_BY(mutex);
  bool pending_unload FOC_GUARDED_BY(mutex) = false;
  bool paused FOC_GUARDED_BY(mutex) = false;
  std::optional<double> volume FOC_GUARDED_BY(mutex);
  std::optional<bool> muted FOC_GUARDED_BY(mutex);
  bool leave_running FOC_GUARDED_BY(mutex) = false;
  bool stop FOC_GUARDED_BY(mutex) = false;
  // Kept with no owner until then (keep_until); what to call once it has closed.
  std::optional<std::chrono::steady_clock::time_point> kept_until FOC_GUARDED_BY(mutex);
  std::function<void()> when_closed FOC_GUARDED_BY(mutex);
  // --- reported state, written by the worker
  bool closed FOC_GUARDED_BY(mutex) = false;  // its thread is done with the device
  SessionSnapshot snapshot FOC_GUARDED_BY(mutex);

  // Wakes the worker after a change to the desired state.
  Event wake{Event::Reset::Auto};
  // And the owner, after a change to the reported one (CastSession::wake_on_state).
  std::shared_ptr<const Event> owner_wake FOC_GUARDED_BY(mutex);
};

class CastSession::Worker {
 public:
  Worker(std::shared_ptr<Shared> shared, CastEndpoint endpoint, Options options)
      : shared_(std::move(shared)), endpoint_(std::move(endpoint)), options_(std::move(options)) {
    thread_ = std::thread([this] { run(); });
  }

  ~Worker() {
    {
      const MutexLock lock(shared_->mutex);
      shared_->stop = true;
      shared_->when_closed = nullptr;  // whoever ends it here needs no telling
    }
    shared_->wake.set();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;
  Worker(Worker&&) = delete;
  Worker& operator=(Worker&&) = delete;

 private:
  // What the owner currently wants, copied out under the lock.
  struct Desired {
    std::optional<LoadRequest> load;
    std::optional<DisplayMetadata> metadata;
    std::vector<LoadRequest> enqueue;
    bool unload = false;
    bool paused = false;
    std::optional<double> volume;
    std::optional<bool> muted;
  };

  // ------------------------------------------------------------------ lifecycle

  // Thread entry point. Nothing may escape a thread function, so every failure -
  // including an allocation failure while reporting one - ends here.
  void run() {
    name_this_thread(L"foo_out_chromecast: cast session");
    prefer_efficiency_for_this_thread();  // control messages and timeouts only
    // Told when a network interface comes, goes or changes (a VPN, another network).
    HANDLE interface_changes = nullptr;
    (void)NotifyIpInterfaceChange(AF_UNSPEC, &Worker::on_interface_change, this, FALSE, &interface_changes);
    try {
      while (true) {
        if (connect()) {
          event_loop();
        }
        if (local_.phase != SessionPhase::Reconnecting || stop_requested()) {
          break;
        }
        reset_transport();
        // A pause between attempts; a request from the owner (such as stop) cuts it short.
        (void)WaitForSingleObject(shared_->wake.get(), kReconnectPauseMs);
      }
      close_gracefully();
    } catch (const std::exception& error) {
      report_internal_error(error.what());
    } catch (...) {
      report_internal_error("unknown exception");
    }
    if (interface_changes != nullptr) {
      (void)CancelMibChangeNotify2(interface_changes);  // waits for a call under way
    }
    socket_.reset();
    std::function<void()> when_closed;
    std::optional<Clock::time_point> kept;
    {
      const MutexLock lock(shared_->mutex);
      shared_->closed = true;
      kept = shared_->kept_until;
      when_closed = std::exchange(shared_->when_closed, nullptr);
    }
    std::string_view why = "closed with its output";
    if (kept && local_.phase == SessionPhase::Failed) {
      why = "the device ended it while it was kept";
    } else if (kept) {
      why = Clock::now() >= *kept ? "its wait is over" : "let go by its keeper";
    }
    holdings::set(holdings::Part::Session, holdings::State::None, why);
    if (when_closed) {
      try {
        when_closed();
      } catch (...) {  // NOLINT(bugprone-empty-catch): nothing may escape a thread function
      }
    }
  }

  // Kept with no owner (keep_until), and until when.
  [[nodiscard]] std::optional<Clock::time_point> kept_until() const {
    const MutexLock lock(shared_->mutex);
    return shared_->kept_until;
  }

  // A kept session whose time is up stops as if its owner had asked: under the lock,
  // so that take_back() either gets it whole or is told that it is gone.
  [[nodiscard]] bool kept_is_over() const {
    const MutexLock lock(shared_->mutex);
    if (shared_->kept_until && Clock::now() >= *shared_->kept_until) {
      shared_->stop = true;
    }
    return shared_->stop;
  }

  // On a system thread: only a flag and a wake.
  static void WINAPI on_interface_change(void* context, MIB_IPINTERFACE_ROW* /*row*/,
                                         MIB_NOTIFICATION_TYPE /*type*/) {
    auto* worker = static_cast<Worker*>(context);
    worker->network_changed_.store(true);
    worker->shared_->wake.set();
  }

  // After a network change: if this computer would now reach the device from another
  // address, the connection (and the address the device fetches streams from) is
  // stale - reconnect, and rejoin. False if the connection is to be made again.
  bool check_route() {
    const std::optional<SocketAddress> now = local_address_toward(peer_address_);
    if (!now || now->url_host() == local_address_.url_host()) {
      return true;  // no route at all (the connection will tell), or nothing changed
    }
    log(LogLevel::Info, "{}: the network changed: this computer is {} toward the device now (was {})",
        endpoint_.host, now->url_host(), local_address_.url_host());
    return lost("the network changed");
  }

  // When the LOAD awaiting an answer is sent again or given up on (cast::worth_loading_again); one
  // stopped before it was answered is not sent again, its answer waited for as long as all the tries.
  [[nodiscard]] Clock::time_point answer_due() const {
    constexpr auto kAllTries =
        cast::kLoadAnswerWait * static_cast<std::chrono::seconds::rep>(cast::kMostLoadTries);
    return load_sent_ + (abandon_on_ack_ ? kAllTries : cast::kLoadAnswerWait);
  }

  // Recoveries of a failed stream in the last while (see cast::worth_recovering).
  [[nodiscard]] std::size_t recent_recoveries() const {
    const Clock::time_point now = Clock::now();
    return static_cast<std::size_t>(std::ranges::count_if(recovery_times_, [now](Clock::time_point at) {
      return at != Clock::time_point{} && now - at <= kReconnectBudget;
    }));
  }

  // The stream failed on the device after it had played (or could not be loaded again
  // after that): load it again, from this computer's address as the routes are now.
  // The device resumes where our side has got to (the stream takes the new reader).
  void recover(std::string_view why) {
    std::ranges::rotate(recovery_times_, recovery_times_.begin() + 1);
    recovery_times_.back() = Clock::now();
    const std::optional<SocketAddress> now = local_address_toward(peer_address_);
    if (now && now->url_host() != local_address_.url_host()) {
      log(LogLevel::Info, "{}: this computer is {} toward the device now (was {})", endpoint_.host,
          now->url_host(), local_address_.url_host());
      local_address_ = *now;
    }
    log(LogLevel::Info, "{}: {}; loading it again ({} of {})", endpoint_.host, why, recent_recoveries(),
        cast::kMostRecoveries);
    recovering_ = true;
    played_current_ = false;
    reload_current();
  }

  void report_internal_error(const char* what) noexcept {
    try {
      fail(SessionFailure::Error, std::string("internal error: ") + what);
    } catch (...) {
      // Out of memory while building the message. The owner sees a session that
      // never becomes ready and gives up on its own timeout.
      socket_.reset();
    }
  }

  [[nodiscard]] bool stop_requested() const {
    const MutexLock lock(shared_->mutex);
    return shared_->stop;
  }

  bool fail(SessionFailure failure, std::string message) {
    if (local_.phase != SessionPhase::Failed) {
      log(failure == SessionFailure::Interrupted ? LogLevel::Info : LogLevel::Error, "{}: {}", endpoint_.host,
          message);
      local_.phase = SessionPhase::Failed;
      local_.failure = failure;
      local_.error = std::move(message);
      publish();
    }
    return false;
  }

  // A network failure, or the device would not launch the receiver application (`launch_error`, its
  // reason). Before the session was ever up, or when the launch was refused, the start is made again
  // a few times (start_again). Once reconnecting has gone on too long, it is fatal. Otherwise it is
  // not: the device plays on from its buffer, and run() reconnects and rejoins it.
  bool lost(std::string message, std::string_view launch_error = {}) {
    const Clock::time_point now = Clock::now();
    if (kept_until()) {
      // Nobody is playing: a kept session that loses its device is not worth getting
      // back, and nothing went wrong that anyone should be told of.
      return fail(SessionFailure::Interrupted, "lost while kept (" + message + ")");
    }
    if (stop_requested() || local_.phase == SessionPhase::Failed) {
      return fail(SessionFailure::Error, std::move(message));
    }
    if (!ever_ready_ || !launch_error.empty()) {
      return start_again(std::move(message), launch_error, now);
    }
    if (!lost_at_) {
      lost_at_ = now;
      log(LogLevel::Info, "{}: connection lost ({}); reconnecting", endpoint_.host, message);
    }
    if (now - *lost_at_ > kReconnectBudget) {
      return fail(SessionFailure::Error, std::move(message));
    }
    local_.phase = SessionPhase::Reconnecting;
    publish();
    return false;
  }

  // A start the device turned down: made again on a new connection (run(), after kReconnectPauseMs)
  // while cast::worth_starting_again says so - counted from the session's own start, or from when a
  // session that had been up lost its device. Else the session fails, as it did at once before.
  bool start_again(std::string why, std::string_view launch_error, Clock::time_point now) {
    ++starts_turned_down_;
    if (!cast::worth_starting_again(starts_turned_down_, now - lost_at_.value_or(began_), launch_error)) {
      return fail(SessionFailure::Error, std::move(why));
    }
    log(LogLevel::Info, "{}: {}; trying again ({} of {})", endpoint_.host, why, starts_turned_down_ + 1,
        cast::kMostStartTries);
    local_.started_again = now;
    local_.phase = SessionPhase::Reconnecting;
    publish();
    return false;
  }

  // Drops everything tied to the old connection. What was loaded is remembered: it
  // decides, after rejoining, whether the device is still playing our stream.
  void reset_transport() {
    socket_.reset();
    tls_.reset();
    assembler_ = CastFrameAssembler{};
    out_.clear();
    out_sent_ = 0;
    transport_id_.clear();
    app_session_id_.clear();
    media_session_id_.reset();
    load_request_id_.reset();
    awaiting_ack_ = false;
    abandon_on_ack_ = false;
    deferred_load_.reset();
    stop_at_.reset();
    rejoining_ = ever_ready_;  // (never up: nothing to rejoin, the start is made again from its launch)
  }

  // The session's row (holdings.h): being set up until the receiver is ready - when it
  // connected is a note on the way, so that both waits can be read.
  static void tell_holding(SessionPhase phase) noexcept {
    switch (phase) {
      case SessionPhase::Connecting:
        holdings::set(holdings::Part::Session, holdings::State::SettingUp, "connecting");
        break;
      case SessionPhase::Launching:
        holdings::set(holdings::Part::Session, holdings::State::SettingUp, "launching the receiver");
        holdings::note(holdings::Part::Session, "connected; launching the receiver");
        break;
      case SessionPhase::Ready:
        holdings::set(holdings::Part::Session, holdings::State::InUse, "the receiver is ready");
        break;
      case SessionPhase::Reconnecting:
        holdings::set(holdings::Part::Session, holdings::State::SettingUp, "reconnecting");
        break;
      case SessionPhase::Failed:
        holdings::set(holdings::Part::Session, holdings::State::None, "failed");
        break;
    }
  }

  void publish() {
    if (traced_phase_ != local_.phase) {
      traced_phase_ = local_.phase;
      trace::session_phase(endpoint_.host, phase_name(local_.phase));
      tell_holding(local_.phase);
    }
    const MutexLock lock(shared_->mutex);
    const bool changed = shared_->snapshot.phase != local_.phase ||
                         shared_->snapshot.media.player_state != local_.media.player_state ||
                         shared_->snapshot.media.load_id != local_.media.load_id;
    shared_->snapshot = local_;
    if (changed && shared_->owner_wake != nullptr) {
      shared_->owner_wake->set();
    }
  }

  // ------------------------------------------------------------------ connecting

  // Waits for a non-blocking connect() to finish. Returns the socket error (0 = ok).
  [[nodiscard]] std::optional<int> await_connect(SOCKET socket) const {
    const std::array<HANDLE, 2> handles{socket_event_.get(), shared_->wake.get()};
    const Clock::time_point deadline = Clock::now() + kConnectTimeout;
    while (Clock::now() < deadline) {
      const DWORD signalled =
          WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, kLoopTickMs);
      if (stop_requested()) {
        return std::nullopt;
      }
      if (signalled != WAIT_OBJECT_0) {
        continue;
      }
      WSANETWORKEVENTS events{};
      if (WSAEnumNetworkEvents(socket, socket_event_.get(), &events) != 0) {
        return WSAGetLastError();
      }
      if ((static_cast<unsigned long>(events.lNetworkEvents) & static_cast<unsigned long>(FD_CONNECT)) != 0) {
        return std::span(events.iErrorCode)[FD_CONNECT_BIT];
      }
    }
    return WSAETIMEDOUT;
  }

  // Tries one address. On failure `error` describes why.
  [[nodiscard]] Socket try_connect(const SocketAddress& address, std::string& error) const {
    Socket candidate(socket(address.family(), SOCK_STREAM, IPPROTO_TCP));
    if (!candidate.valid()) {
      error = last_socket_error_text();
      return {};
    }
    // Associating the event also switches the socket to non-blocking mode.
    constexpr long kEvents = FD_CONNECT | FD_READ | FD_WRITE | FD_CLOSE;  // NOLINT(google-runtime-int)
    if (WSAEventSelect(candidate.get(), socket_event_.get(), kEvents) != 0) {
      error = last_socket_error_text();
      return {};
    }
    if (::connect(candidate.get(), address.data(), address.length()) != 0) {
      if (WSAGetLastError() != WSAEWOULDBLOCK) {
        error = last_socket_error_text();
        return {};
      }
      const std::optional<int> result = await_connect(candidate.get());
      if (!result) {
        error = "cancelled";
        return {};
      }
      if (*result != 0) {
        error = system_error_text(*result);
        return {};
      }
    }
    return candidate;
  }

  [[nodiscard]] bool connect() {
    if (!winsock_.ok() || !socket_event_.valid() || !shared_->wake.valid()) {
      return fail(SessionFailure::Error, "cannot initialise networking");
    }
    const std::vector<SocketAddress> addresses = resolve_host(endpoint_.host, endpoint_.port);
    if (addresses.empty()) {
      return fail(SessionFailure::Error, "cannot resolve the device address");
    }
    std::string error = "no address";
    for (const SocketAddress& address : addresses) {
      if (stop_requested()) {
        return false;
      }
      socket_ = try_connect(address, error);
      if (socket_.valid()) {
        break;
      }
    }
    if (!socket_.valid()) {
      return stop_requested() ? false : lost("cannot connect to the device: " + error);
    }

    const BOOL no_delay = TRUE;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): setsockopt's untyped option value
    setsockopt(socket_.get(), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&no_delay),
               sizeof(no_delay));

    // The address this machine has towards the device is the one the device can
    // reach our HTTP server on.
    int length = SocketAddress::capacity();
    if (getsockname(socket_.get(), local_address_.mutable_data(), &length) == 0) {
      local_address_.set_length(length);
    }
    length = SocketAddress::capacity();
    if (getpeername(socket_.get(), peer_address_.mutable_data(), &length) == 0) {
      peer_address_.set_length(length);
    }

    if (!tls_.start(to_wide(endpoint_.host), out_)) {
      return lost(tls_.error());
    }
    deadline_ = Clock::now() + kHandshakeTimeout;
    last_receive_ = Clock::now();
    return flush_output();
  }

  // ------------------------------------------------------------------ event loop

  void event_loop() {
    // The timer stands in for a wait timeout: unlike a timeout it carries a
    // tolerance, so Windows can merge this thread's periodic wakeups with others.
    const bool tolerant = idle_timer_.valid();
    const std::array<HANDLE, 3> handles{socket_event_.get(), shared_->wake.get(), idle_timer_.get()};
    const DWORD handle_count = tolerant ? 3 : 2;
    while (!kept_is_over()) {
      if (network_changed_.exchange(false) && !check_route()) {
        return;
      }
      if (!service_timers()) {
        return;
      }
      apply_desired();
      publish();
      if (!flush_output()) {
        return;
      }
      const std::chrono::milliseconds wait{idle_wait()};
      // Long waits are housekeeping with no precise deadline: a tenth is free slack.
      const std::chrono::milliseconds tolerance =
          wait < kMinTolerantWait ? 0ms : std::min(wait / 10, kMaxIdleTolerance);
      auto timeout = static_cast<DWORD>(wait.count());
      if (tolerant && idle_timer_.arm(wait, tolerance)) {
        timeout = static_cast<DWORD>((wait + tolerance + kIdleBackstop).count());  // backstop only
      }
      const DWORD signalled = WaitForMultipleObjects(handle_count, handles.data(), FALSE, timeout);
      if (signalled == WAIT_OBJECT_0 && !on_socket_event()) {
        return;
      }
    }
  }

  // How long the loop may sleep: until the nearest thing service_timers() would act
  // on. Socket activity and requests from the owner interrupt the wait through
  // their events, so no periodic tick is needed just to notice them.
  [[nodiscard]] Clock::duration status_poll_interval(Clock::time_point now) const {
    if (now < settling_until_) {
      return kSettlingStatusPoll;
    }
    return std::max<Clock::duration>(std::chrono::seconds(options_.steady_status_poll_seconds),
                                     kSettlingStatusPoll);
  }

  // Playback is about to change or just did: check the position often for a while.
  void watch_closely() { settling_until_ = Clock::now() + kSettlingWindow; }

  [[nodiscard]] DWORD idle_wait() const {
    const Clock::time_point now = Clock::now();
    Clock::time_point next = now + kMaxIdleWait;
    if (tls_.state() != TlsClient::State::Established) {
      next = std::min(next, deadline_);
    } else {
      next = std::min({next, last_ping_ + kPingInterval, last_receive_ + kLivenessTimeout});
      if (local_.phase == SessionPhase::Launching) {
        next = std::min(next, deadline_);
      }
      if (media_session_id_) {
        next = std::min(next, last_status_poll_ + status_poll_interval(now));
      }
      if (awaiting_ack_) {
        next = std::min(next, deferred_load_ ? load_sent_ + kSupersedeWait : answer_due());
      }
      if (stop_at_) {
        next = std::min(next, *stop_at_);
      }
      if (retry_load_at_) {
        next = std::min(next, *retry_load_at_);
      }
      if (const std::optional<Clock::time_point> kept = kept_until(); kept) {
        next = std::min(next, *kept);
      }
    }
    const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(next - now).count() + 1;
    return static_cast<DWORD>(std::clamp<std::chrono::milliseconds::rep>(wait, 1, kMaxIdleWait.count()));
  }

  [[nodiscard]] bool on_socket_event() {
    WSANETWORKEVENTS events{};
    if (WSAEnumNetworkEvents(socket_.get(), socket_event_.get(), &events) != 0) {
      return lost("socket error: " + last_socket_error_text());
    }
    const auto mask = static_cast<unsigned long>(events.lNetworkEvents);
    if ((mask & static_cast<unsigned long>(FD_READ | FD_CLOSE)) != 0 && !drain_socket()) {
      return false;
    }
    if ((mask & static_cast<unsigned long>(FD_CLOSE)) != 0) {
      return lost("the device closed the connection");
    }
    return true;
  }

  [[nodiscard]] bool drain_socket() {
    // (Made once, kept: a device sends ~5 status messages a second while it plays, and
    // 16 KB made anew for each read was a block the heap gave back each time - past its
    // small blocks' 16 KB; measured on a cast, 2026-12-03.)
    std::vector<std::byte>& chunk = receive_buffer_;
    if (chunk.size() != kReceiveChunk) {
      chunk.resize(kReceiveChunk);
    }
    while (true) {
      // The sockets API takes char*; std::byte and char may alias.
      // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
      const int received =
          recv(socket_.get(), reinterpret_cast<char*>(chunk.data()), static_cast<int>(chunk.size()), 0);
      // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
      if (received > 0) {
        if (!on_ciphertext(std::span<const std::byte>(chunk).first(static_cast<std::size_t>(received)))) {
          return false;
        }
        continue;
      }
      if (received == 0) {
        return lost("the device closed the connection");
      }
      if (WSAGetLastError() == WSAEWOULDBLOCK) {
        return true;
      }
      return lost("receive failed: " + last_socket_error_text());
    }
  }

  [[nodiscard]] bool flush_output() {
    while (out_sent_ < out_.size()) {
      const std::span<const std::byte> pending = std::span<const std::byte>(out_).subspan(out_sent_);
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API takes char*
      const int sent = send(socket_.get(), reinterpret_cast<const char*>(pending.data()),
                            static_cast<int>(pending.size()), 0);
      if (sent > 0) {
        out_sent_ += static_cast<std::size_t>(sent);
        continue;
      }
      if (WSAGetLastError() == WSAEWOULDBLOCK) {
        return true;  // FD_WRITE will wake the loop
      }
      return lost("send failed: " + last_socket_error_text());
    }
    out_.clear();
    out_sent_ = 0;
    return true;
  }

  [[nodiscard]] bool on_ciphertext(std::span<const std::byte> data) {
    const bool was_established = tls_.state() == TlsClient::State::Established;
    std::vector<std::byte>& plain = plain_;
    plain.clear();
    if (!tls_.receive(data, out_, plain)) {
      return lost(tls_.error());
    }
    if (tls_.state() == TlsClient::State::Closed) {
      return lost("the device closed the TLS session");
    }
    last_receive_ = Clock::now();
    if (!was_established && tls_.state() == TlsClient::State::Established) {
      on_tls_established();
    }

    assembler_.append(plain);
    ByteBuffer& body = body_;
    while (true) {
      const CastFrameAssembler::Result result = assembler_.next(body);
      if (result == CastFrameAssembler::Result::NeedMore) {
        return true;
      }
      if (result == CastFrameAssembler::Result::Invalid) {
        return fail(SessionFailure::Error, "protocol error: oversized message");
      }
      if (!decode_cast_message(body, received_)) {
        return fail(SessionFailure::Error, "protocol error: malformed message");
      }
      if (!handle_message(received_)) {
        return false;
      }
    }
  }

  // ------------------------------------------------------------------ sending

  // A message whose JSON is `payload` (often payload_ itself: written by a json::Writer).
  // The message and its frame are kept from send to send: their room is had once.
  void send_text(std::string_view name_space, std::string_view destination, std::string_view payload) {
    if (tls_.state() != TlsClient::State::Established) {
      return;
    }
    outgoing_.source_id = kSenderId;
    outgoing_.destination_id = destination;
    outgoing_.name_space = name_space;
    outgoing_.payload_utf8 = payload;
    if (name_space != kNamespaceHeartbeat) {
      log(LogLevel::Debug, "{} -> {} {}", endpoint_.host, destination, outgoing_.payload_utf8);
    }
    frame_.clear();
    if (!encode_cast_frame(outgoing_, frame_)) {
      log(LogLevel::Warning, "{}: dropped an oversized outgoing message", endpoint_.host);
      return;
    }
    if (!tls_.send(frame_, out_)) {
      lost(tls_.error());
    }
  }

  // The same for a message built as a tree (a load, a queue: now and then).
  void send_json(std::string_view name_space, std::string_view destination, const json::Value& payload) {
    payload_ = json::serialize(payload);
    send_text(name_space, destination, payload_);
  }

  [[nodiscard]] std::int64_t next_request_id() noexcept { return ++request_id_; }

  // {"type": type} - the heartbeat's PING and PONG every few seconds, CONNECT, CLOSE.
  void send_simple(std::string_view name_space, std::string_view destination, std::string_view type) {
    json::Writer(payload_).open().add("type", type).close();
    send_text(name_space, destination, payload_);
  }

  // {"type": type, "requestId": the next} - GET_STATUS, whenever the position is checked.
  void send_request(std::string_view name_space, std::string_view destination, std::string_view type) {
    json::Writer(payload_).open().add("type", type).add("requestId", next_request_id()).close();
    send_text(name_space, destination, payload_);
  }

  void on_tls_established() {
    log(LogLevel::Debug, "{}: TLS established", endpoint_.host);
    local_.phase = SessionPhase::Launching;
    deadline_ = Clock::now() + kLaunchTimeout;
    send_simple(kNamespaceConnection, kPlatformReceiverId, "CONNECT");
    foreign_ = options_.take_over && !ever_ready_ ? Foreign::Asking : Foreign::None;
    if (rejoining_ || foreign_ == Foreign::Asking) {
      // Ask what is running before launching anything: if our receiver application
      // is still there, it is still playing, and must only be rejoined.
      send_request(kNamespaceReceiver, kPlatformReceiverId, "GET_STATUS");
      last_ping_ = Clock::now();
      return;
    }
    send_json(kNamespaceReceiver, kPlatformReceiverId,
              json::ObjectBuilder()
                  .add("type", "LAUNCH")
                  .add("appId", options_.app_id)
                  .add("requestId", next_request_id())
                  .build());
    last_ping_ = Clock::now();
  }

  // ------------------------------------------------------------------ timers

  [[nodiscard]] bool service_timers() {
    const Clock::time_point now = Clock::now();
    if (retry_load_at_ && now >= *retry_load_at_) {
      retry_load_at_.reset();
      recover("the stream could not be loaded again yet");
    }
    if (tls_.state() != TlsClient::State::Established) {
      return now < deadline_ ? true : lost("timed out during the TLS handshake");
    }
    if (local_.phase == SessionPhase::Launching && now >= deadline_) {
      return lost("the receiver application did not start");
    }
    if (now - last_receive_ > kLivenessTimeout) {
      return lost("the device stopped responding");
    }
    const bool ping_due = now - last_ping_ >= kPingInterval;
    if (ping_due) {
      last_ping_ = now;
      send_simple(kNamespaceHeartbeat, kPlatformReceiverId, "PING");
    }
    // A position check that would fall due before the next heartbeat rides along
    // with this one, so the two share a wakeup.
    const Clock::duration poll_interval = status_poll_interval(now);
    const bool poll_due = now - last_status_poll_ >= poll_interval;
    const bool poll_with_ping = ping_due && now - last_status_poll_ >= poll_interval - kPingInterval;
    if (media_session_id_ && (poll_due || poll_with_ping)) {
      last_status_poll_ = now;
      send_media_command("GET_STATUS", false);
    }
    if (awaiting_ack_ && !deferred_load_ && now > answer_due()) {
      if (abandon_on_ack_) {
        // Stopped before the device answered: nothing to send again, and its answer (to be stopped
        // at once) waited for no longer.
        awaiting_ack_ = false;
        abandon_on_ack_ = false;
        jump_pending_ = false;
      } else if (loaded_ && cast::worth_loading_again(load_tries_)) {
        log(LogLevel::Info,
            "{}: the device has not answered the stream's load in {} s; sending it again ({} of {})",
            endpoint_.host, cast::kLoadAnswerWait.count(), load_tries_ + 1, cast::kMostLoadTries);
        const LoadRequest again = *loaded_;
        resending_load_ = true;
        send_load(again, applied_paused_.value_or(true));  // as it went (always set by a load)
        resending_load_ = false;
      } else {
        log(LogLevel::Error, "{}: the device did not acknowledge the stream", endpoint_.host);
        awaiting_ack_ = false;
        jump_pending_ = false;
        local_.media.load_failed = true;
        local_.media.load_unanswered = true;
      }
    }
    return local_.phase != SessionPhase::Failed;
  }

  // ------------------------------------------------------------------ desired state

  [[nodiscard]] Desired take_desired() {
    const MutexLock lock(shared_->mutex);
    Desired desired{.load = std::exchange(shared_->pending_load, std::nullopt),
                    .metadata = std::exchange(shared_->pending_metadata, std::nullopt),
                    .enqueue = std::exchange(shared_->pending_enqueue, {}),
                    .unload = std::exchange(shared_->pending_unload, false),
                    .paused = shared_->paused,
                    .volume = shared_->volume,
                    .muted = shared_->muted};
    return desired;
  }

  // Returns requests that cannot be acted on yet (the receiver application is still
  // starting) to the shared state, unless something newer has replaced them.
  void put_back(std::optional<LoadRequest> load, std::vector<LoadRequest> enqueue) {
    const MutexLock lock(shared_->mutex);
    if (shared_->pending_load || shared_->pending_unload) {
      return;  // a newer load or unload supersedes everything that was pending
    }
    shared_->pending_load = std::move(load);
    // Keep the original order: what was pending comes before anything added since.
    shared_->pending_enqueue.insert(shared_->pending_enqueue.begin(),
                                    std::make_move_iterator(enqueue.begin()),
                                    std::make_move_iterator(enqueue.end()));
  }

  // A load marked after_playing (the first stream after a restart of foobar2000): queued
  // behind what the device still plays, or left a plain load if it plays nothing of ours.
  // False while that is not known yet: the requests were put back.
  [[nodiscard]] bool queue_behind_foreign(Desired& desired) {
    if (!desired.load || !desired.load->after_playing) {
      return true;
    }
    if (foreign_ == Foreign::Adopting && Clock::now() < adopt_deadline_) {
      put_back(std::move(desired.load), std::move(desired.enqueue));
      return false;
    }
    if (foreign_ == Foreign::Adopting) {
      foreign_ = Foreign::None;  // (no answer in time)
    }
    desired.load->after_playing = false;
    if (foreign_ == Foreign::Playing && media_session_id_) {
      waiting_.push_back(std::move(*desired.load));
      desired.load.reset();
    }
    return true;
  }

  void apply_desired() {
    if (tls_.state() != TlsClient::State::Established || local_.phase == SessionPhase::Failed) {
      return;
    }
    Desired desired = take_desired();

    if (desired.volume &&
        (!applied_volume_ || std::fabs(*applied_volume_ - *desired.volume) >= kVolumeEpsilon)) {
      applied_volume_ = desired.volume;
      json::Writer(payload_)
          .open()
          .add("type", "SET_VOLUME")
          .open("volume")
          .add("level", *desired.volume)
          .close()
          .add("requestId", next_request_id())
          .close();
      send_text(kNamespaceReceiver, kPlatformReceiverId, payload_);
    }

    if (desired.muted && applied_muted_ != desired.muted) {
      applied_muted_ = desired.muted;
      json::Writer(payload_)
          .open()
          .add("type", "SET_VOLUME")
          .open("volume")
          .add("muted", *desired.muted)
          .close()
          .add("requestId", next_request_id())
          .close();
      send_text(kNamespaceReceiver, kPlatformReceiverId, payload_);
    }

    if (local_.phase != SessionPhase::Ready) {
      // Media commands need the receiver application; keep the request for later.
      if (desired.load || !desired.enqueue.empty()) {
        put_back(std::move(desired.load), std::move(desired.enqueue));
      }
      return;
    }
    if (!queue_behind_foreign(desired)) {
      return;
    }
    if (desired.load) {
      foreign_ = Foreign::None;
      queued_metadata_.reset();  // a load carries its own metadata
      forget_queue();
      stop_at_.reset();  // the load replaces whatever is playing; no separate stop
      if (awaiting_ack_ && !deferred_load_) {
        trace::load_deferred(endpoint_.host);
      }
      deferred_load_ = std::move(desired.load);
    } else if (desired.unload) {
      queued_metadata_.reset();
      forget_queue();
      deferred_load_.reset();
      stop_at_ = Clock::now() + kStopGrace;
      local_.media = MediaSnapshot{};  // what the device says from here on is stale
    } else if (desired.metadata) {
      queued_metadata_ = std::move(desired.metadata);
    }
    send_deferred_load(desired.paused);
    if (stop_at_ && Clock::now() >= *stop_at_) {
      stop_at_.reset();
      stop_media();
    }
    std::ranges::move(desired.enqueue, std::back_inserter(waiting_));
    send_waiting_enqueues();
    send_queued_metadata();
    if (!stop_at_) {
      // (What is about to be stopped is not told to play or pause first: a paused
      // stream told to play for the quarter second before its stop is heard.)
      apply_pause(desired.paused);
    }
  }

  // The MediaInformation object describing `request`: where the stream is and what
  // to show for it.
  [[nodiscard]] json::Value build_media(const LoadRequest& request) const {
    return cast::media_information(request, base_url(request));
  }

  // Where the device fetches this machine's streams: http://host:port.
  [[nodiscard]] std::string base_url(const LoadRequest& request) const {
    return "http://" + local_address_.url_host() + ":" + std::to_string(request.http_port);
  }

  // ------------------------------------------------------------------ queue

  void forget_queue() {
    waiting_.clear();
    upcoming_.clear();
  }

  // Appends the waiting streams to the device's queue. Each becomes a queue item
  // that the device starts by itself when the one before it ends.
  void send_waiting_enqueues() {
    if (waiting_.empty() || !media_session_id_) {
      return;  // the device has not acknowledged the first stream yet
    }
    const std::int64_t media_session = *media_session_id_;
    // How long before the end of the previous item the device may start fetching
    // this one, so that the hand-over does not have to wait for the network.
    constexpr double kPreloadSeconds = 10.0;
    for (LoadRequest& request : waiting_) {
      json::Array items;
      items.push_back(json::ObjectBuilder()
                          .add("media", build_media(request))
                          .add("autoplay", true)
                          .add("preloadTime", kPreloadSeconds)
                          .build());
      send_json(kNamespaceMedia, transport_id_,
                json::ObjectBuilder()
                    .add("type", "QUEUE_INSERT")
                    .add("mediaSessionId", media_session)
                    .add("requestId", next_request_id())
                    .add("items", json::Value(std::move(items)))
                    .build());
      log(LogLevel::Info, "{}: queued {}", endpoint_.host, request.path);
      if (foreign_ == Foreign::Playing) {
        start_timeline::queued();  // this run's first stream: its start is told from here
      }
      upcoming_.push_back(Upcoming{.request = std::move(request), .item_id = std::nullopt});
    }
    waiting_.clear();
  }

  // Learns which queue item id the device gave each stream we queued, from the item
  // list it includes in some status reports.
  void map_queue_items(json::View entry) {
    for (const json::View item : entry["items"].items()) {
      const std::optional<std::int64_t> id = item["itemId"].integer();
      json::Unescaped room;
      const std::string_view content = item["media"]["contentId"].text(room).value_or("");
      if (!id || content.empty()) {
        continue;
      }
      for (Upcoming& upcoming : upcoming_) {
        if (!upcoming.item_id && content.ends_with(upcoming.request.path)) {
          upcoming.item_id = id;
        }
      }
    }
  }

  // The device moved on to another queue item: from now on its status describes
  // that stream. Returns false if no stream of ours is waiting in the queue.
  bool on_item_changed(std::int64_t item_id) {
    if (upcoming_.empty()) {
      return false;
    }
    auto next = std::ranges::find_if(
        upcoming_, [item_id](const Upcoming& upcoming) { return upcoming.item_id == item_id; });
    if (next == upcoming_.end()) {
      next = upcoming_.begin();  // ids not learned yet: items play in queue order
    }
    log(LogLevel::Info, "{}: now playing queued stream {}", endpoint_.host, next->request.path);
    foreign_ = Foreign::None;
    trace::load(endpoint_.host, next->request.path);
    watch_closely();
    local_.media = MediaSnapshot{};
    local_.media.load_id = next->request.load_id;
    local_.media.acknowledged = true;
    loaded_ = std::move(next->request);
    played_current_ = false;
    upcoming_.erase(upcoming_.begin(), std::next(next));
    return true;
  }

  void send_load(const LoadRequest& request, bool paused) {
    const std::int64_t request_id = next_request_id();
    if (media_session_id_ && cast::play_in_queue(request, true, awaiting_ack_)) {
      // Into the playing session's queue, played at once: the device keeps its
      // player. Its reply carries this request id, as a LOAD's does.
      send_json(kNamespaceMedia, transport_id_,
                cast::queue_play_now_message(request, base_url(request), request_id, *media_session_id_));
      log(LogLevel::Info, "{}: playing in the queue {}", endpoint_.host, request.path);
      paused = false;        // it plays at once
      jump_pending_ = true;  // the item it replaces will end "interrupted": ours, not a stop
    } else {
      jump_pending_ = false;
      send_json(kNamespaceMedia, transport_id_,
                cast::load_message(request, base_url(request), request_id, app_session_id_, paused));
      log(LogLevel::Info, "{}: loading {}", endpoint_.host, request.path);
    }
    trace::load(endpoint_.host, request.path);
    start_timeline::loaded();
    holdings::note(holdings::Part::Session, "LOAD sent");
    last_noted_state_.clear();
    // What the device says of its TV, with every start - and that it says nothing, if
    // so: whether a TV was on is then not known from here, and a run cannot claim it.
    const auto said = [](const std::optional<bool>& value) -> std::string_view {
      if (!value) {
        return "not said";
      }
      return *value ? "yes" : "no";
    };
    start_timeline::note(
        std::format("TV: active input: {}; standing by: {}", said(active_input_), said(standing_by_)));
    if (request.live) {
      start_timeline::note("loaded as a live stream (streamType LIVE)");
    }
    watch_closely();
    loaded_ = request;
    played_current_ = false;
    current_item_id_.reset();

    // From here on, status for any earlier media session is stale.
    load_request_id_ = request_id;
    load_tries_ = resending_load_ ? load_tries_ + 1 : 1;
    media_session_id_.reset();
    awaiting_ack_ = true;
    abandon_on_ack_ = false;
    load_sent_ = Clock::now();
    applied_paused_ = paused;
    local_.media = MediaSnapshot{};
    local_.media.load_id = request.load_id;
    local_.media.position_time = load_sent_;
  }

  // Replaces the metadata of the playing queue item in place. A plain load is a
  // queue of one item, and QUEUE_UPDATE takes "queue items to be updated"; whether a
  // given receiver applies new media information to the item it is playing is up to
  // that receiver, so this is a request, not a guarantee.
  void send_queued_metadata() {
    if (!queued_metadata_ || !media_session_id_ || !current_item_id_ || !loaded_) {
      return;  // not possible yet; retried as status arrives
    }
    LoadRequest& loaded = *loaded_;
    loaded.title = std::move(queued_metadata_->title);
    loaded.artist = std::move(queued_metadata_->artist);
    loaded.album = std::move(queued_metadata_->album);
    loaded.image_path = std::move(queued_metadata_->image_path);
    queued_metadata_.reset();

    json::Array items;
    items.push_back(
        json::ObjectBuilder().add("itemId", *current_item_id_).add("media", build_media(loaded)).build());
    send_json(kNamespaceMedia, transport_id_,
              json::ObjectBuilder()
                  .add("type", "QUEUE_UPDATE")
                  .add("mediaSessionId", *media_session_id_)
                  .add("requestId", next_request_id())
                  .add("items", json::Value(std::move(items)))
                  .build());
    log(LogLevel::Info, "{}: updating on-screen metadata to \"{}\"", endpoint_.host, loaded.title);
  }

  // A command for our media session (`noted`: in the record - a status poll is not).
  void send_media_command(std::string_view type, bool noted = true) {
    if (!media_session_id_) {
      return;
    }
    json::Writer(payload_)
        .open()
        .add("type", type)
        .add("mediaSessionId", *media_session_id_)
        .add("requestId", next_request_id())
        .close();
    send_text(kNamespaceMedia, transport_id_, payload_);
    if (noted) {
      // In the record (holdings.h): what the device was told, and when - a stop, a pause,
      // a play are few, and a wrong one (a play before a stop) is heard.
      holdings::note(holdings::Part::Session, std::format("{} sent", type));
    }
  }

  // Sends the newest requested load, unless the device is still working on the
  // previous one (bounded by kSupersedeWait, in case that answer never comes).
  void send_deferred_load(bool paused) {
    if (!deferred_load_) {
      return;
    }
    if (awaiting_ack_ && Clock::now() - load_sent_ < kSupersedeWait) {
      return;
    }
    const LoadRequest request = std::move(*deferred_load_);
    deferred_load_.reset();
    send_load(request, paused);
  }

  void stop_media() {
    if (awaiting_ack_) {
      // The device has not told us the media session id yet; stop it as soon as it does.
      abandon_on_ack_ = true;
    } else {
      send_media_command("STOP");
      media_session_id_.reset();
    }
    local_.media = MediaSnapshot{};
  }

  void apply_pause(bool paused) {
    if (!media_session_id_ || applied_paused_ == paused) {
      return;
    }
    applied_paused_ = paused;
    send_media_command(paused ? "PAUSE" : "PLAY");
    watch_closely();
  }

  // ------------------------------------------------------------------ receiving

  [[nodiscard]] bool handle_message(const CastMessage& message) {
    if (message.binary) {
      return true;
    }
    // The message read in place (json/view.h): the device's statuses come several a second,
    // and of each a few fields are read - no tree is made (a tree of ~40 strings in an arena
    // on the stack until 0.0.100; on the heap, ~230 allocations a second of a cast's ~280
    // before 0.0.96), nothing is allocated. Text that is not JSON reads as absent.
    const json::View payload = json::View::of(message.payload_utf8);
    if (!payload.whole()) {
      return true;  // not JSON: nothing we understand, harmless
    }
    json::Unescaped type_room;
    const std::string_view type = payload["type"].text(type_room).value_or("");
    if (type.empty()) {
      return true;  // not JSON, or no type: nothing we understand, harmless
    }
    if (message.name_space == kNamespaceHeartbeat) {
      if (type == "PING") {
        send_simple(kNamespaceHeartbeat, message.source_id, "PONG");
      }
      return true;
    }
    log(LogLevel::Debug, "{} <- {} {}", endpoint_.host, message.source_id, message.payload_utf8);

    if (message.name_space == kNamespaceConnection) {
      return type != "CLOSE" || on_close(message.source_id);
    }
    if (message.name_space == kNamespaceReceiver) {
      return on_receiver_message(type, payload);
    }
    if (message.name_space == kNamespaceMedia && message.source_id == transport_id_) {
      on_media_message(type, payload);
    }
    return true;
  }

  [[nodiscard]] bool on_close(std::string_view source) {
    if (source == kPlatformReceiverId) {
      return lost("the device closed the session");
    }
    if (!transport_id_.empty() && source == transport_id_) {
      return fail(SessionFailure::Interrupted, "the receiver application was closed");
    }
    return true;
  }

  [[nodiscard]] bool on_receiver_message(std::string_view type, json::View payload) {
    if (type == "LAUNCH_ERROR") {
      json::Unescaped room;
      const std::string reason(payload["reason"].text(room).value_or("unknown"));
      return lost("the device could not start the receiver application (" + reason + ")", reason);
    }
    if (type != "RECEIVER_STATUS") {
      return true;
    }
    const json::View status = payload["status"];
    if (status.absent()) {
      return true;
    }
    if (const json::View volume = status["volume"]; !volume.absent()) {
      local_.volume_level = volume["level"].number();
      local_.volume_muted = volume["muted"].boolean();
    }
    // Whether the device is what its TV shows (it says so, if the TV tells it: HDMI-CEC).
    // A cast can make a TV switch to it; the start's notes say when that happened.
    if (const std::optional<bool> active = status["isActiveInput"].boolean();
        active && active != active_input_) {
      active_input_ = active;
      log(LogLevel::Info, "{}: the device is {} its TV's active input", endpoint_.host,
          *active ? "now" : "not");
      start_timeline::note(*active ? "TV: switched to the device (it is the active input now)"
                                   : "TV: the device is not its active input");
    }

    if (const std::optional<bool> standing_by = status["isStandBy"].boolean(); standing_by) {
      standing_by_ = standing_by;
    }

    std::optional<json::View> ours;
    for (const json::View application : status["applications"].items()) {
      if (application["appId"].is(options_.app_id)) {
        ours = application;
        break;
      }
    }
    return on_receiver_application(ours);
  }

  // `application` is our receiver application's status entry, or none if the device is
  // not running it.
  [[nodiscard]] bool on_receiver_application(const std::optional<json::View>& application) {
    if (!application) {
      if (local_.phase == SessionPhase::Ready) {
        return fail(SessionFailure::Interrupted, "another application took over the device");
      }
      if (foreign_ == Foreign::Asking) {
        foreign_ = Foreign::None;
        log(LogLevel::Info, "{}: the receiver application is no longer running; starting it", endpoint_.host);
        launch();
      }
      if (rejoining_) {
        // The receiver application went away while we were disconnected. Start it
        // again and load the stream again.
        rejoining_ = false;
        log(LogLevel::Info, "{}: the receiver application is gone; starting it again", endpoint_.host);
        launch();
        reload_current();
      }
      return true;  // still launching
    }
    json::Unescaped transport_room;
    const std::string_view transport = (*application)["transportId"].text(transport_room).value_or("");
    if (transport.empty()) {
      return true;
    }
    if (local_.phase == SessionPhase::Ready) {
      return transport == transport_id_
                 ? true
                 : fail(SessionFailure::Interrupted, "the receiver application was restarted");
    }
    transport_id_ = transport;
    json::Unescaped session_room;
    app_session_id_ = (*application)["sessionId"].text(session_room).value_or("");
    send_simple(kNamespaceConnection, transport_id_, "CONNECT");
    local_.phase = SessionPhase::Ready;
    ever_ready_ = true;
    starts_turned_down_ = 0;
    if (rejoining_) {
      rejoining_ = false;
      adopt_on_status_ = true;
      log(LogLevel::Info, "{}: reconnected after {} s; rejoining playback", endpoint_.host,
          lost_at_ ? std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - *lost_at_).count() : 0);
      send_request(kNamespaceMedia, transport_id_, "GET_STATUS");
    } else if (foreign_ == Foreign::Asking) {
      foreign_ = Foreign::Adopting;
      adopt_deadline_ = Clock::now() + kAdoptWait;
      log(LogLevel::Info, "{}: the receiver application is still running; checking what it is playing",
          endpoint_.host);
      send_request(kNamespaceMedia, transport_id_, "GET_STATUS");
    } else {
      log(LogLevel::Info, "{}: receiver application ready", endpoint_.host);
    }
    lost_at_.reset();
    return true;
  }

  void on_media_message(std::string_view type, json::View payload) {
    if (type == "MEDIA_STATUS") {
      on_media_status(payload);
      return;
    }
    const bool about_current_load = awaiting_ack_ && payload["requestId"].integer() == load_request_id_;
    if (type == "LOAD_FAILED" && about_current_load) {
      awaiting_ack_ = false;
      if (deferred_load_) {
        // Expected while scrubbing: that stream was withdrawn before the device
        // got to it. The newer load goes out next.
        return;
      }
      if (recovering_ && recent_recoveries() < cast::kMostRecoveries) {
        // The network may still be settling (a VPN coming or going): again shortly.
        constexpr std::chrono::seconds kRetryAfter{2};
        log(LogLevel::Info, "{}: the device could not load the stream yet; again in {} s", endpoint_.host,
            kRetryAfter.count());
        retry_load_at_ = Clock::now() + kRetryAfter;
        return;
      }
      log(LogLevel::Error, "{}: the device could not load the stream", endpoint_.host);
      local_.media.load_failed = true;
    }
    // LOAD_CANCELLED means a newer LOAD superseded this one: expected, nothing to do.
  }

  void on_media_status(json::View payload) {
    const json::View entries = payload["status"];
    if (entries.kind() != json::View::Kind::Array) {
      return;
    }
    if (foreign_ == Foreign::Adopting && !awaiting_ack_) {
      adopt_foreign(entries);
      return;  // (what it plays is not a stream of this run: its state is not told)
    }
    const bool reply_to_load = awaiting_ack_ && payload["requestId"].integer() == load_request_id_;
    for (const json::View entry : entries.items()) {
      const std::optional<std::int64_t> id = entry["mediaSessionId"].integer();
      if (!id) {
        continue;
      }
      if (awaiting_ack_) {
        // Only the device's direct reply to our LOAD identifies its media session.
        // Guessing from "a session newer than any seen before" is wrong while the
        // user scrubs: an earlier, already withdrawn load can still produce a new
        // session, and its failure would be blamed on the current stream.
        if (!reply_to_load) {
          continue;
        }
        awaiting_ack_ = false;
        media_session_id_ = id;
        if (abandon_on_ack_) {
          abandon_on_ack_ = false;
          send_media_command("STOP");
          media_session_id_.reset();
          continue;
        }
        local_.media.acknowledged = true;
      } else if (adopt_on_status_) {
        // After rejoining: the media session playing the stream we loaded is ours.
        if (!is_loaded_stream(entry)) {
          continue;
        }
        adopt_on_status_ = false;
        media_session_id_ = id;
        local_.media.acknowledged = true;
        log(LogLevel::Info, "{}: playback carried on while disconnected", endpoint_.host);
      } else if (media_session_id_ != id) {
        continue;  // some other (older) media session
      }
      update_media(entry);
    }
    if (adopt_on_status_) {
      // The device is no longer playing our stream: load it again.
      adopt_on_status_ = false;
      log(LogLevel::Info, "{}: playback did not survive the disconnection; loading the stream again",
          endpoint_.host);
      reload_current();
    }
  }

  // After a restart of foobar2000 (Options::take_over): the media session the receiver
  // application still plays, if any, is taken as the one to queue behind.
  void adopt_foreign(json::View entries) {
    foreign_ = Foreign::None;
    for (const json::View entry : entries.items()) {
      const std::optional<std::int64_t> id = entry["mediaSessionId"].integer();
      if (!id || entry["playerState"].is("IDLE")) {
        continue;
      }
      media_session_id_ = id;
      current_item_id_ = entry["currentItemId"].integer();
      foreign_ = Foreign::Playing;
      log(LogLevel::Info, "{}: the device is still playing the stream from before the restart",
          endpoint_.host);
      return;
    }
    log(LogLevel::Info, "{}: the device is no longer playing the stream from before the restart",
        endpoint_.host);
  }

  // Still the stream from before the restart: not this run's, and nothing of it is told -
  // but its end without moving on means the queued stream must be loaded.
  void foreign_status(json::View entry) {
    if (entry["playerState"].is("IDLE")) {
      media_session_id_.reset();
      load_instead_of_queue();
    }
  }

  // What the device played from before the restart ended without moving on to the stream
  // queued behind it (an error, or the queue was dropped): that stream is loaded instead.
  void load_instead_of_queue() {
    if (foreign_ != Foreign::Playing) {
      return;
    }
    foreign_ = Foreign::None;
    if (upcoming_.empty()) {
      return;
    }
    LoadRequest next = std::move(upcoming_.front().request);
    forget_queue();
    log(LogLevel::Info, "{}: the device did not move on to the queued stream; loading {}", endpoint_.host,
        next.path);
    local_.media = MediaSnapshot{};
    deferred_load_ = std::move(next);
  }

  [[nodiscard]] bool is_loaded_stream(json::View entry) const {
    json::Unescaped room;
    const std::optional<std::string_view> content = entry["media"]["contentId"].text(room);
    return loaded_ && content && content->ends_with(loaded_->path);
  }

  // Makes the stream that was loaded pending again, as if just requested.
  void reload_current() {
    if (!loaded_) {
      return;
    }
    local_.media = MediaSnapshot{};
    put_back(std::move(loaded_), {});
    loaded_.reset();
  }

  void launch() {
    send_json(kNamespaceReceiver, kPlatformReceiverId,
              json::ObjectBuilder()
                  .add("type", "LAUNCH")
                  .add("appId", options_.app_id)
                  .add("requestId", next_request_id())
                  .build());
  }

  void update_media(json::View entry) {
    map_queue_items(entry);

    // End of one queue item with another one lined up: the device reports the old
    // item as finished and names the item it is loading. That is a hand-over inside
    // the same media session, not the end of playback.
    const std::optional<std::int64_t> loading = entry["loadingItemId"].integer();
    if (loading && loading != current_item_id_ && on_item_changed(*loading)) {
      current_item_id_ = loading;
      local_.media.player_state = PlayerState::Buffering;
      local_.media.position_time = Clock::now();
      return;
    }

    const std::optional<std::int64_t> item = entry["currentItemId"].integer();
    if (item && current_item_id_ && *item != *current_item_id_) {
      (void)on_item_changed(*item);
    }
    if (item) {
      current_item_id_ = item;
    }
    if (foreign_ == Foreign::Playing) {
      foreign_status(entry);
      return;
    }

    MediaSnapshot& media = local_.media;
    json::Unescaped state_room;
    const std::string_view state_text = entry["playerState"].text(state_room).value_or("");
    const PlayerState previous_state = media.player_state;
    const PlayerState reported = parse_player_state(state_text);
    json::Unescaped idle_room;
    const IdleReason idle = parse_idle_reason(entry["idleReason"].text(idle_room).value_or(""));
    if (cast::ended_by_our_jump(jump_pending_, reported, idle)) {
      // The item our play-now insert replaces has ended: the new one is on its way.
      log(LogLevel::Info, "{}: the queued stream takes over", endpoint_.host);
      media.player_state = PlayerState::Buffering;
      media.idle_reason = IdleReason::None;
      media.position_time = Clock::now();
      return;
    }
    if (reported == PlayerState::Playing) {
      jump_pending_ = false;  // the new item plays: an "interrupted" from now on is real
      played_current_ = true;
      recovering_ = false;
    }
    if (cast::worth_recovering(played_current_, reported, idle, recent_recoveries())) {
      recover("the stream failed on the device while playing (the network changed or dropped?)");
      return;
    }
    media.player_state = reported;
    if (media.player_state != previous_state) {
      watch_closely();
    }
    media.idle_reason = idle;
    // Each report is good to a few tens of milliseconds only (network timing, the
    // device's rounding). During steady playback, taking it at face value would
    // jerk the position on every report; move a fraction of the way instead, and
    // re-anchor outright only on a real disagreement or a change of state.
    const Clock::time_point now = Clock::now();
    const std::optional<double> position = entry["currentTime"].number();
    const double expected = media.position_at(now);
    const bool steady = previous_state == PlayerState::Playing && media.player_state == PlayerState::Playing;
    if (steady && (!position || std::fabs(*position - expected) < kPositionTolerance)) {
      media.position_seconds = expected + ((position.value_or(expected) - expected) * kPositionBlend);
    } else if (position) {
      media.position_seconds = *position;
    }
    media.position_time = now;
    trace::media_status(endpoint_.host, state_text, position.value_or(media.position_seconds));
    // (The start's notes: a state said again with nothing changed is not noted again.)
    // (Made only while a start is being noted: every status made it, 3-6 a second.)
    if (start_timeline::noting()) {
      if (std::string said =
              std::format("device: {} at {:.2f} s", state_text, position.value_or(media.position_seconds));
          said != last_noted_state_) {
        start_timeline::note(said);
        last_noted_state_ = std::move(said);
      }
    }
    if (media.player_state == PlayerState::Playing) {
      start_timeline::playing(position);
    } else if (media.player_state == PlayerState::Buffering && previous_state == PlayerState::Playing) {
      start_timeline::stalled();
    }
    media.stalls = stall_rules::noted(
        media.stalls, previous_state == PlayerState::Playing, media.player_state == PlayerState::Buffering,
        media.player_state == PlayerState::Playing || media.player_state == PlayerState::Paused,
        media.position_seconds, now);
    media.duration_seconds = entry["media"]["duration"].number().value_or(media.duration_seconds);
    if (media.player_state == PlayerState::Idle && media.idle_reason != IdleReason::None) {
      // Terminal: the device has discarded this media session.
      media_session_id_.reset();
      load_instead_of_queue();
    }
  }

  // ------------------------------------------------------------------ closing

  void close_gracefully() {
    if (!socket_.valid() || local_.phase == SessionPhase::Failed ||
        tls_.state() != TlsClient::State::Established) {
      return;
    }
    bool leave_running = false;
    {
      const MutexLock lock(shared_->mutex);
      leave_running = shared_->leave_running;
    }
    if (local_.phase == SessionPhase::Ready && leave_running) {
      // Disconnect only: the device goes on playing what it holds.
      log(LogLevel::Info, "{}: leaving the device playing", endpoint_.host);
      send_simple(kNamespaceConnection, transport_id_, "CLOSE");
    } else if (local_.phase == SessionPhase::Ready) {
      send_media_command("STOP");
      if (options_.stop_app_on_close && !app_session_id_.empty()) {
        send_json(kNamespaceReceiver, kPlatformReceiverId,
                  json::ObjectBuilder()
                      .add("type", "STOP")
                      .add("sessionId", app_session_id_)
                      .add("requestId", next_request_id())
                      .build());
      }
      send_simple(kNamespaceConnection, transport_id_, "CLOSE");
    }
    send_simple(kNamespaceConnection, kPlatformReceiverId, "CLOSE");

    // Give the goodbye a moment to leave; never hang shutdown on a dead peer.
    const Clock::time_point deadline = Clock::now() + kCloseFlushBudget;
    while (flush_output() && !out_.empty() && Clock::now() < deadline) {
      WaitForSingleObject(socket_event_.get(), kCloseTickMs);
    }
    shutdown(socket_.get(), SD_SEND);
  }

  // ------------------------------------------------------------------ data

  std::shared_ptr<Shared> shared_;
  const CastEndpoint endpoint_;
  const Options options_;

  // Everything below is confined to the worker thread.
  WinsockSession winsock_;
  Event socket_event_{Event::Reset::Auto};
  Socket socket_;
  SocketAddress local_address_;
  SocketAddress peer_address_;  // the device, as connected to
  TlsClient tls_;
  CastFrameAssembler assembler_;
  ByteBuffer out_;  // ciphertext waiting for the socket
  // The receiving side's room, kept (as large as the largest message, let go with the
  // session): the plaintext of a read, a frame, a message decoded.
  std::vector<std::byte> plain_;
  ByteBuffer body_;
  CastMessage received_;
  // The sending side's, kept the same way: a message's JSON (json::Writer writes into it),
  // the message, its frame.
  std::string payload_;
  CastMessage outgoing_;
  ByteBuffer frame_;
  std::vector<std::byte> receive_buffer_;  // what recv() fills (drain_socket)
  std::size_t out_sent_ = 0;

  SessionSnapshot local_;
  std::optional<SessionPhase> traced_phase_;
  std::int64_t request_id_ = 0;
  std::string transport_id_;
  std::string app_session_id_;

  std::optional<std::int64_t> media_session_id_;
  // Queue item the device is playing, and the request that produced it.
  std::optional<std::int64_t> current_item_id_;
  std::optional<LoadRequest> loaded_;
  std::optional<DisplayMetadata> queued_metadata_;
  // The newest load requested while the device was still answering an earlier one.
  std::optional<LoadRequest> deferred_load_;
  // When to stop the current media, unless a load arrives first.
  std::optional<Clock::time_point> stop_at_;
  // When the connection was lost, while reconnecting.
  std::optional<Clock::time_point> lost_at_;
  // Starts turned down since the receiver was last ready (start_again), and when this session began.
  std::size_t starts_turned_down_ = 0;
  Clock::time_point began_ = Clock::now();
  // When the last few failed streams were loaded again (see recover), oldest first.
  std::array<Clock::time_point, cast::kMostRecoveries> recovery_times_{};
  std::size_t load_tries_ = 0;   // LOADs sent for the stream awaiting an answer (cast::worth_loading_again)
  bool resending_load_ = false;  // the LOAD being sent is the same one again
  std::optional<Clock::time_point> retry_load_at_;  // a recovery's load failed: again then
  // Streams to append to the device's queue once it has a media session, and those
  // already appended that it has not started playing yet.
  struct Upcoming {
    LoadRequest request;
    std::optional<std::int64_t> item_id;
  };
  std::vector<LoadRequest> waiting_;
  std::vector<Upcoming> upcoming_;
  std::optional<std::int64_t> load_request_id_;
  bool awaiting_ack_ = false;
  bool abandon_on_ack_ = false;
  bool jump_pending_ = false;  // a play-now queue insert of ours, until its item plays
  // Reconnection: whether the session has ever been up, and where rejoining has got to.
  bool ever_ready_ = false;
  bool rejoining_ = false;
  bool adopt_on_status_ = false;
  // After a restart of foobar2000 (Options::take_over): asking the receiver first; then
  // waiting for what it plays (until adopt_deadline_); then, if it plays, queueing behind it.
  enum class Foreign : std::uint8_t { None, Asking, Adopting, Playing };
  Foreign foreign_ = Foreign::None;
  bool played_current_ = false;               // the loaded stream has played
  std::optional<bool> active_input_;          // the device is what its TV shows, as it last said
  std::optional<bool> standing_by_;           // the device is standing by (its TV off), as it last said
  std::string last_noted_state_;              // (the start's notes: see on_media_status)
  bool recovering_ = false;                   // it is being loaded again after it failed
  std::atomic<bool> network_changed_{false};  // set by on_interface_change
  std::optional<bool> applied_paused_;
  std::optional<bool> applied_muted_;
  std::optional<double> applied_volume_;

  Clock::time_point deadline_;  // handshake, then launch
  Clock::time_point adopt_deadline_;
  Clock::time_point last_receive_;
  Clock::time_point last_ping_;
  Clock::time_point last_status_poll_;
  Clock::time_point settling_until_;
  CoalescingTimer idle_timer_;
  Clock::time_point load_sent_;

  // Declared last: the thread must start after, and stop before, everything above.
  std::thread thread_;
};

CastSession::CastSession(CastEndpoint endpoint) : CastSession(std::move(endpoint), Options{}) {}

CastSession::CastSession(CastEndpoint endpoint, const Options& options)
    : shared_(std::make_shared<Shared>()),
      worker_(std::make_unique<Worker>(shared_, std::move(endpoint), options)) {}

CastSession::~CastSession() = default;

void CastSession::load(LoadRequest request) {
  {
    const MutexLock lock(shared_->mutex);
    shared_->pending_load = std::move(request);
    shared_->pending_enqueue.clear();  // a new load replaces the whole queue
    shared_->pending_unload = false;
  }
  shared_->wake.set();
}

void CastSession::enqueue(LoadRequest request) {
  {
    const MutexLock lock(shared_->mutex);
    shared_->pending_enqueue.push_back(std::move(request));
  }
  shared_->wake.set();
}

void CastSession::update_metadata(DisplayMetadata metadata) {
  {
    const MutexLock lock(shared_->mutex);
    shared_->pending_metadata = std::move(metadata);
  }
  shared_->wake.set();
}

void CastSession::unload() {
  {
    const MutexLock lock(shared_->mutex);
    shared_->pending_load.reset();
    shared_->pending_enqueue.clear();
    shared_->pending_unload = true;
  }
  shared_->wake.set();
}

void CastSession::wake_on_state(std::shared_ptr<const Event> event) {
  const MutexLock lock(shared_->mutex);
  shared_->owner_wake = std::move(event);
}

void CastSession::set_paused(bool paused) {
  {
    const MutexLock lock(shared_->mutex);
    shared_->paused = paused;
  }
  shared_->wake.set();
}

void CastSession::leave_running() {
  const MutexLock lock(shared_->mutex);
  shared_->leave_running = true;
}

bool CastSession::keep_until(std::chrono::steady_clock::time_point until, std::function<void()> when_closed) {
  {
    const MutexLock lock(shared_->mutex);
    if (shared_->stop || shared_->closed || shared_->snapshot.phase != SessionPhase::Ready) {
      return false;
    }
    if (!shared_->kept_until) {
      // Nothing of the owner that went stays wanted: what played is stopped. (Not again
      // when only the time changes: the wait was changed on the page.) Paused stays as
      // it was until the next owner: unpaused here, a paused device would be told to
      // play for the quarter second before its stop - heard.
      shared_->pending_load.reset();
      shared_->pending_enqueue.clear();
      shared_->pending_metadata.reset();
      shared_->pending_unload = true;
    }
    shared_->kept_until = until;
    if (when_closed) {
      shared_->when_closed = std::move(when_closed);
    }
  }
  holdings::set(holdings::Part::Session, holdings::State::Kept, "playback stopped: kept for the next start",
                until);
  shared_->wake.set();
  return true;
}

bool CastSession::take_back() {
  {
    const MutexLock lock(shared_->mutex);
    if (shared_->stop || shared_->closed || shared_->snapshot.phase != SessionPhase::Ready) {
      return false;
    }
    shared_->kept_until.reset();
    shared_->when_closed = nullptr;
    // As a new session is: not paused. (What played was stopped when it was kept; if
    // that stop has not gone yet, it still goes, before the load that comes now.)
    shared_->paused = false;
  }
  holdings::set(holdings::Part::Session, holdings::State::InUse, "kept from before the stop");
  shared_->wake.set();
  return true;
}

bool CastSession::closed() const {
  const MutexLock lock(shared_->mutex);
  return shared_->closed;
}

void CastSession::set_muted(bool muted) {
  {
    const MutexLock lock(shared_->mutex);
    shared_->muted = muted;
  }
  shared_->wake.set();
}

void CastSession::set_volume(double level) {
  {
    const MutexLock lock(shared_->mutex);
    shared_->volume = std::clamp(level, 0.0, 1.0);
  }
  shared_->wake.set();
}

MediaSnapshot CastSession::media() const {
  const MutexLock lock(shared_->mutex);
  return shared_->snapshot.media;
}

SessionSnapshot CastSession::snapshot() const {
  const MutexLock lock(shared_->mutex);
  return shared_->snapshot;
}

}  // namespace foc
