# t8 repair report — t5 PF-F / PF-I hard-threshold failures

Status: **completed**. Scope: `lsp/` only (two production files + one new test file +
README note + this report). No contract threshold or existing test assertion was
relaxed. Evidence of the original failures:
`scripts/jadeer-lsp-verification-evidence/raw/finding-PF-F.txt` / `finding-PF-I.txt`
and `tests/lsp-independent/REPORT.md` (t5 run of 2026-12-25T06:31Z).

## Failures fixed

| t5 ID | Symptom | Root cause | Fix |
|---|---|---|---|
| PF-F (T5-F1) | 50 didChange on one doc (debounce 0, ~20 ms apart, real CLI): same-document max in-flight native children = 2 (11 overlap pairs, 4–14 ms). | `_pump` only counted global active jobs. A superseded job stayed active (and its child was still dying after SIGTERM) while the queued successor for the same URI was started because a second global slot was free. | `lsp/diagnostics.js`: added `activeByUri` (per-URI active job count). `_pump` now only starts the first queued job whose URI has no active job; a blocked job stays queued, later jobs for other documents may use free slots (no head-of-line blocking / no serialization). `_jobFinished(job)` decrements the per-URI count and re-pumps. A job stays active until its native child has closed/settled (cancelled waits for close or the kill grace) **and** its temp workspace cleanup finished. |
| PF-I (T5-F2) | 4001-file shadow tree aborted after ~6 s (copy/stat/write per file before noticing `files > 4000`); >32 MiB case was already ~108 ms. | The single walk both counted and copied, so the limit was only noticed after ~4000 files had already been read/written. | `lsp/shadow.js`: added `scanShadowCandidates(root, limits, signal)` — a **read-only pre-scan** run before `mkdtemp` and before any copy. It walks with `readdir({withFileTypes:true})`, skips symlinks/junctions and `.git`/`node_modules` at any depth, counts regular `*.jde` files and aborts during the walk as soon as the file count exceeds the budget (no `stat`, no read). Only when the count fits are sizes added in 64-wide async batches and checked against the byte budget. Overlays are validated up front and their count/bytes are included in the budget. `materialize` copies only the pre-scanned file list afterwards (byte-limit re-checked with actual read bytes). |

## Changed files (all under `lsp/`)

- `lsp/diagnostics.js` — `activeByUri` map; `_pump` per-document gate + first-eligible
  selection; `_jobFinished(job)` per-URI accounting; `stats().activeDocs` additive field.
- `lsp/shadow.js` — new `isSafeShadowRelative`, `scanShadowCandidates`; `materialize`
  now validates entry/overlays, pre-scans (count + bytes) and only then creates the temp
  dir and copies; copy phase uses the pre-scanned list; exports `isSafeShadowRelative`,
  `scanShadowCandidates`. Normal within-limit semantics (`files`/`bytes` counters,
  overlays, `.jde`-only, skip rules, mapBack, cleanup) unchanged.
- `lsp/tests/perf-repair.test.js` (new, 5 tests):
  1. PF-F — one doc, 12 rapid replacements (debounce 0, 10 ms apart) with fake children
     whose killed-child close is delayed 35 ms: per-document max in-flight = 1, published
     versions monotonic, final version = last input, final publish prompt, idle → no
     active job/temp dir.
  2. PF-F — two documents interleaved: global max reaches 2 (both slots still used, not
     serialized), per-document max = 1, both documents finish at their latest version.
  3. PF-I — 4001-file tree: direct `shadow.materialize` rejects `shadow-limit` in < 2 s
     with **0** `fs.promises.readFile`/`writeFile` calls and no new `jadeer-lsp-*` dir;
     end-to-end server (fake CLI) publishes `{version:1, diagnostics:[]}`, logs
     `shadow-limit`, zero spawns, < 2 s, no temp residue.
  4. PF-I — >32 MiB tree (33 × 1 MiB): same assertions (pre-scan rejects before any
     read/write/temp dir; server publishes `[]` + `shadow-limit` + 0 spawns in < 2 s).
  5. PF-I boundary — a tree exactly at the file and byte budget (with an overlay) is
     still materialized with overlay applied; one byte below the byte budget →
     `shadow-limit`.
- `lsp/README.md` — diagnostics section now documents the pre-scan and the per-document
  dying-child gate.
- `lsp/IMPLEMENTATION_REPORT_t8.md` — this report.

No other production file was touched (notably `nativeCheck.js`, `server.js`,
`features.js`, `client.js`, `src/`, `extension.js`, `package.json`, `docs/` are unchanged).

## Verification (commands run after the fixes)

1. `node lsp/tests/run.js` → **exit 0**; 13 files / 13 passed; **178 tests, 178 pass,
   0 fail, 0 skip** (previously 173; +5 new PF regression tests). All t2/t3/t4 tests
   (A/P/N/DIAG/POS/features/client/extension helpers in `lsp/tests`) still pass.
2. `node tests/vscode-toolkit/run.js` → **exit 0**; 137 tests / 137 pass.
3. Legacy 109: `node --test --test-concurrency=1 tests/vscode-toolkit/<13 old *.test.js>`
   (all `*.test.js` except `lsp-*.test.js`) → **exit 0**; 109 tests / 109 pass.
4. `node tests/lsp-independent/run.js --suite=perf --id=PF-F,PF-I` → **exit 0** (final run):
   - `[PASS] PF-F … (1.17 s) — native spawns=50, max in-flight=1, overlapping pairs=0,
     max overlap=0 ms, publishes=2, final version=51, final latency after last change=42 ms`
   - `[PASS] PF-I … (4.27 s) — 4001 files: aborted in 14 ms, spawns=0, temp cleaned;
     >32MiB (33x1MiB): aborted in 2 ms, spawns=0, temp cleaned (hard ≤2000 ms each)`
   Earlier run: PF-F spawns=51, max in-flight=1, latency 35 ms; PF-I 22 ms / 3 ms.
5. `node tests/lsp-independent/run.js` (full t5 suite, regression confidence) → **exit 0**;
   `checks: 171, passed: 171, failed: 0` (previously 169/171 due to PF-F and PF-I).
   This run — like the official verify command — made t5's runner refresh its own
   `scripts/jadeer-lsp-verification-evidence/raw/` result files (expected harness output;
   the final `--suite=perf --id=PF-F,PF-I` run left `filtered-results.*` with the PF
   results). No source outside `lsp/` was edited by this task; t5 will re-run for final
   evidence.

### Why the new tests would have failed before

With the old `_pump`, the PF-F fake child stays alive 35 ms after `kill()`; the next
change (10 ms later) starts its successor immediately in the free second global slot,
so `perDocMax` would be 2. With the old `materialize`, a 4001-file tree reads and writes
thousands of files before `files > 4000` is noticed, so the `readFile` spy would be
non-zero and the elapsed time would exceed the 2 s assertion.

## Notes / residual

- The dying-child gate releases when `nativeCheck` settles: for a killed child that is
  its `close` event, or the 1500 ms kill-grace expiry (after SIGKILL) for unresponsive
  children. Real `jadeer.exe` exits on SIGTERM immediately; the t5 PF-F run shows zero
  overlap and 51 spawns for 51 inputs (each previous child was reaped before the next
  spawn).
- Global FIFO is preserved **among eligible jobs**: a job whose document is still
  draining is skipped so other documents can use the two global slots; it stays at its
  queue position and is picked first when its document is free again. D19 (5 docs,
  maxActive=2) and the new two-document test cover this.
- `whenIdle()` still resolves only when `active === 0 && queue.length === 0`; blocked
  jobs keep `queue` non-empty and their dying job keeps `active > 0`, so shutdown/exit
  cleanup waits as before.
- The pre-scan adds one readdir walk + (when the count fits) bounded `stat` calls to the
  normal shadow path. PF-H (200-file shadow + native check) is unaffected; the full t5
  perf suite should be re-run by t5 for final evidence.
