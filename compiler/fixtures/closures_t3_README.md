# closures_t3_* 实现报告（t3：闭包 / lambda / 函数值 / Callable 的 emitter 与字节码）

本文件是 t3（emitter）的实现报告、t4 交接说明与 fixture/测试使用说明。
规范来源：`docs/JADEER_CLOSURES_CONTRACT.md`（t1 冻结）与 `docs/probes/closures/cases.json`。

- **t3 改动范围（inScope）**：`compiler/src/bytecode/emitter.jde`、
  `compiler/fixtures/closures_t3_*` / `compiler/fixtures/closures_t3_tests/**`、本报告。
- **未修改**：`runtime-native/**`（由 t4 实现；本报告 §5 是交接规格）、`runtime/crates/**`、
  `build/selfhost/**`、`docs/**`、`scripts/**`。没有写三级固定点，`build/selfhost/stage1.jbc`
  仍为 1,235,294 B / sha256 `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9`。
- 旧的正例 `.jbc` 逐字节不变；`compiler/src` 保持 bootstrap-safe（旧 seed 可编译新源码，
  新源码不含 lambda/Callable 语法，不依赖新 opcode 执行）。

## 0. 结论摘要

- `HirLambdaExpr` / `HirMethodRefExpr` / `HirCallExpr{kind:"callable"}` 全部发射；
  `is/as Callable`、标量 `as int/float/bool/String`（含 `?`）、`Callable` 的 `==/!=`、
  `print(Callable/Callable?)` 门禁均已实现。
- 盒感知局部（`is_out_param || is_boxed`）推广到所有局部读/写；在所有**绑定事件**处新建
  cell：参数/self 入口、`var` 初始化、`for` 目标每轮、match 绑定（绑定/as/array-rest/
  map-rest）、`with` 别名、`except ... as` 绑定。普通赋值/复合赋值原地写盒（闭包共享）。
- 新增发射的 opcode 严格按契约：`JO_IS_CALLABLE 0x4B`、`JO_MAKE_CLOSURE 0x4C`、
  `JO_CALLABLE_ARITY 0x4D`、`JO_BIND_METHOD 0x4E`（operand 0）。
- **一处已批准的 append-only 扩展（需 t7 写入契约 errata）**：`JO_IS_TAG 0x49` 追加
  selector **3=BIGINT(int)、4=FLOAT(float)、5=BOOL(bool)、6=STRING(String)**；用于
  严格标量 `as` 的运行期 tag 复查（见 §4）。不新增 opcode、不改 `.jbc` 格式/记录/版本。
- 当前工作树（t3 emitter + t4 runtime）实测：
  - oracle `check compiler/src` exit 0；
  - 候选 stage1（旧 seed 编译新源码）：**1,279,731 B / sha256
    `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`**，validate 0；
  - `closures_t3_run_tests.py`：**127 selected, 127 passed, 0 failed**
    （build + diagnostics + validate + info + dump + python 结构解码 + jadeer-vm + jadeer run）；
  - `compare_native.py`（candidate stage1）：**195 selected, 195 passed, 0 failed**
    （parity 92 + ext 94 + reject_ok 9）；`--native-class info` 7/7；
  - 旧 fixtures 回归：**467/467**（434 顶层 + 33 项目目录）旧 seed vs 候选 `.jbc` 逐字节
    相同 / 负例 `check --json` 逐字段相同 / `run` stdout 相同；候选旧镜像 validate 0；
  - cmake 目标已构建（`ninja: no work to do`, exit 0）；smoke `jbc_container_dict.jde`
    → 4,206 B / sha256 `d9b4cec84b77ac1430b01db683b1ea254192d45baaa8bf1b2ee3e285879bd44c`（exit 0）。

> 说明：t3 的 run 级结果是在 t4 的 runtime-native 改动同时位于工作树时得到的（任务看板里
> t4 是独立任务；t3 本身不改 runtime-native）。契约冻结的纯 emitter 证据是：候选 validate 0、
> 结构解码（新 opcode/selector 编码与 operand 规则）、旧 `.jbc` 字节不变、旧 seed 自编译。
> 若只应用 t3 的 emitter 变更而没有 t4 的 runtime，则新 opcode 镜像仍会被旧 VM 拒绝——
> 这是批次分两个任务实现的既定依赖，不是 emitter 缺陷。

## 1. 改动文件

| 文件 | 内容 |
|---|---|
| `compiler/src/bytecode/emitter.jde` | 全部 t3 发射实现（+约 300 行；§2/§3/§4）。 |
| `compiler/fixtures/closures_t3_<probe-id>.jde`（115 个）与 `compiler/fixtures/closures_t3_<probe-id>/`（10 个项目目录） | 由 `closures_t3_tests/gen_fixtures.py` 从冻结探针语料生成的正例运行期 fixtures：parity run 56 + ext run 69 = 125。 |
| `compiler/fixtures/closures_t3_scalar_as_extra.jde`、`compiler/fixtures/closures_t3_binding_events_extra.jde` | 2 条 t3 额外语义 fixtures（标量 as 严格检查矩阵；捕获 cell 在 out 写回 / except 绑定 / 重新赋值下的共享）。 |
| `compiler/fixtures/closures_t3_tests/gen_fixtures.py` | 生成 fixtures + `manifest.json`（期望 stdout/exit 来自 `native_expect`/`expect`）。幂等、可重放。 |
| `compiler/fixtures/closures_t3_tests/extras.json` | 上述 2 条额外 fixtures 的 manifest 条目。 |
| `compiler/fixtures/closures_t3_tests/manifest.json` | 127 条（125 探针 + 2 extra）运行期期望与分组。 |
| `compiler/fixtures/closures_t3_tests/closures_t3_run_tests.py` | 运行期门禁：build/诊断/validate/info/dump/python 解码检查/vm/run。 |
| `compiler/fixtures/closures_t3_tests/closures_t3_legacy_regression.py` | 旧 fixtures（排除 `closures_t2_*`/`closures_t3_*`）旧 seed vs 候选的字节/诊断/输出回归。 |

未改 `hir/hir.jde`、`hir/lower.jde`、`hir/link.jde`：t2 的 HIR 字段/链接重定位已经满足
emitter 需要（见 §6 的核对表）。

## 2. emitter 实现

### 2.1 盒感知局部（§6.4(1)）

`local_is_out_param(index)` 的语义推广为 `HirLocal.is_out_param || HirLocal.is_boxed`
（函数名保留以最小化 diff；调用点即 `emit_load_local_slot` / `emit_store_local_slot`）。
所有局部读/写本来就只走这两个 helper（`HirLocalExpr`、`HirLocalTarget`、复合赋值、
out 实参写回、except 活跃异常副本等），因此：
读 `LOAD_LOCAL i; LOAD_CONST 0; ARRAY_GET 0`；写 `STORE tmp; LOAD_LOCAL i; LOAD_CONST 0;
LOAD tmp; ARRAY_SET 0`。旧局部（无 is_boxed、非 out）仍然只发单条 `LOAD_LOCAL`/`STORE_LOCAL`
——**旧字节不变**。

### 2.2 绑定事件新建 cell（§6.4(2)）

`JO_ARRAY_PUSH` 的栈效应是 `[arr, value] → []`（弹两个槽），所以“保留数组引用”的序列
都要先 `DUP`。契约 §6.4(2)/(4) 的伪码省略了这一步，本实现按真实栈语义补上 DUP：

- **参数 / `self`**（`emit_function`，在既有默认/哨兵 prologue 之后、函数体之前；只遍历
  `i < fn.param_count` 且 `is_boxed && !is_out_param`，所以 lambda 的捕获槽
  `locals[arity..arity+capture_count)` 不会被重新建盒）：
  `NEW_ARRAY 0; DUP; LOAD_LOCAL i(raw); ARRAY_PUSH; STORE_LOCAL i(raw)`。
  `self` 是方法 local 0（`param_count` 含 receiver），同样在入口建盒；lambda 的
  `self` 是捕获槽，直接沿用闭包 captures 里共享的 cell。
- **`HirVarInitStmt`**（被捕获的 var）：`NEW_ARRAY 0; DUP; <init> 或 LOAD_NULL;
  ARRAY_PUSH; STORE_LOCAL i(raw)`。每次执行初始化语句都得到新 cell（循环体内每轮独立）。
- **`for` 目标**（每次迭代）：`emit_bind_local_new_box(target)`：`STORE temp; NEW_ARRAY 0;
  DUP; LOAD temp; ARRAY_PUSH; STORE_LOCAL t(raw)`（先 raw 写元素，再重装盒；绕过 box-aware
  store，旧 cell 不共享）。
- **match 绑定**：`HirBindingPattern` / `HirAsPattern` / array-rest / map-rest 的提交阶段
  （`emit_pattern_bind`）改用 `emit_bind_local_new_box(local)`。
- **`with ... as` 别名**：`_enter()` 结果写入别名处改用 `emit_bind_local_new_box`。
- **`except ... as e`**：handler 入口写绑定槽处改用 `emit_bind_local_new_box`；裸 `raise`
  的 active_exception 隐藏副本改用 `emit_load_local_slot(binding)` 解盒读取。
- 普通赋值 / 复合赋值 / out 写回保持 `emit_store_local_slot`：**原地写盒**（不换 cell），
  所以闭包共享同一 cell 看到新值（l10–l15、l25、l27 等）。
- `emit_bind_local_new_box` 对非 boxed 局部精确退化到原来的 `STORE_LOCAL`（旧字节不变）。

**未涉及**：out 形参本身（`is_out_param=true`，Sema 拒绝捕获，`is_boxed` 不置位）——
调用方传入的 out 实参盒保持不变；`is_out_param` 的 box-aware 读写与旧实现一致。

### 2.3 lambda 字面量与合成函数（§6.4(3)/(4)）

合成函数直接走既有 `emit_function`：`arity = fn.param_count`（只含声明参数）、
`local_count = len(fn.locals) + temp_count`（含 `arity..arity+capture_count` 的捕获槽）、
异常表/行表/unsupported 检查/`has_super_target` 全部沿用。`fn.is_lambda` 不改变函数记录
（不新增 flags）。

`emit_lambda_expr`（每次求值都执行，不缓存/不复用）：

```
LOAD_CONST function_refs[function_index]      # JV_BYTECODE_FN
JO_NEW_ARRAY 0                                # [fn, arr]
for s in capture_slots:                       # 捕获顺序
    JO_DUP 0                                  # [fn, arr, arr]（保留 caps 数组）
    JO_LOAD_LOCAL s (raw，不解盒)             # 槽里是外层 cell 盒
    JO_ARRAY_PUSH 0                           # [fn, arr]
JO_MAKE_CLOSURE 0                             # [closure]
```

捕获槽越界/函数下标非法时记录 emitter error（不落盘）。捕获槽一定 raw 读（不能
`emit_load_local_slot` 解盒）。

### 2.4 函数/方法引用（§6.4(6)）

- `HirFunctionRefExpr`（顶层函数/静态方法/导入函数）沿用 `LOAD_CONST function_refs[i]`
  → `JV_BYTECODE_FN`。不变。
- `HirMethodRefExpr`：`<receiver>; LOAD_CONST function_refs[function_index];
  JO_BIND_METHOD 0`。receiver 可能被 boxed（`self` 被捕获）时 `emit_expr(receiver)` 自动
  走 box-aware load；目标函数是 link 后静态解析出的 `Base.m` 等（不做虚分派，c12）。
  不使用 `JO_LOAD_METHOD`（直接调用 `b.m()` 的既有路径不变）。

### 2.5 动态 Callable 调用（§6.4(5)）

`HirCallExpr{kind:"callable", callee_expr, args}` → `emit_callable_call`（在 `emit_call`
里 `ext_args`/`unsupported_args` 检查之后、其它 kind 之前分流）：

```
<callee> → STORE c
for i in 0..n-1: <ai> → STORE ti        # 实参先求值、源码序、各一次（c25）
LOAD c; JO_CALLABLE_ARITY 0 → STORE k
LOAD k; CONST n; JO_EQ 0; JUMP_IF_TRUE ok
LOAD k; CONST n; JO_CMP_LT 0; JUMP_IF_FALSE too_many
<throw TypeError("missing required argument")>
too_many:
<throw TypeError("too many positional arguments")>
ok:
LOAD c; LOAD t1 .. LOAD tn; JO_CALL n
```

- callee 与各实参各求值一次并存入帧临时槽（GC 根）；`emit_throw_typeerror_literal`
  经既有 `ensure_exception_class_table()` + `builtin_exception_ref("TypeError")` +
  `exception.new` + `JO_THROW` 产生可被 `except TypeError` 捕获的异常。
- 失败发生在目标体之前、实参求值之后；成功时结果 `any` 留在栈上。
- 不发射关键字/spread/默认补全/类型复查（D-01…D-03，Sema 已拒绝）。
- 行号：调用表达式所在行（如果函数开了行表）。

### 2.6 `is` / `as`（§6.4(7)）

- `x is Callable` / `is not Callable`（`target_type` 为 `Callable`；对 `Callable?` 也
  防御性同发）：`<expr>; JO_IS_CALLABLE 0x4B;`，`is not` 再 `JO_NOT`。
- `x as Callable`：
  - 源静态类型 `Callable` → 原值（no-op）；
  - 源 `any` / `Callable?` → `<expr>; DUP; JO_IS_CALLABLE; JUMP_IF_TRUE ok; POP;
    <throw TypeError("value does not match the type of the as expression")>; ok:`。
- `x as Callable?`：源 `Callable` / `Callable?` → 原值（恒成功）；源 `any` →
  `<expr>; DUP; JO_IS_CALLABLE; JUMP_IF_TRUE ok; POP; LOAD_NULL; ok:`（失败得 null）。
- 标量 `as int / float / bool / String`（含 `?`）：见 §4。
- 类/枚举/接口的 `as` 发射路径**未改动**（`JO_IS_KIND` + 既有 `str.at("",0)` 失败通道；
  旧 `.jbc`/旧语义保持）。

### 2.7 `==` / `!=` 与 `print`（§6.4(8)/(9)）

- `emit_binary`：`==`/`!=` 任一侧 `type_name` 是 `Callable` / `Callable?` → 与容器/擦除
  类型参数同一路径：`<lhs>; <rhs>; JO_VALUE_EQ 0x30;`（`!=` 再 `JO_NOT`）。运行期的
  bound-method 相等与闭包身份相等由 t4 的 `j_lang_value_eq` 提供。
- `print_type_supported` 追加 `"Callable"`（`Callable?` 经既有 `?` 递归）；`emit_print_arg_string`
  对它们走 `HOST_BUILTIN print.render`（容器递归自然覆盖）。

### 2.8 GC / 临时槽 / 异常表 / 行表

- 动态调用：callee/实参/arity 全部存帧临时槽（`alloc_temp_local`，计入 `local_count`，
  是 GC 根）；`emit_typeerror_from_stack` 另有自己的消息临时槽。
- lambda：求值期间 `[fn][arr][cell...]` 都在操作数栈上（VM 栈根同步），`JO_MAKE_CLOSURE`
  负责分配并持有；捕获 cell 由闭包对象 `captures` 数组（及调用帧 local）保活。
- 新建 cell：`NEW_ARRAY` → DUP → value 在栈上/临时槽跨过 `ARRAY_PUSH`（可能触发的 GC）。
- lambda 合成函数用既有 `emit_function` 生成函数记录（自己的异常表/行表/常量表）。
- 动态调用的失败分支用 `JO_THROW`，异常表/行表与同行号规则沿用现有 emit 位置。

## 3. 旧行为 / 字节不变（设计层面）

所有新指令只在出现新 HIR 形态时发射：
`is_boxed` 局部（仅被 lambda 捕获产生）、`HirLambdaExpr`、`HirMethodRefExpr`、
`HirCallExpr.kind=="callable"`、`target_type` 为 Callable/标量的 `is`/`as`、
静态类型为 `Callable(?)` 的 `==`/`!=`/`print`。
`local_is_out_param` 仅对 `is_boxed=true` 的局部新增解盒；旧程序恒 false。
`emit_bind_local_new_box` 对非 boxed 局部退化为原 `STORE_LOCAL`（与旧字节一致），
except 活跃异常副本对非 boxed 局部也为同一条 `LOAD_LOCAL`。
旧 fixture 实测见 §7.4。

## 4. 标量 `as` 与 `JO_IS_TAG` selector 扩展（errata 请求）

### 4.1 语义（oracle 实测，探针 l16/l35/l48/l62 等 + 本报告 extra fixture）

`any as T`（T=int/float/bool/String）是**检查式转换**：运行期值与 T 的 tag 严格匹配才成功，
**不跨 tag 强转**（`any` 持 5.0 → `as int` 失败；持 5 → `as float` 失败）；`any` 持 null
与不匹配值在 `as T?` 下得到 null（不抛）；在 `as T` 下抛可捕获 `TypeError`；mismatch 时
（含 null → 非空）可被 `except TypeError` 捕获。来源 `T? as T` 同样需要判空/判 tag。
（`int as int?`、`T as T` 等静态同型来源也被统一复查，语义正确。）

### 4.2 发射序列（`emit_as_scalar`）

```
<expr>; DUP; JO_IS_TAG <sel>; JUMP_IF_TRUE ok
POP
   非可空目标: <throw TypeError("value does not match the type of the as expression")>
   可空目标  : LOAD_NULL
ok:                      # 原值保留在栈上
```

`<sel>`：**3 = int (JV_BIGINT)、4 = float (JV_FLOAT)、5 = bool (JV_BOOL)、
6 = String (JV_STRING)**。成功保留原值；可空目标失败（含 null）为 null；非可空失败
经既有 `emit_throw_typeerror_literal` 可捕获。

### 4.3 所需的 append-only 扩展（t7 请写入契约 errata / ADR）

现有契约 §6.2 只允许 `JO_IS_TAG` selector 0=Array / 1=Tuple / 2=Dictionary，>2 为非法编码。
本批在 **不新增 opcode 数值、不改 `.jbc` 格式/记录/版本** 的前提下追加标量 selector：

| selector | 含义 | 运行期 tag |
|---|---|---|
| 0 | Array | JV_ARRAY（既有） |
| 1 | Tuple | JV_TUPLE（既有） |
| 2 | Dictionary | JV_DICT（既有） |
| **3** | int | **JV_BIGINT** |
| **4** | float | **JV_FLOAT** |
| **5** | bool | **JV_BOOL** |
| **6** | String | **JV_STRING** |

- 栈效应不变：`[v] → [bool]`；纯 tag 谓词，任意值 tag 都不失败、不分配、恰 1 步。
- validate 规则：`vm.c` 的 `JO_IS_TAG` operand 上限由 2 → **6**；`bc_format.c` 同步；
  `jbc_tool.c` 的 `; tag=` 注解补 `int/float/bool/String`。旧镜像（operand 0..2）语义不变。
- 已与 t4 约定并在工作树实现（`vm.c` 的 `JO_IS_TAG` 分支、`bc_format.c`、`jbc_tool.c`、
  `test_is_tag.c` 的保留-opcode 断言迁到 0x4F）；t4 的 runtime 改动不属于 t3。

### 4.4 契约伪码的栈效应修正（建议 errata 备注）

契约 §6.4(2)/(4) 的 `NEW_ARRAY; <value>; ARRAY_PUSH; STORE_LOCAL` 伪码漏了保留数组的
`DUP`（`JO_ARRAY_PUSH` 是 `[arr, value] → []`）。emitter 按实际 VM 栈语义发射
`NEW_ARRAY; DUP; <value>; ARRAY_PUSH; ...`；行为与契约一致。

## 5. t4 交接（runtime 侧规格，已在当前工作树实现；供复核）

- `JOp` 追加 `JO_IS_CALLABLE 0x4B` / `JO_MAKE_CLOSURE 0x4C` / `JO_CALLABLE_ARITY 0x4D` /
  `JO_BIND_METHOD 0x4E`（operand 0；0x4F 为第一个保留）；`OBJ_CLOSURE = 16`、`JClosure{header, fn, captures}`。
- `JO_IS_CALLABLE`：`JV_BYTECODE_FN` 或 `JV_OBJECT` 且 kind ∈ {OBJ_METHOD, OBJ_CLOSURE}
  （ptr 非 null）→ true；其它（含 null/容器/host JV_FUNCTION/JV_CALLABLE）→ false。
- `JO_MAKE_CLOSURE`：弹 caps(JV_ARRAY，可空) 与 fn(JV_BYTECODE_FN 合法、未 validate 则 validate)；
  `arity + caps.len <= local_count` 防御检查；分配 OBJ_CLOSURE。
- `JO_CALLABLE_ARITY`：fn.arity / bound fn.arity-1（arity==0 视 BAD_TAG）/ closure fn.arity。
- `JO_BIND_METHOD`：弹 fn、receiver（非 null，不查类表）→ `j_lang_bound_method_new` → OBJ_METHOD。
- `JO_CALL` 的 OBJ_CLOSURE 分支：fn 必须是 validated BYTECODE_FN；`argc == fn.arity`；
  `caps` 为 Array 且 `arity+caps.len <= local_count`；跨 `vm_bind_bytecode_frame` 把 closure
  句柄保持成根；帧 fn 槽写 `cl->fn`；成功后把 `caps->items[i]` 复制到
  `stack[callee_index + 1 + fn.arity + i]`（捕获槽 = 参数槽之后的连续 local）。
- `jc` GC：`OBJ_CLOSURE` 标记 fn 与 captures（cell 是 Array 自动覆盖）。
- print.render：`JV_BYTECODE_FN` 的可见名（最后一个 `::` 之后）含 `.` → `<static method Owner.name>`，
  否则 `<function name>`；`OBJ_METHOD` → `<bound method fn名>`；`OBJ_CLOSURE` →
  `<closure fn名>`（保留 `lib$lambda$N` 整名）。容器递归复用。
- 相等（`j_lang_value_eq`）：OBJ_METHOD 的 fn 与 receiver 按值/身份相等；闭包按对象身份。
- validate / bc_format / jbc_tool 同步：0x4B–0x4E 合法且 operand 0；JO_IS_TAG 0..6；旧镜像输出不变。
- ctest：`test_is_callable` / `test_make_closure` / `test_callable_arity` / `test_bind_method` /
  `test_closure_call`（含闭包↔cell↔array 环在 stress GC 下可回收），既有 ctest 全绿
  （t4 已报告其本地新构建全绿）。

## 6. HIR 接口核对（t2 产出，t3 只读使用）

| HIR | 发射 |
|---|---|
| `HirFunction.is_lambda/capture_count` | `emit_function` 原样；arity=`param_count`（不含捕获），locals 含捕获槽；入口只给 `i < param_count` 且 `is_boxed` 的参数建盒。 |
| `HirLocal.is_boxed` | `local_is_out_param` 推广为 `out_param || boxed`；绑定事件新建 cell。 |
| `HirLambdaExpr{function_index, capture_slots}` | §2.3；每次求值新 `JO_MAKE_CLOSURE`；`capture_slots` raw 读；`LOAD_CONST function_refs[fi]`。 |
| `HirMethodRefExpr{function_index, receiver}` | §2.4；receiver 求值一次 → fn 常量 → `JO_BIND_METHOD`。 |
| `HirCallExpr.kind=="callable"` + `callee_expr`/`args` | §2.5；`args` 为源码顺序；`ext_args` 空。 |
| `HirIsExpr{target_type:"Callable"}` | §2.6；`JO_IS_CALLABLE`；negated 再 NOT。 |
| `HirAsExpr{target_type:"Callable"|"Callable?"}` | §2.6；源 any/Callable? → `JO_IS_CALLABLE` 检查。 |
| `HirAsExpr{target_type:"int"|"int?"|...}` | §4；`JO_IS_TAG` 3..6 严格检查。 |
| `HirFunction.has_super_target/super_target_index` | 既有 `emit_function` 写 flags.bit2 + 尾随 class ref（lambda 的 super 路径 l31 实测通过）。 |
| `HirLocal.self_index`（lambda 的 self 捕获槽） | lower 已把 `self` 降为 `HirLocalExpr{index=self_index}`；emitter 经 box-aware load（l28/l29 实测通过）。 |
| link 重定位 | t2 已对 `HirLambdaExpr.function_index`、`HirMethodRefExpr.function_index` + receiver 重定位；跨模块 cm01–cm07、l54–l56 全过。t3 未改 link。 |

## 7. 命令与证据

> 本机 `cmake` 不在 PATH；cmake 用 VS 自带路径
> `Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`。
> 仓库根 `S:\jadeer`；候选镜像与日志在 `C:\temp\closures_t3\`（不写 `build/selfhost`）。

### 7.1 源码检查 / 单 stage 候选

```powershell
runtime\target\release\jadeer.exe check compiler\src
# -> exit 0（无诊断）

$env:JADEER_STAGE1='S:\jadeer\build\selfhost\stage1.jbc'
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o C:\temp\closures_t3\candidate-emitter2.jbc --diagnostics-json C:\temp\closures_t3\candidate-emitter2.json
# -> built；耗时 251.3 s（Debug 旧 seed）
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\closures_t3\candidate-emitter2.jbc
# -> valid C:\temp\closures_t3\candidate-emitter2.jbc (exit 0)
```

| 项 | 值 |
|---|---|
| 旧 seed（未改） | `build/selfhost/stage1.jbc` 1,235,294 B / sha256 `52d22269…ed1d9` |
| t2 基线候选 | 1,271,270 B / sha256 `167ea93b…3f20e` |
| **t3 候选（candidate-emitter2）** | **1,279,731 B / sha256 `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`** |
| validate | exit 0（valid） |

### 7.2 运行期 fixtures / 结构解码

```powershell
python compiler\fixtures\closures_t3_tests\gen_fixtures.py
python compiler\fixtures\closures_t3_tests\closures_t3_run_tests.py `
    --stage1 C:\temp\closures_t3\candidate-emitter2.jbc --report C:\temp\closures_t3\run_report_final.json
# -> closures t3 fixtures: 127 selected, 127 passed, 0 failed
```

每条用例检查：`jadeer build`（JADEER_STAGE1=候选）exit 0 且 diagnostics-json `ok=true`；
`jadeer-jbc validate/info/dump` exit 0；python `.jbc` 函数记录解码（record 尾字节一致、
所有 opcode ≤ 0x4E、0x4B–0x4E operand == 0、JO_IS_TAG operand ≤ 6）；`jadeer-vm <img>` 与
`jadeer run <entry>` 的 stdout 逐字节等于 manifest 期望。127 条镜像聚合的新编码计数：
`JO_IS_CALLABLE 38`、`JO_MAKE_CLOSURE 115`、`JO_CALLABLE_ARITY 296`、`JO_BIND_METHOD 49`、
`JO_IS_TAG selector 3(int) 36 / 4(float) 5 / 5(bool) 6 / 6(String) 4`。
6 条“纯旧语法”探针（i12/i13/lg01–lg04）按设计不含新 opcode，但仍须构建/运行一致。

覆盖：B1–B20 的 run 级类别（lambda 形态/捕获共享/嵌套/循环每轮/逃逸/self/super/模块
static/递归/异常/match/with/动态调用/泛型/抽象/trait/interface/跨模块/GC 环/身份 print/
标量 as 严格检查/绑定事件捕获）由 125 条探针 + 2 条 extra fixtures 覆盖。

### 7.3 compare_native（探针门禁）

```powershell
python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
    --stage1 C:\temp\closures_t3\candidate-emitter2.jbc --report C:\temp\closures_t3\compare_native_emitter2.json
# -> native compare: 195 selected, 195 passed, 0 failed (ext,parity,reject_ok)
python docs\probes\closures\compare_native.py ... --native-class info --report C:\temp\closures_t3\closures-info.json
# -> native compare: 7 selected, 7 passed, 0 failed (info)
python docs\probes\closures\compare_native.py ... --group legacy_smoke
# -> native compare: 4 selected, 4 passed, 0 failed
```

> 这依赖 t4 的 runtime-native（已在新构建中）；见 §0 的说明。

### 7.4 旧 `.jbc` 字节 / 诊断 / 输出不变

```powershell
python compiler\fixtures\closures_t3_tests\closures_t3_legacy_regression.py `
    --old-seed build\selfhost\stage1.jbc --candidate C:\temp\closures_t3\candidate-emitter2.jbc
# -> legacy regression: 467 fixtures (434 top-level, 33 project dirs), 467 passed, 0 failed
```

对 467 个旧 fixture（所有非 `closures_t2_*`/`closures_t3_*` 的顶层 `.jde` 与项目目录）分别用
旧 seed 与候选：`build` exit 相同；成功时 `.jbc` 逐字节相同（sha256 相同）、候选镜像
`jadeer-jbc validate` 0；失败时都不写镜像且 `check --json` 文档逐字段相同；`run` 的 exit
与 stdout 相同。

### 7.5 契约 Verify 命令

```powershell
# cmake 不在 PATH，用 VS 自带 cmake 全路径执行（等价命令）
& 'Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' `
    --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc
# -> ninja: no work to do. exit 0（t4 已构建最新 runtime）

runtime\target\release\jadeer.exe check compiler\src
# -> exit 0

runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde `
    -o C:\temp\jadeer_closure_emitter_smoke.jbc
# -> jadeer: built C:\temp\jadeer_closure_emitter_smoke.jbc；4,206 B；
#    sha256 d9b4cec84b77ac1430b01db683b1ea254192d45baaa8bf1b2ee3e285879bd44c；exit 0
```

另：旧 seed 镜像 `jadeer-jbc validate/info/dump` 均 exit 0。

### 7.6 实现过程中的一次自纠（透明记录）

首版 candidate-emitter1 在 lambda captures 循环里漏了保留 caps 数组的 `DUP`（契约伪码同样
省略），导致有捕获的闭包 `JO_MAKE_CLOSURE` 栈操作数不足（vm-stack-overflow / bad-tag）。
补齐 `JO_DUP 0` 后重建 candidate-emitter2，127/127、195/195、467/467 全过。
另：第一次 legacy 运行有 3 条 `batch1_t4_fail_*` 偶发 exit 3（当时同时在做候选重建，资源
竞争）；空闲后重跑这 3 条与全量回归均一样本相同通过（467/467）。

## 8. 限制 / 残余风险

- t3 不改 runtime-native；“纯 emitter 交付”下新 opcode 镜像的运行依赖 t4；本报告 §7.3 的
  结果是在当前工作树（含 t4 改动）测得，不应被当作“只应用 t3 补丁即可运行”的声明。
- `JO_IS_TAG` selector 3..6 是 append-only 扩展（需 t7 errata）；旧镜像/旧 validate 语义
  不变（0x4F 仍为首个保留 opcode）。
- 类/枚举/接口的 `as` 失败通道仍为既有行为（`str.at("",0)` Host error；不是可捕获
  TypeError）——这是旧批次的既有边界，本批只对 `Callable` 与标量目标实现 oracle 的
  TypeError/null 语义；旧字节不变优先。
- 泛型擦除下的运行期值不再带静态类型；标量 `as` 统一做安全 tag 复查（静态同型来源也查）。
- D-01…D-03 仍按契约：动态 Callable 调用仅纯位置实参、不做实参类型复查、目标签名由
  Sema 在引用点收窄（`UnsupportedCallableSignature`）。
- 无新 JTag、无新 JResult、无新 `.jbc` 记录/字段/版本；`OBJ_CLOSURE` 不序列化。
- `any` 的其它既有边界（成员/下标/算术等）未在本批扩展。
- 未运行三级固定点（属 t9）；`build/selfhost/fixpoint.txt` 的工作树状态是开工前已有改动，
  本批未触碰 `build/selfhost/**`。

## 9. 文件/命令索引

- 规范：`docs/JADEER_CLOSURES_CONTRACT.md`；探针语料：`docs/probes/closures/`。
- emitter：`compiler/src/bytecode/emitter.jde`。
- 运行期 fixtures/测试：`compiler/fixtures/closures_t3_*`、`compiler/fixtures/closures_t3_tests/`。
- 报告原始证据（临时，`C:\temp\closures_t3\`）：`candidate-emitter2.jbc`、`candidate-emitter2.json`、
  `run_report_final.json`、`run_final.log`、`compare_native_emitter2.json`、`compare_native2.log`、
  `closures-info.json`、`info.log`、`legacy_smoke.log`、`legacy_regression2.log`、
  `verify_oracle_check.log`、`verify_smoke.log`、`cmake_build.log` 等。
