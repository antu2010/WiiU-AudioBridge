// AudioBridge microphone test plugin: proves the capture API independently of Ufin.
//
// After the application has started it opens TWO subscriptions to the GamePad microphone (to exercise sharing),
// reads for 20 s and logs once per second: samples received per second by each subscriber (this is how test M2 in
// docs/HARDWARE_TESTS.md measures the real sample rate), the peak level, and the module's view of the capture.
// Speak or clap near the GamePad: the peak should rise well above the idle noise floor.
#include <wups.h>

#include <coreinit/debug.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
#include <cstdlib>
#include <vector>

#include <audiobridge/audiobridge.h>

#include "../../../core/ab_sdlog.h"
// Every line goes to the Aroma log (OSReport) AND, while the marker file exists, to the SD-card log (see ab_sdlog.h).
#define LOG(fmt, ...) do { OSReport("[mic_test] " fmt "\n", ##__VA_ARGS__); absl::log("mic_test", fmt, ##__VA_ARGS__); } while (0)

WUPS_PLUGIN_NAME("AudioBridge microphone test");
WUPS_PLUGIN_DESCRIPTION("Captures the GamePad microphone through AudioBridge and logs levels.");
WUPS_PLUGIN_VERSION("v1.0.0");
WUPS_PLUGIN_AUTHOR("WiiU-AudioBridge");
WUPS_PLUGIN_LICENSE("MIT");

// needed so the plugin can write the optional SD-card log (ab_sdlog.h)
WUPS_USE_WUT_DEVOPTAB();

static OSThread *s_thread = nullptr;
static uint8_t *s_stack = nullptr;
static volatile bool s_run = false;

static void sleepMs(uint32_t ms) { OSSleepTicks(OSMillisecondsToTicks(ms)); }

static int testMain(int, const char **) {
    AB_Result r = AB_Init("mic_test");
    if (r < 0) { LOG("AB_Init failed: %s", AB_ResultToString(r)); return 0; }
    sleepMs(3000); // give the game time to settle before touching the microphone

    AB_MicSub m1 = 0, m2 = 0;
    r = AB_Mic_Open(nullptr, &m1);
    if (r < 0) { LOG("Mic_Open failed: %s", AB_ResultToString(r)); AB_Shutdown(); return 0; }
    r = AB_Mic_Open(nullptr, &m2);
    LOG("second subscriber: %s", AB_ResultToString(r));

    std::vector<int16_t> buf(4096);
    uint64_t start = OSGetSystemTime();
    uint32_t n1 = 0, n2 = 0, peak1 = 0;
    uint64_t lastLog = start;
    uint64_t total1 = 0;
    while (s_run && OSTicksToMilliseconds(OSGetSystemTime() - start) < 20000) {
        uint32_t got = 0;
        if (AB_Mic_Read(m1, buf.data(), (uint32_t)buf.size(), &got) >= 0) {
            n1 += got; total1 += got;
            for (uint32_t i = 0; i < got; i++) { uint32_t a = (uint32_t)std::abs((int)buf[i]); if (a > peak1) peak1 = a; }
        }
        if (m2 && AB_Mic_Read(m2, buf.data(), (uint32_t)buf.size(), &got) >= 0) n2 += got;
        const uint64_t now = OSGetSystemTime();
        if (OSTicksToMilliseconds(now - lastLog) >= 1000) {
            AB_MicInfo mi; mi.struct_size = sizeof(mi);
            AB_Mic_GetInfo(m1, &mi);
            LOG("sub1 %u samples/s, sub2 %u samples/s, peak=%u, reported rate=%u (verified=%u), overruns=%u",
                     n1, n2, peak1, mi.sample_rate, mi.rate_verified, mi.overruns);
            n1 = n2 = 0; peak1 = 0; lastLog = now;
        }
        sleepMs(10);
    }
    LOG("total sub1 samples: %llu", (unsigned long long)total1);
    AB_Mic_Close(m1);
    if (m2) AB_Mic_Close(m2);
    AB_Shutdown();
    return 0;
}

ON_APPLICATION_START() {
    LOG("application started (plugin built %s %s)", __DATE__, __TIME__);
    if (s_thread) return;
    s_thread = (OSThread *)memalign(16, sizeof(OSThread));
    s_stack = (uint8_t *)memalign(16, 32 * 1024);
    s_run = true;
    OSCreateThread(s_thread, testMain, 0, nullptr, s_stack + 32 * 1024, 32 * 1024, 20, OS_THREAD_ATTRIB_AFFINITY_ANY);
    OSResumeThread(s_thread);
}

ON_APPLICATION_ENDS() {
    s_run = false;
    if (s_thread) {
        int rc = 0;
        OSJoinThread(s_thread, &rc);
        OSDetachThread(s_thread);
        free(s_thread); free(s_stack);
        s_thread = nullptr; s_stack = nullptr;
    }
    AB_Shutdown();
}
