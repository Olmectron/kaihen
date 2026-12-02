# SPDX-License-Identifier: GPL-2.0-only
# (nx2 fork) The stand-in module, build/subsdk: an NSO that a tool adds to a
# game's ExeFS as one more subsdk. See source/standin.c and README.md.
DEVKITPRO ?= /opt/devkitpro
LIBOUNCE ?= $(DEVKITPRO)/libounce
PYTHON ?= python3
include $(LIBOUNCE)/switch2_cpu.mk
PREFIX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
# make SDPROBE=1: the test build that also tries the SD card through HEN at
# the game's start (source/standin.c, STANDIN_SDPROBE), in build-sdprobe/.
ifeq ($(SDPROBE),1)
OUT := build-sdprobe
PROBE := -DSTANDIN_SDPROBE
else ifneq ($(DIAG),)
# make DIAG=1|2|3: test builds that do less (source/standin.c, STANDIN_DIAG), in build-diag<n>/.
OUT := build-diag$(DIAG)
PROBE := -DSTANDIN_DIAG=$(DIAG)
else
OUT := build
PROBE :=
endif
ARCH := $(SWITCH2_CPU) -mtp=soft -fPIC
CFLAGS := $(ARCH) -std=gnu11 -O2 -Wall -Wextra -Werror -fvisibility=hidden \
    -ffunction-sections -fno-stack-protector -ffreestanding -MMD -MP \
    -D__SWITCH__ -D__SWITCH2__ $(PROBE) -I$(LIBOUNCE)/include -I../libkaihen/include

# (DIAG=7: without hooks.s, to tell its part of the file from the rest)
ifneq ($(filter 7 8 9,$(DIAG)),)
HOOKS :=
else
HOOKS := $(OUT)/hooks.o
endif

all: $(OUT)/subsdk

$(OUT):
	mkdir -p $@

$(OUT)/%.o: source/%.c | $(OUT)
	$(PREFIX)gcc $(CFLAGS) -c $< -o $@

$(OUT)/%.o: source/%.s | $(OUT)
	$(PREFIX)gcc $(ARCH) -c $< -o $@

$(OUT)/standin.elf: $(OUT)/crt0.o $(HOOKS) $(OUT)/standin.o standin.ld
	$(PREFIX)gcc $(ARCH) -nostartfiles -shared -Wl,-T,standin.ld -Wl,--gc-sections \
	    -Wl,-z,text -Wl,--build-id=sha1 -Wl,--hash-style=sysv -Wl,-init=standinInit \
	    -Wl,-Bsymbolic -Wl,--exclude-libs=ALL \
	    $(OUT)/crt0.o $(HOOKS) $(OUT)/standin.o -L$(LIBOUNCE)/lib -lounce_core -lc -lgcc -o $@

# The data segment is stored uncompressed, so that the tool that installs
# the module can write the game's service list into it (standinAllowed).
$(OUT)/subsdk: $(OUT)/standin.elf
	$(DEVKITPRO)/tools/bin/elf2nso $< $@.lz4
	$(PYTHON) nso_plain.py $@.lz4 $@

clean:
	rm -rf build build-sdprobe build-diag1 build-diag2 build-diag3 build-diag4 build-diag5 build-diag6 build-diag7 build-diag8 build-diag9

-include $(OUT)/*.d

.PHONY: all clean
