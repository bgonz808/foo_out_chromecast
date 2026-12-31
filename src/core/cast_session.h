// One control connection to one Cast device.
//
// A session owns a worker thread that connects (TCP + TLS), launches the Default
// Media Receiver application and then keeps the device in the state its owner asks
// for. The public methods never block and never touch the network: they record the
// *desired* state (what to play, paused or not, volume) and wake the worker, which
// reconciles. Because only the latest desire matters, a burst of calls - seeking
// repeatedly, dragging the volume slider - collapses into at most one message each.
//
// What the device reports back is published as an immutable snapshot.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "cast_message.h"
#include "net.h"
#include "timing/stall_rules.h"

namespace foc {

// Google's stock player application; plays any URL the device can decode.
inline constexpr std::string_view kDefaultMediaReceiverAppId = "CC1AD845";

struct CastEndpoint {
  // Numeric address or host name.
  std::string host;
  std::uint16_t port = kDefaultCastPort;
};

enum class SessionPhase : std::uint8_t {
  Connecting,  // TCP connect / TLS handshake in progress
  Launching,   // waiting for the receiver application to start
  Ready,       // receiver application is running and accepts media commands
  // The connection was lost after the session had been up. The device keeps playing
  // what it holds; the session is reconnecting and will rejoin it. (Or the device turned
  // down a start, and it is made again: cast::worth_starting_again.)
  Reconnecting,
  Failed  // terminal; see SessionSnapshot::error
};

// Why a session failed.
enum class SessionFailure : std::uint8_t {
  None,
  Error,       // network/protocol problem
  Interrupted  // someone else took over the device (cast something else, stopped the app)
};

enum class PlayerState : std::uint8_t { Unknown, Idle, Buffering, Playing, Paused };
enum class IdleReason : std::uint8_t { None, Finished, Cancelled, Interrupted, Error };

struct MediaSnapshot {
  // LoadRequest::load_id this status belongs to; 0 when nothing is loaded.
  std::uint64_t load_id = 0;
  // The device has acknowledged the load and reported at least one status for it.
  bool acknowledged = false;
  // The device rejected the load.
  bool load_failed = false;
  // With load_failed: it never answered the load, sent cast::kMostLoadTries times.
  bool load_unanswered = false;
  PlayerState player_state = PlayerState::Unknown;
  IdleReason idle_reason = IdleReason::None;
  // Playback position as last reported, and when that report arrived.
  double position_seconds = 0.0;
  std::chrono::steady_clock::time_point position_time;
  // Length of the stream as the device knows it; 0 while unknown (a live stream has
  // no length until it has ended on our side).
  double duration_seconds = 0.0;
  // Its stops to buffer while playing, counted as its word arrives (stall_rules::noted).
  stall_rules::Stalls stalls;

  // Position now: extrapolates from the last report while the device is playing.
  [[nodiscard]] double position_at(std::chrono::steady_clock::time_point now) const noexcept;
};

struct SessionSnapshot {
  SessionPhase phase = SessionPhase::Connecting;
  SessionFailure failure = SessionFailure::None;
  std::string error;
  MediaSnapshot media;
  // When a start the device turned down was last made again (cast::worth_starting_again).
  std::optional<std::chrono::steady_clock::time_point> started_again;
  // Device volume in [0, 1] and mute state, once the device has reported them.
  std::optional<double> volume_level;
  std::optional<bool> volume_muted;
};

struct LoadRequest {
  // Caller-chosen, non-zero, unique per load; echoed in MediaSnapshot::load_id.
  std::uint64_t load_id = 0;
  // The device fetches http://<this machine, as the device reaches it>:<port><path>.
  std::uint16_t http_port = 0;
  std::string path;
  std::string content_type;
  // Shown on devices with a screen. Empty fields are omitted.
  std::string title;
  std::string artist;
  std::string album;
  // Path of cover art on the same HTTP server as `path`; empty for none.
  std::string image_path;
  // Length of the stream if known in advance (0 = unknown). Lets the device show a
  // progress bar from the start.
  double duration_seconds = 0.0;
  // While a media session is open, play this as a new item of its queue, at once,
  // instead of loading it afresh (the device keeps its player: a quicker start).
  bool in_queue = false;
  // In a session that takes over (Options::take_over): queued behind what the device still
  // plays from before the restart, so that it plays that out and moves on to this by
  // itself; loaded, to play at once, if it plays nothing of ours any more.
  bool after_playing = false;
  // Told to the device as a live stream, not a buffered one (streamType). To find out
  // what its player does with each - how much it wants in hand before it plays, when
  // it stops to buffer; buffered is what every stream has been so far.
  bool live = false;
  // Further music-track fields; empty / 0 are omitted. Which of them a receiver
  // actually displays is up to the receiver.
  std::string album_artist;
  std::string composer;
  std::string release_date;  // ISO 8601
  int track_number = 0;
  int disc_number = 0;
};

// What a device with a screen shows for a stream.
struct DisplayMetadata {
  std::string title;
  std::string artist;
  std::string album;
  // Path of cover art on the stream's HTTP server; empty for none.
  std::string image_path;
};

inline constexpr std::uint32_t kDefaultSteadyStatusPollSeconds = 30;

class CastSession {
 public:
  struct Options {
    // Stop the receiver application when the session ends, returning the device to
    // its idle screen instead of leaving an idle player on it.
    bool stop_app_on_close = true;
    // This session follows a restart of foobar2000 in the middle of a cast: the receiver
    // application may still be running and playing what it was left with. It is asked first
    // (not launched anew, which takes as long as a launch), and a load marked after_playing
    // is queued behind what it plays.
    bool take_over = false;
    // Receiver application to launch. The default is Google's stock Default Media
    // Receiver; a registered Styled or Custom Media Receiver id replaces it (and
    // with it the application name the device shows).
    std::string app_id = std::string(kDefaultMediaReceiverAppId);
    // How often to ask the device for its position during steady playback. The
    // device reports every state change unasked, and position is extrapolated
    // from the clock in between, so this is only a guard against silent drift.
    // In seconds; a 32-bit count keeps this struct free of padding on x86.
    std::uint32_t steady_status_poll_seconds = kDefaultSteadyStatusPollSeconds;
  };

  explicit CastSession(CastEndpoint endpoint);
  CastSession(CastEndpoint endpoint, const Options& options);
  // Stops playback, closes the connection and joins the worker (bounded wait).
  ~CastSession();
  CastSession(const CastSession&) = delete;
  CastSession& operator=(const CastSession&) = delete;
  CastSession(CastSession&&) = delete;
  CastSession& operator=(CastSession&&) = delete;

  // Replaces whatever is playing (or pending) with this stream.
  void load(LoadRequest request);
  // Appends a stream to the device's queue: it starts by itself when the stream
  // before it ends, and the device switches title, artwork and position to it,
  // without ever leaving the session. Requires a preceding load().
  void enqueue(LoadRequest request);
  // Asks the device to replace what it shows for the stream that is playing, without
  // reloading it (the audio continues untouched). Sent as an update of the playing
  // queue item; a receiver that does not support that leaves the display as it was.
  void update_metadata(DisplayMetadata metadata);
  // Stops the current media and cancels a pending load.
  void unload();
  void set_paused(bool paused);
  // Set whenever the device's state, its load or the session's phase changes (a stall, a start, a
  // stop): its owner looks again at once, rather than at its own pace. None: nothing is set.
  void wake_on_state(std::shared_ptr<const Event> event);
  // Device volume, clamped to [0, 1].
  void set_volume(double level);
  // The device's own mute.
  void set_muted(bool muted);
  // When the session closes, leave the device as it is: playing what it holds, the
  // receiver application running. For shutting down with the intent to come back.
  void leave_running();

  // Its owner is gone and another may come (the component's session_keeper.h): what
  // plays is stopped, the connection and the receiver application stay - so the next
  // start has no launch to wait for - until `until`. Then the session closes as its
  // destructor would have, and calls `when_closed` (on its own thread; also if the
  // device ends it sooner). False, and nothing changed, if it is not ready: a session
  // still connecting, reconnecting or failed is of no use to keep.
  [[nodiscard]] bool keep_until(std::chrono::steady_clock::time_point until,
                                std::function<void()> when_closed);
  // A new owner takes it. False if it closed, or began to, meanwhile.
  [[nodiscard]] bool take_back();
  // It closed by itself after keep_until() (its time was up, or the device ended it).
  [[nodiscard]] bool closed() const;

  [[nodiscard]] SessionSnapshot snapshot() const;
  // Just the playback part: what the latency query needs, and it is asked often.
  [[nodiscard]] MediaSnapshot media() const;

 private:
  class Worker;
  struct Shared;
  std::shared_ptr<Shared> shared_;
  std::unique_ptr<Worker> worker_;
};

}  // namespace foc
