# Runtime Foundations t6 — 独立验证报告（attempt 2 = FINAL: PASS；attempt 1 历史见 §6/§11）

- 任务：t6 独立验证：`std.json` / `std.process` / `std.path`·`std.fs` / `std.log` / `std.random`（verification，不改生产源码）
- 日期：2026-12-26（Asia/Shanghai）
- 基线：`git HEAD = 33b8407cd8119f9cce1d5ff0751bb7775c653396`，工作区含 t2–t5 的 20 个已修改跟踪文件 + t9 repair 的测试/CMake 修复 + 新文件（见 `evidence/git-status.txt`）；验证者未修改任何生产源码。
- 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md`，SHA-256 `708aa77d1c25f1d3f0f8940a2687753a3e53c02b6dd730f570c5d2745f7fc402`（与冻结值一致）。
- **总体结论（attempt 2，最终）：PASS。** attempt 1 的两项 blocker（V-F1 `test_rtf_log.c` 悬垂 GC root、V-F2 ASan 下 helper 运行库加载失败）已由 t9 repair 修复（`runtime-native/tests/T9_ASAN_REPAIR_REPORT.md`）；attempt 2 在**全新目录** `build/t6-runtime-foundations/attempt2/{release,debug,asan,...}` 重新构建并复跑：Release/Debug/ASan 根 CTest 均 **44/44 PASS**（ASan 日志 0 条 AddressSanitizer 报告）、4 独立套件 65/4/5/5、bootstrap 三级同字节、独立语言夹具 183/183、独立 C 探针 86/86、静态审计 16/16、旧/新 fixture 脚本全过、POSIX WSL rtf C 6/6 + 语言 case 全过。详见 §11「Attempt 2 复验记录」。
- attempt 1 历史结论（保留）：FAIL（ASan 根 CTest 42/44）；两项 finding 的根因、复现与修复建议见 §6，attempt 2 已复验关闭。

---

## 1. 环境

| 项 | 值 |
|---|---|
| OS | Windows 11 家庭版 中文版 10.0.26300 build 26300 |
| CPU / 逻辑处理器 | 13th Gen Intel Core i9-13900HX / 32 |
| Windows shell | PowerShell 5.1.26100.10248 |
| CMake | 3.31.6-msvc6（VS 2022 Community 自带） |
| MSVC | 19.44.35217.0（VS 2022 Community，x64） |
| Python | 3.11.9（独立 random 参考实现） |
| WSL | Ubuntu-26.04，gcc 15.2.0，cmake 4.2.3，x86_64（Linux 6.6.87.2-microsoft-standard-WSL2） |
| 原始环境记录 | `evidence/environment.txt` |

## 2. 候选镜像与固定点

| 项 | 大小 | SHA-256 |
|---|---|---|
| t6 fresh 候选 `bootstrap/stage1.jbc`（旧 seed → 新源码） | 1,399,284 | `513a739da9e6dc3c861e75cd10d3f0f44004f07d1932f3f00cd24cf66fa57479` |
| `bootstrap/stage2.jbc`（stage1 → 新源码） | 1,399,284 | 同上（逐字节相同） |
| `bootstrap/stage3.jbc`（stage2 → 新源码） | 1,399,284 | 同上（逐字节相同） |
| POSIX gcc15 候选 `posix/candidate.jbc` | 1,399,284 | 同上（跨工具链逐字节相同） |
| 跟踪固定点 `build/selfhost/stage{1,2,3}.jbc`（**未改**） | 1,378,183 | `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301` |

- 三级候选构建命令（Release `jadeer-vm`）：
  `jadeer-vm <seed.jbc> --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- compiler\src\main.jde --emit-jbc <out.jbc> --sema-root compiler\src`
  耗时 48.5 s / 50.6 s / 50.5 s；三次 `jadeer-jbc validate` 均 exit 0；stage1=stage2=stage3。
- `evidence/bootstrap-stage{1,2,3}.txt`、`evidence/candidates.txt`；`evidence/git-diff-stat.txt`、`evidence/static-audit.txt` 确认 `build/selfhost/**` 未改、`fixpoint.txt` 仍 `fixed_point: True`。
- `jadeer.exe check compiler\src\main.jde --sema-root compiler\src`（旧 tracked stage1）→ exit 0，`check ok`（46.6 s，`evidence/compiler-selfcheck.txt`）。

## 3. 构建与套件门禁

| 门禁 | 结果 | 证据 |
|---|---|---|
| fresh out-of-tree Release 配置+全目标构建（`build/t6-runtime-foundations/release`，VS 17 2022 x64） | **PASS**（configure exit 0；build exit 0） | `evidence/configure-release.txt`, `evidence/build-release.txt`, `evidence/build-release-retry.txt` |
| fresh out-of-tree Debug 配置+全目标构建（`.../debug`） | **PASS** | `evidence/configure-debug.txt`, `evidence/build-debug.txt` |
| fresh out-of-tree ASan（Ninja，`CMAKE_BUILD_TYPE=Debug`，`CMAKE_C_FLAGS=/fsanitize=address`，`CMAKE_EXE_LINKER_FLAGS=/machine:x64`） | **PASS**（124/124 targets 链接） | `evidence/configure-asan.txt`, `evidence/build-asan.txt` |
| Release 根 CTest | **PASS 44/44**（354.06 s） | `evidence/ctest-release.txt` |
| Debug 根 CTest | **PASS 44/44**（381.21 s） | `evidence/ctest-debug.txt` |
| ASan 根 CTest | **FAIL 42/44**（407.72 s）— `test_rtf_process`、`test_rtf_log` 失败 | `evidence/ctest-asan.txt`, `evidence/asan-repro-*.{out,err}` |
| 独立套件 independent（fresh Release） | **PASS 65/65**（332.8 s） | `evidence/ctest-suite-independent.txt` |
| 独立套件 host-builtins-independent | **PASS 4/4**（268.9 s） | `evidence/ctest-suite-host-builtins-independent.txt` |
| 独立套件 jbc-tool-independent | **PASS 5/5**（36.8 s） | `evidence/ctest-suite-jbc-tool-independent.txt` |
| 独立套件 vm-runner-independent | **PASS 5/5**（32.2 s） | `evidence/ctest-suite-vm-runner-independent.txt` |
| 旧 fixture 脚本（候选镜像）：`std_t6_check.ps1` | **PASS 30 checks** | `evidence/fixture-old_std_t6.txt` |
| 旧 fixture：`collections_t7_check.ps1` / `range_for_t4_check.ps1` / `str_methods_t5_check.ps1` | **PASS**（10 pos+1 proj+10 neg+2 emit+7 rte / 10 pos+14 neg+4 rte / 7 pos+5 neg+3 rte） | `evidence/fixture-old-*.txt` |
| 实现者新 fixture 脚本（候选镜像）：json/process/path_fs/log/random | **PASS 20 / 19 / 20 / 22 / 15 checks** | `evidence/fixture-impl_*.txt` |

备注：第一次 Release 全目标构建时曾同时运行 Debug configure，MSBuild 的 `ZERO_CHECK` 报 `CMake error: Cannot restore timestamp .../CMakeFiles/generate.stamp`（并发重新生成竞争，非源码问题）；单独重试 Release build 于 6.8 s 内 exit 0 并构建全部目标（`build-release-retry.txt`）。之后未再并发配置/构建。

## 4. 独立验证层（新写，不复用实现者测试）

全部位于 `tests/runtime_foundations/t6/`；驱动 `run_independent.ps1` 用 fresh Release `jadeer.exe` + 候选镜像（`JADEER_STAGE1`）运行 `cases/*.jde`，逐个断言退出码 / 首行 stderr / stdout 精确文本 / 诊断码序列 / OK 计数。

### 4.1 语言夹具汇总：**183/183 PASS**（`evidence/independent-run.txt`，63 s）

| 类别 | 数量 | 断言方式 |
|---|---|---|
| positive（json_core 215 OK、json_limits 41、random_misc 38、proc_core 54、path_core 132、path_alias 9、fs_core 46、fs_junction 6、log_core 35、log_handles 5、log_bulk 3） | 11 例 / 584 条 OK | exit 0、`FAIL` 行 0、OK 精确计数、末行 `END`、stderr 空 |
| runtime-error（`*_rte_*.jde`，覆盖 JSON/PROC/PATH/FS/LOG/RAND） | 127 例 | exit 1、stderr 首行精确 `Uncaught Host<Class>: <builtin>: <code-name>`、stdout 精确（默认空；`log_rte_close_default` 断言 `1\n1\n`） |
| compile-negative（`*_neg_*.jde`） | 42 例 | `jadeer check --json` exit 4、`ok=false`、诊断码序列精确（`UnresolvedImportName`、`UnsupportedSemanticFeature(StdNamespace)`、`CallArity`、`CallArgType`、`CallArgumentType`、`UnknownKeywordArgument`、`InvalidTypeTest`） |
| special | 3 例 | `random_ind` 与独立 Python 参考逐行 diff；`log_default` stderr 两条记录格式 + 24 字符 UTC 时间戳相对验证时刻 ±300 s 窗口；`log_stdout` stdout 一条记录 + `END` |

覆盖对照（契约 §12）：
- **J**：J-01..J-25 的语言层正/负/边界（类型与访问器、同引用、构造、数字/大整数/浮点舍入/-0/下溢、代理对/转义/NUL/BOM、重复键首位置、键序、is_valid 等价、128/129 深度、环/DAG、pretty 1..8、64MiB 输出边界由 C 探针、不可序列化集合/非 String 键/NaN/Inf、any 推断/别名、限制 16MiB/10000 位/65536 token）。
- **P**：Windows 语言层 P-01/02/03/04/05/06/07/08/09（特殊 argv）/10/11/12/13/14/15/17/19/21 与 P-22 缺省/静态负例；P-16 孙进程、P-18 权限、P-20 C 层 stress 由实现者 `test_rtf_process.c`（fresh Release/Debug 过；ASan 见 Finding）。POSIX 信号/exec/argv/env（P-23 等）在 WSL `posix_extra` + C 测试验证（signal-self 15→143、9→137）。
- **PA**：`path_core`（Windows 全部 API + 表项/混合分隔符/UNC/盘符/大小写/不支持形态/relative/join/1MiB 词法）132 条；`path_posix`（POSIX 表）89 条在 WSL PASS；NUL/不支持形态 RTE 18 例。
- **F**：`fs_core`（temp_dir/temp_file/temp_directory 前缀/唯一/空/清理、walk DFS 字节序/隐藏点名字/深度 0/1/2/-1/256/空目录/list_dir 旧语义、copy_file 二进制/覆盖截断/同路径 no-op、copy_tree 新建/合并/覆盖/同路径/空目录、50 次 temp 循环、清理）；`fs_junction`（NTFS junction 不跟随、根 junction 跟随、copy_tree 跳过 junction、隐藏属性文件包含）；RTE 25 例（walk 缺失/根文件/深度 257/-2/空/NUL/4097 字节、copy 缺失/目录/已存在/目标目录/父缺失/空、copy_tree 包含自身/源文件/冲突/目标是文件/缺失/父缺失/类型冲突、prefix 空/斜杠/反斜杠/NUL/201 字节）。200001 条目、硬深度 257、ACL/只读/磁盘错误、符号链接等由实现者 C 测试覆盖（fresh Release/Debug PASS；ASan fs_ext PASS）。
- **L**：`log_core`（默认 logger=1/重复=1、首建句柄=2、五级别记录字节长度、阈值 warn/off/debug 立即生效、fields 与 `json.stringify` 同字节/嵌套/DAG/Unicode、空/ null fields 无后缀、module ""→`-`、空 message、含换行/NUL message 原样、过滤后坏 fields 不报错、append 保留旧内容、flush 可见）；`log_default`（默认 stderr/info 阈值 + set_level debug）、`log_stdout`、`log_handles`（63 次 create → 2..64，close 后新句柄 65 不复用）、`log_bulk`（10000 条 = 350000 字节）、RTE 25 例（非法级别大小写/`off` 发送、0/负/未知/已关闭句柄、close 幂等未知、create 坏 sink/path/空文件路径/父缺失/目录/非法 level、不可序列化 Set/循环、fields 深度 129、65 个存活上限、close(1) 后 default_logger 仍 1 且 info 报 bad-arg）。C 探针另测 log 在 GC stress 下 8 条记录字节数（41×8=328）。
- **R**：`random_ind` 33 行向量与**独立 Python 参考实现**（按契约 §7.1/§7.4 公式重写，非复制实现）逐行逐位一致：seed 0/1/42 的 next_u64×8、next_int(10)×8、next_float×5（binary64 小端位模式）、next_bool×16、choice×5、shuffle、next_int(7)×8、next_range(-3,4)×8、混合序列（消耗顺序）、seed -1/2^64-1/7/2^64+7 归约；`random_misc` 38 条（隐式首播、重置、回绕/huge seed 归约、bound=1/2^64/2^64-1、消耗一次、半开 range/负 lo/2^64 span、float∈[0,1) 500 次、bool 公平 smoke 1000 次、u64 值域、bool 最高位、choice 长度 1/同引用/混合类型/不改数组、shuffle 长度 0/1 不消耗、长度 2 消耗一次、原地/多集/确定性/别名、randomize 返回种子可复现）；RTE 7 例（bound 0/负/超 2^64、range 相等/逆序/超 span、choice 空）。C 探针另测错误不消耗状态（seed42 首值后 next_int(0)/choice(empty)/next_range(5,5) 报错后下一 next_u64 仍为第二个值）、两 JState 隔离、GC stress 下 8 个 u64 向量。

### 4.2 独立 C 探针（`tools/rtf_t6_probe.c`，只依赖公开 API + 表声明）— **86 PASS / 0 FAIL**

`evidence/probe-compile.txt`、`evidence/probe-run.txt`。覆盖 C-only / 静态断言：
- 表锚点：ABI=1、148/9/157、4 个新 caps 位、14 个 limits 值、48 行逐行 id/name/arity/variadic=false/caps、旧行 1/100 端点、9 个 Host 类端点。
- 注册表 GC：绑定 148 个 builtin，`j_gc_collect` 后句柄身份不变。
- JSON C-only：NaN/±Inf stringify（含 pretty，2 参）→ `HostUnserializable` 精确类/消息；kind(NaN)=float；非 String 键字典 kind=other / as_object bad-arg / stringify unserializable；as_int(1.0) bad-arg、as_array(null) bad-arg、as_float(1)=1.0、as_float 保留 -0.0 符号位、10^400 int→float `HostRange`；parse "-0.0"/"-1e-400" 得负零、1e400 range；自引用数组环、DAG `{"a":[1],"b":[1]}`；is_valid 与 parse 接受集等价语料（14 负例 + 9 正例）；parse 深度 128 ok/129 range、内存构造 129 层 stringify range；输入 16MiB 精确 ok、+1 range 且 is_valid=false；整数 10000 位 ok、10001 range；数字 token 65536 ok、65537 range；**stringify 输出 64MiB 精确 ok、+1 range**。
- random：错误不改状态与不消耗（见上）、两 JState 独立/重播不影响另一状态、GC stress 下 8 个 u64 向量（BigInt 期望值在 stress 前构造并成根）。
- log：GC stress 下 create/log.log×8/close，stdout sink 字节数 == 8×41。
- process（Windows）：10 次正常 run 后 `GetProcessHandleCount` 增长 ≤4；5 次 20ms 超时后增长 ≤4（tuple exit=-1/timed_out=true，elapsed<3s）；5 次 not-found 抛错后增长 ≤4；`run` 对 `ff` 输出抛 `HostInvalidUtf8: proc.run: invalid-utf8` 精确。

### 4.3 POSIX（WSL Ubuntu-26.04，gcc 15.2.0，Release，fresh）

- 定向构建 `jadeer jadeer-vm jadeer-jbc jadeer_rt rtf_proc_helper test_rtf_json test_rtf_process test_rtf_path test_rtf_fs_ext test_rtf_log test_rtf_random` → exit 0（`evidence/posix/build-posix-targeted.log`）。
- CTest：`test_rtf_json / process / path / log / random / fs_ext` **6/6 PASS**（`evidence/posix/ctest-posix-rtf.log`、`ctest-posix-fs-ext.log`；fs_ext 1.00 s、process 7.38 s）。
- POSIX 候选用 WSL `jadeer-vm` 从 tracked stage1 重建：1,399,284 B，SHA-256 与 Windows 候选相同（`evidence/posix/candidate-posix.log`）。
- POSIX 语言层（WSL，`posix/candidate.jbc`）：`path_posix` 89 OK、`posix_extra` 18 OK（proc argv 无 shell、退出码、stdin、run_bytes、超时、SIGTERM 143/SIGKILL 137、cwd/env；fs temp/walk 顺序/copy_file/copy_tree）、`json_core` 215、`json_limits` 41、`random_misc` 38、`log_core` 35、`log_handles` 5、`log_bulk` 3、`random_ind` 与参考 MATCH、`log_default`/`log_stdout` 记录格式与过滤 PASS（`evidence/posix/summary.txt` 及同名 .out/.err）。
- **限制**：POSIX 全目标 root 构建失败于未改动的旧测试 `tests/test_gc_auto.c`、`tests/test_gc_vm_integration.c`（gcc15 下 `setenv/unsetenv/popen/pclose` implicit declaration；t3 报告 §8.6 已记录同一既有限制），不是本批回归；POSIX 只做 Release 定向验证，未做 Debug/ASan POSIX。Windows 专属语义（盘符/UNC/junction/hidden/`.exe` 追加/PATH 大小写）在 Windows 验证；POSIX 表在 WSL 验证。

## 5. 静态 / 差异审查（`tools/static_audit.ps1` → `evidence/static-audit.txt`，**16 PASS / 0 FAIL**）

- 旧 100 行 host 表（含块内注释）与 `git show HEAD:runtime-native/src/host_builtins.c` **逐行相同**；当前共 148 行；附录 A 的 48 行由 C 探针逐行验证（id/name/arity/variadic/caps）。
- 公共头 `jadeer_rt.h` 的新增行只有 4 个 caps + 14 个 limits 宏（18 行）；无新增/删除 `JTag/JObjKind/JOp/JResult`/Host 类枚举行（diff + C 探针端点断言 + `J_HOST_ABI_VERSION==1`）。`runtime_internal.h`：`J_HOST_BUILTIN_COUNT 148u`、`J_HOST_CLASS_COUNT 9u`，JState 仅尾部追加 `rtf_log`、`rtf_rng_state[4]`、`rtf_rng_seeded`。
- `gc.c` 仅 5 行：`j_rt_free` 调 `rtf_log_state_release(s)`（完整 diff 见 `evidence/diff-gc.txt`），为契约 §6.3「JState 销毁时关闭仍打开的文件 sink」所需；t5 报告已列，但不在 §11.5 的显式文件清单内 → 见 Finding V-O2。
- 固定点：tracked stage1/2/3 = `225e678e…e301`（1,378,183 B）；`git diff build/selfhost` 空；`fixpoint.txt` 仍 `fixed_point: True`。无 tracked `.jbc` 改动（`git ls-files '*.jbc'` 仅三级固定点）。
- `git diff --name-only -- docs runtime/crates benchmark` 空；`git status --porcelain --untracked-files=no -- build/selfhost compiler/fixtures docs runtime/crates benchmark` 空。
- `compiler/src` 中无 `from std.json/process/path/log/random` 导入；新模块名只出现在 sema/lower/emitter 的表/映射分支与注释中（旧 seed 可编译已由 bootstrap 证明）。
- 已修改跟踪文件恰为 20 个（sema/lower/emitter、headers/host_builtins/gc.c/CMakeLists、锚点测试与 4 套件 CMake）；其余均为新文件（rtf_*.c/.h、test_rtf_*、fixtures/runtime_foundations/**、报告、契约）。验证者只新增 `tests/runtime_foundations/t6/**` 与 `build/t6-runtime-foundations/**`。

## 6. Findings

### V-F1 — BLOCKER（ASan 门禁；attempt 2: **RESOLVED**）：`test_rtf_log.c` 的 GC 根栈悬垂指针 → ASan stack-use-after-scope

- 位置：`runtime-native/tests/test_rtf_log.c:1520-1527`（`test_gc_stress` 内层块）。该块 `JValue arr = j_array_new(s); j_root_push(s, &arr); ...` 却在块结束前**没有** `j_root_restore`：这是整个 `test_gc_stress` 中唯一未配对的 `j_root_push`（逐行审计 lines 1498–1529 与 1649 的最终 restore 可得）。`arr` 出作用域后根栈仍指向其栈槽。
- 复现（确定性，standalone 亦可复现）：
  `build\t6-runtime-foundations\asan\test_rtf_log.exe` → exit 1。
  ASan 报告：`stack-use-after-scope`，`READ of size 16` 于 `gc_mark_roots`（`runtime-native/src/gc.c:521`，`*slot`）← `gc_collect_internal` ← `gc_alloc_object` ← `j_string_new` ← `j_host_class_at` ← `host_throw` ← `host_call` ← `host_thunk_132`（log.log）← `test_rtf_log.c:1592`（`throws_n` 的第一次 Host 错误路径，此时 stress 已开启，每次分配都触发 GC）。ASan 的 frame 对象清单列出 `'arr'`。
- 期望：ASan 根 CTest 全绿 / 无内存错误。实际：`test_rtf_log` 失败；Release/Debug 通过（未开启 ASan 的栈作用域检测 + 调度不同未暴露）。**这是测试代码缺陷，不是 `rtf_log`/GC 生产逻辑缺陷**（验证者的独立 C 探针在合法成根的 GC stress 下 log 8 条记录/字节数正确）。
- 证据：`evidence/ctest-asan.txt`（Tests #43 段）、`evidence/asan-repro-test_rtf_log.out`、`evidence/asan-repro-test_rtf_log.err`。
- 必需修复（t6 范围外，`runtime-native/tests/**` 禁改）：在 line 1522 前记录 `size_t inner = j_root_mark(s);`，块结束（1527）前 `j_root_restore(s, inner);`；或把 `arr` 提升到函数作用域并在最终 restore 一并管理。修复后重跑 ASan ctest（以及 t6 重验）。

### V-F2 — BLOCKER（ASan 门禁；attempt 2: **RESOLVED**）：ASan 构建把 `rtf_proc_helper` 也编成 ASan 程序，替换环境的用例子进程加载失败（0xC0000135）

- 位置：`runtime-native/tests/test_rtf_process.c:1147-1220` 的 `test_env`（`env={A,Z,EMPTY}`、`env={}`、`env` 不含 PATH）在 ASan 构建下，子进程 `rtf_proc_helper.exe` 自身由 `/fsanitize=address` 编译链接；当父传入被完全替换的环境（无 `PATH`）时，Windows 加载该 ASan helper 失败（需从 PATH 找 ASan 运行库 DLL）。`check_text_tuple(... want_code 0 ...)` 在 `test_rtf_process.c:328` 报 `CHECK failed`。
- 直接证明（`evidence/process-asan-helper-minenv.txt`）：用 `ProcessStartInfo.EnvironmentVariables.Clear(); add A=1` 运行 helper `dump-env`：
  - ASan helper（`build/.../asan/rtf_proc_helper.exe`）exit `-1073741515`（`0xC0000135` STATUS_DLL_NOT_FOUND），stdout/stderr 空；
  - Release helper 同环境 exit 0，stdout `count 1\n1 41 1 31\n`。
- 复现：`build\t6-runtime-foundations\asan\test_rtf_process.exe` → exit 1，前 7 组 OK、在 `test_env` 的 `CHECK failed ...:328`。Release/Debug ctest 该测试 PASS；独立语言 proc_core（含 env 替换/空值/PATH 裸名）PASS。
- 期望：ASan 根 CTest 全绿；实际仅此环境替换组在 ASan 下失败。**这是 ASan 构建配置/测试助手的工件，不是 `std.process` 语义缺陷。**
- 必需修复建议：ASan 配置下对 `rtf_proc_helper` 目标关闭 AddressSanitizer（例如 `target_compile_options(rtf_proc_helper PRIVATE /fsanitize=address-)` 并相应去除链接 sanitizer），或让 ASan helper 自包含运行库/保留必要系统路径；然后重跑 ASan ctest 与 t6。

### V-O1 — LOW（契约文本与既有语言语义不一致，非本批回归）

- 契约 §2.5「长度以字节计」/§8.1「`len` 对 String 按字节（既有）」与实测不符：既有 `len(String)` 返回 **Unicode 标量数**（`len("😀") == 1`），`len(utf8_bytes("😀")) == 4`。t1 的审计描述应作为 errata 更正；五项库实现无责（新库未改 `len`）。t6 的字节断言一律用 `std.text.utf8_bytes`。
- 证据：探针记录在报告正文（`json_core` 初跑发现并改为 utf8_bytes）；t3 报告 §8.10 也已提到同一事实。

### V-O2 — LOW（范围/errata）：`runtime-native/src/gc.c` 5 行超出 §11.5 的显式文件清单

- t5 在 `gc.c::j_rt_free` 加 `rtf_log_state_release(s)`（含 `#include "rtf_log.h"`）以满足 §6.3 JState 析构释放文件 sink。t5 报告已记录（文件清单行），但 §11.5 t5 范围未列 `gc.c`。无回归（Release/Debug/ASan 构建与全套件通过）；建议 t7/t8 在 errata 中确认这一必要例外。

### V-O3 — INFO（既有 POSIX 构建限制，非本批回归）

- WSL gcc15 下「构建全部目标」失败于未改动的 `runtime-native/tests/test_gc_auto.c`（`setenv/unsetenv/popen/pclose` implicit declaration）与 `test_gc_vm_integration.c`（`setenv/unsetenv`）。t3 报告 §8.6 已记录该既有 feature-macro 问题；本批新增 `rtf_*.c` 在 POSIX gcc15 下 0 warning、定向构建与 6 个 rtf C 测试全过。t6 未改这些旧测试。

## 7. 性能 / 内存观察（不设硬阈值）

- 独立语言 case wall-clock（Release jadeer，候选镜像；`evidence/performance.txt`）：json_core 0.49 s、json_limits 0.57 s（含 16 MiB 输入 parse + 16 MiB+1 is_valid + 10000 位整数 + 65536 token 等）、random_misc 0.26 s、proc_core 3.51 s（含 1 MiB 输出/输入、200 KiB 双向、超时、12 轮重复、Unicode 可执行路径）、path_core 0.26 s（含 1 MiB 路径）、fs_core 1.32 s（含 50 次 temp 循环与 copy_tree）、log_core 0.19 s、log_bulk 0.23 s（10000 条文件记录，350000 B）。
- 独立 harness 全部 183 项 62.6 s；C 探针 3.3 s（含 16 MiB JSON parse、64 MiB stringify 边界两次、handle 计数循环）。
- 根 CTest 354/381/408 s 中 `test_rtf_fs_ext` 约 270–280 s（200001 条目/256 层/8 万级 checks，Windows）；POSIX WSL 对应测试 1.0 s（其 fs_ext 条目规模可能较 Windows 小，实现者 C 测试条件化）。
- 无 OOM/挂起；独立 C 探针的进程 handle 计数在 10 次正常 + 5 次超时 + 5 次 not-found 后增长 ≤4。

## 8. 残余平台限制与未独立覆盖项

- POSIX 只在 WSL2 Release 做（定向 rtf 套件 + 12 组语言 case + 候选镜像同 SHA）；未做 POSIX Debug/ASan；POSIX root 全套件因旧测试 feature-macro 构建失败未跑（V-O3）。
- Windows 的符号链接（非 junction）、ACL/只读目录、磁盘满、max path/长路径、200001 条目与 256 层硬深度、walk 200k 上限等依赖实现者 fresh CTest（Release/Debug/ASan 中除 V-F1/V-F2 外全过）；t6 独立语言层覆盖了 junction（不跟随、根跟随、copy_tree 跳过）、hidden 属性文件、点名字、1 MiB 词法路径、4097 字节 fs 路径拒绝等。
- 进程 16 MiB 捕获“恰好成功”边界未在独立层单独构造（独立层只验了 16 MiB+1 → HostRange 与 1 MiB 大数据）；实现者 C 测试覆盖边界。
- log 字段 64 MiB 上限端到端未独立构造（实现者报告亦称未 e2e）；同一 JSON writer 的 64 MiB 精确成功/+1 range 已由独立 C 探针覆盖。
- log 时间戳的注入时钟健壮性（负/超大 unix_ms、年份夹取）依赖实现者 C 白盒测试；独立层验证了真实时间下 24 字符 UTC 格式与 ±300 s 窗口。
- `std.path` 的 `len` 字节/标量语义见 V-O1；未测 Windows `\\?\` 长路径重写（非目标）。
- 进程：Windows 无法注入 POSIX 信号场景（N/A）；POSIX 信号由 WSL 语言层与 C 测试验证。POSIX 全量 root 套件未跑（见上）。

## 9. 结论与建议

1. 五项库的契约语义与 t1 契约逐项一致（独立语言 183/183、C 探针 86/86、实现者 fresh Release/Debug CTest 44/44、4 独立套件 65/4/5/5、bootstrap 三级同字节、旧 fixtures/旧 std/ABI/固定点未变）。**没有发现五项库实现语义缺陷。**
2. t6 **不能标记 PASS**：ASan 根 CTest 42/44 两项失败（V-F1、V-F2）属于 t6 DoD 的「fresh Release/Debug/ASan + 根/4 独立套件全绿」「ASan 下 C 测试无内存错误」未满足，且是确定性可复现的 blocker finding。两者都在 `runtime-native/tests` 与 ASan 构建配置，t6 范围禁止修改。
3. 建议 captain 立即安排授权修复（t5 拥有者修 `test_rtf_log.c` 的 root mark/restore；t3 拥有者或 t8 构建方修 ASan 下 helper 的 sanitizer 配置），修复后重跑：
   - `cmake --build build\t6-runtime-foundations\asan --parallel 12`（重建后）→ `ctest --test-dir build\t6-runtime-foundations\asan --output-on-failure`，期望 44/44；
   - 重跑 `tests\runtime_foundations\t6\run_independent.ps1`（183/183）与 `tools\rtf_t6_probe.exe`（86/86）；
   - 更新本报告 §6（V-F1/V-F2 resolved）后再由 captain 复验。
4. 其余（V-O1 契约措辞、V-O2 gc.c 必要范围例外、V-O3 既有 POSIX 构建限制）建议在 t7/t8 errata 记录，不阻塞五项库语义验收。

## 10. 证据索引（均为本次运行产物）

- `evidence/environment.txt` — 环境
- `evidence/candidates.txt` — 候选/跟踪固定点 SHA 与大小
- `evidence/configure-{release,debug,asan}.txt`、`evidence/build-{release,release-retry,debug,asan}.txt`
- `evidence/ctest-{release,debug,asan}.txt`、`evidence/ctest-suite-*.txt`
- `evidence/bootstrap-stage{1,2,3}.txt`、`evidence/compiler-selfcheck.txt`
- `evidence/independent-run.txt`（**183/183 PASS**）及 `evidence/independent/*.out|.err|summary.txt|random-reference.txt`
- `evidence/probe-compile.txt`、`evidence/probe-run.txt`（**86 PASS / 0 FAIL**）
- `evidence/static-audit.txt`（**16/16 PASS**）、`evidence/git-status.txt`、`evidence/git-diff-stat.txt`、`evidence/diff-gc.txt`、`evidence/diff-public-header.txt`
- `evidence/asan-repro-test_rtf_{log,process}.{out,err}`、`evidence/process-asan-helper-minenv.txt`
- `evidence/fixture-*.txt`（旧/新 fixture 脚本结果）
- `evidence/posix/`（WSL：build/ctest/candidate 日志 + 语言 case 输出 + `summary.txt`）
- `evidence/performance.txt`
- 测试资产：`tests/runtime_foundations/t6/cases/*.jde`（185 个）、`run_independent.ps1`、`tools/rtf_t6_probe.c`、`tools/t6_env_helper.c`、`tools/static_audit.ps1`、`reference/random_ref.py`、`evidence/INDEX.md`
- `tests/runtime_foundations/t6/**` 目前被根 `.gitignore` 的 `/tests/*` 忽略；按契约 t8 需加例外纳入跟踪（t6 不改 `.gitignore`）。

---

## 11. Attempt 2 复验记录（FINAL — PASS）

- 触发：attempt 1 的 status=failed（两项 ASan blocker V-F1/V-F2）。随后 t9 repair（process-dev）在 `runtime-native/tests/**` 与 `runtime-native/CMakeLists.txt` 修复：①`test_rtf_log.c`（V-F1 的 `inner = j_root_mark(s)` / `j_root_restore(s, inner)`，另对 7 个同型块补 mark/restore）、`test_rtf_json.c`（19 个块，38 处 `rtf_root_mark_*`）、`test_rtf_process.c`（2 个块）——只补根栈配对，不改 CHECK/语义；②把 `rtf_proc_helper` 目标移到新子目录 `runtime-native/tests/rtf_proc_helper_target/CMakeLists.txt`，在该作用域剥掉 `fsanitize=address` flags，使其为普通子进程；其余目标保持完整 ASan 插桩。repair 报告：`runtime-native/tests/T9_ASAN_REPAIR_REPORT.md`。
- 验证者未改 t6 的断言/脚本/C 探针源码；只在**全新目录** `build/t6-runtime-foundations/attempt2/**` 重新配置、构建、运行全部门禁，新证据写入 `tests/runtime_foundations/t6/evidence/attempt2/`（attempt 1 证据保留在 `evidence/` 顶层，未覆盖）。

### 11.1 Attempt 2 门禁结果（全部 fresh out-of-tree）

| 门禁 | 结果 | 用时 | 证据（均在 `evidence/attempt2/`） |
|---|---|---|---|
| fresh Release 配置+全目标构建（VS 17 2022 x64；49 个 exe） | **PASS** | 配置 ~30 s；build 首跑 parallel 16 命中 MSBuild `ZERO_CHECK` 的 `generate.stamp` 恢复竞态（与 attempt 1 同类的既有生成器瞬态），重试 `--parallel 8` exit 0 | `configure-release.txt`, `build-release.txt` |
| fresh Debug 配置+全目标构建（49 exe） | **PASS** | 56.2 s | `configure-debug.txt`, `build-debug.txt` |
| fresh ASan（Ninja Debug，`/fsanitize=address`，`/machine:x64`）全目标构建 | **PASS** | 68.6 s（124/124 targets） | `configure-asan.txt`, `build-asan.txt` |
| **Release 根 CTest** | **PASS 44/44** | 335.96 s | `ctest-release.txt` |
| **Debug 根 CTest** | **PASS 44/44** | 387.86 s | `ctest-debug.txt` |
| **ASan 根 CTest** | **PASS 44/44** | 428.58 s；`test_rtf_log` 0.64 s、`test_rtf_process` 9.32 s；日志中 `ERROR: AddressSanitizer` / `SUMMARY: AddressSanitizer` 计数 **0** | `ctest-asan.txt` |
| ASan standalone `test_rtf_log.exe` | **exit 0**，`rtf_log: all groups OK (200 checks)`，`gc stress records (1000): OK` | — | `asan-standalone-test_rtf_log.{out,err}` |
| ASan standalone `test_rtf_process.exe`（`RTF_PROC_HELPER=attempt2\asan\rtf_proc_helper.exe`） | **exit 0**，`rtf_process: PASS (121 checks)` | — | `asan-standalone-test_rtf_process.{out,err}` |
| 4 个独立套件（fresh attempt2 目录） | **PASS 65/65、4/4、5/5、5/5** | 319.0 / 308.4 / 21.5 / 23.7 s | `ctest-suite-*.txt` |
| Bootstrap（attempt2 Release jadeer-vm，tracked 225e… → stage1 → stage2 → stage3） | **PASS**：三级 1,399,284 B，SHA-256 `513a739da9e6dc3c861e75cd10d3f0f44004f07d1932f3f00cd24cf66fa57479`，各 validate 0 | 47.2 / 43.5 / 43.1 s | `bootstrap-stage{1,2,3}.txt` |
| `jadeer.exe check compiler\src\main.jde --sema-root compiler\src`（attempt2 Release，tracked seed） | **exit 0**，`check ok` | 46.6 s | `compiler-selfcheck.txt` |
| 独立语言 harness（attempt2 jadeer + attempt2 candidate） | **TOTAL 183 PASS 183 FAIL 0** | 114.4 s（含并发构建争用） | `independent-run.txt`, `independent/**` |
| 独立 C 探针（重新编译链接 attempt2 Release `jadeer_rt.lib`） | **T6_PROBE PASS 86 FAIL 0** | — | `probe-compile.txt`, `probe-run.txt` |
| 静态 / 差异审计 | **PASS 16 FAIL 0**（旧 100 行逐行同 HEAD；148/9/157；ABI 1；tracked 225e… 未变；docs/crates/benchmark/*.jbc 无 diff） | — | `static-audit.txt` |
| 旧 fixture 脚本 + 新 fixture 脚本（attempt2 candidate） | **全 PASS**：std_t6 30；json 20、process 19、path_fs 20、log 22、random 15；collections/range/str_methods 全 PASS | — | `fixture-*.txt` |
| POSIX WSL（最终树重建定向 targets；rtf C tests） | **PASS 6/6**（json 0.29 / process 7.39 / path 0.02 / log 0.02 / random 0.02 / fs_ext 1.06 s；0 error） | — | `posix/ctest-posix-rtf.log`, `posix/ctest-posix-fs-ext.log`, `posix/build-posix-targeted-attempt2.log` |
| POSIX WSL 语言层（最终树） | 全部 PASS：json_core 215、json_limits 41、random_misc 38、log_core 35、log_handles 5、log_bulk 3、path_posix 89、posix_extra 18、random_ind MATCH、log 记录格式/过滤 PASS | — | `posix/summary.txt` + `posix/*.out|.err` |
| 候选 SHA 不变 | attempt2 三级 = POSIX `candidate.jbc` = attempt1 候选 = `513a739d…a57479`（1,399,284 B）；tracked stage1/2/3 仍 225e…e301（1,378,183 B） | — | — |

### 11.2 V-F1 / V-F2 复验结论（RESOLVED）

- **V-F1 RESOLVED**：`test_rtf_log.c::test_gc_stress` 的内层 `arr` 块现在为 `size_t inner = j_root_mark(s); j_root_push(s, &arr); ... dict_put(...); j_root_restore(s, inner);`；全树扫描 28 个同型块均补 mark/restore（`test_rtf_log.c` 14 处 `rtf_root_mark_adds` + 1 个 inner，`test_rtf_json.c` 38、`test_rtf_process.c` 4）。attempt 1 可直接复现的 ASan 命令现在 exit 0、200 checks 全过；ASan ctest 44/44，无 ASan 报告。
- **V-F2 RESOLVED**：attempt2 ASan 的 `rtf_proc_helper.exe` 由 `rtf_proc_helper_target` 作用域构建，`dumpbin /dependents` 仅有 `SHELL32.dll / KERNEL32.dll / VCRUNTIME140D.dll / ucrtbased.dll`（**无 clang_rt.asan***；helper 69,120 B）；最小环境 `env={A:1}` 下 `dump-env` 现 exit 0 输出 `count 1 / 1 41 1 31`（attempt 1 的 ASan helper 为 `-1073741515`）；ASan `test_rtf_process.exe` standalone / ctest 均 PASS（121 checks）。证据：`helper-dependents-asan.txt`、`helper-minenv-after-fix.txt`。
- V-O1（len 语义 errata）、V-O2（gc.c 5 行必要范围例外）、V-O3（既有 POSIX 构建限制）均已由 t9 repair 明确不改，维持 attempt 1 的低优先级记录，交 t7/t8 errata；不影响本批语义或本次 PASS。
- 残余限制与 attempt 1 §8 相同：POSIX 仅 WSL2 Release 定向验证（候选同 SHA；未做 POSIX Debug/ASan）；Windows 专属语义/junction 在 Windows 独立覆盖，其余大边界/ACL/符号链接等依赖 fresh CTest（Release/Debug/ASan 全部 44/44）；`tests/runtime_foundations/t6/**` 仍待 t8 加入 `.gitignore` 例外。无新增已知问题。

### 11.3 Attempt 2 conclusion

**PASS。** 所有 t6 acceptance 满足：五项库独立验证全过且与契约一致（无未关闭 FAIL）；旧 std/旧 .jbc/旧 fixtures/CLI/诊断/ABI/bootstrap 无回归、固定点 225e… 未变、报告含环境/候选/日志/残余限制；PASS/FAIL 报告 + 原始证据已输出，验证者未改生产源码（只新增 `tests/runtime_foundations/t6/**` 与 `build/t6-runtime-foundations/**`）。
