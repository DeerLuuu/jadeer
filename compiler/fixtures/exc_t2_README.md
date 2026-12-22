# Exceptions v1 / t2 — 异常处理前端 fixtures 与验证记录

本目录新增的 `exc_t2_*` fixtures 覆盖异常批次契约（`docs/JADEER_EXCEPTIONS_CONTRACT.md`）
的 A/B 组前端判据：语法/AST、诊断、异常类层级、用户异常类 v1 规范形状、catch 变量、
raise/raise from/裸重抛、try 降级与流分析（DA / nullable 收窄 / MissingReturn）、跨模块。
`t2` 只实现前端（Parser/AST/Sema/HIR/lowering/link/dump）；emitter 与 native VM 由 `t3`
负责。因此本目录的正例目前用 **候选编译器的 `--sema` / `--hir` / `--dump`** 验证；
旧 emitter 还不能发射本批新增 HIR 节点（会报内置异常基类未解析等错误，属预期，不是 t2 失败）。

## 1. 改动路径（t2 in scope：`compiler/src/`、`compiler/fixtures/`）

- `compiler/src/ast/ast.jde`：`ExceptHandler` / `TryStmt` / `RaiseStmt`；19 个内置异常名/父类表辅助函数。
- `compiler/src/ast/dump.jde`、`compiler/src/ast/view.jde`：新 AST 节点 dump / HTML view。
- `compiler/src/parser/parser.jde`：`parse_try_stmt` / `parse_except_handler` / `parse_try_suite` /
  `parse_raise_stmt` 与 `parse_stmt` 分派、严格缩进 suite、错误恢复。
- `compiler/src/sema/sema.jde`：内置 19 异常类型/层级、用户异常类根/规范形状校验、
  raise/except/cause 的 L1 诊断、`.message` 只读、`.new`/`super._init` 异常构造规则、
  catch 变量作用域、`handler_depth`、`FlowOutcome` 风格的 try 流分析（DA/收窄/MissingReturn）、
  `UnknownMember`/只读目标/保留名等。
- `compiler/src/sema/project.jde`：项目模式不为内置异常符号记模块归属。
- `compiler/src/hir/hir.jde`：`HirExceptHandler` / `HirTryStmt` / `HirRaiseStmt` /
  `HirNewExceptionExpr` / `HirExceptionMessageExpr`、`HirClass.is_exception_class`、
  `HirProgram.uses_exceptions`。
- `compiler/src/hir/lower.jde`：AST→HIR lowering；异常类不入函数/方法表；`.new`/`.message`
  专用节点；handler 绑定局部；`uses_exceptions` 置位；用户异常类 base 解析。
- `compiler/src/hir/link.jde`：`uses_exceptions` OR；`HirExceptHandler.ty_class_index`、
  `HirNewExceptionExpr.class_index` 按 `symbol_id` 重定位；handler/body/raise/finally 遍历。
- `compiler/src/hir/dump.jde`：新 HIR 节点、`uses_exceptions`、`is_exception_class` 可读 dump。
- 新增 fixtures：`exc_t2_*_pos.jde`（6 个单文件正例）、`exc_t2_project/`（2 模块）、
  `exc_t2_project_same_name/`（3 模块，两个模块各自声明同名异常类）、
  `exc_t2_neg_*.jde`（18 个负例）、可重跑的前端自测脚本 `exc_t2_run_frontend_tests.py` 与本 README。

未修改 `runtime-native/`、`runtime/`（oracle 只读）、`docs/`、`scripts/`、`emitter.jde`。

## 2. 正例 fixtures（`--sema` / `--hir` 应为 diagnostics 0）

| fixture | 覆盖点 | oracle 实测 stdout（t3 运行期对拍参考） |
|---|---|---|
| `exc_t2_try_basic_pos.jde` | try/except/else/finally 组合；多 handler（含 as）；嵌套 try；handler 中 raise；`return`/`break`/`continue` 穿 finally | 见下 |
| `exc_t2_raise_forms_pos.jde` | `raise e` / `raise e from c` / `from null`；handler 内嵌套 try/finally/else 的裸重抛；跨函数帧 | 见下 |
| `exc_t2_user_exception_pos.jde` | 用户异常类 extends Exception/用户类/ValueError；可选规范 `_init(message)`+`super._init(message)`；继承 `_init`；无 `_init` 的 0/1 参数 `.new`；`.message`；BaseException 根类构造/类型（不可抛另见负例） | 见下 |
| `exc_t2_flow_pos.jde` | try/handler/else/finally 的 DA；handler 入口保留外部收窄；nullable 异常参数收窄；MissingReturn；finally return/break；`while true` 内 try-break | 见下 |
| `exc_t2_catch_binding_pos.jde` | handler 专属 `e`、遮蔽外层同名、两 handler 同名、同类型重赋、重复/宽先 handler（合法，无顺序诊断） | 见下 |
| `exc_t2_nullable_cause_pos.jde`（t8/F-1） | `var v: ValueError?` 作为 `raise TypeError.new("outer") from v` 的 cause（`ValueError? <: Exception?`）；捕获后打印 `outer` | `outer` |
| `exc_t2_project/`（`lib.jde` + `main.jde`） | from-import 用户异常类（含别名）捕获；父类匹配跨模块；跨模块 `raise ... from`；builtin 捕获 lib 抛出的异常 | 见下 |
| `exc_t2_project_same_name/`（`a.jde` + `b.jde` + `main.jde`） | 两个模块各自声明简单名同为 `MyError` 的异常类；各自 new/handler；link 后类身份/下标分离（a→0、b→1） | 见下 |

oracle 实测 stdout（`runtime\target\release\jadeer.exe run <fixture-dir>`；单文件需复制为临时目录的
`main.jde`；`exc_t2_project` 直接用 `run compiler\fixtures\exc_t2_project`）：

- `exc_t2_try_basic_pos.jde`：
```text
finally:value:zero
value:zero
finally:type
type
else-body
finally:neither:else
neither:else
finally::else
:else
inner-finally
outer-finally
wrap
inner-finally
outer-finally
inner
loop-finally
loop-finally
loop-finally
loop-finally
4
```
- `exc_t2_raise_forms_pos.jde`：
```text
caught:made
got:outer
again:outer
cleared:clear
chain-fin
in-handler:orig
nested-fin
caller:orig
finally-runs
outer:kept
```
- `exc_t2_user_exception_pos.jde`：
```text
true
base
hello
inherited
app:sub
value:bad value
rich:rich
null-ok
base:caught-base
root-only
true
x
```
- `exc_t2_flow_pos.jde`：
```text
102
5
110
g-fin
9
-1
h-fin
7
body
9
k-fin
3
all-raise:b
```
- `exc_t2_catch_binding_pos.jde`：
```text
inner:first
after:changed
outer:outer
type:t
first:dup
wide:wide
```
- `exc_t2_project`：
```text
lib:lib-error
sub-by-parent:lib-sub
alias-value:lib-value
builtin-value:lib-value
builtin-ex:plain
app-by-parent:app
child-by-parent:child
wrapped:wrapped
```
- `exc_t2_project_same_name`：
```text
a:from-a
b:from-b
```

## 3. 负例 fixtures（候选前端 `--sema` 实测诊断 code 摘要；均 exit 4，不写 `.jbc`）

| fixture | 触发 | 诊断 code（源码顺序，供自查） |
|---|---|---|
| `exc_t2_neg_syntax_bare_except.jde` | `except:` | parse `ExpectedType` |
| `exc_t2_neg_syntax_single_line.jde` | `try: pass` / `except E: pass` 单行 suite | parse `ExpectedBlock` ×2 |
| `exc_t2_neg_syntax_clauses.jde` | try 无 except/finally；else 无 except；错误后继续解析 `after_recovery` | parse `ExpectedToken`, `UnexpectedToken`, `ExpectedToken` |
| `exc_t2_neg_syntax_raise.jde` | raise 尾随 token；`from` 缺表达式；之后仍解析 | parse `UnexpectedToken`, `ExpectedExpression` |
| `exc_t2_neg_raise_operand.jde` | raise int/String/any/nullable Exception/BaseException/普通类实例/类名值 | L1 `InvalidRaiseOperand` ×6，`TypeNameValue` ×1 |
| `exc_t2_neg_raise_cause.jde` | cause=int/BaseException/类名值；`raise null`；`raise None` | L1 `TypeMismatch` ×2，`TypeNameValue`，`NullLiteralNotAllowed`，`UndefinedName` |
| `exc_t2_neg_bare_raise.jde` | 顶层函数、类方法、handler 之后的裸 raise | L1 `BareRaiseOutsideHandler` ×3 |
| `exc_t2_neg_except_type.jde` | except int/String/普通类/nullable 异常类 | L1 `InvalidExceptType` ×4 |
| `exc_t2_neg_message_readonly.jde` | `e.message =` 与 `e.message +=` | L1 `InvalidAssignmentTarget` ×2 |
| `exc_t2_neg_ctor_args.jde` | `.new(1)`；`.new("a","b")`；`out`；`*xs` | L1 `CallArgumentType`，L1 `CallArgumentCount`，L2 `InvalidOutArgument`，L2 `InvalidSpreadArgument` |
| `exc_t2_neg_message_member.jde` | 异常类声明 `message` 字段/方法 | L1 `DuplicateMember` ×2（每次仅一条，无二次 override DuplicateMember） |
| `exc_t2_neg_user_shape.jde` | 额外字段/方法、坏 `_init` 体、多语句 `_init`、非 void `_init`、缺 super、static 成员 | `InvalidConstructor`，`UnsupportedExceptionClass` ×8，`MissingSuperInit` ×2 |
| `exc_t2_neg_catch_scope.jde` | 绑定重赋错型、块后使用、`as _`、同作用域 `var e` | `TypeMismatch`,`UndefinedName`,`ReservedName`,`DuplicateName` |
| `exc_t2_neg_reserved_class.jde` | `class ValueError` / `class TypeError` | `ReservedName` ×2 |
| `exc_t2_neg_exception_members.jde` | 异常反向赋值/错误类型/静态类型不符；`e.code` | `TypeMismatch` ×3，`UnknownMember` |
| `exc_t2_neg_flow_da.jde` | try-only 赋值、handler 看不到 try 赋值、else 分支、finally 入口 join | L1 `UnassignedLocal` ×4 |
| `exc_t2_neg_flow_narrow.jde` | try 内赋值清除 handler 入口收窄；MissingReturn；不可达 else 仍诊断 | L2 `InvalidOperator`，L1 `MissingReturn`，L2 `InvalidOperator` |
| `exc_t2_neg_nullable_base_cause.jde`（t8/F-1） | `var b: BaseException?` 作为 cause | L1 `TypeMismatch: raise cause must be an Exception or null`（BaseException? 仍拒绝） |

`reject_ok` 探针（oracle 接受而 native v1 明确拒绝）覆盖在 docs probes 中；本前端对
`ue_oracle_extra_field_method` / `ue_oracle_custom_init_body` / `ue_oracle_init_raises` /
`ue_oracle_static_member` / `ue_oracle_generic` 均以 `UnsupportedExceptionClass` 拒绝（见 §4）。

## 4. 验证记录（t2 交付时实测；2026-12-22；t8 repair r2 追记见 §7）

环境：`runtime-native\out\build\x64-Release\{jadeer,jadeer-vm,jadeer-jbc}.exe`；旧种子默认
`build/selfhost/stage1.jbc`（761,509 B，SHA-256 `742a8c21…0985f`，未改动）。

可重跑的前端自测（候选镜像路径用 `%TEMP%\ex-candidate.jbc` 或 `--stage1`/`EXC_T2_STAGE1` 指定）：
```powershell
python compiler\fixtures\exc_t2_run_frontend_tests.py
python compiler\fixtures\exc_t2_run_frontend_tests.py --probes
# 本次实测：fixtures: 26 passed, 0 failed (positive=8, negative=18)
#           probes (frontend only, match+reject_ok): 196 passed, 0 failed; L1 compared=37
#           RESULT: PASS
```

1. **bootstrap-safe（旧种子编译新源码）**：清空 `JADEER_STAGE1` 后
   `jadeer build compiler\src\main.jde --sema-root compiler\src -o %TEMP%\ex-candidate.jbc --diagnostics-json %TEMP%\ex-candidate.json`
   → exit 0，`ok=true` / 0 diagnostics；耗时约 24.5 s。
   候选镜像 `ex-candidate.jbc`：**814,482 B**，SHA-256
   `664842A418998B7BE6A405DD2897AE12AD90F9118E8DEECA204D62FC7D8ED4AA`；`jadeer-jbc validate` → `valid`，exit 0。
   （compiler/src 新代码不含 try/except/finally/raise 语法；旧种子能编译即为 bootstrap-safe 证据。）
2. **契约 Verify 命令**：
   - `runtime\target\release\jadeer.exe check compiler\src` → exit 0（oracle 语义检查通过）。
   - `runtime\target\release\jadeer.exe run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde --emit-jbc C:\temp\jadeer_exc_frontend_smoke.jbc`
     → exit 0；输出 `SEMA: diagnostics 0` / `JBC: wrote ... bytes 6786`；`jadeer-jbc validate` exit 0。
3. **全部 match 探针（191）前端对拍**：用候选 `jadeer-vm ex-candidate.jbc -- <case> --sema-root <tmp> --sema`
   （正例）与 `--emit-jbc <tmp>/out.jbc --diagnostics-json <tmp>/diag.json`（负例/拒绝）运行
   `docs/probes/exceptions/cases.json` 的 191 条 `native=match`：
   **191 passed / 0 failed**。L1 诊断（code/message/startLine/startColumn/endColumn，按 compare_native
   的 L1 规则）37 条全部逐字段对齐；正例 `SEMA: diagnostics 0`；负例均被拒绝且 `out.jbc` 未写出。
   另：`native=reject_ok` 5 条全部被拒绝且含 `UnsupportedExceptionClass`（5/5）。
4. **原生 CLI 负例通道**：`JADEER_STAGE1=%TEMP%\ex-candidate.jbc jadeer.exe check <case> [--sema-root <tmp>] --json`
   覆盖 78 条 oracle 编译失败 + 5 条 reject_ok = **83/83 通过**：exit 4、`ok=false`、
   L1 37 条诊断（phase=sema）对齐；不写 `.jbc`。
5. **新增 fixtures**：6 个单文件正例 `--sema` 均 `diagnostics 0`、`--hir` 正常输出新节点且
   `uses_exceptions=true`；`exc_t2_project` 的 `--sema --sema-root` 为 `diagnostics 0`、`--hir` 无诊断；
   18 个负例按 §3 拒绝；`--dump` / `--dump-view` 对 `TryStmt`/`ExceptHandler`/`RaiseStmt` 正常渲染。
6. **HIR/link 重定位检查**（临时 oracle 解释的 compiler 副本，加入只打印 linked HIR 的调试分支，
   不落仓库）：2 模块工程中 `main::MainError`（main 内 class index 1）经 link → 合并 index 4，
   `lib::LibError`（lib 内 index 2）保持合并 index 2，`HirClass.base_index` 同步改写；
   handler `ty_class_index` 与 `HirNewExceptionExpr.class_index` 均指向 `is_exception_class=true`
   的正确类；`uses_exceptions` 经 link 保留；`LINK: errors 0`。别名导入工程同样 0 错误。
   同名异常类工程 `exc_t2_project_same_name`：a 的 `NewException`/handler 本地 index 0 保持 merged 0，
   b 的本地 index 0 重定位为 merged 1，`ty_symbol_id` 分别为 `a::MyError`/`b::MyError`；
   oracle 运行输出 `a:from-a` / `b:from-b`。
7. **旧回归（旧种子 vs 候选，`JADEER_STAGE1` 切换）**：
   - `compiler/fixtures/*.jde` 本批开工前已存在的顶层 85 个旧 fixture（不含 `exc_t2_*`）：check 退出码与 stdout 逐条一致；其中 52 个旧正例
     `.jbc` 用旧种子与候选用同一 emitter 构建，**SHA-256 全部相同**（0 diffs）。
   - 项目旧 fixtures `containers_project` / `batch1_t2_project` / `batch1_t2_project_neg` /
     `batch1_t3_project` / `batch1_t4_project`：check 结果与 stdout 一致；四个旧正例项目 `.jbc`
     字节逐一相同（2695 / 893 / 1677 / 2385 B）。
   - `python tests\diagnostics_json\run_tests.py --mode vm --stage1 %TEMP%\ex-candidate.jbc` → 25/25；
     oracle 模式亦 25/25。
   - `scripts\test-jadeer-cli.ps1 -SkipSlow -Stage1 %TEMP%\ex-candidate.jbc` → ALL 844 assertions passed。
   - oracle 探针重放 `python docs\probes\exceptions\run_probes.py` → 210 run / 210 passed；
     `gen_cases.py --check` → 0 differ（oracle 未被修改）。
8. **额外交互对拍**：16 个自写的 try/finally/循环/收窄/DA 交互程序，oracle check 与候选 `--sema`
   接受/拒绝结论 16/16 一致（如 finally 内 break/return 覆盖、finally 内 return 带 DA、
   handler 内 continue/break 穿 finally、死代码 finally 诊断、try 内嵌套 try 的赋值集合传播等）。

## 5. t3 可依赖的 HIR 接口（契约 §6，已由本实现产出）

- `HirTryStmt{body, handlers, else_body?, finally_body?}`，`HirExceptHandler{ty_name, ty_class_index,
  ty_symbol_id, binding_index, body, span}`：内置异常 `ty_name∈19` + `ty_class_index=-1` + `ty_symbol_id=""`；
  用户异常类 `ty_name=""` + `ty_class_index`（项目 lowering 为声明模块 program.classes 下标，
  link 后为合并下标）+ `ty_symbol_id`（项目为 `<module>::<Name>`，单文件为裸类名，等同
  `HirClass.symbol_id`）。`binding_index` 为 `HirFunction.locals` 槽（无绑定 `-1`）。
- `HirRaiseStmt{value?, cause?}`：`value==null` 裸 raise；`cause!=null ⇒ value!=null`。
- `HirNewExceptionExpr{class_name, class_index, class_symbol_id, message?}`：内置异常用
  `class_name`（`class_index=-1`）；用户异常类用 `class_index/class_symbol_id`、`class_name=""`；
  `message==null` 表示 `.new()` 空消息；结果 `type_name` 为异常类型（项目规范名/内置名/单文件裸类名）。
- `HirExceptionMessageExpr{object}`：`.message` 读取，`type_name="String"`。
- `HirClass.is_exception_class=true` 的用户异常类：`fields=[]`、`methods=[]`、`total_fields=0`、
  `own_field_base=0`；`_init` 不进入 `program.functions`。`base_name` 为内置异常简单名或用户父类规范名，
  `base_index` 为父类本地/合并下标（父类为内置异常时 `-1`）。
- `HirProgram.uses_exceptions`：单文件 lowering 置位；项目 link 时为各模块 OR。
- `--hir` dump 含 `uses_exceptions=`、`is_exception_class=`、`Try(...)`/`Handler(...)`/`Raise`/
  `NewException(...)`/`ExceptionMessage(...)`，可用于 t3 自查。

## 6. 备注/已知限制（t2 范围内）

- `raise null` 报 `NullLiteralNotAllowed`；`raise None` 报 `UndefinedName`；`raise <类名>` /
  `raise ... from <类名>` 以 `TypeNameValue` 拒绝（oracle 对应 L2 级别，native 只要求拒绝）。
- 非异常值的 raise 操作数为 L1 `InvalidRaiseOperand`；可空异常/`any`/`BaseException` 根用户类同样拒绝。
- 与 oracle 一致的既有宽松项保留：重复/被宽 handler 遮蔽的 handler 不报顺序/不可达诊断；
  `raise` 不产生不可达专门诊断（只走普通死代码诊断）。
- 未接入 `emitter.jde`、native VM、`JO_CLEAR_PENDING`、Host builtins 36–38、异常表发射和
  assert 异常化（由 t3 负责）；因此正例的完整 `jadeer check/run` 需在 t3 后才会成功，当前
  旧 emitter 对异常类基类/新 HIR 节点报 emitter 错误属预期。

## 7. t8 repair r2 追记（2026-12-22，t5 F-1/F-2 处置）

- **F-1（high，已修）**：`is_assignable` 双可空分支改为“两侧去可空后递归 `is_assignable`”，
  `ValueError?` / `NotImplementedError?` / 用户异常类 `X?` 可作为 `raise ... from` 的 cause
  （`X? <: Exception?`），`BaseException?` 仍报 L1 `TypeMismatch`。`cases.json` 新增 2 条
  `match` 探针：`raise_from_nullable_subclass_cause`（run；未捕获
  `TypeError: outer (caused by ValueError: v)`）与 `diag_raise_from_nullable_base_exception`
  （check L1 `TypeMismatch`）。oracle 重放 210/210，`gen_cases.py --check` 0 differ。
- **F-2（medium，非阻塞，已缓解并登记 errata）**：`lookup_class_symbol` 的别名回退仅对异常类启用
  （`exception_root != ""`）；普通类别名同形程序恢复旧种子的拒绝行为（t5 的 `Thing` 复现由
  ok=true 变回 exit 4 `UnknownMember`）。异常类同名经别名导入的静态类型仍按简单类名混同
  （`H_same_name_alias_identity` 仍失败），运行期/link 身份正确（`H_same_name_alias_handler` PASS）；
  已在契约 §13 errata E-02 记录，留待后续批次与 batch1 一并对齐。E-01/E-03/E-04 同时记录计数更新、
  O-1 既有偏差与 parser 恢复改善。
- **Parser 恢复（可选，已做）**：`except E as <坏 token>` 报 `ExpectedIdentifier` 后消费坏 token
  直到 `:`/行界再解析 suite，减少模块级级联噪音；首错 code/message/span 不变。
- **t8 单 stage 候选**（旧种子 761,509 B `742a8c21…` 不变；用 t5 自建 Release 工具链构建）：
  `ex-candidate-t8.jbc` = **834,384 B**，SHA-256
  `6A41B47F196A2CA51B584DC3DF71705019985B489FCEDF8AB3F37C860230A5C9`，`jadeer-jbc validate` exit 0，
  `ok=true` / 0 diagnostics，构建 ~24.9 s。
- **t8 实测**：官方 `compare_native.py --native <fresh>\jadeer.exe --stage1 %TEMP%\ex-candidate-t8.jbc`
  → **191 cases, 191 passed, 0 failed**；新探针单跑 2/2 PASS；t2 自测脚本
  `exc_t2_run_frontend_tests.py --probes` → fixtures 26/26、probes 196/196（L1 compared=37）、PASS；
  t5 自写 probes：`t5_probes` 128/128 PASS（原 F-1 的 3 条失败全部转 PASS），`t5_probes2` 24/26 PASS
  （仅剩 `G_nested_function_like_defaults` 已知探针设计问题与 `H_same_name_alias_identity` F-2 errata 项）；
  旧回归（非 `exc_*` 顶层 89 fixtures、52 旧正例 `.jbc`、4 旧项目正例字节）0 diffs；
  `diagnostics_json` vm 25/25（oracle 25/25）；统一 CLI 套件 844 assertions passed。
