# t2 泛型前端 fixtures（generics frontend）

本目录新增（t2 in-scope）：`gen_t2_*` 正例/负例 fixtures 与 `gen_t2_run_tests.py` 自测脚本。
旧 fixtures 未改动。新 fixtures 不被 `.gitignore` 忽略。

## 自测

```powershell
# 用旧种子编译 compiler/src 得到候选（示例；放在 %TEMP%，不覆盖 build\selfhost）
$env:JADEER_STAGE1 = (Resolve-Path build\selfhost\stage1.jbc).Path
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src -o $env:TEMP\ga_t2_candidate.jbc
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate $env:TEMP\ga_t2_candidate.jbc

# 新增 fixtures 自测（正例 run + 负例 check --json/build 不写镜像）
python compiler\fixtures\gen_t2_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 $env:TEMP\ga_t2_candidate.jbc
```

实测（2026-12-22，t10 修复轮候选 `ga_t10_candidate.jbc`）：`gen_t2 fixtures: 46 passed, 0 failed`。

## 正例（B1/B3）

| fixture | 内容 | 期望 stdout（逐行） |
|---|---|---|
| `gen_t2_positive_matrix.jde` | 泛型函数/类/多类型参数/实例与静态泛型方法/显式实参/嵌套应用 `Box[Box[int]]`、`Box[Array[int]]`、`Array[Box[int]]`、`Dictionary[String, Box[int]]`/`_init`/类 const/static 共享/上界视图/继承 `Sub[U]: extends Base[U]`/`extends Base[int]`/重写协变返回/`super` 家族调用（经 `self.get`）/`any` 上 `is Box[int]` 擦除/可空 `Box[int]?` 收窄 | `4 5 2 5 u 9 7 1 k 3 8 2 4 4 hi hi 5 woof 1 2 2 5 9 hi jade 4 true true 1 3`（每行一个） |
| `gen_t2_bound_views.jde` | 上界视图（§3.6）：`T: int` 算术、`T: Array[int]` 下标+`len`、`T: Animal` 成员调用、`T: String` 下标、无界 `T` 同型 `==` 与传参 | `6 11 woof ... j true false` |
| `gen_t2_erasure_runtime.jde` | 擦除（§3.10）：`any` 上 `is Box[int]`/`is Box[String]` 均为真（按原始类）；`Counter[int]`/`Counter[String]` 共享同一静态槽（1,2,2）；擦除方法体 `get` 返回具体值 | `true true true true 1 2 2 1 z` |
| `gen_t2_project/main.jde` + `lib.jde` | 跨模块（`--sema-root gen_t2_project`）导入泛型类/函数 + `class IntBase: extends Base[int]`（D-06 native-only） | `5 hi 6`（`6` 为 D-06 native 自洽期望） |
| `gen_t2_positive_is_as_bounds.jde`（t10） | 有界 `T: Animal` 的 `t is Dog` 保持合法；`(t as Dog).sound()` 取上界视图做 as 关系判定，结果类型为 `Dog` | `true false woof` |
| `gen_t2_old_index_member.jde`（t10 F-1 / t14） | 旧语法回归（无泛型语法）：`xs[obj.field].m()`、`d[obj.key].append(x)`、`xs[i].m()` 的多段 NamedType 试探，以及 `xs[s.picks[i]].bump(4)`（AppliedType 多段 base）都必须回退下标；旧种子/候选 `.jbc` 逐字节相同 | `2 5 7 1` |

## 负例（B2；`jadeer build -o x.jbc` 必须 exit 4、不写 `x.jbc`）

| fixture | 期望诊断 code（L1 消息/span 见契约 §7.2；探针对拍由 compare_native 覆盖） |
|---|---|
| `gen_t2_neg_dup_tp.jde` | `TypeParamNameConflict`（duplicate type parameter） |
| `gen_t2_neg_shadow_tp.jde` | `TypeParamNameConflict`（method-level shadows class-level） |
| `gen_t2_neg_bound_nullable.jde` | `InvalidTypeParamBound` |
| `gen_t2_neg_bound_cycle.jde` / `_nested` | `TypeParamBoundCycle` |
| `gen_t2_neg_bound_mismatch_type.jde` | `TypeArgumentBoundMismatch`（type argument for 'Box'…） |
| `gen_t2_neg_bound_mismatch_call.jde` | `TypeArgumentBoundMismatch`（call 显式实参） |
| `gen_t2_neg_static_class_tp.jde` / `_static_field_class_tp` | `ClassTypeParamInStaticMember` |
| `gen_t2_neg_tp_value.jde` / `_tp_bare_value` | `InvalidTypeParamUse` |
| `gen_t2_neg_tp_not_allowed_main.jde` / `_init` | `TypeParamNotAllowed` |
| `gen_t2_neg_bare_generic.jde` / `_no_inference` / `_wrong_count` / `_non_generic_args` / `_ctor_extra_args` / `_ctor_no_class_args` / `_extends_bare_generic` | `TypeArgumentCount` |
| `gen_t2_neg_invariance.jde` | `TypeMismatch`（`Box[Dog]` 不可赋 `Box[Animal]`） |
| `gen_t2_neg_unbounded_add.jde` | `InvalidOperator` |
| `gen_t2_neg_hash_unbounded.jde` | `UnhashableDictionaryKey` |
| `gen_t2_neg_is_typeparam.jde` | `InvalidTypeTest` |
| `gen_t2_neg_override_mismatch.jde` | `OverrideSignatureMismatch` |
| `gen_t2_neg_extends_bound_mismatch.jde` | `TypeArgumentBoundMismatch` |
| `gen_t2_neg_reserved_tp_underscore.jde` | `ReservedName` |
| `gen_t2_neg_syntax_*.jde`（尾随逗号/空列表/多上界/泛型 trait/文件级 trait/泛型枚举） | parse 拒绝（L3，任意 parse 诊断） |
| `gen_t2_neg_tp_shadow_new.jde` / `_static` / `_const`（t10 F-2） | `InvalidTypeParamUse`：类型参数 T 遮蔽同名类时 `T.new()` / `T.make()` / `T.K` 不得走类成员路径 |
| `gen_t2_neg_tp_shadow_builtin.jde`（t10 F-2） | `InvalidTypeParamUse`：类型参数 `int` 遮蔽内建后值位置 `int(3)` 按 G7 拒绝，且不追加内建级联诊断（仅 1 条） |
| `gen_t2_neg_is_unbounded.jde`（t10 F-3） | `InvalidTypeTest`：无界类型参数不能作 `is` 的源（`'is' cannot be applied to an unbounded type parameter`） |
| `gen_t2_neg_as_generic_nonany.jde`（t10 F-5） | `InvalidTypeTest`：`as` 的泛型实例目标要求源为 any（`type-argument targets of 'as' require an 'any' source`） |
| `gen_t2_neg_bound_unknown_once.jde`（t10 F-6） | `UnknownType` 恰好 1 条（未知名作上界在签名多趟解析中按 code+span 去重） |

## 对 t3 / t4 的接口（实现边界）

* **AST**：`TypeApplyExpr { base: Expr?, type_args: Array[TypeArg], resolution, sema_type }`
  （表达式位置 `[...]` 歧义节点；`resolution` 1=泛型应用、2=回退下标）、`TraitDecl { name, trait_uses, members }`、
  `FuncDecl.qualifier`（显式接口实现）；`Expr.sema_type` 是 Sema 写出的擦除后静态类型文本。
  `dump`/`view` 追加式支持 `TypeApplyExpr`、`TraitDecl`、非空 `qualifier`（旧节点输出不变）。
* **HIR / lowering / link（t3 接口，§6.9）**：泛型在 AST→HIR 之前**完全静态擦除**
  （`hir/lower.jde` 的 `erase_module_generics`）：
  * 删除类/接口/函数/方法的 `type_params`，类型参数引用擦除为其**上界**（无界 → `any`），
    容器内递归擦除，用户泛型应用 `Box[int]` → 原始类名 `Box`；
  * 表达式位置显式类型实参去掉（`f[int](x)` → `f(x)`、`Box[int].new` → `Box.new`、`C[int].m[U]` → `C.m`）；
    `resolution==2` 的歧义节点改回 `IndexExpr`；
  * 因此 HIR 里泛型类/函数/方法各只有一份：无新 HIR 节点、无新 opcode/格式；link 无需新符号种类。
    HIR 函数的签名/局部类型文本是擦除后的（`any`/上界/原始类名）。
  * **t3 必须知道的关键点**：擦除后 Lower 自身无法知道调用点替换后的类型（例如 `Box[Box[int]].items[0]`
    的元素是 `Box`，不是 `any`）。t2 在 `Expr.sema_type` 里保存了 Sema 解析出的擦除后静态类型，
    `Lowerer.lower_expr` 在"含泛型语法的模块"（`generic_erased`）中用 `expr.sema_type` 覆盖
    `HirExpr.type_name`。旧程序（无泛型）不启用该覆盖，`.jbc` 逐字节不变。
    泛型方法体内的 `T` 表达式仍是 `any`（无界）或上界；这是既有 emitter 的
    `print argument type 'any'` / `len ... found any` 拒绝路径——剩余 `gt_unbounded_print`
    （泛型函数体内 `print(a)`，a: T）需要 t3 在 emitter 对擦除后的 any 值做动态打印
    （或采用等价方案）；t2 未改 emitter。
  * 现有 emitter 已能发射大多数擦除后的泛型程序（本目录正例均可运行）；t3 主要负责
    `print(any)` 等擦除后的动态值规则与引擎确认。
* **t4 接手（t2 仅留扩展点/基础数据）**：abstract 类/方法、trait 的 uses/复制/冲突、
  interface 满足性/显式实现/接口槽/属性访问器与相应新诊断（B1–B19）。
  t2 已把 `ClassDecl.is_abstract/trait_uses/implements_types`、`InterfaceDecl/InterfaceMethodMember`、
  `TraitDecl`、`FuncDecl.qualifier`、`TypeExpr AppliedType` 等解析/数据落好；
  Sema 已填 `Symbol.base_type/interface_types` 并为接口/抽象类提供泛型实参与替换所需的
  `member_type_for_receiver`/`iface_closure_matches`/`class_satisfies_interface` 基础函数；
  旧的 `check_interface_impls`（旧 `InterfaceMemberMismatch` 规则）需由 t4 用新的
  满足性/诊断规则替换（例如 `gt_bound_iface_generic_method`、`in_generic_*` 目前失败）。
* **generic × OOP 未由 t2 验证**：`gd_bound_abstract`、`gd_bound_interface` 的检查模式 Sema 通过，
  但 run 模式依赖 t4 的 abstract/interface 发射；`gi_generic_abstract*`、`gi_generic_class_trait` 同理。

## t10 修复轮（F-1..F-6，2026-12-22）

* **F-1** Parser `[...]` 类型实参试探：实参含多段 `NamedType`（如 `obj.field`）或嵌套其中的多段名时
  `type_ok=false` 回退旧下标语义。新增 `gen_t2_old_index_member.jde`；旧种子与候选 `build` 该文件
  `.jbc` SHA-256 相同（1196 B，`081f864e…`）。
* **F-2** `receiver_class_symbol` 对活动类型参数返回 null（落到 NameExpr G7）；NameExpr 的 G7
  遮蔽判定补 `SymbolKind.Builtin`，`builtin_callee_name` 不再把被遮蔽的内建当可调用内建。
  新增 `gen_t2_neg_tp_shadow_new/static/const/builtin.jde`（均只有 1 条 `InvalidTypeParamUse`）。
* **F-3** `IsExpr`：`is_src.kind==TypeParam && bound==null` → `InvalidTypeTest`
  （`'is' cannot be applied to an unbounded type parameter`）；有界 T 保持合法。
* **F-4** `AsExpr` 关系判定前取 `view_type(as_src)`（源 any 仍放行，结果类型仍 `as_target`）。
* **F-5** `AsExpr` 对泛型实例目标（`len(type_args)>0 && as_src.kind!=Any`）→ `InvalidTypeTest`
  （`type-argument targets of 'as' require an 'any' source`）。
* **F-6** `check_type_apply_as_index_ex(..., base_checked, ...)`：MemberExpr base 已检查过时
  复用其结果类型（pending 字段交 IndexExpr 分支消费），不再重复 `check_expr(base)`；
  `UnknownType`（named_type / unknown generic type）改用 `add_generic_error` 去重。

新探针（t10 补入 `docs/probes/generics_abstract/corpus_generics.py` + 重新生成 `cases.json`）：
`gd_tp_shadow_new/static/const/builtin`、`gt_is_unbounded_tp`、`gt_as_generic_nonany`（L1），
`gt_as_bounded_tp_ok`（run）。探针总数 266（match 246 / reject_ok 6 / info 14；L1 59 / L2 35 / L3 24）。
`run_probes.py` → 266/266；`gen_cases.py --check` → 266 cases, 0 differ；`compare_native.py`（候选
`ga_t10_candidate.jbc`，984675 B，SHA-256 `394A53AF…47CB`，validate 0）→ match 246/246、reject_ok 6/6。
