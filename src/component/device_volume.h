// Device volume, exposed to foobar2000 the way the SDK intends: as a volume_control
// object for the device. foobar2000 then runs its volume UI in "custom volume" mode,
// showing and stepping the device's own volume instead of applying a gain itself.
//
// Safety rules (think of a Cast device feeding a high-gain amplifier):
//   * The device is the source of truth. Nothing here ever sets a volume on its own,
//     in particular not when a session starts: the device's level is read and
//     reported to foobar2000, never the other way round.
//   * The scale is 0..100 in whole steps, which foobar2000 moves one unit at a
//     time; there is no slider position that jumps to full volume.
//   * One step is 1% of the device's range, which is also the finest change a
//     device acts on (measured: requests below 1% are not told apart). How loud
//     step 1 is depends on the device and what it feeds; "Stream attenuation"
//     is the setting that makes the whole range quieter.
//   * A user-set ceiling ("Device volume limit") bounds every value sent.
#pragma once

#include <SDK/foobar2000.h>

#include <SDK/output.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "core/discovery.h"
#include "core/sync.h"

namespace foc {

// What is known about one device's volume, shared between the output that owns the
// live session and the volume_control objects foobar2000 holds.
class DeviceVolume : public std::enable_shared_from_this<DeviceVolume> {
 public:
  // Sends a level in [0, 1] / a mute state to the device. Installed by the output
  // for as long as its session lives.
  struct Link {
    std::function<void(double)> set_level;
    std::function<void(bool)> set_muted;
  };

  // The state for `device`, created on first use and kept for the process lifetime.
  [[nodiscard]] static std::shared_ptr<DeviceVolume> for_device(const DeviceId& device);

  // ---- output side (any thread)

  void attach(Link link) FOC_EXCLUDES(mutex_);
  void detach() FOC_EXCLUDES(mutex_);
  // What the device reports. Notifies foobar2000 (on the main thread) on change.
  void report(std::optional<double> level, std::optional<bool> muted) FOC_EXCLUDES(mutex_);

  // ---- foobar2000 side (main thread)

  void add_callback(volume_callback* callback);
  void remove_callback(volume_callback* callback);
  // Current step, 0..kSteps. 0 until the device has reported its level.
  [[nodiscard]] int step() const FOC_EXCLUDES(mutex_);
  [[nodiscard]] bool muted() const FOC_EXCLUDES(mutex_);
  // Requests a step / mute state. Ignored while no session is attached: with
  // nothing to confirm it, a remembered value must never be applied later.
  // request_step returns the step now in effect, which may not be the one asked for.
  int request_step(int step) FOC_EXCLUDES(mutex_);
  void request_muted(bool muted) FOC_EXCLUDES(mutex_);

  static constexpr int kSteps = 100;
  // Step <-> the device's own 0..1 level.
  [[nodiscard]] static double level_of_step(int step) noexcept;
  [[nodiscard]] static int step_of_level(double level) noexcept;

  // Main thread: tells foobar2000's listeners what the volume is now.
  void notify(int step);

 private:
  mutable Mutex mutex_;
  std::optional<Link> link_ FOC_GUARDED_BY(mutex_);
  int step_ FOC_GUARDED_BY(mutex_) = 0;
  bool muted_ FOC_GUARDED_BY(mutex_) = false;
  // Touched on the main thread only.
  std::vector<volume_callback*> callbacks_;
};

// The object handed to foobar2000 by output_entry_v2::get_volume_control().
[[nodiscard]] volume_control::ptr make_volume_control(const DeviceId& device);

}  // namespace foc
