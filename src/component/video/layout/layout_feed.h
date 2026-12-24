// Layout C's text and band for the picture's thread: the track's fields read once a track (title
// formatting, as the classic layout's lines are) and assembled into the litany; the band's plan
// taken from its worker when one is ready - each handed to the composer as it changes. Made with
// the composer, on the picture's thread, and used only there; nothing here waits.
#pragma once

#include <SDK/foobar2000.h>

#include <array>
#include <chrono>
#include <cstdint>

#include "component/video/compose/cast_composer.h"
#include "component/video/layout/band_worker.h"
#include "component/video/layout/layout_choice.h"
#include "core/video/layout/litany.h"

namespace foc::layout {

class LayoutFeed {
 public:
  // For a picture whose canvas units are `scale` pixels.
  LayoutFeed(const LayoutChoice& choice, float scale);

  // A track begins (none: nothing playing): its text to the composer, its band asked for.
  void learn(const metadb_handle_ptr& track, CastComposer& composer);
  // A band ready is handed to the composer. True if so (the picture is to be drawn again).
  [[nodiscard]] bool take(CastComposer& composer);
  // The layout changed in place (the composer took it: CastComposer::retune): the lines shown put
  // together again from the track's fields kept, the band's slots and sizes given to its worker (the
  // covers on the card stay until their new size comes: band_worker.h).
  void retune(const LayoutChoice& choice, float scale, CastComposer& composer);

 private:
  std::array<titleformat_object::ptr, video::layout::kFields> scripts_;
  video::layout::Fields fields_;
  video::layout::Litany litany_;
  BandPlan plan_;
  BandWorker band_;
  // When a track was last learned, until its first band reached the composer (an event says how
  // long that took).
  std::chrono::steady_clock::time_point learned_at_;
  bool told_ = true;
  std::uint32_t lines_ = video::layout::kAllLines;
};

}  // namespace foc::layout
