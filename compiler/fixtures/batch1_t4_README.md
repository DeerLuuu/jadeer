# Batch 1 t4 实现报告：`print(float/容器)`、类型转换、数学内建与 `assert`

任务：t4（builtins-dev）。依据：`docs/JADEER_LANGUAGE_BATCH1_CONTRACT.md` §6 / §7 / §9（D-02/D-03/D-04、B1–B9）。
按 captain 的单 stage 流程：**只用旧 seed `build/selfhost/stage1.jbc` 编译一次当前 `compiler/src` 得到候选镜像**；
不做三级固定点（留给 t9 统一重建）。本文件是 t4 的落盘报告（docs/ 不在 t4 写入范围）。

## 1. 改动文件

### 1.1 编译器（`compiler/src/`）

| 文件 | 改动 |
|---|---|
| `compiler/src/sema/sema.jde` | §6 全部静态检查：`assert(cond,msg?)`（1..2 位置实参；keyword/spread/out 只报其自身错误且不再报 count/类型，`UnknownKeywordArgument`/`InvalidSpreadArgument`/`InvalidOutArgument`；cond 恰为 `bool`、msg 恰为 `String`，nullable 渲染为 `nullable`，call/arg span）；`int/float/bool/String`（恰好 1 位置实参，`CallArgumentCount` span=call、`found=len(call.args)`；允许类型表与 §6.3.1 完全一致；`CallArgumentType` span=实参）；`abs`（int/float、同型返回）；`min/max`（≥2、全 int 或全 float、同型要求、首处不一致报 `expects arguments of the same type`）。print 的 sema 行为保持既有（不支持类型仍由 emitter 报 EmitError，§6.2.4）。 |
| `compiler/src/hir/lower.jde` | builtin 调用的 HIR 返回类型：`abs`/`min`/`max` 取首实参 HIR 类型（int/float；否则回退 int），转换仍为 int/float/bool/String；`assert`/print 仍为 void/既有。 |
| `compiler/src/bytecode/emitter.jde` | ① `print_type_supported` 扩为 §6.2.1 的递归集合 P（`T?`、`Array[E]`、`Set[E]`、`Dictionary[K,V]`、`Tuple[E…]`/`Tuple[E,...]`/`Tuple[]`，嵌套括号/逗号解析）；旧类型发射分支逐字节不变，新类型实参发射 `LOAD_CONST print.render` + expr + `JO_CALL 1`。② `int/float/bool/String` → `conv.int/conv.float/conv.bool/conv.string`；`abs/min/max` → `num.abs/num.min/num.max`（按序实参 + `JO_CALL n`）。③ `assert` 控制流：cond 求值一次 → `JUMP_IF_FALSE` 失败块；成功路径压 null；失败块 `assert.fail` 在下、`"assertion failed"` 或 `"assertion failed: " + msg` 在上 → `JO_CALL 1`。④ 函数行号表：仅含 assert/转换内建调用的函数设置 flags.bit1 并写 `code_len` 个行号（`HirStmt/HirExpr.span.start_line` 跟踪，assert/转换 CALL 前强制为整个调用的起始行），使 `at <fn>:<line>` 精确；不含这些内建的函数 flags=0、不写行号表（旧镜像字节不变）。⑤ 新增 `from ..lexer.token import Span` 以让 oracle 解析 `Span.start_line` 字段。 |
| `compiler/src/ast/ast.jde`、`parser/parser.jde`、`hir/hir.jde`、`hir/link.jde`、`sema/project.jde` | **未改**（t2/t3 的改动保留在工作树，不是 t4 改动）。 |

### 1.2 native 运行时（`runtime-native/`）

| 文件 | 改动 |
|---|---|
| `runtime-native/src/host_builtins.c` | 追加 9 个 core builtin（id 27..35，见 §2）与 `AssertionError` Host 类（index 8）；thunk 表 35 项；`host_call` 对 `JR_ERR_THROWN` 直接透传（`assert.fail` 不走 `host_throw`）；新增：Rust `{:?}` 等价 f64 最短往返格式化（`printf("%.*e")` 求最短精度 + `strtod` 位型回读 + 定点/科学计数排版，处理 ±0/±Inf/NaN/subnormal）、递归容器渲染（插入序、嵌套字符串 5 种转义、NUL/BEL 等原样、Tuple 单元素逗号、空 Set `set()`、深度 >1024 `<...>`）、`conv.*` 字符串语法（ASCII 空白、十进制/r/nan 语法、无下划线/十六进制、locale 无关）、`cvts`/`num.abs` 符号位清除、`num.min/max` 左折叠（不特判 NaN，等值保留先出现实参的值/位型）。 |
| `runtime-native/src/host_builtins.h` | 表/类数组声明 35 / 9；枚举追加 `JHOST_CLASS_ASSERTION_ERROR = 8`。 |
| `runtime-native/src/runtime_internal.h` | `J_HOST_BUILTIN_COUNT 26→35`、`J_HOST_CLASS_COUNT 8→9`（`J_HOST_REGISTRY_SLOTS` 自动 44）。 |
| `runtime-native/include/jadeer_rt.h` | 更新公开注释中的 35 builtin / AssertionError class 说明（签名/枚举未变，无新 opcode / JTag / jbc 布局）。 |
| `runtime-native/tests/test_host_builtins.c` | 期望表/计数同步 35/9/44；variadic 表；新增 `test_batch1_builtins()`（conv.*、num.*、print.render（float 特殊值/容器/转义/插入序）、assert.fail、错误 tag/arity，直接 C 桥调 Host builtin）。 |
| `runtime-native/tests/independent/{rnj_check.h,test_rnj_registry.c,test_rnj_gc.c}`、`runtime-native/tests/host-builtins-independent/test_hbi_gc.c` | 独立测试的期望表/计数同步（追加 9 行/1 类，variadic=true 对应 num.min/max）；未改测试语义。 |

> 注：`runtime-native/src/{gc.c,string.c,vm.c}` 的改动属于 t10 性能优化，不是 t4 改动（本任务未改它们）。

### 1.3 fixture / 测试脚本（按 captain 修订后的 in-scope）

| 文件 | 改动 |
|---|---|
| `compiler/fixtures/batch1_t4_*.jde`、`batch1_t4_project/` | 新增 t4 正/负/运行期失败 fixtures（§3）。 |
| `compiler/fixtures/neg_container_print.jde` | **errata**：原容器打印内容迁至正例 `batch1_t4_print_containers_pos.jde`；改为仍按 §6.2.4 emit 拒绝的负例（enum 值 `E.A` + 类实例 `C.new()`，保留一条容器 print 对照）。 |
| `compiler/fixtures/batch1_t4_print_containers_pos.jde` | 新增：原 `neg_container_print.jde` 的 `print((1,2))`/`print({"a":1})`/`print({1,2})` 正例（输出逐字节对齐 oracle）。 |
| `compiler/fixtures/diagnostics_json/emit_print_class.jde` | 新增：仍会 EmitError 的单文件负例（`print(C.new())`，1 条 EmitError，无 file/span，module=""）。 |
| `compiler/fixtures/diagnostics_json/emit_print_float.jde` | **内容未改**，语义由 emit 负例变为成功用例（print(float) 合法）。 |
| `tests/diagnostics_json/run_tests.py` | 单文件 emit 负例改用 `emit_print_class.jde`（message `'C'`）；新增 `test_single_print_float_now_supported`（文档 ok=true、`JBC: wrote`、产物运行 `1.5\n`）；determinism 与 pure-addition 列表改用新负例；项目 emit 错误用例 util 改为 class C，预期 message 带模块限定 `lib.util::C`。 |
| `tests/diagnostics_json/README.md` | 追加 “Batch 1 t4 更新” 小节；正常用例 24→25。 |
| `scripts/test-jadeer-cli.ps1` | C-10/C-21 的 emit 负例输入 `print(x: float)` 改为 `print(C.new())`（class C 定义在 main / proj util），断言改为 `print argument type 'C' is not supported`（C-21 为 `'lib.util::C'`）。断言数量/CLI 行为不变。**注意该文件必须保留 UTF-8 BOM**（PowerShell 5.1 中文常量），改动后已恢复 BOM。 |

## 2. Host 核心表追加（§6.6 逐项落实）

| id | 名称 | arity | variadic | caps |
|---|---|---|---|---|
| 27 | `conv.int` | 1 | false | `J_HOST_CAP_STR` |
| 28 | `conv.float` | 1 | false | `J_HOST_CAP_STR` |
| 29 | `conv.bool` | 1 | false | `J_HOST_CAP_STR` |
| 30 | `conv.string` | 1 | false | `J_HOST_CAP_STR` |
| 31 | `num.abs` | 1 | false | `J_HOST_CAP_NUM` |
| 32 | `num.min` | 2 | **true** | `J_HOST_CAP_NUM` |
| 33 | `num.max` | 2 | **true** | `J_HOST_CAP_NUM` |
| 34 | `print.render` | 1 | false | `J_HOST_CAP_STR` |
| 35 | `assert.fail` | 1 | false | `J_HOST_CAP_STR` |

Host 类：`j_host_class_names[9]` 末尾 `"AssertionError"`（index 8，基类 HostError）；`J_HOST_REGISTRY_SLOTS` 44。
`assert.fail` 用 `j_throwable_new(s, AssertionError, msg, null)` 返回 `JR_ERR_THROWN`，不走 `host_throw` 的固定文案。
无新 opcode、无 JTag 变更、无 `.jbc` 格式/版本变更、无新 cap 位。

## 3. 新增 fixtures 与期望

正例（`jadeer run`，exit 0，stdout 见下；所有产物 `jadeer-jbc validate` rc0）：

| fixture | 覆盖 / 期望 stdout |
|---|---|
| `batch1_t4_print_float_pos.jde` | §6.2.2 全向量（0.0/-0.0、1e15/1e16 边界、1e-4/1e-5、4.9e-324、max/min normal、1e999→inf、NaN、0.1+0.2 等，58 行）。输出与 oracle 的 `pr_floats1`/`fl_vec`/`fl_vec2`/`pr_float_sci`/`pr_float_inf` 向量逐字节一致（`1.0`, `0.0`, `-0.0`, `1000000000000000.0`, `1e16`, `1e-5`, `5e-324`, `1.7976931348623157e308`, `inf`, `-inf`, `NaN`, `0.30000000000000004`, …）。 |
| `batch1_t4_print_container_pos.jde` | 空 `[]`/`{}`/`set()`/`()`、`(7,)`、嵌套、字典更新保位、Set 去重保插入序、字符串 `\\`/`\'`/`\n`/`\r`/`\t` 转义与 `"`/NUL/BEL/非 ASCII 原样、nullable 容器/元素、容器内 float 特殊值、多实参混合、空 `print()`。共 34 行输出（如 `[1, 2, 3]`、`{'a': 1, 'b': 2}`、`{3, 1, 2, 0}`、`(1, 'a', 2.5)`、`['a\'b', 'c\\d', ...]`、`[1, null, 3]`、`{'xs': [1.0, -0.0, inf], 'empty': []}`、`a = [1, 2] true 2.5`）。 |
| `batch1_t4_conversions_pos.jde` | 24 行：`int`←int/bool/float(2.9→2,-2.9→-2)/String("007","+5","-0"," 12 ","\t-42\n"、大整数)；`float`←float/bool/int(9007199254740993→…992.0、9007199254740995→…996.0、10^400→inf、-10^400→-inf)/String(1,1.,.5,1e3,-2.5E-2, 空白, inf/+Infinity/-INF/nan/NaN/-nan, 1e999→inf, -1e999→-inf, 1e-400→0.0, -1e-400→-0.0)；`bool`←bool/int(0,7,-3)/float(±0.0,2.5,NaN)/String("","x"," ")；`String`←String/int/bool/float(与 print(float) 同文本)。 |
| `batch1_t4_math_pos.jde` | 14 行：`abs` int 大负数/float `abs(-0.0)=0.0`、`abs(-Inf)=Inf`、`abs(NaN)=NaN`；min/max 2/3 实参、int 大整数、`min(-0.0,0.0)=-0.0`、`max(-0.0,0.0)=-0.0`、`min(0.0,-0.0)=0.0`；NaN 左折叠 `min(1.0,NaN,0.0)=0.0`、`min(NaN,1.0)=NaN`、`min(1.0,NaN)=1.0`、`max(1.0,NaN,2.0)=2.0`、`max(NaN,1.0)=NaN`、`max(1.0,NaN)=1.0`；`String(abs(-0.0))=="0.0"`。 |
| `batch1_t4_assert_pos.jde` | 成功：cond 求值一次（`cond`）、真时 msg 不求值（不输出 `side`）、继续执行 → stdout `cond\ndone\n`。 |
| `batch1_t4_print_containers_pos.jde` | errata 迁移的正例：`(1, 2)\n{'a': 1}\n{1, 2}\n`；镜像 SHA-256 与“原 neg_container_print 内容由候选编译”的产物相同：`FC51BBE5253A854E3D4C62E4D22242F1EA71B603D2AEBB23AB8D43D564E73263`。 |
| `batch1_t4_project/`（`main.jde` + `util.jde`，`--sema-root`） | B8 跨模块：util 的转换/数学/assert/print 被 main 导入调用。stdout：`5` / `1.5` / `4` / `('v', [1.5, 2.5])` / `2.5` / `true 42 7.0`（6 行，exit 0）。 |

运行期失败（`jadeer run` exit **1**，stdout 为失败前前缀，stderr 第二行 `  at <fn>:<line>`）：

| fixture | stdout | stderr（首行 + 位置） |
|---|---|---|
| `batch1_t4_assert_fail_msg.jde` | `before\nside\n` | `Uncaught AssertionError: assertion failed: boom` + `  at main:8` |
| `batch1_t4_assert_fail_nomsg.jde` | `before\n` | `Uncaught AssertionError: assertion failed` + `  at main:4` |
| `batch1_t4_fail_int_inf.jde`（`int(1.0e999)`） | `keep\n` | `Uncaught HostBadArg: conv.int: bad-arg` + `  at main:4` |
| `batch1_t4_fail_int_nan.jde`（`int(Inf-Inf)`） | 空 | `Uncaught HostBadArg: conv.int: bad-arg` + `  at main:4` |
| `batch1_t4_fail_int_abc.jde` | `keep\n` | `Uncaught HostBadArg: conv.int: bad-arg` + `  at main:4` |
| `batch1_t4_fail_int_1_5.jde` | 空 | `... conv.int: bad-arg` + `  at main:3` |
| `batch1_t4_fail_int_empty.jde` | 空 | `... conv.int: bad-arg` + `  at main:3` |
| `batch1_t4_fail_int_hex.jde` | 空 | `... conv.int: bad-arg` + `  at main:3` |
| `batch1_t4_fail_int_underscore.jde` | 空 | `... conv.int: bad-arg` + `  at main:3` |
| `batch1_t4_fail_float_abc.jde` | `keepf\n` | `Uncaught HostBadArg: conv.float: bad-arg` + `  at main:4` |
| `batch1_t4_fail_float_1e.jde` | 空 | `... conv.float: bad-arg` + `  at main:3` |
| `batch1_t4_fail_float_empty.jde` | 空 | `... conv.float: bad-arg` + `  at main:3` |
| `batch1_t4_fail_float_hex.jde` | 空 | `... conv.float: bad-arg` + `  at main:3` |

另在临时差分中补测 `int(-1.0e999)`（→ `conv.int: bad-arg`）、`int("")`/`int("0x10")`/`int("1_0")`、`float("1e+")` 等（均退出 1，见 §4.3）。

静态负例（`check --json` exit 4、`ok=false`、`build` 不写 `.jbc`；下列为实际产出的 sema 诊断）：

| fixture | 诊断（code / message / 位置） |
|---|---|
| `batch1_t4_conv_arity_neg.jde` | 9 条 `CallArgumentCount`（call span）：`int expects 1 positional argument, found 0`(4:11) / `int … found 2`(5:11) / `float … found 1`(6:11) / `bool … found 1`(8:11) / `String … found 1`(10:11) / `abs … found 0`(11:11) / `abs … found 2`(12:11) / `min expects at least 2 positional arguments, found 1`(13:11) / `max … found 3`(14:11)。 |
| `batch1_t4_conv_type_neg.jde` | 9 条 `CallArgumentType`：`int expects int, bool, float or String, found int?`(5:15) / `float expects float, int, bool or String, found Array[int]`(7:17) / `bool … found E`(8:16) / `String expects String, int, bool or float, found null`(9:18) / `abs expects int or float, found String`(10:15) / `abs … found bool`(11:15) / `min expects int or float arguments, found String`(12:15) 与 (12:20) / `min expects arguments of the same type, found float`(13:18)。 |
| `batch1_t4_assert_static_neg.jde` | 13 条：`CallArgumentCount` 0/3 实参（6:5, 7:5, 14:5, 19:5）、`CallArgumentType` cond/message（8:12, 9:18, 10:12, 10:15）、`UnknownKeywordArgument` 'message'（12:18, 13:23）、`InvalidSpreadArgument`（16:12）、`InvalidOutArgument`（18:12）。`assert(1, 2)` 两条类型错误都报；`assert(true, "x", message="y")` 只报 keyword。 |
| `batch1_t4_assert_nullable_neg.jde` | `assert condition must have type bool, found nullable`(3:12) / `assert message must have type String, found nullable`(5:19)（L1，逐字对齐 oracle 探针）。 |
| `neg_container_print.jde`（errata 后） | `EmitError`：`print argument type 'E' is not supported by dynamic print (…)` + `print argument type 'C' is not supported by dynamic print (…)`；保留的 `print(a)`（Array）不报错；exit 4、不写 `.jbc`。 |

`verify_t4.py` 覆盖的 22 个 t4 fixture（5 正例 + 13 运行期失败 + 4 静态负例）的精确断言（含控制字符/UTF-8 字节、stderr 逐字节）全部通过，结果 **22/22 PASS**；另有 `batch1_t4_print_containers_pos.jde`、errata 后的 `neg_container_print.jde`、`batch1_t4_project/` 单独实测（§3/§4.3/§4.4）。

## 4. 验证命令与实测结果

环境：Windows x64，MSVC 14.44（VS 2022 Community，路径在 `Z:` 盘；`cmake`/`ctest` 需经 `vcvars64.bat`）。
无 `JADEER_STAGE1` 时 native `jadeer.exe` 默认用旧 seed `build/selfhost/stage1.jbc`。

### 4.1 单 stage 候选构建

```powershell
$env:JADEER_STAGE1 = (Resolve-Path .\build\selfhost\stage1.jbc).Path
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o C:\temp\t4work\stage2_v1.jbc --diagnostics-json C:\temp\t4work\stage2_v1.json
```

- 旧 seed：`build/selfhost/stage1.jbc`，678,869 B，SHA-256 `0113A6181EDBDC185379BA0C9CEC4346E6CE55356DA96F26BDD9D22F2EF3EADE`（未改）。
- 候选：`C:\temp\t4work\stage2_v1.jbc`，**759,430 B**，SHA-256 `7DC907F60B920A4EB2A4CA219A19FDD1D8FED7C96DF64E86BFB44D78AFBD64AB`，`ok=true` 0 诊断、`jadeer-jbc validate` rc0。
- 再编译一次得 `stage2_v2.jbc`，字节/SHA 相同（见 §4.7）；按 captain 指示**未**用候选再编译 stage3，也未替换 `build/selfhost/`。
- 后续所有 `runtime-native\out\build\x64-Debug\jadeer.exe` 调用均设 `JADEER_STAGE1=C:\temp\t4work\stage2_v1.jbc`。

### 4.2 A 组 print_format/assert/existing_builtin/oracle_gap（53 条）

```powershell
python C:\temp\t4work\native_check.py --stage1 C:\temp\t4work\stage2_v1.jbc
# → native probes: 52 run, 52 passed, 0 failed   （pr_misc2 按 §9.1 豁免非目标行，单列 SKIP）
```

- 52 条：oracle run 正例 stdout 逐字节一致（含 `escapes_control` 的 NUL/BEL 字节、`fl_vec`/`fl_vec2`/`pr_float_*` 全部浮点向量、容器/嵌套/空容器、nullable 容器/元素）；assert 全部成功/失败/惰性/位置探针一致；assert 11 条 L1 静态诊断 code/message/start/end 与 oracle 逐字段一致（含 `UnknownKeywordArgument`、`InvalidSpreadArgument`、`InvalidOutArgument`、`nullable` 文本、`assert_then_fallthrough` 的 `MissingReturn`）；`b_len_*`/`b_range_*`/`b_print_void`/`pr_misc`/`pr_containers1` 均被拒绝（L2/L3）；`oracle_gap` 的 `p_int_conv`/`p_abs` 按契约接受并输出 `5`/`3`。
- `pr_misc2`（oracle exit 0，含 enum/object/callable/range 行）：按 §9.1 仅对可打印子集验收；子集探针（空 print、`a 1 true 2.5`、`5`、`null`）实测输出 `\na 1 true 2.5\n5\nnull\n` 与 oracle 对应行一致；enum/对象/callable/range 行仍按 §6.2.4 被 native 拒绝（非目标）。
- `multi_print_container`（missing_return 组）：候选接受，stdout `a = [1, 2] true 2.5\n` 与 oracle 一致。
- t4 实现期间对 oracle 做了额外诊断实测（不写入 oracle 语料）：assert 的 `**d` → `InvalidSpreadArgument`、多 out → 每条 `InvalidOutArgument`、`assert(1,2,3)` 只报 count、`assert(1, 2)` cond+msg 两条类型错误、`assert(1, message="y")` 只报 keyword —— 实现按这些实测对齐。

### 4.3 新语义（oracle 无）与 B 组

- B1/B2：`batch1_t4_print_float_pos.jde` 58 行、`batch1_t4_print_container_pos.jde` 34 行 stdout 逐字节符合 §6.2 向量/样例。
- B3：`batch1_t4_conversions_pos.jde` 输出见 §3（含任意精度、截断/舍入、溢出/下溢、inf/nan 解析）；`String(float)` 与 `print(float)` 同文本另用 120 个随机 binary64 对拍（`C:\temp\t4work\string_float_eq.py`，`pairs 120 bad 0`）。
- B4：12 个运行期失败 fixture + 临时 9 例（`int(-Inf)`、`int("")`、`int("0x10")`、`int("1_0")`、`int("--1")`、`int("1 2")`、`float(".")`、`float("1e+")`、`float("1_0.0")`、`float("inf inf")` 等）均为 exit 1、`Uncaught HostBadArg: conv.<name>: bad-arg`、位置行正确、失败前 stdout 保留、后续不执行；`float(" nan ")` 合法。
- B5/B6 静态：除 `batch1_t4_conv_arity_neg`/`conv_type_neg` 外，临时探针核对了 33 种组合（含 `abs(1.5)` int/float 返回、`min(1.5,2)` → `found int` span 第二实参、`min("a","b")` 对每个非数值实参各报一条、`int(any)`→found any、`int(E.A)`→found E、`int(null)`→found null、`max(1,2,x=3)`→found 3 等），code/message/span 符合 §6.3.1/§6.4.1。
- B6 运行期：`batch1_t4_math_pos.jde` 14 行精确匹配；NaN 左折叠不特判、`-0.0` 平局取先出现、`abs(-0.0)`→`0.0`（符号位清除；临时曾发现 `-0.0` 谓词 bug，已改位清除并回归）。
- B7：`assert_pos`/`assert_fail_msg`/`assert_fail_nomsg` + A 组 assert 探针；`assert` 不终止流（MissingReturn 探针通过）；msg 仅失败时求值；cond 一次。
- B8：`batch1_t4_project`（§3）与 `containers_project` 项目模式均通过。
- 随机 f64 对拍（`C:\temp\t4work\float_diff.py`）：418 个值（边界 + 400 个随机 bit pattern，排除 NaN/Inf 字面量）`oracle run` vs `native run` stdout 逐字节 **418/418 一致，0 mismatch**，验证 `{:?}` 最短往返与定点/科学排版。

### 4.4 旧行为回归（D 组）

- ctest（x64-Debug，2026-12-22）：**19/19 passed**（`ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure`）。
- 独立测试：重新配置/构建到临时目录（`C:\temp\t4work\indep-build`、`hbi-build`）后 `ctest`：**independent 65/65**、**host-builtins-independent 4/4** 全通过。
- `tests/diagnostics_json`：`--mode vm --stage1 <candidate> --vm runtime-native\out\build\x64-Debug\jadeer-vm.exe` → **25/25 tests passed**。
- 统一 CLI：`powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1 -Stage1 C:\temp\t4work\stage2_v1.jbc -SkipSlow` → **ALL 844 assertions passed**。
- 旧 42 顶层 fixtures + `containers_project`（HEAD 版本，用旧 seed 与候选分别 build/run）：
  - 41 个顶层 + `containers_project`：build rc、`.jbc` SHA-256、run rc/stdout、`--diagnostics-json` 文档逐字段一致；
  - `neg_container_print.jde`：原内容在旧 seed 下 rc4/3×EmitError/无镜像；候选下 rc0、stdout `(1, 2)\n{'a': 1}\n{1, 2}\n`、镜像 SHA `FC51BBE5…3263` — **本批特性预期的旧负例变化，已按 captain 批准的 errata 迁移**（见 §5）；
  - `neg_override_param_name.jde`：诊断 message 由 `method 'f' does not match base signature` 变为 `method 'f' is not signature-compatible with the overridden method`（t3 按 §1.3 L1 已引入），build rc/镜像字节不变，不属 t4。
- t2/t3 batch fixtures（17 个 .jde/项目）用 `C:\temp\t3_stage2_v3.jbc` 与候选分别编译：build rc 与 `.jbc` SHA 全部一致（0 diff）；即 t4 的 emitter 改动没有改变任何不使用 t4 新内建的程序字节。
- 全 A 组 t2/t3 探针回归（改编自 t3 harness，`C:\temp\t4work\t4_harness.py`）：**TOTAL 240 PASS 238 FAIL 0 SKIP 2**（SKIP=st30/st32 §4.3/D-13 不验收；已把 `multi_print_container` 纳入并通过）。
- `runtime\target\release\jadeer.exe check compiler\src` → exit 0（oracle 仍可检查 compiler/src；未改 Rust oracle / `runtime/crates/**`）。
- 旧正例镜像字节：无变化（41+project），无 errata 重新基线需求（除 §5 的 `neg_container_print` 行为 errata，它没有旧镜像）。

### 4.5 契约 Verify 命令

| 命令 | 结果 |
|---|---|
| `runtime\target\release\jadeer.exe check compiler\src` | exit 0（无诊断） |
| `cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm` | exit 0（本轮通过 `vcvars64.bat` 调 VS CMake 3.31.6；并已构建 `jadeer-jbc` 与全部测试） |
| `runtime-native\out\build\x64-Debug\jadeer.exe check compiler\fixtures\jbc_container_dict.jde --json` | exit 0，`ok:true`，0 诊断 |

### 4.6 新镜像验证

`batch1_t4_print_float_pos/print_container_pos/conversions_pos/math_pos/assert_pos/assert_fail_msg/assert_fail_nomsg/fail_int_inf/print_containers_pos` 与 `batch1_t4_project` 的 `build` 产物均 `jadeer-jbc validate` rc0（`C:\temp\t4work\t4fix\*.jbc`）。含 assert/转换的函数 flags.bit1=1 + 行号表，validate 通过；不含的函数 flags 无 bit1、不写行号表。

### 4.7 确定性与 bootstrap-safe

- 第二次用旧 seed 编译同一 `compiler/src` 得 `stage2_v2.jbc`；与 `stage2_v1.jbc` 字节数/SHA-256 相同（759,430 B / `7DC907F6…64AB`），validate rc0（`C:\temp\t4work\stage2_v2.json` ok=true/0 诊断）。
- 候选的编译器源码（stage2）再编译 compiler/src 的三级固定点按新流程留给 **t9**；本任务不做。
- `compiler/src` 只用了旧子集语法（无新内建调用/新语法）；可由旧 seed 编译即证 bootstrap-safe；oracle check 亦为 0。

### 4.8 临时证据文件（不入库）

`C:\temp\t4work\`：`stage2_v1.jbc` / `stage2_v2.jbc` / `stage2_v*.json`、`native_check.py`、`verify_t4.py`、`regress_old.py`、`compare_prev_candidate.py`、`float_diff.py`、`string_float_eq.py`、`test_runtime_fail.py`、`test_static.py`、`make_fixtures.py`、`t4_harness.py`、`verify_out/result.json`、`diagjson_vm_v2.txt`、`cli_test_v2.txt`、`indep_ctest.txt`、`hbi_ctest.txt`、`t4_harness_run1.txt`、`t4fix/` 等。

## 5. Errata（旧 `neg_container_print.jde` 的预期变化；captain 已批准，t9 写入契约/能力文档）

| 项 | 旧（seed/HEAD） | 新（t4 候选） |
|---|---|---|
| `neg_container_print.jde` 原内容（`print((1,2))`/`print({"a":1})`/`print({1,2})`） | `EmitError`×3、build rc4、无 `.jbc` | 合法：build rc0、run rc0、stdout `(1, 2)\n{'a': 1}\n{1, 2}\n`、镜像 439 B SHA `FC51BBE5253A854E3D4C62E4D22242F1EA71B603D2AEBB23AB8D43D564E73263`（validate 0） |
| 原内容迁移 | — | 新增 `compiler/fixtures/batch1_t4_print_containers_pos.jde`（同内容、同镜像 SHA） |
| `neg_container_print.jde` 改名后内容 | — | enum 值 `E.A` + 类实例 `C.new()` 仍 emit 拒绝（2×`EmitError`，不写 `.jbc`），保留容器 `print(a)` 对照（不报错） |

原因：§6.2 明确要求 `print(容器)` 可用（oracle 本就能打印容器），旧负例断言的是本批将移除的 emitter 限制，无法同时满足“旧负例仍被拒绝”；按 captain 批准做上述迁移。其余 41 个旧顶层 fixture 与 `containers_project` 的 `.jbc` 字节不变。
`diagnostics_json` 的 `emit_print_float.jde` 也按 §8.4 更新（改为成功用例 + 新增 `emit_print_class.jde` 真 emit 负例），见 §1.3。

## 6. 已知限制 / 说明（非阻断）

1. **`bool([])` 的类型文本**：§6.3.1 主规则要求 `<T>` 用 native 既有 `type_name` 文本；native 对无期望类型的空数组字面量推断元素为 `<unknown>`，故实际消息为 `found Array[<unknown>]`，而契约示例写的是 `found Array[int]`。实现遵循主规则（不改既有 `type_name`/空数组推断以免影响旧行为）；其余允许表文本逐字一致。
2. **min/max 多诊断**：对每个非数值实参各报一条 `expects int or float arguments`（span=该实参）；数值但类型不一致只报首次（span=第一个与首实参不同的实参）。契约“任一实参不是…”允许多条；若审核只期望首错，可据契约再收敛。
3. **行号表**：为满足 §1.4/§6.5.2 的 `at <fn>:<line>`，仅含 assert/转换内建调用的函数写行号表（flags.bit1）。旧程序不含这些内建，flags/字节不变。`print.render` 运行期 BAD_TAG 不属契约运行期错误，不保证其行号。
4. **`pr_misc2` 非目标行**：enum/对象/callable/range 的 print 仍被 emitter 拒绝（§6.2.1/§9.1 D-14），仅支持子集对拍。
5. **oracle 无新内建**：`int/float/bool/String/abs/min/max` 的语义以契约 §6.3–§6.4 为准；`oracle_gap` 的 p_int_conv/p_abs 按契约接受并输出 `5`/`3`（不与 oracle 对拍）。
6. **`host_builtins.c` 的容器渲染**直接读取内部 `JArray/JTuple/JDict/JSet` 结构（零 GC 分配迭代，保持插入序）；仍只用 `JValue`/公开 API 构造结果字符串、不新增加载/GC 语义。
7. **misc**：`scripts/test-jadeer-cli.ps1` 为 UTF-8 BOM 脚本（PowerShell 5.1 依赖），修改时必须保留 BOM；`tests/diagnostics_json` 的 vm 模式必须传候选 `--stage1`（旧 seed 尚未替换，t9 更新种子后默认即新）。


## 7. t17 repair-round-2（t8 F-1 阻断修复：精确最短 float 格式化）

t8 独立审核的 F-1（medium 阻断）指出：t4 的 `host_format_f64` 用 “snprintf 取最近 p 位 + strtod 往返” 的启发式，
在两类输入上与 Rust `{:?}` / oracle 不逐字节一致：① 精确十进制平局时 printf 取偶数候选，Rust 取**较大绝对值**候选
（如 `110000000000000.12`：oracle/native 期望 `110000000000000.13`，旧实现 `.12`）；② 2 的幂 / binade 底部舍入区间
不对称（`ulp_down = ulp_up/2`），最近 p 位候选可能落在区间外而区间内仍有更短候选（如 `2^-25`、`2^-24`、`2^-788`）。
契约 §6.2.2 第 3 条的括注误写为“平局取末位偶数”，与 rustc 1.98.1 实测不符。

### 7.1 实现（`runtime-native/src/host_builtins.c` 的 `host_format_f64`）

- 删除原 `for prec = 1..17 { snprintf("%.*e", ...); strtod 回读比较位型 }` 循环；替换为**精确整数区间判定**：
  - 由 binary64 位型取 `m`（含隐式位；subnormal 无）与 `e`（`x = m·2^e`）。最近偶舍入区间以 `2^(e−2)` 为单位为
    `[L, U] = [4m − (m == 2^52 ? 1 : 2), 4m + 2]`，`x` 在 `4m`；`m == 2^52`（binade 底部）时下间隙是上间隙的一半
    （不对称）。端点是否可取：`m` 偶数时可取，奇数时开放（最近偶舍入的 tie 归偶数尾数）。
  - 对 `n = 1..17` 依次寻找最短数字串长度：候选 `d·10^q`（`q = Ee − n + 1`，`Ee` 取 17 位 `%.16e` 估算指数 `Ep` 的
    `Ep−1/Ep/Ep+1`）中 `d` 在 `[10^(n−1), 10^n−1]`。只检查估算窗口 `d_est ± 4`（`d_est` 来自 printf 17 位数字的截断；
    它仅用于窗口估计，最终全部判定走精确整数比较）。每个候选与 `[L,U]` 的比较用自写的固定 base-1e9 无符号大整数
    （`HostB10`，64 limbs=576 位，覆盖最大约 342 位的临时值）把 `d·10^q` 与 `C·2^(e−2)` 同乘正因子
    `10^max(−q,0)·2^max(2−e,0)` 后比较。
  - 同一 `n` 内多个有效候选取离 `x` 最近者（精确差比较 `host_b10_cmp_dist`）；**精确等距时取绝对值较大者**
    （`host_b10_cmp_dec_dec > 0`，负号在外部最后加），与 Rust `{:?}` 一致。
  - 找到的首个 `n` 即最短；随后按 §6.2.2 第 4/5 条原有排版输出（定点阈值 `−4 ≤ E ≤ 15`、`.0` 补全、科学计数无 `+`
    无前导零）。NaN/±Inf/±0.0 特判与输出排版、`String(float)` 调用路径均不变。
- 结果：Rust `f64` Debug 的精确最短往返文本（含精确平局取较大绝对值、binade 底部少一位候选、subnormal、max finite）。

### 7.2 契约（architect errata，`docs/JADEER_LANGUAGE_BATCH1_CONTRACT.md`）

- §6.2.2 第 3 条改为：binary64 最近偶舍入区间 `[x − ulp_down/2, x + ulp_up/2]`（端点可取性由偶数尾数决定；binade 底部
  `ulp_down = ulp_up/2` 区间不对称）；同长候选取最近者，**精确平局取绝对值较大者**（errata E9）。
- §6.2.2 实现提示更新（明确 `snprintf` 最近 p 位启发式不够，须做精确最短判定）。
- §6.2.2 实测向量表追加平局/2 的幂向量（`.12/.13`、`.62/.63`、2^-25、2^-24、2^-788、2^-307、…、max finite 等）。
- §9.2 B1 追加 t17 向量矩阵与回归 fixture `batch1_t4_float_edges_pos.jde`。
- §1.4 第 5 条末尾注明：实例/静态方法的 `<fn>` 沿用既有运行期错误通道限定名 `C.m` / `C.s`（t8 F-5）。
- §11 新增 D-28：既有偏差——native 接受 oracle 拒绝的未标注 `[1, null]`/`{null}` 与异构数组字面量（t8 F-2，非本批范围）。
- §12.2 新增 E9（平局规则/精确最短）与 E10（gc_stress 断言 root 修复，对应 t8 F-3/t5 F-2）。
- §12.3 追加 t17 验证记录。

### 7.3 测试与 fixtures

- 新增 `compiler/fixtures/batch1_t4_float_edges_pos.jde`（28 行）：`.12/.13`、`.62/.63` 平局族、`2^-25`、`2^-24`、
  2^-788 / 2^-307 / 2^-304 / 2^-289 / 2^-278 / 2^-244 / 2^-239 / 2^-43 / 2^-30 / 2^-14、min subnormal、min normal、
  max finite、`1.0`、`2^52`、负 2^-788。oracle 与 native candidate 的 stdout 逐字节相同（560 B，28 行）。
- `runtime-native/tests/test_host_builtins.c` 的 `test_batch1_builtins` 追加精确平局与 binade 底部回归
  （`110000000000000.12→…13`、`…62→…63`、`-110000000000000.125→…13`、`2^-25`、`2^-24`、`2^-788`、`7.120236347223045e-307`、
  min subnormal `5e-324`、max finite `1.7976931348623157e308`）。
- `test_host_builtins.c` 的 gc_stress `bytes.concat` 断言修复（E10）：第二次调用前把 `first` 用 `j_root_push` root，
  避免 stress 下未 root 的 `first` 被回收/地址复用导致偶发失败；断言含义（fresh array）与门槛不变。

### 7.4 单 stage 候选与本轮验证结果

- 候选：旧 seed `build/selfhost/stage1.jbc` → `C:\temp\t17work\cand_t17.jbc`：**761,509 B**，SHA-256
  `742A8C21F5E465DECCB795E5F7EC90744F10D1E9E40F8FB52D706AFB73D0985F`（compiler/src 与 t15 后相同；t17 只改 runtime 与测试/文档；
  与 t15 候选同 SHA），validate 0。三级固定点留 t9。
- t8 三份矩阵（Release `jadeer.exe`/`jadeer-vm.exe` 重建后，`JADEER_STAGE1=cand_t17.jbc`）：
  - `tie_probe.py` → **tie values 76, mismatches 0**（旧实现 38/76 不同；全部 76/76 取较大绝对值候选）；
  - `sysfloat.py` → **powers of two 2098 values, 0 mismatches；exact-tie dyadic 24 values, 0 mismatches；TOTAL 2122, 0 mismatches**
    （旧实现 47/2098 个 2 的幂不同）；
  - `fuzz_float.py cand 10 1500` → **15000 values, print(oracle==native)/String(==print) mismatches: 0**（旧实现 7/15000 不一致）。
- `t8/scripts/native_vs_oracle_t8.py cand_t17.jbc t17` → **TOTAL 54 PASS 54 FAIL 0**（含 print_format 24 条与 runtime-fail 4 条）。
- 全量 A 组 285 探针（`t5scripts/native_probes.py` 逻辑，t17 路径适配）→ **PASS 283 / SKIP 2 / FAIL 0**（SKIP=st30/st32）。
- t4 自有 fixtures `verify_t4.py` → **22/22 PASS**；`batch1_t4_float_edges_pos.jde` oracle vs native 560 B 相等；
  `float_diff.py` 418/418 一致、`string_float_eq.py` 120/120 对相等。
- 旧行为：HEAD 的 42 顶层旧 fixture + `containers_project` 旧 seed vs cand_t17：**40 个顶层 + containers_project（共 41/43）SAME**
  （build rc / .jbc SHA / run rc / stdout / diag JSON）；2 项为已知：`neg_container_print.jde`（t4 批准 errata 迁移后的内容，
  diag 3→2 条 EmitError）与 `neg_override_param_name.jde`（t3 的 L1 文案 errata，code/span 相同，镜像字节不变）。
- `ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure` → **19/19 passed**（首轮曾因并行 TEMP 活动使
  test_jadeer_cli_integration 的 TEMP 计数断言偶发失败，单独/安静复跑 19/19；非本次改动引入）。
- 重新构建独立套件（`C:\temp\t4work\indep-build`、`hbi-build`，使用当前 runtime 源）→ independent **65/65**、host-builtins-independent **4/4**。
- `tests/diagnostics_json/run_tests.py --mode vm --stage1 cand_t17.jbc --vm <Debug jadeer-vm.exe>` → **25/25 tests passed**。
- `scripts/test-jadeer-cli.ps1 -Stage1 cand_t17.jbc`（完整）→ **ALL 846 assertions passed**。
- verify 命令：`runtime\target\release\jadeer.exe check compiler\src` exit 0；`cmake --build ... --target jadeer jadeer-vm` exit 0；
  `jadeer.exe check compiler\fixtures\jbc_container_dict.jde --json` exit 0 / ok=true / 0 诊断。
- 临时证据：`C:\temp\t17work\logs\{tie_probe,sysfloat,fuzz_float,native_vs_oracle_t17,native_probes_285,ctest_debug_v2,diagjson_vm,cli_test_full,regress_old}.txt`，
  `C:\temp\t17work\cand_t17.jbc` 等。
