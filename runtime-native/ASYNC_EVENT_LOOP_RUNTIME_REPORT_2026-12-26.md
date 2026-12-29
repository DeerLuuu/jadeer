# Jadeer native async/await — t3 运行时交付报告（2026-12-26）

- 任务：t3「运行时：事件循环、await 挂起恢复、任务状态、timers 与 GC roots」
- 依据：`docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md`（§4–§7、§10.2/§10.3、§11.2）
  与 t2 的 wrapper/body 字节码（`docs/JADEER_ASYNC_EVENT_LOOP_COMPILER_T2_REPORT_2026-12-26.md`）
- 结论：**t3 范围 PASS**。运行时事件循环、helper timer/immediate 任务、虚拟时钟、adopt/drain、
  全局步数预算、GC roots 全部落地；定向测试与既有回归全过。
- 中间状态（属 t4，不在本任务范围）：`runtime-native/tools/vm_runner.c` 仍调用 `j_vm_run`，
  尚未接入 `j_async_run_main`；因此 `jadeer-vm`/`jadeer run` 的 async 端到端由 t4 接通。

## 1. changedPaths（本任务实际修改/新增；均为 workspace-relative POSIX）

### 生产源码 / 头文件（t3 契约 §11.2）

| 文件 | 改动摘要 |
|---|---|
| `runtime-native/include/jadeer_rt.h` | `JTaskState.JT_TIMED = 7`；声明 `j_async_run_main`；`J_HOST_CAP_ASYNC (1u<<13)`；更新 `j_task_cancel/j_task_drive/j_task_await` 的文档注释 |
| `runtime-native/src/runtime_internal.h` | `JTaskKind`；`JTask` 尾部 `kind@176 / timer_deadline@184 / timer_seq@192`（sizeof 200）；`JAsyncState` 与 `JState.async`；async helper 声明；`J_HOST_BUILTIN_COUNT 148→152` 与注释 |
| `runtime-native/src/task.c` | 全部 async 运行时核心：helper 工厂、timer 队列（三并行数组）、虚拟时钟提升、`j_task_drive` helper 零步完成、`j_task_cancel(TIMED)`、`j_task_await` timer 感知、`j_async_run_main`（adopt/drain/静默死锁/全局预算/root 保活）、`j_task_new` 显式初始化 kind/timer 字段 |
| `runtime-native/src/vm.c` | **仅** §6.5 的全程序步数门（`s->async.loop_active` 时与 slice 同步扣减，耗尽在同一 `vm_error` 位置返回 `JR_ERR_STEP_LIMIT`）；validator/opcode/格式零改动 |
| `runtime-native/src/gc.c` | `j_rt_free` 释放 `async.timer_items/timer_deadlines/timer_seqs`；其余 GC mark/destroy/root 机制未改（已确认 `OBJ_TASK` mark/destroy 对 `fn==NULL` helper 安全） |
| `runtime-native/src/host_builtins.c` | 追加 host builtin 行 149 `async.new_task`(variadic, min arity 1)、150 `async.try_start`、151 `async.sleep`、152 `async.yield_now`；thunks 148..151；`host_render_value` 的 `JV_TASK → "<task>"` 分支 |
| `runtime-native/src/host_builtins.h` | `j_host_core_table[152]` 声明 |
| `runtime-native/CMakeLists.txt` | 新增 `test_async_event_loop` target + `add_test` + `/W4`、`-Wall -Wextra -Wpedantic` 选项 |
| `runtime-native/ASYNC_EVENT_LOOP_RUNTIME_REPORT_2026-12-26.md` | 本报告（新增） |

> host builtins 149..152 与 `J_HOST_CAP_ASYNC` 虽列在契约 §11.3 的 t4 清单，但契约 §11.4 允许
> t3 先落；本轮 t3 已实际追加（否则无法运行 t2 字节码/定时器测试），t4 只需复核并接 CLI。
> `vm_runner.c`、`jadeer.c`、compiler/** 本任务均未改。

### 测试（迁移 + 新定向）

| 文件 | 改动摘要 |
|---|---|
| `runtime-native/tests/test_async_event_loop.c` | **新增**：R-ASY-01..24、G-ASY-02..08 白盒定向测试（见 §3） |
| `runtime-native/tests/test_suspend.c` | `JT_TIMED==7`、`sizeof(JTask)==200`、新 offset 静态/运行时断言 |
| `runtime-native/tests/test_tasks.c` | `JT_WAITING/JT_TIMED`、`sizeof(JTask)==200`、新 offset 断言 |
| `runtime-native/tests/test_platform.c` | `sizeof(JTask)==200` |
| `runtime-native/tests/test_vm_language.c` | `sizeof(JTask)==200` |
| `runtime-native/tests/test_host_builtins.c` | 预期表 148→152（names/arity/caps/variadic 追加 4 行）、count/slot 断言 152/161、`J_HOST_CAP_ASYNC` 断言、注册表循环 152 |
| `runtime-native/tests/test_collection_methods.c` | count 152 / slots 161 |
| `runtime-native/tests/test_rtf_fs_ext.c`、`test_rtf_json.c`、`test_rtf_log.c`、`test_rtf_path.c`、`test_rtf_process.c`、`test_rtf_random.c`、`test_signal.c` | 同一批 builtin count 152 / registry slots 161 迁移 |
| `runtime-native/tests/independent/rnia_check.h` | `sizeof(JTask)==200`（保留 snapshot 152 断言） |
| `runtime-native/tests/independent/test_rnf_snapshot.c` | 200、新 offset、`JT_TIMED==7` |
| `runtime-native/tests/independent/test_rne_task.c` | 200、新 offset |
| `runtime-native/tests/independent/test_rnia_object.c` | 200、新 offset |
| `runtime-native/tests/independent/rnj_check.h` | 152 builtins / 161 slots |
| `runtime-native/tests/independent/test_rnj_registry.c` | want 表追加 4 行（id/arity/variadic/caps）、循环 152 |
| `runtime-native/tests/host-builtins-independent/test_hbi_gc.c` | want/names 表追加 4 行、count 152/161、handles 152、循环 152 |

未删除任何旧测试；迁移只改 size/offset/state/count 常量与追加新行断言，保留原断言强度。

## 2. 实现说明（逐条对照契约）

### 2.1 任务模型 / 布局（§4.3–§4.4、§5）

- `JTask` 旧字段 0..175 逐字不动；追加 `JTaskKind kind`（176）、4B padding、`timer_deadline`（184）、
  `timer_seq`（192），x64 `sizeof==200`；`JT_TIMED==7`，旧 0..6 不变（测试内 `_Static_assert` 锁定）。
- `JTaskKind`：`JTASK_BYTECODE=0`（`fn!=NULL`）、`JTASK_IMMEDIATE=1`、`JTASK_TIMER=2`（`fn==NULL,args==NULL,argc==0`）。
- `j_task_new` 显式写全 `kind=JTASK_BYTECODE,timer_deadline=0,timer_seq=0`；helper 工厂用
  `task_init_helper` 写全所有字段（防 `JADEER_GC_REUSE` 脏节点）。
- `j_task_start` 仅 PENDING→READY；TIMED 返回 `JR_ERR_BAD_STATE` 且无副作用（r02）。
- `j_task_drive`：出队→RUNNING；`kind != JTASK_BYTECODE` 时**不调用** `j_vm_task_slice`，直接
  `COMPLETED(result=JV_NULL,exception=JV_NULL,error=JR_OK)` + `task_wake_waiters` + 返回该任务（0 步，r03）。
- `j_task_cancel(TIMED)`：先 `j_async_remove_timer` 再 `CANCELLED/error=JR_ERR_CANCELLED` + wake
  （waiters 收 `JTRK_ERROR(CANCELLED)`），之后提升不会复活（r19）；旧 PENDING/READY/WAITING 分支不变。
- `j_task_await`：终态即时交付语义不变；每轮 `j_async_promote_timers` → 重查终态 → FIFO 非空则 drive →
  否则 timer 非空则 `now_ms = earliest deadline` → 否则 `JR_ERR_DEADLOCK`（不写 `last_error`，r17）。
  无 timer 时与 RN-F 逐字等价（旧 `test_suspend` 全过）。
- `j_task_drive` **不**推进 timer/时钟（r18）。

### 2.2 Timer 队列与虚拟时钟（§6.1–§6.2）

- `JAsyncState` 字段顺序按契约；`now_ms` 初始 0，仅在 ready FIFO 空且有 timer 时跳到最小 deadline（T3）。
- `timer_items/timer_deadlines/timer_seqs` 三并行数组，按 `(deadline, seq)` 升序；`seq = ++next_seq`；
  `j_async_task_new_timer` 计算饱和 deadline（`delay_ms > UINT64_MAX-now_ms → UINT64_MAX`）后 O(n) 插入。
- 容量 0→4→×2；`timer_items` 是 `JValue*`，首次入队时 `j_root_buffer(s,&s->async.timer_items,timer_len)`
  懒注册为**无条件 buffer root**；每次插入/弹出/取消 `j_root_buffer_set(count=timer_len)`；base 恒为字段地址，
  realloc 后 root 跟随（r01、G-ASY-07 stress 6 timer 验证 cap≥8 与 root.count==6）。
- `j_async_promote_timers`：`while timer_len>0 && deadline[0] <= now_ms` 弹头 → 断言 TIMER/TIMED →
  READY → `task_enqueue_ready`（FIFO 尾）。`j_async_remove_timer` 按指针移除并 shift。`j_async_has_timers` 返回 `timer_len != 0`。
- 工厂分配后先把 task 句柄经 root 栈保活（timer：跨 buffer-root 注册/扩容；immediate：规范要求的形式性 root slot），
  再写 `*out`。

### 2.3 事件循环入口 `j_async_run_main`（§6.4）

`task.c:684` 起，逐条按契约伪代码：

1. `s==NULL||out==NULL`、`s->vm.running||s->async.loop_active` → abort。
2. `j_task_new(entry)` 的可恢复失败（ARITY/BAD_ENCODING）原码返回、不写 `*out`、不进入循环、不改 `s->async`（r22）。
3. 三个 root 槽（`entry`、`target`、`captured`，局部变量地址 push 到 root 栈，finish 时 `j_root_restore`）：
   entry 任务、被 adopt 的 target、DRAIN 期间的主结果/throwable 全程保活（G-ASY-03 stress 验证 out 仍有效）。
4. `steps_left = vm.max_steps==0 ? 10,000,000 : vm.max_steps`（读一次；`UINT64_MAX` 不限）。
5. 循环：T1 promote（每次循环顶部）→ WATCH 检查 target 终态/失败 → T2 `j_task_drive` 一次 → T3 跳时钟 →
   T4 静默点（WATCH：写 `last_error={DEADLOCK,JV_NULL,0,0}` 返回 DEADLOCK；DRAIN：OK）。
6. adopt：仅 entry（或当前 target，`adopted==false` 时）COMPLETED 且 `result.tag==JV_TASK` → 只一次；
   PENDING 则 `j_task_start`；不递归 adopt（adopted 后再返回 Task 就是最终 `*out`，r10d）。
7. 失败：target FAILED→`UNCAUGHT` 写 throwable/`rc=UNCAUGHT`，否则 `rc=error`；CANCELLED→`rc=CANCELLED`；
   不写 `*out`、不 drain（r12、r15）。
8. DRAIN：captured 后继续 T1/T2/T3 直到 FIFO 空且 timer 空；后台失败静默；任一被驱动任务
   `FAILED(STEP_LIMIT)` → 立即 `rc=STEP_LIMIT`（含 drain）；从未启动 PENDING 不阻止退出；
   drain 静默点直接 OK 不写 last_error（r11、r20）。
9. 所有出口只有一个 `finish`：复位 `loop_active=false`，按表写 `*out`，恢复 root 栈。

### 2.4 全程序步数预算（§6.5）

`vm.c:1841`：在原有 slice 步数门之后，`if (s->async.loop_active)` 检查并扣 `s->async.steps_left`
（耗尽时在**同一** `vm_error(s,cur_val,ip,JR_ERR_STEP_LIMIT)` 位置返回）。仅此一处 vm.c 改动。
`j_task_await`/裸 `j_task_drive` 不扣全局（r20：`while true: await yield_now()` / `while true: await sleep(0)`
在 max_steps 200/100 下有限时间 STEP_LIMIT，`steps_left==0`，`*out` 未写、`last_error` 定位耗尽指令；
`UINT64_MAX` 有限程序 OK）。

### 2.5 GC（§7）

- timer 队列无条件 buffer root（见 2.2）。
- 入口/target/captured root 槽（见 2.3）。
- `j_task_drive` 原有 RUNNING 任务的 root push 保持，helper 完成路径也经它保活。
- 快照/waiter 条件 root 协议零改动（RN-F 既有 GC 测试全过）。
- `j_rt_free` 在 `free(s->tasks.items)` 同区追加 `free(s->async.timer_items/timer_deadlines/timer_seqs)`；
  在仍有 TIMED 任务时释放亦无崩溃（g08）。
- `OBJ_TASK` mark/destroy 对 `fn/args==NULL` helper 安全（已有 NULL 判断；未新增 trace）。

### 2.6 Host builtins 149..152（契约 §4.2；t3 先行落地，t4 复核/接 CLI）

- 表行：`{"async.new_task",149,1,true,J_HOST_CAP_ASYNC}`、`{"async.try_start",150,1,false,...}`、
  `{"async.sleep",151,1,false,...}`、`{"async.yield_now",152,0,false,...}`；`J_HOST_BUILTIN_COUNT 152`、
  `J_HOST_REGISTRY_SLOTS 161`、`J_HOST_CAP_ASYNC (1u<<13)`；`host_thunk_table[152]` + thunks 148..151 追加；
  `_Static_assert` 保证 thunk 表与 core 表等长。旧 148 行逐字不变。
- `async.new_task`：`args[0]` 必须是 `JV_BYTECODE_FN`（tag/objkind 校验，否则 `JR_ERR_BAD_TAG`）；调
  `j_task_new(s, fn, &args[1], argc-1, out)` 返回 PENDING Task，不 start。
- `async.try_start`：只读判定；`JV_TASK`+`OBJ_TASK`+`JT_PENDING` → `j_task_start` → `true`；其它（非任务/
  TIMED/READY/WAITING/终态）→ `false`；不抛、不分配、不 abort。
- `async.sleep`：仅语言 int（`j_value_is_int`：`JV_INT`/`JV_BIGINT`）；负数→0，`>INT64_MAX`→`INT64_MAX`
  （bigint 走 `j_bigint_cmp`）；调 `j_async_task_new_timer` 返回 TIMED Task，不挂起不阻塞。
- `async.yield_now`：调 `j_async_task_new_immediate` 返回 PENDING 的 `JTASK_IMMEDIATE` Task。
- `host_render_value`：`case JV_TASK: host_buf_puts(b,"<task>"); return 1;`（r01 验证 `print.render` 输出 6 字节 `<task>`）。

### 2.7 迁移清单（§4.5 / MIG-01 / MIG-02）

- `sizeof(JTask) 176→200`；`offsetof kind/deadline/seq = 176/184/192`；`JT_TIMED==7`：
  `test_suspend.c`、`test_tasks.c`、`test_platform.c`、`test_vm_language.c`、`independent/rnia_check.h`、
  `test_rnf_snapshot.c`、`test_rne_task.c`、`test_rnia_object.c` 已同批更新；`sizeof(JTaskSnapshot)==152`、
  `sizeof(JVm)==240`、`sizeof(JValue)==16` 断言保持。
- `J_HOST_BUILTIN_COUNT 148→152`、`J_HOST_REGISTRY_SLOTS 157→161`：`test_host_builtins.c`、
  `test_collection_methods.c`、`test_rtf_*`（6 个）、`test_signal.c`、`independent/rnj_check.h`、
  `independent/test_rnj_registry.c`、`host-builtins-independent/test_hbi_gc.c` 全部更新；并追加 4 个新
  name/id/arity/variadic/caps 断言。

## 3. 新增定向测试 `test_async_event_loop.c`

测试全部为白盒 C 测试（`#include "runtime_internal.h"`），注册进 root CMake（`test_async_event_loop`）。
`new_async_state()` = `j_rt_new` + `J_HOST_SET_CORE` + auto GC off（功能测试里 C 局部句柄不是 root）；
GC 测试显式 `j_gc_set_stress(true)` 或逐轮 `j_gc_collect`。每个测试末尾 `j_rt_free`。

| 契约 ID | 测试函数 / 关键断言 |
|---|---|
| R-ASY-01/24 | `r01_layout_and_kinds`：BYTECODE/IMMEDIATE/TIMER 三 kind、初始字段、TIMED 状态、`(deadline,seq)` 排序（先建 30 后建 10 → 队列 10,30）、timer root 注册/base/count/owner、helper result BAD_STATE→COMPLETED 后 JV_NULL、`<task>` 渲染 |
| R-ASY-02 | `r02_start_rules`：TIMED start→BAD_STATE 零副作用；PENDING IMMEDIATE/BYTECODE→READY 入 FIFO 尾；重复 start→BAD_STATE |
| R-ASY-03 | `r03_helper_zero_step`：READY immediate drive 后 COMPLETED/result JV_NULL/VM 指令数不变/`last_error` 不变；两个 waiter 按登记序入 FIFO 尾并收到 `JTRK_RESULT(JV_NULL)`；waiter 列表清空 |
| R-ASY-04 | `r04_await_autostart_idempotent`：await PENDING immediate 自动 start、完成交付、重复 await COMPLETED 立即完成、PENDING bytecode 自动 start 返回 77 |
| R-ASY-05/23 | `r05_yield_order_and_determinism`：§6.7 样例 A 用 spawn(A,B)+yield_now，输出 `ABMab`；同进程两次/新 state 结果一致；stress 下一致（`run_order_scenario`） |
| R-ASY-06 | `r06_try_start_states`：PENDING→true 且 READY；READY/COMPLETED/FAILED/CANCELLED/WAITING/RUNNING(在 native 回调内观察) → false；TIMED sleep 任务→false；int/null/string 非任务→false；重复 try_start 不改状态 |
| R-ASY-07 | `r07_lazy_new_task`：host `async.new_task`（variadic）返回 PENDING、调用两次不同句柄、未执行 body（log 空）、start 后才运行；`new_task(fn,42)` 传参→result 42 |
| R-ASY-08 | `r08_timer_order`：30/10 排序与先 10 后 30 完成；`j_task_await(A)` 把 now 推到 30；同 deadline 按创建序（now=5 手工 promote→c1,c2 READY、c3 仍 TIMED）；取消最早 timer 后 await 另一个直接跳到 50 |
| R-ASY-09 | `r09_promote_appends_tail`：FIFO 已有 immediate 时创建 sleep(0)，promote 后 FIFO 顺序 [immediate, timer]；随后逐个 drive 完成 |
| R-ASY-10 | `r10_run_main_adopt`：(a) 协程 main wrapper 返回 Task→adopt body→out=42，body 仅在 loop 内跑，FIFO/timer 空；(b) 非 Task 结果 7 不等待；(c) 返回 TIMED timer 被 adopt 并完成，out=null；(d) `adopted` 后 body 再返回 Task 不再递归 adopt（out=该 PENDING 句柄）；(e) adopted body 抛错→UNCAUGHT out=throwable |
| R-ASY-11 | `r11_drain`：(a) main spawn 后台任务→out=9、log `mg`（drain 运行 bg）；(b) 后台 throw 静默、rc OK；(c) main 完成后 timer 被 drain（now=50，timer COMPLETED）；(d) 未 start 的 PENDING 不阻止退出且不运行 |
| R-ASY-12 | `r12_main_failure_no_drain`：main spawn bg 后 throw→rc UNCAUGHT/out=throwable/log 只有 `m`/FIFO 仍非空（未 drain） |
| R-ASY-13 | `r13_exceptions_across_await`：(a) await sleep(0) 之后 throw 被 wildcard except 捕获（返回同一 throwable）；(b) FINALLY 内 await sleep(0)，pending exception 跨挂起保留并最终返回同一 e；(c) sleep 后未捕获 throw 经 adopt 链传回 UNCAUGHT；(d) try/finally 中 return 12.5，finally 内 await sleep(0) 后 return 值仍 12.5；(e) target FAILED(UNCAUGHT) 的 throwable 在 await 点被 catch 得到同一指针 |
| R-ASY-14 | `r14_internal_errors`：max_steps=3 构造 FAILED(STEP_LIMIT) target；catch-all await 后 waiter 仍 FAILED(STEP_LIMIT)、exception JV_NULL、snap NULL、非 COMPLETED；CANCELLED target 同（FAILED CANCELLED、exception NULL） |
| R-ASY-15 | `r15_await_cycles`：native 返回 `s->vm.owner` 的 self-await → `j_async_run_main` rc DEADLOCK、`*out` 未写、`last_error={DEADLOCK, fn=该函数, ip=2(JO_AWAIT), line=0}`、loop_active=false；A↔B 双任务环经 `j_task_await` 两者 FAILED DEADLOCK、snap/wait_target/waiter 全空、exception NULL |
| R-ASY-16 | `r16_silent_deadlock`：白盒把 READY helper 从 FIFO 摘掉，entry 返回 WAITING 任务被 adopt → WATCH 静默点 rc DEADLOCK、`last_error={DEADLOCK,JV_NULL,0,0}`、out 哨兵未写、loop_active=false、WAITING 任务保留 |
| R-ASY-17 | `r17_task_await_timers`：host `j_task_await(timer)`→now=10、null；WAITING 在 timer 上的任务经 `j_task_await` 完成并得 5；无 timer 的 stuck WAITING → DEADLOCK 且 `last_error` 前后完全一致（不写） |
| R-ASY-18 | `r18_drive_does_not_advance_timers`：只有 TIMED 时 `j_task_drive`→JV_NULL，now=0/timer_len=1/state 不变；随后 `j_task_await` 才完成（now=5） |
| R-ASY-19 | `r19_cancel_timed`：TIMED cancel→从队列移除、CANCELLED、wake 其 waiter（READY、resume KIND=ERROR/CANCELLED→drive 后 FAILED CANCELLED、exception NULL）；now 设很大再 promote 不复活；已提升 READY 的 timer 走 READY cancel；PENDING/READY/WAITING cancel 旧行为抽查 |
| R-ASY-20 | `r20_global_budget`：yield_now 无限循环 max_steps=200→STEP_LIMIT，out 未写、last_error.code/`fn`/line 定位于耗尽指令、steps_left==0、loop_active=false；sleep(0) 无限循环 max_steps=100→STEP_LIMIT；`UINT64_MAX` + 3 次 yield 返回 42；loop 外 direct drive 不消耗 `async.steps_left` |
| R-ASY-21 | `r21_reentry_aborts`：子进程 `_spawnl`/`fork` 验 `loop_active=true` 或 `vm.running=true` 时调 `j_async_run_main` → abort（Windows 子进程退出码 3，非 0/1 判为 abort） |
| R-ASY-22 | `r22_out_table_and_precheck`：arity 2 函数以 0 参数调 `j_async_run_main`→`JR_ERR_ARITY`、out 哨兵未写、不进入 loop、now/timer/steps 不变；OK 也写 JV_NULL；其它返回码哨兵检查散布在 r15/r20/r16 |
| G-ASY-01 | stress 场景：`r05` `run_order_scenario(true)`（协程/spawn/yield_now/跨 await 异常未捕获 path 之外的主流程）、`g03`（main 后后台 30 轮 alloc+yield drain）、`g04`（等待图+timer 挂起 stress）；`j_gc_collect` 幂等、对象数稳定，无崩溃/UAF |
| G-ASY-02 | `g02_timer_queue_roots`：仅 timer 队列引用的 TIMED 任务在 stress+collect 后仍 TIMED/句柄不变；完成后 collect 对象数回落（`count_done==base`）；取消后失根可回收 |
| G-ASY-03 | `g03_main_result_root`：stress 下 main 返回新分配字符串（`kept-result`），随后 drain 后台任务 30 轮 alloc+yield；out 仍为同内容字符串、`log="mg"`（后台确实跑完）、可正常 free |
| G-ASY-04 | `g04_wait_graph_and_timer_roots`：timer 队列→T→waiter 列表→B→A→snapshots 链在 100 次 stress 分配 + collect 后保持 WAITING/snap 非空；`j_task_await(A)` 完成全链（now=7）；回收后 `object_count == interned_strings`，重复 collect 幂等 |
| G-ASY-05 | `g05_churn`：预热后 5000 轮 create/await/sleep(i%3)/yield_now/task drive/cancel；末态 object_count 回到 baseline、collect 幂等、FIFO/timer 空、loop_active=false、free 无崩溃 |
| G-ASY-06 | `g06_reuse_initialization`：200 轮 timer(deadline/seq)→cancel→collect→j_task_new（验证 kind=BYTECODE、deadline/seq=0，故意写脏值）→collect→immediate（验证 kind/state/deadline/seq）；覆盖 GC reuse 复用脏节点 |
| G-ASY-07 | `g07_pending_reclaim_and_timer_growth`：未启动 yield_now 句柄失根可回收（object_count==base）；6 个 timer 在 stress 下 0→4→8 扩容、root.count==6/base==&timer_items、deadline 排序 1,3,5,7,8,9；按序 await 完成后 now==9、全部 COMPLETED、回收==base |
| G-ASY-08 | `g08_free_with_timers`：3 个 TIMED 任务未完成时 `j_rt_free`；另一个 state 取消 1 个仍留 1 个 TIMED 后 free；无崩溃/double free |

### 未覆盖/边界说明（如实）

- R-ASY-06/13 中「重复 spawn TypeError 可被 `try/except TypeError` 捕获」的语言级形态属于 t2 emitter
  内联的 `async.try_start` 守卫；运行时只保证 try_start 对所有非 PENDING 返回 false（`r06`）。
  t8 修复 spawn 参数顺序后，编译产物（`pos_bytecode_shape` 等）经临时 `.jbc` harness 已跑通（§4.5）。
- R-ASY-11 的「残留 WAITING 被放弃（host 构造）」与 R-ASY-13 的 `with` 跨 await、await 链 A→B→C 的
  多跳顺序未单独写成新用例；同一 RN-F 路径（snapshot/waiter/异常机制）已由既有 `test_suspend` 全量覆盖，
  新测试覆盖了 timer/immediate helper 作为 await 目标的失败/成功传播。t5 独立验证可补强这两项。
- 未跑 ASan/ASan 构建（契约 §10.6 允许，POSIX 可选）；Windows x64 Release（`JADEER_GC_REUSE=1` 默认）全过。

## 4. 验证记录（实跑）

### 4.1 任务契约 Verify 命令

```text
cmake --build build --config Release --target jadeer jadeer-vm jadeer-jbc   → exit 0
build\Release\test_tasks.exe    → exit 0，末行 "all RN-E tests passed"
build\Release\test_suspend.exe  → exit 0，末行 "all RN-F core tests passed"
```

（cmake 实际用 CMakeCache 记录的 `Z:\Program Files\Microsoft Visual Studio\2022\Community\...\cmake.exe`；
`cmake` 不在 PATH。）

### 4.2 新定向测试与全量回归

```text
build\Release\test_async_event_loop.exe → exit 0，末行 "all async event loop runtime tests passed"
    输出逐项：r01..r22（r01_layout_and_kinds ... r22_out_table_and_precheck）、
              g02_timer_queue_roots..g08_free_with_timers 全 OK（r05 ABMab；g05 5000 rounds）
cmake --build build --config Release      → exit 0（全 target/测试增量构建）
ctest --test-dir build -C Release         → 100% tests passed, 0 failed out of 47
    （原 46 项 + 新增 test_async_event_loop；含 test_tasks/test_suspend/test_gc*/test_vm*/test_host_builtins 等）
```

独立测试套件（重新 configure 到 `build/t3-independent`、`build/t3-host-builtins-independent`，Release）：

```text
ctest --test-dir build/t3-independent -C Release --output-on-failure              → 65/65 passed（含 test_rnj_registry、test_rnf_snapshot、test_rne_task、test_rnia_object）
ctest --test-dir build/t3-host-builtins-independent -C Release --output-on-failure → 4/4 passed（含 test_hbi_gc）
```

（独立套件为独立 CMake 工程，直接编译 `runtime-native/src/*.c`，不在 root ctest 列表里。）

### 4.3 断言 `JTask`/`J_HOST_BUILTIN_COUNT` 迁移实测

- `test_suspend` `p14_layout`、`test_tasks` 编译期 `_Static_assert`、`test_platform`/`test_vm_language` 编译通过并运行 OK；
  独立套件 `test_rnj_registry`（152 行表逐字段）、`test_rnf_snapshot`（运行时 size/offset 读）、
  `test_rne_task`、`test_rnia_object`、`test_hbi_gc`（152 行全表）全部 passed。

### 4.4 t2 镜像兼容性

- `jadeer-jbc.exe validate` 对 `build/async-pos1.jbc`、`async-smoke1.jbc`、`async-t2-shape.jbc`、
  `async-t2-cmp-new.jbc`、`async-t2-cmp-old.jbc`、`async-t2-stage{0,1,2,3}.jbc` 全部 exit 0：
  4 个 async.* builtin 追加后，t2 报告中的 “missing builtin” 中间态已消失（旧 `.jbc` 仍可 validate）。
- `jadeer-jbc` 自身未改动。

### 4.5 编译产物经 `j_async_run_main` 的临时 E2E 冒烟（不属于仓库测试；仅证据）

在 `build/t3-e2e/`（未提交到源码树）写了一个临时 harness：`j_rt_new` → `J_HOST_SET_CORE` → `j_bc_load_file`
→ `j_vm_module_find_function("main")` → `j_async_run_main`。用 `build/Release/jadeer.exe build` 重新编译
`compiler/fixtures/async_t1_tests/pos_*.jde` 后运行（**t8 修复 spawn 顺序之后**）：

| 程序 | 输出 | exit |
|---|---|---|
| `pos_coroutine_basic.jde` | `7 4 7 41 7` | 0 |
| `pos_await_expressions.jde` | `5 8` / `[5, 6, 8] 1 25 -5 7 10 {'a': 5} (5, 2) 1 2` | 0 |
| `pos_bytecode_shape.jde`（含 spawn/类方法/trait/sleep） | `2` | 0 |
| `pos_async_placement_skips.jde` | `4 3` | 0 |
| mini1（spawn+yield_now+await） | `2` | 0 |
| mini2（sync main 只 spawn） | （无输出） | 0 |

这验证了 t2 wrapper→`async.new_task`→adopt/drain、sleep/yield_now timer/immediate helper 与 spawn 的
`try_start` 在真实编译产物中工作。**t4 只需把 `vm_runner.c:729` 的 `j_vm_run` 换成 `j_async_run_main`
（并按 §8 映射退出码/诊断）即可让 `jadeer run` 端到端输出。** 本报告不把临时 harness 当作 t3 仓库交付物。

### 4.6 集成过程中发现并已上报的跨任务问题（记录）

- **t2 emitter spawn 栈顺序错误**（`compiler/src/bytecode/emitter.jde:3239-3242`）：原实现为
  `emit_expr(arg) → LOAD async.try_start → CALL 1`，与 VM 调用约定 `[callee][args…]` 相反，
  栈为 `[Task][try_start]` → `CALL 1` 把 Task 当 callee → `JR_ERR_BAD_TAG`（code 1）。
  在 `pos_bytecode_shape`（main$async ip 37）与手写 `spawn[int](co(5))` 小程序中复现；非 spawn 的
  async fixtures 正常。已向 captain 报告，captain 建 t8（compiler-dev）修复。
- **t8 修复**：emitter 改为先 `LOAD async.try_start` 再 `emit_expr(arg)` 再 `CALL 1`；captain 通报
  async gate PASS（25/34）、新固定点 `6fe0ef68…0304`、runtime E2E mini1/mini2/`pos_spawn_shape` OK。
  本轮在 t8 之后重跑 §4.5 全表，全部 exit 0，证实修复生效。
- 结论：运行时本身无需为 t2 的栈顺序缺陷做迁就；修复后 spawn 的 try_start 语义、重复 spawn
  →false→compiler 的 TypeError 守卫链路恢复。t5 应把 “spawn 正常启动 + 重复 spawn 捕获 TypeError”
  的 E2E 列入回归（t4 CLI 接通后）。

## 5. 给 t4 / t5 的交接

- host builtins 149..152、`J_HOST_CAP_ASYNC`、`host_render_value(JV_TASK)` **已在 t3 落地**；t4 只需
  复核/补测试，不必重复实现（契约 §11.4 允许）。
- `runtime-native/tools/vm_runner.c`：t4 将 `run_with_state` 的 `j_vm_run(s, entry, NULL, 0, &result)`
  换成 `j_async_run_main(s, entry, NULL, 0, &result)`；退出码 0/1/5 与 `diag_location` 沿用现有
  `UNCAUGHT`/其它 rc 路径。`j_async_run_main` 对 `JR_ERR_DEADLOCK` 静默死锁写 `{code, JV_NULL,0,0}`，
  `diag_location` 应输出 `?:0`（契约 §6.4-7 / §8.2）。
- `j_async_run_main` 对 main 的 adopt 规则使协程 main（wrapper 返回 PENDING Task）自然工作；sync main
  返回非 Task 不等待；返回 Task 的 sync main 会被等待一次。
- 已知限制：`std.time.*` 仍真实时钟；虚拟时钟不联动；TIMED 任务不进入语言级取消；无 `CancelledError`；
  错误位置的函数名可能显示 `$async` 合成名（t2 emitter 命名）。见契约 §12.2。
- t5 建议补：E-ASY 全套（t4 后）、重复 spawn TypeError 捕获、await 链 A→B→C、`with` 跨 await、
  残留 WAITING 被放弃（host 构造）、ASan/POSIX 可选。

## 6. 复现（最短）

```powershell
# cmake 不在 PATH；用 CMakeCache 记录的可执行文件
$cmake = 'Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake --build build --config Release --target jadeer jadeer-vm jadeer-jbc
build\Release\test_tasks.exe
build\Release\test_suspend.exe
build\Release\test_async_event_loop.exe
# 全量
& 'Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe' --test-dir build -C Release --output-on-failure
```

*报告结束。t3 完成；运行时的后续 CLI 接入属 t4。*
