# Building and installing WiiU-AudioBridge

## Prerequisites

| Dependency | Purpose |
|---|---|
| devkitPro + devkitPPC (`wiiu-dev`) | Wii U compiler and WUT |
| WUT | Wii U system headers and `libwut` |
| WUMS (WiiUModuleSystem) | Builds the `.wms` Aroma module |
| WUPS (WiiUPluginSystem) | Builds the example `.wps` plugins |

Set the usual environment variables (paths may differ on your system):

```sh
export DEVKITPRO=/opt/devkitpro
export DEVKITPPC=$DEVKITPRO/devkitPPC
```

WUMS and WUPS must be installed under `$DEVKITPRO/wums` and `$DEVKITPRO/wups`. Run `make check-env` to see which expected files are missing.

## Build

From this repository root:

```sh
make host-tests    # PC-only core/SDK tests; needs g++
make check-env     # checks the Wii U build environment
make all           # module + local SDK + test plugins
make package       # creates dist/sd/ for SD-card installation
```

The SDK is built locally in `sdk/`. Example plugins link directly against `sdk/libaudiobridge.a` and `include/`, so normal builds do not write into `$DEVKITPRO` or require elevated permissions. `make sdk-install` is an optional convenience target for unrelated projects that expect a global portlibs installation.

## Install

Copy `dist/sd/` to the SD-card root. The module goes in `wiiu/environments/aroma/modules/`; the two example plugins go in `wiiu/environments/aroma/plugins/`. Install the examples only while testing. A plugin that uses AudioBridge needs the module on the SD card and the SDK at build time, but does not need these example plugins.

For the API contract and hardware test plan, see `docs/API.md` and `docs/HARDWARE_TESTS.md`.
