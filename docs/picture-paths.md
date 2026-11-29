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

## Burndown (in order; each measured against the table above)

1. (Done, above.) Direct2D draws to us: a proxy window target (ID2D1HwndRenderTarget: its own
   CheckWindowState, Resize, GetHwnd; drawing forwarded) over a real Direct2D target on a
   texture on the encoder's card; asked for ID2D1DeviceContext it gives the real one. The
   picture is on the card at EndDraw: no readback, no upload. Falls back to today's
   window target when no sink takes pictures on a card, or the texture cannot be made.
2. Convert only the changed regions to NV12 (into a kept NV12 picture).
3. Fixed cost per frame: the composer draws straight from the shared slot (one card copy
   less); frames in batches while the buffer is healthy (coalescing in proportion to its
   depth); fewer wakes per frame (encoder events, the copy thread's ~7 per frame on the
   user's PC with the Spectrogram).
4. GDI: only the changed strips uploaded, scrolls done on the card.
5. OpenGL (projectM): SwapBuffers hooked, the back buffer read asynchronously (a pixel
   buffer object) or shared with Direct3D (WGL_NV_DX_interop2) where the driver can.
6. Latency characterized before batching (the user): per picture, its age from the
   visualizer finishing it to being taken, to leaving the encoder, to being sent; and the
   sync offset (the visualizer's clock when it drew against the frame's place in the
   stream) - histograms with marks, so batching's cost shows beside its savings.
7. Routes made explicit: a ranked list per visualizer, health-checked, demoted by its
   measured cost on this machine; a "picture route: auto / graphics card / memory"
   setting; the route in use on the Video page.
