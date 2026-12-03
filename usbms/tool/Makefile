# SPDX-License-Identifier: GPL-2.0-only
# (nx2 fork, experimental) nx2-usb.nro. From devkitPro's msys2 shell:
#   make -C usbms/tool
DEVKITPRO ?= /opt/devkitpro
LIBOUNCE ?= $(DEVKITPRO)/libounce
PREFIX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
OUT := build
VERSION := 0.2.0

ARCH := -march=armv8-a+crc+crypto -mtp=soft -fPIE
CFLAGS := $(ARCH) -std=gnu11 -O2 -Wall -D__SWITCH__ -D__SWITCH2__ \
    -I$(LIBOUNCE)/include -I..
SOURCES := main.c ../usbms.c ../usbms_hs.c lfs/lfs_run.c lfs/lfs_core.h lfs/lfs_donor.h lfs/lfs_run.h
FATFS := ../fatfs/ff.c ../fatfs/ffunicode.c

all: $(OUT)/nx2-usb.nro

$(OUT):
	mkdir -p $@

$(OUT)/nx2-usb.elf: $(SOURCES) $(FATFS) ../usbms.h ../usbms_hs.h ../ffconf.h | $(OUT)
	$(PREFIX)gcc $(CFLAGS) -Wextra -Werror -Wno-format-truncation -c main.c -o $(OUT)/main.o
	$(PREFIX)gcc $(CFLAGS) -Wextra -Werror -c ../usbms.c -o $(OUT)/usbms.o
	$(PREFIX)gcc $(CFLAGS) -Wextra -Werror -c ../usbms_hs.c -o $(OUT)/usbms_hs.o
	$(PREFIX)gcc $(CFLAGS) -Wno-format-truncation -c lfs/lfs_run.c -o $(OUT)/lfs_run.o
	$(PREFIX)gcc $(CFLAGS) -w -c ../fatfs/ff.c -o $(OUT)/ff.o
	$(PREFIX)gcc $(CFLAGS) -w -c ../fatfs/ffunicode.c -o $(OUT)/ffunicode.o
	$(PREFIX)gcc $(ARCH) $(OUT)/main.o $(OUT)/lfs_run.o $(OUT)/usbms.o $(OUT)/usbms_hs.o $(OUT)/ff.o \
	    $(OUT)/ffunicode.o -specs=$(LIBOUNCE)/switch.specs -L$(LIBOUNCE)/lib -lnx -o $@

$(OUT)/nx2-usb.nacp: Makefile | $(OUT)
	$(DEVKITPRO)/tools/bin/nacptool --create "nx2-usb (experimental)" "nx2" $(VERSION) $@

$(OUT)/nx2-usb.nro: $(OUT)/nx2-usb.elf $(OUT)/nx2-usb.nacp
	$(DEVKITPRO)/tools/bin/elf2nro $< $@ --nacp=$(OUT)/nx2-usb.nacp

clean:
	rm -rf $(OUT)

.PHONY: all clean
