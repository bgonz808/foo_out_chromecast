#include "device_volume.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <utility>

#include "core/log.h"
#include "settings.h"

namespace foc {
namespace {

// Highest step the user allows the plugin to send.
int step_limit() {
  return std::clamp(static_cast<int>(settings::device_volume_limit()), 0, DeviceVolume::kSteps);
}

// Holding a volume key speeds it up: single steps at first, then 2, then 3 per tick.
constexpr auto kRepeatWindow = std::chrono::milliseconds(400);  // ticks closer than this count as held
constexpr int kTicksPerSpeed = 6;
constexpr int kMaxSpeed = 3;
// The most one request may raise the volume by, however it was made.
constexpr int kMaxRaise = 5;

// volume_control over a DeviceVolume. foobar2000 drives it from the main thread.
class CastVolumeControl : public volume_control {
 public:
  explicit CastVolumeControl(std::shared_ptr<DeviceVolume> state) : state_(std::move(state)) {}

  void add_callback(volume_callback* callback) override { state_->add_callback(callback); }
  void remove_callback(volume_callback* callback) override { state_->remove_callback(callback); }

  // Whole steps rather than a continuous scale: foobar2000 moves an arbitrary-style
  // volume one unit at a time, so no single gesture goes to full volume.
  style_t getStyle() override {
    log(LogLevel::Debug, "volume control: foobar2000 queried the style");
    return styleArbitrary;
  }

  float scaleGet() override {
    return static_cast<float>(state_->step()) / static_cast<float>(DeviceVolume::kSteps);
  }
  void scaleSet(float value) override { apply(DeviceVolume::step_of_level(static_cast<double>(value))); }

  void arbitrarySet(int value) override { apply(value); }
  int arbitraryGet() override { return state_->step(); }
  int arbitraryGetMin() override { return 0; }
  int arbitraryGetMax() override { return step_limit(); }
  bool arbitraryGetMute() override { return state_->muted(); }
  void arbitrarySetMute(bool value) override {
    log(LogLevel::Debug, "volume control: foobar2000 set mute {}", value);
    state_->request_muted(value);
  }

 private:
  // Turns foobar2000's request into the step actually sent: faster while a key is
  // held, never more than kMaxRaise louder at once. Lowering is not limited.
  void apply(int requested) {
    const int current = state_->step();
    const int delta = requested - current;
    int target = std::min(requested, current + kMaxRaise);
    if (delta == 1 || delta == -1) {
      const auto now = std::chrono::steady_clock::now();
      held_ticks_ = (delta == last_delta_ && now - last_tick_ < kRepeatWindow) ? held_ticks_ + 1 : 0;
      last_tick_ = now;
      target = current + (delta * std::min(1 + (held_ticks_ / kTicksPerSpeed), kMaxSpeed));
    } else {
      held_ticks_ = 0;
    }
    last_delta_ = delta;
    const int applied = state_->request_step(target);
    log(LogLevel::Debug, "volume control: foobar2000 asked for step {}, now {}", requested, applied);
    if (applied != requested) {
      state_->notify(applied);  // foobar2000 assumed its own value; correct it
    }
  }

  const std::shared_ptr<DeviceVolume> state_;
  std::chrono::steady_clock::time_point last_tick_;
  int last_delta_ = 0;
  int held_ticks_ = 0;
};

}  // namespace

double DeviceVolume::level_of_step(int step) noexcept {
  const double fraction = static_cast<double>(std::clamp(step, 0, kSteps)) / static_cast<double>(kSteps);
  return fraction;
}

int DeviceVolume::step_of_level(double level) noexcept {
  const double fraction = std::clamp(level, 0.0, 1.0);
  return std::clamp(static_cast<int>(std::lround(fraction * kSteps)), 0, kSteps);
}

std::shared_ptr<DeviceVolume> DeviceVolume::for_device(const DeviceId& device) {
  static Mutex mutex;
  static std::map<DeviceId, std::shared_ptr<DeviceVolume>> states FOC_GUARDED_BY(mutex);
  const MutexLock lock(mutex);
  std::shared_ptr<DeviceVolume>& state = states[device];
  if (!state) {
    state = std::make_shared<DeviceVolume>();
  }
  return state;
}

void DeviceVolume::attach(Link link) {
  const MutexLock lock(mutex_);
  link_ = std::move(link);
}

void DeviceVolume::detach() {
  const MutexLock lock(mutex_);
  link_.reset();
}

void DeviceVolume::report(std::optional<double> level, std::optional<bool> muted) {
  int step = 0;
  {
    const MutexLock lock(mutex_);
    const int new_step = level ? step_of_level(*level) : step_;
    const bool new_muted = muted.value_or(muted_);
    if (new_step == step_ && new_muted == muted_) {
      return;
    }
    step_ = new_step;
    muted_ = new_muted;
    step = new_step;
  }
  log(LogLevel::Debug, "device volume is {} of {}{}", step, kSteps, muted.value_or(false) ? " (muted)" : "");
  // foobar2000's callbacks belong to its main thread.
  fb2k::inMainThread([self = shared_from_this(), step] { self->notify(step); });
}

void DeviceVolume::notify(int step) {
  // A callback may remove itself; iterate over a copy.
  const std::vector<volume_callback*> targets = callbacks_;
  for (volume_callback* callback : targets) {
    if (std::ranges::find(callbacks_, callback) != callbacks_.end()) {
      callback->on_volume_arbitrary(step);
    }
  }
}

void DeviceVolume::add_callback(volume_callback* callback) {
  callbacks_.push_back(callback);
}

void DeviceVolume::remove_callback(volume_callback* callback) {
  std::erase(callbacks_, callback);
}

int DeviceVolume::step() const {
  const MutexLock lock(mutex_);
  return step_;
}

bool DeviceVolume::muted() const {
  const MutexLock lock(mutex_);
  return muted_;
}

int DeviceVolume::request_step(int step) {
  const int bounded = std::clamp(step, 0, step_limit());
  const MutexLock lock(mutex_);
  if (!link_) {
    return step_;  // no live session: see the header
  }
  step_ = bounded;
  link_->set_level(level_of_step(bounded));
  return bounded;
}

void DeviceVolume::request_muted(bool muted) {
  const MutexLock lock(mutex_);
  if (!link_) {
    return;
  }
  muted_ = muted;
  link_->set_muted(muted);
}

volume_control::ptr make_volume_control(const DeviceId& device) {
  return fb2k::service_new<CastVolumeControl>(DeviceVolume::for_device(device));
}

}  // namespace foc
