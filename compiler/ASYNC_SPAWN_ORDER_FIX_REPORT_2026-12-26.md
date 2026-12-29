# t8 修复报告：spawn 的 `async.try_start` 调用参数顺序（compiler emitter）

- 日期：2026-12-26
- 任务：`t8 — 修复 t2 emitter：spawn 的 async.try_start 调用参数顺序`
- 成员：compiler-dev
- 上游：t2 交付 + 运行时 t3 自测发现（`runtime-dev`）；契约 `docs/JADEER_ASYNC_EVENT_LOOP_CONTRACT_2026-12-26.md` §3.8.4
- 结论：**已修复**。只改 compiler emitter（及 async gate 断言/fixture），**未改 VM/运行时**；旧测试全部保留。

---

## 1. 问题与根因

t2 的 `HirAsyncSpawnExpr` 发射顺序是：

```text
emit_expr(arg)                                   # 先压实参 Task
LOAD_CONST <async.try_start host builtin>
JO_CALL 1
```

而 native VM 的 `JO_CALL n` 栈约定是 `[callee][arg0]...[argn-1]`（`callee_index = stack_len - n - 1`）。
上面顺序得到 `[Task][try_start]`，`CALL 1` 把 **Task 值当 callee** 调用 → `JR_ERR_BAD_TAG`（JResult code 1）。
契约 §3.8.4 的伪代码要求先压 `async.try_start` 再求值实参：

```text
<load host builtin handle "async.try_start">
emit_expr(arg)                 # 仅求值一次
JO_CALL 1
JUMP_IF_TRUE ok
... emit_throw_typeerror_literal(...)
ok: LOAD_NULL
```

复现（runtime-dev `build/t3-e2e` 的 harness + 修复前镜像编译的 `mini1/mini2.jbc`）：

```text
OLD mini2 exit=1  [harness] rc=1 code=1 at ip=4 line=0   fn=main
OLD mini1 exit=1  [harness] rc=1 code=1 at ip=11 line=0  fn=main$async
```

即 `CALL 1` 处 `JR_ERR_BAD_TAG`，与报告一致。

## 2. 修复（唯一生产代码改动）

`compiler/src/bytecode/emitter.jde`，`emit_expr` 的 `HirAsyncSpawnExpr` 分支：

```text
-            self.emit_expr(hasp_arg)
             self.load_const_ref(self.intern_builtin("async.try_start"))
+            self.emit_expr(hasp_arg)
             self.emit_op(0x13, 1)
```

（最终顺序：`LOAD_CONST async.try_start` → `emit_expr(arg)` → `JO_CALL 1` → `JUMP_IF_TRUE` → TypeError 守卫 → `LOAD_NULL`。）
`emit_expr(arg)` 仍只调用一次（在 callee 压栈之后、`CALL` 之前；实参求值抛错时栈上多一个 callee 值由既有异常展开丢弃，语义与契约一致）。
**没有**改 `vm.c`/`task.c`/`host_builtins.c` 来迁就错误顺序；未新增/修改 opcode；`JO_CALL` 约定不变。

`pos_spawn_shape.jde` 的修复后 `main$async`（实参为局部变量 `t`）实测指令序列：

```text
... LOAD_CONST <t 的初始化/co()> ...
LOAD_CONST 1        # const#1 = HOST_BUILTIN async.try_start
LOAD_LOCAL 0        # t
CALL 1
JUMP_IF_TRUE 14     # -> LOAD_NULL（成功路径）
... TypeError 守卫（LOAD_CONST msg; STORE temp; exception.new; THROW）...
LOAD_NULL
POP                 # 表达式语句丢弃 void
LOAD_LOCAL 0
AWAIT 0
...
```

## 3. async gate 断言 / fixture 同步更新

`compiler/fixtures/async_t1_tests/`：

- **新增 `pos_spawn_shape.jde`**（正例）：`var t: Task[int] = co(); spawn[int](t); await t; print("spawn-ok")`，实参为局部变量，
  使 `[try_start][arg][CALL 1]` 的最小形状可被直接断言。
- **`run_async_tests.py` 新增 `assert_try_start_callee_first()` 与 `check_spawn_shape()`**：
  - 对 `pos_bytecode_shape.jde` 的 `main$async`：含 `async.try_start` 的 `LOAD_CONST` 之后**不得紧跟** `CALL 1`
    （旧 bug 形状 `[arg][try_start][CALL 1]` 直接判 FAIL），必须存在 try_start → 实参 → `CALL 1` 的调用序列；
  - 对 `pos_spawn_shape.jde`：精确要求 `LOAD_CONST try_start` 后接 `LOAD_LOCAL <arg>`、`CALL 1`、`JUMP_IF_TRUE`，且恰 1 处；
  - `pos_spawn_shape.jde` 同时加入正例清单（`jadeer check` 必须 clean）。
- `README.md`：补充该 fixture 与 t8 断言说明。

**回归有效性证明**：用修复前镜像（`build/async-t8-seed.jbc` = t2 镜像 30a2dc9e…）跑
`python compiler/fixtures/async_t1_tests/run_async_tests.py --stage1 build/async-t8-seed.jbc --only pos_spawn_shape`：

```text
PASS positive pos_spawn_shape.jde
FAIL spawn shape: 'main$async' emits [arg][async.try_start][CALL 1]: JO_CALL calls the Task as callee (old t8 bug)
ASYNC T1 COMPILER GATE: FAIL (1 failure(s), 1 passed)
```

新镜像同一门禁通过（见 §4）。

## 4. 验证记录（仓库根实跑）

### 4.1 async gate

```powershell
> python compiler/fixtures/async_t1_tests/run_async_tests.py
...
PASS bytecode shape (wrappers, $async bodies, JO_AWAIT, async.new_task)
PASS spawn shape (LOAD_CONST async.try_start; LOAD_LOCAL arg; CALL 1; JUMP_IF_TRUE)
ASYNC T1 COMPILER GATE: PASS (25 checks)

> python compiler/fixtures/async_t1_tests/run_async_tests.py --stage1 build/async-t8-stage1.jbc --baseline-stage1 build/async-t8-seed.jbc
...
ASYNC T1 COMPILER GATE: PASS (34 checks)
```

- 25 = 9 单文件正例（含新 `pos_spawn_shape`）+ 1 项目正例 + 13 负例 + 字节码形状 1 + spawn 形状 1。
- 34 = 25 + 9 个旧同步夹具“修复前镜像 vs 修复后镜像”的 `.jbc` 逐字节对照，全部 same=True。
- 负例的精确 `(code,startLine)` 多重集与两次 JSON 字节相等断言全部保持通过（保留旧测试）。

### 4.2 runtime spawn E2E（t3 harness，`j_async_run_main` 真实入口）

用 `build/t3-e2e/b/Release/async_e2e_runner.exe`（runtime-dev 的临时 harness：加载编译器产出的 `.jbc` 并调用
`j_async_run_main(main)`）跑**修复后镜像**重新编译的 `mini1.jde` / `mini2.jde` 与 `pos_spawn_shape.jde`：

```text
build/async-t8-mini2-final.jbc  exit=0  [harness] rc=OK outtag=0
build/async-t8-mini1-final.jbc  exit=0  [harness] rc=OK outtag=0  → stdout: 2
build/async-t8-spawn-final.jbc  exit=0  [harness] rc=OK outtag=0  → stdout: spawn-ok
```

`mini1` / `mini2` 是 runtime-dev t3 自测中的 spawn 最小用例（`spawn[int](co(5))` / `spawn[int](co(5)) + print`）；
修复前同一 harness 在两个文件上都报 `rc=1 code=1`（§1），修复后 `rc=OK` 且打印正确 → **compiler 产出的 spawn 字节码
在真实事件循环 + host builtins 149..152 上 E2E 通过**。

说明：

- 本机 `build/Release/jadeer-vm.exe` 已用当前 runtime 源重新构建（cmake `jadeer-vm` 目标，exit 0）后跑上述 E2E；
  该重建只是取当前 runtime 源，未改任何 runtime 源文件。
- `build/Release/jadeer-vm.exe` 的 `vm_runner` 仍是 t2 阶段的 `j_vm_run(s, entry, ...)`（t4 才把入口改为
  `j_async_run_main`/adopt）；因此当前 `jadeer run` 跑协程 main 会“exit 0 但 main 的 body 未执行”（wrapper 返回的 Task
  未被 adopt，程序无输出）。这是 t4 的 CLI 入口接线项（契约 §8.1），**不是**本 bug 的残留；用 `j_async_run_main` 的
  harness 已证明 spawn 发射顺序修复生效，t4 接线后 `jadeer run` 即可端到端。

### 4.3 运行时/旧测试

```text
build\Release\test_async_event_loop.exe   exit=0  all async event loop runtime tests passed（含 r06_try_start_states / r11_drain 等）
build\Release\test_suspend.exe            exit=0  all RN-F core tests passed（validator JO_AWAIT 合法/非法形状断言）
build\Release\test_jadeer_cli.exe         exit=0  test_jadeer_cli: all 259 checks passed
```

（`test_tasks.exe` / `test_vm.exe` 在 t2 已验证通过；本次未改 runtime 源。）

### 4.4 自举固定点（修复后）

修复后 stage1（用修复前镜像编译当前 `compiler/src` 得到；SEMA diagnostics 0，19 modules / 947 functions）再自编译：

```text
stage1 == stage2 == stage3   SHA-256 6fe0ef68ff9ac6ac9ee006cad35b0d6efa7b692c7478c82e9f0f788bdded0304
bytes 1,398,364；stage2=0 stage3=0；fixed=True
修复前镜像（seed）SHA-256 30a2dc9e97f7add30cf9cec0cbcfbbf2c22fe52eca3f6e708fb946c7d58054cd
```

镜像已安装默认位置：`build/selfhost/stage1.jbc = stage2.jbc = stage3.jbc` = 6fe0ef68…；
并用 `scripts/selfhost-bootstrap.ps1 -StopAfter Compare -OutDir build/selfhost` 重写 `build/selfhost/fixpoint.txt`（fixed_point: TRUE）。
（最终 t7 固定点日志/报告仍由 t7 负责重建。）

### 4.5 构建

```powershell
> <CMakeCache 记录的 cmake> --build build --config Release --target jadeer-vm jadeer jadeer-jbc
exit=0（jadeer_rt.lib / jadeer-vm.exe / jadeer.exe / jadeer-jbc.exe 均成功）
```

（本机 PATH 无 cmake；使用 `build/CMakeCache.txt` 中的 `Z:\Program Files\Microsoft Visual Studio\2022\Community\...\CMake\bin\cmake.exe`。
该重建同时让 `jadeer-vm.exe` 用上当前 t3 runtime 源以便 §4.2 的 E2E。）

## 5. t8 changedPaths

| 文件 | 改动 |
|---|---|
| `compiler/src/bytecode/emitter.jde` | **唯一生产代码修复**：`HirAsyncSpawnExpr` 改为先 `load_const_ref(intern_builtin("async.try_start"))` 再 `emit_expr(hasp_arg)`，然后 `JO_CALL 1`（附契约/栈约定注释） |
| `compiler/fixtures/async_t1_tests/run_async_tests.py` | 新增 t8 spawn 形状断言（`assert_try_start_callee_first` / `check_spawn_shape`）、`pos_spawn_shape` 正例与构建断言块 |
| `compiler/fixtures/async_t1_tests/pos_spawn_shape.jde` | 新正例：局部变量实参的 spawn 最小形状 / 可运行输出 `spawn-ok` |
| `compiler/fixtures/async_t1_tests/README.md` | 记录 t8 fixture 与断言 |
| `compiler/ASYNC_SPAWN_ORDER_FIX_REPORT_2026-12-26.md` | 本报告 |

**未改**：`runtime-native/**`（VM / task / host_builtins / vm_runner 均未改）、`docs/**`（避免与 t3/t4 范围冲突）、
`compiler/src` 的其它文件、t2 已交付的负例/正例断言（全部保留）。

构建产物（非源码，供下游）：`build/selfhost/stage{1,2,3}.jbc`（6fe0ef68…）、`build/selfhost/fixpoint.txt`（Compare 重写）、
`build/async-t8-stage{1,2,3}.jbc`、`build/async-t8-*.log`、`build/async-t8-seed.jbc`（修复前镜像）、
`build/async-t8-{mini1,mini2,spawn}*.jbc`。

## 6. 下游（t4/t5/t7）注意

- t4 接线 `vm_runner` → `j_async_run_main`/adopt 后，`jadeer run examples/async_*.jde` 即可用（spawn 顺序已修）；
  在当前修复后镜像下 `j_async_run_main` harness 的 spawn E2E 已通过。
- t5 复跑：`python compiler/fixtures/async_t1_tests/run_async_tests.py` → 期望 PASS (25 checks)（默认镜像已更新）；
  带 `--baseline-stage1 build/async-t8-seed.jbc` → PASS (34 checks)（旧夹具字节不变）。
- t7 重建固定点：当前默认镜像已是 6fe0ef68…，三方一致；请以 bootstrap 全流程重写 logs/fixpoint 交付物。
