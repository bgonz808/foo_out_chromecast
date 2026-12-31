#include "stream_server.h"

#include "flac/encoder.h"
#include "video/package/av_muxer.h"
#include "video/stream/video_frames.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

#include "diagnostics/holdings.h"
#include "diagnostics/moved_bytes.h"
#include "log.h"
#include "thread_name.h"
#include "timing/buffer_stages.h"
#include "timing/start_timeline.h"
#include "trace.h"

namespace foc {
namespace {

using namespace std::chrono_literals;

constexpr std::size_t kMaxRequestHead = 8192;
constexpr std::size_t kMaxConnections = 16;
constexpr std::size_t kSendChunkBytes = std::size_t{16} * 1024;
constexpr int kPollTickMs = 200;
constexpr auto kRequestTimeout = 5s;
constexpr auto kReadTick = 200ms;
// How often a held start's acknowledgments are looked at, and for how long at a stream's end.
constexpr auto kAckLook = 5ms;
constexpr auto kEndAckWait = 200ms;
constexpr auto kReadTickMargin = 50ms;
constexpr auto kSlowSend = 500ms;
constexpr DWORD kMaxRetransmitSeconds = 120;
constexpr std::size_t kMaxSocketSendBuffer = std::size_t{4} * 1024 * 1024;
// Longest a request for a reserved resource is held open waiting for its content.
// Cover art from a network-backed source can take seconds; the device shows its
// placeholder meanwhile.
constexpr auto kResourceWait = 20s;
constexpr int kListenBacklog = 8;
constexpr std::size_t kTokenBytes = 16;
// Hex digits of the content hash used in a resource's path (128 bits).
constexpr std::size_t kContentKeyDigits = 32;

enum class WaitFor : std::uint8_t { Readable, Writable };

// Waits one tick for readiness. Returns nullopt on a socket error/hang-up.
std::optional<bool> wait_ready(SOCKET socket, WaitFor what) noexcept {
  WSAPOLLFD descriptor{};
  descriptor.fd = socket;
  descriptor.events = what == WaitFor::Readable ? POLLRDNORM : POLLWRNORM;
  const int result = WSAPoll(&descriptor, 1, kPollTickMs);
  if (result < 0) {
    return std::nullopt;
  }
  if (result == 0) {
    return false;
  }
  const auto wanted = static_cast<unsigned>(descriptor.events);
  const auto got = static_cast<unsigned>(descriptor.revents);
  if ((got & wanted) != 0) {
    return true;
  }
  return std::nullopt;  // POLLERR / POLLHUP / POLLNVAL
}

// True if the peer has closed its side (or the socket is dead).
bool peer_gone(SOCKET socket) noexcept {
  std::array<char, 64> scratch{};
  const int received = recv(socket, scratch.data(), static_cast<int>(scratch.size()), 0);
  if (received == 0) {
    return true;
  }
  return received < 0 && WSAGetLastError() != WSAEWOULDBLOCK;
}

struct Request {
  std::string method;
  std::string path;
};

// Parses "METHOD SP target SP HTTP/x.y". The query string, if any, is dropped.
std::optional<Request> parse_request_line(std::string_view head) {
  const std::string_view line = head.substr(0, head.find("\r\n"));
  const std::size_t first_space = line.find(' ');
  if (first_space == std::string_view::npos) {
    return std::nullopt;
  }
  const std::size_t second_space = line.find(' ', first_space + 1);
  if (second_space == std::string_view::npos || !line.substr(second_space + 1).starts_with("HTTP/1.")) {
    return std::nullopt;
  }
  std::string_view target = line.substr(first_space + 1, second_space - first_space - 1);
  target = target.substr(0, target.find('?'));
  return Request{.method = std::string(line.substr(0, first_space)), .path = std::string(target)};
}

// Builds a response head. `content_type` empty means an empty (error) response;
// `content_length` absent means a live stream that ends when the connection closes.
std::string response_head(std::string_view status, std::string_view content_type,
                          std::optional<std::size_t> content_length = std::nullopt) {
  std::string head = "HTTP/1.1 ";
  head += status;
  head += "\r\nServer: foo_out_chromecast\r\nConnection: close\r\n";
  if (content_type.empty()) {
    head += "Content-Length: 0\r\n";
  } else {
    head += "Content-Type: ";
    head += content_type;
    head += "\r\nAccess-Control-Allow-Origin: *\r\n";
    if (content_length) {
      head += "Content-Length: " + std::to_string(*content_length) + "\r\n";
      // A fixed resource's URL is derived from its content, so the same URL can never
      // mean different bytes: caching it is always safe, and a different picture has
      // a different URL and is fetched regardless. The lifetime only bounds how long
      // the device keeps a picture it may never be asked for again.
      head += "Cache-Control: public, max-age=3600\r\n";
    } else {
      // Live audio: not cacheable, not seekable, of unknown length.
      head += "Cache-Control: no-cache, no-store\r\nAccept-Ranges: none\r\n";
    }
  }
  head += "\r\n";
  return head;
}

// Answers a request for a reserved path once its content is known: the content
// lives at its own, content-derived path. The redirect itself must not be cached.
std::string redirect_head(std::string_view location) {
  std::string head = "HTTP/1.1 302 Found\r\nServer: foo_out_chromecast\r\nConnection: close\r\nLocation: ";
  head += location;
  head += "\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nContent-Length: 0\r\n\r\n";
  return head;
}

// The network's: one dual-stack socket on every interface serves both IPv4 and IPv6 clients. This PC's
// only: IPv4's loopback address alone (the tests connect to 127.0.0.1).
Socket open_listener(std::uint16_t port, StreamServer::Reach reach, std::string& error) {
  const bool network = reach == StreamServer::Reach::Network;
  Socket listener(socket(network ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if (!listener.valid()) {
    error = "socket(): " + last_socket_error_text();
    return {};
  }
  const DWORD v6_only = 0;
  const BOOL exclusive = TRUE;
  // setsockopt and bind take their option value and address untyped, whatever the real type.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
  if (network) {
    setsockopt(listener.get(), IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6_only),
               sizeof(v6_only));
  }
  setsockopt(listener.get(), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
             sizeof(exclusive));
  int bound = 0;
  if (network) {
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_port = htons(port);
    bound = bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address));
  } else {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bound = bind(listener.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address));
  }
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  if (bound != 0) {
    error = "bind(): " + last_socket_error_text();
    return {};
  }
  if (listen(listener.get(), kListenBacklog) != 0) {
    error = "listen(): " + last_socket_error_text();
    return {};
  }
  return listener;
}

}  // namespace

StreamServer::StreamServer(std::uint16_t port, Reach reach) {
  if (!winsock_.ok() || !stop_event_.valid()) {
    error_ = "cannot initialise networking";
    return;
  }
  listener_ = open_listener(port, reach, error_);
  if (!listener_.valid()) {
    return;
  }
  SocketAddress bound;
  int length = SocketAddress::capacity();
  if (getsockname(listener_.get(), bound.mutable_data(), &length) != 0) {
    error_ = "getsockname(): " + last_socket_error_text();
    listener_.reset();
    return;
  }
  bound.set_length(length);
  port_ = bound.port();
  accept_thread_ = std::thread([this] { accept_loop(); });
  log(LogLevel::Info, "stream server listening on port {}", port_);
  holdings::set(holdings::Part::Server, holdings::State::InUse, "an output is open");
}

StreamServer::~StreamServer() {
  holdings::set(holdings::Part::Server, holdings::State::None, "no output holds it");
  stop_requested_.store(true);
  stop_event_.set();
  try {
    if (accept_thread_.joinable()) {
      accept_thread_.join();
    }
    reap_finished(true);
  } catch (...) {  // NOLINT(bugprone-empty-catch)
    // join() can only fail on a broken thread handle and reap_finished() on an
    // allocation failure; a destructor has nobody to report either to.
  }
}

std::string StreamServer::publish(std::shared_ptr<PcmStream> stream) {
  const std::optional<std::string> token = random_hex(kTokenBytes);
  if (!token) {
    return {};
  }
  std::string path = "/stream/" + *token;
  if (stream->video() != nullptr) {
    path += ".mp4";
  } else {
    path += stream->flac() ? ".flac" : ".wav";
  }
  const MutexLock lock(mutex_);
  streams_.insert_or_assign(path, std::move(stream));
  return path;
}

std::string StreamServer::publish_locked(std::shared_ptr<const Resource> resource) {
  const std::optional<std::string> digest = sha256_hex(resource->bytes());
  if (!digest) {
    return {};
  }
  std::string path = "/art/" + digest->substr(0, kContentKeyDigits) + resource->extension;
  const auto [slot, inserted] = resources_.try_emplace(path);
  if (inserted) {
    slot->second.resource = std::move(resource);
  } else {
    ++slot->second.references;  // same bytes published again
  }
  return path;
}

void StreamServer::release_locked(const std::string& path) {
  const auto found = resources_.find(path);
  if (found == resources_.end()) {
    return;
  }
  if (--found->second.references > 0) {
    return;
  }
  // A resolved reservation holds one reference on its content.
  const std::string redirect = std::move(found->second.redirect);
  resources_.erase(found);
  if (!redirect.empty()) {
    release_locked(redirect);
  }
}

std::string StreamServer::publish_resource(std::shared_ptr<const Resource> resource) {
  const MutexLock lock(mutex_);
  return publish_locked(std::move(resource));
}

std::string StreamServer::reserve_resource() {
  const std::optional<std::string> token = random_hex(kTokenBytes);
  if (!token) {
    return {};
  }
  std::string path = "/art/" + *token;
  const MutexLock lock(mutex_);
  ResourceSlot slot;
  slot.pending = true;
  resources_.insert_or_assign(path, std::move(slot));
  return path;
}

std::string StreamServer::resolve_resource(const std::string& path,
                                           std::shared_ptr<const Resource> resource) {
  const MutexLock lock(mutex_);
  const auto found = resources_.find(path);
  if (found == resources_.end() || !found->second.pending) {
    return {};  // withdrawn in the meantime, or not a reservation
  }
  std::string content_path = resource ? publish_locked(std::move(resource)) : std::string();
  found->second.pending = false;
  found->second.redirect = content_path;
  resource_changed_.notify_all();
  return content_path;
}

void StreamServer::withdraw(const std::string& path) {
  const MutexLock lock(mutex_);
  streams_.erase(path);
  release_locked(path);
  resource_changed_.notify_all();  // release a request waiting on it
}

std::optional<StreamServer::ResourceAnswer> StreamServer::await_resource(const std::string& path) {
  const auto deadline = std::chrono::steady_clock::now() + kResourceWait;
  MutexLock lock(mutex_);
  if (!resources_.contains(path)) {
    return std::nullopt;
  }
  while (true) {
    const auto found = resources_.find(path);
    if (found == resources_.end()) {
      return ResourceAnswer{};  // withdrawn while we waited
    }
    if (!found->second.pending) {
      return ResourceAnswer{.resource = found->second.resource, .redirect = found->second.redirect};
    }
    if (stop_requested_.load() || std::chrono::steady_clock::now() >= deadline) {
      return ResourceAnswer{};
    }
    (void)resource_changed_.wait_for(lock, kReadTick);
  }
}

std::shared_ptr<PcmStream> StreamServer::find(const std::string& path) {
  const MutexLock lock(mutex_);
  const auto found = streams_.find(path);
  return found != streams_.end() ? found->second : nullptr;
}

void StreamServer::reap_finished(bool all) {
  std::vector<Connection> finished;
  {
    const MutexLock lock(mutex_);
    const auto split =
        all ? connections_.begin() : std::ranges::partition(connections_, [](const Connection& connection) {
                                       return !connection.done->load();
                                     }).begin();
    std::ranges::move(split, connections_.end(), std::back_inserter(finished));
    connections_.erase(split, connections_.end());
  }
  for (Connection& connection : finished) {
    if (connection.thread.joinable()) {
      connection.thread.join();
    }
  }
}

void StreamServer::accept_loop() {
  name_this_thread(L"foo_out_chromecast: stream server");
  // Before the device asks for anything (it is still being connected to): nothing
  // waits for this here, and the first stream then does not.
  prepare_media_marking();
  const Event accept_event(Event::Reset::Auto);
  if (!accept_event.valid() || WSAEventSelect(listener_.get(), accept_event.get(), FD_ACCEPT) != 0) {
    log(LogLevel::Error, "stream server: cannot watch the listening socket: {}", last_socket_error_text());
    return;
  }
  const std::array<HANDLE, 2> handles{stop_event_.get(), accept_event.get()};
  while (true) {
    const DWORD signalled =
        WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, INFINITE);
    if (signalled != WAIT_OBJECT_0 + 1) {
      return;  // stop requested, or the wait itself failed
    }
    reap_finished(false);
    while (true) {
      Socket client(accept(listener_.get(), nullptr, nullptr));
      if (!client.valid()) {
        break;  // WSAEWOULDBLOCK: queue drained
      }
      // Accepted sockets inherit the listener's event association; drop it.
      WSAEventSelect(client.get(), nullptr, 0);
      (void)set_non_blocking(client.get(), true);

      const MutexLock lock(mutex_);
      if (stop_requested_.load() || connections_.size() >= kMaxConnections) {
        continue;  // `client` closes
      }
      const auto done = std::make_shared<std::atomic<bool>>(false);
      connections_.push_back(
          Connection{.thread = std::thread([this, done, socket = std::move(client)]() mutable {
                       // Moving bytes to a device that buffers seconds of audio.
                       name_this_thread(L"foo_out_chromecast: stream to device");
                       prefer_efficiency_for_this_thread();
                       serve(std::move(socket));
                       done->store(true);
                     }),
                     .done = done});
    }
  }
}

namespace {

// Reads until the blank line ending the request head. Empty on timeout/overflow/close.
std::string read_request_head(SOCKET socket, const std::atomic<bool>& stopping) {
  std::string head;
  std::array<char, 1024> chunk{};
  const auto deadline = std::chrono::steady_clock::now() + kRequestTimeout;
  while (head.find("\r\n\r\n") == std::string::npos) {
    if (stopping.load() || head.size() > kMaxRequestHead || std::chrono::steady_clock::now() > deadline) {
      return {};
    }
    const std::optional<bool> ready = wait_ready(socket, WaitFor::Readable);
    if (!ready) {
      return {};
    }
    if (!*ready) {
      continue;
    }
    const int received = recv(socket, chunk.data(), static_cast<int>(chunk.size()), 0);
    if (received > 0) {
      head.append(chunk.data(), static_cast<std::size_t>(received));
    } else if (received == 0 || WSAGetLastError() != WSAEWOULDBLOCK) {
      return {};
    }
  }
  return head;
}

// Sends everything, waiting out back-pressure, until `keep_going` says otherwise.
// A copy of what this thread's stream connection sends (tests only; see copy_sent_streams).
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): a process-wide test switch
std::atomic<bool> g_copy_sent{false};
std::atomic<unsigned> g_copies{0};
thread_local std::ofstream* t_sent_copy = nullptr;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

template <typename KeepGoing>
bool send_all(SOCKET socket, std::span<const std::byte> bytes, const KeepGoing& keep_going) {
  moved::add(moved::Stage::Sent, bytes.size());
  if (t_sent_copy != nullptr && !bytes.empty()) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): a stream writes chars
    t_sent_copy->write(reinterpret_cast<const char*>(bytes.data()),
                       static_cast<std::streamsize>(bytes.size()));
  }
  while (!bytes.empty()) {
    // The sockets API takes char*; std::byte and char may alias.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const int sent = send(socket, reinterpret_cast<const char*>(bytes.data()),
                          static_cast<int>(std::min<std::size_t>(bytes.size(), kSendChunkBytes)), 0);
    if (sent > 0) {
      bytes = bytes.subspan(static_cast<std::size_t>(sent));
      continue;
    }
    if (WSAGetLastError() != WSAEWOULDBLOCK) {
      return false;
    }
    // A paused device stops reading; this is where the stream waits for it.
    bool writable = false;
    while (!writable) {
      if (!keep_going()) {
        return false;
      }
      const std::optional<bool> ready = wait_ready(socket, WaitFor::Writable);
      if (!ready) {
        return false;
      }
      writable = *ready;
    }
  }
  return true;
}

// One whole paced batch per send, so the send interval decides how often the thread wakes (16 KB is
// only 93 ms of CD audio, 14 ms of 24/192).
std::size_t batch_bytes_of(const PcmStream& stream) noexcept {
  return std::max(kSendChunkBytes, stream.batch_bytes());
}

// A stream's connection, set before its first byte.
void prepare_stream_socket(SOCKET client, const PcmStream& stream) {
  // Let Windows take one whole batch in a single send: with its default send buffer a large batch
  // blocks partway and costs the thread several wakeups.
  (void)set_send_buffer(client, std::min(batch_bytes_of(stream), kMaxSocketSendBuffer));
  log(LogLevel::Debug, "stream server: audio marked as media traffic: {}",
      mark_as_media_traffic(client) ? "yes" : "no");
  // By default Windows gives up on a connection after about ten seconds of
  // unanswered retransmissions. The device holds far more audio than that, so keep
  // trying for much longer: when the network returns, TCP carries on exactly where
  // it stopped, with nothing lost and nothing for the device to notice.
  const DWORD max_retransmit_seconds = kMaxRetransmitSeconds;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the Winsock option interface
  (void)setsockopt(client, IPPROTO_TCP, TCP_MAXRT, reinterpret_cast<const char*>(&max_retransmit_seconds),
                   sizeof(max_retransmit_seconds));
}

bool send_text(SOCKET socket, std::string_view text, const std::atomic<bool>& stopping) {
  return send_all(socket, std::as_bytes(std::span(text)), [&stopping] { return !stopping.load(); });
}

}  // namespace

void StreamServer::serve(Socket client) {
  const std::string head = read_request_head(client.get(), stop_requested_);
  const std::optional<Request> request = parse_request_line(head);
  if (!request) {
    if (!head.empty()) {
      (void)send_text(client.get(), response_head("400 Bad Request", {}), stop_requested_);
    }
    return;
  }
  const bool is_head = request->method == "HEAD";
  if (!is_head && request->method != "GET") {
    (void)send_text(client.get(), response_head("405 Method Not Allowed", {}), stop_requested_);
    return;
  }
  log(LogLevel::Debug, "stream server: {} {}", request->method, request->path);

  const auto asked = std::chrono::steady_clock::now();
  if (const std::optional<ResourceAnswer> answer = await_resource(request->path); answer) {
    if (!answer->redirect.empty()) {
      (void)send_text(client.get(), redirect_head(answer->redirect), stop_requested_);
      return;
    }
    const std::shared_ptr<const Resource>& resource = answer->resource;
    if (!resource) {
      (void)send_text(client.get(), response_head("404 Not Found", {}), stop_requested_);
      return;
    }
    const std::string head_text = response_head("200 OK", resource->content_type, resource->bytes().size());
    if (send_text(client.get(), head_text, stop_requested_) && !is_head) {
      const auto found = std::chrono::steady_clock::now();
      const bool complete =
          send_all(client.get(), resource->bytes(), [this] { return !stop_requested_.load(); });
      const auto elapsed_ms = [](std::chrono::steady_clock::duration time) {
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(time).count());
      };
      trace::art_served(static_cast<std::uint32_t>(resource->bytes().size()), elapsed_ms(found - asked),
                        elapsed_ms(std::chrono::steady_clock::now() - found), complete);
    }
    shutdown(client.get(), SD_SEND);
    return;
  }

  const std::shared_ptr<PcmStream> stream = find(request->path);
  if (!stream) {
    (void)send_text(client.get(), response_head("404 Not Found", {}), stop_requested_);
    return;
  }
  prepare_stream_socket(client.get(), *stream);
  const std::string head_text = response_head("200 OK", stream->content_type());
  if (!send_text(client.get(), head_text, stop_requested_) || is_head) {
    return;
  }
  serve_stream(client.get(), *stream, head_text.size());
}

namespace {

// Accumulates what was sent and reports it as an ETW event once a second; a final
// event goes out when the stream connection ends, however it ends.
// Per-second reporting for one stream connection: volume sent, what Windows says
// held the connection up, and how the sender fared.
class StreamTraceStats {
 public:
  StreamTraceStats(SOCKET socket, PcmStream& stream FOC_LIFETIMEBOUND)
      : socket_(socket), stream_(stream), last_(query_tcp_send_info(socket)) {}
  ~StreamTraceStats() {
    trace::stream_end(total_bytes_);
    try {
      tell_pauses();
    } catch (...) {  // NOLINT(bugprone-empty-catch): a line not told; nothing may leave a destructor
    }
  }
  StreamTraceStats(const StreamTraceStats&) = delete;
  StreamTraceStats& operator=(const StreamTraceStats&) = delete;
  StreamTraceStats(StreamTraceStats&&) = delete;
  StreamTraceStats& operator=(StreamTraceStats&&) = delete;

  void add(std::size_t bytes) noexcept {
    total_bytes_ += bytes;
    bytes_ += bytes;
    ++sends_;
    const auto now = std::chrono::steady_clock::now();
    if (now - reported_ >= 1s) {
      trace::stream_stats(bytes_, sends_);
      bytes_ = 0;
      sends_ = 0;
      reported_ = now;
      trace::stream_health(take_health());
    }
  }

  // Call often (every send, every idle tick). Measures how long delivery has been
  // held up: the time since the device last acknowledged anything while data was
  // outstanding. Unlike a round-trip time, which Windows smooths, this is the
  // length of an outage as it happens. Costs no traffic. Hands back what it saw.
  std::optional<TcpSendInfo> observe() noexcept {
    constexpr std::uint32_t kMicrosPerMilli = 1000;
    const auto now = std::chrono::steady_clock::now();
    std::optional<TcpSendInfo> info = query_tcp_send_info(socket_);
    if (!info) {
      return info;
    }
    const std::uint64_t acknowledged =
        info->bytes_out - std::min<std::uint64_t>(info->bytes_out, info->bytes_in_flight);
    if (info->bytes_in_flight == 0 || acknowledged > acknowledged_) {
      progress_ = now;
    }
    acknowledged_ = acknowledged;
    const auto held_up = std::chrono::duration_cast<std::chrono::milliseconds>(now - progress_).count();
    stream_.note_delivery_delay(
        std::max(static_cast<std::uint32_t>(held_up), info->rtt_us / kMicrosPerMilli));
    stream_.note_round_trip(info->rtt_us);
    return info;
  }

  // A send after a pause: had the congestion window shrunk across it? (Windows may start a window
  // again after a connection sat idle; paced sends pause.) Told as the stream ends.
  void note_window(const std::optional<TcpSendInfo>& before, const std::optional<TcpSendInfo>& after,
                   std::chrono::steady_clock::time_point started) noexcept {
    constexpr auto kPause = 250ms;
    if (before && window_after_last_ != 0 && started - last_send_end_ >= kPause) {
      ++sends_after_pause_;
      if (before->congestion_window * 2 <= window_after_last_) {
        ++shrunk_;
        least_window_ = std::min(least_window_, before->congestion_window);
        shrunk_from_ = std::max(shrunk_from_, window_after_last_);
      }
    }
    if (after) {
      window_after_last_ = after->congestion_window;
    }
    last_send_end_ = std::chrono::steady_clock::now();
    constexpr std::uint32_t kKilobyte = 1024;
    stream_.note_pause_windows({.sends = sends_after_pause_,
                                .shrunk = shrunk_,
                                .least_kb = shrunk_ == 0 ? 0 : least_window_ / kKilobyte,
                                .from_kb = shrunk_from_ / kKilobyte});
  }

  // What changed since the last call.
  [[nodiscard]] trace::StreamHealth take_health() noexcept {
    constexpr std::uint32_t kMicrosPerMilli = 1000;
    trace::StreamHealth health;
    const PcmStream::SenderHealth sender = stream_.take_sender_health();
    health.max_late_wake_ms = sender.max_late_wake_ms;
    health.waits_for_audio = sender.waits_for_audio;
    const std::optional<TcpSendInfo> current = query_tcp_send_info(socket_);
    if (current && last_) {
      health.rtt_ms = current->rtt_us / kMicrosPerMilli;
      health.retransmitted_bytes =
          static_cast<std::uint32_t>(current->bytes_retransmitted - last_->bytes_retransmitted);
      health.timeouts = current->timeouts - last_->timeouts;
      health.receiver_limited_ms =
          static_cast<std::uint32_t>(current->receiver_limited_ms - last_->receiver_limited_ms);
      health.network_limited_ms =
          static_cast<std::uint32_t>(current->network_limited_ms - last_->network_limited_ms);
    }
    last_ = current;
    return health;
  }

 private:
  SOCKET socket_;
  PcmStream& stream_;
  std::optional<TcpSendInfo> last_;
  std::uint64_t acknowledged_ = 0;
  std::chrono::steady_clock::time_point progress_ = std::chrono::steady_clock::now();
  std::uint64_t total_bytes_ = 0;
  std::uint64_t bytes_ = 0;
  std::uint32_t sends_ = 0;
  std::chrono::steady_clock::time_point reported_ = std::chrono::steady_clock::now();
  std::uint32_t window_after_last_ = 0;
  std::chrono::steady_clock::time_point last_send_end_;
  std::uint32_t sends_after_pause_ = 0;
  std::uint32_t shrunk_ = 0;
  std::uint32_t least_window_ = UINT32_MAX;
  std::uint32_t shrunk_from_ = 0;

  void tell_pauses() const {
    constexpr std::uint32_t kKilobyte = 1024;
    if (shrunk_ == 0) {
      return;
    }
    log(LogLevel::Info,
        "stream server: {} sends after a pause, the congestion window halved or less across {} of them (to "
        "as "
        "little as {} KB, from up to {} KB)",
        sends_after_pause_, shrunk_, least_window_ / kKilobyte, shrunk_from_ / kKilobyte);
  }
};

}  // namespace

namespace {

// How long a stream with a picture waits for the picture's first keyframe before it
// gives up, and how long a fragment waits for its frames before going out without.
constexpr std::chrono::milliseconds kVideoStartPatience{5000};
constexpr std::chrono::milliseconds kVideoPatience{0};  // the sound never waits for the picture
// At the end of a stream the picture gets longer to catch up: nothing follows that
// could carry frames that come late.
constexpr std::chrono::milliseconds kVideoEndPatience{0};  // the end holds the last picture instead

// Turns the PCM taken from a stream into what is sent, on its way to the device:
// FLAC, or - when the stream has a picture - a video stream carrying the picture and
// the sound as FLAC. A FLAC block is 4096 frames (93 ms of CD audio; 512 with the sound
// shed); what does not yet fill one waits for the next call, so up to that much lags
// behind - nothing next to the seconds the device holds.
class StreamEncoder {
 public:
  StreamEncoder(const PcmFormat& format, sound::Shed shed)
      : flac_(std::in_place, flac_format(format, shed)) {}
  ~StreamEncoder() {
    try {
      if (muxer_) {
        log(LogLevel::Info,
            "stream server: video stream ended after {} fragments; {} pictures sent, {} left out",
            muxer_->fragments(), muxer_->video_frames_written(), muxer_->video_frames_skipped());
      }
    } catch (const std::exception&) {
      muxer_.reset();  // the line could not be written: nothing depends on it
    }
  }
  StreamEncoder(const StreamEncoder&) = delete;
  StreamEncoder& operator=(const StreamEncoder&) = delete;
  StreamEncoder(StreamEncoder&&) = delete;
  StreamEncoder& operator=(StreamEncoder&&) = delete;
  // With a picture. `first_frame` is where in the audio this connection starts.
  StreamEncoder(const PcmFormat& format, sound::Shed shed, video::VideoFrames& video FOC_LIFETIMEBOUND,
                std::uint64_t first_frame)
      : video_(&video), muxer_(std::in_place, format, video, first_frame, shed) {
    muxer_->short_fragments();
  }

  // The stream's shed as retuned since the last look (PcmStream::retune_shed), from the next block.
  void follow_shed(const PcmStream& stream) {
    const std::uint32_t retunes = stream.shed_retunes();
    if (retunes == shed_retunes_) {
      return;
    }
    shed_retunes_ = retunes;
    const sound::Shed shed = stream.shed();
    if (muxer_) {
      muxer_->retune_shed(shed.level, shed.tuning);
    } else if (flac_) {
      flac_->retune_shed(shed.level, shed.tuning);
    }
  }

  // What the sound's encoder carried so far; none for WAV.
  [[nodiscard]] const FlacEncoder::Tally* sound_tally() const noexcept FOC_LIFETIMEBOUND {
    if (muxer_) {
      return &muxer_->sound_tally();
    }
    return flac_ ? &flac_->tally() : nullptr;
  }

  // The sound's tally if a second of it closed since the last one asked for (FlacEncoder::Tally::
  // seconds), else none: the stream is told once a second, not with every block.
  [[nodiscard]] const FlacEncoder::Tally* new_second() noexcept FOC_LIFETIMEBOUND {
    const FlacEncoder::Tally* const tally = sound_tally();
    if (tally == nullptr || tally->seconds_closed == seconds_told_) {
      return nullptr;
    }
    seconds_told_ = tally->seconds_closed;
    return tally;
  }

  // What the fragments written so far carry (AvMuxer::sent_ends); none without a picture.
  [[nodiscard]] std::optional<video::AvMuxer::SentEnds> sent_ends() const noexcept {
    return muxer_ ? std::optional(muxer_->sent_ends()) : std::nullopt;
  }

  // What a video stream starts with; empty if its picture has not started in time.
  [[nodiscard]] std::vector<std::byte> video_header() {
    return muxer_ ? muxer_->header(kVideoStartPatience) : std::vector<std::byte>();
  }

  // Little-endian PCM in (two pieces, the second possibly empty), whole encoded
  // frames - or whole fragments - out (possibly none).
  [[nodiscard]] std::span<const std::byte> encode(std::span<const std::byte> first,
                                                  std::span<const std::byte> second) FOC_LIFETIMEBOUND {
    encoded_.clear();
    if (muxer_) {
      // Room for a fragment - a second and a quarter of the stream - made once, not grown
      // half again fragment by fragment as the picture fills the screen.
      const std::size_t fragment = video_->bytes_per_second() + (video_->bytes_per_second() / 4);
      if (encoded_.capacity() < fragment) {
        encoded_.reserve(fragment);
      }
      muxer_->add(first, kVideoPatience, encoded_);
      muxer_->add(second, kVideoPatience, encoded_);
    } else if (flac_) {
      flac_->write_pcm(first, encoded_);
      flac_->write_pcm(second, encoded_);
    }
    return encoded_;
  }

  // The buffer fragments are built in: lent by the server (StreamServer::take_spare),
  // given back when the connection ends - its room kept for the next.
  void lend(std::vector<std::byte> buffer) noexcept {
    encoded_ = std::move(buffer);
    encoded_.clear();
  }
  [[nodiscard]] std::vector<std::byte> give_back() noexcept {
    encoded_.clear();
    return std::move(encoded_);
  }

  // The final, shorter block.
  [[nodiscard]] std::span<const std::byte> finish() FOC_LIFETIMEBOUND {
    encoded_.clear();
    if (muxer_) {
      muxer_->finish(kVideoEndPatience, encoded_);
    } else if (flac_) {
      flac_->finish(encoded_);
    }
    return encoded_;
  }

 private:
  video::VideoFrames* video_ = nullptr;  // (with a picture: the queue the muxer takes from)
  std::optional<FlacEncoder> flac_;
  std::optional<video::AvMuxer> muxer_;
  std::vector<std::byte> encoded_;
  std::uint64_t seconds_told_ = 0;  // (new_second)
  std::uint32_t shed_retunes_ = 0;  // (follow_shed)
};

// The server's fragment buffer (StreamServer::take_spare) lent to a connection's encoder
// for as long as the connection lasts: given once the encoder is made, and back - its room
// with it - however the connection ends.
class LentBuffer {
 public:
  LentBuffer(StreamServer& server FOC_LIFETIMEBOUND,
             std::optional<StreamEncoder>& encoder FOC_LIFETIMEBOUND) noexcept
      : server_(&server), encoder_(&encoder) {
    if (encoder.has_value()) {
      encoder->lend(server.take_spare());
    }
  }
  LentBuffer(const LentBuffer&) = delete;
  LentBuffer& operator=(const LentBuffer&) = delete;
  LentBuffer(LentBuffer&&) = delete;
  LentBuffer& operator=(LentBuffer&&) = delete;
  ~LentBuffer() {
    if (encoder_->has_value()) {
      server_->keep_spare((*encoder_)->give_back());
    }
  }

 private:
  StreamServer* server_;
  std::optional<StreamEncoder>* encoder_;
};

// Chooses what the stream needs done to its PCM before it is sent (nothing for WAV)
// and returns what the stream starts with. Empty if it cannot start: its picture
// has not begun in time.
std::vector<std::byte> begin_stream(const PcmStream& stream, std::optional<StreamEncoder>& encoder) {
  if (stream.video() != nullptr) {
    encoder.emplace(stream.format(), stream.shed(), *stream.video(), stream.frames_read());
    return encoder->video_header();
  }
  if (stream.flac()) {
    encoder.emplace(stream.format(), stream.shed());
  }
  return stream.header();
}

// With a picture: how far the fragments sent so far carry the sound and the picture.
void note_sent_ends(PcmStream& stream, const std::optional<StreamEncoder>& encoder) {
  if (!encoder) {
    return;
  }
  if (const std::optional<video::AvMuxer::SentEnds> ends = encoder->sent_ends(); ends && ends->picture) {
    stream.note_sent_ends(ends->sound, *ends->picture);
  }
}

// Encodes what peek() showed, if the stream is encoded, and releases it: the stream
// gets that space back before the (possibly slow) send. Nothing if it is sent as is.
std::optional<std::span<const std::byte>> encode_view(PcmStream& stream, std::uint64_t token,
                                                      const PcmStream::View& view,
                                                      std::optional<StreamEncoder>& encoder) {
  if (!encoder) {
    return std::nullopt;
  }
  encoder->follow_shed(stream);
  const std::span<const std::byte> encoded = encoder->encode(view.first, view.second);
  note_sent_ends(stream, encoder);
  if (const FlacEncoder::Tally* tally = encoder->new_second(); tally != nullptr) {
    stream.note_sound(*tally);
  }
  stream.consume(token, view.bytes());
  return encoded;
}

// Sends what peek() showed: the encoded bytes, or the stream's own bytes, which are
// then released.
template <typename KeepGoing>
bool deliver(SOCKET client, PcmStream& stream, std::uint64_t token, const PcmStream::View& view,
             const std::optional<std::span<const std::byte>>& encoded, const KeepGoing& keep_going) {
  if (encoded) {
    const bool sent = send_all(client, *encoded, keep_going);
    if (sent && !encoded->empty()) {
      start_timeline::reached(start_timeline::Stage::Sound);
    }
    return sent;
  }
  const bool delivered =
      send_all(client, view.first, keep_going) && send_all(client, view.second, keep_going);
  stream.consume(token, view.bytes());
  if (delivered && view.bytes() != 0) {
    start_timeline::reached(start_timeline::Stage::Sound);
  }
  return delivered;
}

// What the device has, told to the stream (PcmStream::note_delivered) as whole sends, once acknowledged:
// a send returns as soon as Windows has its bytes, which with a large send buffer is long before the
// device has them - a 4 MB buffer let a seek's start go with its filler still here, and 5 seeks of 5
// stalled (Chromecast Ultra, 2026-12-22). TCP delivers in order, so a send is there once the device has
// acknowledged its last byte. A bounded ring: when it is full a send joins the newest - told a little
// later, never early.
class AckedSends {
 public:
  // `handed`: the bytes the connection was given before (the response's head, the stream's header).
  explicit AckedSends(std::uint64_t handed) noexcept : handed_(handed), given_(handed) {}

  // A send through to Windows: what it completes, its bytes in `completes.bytes`.
  void sent(PcmStream::Delivered completes) noexcept { push(completes, false); }
  // The filler: no frames of its own, its bytes counted all the same.
  void sent_filler(std::uint64_t bytes) noexcept {
    push({.sound_frames = last_.sound_frames,
          .picture_frames = last_.picture_frames,
          .bytes = bytes,
          .reach = last_.reach},
         true);
  }

  // What the connection says the device has acknowledged: the sends it covers are told. (Bytes sent
  // again are taken off: Windows does not say whether its count holds them, and early is the wrong way.)
  void acknowledged(const TcpSendInfo& info, PcmStream& stream) noexcept {
    const std::uint64_t out = info.bytes_out - std::min(info.bytes_out, info.bytes_retransmitted);
    acknowledged_ = std::max(acknowledged_, out - std::min<std::uint64_t>(out, info.bytes_in_flight));
    while (count_ != 0 && ring_.at(first_).end <= acknowledged_) {
      const Entry& entry = ring_.at(first_);
      stream.note_delivered(entry.completes);
      if (entry.filler) {
        stream.note_filler_acknowledged();
      }
      first_ = (first_ + 1) % ring_.size();
      --count_;
    }
    if (stream.video() != nullptr) {
      // (The picture's side: link_steps.h. Bytes as acknowledged, not as whole sends.)
      stream.video()->note_connection(acknowledged_ - std::min(acknowledged_, given_),
                                      info.sender_limited_ms);
    }
  }

  // Sends not yet acknowledged.
  [[nodiscard]] bool waiting() const noexcept { return count_ != 0; }

 private:
  static constexpr std::size_t kMostWaiting = 64;
  struct Entry {
    std::uint64_t end = 0;  // the connection's bytes through this send's last
    PcmStream::Delivered completes;
    bool filler = false;
  };

  void push(PcmStream::Delivered completes, bool filler) noexcept {
    handed_ += completes.bytes;
    last_ = completes;
    if (count_ == ring_.size()) {
      Entry& newest = ring_.at((first_ + count_ - 1) % ring_.size());
      newest.end = handed_;
      newest.completes = {.sound_frames = completes.sound_frames,
                          .picture_frames = completes.picture_frames,
                          .bytes = newest.completes.bytes + completes.bytes,
                          .reach = completes.reach};
      newest.filler = newest.filler || filler;
      return;
    }
    ring_.at((first_ + count_) % ring_.size()) = {.end = handed_, .completes = completes, .filler = filler};
    ++count_;
  }

  std::array<Entry, kMostWaiting> ring_{};
  std::size_t first_ = 0;
  std::size_t count_ = 0;
  std::uint64_t handed_;
  std::uint64_t given_;  // the bytes before the stream's (its head and header)
  std::uint64_t acknowledged_ = 0;
  PcmStream::Delivered last_;
};

// A start's filler, once due (PcmStream::plan_filler): one top-level 'free' box - which every MP4
// reader skips - of the bytes the stream lacks, sent between fragments (each send is whole fragments)
// from one block of zeros (nothing made for it, nothing encoded), and counted as delivered bytes once
// acknowledged (AckedSends).
// Looked for after every send, by the sender itself. False: the connection failed.
template <typename KeepGoing>
bool send_filler(SOCKET client, PcmStream& stream, StreamTraceStats& stats, AckedSends& acked,
                 const KeepGoing& keep_going) {
  constexpr std::uint64_t kBoxHeader = 8;                          // its size (32 bits) and 'free'
  constexpr std::uint64_t kMostFiller = std::uint64_t{64} << 20U;  // (within a 32-bit box size)
  constexpr unsigned kByteBits = 8;
  static constexpr std::array<std::byte, kSendChunkBytes> kZeros{};
  const std::optional<std::uint64_t> asked = stream.take_due_filler();
  if (!asked) {
    return true;
  }
  const auto began = std::chrono::steady_clock::now();
  stream.note_filler_sending();
  PcmStream::FillerNet net;
  net.before = query_tcp_send_info(client);
  const std::uint64_t size = std::clamp(*asked, kBoxHeader, kMostFiller);
  std::array<std::byte, kBoxHeader> header{std::byte{0},   std::byte{0},   std::byte{0},   std::byte{0},
                                           std::byte{'f'}, std::byte{'r'}, std::byte{'e'}, std::byte{'e'}};
  for (std::size_t at = 0; at < 4; ++at) {
    header.at(at) = static_cast<std::byte>((size >> ((3 - at) * kByteBits)) & 0xFFU);
  }
  bool sent = send_all(client, header, keep_going);
  for (std::uint64_t left = size - kBoxHeader; sent && left != 0;) {
    const std::size_t piece = static_cast<std::size_t>(std::min<std::uint64_t>(left, kZeros.size()));
    sent = send_all(client, std::span<const std::byte>(kZeros).first(piece), keep_going);
    left -= piece;
  }
  if (sent) {
    stats.add(static_cast<std::size_t>(size));  // (at most kMostFiller)
    acked.sent_filler(size);
    net.after = query_tcp_send_info(client);
    stream.note_filler_delivered(size, net);
    log(LogLevel::Info, "stream server: a start's filler, {} bytes, sent in {} ms", size,
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began)
            .count());
  }
  return sent;
}

// The encoder's last, partial block, if the stream is encoded.
template <typename KeepGoing>
void send_encoder_tail(SOCKET client, std::optional<StreamEncoder>& encoder, const KeepGoing& keep_going) {
  if (encoder) {
    (void)send_all(client, encoder->finish(), keep_going);
  }
}

// For tests: while it lives, what this thread sends goes to a file as well (streams
// with a picture only; see StreamServer::copy_sent_streams).
class SentCopy {
 public:
  explicit SentCopy(const PcmStream& stream) {
    if (!g_copy_sent.load() || stream.video() == nullptr) {
      return;
    }
    std::wstring folder(MAX_PATH + 1, L'\0');
    folder.resize(GetTempPathW(static_cast<DWORD>(folder.size()), folder.data()));
    file_.emplace(
        std::filesystem::path(folder) / (L"foo_out_chromecast-sent-" + std::to_wstring(++g_copies) + L".mp4"),
        std::ios::binary);
    t_sent_copy = &*file_;
  }
  SentCopy(const SentCopy&) = delete;
  SentCopy& operator=(const SentCopy&) = delete;
  SentCopy(SentCopy&&) = delete;
  SentCopy& operator=(SentCopy&&) = delete;
  ~SentCopy() { t_sent_copy = nullptr; }

 private:
  std::optional<std::ofstream> file_;
};

// What the device will hold of the stream once the send about to be made is through:
// its sound (already counted as read when it was encoded; else with this view), its
// picture's frames, and how far it can play with them (with a picture: what the
// fragments written so far carry, `ends`).
PcmStream::Delivered completed_by(const PcmStream& stream, const PcmStream::View& view, bool encoded,
                                  const std::optional<video::AvMuxer::SentEnds>& ends) {
  const std::uint64_t sound =
      stream.frames_read() + (encoded ? 0 : view.bytes() / stream.format().bytes_per_frame());
  const bool picture = stream.video() != nullptr;
  buffer_stages::Carried carried{.sound = sound, .with_picture = picture, .picture = std::nullopt};
  if (picture) {
    carried = {.sound = ends ? ends->sound : 0,
               .with_picture = true,
               .picture = ends ? ends->picture : std::nullopt};
  }
  return {.sound_frames = sound,
          .picture_frames = picture ? stream.video()->send_figures().frames_written : 0,
          .bytes = 0,
          .reach = buffer_stages::reach(carried)};
}

// The start's notes (start_timeline.h): how long a send took, and how much of that the
// device was not reading.
void note_send(std::size_t bytes, std::chrono::milliseconds took, std::uint64_t device_full_ms) {
  if (bytes != 0 && start_timeline::noting()) {
    start_timeline::note(std::format("sent {} bytes in {} ms (of that the device not reading: {} ms)", bytes,
                                     took.count(), device_full_ms));
  }
}

// What the connection says now: how long delivery has been held up (StreamTraceStats::observe), and the
// sends the device has acknowledged (AckedSends).
void look(StreamTraceStats& stats, AckedSends& acked, PcmStream& stream) {
  if (const std::optional<TcpSendInfo> info = stats.observe()) {
    acked.acknowledged(*info, stream);
  }
}

// One send of what the stream showed (PcmStream::peek), timed and told: what it completes once the device
// has it, and how long the network held it up. False: the connection failed.
template <typename KeepGoing>
bool send_view(SOCKET client, PcmStream& stream, std::uint64_t token, const PcmStream::View& view,
               std::optional<StreamEncoder>& encoder, StreamTraceStats& stats, AckedSends& acked,
               const KeepGoing& keep_going) {
  // Encoding copies the audio out of the stream's buffer, so the stream can have
  // that space back before the (possibly slow) send. It happens before the send
  // is timed: with a picture it can wait for frames, and that is not the network.
  const std::optional<std::span<const std::byte>> encoded = encode_view(stream, token, view, encoder);
  // The sound the fragments written so far carry: the bytes' own time (the sound read runs ahead of
  // it while the muxer waits for pictures - by up to a second, half of a 3 s measure).
  const std::optional<video::AvMuxer::SentEnds> ends =
      encoder.has_value() ? encoder->sent_ends() : std::optional<video::AvMuxer::SentEnds>{};
  // What this send completes, once it is through (see PcmStream::note_delivered).
  const PcmStream::Delivered completes = completed_by(stream, view, encoded.has_value(), ends);
  const std::optional<TcpSendInfo> before = query_tcp_send_info(client);
  const auto send_started = std::chrono::steady_clock::now();
  const std::size_t sent_bytes = encoded ? encoded->size() : view.bytes();
  // While a send waits on a slow link, what the device acknowledges is still read (each wait wakes
  // within kPollTickMs): what the link carries is counted as it goes, not a whole send at a time.
  constexpr auto kLookEvery = std::chrono::milliseconds(250);
  auto looked = send_started;
  const auto keep_going_and_look = [&] {
    if (const auto now = std::chrono::steady_clock::now(); now - looked >= kLookEvery) {
      looked = now;
      look(stats, acked, stream);
    }
    return keep_going();
  };
  if (!deliver(client, stream, token, view, encoded, keep_going_and_look)) {
    return false;
  }
  const auto send_time =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - send_started);
  // How much of that wait was the network's doing. A send also waits when the
  // device simply has all the audio it can hold and is not reading: that is
  // flow control working, not a delivery problem, and Windows accounts for it
  // separately.
  const std::optional<TcpSendInfo> after = query_tcp_send_info(client);
  const std::uint64_t device_full_ms =
      before && after ? after->receiver_limited_ms - before->receiver_limited_ms : 0;
  const auto network_ms = static_cast<std::uint32_t>(
      static_cast<std::uint64_t>(send_time.count()) -
      std::min<std::uint64_t>(static_cast<std::uint64_t>(send_time.count()), device_full_ms));
  acked.sent({.sound_frames = completes.sound_frames,
              .picture_frames = completes.picture_frames,
              .bytes = sent_bytes,
              .reach = completes.reach});
  if (stream.video() != nullptr && ends.has_value()) {
    stream.video()->note_sent(ends->sound, sent_bytes);  // (link_steps.h)
  }
  note_send(sent_bytes, send_time, device_full_ms);
  stats.note_window(before, after, send_started);
  stats.add(sent_bytes);
  stream.note_delivery_delay(network_ms);
  look(stats, acked, stream);
  // A send that the network held up this long is the usual start of an audible
  // dropout: worth a line in the console.
  if (network_ms >= kSlowSend.count()) {
    // Says which side held it up: the device not reading, or the network.
    const trace::StreamHealth health = stats.take_health();
    trace::stream_health(health);
    log(LogLevel::Info,
        "stream server: the device took {} ms to accept {} bytes of audio (device not reading: {} ms, "
        "network congestion: {} ms, retransmitted: {} bytes, timeouts: {}, round trip: {} ms)",
        send_time.count(), sent_bytes, health.receiver_limited_ms, health.network_limited_ms,
        health.retransmitted_bytes, health.timeouts, health.rtt_ms);
  }
  return true;
}

// At a stream's end, what is still on its way is told as it gets there - briefly: a start may be held on it.
void tell_last_acknowledged(StreamTraceStats& stats, AckedSends& acked, PcmStream& stream) {
  for (auto waited = 0ms; acked.waiting() && waited < kEndAckWait; waited += kAckLook) {
    std::this_thread::sleep_for(kAckLook);
    look(stats, acked, stream);
  }
}

}  // namespace

// Pumps a live stream into the connection until it ends or either side gives up.
void StreamServer::copy_sent_streams(bool on) noexcept {
  g_copy_sent.store(on);
}

std::vector<std::byte> StreamServer::take_spare() noexcept {
  const MutexLock lock(spare_mutex_);
  const auto largest = std::ranges::max_element(
      spares_, {}, [](const std::vector<std::byte>& spare) { return spare.capacity(); });
  return std::move(*largest);
}

void StreamServer::keep_spare(std::vector<std::byte> buffer) noexcept {
  {
    const MutexLock lock(spare_mutex_);
    const auto smallest = std::ranges::min_element(
        spares_, {}, [](const std::vector<std::byte>& spare) { return spare.capacity(); });
    if (buffer.capacity() > smallest->capacity()) {
      std::swap(buffer, *smallest);
    }
  }
  // (the smallest, freed here - after the lock)
}

void StreamServer::serve_stream(SOCKET client, PcmStream& stream, std::size_t head_bytes) {
  if (stream.video() != nullptr) {
    // With a picture this thread makes the whole stream - every frame into its fragment,
    // the sound beside it - at 60 to 100 M cycles a second (the user's cast, 2026-12-02),
    // and the sound never waits for it. Windows' efficiency mode (set as the thread began:
    // right for sound alone, a few M cycles a second) throttles it and may park it on a
    // slow core; on a busy machine the stream then came late ("sometimes audio stutter
    // too, maybe from our system being heavily loaded"). So: not throttled. Its priority
    // stays normal - above the picture's own threads (below normal), level with
    // foobar2000's window: it waits on the socket nearly all the time.
    allow_full_speed_for_this_thread();
  }
  const SentCopy copy(stream);
  const std::uint64_t token = stream.attach_reader();
  const auto keep_going = [this, &stream, token] {
    return !stop_requested_.load() && stream.reader_active(token);
  };
  std::optional<StreamEncoder> encoder;
  start_timeline::reached(start_timeline::Stage::Request);
  const std::vector<std::byte> header = begin_stream(stream, encoder);
  const LentBuffer lent(*this, encoder);
  if (header.empty() || !send_all(client, header, keep_going)) {
    return;  // (an empty header: the stream's picture never started)
  }
  start_timeline::reached(start_timeline::Stage::Header);
  const PcmFormat& format = stream.format();
  trace::stream_start(format.sample_rate, format.channels, format.bits_per_sample);
  StreamTraceStats stats(client, stream);
  AckedSends acked(head_bytes + header.size());
  // The audio is sent, or encoded, straight from the stream's buffer.
  const std::size_t batch_bytes = batch_bytes_of(stream);
  // The read gives up now and then so this loop can notice a stopped server or a
  // vanished device. That must take longer than one paced batch, or every send
  // costs a second, useless wakeup.
  const std::chrono::milliseconds tick =
      std::max<std::chrono::milliseconds>(kReadTick, stream.batch_duration() + kReadTickMargin);
  while (keep_going()) {
    if (stream.video() != nullptr && !send_filler(client, stream, stats, acked, keep_going)) {
      log(LogLevel::Debug, "stream server: device closed the stream connection");
      return;
    }
    // While a start is held on what the device has, its acknowledgments are looked at every few
    // milliseconds - the start is the exception to the coalesced waits.
    const PcmStream::View view =
        stream.peek(token, batch_bytes, acked.waiting() && stream.held_for_start() ? kAckLook : tick);
    look(stats, acked, stream);
    switch (view.status) {
      case PcmStream::ReadStatus::Data:
        if (!send_view(client, stream, token, view, encoder, stats, acked, keep_going)) {
          log(LogLevel::Debug, "stream server: device closed the stream connection");
          return;
        }
        break;
      case PcmStream::ReadStatus::Timeout:
        if (peer_gone(client)) {
          log(LogLevel::Debug, "stream server: device closed the stream connection");
          return;
        }
        break;
      case PcmStream::ReadStatus::End:
        // Orderly end of stream: the device plays out what it has buffered.
        send_encoder_tail(client, encoder, keep_going);
        note_sent_ends(stream, encoder);  // (the tail's fragment counts too)
        shutdown(client, SD_SEND);
        tell_last_acknowledged(stats, acked, stream);
        stream.note_ended();
        return;
      case PcmStream::ReadStatus::Aborted:
      case PcmStream::ReadStatus::Superseded:
        return;
    }
  }
}

}  // namespace foc
