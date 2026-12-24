> **t12 更新（t8 F-3 修复）**：host builtin 表已按 Appendix A 最终顺序重排为 id 39..96
> （当前表就是最终表；`J_HOST_BUILTIN_COUNT=96` / `J_HOST_REGISTRY_SLOTS=105`，ABI=1）。
> 本文中“当前 id / 临时表尾 / 待 t10 重排 / 77/86 名单”等表述是当时 task 的历史记录；
> 最终映射与验证证据见 `compiler/fixtures/host_builtins_t12_README.md`。
# t6 — `std.fs` 新增 API / `std.env` / `std.io` / `std.time`（实现与验证报告）

任务：t6（owner: range-dev；attempt 2，attempt_id `96b4b9b5-1284-4a95-a2af-561914b15fba`）。
基线：`S:\jadeer` 工作树（`189962a` + t3/t4/t5 已落地改动），**未回退 t3/t4/t5 任何文件**。
契约：`docs/JADEER_RANGE_STDLIB_CONTRACT.md` §6–§9、§2.3/§2.4、§11–§13、§15.4–15.7、§16.3、§17、附录 A。
范围：只改 `compiler/src/`、`runtime-native/`、`compiler/fixtures/`（未改 `docs/`、`runtime/crates/`、`build/selfhost/`、`benchmark/`）。

> **给 t10 的重排提示（重要）**：本轮沿用“host 表当前表尾追加”的约定，13 个新行追加在
> t5 `str.join`（id 64）之后，**当前 id 65–77**；`J_HOST_BUILTIN_COUNT = 77`、
> `J_HOST_REGISTRY_SLOTS = 86`（77 + 9 Host 类）。**附录 A 最终 id**：`fs.is_file=39`、
> `fs.mkdir=40`、`fs.remove=41`、`fs.rename=42`、`proc.env_has=43`、`proc.env_or=44`、
> `io.write_line=90`、`io.write_err_line=91`、`io.write_bytes=92`、`io.write_err_bytes=93`、
> `io.read_line=94`、`io.read_all=95`、`io.read_all_bytes=96`。t7 再加 19 行（array/dictionary）
> 后总 96 行 / 105 slots。`.jbc` 的 `HOST_BUILTIN` 按**名字**绑定，行号是内部注册/枚举 id；
> 重排时须同步 `host_builtins.c` 的枚举/表/thunk 顺序及所有 C 测试硬编码名单（当前 77/86）。
> 追加行的 `id` 字段 = 当前行号（65..77），**不是**最终 Appendix A id。

---

## 1. 改动文件

### 1.1 `runtime-native/`（C 运行时）

| 文件 | 改动 |
|---|---|
| `include/jadeer_rt.h` | 追加 t6 公共平台 API 声明：`j_fs_is_file`、`j_fs_mkdir`、`j_fs_remove`、`j_fs_rename`、`j_process_env_has`、`j_process_env_or`、`j_io_read_line`、`j_io_read_all`、`j_io_read_all_bytes`、`j_io_write_stdout_bytes`、`j_io_write_stderr_bytes`；常量 `J_STDIO_MAX_LINE_BYTES`、`J_STDIO_MAX_READ_BYTES`（都 = `1<<24`）。既有声明/ABI 未改。 |
| `src/platform.c` | 新 API 的 Windows + POSIX 实现（见 §2）。Windows 分支补 `<io.h>`/`<fcntl.h>`。既有 `j_fs_*`/`j_process_env`/`j_io_*`/`j_time_*` 行为不动。 |
| `src/host_builtins.c` | 枚举追加 13 个 `HB_*`；`j_host_core_table[77]` 追加 13 行（id 65..77）；`HOST_DEFINE_THUNK(64..76)`、`host_thunk_table[77]`；`host_dispatch` 增加 13 个 `case`（见 §3）。既有 64 行 dispatch 不动。 |
| `src/host_builtins.h` | `j_host_core_table[77]` 声明 + 注释更新。 |
| `src/runtime_internal.h` | `J_HOST_BUILTIN_COUNT 64 → 77`（`J_HOST_REGISTRY_SLOTS = 77 + 9 = 86`，由 `J_HOST_BUILTIN_COUNT + J_HOST_CLASS_COUNT` 计算）。 |
| `CMakeLists.txt` | 追加 `test_std_fs_io` 目标（`tests/test_std_fs_io.c`，链接 `jadeer_rt`，ctest）。 |
| `tests/test_std_fs_io.c`（新增） | 531 checks：注册/arity、fs 变更语义与错误码、env has/or、stdin 读取（CRLF、空行、未终止末行、NUL、非 ASCII、0..255、EOF/空输入、非法 UTF-8、16 MiB 边界）、注入 sink 的 raw stdout/stderr 写与元素校验（先校验后写、错误码）。 |
| `tests/test_host_builtins.c` | 计数断言 64/73 → 77/86；名单/arity/caps/variadic 数组 45 → 77，补齐 t5 的 19 个 `str.*` + t6 的 13 个新行。 |
| `tests/independent/rnj_check.h` | 计数断言 → 77 / 86。 |
| `tests/independent/test_rnj_registry.c` | `want[45] → want[77]` 并补齐 19 + 13 行；循环 45 → 77。 |
| `tests/independent/test_rnj_gc.c` | `names[45] → names[77]`、`handles[45] → handles[77]`、循环 45 → 77，补齐名单。 |
| `tests/host-builtins-independent/test_hbi_gc.c` | `want[64] → want[77]` 补 13 行、计数 77/86、循环 64→77；两处 `names[45] → names[77]`、`handles[45] → handles[77]`、循环 45→77，补齐名单。 |

> 说明：t5 交付时 `test_host_builtins.c` 的 45 行名单数组和四个独立测试里的名单数组并未随 t5 扩展
> （只有计数断言改了），本轮把它们统一补齐到 77 行（含 t5 的 19 个 `str.*` 与 t6 的 13 行），
> 并同步更新了 `str_methods_t5_README.md` 中的对应描述。属于测试名单维护，不改产品行为。

### 1.2 `compiler/src/`（前端接入，只用旧 seed 支持的语法 → bootstrap-safe）

| 文件 | 改动 |
|---|---|
| `sema/sema.jde` | `standard_module_function_type`：`std.fs` 增加 `list_dir`→`Array[String]`、`exists`/`is_dir`/`is_file`→`bool`、`mkdir(String, bool)`（`required_params=1`，尾参可选）、`remove(String)`、`rename(String,String)`；`std.env` 增加 `get(String)`→`String?`、`has(String)`→`bool`、`get_or(String,String)`→`String`；新增 `std.io` 模块签名（`read_line`→`String?`、`read_all`→`String`、`read_all_bytes`→`Array[int]`、`write`/`write_line`/`write_err`/`write_err_line`(String)→void、`write_bytes`/`write_err_bytes`(Array[int])→void、`flush`/`flush_err`()→void）；新增 `std.time`（`unix_ms`/`monotonic_ms`→int）。所有函数 `param_names` 为空（positional-only）、`rejects_out=true`。`is_standard_signature_module` 增加 `std.io`、`std.time`（通配符导入照旧明确拒绝）。 |
| `hir/lower.jde` | `collect_std_imports` 的模块白名单加入 `std.io`/`std.time`，并补全 `std.fs`/`std.env`/`std.io`/`std.time` 的全部新原始名（含 `as` 别名按原名判断）。`lower_call` 的 std 分支：把新函数映射到 host builtin 规范名与 HIR `type_name`（`String?` 用于 `std.env.get` 与 `std.io.read_line`）；`std.fs.mkdir` 只有 1 个实参且无 keyword/spread 时在调用点补 `false` 字面量（lower 侧补默认值）；keyword/spread/out 仍走 `unsupported_args` → 既有诊断。`std.fs.read_bytes/write_bytes` 的专用 `HirStdFsBytesCallExpr` 分支保持原样。 |
| `bytecode/emitter.jde` | `host_builtin_arity` 追加 t6 新接入的全部名字（含复用的既有行）：`fs.list_dir`/`fs.exists`/`fs.is_dir`/`fs.is_file`/`fs.remove`/`proc.env`/`proc.env_has`/`stdout.write`/`stderr.write`/`io.write_line`/`io.write_err_line`/`io.write_bytes`/`io.write_err_bytes` = 1；`fs.mkdir`/`fs.rename`/`proc.env_or` = 2；`proc.args`/`time.unix_ms`/`time.monotonic_ms`/`stdout.flush`/`stderr.flush`/`io.read_line`/`io.read_all`/`io.read_all_bytes` = 0。既有 `range.*`/`str.*`/`fs.read_text` 等分支不动。 |

未新增 HIR 节点类型、未新增 VM opcode、未改 `.jbc` 编码/校验器。

### 1.3 测试与 fixtures（`compiler/fixtures/`）

- 正例（8）：`std_t6_fs_pos.jde`、`std_t6_fs_pos_junction.jde`（Windows junction）、`std_t6_env_pos.jde`、`std_t6_time_pos.jde`、`std_t6_io_pos_lines.jde`、`std_t6_io_pos_readall.jde`、`std_t6_io_pos_readbytes.jde`、`std_t6_io_pos_write.jde`。
- 编译期负例（7）：`std_t6_neg_fs_args.jde`、`std_t6_neg_env_args.jde`、`std_t6_neg_io_args.jde`、`std_t6_neg_time_args.jde`、`std_t6_neg_forms.jde`（keyword/spread/out）、`std_t6_neg_imports.jde`、`std_t6_neg_nullable.jde`。
- 运行期错误（15）：`std_t6_rte_env_badarg.jde`、`std_t6_rte_fs_bad_path.jde`、`std_t6_rte_fs_mkdir_exists.jde`、`std_t6_rte_fs_mkdir_parent.jde`、`std_t6_rte_fs_remove_missing.jde`、`std_t6_rte_fs_remove_nonempty.jde`、`std_t6_rte_fs_rename_dir_to_file.jde`、`std_t6_rte_fs_rename_missing.jde`、`std_t6_rte_fs_rename_to_dir.jde`、`std_t6_rte_io_read_invalid_utf8.jde`、`std_t6_rte_io_readall_invalid_utf8.jde`、`std_t6_rte_io_write_range.jde`、`std_t6_rte_io_write_type.jde`、`std_t6_rte_io_line_too_long.jde`、`std_t6_rte_io_readall_too_long.jde`。
- 脚本：`std_t6_check.ps1`（30 个检查组：7 个正例文本/字节、1 个 junction、7 个负例诊断精确序列、15 个运行期错误；临时目录建在 `$env:TEMP`，结束后删除）。
- 本 README。

---

## 2. 语义实现摘要

### 2.1 `std.fs` 新增（§6.2）

| API | host builtin（当前 id → 最终 id） | 实现要点 |
|---|---|---|
| `list_dir(path)` | 既有 `fs.list_dir`（id 3；行不变） | 既有 `j_fs_list_dir`：OS 枚举序、不含 `.`/`..`、裸名字、含隐藏项、条目名非法 UTF-8 整调用 `JR_ERR_INVALID_UTF8`、缺失/常规文件 `NOT_FOUND`。t6 仅接入前端，未改实现。 |
| `exists(path)` | 既有 `fs.exists`（id 4） | 既有 `j_fs_exists`：`stat` 跟随链接；缺失/悬空链接 false（非错误）；其它 OS 失败 IO；路径校验 BAD_ARG。未改实现。 |
| `is_dir(path)` | 既有 `fs.is_dir`（id 5） | 既有 `j_fs_is_dir`：同上，存在且是目录 true。未改实现。 |
| `is_file(path)` | 新 `fs.is_file`（65 → 39） | `j_fs_is_file`：路径校验 → `jpl_stat`（跟随链接）→ `exists && !is_dir`。 |
| `mkdir(path, recursive=false)` | 新 `fs.mkdir`（66 → 40） | `j_fs_mkdir`：`recursive=false` 单层 `CreateDirectoryW`/`mkdir(0777)`；父缺失 `NOT_FOUND`；目标已存在（文件或目录）`IO`。`recursive=true`：目标已存在目录 → 成功 no-op；目标已存在非目录 → `IO`；逐级创建缺失父目录（Win：`CreateDirectoryW` 遇 `ERROR_PATH_NOT_FOUND` 递归父前缀；POSIX：`mkdir` 遇 `ENOENT` 递归父前缀）；某级已存在文件 → `IO`；中途失败不保证回滚。`lower` 在调用点补 `false`。 |
| `remove(path)` | 新 `fs.remove`（67 → 41） | `j_fs_remove`：Win：`GetFileAttributesW` 有 `FILE_ATTRIBUTE_DIRECTORY` → `RemoveDirectoryW`（空目录/联接/目录符号链接本身），否则 `DeleteFileW`（符号链接本身）；找不到 → `NOT_FOUND`；非空目录/其它 → `IO`。POSIX：`lstat`，`S_ISDIR` → `rmdir`，否则 `unlink`（含悬空链接）。不递归。 |
| `rename(from, to)` | 新 `fs.rename`（68 → 42） | `j_fs_rename`：先校验两侧路径文本（任一非法 → `BAD_ARG`，OS 未动）；文本相同：源存在 → 成功 no-op，源缺失 → `NOT_FOUND`；Win 另用 volume serial + file index 判定同一项 → no-op。`from` 缺失 → `NOT_FOUND`。目标已存在（`stat` 跟随链接）：目标目录 → `IO`（任何来源都不覆盖目录）；目标非目录且 `from` 是目录 → `IO`；目标非目录且 `from` 是文件 → 覆盖。Win：`MoveFileExW(MOVEFILE_REPLACE_EXISTING)`（不带 `COPY_ALLOWED`）；POSIX：`rename(2)`；跨卷/设备 → `IO`；`to` 父目录缺失 → `NOT_FOUND`；POSIX 用 `lstat(from)` 判定源类型（符号链接按链接本身移动）。 |

路径语义：UTF-8 文本、按进程 CWD 解析、原样交 OS（不规范化）；五类非法路径（空/嵌入 NUL/非法 UTF-8/超 4096 字节等）→ `JR_ERR_BAD_ARG` → `HostBadArg`；不加 `\\?\`。

### 2.2 `std.env`（§7）

| API | host 规范名 | 说明 |
|---|---|---|
| `get(name)` | 既有 `proc.env`（id 11 → 最终不变） | 缺失 → `JV_NULL`（`String?`，`print` 为 `null`）；空值 → `""`（与缺失区分）；值非法 UTF-8 → `INVALID_UTF8`。未改实现。 |
| `has(name)` | 新 `proc.env_has`（69 → 43） | Win：`GetEnvironmentVariableW(name, NULL, 0)`（`got!=0`→true，`ERROR_SUCCESS` 的 0 → 空值存在 → true，`ERROR_ENVVAR_NOT_FOUND` → false，其它 → IO）；POSIX：`getenv(name)!=NULL`。不复制/物化值。名字非法（空/含 `=`/NUL/非法 UTF-8/超 4096）→ `BAD_ARG`。 |
| `get_or(name, default)` | 新 `proc.env_or`（70 → 44） | `j_process_env_or`：复用 `j_process_env`（同一名字校验/解码），缺失时 `j_string_new(default)`；存在（含空值）返回值。 |
| `args()` | 既有 `proc.args`（id 10） | 未改。 |

错误文本只含 builtin 名与类（如 `proc.env: bad-arg`），不含环境变量的值。

### 2.3 `std.io`（§8）

| API | host 规范名 | 说明 |
|---|---|---|
| `read_line()` | 新 `io.read_line`（75 → 94） | `j_io_read_line`：从共享 `stdin` 逐字节读到 `\n` 或 EOF。`\n` 被消费；若紧邻 `\n` 之前是 `\r`，二者一起去掉（CRLF）；EOF 未终止的最后一行原样返回（**保留**末尾 `\r`），下次调用返回 `null`；空输入立即 `null`；单独 `"\n"` → `""`。保留嵌入 NUL 与多字节标量。行内容 > `J_STDIO_MAX_LINE_BYTES`(16 MiB) → `RANGE`（已读部分被消费）；非法 UTF-8 → `INVALID_UTF8`（行已消费）；IO 错 → `IO`。 |
| `read_all()` | 新 `io.read_all`（76 → 95） | `j_io_read_all`：读剩余全部字节；> 16 MiB → `RANGE`；非法 UTF-8 → `INVALID_UTF8`；空 → `""`；**不做**换行/CRLF 转换，保留 NUL。 |
| `read_all_bytes()` | 新 `io.read_all_bytes`（77 → 96） | `j_io_read_all_bytes`：读剩余全部原始字节为 `Array[int]`（元素 `JV_INT` 0..255），不做 UTF-8 校验；> 16 MiB → `RANGE`；空 → `[]`。 |
| `write(s)` / `flush()` | 既有 `stdout.write`(6) / `stdout.flush`(7) | 未改行为（同一 sink 通道与 flush）。 |
| `write_err(s)` / `flush_err()` | 既有 `stderr.write`(8) / `stderr.flush`(9) | 未改行为。 |
| `write_line(s)` | 新 `io.write_line`（71 → 90） | 先 `j_io_write_stdout(s)`，再写 `"\n"` 一字节；任一步失败原样返回（HostIO 等）。 |
| `write_err_line(s)` | 新 `io.write_err_line`（72 → 91） | 同上，stderr 通道。 |
| `write_bytes(bytes)` | 新 `io.write_bytes`（73 → 92） | `host_dispatch` 先**整体**校验数组：非数组 → `BAD_TAG`；元素非 int（含动态）→ `BAD_ARG`；元素越界（<0 或 >255，含 BigInt 不 fits）→ `RANGE`；**校验全部通过后才写**，任一失败不写任何字节。随后 `j_io_write_stdout_bytes` 原始字节写（不翻译）。空数组 → 成功且不写。 |
| `write_err_bytes(bytes)` | 新 `io.write_err_bytes`（74 → 93） | 同上，stderr 通道。 |

stdin 共享：三个读函数都读同一个 `stdin` 字节流（C `FILE*`），先 `_setmode(_fileno(stdin), _O_BINARY)`（Windows，首次读时，进程内一次）；POSIX 无操作。
Windows 二进制输出：`j_io_write_stdout_bytes` / `j_io_write_stderr_bytes` 在**首次非空 raw 写之前** `fflush` 对应流并 `_setmode(..., _O_BINARY)`（进程内 sticky）；空数组/零字节不触发切换。若注入了 `j_io_set_*_sink`（测试），直接调用 sink，不动真实流模式。
说明：`jadeer.exe` / `vm_runner.c` / `jbc_tool.c` 启动时已对 stdout/stderr `_setmode(_O_BINARY)`，所以 `jadeer run` 下文本写本来就不翻译 CRLF；平台层的切换在其它嵌入者（未预先切二进制）下才实际起作用。对 `std.io` 的“不翻译/原始字节”语义一致。

### 2.4 `std.time`（§9）

`unix_ms()` → 既有 `time.unix_ms`（id 13，`j_time_unix_ms`）；`monotonic_ms()` → 既有 `time.monotonic_ms`（id 12，`j_time_monotonic_ms`）。均返回 `int`（`JV_INT`/BigInt 统一语言 int；t3 小整数立即数不影响语义）。未改实现；正例断言 2024..2100 窗口与非递减（含 200 次循环）。

---

## 3. host 表与编译器接入细节

- 新增 13 行（当前表尾、顺序 = 枚举顺序 = thunk 顺序）：
  `fs.is_file`(1)、`fs.mkdir`(2)、`fs.remove`(1)、`fs.rename`(2)、`proc.env_has`(1)、`proc.env_or`(2)、`io.write_line`(1)、`io.write_err_line`(1)、`io.write_bytes`(1)、`io.write_err_bytes`(1)、`io.read_line`(0)、`io.read_all`(0)、`io.read_all_bytes`(0)；caps：前 4 个 `J_HOST_CAP_FS`，2 个 `PROC`，7 个 `IO`；`variadic=false`。
- 追加后 `J_HOST_BUILTIN_COUNT=77`、`J_HOST_CLASS_COUNT=9`、`J_HOST_REGISTRY_SLOTS=86`；`j_host_core_table[77]` 与 `host_thunk_table[77]` 有编译期并行断言。
- 复用的既有 host 行（只加进 `host_builtin_arity`，不改实现）：`fs.list_dir`(3,1)、`fs.exists`(4,1)、`fs.is_dir`(5,1)、`stdout.write`(6,1)、`stdout.flush`(7,0)、`stderr.write`(8,1)、`stderr.flush`(9,0)、`proc.args`(10,0)、`proc.env`(11,1)、`time.monotonic_ms`(12,0)、`time.unix_ms`(13,0)；`fs.read_text`(1,1)、`fs.write_text`(2,2) 原已在表内。`std.fs.read_bytes/write_bytes` 仍走专用 HIR 节点（`fs.read_bytes`/`fs.write_bytes` 行 16/15，不变）。
- 调用点默认参数仅 `mkdir` 的尾参：`std.fs.mkdir(path)` → lower 追加 `false` 字面量，emitter 看到 arity 2；`mkdir(path, true)` 原样。静态类型检查由 sema 的 `Function` 类型 `params=[String,bool], required_params=1` 完成；keyword → `UnknownKeywordArgument`，spread → `InvalidSpreadArgument`，out → `InvalidOutArgument`。
- 旧 `.jbc` 字节兼容：编译期只新增分支/名字表项，不触碰旧 lowering 输出；验证见 §4（16 个单文件 + 2 个项目全部 SAME，candidate 自编译 fixed point）。

---

## 4. 验证证据（本机 Windows x64，Release runtime + t6 candidate）

candidate 构建（旧 seed `build/selfhost/stage1.jbc` → 新 candidate，~44 s）：

```
runtime-native\out\build\x64-Release\jadeer-vm.exe build\selfhost\stage1.jbc --entry main ^
  --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- ^
  compiler/src/main.jde --emit-jbc build/t6/candidate.jbc --sema-root compiler/src
```
→ `1,304,060 B`，SHA-256 `FBB97814735CA2D8CD1F52AB7A8C3D92715F1CAD6D454246B167CCB8D91DE819`。
用 candidate 再编译 `compiler/src/main.jde` 得 `build/t6/candidate_stage2.jbc`：**字节完全相同**（fixed point）。

| 验证 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc`（VS2022 vcvars64） | 通过（无 error） |
| 旧 seed `jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | `check ok`（43.8 s，bootstrap-safe） |
| `ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure -j 4` | **36/36 通过**（新增 `test_std_fs_io`，531 checks；`test_host_builtins` 77 行名单） |
| `powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\std_t6_check.ps1 -Stage1 build\t6\candidate.jbc` | **PASS（30 checks）**：7 个正例字节精确、1 个 junction、7 个负例诊断精确序列、15 个运行期错误 |
| t4 回归 `range_for_t4_check.ps1 -Stage1 build\t6\candidate.jbc` | PASS（10 positive / 14 negative / 4 runtime-error） |
| t5 回归 `str_methods_t5_check.ps1 -Stage1 build\t6\candidate.jbc` | PASS（7 positive / 5 negative / 3 runtime-error） |
| 旧编译器基准 vs candidate：16 个单文件 `.jbc`（`jbc_smoke`、`jbc_while`、`jbc_fs_bytes`、`jbc_class_ctor`、`jbc_class_inherit`、`jbc_containers_frontend`、`jbc_container_dict`、`jbc_container_set`、`jbc_container_tuple`、`jbc_enum`、`jbc_phase2_std`、`jbc_phase2_utf8_float`、`jbc_phase2_ops`、`closures_t2_l22_capture_for_loop_variable_per_iteration`、`exc_t3_finally_matrix_pos`、`batch1_t2_flow_pos`） | **16/16 SHA-256 SAME** |
| 项目模式 `call_t3_project`、`gen_t2_project`（`--sema-root` 各自目录）旧 vs 新 | **2/2 SAME**，均 rc=0 |
| `jadeer-jbc validate build/selfhost/stage{1,2,3}.jbc` | 全部 `valid` |
| `scripts/test-jadeer-cli.ps1`（`-Stage1 candidate`） | **ALL 844 assertions passed** |
| `scripts/test-jadeer-project-commands.ps1` | **RESULT PASS** |
| 独立测试 `x64-Release-independent` 重建；`test_rnj_registry/call/format/error` | 重建通过；**4/4 通过**（77 行名单） |
| `x64-Debug-host-builtins-independent` `test_hbi_gc`（77 行名单） | `hbi gc OK (27294 checks)`，rc=0 |
| `test_std_fs_io.exe` 单独运行 | `all 531 checks passed` |
| Windows junction 实测（`mklink /J`，`std_t6_fs_pos_junction.jde`） | 查询跟随链接；`list_dir`/`read_text` 经链接可见目标；`remove`/`rename` 只作用于链接自身，目标 `target/inside.txt` 保留 |

---

## 5. 偏差 / errata（明确记录）

1. **std 模块函数的诊断 code 沿用既有族**：新 `std.fs`/`std.env`/`std.io`/`std.time` 函数与基线既有
   `std.fs.read_text` 等一样是普通 `Function` 符号，类型/个数错误由既有函数调用检查产生
   **`CallArgType` / `CallArity`**（不是内建构造/内建方法用的 `CallArgumentType` / `CallArgumentCount`）。
   已用旧 seed 对基线 `std.fs.read_text` 验证输出为 `CallArgType`/`CallArity`，故保持既有模板，不新造
   第二套诊断。负例脚本按实际输出精确断言（§4）；`NullableAccess`、`CallArgumentType`（`len(String?)`）、
   `UnknownKeywordArgument`、`InvalidSpreadArgument`、`InvalidOutArgument`、`UnresolvedImportName` 照既有语义。
2. **host 行临时顺序**：见抬头“给 t10 的重排提示”。当前 65–77、77 rows / 86 slots；最终 Appendix A
   39–44 + 90–96。C 测试硬编码名单已按当前顺序更新到 77（重排时需同步到 96 / 105）。
3. **环境空值仅 POSIX 可实测**：Windows 环境块/`SetEnvironmentVariable` 不能承载空值（空串即删除），
   因此“空值存在且≠缺失”的断言在 `test_std_fs_io.c` 中用 `#if !defined(_WIN32)` 条件编译（POSIX `setenv(name,"",1)`）；
   Windows 上 `has(空值名)` 的实现走 `GetEnvironmentVariableW` 的 `ERROR_SUCCESS` 分支（空值存在→true），
   但本机无法用常规环境 API 造出该状态，故未在 Windows“实测空值”。`get` 对空值返回 `""` 的既有行为不变。
4. **stdout/stderr 文本模式**：`jadeer.exe` 系工具启动时已设 `_O_BINARY`，所以在 `jadeer run` 下看不到
   Windows 文本模式 CRLF 翻译（t6 前就如此）。`std.io` 的“raw 不翻译”由平台层保证；若未来有嵌入者不预先
   切二进制，`j_io_write_*_bytes` 的 flush+`_setmode` 会按契约顺序切换（切换后文本写同样按二进制，不再翻译）。
5. **POSIX 路径**：`platform.c` 的 POSIX 实现（`mkdir`/`rmdir`/`unlink`/`lstat`/`stat`/`rename`/`getenv`/`fgetc`/`fread`）
   与 C 测试的 POSIX 分支已写出并按契约设计，但**本机是 Windows，未编译/运行 POSIX 变体**；POSIX 符号链接
   （链接本身 remove/rename、悬空链接、`is_dir`/`is_file` 跟随）与 16MiB 边界依赖 Linux/macOS CI 实测。
   建议 t8/t9 在 POSIX 跑一遍 `test_std_fs_io` + `std_t6_check.ps1`（PowerShell Core 环境需把脚本里 `cmd /c`
   重定向改为等价的 shell 重定向/或直接依赖 C 测试；脚本当前是 Windows 运行器）。
6. **Windows 长路径/保留名/ADS/尾随点空格/大小写**：按契约冻结记录交给 OS；未加 `\\?\`。未做长路径特测。
7. **符号链接/junction**：Windows 实测了 junction（`remove`/`rename` 只动链接、查询跟随）；Windows 文件/目录
   符号链接需权限、未实测（实现走 `GetFileAttributesW` + `DeleteFileW`/`RemoveDirectoryW`，悬空 reparse
   point 走 fallback）。POSIX 符号链接见上条。
8. **`rename` 同一项判定**：文本相同（源存在→成功；源缺失→`NOT_FOUND`）；Windows 另按
   volume serial + file index 判同一项；POSIX 由 `rename(2)` 自身对同 inode 的 no-op 语义保证（无额外 pre-check）。
   目标目录 pre-check 在 OS 调用之前（POSIX `stat(to)`；Win `jpl_win_stat_wide`），不承诺 TOCTOU 事务性。
9. **`remove` 路径本身是“悬空链接”**：POSIX `lstat` + `unlink` 直接成功；Windows 走
   `GetFileAttributesW` 失败后的 `DeleteFileW`/`RemoveDirectoryW` fallback（目标不存在时 `NOT_FOUND`）。
   该 Windows 悬空链接分支未在本机造例实测。
10. **`read_line` 的 16 MiB 边界**：上限按“去掉被剥离的换行（CR/LF）后的行内容字节数”计；恰好
    16 MiB 内容允许（LF 或 CRLF 结尾都允许），16 MiB+1 内容 → `HostRange`；超限时已读字节被消费、后续
    未定义（不保证可继续）。`read_all`/`read_all_bytes` 恰好 16 MiB 允许、16 MiB+1 → `HostRange`。
11. **未改契约范围外内容**：未动 `docs/`、`runtime/crates/`（Rust oracle）、`build/selfhost/` 镜像、
    `benchmark/`。旧 `jadeer run` / `jadeer build` 行为与 `.jbc` 字节不变（§4 证据）。

---

## 6. 给 t8 / t9 / t10 的交接

- **t8（独立验证）**：重跑 §4 的候选构建、ctest（36）、`std_t6_check.ps1`、t4/t5 脚本、字节抽样、
  CLI/project-commands 脚本、candidate 自编译；如条件允许在 POSIX 跑 `test_std_fs_io`（含 `#if` 的
  symlink/env 空值分支）与较大的 `read_line`/`read_all` 边界；可对 `std.fs`/`std.env`/`std.io` 输出做
  独立 oracle 复核诊断（注意 §5.1 的既有 `CallArity`/`CallArgType` 族）。
- **t9**：可补充 README/契约对照（`docs/` 不在本 attempt 范围）；§5 的偏差是否接受由 captain/审核裁定。
- **t10**：按 Appendix A 重排 host 表（本报告抬头），同步把 `J_HOST_BUILTIN_COUNT`/`J_HOST_REGISTRY_SLOTS`
  与五个 C 测试（`test_host_builtins.c`、`rnj_check.h`、`test_rnj_registry.c`、`test_rnj_gc.c`、
  `test_hbi_gc.c`）的名单/断言从 77/86 改到 96/105；`host_builtin_arity`/lower/sema 只按名字，不需要随行号改。
  重排后重跑 §4 全部验证。
