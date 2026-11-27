#include "cover_art.h"

#include <SDK/abort_callback_impl.h>
#include <SDK/album_art.h>

#include <cstddef>
#include <exception>
#include <span>
#include <utility>

#include "core/image_type.h"
#include "core/log.h"

namespace foc {
namespace {

// Larger covers are skipped: the device would spend longer fetching the picture
// than it is worth, and it must hold the decoded image in very little memory.
constexpr std::size_t kMaxImageBytes = std::size_t{8} * 1024 * 1024;

// Returns the track's front cover, or nullptr if it has none a Cast device can show.
std::shared_ptr<const StreamServer::Resource> fetch_cover(const metadb_handle_ptr& track,
                                                          abort_callback& abort) {
  const album_art_extractor_instance_v2::ptr extractor = album_art_manager_v2::get()->open(
      pfc::list_single(track), pfc::list_single(album_art_ids::cover_front), abort);
  const album_art_data_ptr image = extractor->query(album_art_ids::cover_front, abort);
  if (image.is_empty() || image->size() == 0 || image->size() > kMaxImageBytes) {
    return nullptr;
  }
  const std::span<const std::byte> bytes(static_cast<const std::byte*>(image->data()), image->size());
  const ImageType type = sniff_image_type(bytes);
  if (type.content_type.empty()) {
    return nullptr;
  }
  auto resource = std::make_shared<StreamServer::Resource>();
  resource->content_type = type.content_type;
  resource->data.assign(bytes.begin(), bytes.end());
  log(LogLevel::Debug, "cover art: {} bytes of {}", bytes.size(), type.content_type);
  return resource;
}

}  // namespace

struct CoverArtRequest::State {
  explicit State(std::shared_ptr<StreamServer> stream_server)
      : server(std::move(stream_server)), path(server->reserve_resource()) {}

  const std::shared_ptr<StreamServer> server;
  const std::string path;
  abort_callback_impl abort;
};

CoverArtRequest::CoverArtRequest(const metadb_handle_ptr& track, std::shared_ptr<StreamServer> server)
    : state_(std::make_shared<State>(std::move(server))) {
  fb2k::splitTask([state = state_, track] {
    std::shared_ptr<const StreamServer::Resource> cover;
    try {
      cover = fetch_cover(track, state->abort);
    } catch (const std::exception& error) {
      // No cover, unreadable file, or cancelled: all mean "show no picture".
      log(LogLevel::Debug, "no cover art: {}", error.what());
    }
    // Answers a device that is already waiting for the picture. A no-op if the
    // request was destroyed meanwhile: the path has been withdrawn.
    state->server->resolve_resource(state->path, std::move(cover));
  });
}

CoverArtRequest::~CoverArtRequest() {
  state_->abort.set();
  if (!state_->path.empty()) {
    state_->server->withdraw(state_->path);
  }
}

const std::string& CoverArtRequest::path() const noexcept {
  return state_->path;
}

}  // namespace foc
