# Al-Quran · Technical Architecture

Phase 1 deliverable. Decisions made after inspecting the local environment
(PS5 Payload SDK, `ps5_dev/depends` prebuilt libs, EVO Player, ProsperoStore,
ps5-homebrew-ui kit, ProsperoRadio, ProsperoEden) and the content sources.

## Stack

| Layer | Choice | Why |
|---|---|---|
| App foundation | **ps5-native-app-boilerplate** pattern (Makefile entry, `libc.prx` runtime, ps5-opengl v1.0.0, `sce_sys/param.json`, ZIP-of-app-folder packaging) | Same foundation as ProsperoStore/ProsperoRadio/ProsperoLight; proven `.zip` → `/data/homebrew` install path the catalog requires |
| UI framework | **ps5-homebrew-ui kit** (pinned commit, fetched by `tools/prepare-ui-kit.sh`; local checkout via `UI_KIT_DIR`) | Immediate-mode SDF renderer at 4K, focus/motion/sound systems, 30 themes, 99 components; the store's own kit; Arabic joining + bidi + `ComplexText` shaping hook already in it |
| Arabic text | App-implemented **`ComplexText` provider**: HarfBuzz shaping over the bundled **KFGQPC HafsEx1 Uthmanic Script** TTF, own glyph atlas; RTL ordering | Kit hook exists for exactly this (ProsperoRadio precedent); KFGQPC font is the Madina Mushaf face, covers all 68 Uthmani codepoints with zero missing glyphs; EULA allows use/copy/distribute |
| Latin/UI text | Kit's baked fonts | Console-grade chrome text, no shaping needed |
| Data store | **SQLite** (pacbrew `libsqlite3.a`) | Recommended in spec; ProsperoRadio precedent; robust for bookmarks/history/settings |
| Audio decode | **ffmpeg 6.1.1** static libs (already built in `ps5_dev/depends`: libavcodec/libavformat/libswresample) | MP3 streaming decode off the render thread; proven in EVO |
| Audio output | Kit's **`StreamRing` + Mixer** (music bus) → `sceAudioOut` | Kit-native path; 32-voice mixer, gain ramps, ducking for free |
| Networking | **libcurl** (pacbrew, ProsperoRadio precedent) on worker threads | everyayah.com streaming, cache, future translations |
| Build host | Local Linux + PS5 Payload SDK (`ps5_dev/sdk_installed`); deps in `ps5_dev/depends/install` | `build_deps.sh` pattern already cross-compiles freetype/harfbuzz/fribidi/ffmpeg |

## Title and identity

- Title ID: **PPSA99040** (free in the catalog; EVO = PPSA99039, 99050 = Homebrew UI Lab).
- Name: **Noble Quran PS5** · `APP_NAME="Noble Quran PS5"` · category `tool`/`utilities` (reviewer may move it).
- Repo: `github.com/jet2230/ps5-al-quran` · license **GPL-3.0-or-later** (kit is GPL-3.0).
- Version scheme: catalog-style `NN.NNN.NNN` in `param.json` `contentVersion`, raised in every release; first tag `v1.0.0`, store releases tagged with the content version itself (`01.000.001`, the catalog convention — see [STORE_RELEASE.md](STORE_RELEASE.md)).

## Content data (all acquired, verified)

| File | Source | Verification |
|---|---|---|
| `data/quran-uthmani.txt` | Tanzil v1.1 Uthmani (one ayah/line) | 6,236 lines ✓ |
| `data/quran-uthmani-numbered.txt` | same, `sura\|ayah\|text` | 6,236 data lines ✓ |
| `data/quran-uthmani.xml` | same + copyright block | 114 `<sura>`, 6,236 `<aya>` ✓ |
| `data/quran-uthmani.sql` | MySQL dump (index/sura/aya/text) | cross-check ✓ |
| `data/quran-data.xml` | Tanzil metadata v1.0 | 114 suras (ayas, Meccan/Medinan, revelation order, AR/EN names), 30 juz starts, **604 pages** (Madina Mushaf), 240 quarters, 15 sajdas, ruku ✓ |
| `data/en.sahih.txt` | Tanzil translations, Sahih International | 6,236 ayahs, byte-identical to KNQuran's copy ✓ |
| `assets/fonts/Hafs.ttf` | KNQuran (KFGQPC HafsEx1 Uthmanic Script v0.12) | 607 glyphs; **0 missing** of the text's 68 codepoints; EULA: use/copy/distribute, no modification ✓ |

Note: pages are the **604-page Madina Mushaf** pagination (quran.com uses the
same), not 60. Juz navigation uses the 30 validated juz-start coordinates.

Licensing: Tanzil text CC-BY 3.0 (verbatim, attribution + link to tanzil.net,
notice reproduced in app + files derived from it). Sahih International:
attribution required, non-commercial conditions checked before redistribution
(catalog record lists GPL for the app; font/data notices in THIRD_PARTY_NOTICES).

## Data pipeline (build time)

`tools/build_db.py`:
1. Parse Tanzil Uthmani numbered text + XML metadata + en.sahih.
2. Integrity checks: 114 suras, 6,236 ayahs, per-sura counts vs metadata,
   juz/page starts consistent, translation alignment (ayah-for-ayah).
3. Emit `assets/quran.db` (SQLite): `surahs`, `ayahs` (arabic_text, translation),
   `juz_starts`, `pages`, `sajdas`. Immutable, ships inside the app folder.
4. App opens it read-only; user state (bookmarks, history, settings, audio
   cache index) lives in a separate writable DB under the app's data dir.

## Audio pipeline (run time)

- URL: `https://everyayah.com/data/Yasser_Ad-Dussary_128kbps/{SSS}{AAA}.mp3`
  (3-digit surah + 3-digit ayah; KNQuran confirms the convention).
- Worker thread: libcurl GET → disk cache (`cache/<SSS><AAA>.mp3`, LRU cap) →
  ffmpeg decode → float/short PCM → `StreamRing` → kit Mixer (music bus).
- Playback engine states: stopped / playing-ayah / playing-surah / paused;
  auto-advance on ring drain; cross-surah continuation; missing-file skip with
  on-screen note; volume + repeat (ayah/surah/off).
- Rendering never blocks: decode and network off-thread, ring decouples.

Implementation (commit ae9bfc1): `src/app/recitation.{hpp,cpp}`. Cache root is
`<user.db dir>/audio` (i.e. `/download0/alquran/audio`); the download thread
fetches the target verse plus one prefetched verse ahead; the decode thread
owns a "session" per generation counter and re-opens the same file for the
ayah-repeat mode. Triangle plays/pauses from the reader's verse, Cross cycles
the repeat mode, a running recitation follows L2/R2 navigation. Open bug at
the 2026-12-12 pause: every fetch fails TLS verification (OpenSSL result 9,
"certificate is not yet valid") because the console's OpenSSL validity clock
lags weeks behind the real date — the badge reads "Recitation unavailable";
root cause and options in docs/TROUBLESHOOTING.md.

## Arabic rendering (run time)

- `QuranShaping : hui::gfx::ComplexText` — HarfBuzz buffer per run
  (Uthmani features: marking, ligature default; no text mutation),
  FreeType/HarfBuzz glyph rasterisation into an app-owned SDF atlas
  (crisp at 1080p/4K), RTL reordering (kit bidi / fribidi available in depends).
- Ayah markers (۝ with number) drawn as dedicated glyphs/quads, not text.
- Page composition: flowing text with validated page/juz boundaries from
  metadata; the app states it reproduces Mushaf *pagination*, not exact
  printed line layout.
- Glyph atlas: shape-on-demand + cache per (font, size bucket); warm common
  sizes behind the loading screen (ProsperoRadio lesson: first glyph ~110 ms).

## Screens

Home (continue reading, surahs, juz, pages, bookmarks, history, settings, quit) ·
Reading (Mushaf-style: surah header, arabic dominant, translation beneath,
recitation highlight, verse actions) · Surah list (114, AR/EN names with
Arabic-Indic chapter numerals, ayah counts, Meccan/Medinan, revelation order) ·
Juz list (30, validated starts) ·
Page jump (604) · Audio player (reciter, surah/ayah, progress, repeat, volume;
also an overlay from the reading screen) · Settings (theme, translation on/off
and language, reciter, Arabic and translation text sizes, downloaded-audio
cache, software update, about — about sits last, and a row with nothing behind
it carries no chevron).

Themes: dark charcoal + gold/emerald accents; light parchment reading surface.
Kit themes as the base, custom palette for the Mushaf look.

## Controller map (contextual)

D-pad/stick: move focus & scroll ayahs · X: open/select · O: back ·
L1/R1: prev/next surah (lists) or page (reading) · L2/R2: prev/next ayah ·
Triangle: verse actions · Square: bookmark · Options: reading/settings menu ·
Share-ish: player overlay via Triangle menu. Focus glides (kit motion); a
focused row whose label is wider than its column glides across so the whole
line stays readable instead of ending in "...".

## Threading & performance

- Render thread: kit draw loop only; DB reads batched off-frame; no disk I/O
  on frame (ProsperoRadio lesson: /data writes ~5 ms/page — write deferred).
- Workers: network+decode thread(s) with explicit stacks (kit lesson: small
  default stacks), audio ring between decode and mixer.
- Memory: Quran DB memory-mapped/on-demand; glyph atlases bounded; no full
  Quran in GPU memory.
- Target 3840×2160 @ 60 FPS; startup < ~2 s with splash held to first frame
  (`--wrap=sceSystemServiceHideSplashScreen`, kit lesson).

## Packaging & distribution

- `make app` → app folder `PPSA99040/` (eboot.bin, sce_sys/, assets, quran.db,
  fonts) → `make dist` → `PPSA99040.zip` (catalog's only accepted format).
- GitHub release tagged `vX.Y.Z` with the ZIP; `apps/PPSA99040.json` record
  (12 fields) from the jet2230 account; icon `sce_sys/icon0.png` 512×512.
- Console deploy for testing: EVO's proven path — transfer over HTTP 8888 to
  `/data/homebrew/`, ShadowMount registers the folder; launch via elfldr.
- `contentVersion` raised every release (catalog update detection).

## Testing

- Host tests (boilerplate `test-unit`, gtest): DB pipeline integrity
  (114/6236, ordering, alignment), audio URL mapping, juz/page boundaries,
  persistence round-trip, shaping sanity (joining forms, RTL order, no missing
  glyphs).
- Console checks: scripted self-ending run mode (kit lesson) for hardware
  validation; manual DualSense pass over every screen; 1080p + 4K.
- Real PS5 (192.168.1.100) for hardware claims; PC preview snapshots for UI
  iteration (kit's `host-snapshots.sh`).

## Known risks / open items

- Font EULA forbids modification/reverse engineering of the font software —
  embedding + rendering is fine; atlas baking reads outlines (allowed use).
- Sahih International licence terms (non-commercial/individual conditions) to
  be re-checked at packaging time; attribution text prepared.
- everyayah.com availability/latency from the console network — cache-first
  playback and graceful degradation designed in.
- Kit commit pin: use the local checkout (47f4b98, has the ComplexText hook);
  re-pin when the upstream kit moves.
- Resolved 2026-12-19 (01.000.010): showcase video jitter — the recitation
  decoder's verse-park slept 40 ms per poll inside the playback mutex, so
  every frame of the end-of-verse window queued behind it (`rec_lock` ==
  `kPoll` on every stalled frame). The sleep moved outside the lock;
  hardware-verified, `rec_lock` 40 ms → 0. A minor jitter below the 150 ms
  stall-logging floor remains, uncharacterised. Between-clips transitions
  also went seamless the same day (a warmer thread pre-opens the next clip;
  the loading bar only shows on a warm miss). Full history and ruled-out
  hypotheses: docs/TROUBLESHOOTING.md.
- Open at the 2026-12-12 pause: (1) recitation never produced sound — now
  root-caused to the console's OpenSSL validity clock rejecting valid
  certificates (TLS result 9), and the check_time override is ignored by this
  build — see docs/TROUBLESHOOTING.md; (2) scrolling stays jerky inside long
  surahs — cause identified and fixed the same day, see below.

Worked on 2026-12-12 (second session), awaiting hardware verification:

- Recitation: bundled CA store for libcurl, IPv4-only resolves, per-target
  failure counting with a new `kError` state, a decode-thread wait that wakes
  on generation change, and the mixer slot attached before the audio thread
  starts. The badge now distinguishes fetching, paused and unavailable.
- Reading scroll: the long-surah jerk was a dead layout cache —
  `rebuild_blocks()` cleared `blocks_` before its cache-hit test, so every
  frame re-wrapped the whole surah (al-Baqara ≈ 572 verse wraps per frame,
  each measuring text and heap-allocating). Fixed by testing the cache before
  clearing, so scrolling reuses the cached layout. Verified smooth on console.
  (A critically damped spring + `ReadingView::prewarm()` variant was tried
  first and reverted: prewarm added per-frame shaping work while `UthmaniText`
  already caches shaping and rasterisation globally, so it bought nothing.)
- Interface: one custom Mushaf theme for every screen (aurora sky by night,
  paper by day), glow highlights that glide between rows, no dividers, and a
  tracked eyebrow over the home headline — the ProsperoStore look in the
  app's own colours.

Worked on 2026-12-12 (third session), recitation paused blocked:

- Recitation TLS root-caused on hardware: the console's OpenSSL 3.5.2
  validity check runs on an internal clock weeks behind the real date, so it
  rejects the valid everyayah.com chain as "not yet valid" (result 9). System
  clocks, CA bundle, URL, DNS and the chain itself all verified correct. The
  standard `X509_VERIFY_PARAM_set_time` override does fire through curl's
  `CURLOPT_SSL_CTX_FUNCTION` on the console, but this OpenSSL build ignores
  `check_time`; the resuming session chooses between a custom verify callback,
  pinning, or relaxed verification. See docs/TROUBLESHOOTING.md.
- Deploy: FTP-uploaded titles need mode `0777` to launch (FTP writes `0666`);
  `tools/deploy.sh` now chmods the whole tree after upload.