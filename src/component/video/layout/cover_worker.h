// The layout's covers, made by one thread for its owner's life - COM set up and one imaging
// factory made once, below normal priority (it was a new thread, COM and factory for every
// track). The newest track asked wins; its cover's bytes are shared with the output's artwork
// (track_cover: read once); the same bytes as the cover shown - an album's tracks - are not
// decoded again, and the layout keeps its picture. The cast's picture thread and the Chromecast
// preview's each have one.
#pragma once

#include <SDK/foobar2000.h>

#include <SDK/abort_callback_impl.h>

#include <cstdint>
#include <memory>
#include <thread>

#include "component/video/compose/layout_painter.h"
#include "core/attributes.h"
#include "core/sync.h"

struct IWICImagingFactory;

namespace foc {
class CoverBytes;
}  // namespace foc

namespace foc::layout {

// A cover read and decoded on the worker's thread, waiting for the picture's.
struct CoverDrop {
  Mutex mutex;
  std::uint64_t generation FOC_GUARDED_BY(mutex) = 0;
  CoverPixels cover FOC_GUARDED_BY(mutex);
  bool ready FOC_GUARDED_BY(mutex) = false;
  // The decoded cover's longer side at most: as large as the layout shows it (cover_pixels).
  // Unless told, 600 pixels (the user, 2026-12-08: "looks good enough").
  UINT side FOC_GUARDED_BY(mutex) = kUntoldSide;
  static constexpr UINT kUntoldSide = 600;
  bool same FOC_GUARDED_BY(mutex) = false;    // the cover shown already: the layout keeps it
  bool again FOC_GUARDED_BY(mutex) = false;   // given even if it is the one shown (a new composer)
  bool ground FOC_GUARDED_BY(mutex) = false;  // layout C's look of it is made too (CoverGround)
};

class CoverWorker {
 public:
  explicit CoverWorker(std::shared_ptr<CoverDrop> drop);
  CoverWorker(const CoverWorker&) = delete;
  CoverWorker& operator=(const CoverWorker&) = delete;
  CoverWorker(CoverWorker&&) = delete;
  CoverWorker& operator=(CoverWorker&&) = delete;
  ~CoverWorker();

  void ask(const metadb_handle_ptr& track, std::uint64_t generation) FOC_EXCLUDES(mutex_);

 private:
  void run() FOC_EXCLUDES(mutex_);
  // One cover asked for: what the layout has afterwards.
  std::shared_ptr<const CoverBytes> make(const metadb_handle_ptr& track, std::uint64_t generation,
                                         IWICImagingFactory* imaging,
                                         std::shared_ptr<const CoverBytes> shown);

  std::shared_ptr<CoverDrop> drop_;
  abort_callback_impl abort_;
  Mutex mutex_;
  CondVar asked_;
  metadb_handle_ptr track_ FOC_GUARDED_BY(mutex_);
  std::uint64_t generation_ FOC_GUARDED_BY(mutex_) = 0;
  bool pending_ FOC_GUARDED_BY(mutex_) = false;
  bool quitting_ FOC_GUARDED_BY(mutex_) = false;
  std::thread thread_;
};

}  // namespace foc::layout
