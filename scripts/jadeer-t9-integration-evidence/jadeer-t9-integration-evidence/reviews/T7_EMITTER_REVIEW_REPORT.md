# t7 审核报告：闭包 / 函数值 emitter 与字节码发射（GLM 5.4）

- 审核员：reviewer（团队 jadeer-closures）；任务 t7（审核 t3）；依赖 t1 契约、t5 独立验证（并以 t6 前端审核结果为输入）
- 日期：2026-12-23；工作树 `S:\jadeer`（HEAD 52c8dc1 + 批次 6 工作树，`git status --short` 403 行，审核前后 sha256 相同 `04dcafff…`）
- 结论：**verdict = pass**（无阻塞项）。2 条 low 发射/降低缺陷（F-E1 文案对调、F-E2 模块限定 callee 形态 emit 兜底）、2 条需 t9 写入契约 errata 的 append-only 事实（F-E3 DUP、F-E4 JO_IS_TAG 3..6）、3 条 info（既有/一致行为）。
- 约束遵守：未修改任何生产源码 / `build/selfhost/**` / oracle；证据全部在 `C:\temp\jadeer-t7-review\`。

---

## 1. 范围与方法

静态审查 `compiler/src/bytecode/emitter.jde` 的 t3 改动（`git diff HEAD` 469 行：盒感知读写、绑定事件建盒、`emit_lambda_expr`、`emit_method_ref_expr`、`emit_callable_call`、`emit_is/emit_as`（Callable / 标量）、`==`→`JO_VALUE_EQ`、`print` 门禁）并逐项对照契约 §6.2/§6.4(1)–(10)/§6.6/§8.2；核查 t3 未改的 `hir/link.jde` 对 `HirLambdaExpr`/`HirMethodRefExpr` 的重定位（t6 已审）。动态验证：

1. 独立重建单 stage 候选并 validate（bootstrap-safe）；
2. 旧 `.jbc` 逐字节差分（467 个旧 fixture：434 顶层 + 33 项目目录）；
3. 旧镜像工具/VM 兼容差分（pre-closures 的 `x64-Release` `jadeer-jbc`/`jadeer-vm` vs 新 `x64-Debug`，161 个旧镜像 validate/info/dump 与执行）；
4. 反汇编核对发射序列（`jadeer-jbc dump/info`）；
5. 自写 35 条发射聚焦探针 + 复用 t6 的 329 条探针结果（同一候选字节）；
6. 官方门禁复跑（`compare_native` 195、`closures_t3_run_tests` 127、oracle `check compiler/src`）。

---

## 2. 证据总表

| 项 | 结果 |
|---|---|
| 单 stage 候选（本审核独立重建） | `jadeer build compiler\src\main.jde --sema-root compiler\src -o candidate_t7.jbc`：exit 0，253 s，`candidate_t7.json` ok=true errors 0；**1,279,731 B / sha256 `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`**（与 t3/t4/t5/t6 字节相同）；`jadeer-jbc validate` → valid，exit 0；旧 seed `build/selfhost/stage1.jbc` 1,235,294 B `52d22269…` 审核前后未变 |
| oracle 源码检查 | `jadeer check compiler/src` → exit 0（bootstrap 源码只用既有语法） |
| 官方 native 门禁（本候选） | `compare_native.py --stage1 candidate_t7.jbc` → **195 selected, 195 passed, 0 failed (ext,parity,reject_ok)**；`--native-class info` 7/7 |
| 实现者运行期门禁复跑 | `closures_t3_run_tests.py --stage1 candidate_t7.jbc` → **127/127**（build/诊断/validate/info/dump/结构解码/vm/run） |
| 旧 `.jbc` 逐字节差分（`jbc_byte_diff.py`） | **467 个旧 fixture**：161 个旧 seed 可编译者 **.jbc 逐字节相同（161/161）**；306 个被旧 seed 拒绝者：双方 exit/诊断签名相同且**均不发布镜像（306/306）**；差异 0（其中 5 个 fixture 旧 seed 本就在 emit 阶段失败，双方签名相同：neg_container_print、neg_container_tuple_key、neg_containers_hir_error_guard、neg_containers_hir_error_target_load、neg_enum_value_range） |
| 旧镜像工具/VM 兼容（`old_image_diff.py`） | 用旧 seed 构建 161 个旧镜像；旧 `jadeer-jbc`（x64-Release 12-23 12:09，批次 6 之前）与新 `jadeer-jbc` 的 **validate/info/dump 输出逐字节相同（161×3）**；旧 `jadeer-vm` 与新 `jadeer-vm` 执行 **exit+stdout 相同（161/161）** |
| CLI `run` 差分（`cli_run_diff.py`） | 随机 90 个旧 fixture `jadeer run` 旧 seed vs 候选：exit/stdout **0 差异** |
| 旧 `check --json`/`--dump`/`--hir` 回归 | 复用 t6（同一候选字节、同一工作树）：434 个 check --json 签名 0 差异；70 个旧程序 AST dump 0 差异、HIR 仅 Function 头 4 个稳定字段 |
| 发射确定性 | `emit_all.jde` 三次独立 `jadeer build` 的 .jbc sha256 相同（`b9b2e1bf…`）；lambda 合成函数追加顺序固定（模块初始化器 → 顶层函数体声明序 → 类方法体序） |
| 稳定工作树 | `git status --short` 审核前后 sha256 相同（403 行）；`build/selfhost/*`、`fixpoint.txt` 未变 |

---

## 3. 反汇编核对（`w\emit_all.jde` → `emit_all.{jbc,info.txt,dump.txt}`、`main_disasm.txt`、`e05.jbc`）

- **参数/`self` 入口建盒**（`B.make`：`NEW_ARRAY 0; DUP; LOAD_LOCAL 0(raw); ARRAY_PUSH 0; STORE_LOCAL 0(raw)`）；`var acc = k` 被捕获 → `NEW_ARRAY; DUP; LOAD_LOCAL 1; ARRAY_PUSH; STORE_LOCAL 2(raw)`（每执行一次新 cell）。
- **lambda 字面量**：`LOAD_CONST fn("main$lambda$0"); NEW_ARRAY 0; DUP; LOAD_LOCAL 2(raw cell); ARRAY_PUSH; DUP; LOAD_LOCAL 0(raw self cell); ARRAY_PUSH; JO_MAKE_CLOSURE 0`——与契约 §6.4(4) 一致且含必需的 `DUP`（`JO_ARRAY_PUSH` 栈效应 `[arr, v] → []`，`vm.c:1917` 实证 `stack_len -= 2`）。捕获顺序 = 首次引用源位置序（acc, self）。
- **lambda 函数记录**：`#6 "main$lambda$0" arity=1 locals=4 consts=6 code=26 ex=0 flags=- super=#7 "A"`：locals = [c][acc 捕获][self 捕获][temp]；`is_lambda` 不改记录布局；`has_super_target` 写 flags.bit2 + 尾随类引用；`JO_LOAD_SUPER "m"` 的接收者为 `LOAD_LOCAL 2; CONST 0; ARRAY_GET`（解盒 self）。
- **盒感知读写**：读 `LOAD_LOCAL 1; CONST 0; ARRAY_GET 0`；写 `STORE t3; LOAD_LOCAL 1; CONST 0; LOAD t3; ARRAY_SET 0`（原地写 cell，闭包共享）。
- **方法引用**：`LOAD_LOCAL 0 (b); LOAD_CONST fn("B.m"); JO_BIND_METHOD 0`（静态解析，不用 `JO_LOAD_METHOD`；直接调用 `b.m()` 仍 `JO_LOAD_METHOD "m"`）。
- **动态调用**：`LOAD f; STORE c; <arg>; STORE t1; LOAD c; JO_CALLABLE_ARITY; STORE k; LOAD k; CONST n; JO_EQ; JUMP_IF_TRUE ok; LOAD k; CONST n; JO_CMP_LT; JUMP_IF_FALSE L; throw "missing required argument"; L: throw "too many positional arguments"; ok: LOAD c; LOAD t1; JO_CALL 1`——callee 一次、实参先于编号检查、失败先于目标体、`TypeError` 经 `exception.new` + `JO_THROW` 可捕获；调用方 `try` 的异常表 `[0] start=170 end=201 handler=201` 覆盖整段抛出代码。
- **`is Callable`**：`LOAD; JO_IS_CALLABLE 0`（`is not` 再 `JO_NOT`）。**`as Callable`**（源 any）：`LOAD; DUP; IS_CALLABLE; JUMP_IF_TRUE ok; POP; <throw TypeError>; ok:`；**`as Callable?`** 失败分支 `POP; LOAD_NULL`；源 `Callable`/`Callable?` → 原值。
- **`==`/`!=`**：`JO_VALUE_EQ`（`!=` 再 `JO_NOT`）；**print**：`stdout.write; print.render; LOAD f; CALL 1`（`Callable?` 经既有 `?` 递归门禁）。
- **for 每轮新 cell**：`ARRAY_GET elem → STORE t; NEW_ARRAY; DUP; LOAD t; ARRAY_PUSH; STORE_LOCAL i(raw)`，随后 lambda raw 读槽 i。
- **lambda 自身异常表/行表**（`e05.jbc`）：`#1 "main$lambda$0" … ex=1 flags=lines`，`[0] start=0 end=14 handler=14 kind=except cls=ValueError`；行表 `0..3=4 4..8=5 9..13=6 14..14=7 15..20=8` 与源码行一致；未捕获 `raise` 的 trace 为 `at main$lambda$0:4`。
- 四个新 opcode 在所有镜像中 operand 均为 0（`JO_IS_CALLABLE 0`/`JO_MAKE_CLOSURE 0`/`JO_CALLABLE_ARITY 0`/`JO_BIND_METHOD 0`）。

---

## 4. 独立探针（`probes/`，`report_e.json`，`run_e.log`）

35 条发射聚焦探针 **35/35 通过**（ext 运行期 + 2 个多文件项目；e08 与 oracle 同接受）：out 写回进入被捕获 cell 并在 lambda 内可见；调用方 `finally` 在编号 TypeError 后执行且异常继续传播（exit 1）；`with` 体内编号 TypeError → `_exit(error)` 收到非空 error 且异常传到 with 外的 `except`；lambda 内 `try/except` 自有异常表；实参副作用先于编号检查且顺序正确（`2 1 2`）；callee 副作用恰一次；带默认值形参被捕获（prologue 后建盒，`mk()()`=3、`mk(5)()`=7、`mk(b=7)()`=8）；`_init` 中捕获 self 的闭包存入字段后调用看到新字段值；match/except/with 绑定每次新 cell（`0 10 20`、`m0 m1`、`a b`）；lambda 内循环 + 嵌套动态调用 + 实参中闭包（temps 不串槽）；`print(Callable?)` null/非 null 与 oracle 逐字节一致；8 参动态调用与 7 参拒绝；10 个捕获的求值顺序；编号错误穿过两层 lambda 帧到调用方 handler；lambda 内 `self.get` 方法引用 / `self.bump()` 调用；动态结果赋给/`+=` 捕获 cell；lambda 处于 callee 位置立即调用；捕获 cell 作 match 主题/with 实参；参数在 lambda 创建前被改写后共享同一 cell（`mk(5)()`=11）；被捕获的 Callable 变量重绑后闭包看到新函数；`while`/`if` 条件中的动态调用；字符串拼接中的捕获变量；嵌套容器中闭包的 print；项目模式下 lib 类方法内 lambda 的 `super`/`self` 与导入类的绑定方法引用。

另：DA 不动点不会放过"循环内先创建捕获闭包后赋值"（`CaptureNotInitialized`，与同位置裸读的 `UnassignedLocal` 一致），因此不存在读到未建盒槽的路径。

复用 t6 的 329 条探针（同一候选字节 `596a433d…`）：328 通过，唯一失败为前端 F-1（表达式体跨行，非发射问题）。

---

## 5. 发现

### F-E1（low，t3 发射缺陷；D-04 不门禁但语义相反）动态调用编号错误的 TypeError 文案对调

- 位置：`compiler/src/bytecode/emitter.jde emit_callable_call`：`k < n → JUMP_IF_FALSE too_many; throw "missing required argument"; too_many: throw "too many positional arguments"`，其中 `k = JO_CALLABLE_ARITY`（期望实参数）、`n = argc`。`k < n` 即**实参过多**，却落到 "missing required argument"；`k > n`（实参不足）跳到 "too many positional arguments"。
- 复现：`func g(a: int) -> int: return a`；`var f: Callable = g`；`try: var r: any = f() except TypeError as e: print(e.message)` → native **"too many positional arguments"**（oracle "missing required argument 'a'"）；`f(1, 2)` → native **"missing required argument"**（oracle "too many positional arguments"）。lambda 目标同样对调。
- 根源：契约 §6.4(5) 伪码的分支标签本身写反，t3 按伪码实现（t6 已记录为 F-6）。
- 建议：交换两条 `emit_throw_typeerror_literal` 的文案（或交换跳转目标），并在契约 §6.4(5) 登记 errata。c18/c19/c25 等门禁只断言"可捕获 + 不进目标体 + 实参已求值"，不受影响。

### F-E2（low，降低/发射接口缺口；与 t6 F-3 同根）模块限定的 Callable 变量作 callee / 模块限定调用结果再调用 → `EmitError`

- `lower_call` 仅以 `callee.sema_type == "Callable"` 识别动态调用；`import lib`/`import lib as l` 的成员在 Sema 为 `SymbolKind.Unknown`（`sema_type == ""`），于是：
  - `print(lib.lib_cb(1, 1))` / `l.lib_cb(1, 1)` → 降低为实例方法调用 → **emit `EmitError: method call not resolved to an instance method in minimal emitter: .lib_cb`**（读取 `var f: Callable = lib.lib_cb; f(1, 1)` 正常）；
  - `print(lib.mk()())` / `l.mk_inc()(5)` → 外层调用 `kind="expr"` → **emit `EmitError: call kind not supported in minimal emitter: expr`**（`from lib import mk; mk()()` 正常）。
- 期望：契约 §5.7/§2.5（Sema 通过的程序不应由 emit 兜底；native 已支持读取 `lib.cb`，则调用形态应一致）。oracle 对一切 `lib.x` 报 `UnsupportedSemanticFeature(ModuleValue)`，故非 parity 缺陷、195/195 不受影响。
- 建议：`lower_call` 对 MemberExpr callee 的模块别名/模块名对象解析 `HirExport`：`kind=="global"` 且类型 `Callable` → `HirCallExpr{kind:"callable", callee_expr=HirGlobalExpr}`；callee 为 `HirCallExpr` 且其 `type_name=="Callable"` → 同样生成 `kind="callable"`。更彻底的做法是 Sema 解析模块限定导出（同时修复 `var f: Callable = lib.bad` 逃避 D-02，见 t6 F-3）。

### F-E3（info → 需 t9 写入契约 errata）契约 §6.4(2)/(4) 伪码缺少保留数组的 `DUP`

- `JO_ARRAY_PUSH` 为 `[arr, value] → []`（`vm.c:1917-1929`），建盒与 captures 循环必须 `NEW_ARRAY; DUP; <value>; ARRAY_PUSH`。t3 发射正确（反汇编实证），t3 README §4.4 已提请 errata；契约正文尚未更新（§13 为空）。

### F-E4（info → 需 t9 写入契约 errata）`JO_IS_TAG` selector 3..6 标量扩展

- 契约 §6.2/`RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT` 原规定 selector >2 非法；t3 emitter（`emit_as_scalar`）与 t4 runtime 以 append-only 方式追加 3=int/4=float/5=bool/6=String（captain 已批准，t3 README §4.3）。属既有 opcode 语义扩展，需在契约 §6.2/§13 与字节码格式契约后记登记；旧镜像（selector 0..2）语义不变。

### F-E5（info，既有）行表仅在函数含 `raise` 时发射

- `line_table_needed` 为既有机制：lambda 内用户 `raise` 的未捕获 trace 带正确帧名与行号（`at main$lambda$0:4`），但 VM 运行期错误（如 `range`）报 `main$lambda$0:0`——与具名函数完全一致（`div:0`/`main:0`），非本批回归。

### F-E6（info，既有且一致）整数/浮点除零为不可捕获的 VM 运行期错误（`div-zero`，exit 5）

- 具名函数、`main`、lambda 行为一致（`try/except ZeroDivisionError` 不捕获）；属既有边界，与闭包无关。

### F-E7（info，既有）类/枚举/接口目标的 `as` 失败通道仍为 `str.at("",0)` 宿主错误（非可捕获 TypeError）

- t3 README §8 已声明；本批只对 `Callable` 与标量目标实现 oracle 的 TypeError/null 语义，旧字节/旧语义优先。契约 §2.2 只规定 `as Callable`，不构成偏差。

---

## 6. 静态审查备注（正向核对）

- 所有具名局部读写均经 `emit_load_local_slot`/`emit_store_local_slot`（`HirLocalExpr`、`HirLocalTarget`、复合赋值、out 写回、except 活跃异常副本）；raw 读写仅出现在：参数/`self` 入口建盒、`HirVarInitStmt` 建盒、`emit_bind_local_new_box`、lambda 捕获槽（必须是 cell 本身）、out 实参盒构造（既有）。
- 绑定事件全部改用 `emit_bind_local_new_box`：`var`、`for` 目标、match 绑定/`as`/array-rest/map-rest、`with` 别名、`except ... as`；普通赋值/复合赋值/out 写回原地 `ARRAY_SET`（共享 cell）。非 boxed 局部退化为原单条指令（467 个旧 fixture 字节不变实证）。
- lambda 合成函数走既有 `emit_function`：`arity = param_count`、`local_count = len(locals)+temp_count`（体发射后计算）、异常表/行表/`unsupported_params`/super 目标沿用；入口建盒只遍历 `i < param_count`，不触碰 `locals[arity..]` 捕获槽。
- 动态调用的 callee/实参/arity 存帧临时槽（GC 根）；`emit_throw_typeerror_literal` 经 `ensure_exception_class_table` + `builtin_exception_ref("TypeError")` + `exception.new` + `JO_THROW`。
- GC 根纪律：lambda 求值期间 `[fn][arr][cell…]` 在操作数栈；建盒前值已存临时槽；`as` 检查期间原值留在栈上跨过 `exception.new` 分配。
- 诊断不外泄：L1/L2/L3/ext reject/reject_ok 共 70 条负例与官方 202 条门禁均无 emit 阶段诊断；emit 阶段错误仅出现在 `any` 调用（既有边界）与 F-E2 的模块限定形态。
- 四个新 opcode 的 emitter 错误路径（函数下标/捕获槽越界/缺 receiver/缺 callee/非法标量目标）均记录 errors 不落盘。

---

## 7. 复现命令（仓库根 `S:\jadeer`）

```powershell
# 候选（已存在）与门禁
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\jadeer-t7-review\candidate_t7.jbc
$env:JADEER_STAGE1='C:\temp\jadeer-t7-review\candidate_t7.jbc'
python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 $env:JADEER_STAGE1
python compiler\fixtures\closures_t3_tests\closures_t3_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 $env:JADEER_STAGE1 --report C:\temp\jadeer-t7-review\t3_run_report.json
Remove-Item Env:JADEER_STAGE1
# 旧字节 / 旧镜像工具与 VM / CLI run 差分
python C:\temp\jadeer-t7-review\harness\jbc_byte_diff.py
python C:\temp\jadeer-t7-review\harness\old_image_diff.py
python C:\temp\jadeer-t7-review\harness\cli_run_diff.py
# 反汇编
runtime-native\out\build\x64-Debug\jadeer.exe build C:\temp\jadeer-t7-review\w\emit_all.jde -o C:\temp\jadeer-t7-review\w\emit_all.jbc   # JADEER_STAGE1=候选
runtime-native\out\build\x64-Debug\jadeer-jbc.exe dump C:\temp\jadeer-t7-review\w\emit_all.jbc
# 发射聚焦探针
python C:\temp\jadeer-t7-review\harness\probe_run.py runtime-native\out\build\x64-Debug\jadeer.exe C:\temp\jadeer-t7-review\candidate_t7.jbc runtime\target\release\jadeer.exe C:\temp\jadeer-t7-review\probes C:\temp\jadeer-t7-review\report_e.json
```

F-E1 复现：`w\` 下 `func g(a: int) -> int: return a` + `var f: Callable = g`，`try: var r: any = f() except TypeError as e: print(e.message)`（见本报告 §5）；反汇编 `w\main_disasm.txt` 第 25–42 条。
F-E2 复现：t6 报告 `C:\temp\jadeer-t6-review\probes2\q04…q08`、`probes3\s42_project_module_qualified_callable_var_call`。

---

## 8. 文件索引（`C:\temp\jadeer-t7-review\`）

- `candidate_t7.{jbc,json}`、`candidate_t7_build.{log,meta}`、`candidate_t7_validate.log`
- `jbc_byte_diff.log`、`jbc_byte_differential.json`、`old_images\`（161 个旧 seed 镜像）
- `old_image_diff.log`、`old_image_tool_vm_differential.json`、`cli_run_diff.log`、`cli_run_differential.json`
- `compare_native_full.{log,json}`、`compare_native_info.{log,json}`、`t3_run.{log,json}`
- `probes\`、`report_e.json`、`run_e.log`；`w\`（`emit_all.jde/.jbc`、`emit_all_dump.txt`、`emit_all_info.txt`、`main_disasm.txt`、`e05.jbc`、DA/trace 探针源）
- `harness\`：`jbc_byte_diff.py`、`old_image_diff.py`、`cli_run_diff.py`、`gen_e.py`、`probe_run.py`、`show_fail.py`、`show_ids.py`
- `emitter_diff.txt`（审核用 `git diff` 快照）、`git_status_before.txt`、`git_status_after.txt`
