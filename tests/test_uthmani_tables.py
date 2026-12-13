#!/usr/bin/env python3
# Derived from ps5-native-app-boilerplate - Copyright (C) 2026 BlackBearReloaded
# ps5-al-quran - Uthmani shaping table regression tests.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The UI kit's join_arabic() emits Arabic Presentation Forms; the app's
# kReverseForms table maps every one of them back to base letters so
# HarfBuzz can re-shape them with Hafs. A form missing from that table is
# passed through verbatim and renders as an invisible .notdef glyph, so the
# two tables must agree exactly. These tests parse both sources and compare.

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
KIT_FONT = ROOT / ".deps" / "ui-kit" / "checkout" / "src" / "gfx" / "font.cpp"
APP_TEXT = ROOT / "src" / "app" / "uthmani_text.cpp"

NUM = r"(?:0[xX][0-9A-Fa-f]+|\d+)"


def parse_kit_tables():
    """Return (forms, lam_alef) emitted by the kit's joiner.

    forms: {presentation_form: base_letter} for every non-identity form in
    kArabic[]; lam_alef: {ligature_form: (0x0644, alef)} for the lam+alef
    ligatures.
    """
    src = KIT_FONT.read_text(encoding="utf-8")
    table = re.search(r"constexpr ArabicForms kArabic\[\]\s*=\s*\{(.*?)\n\};", src, re.S)
    assert table is not None, "kArabic table not found in kit font.cpp"
    rows = re.findall(
        r"\{\s*(" + NUM + r")\s*,\s*(" + NUM + r")\s*,\s*(" + NUM + r")\s*,\s*(" + NUM + r")\s*,\s*(" + NUM + r")\s*\}",
        table.group(1),
    )
    assert rows, "no kArabic rows parsed"
    forms = {}
    for base_s, iso_s, fin_s, ini_s, med_s in rows:
        base = int(base_s, 0)
        for form_s in (iso_s, fin_s, ini_s, med_s):
            form = int(form_s, 0)
            if form != 0 and form != base:
                forms[form] = base
    lam_src = re.search(r"lam_alef\(char32_t alef, bool final_form\)\s*\{(.*?)\n\}", src, re.S)
    assert lam_src is not None, "lam_alef not found in kit font.cpp"
    lam_alef = {}
    for alef_s, nonfinal_s, final_s in re.findall(
        r"case\s+(" + NUM + r")\s*:\s*return\s+final_form\s*\?\s*(" + NUM + r")\s*:\s*(" + NUM + r")\s*;",
        lam_src.group(1),
    ):
        alef = int(alef_s, 0)
        lam_alef[int(nonfinal_s, 0)] = (0x0644, alef)
        lam_alef[int(final_s, 0)] = (0x0644, alef)
    return forms, lam_alef


def parse_app_table():
    """Return {form: (first, second)} from the app's kReverseForms."""
    src = APP_TEXT.read_text(encoding="utf-8")
    table = re.search(r"constexpr ReverseForm kReverseForms\[\]\s*=\s*\{(.*?)\n\};", src, re.S)
    assert table is not None, "kReverseForms not found in uthmani_text.cpp"
    entries = {}
    for form_s, first_s, second_s in re.findall(
        r"\{\s*(" + NUM + r")\s*,\s*(" + NUM + r")\s*,\s*(" + NUM + r")\s*\}", table.group(1)
    ):
        entries[int(form_s, 0)] = (int(first_s, 0), int(second_s, 0))
    return entries


@unittest.skipUnless(KIT_FONT.exists(), "UI kit checkout not fetched (make deps)")
class UthmaniTableTests(unittest.TestCase):
    def setUp(self):
        self.kit_forms, self.kit_lam_alef = parse_kit_tables()
        self.app_entries = parse_app_table()

    def test_every_kit_form_is_reversible(self):
        missing = sorted(f for f in self.kit_forms if f not in self.app_entries)
        self.assertEqual(
            missing,
            [],
            "kit emits these presentation forms but kReverseForms lacks them "
            "(they would render invisible): " + " ".join(f"{f:04X}" for f in missing),
        )

    def test_form_mappings_point_at_base_letters(self):
        for form, base in self.kit_forms.items():
            entry = self.app_entries.get(form)
            self.assertIsNotNone(entry, f"form {form:04X} missing")
            self.assertEqual(entry, (base, 0), f"form {form:04X} maps to {entry}, expected ({base:04X}, 0)")

    def test_lam_alef_ligatures_expand_to_two_letters(self):
        for form, expected in self.kit_lam_alef.items():
            entry = self.app_entries.get(form)
            self.assertIsNotNone(entry, f"lam-alef form {form:04X} missing")
            self.assertEqual(entry, expected, f"lam-alef form {form:04X} maps to {entry}, expected {expected}")

    def test_table_is_sorted_and_unique(self):
        src = APP_TEXT.read_text(encoding="utf-8")
        table = re.search(r"constexpr ReverseForm kReverseForms\[\]\s*=\s*\{(.*?)\n\};", src, re.S)
        assert table is not None, "kReverseForms not found in uthmani_text.cpp"
        forms = [int(f, 0) for f in re.findall(r"\{\s*(" + NUM + r")\s*,", table.group(1))]
        self.assertEqual(forms, sorted(forms), "kReverseForms must be ascending (std::lower_bound)")
        self.assertEqual(len(forms), len(set(forms)), "duplicate forms in kReverseForms")


if __name__ == "__main__":
    unittest.main()