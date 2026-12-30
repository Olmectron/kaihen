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

// The start of kaiHEN's creport. Loader starts the process at the first
// module it maps, which is this one when the code has an rtld. creport.c
// handles the crash; then the process exits. creport's own main never runs:
// returning into it hangs the console.

.section ".text.crt0", "ax"
.global __module_start
.hidden __module_start
__module_start:
    b __rtld_entry
    .word __nx_mod0 - __module_start

__rtld_entry:
    // rtld_main records the kernel's x0 and x1 for the main thread.
    mov x2, x0
    mov x3, x1
    adr x0, __module_start
    adrp x1, __dynamic_start__
    add x1, x1, #:lo12:__dynamic_start__
    bl rtld_main
    svc 0x7                 // ExitProcess

.section ".rodata.mod0", "a"
.align 2
__nx_mod0:
    .ascii "MOD0"
    .word __dynamic_start__ - __nx_mod0
    .word __bss_start__ - __nx_mod0
    .word __bss_end__ - __nx_mod0
    .word __eh_frame_hdr_start__ - __nx_mod0
    .word __eh_frame_hdr_end__ - __nx_mod0
    .word __module_object - __nx_mod0

.section ".bss.module_object", "aw", %nobits
.align 3
__module_object:
    .space 0x40
