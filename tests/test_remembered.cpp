// The remembered devices' identity (core/devices/remembered.h) leaves out when each was last seen:
// a device coming back online, or sighted again, is no reason to rewrite foobar2000's configuration.
#include <array>
#include <cstdint>
#include <string>

#include "core/devices/remembered.h"
#include "testing.h"

namespace {

using foc::remembered_text;
using foc::SeenTimes;

foc::DeviceInfo device(unsigned char id, const char* name, const char* host, std::int64_t seen) {
  foc::DeviceInfo info;
  info.id.bytes.fill(id);
  info.name = name;
  info.model = "Chromecast Ultra";
  info.host = host;
  info.port = 8009;
  info.last_seen = seen;
  return info;
}

FOC_TEST(remembered_a_sighting_alone_keeps_the_identity) {
  const std::array before{device(1, "Living Room TV", "192.168.1.20", 1000)};
  const std::array after{device(1, "Living Room TV", "192.168.1.20", 2000)};
  FOC_CHECK(remembered_text(before, SeenTimes::Omitted) == remembered_text(after, SeenTimes::Omitted));
  // ...while the stored text still carries the new time.
  FOC_CHECK(remembered_text(before, SeenTimes::Included) != remembered_text(after, SeenTimes::Included));
  FOC_CHECK(remembered_text(after, SeenTimes::Included).find("\"seen\":2000") != std::string::npos);
}

FOC_TEST(remembered_renamed_moved_or_new_changes_the_identity) {
  const std::array known{device(1, "Living Room TV", "192.168.1.20", 1000)};
  const std::array renamed{device(1, "Den TV", "192.168.1.20", 1000)};
  const std::array moved{device(1, "Living Room TV", "192.168.1.21", 1000)};
  const std::array two{device(1, "Living Room TV", "192.168.1.20", 1000),
                       device(2, "Kitchen", "192.168.1.30", 5)};
  const std::string identity = remembered_text(known, SeenTimes::Omitted);
  FOC_CHECK(remembered_text(renamed, SeenTimes::Omitted) != identity);
  FOC_CHECK(remembered_text(moved, SeenTimes::Omitted) != identity);
  FOC_CHECK(remembered_text(two, SeenTimes::Omitted) != identity);
}

FOC_TEST(remembered_typed_in_devices_are_not_stored_here) {
  std::array devices{device(1, "Living Room TV", "192.168.1.20", 1000), device(3, "Typed", "10.0.0.5", 0)};
  devices[1].manual = true;
  const std::string text = remembered_text(devices, SeenTimes::Included);
  FOC_CHECK(text.find("Typed") == std::string::npos);
  FOC_CHECK(text.find("Living Room TV") != std::string::npos);
}

}  // namespace
