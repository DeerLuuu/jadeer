# t4 implementation report — VM-provided Unicode scalar resource + three-file distribution

- Task: t4, attempt `318bf73f-8f2e-4ed3-9b92-3e42b17b491b` (resource-dev)
- ADR: `docs/JADEER_UNICODE_RESOURCE_ADR.md` v1.0 (frozen, decision **C'**)
- Date: 2026-12-23
- Host: Windows x64; MSVC 14.44.35207 (`/W4 /permissive- /utf-8`, C11);
  CMake 3.31.6-msvc6 + Ninja and Visual Studio 17 2022 generators
- Candidates used below (all built from this working tree):
  - Debug: `runtime-native/out/build/x64-Debug/jadeer.exe` (147456 B),
    `jadeer-vm.exe` (436736 B), `jadeer-jbc.exe` (486912 B)
  - Release (fresh configure): `runtime-native/out/build/x64-Release/jadeer.exe`
    (74752 B), `jadeer-vm.exe` (162304 B), `jadeer-jbc.exe` (162816 B)
- Baseline (pre-t4, untouched): `build/Release/jadeer.exe` (67072 B),
  `jadeer-vm.exe` (162304 B, SHA-256 `61f97750…fd706`), `jadeer-jbc.exe` (162816 B),
  `build/selfhost/stage1.jbc` (1235294 B, SHA-256 `52d22269…ed1d9`)

## 1. Result

Implemented decision C' exactly as frozen:

1. **`jadeer-vm` provides a read-only virtual Unicode resource.** In
   `HB_FS_READ_TEXT` the real file is read first. Only when that read returns
   `JR_ERR_NOT_FOUND` **and** the path argument is byte-for-byte
   `compiler/src/lexer/unicode_scalars.txt` (38 bytes, forward slashes,
   lowercase) does the VM synthesize the complete UTF-8 scalar table as a
   fresh ordinary GC `JValue` String and return `JR_OK`.
   Real files win; all other errors and all other builtins are unchanged.
2. **`jadeer.exe` no longer requires a compiler source root.** With
   `JADEER_SOURCE_ROOT` unset/empty the executable-ancestor search is still
   performed; when nothing is found jadeer no longer errors and uses the
   caller's cwd as the compiler subprocess cwd. A non-empty, invalid
   `JADEER_SOURCE_ROOT` still exits 3 with the old message.
3. **No compiler / format change.** `compiler/src/**`, stage1 bytes,
   `.jbc` v1 format, loader, emitter, `jadeer-jbc`, `vm_runner` CLI and all
   public headers are untouched. No new builtin id, std signature, opcode,
   record or environment variable was added.
4. **Three-file UX works**: only `jadeer.exe` + `jadeer-vm.exe` +
   `stage1.jbc` in a temp directory outside the repository, with every
   `JADEER_*` variable cleared, can `jadeer new demo` → `jadeer run
   demo/main.jde` and compile `\u`/`\U`/`\x` sources from any cwd; direct
   `jadeer-vm stage1.jbc -- <src> --emit-jbc …` works as well.

## 2. Changed files (all in t4 in-scope paths)

| Path | Change |
|---|---|
| `runtime-native/src/host_builtins.c` | +85 lines: virtual-resource constants/static asserts (`J_UNICODE_SCALARS_PATH`, `J_UNICODE_SCALARS_BYTES`), `host_is_unicode_scalars_path`, pure-C `host_unicode_scalars_generate`, `host_unicode_scalars_fallback`, and the `HB_FS_READ_TEXT` not-found branch. Nothing else in the file changed. |
| `runtime-native/tools/jadeer.c` | Superimposed on t3's version without reverting any t3 work: `resolve_source_root` gained `bool* hard_error` and no longer errors when no ancestor source root exists; `run_command` treats only an explicitly invalid `JADEER_SOURCE_ROOT` as a toolchain failure and passes `source_root != NULL ? source_root : cwd` as the compiler cwd; new `compiler_stderr_lacks_unicode_table` + a `jadeer: hint:` line after an already-failed compile; `k_top_help` "Toolchain discovery" paragraph updated per ADR §5.2; `k_new_help`/`k_init_help` and all other help text untouched. |
| `runtime-native/tests/test_host_builtins.c` | +252 lines: new `reference_unicode_scalars` / `reference_fnv1a64` / `os_chdir` / `os_getcwd` helpers and `test_unicode_resource_fallback()` called from `main` right after `test_fs_builtins()`. Existing tests untouched. |
| `runtime-native/tests/test_jadeer_cli_integration.c` | +55 lines: new `J2` block after `J`: fake-VM cwd assertion for "no source root anywhere" (U-13a), plus explicit valid `JADEER_SOURCE_ROOT` still used as cwd. Existing scenarios untouched. |
| `scripts/test-jadeer-unicode-resource.ps1` | New end-to-end script (Windows PowerShell 5.1+; standard library only; raw-byte stdout/stderr capture): U-00..U-14, U-17 timing, optional `-SelfCompile` (U-16), optional `-Regression` (old scripts); `-Jadeer/-Vm/-Stage1/-JbcTool/-OldVm/-Keep/-WorkRoot/-SkipPerf`. |
| `scripts/jadeer-unicode-resource-t4-report.md` | This report. |

`runtime-native/CMakeLists.txt` still shows **t3's** uncommitted change (new
`test_jadeer_project_commands` target); t4 did not edit it. No new CMake target
was needed: the t4 C tests extend existing `test_host_builtins` and
`test_jadeer_cli_integration` targets.

`git diff --stat` after the work (includes t3's pending `runtime-native/CMakeLists.txt`
and the t3 part of `jadeer.c`):

```
 runtime-native/CMakeLists.txt                      |   7 +
 runtime-native/src/host_builtins.c                 |  85 ++-
 runtime-native/tests/test_host_builtins.c          | 252 +++++++++
 runtime-native/tests/test_jadeer_cli_integration.c |  55 ++
 runtime-native/tools/jadeer.c                      | 586 ++++++++++++++++++++-
 5 files changed, 967 insertions(+), 18 deletions(-)
```

Static scope check (U-15): `git status --porcelain -- compiler/src runtime/crates
runtime-native/src/bc_format.c runtime-native/tools/jbc_tool.c
runtime-native/tools/vm_runner.c runtime-native/include runtime-native/src/vm.c
runtime-native/src/bc_format.c build` lists only the pre-existing untracked docs
from t1/t2 (`docs/JADEER_*.md`, `docs/probes/unicode_resource/`) — no source
change. `compiler/src/lexer/unicode_scalars.txt` was never modified.

Build-artifact note: the existing `runtime-native/out/build/x64-Release`
directory carried a stale object state whose `/O2` executables crashed even on
a plain source (not reproducible from a fresh configuration with identical
flags); it was removed and re-created from scratch with
`cmake -S runtime-native -B runtime-native/out/build/x64-Release -G Ninja
-DCMAKE_BUILD_TYPE=Release`. All Release numbers below come from that fresh
directory (cross-checked with a second fresh directory `x64-Release-t4`).
This is a build artifact only and is not part of the diff.

## 3. Implementation detail

### 3.1 `runtime-native/src/host_builtins.c`

- Constants (`_Static_assert`-checked): path length 38,
  `J_UNICODE_SCALARS_BYTES = 0x80*1 + 0x780*2 + 0xF000*3 + 0x100000*4 = 4,382,592`.
- `host_unicode_scalars_generate(unsigned char* out)` returns the byte count:
  for `cp = 0..0x10FFFF`, skip `0xD800..0xDFFF`, append the 1/2/3/4-byte UTF-8
  encoding using only integer arithmetic (no platform API, locale, endianness
  or Unicode-version data). Output: 1,112,064 scalars, no BOM/separators,
  SHA-256 `e0a7693f7362e88827c15e772e55b3490bd983f90711df7f3ef36c2b1ef6847e`,
  FNV-1a 64 `10771696169951171557`.
- `host_unicode_scalars_fallback`: `malloc(4382592)` (NULL → `j_rt_oom()`),
  generate, `j_string_new(s, bytes, len, out)` (the existing constructor
  validates UTF-8 and copies into the GC heap), `free(bytes)`, return the
  constructor's result. The temporary buffer never escapes; each missing read
  yields a new GC String (no cache, no static/TLS/global state).
- `HB_FS_READ_TEXT`:

  ```c
  rc = j_fs_read_string(s, path, plen, out);
  if (rc == JR_ERR_NOT_FOUND && host_is_unicode_scalars_path(path, plen)) {
      return host_unicode_scalars_fallback(s, out);
  }
  return rc;
  ```

  `host_is_unicode_scalars_path` is `plen == 38 && memcmp(path, …, 38) == 0`
  (not `strcmp`; embedded NULs are legal in Jadeer strings). The argument is
  rooted by `j_function_call` for the whole call, so `path` remains valid
  after `j_fs_read_string` even under GC stress.

Not virtualized (verified): `fs.exists`, `fs.is_dir`, `fs.list_dir`,
`fs.read_bytes`, `fs.write_text`, `fs.write_bytes`. Real path exists as a
directory → `HostIO`; real file with invalid UTF-8 → `HostInvalidUtf8`;
neither falls back. No modifications to `platform.c`, `string.c`, `vm.c`,
`bc_format.c`.

### 3.2 `runtime-native/tools/jadeer.c`

- `resolve_source_root(cwd, exe_dir, bool* hard_error)`:
  - non-empty `JADEER_SOURCE_ROOT`: unchanged strict validation, old message
    `JADEER_SOURCE_ROOT has no readable compiler/src/lexer/unicode_scalars.txt: <env>`,
    `*hard_error = true`, returns NULL;
  - otherwise: old ancestor search (`source_root_ok` = readable regular file
    `<root>/compiler/src/lexer/unicode_scalars.txt`), returns the first match;
  - no match: returns NULL silently (no `err_printf`).
- `run_command`: `if (c.stage1 == NULL || c.vm == NULL || source_root_error) goto done;`
  — stage1 and VM remain mandatory with their old messages/exit 3; a missing
  optional source root is not a failure.
- Compiler spawn:
  `spawn_capture(c.vm, argv, c.source_root != NULL ? c.source_root : c.cwd, …)`.
  Program-run cwd (`run_program`) is unchanged (caller cwd).
- Old-VM pairing hint (ADR §5.2 item 6, SHOULD): after a non-zero compiler
  exit, if `c.source_root == NULL` and the captured compiler stderr file
  contains `HostNotFound` or `unicode_scalars.txt`, one extra line is printed
  (prefix `jadeer: hint:`): use the `jadeer-vm.exe` from this release or set
  `JADEER_SOURCE_ROOT` to a legacy source tree. Exit code remains 3,
  stdout stays empty, no image/diagnostics are published. The `jadeer: error:`
  line itself is unchanged.
- Top-level help "Toolchain discovery" now says the Unicode scalar resource is
  provided by jadeer-vm and no compiler source tree is required, and describes
  the optional legacy source root. `k_new_help` (532 B) and `k_init_help`
  (493 B) are byte-identical to the t1 frozen text (hashes below).

### 3.3 Interface / compatibility matrix (observed)

| jadeer.exe | jadeer-vm.exe | source root / external table | result |
|---|---|---|---|
| N | N | none | ✅ check/run/build; new/init→run; direct VM; projects |
| N | N | valid `JADEER_SOURCE_ROOT` or ancestor | ✅ real file used (U-06/U-10) |
| N | N | invalid non-empty `JADEER_SOURCE_ROOT` | ✅ exit 3, old message, no diag file (U-12) |
| N | N | real path exists as directory / invalid UTF-8 file | ✅ compile fails, no fallback, no image (U-07) |
| N | **old** (baseline 162304 B) | none | ✅ exit 3, empty stdout, `jadeer: error: compiler failed…`, hint line, no diag (U-11) |
| N | old | valid source root | ✅ old behaviour, `hi 你` (U-11) |
| N | N | arbitrary old image (stage1 unchanged) | ✅ validate/run unchanged (U-14) |
| old | old | valid source root | ✅ old seed + old VM self-compiles `compiler/src` with the external table (hash `52d22269…`) |

## 4. Tests added

### 4.1 C VM-layer test (`test_host_builtins.c`: `test_unicode_resource_fallback`, line 877)

Uses a private empty cwd (`compiler/` created only for the real-file cases and
removed again), checks `fs.read_text` through the public builtin-call bridge:

1. missing file + exact path → `JR_OK`, `JV_STRING`, length 4,382,592,
   byte-identical to an **independently written** reference encoder in the
   test, 1,112,064 code points, FNV-1a 64 = `10771696169951171557`;
2. second missing read → a different GC object with identical bytes (fresh
   string per read, never a shared buffer);
3. result survives `j_gc_collect` while rooted; byte content unchanged;
4. `fs.exists`→false, `fs.is_dir`→false, `fs.read_bytes`→`HostNotFound`,
   `fs.list_dir`→`HostNotFound` for the same path;
5. 8 near-miss missing paths (different name/case/suffix/prefix) still
   `HostNotFound` from `fs.read_text`;
6. real file wins: file content `X` → returns `X`; full 4,382,592-byte real
   copy → equal content; distinct from synthesis;
7. real file with invalid UTF-8 → `HostInvalidUtf8` (no fallback);
8. real path is a directory → `HostIO` twice, `fs.exists` true (no fallback);
9. after removing the directory the fallback works again;
10. GC stress enabled: fallback allocation/return still correct.

(`test_host_builtins` now prints `all RN-J host builtin tests passed (1055119 checks)`.)

### 4.2 C CLI integration test (`test_jadeer_cli_integration.c`: J2, line 1312)

- Copy `jadeer.exe` to `%TEMP%\…\nosrc\jadeer.exe` (no source root among its
  ancestors), `JADEER_SOURCE_ROOT` unset, explicit `JADEER_STAGE1`/`JADEER_VM`
  (fake VM): `check` exits 0, stdout `jadeer: check ok: …`, stderr empty, and
  the fake-VM log records `compile cwd=<caller cwd>` while still using the
  `JADEER_VM` override.
- Same executable with explicit valid `JADEER_SOURCE_ROOT=<g_srcroot>`: check
  exits 0 and fake-VM log records `compile cwd=<g_srcroot>` (old behaviour).
- Result: `test_jadeer_cli_integration: all 242 checks passed` (was fewer
  before; existing checks unchanged and still pass).

### 4.3 PowerShell end-to-end script (`scripts/test-jadeer-unicode-resource.ps1`)

Runs Windows PowerShell 5.1+/7 with only the standard library. It copies
exactly `jadeer.exe`, `jadeer-vm.exe`, `stage1.jbc` to
`%TEMP%\jadeer-unicode-resource-<guid>\iso`, asserts no `compiler/src/lexer/
unicode_scalars.txt` exists in iso or any ancestor, clears every `JADEER_*`
variable of every child, and covers:

- U-00 preflight (iso = 3 files, no source root ancestor);
- U-01 isolated `check`/`run` of `hi \u4F60` (cwd=iso; exact stdout bytes
  `hi 你\n`, exact check line, empty stderr, no new `compiler/`, iso snapshot
  unchanged);
- U-02 cwd=elsewhere, absolute source: check/run/build; built image run with
  `jadeer-vm` → `hi 你\n`;
- U-03 `new demo` → `run main.jde` (`Hello, Jadeer!\n`); `init
  existing-empty-dir` → run; t1 output blocks and only-`main.jde`;
- U-04 multi-module `app/main.jde` + `lib/util.jde` with `\u4F60` and
  `--sema-root`, cwd=iso;
- U-05 direct `jadeer-vm <stage1> --entry main … -- <uni.jde> --emit-jbc …
  --diagnostics-json …` from cwd=iso; run image → `hi 你\n`;
- U-06 real file precedence: full real table copy and single-byte `X`
  (outputs `hi \n` for `X`) via direct VM;
- U-07 directory at the real path → non-zero exit, stderr non-empty, no image;
- U-08 program `read_text` → `1112064` and `10771696169951171557`;
- U-09 `\u0041`, `\u4F60`, `\U0001F600`, `\u0000` (len 1), `\x41`;
- U-10 legacy layout with `JADEER_SOURCE_ROOT=<repo>`; `-Regression` also runs
  `scripts/test-jadeer-cli.ps1` and `scripts/test-jadeer-project-commands.ps1`;
- U-11 conditional: new iso `jadeer.exe` + `-OldVm` (default
  `build/Release/jadeer-vm.exe` when its hash differs from the candidate) and
  no source root → exit 3, empty stdout, `jadeer: error:`, `compiler failed`,
  no diagnostics file; with valid `JADEER_SOURCE_ROOT` → exit 0, `hi 你\n`.
  If no old VM is available it prints SKIP with the reason;
- U-12 invalid `JADEER_SOURCE_ROOT` (exit 3, names variable, no diagnostics
  file), missing stage1 target (exit 3, mentions `stage1.jbc`/`JADEER_STAGE1`),
  missing VM target (names `JADEER_VM`), isolated jadeer.exe without toolchain;
- U-13 runs the candidate build directory's `test_host_builtins.exe` and
  `test_jadeer_cli_integration.exe <jadeer> <fake-vm>` when present (SKIP with
  reason when not built);
- U-14 `jadeer-jbc validate` of stage1, of the old positive image
  `rnib_probe_file.jbc`, and of a freshly built
  `compiler/fixtures/jbc_container_dict.jde`; reports stage1/executable sizes and
  SHA-256;
- U-17 timing: 5× `check uni.jde` in iso vs legacy real-file layout, medians
  printed and the `iso median ≤ legacy median + 20 ms` budget asserted;
- optional `-SelfCompile` (U-16, §5.4 below) and `-Regression` (U-10 old
  scripts).

Exit code 0 only when `failed == 0`; only U-11 / U-13 host-availability pieces
can SKIP, always with a printed reason.

## 5. Command evidence

### 5.1 Builds (exit 0; no new C warnings)

```text
cmd> call vcvars64.bat && cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc test_host_builtins test_jadeer_cli_integration ...
[1/8] Building C object CMakeFiles\jadeer_rt.dir\src\host_builtins.c.obj
...
[8/8] Linking C executable test_host_builtins.exe
exit 0

cmd> cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc
ninja: no work to do.
exit 0

fresh Release:
cmake -S runtime-native -B runtime-native\out\build\x64-Release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build runtime-native\out\build\x64-Release            (all 44 targets)
exit 0
```

Warnings observed: only the pre-existing MSVC driver `D9025: overriding '/W3'
with '/W4'` (CMake's default `/W3` + project `/W4`). The fresh Release build
also emitted the pre-existing `C4702` unreachable-code warning at
`tests/test_host_builtins.c:5293` (the existing batch1 builtins test tail), not
from the new code. No warnings from `host_builtins.c`, `jadeer.c`,
`test_host_builtins.c` additions or `test_jadeer_cli_integration.c`.

### 5.2 Task verify commands

| Command | Result |
|---|---|
| `cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc` | exit 0 (`ninja: no work to do.`) |
| `runtime\target\release\jadeer.exe check compiler\src` | exit 0, stdout 0 B, stderr 0 B (Rust oracle unchanged) |
| `runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_resource_smoke.jbc` | exit 0, stdout `jadeer: built C:\temp\jadeer_resource_smoke.jbc\n`; 4206 B, SHA-256 `d9b4cec8…bd44c`; `jadeer-jbc validate` → `valid C:\temp\jadeer_resource_smoke.jbc`, exit 0 |

### 5.3 New PowerShell matrix

```text
Debug candidate (default run, -Keep once):
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-unicode-resource.ps1
  U-00..U-14, U-17 all [PASS]
  iso (synthesized) check ms: 128.5, 130.3, 121.9, 129.9, 136.4  median=129.9
  legacy (real file) check ms: 131.3, 138.2, 103.3, 134.3, 123.3  median=131.3
  test-jadeer-unicode-resource: passed=144 failed=0 skipped=0
  RESULT PASS (exit 0)

Release candidate (fresh x64-Release; two default runs):
  ... same sections all [PASS]
  run A: iso ms 50.1, 70.3, 49.5, 49.7, 77.5 median=50.1
         legacy ms 68.7, 44.2, 62.3, 48.0, 79.5 median=62.3
  run B: iso ms 72.5, 70.2, 62.9, 73.0, 54.7 median=70.2
         legacy ms 71.7, 70.0, 74.0, 96.2, 55.4 median=71.7
  test-jadeer-unicode-resource: passed=144 failed=0 skipped=0
  RESULT PASS (exit 0)

Release candidate, -SelfCompile -SkipPerf -Keep:
  stage1 -> stage2 build: 70 s, exit 0
  stage2 -> stage3 build: 70 s, exit 0   (JADEER_STAGE1=<stage2>)
  stage1 sha256=52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9
  stage2 sha256=52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9 bytes=1235294
  stage3 sha256=52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9 bytes=1235294
  test-jadeer-unicode-resource: passed=133 failed=0 skipped=0
  RESULT PASS (exit 0)

Release candidate, -SkipPerf -Regression:
  test-jadeer-cli: ALL 847 assertions passed
  test-jadeer-project-commands: passed=690 failed=0 skipped=1 ... RESULT PASS
  test-jadeer-unicode-resource: passed=125 failed=0 skipped=0
  RESULT PASS (exit 0)
```

The one SKIP in the t3 project-commands script is its own `F-05` "concurrent
exclusive-create race verified by code review" item (the white-box `F-04`
check runs when `test_jadeer_project_commands.exe` is built; it was skipped in
the first Release attempt only because that directory had not yet built all
targets — after building all 44 Release targets the script reports 690 pass /
0 fail / 1 skip). No required U-row was skipped in
`test-jadeer-unicode-resource.ps1`: U-11 ran for real because the baseline
`build/Release/jadeer-vm.exe` was available.

### 5.4 Self-compile and legacy seed

- U-16 new toolchain in the isolated three-file directory (fallback path,
  Release): `stage1 → stage2` 70 s, `stage2 → stage3` 70 s; all three images
  SHA-256 `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9`,
  1,235,294 bytes; `jadeer-jbc validate` exit 0 for stage2 and stage3.
- Old seed + old VM + external unicode (old layout): baseline
  `build/Release/jadeer-vm.exe` (162,304 B, SHA-256 `61f97750…fd706`) with
  `build/selfhost/stage1.jbc`, cwd = repository root, direct VM invocation
  compiling `compiler/src/main.jde --sema-root compiler/src` → exit 0 after
  68.7 s, 1,235,294 bytes, SHA-256 `52d22269…ed1d9`. So old seed/old VM still
  builds the unchanged compiler from the external table.
- Script U-14 additionally validates the pre-existing `rnib_probe_file.jbc`
  and builds+validates `compiler/fixtures/jbc_container_dict.jde`.
- Emitted `.jbc` bytes are unchanged: baseline `build/Release/jadeer.exe` and
  the new Debug candidate both build `compiler/fixtures/jbc_container_dict.jde`
  to a 4206-byte image with SHA-256
  `d9b4cec84b77ac1430b01db683b1ea254192d45baaa8bf1b2ee3e285879bd44c`
  (byte-identical; same as the `C:\temp\jadeer_resource_smoke.jbc` output).

### 5.5 Regressions

| Check | Result |
|---|---|
| `ctest --test-dir runtime-native\out\build\x64-Debug` | 24/24 passed (24.43 s) |
| `ctest --test-dir runtime-native\out\build\x64-Release` | 24/24 passed (21.74 s) |
| `scripts/test-jadeer-cli.ps1 -Jadeer <Debug candidate>` | `ALL 847 assertions passed`, exit 0 |
| same, `<Release candidate>` | `ALL 847 assertions passed`, exit 0 |
| `scripts/test-jadeer-project-commands.ps1 -Jadeer <Debug candidate>` | `passed=690 failed=0 skipped=1`, RESULT PASS |
| same, `<Release candidate>` | `passed=690 failed=0 skipped=1`, RESULT PASS |
| `jadeer-vm --version` (Debug and Release) | `jadeer-vm 0.2.0` |
| `jadeer-jbc --version` | `jadeer-jbc 0.2.0` |
| `jadeer-jbc validate build/selfhost/stage1.jbc` | `valid build/selfhost/stage1.jbc`, exit 0 |
| `jadeer new --help` / `jadeer init --help` | 532 B SHA-256 `0ac29aae27656e7bca16b160247fe6f0e9718167fdcb1f3b12720cf76b47f616`; 493 B SHA-256 `255f4ddfdbf023a2db205b74db23ed9390785aaf14ce2d57f485a866d8ea8013` (t1 frozen text, unchanged) |
| `jadeer --help` | 1973 B, SHA-256 `be761f21c8facd77dd8209b64c7a54fd3fa56e8f3d99acac921f834b1c34ff23`; Toolchain discovery now describes the VM-provided resource and the optional legacy source root |

## 6. Performance / size / determinism measurements (U-17, Release)

| Metric | Measured | Budget |
|---|---|---|
| Table bytes / scalars / SHA-256 / FNV-1a 64 | 4,382,592 / 1,112,064 / `e0a7693f…6847e` / `10771696169951171557` | frozen values, verified by the C test byte-for-byte against an independent encoder and by U-08 at program level |
| Fallback generation path (Release, 20 calls in one process, `QueryPerformanceCounter`; includes UTF-8 validation + `j_string_new` copy into the GC heap + GC collect per iteration) | **7.823 ms / call** average | ≤ 10 ms / call (the pure generation loop is a subset) |
| `jadeer check uni.jde` 5-run median — iso (synthesized, no source root) | **50.1 ms** (run A) / **70.2 ms** (run B) | ≤ legacy median + 20 ms (both runs: 50.1 ≤ 82.3, 70.2 ≤ 91.7) |
| same — legacy layout via `JADEER_SOURCE_ROOT` (real 4.4 MB file) | **62.3 ms** (run A) / **71.7 ms** (run B) | baseline; timing varies with machine load, ranking is neutral-to-faster for the fallback |
| Debug-build check medians (for reference) | iso 129.9 ms vs legacy 131.3 ms | — |
| `stage1.jbc` | 1,235,294 B, SHA-256 `52d22269…ed1d9` — **unchanged** | unchanged |
| `jadeer-vm.exe` (Release) | 162,304 B (baseline 162,304 B; **+0 B**) | ≤ +32 KiB |
| `jadeer-jbc.exe` (Release) | 162,816 B (baseline 162,816 B; +0 B) | unchanged |
| `jadeer.exe` (Release) | 74,752 B vs baseline 67,072 B = **+7,680 B**, which includes all of t3's `new`/`init`; the t4-only delta is a few hundred bytes of code/strings | ≤ +8 KiB (and t3 counted separately) |
| self-compile time (Release, fallback path) | 70 s + 70 s | baseline 73,222 ms per compile, same order |
| extra memory | one transient 4,382,592 B buffer + the resulting GC String (same order as reading the real file); no cache / no cross-compile growth | — |

The bench harness (`jadeer_t4_genbench.c`, in `%TEMP%`, not committed) links
the Release `jadeer_rt.lib` and invokes `fs.read_text` 20 times on the exact
path from an empty temp cwd, collecting between calls to keep memory bounded.

## 7. Determinism / safety notes

- Generator output is a pure function of the scalar range; the test compares
  against an independent encoder over all 4,382,592 bytes (so an encoding bug
  cannot self-confirm) and checks the frozen FNV-1a 64 value. U-08 additionally
  hashes the runtime-returned string with the Jadeer `std.bytes.fnv1a64`.
- Only `HB_FS_READ_TEXT`, only `JR_ERR_NOT_FOUND`, only the exact 38-byte path.
  Real file always wins, including a wrong/short `X` file; directory and
  invalid-UTF-8 real paths keep their old host errors.
- The fallback result is a normal GC object allocated through `j_string_new`;
  no borrowed/static buffer, no state across `JState`s, no cache. Tests cover
  distinct objects per read, survival across `j_gc_collect`, and GC stress.
- No persistent files are created by the fallback; the "iso" snapshot and the
  no-`compiler/` checks after check/run/build are part of the script.
- No new dependencies, no network, no subprocess from the VM.

## 8. Limitations

- **Platform**: the matrix was executed on Windows x64 only (the available
  host). The generator and fallback use only standard C (`stdint.h`,
  `stdlib.h`, `string.h`) and no Win32 API; the new tests carry POSIX branches
  (`chdir`/`getcwd`, `_WIN32` guards) so a Linux build/run is expected to
  behave identically via the existing `JR_ERR_NOT_FOUND` mapping, but it was
  not executable in this environment. The PowerShell driver is Windows-only
  by design (as is the existing `test-jadeer-cli.ps1`).
- U-11 is inherently conditional on a pre-t4 `jadeer-vm.exe`; the baseline
  `build/Release/jadeer-vm.exe` was available here and the case passed. On a
  tree rebuilt in place (no old VM left) the script will report SKIP with the
  reason instead of counting it as PASS.
- The "old VM + no source root" failure hint requires the captured compiler
  stderr to contain `HostNotFound` or `unicode_scalars.txt`; if an old VM
  fails differently, jadeer still exits 3 with the old error line (only the
  optional hint line is absent).
- `runtime-native/out/build/x64-Release` was a stale build-artifact directory
  and was re-created from scratch (see §2). `build/Release` (the pre-t4
  baseline used for U-11 and size comparisons) and `build/selfhost` were not
  modified by t4.
- `compiler/src` was deliberately not changed; no generated data module, no
  stage1 resource trailer, no new builtin — per frozen ADR.

## 9. Reproduction map

```powershell
# Debug build + required targets
call vcvars64.bat && cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc test_host_builtins test_jadeer_cli_integration
# fresh Release build (if runtime-native\out\build\x64-Release is absent/stale)
cmake -S runtime-native -B runtime-native\out\build\x64-Release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build runtime-native\out\build\x64-Release

# new matrix (Debug / Release)
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-unicode-resource.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-unicode-resource.ps1 -Jadeer runtime-native\out\build\x64-Release\jadeer.exe -SkipPerf -Regression
# optional slow self-compile (U-16), ~140 s
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-unicode-resource.ps1 -Jadeer runtime-native\out\build\x64-Release\jadeer.exe -SelfCompile -SkipPerf

# regressions
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1 -Jadeer runtime-native\out\build\x64-Debug\jadeer.exe
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-project-commands.ps1 -Jadeer runtime-native\out\build\x64-Debug\jadeer.exe
ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure
ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure
```

The exact stdout/stderr/exit values quoted above were observed in this
session; the new PowerShell script prints per-section PASS/FAIL/SKIP lines and
the final `passed=/failed=/skipped=` summary.
