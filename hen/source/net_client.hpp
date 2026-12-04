// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) Reads a file that a PC serves on the local
// network (tools/net_image_server.py, or the nx2-flow companion).
//
// The protocol, little endian, one file open per connection:
//
//   request   "NXN1", u32 operation, u64 offset, u32 size, u32 zero
//   reply     "NXN1", u32 status, u64 size
//
//   Open (1)  size is the path's length and the path follows the request
//             ("/folder/romfs.bin", UTF-8, from the served folder's root).
//             The reply's size is the file's.
//   Read (2)  size bytes at offset of the open file. The reply's size is
//             the number of bytes that follow it: all those asked for.
//   List (3)  like Open, for a folder: the reply's size is that of the
//             text that follows, one line an entry, "D name" or
//             "F size name". (Programs that list games use it; HEN
//             does not.)
//
// A status other than zero means no: no bytes follow. A connection that
// breaks or stops answering is made again and the file opened again, for
// as long as the caller's time allows; the file must then have the size it
// had, or the read fails.
//
// This file has no system calls of its own: sockets come through a
// Transport, so the same code runs in host tests.
#pragma once

#include <cstddef>
#include <cstdint>

namespace NetClient {

inline constexpr std::uint16_t DefaultPort = 28380;
inline constexpr std::uint32_t OperationOpen = 1;
inline constexpr std::uint32_t OperationRead = 2;
inline constexpr std::uint32_t OperationList = 3;

struct Request {
    char magic[4];
    std::uint32_t operation;
    std::uint64_t offset;
    std::uint32_t size;
    std::uint32_t zero;
};
static_assert(sizeof(Request) == 24);

struct Reply {
    char magic[4];
    std::uint32_t status;
    std::uint64_t size;
};
static_assert(sizeof(Reply) == 16);

struct Transport {
    /// A socket connected to address (host order), or -1.
    int (*connect)(std::uint32_t address, std::uint16_t port);
    /// The number of bytes sent (it may be fewer than size), or -1.
    int (*send)(int socket, const void* bytes, std::size_t size);
    /// The number of bytes received; 0 when the PC closed; -1 for a failure
    /// (a receive that waited too long included).
    int (*receive)(int socket, void* bytes, std::size_t size);
    void (*close)(int socket);
    void (*sleep)(unsigned milliseconds);
    std::uint64_t (*now)();   // milliseconds, from any start
};

struct Counters {
    std::uint64_t reads = 0;        // answered
    std::uint64_t bytes = 0;
    std::uint64_t connects = 0;     // connections made
    std::uint64_t reconnects = 0;   // connections lost under a read
    std::uint64_t failures = 0;     // reads that failed
};

void setTransport(const Transport* transport);

/// Connects and opens path (it starts with '/'), trying for at most
/// wait_ms. The file's size is in *size. A file open before is closed.
bool open(std::uint32_t address, std::uint16_t port, const char* path,
          std::uint64_t* size, unsigned wait_ms);

/// size bytes at offset of the open file, connecting again when the
/// connection fails, for at most wait_ms in all.
bool read(std::uint64_t offset, void* output, std::size_t size, unsigned wait_ms);

void close();

bool isOpen();
const Counters& counters();
/// Why the last open or read failed.
const char* error();

} // namespace NetClient
