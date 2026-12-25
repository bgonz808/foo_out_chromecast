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
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "component/video/compose/layout_painter.h"
#include "component/video/layout/cover_store.h"
#include "component/video/video_board.h"
#include "core/sync.h"
#include "core/thread_name.h"
#include "core/video/layout/case_thickness.h"
#include "core/video/layout/face_out.h"
#include "core/video/layout/inlay.h"
#include "core/video/layout/kept_side.h"
#include "core/video/layout/litany.h"
#include "core/video/layout/release_runs.h"
#include "core/video/layout/spine.h"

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
// A jewel case's inlay (the 3D style): album artist, album, label, catalog number, a track's line;
// and its thickness: a track's disc number (as tagged: "2", "02" or "2/6") and the total.
constexpr std::array<const char*, 7> kTextScripts{"[%album artist%]",
                                                  "[%album%]",
                                                  "[$if2(%label%,%publisher%)]",
                                                  "[$if2(%catalognumber%,%catalog%)]",
                                                  "[%tracknumber%  ]%title%",
                                                  "[$if2($meta(discnumber),%discnumber%)]",
                                                  "[$if2(%totaldiscs%,$meta(disctotal))]"};
constexpr std::size_t kAlbumArtistScript = 0;
constexpr std::size_t kAlbumScript = 1;
constexpr std::size_t kLabelScript = 2;
constexpr std::size_t kCatalogScript = 3;
constexpr std::size_t kTrackScript = 4;
constexpr std::size_t kDiscScript = 5;
constexpr std::size_t kDiscsScript = 6;
constexpr std::wstring_view kSpineJoin = L" - ";

// `first` and `second` joined by `join` - or either alone.
void joined(const std::wstring& first, std::wstring_view join, const std::wstring& second,
            std::wstring& out) {
  out = first;
  if (!first.empty() && !second.empty()) {
    out += join;
  }
  out += second;
}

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

BandWorker::BandWorker(std::uint32_t slots, UINT side, bool texts, CaseScripts scripts)
    : shape_{.spine = scripts,
             .slots = std::min(slots, video::layout::kMostSlots),
             .side = side,
             .texts = texts},
      spine_texts_(std::move(scripts)),
      slots_(std::min(slots, video::layout::kMostSlots)),
      side_(side),
      texts_(texts),
      thread_([this] { run(); }) {}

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
    asked_at_ = Clock::now();
    pending_ = true;
  }
  asked_.notify_one();
}

void BandWorker::reshape(std::uint32_t slots, UINT side, bool texts, const CaseScripts& scripts) {
  {
    const MutexLock lock(mutex_);
    const Shape wanted{
        .spine = scripts, .slots = std::min(slots, video::layout::kMostSlots), .side = side, .texts = texts};
    if (wanted.slots == shape_.slots && wanted.side == shape_.side && wanted.texts == shape_.texts &&
        wanted.spine == shape_.spine) {
      return;
    }
    shape_ = wanted;
    reshaped_ = true;
    pending_ = true;  // (with the track asked last)
    asked_at_ = Clock::now();
  }
  asked_.notify_one();
}

bool BandWorker::take_shape() {
  const MutexLock lock(mutex_);
  if (!std::exchange(reshaped_, false)) {
    return false;
  }
  const bool texts = shape_.texts != texts_ || shape_.spine != spine_texts_;
  slots_ = shape_.slots;
  side_ = shape_.side;
  texts_ = shape_.texts;
  spine_texts_ = shape_.spine;
  if (texts) {
    // Every release's text made again: the covers handed again with it (kept: nothing decoded).
    handed_.fill(Handed{});
  }
  return true;
}

void BandWorker::touch_shown() {
  std::array<std::uint64_t, kHanded> shown{};
  {
    const MutexLock lock(mutex_);
    for (std::size_t at = 0; at < handed_.size(); ++at) {
      shown.at(at) = handed_.at(at).in_band ? handed_.at(at).key : 0;
    }
  }
  CoverStore::instance().touch(shown);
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
    if (slot.pixels == nullptr) {
      return;
    }
    if (const auto known = std::ranges::find(handed_, slot.key, &Handed::key); known != handed_.end()) {
      known->side = slot.side;  // (handed again, at another size)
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
    *place = Handed{.left_at = now, .key = slot.key, .side = slot.side, .in_band = true};
  };
  std::ranges::for_each(std::span(out.history).first(out.history_count), note);
  std::ranges::for_each(std::span(out.next).first(out.next_count), note);
  return true;
}

UINT BandWorker::handed_side(std::uint64_t key) {
  const MutexLock lock(mutex_);
  const auto found = std::ranges::find(handed_, key, &Handed::key);
  return found != handed_.end() && (found->in_band || Clock::now() - found->left_at < kHandedTrust)
             ? found->side
             : 0;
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
    compile_scripts();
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
          plan_asked_at_ = asked_at_;
        }
      }
      follow_shape();
      if (asked || (track.is_valid() && neighborhood_version() != hood_.version)) {
        try {
          cost_.asked = asked;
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
      touch_shown();
      CoverStore::instance().let_go_unused(Clock::now());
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

void BandWorker::compile_scripts() {
  try {
    titleformat_compiler::get()->compile_safe(release_script_, kReleaseScript);
    for (std::size_t at = 0; texts_ && at < kTextScripts.size(); ++at) {
      titleformat_compiler::get()->compile_safe(text_scripts_.at(at), kTextScripts.at(at));
    }
    // (A script that does not compile: that part empty.)
    for (std::size_t at = 0; at < spine_scripts_.size(); ++at) {
      if (texts_ && !spine_texts_.at(at).empty()) {
        titleformat_compiler::get()->compile_safe(spine_scripts_.at(at), spine_texts_.at(at).c_str());
      } else {
        spine_scripts_.at(at).release();  // (emptied, after a reshape)
      }
    }
  } catch (const std::exception&) {
    release_script_.release();  // releases known by their covers alone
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
  // Its file read lately, by this picture or another: which cover it has is known; its bytes are
  // read again only to be decoded (slot).
  if (const std::optional<std::uint64_t> remembered = CoverStore::instance().key(track)) {
    place->key = *remembered;
    return *place;
  }
  fetch(*place);
  CoverStore::instance().keep_key(track, place->key);
  CoverStore::instance().keep_bytes(place->key, place->bytes);
  return *place;
}

void BandWorker::fetch(Read& place) {
  ++cost_.reads;
  const Clock::time_point reading = Clock::now();
  try {
    const album_art_extractor_instance_v2::ptr extractor = album_art_manager_v2::get()->open(
        pfc::list_single(place.track), pfc::list_single(album_art_ids::cover_front), abort_);
    place.bytes = extractor->query(album_art_ids::cover_front, abort_);
  } catch (const exception_aborted&) {
    throw;
  } catch (const std::exception&) {
    place.bytes.release();  // no cover: the release is known by its text
  }
  cost_.read_time += std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - reading);
  place.key = 0;
  if (place.bytes.is_valid() && place.bytes->size() > 0) {
    place.key = video::layout::release_hash(
        std::span(static_cast<const std::byte*>(place.bytes->data()), place.bytes->size()));
  }
}

void BandWorker::key_tracks(std::size_t current) {
  const std::size_t count = hood_.count;
  pfc::string8 text;  // (one, reused)
  for (std::size_t at = 0; at < count; ++at) {
    text.reset();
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

std::shared_ptr<const video::layout::ReleaseText> BandWorker::release_text(std::size_t place) {
  if (!texts_ || place >= hood_.count) {
    return nullptr;
  }
  const auto format_with = [this](std::size_t at, const titleformat_object::ptr& script, std::wstring& out) {
    pfc::string8 text;
    if (script.is_valid()) {
      hood_.tracks.at(at)->format_title(nullptr, text, script, nullptr);
    }
    out = wide(std::string_view(text.c_str(), text.length()));
  };
  const auto format = [this, &format_with](std::size_t at, std::size_t script, std::wstring& out) {
    format_with(at, text_scripts_.at(script), out);
  };
  // The run: back to its first track, then its tracks in order.
  std::size_t first = place;
  while (first > 0 && video::layout::same_release(keys_.at(first - 1), keys_.at(first))) {
    --first;
  }
  auto made = std::make_shared<video::layout::ReleaseText>();
  std::wstring one;
  std::wstring other;
  format(first, kAlbumArtistScript, one);
  format(first, kAlbumScript, other);
  joined(one, kSpineJoin, other, made->spine);
  format(first, kLabelScript, one);
  format(first, kCatalogScript, other);
  joined(one, video::layout::kSeparator, other, made->label);
  for (std::size_t part = 0; part < made->spine_parts.size(); ++part) {
    format_with(first, spine_scripts_.at(part), one);
    made->spine_parts.at(part) = video::layout::spine_trimmed(one);
  }
  if (spine_scripts_.at(kFaceScript).is_valid()) {  // (none set: true)
    format_with(first, spine_scripts_.at(kFaceScript), one);
    made->face_out = video::layout::condition_true(one);
  }
  // Its tracks: the first ones' lines; its discs, the most any of the run's tracks tells (a track
  // on disc 3 means three, where the files carry no total).
  for (std::size_t at = first; at < hood_.count; ++at) {
    if (at != first && !video::layout::same_release(keys_.at(at - 1), keys_.at(at))) {
      break;
    }
    if (made->track_count < made->tracks.size()) {
      format(at, kTrackScript, made->tracks.at(made->track_count++));
    }
    format(at, kDiscScript, one);
    format(at, kDiscsScript, other);
    made->discs = std::max(made->discs, video::layout::discs_told(one, other));
  }
  return made;
}

SlotCover BandWorker::slot(std::size_t place, std::uint64_t key, bool& waits) {
  waits = false;
  SlotCover made{.pixels = nullptr, .text = nullptr, .key = key, .side = 0};
  if (key == 0) {
    return made;
  }
  // On the card already at a size that serves: nothing to hand.
  const UINT had = handed_side(key);
  const std::array<std::uint32_t, 1> handed_at{had};
  if (had != 0 && video::layout::kept_side(handed_at, side_).value_or(video::layout::KeptSide{}).serves) {
    cost_.serving += had != side_ ? 1 : 0;
    return made;
  }
  // Decoded lately at this size, by this picture or another: as it was.
  if (std::shared_ptr<const CoverPixels> kept = CoverStore::instance().pixels(key, side_, false)) {
    ++cost_.kept;
    made.pixels = std::move(kept);
    made.side = side_;
    made.text = release_text(place);
    return made;
  }
  // Kept at another size: one that serves as it is; else the nearest for now if the picture has none of
  // it (one it has stays until the size wanted comes), and the size wanted decoded after.
  CoverStore::Near other = CoverStore::instance().nearest(key, side_, false);
  waits = !other.serves;
  if (other.pixels != nullptr && (other.serves || had == 0)) {
    ++(other.serves ? cost_.kept : cost_.for_now);
    made.pixels = std::move(other.pixels);
    made.side = other.side;
    made.text = release_text(place);
  }
  return made;
}

bool BandWorker::decode(std::size_t place, SlotCover& made, IWICImagingFactory* imaging) {
  if (imaging == nullptr || made.key == 0) {
    return false;
  }
  // Its file's bytes kept (cover_store.h), else read: the file may be on another computer.
  album_art_data_ptr bytes = CoverStore::instance().bytes(made.key);
  if (bytes.is_empty()) {
    Read& cover = read(hood_.tracks.at(place));
    if (cover.bytes.is_empty() && cover.key == made.key) {
      fetch(cover);  // known by its key alone: its bytes now, to be decoded
      CoverStore::instance().keep_bytes(cover.key, cover.bytes);
    }
    if (cover.bytes.is_empty() || cover.key != made.key) {
      return false;
    }
    bytes = cover.bytes;
  }
  auto pixels = std::make_shared<CoverPixels>();
  ++cost_.decodes;
  const Clock::time_point decoding = Clock::now();
  decode_cover(*imaging, std::span(static_cast<const std::byte*>(bytes->data()), bytes->size()), *pixels,
               side_, false);
  cost_.decode_time += std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - decoding);
  if (pixels->pixels.empty()) {
    return false;
  }
  CoverStore::instance().keep_pixels(made.key, side_, false, pixels);
  made.pixels = std::move(pixels);
  made.side = side_;
  if (made.text == nullptr) {
    made.text = release_text(place);
  }
  return true;
}

void BandWorker::fill(BandPlan& made, bool history, std::span<const std::uint32_t> places) {
  std::array<SlotCover, video::layout::kMostSlots>& slots = history ? made.history : made.next;
  std::uint32_t& count = history ? made.history_count : made.next_count;
  const auto queued = [this](std::uint64_t key) {
    return std::ranges::any_of(std::span(waiting_).first(waiting_count_), [this, key](const Waiting& wait) {
      return keys_.at(wait.place).cover == key;
    });
  };
  for (const std::uint32_t place : places) {
    const std::uint64_t key = keys_.at(place).cover;
    const auto twice = [key](const SlotCover& slot) { return slot.key == key && slot.pixels != nullptr; };
    const std::span<SlotCover> before = std::span(made.history).first(made.history_count);
    const std::span<SlotCover> ahead = std::span(made.next).first(made.next_count);
    if (const auto found = std::ranges::find_if(before, twice); key != 0 && found != before.end()) {
      slots.at(count++) = *found;
      continue;
    }
    if (const auto found = std::ranges::find_if(ahead, twice); key != 0 && found != ahead.end()) {
      slots.at(count++) = *found;
      continue;
    }
    bool waits = false;
    slots.at(count) = slot(place, key, waits);
    if (waits && waiting_count_ < waiting_.size() && !queued(key)) {
      waiting_.at(waiting_count_++) = Waiting{.place = place, .at = count, .history = history};
    }
    ++count;
  }
}

bool BandWorker::decode_waiting(BandPlan& made, IWICImagingFactory* imaging) {
  bool decoded = false;
  for (std::size_t at = 0; at < waiting_count_; ++at) {
    const Waiting& wait = waiting_.at(at);
    SlotCover& slot = wait.history ? made.history.at(wait.at) : made.next.at(wait.at);
    if (!decode(wait.place, slot, imaging)) {
      continue;
    }
    decoded = true;
    // The same release in another slot (played twice): the same pixels, or the card would get both sizes.
    const SlotCover made_once = slot;
    const auto same = [&made_once](SlotCover& other) {
      other = other.key == made_once.key ? made_once : other;
    };
    std::ranges::for_each(std::span(made.history).first(made.history_count), same);
    std::ranges::for_each(std::span(made.next).first(made.next_count), same);
  }
  return decoded;
}

void BandWorker::plan(const metadb_handle_ptr& track, IWICImagingFactory* imaging) {
  (void)latest_neighborhood(hood_.version, hood_);
  cost_ = Cost{.reshaped = cost_.reshaped, .asked = cost_.asked};
  const Clock::time_point began = Clock::now();
  const std::size_t current = find(track);
  BandPlan made;
  waiting_count_ = 0;
  if (current < hood_.count) {
    key_tracks(current);
    const video::layout::Releases around =
        video::layout::releases_around(std::span(keys_).first(hood_.count), current, slots_);
    fill(made, true, std::span(around.before).first(around.before_count));
    fill(made, false, std::span(around.after).first(around.after_count));
    made.current = release_text(current);
    made.current_key = made.current != nullptr ? video::layout::release_text_key(*made.current) : 0;
  }
  // What is kept, at once, when there is more to come (publish hands nothing that is not new): then the
  // sizes still wanted.
  const std::size_t waiting = waiting_count_;
  if (waiting != 0) {
    publish(made, began, waiting);
  }
  const bool decoded = decode_waiting(made, imaging);
  for (Read& read : reads_) {
    read.bytes.release();  // the files' bytes only while a plan is made (the store keeps its own)
  }
  if (waiting == 0 || decoded) {
    publish(std::move(made), began, 0);
  }
  if (std::exchange(cost_.reshaped, false) && cost_.serving != 0) {
    VideoBoard::instance().add_event(std::format(
        "Band: the layout changed in place: {} covers on the card serve at their size as they are "
        "(slots {} pixels now)",
        cost_.serving, side_));
  }
}

void BandWorker::follow_shape() {
  if (take_shape()) {
    compile_scripts();  // (the spines' may have changed)
    cost_.reshaped = true;
  }
}

void BandWorker::publish(BandPlan made, Clock::time_point began, std::size_t waiting) {
  const auto has_pixels = [](const SlotCover& slot) { return slot.pixels != nullptr; };
  const bool new_pixels =
      std::ranges::any_of(made.history, has_pixels) || std::ranges::any_of(made.next, has_pixels);
  if (made.same_slots(last_) && made.current_key == last_.current_key && !new_pixels) {
    return;  // nothing the picture does not show already
  }
  const auto ms = [](std::chrono::microseconds time) {
    return std::chrono::duration<double, std::milli>(time).count();
  };
  const auto since = [](Clock::time_point from, Clock::time_point until) {
    return std::chrono::duration_cast<std::chrono::microseconds>(until - from);
  };
  const std::string why = cost_.asked
                              ? std::format("asked {:.0f} ms before", ms(since(plan_asked_at_, began)))
                              : std::string("the tracks around changed");
  VideoBoard::instance().add_event(
      waiting != 0
          ? std::format(
                "Band: what is kept in {:.1f} ms ({}): {} kept, {} at another size for now; {} to decode",
                ms(since(began, Clock::now())), why, cost_.kept, cost_.for_now, waiting)
          : std::format("Band: a plan in {:.1f} ms ({}): {} covers read ({:.1f} ms), {} decoded ({:.1f} ms), "
                        "{} kept, {} at another size for now",
                        ms(since(began, Clock::now())), why, cost_.reads, ms(cost_.read_time), cost_.decodes,
                        ms(cost_.decode_time), cost_.kept, cost_.for_now));
  last_ = made;
  last_.current.reset();
  for (SlotCover& slot : last_.history) {
    slot.pixels.reset();
    slot.text.reset();
  }
  for (SlotCover& slot : last_.next) {
    slot.pixels.reset();
    slot.text.reset();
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
