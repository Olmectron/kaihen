// SPDX-License-Identifier: GPL-2.0-only
//
// HEN diagnostics log. kaiHEN has no startup arguments, so the sink is
// selected by /kaihen/hen-options.txt:
//
//   log-sd
//
// The log is a fixed-size in-memory ring buffer. log-sd appends only the new
// part of that buffer to hen-log.txt every two seconds, so earlier lines stay
// on the card. The log is off by default.
#pragma once

#include <switch.h>

namespace hen {

/// Reads the options file and starts the selected sinks. Safe to call more
/// than once; later calls only update the options.
void logConfigure(Handle filesystem_root, const char* options_path);

/// Appends one line (the format is a printf format without the newline).
void logWrite(const char* format, ...) __attribute__((format(printf, 1, 2)));

} // namespace hen
