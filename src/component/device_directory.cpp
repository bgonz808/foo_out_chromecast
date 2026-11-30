#include "device_directory.h"

#include <SDK/configStore.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>

#include "core/json.h"
#include "settings.h"

namespace foc {
namespace {

constexpr const char* kRememberedKey = "foo_out_chromecast.devices";
// Cap on what is read back, in case the stored value is damaged.
constexpr std::size_t kMaxRemembered = 64;

std::optional<DeviceInfo> device_from_json(const json::Value& entry) {
  const std::optional<DeviceId> id = DeviceId::from_hex(entry.string_at("id").value_or(""));
  const std::string_view host = entry.string_at("host").value_or("");
  const std::int64_t port = entry.integer_at("port").value_or(0);
  if (!id || host.empty() || port <= 0 || std::cmp_greater(port, std::numeric_limits<std::uint16_t>::max())) {
    return std::nullopt;
  }
  DeviceInfo device;
  device.id = *id;
  device.name = entry.string_at("name").value_or(host);
  device.model = entry.string_at("model").value_or("");
  device.host = host;
  device.port = static_cast<std::uint16_t>(port);
  device.last_seen = entry.integer_at("seen").value_or(0);
  return device;
}

}  // namespace

// A GUID and a DeviceId are both 16 opaque bytes; the mapping only has to be stable.
static_assert(sizeof(GUID) == sizeof(DeviceId::bytes));

GUID guid_from_device_id(const DeviceId& id) noexcept {
  GUID guid{};
  std::memcpy(&guid, id.bytes.data(), sizeof(guid));
  return guid;
}

DeviceId device_id_from_guid(const GUID& guid) noexcept {
  DeviceId id;
  std::memcpy(id.bytes.data(), &guid, sizeof(guid));
  return id;
}

DeviceDirectory& DeviceDirectory::instance() {
  // Leaked on purpose: discovery callbacks and worker threads may still reference
  // it while the process is tearing down.
  static auto* const directory = new DeviceDirectory();  // NOLINT(cppcoreguidelines-owning-memory)
  return *directory;
}

void DeviceDirectory::start() {
  if (std::exchange(running_, true)) {
    return;
  }
  load_remembered();
  refresh_manual_devices();
  registry_.set_listener([this] {
    // Arrives on a discovery thread; foobar2000 wants its callbacks on the main one.
    fb2k::inMainThread([this] { on_devices_changed(); });
  });
  registry_.start();
}

void DeviceDirectory::stop() {
  if (!std::exchange(running_, false)) {
    return;
  }
  registry_.set_listener({});
  registry_.stop();
  save_remembered();
  notify_.clear();
}

void DeviceDirectory::announce_devices() {
  fb2k::inMainThread([this] { on_devices_changed(); });
}

void DeviceDirectory::refresh_manual_devices() {
  const std::string specification = settings::manual_devices();
  {
    const MutexLock lock(mutex_);
    if (specification == manual_specification_) {
      return;
    }
    manual_specification_ = specification;
  }
  registry_.set_manual_devices(specification);
}

void DeviceDirectory::add_notify(output_devices_notify* notify) {
  notify_.push_back(notify);
}

void DeviceDirectory::remove_notify(output_devices_notify* notify) {
  std::erase(notify_, notify);
}

void DeviceDirectory::on_devices_changed() {
  if (!running_) {
    return;  // queued before shutdown, delivered after
  }
  save_remembered();
  // A callback may unregister itself; iterate over a copy.
  const std::vector<output_devices_notify*> targets = notify_;
  for (output_devices_notify* notify : targets) {
    if (std::ranges::find(notify_, notify) != notify_.end()) {
      notify->output_devices_changed();
    }
  }
}

void DeviceDirectory::save_remembered() const {
  json::Array entries;
  for (const DeviceInfo& device : registry_.devices()) {
    if (device.manual) {
      continue;  // those live in the setting they were typed into
    }
    entries.push_back(json::ObjectBuilder()
                          .add("id", device.id.to_hex())
                          .add("name", device.name)
                          .add("model", device.model)
                          .add("host", device.host)
                          .add("port", device.port)
                          .add("seen", device.last_seen)
                          .build());
  }
  const std::string text = json::serialize(json::Value(std::move(entries)));
  fb2k::configStore::get()->setConfigString(kRememberedKey, text.c_str());
}

void DeviceDirectory::load_remembered() {
  const fb2k::stringRef stored = fb2k::configStore::get()->getConfigString(kRememberedKey);
  const std::optional<json::Value> document = json::parse(stored->c_str());
  const json::Array* entries = document ? document->as_array() : nullptr;
  if (entries == nullptr) {
    return;
  }
  std::vector<DeviceInfo> devices;
  for (const json::Value& entry : *entries) {
    if (devices.size() >= kMaxRemembered) {
      break;
    }
    if (std::optional<DeviceInfo> device = device_from_json(entry); device) {
      devices.push_back(std::move(*device));
    }
  }
  registry_.add_remembered(devices);
}

}  // namespace foc
