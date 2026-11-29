#!/bin/sh
# SPDX-License-Identifier: ISC
#
# Writes sdcard/kaihen/system.json: the shared libraries that this release
# installs to sdmc:/kaihen/lib, by the devkit package that each comes from,
# with every file's SHA-256 and size. Every kaiHEN console has these
# libraries, so a dynamically linked program can rely on them.
#
# A package manager on the console reads the file to know which libraries are
# the system's and must not be installed or removed as packages, and which
# versions are there. The host's launch tool reads it to keep a newer set on
# the SD card when it starts an older release.
#
#   system-manifest.sh VERSION SDCARD COMPONENT=FILE,FILE... ...
#
# VERSION is the kaiHEN release. SDCARD is the staged sdcard/ folder, which
# already has the files in kaihen/lib. A COMPONENT is a devkit package name;
# its version is the installed package's, or "unknown" outside the devkit's
# image.
set -eu

version="${1:?usage: system-manifest.sh VERSION SDCARD COMPONENT=FILES...}"
sdcard="${2:?usage: system-manifest.sh VERSION SDCARD COMPONENT=FILES...}"
shift 2

package_version() {
    if command -v dkp-pacman > /dev/null 2>&1; then
        dkp-pacman -Q "$1" 2> /dev/null | cut -d' ' -f2 | grep . || echo unknown
    else
        echo unknown
    fi
}

{
    printf '{\n  "version": "%s",\n  "components": [\n' "$version"
    first_component=1
    for component in "$@"; do
        name="${component%%=*}"
        files="${component#*=}"
        [ "$first_component" = 1 ] || printf ',\n'
        first_component=0
        printf '    {\n      "name": "%s",\n      "version": "%s",\n      "files": [\n' \
            "$name" "$(package_version "$name")"
        first_file=1
        for file in $(echo "$files" | tr ',' ' '); do
            path="kaihen/lib/$file"
            [ -f "$sdcard/$path" ] || { echo "system-manifest: $sdcard/$path is missing" >&2; exit 1; }
            [ "$first_file" = 1 ] || printf ',\n'
            first_file=0
            printf '        {"path": "%s", "sha256": "%s", "size": %s}' "$path" \
                "$(sha256sum "$sdcard/$path" | cut -d' ' -f1)" "$(wc -c < "$sdcard/$path" | tr -d ' ')"
        done
        printf '\n      ]\n    }'
    done
    printf '\n  ]\n}\n'
} > "$sdcard/kaihen/system.json"
