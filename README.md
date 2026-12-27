# foo_out_chromecast

foobar2000 on your Chromecast, Nest speakers and displays, Cast TVs and speakers, and speaker
groups.

- Lossless and gapless: the music as it is.
- Title, artist and cover art on screens.
- Your visualizer on the TV with the sound: projectM, MilkDrop 2, any foobar2000
  visualization, up to 4K at 60 frames a second, in H.264 or 10-bit HEVC.
- Keeps playing through Wi-Fi hiccups, slow links and foobar2000 restarts. When the link or the PC
  falls short, the picture gives way, never the music.

## Use

1. Open the `.fb2k-component` from [Releases](../../releases) with foobar2000.
2. *Preferences > Playback > Output*: pick `Chromecast : <your device>`.
3. Play.

Nothing plays? Let foobar2000 through Windows Firewall on private networks, and make sure your
home network is set to Private.

A visualizer on the TV: add the *Chromecast preview* panel to your layout, right-click it, and
tick *Send the visualizer's picture to the Chromecast*. It is foobar2000's Spectrum until you choose
another there.

[Listener's guide](docs/guide/README.md) · [Developer notes](docs/dev/README.md)

## Credits

Audio rate shedding, the opt-in fallback for a link too slow for lossless sound, is our own
implementation of the lossyFLAC method that David Robinson published on Hydrogenaudio in 2007, as
Nick Currie developed it in lossyWAV, with noise shaping after Sebastian Gesemann's. No lossyWAV code
is used.
