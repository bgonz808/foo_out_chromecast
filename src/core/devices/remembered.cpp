#include "core/devices/remembered.h"

#include <utility>

#include "core/json.h"

namespace foc {

std::string remembered_text(std::span<const DeviceInfo> devices, SeenTimes seen) {
  json::Array entries;
  for (const DeviceInfo& device : devices) {
    if (device.manual) {
      continue;  // those live in the setting they were typed into
    }
    json::ObjectBuilder entry;
    entry.add("id", device.id.to_hex())
        .add("name", device.name)
        .add("model", device.model)
        .add("host", device.host)
        .add("port", device.port);
    if (seen == SeenTimes::Included) {
      entry.add("seen", device.last_seen);
    }
    entries.push_back(entry.build());
  }
  return json::serialize(json::Value(std::move(entries)));
}

}  // namespace foc
