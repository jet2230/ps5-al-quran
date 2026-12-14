#!/usr/bin/env python3
# Al-Quran - The Noble Quran PS5.
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turn a reciter's alignment output into an in-app sync pack.

Reads the worker's timings.json (verse -> score, duration, per-word ms spans)
plus the download manifest's byte sizes and hashes, and writes the flat pack
the reader parses: one verse per line,

    key score dur_ms bytes sha8 s0 e0 s1 e1 ...

The bytes/sha8 pair is the drift guard: the player compares the file it is
streaming against the aligned bytes and skips the pack timings for a verse
whose audio is not the one that was aligned. Lives in the repo under
assets/sync/ so it ships with the app; the big inputs (audio, timings.json)
stay outside.

Usage: python3 tools/audio_pack.py --reciter yasser
"""

import argparse
import csv
import json
import os

ROOT = "/home/obo/playground/ps5_dev"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reciter", default="yasser")
    parser.add_argument("--folder", default="Yasser_Ad-Dussary_128kbps")
    parser.add_argument("--align", default=os.path.join(ROOT, "quran-align"))
    parser.add_argument("--audio", default=os.path.join(ROOT, "quran-audio"))
    parser.add_argument("--out", default="assets/sync")
    parser.add_argument("--revision", type=int, default=1)
    args = parser.parse_args()

    timings_path = os.path.join(args.align, args.reciter, "timings.json")
    manifest_path = os.path.join(args.audio, args.folder, "manifest.csv")
    with open(timings_path) as handle:
        timings = json.load(handle)
    manifest = {}
    with open(manifest_path, newline="") as handle:
        for row in csv.DictReader(handle):
            manifest[row["verse"]] = (int(row["bytes"]), row["sha256"])

    os.makedirs(args.out, exist_ok=True)
    out_path = os.path.join(args.out, f"{args.reciter}.txt")
    missing = 0
    with open(out_path, "w") as handle:
        handle.write(f"# reciter={args.reciter} rev={args.revision} verses={len(timings)}\n")
        for verse in sorted(timings):
            entry = timings[verse]
            if verse not in manifest:
                missing += 1
                continue
            size, digest = manifest[verse]
            words = entry["words"]
            spans = []
            for word in words:
                spans.append(f"{round(word['s'] * 1000)} {round(word['e'] * 1000)}")
            handle.write(
                f"{verse} {entry['score']:.3f} {round(entry['dur'] * 1000)} {size} "
                f"{digest[:8]} {' '.join(spans)}\n")
    print(f"wrote {out_path}: {len(timings) - missing} verses, {missing} without manifest")


if __name__ == "__main__":
    main()