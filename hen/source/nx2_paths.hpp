// SPDX-License-Identifier: GPL-2.0-only
// (nx2 fork) sdmc:/kaihen/contents/<id>/nx2.ini: where a title's RomFS mods
// are read from, so that a tool can point kaiHEN at files kept elsewhere on
// the SD card instead of moving them into the title's folder.
//
//   [romfs]
//   image = /nx2/game/romfs.bin       ; instead of romfs.bin (a file, or a
//                                      ; folder of parts)
//   replace = 1                        ; the image replaces the game's RomFS
//   layer = /nx2/game/update.bin       ; instead of romfs.layer.bin
//   dir = /nx2/game/mods/A/romfs       ; loose files, instead of romfs/;
//   dir = /nx2/game/mods/B/romfs       ; several, the later ones win
//
// (experimental) image = usb:/games/x/romfs.bin reads the image from a USB
// drive (FAT32 or exFAT, the first partition), through HEN; usb_urb and
// usb_urbs set the form of each USB read (4096 x 4 when left out).
//
// (experimental) image = net:/games/x/romfs.bin reads the image from a PC on
// the local network that serves a folder (the nx2-flow companion, or
// tools/net_image_server.py); the path starts at that folder.
// net_host = 192.168.0.67:28380 names the PC: a private address, and the
// port may be left out.
//
// A title folder without nx2.ini behaves as in stock kaiHEN. Paths start at
// the SD card's root ("sdmc:" may be written before them).
#pragma once

#include <switch.h>

#include "../../layeredfs/sd_tree_scan.hpp"

namespace Nx2Paths {

/// Loose folders: the view holds at most 8 SD directories (the cache, the
/// image, the layer and these).
constexpr size_t MaxDirs = 5;

struct Config {
    u64 program_id = 0;
    bool present = false;
    bool replace = false;
    size_t dir_count = 0;
    char image[LayeredFs::SdTreePathCapacity] = {};
    char layer[LayeredFs::SdTreePathCapacity] = {};
    char dirs[MaxDirs][LayeredFs::SdTreePathCapacity] = {};
    /// (experimental) usb_urb, usb_urbs: the USB read form; 0 = default.
    u32 usb_urb = 0;
    u32 usb_urbs = 0;
    /// (experimental) image = net:/...: the image is on a PC. It is kept
    /// in image as "usb:/...", the name of an image that HEN serves. The
    /// PC's address (host order; zero when net_host is missing) and port.
    bool image_net = false;
    u32 net_address = 0;
    u16 net_port = 0;
    /// [saves] dir, read for tools; HEN doesn't use it yet.
    char saves[LayeredFs::SdTreePathCapacity] = {};
    /// Lines that were not understood, for the status file.
    unsigned ignored = 0;
};

/// Reads the title's nx2.ini, or forgets the last one when it has none.
void load(FsFileSystem* sd, u64 program_id);

/// The loaded config when it is the title's and it has one, else null.
const Config* forTitle(u64 program_id);

/// The last config read, whatever its title (for the status file).
const Config& last();

/// Parses ini text into config (exposed for host tests).
void parse(const char* text, size_t size, Config* config);

} // namespace Nx2Paths
