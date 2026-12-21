// AudioBridge PCM test plugin: proves the playback API independently of Ufin.
//
// Once the running application's audio engine is up (AB_OUTPUT_RUNNING) it plays, for 6 seconds, two streams at the
// same time -- a 440 Hz stereo tone at 48 kHz (left channel only for the first 3 s, then right) and a 330 Hz mono tone
// at 22.05 kHz (exercises the module's resampler) -- and logs the stream statistics over OSReport (UDP logging
// works too, see BUILDING.md). Listen for: two clean tones, no clicks, the stereo tone moving left -> right.
#include <wups.h>

#include <coreinit/debug.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
#include <cmath>
#include <vector>

#include <audiobridge/audiobridge.h>

#include "../../../core/ab_sdlog.h"
// Every line goes to the Aroma log (OSReport) AND, while the marker file exists, to the SD-card log (see ab_sdlog.h).
#define LOG(fmt, ...) do { OSReport("[pcm_test] " fmt "\n", ##__VA_ARGS__); absl::log("pcm_test", fmt, ##__VA_ARGS__); } while (0)

WUPS_PLUGIN_NAME("AudioBridge PCM test");
WUPS_PLUGIN_DESCRIPTION("Plays two test tones through the AudioBridge module.");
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
    AB_Result r = AB_Init("pcm_test");
    if (r < 0) { LOG("AB_Init failed: %s", AB_ResultToString(r)); return 0; }

    LOG("AB_Init ok: module version %u.%u, sdk %u.%u", AB_VERSION_MAJOR(AB_GetVersion()), AB_VERSION_MINOR(AB_GetVersion()),
        AB_VERSION_MAJOR(AB_GetSdkVersion()), AB_VERSION_MINOR(AB_GetSdkVersion()));

    // wait for the game to start its audio engine (bounded: 90 s); log what the module reports every 2 s
    AB_Status st; st.struct_size = sizeof(st);
    for (int i = 0; i < 900 && s_run; i++) {
        AB_GetStatus(&st);
        if (st.output_state == AB_OUTPUT_RUNNING) break;
        if (i % 20 == 0) LOG("waiting for the game's audio: output_state=%u error=%d clients=%u streams=%u", st.output_state, (int)st.output_error, st.active_clients, st.active_streams);
        sleepMs(100);
    }
    LOG("output_state=%u error=%d generation=%u (1 = running)", st.output_state, (int)st.output_error, st.output_generation);
    if (st.output_state != AB_OUTPUT_RUNNING) { AB_Shutdown(); return 0; }

    AB_StreamConfig a; AB_StreamConfig_Default(&a);
    a.volume = 0.4f;
    AB_StreamConfig b; AB_StreamConfig_Default(&b);
    b.sample_rate = 22050; b.channels = 1; b.volume = 0.3f;
    AB_Stream sa = 0, sb = 0;
    if (AB_Audio_CreateStream(&a, &sa) < 0 || AB_Audio_CreateStream(&b, &sb) < 0) {
        LOG("CreateStream failed"); AB_Shutdown(); return 0;
    }

    const double twoPi = 6.283185307179586;
    double pa = 0, pb = 0;
    uint32_t producedA = 0, producedB = 0;
    const uint32_t totalA = 48000 * 6, totalB = 22050 * 6;
    std::vector<int16_t> bufA(2 * 960), bufB(480);
    uint32_t tick = 0;
    while (s_run && (producedA < totalA || producedB < totalB)) {
        // keep each ring topped up in 20 ms chunks
        AB_StreamInfo ia; ia.struct_size = sizeof(ia);
        AB_Audio_GetInfo(sa, &ia);
        if (producedA < totalA && ia.free_frames >= 960) {
            const bool left = producedA < totalA / 2;
            for (int i = 0; i < 960; i++) {
                int16_t s = (int16_t)(std::sin(pa) * 20000.0); pa += twoPi * 440.0 / 48000.0;
                bufA[2 * i] = left ? s : 0; bufA[2 * i + 1] = left ? 0 : s;
            }
            uint32_t took = 0; AB_Audio_Submit(sa, bufA.data(), 960, &took); producedA += took;
            if (took < 960) pa -= twoPi * 440.0 / 48000.0 * (960 - took); // re-generate what was refused
        }
        AB_StreamInfo ib; ib.struct_size = sizeof(ib);
        AB_Audio_GetInfo(sb, &ib);
        if (producedB < totalB && ib.free_frames >= 441) {
            for (int i = 0; i < 441; i++) { bufB[i] = (int16_t)(std::sin(pb) * 20000.0); pb += twoPi * 330.0 / 22050.0; }
            uint32_t took = 0; AB_Audio_Submit(sb, bufB.data(), 441, &took); producedB += took;
            if (took < 441) pb -= twoPi * 330.0 / 22050.0 * (441 - took);
        }
        if (++tick % 50 == 0)
            LOG("A queued=%u underruns=%u played=%llu | B queued=%u underruns=%u", ia.queued_frames,
                     ia.underruns, (unsigned long long)ia.played_frames, ib.queued_frames, ib.underruns);
        sleepMs(10);
    }
    sleepMs(1500); // let the rings drain
    AB_Audio_DestroyStream(sa);
    AB_Audio_DestroyStream(sb);
    AB_Shutdown();
    LOG("done");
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
