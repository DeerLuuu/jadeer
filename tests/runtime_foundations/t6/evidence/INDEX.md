# t6 evidence index

Full narrative: [../VERIFICATION_REPORT.md](../VERIFICATION_REPORT.md)

## Headline results

| Gate | Result | File |
|---|---|---|
| fresh Release ctest | 44/44 PASS | `ctest-release.txt` |
| fresh Debug ctest | 44/44 PASS | `ctest-debug.txt` |
| fresh ASan ctest | **42/44 FAIL** (`test_rtf_process`, `test_rtf_log`) | `ctest-asan.txt`, `asan-repro-*.{out,err}` |
| independent suites | 65/65, 4/4, 5/5, 5/5 PASS | `ctest-suite-*.txt` |
| bootstrap old seed -> stage1 -> stage2 -> stage3 | all 1,399,284 B, SHA-256 `513a739d...a57479`, validate 0 | `bootstrap-stage{1,2,3}.txt`, `candidates.txt` |
| tracked fixed point | unchanged `225e678e...e301`, fixed_point True | `candidates.txt`, `static-audit.txt` |
| independent language harness | 183/183 PASS | `independent-run.txt`, `independent/` |
| independent C probe | 86 PASS / 0 FAIL | `probe-compile.txt`, `probe-run.txt` |
| static / diff audit | 16/16 PASS | `static-audit.txt` |
| old + new implementer fixture scripts (candidate image) | all PASS | `fixture-*.txt` |
| POSIX WSL gcc 15 (targeted) | rtf C tests 6/6, language cases PASS | `posix/` |

## Two blocking findings (details in report §6)

- **V-F1** `runtime-native/tests/test_rtf_log.c:1520-1527`: inner-block `arr` is pushed on the GC root stack without a matching `j_root_restore`; after the block, `gc_mark_roots` (gc.c:521) reads the stale stack slot -> ASan `stack-use-after-scope`. Reproduce: `build\t6-runtime-foundations\asan\test_rtf_log.exe` (exit 1). Fix is in the test (t6 cannot modify runtime-native/tests).
- **V-F2** ASan build compiles `rtf_proc_helper` with `/fsanitize=address`; env-replacing cases in `test_rtf_process.c:1147-1220` clear PATH so the ASan helper cannot load its runtime DLL (exit -1073741515 = 0xC0000135), failing `CHECK` at test_rtf_process.c:328. Release helper works under the same env (`process-asan-helper-minenv.txt`). Fix ASan helper target config, then rerun ASan ctest.

## Directories

- `independent/` - one `.out`/`.err`/`.check.json` per independent case from the canonical harness run, plus `summary.txt` and `random-reference.txt`.
- `posix/` - WSL Ubuntu 26.04 gcc 15.2 Release targeted build, ctest logs, POSIX language case outputs and `summary.txt`.
- Top-level files are the raw logs for builds, ctest, bootstrap, fixture scripts, standalone ASan reproductions, static audit and performance.


## Attempt 2 (FINAL) — PASS

The two blockers above were fixed by t9 repair (untime-native/tests/T9_ASAN_REPAIR_REPORT.md).
Evidence for the fresh attempt-2 re-verification lives in ttempt2/:

- Release ctest 44/44 (335.96 s), Debug ctest 44/44 (387.86 s), **ASan ctest 44/44** (428.58 s, zero AddressSanitizer reports) - ttempt2/ctest-*.txt.
- ASan standalone 	est_rtf_log exit 0 / 200 checks, 	est_rtf_process exit 0 / 121 checks - ttempt2/asan-standalone-*.
- ASan helper has no clang_rt.asan dependency and starts under env={A:1} - ttempt2/helper-dependents-asan.txt, ttempt2/helper-minenv-after-fix.txt.
- Fresh 4 suites 65/4/5/5; bootstrap stage1=2=3 1,399,284 B SHA-256 513a739d...a57479 validate 0; independent harness 183/183; C probe 86/86; static audit 16/16; old/new fixture scripts all PASS; POSIX WSL rtf C 6/6 + language cases PASS - all under ttempt2/.
- Report: ../VERIFICATION_REPORT.md section 11.
