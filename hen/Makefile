# SPDX-License-Identifier: GPL-2.0-only
DEVKITPRO ?= /opt/devkitpro
LIBOUNCE ?= $(DEVKITPRO)/libounce
# The Switch 2 CPU flags (SWITCH2_CPU).
include $(LIBOUNCE)/switch2_cpu.mk
PREFIX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
OUT := build
SOURCES := $(wildcard source/*.cpp)
OBJECTS := $(patsubst source/%.cpp,$(OUT)/%.o,$(SOURCES))
# Code that HEN shares with the bootstrap.
OBJECTS += $(OUT)/policy_package.o $(OUT)/sd_writer.o
# The built-in LayeredFS: its installer and the code HEN shares with the
# resident image, from ../layeredfs.
LAYEREDFS := ../layeredfs
OBJECTS += $(OUT)/fs_image.o $(OUT)/fs_plan.o $(OUT)/fs_sd_capture.o \
           $(OUT)/codefs_hooks.o \
           $(OUT)/tail_image.o $(OUT)/resident_package.o \
           $(OUT)/stage_tail.o $(OUT)/install_hooks.o \
           $(OUT)/layeredfs_images.o $(OUT)/sd_tree_scan.o \
           $(OUT)/storage_bindings.o \
           $(OUT)/romfs_compose.o $(OUT)/romfs_list.o $(OUT)/romfs_whole.o \
           $(OUT)/overlay_map.o \
           $(OUT)/resident_adapter.o $(OUT)/resident_image.o \
           $(OUT)/romfs_path.o
# The resident images that HEN embeds. Each describes itself with the table
# at its start (resident_image.hpp); the LayeredFS Makefile builds both.
LAYEREDFS_IMAGES := $(LAYEREDFS)/build/builtin-tail.bin \
                    $(LAYEREDFS)/build/builtin-resident.bin
ARCH := $(SWITCH2_CPU) -mtp=soft -fPIE
CXXFLAGS := $(ARCH) -std=gnu++20 -O2 -Wall -Wextra -Werror \
    -Wno-missing-field-initializers -fno-exceptions -fno-rtti \
    -ffunction-sections -fdata-sections -MMD -MP \
    -D__SWITCH__ -D__SWITCH2__ \
    -I$(LIBOUNCE)/include -I$(DEVKITPRO)/libnx/include -I../libkaihen/include \
    -Isource
LDFLAGS := $(ARCH) -specs=$(OUT)/switch.specs -Wl,--gc-sections \
    -Wl,-Map,$(OUT)/hen.map

all: $(OUT)/main

$(OUT):
	mkdir -p $@

$(OUT)/switch.specs: $(LIBOUNCE)/switch.specs | $(OUT)
	sed 's|%:getenv(DEVKITPRO /libnx/switch.ld)|$(abspath $(LIBOUNCE))/switch.ld|' $< > $@

# (nx2 fork) Two objects this fork changes are built for size, so that HEN's
# segments stay where its base has them (text below 0x3e000, read-only data at
# 0x3e000, data at 0x50000; check-layout below). On this base, all five changed
# objects at -Os moved the segments a page down, and none at -Os moved the data
# a page up. Not known to be needed: R stopped opening hbmenu with an earlier
# build, but that build was on another base than the card's RO and bootstrap.
# It costs nothing, so it is kept. FORK_SIZE_FLAGS= builds them as the base does.
FORK_SIZE_FLAGS ?= -Os
FORK_OBJECTS := $(OUT)/layeredfs_snapshot.o $(OUT)/romfs_whole.o
$(FORK_OBJECTS): CXXFLAGS += $(FORK_SIZE_FLAGS)

$(OUT)/%.o: source/%.cpp | $(OUT)
	$(PREFIX)g++ $(CXXFLAGS) -c $< -o $@

$(OUT)/%.o: ../common/%.cpp | $(OUT)
	$(PREFIX)g++ $(CXXFLAGS) -c $< -o $@

$(OUT)/%.o: $(LAYEREDFS)/%.cpp | $(OUT)
	$(PREFIX)g++ $(CXXFLAGS) -c $< -o $@

$(OUT)/romfs_path.o: $(LAYEREDFS)/romfs_path.c | $(OUT)
	$(PREFIX)gcc $(ARCH) -std=c11 -O2 -Wall -Wextra -Werror -MMD -MP \
	    -c $< -o $@

# Runs the LayeredFS build once per make. It leaves an output's timestamp
# unchanged when the output is current.
layeredfs-image:
	$(MAKE) -C $(LAYEREDFS) builtin-image \
	    LIBOUNCE_NX=$(abspath $(LIBOUNCE)) A64_PREFIX=$(PREFIX)

# The empty recipe makes make read each output's timestamp again after the
# LayeredFS build, so HEN is rebuilt only when an output changed.
$(LAYEREDFS_IMAGES): layeredfs-image ;

$(OUT)/layeredfs_images.o: source/layeredfs_images.S $(LAYEREDFS_IMAGES) | $(OUT)
	$(PREFIX)gcc $(ARCH) -c $< -o $@

# HEN links libounce without its allocator (-lounce_core) and keeps
# newlib's malloc: mimalloc's fixed costs do not fit a small heap.
$(OUT)/hen.elf: $(OBJECTS) $(OUT)/switch.specs $(LIBOUNCE)/lib/libounce_core.a
	$(PREFIX)g++ $(LDFLAGS) $(OBJECTS) -L$(LIBOUNCE)/lib -lounce_core -o $@

$(OUT)/main: $(OUT)/hen.elf
	$(MAKE) --no-print-directory check-layout
	$(DEVKITPRO)/tools/bin/elf2nso $< $@

# (nx2 fork) HEN's segments where its base has them (SeanHeuc/kaihen 8e45aba,
# the civ-autoloader's kaiHEN, on release 20261128.1): text from 0, read-only
# data from 0x3e000, data from 0x50000 (see FORK_SIZE_FLAGS above).
# FORK_LAYOUT=any skips the check.
FORK_LAYOUT ?= 0x0000000000000000 0x000000000003e000 0x0000000000050000
.PHONY: check-layout
check-layout: $(OUT)/hen.elf
	@got="$$($(PREFIX)readelf -lW $< | awk '$$1 == "LOAD" { printf "%s ", $$3 }' | sed 's/ $$//')"; \
	if [ "$(FORK_LAYOUT)" != any ] && [ "$$got" != "$(FORK_LAYOUT)" ]; then \
	    echo "HEN's segments moved: $$got (its base's: $(FORK_LAYOUT))."; \
	    echo "Make the fork's code smaller, or FORK_LAYOUT=any to build anyway."; \
	    exit 1; \
	fi; echo "HEN's segments: $$got (as its base's)"

clean:
	rm -rf $(OUT)

-include $(OBJECTS:.o=.d)
.PHONY: all clean layeredfs-image
