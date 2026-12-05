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

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/stream_server.h"

namespace foc {

// A track's front cover as foobar2000 read it: its own object kept, the bytes never copied.
class CoverBytes {
 public:
  explicit CoverBytes(album_art_data_ptr data) noexcept : data_(std::move(data)) {}
  [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
    return {static_cast<const std::byte*>(data_->data()), data_->size()};
  }

 private:
  album_art_data_ptr data_;
};

// The track's front cover as its file's bytes, read once and shared: the output (the device's
// artwork) and the picture (its layout) ask for the same track within moments of each other,
// and the one asking second waits for the first read instead of reading it again (each read is
// the file's - sometimes the network's - I/O, and a buffer of up to megabytes). The last four
// tracks' are kept; identical bytes are one object (an album's tracks share theirs), so "the
// same cover" is a pointer comparison. nullptr: none. Never on the playback thread: it waits on
// I/O. Throws when `abort` is set.
[[nodiscard]] std::shared_ptr<const CoverBytes> track_cover(const metadb_handle_ptr& track,
                                                            abort_callback& abort);
// At quit: the covers kept are let go and their wait stopped (before the process ends).
void let_go_covers();

class CoverArtRequest {
 public:
  CoverArtRequest(const metadb_handle_ptr& track, std::shared_ptr<StreamServer> server);
  // Cancels a lookup still in progress and withdraws the image.
  ~CoverArtRequest();
  CoverArtRequest(const CoverArtRequest&) = delete;
  CoverArtRequest& operator=(const CoverArtRequest&) = delete;
  CoverArtRequest(CoverArtRequest&&) = delete;
  CoverArtRequest& operator=(CoverArtRequest&&) = delete;

  // URL path of the image on the stream server. Valid at once: before the lookup
  // has finished it is a reserved path that the server answers when the picture is
  // ready; afterwards it is the picture's own content-derived path, which a device
  // that has seen the picture before already has cached. Empty only if the server
  // could not reserve a path.
  [[nodiscard]] std::string path() const;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace foc
