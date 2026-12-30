// SPDX-License-Identifier: GPL-2.0-only
#include "log.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "../../common/sd_writer.hpp"

namespace {

constexpr size_t PendingSize = 0x4000;
constexpr size_t ThreadStackSize = 0x8000;
/// A log larger than this when HEN first writes to it is started afresh, so
/// that it cannot grow without bound over many boots.
constexpr u64 MaxLogSize = 0x100000;
constexpr char LogPath[] = "/kaihen/hen-log.txt";

char g_pending[PendingSize] = {};
size_t g_pending_length = 0;
Mutex g_mutex;
Handle g_filesystem_root = INVALID_HANDLE;
bool g_sd = false;
bool g_sd_thread_started = false;
bool g_ready = false;
bool g_time_ready = false;
Thread g_sd_thread = {};
alignas(0x1000) u8 g_sd_thread_stack[ThreadStackSize] = {};

void appendLocked(const char* text, size_t length) {
    if (!length)
        return;
    // The SD writer consumes this bounded queue; the HEN main thread never
    // opens or writes the log file.
    if (g_pending_length + length > PendingSize) {
        const size_t keep_pending = PendingSize / 2;
        const size_t drop = g_pending_length > keep_pending
                                ? g_pending_length - keep_pending : 0;
        std::memmove(g_pending, g_pending + drop, g_pending_length - drop);
        g_pending_length -= drop;
    }
    std::memcpy(g_pending + g_pending_length, text, length);
    g_pending_length += length;
}

/// Owns all SD I/O. The HEN main thread only appends to g_pending; this
/// thread takes a snapshot, writes it, flushes, commits and closes the file.
/// It never touches the network, so a dead link cannot block HEN.
void sdThread(void*) {
    bool first_write = true;
    for (;;) {
        svcSleepThread(2000000000ull);
        if (!g_sd || g_filesystem_root == INVALID_HANDLE)
            continue;

        char chunk[PendingSize];
        size_t length = 0;
        mutexLock(&g_mutex);
        length = g_pending_length;
        if (length) {
            std::memcpy(chunk, g_pending, length);
            g_pending_length = 0;
        }
        mutexUnlock(&g_mutex);
        if (!length)
            continue;

        SdAppendFile file;
        Result rc = file.open(g_filesystem_root, LogPath, false);
        if (R_SUCCEEDED(rc) && first_write && file.size() > MaxLogSize)
            rc = file.open(g_filesystem_root, LogPath, true);
        if (R_SUCCEEDED(rc))
            first_write = false;
        if (R_SUCCEEDED(rc))
            rc = file.write(chunk, length);
        if (R_SUCCEEDED(rc))
            rc = file.flush();
        file.close();
        if (R_FAILED(rc)) {
            // Keep the bytes for the next attempt if they still fit.
            mutexLock(&g_mutex);
            if (length + g_pending_length <= PendingSize) {
                std::memmove(g_pending + length, g_pending, g_pending_length);
                std::memcpy(g_pending, chunk, length);
                g_pending_length += length;
            }
            mutexUnlock(&g_mutex);
            svcSleepThread(5000000000ull);
        }
    }
}

} // namespace

namespace hen {

void logConfigure(Handle filesystem_root, bool sd) {
    g_sd = sd;
    if (g_filesystem_root == INVALID_HANDLE && filesystem_root != INVALID_HANDLE) {
        g_filesystem_root = filesystem_root;
        mutexInit(&g_mutex);
        g_ready = true;
        // time:u only for the log's timestamps, so only while it is on
        g_time_ready = sd && R_SUCCEEDED(timeInitialize());
        if (sd && !g_time_ready)
            hen::logWrite("time:u unavailable; timestamps use the boot tick");
    }

    if (g_sd && !g_sd_thread_started) {
        g_sd_thread_started = true;
        const Result create = threadCreate(&g_sd_thread, sdThread, nullptr,
            g_sd_thread_stack, sizeof(g_sd_thread_stack), 0x2C, -2);
        const Result start = R_SUCCEEDED(create) ? threadStart(&g_sd_thread) : create;
        if (R_FAILED(create) || R_FAILED(start)) {
            g_sd_thread_started = false;
            hen::logWrite("log-sd thread create=0x%08x start=0x%08x",
                          static_cast<unsigned>(create), static_cast<unsigned>(start));
        }
    }
}

void logWrite(const char* format, ...) {
    // Nothing is kept while the log is off ([log] sd = 0, the default).
    if (!g_ready || !g_sd)
        return;
    char line[256] = {};
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (length <= 0)
        return;

    mutexLock(&g_mutex);
    char entry[300] = {};
    int entry_length = 0;
    if (g_time_ready) {
        const TimeType type = TimeType_UserSystemClock;
        u64 stamp = 0;
        time_t seconds = 0;
        struct tm calendar = {};
        if (R_SUCCEEDED(timeGetCurrentTime(type, &stamp))) {
            seconds = static_cast<time_t>(stamp);
        }
        if (seconds && gmtime_r(&seconds, &calendar)) {
            entry_length = std::snprintf(entry, sizeof(entry),
                "[%04d-%02d-%02dT%02d:%02d:%02dZ] ",
                calendar.tm_year + 1900, calendar.tm_mon + 1, calendar.tm_mday,
                calendar.tm_hour, calendar.tm_min, calendar.tm_sec);
        }
    }
    if (entry_length <= 0) {
        const u64 frequency = armGetSystemTickFreq();
        entry_length = std::snprintf(entry, sizeof(entry), "[t+%llus] ",
            static_cast<unsigned long long>(
                frequency ? armGetSystemTick() / frequency : 0));
    }
    if (entry_length > 0 && entry_length < static_cast<int>(sizeof(entry)))
        appendLocked(entry, static_cast<size_t>(entry_length));
    appendLocked(line, static_cast<size_t>(length));
    appendLocked("\n", 1);
    mutexUnlock(&g_mutex);
}

} // namespace hen
