# t2 实现报告：调用语法前端（默认参数 / 关键字实参 / varargs / out / `*` `**` 展开）

任务：t2（call-frontend-dev）。范围：`compiler/src/**`（lexer/parser/AST/dump/view/sema/HIR/lowering/link）与
`compiler/fixtures/**` 新增 `call_t2_*` fixtures/脚本。**未修改** `runtime-native/**`、`runtime/**`、`docs/**`、
`build/**`、`tests/**`，也未修改 t3 负责的 `compiler/src/bytecode/emitter.jde`。
契约：`docs/JADEER_CALL_SYNTAX_CONTRACT.md`（call-syntax-contract 1.0，冻结）。

## 1. 结论（t2 前端）

- Parser/AST/Sema/HIR/lowering/link 全部按 v1 契约实现；全部 278 条 oracle 探针里的 **268 条非 info 探针**
  （263 `match` + 5 `reject_ok`：L1 86 / L2 20 / L3 9 / oracle 接受 148 / reject_ok 5）在 **前端层面**（lex/parse/sema）
  与 oracle 门禁一致：正例无任何 sema 诊断，负例 code/message/span 与 oracle 逐项相同（L1 全量逐项、L2 同码、L3 均拒绝）。
- 新增 fixtures 23 项全部 PASS（7 正例 + 16 负例；见 §5）。
- 旧行为回归（旧种子 vs 候选，`gen_t3_legacy_regression.py`）**124/124 PASS**（116 顶层 + 8 项目；72 个旧正例逐字节
  相同、52 个旧负例诊断 JSON 逐字段相同）。
- `compiler/src` bootstrap-safe：开工旧种子 `build/selfhost/stage1.jbc`（991,862 B / SHA-256 `fe6c7e6b…e686`）
  成功编译当前 `compiler/src`（单 stage 候选 C:\temp\call-cand.jbc，1,068,244 B /
  SHA-256 `8FDF54E6897448FF9D6CCF51C10ECD12EBAB48970416BDD6DFFF486AA1147822`）。
- `runtime\target\release\jadeer.exe check compiler\src` exit 0；`run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde
  --emit-jbc …` exit 0（6786 B）。见 §3。
- **t3 尚未实现 emitter**：本任务不改 emitter，所以正例的 native `check` 目前会在 emit 阶段报旧 emitter 的
  “argument count mismatch / unsupported params”等错误（前端 Sema 为零诊断）。下文的“正例 PASS”指前端通过；
  `call_t2_run_tests.py` 默认允许 emit 阶段错误，t3 完成后可加 `--strict-emit` 要求整链路成功。

## 2. 改动文件清单（in-scope）

| 文件 | 改动摘要 |
|---|---|
| `compiler/src/parser/parser.jde` | `parse_param`：`out` 与 `*`/`**` 前缀收紧（L3）；`*args`/`**kwargs` 默认值 parse error（`out x: T = expr` 仍解析，交 Sema 报 InvalidParameterList）；`parse_call_args`：关键字类实参之后的位置类实参（普通/`*`/`out`）parse error；`out name = expr` parse error；实参 span 改为 `起始 token` 到 value（表达式）span（`*(1 + 2)` 不再含外层 `)`；关键字实参含 name=value 整段）。 |
| `compiler/src/sema/sema.jde` | 签名元数据、参数表校验、默认表达式分析、绑定算法（非 spread + spread）、out 左值/精确类型/重复键/DA、builtin/动态调用拒绝、重写/接口/trait 兼容。详见 §4。 |
| `compiler/src/hir/hir.jde` | 新增 `HirExtArg`、`HirExtSig`；`HirCallExpr` 追加 `ext_args/ext_slots/ext_sig/has_spread/ext_param_count/ext_returns_void`；`HirFunction` 追加 `param_kinds/default_exprs/abstract_default_positions`；`HirMethod` 追加 `param_names/param_types/param_kinds/default_exprs`；`HirIfaceMember` 追加 `param_names/param_kinds/default_exprs`；`HirLocal.is_out_param`。 |
| `compiler/src/hir/lower.jde` | `LowerCallTarget` 目标签名材料；`lower_all_defaults`（声明上下文 lower，模块/类/接口/抽象/trait）；扩展调用 HIR 构造（静态绑定 + spread）；out 目标 `lower_lvalue`；`HirLocal.is_out_param`；`abstract_default_positions` 计算。 |
| `compiler/src/hir/link.jde` | 项目 link 时重定位 `HirFunction.default_exprs`、抽象 `HirMethod.default_exprs`、`HirIfaceMember.default_exprs`、扩展实参的 expr/target（默认表达式只重定位一次，见 §6）。 |
| `compiler/src/hir/dump.jde` | 仅在扩展信息非空时追加打印 `ext(...)/ExtArg/ExtSig/Defaults/Local out_param`；旧程序 `--hir` 文本不变。 |
| `compiler/fixtures/call_t2_*` | 新增 23 个 fixtures + `call_t2_run_tests.py` + 本报告（见 §5）。 |
| `compiler/fixtures/gen_t3_legacy_regression.py` | `NEW_PREFIXES` 追加 `call_t2_`、`call_t3_`（旧行为回归脚本不把新语法 fixtures 当作旧种子可编译的旧 fixture）。旧期望未改。 |

## 3. 命令与证据

### 3.1 契约 Verify 命令（均通过）

```powershell
runtime\target\release\jadeer.exe check compiler\src
# exit 0（约 1.1 s；stderr 空）

runtime\target\release\jadeer.exe run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde --emit-jbc C:\temp\jadeer_call_frontend_smoke.jbc
# exit 0（约 2.1 s）；SEMA: diagnostics 0；JBC: wrote … bytes 6786 functions 6 classes 4
```

### 3.2 bootstrap（旧种子 → 单 stage 候选）

```powershell
$env:JADEER_STAGE1 = 'build\selfhost\stage1.jbc'   # 991,862 B / fe6c7e6b…e686
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
  -o C:\temp\call-cand.jbc --diagnostics-json C:\temp\call-cand.json
# exit 0（约 180 s）；built C:\temp\call-cand.jbc；1,068,244 B / 8FDF54E6…47822
```

未覆盖 `build/selfhost/**`；未运行 stage1→stage2→stage3（t7 负责）。

### 3.3 oracle 探针前端对拍（自建 harness，调用候选编译器）

候选编译器由 `jadeer-vm.exe <candidate> --entry main … -- <entry.jde> --emit-jbc … --diagnostics-json … [--sema-root … --project-modules …]`
直接驱动（不走旧 emitter 的 ok 结论），对每条探针按 `compare_native.py` 的 L1/L2/L3/reject_ok 规则比较 sema 诊断：

```
python C:\temp\call_t2_harness.py --report C:\temp\call_t2_report_final.json
t2 sema compare: 268 selected, 268 passed, 0 failed
```

按门禁类别：`match` L1 **86/86**、L2 **20/20**、L3 **9/9**、oracle 接受（check/run 的 sema 部分）**148/148**；
`reject_ok` **5/5**（全部有 sema 诊断、ok=false）。info 10 条不设门禁（未跑）。
`compare_native.py` 的完整 native `match`（含 run 输出）需要 t3 的 emitter/runtime，本任务不声称该门禁通过。

### 3.4 新 fixtures（`call_t2_run_tests.py`）

```powershell
python compiler\fixtures\call_t2_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --stage1 C:\temp\call-cand.jbc --verbose
call t2 fixtures: 23 selected, 23 passed, 0 failed
```

负例 `build` 全部 exit != 0、不写镜像；`check --json` 的 `ok=false` 且命中期望 sema code（L3 parse 负例命中 lex/parse 诊断）。

### 3.5 旧行为回归（`gen_t3_legacy_regression.py`）

```
python compiler\fixtures\gen_t3_legacy_regression.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --old-seed build\selfhost\stage1.jbc --candidate C:\temp\call-cand.jbc `
  --jbc runtime-native\out\build\x64-Debug\jadeer-jbc.exe
legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed
```

即：旧正例 `.jbc` SHA-256 与旧种子一致（72 个）、旧负例诊断 JSON 逐字段一致（52 个）、project 模式一致。
（脚本 `NEW_PREFIXES` 增加 `call_t2_`/`call_t3_` 后只统计旧 fixtures；把它们排除前的失败均为新语法 fixtures 相对旧种子
的预期差异，与本批旧行为无关。）

## 4. Sema 实现要点与新诊断清单

### 4.1 签名元数据（SemaType）

`param_kinds: Array[String]`（`"normal"|"out"|"varargs"|"kwargs"`，与 params 对齐）与
`param_has_default: Array[bool]`；旧式签名（内建/标准库/空数组）视作全 normal、无默认。`make_function_type`
按声明填写；`subst_type`/`clone_type` 保留；显式泛型调用在替换后的签名上绑定；构造器 `C.new` 拷贝
kinds/defaults；接口/抽象/trait 的成员符号沿用同一 SemaType 模型。体内类型：`*args: T` → `Tuple[T, ...]`，
`**kwargs: T` → `Dictionary[String, T]`（签名 params[i] 仍保存元素/值类型 T 用于绑定检查）。
`required_params`/`variadic` 旧字段保留（builtin/legacy 用）。

### 4.2 参数表校验（`validate_param_list`，每个声明一次）

冻结形状 `(Normal|Out)* NormalDefault* VarArgs? KwArgs?` 的逐形参状态机（含 `**kwargs` 在 `*args` 前时
两条 InvalidParameterList 的顺序：先 `*args` 的通用模板、后 `**kwargs` 的 “must follow” 模板）；
保留名（`_`/`prompt` → ReservedName）；重名参数（DuplicateDeclaration “duplicate parameter 'x'”）；
形参类型为 `void` → VoidTypeNotAllowed（`void` 仅返回位置合法），span=类型 span。
调用点：顶层函数、类/接口/trait 方法（含显式接口实现）签名创建各一次；`analyze_function` 不重复报。

### 4.3 默认表达式分析（`analyze_all_defaults` / `analyze_param_defaults`）

- 在声明模块的**模块作用域**分析：`current_scope = top_scope`、`current_class = null`、`in_instance_method=false`、
  `current_function=null`、空 flow；因此 `self` → InvalidSelfUse、前序参数/局部 → UndefinedName、
  可变全局 → NotConstantExpression。
- 类型以形参类型为 expected 检查；`assignable` 不通过 → `TypeMismatch`
  `default value of type <A> cannot initialize a parameter of type <B>`（`oracle_ty_name` 渲染：`Array`/`nullable`/
  `any`/`type parameter`/`enum`/`interface`/…，与 oracle ty_name 对齐）；容器字面量形状不符且分析期无 TypeMismatch →
  `default value cannot initialize a parameter of type <B>`；`null` 给非可空 → NullLiteralNotAllowed（L2）。
  D-04：枚举成员→int 不设 oracle 特例（is_assignable 不通过 → TypeMismatch 拒绝）。
- 默认常量表达式子集 `default_first_nonconst`：字面量、模块 const（本模块/import const 的裸名）、枚举成员
  （`E.B`）、一元/二元、Tuple/Array/Brace 递归；首个非常量子表达式（深度优先左→右）→ NotConstantExpression
  `default parameter value must be a constant expression`。成员访问只接受枚举成员：类 const `C.K`（D-03）与
  模块别名 `lib.K`（D-06，类型 Unknown）→ NotConstantExpression（Sema 阶段拒绝，不写镜像）。
  常量检查不因类型是 Unknown 而跳过（保证 D-06 拒绝）。
- 接口方法/抽象方法/trait 方法/构造器/static/泛型方法默认表达式与具体函数同一通道。

### 4.4 非 spread 绑定算法（`check_user_call_args_new`，oracle `check_user_call_arguments` 等价移植）

1. 源码顺序扫描：`Keyword`（或 `**`）之后的位置类 → PositionalAfterKeyword（parser 已先拒，Sema 兜底）。
2. `fixed = kinds == normal/out`；位置实参按序绑定 fixed；越界进 `varargs` 元素类型或 Extra；关键字按声明名
   （`fixed` 的 `param_names`）精确匹配，未命中进 `kwargs` 或 Unknown。
3. 诊断（冻结文案/span）：
   - `CallArgumentCount` `call argument count or keyword binding does not match the signature`（整个 Call span；有 Extra/缺失 required fixed 槽位时**一次**）；
   - `CallArgumentType` `argument <i> has type <A> but the parameter expects <B>`（位置，arg span）、
     `argument '<name>' has type <A> but the parameter expects <B>`（关键字值 span）、
     `variadic argument has type <A> but the element type is <B>`（arg span）、
     `keyword '<name>' has value type <A> but '**kwargs' expects <B>`（值 span）；
   - `UnknownKeywordArgument` `unknown keyword argument '<name>'`（name Ident span）；
   - `DuplicateArgument` `parameter '<name>' is bound more than once`（整段关键字实参）、
     `keyword argument '<name>' appears more than once`（kwargs/重复关键字）、
     `the same writable location is passed to more than one 'out' argument`（第二个 out 实参整段）。
4. out 槽位（见 §4.5）：位置显式/隐式 out、关键字 out 统一走 `bind_out_argument`；`out` 落在普通槽 →
   `explicit 'out' argument requires an 'out' parameter`（arg span）；落在 varargs 区域 →
   `variadic parameters are not 'out' parameters`；多余位置上的显式 out 同上 first 文案。
5. 分配状态用 `assigned[]`+`kw_seen[]`（与 oracle 同序：先类型，后重复键）。
6. 内置/标准库等 positional-only 签名：`rejects_out || is_builtin_method` 且有扩展实参形态时走
   `check_positional_only_args`（关键字→UnknownKeywordArgument、spread→InvalidSpreadArgument
   `this callee does not accept spread arguments`、out→InvalidOutArgument
   `this callee does not accept 'out' arguments`；之后照常分析实参表达式）。
   旧式“纯位置”调用路径保持不变（`check_call_args_legacy`，用于 builtin/标准库旧诊断与旧字节）。
7. 内建函数（`print`/`len`/`range`/`assert` 等）的扩展形态在同名 special check 之前统一按 §10.2 文案拒绝并
   不再进入具体检查；`int/float/bool/String/abs/min/max` 保留旧 native 的 CallArgumentCount 诊断（旧
   `batch1_t4_conv_arity_neg.jde` 逐字段不变；新探针未覆盖这些内建的扩展形态）。
8. `any` 动态调用（native 的 any 成员/callee 解析为 Unknown）：关键字→UnknownKeywordArgument、spread→
   InvalidSpreadArgument、显式 out→InvalidOutArgument `dynamic calls do not support explicit 'out' arguments`
   （D-05；ng02/ng03/ng04/o39）。
9. 用户函数/方法的调用**全部**走新算法（不再按扩展签名分流）：诊断码/文案与 oracle 对齐（原旧 native 的
   CallArity/CallArgType/UnknownKeywordArg 仅保留在 std 标准库函数的 legacy 路径上，旧 fixtures 诊断不变）。
   绑定可赋值性使用 `call_assignable`：`any` 不得隐式赋给具体形参（oracle assignable；s64/s65/s40 等）。

### 4.5 `out`：左值、精确类型、重复键、DA（§6）

- `analyze_out_lvalue`（oracle `analyze_out_lvalue` 简化移植）：可写=局部 var/参数、模块 var（非 import）、
  实例字段/`self` 字段链、类 static 字段（`C.sf` 或类内裸名）、Array/Dictionary 下标；
  不可写=`const`（局部/模块/类 const）、import 变量、函数/类型名、调用结果/字面量/运算表达式、String 下标、
  Tuple 分量、接口属性（D-11）、异常 `.message`、nullable 基/未收窄可空对象、`any` 基成员/下标、`self` 整体。
  out 左值分析期间不读原值：局部读取不做 DA 检查、不套用收窄类型（`in_out_lvalue`）。
- 重复位置键（保守结构键，仅同类位置相等）：`L<decl.start>`（局部/参数）、`G<decl_pos>`（模块 var）、
  `SELF.F<owner>.<member>`、`SF<owner>.<member>`、`<base>.F<owner>.<member>`、`<base>[<literal>]`
  （int/float/bool/String/枚举成员，一元 `+/-` 归入值）；同一 key 第二次 → DuplicateArgument。
- 精确类型：`types_identical(lv.ty, param_ty)`（递归 Array/Set/Nullable/Dictionary/Tuple/类/接口/枚举/TypeParam；
  无 widening/nullable/any/子类宽化）；失败 → `CallArgumentType` `'out' argument has type <A> but the parameter
  requires exactly <B>`（out 实参整段 span）。不可写优先（只报 InvalidOutArgument，不比较类型、不提交 DA）。
- 调用方 DA：只有可写且类型匹配（lv.ty != Error）的局部/参数进入 `out_locals`，调用检查结束后统一
  `flow_add_assigned + flow_remove_narrow + record_try_assignment`（`commit_out_locals`）。out 实参本身不要求已赋值。
- 被调方 DA：out 形参入口不加 DA；`analyze_function` 末尾对每个 out 形参：void 函数的落到底正常出口 +
  每个显式 `return` 出口状态都必须已赋值，否则 `OutParameterUnassigned`
  `out parameter '<name>' is not definitely assigned on every normal return path`（name Ident span）。
  读取未赋值的 out 形参沿用 UnassignedLocal `local '<name>' is not definitely assigned`。
- 写回顺序/盒/异常不写回由 t3 emitter 按 HIR 处理（HIR：kind="out" + 已解析 target + ext_slots）。

### 4.6 spread 静态规则（`check_call_args_spread`，oracle `check_user_call_with_spread` 等价移植）

- 签名含任一 out + 任一 spread → 对**第一个** spread 实参 InvalidOutArgument
  `spread arguments cannot be combined with 'out' parameters`，其余实参 unchecked 分析后返回；
  无 out 签名 + 显式 out + spread → 对每个 out 位置实参 InvalidOutArgument
  `spread calls cannot pass 'out' arguments`。
- 游标算法：普通位置按 `k` 落 fixed / varargs / count_error；`*Array[T]`/`*Tuple[T,...]` 对“可能落点”
  （k=Some 时 fixed[k..]+varargs；k=None 时所有 fixed+varargs）做元素可赋值覆盖 → 失败
  `spread argument element type does not match every parameter it may fill`，随后 `k=None, saw_var_star=true`；
  `*固定Tuple` 逐项绑定并 `filled`、按对应形参检查（失败 `spread argument element type does not match the
  corresponding parameter`）、推进 k（越界无 varargs → count_error）；其他操作数 →
  `'*' spread requires an Array or Tuple value`；Error 操作数 → k=None, saw_var_star。
- `**expr`：类型必须 `Dictionary[String, T]`（含 `any` 值/非字典/非 String 键 → `'**' spread requires a
  Dictionary[String, T] value`）；字典字面量且键全为字符串字面量 → 按键对名/`**kwargs` 目标检查值类型；
  否则对全部 fixed + kwargs 值类型检查覆盖；不符 → `'**' spread value type does not match every parameter
  it may fill`；`saw_kw_spread=true`。
- 关键字静态匹配（含 spread）：显式关键字重复 → DuplicateArgument `keyword argument '<name>' appears
  more than once`；命中已由位置/固定 Tuple 预填的槽 → DuplicateArgument `parameter '<name>' is bound more
  than once`；未知关键字**不静态报错**（运行期 TypeError）；命中 kwargs 槽做值类型检查；命中 fixed 槽做参数类型检查。
- 最终 `CallArgumentCount` `call argument count does not match the signature`（仅当 count_error，或
  `!saw_var_star && !saw_kw_spread` 时存在未填 required fixed 槽位）。
- 空数组字面量在无 expected 的语境（如 `*[]`）→ `ArrayElementTypeUnresolved`（`ArrayExpr` 无 expected 且空）；
  d64 等的容器默认不匹配继续由默认分析产出 TypeMismatch。

### 4.7 兼容性规则（§3.7 / §5.6 / §8）

- `override_signature_compatible_ex(derived, base, allow_default_diff)`：参数数量/kinds/names/default 存在性/
  params（same_nonnull 替换后）/返回协变；具体覆写 `allow_default_diff=false`；覆写**抽象**祖先时
  `old.is_abstract` → true（d48/d49/d50 拒绝，ov_abstract_drop_default / abstract_default_add_default 接受）。
- `trait_signature_compatible_ex`：同上（kinds/default/names）；class-own 对 trait 方法严格；
  trait 方法 vs 被继承基类方法在 `bm.is_abstract && !cand.is_abstract` 时允许 default 存在性不同（d51）。
- `iface_method_signature_compatible`：逐位 kinds 相同（normal/out/varargs/kwargs）、参数类型结构相同、
  返回可赋、实现不得有自有类型参数；不比较 names/defaults（d14/d15/k07/o47/o48）。
- `same_structural_type(Function)` 追加 kinds/defaults 比较（旧类型空数组 == 全 normal/无默认）。
- 调用/成员/构造器签名经过 `subst_type` 时 kinds/defaults 原样保留（泛型替换/显式类型实参）。
- parameter list 校验调用点：`predeclare_values`（顶层函数）、`prepare_classes`（类方法+接口方法）、
  `resolve_trait_members`（trait 方法）。`analyze_all_defaults` 在 `prepare_classes` 之后、
  `analyze_decls` 之前统一分析默认表达式（早于函数体分析；在 prepare_traits 内分析 trait 体时不再分析默认，
  避免重复/错误作用域）。
- 类名/静态成员可写位置记录：`check_member`（实例/接口/异常 message 分支）与 `check_class_member_access`
  （类名 receiver 的 static 字段/const）调用 `record_out_member`。

### 4.8 新诊断实现清单（对照 §10.2 / §10.3）

新/补齐的 L1 模板（全部逐字实现）：

| code | 模板（逐字） | 实现处 |
|---|---|---|
| InvalidParameterList | 通用形状 / `'**kwargs' must follow '*args' and be last` | `validate_param_list` |
| TypeMismatch | `default value of type <A> cannot initialize a parameter of type <B>` / `default value cannot initialize a parameter of type <B>` | `analyze_param_defaults` |
| NotConstantExpression | `default parameter value must be a constant expression` | `analyze_param_defaults` + `default_first_nonconst` |
| CallArgumentCount | `call argument count or keyword binding does not match the signature` / `call argument count does not match the signature` | `check_user_call_args_new` / `check_call_args_spread` |
| UnknownKeywordArgument | `unknown keyword argument '<name>'` | 新绑定 / `check_positional_only_args` / builtin & dynamic 分支 / exception ctor（既有） |
| DuplicateArgument | `parameter '<name>' is bound more than once` / `keyword argument '<name>' appears more than once` / `the same writable location is passed to more than one 'out' argument` | `check_user_call_args_new` / `bind_out_argument` |
| InvalidOutArgument | `'out' argument must be a writable lvalue` / `explicit 'out' argument requires an 'out' parameter` / `this callee does not accept 'out' arguments` / `spread arguments cannot be combined with 'out' parameters` / `spread calls cannot pass 'out' arguments` / `variadic parameters are not 'out' parameters` / `dynamic calls do not support explicit 'out' arguments` | `bind_out_argument` / `check_user_call_args_new` / `check_call_args_spread` / `check_positional_only_args` / dynamic 分支 |
| CallArgumentType | `variadic argument has type <A> but the element type is <B>` / `keyword '<name>' has value type <A> but '**kwargs' expects <B>` / `'out' argument has type <A> but the parameter requires exactly <B>` / `spread argument element type does not match every parameter it may fill` / `spread argument element type does not match the corresponding parameter` / `'**' spread value type does not match every parameter it may fill` / 及 `argument <i> has type…`、`argument '<name>' has type…` | 同上 |
| OutParameterUnassigned | `out parameter '<name>' is not definitely assigned on every normal return path` | `analyze_function` 末尾 |
| InvalidSpreadArgument | `'*' spread requires an Array or Tuple value` / `'**' spread requires a Dictionary[String, T] value` / `this callee does not accept spread arguments` | `check_call_args_spread` / `check_positional_only_args` |
| PositionalAfterKeyword | `positional argument must precede keyword arguments`（Sema 兜底） | `check_user_call_args_new` / spread 路径 |

复用旧码（§10.3）：UnassignedLocal（读未赋值 out 形参、调用方分支未合并）、DuplicateDeclaration（重名形参）、
ReservedName（`_`/`prompt` 形参）、VoidTypeNotAllowed（形参类型 void）、NullLiteralNotAllowed（null 默认给非可空）、
InvalidSelfUse（默认表达式 self）、UndefinedName（默认表达式前序参数）、OverrideSignatureMismatch、
TraitMemberConflict、InterfaceImplementationMismatch、InvalidAbstractMethod（既有）、
ArrayElementTypeUnresolved（无 expected 的空数组字面量；s43/d64）、既有 InvalidOutArgument/InvalidSpreadArgument/
UnknownKeywordArgument 的 exception-ctor 路径。

未实现（属于 t3/非目标）：运行期 TypeError 文案、`JO_TUPLE_FROM_ARRAY`、VM、emitter 发射；
D-07 运行期写回故障通道。`any` 动态调用只保留纯位置能力（D-05）。
本批不实现 `match`/`with`/`Callable`/signal 等既有非目标。

## 5. 新增 fixtures（均在本目录，`call_t2_` 前缀）

正向（7，前端零诊断；t3 后可加 `--strict-emit`）：

| fixture | 覆盖 |
|---|---|
| `call_t2_default_pos.jde` | B1：字面量/常量/const/枚举/null/容器默认；函数/方法/static/`_init`/泛型/抽象/接口/trait/super 默认；关键字+默认；可变默认新鲜（语义由后续 t3 运行验证）。 |
| `call_t2_keyword_pos.jde` | B3：乱序关键字、源码序求值参数、关键字+默认、构造器/方法/static/泛型/super/接口（实现改名）/trait/抽象。 |
| `call_t2_varargs_pos.jde` | B4：`*args`/`**kwargs` 空/多元素、混排默认/out、体内 len/常量下标/成员测试/传参、泛型、static/method、转发 `*xs`。 |
| `call_t2_out_pos.jde` | B5：显式/隐式/关键字 out；局部/参数/全局/字段/static/数组/字典/嵌套对象；多 out+返回值；写回/DA/构造器/方法/静态/泛型/接口/抽象/varargs 混合。 |
| `call_t2_spread_pos.jde` | B6：`*Array`/`*固定Tuple`/`*可变Tuple`/`*空`；进 `*args`；接口/抽象/构造器/方法/static/泛型；`**Dictionary`/字面量/空/多 `**`/与 `**kwargs` 混合；D-02 接口 spread 无 `*args`。 |
| `call_t2_interaction_pos.jde` | §8 交互 + D-01（固定 Tuple spread 后紧跟位置实参）、D-02（接口无 varargs spread）、泛型接口/类、抽象 varargs+kwargs、trait varargs、super 扩展实参。 |
| `call_t2_project/`（`lib.jde`,`main.jde`） | B7/C：跨模块函数默认/关键字/varargs/out/类构造器与方法默认/static/接口默认/trait 全局/枚举默认/跨模块继承（native 既有）。 |

负向（16）：

| fixture | 期望 sema code（至少命中；L3 为 lex/parse） |
|---|---|
| `call_t2_neg_param_list.jde` | InvalidParameterList（形状 7 例：默认后 required、`*` 后默认、`out` 默认、`**` 在 `*` 前、两个 `*`、两个 `**`、默认后 out） |
| `call_t2_neg_default_expr.jde` | TypeMismatch / NotConstantExpression / NullLiteralNotAllowed / VoidTypeNotAllowed / InvalidSelfUse / UndefinedName |
| `call_t2_neg_keyword.jde` | UnknownKeywordArgument / DuplicateArgument / CallArgumentCount |
| `call_t2_neg_varargs.jde` | CallArgumentType / UnknownKeywordArgument / DuplicateArgument |
| `call_t2_neg_out.jde` | InvalidOutArgument / CallArgumentType / OutParameterUnassigned / DuplicateArgument / UnassignedLocal |
| `call_t2_neg_spread.jde` | InvalidSpreadArgument / CallArgumentType / CallArgumentCount（String 元素、非容器、字典键/值/any、固定 tuple 过多、kwargs 值类型） |
| `call_t2_neg_out_spread.jde` | InvalidOutArgument（out 签名+spread、无 out 签名+显式 out+spread） |
| `call_t2_neg_builtin.jde` | UnknownKeywordArgument / InvalidSpreadArgument / InvalidOutArgument（print/len/range/assert/异常构造器） |
| `call_t2_neg_override.jde` | OverrideSignatureMismatch / TraitMemberConflict / InterfaceImplementationMismatch（out kinds 不同） |
| `call_t2_neg_d03_class_const_default.jde` | NotConstantExpression（D-03；Sema 拒绝不写镜像） |
| `call_t2_neg_d04_enum_into_int.jde` | TypeMismatch（D-04；Sema 拒绝） |
| `call_t2_neg_d05_dynamic.jde` | UnknownKeywordArgument / InvalidSpreadArgument / InvalidOutArgument（D-05） |
| `call_t2_neg_parse_positional_after_keyword.jde` | L3 parse（`f(a = 1, 2)`、`f(b = 1, *xs)`、`f(**{…}, 2)`） |
| `call_t2_neg_parse_star_default.jde` | L3 parse（`*args =`、`**kwargs =`、`out *xs`） |
| `call_t2_neg_parse_kwout.jde` | L3 parse（`out n = 5`） |
| `call_t2_project_neg/` | 跨模块：UnknownKeywordArgument / CallArgumentType（out 精确类型） |

`call_t2_run_tests.py`：标准库 Python 脚本；`--native … --stage1 … [--strict-emit] [--verbose]`；
正例要求 lex/parse/sema 零诊断，负例要求 build 失败且不写镜像、`check --json ok=false` 且命中期望 code。
（当前 t2 正例在 emit 阶段会因旧 emitter 报错；`--strict-emit` 供 t3 完成后开启。）

## 6. HIR 接口映射表（§9.6 推荐名 → 实际字段；全部保留原名，仅追加辅助字段）

| 契约（§9.6） | 实际（compiler/src/hir/hir.jde） |
|---|---|
| `HirExtArg{kind,name,expr,target,span}` | 同名同型 `HirExtArg`：`kind:String="positional"`, `name:String=""`, `expr:HirExpr?`, `target:HirLValue?`, `span:Span` |
| `HirExtSig{param_names,param_kinds,has_default,default_exprs,default_mode}` | 同名同型 `HirExtSig` |
| `HirCallExpr.ext_args: Array[HirExtArg]` | 同名（默认 `[]`） |
| `HirCallExpr.ext_slots: Array[int]` | 同名（默认 `[]`） |
| `HirCallExpr.ext_sig: HirExtSig?` | 同名（默认 `null`） |
| `HirCallExpr.has_spread: bool` | 同名（默认 `false`） |
| `HirCallExpr.ext_param_count: int` | 同名（默认 `0`） |
| `HirCallExpr.ext_returns_void: bool` | 同名（默认 `false`） |
| `HirFunction.default_exprs: Array[HirExpr?]` | 同名；无默认形参的函数为 `[]`，否则与声明形参对齐（无默认→`null`） |
| `HirFunction.abstract_default_positions: Array[bool]` | 同名；仅当存在 true 时为对齐数组，否则 `[]` |
| `HirLocal.is_out_param: bool` | 同名（默认 `false`） |
| `HirMethod.param_names/param_kinds/default_exprs` | 同名；**对具体方法与抽象方法都填**（具体方法 default_exprs 与 HirFunction 共享同一数组对象） |
| `HirIfaceMember.param_names/param_kinds/default_exprs` | 同名（既有 `param_types` 保留） |
| 追加辅助字段（契约未列，t3 可用） | `HirFunction.param_kinds: Array[String]`、`HirMethod.param_types: Array[String]` |

### 6.1 ext_args / ext_slots 的精确约定（t3 实现依据）

- **静态绑定（`has_spread=false` 且 `ext_args` 非空）**（t8/F-2 修订）：`ext_args` 顺序 = **每个显式实参按源码
  顺序各一条**（`positional`/`keyword`/`out`；多余位置实参→`positem`；未命中固定形参的关键字→`kwitem`）→
  （若有 `*args` 槽）`varargs` 占位条目 →（若有 `**kwargs` 槽）`kwargs` 占位条目 → 按形参声明序的未绑定
  fixed 槽（`default` 或 `sentinel`，只追加缺省条目）。`ext_slots[i]` 与 `ext_args` 等长并行；实际形参槽
  0..ext_param_count-1 各由一条**占位/显式条目**恰出现一次（双射），`positem`/`kwitem` 条目的
  `ext_slots[i] = -1`（只求值/聚合，不直接占槽）。emitter 逐条按 `ext_args` 顺序求值到临时量：
  `positem`/`kwitem` 临时量分别累积；`varargs` 占位处用 `JO_NEW_TUPLE n` 依出现序合成 Tuple；
  `kwargs` 占位处用 `JO_NEW_DICT` + 逐项 `DICT_PUT`（`name` 出现序=插入序）合成 Dictionary。
  这保证 `*args` 多余位置值、`**kwargs` 项与固定形参关键字全部按**源码顺序**求值（t5 F-2）。
  - `keyword`：`name`=关键字名，`expr`=值表达式（已按形参类型 expected lower）。
  - `out`：`target`=已解析 `HirLValue`（`lower_lvalue` 结果：LocalTarget/GlobalTarget/FieldTarget/
    StaticFieldTarget/IndexTarget；不含 InterfacePropTarget）；`expr=null`；`name`=关键字 out 时的参数名
    （仅调试）。求值/建盒/写回由 emitter 按 §9.3/§9.5。
  - 多余位置实参（进 `*args`）：`kind="positem"`，`expr`=值表达式（按 varargs 元素类型 expected 过），
    `ext_slots=-1`；在源码位置求值。
  - 未命中固定形参的关键字实参（进 `**kwargs`）：`kind="kwitem"`，`name`=关键字名，`expr`=值表达式
    （按 kwargs 值类型 expected 过），`ext_slots=-1`；在源码位置求值。
  - `*args` 槽：`kind="varargs"` 占位（`expr=null`），`ext_slots` 指向 varargs 槽；emitter 把此前的
    `positem` 临时量依出现序合成 Tuple（0 个→空 Tuple）。
  - `**kwargs` 槽：`kind="kwargs"` 占位（`expr=null`），`ext_slots` 指向 kwargs 槽；emitter 把此前的
    `kwitem` 临时量按 `name` 出现序写入新 Dictionary（0 个→空字典）。
  - 缺省：`default`（仅 `default_mode=="caller"`：接口调用 / 非 spread 抽象调用）——`expr` 为声明上下文的
    默认表达式（与 `ext_sig.default_exprs[i]`/`HirFunction.default_exprs[i]` 同一节点对象）；
    `sentinel`——`expr=null`，由 emitter 装哨兵常量 `LOAD_CONST`（callee-side 默认协议）。
  - `ext_sig`：`param_names/param_kinds/has_default/default_exprs` 与目标签名对齐（有 default 的 normal 槽
    `has_default=true` 且 `default_exprs` 非空）；`default_mode` = `"caller"`（接口或非 spread 抽象）或
    `"callee"`（其它）。`ext_param_count`=声明形参总数；`ext_returns_void`=目标返回 void。
- **spread（`has_spread=true`）**：`ext_args` 仅含源码顺序的 `positional`/`keyword`/`spread`/`keyword_spread`
  （`expr`=值/操作数；`keyword` 带 `name`）；`ext_slots=[]`；不出现 `out`/`default`/`sentinel`
  （Sema 对含 out 签名/显式 out 与 spread 组合已拒绝）；`ext_sig.default_mode`：**仅接口** `"caller"`，
  其它（含抽象 spread）`"callee"`；`ext_sig.default_exprs` 非空项按声明序用于 caller 注入（接口）。
- **旧调用**：`ext_args=[]`, `ext_slots=[]`, `ext_sig=null`, `has_spread=false`, `ext_param_count=0`,
  `ext_returns_void=false`；old `args/arg_slots/...` 语义原样。新路径调用不再设置 `unsupported_args`，
  也不再设置 `has_unsupported_params` / `unsupported_args`（旧旗标仅对未覆盖路径保留）。
- **默认表达式 lowering 上下文**：`lower_all_defaults()` 在全部函数/全局/类/接口壳建立之后、模块初始化与函数体
  之前执行；对默认表达式用 `current_function=null`、空 LowerScope、无 class/field/static-init 上下文、
  `lower_expr_expected(expr, 形参类型文本)`（泛型擦除后文本）。`HirGlobalExpr.module_name/symbol_id` 等
  既有跨模块引用字段同函数体机制。
- **abstract_default_positions**：`lower_function` 对每个具体方法沿基类链查找同名**抽象**
  （`HirMethod.function_index < 0`）祖先；该位自己无 default（`fn.default_exprs` 为 null/不存在）而抽象祖先
  有 default → true。仅当至少一个 true 时写入对齐数组（t3 prologue：收到哨兵时抛 missing required）。
- **link**：`relink_unit` 重定位 `prog.functions[*].default_exprs`（含具体方法）、`cls.methods[*].default_exprs`
  （仅 `function_index < 0` 的抽象方法）与 `cls.iface_methods[*].default_exprs`；
  `relink_call` 重定位 `ext_args[*].expr/target`，**跳过** `kind=="default"` 的 expr（与声明默认同节点）；
  `ext_sig.default_exprs` 不再单独重定位（同上，避免重复映射）。共享节点不会被二次重定位。
- `--hir` dump：扩展调用打印 `ext(has_spread=…, param_count=…, returns_void=…, slots=…)`、每项
  `ExtArg(kind=…, name=…, slot=…)`（+ expr 或 target）与 `ExtSig(mode=…, params=…, defaults=…)`；
  函数打印 `Defaults(count=…, abstract_positions=…)` 与 `default[i]:`；out 局部打印 `out_param=true`。
  旧程序（这些字段全空）的 dump 文本不变。

## 7. 旧镜像字节 / 旧诊断 / 旧 flags

- 未改 `.jbc` 格式、opcode、常量池/类记录/函数记录（本任务完全不改 emitter/runtime；无 opcode/记录变更）。
- 旧正例 `.jbc` 字节：候选 vs 旧种子 72/72 SHA-256 相同（§3.5）。旧负例 52/52 诊断 JSON 逐字段相同。
- 旧 flags/CLI/诊断 JSON schema：`main.jde`/`diagnostics/json.jde` 未改；新增诊断沿用同一 `SemaDiagnostic` →
  `jd_from_sema` 输出字段（phase="sema"、code/message/span）。
- 旧正例程序没有默认/out/varargs/关键字/spread 形态 → `ext_*` 全空、`default_exprs` 空、`is_out_param=false`、
  无 sentinel/新 opcode；lowering 走原路径（`maybe_extend_call` 直接返回）；旧字节不变由 §3.5 证明。

## 8. bootstrap-safe 说明

- `compiler/src` 中所有新增逻辑只用旧子集：普通 class（`OutLvalueInfo`、`LowerCallTarget`、`HirExtArg`、
  `HirExtSig`）、`Array[...]`、`while`/`for`、`if/elif`、布尔/字符串、既有 `as` 强转、`Array[HirExpr?]`（旧种子
  已支持 nullable 元素数组，已在旧种子 `check` 中实测通过）。**未使用**默认形参、关键字实参、`*args`/`**kwargs`、
  `out` 形参/实参、`*`/`**` 展开或任何新 builtin 来编写编译器逻辑（新 HIR 字段/类本身用旧 class 写法）。
- 旧种子编译当前 `compiler/src` 成功并产出候选（§3.2），即 bootstrap-safe 的直接证据；oracle `check compiler/src`
  exit 0（§3.1）。

## 9. 已知边界 / 风险 / 需 t3 或后续

1. **t3 必须实现 emitter**：扩展调用的静态绑定发射（ext_args/ext_slots、out 盒+写回、varargs tuple、kwargs dict、
   default/sentinel）、运行期绑定（has_spread、ext_sig、TypeError 可捕获）、函数入口哨兵 prologue、
   `HirLocal.is_out_param` 读写盒化、`abstract_default_positions` 缺省抛错；旧 emitter 的
   `has_unsupported_params` 检查现在不会再被新语法函数触发（字段为 false），但旧 emitter 会忽略 ext_* 并以旧方式
   报 param/arg 数不匹配（emit 阶段），t3 完成后这些错误应消失并需 `--strict-emit` 全绿。
2. 新语法正例在 native 上的运行期输出/字节码（validate、TypeError 可捕获性、D-07 写回故障）不属 t2 证据；
   由 t3/t4 验证。`call_t2_*` 正例的期望运行输出未在本报告声明（前端仅断言零 sema 诊断；语义由 oracle 探针
   268 条覆盖）。
3. `any` 动态调用：仍只支持纯位置实参（D-05）；`any` 成员/callee 在 native Sema 解析为 `Unknown`，动态拒绝
   逻辑对 Any/Unknown 均生效；目标有 out/varargs/默认/kwargs 的运行期动态行为不保证（契约 D-05）。
4. 常量默认检查在类型为 Unknown 时也会执行（为 D-06 模块别名默认落为 NotConstantExpression）；对错误恢复
   程序可能多报 NotConstantExpression（非 L1 探针影响的附加诊断）。
5. 重复 out 位置键只做保守结构匹配（同位置同键）；别名（`b = a` 字段、非字面量下标）不静态检测（与 oracle 一致）；
   枚举同值不同成员的键按成员名区分（oracle 按底层值归一，可漏报同值不同成员重复；不影响门禁探针）。
6. `void` 形参的 VoidTypeNotAllowed 只在参数表校验处新增（不影响其它既有 void 规则）。
7. 新 `ArrayElementTypeUnresolved` 只在“无 expected 的空数组字面量”语境发出（旧 fixtures 不受影响）。
8. 未实现契约中明确归 t3 的唯一新 opcode/VM 改动；无 errata 需求（本任务范围与冻结契约一致，未发现需改契约
   的语义缺口）。`gen_t3_legacy_regression.py` 的 `NEW_PREFIXES` 增加了新前缀，属测试脚本对齐，不改旧期望。
9. 本报告未声称 `compare_native.py` 的全量 native `run` 门禁通过（需 t3）；t2 证据是前端 Sema 级 268/268 +
   新 fixtures 23/23 + 旧回归 124/124 + oracle 双命令 + 旧种子→候选。
