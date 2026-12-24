> **t12 更新（t8 F-3 修复）**：host builtin 表已按 Appendix A 最终顺序重排为 id 39..96
> （当前表就是最终表；`J_HOST_BUILTIN_COUNT=96` / `J_HOST_REGISTRY_SLOTS=105`，ABI=1）。
> 本文中“当前 id / 临时表尾 / 待 t10 重排 / 77/86 名单”等表述是当时 task 的历史记录；
> 最终映射与验证证据见 `compiler/fixtures/host_builtins_t12_README.md`。
# t4 实现报告：`Range` 类型与 `for` 遍历 `String` / `Range`

任务：t4（range-dev）。依据：`docs/JADEER_RANGE_STDLIB_CONTRACT.md` §3、§4、§11、§12、§13、
§14、§15.1、§15.2、§16.1、§21（附录 A 的 range.* 行）；整数语义继承
`docs/JADEER_SMALL_INT_FASTPATH_CONTRACT.md`（t3 已落地的 `JV_INT` immediate + BigInt 提升）。
基线：`189962a` + 工作树中 t3 的未提交实现。本任务只改
`compiler/src/`、`runtime-native/`、`compiler/fixtures/`；未改 `docs/`、`runtime/crates/`、
`build/selfhost/`、`benchmark/`。

## 0. 结论（TL;DR）

- 新增不可变值类型 `Range`：`Range(stop)` / `Range(start, stop)` / `Range(start, stop, step)`，
  三个任意精度整数分量（规范形式 `JV_INT` 或规范 `JV_BIGINT`），精确 `len`（可 BigInt），
  只读字段 `.start/.stop/.step`，方法 `size()/is_empty()/has(int)`，结构相等 `==`/`!=`，
  `r[i]` 任意精度索引，`print` 渲染 `range(start, stop[, step])`，不可哈希、不可序列化。
- `step == 0` 在**全部给定实参按源码顺序各求值一次之后**抛出可捕获的内置 `ValueError`
  （`Range(...)` 语言 lowering 发射，`range.new` 之前）；未捕获时 exit 1。
- `for` 新增 `range` 与 `string` 两个 iterable kind：Range 走 `JO_LEN` + `JO_ARRAY_GET`
  的 Range 扩展（`start + i*step`），额外内存 O(1)、不物化；String 走 `str.len` + `str.at`
  （Unicode 标量、每轮新单标量 String），不建 `Array[String]`。既有 Array/Dictionary/Set
  for 的生成代码逐条不变（旧 fixture `.jbc` 抽样 SHA-256 相同）。
- 旧 `range(...)` 内置（1/2 参物化 `Array[int]`，3 参编译期错误）一字不动。
- 旧 `.jbc` 格式/版本/记录 tag 不变；无新 opcode；`J_HOST_ABI_VERSION` 仍 1。
- 新增 7 个 host builtin 行 `range.new`(3)、`range.start/stop/step/size/is_empty`(1)、
  `range.has`(2)；临时追加在当前表尾（见 §5.2，最终需按附录 A 重排为 id 64–70）。
- 新增 10 个正例 fixture、14 个编译期负例、4 个运行期错误 fixture、一个可重复执行的
  验证脚本（`range_for_t4_check.ps1`）与 C 级 `test_range`（553 checks）。
- t4 验证命令通过；旧源码 `.jbc` 字节兼容抽样 15 个单文件 fixture + 2 个项目全部 SAME；
  candidate 自编译得到字节相同的 stage2（见 §7）。

## 1. 改动文件

### 1.1 runtime-native

| 文件 | 改动 |
|---|---|
| `include/jadeer_rt.h` | `JTag` 尾部 append `JV_RANGE = 15`；`JO_ARRAY_GET`/`JO_LEN` 注释补充 Range 扩展（数值/语义不变）。无新公共函数/结构、无 ABI 尺寸变化。 |
| `src/runtime_internal.h` | `JObjKind` 尾部 append `OBJ_RANGE = 17`；`J_GC_KIND_MAX 17 → 18`；`typedef struct JRange { JGcObject header; JValue start, stop, step; }`；内部 helper 声明 `j_range_new/j_range_len/j_range_contains/j_range_index`；`J_HOST_BUILTIN_COUNT 38 → 45`（临时计数，见 §5.2）。 |
| `src/gc.c` | `j_value_is_gc_object` 含 `JV_RANGE`；`gc_push_children` 追踪 `OBJ_RANGE` 的三个 int 字段；`gc_payload_estimate` / `gc_destroy_payload` 将 `OBJ_RANGE` 归入无额外 payload 的 kind（固定大小，可进 free list）。 |
| `src/value_hash.c` | `j_value_equal` 对 `JV_RANGE` 做 `start/stop/step` 结构比较（int 跨表示经既有 `j_value_equal`）；`j_value_hash` 对 `JV_RANGE` 返回 false（`*out` 不写）。 |
| `src/lang_ops.c` | `j_lang_value_eq` 增加 `JV_RANGE` 分支（结构相等，容器内递归）；文件尾实现 `j_range_new`（规范化 + 根保护 + 一次 `gc_alloc_object`）、`j_range_len`（任意精度 floor 公式，可 BigInt，中间值全部 `j_root_push` 保护）、`j_range_contains`（边界 + `(value-start)%step==0`）、`j_range_index`（tag → 负值 → 越界；任意精度正索引；`start + i*step` NF）。 |
| `src/vm.c` | `JO_ARRAY_GET` 接受 `JV_RANGE` 接收者（`JO_ARRAY_SET` 仍 BAD_TAG）；`JO_LEN` 接受 `JV_RANGE` → `j_range_len`（`String` 的字节长语义不变；语言的 `len(String)` 仍走 `str.len`）。错误通道/顺序与数组索引一致。 |
| `src/host_builtins.c` | 追加 7 行（enum `HB_RANGE_NEW…HB_RANGE_HAS`、`j_host_core_table[45]`、thunk 38–44、thunk table[45]）；`host_dispatch` 的 7 个 range.* 分支；`host_render_value` 的 `JV_RANGE` 分支（`range(start, stop)` / `range(start, stop, step)`；嵌套容器同一渲染）；`host_arg_is_int` / `host_arg_is_range` 辅助。既有 38 行/9 Host 类不变。 |
| `src/host_builtins.h` | `j_host_core_table[45]` 声明与注释。 |
| `src/bc_format.c` | `bc_save_discover` 的 default 注释明确 `JV_RANGE → JR_ERR_UNSERIALIZABLE`（行为本就由 default 覆盖；未改 0x03/JV_INT 逻辑、未新增池 tag、未改 load 记录）。 |
| `CMakeLists.txt` | 追加 `test_range` 目标（`tests/test_range.c`，链接 `jadeer_rt`，ctest）。 |
| `tests/test_range.c`（新增） | C 级：构造/字段/len/has、索引（小/大/跨 i64/错误顺序）、相等/不可哈希/渲染、GC stress（BigInt 分量、数组持 Range）、`j_bc_save` 拒绝 Range 常量（553 checks）。 |
| `tests/test_host_builtins.c` | 机械适配新计数：`J_HOST_BUILTIN_COUNT==45`、`J_HOST_REGISTRY_SLOTS==54`，表锚点数组/循环 38→45 并追加 7 行期望（id 39–45、arity、caps=`J_HOST_CAP_NUM`、variadic=false）。既有断言全部保留。 |
| `tests/independent/rnj_check.h` | 静态断言计数 38→45 / 47→54。 |
| `tests/independent/test_rnj_registry.c` | `want[45]` 追加 7 行（id 39–45）与循环 45。 |
| `tests/independent/test_rnj_gc.c` | 注册表 GC 名单 38→45 并追加 7 个 range 名。 |
| `tests/host-builtins-independent/test_hbi_gc.c` | 三处名单/锚点 38→45，计数断言 45/54，追加 7 行；既有检查不变。 |

### 1.2 compiler/src（只用旧 seed 支持的语法 → bootstrap-safe）

| 文件 | 改动 |
|---|---|
| `sema/sema.jde` | `TypeKind` 尾部 `Range`；`Sema.type_range`（`init_types`）；`init_builtins` 加 `Range`；`named_type("Range")`、`type_name_base` / `semantic_type_base_text` / `oracle_ty_name`；`is_allowed_bound_type` 含 Range；`builtin_method_type` 的 `Range.size()/is_empty()/has(int)`；`check_range_call`（1..3 个位置 int 实参：`CallArgumentCount` / `CallArgumentType`；关键字/spread/out 走既有通用 builtin 形态检查 `UnknownKeywordArgument`/`InvalidSpreadArgument`/`InvalidOutArgument`）；`check_len_call_args` 接受 Range；`check_member` 的 Range 分支（`.start/.stop/.step` 为 int 且记录只读节点，`size/is_empty/has` 只允许直接调用，其它 → `UnknownMember`）；`check_assign_target`（只读字段/索引 → `InvalidAssignmentTarget`，`last_index_kind=5`）；索引检查的 Range 分支（仅 int 索引，结果 int）；`eq_compatible` 允许 Range；`x in r`（右操作数 Range）→ `InvalidOperator`；`for` 允许 `TypeKind.Range` 且元素为 `int`；`predeclare_type_names` 对 `class/interface/enum Range` 报 `ReservedName` 并跳过登记；`last_range_field_expr` 字段。 |
| `hir/lower.jde` | `is_builtin_name`/`builtin_return_type` 识别 `Range` → `"Range"`；`sema_type_override_ok` 接受 `"Range"`；`iterable_kind_of("Range")="range"`、`iterable_element_type("Range")="int"`；`index_container_kind("Range")="range"`；`HirIndexTarget`/`HirIndexExpr` 的 range 结果类型 `int`；MemberExpr 的 `r.start/.stop/.step` → `HirHostBuiltinCallExpr{builtin_name:"range.<field>", type_name:"int"}`；`builtin_method_param_types("Range", ...)`；方法调用 `r.size()/is_empty()/has(v)` → `HirHostBuiltinCallExpr`（receiver 为第 1 实参，receiver 只求值一次）；`Range(...)` 作为 builtin 调用（`callee_name="Range"`，type_name `Range`）。 |
| `bytecode/emitter.jde` | `print_type_supported` 接受 `Range`；`is_container_operand_type` 含 `Range`（`==`/`!=` 走 `JO_VALUE_EQ` 深相等）；`host_builtin_arity` 追加 7 个 `range.*`（3/1/1/1/1/1/2）；`emit_builtin_exception_from_stack(cls_name)`（由 `emit_typeerror_from_stack` 泛化）+ `emit_throw_valueerror_literal`；`emit_range_ctor`：1..3 个实参按源码顺序各求值一次到临时槽（1 参：start=0、step=1；2 参：step=1）、`step == 0` → 抛 `ValueError`、否则 `HOST_BUILTIN range.new`(3)；`emit_call` 的 builtin 分支分派 `Range`；`emit_for` 新增 `range` / `string` 分支（range：`JO_LEN` 预算上界一次 + `JO_ARRAY_GET`；string：`str.len` + `str.at`；两者都按既有 for 的 target bind、`emit_bind_local_new_box`、LoopContext break/continue/finally 结构，共用数组/字典/Set 的尾部；旧三个 branch 的发射序列不变）；IndexExpr 的 `range` 分支发 `JO_ARRAY_GET`（fallback 也识别 type_name `Range`）。 |

没有新增 HIR 节点 / AST 节点 / opcode / `.jbc` 记录 tag。没有修改 `emit_range`（旧 range 内置）。

### 1.3 compiler/fixtures（新增）

见 §6。未改任何既有 fixture 或既有 README 的期望。

## 2. `Range` 运行时语义（实现落点）

- 值：`JRange { header; start; stop; step }`，三字段构造时 `j_value_normalize_int`
  归一（小整数 `JV_INT` immediate 不装箱；i64 外规范 BigInt），`step != 0`。
- `len(r)`（`j_range_len`）：`step>0`: `start>=stop → 0`，否则
  `floor((stop-start-1)/step)+1`；`step<0`: `start<=stop → 0`，否则
  `floor((start-stop-1)/(-step))+1`。全程 `j_bigint_*`（接受 int 家族、返回 NF），
  i64 内结果 `JV_INT`，之外规范 `JV_BIGINT`；中间分配全部持 root。
- `r.has(v)`：`v` 必须是语言 int（`j_value_is_int`；动态非 int → `JR_ERR_BAD_TAG`）；
  方向性边界 + `(v-start) % step == 0`；空区间恒 false。
- `r[i]`（`j_range_index`）：非 int → `JR_ERR_BAD_TAG`；`i<0` → `JR_ERR_BAD_VALUE`；
  `i>=len(r)` → `JR_ERR_RANGE`；成功返回 `start + i*step` 的 NF int。
  **正索引为任意精度**（见 §5.1）；数组/其它容器索引规则完全未动。
- `==`/`!=`：结构比较 `start/stop/step`（与对象身份、len 无关）；`JO_EQ`
  （`j_value_equal`）与 `JO_VALUE_EQ`（`j_lang_value_eq`，含嵌套 Array/Tuple/Dict 值/
  Array 成员 `in`）都按结构比较；Range 与非 Range（any 动态路径）→ false。
- 不可哈希：`j_value_hash(JV_RANGE)` → false；编译期 `is_hashable_type(Range)=false`
  → `UnhashableDictionaryKey`/`UnhashableSetElement`。
- GC：`OBJ_RANGE` 追踪三个字段（BigInt 可达）；`J_GC_KIND_MAX=18` 后 free list 正常复用；
  stress 下构造/len/has/index/相等/渲染/数组持 Range 见 `test_range`。
- 序列化：`j_bc_save` 遇 `JV_RANGE` → `JR_ERR_UNSERIALIZABLE`（无新池 tag）。
- 渲染：`print.render`/`print`（顶层与嵌套）→ `range(start, stop)`（step==1）/
  `range(start, stop, step)`；分量十进制任意精度；空 Range 仍打印 `range(...)`。
- 强转/运算：`String(r)`、`<`、`+` 等维持 `CallArgumentType`/`InvalidOperator`；
  `as Range` / `is Range` 维持 `InvalidTypeTest`。

## 3. `for` 语义

- **for String**：`tmp_s = s`（只求值一次）→ `tmp_n = str.len(tmp_s)`（标量数）→
  `tmp_i = 0` → while `tmp_i < tmp_n`: `c = str.at(tmp_s, tmp_i)`；每轮新单标量 String；
  bind target（boxed 目标走 `emit_bind_local_new_box` 每轮新 cell）；body；`tmp_i += 1`。
  不建 `Array[String]`；`len(c)==1`；空串 0 轮。
- **for Range**：`tmp_r = r`（只求值一次）→ `tmp_n = JO_LEN(tmp_r)`（一次预算，
  可为 BigInt）→ `tmp_i = 0` → while `tmp_i < tmp_n`: `x = JO_ARRAY_GET(tmp_r, tmp_i)`
  （Range 扩展 → `start + i*step`，任意精度、无 i64 回绕）→ bind/body → `tmp_i += 1`。
  不建 `Array[int]`/Tuple；额外内存 O(1)（4 个临时槽）；`Range(0, 10^30)` 3 轮 break
  即常数内存（见 `range_t4_pos_lazy.jde`）。
- 目标类型：String→`String`，Range→`int`；显式/错误目标由既有 `ForTargetTypeMismatch`
  检查（未改）；nullable → `InvalidForIterable`（未改文案）；Tuple → 既有
  `UnsupportedSemanticFeature(TupleIteration)`；`any` 迭代既有 emitter 拒绝。
- 控制流：break/continue/return/raise/finally、嵌套、每轮捕获 cell、循环变量可写
  都复用既有 for 结构（fixtures 覆盖）。
- 既有 Array/Dictionary/Set 发射序列无变化（见 §7 字节回归）。

## 4. 调用/诊断

- `Range(...)` positional-only：`Range()`/`Range(1,2,3,4)` → `CallArgumentCount`
  （文案 `Range expects 1 to 3 positional arguments, found N`，span=整调用）；
  `Range(1.0)`/`Range(true)`/`Range("1")`/`Range(1,2,3.0)`/`Range(1,2,null)`/
  `Range(anyValue)` → `CallArgumentType`（span=该实参）；关键字 → `UnknownKeywordArgument`；
  `*` → `InvalidSpreadArgument`；`out` → `InvalidOutArgument`；`var f = Range`（值引用）
  → `InvalidCallableTarget`（既有 builtin 值引用族）。
- 只读：`r.start = …` / `r.stop = …` / `r.step = …` / `r[i] = …` / `r[i] += …` →
  `InvalidAssignmentTarget`（span=成员名/整索引，沿用异常 `.message` 的只读路径）。
- 不支持：`Range(1) < Range(2)`、`1 in Range(3)`、`Range(1) + Range(2)` →
  `InvalidOperator`；`as Range` / `is Range` → `InvalidTypeTest`；
  `Dictionary[Range,int]` / `Set[Range]` / 以 Range 为字面量键 → `Unhashable*`。
  （`Range(0,3) in [Range(0,3)]` 是 Array 成员测试，**合法**，见 `range_t4_pos_eq_print.jde`。）
- `Range` 保留类型名：`class Range` / `interface Range` / `enum Range` → `ReservedName`
  （span=名字）。
- nullable：`var c: Range = null` → `TypeMismatch`；`Range?` 上 `.size()` → `NullableAccess`；
  `len(r?)` → `CallArgumentType`；`for x in r?` → `InvalidForIterable`；收窄后全部可用。
- 运行期：`Range(0,10,0)` → 可捕获 `ValueError`（`except ValueError`/`Exception`/
  `BaseException` 均可）；求值顺序：全部给定实参先于抛错（fixture 中 `eval a/b/c` 在
  `caught after effects` 之前）；未捕获 → exit 1、stderr 含 `Uncaught ValueError: range step
  must not be zero`。Range 索引错误走 VM 运行期错误、不可被 except 捕获：负索引 →
  `runtime error bad-value`（exit 5），越界（含 BigInt 越界）→ `runtime error range`
  （exit 5）——与 Array 索引同一通道。

## 5. 对契约的偏差 / 需要在 t10 errata 记录的事项

### 5.1 Range 正索引采用任意精度（已获 captain 决定）

契约 §3.5 写“`i` 超出 int64 范围 → `JR_ERR_RANGE`”，但 §15.1 的 RNG-P-03 明确要求
`Range(0,10^30)[10^20] == 10^20`。captain 裁定以 RNG-P-03 为准：**Range 的正索引只要是
语言 int（`JV_INT` 或规范 `JV_BIGINT`）且 `< len(r)` 就成功**，返回 NF 精确值；
负值 → VM `BAD_VALUE`；`>= len(r)` → VM `RANGE`；非 int → VM `BAD_TAG`。
`Range(0,3)[10^20]`、`Range(0,3)[INT64_MAX]` 仍按越界 `RANGE` 失败（RNG-N-03 全部通过）。
**数组/元组/字符串等其它容器的 fit-i64 索引规则没有改变**（`vm_stack_index` 未动）。
覆盖：`range_t4_pos_bounds.jde`（大索引成功）、`range_t4_rte_index_big/out/neg.jde`、
`test_range` 的 `test_index`。t10 需在 errata 中记录“§3.5 的 fits-i64 语句被 RNG-P-03 覆盖”。

### 5.2 host 行暂时追加在表尾（id 39–45）

`range.new/start/stop/step/size/is_empty/has` 的**名字、arity、行为严格按附录 A**（最终
id 64–70），但 t5/t6/t7 的行尚不存在，故当前按任务顺序追加在 `j_host_core_table` 尾部，
临时行号/id 为 39–45；`J_HOST_BUILTIN_COUNT=45`。`.jbc` 的 HOST_BUILTIN 记录只按**名字**
绑定（`j_host_builtin`/`host_find_builtin` 线性查名），不依赖行号，所以行为正确。
**最终集成/t10 必须按附录 A 的最终顺序重排表（range.* → id 64–70）并同步
`J_HOST_BUILTIN_COUNT=96`**；重排后 `range.*` 的 id 字段应分别为 64..70。
由此本轮机械更新了 4 个既有 C 测试里硬编码的 38/47 计数与名单（见 §1.1）；t5–t7 追加行
时需要再次同步这些名单（建议届时统一改成 `J_HOST_BUILTIN_COUNT` 驱动）。

### 5.3 其它实现选择（L2，README 记录）

- `ReservedName`：为 `class/interface/enum Range` 增加了显式保留名检查（基线实际上允许
  `class String`；按契约 §3.1/§12.3 “Range 成为保留类型名”实现并测试）。
- 原始 `range.new`（绕过语言 lowering 的动态路径）收到 `step==0` → `JR_ERR_BAD_ARG`
  → `HostBadArg`（语言路径永远先抛 `ValueError`，不得到达该分支）；非 int 实参 →
  `JR_ERR_BAD_TAG`（VM 不可捕获）。`range.has` 非 int 值同理。
- `range.*` 行的 `caps` 使用描述性的 `J_HOST_CAP_NUM`（契约未冻结 caps 值，仅
  id/name/arity/行为冻结）。
- `x in r`（右操作数为 Range）→ `InvalidOperator`（§3.3）；左操作数 Range 的普通
  Array 成员测试不受影响。
- `Task[Range]` 的语言级 fixture 无法编写：当前自举 parser 没有 `await` 表达式/`signal`
  （仓库内没有可编译的协程 fixture；`TokenKind.Await` 仅在 `can_start_expr` 出现）。
  Range 的 GC 追踪通过 C 级 stress（BigInt 分量、Array 持 Range、Range 经闭包/对象字段
  可达）覆盖；`test_range` + `range_for_t4_pos_interactions.jde`。
- 旧 `range(...)` 与 oracle 的既有分歧（native 物化 Array、3 参报错）按要求保留；oracle
  未改。`Range(...)`、Range `==`/索引是 native 扩展，**无 oracle parity**。
- `Range` 不提供 `+`/`<`/`in`/`String()`/`as`/`is`，不实现 t5–t7 的 String/Array/Dict
  /std.* 新 API；Range 不进入常量池（语言只会运行时 `range.new`）。

## 6. Fixtures

所有 fixtures 位于 `compiler/fixtures/`。精确期望 stdout/诊断序列同时保存在
`range_for_t4_check.ps1` 内（正例 `$Pos`、负例 `$Neg`、运行期错误 `$Rte`）。

### 6.1 正例（`jadeer run`，exit 0，stdout 精确匹配）

| fixture | 覆盖 |
|---|---|
| `range_t4_pos_construct.jde` | RNG-P-01/06：8 种构造（含负步长/空区间）的逐元素值、len/size/is_empty、start/stop/step、has 边界与成员、默认 start/step |
| `range_t4_pos_bounds.jde` | RNG-P-02/03：`Range(0,10^30)` len 与字段（BigInt）、`Range(-10^20,10^20,7)` len=28571428571428571429、跨 i64 上下界迭代（INT64_MAX-1..+2、INT64_MIN 附近）、±2^63、大索引 `r[10^20]`、`r[big-1]`、has BigInt |
| `range_t4_pos_eq_print.jde` | RNG-P-05：结构相等/不等（同 len 不同 stop、默认 step 显式化）、嵌套 Array/Tuple/Dictionary 值深相等、print 顶层/嵌套/负 step/BigInt 边界/空 Range、any 动态跨类型相等、`Range in [Range]` 成员测试 |
| `range_t4_pos_lazy.jde` | RNG-P-04：`10^30` Range 3 轮 break、负步长、空区间 0 轮、break/continue/return/raise/finally、嵌套循环 |
| `range_t4_pos_valueerror.jde` | RNG-N-02 可捕获部分：字面量/运行期计算/函数返回 zero 的 step==0 分别被 ValueError/Exception/BaseException 捕获；三实参副作用顺序；后续正常 Range 不受影响 |
| `range_for_t4_pos_string.jde` | FOR-P-01：ASCII/CJK/emoji/组合字符/空串/LF/CRLF/NUL/tab/空格；每轮 `len(c)==1` 且为 String；`for c: String`；标量数==`len(s)`；写循环变量；拼接还原原串 |
| `range_for_t4_pos_string_control.jde` | FOR-P-02：break/continue/嵌套/reduce 式闭包捕获（每轮独立 cell、含直接捕获目标与捕获体局部）、return、raise+except+finally、iterable 只求值一次、空串、循环体 try/finally |
| `range_for_t4_pos_range_control.jde` | FOR-P-03：`10^30` 早 break、负步长/continue、跨 i64 迭代（升/降）、空区间、闭包捕获每轮 cell、目标可写、iterable 一次、finally、嵌套 |
| `range_for_t4_pos_interactions.jde` | §11.3：`T: Range` / `T: String` 泛型上界视图、无界 T 的 `==`、`Range?`/`String?` 收窄、Array/Tuple/Dictionary/Object 字段持 Range、闭包返回 Range（any）、nullable Range 打印、泛型 String 迭代 |
| `range_t4_project/`（`lib.jde`/`main.jde`） | §11.3 跨模块（`--sema-root compiler/fixtures/range_t4_project`）：导入函数返回 Range、导入类的方法/字段 Range/for Range、跨模块 for String、len/字段/has/索引/相等/打印 |

实际验证结果：`range_for_t4: PASS (10 positive, 14 negative, 4 runtime-error)`。

### 6.2 编译期负例（`jadeer check --json` exit 4、ok=false；`line:col code` 序列）

| fixture | 诊断（`line:col code`，按输出顺序） |
|---|---|
| `range_t4_neg_args.jde` | `4:21 CallArgumentCount` \| `5:21 CallArgumentCount` \| `6:27 CallArgumentType` \| `7:27 CallArgumentType` \| `8:27 CallArgumentType` \| `9:33 CallArgumentType` \| `10:33 CallArgumentType` \| `11:28 CallArgumentType` |
| `range_t4_neg_forms.jde` | `5:26 UnknownKeywordArgument`（`Range(stop=1)`）\| `6:32 UnknownKeywordArgument`（`Range(1,2,step=3)`）\| `7:26 InvalidSpreadArgument` \| `8:32 InvalidOutArgument` |
| `range_t4_neg_immutable.jde` | `4:7 InvalidAssignmentTarget`（r.start）\| `5:7 InvalidAssignmentTarget`（r.stop）\| `6:7 InvalidAssignmentTarget`（r.step）\| `7:5 InvalidAssignmentTarget`（r[0]）\| `8:5 InvalidAssignmentTarget`（r[0]+=1） |
| `range_t4_neg_ops.jde` | `4:11 InvalidOperator`（<）\| `5:11 InvalidOperator`（1 in Range(3)）\| `6:23 InvalidTypeTest`（as Range）\| `7:16 InvalidTypeTest`（is Range）\| `8:11 InvalidOperator`（+） |
| `range_t4_neg_hash.jde` | `3:23 UnhashableDictionaryKey` \| `4:16 UnhashableSetElement` \| `5:24 UnhashableDictionaryKey` \| `5:39 UnhashableDictionaryKey` \| `6:17 UnhashableSetElement` \| `6:27 UnhashableSetElement` |
| `range_t4_neg_nullable.jde` | `3:5 TypeMismatch`（var Range = null）\| `5:11 NullableAccess`（r.size()）\| `6:15 CallArgumentType`（len(r?)）\| `7:5 InvalidForIterable`（for x in r?） |
| `range_t4_neg_value_ref.jde` | `3:18 InvalidCallableTarget`（var f: any = Range） |
| `range_t4_neg_reserved.jde` | `2:7 ReservedName`（class Range） |
| `range_t4_neg_reserved_interface.jde` | `2:11 ReservedName`（interface Range） |
| `range_t4_neg_reserved_enum.jde` | `2:6 ReservedName`（enum Range） |
| `range_for_t4_neg_target.jde` | `3:12 ForTargetTypeMismatch`（for c: int in "abc"）\| `5:12 ForTargetTypeMismatch`（for x: String in Range(3)） |
| `range_for_t4_neg_nullable.jde` | `5:5 InvalidForIterable`（for c in String?）\| `7:5 InvalidForIterable`（for x in Range?） |
| `range_t4_neg_index_type.jde` | `3:20 IndexTypeMismatch`（Range(3)[1.0]）\| `4:20 IndexTypeMismatch`（["0"]）\| `5:20 IndexTypeMismatch`（[true]） |
| `range_t4_neg_methods.jde` | `4:17 CallArgumentType`（has("1")）\| `5:17 CallArgumentType`（has(1.0)）\| `6:11 CallArgumentCount`（size(1)）\| `7:11 CallArgumentCount`（is_empty(1)）\| `8:17 UnknownKeywordArgument`（has(v = 1)）\| `9:13 UnknownMember`（r.foo()） |

### 6.3 运行期错误（`jadeer run`）

| fixture | exit | stderr 关键内容 |
|---|---:|---|
| `range_t4_rte_step_zero.jde` | 1 | `Uncaught ValueError: range step must not be zero` |
| `range_t4_rte_index_neg.jde` | 5 | `runtime error bad-value` |
| `range_t4_rte_index_out.jde` | 5 | `runtime error range` |
| `range_t4_rte_index_big.jde` | 5 | `runtime error range`（BigInt 越界索引） |

### 6.4 验证脚本

```powershell
# 仓库根；candidate.jbc 必须是用新 compiler/src 由旧 seed 编出的新编译器镜像
powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\range_for_t4_check.ps1 `
    -Stage1 build\t4\candidate.jbc
# 期望最后一行：range_for_t4: PASS (10 positive, 14 negative, 4 runtime-error)
```

脚本参数：`-Jadeer <jadeer.exe>`（默认 `runtime-native\out\build\x64-Release\jadeer.exe`）、
`-Stage1 <candidate.jbc>`（或预设 `JADEER_STAGE1`）。默认的
`build/selfhost/stage1.jbc` 是旧 seed，不认识 `Range(...)`。

## 7. 验证命令与证据（均在仓库根执行）

### 7.1 必需验证命令

```powershell
cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc
# → 重新编译并链接 jadeer_rt / jadeer-vm / jadeer-jbc（exit 0）
runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src
# → "jadeer: check ok: compiler\src\main.jde"（exit 0；本次 43.6 s）
```

说明：本 shell 中 `cmake` 不在 PATH；实际用的是构建缓存
`runtime-native\out\build\x64-Release\CMakeCache.txt` 记录的 VS CMake
（`Z:\Program Files\Microsoft Visual Studio\2022\Community\...\cmake.exe`），
并在 VS 2022 `vcvars64.bat` 环境下执行（MSVC 需要 INCLUDE/LIB 才能找到 stdbool.h）。

### 7.2 candidate 编译器与 bootstrap-safe / 自编译

```powershell
# 旧 seed（SHA-256 596A433D…7073C）编译当前 compiler/src → candidate（不覆盖 build/selfhost）
runtime-native\out\build\x64-Release\jadeer-vm.exe build\selfhost\stage1.jbc --entry main `
  --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- `
  compiler/src/main.jde --emit-jbc build\t4\candidate.jbc --sema-root compiler/src
# → JBC: wrote build/t4/candidate.jbc bytes 1290877 modules 19 functions 916 ... entry main
# 该 candidate 的 SHA-256: B684717DB288756C72C98A017423CAB9DAD091C6441D06E7910BB1ED10BA9ABF
# 再用 candidate 编译 compiler/src → candidate_stage2.jbc（字节相同）
jadeer-vm.exe build\t4\candidate.jbc --entry main ... -- compiler/src/main.jde `
  --emit-jbc build\t4\candidate_stage2.jbc --sema-root compiler/src
# → bytes 1290877，SHA-256 同为 B684717D…9ABF（单 stage 自编译即固定点；仅在 build/t4 临时目录）
```

- 旧 seed check 通过（§7.1）说明 `compiler/src` 新增代码只用旧 seed 认识的语法
  （bootstrap-safe；未在 compiler/src 使用 Range/for String/新方法/std 新 API）。
- 旧 seed 文件本身未被改写；`jadeer-jbc validate build/selfhost/stage{1,2,3}.jbc` 均为
  `valid`（新 runtime 可加载旧镜像）。

### 7.3 测试

| 命令/范围 | 结果 |
|---|---|
| `ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure -j 4` | `100% tests passed, 0 tests failed out of 34`（含新增 `test_range`） |
| `runtime-native\out\build\x64-Release\test_range.exe` | `test_range: all 553 checks passed` |
| `ctest --test-dir runtime-native\out\build\x64-Release-independent -C Release -R 'rnj\|vm0\|value\|rna'` | `100% tests passed, 0 tests failed out of 14`（含更新名单的 `test_rnj_registry/gc`） |
| `x64-Debug-host-builtins-independent` 的 `test_hbi_gc.exe <jadeer-vm> <jadeer-jbc>` | `hbi gc OK (26846 checks)`（更新 45 行名单后） |
| `x64-Release-independent` 全量构建 | 成功（更新 `rnj_check.h` 计数断言等后） |
| `scripts\test-jadeer-cli.ps1 -Jadeer <jadeer.exe> -Vm <jadeer-vm.exe> -Stage1 build\t4\candidate.jbc -SkipSlow` | `ALL 844 assertions passed` |
| `scripts\test-jadeer-project-commands.ps1 -Jadeer <jadeer.exe>`（`JADEER_STAGE1=candidate`） | `passed=690 failed=0 skipped=1` → `RESULT PASS` |
| `compiler\fixtures\range_for_t4_check.ps1 -Stage1 build\t4\candidate.jbc` | `range_for_t4: PASS (10 positive, 14 negative, 4 runtime-error)` |

### 7.4 旧 `range()` / 旧 `.jbc` 字节回归

- 旧 `range(...)`：`range(3)`/`range(2,6)`/`len(range(5))`/`for i in range(4)` 仍产出
  物化 `Array[int]` 与旧输出；`range(0,10,2)` 仍为 emitter 编译期错误
  `range with 3 argument(s) is not supported by the minimal emitter ...`（未改 `emit_range`）。
- **旧源码 → `.jbc` 字节 SHA-256 相同**（旧 compiler = `build/selfhost/stage1.jbc`，
  新 compiler = `build/t4/candidate.jbc`；同一源同一路径；共 15 个单文件 + 2 个项目）：
  `jbc_smoke`、`jbc_while`、`jbc_fs_bytes`、`jbc_class_ctor`、`jbc_class_inherit`、
  `jbc_containers_frontend`、`jbc_container_dict`、`jbc_container_set`、
  `jbc_container_tuple`、`jbc_enum`、`jbc_phase2_std`、`jbc_phase2_utf8_float`、
  `closures_t2_l22_capture_for_loop_variable_per_iteration`、`exc_t3_finally_matrix_pos`、
  `batch1_t2_flow_pos`（含旧 `range`）——全部 SAME；
  项目模式 `call_t3_project`、`gen_t2_project`（`--sema-root`）也 SAME。
- 新 runtime 加载并验证旧 seed stage1/2/3 均 `valid`；旧 `.jbc` 文件未被改写。
- 既有 fixture / README 的期望输出与诊断字节未改（本次只在 `compiler/fixtures/` 新增
  `range*` 文件与本 README）。既有 CLI/项目命令脚本全绿（§7.3）。

## 8. 测试矩阵映射（§15.1 / §15.2）

| 契约条目 | 落点 |
|---|---|
| RNG-P-01 构造/字段/空区间/倒序 | `range_t4_pos_construct.jde`；`test_range.c` `test_new_fields_len` |
| RNG-P-02 大边界/跨 i64/±2^63/NF | `range_t4_pos_bounds.jde`；`test_range.c` `test_index` 的 cross-i64/BigInt 检查 |
| RNG-P-03 索引（含大索引） | `range_t4_pos_bounds.jde`；`test_range.c` `test_index`（`[10^20]`） |
| RNG-P-04 懒/空/控制流 | `range_t4_pos_lazy.jde`、`range_for_t4_pos_range_control.jde`（`10^30` 3 轮 break） |
| RNG-P-05 相等/打印/嵌套 | `range_t4_pos_eq_print.jde`；`test_range.c` `test_equality_hash_render` |
| RNG-P-06 字段/方法 | `range_t4_pos_construct.jde`、`range_for_t4_pos_interactions.jde`；`test_range.c` |
| RNG-N-01 编译期负例 | `range_t4_neg_args/forms/immutable/ops/hash/nullable/value_ref/reserved*_*.jde`（§6.2） |
| RNG-N-02 运行期 ValueError/副作用顺序 | `range_t4_pos_valueerror.jde`、`range_t4_rte_step_zero.jde` |
| RNG-N-03 索引错误 | `range_t4_rte_index_neg/out/big.jde`、`range_t4_neg_index_type.jde` |
| RNG-GC | `test_range.c` `test_gc_tracing`（stress；BigInt 分量/数组持 Range）；闭包/对象字段持 Range 在 `range_t4_pos_interactions.jde` |
| Range 不可序列化 | `test_range.c` `test_unserializable`；`bc_format.c` default 路径 |
| FOR-P-01 for String Unicode | `range_for_t4_pos_string.jde` |
| FOR-P-02 for String 控制流/捕获/作用域 | `range_for_t4_pos_string_control.jde` |
| FOR-P-03 for Range | `range_t4_pos_lazy.jde`、`range_for_t4_pos_range_control.jde` |
| FOR-P-04 旧 for 回归 | 旧 fixtures 字节 SAME（§7.4）；`test-jadeer-cli`/`project-commands` 全绿 |
| FOR-N 诊断 | `range_for_t4_neg_target.jde`、`range_for_t4_neg_nullable.jde`、`range_t4_neg_nullable.jde` |
| §11.1 int fast path | 运行时只用 `j_bigint_*`（int 家族、NF）；`test_range.c` 断言结果 tag（小值 `JV_INT`、越界 `JV_BIGINT`）；Range 构造不 box 小整数、迭代每轮只分配必要目标值 |
| §11.2 调用语法 | `range_t4_neg_forms.jde`（关键字/spread/out）；默认只尾部常量填充（低层 lowering） |
| §11.3 异常/nullable/generics/跨模块 | `range_t4_pos_valueerror.jde`；`range_for_t4_pos_interactions.jde`；`range_t4_neg_nullable.jde`；`range_t4_project/` |
| §13 兼容 | §7.4 |

## 9. 给 t8 / t9 / t10 的交接

- **t8**：用旧 seed 重建 candidate（命令 §7.2），再跑 §7.3/§7.4 与
  `range_for_t4_check.ps1`；独立验证 Range 运行时与 `test_range`；记录 oracle parity
  仅适用于 for String 的语义候选（本任务未运行 oracle，不改 oracle）。
- **t9**：审核 §5 的偏差（特别是 §5.1 任意精度索引、§5.2 行序）与 `compiler/src` 的
  bootstrap-safe；确认无新 opcode/记录 tag、未改 `emit_range`/`vm_stack_index`/旧 for。
- **t10**：把 host 表重排到附录 A 最终顺序（range.* → id 64–70，总 96 行/105 slots），
  更新 docs 的 Range/for/String 新能力与 errata（§5.1 §5.2 §5.3），重跑三级固定点
  （本次 scratch 已看到 candidate→stage2 字节一致）与 benchmark。
