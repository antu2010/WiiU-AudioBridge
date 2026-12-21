// main.cpp -- the AudioBridge WUMS module ("homebrew_audiobridge").
//
// Lifecycle (WUMS hooks; names per the WiiUModuleSystem documentation / headers, see docs/VERIFICATION.md):
//   WUMS_INITIALIZE            module loaded by the WUMSLoader: create the Engine (no hardware touched yet).
//   WUMS_APPLICATION_STARTS    a new application (game / Wii U Menu) is starting: reset state, start the service
//                              thread that watches for the application's audio engine and pumps AX / the mic.
//   WUMS_APPLICATION_REQUESTS_EXIT / WUMS_APPLICATION_ENDS
//                              stop the thread, release AX voices and the microphone, drop every client's
//                              resources (their plugins are about to be torn down with the application).
//
// One service thread, pinned to core 1 (Ufin's own audio code documents that AX calls belong on core 1), does both
// jobs: it refills the AX voice buffers (every few ms, polling the voice's play position) and pumps the microphone.
// Network and file I/O never happen here: clients decode/stream in their own threads and hand PCM over.
#include <wums.h>

#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/title.h>
#include <coreinit/time.h>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <new>

#include "../../include/audiobridge/audiobridge_abi.h"
#include "../../core/ab_sdlog.h"
#include "ax_output.h"
#include "mic_backend.h"

WUMS_MODULE_EXPORT_NAME("homebrew_audiobridge");
WUMS_MODULE_AUTHOR("Ufin / WiiU-AudioBridge");
WUMS_MODULE_VERSION("v1.0.0");
WUMS_MODULE_LICENSE("MIT");

// The module writes an optional log to the SD card (ab_sdlog.h), so it asks for wut's file system.
WUMS_USE_WUT_DEVOPTAB();

namespace {

abmod::WiiUMic *g_mic = nullptr;
ab::Engine *g_engine = nullptr;
abmod::AxOutput *g_out = nullptr;

constexpr uint32_t kServiceStackSize = 16 * 1024;
constexpr int32_t kServicePriority = 15;       // tunable; see docs/ARCHITECTURE.md (thread priorities)
OSThread *g_thread = nullptr;
uint8_t *g_threadStack = nullptr;
volatile bool g_threadRun = false;

int serviceMain(int, const char **) {
    absl::log("module", "service thread running on core %d", (int)OSGetCoreId());
    while (g_threadRun) {
        g_out->service();
        g_engine->pumpMic();
        OSSleepTicks(OSMillisecondsToTicks(4));
    }
    return 0;
}

void startService() {
    if (g_thread || !g_engine) { absl::log("module", "startService skipped (thread=%p engine=%p)", (void *)g_thread, (void *)g_engine); return; }
    g_thread = (OSThread *)memalign(16, sizeof(OSThread));
    g_threadStack = (uint8_t *)memalign(16, kServiceStackSize);
    if (!g_thread || !g_threadStack) {
        free(g_thread); free(g_threadStack);
        g_thread = nullptr; g_threadStack = nullptr;
        absl::log("module", "could not allocate the service thread");
        g_engine->setOutputState(AB_OUTPUT_UNAVAILABLE, -1);
        return;
    }
    g_threadRun = true;
    if (!OSCreateThread(g_thread, serviceMain, 0, nullptr, g_threadStack + kServiceStackSize, kServiceStackSize,
                        kServicePriority, OS_THREAD_ATTRIB_AFFINITY_CPU1)) {
        g_threadRun = false;
        free(g_thread); free(g_threadStack);
        g_thread = nullptr; g_threadStack = nullptr;
        absl::log("module", "OSCreateThread failed");
        g_engine->setOutputState(AB_OUTPUT_UNAVAILABLE, -2);
        return;
    }
    OSSetThreadName(g_thread, "AudioBridge");
    OSResumeThread(g_thread);
}

void stopService() {
    if (!g_thread) return;
    g_threadRun = false;
    int result = 0;
    OSJoinThread(g_thread, &result);
    OSDetachThread(g_thread);
    free(g_thread);
    free(g_threadStack);
    g_thread = nullptr;
    g_threadStack = nullptr;
}

void endApplication() {
    absl::log("module", "application ending: stopping service, dropping clients");
    stopService();
    if (g_out) g_out->stop();
    if (g_engine) g_engine->dropAllClients();
}

} // namespace

WUMS_INITIALIZE() {
    absl::log("module", "=== AudioBridge module v1.0.0 loaded (API %u.%u), built %s %s, AX bound at run time (tries sndcore2 and snd_core) ===", (unsigned)AB_API_VERSION_MAJOR, (unsigned)AB_API_VERSION_MINOR, __DATE__, __TIME__);
    g_mic = new (std::nothrow) abmod::WiiUMic();
    g_engine = new (std::nothrow) ab::Engine(g_mic);
    if (g_engine) g_out = new (std::nothrow) abmod::AxOutput(*g_engine);
    absl::log("module", "init: engine=%p mic=%p output=%p", (void *)g_engine, (void *)g_mic, (void *)g_out);
}

WUMS_APPLICATION_STARTS() {
    absl::log("module", "application starting, title id %016llx", (unsigned long long)OSGetTitleID());
    if (!g_engine || !g_out) { absl::log("module", "no engine/output: module idle"); return; }
    g_engine->onApplicationStarts();
    g_out->onApplicationStart();
    startService();
}

WUMS_APPLICATION_REQUESTS_EXIT() { endApplication(); }
WUMS_APPLICATION_ENDS() { endApplication(); }

// ---- exported ABI (see include/audiobridge/audiobridge_abi.h) ---------------------------------------------------
// Each export checks that the engine exists, so a call that races module start-up fails cleanly.

#define AB_NEED_ENGINE() if (!g_engine) return AB_ERR_UNAVAILABLE

extern "C" {

uint32_t ABModule_GetVersion(void) { return AB_API_VERSION; }
AB_Result ABModule_Register(const char *n, uint32_t v, uint32_t *o) {
    AB_NEED_ENGINE();
    const AB_Result r = g_engine->registerClient(n, v, o);
    absl::log("module", "register client '%s' (sdk %u.%u): %d", n ? n : "?", (unsigned)AB_VERSION_MAJOR(v), (unsigned)AB_VERSION_MINOR(v), (int)r);
    return r;
}
AB_Result ABModule_Unregister(uint32_t c) { AB_NEED_ENGINE(); return g_engine->unregisterClient(c); }
AB_Result ABModule_GetCapabilities(uint32_t c, uint32_t *o) { AB_NEED_ENGINE(); return g_engine->getCapabilities(c, o); }
AB_Result ABModule_GetStatus(uint32_t c, AB_Status *o) { AB_NEED_ENGINE(); return g_engine->getStatus(c, o); }
AB_Result ABModule_CreateStream(uint32_t c, const AB_StreamConfig *cfg, AB_Stream *o) {
    AB_NEED_ENGINE();
    const AB_Result r = g_engine->createStream(c, cfg, o);
    if (cfg && cfg->struct_size >= sizeof(AB_StreamConfig))
        absl::log("module", "create stream %u Hz %uch kind %u: %d", (unsigned)cfg->sample_rate, (unsigned)cfg->channels, (unsigned)cfg->kind, (int)r);
    return r;
}
AB_Result ABModule_DestroyStream(uint32_t c, AB_Stream s) { AB_NEED_ENGINE(); return g_engine->destroyStream(c, s); }
AB_Result ABModule_Submit(uint32_t c, AB_Stream s, const int16_t *p, uint32_t f, uint32_t *a) { AB_NEED_ENGINE(); return g_engine->submit(c, s, p, f, a); }
AB_Result ABModule_SetVolume(uint32_t c, AB_Stream s, float v) { AB_NEED_ENGINE(); return g_engine->setVolume(c, s, v); }
AB_Result ABModule_SetPaused(uint32_t c, AB_Stream s, uint32_t p) { AB_NEED_ENGINE(); return g_engine->setPaused(c, s, p != 0); }
AB_Result ABModule_SetRoute(uint32_t c, AB_Stream s, uint32_t r) { AB_NEED_ENGINE(); return g_engine->setRoute(c, s, r); }
AB_Result ABModule_SetDucking(uint32_t c, AB_Stream s, uint32_t e, float v) { AB_NEED_ENGINE(); return g_engine->setDucking(c, s, e != 0, v); }
AB_Result ABModule_Flush(uint32_t c, AB_Stream s) { AB_NEED_ENGINE(); return g_engine->flush(c, s); }
AB_Result ABModule_StreamInfo(uint32_t c, AB_Stream s, AB_StreamInfo *o) { AB_NEED_ENGINE(); return g_engine->streamInfo(c, s, o); }
AB_Result ABModule_MicOpen(uint32_t c, const AB_MicConfig *cfg, AB_MicSub *o) { AB_NEED_ENGINE(); return g_engine->micOpen(c, cfg, o); }
AB_Result ABModule_MicRead(uint32_t c, AB_MicSub s, int16_t *d, uint32_t m, uint32_t *o) { AB_NEED_ENGINE(); return g_engine->micRead(c, s, d, m, o); }
AB_Result ABModule_MicInfo(uint32_t c, AB_MicSub s, AB_MicInfo *o) { AB_NEED_ENGINE(); return g_engine->micInfo(c, s, o); }
AB_Result ABModule_MicClose(uint32_t c, AB_MicSub s) { AB_NEED_ENGINE(); return g_engine->micClose(c, s); }

} // extern "C"

WUMS_EXPORT_FUNCTION(ABModule_GetVersion);
WUMS_EXPORT_FUNCTION(ABModule_Register);
WUMS_EXPORT_FUNCTION(ABModule_Unregister);
WUMS_EXPORT_FUNCTION(ABModule_GetCapabilities);
WUMS_EXPORT_FUNCTION(ABModule_GetStatus);
WUMS_EXPORT_FUNCTION(ABModule_CreateStream);
WUMS_EXPORT_FUNCTION(ABModule_DestroyStream);
WUMS_EXPORT_FUNCTION(ABModule_Submit);
WUMS_EXPORT_FUNCTION(ABModule_SetVolume);
WUMS_EXPORT_FUNCTION(ABModule_SetPaused);
WUMS_EXPORT_FUNCTION(ABModule_SetRoute);
WUMS_EXPORT_FUNCTION(ABModule_SetDucking);
WUMS_EXPORT_FUNCTION(ABModule_Flush);
WUMS_EXPORT_FUNCTION(ABModule_StreamInfo);
WUMS_EXPORT_FUNCTION(ABModule_MicOpen);
WUMS_EXPORT_FUNCTION(ABModule_MicRead);
WUMS_EXPORT_FUNCTION(ABModule_MicInfo);
WUMS_EXPORT_FUNCTION(ABModule_MicClose);
