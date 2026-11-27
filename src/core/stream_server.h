// Minimal HTTP/1.1 server that hands audio (and cover art) to Cast devices.
//
// It serves exactly two things, by GET/HEAD: a registered live PcmStream, or a
// registered fixed resource such as a cover image. Every path contains a 128-bit
// random token, so although the socket listens on the LAN, something can only be
// fetched by whoever was given its URL (the Cast device we told to load it).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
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
    std::vector<std::byte> data;
  };

  // Binds and starts listening. `port` 0 picks an ephemeral port. Check ok().
  explicit StreamServer(std::uint16_t port);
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
  // Publishes a fixed resource and returns its URL path ("/art/<token><extension>"),
  // or an empty string if no token could be generated.
  [[nodiscard]] std::string publish_resource(std::shared_ptr<const Resource> resource,
                                             std::string_view extension) FOC_EXCLUDES(mutex_);
  // Reserves a path ("/art/<token>") whose content is supplied later. A request for
  // it is held open until resolve_resource() is called (bounded wait), so a device
  // can be given the URL before the content exists.
  [[nodiscard]] std::string reserve_resource() FOC_EXCLUDES(mutex_);
  // Supplies the content of a reserved path; nullptr means "there is none" (404).
  void resolve_resource(const std::string& path, std::shared_ptr<const Resource> resource)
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
  void serve_stream(SOCKET client, PcmStream& stream);
  [[nodiscard]] std::shared_ptr<PcmStream> find(const std::string& path) FOC_EXCLUDES(mutex_);
  // nullopt: not a resource path. Otherwise the content, or nullptr if the path is
  // (or was) a resource but has nothing to serve. Waits while the path is reserved.
  [[nodiscard]] std::optional<std::shared_ptr<const Resource>> await_resource(const std::string& path)
      FOC_EXCLUDES(mutex_);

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
  };
  std::map<std::string, ResourceSlot, std::less<>> resources_ FOC_GUARDED_BY(mutex_);
  CondVar resource_changed_;
  std::vector<Connection> connections_ FOC_GUARDED_BY(mutex_);

  std::thread accept_thread_;
};

}  // namespace foc
