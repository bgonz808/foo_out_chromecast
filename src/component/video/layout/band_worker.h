// Layout C's band, worked out away from the picture's thread (a thread of its own, below normal
// priority): which releases surround the track the picture shows - one slot per run of the same
// release (core/video/layout/release_runs.h) over the tracks foobar2000 played and will play
// (release_watch.h) - and their covers, decoded at a slot's size. A release's cover is read and
// decoded once and handed to the picture once; the picture keeps it on the card while it is in
// the band, and both let it go a while after it leaves (nothing held forever). The picture's
// thread asks with its track and takes a plan when one is ready; it never waits.
#pragma once

#include <SDK/foobar2000.h>

#include <SDK/abort_callback_impl.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "component/video/compose/layout_painter.h"
#include "component/video/layout/release_watch.h"
#include "core/attributes.h"
#include "core/sync.h"
#include "core/video/layout/band_grid.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/release_runs.h"
#include "core/video/layout/spine.h"

struct IWICImagingFactory;

namespace foc::layout {

// A release in a slot.
struct SlotCover {
  std::shared_ptr<const CoverPixels> pixels;  // its cover for the card; null: none, or handed already
  // Its text for a jewel case's inlay (the 3D style's; handed with the pixels); null: not asked for.
  std::shared_ptr<const video::layout::ReleaseText> text;
  std::uint64_t key = 0;  // its cover's bytes' hash; 0: it has none
};

struct BandPlan {
  std::array<SlotCover, video::layout::kMostSlots> history;  // nearest first
  std::array<SlotCover, video::layout::kMostSlots> next;
  // The playing release's text (the 3D style's); null: not asked for, or not known.
  std::shared_ptr<const video::layout::ReleaseText> current;
  std::uint64_t current_key = 0;  // its release_text_key
  std::uint32_t history_count = 0;
  std::uint32_t next_count = 0;
  // The same releases in the same slots (whatever pixels go with them).
  [[nodiscard]] bool same_slots(const BandPlan& other) const noexcept;
};

class BandWorker {
 public:
  using Clock = std::chrono::steady_clock;

  // The spines' parts' title formatting (start, middle, end).
  using SpineScripts = std::array<std::string, video::layout::kSpineParts>;

  // `slots` a side; covers decoded at most `side` pixels a side; with `texts`, each release's text
  // for a jewel case's inlay too, its spines' as `spine` formats it.
  BandWorker(std::uint32_t slots, UINT side, bool texts, SpineScripts spine = {});
  ~BandWorker();
  BandWorker(const BandWorker&) = delete;
  BandWorker& operator=(const BandWorker&) = delete;
  BandWorker(BandWorker&&) = delete;
  BandWorker& operator=(BandWorker&&) = delete;

  // The picture shows `track` now: the band around it.
  void ask(const metadb_handle_ptr& track) FOC_EXCLUDES(mutex_);
  // A plan not taken yet, into `out` (the picture's thread); false if none.
  bool take(BandPlan& out) FOC_EXCLUDES(mutex_);

 private:
  // A cover handed to the picture: it need not be again while it is in the band, or soon after.
  struct Handed {
    Clock::time_point left_at;
    std::uint64_t key = 0;
    bool in_band = false;
  };
  // A track's cover, read lately: its key, and its bytes while a plan needs them.
  struct Read {
    metadb_handle_ptr track;
    album_art_data_ptr bytes;
    Clock::time_point used;
    std::uint64_t key = 0;
  };
  static constexpr std::size_t kHanded = (2 * video::layout::kMostSlots) + 8;
  static constexpr std::size_t kReads = 64;
  static constexpr std::size_t kTimeline = kMostPlayed + 1 + kMostComing;

  void run() FOC_EXCLUDES(mutex_);
  void compile_scripts();  // (the worker's thread: it uses them)
  void plan(const metadb_handle_ptr& track, IWICImagingFactory* imaging) FOC_EXCLUDES(mutex_);
  // The track's place in the neighborhood: at or before foobar2000's (the picture lags it).
  [[nodiscard]] std::size_t find(const metadb_handle_ptr& track) const noexcept;
  // The release keys of the tracks around `current`: every track's text; the covers of the
  // runs the slots may need.
  void key_tracks(std::size_t current);
  [[nodiscard]] Read& read(const metadb_handle_ptr& track) FOC_LIFETIMEBOUND;
  // The track's cover's bytes, from its file (and its key from them).
  void fetch(Read& place);
  [[nodiscard]] SlotCover slot(std::size_t place, std::uint64_t key, IWICImagingFactory* imaging);
  // The text of the release whose run holds the track at `place` (its first tracks' titles), and
  // its discs (all the run's tracks').
  [[nodiscard]] std::shared_ptr<const video::layout::ReleaseText> release_text(std::size_t place);
  [[nodiscard]] bool handed(std::uint64_t key) FOC_EXCLUDES(mutex_);
  void let_go_reads(Clock::time_point now) noexcept;

  Mutex mutex_;
  CondVar asked_;
  metadb_handle_ptr track_ FOC_GUARDED_BY(mutex_);
  Clock::time_point asked_at_ FOC_GUARDED_BY(mutex_);  // the last ask (the plan's event says how long ago)
  BandPlan ready_ FOC_GUARDED_BY(mutex_);
  std::array<Handed, kHanded> handed_ FOC_GUARDED_BY(mutex_){};
  bool pending_ FOC_GUARDED_BY(mutex_) = false;
  bool fresh_ FOC_GUARDED_BY(mutex_) = false;  // ready_ not taken yet
  bool quitting_ FOC_GUARDED_BY(mutex_) = false;
  // The worker's own:
  abort_callback_impl abort_;
  Neighborhood hood_;
  std::array<video::layout::ReleaseKey, kTimeline> keys_{};
  std::array<Read, kReads> reads_;
  titleformat_object::ptr release_script_;
  // The inlay's: album artist, album, label, catalog number, a track's line; the case's
  // thickness: a track's disc number and the total.
  std::array<titleformat_object::ptr, 7> text_scripts_;
  SpineScripts spine_texts_;  // as given; compiled on the worker's thread:
  std::array<titleformat_object::ptr, video::layout::kSpineParts> spine_scripts_;
  BandPlan last_;  // as last published (keys only)
  // What the plan being made cost: told with it, as an event (plan()).
  struct Cost {
    std::chrono::microseconds read_time{};
    std::chrono::microseconds decode_time{};
    std::uint32_t reads = 0;    // covers read from their files
    std::uint32_t decodes = 0;  // covers decoded
    std::uint32_t kept = 0;     // covers decoded before, kept (cover_store.h)
    bool asked = false;         // made for an ask (else for the neighborhood's change)
  };
  Clock::time_point plan_asked_at_;  // the worker's copy of asked_at_, for the plan being made
  Cost cost_;
  std::uint32_t slots_ = 0;
  UINT side_ = 0;
  bool texts_ = false;
  std::thread thread_;  // last: it uses everything above
};

}  // namespace foc::layout
