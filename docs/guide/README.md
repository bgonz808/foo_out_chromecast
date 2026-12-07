# Listener's guide

> Moved from the old README on 2026-12-07 and not yet brought up to date: the Chromecast
> pages in Preferences (Chromecast, Codec, Render, Visualizers, Video) and the picture are not
> described here yet, and some settings below have moved to those pages.

For installing and the first play, see the [README](../../README.md).

## If nothing plays

Metadata appears on the device but the cover art spins and no audio starts: the
device cannot reach this computer. Windows Firewall usually allows foobar2000 on
**Private** networks only, so a home network that Windows has classified as
**Public** silently drops the device's requests. Set the network to Private
(*Settings > Network & Internet > your network > Network profile type*) or allow
foobar2000 on Public networks. The component reports this itself after ten seconds.

## Settings

*Preferences > Advanced > Playback > Chromecast output*

| Setting | Default | Meaning |
|---|---|---|
| Extra devices | empty | Devices discovery cannot see: `[Name=]host[:port]; ...` |
| HTTP port | 0 | Port the device fetches audio from; 0 picks one. Fix it if you write firewall rules by hand. |
| Device buffer lead (ms) | 20000 | How much audio the device may hold ahead of what it is playing, up to 60000. A deep buffer is what carries playback through Wi-Fi dropouts and through restarting foobar2000; it does not delay the start, because the device begins as soon as it has its minimum. While the volume slider attenuates the stream ("Volume slider sets device volume" off) the lead is limited to 3000, since everything already sent plays at the old volume. |
| Deepen the device buffer when the network stalls | on | The plugin measures how long delivery to the device is ever held up (from the audio connection itself; no extra traffic) and keeps the lead at twice the longest hold-up of the last 20 to 30 minutes, plus a second: never below "Device buffer lead", at most 60 s (5 s while the volume slider attenuates the stream, which a deep buffer would delay). Deepening needs no new stream. |
| Keep the device playing when foobar2000 closes, and resume on restart | on | Closing foobar2000 mid-playback leaves the device playing what it holds. If foobar2000 starts again while it is still playing, playback resumes by itself at the point the device reached; within ten minutes, pressing play resumes there. This also covers restarts for installing components. Off: closing foobar2000 stops the device. |
| Send FLAC instead of WAV | off | Encodes the stream as FLAC on its way to the device: the same audio, bit for bit, in roughly a third fewer bytes (more on some music), for about 0.15% of a processor core. Takes effect at the next stream start. |
| Send interval (ms) | 250 | Playing time per network send, 10-1000. Longer means fewer wakeups. Limited to a quarter of the device buffer lead and half of foobar2000's Buffer length. |
| Position check interval (s) | 30 | How often the device is asked for its position during steady playback. It is asked every second for a few seconds after a start, seek, pause or any state change; in between the position is extrapolated from the clock. Read when the output connects to the device. |
| Force sample rate (Hz) | 0 | 0 keeps each track's rate. Set 48000 if a device rejects high-resolution audio. |
| Volume slider sets device volume | off | Off: the slider attenuates the stream (heard after the device's buffer has played out); the device's volume is untouched. On: foobar2000's volume control shows and steps the device's own volume, 0-100, with mute. The plugin never sets a volume by itself: the device's level is read when a session starts, and changes made on the device show up in foobar2000. |
| Device volume limit (step) | 100 | Highest volume step (1 step = 1% of the device's range) the plugin will ever send. Lower it if the device feeds an amplifier. |
| Stream attenuation (dB) | 0 | Fixed attenuation of the audio itself, in either volume mode: headroom that no volume control can exceed. Use it when even the device's lowest volume step is too loud. With 16-bit output each 6 dB costs one bit of resolution; use 24-bit output with it. |
| Close receiver app when playback stops | on | Off leaves the idle player on screen. |
| Screen title / artist / album | `%title%` / `%artist%` / `%album%` | Title-formatting patterns for devices with a screen. |
| Show cover art | on | Sends the track's front cover. |
| Update screen on track change | off | Off: one continuous stream; gapless, screen stays on the first track. On: one stream per track, queued on the device, so title, artwork and progress bar follow the track, with ~0.5 s of silence between tracks (measured on one device). Same session either way. |
| Receiver app ID | `CC1AD845` | The app the device runs. Default is Google's Default Media Receiver; enter your own registered receiver's ID to replace it and the name shown. |
| Log protocol details to console | off | Diagnostics in *View > Console*. |

**When a changed setting takes effect.** Most are read when a stream starts, which
is at playback start and at every seek. A few are fixed when foobar2000 creates the
output, so they need a full Stop and Play: foobar2000's Buffer length and bit depth
(Preferences > Playback > Output), "Close receiver app when playback stops",
"Receiver app ID" and "Position check interval". "Device volume limit" applies at
once. The console prints the values in use at each change.

Bit depth (16 or 24) is the standard setting on the Output page.

## Known limitations

- Google's stock receiver takes metadata and cover art only when a stream is loaded
  or queued; it accepts but ignores an in-place update (tested). So there is a
  choice, made by the "Update the screen on every track change" setting: gapless
  audio with a screen that stays on the first track, or a screen that follows the
  track with a short silence between tracks.
- Seeking and manual track changes reload the stream on the device, which takes a
  second or two.
- A device paused for many minutes may drop the stream connection.
- Stereo only: foobar2000 down-mixes wider layouts.
- Cast's optional device-authentication challenge is not implemented.
