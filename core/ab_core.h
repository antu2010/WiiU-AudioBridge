// ab_core.h -- the platform-independent heart of AudioBridge.
//
// Everything that is not "talk to the console" lives here so that it can be built and tested on a PC:
//   * the client / stream / microphone-subscription registry with ownership checks and generation-stamped handles;
//   * per-stream SPSC PCM rings;
//   * the mixer (volume ramps, linear resampling, routing, ducking, underrun handling);
//   * the microphone hub that fans one capture stream out to many subscribers.
//
// The Wii U module (module/src) wraps one Engine, feeds it from an AX voice pump and a MIC poller, and exports the
// Engine's operations as the module ABI. Nothing in this file calls an operating-system API except through
// ab_platform.h.
//
// Threading model
//   control plane  : registerClient / createStream / ... -- any thread, serialised by a mutex, may allocate.
//   real-time path : render()                              -- ONE thread (the audio pump). Takes no lock, makes
//                                                              no allocation, never blocks.
//   data path      : submit() / micRead()                  -- client threads; lock-free rings, no allocation.
//   mic pump       : pumpMic()                             -- ONE thread (may be the same as the audio pump).
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#include "../include/audiobridge/audiobridge.h"
#include "ab_platform.h"
#include "ab_ring.h"

namespace ab {

constexpr uint32_t kMixRate = 48000;       // the mixer's native rate (AX is fed at this rate by the backend)
constexpr uint32_t kMaxClients = 8;
constexpr uint32_t kMaxStreams = 12;
constexpr uint32_t kMaxMicSubs = 6;
constexpr uint32_t kMaxRenderBlock = 512;  // frames per internal mixing pass
constexpr uint32_t kMaxMicChunk = 1024;    // samples fetched from the microphone backend per pump
constexpr uint32_t kDefaultMemoryBudget = 3u * 1024u * 1024u;

// What the engine needs from a microphone implementation. All calls happen with the engine's mic lock held,
// from either a control thread (start/stop) or the mic pump (poll), never concurrently.
class IMicBackend {
public:
    virtual ~IMicBackend() {}
    // Starts capturing. AB_ERR_BUSY if someone else owns the device, AB_ERR_NOT_READY if it cannot start yet.
    virtual AB_Result start() = 0;
    virtual void stop() = 0;
    // Non-blocking: copies up to `max` mono int16 samples captured since the last call; returns the count.
    virtual uint32_t poll(int16_t *dst, uint32_t max) = 0;
    virtual uint32_t sampleRate() const = 0;
    virtual bool rateVerified() const { return false; }
};

struct EngineStats {
    AB_OutputState outputState;
    int32_t outputError;
    uint32_t outputGeneration;
    uint32_t mixLate;
};

class Engine {
public:
    explicit Engine(IMicBackend *mic = nullptr, uint32_t memoryBudgetBytes = kDefaultMemoryBudget);
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    // ---- control plane (module ABI) ----
    AB_Result registerClient(const char *name, uint32_t apiVersion, uint32_t *outClient);
    AB_Result unregisterClient(uint32_t client);
    AB_Result getStatus(uint32_t client, AB_Status *out);
    AB_Result getCapabilities(uint32_t client, uint32_t *out);

    AB_Result createStream(uint32_t client, const AB_StreamConfig *cfg, AB_Stream *out);
    AB_Result destroyStream(uint32_t client, AB_Stream stream);
    AB_Result submit(uint32_t client, AB_Stream stream, const int16_t *pcm, uint32_t frames, uint32_t *accepted);
    AB_Result setVolume(uint32_t client, AB_Stream stream, float volume);
    AB_Result setPaused(uint32_t client, AB_Stream stream, bool paused);
    AB_Result setRoute(uint32_t client, AB_Stream stream, uint32_t route);
    AB_Result setDucking(uint32_t client, AB_Stream stream, bool enabled, float duckVolume);
    AB_Result flush(uint32_t client, AB_Stream stream);
    AB_Result streamInfo(uint32_t client, AB_Stream stream, AB_StreamInfo *out);

    AB_Result micOpen(uint32_t client, const AB_MicConfig *cfg, AB_MicSub *out);
    AB_Result micRead(uint32_t client, AB_MicSub sub, int16_t *dst, uint32_t maxSamples, uint32_t *outSamples);
    AB_Result micInfo(uint32_t client, AB_MicSub sub, AB_MicInfo *out);
    AB_Result micClose(uint32_t client, AB_MicSub sub);

    // ---- lifecycle, called by the backend / module ----
    void setOutputState(AB_OutputState s, int32_t error);
    void noteMixLate() { mixLate_.fetch_add(1, std::memory_order_relaxed); }
    // The mixer thread tells the engine whether it is alive: while it is not, resources can be freed at once.
    void setMixerRunning(bool running) { mixerRunning_.store(running ? 1u : 0u, std::memory_order_release); }
    // An application is ending: every client of the old application is gone. Frees everything.
    void dropAllClients();
    // A new application started: output must be re-established; clients register again.
    void onApplicationStarts();
    EngineStats stats() const;
    uint32_t activeMicSubscribers() const { return micSubCount_.load(std::memory_order_acquire); }

    // ---- real-time path ----
    // Mixes `frames` stereo frames (any count; processed in blocks of kMaxRenderBlock) into the two interleaved
    // stereo buffers. Streams routed to the TV go to `tv`, to the GamePad to `drc` (a stream can go to both).
    void render(int16_t *tv, int16_t *drc, uint32_t frames);
    // True when at least one active stream wants the given output (lets a backend skip idle buses).
    bool anyStreamRouted(uint32_t routeMask) const;
    uint32_t activeStreamCount() const { return streamCount_.load(std::memory_order_acquire); }
    uint32_t renderPasses() const { return renderSeq_.load(std::memory_order_relaxed) / 2; } // diagnostics

    // ---- microphone pump ----
    // Polls the backend and distributes what it captured. Call regularly (every ~10 ms) from one thread.
    void pumpMic();

private:
    enum SlotState : uint32_t { kFree = 0, kActive = 1, kClosing = 2 };

    struct Client {
        uint32_t handle = 0;
        bool used = false;
        char name[32] = {0};
    };

    struct Stream {
        std::atomic<uint32_t> state{kFree};
        uint32_t handle = 0;
        uint32_t owner = 0;
        uint32_t rate = 0, channels = 0, kind = 0, prebufferFrames = 0;
        uint32_t closeSeq = 0;     // render sequence number observed when the slot was closed (see reclaimLocked)
        PcmRing ring;
        // client-controlled (any thread), read by the mixer
        std::atomic<uint32_t> volumeQ15{32768};
        std::atomic<uint32_t> paused{0};
        std::atomic<uint32_t> route{AB_ROUTE_BOTH};
        std::atomic<uint32_t> duckEnabled{0};
        std::atomic<uint32_t> duckQ15{32768};
        // statistics (written by exactly one side each)
        std::atomic<uint32_t> underruns{0};
        std::atomic<uint32_t> dropped{0};      // producer-written
        std::atomic<uint32_t> playing{0};
        std::atomic<uint32_t> playedLo{0}, playedHi{0};
        // mixer-private state
        bool started = false;
        int32_t gainQ15 = 0;       // current (ramped) gain
        uint32_t pos = 0;          // resampler position, 16.16 frames after the ring's read position
    };

    struct MicSub {
        std::atomic<uint32_t> state{kFree};
        uint32_t handle = 0;
        uint32_t owner = 0;
        PcmRing ring;
        std::atomic<uint32_t> overruns{0};
    };

    // lookups (all return an AB_Result; `out` set on success)
    AB_Result checkClient(uint32_t client) const;
    AB_Result findStream(uint32_t client, AB_Stream h, Stream **out);
    AB_Result findMicSub(uint32_t client, AB_MicSub h, MicSub **out);
    static uint32_t makeHandle(uint32_t index, uint32_t generation) { return (generation << 8) | (index + 1); }
    static bool splitHandle(uint32_t h, uint32_t *index, uint32_t *generation, uint32_t limit);
    uint32_t nextGeneration() { gen_ = (gen_ + 1) & 0xFFFFFFu; if (gen_ == 0) gen_ = 1; return gen_; }

    void destroyStreamLocked(Stream &s);
    void closeMicSubLocked(MicSub &m);
    void reclaimLocked();
    // Called after a slot was set to kClosing: returns the render sequence number to remember, and waits (bounded)
    // until no render pass that began before the close can still be running. `*safe` tells whether it is safe.
    uint32_t closeBarrier(bool *safe);
    bool charge(size_t bytes);
    void refund(size_t bytes);
    void renderBlock(int16_t *tv, int16_t *drc, uint32_t frames, int32_t *accTv, int32_t *accDrc);

    Mutex lock_;       // control plane
    Mutex micLock_;    // mic backend + subscriber rings
    Client clients_[kMaxClients];
    Stream streams_[kMaxStreams];
    MicSub micSubs_[kMaxMicSubs];
    uint32_t gen_ = 0;
    IMicBackend *mic_;
    std::atomic<uint32_t> micRunning_{0};
    uint32_t memBudget_;
    std::atomic<uint32_t> memUsed_{0};

    // Odd while render() is executing, even otherwise. Lets the control plane know when no render pass can still be
    // looking at a slot it has just marked kClosing (see quiescentSince()).
    std::atomic<uint32_t> renderSeq_{0};
    std::atomic<uint32_t> mixerRunning_{0};
    std::atomic<uint32_t> streamCount_{0};
    std::atomic<uint32_t> micSubCount_{0};
    std::atomic<uint32_t> outputState_{AB_OUTPUT_NOT_STARTED};
    std::atomic<int32_t> outputError_{0};
    std::atomic<uint32_t> outputGen_{0};
    std::atomic<uint32_t> mixLate_{0};

    // mixer-private
    uint32_t voiceHoldFrames_ = 0; // > 0 while a voice stream was recently audible (drives ducking)
    int32_t acc_[2][2 * kMaxRenderBlock];
    int16_t micScratch_[kMaxMicChunk];
};

} // namespace ab
