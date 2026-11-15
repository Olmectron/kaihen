// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <switch/types.h>
#include <switch/result.h>
#include "../../common/game_arm.h"

// Private connection owned by the RO process, independent of an ldr:ro client.
Result roControlAdopt(Handle copied_session, u64* out_hen_pid);

/// The HEN GameArm phase/result, for diagnostics after the bootstrap.
Result roControlGameStatus(HenGameStatus* out);
Result roControlCreateHomebrewSession(Handle process, Handle* out_client);
