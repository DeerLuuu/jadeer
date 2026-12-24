# t8 审核报告：闭包对象 / 捕获环境 / GC / VM 调用分派（runtime-native，GLM 5.4）

- 审核员：reviewer（团队 jadeer-closures）；任务 t8（审核 t4）；依赖 t1 契约、t5 独立验证（并以 t6/t7 结果为输入）
- 日期：2026-12-23；工作树 `S:\jadeer`（HEAD 52c8dc1 + 批次 6 工作树，`git status --short` 403 行，审核前后 sha256 相同 `04dcafff…`）
- 结论：**verdict = pass**（无阻塞项）。无 high/medium 发现；1 条建议 t9 写入能力/语言指南的既有设计事实（F-R1：VM 不自动 GC），其余为 info/errata 事项。
- 约束遵守：未修改任何生产源码 / `build/selfhost/**` / oracle；证据全部在 `C:\temp\jadeer-t8-review\`。

---

## 1. 范围与方法

静态审查 t4 的 runtime-native 改动并逐条对照契约 §6.1/§6.2/§6.5/§6.6：`include/jadeer_rt.h`（JOp append 0x4B..0x4E）、`src/runtime_internal.h`
（`OBJ_CLOSURE=16`、`JClosure{header,fn,captures}`）、`src/gc.c`（`gc_destroy_object`/`gc_mark_object` 的 OBJ_CLOSURE）、`src/vm.c`
（validate V1/V2、`JO_IS_TAG` 0..6、四个新 opcode、`vm_call_dispatch` 闭包分支）、`src/bc_format.c`（结构校验）、`src/lang_ops.c`
（`j_lang_value_eq` 的 OBJ_METHOD 分支）、`src/host_builtins.c`（`print.render` 的 fn/method/closure 渲染与 `::` 去前缀）、`tools/jbc_tool.c`
（助记符表/`; tag=` 注解）、`CMakeLists.txt`（5 个新 ctest）、新测试与既有测试的 0x4B→0x4F / selector 3→7 迁移。动态验证：

1. 全新 out-of-tree VS2022 Debug 构建（`build\`）→ ctest 29/29；独立测试套件全新构建（`build-independent\`）→ 65/65；
2. 自写 C harness（84 项检查，独立于 t4 测试）：IS_CALLABLE 全值域、CALLABLE_ARITY 三种表示与失败、MAKE_CLOSURE 失败矩阵、BIND_METHOD
   失败与相等、闭包调用分派（cell 共享/写穿/arity）、结构校验（operand≠0、0x4F、selector 7）、栈下溢、运行期防御检查、GC 环回收/精确标记/
   stress churn；同一 harness 以 MSVC ASan 构建（链接 t4 的 ASan runtime）运行无报告；
3. 语言级运行期探针 14 条（深度递归限制、跨闭包帧异常/finally、未捕获 TypeError/HostRange 的退出码、5 万–10 万闭包 churn/环、绑定方法接收者存活、
   跨模块闭包）；
4. 旧镜像兼容复用 t7 同工作树证据（161 个旧 seed 镜像：批次前 `x64-Release` 与新 `x64-Debug` 的 `jadeer-jbc` validate/info/dump 逐字节同、
   `jadeer-vm` 执行同）；bootstrap-safe：t7/t8 候选由旧 seed 在**新 VM** 上编译并 validate 0。

---

## 2. 证据总表

| 项 | 结果 |
|---|---|
| 全新构建 + ctest（`logs\cmake_{configure,build_debug}.log`、`logs\ctest_fresh_debug.log`） | configure exit 0，build exit 0；**100% tests passed, 0 tests failed out of 29**（24.87 s；含 test_is_callable/test_make_closure/test_callable_arity/test_bind_method/test_closure_call/test_jbc_tool/test_bytecode_format/test_host_builtins/test_vm_runner/test_jadeer_cli*） |
| 独立测试套件全新构建（`logs\ctest_independent.log`） | **100% tests passed, 0 tests failed out of 65**（14.25 s） |
| 自写 C harness（`harness\t8_closure_harness.c`，`harness_stdout.txt`） | **84 checks passed, 0 failed**（Debug）；ASan 构建（`harness\asan\`）**84/84，exit 0，无 `ERROR: AddressSanitizer`** |
| 语言级运行期探针（`probes\`，`report_r.json`） | **14/14**（含 2 条 exit-code 断言：闭包深度递归 → `vm-stack-overflow` exit 5；嵌套闭包帧未捕获 arity TypeError → exit 1 且 trace 帧 `main$lambda$1`） |
| 候选 / bootstrap-safe | t7 候选 `candidate_t7.jbc`（旧 seed → 当前 compiler/src，在**新 VM** 上运行）1,279,731 B sha256 `596a433d…7073c` validate 0（t7）；旧 seed `52d22269…` 未变 |
| 旧镜像兼容（t7 `old_image_diff.py`，同工作树） | 161 个旧镜像：旧/新 `jadeer-jbc` validate/info/dump 输出逐字节同；旧/新 `jadeer-vm` exit+stdout 同 |
| 稳定工作树 | `git status --short` 前后 sha256 相同（403 行）；`build/selfhost/*`、`fixpoint.txt` 未变 |

---

## 3. 静态审查核对（契约 §6.1/§6.2/§6.5/§6.6）

- **值表示（§6.1）**：不新增 `JTag`；闭包为 `JV_OBJECT` + `kind==OBJ_CLOSURE(16)`；`JClosure{JGcObject header; JValue fn; JValue captures}` 与契约布局一致
  （t4 测试含 x64 偏移 static_assert：fn@24、captures@40、sizeof 56）；cell 复用单元素 Array；`OBJ_CLOSURE` 不可序列化（`bc_save` 仅放行既有可序列化 kind，
  其余 `JR_ERR_UNSERIALIZABLE`，`bc_format.c:602`）。
- **新 opcode（§6.2）**：
  - `JO_IS_CALLABLE`：`JV_BYTECODE_FN` 或 `JV_OBJECT`+kind∈{OBJ_METHOD,OBJ_CLOSURE} → true；不分配、不因值失败（harness：null/int/float/bool/String/Array 全 false，fn/method/closure 全 true）。
  - `JO_MAKE_CLOSURE`：`vm_handle_ok(fn)`（tag+kind）→ 未 validated 先 `j_vm_validate`（坏编码 BAD_ENCODING）→ caps 须 `JV_ARRAY` 非 NULL → 防御 `arity+caps.len ≤ local_count`
    → `gc_alloc_object` 前两操作数仍在操作数栈（stack buffer root）→ 折叠栈。harness：int 作 fn / null caps / String caps / 布局溢出均 `BAD_TAG`。
  - `JO_CALLABLE_ARITY`：fn→arity；OBJ_METHOD→arity−1（arity 0 → BAD_TAG）；OBJ_CLOSURE→fn arity；其它 BAD_TAG；`j_bigint_from_i64` 可能分配时被测值仍在栈槽。harness 全部命中。
  - `JO_BIND_METHOD`：fn 合法 + receiver 非 `JV_NULL`（否则 BAD_TAG）→ `j_lang_bound_method_new`（内部 root 两输入）；不查类表（c12 静态解析语义）。
  - `JO_IS_TAG`：`tags[7]` 表，arg>6 → BAD_ENCODING；validate 与 `bc_check_code` 均 `arg ≤ 6`；四个新 opcode operand≠0 与 0x4F 在两处均 BAD_ENCODING（harness 直接验证 `j_vm_validate` + 惰性运行）。
- **调用分派（§6.2 JO_CALL 扩展）**：顺序 = fn 合法性 → 惰性 validate → `argc_logical == arity`（否则 `JR_ERR_ARITY`，防御）→ captures 须 Array → 布局检查 →
  `j_root_push(&clo)` → `vm_bind_bytecode_frame(... cf, fn, callee_index, NULL, 0, args, argc)`（帧 fn 槽写 `cl->fn`）→ 从 root 的 `clo` 重新取 `cl/caps`（stack 可能 realloc）→
  `caps->items[i]` 复制到 `stack[callee_index+1+arity+i]` → `j_root_restore` → `vm_sync_stack_root`。既有 BYTECODE_FN/OBJ_METHOD/JV_FUNCTION/JV_CALLABLE 分支未改；
  CALL_TUPLE 展开后进同一 dispatch（t4 测试）。harness：cell 以同一 Array 对象共享（`clo()` 返回的 capture 与 `caps[0]` 指针相同）、lambda 写 cell 外部可见、
  argc≠arity → ARITY、篡改 captures 使 `arity+caps > locals` → BAD_TAG 后恢复仍可调用。
- **GC（§6.5 #3）**：`gc_mark_object(OBJ_CLOSURE)` 用 `gc_mark_value` 标 `fn` 与 `captures`（cell 为 Array → 既有 OBJ_ARRAY 递归）；`gc_destroy_object` 无额外缓冲。
  harness：闭包↔caps↔cell↔闭包环在 root 撤销后一次 `j_gc_collect` 计数回到基线；仅经另一闭包 cell 可达的内层闭包在两次收集后仍可用、外层撤销后全部回收；
  stress（每次分配前收集）下 3000 次创建+调用 churn 计数不增长；ASan 无报告。`gc_alloc_object` 在 stress 下**先收集再分配**且 `calloc` 置零字段——
  这要求调用方在 stress 下对每个尚未连入对象图的 JValue 立即 root（我的 harness 首版因此在 stress 下出现悬垂 → OOM/错误值，属 harness 用法问题，非 runtime 缺陷；
  t4 测试的 root 顺序正确）。
- **相等 / print（§6.4 (8)(9)）**：`j_lang_value_eq` 对两个 `OBJ_METHOD` 比较 fn（`j_value_equal`）+ receiver（`j_value_equal`，对象为指针身份），其它对象对保持指针身份；
  harness：同 fn 同 receiver → true，不同 receiver → false，fn vs method → false，闭包按身份。`host_render_value`：`JV_BYTECODE_FN` 名含 `.` → `<static method …>` 否则 `<function …>`；
  `OBJ_METHOD` → `<bound method …>`；`OBJ_CLOSURE` → `<closure …>`；`host_callable_name_offset` 取最后一个 `::` 之后（项目模式 `lib::add` → `<function add>`，lambda 名 `lib$lambda$N` 不含 `::`
  保留整名）。输出格式由 parity 探针 c05/c06/l01/l36/l37 与 t6/t7 探针逐字节验证。
- **根集/快照（§4.4/§6.7）**：VM 栈以 `j_root_buffer_set(s,0,vm->stack_len)` 为根缓冲，ex/ret/act 栈同理；闭包/cell 是普通 JValue，无新字段；任务快照机制未改（独立套件 test_rne_task/test_rnf_snapshot 通过）。
- **工具/格式（§6.6）**：`k_opcode_names[0x4F]`、助记符 `op <= 0x4E`、`; tag=int/float/bool/String` 注解；`bc_check_code` 0x4B..0x4E operand 0、IS_TAG ≤ 6、其它保留 → 旧镜像输出不变（t7 实测）。
- **测试迁移合理性**：既有 8 个主 ctest + 6 个 independent 测试的"首个保留 opcode"负样本由 0x4B 迁至 0x4F，`test_is_tag` 由"selector 3 非法"改为 0..6 合法 + 7 非法并补
  BIGINT/FLOAT/BOOL/STRING 断言——与 append-only 语义一致，未削弱负样本。

---

## 4. 语言级运行期探针（`probes\`，14/14）

| 探针 | 结果 |
|---|---|
| r01 深度递归（闭包经可空 Callable 自递归 100000 层） | `jadeer-vm: runtime error vm-stack-overflow at main$lambda$0:0`，exit 5（干净失败，无崩溃） |
| r02 嵌套闭包帧内未捕获 arity TypeError | `Uncaught TypeError … at main$lambda$1:0`，exit 1（帧名正确） |
| r03/r04 跨闭包帧的 try/finally 顺序 | `['inner-try', 'inner-finally', 'outer-except', 'outer-finally']`；循环内调用含 finally+return 的闭包 → `fin 0/1/2` 后 `6` |
| r05–r07 闭包 churn 5 万 / 2 万环 / 2 万保留后释放 | 全部完成，输出正确 |
| r08 `(c as C).m` 接收者 null | 既有类 `as` 失败通道 `Uncaught HostRange: str.at: range` exit 1（t7 F-E7 既有），未到达 BIND_METHOD，无崩溃 |
| r09 未捕获 arity TypeError | exit 1 |
| r10 递归闭包（fact 10 / 5） | `3628800` / `120` |
| r11 self 捕获环 1 万次（Node.cb 捕获 self） | `99990000` |
| r12 绑定方法接收者逃逸后存活（3 万次垃圾分配后调用） | `77 899970000` |
| r13 项目模式 lib 返回闭包 | `1 3 <closure lib$lambda$0>` |
| r14 7 个捕获 cell + 10 万次循环写 | `200028` |

---

## 5. 发现

### F-R1（info，既有设计，建议 t9 写入能力/语言指南）native VM 不自动触发 GC，长循环分配（含闭包）内存线性增长

- 事实：`j_gc_collect` 仅在 `gc_stress` 路径与显式 API 调用下运行（`gc.c:19/582`），VM 执行路径无自动收集触发；`JADEER_SELFHOST_PERFORMANCE_REPORT_2026-12-22.md:328`
  已记录"GC 实测占比为 0（正常运行不触发）"，`JADEER_VM_RUNNER_CONTRACT.md:222` 规定运行器不启用 stress/不调用 collect。
- 实测（`w\` 程序，`jadeer-vm --max-steps unlimited`，采样峰值工作集）：闭包 churn **1M → 862 MB、2M → 1719 MB、4M → 3432 MB**（线性，≈860 B/迭代）；
  对照**不含闭包**的 Array/Dictionary churn 1M：批次前旧 VM（x64-Release）617 MB、新 VM（x64-Debug）1030 MB——同样线性，证明是既有策略而非闭包批次引入。
- 契约 §4.4 只要求"不可达环可被整体回收（由 runtime ctest 断言对象计数回落/无泄漏）"，本审核与 t4/t5 均已证实收集正确；但"长运行程序（服务式循环）的内存无上界"
  对使用者是重要事实，建议 t9 在 `JADEER_CURRENT_CAPABILITIES.md`/语言指南闭包章节明确"native VM 当前不自动回收；闭包/cell 与其它对象一样在进程生命周期内累积"，
  或另立后续批次（自动 GC 触发阈值）。非阻塞。

### F-R2（info）`JO_MAKE_CLOSURE` 不拒绝 variadic 字节码函数

- 契约 D-02 在 Sema 引用点拒绝带 `*args` 的目标，语言层不可达；VM 对 `variadic` fn 仍可建闭包（t4 报告 §6 已登记为"未额外拒绝"）。防御性缺口，无实际影响。

### F-R3（info）`JO_IS_CALLABLE` 对 `JV_BYTECODE_FN` 仅按 tag 为 true

- 与契约 §6.2 文字一致（"v.tag == JV_BYTECODE_FN"）；非法 NULL handle 由调用分派报 BAD_TAG（`vm_handle_ok`）。harness 未构造非法 handle（语言层不可达）。

### F-R4（info，既有且一致）行表仅含 `raise` 的函数发射；闭包内 VM 运行期错误（如 range）报 `main$lambda$0:0`

- 与具名函数完全一致（t7 F-E5）；用户 `raise` 的 trace 带正确帧名与行号。

### F-R5（info → 需 t9 写入契约/格式契约 errata；与 t7 F-E4 同一事项）

- `JO_IS_TAG` selector 0..6、首个保留 opcode 0x4F、`OBJ_CLOSURE=16`、`OBJ_CLOSURE` 不可序列化、`print.render` 项目模式去 `::` 前缀——t4 报告 §5 已列 errata 文本，契约 §13 与
  `RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md` 后记尚未更新。

---

## 6. 复现命令（仓库根 `S:\jadeer`；cmake/ctest 用 VS 自带路径）

```powershell
$Cmake='Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$Ctest='Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe'
& $Cmake -S S:\jadeer\runtime-native -B C:\temp\jadeer-t8-review\build -G 'Visual Studio 17 2022' -A x64
& $Cmake --build C:\temp\jadeer-t8-review\build --config Debug --parallel
& $Ctest --test-dir C:\temp\jadeer-t8-review\build -C Debug --output-on-failure          # 29/29
& $Cmake -S S:\jadeer\runtime-native\tests\independent -B C:\temp\jadeer-t8-review\build-independent -G 'Visual Studio 17 2022' -A x64
& $Cmake --build C:\temp\jadeer-t8-review\build-independent --config Debug --parallel
& $Ctest --test-dir C:\temp\jadeer-t8-review\build-independent -C Debug --output-on-failure   # 65/65
& $Cmake -S C:\temp\jadeer-t8-review\harness -B C:\temp\jadeer-t8-review\harness\build -G 'Visual Studio 17 2022' -A x64
& $Cmake --build C:\temp\jadeer-t8-review\harness\build --config Debug
C:\temp\jadeer-t8-review\harness\build\Debug\t8_closure_harness.exe                        # 84/84
# ASan（链接 t4 的 x64-Debug-asan-t4\jadeer_rt.lib；需把 MSVC 的 clang_rt.asan_dynamic-x86_64.dll 目录加入 PATH）
& $Cmake -S C:\temp\jadeer-t8-review\harness\asan -B C:\temp\jadeer-t8-review\harness\asan\build -G 'Visual Studio 17 2022' -A x64
& $Cmake --build C:\temp\jadeer-t8-review\harness\asan\build --config Debug
C:\temp\jadeer-t8-review\harness\asan\build\Debug\t8_closure_harness_asan.exe               # 84/84, 无 ASan 报告
# 语言级运行期探针（候选 stage1）
python C:\temp\jadeer-t8-review\harness\probe_run.py runtime-native\out\build\x64-Debug\jadeer.exe C:\temp\jadeer-t7-review\candidate_t7.jbc runtime\target\release\jadeer.exe C:\temp\jadeer-t8-review\probes C:\temp\jadeer-t8-review\report_r.json
# 内存线性增长复现（F-R1）
runtime-native\out\build\x64-Debug\jadeer-vm.exe --max-steps unlimited C:\temp\jadeer-t8-review\w\churn_4000000.jbc   # 峰值 ≈3.4 GB
```

---

## 7. 文件索引（`C:\temp\jadeer-t8-review\`）

- `build\`（全新 VS2022 Debug 构建）、`build-independent\`、`logs\`（configure/build/ctest 日志、`build.meta`、`independent.meta`）
- `harness\`：`t8_closure_harness.c`、`CMakeLists.txt`、`asan\`（ASan 构建）、`patch_harness*.py`（审核期间的 harness 修正记录）、`gen_r.py`、`probe_run.py`、`show_*.py`
- `harness_stdout.txt`/`harness_stderr.txt`（Debug 84/84）、`harness_asan_stdout.txt`/`harness_asan_stderr.txt`（ASan 84/84）
- `probes\`、`report_r.json`、`run_r.log`（14/14）
- `w\`：`w_churn.jde/.jbc`（1M）、`churn_2000000/4000000.jde/.jbc`、`w_cycles.jde/.jbc`、`arr_churn.jde/.jbc`、`arr_churn_old.jbc` 及各自 `.out/.err`
- `rt_small_diff.txt`、`vm_diff.txt`、`host_diff.txt`（审核用 `git diff` 快照）、`git_status_before.txt`、`git_status_after.txt`
