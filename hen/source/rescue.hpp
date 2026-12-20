// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) A way out of an application that hangs with the picture frozen
// or black and HOME dead: HEN is a process of its own and goes on running, so
// it can ask PM to end the application. The console then shows its own "the
// software was closed" message and goes back to HOME, as after any crash.
//
// Two ways to ask, each off unless kaihen.ini turns it on ([rescue]):
// - buttons: L + R + ZL + ZR + down, held for five seconds on one controller.
// - file: a file sdmc:/kaihen/end-application, looked for every two seconds
//   (for a PC that reaches the card over the network). HEN deletes it first.
//
// It cannot help when the console itself has stopped: a system module that
// aborts takes the whole console with it, and HEN too.
#pragma once

#include <switch.h>

class SmProxy;

namespace Rescue {

/// Starts the rescue's thread if either way is on. Once, when HEN has its FS root.
void configure(Handle fs_root, SmProxy* sm, bool buttons, bool file);

/// HEN's controllers can be read from now on (GameArm set them up).
void inputReady();

} // namespace Rescue
