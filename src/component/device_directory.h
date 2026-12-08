// The component's view of the Cast devices: one process-wide DeviceRegistry plus
// what foobar2000 needs around it - device ids as GUIDs, the remembered-device list
// in the configuration store, and "device list changed" notifications delivered on
// the main thread.
#pragma once

#include <SDK/foobar2000.h>

#include <string>
#include <vector>

#include "core/discovery.h"
#include "core/sync.h"

namespace foc {

[[nodiscard]] GUID guid_from_device_id(const DeviceId& id) noexcept;
[[nodiscard]] DeviceId device_id_from_guid(const GUID& guid) noexcept;

class DeviceDirectory {
 public:
  [[nodiscard]] static DeviceDirectory& instance();

  // Called from initquit, on the main thread.
  void start();
  void stop();

  [[nodiscard]] DeviceRegistry& registry() noexcept FOC_LIFETIMEBOUND { return registry_; }

  // Tells foobar2000 (on its main thread) to look at this output's devices again.
  // Safe from any thread.
  void announce_devices();
  // Re-reads the user-entered device list if the setting changed.
  void refresh_manual_devices() FOC_EXCLUDES(mutex_);

  // Main thread only (foobar2000 contract for output_entry_v3).
  void add_notify(output_devices_notify* notify);
  void remove_notify(output_devices_notify* notify);

 private:
  DeviceDirectory() = default;

  // When the remembered devices are written: on a change only if more than when they were seen
  // changed (a device back online or sighted again is no reason to rewrite foobar2000's
  // configuration); as the component stops, if anything at all differs from what is stored.
  enum class Save : bool { IfChanged, AtStop };

  void on_devices_changed();
  void save_remembered(Save when);
  void load_remembered();

  DeviceRegistry registry_;
  // Touched on the main thread only.
  std::vector<output_devices_notify*> notify_;
  std::string saved_identity_;  // what is stored, without the seen times
  std::string saved_text_;      // what is stored
  bool running_ = false;

  Mutex mutex_;
  std::string manual_specification_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc
