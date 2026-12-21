# Third-Party Notices

Al-Quran – The Noble Quran (PPSA99040) is Copyright (C) 2026 Al-Quran
contributors and is released under the GNU General Public License, version 3
or later. It bundles and links the following works.

## Quran text and data

- **Quran text** — Tanzil.net "The Holy Quran" v1.1, Uthmani script, with
  Tajweed marks. License: Tanzil Text License — free to copy, distribute and
  display in any medium with attribution; the text is unaltered.
  https://tanzil.net/ — https://tanzil.net/docs/Text_License
- **Page, juz, surah and ruku metadata** — Tanzil `quran-data.xml`
  (Madina Mushaf pagination, 604 pages), same text license.
- **English translation** — Sahih International, distributed with the Tanzil
  translations collection. https://tanzil.net/trans/
- **Recitation** — Yasser Ad-Dussary (128 kbps MP3), streamed per verse from
  everyayah.com, with attribution to the reciter.
  https://everyayah.com/data/Yasser_Ad-Dussary_128kbps/

## Arabic typeface

- **KFGQPC HafsEx1 Uthmanic Script** (`Hafs.ttf`) — King Fahd Glorious
  Quran Printing Complex. Use, copy and distribution are permitted under the
  licence embedded in the font itself; the full text is kept at
  `assets/licenses/KFGQPC-Hafs-LICENSE.txt`.

## Software

- **ps5-homebrew-ui** (interface kit, pinned commit) — Copyright (C) 2026
  the kit authors; GNU GPL v3. https://github.com/sainsaji/ps5-homebrew-ui
- **ps5-opengl** (PS5 OpenGL SDK) — GNU GPL v3.
  https://github.com/mihawk-99/ps5-opengl
- **HarfBuzz 12.3.2** — "Old MIT" license. Copyright (C) 2010–2022 Google,
  Inc. and contributors. https://harfbuzz.org
- **FriBidi 1.0.13** — GNU LGPL v2.1 or later. https://fribidi.org
- **FreeType 2.13.2** — FreeType License / BSD-style, plus the GNU GPL for
  some components. https://freetype.org
- **SQLite 3** — public domain. https://www.sqlite.org
- **libcurl** — curl license. https://curl.se
- **zlib** — zlib license. https://zlib.net
- **FFmpeg 6 (avformat, avcodec, swresample)** — GNU LGPL v2.1 or later; the
  build enables no GPL-only components. https://ffmpeg.org
- **OpenSSL** — Apache License 2.0 (pulled in by libcurl for TLS).
  https://www.openssl.org
- **zstd** — BSD-style license (libcurl's compressed-transfer codec).
  https://facebook.github.io/zstd/

## Bundled Latin typefaces (interface kit)

- **Inter** (regular, semibold) — SIL Open Font License 1.1.
- **Montserrat Medium** — SIL Open Font License 1.1.
- **DejaVu Sans Mono** — Bitstream Vera license plus public-domain additions.
- **Patrick Hand**, **Press Start 2P** — SIL Open Font License 1.1.
- **Noto fallback atlas** (`noto-fallback.huifont`) — baked from the Noto
  Sans family (base, Arabic, Hebrew, Symbols) with the interface kit; the
  accent-and-symbol fallback behind every UI face, so names like
  "Diyanet İşleri" render instead of showing "?". Copyright 2022 The Noto
  Project Authors. https://github.com/notofonts

Their license texts ship in `assets/licenses/`.

## Translation script typefaces

The translation language packs render in scripts the interface faces do not
carry, so each script family has one bundled Noto face, all under the SIL
Open Font License 1.1 (texts in `assets/licenses/`):

- **Noto Sans Bengali** (`NotoSansBengali.ttf`) — Copyright 2025 The Noto
  Project Authors. https://github.com/notofonts/bengali
- **Noto Sans Devanagari**, **Noto Sans Tamil**, **Noto Sans Malayalam**,
  **Noto Sans Thai**, **Noto Sans Ethiopic**, **Noto Sans Thaana** —
  Copyright 2022 The Noto Project Authors. https://github.com/notofonts
- **Noto Sans CJK SC / JP / KR** (`NotoSansCJKsc.ttf`, `NotoSansCJKjp.ttf`,
  `NotoSansCJKkr.ttf`) — Copyright 2014-2021 Adobe, Reserved Font Name
  'Source'; subset to the characters the zh/ja/ko packs use.
  https://github.com/adobe-fonts/source-han-sans

## Showcase typefaces

- **Amiri** (`assets/fonts/Amiri font/`, regular face) — Copyright (c)
  2010-2017 Khaled Hosny. SIL Open Font License 1.1 (full text bundled at
  `assets/licenses/Amiri-LICENSE.txt`). The Showcase Quran's
  face: the verse and the surah names draw in gold Amiri over the video
  backdrop (owner request 2026-12-18); the Mushaf keeps the bundled Uthmani
  face.

## Self-update

- **Self-update kit and helper** — derived from the Prospero Store
  (ps5-native-app-boilerplate) self-update kit, its helper payload and the
  update-check module. Copyright (C) 2026 BlackBearReloaded. License:
  GPL-3.0-or-later — the same licence as this app.
  https://github.com/darkxex/ProsperoStore
- **miniz** (`vendor/miniz/`) — compression used by the update helper to
  unpack release archives. Copyright 2013-2014 RAD Game Tools and Valve
  Software; 2010-2014 Rich Geldreich and Tenacious Software LLC. License:
  MIT (full text bundled at `assets/licenses/miniz-LICENSE.txt`).
  https://github.com/richgel999/miniz

## Artwork

- **App icon** — Quran medallion graphic from pngimg.com (item 64755,
  `quran_PNG13`), used under the pngimg.com free-use license; composed
  on the app's charcoal ground, then masked to the medallion circle
  (radius 211 at 512x512, 2 px feather) so the home-screen tile shows
  only the round emblem on a transparent surround.
- **Selection and launch background** — photograph of the Kaaba's corner
  and gold banding, Pexels photo 30273249, used under the Pexels license
  (free for commercial and non-commercial use); cropped to 16:9 and
  gently darkened for menu legibility.

## Notes

- No Sony proprietary SDK components, leaked source code or copyrighted
  platform assets are used; the runtime is the clean-room
  ps5-native-app-boilerplate foundation.
- The Quran text is verbatim Tanzil Uthmani output — not paraphrased,
  regenerated or AI-corrected.