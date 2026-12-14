#!/usr/bin/env python3
# Al-Quran - The Noble Quran PS5.
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Download everyayah.com recitation audio for every reciter, per verse.

The audio is dataset, not source: it lives OUTSIDE the repo (default
/home/obo/playground/ps5_dev/quran-audio) so git never syncs it. Layout:

    <root>/<everyayah folder>/SSSAAA.mp3     e.g. 001001.mp3 .. 114023.mp3
    <root>/<everyayah folder>/manifest.csv   verse,bytes,sha256

The manifest is the drift guard for the word-highlight alignment packs:
each verse's byte size is pinned here, and a future aligner (or the app)
can tell whether the streamed audio still matches what was aligned.

Resumable: a verse is skipped when its file exists and matches the
manifest's recorded size. Re-run after any interruption.
"""

import argparse
import csv
import hashlib
import os
import sqlite3
import threading
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor, as_completed

# (reciter id, everyayah folder) — mirrors src/app/recitation.hpp exactly.
RECITERS = [
    ("yasser", "Yasser_Ad-Dussary_128kbps"),
    ("basit", "Abdul_Basit_Murattal_192kbps"),
    ("alafasy", "Alafasy_128kbps"),
    ("sudais", "Abdurrahmaan_As-Sudais_192kbps"),
    ("husary", "Husary_128kbps"),
    ("minshawi", "Minshawy_Murattal_128kbps"),
    ("muaiqly", "MaherAlMuaiqly128kbps"),
    ("ayyoub", "Muhammad_Ayyoub_128kbps"),
    ("rifai", "Hani_Rifai_192kbps"),
    ("shuraym", "Saood_ash-Shuraym_128kbps"),
    ("shaatree", "Abu_Bakr_Ash-Shaatree_128kbps"),
    ("abdulkareem", "Muhammad_AbdulKareem_128kbps"),
    ("alqatami", "Nasser_Alqatami_128kbps"),
    ("alqasim", "Muhsin_Al_Qasim_192kbps"),
    ("yassin", "Sahl_Yassin_128kbps"),
]

MANIFEST_FIELDS = ("verse", "bytes", "sha256")


def bar_line(reciter_id, done, total, bytes_done, elapsed):
    """One progress line: block bar, percent, speed and ETA.

    Periodic plain lines (not a \\r redraw) so the same output stays
    readable in the pipeline log file as well as on the terminal.
    """
    filled = int(done * 24 / total) if total else 0
    bar = "#" * filled + "-" * (24 - filled)
    mb = bytes_done / 1048576
    rate = mb / elapsed if elapsed > 0 else 0.0
    remaining = total - done
    eta = remaining / (done / elapsed) if elapsed > 0 and done else 0
    eta_s = f"{int(eta // 60)}m{int(eta % 60):02d}s" if eta else "--"
    return (f"[{reciter_id}] [{bar}] {done}/{total} ({done * 100 // max(total, 1)}%) "
            f"{mb:.0f} MB @ {rate:.1f} MB/s ETA {eta_s}")


def verse_counts(db_path):
    """Ayah count per surah, from the reading database (sura/aya columns)."""
    rows = sqlite3.connect(db_path).execute(
        "SELECT sura, COUNT(*) FROM ayahs GROUP BY sura ORDER BY sura")
    return [(sura, count) for sura, count in rows]


def load_manifest(path):
    """verse -> (bytes, sha256), for resume skipping."""
    sizes = {}
    if not os.path.exists(path):
        return sizes
    with open(path, newline="") as handle:
        for row in csv.DictReader(handle):
            try:
                sizes[row["verse"]] = (int(row["bytes"]), row["sha256"])
            except (KeyError, ValueError):
                continue
    return sizes


def fetch(url, dest, retries=3):
    for attempt in range(retries):
        try:
            request = urllib.request.Request(
                url, headers={"User-Agent": "quran-audio-sync/1.0 (offline alignment dataset)"})
            with urllib.request.urlopen(request, timeout=60) as response:
                payload = response.read()
            data: bytes = payload if isinstance(payload, bytes) else b""
            if not data:
                raise ValueError("empty body")
            tmp = dest + ".part"
            with open(tmp, "wb") as handle:
                handle.write(data)
            os.replace(tmp, dest)
            return data
        except Exception:
            if attempt == retries - 1:
                raise
            time.sleep(2 ** attempt)
    raise RuntimeError(f"unreachable: fetch exhausted retries for {url}")


def download_reciter(reciter_id, folder, counts, root, workers, log):
    dest_dir = os.path.join(root, folder)
    os.makedirs(dest_dir, exist_ok=True)
    manifest_path = os.path.join(dest_dir, "manifest.csv")
    rows = load_manifest(manifest_path)

    todo = []
    for sura, ayah_count in counts:
        for aya in range(1, ayah_count + 1):
            verse = f"{sura:03d}{aya:03d}"
            path = os.path.join(dest_dir, f"{verse}.mp3")
            if os.path.exists(path):
                size = os.path.getsize(path)
                if verse in rows and rows[verse][0] == size:
                    continue
                # An interrupted run left the file without a manifest row;
                # .part + rename makes presence mean complete, so adopt it
                # (hash once, local IO) instead of re-downloading.
                with open(path, "rb") as handle:
                    rows[verse] = (size, hashlib.sha256(handle.read()).hexdigest())
                continue
            todo.append((verse, path))

    log(f"[{reciter_id}] {len(todo)} of {sum(c for _, c in counts)} verses to fetch")

    lock = threading.Lock()
    done = 0
    bytes_done = 0
    run_started = time.time()
    errors = []

    def work(item):
        verse, path = item
        url = f"https://everyayah.com/data/{folder}/{verse}.mp3"
        data = fetch(url, path)
        return (verse, len(data), hashlib.sha256(data).hexdigest())

    with ThreadPoolExecutor(max_workers=workers) as pool:
        futures = {pool.submit(work, item): item for item in todo}
        for future in as_completed(futures):
            try:
                verse, size, digest = future.result()
            except Exception as exc:  # keep going; report at the end
                errors.append((futures[future][0], repr(exc)))
                continue
            with lock:
                rows[verse] = (size, digest)
                done += 1
                bytes_done += size
                if done % 100 == 0:
                    log(bar_line(reciter_id, done, len(todo), bytes_done,
                                 time.time() - run_started))
                # Flush the manifest mid-run, not just at the end: a crash or
                # a power cut mid-reciter must leave resume state behind, so
                # the next run skips everything already on disk instead of
                # re-fetching it.
                if done % 500 == 0:
                    with open(manifest_path, "w", newline="") as handle:
                        writer = csv.writer(handle)
                        writer.writerow(MANIFEST_FIELDS)
                        for v in sorted(rows):
                            writer.writerow((v, rows[v][0], rows[v][1]))

    # Rewrite the manifest whole so resume state is exact and the unordered
    # output from as_completed does not matter.
    with open(manifest_path, "w", newline="") as handle:
        writer = csv.writer(handle)
        writer.writerow(MANIFEST_FIELDS)
        for verse in sorted(rows):
            size, digest = rows[verse]
            writer.writerow((verse, size, digest))

    missing = [verse for verse, _ in todo
               if not os.path.exists(os.path.join(dest_dir, f"{verse}.mp3"))]
    log(f"[{reciter_id}] done: {len(rows)} fetched, {len(missing)} missing"
        + (f" e.g. {missing[:5]}" if missing else ""))
    return len(rows), missing


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default="/home/obo/playground/ps5_dev/quran-audio",
                        help="dataset directory (outside the repo)")
    parser.add_argument("--db", default="assets/quran.db",
                        help="reading database holding the ayah counts")
    parser.add_argument("--reciters", default="", help="comma-separated reciter ids to limit the run")
    parser.add_argument("--workers", type=int, default=6)
    args = parser.parse_args()

    def log(message):
        print(message, flush=True)

    counts = verse_counts(args.db)
    total_verses = sum(c for _, c in counts)
    log(f"dataset root {args.root}; {total_verses} verses per reciter")

    selected = RECITERS
    if args.reciters:
        wanted = {item.strip() for item in args.reciters.split(",")}
        selected = [entry for entry in RECITERS if entry[0] in wanted]

    started = time.time()
    for reciter_id, folder in selected:
        fetched, missing = download_reciter(reciter_id, folder, counts,
                                            args.root, args.workers, log)
    elapsed = time.time() - started
    log(f"all reciters finished in {elapsed / 60:.1f} min")


if __name__ == "__main__":
    main()