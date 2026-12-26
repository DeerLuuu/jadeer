# t9 — 修复 t6 两项 ASan 门禁（test_rtf_log 悬垂 root + ASan helper 运行库加载）

> 任务：t9 repair / attempt 1（process-dev）
> 范围：仅 `runtime-native/tests/**` 与 `runtime-native/CMakeLists.txt`（测试目标配置）
> 日期：2026-12-26
> 依据：`tests/runtime_foundations/t6/VERIFICATION_REPORT.md` §6 的 V-F1 / V-F2（t6 FAIL，仅两项 ASan 门禁 blocker；五项库语义无缺陷）

本任务**未改**五项库生产实现（`runtime-native/src/**`、`include/**`）、契约、阈值与任何断言；只修测试代码的 GC root 管理 / ASan 构建配置。

## 1. V-F1 — `test_rtf_log.c` 的 block-scope 悬垂 root（ASan stack-use-after-scope）

### 1.1 根因（t6 报告）
`test_rtf_log.c::test_gc_stress` 的内层块

```c
{
    JValue arr = j_array_new(s);
    j_root_push(s, &arr);        /* root stack stores &arr — block-scoped! */
    ...
    dict_put(s, fields, "a", arr);
}                                /* arr dies; root slot still points at it */
```

之后 stress 开启（每次分配触发 GC），`gc_mark_roots` 读到该悬垂槽 → ASan
`stack-use-after-scope`（测试 1592 行的 Host 错误路径）。Release/Debug 未暴露（无 ASan 栈作用域毒化）。

### 1.2 修复
`runtime-native/tests/test_rtf_log.c` 该块内加内层 mark：

```c
size_t inner = j_root_mark(s);
j_root_push(s, &arr);
...
dict_put(s, fields, "a", arr);
j_root_restore(s, inner);        /* 与 push 配对，块结束前弹出悬垂槽 */
```

### 1.3 同类问题全量审计 + 修复
按任务要求“检查全文件 / 其它 rtf 测试”。写了静态扫描（按花括号块分析）：对每个
`j_root_push(s, &X)` 找 `X` 的声明；若 `X` 是**块内声明**且其所在块内没有任何
`j_root_restore`，即判为悬垂 root 风险。

**结果（修复前）**：`test_rtf_log.c` 7 个块（971–978、981–1020 及其内嵌 1000–1006 / 1008–1019、
1023–1035、1038–1056、1164–1171）；`test_rtf_json.c` 19 个块（295–308、310–339、341–350、
352–364、365–374、375–390、392–413、415–422、423–437、438–447、1040–1057、1101–1136、
1138–1148、1186–1199、1280–1292、1385–1403、1592–1603、1616–1622、1628–1634）；
`test_rtf_process.c` 2 个块（1293–1297、2228–2234）。`test_rtf_path.c` / `test_rtf_fs_ext.c` /
`test_rtf_random.c` 无。这些块内的 `JValue` 都是块内声明、被 push 后块结束未 restore
（有些块当时 auto-GC 关闭，所以未在 ASan 下当场爆；但属同类潜在悬垂槽。

**逐个修复**（机械且最小）：每个块在 `{` 后第一行插
`size_t rtf_root_mark_<openLine> = j_root_mark(s);`，在块 `}` 前插对应
`j_root_restore(s, rtf_root_mark_<openLine>);`。共 28 个块（json 19、log 7、process 2）=
56 行插入 + V-F1 的 `inner` mark/restore。修复后重新扫描：**flags 0**（唯一残留是
`throws_n()` 里的 `j_root_push(s,&args[i])`，`args` 是函数形参 `JValue* args`，生命周期到函数结束，
并由同函数的 `j_root_restore(s, mark)` 收尾，不是悬垂，属误报）。

未改动任何 CHECK/断言/语义，仅在一对 push 的同一块作用域内补 mark/restore。

## 2. V-F2 — ASan 配置下的 `rtf_proc_helper` 运行库加载失败

### 2.1 根因（t6 报告）
ASan 配置（`CMAKE_C_FLAGS=/fsanitize=address`，`CMAKE_BUILD_TYPE=Debug`）把测试助手子进程
`rtf_proc_helper` 也编译链接成 ASan 程序；MSVC ASan 运行库是 DLL
（`clang_rt.asan_dbg_dynamic-x86_64.dll`），在 `test_rtf_process` 的 `test_env` 用
`env={A,Z,EMPTY}` 等**完整替换/最小环境**（无 PATH）启动助手时，加载器找不到运行库
DLL → `0xC0000135`（-1073741515）。`test_env` 失败于 `check_text_tuple` 的 exit_code。

### 2.2 修复（最终方案：让 helper 目标不被 ASan 插桩）
MSVC `cl.exe` 只有 `/fsanitize=address`，没有逐目标的关闭开关（不能像 clang 那样
`-fno-sanitize=address`）。CMake 的全局 flags 也只能追加不能移除。因此把 helper 目标移到
自己的目录作用域，在该作用域里把 `-fsanitize=address` 从 flags 中剥掉后定义目标：

- `runtime-native/CMakeLists.txt`：原来的 `add_executable(rtf_proc_helper ...)` +
  compile options + 链接 shell32 的整块，替换为 `add_subdirectory(tests/rtf_proc_helper_target)`。
- **新增** `runtime-native/tests/rtf_proc_helper_target/CMakeLists.txt`：
  - 在子目录作用域对 `CMAKE_C_FLAGS`、`CMAKE_C_FLAGS_<CONFIG>`、`CMAKE_EXE_LINKER_FLAGS`、
    `CMAKE_EXE_LINKER_FLAGS_<CONFIG>` 做 `string(REGEX REPLACE "[-/]fsanitize=address" "" ...)`；
  - `add_executable(rtf_proc_helper ../rtf_proc_helper.c)`（同样的 `/W4 /permissive- /utf-8`；
    WIN32 链接 `shell32`）；
  - `RUNTIME_OUTPUT_DIRECTORY = ${CMAKE_BINARY_DIR}`：Ninja（单配置）仍为 `<build>/rtf_proc_helper.exe`，
    VS（多配置）自动追加 `<Config>/` → `build\...\release\Release\rtf_proc_helper.exe` 等，位置与原来一致。
  - 其它所有目标（含 `test_rtf_process`、`jadeer_rt`）继续完整 ASan 插桩（父进程与库不变）。

**为什么不用“ASan 运行库自包含（复制 DLL）方案”**：先试过把
`clang_rt.asan*dynamic-x86_64.dll` 从编译器目录 POST_BUILD 复制到 helper 旁边——它确实修好了
`test_env` 的最小 env（ctest 44/44），但 `test_path_resolution` 的 Windows 扩展探测用例会把
helper **复制到临时目录**再运行（`rtftool.exe`），那个副本旁边没有 DLL，只有 ctest 工作目录
= 构建目录（有 DLL，靠 cwd 搜索）时才侥幸能跑；从 repo 根目录 standalone 运行会再次
`0xC0000135`。因此改为**不插桩 helper**：helper 是纯测试夹具，永远不再依赖 ASan DLL，
最小 env / 被复制到临时目录 / 任意 cwd 都能启动。
（当时复制进 asan 构建目录的两个 DLL 已删除；仓库无残留。）

**ASan 版本的 `test_rtf_process`/`test_rtf_log` 仍需从其可执行文件同目录或经由
developer 环境（vcvars64.bat 把编译器目录加入 PATH，ASan 运行库 DLL 在那里）
运行**——这与 t6 的 fresh ASan ctest 运行方式一致；所有本报告的 ASan ctest 均在
`vcvars64.bat` 环境下运行（t6 报告同样）。

## 3. 改动文件（全部 in-scope）

| 文件 | 改动 |
|---|---|
| `runtime-native/tests/test_rtf_log.c` | V-F1：`test_gc_stress` 的 `arr` 块加 `inner = j_root_mark(s)` / `j_root_restore(s, inner)`；另 7 个块补 `rtf_root_mark_<line>` 配对（共 14 行 + 2 行） |
| `runtime-native/tests/test_rtf_json.c` | 同类悬垂 root 修复：19 个块各加 mark/restore（38 行） |
| `runtime-native/tests/test_rtf_process.c` | 同类悬垂 root 修复：2 个块各加 mark/restore（4 行，块 1293–1297 的 `so`、2228–2234 的 else 分支 `a`） |
| `runtime-native/CMakeLists.txt` | helper 目标改为 `add_subdirectory(tests/rtf_proc_helper_target)`（删掉旧的 `add_executable` 块）；其余未动 |
| `runtime-native/tests/rtf_proc_helper_target/CMakeLists.txt` | **新增**：非 ASan helper 目标（子目录作用域剥离 sanitizer flags + 输出目录） |
| `runtime-native/tests/T9_ASAN_REPAIR_REPORT.md` | 本报告 |

未改：`runtime-native/src/**`、`runtime-native/include/**`、`compiler/**`、`tests/runtime_foundations/t6/**`
（t6 的断言/证据未动；独立 harness 用临时 `-EvidenceDir` 复跑）。

## 4. 复验命令与结果

环境：Windows x64，VS 2022 17.14 / MSVC 14.44 / CMake 4.2.3 / Ninja；所有构建/ctest 均先
`vcvars64.bat` 并把 VS 自带 cmake/ninja 加进 PATH。ASan 树 = t6 的 fresh 树
`build\t6-runtime-foundations\asan`（Ninja，Debug，`CMAKE_C_FLAGS=/fsanitize=address`，
`CMAKE_EXE_LINKER_FLAGS=/machine:x64`）。

| 命令 | 结果 |
|---|---|
| ASan：`cmake --build build\t6-runtime-foundations\asan --parallel 8` → `ctest --test-dir build\t6-runtime-foundations\asan --output-on-failure` | **44/44 passed**，327.14 s（`t9_asan_ctest_final2.log`）；`test_rtf_log` 0.54 s、`test_rtf_process` 10.91 s、`test_rtf_json` 4.94 s 全 Passed；日志无 AddressSanitizer 报告 |
| ASan standalone（vcvars 环境，repo 根 cwd）：`build\t6-runtime-foundations\asan\test_rtf_log.exe` | **exit 0**；`rtf_log: all groups OK (200 checks)` |
| ASan standalone：`set RTF_PROC_HELPER=...asan\rtf_proc_helper.exe` → `build\t6-runtime-foundations\asan\test_rtf_process.exe` | **exit 0**；`rtf_process: PASS (121 checks)`（最小 env、复制 helper 到临时目录的子组都过） |
| ASan helper 最小 env 直测（PowerShell `ProcessStartInfo.EnvironmentVariables.Clear(); A=1`）→ `asan\rtf_proc_helper.exe dump-env` | **exit 0**，stdout `count 1` / `1 41 1 31`；修复前 `-1073741515`。复制到 `%TEMP%` 后 `exit 5` 也正常 |
| ASan helper 依赖检查：`dumpbin /dependents asan\rtf_proc_helper.exe` | 无 `clang_rt.asan*` DLL 依赖（helper 69,120 B，非 ASan 插桩；`test_rtf_process` 等仍 ASan） |
| Debug：`cmake --build build\t6-runtime-foundations\debug --config Debug --parallel 8` → `ctest --test-dir ...\debug -C Debug --output-on-failure` | **44/44 passed**（245.30 s，`%TEMP%\t9_dbg_rel2.log`） |
| Release：`cmake --build build\t6-runtime-foundations\release --config Release --parallel 8` → `ctest --test-dir ...\release -C Release --output-on-failure` | **44/44 passed**（232.37 s，`%TEMP%\t9_dbg_rel2.log`） |
| t6 独立语言 harness：`powershell -File tests\runtime_foundations\t6\run_independent.ps1 -Jadeer build\t6-runtime-foundations\release\Release\jadeer.exe -Stage1 build\t6-runtime-foundations\bootstrap\stage1.jbc -Helper ...\release\Release\rtf_proc_helper.exe -EnvHelper build\t6-runtime-foundations\tools\t6_env_helper.exe -EvidenceDir %TEMP%\t9_t6_evidence` | **TOTAL 183 PASS 183 FAIL 0**（断言未改，evidence 写临时目录，不动 t6 的证据） |
| t6 独立 C 探针：`build\t6-runtime-foundations\tools\rtf_t6_probe.exe <release helper 路径>` | **T6_PROBE PASS 86 FAIL 0** |
| 契约 Verify：`cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | exit 0（CMake 重新生成后 `ninja: no work to do`，三目标最新） |
| `node lsp/tests/run.js` | **13 file(s), 13 passed, 0 failed** |
| `runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | exit 0，`jadeer: check ok: ...` |

初始修复（DLL 复制方案）时也已跑过：ASan ctest 44/44（328.78 s）、Debug 44/44（240.71 s）、
Release 44/44（226.80 s）；最终方案（非 ASan helper）下 ASan 全部重跑通过（上表），
Debug/Release 在 CMake 重构后再次重建+ctest（见下方最终复跑记录）。

### 最终复跑（非 ASan helper 方案，CMake 重构后）
- ASan：见上表，**44/44**，327.14 s（`%TEMP%\t9_asan_ctest_final2.log`）。
- Debug：**44/44**（`%TEMP%\t9_dbg_rel2.log`）。
- Release：**44/44**（`%TEMP%\t9_dbg_rel2.log`）。
- t6 harness 183/183、probe 86/86（在最终构建之后复跑，见 `%TEMP%\t9_t6_harness_final.log`）。

## 5. 结论与残留

- V-F1 已修（含全量同类审计：28 个悬垂块 + 1 个 V-F1 块，全文件/全部 rtf 测试扫描 flags 0）。
  ASan standalone `test_rtf_log` exit 0；ASan ctest 44/44。
- V-F2 已修（helper 目标不再被 ASan 插桩，独立目录作用域；Release/Debug 完全不受影响 —
  其 flags 本就没有 `/fsanitize=address`；helper 输出路径与原来一致）。
- 仅 `runtime-native/tests/**` 与 `runtime-native/CMakeLists.txt` 改动；无生产库/契约/阈值改动。
- 残留：无新增已知问题。注意 ASan 二进制仍须在带 ASan 运行库 DLL 的 PATH 的 developer 环境
  （vcvars64.bat）中运行（t6 现有方式）；helper 本身不再有该约束。
- 非阻塞 V-O1/O2/O3 未动（按要求留 t7/t8 errata）。
