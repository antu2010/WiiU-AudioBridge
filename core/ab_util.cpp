// ab_util.cpp -- pure helpers shared by the SDK and the tests (no module, no OS).
#include "../include/audiobridge/audiobridge.h"

#include <cstring>

extern "C" {

const char *AB_ResultToString(AB_Result r) {
    switch (r) {
        case AB_OK: return "ok";
        case AB_ERR_UNAVAILABLE: return "AudioBridge module not available";
        case AB_ERR_VERSION: return "incompatible API version";
        case AB_ERR_INVALID_ARG: return "invalid argument";
        case AB_ERR_NO_MEMORY: return "out of memory budget";
        case AB_ERR_LIMIT: return "limit reached";
        case AB_ERR_BAD_HANDLE: return "bad or stale handle";
        case AB_ERR_NOT_OWNER: return "handle belongs to another client";
        case AB_ERR_NOT_READY: return "not ready";
        case AB_ERR_BUSY: return "hardware busy";
        case AB_ERR_UNSUPPORTED: return "unsupported";
        case AB_ERR_SHUTDOWN: return "shutting down";
        case AB_ERR_ALREADY: return "already done";
        case AB_ERR_INTERNAL: return "internal error";
        default: return r >= 0 ? "ok" : "unknown error";
    }
}

void AB_StreamConfig_Default(AB_StreamConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->struct_size = sizeof(AB_StreamConfig);
    cfg->sample_rate = 48000;
    cfg->channels = 2;
    cfg->kind = AB_STREAM_MUSIC;
    cfg->route = AB_ROUTE_BOTH;
    cfg->volume = 1.0f;
    cfg->duck_volume = 0.35f;
}

uint32_t AB_ResampleLinear(AB_ResampleState *st, const int16_t *src, uint32_t srcFrames, uint32_t channels,
                           uint32_t srcRate, int16_t *dst, uint32_t dstCap, uint32_t dstRate, uint32_t *consumed) {
    if (consumed) *consumed = 0;
    if (!st || !dst || (srcFrames && !src) || channels < 1 || channels > 2 || srcRate == 0 || dstRate == 0) return 0;
    const uint32_t step = (uint32_t)(((uint64_t)srcRate << 16) / dstRate); // input frames per output frame, 16.16
    uint32_t in = 0, out = 0;
    // State: `last` is the input frame just before the "next" one (src[in]); `phase` (< 1.0 once settled) is the
    // position of the next output sample between them.
    if (!st->primed) {
        if (srcFrames == 0) return 0;
        st->last[0] = src[0];
        st->last[1] = channels == 2 ? src[1] : src[0];
        st->primed = 1;
        st->phase = 0;
        in = 1;
    }
    while (out < dstCap) {
        while (st->phase >= 0x10000u && in < srcFrames) {
            st->last[0] = src[(size_t)in * channels];
            st->last[1] = channels == 2 ? src[(size_t)in * channels + 1] : st->last[0];
            in++;
            st->phase -= 0x10000u;
        }
        if (st->phase >= 0x10000u || in >= srcFrames) break; // needs more input
        const int32_t f = (int32_t)st->phase;
        const int32_t a0 = st->last[0], b0 = src[(size_t)in * channels];
        dst[(size_t)out * channels] = (int16_t)(a0 + (int32_t)(((int64_t)(b0 - a0) * f) >> 16));
        if (channels == 2) {
            const int32_t a1 = st->last[1], b1 = src[(size_t)in * channels + 1];
            dst[(size_t)out * channels + 1] = (int16_t)(a1 + (int32_t)(((int64_t)(b1 - a1) * f) >> 16));
        }
        out++;
        st->phase += step;
    }
    if (consumed) *consumed = in;
    return out;
}

} // extern "C"
