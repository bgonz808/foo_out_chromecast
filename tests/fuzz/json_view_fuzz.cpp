// Fuzzing the JSON reader and writer (core/json/view.h, writer.h) - libFuzzer with
// AddressSanitizer (the user, 2026-12-06: "Please make sure it cannot crash fb2k. Full
// testing, maybe fuzzing too?"). Every input:
//  1. is walked as far as the reader goes - every value, every array item, members by the
//     names the text holds and by common ones - and every string unescaped and compared:
//     any read past the text, any overflow, is AddressSanitizer's to report;
//  2. if the tree (json.h) parses it, is read both ways and must agree on every value:
//     kind, number, integer, boolean, string text, each member (the first of a name, as
//     both find), each item, in order;
//  3. if so, is written again through the Writer from the tree's values, and must be the
//     bytes serialize() writes.
// Build and run: tests/fuzz/run_fuzz.cmd (clang-cl -fsanitize=fuzzer,address).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include "core/json.h"
#include "core/json/view.h"
#include "core/json/writer.h"

namespace {

using foc::json::Unescaped;
using foc::json::View;
using foc::json::Writer;
using Kind = View::Kind;

// Deeper than this, the tree and the reader count their limits differently (the tree
// rejects a value 33 below the top, the reader one it skips past 32): not compared.
constexpr std::size_t kCompareDepth = 30;

[[noreturn]] void differ(const char* what) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): a message for the fuzzer's log
  std::fprintf(stderr, "json_view_fuzz: the reader and the tree differ: %s\n", what);
  std::abort();
}

// Values visited for one input, at most: the walk tries names at every level, which
// would grow without end on a deep document.
constexpr int kVisits = 20000;
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): per input, reset in the entry
int g_visits = 0;

void walk(View value, std::size_t depth) {
  if (depth > foc::json::kViewDepth + 4 || ++g_visits > kVisits) {
    return;
  }
  (void)value.kind();
  (void)value.boolean();
  (void)value.number();
  (void)value.integer();
  (void)value.plain();
  Unescaped room;
  (void)value.text(room);
  (void)value.is("type");
  if (value.absent()) {
    return;
  }
  for (const std::string_view key : {"type", "status", "", "a", "media", "items", "\xC3\xA9"}) {
    walk(value[key], depth + 1);
  }
  if (value.kind() == Kind::Object) {
    // Each name the object holds, as written, looked up again (escaped ones unescaped).
    std::string_view at = value.rest().substr(1);
    for (int names = 0; names < 64; ++names) {
      const std::size_t quote = at.find('"');
      if (quote == std::string_view::npos) {
        break;
      }
      const View name = View::of(at.substr(quote));
      Unescaped key;
      if (const std::optional<std::string_view> text = name.text(key); text) {
        walk(value[*text], depth + 1);
      }
      at = at.substr(quote + 1);
    }
  }
  for (const View item : value.items()) {
    walk(item, depth + 1);
  }
}

std::size_t depth_of(const foc::json::Value& value) {
  std::size_t most = 0;
  if (const foc::json::Array* items = value.as_array(); items != nullptr) {
    for (const foc::json::Value& item : *items) {
      most = std::max(most, depth_of(item));
    }
    return most + 1;
  }
  if (const foc::json::Object* members = value.as_object(); members != nullptr) {
    for (const foc::json::Member& member : *members) {
      most = std::max(most, depth_of(member.value));
    }
    return most + 1;
  }
  return 0;
}

void compare(View view, const foc::json::Value& tree) {
  struct Visitor {
    View view;
    void operator()(std::nullptr_t /*unused*/) const {
      if (view.kind() != Kind::Null) {
        differ("null");
      }
    }
    void operator()(bool value) const {
      if (view.kind() != Kind::Bool || view.boolean() != value) {
        differ("bool");
      }
    }
    void operator()(double value) const {
      if (view.kind() != Kind::Number || view.number() != value) {
        differ("number");
      }
    }
    void operator()(const foc::json::String& value) const {
      Unescaped room;
      if (view.kind() != Kind::String || view.text(room) != std::string_view(value) || !view.is(value)) {
        differ("string");
      }
    }
    void operator()(const foc::json::Array& items) const {
      if (view.kind() != Kind::Array) {
        differ("array");
      }
      auto at = view.items().begin();
      for (const foc::json::Value& item : items) {
        if (at == View::Items::end()) {
          differ("array: fewer items");
        }
        compare(*at, item);
        ++at;
      }
      if (at != View::Items::end()) {
        differ("array: more items");
      }
    }
    void operator()(const foc::json::Object& members) const {
      if (view.kind() != Kind::Object) {
        differ("object");
      }
      for (const foc::json::Member& member : members) {
        // The first member of that name (both find the first).
        const foc::json::Value* first = nullptr;
        for (const foc::json::Member& earlier : members) {
          if (earlier.key == member.key) {
            first = &earlier.value;
            break;
          }
        }
        const View found = view[member.key];
        if (found.absent()) {
          differ("object: a member not found");
        }
        if (first == nullptr) {
          differ("object: the tree's own member");
        }
        compare(found, *first);
      }
    }
  };
  std::visit(Visitor{.view = view}, tree.storage());
  if (tree.as_number()) {
    if (view.integer() != tree.as_integer()) {
      differ("integer");
    }
  }
}

void write(Writer& out, std::string_view key, const foc::json::Value& value);

void write_members(Writer& out, const foc::json::Object& members) {
  for (const foc::json::Member& member : members) {
    write(out, member.key, member.value);
  }
}

// The tree's value through the Writer: a member named `key` in an object, an item in an
// array (add() with any name writes just the value there).
void write(Writer& out, std::string_view key, const foc::json::Value& value) {
  struct Visitor {
    Writer* out;
    std::string_view key;
    void operator()(std::nullptr_t /*unused*/) const {
      std::abort();
    }  // (the Writer has no null: not written)
    void operator()(bool value) const { out->add(key, value); }
    void operator()(double value) const { out->add(key, value); }
    void operator()(const foc::json::String& value) const { out->add(key, std::string_view(value)); }
    void operator()(const foc::json::Array& items) const {
      out->open_list(key);
      for (const foc::json::Value& item : items) {
        write(*out, {}, item);
      }
      out->close();
    }
    void operator()(const foc::json::Object& members) const {
      out->open(key);
      write_members(*out, members);
      out->close();
    }
  };
  std::visit(Visitor{.out = &out, .key = key}, value.storage());
}

// Whether the Writer can say it all: it has no null.
bool writable(const foc::json::Value& value) {
  if (value.is_null()) {
    return false;
  }
  if (const foc::json::Array* items = value.as_array(); items != nullptr) {
    return std::ranges::all_of(*items, [](const foc::json::Value& item) { return writable(item); });
  }
  if (const foc::json::Object* members = value.as_object(); members != nullptr) {
    return std::ranges::all_of(*members,
                               [](const foc::json::Member& member) { return writable(member.value); });
  }
  return true;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the fuzzer's bytes as text
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  g_visits = 0;
  walk(View::of(text), 0);
  (void)View::of(text).whole();
  const std::optional<foc::json::Value> tree = foc::json::parse(text);
  if (!tree || depth_of(*tree) > kCompareDepth) {
    return 0;
  }
  if (!View::of(text).whole()) {
    differ("whole: the tree parsed it");
  }
  compare(View::of(text), *tree);
  if ((tree->as_object() != nullptr || tree->as_array() != nullptr) && writable(*tree)) {
    std::string written;
    Writer out(written);
    if (const foc::json::Object* members = tree->as_object(); members != nullptr) {
      out.open();
      write_members(out, *members);
      out.close();
    } else {
      write(out, {}, *tree);
    }
    if (!out.whole() || written != foc::json::serialize(*tree)) {
      differ("the Writer's bytes are not serialize()'s");
    }
  }
  return 0;
}
