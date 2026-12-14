#!/usr/bin/env bash
# Al-Quran - The Noble Quran PS5.
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Unattended dataset pipeline: for every reciter, download the everyayah.com
# audio, force-align word timings offline, and write the sync pack the app
# loads. Everything lands in its final home so nothing needs hand-moving:
#
#   <audio root>/<folder>/SSSAAA.mp3 + manifest.csv   (quran-audio, outside repo)
#   <align root>/<reciter>/timings.json               (quran-align, outside repo)
#   <repo>/assets/sync/<reciter>.txt                  (the shipped pack)
#
# Resumable at every step: the downloader skips verses already on disk and
# matching the manifest, the aligner skips verses already in timings.json,
# and re-running the script after any interruption picks up where it stopped.
# Run it under systemd-inhibit so the machine stays awake for the ~30 h run.
set -u

REPO="$(cd "$(dirname "$0")/.." && pwd)"
AUDIO_ROOT="${AUDIO_ROOT:-/home/obo/playground/ps5_dev/quran-audio}"
ALIGN_ROOT="${ALIGN_ROOT:-/home/obo/playground/ps5_dev/quran-align}"
LOG="${LOG:-/home/obo/playground/ps5_dev/quran-pipeline.log}"

# faster-whisper needs the pip-installed CUDA runtimes on the loader path.
SP="$(python3 -c 'import sysconfig; print(sysconfig.get_paths()["purelib"])')"
export LD_LIBRARY_PATH="$SP/nvidia/cublas/lib:$SP/nvidia/cudnn/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

log() { echo "[$(date -u '+%F %T')] $*"; }
# Plain echo: the launcher redirects stdout into $LOG. Teeing as well would
# append every line twice (seen 2026-12-14 when relaunching with >>$LOG).

# (reciter id, everyayah folder) — mirrors src/app/recitation.hpp.
# Read line-by-line: word-splitting would tear each pair into two items.
RECITERS="
yasser Yasser_Ad-Dussary_128kbps
basit Abdul_Basit_Murattal_192kbps
alafasy Alafasy_128kbps
sudais Abdurrahmaan_As-Sudais_192kbps
husary Husary_128kbps
minshawi Minshawy_Murattal_128kbps
muaiqly MaherAlMuaiqly128kbps
ayyoub Muhammad_Ayyoub_128kbps
rifai Hani_Rifai_192kbps
shuraym Saood_ash-Shuraym_128kbps
shaatree Abu_Bakr_Ash-Shaatree_128kbps
abdulkareem Muhammad_AbdulKareem_128kbps
alqatami Nasser_Alqatami_128kbps
alqasim Muhsin_Al_Qasim_192kbps
yassin Sahl_Yassin_128kbps
"

log "pipeline start: audio=$AUDIO_ROOT align=$ALIGN_ROOT repo=$REPO"

while read -r id folder; do
    [ -z "$id" ] && continue

    timings="$ALIGN_ROOT/$id/timings.json"
    pack="$REPO/assets/sync/$id.txt"
    aligned=0
    if [ -f "$timings" ] && [ -f "$pack" ]; then
        verses=$(python3 -c "import json,sys; print(len(json.load(open(sys.argv[1]))))" "$timings" 2>/dev/null || echo 0)
        [ "$verses" -ge 6236 ] && aligned=1
    fi
    if [ "$aligned" -eq 1 ]; then
        log "[$id] already aligned ($verses verses) and packed; skipping"
        continue
    fi

    log "[$id] downloading audio ..."
    python3 "$REPO/tools/audio_download.py" --root "$AUDIO_ROOT" \
        --db "$REPO/assets/quran.db" --reciters "$id" >>"$LOG" 2>&1 \
        || log "[$id] download step exited nonzero; aligner will report gaps"

    log "[$id] aligning timings ..."
    python3 "$REPO/tools/audio_align.py" --root "$AUDIO_ROOT" \
        --db "$REPO/assets/quran.db" --reciter "$id" --folder "$folder" \
        --out "$ALIGN_ROOT" >>"$LOG" 2>&1 \
        || log "[$id] align step exited nonzero; pack step will score what exists"

    log "[$id] writing sync pack ..."
    (cd "$REPO" && python3 tools/audio_pack.py --reciter "$id" --folder "$folder" \
        --align "$ALIGN_ROOT" --audio "$AUDIO_ROOT" --out "$REPO/assets/sync" \
        >>"$LOG" 2>&1) || log "[$id] pack step exited nonzero"
    log "[$id] complete"
done <<< "$RECITERS"

log "pipeline finished"