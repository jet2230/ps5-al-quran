#!/usr/bin/env bash
# Al-Quran - The Noble Quran PS5.
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# One-shot launcher for the reciter audio pipeline: download everyayah.com
# audio for all 15 reciters, force-align word timings offline, write the
# sync packs. Resumable — re-run after any interruption and it picks up
# where it stopped (already-downloaded verses are adopted, aligned reciters
# are skipped). Progress prints here and appends to the pipeline log.
#
# The systemd-inhibit wrapper keeps the machine awake for the ~30 h run;
# drop it if you would rather manage sleep yourself.
set -u

REPO="$(cd "$(dirname "$0")" && pwd)"
LOG="${LOG:-/home/obo/playground/ps5_dev/quran-pipeline.log}"

cd "$REPO"
systemd-inhibit --what=sleep --who=quran-audio-pipeline --why=reciter-alignment \
    bash tools/audio_pipeline.sh 2>&1 | tee -a "$LOG"
status=${PIPESTATUS[0]}

# The whole point of the inhibitor was to stay awake for the run; once the
# run is over, put the machine to sleep instead of idling awake for hours.
# Only on a clean finish — a crashed or interrupted run should leave the
# machine alone so the next attempt can start straight away.
if [ "$status" -eq 0 ]; then
    echo "pipeline finished; suspending the machine ..."
    systemctl suspend || loginctl suspend ||
        echo "suspend failed: no session agent answered; machine left awake"
else
    echo "pipeline exited with status $status; machine left awake"
fi