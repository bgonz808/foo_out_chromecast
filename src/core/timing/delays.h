// The waits after which something is let go or works differently, in one table: each
// with a name, a usual value and bounds, and a value that can be changed while the
// component runs (Preferences > Chromecast > Debug > Resources; in the configuration,
// foo_out_chromecast.delay.<key>_ms). Whoever decides asks get() at the moment of
// deciding, so a change applies from the next decision on - nothing is restarted.
//
// Why they are here and not constants beside their use: what a part costs to keep and
// to make again is measured (life_stages.h), and the right wait follows from the two.
// It is found by trying, on a real device, without a build for every value.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "core/text/fixed_text.h"

namespace foc::delays {

enum class Delay : std::uint8_t {
  // The output is open and has no stream (between a flush and the next sound): the
  // picture's pipeline - encoder, layout, hosted visualizer - is let go after this.
  PictureRest,
  // The output closed (playback stopped; foobar2000 ends an output at once): the
  // pipeline is kept this long for the next output. None: let go with the output.
  PictureAfterOutput,
  // No sound for this long (paused, or nothing arriving): the hosted visualizer idles.
  VisualizerQuiet,
  // The output closed: the device's session - the connection, and the receiver
  // application running on the device - is kept this long for the next output, which
  // then has no launch to wait for. None: closed with the output.
  SessionAfterOutput,
  // After the last picture captured from a visualizer: the device on the graphics card those
  // pictures are drawn and kept on - with what its driver keeps for it (an upload buffer the
  // picture's size, ~50 MB at 2160p, measured 2026-12-04) - is let go after this, and made
  // again for the next picture (tens of ms). It was kept for the process's life.
  CardDevice,
  // A track's cover not asked for this long is let go (read again if asked: one read).
  Covers,
};
inline constexpr std::size_t kDelays = 6;

struct About {
  std::string_view key;    // the setting: foo_out_chromecast.delay.<key>_ms
  std::string_view name;   // on the page
  std::string_view words;  // what it decides, in a line
  std::chrono::milliseconds usual;
  std::chrono::milliseconds least;
  std::chrono::milliseconds most;
};

[[nodiscard]] const About& about(Delay delay) noexcept;
// The configuration's name for it.
[[nodiscard]] std::string setting_name(Delay delay);

[[nodiscard]] std::chrono::milliseconds get(Delay delay) noexcept;
// Brought within its bounds; what it became.
std::chrono::milliseconds set(Delay delay, std::chrono::milliseconds value) noexcept;

// The next value up (`direction` > 0) or down from `value` on the page's steps -
// 0, 0.5, 1, 2, 3, 5, 10, 15, 30 s, 1, 2, 5 m - within the delay's bounds.
[[nodiscard]] std::chrono::milliseconds stepped(Delay delay, std::chrono::milliseconds value,
                                                int direction) noexcept;

// "0.5 s", "15 s", "2 m"; "none" for 0.
[[nodiscard]] Line text(std::chrono::milliseconds value);

}  // namespace foc::delays
