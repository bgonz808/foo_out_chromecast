// The cast picture's layout: the visualizer's place, the cover, the text lines, the
// times and the progress bar, designed on a 1920x1080 canvas. Drawn into any Direct2D
// target - the preview's window, and the cast's own picture on the encoder's graphics
// card - so that what the preview shows is what the TV gets.
#pragma once

#include <SDK/foobar2000.h>

#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

struct IWICImagingFactory;

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/attributes.h"
#include "core/video/layout/art_accent.h"
#include "core/video/layout/backdrop.h"
#include "core/video/layout/contrast.h"

namespace foc::layout {

inline constexpr float kCanvasWidth = 1920.0F;
inline constexpr float kCanvasHeight = 1080.0F;
// Where the layout leaves room for other components' elements, on the canvas.
inline constexpr D2D1_RECT_F kVisualiserArea{.left = 60.0F, .top = 60.0F, .right = 1860.0F, .bottom = 700.0F};
inline constexpr D2D1_RECT_F kBarArea{.left = 340.0F, .top = 1026.0F, .right = 1860.0F, .bottom = 1068.0F};

// The text lines, as title-formatting scripts. Square brackets hide a part whose
// fields are missing. (To become settings; these are the defaults.)
inline constexpr std::array<const char*, 6> kScripts{
    "[%title%]",
    "[%artist%]",
    "[%album%][ '('%date%')']",
    "[%album artist%][  '|'  track %tracknumber%[ of %totaltracks%]][  '|'  disc %discnumber%[ of "
    "%totaldiscs%]]",
    "[$if2(%label%,%publisher%)][  '|'  $if2(%catalognumber%,%catalog%)]",
    "[%codec%][  '|'  %__bitspersample% bit][  '|'  %samplerate% Hz][  '|'  %bitrate% kbps][  '|'  "
    "%channels%]"};

// What is playing, as the layout needs it.
struct NowPlaying {
  std::array<std::wstring, kScripts.size()> lines;
  std::wstring elapsed;
  std::wstring total;
  double position = 0.0;
  double length = 0.0;
  double clock = 0.0;     // the picture's own time (seconds): what moves with it moves by it
  int second = -1;        // the whole second `elapsed` was written for
  int total_second = -1;  // and `total`
  bool playing = false;
  bool paused = false;
};

// Layout C's look of a cover (layout/layout_c.h): the band's backdrop made from it, where its
// brightest pixels are (for the text's scrims), the accent it suggests. Made with the pixels, on
// their thread.
struct CoverGround {
  video::layout::Backdrop backdrop;
  video::layout::BrightGrid bright;
  video::layout::ArtAccent accent;
};

// A cover, decoded and scaled down: 32-bit pixels, blue first, premultiplied.
struct CoverPixels {
  std::vector<BYTE> pixels;
  UINT width = 0;
  UINT height = 0;
  std::uint64_t generation = 0;
  std::shared_ptr<const CoverGround> ground;  // asked for (decode_cover's `ground`); else none
};

// A cover's longest side when decoded, unless asked otherwise.
inline constexpr UINT kCoverSide = 512;

// Decodes a picture file (the bytes of a JPEG, PNG, ...) and scales it so that its longer
// side is at most 512 pixels. For a background thread.
void decode_cover(std::span<const std::byte> file, CoverPixels& out);
// The same with an imaging factory kept by the caller (made once on its thread: COM set up),
// at most `longest` pixels a side; with `ground`, layout C's look of it too.
void decode_cover(IWICImagingFactory& imaging, std::span<const std::byte> file, CoverPixels& out,
                  UINT longest = kCoverSide, bool ground = false);

[[nodiscard]] std::wstring wide(std::string_view text);
// "3:07", into `out` (its memory kept).
void clock_text(int seconds, std::wstring& out);
// Elapsed and total as text, updated in `now` when their whole second changed; true if so.
bool set_times(NowPlaying& now, double position, double length);

class Painter {
 public:
  // Places for text that does not come from a script (after the script lines).
  static constexpr std::size_t kNothingPlace = kScripts.size();
  static constexpr std::size_t kElapsedPlace = kNothingPlace + 1;
  static constexpr std::size_t kTotalPlace = kNothingPlace + 2;
  static constexpr std::size_t kProblemPlace = kNothingPlace + 3;
  static constexpr std::size_t kNotePlace = kNothingPlace + 4;  // a note of the preview's
  static constexpr std::size_t kPlaces = kNothingPlace + 5;
  // The text formats, largest first.
  static constexpr std::size_t kSmallest = 3;

  Painter() = default;
  ~Painter() = default;
  Painter(const Painter&) = delete;
  Painter& operator=(const Painter&) = delete;
  Painter(Painter&&) = delete;
  Painter& operator=(Painter&&) = delete;

  // The text's own resources (made once). False if they cannot be made.
  [[nodiscard]] bool prepare_text();
  // Whatever was made on a target (brush, cover) is let go: a new target follows.
  void forget_target();
  // The cover to draw from now on, made on `target`'s device; empty pixels: none.
  void set_cover(ID2D1RenderTarget& target, const CoverPixels& cover);
  [[nodiscard]] bool has_cover() const noexcept { return cover_ != nullptr; }
  // Laid over the visualizer (it is the whole picture): the background left out, the band's panel
  // covering it by `ground` (a share, 0 to 1).
  void lay_over_visual(float ground) noexcept {
    over_visual_ = true;
    ground_share_ = ground;
  }

  // Draws the whole picture on the canvas (1920x1080 units). `visualiser` draws what
  // goes in kVisualiserArea; `own_bar`: the plain progress bar is drawn (no hosted bar).
  void paint(ID2D1RenderTarget& canvas, const NowPlaying& now,
             const std::function<void(D2D1_RECT_F)>& visualiser, bool own_bar);

  // The parts that change while the rest stays: the visualizer's place, the times line,
  // the plain progress bar; and layout C's band, while its covers move (none here).
  enum class Part : std::uint8_t { Visualiser, Times, Bar, Band };
  // Redraws one part of a picture painted whole before (with the plain bar), on a
  // canvas whose units are `scale` pixels: only its place, widened to whole pixels, is
  // touched, and there the pixels come out as a whole paint would make them.
  void paint_part(ID2D1RenderTarget& canvas, float scale, Part part, const NowPlaying& now,
                  const std::function<void(D2D1_RECT_F)>& visualiser);
  // How many pixels of the plain bar are filled, at `scale`: a change means redrawing it.
  [[nodiscard]] static int bar_pixels(const NowPlaying& now, float scale) noexcept;

  // One line of text in its place (laid out once per change).
  void label(ID2D1RenderTarget& canvas, std::size_t place, std::size_t format, const std::wstring& what,
             D2D1_RECT_F area, std::uint32_t colour,
             DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING);
  void fill(ID2D1RenderTarget& canvas, D2D1_RECT_F area, std::uint32_t colour);
  // What lies under everything in `area`: `colour` - or, laid over the visualizer, nothing under the
  // background and the panel's share of it under the band.
  void ground(ID2D1RenderTarget& canvas, D2D1_RECT_F area, std::uint32_t colour);

 private:
  struct Label {
    std::wstring text;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
  };

  [[nodiscard]] bool brush(ID2D1RenderTarget& canvas);
  void plain_bar(ID2D1RenderTarget& canvas, const NowPlaying& now, std::uint32_t accent);
  void times_line(ID2D1RenderTarget& canvas, const NowPlaying& now);
  void draw_cover(ID2D1RenderTarget& canvas, D2D1_RECT_F square, std::uint32_t empty_colour);

  Microsoft::WRL::ComPtr<IDWriteFactory> text_factory_;
  std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat>, kSmallest + 1> formats_;
  std::array<Label, kPlaces> labels_;
  Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
  Microsoft::WRL::ComPtr<ID2D1Bitmap> cover_;
  bool over_visual_ = false;  // see lay_over_visual
  float ground_share_ = 1.0F;
};

}  // namespace foc::layout
