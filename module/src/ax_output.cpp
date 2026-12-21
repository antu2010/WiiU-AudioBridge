// ax_output.cpp -- see ax_output.h.
//
// API usage here is modelled on the AX calls used by working homebrew audio backends (sndcore2/core.h and
// sndcore2/voice.h from wut): AXAcquireVoice, AXVoiceBegin/End, AXSetVoiceType, AXSetVoiceVe, AXSetVoiceDeviceMix,
// AXSetVoiceSrcRatio/SrcType, AXSetVoiceOffsets, AXSetVoiceState, AXGetVoiceOffsets, AXIsInit,
// AXGetInputSamplesPerSec, plus coreinit's DCStoreRange. See docs/VERIFICATION.md for what has / has not been
// checked against the installed headers and on hardware.
#include "ax_output.h"

#include "../../core/ab_sdlog.h"
#include "dma_mem.h"

#include <malloc.h>
#include <cmath>
#include <cstring>
#include <new>

#include <coreinit/cache.h>
#include <coreinit/dynload.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/time.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <sndcore2/voice.h>

namespace abmod {

#define AXLOG(...) absl::log("ax", __VA_ARGS__)

namespace {
constexpr uint32_t kHalfFrames = 960;               // 20 ms at 48 kHz
constexpr uint32_t kBufFrames = 2 * kHalfFrames;    // 40 ms looping buffer per voice
constexpr uint32_t kVoicePriority = 1;              // lowest: AX reclaims our voices before the game's
constexpr int kTvL = 0, kTvR = 1, kDrcL = 2, kDrcR = 3;
}


// ---- run-time binding of sndcore2 -----------------------------------------------------------------------------------
// WHY: this module is loaded once, at boot, in the context of the Wii U Menu. Functions it imports the normal way
// (through wut's sndcore2 stubs) are bound to THAT process's copy of sndcore2; every application gets a fresh copy, so
// from the module the game's audio engine was invisible (AXIsInit() always 0 -- seen in the first hardware log).
// Looking the functions up with OSDynLoad *while the application runs* binds them to the application's own library.
#define AB_AX_FUNCS(X)                                                                                          \
    X(AXIsInit) X(AXAcquireVoice) X(AXFreeVoice) X(AXSetVoiceState) X(AXVoiceBegin) \
    X(AXVoiceEnd) X(AXSetVoiceType) X(AXSetVoiceVe) X(AXSetVoiceDeviceMix) X(AXSetVoiceSrcRatio)               \
    X(AXSetVoiceSrcType) X(AXSetVoiceOffsets) X(AXGetVoiceOffsets) X(AXIsVoiceRunning)

struct AxOutput::AxApi {
    OSDynLoad_Module module = nullptr;
    bool ok = false;
#define AB_DECL(name) decltype(&::name) name = nullptr;
    AB_AX_FUNCS(AB_DECL)
#undef AB_DECL
    // Optional: the older snd_core.rpl (used by e.g. Mario Kart 8) does not export it. Without it the renderer is assumed
    // to run at 48 kHz, the usual choice on Wii U.
    decltype(&::AXGetInputSamplesPerSec) AXGetInputSamplesPerSec = nullptr;
};

void AxOutput::unbindApi() {
    if (!api_) return;
    if (api_->module) OSDynLoad_Release(api_->module);
    delete api_;
    api_ = nullptr;
}

// Cafe OS has two audio libraries with the same AX functions: the newer sndcore2.rpl (what wut names) and the older
// snd_core.rpl. Which one a game loads depends on the game (the first hardware log showed Mario Kart 8 never loads
// "sndcore2"), so both names are tried and the log says what was found.
static const char *const kAxLibNames[] = {"sndcore2", "snd_core"};

bool AxOutput::tryBind(const char *name, bool force) {
    OSDynLoad_Module loaded = nullptr;
    const int rc = (int)OSDynLoad_IsModuleLoaded(name, &loaded);
    if (!force && (rc != OS_DYNLOAD_OK || !loaded)) return false;     // normal path: only attach to what the application loaded
    AxApi *api = new (std::nothrow) AxApi();
    if (!api) return false;
    if (OSDynLoad_Acquire(name, &api->module) != OS_DYNLOAD_OK) { delete api; return false; }
    bool all = true;
#define AB_FIND(fn) \
    if (OSDynLoad_FindExport(api->module, OS_DYNLOAD_EXPORT_FUNC, #fn, (void **)&api->fn) != OS_DYNLOAD_OK) { all = false; if (missingLogs_++ < 6) AXLOG("%s: export not found: %s", name, #fn); }
    AB_AX_FUNCS(AB_FIND)
#undef AB_FIND
    if (!all) { OSDynLoad_Release(api->module); delete api; return false; }
    if (OSDynLoad_FindExport(api->module, OS_DYNLOAD_EXPORT_FUNC, "AXGetInputSamplesPerSec", (void **)&api->AXGetInputSamplesPerSec) != OS_DYNLOAD_OK)
        api->AXGetInputSamplesPerSec = nullptr;
    api->ok = true;
    // A library we had to load ourselves is only useful if it shows a running audio engine; otherwise let it go again.
    if (force && !api->AXIsInit()) { OSDynLoad_Release(api->module); delete api; return false; }
    unbindApi();
    api_ = api;
    AXLOG("bound to the application's '%s'%s", name, force ? " (loaded on demand)" : "");
    return true;
}

void AxOutput::bindApi() {
    if (api_ && api_->ok) return;
    for (const char *name : kAxLibNames)
        if (tryBind(name, false)) return;
    const uint64_t t = OSGetSystemTime();
    if (t - lastDiagTicks_ > OSSecondsToTicks(10)) {                  // say what the loader reports, so the log explains the silence
        lastDiagTicks_ = t;
        OSDynLoad_Module h0 = nullptr, h1 = nullptr;
        const int r0 = (int)OSDynLoad_IsModuleLoaded(kAxLibNames[0], &h0);
        const int r1 = (int)OSDynLoad_IsModuleLoaded(kAxLibNames[1], &h1);
        AXLOG("no AX library loaded yet: %s rc=%d handle=%p, %s rc=%d handle=%p", kAxLibNames[0], r0, (void *)h0, kAxLibNames[1], r1, (void *)h1);
    }
    // Last resort, ten seconds into the application: load each library ourselves and keep it only if its engine is running.
    if (appStartTicks_ && t - appStartTicks_ > OSSecondsToTicks(10) && t >= nextForceTicks_) {
        nextForceTicks_ = t + OSSecondsToTicks(5);
        for (const char *name : kAxLibNames)
            if (tryBind(name, true)) return;
    }
}

void AxOutput::onApplicationStart() {
    appStartTicks_ = OSGetSystemTime();
    lastDiagTicks_ = 0;
    nextForceTicks_ = 0;
    startFailures_ = 0;
    missingLogs_ = 0;
    fills_ = 0;
}

// The renderer rate of the older snd_core cannot be queried (no AXGetInputSamplesPerSec), so it is measured: each flip of
// the voice between its two halves is 960 frames, and the time per flip gives the rate the AX renderer consumes samples at
// (the first hardware log: ~33 flips per second = 32 kHz in Mario Kart 8). Our 48 kHz audio is then converted by AX.
void AxOutput::applyRenderRate(uint32_t rate) {
    for (int i = 0; i < 4; i++) api_->AXVoiceBegin((AXVoice *)voices_[i]);
    for (int i = 0; i < 4; i++) {
        AXVoice *v = (AXVoice *)voices_[i];
        api_->AXSetVoiceSrcRatio(v, 48000.0f / (float)rate);
        api_->AXSetVoiceSrcType(v, rate == 48000 ? AX_VOICE_SRC_TYPE_NONE : AX_VOICE_SRC_TYPE_LINEAR);
    }
    for (int i = 3; i >= 0; i--) api_->AXVoiceEnd((AXVoice *)voices_[i]);
    axRate_ = rate;
    lateMs_ = 30;   // our data is always 48 kHz once the SRC ratio is right: a half is 20 ms, "late" = more than 1.5 halves
}

void AxOutput::releaseVoices(bool axAlive) {
    for (int i = 0; i < 4; i++) {
        if (voices_[i] && axAlive && api_) {
            AXVoice *v = (AXVoice *)voices_[i];
            api_->AXSetVoiceState(v, AX_VOICE_STATE_STOPPED);
            api_->AXFreeVoice(v);
        }
        voices_[i] = nullptr;
        if (buf_[i]) { dma::free(buf_[i]); buf_[i] = nullptr; }
    }
    if (stereoTv_) { free(stereoTv_); stereoTv_ = nullptr; }
    if (stereoDrc_) { free(stereoDrc_); stereoDrc_ = nullptr; }
}

void AxOutput::fail(const char* what, int code) {
    if (startFailures_++ < 5) AXLOG("start failed: %s (code %d), will retry", what, code);   // not every retry: the log would drown
}

bool AxOutput::tryStart() {
    if (!api_ || !api_->AXIsInit()) return false;                       // the application has not started its audio engine
    axRate_ = api_->AXGetInputSamplesPerSec ? api_->AXGetInputSamplesPerSec() : 48000;
    if (!api_->AXGetInputSamplesPerSec && startFailures_ < 1) AXLOG("this AX library has no AXGetInputSamplesPerSec: assuming a 48000 Hz renderer");
    if (axRate_ == 0) { fail("AXGetInputSamplesPerSec returned 0", 0); return false; }

    for (int i = 0; i < 4; i++) {
        // The audio hardware reads these samples by DMA at PHYSICAL addresses. The module's own heap (and, as the log of
        // the fifth run showed, also what MEMAllocFromDefaultHeapEx returns inside this module: 0x81c.. in every process)
        // is a virtual area where virtual != physical, so the voices read unrelated memory = a constant tone. dma::alloc
        // takes the memory from the running process's MEM2 base heap and logs the effective and physical address.
        buf_[i] = (int16_t *)dma::alloc(kBufFrames * sizeof(int16_t), "voice buffer");
        if (i == 0) AXLOG("voice buffer at %p, physical 0x%08x (module object at %p)", (void *)buf_[i], (unsigned)dma::physical(buf_[i]), (void *)this);
        if (!buf_[i]) { fail("voice buffer allocation", i); releaseVoices(true); engine_.setOutputState(AB_OUTPUT_UNAVAILABLE, -1); return false; }
        memset(buf_[i], 0, kBufFrames * sizeof(int16_t));
        DCStoreRange(buf_[i], kBufFrames * sizeof(int16_t));
    }
    selfTest_ = absl::fileExists(AB_SDLOG_DIR "/audiobridge_selftest.on");
    selfPhase_ = 0.0f;
    if (selfTest_) AXLOG("SELF TEST ON: playing a quiet 440 Hz sine on TV and GamePad instead of the mixer (delete audiobridge_selftest.on to turn it off)");
    stereoTv_ = memalign(64, kHalfFrames * 2 * sizeof(int16_t));
    stereoDrc_ = memalign(64, kHalfFrames * 2 * sizeof(int16_t));
    if (!stereoTv_ || !stereoDrc_) { fail("scratch allocation", 0); releaseVoices(true); engine_.setOutputState(AB_OUTPUT_UNAVAILABLE, -1); return false; }

    for (int i = 0; i < 4; i++) {
        voices_[i] = api_->AXAcquireVoice(kVoicePriority, nullptr, nullptr);
        if (!voices_[i]) {                                 // all voices taken by the application: try again later
            fail("AXAcquireVoice returned null (no free voice)", i);
            releaseVoices(true);
            engine_.setOutputState(AB_OUTPUT_NOT_STARTED, 1 /* no free AX voice */);
            return false;
        }
    }

    // Start all four voices inside one Begin/End bracket so that left and right begin on the same AX frame.
    for (int i = 0; i < 4; i++) api_->AXVoiceBegin((AXVoice *)voices_[i]);
    for (int i = 0; i < 4; i++) {
        AXVoice *v = (AXVoice *)voices_[i];
        api_->AXSetVoiceType(v, 0);
        AXVoiceVeData ve;
        memset(&ve, 0, sizeof(ve));
        ve.volume = 0x8000;
        api_->AXSetVoiceVe(v, &ve);

        const bool tv = (i == kTvL || i == kTvR);
        const bool left = (i == kTvL || i == kDrcL);
        AXVoiceDeviceMixData mix[6];
        memset(mix, 0, sizeof(mix));
        mix[left ? 0 : 1].bus[0].volume = 0x8000;          // channel 0 = left speaker, 1 = right
        AXVoiceDeviceMixData silent[6];
        memset(silent, 0, sizeof(silent));
        api_->AXSetVoiceDeviceMix(v, tv ? AX_DEVICE_TYPE_TV : AX_DEVICE_TYPE_DRC, 0, mix);
        api_->AXSetVoiceDeviceMix(v, tv ? AX_DEVICE_TYPE_DRC : AX_DEVICE_TYPE_TV, 0, silent);

        // The application chose AX's input rate (32 or 48 kHz); convert our fixed 48 kHz to it.
        api_->AXSetVoiceSrcRatio(v, 48000.0f / (float)axRate_);
        api_->AXSetVoiceSrcType(v, axRate_ == 48000 ? AX_VOICE_SRC_TYPE_NONE : AX_VOICE_SRC_TYPE_LINEAR);

        AXVoiceOffsets offs;
        memset(&offs, 0, sizeof(offs));
        offs.dataType = AX_VOICE_FORMAT_LPCM16;
        offs.loopingEnabled = AX_VOICE_LOOP_ENABLED;
        offs.loopOffset = 0;
        offs.endOffset = kBufFrames - 1;                    // UNVERIFIED: last sample index (see VERIFICATION.md)
        offs.currentOffset = 0;
        offs.data = buf_[i];
        api_->AXSetVoiceOffsets(v, &offs);
        api_->AXSetVoiceState(v, AX_VOICE_STATE_PLAYING);
    }
    for (int i = 3; i >= 0; i--) api_->AXVoiceEnd((AXVoice *)voices_[i]);

    AXLOG("voices started: input rate %u Hz, 4 voices, %u frames per half", (unsigned)axRate_, (unsigned)kHalfFrames);
    running_ = true;
    rateKnown_ = api_->AXGetInputSamplesPerSec != nullptr;   // otherwise measured below
    flips_ = 0;
    runStartTicks_ = OSGetSystemTime();
    lateMs_ = rateKnown_ ? 30 : 45;                        // until the rate is measured a half can last up to 30 ms
    lastHalf_ = -1;                                         // force the first refill (half 1) immediately
    lastFillTicks_ = OSGetSystemTime();
    engine_.setOutputState(AB_OUTPUT_RUNNING, 0);
    return true;
}

void AxOutput::refill(uint32_t half) {
    int16_t *tv = (int16_t *)stereoTv_;
    int16_t *drc = (int16_t *)stereoDrc_;
    if (selfTest_) {
        // Known signal that does not depend on the engine, the plugin or the network: if THIS is heard as a clean tone, the
        // DMA path is right; if it is still the loud constant tone, the problem is in the voice setup (see VERIFICATION.md).
        const float step = 2.0f * 3.14159265f * 440.0f / 48000.0f;
        for (uint32_t f = 0; f < kHalfFrames; f++) {
            const int16_t v = (int16_t)(3000.0f * sinf(selfPhase_));
            selfPhase_ += step;
            if (selfPhase_ > 6.2831853f) selfPhase_ -= 6.2831853f;
            tv[2 * f] = tv[2 * f + 1] = drc[2 * f] = drc[2 * f + 1] = v;
        }
    } else {
        engine_.render(tv, drc, kHalfFrames);
    }
    for (uint32_t f = 0; f < kHalfFrames; f++) {
        buf_[kTvL][half * kHalfFrames + f] = tv[2 * f];
        buf_[kTvR][half * kHalfFrames + f] = tv[2 * f + 1];
        buf_[kDrcL][half * kHalfFrames + f] = drc[2 * f];
        buf_[kDrcR][half * kHalfFrames + f] = drc[2 * f + 1];
    }
    for (int i = 0; i < 4; i++) DCStoreRange(buf_[i] + half * kHalfFrames, kHalfFrames * sizeof(int16_t)); // AX reads via DMA
}

void AxOutput::service() {
    // Until the application has loaded its own sndcore2 there is nothing to attach to; look again every half second.
    if (!api_ || !api_->ok) {
        const uint64_t t = OSGetSystemTime();
        if (t >= nextBindTicks_) { nextBindTicks_ = t + OSMillisecondsToTicks(500); bindApi(); }
    }
    const bool axAlive = (api_ && api_->ok) ? api_->AXIsInit() : false;
    if (axAlive != lastAlive_) { lastAlive_ = axAlive; AXLOG("AXIsInit changed to %d (output running: %d)", axAlive ? 1 : 0, running_ ? 1 : 0); }
    {
        const uint64_t t = OSGetSystemTime();
        if (t - lastBeat_ > OSSecondsToTicks(5)) {      // heartbeat every 5 s: shows at a glance where things stand
            lastBeat_ = t;
            const ab::EngineStats st = engine_.stats();
            uint32_t offs = 0;
            int voiceRunning = -1;
            if (running_ && axAlive) {
                AXVoiceOffsets o;
                api_->AXGetVoiceOffsets((AXVoice *)voices_[kTvL], &o);
                offs = o.currentOffset;
                voiceRunning = api_->AXIsVoiceRunning((AXVoice *)voices_[kTvL]) ? 1 : 0;   // 0 = AX is not playing our voice
            }
            AXLOG("heartbeat: AXIsInit=%d running=%d streams=%u renderPasses=%u fills=%u late=%u state=%d voiceOffset=%u voiceRunning=%d",
                  axAlive ? 1 : 0, running_ ? 1 : 0, (unsigned)engine_.activeStreamCount(), (unsigned)engine_.renderPasses(),
                  (unsigned)fills_, (unsigned)st.mixLate, (int)st.outputState, (unsigned)offs, voiceRunning);
        }
    }
    if (running_ && !axAlive) {                             // the application shut AX down: our voices are gone
        AXLOG("the application shut its audio engine down: voices dropped");
        releaseVoices(false);
        running_ = false;
        engine_.setMixerRunning(false);
        engine_.setOutputState(AB_OUTPUT_NOT_STARTED, 0);
        return;
    }
    if (!running_) {
        if (!axAlive) return;
        const uint64_t now = OSGetSystemTime();
        if (now < nextRetryTicks_) return;
        if (!tryStart()) { nextRetryTicks_ = now + OSMillisecondsToTicks(250); return; }
        engine_.setMixerRunning(true);
    }

    AXVoiceOffsets o;
    api_->AXGetVoiceOffsets((AXVoice *)voices_[kTvL], &o);
    const int playing = o.currentOffset >= kHalfFrames ? 1 : 0;
    if (playing == lastHalf_) return;
    const uint64_t now = OSGetSystemTime();
    if (lastHalf_ >= 0 && now - lastFillTicks_ > OSMillisecondsToTicks(lateMs_)) engine_.noteMixLate(); // missed > 1 half
    if (lastHalf_ >= 0) flips_++;
    lastHalf_ = playing;
    lastFillTicks_ = now;
    refill((uint32_t)(1 - playing));                        // fill the half that is NOT being played
    if (++fills_ <= 3) AXLOG("refill #%u (voice was in half %d)", (unsigned)fills_, playing);
    if (!rateKnown_ && now - runStartTicks_ > OSSecondsToTicks(1) + OSMillisecondsToTicks(200) && flips_ >= 20) {
        rateKnown_ = true;
        const uint64_t ms = OSTicksToMilliseconds(now - runStartTicks_);
        const uint32_t measured = (uint32_t)((uint64_t)flips_ * kHalfFrames * 1000ull / (ms ? ms : 1));
        uint32_t rate = axRate_;
        if (measured > 28000 && measured < 36000) rate = 32000;
        else if (measured > 43000 && measured < 53000) rate = 48000;
        AXLOG("measured AX renderer rate: %u Hz (%u flips in %u ms) -> using %u Hz", (unsigned)measured, (unsigned)flips_, (unsigned)ms, (unsigned)rate);
        if (rate != axRate_) applyRenderRate(rate);
    }
}

void AxOutput::stop() {
    if (running_) {
        releaseVoices(api_ && api_->ok && api_->AXIsInit());
        running_ = false;
        engine_.setMixerRunning(false);
        engine_.setOutputState(AB_OUTPUT_SUSPENDED, 0);
    }
    // Let go of the application's sndcore2: holding a reference must not keep the library alive past the application.
    unbindApi();
}

} // namespace abmod
