# Jadeer `with` 批次 5 — t3：emitter 与 runtime-native 实现报告

> 契约：`docs/JADEER_WITH_CONTRACT.md`（t1 冻结）§4 / §6 / §8。
> 依赖：t2 前端（Parser/AST/Sema/HIR/lowering/link）已交付。
> 本任务 in scope：`compiler/src/`、`compiler/fixtures/`、`runtime-native/`；
> 未修改 `runtime/crates/**`（Rust oracle）、`docs/`、`scripts/`、`build/selfhost/**`。

## 1. 改动文件

### 1.1 compiler/src

- `compiler/src/bytecode/emitter.jde`
  - 新增 `WithEmitState`（一条 with 所有层共享的 exc/sup/ret 槽）。
  - `emit_stmt` 增加 `HirWithStmt` → `emit_with`。
  - 新增 `emit_with` / `emit_with_level` / `emit_with_level_body` / `intern_null_const`。
  - `stmt_has_own_bare_raise` 认识 `HirWithStmt`（with 主体里的裸 raise 仍属当前
    except handler；`sem40` 需要）；同时补上 `HirMatchStmt` 的臂体遍历（batch 4
    既有缺口：except handler 内 match 臂里的裸 raise；只影响以前在 emit 阶段报错
    的程序，旧镜像字节不变）。
  - `is_target_class_ref` 末尾追加内建异常类回退（`error is ValueError` /
    `error is BaseException` / `error is RuntimeError`；`sem27` / `sem28` 等需要）。
    原实现在这里报 EmitError「only class and enum types」，只影响以前根本不能
    产出镜像的程序 → 旧 `.jbc` 字节不受影响。

未改 `hir/**`、`sema/**`、parser/AST 等前端文件（t2 已覆盖）。

### 1.2 runtime-native

- `include/jadeer_rt.h`：`JOp` 末尾（`JO_IS_TAG = 0x49` 之后）追加
  `JO_GET_PENDING = 0x4A`。
- `src/vm.c`
  - `j_vm_validate`：0x4A 归入无操作数集合，`operand != 0` → `JR_ERR_BAD_ENCODING`；
    V1 注释上界 0x49→0x4A。
  - 指令派发：`case JO_GET_PENDING`（见 §2）。
- `src/bc_format.c`：`bc_check_code` 增加 `case 0x4A: bad = (arg != 0);`。
- `tools/jbc_tool.c`：`k_opcode_names` 数组扩到 `0x4B` 并在 `JO_IS_TAG` 后追加
  `"JO_GET_PENDING"`；`emit_mnemonic` 上界 0x49→0x4A（无操作数 → 无立即数注解）。
- `CMakeLists.txt`：注册 `test_get_pending`（ctest 第 18 项）。
- `tests/test_get_pending.c`（新增）：见 §2.3。
- 既有测试中「0x4A 是第一个保留 opcode」的负样本全部迁移到 0x4B（纯测试代码，
  语义不变）：`tests/test_bytecode_format.c`、`test_exceptions.c`、
  `test_exceptions_v1.c`、`test_is_tag.c`、`test_suspend.c`、
  `test_tuple_from_array.c`、`test_vm.c`、`test_vm_language.c`、
  `tests/independent/test_rnd_exec.c`、`test_rne_task.c`、`test_rnf_error.c`、
  `test_rnia_error.c`、`test_rnib_validate.c`、`test_vm0_value.c`。

### 1.3 compiler/fixtures（新增）

- `with_t3_order_pos.jde`、`with_t3_control_pos.jde`、
  `with_t3_exceptions_pos.jde`、`with_t3_enter_failure_pos.jde`、
  `with_t3_try_finally_pos.jde`、`with_t3_match_pos.jde`、
  `with_t3_user_exception_pos.jde`、`with_t3_state_pos.jde`、
  `with_t3_gc_pos.jde`、`with_t3_generics_pos.jde`
- `with_t3_project_runtime/main.jde` + `lib.jde`（项目模式）
- 负例：`with_t3_neg_missing_hooks.jde`、`with_t3_neg_assign_binding.jde`、
  `with_t3_neg_parse_single_line.jde`、`with_t3_neg_type_mismatch.jde`
- `with_t3_run_tests.py`、本 README。

`gen_t3_legacy_regression.py` 的 `NEW_PREFIXES` 已由 t1/t2 加入 `with_t2_`/`with_t3_`，
本任务未再改。

## 2. `JO_GET_PENDING = 0x4A`（append-only）

### 2.1 语义（按契约 §6.4）

```
JO_GET_PENDING (0x4A, operand 必须为 0)
  栈效果：[ ] -> [ v ]
  v = 当前帧最内层挂起激活的异常对象（activation.kind == EXCEPTION）
      否则 JV_NULL（无挂起，或只有挂起 return）
```

- 只读：不改 `pending_ex` / `pending_ret` / `ret_pending` / `scan_*` / 激活栈；
  不清挂起；对任何挂起状态都成功。
- 不分配、不抛语言异常；**恰 1 步**（由普通取指循环计步）。
- 读取 `vm_act_top_for_frame(vm, fi, &aidx)`（当前帧栈顶激活）：
  kind == `VM_ACT_KIND_EXCEPTION` 时取 `vm->act_values[aidx]`，否则 `JV_NULL`；
  然后 `vm_push(s, vm, pending)`（值在操作数栈上 → 参与的 GC 根）。
- 帧内不存在激活时同样返回 null（不会读越界）。
- 旧 opcode 值/编码/语义不变；`.jbc` header/version/pool/class/ex_table 布局不变。

### 2.2 同步点

| 点 | 改动 |
|---|---|
| `include/jadeer_rt.h` | `JO_GET_PENDING = 0x4A`（`JO_IS_TAG` 之后） |
| `src/vm.c` validate | `case JO_GET_PENDING: bad = (arg != 0)` |
| `src/vm.c` dispatch | 上述只读 push 分支（1 步；无分配；`vm_push` 失败 → `JR_ERR_VM_STACK_OVERFLOW`） |
| `src/bc_format.c` | `case 0x4A: bad = (arg != 0)`（V2 等价；V1 上界自动到 0x4A） |
| `tools/jbc_tool.c` | 名称表 + 上界 0x4A（dump 显示 `JO_GET_PENDING 0`；无立即数注解） |
| `tests/test_get_pending.c` | 新 ctest（见 §2.3） |
| 既有测试 0x4A 负样本 | 0x4A→0x4B（仅测试文件） |

### 2.3 `tests/test_get_pending.c` 覆盖

1. opcode 常量 `JO_GET_PENDING == 0x4A`、旧 opcode 值不变断言；operand 0 合法，
   operand 1 / 0xFFFFFF → `JR_ERR_BAD_ENCODING`；`JO_IS_TAG` 仍合法；
   **0x4B** 现在是第一个保留 opcode（被拒）。
2. 无挂起 → push `JV_NULL`；操作数栈上已有值被保留（`[true] → [true,null] → POP → true`）。
3. 挂起异常（FINALLY handler 中）：`GET_PENDING` 得到与 `THROW` 完全相同的
   throwable 身份（`out.as.ptr == tv.as.ptr`）；`GET_PENDING; POP; END_FINALLY`
   之后异常仍被续派发（`JR_ERR_UNCAUGHT` 且 out 同一对象）→ 读取不清挂起。
4. 只有挂起 return：`END_FINALLY` 之后仍返回原 return 值 `"old"`（读取不清挂起）；
   另一支在 handler 中把 `GET_PENDING` 结果直接返回 → 得到 `JV_NULL`
   （pending return 时读到 null）。
5. 步数：`GET_PENDING; LOAD_TRUE; RET`，预算 1 → 停在 ip1/line21，预算 2 →
   停在 ip2/line22，预算 3 → 正常返回 true → **恰 1 步**。
6. GC stress（`j_gc_set_stress(true)` 30 次）：handler 中两次读取的 pending throwable
   始终存活且身份不变。

`ctest` 共 23 项全绿（含新 `test_get_pending`）；旧镜像（`build/selfhost/stage1.jbc`
与所有旧 fixtures 新构建镜像）仍 validate 0。

> **注意**：最终 emitter **不发射** `JO_GET_PENDING`（原因见 §3.3）。它作为
> 契约 §6.4 的 append-only 运行期能力完整实现并通过原生测试；含 0x4A 的镜像由
> `with_t3_run_tests.py` 的补丁镜像（把首个 `LOAD_NULL 0` 改成 `GET_PENDING 0`
> 并重算 FNV-1a 校验）证明 `jadeer-jbc validate/dump/info` 接受并显示
> `JO_GET_PENDING`。

## 3. Emitter 方案

### 3.1 结构：按条目嵌套展开 + 共享退出状态

```
emit_with(ws):
  st = WithEmitState.new();  exc/sup/ret = alloc_temp_local()
  exc = null; sup = false                       # 语句入口（动作路径也看到 null/false）
  emit_with_level(entries, 0, body, wsline, st, no_parent_jumps)

emit_with_level(entries, i, ...):
  if i == len(entries): emit_block(body); return
  t_mgr = alloc_temp_local()
  emit_expr(manager_i)                          # 恰一次；在保护区之外
  STORE t_mgr
  LOAD t_mgr; LOAD_METHOD const_index("_enter"); CALL 0
  binding_index >= 0 ? STORE_LOCAL binding : POP
  emit_with_level_body(t_mgr, i, ...)
```

第 i 层（`emit_with_level_body`）的代码布局：

```
  L_body_start:                       # 保护区 start
      emit_with_level(entries, i+1, body, st, child_cont_jumps)
      JO_JUMP L_normal_entry
  L_body_end:                          # 保护区 end（只包住后续条目 + body）
  L_exc_handler:                      # 通配 EXCEPT 表项 handler（异常对象在栈顶）
      STORE exc; LOAD_FALSE; STORE sup; [act=0]
      JO_JUMP L_exit_call
  L_normal_entry:                     # FINALLY 表项 handler（挂起 return 进入）+ 正常完成目标
      [act=0]; LOAD_NULL; STORE exc; LOAD_FALSE; STORE sup
  L_exit_call:                        # 动作/外层 continuation 也到这里（exc 已置 null）
      LOAD t_mgr; LOAD_METHOD const_index("_exit"); LOAD exc; CALL 1; STORE ret
      if !ret: goto L_not_true
      if exc == null: goto L_not_true
      sup = true
  L_not_true:
      if exc == null: goto L_no_exception
      if i > 0:  JO_JUMP (注册到 my_cont_jumps → 父层 L_exit_call，携带 exc/sup)
      else:      if sup: goto L_after
                 LOAD exc; JO_THROW
  L_no_exception:
      JO_END_FINALLY fin_entry        # 挂起 return 续扫；无激活时自然落空
      [action dispatch，若 act_index 已由 emit_loop_jump 分配]
  L_after:
```

- **进入不受本层保护**：manager 求值与 `_enter` CALL 位于 `L_body_start` 之前。
  它们抛异常 → 落到外层条目的保护区（第 0 条则落到外层 try / 函数边界）；
  失败条目自身不调用 `_exit`，已进入前缀的 `_exit` 逆序执行（契约 §4.1）。
- **别名**：`_enter` 正常返回后才 `STORE_LOCAL binding_index`（无别名则 `POP`）。
- **临时槽**：`t_mgr`（每层，`alloc_temp_local`）、`exc`/`sup`/`ret`（语句共享，
  `alloc_temp_local`）、`act_index`（`emit_loop_jump` 按需分配）。全部是帧局部槽
  → VM GC 根集自动覆盖；`LOAD_METHOD` 分配 bound-method 时可触发 GC，此时
  receiver(`t_mgr`) 与实参(`exc`) 均在局部槽中。
- **action（break/continue）**：`emit_loop_jump` 已把 with 层当普通 finally 帧处理
  （`finally_frames` / `FinallyFrame` / `FinallyContinuation` 完全复用）：
  `frame.body_label = L_exit_call`，动作跳转跳过 prologue（`exc/sup` 为语句入口
  写入的 null/false，`act` 保留）；退出调用完成后 `END_FINALLY` 落空 → dispatch
  按 act 继续外层帧或跳循环目标。动作路径不会执行 `L_exc_handler`。
- **return**：`JO_RET` → vm_do_return 只扫描 FINALLY 表项 → 本层 `L_normal_entry`
  （`exc=null`, `sup=false`）→ `_exit(null)` → `END_FINALLY fin_entry` 续扫外层
  FINALLY（或完成返回）。多层时内层先、外层后。
- **异常**：VM 的 `vm_walk` 在 `L_body_start..L_body_end` 内命中本层通配 EXCEPT 表项
  → 异常对象压栈 → `STORE exc`, `sup=false` → `_exit(exc)`。若 `_exit` 返回
  true 且 `exc != null` → `sup=true`；**继续调用外层层**（见 §3.2），最终
  `sup!=false` → 正常 after-with；否则 `LOAD exc; JO_THROW` 重抛。
- **替换**：某层 `_exit` 抛 E2 → 该 CALL 指令的异常经 `vm_walk` 找到外层 with 层的
  通配 EXCEPT（外层层的保护区覆盖本层全部退出代码）→ `exc=E2`, `sup=false` →
  外层以 E2 继续 → 抑制标记复位。最外层 `_exit` 抛出的异常落到外层 try /
  函数边界 / 未捕获通道。
- **行表**：`emit_op` 自动同步 `instr_lines`（长度恒等于 code 长度）；生成代码的
  `cur_line` 用 with 语句起始行。
- **进入失败**：第 j 条（j>0）的 manager/enter 异常 → 第 j-1 层通配 EXCEPT 捕获
  → 第 j-1..0 层逆序退出（共享 exc/sup → 可抑制）→ 最外层按 sup 决定 after 或重抛。

### 3.2 相对契约 §6.3 伪代码的等价调整（必须说明）

t1 的 §6.3 是「结构可等价变化」的实现模型；实现中发现其字面伪代码在两处与
oracle 实测不一致，故做了如下等价调整（每层仍是 2 个异常表项，顺序仍是内层先）：

1. **同一 with 的所有层共享 `exc/sup`（不是每层独立）**。
   契约 §4.2/§4.3 与探针 `sem15` / `sem39` 要求：内层 `_exit` 返回 true 抑制
   异常后，**更外层的 `_exit` 仍以原异常为实参被调用**，全部退出完成后才抑制。
   若每层有独立 exc/sup，内层抑制后控制流回到外层 body 的后续 → 外层
   `_exit(null)`（实测：`sem15` 得到 `exit outer null`，期望 `exit outer err boom`）。
   现方案：内层退出序列结束后若 `exc != null`，直接 `JO_JUMP` 到外层层的
   `L_exit_call`（`my_cont_jumps` 先由内层注册、外层在自身 `L_exit_call` 处 patch），
   携带共享 `exc/sup`；只有 `exc == null`（正常/return/动作）才回到外层 body 的
   正常完成路径。
2. **主体异常用通配 EXCEPT 表项捕获（不是 FINALLY 表项 + `JO_GET_PENDING`）；
   `_exit` 调用不设本层 FINALLY catch**。
   理由：`JO_CLEAR_PENDING` 的已冻结语义是「清当前帧**全部**激活」。当 with 位于
   某个 `finally` 体内（该 finally 因挂起异常/返回仍持有一个激活）且 with 自身
   抑制了异常时，字面伪代码的 `JO_CLEAR_PENDING; JO_END_FINALLY` 会连外层挂起
   完成信号一并清掉 → 外层原异常被吞。oracle 实测（独立探针）：

   ```jadeer
   try:
       raise ValueError.new("E")
   finally:
       with W.new() as w:      # W._exit 返回 true
           raise KeyError.new("E2")
   # oracle: 退出 W(E2) 后，原 ValueError("E") 继续传播
   ```

   本实现：通配 EXCEPT handler 直接拿到异常对象（VM 把它压栈），抑制时**不改
   VM 挂起状态**（无激活残留）→ 外层 finally 的激活原封不动 → `E` 继续传播。
   为此每层两个表项是：`[EXCEPT(wildcard, cls_const=null 常量槽) → L_exc_handler,
   FINALLY → L_normal_entry]`（同区段 `[L_body_start, L_body_end)`、内层先 append）。
   - FINALLY 表项仍保留：`vm_do_return` 只咨询 FINALLY 表项，return 必须走它。
   - `_exit` 抛出 E2 时：E2 从 CALL 指令重新派发，命中**外层层**的通配 EXCEPT
     （其保护区覆盖本层退出代码）→ 自然完成「替换 + 抑制复位」；无需本层 catch。
     （契约 §6.3-6 的 `_exit` catch pad 被这个统一路径取代；可观察行为与 oracle
     一致：`sem17/18/19/20/42` 等全 PASS。）
3. `JO_GET_PENDING` 未在发射代码中使用（上面的异常对象来自 EXCEPT handler 的栈顶）。
   其运行期语义仍按 §6.4 完整实现（§2）。

证明这两处调整必要的用例：
`sem15_inner_true_outer_false_still_suppressed`、`sem39_three_managers_suppressed_in_middle`
（共享状态）；`with_t3_try_finally_pos.jde` 的
`pending_exception_survives_suppressed_with`（原异常保留）+ 另行用 oracle 对拍的
4 个组合：with-in-finally 内 return 覆盖挂起异常、挂起 return 穿过 with-in-finally、
with-in-finally 的 `_exit` 抛异常替换挂起 return、with-in-finally 里 break 后原异常
继续传播（native stdout/exit 与 oracle 全等）。

### 3.3 异常表项（每层 2 项，完成顺序追加）

| # | kind | start/end | handler | cls_const |
|---|---|---|---|---|
| 1 | EXCEPT(0) | `L_body_start` / `L_body_end` | `L_exc_handler` | `const_index_of(pool null record)`（JV_NULL 通配） |
| 2 | FINALLY(1) | `L_body_start` / `L_body_end` | `L_normal_entry`（= `fin_entry`） | 0 |

- 追加时机：每层发射末尾；内层在递归中被 emit → 先 append，外层后 append →
  扫描顺序内层优先（异常、return 都先命中内层）。
- `L_body_end` 之后的 `L_exc_handler` / 正常入口 / 退出序列 / dispatch **不在**本层
  保护区内；它们位于外层层的保护区内（若存在），这正是进入失败清理、替换、
  continuation 三层语义成立的关键。
- 通配 EXCEPT 的 `cls_const` 指向本函数常量表里一个新加入的 **JV_NULL** 常量槽
  （池记录 tag 0x00，空 body）。该池常量仅含 with 的程序才会创建
  （`intern_null_const`，程序级去重）→ 旧程序的池/常量/字节不变。
  `bc_format.c` 的 V6/V7 校验与 VM validate 本来就接受 `JV_NULL` 通配 EXCEPT。

## 4. 验证记录（全部在本机执行，2026-12-23）

### 4.1 单 stage 候选（旧种子 → 当前源码）

```
$env:JADEER_STAGE1 = (Resolve-Path build\selfhost\stage1.jbc).Path
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o $env:TEMP\with_t3_candidate.jbc --diagnostics-json $env:TEMP\with_t3_candidate.json
jadeer: built ...\with_t3_candidate.jbc        exit 0 (~236 s)
candidate: 1,231,864 bytes
SHA-256   : 4290372A387653C9FAED9A8FF6121D40377D5423AA424690BEAA3CBEAED16817
jadeer-jbc validate candidate -> valid, exit 0
```

- 旧种子未变：`build/selfhost/stage{1,2,3}.jbc` = 1,206,895 B /
  `4FDD979A0DEA958DF4D6C5E4AF236E29B126902A96E32C391ABCBAD7A1E2CA8A`（三个一致，
  文件 mtime 仍为 06:04 — 本任务未写 `build/selfhost/**`）。
- bootstrap-safe：同一旧种子两次（修正前后）均成功编译当前 `compiler/src`；
  `compiler/src/**/*.jde` 无 `^\s*with\s` 语法行（扫描结果 0 行）；
  `runtime\target\release\jadeer.exe check compiler\src` → exit 0。
- 候选不是三级固定点（仅 t7 做）；不落盘 stage2/stage3。

### 4.2 oracle 对拍（`docs/probes/with/compare_native.py`，同一候选 `JADEER_STAGE1`）

| 命令 | 结果 |
|---|---|
| 默认（native=with） | `native compare: 209 selected, 209 passed, 0 failed (with)` |
| `--level L1` | `46 selected, 46 passed, 0 failed (with)` |
| `--level L2` | `12 selected, 12 passed, 0 failed (with)` |
| `--level L3` | `17 selected, 17 passed, 0 failed (with)` |
| `--group cross_module` | `16 selected, 16 passed, 0 failed (with)` |
| `--native-class reject_ok` | `4 selected, 4 passed, 0 failed (reject_ok)` |
| `--native-class info` | `11 selected, 11 passed, 0 failed (info)` |

（首次 209 条中仅 `sem27` 失败：emitter 的 `is` 不支持内建异常类 → 已加
`is_target_class_ref` 回退；之后再跑 209/209。`sem15` 在共享状态改造前失败、
改造后 PASS。）

### 4.3 新 t3 fixtures 自测

```
python compiler\fixtures\with_t3_run_tests.py `
    --stage1 $env:TEMP\with_t3_candidate.jbc `
    --oracle runtime\target\release\jadeer.exe --with-t2 --verbose
```
→ `with t3 fixtures: 22 selected, 22 passed, 0 failed`
（11 个 t3 正例含项目、4 个 t3 负例、追加 `--with-t2` 的 7 个 t2 正例/项目）。

- 每个正例：`jadeer run` exit 0 且 stdout 与 oracle 逐字节相同（内嵌期望 +
  `--oracle` 现场重跑）；`jadeer build` exit 0；`jadeer-jbc validate` / `info` exit 0。
- 负例：`jadeer build` 失败且**不写镜像**；`check --json` `ok=false`；
  `InvalidExitHook` / `AssignToConst` / `TypeMismatch` 加 parse 拒绝。
- 补丁镜像检查：`with_t3_order_pos.jde` 镜像把首个
  `LOAD_NULL;STORE_LOCAL x;LOAD_FALSE;STORE_LOCAL y` 的 `LOAD_NULL` 改成
  `JO_GET_PENDING 0` 并重算 FNV-1a 校验 → `validate` exit 0、`dump` 输出含
  `JO_GET_PENDING`、`info` exit 0。

### 4.4 任务给定 Verify 命令

```
cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc
  → ninja: no work to do (exit 0)
runtime\target\release\jadeer.exe check compiler\src
  → exit 0
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde `
    -o C:\temp\jadeer_with_emitter_smoke.jbc
  → jadeer: built C:\temp\jadeer_with_emitter_smoke.jbc (exit 0); 4,206 bytes; validate 0
```

（本机 `cmake` 不在 PATH；实际经 Visual Studio 2022 x64 `vcvars64.bat` 初始化后调用
VS 自带 cmake/ninja，构建目录不变。）

### 4.5 native ctest

```
ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure
→ 100% tests passed, 0 tests failed out of 23
```
含新 `test_get_pending`（通过）与迁移 0x4B 负样本后的全部旧测试
（`test_exceptions*`、`test_is_tag`、`test_tuple_from_array`、`test_vm*`、
`test_bytecode_format`、`test_suspend`、`test_jbc_tool`、`test_jadeer_cli*` 等）。

### 4.6 旧非 with fixtures 字节/行为回归

```
python compiler\fixtures\gen_t3_legacy_regression.py `
    --native runtime-native\out\build\x64-Debug\jadeer.exe `
    --old-seed build\selfhost\stage1.jbc --candidate $env:TEMP\with_t3_candidate.jbc
→ legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed
```
每个旧 fixture（排除 `NEW_PREFIXES` 新语法前缀）：
build exit 相同；成功时旧种子镜像与候选镜像 **SHA-256 逐字节相同** 且候选镜像
validate 0；失败时两侧都不写镜像且 `check --json` 文档逐字段相同；
`run` 的 exit 与 stdout 相同。→ 旧正例 `.jbc` 字节不变、旧行为无回归。

## 5. Fixtures 清单（覆盖对照 B3）

| fixture | 覆盖 |
|---|---|
| `with_t3_order_pos.jde` | 单管理器 enter→body→exit；多管理器交错求值/进入、逆序退出、省略别名；嵌套 with；循环内每次重进重出；manager 只求值一次；enter/exit 各一次；别名绑定（String）；`with_t2_*` 风格的打印管理器 |
| `with_t3_control_pos.jde` | 正常结束 / `return`（表达式先求值、exit 后返回、多管理器、循环内 return）/ `break` / `continue`（离开 with 才调 exit；不离开 with 的内层 continue 不调）/ `_exit` 返回 true 在正常·return 路径无效 |
| `with_t3_exceptions_pos.jde` | 未抑制异常（exit 收到异常对象/消息）；抑制；多条 exit 均收到原异常且都执行（内 true 外 false / 内 false 外 true）；`_exit` 抛异常替换；正常路径 `_exit` 抛异常；外层抑制新异常；内抑制后外层抛异常；`error is` 实际类型/层级；`error.message` |
| `with_t3_enter_failure_pos.jde` | 第 1 条 enter 失败（无 exit）；第 2 条 enter/manager 求值失败 → 前缀退出；第 3 条失败 → 前两条逆序退出；前缀 `_exit` 抑制 |
| `with_t3_try_finally_pos.jde` | with 在 try；try/except/else/finally 在 body 内（已处理异常 exit(null)）；with 在 except/else/finally；try/finally 与 return 顺序（exit→finally→返回）；body 内 try/finally + return（finally 先于 exit）；抑制后外层 finally；exit 异常 + 外层 finally；**finally 体内 with 抑制异常后原挂起异常继续传播** |
| `with_t3_match_pos.jde` | match 在 with body；with 在 match 臂；match 臂内 with 的 break 跳出外层循环；match 绑定作管理器；别名在 match guard |
| `with_t3_user_exception_pos.jde` | 用户异常（extends Exception）在 body 抛出并被 exit 看到/按类型抑制/`is` 层级/消息；非 MyErr 不抑制；except handler 内 with 主体裸 `raise` 重抛原异常；match 臂内 with 的裸 `raise` 同样重抛当前 handler 异常 |
| `with_t3_state_pos.jde` | 模块全局、static 字段在 enter/body/exit 间可见；循环累计；`_exit` 体内默认/关键字调用；`out` 实参 copy-out 在 enter 之前；`super._enter`/`super._exit` 覆写 |
| `with_t3_gc_pos.jde` | 3000 次循环中 body 分配 Array/String + exit 中分配/读取 error.message；200 次异常被抑制路径中也分配并累加；GC 下结果确定且与 oracle 一致 |
| `with_t3_generics_pos.jde` | trait `uses` 提供 hooks；接口+普通公共方法；抽象基类类型变量（运行期虚分派到 AbsSub + super）；泛型 `Box[int]` / `Box[String]`；有界类型参数；nullable 收窄；any 经 `is` 收窄 |
| `with_t3_project_runtime/` | 项目模式（main+lib，`--sema-root`）：导入类/工厂（默认+关键字实参）/泛型/trait/用户异常；lib 内 with 抛用户异常由 main 捕获；跨模块抑制 |
| `with_t3_neg_missing_hooks.jde` | `InvalidExitHook`（及 enter 缺失）→ 拒绝、不写镜像 |
| `with_t3_neg_assign_binding.jde` | D-02 `AssignToConst` → 拒绝、不写镜像 |
| `with_t3_neg_parse_single_line.jde` | 单行 suite 语法拒绝（L3）→ 拒绝、不写镜像 |
| `with_t3_neg_type_mismatch.jde` | 别名类型 = `_enter` 返回类型（int 赋 String）→ `TypeMismatch` |

另有 `--with-t2` 选项把 t2 的 5 个 `with_t2_*_pos.jde` 与 2 个项目 fixture 也当作
运行期对拍目标（均 PASS）。

## 6. 限制与残余

- 遵循 t1 冻结的收窄：`any` 静态管理器由 Sema 拒绝（D-01，`InvalidContextManager`）；
  `with` 别名只读（D-02，`AssignToConst`）；不做动态协议发现（无 `__enter__` 等）。
  emitter 不生成任何动态协议分支。
- emitter 依赖 Sema 保证的合法 HIR：`entries` 为空 / `manager == null` /
  `binding_index` 越界均记 emitter error（不写镜像）。
- 本任务只在 Debug 原生工具链 + 旧种子单 stage 候选上验证；三级固定点重建与
  Release 工具链、文档同步属 t7。
- `JO_GET_PENDING` 没有发射点（§3.2-3）；若后续要把契约伪代码的 FINALLY+GET_PENDING
  路径用于别处，注意 `JO_CLEAR_PENDING` 的「清当前帧全部激活」边界（§3.2-2）。
- 未修改/未验证 `runtime-native/tests/independent/**` 的独立测试构建（不在
  CMake/ctest 内）；其中只做了 0x4A→0x4B 负样本字面迁移。
- 未改 Rust oracle（`runtime/crates/**`）与 `build/selfhost/**`。
