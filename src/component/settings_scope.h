// What a change of the cast's settings needs of a running cast, at least (the user, 2026-12-09:
// "restart only what must restart"). Every field of PictureFormat and of SoundFormat has its scope
// in the tables below, and the build fails if one has none: a field added to either needs a line
// here. The output compares what it runs with what is kept and does the least that works
// (output_chromecast.cpp: follow_settings); the pages only say that something changed
// (cast_settings_changed). The visualizer itself is swapped (VideoPipeline::switch_visualiser),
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
  None,  // nothing to do
  // Taken as it goes: how the visualizer draws, and a capped quality's bitrate and quality
  // (VideoPipeline::retune); the sound's gain, and its
  // shed's level and tuning (PcmStream::retune_shed).
  Retune,
  Composer,  // the layout: made again inside the running picture (VideoPipeline::recompose)
  // The encoder's settings: a running encoder takes them and ignores them (measured 2026-11-29),
  // so a new stream for now; lighter later.
  Encoder,
  Stream,  // what the stream is - its size, rate, codec, level, route: a new stream
};

// Whether a stream of this format sheds: in short blocks (512 frames). With fixed blocks from its
// start, which a running stream cannot change; with variable blocks a running stream turns to them
// and back. Auto sheds nothing yet (its rate controller is to come): long blocks, as Off.
[[nodiscard]] inline bool sheds(const SoundFormat& format) noexcept {
  return format.rate_shed == RateShed::Force;
}

namespace scope_table {

template <typename Format>
struct Entry {
  Scope scope;
  bool (*changed)(const Format&, const Format&);
};

template <typename Pointer>
struct OwnerOf;
template <typename Owner, typename Field>
struct OwnerOf<Field Owner::*> {
  using Type = Owner;
};
template <auto Member>
using Owner = OwnerOf<decltype(Member)>::Type;

// Whether the field `Member` differs.
template <auto Member>
[[nodiscard]] bool differs(const Owner<Member>& was, const Owner<Member>& now) noexcept {
  return !(was.*Member == now.*Member);
}

// The bitrate and the quality: the encoder's - a new stream - unless the quality is kept under
// the bitrate by our own hand before and after (PictureRate::CappedQuality: a quantiser a frame),
// where both are taken as the stream goes (picture_scope).
[[nodiscard]] inline bool by_our_hand(const PictureFormat& was, const PictureFormat& now) noexcept {
  return was.rate == PictureRate::CappedQuality && now.rate == PictureRate::CappedQuality;
}
template <auto Member>
[[nodiscard]] bool differs_encoder(const PictureFormat& was, const PictureFormat& now) noexcept {
  return !by_our_hand(was, now) && differs<Member>(was, now);
}

// One line a field, in PictureFormat's order.
inline constexpr std::array<Entry<PictureFormat>, 23> kPicture{{
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::width>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::height>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::frames_per_second>},
    {.scope = Scope::Encoder, .changed = &differs_encoder<&PictureFormat::kbps>},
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
    {.scope = Scope::Encoder, .changed = &differs_encoder<&PictureFormat::quality>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::keyframe_seconds>},
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::references>},
    {.scope = Scope::Stream, .changed = &differs<&PictureFormat::level>},  // the TV's decoder is set up by it
    {.scope = Scope::Encoder, .changed = &differs<&PictureFormat::ceiling_kbps>},
    {.scope = Scope::Retune, .changed = &differs<&PictureFormat::draw_budget_kpx>},
    {.scope = Scope::Retune, .changed = &differs<&PictureFormat::draw_fps>},
    {.scope = Scope::Composer, .changed = &differs<&PictureFormat::layout_choice>},
}};

// Into or out of shedding with variable blocks kept: the running stream's blocks turn short or long
// (where it began with fixed ones the output starts a new one: follow_sound).
[[nodiscard]] inline bool shed_turned_in_place(const SoundFormat& was, const SoundFormat& now) noexcept {
  return sheds(was) != sheds(now) && was.variable_blocks && now.variable_blocks;
}
[[nodiscard]] inline bool shed_changed(const SoundFormat& was, const SoundFormat& now) noexcept {
  return sheds(was) != sheds(now) && !shed_turned_in_place(was, now);
}
// A shed's setting: only while the stream sheds (else nothing uses it; into or out of shedding, the
// rate_shed line's new stream).
template <auto Member>
[[nodiscard]] bool differs_shed(const SoundFormat& was, const SoundFormat& now) noexcept {
  return sheds(now) && differs<Member>(was, now);
}

// One line a field, in SoundFormat's order.
inline constexpr std::array<Entry<SoundFormat>, 10> kSound{{
    {.scope = Scope::Stream, .changed = &differs<&SoundFormat::flac>},
    {.scope = Scope::Stream, .changed = &differs<&SoundFormat::sixteen_bits>},
    {.scope = Scope::Stream, .changed = &differs<&SoundFormat::sample_rate>},
    {.scope = Scope::Retune, .changed = &differs<&SoundFormat::attenuation_db>},  // a gain
    {.scope = Scope::Stream, .changed = &shed_changed},                           // the blocks
    {.scope = Scope::Retune, .changed = &differs_shed<&SoundFormat::shed_deepest>},
    {.scope = Scope::Retune, .changed = &differs_shed<&SoundFormat::shed_shaped>},
    {.scope = Scope::Retune, .changed = &differs_shed<&SoundFormat::shed_follows>},
    {.scope = Scope::Retune, .changed = &differs_shed<&SoundFormat::shed_top_hz>},
    {.scope = Scope::Stream, .changed = &differs_shed<&SoundFormat::variable_blocks>},  // the blocks
}};

// The most a change from `before` to `after` needs, by `table` (None: no line's field changed).
template <typename Format, std::size_t Lines>
[[nodiscard]] Scope scope_by(const std::array<Entry<Format>, Lines>& table, const Format& before,
                             const Format& after) noexcept {
  return std::ranges::max(table | std::views::transform([&](const Entry<Format>& entry) {
                            return entry.changed(before, after) ? entry.scope : Scope::None;
                          }));
}

}  // namespace scope_table

static_assert(meta::field_count<PictureFormat>() == scope_table::kPicture.size(),
              "a field of PictureFormat has no scope: add its line to settings_scope.h");
static_assert(meta::field_count<SoundFormat>() == scope_table::kSound.size(),
              "a field of SoundFormat has no scope: add its line to settings_scope.h");

// The most a change from `before` to `after` needs (None: they are the same).
[[nodiscard]] inline Scope picture_scope(const PictureFormat& before, const PictureFormat& after) noexcept {
  const bool rate_moved = scope_table::by_our_hand(before, after) &&
                          (before.kbps != after.kbps || before.quality != after.quality);
  return std::max(scope_table::scope_by(scope_table::kPicture, before, after),
                  rate_moved ? Scope::Retune : Scope::None);
}
// The same for the sound: a new stream, or taken in place (Retune), or None.
[[nodiscard]] inline Scope sound_scope(const SoundFormat& before, const SoundFormat& after) noexcept {
  return std::max(scope_table::scope_by(scope_table::kSound, before, after),
                  scope_table::shed_turned_in_place(before, after) ? Scope::Retune : Scope::None);
}

}  // namespace foc::settings
