# Runtime Foundations t3 — `std.process` 实现报告

> 任务：t3「实现：std.process（argv run/capture、cwd/env/stdin、超时/取消、错误）」
> 执行：process-dev（attempt 1）
> 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` §4 / 附录 A 113–114 / 附录 B / §12.3 P 组 / §9 / §10
> 基线提交：`33b8407`（工作区另含 t1 契约与 t2 的 std.json 改动）
> 日期：2026-12-25

## 1. 范围与修改文件（全部 in-scope；append-only）

完成后：**114 builtins / 9 classes / 123 registry slots**，`J_HOST_ABI_VERSION == 1`，无新
`JTag`/`JObjKind`/`JOp`/`JResult`/Host 异常类/`.jbc` 版本/记录。旧 100 行 host 描述符逐字段未改
（`git diff` 中 `j_host_core_table` 仅有新增行）。旧 32 个 std 函数、旧 fixtures、旧 `.jbc`、
`build/selfhost/**`（stage1 SHA-256 仍为 `225e678e…c215e301`）、`docs/`、`runtime/crates/`、
`benchmark/` 均未改。

| 文件 | 改动 |
|---|---|
| `runtime-native/src/rtf_process.c`（**新增**，约 2100 行） | 平台层：参数校验、argv/cwd/env/stdin/timeout、程序解析与 PATH、Windows `CreateProcessW` + 句柄列表 + 三工作线程 + `WaitForMultipleObjects` 截止时间；POSIX `pipe/fork/execve` + exec-error 管道 + 非阻塞 `poll` + `waitpid` + `SIGKILL` 回收 + 有界宽限排空 + 临时 `SIGPIPE` 忽略 |
| `runtime-native/src/rtf_process.h`（**新增**） | 内部接口 `RtfProcResult` / `rtf_proc_run` / `rtf_proc_free_result` |
| `runtime-native/include/jadeer_rt.h` | 末尾追加 6 个 `J_PROC_*` limits（值见 §4）；旧宏逐字未动 |
| `runtime-native/src/host_builtins.c` | 追加 `HB_PROC_RUN(113)`/`HB_PROC_RUN_BYTES(114)` 枚举；`j_host_core_table[114]` 追加两行；`host_dispatch` 追加两个 case；`host_proc_text_tuple`/`host_proc_bytes_tuple` 结果构造；thunk 112/113 与 `host_thunk_table[114]`；`#include "rtf_process.h"` |
| `runtime-native/src/host_builtins.h` | `j_host_core_table[114]` 声明与注释（追加 113..114） |
| `runtime-native/src/runtime_internal.h` | `J_HOST_BUILTIN_COUNT 112u → 114u`、注释追加两行（JState 无新字段：process 无持久状态） |
| `runtime-native/CMakeLists.txt` | 库源码追加 `src/rtf_process.c`；新增 `rtf_proc_helper` 目标（Windows 链接 `shell32` 仅测试 helper 用 `CommandLineToArgvW`）与 `test_rtf_process`（依赖 helper，CTest 设 `RTF_PROC_HELPER` 环境变量） |
| `runtime-native/tests/independent/CMakeLists.txt`、`tests/host-builtins-independent/CMakeLists.txt`、`tests/jbc-tool-independent/CMakeLists.txt`、`tests/vm-runner-independent/CMakeLists.txt` | 各自源列表追加 `../../src/rtf_process.c`（4 个独立套件全部同步） |
| `compiler/src/sema/sema.jde` | `standard_module_function_type` 追加 `"std.process"` 分支（run/run_bytes 完整签名、required=1、元组返回）；`is_standard_signature_module` 追加 `"std.process"` |
| `compiler/src/hir/lower.jde` | `collect_std_imports` 白名单 + run/run_bytes；`std_full_param_count`（5）、`std_default_literal`（1..3→`null`，4→`0`）；`builtin_name`/`type_name` 映射（`Tuple[int, bool, String, String]` / `Tuple[int, bool, Array[int], Array[int]]`） |
| `compiler/src/bytecode/emitter.jde` | `host_builtin_arity` 对 `proc.run`/`proc.run_bytes` 返回 5 |
| `runtime-native/tests/test_rtf_process.c`（**新增**，约 2350 行） | C 白盒/端到端测试（121 checks，见 §6） |
| `runtime-native/tests/rtf_proc_helper.c`（**新增**，约 540 行） | 自带 helper 子进程（模式见 §5；Windows 用 `CommandLineToArgvW`/`GetEnvironmentVariableW` 取得 UTF-16→UTF-8 的 argv/env，避免 MSVC CRT 的 ACP 转换干扰） |
| `compiler/fixtures/runtime_foundations/check_process.ps1`（**新增**） | 语言夹具驱动（`-Stage1`/`-Jadeer`/`-Helper`；临时目录自清理；19 checks） |
| `compiler/fixtures/runtime_foundations/process/*.jde`（**新增** 19 个） | 8 正例 + 7 运行期错误 + 4 编译期负例 |
| `runtime-native/RUNTIME_FOUNDATIONS_PROCESS_REPORT.md` | 本报告 |
| 锚点测试（仅计数/名册/新行）：`tests/test_host_builtins.c`、`tests/test_collection_methods.c`、`tests/test_signal.c`、`tests/test_rtf_json.c`、`tests/host-builtins-independent/test_hbi_gc.c`、`tests/independent/rnj_check.h`、`tests/independent/test_rnj_gc.c`、`tests/independent/test_rnj_registry.c` | 112→114 / 121→123；`k_builtin_*`、`want[]`、`names[]`、`handles[]` 追加 `proc.run`/`proc.run_bytes`（旧行原样） |

**out-of-scope 零改动**：`docs/`（仅 t1 契约 untracked 原样）、`runtime/crates/`、`build/selfhost/`、
`benchmark/`、旧 fixtures、旧 `.jbc`。`git diff --stat` 中无 docs/build 路径。

## 2. API / 签名对照（附录 B，ids 113..114）

| id | builtin | 导出 | 形参（完整） | required | 尾部缺省 | lower `type_name` |
|---|---|---|---|---|---|---|
| 113 | `proc.run` | `std.process.run` | `argv: Array[String], cwd: String?, env: Dictionary[String, String]?, stdin: String?, timeout_ms: int` | 1 | `null, null, null, 0` | `Tuple[int, bool, String, String]` |
| 114 | `proc.run_bytes` | `std.process.run_bytes` | `argv: Array[String], cwd: String?, env: Dictionary[String, String]?, stdin: Array[int]?, timeout_ms: int` | 1 | `null, null, null, 0` | `Tuple[int, bool, Array[int], Array[int]]` |

- 全部 positional-only；关键字实参走既有 `UnknownKeywordArgument`（夹具覆盖）。
- 别名导入可用（`proc_pos_alias.jde`）；`from std.process import *` / 未知名 / `import std.process` 走既有诊断（夹具覆盖）。
- 静态/推断类型两种写法都被夹具覆盖（显式 `Tuple[…]` 标注 + `var r = run(argv)`）。
- 只有 `run`/`run_bytes` 两个导出；无 spawn/Process/cancel/which/shell（C 测试 spot-check；报告 §9）。

## 3. 平台层要点（对照 §4 逐条）

- **校验先于副作用**（`proc_build_req`）：argv（非空、`argv[0]` 非空、无 NUL、≤4096 个、总字节 ≤1 MiB）；
  cwd（非空/无 NUL；来源类型）；env（键非空/无 `=`/无 NUL、值无 NUL、总字节 ≤1 MiB；**Windows 额外**按 ASCII 大小写折叠排序后相邻判重 → `bad-arg`）；
  stdin（run: String/null ≤16 MiB；run_bytes: 扫描每个元素，非整数 tag → `bad-arg`，越界/不可转 int64 → `range`，然后元素数 ≤16 MiB）；
  timeout（int family，0..2147483647，越界/负 → `range`）。全部通过后才做 cwd/PATH 的 OS 探测与进程创建。
- **可执行解析与 PATH**（§4.4）：完全自实现，不经 shell/`execvp`/`PATHEXT`/App Paths。
  - Windows：路径形态判定（分隔符 / 盘符绝对）；`C:foo`、`\\?\…`、`\\.\…` → `bad-arg`；
    路径形态解析为绝对路径后先精确名、末分量无 `.` 时再 `+.exe`；目录 → `io`；**`.bat`/`.cmd`/`.ps1` 显式拒绝 → `io`**（见 §8 偏差说明）；
    裸名只用子进程 env 的 `PATH`（ASCII 大小写不敏感查找、`;` 切分、空条目跳过、成对引号剥离、相对条目相对有效 cwd 解析、目录跳过）。
  - POSIX：路径形态（含 `/`）或裸名；裸名只用子进程 env 的 `PATH`（精确 `PATH`、`:` 切分、空条目=有效 cwd、目录跳过、相对条目相对有效 cwd）；`stat` 预检 + exec-error 管道兜底（`ENOENT/ENOTDIR`→not-found，其它→io）。
- **Windows 命令行**：逐 UTF-16 单元实现 §4.4 冻结引用算法（每实参恒加引号、`\"` 前的反斜杠 2n+1、实参尾反斜杠 2n），`lpCommandLine` 首 token 为原始 `argv[0]` 文本，`lpApplicationName` 为解析后的绝对路径；总长（含空格与终止 NUL）>32767 → `range`。
- **Windows 进程**：`CreateProcessW`，`bInheritHandles=TRUE` + `STARTUPINFOEXW`/`PROC_THREAD_ATTRIBUTE_HANDLE_LIST` 仅含 3 个子端管道句柄（父端 `SetHandleInformation(...,0)` 不可继承）；`CREATE_UNICODE_ENVIRONMENT`；`lpEnvironment` 为按不区分大小写排序、`NAME=VALUE\0…\0\0` 的 UTF-16 块（空 env = 两个 NUL；块 >32767 单元 → range）；`lpCurrentDirectory` = 解析后的绝对 cwd（null 时 NULL=继承）；**选 `CREATE_NO_WINDOW`**（不弹控制台；契约允许并记录于此）。
- **Windows I/O**：3 个管道 + 3 个工作线程（stdin 写线程；stdout/stderr 各一读线程，同步 `ReadFile` 64 KiB 块，动态缓冲按上限边读边计数）；主线程 `WaitForMultipleObjects({hProcess, overflowEvent, errorEvent})` + `GetTickCount64` 单调 deadline。超时/超限/IO 错误：`TerminateProcess(hProcess,1)` → 有界 `WaitForSingleObject` → 给读线程 200 ms 宽限排空已到达数据 → `CancelSynchronousIo` → 有界 join；正常退出（deadline 前观察到）→ 等两个读线程 EOF（可等孙进程，§4.12/P-16 文档语义），再限时 join 写线程（忽略 EPIPE）。`GetExitCodeProcess` 的 DWORD 按无符号 32 位存为 int64（0..4294967295）。
- **POSIX 进程**：`pipe()`×4（3 stdio + exec-error 管道，父端/错误管道 `FD_CLOEXEC`）；`fork`；子进程 `SIGPIPE` 复位 `SIG_DFL`、`chdir`（失败写 errno 管）、`dup2` 0/1/2、关闭所有 ≥3 fd（除 errw）、`execve(解析路径, argv, envp)`（不用 `execvp`）；exec 失败写 errno 后 `_exit(127)`，父进程读到 errno → `ENOENT/ENOTDIR`→not-found，其它→io（绝不把 exec 失败当 127 退出码）。父进程非阻塞父端；`poll` + `CLOCK_MONOTONIC` deadline；
  `waitpid(WNOHANG)` 观察退出（当没有可 poll 的 I/O fd 时 poll timeout 取 `min(deadline, 20 ms)` 分片；poll 是 OS 等待原语，不是 sleep 轮询）；`EINTR` 重试；`EPIPE` 容忍；**调用期间临时 `SIG_IGN` SIGPIPE，所有返回路径 `sigaction` 恢复原处置**。超时：`kill(pid,SIGKILL)`→`waitpid` 回收→200 ms 有界 poll 宽限排空→关 fd；退出码 `WIFEXITED`→`WEXITSTATUS`，`WIFSIGNALED`→`128+WTERMSIG`。
- **捕获上限**：每流独立 16 MiB；读线程/读循环在追加前检查 `n > cap - len`，超限即置标志并停止读该流 → 主循环杀直接子进程、回收、关闭 → `HostRange`；恰好 16 MiB 允许；`*out` 不写、部分结果丢弃。
- **文本解码**：`proc.run` 在子进程回收/管道关闭后对两个完整缓冲做严格 RFC 3629 校验（复用 `host_utf8_valid`：拒绝过长/代理/越界/截断）；任一非法（含退出码 0、含超时部分）→ `HostInvalidUtf8`。`run_bytes` 不校验。NUL/CRLF 原样。
- **结果构造**（`host_builtins.c`）：`j_string_new`×2 / `j_array_new`+逐字节 `j_value_int`、`j_tuple_new`；容器创建后立即 `j_root_push`；`rtf_proc_free_result` 释放 C 缓冲（成功/失败路径均释放）。`run_bytes` 返回全新数组（元素为 0..255 的 int）。
- **GC 纪律**：process 层不分配 GC 对象、不调用 `j_gc_collect`/`j_vm_run`/`j_task_*`；入参指针只在回调期内使用（`args` 全程成根）；无 static 可变状态（Windows 线程参数全在栈上、每个调用独立）。
- **错误映射**：全部经既有 `host_throw`；消息精确 `<builtin>: <code-name>`（`proc.run: bad-arg/range/not-found/io/invalid-utf8`、`proc.run_bytes: …`），不含 argv/cwd/env/输出。
- **清理**：Windows 每个返回路径关闭管道/进程/线程/事件句柄与属性列表；POSIX 每个返回路径 close 全部 fd、回收直接子进程、恢复 SIGPIPE；测试实测 100 轮成功/失败/超时后句柄 75→75（Windows）/fd 5→5（Linux）。

## 4. 限制常量（追加到 `include/jadeer_rt.h`，值冻结）

`J_PROC_MAX_ARGS=4096`、`J_PROC_MAX_ARGV_BYTES=(size_t)1<<20`、`J_PROC_MAX_ENV_BYTES=(size_t)1<<20`、
`J_PROC_MAX_STDIN_BYTES=(size_t)1<<24`、`J_PROC_MAX_CAPTURE_BYTES=(size_t)1<<24`、`J_PROC_TIMEOUT_MAX_MS=2147483647`。
`test_rtf_process.c` 顶部对 6 个值与 `J_HOST_*` 计数/caps 做了 `_Static_assert`。

## 5. helper 目标与模式（t4+ / t6 可复用）

CMake 目标：`rtf_proc_helper` → 构建目录下 `rtf_proc_helper.exe`（Windows）/ `rtf_proc_helper`（POSIX）。
语言夹具由 `check_process.ps1` 通过环境变量传入（`JADEER_RTF_PROC_HELPER` 绝对路径，
`…_DIR`、`…_BASE`、`JADEER_RTF_PROC_SUBDIR`；C 测试用 CTest 的 `RTF_PROC_HELPER`）。
模式（argv[1]）：`echo-argv`（`argc=N` + 每项 `<i> <bytelen> <hex>`，含 argv[0]）、`env NAME`（`ENV <len> <hex>` / `MISSING`）、`dump-env`（`count N` + 按字节排序的 `klen hexkey vlen hexvalue`）、`cwd`、`echo-stdin`、`sleep MS`、`out N`、`err N`、`out-err N M`（4 KiB 交替）、`write-then-echo N M`、`exit CODE`、`emit-bytes HEX`、`emit-bytes-err HEX`、`emit-bytes-then-sleep HEX MS`、`out-then-sleep MS N`、`close-stdin-early MS`、`ignore-stdin-sleep MS`、`signal-self SIG`、`spawn-grandchild MS`、`spawn-grandchild-sleep MS GMS`。全部二进制安全（Windows `_setmode`）。

## 6. 测试与门禁结果（原始摘要）

环境：Windows x64（VS 2022 17.14 / MSVC 14.44 / CMake 4.2.3 / Ninja，VS Developer 环境；仓库 shell 的 PATH 无
cmake，用 `vcvars64.bat` + VS 自带 cmake）。WSL Ubuntu-26.04 / gcc 15.2 / CMake 4.2.3（POSIX 分支实跑）。

| 命令 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | exit 0；新增/修改文件 0 warning（既有 `test_jbc_tool.c`/`test_host_builtins.c` 旧警告除外） |
| `runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | exit 0，`jadeer: check ok: compiler\src\main.jde` |
| `cmake --build runtime-native\out\build\x64-Release` + `ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure` | **40/40 passed**（含新 `test_rtf_process` 6.6 s；旧 39 个全绿） |
| 4 个独立套件（x64-Debug-independent / host-builtins-independent / jbc-tool-independent / vm-runner-independent；重新构建 + `ctest -C Debug`） | **65 / 4 / 5 / 5 passed**（100%） |
| 候选镜像：`jadeer-vm.exe build\selfhost\stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- compiler\src\main.jde --emit-jbc <tmp>\candidate.jbc --sema-root compiler\src` | exit 0；`jadeer-jbc validate` exit 0；体积 **1,387,387 B**；SHA-256 **`c55288659237b8d8c8220aa853b0d26b0d03c742bab299926add4117b8536417`**（旧 seed 225E… 未动） |
| `check_process.ps1 -Stage1 <candidate.jbc> -Jadeer <jadeer.exe>` | **PASS (19 checks)**：8 正例 + 7 运行期错误 + 4 编译期负例 |
| `check_json.ps1 -Stage1 <candidate.jbc>`（t2 回归） | **PASS (20 checks)** |
| 直接运行 `test_rtf_process.exe`（Windows，`RTF_PROC_HELPER` 指向 helper） | `rtf_process: PASS (121 checks)` |
| WSL：`cmake -S runtime-native -B runtime-native/out/build/posix-t3 -DCMAKE_BUILD_TYPE=Release`（ignored 目录）；构建 `test_rtf_process rtf_proc_helper test_rtf_json test_host_builtins test_signal test_collection_methods jadeer-jbc jadeer-vm` | 成功（`rtf_process.c` 无 warning） |
| WSL：`ctest -R 'test_rtf_process\|test_rtf_json\|test_host_builtins\|test_signal\|test_collection_methods'` | **5/5 passed**（POSIX 分支真跑；`test_rtf_process` 7.8 s） |
| tracked stage1 SHA-256 | 仍 `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`；`git diff build/selfhost` 0 行 |

**C 测试分组（`test_rtf_process.c`，Windows 121 checks / Linux 118 checks）**：registry anchors（113/114 行、
114/9/123、ABI 1、caps/limits 静态断言、无 spawn/cancel/which/shell 导出）；`echo-argv` 字节精确（plain 5 项 +
hard 15 项：空格/tab/换行/双引号/多反斜杠/空串/`C:\Program Files\x`/CJK/emoji/shell 元字符/括号分号星号问号/前后空格；
另 7 项反斜杠-引号边界，argv[0] 文本逐字节保留）；退出码 0/1/7/42/255；stdin 文本（NUL/CJK/emoji/CRLF、null、空串）；
`run_bytes`（stdin 0..255 回显、任意二进制 stdout/stderr、入参未改）；`run` 严格 UTF-8（NUL/CRLF 合法；截断 `e4b8`、
`ff`、过长 `c0af`、代理 `eda080` 非法；stderr 非法且 exit 0 仍报错；超时部分 `e4b8` 也报 invalid-utf8；`run_bytes` 不校验）；
cwd（绝对/相对（切父 cwd 后 `sub`）/null 继承/不存在 not-found/文件 bad-arg/空串与内嵌 NUL bad-arg/父 cwd 不变）；
env（精确字典 dump-env 字节级、`env NAME` 值、`{}` 为空环境、null 继承父变量、非法键值、Windows 大小写重复键
bad-arg 而 POSIX 合法且两个变量独立、>1 MiB range）；PATH/解析（裸名经子 PATH 含无扩展名 `.exe` 探测与带 `.exe`；
Windows 引号包裹 PATH 条目；PATH 未设/空/无候选 → not-found；绝对路径；相对路径形态按有效 cwd；目录 → io；
Windows `C:foo`/`\\?\…`/`\\.\…` → bad-arg、`.cmd` → io、无扩展名探测复制 exe；POSIX 非可执行文件/可执行非格式 → io、
空 PATH 条目= cwd、`.` 相对条目；缺失路径形态 → not-found）；超时（sleep 5000 + 150 ms → `-1,true` 且 <3 s；0=不限时；
1 ms 合法；快退出大 deadline 不误报；最大合法值；-1/2147483648/-2147483648 → range；部分输出 `xxx` 保留）；
大输出（8 MiB+8 MiB 交替、16 MiB+16 MiB 恰边界、16 MiB+1 任一流 → `proc.run: range`、run_bytes 同 → `proc.run_bytes: range`、
写 8 MiB out+8 MiB err 同时读 8 MiB stdin 且回显 → stdout 16 MiB 无死锁、stdin 16 MiB 回显、16 MiB+1 → range；
早关 stdin（4 MiB 写）不报错）；孙进程（`spawn-grandchild-sleep`：直接子进程超时被杀后有界返回 <3 s、`-1,true`；
`spawn-grandchild 400` 正常路径等到孙进程关管道 EOF 后返回 0）；参数/限制错误；100 轮成功/not-found/超时/invalid-utf8
循环（Windows 句柄 75→75、Linux fd 5→5；父 cwd/env 不变）；GC stress（auto GC + `j_gc_set_stress(true)`，3 轮：
text 成功 / run_bytes 成功 / not-found / invalid-utf8 / 超时 / range）；两个 JState 隔离。

## 7. 锚点计数

- `J_HOST_BUILTIN_COUNT = 114u`、`J_HOST_CLASS_COUNT = 9u`、`J_HOST_REGISTRY_SLOTS = 123u`、
  `j_host_core_table[114]`、`host_thunk_table[114]`。
- 表追加 `{"proc.run", 113u, 5u, false, J_HOST_CAP_PROC}`、`{"proc.run_bytes", 114u, 5u, false, J_HOST_CAP_PROC}`。
- 锚点测试更新到 114/123 并在 `names/want/handles/k_builtin_*` 追加两行（旧行未动）；`test_rtf_json.c` 的
  registry 名册扩到 14（12 json + 2 proc），其原 112/121 断言改为 114/123（t2 计数锚点的 t3 维护，非行为改动）。
- no new JTag/JObjKind/JOp/JResult/Host class（`_Static_assert(JV_RANGE==15 && OBJ_RANGE==17)`、`JO_BIND_METHOD==0x4E`）。

## 8. 与契约的偏差 / 决定 / 疑点（报备 captain，供 t7/errata 参考）

1. **`.bat`/`.cmd`/`.ps1` 显式拒绝（实现决定，契约 §4.4 预期 `CreateProcessW` 会失败）**：实测 Windows
   `CreateProcessW` 对 `.cmd`/`.bat` 会自动经 `cmd.exe` 启动（并非失败）。为满足契约「不执行 .bat/.cmd/.ps1、不经 shell」
   的强制安全要求，在解析选出程序后、创建进程前按 ASCII 大小写不敏感扩展名检查，命中即 `HostIO`（不启动任何进程）。
   这比契约字面（“CreateProcessW 失败 → HostIO”）更严格地实现同一承诺；建议 architect 在 errata 记录。
2. **CREATE_NO_WINDOW**：按 §4.10 允许项选择并在本报告记录（不弹控制台窗口）。
3. **POSIX 截止时间观察退出**：无 I/O fd 可 poll 时以 `min(deadline, 20 ms)` 的 poll 分片再 `waitpid(WNOHANG)`
   （poll 的 timeout 即 OS 等待原语；CLOCK_MONOTONIC 计算 deadline；未用 sleep 轮询）。一旦在 deadline 前观察到
   直接子进程退出，即进入正常路径、等待两读端 EOF（允许等孙进程，§4.12/P-16）；deadline 在“观察到退出”之前到点才
   走超时 kill。与 §4.6 时间线（“包含排空管道的时间”）在“子进程已退出但孙进程持管道”边角存在两种读法，本实现
   取 §4.6“以观察到终止为先”+ §4.12/P-16 的读法，特此记录。
4. **Windows 空环境块**：`env={}` 用两个 NUL（`\0\0`）而非单个 NUL（OS 块格式要求双 NUL；实测单个 NUL 时
   `dump-env` 失败）。
5. **Windows 测试 helper 读取 argv/env 的方式**：MSVC CRT 的 `main(char**)`/`getenv` 按 ANSI 代码页转换（实测中文变
   GBK、emoji 变 `?`），因此 helper 用 `CommandLineToArgvW`/`GetEnvironmentVariableW` 取 UTF-16 再转 UTF-8——这验证了
   运行时确实按 UTF-16 精确传参/传环境；子进程自身 CRT 的代码页行为属子进程选择（契约“子进程行为”）。运行时本身不做任何
   ANSI 转换。
6. **POSIX 全量 root 构建**：在 WSL fresh Release 配置下 `cmake --build` 全目标会在既有
   `tests/test_gc_auto.c` / `tests/test_gc_vm_integration.c` 因 `setenv`/`popen` 隐式声明失败（与 t3 无关的既有
   POSIX feature-macro 问题）；因此 POSIX 验证构建/运行了包含新代码与相关旧套件的目标集合（上表 7 个目标、5 个 CTest
   全过）。`rtf_process.c` 本身在该配置零 warning。建议 t6 做 POSIX 时用同样目标集合或已知可用的 POSIX 构建配置。
7. **Windows 相对 PATH 条目**：为确定性先把条目相对“有效 cwd”解析为绝对路径再探测/传 `lpApplicationName`
   （契约称“Windows 相对有效 cwd（CreateProcessW 解析）”，行为等价且不依赖父进程 cwd）。
8. **stdout/stderr 交错**：两流各自字段内保序，字段间不保证（契约 §4.5）。`run` 对 stdout 先校验再 stderr 校验，任一
   非法即 invalid-utf8，错误消息不区分流。
9. **未实现/非目标**（契约 §4.12）：无 spawn/Process 句柄、流式、PTY、shell、管道链、取消 token、进程组/job 终止、
   `which`、Windows `\\?\` 前缀。超时仅杀直接子进程；POSIX 子进程只继承 0/1/2（其它 fd 在 fork 后关闭）。
10. **疑点（非阻塞）**：§4.6 “超时包含排空管道时间”与“观察到终止为先”在孙进程持管道边角可作两种解释（见 3）；
    §4.13 建议 helper `out-err N M` “交替写”，本 helper 以 4 KiB 粒度交替；`run_bytes` 的 `len` 在语言层为标量数
    （`len(String)` 既有语义），与 C 层字节数不同（测试期望已按此校准）。

## 9. 交接给 t4（ids 115..129 起）

- **114 builtins / 9 classes / 123 slots** 已落地；`J_HOST_ABI_VERSION` 仍 1；旧 100 行/旧 ABI/旧 fixtures/旧 `.jbc`/
  tracked 固定点（225E…）未变。
- 新增 OS 文件：`src/rtf_process.c`、`src/rtf_process.h`（已加入根 CMakeLists 与 4 个独立套件 CMakeLists 源列表）。
  t4 若新增 OS 源文件，同样要加这 5 处（+ 根）。
- 新增测试目标：`rtf_proc_helper`（helper）、`test_rtf_process`（CTest 通过 `ENVIRONMENT "RTF_PROC_HELPER=$<TARGET_FILE:rtf_proc_helper>"` 注入路径；helper 目标名 `rtf_proc_helper`/`.exe`）。t6 可直接复用这些 helper 模式。
- `compiler/src` 的缺省实参机制：`std_full_param_count`/`std_default_literal`（既有 `make_null_literal`/`make_int_literal`/`make_string_literal`/`make_bool_literal`）可直接为 t4/t5 复用（walk/temp/copy/log 各表项）。
- `compiler/src` 仍不引用新 std 函数（只新增表/映射分支）；旧 seed 可编译新源码并生成候选镜像（上表）。
- 编译命令注意：仓库 shell 的 PATH 无 cmake；本机用
  `Z:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat` 后把
  `…\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin` 加入 PATH 再 `cmake --build ...`；
  4 个独立套件为 VS multi-config 生成器，ctest 需 `-C Debug`。
- 临时/未跟踪：候选镜像仅在 `%TEMP%\jadeer_t3_work\`（不入库）；WSL 构建目录 `runtime-native/out/build/posix-t3`
  在 .gitignore 的 `runtime-native/out/` 内；无仓库内临时文件残留。
