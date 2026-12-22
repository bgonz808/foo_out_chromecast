#include "net.h"

#include <mstcpip.h>
#include <qos2.h>

#include <Windows.h>

#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <memory>
#include <system_error>

namespace foc {

WinsockSession::WinsockSession() {
  WSADATA data{};
  constexpr WORD kVersion = MAKEWORD(2, 2);
  ok_ = WSAStartup(kVersion, &data) == 0;
}

WinsockSession::~WinsockSession() {
  if (ok_) {
    WSACleanup();
  }
}

void Socket::reset(SOCKET handle) noexcept {
  if (handle_ != kInvalidSocket) {
    closesocket(handle_);
  }
  handle_ = handle;
}

CoalescingTimer::CoalescingTimer() : handle_(CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS)) {}

CoalescingTimer::~CoalescingTimer() {
  if (handle_ != nullptr) {
    CloseHandle(handle_);
  }
}

bool CoalescingTimer::arm(std::chrono::milliseconds delay,
                          std::chrono::milliseconds tolerance) const noexcept {
  if (handle_ == nullptr) {
    return false;
  }
  constexpr LONGLONG kTicksPerMillisecond = 10000;  // the API counts 100 ns units
  LARGE_INTEGER due{};
  due.QuadPart = -(std::max<LONGLONG>(delay.count(), 1) * kTicksPerMillisecond);  // negative: relative
  const auto slack = static_cast<ULONG>(std::clamp<LONGLONG>(tolerance.count(), 0, MAXLONG));
  return SetWaitableTimerEx(handle_, &due, 0, nullptr, nullptr, nullptr, slack) != FALSE;
}

void prefer_efficiency_for_this_thread() noexcept {
  THREAD_POWER_THROTTLING_STATE state{};
  state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
  state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
  state.StateMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
  // Best effort: older systems reject it, and nothing depends on it.
  (void)SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &state, sizeof(state));
}

void allow_full_speed_for_this_thread() noexcept {
  THREAD_POWER_THROTTLING_STATE state{};
  state.Version = THREAD_POWER_THROTTLING_CURRENT_VERSION;
  state.ControlMask = THREAD_POWER_THROTTLING_EXECUTION_SPEED;
  state.StateMask = 0;  // controlled by us, and off
  (void)SetThreadInformation(GetCurrentThread(), ThreadPowerThrottling, &state, sizeof(state));
}

std::optional<TcpSendInfo> query_tcp_send_info(SOCKET socket) noexcept {
  // Version 1 adds how long sending was limited by the receiver and by congestion.
  DWORD version = 1;
  TCP_INFO_v1 info{};
  DWORD returned = 0;
  if (WSAIoctl(socket, SIO_TCP_INFO, &version, sizeof(version), &info, sizeof(info), &returned, nullptr,
               nullptr) != 0) {
    return std::nullopt;
  }
  return TcpSendInfo{.rtt_us = info.RttUs,
                     .bytes_out = info.BytesOut,
                     .bytes_in_flight = info.BytesInFlight,
                     .bytes_retransmitted = info.BytesRetrans,
                     .timeouts = info.TimeoutEpisodes,
                     .receiver_limited_ms = info.SndLimTimeRwin,
                     .network_limited_ms = info.SndLimTimeCwnd,
                     .sender_limited_ms = info.SndLimTimeSnd,
                     .peer_window = info.SndWnd,
                     .congestion_window = info.Cwnd};
}

bool set_send_buffer(SOCKET socket, std::size_t bytes) noexcept {
  const int size = static_cast<int>(std::min<std::size_t>(bytes, INT_MAX));
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the Winsock option interface
  return setsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&size), sizeof(size)) == 0;
}

namespace {

// Windows' QoS library (qwave.dll, and two more behind it) is loaded at first use and
// kept - not with the component: a player that never casts starts without them. One
// QoS handle for the process.
struct Qos {
  HANDLE handle = nullptr;
  decltype(&QOSAddSocketToFlow) add_socket = nullptr;
};

const Qos& media_marking() noexcept {
  static const Qos qos = [] {
    Qos made;
    HMODULE library = LoadLibraryExW(L"qwave.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (library == nullptr) {
      return made;
    }
    // GetProcAddress's untyped result, as video_encoder.cpp does it.
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
    void* const create_found = reinterpret_cast<void*>(GetProcAddress(library, "QOSCreateHandle"));
    void* const add_found = reinterpret_cast<void*>(GetProcAddress(library, "QOSAddSocketToFlow"));
    auto* const create = reinterpret_cast<decltype(&QOSCreateHandle)>(create_found);
    made.add_socket = reinterpret_cast<decltype(&QOSAddSocketToFlow)>(add_found);
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
    QOS_VERSION version{.MajorVersion = 1, .MinorVersion = 0};
    if (create == nullptr || made.add_socket == nullptr || create(&version, &made.handle) == FALSE) {
      made = Qos{};
    }
    return made;
  }();
  return qos;
}

}  // namespace

void prepare_media_marking() noexcept {
  (void)media_marking();
}

bool mark_as_media_traffic(SOCKET socket) noexcept {
  const Qos& qos = media_marking();
  if (qos.handle == nullptr) {
    return false;
  }
  QOS_FLOWID flow = 0;
  return qos.add_socket(qos.handle, socket, nullptr, QOSTrafficTypeAudioVideo, QOS_NON_ADAPTIVE_FLOW,
                        &flow) != FALSE;
}

Event::Event(Reset mode)
    : handle_(CreateEventW(nullptr, mode == Reset::Manual ? TRUE : FALSE, FALSE, nullptr)) {}

Event::~Event() {
  if (handle_ != nullptr) {
    CloseHandle(handle_);
  }
}

void Event::set() const noexcept {
  if (handle_ != nullptr) {
    SetEvent(handle_);
  }
}

void Event::reset() const noexcept {
  if (handle_ != nullptr) {
    ResetEvent(handle_);
  }
}

SocketAddress::SocketAddress(const sockaddr* address, std::size_t length) noexcept {
  if (address != nullptr && length > 0 && length <= sizeof(storage_)) {
    std::memcpy(&storage_, address, length);
    length_ = static_cast<int>(length);
  }
}

// sockaddr_storage exists precisely to be viewed as the concrete sockaddr types;
// these casts are the documented way to use the sockets API.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast)
const sockaddr* SocketAddress::data() const noexcept {
  return reinterpret_cast<const sockaddr*>(&storage_);
}

sockaddr* SocketAddress::mutable_data() noexcept {
  return reinterpret_cast<sockaddr*>(&storage_);
}

std::uint16_t SocketAddress::port() const noexcept {
  if (family() == AF_INET) {
    return ntohs(reinterpret_cast<const sockaddr_in*>(&storage_)->sin_port);
  }
  if (family() == AF_INET6) {
    return ntohs(reinterpret_cast<const sockaddr_in6*>(&storage_)->sin6_port);
  }
  return 0;
}
// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

void SocketAddress::set_length(int length) noexcept {
  length_ = std::clamp(length, 0, capacity());
}

std::string SocketAddress::host() const {
  if (empty()) {
    return {};
  }
  std::array<char, NI_MAXHOST> buffer{};
  const int result = getnameinfo(data(), length_, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr,
                                 0, NI_NUMERICHOST);
  return result == 0 ? std::string(buffer.data()) : std::string();
}

std::string SocketAddress::url_host() const {
  std::string text = host();
  if (family() != AF_INET6 || text.empty()) {
    return text;
  }
  if (const std::size_t zone = text.find('%'); zone != std::string::npos) {
    text.erase(zone);
  }
  return "[" + text + "]";
}

std::vector<SocketAddress> resolve_host(const std::string& host, std::uint16_t port) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;

  addrinfo* raw = nullptr;
  const std::string service = std::to_string(port);
  if (getaddrinfo(host.c_str(), service.c_str(), &hints, &raw) != 0) {
    return {};
  }
  const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> results(raw, &freeaddrinfo);

  std::vector<SocketAddress> addresses;
  for (const addrinfo* entry = results.get(); entry != nullptr; entry = entry->ai_next) {
    const SocketAddress address(entry->ai_addr, entry->ai_addrlen);
    if (!address.empty()) {
      addresses.push_back(address);
    }
  }
  std::ranges::stable_partition(addresses,
                                [](const SocketAddress& address) { return address.family() == AF_INET; });
  return addresses;
}

std::optional<SocketAddress> local_address_toward(const SocketAddress& peer) {
  if (peer.empty()) {
    return std::nullopt;
  }
  // A datagram socket "connected" to the peer: Windows picks the route and the source
  // address, and sends nothing.
  const Socket probe(socket(peer.family(), SOCK_DGRAM, IPPROTO_UDP));
  if (!probe.valid() || connect(probe.get(), peer.data(), peer.length()) != 0) {
    return std::nullopt;
  }
  SocketAddress local;
  int length = SocketAddress::capacity();
  if (getsockname(probe.get(), local.mutable_data(), &length) != 0) {
    return std::nullopt;
  }
  local.set_length(length);
  return local;
}

bool set_non_blocking(SOCKET socket, bool enabled) noexcept {
  u_long mode = enabled ? 1UL : 0UL;
  // FIONBIO expands to a C-style cast over a signed constant inside <WinSock2.h>.
  return ioctlsocket(socket, static_cast<long>(FIONBIO), &mode) == 0;  // NOLINT(google-runtime-int)
}

std::string system_error_text(int code) {
  std::string text = std::system_category().message(code);
  while (!text.empty() &&
         (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '.')) {
    text.pop_back();
  }
  return text + " (" + std::to_string(code) + ")";
}

std::string last_socket_error_text() {
  return system_error_text(WSAGetLastError());
}

std::optional<std::string> random_hex(std::size_t byte_count) {
  std::vector<unsigned char> bytes(byte_count);
  const NTSTATUS status = BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                                          BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (status < 0) {
    return std::nullopt;
  }
  constexpr std::string_view kHexDigits = "0123456789abcdef";
  constexpr unsigned kNibbleMask = 0xF;
  std::string text;
  text.reserve(byte_count * 2);
  for (const unsigned char value : bytes) {
    const unsigned bits = value;
    text.push_back(kHexDigits[(bits >> 4U) & kNibbleMask]);
    text.push_back(kHexDigits[bits & kNibbleMask]);
  }
  return text;
}

std::optional<std::string> sha256_hex(std::span<const std::byte> data) {
  constexpr std::size_t kDigestBytes = 32;
  std::array<unsigned char, kDigestBytes> digest{};
  // BCryptHash takes its input as a non-const pointer but does not modify it, and
  // BCRYPT_SHA256_ALG_HANDLE is a pseudo-handle spelled as a C-style cast.
  // NOLINTBEGIN(cppcoreguidelines-pro-type-const-cast, cppcoreguidelines-pro-type-reinterpret-cast,
  //             cppcoreguidelines-pro-type-cstyle-cast, performance-no-int-to-ptr)
  const NTSTATUS status =
      BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                 const_cast<unsigned char*>(reinterpret_cast<const unsigned char*>(data.data())),
                 static_cast<ULONG>(data.size()), digest.data(), static_cast<ULONG>(digest.size()));
  // NOLINTEND(cppcoreguidelines-pro-type-const-cast, cppcoreguidelines-pro-type-reinterpret-cast,
  //           cppcoreguidelines-pro-type-cstyle-cast, performance-no-int-to-ptr)
  if (status < 0) {
    return std::nullopt;
  }
  constexpr std::string_view kHexDigits = "0123456789abcdef";
  constexpr unsigned kNibbleMask = 0xF;
  std::string text;
  text.reserve(digest.size() * 2);
  for (const unsigned char value : digest) {
    const unsigned bits = value;
    text.push_back(kHexDigits[(bits >> 4U) & kNibbleMask]);
    text.push_back(kHexDigits[bits & kNibbleMask]);
  }
  return text;
}

// The Win32 converters below take an explicit length, so the views need not be
// null-terminated.
// NOLINTBEGIN(bugprone-suspicious-stringview-data-usage)
std::string to_utf8(std::wstring_view text) {
  if (text.empty()) {
    return {};
  }
  const int source_length = static_cast<int>(text.size());
  const int needed =
      WideCharToMultiByte(CP_UTF8, 0, text.data(), source_length, nullptr, 0, nullptr, nullptr);
  if (needed <= 0) {
    return {};
  }
  std::string out(static_cast<std::size_t>(needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), source_length, out.data(), needed, nullptr, nullptr);
  return out;
}

std::wstring to_wide(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  const int source_length = static_cast<int>(text.size());
  const int needed = MultiByteToWideChar(CP_UTF8, 0, text.data(), source_length, nullptr, 0);
  if (needed <= 0) {
    return {};
  }
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), source_length, out.data(), needed);
  return out;
}
// NOLINTEND(bugprone-suspicious-stringview-data-usage)

}  // namespace foc
