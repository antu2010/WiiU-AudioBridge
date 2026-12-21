/*
 * audiobridge_abi.h -- the binary interface between libaudiobridge (client SDK) and the AudioBridge module.
 *
 * Plugin authors do NOT use this header: they use audiobridge.h. It is installed only because the SDK and the module
 * are built from the same sources. The functions below are exported by the module under exactly these names (see
 * AB_MODULE_EXPORT_LIST) and looked up by the SDK with OSDynLoad_FindExport. Every parameter is a plain C type
 * (no bool, no 64-bit values, floats only where noted), so the layout is the standard PowerPC EABI one.
 *
 * Compatibility rule: the module may only ADD exports and ADD trailing fields to structs (always guarded by
 * struct_size). The SDK refuses to run against a module whose AB_API_VERSION_MAJOR differs.
 */
#ifndef AUDIOBRIDGE_ABI_H
#define AUDIOBRIDGE_ABI_H

#include "audiobridge.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AB_MODULE_NAME "homebrew_audiobridge" /* name passed to OSDynLoad_Acquire; = WUMS_MODULE_EXPORT_NAME */

typedef struct ABModuleApi {
    uint32_t (*GetVersion)(void);
    AB_Result (*Register)(const char *name, uint32_t sdk_version, uint32_t *out_client);
    AB_Result (*Unregister)(uint32_t client);
    AB_Result (*GetCapabilities)(uint32_t client, uint32_t *out);
    AB_Result (*GetStatus)(uint32_t client, AB_Status *out);
    AB_Result (*CreateStream)(uint32_t client, const AB_StreamConfig *cfg, AB_Stream *out);
    AB_Result (*DestroyStream)(uint32_t client, AB_Stream s);
    AB_Result (*Submit)(uint32_t client, AB_Stream s, const int16_t *pcm, uint32_t frames, uint32_t *accepted);
    AB_Result (*SetVolume)(uint32_t client, AB_Stream s, float volume);
    AB_Result (*SetPaused)(uint32_t client, AB_Stream s, uint32_t paused);
    AB_Result (*SetRoute)(uint32_t client, AB_Stream s, uint32_t route);
    AB_Result (*SetDucking)(uint32_t client, AB_Stream s, uint32_t enabled, float duck_volume);
    AB_Result (*Flush)(uint32_t client, AB_Stream s);
    AB_Result (*StreamInfo)(uint32_t client, AB_Stream s, AB_StreamInfo *out);
    AB_Result (*MicOpen)(uint32_t client, const AB_MicConfig *cfg, AB_MicSub *out);
    AB_Result (*MicRead)(uint32_t client, AB_MicSub sub, int16_t *dst, uint32_t max_samples, uint32_t *out_samples);
    AB_Result (*MicInfo)(uint32_t client, AB_MicSub sub, AB_MicInfo *out);
    AB_Result (*MicClose)(uint32_t client, AB_MicSub sub);
} ABModuleApi;

/* X-macro: member name in ABModuleApi / exported symbol name. Single source of truth for module and SDK. */
#define AB_MODULE_EXPORT_LIST(X)          \
    X(GetVersion, ABModule_GetVersion)    \
    X(Register, ABModule_Register)        \
    X(Unregister, ABModule_Unregister)    \
    X(GetCapabilities, ABModule_GetCapabilities) \
    X(GetStatus, ABModule_GetStatus)      \
    X(CreateStream, ABModule_CreateStream) \
    X(DestroyStream, ABModule_DestroyStream) \
    X(Submit, ABModule_Submit)            \
    X(SetVolume, ABModule_SetVolume)      \
    X(SetPaused, ABModule_SetPaused)      \
    X(SetRoute, ABModule_SetRoute)        \
    X(SetDucking, ABModule_SetDucking)    \
    X(Flush, ABModule_Flush)              \
    X(StreamInfo, ABModule_StreamInfo)    \
    X(MicOpen, ABModule_MicOpen)          \
    X(MicRead, ABModule_MicRead)          \
    X(MicInfo, ABModule_MicInfo)          \
    X(MicClose, ABModule_MicClose)

#ifdef __cplusplus
}
#endif
#endif
