// SPDX-License-Identifier: GPL-2.0-only
//
// HEN diagnostics log. kaiHEN has no startup arguments, so the sink is
// selected by [log] sd in /kaihen/config/kaihen.ini:
//
//   [log]
//   sd = 1
//
// The log is a fixed-size in-memory ring buffer. sd appends only the new part
// of that buffer to hen-log.txt every two seconds, so earlier lines stay on
// the card. The log is off by default.
#pragma once

#include <switch.h>

namespace hen {

/// Starts the selected sink. Safe to call more than once; later calls only
/// update the selection.
void logConfigure(Handle filesystem_root, bool sd);

/// Appends one line (the format is a printf format without the newline).
void logWrite(const char* format, ...) __attribute__((format(printf, 1, 2)));

} // namespace hen
