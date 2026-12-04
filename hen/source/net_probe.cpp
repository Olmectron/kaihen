// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) net_probe.hpp
#include "net_probe.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../../common/sd_writer.hpp"
#include "log.hpp"
#include "sm_proxy.hpp"

namespace NetProbe {
namespace {

constexpr char TriggerPath[] = "/kaihen/config/net-probe.txt";
constexpr char ReportPath[] = "/kaihen/net-probe-result.txt";

// The sockets service's commands and the values it takes, as libounce's
// bsd.c and its headers have them: the requests below are the ones a
// homebrew program's socket(), connect(), send(), recv() and close() send.
constexpr u32 CommandRegisterClient = 0;
constexpr u32 CommandStartMonitoring = 1;
constexpr u32 CommandSocket = 2;
constexpr u32 CommandRecv = 8;
constexpr u32 CommandSend = 10;
constexpr u32 CommandConnect = 14;
constexpr u32 CommandSetSockOpt = 21;
constexpr u32 CommandClose = 26;
constexpr s32 AfInet = 2;
constexpr s32 SockStream = 1;
constexpr s32 SolSocket = 0xffff;
constexpr s32 SoRcvTimeo = 0x1006;

/// What a homebrew program registers with (libounce's socketInitialize and
/// its default configuration, on a Switch 2).
struct LibraryConfig {
    u32 version;
    u32 tcp_tx_size, tcp_rx_size, tcp_tx_max_size, tcp_rx_max_size;
    u32 udp_tx_size, udp_rx_size;
    u32 sb_efficiency;
};
constexpr LibraryConfig Config = {9, 0x8000, 0x10000, 0x40000, 0x40000, 0x2400, 0xa500, 4};
constexpr size_t TransferSize =
    ((size_t{Config.tcp_tx_max_size} + Config.tcp_rx_max_size + Config.udp_tx_size +
      Config.udp_rx_size + 0xfff) & ~size_t{0xfff}) * Config.sb_efficiency;

struct SocketAddress {
    u8 length, family;
    u16 port;      // big endian
    u32 address;   // big endian
    u8 zero[8];
};
static_assert(sizeof(SocketAddress) == 16);

/// What the probe asks the PC for: size bytes of the pattern from offset on.
struct Request {
    char magic[4];
    u32 size;
    u64 offset;
};
static_assert(sizeof(Request) == 16);

/// The sockets service's answer to every call.
struct Answer {
    s32 value, error;
};

/// The most asked for in one Recv: a read of a title's image is cut into
/// pieces of this size.
constexpr size_t PieceSize = 0x40000;

SmProxy* g_proxy = nullptr;
Handle g_fs_root = INVALID_HANDLE;
bool g_started = false;
Thread g_thread;
alignas(0x1000) u8 g_stack[0x8000];
u32 g_address = 0;      // host order
u16 g_port = 0;
u32 g_megabytes = 64;

Service g_bsd, g_monitor;
Result g_result = 0;    // of the last call
s32 g_error = 0;        // its errno
bool g_first_line = true;
u64 g_call_ticks = 0;   // spent in Send and Recv

/// One line added to the report, written and closed before the step it
/// names is taken.
__attribute__((format(printf, 1, 2))) void say(const char* format, ...) {
    char line[320];
    va_list args;
    va_start(args, format);
    int length = std::vsnprintf(line, sizeof(line) - 1, format, args);
    va_end(args);
    if (length <= 0) return;
    if (length > static_cast<int>(sizeof(line)) - 2) length = sizeof(line) - 2;
    line[length] = 0;
    hen::logWrite("net probe: %s", line);
    line[length++] = '\n';
    SdAppendFile file;
    if (R_SUCCEEDED(file.open(g_fs_root, ReportPath, g_first_line)) &&
        R_SUCCEEDED(file.write(line, static_cast<size_t>(length))))
        file.flush();
    file.close();
    g_first_line = false;
}

/// One call of the sockets service: its value, or -1 with g_result and
/// g_error saying why.
int call(u32 command, const void* in, size_t in_size, u32 attr = 0,
         const void* buffer = nullptr, size_t size = 0) {
    Answer out = {-1, 0};
    SfDispatchParams params = {};
    params.buffer_attrs.attr0 = attr;
    params.buffers[0] = {buffer, size};
    g_result = serviceDispatchImpl(&g_bsd, command, in, static_cast<u32>(in_size), &out,
                                   sizeof(out), params);
    g_error = R_FAILED(g_result) ? 0 : out.error;
    return R_FAILED(g_result) ? -1 : out.value;
}

void closeSocket(s32 fd) {
    call(CommandClose, &fd, sizeof(fd));
}

u8 patternByte(u64 offset) {
    const u32 index = static_cast<u32>(offset & 0xfffff);
    return static_cast<u8>((index * 0x9e3779b1u) >> 24);
}

u64 milliseconds(u64 ticks) {
    return armTicksToNs(ticks) / 1000000;
}

/// A socket connected to the PC, or -1. The console's network may not be up
/// yet, so a refused or unreachable PC is tried again for three minutes.
s32 connectToPc() {
    const u64 start = armGetSystemTick();
    for (unsigned attempt = 1;; attempt++) {
        const struct {
            s32 domain, type, protocol;
        } in = {AfInet, SockStream, 0};
        const s32 fd = call(CommandSocket, &in, sizeof(in));
        if (fd < 0) {
            say("7 Socket failed: result 0x%x, errno %d", g_result, g_error);
            return -1;
        }
        if (attempt == 1)
            say("7 Socket answered %d; 8 Connect (it waits until the PC answers or the "
                "system gives up)", fd);
        SocketAddress address = {};
        address.length = sizeof(address);
        address.family = static_cast<u8>(AfInet);
        address.port = __builtin_bswap16(g_port);
        address.address = __builtin_bswap32(g_address);
        const int answer = call(CommandConnect, &fd, sizeof(fd),
                                SfBufferAttr_HipcAutoSelect | SfBufferAttr_In, &address,
                                sizeof(address));
        const Result result = g_result;
        const s32 error = g_error;
        const u64 waited = armTicksToNs(armGetSystemTick() - start) / 1000000000;
        if (R_SUCCEEDED(result) && answer == 0) {
            say("8 connected at try %u, %lu s after the first", attempt, waited);
            return fd;
        }
        closeSocket(fd);
        if (R_FAILED(result) || waited >= 180) {
            say("8 Connect failed at try %u, %lu s after the first: result 0x%x, errno %d",
                attempt, waited, result, error);
            return -1;
        }
        if (attempt == 1 || attempt % 10 == 0)
            say("8 try %u: errno %d; trying again every 3 s, for 3 minutes", attempt, error);
        svcSleepThread(3000000000ull);
    }
}

/// requests requests of size bytes each, every answer read whole and
/// checked against the pattern. One line of the report.
bool runPhase(s32 fd, u8* buffer, const char* name, u32 requests, u64 size) {
    const struct {
        s32 fd, flags;
    } in = {fd, 0};
    u64 calls = 0, wrong = 0, worst = 0, total = 0;
    const u64 calls_start = g_call_ticks;
    for (u32 index = 0; index < requests; index++) {
        const u64 offset = (u64{index} * 0x61000 + 0x123) & 0x3fffffff;
        const Request request = {{'N', 'X', 'P', '1'}, static_cast<u32>(size), offset};
        const u64 request_start = g_call_ticks;
        u64 tick = armGetSystemTick();
        const int sent = call(CommandSend, &in, sizeof(in),
                              SfBufferAttr_HipcAutoSelect | SfBufferAttr_In, &request,
                              sizeof(request));
        g_call_ticks += armGetSystemTick() - tick;
        if (sent != static_cast<int>(sizeof(request))) {
            say("%s: Send failed at request %u: it answered %d, result 0x%x, errno %d", name,
                index, sent, g_result, g_error);
            return false;
        }
        u64 done = 0;
        while (done < size) {
            const size_t want = size - done < PieceSize ? size - done : PieceSize;
            tick = armGetSystemTick();
            const int got = call(CommandRecv, &in, sizeof(in),
                                 SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out, buffer, want);
            g_call_ticks += armGetSystemTick() - tick;
            calls++;
            if (got <= 0 || static_cast<size_t>(got) > want) {
                say("%s: Recv failed at request %u, %lu of %lu bytes in: it answered %d, "
                    "result 0x%x, errno %d", name, index, done, size, got, g_result, g_error);
                return false;
            }
            for (int at = 0; at < got; at++)
                wrong += buffer[at] != patternByte(offset + done + static_cast<u64>(at));
            done += static_cast<u64>(got);
        }
        total += size;
        const u64 took = g_call_ticks - request_start;
        if (took > worst) worst = took;
    }
    const u64 ms = milliseconds(g_call_ticks - calls_start);
    const u64 rate = ms ? total * 10000 / 1048576 / ms : 0;   // tenths of MiB/s
    say("%s: %u x %lu bytes (%lu KiB): %lu ms in Send and Recv, %lu Recv calls, "
        "%lu.%lu MiB/s, slowest request %lu ms; %lu bytes wrong",
        name, requests, size, total >> 10, ms, calls, rate / 10, rate % 10,
        milliseconds(worst), wrong);
    return true;
}

void exchange(s32 fd) {
    const struct {
        s64 seconds, microseconds;
    } timeout = {15, 0};
    const struct {
        s32 fd, level, name;
    } option = {fd, SolSocket, SoRcvTimeo};
    say("9 SetSockOpt: a Recv gives up after 15 s");
    const int set = call(CommandSetSockOpt, &option, sizeof(option),
                         SfBufferAttr_HipcAutoSelect | SfBufferAttr_In, &timeout,
                         sizeof(timeout));
    if (set != 0)
        say("9 SetSockOpt answered %d: result 0x%x, errno %d (going on without it)", set,
            g_result, g_error);

    u8* const buffer = static_cast<u8*>(std::aligned_alloc(0x1000, PieceSize));
    if (!buffer) {
        say("10 no memory for the %lu KiB to read into", PieceSize >> 10);
        return;
    }
    say("10 reading: %u MiB in one answer, then answers of 256 KiB, 64 KiB and 4 KiB",
        g_megabytes);
    if (runPhase(fd, buffer, "A one long answer", 1, u64{g_megabytes} << 20) &&
        runPhase(fd, buffer, "B answers of 256 KiB", 128, 0x40000) &&
        runPhase(fd, buffer, "C answers of 64 KiB", 256, 0x10000))
        runPhase(fd, buffer, "D answers of 4 KiB", 256, 0x1000);
    std::free(buffer);
}

void probeMain(void*) {
    say("(nx2 fork, experimental) network probe: to %u.%u.%u.%u port %u, %u MiB; HEN's "
        "system version value is 0x%x",
        g_address >> 24, g_address >> 16 & 0xff, g_address >> 8 & 0xff, g_address & 0xff,
        g_port, g_megabytes, hosversionGet());
    say("1 waiting 20 s for the console to settle");
    svcSleepThread(20000000000ull);

    say("2 opening bsd:u (through FS's SM session)");
    Handle handle = INVALID_HANDLE;
    Result rc = g_proxy->openService("bsd:u", &handle);
    if (R_FAILED(rc)) {
        say("2 failed: 0x%x. Nothing was changed.", rc);
        return;
    }
    serviceCreate(&g_bsd, handle);

    say("3 opening bsd:u once more (the session that is monitored)");
    handle = INVALID_HANDLE;
    rc = g_proxy->openService("bsd:u", &handle);
    if (R_FAILED(rc)) {
        say("3 failed: 0x%x", rc);
        serviceClose(&g_bsd);
        return;
    }
    serviceCreate(&g_monitor, handle);

    say("4 making the transfer memory (%lu KiB of HEN's heap)", TransferSize >> 10);
    TransferMemory memory = {};
    rc = tmemCreate(&memory, TransferSize, Perm_None);
    if (R_FAILED(rc)) {
        say("4 failed: 0x%x", rc);
        serviceClose(&g_monitor);
        serviceClose(&g_bsd);
        return;
    }

    say("5 RegisterClient (library version %u)", Config.version);
    const struct {
        LibraryConfig config;
        u64 pid_placeholder;
        u64 transfer_size;
    } registration = {Config, 0, memory.size};
    u64 pid = 0;
    rc = serviceDispatchInOut(&g_bsd, CommandRegisterClient, registration, pid,
        .in_send_pid = true,
        .in_num_handles = 1,
        .in_handles = { memory.handle },
    );
    if (R_FAILED(rc)) {
        say("5 failed: 0x%x", rc);
    } else {
        say("5 registered: the service knows HEN as process %lu; 6 StartMonitoring", pid);
        rc = serviceDispatchIn(&g_monitor, CommandStartMonitoring, pid,
            .in_send_pid = true,
        );
        if (R_FAILED(rc)) say("6 failed: 0x%x", rc);
    }

    if (R_SUCCEEDED(rc)) {
        const s32 fd = connectToPc();
        if (fd >= 0) {
            exchange(fd);
            say("11 closing the socket");
            closeSocket(fd);
        }
    }

    say("12 closing both sessions");
    serviceClose(&g_monitor);
    serviceClose(&g_bsd);
    // The service lets the memory go some time after its sessions close;
    // until then HEN may not touch it, so it is not given back to the heap.
    tmemCloseHandle(&memory);
    bool back = false;
    for (unsigned tries = 0; tries < 50 && !back; tries++) {
        MemoryInfo info = {};
        u32 page_info = 0;
        if (R_SUCCEEDED(svcQueryMemory(&info, &page_info, reinterpret_cast<u64>(memory.src_addr))))
            back = (info.perm & Perm_Rw) == Perm_Rw;
        if (!back) svcSleepThread(100000000ull);
    }
    if (back) {
        tmemClose(&memory);
        say("13 done: the transfer memory is back in HEN's heap");
    } else {
        say("13 done, but the transfer memory did not come back in 5 s: its %lu KiB stay "
            "unused until the console restarts", TransferSize >> 10);
    }
}

} // namespace

void start(SmProxy* proxy, Handle fs_root) {
    if (g_started || !proxy || fs_root == INVALID_HANDLE) return;
    g_started = true;

    char text[64] = {};
    {
        SdReader reader;
        u64 size = 0, length = 0;
        if (R_FAILED(reader.begin(fs_root, TriggerPath, &size))) return;   // the usual case
        const Result read = reader.read(text, sizeof(text) - 1, &length);
        reader.close();
        if (R_FAILED(read) || length >= sizeof(text)) return;
        text[length] = 0;
    }

    // The trigger goes first: whatever happens next, it happens once.
    FsFileSystem sd;
    if (R_FAILED(openSdCardFileSystem(fs_root, &sd))) return;
    Result rc = fsFsDeleteFile(&sd, TriggerPath);
    if (R_SUCCEEDED(rc)) rc = fsFsCommit(&sd);
    fsFsClose(&sd);
    if (R_FAILED(rc)) {
        hen::logWrite("net probe: not run, its trigger could not be removed (0x%x)", rc);
        return;
    }

    // "a.b.c.d port megabytes": numbers with anything but digits between.
    unsigned number[6] = {0, 0, 0, 0, 0, 64};
    int fields = 0;
    for (const char* at = text; *at && fields < 6;) {
        if (*at < '0' || *at > '9') {
            at++;
            continue;
        }
        unsigned value = 0;
        for (; *at >= '0' && *at <= '9'; at++)
            if (value < 100000) value = value * 10 + static_cast<unsigned>(*at - '0');
        number[fields++] = value;
    }
    const unsigned a = number[0], b = number[1], c = number[2], d = number[3];
    const unsigned port = number[4], megabytes = number[5];
    // A private address only: the probe never leaves the local network.
    const bool is_private = a == 10 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31);
    if (fields < 5 || a > 255 || b > 255 || c > 255 || d > 255 || !is_private || !port ||
        port > 65535 || !megabytes || megabytes > 1024) {
        hen::logWrite("net probe: not run, its trigger does not say \"address port "
                      "megabytes\" with a private address");
        return;
    }
    g_address = a << 24 | b << 16 | c << 8 | d;
    g_port = static_cast<u16>(port);
    g_megabytes = megabytes;
    g_proxy = proxy;
    g_fs_root = fs_root;

    if (R_FAILED(threadCreate(&g_thread, probeMain, nullptr, g_stack, sizeof(g_stack), 0x2C, -2)))
        return;
    if (R_FAILED(threadStart(&g_thread))) threadClose(&g_thread);
}

} // namespace NetProbe
