#!/usr/bin/env bash
# Noble Quran - builds the self-update helper payload (self-updater.elf).
# Derived from ps5-native-app-boilerplate's self-update kit - Copyright (C) 2026 BlackBearReloaded
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The helper is what the console's payload loader starts after the app has
# closed: it swaps the new files in and posts the system notification ("... was
# updated to X. Open it again."). It is built from the vendored Prospero Store
# self-update kit (GPL-3.0-or-later, the same licence as the app) and ships
# inside the app folder, so a release zip carries it and an updated copy can
# update itself again.
set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
bash "$root/tools/setup-native-dependencies.sh" >/dev/null

sdk_root="$root/.deps/native/ps5-payload-sdk"
[[ -f $sdk_root/toolchain/prospero.mk ]] || {
    echo "missing payload SDK toolchain: $sdk_root/toolchain/prospero.mk" >&2
    exit 2
}

make -C "$root/tooling/self-update-helper" PS5_PAYLOAD_SDK="$sdk_root" -j"$(nproc)" "$@"