// ab_platform.h -- the only place where the core touches the operating system.
//
// On the Wii U (__WIIU__, defined by wut's toolchain) a Mutex is a coreinit OSMutex; everywhere else (the host
// tests) it is a std::mutex. The core never creates threads itself: the module's service thread (Wii U) or the
// test harness (host) drives Engine::render() and Engine::pumpMic().
#pragma once

#include <cstdint>

#if defined(__WIIU__)
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
namespace ab {
class Mutex {
public:
    Mutex() { OSInitMutex(&m_); }
    void lock() { OSLockMutex(&m_); }
    void unlock() { OSUnlockMutex(&m_); }
private:
    OSMutex m_;
};
inline void sleepMs(uint32_t ms) { OSSleepTicks(OSMillisecondsToTicks(ms)); }
} // namespace ab
#else
#include <chrono>
#include <mutex>
#include <thread>
namespace ab {
class Mutex {
public:
    void lock() { m_.lock(); }
    void unlock() { m_.unlock(); }
private:
    std::mutex m_;
};
inline void sleepMs(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
} // namespace ab
#endif

namespace ab {
struct LockGuard {
    explicit LockGuard(Mutex &m) : m_(m) { m_.lock(); }
    ~LockGuard() { m_.unlock(); }
    LockGuard(const LockGuard &) = delete;
    LockGuard &operator=(const LockGuard &) = delete;
private:
    Mutex &m_;
};
} // namespace ab
