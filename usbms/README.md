# usbms: a RomFS image on a USB drive (experimental)

Branch `nx2-usb-romfs` of the nx2 fork. Nothing here is released.

A title's LayeredFS image can be a file on a USB drive instead of the SD
card. The title's `sdmc:/kaihen/contents/<id>/nx2.ini` names it:

```ini
[romfs]
image = usb:/games/mygame/romfs.bin
replace = 1
usb_urb = 4096     ; optional: bytes per USB transfer (4096 to 65536)
usb_urbs = 4       ; optional: transfers per read (1 to 4)
```

The drive is FAT32 or exFAT (whole disk, MBR or GPT: the first FAT or exFAT
partition). It is only ever read: no write command is ever sent to it.

## How it works

- `usbms/`: a small read-only USB mass-storage stack. `usbms_hs.c` speaks
  the Switch 2 form of `usb:hs` (a domain session, a mass-storage interface
  filter, endpoints whose data buffer is bound once, completions in a
  report ring); `usbms.c` speaks SCSI over Bulk-Only Transport (INQUIRY,
  TEST UNIT READY, REQUEST SENSE, READ CAPACITY(10), READ(10); READ
  CAPACITY(16) and READ(16) for a drive over 2 TiB) and mounts
  the volume with FatFs R0.16 (ChaN, unchanged, `fatfs/`), read only.
- HEN (`hen/source/usb_image.cpp`): when a title's image is `usb:...`, HEN
  mounts the drive, reads the image's header (and its file list when
  `replace` is 0) like an SD image, and starts a thread that answers the
  resident.
- The resident (`layeredfs/romfs_usb_source.cpp`) runs in FS and may make
  no IPC. A view range whose path starts with `usb:` becomes a request in a
  mailbox at the end of the region HEN adds to FS's heap
  (`layeredfs/usb_mailbox.hpp`); the worker sleeps until HEN has answered.
- HEN polls the mailbox through RO and writes the bytes into the window
  after it with RO's new command `0x524f0028` (write FS heap, at most 4 MiB,
  heap memory only, FS only). Nothing on that path calls FS.
- A request HEN does not answer in 15 s fails, and the mailbox is then
  dead until the console restarts. A drive that fails or is unplugged is
  not mounted again until the console restarts.

## NTFS (`usbms/ntfs.c`)

A read-only NTFS reader over a block-read callback, for a caller that reads a
drive with `usbms_read_blocks`. It finds the volume (whole disk, MBR or GPT),
lists directories and reads files: the MFT with fixups, attribute lists,
sparse files and the `$I30` indexes. Compressed and encrypted files are
refused. It has no write path. N Launcher uses it to run games from an NTFS
drive.

`usbms/tests/run.sh` makes NTFS images with ntfs-3g in a container (FUSE) and
runs `ntfs_test.c` on them with AddressSanitizer: whole disk, MBR and GPT,
512 and 4096-byte blocks, a file of 406 runs, sparse and Unicode files, and
400 randomly damaged MFTs.

## nx2-usb.nro (`usbms/tool`)

Lists the title folders that have an `nx2.ini` (nx2-flow writes one when it
places a game) and the `romfs.bin` files on the drive (root and three
folders down). A links the chosen title to the chosen image after checking
the image's RomFS header and, when the SD image is there, that the sizes
match; the old `nx2.ini` is kept as `nx2.ini.sd`, and X puts it back. Y
reads 64 MiB from the drive and reports the speed. Started with ZR held, it
binds a larger buffer and Y tries reads of 4 x 4, 8, 16, 32 and 64 KiB,
stopping at the first that fails; the fastest is written to `nx2.ini`.
Log: `sdmc:/switch/nx2-usb/log.txt`.

## Building

From devkitPro's msys2 shell, with the libounce kaiHEN builds against:

```
make -C hen LIBOUNCE=<libounce>     # HEN, with the resident
make -C ro LIBOUNCE=<libounce>      # RO, with the heap write command
make -C usbms/tool                  # nx2-usb.nro (the installed libounce)
```

HEN and RO go together: this HEN needs this RO's command.
