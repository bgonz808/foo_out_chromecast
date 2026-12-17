// JSON read in place and written straight into a kept string (core/json/view.h, writer.h):
// read as the tree reads (json.h) on what the device sends, nothing allocated however the
// text goes, and text that is not JSON - cut anywhere, bytes changed - read as absent, not
// a crash.
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

#include "core/diagnostics/own_heap.h"
#include "core/json.h"
#include "core/json/view.h"
#include "core/json/writer.h"
#include "core/memory/stack_arena.h"
#include "testing.h"

namespace {

using foc::json::Unescaped;
using foc::json::View;
using foc::json::Writer;
using Kind = View::Kind;

// A media status as the TV sends one, several a second while casting (the arena test's,
// json.cpp's), and a receiver status.
constexpr std::string_view kMediaStatus =
    R"({"type":"MEDIA_STATUS","status":[{"mediaSessionId":1,"playbackRate":1,"playerState":"PLAYING","currentTime":12.5,"supportedMediaCommands":12303,"volume":{"level":1,"muted":false},"media":{"contentId":"http://192.168.1.2:8080/stream.mp4","streamType":"LIVE","contentType":"video/mp4","metadata":{"metadataType":3,"title":"A title \u00e9","artist":"An artist","images":[{"url":"http://192.168.1.2:8080/art.jpg"}]}},"currentItemId":1,"items":[{"itemId":1,"media":{"contentId":"x"},"autoplay":true}],"repeatMode":"REPEAT_OFF"}],"requestId":0})";
constexpr std::string_view kReceiverStatus =
    R"({"requestId":0,"status":{"applications":[{"appId":"E8C28D3C","displayName":"Backdrop","isIdleScreen":true,"sessionId":"a1","statusText":"","transportId":"t1"},{"appId":"CC1AD845","displayName":"Default Media Receiver","isIdleScreen":false,"namespaces":[{"name":"urn:x-cast:com.google.cast.media"}],"sessionId":"5b1e-77","statusText":"Casting","transportId":"5b1e-77"}],"isActiveInput":true,"isStandBy":false,"userEq":{},"volume":{"controlType":"master","level":0.35,"muted":false,"stepInterval":0.05}},"type":"RECEIVER_STATUS"})";

// What the session reads of a media status, through the reader.
struct MediaRead {
  std::optional<std::int64_t> request;
  std::optional<std::int64_t> session;
  std::optional<double> position;
  std::string state;
  std::string title;
  std::string content;
  std::optional<std::int64_t> item;
  std::optional<bool> muted;
};

MediaRead read_media(View status) {
  MediaRead read;
  read.request = status["requestId"].integer();
  for (const View entry : status["status"].items()) {
    read.session = entry["mediaSessionId"].integer();
    read.position = entry["currentTime"].number();
    read.state = entry["playerState"].plain().value_or("");
    Unescaped room;
    read.title = entry["media"]["metadata"]["title"].text(room).value_or("");
    read.content = entry["media"]["contentId"].plain().value_or("");
    for (const View item : entry["items"].items()) {
      read.item = item["itemId"].integer();
    }
    read.muted = entry["volume"]["muted"].boolean();
  }
  return read;
}

// The same through the tree.
MediaRead read_media(const foc::json::Value& status) {
  MediaRead read;
  read.request = status.integer_at("requestId");
  const foc::json::Value* entries = status.find("status");
  const foc::json::Array* list = entries != nullptr ? entries->as_array() : nullptr;
  for (const foc::json::Value& entry : list != nullptr ? *list : foc::json::Array()) {
    read.session = entry.integer_at("mediaSessionId");
    read.position = entry.number_at("currentTime");
    read.state = entry.string_at("playerState").value_or("");
    const foc::json::Value* media = entry.find("media");
    const foc::json::Value* metadata = media != nullptr ? media->find("metadata") : nullptr;
    read.title = metadata != nullptr ? metadata->string_at("title").value_or("") : "";
    read.content = media != nullptr ? media->string_at("contentId").value_or("") : "";
    if (const foc::json::Value* items = entry.find("items");
        items != nullptr && items->as_array() != nullptr) {
      for (const foc::json::Value& item : *items->as_array()) {
        read.item = item.integer_at("itemId");
      }
    }
    const foc::json::Value* volume = entry.find("volume");
    read.muted = volume != nullptr ? volume->bool_at("muted") : std::nullopt;
  }
  return read;
}

bool same(const MediaRead& one, const MediaRead& other) {
  return one.request == other.request && one.session == other.session && one.position == other.position &&
         one.state == other.state && one.title == other.title && one.content == other.content &&
         one.item == other.item && one.muted == other.muted;
}

FOC_TEST(json_view_reads_a_media_status_as_the_tree_does) {
  const MediaRead read = read_media(View::of(kMediaStatus));
  FOC_CHECK(read.request == 0 && read.session == 1 && read.position == 12.5);
  FOC_CHECK(read.state == "PLAYING" && read.title == "A title \xC3\xA9" && read.item == 1);
  FOC_CHECK(read.content == "http://192.168.1.2:8080/stream.mp4" && read.muted == false);
  const std::optional<foc::json::Value> tree = foc::json::parse(kMediaStatus);
  FOC_CHECK(tree.has_value() && same(read, read_media(*tree)));
  const View status = View::of(kMediaStatus);
  FOC_CHECK(status.kind() == Kind::Object && status["type"].is("MEDIA_STATUS"));
  FOC_CHECK(status["status"].kind() == Kind::Array && status["missing"].absent());
  FOC_CHECK(status["type"].kind() == Kind::String && !status["type"].is("MEDIA"));
}

FOC_TEST(json_view_finds_an_application_in_a_receiver_status) {
  const View status = View::of(kReceiverStatus)["status"];
  FOC_CHECK(status["volume"]["level"].number() == 0.35 && status["volume"]["muted"].boolean() == false);
  FOC_CHECK(status["isActiveInput"].boolean() == true && status["isStandBy"].boolean() == false);
  View ours;
  for (const View application : status["applications"].items()) {
    if (application["appId"].is("CC1AD845")) {
      ours = application;
    }
  }
  FOC_CHECK(!ours.absent() && ours["transportId"].plain() == "5b1e-77" &&
            ours["sessionId"].plain() == "5b1e-77");
  FOC_CHECK(View::of(kReceiverStatus)["type"].is("RECEIVER_STATUS"));
  std::size_t count = 0;
  for (const View application : status["applications"].items()) {
    count += application.kind() == Kind::Object ? 1 : 0;
  }
  FOC_CHECK(count == 2);
}

FOC_TEST(json_view_reads_scalars_and_escapes_as_the_tree_does) {
  FOC_CHECK(View::of(" null ").kind() == Kind::Null && View::of("true").boolean() == true);
  FOC_CHECK(View::of("false").boolean() == false && View::of("42").integer() == 42);
  FOC_CHECK(View::of("-0.5e1").number() == -5.0 && View::of("1.0").integer() == 1);
  FOC_CHECK(!View::of("1.5").integer().has_value() && !View::of("1e400").number().has_value());
  FOC_CHECK(View::of("01").absent() && View::of("truex").absent() && View::of("-").absent());
  FOC_CHECK(View::of("\"hi\"").plain() == "hi" && View::of("\"hi\"").is("hi"));
  // Escapes: none plain; read unescaped; compared as what they stand for; keys too.
  const View escaped = View::of(R"("a\"b\\c\/\n\u00e9\ud83d\ude00")");
  FOC_CHECK(!escaped.plain().has_value());
  Unescaped room;
  FOC_CHECK(escaped.text(room) == "a\"b\\c/\n\xC3\xA9\xF0\x9F\x98\x80");
  FOC_CHECK(escaped.is("a\"b\\c/\n\xC3\xA9\xF0\x9F\x98\x80") && !escaped.is("a\"b"));
  FOC_CHECK(View::of(R"({"ty\u0070e":"x"})")["type"].is("x"));
  Unescaped broken;
  FOC_CHECK(!View::of(R"("\ud800")").text(broken).has_value() && !View::of(R"("\q")").is("q"));
  FOC_CHECK(!View::of(R"("\udc00")").is("x"));
  // Whitespace anywhere JSON allows it.
  const View spaced = View::of(" {\n \"a\" : [ 1 , 2 ] ,\t\"b\" : { \"c\" : true } } ");
  FOC_CHECK(spaced["b"]["c"].boolean() == true);
  std::int64_t sum = 0;
  for (const View value : spaced["a"].items()) {
    sum += value.integer().value_or(0);
  }
  FOC_CHECK(sum == 3);
  FOC_CHECK(View::of("[]").items().begin() == View::Items::end() && View::of("{}")["a"].absent());
}

// Every cut of a status, and every byte changed in turn: no read goes past the text or
// crashes, and what is read where the text is whole is what the whole status says.
FOC_TEST(json_view_reads_text_that_is_not_json_as_absent) {
  const MediaRead whole = read_media(View::of(kMediaStatus));
  std::size_t agreeing = 0;
  for (std::size_t length = 0; length <= kMediaStatus.size(); ++length) {
    const MediaRead read = read_media(View::of(kMediaStatus.substr(0, length)));
    // (A cut status reads its fields while they are whole, then nothing.)
    agreeing += !read.session || read.session == whole.session ? 1 : 0;
  }
  FOC_CHECK(agreeing == kMediaStatus.size() + 1);
  std::string changed(kMediaStatus);
  for (std::size_t at = 0; at < changed.size(); ++at) {
    for (const char letter : {'"', '{', '}', '[', ']', '\\', ',', ':', '\0', 'x'}) {
      const char was = changed[at];
      changed[at] = letter;
      (void)read_media(View::of(changed));
      changed[at] = was;
    }
  }
  // Nested deeper than kViewDepth: absent, not a crash.
  std::string deep(foc::json::kViewDepth + 8, '[');
  deep += std::string(foc::json::kViewDepth + 8, ']');
  const std::string object = "{\"a\":" + deep + ",\"b\":1}";
  FOC_CHECK(View::of(object)["b"].absent() && View::of(object)["a"].kind() == Kind::Array);
  // A message must be whole to be read: one value, its brackets and strings matched.
  FOC_CHECK(View::of(kMediaStatus).whole() && View::of(" {} ").whole() && View::of("[1,2]").whole());
  FOC_CHECK(!View::of(kMediaStatus.substr(0, kMediaStatus.size() - 1)).whole() && !View::of("{} x").whole());
  FOC_CHECK(!View::of("").whole() && !View::of("{\"a\":\"b}").whole() && !View::of(object).whole());
}

// Reading a status asks the heap for nothing (the tree needs an arena for that, and a
// status larger than it spills to the heap); an escaped string spills only past its room.
FOC_TEST(json_view_reads_without_the_heap) {
  const std::uint64_t before = foc::own_heap::figures().allocations;
  {
    const View status = View::of(kMediaStatus);
    const View entry = *status["status"].items().begin();
    Unescaped room;
    FOC_CHECK(entry["playerState"].is("PLAYING") && entry["currentTime"].number() == 12.5);
    FOC_CHECK(entry["media"]["metadata"]["title"].text(room) == "A title \xC3\xA9");
    FOC_CHECK(View::of(kReceiverStatus)["status"]["volume"]["level"].number() == 0.35);
  }
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
}

// The bytes json.cpp's serialize() writes for the same document, and once the string has
// the room, no allocation.
FOC_TEST(json_writer_writes_what_the_tree_serializes) {
  using foc::json::ObjectBuilder;
  const foc::json::Value tree =
      ObjectBuilder()
          .add("type", "SET_VOLUME")
          .add("requestId", 7)
          .add("volume", ObjectBuilder().add("level", 0.35).add("muted", false).build())
          .add("text", "a\"b\\c\n\x01\xC3\xA9")
          .add("big", 1e300)
          .add("nan", std::nan(""))
          .add("negative", -3)
          .build();
  std::string out;
  const auto write = [&out] {
    Writer(out)
        .open()
        .add("type", "SET_VOLUME")
        .add("requestId", 7)
        .open("volume")
        .add("level", 0.35)
        .add("muted", false)
        .close()
        .add("text", "a\"b\\c\n\x01\xC3\xA9")
        .add("big", 1e300)
        .add("nan", std::nan(""))
        .add("negative", -3)
        .close();
  };
  write();
  FOC_CHECK(out == foc::json::serialize(tree));
  const std::uint64_t before = foc::own_heap::figures().allocations;
  write();
  FOC_CHECK_HEAP(foc::own_heap::figures().allocations - before == 0);
  FOC_CHECK(out == foc::json::serialize(tree));
  // Lists, and lists of objects; and read back.
  Writer(out)
      .open()
      .open_list("items")
      .open()
      .add("itemId", 1)
      .close()
      .open()
      .add("itemId", 2)
      .close()
      .close()
      .open_list("n")
      .item(1)
      .item(2.5)
      .item("x")
      .close()
      .close();
  FOC_CHECK(out == R"({"items":[{"itemId":1},{"itemId":2}],"n":[1,2.5,"x"]})");
  std::int64_t ids = 0;
  for (const View item : View::of(out)["items"].items()) {
    ids += item["itemId"].integer().value_or(0);
  }
  FOC_CHECK(ids == 3);
  Writer unclosed(out);
  unclosed.open().open("a");
  FOC_CHECK(!unclosed.whole());
}

// What reading a status costs, against the tree in an arena (printed, not checked: a
// figure for the backlog).
FOC_TEST(json_view_reads_faster_than_a_tree) {
  constexpr int kRounds = 20000;
  std::uint64_t sink = 0;
  const auto timed = [&sink](auto&& read) {
    const auto start = std::chrono::steady_clock::now();
    for (int round = 0; round < kRounds; ++round) {
      sink += read() ? 1 : 0;
    }
    return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() /
           kRounds;
  };
  const double tree_ns = timed([] {
    foc::StackArena<16384> arena;
    const std::optional<foc::json::Value> status = foc::json::parse(kMediaStatus, arena.resource());
    return status.has_value() && read_media(*status).session == 1;
  });
  const double view_ns = timed([] { return read_media(View::of(kMediaStatus)).session == 1; });
  std::cout << "  a media status read: the tree in an arena " << static_cast<int>(tree_ns) << " ns, in place "
            << static_cast<int>(view_ns) << " ns (" << sink << " reads)\n";
  FOC_CHECK(sink == 2 * static_cast<std::uint64_t>(kRounds));
}

}  // namespace
