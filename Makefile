# SPDX-License-Identifier: GPL-2.0-only
# Builds kaiHEN with the Switch 2 devkit:
#   ro/build/main                 RO
#   hen/build/main                HEN
#   bootstrap/build/bootstrap.bin the native bootstrap
#   attach/build/subsdk           the attach module that LayeredFS adds to games
#   creport/build/rtld            the rtld that LayeredFS adds to creport
#   libkaihen/build/            the homebrew API library the devkit ships
#
#   make                     with an installed devkit ($DEVKITPRO/libounce)
#   make LIBOUNCE=DIR     with a libounce build (a checkout's nx folder,
#                            after `make SWITCH2=1 lib/libounce_core.a` there)
# The Dockerfile runs this in the devkit's image.
DEVKITPRO ?= /opt/devkitpro
LIBOUNCE ?= $(DEVKITPRO)/libounce
export DEVKITPRO LIBOUNCE

COMPONENTS := libkaihen ro hen bootstrap attach creport

all: $(COMPONENTS)

$(COMPONENTS):
	$(MAKE) -C $@

# make sdout: everything a console needs, laid out as the SD card's root, so the
# contents of sdout/ can be copied straight onto the card (merging with what is
# there), built natively with the installed devkit (no Docker):
#   kaihen/bin/ro/main, kaihen/bin/hen/main, kaihen/bin/attach/subsdk,
#   kaihen/bin/creport/rtld
#                          built here
#   kaihen/bin/game/main   nx-hbloader, at the commit the Dockerfile pins, with
#                          release/patches/hbloader-*.patch applied (fetched and
#                          built once, into build/release/nx-hbloader)
#   kaihen/bootstrap.bin   the native bootstrap, which Civ-Autoloader reads
# and, from the kaiHEN release zip BASE_ZIP (downloaded once from BASE_URL into
# build/release/, or a local file: make sdout BASE_ZIP=path/to/kaiHEN.zip):
#   hbmenu.nro, switch/ounceshell/ounceshell.nro
#   kaihen/lib/            the shared libraries of dynamically linked programs
#   kaihen/system.json     those libraries, with their versions and SHA-256
#   kaihen/licenses/       the zip's licenses/
# Those are not built here: hbmenu and OunceShell need devkitPro's Switch portlibs
# (libconfig, freetype, SDL2 ...) and the libraries come from the devkit's packages,
# which the release build (release/Makefile, run by the Dockerfile) has.
SDOUT ?= sdout
HBLOADER_URL ?= $(shell sed -n 's/^ARG HBLOADER_URL=//p' Dockerfile)
HBLOADER_COMMIT ?= $(shell sed -n 's/^ARG HBLOADER_COMMIT=//p' Dockerfile)
HBLOADER_MAIN := build/release/nx-hbloader/build/clean/main
BASE_VERSION ?= 20261201.1
BASE_URL ?= https://github.com/ouncebrew/kaihen/releases/download/$(BASE_VERSION)/kaiHEN-$(BASE_VERSION).zip
BASE_ZIP ?= build/release/kaiHEN-$(BASE_VERSION).zip
BASE_DIR := build/release/base

# hbloader is rebuilt when one of kaiHEN's patches to it changes (release/Makefile).
$(HBLOADER_MAIN): $(wildcard release/patches/hbloader-*.patch) | libkaihen
	$(MAKE) -f release/Makefile $(HBLOADER_MAIN) \
		HBLOADER_URL=$(HBLOADER_URL) HBLOADER_COMMIT=$(HBLOADER_COMMIT)

build/release/kaiHEN-%.zip:
	mkdir -p $(dir $@)
	curl -fL --retry 3 -o $@.part $(BASE_URL)
	mv $@.part $@

sdout: all $(HBLOADER_MAIN) $(BASE_ZIP)
	rm -rf $(SDOUT) $(BASE_DIR)
	mkdir -p $(BASE_DIR)
	unzip -q $(BASE_ZIP) -d $(BASE_DIR)
	test -f $(BASE_DIR)/sdcard/hbmenu.nro && test -d $(BASE_DIR)/sdcard/kaihen/lib || \
		{ echo "$(BASE_ZIP) is not a kaiHEN release zip (no sdcard/hbmenu.nro, sdcard/kaihen/lib)"; exit 1; }
	mkdir -p $(SDOUT)
	cp -R $(BASE_DIR)/sdcard/. $(SDOUT)/
	cp -R $(BASE_DIR)/licenses $(SDOUT)/kaihen/licenses
	mkdir -p $(SDOUT)/kaihen/bin/ro $(SDOUT)/kaihen/bin/hen $(SDOUT)/kaihen/bin/attach \
		$(SDOUT)/kaihen/bin/creport $(SDOUT)/kaihen/bin/game
	cp ro/build/main $(SDOUT)/kaihen/bin/ro/main
	cp hen/build/main $(SDOUT)/kaihen/bin/hen/main
	cp attach/build/subsdk $(SDOUT)/kaihen/bin/attach/subsdk
	cp creport/build/rtld $(SDOUT)/kaihen/bin/creport/rtld
	cp $(HBLOADER_MAIN) $(SDOUT)/kaihen/bin/game/main
	cp bootstrap/build/bootstrap.bin $(SDOUT)/kaihen/bootstrap.bin
	rm -rf $(BASE_DIR)

# LayeredFS is built by HEN's Makefile (its resident images), so it is not one
# of the components, but it is cleaned with them.
clean:
	for component in $(COMPONENTS); do $(MAKE) -C $$component clean; done
	$(MAKE) -C layeredfs clean LIBOUNCE_NX=$(abspath $(LIBOUNCE))
	rm -rf $(SDOUT) build/release

.PHONY: all clean sdout $(COMPONENTS)
