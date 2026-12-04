// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) net_client.hpp
#include "net_client.hpp"

#include <cstdio>
#include <cstring>

namespace NetClient {
namespace {

constexpr std::size_t PathCapacity = 0x301;
/// The most asked for in one Read request.
constexpr std::size_t MaxRead = 0x100000;

const Transport* g_transport = nullptr;
int g_socket = -1;
bool g_open = false;            // a file was opened: path, address and size hold
std::uint32_t g_address = 0;
std::uint16_t g_port = 0;
char g_path[PathCapacity] = {};
std::uint64_t g_size = 0;
Counters g_counters;
char g_error[128] = "";

void fail(const char* text) {
    std::snprintf(g_error, sizeof(g_error), "%s", text);
}

void drop() {
    if (g_socket >= 0) g_transport->close(g_socket);
    g_socket = -1;
}

bool sendAll(const void* bytes, std::size_t size) {
    const char* at = static_cast<const char*>(bytes);
    while (size) {
        const int sent = g_transport->send(g_socket, at, size);
        if (sent <= 0 || static_cast<std::size_t>(sent) > size) return false;
        at += sent, size -= static_cast<std::size_t>(sent);
    }
    return true;
}

bool receiveAll(void* bytes, std::size_t size) {
    char* at = static_cast<char*>(bytes);
    while (size) {
        const int got = g_transport->receive(g_socket, at, size);
        if (got <= 0 || static_cast<std::size_t>(got) > size) return false;
        at += got, size -= static_cast<std::size_t>(got);
    }
    return true;
}

enum class Outcome {
    Done,
    Broken,   // the connection: worth another try
    Refused,  // the PC said no: another try would hear the same
};

/// One request and its reply's head. The connection is dropped when it
/// breaks or answers something that is not the protocol.
Outcome exchange(std::uint32_t operation, std::uint64_t offset, std::uint32_t size,
                 const void* extra, std::size_t extra_size, Reply* reply) {
    const Request request = {{'N', 'X', 'N', '1'}, operation, offset, size, 0};
    if (!sendAll(&request, sizeof(request)) ||
        (extra_size && !sendAll(extra, extra_size)) ||
        !receiveAll(reply, sizeof(*reply))) {
        fail("the connection to the PC broke");
        drop();
        return Outcome::Broken;
    }
    if (std::memcmp(reply->magic, "NXN1", 4) != 0) {
        fail("the PC answered something else than the image server does");
        drop();
        return Outcome::Broken;
    }
    if (reply->status) {
        std::snprintf(g_error, sizeof(g_error), "the PC refused (%u)%s",
                      static_cast<unsigned>(reply->status),
                      reply->status == 2 ? ": no such file in the served folder" : "");
        return Outcome::Refused;
    }
    return Outcome::Done;
}

/// A connection with the file open on it, tried until deadline. With
/// known_size, the file must have that size (it was open before).
Outcome connectAndOpen(std::uint64_t deadline, const std::uint64_t* known_size) {
    for (;;) {
        drop();
        g_socket = g_transport->connect(g_address, g_port);
        if (g_socket >= 0) {
            g_counters.connects++;
            Reply reply = {};
            const Outcome outcome = exchange(OperationOpen, 0,
                                             static_cast<std::uint32_t>(std::strlen(g_path)),
                                             g_path, std::strlen(g_path), &reply);
            if (outcome == Outcome::Done) {
                if (known_size && reply.size != *known_size) {
                    fail("the file on the PC changed size while it was read");
                    drop();
                    return Outcome::Refused;
                }
                g_size = reply.size;
                return Outcome::Done;
            }
            if (outcome == Outcome::Refused) {
                drop();
                return outcome;
            }
        } else {
            fail("no connection to the PC (is it serving, on this network?)");
        }
        if (g_transport->now() >= deadline) return Outcome::Broken;
        g_transport->sleep(300);
    }
}

} // namespace

void setTransport(const Transport* transport) { g_transport = transport; }

bool open(std::uint32_t address, std::uint16_t port, const char* path,
          std::uint64_t* size, unsigned wait_ms) {
    if (!g_transport || !path || path[0] != '/' || !size ||
        std::strlen(path) >= sizeof(g_path)) {
        fail("not a path on the PC");
        return false;
    }
    close();
    g_address = address, g_port = port;
    std::memcpy(g_path, path, std::strlen(path) + 1);
    if (connectAndOpen(g_transport->now() + wait_ms, nullptr) != Outcome::Done) return false;
    g_open = true;
    *size = g_size;
    return true;
}

bool read(std::uint64_t offset, void* output, std::size_t size, unsigned wait_ms) {
    if (!g_transport || !g_open) {
        fail("no file is open on the PC");
        return false;
    }
    if (!size) return true;
    if (!output || size > MaxRead || offset > g_size || size > g_size - offset) {
        fail("a read outside the file");
        g_counters.failures++;
        return false;
    }
    const std::uint64_t deadline = g_transport->now() + wait_ms;
    bool lost = false;
    for (;;) {
        Outcome outcome = Outcome::Done;
        if (g_socket < 0) outcome = connectAndOpen(deadline, &g_size);
        if (outcome == Outcome::Done) {
            Reply reply = {};
            outcome = exchange(OperationRead, offset, static_cast<std::uint32_t>(size),
                               nullptr, 0, &reply);
            if (outcome == Outcome::Done) {
                if (reply.size != size) {
                    // the bytes that follow can't be told from a next reply
                    fail("the PC answered a read with another size");
                    drop();
                    outcome = Outcome::Refused;
                } else if (receiveAll(output, size)) {
                    g_counters.reads++;
                    g_counters.bytes += size;
                    return true;
                } else {
                    fail("the connection to the PC broke in an answer");
                    drop();
                    outcome = Outcome::Broken;
                }
            }
        }
        if (outcome == Outcome::Broken && !lost) {
            lost = true;
            g_counters.reconnects++;
        }
        if (outcome == Outcome::Refused || g_transport->now() >= deadline) {
            g_counters.failures++;
            return false;
        }
        g_transport->sleep(100);   // (a PC that accepts and hangs up at once)
    }
}

void close() {
    if (g_transport) drop();
    g_open = false;
    g_path[0] = 0;
    g_size = 0;
}

bool isOpen() { return g_open; }

const Counters& counters() { return g_counters; }

const char* error() { return g_error; }

} // namespace NetClient
