# The Noble Quran

A native PS5 homebrew Mushaf: the complete Noble Quran for the couch —
604 Madina pages, Uthmani text shaped glyph-perfect at 4K, translations
in 44 languages under every ayah, bookmarks, last-position resume, and
recitation by fifteen qaris. Built for 3840×2160 @ 60 FPS and the
DualSense, styled after the reading philosophy of Quran.com but designed
as a digital Mushaf, not a media player.

Title ID **PPSA99040** · folder-format native title (ShadowMountPlus) ·
GPL-3.0-or-later.

## Features

- **The Quran, verbatim.** Tanzil Project Uthmani text v1.1 — 114 surahs,
  6,236 ayahs — validated at build time against the source XML and the
  Madina metadata (604 pages, 30 juz). No regenerated or "AI-corrected"
  text anywhere; the dataset is immutable and shipped offline in SQLite.
- **111 translations, 44 languages.** Sahih International ships bundled; the
  other 110 download in-app from the language registry and render in their
  own script — Urdu, Bengali, Hindi, Tamil, Malayalam, Thai, Amharic,
  Dhivehi, Chinese, Japanese, Korean, Persian and more — each on a
  dedicated script face, with CJK wrapping and ﷲ ligature handling.
- **True Uthmani shaping.** KFGQPC HafsEx1 Uthmanic Script shaped with
  HarfBuzz (GSUB joining + GPOS positioning) and rasterised into a
  runtime SDF atlas — no clipped diacritics, no broken ligatures, crisp
  at 1080p and 4K; the same pipeline shapes every translation script on
  its own bundled face, so no pack ever falls back to question marks.
- **A Mushaf, not a player.** Surah headings, ayah end markers, juz and
  page metadata, bismillah, ten theme presets plus a custom theme previewed
  live over the Mushaf, generous whitespace, and a home screen with Continue
  Reading under the logo title art.
- **Complete navigation.** All 114 surahs, 30 juz, real Madina pages,
  ayah jump, search, bookmarks, reading history, and a persisted last
  position that survives reboots. The chapter list pairs each surah's
  Arabic name (set large) with its Arabic-Indic number, and a menu label
  too long for its row glides smoothly across when focused so nothing is
  lost to "...".
- **Recitation.** Streaming-first ayah audio from fifteen reciters
  (everyayah.com), switchable from the Mushaf, with verified URL
  mapping, continuous playback, auto-advance across surahs, an
  intelligent local cache, and graceful handling of missing files or a
  dead network.
- **Showcase.** A cinematic recitation view: the verse drawn in gold
  Amiri calligraphy over a streamed video backdrop, the recited word
  stamped in pink gold. Triangle locks the display for a clean screen;
  a one-second hold unlocks it.
- **Word-by-word recitation highlight.** The verse being recited lights
  up word by word in the accent colour, shaped and wrapped like the rest
  of the Mushaf. Timings are measured, not guessed: fifteen reciters
  were force-aligned offline (Whisper large-v3 word timestamps against
  the Uthmani text) and ship as per-reciter sync packs — thirteen cover
  all 6,236 ayahs, plus Hani Ar-Rifai at 6,230 and Muhammad AbdulKareem
  at 6,231 verses. Every
  pack carries a per-ayah size-and-hash drift guard, so a re-recorded
  file can never mis-light a verse. Verses without a measured timing —
  and reciters without a pack — fall back to character-weighted
  estimates, the last word stays lit until the reciter's final syllable,
  and the page only turns when the audio has truly finished.
- **DualSense all the way down.** X select, O back, L2/R2 ayah, Triangle
  verse actions, Square bookmark, Options settings — visible focus,
  sofa-distance legibility, no mouse dependency.

## Controls

| Input | Action |
| --- | --- |
| ✕ Cross | Select / open; on the Mushaf: cycle the repeat mode; on Showcase: play or pause |
| ○ Circle | Back; held on the home screen it exits (the ring fills around the glyph) |
| △ Triangle | Play / pause; hold to restart the verse; on Showcase: tap to lock the screen, hold 1 s to unlock |
| □ Square | Bookmark |
| L1 / R1 | Previous / next surah; on Showcase: step a verse |
| L2 / R2 | Previous / next ayah |
| D-pad ↑ / ↓ | Fine scroll the Mushaf |
| D-pad ← / → | Scroll the Mushaf sideways; step the swatches in the theme editor |
| Left stick | Scroll the Mushaf |
| Right stick | Glide through verses (up / down) |
| R3 — right stick click | Open the reciter picker |
| Touchpad click | Search: opens the on-screen keyboard; click again to close |
| Options | Quick settings on the Mushaf; full settings elsewhere |

The DualSense's Create button is unbound, and the DualSense has no Start
button at all — Options is the app's menu key.

## Building

Requirements: clang 18, a PS5 payload SDK (`.deps/native/ps5-payload-sdk`,
installed by `build_deps.sh`), Python 3 with `fonttools` and `mako`, and
network access on first build (the SDK, UI kit, HarfBuzz and the SQLite
amalgamation are fetched and cached under `.deps/`).

```sh
make init        # apply the title identity to sce_sys/param.json
make opengl      # build the ps5-opengl SDK link group (once)
make app         # compile, link, sign, assemble dist/PPSA99040_noblequranps5
make test-unit   # host-side data-layer tests (GoogleTest)
```

The reading database `assets/quran.db` is generated by `tools/build_db.py`
from the Tanzil sources in `data/`; its integrity rules (114 surahs,
6,236 ayahs and translations, 30 juz, 604 pages, 112 bismillahs) are part
of the test suite.

## Deploying to the console

The console's PS5 Web File Manager (port 8888) is the deploy route; FTP
2121 is not part of this setup.

```sh
./tools/http_deploy.sh          # publish dist/PPSA99040_noblequranps5 to /data/homebrew
./tools/console_ctl.sh launch   # send the launch controller to elfldr :9021
./tools/console_ctl.sh close    # close exactly this title
```

`PS5_HOST` comes from `.env` (default 192.168.1.100). ShadowMountPlus does
not need a restart after a transfer; mount and launch it from the console,
or use the controllers above.

If the title suddenly stops launching after transfers, look at
`/user/data/shadowmount/debug.log` before blaming the app: a pinned
`[SKIP] mount/register retry limit reached (2/2)` line means the shell lost
`/user/app/PPSA99040/mount.lnk` (a 32-byte file holding the install folder
path). Recreate that directory and link, then launch again.

## Releases

- `v1.0.0` — the first GitHub release: the `.ffpfsc` image + `SHA256SUMS`
  for manual / ShadowMount installs.
- `01.000.001` — the first store release: the app `.zip` only (the sole
  format the ProsperoStore catalog accepts), carrying the post-release
  fixes (touchpad search, silent search, bismillah layout, freeze fix,
  UI-sound manifests). Tagged with the catalog content version by design.
- `01.000.004` — the in-app update checker, the staged-apply crash fix
  and streaming zip extraction.
- `01.000.005` — every translation pack renders: per-script faces,
  multi-script shaping, CJK wrapping, ligature expansion. Also carries
  the compressed `.ffpfsc` image + `SHA256SUMS` for manual installs; the
  store record names only the zip.
- `01.000.005-image` — the first companion pre-release carrying the same
  image; later versions attach it to the store release instead.
- `01.000.006` — word-by-word recitation highlight: the measured Yasser
  sync pack drives a per-word gold playhead with a per-ayah drift guard;
  the last word stays lit to the reciter's final syllable and the page
  turns only when the audio has finished. Reciters without a pack
  highlight from character-weighted estimates. Carries the hardware-pass
  fixes: RTL per-word pen walk, full-width verse column, and the decoder
  park that looped a verse with repeat off.
- `langpacks-v1` — pre-release carrying the language registry and the
  translation packs the in-app downloader fetches; the current registry
  references 110 of them (retired packs stay in the release, unreferenced
  and harmless).
- `01.000.007` — data-only release: measured word-highlight packs now
  cover fourteen reciters in full (Muhsin Al-Qasim and Sahl Yassin added)
  plus a partial Muhammad AbdulKareem pack (the first 62 verses). The
  app build is byte-identical to `01.000.006`. Seven verses of his
  recitation (2:56, 5:3, 5:45, 9:120, 20:133, 26:200, 30:12) are corrupt
  in the upstream everyayah.com source — byte-identical on every fetch,
  they fail to decode and skip during playback; the pack will cover them
  if the source is ever fixed.
- `01.000.008` — feature release: drill-down translation-language picker
  with the on-device cached + bundled registry (instant offline load) and
  a download progress bar; L2/R2 chapter fast-scroll; reorganised settings
  (About last, no chevron on inert rows); larger Arabic chapter names with
  Arabic-Indic numerals; bookmarks refresh on returning from the reader;
  overflowing menu labels glide on the focused row; word-highlight fallback
  for reciters without a sync pack; the pause keeps the unheard tail; and
  the re-aligned full AbdulKareem pack. Hardware-verified by the owner.
- `01.000.009` — feature release: Showcase mode (streamed video backdrop
  under the recited verse, gold Amiri calligraphy, pink-gold recited-word
  stamp, Triangle lock); theme presets with a live preview sheet over the
  Mushaf; Western + Arabic-Indic numerals side by side in the reader; the
  A-Z language picker with per-language counts and downloaded dots; the
  bulk audio download queue with cancel, per-reciter delete and crash
  resume; the bundled Noto fallback atlas for accented titles; the logo
  title art on the home screen; Tahir ul Qadri removed from the registry
  (111 translations). Known issue: residual Showcase video jitter,
  recorded in docs/TROUBLESHOOTING.md.
- `01.000.010` — fix release: the Showcase video jitter hunt ends. The
  recitation decoder's end-of-verse park slept 40 ms per poll inside the
  playback mutex, so every frame of the verse-end window queued behind it
  (the stall forensics pinned `rec_lock` at exactly the poll interval);
  the sleep now sits outside the lock — hardware-verified, `rec_lock` 40 ms
  → 0. Backdrop clips also cross seamlessly now: a warmer thread pre-opens
  the next clip while the current one plays, so the between-clips loading
  bar only shows when a warm misses (a very short clip can outrun the
  pre-open). Amiri's OFL licence text ships bundled. A residual frame
  stutter (draw-phase stalls) remains — see docs/TROUBLESHOOTING.md.
- `01.000.011` — published 2026-12-19 (update PR
  [darkxex/ps5-homebrew-catalog#1897](https://github.com/darkxex/ps5-homebrew-catalog/pull/1897),
  auto-merged; the store serves 011). Verification bump over `01.000.010`:
  no code change. Records the true state of the Showcase jitter — the
  recitation-side (end-of-verse) jitter is fixed and hardware-verified,
  but a residual draw-phase frame stutter remains open (owner's latest
  count: ~every 3 s), documented in docs/TROUBLESHOOTING.md for the next
  hunt; also records that the "shapes" seen at clip switches were the
  Patterns clip category (legitimate abstract content), not decoder
  garbage. The bundle drops the dead `logo.png` source art (2.2 MB):
  the code reads `logo.rgba`.
- `01.000.012` — the home fish backdrop release. The main menu now loops the
  Siamese Fighting Fish clip behind the UI (`BgMode::kHomeFish`), and the
  backdrop video path was reworked twice over: the decode worker publishes
  pitched NV12 planes and the GPU converts BT.709 (the 8 MB RGBA upload and
  34 ms scalar convert are gone), and `HttpByteReader` splices its
  read-ahead window on straddling reads — removing the ~235 ms freeze that
  landed every ~6.5 s at window boundaries (root cause named by the new
  unbuffered diag trail, `dev/vid_diag.txt`; owner-verified: "perfect!").
  Hardware-verified on console 2026-12-19; see docs/TROUBLESHOOTING.md.
- `01.000.013` — the Showcase pause/resume release. Leaving Showcase
  mid-play now pauses the clip instead of tearing it down: the episode's
  reader, demuxer, hardware decoder and feed position are held in memory,
  and re-entering Showcase resumes the same clip at the exact spot it left
  (the menu's fish loop cannot displace a parked episode; a stale park
  restarts the same clip from a fresh connection). The home fish clip
  caches to `/app0` on first launch and the first catalog clip pre-warms at
  launch, so Showcase starts warm instead of waiting under the loading
  gate. Also lands the kit-based in-app update flow: offer → download bar
  → "closes in 5 s" countdown → clean exit → the bundled `self-updater.elf`
  helper applies the new files → PS5 system notification.
  Hardware-verified on console by the owner 2026-12-21 ("yes it works
  fine").
- `01.000.014` — the update-crash fix. The first hardware run of the
  kit-based in-app updater crashed seconds after selecting Update: the
  helper-launch code streamed `self-updater.elf` through a 64 KB buffer
  declared on the stack of the kit's small worker thread, and touching it
  overflowed the thread's guard page (console crash log: user write to a
  high unmapped address, faulting frame exactly 64 KiB below its base —
  the buffer). The buffer now lives on the heap. The full cycle — offer,
  download bar, 5 s countdown, clean exit, PS5 system notification,
  reopen — was then verified end-to-end on console 2026-12-21. Caution:
  the 013 bundle carries the broken updater, so update from 013 through
  the store; in-app updates work from 014 onward.

The listing + publishing procedure lives in
[docs/STORE_RELEASE.md](docs/STORE_RELEASE.md); the catalog listing was
submitted 2026-12-13 as [darkxex/ps5-homebrew-catalog#1776](https://github.com/darkxex/ps5-homebrew-catalog/pull/1776),
and update PR [#1792](https://github.com/darkxex/ps5-homebrew-catalog/pull/1792)
(merged 2026-12-14) rolls the store from 01.000.001 to 01.000.005.

## Data sources and licences

- **Quran text and metadata** — [Tanzil Project](https://tanzil.net)
  Uthmani v1.1 and `quran-data.xml` (Madina pagination, juz, ruku',
  sajdah), per the Tanzil text licence.
- **English translation** — Sahih International, via Tanzil.
- **Other translations** — the registry's 110 downloadable language packs
  from the Tanzil translation set, fetched on demand from the
  `langpacks-v1` release.
- **Recitation** — fifteen reciters from [everyayah.com](https://everyayah.com).
- **Font** — KFGQPC HafsEx1 Uthmanic Script (`Hafs.ttf`), King Fahd
  Glorious Quran Complex; redistribution permitted by its licence
  (exported to `assets/licenses/KFGQPC-Hafs-LICENSE.txt`).
- **Showcase calligraphy** — Amiri (SIL Open Font License 1.1), the gold
  verse face drawn over the Showcase video backdrop; credited in
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- **Translation script typefaces** — Noto Sans (Bengali, Devanagari,
  Tamil, Malayalam, Thai, Ethiopic, Thaana) and CJK subsets for
  Chinese, Japanese and Korean, SIL Open Font License 1.1; licence
  texts in `assets/licenses/`.
- **UI kit** — [ps5-homebrew-ui](https://github.com/sainsaji/ps5-homebrew-ui)
  (GPL-3.0-or-later), pinned at `47f4b98`.

Full notices: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Repository layout

```
src/quran/    SQLite data layer (QuranDb, UserStore)
src/app/      reading view, screens, palette, UthmaniText shaper
src/runtime/  fcntl/netdb shims for the sandboxed title
tests/        host-side GoogleTest suite for the data layer
tools/        build, DB generation, HTTP deploy, console controllers,
              recitation audio download / alignment / sync-pack
ui-kit/       kit overrides and patches applied on top of the pinned kit
data/         Tanzil sources (text, XML, metadata, translation)
assets/       quran.db, fonts, UI sounds, licences
docs/         architecture and plan notes
```

## License and attribution

Repository-authored code is licensed under GPL-3.0-or-later. Optional
fetched tools remain under their upstream licenses. See [LICENSE](LICENSE)
and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

PlayStation and PS5 are trademarks of Sony Interactive Entertainment. This
project is independent and is not affiliated with or endorsed by Sony.