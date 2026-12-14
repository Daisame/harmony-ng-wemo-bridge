#!/usr/bin/env bash
# Tests on this machine, then builds the Hub package dist/wemo-bridge-<version>.tar.gz
# Toolchain (not in git): mips32--uclibc--stable-2017.05 from toolchains.bootlin.com, unpacked in toolchain/
# sha256 of the download: a75aeb0f82eaeaf1989a7dfdf80219486b5ed1470c29c6f253fbcf824922c29f
set -euo pipefail
cd "$(dirname "$0")"
CC=$(ls "$PWD"/toolchain/*/bin/mips-buildroot-linux-uclibc-gcc)
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
gcc -Wall -Wextra -O1 -g -fsanitize=address,undefined -o "$W/wemod.host" src/wemod.c
python3 test/test_wemod.py "$W/wemod.host"
mkdir -p "$W/pkg/bin" dist
cp manifest.json "$W/pkg/"
"$CC" -Wall -Wextra -Os -s -static -o "$W/pkg/bin/wemod" src/wemod.c
chmod 755 "$W/pkg/bin/wemod"
V=$(python3 -c 'import json;print(json.load(open("manifest.json"))["version"])')
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner -cf - -C "$W/pkg" manifest.json bin | gzip -n -9 > "dist/wemo-bridge-$V.tar.gz"
sha256sum "dist/wemo-bridge-$V.tar.gz"
