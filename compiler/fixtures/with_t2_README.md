# Jadeer `with` 前端（t2）实现报告

> 任务：**t2 — 实现：with 前端（Parser/AST/Sema/HIR/lowering/link）**（2026-12-23）。
> 契约：[docs/JADEER_WITH_CONTRACT.md](../../docs/JADEER_WITH_CONTRACT.md)（冻结，v1）。
> 范围：本任务只改 `compiler/src/`（前端；**不改** `compiler/src/bytecode/emitter.jde`）与
> `compiler/fixtures/`。emitter 与 runtime-native 由 t3 负责。未改 `docs/`、`scripts/`、
> `runtime/`、`runtime-native/`、`build/selfhost/`。

## 1. 改动文件

| 文件 | 改动 |
|---|---|
| `compiler/src/ast/ast.jde` | 新增 `WithItem { context: Expr?, binding: Ident?, span, binding_type: String }`（`binding_type` 是 Sema 写回的别名静态类型文本，供 lowering 用）与 `WithStmt { extends Stmt; items: Array[WithItem]; body: Block }`。 |
| `compiler/src/parser/parser.jde` | 新增 `allow_as` 状态、`parse_expr_no_as` / `parse_expr_inner`（顶层禁用 `as` 转换、括号/中括号/花括号内 `parse_expr()` 恢复）、`can_start_expr`、`parse_with_stmt`、`parse_with_suite`（必须 NEWLINE INDENT statement+ DEDENT，拒绝单行/空 suite）；`parse_stmt` 对 `TokenKind.With` 分派。另外允许**空类体** `class C:`（oracle 接受；pro34 的 L1 探针需要它，见 §6）。 |
| `compiler/src/ast/dump.jde` | 新增 `dump_with_item` + `WithStmt(items=N)` 文本；旧节点文本不变。 |
| `compiler/src/ast/view.jde` | 新增 `with_item_node` + `WithStmt` 视图节点；旧节点文本不变。 |
| `compiler/src/sema/sema.jde` | 新增 `Symbol.is_with_binding`；协议检查 `with_class_symbol` / `with_enter_shape_ok` / `with_exit_shape_ok` / `check_with_stmt`；`check_stmt_inner` 分派；`check_assign_target` 与 `analyze_out_lvalue` 对 with 别名报 `AssignToConst`（D-02）；bare `null` 管理器报 `NullLiteralNotAllowed` 并吸收。 |
| `compiler/src/hir/hir.jde` | 新增 `HirWithEntry { manager, binding_index, span }` 与 `HirWithStmt { extends HirStmt; entries; body }`。 |
| `compiler/src/hir/lower.jde` | 新增 `lower_with_stmt`；`lower_stmt` 分派；`erase_stmt_tree` 擦除 with 条目 manager 表达式与 body 的泛型应用。 |
| `compiler/src/hir/link.jde` | 新增 `relink_with_stmt`（entries[*].manager + body）；`relink_stmt` 分派。 |
| `compiler/src/hir/dump.jde` | HIR dump 新增 `With(entries=N)` / `Entry(binding_index=..)` / manager / body。 |
| `compiler/fixtures/gen_t3_legacy_regression.py` | 旧 fixture 过滤列表 `NEW_PREFIXES` 追加 `with_t2_`、`with_t3_`。 |
| `compiler/fixtures/with_t2_*` | 5 个单文件正例 + 2 个正例项目 + 74 个单文件负例 + 3 个负例项目（§4）。 |
| `compiler/fixtures/with_t2_run_frontend_tests.py` | 自测脚本（fixtures + 全部 with 探针的前端回放；支持 oracle 直驱与候选 VM 两种模式）。 |
| `compiler/fixtures/with_t2_README.md` | 本报告。 |

未改：`compiler/src/bytecode/emitter.jde`、`runtime-native/**`、`runtime/**`、`docs/**`、`scripts/**`、
`build/selfhost/**`。t2 未更新任何固定点。

## 2. Parser / AST

- 文法（冻结）：`with_stmt ::= "with" with_item ("," with_item)* ":" suite`，
  `with_item ::= no_as_expr ["as" IDENT]`；只作语句、无值；suite 必须是缩进块（≥1 条语句）。
- `no_as_expr`：`parse_expr_no_as` 设 `allow_as=false` 后走同一个 `parse_expr_inner`；
  `parse_binary` 的 `as` 分支增加 `and self.allow_as` 条件。模板内的
  `parse_paren_expr` / `parse_call_args` / `parse_brace_literal` / 数组 / 下标 / 类型实参
  都调用 `parse_expr()`，它保存旧值、置 `allow_as=true`、结束后恢复 —— 所以
  `with (raw as C) as c:` 合法，而 `with a as C:` 永远是“管理器 a / 别名 C”。
- `can_start_expr` 与 oracle `Parser::can_start_expr` 对齐（Identifier/Integer/Float/String/
  True/False/Null/SelfKw/Super/Await/Not/Plus/Minus/Tilde/LParen/LBracket/LBrace）。
  不满足时（`, :` 等）报 `ExpectedExpression` 并造 `ErrorExpr` 继续（L3 语法拒绝；不进入 Sema）。
- 拒绝路径（L3，全部有 fixture + 探针回放）：单行 suite、空 suite、尾逗号、缺冒号、
  `as` 缺名、关键字作别名、别名类型标注、逗号换行拆分、模块顶层 with、表达式位置 with、
  `with ... else`、双重 `as`、缺管理器、EOF 缺 suite、`, :`、`, as b`。
- 空类体：`class C:` 后没有缩进块时，native 旧实现报 `ExpectedIndent` 而 oracle 接受空类。
  pro34（`with_class("", "")` → 空类 C，缺失 enter+exit 两条 L1）必须进入 Sema 才能对齐，
  因此 `parse_class_after_keyword` 在无 `Indent` 时返回空 `members` 的 `ClassDecl`（不报错）。
  其余 suite（if/while/for/func/try/with）规则不变；仓库旧 fixtures 里没有空类体（扫描确认）。

## 3. Sema（诊断、协议、作用域、流）

### 3.1 协议检查（对照 oracle `analyzer` 的 analyze_with_flow / enter_shape_ok / exit_shape_ok）

逐条目（源码顺序）：

1. `check_expr(manager)`（无期望类型；`null` 字面量 → `NullLiteralNotAllowed` + 按 Error 吸收）；
2. `manager_view = view_type(manager_ty)`（有界类型参数看上界；nullable 不展开）；
3. 合法候选 = `manager_view.kind == Class && !is_nullable` 且类符号存在且 `!is_builtin_exception`
   （`with_class_symbol`：先 `lookup_class_symbol(view.name)`；失败时在 top scope 里找
   `kind==Class && from_import && type.name==view.name` 的别名导入符号 —— `from lib import C as Alias`
   的 `type.name` 仍是 `C`，这样 cm05 才能找到类符号。仅 with 协议检查用，不改旧路径）；
4. 沿继承链 `find_member_inherited(cls, "_enter")`：
   - 缺失 → `InvalidEnterHook` / `context manager has no '_enter' instance method` @ manager 表达式 span；
   - 找到：非 Method / `is_static` / `params.len() != 0` → `InvalidEnterHook` /
     `'_enter' must be an instance method with zero explicit parameters` @ 成员声明 ident span；
   - `enter_ret` = `member_type_for_receiver(view, msym).return_type`（泛型类按实参替换；
     Method 但缺 return 时按 Error）；
5. 独立查 `_exit`：缺失 → `InvalidExitHook` / `context manager has no '_exit' instance method` @ manager span；
   形态不符 → `InvalidExitHook` / `'_exit' must be an instance method taking one 'BaseException?' parameter and returning bool`
   @ 成员声明 ident span。形态条件：`kind==Method && !is_static`、`params.len()==1`、
   `param_kinds.len()==1 && param_has_default.len()==1`、`param_kinds[0]=="normal"`、
   `!param_has_default[0]`、`return_type` 结构恰为 `bool`（非 nullable）、
   `params[0]` 结构恰为 `Nullable(Class "BaseException")`（无 type_args）。`Exception?`/`BaseException`/
   `any`/`void`/`bool?`/`int` 都按 oracle 归为形态不符；
6. 非用户类、非 Error 的管理器（含 `any`：D-01）→ `InvalidContextManager` /
   `expression is not a context manager` @ manager 表达式 span（本条不再有 Hook 诊断）。

绑定步骤（同一 item 内，hook 诊断之后）：

- `void_binding`（`_enter` 返回 `void` 且带 `as`）→ `InvalidEnterHook` /
  `'_enter' returns void and cannot be bound with 'as'` @ 别名 ident span；随后别名按 `Error` 声明
  （body 读它不再报 UndefinedName；与 oracle 相同）；
- 别名 `_` → `ReservedName` / `'_' is a reserved name and cannot be a with binding` @ 别名 span
  （不声明符号）；
- 否则在**游离**的 with 作用域里声明 `SymbolKind.Variable` + `is_with_binding=true`；
  同名已在该 with 作用域 → `DuplicateDeclaration` / `duplicate declaration '<name>'` @ 第二个别名 span
  （与 oracle 同 span 的 void 诊断在前：先 void 后 ReservedName；错误最终按 JSON 排序位置输出）；
- 别名类型 = `_enter` 返回类型（`any`、nullable、类实例、泛型替换后类型、Error 吸收）。
- 条目之间的别名不可见：整个条目循环期间 with 作用域不挂在 `current_scope` 链上（oracle 的
  detached with_scope 同构）→ 后续条目 manager 表达式引用前一条别名 = 既有 `UndefinedName`（pro76）。

诊断顺序/最终排序沿用既有 JSON 排序（按源位置稳定排序，同位置保持生成顺序）；L1 回放 46/46
逐项相等（code、message、startLine/startColumn/endLine/endColumn、顺序）。

### 3.2 别名作用域、DA、流（契约 §3.3 / §4.6）

- 所有条目分析完后：`current_scope = with_scope`（parent = 原作用域），别名全部加入当前 flow 的
  assigned（DA=true、无收窄事实）；`check_block(body, true)` 再开 body 块作用域（可 `var` 同名遮蔽别名）。
- 离开 body：`flow_prune_state(flow, with_scope)` + `flow_prune_active_outcomes(with_scope)` 剪除别名，
  再 `pop_scope()` 恢复外层作用域（被别名遮蔽的参数/局部恢复）。
- **正常出口 = body 的正常出口**（`self.flow` 就是 body 结束后状态）；异常/return/break/continue
  不并入 normal（与 oracle 的保守规则一致）。body 必然 return/raise → with 之后不可达 → 不报 `MissingReturn`；
  body 可正常落空 → 正常继续（非 void 函数末尾自然报 `MissingReturn`）。
- body 内对**外层局部**的赋值 DA 随正常出口流出（pro81）；body 内新学的收窄事实随 body 块作用域剪除、
  不流出（pro80）；进入 body 时继承外层已成立的收窄（ix09）。
- 循环的不动点探针轮（`suppress_diag=true`）同样跑 with：别名符号每轮新建、诊断不产生、
  `item.binding_type` 只在非 suppress 轮写回（与 `check_expr_expected` 的 sema_type 写回策略一致）。

### 3.3 只读别名（D-02）

`check_assign_target`（`NameExpr`）与 `analyze_out_lvalue`（out 实参）对
`Symbol.is_with_binding` 报既有码 `AssignToConst`（message `cannot assign to const '<name>'`，
span = 目标 ident / out 实参 ident）。普通赋值、复合赋值、`out` 实参均拒绝（ng02–ng04 reject_ok）。

### 3.4 L1 诊断模板实现（逐字）

| code | message | span |
|---|---|---|
| `InvalidContextManager` | `expression is not a context manager` | manager 表达式 |
| `InvalidEnterHook` | `context manager has no '_enter' instance method` | manager 表达式 |
| `InvalidEnterHook` | `'_enter' must be an instance method with zero explicit parameters` | `_enter` 声明 ident |
| `InvalidEnterHook` | `'_enter' returns void and cannot be bound with 'as'` | 别名 ident |
| `InvalidExitHook` | `context manager has no '_exit' instance method` | manager 表达式 |
| `InvalidExitHook` | `'_exit' must be an instance method taking one 'BaseException?' parameter and returning bool` | `_exit` 声明 ident |

L2 复用：`ReservedName`、`DuplicateDeclaration`、`TypeMismatch`、`UnknownMember`、`UndefinedName`、
`InvalidOperator`、`MissingReturn`、`InstantiateAbstractClass`、`NullLiteralNotAllowed`
（以及混入的 `InvalidEnterHook`/`ReservedName` 同报）；这些均为既有 Sema 路径产生，未改其旧语义。

## 4. Fixtures

位置：`compiler/fixtures/`。全部由 `with_t2_run_frontend_tests.py` 驱动。

正例（`check` / `--sema` 0 诊断；已用 Rust oracle 独立复验全部 exit 0）：

| fixture | 覆盖 |
|---|---|
| `with_t2_syntax_pos.jde` | 基本 with + 缩进 suite、多语句、`pass`、注释/空行、多管理器（混合别名/无别名）、嵌套 with、if/while/for 内、类 `_init` / `static` 内、括号跨行、条件表达式管理器、`(raw as C)` 括号内转换、`with_ident` 之类标识符。 |
| `with_t2_protocol_pos.jde` | `_enter` 返回 int/String/类实例/nullable/any、void 无别名、多级继承、abstract 类型变量、trait `uses`、interface + 普通公共方法、泛型 `Box[int]`、有界类型参数、nullable 收窄、`any` 经 `is` 收窄、`super._enter`/`super._exit`。 |
| `with_t2_scope_pos.jde` | 别名遮蔽参数/局部并恢复、body 内 `var` 同名遮蔽、body 内 DA 流出、重复读别名、别名遮蔽类名、`_ctx`。 |
| `with_t2_flow_pos.jde` | body 全 return/raise（无可达末尾，不报 MissingReturn）、条件 return、嵌套 return、break/continue 穿过 with、with 内层循环 break 不离开 with、DA 流出。 |
| `with_t2_interactions_pos.jde` | try/except/else/finally 与 with 双向组合、match 在 body / with 在 arm / 别名在 guard、match 绑定作管理器、用户异常被 `_exit` 抑制、默认/关键字/varargs/spread/out 调用产生管理器、static 方法内 with、`const`/全局、`super` 覆写。 |
| `with_t2_project_pos/`（main+lib） | 跨模块导入类/工厂（默认+关键字）/泛型类/抽象基类工厂返回的基类变量/导入用户异常/库内 with。 |
| `with_t2_project_alias_pos/`（main+lib） | `from lib import AliasCtx as Alias` 的别名导入管理器（D-03 建议写法，同时导入返回类型）。 |

负例（都会编译失败；不写 `.jbc`；逐类对应的 L1/L2/L3 对齐由探针回放精确验证）：

- `with_t2_neg_l1_*`（41 个）：非类管理器 int/String/Array/void/enum/内置异常/nullable 类/接口/无界类型参数/括号元组；
  `_enter` 缺失、带参、默认参数、`*args`、`**kwargs`、`static`、实例字段、静态字段、void+`as`；
  `_exit` 缺失、0 参、2 参、`Exception?`、非可空 `BaseException`、`any`、void 返回、`bool?` 返回、int 返回、
  默认参数、`out`、`*args`、`static`、字段；显式接口实现（两个缺失）、用户异常类管理器（两个缺失）、
  多条目重复形态诊断、多条目混合顺序、void `_enter` + `as _` 等。
- `with_t2_neg_l2_*`（12 个）：`ReservedName`、`DuplicateDeclaration`、`TypeMismatch`、`UnknownMember`、
  with 之后/第二条目引用别名的 `UndefinedName`、manager 未定义 `UndefinedName`、`InvalidOperator`、
  `MissingReturn`、`InstantiateAbstractClass`、`NullLiteralNotAllowed`、`InvalidEnterHook`+`ReservedName`。
- `with_t2_neg_parse_*`（17 个）：§2.4 的 17 条 L3 语法拒绝（见 §2）。
- `with_t2_neg_d01_any_manager.jde`、`with_t2_neg_d02_assign.jde`、`with_t2_neg_d02_augassign.jde`、
  `with_t2_neg_d02_outarg.jde`：D-01/D-02 reject_ok（native 静态拒绝）。
- `with_t2_neg_project_*`（3 个目录）：main 使用处缺 hook、lib 内 with 缺 `_exit`、lib 内 `_enter` 形态不符
  （诊断归属 lib / main 由 `--sema-root` 项目 Sema 产生）。

## 5. HIR / lowering / link 接口（t3 依赖，对照契约 §2.5 / §6.2）

```jadeer
class HirWithEntry:
    var manager: HirExpr? = null
    var binding_index: int = -1          # -1 = 无别名；否则是 HirFunction.locals 下标
    var span: Span = Span.new(...)        # 条目 expr [as name] 的 span

class HirWithStmt:
    extends HirStmt
    var entries: Array[HirWithEntry] = []   # 源码顺序；≥1
    var body: HirBlock = HirBlock.new()
```

- `HirLocal.kind == "with"`（与 `"match"` 同类机制）；`is_const = true`（只读），
  `type_name` = 别名静态类型（`semantic_type_text`，擦除后规范类型文本：类名、`int?`、`any` 等），
  `name`/`span` = 别名 ident；局部在函数 `locals` 中按 lowering 顺序稳定编号，`binding_index` 指向它。
  无别名条目 `binding_index = -1`。
- lowering（`lower_with_stmt`）：按源码顺序先 `lower_expr(manager)`，再 `add_local` 声明该条目别名
  （因此后续条目 manager 在 Lower 作用域里也看不到前面的别名，与 Sema 一致）；别名在独立的 with 作用域里，
  body 用 `lower_block(body, true)`；完成后弹作用域。`erase_stmt_tree` 对 with 条目 manager 与 body
  做泛型应用擦除。
- HIR 半成品防护：`entries` 为空、`manager == null`、别名 ident 名为空等不一致 →
  `self.program.unsupported_decls.append("with ... (internal: missing semantic info)")`，
  由 emitter 的既有 `unsupported_decls` 检查报错并**拒绝写 `.jbc`**（native 没有独立 HIR validate；
  Sema 有诊断时 CLI 不会进入 lowering，只有 `--hir` 调试路径可能看到占位 HIR）。
- link（项目模式）：`relink_with_stmt` 遍历 `entries[*].manager` 与 `body`（`HirLocal` 下标不参与 link）；
  `relink_stmt` 已分派 `HirWithStmt`。项目 `--hir` 实测输出 `With(entries=..)` / `Entry(binding_index=..)` /
  `Local(index=.., ..., kind="with")`。
- HIR dump：`With(entries=N)`、`Entry(binding_index=K)`、manager 子树、body 子树。

**emitter 所需信息均已在 HIR**：`entries` 顺序、每层 `manager` HIR、`binding_index`
（`-1` = 无别名，> = 写该 local 槽）。emitter 按名字调用 `_enter`/`_exit`（不需 method index）。
t2 **未**改 emitter；t3 在 `emit_stmt` 中应对 `HirWithStmt` 做 §6.3 的嵌套展开。

## 6. bootstrap-safe 与候选镜像

- `compiler/src/**/*.jde` 未使用 `with` 源码语法：扫描 `^\s*(async\s+)?with\b` 的语句候选 = **0**
  （契约 §8.1；旧种子不认识 with 新语法）。
- Rust oracle `check compiler/src`：**exit 0**（语法/语义合法）。
- 用开工旧种子 `build/selfhost/stage1.jbc`（1,206,895 B，SHA-256 `4fdd979a…ca8a`，t2 未改）
  通过 native `jadeer.exe build compiler/src/main.jde --sema-root compiler/src -o %TEMP%/with-t2-candidate.jbc`
  构建单 stage 候选（240.7 s）：**1,223,263 B**，SHA-256 `dc44413a468afca7fd21c237d73aa8fb6e360a427bbe31de55c4341f6f8641b2`，
  `jadeer-jbc validate` **valid / exit 0**。
- 用该候选（经 `jadeer-vm <candidate> -- <args>`）跑本报告的 fixtures + 全部 with 探针前端回放：全 PASS（§7）。
- t2 **不**改 `build/selfhost/**`、不宣称/重建任何固定点（三级固定点只由 t7 做）。

## 7. 命令与实测输出

### 7.1 任务给定 Verify（仓库根）

```powershell
runtime\target\release\jadeer.exe check compiler\src
# -> exit 0（无输出 = 无诊断）

runtime\target\release\jadeer.exe run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde --emit-jbc C:\temp\jadeer_with_frontend_smoke.jbc
# -> SEMA: diagnostics 0
#    JBC: wrote C:\temp\jadeer_with_frontend_smoke.jbc bytes 6786 functions 6 classes 4
#    exit 0
```

### 7.2 前端自测（oracle 直驱：`jadeer run compiler/src -- ...`，即直接执行改过的前端源码）

```powershell
python compiler\fixtures\with_t2_run_frontend_tests.py --via oracle --fixtures-only
# fixtures: 84 passed, 0 failed (positive=7, negative=77)
# RESULT: PASS

python compiler\fixtures\with_t2_run_frontend_tests.py --via oracle --probes
# fixtures: 84 passed, 0 failed (positive=7, negative=77)
# probes (frontend only, with + reject_ok): 213 passed, 0 failed; L1 compared=46
# RESULT: PASS
```

说明：`--probes` 覆盖 `cases.json` 中全部 `native` ∈ {`with`, `reject_ok`} 的 **213** 条
（209 + 4），`info` 11 条不设门禁；oracle 接受的 134 条要求 `--sema` 0 诊断；L1 46 条要求
native `phase="sema"` 的三新码诊断（code/message/span）与 oracle stderr 逐项、同序相等；
L2 12 条要求至少一个诊断 code ∈ oracle primary codes；L3 17 条要求编译失败；reject_ok 4 条
要求前端拒绝。运行期（run 的 stdout）不在此脚本范围（t3/t4）。

### 7.3 单 stage 候选（旧种子编译）上的同一套自测

```powershell
# 构建（旧种子 build/selfhost/stage1.jbc 为默认 stage1）
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o $env:TEMP\with-t2-candidate.jbc --diagnostics-json $env:TEMP\with-t2-candidate.json
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate $env:TEMP\with-t2-candidate.jbc
# -> built ... ; valid ... (exit 0)

python compiler\fixtures\with_t2_run_frontend_tests.py --via vm `
    --vm runtime-native\out\build\x64-Debug\jadeer-vm.exe --stage1 $env:TEMP\with-t2-candidate.jbc --probes
# fixtures: 84 passed, 0 failed (positive=7, negative=77)
# probes (frontend only, with + reject_ok): 213 passed, 0 failed; L1 compared=46
# RESULT: PASS
```

HIR 冒烟（`--hir`，第一个正例）：`With(entries=..)` 出现且 `kind="with"` 局部存在（脚本 `--hir` 打印
`With=True kind_with=True`）；项目模式 `--hir --sema-root compiler/fixtures/with_t2_project_pos` 也输出
`With`/`Entry`/`Local(kind="with")`。

### 7.4 oracle 自身回归（只读）

```powershell
python docs\probes\with\run_probes.py      # oracle probes: 224 run, 224 passed, 0 failed
python docs\probes\with\gen_cases.py --check   # measure check: 224 cases, 0 differ
```

### 7.5 旧 fixtures 回归（旧种子 vs t2 候选，`gen_t3_legacy_regression.py`）

```powershell
python compiler\fixtures\gen_t3_legacy_regression.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
    --old-seed build\selfhost\stage1.jbc --candidate $env:TEMP\with-t2-candidate.jbc `
    --jbc runtime-native\out\build\x64-Debug\jadeer-jbc.exe
# legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed
```

旧种子与 t2 候选对 124 个旧 fixture（不属于既有 NEW_PREFIXES 的旧语法样例；项目 fixture 用
`--sema-root`）分别 `build`/`check --json`/`run` 比较：build 退出码一致、成功时 `.jbc` 字节
（SHA-256）逐字相同、失败时写出的诊断 JSON 逐字段相同、run stdout/退出码一致、候选镜像 validate 0。
（本批新增的 `with_t2_*`/`with_t3_*` 前缀已加入脚本排除列表。全量 338 个旧 fixture 的字节比对归 t4。）

## 8. 残余限制 / 说明

1. **D-01**：`any` 管理器在 Sema 被 `InvalidContextManager` 拒绝（oracle 动态协议发现不实现），按契约。
2. **D-02**：with 别名只读（`AssignToConst`），oracle `check` 通过但 run lower 崩溃的写法 native 在 Sema 拒绝。
3. **别名导入类成员访问**是 native 既有 Sema 限制（`lookup_class_symbol` 只按可见类名）。with 协议检查
   通过 `with_class_symbol` 的窄回退（`from_import && type.name == view.name`）支持
   `from lib import C as Alias` 管理器（cm05 探针已过）；未改旧成员访问路径，旧行为/旧诊断不变。
4. **空类体**：parser 现在接受 `class C:` 后无缩进块（与 oracle 一致）。旧 fixtures 无此形态；
   旧诊断/CIL 行为未因此改变（旧 fixture 回归见 §7.5）。
5. **null 管理器**：`with null as x:` native 现报 `NullLiteralNotAllowed`（与 oracle 同 code/message/span），
   按 Error 吸收、不再追加 `InvalidContextManager`。
6. **HIR validate**：native 无常驻 HIR validate 遍历；lowering 对半成品用 `unsupported_decls` 拒绝（§5）。
7. **函数体内 `with` 的参数/别名泛型替换**依赖既有 `member_type_for_receiver`（与旧成员访问同一套替换逻辑）。
8. t2 不实现 emitter/runtime：`--emit-jbc`/`run` 的 with 运行期语义与 `JO_GET_PENDING` 属 t3；
   前端正例在 t3 完成前只保证 `--sema`/`--hir` 路径，不保证旧 emitter 生成可运行的 with 镜像。
   **重要（t3 交接）**：t2 结束时的旧 `emit_stmt` 没有 `HirWithStmt` 分支（且默认分支静默 return），
   所以 `--emit-jbc` 在 t3 未开始时会"成功"写出一个跳过整条 with 的镜像（不报 emitter error）。
   因此 t3 必须补上 `HirWithStmt` 的发射分支，不能依赖"emitter 会报错"；本报告的自测门禁用
   `--sema`/`--hir`，不把旧 emitter 的产物当证据。项目正例的 `--emit-jbc` 已能走完
   `lower_project → link_project`（无 LINK error）并进入 emitter（结果 3173 B，含 2 modules），
   说明 `relink_with_stmt` 遍历在项目模式下已运行。

## 9. 执行记录（t2 实测，2026-12-23）

- oracle check compiler/src：exit 0。
- Verify smoke（§7.1）：exit 0，`JBC: wrote ... bytes 6786 functions 6 classes 4`。
- 候选构建：240.7 s；1,223,263 B；SHA-256 `dc44413a468afca7fd21c237d73aa8fb6e360a427bbe31de55c4341f6f8641b2`；validate exit 0。
- 候选 VM 自测（`--via vm ... --probes`）：fixtures 84/84，probes 213/213（L1=46），RESULT PASS。
- oracle 直驱自测（`--via oracle --probes`）：fixtures 84/84，probes 213/213（L1=46），RESULT PASS。
- oracle 探针重放 / gen_cases --check：224/224、0 differ（只读回归）。
- 旧 fixtures 回归（gen_t3_legacy_regression.py，旧种子 vs t2 候选）：124 fixtures（116 top-level + 8 project dirs），124 passed / 0 failed。

---

## 10. t8 修复补记（2026-12-23：t5 非阻塞 findings F-1 / F-2）

t5 审核 PASS 后，captain 要求落实 F-1（medium）与 F-2（low）为**窄回退修复**（不登记 D-05）。
本任务只改 `compiler/src/sema/sema.jde`、`compiler/fixtures/`、`docs/probes/with/`、
`docs/JADEER_WITH_CONTRACT.md`（不改 parser、emitter、runtime）。

### 10.1 实现（`compiler/src/sema/sema.jde` 的 with 协议区）

- **F-1 仅导入子类时的继承钩子**：
  - `with_export_class_symbol(module_name, name)`：按类符号的声明模块 `module_name` 在
    `exports_registry`（`find_project_exports`）的导出表里找同名 `Class` 符号。
  - `with_find_member_inherited(class_sym, name)`：与 `find_member_inherited` 同样的链式查找，
    但基类符号在当前 top scope 缺失时回退到 `with_export_class_symbol(cs.module_name, cs.base_name)`。
    `check_with_stmt` 的 `_enter` / `_exit` 查找改用此函数。
  - `with_ancestor_class_symbol` / `with_find_ancestor_instance` / `with_member_type_for_receiver`：
    沿接收者类的继承链（同样的 exports 回退）解析 owner 类与其实例化实参，用于 `_enter` 返回类型的
    泛型替换（如 `class GenBase[T]` + `class GenSub: extends GenBase[String]`，仅导入 `GenSub`）。
  - `with_enter_shape_ok` / `with_exit_shape_ok` 增加 `recv_cls: Symbol` 参数，内部用
    `with_member_type_for_receiver`。
  - **未改** `find_member_inherited` / `lookup_class_symbol` / `type_symbol_by_name` 等旧成员访问路径：
    只导入 Sub 时 `s.base_method()` 仍报既有 `UnknownMember`（旧种子同样），同时导入 Base 时照常通过。
- **F-2 Unknown 签名 poison 吸收**：
  - `with_sig_poisoned(ft)`：函数类型 `ft` 的任一参数类型或返回类型 `is_errorish`（Unknown/Error）→ true。
  - `with_enter_shape_ok` / `with_exit_shape_ok` 在 poison 时视为形态 OK（不再追加
    `InvalidEnterHook` / `InvalidExitHook`），只保留既有的 `UnknownType` 诊断。
  - `check_with_stmt` 中 `_enter` 的返回类型：poison 时按 `type_error` 吸收（与 oracle 的
    `info.ty = if sig.poison { Ty::Error } else { sig.ret }` 一致），别名不产生级联类型诊断。

### 10.2 新增回归 fixtures（`compiler/fixtures/`）

| fixture | 内容 |
|---|---|
| `with_t2_project_sub_only_pos/`（main+lib） | t8 F-1 正例：`from lib import Sub` / `from lib import Leaf`（**不导入 Base**）。`_enter` 覆写，`_exit` 继承自 `Base`；多级继承 `Leaf→Sub→Base`；异常路径 `_exit(err)` 与外部捕获。oracle `check`/`run` 均 exit 0（stdout 已实测）。 |
| `with_t2_project_sub_base_imported_pos/`（main+lib） | 对照：`from lib import Sub, Base`，行为不变。 |
| `with_t2_project_generic_sub_pos/`（main+lib） | t8 F-1 泛型替换：`GenBase[T]._enter() -> T?`、`GenSub: extends GenBase[String]`，仅导入 `GenSub` → 别名类型 `String?`（`if x != null` 收窄）。 |
| `with_t2_neg_l2_poison_enter_param.jde` | F-2：`_enter(x: Unknown)` → 仅 UnknownType、无 InvalidEnterHook。 |
| `with_t2_neg_l2_poison_exit_param.jde` | F-2：`_exit(error: Unknown)` → 仅 UnknownType、无 InvalidExitHook。 |
| `with_t2_neg_l2_poison_exit_return.jde` | F-2：`_exit(...) -> Unknown` → 仅 UnknownType、无 InvalidExitHook。 |

fixtures 总数 84 → **90**（positive 7 → **10**，negative 77 → **80**）。

### 10.3 新增探针（`docs/probes/with/`，由 `gen_cases.py` 实测写 `cases.json`）

- `pro83_poison_enter_param`、`pro84_poison_exit_param`、`pro85_poison_exit_return`：protocol 组，
  `mode=check`，`level=L2`（oracle 仅 `UnknownType`；native 修复后诊断集合与 oracle 一致）。
- `cm17_imported_subclass_inherits_hooks_from_unimported_base`：cross_module 组，`mode=run`（只导入
  Sub/Leaf；oracle exit 0，stdout 已记录）。
- `cm18_imported_subclass_with_base_imported_unchanged`：cross_module 组，`mode=run`（同时导入基类对照）。
- 探针总数 224 → **229**：with 209 → **214**；protocol 74 → **77**；cross_module 16 → **18**；
  L2 12 → **15**；无 level 134 → **136**；mode run 141 → **143** / check 83 → **86**；
  oracle exit 0 138 → **140** / 非 0 86 → **89**。
- `docs/JADEER_WITH_CONTRACT.md` §1.5/§7.5/§9.1/§10.2 的计数已同步，并在末尾追加
  **§12 t8 errata**（F-1/F-2 修复；F-3 留 t7）。`docs/probes/with/README.md` 统计同步。

### 10.4 t8 验证结果（单 stage 候选：旧种子 `build/selfhost/stage1.jbc`，1,206,895 B / `4fdd979a…ca8a`，未改）

- 候选：`jadeer.exe build compiler/src/main.jde --sema-root compiler/src -o %TEMP%/with-t8-candidate.jbc`
  → exit 0，271.9 s，**1,235,294 B**，SHA-256 `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9`，
  `jadeer-jbc validate` exit 0。
- `runtime\target\release\jadeer.exe check compiler/src` → exit 0。
- Verify smoke `jadeer run compiler/src -- compiler/fixtures/jbc_phase2_ops.jde --emit-jbc ...` → exit 0。
- oracle 探针重放 `python docs/probes/with/run_probes.py` → `229 run, 229 passed, 0 failed`；
  `gen_cases.py --check` → `229 cases, 0 differ`。
- 官方 `compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 <候选>`：
  `214 selected, 214 passed, 0 failed (with)`；`--native-class reject_ok` → 4/4；
  `--level L1` 46/46、`--level L2` 15/15、`--level L3` 17/17；
  分组 syntax 41 / protocol 77 / semantics 45 / interactions 29 / cross_module 18 / legacy_smoke 4 全 PASS；
  `--native-class info` → 11 selected, 11 passed（不设门禁，记录）。
- 前端自测（候选 VM）`with_t2_run_frontend_tests.py --via vm --vm jadeer-vm.exe --stage1 <候选> --probes`：
  `fixtures: 90 passed, 0 failed (positive=10, negative=80)`；
  `probes (frontend only, with + reject_ok): 218 passed, 0 failed; L1 compared=46`；RESULT PASS。
- 旧 fixtures 回归：`gen_t3_legacy_regression.py`（官方）→ `legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed`；
  t5 独立脚本副本（`%TEMP%\jadeer-with-t8\scripts\t8_legacy_regression.py`，362 fixtures）→ `LEGACY SUMMARY: 362 fixtures (positive 140 / negative 222), 362 identical, 0 differ`。
- 旧批次 native compare（candidate 同前）：call_syntax 263/263、exceptions 199/199、generics_abstract 255/255、match_case 260/260（共 977/977 PASS）；
  batch1 只有 oracle replay：285 run, 285 passed。
- oracle 探针总数：`run_probes.py` → `229 run, 229 passed, 0 failed`；`gen_cases.py --check` → `229 cases, 0 differ`。
