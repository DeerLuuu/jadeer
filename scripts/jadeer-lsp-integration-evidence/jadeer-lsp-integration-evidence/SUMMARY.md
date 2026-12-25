# t7 minimal-LSP integration evidence — summary (2026-12-25)

All logs in this directory were produced by t7 on the final candidate tree
(HEAD `ca936054c1c171eb3f1d27b67608ce3bf727c3af` + working tree). No production
or test code was changed by t7 (52/52 files in
`scripts/jadeer-lsp-verification-evidence/raw/t5-production-hashes.json` still
match). The authoritative narrative is
`docs/JADEER_LSP_INTEGRATION_REPORT_2026-12-25.md`.

Environment: Windows 10.0.26300 x64, Node v24.13.0 (npm 11.6.2), Python 3.11.9,
fresh t7-signal Release binaries under `build/t7-signal-integration/release`
(jadeer.exe `db109204…831678`, jadeer-vm.exe `5170b868…6f200a`,
jadeer-jbc.exe `a4490242…b0b942`).

| gate | command | result | file |
|---|---|---|---|
| LSP self-tests | `node lsp/tests/run.js` | 13 files / 13 PASS; 178 tests / 178 pass / 0 fail / 0 skip; exit 0 (47 s) | `lsp-tests.log` |
| VS Code toolkit | `node tests/vscode-toolkit/run.js` | 137 tests / 137 pass / 0 fail; exit 0 (13 s) — legacy 109 all pass | `vscode-toolkit-tests.log` |
| independent verification | `node tests/lsp-independent/run.js` | checks 171 / passed 171 / failed 0; exit 0 (74.85 s) | `independent-run.log` |
| ctest (fresh Release) | `ctest --test-dir build/t7-signal-integration/release -C Release --output-on-failure` | 38/38 passed, 0 failed (28.03 s) | `ctest-release.log` |
| unified CLI suite | `scripts/test-jadeer-cli.ps1 -Jadeer <fresh> -Vm <fresh> -SkipSlow -WorkRoot %TEMP%\jadeer-t7-lsp-cli-work` | ALL 845 assertions passed; exit 0 (8 s) | `cli-suite.log` |
| diagnostics JSON (oracle) | `python tests/diagnostics_json/run_tests.py --mode oracle` | 25/25 tests passed; exit 0 | `diagnostics-oracle.log` |
| diagnostics JSON (VM) | `python tests/diagnostics_json/run_tests.py --mode vm --stage1 build/selfhost/stage1.jbc --vm <fresh jadeer-vm.exe>` | 25/25 tests passed; exit 0 | `diagnostics-vm.log` |
| old fixtures sample | fresh `jadeer check <entry> [--sema-root R] --json` (10 cases) | 10/10 valid schemaVersion 1 docs, stderr empty; 7 positive exit 0/ok=true; expected failures: sema_undefined exit 4 (1 UndefinedName), proj exit 4 (1 lib.util diag), neg_containers_strict exit 4 (17 diags) | `fixtures-sample.json` |
| old .jbc sample | fresh `jadeer-jbc validate` (5 files) | 5/5 exit 0 valid; hashes recorded | `old-jbc-sample.json` |
| docs-site build | `npm run build` (docs-site) | Built 30 pages + search index (29 docs, 3 sections); exit 0 | `docs-site-build.log` |
| docs-site check | `npm run check` | OK: 31 HTML pages, 2866 internal links/assets, 29 search entries | `docs-site-check.log` |
| docs-site examples | `npm run verify` | OK: 17 examples | `docs-site-verify-examples.log` |
| docs-site toolchain | `npm run verify:toolchain` | OK: fixed point verified; 40 fixtures | `docs-site-verify-toolchain.log` |
| fixed point | `Get-FileHash` + `jadeer-jbc validate` on build/selfhost/stage1/2/3.jbc | 1,378,183 B each; SHA-256 `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`; validate exit 0 each; fixpoint.txt `fixed_point: True` | `fixpoint-check.txt`, `fixpoint-validate.log` |
| CLI version / compiler self-check | fresh `jadeer --version`; `jadeer check compiler/src/main.jde --sema-root compiler/src --json` | `jadeer 1.0.0`; check exit 0, ok=true (446 B doc) | `jadeer-version.txt`, `check-compiler-src.json` |
| markdown links (changed/new docs) | relative-link existence check outside code spans | 306 checked, 0 broken | `markdown-link-check.json` |
| scope / hashes | git status/diff, 52-file hash manifest comparison | tracked modifications: .gitignore, README, 6 docs + toolkit README (9 files); no compiler/runtime diff; 52/52 hashes unchanged | `git-status-final.txt`, `git-diff-stat.txt`, `git-diff-names.txt`, `key-hashes.json` |

## CLI suite first attempt (environment flake; archived, then passed)

`cli-suite-attempt1-repo-workroot.log`: 841 passed / 4 failed. Causes were both
environment/test-harness flakiness, not implementation regressions:

1. `WorkRoot` was inside the repository (`build/lsp-integration/cli-work`), so
   B-06's "isolated exe" still found the repo's `build/selfhost/stage1.jbc`
   through its ancestor search and exited 0 instead of the expected 3.
2. `jadeer-34768-1` in `%TEMP%` was a transient workspace produced by my
   concurrent `jadeer check compiler/src/main.jde --sema-root compiler/src`
   during R-13's global temp diff (the known global-TEMP race).

Fix: moved WorkRoot to `%TEMP%\jadeer-t7-lsp-cli-work` (outside the repo) and
reran with no concurrent native processes: **ALL 845 assertions passed**.

## Temp cleanup (R6-5)

Before the rerun, 105 stale test temp dirs in `%TEMP%` left by earlier
harness SIGKILL teardowns were removed: 93 `jadeer-<pid>-<counter>` dirs and 12
`jadeer-lsp-??????` shadow dirs. See `temp-cleanup.md`. Nothing in the repo or
any user project was touched. Post-run check found no new `jadeer-lsp-*`
residue from the rerun.

## Notes

- `build/Release/jadeer.exe` in this working tree is a local untracked build
  (hash `0d0c…5a3b57`), different from the fresh t7-signal Release used for the
  CLI/ctest/diagnostics gates; the LSP/VS Code suites use it and pass. It is
  not a deliverable and does not affect the fixed point seeds.
- t5 evidence (171 checks, REPORT.md) and t6 review record are unchanged;
  the review record itself lives in `%TEMP%\jadeer-t6-review-1dbfd918` and its
  summary/disposition is in `docs/JADEER_LSP_CONTRACT.md` §15.3.
- `docs-site/` is ignored by the root repository; see report §8 for the list
  of docs-site files to sync to the independent docs repository.
