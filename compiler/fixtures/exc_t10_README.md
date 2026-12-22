# Exceptions v1 / t10 repair-round-2 fixtures (errata E-05)

`exc_t10_finally_nested_try_pos.jde` and
`exc_t10_finally_loop_return_pos.jde` cover the activation-stack repair for
nested `try` statements inside a `finally` body entered with a pending
exception or pending return:

- normal nested `try/finally` in a pending-exception/pending-return finally;
- nested `try/except` catching an inner exception without erasing the outer
  suspended exception/return;
- nested `try/except/finally` whose inner finally completes normally;
- an inner exception escaping the nested finally and being caught outside;
- a `break` action entering a finally body with a nested `try/except`;
- the R16 loop/return combination inside a finally body.

They are included in `exc_t3_run_runtime_tests.py` (single-file list) and are
compared with the Rust oracle.  The matching official probes are the eight
`ctl_nested_*` / `ctl_finally_loop_return_nested_try` entries added to
`docs/probes/exceptions/cases.json` (218 cases total; 199 match gates).

Run:

```powershell
$bin = "runtime-native\out\build\x64-Debug"
python compiler\fixtures\exc_t3_run_runtime_tests.py `
    --native "$bin\jadeer.exe" --stage1 "$env:TEMP\ex-candidate-t10.jbc"
```

Contract errata E-05 records the VM activation stack, the tagged
`JO_END_FINALLY` operand (finally prologue address; 0 remains the legacy
hand-authored form), and the appended `JVm` / `JTaskSnapshot` fields.
