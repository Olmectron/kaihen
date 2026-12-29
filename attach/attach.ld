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

/*
 * A module that rtld loads as a game's subsdk: text, read-only data and
 * read-write data in their own pages, MOD0 in the read-only data. The
 * symbols this script defines stay inside the module. */
OUTPUT_FORMAT(elf64-littleaarch64)
OUTPUT_ARCH(aarch64)
ENTRY(__module_start)

PHDRS
{
  text PT_LOAD FLAGS(5);
  rodata PT_LOAD FLAGS(4);
  data PT_LOAD FLAGS(6);
  dynamic PT_DYNAMIC;
}

SECTIONS
{
  . = 0;
  .text : {
    KEEP (*(.text.crt0))
    *(.text .text.*)
  } :text
  .plt : { *(.plt .plt.*) } :text

  . = ALIGN(0x1000);
  .rodata : {
    KEEP (*(.rodata.mod0))
    *(.rodata .rodata.*)
  } :rodata
  .hash : { *(.hash) } :rodata
  .gnu.hash : { *(.gnu.hash) } :rodata
  .dynsym : { *(.dynsym) } :rodata
  .dynstr : { *(.dynstr) } :rodata
  .rela.dyn : { *(.rela.dyn) } :rodata
  .rela.plt : { *(.rela.plt) } :rodata
  .eh_frame_hdr : {
    HIDDEN(__eh_frame_hdr_start__ = .);
    *(.eh_frame_hdr)
    HIDDEN(__eh_frame_hdr_end__ = .);
  } :rodata
  .eh_frame : { KEEP (*(.eh_frame)) } :rodata
  .note.gnu.build-id : {
    HIDDEN(__note_build_id_start__ = .);
    *(.note.gnu.build-id)
    HIDDEN(__note_build_id_end__ = .);
  } :rodata

  . = ALIGN(0x1000);
  .data : { *(.data .data.*) } :data
  .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) } :data
  .got : { *(.got.plt) *(.got) } :data
  .dynamic : {
    HIDDEN(__dynamic_start__ = .);
    *(.dynamic)
  } :data :dynamic

  . = ALIGN(0x1000);
  .bss : {
    HIDDEN(__bss_start__ = .);
    *(.bss .bss.*)
    *(COMMON)
    . = ALIGN(8);
    HIDDEN(__bss_end__ = .);
  } :data

  /DISCARD/ : { *(.interp) *(.comment) }
}
