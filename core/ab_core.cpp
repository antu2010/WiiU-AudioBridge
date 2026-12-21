// ab_core.cpp -- see ab_core.h for the design.
#include "ab_core.h"

#include <algorithm>

namespace ab {

namespace {

constexpr uint32_t kDefaultMusicBufferMs = 1000;
constexpr uint32_t kDefaultOtherBufferMs = 300;
constexpr uint32_t kDefaultPrebufferMs = 100;
constexpr uint32_t kDefaultMicBufferMs = 500;
constexpr int32_t kGainSlewPerFrame = 16;       // Q15 per output frame: a full-scale change takes ~43 ms
constexpr uint32_t kVoiceHoldFrames = 12000;     // 250 ms of "voice is active" after the last voice audio
constexpr float kDefaultDuck = 0.35f;

inline uint32_t toQ15(float v) {
    if (!(v > 0.0f)) return 0;           // also catches NaN
    if (v >= 1.0f) return 32768;
    return (uint32_t)(v * 32768.0f + 0.5f);
}
inline int16_t clamp16(int32_t v) { return v > 32767 ? 32767 : (v < -32768 ? -32768 : (int16_t)v); }

} // namespace

Engine::Engine(IMicBackend *mic, uint32_t memoryBudgetBytes) : mic_(mic), memBudget_(memoryBudgetBytes) {
    memset(acc_, 0, sizeof(acc_));
    memset(micScratch_, 0, sizeof(micScratch_));
}

Engine::~Engine() { dropAllClients(); }

bool Engine::splitHandle(uint32_t h, uint32_t *index, uint32_t *generation, uint32_t limit) {
    const uint32_t low = h & 0xFFu;
    const uint32_t gen = h >> 8;
    if (low == 0 || low > limit || gen == 0) return false;
    *index = low - 1;
    *generation = gen;
    return true;
}

bool Engine::charge(size_t bytes) {
    const uint32_t used = memUsed_.load(std::memory_order_relaxed);
    if (bytes > memBudget_ || used > memBudget_ - (uint32_t)bytes) return false;
    memUsed_.fetch_add((uint32_t)bytes, std::memory_order_relaxed);
    return true;
}
void Engine::refund(size_t bytes) { memUsed_.fetch_sub((uint32_t)bytes, std::memory_order_relaxed); }

// ------------------------------------------------------------------------------------------------ clients

AB_Result Engine::registerClient(const char *name, uint32_t apiVersion, uint32_t *outClient) {
    if (!outClient) return AB_ERR_INVALID_ARG;
    *outClient = 0;
    if (AB_VERSION_MAJOR(apiVersion) != AB_API_VERSION_MAJOR || AB_VERSION_MINOR(apiVersion) > AB_API_VERSION_MINOR)
        return AB_ERR_VERSION;
    LockGuard g(lock_);
    for (uint32_t i = 0; i < kMaxClients; i++) {
        if (clients_[i].used) continue;
        clients_[i].used = true;
        clients_[i].handle = makeHandle(i, nextGeneration());
        memset(clients_[i].name, 0, sizeof(clients_[i].name));
        if (name) {
            for (size_t k = 0; k + 1 < sizeof(clients_[i].name) && name[k]; k++) clients_[i].name[k] = name[k];
        }
        *outClient = clients_[i].handle;
        return AB_OK;
    }
    return AB_ERR_LIMIT;
}

AB_Result Engine::checkClient(uint32_t client) const {
    uint32_t idx, gen;
    if (!splitHandle(client, &idx, &gen, kMaxClients)) return AB_ERR_BAD_HANDLE;
    if (!clients_[idx].used || clients_[idx].handle != client) return AB_ERR_BAD_HANDLE;
    return AB_OK;
}

AB_Result Engine::unregisterClient(uint32_t client) {
    LockGuard g(lock_);
    AB_Result r = checkClient(client);
    if (r != AB_OK) return r;
    for (uint32_t i = 0; i < kMaxStreams; i++)
        if (streams_[i].state.load(std::memory_order_acquire) == kActive && streams_[i].owner == client)
            destroyStreamLocked(streams_[i]);
    for (uint32_t i = 0; i < kMaxMicSubs; i++)
        if (micSubs_[i].state.load(std::memory_order_acquire) == kActive && micSubs_[i].owner == client)
            closeMicSubLocked(micSubs_[i]);
    uint32_t idx, gen;
    splitHandle(client, &idx, &gen, kMaxClients);
    clients_[idx].used = false;
    clients_[idx].handle = 0;
    reclaimLocked();
    return AB_OK;
}

AB_Result Engine::getCapabilities(uint32_t client, uint32_t *out) {
    if (!out) return AB_ERR_INVALID_ARG;
    LockGuard g(lock_);
    AB_Result r = checkClient(client);
    if (r != AB_OK) return r;
    uint32_t caps = AB_CAP_PLAYBACK | AB_CAP_RESAMPLING | AB_CAP_DUCKING | AB_CAP_ROUTING;
    if (mic_) caps |= AB_CAP_MIC | AB_CAP_MIC_MULTI;
    *out = caps;
    return AB_OK;
}

AB_Result Engine::getStatus(uint32_t client, AB_Status *out) {
    if (!out || out->struct_size < 8) return AB_ERR_INVALID_ARG;
    LockGuard g(lock_);
    AB_Result r = checkClient(client);
    if (r != AB_OK) return r;
    AB_Status s;
    memset(&s, 0, sizeof(s));
    s.struct_size = sizeof(AB_Status);
    s.module_version = AB_API_VERSION;
    s.capabilities = AB_CAP_PLAYBACK | AB_CAP_RESAMPLING | AB_CAP_DUCKING | AB_CAP_ROUTING |
                     (mic_ ? (AB_CAP_MIC | AB_CAP_MIC_MULTI) : 0u);
    s.output_state = outputState_.load(std::memory_order_relaxed);
    s.output_error = outputError_.load(std::memory_order_relaxed);
    s.output_generation = outputGen_.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < kMaxClients; i++) s.active_clients += clients_[i].used ? 1u : 0u;
    s.active_streams = streamCount_.load(std::memory_order_relaxed);
    s.mic_subscribers = micSubCount_.load(std::memory_order_relaxed);
    s.memory_in_use = memUsed_.load(std::memory_order_relaxed);
    s.mix_late_events = mixLate_.load(std::memory_order_relaxed);
    const uint32_t n = out->struct_size < sizeof(s) ? out->struct_size : (uint32_t)sizeof(s);
    memcpy(out, &s, n);
    return AB_OK;
}

// ------------------------------------------------------------------------------------------------ streams

AB_Result Engine::findStream(uint32_t client, AB_Stream h, Stream **out) {
    AB_Result r = checkClient(client);
    if (r != AB_OK) return r;
    uint32_t idx, gen;
    if (!splitHandle(h, &idx, &gen, kMaxStreams)) return AB_ERR_BAD_HANDLE;
    Stream &s = streams_[idx];
    if (s.state.load(std::memory_order_acquire) != kActive || s.handle != h) return AB_ERR_BAD_HANDLE;
    if (s.owner != client) return AB_ERR_NOT_OWNER;
    *out = &s;
    return AB_OK;
}

AB_Result Engine::createStream(uint32_t client, const AB_StreamConfig *cfg, AB_Stream *out) {
    if (!cfg || !out) return AB_ERR_INVALID_ARG;
    *out = 0;
    if (cfg->struct_size < sizeof(AB_StreamConfig)) return AB_ERR_INVALID_ARG;
    if (cfg->sample_rate < 8000 || cfg->sample_rate > 96000) return AB_ERR_INVALID_ARG;
    if (cfg->channels < 1 || cfg->channels > 2) return AB_ERR_INVALID_ARG;
    if (cfg->kind > AB_STREAM_EFFECT) return AB_ERR_INVALID_ARG;
    if (cfg->buffer_ms != 0 && (cfg->buffer_ms < 50 || cfg->buffer_ms > 4000)) return AB_ERR_INVALID_ARG;
    if (cfg->route & ~(uint32_t)AB_ROUTE_BOTH) return AB_ERR_INVALID_ARG;

    LockGuard g(lock_);
    AB_Result r = checkClient(client);
    if (r != AB_OK) return r;
    reclaimLocked();

    Stream *slot = nullptr;
    uint32_t index = 0;
    for (uint32_t i = 0; i < kMaxStreams; i++)
        if (streams_[i].state.load(std::memory_order_acquire) == kFree) { slot = &streams_[i]; index = i; break; }
    if (!slot) return AB_ERR_LIMIT;

    uint32_t bufferMs = cfg->buffer_ms ? cfg->buffer_ms
                                       : (cfg->kind == AB_STREAM_MUSIC ? kDefaultMusicBufferMs : kDefaultOtherBufferMs);
    uint32_t bufferFrames = (uint32_t)(((uint64_t)cfg->sample_rate * bufferMs) / 1000u);
    const uint32_t cap = PcmRing::roundUpPow2(bufferFrames < 16 ? 16 : bufferFrames);
    const size_t bytes = (size_t)cap * cfg->channels * sizeof(int16_t);
    if (!charge(bytes)) return AB_ERR_NO_MEMORY;
    if (!slot->ring.init(cap, cfg->channels)) { refund(bytes); return AB_ERR_NO_MEMORY; }

    const uint32_t preMs = cfg->prebuffer_ms ? cfg->prebuffer_ms : kDefaultPrebufferMs;
    uint32_t preFrames = (uint32_t)(((uint64_t)cfg->sample_rate * preMs) / 1000u);
    if (preFrames > slot->ring.capacityFrames() / 2) preFrames = slot->ring.capacityFrames() / 2; // must be reachable
    if (preFrames < 1) preFrames = 1;

    slot->owner = client;
    slot->rate = cfg->sample_rate;
    slot->channels = cfg->channels;
    slot->kind = cfg->kind;
    slot->prebufferFrames = preFrames;
    slot->volumeQ15.store(toQ15(cfg->volume), std::memory_order_relaxed);
    slot->paused.store(0, std::memory_order_relaxed);
    slot->route.store(cfg->route ? cfg->route : (uint32_t)AB_ROUTE_BOTH, std::memory_order_relaxed);
    slot->duckEnabled.store(cfg->duck_for_voice && cfg->kind == AB_STREAM_MUSIC ? 1u : 0u, std::memory_order_relaxed);
    slot->duckQ15.store(toQ15(cfg->duck_volume > 0.0f ? cfg->duck_volume : kDefaultDuck), std::memory_order_relaxed);
    slot->underruns.store(0, std::memory_order_relaxed);
    slot->dropped.store(0, std::memory_order_relaxed);
    slot->playing.store(0, std::memory_order_relaxed);
    slot->playedLo.store(0, std::memory_order_relaxed);
    slot->playedHi.store(0, std::memory_order_relaxed);
    slot->started = false;
    slot->gainQ15 = 0;
    slot->pos = 0;
    slot->handle = makeHandle(index, nextGeneration());
    slot->state.store(kActive, std::memory_order_release); // publish: from here the mixer may see it
    streamCount_.fetch_add(1, std::memory_order_release);
    *out = slot->handle;
    return AB_OK;
}

uint32_t Engine::closeBarrier(bool *safe) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    uint32_t seq = renderSeq_.load(std::memory_order_seq_cst);
    if (!mixerRunning_.load(std::memory_order_acquire) || (seq & 1u) == 0) { *safe = true; return seq; }
    // A render pass is in progress and may have read the slot before it was closed: wait for that pass to end.
    for (int i = 0; i < 250; i++) {
        if (renderSeq_.load(std::memory_order_seq_cst) != seq || !mixerRunning_.load(std::memory_order_acquire)) {
            *safe = true;
            return seq;
        }
        sleepMs(1);
    }
    *safe = false; // the mixer is stuck inside render(); keep the memory and retry in reclaimLocked()
    return seq;
}

void Engine::destroyStreamLocked(Stream &s) {
    s.state.store(kClosing, std::memory_order_seq_cst);
    streamCount_.fetch_sub(1, std::memory_order_release);
    bool safe = false;
    s.closeSeq = closeBarrier(&safe);
    if (safe) {
        refund(s.ring.bytes());
        s.ring.release();
        s.handle = 0;
        s.owner = 0;
        s.state.store(kFree, std::memory_order_release);
    }
}

void Engine::reclaimLocked() {
    for (uint32_t i = 0; i < kMaxStreams; i++) {
        Stream &s = streams_[i];
        if (s.state.load(std::memory_order_acquire) != kClosing) continue;
        const uint32_t seq = renderSeq_.load(std::memory_order_seq_cst);
        if (mixerRunning_.load(std::memory_order_acquire) && seq == s.closeSeq && (seq & 1u)) continue;
        refund(s.ring.bytes());
        s.ring.release();
        s.handle = 0;
        s.owner = 0;
        s.state.store(kFree, std::memory_order_release);
    }
}

AB_Result Engine::destroyStream(uint32_t client, AB_Stream stream) {
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    destroyStreamLocked(*s);
    return AB_OK;
}

AB_Result Engine::submit(uint32_t client, AB_Stream stream, const int16_t *pcm, uint32_t frames, uint32_t *accepted) {
    if (accepted) *accepted = 0;
    if (frames && !pcm) return AB_ERR_INVALID_ARG;
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    const uint32_t taken = frames ? s->ring.push(pcm, frames) : 0;
    if (taken < frames) s->dropped.fetch_add(frames - taken, std::memory_order_relaxed);
    if (accepted) *accepted = taken;
    return AB_OK;
}

AB_Result Engine::setVolume(uint32_t client, AB_Stream stream, float volume) {
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    s->volumeQ15.store(toQ15(volume), std::memory_order_relaxed);
    return AB_OK;
}

AB_Result Engine::setPaused(uint32_t client, AB_Stream stream, bool paused) {
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    s->paused.store(paused ? 1u : 0u, std::memory_order_relaxed);
    return AB_OK;
}

AB_Result Engine::setRoute(uint32_t client, AB_Stream stream, uint32_t route) {
    if (route == 0 || (route & ~(uint32_t)AB_ROUTE_BOTH)) return AB_ERR_INVALID_ARG;
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    s->route.store(route, std::memory_order_relaxed);
    return AB_OK;
}

AB_Result Engine::setDucking(uint32_t client, AB_Stream stream, bool enabled, float duckVolume) {
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    if (s->kind != AB_STREAM_MUSIC && enabled) return AB_ERR_INVALID_ARG; // only music ducks
    s->duckQ15.store(toQ15(duckVolume), std::memory_order_relaxed);
    s->duckEnabled.store(enabled ? 1u : 0u, std::memory_order_relaxed);
    return AB_OK;
}

AB_Result Engine::flush(uint32_t client, AB_Stream stream) {
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    s->ring.requestFlush();
    return AB_OK;
}

AB_Result Engine::streamInfo(uint32_t client, AB_Stream stream, AB_StreamInfo *out) {
    if (!out || out->struct_size < sizeof(AB_StreamInfo)) return AB_ERR_INVALID_ARG;
    LockGuard g(lock_);
    Stream *s = nullptr;
    AB_Result r = findStream(client, stream, &s);
    if (r != AB_OK) return r;
    AB_StreamInfo i;
    memset(&i, 0, sizeof(i));
    i.struct_size = sizeof(i);
    i.queued_frames = s->ring.availableFrames();
    i.free_frames = s->ring.freeFrames();
    i.underruns = s->underruns.load(std::memory_order_relaxed);
    i.dropped_frames = s->dropped.load(std::memory_order_relaxed);
    i.playing = s->playing.load(std::memory_order_relaxed);
    uint32_t hi, lo, hi2;
    do {   // the mixer is the only writer of these two 32-bit halves; re-read until they are consistent
        hi = s->playedHi.load(std::memory_order_acquire);
        lo = s->playedLo.load(std::memory_order_acquire);
        hi2 = s->playedHi.load(std::memory_order_acquire);
    } while (hi != hi2);
    i.played_frames = ((uint64_t)hi << 32) | lo;
    *out = i;
    return AB_OK;
}

// ------------------------------------------------------------------------------------------------ microphone

AB_Result Engine::findMicSub(uint32_t client, AB_MicSub h, MicSub **out) {
    AB_Result r = checkClient(client);
    if (r != AB_OK) return r;
    uint32_t idx, gen;
    if (!splitHandle(h, &idx, &gen, kMaxMicSubs)) return AB_ERR_BAD_HANDLE;
    MicSub &m = micSubs_[idx];
    if (m.state.load(std::memory_order_acquire) != kActive || m.handle != h) return AB_ERR_BAD_HANDLE;
    if (m.owner != client) return AB_ERR_NOT_OWNER;
    *out = &m;
    return AB_OK;
}

AB_Result Engine::micOpen(uint32_t client, const AB_MicConfig *cfg, AB_MicSub *out) {
    if (!out) return AB_ERR_INVALID_ARG;
    *out = 0;
    uint32_t bufMs = kDefaultMicBufferMs;
    if (cfg) {
        if (cfg->struct_size < sizeof(AB_MicConfig)) return AB_ERR_INVALID_ARG;
        if (cfg->buffer_ms) {
            if (cfg->buffer_ms < 20 || cfg->buffer_ms > 2000) return AB_ERR_INVALID_ARG;
            bufMs = cfg->buffer_ms;
        }
    }
    if (!mic_) return AB_ERR_UNSUPPORTED;
    LockGuard g(lock_);
    AB_Result r = checkClient(client);
    if (r != AB_OK) return r;

    MicSub *slot = nullptr;
    uint32_t index = 0;
    for (uint32_t i = 0; i < kMaxMicSubs; i++)
        if (micSubs_[i].state.load(std::memory_order_acquire) == kFree) { slot = &micSubs_[i]; index = i; break; }
    if (!slot) return AB_ERR_LIMIT;

    const uint32_t rate = mic_->sampleRate();
    const uint32_t frames = PcmRing::roundUpPow2((uint32_t)(((uint64_t)rate * bufMs) / 1000u));
    const size_t bytes = (size_t)frames * sizeof(int16_t);
    if (!charge(bytes)) return AB_ERR_NO_MEMORY;
    {
        LockGuard mg(micLock_);
        if (!slot->ring.init(frames, 1)) { refund(bytes); return AB_ERR_NO_MEMORY; }
        slot->owner = client;
        slot->overruns.store(0, std::memory_order_relaxed);
        slot->handle = makeHandle(index, nextGeneration());
        if (!micRunning_.load(std::memory_order_relaxed)) {
            AB_Result sr = mic_->start();
            if (sr < 0) {
                slot->ring.release();
                slot->handle = 0;
                slot->owner = 0;
                refund(bytes);
                return sr;
            }
            micRunning_.store(1, std::memory_order_release);
        }
        slot->state.store(kActive, std::memory_order_release);
        micSubCount_.fetch_add(1, std::memory_order_release);
    }
    *out = slot->handle;
    return AB_OK;
}

void Engine::closeMicSubLocked(MicSub &m) {
    LockGuard mg(micLock_); // the pump holds micLock_ while it writes subscriber rings: this waits it out
    m.state.store(kFree, std::memory_order_release);
    refund(m.ring.bytes());
    m.ring.release();
    m.handle = 0;
    m.owner = 0;
    const uint32_t left = micSubCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (left == 0 && micRunning_.load(std::memory_order_relaxed) && mic_) {
        mic_->stop();
        micRunning_.store(0, std::memory_order_release);
    }
}

AB_Result Engine::micClose(uint32_t client, AB_MicSub sub) {
    LockGuard g(lock_);
    MicSub *m = nullptr;
    AB_Result r = findMicSub(client, sub, &m);
    if (r != AB_OK) return r;
    closeMicSubLocked(*m);
    return AB_OK;
}

AB_Result Engine::micRead(uint32_t client, AB_MicSub sub, int16_t *dst, uint32_t maxSamples, uint32_t *outSamples) {
    if (outSamples) *outSamples = 0;
    if (maxSamples && !dst) return AB_ERR_INVALID_ARG;
    LockGuard g(lock_);
    MicSub *m = nullptr;
    AB_Result r = findMicSub(client, sub, &m);
    if (r != AB_OK) return r;
    const uint32_t n = maxSamples ? m->ring.pop(dst, maxSamples) : 0;
    if (outSamples) *outSamples = n;
    return AB_OK;
}

AB_Result Engine::micInfo(uint32_t client, AB_MicSub sub, AB_MicInfo *out) {
    if (!out || out->struct_size < sizeof(AB_MicInfo)) return AB_ERR_INVALID_ARG;
    LockGuard g(lock_);
    MicSub *m = nullptr;
    AB_Result r = findMicSub(client, sub, &m);
    if (r != AB_OK) return r;
    AB_MicInfo i;
    memset(&i, 0, sizeof(i));
    i.struct_size = sizeof(i);
    i.sample_rate = mic_ ? mic_->sampleRate() : 0;
    i.channels = 1;
    i.rate_verified = (mic_ && mic_->rateVerified()) ? 1u : 0u;
    i.queued_samples = m->ring.availableFrames();
    i.overruns = m->overruns.load(std::memory_order_relaxed);
    i.capturing = micRunning_.load(std::memory_order_acquire);
    *out = i;
    return AB_OK;
}

void Engine::pumpMic() {
    LockGuard mg(micLock_);
    if (!mic_ || !micRunning_.load(std::memory_order_relaxed)) return;
    const uint32_t n = mic_->poll(micScratch_, kMaxMicChunk);
    if (n == 0) return;
    for (uint32_t i = 0; i < kMaxMicSubs; i++) {
        MicSub &m = micSubs_[i];
        if (m.state.load(std::memory_order_acquire) != kActive) continue;
        const uint32_t took = m.ring.push(micScratch_, n);
        if (took < n) m.overruns.fetch_add(n - took, std::memory_order_relaxed);
    }
}

// ------------------------------------------------------------------------------------------------ lifecycle

void Engine::setOutputState(AB_OutputState s, int32_t error) {
    const uint32_t prev = outputState_.exchange((uint32_t)s, std::memory_order_acq_rel);
    outputError_.store(error, std::memory_order_relaxed);
    if (s == AB_OUTPUT_RUNNING && prev != (uint32_t)AB_OUTPUT_RUNNING) outputGen_.fetch_add(1, std::memory_order_relaxed);
}

void Engine::dropAllClients() {
    LockGuard g(lock_);
    for (uint32_t i = 0; i < kMaxStreams; i++)
        if (streams_[i].state.load(std::memory_order_acquire) == kActive) destroyStreamLocked(streams_[i]);
    for (uint32_t i = 0; i < kMaxMicSubs; i++)
        if (micSubs_[i].state.load(std::memory_order_acquire) == kActive) closeMicSubLocked(micSubs_[i]);
    for (uint32_t i = 0; i < kMaxClients; i++) { clients_[i].used = false; clients_[i].handle = 0; }
    reclaimLocked();
}

void Engine::onApplicationStarts() {
    outputState_.store((uint32_t)AB_OUTPUT_NOT_STARTED, std::memory_order_release);
    outputError_.store(0, std::memory_order_relaxed);
}

EngineStats Engine::stats() const {
    EngineStats s;
    s.outputState = (AB_OutputState)outputState_.load(std::memory_order_relaxed);
    s.outputError = outputError_.load(std::memory_order_relaxed);
    s.outputGeneration = outputGen_.load(std::memory_order_relaxed);
    s.mixLate = mixLate_.load(std::memory_order_relaxed);
    return s;
}

// ------------------------------------------------------------------------------------------------ mixer

bool Engine::anyStreamRouted(uint32_t routeMask) const {
    for (uint32_t i = 0; i < kMaxStreams; i++) {
        const Stream &s = streams_[i];
        if (s.state.load(std::memory_order_acquire) == kActive && (s.route.load(std::memory_order_relaxed) & routeMask))
            return true;
    }
    return false;
}

void Engine::render(int16_t *tv, int16_t *drc, uint32_t frames) {
    renderSeq_.fetch_add(1, std::memory_order_seq_cst); // odd: a pass is in progress
    while (frames > 0) {
        const uint32_t n = frames < kMaxRenderBlock ? frames : kMaxRenderBlock;
        renderBlock(tv, drc, n, acc_[0], acc_[1]);
        if (tv) tv += 2 * n;
        if (drc) drc += 2 * n;
        frames -= n;
    }
    renderSeq_.fetch_add(1, std::memory_order_seq_cst); // even again
}

void Engine::renderBlock(int16_t *tv, int16_t *drc, uint32_t frames, int32_t *accTv, int32_t *accDrc) {
    memset(accTv, 0, (size_t)frames * 2 * sizeof(int32_t));
    memset(accDrc, 0, (size_t)frames * 2 * sizeof(int32_t));
    const bool duckActive = voiceHoldFrames_ > 0;
    bool voiceAudible = false;

    for (uint32_t si = 0; si < kMaxStreams; si++) {
        Stream &s = streams_[si];
        if (s.state.load(std::memory_order_seq_cst) != kActive) continue;
        if (s.ring.serviceFlush()) { s.started = false; s.pos = 0; } // new content: pre-buffer again
        if (s.paused.load(std::memory_order_relaxed)) { s.playing.store(0, std::memory_order_relaxed); continue; }

        uint32_t avail = s.ring.availableFrames();
        if (!s.started) {
            if (avail < s.prebufferFrames) { s.playing.store(0, std::memory_order_relaxed); continue; }
            s.started = true;
            s.pos = 0;
        }
        s.playing.store(1, std::memory_order_relaxed);

        const uint32_t route = s.route.load(std::memory_order_relaxed);
        const uint32_t volQ15 = s.volumeQ15.load(std::memory_order_relaxed);
        uint32_t target = volQ15;
        if (duckActive && s.kind == AB_STREAM_MUSIC && s.duckEnabled.load(std::memory_order_relaxed))
            target = (volQ15 * s.duckQ15.load(std::memory_order_relaxed)) >> 15;
        int32_t gain = s.gainQ15;
        const uint32_t step = (uint32_t)(((uint64_t)s.rate << 16) / kMixRate);
        const bool stereo = s.channels == 2;
        uint32_t pos = s.pos;
        uint32_t produced = 0;

        for (; produced < frames; produced++) {
            const uint32_t idx = pos >> 16;
            const uint32_t frac = pos & 0xFFFFu;
            // Interpolating needs the next frame as well; at an exact frame position it does not.
            if (frac ? (idx + 1 >= avail) : (idx >= avail)) break;
            int32_t l = s.ring.peek(idx, 0);
            int32_t r = stereo ? s.ring.peek(idx, 1) : l;
            if (frac) {
                const int32_t l2 = s.ring.peek(idx + 1, 0);
                const int32_t r2 = stereo ? s.ring.peek(idx + 1, 1) : l2;
                l += (int32_t)(((int64_t)(l2 - l) * (int32_t)frac) >> 16);
                r += (int32_t)(((int64_t)(r2 - r) * (int32_t)frac) >> 16);
            }
            // ramp the gain towards its target: no clicks on volume changes or ducking
            const int32_t t = (int32_t)target;
            if (gain < t) { gain += kGainSlewPerFrame; if (gain > t) gain = t; }
            else if (gain > t) { gain -= kGainSlewPerFrame; if (gain < t) gain = t; }
            const int32_t ol = (l * gain) >> 15;
            const int32_t orr = (r * gain) >> 15;
            if (route & AB_ROUTE_TV) { accTv[2 * produced] += ol; accTv[2 * produced + 1] += orr; }
            if (route & AB_ROUTE_GAMEPAD) { accDrc[2 * produced] += ol; accDrc[2 * produced + 1] += orr; }
            pos += step;
        }

        const uint32_t consumed = pos >> 16;
        if (consumed) s.ring.advance(consumed > avail ? avail : consumed);
        s.pos = pos & 0xFFFFu;
        s.gainQ15 = gain;
        if (consumed) {
            const uint32_t lo = s.playedLo.load(std::memory_order_relaxed);
            const uint32_t nlo = lo + consumed;
            if (nlo < lo) s.playedHi.store(s.playedHi.load(std::memory_order_relaxed) + 1, std::memory_order_release);
            s.playedLo.store(nlo, std::memory_order_release);
        }
        if (s.kind == AB_STREAM_VOICE && produced > 0) voiceAudible = true;
        if (produced < frames) {
            // ran dry: count it once and go back to pre-buffering so a trickling source does not stutter
            s.underruns.fetch_add(1, std::memory_order_relaxed);
            s.started = false;
            s.pos = 0;
            s.playing.store(0, std::memory_order_relaxed);
        }
    }

    if (voiceAudible) voiceHoldFrames_ = kVoiceHoldFrames;
    else voiceHoldFrames_ = voiceHoldFrames_ > frames ? voiceHoldFrames_ - frames : 0;

    if (tv) for (uint32_t i = 0; i < frames * 2; i++) tv[i] = clamp16(accTv[i]);
    if (drc) for (uint32_t i = 0; i < frames * 2; i++) drc[i] = clamp16(accDrc[i]);
}

} // namespace ab
