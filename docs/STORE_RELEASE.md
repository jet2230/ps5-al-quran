# Store release (ProsperoStore catalog)

The app is listed in the community PS5 homebrew catalog behind
[prosperostore.net](https://prosperostore.net) (repo
[darkxex/ps5-homebrew-catalog](https://github.com/darkxex/ps5-homebrew-catalog)).
A listing is one small JSON record (`apps/PPSA99040.json`) pointing at a
GitHub release asset; the website and the ProsperoStore console app serve
downloads straight from that release. The catalog never hosts files itself.

## Format rules (what the catalog accepts)

- **The only artifact format is a `.zip` of the app folder**, with the
  folder (`PPSA99040_noblequranps5/`) at the top of the archive. `.ffpfsc` /
  `.ffpkg` images are NOT accepted for listings — keep them on GitHub for
  manual/ShadowMount installs, but a store release carries the zip only.
- **One installable file per release.** A release with several installable
  files fails the submission check; attach the zip alone (checksum files are
  fine, images are not).
- **Name the asset after the title ID**: `PPSA99040.zip`.
- **The release tag is the version the catalog shows.** Tag store releases
  with the content version itself (`01.000.001`) — one number everywhere,
  nothing to keep in sync.
- **Raise `contentVersion` in `sce_sys/param.json` in every release** (the
  console compares it to find updates) and commit the bump BEFORE tagging,
  so the tag points at the value the release ships.
- The icon is `sce_sys/icon0.png` (512×512 PNG), linked from the record and
  pinned to the tag so it cannot change under the listing.

## Release checklist

1. Raise `contentVersion` in `sce_sys/param.json`; commit and push.
2. Tag that commit with the same number (annotated); push the tag.
3. `make` — dist picks up the new `param.json` (the eboot is unaffected;
   `param.json` is not embedded in it).
4. Zip the app folder:
   `cd dist && zip -qr PPSA99040.zip PPSA99040_noblequranps5`
5. Publish the release with the zip as the catalog's artifact, plus the
   compressed `.ffpfsc` image and its `SHA256SUMS` for manual installs:
   `gh release create <tag> dist/PPSA99040.zip dist/PPSA99040.ffpfsc
   dist/SHA256SUMS --title "Noble Quran PS5 <tag>" --notes-file notes.md`
   (`make ffpfsc` builds the image and the checksums). The catalog
   resolves the artifact by the record's asset name, so the image rides
   along; the zip stays the only file the record names. The notes become
   the store's release notes: short headings and bullet lists; images,
   links and HTML are not carried over.
6. Update the catalog record and open the PR (below).

## The catalog record

`apps/PPSA99040.json` — twelve fields, all strings (no `null` outside
reservations):

| Field | Value for this app |
| --- | --- |
| `titleid` | `PPSA99040` |
| `name` | `Noble Quran PS5` (matches `param.json` `titleName`; unique in the catalog) |
| `kind` / `category` | `tool` / `utilities` (Holy Bible PPSA28190 precedent) |
| `description` | one plain-text sentence, ≤ 200 chars |
| `license` | `GPL-3.0` (must match what GitHub detects) |
| `author` | `Zahir Ali` |
| `version` | the release tag (optionally without a leading `v`) |
| `source_repo` | `https://github.com/jet2230/ps5-al-quran` (exact capitalization) |
| `artifact_url` | `<source_repo>/releases/download/<tag>/PPSA99040.zip` (no moving links) |
| `sha256` | GitHub's own digest of the asset: `gh api repos/jet2230/ps5-al-quran/releases/tags/<tag> --jq '.assets[0].digest'` (strip the `sha256:` prefix) |
| `icon_url` | `https://raw.githubusercontent.com/jet2230/ps5-al-quran/<tag>/sce_sys/icon0.png` (pinned to the tag) |

## The pull request

- Fork `darkxex/ps5-homebrew-catalog`, add/modify **only** `apps/PPSA99040.json`
  (the checks reject PRs touching other paths).
- Open the PR **from the account that owns the source repo** (`jet2230`);
  from any other account it waits for a maintainer as "third-party".
- The `Validate submission` check verifies the record against GitHub's
  digest and the repo's `param.json` at the tag; a maintainer (darkxex)
  reviews and merges. The website updates after the merge.
- After the first listing, the catalog's daily job proposes subsequent
  version bumps automatically — updating the record is then just fixing the
  proposed PR.

## Current state (2026-12-21)

- Release [`01.000.014`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.014):
  `PPSA99040.zip` (48,631,074 B, sha256
  `b255fc5830745295e7b3f050a92ca75939659ae4606f9c65e2f56272e6477865`),
  tag on the `contentVersion` bump `4142830`. Fix release: the kit-based
  in-app updater crashed on its first hardware run — SIGSEGV seconds
  after selecting Update, because the helper-launch code streamed
  `self-updater.elf` through a 64 KB stack buffer on the kit worker's
  small default thread stack (console crash forensics pinned the faulting
  frame at -0x10050(%rbp), exactly that buffer). The buffer is heap-
  allocated now. The full cycle — offer, download bar, 5 s exit countdown,
  clean exit, PS5 system notification, reopen — was verified end-to-end
  on console 2026-12-21 ("yes it works"). The packaged `eboot.bin` is
  `dc28bc7fa01fea0389c1683c756af3ff3f99be3c567187051232a9ef94cc1c77`
  (55,632,347 B), hardware-verified. Update PR
  [darkxex/ps5-homebrew-catalog#1959](https://github.com/darkxex/ps5-homebrew-catalog/pull/1959)
  auto-merged 2026-12-21T08:20:53Z; the store serves 014. The manual-install
  image `PPSA99040.ffpfsc` (54,001,664 B, sha256
  `4ae682d4e7ff78eb073362d97b56e750e9145ee62dd254c90d6a4b8ade35f315`)
  rides along on the release.
- Release [`01.000.013`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.013):
  `PPSA99040.zip` (48,631,686 B, sha256
  `9fa948f7d53d0a08bf3024e22560363685e4704dbeeb4149cb7ca5df4ff05e0c`),
  tag on the `contentVersion` bump `12a876f`. Feature release: Showcase
  pause/resume across menu visits (leaving mid-play parks the episode —
  reader, demuxer, decoder, feed position — and re-entering resumes the
  same clip at the exact sample), the home fish clip caching to `/app0`
  plus first-clip warmer priming at launch, and the kit-based in-app
  update flow (offer → download bar → 5 s exit countdown → helper swaps
  files → PS5 system notification), bundling `self-updater.elf`. The
  packaged `eboot.bin` is
  `77c8acf830b64258cac7c14e48f46cca43d2265372c7bfd0962de16b55912e54`
  (55,632,283 B), hardware-verified by the owner 2026-12-21 ("yes it works
  fine"). Update PR
  [darkxex/ps5-homebrew-catalog#1958](https://github.com/darkxex/ps5-homebrew-catalog/pull/1958)
  auto-merged 2026-12-21T07:56:26Z; the store serves 013. The manual-install
  image `PPSA99040.ffpfsc` (54,001,664 B, sha256
  `cd94aac2a3402bda01f53bba75d33999442751a7b16655788f7c31f78bbc0c43`)
  rides along on the release.
- Release [`01.000.012`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.012):
  `PPSA99040.zip` (48,346,483 B, sha256
  `cdc40b673ed2d2223bf20d2f4adbe8af8516f94e65db27b5356c10a974272790`),
  tag on the `contentVersion` bump `f02cd0b`. Feature release: home fish
  backdrop loop on the main menu, GPU NV12 convert path, and the
  `HttpByteReader` straddle splice that removed the ~235 ms GOP-periodic
  backdrop freeze; the packaged `eboot.bin` is
  `ae6f9942af1ef3399f6e0f99831ae0cf22f0e1cefa978e2087631483b356b1b0`,
  hardware-verified by the owner 2026-12-19 ("perfect!"). Update PR
  [darkxex/ps5-homebrew-catalog#1906](https://github.com/darkxex/ps5-homebrew-catalog/pull/1906)
  auto-merged 2026-12-19T15:52:46Z; the store serves 012. Previous release
  `01.000.011` was the verification bump over `01.000.010` (zip 48,343,490 B,
  sha256 `4ce11499d9d8eddd89e05e34fd398f44c3fad2190eea3f0366f3c30787125299`,
  PR #1897). The residual Showcase/backdrop stutter carried by 011 and
  earlier is CLOSED — root cause and fix in
  [TROUBLESHOOTING.md](TROUBLESHOOTING.md).
- Release [`01.000.011`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.011):
  `PPSA99040.zip` (48,343,490 B, sha256
  `4ce11499d9d8eddd89e05e34fd398f44c3fad2190eea3f0366f3c30787125299`),
  tag on `bd4dff0` (the dead-`logo.png` removal; the `contentVersion`
  bump itself is `818d356`). Verification bump over `01.000.010` — no
  code change; the packaged `eboot.bin` is
  `77233a9064dc677010471cce585fba7cff20eab57999fc16c54da1b8c3a7aad7`
  (55,581,691 B), built clean from the tag commit on 2026-12-19. Update
  PR [darkxex/ps5-homebrew-catalog#1897](https://github.com/darkxex/ps5-homebrew-catalog/pull/1897)
  auto-merged 2026-12-19; the store serves 011. Previous release
  `01.000.009` (feature release, tag `7e919c9`, zip 50,567,172 B, sha256
  `fc55594a730ad3b8dcd910f9875e34017b19927fba89e39b539b03ab30e76a63`,
  PR #1894). Carried known issue: residual draw-phase Showcase stutter
  (open; see [TROUBLESHOOTING.md](TROUBLESHOOTING.md)).
  Note: the tag CI's boilerplate "GitHub release" job failed its
  asset-prep glob check (it has never passed in this repo); the release
  was created manually with `gh release create ... --verify-tag` per the
  checklist above, and the catalog resolved the zip fine.
- Release [`01.000.008`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.008):
  `PPSA99040.zip` (44,338,633 B, sha256
  `d365863f8b38914530856b8350c270ce4619a4298d6f57652d9dbf2540bf454d`),
  tag on the `contentVersion` bump commit `8056280`. Feature release (not
  data-only): `eboot.bin` is
  `85571d01b57aec9b9075c7d6d7711a7724ec6ae394db11b53b4ff0e24584d282`,
  hardware-verified by the owner 2026-12-16. Ships the drill-down
  translation-language picker, the on-device cached + bundled language
  registry, the download progress bar, L2/R2 chapter fast-scroll, the
  reorganised settings (About last, no chevron on inert rows), larger
  Arabic chapter names with Arabic-Indic numerals, the bookmark rebuild
  on returning from the reader, the focused-row overflow scroll, the
  word-highlight fallback for reciters without a sync pack, the pause
  that keeps the unheard tail, and the re-aligned full AbdulKareem pack
  (6,231 verses). Update PR
  [darkxex/ps5-homebrew-catalog#1838](https://github.com/darkxex/ps5-homebrew-catalog/pull/1838)
  auto-merged 2026-12-16; the store serves 008.
- Release [`01.000.007`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.007):
  `PPSA99040.zip` (44,014,262 B, sha256
  `fe883bd54e8c82c3b202f2339d38210548f50ae381606362459f2d18e508f80f`),
  tag on the `contentVersion` bump commit `95e5723`. Data-only release:
  `eboot.bin` is byte-identical to the 006 artifact
  (`58aa0151fab96b03e6a1ce82b6d4a93b8e18f911cb5980bd3beb6ec8a8686369`,
  verified against the published 006 zip). Ships fifteen word-highlight
  sync packs — fourteen reciters in full (Muhsin Al-Qasim and Sahl
  Yassin added) plus a partial Muhammad AbdulKareem pack (the first 62
  verses). Seven AbdulKareem verses (2:56, 5:3, 5:45, 9:120, 20:133,
  26:200, 30:12) are corrupt in the upstream everyayah.com source —
  byte-identical on every fetch, they fail to decode and skip during
  playback (recorded 2026-12-16; the aligner now skips undecodable files
  instead of dying on them, and a 6,229-verse re-run is in progress).
  Update PR
  [darkxex/ps5-homebrew-catalog#1833](https://github.com/darkxex/ps5-homebrew-catalog/pull/1833)
  auto-merged 2026-12-16 (merge commit `b2e5b05`).
- [`01.000.006`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.006)
  (tag `894bbdc`, published 2026-12-14; zip 40,009,350 B, sha256
  `198f66913bf360e6801b6e2337cc106ecb9351ba5ed948af9bcb9b87fe9b1d17`;
  catalog PR
  [#1801](https://github.com/darkxex/ps5-homebrew-catalog/pull/1801)) is
  the word-highlight release. This section was not updated when 006
  shipped and stayed stale at 005 — this bullet is the catch-up.
- The in-app updater polls `releases/latest`, so installed copies are
  offered the 009 update immediately; no store action beyond the merged
  record.
- History: [`01.000.005`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.005)
  (PR [#1792](https://github.com/darkxex/ps5-homebrew-catalog/pull/1792),
  merged 2026-12-14, merge commit `802f15c`) is the build where every
  translation language pack renders (script faces, multi-script shaping,
  CJK wrapping). The first listing
  [`01.000.001`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.001)
  came via PR
  [#1776](https://github.com/darkxex/ps5-homebrew-catalog/pull/1776).
  `v1.0.0` was the first GitHub release with the `.ffpfsc` image +
  `SHA256SUMS`; from 005 on, every store release carries those too for
  manual installs.

## External references

Catalog docs, kept upstream:
[submitting](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/submitting.md),
[metadata](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/metadata.md),
[versioning](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/versioning.md),
[artifact formats](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/artifact-formats.md).