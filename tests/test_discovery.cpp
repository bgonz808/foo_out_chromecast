#include <chrono>
#include <vector>

#include "core/discovery.h"
#include "testing.h"

namespace {

using namespace std::chrono_literals;
using foc::DeviceId;
using foc::DeviceInfo;
using foc::DeviceRegistry;

FOC_TEST(device_id_parses_uuid_text) {
  const DeviceId plain = foc::test::value_or_fail(DeviceId::from_hex("0123456789abcdefFEDCBA9876543210"));
  const DeviceId dashed =
      foc::test::value_or_fail(DeviceId::from_hex("01234567-89ab-cdef-fedc-ba9876543210"));
  FOC_CHECK(plain == dashed);
  FOC_CHECK(plain.bytes.front() == 0x01 && plain.bytes.back() == 0x10);
  FOC_CHECK(plain.to_hex() == "0123456789abcdeffedcba9876543210");

  FOC_CHECK(!DeviceId::from_hex("").has_value());
  FOC_CHECK(!DeviceId::from_hex("0123").has_value());
  FOC_CHECK(!DeviceId::from_hex("0123456789abcdefFEDCBA98765432100").has_value());  // 33 digits
  FOC_CHECK(!DeviceId::from_hex("z123456789abcdefFEDCBA9876543210").has_value());
}

FOC_TEST(device_id_from_name_is_stable_and_distinct) {
  FOC_CHECK(DeviceId::from_name("kitchen") == DeviceId::from_name("kitchen"));
  FOC_CHECK(DeviceId::from_name("kitchen") != DeviceId::from_name("kitcheN"));
  FOC_CHECK(DeviceId::from_name("") != DeviceId{});
}

// A device says what it can do in its TXT record's "ca": a speaker or a Chromecast Audio
// has no screen (no bit 0) and is sent no picture; one that does not say is.
FOC_TEST(capabilities_tell_a_screen_apart) {
  using foc::DeviceInfo;
  FOC_CHECK(foc::parse_capabilities("4101") == 4101U);
  FOC_CHECK(foc::parse_capabilities("2052") == 2052U);
  FOC_CHECK(!foc::parse_capabilities(""));
  FOC_CHECK(!foc::parse_capabilities("12a"));
  FOC_CHECK(!foc::parse_capabilities("-1"));
  DeviceInfo screen;
  screen.capabilities = 4101U;  // video out, sound out, ...
  DeviceInfo speaker;
  speaker.capabilities = 2052U;  // sound out, no video out
  const DeviceInfo unknown;
  FOC_CHECK(foc::shows_pictures(screen));
  FOC_CHECK(!foc::shows_pictures(speaker));
  FOC_CHECK(foc::shows_pictures(unknown));
}

FOC_TEST(manual_devices_parse) {
  const std::vector<DeviceInfo> devices = foc::parse_manual_devices(
      " Kitchen = 192.168.1.40 ; 192.168.1.41:32012;;[fe80::1]:8010; den.local ; ::1 ");
  FOC_CHECK(devices.size() == 5);
  if (devices.size() == 5) {
    FOC_CHECK(devices[0].name == "Kitchen" && devices[0].host == "192.168.1.40" && devices[0].port == 8009);
    FOC_CHECK(devices[1].name == "192.168.1.41" && devices[1].port == 32012);
    FOC_CHECK(devices[2].host == "fe80::1" && devices[2].port == 8010);
    FOC_CHECK(devices[3].host == "den.local" && devices[3].port == 8009);
    FOC_CHECK(devices[4].host == "::1" && devices[4].port == 8009);  // bare IPv6 literal, no port
    FOC_CHECK(devices[0].manual && devices[0].id != devices[1].id);
  }
}

FOC_TEST(manual_devices_skip_bad_entries) {
  FOC_CHECK(foc::parse_manual_devices("").empty());
  FOC_CHECK(foc::parse_manual_devices("a:0; b:99999; c:port; [::1; =; Name=").empty());
}

FOC_TEST(registry_merges_remembered_and_manual_devices) {
  DeviceRegistry registry;
  int notifications = 0;
  registry.set_listener([&notifications] { ++notifications; });

  DeviceInfo remembered;
  remembered.id = DeviceId::from_name("speaker");
  remembered.name = "Speaker";
  remembered.host = "10.0.0.9";
  remembered.online = true;  // must be reset: not seen during this run
  registry.add_remembered({remembered});
  registry.set_manual_devices("Bedroom=10.0.0.5");
  FOC_CHECK(notifications == 2);

  const std::vector<DeviceInfo> devices = registry.devices();
  FOC_CHECK(devices.size() == 2);
  FOC_CHECK(devices.size() == 2 && devices[0].name == "Bedroom" && devices[1].name == "Speaker");
  FOC_CHECK(!foc::test::value_or_fail(registry.find(remembered.id)).online);
  FOC_CHECK(!registry.find(DeviceId::from_name("nobody")).has_value());

  // Manual devices resolve immediately; remembered ones after the wait elapses.
  if (!devices.empty()) {
    FOC_CHECK(foc::test::value_or_fail(registry.find_online(devices.front().id, 5s)).host == "10.0.0.5");
  }
  FOC_CHECK(foc::test::value_or_fail(registry.find_online(remembered.id, 20ms)).host == "10.0.0.9");
  FOC_CHECK(!registry.find_online(DeviceId::from_name("nobody"), 20ms).has_value());

  // Replacing the manual list drops the old entries.
  registry.set_manual_devices("");
  FOC_CHECK(registry.devices().size() == 1);
}

}  // namespace
