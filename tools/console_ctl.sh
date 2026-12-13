#!/usr/bin/env bash
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Al-Quran - launch/close this title through elfldr on :9021.
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The controllers in tools/ps5-controllers are compiled with the title ID
# baked in and sent to ps5-payload-elfldr; each ELF does exactly one thing to
# exactly one title. Usage: tools/console_ctl.sh launch|close

set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
[[ -f "$root/.env" ]] && . "$root/.env"
host=${PS5_HOST:-192.168.1.100}
elf_port=${ELF_PORT:-9021}
mode=${1:-launch}

title_id=$(python3 - "$root/sce_sys/param.json" <<'PY'
import re, sys
print(re.search(r'"titleId"\s*:\s*"([^"]+)"', open(sys.argv[1], encoding="utf-8").read()).group(1))
PY
)

sdk="$root/.deps/native/ps5-payload-sdk"
clang="$sdk/bin/prospero-clang"
[[ -x "$clang" ]] || clang="$PS5_PAYLOAD_SDK/bin/prospero-clang"
[[ -x "$clang" ]] || { echo "prospero-clang not found (make opengl builds the SDK)" >&2; exit 2; }

out="$root/build/controllers/$mode-$title_id.elf"
mkdir -p "$(dirname "$out")"
libs=(-lSceSystemService)
[[ "$mode" == launch ]] && libs+=(-lSceUserService)
"$clang" -Wall -Werror -DBOOTSTRAP_TITLE_ID="\"${title_id}\"" \
    "${libs[@]}" -o "$out" "$root/tools/ps5-controllers/$mode.c"

# ncat on this host has no -q; send the whole ELF, then close cleanly.
PS5_HOST="$host" PS5_PORT="$elf_port" CTRL="$out" python3 <<'PY'
import os, socket, sys
host = os.environ["PS5_HOST"]
port = int(os.environ["PS5_PORT"])
data = open(os.environ["CTRL"], "rb").read()
with socket.create_connection((host, port), timeout=15) as sock:
    sock.sendall(data)
    sock.shutdown(socket.SHUT_WR)
    sock.settimeout(5)
    try:
        sock.recv(4096)  # elfldr may echo a verdict; ignore it
    except (socket.timeout, ConnectionResetError):
        pass
print(f"sent {len(data)} bytes to {host}:{port}")
PY
echo "sent: $mode $title_id -> ${host}:${elf_port}"