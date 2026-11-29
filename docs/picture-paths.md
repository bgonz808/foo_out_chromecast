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

## Burndown (in order; each measured against the table above)

1. (Done, above.) Direct2D draws to us: a proxy window target (ID2D1HwndRenderTarget: its own
   CheckWindowState, Resize, GetHwnd; drawing forwarded) over a real Direct2D target on a
   texture on the encoder's card; asked for ID2D1DeviceContext it gives the real one. The
   picture is on the card at EndDraw: no readback, no upload. Falls back to today's
   window target when no sink takes pictures on a card, or the texture cannot be made.
2. (Done, above.) Conversion on the 3D engine; changed regions measured, not worth it.
3. Fixed cost per frame: the composer draws straight from the shared slot (one card copy
   less); frames in batches while the buffer is healthy (coalescing in proportion to its
   depth); fewer wakes per frame (encoder events, the copy thread's ~7 per frame on the
   user's PC with the Spectrogram).
4. GDI: only the changed strips uploaded, scrolls done on the card.
5. OpenGL (projectM): SwapBuffers hooked, the back buffer read asynchronously (a pixel
   buffer object) or shared with Direct3D (WGL_NV_DX_interop2) where the driver can.
6. (Done, above.) Latency characterized before batching: ages when taken, out of the
   encoder, sent; sync against the frame's middle.
7. Routes made explicit: a ranked list per visualizer, health-checked, demoted by its
   measured cost on this machine; a "picture route: auto / graphics card / memory"
   setting; the route in use on the Video page.
