#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/diagnostics/own_heap.h"
#include "core/json.h"
#include "core/memory/stack_arena.h"
#include "testing.h"

namespace {

using foc::json::ObjectBuilder;
using foc::json::parse;
using foc::json::serialize;
using foc::json::Value;
using foc::test::value_or_fail;

// Parses `text`, recording a failure (and yielding null) if it is not valid JSON.
Value parsed(std::string_view text) {
  return value_or_fail(parse(text));
}

FOC_TEST(json_parses_scalars) {
  FOC_CHECK(parsed("null").is_null());
  FOC_CHECK(parsed("true").as_bool() == true);
  FOC_CHECK(parsed(" false ").as_bool() == false);
  FOC_CHECK(parsed("42").as_integer() == 42);
  FOC_CHECK(parsed("-0.5e1").as_number() == -5.0);
  FOC_CHECK(parsed(R"("hi")").as_string() == "hi");
}

FOC_TEST(json_parses_nested_documents) {
  const Value doc =
      parsed(R"({"type":"MEDIA_STATUS","status":[{"mediaSessionId":7,"currentTime":1.25}],"ok":true})");
  FOC_CHECK(doc.string_at("type") == "MEDIA_STATUS");
  FOC_CHECK(doc.bool_at("ok") == true);
  const Value* status = doc.find("status");
  const foc::json::Array* entries = status != nullptr ? status->as_array() : nullptr;
  FOC_CHECK(entries != nullptr && entries->size() == 1);
  if (entries != nullptr && !entries->empty()) {
    FOC_CHECK(entries->front().integer_at("mediaSessionId") == 7);
    FOC_CHECK(entries->front().number_at("currentTime") == 1.25);
  }
  FOC_CHECK(doc.find("missing") == nullptr);
  FOC_CHECK(!doc.string_at("ok").has_value());
}

FOC_TEST(json_decodes_escapes) {
  FOC_CHECK(parsed(R"("a\"b\\c\/d\n\t")").as_string() == "a\"b\\c/d\n\t");
  // U+00E9 (2 bytes), U+20AC (3 bytes), U+1F3B5 via surrogate pair (4 bytes).
  FOC_CHECK(parsed(R"("\u00e9\u20AC\ud83c\udfb5")").as_string() == "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x8E\xB5");
}

FOC_TEST(json_rejects_malformed_text) {
  for (const std::string_view text :
       {std::string_view(), std::string_view("{"), std::string_view("[1,]"), std::string_view(R"({"a":})"),
        std::string_view(R"({"a" 1})"), std::string_view("tru"), std::string_view("01"),
        std::string_view("1."), std::string_view("1e"), std::string_view("-"), std::string_view(R"("abc)"),
        std::string_view(R"("\x")"), std::string_view(R"("\ud83c")"), std::string_view(R"("\udfb5")"),
        std::string_view(R"("\u12")"), std::string_view("1 2"), std::string_view(R"({"a":1,})"),
        std::string_view("\"a\nb\"")}) {
    FOC_CHECK(!parse(text).has_value());
  }
}

FOC_TEST(json_limits_nesting_depth) {
  const std::string shallow = std::string(foc::json::kMaxDepth, '[') + std::string(foc::json::kMaxDepth, ']');
  FOC_CHECK(parse(shallow).has_value());
  const std::string deep = std::string(1000, '[') + std::string(1000, ']');
  FOC_CHECK(!parse(deep).has_value());
}

FOC_TEST(json_integer_requires_exact_value) {
  FOC_CHECK(!parsed("1.5").as_integer().has_value());
  FOC_CHECK(!parsed("1e300").as_integer().has_value());
  FOC_CHECK(parsed("1e3").as_integer() == 1000);
}

FOC_TEST(json_serializes_compactly) {
  const Value value = ObjectBuilder()
                          .add("type", "LOAD")
                          .add("requestId", 3)
                          .add("autoplay", true)
                          .add("level", 0.25)
                          .add("media", ObjectBuilder().add("contentId", "http://h/p").build())
                          .build();
  FOC_CHECK(
      serialize(value) ==
      R"({"type":"LOAD","requestId":3,"autoplay":true,"level":0.25,"media":{"contentId":"http://h/p"}})");
}

FOC_TEST(json_escapes_on_output) {
  FOC_CHECK(serialize(Value("q\"b\\n\n\x01")) == R"("q\"b\\n\n\u0001")");
  FOC_CHECK(serialize(Value("\xC3\xA9")) == "\"\xC3\xA9\"");
}

FOC_TEST(json_round_trips) {
  const std::string text = R"({"a":[1,2.5,"x",null,false],"b":{"c":-7}})";
  FOC_CHECK(serialize(parsed(text)) == text);
}

// A device's media status (as one arrives several times a second while casting), parsed into
// an arena on the stack as the session parses it: read as from the heap, and the heap is
// not asked once. A copy of a value out of it is on the heap again (it outlives the arena).
FOC_TEST(json_parsed_into_an_arena_asks_the_heap_for_nothing) {
  constexpr std::string_view kStatus =
      R"({"type":"MEDIA_STATUS","status":[{"mediaSessionId":1,"playbackRate":1,"playerState":"PLAYING","currentTime":12.5,"supportedMediaCommands":12303,"volume":{"level":1,"muted":false},"media":{"contentId":"http://192.168.1.2:8080/stream.mp4","streamType":"LIVE","contentType":"video/mp4","metadata":{"metadataType":3,"title":"A title \u00e9","artist":"An artist","images":[{"url":"http://192.168.1.2:8080/art.jpg"}]}},"currentItemId":1,"items":[{"itemId":1,"media":{"contentId":"x"},"autoplay":true}],"repeatMode":"REPEAT_OFF"}],"requestId":0})";
  // The status's first entry, and what is read from it - each step checked.
  const auto read = [](const foc::json::Value& status) {
    const foc::json::Value* entries = status.find("status");
    const foc::json::Array* list = entries != nullptr ? entries->as_array() : nullptr;
    if (list == nullptr || list->size() != 1) {
      return false;
    }
    const foc::json::Value& entry = list->front();
    const foc::json::Value* media = entry.find("media");
    const foc::json::Value* metadata = media != nullptr ? media->find("metadata") : nullptr;
    return entry.string_at("playerState") == "PLAYING" && entry.number_at("currentTime") == 12.5 &&
           metadata != nullptr && metadata->string_at("title") == "A title \xC3\xA9";
  };
  const std::uint64_t before = foc::own_heap::figures().allocations;
  {
    foc::StackArena<16384> arena;
    const std::optional<foc::json::Value> status = foc::json::parse(kStatus, arena.resource());
    FOC_CHECK(status.has_value() && read(*status));
  }
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
  // The same text on the heap reads the same, and a copy out of the arena's tree outlives it.
  foc::json::Value kept;
  {
    foc::StackArena<16384> arena;
    if (const std::optional<foc::json::Value> status = foc::json::parse(kStatus, arena.resource()); status) {
      kept = *status;  // (a copy: on the heap)
    }
  }
  FOC_CHECK(read(kept));
  const std::optional<foc::json::Value> on_heap = foc::json::parse(kStatus);
  FOC_CHECK(on_heap.has_value() && read(*on_heap) &&
            foc::json::serialize(*on_heap) == foc::json::serialize(kept));
}

}  // namespace
