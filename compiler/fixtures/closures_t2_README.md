# closures_t2_* 前端实现报告（t2：闭包 / lambda / 函数值 / Callable）

本文件是 t2（Parser / AST / Sema / HIR-lowering / link）的实现报告与 fixture 说明。
规范来源：`docs/JADEER_CLOSURES_CONTRACT.md`（t1 冻结）与 `docs/probes/closures/cases.json`。
本批只改 `compiler/src/**`、`compiler/fixtures/closures_t2_*`、`compiler/fixtures/closures_t2_tests/**`；
没有修改 `bytecode/emitter.jde`、`runtime-native/**`、`build/selfhost/**`。

## 0. 结论摘要

- Parser/AST/dump/view、Sema（类型/函数值/方法引用/动态调用/lambda/捕获/诊断）、
  HIR/lowering/link/dump 全部实现；`compiler/src` 保持 bootstrap-safe（旧 stage1 可编译）。
- 用 **Rust oracle 执行修改后的 `compiler/src`** 做纯前端门禁（见 §6）：
  - parity L1：**6/6**（ce01–ce06）code/message/span 逐项一致（phase=sema）。
  - 负例（parity L2 29 + L3 1 + ext reject 25 + reject_ok 9）：**70/70** 按期望拒绝，
    且 `--emit-jbc` 失败路径 **不写 .jbc**。
  - 正例（parity 无 level 56 + ext run 69）：**125/125** Sema 零诊断、
    **125/125** lowering 产出 HIR；HIR 中无 unknown/expr kind 调用、无
    HirMemberExpr/HirNameExpr/HirErrorExpr 残留（l62 的泛型显式类型实参已擦除）。
- 新增 `closures_t2_*` fixtures：**202** 条（128 正例 + 74 负例；含 10 个项目/跨模块目录）；
  另有 `compiler/fixtures/closures_t2_tests/run_frontend_tests.py` + `manifest.json` 可重放门禁。
- 单 stage 候选（旧 `build/selfhost/stage1.jbc` 编译当前 `compiler/src`）：
  `validate` 退出 0；字节数/SHA-256 见 §6.4。未写入 `build/selfhost/**`。
- 旧 fixtures **434** 个：旧 seed 与候选（新源码）的 native `check --json`
  （ok / exit / 每条 error 的 phase+code+message+startLine+startColumn）逐项 **0 差异**。
- 旧回归对拍：`--group legacy_smoke` **4/4**、`--group errors` **35/35**、
  `--native-class reject_ok` **9/9**（候选 stage1）。
  需要发射新 HIR 的 parity/ext 正例在 t3/t4 完成前会 `phase=emit` 失败
  （`call kind not supported ...: callable` / `unresolved expression in HIR` /
  `as target type 'int' ...` / `print argument type 'Callable' ...`），这是 t3 范围。

## 1. 改动文件（compiler/src）

| 文件 | 内容 |
|---|---|
| `ast/ast.jde` | 新增 `LambdaExpr`（params/ret_ty/body/is_expression_body/ordinal；Sema 标注 `captures`、`params_validated`）；`CallExpr.is_dynamic_callable` 标注。 |
| `parser/parser.jde` | `parse_lambda` / `parse_lambda_param`（`func(` → lambda；形参只能是 `name: type`；缺省/varargs/kwargs/out/类型实参/缺 `->`/缺参数类型均报语法错）；表达式体归一化为 `Block([ReturnStmt(expr)])`；`lambda_ordinal`（按 `func` 记号源文本顺序，嵌套计入，模块各自从 0）；`delim_depth` 跟踪 `(`/`[`/`{`，block body 仅深度 0；表达式体必须在冒号同一逻辑行（括号内换行 = 语法拒绝）；语句开头的 `func(` 报语法错（不成为 lambda 语句）。 |
| `ast/dump.jde`、`ast/view.jde` | `LambdaExpr` 的文本/HTML 视图（ordinal、expression_body、参数+类型、返回类型、body）；旧节点输出不变。 |
| `sema/sema.jde` | 新 `TypeKind.Callable`（不透明、不可参数化、可空、容器/泛型实参/上界）；`Callable` 类型解析/显示/可赋值/相等/可哈希/条件/`is`/`as`；函数值引用解析与拒绝表；D-02 签名收窄；动态调用（D-01/out/arity 结果 any）；`check_lambda`（形参/返回/DA/return/MissingReturn/控制流边界/self/super）；捕获（自由变量、传递闭包、按 Symbol 身份去重、按源位置排序）；捕获点 DA 与 out 形参诊断；lambda 在 const/默认参数（NotConstantExpression）。 |
| `hir/hir.jde` | `HirLocal.is_boxed`；`HirFunction.is_lambda`、`capture_count`；`HirLambdaExpr`（function_index/capture_slots/name/module_name）；`HirMethodRefExpr`（function_index/name/module_name/symbol_id/owner_class/receiver）。 |
| `hir/lower.jde` | `lower_lambda_expr`（合成函数、捕获槽解析、被捕获外层 local 置 `is_boxed`、lambda 帧 locals 布局、self/super 上下文）；函数值引用类型 `Callable`；`HirMethodRefExpr` 生成（`p.m`/`self.m`/裸 `m`/trait 复制方法）；动态调用 `kind="callable"`；模块别名 `import m [as a]` 的函数值/直接调用/模块级 var；lambda 体内泛型擦除遍历。 |
| `hir/link.jde` | `HirLambdaExpr.function_index`（按 module_name 重定位）与 `HirMethodRefExpr.function_index` / receiver 重定位。 |
| `hir/dump.jde` | lambda/方法引用节点、is_lambda、capture_count、boxed 标记、has_super_target/super_target_index（旧程序只多稳定字段）。 |
| `hir/project.jde` | 把 `module_aliases` 传给 Lowerer（模块限定引用的跨模块解析）。 |

## 2. 支持范围（前端）

### 2.1 Callable 类型与值

- `Callable`（不透明；`TypeKind.Callable`）可作为局部/参数/返回/字段/static var/模块 var/
  `Array[Callable]`/`Tuple[...]`/`Dictionary[K, Callable]`/泛型实参/上界 `[T: Callable]`；
  可空 `Callable?` 沿既有局部流收窄（`!= null` / 早退 / `is`）。字段/下标/模块 var 不参与收窄。
- 不能参数化：`Callable[int]` → `TypeArgumentCount`（"Callable does not take type arguments"）。
- 函数/方法引用（值上下文）：
  - 顶层/`from m import f`/模块别名 `m.f`/`a.f` → `HirFunctionRefExpr`（type `Callable`）；
  - 静态方法 `C.m`/`Sub.m`/`G[int].m`/类体内裸静态名 → `HirFunctionRefExpr`；
  - 绑定实例方法 `p.m`/`self.m`/实例方法体内裸 `m`（含 trait 使用类上的复制方法、泛型类方法）
    → `HirMethodRefExpr`，静态解析目标（按接收者静态类型沿继承链/trait 视图）+ receiver；
  - 抽象方法引用、接口接收者方法引用、构造器 `C.new`、内建函数/方法、`super.m` 值、
    类名取实例方法、实例取静态成员、静态上下文裸实例方法、trait 名限定 → 既有码/新码拒绝（§3）。
- D-02：目标签名带默认值/`*args`/`**kwargs`/`out` → 引用点 `UnsupportedCallableSignature`
  （span=被引用名；顶层/静态/绑定方法都覆盖）。泛型函数的类型参数（形参类型含 T）不影响。
- 比较/运算：`Callable` 与 `Callable`（含可空）可 `==`/`!=`；与其它类型 `InvalidOperator`；
  不可哈希（Dictionary key / Set 元素）；不能作 bool 条件（`ConditionMustBeBool`）；
  `is Callable` 对任意操作数合法；`as Callable` 来源仅 `any`/`Callable`/`Callable?`
  （`int as Callable` → `InvalidTypeTest`；`as any` 仍非法）；`null` 字面量→非空 `Callable`
  报 `NullLiteralNotAllowed`；`any`→`Callable` 不隐式（`TypeMismatch`）；
  `const F: Callable = f`（模块/类/局部）→ `NotConstantExpression`。
- 若内部 `TypeKind.Function`（调用签名视图）被作为值使用（命名函数/方法裸名），
  可赋值/比较/分支连接/条件检查都按 `Callable` 处理（`Function ↔ Callable` 视为同一值类型；
  不向用户暴露签名类型；`Callable` 自己仍是独立的 kind，不走静态调用签名检查）。

### 2.2 动态调用

- callee 静态类型 `Callable`（含 `[T: Callable]` 的 T；view 后判断）：
  结果 `any`；实参不静态检查（不产生 CallArgument*）。
- D-01：关键字 → `UnknownKeywordArgument`（span=关键字名）；`*`/`**` → `InvalidSpreadArgument`
  （span=实参）；显式 `out` → `InvalidOutArgument`（message=
  "dynamic calls do not support explicit 'out' arguments"，span=实参，L1 ce06）。
  即使拒绝也继续检查实参表达式（避免漏诊）。
- 未收窄的 `Callable?` 直接调用 → `NullableAccess`
  （message "nullable callable must be narrowed before it can be called"，span=整个调用，L1 ce05）。
- 动态调用结果（`any`）直接用于需要具体类型的上下文（初始化/赋值/实参/返回）→
  `TypeMismatch`（ce34；`var r: any = f(1)`、`f(1) as int` 等不受影响）。
  `any` 值的调用边界保持既有行为（不在本批扩展）。
- Lower：`HirCallExpr{kind:"callable", callee_expr, args(源码位置序), type_name:"any"}`。
  实参求值顺序、callee 一次求值、编号检查的指令序列由 t3 发射（契约 §6.4(5)）。

### 2.3 lambda / 闭包

- `func (params) -> T : block`（括号深度 0；`:` 后 NEWLINE+INDENT suite）或
  `func (params) -> T : expr`（同一逻辑行单个表达式；归一化为 `Block([ReturnStmt(expr)])`）。
- 表达式类型恒 `Callable`；`Expr.sema_type="Callable"`；HIR `type_name="Callable"`。
- 体按函数检查：形参新作用域、返回类型、MissingReturn、ReturnTypeMismatch、
  `break`/`continue` 不能越过 lambda（`BreakOutsideLoop`/`ContinueOutsideLoop`）、
  `return`/异常只离开 lambda、DA/收窄/遮蔽与函数一致。
- void 返回类型的**表达式体**允许 void 类型表达式（`print(x)`/void 调用，l50）；
  非 void 类型值仍 `ReturnTypeMismatch`（le08）。
- `self`：仅 lambda 词法位于实例方法（含 `_init`、trait 方法体、嵌套 lambda）内合法；
  只在真正引用时隐式捕获（显式 `self`、裸实例成员/方法、`super.m()`）。
  其它位置 `InvalidSelfUse`。
- `super.m(...)`：lambda 词法位于实例方法内合法；lambda 合成函数
  `has_super_target=true`（lower 在 lambda 体内实际 lowering 到 super 调用时置位）、
  `super_target_index/module` = 外层类的直接基类；接收者 = 捕获的 `self`。
- lambda 在 `const` 初始化器 / 默认参数 → `NotConstantExpression`（模块/类/局部 const 都覆盖）。
- 不引入新关键字：`lambda` 仍是普通标识符；`Callable` 是内建类型名不是值
  （裸 `Callable` → `UndefinedName`）。

### 2.4 捕获

- 自由变量按词法作用域/Symbol 身份解析；捕获外层命名函数、外层 lambda 的局部/参数、self、
  for 变量、with 别名、match 绑定、except 绑定；模块 var/const、类 static var/const、
  导入名、类型名、函数名不捕获。
- **传递闭包**：内层 lambda 引用的外层变量会逐层加入每个嵌套 lambda 的捕获表（`lambda.captures`），
  直到拥有该绑定的帧；拥有者只标记 `Symbol.is_captured`（Lower 据此置被捕获外层 local 的
  `HirLocal.is_boxed=true`）。
- **按绑定身份而非名字**：遮蔽用 Symbol 身份区分（先引用外层 x、外层 lambda 之后声明局部 x
  的极端场景见 `closures_t2_capture_shadow_after_inner.jde`；Lower 的 `LowerScope.find`
  反向扫描保证后声明同名 local 遮蔽捕获 local）。
- 捕获顺序：按 `first_span.start`（源位置）稳定排序；captures 名列表写回 `LambdaExpr.captures`，
  Lower 按同一顺序生成 `HirLambdaExpr.capture_slots` 与 lambda 帧捕获局部。
- **捕获点 DA**：lambda 字面量求值点（外层 flow）对 owned-by-outer-frame 的捕获变量检查
  确定赋值；未确定赋值 → `CaptureNotInitialized`（span=lambda 体内首次引用标识符，
  一变量一次）；`out` 形参 → `CaptureOutParameter`（同 span）。外层帧/祖先帧的传递捕获
  在外层 lambda 的创建点检查，不重复报。
- 只读绑定（with alias / match 绑定）在 lambda 内写 → 既有 `AssignToConst`。
- lambda 体内读取外层变量的 DA 不再重复检查（创建点已检查，flow 初始将外层可见绑定视为可用）。

### 2.5 与既有语言交互

泛型（`Callable` 实参、上界、泛型函数/方法/类引用，lambda 内显式类型实参调用 + 擦除遍历）、
abstract/trait/interface（trait 复制方法引用、接口回调、abstract 拒绝）、异常
（lambda 体 raise/try/finally、动态调用异常传播、arity TypeError）、match/with
（lambda 体内/外包、绑定捕获）、调用语法（静态调用规则不变、Callable 作为形参/实参/默认值类型、
varargs/out/spread 的静态调用、`any` 动态调用边界不变）、static/const/super/模块 var、
跨模块（from import / import as 的函数值、静态/实例方法、泛型函数、lib 返回闭包、模块级 lambda
命名 `lib$lambda$N`、模块限定 `lib.f` 直接调用/值引用）。

## 3. 诊断

### 3.1 新码（message 模板与 span 按契约 §7.2）

| code | 触发 | message | span |
|---|---|---|---|
| `CaptureNotInitialized` | lambda 捕获的局部/参数在字面量求值点未确定赋值 | `captured variable '<name>' is not definitely assigned at the lambda literal` | lambda 体内首次引用标识符 |
| `CaptureOutParameter` | lambda 捕获外层 out 形参 | `out parameter '<name>' cannot be captured` | lambda 体内引用标识符 |
| `UnsupportedCallableSignature` | D-02：引用目标带默认值/varargs/kwargs/out | `'<name>' cannot be used as a Callable target: only plain required parameters are supported in v1` | 被引用函数/方法名标识符 |

### 3.2 复用的 L1（逐字 + span 已对拍通过）

ce01 `InvalidCallableTarget`（constructor ref，span `new`）；ce02 `InvalidCallableTarget`
（builtin function 'print'）；ce03 `InvalidCallableTarget`（abstract `'m' ... target`）；
ce04 `UnknownMember`（interface method 'm' ... reference）；ce05 `NullableAccess`
（nullable callable ... called，span=调用）；ce06 `InvalidOutArgument`
（dynamic calls do not support explicit 'out' arguments，span=out 实参）。

### 3.3 复用的 L2 行为（code 已对拍通过）

`UnknownMember`（实例 `_init`、显式接口实现、Callable 无成员）；`InstanceMemberViaClass`；
`StaticViaInstance`；`InvalidSuperUse`；`InstanceMemberInStaticContext`；`InvalidTraitUse`；
`TypeArgumentCount`（Callable[int]）；`NotConstantExpression`；`InvalidClassPatternType`；
`InvalidOperator`；`ConditionMustBeBool`（Callable/Function 条件）；`UnhashableDictionaryKey`；
`UnhashableSetElement`；`TypeMismatch`（any→Callable、Callable?→Callable、动态调用结果→具体类型、
返回/赋值不匹配）；`NullLiteralNotAllowed`（非空 Callable 的 null 初始化）；
`PatternTypeMismatch`；`InvalidTypeTest`；`UndefinedName`；`ReturnTypeMismatch`；
`InvalidRaiseOperand`；`NullableAccess`（可空字段不参与收窄）。

另：`InvalidCallableTarget` 还覆盖内建方法值引用（`xs.append` 等）；
接口接收者的方法在直接调用时仍按既有接口分派规则处理，只有值引用才拒绝。

### 3.4 `as` 目标扩展（t2 前端，t3 需发射）

closures 探针（oracle 语义）大量使用 `any as int` / `any as bool` / `f(x) as int`
（l16、l35、l48、l62 等）。原 native Sema 仅允许 class/enum/interface `as` 目标并把
`as int` 报 `InvalidTypeTest`；t2 把 **标量目标（int/float/bool/String，含可空）** 加入
`as` 合法目标（`as any` 仍非法，`as Callable`/`as Callable?` 合法）。Lower 仍产出
`HirAsExpr{target_type:"int"|"bool"|...}`。**t3 必须实现这些目标的 `emit_as` 运行期检查/转换**，
否则 ext run 探针会在 emit 期失败（当前即为此状态）。

## 4. HIR / lowering / link 供 t3/t4

- `HirFunction`（lambda）：`name = "<module>$lambda$<ordinal>"`（单文件 module=`main`；
  项目模式为模块名如 `lib`；名字无 `.`）；`is_lambda=true`；`capture_count=n`；
  `param_names/param_types/param_kinds` 只含声明参数；`param_count = len(params) = arity`；
  `return_type` 为擦除后返回类型；`span`=lambda span；`module_name`/`symbol_id` 已填。
  `owner_class` = lambda 词法所在类的方法/初始化器所属类（无则 ""）；
  **`is_method` 始终为 false**（lambda 帧没有 local0 receiver）。
  若捕获 `self`：`self_type` = 外层类名、`self_index` = 该 self 捕获局部槽
  （`locals[arity + self_capture_index].index`）；`super_target_index/module` = 外层类的
   直接基类（即使未用 super 也预填，`has_super_target` 仅在实际出现 super 调用时由 lower 置 true）。
- lambda 帧 `locals` 顺序（冻结契约 §6.3）：`[声明参数 0..arity)` →
  `[捕获局部 arity..arity+capture_count)` → `[体局部/临时声明]`。
  捕获局部 `HirLocal{name=外层变量名（self 时为 "self"）, type_name=外层 local 的 type_name,
  is_boxed=true, kind="capture", is_param=false}`。
- 凡被（传递）捕获的外层 local/参数（含 self）`HirLocal.is_boxed=true`；
  `is_boxed` 与 `is_out_param` 独立。t3 在绑定事件处建盒（参数入口、var、for 每轮、
  match/with/except 绑定、以及任何写局部槽的绑定事件）并对所有读写走 box-aware 辅助。
- `HirLambdaExpr`：`function_index`（program.functions 下标；link 后为合并下标）、
  `capture_slots`（外层帧 raw local 槽，按 capture 顺序；每个槽是 cell 盒，不解盒）、
  `name`、`module_name`；`type_name="Callable"`、`erased_type_param=false`。
  每次求值都必须 `LOAD_CONST function_refs[function_index]` + 新 captures 数组 +
  `JO_MAKE_CLOSURE`（不得缓存/复用）。
- `HirMethodRefExpr`：`function_index`（静态解析出的目标方法；link 后合并下标）、
  `name`、`module_name`、`symbol_id`、`owner_class`（声明/使用类规范名，仅调试）、
  `receiver`（求值一次的 HirExpr）；`type_name="Callable"`。t3 发射
  receiver → `LOAD_CONST function_refs[function_index]` → `JO_BIND_METHOD`（不得用
  `JO_LOAD_METHOD`，不得虚分派）。顶层/静态方法引用仍是 `HirFunctionRefExpr`（type 现为 `Callable`）。
- 动态调用：`HirCallExpr{kind:"callable", callee_expr, args(源码位置顺序), type_name:"any"}`；
  `receiver` 为空；无 ext_args/ext_sig；`ext_args` 为空的动态调用 t3 必须按 §6.4(5) 发射
  （callee→各实参→JO_CALLABLE_ARITY→比较→TypeError 或 JO_CALL argc）。
  另新增 AST 标注 `CallExpr.is_dynamic_callable`（Sema 填；Lower 的 `kind="callable"` 由 callee
  的 `sema_type == "Callable"` 判定，兼容 TypeParam 上界擦除/收窄后的名字）。
- `is/as Callable` 的 HIR 仍为 `HirIsExpr{target_type:"Callable"}` /
  `HirAsExpr{target_type:"Callable"|"Callable?"}`；`is` 对任意操作数都合法。
  `HirAsExpr.target_type` 也可能为 `int`/`bool`/`String`/`float`（含 `?`）见 §3.4。
- `Callable` 相等：两侧 HIR type_name 为 `Callable`/`Callable?`；t3 走 `JO_VALUE_EQ`
  （`!=` 再 NOT）；`print` 需支持 `Callable`/`Callable?` 并走 print.render。
- 项目模式：lambda 函数 append 到各自模块 `program.functions`（lowering 遇到字面量的确定顺序），
  link 按模块顺序合并并通过 `HirLambdaExpr.module_name` 重定位 function_index；
  `HirMethodRefExpr` 同理并重定位其 receiver；模块 `import m [as a]` 的函数值/直接调用/
  模块级 var 读取已 lowering（`HirFunctionRefExpr`/`HirGlobalExpr`/`HirCallExpr{kind:"function"}`，
  `module_name` = 目标模块）。
  **打印名提醒（t3/t4）**：项目模式下既有的函数记录 name 为规范名
  `lib::add` / `lib::Player.make`，而 oracle `print` 期望 `<function add>` /
  `<bound method Player.hit>` / `<static method Player.make>`（不含模块前缀）；
  host_render/反汇编渲染需去掉 `::` 前缀（lambda 名 `lib$lambda$N` 本身无 `::`，
  且闭包按 `OBJ_CLOSURE` 渲染为 `<closure lib$lambda$N>`）。

## 5. 边界 / 限制（与契约一致）

- 无函数签名类型语法 / `Callable[...]` / 变型；`Callable` 无成员（`f.call` → UnknownMember）。
- D-01：动态调用只接受纯位置实参；D-02：引用点拒绝带默认/varargs/kwargs/out 的目标；
  D-03：不做运行期实参类型复查（t3/t4 只查编号）。
- 动态调用关键字/spread/out 在 Sema 拒绝；`any` 值持 Callable 的调用保持既有边界。
- lambda 只支持普通必填位置参数（无默认/*args/**kwargs/out/类型参数/async/嵌套命名函数）；
  默认参数/const 里的 lambda → NotConstantExpression；表达式体必须与 `:` 同一逻辑行；
  block 体仅括号深度 0；语句开头裸 lambda 是语法错误。
- 捕获 `out` 形参、未确定赋值绑定在捕获点拒绝；`with`/`match` 只读绑定在 lambda 内写仍拒绝；
  `break`/`continue` 不越过 lambda；`self`/`super` 仅实例方法词法体内。
- 本批未实现 runtime/emitter；如需运行探针请等 t3/t4。t2 的负例不写镜像是通过
  oracle-run-compiler 的 `--emit-jbc --diagnostics-json` 路径验证（诊断非空 → 不写文件）。
- 旧行为：旧 fixtures 434 个的 native `check --json` 结果（ok/exit/diagnostics phase+code+
  message+start line/col）在旧 seed 与新源码候选间 0 差异；`--ast`/`--hir` 文本对旧程序只多
  稳定字段（HirFunction 的 is_lambda/capture_count/has_super_target/super_target_index 等）；
  诊断 JSON schema、CLI flags 未改。旧 `.jbc` 字节在 t3 完成前由旧 emitter 原样产生
  （t2 未触碰 emitter）；t3 需按契约做逐字节回归。

## 6. 验证命令与证据（本机 Windows，仓库根 `S:\\jadeer`）

### 6.1 源码类型检查（oracle 对 compiler/src）

```powershell
runtime\target\release\jadeer.exe check compiler\src
# -> exit 0，无诊断输出

runtime\target\release\jadeer.exe run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde `
    --emit-jbc C:\temp\jadeer_closure_frontend_smoke.jbc
# -> exit 0; SEMA: diagnostics 0; JBC: wrote ... bytes 6786 functions 6 classes 4
# 该旧样例镜像与 t2 开工前（未改源码）的 6786 B 输出 sha256 完全相同：
# 246e9aa75c9a6b1dc3bda7a08ae3edfc6e8f895d07dd0bb8636e30be7662a8f6
```

### 6.2 探针语料的前端门禁（用 oracle 运行修改后的 compiler/src）

oracle 的 `run compiler/src -- <file> --sema|--hir|--emit-jbc ... --diagnostics-json ...`
直接以修改后的自举编译器源码做单文件/项目（`--sema-root`）Sema、HIR、诊断 JSON。

```text
L1 exact (ce01..ce06):                     6/6 passed  (code+message+span 逐项相同, phase=sema)
negative gate (parity L2/L3 + ext reject
               + reject_ok):             70/70 passed  (且 .jbc 未写)
positive Sema (parity 56 + ext run 69): 125/125 passed (SEMA diagnostics 0)
positive HIR  (同上):                   125/125 passed (HIR 产出；无 unknown/ErrorExpr/Member/Name)
```

（复现脚本：`C:\\temp\\sema_probe.py`、`C:\\temp\\sema_pos.py`、`C:\\temp\\hir_pos.py` 为
t2 期间临时证据；等价且可重放的 fixture 门禁见 §7 的
`python compiler/fixtures/closures_t2_tests/run_frontend_tests.py`。）

### 6.3 fixtures 门禁

```powershell
python compiler\fixtures\closures_t2_tests\run_frontend_tests.py --report %TEMP%\closures_t2_frontend_report.json
# -> closures_t2 frontend fixtures: 202 selected, 202 passed, 0 failed
```

（`manifest.json`：128 正例 + 74 负例；正例要求 Sema 0 诊断且 --hir lowering 成功；
负例要求 ok=false + 有 error + 不写 .jbc + manifest 的 code/level 期望。）

### 6.4 单 stage 候选（旧 seed → 当前 compiler/src；不写 build/selfhost）

```powershell
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o C:\temp\closures-candidate.jbc --diagnostics-json C:\temp\closures-candidate.json
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\closures-candidate.jbc
```

| 项 | 值 |
|---|---|
| 旧 seed | `build/selfhost/stage1.jbc` 1,235,294 B / sha256 `52d22269…`（未改） |
| 候选 | `C:\temp\closures-candidate.jbc` **1,271,270 B / sha256 `167ea93b12bdb96f41a7352feb4779f8b69f77748c940fe517167a02df23f20e`** |
| build 耗时 | 243.24 s（Debug native seed；t2 工作机） |
| validate | exit 0（valid） |
| diagnostics JSON | `ok:true`，errors 0 |

### 6.5 旧回归 / 对拍（候选 stage1）

```powershell
$env:JADEER_STAGE1='C:\temp\closures-candidate.jbc'
python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
    --stage1 C:\temp\closures-candidate.jbc --group legacy_smoke   # 4/4
python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
    --stage1 C:\temp\closures-candidate.jbc --group errors         # 35/35
python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
    --stage1 C:\temp\closures-candidate.jbc --native-class reject_ok  # 9/9
python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
    --stage1 C:\temp\closures-candidate.jbc --native-class ext --group lambda_errors  # 25/25
```

- `--group callable --group cross_module` 的正例在 t3/t4 前失败于 **emit 阶段**
  （`EmitError: call kind not supported in minimal emitter: callable` 等），不是 Sema/HIR 失败。
- 旧 fixtures 434 个：旧 seed vs 候选 `check --json` 的 `(ok, exit, [(phase,code,message,startLine,startCol)…])`
  签名 **434/434 相同（0 diff）**。

## 7. fixtures / 测试

- `compiler/fixtures/closures_t2_*.jde`（192 个单文件）：125 个探针正例
  （`closures_t2_<probe-id>.jde`）+ 70 个探针负例（`closures_t2_neg_<probe-id>.jde`）
  + 7 个额外边界（见下）。
- `compiler/fixtures/closures_t2_<probe-id>/`（10 个多文件项目，`main.jde`+`lib.jde`）：
  cm01–cm07、l54–l56 等（manifest 中 `project=true`）。
- 额外边界 fixtures：
  - `closures_t2_lambda_shadow_outer_param.jde`（lambda 参数遮蔽外层参数）
  - `closures_t2_capture_shadow_after_inner.jde`（内层先捕获外层函数的 x；外层 lambda 之后
    声明局部 x；按绑定身份捕获 + 后声明遮蔽）
  - `closures_t2_function_ref_conditional.jde`（不同签名命名函数的三元/条件 join → Callable）
  - 负例：`..._neg_lambda_reserved_underscore.jde`（ReservedName）、
    `..._neg_lambda_void_param.jde`（VoidTypeNotAllowed）、
    `..._neg_lambda_param_trailing_comma.jde`（语法拒绝）、
    `..._neg_function_ref_condition.jde`（ConditionMustBeBool）。
- 测试：`compiler/fixtures/closures_t2_tests/manifest.json`（fixture → probe/kind/expect/level/oracle codes/L1 细节）
  与 `run_frontend_tests.py`（纯标准库；`--only <子串>` 可过滤；`--report <json>` 出报告）。
  运行需要 `runtime/target/release/jadeer.exe`（oracle）与修改后的 `compiler/src`（默认路径可 `--oracle/--compiler/--fixtures` 覆盖）。

## 8. 交给 t3 / t4 的待办（前端已保证的输入）

1. `HirLambdaExpr` → `LOAD_CONST function_refs[function_index]` + captures 数组 +
   `JO_MAKE_CLOSURE`；lambda 合成函数按普通函数发射（参数/异常表/行表/super_target 沿用），
   `arity = param_count`（不含捕获），捕获槽 `locals[arity..]`。
2. `HirMethodRefExpr` → receiver → 函数常量 → `JO_BIND_METHOD`。
3. `HirCallExpr.kind=="callable"` → §6.4(5) 动态调用序列（callee 一次、实参先求值、
   `JO_CALLABLE_ARITY` 比较、可捕获 TypeError、`JO_CALL argc`）。
4. box-aware local 读写与建盒：`is_out_param || is_boxed`；参数入口/var init/for 每轮/
   match/with/except 绑定；`self` 捕获槽即 lambda 的隐式 receiver（`self_index`）。
5. `is/as Callable`、`as Callable?`、`as int/bool/String/float(? )`（§3.4）；
   `JO_IS_CALLABLE`；Callable 的 `==`/`!=` → `JO_VALUE_EQ`；print 接受
   `Callable`/`Callable?`；host_render 三种表示 + 容器递归。
6. 项目模式打印名去掉 `module::` 前缀；lambda 名已是 `lib$lambda$N`；
   `OBJ_CLOSURE` 必须按对象 kind 渲染 `<closure name>`（不能只按名字是否含 `.` 判断）。
7. link 已为 `HirLambdaExpr`/`HirMethodRefExpr` 做 function_index/receiver 重定位。

## 9. 残余风险 / 备注

- 捕获表以**名字**从 Sema 标注传给 Lower（Sema 以 Symbol 身份去重与排序）；Lower 在
  字面量求值点按当前词法作用域找同名 local。已处理“外层 lambda 之后声明同名局部”的
  反向扫描；若将来引入其它同帧同名绑定构造需同步审查 `LowerScope.find`。
- 捕获点 DA 的“外层 flow”取 lambda 字面量检查时的 clone；循环不动点探针轮
  （suppress_diag）重复分析 lambda 时会重写 `lambda.captures`（最后带诊断的轮为准），
  诊断只在非 suppress 轮发出。
- 递归/互递归 lambda 依赖可空 Callable 的捕获 + 捕获点先赋值（l34/l35），前端已通过。
- 动态调用结果到具体类型的 `TypeMismatch` 只为动态 Callable 调用结果触发
  （保留 native 旧 `any` 的宽松赋值）；其它 any→T 行为不变。
- 未修改 `docs/`、`scripts/`；本报告与 fixtures/tests 在 t2 inScope 内。

