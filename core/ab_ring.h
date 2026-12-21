// ab_ring.h -- single-producer / single-consumer ring of interleaved int16 frames.
//
// Design rules (they follow from the target: a Wii U's Espresso CPU has no lock-free 8-byte atomics -- Ufin's own
// decoder.h makes the same point -- and audio callbacks must never block or allocate):
//   * indices are free-running 32-bit counters (std::atomic<uint32_t>), capacity is a power of two, so the
//     counter wrap at 2^32 is harmless;
//   * the producer only writes `write_`, the consumer only writes `read_`;
//   * flushing is a *request* from the producer that the consumer carries out, so the producer never touches
//     `read_`. Data written after the request survives it.
//   * memory is allocated once, in init(); push/pop/peek never allocate.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "ab_platform.h"

namespace ab {

class PcmRing {
public:
    PcmRing() = default;
    ~PcmRing() { release(); }
    PcmRing(const PcmRing &) = delete;
    PcmRing &operator=(const PcmRing &) = delete;

    static uint32_t roundUpPow2(uint32_t v) {
        uint32_t p = 1;
        while (p < v && p < (1u << 30)) p <<= 1;
        return p;
    }

    // Capacity is rounded up to a power of two. Returns false if the memory could not be obtained.
    bool init(uint32_t minFrames, uint32_t channels) {
        release();
        if (channels == 0 || channels > 2 || minFrames == 0) return false;
        const uint32_t cap = roundUpPow2(minFrames < 16 ? 16 : minFrames);
        // 64-byte aligned: harmless on the host, and friendly to the Wii U's cache lines.
        void *mem = nullptr;
#if defined(__WIIU__)
        mem = memalign(64, (size_t)cap * channels * sizeof(int16_t));
#else
        if (posix_memalign(&mem, 64, (size_t)cap * channels * sizeof(int16_t)) != 0) mem = nullptr;
#endif
        if (!mem) return false;
        data_ = static_cast<int16_t *>(mem);
        memset(data_, 0, (size_t)cap * channels * sizeof(int16_t));
        cap_ = cap;
        mask_ = cap - 1;
        ch_ = channels;
        write_.store(0, std::memory_order_relaxed);
        read_.store(0, std::memory_order_relaxed);
        flushSeq_.store(0, std::memory_order_relaxed);
        flushAck_ = 0;
        flushTarget_.store(0, std::memory_order_relaxed);
        return true;
    }

    void release() {
        if (data_) free(data_);
        data_ = nullptr;
        cap_ = mask_ = ch_ = 0;
    }

    uint32_t capacityFrames() const { return cap_; }
    uint32_t channels() const { return ch_; }
    size_t bytes() const { return (size_t)cap_ * ch_ * sizeof(int16_t); }

    // ---- producer side ----
    uint32_t freeFrames() const {
        const uint32_t w = write_.load(std::memory_order_relaxed);
        const uint32_t r = read_.load(std::memory_order_acquire);
        return cap_ - (w - r);
    }
    // Copies as many whole frames as fit; returns how many were taken.
    uint32_t push(const int16_t *src, uint32_t frames) {
        const uint32_t w = write_.load(std::memory_order_relaxed);
        const uint32_t r = read_.load(std::memory_order_acquire);
        uint32_t room = cap_ - (w - r);
        if (frames > room) frames = room;
        if (frames == 0) return 0;
        const uint32_t start = w & mask_;
        const uint32_t first = frames < cap_ - start ? frames : cap_ - start;
        memcpy(data_ + (size_t)start * ch_, src, (size_t)first * ch_ * sizeof(int16_t));
        if (frames > first) memcpy(data_, src + (size_t)first * ch_, (size_t)(frames - first) * ch_ * sizeof(int16_t));
        write_.store(w + frames, std::memory_order_release);
        return frames;
    }
    // Asks the consumer to discard everything written so far.
    void requestFlush() {
        flushTarget_.store(write_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        flushSeq_.fetch_add(1, std::memory_order_release);
    }

    // ---- consumer side ----
    // Carries out a pending flush request; call once at the start of every consumer pass.
    // Returns true if a flush was carried out (the caller should reset any per-stream playback state).
    bool serviceFlush() {
        const uint32_t seq = flushSeq_.load(std::memory_order_acquire);
        if (seq == flushAck_) return false;
        flushAck_ = seq;
        const uint32_t target = flushTarget_.load(std::memory_order_relaxed);
        const uint32_t r = read_.load(std::memory_order_relaxed);
        // `target` is "ahead of or equal to" r in wrap-around arithmetic whenever the flush has not been served.
        if ((int32_t)(target - r) > 0) read_.store(target, std::memory_order_release);
        return true;
    }
    uint32_t availableFrames() const {
        return write_.load(std::memory_order_acquire) - read_.load(std::memory_order_relaxed);
    }
    // Sample `ch` of the frame `offset` frames after the read position (offset < availableFrames()).
    int16_t peek(uint32_t offset, uint32_t ch) const {
        const uint32_t r = read_.load(std::memory_order_relaxed);
        return data_[(size_t)((r + offset) & mask_) * ch_ + ch];
    }
    void advance(uint32_t frames) {
        read_.store(read_.load(std::memory_order_relaxed) + frames, std::memory_order_release);
    }
    // Copies up to `frames` frames out and consumes them.
    uint32_t pop(int16_t *dst, uint32_t frames) {
        const uint32_t avail = availableFrames();
        if (frames > avail) frames = avail;
        if (frames == 0) return 0;
        const uint32_t r = read_.load(std::memory_order_relaxed);
        const uint32_t start = r & mask_;
        const uint32_t first = frames < cap_ - start ? frames : cap_ - start;
        memcpy(dst, data_ + (size_t)start * ch_, (size_t)first * ch_ * sizeof(int16_t));
        if (frames > first) memcpy(dst + (size_t)first * ch_, data_, (size_t)(frames - first) * ch_ * sizeof(int16_t));
        read_.store(r + frames, std::memory_order_release);
        return frames;
    }

private:
    int16_t *data_ = nullptr;
    uint32_t cap_ = 0, mask_ = 0, ch_ = 0;
    std::atomic<uint32_t> write_{0};
    std::atomic<uint32_t> read_{0};
    std::atomic<uint32_t> flushSeq_{0};
    std::atomic<uint32_t> flushTarget_{0};
    uint32_t flushAck_ = 0; // consumer-only
};

} // namespace ab
