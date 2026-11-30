# How each visualizer's picture reaches the encoder: paths, trips, costs, burndown

Measured in the no-device sandbox (hidden desktop, cast simulator, 1080p60 H.264, Intel
iGPU), 0.0.52, 2026-11-29. Per-frame times are each second's longest, as medians; CPU is
foobar2000's over the 30 s test. "Trips" are what a picture costs per frame between the
visualizer finishing it and the encoder taking it.

## Recipes (by graphics backend)

| Backend | Who (the user's PC) | How the picture is taken | Trips per frame |
|---|---|---|---|
| Direct3D 11 swap chain (also through DirectComposition) | Spectrum Analyzer, foo_vis_oscilloscope | Present hooked; the back buffer copied into a shared ring on the encoder's card | 2 card copies (ring, composer's own texture), 4 keyed-mutex operations |
| Direct3D 11, another card / zero copy off | (hybrid laptops) | Present hooked; staging copy, read back two presents later | readback, 1 CPU copy, 1 upload |
| Direct2D window target | foobar2000 built-ins with hardware acceleration (Spectrum, Oscilloscope, Peak Meter) | EndDraw hooked; CopyFromRenderTarget into a CPU-readable bitmap, mapped | readback, 1 CPU copy, 1 upload |
| GDI | Spectrogram, waveform minibar, built-ins without acceleration | BeginPaint/EndPaint into our canvas (DIB section), ScrollWindow(Ex) mirrored | 1 CPU copy, 1 upload |
| GDI+ | Audio Lens Seekbar | draws on the paint's device context: the same canvas | 1 CPU copy, 1 upload |
| OpenGL | projectM | the window read (PrintWindow) | 33-100 ms a picture; slowest |
| Direct3D 9 | (MilkDrop-like plugins; none installed) | none yet | - |

Every path then: compose the layout (only what changed, 0.0.52), convert BGRA to NV12 on
the card (the whole frame), hand to the encoder.

## Before (0.0.52)

| Visualizer (path) | CPU | Pictures/s | Read | Upload | Convert | Copy-side thread | Picture thread |
|---|---|---|---|---|---|---|---|
| Spectrum Analyzer (D3D11, on card) | 14.2 s | 60 | 0.13 ms | 0.25 ms (card copy) | 0.92 ms | its renderer 303 M cycles/s (62/42 ms user/kernel a s) | 193 M |
| Spectrum, built-in (Direct2D) | 6.2 s | 46 | 1.14 ms | 0.65 ms | 1.16 ms | D2D worker 270 M (80/14) | 182 M |
| Oscilloscope (Direct2D) | 8.5 s | 42 | 0.86 ms | 0.53 ms | 1.01 ms | D2D worker 489 M (145/25) | 158 M |
| Peak Meter, built-in (Direct2D) | 4.4 s | 48 | 1.02 ms | 0.70 ms | 1.25 ms | D2D worker 153 M (28/12) | 182 M |
| Spectrogram (GDI) | 5.2 s | 53 | 1.09 ms | 0.64 ms | 1.33 ms | our copy 224 M (45/66), 262 wakes/s | 214 M |
| Audio Lens (GDI+) | 6.6 s | 60 | 0.78 ms | 0.60 ms | 1.12 ms | our copy 351 M (59/53) | 215 M |

The Direct2D built-ins ask their target for ID2D1DeviceContext (and an internal
interface, {2DE345B4-2284-48EB-B1E5-44D95A0AC066}): a stand-in for their window target
must hand them a real device context.

## After: Direct2D draws to us (burndown 1, done)

The built-ins' window target is a proxy (capture/d2d_target_proxy.cpp: ID2D1HwndRenderTarget
whose window functions are ours, drawing forwarded to a real Direct2D target over a
texture on the encoder's card; asked for ID2D1DeviceContext it gives the real one). Same
sandbox test; frames identical to the readback path's.

| Visualizer | CPU | Read | Upload -> card copy | Convert | On card |
|---|---|---|---|---|---|
| Spectrum, built-in | 6.2 -> 4.4 s (-29%) | 1.14 -> 0.15 ms | 0.65 -> 0.19 ms | 1.16 -> 0.75 ms | 0 -> all (48/s) |
| Oscilloscope | 8.5 -> 6.8 s (-20%) | 0.86 -> 0.19 ms | 0.53 -> 0.23 ms | 1.01 -> 0.79 ms | 0 -> all (44/s) |
| Peak Meter, built-in | 4.4 -> 3.1 s (-30%) | 1.02 -> 0.19 ms | 0.70 -> 0.23 ms | 1.25 -> 0.93 ms | 0 -> all (48/s) |

Their 44-48 pictures a second is their own update rate (the same before and after).

## Latency (measured, 2026-11-29)

A picture's age since the visualizer finished it - when the picture thread takes it, when
its frame comes out of the encoder, when that frame is handed to the connection - and
sync: the stream time it was drawn for against the middle of its frame's time on screen
(0 is centered; only visualizers that ask the clock). On the Video page (histograms with
marks) and, with the seconds file, in %TEMP%oo_out_chromecast-timings.csv. Sandbox,
1080p60, median / p90 / p99 in ms:

| Visualizer (path) | Taken | Out of the encoder | Sent | Sync |
|---|---|---|---|---|
| Spectrum Analyzer (D3D11) | 5.9 / 11.2 / 15.4 | 20.9 / 26.1 / 31.7 | 503 / 930 / 1030 | centered (+8.3 ms before the fix below) |
| Spectrum, built-in (Direct2D proxy) | 7.1 / 13.8 / 16.9 | 19.7 / 29.8 / 33.7 | 502 / 930 / 1034 | +0.4 / +7.1 / +9.0 |
| Spectrogram (GDI) | 7.8 / 14.3 / 16.3 | 21.4 / 31.0 / 34.3 | 512 / 932 / 1033 | (+8.1 / +14.7 / +16.6 before) |
| Audio Lens (GDI+) | 7.6 / 14.5 / 16.8 | 20.6 / 28.9 / 34.4 | 503 / 924 / 1028 | none (a seekbar: never asks the clock) |

- Taken: up to a frame (pictures are taken when their frame is due).
- The encoder adds about one frame (16.7 ms): its output is collected with the next input.
- Sent: 0 to 1 s, evenly - frames wait for their fragment (about a second of sound,
  av_muxer.cpp), on every path. So frames made in batches cost nothing on the way to the
  device while a batch is finished before its fragment is cut (the "waits" figure says
  when the sound waited for the picture).
- Sync: within a frame. Measured first against the frame's start, it read +8 to +10 ms
  median: half a frame, i.e. centered; now measured against the middle.
- The largest ages (about 2 s) are a stream's first picture, drawn before the stream.

## Conversion to NV12: the 3D engine instead of the video processor (burndown 2, done)

Converting only the changed regions was measured first (tests/test_convert_regions.cpp,
Intel, 1080p): with the video processor it saves nothing. Its cost goes by height, not
area - anything 128 rows or taller (the visualizer's 1800x640, a 256x256 square, the
whole picture) takes ~0.8 ms of the card and holds the calling thread ~0.7 ms (~680 k
cycles of it busy); 100 rows or fewer ~0.25 ms.

A pixel shader drawing into the NV12 texture's planes instead (nv12_shaders.hlsl,
compiled at build time with the SDK's fxc; tests/test_convert_shader.cpp):

| | Video processor | Shader |
|---|---|---|
| The calling thread | ~680 k cycles, waits ~0.7 ms | ~8 k cycles, 2.5 us, no wait |
| The card, whole 1080p | ~808 us | 147 us |
| The card, visualizer 1800x640 | ~805 us | 74 us |
| The card, 1520x100 strip | ~81 us | 14 us |
| Against the in-memory conversion | colour up to 54 apart | identical (0 apart) |

In the pipeline (sandbox, standard test, two rounds each): the convert stage 296-349 ->
21-25 us median; the encoder hand-over +70-90 us (it now takes the queued drawing); each
second's longest conversion, layout included, 787-1071 -> 408-515 us; the picture thread
186 -> 145 M cycles a second (-22%). Latency and sync unchanged. Total CPU moves within
run-to-run noise (the visualizer's own drawing dominates it). The video processor stays
as the fallback (no NV12 plane views, or a picture format other than 8-bit RGB).

Converting only changed regions with the shader would now save card time (74 of 147 us
for the visualizer's place) but no processor time (the calls cost the same), and the
four NV12 outputs in turn would need the union of four frames' changes: not worth it.

## The encoder hand-over (measured; the largest per-frame cost left)

After the conversion moved to the 3D engine, the picture thread's stages per frame
(sandbox, 1080p60, medians): encoder hand-over ~490 us, layout taking the visualizer in
87, layout EndDraw 84, taking the picture 60, conversion 24, layout drawing calls 9.

The hand-over, timed in its steps (VideoEncoder::last_hand_over(); the Video page shows
the medians under "Encoder hand-over"): wrapping the texture for Media Foundation 6-8 us,
waiting for the encoder to ask 0-33, giving it (ProcessInput) 450-520, taking ready
frames 1. ProcessInput keeps the thread busy throughout: ~1.4 M cycles a frame in the
pipeline, ~1.0 M in isolation - ~60 M cycles a second at 60 frames.

What does not change it (tests/test_encoder_hand_over.cpp, FOC_HANDOVER_AB, Intel):
the NV12 textures' bind flags (render target, + video encoder, + shader resource, video
encoder only), keeping one Media Foundation sample per texture, low-latency mode off
(no waiting to be asked, but giving ~1.15 M cycles). It is Intel's encoder's own work.
Left: fewer encoded frames (holds already skip unchanged pictures), a lower frame rate,
or bypassing Media Foundation (Direct3D 12 video encoding: we would write the bitstream
headers; research, not this burndown).

## Frames on demand (stepped): every route, measured (2026-11-29)

Instead of a clock that runs beside the sound while the visualizer draws at its own
pace, the pipeline asks for each frame (VideoPipeline::Setup::stepped; for now only the
picture test's unlisted setting foo_out_chromecast.video.picture_test_stepped):

1. The copy's clocks stand at the middle of the frame's time on screen: the stream time
   its story tells it (vis_host.cpp), and the counters it times its own motion by -
   QueryPerformanceCounter, GetTickCount(64), timeGetTime, the C++ library's steady
   clock - answered from core/video/host/stepped_counter.h (pacing/copy_time.cpp; only
   the copy's own calls: its import table). They never go back and never jump.
2. One picture is asked for (copy_graphics.cpp: Steps). What the visualizer draws on is
   set going at once: a timer of its window (SetTimer, 50 ms or less) is fired by the
   copy's thread; a one-shot thread pool timer (projectM's frame limit) has its work
   handed to the pool at once; a pause between frames (a wait or sleep of 50 ms or
   less on a drawing thread) lasts half a millisecond at most.
3. The picture is taken where it is finished (Present, EndDraw, EndPaint, SwapBuffers),
   on the card where the route allows, and the visualizer is held there until the next
   ask - so it draws exactly one picture per frame, and none that nobody takes. Held a
   quarter of a second at most (its thread may have other work).
4. The pipeline takes as the answer a picture finished after the ask and drawn for the
   step's time (the story's last answer). None within 100 ms - or within a frame's
   time, while the visualizer answers nothing - and the frame repeats: the sound never
   waits, and a visualizer that is starting up costs repeats at the pace it would live.

Every frame up to the sound that has arrived is made at once: faster than real time
while there is sound ahead (a stream's start, a file made offline), in step after.

Sandbox, hidden desktop, 60 frames a second with the layout, Intel Iris Xe, picture test
with the cold-start burst (5 s of sound ahead at the start), every visualizer run twice:

| Visualizer (route)                    | catching up | in step, taken of 61 | sync, median / p99 | CPU, 36 s | live: taken of 61 | live: sync median | live: CPU |
|---------------------------------------|-------------|----------------------|--------------------|-----------|-------------------|-------------------|-----------|
| Spectrum Analyzer (Direct3D, shared)  | 189-245 /s  | 61                   | 0 / 0 us           | 5.2-6.0 s | 60                | -5.9 ms           | 14.0 s    |
| Spectrum (Direct2D proxy)             | 189-210 /s  | 61                   | 0 / 0              | 4.3-4.8 s | 46                | +0.2 ms           | 5.4 s     |
| Oscilloscope (Direct2D proxy)         | 189-196 /s  | 61                   | 0 / 0              | 6.4-6.5 s | 42                | -0.7 ms           | 7.1 s     |
| Peak Meter (Direct2D proxy)           | 182-203 /s  | 61                   | 0 / 0              | 3.5-4.0 s | 48                | +0.6 ms           | 3.8 s     |
| Spectrogram (GDI canvas)              | 196 /s      | 61                   | 0 / 0              | 5.8-6.8 s | 59                | -0.6 ms           | 6.0 s     |
| projectM (OpenGL, interop)            | 238 /s      | 61                   | 0 / 0              | 8.2 s     | 49-65 (16 before) | -19 ms            | 8.1 s     |
| Spectrum Analyzer, memory (readback)  | 189 /s      | 61                   | 0 / 0              | 9.1 s     | 60                | +1.8 ms           | 16.6 s    |
| Spectrum, memory (Direct2D readback)  | 173 /s      | 61 (53 differing)    | 0 / 0              | 8.0 s     | 44 differing      | -0.6 ms           | 8.0 s     |

"Taken": pictures handed over a second, each drawn for its own frame. On the card routes
a picture is not compared with the one before (that would mean reading it back); on the
memory routes it is, and the Spectrum then shows 53 differing pictures a second: its
own refresh interval, which on demand it keeps in stream time.

Live, a visualizer's presents and the pipeline's frame times are two clocks of about
60 a second that drift past each other: a present that comes a little early is not
taken, and the frame repeats - 42 to 48 new pictures of 61 for the Direct2D built-ins.
On demand there is one clock: every frame has its own picture, drawn for its own time.

What it took, each found by measuring (a counter or a stack sample, then a one-minute
run), and what each visualizer turned out to do:
- projectM arms a one-shot thread pool timer (10 ms) after every frame. A timer-queue
  timer due in 0 ms still fires 9.5 ms later; its work is handed to the pool instead.
- projectM's SwapBuffers waited for the screen: 28 ms of every frame on a hidden window,
  live too. Hosted OpenGL windows now present at once (swap interval 0): live 16-17 ->
  32-58 new pictures a second.
- The Spectrum Analyzer paces on one thread (a short wait in a loop) and renders on a
  thread pool worker. Cutting the pacing thread's wait to nothing made it spin (26 s of
  CPU against 14 s live); pauses are short, not gone (5.5 s).
- The Spectrogram draws only when the time has moved. A paint on its own timer after a
  step left nothing for the fired timer to draw, and nobody was held to be let go for
  the next ask: every ask now kicks the copy's thread, held or not.
- Peak Meter ran one frame behind (a picture already waiting was taken for the ask):
  the answer must be finished after the ask and drawn for its time.
- A draw let go for an ask is taken even if the pipeline asked again meanwhile; the
  window is not read (PrintWindow) while stepped once the visualizer has presented.
- A visualizer that draws on the copy's own thread is held there while nothing is cast,
  up to 5 s: the end of idling was a task for that same thread. It is told at once now
  (projectM, paced like the rest since its pictures are taken at SwapBuffers, started
  3 to 7 s late after idling; now 19 ms after the sound).
- On the memory route the picture asked for is read at once (the read waits for the
  card) instead of two presents later.

Limits, known: a component's copy is one - another element of it hosted meanwhile (the
preview's) is told the same stepped time; a visualizer whose window can only be read
(PrintWindow) is not stepped exactly; repeating thread pool timers, and the time of day,
are left as they are; while a visualizer answers nothing its pacing thread ticks every
half millisecond.

## Copies, per route (audit, 2026-11-29)

From the visualizer's finished picture to the encoder's input, with the layout. "Ring":
the three shared textures a visualizer's pictures are handed over in (shared_pictures.h).

| Route                          | On the visualizer's side                          | Layout and conversion                         | Copies of the whole picture         |
|--------------------------------|---------------------------------------------------|-----------------------------------------------|-------------------------------------|
| Direct3D swap chain (shared)   | back buffer -> ring (card copy)                   | shader reads the ring's texture               | 1 on the card                       |
| Direct2D proxy                 | our texture -> ring (card copy)                   | the same                                      | 1 on the card                       |
| OpenGL interop                 | back buffer -> our texture (blit, turned over) -> ring | the same                                 | 2 on the card                       |
| GDI canvas (0.0.56)            | painted strip uploaded, scroll on the card -> ring | shader reads the ring's texture              | 1 on the card (was 1 memory, 1 upload, 1 card) |
| OpenGL, no interop (0.0.56)    | back buffer -> pixel buffer -> picture in memory  | uploaded, drawn into the layout by Direct2D   | 1 card, 1 memory, 1 upload          |
| Readback (no card to share on) | staging copy, mapped -> picture in memory         | uploaded (layout) or converted in memory      | 1 card, 1-2 memory, 1 upload        |
| Window read (PrintWindow)      | whatever Windows does, 15-100 ms -> memory        | as GDI                                        | (last resort)                       |

- Removed now: the composer copied every shared picture once more before the shader
  read it. It reads the ring's texture where it is, holding it until a newer one is
  taken (the ring has two more to write into). One card copy less per picture on every
  card route; the picture thread's own time for it is unchanged (64 us median: that is
  the keyed mutex, not the copy).
- Done in 0.0.56: GDI is a card route (capture/canvas_card.h).
- OpenGL straight into the ring's textures (one card copy less): built in 0.0.60, and
  refused by Intel's driver - wglDXRegisterObjectNV fails with ERROR_OPEN_FAILED for a
  texture shared with a keyed mutex and an NT handle; only a plain texture registers.
  So on this card OpenGL stays at two copies; the route is off unless a test asks for
  it, until a card that takes it has been measured.

## The frame's time by picture size and codec (on demand, measured 2026-11-29)

Sandbox, quiet machine, Intel Iris Xe, 60 frames a second with the layout, Spectrum
Analyzer unless said, encoder speed Balanced. Medians per frame; "encoder" is the whole
hand-over (waiting to be asked, giving, taking). "Card": the share of its 3D and video
engines in use, in step.

| Size, codec        | visualizer draws | ours (layout + conversion) | encoder median / p90 / p99 | of which waiting | sum   | catching up | card 3D / video |
|--------------------|------------------|----------------------------|----------------------------|------------------|-------|-------------|-----------------|
| 720p H.264         | 1.96 ms          | 0.10 ms                    | 0.49 / 1.8 / 2.4 ms        | 0.05 ms          | 2.5   | 248 /s      | 5% / 8%         |
| 1080p H.264        | 2.02             | 0.10                       | 0.60 / 2.1 / 3.5           | 0.07             | 2.7   | 269 /s      | 6% / 12%        |
| 1440p H.264        | 1.99             | 0.10                       | 0.64 / 4.1 / 5.7           | 0.07             | 2.7   | 183 /s      | 8% / 19%        |
| 2160p H.264        | 2.10             | 0.11                       | 0.79 / 7.8 / 8.9           | 0.10             | 3.0   | 112 /s      | 14% / 39%       |
| 720p HEVC          | 1.91             | 0.11                       | 0.69 / 2.0 / 2.6           | 0.05             | 2.7   | 195 /s      | 5% / 9%         |
| 1080p HEVC         | 1.90             | 0.11                       | 0.86 / 3.2 / 4.4           | 0.07             | 2.9   | 224 /s      | 6% / 14%        |
| 1440p HEVC         | 1.70             | 0.09                       | 0.77 / 5.2 / 7.9           | 0.06             | 2.6   | 182 /s      | 9% / 22%        |
| 2160p HEVC         | 1.96             | 0.11                       | 6.0 / 9.2 / 10.7           | 5.0              | 8.1   | 98 /s       | 16% / 46%       |
| 2160p H.264, Spectrogram | 1.95       | 0.15                       | 5.2 / 10.5 / 13.4          | 4.8              | 7.3   | 105 /s      | 22% / 41%       |
| 2160p HEVC, Spectrogram  | 2.06       | 0.17                       | 7.2 / 11.0 / 14.3          | 6.4              | 9.4   | 98 /s       | 23% / 48%       |

- Our own steps do not grow with the picture: 0.10 ms at 720p, 0.11 ms at 2160p.
- The visualizer's drawing does not either (it draws at its own size, set into the layout).
- The encoder does, and at 2160p it is the limit: it turns out about 100 frames a second
  at most (the "catching up" column), so at 60 a second it is busy 60% of the time,
  and the picture thread waits about 5 ms of each frame to be asked for the next
  picture. That is the card's video engine, not a thread of ours: a thread of its own
  for giving would move the wait, not shorten it.
- Up to 1440p a frame takes 16-18% of its time at 60 a second; 120 a second would fit.
  At 2160p it takes 45-55% at the median and reaches the whole frame at the 99th
  percentile (encoder 10.7-14.3 ms plus 2 ms of drawing).

The encoder's speed setting at 2160p (Codec page: Faster / Balanced / Better), same test:

| 2160p60           | encoder median | of which waiting | the most it can do | card video engine |
|-------------------|----------------|------------------|--------------------|-------------------|
| HEVC, Faster      | 0.89 ms        | 0.07 ms          | 154 /s             | 24%               |
| HEVC, Balanced    | 6.0 ms         | 5.0 ms           | 98 /s              | 46%               |
| HEVC, Better      | 10.9 ms        | 9.5 ms           | 77 /s              | 64%               |
| H.264, Faster     | 0.71 ms        | 0.08 ms          | 119 /s             | 37%               |
| H.264, Balanced   | 0.79 ms        | 0.10 ms          | 112 /s             | 39%               |
| H.264, Better     | 12.5 ms        | 11.9 ms          | 70 /s              | 67%               |

At 2160p60 "Better" leaves this card 17-28% of headroom (70-77 frames a second at most
for the 60 wanted); "Faster" halves the HEVC encoder's load against "Balanced".

### The spread of the Codec page's settings (2026-11-29, night)

What each speed costs in picture quality, at one bitrate: 10 s of a clean stream (the
picture test at quality 100) encoded again by both encoders at each speed
(tests/test_codec_ab.cpp), compared with it. Mean PSNR in dB (the worst hundredth of
the frames in brackets); nothing above about 45 dB can be seen.

| Content, size, bitrate              | H.264 Faster | Balanced    | Better      | HEVC Faster | Balanced    | Better      |
|-------------------------------------|--------------|-------------|-------------|-------------|-------------|-------------|
| Spectrum Analyzer, 1080p, 8 Mbit/s  | 54.9 (44.8)  | 55.0 (44.8) | 55.8 (44.1) | 57.4 (48.2) | 60.1 (50.2) | 61.3 (50.9) |
| Spectrum Analyzer, 2160p, 20 Mbit/s | 56.8 (37.9)  | 57.2 (43.1) | 57.3 (43.5) | 59.0 (47.7) | 61.7 (51.7) | 62.1 (51.9) |
| projectM, 2160p, 20 Mbit/s          | 59.9 (47.3)  | 60.5 (58.5) | 60.5 (58.4) | 62.0 (58.2) | 62.7 (58.7) | 62.9 (58.9) |
| projectM, 1080p, 8 Mbit/s           | 66.8 (65.9)  | 66.8 (65.9) | 68.1 (55.4) | 67.3 (62.2) | 68.6 (63.7) | 68.8 (64.3) |
| projectM, 1080p, 3 Mbit/s           | 66.6 (61.5)  | 66.6 (61.5) | 59.2 (43.1) | 65.9 (52.0) | 67.1 (53.1) | 67.4 (53.7) |

At these bitrates every speed is far above what can be seen, on both kinds of picture
and at both sizes: the speeds differ by 0.1-3 dB at 55-68 dB. "Better" was worse than
"Faster" once (H.264, 3 Mbit/s). (The first 10 s of the 1080p projectM stream happened
to be an easy preset; the 2160p one was a rich one.) Faster is the shipped speed from
0.0.57: nothing seen is lost, and at 2160p60 the encoder's load halves.

What the other settings do to the encoder's time, one at a time from Faster, constant
bitrate, references 0, a keyframe every 2 s (the picture test on demand, medians):

| Setting                 | 2160p60 HEVC: encoder per frame | stream, ~25 s | 1080p60 H.264: encoder per frame | stream |
|-------------------------|---------------------------------|---------------|----------------------------------|--------|
| baseline                | 0.94 ms                         | 41.8 MB       | 0.48 ms                          | 28.9 MB |
| speed Balanced / Better | 6.0 / 10.9 ms                   | -             | 0.54 / 0.71 ms                   | 28.9 / 20.5 MB |
| rate: variable          | 0.81                            | 42.1          | 0.50                             | 26.8   |
| rate: quality 80        | 0.67                            | 20.2          | 0.43                             | 7.8    |
| references 1            | 0.87                            | 41.7          | 0.47                             | 28.9   |
| references 4            | 0.87                            | 41.9          | 0.53                             | 28.9   |
| keyframe every 1 s      | 0.86                            | 68.8          | 0.50                             | 31.0   |
| keyframe every 5 s      | 0.79                            | 27.9          | (not measured)                   | -      |

- Only the speed moves the encoder's time (up to 12x at 2160p); every other setting
  stays within about a quarter of the baseline.
- What the other settings move is the stream's size. At 2160p HEVC the picture does not
  need the 20 Mbit/s asked for (it comes to ~13), and keyframes are what cost: one a
  second makes the same picture 65% larger than one every two seconds (22 Mbit/s, the
  bitrate asked for), one every five a third smaller. "Quality 80" halves the stream at
  2160p and makes it a quarter at 1080p.

### For space: the speed under variable bitrate and under "Quality" (2026-11-30)

Spectrum Analyzer with the layout, 6 s, both encoders (tests/test_codec_ab.cpp). Bitrate
that came out, and mean PSNR:

| Size, rate control | H.264 Faster      | Balanced          | Better            | HEVC Faster       | Balanced          | Better            |
|--------------------|-------------------|-------------------|-------------------|-------------------|-------------------|-------------------|
| 1080p, variable    | 4.3 Mbit/s, 49.5  | 2.6, 49.3         | 3.5, 53.7         | 5.0 Mbit/s, 56.0  | 2.3, 58.2         | 2.2, 58.3         |
| 1080p, quality 80  | 1.17, 47.1        | 1.17, 47.1        | 1.03, 47.2        | 1.62, 50.4        | 1.14, 51.5        | 1.12, 52.1        |
| 1080p, quality 60  | 0.90, 42.5        | 0.91, 42.5        | 0.69, 42.3        | 0.95, 46.4        | 0.79, 47.8        | 0.79, 48.5        |
| 2160p, variable    | 12.3, 49.7        | 12.3, 49.8        | 9.4, 50.7         | 10.9, 58.4        | 5.2, 61.2         | 5.0, 61.5         |
| 2160p, quality 80  | 6.1, 49.0         | 5.9, 49.0         | 2.4, 49.0         | 3.6, 53.3         | 2.5, 54.6         | 2.5, 55.2         |
| 2160p, quality 60  | 5.1, 44.2         | 5.2, 44.2         | 2.2, 44.2         | 1.9, 49.3         | 1.6, 51.1         | 1.6, 51.7         |

- HEVC: Balanced is where the space is - 20-50% fewer bits than Faster and a slightly
  better picture; Better adds nothing more in size. Its cost is the encoder's time: at
  1080p next to nothing (0.54 against 0.48 ms a frame), at 2160p60 6 ms a frame and
  twice the card's load.
- H.264: Faster and Balanced give the same stream under "Quality"; only Better is
  smaller - at 2160p by 60% for the same picture, at 12 ms a frame.
- The speed is three levels, not a scale: the streams are byte for byte the same for
  every value from 0 to 32, from 33 to 60 or 66, and above (H.264 has one more at
  exactly 100). The Codec page's three names are all there is.

### How compact the frames are at 2160p60: H.264 against HEVC, by rate control (2026-11-29, night)

Spectrum Analyzer with the layout, 6 s (360 frames) of a clean stream encoded again at
Faster, 20 Mbit/s asked for where a bitrate is (tests/test_codec_ab.cpp):

| Rate control   | H.264: bitrate, PSNR (worst 1%) | HEVC: bitrate, PSNR (worst 1%) |
|----------------|---------------------------------|--------------------------------|
| constant       | 17.0 Mbit/s, 55.3 dB (37.1)     | 16.7 Mbit/s, 58.1 dB (45.9)    |
| variable       | 12.2 Mbit/s, 49.7 dB (37.1)     | 11.1 Mbit/s, 58.4 dB (45.9)    |
| quality 80     | 6.1 Mbit/s, 49.0 dB (48.6)      | 3.5 Mbit/s, 53.3 dB (50.3)     |
| quality 60     | 5.1 Mbit/s, 44.2 dB (44.0)      | 1.9 Mbit/s, 49.3 dB (46.1)     |
| quality 40     | 12.4 Mbit/s, 39.0 dB (38.9)     | 0.9 Mbit/s, 43.7 dB (42.0)     |

- For the same picture quality H.264 needs about three times the bits: 49 dB takes it
  6.1 Mbit/s (quality 80) and HEVC 1.9 Mbit/s (quality 60). At the same bitrate HEVC is
  ~3 dB better on average and ~9 dB better in its worst frames.
- HEVC, variable: the same picture as constant for a third fewer bits (constant pads).
  H.264, variable: fewer bits but 5.5 dB worse on average.
- "Quality" is the compact one: the picture above what can be seen (49-53 dB) for
  2-6 Mbit/s where a bitrate of 20 was asked for.
- A weakness: H.264's quality 40 comes out larger than its quality 60 and 80 and looks
  worse (the encoder's own scale is not monotonic there at this size): do not offer the
  low end for H.264 at 2160p until understood.
- Not measured: projectM at 2160p (the run that was to make its source failed: below).

## The NV12 shaders on Direct3D 11: how they are used

One vertex shader (a triangle over the target) and two pixel shaders (brightness into
the Y plane at full size, colour into the UV plane at half size), compiled at build
time (core/CMakeLists.txt, fxc, shader model 4). Two draws per frame into the planes of
an NV12 texture taken in turn from four (the encoder may still hold the last ones);
nothing waits for the card - the encoder, on the same device, takes the texture after.
- With the layout: the shader reads the layout's texture, and inside the visualizer's
  place the visualizer's own (the ring's texture, held): on a frame where only the
  visualizer changed Direct2D draws nothing.
- Without the layout: the shader reads the ring's texture directly, under its lock.
- Not used: when the encoder takes pictures in memory (software encoder, zero copy off,
  another card) - converted in memory (nv12.h, the same arithmetic); for a picture that
  is neither BGRA nor RGBA 8-bit - the video processor.
- Found here: the visualizer's picture was refused when its bytes were red first while
  the layout's are blue first (a Direct3D or OpenGL visualizer may hand over either);
  the shader reads colours, not bytes, so both are taken now (tested).
- Its cost, measured: ~40 us of the picture thread a frame (median, all routes above),
  147 us of the card at 1080p. The encoder hand-over stays the largest cost (0.5-1.1 ms).

## Burndown (in order; each measured against the table above)

1. (Done, above.) Direct2D draws to us: a proxy window target (ID2D1HwndRenderTarget: its own
   CheckWindowState, Resize, GetHwnd; drawing forwarded) over a real Direct2D target on a
   texture on the encoder's card; asked for ID2D1DeviceContext it gives the real one. The
   picture is on the card at EndDraw: no readback, no upload. Falls back to today's
   window target when no sink takes pictures on a card, or the texture cannot be made.
2. (Done, above.) Conversion on the 3D engine; changed regions measured, not worth it.
3. Fixed cost per frame: (done) the composer reads the shared slot where it is (one
   card copy less); frames in batches while the buffer is healthy - what frames on
   demand are for (above; built, not yet the cast's own mode); fewer wakes per frame
   (encoder events, the copy thread's ~7 per frame on the user's PC with the
   Spectrogram).
4. GDI: only the changed strips uploaded, scrolls done on the card.
5. (Done.) OpenGL (projectM): SwapBuffers hooked, the back buffer shared with Direct3D
   (WGL_NV_DX_interop2), presents not waiting for the screen. Left: reading it back
   asynchronously (a pixel buffer object) where the driver has no interop; the blit
   straight into the ring's textures.
6. (Done, above.) Latency characterized before batching: ages when taken, out of the
   encoder, sent; sync against the frame's middle.
7. Routes made explicit: a ranked list per visualizer, health-checked, demoted by its
   measured cost on this machine; a "picture route: auto / graphics card / memory"
   setting; the route in use on the Video page.
