# Jadeer native async/await + 单线程事件循环 — t6 最终代码审核报告（2026-12-26）

- 任务：t6「最终代码审核：async/await 与单线程事件循环」（Kind=review；reviewed task=t4）。
- 审核者：reviewer（独立于 t2/t3/t4/t8 实现者）；attempt `470ce054-8b38-419a-8f89-839d930657d5`。
- 依据：`docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md` §0–§12（含本次在文末追加的
  `## 附录 E — Errata（append-only）`）以及既有 RN-E / RN-F / RN-D / VM-0 / RN-I-A / RN-I-B /
  AUTO_GC / HOST_BUILTINS / VM_RUNNER / CLI_DIAGNOSTICS 契约。
- 审核对象：t2/t8 编译器（ast/parser/sema/hir/lower/link/emitter）、t3 运行时
  （task.c / vm.c / gc.c / host_builtins.c / runtime_internal.h / jadeer_rt.h）、t4
  CLI/示例/文档（vm_runner.c、examples/async_*.jde、语言指南 §21、README async 节）、
  t5 独立验证资产；t1 契约。
- 本报告镜像：`runtime-native/ASYNC_EVENT_LOOP_FINAL_REVIEW_2026-12-26.md`（契约 §11.4 指定
  的 t6 产物路径；与 `docs/` 版内容相同）。

## 0. 结论

**verdict = PASS。**

- 未发现阻塞性实现缺陷；t2/t3/t8 的实现与 t4 的交付满足 t1 契约与用户范围。
- 契约文字/外观问题 2 条，均按 `## 附录 E — Errata（append-only）` 登记，**不要求修改实现**：
  - **E-1（O-1）** E-ASY-10 的 "exit 1 / semantic[Code] + 源行 + caret" 措辞与既有
    `JADEER_CLI_DIAGNOSTICS_CONTRACT` 冲突 → 以既有 CLI 诊断契约为准（`jadeer check`
    exit 4、`path:line:col: error[sema:Code]: msg` + 摘要、无 caret；`--json` 有结构化
    span）。实现不改，t5 的 E-ASY-10 PASS（功能面）维持。
  - **E-2** §12.2 #2 "行号正确" 依 §3.8.2 "行号/行表沿用当前表达式机制" 解释为
    **有行表处正确、无行表显示 `:0`**（既有 emitter 行表策略，同步/协程一致）；不要求
    为 v1 改 emitter 行表触发条件。
- 一项低严重度**文档一致性** nit（不阻塞；建议 t7 顺手清理）：语言指南/README 中若干
  "历史注记" 仍残留 "native 目前无 await/async 语法" 或 RN-F 旧 sizeof 文字；权威的
  顶部 async 更新、§21 与 README async 节均正确（见 §3.3）。
- 本审核**未修改任何生产源码或测试**；只新增本报告/镜像并在契约文末追加 Appendix E。

## 1. 本轮 fresh 复验（全部在本审核内实跑）

环境：Windows x64 Release（`JADEER_GC_REUSE=ON`），仓库根 `S:\jadeer`，2026-12-26。
cmake/ctest 不在 PATH；ctest 用 VS 安装路径下的 `...\CMake\bin\ctest.exe`。

| # | 命令 | 结果 | 证据 |
|---|---|---|---|
| V1 | `ctest --test-dir build -C Release --output-on-failure` | **exit 0；48/48 passed**（250.98 s）；`test_async_event_loop` 0.06 s、`test_async_cli_e2e` 2.70 s 均 Passed | `build/t6-ctest.log` |
| V2 | `python compiler\fixtures\async_t1_tests\run_async_tests.py` | **exit 0；PASS (25 checks)** | `build/t6-async-gate.log` |
| V3 | 同上 `--baseline-stage1 build/async-t2-stage0.jbc` | **exit 0；PASS (34 checks)**（9 个旧同步 fixture 的 `.jbc` 与基线**逐字节相同**） | `build/t6-async-gate-baseline.log` |
| V4 | `build\Release\test_async_event_loop.exe` | **exit 0**；`all async event loop runtime tests passed` | `build/t6-runtime-test.log` |
| V5 | `powershell -ExecutionPolicy Bypass -File scripts\t5-async-independent-verify.ps1 -WorkDir build\t6-verify` | **exit 0**；独立 C harness **739 checks passed**；独立 Python runner **PASS (288 checks)**（含 T5-G-03 stress `leaked=0`、T5-OLD `same=True`、T5-E2E/ENTRY/NOB/CHECK/SHAPE 全 PASS） | `build/t6-independent-wrapper.log`、`build/t6-verify/t5-independent.log` |
| V6 | `jadeer run examples/async_hello.jde`；`... async_event_loop.jde` | 均 **rc 0**、stderr 空；输出 `hello jadeer` / `A1 B1 T1 M T2 B2 A2`（逐行） | `build/t6-ex-hello.log`、`build/t6-ex-loop.log` |
| V7 | `Get-FileHash build/selfhost/stage{1,2,3}.jbc`；`jadeer-jbc validate stage1.jbc` | 三份 **SHA-256 `6FE0EF68…DED0304`**、各 1,398,364 B；validate **exit 0**（`valid`）；`fixpoint.txt` 仍 `fixed_point: TRUE` | 终端输出；`build/selfhost/fixpoint.txt` |
| V8 | 逐个 `jadeer run compiler\fixtures\async_t1_tests\pos_*.jde`（9 个正例） | **9/9 rc 0**、stderr 空（含 imports/aliases、async contracts、generic coroutine、await expressions、bytecode/spawn shape 等；结果见 §4） | 终端输出 |
| V9 | 跨模块 `project_async`：`jadeer build main.jde --sema-root …\project_async -o build\t6-probes\project_async.jbc`；`jadeer-vm ...jbc` | build rc 0；VM **rc 0**、stdout `42 11`、stderr 空（跨模块协程 + 跨模块 async interface 运行期） | 终端输出 |
| V10 | t5 fresh 自举证据核对：`build/t5-selfhost/fixpoint.txt` / `stage1.jbc` | 存在；`stage1` = `6fe0ef68…0304`、1,398,364 B；与现 `build/selfhost` 一致（t5 重放；本审核未重跑 bootstrap，由 t7 做最终重放） | `build/t5-selfhost/fixpoint.txt` |

> V1 是完整 48 项测试套件；V5 是 t5 独立资产在 `-WorkDir build\t6-verify` 上的 fresh 重跑
> （C harness 重新编译；Python runner 新建 `pyrun` 工作目录）。V8 说明 gate 的 9 个正例
> 不仅能过 `jadeer check`，也能被新编译器产出并被新事件循环正确执行。

## 2. 逐面审核（代码 + 证据）

### 2.1 语法 / parser（C-ASY 语法面）

- `parser.jde:1538 parse_await`：`await` 在一元运算符之后、postfix 之前；递归调用自身
  （`await await t`）；`parse_unary` 的非一元分支改走 `parse_await()`。优先级与契约 §2.3
  一致（`-await x` 合法、`await -x` 需括号、`(await x) ** 2`、`(await x)+1`）；
  `AwaitExpr.span = await token 起点 merge 操作数终点`。
- `parser.jde:144 parse_import_path`：仅当路径首段为 `std` 且为第 2 段时接受 `Async` 关键字；
  其它位置保持既有严格路径解析。`import std.async` 仍被 sema 按 StdNamespace 拒绝
  （gate `neg_import_module`），`from std.async import ...`/`as` 别名可用（gate
  `pos_imports_and_aliases`，且 V8 运行期输出 `42`）。
- 接口 `async func` 仅当 `async` 紧跟 `func` 时解析；模块/类/trait 的 `async` 修饰符记录
  `async_span` 供诊断。`_init`/lambda/初始化器等的非法位置由 sema 报
  `InvalidAwaitPlacement`（gate 精确 (code,line) 多重集，含 `NotConstantExpression`/
  `TypeMismatch` 级联）。
- 复核：本审核另证 lambda-inside-coroutine 仅报一条 `InvalidAwaitPlacement`（§4 探针 P6）。

### 2.2 sema / 类型（C-ASY-02..12）

- `SemaType.is_coroutine`（sema.jde:96）并已接入 `subst_type`（:948）与 `clone_type`
  （:1710）；`import` 克隆与 trait 成员复制是共享 `SemaType` 对象（`clone_import_symbol`、
  `copy_trait_member_symbol` 均 `s.type = src.type`），跨模块/trait 协程性不丢
  （`project_async` 运行期 V9、t5 的 `t5_dispatch_coroutines`）。
- **协程发现 prepass 完整性**：实读 `async_expr_has_await` / `async_stmt_has_await` 的节点
  覆盖，与 `compiler/src/ast/ast.jde` 的全部 Expr/Stmt 派生类逐一核对：表达式覆盖
  Unary/Binary/Conditional/Is/As/Call(含实参)/Member/TypeApply/Index/Array/Tuple/Brace；
  语句覆盖 Var/Const/Assign/AugAssign/Expr/If/While/For/Return/Try/Raise/Match/With；
  `LambdaExpr` 被有意截断（不触发外层协程）；无遗漏的可含 AwaitExpr 的子节点
  （StringLiteral 无插值子表达式）。
- `apply_coroutine_signature`（sema.jde:2856）在 4 个声明收集点调用：模块函数（:3978）、
  trait 方法（:4381）、类方法（:5644，含 static/abstract）、interface 方法（:5748），
  都先于函数体分析（`analyze()`：predeclare → prepare_traits/classes →
  `analyze_all_defaults` → `analyze_decls`）；`_init` 永不协程；`async` 合法性只允许
  abstract class 无体实例方法 / interface 无体方法；同步类无体 `async` 也会另报既有
  `AbstractMethodNotAllowed`（gate 期望如此）。
- 静默调用类型：`check_call` 的 `callee_t.kind==Function` 单一出口（:6933-6944）与
  `check_super_call`（:6858-6864）在 `is_coroutine` 时包成 `Task[R]`（void 也是
  `Task[void]`）。`Callable` 动态调用仍是 `any`（不走该分支）。显式泛型实参经
  `apply_explicit_type_args → subst_type` 保留协程性；`member_type_for_receiver` 也走
  `subst_type` 或共享对象。`any → Task[T]` 被显式拒绝（:1984）；
  `Task[Child] → Task[Parent]` 仍按既有 Task 不变规则拒绝（V8 的
  `pos_std_async_types` 等编译正例/负例）。
- `check_await_expr`（:6192）：先检查操作数（signal 链上下文隔离，避免误报
  InvalidSignalUse）；`placement_ok = in_function_body && !in_init_body &&
  !lambda_stack_active()`，非法位置只报 `InvalidAwaitPlacement` 并返回 Error（不成为协程）；
  可空 Task → 既有 `NullableAccess`；非 Task/any/void → `InvalidAwaitTarget` @ operand；
  结果类型 = element。`in_function_body/in_init_body` 在 `analyze_function` 入口/出口
  保存恢复（:11058-11235）；默认参数由 `analyze_all_defaults` 在函数体上下文之外检查
  （context 为 false）。实读确认无路径把它们泄漏为 true。
- `TaskDiscarded` 在 `check_stmt` 的 ExprStmt 分支（:10656-10658）：任何静态 `Task[...]`
  表达式语句一条；`await f();`（结果 void/T）与 `spawn`（void）不报。
- 协程形参：`validate_coroutine_params`（:2876）每函数一条 `CoroutineOutParameter`
  （第一个 out）与逐形参 `CoroutineVariadicUnsupported`；`is_coroutine` 为 true 的抽象/
  接口声明同样检查（gate `neg_coroutine_out` 第 12 行）。
- 覆写/接口一致性：新增检查覆盖 trait 冲突（:4427/:4656/:4687）、类继承/抽象实现
  （:4922）、显式接口实现（:5220）、接口满足（:5261），用 `add_generic_error` 去重，
  span 均取派生侧方法名（Symbol.span = 方法名）；诊断码字面量精确一致。
  **本审核另证显式接口实现**：反向（async 接口 → 同步显式实现）`jadeer check` rc 4，
  单一 `OverrideCoroutineMismatch` @ 方法名；正向（async 显式实现 + await）check/run
  均 rc 0、输出 `3`（§4 P10/P11）。
- `std.async` 合成签名（:3413-3440）与 `is_standard_signature_module`（:3441）：
  `spawn` 带 `own_type_param_names=["T"]`、参数 `Task<T>`、返回 void；`sleep(int)→Task[void]`；
  `yield_now()→Task[void]`；`rejects_out=true`。`spawn(t)` 缺类型实参→既有
  `TypeArgumentCount`；`any` 实参被 `any→Task` 新规则拒绝；关键字/spread/out 走既有拒绝。
- `async` 修饰符合法声明、`uses A` 未覆盖时协程性复制、trait 覆盖冲突等均在 gate 负例
  （13 个）与 V8 正例中实跑。未发现语义遗漏或级联错误。

### 2.3 HIR / lower / link（C-ASY-02/13）

- `HirAwaitExpr` / `HirAsyncSpawnExpr` 追加在 HIR 末尾；`HirFunction.is_coroutine` /
  `HirMethod.is_coroutine` 由 Sema/AST 写回复制（lower.jde:1596/2190/2235）；
  `link.jde:322` 的 `relink_expr` 覆盖两个新节点（child 重链），跨模块 HIR 不丢。
- lower：`AwaitExpr` → `HirAwaitExpr`（operand 为空走 HirErrorExpr 错误恢复）；
  `std.async` 的 `sleep/yield_now` → `HirHostBuiltinCallExpr`（builtin_name
  `async.sleep`/`async.yield_now`，type_name `Task[void]`）；`spawn` →
  `HirAsyncSpawnExpr` 并设 `program.uses_exceptions = true`；`collect_std_imports`
  允许名单加入 `std.async`；`TypeApplyExpr` 擦除递归覆盖 `AwaitExpr.operand`。
  别名/关键字/spread/out 的不支持形态只会在 sema 已报错时出现，lower 有对应
  unsupported/HirError 兜底。
- 旧程序不进入这些分支（无新节点/常量）。

### 2.4 emitter / 字节码（C-ASY-13/14）

- **wrapper/body 双函数**（`emit_coroutine_wrapper`，emitter.jde:1434；`emit_function`
  的 `as_body` 分支 :1292 起）：`coroutine_body_refs` 在 `function_refs` 之后为每个协程
  预留池下标（旧程序的池/字节不变）；wrapper 占用原可见槽位（模块函数表/类方法表/
  接口/static 记录/函数引用都指向 wrapper），body 以 `<name>$async` 合成名写入追加的
  池记录，不进按名表；emit 顺序 = 先全部可见函数（协程用 wrapper）→ 再协程 body。
- wrapper 结构：`LOAD_CONST <async.new_task>` → `LOAD_CONST <body fn>` →
  `LOAD_LOCAL 0..A-1` → `CALL A+1` → `RET`；flags=0（无行表/无异常表/无 super_target），
  `local_count = arity`；`async.new_task` 为 variadic（min arity 1）。方法 self 槽
  （`LOAD_LOCAL 0`）与 `HirMethod.arity` 一致；static 无 self。e2e/独立 reader 形状断言
  （wrapper 无 AWAIT；body 含 `JO_AWAIT 0` 且 `frame_flags` 有 MAY_SUSPEND）通过
  （V2/V3/V5）。
- **`main` 协程的初始化只发射一次**：`emit_function` 仅在 `as_body || !fn.is_coroutine`
  时把 `program.init_items` 前置到 main（wrapper 跳过、body 发射）。旧 main 不变。
  V8 的正例（含 init）与 V9 跨模块均正常。
- **await**：`emit_expr(HirAwaitExpr)` → `emit_expr(operand); emit_op(0x17, 0)`；不新增
  opcode/validator/JBC 格式；`JO_AWAIT`/`JO_YIELD` 检查原样。无 `JO_YIELD` 发射。
- **spawn**（t8 修复后）→ `LOAD_CONST async.try_start` → `emit_expr(arg)` →
  `JO_CALL 1` → `JO_JUMP_IF_TRUE ok` → `emit_throw_typeerror_literal(...)` → ok:
  `JO_LOAD_NULL`。实读 `JO_JUMP_IF_TRUE` 会弹出并用 `cond.tag == JV_BOOL` 检查（栈上不留
  bool）；成功/失败路径栈平衡；实参只求值一次；TypeError 可被 except 捕获（t5
  spawn_states / gc_churn 与 gate shape 断言）。旧 bug（arg 先于 callee）已无残留：
  V2/V3 的 shape 检查 + V5 独立 reader 的 `[try_start][LOAD_LOCAL][CALL 1][JUMP_IF_TRUE]`
  ——并已用 V8 `pos_spawn_shape` 运行期输出 `spawn-ok` 复核。
- **print(Task)**：`print_type_supported` 接受 `Task[...]`；`emit_print_arg` 走
  `print.render` host builtin（host_render_value 的 `JV_TASK` 分支输出 `<task>`；容器内
  递归同理）。t5 `t5_lazy_identity` 输出 `false true <task> [<task>, <task>]`。
- **旧程序字节不变**：本审核 V3 的 9 个旧同步 fixture `.jbc` 与 pre-async 基线
  **逐字节相同**；V1 全量 ctest 覆盖旧编译器/运行时回归。无新 opcode / JTag / JObjKind /
  JR_ERR（async 只追加 host builtin 与 JTask 字段）。
- 旧语义：`emit_is`/`emit_as` 对 `Task[...]` 维持既有显式 `InvalidTypeTest`（gate
  `neg_task_existing_rules`），未静默错编。

### 2.5 ABI / host builtins / 公开头（MIG-01/02）

- `runtime_internal.h`：`JTask.kind@176`、`timer_deadline@184`、`timer_seq@192` →
  sizeof 200；`JTaskKind`(0/1/2)、`JAsyncState`（now_ms、next_seq、3 数组、len/cap/root、
  loop_active、steps_left）尾部追加；`JState.async` 尾部追加。既有字段偏移/值不变
  （`test_suspend`/`test_platform`/independent `_Static_assert` 已迁移为 200/新 offset，
  并保留旧断言强度）。
- `jadeer_rt.h`：`JT_TIMED=7`（0..6 不变）、`j_async_run_main` 声明、`J_HOST_CAP_ASYNC=1<<13`；
  旧 `j_task_cancel/await/drive` 注释更新。无其它公开 API 增量。
- `host_builtins.c`：核心表 148→152（追加 149 `async.new_task` variadic min arity 1、
  150 `async.try_start`、151 `async.sleep`、152 `async.yield_now`），旧 148 行未改；
  thunk 表同步 152；`J_HOST_BUILTIN_COUNT=152`、`J_HOST_REGISTRY_SLOTS=161`。
  `host_render_value` 新增 `JV_TASK` → `<task>`。注册/计数断言迁移由 V1/V5 复核。
- `async.try_start` 的安全 tag/kind/state 检查不调用 `task_checked`（非任务返回 false，
  不 abort，不分配）；`async.new_task` 校验 `JV_BYTECODE_FN` 后调 `j_task_new`（不 start）；
  `async.sleep` 只接受语言 int，`delay` 夹到 `[0, INT64_MAX]`、deadline 饱和；
  `async.yield_now` 返回 PENDING immediate。V5 独立 C harness 对状态机/边界逐字段断言通过。

### 2.6 运行时任务模型、事件循环、timer、预算

- `task.c`：
  - helper 工厂（:108/:128）完整初始化所有字段（含 GC reuse 安全），timer 分配后先入
    root 栈再 `j_root_buffer`（base=`&s->async.timer_items`）/扩容/有序插入，再同步 root
    count；`deadline` 饱和、`seq=++next_seq`、`(deadline,seq)` 升序；(deadline 相同按创建序)。
  - `j_async_promote_timers`（:212）：逐个弹出队首（deadline≤now），`state=TIMED→READY`、
    `task_enqueue_ready` 入 FIFO 尾，root 临时保护；`j_async_remove_timer`（:189）按指针
    shift 三数组并同步 root；TIMED cancel 先 remove 后改状态，不会复活。
  - `j_task_drive`（:544）：helper（kind!=BYTECODE）不调 VM，零步 COMPLETED、
    result/exception=JV_NULL、error=JR_OK，再 `task_wake_waiters`；不推进 timer/时钟。
  - `j_task_cancel`（:468）：TIMED 分支扩展；PENDING/READY/WAITING 行为逐字保留。
  - `j_task_await`（:603）：终态优先交付；未终态每轮 promote → 再查终态 → FIFO 非空
    drive → 否则 timer 存在则 `now_ms = earliest` → 否则 DEADLOCK（不写 last_error）。
    与契约 §6.6 伪代码及 RN-F 无 timer 行为等价。
  - `j_async_run_main`（:684）：预检 `j_task_new` 失败原码返回、不写 out、不改 async；
    entry root + target root + captured root 三槽；`loop_active=true` 后
    `steps_left = max_steps==0 ? 10,000,000 : max_steps`；循环 T1 promote → WATCH 终态/
    adopt（仅一次，PENDING 才 start，否则自然等待）→ T2 drive（fifo 非空）→ 被驱动任务
    `FAILED(STEP_LIMIT)` 即整体 STEP_LIMIT（含 drain）→ T3 跳最早 deadline → T4：
    WATCH 写 `last_error={DEADLOCK, JV_NULL, 0, 0}` 并 `JR_ERR_DEADLOCK`，DRAIN 则 JR_OK。
    失败（FAILED/CANCELLED）不 drain；成功进入 drain（captured=target.result）；
    `finish` 复位 `loop_active=false`，仅 OK/UNCAUGHT 写 `*out`，还原 root 栈。
- `vm.c:1841-1846`：派发步数门后仅在 `loop_active` 时扣全程序预算（与每片预算同时扣，
  同一 `vm_error` 位置返回 STEP_LIMIT）；`j_task_drive` 不重置全局预算；`vm_begin/restore`
  仍每片重置片预算。与我逐行核对的契约 §6.5 意图一致。V5 的 R-ASY-20（三种无限循环
  `--max-steps` 200/500/300 均有限时间 exit 5 step-limit）实测通过。
- `j_task_start` 仍仅 PENDING；TIMED start 返回 BAD_STATE 零副作用（V5 R-ASY-02）；
  `j_task_await`/`j_async_run_main` 入口 `vm.running`/`loop_active` guard 保留（R-ASY-21）；
  `*out`/last_error 表逐行由 t3 的 `r22_out_table_and_precheck` 白盒覆盖（V4），本审核实读
  该 finish 分支无偏差。

### 2.7 await 恢复 / 异常 / finally / with（R-ASY-13/14/15）

- `JO_AWAIT` 本身无改动（vm.c:3065-3142，检查顺序、PENDING auto-start、COMPLETED 即时
  交付、FAILED-UNCAUGHT 重注入、FAILED 内部码 `vm_error` 不查表、CANCELLED、waiter 登记、
  环检测、快照）。跨 await 的 finally/return/except/with 沿用 RN-F 快照（t5 的
  `t5_await_finally_return`、`t5_await_chain`、`t5_await_repeat_failure`、
  `t5_uncaught_across_await` 通过；V1 的 `test_suspend` 等旧套件全过）。
- **本审核新增的独立探针**（P1–P13，见 §4）：`with` 跨 await 正常进入/退出与 finally 语义、
  `_exit(error)` 收到异常、except 内 await、A→B→C 多跳失败链与 await 重抛/捕获。全部
  符合契约。
- 内部错误（STEP_LIMIT 等）与 await 环 → 任务 FAILED 同码、不查异常表、finally 不执行；
  V5 的 deadlock fixture（`main$async:0`）与 t3 r14/r15 覆盖。

### 2.8 GC roots / 生命周期（G-ASY-01..08）

- `async.timer_items` 懒注册为**无条件** buffer root（owner==NULL），`timer_root_sync`
  在每次插入/弹出/cancel 后 `j_root_buffer_set(count=timer_len)`；base 始终
  `&s->async.timer_items`，realloc 后调用方通过字段再读，root 跟随（:156-177/:212-233）。
- 工厂在 `gc_alloc_object` 后立即把新 helper 句柄 root 栈保护；promote 把弹出句柄先 push
  root 再入 FIFO；`j_task_drive` 出队后把 task push root 整个 slice（既有）；事件循环的
  entry/target/captured 三 root 槽覆盖 drain 期。`gc_mark_roots` 对 owner==NULL 的 buffer
  root 无条件标记（gc.c:539-555），OBJ_TASK mark 对 fn/args 为 NULL 的 helper 安全
  （gc.c:444-468）；`j_rt_free` 释放 timer 三数组（gc.c:1415-1417）。
- V4 的 `test_async_event_loop`（r/g 子项全部 OK，含 `run_order_scenario(stress=true)`）
  与 V5 的 G-ASY-01 全程序 stress（`leaked=0`，输出与普通模式逐字节相同）、timer
  queue root/扩容 20 timers、churn、reuse 初始化、free-with-timers 等均通过。未发现
  UAF/root 缺漏或 count 失配。

### 2.9 CLI / exit / 示例 / 文档（E-ASY-01..12）

- `vm_runner.c:733`：唯一入口 `j_vm_run(...)` → `j_async_run_main(s, entry, NULL, 0,
  &result)`；启动顺序、arity 预检、limits、`--entry` 解析、`--no-builtins`、结果分派与
  诊断模板未动。`jadeer.c` 的 0/1/5 子进程映射未改（t4 未改 vm_runner 之外语义）。
- 实跑：examples（V6）、e2e 60 checks（V1 ctest 的 `test_async_cli_e2e`）、
  `--no-builtins` async 镜像 rc 3（t5 independent NOB）、`--entry` 协程 adopt（t5 ENTRY）、
  旧 sync 程序回归（ctest / 旧 fixture）均通过。O-1 的文字更正见 E-1；功能面已通过。
- 文档：语言指南 §21 为权威 native v1 小节（用法、虚拟时间、非目标、`from std.async`
  示例、退出码、跨 await 语义、§21.7 限制），顶部 async 更新注记指向契约；README 新增
  async 节并说明旧 "尚未实现" 已被取代。t7 可顺手清理 §3.3 列出的历史残句。

### 2.10 兼容性 / 迁移 / 自举（MIG / REG）

- §4.5 断言迁移：`sizeof(JTask)==200`、offset 176/184/192、`JT_TIMED==7`，旧字段 offset/
  `sizeof(JTaskSnapshot)==152`/`sizeof(JVm)==240` 等保持；独立白盒 65/65 + host-builtins
  4/4 + vm-runner 5/5 在 t5 fresh 重跑通过（V5/V1 与 t5 报告）。
- `J_HOST_BUILTIN_COUNT 152` / `J_HOST_REGISTRY_SLOTS 161` / cap 位；旧 148 行逐字未改
  （V5 的逐行断言）。
- 必须迁移的旧 runner 测试 2 条（await 非 Task bad-state→bad-tag；JO_YIELD→合法 yield）
  实读确属**入口改为任务执行**后的语义变化，符合契约 §9.2#4；直接 `j_vm_run` 宿主 API
  的旧行为（非 task owner → BAD_STATE）仍由旧 host API 测试覆盖（ctest 全过）。
- 自举：现固定点三份 hash 相同（V7）；t5 在独立目录 fresh 重放得同 hash（V10）；t7 做
  最终 fresh bootstrap/集成。
- 已知边界（接受）：异步 `main` 只 `await` 而无显式 raise 时 `main$async:0`（E-2）；
  `:0` 是既有行表外观，不是语义问题。已写入 §21.7、t4 报告 §6、t5 报告 §8.1。

## 3. Findings

### 3.1 阻塞性 / 需返工的 findings

**无。** 未发现违反 t1 契约 §1–§12 硬门禁的语义、字节码、GC、exit code、兼容性或自举缺陷。
因此 verdict=pass，无需 needs_revision。

### 3.2 已接受并登记的 erratum / 澄清（不要求修改实现）

1. **E-1（O-1，t5 提出）**：E-ASY-10 的 "exit 1 / semantic[Code] + 源行 + caret" 与既有
   `docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md` 冲突。**裁决**：以既有 CLI 契约为准
   （`jadeer check` exit 4；`path:line:col: error[sema:Code]: msg` + 摘要、无 caret；
   `--json` 结构化 span）；实现不改；t5 的 E-ASY-10 功能面 PASS 维持。复现：
   `jadeer check` 任意新码负例（如 t5 的 `t5_check_*` 或本审核的
   `build/t6-probes/p_explicit_iface_neg.jde`）→ rc 4、单一
   `...p_explicit_iface_neg.jde:8:12: error[sema:OverrideCoroutineMismatch]: ...`。
   已写入契约 `## 附录 E — E-1`。
2. **E-2（行表外观）**：§12.2 #2 "行号正确" 按 "沿用既有行表机制" 解释为**有行表处正确、
   无行表显示 `:0`**；实测含 `raise` 的 `main` 在 await 重抛处报 `main$async:9`
   （源行 9 正确），无行表则 `main$async:0`（t5 用例）。v1 接受，不改 emitter；已写入
   `## 附录 E — E-2`。复现：`build/t6-probes/p_linetable_org.jde`（stderr
   `Uncaught ValueError: x\n  at main$async:9\n`，rc 1）对比 t5 的
   `t5_uncaught_across_await.jde`（`at main$async:0`，rc 1）。
3. 上述两条均不改变实现要求或可观察序列；详见契约文末 Appendix E。

### 3.3 低严重度文档一致性 nit（非阻塞；建议 t7 清理，不改语义/代码）

- `docs/JADEER_LANGUAGE_GUIDE.md` 的历史注记残句仍与 async v1 事实相反：
  - :7 "native 目前无 `await`/`async` 语法"（2026-12-25 signal 历史注记）；
  - :20 "§21 async/await/Task/事件循环与 §25 注解/AI 仍未支持"；
  - :1776 signal 节 "native 目前无 `await`/`async` 语法"；
  - :1900 "仅同步：无 `async`/`await`/`Task`/…native 目前没有 `await`/`async` 语法"
    （signal 仅为同步仍正确；但最后一句已过时）。
  这些句均被文件顶部 **最新 2026-12-26 async 更新注记**与 §21（"本节按 native v1 编写"）
  取代；仅 "历史注记" 内的事实句过时。
- `runtime-native/README.md` :29-30 的 RN-F 旧段落仍写 `sizeof(JTask)==176` 等旧值（早于
  async 追加，也被同文 :44 的 async 节及 t3 迁移取代）；:44 起 async 节已写 200。可顺手
  加历史标注/指向 async 节。**不要求 t7 修改**；若改，仅文档文字。
- 以上不影响任何验收项/可复现命令；t5 验证报告 §8 已列 `:0` 限制。

## 4. 本审核独立对抗探针（`build/t6-probes/`，非交付）

除 V1–V10 外，我另行编写并运行了以下未在 t5 fixture 中逐字出现的用例（`jadeer run`，
Python subprocess 捕获 rc/stdout/stderr）：

| # | 探针 / 场景 | 期望（由契约推导） | 实测 |
|---|---|---|---|
| P1 | `p_fanout`：同一 `Task[int]` 先被并发的 A/B 等待、main 随后等待；完成后打印 | 按 waiter 登记序唤醒（main 先登记 → main 先恢复），三人得到同值 7；drain 中 A/B 打印 | rc 0；stdout `work-start\nwork-end\nmain 1\nA 7\nB 7\n`（登记序证实） |
| P2 | `p_adopt_timer`：sync `main() -> Task[void]` 返回 `sleep(1000000)` 句柄 | adopt 一次；TIMED 提升、虚拟时钟直跳 → rc 0，无真实等待 | rc 0，stdout 空，`jadeer run` 总耗时约 87 ms（含编译） |
| P3 | `p_adopt_fail`：sync main 返回的 Task 内 `await yield_now()` 后 `raise ValueError.new(...)` | adopt 任务 FAILED-UNCAUGHT → rc 1，Uncaught 块，不 drain | rc 1；stderr `Uncaught ValueError: adopt boom\n  at boom$async:5\n` |
| P4 | `p_sync_main_returns_task`：sync main 返回协程值 42 的 Task | adopt 一次；rc 0；无输出 | rc 0，stdout 空 |
| P5 | `p_big_sleep`：`sleep(10^29)` 与 `sleep(-10^29)` | bigint 夹到 INT64_MAX / 0；虚拟跳时，不挂起 | rc 0；stdout `huge-ok\nneg-ok\n`；约 88 ms |
| P6 | `p_lambda_in_coroutine`：协程体里的 lambda 内 `await` | 仅 `InvalidAwaitPlacement`（lambda 不成为协程；外层 main 仍是协程） | rc 4；唯一诊断 `InvalidAwaitPlacement` @ 6:9 |
| P7 | `p_with_await`：`with Ctx.new() as v: await yield_now(); return v+1`，`_exit` 打印是否带错 | enter → body → after-await → exit false → res 6 | rc 0；`enter\nbody 5\nafter-await 5\nexit false\nres 6\n` |
| P8 | `p_with_await_exc`：with 内 await 后 raise | `_exit(error)` 收到错、返回 false → except 捕获 | rc 0；`enter\nexit true\ncaught ValueError: x\n` |
| P9 | `p_chain_except`：`top → mid → leaf` 多跳 await 链，leaf 失败、mid finally、top except 内再 await | mid-finally → top-caught → top-after-yield → result 99 | rc 0；逐行一致 |
| P10 | `p_explicit_iface_neg`：interface `async func w`；类用同步 `func I.w` 显式实现 | `OverrideCoroutineMismatch` @ 派生方法名，仅一条 | rc 4；JSON 仅 `OverrideCoroutineMismatch` @ 8:12 |
| P11 | `p_explicit_iface_pos`：显式异步实现，经接口变量调用并 await | 编译 clean，运行输出 3 | check rc 0（0 diag）；run rc 0，stdout `3\n` |
| P12 | `p_linetable_org`：main 有 `raise`（因而有行表），await 目标失败的异常在 main await 点重抛 | 显示正确源行 9 | rc 1；`Uncaught ValueError: x\n  at main$async:9\n` |
| P13 | V9 跨模块项目：`lib_double` 协程 + 跨模块 async interface/实现 | 均经 wrapper，输出 `42 11` | build rc 0；VM rc 0，stdout `42 11\n` |

P1 的唤醒序经对照 RN-F "waiter 按登记序" 推导确认（main 在 t 尚为 READY 时先登记，
A/B 后登记）；非缺陷。P10/P11 覆盖了 gate 负例未直接列出的显式接口实现路径。
以上探针均不修改仓库测试/生产源码，仅作审核证据留在 `build/t6-probes/`（不属交付物）。

## 5. v1 非目标、允许跳过项与残余风险（接受）

1. **v1 非目标（契约 §1.2，接受）**：无线程/真并行/原子/多事件循环；无异步 IO/网络；
   `sleep` 是虚拟时间（`std.time.*` 仍真实时钟、不联动）；无 `await sig`/协程 signal
   handler；无 `CancelledError`/语言级取消/超时/任务组/gather；无 `Task` 方法或成员；
   无 `is/as Task[...]`；lambda 内不可 await；变参协程不可；协程 out 形参拒绝；
   `import std.async`/限定表达式不支持；无真实时间等待；无 Task 字段/反射/序列化。
2. **允许跳过（契约 §10.6 逐条）**：`docs-site/**` 与 LSP/VS Code 独立套件；Rust oracle
   全套 cargo 门禁；`benchmark/**` 性能基线；v1 非目标对应的测试（await sig、取消、
   超时、真实 sleep 时长、lambda await、变参协程等）；POSIX-host/Debug/ASan 等可选
   sanitizer 分支（本轮仅 Windows x64 Release）；无环境原因的其它可跳过长程 IO 测试
   （root ctest 48/48 全跑无此情形）；`--no-builtins` 全表穷尽组合（只跑契约代表例）。
   t5 验证报告 §6 已逐条列出，与本审核一致。
3. **残余风险 / 本审核未独立重跑项**：ASan/Debug/POSIX 未跑；`R-ASY-14/16/21/22` 与
   `G-ASY-03/04/06/08` 的部分白盒条件由 t3 的 `test_async_event_loop` 覆盖并已在 V4/V1
   重跑（非全部逐条独立重写）；fresh bootstrap 由 t5 在独立目录重放（V10），本审核仅
   复核 hash/validate 未重跑 3 阶段；t7 负责最终 `build/selfhost` fresh bootstrap/集成。
   t5 程序级 GC 强制用 `JADEER_GC_THRESHOLD=1`+`JADEER_GC_BYTES=1` 作补充，真正
   `j_gc_set_stress(true)` 全程序由 C harness V5（T5-G-03，`leaked=0`）覆盖。
4. **外观限制（接受，见 E-2）**：无行表函数错误位置 `:0`；协程 body 运行期位置显示
   合成名 `<name>$async`；异常消息中可能出现合成名；不反映虚拟时间；`std.time.*` 真实
   时钟。这些均不影响语义/退出码，已写入用户文档 §21.7、t4/t5 报告。

## 6. Verdict 与交接

- **verdict = PASS**（reviewer，t6，attempt
  `470ce054-8b38-419a-8f89-839d930657d5`）。无阻塞 findings；E-1/E-2 已作为 append-only
  erratum 登记，不要求实现修改。
- 交 t7：进行最终固定点 fresh bootstrap、最终复测、文档/示例集成与集成报告；可顺手清理
  §3.3 的文档残句（非阻塞）。本审核后的契约文末新增 Appendix E（仅追加，不改上
  文条款）；除此之外本审核未改任何 production/test 文件。
- 本审核的 fresh 证据：`build/t6-ctest.log`、`build/t6-async-gate.log`、
  `build/t6-async-gate-baseline.log`、`build/t6-runtime-test.log`、
  `build/t6-independent-wrapper.log`、`build/t6-verify/t5-independent.log`、
  `build/t6-ex-*.log`、`build/t6-probes/`（均非交付物；交付 = 本报告 + 镜像 + 契约 Appendix E）。

## 7. t6 changedPaths

| 路径 | 说明 |
|---|---|
| `docs/JADEER_ASYNC_EVENT_LOOP_FINAL_REVIEW_2026-12-26.md` | 新增：本 t6 最终审核报告 |
| `runtime-native/ASYNC_EVENT_LOOP_FINAL_REVIEW_2026-12-26.md` | 新增：本报告同内容镜像（契约 §11.4 指定的 t6 产物路径） |
| `docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md` | **仅文末 append-only** `## 附录 E — Errata`（E-1 O-1 验收文字更正 + E-2 行表外观澄清）；§0–§12 上文原样未改 |

- 未改任何 `runtime-native/src/**`、`runtime-native/include/**`、`runtime-native/tools/**`、
  `runtime-native/tests/**`、`compiler/src/**`、`compiler/fixtures/**`、`examples/**` 或既有
  测试；未改 `build/selfhost/**`。`runtime-native/` 根下的镜像与 t3/t4/t5 的镜像同样属于
  契约指定的报告路径（超出字面 inScope 前缀处已如实列出，与队长接受的先例一致）；
  `build/**` 下的 fresh 日志/探针是证据，不是交付源码。

*报告结束。*
