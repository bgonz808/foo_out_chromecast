// The media-channel messages that start a stream on a Cast device, as plain
// functions: what a LOAD and a "play this in the queue now" carry, and which of the
// two a load becomes. Kept apart from the session so they can be tested.
#pragma once

#include <cstdint>
#include <string_view>

#include "core/cast_session.h"
#include "core/json.h"

namespace foc::cast {

// The MediaInformation describing `request`; its URLs start with `base`
// ("http://host:port", as the device reaches this machine).
[[nodiscard]] json::Value media_information(const LoadRequest& request, std::string_view base);

// Whether a load is played as a new item of the device's playing queue (it keeps its
// player) instead of loaded afresh: asked for, a media session open, and no earlier
// load still waiting for the device's answer.
[[nodiscard]] bool play_in_queue(const LoadRequest& request, bool media_session_open,
                                 bool awaiting_answer) noexcept;

// LOAD: replaces whatever the receiver plays; paused, it waits for a PLAY.
[[nodiscard]] json::Value load_message(const LoadRequest& request, std::string_view base,
                                       std::int64_t request_id, std::string_view app_session, bool paused);

// QUEUE_INSERT with the new item made current at once: played within `media_session`.
// While a play-now insert of ours is under way (`jump_pending`), the item it replaces
// ends "interrupted": that is the hand-over we asked for, not somebody stopping
// playback on the device. True when a status is that.
[[nodiscard]] bool ended_by_our_jump(bool jump_pending, PlayerState state, IdleReason reason) noexcept;

[[nodiscard]] json::Value queue_play_now_message(const LoadRequest& request, std::string_view base,
                                                 std::int64_t request_id, std::int64_t media_session);

}  // namespace foc::cast
