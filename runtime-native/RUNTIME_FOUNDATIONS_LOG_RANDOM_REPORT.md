# Runtime Foundations t5 — `std.log` 与 `std.random` 实现报告

> 任务：t5「实现：std.log + std.random」
> 执行：util-dev（attempt 1）
> 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` §6 / §7 / §12.6 L / §12.7 R / §2 / §9 / §10 / 附录 A 130–148 / 附录 B / 附录 C
> 基线提交：`33b8407`（工作区另含 t1 契约、t2 std.json、t3 std.process、t4 std.path/std.fs 改动）
> 日期：2026-12-26

## 1. 范围与修改文件（全部 in-scope；append-only）

完成后：**148 builtins / 9 classes / 157 registry slots**，`J_HOST_ABI_VERSION == 1`，无新
`JTag`/`JObjKind`/`JOp`/`JResult`/Host 异常类/`.jbc` 版本/记录/opcode。旧 100 行 + t2/t3/t4
的 29 行 host 描述符逐字段未改（见 §7 指纹）；旧 32 个 std 函数、旧 11 个 `std.fs` API、旧
fixtures、旧 `.jbc`、tracked `build/selfhost/**`（stage1 仍 1,378,183 B / SHA-256
`225e678e…c215e301`）、`docs/`、`runtime/crates/`、`benchmark/` 未改。

| 文件 | 改动 |
|---|---|
| `runtime-native/src/rtf_log.h`（**新增**，62 行） | std.log 内部层接口：`rtf_log_dispatch(op,args,out)`、`rtf_log_state_release(JState*)`、白盒 UTC 格式化 `rtf_log_format_utc(int64_t, char[25])`、测试钩子 `rtf_log_live_count/max_handle`；`RtfLogOp` 枚举（= id−130）；非密码学声明 |
| `runtime-native/src/rtf_log.c`（**新增**，580 行） | logger 表（JState 所有，懒创建默认 logger=1）、句柄单调分配/永不复用/close 幂等、6 阈值名、5 记录级别、stdout/stderr/file sink、记录拼装（UTC 时间戳 + 大写级别 + module/- + 原文 message + 紧凑 JSON fields + LF）、file 追加二进制 + 每记录 `fflush`、错误映射（BAD_ARG/NOT_FOUND/RANGE/UNSERIALIZABLE/IO）、JState 析构关闭所有文件 sink |
| `runtime-native/src/rtf_random.h`（**新增**，55 行） | std.random 内部层接口：`rtf_random_dispatch(op,args,out)`、白盒 `rtf_rng_seed_u64 / rtf_rng_next_u64 / rtf_rng_below_u64 / rtf_rng_int_low64`；`RtfRandomOp`（= id−140）；**非密码学（非 CSPRNG）强制声明** |
| `runtime-native/src/rtf_random.c`（**新增**，379 行） | SplitMix64 播种 + xoshiro256**（逐位按 §7.1/附录 C）；区间/拒绝采样 `threshold=(2^64−bound) mod bound`、bound∈[1,2^64]、span 任意精度减法、二进制 53 位 float、最高位 bool、同引用 choice、原地 Fisher–Yates shuffle、JState 级 32B 状态 + seeded 标志、OS 熵首播/randomize、任何错误不改状态 |
| `runtime-native/include/jadeer_rt.h` | 末尾追加 `J_HOST_CAP_RANDOM (1u<<11)`、`J_HOST_CAP_LOG (1u<<12)`、`J_LOG_MAX_LOGGERS 64`；旧宏逐字未动 |
| `runtime-native/src/runtime_internal.h` | `J_HOST_BUILTIN_COUNT 129u→148u`、注释追加 130..148 行段；`struct JState` **尾部追加** `struct RtfLogState* rtf_log; uint64_t rtf_rng_state[4]; uint8_t rtf_rng_seeded;`（既有字段/偏移未动） |
| `runtime-native/src/host_builtins.c` | 追加 `HB_LOG_DEFAULT_LOGGER..HB_LOG_CLOSE`（130..139）、`HB_RANDOM_SEED..HB_RANDOM_SHUFFLE`（140..148）枚举；`j_host_core_table[148]` 追加 19 行；`host_dispatch` 追加 19 个 case（转调 `rtf_log_dispatch` / `rtf_random_dispatch`）；thunk 129..147；`host_thunk_table[148]`；新增内部共享函数 `rtf_json_compact_text`（log fields 与 `json.stringify` 共用同一 writer/限制） |
| `runtime-native/src/host_builtins.h` | `j_host_core_table[148]` 声明与注释追加；`rtf_json_compact_text` 内部声明 |
| `runtime-native/src/gc.c` | `j_rt_free` 开头调用 `rtf_log_state_release(s)`（关闭仍打开的文件 sink、释放 logger 表） |
| `runtime-native/CMakeLists.txt` | 库源追加 `src/rtf_log.c`、`src/rtf_random.c`；新增 `test_rtf_log`、`test_rtf_random` 目标/CTest 注册 |
| `runtime-native/tests/independent/CMakeLists.txt`、`tests/host-builtins-independent/CMakeLists.txt`、`tests/jbc-tool-independent/CMakeLists.txt`、`tests/vm-runner-independent/CMakeLists.txt` | 源列表追加 `../../src/rtf_log.c`、`../../src/rtf_random.c`（4 个独立套件全部同步） |
| `compiler/src/sema/sema.jde` | `standard_module_function_type` 新增 `"std.log"`（10 签名：`log` required=4、`trace..error` required=2、`fields` 为 `Dictionary[String, any]?`）与 `"std.random"`（9 签名）；`is_standard_signature_module` 追加两模块 |
| `compiler/src/hir/lower.jde` | 标准模块白名单 + `collect_std_imports` known 名（log 10 / random 9）；`std_full_param_count`（log=5、trace..error=3）；`std_default_literal`（`log.log@4`、`trace..error@2` → null）；19 个 builtin_name / type_name 映射（`choice`→`any`、`next_float`→`float`、`next_bool`→`bool` 等） |
| `compiler/src/bytecode/emitter.jde` | `host_builtin_arity`：log.default_logger 0、create 3、set_level 2、log 5、trace..error 3、close 1；random.seed 1、randomize/next_u64/next_float/next_bool 0、next_int 1、next_range 2、choice/shuffle 1 |
| `runtime-native/tests/test_rtf_log.c`（**新增**，约 1650 行，**200 checks**，Win/Linux 同数） | C 白盒：registry anchors、UTC 格式化（epoch/负 ms/闰日/年 0000 夹取/年 10000+/INT64 极值）、默认 logger 惰性/阈值/sink、记录逐字节（module `-`、空 message、NUL/换行/UTF-8 原样、fields 插入序/嵌套/转义/DAG/空字典）、5×6 阈值矩阵、级别/句柄/路径文本校验、句柄单调/不复用/幂等 close/close(1)、64-live 上限、file sink（追加/预存内容保留/LF/每记录 flush/两个 logger 同一路径/Unicode 路径/JState 析构关闭）、sink 写失败→HostIO 后 logger 仍可用、两 JState 隔离、GC stress（成功+失败+1000 条记录+大 fields）、10000 条记录重复（表不增长）、记录时间戳与 wall clock 窗口（±1s）一致 |
| `runtime-native/tests/test_rtf_random.c`（**新增**，约 1440 行，**1510 checks**，Win/Linux 同数） | C 白盒：registry anchors、§7.5 全部确定性向量（state4、u64×8×3 种子、int10、float 位模式、bool×16、choice、shuffle、混合序列、next_int(7)、next_range(−3,4)）、负/回绕种子、bound/range 边界（1、2^64−1、2^64、2^64+1、span 2^64、>2^64 操作数、负 lo）、错误不改状态、参数错不播种、choice/shuffle 语义（空/单元素不消耗、单元素 choice 消耗一次、同引用、原地/别名、100 元素冻结排列）、隐式首播、`randomize` 复现、两 JState 隔离、GC stress（大 BigInt、1000 元素 shuffle、next_int(2^64−1)、失败路径）、拒绝采样白盒、均匀性 smoke（20000 抽样固定种子宽区间）、小数组 shuffle 覆盖 |
| `compiler/fixtures/runtime_foundations/check_log.ps1`（**新增**，177 行） | 语言夹具驱动（`-Stage1`/`-Jadeer`；`$env:TEMP` 自清理；**22 checks**：7 正例 + 11 运行期错误 + 4 编译期负例）；正例将 24 字符时间戳归一为 `<TS>` 后逐字节比较 stdout/stderr |
| `compiler/fixtures/runtime_foundations/check_random.ps1`（**新增**，136 行） | 同上，**15 checks**：4 正例 + 7 运行期错误 + 4 编译期负例 |
| `compiler/fixtures/runtime_foundations/log/*.jde`（**新增 22 个**） | 7 正例：`log_pos_levels`（默认 logger 5 级 + 显式 log）、`log_pos_defaults`（缺省 null）、`log_pos_file`（file sink 追加/LF/Unicode/多 logger）、`log_pos_fields`（JSON 字段/转义/DAG/空字典/`-`/空 message）、`log_pos_lifecycle`（句柄时序/close 幂等/close(1)）、`log_pos_alias`（全别名）、`log_pos_sinks`（stdout/stderr/阈值）；11 运行期错误：`log_rte_badarg_handle / badlevel / badsink / create_level / close_unknown / unserializable / cycle / fields_depth / logger_limit / notfound / io`；4 编译期负例：`log_neg_import_unknown / wildcard / namespace / call_shapes` |
| `compiler/fixtures/runtime_foundations/random/*.jde`（**新增 15 个**） | 4 正例：`random_pos_vectors`（§7.5 全向量经 host 行 + 负/回绕种子）、`random_pos_bounds`（域/边界/复位）、`random_pos_choice_shuffle`（引用/原地/小数组/100 元素冻结排列）、`random_pos_randomize`（返回种子可复现）；7 运行期错误：`random_rte_int_zero / int_negative / int_too_big / range_equal / range_reversed / range_span / choice_empty`；4 编译期负例：`random_neg_import_unknown / wildcard / namespace / call_shapes`（含 Array[int] 参数静态 `CallArgType`） |
| 锚点测试（仅计数/名册/新行，旧行原样）：`tests/test_host_builtins.c`、`tests/test_collection_methods.c`、`tests/test_signal.c`、`tests/test_rtf_json.c`、`tests/test_rtf_process.c`、`tests/test_rtf_path.c`、`tests/test_rtf_fs_ext.c`、`tests/host-builtins-independent/test_hbi_gc.c`、`tests/independent/rnj_check.h`、`tests/independent/test_rnj_gc.c`、`tests/independent/test_rnj_registry.c` | 129→148 / 138→157；`k_builtin_*`、`want[]`、`names[]`、`handles[]` 追加 log.* 10 行 + random.* 9 行；`J_HOST_CAP_LOG/RANDOM` 静态断言。`test_rtf_json/process/path/fs_ext.c` 只改计数断言与注释（各 batch 名册保持自身行数不变） |
| `runtime-native/RUNTIME_FOUNDATIONS_LOG_RANDOM_REPORT.md` | 本报告 |

**out-of-scope 零改动**：`docs/`（工作区新出现的 docs 文件属其他队友，不是本任务产物）、
`runtime/crates/`、`build/selfhost/`、`benchmark/`、旧 fixtures、旧 `.jbc`。

## 2. API / 签名对照（附录 B，ids 130..148）

| id | builtin | 导出 | 签名（Jadeer） | required | 缺省 | lower `type_name` | caps |
|---|---|---|---|---|---|---|---|
| 130 | `log.default_logger` | `std.log.default_logger` | `default_logger()` | 0 | — | `int` | LOG |
| 131 | `log.create` | `std.log.create` | `create(sink: String, path: String, level: String)` | 3 | — | `int` | LOG |
| 132 | `log.set_level` | `std.log.set_level` | `set_level(logger: int, level: String)` | 2 | — | `void` | LOG |
| 133 | `log.log` | `std.log.log` | `log(logger: int, level: String, module: String, message: String, fields: Dictionary[String, any]?)` | 4 | `null` | `void` | LOG |
| 134–138 | `log.trace/debug/info/warn/error` | 同左 | `(module: String, message: String, fields: Dictionary[String, any]?)` | 2 | `null` | `void` | LOG |
| 139 | `log.close` | `std.log.close` | `close(logger: int)` | 1 | — | `void` | LOG |
| 140 | `random.seed` | `std.random.seed` | `seed(seed: int)` | 1 | — | `void` | RANDOM |
| 141 | `random.randomize` | `std.random.randomize` | `randomize()` | 0 | — | `int` | RANDOM |
| 142 | `random.next_u64` | `std.random.next_u64` | `next_u64()` | 0 | — | `int` | RANDOM |
| 143 | `random.next_int` | `std.random.next_int` | `next_int(bound: int)` | 1 | — | `int` | RANDOM |
| 144 | `random.next_range` | `std.random.next_range` | `next_range(lo: int, hi: int)` | 2 | — | `int` | RANDOM |
| 145 | `random.next_float` | `std.random.next_float` | `next_float()` | 0 | — | `float` | RANDOM |
| 146 | `random.next_bool` | `std.random.next_bool` | `next_bool()` | 0 | — | `bool` | RANDOM |
| 147 | `random.choice` | `std.random.choice` | `choice(xs: Array[any])` | 1 | — | `any` | RANDOM |
| 148 | `random.shuffle` | `std.random.shuffle` | `shuffle(xs: Array[any])` | 1 | — | `void` | RANDOM |

全部 positional-only（`param_names` 空）、`variadic=false`、单一 host 行；`log.*` 的 `fields`
与 `trace..error` 的 `fields` 由 lower 在调用点补 `null` 字面量；`handler` 的 `type_name`
逐字符按附录 B（`void`/`int`/`float`/`bool`/`any`）。

## 3. `std.log` 实现要点（契约 §6）

### 3.1 形态与状态
- 形态：host builtin 合成模块（`rtf_log.c`），无 `Logger` 类；logger = 正 int 句柄。
- 状态：每 JState 一个懒分配的 `RtfLogState`（`JState.rtf_log`，`calloc`；`j_rt_free` →
  `rtf_log_state_release` 关闭仍打开的文件 sink 并释放）。无进程级 static 可变状态；两个 JState
  的句柄表/计数器/默认 logger 完全独立（C 测试两状态隔离）。
- 槽位记录 `{handle, sink, threshold, FILE*}`；`handle==0` 表示空槽。`max_handle` 单调递增
  （int64；实际不可能回绕），**关闭后句柄永不复用**；`live` 计未关闭 logger 数（含默认若未关闭）。

### 3.2 默认 logger 与句柄（§6.3）
- 任一 `log.*` 调用（含 `default_logger()`、失败的调用）首次进入即懒创建默认 logger：句柄 1、
  sink `stderr`、阈值 `info`、`live=1`。`default_logger()` 恒返回 `1`（即使已 close）；没有重置 API。
- `create` 按 `2,3,4,…` 分配（`++max_handle`）；`close` 释放槽位但不回收句柄号。
- 无効句柄（≤0、未知、大于最大已分配、已关闭）→ `BAD_ARG`；`close` 对**已关闭**但已分配的句柄
  是幂等 no-op；对未知/≤0 → `BAD_ARG`。int 超出 int64 的句柄 → 视作“大于最大号” → `BAD_ARG`
  （`j_value_to_i64` 失败即 BAD_ARG，不会回绕）。
- 存活上限 `J_LOG_MAX_LOGGERS=64`：`live>=64` 时 `create` → `RANGE`（`log.create: range`，不分配
  句柄/不打开文件）；close 释放名额，下一次 create 用新号（>=65）。
- `close` 文件 sink：`fflush` + `fclose` 都尝试；任一失败 → `IO`，但槽位/句柄照常标记关闭。
  stdout/stderr 只注销句柄，不关闭进程标准流。`close` 成功路径幂等。

### 3.3 级别与过滤（§6.4）
- 名字精确小写：`trace(0) < debug(1) < info(2) < warn(3) < error(4)`；`off` 仅阈值（rank 5）。
  无别名/大小写折叠；`set_level` 与 `create` 的 level 接受 6 名，`log.log` 的 level 只接受 5 个
  记录级别（`"off"` → `BAD_ARG`）。
- 输出条件 `threshold != off && rank(level) >= rank(threshold)`。
- **过滤先于格式化**：先校验句柄有效性与 level 字符串，再判阈值；被过滤则直接返回 OK，
  不读时钟、不序列化 fields、不写任何字节（坏 fields 也不报错）。
- 阈值立即生效；不按模块/采样/字段过滤。

### 3.4 sink（§6.5）
- `sink` 必须精确为 `stdout`/`stderr`/`file`；stdout/stderr 的 `path` 必须为 `""`（非空 →
  `BAD_ARG`）；file 的 `path` 过共享 `rtf_fs_text_ok`（空/NUL/>4096 → `BAD_ARG`）。
- stdout/stderr：调用既有 `j_io_write_stdout/j_io_write_stderr`（与 print/std.io 同一 sink/
  注入 hook），**每条记录一次调用**传完整字节（含结尾 LF）；不自动 flush。
- file：`"ab"` 二进制追加（存在保留原内容、不存在创建、不建父目录、不截断、不轮转）；Windows
  用 `_wfsopen(wpath, L"ab", _SH_DENYNO)`（UTF-8→UTF-16 `MB_ERR_INVALID_CHARS` 后 W API；
  `_SH_DENYNO` 允许多个 logger 同时打开同一路径各自追加），POSIX 用 `fopen(..., "ab")`；
  每条记录 `fwrite` 全量循环 + `fflush`；失败 → `IO` 且 `clearerr`（logger 保持打开，可再尝试）。
- 打开失败：errno/GetLastError 的 “不存在” 族（ENOENT / ERROR_FILE_NOT_FOUND /
  ERROR_PATH_NOT_FOUND）→ `NOT_FOUND`；其他（权限/目录/文件名过长等）→ `IO`。
- 打开前做纯参数校验；校验通过后才检查 64 上限、才做 OS 侧打开。

### 3.5 记录格式与时间（§6.6）
- 字节：`<ts> <LEVEL> <module 或 "-">: <message><suffix>\n`；
  `<ts>` 恰 24 ASCII：`YYYY-MM-DDTHH:MM:SS.mmmZ`（UTC、proleptic Gregorian、不依赖时区/locale，
  手写 `snprintf` 整数格式化）；每条记录只取一次时钟（`j_time_unix_ms()`）。
- 年 <0000 → `0000-01-01T00:00:00.000Z`；年 >9999 → `9999-12-31T23:59:59.999Z`（夹取）。
  负数 unix_ms 用 floor 拆分秒/毫秒（毫秒非负余数），Hinnant `civil_from_days` 逆映射也可在
  测试中还原 epoch（`ts_to_epoch_ms`）。
- `<LEVEL>`：`TRACE/DEBUG/INFO/WARN/ERROR` 大写、不补空格。字段间各一个 ASCII 空格；
  `module` 空 → `-`；`module`/`message` 原样字节（可空、可换行、可 NUL、UTF-8 原样，不转义）；
  以恰好一个 `0x0A` 收尾（message 自带换行也再加一个）。无 BOM、无 CR（file sink 恒 LF；
  stdout/stderr 继承 CRT 文本模式的可能 CRLF）。
- `<fields-suffix>`：fields 为 `null` 或**空字典** → 无；否则 = 一个空格 + 紧凑 JSON（严格复用
  `json.stringify` 的 `json_write_value` writer：插入序、转义/数字规则、嵌套、DAG 共享允许、
  环 → `UNSERIALIZABLE`、深度 >128 或输出 >64 MiB → `RANGE`、非 String 键 → `UNSERIALIZABLE`）。
  共享入口 `rtf_json_compact_text` 与 `json.stringify` 用同一 `JsonOut` 限制。fields 检查/格式化
  在写出任何字节之前完成；失败不改 logger 状态、不写 sink。
- 失败消息：完全由 host bridge 以 `<invoked builtin>: <code-name>` 生成（`log.trace:…` 等按
  实际调用行）。错误文案不含 message/fields 内容。

### 3.6 错误映射（§6.8）逐项实现
`BAD_ARG`（坏句柄/级别/ sink/ path）、`NOT_FOUND`（文件父目录缺失）、`IO`（打开/写/flush/close
失败）、`RANGE`（64 上限、fields 超深/超大）、`UNSERIALIZABLE`（fields 非 JSON 值/环/非串键/
非有限 float）。被过滤记录不是错误。动态擦除导致的参数 tag 不符走内部 `BAD_TAG`（静态类型
正确不触发）；`log.log` 的 fields 动态非 dict/non-null 也为 `BAD_TAG`（非 Host 类）。

### 3.7 非目标
按 §6.10：无 Logger 类/自定义格式/JSON-lines/本地时区/颜色/自动模块名/轮转/异步/多 sink/
flush API/reset_default 等。

## 4. `std.random` 实现要点（契约 §7）

- 算法逐位按 §7.1/附录 C：`rotl`、SplitMix64 播种（`s[i]=splitmix_next`，i=0..3，state 后丢弃）、
  xoshiro256** `next_u64`（`rotl(s1*5,7)*9`、`t=s1<<17`、五步异或 + `rotl(s3,45)`）。全部
  `uint64_t` 无符号回绕（无有符号溢出/UB）；无字节序重解释（仅整数运算）。静态断言
  `sizeof(double)==8`。
- 状态：`JState.rtf_rng_state[4]` + `JState.rtf_rng_seeded`（calloc 零初始化=未播种）；每 JState
  一个全局生成器；无进程 static；无 Random 类/句柄/多流。
- `seed(seed:int)`：任意 int → 低 64 位二补数（`rtf_rng_int_low64`：JV_INT 直接截断；JV_BIGINT
  取低位 limb，负数取负）→ 4 状态字；`seeded=true`；从不失败。
- `randomize()` / 隐式首播：读 8 字节 OS CSPRNG 熵（Windows `rand_s` 两次拼成 64 位小端；
  POSIX `getrandom`，失败回退 `/dev/urandom`），小端解释为 uint64 → 与 `seed(s)` 等价播种并
  返回 s（非负 int，>INT64_MAX 为 BigInt）。OS 熵失败 → `IO`，状态不变（未播种仍未播种）。
  首个需要随机性的调用（next_*、非空 choice、长度≥2 shuffle）才触发隐式首播；参数错误、空
  choice、长度≤1 shuffle 不触发。
- `next_u64`：返回 U()（0..2^64−1 完整非负 int；>INT64_MAX 为 JV_BIGINT）。消耗 1。
- `next_int(bound)`：合法 `1 ≤ bound ≤ 2^64`（2^64 以 3-limb `1,0,0` 识别为特例：直接一次
  next_u64；否则 `bound` 为 1..2^64−1）。`threshold=(2^64−bound) mod bound`；循环抽 x，`x>=threshold`
  返 `x mod bound`，否则重抽。bound=1 消耗一次返回 0；bound=2^64 等价 next_u64。越界（≤0 或
  >2^64）→ `RANGE`，不播种/不消耗/不改状态。
- `next_range(lo,hi)`：任意精度 `span=hi−lo`（`j_bigint_sub`，结果 root 后检查）；合法
  `1 ≤ span ≤ 2^64`；返回 `lo + next_int(span)`（`j_bigint_add`，数学整数，lo 可为负/超 int64；
  结果超 int64 为 BigInt）；否则 `RANGE`。
- `next_float()`：`(double)(U() >> 11) * (1.0/9007199254740992.0)`（2^-53，binary64 精确）；
  [0,1) 永不为 1.0；消耗 1。
- `next_bool()`：`(U() >> 63) != 0`；消耗 1。
- `choice(xs)`：`xs: Array[any]`；`len==0` → `RANGE`（不播种/不消耗）；否则 `i=next_int(len)`
  （n≥1，n==1 也消耗）→ `j_array_get` 同引用返回；不改数组。
- `shuffle(xs)`：n≤1 直接 OK 返回（不播种/不消耗/不改）；否则 `i=n−1..1`：`j=next_int(i+1)`，
  交换 `JArray.items[i]` 与 `items[j]`（原地；不重分配/复制/改对象身份）。`j_array_get` 身份/
  别名测试通过。
- 错误不改状态（参数校验/范围检查在 ensure_seeded/抽取前）；`next_int` 拒绝采样丢弃的输出推进
  状态属正常消耗。返回 `*out` 只在 JR_OK 写（`BAD_TAG`/`ARITY` 内部通道 `*out` 不动）。
- GC：结果 int 可分配 BigInt（normal form：≤INT64_MAX 为 JV_INT，否则 canonical JV_BIGINT）；
  next_range 的 span/rv root 后加；choice 返回入参数组成员（数组由 VM root）；shuffle 纯交换。
  GC stress 下向量/大值/1000 元素 shuffle/next_int(2^64−1) 均通过。
- 平台一致：Windows x64 与 Linux gcc15 上 `test_rtf_random` 全部向量一致（同一 C 源码/断言）。
- 非目标：按 §7.9（无 Random 实例/多流/jump/CSPRNG/任意精度范围/加权 choice 等）。

### 4.1 安全边界（**强制**）
`std.random` 是**统计伪随机**，**不是密码学安全 PRNG（CSPRNG）**。xoshiro256** 输出可预测
（足够输出可恢复状态），SplitMix64 播种不增加不可预测性；无前向/后向保密。**不得**用于密钥
生成/派生、密码/口令、令牌/session id、nonce/IV/盐、签名/加密随机性、认证/授权决定、抽奖
防作弊等任何安全场景；需要密码学随机请用 OS CSPRNG（不在本库）。默认 OS 熵首播只保证初始种子
不可预测，不使输出成为 CSPRNG；`randomize()` 返回值泄露种子（可复现、设计如此，不得当秘密）。
该声明写在 `rtf_random.h` / `rtf_random.c` 文件头、语言夹具注释、本报告与测试注释中；无任何
密码学 API 或承诺。

## 5. 验证证据（本机 Windows x64 Release + WSL Ubuntu gcc 15.2）

| 门禁 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | **exit 0**；库/工具无新增警告 |
| `runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | **check ok: compiler\src\main.jde**，exit 0（旧 seed 编译新编译器源码） |
| 旧 seed → candidate（临时目录，不写 `build/selfhost`）：`jadeer-vm build\selfhost\stage1.jbc --entry main … -- compiler\src\main.jde --emit-jbc <tmp>\candidate_t5_final.jbc --sema-root compiler\src` | exit 0；**1,399,284 B**；SHA-256 `513A739DA9E6DC3C861E75CD10D3F0F44004F07D1932F3F00CD24CF66FA57479`；两次构建同字节；`jadeer-jbc validate` **exit 0** |
| 新语言夹具（candidate 镜像）`check_log.ps1` | **PASS (22 checks)**：7 正例 + 11 运行期错误 + 4 编译期负例 |
| 新语言夹具（candidate 镜像）`check_random.ps1` | **PASS (15 checks)**：4 正例 + 7 运行期错误 + 4 编译期负例 |
| 回归夹具（同一 candidate）`check_json.ps1` / `check_process.ps1` / `check_path_fs.ps1` | **PASS 20 / 19 / 20 checks** |
| `cmake --build runtime-native\out\build\x64-Release` + `ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure` | **44/44 passed**（含 `test_rtf_log` 200 checks、`test_rtf_random` 1510 checks） |
| 4 个独立套件（fresh `x64-Debug-t5-{independent,host-builtins-independent,jbc-tool-independent,vm-runner-independent}`，Ninja/Debug，重 build + ctest） | **65 / 4 / 5 / 5 passed**（100%；新源已链接；148/157 锚点） |
| WSL gcc 15.2（`runtime-native/out/build/posix-t3` 重新 configure）：`test_rtf_log` / `test_rtf_random` | **200 / 1510 checks passed** |
| WSL ctest 子集 `test_rtf_log|test_rtf_random|test_rtf_json|test_rtf_process|test_rtf_path|test_rtf_fs_ext|test_host_builtins|test_collection_methods|test_signal` | **9/9 passed** |
| WSL 语言夹具（POSIX `jadeer` + candidate）：4 个 `random_pos_*`、7 个 `log_pos_*` | 全部 exit 0，打印 `…: ok`；POSIX RTE 首行与 Windows 相同（bad-arg/io/not-found/range/unserializable） |
| 旧固定点：`build/selfhost/stage1.jbc` | SHA-256 `225E678E81FE6BA4A57AAD63A0A34AAB6ABDE37E8CEB16062CB2A0E8C215E301`（1,378,183 B）**未变**；`git status -- build/selfhost` 空 |

Host 表指纹（§D.2 规范化 `id|name|arity|variadic|caps` + LF + SHA-256）：
- id 1..148：**`9665cfed1d7fd7bd50a2ba0d568a3f348974f0dae1b60cbefcef8ebf69751bf9`** ✅（= 契约 D.2）
- id 1..129 前缀：`000f82641bd9126747a9f62e1143b6095d6463a559deac3926afc0d293080a2a`（= t4 指纹，
  证明旧行 append-only 未动）

C 测试覆盖对照：L-01..L-16（含 L-15 的 10000 条）、R-01..R-17（R-08 均匀性 smoke、R-10 小数组
覆盖、R-13 错误不改状态、R-14 stress、R-16 POSIX 实跑、R-17 声明）与 G-05/G-06/G-07 的 log/
random 部分均已有断言；其余组（JSON/process/path/fs 全量）延续 t2–t4 测试并在本次 ctest 全绿。

## 6. 与契约的偏差 / 疑点 / 限制（请在审核时确认，不改语义）

1. **Windows 熵源用 UCRT `rand_s`**（文档语义为 OS 熵 `RtlGenRandom` 的 CRT 包装；两次 32 位
   调用按小端合成 64 位）而不是直接 `BCryptGenRandom`：为避免新增 `bcrypt.lib` 链接依赖
   （根 CMake 与 4 个独立套件都未链接它）。`rand_s` 每 32 位来自 OS CSPRNG；声明仍为
   “OS 熵”，但确切的 Win32 API 不同（契约 §7.3 允许“等”）。
2. **`log.create` 参数校验与 64 上限的先后**：契约未冻结二者同时触发时的优先级；实现先做纯
   参数校验（sink/level/path → `BAD_ARG`）再检查容量（→`RANGE`）。满员时传坏参数得到 `BAD_ARG`；
   若审核期望 `RANGE` 优先，请 errata 明示（仅影响错误类别选择，不影响成功语义）。
3. **POSIX 的 ENOTDIR 映射**：`fopen` 因“路径组件是普通文件”失败（ENOTDIR）映射 `IO`；只有
   ENOENT 映射 `NOT_FOUND`。Windows 上 CRT 对 `file\child` 可能给 ENOENT/PATH_NOT_FOUND，
   因此该极边缘输入在 Windows 可能报 `not-found`、POSIX 报 `io`。契约只明确“父目录不存在 →
   not-found；打开失败（权限/路径类型等）→ io”，实现即按此直译。
4. **`log.log` 的 fields 动态擦除为非 dict/non-null**：因形参静态为
   `Dictionary[String, any]?`，该情况走内部 `BAD_TAG`（非 Host 类）；静态正确程序不触发。
   非 String 键（动态可达）按契约 §6.7 → `UNSERIALIZABLE`（C 测试覆盖）。
5. **file sink 写失败后 `clearerr`**：契约说“logger 保持打开（之后仍可尝试写）”；实现失败后
   清流错误标志以便后续重试，但已经写出的部分字节按契约可能保留。未单独注入 file fwrite
   失败（C 测试以注入 sink 覆盖写失败 `HostIO` 路径与重试成功；file 路径覆盖打开失败/
   不存在/close 失败语义的结构）。
6. **`_wfsopen(..., _SH_DENYNO)`** 是 Windows 文件共享的实现选择（保证“同一路径可被多个
   logger 同时打开”）；POSIX `fopen("ab")` 天然共享。不改变契约冻结的字节/模式。
7. **新增内部接口（非公共 ABI）**：`rtf_json_compact_text`（`host_builtins.h`，log 与 JSON 共用
   writer）；`rtf_log_live_count`/`rtf_log_max_handle`（C 白盒测试钩子）；
   `rtf_rng_*`（白盒向量测试）。均不在 `jadeer_rt.h` 公共 API 中，不影响旧程序/ABI。
8. **`JState` 布局**：仅在**尾部**追加 3 个字段（`rtf_log`、`rtf_rng_state[4]`、
   `rtf_rng_seeded`）；上下文结构体 `sizeof(JState)` 变大，但既有字段偏移未动（契约 §2.1 允许）。
9. **既有注释/计数**：`test_rtf_*` 头注释与 `test_signal.c` 的打印标签按当前计数改为 148/9/157
   （非行为断言）；`rtf_log.c` 的 `docs` 引用只写契约 §号，未改 docs。
10. **fields 输出 64 MiB 上限**：log 直接复用 `json.stringify` 的 writer/`J_JSON_MAX_OUTPUT_BYTES`
    检查（该上限由既有 JSON 测试覆盖），t5 的 log C 测试直接覆盖了 depth>128 → `log.info: range`
    与 unserializable→`UNSERIALIZABLE`；构造 >64 MiB fields 的端到端 log 记录未在 t5 单独跑
    （t6 可补；同一代码路径）。
11. **旧 review-t4 独立构建目录**（`runtime-native/out/build/x64-Debug-review-t4-*`）在本机是
    早前遗留的**过期对象缓存**（同源重建前即存在部分测试失败，failing 于未改动的 bigint 断言）；
    本任务以**全新** `x64-Debug-t5-*` 目录重建并运行 4 个独立套件得到 65/4/5/5 全绿；未改任何
    旧行为断言。若 t6/t7 用旧缓存目录请 `--clean-first` 或新建目录。

## 7. 交接（给 t6 独立验证 / t7 GLM 5.4 审核 / t8 集成）

- 工作区状态：`148 builtins / 9 classes / 157 slots`，ABI 1；旧 129 行前缀指纹不变；旧
  `build/selfhost/**` 225E… 未变；`docs/`、`runtime/crates/`、`benchmark/` 未改。
- 新增源码：`src/rtf_log.c/.h`、`src/rtf_random.c/.h`（根 `CMakeLists` 与 4 个独立套件均已加入）。
- 新增测试目标：`test_rtf_log`、`test_rtf_random`（CTest 注册）；新语言夹具/脚本见 §1。
- 夹具脚本参数沿用：`-Stage1 <candidate.jbc> -Jadeer <jadeer.exe>`；candidate 镜像用
  `jadeer-vm build\selfhost\stage1.jbc … --emit-jbc <tmp>` 生成（不要写 `build/selfhost`）。
- t6 建议重点：ASan/Debug fresh 构建；`test_rtf_log`/`test_rtf_random` 的 `j_gc_set_stress`
  路径；C 层 `rtf_log_live_count` 等白盒钩子只读；POSIX 复跑（gcc 15 已验证）；`log.create`
  的 64 上限、`next_int` 拒绝采样（可用白盒 state `{1,0,0,0}`）与 `next_range` span=2^64。
- t8：重新生成三级固定点（旧 seed→新），记录 previous seed = `225e678e…`；新哈希在 t8 决定。

---

*本报告由 t5 attempt 1（util-dev）生成；`std.log`/`std.random` 行为以
`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` §6/§7 为准。*
