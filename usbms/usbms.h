/* SPDX-License-Identifier: GPL-2.0-only
 * (nx2 fork, experimental) usbms: read-only access to a USB drive from a
 * Switch 2 homebrew process (an NRO, or HEN itself), through usb:hs.
 *
 * Layers: usbms_hs.c talks to usb:hs (the Switch 2 form of the service:
 * a domain session, an interface filter for SCSI bulk-only mass storage,
 * endpoints whose data buffer is bound once and whose completions come
 * back in a report ring in transfer memory); usbms.c speaks SCSI over
 * Bulk-Only Transport (INQUIRY, TEST UNIT READY, REQUEST SENSE,
 * READ CAPACITY(10) and (16), READ(10) and (16) -- never a write command), finds the
 * partition (whole disk, MBR or GPT) and mounts FAT/exFAT with FatFs,
 * read-only.
 *
 * Every function takes one lock: callers may use it from several threads.
 * The lock is an atomic word, and a read formats no text unless a log was
 * given, so threads that libounce didn't make (a game's) may read as well.
 */
#pragma once

#include <switch.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opens a session on usb:hs for the library (the process's own SM route:
 * smGetService in an NRO, HEN's SM proxy in HEN). */
typedef Result (*UsbmsOpenService)(Service* out);
/* One line of log text, without a newline. */
typedef void (*UsbmsLog)(const char* line);

typedef struct {
    u16 vid, pid;
    u8 speed;               /* the profile's speed byte, as usb:hs reports it */
    u16 in_max_packet;      /* bulk IN wMaxPacketSize: 512 high speed, 1024 SuperSpeed */
    u32 block_size;         /* the drive's logical block size */
    u64 block_count;        /* blocks (READ CAPACITY(16) when there are 2^32 or more) */
    u64 partition_lba;      /* where the mounted volume starts */
    u8 read16;              /* 1: the drive is read with READ(16) (more than 2 TiB of 512-byte blocks) */
    u8 fs_type;             /* FatFs FS_FAT12/16/32/EXFAT, 0 when not mounted */
    u32 urb_size, urbs;     /* the data phase of one read command: urbs x urb_size */
    char vendor[9], product[17];
    u64 bytes_read;         /* totals since attach */
    u64 commands;
} UsbmsInfo;

/* Opens usb:hs and waits up to wait_ms for a drive to be offered. Zero, or
 * -1. log may be NULL. One usb:hs session per process: a failed open
 * is not retried (one closed by usbms_close may be opened again). */
int usbms_open(UsbmsOpenService open_service, UsbmsLog log, u32 wait_ms);

/* Changes the log (NULL: none, as when reads come from threads that libounce
 * didn't make: logging formats text through newlib). */
void usbms_set_log(UsbmsLog log);

/* Takes the drive's interface and sets its endpoints up with buffers for a
 * read command of urbs URBs of urb_size bytes each (urb_size: 4, 8, 16, 32 or
 * 64 KiB; urbs 1 to 4). 4 KiB x 4 is the form known to work on Switch 2;
 * larger ones are experiments. The buffers are bound once per attach:
 * choose the largest form this attach may use (usbms_set_transfer can then
 * only shrink it). Then INQUIRY, TEST UNIT READY and READ CAPACITY. */
int usbms_attach(u32 urb_size, u32 urbs);

/* Changes the read command's form within what usbms_attach bound. -1 when larger. */
int usbms_set_transfer(u32 urb_size, u32 urbs);

/* Finds the partition and mounts it, read-only. */
int usbms_mount(void);

/* Releases everything (interface, session). */
void usbms_close(void);

const UsbmsInfo* usbms_info(void);
/* The last failure, as text ("" when none). */
const char* usbms_error(void);

/* Reads blocks straight from the drive (for a speed test): count blocks at
 * lba into out. */
int usbms_read_blocks(u64 lba, u32 count, void* out);

/* A file on the mounted volume, read only. */
typedef struct UsbmsFile UsbmsFile;
/* path is from the volume's root ("/games/x/romfs.bin"). */
UsbmsFile* usbms_file_open(const char* path, u64* size);
int usbms_file_read(UsbmsFile* file, u64 offset, void* out, size_t size);
void usbms_file_close(UsbmsFile* file);

/* An image: one file, or a folder of that name holding its parts 00, 01,
 * ... (two digits, up to 64, each at least one byte, in order; the first
 * missing name ends them), as kaiHEN reads romfs.bin on the SD card. */
typedef struct UsbmsImage UsbmsImage;
UsbmsImage* usbms_image_open(const char* path, u64* size);
int usbms_image_read(UsbmsImage* image, u64 offset, void* out, size_t size);
void usbms_image_close(UsbmsImage* image);
/* The number of parts: 0 for one file. */
u32 usbms_image_parts(const UsbmsImage* image);

/* Directory listing: calls each(name, is_dir, size, context) per entry.
 * Returns the number of entries, or -1. */
int usbms_list(const char* path,
               void (*each)(const char* name, int is_dir, u64 size, void* context),
               void* context);

#ifdef __cplusplus
}
#endif
