# SPDX-License-Identifier: ISC
#
# Builds the kaiHEN release zip:
#   sdcard/                      copied to the SD card as it is:
#     hbmenu.nro
#     kaihen/bin/ro/main         RO, which the host also reads during
#                                acquisition
#     kaihen/bin/hen/main        kaiHEN
#     kaihen/bin/game/main       nx-hbloader
#     kaihen/bin/attach/subsdk   the attach module that LayeredFS adds to games
#     kaihen/bin/creport/rtld    the rtld that LayeredFS adds to creport
#     kaihen/bootstrap.bin       the native bootstrap, for loaders that read it
#                                from the card (Civ-Autoloader)
#     kaihen/lib/                the shared libraries of dynamically linked
#                                programs
#     kaihen/system.json         those libraries, by devkit package, with
#                                their versions and SHA-256
#     switch/ounceshell/ounceshell.nro
#                                OunceShell, the VitaShell port, in the folder
#                                that holds its settings
#   bootstrap.bin                the same bootstrap; the host reads it during
#                                acquisition
#   licenses/                    the licenses of everything above
#
# The Dockerfile runs this with RELEASE=1 and sets the sources and commits:
#   make -f release/Makefile RELEASE_ZIP=FILE \
#       HBLOADER_URL=... HBLOADER_COMMIT=... HBMENU_URL=... HBMENU_COMMIT=... \
#       OUNCESHELL_URL=... OUNCESHELL_COMMIT=... VERSION=...
# VERSION is the release's version, for kaihen/system.json and creport's
# reports.
DEVKITPRO ?= /opt/devkitpro
RELEASE_ZIP ?= build/kaiHEN.zip
VERSION ?= dev
DEPS := build/release
HBLOADER := $(DEPS)/nx-hbloader
HBMENU := $(DEPS)/nx-hbmenu
OUNCESHELL := $(DEPS)/ounceshell
STAGE := $(DEPS)/zip
LICENSES := $(STAGE)/licenses
# The shared libraries that hbloader looks for in sdmc:/kaihen/lib when a
# dynamically linked program does not bring its own: libounce's runtime
# library and libstdc++ from libounce's package, and from OunceVK's the
# Vulkan driver, the GL library, and the libraries with the names that code
# written for Linux loads with dlopen. They are the packages' NROs, as the
# devkit's image has them.
LIBOUNCE_SHARED := libounce.so.1 libstdc++.so.6
OUNCEVK_SHARED := libouncevk.so.1 libouncevk-gl.so.1 libvulkan.so.1 \
	libEGL.so.1 libGLESv2.so.2 libGL.so.1
SHARED_LIBRARIES := $(addprefix $(DEVKITPRO)/libounce/lib/shared/nro/,$(LIBOUNCE_SHARED)) \
	$(addprefix $(DEVKITPRO)/portlibs/switch2/lib/shared/nro/,$(OUNCEVK_SHARED))
# The same libraries for system-manifest.sh: each devkit package and its files.
comma := ,
empty :=
space := $(empty) $(empty)
SYSTEM_COMPONENTS := libounce=$(subst $(space),$(comma),$(LIBOUNCE_SHARED)) \
	ouncevk=$(subst $(space),$(comma),$(OUNCEVK_SHARED))
# devkitPro's Switch portlibs that hbmenu and OunceShell link, that
# ship a license file.
PORTLIB_LICENSES := $(DEVKITPRO)/portlibs/switch/licenses
PORTLIBS := bzip2 freetype libarchive libconfig libjpeg-turbo libpng libzstd \
	sdl2_image sdl2_ttf zlib

# Checks out one commit of a repository into a folder.
#   $(call checkout,DIR,URL,COMMIT)
define checkout
rm -rf $(1)
git init -q $(1)
git -C $(1) fetch -q --depth=1 $(2) $(3)
git -C $(1) checkout -q FETCH_HEAD
endef

# Copies the licenses of kaiHEN, the programs, and the libraries linked into
# them. The portlibs without a license file (physfs, harfbuzz, SDL 2, libwebp,
# expat, lz4, liblzma, libvorbis, libogg, Oniguruma) have theirs in
# release/licenses, from upstream at the installed versions. libstdc++.so.6
# is GCC's library as a file of its own: its license and the GCC Runtime
# Library Exception are there too.
define copy_licenses
	mkdir -p $(LICENSES)
	cp LICENSE $(LICENSES)/kaiHEN-GPL-2.0.txt
	cp libkaihen/LICENSE $(LICENSES)/libkaihen-ISC.txt
	cp $(HBLOADER)/LICENSE.md $(LICENSES)/nx-hbloader-ISC.md
	cp $(HBMENU)/LICENSE.md $(LICENSES)/nx-hbmenu-ISC.md
	cp $(HBMENU)/switch2/third_party/nanosvg/README.md $(LICENSES)/nanosvg-zlib.md
	cp $(OUNCESHELL)/LICENSE $(LICENSES)/ounceshell-GPL-3.0.txt
	cp $(OUNCESHELL)/switch2/third_party/ftpd/LICENSE $(LICENSES)/ftpd-Unlicense.txt
	cp $(OUNCESHELL)/switch2/resources/NotoSans-OFL.txt $(LICENSES)/notosans-OFL.txt
	cp $(DEVKITPRO)/libounce/licenses/* $(LICENSES)/
	cp -r $(DEVKITPRO)/portlibs/switch2/share/licenses/ouncevk $(LICENSES)/
	for lib in $(PORTLIBS); do \
	    cp -r $(PORTLIB_LICENSES)/switch-$$lib $(LICENSES)/$$lib; \
	done
	cp release/licenses/* $(LICENSES)/
endef

all: $(RELEASE_ZIP)

kaihen:
	$(MAKE) -f Makefile

# kaiHEN's changes to nx-hbloader, applied in name order to the pinned commit.
# hbloader-frame-counter.patch: a frame-rate block, whose address each program
# gets as the ABI entry 'OFPS'; a libounce that knows the key counts its
# pictures there, and Status Monitor reads it through ro:dmnt.
# A changed patch rebuilds hbloader.
HBLOADER_PATCHES := $(sort $(wildcard release/patches/hbloader-*.patch))

$(HBLOADER)/build/clean/main: $(HBLOADER_PATCHES)
	$(call checkout,$(HBLOADER),$(HBLOADER_URL),$(HBLOADER_COMMIT))
	$(foreach patch,$(HBLOADER_PATCHES),git -C $(HBLOADER) apply $(CURDIR)/$(patch) &&) true
	$(MAKE) -C $(HBLOADER)/switch2 -f Makefile.clean \
	    KAIHEN_INCLUDE=$(CURDIR)/libkaihen/include

$(HBMENU)/build/nro/nro/hbmenu.nro:
	$(call checkout,$(HBMENU),$(HBMENU_URL),$(HBMENU_COMMIT))
	$(MAKE) -C $(HBMENU) -f switch2/Makefile

$(OUNCESHELL)/build/switch2/ounceshell.nro:
	$(call checkout,$(OUNCESHELL),$(OUNCESHELL_URL),$(OUNCESHELL_COMMIT))
	$(MAKE) -C $(OUNCESHELL) -f switch2/Makefile

# The zip has three parts:
#   sdcard/        goes to the SD card as it is: the host copies it whole.
#                  The host also reads kaihen/bin/ro/main during acquisition,
#                  and loaders that start from the card (Civ-Autoloader) read
#                  kaihen/bootstrap.bin.
#   bootstrap.bin  the host reads it itself during acquisition.
#   licenses/      the licenses of everything in the zip.
# stage: the zip's contents in $(STAGE) (make sdout copies them onto the card's layout).
stage: kaihen $(HBLOADER)/build/clean/main \
        $(HBMENU)/build/nro/nro/hbmenu.nro $(OUNCESHELL)/build/switch2/ounceshell.nro
	rm -rf $(STAGE)
	mkdir -p $(STAGE)/sdcard/kaihen/bin/ro $(STAGE)/sdcard/kaihen/bin/hen \
		$(STAGE)/sdcard/kaihen/bin/game $(STAGE)/sdcard/kaihen/bin/attach \
		$(STAGE)/sdcard/kaihen/bin/creport \
		$(STAGE)/sdcard/kaihen/lib $(STAGE)/sdcard/switch/ounceshell
	cp bootstrap/build/bootstrap.bin $(STAGE)/bootstrap.bin
	cp bootstrap/build/bootstrap.bin $(STAGE)/sdcard/kaihen/bootstrap.bin
	cp ro/build/main $(STAGE)/sdcard/kaihen/bin/ro/main
	cp $(HBMENU)/build/nro/nro/hbmenu.nro $(STAGE)/sdcard/hbmenu.nro
	cp hen/build/main $(STAGE)/sdcard/kaihen/bin/hen/main
	cp attach/build/subsdk $(STAGE)/sdcard/kaihen/bin/attach/subsdk
	cp creport/build/rtld $(STAGE)/sdcard/kaihen/bin/creport/rtld
	cp $(HBLOADER)/build/clean/main $(STAGE)/sdcard/kaihen/bin/game/main
	cp $(SHARED_LIBRARIES) $(STAGE)/sdcard/kaihen/lib/
	sh release/system-manifest.sh "$(VERSION)" $(STAGE)/sdcard $(SYSTEM_COMPONENTS)
	cp $(OUNCESHELL)/build/switch2/ounceshell.nro $(STAGE)/sdcard/switch/ounceshell/
	$(copy_licenses)

$(RELEASE_ZIP): stage
	mkdir -p $(dir $(abspath $@))
	rm -f $@
	cd $(STAGE) && zip -q -r -X $(abspath $@) .

.PHONY: all kaihen stage
