// The media-channel messages that start a stream on a Cast device, as plain
// functions: what a LOAD and a "play this in the queue now" carry, and which of the
// two a load becomes. Kept apart from the session so they can be tested.
#pragma once

#include <chrono>
#include <cstddef>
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

// A stream the device had been playing has failed: the network between us most likely
// changed or dropped for a moment (a firewall would have stopped it before it played).
// Worth loading again while recoveries in the last while are fewer than this.
inline constexpr std::size_t kMostRecoveries = 3;
[[nodiscard]] bool worth_recovering(bool had_played, PlayerState state, IdleReason reason,
                                    std::size_t recent_recoveries) noexcept;

// A start the device turned down - it would not launch the receiver application, closed the
// connection, or could not be reached - is made again on a new connection: the Chromecast Ultra
// once refused a launch 6 s after its idle screen had come back (2026-12-22), and the cast then
// ended with an error. Worth it while fewer than kMostStartTries have been turned down and the
// first try began less than kStartTriesWithin ago; never for a receiver application the device
// does not know (`launch_error` NOT_FOUND - empty when it was not the launch that failed).
inline constexpr std::size_t kMostStartTries = 3;
inline constexpr std::chrono::seconds kStartTriesWithin{15};
[[nodiscard]] bool worth_starting_again(std::size_t turned_down,
                                        std::chrono::steady_clock::duration since_first,
                                        std::string_view launch_error) noexcept;

// A LOAD the device has not answered in kLoadAnswerWait is sent again (as a new request: an answer
// to the one before is not waited for), and the stream is given up when kMostLoadTries have gone
// unanswered: 24 s in all (one wait of 20 s until 0.0.113). A device answers a LOAD in well under a
// second (the Chromecast Ultra: its reply, then the stream asked for 0.06-0.55 s after the LOAD).
inline constexpr std::chrono::seconds kLoadAnswerWait{8};
inline constexpr std::size_t kMostLoadTries = 3;
// `tries`: LOADs sent for this stream so far, the first included.
[[nodiscard]] bool worth_loading_again(std::size_t tries) noexcept;

[[nodiscard]] json::Value queue_play_now_message(const LoadRequest& request, std::string_view base,
                                                 std::int64_t request_id, std::int64_t media_session);

}  // namespace foc::cast
