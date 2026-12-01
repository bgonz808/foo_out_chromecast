// Keeps the picture's pipeline when its output goes. foobar2000 ends an output the moment
// playback stops, and with it went everything the picture was made with - so a stop and a
// start again made the encoder, the layout and the hosted visualizer anew each time, and
// no wait of ours could apply: the owner was gone. Here the pipeline outlives its output
// for as long as delays.h says (Delay::PictureAfterOutput; none: it goes with the output,
// as it always did), and the next output takes it back if it wants the same picture.
//
// Nothing runs here: a kept pipeline lets itself go when its time is up (its own thread
// ends, see video_pipeline.cpp) and then asks for sweep() to drop what is left of it.
#pragma once

#include <SDK/foobar2000.h>

#include <memory>

#include "../settings.h"
#include "core/attributes.h"
#include "core/sync.h"
#include "video_pipeline.h"

namespace foc {

class PictureKeeper {
 public:
  // What a pipeline was made for: another visualizer or format needs another pipeline.
  struct Key {
    GUID visualiser{};
    settings::PictureFormat format;
    bool on_demand = false;
  };

  static PictureKeeper& instance();

  // The kept pipeline if it fits `key` and can still take a stream; none otherwise (and
  // one that does not fit is let go).
  [[nodiscard]] std::unique_ptr<VideoPipeline> take(const Key& key) FOC_EXCLUDES(mutex_);
  // An output that closes hands its pipeline over. Kept if the wait says so and it works.
  void keep(std::unique_ptr<VideoPipeline> pipeline, const Key& key) noexcept FOC_EXCLUDES(mutex_);
  // Whatever is kept goes now (foobar2000 is closing).
  void let_go() noexcept FOC_EXCLUDES(mutex_);
  // A kept pipeline that has let itself go is dropped.
  void sweep() noexcept FOC_EXCLUDES(mutex_);
  // A wait was changed on the page: the kept pipeline reckons again.
  void delays_changed() noexcept FOC_EXCLUDES(mutex_);

 private:
  PictureKeeper() = default;

  Mutex mutex_;
  std::unique_ptr<VideoPipeline> kept_ FOC_GUARDED_BY(mutex_);
  Key key_ FOC_GUARDED_BY(mutex_);
};

}  // namespace foc
