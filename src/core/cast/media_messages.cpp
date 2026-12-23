#include "media_messages.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "core/cast_session.h"
#include "core/json.h"

namespace foc::cast {

json::Value media_information(const LoadRequest& request, std::string_view base) {
  const std::string root(base);
  // What a device with a screen shows while playing. For sound it is told "a music
  // track" and shows its music screen (title, artist, art). For video it must be told
  // otherwise: given a music track it keeps that screen up and plays only the sound
  // (seen on a Chromecast Ultra, 2026-11-28).
  constexpr int kMetadataTypeGeneric = 0;
  constexpr int kMetadataTypeMusicTrack = 3;
  json::ObjectBuilder metadata;
  metadata.add("metadataType",
               request.content_type.starts_with("video/") ? kMetadataTypeGeneric : kMetadataTypeMusicTrack);
  if (!request.title.empty()) {
    metadata.add("title", request.title);
  }
  if (!request.artist.empty()) {
    metadata.add("artist", request.artist);
  }
  if (!request.album.empty()) {
    metadata.add("albumName", request.album);
  }
  if (!request.album_artist.empty()) {
    metadata.add("albumArtist", request.album_artist);
  }
  if (!request.composer.empty()) {
    metadata.add("composer", request.composer);
  }
  if (!request.release_date.empty()) {
    metadata.add("releaseDate", request.release_date);
  }
  if (request.track_number > 0) {
    metadata.add("trackNumber", request.track_number);
  }
  if (request.disc_number > 0) {
    metadata.add("discNumber", request.disc_number);
  }
  if (!request.image_path.empty()) {
    json::Array images;
    images.push_back(json::ObjectBuilder().add("url", root + request.image_path).build());
    metadata.add("images", json::Value(std::move(images)));
  }
  json::ObjectBuilder media;
  media.add("contentId", root + request.path)
      .add("contentType", request.content_type)
      .add("streamType", request.live ? "LIVE" : "BUFFERED")
      .add("metadata", metadata.build());
  if (request.duration_seconds > 0.0) {
    media.add("duration", request.duration_seconds);
  }
  return media.build();
}

bool play_in_queue(const LoadRequest& request, bool media_session_open, bool awaiting_answer) noexcept {
  return request.in_queue && media_session_open && !awaiting_answer;
}

json::Value load_message(const LoadRequest& request, std::string_view base, std::int64_t request_id,
                         std::string_view app_session, bool paused) {
  return json::ObjectBuilder()
      .add("type", "LOAD")
      .add("requestId", request_id)
      .add("sessionId", app_session)
      .add("media", media_information(request, base))
      .add("autoplay", !paused)
      .add("currentTime", 0)
      .build();
}

bool ended_by_our_jump(bool jump_pending, PlayerState state, IdleReason reason) noexcept {
  return jump_pending && state == PlayerState::Idle && reason == IdleReason::Interrupted;
}

bool worth_recovering(bool had_played, PlayerState state, IdleReason reason,
                      std::size_t recent_recoveries) noexcept {
  return had_played && state == PlayerState::Idle && reason == IdleReason::Error &&
         recent_recoveries < kMostRecoveries;
}

bool worth_starting_again(std::size_t turned_down, std::chrono::steady_clock::duration since_first,
                          std::string_view launch_error) noexcept {
  return turned_down < kMostStartTries && since_first < kStartTriesWithin && launch_error != "NOT_FOUND";
}

bool worth_loading_again(std::size_t tries) noexcept {
  return tries < kMostLoadTries;
}

json::Value queue_play_now_message(const LoadRequest& request, std::string_view base, std::int64_t request_id,
                                   std::int64_t media_session) {
  json::Array items;
  items.push_back(
      json::ObjectBuilder().add("media", media_information(request, base)).add("autoplay", true).build());
  return json::ObjectBuilder()
      .add("type", "QUEUE_INSERT")
      .add("mediaSessionId", media_session)
      .add("requestId", request_id)
      .add("items", json::Value(std::move(items)))
      .add("currentItemIndex", 0)
      .build();
}

}  // namespace foc::cast
