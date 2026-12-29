# Jadeer native async/await + 单线程事件循环 — t5 独立验证报告（2026-12-26）

- 任务：t5「独立定向验证：async/await、事件循环、timers、GC 与自举」
- 验证者：verifier（独立于 t2/t3/t4 实现者）；attempt `e943ecce-d644-4856-81c6-97ed52867c29`
- 依据：`docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md` §2–§10（冻结契约），以及既有
  `docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md`
- 结论：**t5 PASS**（fresh clean build / 48/48 ctest / 定向 async 套件 / 独立验证 / 自举固定点全部通过）。
  未发现阻塞性实现缺陷。发现 1 条**契约文字与既有 CLI 诊断契约不一致**（非本轮实现回归，见 §7 O-1，
  交 t6 裁决）；其余为已知 v1 限制与残余风险（§8）。
- 产物：`runtime-native/tests/async-independent/**`（33 个 `.jde` 夹具 + 1 个 C harness + README）、
  `scripts/t5-async-independent-verify.py`、`scripts/t5-async-independent-verify.ps1`、本报告
  （`docs/` 与 `runtime-native/` 各一份，内容相同）。
- t5 未修改任何生产源码、既有测试、编译器源码或 `build/selfhost/**`；自举在独立的
  `build/t5-selfhost/` 输出目录中重放（未覆盖 t7 的 `build/selfhost/`）。

## 1. 命令与结果总览

环境：Windows x64，PowerShell 5.1；CMake/ctest/VS 工具链在 `Z:\Program Files\Microsoft Visual Studio\2022\Community\...`
（**不在 PATH 中**，本轮用绝对路径调用 `cmake.exe` / `ctest.exe`）；Python 3.11。
主配置 `runtime-native/CMakeLists.txt`（build/ 根），`JADEER_GC_REUSE=ON`，Release。

| # | 命令 / 证据 | 结果 |
|---|---|---|
| B1 | `cmake --build build --config Release --clean-first`（全量清理后重建，99 s）→ `build/t5-clean-build.log` | **exit 0**；`jadeer.exe` 77,312 B @22:35:07、`jadeer-vm.exe` 298,496 B @22:35:19、`jadeer-jbc.exe` 291,328 B @22:35:18、`test_async_event_loop.exe`/`test_async_cli_e2e.exe` 均为此次重建 |
| T1 | `ctest --test-dir build -C Release --output-on-failure` → `build/t5-ctest.log` | **48/48 passed**（267.77 s，exit 0），含 `test_async_event_loop`、`test_async_cli_e2e`、`test_tasks`、`test_suspend`、`test_gc*`、`test_vm*`、`test_exceptions*`、`test_host_builtins`、`test_jadeer_cli*`、`test_vm_runner` |
| T2 | `build\Release\test_async_event_loop.exe` → `build/t5-runtime-test.log` | **exit 0**，`all async event loop runtime tests passed`（R-ASY-01..24、G-ASY-02..08，及 `run_order_scenario(stress=true)`） |
| T3 | `build\Release\test_async_cli_e2e.exe build\Release\jadeer.exe build\Release\jadeer-vm.exe` → `build/t5-cli-e2e.log` | **exit 0**，`all 60 checks passed` |
| T4 | `python compiler\fixtures\async_t1_tests\run_async_tests.py` → `build/t5-async-gate.log` | **exit 0**，`ASYNC T1 COMPILER GATE: PASS (25 checks)`（9 单文件正例 + 1 项目正例 + 13 负例 + 字节码形状 + spawn 形状） |
| T5 | 同上 `--baseline-stage1 build/async-t2-stage0.jbc` → `build/t5-async-gate-baseline.log` | **exit 0**，`PASS (34 checks)`（另 9 个旧同步夹具 `.jbc` 逐字节一致） |
| T6 | `powershell -File scripts\t5-async-independent-verify.ps1`（独立 C harness + 独立 Python runner）→ `build/t5-wrapper.log` / `build/t5-verify/t5-independent.log` | **exit 0**；C harness **739 checks** PASS；Python runner **288 checks** PASS（详见 §3/§4） |
| T7 | 示例直跑（独立于 E2E 测试）：`jadeer run examples/async_hello.jde` → `hello jadeer\n`；`examples/async_event_loop.jde` → `A1 B1 T1 M T2 B2 A2\n`；`jadeer-vm` 同字节；stderr 空 | 两者 rc 0，逐字节符合契约；`build/t5-examples-check.log` |
| T8 | 14 个既有 compiler fixtures runner（`compiler/fixtures/*run_*tests*.py`，带 `--native/--stage1/--jbc/--vm` 指向本轮构建）→ `build/t5-regression/*.log` | **14/14 exit 0**；各 runner 汇报通过数合计 **582**（明细 §5.3） |
| T9 | 三个独立白盒套件重建并 ctest：`build/t3-independent`（65）、`build/t3-host-builtins-independent`（4）、`build/t4-vm-runner-independent`（5）→ `build/t5-reg-ctest-*.log` | **65/65 + 4/4 + 5/5 全过**（重建均 exit 0） |
| T10 | fresh 自举：`powershell -File scripts\selfhost-bootstrap.ps1 -OutDir build/t5-selfhost -Stage0Jbc build/async-t2-stage0.jbc -Vm build\Release\jadeer-vm.exe` → `build/t5-selfhost-bootstrap.log`、`build/t5-selfhost/fixpoint.txt` | **exit 0**，`fixed_point: TRUE`；stage1 = stage2 = stage3 = **`6FE0EF68FF9AC6AC9EE006CAD35B0D6EFA7B692C7478C82E9F0F788BDDED0304`**，1,398,364 B；`jadeer-jbc validate build/t5-selfhost/stage1.jbc` exit 0 |
| T11 | 现有固定点复核：`Get-FileHash build/selfhost/stage{1,2,3}.jbc`；`jadeer-jbc validate build/selfhost/stage1.jbc` | 三份均 `6FE0EF68…0304`；validate exit 0；`build/selfhost/fixpoint.txt` 仍 `fixed_point: TRUE` |
| T12 | 虚拟时间实测：`jadeer-vm t5_virtual_time.jbc`（`await sleep(600000); await sleep(2400000)` = 3,000,000 ms 虚拟） | **13 ms 挂钟**（`jadeer run` 含编译 48 ms），rc 0，stdout `virtual-ok\n`；独立 C harness 30,000 ms 虚拟在 8 ms 挂钟内完成（断言 < 3 s） |

> T4 的 `run_async_tests.py` 既用于 C-ASY 正负例，也由 t2 自测；本轮是在 fresh 重建后重跑。
> 所有 T1–T12 日志均在 `build/`（非交付物）；交付物是夹具、runner、报告。

## 2. Fresh 构建说明

- 为满足「fresh 构建」，本轮执行 `cmake --build build --config Release --clean-first`：先 clean 全部
  目标，再重建 whole solution（约 99 s，exit 0）。三个必需工具（`jadeer`/`jadeer-vm`/`jadeer-jbc`）
  与 48 个 ctest 测试二进制均有新的时间戳（22:35:07–22:35:40 之间）；`jadeer_rt` 使用本次重建的
  `build/Release/jadeer_rt.lib`。
- `cmake.exe`/`ctest.exe` 本机不在 PATH，脚本中记录绝对路径；`scripts/t5-async-independent-verify.ps1`
  通过 `vswhere.exe` 定位 `vcvars64.bat` 后以 `/MD /std:c11 /W4 /wd4127` 单独编译 C harness，并链接
  `build/Release/jadeer_rt.lib`（与主构建同为 `/MD` Release）。C harness 未注册进 CMake（不修改
  `runtime-native/CMakeLists.txt`，该文件属 t3/t4 已交付范围；t5 不触碰）。
- 构建只验证 Release x64；Debug/ASan/POSIX 不在本轮（见 §8 跳过项）。

## 3. 独立验证资产（本轮新增）

### 3.1 程序级夹具与 runner

`scripts/t5-async-independent-verify.py`（288 checks，exit 0）：

- 用真实 `jadeer build` 编译 21 个独立 `.jde` 程序（`runtime-native/tests/async-independent/t5_*.jde`），
  再分别用 `jadeer-vm <jbc>` 与 `jadeer run <src>` 运行，**逐字节**比对 rc/stdout/stderr，并断言二者
  相等（E-ASY-08）；每个镜像再跑 `jadeer-jbc validate`（rc 0）。
- 每个用例的期望输出/退出码由契约规则推导（§2.2/§2.4/§2.6、§6.3/§6.4/§6.7 样例 A/B、E-ASY-03..07），
  不是从实现输出回填；`timer_order` 推导见下。
- 确定性：`timer_order`、`sample_yield`、`spawn_states`、`gc_churn`、三个 step-limit 用例、`virtual_time`
  各运行两次（VM 两次 + `jadeer run` 一次）比对完全一致。
- `T5-E2E-21 gc_churn`：协程 main + spawn×3 + sleep + yield_now + finally 内 await + 重复 spawn
  `TypeError` 捕获 + drain + 40 元素数组 churn；正常环境一次、`JADEER_GC_THRESHOLD=1`+
  `JADEER_GC_BYTES=1` 一次、再加 `JADEER_GC_DEBUG=stats` 一次（后者的 stderr 证明 `gc collections=6
  auto=6 stress=0` 确实发生自动 GC）；三次 stdout/rc 相同。
- `T5-G-03`（G-ASY-01 独立复现）：C harness 的 argv 模式加载 fresh 编译的 `t5_gc_churn.jbc`，经
  `j_async_run_main` 在 **`j_gc_set_stress(true)` 全程**下运行该完整程序（协程 main + spawn×3 + sleep +
  yield_now + finally 内 await + 重复 spawn TypeError 捕获 + drain）；输出与普通模式逐字节相同，rc 0，
  stderr 汇总 `mode=stress rc=OK base_objects=57 after_collect=57 leaked=0 timer_len=0 ready_len=0
  loop_active=0`，退出码 0（`after==base`）。普通模式同样 `leaked=0`。
- `--entry worker`：`jadeer-vm <jbc> --entry worker` → `worker-start\nworker-end\n`，rc 0；
  不带 `--entry` 时运行 `main` → `main-should-not-run\n`（证明 `--entry` 替换入口并 adopt Task）。
- `--no-builtins`：async 镜像 → rc 3、stdout 空、stderr 含 `missing builtin` 与 `cannot load module`
  （非崩溃）；与 E-ASY-12 一致。
- 旧编译器镜像：用 `build/async-t2-stage0.jbc`（pre-async stage0 编译器）编译 `t5_sync_old.jde` 得
  old.jbc，用新编译器编译同一源得 new.jbc；两镜像在新 VM 上 rc/stdout/stderr 相同（`old-sync-ok\n6\n`），
  且 **old.jbc 与 new.jbc 逐字节相同** → E-ASY-11 / REG-05 / C-ASY-14 的独立样本。
- 负例（`t5_check_*.jde` × 10）：`jadeer check` rc 4、stdout 空、stderr 含
  `error[sema:<Code>]` + `jadeer: compilation failed:` 汇总；同一输入两次 stderr 相同；
  `--diagnostics-json` 两次文件逐字节相同且 JSON `diagnostics[].code` 含目标码。
  覆盖 7 个新码 + `UnresolvedImportName` + `UnsupportedSemanticFeature(StdNamespace)` +
  `TypeArgumentCount`。clean check：rc 0、stderr 空、stdout `jadeer: check ok: ...`；`--json` 时
  `ok:true`。（E-ASY-10 的文字偏差见 §7 O-1。）

### 3.2 独立 JBC 形状检查（不依赖 gate 的 reader）

`scripts/t5-async-independent-verify.py` 里自带一个最小 `.jbc` v3 record reader（header 8+24 B，
record tag/length，含 8 B checksum trailer），对 fresh 产出的镜像断言：

- `t5_await_flow.jbc`：模块函数表恰为可见名 `val/flag/make/nest/consume/main`（无 `$async`）；
  pool 中仅 4 个合成 body（`val$async/flag$async/nest$async/main$async`）；对每个协程 wrapper：
  `ops == [LOAD_CONST 0, LOAD_CONST 1, LOAD_LOCAL 0..arity-1, CALL arity+1, RET 0]`、无异常表、
  `const[0]` 为 `async.new_task` host builtin、`const[1]` 引用同名 `$async` body、body 含
  `JO_AWAIT 0`、body 不在模块函数表；同步函数 `make`/`consume` 不含 `JO_AWAIT` 且无 `$async` 兄弟。
- `t5_spawn_states.jbc`：`main$async` 中所有 `LOAD_CONST <async.try_start>` 之后必须是
  `LOAD_LOCAL <t>; CALL 1; JUMP_IF_TRUE`（callee 先压栈，t8 修复形状），6 个 spawn 点全部符合；
  这直接排除了旧 bug `[arg][try_start][CALL 1]`。

### 3.3 独立 C 运行时 harness

`runtime-native/tests/async-independent/t5_async_runtime_independent.c`（739 checks，exit 0；
`scripts/t5-async-independent-verify.ps1` 编译运行；可手工 `cl` 构建，见其文件头）：

| 检查 | 内容 |
|---|---|
| T5-R-01 | 独立重述 `sizeof(JTask)==200`、`offsetof` 176/184/192（`_Static_assert` + 运行时）、`JT_TIMED==7`、旧状态 0..6 不变、`JTASK_*` 0/1/2、`J_HOST_BUILTIN_COUNT==152`、`J_HOST_REGISTRY_SLOTS==161`、`J_HOST_CAP_ASYNC==1<<13`；逐字段断言行 149..152（id/name/arity/variadic/caps），并抽检边界旧行 id 1 `fs.read_text` 与 id 148 `random.shuffle` 未变 |
| T5-R-02 | 建 4 个 timer（delay 30/10/10/0）→ 队列按 (deadline,seq) 排序、同 deadline 按创建序、`timer_seq` 为创建序号、`timer_kind/state/fn==NULL/snap==NULL/deadline/seq`；`now_ms` 创建不动；`j_task_start(TIMED)` 返回 `BAD_STATE` 且无副作用；`j_task_drive` 对只剩 timer 的 FIFO 返回 `JV_NULL` 不推进时钟；`j_task_await(t30)` 依次唤醒其余 timer 完成后 `now_ms==30`、`timer_len==0`、FIFO 空；重复 await 幂等；**30 s 虚拟时间 < 3 s 挂钟**（实测 ~8 ms） |
| T5-R-03 | 建 timer(10/25/50)，cancel 10 与 25 → 出队、state `CANCELLED`；await cancelled → `JR_ERR_CANCELLED` 且 `now_ms` 不动；await 50 → `now_ms` 直接跳到 50（跳过 cancelled 的 10/25）、`timer_len==0`、cancelled 不复活 |
| T5-R-04 | immediate helper：kind/state/fn/snap/deadline/seq 初值；PENDING→(start)→READY→(drive)→COMPLETED 零步、`result=JV_NULL`、时钟不动；PENDING 被 await 时 auto-start |
| T5-G-01 | 建 20 个 timer（延迟为 1..20 的排列，跨 4→8→16→32 扩容）：每步 `timer_root` base 指向 `&timer_items`、`count==timer_len`、`owner==NULL`；`j_gc_set_stress(true)` 下分配 60 个临时字符串 + collect 后 20 个 TIMED 仍存活；stress 下 await 最晚 deadline 任务 → 全部完成、`now_ms==20`、队列空；`j_gc_collect` 后 `j_gc_object_count==base`（无泄漏） |
| T5-G-02 | 40 轮 immediate-await + timer-await + timer-cancel + 临时字符串 churn，全程 `j_gc_set_stress(true)`；结束后 `timer_len==0`、`tasks.len==0`、object_count 回到 base、`now_ms` 等于各轮 delay 之和（取消的 3 ms timer 不推进时间） |
| T5-G-03 | argv 模式（`harness <t5_gc_churn.jbc> [stress]`）：加载 fresh 编译的镜像，经 `j_async_run_main` 运行完整 async 程序；`stress` 模式在 `j_gc_set_stress(true)` 全程下运行并断言输出不变、rc 0、`after_collect==base_objects==57`（`leaked=0`）、`timer_len==0`、`ready_len==0`、`loop_active==0`（G-ASY-01）；由 Python runner 驱动（+4 checks） |

## 4. 事件循环语义（本轮独立新覆盖）

以下程序级结果均由本轮 INDEPENDENT runner 实跑断言（逐字节）：

| 场景（fixture） | 契约期望 | 实测 |
|---|---|---|
| `t5_timer_order`（L=30ms, E/X=10ms 同 deadline, Z=sleep(0), main yield_now） | 同 deadline 创建序；到期 timer 只在循环顶入 FIFO 尾、不抢占就绪任务；sleep(0) 在下一轮顶提升 | `M0 L1 E1 X1 Z1 M1 Z2 E2 X2 L2`（两跑一致） |
| `t5_sample_yield`（§6.7 样例 A） | A1 B1 M A2 B2 | 一致，两跑一致 |
| `t5_await_flow` | await 结果用于实参/数组/条件/链式 `await await nest(1)`；已完成任务重复 await 幂等 | `consume 8 5` / `[5, 7] 1 10 5 5` |
| `t5_await_finally_return` | `return 41` 的值在 finally 内跨 await 保留 | `fin1 fin2 v 41` |
| `t5_await_chain` | await 目标 raise → 沿途 finally（含 finally 内 await）→ except 收到同一异常 → 裸 raise 继续传播 | `b-fin b-fin2 caught boom outer boom after`，rc 0 |
| `t5_await_repeat_failure` | 失败 Task 可重复 await，每次在 await 点重抛（同 message） | `first same second same end` |
| `t5_uncaught_across_await` | 未捕获异常跨 await：先执行 finally，保留之前 stdout；rc 1；stderr 为既有 Uncaught 块（无 Traceback） | stdout `before cleanup`；stderr `Uncaught ValueError: async boom\n  at main$async:0`；rc 1 |
| `t5_spawn_states` | 重复 spawn（READY/终态/TIMED/IMMEDIATE 第二次）都抛可捕获 TypeError，任务状态不受影响 | `dup worker-start worker-end after-done timed immediate-twice end` |
| `t5_lazy_identity` | 调用惰性（body 不跑）；每调用新 Task；`a==a` true、`a==b` false；print `<task>`、数组内 `<task>`；spawn 保存变量后只启动一次 | `false true <task> [<task>, <task>] spawned never-ran true done` |
| `t5_drain_sync_main`（sync main 无 await） | spawn 的 late/bad 后台 + 一个从未启动的 PENDING 任务：main 后 drain 到 FIFO+timer 空；后台失败静默；PENDING 被忽略 | `main-done late`，rc 0，stderr 空（无 `PENDING-RAN`） |
| `t5_main_fail_no_drain` | main（被 adopt 的 body）FAILED → 立即返回、不 drain 后台 timer | stdout `before-raise`，rc 1，无 `BG-RAN` |
| `t5_deadlock_cycle` / `t5_deadlock_self` | await 环/自等待 → exit 5，`runtime error deadlock at main$async:0`（最后 await 单元） | 完全一致，stdout 空 |
| `t5_yield_forever` / `t5_yield_pair_forever` / `t5_sleep0_forever` | `--max-steps 200/500/300` 下无限 `await yield_now()` / 两任务互 yield / 无限 `await sleep(0)` 均在有限时间以 `step-limit` exit 5 结束，不挂起、不漂移 | 三者 rc 5、stdout 空、stderr `jadeer-vm: runtime error step-limit at <fn>$async:0`，两跑一致；用时均 < 1 s |
| `t5_negative_sleep` | 负值夹到 0，完成并继续 | `neg-ok zero-ok`，rc 0 |
| `t5_dispatch_coroutines` | 协程可经 abstract base / interface / trait / static / super 动态分派（wrapper 占动态槽） | `11 21 9 4 2 2` |
| `t5_generic_task` | 泛型协程函数/泛型类方法实例化后仍是协程 | `5 7 11` |
| `t5_gc_churn` | 见 §3.1；正常 / 强制 GC 两次输出相同 | `dup-caught w 1 w 2 w 3 fin 5 finv 7 main-done w-end 1 39 w-end 2 39 w-end 3 39`，三个环境一致 |
| `t5_entry_worker` | `--entry <协程>` adopt；main 不跑 | worker-start/end，rc 0 |
| `t5_sync_old` | 旧编译器镜像在新 runtime 行为不变；同步 `.jbc` 逐字节相同 | rc 0 `old-sync-ok 6`，`same=True` |

## 5. 契约矩阵逐项状态（§10）

状态口径：PASS = 本轮 fresh 构建后实跑通过；SKIP 仅 §10.6 允许类别（§6）。

### 5.1 编译器 / sema / emitter（C-ASY-01..15）

| ID | 状态 | 证据 |
|---|---|---|
| C-ASY-01..12 | PASS | `run_async_tests.py` 25 checks：9 单文件正例（imports/aliases、coroutine basic、await expressions、std types、async contracts、generic、placement skips、bytecode shape、spawn shape）+ 1 项目正例 + 13 负例（逐项精确 (code,line) 多重集）；t5 独立 10 个 check 负例（7 新码 + unresolved import + import module + TypeArgumentCount）复核 |
| C-ASY-13 | PASS | gate 字节码形状 + t5 独立 JBC reader 的 wrapper/body/JO_AWAIT 断言（§3.2） |
| C-ASY-14 | PASS | gate baseline 34 checks：9 个旧同步夹具 old/new `.jbc` 逐字节一致；t5 `t5_sync_old` old/new `.jbc` 亦逐字节一致 |
| C-ASY-15 | PASS | gate 对同一负例两次 `--diagnostics-json` 逐字节相等；t5 对 10 个独立负例各两次 stderr + JSON 文件相等 |

### 5.2 运行时（R-ASY-01..24）与 GC（G-ASY-01..08）

- t3 的 `test_async_event_loop.c` 在 fresh 重建后重跑 **exit 0**（`all async event loop runtime tests passed`），
  覆盖 R-ASY-01..24 与 G-ASY-01..08（`run_order_scenario(stress=true)` 是 G-ASY-01 的 stress 子场景）。
- t5 独立 C harness 另覆盖 R-ASY-01、02（TIMED start）、03（helper 零步完成/结果/无时钟）、08、17、18、19、24
  与 G-ASY-02/05/07（timer roots、扩容、churn、基准计数）；**G-ASY-01** 由 t5 的 C harness argv 模式
  在 `j_gc_set_stress(true)` 下完整跑 `t5_gc_churn` 程序独立覆盖（§3.1 T5-G-03，leaked=0）；t5 独立程序级
  覆盖 R-ASY-04/05/06/07/08/09/10/11/12/13/15/20/23（见 §4 表）。R-ASY-14（内部错误不可捕获/不跑 finally）、
  16（静默死锁）、21（重入 abort）、22（*out 总表）与 G-ASY-03/04/06/08 的若干白盒条件由 t3 定向白盒测试覆盖
  （本轮重跑 exit 0，t5 未独立重写这些项）。
- 结论：**R-ASY-01..24、G-ASY-01..08 全部 PASS**（不是每一项都由 t5 独立重写；标注如上）。

### 5.3 端到端 CLI（E-ASY-01..12）

| ID | 状态 | 证据 |
|---|---|---|
| E-ASY-01 | PASS | `examples/async_hello.jde` → `hello jadeer\n`，rc 0，stderr 空（`jadeer run` 与 `jadeer-vm` 同字节）；e2e 60 checks 同判 |
| E-ASY-02 | PASS | `examples/async_event_loop.jde` → `A1 B1 T1 M T2 B2 A2`；`t5_timer_order`/`t5_sample_yield` 另证；两次运行一致 |
| E-ASY-03 | PASS | `t5_uncaught_across_await`：rc 1，stdout 保留（含 finally 输出），stderr Uncaught 块 + `at ...`，无 Traceback；`jadeer run` 与 VM 一致 |
| E-ASY-04 | PASS | 两个 deadlock fixture：rc 5，stdout 空，`jadeer-vm: runtime error deadlock at main$async:0\n`，run 与 VM 一致 |
| E-ASY-05 | PASS | 三个 step-limit fixture：`--max-steps` 200/500/300 → rc 5，stdout 空，`step-limit` 诊断，不挂起（runner 30 s 超时未触发） |
| E-ASY-06 | PASS | `t5_spawn_states`（捕获后继续 rc 0）；e2e 60 checks 另覆盖未捕获重复 spawn（rc 1 TypeError）与 TIMED spawn |
| E-ASY-07 | PASS | `t5_drain_sync_main`（后台失败静默、late timer 在 drain 输出）；e2e 同判 |
| E-ASY-08 | PASS | 独立 runner 对 18 个无需 VM 选项的用例逐一比对 `jadeer run` 与直接 `jadeer-vm` 的 rc/stdout/stderr 完全相同；e2e 另比；`--entry` 用例两类入口一致 |
| E-ASY-09 | PASS | ctest 48/48（含 `test_jadeer_cli`、`test_jadeer_cli_integration`、`test_vm_runner`）；14 个 compiler fixture runner 582 通过项；旧镜像/同步 `.jbc` 字节相同（C-ASY-14） |
| E-ASY-10 | PASS（附 O-1 文字偏差） | 7 个新诊断码各至少一例，经 `jadeer check` 实际渲染 `error[sema:Code]` + span(行:列)，rc 4、不执行、stderr/JSON 确定；与契约该行 "exit 1 / semantic[Code] / 源行+caret" 的措辞不一致 → 见 §7 O-1 |
| E-ASY-11 | PASS | 旧 stage0 编译器产出的同步 `.jbc` 在新 runtime 行为不变且与新编译器产物字节相同（`T5-OLD`）；旧 runtime 跑新 async 镜像的反向不适用（旧 runtime 无 `async.*` builtin，契约明示不要求跑通） |
| E-ASY-12 | PASS | `--no-builtins` + async 镜像 → rc 3，stdout 空，stderr `missing builtin` + `cannot load module`；e2e E-ASY-12 同判；同步无 async 镜像的旧行为未变（`test_vm_runner` 等 ctest） |

### 5.4 迁移 / 回归（MIG-01/02、REG-01..05）

| ID | 状态 | 证据 |
|---|---|---|
| MIG-01 | PASS | t5 独立 C harness `_Static_assert` + 运行时断言（200/176/184/192/`JT_TIMED==7`），t3 套件同 |
| MIG-02 | PASS | 行 149..152 逐字段断言 + id 1/148 抽检（t5 C harness）；`test_host_builtins` 全表 152 行在 ctest 中通过 |
| REG-01 | PASS | 根 ctest **48/48**（267.77 s） |
| REG-02 | PASS | 14 个既有 compiler fixtures runner 全 exit 0，通过数 582（见下表） |
| REG-03 | PASS | 独立白盒 65/65 + host-builtins 4/4 + vm-runner 5/5（重建后）；`test_jadeer_cli*`、`test_vm_runner` 在 ctest 中通过；async gate baseline 34 |
| REG-04 | PASS | fresh 自举（独立输出目录）stage1=stage2=stage3=`6FE0EF68…0304`，`fixed_point: TRUE`，validate exit 0；现有 `build/selfhost` 三份同 hash（§1 T10/T11） |
| REG-05 | PASS | 同 E-ASY-11（`T5-OLD`，`same=True`） |

REG-02 明细（runner → 通过项数；全部 exit 0；日志 `build/t5-regression/*.log`）：

| runner | 通过数 | runner | 通过数 |
|---|---|---|---|
| call_t2 | 23 fixtures | call_t3 | 11 fixtures（+5 extra checks） |
| call_t8 | 12 probes | exc_t2 | 26 |
| exc_t3 | 45 checks | gen_t2 | 46 |
| gen_t3 | 39 | is_narrow_t10 | 5 |
| match_t2 | 76 | match_t3 | 12 |
| oop | 144 | signal | 38 |
| with_t2 | 90 | with_t3 | 15 |

（合计按各 runner 自报的通过数 = 582；signal runner 以本轮 `stage1.jbc` 作候选编译器镜像。）

## 6. 跳过项（契约 §10.6 允许，逐条列出）

1. `docs-site/**` 构建/测试；`lsp/**`、`tests/lsp-independent/**`、`tests/vscode-toolkit*/**`、`src/vscode/**`
   （LSP/VS Code 独立套件）——本轮未运行（与 async 无关）。
2. Rust oracle 全套 `cargo test/fmt/clippy` 与 Rust 8B 对照套件——未运行（native v1 门禁不依赖；本轮除
   既有 runner 默认的 oracle 路径外未新增 oracle 运行）。
3. `benchmark/**`、性能基线/吞吐对比——未运行（正确性门禁优先）。
4. v1 非目标：`await sig`、协程 signal handler、`CancelledError` 预置类/用户取消 API、超时/任务组、
   网络/异步 IO、真实挂钟 sleep 时长断言、`is/as Task[...]`、lambda 内 await、变参协程——不作为验收项
   （其中部分在本轮负例中被验证为拒绝）。
5. POSIX-host 分支与 ASan/sanitizer 长跑——未运行（Windows x64 Release 验收；未做）。
6. 与 async 无关且历史上可跳过的长程外部 IO/平台测试——**无**（root ctest 48/48 全部实跑，含 221.6 s 的
   `test_rtf_fs_ext`；三个独立套件也全部实跑）。
7. host builtin 全表在 `--no-builtins` 等边缘组合上的穷尽组合测试——未做（只做契约要求的代表例：
   `--no-builtins` async 镜像 rc3、旧同步行为由 ctest 的既有 runner 覆盖）。

## 7. 发现 / 与契约文字的偏差

### O-1（非阻塞，交 t6 裁决）E-ASY-10 的「exit 1 / semantic[Code] / 源行 + caret」与既有 CLI 契约不一致

- 冻结契约 E-ASY-10 文字：`jadeer check` 负例「exit 1、`semantic[Code]` + 源行 + caret、不执行」。
- 实际（且既有 `docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md` §4/§8 冻结）：
  - `jadeer check <neg.jde>` **exit 4**（编译失败；`run` 才是 0/1/5 映射）；
  - stderr 人类模式为 `path:line:col: error[sema:<Code>]: <message>` + 末行
    `jadeer: compilation failed: N error(s), 0 warning(s)`；**没有**源码行与 caret；
  - `--json` / `--diagnostics-json` 提供结构化 JSON（severity/phase/code/message/span:startLine/startColumn…），
    没有 caret 文本。
- 本轮实测：10 个 t5 负例全部按既有 CLI 契约 rc 4、`error[sema:<Code>]`、span 行:列正确（例：
  `...t5_check_await_placement.jde:4:21: error[sema:InvalidAwaitPlacement]...`），两次运行 stderr/JSON 逐字节一致，
  程序未执行。async gate 25 checks 也全部通过（其 runner 对负例只要求 rc != 0 + (code,line) 多重集 + 确定性）。
- 结论：这是 t1 契约文字与既有 CLI 诊断契约（以及既有 CLI 实现）的冲突，**不是** t2 emit/sema 或 t7 引入的
  行为回归；`semantic[Code]`/caret 看起来是 Rust oracle/LSP 风格措辞。建议 t6 将其记为契约文字 erratum，
  以既有 CLI 诊断契约为准；否则 E-ASY-10 的字面验收永远无法在不破坏既有 CLI 契约的前提下满足。
  t5 对 E-ASY-10 给 PASS 限于功能面（7 新码渲染/定位/确定性/不执行），文字面偏差如实列此。

### 无其它缺陷

- 未发现事件循环顺序、await 异常/finally、timer 排序、虚拟时钟、spawn 状态机、`--entry` adopt、
  `--no-builtins`、旧镜像兼容、布局计数、GC roots 或固定点方面的失败。

## 8. 已知限制与残余风险

1. **v1 已知限制（契约 §12.2，非缺陷）**：无真实时间 `sleep`（`std.time.*` 仍是真实时钟，不与虚拟时钟联动）；
   无 `await sig`/`CancelledError`/取消/超时/任务组/异步 IO；无 `is/as Task[...]`；lambda 内不可 await；
   变参协程不允许；协程调用惰性（与 oracle 8B 同步启动不同）；无行表时协程合成 body 的错误位置显示
   `main$async:0`（如 `t5_uncaught_across_await`；同一夹具中直接位于 main body 的 raise 可显示正确行号 13）。
2. **独立验证覆盖的边界**：R-ASY-14/16/21/22 与 G-ASY-03/04/06/08 的若干白盒条件本轮由 t3 的
   `test_async_event_loop` 覆盖并重跑（exit 0），t5 未逐项独立重写；t5 新增 C harness 独立覆盖
   布局/计数、timer 顺序/虚拟时钟/cancel、immediate 零步、GC timer-root/扩容/churn（§3.3）与
   G-ASY-01 的 stress 全场景（T5-G-03）。
   程序级 step-limit 用 `--max-steps` CLI；宿主 `j_async_run_main` 的 `*out`/静默死锁等由 t3 白盒覆盖。
3. **GC stress**：程序级的「真正每分配即 collect」只能经 C 的 `j_gc_set_stress(true)`（t3 的
   `run_order_scenario(stress=true)` 已做）；t5 程序级用 `JADEER_GC_THRESHOLD=1`/`JADEER_GC_BYTES=1`
   强制自动 GC（`gc collections=6 auto=6`）作补充，不宣称等价于 stress。
4. **平台/配置**：仅 Windows x64 Release（`JADEER_GC_REUSE=ON`）；未跑 Debug、ASan、POSIX。未跑
   benchmark/性能量化（虚拟时间仅证「不真实等待」：3,000,000 ms 虚拟 → 13 ms 挂钟）。
5. **构建环境**：本机 `cmake/ctest` 不在 PATH，依赖 VS 安装路径；`scripts/t5-async-independent-verify.ps1`
   用 `vswhere` 定位 vcvars，需要本机有 VS 2022 + Python 3。手工构建 C harness 需 `/MD` 以匹配主构建 CRT。
6. **自举**：本轮 fresh 自举以 `build/async-t2-stage0.jbc`（t2 的 pre-async stage0 编译器镜像）作为 old
   compiler，在独立目录 `build/t5-selfhost/` 重放，得到与现有 `build/selfhost` 相同的哈希
   `6FE0EF68…0304`；t7 仍可/应按其流程在 `build/selfhost` 重做并写最终日志。本轮未覆盖
   「从 Rust oracle 直接编译 compiler/src 得 stage0」的路线（该路线不在 t5 的 Windows x64 门禁内）。
7. **契约文字**：O-1 的 E-ASY-10 措辞需 t6 记录 erratum；不影响实现与既有测试。

## 9. t5 changedPaths（仅新增，无生产源码修改）

| 路径 | 说明 |
|---|---|
| `runtime-native/tests/async-independent/` | 新增：33 个 `.jde`（23 个正例程序 + 10 个 check 负例）、1 个 C harness、README、`t5_async_runtime_independent.c`（739 checks）、`README.md` |
| `scripts/t5-async-independent-verify.py` | 新增：独立程序级 runner（288 checks；自带 JBC v3 reader；负例/JSON/runtime 等价/旧镜像/形状/G-ASY-01 stress 全场景） |
| `scripts/t5-async-independent-verify.ps1` | 新增：vswhere→vcvars→cl 编译并运行 C harness，再调用 Python runner |
| `docs/JADEER_ASYNC_EVENT_LOOP_VERIFICATION_REPORT_2026-12-26.md` | 新增：本报告 |
| `runtime-native/ASYNC_EVENT_LOOP_VERIFICATION_REPORT_2026-12-26.md` | 新增：本报告的同内容副本（契约 §11.4 指定路径） |

未改：`compiler/src/**`、`runtime-native/src/**`、`runtime-native/include/**`、`runtime-native/CMakeLists.txt`、
`runtime-native/tools/**`、既有测试文件、`examples/**`、`build/selfhost/**`。`build/**` 下的日志/独立
产物（`build/t5-*`）是验证证据，不是交付源码改动。
