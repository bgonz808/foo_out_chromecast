#include "cover_art.h"

#include <SDK/abort_callback_impl.h>
#include <SDK/album_art.h>

#include <cstddef>
#include <exception>
#include <span>
#include <utility>

#include "core/image_type.h"
#include "core/log.h"
#include "core/sync.h"

namespace foc {
namespace {

// Larger covers are skipped: the device would spend longer fetching the picture
// than it is worth, and it must hold the decoded image in very little memory.
constexpr std::size_t kMaxImageBytes = std::size_t{8} * 1024 * 1024;

// Returns the published path, or an empty string if the track has no usable cover.
std::string fetch_and_publish(const metadb_handle_ptr& track, StreamServer& server, abort_callback& abort) {
  const album_art_extractor_instance_v2::ptr extractor = album_art_manager_v2::get()->open(
      pfc::list_single(track), pfc::list_single(album_art_ids::cover_front), abort);
  const album_art_data_ptr image = extractor->query(album_art_ids::cover_front, abort);
  if (image.is_empty() || image->size() == 0 || image->size() > kMaxImageBytes) {
    return {};
  }
  const std::span<const std::byte> bytes(static_cast<const std::byte*>(image->data()), image->size());
  const ImageType type = sniff_image_type(bytes);
  if (type.content_type.empty()) {
    return {};  // not a format a Cast device displays
  }
  auto resource = std::make_shared<StreamServer::Resource>();
  resource->content_type = type.content_type;
  resource->data.assign(bytes.begin(), bytes.end());
  std::string path = server.publish_resource(std::move(resource), type.extension);
  log(LogLevel::Debug, "cover art: {} bytes of {} published at {}", bytes.size(), type.content_type, path);
  return path;
}

}  // namespace

struct CoverArtRequest::State {
  explicit State(std::shared_ptr<StreamServer> stream_server) : server(std::move(stream_server)) {}

  const std::shared_ptr<StreamServer> server;
  abort_callback_impl abort;

  Mutex mutex;
  bool done FOC_GUARDED_BY(mutex) = false;
  bool cancelled FOC_GUARDED_BY(mutex) = false;
  std::string path FOC_GUARDED_BY(mutex);
};

CoverArtRequest::CoverArtRequest(const metadb_handle_ptr& track, std::shared_ptr<StreamServer> server)
    : state_(std::make_shared<State>(std::move(server))) {
  fb2k::splitTask([state = state_, track] {
    std::string path;
    try {
      path = fetch_and_publish(track, *state->server, state->abort);
    } catch (const std::exception& error) {
      // No cover, unreadable file, or cancelled: all mean "show no picture".
      log(LogLevel::Debug, "no cover art: {}", error.what());
    }
    bool withdraw = false;
    {
      const MutexLock lock(state->mutex);
      state->done = true;
      withdraw = state->cancelled;
      if (!withdraw) {
        state->path = path;
      }
    }
    if (withdraw && !path.empty()) {
      state->server->withdraw(path);  // the request was destroyed while we worked
    }
  });
}

CoverArtRequest::~CoverArtRequest() {
  std::string path;
  {
    const MutexLock lock(state_->mutex);
    state_->cancelled = true;
    path = std::exchange(state_->path, {});
  }
  state_->abort.set();
  if (!path.empty()) {
    state_->server->withdraw(path);
  }
}

bool CoverArtRequest::done() const {
  const MutexLock lock(state_->mutex);
  return state_->done;
}

std::string CoverArtRequest::path() const {
  const MutexLock lock(state_->mutex);
  return state_->path;
}

}  // namespace foc
