// mic_backend.cpp -- see mic_backend.h. Uses exactly the API surface documented in wut's mic.h:
//   MICInit(instance, unused, MICWorkMemory*, MICError*) -> MICHandle, MICOpen, MICGetStatus (-> MICStatus{state,
//   availableData, bufferPos}), MICSetDataConsumed, MICClose, MICUninit.
// UNVERIFIED semantics (the header does not say; hardware test M1 checks them): that the sample buffer is a ring
// of `sampleMaxCount` signed 16-bit mono samples, that `bufferPos` is the index of the oldest unread sample and
// `availableData` the number of unread samples.
#include "mic_backend.h"

#include <malloc.h>
#include <cstring>
#include <new>

#include "../../core/ab_sdlog.h"

#include <coreinit/cache.h>
#include <coreinit/dynload.h>
#include <coreinit/memdefaultheap.h>
#include "dma_mem.h"
#include <mic/mic.h>

namespace abmod {

// mic.rpl is bound at run time for the same reason as sndcore2 in ax_output.cpp: this module outlives every
// application, so functions imported the ordinary way would belong to a library copy that is no longer in use.
#define AB_MIC_FUNCS(X) X(MICInit) X(MICOpen) X(MICGetStatus) X(MICSetDataConsumed) X(MICClose) X(MICUninit)
struct WiiUMic::MicApi {
    OSDynLoad_Module module = nullptr;
#define AB_DECL(name) decltype(&::name) name = nullptr;
    AB_MIC_FUNCS(AB_DECL)
#undef AB_DECL
};

AB_Result WiiUMic::start() {
    if (open_) return AB_OK;
    if (!api_) {
        MicApi *api = new (std::nothrow) MicApi();
        if (!api) return AB_ERR_NO_MEMORY;
        if (OSDynLoad_Acquire("mic", &api->module) != OS_DYNLOAD_OK) { absl::log("mic", "mic.rpl could not be loaded"); delete api; return AB_ERR_UNSUPPORTED; }
        bool all = true;
#define AB_FIND(name) if (OSDynLoad_FindExport(api->module, OS_DYNLOAD_EXPORT_FUNC, #name, (void **)&api->name) != OS_DYNLOAD_OK) { all = false; absl::log("mic", "export not found: %s", #name); }
        AB_MIC_FUNCS(AB_FIND)
#undef AB_FIND
        if (!all) { OSDynLoad_Release(api->module); delete api; return AB_ERR_UNSUPPORTED; }
        api_ = api;
    }
    MICWorkMemory work;
    memset(&work, 0, sizeof(work));
    work.sampleMaxCount = 0x2800;                            // documented minimum
    bufferSamples_ = (uint32_t)work.sampleMaxCount;
    // documented: 0x40 aligned, sampleMaxCount * 2 bytes. Taken from the application's default heap, not the module's own
    // heap: the system writes the samples by DMA at physical addresses (see ax_output.cpp).
    buffer_ = dma::alloc(bufferSamples_ * sizeof(int16_t), "mic buffer");
    if (!buffer_) return AB_ERR_NO_MEMORY;
    memset(buffer_, 0, bufferSamples_ * sizeof(int16_t));
    DCStoreRange(buffer_, bufferSamples_ * sizeof(int16_t));
    work.sampleBuffer = buffer_;

    MICError err = MIC_ERROR_OK;
    handle_ = api_->MICInit(MIC_INSTANCE_0, 0, &work, &err);
    if (err != MIC_ERROR_OK || handle_ < 0) {
        dma::free(buffer_); buffer_ = nullptr; handle_ = -1;
        absl::log("mic", "MICInit failed (error %d, handle %d): the game probably owns the microphone", (int)err, (int)handle_);
        stop();                                              // release mic.rpl again
        return AB_ERR_BUSY;                                  // most likely the game already owns the microphone
    }
    if (api_->MICOpen(handle_) != MIC_ERROR_OK) {
        api_->MICUninit(handle_);
        dma::free(buffer_); buffer_ = nullptr; handle_ = -1;
        absl::log("mic", "MICOpen failed");
        stop();
        return AB_ERR_NOT_READY;
    }
    open_ = true;
    absl::log("mic", "microphone opened");
    return AB_OK;
}

void WiiUMic::stop() {
    if (open_) {
        api_->MICClose(handle_);
        api_->MICUninit(handle_);
        dma::free(buffer_);
        buffer_ = nullptr;
        handle_ = -1;
        open_ = false;
    }
    if (api_) { OSDynLoad_Release(api_->module); delete api_; api_ = nullptr; }
}

uint32_t WiiUMic::poll(int16_t *dst, uint32_t max) {
    if (!open_) return 0;
    MICStatus st;
    memset(&st, 0, sizeof(st));
    if (api_->MICGetStatus(handle_, &st) != MIC_ERROR_OK) return 0;
    if (!(st.state & (1 << 1))) return 0;                    // header: "1 << 1 = Open"
    int avail = st.availableData;
    if (avail <= 0 || st.bufferPos < 0 || (uint32_t)st.bufferPos >= bufferSamples_) return 0;
    uint32_t n = (uint32_t)avail < max ? (uint32_t)avail : max;
    if (n > bufferSamples_) n = bufferSamples_;
    DCInvalidateRange(buffer_, bufferSamples_ * sizeof(int16_t));   // the data was written by the system, not the CPU
    const int16_t *ring = (const int16_t *)buffer_;
    uint32_t pos = (uint32_t)st.bufferPos;
    for (uint32_t i = 0; i < n; i++) {
        dst[i] = ring[pos];
        if (++pos == bufferSamples_) pos = 0;
    }
    api_->MICSetDataConsumed(handle_, (int)n);
    return n;
}

} // namespace abmod
