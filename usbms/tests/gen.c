/* SPDX-License-Identifier: GPL-2.0-only
 * Writes SIZE bytes of the test pattern for SEED to stdout (make_images.sh);
 * ntfs_test.c computes the same bytes to check what it reads. */
#include <stdio.h>
#include <stdlib.h>

#include "pattern.h"

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const unsigned seed = (unsigned)strtoul(argv[1], NULL, 10);
    const unsigned long long size = strtoull(argv[2], NULL, 10);
    static unsigned char buffer[65536];
    for (unsigned long long at = 0; at < size;) {
        size_t n = 0;
        for (; n < sizeof buffer && at < size; n++, at++) buffer[n] = pattern_byte(seed, at);
        fwrite(buffer, 1, n, stdout);
    }
    return 0;
}
