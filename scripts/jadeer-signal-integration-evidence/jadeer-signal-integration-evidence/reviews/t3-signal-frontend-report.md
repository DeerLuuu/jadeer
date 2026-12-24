# t3 实现报告 — signal 前端/类型检查/HIR/emitter（signal-dev，attempt 23d6ff2b）

日期：2026-12-25。范围：`compiler/src/**` + `compiler/fixtures/signal_*`（未越界）。
契约：`docs/JADEER_SIGNAL_CONTRACT.md`（t2 冻结版）。

## 1. 落盘内容（git status：仅 9 个 compiler/src 修改 + 新增 signal_* fixtures）

| 文件 | 变更 |
|---|---|
| `compiler/src/ast/ast.jde` | 新增 `SignalDecl`/`SignalMember`/`InterfaceSignalMember`；`CallExpr` 新增 Sema 标注字段 `signal_op`/`signal_name`/`signal_receiver_self`/`signal_param_types`（旧程序恒空串，不进 dump 旧文本） |
| `compiler/src/parser/parser.jde` | `parse_member` 增加 `signal` 成员分支（static/async → UnexpectedToken）；interface 成员允许 `signal`（从显式拒绝列表移除）→ `InterfaceSignalMember`；新增 `parse_signal_decl`（复用 `parse_param`；`->` 返回类型/函数体 → 解析错误；`_init` 名解析期拒绝）。顶层/函数体内的 `signal` 走既有 `ExpectedDeclaration`/`ExpectedExpression` 族（SIG-N01） |
| `compiler/src/sema/sema.jde` | `SymbolKind.Signal`、`TypeKind.Signal`（内部标记类型）、`SignalOpContext`；`prepare_classes`/`resolve_trait_members`/interface 分支登记 signal 符号（Function 视图签名，全普通形参、返回 void；`owner_class` 支持泛型替换）；`validate_signal_params`（InvalidParameterList/MissingType/保留名/重复名/void 形参）；`trait_member_compatible` 同名同参 signal 兼容；`merge_class_traits` trait signal vs 继承 signal 冲突；`check_interface_satisfaction` signal 要求（InterfaceNotSatisfied @ 类名 / InterfaceImplementationMismatch @ 实现 signal 名，抽象类延迟）；`member_is_instance` signal=true；`check_member` signal 成员 → 标记类型（`signal_chain_depth` 消费协议 + 包装层 InvalidSignalUse 值位置拒绝）、`r.sig.<op>` 分派（`check_signal_member_op`→`pending_signal_op`）、`C.sig` → InstanceMemberViaClass、any 接收者 `a.<名>.<四op>(...)` → UnknownMember（§3.3）；`check_expr_expected_inner` 裸名 signal → 标记（隐式 self）或 InvalidSignalUse；`check_call` 消费 pending → `check_signal_op_call`（emit 全位置 n 实参 CallArgumentCount/CallArgumentType；connect/disconnect/is_connected 单 handler：Callable 检查 CallArgumentType/NullableAccess；静态引用（类型 kind==Function）签名逐位结构相等+全普通+返回 void → SignalHandlerMismatch @ handler 实参 span；关键字/`*`/`**`/out 按既有码）；CallExpr 标注（op/名/self/替换后参数类型文本）供 Lower 使用 |
| `compiler/src/hir/hir.jde` | 新增 `HirSignalOpExpr { op, receiver, signal_name, args, unsupported_args }`（type_name = void/bool） |
| `compiler/src/hir/lower.jde` | `lower_call` 顶部 signal 分支 → `HirSignalOpExpr`（接收者只求值一次/隐式 self；emit 实参按 `signal_param_types` 期望类型；handler 按 Callable 期望类型；`program.uses_exceptions = true`） |
| `compiler/src/hir/dump.jde` | `SignalOp(op=…, signal=…, type=…)` dump（SIG-A08） |
| `compiler/src/bytecode/emitter.jde` | `host_builtin_arity` 末尾追加 `signal.connect`/`signal.disconnect`/`signal.is_connected`(3) 与 `signal.snapshot`(2)（§8.3，id 97..100 按名绑定；旧 96 名返回不变）；`emit_signal_op`（§5.4 模板）：emit = receiver→args 自左向右→`signal.snapshot` HOST_BUILTIN+CALL 2→JO_LEN→循环{ARRAY_GET；JO_IS_CALLABLE 守卫→TypeError；JO_CALLABLE_ARITY==n 检查（missing/too many TypeError）→JO_CALL n→JO_POP}；connect/disconnect/is_connected = IS_CALLABLE 守卫→HOST_BUILTIN(97/98/99)+CALL 3。全部临时值经 `alloc_temp_local` 帧槽（GC 根）；**不新增 opcode/JTag/JObjKind/.jbc tag** |
| `compiler/src/ast/dump.jde` / `view.jde` | `SignalMember`/`InterfaceSignalMember`/Param dump/view（SIG-A08） |

fixtures：`signal_a01..a05`（单文件正例）、`signal_a06_project`（lib.jde+main.jde 跨模块 class/trait/interface signal）、`signal_h_handlers`（handler 种类/相等/断开/不透明 Callable）、`signal_p_semantics`（求值顺序/快照/重入/递归/异常中止与保留/同 handler 多条目 disconnect）、`signal_n01..n24(+b/c)`（负例，每文件精确 code+line）、`signal_run_tests.py`（门禁脚本）。

## 2. 关键设计（实现报告冻结）

- 诊断 message（新码，冻结于本实现）：
  - `SignalHandlerMismatch`: `signal handler signature does not match the signal's parameters`
  - `InvalidSignalUse`: `signal '<名>' cannot be used as a value`
  - 新情形复用码文案：`signal emit expects N positional argument(s), found M`、`signal <op> expects exactly 1 positional argument (the handler), found M`、`argument i has type X but the signal parameter expects Y`、`argument 1 has type X but the signal handler expects Callable`、`nullable callable must be narrowed before it can be used as a signal handler`、`signal '<名>' has no member '<op>'`、`instance signal '<名>' cannot be accessed through the class name`、`trait signal '<名>' conflicts with an inherited signal`、`trait member '<名>' is provided by two different traits`、`class '<类>' does not satisfy an interface signal requirement`、`signal '<名>' has incompatible parameters for interface '<接口>'`、`unknown member '<名>' on a value of type any`、`invalid parameter list: signal parameters must be plain required positional parameters without defaults, 'out', '*args' or '**kwargs'`、`signal parameters require an explicit type`。
- signal 不是类型/值：signal 名作类型自然落 `UnknownType`（signal 符号不在 top_scope）；值位置由标记类型 + `signal_chain_depth` 协议统一拒绝。
- 静态 handler 判定 = handler 表达式静态类型 kind == Function（函数/方法引用；lambda/变量/调用结果为 Callable 不做静态签名检查，运行期只查个数 → closures D-03/SD-02）。
- interface 满足性：同名且**是 signal** 且替换后参数逐位结构相等；非 signal 同名成员按“缺失”处理（InterfaceNotSatisfied @ 类名）。
- bootstrap-safe：`compiler/src` 未使用 signal 语法（旧 seed 编译通过即证）；新代码全部为既有语言子集。

## 3. 验证证据（命令与结果）

| # | 命令 | 结果 |
|---|---|---|
| V1 | `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | exit 0（ninja: no work to do） |
| V2 | `runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | `jadeer: check ok` / exit 0（**旧 seed（已跟踪 stage1）编译新源** = SIG-B03/SIG-C07） |
| V3 | 单 stage 候选：`jadeer-vm build\selfhost\stage1.jbc --entry main --max-* unlimited -- compiler\src\main.jde --emit-jbc <cand> --sema-root compiler\src` | 两次独立构建**同为** 1,377,799 B / SHA256 `941F2CA52CEDE047A57796B387C55F39FD547E461DAC8B69537EC9A7BF010BA4`；`jadeer-jbc validate` exit 0（SIG-B01；t4 若不改 compiler/src 必须复现同值） |
| V4 | `python compiler\fixtures\signal_run_tests.py <jadeer-vm> <cand>` | **36/36 PASS**（正例 sema 0 + .jbc 落盘；项目正例 diagnostics 0；负例 code+line 全部命中；n01 解析错误不落 .jbc） |
| V5 | 旧 fixtures 全量字节回归（899 项；t1 基线候选 `D865…20C2` vs t3 候选，比较 rc/.jbc SHA256/size/stdout） | **0 differences**（36 new-in-B = 本批 signal fixtures）。SIG-C03/C04：旧源码输出 `.jbc` 逐字节不变、诊断/CLI 输出逐字不变 |
| V6 | `ctest --test-dir runtime-native\out\build\x64-Release -C Release` | 37/37 Passed（SIG-C08 基线不变） |
| V7 | Rust oracle 差分：`runtime\target\release\jadeer.exe run compiler\src -- <fixture> --hir/--emit-jbc`（oracle 解释器执行新 compiler/src） | 正例 8/8 `SEMA: diagnostics 0` + HIR lowering 成功；负例 code+line 与 native 一致（SignalHandlerMismatch/InvalidSignalUse/TraitMemberConflict/InterfaceNotSatisfied/InterfaceImplementationMismatch 等全部对齐） |
| V8 | 前向兼容：`jadeer-vm <signal 镜像>` | exit 3 `missing builtin`（旧 96 行 runtime 加载 signal 镜像按既有通道失败，SIG-C05 预期；t4 落地 97..100 后可 run） |
| V9 | AST/HIR dump：`--dump` / `--hir` | `SignalMember(name=…)`/`SignalOp(op=…, signal=…, type=…)` 可表示不崩溃；旧 fixture `--dump` 不变 |
| V10 | `git status --porcelain` / `git diff --check` | 仅 in-scope 文件（9 个 compiler/src M + signal_* fixtures 新增）；diff --check exit 0；`build/selfhost/**`、`fixpoint.txt`、`runtime-native/**`、`docs/**`、`runtime/crates/**`、`benchmark/**` 未动（SIG-C09） |

证据文件（`%TEMP%\jadeer-t3\`）：`base-compiler.jbc`（基线候选 D865…20C2）、`cand-t3-final.jbc`（t3 候选 941F…0BA4）、`base-fixtures/`+`cand-fixtures/`（results.json 全量）、`compat-report.txt`（0 differences）、`signal_t3_compat.py`（收集/比较脚本）。

## 4. 已知边界（供 t4/t5/t6 注意）

- 运行期执行（SIG-P/GC/stress 全矩阵）待 t4 的 host builtin 97..100 + GC 追踪落地后由 t5 全量验证；t3 的正例已保证 Sema/HIR/emitter 面通过并产出引用 `signal.*` 的 v2 镜像。
- emit 的 snapshot/守卫/CALL 序列按 §5.4 冻结模板发射；t4 实现同名 builtin 时语义必须对齐 §5.1–5.3（按内容比较信号名、追加序、首匹配移除、any 匹配、无副作用防御错误）。
- `a.<名>.<四op>(...)`（any 接收者三段链）按 §3.3 以 `UnknownMember` 拒绝；`a.<名>` 读、`a.<名>.<其它名>(...)` 保持既有 any 动态行为不变（旧 fixtures 0 回归佐证）。
- n14 的 out 形参 handler（`SignalHandlerMismatch` 含 out）与 n15 的类型吸收路径与 oracle 行为一致（V7）。
