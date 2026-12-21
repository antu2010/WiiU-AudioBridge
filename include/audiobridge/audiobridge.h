/*
 * audiobridge.h -- public C API of WiiU-AudioBridge (client SDK: libaudiobridge).
 *
 * AudioBridge is an Aroma (WUMS) module that owns a small set of shared audio output voices and the GamePad
 * microphone on behalf of any number of WUPS plugins. Plugins link libaudiobridge, which finds the module at
 * run time. If the module is not installed every call fails cleanly with AB_ERR_UNAVAILABLE.
 *
 * Conventions
 *   - Plain C, usable from C++ (extern "C").
 *   - Every function returns an AB_Result: >= 0 on success, negative on failure. AB_Succeeded() tests it.
 *   - PCM is interleaved signed 16-bit, 1 or 2 channels. A "frame" is one sample for every channel.
 *   - Nothing here blocks. AB_Audio_Submit copies what fits and tells you how much it took; AB_Mic_Read copies
 *     what is there and tells you how much that was. Poll from your own thread.
 *   - All handles are opaque, owned by the client that created them and checked on every call: a client cannot
 *     use, destroy or disturb another client's stream or microphone subscription (AB_ERR_NOT_OWNER).
 *   - Calls are thread-safe. One thread should feed a given stream and one thread should read a given
 *     microphone subscription (single-producer / single-consumer rings); different streams may be fed from
 *     different threads.
 *
 * Lifecycle of a WUPS plugin
 *   ON_APPLICATION_START : AB_Init("my plugin")   (ignore AB_ERR_UNAVAILABLE: run without audio)
 *   ... AB_Audio_CreateStream / AB_Audio_Submit ... AB_Mic_Open / AB_Mic_Read ...
 *   ON_APPLICATION_ENDS  : AB_Shutdown()
 * The module also drops every client's resources by itself when an application ends, so a plugin that forgets
 * cannot leak them into the next application.
 */
#ifndef AUDIOBRIDGE_H
#define AUDIOBRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- versioning ------------------------------------------------------------------------------------------- */

#define AB_API_VERSION_MAJOR 1
#define AB_API_VERSION_MINOR 0
#define AB_MAKE_VERSION(major, minor) ((((uint32_t)(major)) << 16) | ((uint32_t)(minor) & 0xFFFFu))
#define AB_VERSION_MAJOR(v) ((uint32_t)(v) >> 16)
#define AB_VERSION_MINOR(v) ((uint32_t)(v) & 0xFFFFu)
#define AB_API_VERSION AB_MAKE_VERSION(AB_API_VERSION_MAJOR, AB_API_VERSION_MINOR)
/* A client built against API x.y works with a module x.z where z >= y. A different major is refused. */

/* ---- results ---------------------------------------------------------------------------------------------- */

typedef int32_t AB_Result;

enum {
    AB_OK = 0,
    AB_ERR_UNAVAILABLE = -1,  /* the AudioBridge module is not loaded (or AB_Init has not succeeded)           */
    AB_ERR_VERSION = -2,      /* module and SDK speak incompatible API versions                                */
    AB_ERR_INVALID_ARG = -3,  /* null pointer, bad size, unsupported format ...                                */
    AB_ERR_NO_MEMORY = -4,    /* the module's memory budget is exhausted                                       */
    AB_ERR_LIMIT = -5,        /* too many clients / streams / subscriptions                                    */
    AB_ERR_BAD_HANDLE = -6,   /* handle is zero, stale (already destroyed) or was never issued                 */
    AB_ERR_NOT_OWNER = -7,    /* handle belongs to another client                                              */
    AB_ERR_NOT_READY = -8,    /* resource not available yet (e.g. the game has not started its audio engine)   */
    AB_ERR_BUSY = -9,         /* the hardware is in use by someone else (e.g. the game owns the microphone)    */
    AB_ERR_UNSUPPORTED = -10, /* this console / module build cannot do that                                    */
    AB_ERR_SHUTDOWN = -11,    /* the module is shutting down or the application is ending                      */
    AB_ERR_ALREADY = -12,     /* already initialised / already open                                            */
    AB_ERR_INTERNAL = -13
};

static inline bool AB_Succeeded(AB_Result r) { return r >= 0; }
const char *AB_ResultToString(AB_Result r);

/* ---- handles ---------------------------------------------------------------------------------------------- */

typedef uint32_t AB_Stream; /* 0 = invalid */
typedef uint32_t AB_MicSub; /* 0 = invalid */

/* ---- capabilities / status -------------------------------------------------------------------------------- */

enum {
    AB_CAP_PLAYBACK = 1u << 0,   /* PCM streams are supported                                                  */
    AB_CAP_MIC = 1u << 1,        /* the module has a microphone backend                                        */
    AB_CAP_RESAMPLING = 1u << 2, /* sample rates other than 48000 Hz are converted by the module               */
    AB_CAP_DUCKING = 1u << 3,    /* music streams can duck while a voice stream is active                      */
    AB_CAP_ROUTING = 1u << 4,    /* per-stream TV / GamePad routing                                            */
    AB_CAP_MIC_MULTI = 1u << 5   /* several subscribers can share the microphone                               */
};

typedef enum {
    AB_OUTPUT_NOT_STARTED = 0, /* waiting: the running application has not initialised the audio engine (AX) */
    AB_OUTPUT_RUNNING = 1,     /* streams are being mixed into AX voices                                     */
    AB_OUTPUT_UNAVAILABLE = 2, /* the output could not be set up (see AB_Status.output_error)                */
    AB_OUTPUT_SUSPENDED = 3    /* the application is ending                                                  */
} AB_OutputState;

typedef struct AB_Status {
    uint32_t struct_size;       /* set to sizeof(AB_Status) before calling                                   */
    uint32_t module_version;    /* AB_MAKE_VERSION of the loaded module                                      */
    uint32_t capabilities;      /* AB_CAP_* of the loaded module                                             */
    uint32_t output_state;      /* AB_OutputState                                                            */
    int32_t output_error;       /* last backend error code (platform specific), 0 = none                     */
    uint32_t output_generation; /* increases every time the output (re)starts; streams survive it            */
    uint32_t active_clients;
    uint32_t active_streams;
    uint32_t mic_subscribers;
    uint32_t memory_in_use;     /* bytes the module holds for rings and buffers                              */
    uint32_t mix_late_events;   /* times the mixer was too late to refill a hardware buffer half             */
} AB_Status;

/* ---- lifecycle -------------------------------------------------------------------------------------------- */

/* Connects to the module and registers this plugin as a client. `client_name` (max 31 chars) is for logs. */
AB_Result AB_Init(const char *client_name);
/* Unregisters, destroying every stream and microphone subscription this client still holds. Safe to repeat. */
AB_Result AB_Shutdown(void);
bool AB_IsAvailable(void);       /* true after a successful AB_Init                                           */
uint32_t AB_GetVersion(void);    /* version of the loaded MODULE (0 if unavailable)                           */
uint32_t AB_GetSdkVersion(void); /* version this SDK was built with (always AB_API_VERSION)                   */
AB_Result AB_GetCapabilities(uint32_t *out_caps);
AB_Result AB_GetStatus(AB_Status *out_status);

/* ---- playback --------------------------------------------------------------------------------------------- */

typedef enum {
    AB_STREAM_MUSIC = 0,  /* background music: may duck for voice                                             */
    AB_STREAM_VOICE = 1,  /* speech (calls): while active, streams with duck_for_voice are turned down        */
    AB_STREAM_EFFECT = 2  /* short sounds                                                                     */
} AB_StreamKind;

enum {
    AB_ROUTE_TV = 1u << 0,
    AB_ROUTE_GAMEPAD = 1u << 1,
    AB_ROUTE_BOTH = AB_ROUTE_TV | AB_ROUTE_GAMEPAD
};

typedef struct AB_StreamConfig {
    uint32_t struct_size;    /* sizeof(AB_StreamConfig)                                                       */
    uint32_t sample_rate;    /* 8000 .. 96000 Hz; 48000 is mixed as is, others are resampled by the module    */
    uint32_t channels;       /* 1 or 2                                                                        */
    uint32_t kind;           /* AB_StreamKind                                                                 */
    uint32_t buffer_ms;      /* ring capacity 50 .. 4000 ms (0 = default: 1000 music, 300 otherwise)          */
    uint32_t prebuffer_ms;   /* start playing once this much is queued (0 = 100); re-armed after an underrun  */
    uint32_t route;          /* AB_ROUTE_* (0 = AB_ROUTE_BOTH)                                                */
    uint32_t duck_for_voice; /* nonzero: turn down to duck_volume while a VOICE stream is active              */
    float volume;            /* 0.0 .. 1.0 initial volume                                                     */
    float duck_volume;       /* 0.0 .. 1.0 factor applied while ducked                                        */
} AB_StreamConfig;

/* Fills `cfg` with defaults: 48000 Hz, stereo, MUSIC, both outputs, volume 1.0, no ducking. */
void AB_StreamConfig_Default(AB_StreamConfig *cfg);

typedef struct AB_StreamInfo {
    uint32_t struct_size;
    uint32_t queued_frames;  /* frames waiting to be played                                                   */
    uint32_t free_frames;    /* frames AB_Audio_Submit would accept right now                                 */
    uint32_t underruns;      /* times playback ran dry after it had started                                   */
    uint32_t dropped_frames; /* frames the client offered that did not fit (Submit accepted fewer)            */
    uint32_t playing;        /* nonzero while audio is actually being rendered (not paused / prebuffering)    */
    uint64_t played_frames;  /* frames consumed by the mixer since creation, at the stream's own rate         */
} AB_StreamInfo;

AB_Result AB_Audio_CreateStream(const AB_StreamConfig *cfg, AB_Stream *out_stream);
AB_Result AB_Audio_DestroyStream(AB_Stream stream);
/* Copies up to `frames` frames of interleaved PCM. *accepted (may be NULL) = frames actually taken. */
AB_Result AB_Audio_Submit(AB_Stream stream, const int16_t *pcm, uint32_t frames, uint32_t *accepted);
AB_Result AB_Audio_SetVolume(AB_Stream stream, float volume); /* 0.0 .. 1.0 */
AB_Result AB_Audio_SetPaused(AB_Stream stream, bool paused);
AB_Result AB_Audio_SetRoute(AB_Stream stream, uint32_t route); /* AB_ROUTE_* */
AB_Result AB_Audio_SetDucking(AB_Stream stream, bool enabled, float duck_volume);
/* Discards everything queued (track change, seek). Takes effect at the next mixer pass. */
AB_Result AB_Audio_Flush(AB_Stream stream);
AB_Result AB_Audio_GetInfo(AB_Stream stream, AB_StreamInfo *out_info);

/* ---- microphone ------------------------------------------------------------------------------------------- */

typedef struct AB_MicConfig {
    uint32_t struct_size; /* sizeof(AB_MicConfig)                                                             */
    uint32_t buffer_ms;   /* this subscriber's ring capacity, 20 .. 2000 ms (0 = default 500)                 */
} AB_MicConfig;

typedef struct AB_MicInfo {
    uint32_t struct_size;
    uint32_t sample_rate;    /* Hz of the samples AB_Mic_Read returns                                         */
    uint32_t channels;       /* 1                                                                             */
    uint32_t rate_verified;  /* nonzero once the rate has been confirmed on hardware (see docs)               */
    uint32_t queued_samples; /* samples waiting for this subscriber                                           */
    uint32_t overruns;       /* samples dropped because this subscriber did not read fast enough              */
    uint32_t capturing;      /* nonzero while the hardware is delivering data                                 */
} AB_MicInfo;

/* Subscribes to the shared microphone stream; the first subscriber starts the hardware, the last one stops it.
 * AB_ERR_BUSY if the running game already owns the microphone; AB_ERR_NOT_READY if capture cannot start yet. */
AB_Result AB_Mic_Open(const AB_MicConfig *cfg, AB_MicSub *out_sub);
AB_Result AB_Mic_Read(AB_MicSub sub, int16_t *dst, uint32_t max_samples, uint32_t *out_samples);
AB_Result AB_Mic_GetInfo(AB_MicSub sub, AB_MicInfo *out_info);
AB_Result AB_Mic_Close(AB_MicSub sub);

/* ---- helpers (pure functions, no module needed) ----------------------------------------------------------- */

/* Streaming linear resampler for client-side use (e.g. microphone rate -> 48 kHz). Interleaved `channels`.
 * State is kept in `*state` (zero-initialise before the first call). Returns frames written to `dst`; stops when
 * either the input is used up or the output is full. Consumed input frames are written to *consumed. */
typedef struct AB_ResampleState {
    uint32_t phase;      /* position between two input frames, 16.16 fixed point               */
    int16_t last[2];     /* previous input frame (for interpolation across calls)              */
    uint32_t primed;     /* nonzero once `last` is valid                                       */
} AB_ResampleState;

uint32_t AB_ResampleLinear(AB_ResampleState *state, const int16_t *src, uint32_t src_frames, uint32_t channels,
                           uint32_t src_rate, int16_t *dst, uint32_t dst_capacity_frames, uint32_t dst_rate,
                           uint32_t *consumed);

#ifdef __cplusplus
}
#endif
#endif /* AUDIOBRIDGE_H */
