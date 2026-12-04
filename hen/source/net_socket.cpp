// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) net_socket.hpp
#include "net_socket.hpp"

#include <cstdio>
#include <initializer_list>

#include "sm_proxy.hpp"

namespace NetSocket {
namespace {

// The sockets service's commands and the values it takes, as libounce's
// bsd.c and its headers have them.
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
constexpr s32 SoSndTimeo = 0x1005;
constexpr s32 SoRcvTimeo = 0x1006;
constexpr s64 TimeoutSeconds = 4;

struct LibraryConfig {
    u32 version;
    u32 tcp_tx_size, tcp_rx_size, tcp_tx_max_size, tcp_rx_max_size;
    u32 udp_tx_size, udp_rx_size;
    u32 sb_efficiency;
};
/// What a homebrew program registers with on a Switch 2 (libounce's
/// defaults), which the probe used: 2256 KiB of transfer memory. HEN's heap
/// is small, so the same with half the buffers for a socket is tried first
/// (1128 KiB), and this when the service refuses that.
constexpr LibraryConfig ProvenConfig = {9, 0x8000, 0x10000, 0x40000, 0x40000, 0x2400, 0xa500, 4};
constexpr u32 LeanEfficiency = 2;

constexpr size_t transferSize(const LibraryConfig& config) {
    return ((size_t{config.tcp_tx_max_size} + config.tcp_rx_max_size + config.udp_tx_size +
             config.udp_rx_size + 0xfff) & ~size_t{0xfff}) * config.sb_efficiency;
}

struct SocketAddress {
    u8 length, family;
    u16 port;      // big endian
    u32 address;   // big endian
    u8 zero[8];
};
static_assert(sizeof(SocketAddress) == 16);

/// The service's answer to every call.
struct Answer {
    s32 value, error;
};

SmProxy* g_proxy = nullptr;
Service g_bsd, g_monitor;
TransferMemory g_memory;
bool g_registered = false;
u32 g_efficiency = 0;      // what it registered with
Result g_register_result = 0;
unsigned g_register_stage = 0;   // 1, 2 sessions; 3 memory; 4 RegisterClient; 5 StartMonitoring
bool g_memory_kept = false;      // a failed registration's memory did not come back
Result g_result = 0;       // of the last call
s32 g_error = 0;           // its errno
s32 g_connect_error = 0;   // of the last Connect that failed
Result g_connect_result = 0;

/// One call of the service: its value, or -1 with g_result and g_error
/// saying why.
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

/// Both sessions closed and the memory back in the heap, after a
/// registration that failed. The service lets the memory go some time
/// after its sessions close; until then HEN may not touch it, so memory
/// that does not come back is left alone.
void unregister(bool monitor_open, bool memory_made) {
    if (monitor_open) serviceClose(&g_monitor);
    serviceClose(&g_bsd);
    if (!memory_made) return;
    tmemCloseHandle(&g_memory);
    bool back = false;
    for (unsigned tries = 0; tries < 30 && !back; tries++) {
        MemoryInfo info = {};
        u32 page_info = 0;
        if (R_SUCCEEDED(svcQueryMemory(&info, &page_info,
                                       reinterpret_cast<u64>(g_memory.src_addr))))
            back = (info.perm & Perm_Rw) == Perm_Rw;
        if (!back) svcSleepThread(100000000ull);
    }
    if (back) tmemClose(&g_memory);
    else g_memory_kept = true;
}

bool registerWith(const LibraryConfig& config) {
    Handle handle = INVALID_HANDLE;
    g_register_stage = 1;
    g_register_result = g_proxy->openService("bsd:u", &handle);
    if (R_FAILED(g_register_result)) return false;
    serviceCreate(&g_bsd, handle);

    g_register_stage = 2;
    handle = INVALID_HANDLE;
    g_register_result = g_proxy->openService("bsd:u", &handle);
    if (R_FAILED(g_register_result)) {
        unregister(false, false);
        return false;
    }
    serviceCreate(&g_monitor, handle);

    g_register_stage = 3;
    g_memory = {};
    g_register_result = tmemCreate(&g_memory, transferSize(config), Perm_None);
    if (R_FAILED(g_register_result)) {
        unregister(true, false);
        return false;
    }

    g_register_stage = 4;
    const struct {
        LibraryConfig config;
        u64 pid_placeholder;
        u64 transfer_size;
    } registration = {config, 0, g_memory.size};
    u64 pid = 0;
    g_register_result = serviceDispatchInOut(&g_bsd, CommandRegisterClient, registration, pid,
        .in_send_pid = true,
        .in_num_handles = 1,
        .in_handles = { g_memory.handle },
    );
    if (R_SUCCEEDED(g_register_result)) {
        g_register_stage = 5;
        g_register_result = serviceDispatchIn(&g_monitor, CommandStartMonitoring, pid,
            .in_send_pid = true,
        );
    }
    if (R_FAILED(g_register_result)) {
        unregister(true, true);
        return false;
    }
    g_efficiency = config.sb_efficiency;
    return true;
}

bool ensureRegistered() {
    if (g_registered) return true;
    if (!g_proxy || g_memory_kept) return false;
    LibraryConfig lean = ProvenConfig;
    lean.sb_efficiency = LeanEfficiency;
    g_registered = registerWith(lean) || (!g_memory_kept && registerWith(ProvenConfig));
    return g_registered;
}

void closeSocket(int fd) {
    const s32 in = fd;
    call(CommandClose, &in, sizeof(in));
}

int connectTo(std::uint32_t address, std::uint16_t port) {
    if (!ensureRegistered()) return -1;
    const struct {
        s32 domain, type, protocol;
    } in = {AfInet, SockStream, 0};
    const s32 fd = call(CommandSocket, &in, sizeof(in));
    if (fd < 0) {
        g_connect_result = g_result, g_connect_error = g_error;
        return -1;
    }
    // A receive or a send that waits longer than this fails, so that a PC
    // that went away is noticed. (Not fatal when the service refuses.)
    const struct {
        s64 seconds, microseconds;
    } timeout = {TimeoutSeconds, 0};
    for (const s32 name : {SoRcvTimeo, SoSndTimeo}) {
        const struct {
            s32 fd, level, name;
        } option = {fd, SolSocket, name};
        call(CommandSetSockOpt, &option, sizeof(option),
             SfBufferAttr_HipcAutoSelect | SfBufferAttr_In, &timeout, sizeof(timeout));
    }
    SocketAddress to = {};
    to.length = sizeof(to);
    to.family = static_cast<u8>(AfInet);
    to.port = __builtin_bswap16(port);
    to.address = __builtin_bswap32(address);
    const int answer = call(CommandConnect, &fd, sizeof(fd),
                            SfBufferAttr_HipcAutoSelect | SfBufferAttr_In, &to, sizeof(to));
    if (answer != 0) {
        g_connect_result = g_result, g_connect_error = g_error;
        closeSocket(fd);
        return -1;
    }
    return fd;
}

int sendBytes(int fd, const void* bytes, std::size_t size) {
    const struct {
        s32 fd, flags;
    } in = {fd, 0};
    return call(CommandSend, &in, sizeof(in), SfBufferAttr_HipcAutoSelect | SfBufferAttr_In,
                bytes, size);
}

int receiveBytes(int fd, void* bytes, std::size_t size) {
    const struct {
        s32 fd, flags;
    } in = {fd, 0};
    return call(CommandRecv, &in, sizeof(in), SfBufferAttr_HipcAutoSelect | SfBufferAttr_Out,
                bytes, size);
}

void sleepFor(unsigned milliseconds) {
    svcSleepThread(u64{milliseconds} * 1000000);
}

std::uint64_t now() {
    return armTicksToNs(armGetSystemTick()) / 1000000;
}

constexpr NetClient::Transport Sockets = {connectTo, sendBytes, receiveBytes, closeSocket,
                                          sleepFor, now};

} // namespace

void setSmProxy(SmProxy* proxy) { g_proxy = proxy; }

const NetClient::Transport* transport() { return &Sockets; }

void describe(char* output, size_t size) {
    if (!size) return;
    int length;
    if (g_registered)
        length = std::snprintf(output, size, "sockets: registered (%lu KiB of HEN's heap)",
                               transferSize(ProvenConfig) / ProvenConfig.sb_efficiency *
                                   g_efficiency >> 10);
    else if (!g_register_stage)
        length = std::snprintf(output, size, "sockets: not used");
    else
        length = std::snprintf(output, size,
            "sockets: not registered, 0x%x at stage %u (1, 2 bsd:u; 3 memory; 4 RegisterClient; "
            "5 StartMonitoring)%s", g_register_result, g_register_stage,
            g_memory_kept ? "; its memory did not come back, so it is not tried again" : "");
    if (length > 0 && static_cast<size_t>(length) < size && (g_connect_result || g_connect_error))
        std::snprintf(output + length, size - length,
                      "; the last connection that failed: result 0x%x, errno %d",
                      g_connect_result, g_connect_error);
}

} // namespace NetSocket
