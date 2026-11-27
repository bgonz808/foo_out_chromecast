# Changelog

Versions follow [Semantic Versioning](https://semver.org).

## 0.0.2

- Fixed: cover art could be withdrawn before the device fetched it when foobar2000
  announced a track more than once; the image now stays available until the next
  stream is loaded.
- Added: playback stops with an explanatory error when a device is told to play but
  never connects back for the audio within ten seconds (typically Windows Firewall
  on a network classified as Public), instead of waiting forever.
- Added: debug logging of published cover art.

## 0.0.1

- First build: discovery, Cast control channel, lossless WAV streaming, on-screen
  metadata and cover art, for x86, x64 and ARM64EC.
