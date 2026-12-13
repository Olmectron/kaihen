// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) For the host test only: newlib's lock types for the console, as libounce's mutex.h expects them.
#pragma once
#include <stdint.h>
typedef uint32_t _LOCK_T;
typedef struct {
    _LOCK_T lock;
    uint32_t thread_tag;
    uint32_t counter;
} _LOCK_RECURSIVE_T;
