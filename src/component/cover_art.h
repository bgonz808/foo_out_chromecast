// Front-cover lookup for one track, done off the playback thread.
//
// Extracting embedded or folder artwork means file (sometimes network) I/O, which
// must never happen on the thread that feeds audio and must never delay the audio
// either. So the image's URL exists immediately: it is reserved on the stream
// server when the request is created, and can go to the device with the stream. The
// lookup then runs on a worker and supplies the content when it has it. If the
// device asks for the picture before that, the server simply answers a little later.
#pragma once

#include <SDK/foobar2000.h>

#include <memory>
#include <string>

#include "core/stream_server.h"

namespace foc {

class CoverArtRequest {
 public:
  CoverArtRequest(const metadb_handle_ptr& track, std::shared_ptr<StreamServer> server);
  // Cancels a lookup still in progress and withdraws the image.
  ~CoverArtRequest();
  CoverArtRequest(const CoverArtRequest&) = delete;
  CoverArtRequest& operator=(const CoverArtRequest&) = delete;
  CoverArtRequest(CoverArtRequest&&) = delete;
  CoverArtRequest& operator=(CoverArtRequest&&) = delete;

  // URL path of the image on the stream server. Valid at once; empty only if the
  // server could not reserve one.
  [[nodiscard]] const std::string& path() const noexcept;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace foc
