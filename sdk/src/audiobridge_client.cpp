// audiobridge_client.cpp -- libaudiobridge: the client side of the public API.
//
// On the console the module's exports are found with OSDynLoad (the mechanism the WUMS documentation describes and
// that libnotifications uses), so a plugin has no link-time dependency on the module and still starts when the module
// is absent. For host tests, define AB_SDK_HOST and call AB_Host_SetModuleApi() with a table that forwards to an
// in-process Engine.
#include <cstring>

#include "../../include/audiobridge/audiobridge_abi.h"

#if defined(AB_SDK_HOST)
extern "C" void AB_Host_SetModuleApi(const ABModuleApi *api);
#else
#include <coreinit/dynload.h>
#endif

namespace {

struct State {
    ABModuleApi api;
    bool haveApi = false;
    uint32_t client = 0;
    uint32_t moduleVersion = 0;
#if !defined(AB_SDK_HOST)
    OSDynLoad_Module module = nullptr;
#endif
};
State g;
#if defined(AB_SDK_HOST)
const ABModuleApi *g_hostApi = nullptr;
#endif

inline bool ready() { return g.client != 0 && g.haveApi; }

#if !defined(AB_SDK_HOST)
bool loadModule() {
    if (OSDynLoad_Acquire(AB_MODULE_NAME, &g.module) != OS_DYNLOAD_OK) { g.module = nullptr; return false; }
    bool ok = true;
#define AB_LOAD(member, symbol)                                                                               \
    if (OSDynLoad_FindExport(g.module, OS_DYNLOAD_EXPORT_FUNC, #symbol, (void **)&g.api.member) != OS_DYNLOAD_OK) \
        ok = false;
    AB_MODULE_EXPORT_LIST(AB_LOAD)
#undef AB_LOAD
    if (!ok) { OSDynLoad_Release(g.module); g.module = nullptr; }
    return ok;
}
#endif

} // namespace

extern "C" {

#if defined(AB_SDK_HOST)
void AB_Host_SetModuleApi(const ABModuleApi *api) { g_hostApi = api; }
#endif

AB_Result AB_Init(const char *name) {
    if (g.client != 0) {
        // Already initialised. If the module dropped us (an application ended without AB_Shutdown) the handle is
        // stale: forget it and register afresh instead of failing every call from now on.
        uint32_t caps = 0;
        if (g.haveApi && g.api.GetCapabilities(g.client, &caps) >= 0) return AB_ERR_ALREADY;
#if !defined(AB_SDK_HOST)
        if (g.module) { OSDynLoad_Release(g.module); g.module = nullptr; }
#endif
        g.client = 0;
        g.haveApi = false;
    }
#if defined(AB_SDK_HOST)
    if (!g_hostApi) return AB_ERR_UNAVAILABLE;
    g.api = *g_hostApi;
    g.haveApi = true;
#else
    if (!loadModule()) return AB_ERR_UNAVAILABLE;
    g.haveApi = true;
#endif
    g.moduleVersion = g.api.GetVersion();
    if (AB_VERSION_MAJOR(g.moduleVersion) != AB_API_VERSION_MAJOR) {
        g.haveApi = false;
#if !defined(AB_SDK_HOST)
        OSDynLoad_Release(g.module);
        g.module = nullptr;
#endif
        return AB_ERR_VERSION;
    }
    uint32_t client = 0;
    AB_Result r = g.api.Register(name ? name : "unnamed", AB_API_VERSION, &client);
    if (r < 0) {
        g.haveApi = false;
#if !defined(AB_SDK_HOST)
        OSDynLoad_Release(g.module);
        g.module = nullptr;
#endif
        return r;
    }
    g.client = client;
    return AB_OK;
}

AB_Result AB_Shutdown(void) {
    if (!ready()) return AB_OK;
    g.api.Unregister(g.client);
    g.client = 0;
    g.haveApi = false;
#if !defined(AB_SDK_HOST)
    if (g.module) { OSDynLoad_Release(g.module); g.module = nullptr; }
#endif
    return AB_OK;
}

bool AB_IsAvailable(void) { return ready(); }
uint32_t AB_GetVersion(void) { return ready() ? g.moduleVersion : 0; }
uint32_t AB_GetSdkVersion(void) { return AB_API_VERSION; }

#define AB_REQUIRE_READY() \
    if (!ready()) return AB_ERR_UNAVAILABLE

AB_Result AB_GetCapabilities(uint32_t *out) { AB_REQUIRE_READY(); return g.api.GetCapabilities(g.client, out); }
AB_Result AB_GetStatus(AB_Status *out) {
    AB_REQUIRE_READY();
    if (out && out->struct_size == 0) out->struct_size = sizeof(AB_Status);
    return g.api.GetStatus(g.client, out);
}
AB_Result AB_Audio_CreateStream(const AB_StreamConfig *cfg, AB_Stream *out) {
    AB_REQUIRE_READY(); return g.api.CreateStream(g.client, cfg, out);
}
AB_Result AB_Audio_DestroyStream(AB_Stream s) { AB_REQUIRE_READY(); return g.api.DestroyStream(g.client, s); }
AB_Result AB_Audio_Submit(AB_Stream s, const int16_t *pcm, uint32_t frames, uint32_t *accepted) {
    if (accepted) *accepted = 0;
    AB_REQUIRE_READY(); return g.api.Submit(g.client, s, pcm, frames, accepted);
}
AB_Result AB_Audio_SetVolume(AB_Stream s, float v) { AB_REQUIRE_READY(); return g.api.SetVolume(g.client, s, v); }
AB_Result AB_Audio_SetPaused(AB_Stream s, bool p) { AB_REQUIRE_READY(); return g.api.SetPaused(g.client, s, p ? 1u : 0u); }
AB_Result AB_Audio_SetRoute(AB_Stream s, uint32_t r) { AB_REQUIRE_READY(); return g.api.SetRoute(g.client, s, r); }
AB_Result AB_Audio_SetDucking(AB_Stream s, bool en, float v) {
    AB_REQUIRE_READY(); return g.api.SetDucking(g.client, s, en ? 1u : 0u, v);
}
AB_Result AB_Audio_Flush(AB_Stream s) { AB_REQUIRE_READY(); return g.api.Flush(g.client, s); }
AB_Result AB_Audio_GetInfo(AB_Stream s, AB_StreamInfo *out) {
    AB_REQUIRE_READY();
    if (out && out->struct_size == 0) out->struct_size = sizeof(AB_StreamInfo);
    return g.api.StreamInfo(g.client, s, out);
}
AB_Result AB_Mic_Open(const AB_MicConfig *cfg, AB_MicSub *out) {
    if (out) *out = 0;
    AB_REQUIRE_READY(); return g.api.MicOpen(g.client, cfg, out);
}
AB_Result AB_Mic_Read(AB_MicSub sub, int16_t *dst, uint32_t max, uint32_t *got) {
    if (got) *got = 0;
    AB_REQUIRE_READY(); return g.api.MicRead(g.client, sub, dst, max, got);
}
AB_Result AB_Mic_GetInfo(AB_MicSub sub, AB_MicInfo *out) {
    AB_REQUIRE_READY();
    if (out && out->struct_size == 0) out->struct_size = sizeof(AB_MicInfo);
    return g.api.MicInfo(g.client, sub, out);
}
AB_Result AB_Mic_Close(AB_MicSub sub) { AB_REQUIRE_READY(); return g.api.MicClose(g.client, sub); }

} // extern "C"
