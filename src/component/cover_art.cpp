#include "cover_art.h"

#include <SDK/abort_callback_impl.h>
#include <SDK/album_art.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <span>
#include <utility>

#include "core/image_type.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/trace.h"

namespace foc {
namespace {

// Larger covers are skipped: the device would spend longer fetching the picture
// than it is worth, and it must hold the decoded image in very little memory.
constexpr std::size_t kMaxImageBytes = std::size_t{8} * 1024 * 1024;

// The covers read lately (track_cover): a fixed shelf of four, the oldest place taken next.
class CoverShelf {
 public:
  using Bytes = std::shared_ptr<const std::vector<std::byte>>;

  Bytes get(const metadb_handle_ptr& track, abort_callback& abort) FOC_EXCLUDES(mutex_) {
    constexpr std::chrono::milliseconds kLook{50};
    {
      MutexLock lock(mutex_);
      for (const Place* place = find(track); place != nullptr; place = find(track)) {
        if (place->ready) {
          return place->bytes;
        }
        (void)read_.wait_for(lock, kLook);  // another thread is reading it
        abort.check();
      }
      places_.at(next_) = Place{.track = track, .bytes = nullptr, .ready = false};
      next_ = (next_ + 1) % places_.size();
    }
    Bytes bytes;
    try {
      bytes = read(track, abort);
    } catch (...) {
      put(track, nullptr);  // (those waiting read it themselves)
      throw;
    }
    return put(track, std::move(bytes));
  }

 private:
  struct Place {
    metadb_handle_ptr track;
    Bytes bytes;
    bool ready = false;
  };

  [[nodiscard]] const Place* find(const metadb_handle_ptr& track) const FOC_REQUIRES(mutex_) {
    const auto found =
        std::ranges::find_if(places_, [&](const Place& place) { return place.track == track; });
    return found != places_.end() ? &*found : nullptr;
  }

  static Bytes read(const metadb_handle_ptr& track, abort_callback& abort) {
    const album_art_extractor_instance_v2::ptr extractor = album_art_manager_v2::get()->open(
        pfc::list_single(track), pfc::list_single(album_art_ids::cover_front), abort);
    const album_art_data_ptr image = extractor->query(album_art_ids::cover_front, abort);
    if (image.is_empty() || image->size() == 0) {
      return nullptr;
    }
    const std::span<const std::byte> bytes(static_cast<const std::byte*>(image->data()), image->size());
    return std::make_shared<const std::vector<std::byte>>(bytes.begin(), bytes.end());
  }

  // Into its place, ready; identical bytes already kept become the same object.
  Bytes put(const metadb_handle_ptr& track, Bytes bytes) FOC_EXCLUDES(mutex_) {
    {
      const MutexLock lock(mutex_);
      if (bytes != nullptr) {
        for (const Place& kept : places_) {
          if (kept.ready && kept.bytes != nullptr && kept.bytes->size() == bytes->size() &&
              std::memcmp(kept.bytes->data(), bytes->data(), bytes->size()) == 0) {
            bytes = kept.bytes;
            break;
          }
        }
      }
      for (Place& place : places_) {
        if (place.track == track && !place.ready) {
          place.bytes = bytes;
          place.ready = true;
        }
      }
    }
    read_.notify_all();
    return bytes;
  }

  Mutex mutex_;
  CondVar read_;
  std::array<Place, 4> places_ FOC_GUARDED_BY(mutex_);
  std::size_t next_ FOC_GUARDED_BY(mutex_) = 0;
};

CoverShelf& shelf() {
  static CoverShelf kept;
  return kept;
}

// Returns the track's front cover, or nullptr if it has none a Cast device can show.
std::shared_ptr<const StreamServer::Resource> fetch_cover(const metadb_handle_ptr& track,
                                                          abort_callback& abort) {
  const std::shared_ptr<const std::vector<std::byte>> image = track_cover(track, abort);
  if (image == nullptr || image->size() > kMaxImageBytes) {
    return nullptr;
  }
  const std::span<const std::byte> bytes(*image);
  const ImageType type = sniff_image_type(bytes);
  if (type.content_type.empty()) {
    return nullptr;
  }
  auto resource = std::make_shared<StreamServer::Resource>();
  resource->content_type = type.content_type;
  resource->extension = type.extension;
  resource->data.assign(bytes.begin(), bytes.end());
  log(LogLevel::Debug, "cover art: {} bytes of {}", bytes.size(), type.content_type);
  return resource;
}

}  // namespace

std::shared_ptr<const std::vector<std::byte>> track_cover(const metadb_handle_ptr& track,
                                                          abort_callback& abort) {
  return shelf().get(track, abort);
}

struct CoverArtRequest::State {
  explicit State(std::shared_ptr<StreamServer> stream_server)
      : server(std::move(stream_server)), reserved_path(server->reserve_resource()) {}

  const std::shared_ptr<StreamServer> server;
  // Reserved when the request is created; answers until the picture is known.
  const std::string reserved_path;
  abort_callback_impl abort;

  Mutex mutex;
  // The picture's own path, once the lookup has found one.
  std::string content_path FOC_GUARDED_BY(mutex);
};

CoverArtRequest::CoverArtRequest(const metadb_handle_ptr& track, std::shared_ptr<StreamServer> server)
    : state_(std::make_shared<State>(std::move(server))) {
  fb2k::splitTask([state = state_, track] {
    std::shared_ptr<const StreamServer::Resource> cover;
    const auto started = std::chrono::steady_clock::now();
    try {
      cover = fetch_cover(track, state->abort);
    } catch (const std::exception& error) {
      // No cover, unreadable file, or cancelled: all mean "show no picture".
      log(LogLevel::Debug, "no cover art: {}", error.what());
    }
    const auto took =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    trace::art_loaded(static_cast<std::uint32_t>(cover ? cover->data.size() : 0),
                      static_cast<std::uint32_t>(took.count()));
    // Answers a device that is already waiting for the picture. A no-op if the
    // request was destroyed meanwhile: the reserved path has been withdrawn.
    std::string content_path = state->server->resolve_resource(state->reserved_path, std::move(cover));
    const MutexLock lock(state->mutex);
    state->content_path = std::move(content_path);
  });
}

CoverArtRequest::~CoverArtRequest() {
  state_->abort.set();
  if (!state_->reserved_path.empty()) {
    // Also releases the picture itself, unless another track still shows it.
    state_->server->withdraw(state_->reserved_path);
  }
}

std::string CoverArtRequest::path() const {
  const MutexLock lock(state_->mutex);
  return state_->content_path.empty() ? state_->reserved_path : state_->content_path;
}

}  // namespace foc
