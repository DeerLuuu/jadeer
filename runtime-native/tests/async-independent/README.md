# t5 independent async verification fixtures

Fixtures and the C runtime harness written by the t5 verifier (2026-12-26),
independent of the t2/t3/t4 self-test gates (`compiler/fixtures/async_t1_tests/`,
`runtime-native/tests/test_async_event_loop.c`, `test_async_cli_e2e.c`).

## Run

From the repo root (Windows x64):

```powershell
# Full t5 independent verification: rebuilds + runs the C harness, then the
# Python program-level runner (find vcvars64 via vswhere; needs Python 3).
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\t5-async-independent-verify.ps1

# Python program-level runner only (expects build/Release/jadeer*.exe and
# build/selfhost/stage1.jbc to exist; optional --baseline old stage0 image).
python scripts\t5-async-independent-verify.py
```

The C harness can also be built by hand (from a VS developer prompt):

```bat
cl /nologo /W4 /std:c11 /utf-8 /MD ^
   /I runtime-native\include /I runtime-native\src ^
   runtime-native\tests\async-independent\t5_async_runtime_independent.c ^
   /link build\Release\jadeer_rt.lib
```

## Files

* `t5_async_runtime_independent.c` — independent C-level checks: `sizeof(JTask)
  == 200`, offsets 176/184/192, `JT_TIMED == 7`, host builtin rows 149..152 and
  boundary rows 1/148, `(deadline, seq)` timer ordering, virtual clock
  (`30 s` virtual sleep in `< 3 s` wall), cancel TIMED + clock jump, immediate
  helper zero-step lifecycle, timer-queue buffer roots under GC stress with
  growth past 4, 40-round churn under GC stress with object-count baseline.
  739 checks, exit 0. With an argv (`harness <t5_gc_churn.jbc> [stress]`) it
  instead loads a fresh compiled image and runs it through `j_async_run_main`
  under `j_gc_set_stress(true)` (G-ASY-01 whole-program stress; output must be
  unchanged and `leaked=0`); the Python runner drives this mode (+4 checks,
  288 total).
* `t5_*.jde` — program-level fixtures compiled by the real `jadeer` and run by
  `jadeer-vm` and `jadeer run` (expected output is checked byte-for-byte by
  `scripts/t5-async-independent-verify.py`).
  * await: `await_flow`, `await_finally_return`, `await_chain`,
    `await_repeat_failure`
  * ordering / timers: `timer_order`, `sample_yield` (contract §6.7 sample A),
    `negative_sleep`, `virtual_time`
  * spawn / Task values: `spawn_states`, `lazy_identity`
  * event-loop exit rules: `drain_sync_main`, `main_fail_no_drain`,
    `deadlock_cycle`, `deadlock_self`, `yield_forever`,
    `yield_pair_forever`, `sleep0_forever`, `uncaught_across_await`
  * dispatch / generics: `dispatch_coroutines`, `generic_task`
  * entry / old image: `entry_worker`, `sync_old`
  * GC churn: `gc_churn` (also rerun under `JADEER_GC_THRESHOLD=1` /
    `JADEER_GC_BYTES=1`; collect stats prove automatic GC ran)
* `t5_check_*.jde` — `jadeer check` negatives: the seven new diagnostic codes
  plus `UnresolvedImportName`, `UnsupportedSemanticFeature(StdNamespace)` and
  `TypeArgumentCount`; each is checked for rc 4, `error[sema:Code]`, deterministic
  stderr and byte-identical `--diagnostics-json` across two runs.

See `docs/JADEER_ASYNC_EVENT_LOOP_VERIFICATION_REPORT_2026-12-26.md` for the
full matrix, skipped items and residual risks.
