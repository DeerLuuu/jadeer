# Jadeer minimal LSP server (v1)

Zero-dependency Node.js stdio language server for Jadeer. Contract:
[`docs/JADEER_LSP_CONTRACT.md`](../docs/JADEER_LSP_CONTRACT.md) (v1.0 frozen).
This README is the final (t7, 2026-12-25) implementation + usage guide for the
server and the extension-side client integration. User-facing VS Code
instructions (install, F5 smoke, settings, troubleshooting) live in
[`docs/JADEER_VSCODE_TOOLKIT_README.md`](../docs/JADEER_VSCODE_TOOLKIT_README.md);
acceptance evidence is in
[`docs/JADEER_LSP_INTEGRATION_REPORT_2026-12-25.md`](../docs/JADEER_LSP_INTEGRATION_REPORT_2026-12-25.md).

## Run

```text
node lsp/server.js --stdio      # LSP over stdin/stdout (only framing on stdout; logs on stderr)
node lsp/server.js --version    # jadeer-lsp 1.0.0
node lsp/server.js --help
```

Anything else (no `--stdio`, unknown/extra arguments, `--stdio` combined with
`--version`/`--help`) writes usage to stderr and exits 2 without touching
stdout. `require('lsp/server.js')` has no side effects.

Requirements: Node.js ≥ 16.17 for the server, no npm dependencies. The tests
use `node:test` and need Node ≥ 18. Only built-in modules are used; the
diagnostics path spawns the unified native CLI read-only.

## Protocol surface (v1)

- Lifecycle: `initialize` / `initialized` / `shutdown` / `exit`; state machine
  `Uninitialized → Running → ShuttingDown → Exited`, JSON-RPC error codes
  `-32700/-32600/-32601/-32602/-32603/-32002/-32800`.
- Full document sync (`change: 1`, `save.includeText: false`):
  `didOpen` / `didChange` / `didSave` / `didClose`, `jadeer` documents only.
  Text is stored verbatim (UTF-16 code units, no newline/BOM normalization).
- `textDocument/publishDiagnostics` from the unified native CLI only.
- Requests: `textDocument/completion`, `textDocument/hover`,
  `textDocument/definition`, `textDocument/documentSymbol`,
  `textDocument/foldingRange` (handlers in `lsp/features.js`).
- `$/cancelRequest` for the five feature requests (wins only before the
  handler starts; handlers are synchronous bounded calls).
- Framing: `Content-Length` counted in UTF-8 bytes; header block must fit in
  16 KiB; body ≤ 32 MiB (`Content-Length: 0` → parse error); any framing
  violation is fatal (stderr log, exit 1, no resynchronisation).

## Configuration (`initialize.initializationOptions`)

| Field | Default | Rule |
|---|---|---|
| `cliPath` | `jadeer` | non-empty string; Windows ENOENT on an extensionless path retries `+ '.exe'` once |
| `enableDiagnostics` | `true` | boolean; `false` → no timer, no spawn, no publish at all |
| `diagnosticDebounceMs` | `300` | finite number floored and clamped to [0, 5000] |
| `checkTimeoutMs` | `10000` | finite number floored and clamped to [1000, 120000] |
| `maxDocumentChars` | `400000` | finite number floored and clamped to [1, 10000000] |

Unknown fields are ignored; wrong types fall back to defaults. These values
come from the extension's `jadeer.lsp.*` settings via t4 and mean nothing on
their own in the protocol.

## Diagnostics

- Every check runs `jadeer check <absEntry> [--sema-root <absRoot>] --json`
  with `shell:false`, `windowsHide:true`, `stdio:['ignore','pipe','pipe']`,
  inherited `process.env`, ignoring stdin. stdout is parsed as a
  `schemaVersion 1` document (exit 0 / 4 only); stderr is only a bounded
  (64 KiB) tail for logs. `--diagnostics-json`, `-o`, `--`, `build`, `run`
  are never passed and nothing is written to the user tree.
- Project root: import-resolution first (shared `src/vscode/scanner.js` tokens;
  absolute non-std imports must all resolve under the candidate ancestor,
  max 12 ancestors), else nearest `main.jde`, else single-file mode.
- Clean buffers → direct read-only check of the real file. Any unsaved change
  (trigger or another open document under the project root) → private shadow
  workspace under `os.tmpdir()/jadeer-lsp-*` containing only regular `*.jde`
  files (symlinks / `.git` / `node_modules` skipped; ≤ 4000 files / ≤ 32 MiB)
  with overlays applied; removed after the child settles. Untitled or
  non-existent file documents use an isolated single-file temp workspace.
  Shadow creation starts with a **read-only pre-scan** that walks the tree
  (same skip rules), counts candidate `.jde` files and adds their sizes
  (overlays included) against the 4000-file / 32 MiB budget; an over-limit
  tree aborts with `shadow-limit` before any temp dir is created or any file is
  copied, and the trigger document is cleared with `[]`.
- Per document: one debounce timer, at most one queued/in-flight generation,
  and a **dying-child gate** — a new native child for a URI is not started
  until the previous job for that URI has settled (its killed child closed /
  grace expired) and its temp workspace was cleaned. Process-wide at most 2
  native children; eligible jobs are started in FIFO order and a gated job for
  one document never blocks other documents behind it. A newer
  open/change/save or a close/shutdown aborts the old generation (kill, then
  SIGKILL after 1500 ms). Results are published only when the document is
  still open with the same generation and version.
- Downgrades (`tool-missing`, `usage-error`, `env-error`, `spawn-error`,
  `timeout`, `invalid-output`, shadow failure, oversize document) publish an
  empty array with the current version and log to stderr; a cancelled or
  superseded check publishes nothing. `didClose` publishes
  `{uri, diagnostics: []}` without `version` unless diagnostics are disabled.
- Mapping: native 1-based Unicode-scalar columns → 0-based UTF-16 ranges via
  the triggering snapshot text; severity error/warning/note → 1/2/3; `source`
  is always `jadeer-cli`; `code` and `message` verbatim; `data` is
  `{phase, module}`; missing span → `0:0–0:1` (or `0:0–0:0` for an empty first
  line). Only diagnostics attributed to the triggering document are published
  (v1 limitation: other modules' diagnostics are dropped).

## Files

| File | Responsibility |
|---|---|
| `server.js` | entry, state machine, request queue/dispatch, capabilities, feature ctx, stdout framing |
| `jsonrpc.js` | Content-Length frame decoder/encoder, message classification, error codes, constructors (shared with t4 client) |
| `config.js` | frozen limits/defaults and `normalizeInitializationOptions` |
| `positions.js` | line model, position↔offset, scalar-column→UTF-16, native span→range, fallback range |
| `documents.js` | `TextDocumentStore` (open/change/save/close/get/entries/values) |
| `rootProbe.js` | import-resolution-first project root detection (read-only shared scanner) |
| `shadow.js` | shadow / isolated temp workspaces, `TempRegistry`, `relativeInside` |
| `nativeCheck.js` | spawn unified CLI, stdout/stderr bounds, timeout/cancel/grace, exit classification, schema validation |
| `diagnostics.js` | debounce/generation scheduler, FIFO concurrency limit, direct-vs-shadow plan, attribution, mapping, publish/clear |
| `features.js` | **t3** five real handlers over the shared `createToolkitService()` facade (§7 mapping, per-request buffer sync, optional `onDocumentClosed(uri)` + `dispose()`); `require('./features')` lazily |
| `client.js` | **t4** extension-side minimal client (not part of t2) |
| `tests/` | `node:test` suite; `node lsp/tests/run.js` |

## t2 → t3 handler interface

`lsp/features.js` exports:

```js
module.exports = {
  completion(params, ctx) {},     // textDocument/completion     → CompletionItem[]
  hover(params, ctx) {},          // textDocument/hover          → Hover | null
  definition(params, ctx) {},     // textDocument/definition     → Location[] | null
  documentSymbol(params, ctx) {}, // textDocument/documentSymbol → DocumentSymbol[]
  foldingRange(params, ctx) {}    // textDocument/foldingRange   → FoldingRange[]
};
// ctx = {
//   getDocument(uri) -> { uri, languageId, version, text } | null,
//   getMaxDocumentChars() -> number,
//   log(level, message) -> void
// }
```

The server validates lifecycle + params (`textDocument.uri` non-empty string;
`position.line` / `position.character` non-negative integers), handles
cancellation *before* invoking the handler, returns the method's empty result
for unopened documents and oversize documents, awaits sync or Promise results,
maps thrown/rejected/invalid-shaped results to `-32603`, and logs to stderr.
`params` is the raw request params object. The optional `service` property in
the contract's `ctx` is not provided by t2; t3 may create its own
`createToolkitService()` instance. For tests, `createServer({ features: {...} })`
allows injecting a handler table without touching `features.js`.

t3 semantics (contract §7): every handler re-syncs the exact buffer snapshot
into its shared service instance before analysis (version+text comparison), so
unsaved/dirty buffers are always served; positions are UTF-16 per §5.2;
completion maps candidates to `CompletionItem` per the frozen §7.2 table
(snippet `insertTextFormat: 2`, markdown documentation, `sortText` =
`sortGroup + "_" + label`); `definition` returns at most one `Location` for the
triggering document (single-file scope, §7.7); `documentSymbol` converts the
core tree recursively (selection clamped inside range); `foldingRange` carries
`kind` only for `comment`/`imports` and skips degenerate ranges. The server
also calls the optional `features.onDocumentClosed(uri)` on `didClose` so the
mirror buffer and its analysis are freed.

## Testing

```text
node lsp/tests/run.js
```

Runs each `lsp/tests/*.test.js` sequentially in its own process and exits
non-zero on any failure. Coverage (see test names for the stable IDs):
`jsonrpc` framing (§4.9), `positions` POS01–POS17, `documents`, `config`,
`rootProbe` (D07/D36), `shadow`, `nativeCheck` (fake spawn: exit classes,
schema, timeout/grace/cancel, ENOENT `.exe` retry), `server` (LSP-A01–A18 and
server-side LSP-N), `diagnostics` (D07–D36 with an injected fake CLI:
debounce, generations, supersede, close, concurrency, downgrade matrix,
attribution, overlays, zero-write snapshots, spawn audit, PF-F), `native`
(real `build/Release/jadeer.exe`: D01–D06, D09–D11, D28, D31, POS16, zero
write, spawn audit, PF-A/PF-J/PF-K) and `entry` (CLI modes / `require.main`
guard). Real-CLI tests skip only when `build/Release/jadeer.exe` is absent.

## Known limitations (v1, shared with the contract)

- Feature requests analyse only the current document buffer (single file, no
  cross-module resolution, no workspace index, no native CLI).
- Diagnostics are published only for the triggering document; project
  diagnostics for other modules are filtered out (open that module to see its
  own diagnostics).
- Project-root detection is a heuristic (12 ancestor levels; import resolution
  then nearest `main.jde`); unusual layouts fall back to single-file mode.
- No formatting/rename/references/codeAction/semanticTokens/pull diagnostics
  over LSP. Logs never go to stdout; no network, telemetry or shell is used.
- `shutdown`/`exit` wait at most ~600 ms for killed children and temp-dir
  cleanup before the process exits (no-op when nothing is pending).

## VS Code integration (extension 0.11.0, default on)

- `package.json` 0.11.0 adds seven `jadeer.lsp.*` settings (`enabled` default
  **true**, `nodePath`, `serverPath`, `enableDiagnostics`,
  `diagnosticDebounceMs=300`, `checkTimeoutMs=10000`,
  `maxDocumentChars=400000`), reuses `jadeer.toolkit.cliPath`, and adds the
  `jadeer.lsp.restart` command. No npm dependencies and **no
  `vscode-languageclient`**; `lsp/client.js` is the built-in minimal client
  (shares `lsp/jsonrpc.js` framing with this server).
- On activation the extension spawns `<node> <serverPath> --stdio`
  (`serverPath` defaults to this directory's `server.js`), sends
  `initialize` with `initializationOptions` (cliPath, enableDiagnostics,
  diagnosticDebounceMs, checkTimeoutMs, maxDocumentChars), then `initialized`
  and a full `didOpen` for every already-open `jadeer` document. Node
  resolution: `process.execPath` + `ELECTRON_RUN_AS_NODE=1`, then `node` on
  PATH (or only `jadeer.lsp.nodePath` when set). Initialize timeout 10 s.
- While LSP is `ready` the legacy local completion/hover/definition/
  documentSymbol/folding providers are suppressed; when the server is
  `failed` (startup failure or auto-restart budget exhausted: 3 restarts per
  rolling 60 s) those five local providers return as fallback and
  diagnostics stay empty. Formatting is always local. With `enabled=true`,
  the legacy `activeService.diagnostics.runCheck` path is **never** called
  in any state; with `enabled=false` the 0.10.0 toolkit behaviour (including
  the known stale/destructive legacy diagnostics bridge) is preserved.
- Lifecycle: stop = `shutdown` (≤2 s) → `exit` → wait ≤1 s → kill;
  unexpected exit rejects pending requests, clears diagnostics, restarts
  after ~1 s and re-sends `didOpen` for open documents; manual
  `jadeer.lsp.restart` resets the budget. Diagnostics are published only for
  the triggering document (contract §6.7); the client maps LSP enums to
  VS Code enums **by name** (LSP numeric values are VS Code's + 1).
- Diagnostics CLI: `jadeer.toolkit.cliPath` should point at the unified
  native `jadeer` (e.g. `build/Release/jadeer.exe`, `jadeer --version` →
  `jadeer 1.0.0`); the server runs
  `jadeer check <absEntry> [--sema-root <absRoot>] --json` read-only. Project
  root = nearest ancestor where all absolute non-std imports resolve, else
  nearest `main.jde` ancestor, else single-file. Clean buffers are checked
  in place; any unsaved change (trigger or another open document under the
  root) uses a temp-only shadow workspace. The server never writes to the
  user tree.

## Verification (t7, 2026-12-25)

```text
node lsp/tests/run.js                  13 files / 178 tests / 178 pass / 0 fail
node tests/vscode-toolkit/run.js       137 tests / 137 pass (legacy 109 + new 28)
node tests/lsp-independent/run.js      171 checks / 171 passed (independent)
```

- t5 independent verification: PASS, attempt 2 (171/171; attempt 1's PF-F and
  PF-I hard-budget failures were fixed by t8 in `diagnostics.js`/`shadow.js`
  and re-verified). t6 GLM 5.4 review: PASS, no blocking findings; R6-1…R6-7
  (low/info) are recorded in contract §15.3 and integration report §7.
- The full regression (CLI 844, diagnostics JSON 25, ctest 38/38, old
  fixtures/.jbc samples, docs-site check/build/verify) and the fixed-point
  re-check (stage1/2/3 = 1,378,183 B / SHA-256 `225E678E…C215E301`,
  validate 0) are in the integration report. Reports per task:
  `IMPLEMENTATION_REPORT_t2.md`, `_t3.md`, `_t4.md`, `_t8.md`.

## Notes added by t7 (no code change)

- Same-chunk `shutdown`+`exit` exits 1 without a shutdown response because
  requests are deferred (R6-1; contract-conformant, the bundled client awaits
  the response first).
- The shadow pre-scan has no visited-entry/time budget (R6-2); path settings
  are not trimmed (R6-3); UTF-8 BOM files always compare as dirty and take
  the shadow path (R6-4, correctness unaffected); the old t5 harness could
  leave `%TEMP%/jadeer-lsp-*` after SIGKILL teardown (R6-5; production paths
  are clean); the real VS Code GUI is not automated (R6-7).
- `docs-site/` is intentionally ignored by the root repository; the new
  user page lives at `docs-site/content/docs/vscode-lsp.md` and must be
  synced to the independent docs repository.
