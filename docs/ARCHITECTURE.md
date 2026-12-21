# Architecture

## The three pieces

```
 WUPS plugins (in the game's process)                         Aroma module (WUMS, loaded once at boot)
 ┌──────────────────────────────┐   OSDynLoad_FindExport    ┌────────────────────────────────────────────┐
 │ Ufin Background Music        │ ───────────────────────►  │ homebrew_audiobridge.wms                   │
 │  net + decode thread         │   ABModule_* (C ABI)      │  Engine (core/): registry, rings, mixer,   │
 │  libaudiobridge (SDK)        │                           │   mic hub        — no OS calls             │
 ├──────────────────────────────┤                           │  AxOutput: 4 low-priority AX voices        │
 │ DiiscordU (future), tests…   │                           │  WiiUMic : mic.rpl, on demand              │
 │  libaudiobridge (SDK)        │                           │  one service thread (core 1, ~4 ms tick)   │
 └──────────────────────────────┘                           └────────────────────────────────────────────┘
```

* `core/` is plain C++ with no OS dependency except `ab_platform.h` (mutex, sleep). It is what the host tests exercise.
* `module/` wires one `Engine` to the console: `ax_output.cpp` (AX), `mic_backend.cpp` (mic.rpl), `main.cpp` (WUMS
  lifecycle and exports).
* `sdk/` (`libaudiobridge`) is what plugin authors link. It finds the module at run time, so a plugin still loads when
  the module is absent and every call returns `AB_ERR_UNAVAILABLE`.

## Why a module, and what changed from the first sketch

A module is loaded once and stays resident across applications, so there is a single owner of the output voices and
the microphone no matter how many plugins want them. That is the point of AudioBridge and it stands.

Adaptations forced by how Cafe OS works (see VERIFICATION.md for what is documented vs. assumed):

1. **AX belongs to the application.** A game starts and stops its own audio engine; its voices disappear with it. The
   module therefore never calls `AXInit`/`AXQuit`: it polls `AXIsInit()`, acquires its voices only once the game's
   engine is up, and drops its pointers (without calling AX) the moment it is down. State is *per application*: at
   `WUMS_APPLICATION_ENDS` every client is dropped, and plugins register again in `ON_APPLICATION_START`.
   PCM queued across an application boundary is deliberately **not** kept – nothing is left to play it.
2. **No shared AX callback.** `AXRegisterAppFrameCallback` has one slot and a game may own it. Instead the module's
   own thread polls the position of a looping voice and refills the half that is not playing (20 ms halves, 40 ms
   buffer). Cost: ~20–40 ms output latency; benefit: no collision with the game.
3. **Voice budget.** Four voices (TV L/R, GamePad L/R) at the lowest priority. If the game runs out of voices, AX
   reclaims ours first. All streams are mixed in software, so any number of streams costs the same four voices.
4. **The microphone cannot be shared with a game that opens it first.** `MICInit` fails → `AB_ERR_BUSY`. If AudioBridge
   holds it first, a game opening it later may fail. Capture is therefore strictly on demand: opened by the first
   subscriber, closed by the last.
5. **Module memory is limited** (WUMSLoader keeps modules in a bounded region). The module holds a fixed ~60 KiB of
   state plus rings sized by clients (budget capped at 3 MiB, default), allocated at create time and never in the
   mixer.

## Threads

| Thread | Where | Does | Must never |
|---|---|---|---|
| AudioBridge service | module, core 1, priority 15 | `AxOutput::service()` (refill + AX lifecycle), `Engine::pumpMic()` | take the control mutex, allocate, wait on a client, touch the network or SD card |
| Plugin worker | plugin (std::thread) | sign-in, queue, HTTP streaming, decode, convert, submit | block the game's threads |
| Game threads | game | call the plugin's VPAD hook (a few instructions) | — |

`render()` (the real-time path) takes no lock and makes no allocation. Control-plane calls and `submit()` take one
mutex; the mixer never takes it. Rings use 32-bit atomics only (Espresso has no lock-free 8-byte atomics).

### Safe destruction while the mixer runs
Destroying a stream marks its slot *closing*, then waits (bounded, ≤250 ms) until the render pass that may have already
read it has ended (a sequence counter that is odd while `render()` runs). Only then is the ring freed; if the mixer is
stuck, the memory is kept and reclaimed on a later call. Covered by the threaded stress test under TSan/ASan.

## Ownership and isolation
* Handles carry a 24-bit generation: a destroyed handle never matches a re-used slot.
* Every call is checked against the calling client; a handle from another client gives `AB_ERR_NOT_OWNER`.
* PCM is copied in (`submit`) and out (`mic_read`): no pointer ever crosses the boundary, so no ownership question.
* Cleanup: `AB_Shutdown`, `AB_Unregister`, application end, or module teardown free everything the client held.

## Mixer
48 kHz stereo `int16`, 32-bit accumulators, clamp at the end. Per stream: linear resampler (16.16 fixed point) for
rates ≠ 48 kHz, gain ramped ~43 ms per full-scale change (no clicks on volume/duck changes), route mask (TV/GamePad),
pre-buffering (starts at `prebuffer_ms`, re-armed after an underrun so a trickling source doesn't stutter),
underrun counted once per event, optional ducking: music streams with `duck_for_voice` fall to `duck_volume` while
any `AB_STREAM_VOICE` stream has produced audio in the last 250 ms.

## Microphone hub
One capture, many subscribers: the first `AB_Mic_Open` starts the device; each subscriber has its own ring, so a slow
reader overruns only itself; the last `AB_Mic_Close` stops the device. Data is mono `int16` at the rate reported by
`AB_Mic_GetInfo` (assumed 32 kHz, **unverified**).

## The Ufin integration

```
 Ufin app ──writes──► bgmusic_queue.json (ids + names only, every track change)
 config.json (Ufin's, READ-ONLY for the plugin) ──► account (server, user id, token, device id, TLS pin)
 plugin ──► Jellyfin (Ufin's JellyfinClient, same stream URL: AAC-in-MP4) ──► Ufin's Decoder ──► swresample 48k s16 ──► AB stream
 plugin ──writes──► bgmusic_state.json (its own session) , bgmusic_plugin.json (its own settings)
```
Reused from Ufin *as compiled source* (no copy): `config_loader`, `jellyfin_client`, `http_client`/`net_conn`/`tls_conn`
(+ vendored mbedtls), `http_stream_reader`, `media/http_stream_io`, `media/decoder`, `play_queue`, `cJSON`. Not reused: the
SDL audio output, UI, video path (not needed, and they pull in heavy dependencies).

Changes inside Ufin (additive): `PlayQueue::snapshot()`, `src/bgm_handoff.{h,cpp}`, one call in `playQueueLoop`, one line
in `CMakeLists.txt`. `config.json` and its format are untouched.

## Memory budget (estimates, not measurements)

| Item | Size |
|---|---|
| Module static state (Engine, scratch, AX buffers, thread stack) | ≈ 60 KiB |
| One 1.3 s stereo music ring (`buffer_ms=1300`, rounded to 65536 frames) | 256 KiB |
| One microphone subscriber ring (500 ms at 32 kHz → 16384 samples) | 32 KiB |
| Plugin: FFmpeg AAC decode + MP4 demux, TLS session, HTTP buffers, queue of ≤300 tracks | roughly 1–2 MiB (unmeasured) |
| Plugin menu (only while open) | a few KiB |

Hardware test U9 measures these.

## Thread priority / affinity rationale
The refill must land within 20 ms; a late refill repeats 20 ms of audio (counted in `mix_late_events`). The service thread
is pinned to core 1 (Ufin's own AX code notes AX calls belong there) and given priority 15, i.e. slightly above ordinary
worker threads. This is a starting value; it is a constant at the top of `module/src/main.cpp`.
