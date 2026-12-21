# libaudiobridge API (for plugin authors)

Header: `#include <audiobridge/audiobridge.h>` · link: `-laudiobridge` with `-L/path/to/audiobridge/sdk`; include headers from `audiobridge/include/`. The SDK can stay local—global installation is optional.
Everything is plain C (usable from C++). Full reference comments are in the header; this is the guide.

## Minimal playback plugin

```cpp
#include <wups.h>
#include <audiobridge/audiobridge.h>

static AB_Stream s;

ON_APPLICATION_START() {
    if (AB_Init("my plugin") < 0) return;                // module not installed? carry on without audio
    AB_StreamConfig cfg; AB_StreamConfig_Default(&cfg);  // 48 kHz stereo music, both outputs
    AB_Audio_CreateStream(&cfg, &s);
}
// from your own thread, whenever you have PCM:
//   uint32_t took; AB_Audio_Submit(s, pcm, frames, &took);   // took < frames -> ring full, retry the rest later
ON_APPLICATION_ENDS() { AB_Shutdown(); }                 // frees every stream you still hold
```

## Rules of the road
* **Never blocks.** `AB_Audio_Submit` copies what fits and reports how many frames it took; wait (sleep) in *your*
  thread and retry. `AB_Mic_Read` returns what is there (possibly 0).
* **One feeder per stream, one reader per microphone subscription**; different streams/subscriptions may be used from
  different threads.
* **Call `AB_Init` in `ON_APPLICATION_START` and `AB_Shutdown` in `ON_APPLICATION_ENDS`.** The module forgets all
  clients when an application ends; if you forgot to shut down, the next `AB_Init` notices the stale handle and
  re-registers.
* **Check results.** `AB_Succeeded(r)`, `AB_ResultToString(r)`. `AB_ERR_NOT_READY` / output state `AB_OUTPUT_NOT_STARTED`
  means the game has not started its audio engine yet: audio you submit is buffered and plays when it does.
* **Isolation.** You can only use handles you created (`AB_ERR_NOT_OWNER` otherwise).

## Functions

| Group | Function | Notes |
|---|---|---|
| Lifecycle | `AB_Init(name)`, `AB_Shutdown()`, `AB_IsAvailable()` | `AB_ERR_UNAVAILABLE` = module not loaded; `AB_ERR_VERSION` = incompatible |
| Info | `AB_GetVersion()` (module), `AB_GetSdkVersion()`, `AB_GetCapabilities(&caps)`, `AB_GetStatus(&st)` | set `st.struct_size = sizeof(st)` |
| Streams | `AB_Audio_CreateStream(&cfg,&s)`, `AB_Audio_DestroyStream(s)` | up to 12 streams in total across clients |
| | `AB_Audio_Submit(s, pcm, frames, &accepted)` | interleaved `int16`, 1–2 channels |
| | `AB_Audio_SetVolume`, `SetPaused`, `SetRoute`, `SetDucking`, `Flush`, `GetInfo` | `Flush` drops what is queued (track change/seek) |
| Microphone | `AB_Mic_Open(&cfg,&sub)`, `AB_Mic_Read`, `AB_Mic_GetInfo`, `AB_Mic_Close` | `AB_ERR_BUSY`: the game owns the mic |
| Helper | `AB_ResampleLinear(...)` | pure function for e.g. mic rate → 48 kHz |

### Stream configuration (`AB_StreamConfig`)
`sample_rate` 8000–96000 (48000 is mixed as is; others are resampled by the module) · `channels` 1/2 · `kind`
`AB_STREAM_MUSIC|VOICE|EFFECT` · `buffer_ms` 50–4000 (ring size is rounded up to a power of two, so the real capacity is
≥ what you ask for) · `prebuffer_ms` (default 100) · `route` `AB_ROUTE_TV|GAMEPAD|BOTH` · `duck_for_voice`/`duck_volume`
(music only) · `volume` 0–1.

### Voice and music together
Create the call audio as `AB_STREAM_VOICE` and the music as `AB_STREAM_MUSIC` with `duck_for_voice = 1`: the music turns
down while someone is speaking and recovers 250 ms after they stop.

### Microphone for a voice-chat plugin (e.g. DiiscordU)
```cpp
AB_MicSub mic; AB_Mic_Open(nullptr, &mic);
AB_MicInfo mi{sizeof(mi)}; AB_Mic_GetInfo(mic, &mi);       // mi.sample_rate: resample to 48 kHz with AB_ResampleLinear
// loop: AB_Mic_Read(mic, buf, n, &got); ... encode/send ...
```
Any number of plugins can subscribe at once. `mi.rate_verified` is 0 until the rate has been confirmed on hardware.

## ABI (module side)
The module exports `ABModule_*` functions (`include/audiobridge/audiobridge_abi.h`); plugins should not call them directly.
Compatibility rule: a major-version change may break; minor versions only add exports and trailing struct fields
(guarded by `struct_size`).
