# Exceptions v1 / t3 runtime fixtures

These fixtures exercise the bytecode emitter (exception table, try/finally
layout, `JO_CLEAR_PENDING`, exception Host builtins, class records) and the
native VM runtime on top of the frozen contract
`docs/JADEER_EXCEPTIONS_CONTRACT.md` (sections 7.2–7.9).

All files are UTF-8.  Single-file fixtures are run by copying the file to a
temporary directory as `main.jde`; project fixtures are run with
`--sema-root <that directory>`.

## Positive runtime fixtures

| fixture | covers |
|---|---|
| `exc_t3_finally_matrix_pos.jde` | return/break/continue crossing 3 nested finally frames; break inside a finally body skipping self but running an outer finally; finally `return`/`raise` overriding a pending exception; loop control from inside a finally body |
| `exc_t3_raise_assert_pos.jde` | unbound-handler bare `raise` inside nested `finally`; 3-level active cause chain (`raise ... from`); self-cause; `assert(msg)` and `assert()` failure via builtin `AssertionError` throwable and `.message` |
| `exc_t3_project/` (`lib.jde` + `main.jde`) | cross-module user exception class; exception escaping a library loop through finally; unbound bare rethrow across module; builtin `TypeError` with module-local cause; handler class identity across modules |
| `exc_t3_project_uncaught/` | uncaught user exception crossing a module boundary (stdout prefix, `Uncaught LibCrash: escaped`, exit 1) |
| `exc_t3_uncaught_builtin.jde` | uncaught builtin exception through finally; stdout prefix; exit 1 |
| `exc_t3_uncaught_from.jde` | uncaught `raise ... from` cause chain rendering (`Caused by: ValueError: inner`); exit 1 |

## Negative fixture

| fixture | expected |
|---|---|
| `exc_t3_neg_raise_operand.jde` | compile failure exit 4, diagnostic `InvalidRaiseOperand`, no `.jbc` written |

## Runner

`exc_t3_run_runtime_tests.py` runs all fixtures with the native unified CLI
and a candidate compiler image, compares stdout/exit with the Rust oracle when
it is present, validates every emitted image with `jadeer-jbc validate`, and
checks `jadeer-jbc dump` shows `JO_CLEAR_PENDING` plus the exception table for
the finally matrix fixture.

```powershell
$bin = "runtime-native\out\build\x64-Debug"
python compiler\fixtures\exc_t3_run_runtime_tests.py `
    --native "$bin\jadeer.exe" --stage1 "$env:TEMP\ex-candidate.jbc"
```

The full exception probe suite is replayed by
`python docs\probes\exceptions\compare_native.py --native "$bin\jadeer.exe" --stage1 "$env:TEMP\ex-candidate.jbc"`.

## Emitter mapping (contract §7)

- `ex_table` entries are appended when each `emit_try` finishes (inner before
  outer): per handler `EXCEPT(try_start, try_end, handler_entry, cls_const)`,
  then `FINALLY(try_start, try_end, fin_entry, 0)`, then
  `FINALLY(region_start, region_end, fin_entry, 0)` covering handlers + else.
- `fin_entry` points at the finally prologue (which stores 0 into the action
  temp, when one is allocated); explicit break/continue actions jump to the
  finally body entry after the prologue and use the local action temp plus the
  post-`JO_END_FINALLY` dispatcher.
- `raise expr` and bare raise emit `JO_THROW`; `raise expr from cause` emits
  `exception.with_cause` (Host builtin id 38) then `JO_THROW`.
- `E.new(msg)` emits `exception.new` (id 36) with the class-record constant;
  `e.message` emits `exception.message` (id 37).
- `return` inside a finally body emits `JO_CLEAR_PENDING=0x47` before
  `JO_RET`; break/continue that leave a running finally likewise clear the
  pending state before following their explicit action chain.
- 19 builtin exception class records are emitted only when
  `program.uses_exceptions` is true, in the fixed order of contract §7.4,
  after user classes.  Old programs produce byte-identical images.
