#!/usr/bin/env python3
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
"""Al-Quran - build the offline Quran database from Tanzil sources.

Inputs (all in data/, acquired and verified in Phase 1):
  quran-uthmani-numbered.txt  Tanzil v1.1 Uthmani, "sura|ayah|text" lines
  quran-uthmani.xml           same text with sura structure (cross-check)
  quran-data.xml              Tanzil metadata: suras, juz, pages, sajdas
  en.sahih.txt                Sahih International translation, same format

Output:
  assets/quran.db             immutable SQLite database shipped in the app

Integrity rules (fail loudly):
  - 114 suras, 6236 ayahs, per-sura counts equal the metadata's ayas
  - ayah ordering strictly sequential, every line non-empty, no stray pipes
  - arabic text identical between the numbered file and the XML
  - translation aligned ayah-for-ayah, 6236 rows
  - juz/page starts land on real ayahs; every ayah maps to a page and juz

Usage: python3 tools/build_db.py [--check-only]
"""

import re
import sqlite3
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "data"
ASSETS = ROOT / "assets"

EXPECTED_SURAH_COUNT = 114
EXPECTED_AYA_COUNT = 6236


class DataError(Exception):
    pass


def require(condition, message):
    if not condition:
        raise DataError(message)


def read_numbered(path):
    """Parse 'sura|ayah|text' lines. Returns list of (sura, aya, text)."""
    rows = []
    for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("|")
        require(len(parts) == 3, f"{path.name}:{lineno}: expected 3 pipe fields, got {len(parts)}")
        sura_s, aya_s, text = parts
        require(sura_s.isdigit() and aya_s.isdigit(), f"{path.name}:{lineno}: non-numeric sura/ayah")
        require(text.strip() != "", f"{path.name}:{lineno}: empty text")
        require("|" not in text, f"{path.name}:{lineno}: stray pipe in text")
        rows.append((int(sura_s), int(aya_s), text.strip()))
    return rows


def read_translation(path):
    rows = read_numbered(path)
    return {(s, a): t for s, a, t in rows}


def read_xml_text(path):
    """Extract (sura, aya, text, bismillah) from the Tanzil XML.

    The XML is the canonical source: it stores each surah's bismillah as a
    separate attribute (112 surahs; surah 1's bismillah is its ayah 1 and
    surah 9 has none), while the numbered text file concatenates the bismillah
    onto the first ayah.
    """
    tree = ET.parse(path)
    root = tree.getroot()
    rows = []
    surah_names = {}
    for sura in root.iter("sura"):
        index = int(sura.get("index") or 0)
        surah_names[index] = sura.get("name") or ""
        for aya in sura.iter("aya"):
            text = (aya.get("text") or "").strip()
            require(text != "", f"xml: empty aya text in sura {index}")
            rows.append((index, int(aya.get("index") or 0), text, aya.get("bismillah")))
    return rows, surah_names


def read_metadata(path):
    tree = ET.parse(path)
    root = tree.getroot()
    meta = {"surahs": [], "juz": [], "pages": [], "sajdas": []}
    for sura in root.iter("sura"):
        meta["surahs"].append({
            "index": int(sura.get("index")),
            "ayas": int(sura.get("ayas")),
            "start": int(sura.get("start")),
            "name_ar": sura.get("name"),
            "name_translit": sura.get("tname"),
            "name_en": sura.get("ename"),
            "type": sura.get("type"),
            "order": int(sura.get("order")),
            "rukus": int(sura.get("rukus")),
        })
    for juz in root.iter("juz"):
        meta["juz"].append((int(juz.get("index")), int(juz.get("sura")), int(juz.get("aya"))))
    for page in root.iter("page"):
        meta["pages"].append((int(page.get("index")), int(page.get("sura")), int(page.get("aya"))))
    for sajda in root.iter("sajda"):
        meta["sajdas"].append((int(sajda.get("index")), int(sajda.get("sura")),
                               int(sajda.get("aya")), sajda.get("type")))
    return meta


def boundary_index(starts):
    """Map (sura, aya) -> segment index for sorted start lists."""
    return starts


def assign_segments(ayahs, starts):
    """For each ayah key (sura, aya), the index of the last start <= it."""
    order = sorted(range(len(starts)), key=lambda i: (starts[i][1], starts[i][2]))
    result = [0] * len(ayahs)
    pos = 0
    best = order[0]
    for i, key in enumerate(ayahs):
        while pos < len(order) and (starts[order[pos]][1], starts[order[pos]][2]) <= key:
            best = order[pos]
            pos += 1
        result[i] = best + 1  # 1-based segment index
    return result


def build(check_only=False):
    arabic = read_numbered(DATA / "quran-uthmani-numbered.txt")
    xml_rows, surah_names = read_xml_text(DATA / "quran-uthmani.xml")
    translation = read_translation(DATA / "en.sahih.txt")
    meta = read_metadata(DATA / "quran-data.xml")

    # --- structural integrity -------------------------------------------------
    require(len(meta["surahs"]) == EXPECTED_SURAH_COUNT,
            f"metadata has {len(meta['surahs'])} suras")
    require(len(arabic) == EXPECTED_AYA_COUNT, f"arabic text has {len(arabic)} ayahs")
    require(len(xml_rows) == EXPECTED_AYA_COUNT, f"xml has {len(xml_rows)} ayahs")
    require(len(translation) == EXPECTED_AYA_COUNT,
            f"translation has {len(translation)} ayahs")

    # ordering strictly sequential
    for i in range(1, len(arabic)):
        ps, pa = arabic[i - 1][0], arabic[i - 1][1]
        cs, ca = arabic[i][0], arabic[i][1]
        require((cs, ca) > (ps, pa), f" Ayah order breaks at index {i}: {(ps, pa)} -> {(cs, ca)}")

    # arabic text identical between numbered file and XML, modulo the
    # bismillah the numbered file concatenates onto the first ayah of a surah
    xml_map = {(s, a): (t, b) for s, a, t, b in xml_rows}
    require(len(xml_map) == len(xml_rows), "duplicate keys in XML")
    for s, a, t in arabic:
        xt, bismillah = xml_map[(s, a)]
        expected = f"{bismillah} {xt}" if (a == 1 and bismillah) else xt
        require(t == expected, f"XML/numbered text mismatch at {s}:{a}")

    # per-sura counts vs metadata
    counts = {}
    for s, a, _ in arabic:
        counts[s] = counts.get(s, 0) + 1
    for sura in meta["surahs"]:
        idx = sura["index"]
        require(idx in counts, f"metadata sura {idx} missing from text")
        require(counts[idx] == sura["ayas"],
                f"sura {idx}: text has {counts[idx]} ayahs, metadata says {sura['ayas']}")
    require(set(counts) == set(s["index"] for s in meta["surahs"]), "sura index set mismatch")
    require(len(set(counts)) == EXPECTED_SURAH_COUNT, "sura count mismatch")

    # translation alignment: same (sura, aya) key set
    require(set(translation) == set((s, a) for s, a, _ in arabic),
            "translation key set differs from arabic")

    # juz/page starts land on real ayahs
    ayah_keys = set((s, a) for s, a, _ in arabic)
    for label, starts in (("juz", meta["juz"]), ("page", meta["pages"])):
        require(len(starts) >= 2, f"{label} starts too few")
        for idx, s, a in starts:
            require((s, a) in ayah_keys, f"{label} {idx} starts at missing ayah {s}:{a}")
        seq = [(starts[i][1], starts[i][2]) for i in range(len(starts))]
        require(all(seq[i] < seq[i + 1] for i in range(len(seq) - 1)),
                f"{label} starts not strictly increasing")
    require(len(meta["juz"]) == 30, f"expected 30 juz, got {len(meta['juz'])}")
    require(len(meta["pages"]) == 604, f"expected 604 pages, got {len(meta['pages'])}")

    keys = [(s, a) for s, a, _ in arabic]
    juz_of = assign_segments(keys, meta["juz"])
    page_of = assign_segments(keys, meta["pages"])

    if check_only:
        print("check-only: all integrity rules passed")
        print(f"  suras: {EXPECTED_SURAH_COUNT}  ayahs: {EXPECTED_AYA_COUNT}")
        print(f"  juz: {len(meta['juz'])}  pages: {len(meta['pages'])}  sajdas: {len(meta['sajdas'])}")
        return None

    # --- write the database ---------------------------------------------------
    db_path = ASSETS / "quran.db"
    db_path.parent.mkdir(parents=True, exist_ok=True)
    if db_path.exists():
        db_path.unlink()
    db = sqlite3.connect(db_path)
    db.executescript("""
        CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT);
        CREATE TABLE surahs (
            idx INTEGER PRIMARY KEY, ayas INTEGER, start_aya INTEGER,
            name_ar TEXT, name_translit TEXT, name_en TEXT,
            type TEXT, revelation_order INTEGER, rukus INTEGER,
            bismillah TEXT);
        CREATE TABLE ayahs (
            sura INTEGER, aya INTEGER, global_index INTEGER,
            page INTEGER, juz INTEGER,
            arabic_text TEXT, translation TEXT,
            PRIMARY KEY (sura, aya));
        CREATE TABLE juz_starts (idx INTEGER PRIMARY KEY, sura INTEGER, aya INTEGER);
        CREATE TABLE page_starts (idx INTEGER PRIMARY KEY, sura INTEGER, aya INTEGER);
        CREATE TABLE sajdas (idx INTEGER PRIMARY KEY, sura INTEGER, aya INTEGER, type TEXT);
        CREATE INDEX ayahs_global ON ayahs(global_index);
        CREATE INDEX ayahs_page ON ayahs(page);
        CREATE INDEX ayahs_juz ON ayahs(juz);
    """)
    db.execute("INSERT INTO meta VALUES ('source','Tanzil Quran Text (Uthmani, Version 1.1)')")
    db.execute("INSERT INTO meta VALUES ('source_url','https://tanzil.net/')")
    db.execute("INSERT INTO meta VALUES ('license','CC-BY-3.0 (verbatim; changes not allowed)')")
    db.execute("INSERT INTO meta VALUES ('translation','Saheeh International (en.sahih)')")
    db.execute("INSERT INTO meta VALUES ('metadata','Tanzil quran-data.xml v1.0')")
    db.execute("INSERT INTO meta VALUES ('built_by','tools/build_db.py')")
    # Per-sura bismillah from the XML (absent for surah 1 — its ayah 1 is the
    # bismillah — and surah 9). Surah names must agree with the metadata.
    bismillah_of = {}
    for s, a, _t, b in xml_rows:
        if a == 1 and b:
            bismillah_of[s] = b
    for sura in meta["surahs"]:
        idx = sura["index"]
        require(surah_names.get(idx) == sura["name_ar"],
                f"sura {idx}: XML name differs from metadata name")
    db.executemany("INSERT INTO surahs VALUES (?,?,?,?,?,?,?,?,?,?)",
                   [(s["index"], s["ayas"], s["start"], s["name_ar"], s["name_translit"],
                     s["name_en"], s["type"], s["order"], s["rukus"],
                     bismillah_of.get(s["index"])) for s in meta["surahs"]])
    db.executemany("INSERT INTO ayahs VALUES (?,?,?,?,?,?,?)",
                   [(s, a, gi + 1, page_of[gi], juz_of[gi], xml_map[(s, a)][0],
                     translation[(s, a)])
                    for gi, (s, a, _t) in enumerate(arabic)])
    db.executemany("INSERT INTO juz_starts VALUES (?,?,?)", meta["juz"])
    db.executemany("INSERT INTO page_starts VALUES (?,?,?)", meta["pages"])
    db.executemany("INSERT INTO sajdas VALUES (?,?,?,?)", meta["sajdas"])
    db.commit()

    # --- verify what we wrote --------------------------------------------------
    n_surahs = db.execute("SELECT COUNT(*) FROM surahs").fetchone()[0]
    n_ayahs = db.execute("SELECT COUNT(*) FROM ayahs").fetchone()[0]
    n_trans = db.execute("SELECT COUNT(*) FROM ayahs WHERE translation IS NOT NULL "
                         "AND translation != ''").fetchone()[0]
    bad_page = db.execute("SELECT COUNT(*) FROM ayahs WHERE page IS NULL OR page < 1 "
                          "OR page > 604").fetchone()[0]
    bad_juz = db.execute("SELECT COUNT(*) FROM ayahs WHERE juz IS NULL OR juz < 1 "
                         "OR juz > 30").fetchone()[0]
    n_bismillah = db.execute("SELECT COUNT(*) FROM surahs WHERE bismillah IS NOT NULL").fetchone()[0]
    db.close()
    require(n_surahs == EXPECTED_SURAH_COUNT, "db surah count wrong")
    require(n_ayahs == EXPECTED_AYA_COUNT, "db ayah count wrong")
    require(n_trans == EXPECTED_AYA_COUNT, "db translation count wrong")
    require(n_bismillah == 112, f"db has {n_bismillah} surah bismillahs, expected 112")
    require(bad_page == 0, "db has ayahs without a valid page")
    require(bad_juz == 0, "db has ayahs without a valid juz")

    size = db_path.stat().st_size
    print(f"wrote {db_path} ({size:,} bytes)")
    print(f"  suras: {n_surahs}  ayahs: {n_ayahs}  translations: {n_trans}")
    print(f"  juz: {len(meta['juz'])}  pages: {len(meta['pages'])}  sajdas: {len(meta['sajdas'])}")
    return db_path


def main():
    check_only = "--check-only" in sys.argv
    try:
        build(check_only=check_only)
    except DataError as err:
        print(f"DATA ERROR: {err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())