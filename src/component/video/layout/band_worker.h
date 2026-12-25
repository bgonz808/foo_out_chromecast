// Layout C's band, worked out away from the picture's thread (a thread of its own, below normal
// priority): which releases surround the track the picture shows - one slot per run of the same
// release (core/video/layout/release_runs.h) over the tracks foobar2000 played and will play
// (release_watch.h) - and their covers, decoded at a slot's size. A release's cover is read and
// decoded once and handed to the picture once; the picture keeps it on the card while it is in
// the band, and both let it go a while after it leaves (nothing held forever). The picture's
// thread asks with its track and takes a plan when one is ready; it never waits.
//
// A plan is handed in two steps when it can be: first what is kept (cover_store.h) - the size wanted,
// one that serves as it is, else the nearest for now (core/video/layout/kept_side.h) - then the sizes
// still wanted, decoded from the files' bytes kept, or read. A slot's size changed in place (reshape)
// leaves the covers the picture has where they are until their new size is handed.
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
  UINT side = 0;          // the size its pixels were decoded at (none: 0)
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

  // The cases' title formatting: the spines' parts (start, middle, end), then the Shelf's Face out
  // condition (empty: none).
  static constexpr std::size_t kFaceScript = video::layout::kSpineParts;
  using CaseScripts = std::array<std::string, video::layout::kSpineParts + 1>;

  // `slots` a side; covers decoded at most `side` pixels a side; with `texts`, each release's text
  // for a jewel case's inlay too, its spines' and its Face out condition's as `scripts` format them.
  BandWorker(std::uint32_t slots, UINT side, bool texts, CaseScripts scripts = {});
  ~BandWorker();
  BandWorker(const BandWorker&) = delete;
  BandWorker& operator=(const BandWorker&) = delete;
  BandWorker(BandWorker&&) = delete;
  BandWorker& operator=(BandWorker&&) = delete;

  // The picture shows `track` now: the band around it.
  void ask(const metadb_handle_ptr& track) FOC_EXCLUDES(mutex_);
  // The layout changed in place: the band's slots, their covers' size, the releases' text asked for,
  // the spines' scripts. A plan is made again if any of them differ; the covers handed already are
  // handed again only at their new size, or with their new text.
  void reshape(std::uint32_t slots, UINT side, bool texts, const CaseScripts& scripts) FOC_EXCLUDES(mutex_);
  // A plan not taken yet, into `out` (the picture's thread); false if none.
  bool take(BandPlan& out) FOC_EXCLUDES(mutex_);

 private:
  // A cover handed to the picture: it need not be again while it is in the band, or soon after.
  struct Handed {
    Clock::time_point left_at;
    std::uint64_t key = 0;
    UINT side = 0;  // the size handed
    bool in_band = false;
  };
  // The layout's part of the worker, as last asked for (reshape).
  struct Shape {
    CaseScripts spine;
    std::uint32_t slots = 0;
    UINT side = 0;
    bool texts = false;
  };
  // A slot of the plan being made whose cover's size wanted is still to be decoded.
  struct Waiting {
    std::size_t place = 0;  // its track's, in the neighborhood
    std::uint32_t at = 0;   // its slot, on its side
    bool history = false;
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
  // A slot's cover from what is kept (no file read, nothing decoded): `waits` when its size wanted is
  // still to be decoded (decode).
  [[nodiscard]] SlotCover slot(std::size_t place, std::uint64_t key, bool& waits);
  // A slot's cover decoded at the size wanted: from its file's bytes kept, or read. False: none.
  [[nodiscard]] bool decode(std::size_t place, SlotCover& made, IWICImagingFactory* imaging);
  // One side's slots of the plan being made, from the releases at `places` (a release shown twice: its
  // cover once); those still to be decoded noted (waiting_).
  void fill(BandPlan& made, bool history, std::span<const std::uint32_t> places);
  // The sizes still wanted, decoded (a release shown twice: the same pixels in both). True: any.
  [[nodiscard]] bool decode_waiting(BandPlan& made, IWICImagingFactory* imaging);
  // The layout's part as last asked for, taken (take_shape), and the spines' scripts compiled again.
  void follow_shape() FOC_EXCLUDES(mutex_);
  // The plan to the picture (and what it cost, as an event).
  void publish(BandPlan made, Clock::time_point began, std::size_t waiting) FOC_EXCLUDES(mutex_);
  // The layout's part as last asked for, taken on the worker's thread; true if it changed.
  [[nodiscard]] bool take_shape() FOC_EXCLUDES(mutex_);
  // The covers in the band still count as used where they are kept (cover_store.h touch).
  void touch_shown() FOC_EXCLUDES(mutex_);
  // The text of the release whose run holds the track at `place` (its first tracks' titles), and
  // its discs (all the run's tracks').
  [[nodiscard]] std::shared_ptr<const video::layout::ReleaseText> release_text(std::size_t place);
  // The size `key` was handed at, while it is in the band or lately left it (0: not handed).
  [[nodiscard]] UINT handed_side(std::uint64_t key) FOC_EXCLUDES(mutex_);
  void let_go_reads(Clock::time_point now) noexcept;

  Mutex mutex_;
  CondVar asked_;
  metadb_handle_ptr track_ FOC_GUARDED_BY(mutex_);
  Clock::time_point asked_at_ FOC_GUARDED_BY(mutex_);  // the last ask (the plan's event says how long ago)
  BandPlan ready_ FOC_GUARDED_BY(mutex_);
  std::array<Handed, kHanded> handed_ FOC_GUARDED_BY(mutex_){};
  Shape shape_ FOC_GUARDED_BY(mutex_);
  bool reshaped_ FOC_GUARDED_BY(mutex_) = false;  // shape_ not taken yet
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
  CaseScripts spine_texts_;  // as given; compiled on the worker's thread:
  std::array<titleformat_object::ptr, video::layout::kSpineParts + 1> spine_scripts_;
  BandPlan last_;  // as last published (keys only)
  std::array<Waiting, std::size_t{2} * video::layout::kMostSlots> waiting_{};  // (the plan being made's)
  std::size_t waiting_count_ = 0;
  // What the plan being made cost: told with it, as an event (plan()).
  struct Cost {
    std::chrono::microseconds read_time{};
    std::chrono::microseconds decode_time{};
    std::uint32_t reads = 0;    // covers read from their files
    std::uint32_t decodes = 0;  // covers decoded
    std::uint32_t kept = 0;     // covers decoded before, kept (cover_store.h)
    std::uint32_t for_now = 0;  // covers kept at another size, handed for now
    std::uint32_t serving = 0;  // covers on the card at another size that serves as it is
    bool reshaped = false;      // the plan follows a layout changed in place (reshape)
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
