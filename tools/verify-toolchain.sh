#!/usr/bin/env bash
# Checks that the devkitPro pieces the Makefiles rely on are installed, and prints exactly what is missing.
# It does NOT build anything. Run it first on a new machine:  bash tools/verify-toolchain.sh
set -u
DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
missing=0
need() { if [ -e "$1" ]; then printf '  ok       %s\n' "$1"; else printf '  MISSING  %s   (%s)\n' "$1" "$2"; missing=$((missing+1)); fi; }
echo "DEVKITPRO=$DEVKITPRO"
need "$DEVKITPRO/devkitPPC/bin/powerpc-eabi-g++"     "dkp-pacman -S devkitPPC (group wiiu-dev)"
need "$DEVKITPRO/wut/include/mic/mic.h"               "dkp-pacman -S wut"
need "$DEVKITPRO/wut/include/sndcore2/voice.h"        "dkp-pacman -S wut"
need "$DEVKITPRO/wut/include/coreinit/dynload.h"      "dkp-pacman -S wut"
need "$DEVKITPRO/wut/lib/libwut.a"                    "dkp-pacman -S wut"
need "$DEVKITPRO/wums/include/wums.h"                 "WiiUModuleSystem (WUMS; see BUILDING.md)"
need "$DEVKITPRO/wums/lib/libwums.a"                  "WiiUModuleSystem (WUMS)"
need "$DEVKITPRO/wums/share/wums_rules"              "WiiUModuleSystem (WUMS)"
need "$DEVKITPRO/wups/include/wups.h"                 "wups (WiiUPluginSystem)"
need "$DEVKITPRO/wups/lib/libwups.a"                  "wups"
need "$DEVKITPRO/wups/share/wups_rules"               "wups (WiiUPluginSystem)"
echo
if [ "$missing" -eq 0 ]; then echo "All required files found."; else echo "$missing item(s) missing -- see BUILDING.md, Prerequisites."; exit 1; fi
