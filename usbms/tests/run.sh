#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Runs the NTFS reader's host test. The images are made once, into IMAGES, in
# a container that can mount NTFS with ntfs-3g (it needs FUSE); the test is
# built and run on the host with AddressSanitizer (whose runtime loops on
# DEADLYSIGNAL inside the devkit container, so it doesn't run there).
#   usbms/tests/run.sh [IMAGES]    (default /tmp/kaihen-ntfs-images; IMAGE= picks the container image, CC= the compiler)
set -eu
images=${1:-/tmp/kaihen-ntfs-images}
image=${IMAGE:-localhost/ounce-devkit}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$images"
if [ ! -f "$images/gpt.img" ]; then
    docker run --rm --device /dev/fuse --cap-add SYS_ADMIN -v "$here:/tests:ro" -v "$images:/images" "$image" sh -ec '
        apt-get update -qq >/dev/null
        apt-get install -y -qq --no-install-recommends ntfs-3g fuse3 fdisk gcc libc6-dev >/dev/null
        sh /tests/make_images.sh /images >/dev/null 2>&1'
fi
${CC:-gcc} -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$here/.." "$here/ntfs_test.c" -o "$images/ntfs_test"
"$images/ntfs_test" "$images"
