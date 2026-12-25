// Minimal HTTP/1.1 server that hands audio (and cover art) to Cast devices.
//
// It serves exactly two things, by GET/HEAD: a registered live PcmStream, or a
// registered fixed resource such as a cover image. Every path contains a 128-bit
// random token, so although the socket listens on the LAN, something can only be
// fetched by whoever was given its URL (the Cast device we told to load it).
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "attributes.h"
#include "net.h"
#include "pcm_stream.h"
#include "sync.h"

namespace foc {

class StreamServer {
 public:
  // A fixed blob served with a Content-Length (cover art).
  struct Resource {
    std::string content_type;
    // File extension for its URL, including the dot (".jpg"); may be empty.
    std::string extension;
    // The bytes, and what keeps them: shared with whoever has them already - a track's
    // cover is served from foobar2000's own copy, read once - not copied (~1 MB a track,
    // twice, seen in a page-fault trace).
    std::shared_ptr<const void> keeper;
    std::span<const std::byte> view;
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return view; }
    // Bytes of its own.
    void hold(std::vector<std::byte> own) {
      auto kept = std::make_shared<const std::vector<std::byte>>(std::move(own));
      view = *kept;
      keeper = std::move(kept);
    }
  };

  // Who can connect: anything on the network (a Cast device), or programs on this PC only - the tests,
  // which listen on 127.0.0.1 alone and so never meet Windows Firewall's question.
  enum class Reach : std::uint8_t { Network, ThisPc };

  // Binds and starts listening. `port` 0 picks an ephemeral port. Check ok().
  explicit StreamServer(std::uint16_t port, Reach reach = Reach::Network);

  // The buffer a connection's fragments are built in (the largest by far: a keyframe's
  // second at 2160p is ~5 MB) is the server's, lent to each connection in turn: a skip's
  // new connection takes the one the last left, instead of growing its own again
  // (measured 2026-12-04: 76 MB a minute committed for it while skipping). Two are kept:
  // at a skip the device opens the next stream before it closes the last, and with one
  // kept the second connection grew its own from nothing each skip (6 times in 70 s).
  // Given back with both kept, the smallest of the three goes.
  [[nodiscard]] std::vector<std::byte> take_spare() noexcept FOC_EXCLUDES(spare_mutex_);
  void keep_spare(std::vector<std::byte> buffer) noexcept FOC_EXCLUDES(spare_mutex_);

  // For tests: every stream connection with a picture also writes exactly what it
  // sends to %TEMP%\foo_out_chromecast-sent-<n>.mp4 (n counts connections).
  static void copy_sent_streams(bool on) noexcept;
  ~StreamServer();
  StreamServer(const StreamServer&) = delete;
  StreamServer& operator=(const StreamServer&) = delete;
  StreamServer(StreamServer&&) = delete;
  StreamServer& operator=(StreamServer&&) = delete;

  [[nodiscard]] bool ok() const noexcept { return listener_.valid(); }
  [[nodiscard]] const std::string& error() const noexcept FOC_LIFETIMEBOUND { return error_; }
  [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

  // Publishes a stream and returns its URL path ("/stream/<token>.wav"), or an empty
  // string if no token could be generated.
  [[nodiscard]] std::string publish(std::shared_ptr<PcmStream> stream) FOC_EXCLUDES(mutex_);
  // Publishes a fixed resource and returns its URL path. The path is derived from
  // the content ("/art/<hash><extension>"): the same bytes always get the same URL,
  // different bytes never do. A device may therefore cache it freely, and a changed
  // picture is fetched regardless of what was cached. Publishing the same content
  // again returns the same path; it stays available until withdrawn as many times.
  // Returns an empty string if the content could not be hashed.
  [[nodiscard]] std::string publish_resource(std::shared_ptr<const Resource> resource) FOC_EXCLUDES(mutex_);
  // Reserves a path ("/art/<token>") whose content is supplied later, so a device
  // can be given a URL before the content (and hence its hash) exists. A request
  // for it is held open until resolve_resource() is called (bounded wait), then
  // redirected to the content's own path.
  [[nodiscard]] std::string reserve_resource() FOC_EXCLUDES(mutex_);
  // Supplies the content of a reserved path and returns that content's own path, to
  // be used directly from then on. nullptr means "there is none" (404); returns "".
  std::string resolve_resource(const std::string& path, std::shared_ptr<const Resource> resource)
      FOC_EXCLUDES(mutex_);
  // Withdraws a stream or resource. Connections already serving it finish normally.
  void withdraw(const std::string& path) FOC_EXCLUDES(mutex_);

 private:
  struct Connection {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;  // set by the thread as its last action
  };

  void accept_loop();
  void serve(Socket client);
  void reap_finished(bool all) FOC_EXCLUDES(mutex_);
  // `head_bytes`: the response's head, already sent.
  void serve_stream(SOCKET client, PcmStream& stream, std::size_t head_bytes);
  [[nodiscard]] std::shared_ptr<PcmStream> find(const std::string& path) FOC_EXCLUDES(mutex_);
  // What to answer for a resource path: its content, a redirect to where the content
  // lives, or neither (404).
  struct ResourceAnswer {
    std::shared_ptr<const Resource> resource;
    std::string redirect;
  };
  // nullopt: not a resource path. Waits while the path is reserved.
  [[nodiscard]] std::optional<ResourceAnswer> await_resource(const std::string& path) FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::string publish_locked(std::shared_ptr<const Resource> resource) FOC_REQUIRES(mutex_);
  void release_locked(const std::string& path) FOC_REQUIRES(mutex_);

  WinsockSession winsock_;
  Socket listener_;
  std::uint16_t port_ = 0;
  std::string error_;
  Event stop_event_{Event::Reset::Manual};

  // Polled by connection threads, which must never block indefinitely.
  std::atomic<bool> stop_requested_{false};

  Mutex mutex_;
  std::map<std::string, std::shared_ptr<PcmStream>, std::less<>> streams_ FOC_GUARDED_BY(mutex_);
  struct ResourceSlot {
    std::shared_ptr<const Resource> resource;
    bool pending = false;  // reserved, content not supplied yet
    // For a resolved reservation: the content's own path.
    std::string redirect;
    // Content paths are shared by everyone who published the same bytes.
    std::size_t references = 1;
  };
  std::map<std::string, ResourceSlot, std::less<>> resources_ FOC_GUARDED_BY(mutex_);
  CondVar resource_changed_;
  std::vector<Connection> connections_ FOC_GUARDED_BY(mutex_);
  static constexpr std::size_t kKeptSpares = 2;
  Mutex spare_mutex_;
  std::array<std::vector<std::byte>, kKeptSpares> spares_ FOC_GUARDED_BY(spare_mutex_);

  std::thread accept_thread_;
};

}  // namespace foc
