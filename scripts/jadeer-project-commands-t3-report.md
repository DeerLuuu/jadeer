# t3 implementation report — `jadeer new <path>` / `jadeer init [path]`

- Task: t3, attempt `ee44e5a4-dc8e-4aca-9830-7e8af3ebd2ae` (cli-dev)
- Contract: `docs/JADEER_PROJECT_COMMANDS_CONTRACT.md` v1.0 (frozen, 728 lines)
- Date: 2026-12-23
- Host: Windows x64, Windows PowerShell 5.1.26100.10248, MSVC 14.44.35207 (`/W4 /permissive- /utf-8`, `/std:c11`), CMake 3.31.6-msvc6, Ninja
- Candidate: `runtime-native/out/build/x64-Debug/jadeer.exe`, 147456 bytes,
  SHA-256 `f108f692081ec5c5c3f2ab39b1a6edea96d6bf84a6fdd733a95efef70907eb53`
- `runtime-native/tools/jadeer.c` SHA-256 `29f06051a87899884a9cc1a4d756bbfafeb5b1d6720291493c2cacc64f91b70b`

## 1. Changed files (all inside the t3 in-scope paths)

| Path | Change |
|---|---|
| `runtime-native/tools/jadeer.c` | New `CMD_NEW`/`CMD_INIT`, `parse_project_sub`, `k_new_help`/`k_init_help`, updated `k_top_help`, project command implementation (template write, directory creation, conflict checks, rollback), dispatch and top-level usage details. C11, system APIs only; no new link libraries. |
| `runtime-native/CMakeLists.txt` | New test target `test_jadeer_project_commands` (7 lines). Existing targets untouched. |
| `scripts/test-jadeer-project-commands.ps1` | New contract test script (H/N/I/F/R matrix, stdlib only, ASCII-only source, raw-byte stdout/stderr capture). |
| `tests/test_jadeer_project_commands.c` | New white-box rollback test (fault injection under `JADEER_CLI_TESTING` only). **Ignored by the repo's `/tests/*` rule — use `git add -f` when committing.** |
| `scripts/jadeer-project-commands-t3-report.md` | This report. |

Not modified: `runtime-native/tests/*`, `compiler/src/`, `runtime-native/src/`,
`runtime-native/include/`, `runtime/`, `docs/`, `build/` artifacts. The only tracked
files in `git diff --name-only` are `runtime-native/CMakeLists.txt` and
`runtime-native/tools/jadeer.c` (R-07).

## 2. Build (R-04)

The build was run from a Visual Studio developer environment
(`vcvars64.bat`, because `cl.exe` needs the standard `INCLUDE`/`LIB` variables):

```text
call vcvars64.bat && cmake --build runtime-native\out\build\x64-Debug --target jadeer test_jadeer_cli test_jadeer_project_commands
[1/6] Building C object CMakeFiles\jadeer.dir\tools\jadeer.c.obj
[2/6] Building C object CMakeFiles\test_jadeer_project_commands.dir\S_\jadeer\tests\test_jadeer_project_commands.c.obj
[3/6] Building C object CMakeFiles\test_jadeer_cli.dir\tests\test_jadeer_cli.c.obj
[4/6] Linking C executable jadeer.exe
[5/6] Linking C executable test_jadeer_project_commands.exe
[6/6] Linking C executable test_jadeer_cli.exe
exit 0
```

The only warning is the pre-existing `cl : Command line warning D9025: overriding '/W3' with '/W4'`
emitted by CMake's default `/W3` plus the project's `/W4`; no C compiler warnings from
`jadeer.c`, `test_jadeer_cli.c` or `test_jadeer_project_commands.c` at `/W4 /permissive- /utf-8`.
`jadeer` still does not link `jadeer_rt`; no third-party code, Rust, Node or network added.
No new compile dependency was added; `<wchar.h>` (standard C header) was included for `wcscmp`.

After the white-box target was added, CMake re-ran configure automatically (`Configuring done`
/ `Generating done`, exit 0).

## 3. Verify commands (`--help`)

```text
runtime-native\out\build\x64-Debug\jadeer.exe --help      -> exit 0, stderr empty, 1770 bytes
runtime-native\out\build\x64-Debug\jadeer.exe new --help  -> exit 0, stderr empty, 532 bytes
    SHA-256 0ac29aae27656e7bca16b160247fe6f0e9718167fdcb1f3b12720cf76b47f616  (k_new_help, exact)
runtime-native\out\build\x64-Debug\jadeer.exe init --help -> exit 0, stderr empty, 493 bytes
    SHA-256 255f4ddfdbf023a2db205b74db23ed9390785aaf14ce2d57f485a866d8ea8013  (k_init_help, exact)
```

Top-level help contains the two new usage lines, the two Commands lines and
`'jadeer new --help'` / `'jadeer init --help'`; it grew from 1559 to 1770 bytes and its new
SHA-256 is `adc3ba02f08f0fb80304fdea0ed1f32cd81c2a955e00333fe6cf8be7a451342c`.
`build --help` (1182 B, `e23c6d61…78bfa`), `check --help` (944 B, `c07549bf…5ce36`) and
`run --help` (1176 B, `6708abfe…9bd4e`) are byte-identical to the pre-change
`build/Release/jadeer.exe` output (compared directly before rebuilding).

## 4. Template and real `new -> run` evidence

```text
jadeer new demo          -> exit 0; stdout exactly:
jadeer: created project: demo

Next steps:
  cd "demo"
  jadeer run main.jde
demo/main.jde: 90 bytes, SHA-256 b86d0ea4b5f0c9ccb85512b9b19e536584b8a7ae374f46941399f51f0f16bc2d
cd demo && jadeer run main.jde   -> exit 0; stdout "Hello, Jadeer!\n" (15 bytes); stderr empty
cd demo && jadeer check main.jde -> exit 0; stdout "jadeer: check ok: main.jde\n"; stderr empty
entries after run/check: main.jde only (no .jbc, no temp file)
```

The same `run`/`check` assertions are made by the script in N-01, I-01, I-04, N-02, R-06.

## 5. Test runs

### 5.1 New script — `scripts/test-jadeer-project-commands.ps1`

```text
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-project-commands.ps1
(jadeer resolved by default candidate order to runtime-native\out\build\x64-Debug\jadeer.exe)
...
test-jadeer-project-commands: passed=690 failed=0 skipped=1
test-jadeer-project-commands: RESULT PASS
exit 0, ~13 s, no scratch left behind (scratch auto-removed)
```

Parameters implemented: `-Jadeer` (same candidate order as the old script), `-Keep`,
`-WorkRoot` (a fresh `jadeer-project-<random>` directory is created below it).
The only SKIP is the code-review-only row F-05. All other conditional rows were executed
on this host (see section 7).

Coverage by section (each section prints PASS/FAIL/SKIP):

- Fixtures: template/help constant self-check (90 B / 532 B / 493 B + contract SHA-256).
- H-01…H-12: top-level help, version, new/init help variants, missing/empty path, second
  positional, all listed unknown options (+ extras such as `--help=1`, `-hX`), `--` reject,
  top-level missing/unknown subcommands, unchanged build/check/run help hashes, `-myproj`.
- N-01…N-11: template + exact block + run/check, absolute nested Unicode/space path, `a\b\c`
  and `a/b/c`, `.`, existing empty dir (creation time unchanged), non-empty (file/hidden/
  subdir/existing project), file target, blocker ancestor, isolated root via `subst`,
  trailing separator, `..\sibling` from caller cwd.
- I-01…I-09 (+ I-10 in the subst section): bare `init`, existing empty dir (plain/trailing
  separator), busy dir snapshot, absolute Unicode dir, missing dir, file target, repeated
  init no-op (`fresh`, `.`, `made`, and Windows case-folded `MAIN.JDE`), edited/CRLF/extra-LF
  conflicts (+ repeat), `main.jde` as a directory.
- F-01 usage errors leave the filesystem untouched (24 commands, batch snapshot).
- F-02/F-03 ACL deny-write tests; F-04 white-box rollback test; F-05 SKIP;
  F-06 byte-level template assertions on N-01 and I-01 output.
- R-01 old script; R-02 ctest; R-03 project-mode smoke; R-05 isolated single-exe test
  (including bogus `JADEER_*`); R-06 default-discovery run/check.

Stdout/stderr are read as raw bytes from the redirected base streams (not through a text
decoder or console code page); all success blocks, help texts and usage/error blocks are
compared byte for byte. `JADEER_*` variables are removed from the child environment.
Unicode directory names are assembled from `[char]` code points, so the script source is
pure ASCII with LF endings (verified: 0 bytes > 0x7F, no BOM) and PS 5.1 reads it regardless
of code page.

### 5.2 Old script (R-01)

```text
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1 -Jadeer <candidate>
test-jadeer-cli: ALL 847 assertions passed      (exit 0)
```

Baseline was 847 assertions before t3; the count did not decrease and no assertion was
edited. Note: the old script's A-04…A-15 block compares `%TEMP%\jadeer-*` before/after its
usage-error commands. During this session a concurrent teammate created `jadeer-t2-*`
entries in `%TEMP%`, which made that unrelated assertion fail once (846 passed, 1 failed).
It passes again with an isolated `TEMP`/`TMP` for the child process; therefore the new
script's R-01 invocation gives the old script a private `TEMP`/`TMP` directory below its
scratch (`old-script-temp`), inherited by its jadeer child processes. This is an old-script
environment sensitivity, not a jadeer regression; t5 should run the old script in a quiet
TEMP or with an isolated `TEMP`/`TMP`.

### 5.3 Existing ctest (R-02)

```text
ctest --test-dir runtime-native\out\build\x64-Debug -R "test_jadeer_cli" --output-on-failure
1/2 Test #22: test_jadeer_cli ..................   Passed
2/2 Test #23: test_jadeer_cli_integration ......   Passed
100% tests passed, 0 tests failed out of 2        (exit 0)
```

`runtime-native/tests/test_jadeer_cli.c` and `test_jadeer_cli_integration.c` are byte-unchanged.
`test_jadeer_cli.c` was rebuilt from the modified `jadeer.c` and still compiles and passes.

### 5.4 White-box rollback test (F-04)

```text
ctest --test-dir runtime-native\out\build\x64-Debug -R "test_jadeer" --output-on-failure
1/3 test_jadeer_cli passed, 2/3 test_jadeer_cli_integration passed, 3/3 test_jadeer_project_commands passed
100% tests passed, 0 tests failed out of 3
runtime-native\out\build\x64-Debug\test_jadeer_project_commands.exe
test_jadeer_project_commands: ALL 40 assertions passed   (exit 0)
```

The test injects failures under `JADEER_CLI_TESTING` only (production build compiles the
hooks out) and proves in-process:
1. `new a\b\c` with a failed main.jde write → exit 3, empty stdout, single-line
   `cannot write main.jde: a\b\c\main.jde: …`, all of `a`, `a\b`, `a\b\c` removed (cwd empty).
2. `new d\e\f` with the 2nd mkdir failing → exit 3, `cannot create project directory: …`,
   `d` (created before the failure) removed, nothing left.
3. `new existing` (existing empty dir) with a failed write → exit 3, the existing dir is
   still there and still empty (not deleted).
4. `init initdir` with a failed write → exit 3, `keep.txt` unchanged, no `main.jde`, no residue.
5. With hooks disabled the same `new ok\sub` succeeds and writes the 90-byte template.

## 6. Exit-code / output matrix covered by the script

| Rows | exit | stdout | stderr |
|---|---:|---|---|
| H-03/H-04, H-01, H-11, `new --help`, `init --help`, help-wins variants | 0 | exact frozen help bytes | empty |
| H-02, `--version [extra…]` | 0 | `jadeer 1.0.0\n` | empty |
| N-01..N-05, N-10, N-11, H-12 `.\-myproj` (`new` success) | 0 | `jadeer: created project: <D>\n\nNext steps:\n  cd "<D>"\n  jadeer run main.jde\n` | empty |
| I-01..I-04 (`init` created main.jde) | 0 | `jadeer: initialized project: <D>\n…Next steps…` | empty |
| I-07 (`init` exact template already present) | 0 | `jadeer: project already initialized: <D>\n` | empty |
| H-05..H-10, F-01 (usage errors) | 2 | empty | `jadeer: usage error: <detail>\nTry 'jadeer --help' for more information.\n` |
| N-06, N-07, N-09 | 3 | empty | `jadeer: error: project directory is not empty: <D>\n` / `…project path exists and is not a directory: <D>\n` / `…refusing to initialize a filesystem root: <D>\n` (exact) |
| N-08, F-02 | 3 | empty | one line starting `jadeer: error: cannot create project directory: ` + `<OS reason>` |
| I-05, I-06, I-10 | 3 | empty | `jadeer: error: project directory not found: <D>\n` / `…project path is not a directory: <D>\n` / `…refusing to initialize a filesystem root: <D>\n` (exact) |
| I-08 | 3 | empty | `jadeer: error: main.jde already exists with different content: <D>\main.jde\n` (exact) |
| I-09, F-03 | 3 | empty | one line starting `jadeer: error: cannot read main.jde: <main-display>` / `jadeer: error: cannot write main.jde: <main-display>` + `<OS reason>` |
| F-04 (injected write/mkdir failure) | 3 | empty | one `jadeer: error: …` line (exact prefix above) |

`new`/`init` never return 1/4/5: both command functions only return 0 or 3, and parser errors
return 2 before any filesystem access. Usage errors are decided before `plat_get_cwd()` or
any path probe; help is decided during the left-to-right scan and wins over any error.

## 7. Conditional rows, limitations, not covered

- **F-05 — SKIP (code review only, as allowed):** `main.jde` is created exclusively by the
  existing `plat_write_new_file` (`CreateFileW(..., CREATE_NEW, ...)` on Windows,
  `open(O_WRONLY|O_CREAT|O_EXCL, 0666)` on POSIX). There is no temporary file + rename in the
  project commands, so an existing `main.jde` (including one that appears after the `init`
  probe) can never be replaced. `init` reads a conflicting existing file only after
  `GetFileAttributesW`/`lstat` says it exists; a probe miss falls through to the exclusive
  create, which fails without overwriting. No non-deterministic race injection is attempted.
- **F-02, F-03 — executed:** `icacls /deny <user>:(W)` on the target/parent; effectiveness is
  probed first (if the ACE does not block creation for the current token the row is SKIPped).
  On this host both runs executed and passed; the ACE is removed before any PowerShell
  directory enumeration and in `finally`.
- **N-09, I-10 — executed:** `subst <free letter>: <scratch>\rootmount` isolates the root;
  both `new X:\` and `init X:\` exit 3 with the exact root-refusal line and an unchanged
  empty rootmount; the mapping is removed in `finally`. No real system root was touched.
- **F-04 — executed** via the white-box test target described in 5.4. Without that target
  built the script records `SKIP F-04` with a clear reason.
- **R-04 / R-07 — report-level:** the C11 build (section 2) and the static scope check
  (`git diff --name-only`: only the two tracked in-scope files; no changes under
  `compiler/src`, `runtime-native/src`, `runtime-native/include`, `runtime-native/tests`,
  `docs`, `build/selfhost`) cannot be re-run from inside the script without a compiler
  environment; they are given here and in the task completion payload.
- **POSIX code paths:** only Windows x64 was executed on this host. The POSIX branches
  (`opendir/readdir`, `lstat`, `/` root check, mode 0700/0666 via the existing helpers) are
  written under the same `#if` structure but were not compiled or exercised here.
- **PowerShell 7:** not installed on this host (`pwsh.exe` absent); the script was executed
  with Windows PowerShell 5.1.26100. The script uses only PS 5.1-compatible syntax/APIs
  (no ternary, no `??`, no `GetRelativePath`), and should run unchanged on 7+.
- **Memory-exhaustion / cwd-unavailable paths** and an enumeration-permission failure of
  `new` (`cannot read project directory`, vs. the ACL write-denial cases above) were not
  constructed as black-box tests; they are short OOM/`plat_*` failure branches and were
  reviewed. `init`'s `main.jde`-unreadable path is covered by I-09 (directory) and the ACL
  machinery is exercised by F-03.
- **Long tokens:** usage detail strings reuse the existing `CliOptions.usage[512]` buffer;
  tokens longer than that could be truncated in the usage message. The frozen matrix tokens
  are short and match exactly. Long/OS-reserved paths are delegated to the host filesystem.
- `tests/test_jadeer_project_commands.c` lives under `/tests/*` which this repository ignores;
  it exists in the working tree and is referenced by CMake, but a commit must add it with
  `git add -f` (or t8 must carry it along). `runtime-native/out/**` is ignored build output.

## 8. Implementation summary (for reviewers)

- Parser: new `parse_project_sub()`; `parse_sub()` is unchanged, so build/check/run parse
  results are untouched. `CliOptions` gained no fields; only `CMD_NEW`/`CMD_INIT` were
  appended to `Command`.
- `new`: resolve cwd + lexical absolute path (reusing `normalize_abs`), reject filesystem
  roots (`win_root_len`/`/`), existing dir → enumerate (`FindFirstFileW` / `opendir`, skipping
  `.`/`..`) → reject non-empty, accept empty; existing non-dir → reject; missing → collect
  the non-existing suffix deepest-first (stopping at the first existing ancestor or at a
  non-existent root) and `plat_mkdir` outermost-first. Only a failure after the creation of
  `main.jde` rolls back the directories recorded in the list, innermost first, with
  `plat_remove_dir` (empty-only). Folders that existed before are never in the list.
- `init`: requires an existing directory (never creates one), probes `main.jde` with
  `GetFileAttributesW`/`lstat`, reads it with `plat_read_file`, compares length 90 +
  `memcmp`; equal → single-line already-initialized no-op; different → conflict exit 3
  without writes; unreadable → exit 3; absent → exclusive `plat_write_new_file` (which removes
  its own partial file on failure).
- Errors use the existing `err_printf` (`jadeer: error: …`) and `print_usage_error`; success
  blocks go through `out_puts`/`g_out` and are flushed. `new`/`init` never call toolchain
  discovery, `spawn_*`, `plat_getenv_utf8` or any network API.
- OS reasons are captured immediately after the failing platform call into a local buffer
  before any rollback, and fall back to `I/O error` if no OS code was reported (the helper
  only emits a reason; tests assert the frozen prefix and single-line shape).
