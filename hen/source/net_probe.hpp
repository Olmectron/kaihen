// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) A one-shot probe: can HEN use sockets?
//
// HEN has no networking. Before anything is built on it (a title's RomFS
// image read from a PC), this answers in one start of the console whether
// HEN's process can register with the sockets service, connect to a PC on
// the local network, and how fast it reads from it.
//
// It runs only when /kaihen/config/net-probe.txt exists at start. That file
// holds one line, "address port megabytes" (megabytes may be left out), for
// example "192.168.0.67 28380 64": a private address only. HEN removes the
// file before it does anything else, so a probe that goes wrong is not run
// again at the next start, and without the file nothing here runs at all.
//
// The probe has a thread of its own and writes each step to
// /kaihen/net-probe-result.txt before taking it, so the file's last line
// names what was under way if the console stops.
//
// The PC side is tools/net_probe_server.py.
#pragma once

#include <switch.h>

class SmProxy;

namespace NetProbe {

/// Looks for the trigger and starts the probe's thread. Once: a later call
/// does nothing. proxy is the SM route HEN opens services by.
void start(SmProxy* proxy, Handle fs_root);

} // namespace NetProbe
