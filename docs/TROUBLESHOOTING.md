# Troubleshooting

## Linux, WSL, or the native toolchain is missing

On Linux or WSL, run:

```bash
make doctor
```

On Windows PowerShell, run:

```powershell
./tools/doctor.ps1
```

On Linux or inside WSL, confirm the native toolchain:

```bash
test -x /usr/bin/clang-18
test -x /usr/bin/clang++
test -x /usr/bin/curl
test -x /usr/bin/wget
test -x /usr/bin/unzip
test -x /usr/bin/tar
test -x /usr/bin/llvm-ar-18
```

On Ubuntu, install missing host packages with:

```bash
sudo apt install clang-18 clang-format-18 clang-tidy-18 curl lld-18 make python3 python3-pip python3-venv tar unzip wget
```

## The generated `libc.prx` is missing or has the wrong hash

Run the source reproducer, which verifies both release digests:

```bash
make libc
```

Normal `make` builds it automatically when absent. Do not replace it with a
module extracted from a game or firmware.

## The linker reports unresolved symbols

Check spelling, C versus C++ linkage, and whether the needed static archive is
listed in `APP_STATIC_ARCHIVES` or the relevant `PACBREW_*` variable. Platform
imports must exist in the public SDK stubs under
`.deps/native/ps5-payload-sdk/target/lib`. Do not silence unresolved symbols;
update the SDK or provide a legitimate native implementation.

## Native dependency bootstrap fails

The first build needs network access to download the hash-pinned public PS5
payload SDK and upstream zlib source archive. Retry:

```bash
make deps
```

The script writes only to `.deps/native/` and never installs packages globally.

## Optional package setup fails

- `.ffpkg` requires Git, the .NET SDK 8 or newer, and network access on first
  use. UFS2Tool and its build output are stored under `.deps/UFS2Tool`.
- `.ffpfsc` requires Git and Python 3.9 or newer with `venv` support. MkPFS and
  its isolated environment are stored under `.deps/MkPFS`.
- Folder output has neither optional dependency. Use `make app` to isolate
  packaging from compilation.

Nothing is installed globally by these optional bootstrappers.

## FTP deployment fails

- Confirm `PS5_HOST` identifies the intended console and its FTP service is
  already running on `FTP_PORT` (default `2121`).
- Run `make deploy PS5_HOST=192.0.2.1 DEPLOY_DRY_RUN=1` to validate the local
  build and destination without sending a network request.
- Fully close the previous title and any crash dialog before replacing its
  files. Never launch while deployment is still running.
- A remaining hidden `.upload` file indicates that a transfer or rename did
  not finish. Rerunning deployment safely overwrites that temporary file.
- Folder deployment intentionally does not delete remote files absent from the
  new build. Manually clean the title directory if a removed asset or module
  must disappear.
- Do not leave both a title folder and an image with the same title ID under
  active scan paths. ShadowMountPlus may prefer its existing mounted source.
- Wait for the mount service to report the title ready before launching. The
  Make target uploads only; it does not launch the app.

## The title does not appear

- Confirm `dist/<TITLE_ID>/sce_sys/param.json` and `icon0.png` exist.
- Confirm another title is not still active in the loader.
- Use a title ID not already registered by another application.
- Wait for the directory loader's explicit ready/installed message.
- Stage the whole title directory, not only `eboot.bin`.

## The app does not launch after FTP deployment (file permissions)

Symptom: after `tools/deploy.sh` the title either does not start at all or its
icon is missing, even though `eboot.bin` and the assets are present and correct.

Cause: the console's FTP server writes uploaded files mode `0666`, but the title
loader only launches entries that are world-accessible (`0777`). A `0666`
`eboot.bin` / `sce_sys` tree is ignored, so the title never appears launchable.

Fix (already built into `tools/deploy.sh`): after uploading, `chmod_tree()` runs
`SITE CHMOD 777` over every file and directory under the title folder. If you
deploy by hand, chmod the entire tree yourself before launching and confirm the
modes read `0777` in an FTP `MLSD` listing. This was the "app is not starting /
icon is missing" bug of the 2026-12-12 session.

## The icon, background, or selection audio does not update

- Run `make`; both the Make and PowerShell builds validate the tracked
  presentation assets before compiling.
- Confirm `icon0.png`, `pic0.dds`, and `pic1.dds` reached
  `dist/<TITLE_ID>/sce_sys/`.
- Selection and launch pictures must be 3840x2160 DX10 DDS files using BC7 UNORM. A PNG
  renamed to `.dds` is not sufficient.
- Audio must be ATRAC9 in a RIFF container named exactly `snd0.at9`; renaming
  MP3 or AAC input does not convert it.
- The RIFF must contain one `smpl` loop. If selecting the app stops default
  home-screen music but remains silent, inspect the chunk list.
- `Base.BgmController: Invalid file size` means Shell rejected the file. The
  observed limit is 2,097,152 bytes (2 MiB), not a fixed duration. At stereo
  192 kb/s, keep input at or below 4,193,024 samples (87.354666667 seconds) so
  frame padding stays below the ceiling.
- Presentation metadata may be cached for an already registered title. Follow
  the loader's documented refresh procedure after structural changes.
- Retail-style custom logos and descriptions are Internet catalog metadata,
  not package assets for a synthetic homebrew concept.

## The app immediately crashes

- Do not return from `main` or call an exit function.
- Keep the generated runtime digest unchanged while testing the baseline.
- Keep the default FSELF magic and SDK pair until the baseline launches.
- Run `tools/inspect.ps1 dist/<TITLE_ID>/eboot.bin` and resolve every error.
- Consult loader diagnostics; the home-screen message alone is not a root
  cause.

## `/download0` is missing

Keep a positive `downloadDataSize` in `sce_sys/param.json`, rebuild, and stage the
new generated directory. Do not attempt to write to `/app0`.

## Recitation is unavailable or plays nothing

Triangle moves the player out of idle, the footer badge reads "Recitation
paused", and no audio reaches the TV. The badge label covered every non-playing
state (including "loading"), so "fetch never landed" and "audio never reached
the speaker" looked identical.

Fixed in the 2026-12-12 session (see git log):

- The badge now names the state: "Fetching", "Recitation paused" or
  "Recitation unavailable", so a dead fetch is visible without a log.
- libcurl is pointed at a bundled CA store (`assets/certs/cacert.pem` →
  `CURLOPT_CAINFO`); pacbrew's static curl ships none, so every HTTPS chain
  failed verification. The bundle is checked at init and logged when absent.
- `CURLOPT_IPRESOLVE_V4`: the sandbox has no IPv6 route, and curl could burn
  the whole connect timeout on an AAAA lookup that never answers.
- Fetch failures are counted per target; three in a row move the player to a
  new `kError` state instead of looping forever, and the decode thread's
  file-wait wakes on a generation change or `kError` so the next verse is
  picked up instead of sleeping for a file that never lands.
- The mixer stream slot is attached before `AudioOut::start()` (the order the
  kit's mixer asks for), and the fetch log now carries curl's error string.

### Current blocker: every fetch fails TLS with "certificate is not yet valid"

As of the 2026-12-12 third session the recitation never reaches the speaker
because every fetch dies in TLS: `curl 60: SSL certificate OpenSSL verify
result: certificate is not yet valid (9)`. Three strikes in a row move the
badge to "Recitation unavailable".

Root cause, established on hardware: the console's OpenSSL 3.5.2 certificate
*validity* check runs on an internal "now" that lags weeks behind the real
date. It judges the leaf's notBefore (2026-11-18) to be in the future, so a
currently-valid chain is rejected as not-yet-valid.

Evidence:

- Every measurable clock is correct: FTP `MDTM` on freshly uploaded files and
  the app's `time()`, `gettimeofday()` and `clock_gettime(CLOCK_REALTIME)` all
  read 2026-12-12 (epoch ~1797076xxx).
- `X509_cmp_current_time()` on the received chain calls the leaf's notBefore
  (2026-11-18) `+1` (future) while *older* notBefore dates (2026-05-13,
  2025-09-03, 2015-06-04) read `-1` (past) — pinning OpenSSL's internal "now"
  to between 2026-05-13 and 2026-11-18.
- The chain, CA bundle, URL, DNS (single IP, same as the PC) and cipher setup
  are identical to a host that verifies the same URL fine (HTTP 206).

Ruled out: wrong system clock; missing/stale CA bundle (`assets/certs/cacert.pem`
loads and is logged); bad URL/naming; DNS/CDN skew; broken imported
`clock_gettime`/`gettimeofday`.

Attempted fix that did NOT take: the standard override —
`X509_VERIFY_PARAM_set_time()` feeding the verifier the real clock — works on
host OpenSSL 3.5.9 (raw OpenSSL and curl 8.18.0: param time before notBefore
reproduces result 9, inside the validity window passes). It is wired in via
`CURLOPT_SSL_CTX_FUNCTION` and provably FIRES on the console (the log shows the
correct time being set), but this OpenSSL 3.5.2 build IGNORES `check_time`:
with the correct time forced directly on the SSL_CTX the handshake still
returns result 9. The override route is a dead end on this build.

Next steps for the resuming session:

1. Read back `X509_VERIFY_PARAM_get_time()` after setting it — establish
   whether `set_time` even sticks on 3.5.2, or whether the validity check
   simply never consults `check_time`.
2. If ignored, choose a route: a custom cert-verify callback that re-checks
   notBefore/notAfter against `time()`; certificate/intermediate pinning
   (breaks on the ~90-day Let's Encrypt renewal); or relaxing peer verification
   for the audio fetch only (works, but drops TLS authentication — a conscious
   decision). A different OpenSSL build is cleanest but heaviest.
3. The temporary `[recitation][tls]` / `[recitation][time]` / `ssl_ctx fix:`
   diagnostics and the ineffective check_time fix sit uncommitted in
   `src/app/recitation.cpp` — strip or repurpose them once the route is chosen.

### If a fetch lands but audio is still silent

If it is still silent on hardware, probe in this order:

1. Cache: list `/download0/alquran/audio` over the web file manager (port
   8888). Empty with the badge on "Recitation unavailable" means the fetch
   still dies — the log line now carries curl's own error text; the
   `if_nametoindex` stub (returns 0) only costs interface binding, curl
   falls back to the default route.
2. Files present but silent: the chain is decode thread → `StreamRing` →
   `Mixer::attach_stream(0, …)` → `AudioOut` grain thread. `render_chunk`
   reads slot 0 every grain and the mixer's bus and master gains default to
   1.0, so a silent slot with files present points at the ring itself
   (`stream_underruns()` counts the grains it ran dry).
3. klog on port 3232 has been silent this whole project; the `[recitation]`
   log lines in `src/app/recitation.cpp` are the fastest instrumentation if
   a log path is ever reopened.

## 2026-12-12: both defects root-caused

### Arabic letters missing (FIXED in source — not yet built/deployed)

Root cause: the kit's `join_arabic()` emits 147 presentation forms (139 from
`kArabic[]` + 8 lam-alef ligatures), but the app's `kReverseForms` table in
`src/app/uthmani_text.cpp` was missing 27 of them: FB8A/8B, FE80–FE88,
FE8D/8E, FE93/94, FEA9–FEB0, FEED/EE, FEEF/F0 — i.e. ء آ أ ؤ إ ا ة د ذ ر ز و ى
(and ښ). `to_logical()` passed the unmapped forms through verbatim; Hafs shapes
from base letters and has no presentation-form glyphs in its cmap, so HarfBuzz
mapped them to glyph 0 (.notdef) and the letters rendered invisible. Letters
whose forms were covered (ب س م etc.) were unaffected — hence "some letters".

Fix: `kReverseForms` regenerated from the kit's own tables (292 → 319 entries,
purely additive, +27). Guard: `tests/test_uthmani_tables.py` re-derives the
expected table from `.deps/ui-kit/checkout/src/gfx/font.cpp` and fails if any
kit-emitted form is missing, mis-mapped, or if the table drifts out of sorted
order (4/4 pass). The generator script lived in the Hermes scratch dir
(`gen_reverse_forms.py`); the test is the durable guard, the script is
disposable.

Remaining: deploy and verify on the TV that ا و ر د أ إ ى ة appear. (2026-12-12
session 4: `make` clean, host unit tests 12/12, table regression 4/4. Session
5: deployed to console, sha256-verified — awaiting TV verification.)

(Zakir confirmed he was still testing the OLD build — the +27 table fix has
never been transferred to the console, so "letters still missing" reports
predate it. Build + deploy + re-verify before drawing conclusions.)

### Recitation audio (root causes CONFIRMED; final fix deployed, awaiting hardware audio check)

Root cause: the console's OpenSSL 3.5.2 internal validity clock lags weeks
behind the real time (the app's `time()`, `gettimeofday()`, `clock_gettime()`
all return the correct epoch), so it rejects the valid everyayah.com leaf
(notBefore 2026-11-18) with verify result 9, "certificate is not yet valid".
`X509_VERIFY_PARAM_set_time` inside `CURLOPT_SSL_CTX_FUNCTION` does not take
effect on the console.

New findings this session (curl 8.18.0 source, `lib/vtls/openssl.c`):

1. curl sets `SSL_VERIFY_NONE` + NULL callback (line ~3926), lets the handshake
   complete, then checks `SSL_get_verify_result()` post-handshake
   (`Curl_ossl_check_peer_cert`) and fails with `CURLE_PEER_FAILED_VERIFICATION`
   when verifypeer is on — even if a verify callback overrode the error
   (host-proven: the stored result stays 9 after an override). So a callback
   alone cannot save the transfer; `CURLOPT_SSL_VERIFYPEER=0` is required so
   curl logs "continuing anyway".
2. The app's `fsslctx` callback runs AFTER curl's own `SSL_CTX_set_verify`
   (line ~3947, "full initialization before calling it", #11800), so an
   `SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, cb)` installed inside
   `recitation_ssl_ctx_callback` takes effect.
3. The hostname check (`ossl_verifyhost`, VERIFYHOST default 2) is independent
   of verifypeer and still enforced; CAINFO is loaded into the store before
   the callback runs, so chain/trust checks still apply.

Fix (host-proven with `sslcb_test.c` against OpenSSL 3.5.9): a verify callback
that overrides ONLY errors 9/10 (NOT_YET_VALID / HAS_EXPIRED) after re-checking
the current cert's notBefore/notAfter against the app's `::time(nullptr)`;
every other error returns 0 (reject). Host results: bad check_time reproduces
result 9; with the callback the handshake succeeds (override fires);
expired.badssl.com is still rejected; normal verification passes untouched.
Security posture: chain + trust + hostname fully enforced; only the validity
window is corrected to the app's (demonstrably correct) clock.

Applied (2026-12-12 session 4): `src/app/recitation.cpp` patched exactly per
the plan above — diagnostics stripped (`tls_peer_diagnostic`, `log_peer_cert`,
`pem_time_string`, raw-socket includes, the init time-source block),
`an_cert_verify_cb` + `SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER,
an_cert_verify_cb)` added to `recitation_ssl_ctx_callback` (param set_time kept
as the first line), `CURLOPT_SSL_VERIFYPEER, 0L` added to the fetch setup.
One portability note for the cross toolchain: the pacbrew sysroot declares
`X509_cmp_time(const ASN1_TIME*, time_t*)` (non-const), unlike host 3.5.9 —
the re-check local must be a plain `time_t`. Build clean; host tests pass.
Deployed 2026-12-12 (session 5): ZFTPD started via PLDMGR
(`POST :8084/loadpayload:<path>` with `X-PLDMGR-Request: 1` header),
`make deploy FTP_PORT=2120`, eboot.bin sha256 download-back matches, all 109
tree entries 0777.

First TV test (session 5): Arabic letters 100% correct; audio still failed
but with a NEW error — curl 60 "self-signed certificate in certificate
chain", OpenSSL X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN (19) on the
server-sent self-signed ISRG Root X1, NOT the validity clock. Root cause,
host-reproduced with the identical curl 8.18.0 and the app's own bundle
(scratch/repro_tls.c): curl does NOT load CURLOPT_CAINFO into the trust
store when CURLOPT_SSL_VERIFYPEER is off. everyayah.com's chain is
leaf <- YR1 <- Root YR <- ISRG Root X1 (root included), so with an empty
store the chain cannot be anchored and error 19 fires — which the verify
callback correctly rejects (it overrides only 9/10). Fix: the ssl-ctx
callback loads the bundle itself (SSL_CTX_load_verify_locations, path
passed via CURLOPT_SSL_CTX_DATA), keeping chain + trust enforced with
verifypeer off. Host proof: repro mode fails with exactly the console's
error 19; fix mode returns rc=0; control (verifypeer=1) passes. The
callback also logs every rejection now (silent rejections cost this whole
hunt). Redeployed + sha256-verified; awaiting audio re-test after an app
relaunch. Do not commit until hardware verifies.

Second TV test (session 5, evening): letters still correct; audio still
failed — but the new logging paid off immediately. The callback fired and
REJECTED with error 9 ("certificate is not yet valid") on the leaf
/CN=everyayah.com, i.e. the CA-store fix worked (error 19 gone) and the
validity window re-check was the remaining blocker. A capture build logged
every input the decision rests on; the one capture from hardware
(sandbox logs survive title close within a boot — PPSA99040_000/download0/
alquran/dev/app.log) showed:

    app_epoch=1797116844  (= 2026-12-12 23:07:24 UTC, correct)
    cmp_notBefore=1  cmp_notAfter=1

The app's clock is correct, the served chain is the same one the PC verifies
fine (leaf 2026-11-18 .. 2027-02-16), yet the console's X509_cmp_time
reported notBefore as AFTER now (1 where -1 was due). So the console's
OpenSSL 3.5.2 breaks certificate time handling in two independent ways: the
validity check ignores X509_VERIFY_PARAM_set_time (session 4 finding), and
X509_cmp_time itself returns wrong results for explicitly supplied times.
ASN1_TIME_print and the app's ::time are both provably fine on the device.

Fix (session 6): the re-check no longer trusts any library time plumbing.
an_cert_verify_cb prints the leaf's notBefore/notAfter with ASN1_TIME_print
("Mon DD HH:MM:SS YYYY GMT" — the format every cert this app fetches uses),
parses them with sscanf + a Hinnant days-from-civil conversion (no libc
time functions), and overrides 9/10 only when the window covers the app's
::time. Parse failure = reject (fail closed). Host-verified: the extracted
parser matches `date -u` epochs exactly on the leaf dates (1795008907 /
1802784906), handles space-padded days, and rejects garbage/malformed input
(12/12 cases, scratch/dateparse_test.cpp). Security posture unchanged:
chain + trust + hostname enforced; only the validity window corrected, now
against a clock and comparison the device can be trusted to get right.
Deployed + sha256-verified (f058b75b...); unit tests 12/12. Awaiting the
final hardware audio check. Do not commit until it verifies.

Third test ("did not work", session 6): the parse fix never ran — the app
had been left open from the capture round, so the test executed inside the
still-running old capture-build process (log format + init epoch proved it).
Redeploys only take effect on the next launch. The same report carried a new
symptom: after an audio failure, scrolling went jerky until the chapter
changed. Code review found the likely cause: a failed prefetch hint stays in
next_ forever and download_loop re-fetched it every 40 ms poll cycle — a
relentless DNS+TCP+TLS retry storm against the dead host, beginning the
moment a chapter opens (enter_reading -> prefetch_after). A second defect:
with nothing playing, target_ is {0,0,gen 0} and a hint carries gen 0, so
prefetch misses fed the target failure counter. Build D fixes both (120 s
cooldown per failed hint; generation guard on the counter) and adds a
frame-stall watchdog (frames > 150 ms log "[frame] stall dt=...", rate-
limited) so any remaining stutter leaves timestamped evidence. Deployed,
sha256 03c3ef00... verified; unit tests 12/12.

Fourth test (session 7): the parse fix WORKED on hardware — the log showed
"overriding error 9, window covers app clock" and no fetch failures. But the
badge stayed on "Fetching..." with no audio. The audio directory held
complete .part files (002002.mp3.part = 124,928 bytes = the exact final size
of 002002.mp3; 001002.mp3.part likewise) while 001002.mp3 eventually appeared
afterwards: downloads complete fine on the console, but the .part -> .mp3
rename fails INTERMITTENTLY on the sandbox filesystem. The old failure branch
was silent AND the target never looked cached, so the loop re-downloaded the
verse every 40 ms poll cycle forever — the re-fetch rewrote the .part to its
exact final size each time, which is why it kept appearing complete. Build E
retries the rename 3x (50 ms apart), logs every failure with errno, and counts
it as a target failure (3 strikes -> kError, bounded). Deployed, sha256
999c1e1f... verified; unit tests 12/12. If renames still fail, the errno in
the log names the cause.

Fifth test (session 7, build E): the rename retry let a verse actually cache —
and the app CRASHED (ShadowMount: SIGSEGV, "page fault (user write data, page
not present)", fault address 0xC, 6 s after launch, exactly when recitation
started). Root cause, proven three ways: (1) decode_loop called
`avcodec_alloc_context3(nullptr) == nullptr` — checking the result for null
but NEVER assigning it to `codec`, which stayed nullptr; (2) the bundled
FFmpeg's `avcodec_parameters_to_context` has NO null check and its FIRST write
is `mov %eax,0xc(%rdi)` (disassembled from pacbrew libavcodec.a codec_par.o)
— writing through the null codec at offset 0xC, matching the fault address
exactly; (3) the bug is in HEAD (committed ae9bfc1/4e601a1) — the decode path
had simply never executed on hardware before, because every earlier build died
at TLS (error 9) or the rename storm before any .mp3 could land. Build F
assigns the context (`codec = decoder ? avcodec_alloc_context3(nullptr) :
nullptr`) — which also fixes the per-attempt context leak.

Second latent bug fixed in the same never-executed path: the ring-buffer feed
passed `ring_.space()` (free capacity, ~1.5 s = 65536 frames) as the frame
count while only ~1152 frames (one MP3 packet) remained in `interleaved` —
StreamRing::write would have read ~500 KB past the buffer end and fed garbage
to the mixer. Now clamped: `std::min(space, total - written)`.

Build F deployed, sha256 a9495c37... verified; unit tests 12/12.

Sixth test (session 7, build F): AUDIO PLAYS — "I heard the starting audio
this time" — but "next part failed to load". No crash (ShadowMount: error
monitoring expired clean). The sandbox was removed on title release, so the
app log was lost post-mortem (earlier "logs survive close" readings were all
taken while the app was still RUNNING — post-mortem pulls are impossible).

Build G (deployed, sha256 0454b26a... verified) makes the chain
self-healing + observable, covering the three candidate causes:
1. Mirror fallback: every fetch that fails on everyayah is immediately
   retried from the byte-identical HuggingFace mirror before counting as a
   failure (everyayah may still be throttling the console IP after the
   earlier rename-storm hammering). Curl setup refactored into fetch_to_tmp.
2. Decode-failure cap: the three decode-setup failure sites used to set
   kIdle and silently re-attempt forever (badge stuck on "Fetching"). Now
   three failures per generation -> kError + log, and a kError guard parks
   the decode loop instead of spinning.
3. Error auto-recovery: after kError, the download thread grants the verse
   one more attempt per 60 s cooldown (self-heals transient outages without
   a manual toggle).
4. Traces: play S:A (gen), decoding file, EOF, advance — the next capture
   will show the full verse lifecycle.

Quranicaudio evaluation (user suggestion): same reciter (Yasser ad-Dussary,
128 kbps, qari id 97) but per-surah files only (download.quranicaudio.com/
quran/yasser_ad-dussary/SSS.mp3; al-Baqara = 116 MB single file), no per-ayah
files, and sizes differ from everyayah's per-ayah sums by -0.29%..+1.93%
(different encode) — ayah seek tables derived from everyayah would drift.
Incompatible with the verse-by-verse design; stayed on everyayah. A
byte-identical per-ayah HuggingFace mirror exists (datasets/Quran-Auido/
yasser-ad-dossari-128kbps, 30/30 spot-checked sizes equal) as a fallback host
if everyayah ever becomes unreachable.

### Seventh test (2026-12-13): reboot exonerates the filesystem — build H makes the app self-reporting

The user restarted the console and re-ran the jailbreak (the ShadowMount log had
been continuous from the previous boot — proving no reboot had happened before;
after the reboot it rotated to `debug.log.1`). The post-reboot Al-Quran session
(pid 95, 00:32:33–00:33:03) mounted CLEANLY — both `directory mounted` lines
present, no "Device busy", no "fakelib unavailable" — and the app still failed
exactly the same (only the first 1–2 verses play). **The EVO/kernel mount
contention theory is dead: the failure is in the app, not the console
filesystem.**

The only detailed session log (pid 127, pre-reboot) showed: init → one error-9
TLS override → `play 2:2 (generation 2)` → then NOTHING for 2 minutes: no
decoding, no fetch failures, no rename failures, no EOF/advance. The cache held
two published .mp3 (001001, 001002) and four full-size .part files (001003,
001005, 002002, 003002) that never published. "Generation 2" with no earlier
play line: `toggle()` was silent — the user pressed triangle on some verse
(gen 1, unlogged), then scrolled; the `position_changed` follow (app.cpp:686)
fired `play(2,2)` (gen 2).

Static audit of every lock section, the ring feed, the mixer drain and the
advance path found no deadlock — all bounded. The stall is simply unobservable:
the decode wait loop polls silently forever when the target file never lands,
toggle() logs nothing, and the download loop says nothing between "fetch OK"
and "rename".

Build H (sha256 cb85e8e5af9c21aa9ecb449c4b366d6b5013468e6d89954f98c0b39db6579b72,
deployed via the new zftpd-web upload API — FTP :2120 was down after the reboot):

1. **Persistent log** (`src/runtime/runtime_shims.c`): stdout now opens
   `/app0/dev/app.log` first (the install folder on real disk — it survives the
   sandbox teardown that wipes `/download0`), falling back to the sandbox path
   when `/app0` is not writable. The log can then be pulled AFTER the app
   exits — no more "keep the app open" rounds. Pull it with:
   `POST /api/download/prepare` (form `paths=/data/homebrew/PPSA99040_noblequranps5/dev/app.log`)
   → `GET /api/download?id=<task_id>`.
2. **Traces**: toggle (start/pause/resume/ignored, with generation),
   `fetched SSSAAA (bytes)` after each transfer, `published SSSAAA` after a
   successful rename, a 10 s heartbeat in the decode wait loop
   (`waiting for SSSAAA (Ns)`), `decode SSSAAA abandoned (gen X -> Y)` when the
   reader changes verse mid-decode, and `ring full Ns ... (mixer starved?)` if
   the sink stops draining.
3. **Sample-rate fix**: the recitation resampled to 44.1 kHz while the mixer
   and hardware run at 48 kHz — audio played ~9% fast and sharp, with the ring
   draining faster than the decoder filled it (underrun stutter). kSampleRate
   is now 48000, matching `audio::kSampleRate`.
4. **kError parking no longer sleeps under the mutex** (it starved the download
   thread of the lock for whole polling rounds).

Also noted: the zftpd-web API changed after the reboot (old `/api/file/get` is
gone; `/api/list` now returns `ok/path/entries[].mtime`; downloads go through
`/api/download/prepare` + `/api/download?id=`; uploads through
`/api/upload/prepare` + `/api/upload-file` + `/api/upload/finish`).
`tools/deploy.sh` still targets FTP :2120 — use the web upload API when FTP is
down (verified: 48,752,585-byte eboot.bin round-tripped sha-identical).

### Unrelated pre-existing test failures

`make test-integration` shows 3 failures in `tests/test_tools.py`, all proven
pre-existing (identical on a clean HEAD checkout with the same `.env`):

- `test_undeploy_dry_run_resolves_only_current_title` — expects PPSA99999 but
  the repo resolves PPSA99040 (stale fixture).
- `test_init_derives_game_suffix_and_preserves_mode` — fails only when the
  suite runs under `make`: make exports the local `.env`'s `APP_CATEGORY=media`
  and the test copies `os.environ`, so the category leaks in (65536 != 0).
  Passes when run without that env.
- `test_deploy_dry_run_uses_mocked_build_and_no_network` — the test still
  exercises the ffpkg route that `tools/deploy.sh` retired (folder-only now).

`make format-check` / `make lint` fail the same way at HEAD: 326 clang-format
violations across 10 untouched files (the installed clang-format 22.1.8
disagrees with whatever version formatted the repo). Do not chase it; match
each file's existing style instead.

## Eighth test (2026-12-13) — root cause: curl hangs forever on a stalled fetch

The build H persistent log (`/app0/dev/app.log`, session at 00:41) told the
whole story:

```
[recitation] toggle 2:3 -> start (generation 1)
verify cb: overriding error 9              <- TLS handshake for 002003 began
[recitation] waiting for 002003 (10 s)    <- ...and then NOTHING, ever again
[recitation] toggle 1:1 -> start (generation 2)
[recitation] decoding 001001.mp3          <- instant: cache hit from an old session
... 1:1 plays, EOF, advance, 1:2 plays (cache hit) ...
[recitation] waiting for 001003 (10 s / 20 s / 30 s)   <- 001003 never fetched
```

Zero `fetched`, zero fetch-failure, zero mirror lines: **the download thread
hung inside `curl_easy_perform` on the session's first fetch and never
returned.** "Only 1:1 and 1:2 work" was really "only the cached verses work."

Root cause: curl has no response-header timeout. A server that completes the
TLS handshake and then sends nothing (plausible throttling of the console IP
after the earlier fetch storms) blocks `curl_easy_perform` indefinitely —
`CURLOPT_LOW_SPEED_*` only counts once data is flowing, and
`CURLOPT_CONNECTTIMEOUT` only covers connection setup. The mirror fallback
added in build G never got its turn because the primary fetch never *failed*.

Secondary observation: EVO Player was running during this session, and
ShadowMount again logged `handoff cleanup failed ... Device busy` +
`sandbox fakelib unavailable` for PPSA99040. EVO degrades the app sandbox on
every launch while it runs (proven for pids 122-127 pre-reboot and this
session). The post-reboot clean session (pid 95, build G) also failed, so
EVO is not the whole story — but tests should still run with EVO closed.

### Build I fix

- `CURLOPT_TIMEOUT 30` on every fetch: a stalled fetch aborts itself after
  30 s and the mirror fallback gets its turn.
- `CURLOPT_FRESH_CONNECT 1`: never reuse a possibly half-open connection.
- Traces around every fetch: `fetching SSSAAA` before the request,
  `fetched SSSAAA (bytes[, mirror], Ns)` after — stuck or slow fetches are
  now visible and measurable in the persistent log.

Deployed sha256 `2ff17c5224ebab4624b831effc3921951b80432d49865f5ad9581adb08e125c0`
(48,752,777 bytes, download-back verified; unit 12/12).

## Ninth test (2026-12-13) — audio works; 120 s/verse = degraded sandbox FS; triangle now stops

Build I result: audio played (2:3), but every verse took >1 min. The log:
`fetching 002003` -> `fetched 002003 (178176 bytes, 120 s)` and
`fetched 002004 (288768 bytes, 120 s)` — different sizes, IDENTICAL 120 s,
no timeout firing, no mirror attempt: the primary fetch "succeeded" slowly.

Root cause: EVO Player (pid 96) was running again (ShadowMount: `handoff
cleanup failed ... Device busy`, `sandbox fakelib unavailable`). The sandbox
data volume degrades while EVO holds it: writes crawl at ~1.5 KB/s, and curl
blocks inside its write callback — where `CURLOPT_TIMEOUT` is NOT checked
(curl checks timeouts between operations, not while stuck in a callback).
The network was never the problem: the 48 MB eboot upload to /data/homebrew
and the continuous /app0 log writes were both fast.

Also reported: "no way of stopping the audio" — `toggle 2:4 -> ignored while
loading` in the log. The old toggle paused while playing and ignored the
press entirely while loading.

### Build J fixes

1. **Audio cache moved to /app0/audio** (install volume = real disk): fast
   writes regardless of EVO, and the cache now persists across sessions
   (already-fetched verses never re-download). Probe-writable check with
   fallback to the old sandbox path; the choice is logged at init.
2. **Triangle = true stop**: playing/loading/paused -> stop (kIdle, target
   cleared, ring drained). `stop_locked()` bumps the generation so a decode
   wait or ring feed in flight aborts instead of hanging. The EOF path only
   queues the next verse while the recitation is still active (a stop landing
   at EOF no longer auto-advances).
3. **Diagnostics**: a 256 KB `fs probe` write timing before every fetch, and
   curl's own totals (`total/ttfb/conn/speed`) after every successful one —
   next session's log says exactly where any remaining slowness lives.

Deployed sha256 `784c84522afa2fbc734fb38dd54d052ecb409813307f12c248e808b812d6d35d`
(48,754,057 bytes, download-back verified; unit 12/12).

## Tenth test (2026-12-13) — the real culprit: curl blocks in TCP teardown, not the network or FS

Build J result: still slow (2 min for 2:4). The persistent log overturned
both remaining theories at once:

```
cache dir: /app0/audio (install volume)
fetching 002005                      <- prefetch at app launch
fs probe: 262144 bytes in 9 ms       <- /app0 writes: FAST
curl: total=0.3s speed=591321 B/s    <- prefetch DOWNLOAD done in 0.3 s
toggle 2:4 -> start                  <- reader presses triangle
waiting for 002004 (10 s ... 110 s)  <- ...and waits
fetched 002005 (161792 bytes, 120 s) <- prefetch "completes" 120 s later
fetching 002004 -> curl: total=0.2s speed=1203069 B/s  <- download in 0.2 s
waiting for 002004 (120-160 s)       <- hung again AFTER curl returned
```

The transfer completes in 0.2-0.3 s; the hang is AFTER `curl_easy_perform`
returns, inside `curl_easy_cleanup`'s TCP teardown: the server keeps the
connection alive and curl waits for the peer's side — up to the server's
keep-alive idle timer (~120 s, the classic value). The reader's verse was
stranded behind the prefetch's teardown hang, then behind its own. The
filesystem was never the bottleneck (probe: 8-9 ms per 256 KB); build I's
"exactly 120 s" fetches were this same hang, not the degraded sandbox.

### Build K fix

`SO_LINGER {1, 0}` via `CURLOPT_SOCKOPTFUNCTION`: close() sends RST and
returns at once instead of waiting for the server's FIN. Safe — every byte
of a completed transfer is on disk before cleanup runs.

Deployed sha256 `f61d93026ed5fd557d88a5a2b787fa453213fc5a4109e209c22591fadf9516d6`
(48,754,185 bytes, download-back verified; unit 12/12).

## Eleventh test (2026-12-13) — SO_LINGER wasn't enough: the block is the TLS shutdown; teardown goes detached

Build K result: still hung after the transfer (`curl: total=0.3s speed=1.1 MB/s`
logged, then 50 s+ of decode-wait heartbeats, no `fetched` line). SO_LINGER
only affects `close()` — which runs AFTER the actual blocker inside
`curl_easy_cleanup`: the TLS shutdown (`SSL_shutdown` waits for the server's
`close_notify`, which never arrives while the server considers the connection
keep-alive idle; it only unblocks when the server's ~120 s timer fires).

### Build L — three layers

1. `Connection: close` request header — the server closes right after the
   response, so there is no idle keep-alive window to wait through.
2. `SO_RCVTIMEO {2, 0}` on fetch sockets — bounds any read-driven block.
3. **Detached cleanup**: `curl_easy_cleanup` + `curl_slist_free_all` run on
   a detached thread, so the download thread never waits for teardown no
   matter what the server does. A file-scope `g_pending_cleanups` counter
   lets the destructor wait up to 3 s for stragglers before
   `curl_global_cleanup` (avoids a race at app exit; logs a warning if any
   are still pending).

Deployed sha256 `dca75b633ccde435d36ce9fa1b7c1240b863ea9a13f63c80130adbf41ef1394c`
(48,754,569 bytes, download-back verified; unit 12/12).

## Twelfth test — release art: BC7 background quality (2026-12-13)

**Symptom.** The Kaaba selection background looked "very distorted" on the
PS5 — blocky, with a purple/magenta colour cast — while the icon and the
in-app reading were fine.

**Cause.** `tools/make_background.py` writes BC7 in **mode 0** (two endpoints
per 4x4 block). That is fine for the old smooth charcoal gradient but destroys
a detailed photograph: every 4x4 block is forced onto a single line between
two colours. `make assets-check` still passes, because the file is a
format-correct BC7 DDS — the defect is quality, not structure.

**Fix.** Re-encode the photo with a real BC7 encoder
(`richgel999/bc7enc_rdo`, modes 1/5/6/7), then keep the repo's canonical
148-byte DDS header around its pixel body so the validator's expectations
(mip count field at offset 28 = 1) still hold:

```
git clone --depth 1 https://github.com/richgel999/bc7enc_rdo
cmake . -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_CXX_FLAGS="-include cstdint"
make bc7enc
./bc7enc -q bg_full.png pic0.dds pic0_unpacked.png   # then swap in repo header
```

Build notes: cmake 4.x needs `CMAKE_POLICY_VERSION_MINIMUM=3.5`; GCC 16 no
longer pulls `<cstdint>` in transitively, so `ert.h`'s `uint8_t`/`uint32_t`
need `-include cstdint`. Round-trip (encode -> decode) verified clean: crisp
Kaaba corner, legible gold calligraphy, smooth sky. Confirmed correct on TV.

## Thirteenth test — selection sound: music removed, Al-Fatiha recitation (2026-12-13)

**Request.** The title's highlight sound was a music track — haram, removed.
Replace with a short recitation of the first chapter (Al-Fatiha).

**What was done.** Encoded a 47 s Al-Fatiha (verses 1-7, Yasser ad-Dussary,
the same reciter the in-app audio uses) to `sce_sys/snd0.at9`:
decoded the MP3s to one 48 kHz stereo 16-bit WAV, normalised to the repo's
-28 LUFS selection standard (`loudnorm=I=-28:TP=-2:LRA=11`), then encoded with
`at9enc.py` (gmorb/source-port-ps5) which writes the RIFF WAVE +
`fmt`/`fact`/`smpl`-loop/`data` container the validator requires.

**Verification so far.** `make assets-check` passes (looped 48 kHz ATRAC9,
correct bitrate/loop metadata). ffmpeg decodes it cleanly (atrac9, 48 kHz,
stereo, 192 kb/s, 47.0 s, healthy RMS — not silence). A structural diff
against the ORIGINAL music `snd0.at9` that *did* play shows the `fmt` and
`smpl` chunks are identical (same tag, channels, rate, byte rate, align,
cbSize, channel mask, ATRAC9 GUID); only `fact[0]` (sample count) differs, as
expected for a different duration.

**Open.** On the console the title highlights with **no audio** — the music is
gone (intended) but the recitation does not play yet. Because the file is
structurally sound and decodes, the leading suspect is Shell/loader **audio
caching** (the background refreshed on TV; audio may not have). Next: fully
quit/relaunch or reboot/rebuild the title to bust the cache and re-test; if
still silent, re-examine the AT9 stream framing. `param.json` already carries
`pubtools.loudnessSnd0 = "-28.00"`. The old music file is kept only as a
structural reference (`/tmp/orig_music.at9`) — it must not be restored.

## Fourteenth test (2026-12-13) — highlight follows the recitation; snd0.at9 exonerated structurally

**Reported (two things).** (1) When a verse's audio finishes the recitation
correctly advances to the next verse, but the reader highlight stayed on the
finished verse. (2) The Al-Fatiha selection sound still plays nothing on
highlight (the Thirteenth test's open issue).

### The Mushaf now follows the recitation (build M)

Root cause: the wiring was one-directional. A running recitation follows the
reader (`position_changed` -> `recitation_->play(...)`, app.cpp), but
`advance_recitation()` only moved the audio target — nothing moved the
reader's `sura_`/`aya_`, so the glow stayed on the finished verse.

Fix: `ReadingView::follow(sura, aya)` — moves the highlight to an explicit
verse WITHOUT `open()`'s scroll reset (no-op when already current; rebuilds
the layout and resets scroll only when the surah changes;
`ensure_current_visible()` glides the new verse into view exactly as
`step_ayah` does for manual navigation). `advance_recitation()` calls it
after `play()`, then refreshes the bookmark marker and the persisted
position for the new verse — the same housekeeping the `position_changed`
path does. The kAyah-repeat branch needs nothing: the verse does not change
and the reader is already current.

Deployed via `tools/http_deploy.sh` (98 files): eboot.bin sha256
`55c0552f3e60a08d1c7425018f718b53c5de3220f1eba1eddaffad917c89b779`
(48,755,273 bytes, download-back verified; unit 12/12; the 3 integration
failures are the documented pre-existing ones). Awaiting the TV check:
verse-boundary AND surah-boundary advance should move the glow; the
bookmark marker and saved position should follow too. Do not commit until
hardware verifies.

### snd0.at9: chunk-level diff vs the known-good reference — the file is fine

The old selection music was restored from git (`git show b9f580d^:sce_sys/
snd0.at9`, 360,616 bytes) and diffed against the Al-Fatiha file chunk by
chunk:

- Chunk layout identical: RIFF/WAVE, `fmt`@20 (52 B), `fact`@80 (12 B),
  `smpl`@100 (60 B), `data`@168; RIFF size fields correct in both.
- `fmt` BYTE-IDENTICAL (tag 0xFFFE, 2 ch, 48 kHz, 24,000 B/s, align 512,
  cbSize 34, mask 0x47E142D2, ATRAC9 GUID ba368d4d-...).
- `fact` differs only in the sample count (720,000 -> 2,257,329); the two
  trailing fields (256, 256) are identical.
- `smpl` differs only in the loop-end sample (720,855 -> 2,257,328), which
  tracks duration; both loop ends sit inside their files' actual data.
- `data` is an exact multiple of the 512-byte frame in both (704 / 2,205
  frames). Both `fact` counts sit slightly under the frame-rounded sample
  total (720,000 < 720,896; 2,257,329 < 2,257,920) — the KNOWN-GOOD file
  has the same property, so the Shell tolerates it.

Verdict: structurally equivalent to the reference that played. The silence
is a Shell-side presentation cache / title-registration issue, not the
stream. Remaining steps are console-side: fully quit + relaunch the title
(or reboot the console) to bust the cache. If still silent after a clean
boot, the last resort is a shorter clip (~15 s, the reference's duration) —
but the structural evidence says the file is not the problem. The music
reference must NOT be restored (standing constraint: recitation only).

## Fifteenth test (2026-12-13) — triangle gestures, circular icon, snd0 cache ruled in/out

**Requested.** (1) Triangle should pause (tap) and restart the current verse
(hold); the legend's "Recite" row becomes "Play / Pause" with a "Hold to
restart" sub-hint. (2) The launcher icon should show only the round
medallion on a transparent surround, like ShadowMount's. (3) The selection
sound is still silent after a fresh app launch.

### Triangle: tap = pause/resume, hold = restart (build N)

`RecitationPlayer::toggle()` regains pause semantics (build J had made the
button a plain stop): kPlaying -> kPaused with the ring drained so the pause
lands at once (the decode loop already freezes on kPaused and keeps its file
position, so resume continues mid-verse); kPaused -> kPlaying; kIdle/kError
-> start. A press while kLoading still cancels the fetch — the escape hatch
the pause-only mapping needs ("no way of stopping the audio" was about
presses during a slow fetch being ignored).

New `RecitationPlayer::restart()`: a fresh generation for the CURRENT target
(the decode loop reopens the file from the top) plus a ring drain, so the
verse restarts from its beginning without the already-heard tail bleeding
in. No-op when nothing is loaded.

Gesture decoding lives in App (reading screen): the hold accumulates per
frame while `is_held(north)`; at 0.6 s the restart fires once (latched per
press); the tap fires on RELEASE and only if the restart did not — so a hold
is never also read as a pause, and a fast press+release between frames still
registers as a tap (the kit's tracker accumulates edges across samples).
Hold state resets in `enter_reading()` (the button may be physically held
from the previous screen).

Legend: the triangle row reads "Play / Pause" with a sub-row under it — a
smaller triangle glyph plus "Hold to restart" — so one button reads as two
gestures.

### Icon: circular alpha mask

icon0.png is now RGBA: the medallion (radius 211 at 512x512, measured from
the bright-pixel bounding box, center 256,256) keeps its pixels; everything
outside is alpha 0 with a 2 px feather on the edge. Verified pixel-exact:
no alpha beyond r=213.5, corners fully transparent, edge smooth over a
magenta composite. The validator only checks PNG magic + 512x512, so RGBA
passes. The faint decorative background ring is outside the medallion and
goes transparent with the rest. Credits note the transformation.

### snd0.at9: the registered copy is current — the shell cache or the bitstream

The kit's docs note the console copies sce_sys to `/user/app/<TITLEID>/sce_sys`
and `/user/appmeta/<TITLEID>` at registration (~10 s after the folder stops
changing). Checked on the console: both copies exist and hold the NEW
Al-Fatiha file (1,129,128 bytes, mtime after the deploy), and the appmeta
copy is byte-identical by sha256 download-back (f39969c9...). So the "stale
registered copy" theory is dead — the Shell has the right file and stays
silent.

Bitstream comparison vs the known-good music reference: the reference's
frames start with varying header bytes and long zero runs (`2e cd c1 e1 00
00 00 00 00 00 01 9c ...`), the at9enc.py output uses a uniform 4-byte sync
(`26 4d 53 e0`) per frame. Both decode in ffmpeg; the layouts genuinely
differ. Remaining suspects, in order: (a) a Shell audio cache that survives
re-registration and only clears on a console reboot; (b) the at9enc.py
bitstream being something the Shell's ATRAC9 decoder rejects (ffmpeg is
more lenient). A console reboot discriminates: sound after a clean boot =
cache; still silent = bitstream, and the next step is a different encoder or
a re-framed stream, not more of this file.

## Sixteenth test (2026-12-13) — navigation gating, analog verse glide, search

**Requested.** (1) Selecting a verse with RT auto-played audio even when the
recitation was stopped or paused — navigating must not start audio the reader
did not ask for. (2) LT/RT analog pressure should move through the verses
quickly, the rate scaling with the pressure; the right stick up/down should
mimic it. (3) R3 (right-stick press) should open a search popup over
everything — page, juz, chapter and verse numbers, verse text, chapter titles
— with results in priority order ("18" lists chapter 18 with its title text
first, then juz 18, then page 18…).

### Navigating no longer starts audio (build O)

The position_changed handler in app.cpp gated on `state() != kIdle`, so a
PAUSED recitation resumed on the new verse every time the reader moved. Now:
kPlaying/kLoading → the recitation continues on the new verse (the "keep
playing" case); kPaused → stop() outright, which guarantees the next triangle
press starts the highlighted verse fresh instead of resuming the paused one;
kIdle/kError → silent, the highlight simply moves.

### Analog verse glide (build O)

ReadingView::handle() now takes dt. A tap on R2/L2 still steps one verse;
holding repeats after a 0.40 s initial delay with the interval scaling from
0.36 s (lightest touch) to 0.10 s (full pull) — glide_interval(pressure). The
right stick steps at once on a fresh deflection past the deadzone and then
repeats on the same scaled interval by |stick2_y| (down = next, up = prev).
Both obey the navigation gating above. Legend: a right-stick row ("Search" /
"Up/Down glides verses"); row gap 64 -> 58 to fit twelve rows.

### Search (build O)

New QuranSearch (src/quran/search.{hpp,cpp}) — pure in-memory queries over the
bundled database, rerun on every keystroke:

- "S:A" (e.g. 2:172) → one exact hit.
- A bare number → the chapter (with its Arabic title), the juz, the page and
  the global verse that carry it, in that order.
- Text → surah names (Arabic, transliteration or English, ASCII-folded), then
  verse matches in the Arabic or the translation, each with a snippet cut on
  UTF-8 boundaries around the first match.

The UI: R3 from the reading screen opens the search screen — a query field,
the results list in priority order, and an on-screen keyboard (digits, Latin,
the Arabic letters in abjad order plus the hamza forms, DEL/CLR/SPACE). L1/R1
switches pane between keyboard and results; Cross types a key or opens the
focused result; Circle or R3 closes back onto the Mushaf. The recitation
keeps running while searching; jumping to a result enters the reading screen
at that verse, and the return point stays the Mushaf.

Tests: four new unit tests (numeric ordering, direct reference, blank /
out-of-range, name and text) run against the bundled assets/quran.db.

**Superseded (builds Q/R, then S, 2026-12-13).** The hand-rolled keyboard
and the R3 binding described above were replaced: Screen::kSearch now uses
the kit's standard SearchField + Keyboard components (QuranSearch stays the
provider), the touchpad click opens/closes search (build S), and the search
screen is silent — no pad rumble on the field or keyboard. R3 no longer
does anything search-related.

### snd0 update (2026-12-13, session 16) — now a console-wide symptom

Zakir reports the selection sound is dead for EVERY app, not just Al-Quran,
and the usual "DTS audio" popup that accompanies a playing selection sound no
longer appears at all. A bad `snd0.at9` inside one app folder cannot silence
other apps, so this effectively retires the "at9enc.py bitstream" theory and
points at the console's UI-audio subsystem being in a stuck state (the same
shell cache hypothesis, now with cross-app evidence). The pending console
REBOOT is the discriminating test: sound returning after a clean boot (for
any app) confirms console state and clears my file of suspicion; a title
still silent while others work would re-open the bitstream question. Do the
reboot + re-jailbreak, then re-test the Al-Quran selection sound.

### Correction (2026-12-13, session 17) — not console-wide; app-specific

The stuck-console theory is retired. Zakir's follow-up test (verbatim): "i
had to quit evo pro propelry for the main maneu audio to work again, but
the quran icon audio still does not work, other icon apps audio works
fine." Two separate things: the main-menu audio came back only after
quitting EvoPro properly — EvoPro was interfering with the audio path, not
our snd0 — and once that was done, OTHER icon apps' selection sounds worked
while Al-Quran's stayed silent. The Shell's ATRAC playback is therefore
healthy; the silence is specific to OUR snd0.at9, which re-opens the
at9enc.py bitstream as the prime suspect (its uniform frame sync `26 4d 53
e0` vs the known-good references' varying headers `2e cd c1 e1` / `1d cd 01
e1`). Moot for the release: snd0.at9 was removed from the v1.0.0 package
entirely — icon audio is optional, and the icon + all in-app audio ship and
work.

## Seventeenth test (2026-12-13) — fast-scroll freeze: dead watchdog, write storm, new instrumentation (build P)

**Reported.** Fast verse-glide (RT/LT hold or right stick) freezes the screen
after ~10-15 verses on large surahs; the freeze lasts minutes and then clears
on its own. Reproduced once; the console was never rebooted in between.

### Evidence from the frozen session's app.log

- The main loop stayed ALIVE through the freeze: GPU driver counters kept
  advancing (110k -> 120k calls) while the picture sat frozen.
- Zero app-level lines during the whole episode. The recitation was idle —
  the 002024 fetch was a prefetch, and no "decoding"/"waiting for" lines ever
  appeared — so no audio path was involved.
- The frame-stall watchdog logged NOTHING. That is because it was dead code:
  main.cpp clamps dt to 50 ms before calling App::update() (animation
  stability), so its `dt > 0.15f` check could never be true. It has never
  fired in any build. Frame-time evidence for the episode simply does not
  exist — which is why the cause could not be proven from this log.

### What was fixed (build P)

1. **The write storm was real.** Every glide step fired position_changed ->
   persist -> record_history -> a SQLite INSERT, up to 10x/second on the UI
   thread, with SQLite defaults (rollback journal, synchronous=FULL):
   fsync-bound writes on the sandbox filesystem. The intended "save at most
   every ten verses" throttle was dead code — the inner block re-set a flag
   that was already true. Now ReadingResult carries `save_position` on every
   10th step; App persists on that flag only. Leaving the screen
   (leave_reading) and deliberate surah changes still persist, so no position
   is lost.
2. **Store pragmas.** UserStore::open now sets `journal_mode=WAL` +
   `synchronous=NORMAL` and creates an index on history(seen). A filesystem
   that cannot do WAL silently keeps the rollback journal.
3. **The watchdog now measures REAL frame time** via hui::sys::monotonic_us()
   between update() calls (immune to the dt clamp), logging
   `[app] frame stall: dt=... screen=... reading=S:A`, rate-limited to one
   line per 2 s. The old duplicate/dead block is gone.
4. **Glide heartbeat.** During a sustained glide episode the reading view logs
   `[reading] glide S:A scroll=... target=... blocks=N` once per 2 s. The
   next episode then identifies itself from the log alone:
   - heartbeat lines CONTINUE while the picture is frozen -> view/scroll bug;
   - heartbeat goes QUIET while a button is held -> input never arrived;
   - `[app] frame stall` lines appear -> main thread blocked (and the dt
     says how long).

Honest status: the freeze cause is NOT proven — the dead watchdog meant zero
frame-time evidence during the episode. Build P removes the one demonstrated
per-step pathology (the fsync-bound write storm) and instruments every
remaining hypothesis. If it recurs, app.log will name the layer.

## Eighteenth test (2026-12-13) — post-release batch: touchpad search, silent search, bismillah overlap, sfx manifests (build S)

**Confirmed on TV.** The v1.0.0 follow-up batch (commit 50c6a77): "yes allis
working fine" — touchpad search + legend, silent search screen, bismillah
layout, sound manifests.

What changed:

- Search moved from R3 to the touchpad click (open/close toggle); the legend
  gained a touchpad "Search" row and the right stick was relabelled "Verse
  glide" (reading.cpp kRows, app.cpp Action::touch).
- The search screen no longer rumbles the pad: SearchField + Keyboard
  style.sounds.rumble = 0 — the kit rumbles on focus/keys by default; the
  settings lists already used this pattern.
- Bismillah overlap FIXED — root cause found: verse blocks drew at
  `block.top - scroll_` while the bismillah and the clip live in body-content
  space, so the first verse of every surah drew 216 px high, clipped and
  under the bismillah. Both draw sites (the draw() cull and draw_block())
  now map through layout_.body_top; step navigation lands verses visibly
  instead of off-clip.
- Search pick safety: a recent-query row (tag 0, empty detail) could index
  search_hits_[0] with an empty/stale list — only real hits (non-empty
  detail, tag < size) open a verse now.
- Sound-bank manifests: the log showed the bank loading 0 files — opendir on
  the app volume answers empty while the files are there, so every UI cue
  fell back to a synthesised tone. build.sh now writes index.txt per sound
  set (glass, paper); the bank reads the manifest before listing. dist = 99
  files.
- Frame-loop stall attribution added (main.cpp): any frame whose work exceeds
  150 ms logs a per-phase breakdown (pad / tracker / update / cues / draw /
  present). This instrument caught the freeze root cause below.

**Reported during the same session:** the triangle button sometimes slow to
react while recitation audio plays; the app froze while pause/resuming;
changing chapters back and forth froze as well.

## Nineteenth test (2026-12-13) — freeze root cause: unbuffered log syscalls (build T)

**Confirmed on TV.** "perfect" — the freezes are gone after the buffering fix.

### Evidence

Build S's stall breakdown caught 29 stalls in one session. The big ones
(0.9 s – 18.7 s) all landed in the PRESENT phase — but the driver's own
present-perf counters said flip/vblank = 0.003 ms, so the GPU was never the
bottleneck. Every big stall sat right after a driver diagnostic dump: the GL
driver prints ~13 lines every 10 000 draw-prepares (PS5_DRAW_PROFILE in
ps5_screen.c), from inside the render loop, on the main thread.

The cost multiplier was ours: runtime_shims.c had stdout/stderr UNBUFFERED
(_IONBF) — every log line was an immediate write() syscall on the /app0
volume. That explains every symptom:

- Pause/resume freeze + slow triangle: the "[recitation] toggle -> pause"
  log fires synchronously from App::update on the main thread.
- Chapter-switch freeze: position persist + logging on the same volume.
- Random present-phase stalls: the driver's periodic dump inside the render
  loop.
- The ~0.9–1.9 s UPDATE stalls: the frame-stall watchdog's own log cascading
  into the next frame.

### The fix

- runtime_shims.c: setvbuf _IONBF -> _IOFBF 32768 on stdout + stderr, so the
  driver spam and app logs batch into one syscall per 32 KiB. Trade-off: up
  to 32 KiB of the newest log lost on a hard kill; catchReturnFromMain()
  still flushes, and the stall report force-flushes stdout (main.cpp).
- Verified: clean build, 16/16 unit tests, deployed build T (eboot sha
  0e6cfda3...4b9db7; the "stall breakdown" string is present in the binary).

Honest status: the per-write cost of the volume was inferred, not measured
directly (an fs probe showed 262 KB in 12 ms — large writes are fast; the
small-write behaviour differs). What is proven: the stalls moved into the
buffered streams' callers, the GPU was never blocked (0.003 ms flip), and
the user-confirmed freezes stopped. If anything recurs, the breakdown line
names the phase and the flush guarantees it is on disk.

## Showcase video jitter — RESOLVED 2026-12-19: reader straddle freeze (owner-verified)

Owner report after the pink-gold / prune / pacing deploy: residual jitter,
worst at the end of each verse ("very apparent when at the end of a verse,
other times not as bad"), later counted every 5-10 s, then every 6-8 s on the
home fish backdrop. Two separate defects, both fixed and hardware-verified.

- Root cause 1 (`a5310a1`): `RecitationPlayer::decode_loop`'s verse-parked
  branch held `mutex_` across its 40 ms poll sleep — the `lock_guard`
  scoped the whole branch and `sleep_for(kPoll)` ran inside it, so every
  frame of the end-of-verse window queued behind the sleeper. The 009
  forensic log proved it: `rec_lock` pinned at ~40,11x µs (== `kPoll`) on
  every stalled frame, with `pre` 36-38 ms (preshape's locked `surah()` /
  `ayah()` reads) and `draw` ~80 ms (the showcase draw's two locked
  accessor pairs) stacking on top. The parked branch only runs while a
  finished verse sits parked — exactly the owner's verse-end window. The
  parked-error and file-wait branches had already been moved outside the
  lock; this was the last sleep-under-lock in the file.
- Fix 1: narrow the lock scope (the reopen decision under the lock), sleep
  outside it, branch semantics unchanged. Hardware-verified: the verse-end
  flood (`total=158 update=76-78 draw=80`) collapsed; the post-fix log's
  only stall line is the one-time startup frame (`draw=149`, video shader
  compile + first upload) with `rec_lock=0 rec_tot=0 pre=1`.
- Root cause 2 (named 2026-12-19 by the unbuffered diag trail,
  `dev/vid_diag.txt`): `HttpByteReader::read()` blocked on a fresh range
  GET (~235 ms) whenever a sample read STRADDLED the end of the current
  prefetch window — the read-ahead window holding the next 2 MB was parked
  but unreachable because the swap demanded an exact window-start match.
  Window lifetime at clip bitrate is ~6.5 s, so the freeze landed once per
  GOP-periodic boundary: `worker read stall 231-243 ms` at samples
  229/411/604/799/998, each followed by a 268-289 ms publish gap while the
  main thread stayed clean (5 s frame-window max 39-43 ms). That was the
  owner's "every 6-8 s" hitch on the fish backdrop.
- Fix 2: splice read — head from the current window, tail from the
  read-ahead window, then hand the read-ahead over and re-arm the helper
  thread; boundary crossings never touch the network. The backdrop cost
  also dropped with the NV12 rework (worker publishes pitched NV12 planes,
  the GPU converts BT.709, the kit batch presents) — the old 8 MB RGBA
  upload and 34 ms scalar convert are gone.
- Verified: owner 2026-12-19 on the splice build: "perfect! well done".
- Ruled out along the way: ring-slot tearing (generation guard), read-ahead
  window holes (contiguity enforced), GPU driver dumps (present ~0-1 ms),
  launch priming of the video worker (reverted — made it worse), main-thread
  stalls (clean throughout the final pulls), PBO async upload (hardware
  rejected the unpack path — reverted).
- Related same day (`f5548f1`): between-clips transitions. The warmer thread
  pre-opens the next clip during the current one's playback, so a warm hit
  switches on a decoder open + first frame with `clip_ready_` held up — no
  loading bar. A miss (failed warm, skipped clip, reshuffle boundary, or a
  clip too short for the pre-open to land) falls back to the bar over the
  frozen frame. Owner: "working but sometimes not … fine for now".
- The "shapes" report (owner 2026-12-19: "bg just changed into shapes")
  resolved as content, not a fault: the backdrop had switched to a
  **Patterns** category clip (abstract light/geometric videos — "North
  Spaces Motion", Elastic Gradients, Light Leaks). Those stay in the
  rotation (owner: "they are nice"). A first-surface-hold guard added on
  the assumption the shapes were decoder garbage was reverted as
  unnecessary; the 8-bit HEVC profile gate (condemning profile > 1 before
  decode) remains the real defence against true 10-bit garbage.
