# WiiU-AudioBridge

A shared audio service for Wii U [Aroma](https://aroma.foryour.cafe/) plugins. The module owns the console's audio output and microphone,
and plugins use a small C library to play sound and read the mic, even while a game is running.

Used by DiiscordU Voice and Ufin-BGM(when it releases).

## Install
Unzip the release to the root of your SD card and reboot. This puts `homebrew_audiobridge.wms` in `wiiu/environments/aroma/modules/`.
On its own it does nothing you can see or hear: it serves the plugins that use it.

## For plugin developers
Include `audiobridge/audiobridge.h` and link `-laudiobridge`. See [docs/API.md](docs/API.md), [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
and the test plugins in `examples/`.

## Build
```sh
export DEVKITPRO=/opt/devkitpro DEVKITPPC=/opt/devkitpro/devkitPPC
make check-env     # what is missing
make all           # module, SDK and example plugins
make host-tests    # PC-only tests
```
Details in [BUILDING.md](BUILDING.md). What has and has not been verified on hardware is in [docs/VERIFICATION.md](docs/VERIFICATION.md).

## AI assistance
This project was heavily AI-assisted. I made the design and architecture decisions; most of the code was written by AI.

## Licence
[MIT](LICENSE)
