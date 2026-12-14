// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) For the host test only: the parts of libounce's switch.h the stand-in module (and kaihen.h) use, without those
// that only build for the console.
#pragma once
#include <switch/types.h>
#include <switch/result.h>
#include <switch/arm/tls.h>
#include <switch/kernel/svc.h>
#include <switch/kernel/jit.h>
#include <switch/sf/service.h>
#include <switch/services/sm.h>
#include <switch/services/fs.h>

// (the counter: the test moves it)
extern u64 test_tick;
#define armGetSystemTick() (test_tick)
#define armGetSystemTickFreq() ((u64)1000)
