# Jadeer native async/await + 单线程协作式事件循环 — t7 最终集成报告（2026-12-26）

> 任务：`t7`（最终集成：固定点重建、async 事件循环复测与文档） · 成员：architect · attempt `b7b83c74-d23c-4775-83d3-b739208e5272`
> 前置：t6 最终审核 **verdict = PASS**（无阻塞 findings；`docs/JADEER_ASYNC_EVENT_LOOP_FINAL_REVIEW_2026-12-26.md`），并已登记 E-1/E-2 两条 append-only erratum（契约 `## 附录 E`）。
> 结论：**t7 PASS**。fresh 自举 `stage1 == stage2 == stage3` 成立（`6FE0EF68FF9AC6AC9EE006CAD35B0D6EFA7B692C7478C82E9F0F788BDDED0304` / 1,398,364 B），validate 全过；关键定向与全量回归 fresh 复跑通过；t6 记录的文档 nit 已清理；无未批准改动。**未执行任何 git commit / push / 远程操作。**
> 范围声明：本任务只做集成、复测、固定点产物更新与文档；**没有改任何 runtime / compiler / 测试源码、契约正文或 SPEC**。

---

## 0. 一眼看懂（t7 终态）

| 项 | 终态 |
|---|---|
| 最终固定点 | `1,398,364 B` / `6FE0EF68FF9AC6AC9EE006CAD35B0D6EFA7B692C7478C82E9F0F788BDDED0304`；stage1 = stage2 = stage3 逐字节相同 |
| 固定点来源 | t7 **fresh** 三阶段自举：`build/async-t2-stage0.jbc`（旧编译器种子 `0E0D659E…C0880`）→ stage1 → stage2 → stage3；103.4 s，exit 0（`build/t7-integration/selfhost-bootstrap.log`） |
| validate | `jadeer-jbc validate` 对 `build/selfhost/stage{1,2,3}.jbc` 全部 `valid`，exit 0 |
| 全量回归 | root `ctest` **48/48 passed**（255.48 s，`build/t7-integration/ctest.log`） |
| 编译器 async 门禁 | 默认 **25 checks PASS**；带旧镜像基线 **34 checks PASS**（9 个旧同步夹具 `.jbc` 仍逐字节相同；含 t8 spawn 形状断言） |
| 定向运行时/CLI | `test_async_event_loop` exit 0；`test_async_cli_e2e` **60 checks** exit 0 |
| 独立验证（t5 资产，本轮 fresh 重跑） | C harness **739 checks**、Python runner **288 checks** 全 PASS（workdir `build/t7-integration/t5-verify`） |
| examples | `jadeer run examples/async_hello.jde` → `hello jadeer`；`examples/async_event_loop.jde` → `A1 B1 T1 M T2 B2 A2`（均 exit 0） |
| 文档 | t6 nit 清理（语言指南 4 处历史残句、README 旧 sizeof 注解）；T2/T3/T8 总结状态同步；新增本报告与镜像 |
| git | 未 commit / 未 push（提交建议见 §7.3） |

---

## 1. 任务链 t1–t8 总览（最终状态）

| 任务 | 角色 | 最终状态 | 产物摘要 |
|---|---|---|---|
| t1 | architect（契约） | **完成/PASS** | `docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md`（154,519 B；冻结语言/编译/字节码/ABI/运行时/GC/CLI/测试矩阵；后继 t6 仅在文末 append-only 追加 Appendix E） |
| t2 | compiler-dev（编译器） | **完成/PASS** | parser `AwaitExpr`/`parse_await`、`std.async` import 例外；sema `is_coroutine`/`Task[R]`/7 诊断；HIR/lower/link；emitter wrapper+`$async` body、`JO_AWAIT`、spawn guard；`docs/JADEER_ASYNC_EVENT_LOOP_COMPILER_T2_REPORT_2026-12-26.md` |
| t3 | runtime-dev（运行时） | **完成/PASS** | `JTask` kind/`JT_TIMED`/timer 队列/虚拟时钟/helper 零步完成/`j_async_run_main`/全局步数/GC roots/host builtins 149..152；`docs/JADEER_ASYNC_EVENT_LOOP_RUNTIME_T3_REPORT_2026-12-26.md` |
| t8（插入修复） | compiler-dev | **完成/PASS** | emitter `HirAsyncSpawnExpr` 先压 `async.try_start` callee 再压实参（`[callee][args]` 约定）；`pos_spawn_shape` 门禁；固定点 `6FE0EF68…DED0304`；`compiler/ASYNC_SPAWN_ORDER_FIX_REPORT_2026-12-26.md` |
| t4 | runtime-dev（API/CLI） | **完成/PASS** | `vm_runner` 入口 `j_vm_run → j_async_run_main`；`test_async_cli_e2e`（60 checks）；`examples/async_hello.jde`、`examples/async_event_loop.jde`；语言指南 §21/README async 节；`docs/JADEER_ASYNC_EVENT_LOOP_API_REPORT_2026-12-26.md` |
| t5 | verifier（独立验证） | **完成/PASS** | 独立 fixtures（`runtime-native/tests/async-independent/`，33 `.jde` + C harness）、`scripts/t5-async-independent-verify{.py,.ps1}`；`docs/JADEER_ASYNC_EVENT_LOOP_VERIFICATION_REPORT_2026-12-26.md`；O-1 由 t6 E-1 裁决 |
| t6 | reviewer（审核） | **完成/PASS** | verdict=pass、无阻塞 findings；E-1/E-2（append-only Appendix E）；文档 nit 交 t7；`docs/JADEER_ASYNC_EVENT_LOOP_FINAL_REVIEW_2026-12-26.md` |
| t7 | architect（本报告） | **完成/PASS** | fresh 自举/固定点/logs、validate、复测、文档清理、本报告；**无生产源码改动** |

依赖链 `t1 → t2 → t3 → t4 → t5 → t6 → t7`（t8 为 t3 发现 emitter 顺序 bug 后插入、t4 与其余任务共享修复后镜像）。

---

## 2. 最终固定点（fresh 自举重放）

### 2.1 命令与结果

```powershell
# 仓库根 S:\jadeer；脚本不改源码，只写 -OutDir
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/selfhost-bootstrap.ps1 `
  -OutDir build/t7-integration/selfhost `
  -Stage0Jbc build/async-t2-stage0.jbc `
  -Vm build/Release/jadeer-vm.exe
```

- **exit = 0**，耗时 **103.4 s**（`build/t7-integration/selfhost-bootstrap.exit.txt`；完整 stdout/stderr 在 `build/t7-integration/selfhost-bootstrap.log`）。
- 三阶段均为 `compiler/src/main.jde`：`chars 15025 tokens 2576 errors 0; comments 20; SEMA: diagnostics 0; JBC: ... modules 19 functions 947 classes 242 enums 10 entry main`。
- 种子 stage0（旧 async 前镜像，未修改）：`build/async-t2-stage0.jbc`，1,372,098 B，`0e0d659e99bd2a0e8353605cefc29206a5d72cdb54068dd580a4ceb0389c0880`。stage0→stage1 由该镜像经 `jadeer-vm` 编译当前 `compiler/src` 得到；因此不是仅"自比较已有 stage1"的循环论证。

### 2.2 固定点哈希（fresh，三份独立构建）

| 阶段 | 产生方式 | 字节数 | SHA-256 |
|---|---|---|---|
| stage1 | stage0 jbc → 当前 compiler/src | 1,398,364 | `6FE0EF68FF9AC6AC9EE006CAD35B0D6EFA7B692C7478C82E9F0F788BDDED0304` |
| stage2 | stage1 jbc → 当前 compiler/src | 1,398,364 | `6FE0EF68FF9AC6AC9EE006CAD35B0D6EFA7B692C7478C82E9F0F788BDDED0304` |
| stage3 | stage2 jbc → 当前 compiler/src | 1,398,364 | `6FE0EF68FF9AC6AC9EE006CAD35B0D6EFA7B692C7478C82E9F0F788BDDED0304` |

`fixed_point: TRUE`（stage2 与 stage3 逐字节比较）。与 t5 独立目录重放、t6 复核、t8 修复后安装值一致（`6FE0EF68…DED0304` / 1,398,364 B）。

### 2.3 validate

`build/Release/jadeer-jbc.exe validate build\selfhost\stage{1,2,3}.jbc`：三份都输出 `valid` 且 exit 0（`build/selfhost/logs/validate.log`；fresh outdir 的 validate 在 `build/t7-integration/validate.log`）。

### 2.4 已安装产物与历史保留（`build/selfhost/`）

| 路径 | t7 处置 |
|---|---|
| `build/selfhost/stage1.jbc` / `stage2.jbc` / `stage3.jbc` | 由 fresh t7 outdir 覆盖安装（内容哈希同上一轮工作值 6FE0…；字节数 1,398,364） |
| `build/selfhost/fixpoint.txt` | 更新为 fresh 结果（stage2/stage3 1,398,364 B / `6fe0ef68…d0304` / `fixed_point: TRUE`） |
| `build/selfhost/logs/fixedpoint.log` | 更新为 t7 fresh bootstrap 完整日志（4,256 B） |
| `build/selfhost/logs/stage{1,2,3}.build.log` | 更新为 t7 fresh 各阶段编译日志（472 B each） |
| `build/selfhost/logs/validate.log` | 更新为 t7 validate 结果（3×valid + exit=0） |
| `build/selfhost/logs/fixedpoint-summary.txt` | 重写为 t7 最终固定点摘要（含种子/历史/哈希/命令/耗时/归档位置） |
| `build/selfhost/logs/superseded-t8-2026-12-26/` | **归档保留** t7 之前的旧日志（t8-final boot 时期的 0E0D… 旧固定点记录：fixedpoint.log / fixedpoint-summary.txt / stage*.build.log / validate.log） |
| `build/selfhost/logs/pre-v3-2026-12-26/` | 既有 pre-v3 历史归档（t7 未动） |
| `build/t7-integration/**` | t7 证据（bootstrap 输出、日志、t5 验证 workdir 等）；非交付源码 |

**历史链**：pre-async 固定点 `0E0D659E…C0880`（1,372,098 B）被 async v1 批次取代为 `6FE0EF68…DED0304`（1,398,364 B）；t7 的 fresh 重放再次确认后者。旧日志已归档而非删除。

### 2.5 工具链二进制（本轮实际测试所用）

`build/Release/jadeer.exe`（77,312 B，SHA-256 `852C08113DAE1693842333D8526FAC073867DCDE25D71EE0872522DFBBAE7D02`）、`jadeer-vm.exe`（298,496 B，`1486070B6444A6C46587165555BED9DD805C925C1ED00C7DFB1CC53BF1F14BFE`）、`jadeer-jbc.exe`（291,328 B，`16E4B27F495953507FBE89885738398A3492B73E9A76716AC52F96E625E1A932`），均为 2026-12-26 22:35 构建（晚于所有源码最新 mtime 22:09）。t7 未改源码；`cmake --build build --config Release --target jadeer jadeer-vm jadeer-jbc` 增量构建 exit 0（`build/t7-integration/incremental-build.log`；产物时间戳/哈希不变）。t7 未重做 clean rebuild——t5 已做 clean-first 全量重建（99 s），t6/t7 仅做增量化与复测。

---

## 3. t7 复测结果（全部本轮 fresh 实跑，exit 0）

证据目录：`build/t7-integration/`（下列日志均为此目录下文件）。

| # | 命令（仓库根，摘要） | 结果 | 证据 |
|---|---|---|---|
| 1 | `scripts/selfhost-bootstrap.ps1 -OutDir build/t7-integration/selfhost -Stage0Jbc build/async-t2-stage0.jbc -Vm build/Release/jadeer-vm.exe` | exit 0；103.4 s；stage1=2=3 6FE0…；fixed_point TRUE | `selfhost-bootstrap.log`、`selfhost-bootstrap.exit.txt`、`selfhost/fixpoint.txt` |
| 2 | `jadeer-jbc validate` × 3（fresh outdir / 安装后 build/selfhost） | 3× `valid`，exit 0 | `validate.log`、`build/selfhost/logs/validate.log` |
| 3 | `cmake --build build --config Release --target jadeer jadeer-vm jadeer-jbc`（增量） | exit 0；无源码改动；产物未变 | `incremental-build.log` |
| 4 | ctest（`C:\Users\17359\.espressif\tools\cmake\3.30.2\bin\ctest.exe --test-dir build -C Release --output-on-failure`） | **48/48 passed**，0 failed；255.48 s | `ctest.log`、`ctest.exit.txt` |
| 5 | `python compiler/fixtures/async_t1_tests/run_async_tests.py`（默认 `build/selfhost/stage1.jbc`） | `ASYNC T1 COMPILER GATE: PASS (25 checks)` | `gate-default.log` |
| 6 | 同上，`--stage1 build/selfhost/stage1.jbc --baseline-stage1 build/async-t2-stage0.jbc` | `PASS (34 checks)`（含 9 个旧同步夹具 `.jbc` 逐字节一致） | `gate-baseline.log` |
| 7 | `build/Release/test_async_event_loop.exe` | exit 0；`all async event loop runtime tests passed`（R-ASY-01..24、G-ASY-02..08） | `test_async_event_loop.log` |
| 8 | `build/Release/test_async_cli_e2e.exe build/Release/jadeer.exe build/Release/jadeer-vm.exe` | exit 0；`all 60 checks passed`（E-ASY-01..08/12、coroutine --entry、--no-builtins、lazy Task/`<task>`、负 sleep） | `test_async_cli_e2e.log` |
| 9 | `scripts/t5-async-independent-verify.ps1 -WorkDir build/t7-integration/t5-verify` | exit 0；11.1 s；C harness **739 checks**、Python runner **288 checks** 全 PASS | `t5-independent-verify.log`、`t5-verify/t5-independent.log` |
| 10 | `jadeer run examples/async_hello.jde` | exit 0；stdout = `hello jadeer` | `example-async-hello.log` |
| 11 | `jadeer run examples/async_event_loop.jde` | exit 0；stdout = `A1 B1 T1 M T2 B2 A2`（逐行） | `example-async-event-loop.log` |
| 12 | 现有固定点复核：`Get-FileHash build/selfhost/stage{1,2,3}.jbc`；`jadeer-jbc validate build/selfhost/stage1.jbc` | 三份 6FE0…/1,398,364 B；valid exit 0 | `build/selfhost/fixpoint.txt`、`logs/validate.log` |

补充说明：

- **ctest 48/48** 覆盖：既有 GC/values/bigint/collections/objects/callable/vm/exceptions*/tasks/suspend/platform/vm_v3/bytecode/closures/signal/runtime-foundations/std/host-builtins 套件 + t3 的 `test_async_event_loop`（#17）+ t4 的 `test_async_cli_e2e`（#36）。`ctest.log` 中 `100% tests passed, 0 tests failed out of 48`。
- **t5 独立验证**本次由 t7 在**新的 workdir** 重建 C harness 并 fresh 运行；日志含 `t5 independent async runtime: all 739 checks passed`、`T5 INDEPENDENT VERIFY: PASS (288 checks)`、`T5-OLD old-image compatibility + sync byte-identity (same=True)`、`T5-G-03 … j_gc_set_stress(true)`、`T5-SHAPE` 形状断言。独立验证依赖的 `build/Release/jadeer*.exe`、`build/selfhost/stage1.jbc` 为本报告 §2 的同一组产物。
- **examples 输出**与 t4/t5/t6 记录逐字节一致；虚拟时间 timer 示例无真实等待。
- `test_async_event_loop`、`test_async_cli_e2e` 与 examples 在**增量构建之后**又各跑了一遍，结果同上（日志被最终一次覆盖，内容见上表）；async gate 与 t5 独立验证在增量构建之前运行（源码/二进制未变，构建仅确认 up-to-date，时间戳/哈希不变）。

### 3.1 跳过项（契约 §10.6 允许；与 t5/t6 一致，本轮不加码）

1. `docs-site/**` 构建/测试；LSP/VS Code 独立套件（`lsp/**`、`tests/lsp-independent/**`、`tests/vscode-toolkit*/**`、`src/vscode/**`）。
2. Rust oracle 全套 `cargo test/fmt/clippy`（`runtime/` 未改；不属于 native v1 门禁）。
3. `benchmark/**`、性能基线/吞吐对比（本轮不做性能结论）。
4. v1 非目标对应测试：`await sig`/协程 signal handler、`CancelledError`/语言级取消/超时/任务组、真实挂钟 sleep 时长断言、`is/as Task[...]`、lambda 内 await、变参协程等。
5. 可选 POSIX-host 分支、Debug/ASan/sanitizer 运行（本轮仅 Windows x64 Release；t5 曾 clean-first Release 全量构建）。
6. `--no-builtins` 的全表穷尽组合（仅契约代表例：`test_async_cli_e2e` E-ASY-12 已验证 async 镜像在 `--no-builtins` 下 load 失败 exit 3）。
7. 与 async 无关、历史标注可跳过的长程外部 IO/平台测试（本次 root ctest 全跑无此情形）。

**未跳过（硬门禁）**：构建、固定点 fresh 自举、validate、ctest 48/48、async gate 25/34、test_async_event_loop、test_async_cli_e2e、t5 独立 739/288、examples 输出。

---

## 4. v1 交付能力、非目标与已知限制（最终口径）

### 4.1 已交付（native v1）

- **语言**：`Task[T]`（既有类型）、隐式协程（体内含 `await`；`async` 修饰符仅 abstract/interface 无体声明为协程契约）、`await Task[T]`（结果 T；失败重抛、内部错误 `vm_fail`）、`TaskDiscarded`、协程 out/变参限制、覆写/接口/trait 协程性一致。
- **标准库（用户面仅此三项）**：`from std.async import spawn, sleep, yield_now`；`spawn[T](t) -> void`（PENDING→READY，否则可捕获 TypeError）；`sleep(ms) -> Task[void]`（虚拟 timer，创建即 armed，ms 夹紧 0..INT64_MAX）；`yield_now() -> Task[void]`（零步 immediate helper）。
- **编译器**：wrapper（可见名；调 host builtin `async.new_task(body, 全部形参)` 返回 PENDING Task）＋合成 `$async` body（含 `JO_AWAIT 0`）；零新 opcode / 零 validator 规则 / `.jbc` v3 格式零改；旧同步 `.jbc` 字节不变（34-check 基线门禁）。
- **运行时**：`JTaskKind`（BYTECODE/IMMEDIATE/TIMER）、`JTask` 追加 `kind@176/timer_deadline@184/timer_seq@192`（sizeof 200）、`JT_TIMED=7`、`JState.async`、timer 队列 `(deadline,seq)` + 虚拟时钟（仅 ready FIFO 空时跳到最早 deadline）、helper 零步完成、`j_task_await` timer 感知、`j_task_drive` 不推进 timer、TIMED cancel、`j_async_run_main`（入口任务化 → 返回 Task 的 adopt 一次 → 主成功 drain 至 FIFO+timer 空 / 主失败不 drain / 静默死锁 last_error `{DEADLOCK,JV_NULL,0,0}` / 全程序总步数预算在 vm.c 单点扣减）、GC timer 队列无条件 buffer root + drain 期主结果 rooted + `j_rt_free` 释放。
- **host builtins / ABI**：追加 149..152（`async.new_task` variadic、`async.try_start`、`async.sleep`、`async.yield_now`）；`J_HOST_CAP_ASYNC=1u<<13`；计数 148/9/157 → **152/9/161**；`print(task)` → `<task>`。
- **CLI**：`vm_runner` 唯一入口 `j_vm_run → j_async_run_main`；退出码 0/1/5（既有模板）；`--entry` 协程名可 adopt；sync main 也能 spawn 后台任务并 drain；无新 flag。
- **验证资产**：`test_async_event_loop`（t3 白盒）、`test_async_cli_e2e`（t4 端到端 60 checks）、`compiler/fixtures/async_t1_tests`（t2/t8 门禁 25/34）、`runtime-native/tests/async-independent` + `scripts/t5-async-independent-verify.*`（t5 独立 739/288）、`examples/async_hello.jde` / `async_event_loop.jde`。

### 4.2 明确非目标（v1；与契约 §1.2 一致）

线程/真并行/原子/多事件循环；网络/异步 IO/事件循环 IO 就绪源/异步子进程；真实时间 sleep（虚拟时钟；`std.time.*` 仍真实时钟，不联动）；`await sig` / 信号等待者 / 协程 signal handler（signal 仍同步 v1，不耦合 async）；语言级取消 / `CancelledError` 预置类 / 超时 / 任务组 / gather / `await any`；`Task` 成员/方法/反射/序列化/`is/as Task[...]`；lambda 内 await；变参协程；`import std.async` / `std.async.` 限定表达式；真实并行、优先级/抢占、快照跨进程。

### 4.3 已知限制 / 外观问题（接受；已写入语言指南 §21.7、README、t5 报告 §8、t6 报告 §5）

1. **无真实 sleep**：timer 为虚拟时间；`sleep(3,000,000)` 类用例几乎不耗挂钟（t5 实测约 13 ms）。
2. **无 `await sig`**：`await` 操作数为 signal 成员 → `InvalidAwaitTarget`；signal handler 不能是协程。
3. **无 `CancelledError` / 取消 / 超时 / 任务组**：语言无取消入口；C 层 `j_task_cancel` 仍可令任务 CANCELLED（await 者走不可捕获的 `JR_ERR_CANCELLED` 内部错误，不是语言异常）。
4. **无行表函数错误位置显示 `:0`**（E-2）：既有行表策略；有行表处正确（如 `main$async:9`）；协程 body 运行期位置显示合成名 `<name>$async`；异常消息里也可能是合成名。属外观限制，不改 emitter。
5. 协程调用为**惰性**（PENDING；与 oracle 8B 同步启动不同）、`spawn` 接受任意 PENDING（无 fresh 标志）——契约 §1.3 已冻结为 native v1 语义。
6. `await -x` 需括号（oracle 语法），`await x + 1` = `(await x)+1`；`?` 可空 await 需先收窄。
7. 单任务上下文之外的 task 只读查询仅有 C API `j_task_state`（可返回 `JT_TIMED`）；无用户可见 Task 成员。
8. 虚拟时钟只在 `j_async_run_main` / `j_task_await` 内推进；裸 `j_task_drive` 不推进 timer（宿主自管循环时需知）。
9. E-1（t6）：`jadeer check` 对负例按既有 CLI 诊断为 **exit 4**、`path:line:col: error[sema:Code]: msg`（无 caret）；契约 E-ASY-10 的旧措辞以既有 CLI 契约为准，附录 E 已登记。

---

## 5. t7 文档更新（文档一致性清理；不改语义/源码/测试）

依照 t6 审核报告 §3.3 的低严重度 nit：

| 文件 | 位置 | 清理内容 |
|---|---|---|
| `docs/JADEER_LANGUAGE_GUIDE.md` | :7（2026-12-25 历史 signal 注记） | "native 目前无 `await`/`async` 语法" → 标注为 2026-12-25 当时状态，并指到 2026-12-26 async v1（§21）；`await sig`/协程 signal handler 仍非目标 |
| 同上 | :20（2026-12-23 调用语法注记的历史括注） | "§21 async/await/Task/事件循环与 §25 注解/AI 仍未支持" → §21 已由 2026-12-26 async v1 支持；§25 仍为 native 非目标 |
| 同上 | :1776（§22 signal 引言） | "native 目前无 `await`/`async` 语法" → 2026-12-25 当时状态；2026-12-26 起 await/async 已支持（§21），`await sig`/协程 signal handler 仍不支持 |
| 同上 | :1900（§22.8 非目标） | "仅同步：无 async/await/Task/…；native 目前没有 await/async 语法" → 重述为 **signal 仅同步**（无协程 handler/await sig/多等待者）；async/await/Task/spawn/std.async/事件循环/定时器已支持（§21）但与 signal 不耦合 |
| `runtime-native/README.md` | :30（RN-F 历史段） | `sizeof(JTask)==176` 等旧值加"**RN-F 时点数值**"注记，并列当前 `JTaskSnapshot==152 / JTask==200 / JVm==240`，指向下方 async 节与 async 契约（不改旧 RN-F 条目其余内容） |
| `docs/JADEER_ASYNC_T2_T3_T8_SUMMARY_2026-12-26.md` | 顶部 + §5 + 新增 §7 | 顶部加 t7 最终集成更新注记；状态表更新 T4/T5/T6/T7 = 完成；新增 §7 终态摘要（固定点/复测/报告链接）；原 T2/T3/T8 正文保留为历史 |
| `docs/JADEER_LANGUAGE_GUIDE.md` §21 引言、`runtime-native/README.md` async 节 | 引用行 | 追加指向本集成报告的链接（不删改既有契约/报告链接） |
| `docs/JADEER_ASYNC_EVENT_LOOP_INTEGRATION_REPORT_2026-12-26.md` + `runtime-native/ASYNC_EVENT_LOOP_INTEGRATION_REPORT_2026-12-26.md` | 新 | 本报告（docs 为交付路径；runtime-native 为团队既有镜像惯例） |

- **未改**：契约 §0–§12 正文（t6 的 Appendix E 原样保留）、`docs/SPEC.md`、`runtime/**`、`compiler/src/**`、`runtime-native/src/**`、`runtime-native/include/**`、`runtime-native/tools/**`、`runtime-native/tests/**`、`compiler/fixtures/**`、`examples/**`、任何测试。
- 复核：`docs/JADEER_LANGUAGE_GUIDE.md` 与 `runtime-native/README.md` 中已无"native 目前无 await/async / 目前没有 await/async"等**现状断言**（仅保留带有 2026-12-25 时间限定的历史说明）；README 的旧 sizeof 文字均已被同段"RN-F 时点数值 + 当前值"注记取代。

---

## 6. t7 changedPaths（本任务实际改动；未 commit）

| 路径 | 类型 | 说明 |
|---|---|---|
| `docs/JADEER_ASYNC_EVENT_LOOP_INTEGRATION_REPORT_2026-12-26.md` | 新增 | 本报告（交付物） |
| `runtime-native/ASYNC_EVENT_LOOP_INTEGRATION_REPORT_2026-12-26.md` | 新增（镜像） | 同内容副本（团队 t3–t6 镜像惯例） |
| `docs/JADEER_LANGUAGE_GUIDE.md` | 修改（文档文字） | 4 处历史残句清理 + §21 加集成报告链接 |
| `runtime-native/README.md` | 修改（文档文字） | RN-F 旧 sizeof 加历史注记/当前值 + async 节加报告链接 |
| `docs/JADEER_ASYNC_T2_T3_T8_SUMMARY_2026-12-26.md` | 修改（文档状态） | 顶部 t7 注记、§5 状态表补齐、新增 §7 终态摘要 |
| `build/selfhost/stage1.jbc` / `stage2.jbc` / `stage3.jbc` | 重新安装（内容=本轮 fresh 6FE0…；与 t7 前工作区值相同） | fresh 自举产物；与 git HEAD 旧版本不同（HEAD 为更早批次） |
| `build/selfhost/fixpoint.txt` | 更新 | fresh 固定点结果（内容与上轮相同值） |
| `build/selfhost/logs/fixedpoint.log`、`logs/fixedpoint-summary.txt`、`logs/stage{1,2,3}.build.log`、`logs/validate.log` | 更新 | t7 fresh 自举/validate 证据与摘要（取代 t8 旧日志） |
| `build/selfhost/logs/superseded-t8-2026-12-26/**` | 新增（归档） | 保留被取代的旧日志（未删除） |

- `build/t7-integration/**` 为本轮证据目录（bootstrap 输出/日志、t5 verify workdir、gate/ctest 日志、examples 日志）；**非交付源码**，可按仓库习惯不入库（`build/**` 既有跟踪策略由维护者决定）。
- **明确未改**：`runtime-native/src/**`、`runtime-native/include/**`、`runtime-native/tools/**`、`runtime-native/tests/**`、`compiler/src/**`、`compiler/fixtures/**`、`examples/**`、`docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md`（t6 之后未动）、既有契约正文。无未批准语义扩展。

---

## 7. 残余风险与交接 / 提交建议

### 7.1 接受并登记的 erratum（不要求修改实现）

- **E-1**：E-ASY-10 的验收措辞按既有 CLI 诊断契约（`jadeer check` exit 4、`path:line:col: error[sema:Code]: msg`、无 caret；`--json` 结构化 span）。t5 功能面 PASS 维持。
- **E-2**：§12.2 #2 "行号正确" = 沿用既有行表机制（有行表处正确；无行表显示 `:0`）。属外观限制，不改 emitter。

### 7.2 残余风险 / 本轮未独立重跑项

1. 仅 Windows x64 Release：未跑 POSIX-host、Debug、ASan/sanitizer；未做 clean-first 全量重建（t5 已做，t7 只增量确认 + 复用 t5/t6/t7 同一组源码/二进制）。
2. 未跑 `docs-site`、LSP、VS Code、Rust oracle 全套 cargo、`benchmark`（均在契约 §10.6 允许跳过项内）。
3. 性能/内存基线未在本轮测量；v1 以正确性与确定性为先。
4. t5 白盒矩阵中 `R-ASY-14/16/21/22`、`G-ASY-03/04/06/08` 的部分细项由 t3 `test_async_event_loop` 覆盖（t5/t6 报告已如实列出）；t6 的 13 条对抗探针（`build/t6-probes/`，非交付）也未列入本轮复跑。
5. 外观限制（E-2、合成名 `<name>$async`、虚拟时间）与契约 §1.2 非目标为**已接受**的 v1 边界，不是缺陷；若未来扩展取消/await sig/真实时间，需另立契约并处理 `CancelledError`/signal-coupling 设计。
6. 本报告的 fresh 自举基于 stage0=`build/async-t2-stage0.jbc`（旧 async 前镜像）驱动；这是 t5/t6/t7 一贯的三阶段验证路径（stage0→stage1 用旧镜像，stage1→stage2/3 用新镜像）。未直接调用 Rust 参考解释器重做 stage0（`cargo` 属允许跳过项）。

### 7.3 提交建议（**未执行**；由维护者/队长决定）

- 工作区聚集了 t1–t8 + t7 的全部未提交改动（compiler/runtime/docs/tests/examples/build selfhost 等）。建议按团队流程整理为一个功能批次提交（或按契约/编译器/运行时/验证分别提交），提交前 `git status` 复核、剔除 `build/t7-integration/**` 等临时证据（若仓库不跟踪 `build/**` 证据）。建议提交信息示例：
  `feat(async): native async/await, Task, deterministic single-threaded event loop and minimal std.async (contract + compiler + runtime + tests + docs)`
- **不要提交**临时目录 `build/t7-integration/**`、`build/t6-probes/**`（若它们不在交付清单）；`build/selfhost/**` 是否随仓库提交按既有跟踪惯例（当前工作区已跟踪并已被 t7 更新）。
- t7 未执行 `git add` / `commit` / `push` / 分支操作。

### 7.4 交接

- 最终可用状态：固定点 `6FE0EF68…DED0304` / 1,398,364 B / validate 全过；全量 ctest 48/48；async case 全绿；文档一致。
- 报告索引：契约 `docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md`；编译器 t2 `…COMPILER_T2_REPORT…`；运行时 t3 `…RUNTIME_T3_REPORT…`；spawn 修复 t8 `compiler/ASYNC_SPAWN_ORDER_FIX_REPORT_2026-12-26.md`；API/CLI t4 `…API_REPORT…`；独立验证 t5 `…VERIFICATION_REPORT…`；审核 t6 `…FINAL_REVIEW…`；集成 t7 本报告 `…INTEGRATION_REPORT…`；团队总结 `docs/JADEER_ASYNC_T2_T3_T8_SUMMARY_2026-12-26.md`。

---

## 8. 证据索引（t7；`build/t7-integration/`）

```text
build/t7-integration/selfhost-bootstrap.log           # fresh 自举完整 stdout（4,256 B；同 build/selfhost/logs/fixedpoint.log）
build/t7-integration/selfhost-bootstrap.exit.txt      # exit=0 elapsed_s=103.4
build/t7-integration/selfhost/fixpoint.txt            # fixed_point TRUE（stage2/stage3 6FE0…）
build/t7-integration/selfhost/stage{1,2,3}.jbc        # fresh 输出（1,398,364 B ×3，6FE0…）
build/t7-integration/selfhost/stage{1,2,3}.build.log  # 各阶段编译日志
build/t7-integration/validate.log                     # 3×valid（fresh outdir）
build/t7-integration/incremental-build.log            # 增量构建 3 目标 exit 0
build/t7-integration/ctest.log                        # 48/48 passed（255.48 s）
build/t7-integration/ctest.exit.txt                   # ctest exit=0
build/t7-integration/gate-default.log                 # PASS (25 checks)
build/t7-integration/gate-baseline.log                # PASS (34 checks)
build/t7-integration/test_async_event_loop.log        # all async event loop runtime tests passed
build/t7-integration/test_async_cli_e2e.log           # all 60 checks passed
build/t7-integration/t5-independent-verify.log        # C 739 + Python 288 PASS
build/t7-integration/t5-independent-verify.exit.txt   # exit=0 elapsed_s=11
build/t7-integration/t5-verify/**                     # fresh C harness exe/log + Python runner workdir
build/t7-integration/example-async-hello.log          # hello jadeer
build/t7-integration/example-async-event-loop.log     # A1|B1|T1|M|T2|B2|A2
# 已安装固定点/历史归档：
build/selfhost/{stage1,stage2,stage3}.jbc, fixpoint.txt
build/selfhost/logs/{fixedpoint.log,fixedpoint-summary.txt,stage1.build.log,stage2.build.log,stage3.build.log,validate.log}
build/selfhost/logs/superseded-t8-2026-12-26/{...旧日志...}
build/selfhost/logs/pre-v3-2026-12-26/{...既有历史...}
```

*报告结束（t7，2026-12-26）。未执行 git commit / push。*
