// What starting a stream sends a Cast device (core/cast/media_messages.h): a LOAD, or
// a skip played within the device's queue - and when each is used.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "core/cast/media_messages.h"
#include "core/cast_session.h"
#include "core/json.h"
#include "testing.h"

namespace {

using foc::LoadRequest;
namespace json = foc::json;

constexpr std::string_view kBase = "http://192.0.2.10:8080";

LoadRequest request(std::string_view content_type) {
  LoadRequest made;
  made.path = "/stream/abc.mp4";
  made.content_type = std::string(content_type);
  made.title = "Song";
  made.image_path = "/art/1.jpg";
  return made;
}

FOC_TEST(media_messages_skip_in_queue_only_when_possible) {
  LoadRequest skip = request("audio/flac");
  skip.in_queue = true;
  FOC_CHECK(foc::cast::play_in_queue(skip, true, false));
  FOC_CHECK(!foc::cast::play_in_queue(skip, false, false));                  // no media session: a LOAD
  FOC_CHECK(!foc::cast::play_in_queue(skip, true, true));                    // an earlier load unanswered
  FOC_CHECK(!foc::cast::play_in_queue(request("audio/flac"), true, false));  // not a skip
}

FOC_TEST(media_messages_queue_play_now_makes_the_new_item_current) {
  const json::Value message = foc::cast::queue_play_now_message(request("video/mp4"), kBase, 7, 42);
  FOC_CHECK(message.string_at("type") == "QUEUE_INSERT");
  FOC_CHECK(message.integer_at("mediaSessionId") == 42 && message.integer_at("requestId") == 7);
  FOC_CHECK(message.integer_at("currentItemIndex") == 0);
  const json::Value* items = message.find("items");
  const json::Array* list = items != nullptr ? items->as_array() : nullptr;
  FOC_CHECK(list != nullptr && list->size() == 1);
  if (list != nullptr && list->size() == 1) {
    const json::Value& item = list->front();
    FOC_CHECK(item.bool_at("autoplay") == true);
    const json::Value* media = item.find("media");
    FOC_CHECK(media != nullptr && media->string_at("contentId") == "http://192.0.2.10:8080/stream/abc.mp4");
    const json::Value* metadata = media != nullptr ? media->find("metadata") : nullptr;
    FOC_CHECK(metadata != nullptr && metadata->integer_at("metadataType") == 0);  // video: generic
  }
}

// A queued skip: the replaced item's "interrupted" end is ours while the jump is pending;
// any other end, or one after the new item plays, is real.
FOC_TEST(media_messages_our_jump_is_not_an_interruption) {
  using foc::IdleReason;
  using foc::PlayerState;
  FOC_CHECK(foc::cast::ended_by_our_jump(true, PlayerState::Idle, IdleReason::Interrupted));
  FOC_CHECK(!foc::cast::ended_by_our_jump(false, PlayerState::Idle, IdleReason::Interrupted));
  FOC_CHECK(!foc::cast::ended_by_our_jump(true, PlayerState::Idle, IdleReason::Error));
  FOC_CHECK(!foc::cast::ended_by_our_jump(true, PlayerState::Idle, IdleReason::Cancelled));
  FOC_CHECK(!foc::cast::ended_by_our_jump(true, PlayerState::Playing, IdleReason::None));
}

// A stream that failed after it had played is loaded again (the network changed or
// dropped), a few times; one that never played is a real failure (a firewall).
FOC_TEST(media_messages_a_stream_that_played_and_failed_is_recovered) {
  using foc::IdleReason;
  using foc::PlayerState;
  FOC_CHECK(foc::cast::worth_recovering(true, PlayerState::Idle, IdleReason::Error, 0));
  FOC_CHECK(foc::cast::worth_recovering(true, PlayerState::Idle, IdleReason::Error,
                                        foc::cast::kMostRecoveries - 1));
  FOC_CHECK(
      !foc::cast::worth_recovering(true, PlayerState::Idle, IdleReason::Error, foc::cast::kMostRecoveries));
  FOC_CHECK(!foc::cast::worth_recovering(false, PlayerState::Idle, IdleReason::Error, 0));
  FOC_CHECK(!foc::cast::worth_recovering(true, PlayerState::Idle, IdleReason::Finished, 0));
  FOC_CHECK(!foc::cast::worth_recovering(true, PlayerState::Idle, IdleReason::Interrupted, 0));
  FOC_CHECK(!foc::cast::worth_recovering(true, PlayerState::Playing, IdleReason::None, 0));
}

// A start the device turned down is made again: a few times, soon after the first try, and
// never for a receiver application it does not know.
FOC_TEST(media_messages_a_start_turned_down_is_made_again_a_few_times) {
  using std::chrono::seconds;
  constexpr std::size_t kMost = foc::cast::kMostStartTries;
  FOC_CHECK(foc::cast::worth_starting_again(1, seconds{1}, "CANCELLED"));
  FOC_CHECK(foc::cast::worth_starting_again(1, seconds{5}, ""));  // could not connect, say
  FOC_CHECK(foc::cast::worth_starting_again(kMost - 1, seconds{1}, "unknown"));
  FOC_CHECK(!foc::cast::worth_starting_again(kMost, seconds{1}, "CANCELLED"));
  FOC_CHECK(!foc::cast::worth_starting_again(1, foc::cast::kStartTriesWithin, ""));
  FOC_CHECK(!foc::cast::worth_starting_again(1, seconds{1}, "NOT_FOUND"));
}

FOC_TEST(media_messages_an_unanswered_load_is_sent_again_twice) {
  FOC_CHECK(foc::cast::worth_loading_again(1));
  FOC_CHECK(foc::cast::worth_loading_again(foc::cast::kMostLoadTries - 1));
  FOC_CHECK(!foc::cast::worth_loading_again(foc::cast::kMostLoadTries));
  // Given up no later than the single wait it replaces, plus one wait.
  FOC_CHECK(foc::cast::kLoadAnswerWait * foc::cast::kMostLoadTries <= std::chrono::seconds{24});
}

FOC_TEST(media_messages_load_waits_paused_when_asked) {
  const json::Value message = foc::cast::load_message(request("audio/flac"), kBase, 3, "app-1", true);
  FOC_CHECK(message.string_at("type") == "LOAD");
  FOC_CHECK(message.string_at("sessionId") == "app-1");
  FOC_CHECK(message.bool_at("autoplay") == false);
  FOC_CHECK(message.integer_at("currentTime") == 0);
  const json::Value* media = message.find("media");
  const json::Value* metadata = media != nullptr ? media->find("metadata") : nullptr;
  FOC_CHECK(metadata != nullptr && metadata->integer_at("metadataType") == 3);  // sound: music track
}

// A stream is told to the device as buffered unless asked otherwise - what every cast
// measured so far was - and as live only by the request's own word (an experiment's
// switch must not change what is sent when it is off).
FOC_TEST(media_messages_a_stream_is_buffered_unless_it_is_asked_live) {
  LoadRequest usual = request("video/mp4");
  const json::Value buffered = foc::cast::load_message(usual, kBase, 1, "app-1", true);
  const json::Value* media = buffered.find("media");
  FOC_CHECK(media != nullptr && media->string_at("streamType") == "BUFFERED");
  usual.live = true;
  const json::Value live = foc::cast::load_message(usual, kBase, 2, "app-1", true);
  media = live.find("media");
  FOC_CHECK(media != nullptr && media->string_at("streamType") == "LIVE");
  // Nothing else of the message differs.
  FOC_CHECK(media != nullptr && media->string_at("contentType") == "video/mp4");
  FOC_CHECK(live.bool_at("autoplay") == false && live.integer_at("currentTime") == 0);
}

}  // namespace
