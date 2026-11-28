// TLS client on top of Schannel (the Windows system TLS stack), with no socket of
// its own: the caller moves ciphertext in and out. That keeps all TLS state on one
// thread and lets the same event loop own the socket.
//
// Certificate validation is deliberately disabled. Cast devices present a
// per-device certificate chained to a Google Cast root that is not in any system
// trust store and carries no host name, so there is nothing a standard validator
// could check. Every Cast sender works this way; the trust boundary is the local
// network. (Cast's optional device-authentication challenge is not implemented.)
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "attributes.h"

namespace foc {

class TlsClient {
 public:
  enum class State : std::uint8_t {
    Idle,         // start() not called yet
    Handshaking,  // negotiating; application data cannot be sent yet
    Established,  // handshake complete
    Closed,       // peer sent close_notify
    Failed        // fatal error; see error()
  };

  TlsClient();
  ~TlsClient();
  TlsClient(const TlsClient&) = delete;
  TlsClient& operator=(const TlsClient&) = delete;
  TlsClient(TlsClient&&) = delete;
  TlsClient& operator=(TlsClient&&) = delete;

  // Forgets the current session so that start() can be used again on a new connection.
  void reset();

  // Begins the handshake; appends the ClientHello to `net_out`.
  [[nodiscard]] bool start(std::wstring_view server_name, std::vector<std::byte>& net_out);

  // Consumes ciphertext received from the peer. Handshake replies are appended to
  // `net_out`, decrypted application data to `plain_out`. Returns false once the
  // session has failed.
  [[nodiscard]] bool receive(std::span<const std::byte> net_in, std::vector<std::byte>& net_out,
                             std::vector<std::byte>& plain_out);

  // Encrypts application data into `net_out`. Only valid when Established.
  [[nodiscard]] bool send(std::span<const std::byte> plain, std::vector<std::byte>& net_out);

  [[nodiscard]] State state() const noexcept;
  [[nodiscard]] const std::string& error() const noexcept FOC_LIFETIMEBOUND;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace foc
