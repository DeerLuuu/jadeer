# Runtime Foundations t2 — std.json 实现报告

> 任务：t2「实现：std.json（解析/序列化/错误/限制/测试）」
> 执行：json-dev（attempt 1）
> 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md`（v1.0 FROZEN，2026-12-25，§3 / 附录 A / 附录 B / §12.2）
> 日期：2026-12-25
> 基线提交：`33b8407cd8119f9cce1d5ff0751bb7775c653396`（工作区仅含 t1 的 docs 契约）

## 1. 范围与修改文件（全部 in-scope；append-only）

**host 表 append-only**：12 行 id 101..112（`json.parse`..`json.as_object`），旧 100 行逐字不动
（规范指纹核验见 §6）。完成后计数 **112 builtins / 9 classes / 121 registry slots**，
`J_HOST_ABI_VERSION = 1`（不变），无新 JTag/JObjKind/JOp/JResult/Host 类/异常类/`.jbc` 记录。

| 文件 | 改动 |
|---|---|
| `runtime-native/include/jadeer_rt.h` | 追加 `J_HOST_CAP_JSON (1u<<9)`；追加 5 个冻结 limits：`J_JSON_MAX_INPUT_BYTES (1<<24)`、`J_JSON_MAX_OUTPUT_BYTES (1<<26)`、`J_JSON_MAX_DEPTH 128`、`J_JSON_MAX_INT_DIGITS 10000`、`J_JSON_MAX_NUMBER_BYTES 65536`；旧宏逐字不动 |
| `runtime-native/src/host_builtins.h` | `j_host_core_table[100]` → `[112]`；注释追加 ids 101..112 行清单 |
| `runtime-native/src/runtime_internal.h` | `J_HOST_BUILTIN_COUNT 100u` → `112u`；注释追加 JSON 行清单（未新增 JState 字段——json 无每状态状态） |
| `runtime-native/src/host_builtins.c` | HB 枚举追加 `HB_JSON_PARSE(100)`..`HB_JSON_AS_OBJECT(111)`；`j_host_core_table` 追加 12 行；追加 §"Runtime Foundations std.json" 实现段（解析器/序列化器/kind/访问器，复用既有 `HostBuf`/`host_float_kind`/`host_format_f64`/`j_bigint_*` 基础设施）；dispatch 追加 12 个 case；thunk 100..111 与 `host_thunk_table[112]`；静态断言不变（thunk 表 ⇄ core 表尺寸由既有断言守护） |
| `runtime-native/CMakeLists.txt` | 追加 `test_rtf_json` 目标（add_executable/add_test/W4）；未新增库源文件（JSON 实现位于 `host_builtins.c` 追加段，故 4 个独立套件 CMake 无源列表改动） |
| `runtime-native/tests/test_rtf_json.c` | **新增**：C 白盒测试（13 组，405 断言；见 §4） |
| `compiler/src/sema/sema.jde` | `standard_module_function_type` 追加 `"std.json"` 分支（12 签名，`as_object` 手工构造 `Dictionary[String, any]`）；`is_standard_signature_module` 追加 `"std.json"` |
| `compiler/src/hir/lower.jde` | `collect_std_imports` 模块白名单 + `std.json` 12 个已知名；调用映射 12 分支（`builtin_name` + 附录 B `type_name` 逐字符一致）；新增可复用缺省实参构造器 `make_int_literal`/`make_null_literal`/`make_string_literal` 与表驱动补全 `std_full_param_count`/`std_default_literal`/`std_fill_default_args`（t2 只注册 `json.stringify_pretty` full=2、缺省 int 2；t3/t4/t5 按附录 B 追加各自表项即可）；`std.fs` 的 `mkdir` 特例保持原样不走新表（旧行为零变化） |
| `compiler/src/bytecode/emitter.jde` | `host_builtin_arity` 追加 12 名（json.* 11 个 arity 1、`json.stringify_pretty` arity 2）；发射路径复用既有 HOST_BUILTIN+JO_CALL 模板 |
| `compiler/fixtures/runtime_foundations/json/*.jde` | **新增** 16 个语言夹具（7 正 / 9 运行期错） |
| `compiler/fixtures/runtime_foundations/json_neg_*.jde`、`check_json.ps1` | **新增**：4 个编译期负例夹具 + 驱动脚本（`-Stage1`/`-Jadeer` 参数，仿 `std_t6_check.ps1`；临时目录自清理；脚本含 UTF-8 BOM） |
| `runtime-native/RUNTIME_FOUNDATIONS_JSON_REPORT.md` | 本报告 |

**out-of-scope 零改动**：`docs/`（t1 契约文件保持 untracked 原样）、`runtime/crates/`、`build/selfhost/`
（tracked stage1 SHA 复核仍为 `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`）、
`benchmark/`、旧 fixtures、旧 `.jbc`。

## 2. API/签名对照（附录 B 全 12 行）

| host id | std.json 导出 | 形参 | required | lower `type_name` | 缺省 |
|---|---|---|---|---|---|
| 101 | `parse` | `text: String` | 1 | `any` | — |
| 102 | `is_valid` | `text: String` | 1 | `bool` | — |
| 103 | `stringify` | `value: any` | 1 | `String` | — |
| 104 | `stringify_pretty` | `value: any, indent: int` | 1 | `String` | `2` |
| 105 | `kind` | `value: any` | 1 | `String` | — |
| 106 | `is_null` | `value: any` | 1 | `bool` | — |
| 107 | `as_bool` | `value: any` | 1 | `bool` | — |
| 108 | `as_int` | `value: any` | 1 | `int` | — |
| 109 | `as_float` | `value: any` | 1 | `float` | — |
| 110 | `as_string` | `value: any` | 1 | `String` | — |
| 111 | `as_array` | `value: any` | 1 | `Array[any]`（同引用） | — |
| 112 | `as_object` | `value: any` | 1 | `Dictionary[String, any]`（同引用） | — |

## 3. 实现要点（对契约的逐条落实）

- **值模型**：object = `JDict`（全 String 键）、array = `JArray`、string = `JString`、
  int = int 家族（`JV_INT`/`JV_BIGINT`）、float = `JV_FLOAT`、bool/null = immediates。
  `parse` 返回 `any`；`as_array`/`as_object` 返回**同一引用**（测试以改树观察验证）。
- **parse**：RFC 8259 严格子集；四空白字节；byte-0 单个 BOM 跳过；`\uXXXX` 恰 4 hex 位、
  高代理必须立即配低代理（拆开/单独/尾随非代理一律 bad-arg）、`\u0000` → 嵌入 NUL；
  未转义 C0 控制字符非法；重复键 = 后值覆盖、首位置保留（`j_dict_put` 语义）；
  深度计数容器 +1（空容器也计），>128 → range；输入 >16 MiB → range；整数 token
  >10000 位 → range；数字 token >65536 字节 → range；float 正确舍入（CRT strtod，
  进程不调用 setlocale，C locale 小数点 `.`；与既有 `conv.float` 同一口径），
  舍入为 ±∞ → range，下溢到 ±0 保留符号；整数走 `j_bigint_parse`（任意精度、
  `-0` → int 0）。
- **is_valid**：与 parse 共享同一解析器（`validate_only` 模式：不构造 JString/JDict/JArray、
  不产 `*out`），接受集与 parse 严格一致；语法/限制失败 → false，不抛 Host 错。
- **stringify / stringify_pretty**：转义表按 §3.6.2（`\" \\ \b \f \n \r \t`、其余 C0 →
  小写 `\u00xx`、`/` 与非 ASCII 原样）；数字文本 = int 规范十进制 / float 用
  `host_format_f64`（与 `String(float)` 逐字节相同，NaN/±Inf → unserializable）；
  pretty 缩进 1..8（越界 range，检查先于遍历）、LF only、无尾随换行、空容器单行；
  深度 >128 → range；结果 >64 MiB → range（带 cap 的动态缓冲，超限即失败，
  不产部分串）；环检测用当前路径容器指针集合（线性扫描，深度 ≤128），
  环优先于深度，DAG 共享允许。
- **错误通道**：全部走既有桥（`<builtin>: <code-name>`）；`as_*` 失败 = bad-arg；
  `as_float` int→binary64 用 `j_bigint_to_double`（最近偶数舍入），±∞ → range。
- **GC 纪律**：parse 构建期间容器/键/值全程 root 栈保护（`j_root_mark/push/restore`）；
  stringify 只读遍历 + 末尾单次 `j_string_new`；失败路径不写 `*out`（桥把
  BAD_ARG/RANGE/UNSERIALIZABLE 包成 throwable 后写 `*out`，BAD_TAG/ARITY 内部通道
  不写——C 测试分别断言）。
- **bootstrap**：`compiler/src` 不引用任何新 std 函数（只扩展表/映射），旧 seed
  （tracked stage1 225E…）可直接编译新源码；`stringify_pretty` 缺省注入在 lower
  调用点补 `HirIntLiteral(2)`，host 行恒见完整 arity 2。

## 4. 测试与门禁结果（原始摘要）

**C 白盒** `runtime-native/tests/test_rtf_json.c`（CTest 名 `test_rtf_json`，13 组 405 断言）：
registry anchors（12 行 id/名/arity/caps + 计数 112/9/121 + ABI 1 + caps/limits 静态断言）、
value model（kind 8 值全谱、as_* 取回、同引用改树观察、BigInt 精确、非 String 键字典
kind="other"）、identity（双 parse 不同容器、stringify 不改入参）、syntax corpus
（46 负例全 `json.parse: bad-arg` 且 is_valid=false；26 正例全过且 is_valid=true）、
ws/BOM 位置矩阵、escapes/代理对（含 `\uD83D\uDE00`/`\uD834\uDD1E`/小写 hex/原始
CJK/emoji/U+2028/U+007F/键内 NUL）、numbers（20 条 parse→stringify 逐字节、
位精确 float 往返、-0/-0.0、下溢保留符号、10000 位 int、100 位 int、as_float
最近偶数舍入）、keys/order（重复键/转义等价键/插序）、stringify exact（转义表
逐字节、raw 透传、contract §3.6.6 pretty 示例 + indent 1/2/4/8）、stringify errors
（NaN/±Inf/Set/Tuple/类实例/bytecode fn/非 String 键/自环字典/自环数组/环优先于深度/
DAG 允许/深度 128↔129/indent 0/9/-1/huge/16 MiB±1/10000↔10001 位/65536↔65537
token/64 MiB+1 输出）、accessors（contract §3.9 全部 bad-arg 消息、`*out` 纪律、
ARITY/BAD_TAG 内部通道）、roundtrip（18 文档 `stringify(parse(x))` 不动点）、
GC stress（auto GC + stress 全开：解析/访问器/stringify/pretty/is_valid/失败路径/
30 轮 churn/200k 元素数组/第二 JState 隔离）。

运行结果：
- x64-Release：`rtf_json: all groups passed (405 checks)`，1.44 s（含 16 MiB parse、
  200k 元素数组、64 MiB 输出上限拒绝——J-20 规模全部在秒级内完成）
- x64-Debug：同上 1.82 s，全部通过
- ASan（`x64-Debug-asan-t6-signal` 配置，`/fsanitize=address`）：405 checks 全过，
  无溢出/泄漏报告

**CTest 汇总**：
- 根 x64-Release：39/39 PASS（含新 `test_rtf_json` 与更新锚点后的
  `test_host_builtins`/`test_signal`/`test_collection_methods`）
- 根 x64-Debug：39/39 PASS
- `tests/independent`（x64-Debug，VS 生成器 `-C Debug`）：65/65 PASS
- `tests/host-builtins-independent`：4/4 PASS；`tests/jbc-tool-independent`：5/5 PASS；
  `tests/vm-runner-independent`：5/5 PASS（三者的表锚点已更新到 112/121）

**语言夹具** `check_json.ps1 -Stage1 <candidate>`：**20/20 PASS**
（7 正例逐字节 stdout；9 运行期错：exit 1 + 首行
`Uncaught HostBadArg: json.parse: bad-arg` / `Uncaught HostRange: json.parse: range` /
`Uncaught HostBadArg: json.as_int: bad-arg` / `Uncaught HostBadArg: json.as_object: bad-arg` /
`Uncaught HostUnserializable: json.stringify: unserializable`（×2）/
`Uncaught HostRange: json.stringify: range` / `Uncaught HostRange: json.stringify_pretty: range`；
4 编译期负例：`4:22 UnresolvedImportName`、`3:1 UnresolvedImportName`（wildcard）、
`3:1 UnsupportedSemanticFeature(StdNamespace)`、call-shapes 10 诊断序列
`CallArity|CallArity|UnknownKeywordArgument|CallArgType|CallArgType|InvalidTypeTest(is int)|
InvalidTypeTest(as Array[any])|CallArity|CallArity|CallArity`）。

**旧夹具回归（用候选镜像编译运行）**：`std_t6_check.ps1` 30/30 PASS、
`str_methods_t5_check.ps1` 全 PASS、`range_for_t4_check.ps1` 全 PASS —— 旧 std API
行为零变化。

**bootstrap/门禁（附录 D.1）**：
1. `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc`
   exit 0，无新增警告（test 目标的 C4127/C4702 为既有常量断言/不可达 return 的
   既有警告，仅因计数常量更新而数值不变地复现；库/工具目标无任何警告）。
2. `jadeer.exe check compiler\src\main.jde --sema-root compiler\src` exit 0。
3. 候选镜像（旧 seed 编译新源码）：
   `jadeer-vm build\selfhost\stage1.jbc … -- compiler\src\main.jde --emit-jbc
   <tmp>\candidate.jbc` exit 0，1,385,001 B，
   SHA-256 `F845F9AA6BF5BAFEF76D138B97F48D12F324DDE9879C07B128F95F989085718D`；
   `jadeer-jbc validate` exit 0；**候选再编译自身 → candidate2 字节相等
   （stabilized）**；tracked `build/selfhost/stage1.jbc` 仍为 225E…（t2 期间未动）。

## 5. 锚点计数与指纹（附录 D.2）

- 计数：`J_HOST_BUILTIN_COUNT=112u`、`J_HOST_CLASS_COUNT=9u`、
  `J_HOST_REGISTRY_SLOTS=121u`、ABI 1 —— 与 §0/D.4 的 t2 期望一致。
- 整表规范指纹（`id|name|arity|variadic|caps`，LF，SHA-256）：
  id 1..112 = `1b552c6ae9820344f466c4ab0da8d94844104500b15c7ed42f40c418b67c5a1d`
  （= 契约 D.2 "t2 完成 id 1..112" 期望值，逐字一致）。
- 旧 100 行前缀指纹 = `d40bc08d320b1fbf08246522bdc95bff42004f3970b51420f5022d2c4a9992ed`
  （= D.2 基线期望值，旧行逐字未动）。

## 6. GC stress / 性能

- GC stress（C 层 `j_gc_set_stress(true)` + auto GC on）：成功/失败路径、16 MiB 规模、
  200k 元素、30 轮 churn、双 JState —— 无悬挂/崩溃/丢元素；`*out` 纪律成立。
- 性能（J-20 烟测，x64-Release，i9 级桌面单线程）：整组 C 测试 1.44 s（其中 16 MiB
  parse、200k 元素数组 parse+stringify、10000 位整数、is_valid 同规模语料全部在内）；
  无 O(n²) 拷贝（HostBuf 均摊倍增、容器 root 栈 O(1) mark/restore）。t6 将独立复测。

## 7. 已知限制 / 偏差 / 疑点（无 blocker）

1. **JSON float 解析用 CRT `strtod`**（与既有 `conv.float` 同一路径）。进程从不调用
   `setlocale`，CRT 处于 "C" locale（小数点恒 `.`），满足契约"locale 无关"的可观察
   要求；`1e400`→Inf 由位模式判定 → range，`1e-400`→±0.0 保留符号。契约允许
   "可临时切 C locale 或用 _l/手写定点"；本实现选择"依赖进程默认 C locale（且从不
   改变）"，与基线行为完全一致。已报告 captain/architect，如 t6/t7 认为需要 `_l`
   形式可独立小改（`_strtod_l`/`strtod_l`），不影响表/签名/字节码。
2. **`json.parse` 深度递归实现**：递归深度有界 ≤128（契约 §2.6 允许），每层帧小。
3. **`as_int` 对 NULL BigInt 句柄**（运行期不可达的防御态）返回 bad-arg；
   `stringify` 对 NULL BigInt 句柄走内部 BAD_TAG 通道（与 `print.render` 的既有
   防御口径一致）。
4. **夹具语言层 `len(String)` 语义**：夹具断言沿用语言现状（标量计数）。这属于既有
   `str.len` 行为（契约 §1.7/既有 std 面），本批未改；JSON 层对"字节长度"的所有
   契约断言都在 C 层以 `j_string_len`（字节）验证。
5. 语言层 `print(obj[k])` 直写的既有 emitter 边界（契约 F-07）未触碰；夹具全部经
   中间 `any` 局部规避。
6. 契约缺口：无（§3 全部条款逐条实现，未发现矛盾）。

## 8. 交接给 t3（std.process）

- host 行已落至 **id 112**；下一个 id 从 **113**（`proc.run`/`proc.run_bytes`）开始追加；
  完成后计数 **114/123**。
- caps：`J_HOST_CAP_JSON=(1u<<9)` 已加；t3 复用既有 `J_HOST_CAP_PROC`，**不要**再加
  新 caps 位（`J_HOST_CAP_PATH/RANDOM/LOG` 留给 t4/t5）。
- limits：`J_JSON_*` 5 个已加在 `include/jadeer_rt.h`（RN-J 区、`JHostBuiltinSet` 之后）；
  t3 的 6 个 `J_PROC_*` 按同节追加。
- lower 缺省实参泛化已就绪：t3 只需在 `std_full_param_count`/`std_default_literal`
  两张小表里各加 `proc.run`/`proc.run_bytes`（full=5、缺省 `null,null,null,0`，
  `make_null_literal`/`make_int_literal` 已存在），调用点无需改动。
- sema/emitter/锚点的追加模板与 t2 相同（sema 分支 + `is_standard_signature_module`
  + lower 白名单/映射 + emitter arity + `test_signal.c`/`test_host_builtins.c`/
  `test_collection_methods.c`/`rnj_check.h`/`test_rnj_registry.c`/`test_rnj_gc.c`/
  `test_hbi_gc.c` 的计数与名册锚点 → 114/123；`host_builtins.h`/`runtime_internal.h`
  的计数常量）。
- 独立套件构建提示：4 个独立套件目录是 VS 多配置生成器，ctest 需 `-C Debug`。
- 本批新增文件清单（勿遗漏 CMake）：无新库 .c；新测试 `test_rtf_json.c` 已注册
  根 CTest；fixtures 在 `compiler/fixtures/runtime_foundations/`（check_json.ps1 +
  json/ 子目录）。
