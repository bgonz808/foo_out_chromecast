// Winsock RAII wrappers and small helpers shared by the Cast control channel and the
// HTTP stream server.
#pragma once

#include <WS2tcpip.h>
#include <WinSock2.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "attributes.h"

namespace foc {

// INVALID_SOCKET, as a typed constant (the macro is a C-style cast of a signed ~0).
// NOLINTNEXTLINE(modernize-use-integer-sign-comparison)
inline constexpr SOCKET kInvalidSocket = INVALID_SOCKET;

// Keeps Winsock initialised for the lifetime of the object (WSAStartup is
// reference-counted by the OS, so any number of these may coexist).
class WinsockSession {
 public:
  WinsockSession();
  ~WinsockSession();
  WinsockSession(const WinsockSession&) = delete;
  WinsockSession& operator=(const WinsockSession&) = delete;
  WinsockSession(WinsockSession&&) = delete;
  WinsockSession& operator=(WinsockSession&&) = delete;

  [[nodiscard]] bool ok() const noexcept { return ok_; }

 private:
  bool ok_ = false;
};

// Owning socket handle.
class Socket {
 public:
  Socket() noexcept = default;
  explicit Socket(SOCKET handle) noexcept : handle_(handle) {}
  ~Socket() { reset(); }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  Socket(Socket&& other) noexcept : handle_(other.release()) {}
  Socket& operator=(Socket&& other) noexcept {
    if (this != &other) {
      reset(other.release());
    }
    return *this;
  }

  [[nodiscard]] bool valid() const noexcept { return handle_ != kInvalidSocket; }
  [[nodiscard]] SOCKET get() const noexcept { return handle_; }
  [[nodiscard]] SOCKET release() noexcept {
    const SOCKET handle = handle_;
    handle_ = kInvalidSocket;
    return handle;
  }
  void reset(SOCKET handle = kInvalidSocket) noexcept;

 private:
  SOCKET handle_ = kInvalidSocket;
};

// Owning Win32 event handle (usable both as a WSAEVENT and with WaitFor*Objects).
class Event {
 public:
  enum class Reset : std::uint8_t { Auto, Manual };

  explicit Event(Reset mode);
  ~Event();
  Event(const Event&) = delete;
  Event& operator=(const Event&) = delete;
  Event(Event&&) = delete;
  Event& operator=(Event&&) = delete;

  [[nodiscard]] bool valid() const noexcept { return handle_ != nullptr; }
  [[nodiscard]] HANDLE get() const noexcept { return handle_; }
  void set() const noexcept;
  void reset() const noexcept;

 private:
  HANDLE handle_ = nullptr;
};

// A one-shot timer whose expiry Windows may delay by up to a stated tolerance, so it
// can be served in the same wakeup as other timers due around that time. An
// ordinary wait timeout has no such slack and costs a wakeup of its own.
class CoalescingTimer {
 public:
  CoalescingTimer();
  ~CoalescingTimer();
  CoalescingTimer(const CoalescingTimer&) = delete;
  CoalescingTimer& operator=(const CoalescingTimer&) = delete;
  CoalescingTimer(CoalescingTimer&&) = delete;
  CoalescingTimer& operator=(CoalescingTimer&&) = delete;

  [[nodiscard]] bool valid() const noexcept { return handle_ != nullptr; }
  [[nodiscard]] HANDLE get() const noexcept { return handle_; }
  // Signals once, between `delay` and `delay + tolerance` from now. Re-arming
  // replaces any earlier setting. False if the timer could not be set.
  [[nodiscard]] bool arm(std::chrono::milliseconds delay, std::chrono::milliseconds tolerance) const noexcept;

 private:
  HANDLE handle_ = nullptr;
};

// Marks the calling thread as background work: the scheduler may run it on
// efficiency cores at a lower clock. For threads with no latency to protect.
void prefer_efficiency_for_this_thread() noexcept;
// Undoes that for the calling thread: it runs at full speed whatever Windows would save.
void allow_full_speed_for_this_thread() noexcept;

// What Windows knows about the sending side of one TCP connection. The counters
// are totals since the connection was made.
struct TcpSendInfo {
  std::uint32_t rtt_us = 0;               // smoothed round-trip time
  std::uint64_t bytes_out = 0;            // handed to the network so far
  std::uint32_t bytes_in_flight = 0;      // of those, not yet acknowledged by the peer
  std::uint64_t bytes_retransmitted = 0;  // packet loss on the way
  std::uint32_t timeouts = 0;             // retransmission timeouts: loss bad enough to stall
  std::uint64_t receiver_limited_ms = 0;  // held up because the peer was not reading
  std::uint64_t network_limited_ms = 0;   // held up by congestion control (loss, a slow path)
  std::uint64_t sender_limited_ms = 0;    // held up on this side: its send buffer, or nothing to send
  std::uint32_t peer_window = 0;          // the receive window the peer last advertised
  std::uint32_t congestion_window = 0;
};
// Empty if the system cannot report it.
[[nodiscard]] std::optional<TcpSendInfo> query_tcp_send_info(SOCKET socket) noexcept;
// A fixed send buffer: Windows' own sizing of it (dynamic send buffering) is off from then on.
bool set_send_buffer(SOCKET socket, std::size_t bytes) noexcept;

// Asks Windows to treat what this connected socket sends as audio/video: priority
// over bulk traffic on Wi-Fi (WMM) and a matching DSCP mark. Best effort.
bool mark_as_media_traffic(SOCKET socket) noexcept;
// Loads what mark_as_media_traffic() needs (Windows' QoS library: some 20 ms the first
// time), so that the first stream does not wait for it between its header and its
// first sound. Call where nothing waits: the stream server does, as its thread starts.
void prepare_media_marking() noexcept;

// A resolved IPv4/IPv6 endpoint.
class SocketAddress {
 public:
  SocketAddress() noexcept = default;
  // Copies `length` bytes of a sockaddr; an oversized length yields an empty address.
  SocketAddress(const sockaddr* address, std::size_t length) noexcept;

  [[nodiscard]] bool empty() const noexcept { return length_ == 0; }
  [[nodiscard]] int family() const noexcept { return storage_.ss_family; }
  [[nodiscard]] const sockaddr* data() const noexcept FOC_LIFETIMEBOUND;
  [[nodiscard]] sockaddr* mutable_data() noexcept FOC_LIFETIMEBOUND;
  [[nodiscard]] int length() const noexcept { return length_; }
  [[nodiscard]] static constexpr int capacity() noexcept {
    return static_cast<int>(sizeof(sockaddr_storage));
  }
  void set_length(int length) noexcept;

  [[nodiscard]] std::uint16_t port() const noexcept;
  // Numeric host, e.g. "192.168.1.20" or "fe80::1%12". Empty on failure.
  [[nodiscard]] std::string host() const;
  // Host formatted for use in a URL authority: IPv6 literals are bracketed and a
  // zone id, which has no portable URL form, is dropped.
  [[nodiscard]] std::string url_host() const;

 private:
  sockaddr_storage storage_{};
  int length_ = 0;
};

// Blocking name resolution (numeric literals resolve without a lookup).
// IPv4 results are ordered first: Cast devices are far more reliably reachable
// over IPv4 on home networks.
[[nodiscard]] std::vector<SocketAddress> resolve_host(const std::string& host, std::uint16_t port);

[[nodiscard]] bool set_non_blocking(SOCKET socket, bool enabled) noexcept;

// This computer's address toward `peer` as the routes are now (what a new connection
// to it would come from). Nothing is sent. None if there is no route.
[[nodiscard]] std::optional<SocketAddress> local_address_toward(const SocketAddress& peer);

// Human-readable text for a Winsock / Win32 error code.
[[nodiscard]] std::string system_error_text(int code);
[[nodiscard]] std::string last_socket_error_text();

// Cryptographically random bytes (BCryptGenRandom) rendered as lowercase hex.
// Returns nullopt if the system RNG fails.
[[nodiscard]] std::optional<std::string> random_hex(std::size_t byte_count);

// SHA-256 of `data` as lowercase hex (system crypto). nullopt if hashing fails.
[[nodiscard]] std::optional<std::string> sha256_hex(std::span<const std::byte> data);

[[nodiscard]] std::string to_utf8(std::wstring_view text);
[[nodiscard]] std::wstring to_wide(std::string_view text);

}  // namespace foc
