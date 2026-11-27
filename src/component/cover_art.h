// Front-cover lookup for one track, done off the playback thread.
//
// Extracting embedded or folder artwork means file I/O, which must never happen on
// the thread that feeds audio. A CoverArtRequest starts the lookup on a worker,
// publishes the image on the stream server when it is found, and withdraws it again
// when the request is destroyed.
#pragma once

#include <SDK/foobar2000.h>

#include <memory>
#include <string>

#include "core/stream_server.h"

namespace foc {

class CoverArtRequest {
 public:
  CoverArtRequest(const metadb_handle_ptr& track, std::shared_ptr<StreamServer> server);
  // Cancels a lookup still in progress and withdraws the published image.
  ~CoverArtRequest();
  CoverArtRequest(const CoverArtRequest&) = delete;
  CoverArtRequest& operator=(const CoverArtRequest&) = delete;
  CoverArtRequest(CoverArtRequest&&) = delete;
  CoverArtRequest& operator=(CoverArtRequest&&) = delete;

  // True once the lookup has finished, whether or not it found anything.
  [[nodiscard]] bool done() const;
  // URL path of the image on the stream server; empty if there is none (yet).
  [[nodiscard]] std::string path() const;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace foc
