# SPDX-License-Identifier: GPL-2.0-only
# kaiHEN's creport, build/rtld: an NSO that LayeredFS adds to creport's code
# as its rtld. See source/creport.c.
DEVKITPRO ?= /opt/devkitpro
LIBOUNCE ?= $(DEVKITPRO)/libounce
# The release's version, for the report's first line.
VERSION ?= dev
# The Switch 2 CPU flags (SWITCH2_CPU).
include $(LIBOUNCE)/switch2_cpu.mk
PREFIX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
OUT := build
ARCH := $(SWITCH2_CPU) -mtp=soft -fPIC
CFLAGS := $(ARCH) -std=gnu11 -O2 -Wall -Wextra -Werror -fvisibility=hidden \
    -ffreestanding -fno-builtin -ffunction-sections -fno-stack-protector \
    -MMD -MP -D__SWITCH__ -D__SWITCH2__ -I$(LIBOUNCE)/include \
    -DKAIHEN_VERSION=\"$(VERSION)\"

all: $(OUT)/rtld

$(OUT):
	mkdir -p $@

$(OUT)/%.o: source/%.c | $(OUT)
	$(PREFIX)gcc $(CFLAGS) -c $< -o $@

$(OUT)/%.o: source/%.s | $(OUT)
	$(PREFIX)gcc $(ARCH) -c $< -o $@

# A shared object without startup files or imports: it relocates itself
# (creport.c) and takes only libnx's svc stubs. The static libraries'
# symbols stay local to the module.
$(OUT)/creport.elf: $(OUT)/crt0.o $(OUT)/creport.o creport.ld
	$(PREFIX)gcc $(ARCH) -nostartfiles -nostdlib -shared -Wl,-T,creport.ld \
	    -Wl,--gc-sections -Wl,-z,text -Wl,-z,defs -Wl,--build-id=sha1 \
	    -Wl,--hash-style=sysv -Wl,-Bsymbolic -Wl,--exclude-libs=ALL \
	    $(OUT)/crt0.o $(OUT)/creport.o -L$(LIBOUNCE)/lib -lounce_core -lgcc -o $@

$(OUT)/rtld: $(OUT)/creport.elf
	$(DEVKITPRO)/tools/bin/elf2nso $< $@

clean:
	rm -rf $(OUT)

-include $(OUT)/*.d

.PHONY: all clean
