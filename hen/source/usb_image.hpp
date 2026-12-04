// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork, experimental) A title's RomFS image on a USB drive.
//
// nx2.ini's "image = usb:/path/romfs.bin" names it. HEN mounts the drive
// (usbms, read only) the first time a title needs it, reads the image's
// header and tables for the view like those of an image on SD, and serves
// the resident's reads of it through the mailbox in FS
// (../../layeredfs/usb_mailbox.hpp): a thread of its own polls the mailbox
// through RO and answers each request from the drive. That thread never
// calls FS, so FS workers waiting on the mailbox cannot block it.
//
// The image may be on a PC instead (nx2.ini's "image = net:/..."): the
// same mailbox and thread, with the bytes read over a socket
// (net_client.hpp) where the drive was.
//
// The mailbox's pages are FS heap that RO maps as data at a free FS address
// when the first USB title starts: RO can map such pages into itself to
// read and write them, and plain heap never (the kernel answers 0xd401).
#pragma once

#include <switch.h>

class SmProxy;

namespace UsbImage {

/// The SM route HEN opens usb:hs by. Set once at start.
void setSmProxy(SmProxy* proxy);

/// The FS root that the USB report (/kaihen/layeredfs/usb-status.txt) is
/// written with, by a thread of its own.
void setFsRoot(Handle fs_root);

/// True for a path that names a file on the USB drive ("usb:/...").
bool isUsbPath(const char* path);

/// Mounts the drive if needed and opens the image at path ("usb:/..."),
/// reading with urbs URBs of urb_size bytes (zero: the default form).
/// Returns its size in *size.
Result open(const char* path, u32 urb_size, u32 urbs, u64* size);

/// Connects to the PC at address (host order) and opens the image there:
/// path is "usb:/..." (nx2.ini's "net:/..."), from the root of the folder
/// the PC serves. Returns its size in *size. Reads then come from the PC.
Result openNet(const char* path, u32 address, u16 port, u64* size);

/// Reads the open image.
Result read(u64 offset, void* output, size_t size);

/// Maps the mailbox's pages (FS heap at source) as data at mailbox, the
/// address the resident has, and starts answering it there. Once.
Result serve(Service* ro, Handle fs_process, u64 source, u64 mailbox);

/// Lets the drive go (its usb:hs session: usb:hs gives one), for a
/// homebrew program that asks SM for usb:hs. Reads of the image fail
/// until the next open(), which takes the drive again.
void release();

/// One line for the status file and the log.
void describe(char* output, size_t size);

} // namespace UsbImage
