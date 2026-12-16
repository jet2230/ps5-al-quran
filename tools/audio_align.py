#!/usr/bin/env python3
# Al-Quran - The Noble Quran PS5.
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# Copyright (C) 2026 Al-Quran contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Per-verse forced-alignment worker: word timings for the highlight feature.

Reads the local everyayah dataset (tools/audio_download.py) and the Uthmani
text from the reading database, runs faster-whisper with word timestamps over
each verse's audio, and maps whisper's tokens onto OUR words (the Uthmani
text is what gets highlighted, and its orthography differs from whisper's
spelling). The mapping is a small Needleman-Wunsch pass with a
character-similarity substitution cost, so an Uthmani spelling gap does not
break a word's timing.

Output per reciter: <out>/<reciter>/timings.json
    {verse: {"dur": seconds, "score": 0..1, "words": [{i, s, e} per word]}}
`score` is the share of our words that got a confident timing; verses below
the threshold are left to the runtime estimate in the app.

Usage:
    python3 tools/audio_align.py --reciter yasser --limit 3   # sample first
    python3 tools/audio_align.py --reciter yasser             # full reciter
"""

import argparse
import difflib
import json
import os
import re
import sqlite3
import time

DIACRITICS = re.compile(r"[\u064B-\u0652\u0670\u0640\u0653-\u0655\u06D6-\u06ED\u06DF-\u06E4\u06E7-\u06EE]")
ALIF_VARIANTS = str.maketrans({"آ": "ا", "أ": "ا", "إ": "ا", "ٱ": "ا"})


def normalize(word):
    """Strip recitation-only marks and alif variants so Uthmani and whisper
    spellings of the same word compare equal."""
    word = DIACRITICS.sub("", word).translate(ALIF_VARIANTS)
    word = word.replace("ة", "ه").replace("ى", "ي")
    return re.sub(r"\s+", "", word)


def our_words(text):
    return [w for w in text.split(" ") if w]


def similarity(a, b):
    if a == b:
        return 1.0
    return difflib.SequenceMatcher(None, a, b).ratio()


def align(ours, theirs, times):
    """Needleman-Wunsch over the two word lists. `theirs` holds normalised
    whisper words and `times` their (start, end) seconds; returns a per-our-word
    (start, end) or None, plus the confident-match score."""
    n, m = len(ours), len(theirs)
    cost = [[0.0] * (m + 1) for _ in range(n + 1)]
    for i in range(1, n + 1):
        cost[i][0] = float(i)
    for j in range(1, m + 1):
        cost[0][j] = float(j)
    for i in range(1, n + 1):
        for j in range(1, m + 1):
            sub = cost[i - 1][j - 1] + (1.0 - similarity(ours[i - 1], theirs[j - 1]))
            gap_ours = cost[i - 1][j] + 1.0
            gap_theirs = cost[i][j - 1] + 1.0
            cost[i][j] = min(sub, gap_ours, gap_theirs)
    timings = [None] * n
    i, j = n, m
    matched = 0
    while i > 0 and j > 0:
        sim = similarity(ours[i - 1], theirs[j - 1])
        sub = cost[i - 1][j - 1] + (1.0 - sim)
        if abs(cost[i][j] - sub) < 1e-9:
            if sim >= 0.5:
                timings[i - 1] = times[j - 1]
                matched += 1
            i -= 1
            j -= 1
        elif abs(cost[i][j] - (cost[i - 1][j] + 1.0)) < 1e-9:
            i -= 1
        else:
            j -= 1
    # Fill gaps between confident timings by even split of the span.
    score = matched / n if n else 0.0
    return timings, score


def fill_gaps(timings, count):
    for i in range(count):
        if timings[i] is None:
            prev = next((timings[k] for k in range(i - 1, -1, -1) if timings[k]), None)
            nxt = next((timings[k] for k in range(i + 1, count) if timings[k]), None)
            if prev and nxt:
                timings[i] = (prev[1], min(prev[1] + 0.2, nxt[0]))
            elif prev:
                timings[i] = (prev[1], prev[1] + 0.2)
            elif nxt:
                timings[i] = (max(nxt[0] - 0.2, 0.0), nxt[0])
    return timings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default="/home/obo/playground/ps5_dev/quran-audio")
    parser.add_argument("--db", default="assets/quran.db")
    parser.add_argument("--reciter", default="yasser")
    parser.add_argument("--folder", default="Yasser_Ad-Dussary_128kbps")
    parser.add_argument("--out", default="/home/obo/playground/ps5_dev/quran-align")
    parser.add_argument("--model", default="large-v3")
    parser.add_argument("--limit", type=int, default=0, help="only the first N verses")
    parser.add_argument("--min-score", type=float, default=0.8)
    args = parser.parse_args()

    rows = sqlite3.connect(args.db).execute(
        "SELECT sura, aya, arabic_text FROM ayahs ORDER BY sura, aya")
    verses = [(f"{s:03d}{a:03d}", text) for s, a, text in rows]
    if args.limit:
        verses = verses[: args.limit]

    out_dir = os.path.join(args.out, args.reciter)
    os.makedirs(out_dir, exist_ok=True)
    out_path = os.path.join(out_dir, "timings.json")
    done = {}
    if os.path.exists(out_path):
        with open(out_path) as handle:
            done = json.load(handle)

    from faster_whisper import WhisperModel

    print(f"loading model {args.model} ...", flush=True)
    model = WhisperModel(args.model, device="cuda", compute_type="float16")

    # Resume skips the already-aligned verses almost instantly; counting
    # them in the rate made the printed verses/s jump to nonsense on a
    # resumed run (seen 2026-12-14: 11.91 verses/s for a GPU doing ~0.6).
    resumed = len(done)
    started = time.time()
    low = 0
    for count, (verse, text) in enumerate(verses, 1):
        if verse in done:
            continue
        audio = os.path.join(args.root, args.folder, f"{verse}.mp3")
        if not os.path.exists(audio):
            print(f"[{verse}] audio missing, skipped", flush=True)
            continue
        try:
            segments, info = model.transcribe(
                audio, language="ar", word_timestamps=True,
                condition_on_previous_text=False, beam_size=5, vad_filter=False)
        except Exception as exc:  # corrupt source file: skip, never kill the run
            # 2026-12-16: seven everyayah copies for this reciter are corrupt
            # server-side (truncated/garbage, byte-identical on re-fetch); the
            # run died at 2:56 with av's InvalidDataError before this guard.
            print(f"[{verse}] audio undecodable, skipped ({type(exc).__name__})",
                  flush=True)
            continue
        segments = list(segments)
        whisper_words = [(w.word, w.start, w.end)
                         for seg in segments for w in (seg.words or [])]
        ours = our_words(text)
        theirs = [normalize(w) for w, s, e in whisper_words]
        times = [(s, e) for w, s, e in whisper_words]
        timings, score = align([normalize(w) for w in ours], theirs, times)
        timings = fill_gaps(timings, len(ours))
        if score < args.min_score:
            low += 1
        done[verse] = {
            "dur": round(info.duration, 3),
            "score": round(score, 3),
            "words": [{"i": i, "s": round(t[0], 3), "e": round(t[1], 3)}
                      for i, t in enumerate(timings) if t],
        }
        if count % 25 == 0 or count == len(verses):
            elapsed = time.time() - started
            rate = (count - resumed) / elapsed if elapsed else 0
            print(f"[{args.reciter}] {count}/{len(verses)} aligned, {low} low-score, "
                  f"{rate:.2f} verses/s", flush=True)
        with open(out_path, "w") as handle:
            json.dump(done, handle)

    print(f"finished {args.reciter}: {len(done)} verses, {low} below {args.min_score}", flush=True)


if __name__ == "__main__":
    main()