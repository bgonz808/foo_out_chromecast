# Listener's guide

For installing and the first play, see the [README](../../README.md). This is for when it plays and
you want more from it.

- [Put a visualizer on the TV](#put-a-visualizer-on-the-tv)
- [Choose what the TV shows](#choose-what-the-tv-shows)
- [Get the best picture your PC can make](#get-the-best-picture-your-pc-can-make)
- [Volume](#volume)
- [Sound quality](#sound-quality)
- [Wi-Fi, gaps and restarts](#wi-fi-gaps-and-restarts)
- [When something is wrong](#when-something-is-wrong)
- [Every page and setting](#every-page-and-setting)

All settings are in *Preferences > Playback > Output > Chromecast* unless it says otherwise.

## Put a visualizer on the TV

1. Open the *Chromecast preview*: add it to your layout as a panel, or open it from
   *View > Visualizations*.
2. Right-click it and choose a visualizer: the built-in ones, projectM, MilkDrop 2, or any other you
   have installed. Until you choose one, it is foobar2000's Spectrum.
3. In the same menu, tick *Send the visualizer's picture to the Chromecast*.

The preview shows the picture the TV gets. Your own visualizer panels are left alone: the cast draws
a copy of its own, so it keeps going while foobar2000 is minimized.

You can change the visualizer while casting. At most there is a moment of silence.

A speaker without a screen gets sound only, whatever is ticked.

## Choose what the TV shows

*Render > Layout*, or the preview's right-click menu:

- **Now playing:** the visualizer, with the cover, title and progress below it.
- **Timeline:** the visualizer, and along the bottom what you played before on the left, the current
  release in the middle, and what comes next on the right.

For the Timeline you can choose:

- **Covers:** how many, their size and spacing, flat or CD cases, and how they lie: side by side or
  overlapping like CDs on a shelf, scattered, tilted. Where the current cover sits, or whether it fills
  the middle.
- **Text:** which lines show, their font and sizes, and how they stand out from the picture.
- **Seek bar:** at the bottom, in the middle or at the top, edge to edge or inset, in the cover's color
  or foobar2000's.

Hover over a setting to see what it does. Apply takes effect while you cast.

## Get the best picture your PC can make

Size, frames a second and video format are on the *Codec* page. They go up to 2160p at 60 frames a
second, in H.264 or HEVC:

- **2160p at 30** plays well.
- **2160p at 60** works too, within limits: mostly the bitrate. Too much, and the device stops to
  buffer. The plugin already holds the bitrate down; exactly how far each device can go is still being
  worked out, so if yours buffers, lower it.

**Which format?**

- **H.264** plays on every Chromecast. It is the one to use up to 1080p.
- **HEVC** is the better choice for 2160p, on devices that play it: Chromecast Ultra, Chromecast with
  Google TV, and many TVs with Cast built in. It needs fewer bits for the same picture. Your PC needs a
  graphics card that can encode it.

2160p60 in H.264 is more than Google lists for a Chromecast Ultra, yet it plays there while the bitrate
stays low. If yours stops to buffer, choose HEVC or a lower bitrate.

**When your PC can't keep up**

A heavy visualizer at 2160p can be too much for a graphics card. The music never waits for the
picture. Instead, the picture gives way, in an orderly fashion:

- the visualizer is drawn smaller and scaled up, or
- new pictures come less often, evenly spaced, until there is room again.

On *Render > Visualizers* you choose which should give way first: keep the frame rate, or keep the
resolution. The same page has a row for each visualizer with how fast it draws and how long the
encoder takes, so you can see which ones are heavy, and give a heavy one its own size, effort or frame
rate. A warning sign marks those that usually fall short.

To give your PC more room, try in this order: less *Effort*, a smaller render size for that
visualizer, fewer frames a second, a smaller picture. The *Render* page suggests what would help, and
the *Video* page says how well it is going.

**When nothing needs drawing,** nothing is drawn: the visualizer rests when you pause or stop, and
the graphics memory is given back soon after.

## Volume

By default foobar2000's volume slider moves the device's own volume, and a change made on the device or
with its remote shows up in foobar2000. The plugin never sets a volume by itself.

If the device feeds an amplifier, two settings in *Advanced* and *Codec* protect your ears and
speakers: *Device volume limit* is the highest step the plugin will ever send, and *Attenuation* lowers
the sound itself.

If you turn off *Volume slider sets device volume*, the slider lowers the sound before it is sent
instead. A change is then heard a few seconds late, once what the device already holds has played.

## Sound quality

The sound is lossless, and albums play without gaps. It is sent as 24-bit FLAC at each track's own
sample rate.

On the *Codec* page, under *Audio*:

- A device that cannot play 24 bits: choose 16.
- A device that will not play a high-resolution track: set *Rate* to 48.
- A device that distorts at any volume: add some *Attenuation*.

More than two channels are mixed down to stereo.

## Wi-Fi, gaps and restarts

The device holds about 20 seconds of music ahead, so a short Wi-Fi dropout is not heard. If your network
stalls for longer, the plugin notices and holds more, up to a minute. The *Chromecast* page shows how
steady your network has been.

You can close foobar2000 and open it again while music plays, to install a component for example: the
device plays on from what it holds, and playback picks up where it got to. To have the device stop
when foobar2000 closes instead, turn off *Keep the device playing when foobar2000 closes* in
*Advanced*.

**The device's own screen** (when you send no picture) stays on the first track while an album plays:
Google's player only takes a new title and cover with a new stream. *Update screen on track change*,
in *Advanced*, makes it follow every track, at the cost of about half a second of silence between
tracks. With a picture neither matters: the picture always shows the right track.

## When something is wrong

**The device shows the title but plays nothing.** It cannot reach your PC. Windows Firewall usually
lets foobar2000 through on private networks only, and Windows may have marked your home network as
public. Set it to *Private* in Windows' *Settings > Network & internet > (your network)*.

**The device is not in the list.** It must be on the same network as the PC. If it is on and still
missing, add its address to *Extra devices* in *Advanced*: `Kitchen=192.168.1.20`.

**The TV stops to buffer with a picture.** Choose HEVC if the device plays it, then a lower *Bitrate*,
then fewer frames a second or a smaller picture.

**The picture stutters but the music is fine.** See
[When your PC can't keep up](#get-the-best-picture-your-pc-can-make).

**A visualizer crashed foobar2000.** Visualizers are other people's plugins running inside foobar2000,
and some crash. One that crashes twice at the same settings is not cast at those settings for a day.
*Render > Visualizers* marks it; right-click its row for the details, or to clear the mark and try
again.

**Seeking or skipping takes a second or two.** That is the device loading the new stream.

**Something else?** The *Recent events* on the *Chromecast* and *Video* pages say what the plugin did and
why.

## Every page and setting

| Page | What it is for |
|---|---|
| *Chromecast* | Live: what the device is doing, how steady the network is, recent events |
| *Codec* | Sound and picture formats, size, frames a second, bitrate |
| *Render* | Live: how each picture is made, how long each step takes, suggestions |
| *Render > Layout* | What the TV shows around the visualizer |
| *Render > Visualizers* | Choose and tune each visualizer |
| *Video* | Live: how the picture is doing, second by second |
| *Debug > Resources* | What the plugin holds in memory, and when it lets go |

The rest are in *Preferences > Advanced > Playback > Chromecast output*:

| Setting | Usual value | What it does |
|---|---|---|
| Extra devices | empty | Devices not found by themselves: `Name=address; Name=address` |
| HTTP port | 0 (automatic) | The port devices fetch from. Fix it if you write your own firewall rules |
| Device buffer lead | 20000 ms | How much the device holds ahead. Held to 3 seconds while the slider lowers the sound itself |
| Deepen the device buffer when the network stalls | on | Holds more after long stalls, up to 60 seconds |
| Send interval | 250 ms | How much music goes out at a time |
| Volume slider sets device volume | on | See [Volume](#volume) |
| Device volume limit | 100 | The highest volume step ever sent |
| Position check interval | 30 s | How often the device is asked where it is while all is calm |
| Close receiver app when playback stops | on | Off leaves the player on the device's screen |
| Keep the device playing when foobar2000 closes | on | See [Wi-Fi, gaps and restarts](#wi-fi-gaps-and-restarts) |
| Screen title, artist, album | `%title%` and so on | Title formatting for the device's own screen |
| Show cover art | on | Covers on the device's own screen |
| Update screen on track change | off | See [Wi-Fi, gaps and restarts](#wi-fi-gaps-and-restarts) |
| Cast picture: frames on demand | on | Each picture is drawn for its own moment in the music |
| Skips stay in the device's queue | off | Experimental: skips may start sooner |
| Receiver app ID | `CC1AD845` | The app the device runs. Change it only if you have registered your own |
| Log protocol details to console | off | More detail in *View > Console*, for tracking down a problem |

A few are read only when playback starts: after changing *Receiver app ID*, *Position check interval* or
*Close receiver app*, stop and play again.
