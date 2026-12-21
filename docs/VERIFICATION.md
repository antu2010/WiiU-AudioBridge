# What has been verified, and how

This file is the honest ledger. Three kinds of evidence exist for this project, and they are kept apart:

* **PC-tested** – code that runs on a normal computer under the host tests (`tests/host/`).
* **Checked against documentation** – an API name or behaviour that was confirmed from an upstream source while this
  was written (listed with the source).
* **Unverified** – written from memory of the APIs or from reasoning; it has **not** been compiled against the real
  toolchain and has **not** run on a console. Each item has a place in the hardware test plan.

> **Nothing in this repository has been compiled with devkitPPC and nothing has run on a physical Wii U.** The
> environment this was written in had no devkitPro and no network access for builds, so the Wii U targets were
> never built. The only compile-level check of the Wii U-only files is a `-fsyntax-only` pass against hand-written
> stub headers (`ufin-bgm/tests/shim`, for the plugin's player), which proves the C++ is well-formed and consistent,
> not that it matches the real FFmpeg/wut/WUPS headers.

## 1. PC-tested (all pass)

| Suite | What it covers | Result |
|---|---|---|
| `test_core` (ASan+UBSan, and ThreadSanitizer) | SPSC ring (wrap, partial push, flush keeps later data), client/stream/mic registry, ownership checks (client B cannot touch client A's stream or microphone subscription), forged/stale/zero handles, handle reuse with new generation, memory budget and refund, slot limits, mixing (pass-through, sum, clamp, mono→stereo, volume), resampling (24 kHz ramp stays a smooth ramp, 44.1 kHz DC stays DC), pre-buffering, underrun counted once, pause, flush, overflow reporting, routing, ducking (engages and releases), microphone fan-out to several subscribers, shared start/stop, "game owns the microphone" (`AB_ERR_BUSY`) leaking nothing, lifecycle (`dropAllClients`), caller's struct size honoured, and a 3-client threaded stress run that creates/destroys streams while the mixer runs | 173 checks, 0 failures, no sanitizer reports |
| `test_sdk` | behaviour with **no module installed** (every call `AB_ERR_UNAVAILABLE`, no crash), version negotiation (major mismatch refused, newer minor refused), forwarding through the real ABI table into a real engine, recovery from a stale client handle after an application ended without `AB_Shutdown` | 36 checks, 0 failures |
| `tools/check-exports.sh` | every export in the ABI list is defined and exported by the module, nothing extra is exported, every public `AB_*` function is defined in the SDK | consistent (also negative-tested by deleting an export) |
| `test_bgm_handoff` (Ufin) | the queue Ufin writes: contents (ids and display names only – asserted: no token/password/host/ApiKey), shuffled order, trimming of very long queues around the current track, lenient reader (unknown fields ignored, bad input rejected), atomic write, "unchanged content is not rewritten", I/O failure reported | 38 checks |
| `test_bgm_plugin` (Ufin) | the plugin's own settings (defaults, clamping, wrong types, garbage input, unknown keys survive a save, a malformed file is moved to `.bad` rather than overwritten, `ignoreTitles` validation); account choice through **Ufin's real `loadConfigFromFile`**: `last_profile`, fallback to the mirrored top-level account, first signed-in profile, https + pinned certificate, device id, the shipped `config.json.example` (user name + password, no token), expired/missing/broken configs; **`config.json` is byte-identical and keeps its mtime after reading**; secret redaction | 75 checks |
| `test_bgm_core` (Ufin) | which source a session starts from (Ufin's queue vs the plugin's own saved session by recency, account switched, setting overrides), queue building through Ufin's `PlayQueue` (shuffle, repeat, bad index), retry back-off, "the song changed" detection (announced when heard, not when fetched), toast text and UTF-8 safe truncation | 49 checks |
| existing Ufin tests run after the changes | `test_play_queue` (81), `test_user_queue` (44), `test_config` (360) | pass |

Memory-leak and ownership problems in the engine are covered by AddressSanitizer's leak detector in the runs above
(it reports at process exit). The full original Ufin suite was started, but its graphical `test_ui` is very slow in
this environment and was not waited out; only the suites closest to the changed code were run (listed above).

## 2. Checked against upstream documentation while writing

| Item | Source consulted |
|---|---|
| Module macros `WUMS_MODULE_EXPORT_NAME`, `WUMS_EXPORT_FUNCTION`, `WUMS_INITIALIZE`, `WUMS_APPLICATION_STARTS`; calling a module's exports from other code with `OSDynLoad_Acquire` + `OSDynLoad_FindExport` | WiiUModuleSystem README |
| Modules live in `sd:/wiiu/environments/<env>/modules/*.wms`, plugins in `.../plugins/*.wps`; the plugin configuration menu opens with L + D-Pad Down + Minus on the GamePad | WUMSLoader and WiiUPluginSystem / ftpiiu_plugin pages |
| WUPS hook names `ON_APPLICATION_START`, `ON_APPLICATION_ENDS`, `ON_APPLICATION_REQUESTS_EXIT`, `ON_ACQUIRED_FOREGROUND`, `ON_RELEASE_FOREGROUND`, `WUPS_USE_STORAGE`, `WUPS_PLUGIN_NAME` | WiiUPluginSystem `hooks.h`, `meta.h` |
| Microphone API: `MICInit(instance, unused, MICWorkMemory*, MICError*)`, `MICWorkMemory{sampleMaxCount ≥ 0x2800, sampleBuffer (0x40-aligned, sampleMaxCount × 2 bytes)}`, `MICOpen`, `MICGetStatus → MICStatus{state, availableData, bufferPos}`, `MICSetDataConsumed`, `MICClose`, `MICUninit` | wut 1.7.0 `mic/mic.h` documentation |
| AX usage pattern for a software-mixed output: `AXAcquireVoice(priority, cb, ctx)`, `AXVoiceBegin/End`, `AXSetVoiceType`, `AXSetVoiceVe`, `AXSetVoiceDeviceMix` (TV/DRC), `AXSetVoiceSrcRatio` with `AXGetInputSamplesPerSec`, `AXSetVoiceSrcType`, `AXSetVoiceOffsets` with a looping LPCM16 buffer, `AXSetVoiceState`, `AXGetVoiceOffsets`, `AXIsInit`, `DCStoreRange` after writing sample memory, refilling a half-buffer from the polled play position | a working homebrew Wii U audio backend (a game port) found while researching |
| Pop-up notifications: `<notifications/notifications.h>`, `NotificationModule_InitLibrary()`, `NotificationModule_AddInfoNotification(const char*)`, result `NOTIFICATION_MODULE_RESULT_SUCCESS` / `..._MODULE_NOT_FOUND`, library `-lnotifications`, module `NotificationModule.wms` | libnotifications / NotificationModule pages |
| Ufin's own facts used throughout (config path and keys, profile selection, `buildAudioStreamUrl` forcing AAC-in-MP4, `HttpStreamIO` + `Decoder` + classic `swr_alloc_set_opts`, FFmpeg in `portlibs/ppc`, AX work belongs on core 1, no lock-free 8-byte atomics) | read directly from the uploaded repository |

## 3. Unverified (needs a first real build and/or hardware)

Compile-time risks (a build error will point at them; each is isolated in one file):

| # | Item | Where | If wrong |
|---|---|---|---|
| U1 | Exact spelling of the lifecycle macros `WUMS_APPLICATION_REQUESTS_EXIT` and `WUMS_APPLICATION_ENDS` | `module/src/main.cpp` | rename to what `wums.h` defines |
| U2 | The module Makefile's specs / library names (`module.specs`, `-lwums`) | `module/Makefile` | compare with a known-good module Makefile (e.g. NotificationModule's) |
| U3 | The plugin Makefiles' WUPS flags (`wups.specs`, `-lwups`) | `ufin-bgm/Makefile`, `examples/*/Makefile` | compare with WiiUPluginSystem's example plugin Makefile |
| U4 | WUPS configuration API (≥ 0.8) C++ wrappers: `WUPSConfigAPI_Init`, `WUPSConfigCategory`, `WUPSConfigItemBoolean/IntegerRange/MultipleValues/Stub::Create`, callback signatures | `ufin-bgm/src/bgm_ui.cpp` | adjust that one file, or build with `BGM_NO_UI=1` and edit `bgmusic_plugin.json` by hand |
| U5 | (`WUPS_USE_WUT_SOCKETS()` turned out to be implied by `WUPS_PLUGIN_NAME` -- fixed after the first real compile) `WUPS_USE_WUT_DEVOPTAB()`, `WUPS_MUST_REPLACE(VPADRead, WUPS_LOADER_LIBRARY_VPAD, VPADRead)`, `NotificationModule_DeInitLibrary` | `ufin-bgm/src/main.cpp` | adjust names |
| U6 | `AXFreeVoice` (voice release) and the `AXVoiceDeviceMixData` / `AXVoiceOffsets` field names | `module/src/ax_output.cpp` | adjust names |
| U7 | The plugin links Ufin's decoder/FFmpeg exactly as Ufin does; the Makefile mirrors `CMakeLists.txt` but was never run | `ufin-bgm/Makefile` | compare with Ufin's CMake link line |

Behavioural risks (these only show on hardware; every one has a test in `HARDWARE_TESTS.md`):

| # | Assumption | Test |
|---|---|---|
| H1 | `MICStatus.bufferPos` is the oldest unread sample and `availableData` the number of unread samples in a ring of `sampleMaxCount` 16-bit mono samples | M1 |
| H2 | The GamePad microphone delivers 32 kHz mono (the value is *reported* to clients with `rate_verified = 0` until measured) | M2 |
| H3 | `AXVoiceOffsets.endOffset` is the index of the last sample (a one-sample error would add a faint tick once per 40 ms) | P6 |
| H4 | Four voices started inside one Begin/End bracket start on the same AX frame (otherwise L/R are skewed by up to one 3 ms frame) | P3 |
| H5 | A game that has called `AXInit` tolerates four extra lowest-priority voices; AX takes them back before the game's | P5 |
| H6 | `AXIsInit()` turns false when the game shuts AX down, and our voices are then already gone (we never touch them) | L1 |
| H7 | The service thread's priority (15) and core 1 affinity keep the 20 ms refill on time without disturbing the game | P8 |
| H8 | The notification module can be called from the plugin's worker thread | U4 |
| H9 | Plugin SD access goes through the `fs:/vol/external01` prefix (override with `-DBGM_SD_ROOT`) | U0 |
| H10 | Memory: the plugin and module fit alongside the game (estimates in ARCHITECTURE.md are not measurements) | U9 |

## 4. Observed on hardware (first run, from the SD-card log)

Console running Aroma, game: Mario Kart 8 (title id 000500001010ed00). Everything below was seen in `audiobridge_log.txt`.

| Observed | Consequence |
|---|---|
| Both modules and plugins built with the real devkitPro toolchain and loaded at boot | U1, U2, U3, U5, U7 confirmed (after the fixes listed in the repository history: `wums_rules`/`wups_rules`, sockets macro, `ufin_log.cpp`, option-list spans) |
| AudioBridge module loads, its service thread starts on core 1, the engine allocates | M0 partly confirmed |
| The Ufin plugin read `config.json` through `fs:/vol/external01`, picked the right profile, signed in to Jellyfin over HTTP inside a running game, streamed AAC (44.1 and 32 kHz), decoded it and handed PCM to AudioBridge | H9 confirmed; network and decode work in a game's process; the Ufin account reuse works |
| ZL+ZR shortcuts (play, next, volume) are received | U5 confirmed |
| In system titles (Wii U Menu etc.) the plugin stays silent | U12 confirmed |
| **`AXIsInit()` was 0 for the whole game**, so no AX voice was ever started and the rings filled up (`played=0`) | **Bug found:** the module imported `sndcore2` the ordinary way, which binds to the Wii U Menu's copy of the library (the module is loaded once at boot), not the game's. Fixed by looking the AX functions up with `OSDynLoad` while the application runs (and the same for `mic.rpl`). Needs a hardware re-test (P1) |
| The module dropped its clients at application end *before* the plugin stopped; the plugin kept retrying tracks for about a second | Fixed: the plugin treats a vanished stream as "application ending" and stops; a fresh worker starts in the next application |

New unverified items introduced by the fix: `OSDynLoad_IsModuleLoaded("sndcore2", ...)` exists and returns the application's library handle (U8); calling AX through function pointers obtained that way works from the module's thread (H11); `OSDynLoad_Acquire("mic", ...)` is the right name for mic.rpl (H12).

Second hardware run (new build): the run-time binding works (`bound to the application's sndcore2` appeared in a system title, so `OSDynLoad_IsModuleLoaded` and the export lookup compile and run) but **in Mario Kart 8 no `sndcore2` was ever found**, so `AXIsInit` stayed 0. Cafe OS has two AX libraries with the same functions (`sndcore2.rpl`, `snd_core.rpl`); the module now tries both names, logs what the loader reports every 10 s (`no AX library loaded yet: sndcore2 rc=… snd_core rc=…`), and after 10 s tries loading each on demand, keeping one only if its engine is running. Needs another hardware run (H13: MK8 uses `snd_core`).

Third hardware run: **Mario Kart 8 loads `snd_core` (the older AX library), not `sndcore2`.** wut only wraps `sndcore2`, so `snd_core` can be reached only through run-time lookup (which the module now does). In `snd_core` every AX function the module uses was found except `AXGetInputSamplesPerSec`; that one is now optional (the renderer is assumed to run at 48 kHz when it is missing). Whether the rest of the AX API (voice offsets, device mix structures) behaves identically in `snd_core` is untested (H14).

Fourth hardware run (snd_core binding works, voices run, streams are consumed, no underruns) but the user heard **one constant high-pitched tone** instead of the test tones, even after the streams ended. Two findings from the log:

1. The AX voices read their samples by DMA at physical addresses, and the module's buffers came from the module's own heap (addresses like `0x8047xxxx`, a virtual area where virtual != physical): the voices were most likely reading unrelated memory. The voice buffers (and the microphone work buffer) are now taken from the application's default heap (`MEMAllocFromDefaultHeapEx`). The log prints the buffer address: it should no longer start with `0x80`. Needs a hardware re-test (H15).
2. The AX renderer of Mario Kart 8 runs at **32 kHz**, not 48 kHz (the mixer consumed 32,000 frames/s; ~33 half-buffer flips per second instead of 50). `snd_core` has no `AXGetInputSamplesPerSec`, so the module now measures the rate from the flips (about 1.2 s after start) and sets the SRC ratio to 48000/rate (`measured AX renderer rate: ...` in the log). Until it has measured, audio plays at the wrong speed for ~1 second.

Fifth hardware run (MK8 again, `snd_core`): everything upstream of the voices works (Jellyfin sign-in, AAC decode, ring drains at 48000 frames/s, renderer rate measured as 32 kHz and corrected by the SRC ratio: `renderPasses` 50/s, `voiceRunning=1`) but the user still heard the loud constant tone. The voice buffer address was `0x81cc4d40` / `0x81de3400` / `0x81d92080`: the same `0x81c..` region in the Wii U Menu and in MK8, i.e. still not the game's MEM2. Most likely Aroma redirects the default heap of a module to a module-owned heap, so `MEMAllocFromDefaultHeapEx` from inside the module did not help.

Change (H16): `module/src/dma_mem.h` allocates DMA buffers (AX voices and the microphone work buffer) from the running process's MEM2 base heap (`MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2)` + `MEMAllocFromExpHeapEx`), looking the functions up in coreinit with `OSDynLoad` on every call, and logs effective AND physical address (`dma` tag and `voice buffer at ..., physical ...`). If that fails it falls back to the old call and logs `FALLBACK`.

Self test (H17): create the file `sd:/wiiu/apps/ufin/audiobridge_selftest.on`. Next time the voices start, the module plays a quiet 440 Hz sine on TV and GamePad instead of the mixer (log: `SELF TEST ON`). Clean tone = DMA path correct (problem was the memory). Still the loud tone = problem is in the voice setup (struct layout of `snd_core`, `endOffset`, mix/ve data): next suspects.

Also: `lateMs_` no longer derived from the renderer rate (a half is 20 ms once the SRC ratio is right).
