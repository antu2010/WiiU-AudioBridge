// ax_output.h -- AX (sndcore2) output backend of the AudioBridge module.
//
// Cooperation rules with the running application (the "game"):
//   * AudioBridge NEVER calls AXInit/AXQuit. It waits until AXIsInit() says the application has started the audio
//     engine, and stops using AX the moment AXIsInit() turns false (the voices are gone with the engine).
//   * It takes only four voices (TV left/right, GamePad left/right) at the lowest priority, so if the application
//     runs short of voices AX takes OUR voices back first.
//   * It feeds the voices from a looping buffer that it refills from its own thread by watching the voice's current
//     offset; it registers no AX callback (the application may own the single app-frame callback slot).
#pragma once
#include "../../core/ab_core.h"

namespace abmod {

class AxOutput {
public:
    explicit AxOutput(ab::Engine &engine) : engine_(engine) {}
    ~AxOutput() { stop(); }
    // One call from the service thread every few milliseconds. Starts/restarts/stops AX voices as needed.
    void service();
    void onApplicationStart();   // resets per-application diagnostics and timers
    void stop();           // releases voices (only if the AX engine is still alive)
    bool running() const { return running_; }

private:
    bool tryStart();
    void refill(uint32_t half);
    void releaseVoices(bool axAlive);
    void applyRenderRate(uint32_t rate);
    void bindApi();      // finds the AX functions of the CURRENT application's AX library (see ax_output.cpp)
    bool tryBind(const char *libName, bool force);
    void unbindApi();

    ab::Engine &engine_;
    bool running_ = false;
    int lastHalf_ = -1;
    uint64_t lastFillTicks_ = 0;
    void *voices_[4] = {nullptr, nullptr, nullptr, nullptr};   // AXVoice*
    int16_t *buf_[4] = {nullptr, nullptr, nullptr, nullptr};
    void *stereoTv_ = nullptr;
    void *stereoDrc_ = nullptr;
    uint32_t axRate_ = 0;
    uint64_t nextRetryTicks_ = 0;
    // diagnostics (see ab_sdlog.h)
    struct AxApi;                 // function table resolved at run time (defined in ax_output.cpp)
    AxApi *api_ = nullptr;
    uint64_t nextBindTicks_ = 0;
    uint64_t appStartTicks_ = 0, lastDiagTicks_ = 0, nextForceTicks_ = 0;
    bool lastAlive_ = false;
    uint64_t lastBeat_ = 0;
    uint32_t fills_ = 0;
    uint32_t startFailures_ = 0;
    uint32_t missingLogs_ = 0;
    bool rateKnown_ = true;
    uint32_t flips_ = 0;
    uint64_t runStartTicks_ = 0;
    uint32_t lateMs_ = 30;
    bool selfTest_ = false;       // audiobridge_selftest.on exists: play a known sine instead of the mixer
    float selfPhase_ = 0.0f;
    void fail(const char* what, int code);
};

} // namespace abmod
