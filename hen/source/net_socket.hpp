// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) TCP sockets for HEN, through the system's sockets
// service (bsd:u), for net_client.hpp.
//
// HEN registers with the service the first time a connection is asked for,
// and stays registered: two sessions opened through FS's SM session, and a
// transfer memory from HEN's heap that the service keeps for its buffers.
// The requests are the ones libounce's bsd.c sends for a homebrew program;
// a one-shot probe on the console (2026-12-04) showed that HEN's process
// may make them.
//
// Not safe to call from two threads at once: the caller holds a lock.
#pragma once

#include <cstddef>

#include <switch.h>

#include "net_client.hpp"

class SmProxy;

namespace NetSocket {

/// The SM route HEN opens bsd:u by. Set once at start.
void setSmProxy(SmProxy* proxy);

/// Sockets for NetClient. A receive or a send gives up after four seconds.
const NetClient::Transport* transport();

/// A few words for the status file: registered or not, the last failure.
void describe(char* output, size_t size);

} // namespace NetSocket
