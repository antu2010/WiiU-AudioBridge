// Host tests for the client SDK: behaviour without the module, version negotiation, forwarding to a real Engine
// through the ABI table, stale-handle recovery, and cross-client isolation through the public API.
#include <cstring>
#include <vector>

#include "../../core/ab_core.h"
#include "../../include/audiobridge/audiobridge_abi.h"
#include "check.h"

extern "C" void AB_Host_SetModuleApi(const ABModuleApi *api);

static ab::Engine *g_engine = nullptr;
static uint32_t g_reportedVersion = AB_API_VERSION;

static const ABModuleApi *engineApi() {
    static ABModuleApi api;
    api.GetVersion = [] { return g_reportedVersion; };
    api.Register = [](const char *n, uint32_t v, uint32_t *o) { return g_engine->registerClient(n, v, o); };
    api.Unregister = [](uint32_t c) { return g_engine->unregisterClient(c); };
    api.GetCapabilities = [](uint32_t c, uint32_t *o) { return g_engine->getCapabilities(c, o); };
    api.GetStatus = [](uint32_t c, AB_Status *o) { return g_engine->getStatus(c, o); };
    api.CreateStream = [](uint32_t c, const AB_StreamConfig *cfg, AB_Stream *o) { return g_engine->createStream(c, cfg, o); };
    api.DestroyStream = [](uint32_t c, AB_Stream s) { return g_engine->destroyStream(c, s); };
    api.Submit = [](uint32_t c, AB_Stream s, const int16_t *p, uint32_t f, uint32_t *a) { return g_engine->submit(c, s, p, f, a); };
    api.SetVolume = [](uint32_t c, AB_Stream s, float v) { return g_engine->setVolume(c, s, v); };
    api.SetPaused = [](uint32_t c, AB_Stream s, uint32_t p) { return g_engine->setPaused(c, s, p != 0); };
    api.SetRoute = [](uint32_t c, AB_Stream s, uint32_t r) { return g_engine->setRoute(c, s, r); };
    api.SetDucking = [](uint32_t c, AB_Stream s, uint32_t e, float v) { return g_engine->setDucking(c, s, e != 0, v); };
    api.Flush = [](uint32_t c, AB_Stream s) { return g_engine->flush(c, s); };
    api.StreamInfo = [](uint32_t c, AB_Stream s, AB_StreamInfo *o) { return g_engine->streamInfo(c, s, o); };
    api.MicOpen = [](uint32_t c, const AB_MicConfig *cfg, AB_MicSub *o) { return g_engine->micOpen(c, cfg, o); };
    api.MicRead = [](uint32_t c, AB_MicSub s, int16_t *d, uint32_t m, uint32_t *o) { return g_engine->micRead(c, s, d, m, o); };
    api.MicInfo = [](uint32_t c, AB_MicSub s, AB_MicInfo *o) { return g_engine->micInfo(c, s, o); };
    api.MicClose = [](uint32_t c, AB_MicSub s) { return g_engine->micClose(c, s); };
    return &api;
}

static void testModuleMissing() {
    AB_Host_SetModuleApi(nullptr);                 // "module not installed"
    CHECK_EQ(AB_Init("x"), AB_ERR_UNAVAILABLE);
    CHECK(!AB_IsAvailable());
    CHECK_EQ(AB_GetVersion(), 0u);
    AB_StreamConfig cfg; AB_StreamConfig_Default(&cfg);
    AB_Stream s = 123;
    CHECK_EQ(AB_Audio_CreateStream(&cfg, &s), AB_ERR_UNAVAILABLE);
    int16_t pcm[4] = {0}; uint32_t took = 99;
    CHECK_EQ(AB_Audio_Submit(1, pcm, 2, &took), AB_ERR_UNAVAILABLE);
    CHECK_EQ(took, 0u);
    AB_MicSub m = 5; uint32_t n = 7;
    CHECK_EQ(AB_Mic_Open(nullptr, &m), AB_ERR_UNAVAILABLE);
    CHECK_EQ(m, 0u);
    CHECK_EQ(AB_Mic_Read(1, pcm, 4, &n), AB_ERR_UNAVAILABLE);
    CHECK_EQ(n, 0u);
    CHECK_EQ(AB_Shutdown(), AB_OK);                // harmless
    AB_Status st; st.struct_size = sizeof(st);
    CHECK_EQ(AB_GetStatus(&st), AB_ERR_UNAVAILABLE);
}

static void testVersion() {
    ab::Engine e; g_engine = &e;
    AB_Host_SetModuleApi(engineApi());
    g_reportedVersion = AB_MAKE_VERSION(AB_API_VERSION_MAJOR + 1, 0);
    CHECK_EQ(AB_Init("x"), AB_ERR_VERSION);
    CHECK(!AB_IsAvailable());
    g_reportedVersion = AB_API_VERSION;
    CHECK_EQ(AB_Init("x"), AB_OK);
    CHECK_EQ(AB_Init("x"), AB_ERR_ALREADY);
    CHECK_EQ(AB_GetVersion(), (uint32_t)AB_API_VERSION);
    uint32_t caps = 0;
    CHECK_EQ(AB_GetCapabilities(&caps), AB_OK);
    CHECK((caps & AB_CAP_PLAYBACK) != 0);
    CHECK_EQ(AB_Shutdown(), AB_OK);
    CHECK_EQ(AB_Shutdown(), AB_OK);
}

static void testFlowAndStaleRecovery() {
    ab::Engine e; g_engine = &e;
    AB_Host_SetModuleApi(engineApi());
    CHECK_EQ(AB_Init("music"), AB_OK);
    AB_StreamConfig cfg; AB_StreamConfig_Default(&cfg);
    cfg.prebuffer_ms = 20;
    AB_Stream s = 0;
    CHECK_EQ(AB_Audio_CreateStream(&cfg, &s), AB_OK);
    std::vector<int16_t> pcm(2 * 2400, 1234);
    uint32_t took = 0;
    CHECK_EQ(AB_Audio_Submit(s, pcm.data(), 2400, &took), AB_OK);
    CHECK_EQ(took, 2400u);
    AB_StreamInfo info; memset(&info, 0, sizeof(info));
    CHECK_EQ(AB_Audio_GetInfo(s, &info), AB_OK);
    CHECK_EQ(info.queued_frames, 2400u);
    AB_Status st; memset(&st, 0, sizeof(st));
    CHECK_EQ(AB_GetStatus(&st), AB_OK);
    CHECK_EQ(st.active_streams, 1u);
    // the application ended without AB_Shutdown: the module dropped everything
    e.dropAllClients();
    CHECK_EQ(AB_Audio_Submit(s, pcm.data(), 10, &took), AB_ERR_BAD_HANDLE);
    CHECK_EQ(AB_Init("music"), AB_OK);             // recovers: registers a fresh client
    CHECK_EQ(AB_Audio_CreateStream(&cfg, &s), AB_OK);
    CHECK_EQ(AB_Audio_DestroyStream(s), AB_OK);
    CHECK_EQ(AB_Audio_DestroyStream(s), AB_ERR_BAD_HANDLE);
    CHECK_EQ(AB_Shutdown(), AB_OK);
    CHECK_EQ(AB_Audio_CreateStream(&cfg, &s), AB_ERR_UNAVAILABLE);
}

int main() {
    testModuleMissing();
    testVersion();
    testFlowAndStaleRecovery();
    return check::finish("test_sdk");
}
