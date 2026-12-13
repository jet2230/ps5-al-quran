#!/usr/bin/env bash
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Al-Quran - publish dist/<TITLE_ID>_noblequranps5 over the console's HTTP file manager.
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The PS5 Web File Manager on :8888 is the primary deploy route on this
# console (FTP :2121 is not part of the setup). Every file is uploaded with
# one prepare + one upload-file call, exactly like the EVO Player protocol;
# eboot.bin and sce_sys/param.json are published last so a half-finished
# deploy never looks like a ready title.

set -euo pipefail

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
[[ -f "$root/.env" ]] && . "$root/.env"
host=${PS5_HOST:-192.168.1.100}
port=${WFM_PORT:-8888}
title_id=$(python3 -c "import json;print(json.load(open('$root/sce_sys/param.json'))['titleId'])" 2>/dev/null \
    || python3 - "$root/sce_sys/param.json" <<'PY'
import json, sys
text = open(sys.argv[1], encoding="utf-8").read()
import re
print(re.search(r'"titleId"\s*:\s*"([^"]+)"', text).group(1))
PY
)
source_dir="$root/dist/${title_id}_noblequranps5"
target="/data/homebrew/${title_id}_noblequranps5"

[[ -d "$source_dir" ]] || { echo "missing app folder: $source_dir (run make app)" >&2; exit 2; }

# A running title keeps eboot.bin mapped and the file manager then refuses to
# open it for writing; close it first and let the caller relaunch.
"$root/tools/console_ctl.sh" close >/dev/null 2>&1 || true

PS5_HOST="$host" PS5_PORT="$port" TARGET="$target" SRC="$source_dir" python3 <<'PY'
import hashlib, json, os, sys, time, urllib.parse, urllib.request

host = os.environ["PS5_HOST"]
base = f"http://{host}:{os.environ.get('PS5_PORT', '8888')}"
target = os.environ["TARGET"]
src = os.environ["SRC"]

# Publish the marker files last: a half-finished deploy must never look ready.
rels = []
for dirpath, _dirnames, filenames in os.walk(src):
    for name in filenames:
        full = os.path.join(dirpath, name)
        rel = os.path.relpath(full, src)
        rels.append(rel)
last = {"eboot.bin", os.path.join("sce_sys", "param.json")}
rels.sort(key=lambda r: (r in last, r))

def post_form(path, fields):
    data = urllib.parse.urlencode(fields).encode()
    req = urllib.request.Request(base + path, data=data,
        headers={"Content-Type": "application/x-www-form-urlencoded"})
    for attempt in range(4):
        try:
            return json.loads(urllib.request.urlopen(req, timeout=15).read())
        except urllib.error.HTTPError as err:
            # The file manager runs one task at a time; a lingering task from
            # an aborted run clears on its own within a second.
            if err.code == 409 and attempt < 3:
                time.sleep(1.0)
                continue
            raise
    raise RuntimeError("unreachable")

def ensure_base():
    # /api/mkdir reads the URL query string only (never the POST body), and
    # upload's ensure_parent_dirs creates folders below the base, not the base.
    query = urllib.parse.urlencode({"path": target.rsplit("/", 1)[0],
                                    "name": target.rsplit("/", 1)[1]})
    try:
        out = json.loads(urllib.request.urlopen(base + "/api/mkdir?" + query,
                                                timeout=15).read())
        if not out.get("ok"):
            print(f"  mkdir {target}: {out.get('error')}")
    except urllib.error.HTTPError as err:
        if err.code not in (400, 500):  # 400/500: missing name or already there
            raise

ensure_base()

def put(rel):
    full = os.path.join(src, rel)
    size = os.path.getsize(full)
    # The file manager creates the folders BELOW the prepare path (parents of
    # rel, never of path), so every file goes to the existing base with its
    # full relative path as rel.
    form = {"path": target, "src": os.path.basename(rel), "total": size,
            "count": 1, "rels": rel, "sizes": size,
            "overwrite": 1}
    for attempt in range(3):
        task = post_form("/api/upload/prepare", form)["task_id"]
        with open(full, "rb") as handle:
            body = handle.read()
        req = urllib.request.Request(base + "/api/upload-file", data=body,
            headers={"Content-Type": "application/octet-stream",
                     "X-WFM-Task-ID": task,
                     "X-WFM-Path": urllib.parse.quote(target, safe=""),
                     "X-WFM-Rel": urllib.parse.quote(rel, safe=""),
                     "X-WFM-Size": str(size),
                     "X-WFM-Overwrite": "1"})
        try:
            urllib.request.urlopen(req, timeout=120).read()
            break
        except urllib.error.HTTPError as err:
            # A 500 here is a task race (a delete still finishing, or the
            # size probe hitting a file mid-write); a fresh task clears it.
            if err.code == 500 and attempt < 2:
                time.sleep(1.5)
                continue
            raise
    print(f"  put {rel} ({size} bytes)")

for rel in rels:
    put(rel)

# Verify the marker eboot by hash round-trip.
eboot = os.path.join(src, "eboot.bin")
digest = hashlib.sha256(open(eboot, "rb").read()).hexdigest()
task = post_form("/api/download/prepare", {"paths": f"{target}/eboot.bin"})["task_id"]
req = urllib.request.Request(f"{base}/api/download?id={task}")
remote = urllib.request.urlopen(req, timeout=120).read()
remote_digest = hashlib.sha256(remote).hexdigest()
if remote_digest != digest:
    sys.exit(f"eboot.bin mismatch: local {digest} remote {remote_digest}")
print(f"deployed {len(rels)} files to {target}; eboot.bin sha256 verified")
PY