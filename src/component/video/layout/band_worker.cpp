#include "band_worker.h"

#include <SDK/foobar2000.h>

#include <SDK/album_art.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <utility>

#include "component/video/compose/layout_painter.h"
#include "core/sync.h"
#include "core/thread_name.h"
#include "core/video/layout/release_runs.h"

namespace foc::layout {
namespace {

using video::layout::ReleaseKey;

// A cover handed to the picture is not handed again while in the band, nor this long after it
// left (the picture keeps it on the card twice as long: flat_style.h's let go).
constexpr std::chrono::seconds kHandedTrust{30};
// A track's cover key is remembered this long unused.
constexpr std::chrono::seconds kReadKept{60};
// Without being asked, the worker looks at the playlist's changes this often.
constexpr std::chrono::seconds kLook{1};
// A release by its text: album artist and album; none without an album.
constexpr const char* kReleaseScript = "$if(%album%,%album artist%|%album%,)";

[[nodiscard]] bool same_keys(std::span<const SlotCover> one, std::span<const SlotCover> other) noexcept {
  return std::ranges::equal(one, other, {}, &SlotCover::key, &SlotCover::key);
}

}  // namespace

bool BandPlan::same_slots(const BandPlan& other) const noexcept {
  return history_count == other.history_count && next_count == other.next_count &&
         same_keys(std::span(history).first(history_count),
                   std::span(other.history).first(other.history_count)) &&
         same_keys(std::span(next).first(next_count), std::span(other.next).first(other.next_count));
}

BandWorker::BandWorker(std::uint32_t slots, UINT side)
    : slots_(std::min(slots, video::layout::kMostSlots)), side_(side), thread_([this] { run(); }) {}

BandWorker::~BandWorker() {
  {
    const MutexLock lock(mutex_);
    quitting_ = true;
  }
  abort_.set();
  asked_.notify_all();
  if (thread_.joinable()) {
    thread_.join();
  }
}

void BandWorker::ask(const metadb_handle_ptr& track) {
  {
    const MutexLock lock(mutex_);
    track_ = track;
    pending_ = true;
  }
  asked_.notify_one();
}

bool BandWorker::take(BandPlan& out) {
  const MutexLock lock(mutex_);
  if (!fresh_) {
    return false;
  }
  fresh_ = false;
  out = std::move(ready_);
  ready_ = BandPlan{};
  // What the picture has now: covers in the band stay handed; one that left starts its wait.
  const Clock::time_point now = Clock::now();
  const auto in_band = [&out](std::uint64_t key) {
    const auto has = [key](const SlotCover& slot) { return slot.key == key; };
    return std::ranges::any_of(std::span(out.history).first(out.history_count), has) ||
           std::ranges::any_of(std::span(out.next).first(out.next_count), has);
  };
  for (Handed& handed : handed_) {
    const bool shown = handed.key != 0 && in_band(handed.key);
    if (handed.in_band && !shown) {
      handed.left_at = now;
    }
    handed.in_band = shown;
  }
  const auto note = [this, now](const SlotCover& slot) FOC_REQUIRES(mutex_) {
    if (slot.pixels == nullptr || std::ranges::find(handed_, slot.key, &Handed::key) != handed_.end()) {
      return;
    }
    // A free place, else the one out of the band the longest.
    Handed* place = &handed_.front();
    for (Handed& handed : handed_) {
      if (handed.key == 0) {
        place = &handed;
        break;
      }
      if (!handed.in_band && (place->in_band || handed.left_at < place->left_at)) {
        place = &handed;
      }
    }
    *place = Handed{.left_at = now, .key = slot.key, .in_band = true};
  };
  std::ranges::for_each(std::span(out.history).first(out.history_count), note);
  std::ranges::for_each(std::span(out.next).first(out.next_count), note);
  return true;
}

bool BandWorker::handed(std::uint64_t key) {
  const MutexLock lock(mutex_);
  const auto found = std::ranges::find(handed_, key, &Handed::key);
  return found != handed_.end() && (found->in_band || Clock::now() - found->left_at < kHandedTrust);
}

void BandWorker::run() {
  name_this_thread(L"foo_out_chromecast: band");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    Microsoft::WRL::ComPtr<IWICImagingFactory> imaging;
    void* created = nullptr;
    if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory,
                         &created) >= 0 &&
        created != nullptr) {
      imaging.Attach(static_cast<IWICImagingFactory*>(created));
    }
    try {
      titleformat_compiler::get()->compile_safe(release_script_, kReleaseScript);
    } catch (const std::exception&) {
      release_script_.release();  // releases known by their covers alone
    }
    metadb_handle_ptr track;
    for (;;) {
      bool asked = false;
      {
        MutexLock lock(mutex_);
        if (!pending_ && !quitting_) {
          (void)asked_.wait_for(lock, kLook);
        }
        if (quitting_) {
          break;
        }
        asked = std::exchange(pending_, false);
        if (asked) {
          track = track_;
        }
      }
      if (asked || (track.is_valid() && neighborhood_version() != hood_.version)) {
        try {
          plan(track, imaging.Get());
        } catch (const std::exception&) {
          // Stopped (quitting), or a track that cannot be read: the band stays as it was, and
          // the files' bytes the plan held go.
          for (Read& read : reads_) {
            read.bytes.release();
          }
        }
      }
      let_go_reads(Clock::now());
    }
    for (Read& read : reads_) {
      read = Read{};
    }
    for (metadb_handle_ptr& kept : hood_.tracks) {
      kept.release();
    }
  }
  if (com >= 0) {
    CoUninitialize();
  }
}

std::size_t BandWorker::find(const metadb_handle_ptr& track) const noexcept {
  if (track.is_empty() || hood_.count == 0) {
    return hood_.count;
  }
  const std::size_t from = std::min(hood_.playing, hood_.count - 1);
  for (std::size_t at = from + 1; at > 0; --at) {
    if (hood_.tracks.at(at - 1) == track) {
      return at - 1;
    }
  }
  for (std::size_t at = from + 1; at < hood_.count; ++at) {
    if (hood_.tracks.at(at) == track) {
      return at;
    }
  }
  return hood_.count;
}

BandWorker::Read& BandWorker::read(const metadb_handle_ptr& track) {
  const Clock::time_point now = Clock::now();
  const auto known = std::ranges::find(reads_, track, &Read::track);
  if (known != reads_.end()) {
    known->used = now;
    return *known;
  }
  Read* place = &reads_.front();
  for (Read& read : reads_) {
    if (read.track.is_empty()) {
      place = &read;
      break;
    }
    if (read.used < place->used) {
      place = &read;
    }
  }
  *place = Read{.track = track, .bytes = {}, .used = now, .key = 0};
  try {
    const album_art_extractor_instance_v2::ptr extractor = album_art_manager_v2::get()->open(
        pfc::list_single(track), pfc::list_single(album_art_ids::cover_front), abort_);
    place->bytes = extractor->query(album_art_ids::cover_front, abort_);
  } catch (const exception_aborted&) {
    throw;
  } catch (const std::exception&) {
    place->bytes.release();  // no cover: the release is known by its text
  }
  if (place->bytes.is_valid() && place->bytes->size() > 0) {
    place->key = video::layout::release_hash(
        std::span(static_cast<const std::byte*>(place->bytes->data()), place->bytes->size()));
  }
  return *place;
}

void BandWorker::key_tracks(std::size_t current) {
  const std::size_t count = hood_.count;
  for (std::size_t at = 0; at < count; ++at) {
    pfc::string8 text;
    if (release_script_.is_valid()) {
      hood_.tracks.at(at)->format_title(nullptr, text, release_script_, nullptr);
    }
    keys_.at(at) = ReleaseKey{
        .cover = 0,
        .text = video::layout::release_hash(std::as_bytes(std::span(text.c_str(), text.length())))};
  }
  const auto same_text = [this](std::size_t one, std::size_t other) {
    return keys_.at(one).text != 0 && keys_.at(one).text == keys_.at(other).text;
  };
  // Covers are read for the runs of the same text the slots may show (and one more a side):
  // a run's first track's cover stands for the run. The tracks further out are known by text.
  const std::size_t most_runs = std::size_t{slots_} + 1;
  std::size_t end = current;  // the current run, forward
  while (end + 1 < count && same_text(end, end + 1)) {
    ++end;
  }
  std::size_t runs = 0;
  for (std::size_t past = end + 1; past > 0 && runs <= most_runs; ++runs) {
    std::size_t first = past - 1;
    while (first > 0 && same_text(first - 1, first)) {
      --first;
    }
    const std::uint64_t cover = read(hood_.tracks.at(first)).key;
    for (std::size_t at = first; at < past; ++at) {
      keys_.at(at).cover = cover;
    }
    past = first;
  }
  runs = 0;
  for (std::size_t first = end + 1; first < count && runs < most_runs; ++runs) {
    std::size_t last = first;
    while (last + 1 < count && same_text(last, last + 1)) {
      ++last;
    }
    const std::uint64_t cover = read(hood_.tracks.at(first)).key;
    for (std::size_t at = first; at <= last; ++at) {
      keys_.at(at).cover = cover;
    }
    first = last + 1;
  }
}

SlotCover BandWorker::slot(const metadb_handle_ptr& track, std::uint64_t key, IWICImagingFactory* imaging) {
  SlotCover made{.pixels = nullptr, .key = key};
  if (key == 0 || imaging == nullptr || handed(key)) {
    return made;
  }
  const Read& cover = read(track);
  if (cover.bytes.is_empty() || cover.key != key) {
    return made;
  }
  auto pixels = std::make_shared<CoverPixels>();
  decode_cover(*imaging, std::span(static_cast<const std::byte*>(cover.bytes->data()), cover.bytes->size()),
               *pixels, side_, false);
  if (!pixels->pixels.empty()) {
    made.pixels = std::move(pixels);
  }
  return made;
}

void BandWorker::plan(const metadb_handle_ptr& track, IWICImagingFactory* imaging) {
  (void)latest_neighborhood(hood_.version, hood_);
  const std::size_t current = find(track);
  BandPlan made;
  if (current < hood_.count) {
    key_tracks(current);
    const video::layout::Releases around =
        video::layout::releases_around(std::span(keys_).first(hood_.count), current, slots_);
    // A cover decoded once in a plan, if a release shows twice (played again, after another).
    const auto fill = [&](std::array<SlotCover, video::layout::kMostSlots>& slots, std::uint32_t& count,
                          std::span<const std::uint32_t> places) {
      for (const std::uint32_t place : places) {
        const std::uint64_t key = keys_.at(place).cover;
        const auto twice = [key](const SlotCover& slot) { return slot.key == key && slot.pixels != nullptr; };
        const auto before = std::ranges::find_if(std::span(made.history).first(made.history_count), twice);
        const auto ahead = std::ranges::find_if(std::span(made.next).first(made.next_count), twice);
        if (key != 0 && before != std::span(made.history).first(made.history_count).end()) {
          slots.at(count++) = *before;
        } else if (key != 0 && ahead != std::span(made.next).first(made.next_count).end()) {
          slots.at(count++) = *ahead;
        } else {
          slots.at(count++) = slot(hood_.tracks.at(place), key, imaging);
        }
      }
    };
    fill(made.history, made.history_count, std::span(around.before).first(around.before_count));
    fill(made.next, made.next_count, std::span(around.after).first(around.after_count));
  }
  for (Read& read : reads_) {
    read.bytes.release();  // the files' bytes only while a plan is made
  }
  const auto has_pixels = [](const SlotCover& slot) { return slot.pixels != nullptr; };
  const bool new_pixels =
      std::ranges::any_of(made.history, has_pixels) || std::ranges::any_of(made.next, has_pixels);
  if (made.same_slots(last_) && !new_pixels) {
    return;  // nothing the picture does not show already
  }
  last_ = made;
  for (SlotCover& slot : last_.history) {
    slot.pixels.reset();
  }
  for (SlotCover& slot : last_.next) {
    slot.pixels.reset();
  }
  const MutexLock lock(mutex_);
  ready_ = std::move(made);
  fresh_ = true;
}

void BandWorker::let_go_reads(Clock::time_point now) noexcept {
  for (Read& read : reads_) {
    if (read.track.is_valid() && now - read.used > kReadKept) {
      read = Read{};
    }
  }
}

}  // namespace foc::layout
