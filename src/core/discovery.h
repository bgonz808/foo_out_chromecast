// Finding Cast devices on the local network.
//
// Cast devices (and speaker groups, which appear as separate virtual devices on
// their own port) advertise the DNS-SD service `_googlecast._tcp`. MdnsBrowser
// watches for it through the operating system's mDNS responder; DeviceRegistry is
// the thread-safe directory the rest of the code queries, merging what is on the
// network right now with devices remembered from earlier runs and devices the user
// entered by hand.
#pragma once

#include <array>
#include <chrono>
#include <compare>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "attributes.h"
#include "cast_message.h"
#include "sync.h"

namespace foc {

// Stable 128-bit device identity. For discovered devices this is the UUID the device
// advertises, so it survives renames and address changes.
struct DeviceId {
  std::array<std::uint8_t, 16> bytes{};

  auto operator<=>(const DeviceId&) const = default;

  // Parses 32 hex digits (dashes allowed, as in a UUID).
  [[nodiscard]] static std::optional<DeviceId> from_hex(std::string_view text);
  // Deterministic id for something that has no UUID of its own.
  [[nodiscard]] static DeviceId from_name(std::string_view name);
  [[nodiscard]] std::string to_hex() const;
};

struct DeviceInfo {
  DeviceId id;
  // Friendly name shown to the user ("Living Room speaker").
  std::string name;
  // Model name as advertised ("Chromecast Audio", "Google Cast Group", ...).
  std::string model;
  // Numeric address (preferred) or host name to connect to.
  std::string host;
  std::uint16_t port = kDefaultCastPort;
  // Seen on the network during this run (as opposed to only remembered).
  bool online = false;
  // Entered by the user rather than discovered.
  bool manual = false;
  // When it was last seen on the network (seconds since 1970, UTC); 0: not known (kept
  // with the remembered devices: one not seen for long is of another network, or gone).
  std::int64_t last_seen = 0;
  // What it can do, as it advertises it (its TXT record's "ca"; see kCastVideoOut). None
  // for a device entered by hand or only remembered.
  std::optional<std::uint32_t> capabilities;
};

// The capability bits a Cast device advertises: a screen (video out), and sound out.
inline constexpr std::uint32_t kCastVideoOut = 1U << 0U;
inline constexpr std::uint32_t kCastAudioOut = 1U << 2U;
// The "ca" value (a decimal number); none if it is not one.
[[nodiscard]] std::optional<std::uint32_t> parse_capabilities(std::string_view text) noexcept;
// Whether a picture is worth sending: it has a screen, or what it has is not known.
[[nodiscard]] bool shows_pictures(const DeviceInfo& device) noexcept;

// Raw browser notifications.
struct MdnsEvent {
  enum class Kind : std::uint8_t { Found, Lost };
  Kind kind = Kind::Found;
  // DNS-SD instance name; identifies the advertisement across Found/Lost.
  std::string instance;
  // Valid for Found.
  DeviceInfo device;
};

class MdnsBrowser {
 public:
  using Callback = std::function<void(const MdnsEvent&)>;

  // Starts browsing; `callback` runs on system thread-pool threads.
  explicit MdnsBrowser(Callback callback);
  // Stops browsing. No callback runs after the destructor returns.
  ~MdnsBrowser();
  MdnsBrowser(const MdnsBrowser&) = delete;
  MdnsBrowser& operator=(const MdnsBrowser&) = delete;
  MdnsBrowser(MdnsBrowser&&) = delete;
  MdnsBrowser& operator=(MdnsBrowser&&) = delete;

  [[nodiscard]] bool ok() const noexcept;
  [[nodiscard]] const std::string& error() const noexcept;

  // Opaque; public only so the OS callbacks in the implementation file can name it.
  struct State;

 private:
  std::shared_ptr<State> state_;
};

class DeviceRegistry {
 public:
  using Listener = std::function<void()>;

  DeviceRegistry();
  ~DeviceRegistry();
  DeviceRegistry(const DeviceRegistry&) = delete;
  DeviceRegistry& operator=(const DeviceRegistry&) = delete;
  DeviceRegistry(DeviceRegistry&&) = delete;
  DeviceRegistry& operator=(DeviceRegistry&&) = delete;

  // Starts network discovery (idempotent).
  void start() FOC_EXCLUDES(mutex_);
  // Stops discovery; remembered devices stay listed.
  void stop() FOC_EXCLUDES(mutex_);

  // Called (on an arbitrary thread, without the registry lock held) whenever the
  // device list changes.
  void set_listener(Listener listener) FOC_EXCLUDES(mutex_);

  // Adds devices known from an earlier run; they are listed as offline until seen.
  void add_remembered(const std::vector<DeviceInfo>& devices) FOC_EXCLUDES(mutex_);
  // Replaces the set of user-entered devices. Format, entries separated by ';':
  //   [Name=]host[:port]      e.g. "Kitchen=192.168.1.40; 192.168.1.41:32012"
  void set_manual_devices(std::string_view specification) FOC_EXCLUDES(mutex_);

  // All known devices, sorted by name.
  [[nodiscard]] std::vector<DeviceInfo> devices() const FOC_EXCLUDES(mutex_);
  [[nodiscard]] std::optional<DeviceInfo> find(const DeviceId& id) const FOC_EXCLUDES(mutex_);
  // Like find(), but if the device is not currently online, waits up to `timeout`
  // for discovery to see it. Falls back to the remembered entry.
  [[nodiscard]] std::optional<DeviceInfo> find_online(const DeviceId& id,
                                                      std::chrono::milliseconds timeout) const
      FOC_EXCLUDES(mutex_);

 private:
  void on_mdns_event(const MdnsEvent& event) FOC_EXCLUDES(mutex_);
  void notify() FOC_EXCLUDES(mutex_);
  [[nodiscard]] const DeviceInfo* find_locked(const DeviceId& id) const FOC_REQUIRES(mutex_);

  struct Entry {
    DeviceInfo device;
    // Instance name of the advertisement that produced it; empty if not from mDNS.
    std::string instance;
  };

  mutable Mutex mutex_;
  mutable CondVar changed_;
  std::vector<Entry> entries_ FOC_GUARDED_BY(mutex_);
  std::shared_ptr<const Listener> listener_ FOC_GUARDED_BY(mutex_);
  std::unique_ptr<MdnsBrowser> browser_ FOC_GUARDED_BY(mutex_);
};

// Parses the manual-device specification described at set_manual_devices().
[[nodiscard]] std::vector<DeviceInfo> parse_manual_devices(std::string_view specification);

}  // namespace foc
