// The remembered Cast devices as foobar2000's configuration stores them (a JSON array), and the
// list's identity: everything but when each device was last seen. A device coming back online, or
// sighted again, changes only that time - not worth a rewrite of foobar2000's configuration; the
// list is written when its identity changes, and once more as the component stops.
#pragma once

#include <span>
#include <string>

#include "core/discovery.h"

namespace foc {

enum class SeenTimes : bool { Omitted, Included };

// The devices found on the network (typed-in ones live in their own setting) as stored text;
// with SeenTimes::Omitted, the list's identity. Devices in the order given.
[[nodiscard]] std::string remembered_text(std::span<const DeviceInfo> devices, SeenTimes seen);

}  // namespace foc
