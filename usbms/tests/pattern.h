/* SPDX-License-Identifier: GPL-2.0-only
 * The bytes of the test files: gen.c writes them, ntfs_test.c checks them. */
#pragma once

static inline unsigned char pattern_byte(unsigned seed, unsigned long long at) {
    unsigned long long x = at * 0x9E3779B97F4A7C15ull + seed * 0xBF58476D1CE4E5B9ull;
    x ^= x >> 31;
    x *= 0x94D049BB133111EBull;
    return (unsigned char)(x >> 29);
}
