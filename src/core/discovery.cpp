#include "discovery.h"

#include <WS2tcpip.h>
#include <WinSock2.h>

#include <Windows.h>

#include <WinDNS.h>

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>
#include <utility>

#include "log.h"
#include "net.h"

namespace foc {
namespace {

using namespace std::chrono_literals;

constexpr std::wstring_view kServiceQuery = L"_googlecast._tcp.local";
constexpr std::string_view kServiceSuffix = "._googlecast.";
// The responder repeats announcements; do not re-resolve an instance more often.
constexpr auto kResolveInterval = 10s;

constexpr std::string_view kHexDigits = "0123456789abcdef";
constexpr unsigned kNibbleBits = 4;
constexpr unsigned kNibbleMask = 0xF;
constexpr int kHexLetterOffset = 10;

std::optional<unsigned> hex_value(char ch) noexcept {
  if (ch >= '0' && ch <= '9') {
    return static_cast<unsigned>(ch - '0');
  }
  if (ch >= 'a' && ch <= 'f') {
    return static_cast<unsigned>(ch - 'a' + kHexLetterOffset);
  }
  if (ch >= 'A' && ch <= 'F') {
    return static_cast<unsigned>(ch - 'A' + kHexLetterOffset);
  }
  return std::nullopt;
}

std::string_view trim(std::string_view text FOC_LIFETIMEBOUND) noexcept {
  // (By hand, not the C runtime's: in the release that is the player's, with its locale.)
  const auto is_space = [](char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
  };
  while (!text.empty() && is_space(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && is_space(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

std::string format_ipv4(IP4_ADDRESS address) {
  sockaddr_in socket_address{};
  socket_address.sin_family = AF_INET;
  socket_address.sin_addr.s_addr = address;  // already in network byte order
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): sockaddr family view
  return SocketAddress(reinterpret_cast<const sockaddr*>(&socket_address), sizeof(socket_address)).host();
}

struct RecordListDeleter {
  void operator()(DNS_RECORDW* records) const noexcept { DnsRecordListFree(records, DnsFreeRecordList); }
};
using RecordList = std::unique_ptr<DNS_RECORDW, RecordListDeleter>;

struct InstanceDeleter {
  void operator()(DNS_SERVICE_INSTANCE* instance) const noexcept { DnsServiceFreeInstance(instance); }
};
using ServiceInstance = std::unique_ptr<DNS_SERVICE_INSTANCE, InstanceDeleter>;

// Looks up a TXT property of a resolved service instance.
std::string txt_value(const DNS_SERVICE_INSTANCE& instance, std::wstring_view key) {
  if (instance.keys == nullptr || instance.values == nullptr) {
    return {};
  }
  const std::span<const PWSTR> keys(instance.keys, instance.dwPropertyCount);
  const std::span<const PWSTR> values(instance.values, instance.dwPropertyCount);
  for (std::size_t index = 0; index < keys.size(); ++index) {
    if (keys[index] != nullptr && values[index] != nullptr && key == keys[index]) {
      return to_utf8(values[index]);
    }
  }
  return {};
}

}  // namespace

std::optional<std::uint32_t> parse_capabilities(std::string_view text) noexcept {
  constexpr std::size_t kMostDigits = 10;
  constexpr std::uint64_t kBase = 10;
  if (text.empty() || text.size() > kMostDigits) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  for (const char digit : text) {
    if (digit < '0' || digit > '9') {
      return std::nullopt;
    }
    value = (value * kBase) + static_cast<std::uint64_t>(digit - '0');
  }
  if (value > std::numeric_limits<std::uint32_t>::max()) {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>(value);
}

bool shows_pictures(const DeviceInfo& device) noexcept {
  return !device.capabilities || (*device.capabilities & kCastVideoOut) != 0;
}

namespace {

// "Living-Room-1234._googlecast._tcp.local" -> "Living-Room-1234"
std::string instance_label(std::string_view instance) {
  return std::string(instance.substr(0, instance.find(kServiceSuffix)));
}

DeviceInfo describe(const DNS_SERVICE_INSTANCE& instance, std::string_view instance_name) {
  DeviceInfo device;
  device.name = txt_value(instance, L"fn");
  if (device.name.empty()) {
    device.name = instance_label(instance_name);
  }
  device.model = txt_value(instance, L"md");
  device.capabilities = parse_capabilities(txt_value(instance, L"ca"));
  device.port = instance.wPort != 0 ? instance.wPort : kDefaultCastPort;
  device.online = true;

  // The advertised UUID is the identity; fall back to the instance name.
  device.id = DeviceId::from_hex(txt_value(instance, L"id")).value_or(DeviceId::from_name(instance_name));

  // Prefer the IPv4 literal: no further lookup needed and no IPv6 scope pitfalls.
  if (instance.ip4Address != nullptr) {
    device.host = format_ipv4(*instance.ip4Address);
  }
  if (device.host.empty() && instance.pszHostName != nullptr) {
    // Windows often reports only the mDNS host name. Resolve it now, once, so that
    // starting playback later does not pay for the lookup (it can take seconds).
    device.host = to_utf8(instance.pszHostName);
    const std::vector<SocketAddress> addresses = resolve_host(device.host, device.port);
    if (!addresses.empty() && !addresses.front().host().empty()) {
      device.host = addresses.front().host();
    }
  }
  return device;
}

}  // namespace

// ------------------------------------------------------------------ DeviceId

std::optional<DeviceId> DeviceId::from_hex(std::string_view text) {
  DeviceId id;
  std::size_t nibbles = 0;
  for (const char ch : text) {
    if (ch == '-') {
      continue;
    }
    const std::optional<unsigned> value = hex_value(ch);
    if (!value || nibbles >= id.bytes.size() * 2) {
      return std::nullopt;
    }
    std::uint8_t& byte = id.bytes.at(nibbles / 2);
    byte = static_cast<std::uint8_t>((static_cast<unsigned>(byte) << kNibbleBits) | *value);
    ++nibbles;
  }
  if (nibbles != id.bytes.size() * 2) {
    return std::nullopt;
  }
  return id;
}

DeviceId DeviceId::from_name(std::string_view name) {
  // Two independent 64-bit FNV-1a hashes; identity only, not security.
  constexpr std::uint64_t kPrime = 0x100000001B3ULL;
  constexpr std::array<std::uint64_t, 2> kSeeds{0xCBF29CE484222325ULL, 0x84222325CBF29CE4ULL};
  constexpr unsigned kBitsPerByte = 8;
  constexpr std::uint64_t kByteMask = 0xFF;
  DeviceId id;
  auto out = id.bytes.begin();
  for (const std::uint64_t seed : kSeeds) {
    std::uint64_t hash = seed;
    for (const char ch : name) {
      hash = (hash ^ static_cast<unsigned char>(ch)) * kPrime;
    }
    for (unsigned index = 0; index < sizeof(hash); ++index) {
      *out++ = static_cast<std::uint8_t>((hash >> (index * kBitsPerByte)) & kByteMask);
    }
  }
  return id;
}

std::string DeviceId::to_hex() const {
  std::string text;
  text.reserve(bytes.size() * 2);
  for (const std::uint8_t byte : bytes) {
    const unsigned bits = byte;
    text.push_back(kHexDigits[(bits >> kNibbleBits) & kNibbleMask]);
    text.push_back(kHexDigits[bits & kNibbleMask]);
  }
  return text;
}

// ------------------------------------------------------------------ MdnsBrowser

struct MdnsBrowser::State {
  // Serialises callbacks against each other and against shutdown: once `stopped`
  // is set under this lock, no user callback is running or will run.
  Mutex mutex;
  bool stopped FOC_GUARDED_BY(mutex) = false;
  std::map<std::string, std::chrono::steady_clock::time_point, std::less<>> resolved FOC_GUARDED_BY(mutex);

  // Name resolution in the callbacks needs Winsock for as long as they can run.
  WinsockSession winsock;
  Callback callback;
  DNS_SERVICE_CANCEL cancel{};
  bool browsing = false;
  std::string error;
};

namespace {

using StateHandle = std::shared_ptr<MdnsBrowser::State>;

// The OS APIs carry one untyped context pointer. Each asynchronous operation gets a
// heap-allocated shared_ptr copy, so the state outlives any late callback.
StateHandle* make_context(const StateHandle& state) {
  // Ownership passes to the OS callback, which receives it as a void*.
  return new StateHandle(state);  // NOLINT(cppcoreguidelines-owning-memory)
}

void WINAPI on_resolved(DWORD status, PVOID context, PDNS_SERVICE_INSTANCE raw_instance);

void resolve_instance(const StateHandle& state, const std::wstring& instance_name) {
  DNS_SERVICE_RESOLVE_REQUEST request{};
  request.Version = DNS_QUERY_REQUEST_VERSION1;
  request.InterfaceIndex = 0;
  std::wstring name = instance_name;  // the API wants a mutable string
  request.QueryName = name.data();
  request.pResolveCompletionCallback = &on_resolved;
  StateHandle* context = make_context(state);
  request.pQueryContext = context;

  DNS_SERVICE_CANCEL cancel{};
  if (DnsServiceResolve(&request, &cancel) != DNS_REQUEST_PENDING) {
    delete context;  // NOLINT(cppcoreguidelines-owning-memory): no callback will run
  }
}

void WINAPI on_resolved(DWORD status, PVOID context, PDNS_SERVICE_INSTANCE raw_instance) {
  const ServiceInstance instance(raw_instance);
  // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): completes the hand-off made in make_context
  const std::unique_ptr<StateHandle> state(static_cast<StateHandle*>(context));
  if (status != ERROR_SUCCESS || !instance || !state || instance->pszInstanceName == nullptr) {
    return;
  }
  MdnsEvent event;
  event.kind = MdnsEvent::Kind::Found;
  event.instance = to_utf8(instance->pszInstanceName);
  event.device = describe(*instance, event.instance);
  if (event.device.host.empty()) {
    return;
  }
  const MutexLock lock((*state)->mutex);
  if (!(*state)->stopped) {
    (*state)->callback(event);
  }
}

void on_instance_record(const StateHandle& state, const DNS_RECORDW& record) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): DNS_RECORD is a tagged union keyed by wType
  const wchar_t* const target = record.Data.PTR.pNameHost;
  if (target == nullptr) {
    return;
  }
  const std::wstring instance_name = target;
  std::string instance = to_utf8(instance_name);
  bool resolve = false;
  {
    const MutexLock lock(state->mutex);
    if (state->stopped) {
      return;
    }
    if (record.dwTtl == 0) {
      // Goodbye packet: the device is leaving the network.
      state->resolved.erase(instance);
      state->callback(
          MdnsEvent{.kind = MdnsEvent::Kind::Lost, .instance = std::move(instance), .device = {}});
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto [entry, inserted] = state->resolved.try_emplace(instance, now);
    resolve = inserted || now - entry->second >= kResolveInterval;
    if (resolve) {
      entry->second = now;
    }
  }
  if (resolve) {
    resolve_instance(state, instance_name);
  }
}

void WINAPI on_browse(PVOID context, PDNS_QUERY_RESULT result) {
  if (result == nullptr) {
    return;
  }
  const RecordList records(result->pQueryRecords);
  const auto* state = static_cast<const StateHandle*>(context);
  if (result->QueryStatus != ERROR_SUCCESS || state == nullptr) {
    return;
  }
  for (const DNS_RECORDW* record = records.get(); record != nullptr; record = record->pNext) {
    if (record->wType == DNS_TYPE_PTR) {
      on_instance_record(*state, *record);
    }
  }
}

}  // namespace

MdnsBrowser::MdnsBrowser(Callback callback) : state_(std::make_shared<State>()) {
  state_->callback = std::move(callback);

  DNS_SERVICE_BROWSE_REQUEST request{};
  request.Version = DNS_QUERY_REQUEST_VERSION2;
  request.InterfaceIndex = 0;  // all interfaces
  request.QueryName = kServiceQuery.data();
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): callback flavour selected by Version
  request.pBrowseCallbackV2 = &on_browse;
  // The browse context is never freed: the API does not promise that cancelling
  // waits for in-flight callbacks, and one pointer per browser is a fair price for
  // never touching freed memory.
  request.pQueryContext = make_context(state_);

  const DNS_STATUS status = DnsServiceBrowse(&request, &state_->cancel);
  if (status == DNS_REQUEST_PENDING) {
    state_->browsing = true;
  } else {
    state_->error = "DnsServiceBrowse failed: " + system_error_text(static_cast<int>(status));
    log(LogLevel::Error, "device discovery unavailable: {}", state_->error);
  }
}

MdnsBrowser::~MdnsBrowser() {
  {
    const MutexLock lock(state_->mutex);
    state_->stopped = true;
  }
  if (state_->browsing) {
    DnsServiceBrowseCancel(&state_->cancel);
  }
}

bool MdnsBrowser::ok() const noexcept {
  return state_->browsing;
}

const std::string& MdnsBrowser::error() const noexcept {
  return state_->error;
}

// ------------------------------------------------------------------ manual devices

namespace {

struct HostPort {
  std::string_view host;
  std::string_view port;  // empty when not given
};

// Splits "host[:port]". An IPv6 literal must be bracketed to carry a port; a bare
// one (more than one colon) is taken whole.
std::optional<HostPort> split_host_port(std::string_view item) {
  if (item.starts_with('[')) {
    const std::size_t close = item.find(']');
    if (close == std::string_view::npos) {
      return std::nullopt;
    }
    const std::string_view rest = item.substr(close + 1);
    return HostPort{.host = item.substr(1, close - 1),
                    .port = rest.starts_with(':') ? rest.substr(1) : std::string_view()};
  }
  const std::size_t colon = item.find(':');
  if (colon != std::string_view::npos && item.find(':', colon + 1) == std::string_view::npos) {
    return HostPort{.host = item.substr(0, colon), .port = item.substr(colon + 1)};
  }
  return HostPort{.host = item, .port = {}};
}

std::optional<std::uint16_t> parse_port(std::string_view text) {
  if (text.empty()) {
    return kDefaultCastPort;
  }
  std::uint16_t port = 0;
  const char* const first = text.data();
  const char* const last = first + text.size();  // NOLINT(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  const auto [end, error] = std::from_chars(first, last, port);
  if (error != std::errc{} || end != last || port == 0) {
    return std::nullopt;
  }
  return port;
}

// Parses one "[Name=]host[:port]" entry.
std::optional<DeviceInfo> parse_manual_device(std::string_view item) {
  std::string_view name;
  if (const std::size_t equals = item.find('='); equals != std::string_view::npos) {
    name = trim(item.substr(0, equals));
    item = trim(item.substr(equals + 1));
  }
  const std::optional<HostPort> parts = split_host_port(item);
  if (!parts || parts->host.empty()) {
    return std::nullopt;
  }
  const std::optional<std::uint16_t> port = parse_port(parts->port);
  if (!port) {
    return std::nullopt;
  }
  DeviceInfo device;
  device.host = std::string(parts->host);
  device.port = *port;
  device.name = name.empty() ? device.host : std::string(name);
  device.model = "manual";
  device.manual = true;
  device.id = DeviceId::from_name("manual:" + device.host + ":" + std::to_string(*port));
  return device;
}

}  // namespace

std::vector<DeviceInfo> parse_manual_devices(std::string_view specification) {
  std::vector<DeviceInfo> devices;
  while (!specification.empty()) {
    const std::size_t separator = specification.find(';');
    const std::string_view item = trim(specification.substr(0, separator));
    specification =
        separator == std::string_view::npos ? std::string_view() : specification.substr(separator + 1);
    if (std::optional<DeviceInfo> device = parse_manual_device(item); device) {
      devices.push_back(std::move(*device));
    }
  }
  return devices;
}

// ------------------------------------------------------------------ DeviceRegistry

DeviceRegistry::DeviceRegistry() = default;

DeviceRegistry::~DeviceRegistry() {
  stop();
}

void DeviceRegistry::start() {
  {
    const MutexLock lock(mutex_);
    if (browser_) {
      return;
    }
  }
  // Created outside the lock: its callbacks take the lock.
  auto browser = std::make_unique<MdnsBrowser>([this](const MdnsEvent& event) { on_mdns_event(event); });
  std::unique_ptr<MdnsBrowser> surplus;
  {
    const MutexLock lock(mutex_);
    if (browser_) {
      surplus = std::move(browser);  // lost a race with another start()
    } else {
      browser_ = std::move(browser);
    }
  }
}

void DeviceRegistry::stop() {
  std::unique_ptr<MdnsBrowser> browser;
  {
    const MutexLock lock(mutex_);
    browser = std::move(browser_);
  }
  // Destroyed outside the lock: the destructor waits for callbacks, which take it.
  browser.reset();
}

void DeviceRegistry::set_listener(Listener listener) {
  auto shared = listener ? std::make_shared<const Listener>(std::move(listener)) : nullptr;
  const MutexLock lock(mutex_);
  listener_ = std::move(shared);
}

void DeviceRegistry::notify() {
  std::shared_ptr<const Listener> listener;
  {
    const MutexLock lock(mutex_);
    listener = listener_;
  }
  changed_.notify_all();
  if (listener) {
    (*listener)();
  }
}

const DeviceInfo* DeviceRegistry::find_locked(const DeviceId& id) const {
  const auto found =
      std::ranges::find_if(entries_, [&id](const Entry& entry) { return entry.device.id == id; });
  return found != entries_.end() ? &found->device : nullptr;
}

void DeviceRegistry::add_remembered(const std::vector<DeviceInfo>& devices) {
  {
    const MutexLock lock(mutex_);
    for (const DeviceInfo& device : devices) {
      if (find_locked(device.id) == nullptr) {
        Entry entry{.device = device, .instance = {}};
        entry.device.online = false;
        entry.device.manual = false;
        entries_.push_back(std::move(entry));
      }
    }
  }
  notify();
}

void DeviceRegistry::set_manual_devices(std::string_view specification) {
  std::vector<DeviceInfo> manual = parse_manual_devices(specification);
  {
    const MutexLock lock(mutex_);
    std::erase_if(entries_, [](const Entry& entry) { return entry.device.manual; });
    for (DeviceInfo& device : manual) {
      if (find_locked(device.id) == nullptr) {
        entries_.push_back(Entry{.device = std::move(device), .instance = {}});
      }
    }
  }
  notify();
}

void DeviceRegistry::on_mdns_event(const MdnsEvent& event) {
  bool changed = false;
  {
    const MutexLock lock(mutex_);
    if (event.kind == MdnsEvent::Kind::Lost) {
      for (Entry& entry : entries_) {
        if (entry.instance == event.instance && entry.device.online) {
          entry.device.online = false;
          changed = true;
        }
      }
    } else {
      const auto found = std::ranges::find_if(
          entries_, [&event](const Entry& entry) { return entry.device.id == event.device.id; });
      const std::int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                   std::chrono::system_clock::now().time_since_epoch())
                                   .count();
      if (found == entries_.end()) {
        entries_.push_back(Entry{.device = event.device, .instance = event.instance});
        entries_.back().device.last_seen = now;
        changed = true;
        log(LogLevel::Info, "found Cast device \"{}\" ({}) at {}:{}", event.device.name, event.device.model,
            event.device.host, event.device.port);
      } else {
        const DeviceInfo& known = found->device;
        changed = !known.online || known.name != event.device.name || known.host != event.device.host ||
                  known.port != event.device.port || known.model != event.device.model;
        found->device = event.device;
        found->device.last_seen = now;
        found->instance = event.instance;
      }
    }
  }
  if (changed) {
    notify();
  }
}

std::vector<DeviceInfo> DeviceRegistry::devices() const {
  std::vector<DeviceInfo> result;
  {
    const MutexLock lock(mutex_);
    result.reserve(entries_.size());
    std::ranges::transform(entries_, std::back_inserter(result), &Entry::device);
  }
  std::ranges::sort(result, [](const DeviceInfo& left, const DeviceInfo& right) {
    return std::tie(left.name, left.id) < std::tie(right.name, right.id);
  });
  return result;
}

std::optional<DeviceInfo> DeviceRegistry::find(const DeviceId& id) const {
  const MutexLock lock(mutex_);
  const DeviceInfo* device = find_locked(id);
  return device != nullptr ? std::optional<DeviceInfo>(*device) : std::nullopt;
}

std::optional<DeviceInfo> DeviceRegistry::find_online(const DeviceId& id,
                                                      std::chrono::milliseconds timeout) const {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  MutexLock lock(mutex_);
  while (true) {
    const DeviceInfo* device = find_locked(id);
    if (device != nullptr && (device->online || device->manual)) {
      return *device;
    }
    if (!changed_.wait_until(lock, deadline)) {
      // Not seen in time; a remembered address is still worth a try.
      device = find_locked(id);
      return device != nullptr ? std::optional<DeviceInfo>(*device) : std::nullopt;
    }
  }
}

}  // namespace foc
