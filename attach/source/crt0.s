/*
 * Copyright (c) ouncebrew
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

// The start of a module that rtld loads as a game's subsdk: the word at
// offset 4 locates MOD0, which tells rtld where the module's dynamic section,
// BSS and module object are. rtld relocates the module, binds its imports
// and runs its DT_INIT (kaihenAttachInit); this entry is never called.

.section ".text.crt0", "ax"
.global __module_start
.hidden __module_start
__module_start:
    b .
    .word __nx_mod0 - __module_start

// MOD0 has the same fields as the SDK's own modules. After the module object
// come three ranges: RELRO (empty here), the module's name and its build ID
// note. The game's SDK reads them when it walks the loaded modules. The SDK's
// modules have their SDK version right after the ranges. attach has zeros
// there and past it, 64 bytes after the module object in all.
.section ".rodata.mod0", "a"
.align 2
__module_name:
    .word 0
    .word __module_name_end - __module_name_start
__module_name_start:
    .ascii "kaihen_attach"
__module_name_end:
.align 2
__nx_mod0:
    .ascii "MOD0"
    .word __dynamic_start__ - __nx_mod0
    .word __bss_start__ - __nx_mod0
    .word __bss_end__ - __nx_mod0
    .word __eh_frame_hdr_start__ - __nx_mod0
    .word __eh_frame_hdr_end__ - __nx_mod0
    .word kaihenModuleObject - __nx_mod0
    .word 0
    .word 0
    .word __module_name - __nx_mod0
    .word __module_name_end - __nx_mod0
    .word __note_build_id_start__ - __nx_mod0
    .word __note_build_id_end__ - __nx_mod0
    .rept 10
    .word 0
    .endr
