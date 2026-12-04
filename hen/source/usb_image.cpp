// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) usb_image.hpp
#include "usb_image.hpp"

#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <kaihen/patch.h>

#include "../../common/sd_writer.hpp"
#include "../../layeredfs/usb_mailbox.hpp"
#include "../../usbms/usbms.h"
#include "log.hpp"
#include "net_client.hpp"
#include "net_socket.hpp"
#include "sm_proxy.hpp"

namespace UsbImage {
namespace {

using LayeredFs::UsbMailbox;

constexpr Result Failed = MAKERESULT(Module_Libnx, LibnxError_IoError);
constexpr Result NotReady = MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
/// What the resident hands the game for a read HEN could not do.
constexpr u64 ReadFailed = 0x2ee202;

SmProxy* g_proxy = nullptr;
Mutex g_lock;
bool g_lock_made = false;
bool g_opened = false;     // usb:hs session open
bool g_mounted = false;
bool g_broken = false;     // a failed mount: not tried again until reboot
UsbmsImage* g_file = nullptr;
// The image is on a PC (openNet): reads go to NetClient, not the drive.
bool g_net = false;
u32 g_net_address = 0;
u16 g_net_port = 0;
char g_net_path[0x301] = {};
/// How long a read may take with the connection made anew: less than the
/// resident waits for a request (UsbRequestTimeoutNs).
constexpr unsigned NetReadWaitMs = 10000;
u64 g_file_size = 0;
char g_file_path[0x301] = {};

Thread g_thread;
bool g_serving = false;
bool g_mapped = false;     // the mailbox's pages are mapped as data in FS
Service* g_ro = nullptr;
Handle g_fs_process = INVALID_HANDLE;
u64 g_mailbox = 0;
alignas(0x1000) u8 g_stack[0x8000];
alignas(0x1000) u8 g_window[LayeredFs::UsbWindowSize];
Thread* g_server_thread = nullptr;

// Counters for the status line (written by the serving thread only).
u64 g_requests = 0, g_failures = 0, g_served_bytes = 0, g_busy_ticks = 0;
u64 g_drive_ticks = 0, g_ro_ticks = 0;  // of g_busy_ticks: reading the drive, writing through RO
Result g_last_error = 0;
u64 g_worst_ticks = 0;         // the slowest request
u64 g_box_timeouts = 0;        // FS's count of requests that waited too long
bool g_box_dead = false;       // FS reads no more
u64 g_serve_tick = 0;          // when the mailbox was set up
// Reads that failed and the drive reopened for them (under g_lock).
u64 g_read_failures = 0, g_recoveries = 0, g_recovered = 0;
char g_fail_text[128] = {};
u64 g_fail_offset = 0, g_fail_size = 0, g_fail_tick = 0;
u32 g_urb = 0, g_urbs = 0;     // the form asked for

Handle g_fs_root = INVALID_HANDLE;
Thread g_report_thread;
alignas(0x1000) u8 g_report_stack[0x4000];

/// The last few messages, shown on the USB line of LayeredFS's status file
/// (this base has no HEN log on the card).
char g_notes[3][200] = {};
unsigned g_note_count = 0;

void note(const char* format, ...) {
    char text[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    char* note_line = g_notes[g_note_count++ % 3];
    std::memcpy(note_line, text, sizeof(g_notes[0]) - 1);  // cut to fit
    note_line[sizeof(g_notes[0]) - 1] = 0;
    // and HEN's log on the card, when [log] sd is on (never called from the
    // serving thread, which must not wait on FS)
    hen::logWrite("%s", text);
}

void lock() {
    if (!g_lock_made) mutexInit(&g_lock), g_lock_made = true;
    mutexLock(&g_lock);
}

Result openService(Service* out) {
    if (!g_proxy) return NotReady;
    Handle handle = INVALID_HANDLE;
    const Result rc = g_proxy->openService("usb:hs", &handle);
    if (R_SUCCEEDED(rc)) serviceCreate(out, handle);
    return rc;
}

/// usbms's log: to HEN's log, but never from the serving thread, which must
/// not wait on anything that may wait on FS.
void logLine(const char* line) {
    if (g_server_thread && threadGetSelf() == g_server_thread) return;
    note("%s", line);
}

bool mount(u32 urb_size, u32 urbs) {
    if (g_mounted) return true;
    if (g_broken) return false;
    if (!urb_size) urb_size = 0x1000;
    if (!urbs) urbs = 4;
    g_urb = urb_size, g_urbs = urbs;
    if (!g_opened) {
        if (usbms_open(openService, logLine, 3000)) {
            g_broken = true;
            return false;
        }
        g_opened = true;
    }
    if (usbms_attach(urb_size, urbs) || usbms_mount()) {
        note("usb image: %s", usbms_error());
        g_broken = true;
        return false;
    }
    const UsbmsInfo* info = usbms_info();
    note("usb image: drive %04x:%04x speed %u (bulk %u), %u-byte blocks, "
                  "fs %u, reads of %u x %u", info->vid, info->pid, info->speed,
                  info->in_max_packet, info->block_size, info->fs_type,
                  info->urbs, info->urb_size);
    g_mounted = true;
    return true;
}

Result readHeap(void* out, u64 address, size_t size) {
    return ouncehenReadFsHeap(g_ro, g_fs_process, address, out, size);
}

Result writeHeap(u64 address, const void* bytes, size_t size) {
    return ouncehenWriteFsHeap(g_ro, g_fs_process, address, bytes, size);
}

void serverMain(void*) {
    const u64 window = g_mailbox + LayeredFs::UsbMailboxSize;
    u64 last_activity = armGetSystemTick();
    for (;;) {
        UsbMailbox box = {};
        if (R_FAILED(readHeap(&box, g_mailbox, sizeof(box)))) {
            svcSleepThread(20000000ull);
            continue;
        }
        g_box_timeouts = box.timeouts;
        g_box_dead = box.dead != 0;
        if (box.dead) {
            // A request timed out in FS: the resident reads no more.
            svcSleepThread(500000000ull);
            continue;
        }
        if (box.request == box.done) {
            const u64 idle = armTicksToNs(armGetSystemTick() - last_activity);
            svcSleepThread(idle < 3000000000ull ? 30000ull : 2000000ull);
            continue;
        }
        // The request's words, read a second time: the first read may have
        // caught the new sequence and the offset or size of the one before
        // (the resident writes those first, but a copy reads in any order).
        UsbMailbox again = {};
        if (R_FAILED(readHeap(&again, g_mailbox, sizeof(again))) ||
            again.request != box.request || again.done != box.done)
            continue;
        box = again;
        const u64 start = armGetSystemTick();
        u64 result = 0;
        const size_t size = box.size;
        const bool was_read = size && size <= sizeof(g_window) &&
                              R_SUCCEEDED(read(box.offset, g_window, size));
        const u64 read_end = armGetSystemTick();
        if (!was_read) {
            result = ReadFailed;
            g_failures++;
        } else if (R_FAILED(g_last_error = writeHeap(window, g_window, size))) {
            result = ReadFailed;
            g_failures++;
        }
        // (the resident set the result to zero with its request: written
        // only for a read that failed)
        if (result)
            writeHeap(g_mailbox + offsetof(UsbMailbox, result), &result, sizeof(result));
        // The resident waits for done to reach its request.
        ouncehenPublishFsContext(g_ro, g_fs_process,
                                 g_mailbox + offsetof(UsbMailbox, done),
                                 box.done, box.request);
        g_requests++;
        if (!result) g_served_bytes += size;
        last_activity = armGetSystemTick();
        g_drive_ticks += read_end - start;
        g_ro_ticks += last_activity - read_end;
        g_busy_ticks += last_activity - start;
        if (last_activity - start > g_worst_ticks) g_worst_ticks = last_activity - start;
    }
}

} // namespace

void setSmProxy(SmProxy* proxy) {
    g_proxy = proxy;
    NetSocket::setSmProxy(proxy);
}

void setFsRoot(Handle fs_root) { g_fs_root = fs_root; }

namespace {

/// Writes /kaihen/layeredfs/usb-status.txt when something went wrong, and
/// every half minute while the game reads. A thread of its own: it may wait
/// on FS, which the serving thread never may.
void reportMain(void*) {
    u64 written_failures = ~0ull, written_timeouts = ~0ull, written_requests = 0;
    bool written_dead = false;
    u64 last_write = 0;
    for (;;) {
        svcSleepThread(2000000000ull);
        if (g_fs_root == INVALID_HANDLE) continue;
        const u64 now = armGetSystemTick();
        const bool news = g_read_failures != written_failures ||
                          g_box_timeouts != written_timeouts ||
                          g_box_dead != written_dead;
        const bool summary = g_requests != written_requests &&
                             armTicksToNs(now - last_write) >= 30000000000ull;
        if (!news && !summary) continue;
        written_failures = g_read_failures, written_timeouts = g_box_timeouts;
        written_dead = g_box_dead, written_requests = g_requests;
        last_write = now;
        static char text[1536];
        const int head = std::snprintf(text, sizeof(text),
            "(nx2 fork, experimental) the USB drive, %lu s after HEN first served it\n",
            g_serve_tick ? armTicksToNs(now - g_serve_tick) / 1000000000 : 0);
        if (head <= 0) continue;
        describe(text + head, sizeof(text) - head - 1);
        size_t length = std::strlen(text);
        text[length++] = '\n';
        SdWriter writer;
        if (R_SUCCEEDED(writer.begin(g_fs_root, "/kaihen/layeredfs/usb-status.txt", length)) &&
            R_SUCCEEDED(writer.write(text, length)))
            writer.finish();
    }
}

} // namespace

namespace {

/// One line added to /kaihen/layeredfs/usb-step.txt (begun anew with first),
/// written and closed before the step it names is taken. Only from the
/// thread that prepares a game's start, never the serving one.
void step(const char* text, bool first = false) {
    if (g_fs_root == INVALID_HANDLE) return;
    char line[160];
    int length = std::snprintf(line, sizeof(line), "%s\n", text);
    if (length <= 0) return;
    if (length >= static_cast<int>(sizeof(line))) {  // cut short: end the line
        length = sizeof(line) - 1;
        line[length - 1] = '\n';
    }
    SdAppendFile file;
    if (R_SUCCEEDED(file.open(g_fs_root, "/kaihen/layeredfs/usb-step.txt", first)) &&
        R_SUCCEEDED(file.write(line, static_cast<size_t>(length))))
        file.flush();
    file.close();
}

} // namespace

bool isUsbPath(const char* path) {
    return path && path[0] == 'u' && path[1] == 's' && path[2] == 'b' &&
           path[3] == ':';
}

Result open(const char* path, u32 urb_size, u32 urbs, u64* size) {
    if (!isUsbPath(path) || !size) return Failed;
    step("1 opening the drive (usb:hs, its partition)", true);
    lock();
    g_net = false;
    Result rc = Failed;
    if (mount(urb_size, urbs)) {
        step("2 the drive is mounted; opening the image");
        if (g_file && std::strcmp(g_file_path, path) == 0) {
            rc = 0;
        } else {
            if (g_file) usbms_image_close(g_file);
            // one file, or a folder of parts 00, 01, ... as on the SD card
            g_file = usbms_image_open(path + 4, &g_file_size);
            if (g_file) {
                std::snprintf(g_file_path, sizeof(g_file_path), "%s", path);
                rc = 0;
            } else {
                g_file_path[0] = 0;
                note("usb image: %s: %s", path, usbms_error());
            }
        }
    }
    if (R_SUCCEEDED(rc)) *size = g_file_size;
    mutexUnlock(&g_lock);
    step(R_SUCCEEDED(rc) ? "3 the image is open" : "3 the image could not be opened");
    return rc;
}

Result openNet(const char* path, u32 address, u16 port, u64* size) {
    if (!isUsbPath(path) || !size) return Failed;
    step("1 connecting to the PC (the sockets service, then the image)", true);
    lock();
    Result rc = Failed;
    u64 file_size = 0;
    NetClient::setTransport(NetSocket::transport());
    if (!address) {
        note("net image: nx2.ini has no net_host (the PC's address)");
    } else if (NetClient::open(address, port, path + 4, &file_size, 5000)) {
        g_net = true;
        g_net_address = address, g_net_port = port;
        std::snprintf(g_net_path, sizeof(g_net_path), "%s", path + 4);
        note("net image: %s of %lu MiB on %u.%u.%u.%u:%u", g_net_path, file_size >> 20,
             address >> 24, address >> 16 & 0xff, address >> 8 & 0xff, address & 0xff, port);
        rc = 0;
    } else {
        char sockets[200];
        NetSocket::describe(sockets, sizeof(sockets));
        note("net image: %s on %u.%u.%u.%u:%u: %s (%s)", path + 4, address >> 24,
             address >> 16 & 0xff, address >> 8 & 0xff, address & 0xff, port,
             NetClient::error(), sockets);
    }
    if (R_SUCCEEDED(rc)) *size = file_size;
    mutexUnlock(&g_lock);
    step(R_SUCCEEDED(rc) ? "3 the image is open on the PC"
                         : "3 the image could not be opened on the PC");
    return rc;
}

Result read(u64 offset, void* output, size_t size) {
    // (under the lock: release() may close the image and the drive)
    lock();
    if (g_net) {
        const bool was_read = NetClient::read(offset, output, size, NetReadWaitMs);
        if (!was_read) {
            g_read_failures++;
            std::snprintf(g_fail_text, sizeof(g_fail_text), "%s", NetClient::error());
            g_fail_offset = offset, g_fail_size = size, g_fail_tick = armGetSystemTick();
        }
        mutexUnlock(&g_lock);
        return was_read ? 0 : Failed;
    }
    UsbmsImage* file = g_file;
    Result rc = !file ? NotReady
                : usbms_image_read(file, offset, output, size) ? Failed : 0;
    if (rc == Failed) {
        // A drive that failed a transfer takes no more: close it, open it
        // again (in the form known to work, 4 KiB x 4), and read once more.
        g_read_failures++;
        std::snprintf(g_fail_text, sizeof(g_fail_text), "%s", usbms_error());
        g_fail_offset = offset, g_fail_size = size, g_fail_tick = armGetSystemTick();
        char path[sizeof(g_file_path)];
        std::memcpy(path, g_file_path, sizeof(path));
        usbms_image_close(g_file);
        g_file = nullptr, g_file_path[0] = 0;
        if (g_opened) usbms_close();
        g_opened = g_mounted = g_broken = false;
        g_recoveries++;
        u64 file_size = 0;
        if (mount(0x1000, 4) &&
            (g_file = usbms_image_open(path + 4, &file_size)) != nullptr) {
            std::memcpy(g_file_path, path, sizeof(g_file_path));
            g_file_size = file_size;
            if (!usbms_image_read(g_file, offset, output, size)) {
                rc = 0;
                g_recovered++;
            } else {
                std::snprintf(g_fail_text, sizeof(g_fail_text),
                              "%s, and again after reopening the drive", usbms_error());
            }
        } else {
            std::snprintf(g_fail_text, sizeof(g_fail_text),
                          "reopening the drive failed: %s", usbms_error());
        }
    }
    mutexUnlock(&g_lock);
    return rc;
}

void release() {
    lock();
    const bool had = g_opened;
    if (g_file) usbms_image_close(g_file);
    g_file = nullptr, g_file_path[0] = 0, g_file_size = 0;
    if (g_opened) usbms_close();
    g_opened = g_mounted = g_broken = false;
    if (had) {
        // (the note only: this runs on an SM proxy thread, which writes no file)
        std::snprintf(g_notes[g_note_count++ % 3], sizeof(g_notes[0]),
                      "usb image: drive let go (a homebrew program asked for usb:hs)");
    }
    mutexUnlock(&g_lock);
}

Result serve(Service* ro, Handle fs_process, u64 source, u64 mailbox) {
    if (g_serving) return mailbox == g_mailbox ? 0 : Failed;
    if (!ro || fs_process == INVALID_HANDLE || !source || !mailbox) return Failed;
    g_ro = ro, g_fs_process = fs_process, g_mailbox = mailbox;
    static MemoryInfo info;
    unsigned stage = 1;
    Result rc = 0;
    if (!g_mapped) {
        // The pages become data at mailbox, an address that was free: FS
        // (the resident) and RO both reach them there. Nothing has used
        // them (views stop before them), and the resident reads the mailbox
        // only for a USB view, which is published after this succeeds.
        step("4 mapping the mailbox's pages as data at a free FS address (RO)");
        rc = ouncehenMapFsData(ro, fs_process, source, mailbox,
                               LayeredFs::UsbReserveSize);
        if (R_SUCCEEDED(rc)) {
            g_mapped = true;  // never mapped a second time, whatever follows
            info = {};
            rc = ouncehenQueryFsMemory(ro, fs_process, mailbox, &info);
            if (R_SUCCEEDED(rc) &&
                (info.type != MemType_ModuleCodeMutable || info.perm != Perm_Rw ||
                 info.attr || info.addr != mailbox ||
                 info.size != LayeredFs::UsbReserveSize))
                rc = Failed;
        }
    }
    // A fresh mailbox: free, no request; done and request start at one
    // because RO publishes done by compare-and-swap of a non-zero word.
    alignas(0x1000) static UsbMailbox box;
    alignas(0x1000) static u64 magic;
    box = {};
    box.request = box.done = 1;
    if (R_SUCCEEDED(rc)) {
        stage = 2;
        step("5 writing the empty mailbox");
        rc = writeHeap(mailbox, &box, sizeof(box));
    }
    if (R_SUCCEEDED(rc)) {
        stage = 3;
        step("6 writing the mailbox's mark");
        magic = LayeredFs::UsbMailboxMagic;
        rc = writeHeap(mailbox + offsetof(UsbMailbox, magic), &magic, sizeof(magic));
    }
    if (R_SUCCEEDED(rc)) {
        // read back through RO: what the serving thread will do all the time
        stage = 4;
        step("7 reading the mailbox back");
        static UsbMailbox seen;
        seen = {};
        rc = readHeap(&seen, mailbox, sizeof(seen));
        if (R_SUCCEEDED(rc) &&
            (seen.magic != LayeredFs::UsbMailboxMagic || seen.request != 1 || seen.done != 1))
            rc = Failed;
    }
    if (R_SUCCEEDED(rc)) {
        stage = 5;
        step("8 making the serving thread");
        rc = threadCreate(&g_thread, serverMain, nullptr, g_stack, sizeof(g_stack),
                          0x2b, -2);
    }
    if (R_SUCCEEDED(rc)) {
        stage = 6;
        step("9 starting the serving thread");
        g_server_thread = &g_thread;
        rc = threadStart(&g_thread);
    }
    if (R_FAILED(rc)) {
        // what FS's memory map says of both addresses: asked of RO, as
        // everything about FS is (HEN may not ask the kernel itself: the
        // console stops with 2168-0008, a system call not allowed)
        step("10 the mailbox failed; asking RO about FS's memory there");
        info = {};
        const Result query = ouncehenQueryFsMemory(ro, fs_process, mailbox, &info);
        static MemoryInfo heap;
        heap = {};
        const Result heap_query = ouncehenQueryFsMemory(ro, fs_process, source, &heap);
        note("usb image: the mailbox at 0x%lx (pages 0x%lx) failed in stage %u (1 map, 2, 3 write, "
             "4 read, 5, 6 thread): 0x%x; there: 0x%x type %u perm %u attr %u, 0x%lx+0x%lx; "
             "pages: 0x%x type %u perm %u attr %u, 0x%lx+0x%lx",
             mailbox, source, stage, rc, query, info.type, info.perm, info.attr, info.addr, info.size,
             heap_query, heap.type, heap.perm, heap.attr, heap.addr, heap.size);
        char line[159];
        std::snprintf(line, sizeof(line),
                      "11 failed in stage %u: 0x%x (there 0x%x: type %u perm %u attr %u size 0x%lx; "
                      "pages 0x%x: type %u perm %u attr %u)",
                      stage, rc, query, info.type, info.perm, info.attr, info.size,
                      heap_query, heap.type, heap.perm, heap.attr);
        step(line);
    } else {
        note("usb image: serving FS's mailbox at 0x%lx (pages 0x%lx)", mailbox, source);
        step("10 the mailbox is served");
    }
    if (R_SUCCEEDED(rc)) g_serving = true;
    if (R_SUCCEEDED(rc)) {
        g_serve_tick = armGetSystemTick();
        if (R_SUCCEEDED(threadCreate(&g_report_thread, reportMain, nullptr, g_report_stack,
                                     sizeof(g_report_stack), 0x2c, -2)))
            threadStart(&g_report_thread);
    }
    return rc;
}

void describe(char* output, size_t size) {
    if (!size) return;
    size_t length = 0;
    if (g_net) {
        const NetClient::Counters& net = NetClient::counters();
        const u64 busy_ms = armTicksToNs(g_busy_ticks) / 1000000;
        char sockets[200];
        NetSocket::describe(sockets, sizeof(sockets));
        length = std::snprintf(output, size,
            "PC: %s on %u.%u.%u.%u:%u, %lu requests, %lu failed, %lu MiB in %lu ms "
            "(%lu MiB/s)\nPC reads: slowest %lu ms; %lu ms in the network, %lu ms writing "
            "through RO; connected %lu times, %lu lost under a read, %lu reads failed; "
            "FS: %lu timed out%s\nPC %s",
            g_net_path, g_net_address >> 24, g_net_address >> 16 & 0xff,
            g_net_address >> 8 & 0xff, g_net_address & 0xff, g_net_port, g_requests,
            g_failures, g_served_bytes >> 20, busy_ms,
            busy_ms ? (g_served_bytes >> 20) * 1000 / busy_ms : 0,
            armTicksToNs(g_worst_ticks) / 1000000, armTicksToNs(g_drive_ticks) / 1000000,
            armTicksToNs(g_ro_ticks) / 1000000, net.connects, net.reconnects, net.failures,
            g_box_timeouts, g_box_dead ? ", reads no more" : "", sockets);
        if (length > size) length = size;
    } else if (!g_mounted) {
        length = std::snprintf(output, size, "USB: %s",
                               g_broken ? usbms_error() : "not used");
    } else {
        const UsbmsInfo* info = usbms_info();
        const u64 busy_ms = armTicksToNs(g_busy_ticks) / 1000000;
        length = std::snprintf(output, size,
            "USB: %s, drive %04x:%04x speed %u, %lu requests, %lu failed, "
            "%lu MiB in %lu ms (%lu MiB/s)", g_file_path, info->vid, info->pid,
            info->speed, g_requests, g_failures, g_served_bytes >> 20, busy_ms,
            busy_ms ? (g_served_bytes >> 20) * 1000 / busy_ms : 0);
    }
    if (!g_net && length < size)
        length += std::snprintf(output + length, size - length,
            "\nUSB reads: of %u x %u bytes, slowest %lu ms; %lu failed in the drive, "
            "%lu reopened, %lu read on the second try; FS: %lu timed out%s",
            g_mounted ? usbms_info()->urbs : g_urbs,
            g_mounted ? usbms_info()->urb_size : g_urb,
            armTicksToNs(g_worst_ticks) / 1000000, g_read_failures, g_recoveries,
            g_recovered, g_box_timeouts, g_box_dead ? ", reads no more" : "");
    if (!g_net && length < size)
        length += std::snprintf(output + length, size - length,
            "\nUSB time: %lu ms in the drive (%lu commands, %lu MiB read from it), "
            "%lu ms writing through RO",
            armTicksToNs(g_drive_ticks) / 1000000,
            g_mounted ? usbms_info()->commands : 0,
            g_mounted ? usbms_info()->bytes_read >> 20 : 0,
            armTicksToNs(g_ro_ticks) / 1000000);
    if (g_read_failures && length < size)
        length += std::snprintf(output + length, size - length,
            "\nUSB last failure: %lu s after the start, 0x%lx bytes at 0x%lx: %s",
            g_serve_tick && g_fail_tick > g_serve_tick
                ? armTicksToNs(g_fail_tick - g_serve_tick) / 1000000000 : 0,
            g_fail_size, g_fail_offset, g_fail_text);
    // the last messages, oldest first
    const unsigned first = g_note_count > 3 ? g_note_count - 3 : 0;
    for (unsigned i = first; i < g_note_count && length < size; i++)
        length += std::snprintf(output + length, size - length, "\nUSB note: %s",
                                g_notes[i % 3]);
}

} // namespace UsbImage
