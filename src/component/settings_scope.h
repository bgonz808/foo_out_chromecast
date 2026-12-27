// What a change of the cast picture's settings needs of a running cast, at least (the user,
// 2026-12-09: "restart only what must restart"). Every field of PictureFormat has its scope in the
// table below, and the build fails if one has none: a field added to PictureFormat needs a line
// here. The output compares what it runs with what is kept and does the least that works
// (output_chromecast.cpp: follow_settings); the pages only say that something changed
// (picture_settings_changed). The visualizer itself is swapped (VideoPipeline::switch_visualiser),
// not a field here.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <ranges>

#include "component/settings.h"
#include "core/meta/field_count.h"

namespace foc::settings {

enum class Scope : std::uint8_t {
  None,      // nothing to do
  Retune,    // how the visualizer draws: taken as it draws (VideoPipeline::retune)
  Composer,  // the layout: made again inside the running picture (VideoPipeline::recompose)
  // The encoder's settings: a running encoder takes them and ignores them (measured 2026-11-29),
  // so a new stream for now; lighter later.
  Encoder,
  Stream,  // what the stream is - its size, rate, codec, level, route: a new stream
};

namespace scope_table {

using Changed = bool (*)(const PictureFormat&, const PictureFormat&);
struct Entry {
  Scope scope;
  Changed changed;
};

// Whether the field `Member` differs.
template <auto Member>
[[nodiscard]] bool differs(const PictureFormat& was, const PictureFormat& now) noexcept {
  return !(was.*Member == now.*Member);
}

// One line a field, in PictureFormat's order.
inline constexpr std::array<Entry, 23> kPicture{{
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::width>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::height>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::frames_per_second>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::kbps>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::zero_copy>},  // its route
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::layout>},     // a composer at all
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::hevc>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::ten_bit>},  // HEVC's profile
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::key_at_cover>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::stats_overlay>},  // made with the composer
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::draw_eighths>},   // (could be a retune)
    {.scope = Scope::Retune, .changed = &differs<&PictureFormat::draw_smaller>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::rate>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::speed>},
    {.scope = Scope::Retune, .changed = &differs<&PictureFormat::prefer_fps>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::quality>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::keyframe_seconds>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::references>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::level>},  // the TV's decoder is set up by it
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::ceiling_kbps>},
    {.scope = Scope::Retune, .changed = &differs<&PictureFormat::draw_budget_kpx>},
    {.scope = Scope::Retune, .changed = &differs<&PictureFormat::draw_fps>},
    {.scope = Scope::Composer, .changed = &differs<&PictureFormat::layout_choice>},
}};

}  // namespace scope_table

static_assert(meta::field_count<PictureFormat>() == scope_table::kPicture.size(),
              "a field of PictureFormat has no scope: add its line to settings_scope.h");

// The most a change from `before` to `after` needs (None: they are the same).
[[nodiscard]] inline Scope picture_scope(const PictureFormat& before, const PictureFormat& after) noexcept {
  return std::ranges::max(scope_table::kPicture | std::views::transform([&](const scope_table::Entry& entry) {
                            return entry.changed(before, after) ? entry.scope : Scope::None;
                          }));
}

}  // namespace foc::settings
