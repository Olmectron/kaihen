#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Makes the NTFS images the host test reads (usbms/tests/ntfs_test.c), with
# ntfs-3g: synthetic files only. Needs root, ntfs-3g, fuse, sfdisk and a C
# compiler; run.sh runs it in a container.
#   make_images.sh OUT_DIR
set -eu
out=$1
mkdir -p "$out"
here=$(cd "$(dirname "$0")" && pwd)
cc -O2 -o "$out/gen" "$here/gen.c"
gen=$out/gen
mnt=$(mktemp -d)

# 1. A whole-disk volume (no partition table): small, nested, fragmented,
#    many-entry, sparse and Unicode-named files.
img=$out/whole.img
rm -f "$img"
truncate -s 160M "$img"
mkntfs -F -Q -q -c 4096 -L "kaiHEN test" "$img"
ntfs-3g "$img" "$mnt"
printf 'hello from NTFS\n' > "$mnt/hello.txt"
mkdir -p "$mnt/games/x"
"$gen" 1 6291456 > "$mnt/games/x/romfs.bin"
mkdir "$mnt/dir"
i=0
while [ $i -lt 300 ]; do "$gen" $((100 + i)) $((i * 37 + 1)) > "$mnt/dir/file$i.dat"; i=$((i + 1)); done
# (20 MiB that reads as zeros but for 4096 bytes at 10 MiB)
truncate -s 20971520 "$mnt/sparse.bin"
"$gen" 3 4096 | dd of="$mnt/sparse.bin" bs=4096 seek=2560 conv=notrunc status=none
"$gen" 4 1000 > "$mnt/ção 日本.txt"
# (holes of four clusters with the rest of the volume full, then a file that only the holes hold: hundreds of
#  runs, more than one MFT record holds)
mkdir "$mnt/frag"
i=0
while [ $i -lt 1200 ]; do "$gen" 9 16384 > "$mnt/frag/f$i"; i=$((i + 1)); done
dd if=/dev/zero of="$mnt/filler" bs=1M status=none 2>/dev/null || true
i=0
while [ $i -lt 1200 ]; do rm "$mnt/frag/f$i"; i=$((i + 2)); done
"$gen" 2 8388608 > "$mnt/big.bin"
sync
umount "$mnt"

# 2. A disk with an MBR, the volume in its first partition at 1 MiB
part=$out/part.img
rm -f "$part"
truncate -s 40M "$part"
mkntfs -F -Q -q "$part"
ntfs-3g "$part" "$mnt"
"$gen" 5 300000 > "$mnt/in-partition.bin"
sync
umount "$mnt"
for label in dos gpt; do
    disk=$out/$label.img
    rm -f "$disk"
    truncate -s 48M "$disk"
    if [ $label = dos ]; then
        printf 'label: dos\nstart=2048, size=81920, type=7\n' | sfdisk -q "$disk"
    else
        printf 'label: gpt\nstart=2048, size=81920, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n' | sfdisk -q "$disk"
    fi
    dd if="$part" of="$disk" bs=1M seek=1 conv=notrunc status=none
done
rm -f "$part"
rmdir "$mnt"
echo "images in $out"
