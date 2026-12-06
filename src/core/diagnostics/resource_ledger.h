// What we hold, by kind, counted as each thing is made and as it goes: whatever belongs
// to a cast must be back at nothing once the cast is over. A number here that grows from
// cast to cast is a leak of ours, and says of what; when these stay flat and the
// process's handles or memory still grow, the growth is someone else's (the encoder's,
// a visualizer's, the driver's).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "core/text/fixed_text.h"

namespace foc::resources {

enum class Kind : std::uint8_t {
  Wake,      // a sink's idle marker (an event)
  Steps,     // a sink's frames-on-demand state (three events)
  Surface,   // what is kept for a watched swap chain or render target
  GlTarget,  // what is kept for an OpenGL context
  Canvas,    // a GDI visualizer's canvas
  Ring,      // a shared ring's textures and handles
  Session,   // a hosted visualizer (its window and element)
  Timer,     // a drawing thread's precise timer
};
inline constexpr std::size_t kKinds = 8;

void made(Kind kind) noexcept;
void gone(Kind kind) noexcept;

// How many of each are held now.
[[nodiscard]] std::array<std::int64_t, kKinds> held() noexcept;
// The same in words, those that are not zero: "sessions 1, rings 1"; "nothing".
[[nodiscard]] Line text();

// A member that counts its owner (copies count as owners of their own).
template <Kind K>
struct Counted {
  Counted() noexcept { made(K); }
  Counted(const Counted& /*other*/) noexcept { made(K); }
  Counted(Counted&& /*other*/) noexcept { made(K); }
  Counted& operator=(const Counted& /*other*/) noexcept = default;
  Counted& operator=(Counted&& /*other*/) noexcept = default;
  ~Counted() { gone(K); }
};

}  // namespace foc::resources
