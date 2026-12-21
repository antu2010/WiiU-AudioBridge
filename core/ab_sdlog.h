// ab_sdlog.h -- tiny text log on the SD card, shared by the AudioBridge module, the test plugins and the Ufin plugin.
//
//   Log file : <SD>/wiiu/apps/ufin/audiobridge_log.txt   (all components append to the same file, tagged)
//   Toggle   : <SD>/wiiu/apps/ufin/audiobridge_log.on     (logging is ON while this file exists)
//
// The toggle is a file so that it works for every component without any of them reading a settings file, and can be
// flipped without running anything: create or delete the file on a PC, or use the "Write a log file" switch in the
// Ufin Background Music plugin menu (it creates/deletes the same file). The marker is re-checked about once a second,
// so switching it takes effect while a game is running.
//
// Safe to call from any thread. Every line is opened/appended/closed, so nothing is lost on a crash; the file stops
// growing at 1 MiB. Not for hot paths (one file open per line). NEVER log tokens, passwords or stream URLs.
#pragma once

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "ab_platform.h"

#ifndef AB_SDLOG_DIR
// "fs:" is the prefix a plugin/module uses for wut's file system (the Ufin plugin reading config.json proved it works).
#define AB_SDLOG_DIR "fs:/vol/external01/wiiu/apps/ufin"
#endif

#if !defined(__WIIU__)
#include <chrono>
#endif

namespace absl {

constexpr const char* kLogFile = AB_SDLOG_DIR "/audiobridge_log.txt";
constexpr const char* kMarkerFile = AB_SDLOG_DIR "/audiobridge_log.on";
constexpr long kMaxLogBytes = 1024 * 1024;

inline uint64_t nowMs() {
#if defined(__WIIU__)
    return (uint64_t)OSTicksToMilliseconds(OSGetSystemTime());
#else
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}

inline bool fileExists(const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

// Cached: the marker file is looked at most once per second.
inline bool enabled() {
    static uint64_t lastCheck = 0;
    static bool cached = false;
    static bool checkedOnce = false;
    const uint64_t t = nowMs();
    if (!checkedOnce || t - lastCheck >= 1000) {
        checkedOnce = true;
        lastCheck = t;
        cached = fileExists(kMarkerFile);
    }
    return cached;
}

// Creates or removes the marker. Returns false if the file could not be created.
inline bool setEnabled(bool on) {
    if (on) {
        FILE* f = std::fopen(kMarkerFile, "wb");
        if (!f) return false;
        std::fputs("delete this file to switch the AudioBridge / Ufin background music log off\n", f);
        std::fclose(f);
    } else {
        std::remove(kMarkerFile);
    }
    return true;
}

inline void vlog(const char* tag, const char* fmt, va_list ap) {
    if (!enabled()) return;
    char line[400];
    const int head = std::snprintf(line, sizeof(line), "[%8llu] %-9s ", (unsigned long long)nowMs(), tag);
    if (head < 0 || (size_t)head >= sizeof(line)) return;
    std::vsnprintf(line + head, sizeof(line) - (size_t)head - 2, fmt, ap);
    size_t n = std::strlen(line);
    line[n++] = '\n';
    line[n] = 0;

    static ab::Mutex mutex;
    ab::LockGuard guard(mutex);
    FILE* f = std::fopen(kLogFile, "ab");
    if (!f) return;
    std::fseek(f, 0, SEEK_END);
    if (std::ftell(f) < kMaxLogBytes) std::fwrite(line, 1, n, f);
    std::fclose(f);
}

inline void log(const char* tag, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
inline void log(const char* tag, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog(tag, fmt, ap);
    va_end(ap);
}

} // namespace absl
