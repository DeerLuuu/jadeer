# t2 implementation report — minimal LSP server core (JSON-RPC + documents + diagnostics)

Status: **completed** (implementation + self-tests). Scope: `lsp/` only.
Contract: `docs/JADEER_LSP_CONTRACT.md` v1.0 FROZEN (t1). No file outside `lsp/` was
created or modified by t2. No npm dependency was added; the server only uses Node
built-ins and read-only repository modules (`src/vscode/scanner.js` for root probing).

## Verification

```text
node lsp/tests/run.js
=> exit 0
   11 test files, 11 passed, 0 failed
   143 tests, 143 passed, 0 failed, 0 skipped
```

Per-file totals: `config` 4, `diagnostics` 23, `documents` 7, `entry` 6, `jsonrpc` 10,
`native` 15, `nativeCheck` 13, `positions` 16, `rootProbe` 10, `server` 31, `shadow` 8.
`run.js` executes every `lsp/tests/*.test.js` in its own Node process, sequentially, and
propagates a non-zero exit code. Tests use `node:test` (Node ≥ 18); production code is
CommonJS and Node ≥ 16.17 compatible.

Also re-ran `node tests/vscode-toolkit/run.js` after the work: 109 pass / 0 fail (no
`src/vscode`, `extension.js` or `package.json` changes were made).

Real native CLI tests use `build/Release/jadeer.exe` (present on this machine; they skip
only when it is absent). No test was skipped. After the runs `%TEMP%` contains no new
`jadeer-lsp-*` directory created by this work (the pre-existing `jadeer-lsp-audit-*`
from the t1 audit remains untouched), and the fixture trees
(`compiler/fixtures/diagnostics_json`, `lsp/tests/fixtures`) are byte-identical
(checked by before/after recursive SHA-256 snapshots).

## Files (all new, all under `lsp/`)

Production:

| Path | Content |
|---|---|
| `lsp/server.js` | entry (`--stdio`/`--version`/`--help`, invalid usage → exit 2), `createServer(options)`, lifecycle state machine, request queue (deferred to the next macrotask so same-chunk `$/cancelRequest` wins), validation, dispatch, frozen capabilities, diagnostics wiring, exit/EOF/signal handling, stderr-only logging |
| `lsp/jsonrpc.js` | incremental Content-Length frame decoder (UTF-8 bytes, 16 KiB header / 32 MiB body limits, fatal-error detection), `encodeFrame`, message classification, `ERROR_CODES`, response/error/notification/request constructors (reusable by t4's client) |
| `lsp/config.js` | `SERVER_NAME/VERSION`, all frozen limits/defaults of §4.9/§8.1, `normalizeInitializationOptions`, `DEFAULT_CONFIG` |
| `lsp/positions.js` | line model, `positionToOffset`, `offsetToPosition`, `scalarColumnToUtf16`, `nativeSpanToRange`, `fallbackRange`, `lineContentAt/Length`, per-doc line-table cache |
| `lsp/documents.js` | `TextDocumentStore` (`open/change/save/close/get/entries/values/all/uris/clear`), verbatim text, `jadeer` filter, generation counter; re-exports position helpers |
| `lsp/rootProbe.js` | import-resolution-first `findProjectRoot` (12 ancestors, shared scanner tokens, absolute non-std imports), nearest `main.jde` fallback, `extractAbsoluteImports` |
| `lsp/shadow.js` | `materialize` (object or positional contract call), `createIsolatedWorkspace`, `TempRegistry`, `mapBack`, `relativeInside`, `isPathInside`, `ShadowError`; .jde-only copy, symlink/.git/node_modules skip, limit/abort cleanup |
| `lsp/nativeCheck.js` | `runNativeCheck({...spawnImpl})`: frozen argv, spawn options, stdout/stderr bounds, timeout + 1500 ms grace, AbortSignal cancellation, exit classification, ENOENT `.exe` retry (Windows), `validateDiagnosticDocument` (§6.3) |
| `lsp/diagnostics.js` | `Diagnostics` scheduler: debounce/immediate, generation/version guards, FIFO + max-2 concurrency, direct-vs-shadow plan, untitled/isolated workspace, attribution filter, native→LSP mapping, downgrade clearing, bounded exit cleanup |
| `lsp/features.js` | **placeholder** (returns empty results); t3 replaces it with the five real handlers. The server tries it lazily; its absence/error → handlers unavailable (`-32601` for the five methods once a doc is open) |
| `lsp/README.md` | server usage, protocol surface, configuration table, diagnostics semantics, file map, t2→t3 interface, testing, v1 limitations |
| `lsp/IMPLEMENTATION_REPORT_t2.md` | this report |

Tests and helpers:

| Path | Content |
|---|---|
| `lsp/tests/run.js` | sequential runner with summary and exit-code propagation |
| `lsp/tests/jsonrpc.test.js` | frame codec: byte-length Content-Length, splits, multi-frame chunks, CL=0, fatal table, classification |
| `lsp/tests/positions.test.js` | POS01–POS17 |
| `lsp/tests/documents.test.js` | store semantics and verbatim text |
| `lsp/tests/config.test.js` | constants + normalization/clamping |
| `lsp/tests/rootProbe.test.js` | import extraction, D07 root matrix, app/lib counter-example, 12-level cap, fallback |
| `lsp/tests/shadow.test.js` | copy/skip/overlay, limits, traversal rejection, abort, isolated workspace, registry, mapBack |
| `lsp/tests/nativeCheck.test.js` | fake-spawn unit tests: schema validation, exit classes, invalid outputs, bounds, timeout/grace, cancel, spawn errors, `.exe` retry |
| `lsp/tests/server.test.js` | in-process LSP-A01–A18, server-side LSP-N01–N13, real-child fatal exit + shutdown/exit timing |
| `lsp/tests/diagnostics.test.js` | fake-CLI scheduler/diagnostics: D07, D08, D12–D25, D27(fake), D28, D29, D30, D32, D33, D35, D36, PF-F |
| `lsp/tests/native.test.js` | real `jadeer.exe` through the in-process server with a recording spawn wrapper: D01–D06, D09–D11, D26 control, D28, D31, D27 snapshots, POS16 real output, spawn audit, PF-A/PF-J/PF-K server timing |
| `lsp/tests/entry.test.js` | `--version`, `--help`, invalid usage exit 2/stdout empty, `--stdio` handshake over a real child, `require()` side-effect check |
| `lsp/tests/helpers/peer.js` | strict frame peer, predicate waits, `strictParseFrames` |
| `lsp/tests/helpers/fakeCli.js` | deterministic EventEmitter fake child for `spawnImpl` (outputs/exit/hang/kill behaviour/errors) |
| `lsp/tests/helpers/harness.js` | in-process server harness (PassThrough streams, real codec, fake exit code capture) |
| `lsp/tests/helpers/tmp.js` | temp fixtures (`jadeer-test-fixture-*` prefix, never `jadeer-lsp-*`), snapshots, fixture URLs, native CLI path |
| `lsp/tests/fixtures/emoji.jde` | `func main() -> void:\n    print("😀", undefined_name)\n` (LF) |
| `lsp/tests/fixtures/crlf.jde` | the CRLF fixture with `undefined_name` on line 2 |

## Coverage map (contract §10)

- **LSP-A01–A18** — `server.test.js` (each test name starts with the ID). Framing fatal table
  is also verified on a real `server.js --stdio` child (A13); A14 parses raw stdout with the
  strict parser and checks every stderr line carries `[jadeer-lsp] `; real child
  initialize/shutdown/exit in `entry.test.js` and `native.test.js`.
- **LSP-N (server side)** — `server.test.js`: N01–N13 (N02/N10 via white-box store text,
  N07 malformed file URI ignored + untitled isolated publish, N08 injected handler faults,
  N11 `id:null` and invalid id types, N12/N13 oversize stored + empty results).
  N08 uses the additive test seam `createServer({ features })`; `handle.getStore()`,
  `handle.getConfig()`, `handle.getDiagnostics()`, `handle.waitForDiagnosticsIdle()` are
  read-only inspection helpers for tests.
- **DIAG / POS / BOOT / RESTART / PERF (server side)**:
  - D01–D06, D09–D11, D26, D28, D31, D27 snapshot invariants → `native.test.js` (real CLI).
  - D07, D08, D12–D25, D27 (fake overlay), D29, D30, D32, D33, D35, D36 → `diagnostics.test.js`
    (injected fake child; all argv verified by `assertSpawnAudit` inside the handler at spawn
    time, so existence/location checks are done while the temp dir still exists).
  - POS01–POS17 → `positions.test.js`; POS16 literal native table is also re-derived from
    real CLI in `native.test.js` (D02–D06).
  - BOOT server side: `entry.test.js` (CLI modes), `server.test.js` (initialize capabilities,
    tolerant initializationOptions), `native.test.js` real child handshake (PF-A).
  - RESTART server side: shutdown/exit promptness, exit codes, in-flight kill (`server.test.js`,
    `diagnostics.test.js` D30, `native.test.js` real child).
  - PERF server side: PF-A/PF-J/PF-K in `native.test.js`; PF-F (50-change burst) in
    `diagnostics.test.js`; PF-G-style max-2 concurrency in D19. Full RSS/perf measurement is
    t5's job.
  - Security (static): production `lsp/*.js` only `require`s built-ins and repository-local
    modules; `shell:false` only; no `exec*`, no `eval`/`new Function`, no network module, no
    `checkCli`/`writeFilesInto` require/call; the only mention of `--diagnostics-json` in
    production is the comment in `nativeCheck.js` stating it is forbidden.

## Design notes / decisions

- **Request queue**: parsed requests are queued and drained via `setImmediate`; notifications
  are applied synchronously in arrival order. A `$/cancelRequest` in the same stdin chunk
  marks a queued feature request cancelled → single `-32800` (no handler call). Cancels for
  already-started handlers / `initialize` / `shutdown` are ignored. `id` comparison is `===`
  (so `1` ≠ `"1"`). If `shutdown` and `exit` are sent in one chunk without waiting for the
  shutdown response, the queue rule means `exit` is seen while still Running → exit code 1
  (consistent with §4.1: 0 only after shutdown was responded).
- **Lifecycle**: `Uninitialized → Running → ShuttingDown → Exited`. Invalid `initialize`
  (bad params or non-utf16-only `positionEncodings`) returns `-32602` and leaves the state
  Uninitialized so a corrected initialize can succeed. After shutdown: any request → `-32600`,
  notifications other than `exit` ignored; diagnostics disposed and publish guarded twice
  (diagnostics.disposed + `state === 'Running'`).
- **Exit/EOF**: `exit` → code 0 iff state is ShuttingDown, else 1; stdin `end`/`close` behaves
  the same. `terminate()` disposes diagnostics (kills children, clears timers, rejects queued
  work), then waits at most `EXIT_CLEANUP_WAIT_MS = 600 ms` for killed children/temp-dir
  cleanup before calling the exit callback (immediate when idle). `handle.dispose()/stop()`
  cleans up without invoking exit. SIGTERM/SIGINT handlers exist in the CLI entry.
- **Diagnostics generation**: each didOpen/didChange/didSave/didClose bumps a per-uri
  generation and cancels the previous timer / queued job / in-flight child. A publish happens
  only if the state still exists, `state.generation === job.generation`,
  `state.job === job`, the store still has the uri and `doc.version === job.version`.
  Close publishes `{uri, diagnostics: []}` without `version` (only if enabled). Downgrades
  publish `[]` with the current version; `cancelled` publishes nothing.
- **Concurrency**: at most two `_runJob` bodies are active; the queue is FIFO. Jobs prepare
  their workspace asynchronously inside the slot, so the exact OS spawn order of two
  simultaneously-started jobs can interleave (D19 asserts at most 2, all five run, all
  publish; not a strict spawn order). A per-document in-flight job is aborted before a newer
  one is queued; the new job may start its async plan while the killed child is still
  closing, but the global active count includes the dying child and never exceeds 2.
- **Cleanup ordering**: the publish happens just before the `finally` that removes the shadow
  dir; tests that assert cleanup call `handle.waitForDiagnosticsIdle()` / wait for exit.
- **Shadow**: copied `.jde` regular files only (case-insensitive suffix check), `.git` and
  `node_modules` skipped at any depth, any dirent with `isSymbolicLink()` skipped (junctions
  included). Overlays preserve relative structure; `files`/`bytes` counters include copied
  files and overlays (an overlay that overwrites a copied file is counted again, matching
  the pseudo-code's "覆盖计数"). Temp dirs are `os.tmpdir()/jadeer-lsp-*`, tracked in a
  `TempRegistry`; abort/failure paths remove the dir before rejecting; `terminate()` makes
  a best-effort sync `rmSync` right before exit (retry safety if a child still holds the cwd).
- **ENOENT retry**: Windows only, only for an executable with no extension (`path.extname`
  empty), once, on an `error` event; EACCES on a directory is classified `spawn-error`;
  other ENOENT/EACCES → `tool-missing`. Timeout starts at each spawn; retry restarts it.
- **`runNativeCheck` result kinds**: `ok` (valid schemaVersion 1 document, exit 0 or 4;
  `result.document` + `exitCode`), `invalid-output` (with `reason`), `timeout`,
  `cancelled`, `usage-error`, `env-error`, `tool-missing`, `spawn-error`; every result has
  `durationMs`, `argv`, `exitCode`, `stderrTail`. Cancelled waits for child close or the
  grace expiry before resolving so the caller can remove the workspace only after the child
  is gone (bounded by KILL_GRACE_MS).

## Interface confirmation for t3 (lsp-features-dev)

- Replace `lsp/features.js`; keep the five exports `completion`, `hover`, `definition`,
  `documentSymbol`, `foldingRange` with the signatures/return shapes of contract §3.2 / §7.
  `require('../src/vscode/service')` only; build `createToolkitService({log})` in
  `features.js`; call `service.setDocument({uri, text, version})` at the start of each
  handler (from `ctx.getDocument(uri)`) and `removeDocument` is not strictly required for
  correctness (a handler always syncs its own doc before use; server returns empty results
  for unopened docs before calling you). `ctx.getDocument` returns `{uri, languageId,
  version, text}` or null; `ctx.getMaxDocumentChars()`; `ctx.log(level, message)`.
  `ctx.service` is not provided by t2 — own the service instance in `features.js`.
  Optionally export `dispose()`; server calls it on shutdown/exit/dispose if present.
- Server already enforces: lifecycle/state, `-32602` params (uri non-empty string;
  non-negative integer line/character), `$/cancelRequest` before handler start (`-32800`),
  empty result for unopened/oversize docs without calling the handler, awaited sync/Promise
  results, thrown/rejected/invalid-shaped → `-32603` + stderr log, unknown/missing handler →
  `-32601`. `params` passed to handlers is the raw request params object. Extra params
  fields are tolerated. A handler result shape check requires: completion array, hover
  null-or-object, definition null-or-array, documentSymbol array, foldingRange array.
- If you change `lsp/server.js` minimally (allowed by §11.2), keep `node lsp/tests/run.js`
  green; the t2 server tests inject fake handler tables via `createServer({features})` and
  do not depend on the placeholder's results beyond its empty-result shapes.
- `tests/vscode-toolkit` untouched (109 pass).

## Interface confirmation for t4 (vscode-dev)

- Start `<node> lsp/server.js --stdio`, cwd = extension root. stdout must only be parsed with
  `require('./jsonrpc').createFrameDecoder({onFrame, onFatal})`; `encodeFrame(message)`,
  `classifyMessage`, `ERROR_CODES`, `makeRequest/makeNotification/makeResponse` are exported
  and are transport-only (no server state). stderr lines start with `[jadeer-lsp] <level> `;
  forward them to the output channel with `[lsp]`.
- `initialize` params: `capabilities.general.positionEncodings` may be omitted or include
  `utf-16`; `initializationOptions` supports exactly `{cliPath, enableDiagnostics,
  diagnosticDebounceMs, checkTimeoutMs, maxDocumentChars}` (unknown fields ignored; wrong
  types → defaults; finite numbers floored and clamped to the §8.1 ranges). Send
  `initialized` then re-`didOpen` all open jadeer docs after every (re)start.
- `shutdown` responds `result:null`; then send `exit` → exit code 0. `exit` without shutdown
  → code 1. stdin EOF after shutdown → 0, otherwise 1. Fatal framing → code 1 with stderr log
  and no further frames. Exit waits ≤ 600 ms only when children/temp cleanup are pending.
- Notifications: `$/cancelRequest` only affects queued-not-yet-started feature requests.
  `didChange` must send the full text and omit `range`/`rangeLength`; anything else is ignored
  as a whole. `didSave` ignores `text`. Non-`jadeer` documents are ignored entirely.
- Diagnostics: `textDocument/publishDiagnostics` is the only server notification. `uri` is the
  verbatim didOpen URI; `version` present for normal/clear-on-downgrade publishes, omitted
  for the close clear. `source` is `jadeer-cli`; `data={phase,module}` is additive.
- A missing `lsp/features.js` (or an error loading it) is tolerated: server starts, but the
  five feature requests return `-32601` once a document is open (empty results for unopened
  docs). With the t2 placeholder they return valid empty results.

## Contract interpretation notes / residual items (no blockers)

1. **D24 "reversed span" vs §6.3 validation.** §6.3 requires `(startLine,startColumn) <=
   (endLine,endColumn)` in a valid native document; a fake CLI document containing a
   reversed span is therefore `invalid-output` (cleared) in this implementation, while
   `positions.nativeSpanToRange` / `scalarColumnToUtf16` implement the §5.3 clamping for
   reversed/out-of-range spans (POS10). The other D24 boundaries (cross-line, overlong end
   column, start line beyond the document, zero-width, end column beyond the last scalar)
   are mapped and asserted through the fake CLI in `diagnostics.test.js` D24.
2. **Numeric normalization** of `initializationOptions`: a finite number is floored and
   clamped into the allowed range (legacy `clampNumber` behaviour, the "钳制" wording of
   §8.1); non-numbers / NaN / ±Infinity fall back to the default. Documented in
   `lsp/config.js` and tested in `config.test.js`.
3. **Exit cleanup wait**: `EXIT_CLEANUP_WAIT_MS=600` bounds the time between `exit`/EOF and
   `process.exit` when a killed child/temp dir is still unwinding. When idle it is immediate
   (microtask). Contract §4.1 says "立即" — this is only observable while cleanup is pending
   and keeps `%TEMP%/jadeer-lsp-*` clean in the shutdown-with-in-flight case (D30).
4. **Fatal header limit**: the CRLFCRLF terminator must be found within the first 16 KiB of
   the header block; a terminator that would end after byte 16384 is fatal.
5. **`EACCES` on a directory** for `cliPath` → `spawn-error` (per §6.2 / legacy behaviour);
   other EACCES/ENOENT → `tool-missing`.
6. **Warnings with exit 0** are accepted when `errors === 0` (§6.3 item 5); severity mapping
   2/3 is covered with a fake document (D25).
7. **`didOpen` with a `file:` URI that `url.fileURLToPath` rejects** (e.g. malformed `%ZZ`)
   is logged and ignored entirely (not stored, no diagnostics, no spawn, feature empty);
   non-file URIs (untitled) and `file:` URIs whose path is not on disk use the isolated temp
   single-file mode (§6.6 rule 2). UNC-style `file://server/...` on Windows flows through
   `fileURLToPath`; if the path cannot be stat'ed it uses the isolated mode.
8. **`materialize` call forms**: both the object form used by `diagnostics.js` and the
   positional contract pseudo-signature `materialize(root, entryRelPath, overlayDocs, limits)`
   are accepted. `mapBack(file, tempRoot, realRoot)` is exported for reverse mapping.
9. **Additive test seams** (`createServer({features})`, `handle.getStore()/getConfig()/
   getDiagnostics()/waitForDiagnosticsIdle()`, `handle.terminate(code)`) are not protocol
   surface; they exist for deterministic tests.
10. Real-CLI tests use the existing `build/Release/jadeer.exe` (jadeer 1.0.0). If that file
    is missing, the `native.test.js` tests are skipped with a reason (none were skipped here).
