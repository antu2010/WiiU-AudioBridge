// mic_backend.h -- GamePad microphone through coreinit-adjacent mic.rpl (wut: <mic/mic.h>).
//
// Ownership: AudioBridge opens the microphone only while at least one client has a subscription, and closes it when
// the last one leaves. If the running game already holds the microphone, MICInit/MICOpen fail and Open reports
// AB_ERR_BUSY. If AudioBridge holds it first, a game that tries to open it later may fail: this is documented, and
// is why capture is strictly on demand.
#pragma once
#include "../../core/ab_core.h"

namespace abmod {

class WiiUMic : public ab::IMicBackend {
public:
    ~WiiUMic() override { stop(); }
    AB_Result start() override;
    void stop() override;
    uint32_t poll(int16_t *dst, uint32_t max) override;
    uint32_t sampleRate() const override { return kAssumedRate; }
    bool rateVerified() const override { return false; }   // flipped only after the hardware test in docs/

    // UNVERIFIED: the sample rate of the GamePad microphone data is not stated in wut's mic.h. 32 kHz is what
    // this build assumes; docs/HARDWARE_TESTS.md (test M2) measures it.
    static constexpr uint32_t kAssumedRate = 32000;

private:
    struct MicApi;               // mic.rpl functions, resolved at run time (see mic_backend.cpp)
    MicApi *api_ = nullptr;
    int handle_ = -1;
    bool open_ = false;
    void *buffer_ = nullptr;
    uint32_t bufferSamples_ = 0;
};

} // namespace abmod
