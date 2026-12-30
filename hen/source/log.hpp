// SPDX-License-Identifier: GPL-2.0-only
//
// HEN diagnostics log. kaiHEN has no startup arguments, so the sink is
// selected by [log] sd in /kaihen/config/kaihen.ini:
//
//   [log]
//   sd = 1
//
// New lines are queued in a fixed-size buffer, and a thread of the log's own
// appends them to hen-log.txt every two seconds, so earlier lines stay on the
// card (a log over 1 MiB is started afresh at HEN's first write). The log is
// off by default, and nothing is kept then.
#pragma once

#include <switch.h>

namespace hen {

/// Starts the selected sink. Safe to call more than once; later calls only
/// update the selection.
void logConfigure(Handle filesystem_root, bool sd);

/// Appends one line (the format is a printf format without the newline).
void logWrite(const char* format, ...) __attribute__((format(printf, 1, 2)));

} // namespace hen
