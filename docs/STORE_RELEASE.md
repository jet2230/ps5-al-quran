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
5. Publish the release with the zip as its only asset:
   `gh release create <tag> dist/PPSA99040.zip --title "Noble Quran PS5 <tag>" --notes-file notes.md`
   The notes become the store's release notes: short headings and bullet
   lists; images, links and HTML are not carried over.
6. Publish the companion image release for the same version —
   `gh release create <tag>-image --prerelease dist/PPSA99040.ffpfsc
   dist/SHA256SUMS` (`make ffpfsc` builds both, checksum included). The
   catalog rejects a store release carrying several installable files,
   and a pre-release stays out of `releases/latest`, which the in-app
   updater polls for the zip.
7. Update the catalog record and open the PR (below).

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

## Current state (2026-12-14)

- Release [`01.000.005`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.005):
  `PPSA99040.zip` (39,702,747 B, sha256
  `f6576e9c99dc68b09c65ca548e049babef131de212dd1bca2a8b9a9db4ddf0f4`),
  tag on the `contentVersion` bump commit `6d8ad7e`. This is the build
  where every translation language pack renders (script faces,
  multi-script shaping, CJK wrapping).
- Update PR [darkxex/ps5-homebrew-catalog#1792](https://github.com/darkxex/ps5-homebrew-catalog/pull/1792):
  bumps the listing `01.000.001 → 01.000.005` and carries the "Noble
  Quran PS5" rename to match `titleName`; all checks pass (including
  `Validate submission`). The name change is why the bot leaves it for a
  maintainer — darkxex merges it by hand. The store serves 005 once that
  lands.
- The in-app updater polls `releases/latest`, so installed copies are
  already offered the 005 update; no store merge needed for that.
- The first listing, [`01.000.001`](https://github.com/jet2230/ps5-al-quran/releases/tag/01.000.001)
  via PR [#1776](https://github.com/darkxex/ps5-homebrew-catalog/pull/1776),
  is merged; it was the version the store served until #1792 merges.
- `v1.0.0` remains the GitHub release with the `.ffpfsc` image +
  `SHA256SUMS` for manual installs.

## External references

Catalog docs, kept upstream:
[submitting](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/submitting.md),
[metadata](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/metadata.md),
[versioning](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/versioning.md),
[artifact formats](https://github.com/darkxex/ps5-homebrew-catalog/blob/main/docs/artifact-formats.md).