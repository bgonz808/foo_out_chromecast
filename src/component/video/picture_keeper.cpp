#include "picture_keeper.h"

#include <SDK/foobar2000.h>

#include <chrono>
#include <memory>
#include <utility>

#include "core/sync.h"
#include "core/timing/delays.h"
#include "video_pipeline.h"

namespace foc {

PictureKeeper& PictureKeeper::instance() {
  static PictureKeeper keeper;
  return keeper;
}

std::unique_ptr<VideoPipeline> PictureKeeper::take(const Key& key) {
  std::unique_ptr<VideoPipeline> kept;
  bool fits = false;
  {
    const MutexLock lock(mutex_);
    kept = std::move(kept_);
    fits = kept != nullptr && key_.visualiser == key.visualiser && key_.format == key.format &&
           key_.on_demand == key.on_demand;
  }
  if (kept == nullptr || !fits || kept->failed() || kept->resting()) {
    return nullptr;  // (one that does not fit ends here, outside the lock)
  }
  kept->adopt();
  return kept;
}

void PictureKeeper::keep(std::unique_ptr<VideoPipeline> pipeline, const Key& key) noexcept {
  if (pipeline == nullptr) {
    return;
  }
  const bool wanted = delays::get(delays::Delay::PictureAfterOutput) > std::chrono::milliseconds(0) &&
                      !core_api::is_shutting_down() && !pipeline->failed() && !pipeline->resting();
  if (!wanted) {
    return;  // it goes with its output
  }
  pipeline->orphan();
  std::unique_ptr<VideoPipeline> before;
  {
    const MutexLock lock(mutex_);
    before = std::exchange(kept_, std::move(pipeline));
    key_ = key;
  }
}

void PictureKeeper::let_go() noexcept {
  std::unique_ptr<VideoPipeline> kept;
  const MutexLock lock(mutex_);
  kept = std::move(kept_);
}

void PictureKeeper::sweep() noexcept {
  std::unique_ptr<VideoPipeline> rested;
  const MutexLock lock(mutex_);
  if (kept_ != nullptr && kept_->resting()) {
    rested = std::move(kept_);
  }
}

void PictureKeeper::delays_changed() noexcept {
  const MutexLock lock(mutex_);
  if (kept_ != nullptr) {
    kept_->nudge();
  }
}

}  // namespace foc
