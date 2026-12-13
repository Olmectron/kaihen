#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Host test of the stand-in module's add-on content (tests/aoc_test.c), from the devkitPro msys2 bash:
#   sh tests/run.sh <libounce folder>
set -eu
cd "$(dirname "$0")/.."
lib=${1:-${LIBOUNCE:-/opt/devkitpro/libounce}}
mkdir -p build-test
${CC:-gcc} -std=gnu11 -O1 -g -Wall -Wextra -Wno-attributes -Wno-unused-function -D__SWITCH__ -D__SWITCH2__ -DLIBNX_HOST_TEST_TLS \
    -Itests/shim -I"$lib/include" -I../libkaihen/include tests/aoc_test.c -o build-test/aoc_test.exe
build-test/aoc_test.exe
