// dma_mem.h -- memory for buffers that the audio hardware reads/writes by DMA (AX voice buffers, microphone buffer).
//
// WHY: the first four hardware runs gave one constant loud tone instead of music. The log showed the voice buffer at
// 0x81cc4d40 / 0x81de3400 / 0x81d92080 -- the same 0x81c.. region in every process, so NOT the game's MEM2 (0x1.. - 0x4..).
// Aroma redirects the default heap of a module to a heap of its own, so MEMAllocFromDefaultHeapEx() called from the
// module still returned module memory (virtual != physical): the DMA read unrelated memory.
//
// This allocates from the RUNNING PROCESS's MEM2 base heap instead, looked up in coreinit at run time on every call (so it
// is never a pointer into an earlier application's copy). If that is not possible it falls back to the old behaviour and
// says so in the log. Every allocation is logged with its effective AND physical address.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <coreinit/dynload.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memheap.h>

#include "../../core/ab_sdlog.h"

namespace abmod {
namespace dma {

namespace detail {
constexpr uint32_t kHeader = 0x40;            // keeps the user pointer 0x40-aligned and leaves room for the bookkeeping
constexpr uint32_t kMagic  = 0xAB0D3A01u;
enum Kind : uint32_t { kProcessMem2 = 1, kDefaultHeap = 2 };

struct Book {                                  // lives just before the user pointer
    uint32_t magic, kind;
    void *heap;
    void *base;
};

struct CoreApi {
    OSDynLoad_Module mod = nullptr;
    decltype(&::MEMGetBaseHeapHandle) baseHeap = nullptr;
    decltype(&::MEMAllocFromExpHeapEx) allocExp = nullptr;
    decltype(&::MEMFreeToExpHeap) freeExp = nullptr;
    uint32_t (*toPhys)(uint32_t) = nullptr;     // own type: no dependency on which wut header declares it
    bool ok = false;
    CoreApi() {
        if (OSDynLoad_Acquire("coreinit", &mod) != OS_DYNLOAD_OK) { mod = nullptr; return; }
        ok = OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "MEMGetBaseHeapHandle", (void **)&baseHeap) == OS_DYNLOAD_OK &&
             OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "MEMAllocFromExpHeapEx", (void **)&allocExp) == OS_DYNLOAD_OK &&
             OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "MEMFreeToExpHeap", (void **)&freeExp) == OS_DYNLOAD_OK;
        if (OSDynLoad_FindExport(mod, OS_DYNLOAD_EXPORT_FUNC, "OSEffectiveToPhysical", (void **)&toPhys) != OS_DYNLOAD_OK) toPhys = nullptr;
    }
    ~CoreApi() { if (mod) OSDynLoad_Release(mod); }
    CoreApi(const CoreApi &) = delete;
    CoreApi &operator=(const CoreApi &) = delete;
};
} // namespace detail

// Physical address of an effective address (0 if unknown). Only for the log.
inline uint32_t physical(const void *p) {
    detail::CoreApi api;
    return api.toPhys ? (uint32_t)api.toPhys((uint32_t)(uintptr_t)p) : 0u;
}

// `tag` only appears in the log. Returns a 0x40-aligned block, or nullptr.
inline void *alloc(size_t size, const char *tag) {
    using namespace detail;
    const uint32_t total = (uint32_t)size + kHeader;
    {
        CoreApi api;
        if (api.ok) {
            MEMHeapHandle heap = api.baseHeap(MEM_BASE_HEAP_MEM2);
            void *base = heap ? api.allocExp(heap, total, 0x40) : nullptr;
            if (base) {
                uint8_t *user = (uint8_t *)base + kHeader;
                Book *b = (Book *)(user - sizeof(Book));
                b->magic = kMagic; b->kind = kProcessMem2; b->heap = (void *)heap; b->base = base;
                const uint32_t eff = (uint32_t)(uintptr_t)user;
                absl::log("dma", "%s: %u bytes from the process MEM2 base heap at 0x%08x (physical 0x%08x)", tag, (unsigned)size, (unsigned)eff,
                          (unsigned)(api.toPhys ? api.toPhys(eff) : 0u));
                return user;
            }
            absl::log("dma", "%s: the MEM2 base heap gave nothing (heap=%p)", tag, (void *)heap);
        } else {
            absl::log("dma", "%s: coreinit lookup failed (module=%p)", tag, (void *)api.mod);
        }
    }
    void *base = MEMAllocFromDefaultHeapEx(total, 0x40);   // old behaviour: probably the module's heap, probably wrong for DMA
    if (!base) return nullptr;
    uint8_t *user = (uint8_t *)base + kHeader;
    Book *b = (Book *)(user - sizeof(Book));
    b->magic = kMagic; b->kind = kDefaultHeap; b->heap = nullptr; b->base = base;
    absl::log("dma", "%s: FALLBACK to the default heap at %p (physical 0x%08x) -- DMA may read the wrong memory", tag, (void *)user, (unsigned)physical(user));
    return user;
}

inline void free(void *user) {
    using namespace detail;
    if (!user) return;
    Book *b = (Book *)((uint8_t *)user - sizeof(Book));
    if (b->magic != kMagic) { absl::log("dma", "free: %p was not allocated here, ignored", user); return; }
    const uint32_t kind = b->kind;
    void *heap = b->heap, *base = b->base;
    b->magic = 0;
    if (kind == kProcessMem2) {
        CoreApi api;
        if (api.ok && heap) api.freeExp((MEMHeapHandle)heap, base);
        else absl::log("dma", "free: coreinit lookup failed, block %p leaked", base);
    } else {
        MEMFreeToDefaultHeap(base);
    }
}

} // namespace dma
} // namespace abmod
