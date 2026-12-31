// What the cast does with each visualizer (the Visualizers page, Render > Visualizers), kept in
// foobar2000's configuration per element: the size it is drawn at, the encoder's speed
// while it is cast, and its place in the picture where it has one of its own. Nothing kept: its defaults
// (core/video/host/visualizer_defaults.h). Taken where a stream begins (output_chromecast.cpp,
// begin_picture), never mid-stream: a different speed or size is a different picture format, and so a new
// encoder.
#pragma once

#include <SDK/foobar2000.h>

#include <optional>
#include <string>
#include <string_view>

#include "component/settings.h"
#include "component/video/layout/layout_choice.h"
#include "core/video/host/visualizer_defaults.h"
#include "core/video/stats/visualizer_summary.h"

namespace foc::visualizers {

// A visualizer's place in the picture: the layout's (Render > Layout, Visualizer), or its own.
enum class Place : std::uint8_t { AsLayout, Own, Whole };
inline constexpr std::size_t kPlaces = 3;

struct Choices {
  video::VisualizerSpeed speed = video::VisualizerSpeed::AsCodec;
  video::VisualizerSize size = video::VisualizerSize::Whole;
  Place place = Place::AsLayout;
  std::uint32_t fps_target = 0;  // new pictures a second it is asked for; 0: the frame rate
  bool disabled = false;         // never cast (its row dim; it cannot be chosen)
  bool operator==(const Choices&) const = default;
};

// The component whose element this is: its DLL's name, lower case, without ".dll" - as the
// crash guard keeps it (visualizer_guard.h). Empty if no installed component has it.
[[nodiscard]] std::string component_of(const GUID& element);

[[nodiscard]] Choices defaults_for(std::string_view component) noexcept;
// As kept for the element, else its component's defaults.
[[nodiscard]] Choices choices_for(const GUID& element, std::string_view component);
// Kept for the element (a value equal to the default is kept too: the user chose it).
void save_choices(const GUID& element, const Choices& choices);

// The encoder's speed a visualizer's choice comes to, the Codec page's being `codec`.
[[nodiscard]] settings::PictureSpeed speed_of(video::VisualizerSpeed speed,
                                              settings::PictureSpeed codec) noexcept;

// The picture's format for a stream of `element`: its speed, size and FPS target folded in.
void apply_to(const GUID& element, settings::PictureFormat& format);

// The layout as kept, with `element`'s own place where it has one (null: the layout's).
[[nodiscard]] layout::LayoutChoice layout_for(const GUID& element);
// Counts the visualizers' places saved: one who shows a layout looks again when it moves.
[[nodiscard]] std::uint64_t places_saved() noexcept;

// When a visualizer falls behind and both its size and FPS are Auto: its FPS kept (the size
// gives way first) - the default - or its resolution (the FPS first).
[[nodiscard]] bool prefer_fps();
void set_prefer_fps(bool fps);

// Whether `element` is disabled for the cast.
[[nodiscard]] bool disabled(const GUID& element);

// foobar2000's own Spectrum (its Default UI's): cast when no visualizer was chosen.
inline constexpr GUID kSpectrum = {
    0xa66e6ba8, 0xca39, 0x441a, {0x85, 0x96, 0x33, 0x11, 0x17, 0xfc, 0x79, 0xa7}};
// The visualizer cast and previewed: the one chosen (Render > Visualizers, the preview's menu), or
// with none chosen foobar2000's Spectrum; null if none was chosen and the Spectrum is not installed.
[[nodiscard]] GUID in_use();

// Its last cast (saved by the pipeline: on foobar2000's main thread, from any thread), and read back.
void save_summary(const GUID& element, const video::VisualizerSummary& summary);
[[nodiscard]] std::optional<video::VisualizerSummary> last_summary(const GUID& element);

}  // namespace foc::visualizers
