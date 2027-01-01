# Changelog

Versions follow [Semantic Versioning](https://semver.org).

## 0.0.114

Mostly robustness work, plus some picture features.

- Slow networks and stalled devices cause less silence, and the plugin recovers by itself in more cases.
- More settings apply without restarting the cast.
- New: the visualizer as the whole picture, 10-bit HEVC, and a quality-based rate control with a bitrate
  limit.
- Experimental: FLAC rate shedding. Only *Force* does anything yet; *Auto* is not finished.

**Starts and seeks**
- With a visualizer, starts now wait for 2 MB on the Chromecast, down from 3 MB. Track changes play
  about 0.13 s sooner (Chromecast Ultra).
- If a Chromecast stops to buffer right after a start, the next starts on it wait for 1 MB more, up to
  4 MB, for the next 30 minutes. The Console and the Video page say so.
- If the Chromecast does not answer when told to play, the plugin now asks up to three times before
  stopping with an error. Before, the cast ended within 12 s with a message about the firewall.
- If the Chromecast loses a stream it had begun to read, the plugin now starts a new one from the
  same place, up to twice a minute.

**Slow networks**
- When the network carries less than the stream needs, the picture now shows fewer new frames (1 in 2,
  up to 1 in 30) so the sound keeps playing, and every frame comes back once there is room. On a test
  receiver slowed to about 6.4 Mbit/s for 30 s of a 1080p60 cast at 8 Mbit/s, the sound stopped once,
  for 2.0 s, down from 15 times (7.8 s).
- The plugin now picks the number of new frames a slow link can carry in one step, instead of halving
  them and waiting about 5 s to measure each step.
- The picture's fragments are now half a second long, down from a second, so a slow link has more
  time to deliver each one.
- Short stops to buffer, ones that start and end between two of the Chromecast's reports, are now
  shown in the Console and on the Chromecast and Video pages.
- Fixed: after the encoder had fallen behind, the picture could stay at a few new frames a second
  long after the encoder was fast again.

**Buffer**
- The Chromecast page shows where the stream is: on the Chromecast, on its way, and still in the
  plugin, against the device buffer, with each second's lowest to highest on the Chromecast over the
  last 10 minutes and the stops to buffer marked. It also says why the buffer in use differs from the
  setting: growing after a start, deepened after a delay, or capped for the volume slider.
- *Device buffer lead* is now called *Device buffer*. Its value is kept.

**Picture**
- HEVC is now sent at 10 bits, with a fifth of the banding in smooth shades, for 3-6% more CPU time and
  about 44 MB more graphics memory at 1080p (125-165 MB at 2160p). The *10-bit* switch on the Codec
  page turns it off, and the plugin uses 8 bits by itself where the encoder or the Chromecast cannot
  play 10.
- New rate control, *Quality VBR*: a quality kept under a bitrate limit. Both can be changed while
  casting without restarting the stream. On a 2160p60 HEVC test picture at quality 50 under 20 Mbit/s
  it sent 13.7 Mbit/s where *Constant* sent 19.7, at 45 dB PSNR against 49.
- *Stats overlay* on the Codec page draws the sound's and the picture's figures over the picture on
  the TV, as a panel or line by line.
- While a picture is cast, the Codec page's *Picture* heading shows its codec, size, frame rate,
  bitrate and quantizer, with the last 30 seconds as graphs.

**Visualizers**
- A visualizer can now be the whole picture, with the layout laid over it: *Visualizer: Whole picture*
  on Render > Layout. *Backdrop* sets how much the layout's backdrop covers it, from 0 to 100%.
- Each visualizer can have its own place: right-click its row on Render > Visualizers. MilkDrop 2 and
  projectM are the whole picture unless you choose otherwise.
- With the picture on and no visualizer chosen, the cast now shows foobar2000's own Spectrum. Before,
  no picture was sent until one was chosen.
- MilkDrop 2 (foo_vis_milk2) now keeps up with the cast. On a test receiver, a start takes 3.6 s,
  down from 5.0 s; a seek 1.2-1.4 s, down from 3.8-4.6 s; a track change 0.8 s, down from 3.4-4.4 s.

**Timeline covers (Render > Layout)**
- Changing a Layout setting during a cast now adjusts the covers in a few milliseconds, where every
  cover used to be read from its file again. Only switching the Timeline, or between Flat and Cases,
  rebuilds it.
- CD cases are now seen from one camera in front of the middle of the picture, so the rows and both
  sides share one perspective, and the cases stand upright.
- CD cases keep their size with more columns; the outer columns run off the edge of the picture.
- With the seek bar tight along the bottom, the covers also use the row beside the times: at 1080p, one
  row of covers is 376 px tall, up from 344.
- *Overlap* goes one step past 90% to *Shelf*: the cases stand spine out, touching. *Face out* then
  turns some of them to show their covers: Never, Now and then, Often or Always, and title formatting
  can choose which.
- *Band height* sets how tall the band is, from 10 to 100% of the picture; 34%, as before, unless
  set.
- The preview no longer shows "Nothing is playing" for a moment between tracks.
- Fixed: the cursor of a waveform seek bar could step back by up to 19 ms many times a second, in the
  cast and in the preview.
- On the Layout page, values step more finely, the mouse wheel steps a value the pointer rests on, and
  holding a step button repeats it.

**Rate shedding (FLAC, Codec > Audio)**
- Rate shedding rounds away the low bits of the sound that the music hides, so FLAC sends fewer bytes:
  about 470 kbit/s at the default level, where lossless takes about 1,000 (median of 12 test clips).
  *Auto*, the default, stays lossless for now; its rate control is still to come. *Force* sheds all
  the time, to try it.
- *Deepest* goes from level 1 (~720 kbit/s) to 11 (~180), each about 5 dB less noise margin than the
  one before. Levels 8 to 11 are audible on purpose.
- The analysis follows the music by default: under a master cut off below 16 kHz it stops at the cut,
  and sheds more.
- While shedding, changes to *Deepest*, *Analysis* and *Rounding* apply without restarting the cast,
  and so do changes to *Attenuation* at any time.
- *Blocks: Variable*, the default, uses long FLAC blocks while lossless and short ones while shedding,
  so shedding turns on and off without restarting the cast. *Fixed* is for a device that does not play
  variable-block FLAC. A variable-block stream is renewed before 2^31 samples (13.5 hours at 44.1 kHz),
  with about 2 s of silence.
- While a FLAC cast plays, the *Audio* heading shows the sound's level, bitrate, bits used and noise
  margin, with the last 30 seconds as graphs.
- The method is David Robinson's lossyFLAC (Hydrogenaudio, 2007) as developed in Nick Currie's
  lossyWAV, with noise shaping after Sebastian Gesemann. The plugin's implementation is its own and
  uses no lossyWAV code.

**Restarting foobar2000**
- After a restart of foobar2000 during a cast, the Console says how long the restart took and how long
  the Chromecast was silent.
- *Restart and keep casting* (main menu, shown with Shift held; also for keyboard shortcuts) first sends
  the Chromecast enough sound to play on while foobar2000 restarts. On a Chromecast Ultra with a
  2160p60 picture the TV was silent for about 1.4 s. Early: foobar2000's own restart prompts do not
  use it yet.

## 0.0.113

Faster starts and seeks when casting a visualizer, and better recovery from network and device hiccups.

**Starts and seeks**
- With a visualizer on the TV, sound now starts about 3.6 s after you press play, down from 5.3 s. After
  a seek, playback resumes in about 2.2 s, down from 3.8 s. (Measured on a Chromecast Ultra at 2160p60
  HEVC.)
- If the Chromecast refuses to start casting, the plugin now tries up to three times before stopping with
  an error.
- If the Chromecast gets stuck buffering, the plugin now reloads the stream at the current position by
  itself.

**Playback**
- After a network dropout or a stall, the picture now returns at its full frame rate right away.
- Fixed: with foobar2000's output buffer at 4 s or more, a seek with a visualizer could leave the TV
  buffering.

**Visualizers**
- Visualizers that keep a frame rate of their own, such as foo_vis_spectrum_analyzer, now deliver a new
  picture for every frame: 30 a second at 30 fps, up from about 27, and 24 at 24 fps, up from 18.
- When a visualizer draws fewer pictures than asked, the Console says why and what to change, and the FPS
  column on Render > Visualizers shows the current rate, for example "Auto (30)".

**Chromecast preview**
- While a cast runs on the same graphics card, the preview shows the cast's picture instead of drawing a
  second copy: about 2-3% less of a CPU core and up to 90 MB less memory.
- The preview says when the cast's picture has stalled.

**Timeline covers (Render > Layout)**
- Moving CD cases no longer touch their neighbors, and overlapping cases no longer wiggle.
- With Visualizer light set to Always and the covers still, the Timeline takes 0.3 ms of GPU time per frame
  at 2160p, down from 2.6 ms.
- Still, tilted cases are no longer cut off at the bottom of the covers.

## 0.0.112

A major visual polish of the cast picture, made with performance in mind; there is still room to
make it faster.

- The Timeline's text (Render > Layout): each line and badge gets a ground of its own only where the
  picture under it needs one - Hug (shaped to the words), Card, Soft card, Off or Panel - as strong as
  the contrast asks: Strong (4.5:1, the title 3:1) or Light (3:1). Around the letters an edge: Halo,
  Shadow, Soft, Glow, Outline or None. The text white, black, or Auto (whichever needs less). Font: the
  plugin's, one of foobar2000's, or one picked; a size for all of the text and one for each element.
- Seek bar: at the bottom (now the default, the visualizer taller), in the middle (as before) or at the
  top; Tight (edge to edge, the times on the band) or Padded; where the Waveform Minibar is installed,
  its waveform can be the bar. Accent: the cover's main color or foobar2000's, for the bar and the
  badges' outlines. The visualizer fills the width.
- Covers: a cover filling the middle can have its edge soft, faded, rounded, frosted and shadowed, in any
  mix. Beside it, covers can overlap (at the most, cases stand like CDs on a shelf, spines out), scatter
  and turn askew; flat ones can turn in perspective. Up to 10 columns.
- Cases: spines with three title-formatting parts (Spine text), reading down or up, on the cover's edges
  wrapped round or plain; the tray black or clear.
- Light on the cases: each casts its shadow on the wall along the light, harder where it is close; the
  wall and each case are darker where a neighbor hides the light or the sky; the backdrop's colors tint
  them; and the visualizer's colors light them - Visualizer light: Off, With motion (the default) or
  Always. Always lights still cases too, which draws them again for every picture, as Motion does; the
  Render page says when that happens.
- A moving band costs the graphics card much less at 2160p: its backdrop about 0.12 ms a frame instead of
  2.0-2.4, its shadows as coarse as their softness allows (coarser while the card falls behind; the Render
  page says why).
- Render > Layout: neighbors share a row, and each section has one line telling what the setting under
  the pointer does.

## 0.0.111

- Built with the foobar2000 SDK of 2026-12-03, which its authors recommend to everyone for its many fixes
  (before: 2026-10-01). Nothing looks or works differently.

## 0.0.110

- On a PC without a hardware video encoder, starting the picture again several times in a row (changing
  its settings, say) could take up to several GB of memory for a second. It now takes what one picture
  takes.

## 0.0.109

- Render > Layout > Covers: Size, Spacing across and Spacing down for the Timeline's covers before
  and after. By default they are now larger and closer together (two rows: 11% larger), the middle
  as wide as before.
- A layout change while casting (Render > Layout, the preview's menu) is made inside the running
  picture: no new stream, no moment of silence. Changes to the picture's size, codec or encoder
  settings still start the stream again where it is.

## 0.0.108

- Choosing another visualizer while casting (Render > Visualizers, or the preview's menu) no longer
  starts the stream again: the new visualizer is swapped into the running picture - no moment of
  silence, no re-buffering on the TV, no new encoder - unless something else about the picture
  changes with it (its encoder effort, for one), when the stream starts again as before.
- The Timeline's covers come back at once after a visualizer or layout change: covers already read
  and decoded are kept for the whole session (bounded, and let go after two minutes unused) instead
  of read and decoded again - with large covers, ~40 ms instead of ~290. The preview takes a new
  track's band at once.
- The current cover is decoded as large as the layout shows it (up to 2160 pixels): sharper when it
  fills the middle at 2160p, smaller (and cheaper) where it is shown small.

## 0.0.107

- The Chromecast preview shows exactly the cast's picture, for every layout: it is now made by
  the cast's own composer, so the Timeline (Flat or Cases) shows on the PC as on the TV. It is
  made on a thread of its own: foobar2000's UI thread does 15-200 times less work while the
  preview is open (measured: 0.3-2.6 M cycles a second, from 14-216).
- The preview follows the visualizer and the layout wherever they are changed - a double click
  on Render > Visualizers, Apply on Render > Layout, its own menu. It used to read them once.
- Honest names on Render > Layout: Now playing (was Classic) and Timeline (was C2 and C3, which
  differed only in where the text sits: now a Text row, Beside or Over); covers Flat or Cases
  (was 2D / 3D); Motion (was Liveliness). Settings made in 0.0.105-0.0.106 carry over.
- The preview's right-click menu: titled sections (Layout, Text, Covers, Visualizer, Size,
  Cast) with radio and check marks, the layout's main choices, and Layout settings… to open the
  page.

## 0.0.106

- Layout changes take effect on Apply. In 0.0.105 Apply restarted the stream but kept the running
  picture, so a new layout showed only after the visualizer was changed too; the layout is now
  part of what makes a picture new, and the one restart Apply causes brings every change in.

## 0.0.105

- Layout C (Render > Layout): the band below the visualizer shows the releases played before
  (left) and coming next (right) around the current one - C2 with the cover beside the text,
  C3 with the cover filling the middle and the text over it; the current cover blurred behind
  it all. Columns (0-4), rows (1-3), the cover's place (left, middle, right, fill) and which
  text lines show are settings; Classic stays the default and draws as before.
- Two styles: flat covers (2D) or CD jewel cases (3D), made in code from their measures - the
  ribs of their edges lit by the shader, both spines carrying album artist - album, label and
  catalog number, a tracklist on the back. Thickness (the real 10.4 mm by default), Tilt,
  Gloss and Liveliness (gentle motion; Off by default - under a calm visualizer it costs the
  encoder 15-33 % more time and 0.6 Mbit/s (1080p) to 2.1 Mbit/s (2160p) more). A multi-disc
  release gets a thicker case: +8 mm per two discs past the first two, up to +24 mm (from
  %totaldiscs%, or the highest %discnumber% where that is missing).
- The text keeps 5:1 contrast over any cover (one shaped backing per text column); a title too
  wide for its column shrinks, then takes two lines.
- Apply changes how the cast visualizer draws (size, FPS target, Prefer) without restarting the
  stream; the effort, Disabled or another visualizer still restart it.
- The Visualizers page: a double click casts a visualizer, the cast one is framed while another
  is chosen, and its live figures refresh about 12 times a second.
- Draw size: a smaller drawing is kept only if it made the drawing faster and the stream
  followed. Where the drawing cannot shrink (Prefer Resolution, at its smallest, or a fixed
  size), an even 30, 20 or 15 pictures a second instead of an uneven rate, back up after a
  calm. Adapting decisions go to the trace (an Adapt ETW event).
- A repeated track (repeat one, or a one-track playlist) starts its time again.
- The built-in visualizers' copies no longer reach foobar2000's main-thread-only theme and
  dialog services from their own threads.
- The remembered devices are written to foobar2000's configuration only when they change -
  not each time a device comes back online or is seen again.

## 0.0.104

- Casting MilkDrop 2 no longer takes foobar2000 down when Apply restarts the stream: its copy
  reaches the now-playing cover through a stand-in on its own thread (foobar2000 checks that
  call is made on its main thread).

## 0.0.103

Built for testing only (it never had a commit of its own); everything in it is also in 0.0.104.

- Render > Visualizers: one row per visualizer - the cast's choice, its render size, encoder
  effort and FPS target (Faster by default for projectM and MilkDrop 2), and its live and
  last-cast figures (the size it drew at, new pictures a second, drawing, encoder and frame
  times). Crash marks, and a right-click menu (details, clear, disable, reset).
- Auto size and FPS target (the default), and "Falling behind, prefer FPS or Resolution". The
  draw size is judged on the visualizer's own drawing time, not the pictures shown.
- A resize waits for its first picture at the new size, and goes back after 10 s without one.
  After a heavy stretch, the encoder's stride halves again once it is quick.
- The settings pages paint cheaper (the Visualizers page from 40-49 ms to 9-11 ms) and allocate
  nothing; each live page reports what its painting costs the UI thread.

## 0.0.102

- Codec > Draw size: Whole, 3/4 or Half. A visualizer that falls behind at 2160p can draw
  smaller and be scaled up into its place on the graphics card (Catmull-Rom; at most
  ~0.2 ms a frame); the Video page says the size. projectM at Half held 60 pictures a
  second in the sandbox. (Adapting the size on its own is built but off: resizing projectM
  while it runs stalled it for seconds.)
- Levels per codec: H.264 is offered 4.2, 5.1, 5.2 and HEVC 4.1, 5.1, 5.2 (those the
  picture fits), and no stream is held above 48 Mbit/s whatever its level allows (H.264
  2160p60 was "held to 192"). A Chromecast Ultra gets HEVC 5.2 on Auto (48 Mbit/s instead
  of 32) and is never sent H.264 above 40 Mbit/s (its listed 4.2).
- A visualizer that crashes foobar2000 is held only after a second crash at the same size
  and rate, and only for a day or until "Send the picture" is turned off and on.
- The preview's "Send the visualizer's picture" is no longer marked experimental.

## 0.0.101

- The Codec page chooses the level the stream is told: Auto (the lowest its size and rate
  fit, as before), 5.1 or 5.2 - never below what the picture needs - and shows the
  profile, the level and the bitrate the stream is held to (four fifths of the level's).
  2160p60 HEVC at 5.2 is held to 48 Mbit/s instead of 32: on a Chromecast Ultra (Google
  lists it to 5.1) it loaded and played a minute at quality 100 without stopping to buffer.
- Keyframe decisions are one tested class; each keyframe goes to the trace (a Keyframe ETW
  event: frame, reason, size, quantiser).

## 0.0.100

- The device's messages are read in place (core/json/view.h): a status is checked whole in
  one pass, then the few fields wanted are found in its text - no tree, no arena, nothing
  allocated, whatever its size (a status larger than the 16 KB arena went to the heap
  before). A media status read: 5.5 -> 3.6 microseconds. Fuzzed with libFuzzer and
  AddressSanitizer against the tree parser (tests/fuzz): the same values on every text the
  parser takes, nothing read outside the text on any.
- The frequent messages to the device (the heartbeat, status polls, volume, media commands)
  are written straight into a kept buffer (core/json/writer.h: the same bytes as before),
  and framed into a kept frame with no buffer of their own: no allocation a message. A real
  cast to a TV at 2160p60, from 10 s in: 8 -> 3 allocations a second, none of them the
  device's messages.
- Scrolling a page while the PC is busy no longer shows the same heading stacked down the
  window: the strip a scroll uncovers is painted at once, not after the next steps.
- The Video page lists the recent keyframes by stream time, reason and size ("1:00
  interval 236 KB"), not by frame number.

## 0.0.99

- Keyframes every 15, 30 or 60 s can be chosen (the Codec page; 8 s at most before). A
  connection that starts part-way or loses frames still gets one at once. Measured at
  2160p (the Oscilloscope, quality 80): every 8 s costs ~5 % of the bitrate, every 60 s
  ~0.7 %, the picture the same.
- A keyframe where a new cover shows in the layout, and the interval counted from there
  (the Codec page's "At new cover", on): that frame is coded nearly as a keyframe anyway -
  a clean start for the decoder at each new album for about the same bits (a track change
  at 2160p: 10.03 MB against 10.13). Not within 2 s of another keyframe.
- The Video page's keyframe list says why each was made: start of a stream, interval, new
  cover, connection asked, or the encoder's own (every one after the first was
  "interval" before).
- With rate control by quality, the encoded frames' ring and a fragment's buffer are sized
  from the bitrate measured, not the one set (there only a ceiling): at 2160p with 25
  Mbit/s set and ~3 used, the ring's block 34.3 -> 3.2 MB, our heap 35.9 -> 5.5 MB.

## 0.0.98

- "Picture after a stop" is 30 s by default (none before): a start within it takes the
  picture as it was. A new picture at 2160p commits ~650 MB (the encoder and its textures,
  in the graphics driver), takes ~185,000 page faults in its first second and 0.7 s to set
  up; kept, it holds that memory for the 30 s, the visualizer idle. Set it to none on the
  Resources page to let the picture go with the output.
- A wait set to its usual value is no longer stored, so a later version's usual reaches it.
  "Reset page" had stored every wait at its usual value then, which kept "Picture after a
  stop" at none: press it once more to get the new 30 s.
- A new ETW event, FrameRing: the encoded frames' ring got a block, a larger or smaller
  one, or let its block go, with the sizes. A new block has its pages touched once as
  frames fill it, and a trace can now say whose page faults those are.

## 0.0.97

- The frame ring is made smaller only once its need has stayed small for 10 minutes, not
  after one quiet minute: a cast's bitrate swings with what the picture shows, and the
  ring shrank, then grew back to 33.5 MB with its pages touched anew - bursts of ~500 page
  faults a second for 10-15 s (a trace of a cast at 2160p60). It still gives the room
  back after the 10 minutes, and at once when no frames come.
- The canvas a visualizer's window is read into is made at the first read: a visualizer
  that presents on the graphics card never needs it (18 MB less at 2160p).

## 0.0.96

- The device's messages (its status, several times a second while casting) are read
  without the heap: the decrypted bytes and the frame in buffers kept for the session, the
  message decoded into one kept, its JSON parsed into an arena on the stack. A real cast to
  the TV at 2160p60 with the picture moving: 282 -> 8 allocations a second (463 -> 46 over
  the whole stream, its start included).
- A new ETW event, Resources: what the Resources page shows (processor time and cycles,
  memory, page faults, handles, GDI and USER objects, our heap, our allocations and
  copies) once a second - only while a trace session has the provider on: no thread, timer
  or memory otherwise. Ten a second for a session asking for keyword 0x20.
- The resume tracker reads the one flag it needs instead of copying the whole status four
  times a second.

## 0.0.95

- The Preferences pages ask nothing of the heap while they paint: their words are made in
  room on the stack, their charts' working lists in an arena on the stack, and the figures
  they show are kept from one painting to the next. With a page open during a 2160p60 cast
  (the cast itself: ~18 allocations a second): the Video page 440 -> 18 a second, Render
  180 -> 19, Resources 157 -> 19, Codec 133 -> 19.
- Scrolling a page moves what is on the screen and paints only the strip it uncovers; rows
  outside it are stepped over, their words not even made. Scrolling the Video page: 7,667
  -> 18 allocations a second, and foobar2000's UI thread 426 -> 77 million cycles a second
  (about 6 -> 0.9 ms a step); the Resources page 2,302 -> 19 allocations a second.
- projectM's pause after each frame takes one of a few kept records instead of one from
  the heap: a cast of it 39-62 -> 19 allocations a second (its frame rate decides).

## 0.0.94

- The Oscilloscope (Direct2D) casts at full rate: its pictures are taken where it presents
  them, on the graphics card, instead of read from its window. It makes its swap chains
  through its own Direct3D device, which was never watched. At 2160p60: 16 -> 63 new frames
  a second, page faults 70,000 -> 30-110 a second, copies 277 -> 10 MB a second, a third
  fewer processor cycles. The same for any visualizer that makes its device that way.
- The Preferences pages keep their drawing surface while open instead of making one each
  second (the Resources page's own page faults: ~170 a second -> none).
- The picture test also reports what was copied, by stage.

## 0.0.93

- Keyframes come one at a time: each keyframe interval made 4 in a row (2 at Faster), four
  times the bytes in 67 ms and four of the encoder's slowest frames back to back.
- The Video page's encoder figure is the encoder's own: "keeping up", or how many frames a
  second it takes while frames wait for it (it read the frame loop before: 75 where 9 got
  through, under load).
- Shorter wording for the frame-rate events and the Video page.

## 0.0.92

- The picture no longer stands still for a moment a second into a cast (0.7 s at 2160p,
  1.5 s with 0.0.91): the device is told to play once the picture is far enough ahead of
  it, and while a slow encoder gets there, 1 frame in 2 gets a new picture (30 a second)
  for the first two seconds instead.
- Keeping time on a busy PC now goes by what the device needs next, not by the sound: the
  picture uses the device's buffer before it shows fewer new pictures.
- The Video page shows how far ahead of what the TV needs next the picture is, and how many
  pictures a second the encoder takes.

## 0.0.91

- When this PC cannot encode the picture fast enough (a busy graphics card, a slow Speed),
  the cast keeps time with the sound: fewer new pictures, evenly spaced (1 frame in 2, 3,
  4...), instead of a picture that falls behind until the device stops to wait for it. The
  events say when it happens and which setting would carry more.
- The Video page shows the new pictures a second (what moves on the TV), the longest still,
  and the frames held by why: nothing new, paced, encoder busy, too late, too heavy.
- The Chromecast preview, drawing as the cast will, shows the TV's own pictures while a cast
  of the same visualizer runs (one instance), labeled with how far ahead of the TV they are;
  its own copy idles meanwhile.

## 0.0.90

- Casting while the Chromecast preview draws the visualizer as the cast will no longer
  breaks both pictures (an empty or flickering visualizer): the cast and the preview each
  get their own copy of the visualizer, where before they shared one and threw each
  other's sound away.
- The preview's pictures, drawn as the cast will, are paced on the display's refreshes.

## 0.0.89

- With no hardware encoder (the software one), the cast picture keeps its layout - cover,
  title and progress - and costs less: it is made on the graphics card and read back once
  (1080p: about a third less of our processor time).
- The Chromecast preview, drawing as the cast will, shows its pictures by DirectComposition
  from a thread of ours: foobar2000's own UI thread does about half the work it did.
- The picture's route planner weighs routes by what they were measured to cost (the
  graphics card's kind, the picture's size, whether a route keeps up); the events say its
  choice.

## 0.0.88

- The Codec page begins with Audio: format (FLAC or WAV), depth (24 or 16 bits), sample rate
  and attenuation - moved from Advanced, with what was set there kept.
- Its Picture section begins with Video: Off, H.264 or HEVC (HEVC where this PC can encode
  it). Off sends sound alone; it is the same switch as the preview menu's.
- A device without a screen (it says so on the network) is sent sound alone.
- The mouse wheel only scrolls the Codec page; it no longer changes a setting under it.

## 0.0.87

- Fixed: with NVIDIA's encoder, foobar2000 could crash shortly after a cast's picture ended
  (the encoder still had work queued when it was let go). Encoders now rest a second before
  they are let go.
- The built-in Spectrum shows its frequency and level labels and its grid in the cast, as in
  the player: visualizers are given foobar2000's theme fonts. A Direct2D visualizer drawing
  that way no longer crashes the cast.
- A visualizer's copy starts with the original's settings of the older kind (projectM's).
- With the software encoder (a PC with no hardware one), pictures reuse their buffers: page
  faults 52,700 -> 3,800 a second at 1080p60.
- An encoder that refuses to start (NVIDIA's, on a laptop where Windows runs foobar2000 on
  the other card) is not tried again in the same session.
- The events say the picture's route - the cards, where each stage runs - and what it costs.

## 0.0.86

- The Resources page (Preferences > Chromecast > Debug), tidied with the user: the lanes now
  carry each resource's state (colour), how long (length; "-1 m" at the left when older than
  the minute shown) and how soon a kept one is let go ("+10 s" at the right, counting down);
  the table keeps each resource and why. Charts read name over value with their scale inside;
  the waits one line each, their -/+ in columns; nothing cut off; wider strips and reasons.
- Durations written short everywhere: s, m, h ("5 m").

## 0.0.85

- After a stop, nothing of ours is held for ever: the graphics-card device that captured
  pictures are drawn on, with what its driver keeps for it, and the last tracks' covers are
  let go 30 s after their last use (two new waits on the Resources page, "Card device" and
  "Covers", 1 s to 5 min). A minute after a stop the process holds what foobar2000 alone
  holds, within 2 MB - it held 88 MB and 98 MB of GPU memory more (measured 2026-12-04).
- Less memory churn while casting, measured on a 2160p cast skipping every 10 s (ours: 181
  to ~85 MB committed, 91 to ~20-30 MB given back): the encoded frames' ring is made once at
  the size the stream will need instead of grown eleven times a session; the sound waiting
  for the picture is kept for a skip's worth instead of made again each skip; the FLAC
  encoder's working memory passes from one stream to the next; the stream server keeps a
  fragment buffer for each of a skip's two connections; a track's cover is never copied.
- The Resources page shows two more parts, "Card device" and "Covers", as they are kept and
  let go.

## 0.0.84

- A skip, a seek or a track change keeps going instead of rebuilding: the picture's frame
  ring and sound buffers are kept between streams (let go only when the picture rests),
  its sound arrives in pieces of one steady size instead of buffers grown again and again,
  and the stream server lends one fragment buffer to each connection in turn instead of
  making a new one. Measured while skipping every 10-15 s at 2160p: page faults -12 %, our
  allocations on warmed streams about 300 a second against 1,500, and the largest
  per-skip memory churn of ours gone.
- A track's cover is read once and shared by the device's artwork and the picture's
  layout (it was read twice), and decoded by one worker for the picture's life; an album's
  next track keeps its cover on screen without a flash.
- What a skip, seek or stop throws away is measured from each stream's own figures and
  never inflated when the device's position cannot be placed (0.0.83 could report 45-154 s
  of sound for one skip).
- The Resources page shows what our code asks of the heap a second (MB asked, not memory
  used), the bytes our copies write a second stage by stage, and the process's page
  faults - each its own kind, never added together.

## 0.0.83

- The sound a visualizer reads for the cast picture is kept for as long as the picture
  wants it, in room that grows only when needed and is let go after a calm: at most
  0.4 MB at 44.1 kHz and 1.6 MB at 24-bit 192 kHz in the tests (was a fixed 4.2 MB and
  18.4 MB), never more than 16 MB.
- Frames are given up (not drawn, not encoded) only when the device would reach them
  before they could be sent, or their sound could not be kept. 0.0.82 gave up every
  frame 10 s behind the sound, though the device still had seconds to go before showing
  it: under a deepening lead at 2160p HEVC Better, 186 frames thrown away where now 45.
- The Chromecast page says what skips, seeks and stops have thrown away since foobar2000
  started - sound and picture made and not played - against the time played. The same,
  with each minute's lead, buffers and delivery delays, goes to
  %TEMP%\foo_out_chromecast-streams.csv (at most 4 MB): what a deep lead costs and what
  the network needs, measured over real listening.

## 0.0.82

- Fixed (0.0.81): with frames on demand the picture's thread spun a whole processor core
  while it waited for the sound its next frame reads - it was told "at once" for frames
  that may not be made yet. It sleeps until sound comes again (0.0.80's processor work:
  0.70-0.72 against 0.71 G cycles a second; 0.0.81 used 2.97).

## 0.0.81

- Fixed: with frames on demand, a visualizer was drawn as soon as the sound for the
  frame's own instant had come - but visualizers read past that instant (the built-in
  Oscilloscope half a second, a spectrum half its window), and what had not come yet
  was drawn as silence: the Oscilloscope's trace went flat for the last fifth of its
  width, a varying amount each frame; spectra were weaker and early. Each frame now
  waits for the sound its visualizer reads, as measured while it draws.
- The events say, at each stream's end, how often the visualizer read past the sound it
  had (or before it), and how far past its time it reads.

## 0.0.80

- With frames on demand, the visualizer now draws the next frame's picture while the
  encoder takes the one before, instead of after it: the picture catches up faster
  after a cast's start (at 1080p, 161-168 frames a second up to 175; at 2160p HEVC the
  encoder alone sets the pace).
- A GDI visualizer's scrolls of part of its window, or up and down, are moved on the
  graphics card by way of a texture of our own, never as a copy of the picture onto
  itself (which made Intel's driver remake a buffer the picture's size every few
  seconds). Whole-window sideways scrolls stay rolled (nothing moved).
- 12 MB less memory at 2160p while casting: the picture's copy in memory (for the
  encoder, when a picture travels through memory) is made only when one does; with the
  picture on the graphics card it was held all cast long for one blank frame at the start.
- The connection to the device keeps its 16 KB read buffer instead of making one for
  each read (a device sends ~5 status messages a second while it plays).
- Each picture stream ends with our allocations a second over it, all our threads (the
  events): a cast's whole way, not only the picture test's part.
- The picture test's cast simulator packages on a thread of its own, as the server
  does: at 2160p HEVC it had stopped feeding sound after its first burst (and with it
  the picture), which also spoiled the audits that use it.

## 0.0.79

- Far fewer page faults and less memory while a scrolling GDI visualizer (the built-in
  Spectrogram) is cast at 2160p: its scroll is no longer copied on the graphics card
  every frame - the picture is kept rolled and put straight as it is handed over, which
  it was anyway. Intel's driver had remade a 17.6 MB buffer for that copy every few
  seconds. In the sandbox, settled: page faults 753-941 a second down to 26-49, private
  memory 779 MB down to 699, at the same processor work.
- Encoded frames are kept one after another in one ring instead of a buffer each: a
  handful of allocations a cast instead of one in every few frames while the picture
  grows, and fragments are written straight from them (one copy of the picture fewer).
  Our allocations while casting: 1-4 a second.

## 0.0.78

- Fixed: at 2160p on a screen narrower than the picture's visualizer area (a 2560-pixel
  laptop screen, a 3600-pixel area), visualizers drawn with Windows' GDI - the built-in
  Spectrogram, and the built-in Spectrum, Oscilloscope and Peak Meter with Direct2D off -
  drew only the part that fit on the screen: the right quarter or third stayed black or
  stale. They now draw their whole width, at full resolution.
- Far fewer memory allocations while a picture is cast: buffers for sound, spectra and
  encoded frames are kept and reused instead of made anew every frame (in the sandbox,
  525 a second down to 18). Kept buffers are bounded and let go when the picture stops.
- The Resources page builds what it shows once a second instead of twice.

## 0.0.77

- The quality-mode guard now predicts instead of stepping: it learns, as frames come out,
  how much each kind of frame (keyframes, and the rest) shrinks per quantiser step, and
  goes straight to the finest quantisers that fit - keyframes a little finer than the
  rest, but never one so heavy it fills the buffer. A picture that gets heavier is
  brought under in a frame or two (was eight to ten).

## 0.0.76

- A picture in "quality" mode is now kept under its stream's ceiling by the component
  itself, frame by frame: when it is too heavy, the encoder's quantiser is raised a step
  at a time, and let down again when the picture lightens - no restart, no hiccup. If
  even the coarsest quantiser is not enough, every other new picture is held (shown a
  frame longer) until the stream fits again. Both are counted on the Video page and said
  in the events.

## 0.0.75

- Fixed: a picture stream could be far heavier than the device can take (2160p60 HEVC in
  "quality" mode sent 70-120 Mbit/s and played in fits every second and a half). Every
  picture stream now says its codec level and stays under four fifths of that level's
  bitrate in every rate mode (32 Mbit/s for 2160p60 HEVC). A warning shows if an
  encoder does not keep to it.
- The thread that sends the stream to the device no longer runs in Windows' efficiency
  mode when it carries a picture.
- Resources page: our own processor use, heap and allocations beside the process's;
  ages in seconds, minutes or hours; columns sized to fit; only rows that changed are
  repainted.
- For developers: the ceiling can be set (foo_out_chromecast.picture_ceiling_kbps,
  unlisted; 0 = the level's).

## 0.0.74

- Fixed: after a picture failed once, a device kept getting sound alone even when
  another visualizer or format was chosen (until "Send picture" was switched off and
  on). A failure now only holds for that visualizer and format on that device.

## 0.0.73

- Lighter while casting: the figures for the Video and Render pages are only prepared
  while one of those pages is open (and once when a picture starts or stops), and what
  a page is given is a seventh of the size.
- The Video and Render pages repaint when something changed, not every second.
- Resources page: each chart's range is two small numbers beside it instead of a line
  below.

## 0.0.72

- Smaller: the package is a sixth lighter (2.39 to 1.99 MB; each DLL 200 to 400 KB
  less). The C runtime is taken from Windows (it is
  part of Windows 10 and later, and foobar2000 uses it too); the C++ library stays
  built in, so the component still does not depend on which Visual C++ runtime a
  foobar2000 installation ships.
- The Video page's data is set up when first needed, not when foobar2000 starts.
- For developers: foc_perf.py records whether the computer was on mains or battery
  with every cast and start.

## 0.0.71

- Video page: the frame size and quantiser charts show the frame types in one chart,
  each bar shared among them by colour (P at the bottom, IDR on top, with a key), and
  have twice as many bars: frame sizes two to a doubling, quantisers by twos.
- A bar's number is centred over it and shown wherever it does not run into another.
- For developers: an unlisted switch tells the device a stream is live instead of
  buffered (foo_out_chromecast.stream_live; audited on a Chromecast Ultra: no
  difference in when it starts or stalls); tools/size/size_by_feature.py says what a
  release's DLL is made of.

## 0.0.70

- The timing charts on the Video page and the delay chart on the Chromecast page no
  longer look wrong: a chart's bars cover a longer time than its marks (min, med, p90,
  p99, max are of the most recent values), so a bar could stand to the right of "max".
  Now the recent values are the solid part of each bar and older ones the faint part,
  and the older values' own extremes are marked "low" and "peak".
- Marks that fall close together all keep their labels: each has a short tick where
  its value is and a line to its label beside its neighbours'.
- A bar's count of 10,000 or more is written short (13k), so the tallest bar has its
  number too.

## 0.0.69

- Playing again after a stop starts about 1.8 s sooner (4.4 s to 2.5 s on a Chromecast
  Ultra with a 1080p60 picture). The device's session - the connection and the receiver
  running on the device - is now kept for 30 s after playback stops, so the next start
  has no receiver to launch. Until then the TV stays on the receiver's screen; after
  it, or when foobar2000 closes or another output or device is chosen, the receiver is
  closed as before. The wait is "Session after a stop" on Preferences > Playback >
  Output > Chromecast > Debug > Resources (none: closed with the stop, as before).
- The waits on that page say what they are for: "Picture, no stream", "Picture after a
  stop", "Session after a stop", "Visualizer idles".
- For developers: every start's notes say what the device reports of its TV (active
  input, standing by, or that it does not say); foc_perf.py restart is the regression
  test of a stop and a start again.

## 0.0.68

- New page: Preferences > Playback > Output > Chromecast > Debug > Resources. What the
  component holds right now, part by part and why; the last minute as lanes over one
  time axis with the process's processor, memory and handles under them; every change
  as it happened.
- The waits that decide when a part is let go are on that page and can be changed while
  it runs: how long the picture is kept with no stream (15 s), how long after playback
  stopped (none, as before: foobar2000 closes an output at a stop, and the picture went
  with it), and when the hosted visualizer idles (3 s).
- A picture kept with nothing to do no longer wakes once a second.
- For developers: every change of a part's state is an ETW event (Holding);
  foc_perf.py takes --set NAME=VALUE for any unlisted number (a wait, for one).

## 0.0.67

- A cast with a picture is told to play when the device has been handed 3 MB of the
  stream (and a second of sound and picture both), not two seconds of it: on a
  Chromecast Ultra, whether a start stalled went by the megabytes it held when it
  began to play, not by the seconds they were (43 starts). 1080p60 at 8 Mbit/s 0 of 8 stalled and at 4 Mbit/s 0 of 5 (there two seconds would have been 1 MB); 2160p60 HEVC 1 of 5, holding 6.7 MB
- For developers: foc_perf.py starts keeps what the device had been handed at "play";
  foc_perf.py fit sets it against the stalls.

## 0.0.66

- At a cast's start, sound and picture now travel together in short pieces (they went
  as the sound's rush with the picture behind it in pieces of megabytes). The device
  is told to play once two seconds of both have been delivered, as in 0.0.65: the
  start is clean and takes 2.3-2.9 s with a picture. Shorter was tried and stalls.
- Seeking again soon after a seek costs less: after a start, a seek or a skip the
  device is kept 5 s ahead and deepened to the full buffer (20 s) while playback stays
  steady. A seek used to throw away 20 s of encoded sound and picture every time.
- For developers: foc_perf.py starts and seeks - regression tests of a cast's start
  and of what a seek throws away, on a real device; the start's and the buffer's rules
  as unit tests.

## 0.0.65

- Fixed: with a picture, the device often stopped to buffer right after it began to
  play (in half of the starts at 1080p60 on a Chromecast Ultra over Wi-Fi). It was
  told to play once two seconds of sound had gone out, while the picture - made behind
  the sound at a start, and sent in fragments of megabytes - was not there yet. It is
  now told to play when two seconds of sound and of picture have been delivered: no
  stall in twelve starts. A start with a picture takes about a second longer for it
  (2.3-2.8 s; the starts that stalled were no sooner); sound alone starts as before.
- A stall right after a start now explains itself: what was sent, how long each send
  took and what the device reported, in the first seconds after the load.

## 0.0.64

- The Video and Render pages say which encoders were passed over and why ("Picture:
  passed over - NVIDIA HEVC Encoder MFT could not be created (0x...)"), beside the one
  in use: a picture that quietly went as H.264 because no HEVC encoder started can be
  seen for what it is.
- A graphics card's device is made before its encoder is asked for (a second card that
  is asleep is woken first).
- With a picture, "Update screen on track change" no longer starts a new stream at
  every track: the picture is the screen.
- Every dropped stream says what was thrown away with it ("Dropped with the stream: 20.1
  s of sound and picture made and not yet played").
- For developers: foc_perf.py cast - a real cast to a device, near-silent, audited.

## 0.0.63

- The first cast of a run no longer waits about 22 ms between its header and its first
  sound: Windows' QoS library is loaded as the stream server starts, not when the
  first stream marks its connection.
- Render page: "Held now" - what the component holds of a cast's things (hosted
  visualizers, shared textures, watched surfaces and so on); after a cast, nothing.
- For developers: one tool, tools/soak/foc_perf.py (gate, audit, matrix, threads,
  verdict, summary; --plan, --dry-run) in place of the bash scripts; a cast's start
  says what is still held from before ("Held at a cast's start: ...").

## 0.0.62

- Sound: FLAC and 24 bits are the defaults. 16-bit music costs no more in the 24-bit
  stream - the encoder leaves its unused bits out (a minute of it: 5.4 MB before,
  2.8 MB now, as in a 16-bit stream) - and files of either depth at one sample rate
  play on in one stream, each exact. "Send 16 bits" (Advanced) is for a device that
  cannot play 24; foobar2000's own "Output format" no longer applies to the device.
- The volume slider sets the device's volume by default: the stream is not scaled, and
  a change acts at once. (Advanced, as before, to have the slider scale the stream.)
- Lighter at the player's start: Windows' QoS library is loaded when a stream first
  connects (three libraries fewer for a player that does not cast).
- Render page: how often and how long threads waited for each other's locks.
- For developers: the performance gate (tools/soak/perf_gate.sh, --plan, --dry-run) -
  what the component costs at the start, installed, casting and after a cast, with
  and without it, against a kept baseline; whose threads cost what, by component
  (threads.ps1 | by_component.py).

## 0.0.61

- Fixed: every cast whose pictures stay on the graphics card ("zero copy") left 12-16 MB
  of the card's memory behind until foobar2000 was closed. The shared textures are now
  made by the device that reads them and opened by the one that draws - the other way
  round, Intel's driver never frees them. Six casts in a row, every visualizer: the
  card's memory grew 12.4-15.6 MB a cast before, 0.0-0.6 MB now.
- Fixed: two handles a cast left behind by the visualizer's drawing threads (their
  timers), and a resting picture kept its last picture and buffer until replaced.
- The Codec page's Apply restarts a playing cast where it is (a moment of silence),
  instead of waiting for the next seek or track; "frames on demand" is followed from
  the next stream; the accent color follows the theme without a preview open; a
  visualizer's own settings, changed in the preview, reach the running cast.
  (Built; not yet proven on a device.)
- Render page: "Setting up and letting go" - what each part of the picture took to
  start and to end (last, longest, times), and how long the gaps between streams
  were. The same as ETW events (LifeStage, StreamGap).
- Devices remember when they were last seen on the network (nothing is hidden yet).
- For developers: tools/soak/state_audit.sh (what the player costs in each state, with
  and without the component), handles.ps1 (handles by kind), the leak matrix keeps
  each cast's stage times; FOC_SETUP_COSTS=1 times each stage without the player.

## 0.0.60

- New page: Preferences > Output > Chromecast > Render - how the cast picture is being
  made right now. The route as boxes (visualizer, where its picture is taken, how it
  goes on, layout and conversion, encoder) with the whole copies of the picture on
  that route; a bar of what each step takes against the frame's time; the steps as a
  table (median, 99th, thread); what the hooks saw and kept; the decisions taken on
  the way; and suggestions from the figures.
- OpenGL visualizers: drawing straight into the shared picture (one copy on the card
  less) is built, but the Intel driver here refuses it, so pictures go as before; it
  stays off until it has been measured on a card that takes it.
- Fixed a leak with OpenGL visualizers (projectM): about 5 MB of memory and 9 MB of the
  graphics card's memory a cast - what was registered with OpenGL for its pictures was
  not let go of when the visualizer deleted its context. Four casts in a row: 289 ->
  302 MB before, 286-293 MB now.
- Known, found tonight and not yet fixed: every cast whose pictures stay on the
  graphics card ("zero copy") leaves 12-16 MB of the card's memory behind until
  foobar2000 is closed (as old as that route). The cause is known;
  with zero copy off nothing is left.
- For developers: the leak matrix (tools/soak/) - every visualizer, route and mode,
  casts in a row, with what the process holds after each; and a test that halves a
  graphics-card leak down to the part it is in (tests/test_card_memory.cpp).

## 0.0.59

- Fixed a leak as old as the graphics-card routes: every cast with a Direct3D
  visualizer (the Spectrum Analyzer) left about 30 MB and 70 handles behind - the
  textures kept for its pictures, and with them its whole graphics device, were never
  let go of. Five casts in a row: 101 -> 209 MB before, 71-77 MB now; the first cast
  costs 21 MB instead of 46. OpenGL visualizers' textures are let go of likewise.
- Frames on demand are how the cast picture is made unless switched off (Advanced >
  Chromecast output > "Cast picture: frames on demand").

## 0.0.58

- The encoder has a thread of its own. Handing a picture over made the picture thread
  wait for the encoder and then build the frame with it (1.5-2.2 ms a frame, up to 12 ms
  at 2160p); now the next picture is made meanwhile. Sandbox, back to back: the picture
  thread's hand-over 1.52 -> 0.02 ms a frame at 1080p, catching up 11-12% faster. (Video
  page: "encode" is now the picture thread's own share of it.)
- Making the picture never takes a processor from foobar2000's user interface: the
  picture's threads (picture, visualizer copy, encoder) run just below normal priority.
  Measured in the sandbox: the interface answers as fast while a 2160p picture is made
  as while only playing (under 1.5 ms at the median, never as long as a frame).
- Frames on demand: a visualizer's short pauses back off (fewer wakes; catching up
  196 -> 247 frames a second with the Spectrum Analyzer).
- Fixed on the way: frames that came out of the encoder last were not taken when a
  stream ended.

## 0.0.57

- The encoder's speed is Faster unless chosen otherwise (it was Balanced). Measured
  first: at the bitrates used, no speed gives a visibly better picture (all 55-68 dB
  against the source, on the Spectrum Analyzer and on projectM, at 1080p and 2160p),
  and at 2160p60 Faster halves the HEVC encoder's load. A speed already chosen on the
  Codec page stays as chosen.
- Tests for the rules by which frames on demand are asked for, taken and held.

## 0.0.56

- Visualizers that paint with GDI (the Spectrogram, seekbars): their pictures stay on
  the graphics card. Only what was painted is uploaded - one column, for a scrolling
  spectrogram - and the scroll is done on the card; the whole picture is no longer
  copied, compared and uploaded for every frame. Sandbox, Spectrogram: taking a picture
  1.15 -> 0.30 ms, the layout's upload 0.77 -> 0.11 ms, foobar2000's CPU 11.6 -> 6.6 s
  over the test; the same picture.
- OpenGL visualizers on a graphics driver that cannot hand pictures to Direct3D: read
  through pixel buffers, asynchronously (the visualizer never waits for the card),
  instead of by reading the window.
- New, off unless ticked: Advanced > Chromecast output > "Cast picture: frames on demand
  (experimental)". The cast asks the visualizer for each frame (0.0.55).
- Measured, nothing to change: the encoder hand-over is Intel's encoder building and
  submitting each frame on our thread (its driver and runtime, and the system calls
  under them: 80% of the time); it is not a copy.

## 0.0.55

- OpenGL visualizers (projectM): pictures are taken where the visualizer presents them
  (its SwapBuffers), handed to Direct3D on the graphics card without leaving it. In the
  hosted copy projectM had delivered no pictures at all. Its presents no longer wait for
  a screen nobody sees (28 ms of every frame): sandbox, 0 -> 49-65 pictures a second.
- A visualizer that draws on its copy's own thread started up to 5 s late after a pause
  (the end of idling waited behind the very hold it was to end). It is told at once.
- The copy's message loop no longer starves when a visualizer keeps asking to be
  painted from its own painting.
- Cast picture: the layout no longer copies each of the visualizer's pictures before
  converting it (it reads the shared texture where it is): one graphics-card copy less
  per picture on every card route.
- Cast picture: a visualizer's picture whose bytes are red first (as Direct3D and OpenGL
  visualizers may hand over) is set into the layout by the conversion like any other.
- Built, not yet used for casting: frames on demand. The pipeline asks the visualizer
  for each frame - its clocks (the stream's time, and the counters it times its own
  motion by) stand at that frame's time, it draws one picture, and is held until the
  next. Sandbox, every route (Direct3D, Direct2D, GDI, OpenGL, memory): 175-245 frames a
  second while there is sound ahead, then every frame its own picture (61 of 61, where
  the live clock takes 42-60), drawn for exactly its time. Picture test only for now
  (unlisted setting foo_out_chromecast.video.picture_test_stepped).
- The log says how each hosted visualizer paces itself ("Timing: a visualizer set ...").

## 0.0.54

- Cast picture: the conversion to the encoder's format (NV12) is drawn by the graphics
  card's 3D engine - a small shader, compiled when the component is built - instead of
  its video processor, which held the picture thread ~0.7 ms a frame on Intel. Sandbox:
  the conversion 0.3 -> 0.02 ms of the thread's time a frame, the picture thread's cycles
  -22%; the card's picture is now exactly the in-memory conversion's. The video
  processor stays where the shader cannot be used.
- Cast picture with the layout: the visualizer's picture is set into the layout by that
  conversion instead of being drawn there by Direct2D; a frame where only the visualizer
  changed needs no Direct2D work at all (~60 us less a frame).
- Video page: the encoder hand-over in its steps (wrapping, waiting, giving, taking).
  Measured with it: nearly all of it is the encoder's own ProcessInput (~1 M cycles a
  frame on Intel), unchanged by anything tried.
- Video page: histogram axes in the smaller font, and a label that would run into the
  one before is left out (the sync axis was unreadable).

## 0.0.53

- Cast picture: foobar2000's built-in visualizers that draw with Direct2D (Spectrum,
  Oscilloscope, Peak Meter, with hardware acceleration) now draw straight onto the
  encoder's graphics card: their window target is a proxy over a texture there. Before,
  each picture was read back from the card and uploaded again. Sandbox: foobar2000's CPU
  20-30% lower with them (Spectrum 6.2 -> 4.4 s over the test, Oscilloscope 8.5 -> 6.8,
  Peak Meter 4.4 -> 3.1); taking a picture ~1 ms -> 0.2 ms; frames pixel for pixel the
  same. If the proxy cannot be made, the window target is used as before.
- Video page: latency and sync. How old a new picture is (since the visualizer finished
  it) when it is taken, when its frame leaves the encoder, and when it is sent; and how
  far the time it was drawn for is from the middle of its frame's time on screen.
  Histograms with min, median, p90, p99, max. Sandbox, 1080p60, medians: taken 6-8 ms,
  out of the encoder ~20 ms, sent ~0.5 s (frames wait for their one-second fragment),
  sync +0.4 ms.

## 0.0.52

- Chromecast preview: paints on the display's refreshes (a precise timer kept to the
  screen's own timing) instead of a 33 ms window timer, which Windows rounds to 31 and
  47 ms by turns - the uneven pacing on the PC's screen. It no longer waits for the
  display on foobar2000's main thread. Its visualizer copy draws one picture per
  painted one, timed to be ready for it (it drew up to twice as many). Sandbox, preview
  open and playing: foobar2000's CPU 1.78 -> 1.22 s in 10 s; the copy's thread 334 -> 172
  M cycles a second, kernel time 33 -> 12 ms a second; the graphics driver's thread
  half as busy.
- Chromecast preview: with nothing playing for 3 s its visualizer copy idles (a picture
  every 5 s, no 1 ms system timers). It drew at full speed while the preview was open,
  stopped or paused (sandbox: 280 M cycles a second for nothing).
- Cast picture: the layout is drawn only where it changed (the visualizer's place per
  picture, the times per second, the bar per pixel of progress, the rest per track):
  drawing time about halved at 1080p and 2160p, pixel for pixel the same.
- Each hosted visualizer keeps its own picture rate (the preview and the cast set one
  shared rate for each other).
- Fixed: closing foobar2000 could hang in the graphics driver (seen once in the
  sandbox, a preview open): graphics objects kept for the visualizers' pictures were let
  go while the process ended. They are let go at quit now, while the driver still runs.

## 0.0.51

- Fixed: memory leaked whenever the cast picture stopped. The video encoder was never
  shut down, so each one kept its graphics device and surfaces: about 63 MB every time
  a picture ended (after 15 s without a stream, a change of format or visualizer, a
  failure). Measured over 28 encoders: 1756 MB kept before, none growing now.
- Network changes: a stream the device had been playing that fails (a VPN coming or
  going, another network) is loaded again from this computer's address as it is now,
  up to three times in two minutes, instead of stopping playback; the device resumes
  after the seconds it had buffered. When this computer's address toward the device
  changes, the connection to the device is made again. The firewall message is now
  only for a stream the device never fetched.
- New page: Playback > Output > Chromecast > Codec. The cast picture's codec (H.264 or
  HEVC), size, frames a second, layout and zero copy move there from Advanced (values
  kept), with the encoder's tunables: rate control (constant bitrate, variable bitrate,
  or quality), bitrate, quality, speed (faster, balanced, better), keyframe interval
  and reference frames. It shows what this PC's encoder took for the last picture.
  Changes apply from the next stream.
- Video page: HEVC's P frames, which Intel codes as B slices referring only to earlier
  pictures ("GPB"), count as P.

## 0.0.50

- Fixed: with "Update screen on track change" off (tracks joined into one stream), the
  cast picture's elapsed time kept counting from the track before (the TV showed 8:04 of
  4:16). It now starts again from 0:00 on the frame where the new track's sound begins,
  and the title, length and cover change on that frame. A seekbar visualizer on the cast
  picture is told the position in the track.
- HEVC: the cast picture can be HEVC (Advanced: "Cast picture: HEVC"), for devices that
  play it (Chromecast Ultra, Chromecast with Google TV, TVs with Cast built in). On the
  layout's still parts it is steadier than H.264 and uses far fewer bits (sandbox 1080p60
  at 8000 kbit/s: 2.65 against 6.69 Mbit/s). It plays 2160p60 within the Chromecast
  Ultra's limits; H.264 above 1080p does not (the Video page's events say so). Without a
  hardware HEVC encoder the picture is H.264.
- A visualizer that crashed foobar2000 while cast is not hosted again until it or this
  component changes; the crash report and minidump are kept.
- Audio Lens Seekbar casts (it asked for playlists; its copy gets an empty set).
- A stopped picture costs nothing: 15 s after the last stream the picture's thread ends,
  and the next one starts fresh (~130-200 ms, hidden behind the device's own start). A
  paused one draws a picture every 5 s.
- The picture thread wakes when the next frame is due (169 wakes a second at 60 frames,
  was 325).

## 0.0.49

- Fixed: with "Skips stay in the device's queue" every skip stopped playback with
  "Output interrupted": the end of the item our skip replaces was taken for somebody
  stopping playback on the device. (Experimental setting; to be confirmed on the TV.)
- Nothing of ours wakes for nothing. After casting with nothing playing, our threads
  woke hundreds of times a second and the hosted visualizer kept drawing at full rate
  (~1 G cycles a second, measured on a user's PC). Now a visualizer copy's thread sleeps
  until something is due; with no sound for 3 s the hosted visualizer idles (a couple of
  pictures a second, released at once when sound returns, no 1 ms timers meanwhile); the
  picture thread sleeps too. Sandbox: the hosted visualizer 137-175 -> 11 wakes a second,
  ~200 -> 8 M cycles a second; the picture thread -> 1.5 wakes a second. Casting is
  unchanged. Our threads are named.
- Fixed: the Spectrogram in scrolling mode cast as a single vertical bar of pixels; a
  visualizer's scrolling now moves its picture as it does on screen.
- Video page: every stage of making a picture is a histogram with exact marks (min, med,
  p90, p99, max), as the Chromecast page shows delivery delays: between the visualizer's
  pictures, taking a picture, the layout's steps, conversion, encoder hand-over.

## 0.0.48

- The cast picture is now the preview's layout: the visualizer above; the cover, the
  title-format lines (title, artist, album, details, label, audio figures), elapsed and
  total time and a progress bar below. Composed on the encoder's graphics card around
  the visualizer's latest picture (straight from the card when it stayed there); the
  visualizer is hosted at the size of its place. Elapsed time follows the picture's own
  time in the stream (after a seek, from where the seek went). Needs zero copy and a
  hardware encoder; otherwise the visualizer alone, as before. Advanced: "Cast picture:
  cover, text and progress" (on; off: the visualizer alone, full size).
- The preview and the cast now draw the layout with the same code.
- Measured (sandbox, Spectrum Analyzer, 30 s): composing and converting a picture takes
  1.0-1.2 ms (median of each second's longest), at most 1.6-2.8 ms; no frame with the
  visualizer's place empty (a first version had 1-4 a run, at whole seconds).

## 0.0.47

- Zero copy: a visualizer that draws with Direct3D on the encoder's graphics card (the
  Spectrum Analyzer) hands its pictures over on the card; the card converts them to
  the encoder's format (exactly the in-memory arithmetic, checked pixel by pixel) and
  the encoder takes them there. Nothing is copied to memory. Measured (sandbox, cast
  simulator, 30 s, same build with the switch off/on, twice each): foobar2000's CPU
  over the test 16.2-17.1 s -> 13.8-14.0 s; copy on the visualizer's drawing thread
  1.4 ms -> none; conversion 1.2-1.3 ms -> 0.5-0.7 ms; hand-over to the encoder
  1.6-1.9 ms -> 0.65-0.7 ms; longest held frame 0.18-0.22 s -> 0.05 s.
- Other visualizers' pictures (Direct2D, GDI, window reads) go to the encoder as
  textures too (uploaded once); hardware encoders are found card by card.
- Fixed: an encoder that settled its output format mid-stream was asked for a frame
  again too early and the picture stopped ("The encoder stopped answering").
- New in Advanced: cast picture height (720/1080/1440/2160), frames a second, bitrate,
  and "keep on the graphics card (zero copy)" (on; off sends every picture through
  memory, should a graphics driver not cope).

## 0.0.46

- Fixed: the first seconds of a cast (and after a skip) were a slideshow - the
  picture started 2 s late and showed about one new picture a second for ~6 s. The
  visualizer's clock ran ahead before the stream's first sound and was then held for
  seconds. Now it stands still until the sound comes, the picture starts at 0, and a
  cold start catches up by running at most 1.5x (never jumping). Measured with a cast
  simulator: 34-55 new pictures a second from the first second (was 1-3), longest
  held frame 0.07-0.2 s (was 1 s); full rate about 5 s sooner.
- Changed: while catching up, pictures are taken faster and visualizers that pause
  briefly between frames are asked to draw as fast as they can (built-in Spectrum:
  51-55 new pictures per second in the first seconds).
- Changed: the first fragments of a stream are small (a quarter, then half a
  second), so the device has something to start on sooner.
- Added (Advanced, off by default until checked on a device): "Skips stay in the
  device's queue (faster start; experimental)" - a skip plays as an item of the
  playing queue instead of a fresh load.
- The visualizer keeps 12 s of sound (was 4).
- Tests: the picture clock, frames matched to their pictures, the start timeline, the
  cast messages and the skip decision (96 tests).
- Test aids (unlisted settings): a cast simulator in the picture test with per-second
  figures; a copy of exactly what is sent to the device.

## 0.0.45

- Fixed: the first seconds of every song stuttered (the picture jumped, then ran 10%
  fast for 5-10 s). A new song's sound arrives in a burst, and the picture chased it.
  For a song that follows another, the picture now runs at real time and may trail the
  burst by up to 3 s (the device plays it only after the song before has ended); at
  most 2% faster beyond that, a jump only beyond 6 s. The first song of a cast still
  stays close to the sound, since the device plays it almost at once. Measured on a
  TV, three songs back to back, twice: no stalls.
- Video page: how the last cast started, in ms after the LOAD: the device's request,
  header sent, first sound, first picture, first frame the visualizer drew, playing;
  and each time the device stopped to wait for data after it played (also in the
  console). Measured: playing about 0.7-0.9 s after LOAD without a picture, 1.1-1.5 s
  with one; the visualizer's own picture is on its way within 50-500 ms.

## 0.0.44

- Faster: the picture's color conversion (to the encoder's NV12) uses AVX2 where the
  processor has it, else SSE4.1, else plain arithmetic, all with identical output
  (tested byte for byte). Measured at 1080p: about 0.5 ms a picture in the pipeline
  (was 8 ms); SSE4.1 about 1.3 ms, plain about 4 ms.
- Faster: a picture is handed from the visualizer to the encoder by swapping buffers
  (8 MB less copied per picture), and copied in without holding up the encoder side.
- Changed: pictures are taken only as often as the cast needs (60 a second), however
  often the visualizer draws.
- Fixed: with the display off, the screen locked or the window not composed, a
  visualizer whose wait for the screen returns at once no longer spins: it is held to
  two draws per picture (presents, DwmFlush, compositor clock).
- Changed: the visualizer is never told it cannot be seen (DXGI occlusion status,
  session and power notifications are accepted and never sent).
- Fixed: a visualizer whose graphics device was lost (removed, reset, hung) is made
  again instead of staying frozen.
- Fixed: components that keep files beside themselves (projectM's presets) find them:
  the copy reports the installed component's path.
- Changed: copies that make their DXGI factory with CreateDXGIFactory or
  CreateDXGIFactory1 are captured too.
- Fixed: the Waveform minibar crashed foobar2000 when hosted ("Service duplicated"):
  for a kind of service the copy offers itself, it saw both its own and the installed
  original's. The original's are now left out of what the copy sees.
- Fixed: at the end of a stream the sound waited up to 3 s for the last frames of the
  picture (seen on the Video page as one 3000 ms wait). The last picture now stays on
  screen to the end of the sound, without waiting.
- Changed: a keyframe at least every 2 s of the stream's time, however many pictures
  were held (the encoder alone counted only the pictures it was given: up to 5 s).
- Fixed: a stream's header no longer waits for that stream's first keyframe: the
  encoder's parameter sets are learned once (a blank keyframe as the picture starts,
  ready after about 180 ms) and given to every new stream up front.
- Changed: a connection that starts part-way, or that lost frames, asks for a
  keyframe at once instead of waiting up to 2 s for the next one.
- Fixed: the Waveform minibar's picture was never used: it paints into a child window
  smaller than the frame. Painting now goes into one frame-sized picture per hosted
  window, each window at its place. Measured: 35-39 new pictures a second.
- Video page: when the encoder was ready and when the first picture came.
- Picture test: the copy is told the playing track, as for a cast.
- Tested on a desktop that is never shown or composed (as while locked or with the
  display off): pictures keep coming.

## 0.0.43

- Fixed: the cast picture froze while other windows covered foobar2000. The Spectrum
  Analyzer stops drawing while it believes its window is covered, and it counted our
  own hidden windows as covering it. The hosted copy now hears that nothing is on top
  (GetTopWindow) and our hidden windows are passed over (transparent); the built-in
  visualizations' WindowFromPoint check is answered the same way. Measured with the
  hidden window pushed under other windows: 60 new pictures a second throughout.
- Fixed: foobar2000 was slowed down by Windows while casting (no local sound and a
  covered window mean efficiency cores and 15.6 ms timers). While a visualizer is
  hosted, foobar2000 opts out of power throttling and asks for 1 ms timers.
- Changed: the built-in visualizations are captured where they draw instead of by
  reading the window. Direct2D ones (Spectrum, with Display > Visualisations >
  hardware acceleration on) at EndDraw; GDI ones (Spectrogram) at EndPaint. Measured,
  Spectrogram: about 1 ms a picture (was 33-100 ms, up to 5.8 s), 60 new pictures a
  second (was stalling).
- Changed: a picture that did not change is not encoded again; the frame before stays
  on screen (one refresh every half second). The sound never waits for the picture,
  and frames that are late are given up before encoding, not after.
- Changed: the encoder runs in low-latency mode and its frames are collected on every
  pass, so a rarely changing picture never waits inside it.
- Fixed: a swap chain or factory re-created at an address used before was no longer
  captured.
- Video page: shorter capture lines; unreadable pictures, failures, and the "on top"
  questions shown.

## 0.0.42

- Fixed: the cast picture froze for good once foobar2000's window was minimized (the
  Spectrum Analyzer stops drawing while it believes foobar2000 is minimized). The
  hosted copy now has a main window of its own that is never minimized, foobar2000's
  "is the UI visible" is always yes for it, and its questions about its windows
  (minimized, visible, cloaked) are answered "shown". Measured: 60 new pictures a
  second before and after minimizing (was 1-2 a second after).
- Changed: the hosted window is registered before the visualizer is created, so its
  first questions are answered the same way.
- Video page and trace (PictureSecond): presents, pictures taken, unmatched, and the
  visualizer's window questions with how many answers were changed.

## 0.0.41

- Fixed: the cast picture froze or stuttered. The Spectrum Analyzer stopped drawing
  after a second because its hidden window reports itself cloaked; hosted windows
  now report "not cloaked", and Present's "occluded" is not passed on.
- Changed: pictures are taken where the visualizer presents them, on the graphics
  card (about 1 ms each, was 16-41 ms reading the window). Measured: 60 pictures a
  second, 1790 of 1796 frames new, frame timing exactly 1/60 s.
- Added: Playback > Chromecast picture test. Makes the cast stream from whatever is
  playing, through any output, for 30 s, into
  %TEMP%\foo_out_chromecast-picture-test.mp4. No device needed.
- Video page: picture capture figures (presented, taken, longest take, cloak
  questions, occlusion hidden); frame types labeled IDR / I (non-IDR) / P / B;
  axis labels no longer overlap; US spelling.
- Known: the picture is still the visualizer alone (no cover, text or progress);
  format is fixed at 1080p60 H.264, 8 Mbit/s.

## 0.0.40

- Added: Preferences > Playback > Output > Chromecast > Video. A live page for the
  cast picture: frames made, read, different and repeated each second; distance
  behind the sound; the sound's waits for the picture; the visualiser's clock as it
  saw it; read-back, colour conversion and encode times; bitrate (video and audio);
  frame types, sizes and quantiser; keyframe intervals (also as heat maps over
  time); what was sent; and recent decisions and failures.
- Fixed: the Chromecast page clipped its lower half once events appeared. Both
  pages now scroll (wheel or scroll bar).
- Fixed: after the picture failed, turning the switch on again could still give no
  picture: the failed pipeline was reused. It is now replaced.
- Fixed: the sound's wait for the picture was counted as network delay, which
  deepened the device buffer lead (to 60 s in one run) and slowed the picture
  further.
- Changed: turning the picture on or off, or choosing another visualiser, applies at
  once (the stream restarts where it is) instead of at the next stream.
- Changed: the visualiser's clock runs smoothly (a steady speed, never backwards)
  instead of being set frame by frame; the preview and cast picture use the theme's
  highlight colour instead of a fixed blue.
- Added: trace events PictureDecision, PictureStart, PictureFailed, PictureStream and
  PictureSecond (once a second while a picture is made).
- Known: reading each picture from the visualiser's window takes about 16 ms, so
  about half the frames repeat the one before; to be replaced by capture on the
  graphics card. Format (1080p60 H.264, 8 Mbit/s) cannot be changed yet.

## 0.0.39

- Fixed: the cast picture moved in jerks ("staccato" bars). foobar2000 hands the
  sound over in bursts, and frames were made in bursts as it arrived, each showing
  whatever the visualiser had last drawn; the visualiser's picture was also read only
  30 times a second. Frames are now made at a steady pace half a second behind the
  sound that has arrived, the visualiser's clock is set to each frame's own time, and
  its picture is read 60 times a second. While the device's buffer is first filled
  (much faster than real time) the picture still repeats.

## 0.0.38

- Added (experimental, off unless turned on): the visualiser's picture is cast with
  the sound. Right-click the Chromecast preview and tick "Send the visualiser's
  picture to the Chromecast"; it applies from the next stream (play, seek). The
  visualiser chosen there is run as a private second copy, its pictures are encoded
  as H.264 (1080p, 60 frames a second) and sent in one stream with the sound as
  lossless FLAC. Limits of this first version: the picture is the visualiser alone
  (no cover, text or progress yet); it is drawn in real time, so it repeats while
  the device's buffer is first filled; stereo or mono only; it costs a good deal of
  processor time and memory; a crash inside the visualiser is a crash of foobar2000.
  If the picture cannot be made, the sound goes on without it and that device gets
  no picture until the switch is turned on again.
- Added: the preview can draw the visualiser "as the cast will" (right-click), through
  the same private copy, composed into the picture.
- Unchanged: with the switch off, streams are made and sent exactly as before.

## 0.0.37

- Added: "Chromecast preview" (View > Visualizations, or a panel in a layout). It
  draws the picture that visualiser casting will send - cover, text from
  title-formatting scripts, elapsed and total time, progress - live from what is
  playing, with any output device. Right-click chooses a visualiser to stand in it
  (set up through its own right-click menu; the settings are kept) and a resolution
  to simulate; the waveform minibar is used as the progress bar when installed. A
  built-in spectrum and a plain bar are the fallback. Not yet connected to casting.
- Changed: a stream with a video content type is described to the device as generic
  media, not as a music track, so that the device shows its picture. Audio streams
  are described as before.
- Internal: the status page's ten-minute histories are kept in the shared
  rolling-series primitive, and its drawing has moved to `charts.h` for the coming
  video pages to share. The page should look and read exactly as before.
- Added (not yet used by the component): fragmented-MP4 packaging for H.264 with a
  lossless FLAC track, and statistics over time (bitrates, frame types, keyframe
  gaps). An H.264 + FLAC file made this way played with picture and sound on a
  Chromecast Ultra.

## 0.0.36

- Internal: the delivery-delay histogram is rebuilt on a shared rolling-counts
  primitive (`rolling_counts.h`), which the coming video statistics use as well.
  No change in behaviour.
- Added (not yet used by the component): an encoder catalogue, a frame-type reader
  and a video statistics collector under `src/core/video/`.

## 0.0.35

- Changed: a fresh stream is loaded paused and started once two seconds of it
  have been sent (or after five seconds), so the device does not start on the
  first bytes and then stop to buffer. Trace event `StartReleased`.

## 0.0.34

- Added: trace events for cover art (`ArtLoaded`: size and lookup time;
  `ArtServed`: size, wait, transfer time).
- Build: the CI's actions are pinned to commits, and the LLVM archive is checked
  against its published SHA-256 before use.

## 0.0.33

- Changed: audio is sent (or encoded) straight from the stream's buffer; the copy
  into a separate send buffer is gone. The sender is shown a view of what it may
  send and releases it afterwards.
- Changed: the per-sample loops promise the compiler that their buffers do not
  overlap.

## 0.0.32

- Less copying and allocating on the audio path: the FLAC encoder keeps its
  working memory between blocks and writes each frame straight into the outgoing
  buffer; samples from foobar2000 are converted directly into the ring buffer; the
  latency query copies only the playback state.

## 0.0.31

- Faster FLAC: the encoder takes the stream's PCM bytes directly (the per-sample
  copy in between was the larger part of the cost measured on a device), and the
  frame checksum takes two bytes per step.

## 0.0.30

- Smaller: release builds are optimised for size except the two files with
  per-sample loops, and the component archive is compressed (with the project's
  own deflate, so it stays reproducible).

## 0.0.29

- Added: "Send FLAC instead of WAV" (off by default). The stream is encoded with
  the project's own FLAC encoder as it is sent. Lossless; roughly a third fewer
  bytes on typical music. The status page shows which is in use.
- cast_probe format: "f" as the header argument sends FLAC.

## 0.0.28

- Changed defaults, following what proved stable on a device: "Device buffer lead"
  20000 ms (was 3000) and "Send interval" 250 ms (was 50). Values already set are
  kept.
- Changed: while the volume slider attenuates the stream, the lead is limited to
  3000 ms (5000 after stalls) whatever the setting, so the slider stays responsive.
- Added (not yet used for playback): a FLAC encoder in src/core/flac, verified
  against the reference decoder, with run-time selected SSE4.1 and AVX2 kernels.

## 0.0.27

- Status page: the level history strips use square-root brightness, between the
  linear scale (brief visits invisible) and the logarithmic one (everything alike).

## 0.0.26

- Status page: the level history strips use a logarithmic brightness with a floor,
  so a level visited only briefly is visible.

## 0.0.25

- Status page: the percentile names under the histogram are a size smaller, with
  each value in ms beneath its name; the first axis label no longer overlaps the next.

## 0.0.24

- Added: after a restart, playback resumes by itself if the device is still playing
  what it was left with.
- Added: "Keep the device playing when foobar2000 closes, and resume on restart"
  (on by default) to turn the whole behaviour off.

## 0.0.23

- Status page: the counts above the histogram's bars are one point smaller, to fit
  the narrower bars.

## 0.0.22

- Status page: under each buffer bar, a strip showing where that level has been
  over the last ten minutes; min, median, p70, p90, p95, p99 and max of the last
  ten minutes marked along the histogram's axis and listed under the timeline.

## 0.0.21

- Changed: the delay histogram has 23 buckets (a 1-2-3-5-7 series) instead of 13;
  the axis still names the 1-2-5 steps.

## 0.0.20

- Added: picking up after a restart. When foobar2000 closes while playing, the
  device is left playing what it holds. If foobar2000 is started again and resumes
  the same track within ten minutes, playback is moved forward to where the device
  got to, so nothing is repeated. (foobar2000's own resume-after-restart starts
  playback; the plugin corrects the position.)
- Status page: the axis shows each unit once.

## 0.0.19

- Fixed: delivery delays counted the time a send waited for a device that was
  simply full (it holds about 50 s of CD audio and then reads only as it plays),
  which showed as regular 5 s "delays" with a deep lead. Only the part of a wait
  that the network caused is counted now.
- Fixed: a second in which nothing was measured was recorded as a delay of zero.
- Changed: the delay record is three ten-minute generations (the last 20 to 30
  minutes) instead of two half-hour ones, so it stays recent.
- Status page: long lines are clipped with an ellipsis; shorter event text; the
  histogram's axis names its unit.

## 0.0.18

- Added: surviving a network outage. Losing the control connection after the
  session was up is no longer fatal: the plugin reconnects (for up to two minutes)
  and rejoins the receiver application without reloading, while the device plays
  on from its buffer. If the application or the stream did not survive, it is
  started and loaded again. The audio connection keeps retransmitting for up to
  two minutes instead of Windows' default of about ten seconds, so TCP resumes
  exactly where it stopped when the network returns.
- Changed: the device buffer lead, fixed or adaptive, can go up to 60 s.
- Status page: events moved above the charts; median, p90 and p99 of the last
  ten minutes.

## 0.0.17

- Added: Preferences > Playback > Output > Chromecast, a live view: device and
  state, format and timings in use, the device buffer lead and how full the
  buffers are, the rolling histogram of delivery delays, a ten-minute timeline of
  the worst delay per second, and recent lead changes and stalls. Read-only; the
  settings are still under Advanced. Repaints once a second while open.

## 0.0.16

- Added: adaptive device buffer lead. Delivery outages are measured on the audio
  connection (time the device's acknowledgements stood still), recorded in a
  bounded rolling histogram per device, and the lead is kept at twice the longest
  recent outage plus a second, between the configured lead and 30 s. It deepens on
  a live stream; a new stream starts at the learned depth. The console reports
  every change, and the histogram when playback stops.

## 0.0.15

- Changed: the sender's and the session's periodic sleeps use timers with a
  tolerance (a fifth of the send interval, up to 100 ms; a tenth of the session's
  housekeeping waits of a second or more, up to 500 ms), so Windows can merge their wakeups with other timers.
- Changed: the send interval is limited to a quarter of the device buffer lead and
  half of foobar2000's buffer length; the console says so when the limit applies.
- Added: the console reports when the device stops mid-stream to buffer (with how
  much audio it held), when it resumes, and any send the device took over half a
  second to accept.
- Added: the audio connection is marked as audio/video traffic (priority on Wi-Fi).
- Added: a StreamHealth trace event every second, and in the slow-send console line:
  time the connection was held up by the device not reading and by the network,
  bytes retransmitted, timeouts, round-trip time, how late the sender woke and how
  often foobar2000 had no audio ready.
- Added: a StreamConfig trace event every ten seconds: the values the running
  stream really uses, which differ from the settings until playback restarts.
- Added: a BufferLevel trace event, once a second while playing: audio waiting in
  the plugin and audio the device holds.
- Changed: the stream socket's send buffer holds one whole send.
- Changed: a position check due before the next heartbeat is sent with it.
- Changed: the plugin's own threads are marked as efficiency-preferring work.

## 0.0.14

- Faster: the float-to-PCM conversion is branch-free and vectorises; measured 4.8 to
  0.55 ns per sample at 16-bit and 5.3 to 1.1 at 24-bit, with identical output.
- Fixed: the sender woke twice per send when the send interval exceeded 200 ms.
- cast_probe: bench command.

## 0.0.13

- Changed: the device's position is polled adaptively - every second while
  playback settles (start, seek, pause, resume, any reported state change), then
  every "Position check interval" (default 30 s). It used to be every second.
- Changed: position reports no longer snap the playback position during steady
  playback; they nudge it (each report is only good to about +/-40 ms, which showed
  as jumps in visualisations).
- Fixed: sends were capped at 16 KB, so a send interval above ~93 ms (CD audio;
  far less for high-resolution audio) had no effect.
- Changed: the session thread sleeps up to 5 s when nothing is due (was 1 s).

## 0.0.12

- Changed: "Volume slider sets device volume" now uses foobar2000's volume-control
  interface. foobar2000 shows the device's own volume (0-100, moved in steps) and
  its mute; changes made on the device are reflected. The plugin no longer pushes
  foobar2000's volume onto the device when playback starts.
- Added: "Device volume limit", a ceiling on the volume step the plugin will send.
- Added: "Stream attenuation (dB)", fixed headroom applied to the audio itself,
  for systems where the device's lowest volume step is already loud.
- Holding a volume key speeds up (1, then 2, then 3 steps per tick); no single
  request raises the device volume by more than 5 steps.
- Release builds for x86 and x64 use link-time optimisation (smaller DLLs).
- "Send interval" now allows up to 1000 ms.
- Changing the volume mode takes effect at the next playback start, without
  re-selecting the output device.

## 0.0.11

- Changed: a cover's URL is now derived from its content (SHA-256). The same
  picture always has the same URL, so the device fetches it once, whether you seek
  or move to another track of the album; a different picture has a different URL and
  is fetched regardless of what is cached. The first request for a cover that is
  still being looked up goes to a reserved URL that redirects to it.

## 0.0.10

- Changed: cover art is served as cacheable for one hour, so the device does not
  download the same picture again on every seek (which showed as a brief artwork
  spinner).

## 0.0.9

- Fixed: "Update screen on track change" and "Volume slider sets device volume"
  only took effect once foobar2000 recreated the output (in practice, after the
  receiver app was closed). They are now read whenever a fresh stream starts: at
  play, after a seek, after a manual track change.

## 0.0.8

- Fixed: missing artwork when the cover lookup was slow. The device used to be told
  about the stream only after waiting up to 400 ms for the cover, and got no image
  if the lookup took longer. The image URL is now sent at once and the server holds
  the device's image request until the cover is ready, so audio never waits for
  artwork and late artwork still arrives.
- Added: `cast_probe art` (does a slow image delay audio?) and `cast_probe fields`
  (which metadata fields does the receiver display?).

## 0.0.7

- Fixed: "could not play the stream" while seeking quickly. A status report about
  an earlier, already withdrawn stream could be taken for the current one, so its
  failure stopped playback. A status now counts for a load only if it is the
  device's direct reply to that load.

## 0.0.6

- Fixed: multi-second hangs after seeking repeatedly. The device, having stumbled
  once, wants a deep buffer before it resumes; pacing delivery to real time made
  that take about 10 s (measured). Pacing now applies only while the device is
  playing or paused and is lifted whenever it is buffering.
- Changed: while a load is still being answered by the device, newer loads replace
  each other instead of all being sent; a stop that is immediately followed by a
  load is no longer sent.
- Fixed: the "Log protocol details" checkbox now takes effect when playback starts,
  not only after restarting foobar2000. The effective settings are logged.
- Added: ETW events Flush, FirstAudio, Pacing and LoadDeferred.

## 0.0.5

- Added: "Send interval (ms)" setting (default 50, range 10-500), the playing time
  sent to the device per network send.
- Changed: shorter setting labels.

## 0.0.4

- Added: "Update the screen on every track change" setting. When on, each track is
  its own stream, queued on the device, so title, artwork and progress bar follow
  the track; the device stays in one session and moves on by itself. Costs a short
  silence between tracks (0.3-0.5 s measured on one device). Off by default:
  one continuous gapless stream, as before.
- Added: `cast_probe queue`, which measures that hand-over on a real device.

## 0.0.3

- Changed: audio is released to the device in ~50 ms batches instead of on every
  write, and the sending thread no longer wakes for writes it cannot send yet.
- Changed: the control thread sleeps until its next deadline instead of ticking four
  times a second.
- Changed: digital volume is applied during sample conversion, in one pass.
- Added: ETW events (provider `foo_out_chromecast`,
  `8dc9c1ef-3e87-4413-abb3-718295454a3a`): session phase, load, device status, and
  per-second stream statistics.
- Added: "Receiver application ID" setting, to run a registered Styled or Custom
  Media Receiver instead of Google's Default Media Receiver.
- Added (experimental, `cast_probe meta` only): in-place update of the playing
  item's metadata.

## 0.0.2

- Hardened: cover art can no longer be withdrawn before the device fetches it if foobar2000
  announces a track more than once (a suspected race, not observed); the image stays available until the next
  stream is loaded.
- Added: playback stops with an explanatory error when a device is told to play but
  never connects back for the audio within ten seconds (typically Windows Firewall
  on a network classified as Public), instead of waiting forever.
- Added: debug logging of published cover art.

## 0.0.1

- First build: discovery, Cast control channel, lossless WAV streaming, on-screen
  metadata and cover art, for x86, x64 and ARM64EC.
