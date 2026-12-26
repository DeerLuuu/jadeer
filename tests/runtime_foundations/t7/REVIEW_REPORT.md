# Runtime Foundations t7 — GLM 5.4 最终代码审核报告

- 任务：t7 最终代码审核（review；不改生产源码）——`std.json` / `std.process` / `std.path`·`std.fs` 扩展 / `std.log` / `std.random`（t2–t5 实现 + t6 独立验证证据），对照 `docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md`
- 审核员：reviewer（attempt 1）；日期：2026-12-26（Asia/Shanghai）
- 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md`，271,034 B，SHA-256 `708aa77d1c25f1d3f0f8940a2687753a3e53c02b6dd730f570c5d2745f7fc402`（与冻结值一致，未改动）

## 0. 结论（verdict）

**verdict = needs_revision**（1 项阻塞 finding，其余为 low/cosmetic 记录项）。

五项库在值模型、算法、错误通道、ABI append-only、GC/资源纪律、bootstrap/固定点不变等各方面与契约逐项一致，t6 的证据经独立复跑全部真实可复现（见 §3）。唯一阻塞项是 **`std.fs.walk` 在显式 `max_depth` 下会对"深度恰等于 `max_depth` 的目录"继续下降（列目录）**，违反契约 §5.9 的冻结规则"深度可等于 `max_depth` 的目录条目被输出但不下降"，在 Windows 与 POSIX 上都以常见输入复现为**本应成功的调用抛出 `HostIO`**（如 `walk("C:\\", 1)`、非 root 用户的 `walk("/", 1)`）。修复是一处局部条件（`rtf_fs_ext.c` `walk_collect` 的 `may_descend`）并补一条测试；修复后需 t6 定向复验 + t7 复审，再进入 t8。

## 1. 审核对象与稳定树状态

| 项 | 值 |
|---|---|
| `git HEAD` | `33b8407cd8119f9cce1d5ff0751bb7775c653396`（基线） |
| 已修改跟踪文件 | 20 个（sema/lower/emitter、`jadeer_rt.h`、`runtime_internal.h`、`host_builtins.{c,h}`、`gc.c`、5 个 CMakeLists、6 个锚点测试）——与 t6 §5 一致 |
| 新增 in-scope 文件 | 124 个（`rtf_*.c/.h`、`test_rtf_*.c`、`rtf_proc_helper*`、`compiler/fixtures/runtime_foundations/**`、4 份实现报告、t6 目录、本 t7 目录） |
| 跟踪固定点 `build/selfhost/stage{1,2,3}.jbc` | 1,378,183 B / `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`（**未变**；`git diff build/selfhost` 空；`fixpoint.txt` `fixed_point: True`） |
| t6 attempt2 候选 `bootstrap/stage1.jbc` | 1,399,284 B / `513a739da9e6dc3c861e75cd10d3f0f44004f07d1932f3f00cd24cf66fa57479`，`jadeer-jbc validate` exit 0（本次复验） |
| 审核所用工具（`build/t6-runtime-foundations/attempt2/release/Release/`，源码树在其构建时间 2026-12-26 04:34 之后无任何 in-scope 变更） | `jadeer.exe` 74,752 B `cd7fac4d…03e1cb`；`jadeer-vm.exe` 281,600 B `00e5daed…7579acc`；`jadeer-jbc.exe` 281,088 B `903eaa6e…1e8bb8`；`rtf_proc_helper.exe` 18,944 B `d44af2c1…3c3753` |
| POSIX 复现工具 | `build/t6-runtime-foundations/posix/{jadeer,candidate.jbc}`（WSL Ubuntu-26.04，gcc 15；候选同 SHA `513a739d…`） |
| 审核员未改任何生产源码 | 本次只新增 `tests/runtime_foundations/t7/**`；运行产物在 `%TEMP%\t7_review*` |

## 2. Findings

### R-F1 — **BLOCKER**：`fs.walk(root, max_depth)` 对深度恰等于 `max_depth` 的目录仍然下降列目录 → 本应成功的调用抛 `HostIO`

- **位置**：`runtime-native/src/rtf_fs_ext.c` `walk_collect`（约 786–789 行）：
  ```c
  if (e->is_real_dir && !identset_contains(&visited, e->ident)) {
      int may_descend = max_depth < 0 ? 1 : child_depth <= (int)max_depth;
      if (may_descend) { ... fs_list_dir_entries(child, ...) ... }
  ```
  `child_depth == max_depth` 时仍 `fs_list_dir_entries(child)`；其子项深度为 `max_depth+1`，本就不可见（`visible` 为 false），所以这次列目录没有任何输出价值，却把该目录的可列性变成了整次调用的失败条件。
- **契约条款**（§5.9 冻结）："深度可等于 `max_depth` 的目录条目被输出但不下降（因为其子项深度会超）"；"`max_depth ∈ 0..256` 时：只输出深度 ≤ `max_depth` 的条目；更深的不访问、不报错"。
- **复现 A（Windows，本机，ACL 拒绝 `ListDirectory`）**：`repro/repro_walk_boundary.ps1`（自建 `root/{a/{x,sub/},b/,f.txt}`，对 `b` 拒绝当前用户 `ListDirectory`，`FILE_READ_ATTRIBUTES` 仍允许以便父目录列举阶段取身份）：
  - `walk(root, 0)` → `[]` exit 0 ✓
  - `walk(root, 1)` → **实际**：exit 1，`Uncaught HostIO: fs.walk: io`；**期望**：exit 0，`["a","b","f.txt"]`
  - `walk(root, 2)` / `walk(root, -1)` → `HostIO`（此时 `b` 确应被下降，正确）
  - 证据：`repro/evidence_walk_maxdepth_boundary_windows.txt`
- **复现 B（Windows，真实系统盘）**：`walk("C:\\", 1)` → exit 1 `Uncaught HostIO: fs.walk: io`；而 `list_dir("C:\\")` 成功返回 31 个顶层条目（`System Volume Information`、`$Recycle.Bin`、`Recovery` 等顶层目录对普通用户不可列目录）。按契约 `walk("C:\\", 1)` 必须返回这 31 项（排序后）。
- **复现 C（POSIX，WSL，非 root uid 65534 `setpriv`）**：`repro/repro_walk_boundary_posix.sh`：`walk(root, 1)` → `HostIO`（期望 `["a","b","f.txt"]`，`b` 为 `chmod 000`）；`walk("/", 1)` → `HostIO`（`/root` 为 `drwx------`）。root 用户下不复现（权限检查被绕过），这解释了 t6 WSL 验证（root）未发现。证据：`repro/evidence_walk_maxdepth_boundary_posix.txt`。
- **为何 t2–t6 未发现**：实现者 C 测试（`test_rtf_fs_ext.c` 1176/1367 行）与 t6 语言用例（`fs_core.jde` 59–65 行）只断言了深度限制下的**输出**；深度 == `max_depth` 的目录被列出但其子项不可见，输出与"不下降"一致，差异只在"列目录失败"这一副作用上暴露，而两边都没有构造"边界深度目录不可列"的场景。
- **影响**：`fs.walk` 新公开 API 在最常见的"列出顶层/前 N 层"用法下对含受保护子目录的树（系统盘、`/`、用户目录）稳定失败；Host 错误不可捕获，调用方无规避手段（只能放弃 `max_depth` 改用旧 `list_dir`）。
- **必需修复**（t4 拥有者，`runtime-native/src/rtf_fs_ext.c`）：`may_descend = max_depth < 0 ? 1 : child_depth < (int)max_depth;`（深度 == `max_depth` 的目录只输出不列目录；`max_depth = -1` 行为不变）。并在 `test_rtf_fs_ext.c` 增加一例（显式 `max_depth` 下，边界深度目录不可列 → 调用成功且不列该目录；更深一层 `max_depth` 时才报 io）与一条语言夹具（Windows 用 ACL 拒绝 `ListDirectory`，POSIX 用 `chmod 000`）。修复后需 t6 在 fresh Release/Debug/ASan 下定向复验（`test_rtf_fs_ext` + 新夹具 + POSIX 非 root），再由 t7 复审。

### R-F2 — LOW：Windows `win_pump` 正常退出后的排空阶段不检查读/写线程的 I/O 错误

- 位置：`runtime-native/src/rtf_process.c` `win_pump` 867–899 行。进程退出后的 drain 循环只等待 `{thOut, thErr, evOverflow}`，`evError` 不在等待集中，循环结束后也不复查 `evError`；`win_reader_main`/`win_writer_main` 在此阶段若遇到非 EPIPE 类错误会 `SetEvent(evError)` 并退出线程，但结果仍是 `JR_OK` + 部分捕获。
- 契约 §4.7 要求读写管道 OS 失败 → `HostIO`。匿名管道在进程已退出后出现非 EOF 读错误/非 EPIPE 写错误在实践中几乎不可达；记录为残余风险，不阻塞。

### R-F3 — LOW：POSIX `p_read_stream` 把捕获缓冲 OOM 误映射为 `HostRange`

- 位置：`rtf_process.c` 1679–1685 行：`pbuf_append_limited` 返回 1（超 16 MiB）或 2（realloc 失败）都置 `*overflow = 1` → `JR_ERR_RANGE`；Windows 分支对 2 走 `evError` → `IO`。契约 §4.7 "内存不足导致管道缓冲失败 → IO"。仅 OOM 可触发，不阻塞；建议 `r == 2` 置 `*ioerr = 1`。

### R-F4 — LOW：Windows 取消线程 I/O 的理论竞态（线程可能存活至 `win_run` 返回之后）

- 位置：`win_pump` 909–920 行。`CancelSynchronousIo` 只取消线程当前阻塞的同步 I/O；若目标线程恰在 `ReadFile` 返回与下一次 `ReadFile` 之间（微秒级窗口），取消失败后线程再次阻塞（孙进程持有写端时），5 s join 超时后线程存活并继续引用 `win_run` 栈上的 `WinReaderArg`/`WinWriterArg`（理论上的 use-after-return）与一个管道句柄。P-16 孙进程用例与 t6/t7 复跑均未触发；记录为残余风险。

### R-F5 — LOW：`walk_collect` / `rtf_fs_copy_tree` 的错误 break 路径泄漏少量 malloc 字符串

- `walk_collect`（`walk_push_string` 失败、`fs_join_child` 失败、列子目录失败、`identset_add` 失败等 break）与 `rtf_fs_copy_tree`（`rc != JR_OK` 的 break）在退出循环前未 `free(rel)`/`src_child`/`dst`（正常路径与所有权转移路径均正确）。仅错误路径、尺寸小、进程随即以 Host 错误退出；契约 §2.6 要求"全路径 free"，建议补齐。

### R-F6 — LOW（鲁棒性备注）：JSON float 解析使用裸 `strtod`，依赖进程永不 `setlocale`

- `host_builtins.c` 2568 行 `strtod(tmp, NULL)`。`runtime-native/**` 中无任何 `setlocale`/`_create_locale`（本次 grep），因此进程始终处于 C locale，小数点固定 `.`，与契约 §2.5 的 locale 无关要求在当前进程模型下成立；但契约措辞建议 `_strtod_l`/显式 C locale。若未来任何链接代码切换 locale，JSON 数字解析会被静默破坏。本次对 `0.1 / 1e308 / 5e-324 / 1e-324 / -1e-400 / 1.7976931348623157e308 / 2.5e-10` 的位精确往返验证通过（UCRT strtod 正确舍入）。

### R-F7 — COSMETIC：注释/编码瑕疵

- `runtime-native/tests/test_signal.c:4` 注释写 "112 / 121"，代码断言 148/157（注释过期）。
- `runtime-native/tests/independent/CMakeLists.txt` 与 `tests/jbc-tool-independent/CMakeLists.txt` 各有一处注释的破折号被写成 `??a`（编码损坏；仅注释，不影响构建）。

### R-O1 — 观察（契约 errata 候选，非实现缺陷；与 t6 V-O1 一致）

- 契约 §2.5/§8.1 称 `len(String)` 按字节，实测既有 `len` 返回 Unicode 标量数（`len("😀") == 1`）；五项库未改 `len`，实现无责；建议 t8 errata 更正措辞。

### R-O2 — 观察（范围记录；与 t6 V-O2 一致）

- `gc.c` 5 行（`j_rt_free` 调用 `rtf_log_state_release`）不在 §11.5 的显式文件清单内，但为 §6.3 "JState 销毁时关闭仍打开的文件 sink" 所必需；无回归（Release/Debug/ASan 全套件通过）；建议 errata 记录为必要例外。

## 3. 独立验证记录（t7 自建探针 + t6 证据复跑）

### 3.1 ABI / append-only / 计数 / 指纹（独立计算）

- 从 `host_builtins.c` 当前表解析 148 行并按契约 D.2 规范化计算 SHA-256：`1..100 = d40bc08d…9992ed`、`1..112 = 1b552c6a…c5a1d`、`1..114 = ec5b08ac…1f41c3`、`1..129 = 000f8264…80a2a`、`1..148 = 9665cfed…751bf9`——**五个指纹与契约 D.2 逐字相等**；id 连续 1..148；48 个新行的 name/arity/variadic=false/caps 与附录 A 一致。
- `git diff runtime-native/src/host_builtins.c` 的删除行仅 4 行（`HB_SIGNAL_SNAPSHOT` 加逗号、`j_host_core_table[100]→[148]`、`host_thunk_table[100]→[148]`、末尾 thunk 行扩展）；旧 100 行文本不变。`jadeer_rt.h` diff 0 行删除，仅追加 4 caps（`1<<9..1<<12`）+ 14 limits（值逐项核对 §2.7）。`runtime_internal.h`：`148u / 9u / (148+9)`，JState 仅尾部追加 `rtf_log`、`rtf_rng_state[4]`、`rtf_rng_seeded`。`JV_RANGE=15`、`OBJ_RANGE=17`、`JO_BIND_METHOD=0x4E`、`J_HOST_ABI_VERSION=1u`、`J_BC_FORMAT_VERSION(_2)=1u/2u` 不变；9 个 Host 类名与顺序不变。
- `thunk_table[148]` 与 `_Static_assert` 齐全；`host_call`/`host_throw`/`host_map_error` 未改。独立套件锚点（`rnj_check.h`、`test_rnj_gc.c`、`test_rnj_registry.c`、`test_collection_methods.c`、`test_signal.c`）只扩新行与计数，旧行断言未弱化。5 个新 `.c` 已加入根 CMake 与 4 个独立套件源列表。
- `compiler/src/**` 中新模块名只出现在 sema/lower/emitter 的表/映射字符串与注释里，无 `from std.<新模块> import`（B-05）。`runtime/`、`benchmark/`、`docs/JADEER_{SIGNAL,HOST_BUILTINS}_CONTRACT.md`、`lsp/`、`scripts/`、`build/selfhost/` 无 diff。
- 静态审计：新 runtime 源无 `j_gc_collect/j_gc_set_stress/j_vm_run/j_task_*/j_io_set_*_sink/longjmp` 调用（仅既有风格的 NULL 防御 `abort()`）；无 `system/popen/ShellExecute/execvp`；无文件级可变 static（logger 表与 RNG 状态均在 JState）；`rtf_random.c` 头注释含"NOT a CSPRNG / 不得用于密钥"声明（R-17）。

### 3.2 语言层独立探针（`repro/*.jde`，attempt2 Release 工具 + 候选镜像）

| 库 | 探针 | 结果 |
|---|---|---|
| random | `t7_random.jde`：**契约表之外**的 seed 7 / seed −1 全向量（u64×8、int(10)/(7)×8、range×8、float×5、bool×16、choice×5、shuffle），由独立 Python 参考式 `random_ref_t7.py` 生成（该参考式先复现了契约 §7.5 的 seed 0/1/42 全表与混合序列）；另测 `seed(2^64−1)==seed(−1)`、`seed(2^64+7)==seed(7)`、`next_int(2^64)`/`(2^64−1)`、`next_range(0,2^64)`、shuffle 0/1 不消耗、`next_int(1)` 消耗一次、choice 同引用 | **0 fails** |
| json | `t7_json.jde`（~150 条精确断言）：重复键首位置/末值、代理对（含小写 hex）、`\u0000`、短转义、C0 小写 hex、DEL/`/<>`/U+2028/2029/BOM 原样、`-0→0`、`-0.0`、`1e2→100.0`、`1E+0→1.0`、10^19/2^53+1/50 位整数精确、`0.1/1e308/5e-324/1e-324→0.0/−1e-400→−0.0/DBL_MAX`、`kind` 8 值、`as_float(2^53+1)` 最近偶数舍入、构造值/DAG/同引用访问器/插入序、pretty indent 1/2/4/8 逐字节、~110 条 `is_valid` 负例与 ~45 条正例、深度 128/129、整数 10000/10001 位、token 65536/65537、往返固定点 | **0 fails** |
| json 错误 | `rte/rte_json.txt` 35 例：`json.parse: bad-arg/range`（空、尾垃圾、孤立代理、原始控制字符、双 BOM、129 层、10001 位、`±1e400`、65537 token）、`json.stringify{,_pretty}: unserializable`（数组/字典/间接环、Inf、嵌套 NaN、非 String 键、Tuple/Set/Callable）与 `range`（indent 0/9、129 层）、**环优先于深度**、128 层 stringify 恰 256 字节、全部 `as_*: bad-arg`、`as_float: range`、`kind(非 String 键字典)=="other"` | **35/35** |
| path | `t7_path.jde`：§5.4 Windows 表全部行 + ~80 条边界（空串、`C:/`、小写盘符原样、分隔符合并、`\..\a`、`C:\..\..\x`、UNC `..`、相对前导 `..` 保留、`.bashrc`/`a..b`/`a.`/`...`、目录名含点、UNC 前正斜杠、`//?/`/`//./` 设备形态、`\\?x`→相对、join 全部规则（含中段盘符不重置）、relative 同根/异根/大小写/根相对/UNC） | **0 fails**（1 条为我期望值笔误，实现正确） |
| path 错误 | `rte/rte_path.txt` 23 例：每个函数 NUL→bad-arg（含 `is_absolute`、`join` 元素、`relative` 两侧）；`C:foo`/`\\?\`/`\\server`/三连分隔符 的 normalize/basename/dirname/extname/stem→bad-arg；join 拼接后以盘符相对/设备前缀开头→bad-arg，中段盘符/设备文本→不抛错；relative 非绝对/根相对/异盘符/盘符 vs UNC/UNC 异 share/设备→bad-arg | **23/23** |
| fs 正例 | `t7_fs_pos.jde`：`temp_dir()` 存在且为目录；`temp_file()`/`temp_file("pfx-")` 名 = 前缀 + 16 小写 hex、存在、空、唯一；`temp_directory` 空/唯一；`copy_file` 二进制 50,000 字节（含 0x00/0xFF）逐字节、同路径 no-op、`overwrite=true` 截断替换；`copy_tree` 新建（含空目录）/合并保留无关文件/`overwrite=true`/同路径 no-op；`walk` 字节序（`.hidden`<`B`<`Z`<`Z\inner`<`a`）、深度 0/1/2/256/−1、空目录、根带尾分隔符 | **0 fails** |
| fs 错误 | `rte/rte_fs.txt` 31 例：walk 根缺失 not-found / 根为文件、深度 −2/257、空、NUL、4097 字节 bad-arg / 不可列目录 io；copy_file 源缺失 not-found、源目录、目标存在不覆盖、目标目录、父缺失 not-found、父为文件 bad-arg、空/NUL；copy_tree 源缺失、源文件、目标为文件、to⊂from、from⊂to（存在/不存在）、同名冲突、类型冲突（含 overwrite）、父缺失；temp 前缀 空/`/`/`\`/NUL/201 字节 bad-arg | **31/31** |
| fs junction | `t7_junction.jde`：junction 作为条目输出不下降（含指回祖先的环）、根为 junction 则跟随、`copy_tree` 跳过 junction、junction 根按目标复制、目标根为 junction → bad-arg | **0 fails** |
| log | `t7_log.jde`：文件 sink 15 条记录精确字节（`<24 字符 UTC> <LEVEL> <module|->: <message>[ {json}]<LF>`，LF=17、CR=0、message 内嵌 LF/NUL/TAB 原样、message 以换行结尾仍恰加一个 LF、空字典/`null` 无后缀、fields 插入序/嵌套/转义/Unicode 与 `stringify` 同字节）；阈值 warn 过滤 trace/debug/info 且**被过滤记录含不可序列化 fields 不报错**；`off` 抑制 error；`create` 返回 2、3（单调）；`close` 幂等；追加不截断；时间戳与 `time.unix_ms` 一致（UTC）。`t7_log_streams.jde`：默认 logger→stderr 且 `set_level(1,...)` 生效；`stdout` sink→stdout；`close(so)` 后默认 logger 仍可用 | **0 fails** |
| log 错误 | `rte/rte_log.txt` 22 例：非法级别/大写别名/`off` 作发送级别、句柄 0/负/未知/已关闭、`close` 未知、`close(1)` 后 `info` → `log.info: bad-arg`、`create` 坏 sink/stdout 带路径/文件路径空/NUL/坏 level/父缺失 not-found/路径为目录 io、fields 含 Set/环/Inf/Tuple → `<invoked>: unserializable`、fields 129 层 → `range`、第 65 个存活 logger → `log.create: range`；另 `l_handle_limit_ok`：64 存活时 create 得 64，`close(5)` 后 create 得 65（不复用） | **22/22** |
| process | `t7_proc.jde`：`echo-argv` 13 个实参（空格/引号/反斜杠/尾反斜杠/空串/`&|<>^%$`\`;()*?`/中文😀/TAB/LF/含空格路径）子进程收到的 UTF-8 字节**逐字节等于输入**（PowerShell 侧独立计算期望 hex）；退出码 0/1/7/42/255；stdin 文本含 NUL/CJK/CRLF 往返；`null` stdin 立即 EOF；`run_bytes` 256 字节值往返、非法 UTF-8 原样；cwd 显式/父 cwd 不变；env 继承（父变量可见）/完全替换（父 PATH 与变量不泄漏、空值变量在子进程存在、`dump-env` 精确）/空字典 `count 0`；PATH 仅取子进程 env（`PATH`/`Path` 大小写、`.EXE` 精确、引号条目、空条目）；超时 200 ms 部分输出 `"abc"`、`exit_code=-1`、`timed_out=true`；快速子进程不误报；缺省实参等价。`t7_proc_big.jde`：150 KiB stdout + 150 KiB stderr + 150 KiB stdin 回显全部正确（无死锁）；子进程提前关 stdin 写 150 KiB 不报错 | **0 fails** |
| process 错误 | `rte/rte_proc.txt` 28 例：argv 空/argv[0] 空/实参 NUL bad-arg（空的非首实参合法）；cwd 缺失 not-found/为文件 bad-arg/空 bad-arg；env 键空/含 `=`/值 NUL/`Path`+`PATH` 重复 bad-arg（`run` 与 `run_bytes` 名字各自正确）；stdin 字节 256/−1/2^64 range；timeout −1/2^31 range；裸名无 PATH、绝对路径缺失 not-found；`.bat` io、裸名仅存在 `.cmd` 时 not-found（不回退 cmd/PATHEXT）、目录 io；`C:foo`、`\\?\` bad-arg；stderr 非法 UTF-8（退出码 0）、超时截断 UTF-8 → `proc.run: invalid-utf8`；stdout/stderr 各 16 MiB+1 → `proc.run_bytes: range` | **28/28** |

### 3.3 t6 证据真实性复跑（不只看报告）

| 门禁 | t6 报告 | t7 复跑（本机，最终树） |
|---|---|---|
| 6 个 rtf C 测试（Release attempt2） | 全过 | `test_rtf_json` 405 checks、`test_rtf_path` 123、`test_rtf_random` 1510、`test_rtf_log` 200、`test_rtf_process` 121、`test_rtf_fs_ext` 803,518 —— 全部 exit 0（213 s） |
| 同 4 个 C 测试（ASan attempt2，`clang_rt.asan_dbg_dynamic-x86_64.dll` 在 PATH） | 44/44，0 报告 | log/process/random/path exit 0，stderr 0 字节，`AddressSanitizer` 出现 0 次 |
| 实现者 5 个 fixture 脚本（attempt2 jadeer + 候选） | 20/19/20/22/15 | json 20 / process 19 / path_fs 20 / log 22 / random 15 全 PASS，`[FAIL]` 0 |
| t6 独立语言 harness（183 例，证据目录重定向到 `%TEMP%`） | 183/183 | **TOTAL 183 PASS 183 FAIL 0**（`repro/evidence_t6_independent_rerun.txt`） |
| 证据日志 | — | `ctest-{release,debug,asan}.txt` = 44/44，`ctest-suite-*.txt` = 65/4/5/5，ASan 日志 `AddressSanitizer` 0 次，`independent-run.txt` 183/183，`probe-run.txt` `T6_PROBE PASS 86 FAIL 0`，`static-audit.txt` 16/16——与报告逐项一致 |
| 候选/固定点 | 513a739d… / 225e678e… | 复算 SHA 与大小一致；`validate` exit 0；源码树在 attempt2 构建（04:34）后无 in-scope 变更，故其二进制即当前树产物 |
| POSIX（WSL） | 6/6 C 测试 + 语言 case | t7 未重跑全部 POSIX 套件；但以 t6 POSIX 构建独立复现了 R-F1 的 POSIX 形态（非 root uid），并静态审查了 `rtf_process.c` POSIX 分支（pipe/CLOEXEC、fork/exec-error pipe、chdir 失败回传、SIGPIPE 临时忽略并在子进程复位、poll+CLOCK_MONOTONIC、WNOHANG、SIGKILL+waitpid 有界宽限、EPIPE 容忍、退出码 128+sig）与 `rtf_fs_ext.c`/`rtf_path.c` POSIX 分支，未发现其他问题 |

### 3.4 逐库源码审查摘要（契约对照）

- **JSON**（`host_builtins.c` 1831–2627、4225–4308）：值模型 `any` + 12 访问器；解析器空白集/字面量/BOM 仅字节 0 一次/代理对不容错/控制字符/数字语法/深度 128（环优先于深度）/重复键首位置（JDict 插入序）/token 与位数上限分类正确；GC 成根纪律（容器 root_push、键值成根后 put）；stringify 转义表、`String(float)` 文本复用、NaN/Inf 拒绝、64 MiB cap 不留部分串、pretty 格式与 §3.6.6 逐字节一致；`is_valid` 与 parse 共享接受集，bad-arg/range → false。
- **process**（`rtf_process.c`）：参数校验先于任何 OS 副作用；argv/cwd/env/stdin/timeout 的 bad-arg/range/not-found/io 分类与 §4.7 一致；Windows 引用算法与 §4.4 逐字符一致（端到端逐字节验证）；`PROC_THREAD_ATTRIBUTE_HANDLE_LIST` 只继承 3 个子端；`CREATE_UNICODE_ENVIRONMENT`、环境块大小写不敏感排序与 32767 上限；PATH 规则（子进程 env、`;`、空条目跳过、引号剥离、仅追加 `.exe`、`.bat/.cmd/.ps1` 拒绝）；超时自创建后单调计时、`TerminateProcess`+等待+有界排空、超时/溢出/I/O 优先级正确；exit_code DWORD 无符号；`run` 全流严格 UTF-8 校验（含退出码 0 与超时部分）；所有失败路径关闭句柄/回收子进程；stdin EPIPE 容忍。POSIX 分支见 §3.3。
- **path**（`rtf_path.c`）：Windows 前缀识别顺序（盘符绝对/盘符相对/设备/UNC/畸形 UNC/根相对/其它）与 §5.2 一致；`\\?x` 按规则 6 落为相对；normalize 栈消解 `..` 不越根；basename/dirname/extname/stem 原始段规则；relative 先归一化、同根（ASCII 折叠）比较、LCP；join 跳过空项后归一化。
- **fs 扩展**（`rtf_fs_ext.c`）：路径规则 4096/NUL/空；temp 独占创建（`CREATE_NEW`/`O_EXCL`、0600/0700）、128 次重试、长度预检；walk 显式栈（无递归）、字节序排序、隐藏包含、reparse point/符号链接不下降、身份集环防护、200000/256 上限、整调用失败；copy_file 跟随源/`lstat` 目标/同身份 no-op/悬空 bad-arg/目录或特殊 bad-arg/`overwrite` 语义/暂存 + `MoveFileExW(REPLACE_EXISTING)`/`rename` 原子替换/失败删暂存；copy_tree 包含判定先于修改（realpath + 词法绝对路径、Windows ASCII 折叠）、合并/类型冲突/链接跳过/部分失败保留。**除 R-F1 外与 §5.7–5.12 一致。**
- **log**（`rtf_log.c`）：JState 内句柄表、默认 logger 惰性创建句柄 1、单调不复用、64 存活上限、`close` 幂等/未知 bad-arg、JState 析构 `fclose`；6 级别名拒绝、`off` 仅阈值；过滤先于取时钟与 fields 序列化；记录字节格式精确、UTC 24 字符（Hinnant 算法，年份夹取）；stdout/stderr 一次 sink 调用、file 二进制追加 + 每记录 flush；fields 复用 JSON writer，错误前缀为被调用 builtin 名。
- **random**（`rtf_random.c`）：SplitMix64/xoshiro256\*\* 逐位与附录 C 一致；种子二补数低 64 位；`next_int` 拒绝采样阈值、`2^64` 特判、参数先于播种/抽取；`next_range` 任意精度 span；`next_float` 53 位；`next_bool` 最高位；choice 同引用、空数组不消耗；shuffle 原地 Fisher–Yates；隐式首播失败不改状态；Windows `rand_s`/POSIX `getrandom`+`/dev/urandom`；跨平台向量一致（Windows 与 t6 WSL 同向量）。
- **编译器接线**：sema 签名/required 与附录 B 逐项一致（含 `Dictionary[String, any]` 手工构造、`Tuple[int, bool, String, String]`/`…Array[int], Array[int]]`）；lower 的 `builtin_name`/`type_name` 逐项对应、泛化尾部缺省补全（mkdir 特例保留、`given = len(values)`）；emitter 48 个 arity 与附录 A 一致；`is_standard_signature_module` + 5 名。

## 4. 残余风险 / 非目标 / 未覆盖

- R-F2/R-F3/R-F4/R-F5 为错误路径或理论竞态，正常使用不可达或仅影响资源回收，不阻塞。
- Windows 符号链接（非 junction）、只读 ACL 目录的 copy_file 原子失败、磁盘满、长路径、200001 条目/257 层硬深度等依赖实现者 C 测试（Release/Debug/ASan 全过，本次 Release/ASan 复跑亦过）；t7 独立层以 ACL 拒绝 `ListDirectory` 构造了不可列目录。
- POSIX 全量 root 套件因既有 `test_gc_auto.c`/`test_gc_vm_integration.c` 的 feature-macro 问题未在 gcc15 下构建（t6 V-O3，非本批回归）；t7 只在 WSL 非 root 下定向复现 R-F1。
- 契约 errata 候选：R-O1（`len` 字节/标量措辞）、R-O2（gc.c 必要范围例外）。
- 本审核不评估 t8 的新固定点值；t8 必须在 R-F1 修复并复验后的稳定树上进行。

## 5. 必需修复清单（供 captain 派发）

1. **R-F1（阻塞，t4 拥有者）**：`runtime-native/src/rtf_fs_ext.c` `walk_collect`：`may_descend` 改为 `max_depth < 0 ? 1 : child_depth < (int)max_depth`；在 `runtime-native/tests/test_rtf_fs_ext.c` 增加"显式 `max_depth`、边界深度目录不可列 → 成功且不列该目录；`max_depth+1` 时才 io"用例，并在 `compiler/fixtures/runtime_foundations/path_fs/` 增加对应语言夹具（Windows ACL / POSIX chmod 000）。门禁：fresh Release/Debug/ASan `test_rtf_fs_ext` + `check_path_fs.ps1`；t6 定向复验（含 POSIX 非 root）；t7 复审 `repro/repro_walk_boundary.ps1` / `repro_walk_boundary_posix.sh` 由 FAIL 转 PASS。
2. **R-F3（建议同批顺手修）**：`rtf_process.c` `p_read_stream` 对 `pbuf_append_limited` 返回 2 置 `*ioerr`。
3. **R-F5（建议同批顺手修）**：`walk_collect`/`rtf_fs_copy_tree` 错误 break 路径释放 `rel`/`src_child`/`dst`。
4. **R-F7（建议 t8 顺手修）**：`test_signal.c:4` 注释计数、两处 CMake 注释乱码。
5. **errata（t8）**：R-O1、R-O2。

## 6. 证据索引（`tests/runtime_foundations/t7/repro/`）

- `random_ref_t7.py`、`t7_random.jde`；`t7_json.jde`、`rte/rte_json.txt`（35）；`t7_path.jde`、`rte/rte_path.txt`（23）；`t7_fs_pos.jde`、`t7_junction.jde`、`rte/rte_fs.txt`（31）；`t7_log.jde`、`t7_log_streams.jde`、`rte/rte_log.txt`（22）、`rte/l_handle_limit_ok.jde`；`t7_proc.jde`、`t7_proc_big.jde`、`rte/rte_proc.txt`（28）；`evidence_proc_out.txt`、`evidence_proc_big_out.txt`
- R-F1：`repro_walk_boundary.ps1`（Windows 自包含复现）、`repro_walk_boundary_posix.sh`（POSIX 非 root）、`t7_walk.jde`、`t7_walk_cdrive.jde`、`t7_walk_root.jde`、`t7_listdir_cdrive.jde`、`evidence_walk_maxdepth_boundary_windows.txt`、`evidence_walk_maxdepth_boundary_posix.txt`
- t6 复跑：`evidence_t6_independent_rerun.txt`（183/183）
- 驱动：`run_probe.ps1`、`run_rte_batch.ps1`（均在 `%TEMP%` 下工作，不改仓库）
