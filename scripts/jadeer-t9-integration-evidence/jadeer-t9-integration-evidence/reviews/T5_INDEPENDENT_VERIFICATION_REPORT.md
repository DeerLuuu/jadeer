# t5 独立验证报告 — 闭包 / lambda / 函数值 / Callable（批次 6）

- 日期：2026-12-23（Asia/Shanghai）
- 验证者：verifier（`jadeer-closures` 团队工人；attempt `03831f4d-0d38-450c-a82e-148ccc1254e9`）
- 被验对象：`S:\jadeer` 当前工作树（`HEAD 52c8dc1` + 已存在的 t2/t3/t4 与项目 UX 工作树改动）；未修改任何生产源码
- 证据根：`C:\temp\jadeer-t5-verifier\`（原始日志 `logs\`、脚本 `independent\`、候选与中间镜像 `out\`）
- **结论：PASS（未发现阻塞性缺陷；4 项验收标准全部通过）**

本报告的全部门禁数字来自**验证者在临时目录独立构建的工具链与自写脚本**，不是实现者 harness 的输出。
实现者提供的 `docs/probes/closures/compare_native.py` 与 t3 fixture harness 只作为交叉复核（同样全绿，见 §3、§8）。

---

## 1. 独立构建与环境

| 项 | 值 |
|---|---|
| 编译器 | MSVC 19.44.35217.0（VS 2022），CMake 3.31.6-msvc6，Python 3.11.9 |
| 独立构建 | `cmake -S S:\jadeer\runtime-native -B C:\temp\jadeer-t5-verifier\build -G "Visual Studio 17 2022" -A x64` → `cmake --build ... --config Debug` → **exit 0** |
| 全新 `jadeer.exe` | 148,992 B sha256 `f57614a3a221f75209085b8e54f1de7c58a1a3c0da29acf4cab481af16db4dac` |
| 全新 `jadeer-vm.exe` | 446,464 B sha256 `67451fa62503e81370a24db8d151bee87c204f1723f594e6e0c2370dc68c7f0b` |
| 全新 `jadeer-jbc.exe` | 496,128 B sha256 `77fdd575c9bc2806dd8e38aded3b4559edd43180b9e3bc18042af55fe59be1ea` |
| 基线树 | `git archive HEAD` → `baseline-tree\`，在临时目录另建 `baseline-build\Debug\`（HEAD 版 `jadeer`/`jadeer-vm`/`jadeer-jbc`，仅用于旧行为差分；`git worktree` 未使用、仓库未写入） |
| Rust oracle | `S:\jadeer\runtime\target\release\jadeer.exe`，`jadeer 0.1.0`，4,398,592 B（未运行和修改任何 oracle 源码） |
| 测试数量 | 新 ctest：29 个（24 旧 + 5 闭包新测试）；旧 fixture 集：434 顶层 + 33 项目目录 = 467 项（与 t3 一致） |

说明：`baseline-tree` 是 `git archive HEAD`（52c8dc1，尚未包含 t1 开工时工作树里已存在的项目 UX 改动），因此“HEAD 版 CLI vs 当前 CLI”的旧行为比较比“开工基线 vs 当前”更强；唯一差异是顶层 `jadeer --help` 文案多了工作树里**本批之前**就有的 `new/init` 与 Unicode C-prime 说明（见 §4.4），与闭包无关。

## 2. 单 stage 候选（E1/E2）

用**当前 seed**（`S:\jadeer\build\selfhost\stage1.jbc`，1,235,294 B，sha256 `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9`）与**全新 `jadeer.exe`** 编译**当前 `compiler/src`**：

```
$env:JADEER_STAGE1 = S:\jadeer\build\selfhost\stage1.jbc
C:\temp\jadeer-t5-verifier\build\Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o C:\temp\jadeer-t5-verifier\out\candidate-stage1.jbc `
    --diagnostics-json C:\temp\jadeer-t5-verifier\out\candidate-stage1.json
```

| 项 | 值 |
|---|---|
| build exit | 0（耗时约 261 s，Debug VM 运行 stage1；`candidate-stage1.json`：`ok=true`，0 diagnostics） |
| 候选字节 / SHA-256 | **1,279,731 B / `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`** |
| `jadeer-jbc validate`（全新工具） | `valid C:\temp\jadeer-t5-verifier\out\candidate-stage1.jbc`，exit 0 |
| 可复现性 | 与实现者既有构建产物 `C:\temp\closures_t3\candidate-emitter2.jbc` **逐字节相同**（SHA 相同；该文件不是本次证据来源，只作交叉核对） |
| 自举安全 | **旧 seed 能编译新 `compiler/src`** 且产物 validate 0；`compiler/src` 中 `func\s*\(` 仅 4 处且全部是注释（无 lambda 语法）。未运行 stage2/stage3，未写 `build\selfhost` |
| 固定点未变 | 验前/验后 `build\selfhost\{stage1,stage2,stage3}.jbc` 均为 `52d22269…`、1,235,294 B；`fixpoint.txt` 未动 |

候选镜像头信息（`jadeer-jbc info`）：`JADEERBC v2`、`pool: 20040 records`、`root: #20039 module "main"`、`module "main" functions=912 globals=5`、池内 `fn=912` 等（完整 230 KB 输出见 `logs\jbc_info_fresh_candidate.txt`）。

> 未运行/未落盘三级固定点；全程只生成一个 stage 候选。

## 3. oracle 探针重放与 native 全量对拍（A 组）

### 3.1 oracle 侧重放

| 命令 | 结果 |
|---|---|
| `python docs\probes\closures\run_probes.py --report logs\oracle_probes_report.json` | **`oracle probes: 202 run, 202 passed, 0 failed`**，exit 0（10.2 s） |
| `python docs\probes\closures\gen_cases.py --check` | **`measure check: 202 cases, 0 differ`**，exit 0（`cases.json` mtime 未变，未写回） |

### 3.2 自带 `compare_native.py`（交叉复核，非主证据）

```
$env:JADEER_STAGE1 = C:\temp\jadeer-t5-verifier\out\candidate-stage1.jbc
python docs\probes\closures\compare_native.py --native C:\temp\jadeer-t5-verifier\build\Debug\jadeer.exe `
    --stage1 $env:JADEER_STAGE1 --report C:\temp\jadeer-t5-verifier\logs\compare_native_gate.json
```

**`native compare: 195 selected, 195 passed, 0 failed (ext,parity,reject_ok)`**，exit 0（30.9 s；`logs\compare_native_gate.json`）。

### 3.3 验证者自写独立对拍器（主证据）

`independent\independent_compare.py` 从契约 §1.4/§8.2/§9.1 自行实现（不 import/不调用 `compare_native.py`）：
自行物化 202 条源、自行解析 oracle `semantic[...]` + caret、自行解析 native `check --json`；
**并额外做了自带对拍器未做的两件事**：

1. 对每个被拒绝的 case 再跑 `jadeer build -o <新文件>`，要求 exit 4 且**不写 `.jbc`**；再跑 `jadeer run`，要求 exit 4 且 **stdout 为空**；
2. 对每个被接受的正例再走 **`jadeer build` → 全新 `jadeer-jbc validate` → 直接 `jadeer-vm <image>`** 这条第二执行路径，与 oracle 期望的 exit/stdout 逐字节比较。

结果（`logs\independent_compare.log` / `logs\independent_compare_report.json`）：

```
independent compare: 202 selected, 202 passed, 0 failed
  classes: {'parity': 92, 'reject_ok': 9, 'info': 7, 'ext': 94}  parity levels: {'L1': 6, 'L2': 29, 'L3': 1}
```

| 类别 | 结果 | 说明 |
|---|---|---|
| parity 正例 | 56/56 | `jadeer run` exit 0、stdout 与 oracle 逐字节相同；且 build→validate→jadeer-vm 路径同样相同 |
| parity L1 | 6/6（ce01–ce06） | 每条 oracle primary semantic 诊断的 `(code, message, startLine, startColumn, endLine, endColumn)` 在 native `phase="sema"` 诊断中**按序逐项相等**（按 oracle 码过滤后的列表完全相等，且在所有 sema 诊断中为有序子序列） |
| parity L2 | 29/29 | native 拒绝（exit 4 / ok=false），至少一条 native 诊断码 ∈ oracle primary semantic codes |
| parity L3 | 1/1 | ce35：native 编译失败（诊断任选） |
| ext run | 69/69 | `jadeer run` 与 `native_expect` 的 exit/stdout 相同；build→validate→jadeer-vm 同样相同 |
| ext reject | 25/25 | exit 4、ok=false、诊断 code ∈ 期望集合（`"*"` 为任意编译失败） |
| reject_ok | 9/9 | exit 4、ok=false（D-01/D-02）；实测码：ro01 `UnknownKeywordArgument`，ro02/ro03 `InvalidSpreadArgument`，ro04–ro09 `UnsupportedCallableSignature`（按独立报告 `native_codes`） |
| info | 7/7 已记录（不门禁） | 见 §6 备注 |

**被拒绝 case 的 no-image 证据**：70 条被拒绝 case（parity 36 + ext reject 25 + reject_ok 9）全部 `check exit==4`、`ok==false`、`diagnostics>=1`、`build exit==4` 且输出文件不存在、`run exit==4` 且 stdout 为空。
**正例的第二条 VM 路径**：125 条（parity 正例 56 + ext run 69）全部 `build exit 0` → `jadeer-jbc validate exit 0` → `jadeer-vm` exit/stdout 与期望相同。

`compare_native.py` 与自写对拍器分别独立得到 195/195 与 202/202，结论一致。

## 4. 独立边界语料（59 条，全部 PASS）

`independent\extras.py` 是验证者按契约 §3–§5 新写的边界语料（不复制探针）：**11 条 parity**（同时跑 Rust oracle 与 native，并走 build→validate→jadeer-vm）、**35 条 ext 正例/run_exit**（期望输出由契约手工推导）、**13 条负例**（10 reject + 3 reject_ok；reject_ok 另证 oracle 接受）。结果 **59 selected / 59 passed / 0 failed**（`logs\extras.log`、`logs\extras_report.json`）。

| group | 条数 | 代表 case |
|---|---|---|
| method_ref | 4 | px01 接收者表达式只求值一次 + 静态解析；px02 子类引用打印声明类；px03 绑定方法跨帧存活/不同 receiver 不等；ex30 lambda 调用捕获的绑定方法并观察字段变更 |
| dynamic_call | 1 | px04 `any` 结果复用、`as int`、二次 `as Callable` 调用 |
| print/equality/containers | 4 | px05 容器内函数/静态/绑定/null 打印；px06 相等/身份/`in`/tuple 相等；ex31 tuple/array/dict/nullable 中闭包调用 |
| call_syntax/generics | 3 | px07 静态调用默认/关键字参数带 Callable；px10 `[T: Callable]` 上界显式类型实参 + 泛型函数引用为字段；ex07 泛型函数内 lambda 捕获类型参数 `T` 并返回 `T` |
| nullable/is_as | 3 | px08 可空 Callable 参数早退收窄；ex17 `is/as`、失败 `as Callable?`→null、`as Callable` 失败被捕获；ex32 可空字段拷入局部后收窄调用 |
| capture（共享/重影/初始化/只读/传参） | 10+ | ex01 `except ... as e` 绑定捕获并逃逸；ex02 match 绑定在每轮循环独立 cell；ex09 参数重绑定共享；ex10 两个 frame 计数独立；ex11 for 变量每轮 cell、闭包内修改互不影响；ex12 三层嵌套共享 cell；ex13 bool/float cell；ex24 lambda 局部被内层传递捕获；ex33 两闭包共享 + 外层写晚绑定；ex34 参数遮蔽外层；nx03 match 绑定写 → `AssignToConst`；nx04/nx05 分支未定赋值 → `CaptureNotInitialized` |
| edge escape/lifetime | 5 | ex15 while 体内局部闭包逃逸；ex16 with 别名闭包逃逸；ex14 200 轮闭包↔holder 环压力（输出 219900）；ex28 跨模块（lib 返回捕获闭包、lib 模块级 lambda `<closure lib$lambda$2>`、main `<closure main$lambda$0>`、lib 闭包跨模块改 cell）；ex35 三层嵌套 + self 字段 + lambda 局部 + 多闭包共享（输出 `5 13 13` / `31 52 52`） |
| self/super/init/static | 5 | ex03 两级嵌套 lambda 内 `super.who()/super.val()`；ex04 两级嵌套 lambda 修改 self 字段；ex21 `_init` 内 lambda 捕获 self；ex23 模块全局/static 在调用时读；ex20 字段初始化 lambda + 后赋 lambda |
| exceptions/control flow | 4 | ex08 lambda 内 raise / 外层捕获用户异常；ex25 lambda 内 try-finally-return 顺序（`fin 2 / fin 0 / 20 -1`）；ex22 lambda 内 for/while/return/continue；ex26/ex27 未捕获 TypeError：`as Callable` 失败 exit 1、arity 失败 exit 1（stdout 仅调用前已打印内容） |
| lambda syntax/identity/naming | 4 | ex05 同一模块 lambda ordinal 按词法序 0..3；ex06 空捕获 lambda 每次求值新对象（`mk()==mk()` false）；ex19 立即调用 lambda + 条件表达式；ex36 void lambda / pass / 返回 |
| recursion | 1 | ex29 捕获可空 cell 的自递归 fib（55 0） |
| reject / reject_ok | 13 | nx01 **项目模式 lib 模块负例归属**：`module="lib"`、`file` 指向 `lib.jde`、码 `CaptureNotInitialized`；nx02 lambda 内 break→`BreakOutsideLoop`；nx06/nx07 默认参数目标→`UnsupportedCallableSignature`（reject_ok）；nx08 动态调用关键字→`UnknownKeywordArgument`（reject_ok）；nx09 lambda 在默认参数→`NotConstantExpression`；nx10 返回类型不匹配→`ReturnTypeMismatch`；nx11 静态方法嵌套 lambda 的 self→`InvalidSelfUse`；nx12 捕获 out 形参→`CaptureOutParameter`；nx13 Callable 作 `len` 操作数被拒绝 |

所有 ext 正例还证明了 oracle 对同一源拒绝（lambda 语法不存在）；所有 reject 还证明 oracle 接受（reject_ok）或 native 诊断码命中期望集合。

### 4.1 对契约边界清单的覆盖映射

| 验收边界 | 证据（探针 + 独立 extras + 报告） |
|---|---|
| 函数类型/可空/推断 | c02–c04、c26、c25、mx03/mx04、i02；px08、px10、ex17、ex32；ce05/ce17/ce24–ce26/ce28/ce37 |
| 按值/按引用捕获、共享、重影、初始化、只读 | l10–l27、mx05–mx08、le01/le02/le11/le23；ex01/ex02/ex09–ex13/ex16/ex24/ex33/ex34；nx03–nx05/nx12 |
| 嵌套/逃逸/递归 | l16–l19、l22–l24、l26、l34、l35；ex12、ex14、ex15、ex24、ex29、ex35 |
| self/字段/静态 | l28–l32、c08、c11、c16；ex03、ex04、ex20、ex21、ex23、ex30、ex35 |
| 异常/match/with/调用语法/泛型/抽象/trait/interface | l39–l43、l47、l48、l57、l58、l60、l62、i01–i16、mx08；ex01、ex02、ex03、ex08、ex16、ex22、ex25、px07、px10 |
| GC 循环/压力 | l51–l53、ex14；自写 C harness 见 §5 |
| 跨模块/项目模式 | cm01–cm07、l54–l56；ex28（正向）、nx01（负向模块归属） |
| 负例 L1/L2/L3 + 不写镜像 | 独立对拍器 202 条中的 70 条被拒绝 case 全量检查（见 §3.3） |

## 5. GC / 生命周期（独立 C harness，非实现者测试）

验证者在 `independent\gc-harness\` 自写 C 程序（`gc_harness.c`；临时 CMake 工程用 `add_subdirectory(S:/jadeer/runtime-native)` **重新编译**当前未改动的 runtime，链接新 `jadeer_rt.lib`），只使用公共 API：`j_bc_load_file`、`j_vm_run`、`j_gc_collect`、`j_gc_set_stress`、`j_gc_object_count`、`j_root_push`。流程：

- 与 `jadeer-vm` 相同方式 root module/name/entry/result，加载镜像后强制 GC，记录 `objects_base`；
- 调 `main` 1 次 → GC → 记录 `after1`；再调 `main` `iterations-1` 次 → GC → `after_batch`；再重复整批 → GC → `after_second_batch`；
- 分别在 **stress=0（普通）** 与 **stress=1（每次分配前强制全量 GC）** 下运行；
- 断言：`after1/after_batch/after_second_batch <= base` 且 `after_batch == after_second_batch`。

镜像（由新 `jadeer` + 候选编译）：`l51_closure_cycle_with_array`、`l52_closure_self_reference_cycle`、`l53_many_closures_stress`、`ex14_closure_cycle_stress_200_rounds`、`ex15_while_body_local_escape`、`ex33_shared_cell_two_closures_and_outer_write`、`ex35_nested_three_level_with_self_and_local_escape`。

| 镜像 | base | 普通 5 次后 | stress 2 次后 | 再一批后 |
|---|---|---|---|---|
| l51 | 18 | 18 | 18 | 18 |
| l52 | 16 | 16 | 16 | 16 |
| l53 | 29 | 29 | 29 | 29 |
| ex14（200 轮闭包环） | 35 | 35 | 35 | 35 |
| ex15 | 30 | 30 | 30 | 30 |
| ex33 | 44 | 44 | 44 | 44 |
| ex35（三层嵌套+self） | 56 | 56 | 56 | 56 |

**14/14 次运行 OK（无对象计数增长）**；完整输出见 `logs\gc_harness_runs.log`，构建日志 `logs\gc_harness_build.log`。这说明闭包、cell、捕获数组及闭包↔cell↔array 环在普通与 stress GC 下都被精确回收，且 stress 模式（每次分配前 GC）下执行结果/对象计数仍正确。

另外全新构建的 `ctest -C Debug`（29 个测试：24 旧 + `test_is_callable`/`test_make_closure`/`test_callable_arity`/`test_bind_method`/`test_closure_call` 5 个新测试）**29/29 passed（24.02 s）**，日志 `logs\ctest_fresh_debug.log`。

## 6. `info` 存档（不门禁）实测记录

通过独立对拍器重跑 7 条 info（细节在 `logs\independent_compare_report.json` 的 `detail`）：

- `inf01`（D-03）：native **不做实参类型复查**，进入目标体先打印 `BODY`，随后 `runtime error bad-tag`、exit 5（oracle 则绑定期抛 TypeError 并被捕获）。与契约 D-03“可能正常结束/出错/抛异常”一致，仅为存档。
- `inf02`/`inf03`/`inf04`（默认/varargs/out 目标）：native 在引用点 `UnsupportedCallableSignature` 拒绝（D-02），符合 v1 收窄。
- `inf05`（any 值动态调用）：native 仍在 emit 阶段 `EmitError`（既有 any 动态调用边界，非本批目标）。
- `inf06`/`inf07`：未捕获 `TypeError`（arity）/ 被调方 `ValueError` 均 exit 1，正常输出未继续。

## 7. 旧行为回归（D 组）— 全部通过

### 7.1 验证者自写旧 fixture 差分（主证据）

`independent\legacy_diff.py`（旧 fixture 集由 `git archive HEAD` 的 `compiler/fixtures` 定义：**434 顶层 .jde + 33 项目目录 = 467 项**；当前工作树里这些旧 fixture 与 HEAD 仅换行符差异，归一化后 0 处不同）。每项做 5 组比较，全部使用全新构建工具：

1. **旧 seed vs 候选**（全新 CLI）：`build` exit；成功时 `.jbc` **SHA-256 逐字节相同**（161/161）且候选镜像 validate 0；失败时双方均不写镜像（306/306，旧 fixture 负例）。
2. **旧 seed vs 候选**：`check --json` exit 与**完整解析后的诊断 JSON 文档**完全相等（467/467）。
3. **旧 seed vs 候选**：`run` exit/stdout/stderr 相同（仅对 `jadeer` 自身产生的临时镜像路径 `jadeer-<pid>-<n>` 做归一化；普通程序无差异）。
4. **HEAD 原始 CLI（旧 seed） vs 全新 CLI（旧 seed）**：`build` exit+镜像 SHA、`check --json` 文档、`run` exit/stdout/stderr 全部相等（467/467）。
5. **HEAD 原始 `jadeer-vm` vs 全新 `jadeer-vm`**（旧镜像上）以及**全新 VM 跑候选镜像**：exit/stdout/stderr 相等（161 个正例全部）。

结果（`logs\legacy_diff.log`、`logs\legacy_diff_report.json`）：**467 fixtures（434 顶层 + 33 项目）: 467 passed, 0 failed（173 s）；build positive=161 negative=306 bytes_identical=161 vm_positive=161**。

（首轮 harness 曾把“无 main 的旧 fixture 被 `jadeer run` 报 `no function named 'main'` 时 stderr 里含 `jadeer-<pid>-<n>` 临时路径”记为差异；确认只是路径不同后，只对该临时路径做归一化并整轮重跑，得到 467/467。这是 harness 归一化缺陷，不是产品缺陷。）

### 7.2 旧镜像 / 旧工具输出

用 HEAD 原始 `jadeer-jbc.exe` 与全新 `jadeer-jbc.exe` 对 `build\selfhost\{stage1,stage2,stage3}.jbc` 分别执行 `validate`/`info`/`dump`：**9/9 组合 exit 0 且输出逐字节相同**（dump 各 17,343,750 B；info 各 224,690 B）。日志 `logs\jbc_old_image_diff.txt` 及 `logs\jbc_cmp_*.txt`。旧镜像没有被修改（§2 哈希）。

### 7.3 旧 probe 语料（oracle 重放 + 既有 compare_native 复核）

| 语料 | oracle 重放 | 既有 `compare_native.py`（全新工具 + 候选） |
|---|---|---|
| batch1 | 285/285（仅 oracle 重放） | —（该语料只有 run_probes） |
| call_syntax | 278/278 | 263/263 |
| exceptions | 218/218 | 199/199 |
| generics_abstract | 277/277 | 255/255 |
| match_case | 270/270 | 260/260 |
| with | 229/229 | 214/214 |

全部 exit 0；日志 `logs\legacy_oracle_*.log`、`logs\legacy_native_*.log/json`。

### 7.4 CLI / 诊断 JSON / flags

- 统一 `jadeer` 的 `check --json`、`build -o ... --diagnostics-json`、`run` 在 202 条闭包探针（独立对拍器）+ 467 项旧 fixture 差分 + ctest（`test_jadeer_cli`、`test_jadeer_cli_integration`、`test_jadeer_project_commands`）中被实际调用；JSON 文档、exit code 与旧种子/旧 CLI 一致。
- `jadeer --version` 与 `jadeer-vm --version` 与 HEAD 版一致（`jadeer 1.0.0` / `jadeer-vm 0.2.0`）。
- `jadeer check --help`、`jadeer build --help`、`jadeer run --help`、`jadeer-vm --help`、`jadeer-jbc --help` 输出与 HEAD 版逐字节相同（`logs\cli_help_diff.txt`）。
- 顶层 `jadeer --help` 与 HEAD 版有差异，内容是工作树里本批之前已存在的项目 UX 改动（`new`/`init` 子命令、Unicode C-prime 说明）；不是本批闭包改动导致（`logs\help_base_top.txt` vs `logs\help_fresh_top.txt`）。

### 7.5 其他补充证据

- 实现者 t3 fixture harness（只作补充，不作为主证据）用全新工具 + 候选重跑：**127/127 passed**（`logs\impl_t3_fixtures.log`）。
- `git status --porcelain` 验前/验后逐字节相同；`build\selfhost` 三个镜像与 `fixpoint.txt` 哈希未变（`logs\git_status_before.txt`、`logs\git_status_after.txt`、`logs\selfhost_hash_before.txt`）。

## 8. 验收标准逐项结论

| 验收标准（任务卡顺序） | 结论 | 主要证据 |
|---|---|---|
| 1. 闭包/lambda/函数值/Callable 全部契约特性有独立 oracle 对拍证据：正例 native VM stdout/退出码一致，负例诊断按 L1/L2/L3 对齐且不写镜像 | **PASS** | §3.3 自写独立对拍器 202/202：parity 92（56 正例 + L1 6 + L2 29 + L3 1）、ext 94（69 run + 25 reject）、reject_ok 9；70 条拒绝 case 全部 `check exit4/ok=false` + `build exit4` 且不写镜像 + `run exit4` 空 stdout；125 条正例经 build→validate→jadeer-vm 与期望逐字节一致；oracle 重放 202/202、`gen_cases --check` 0 differ |
| 2. 边界覆盖：函数类型/可空/推断、按值与引用捕获/共享/重影/初始化/只读、嵌套/逃逸/递归、self/字段/静态、异常/match/with/调用语法/泛型/抽象/trait/interface、GC 循环/压力/跨模块 | **PASS** | §4 自写边界语料 59/59（parity 11 + ext 35 + reject 10 + reject_ok 3，覆盖表中全部类别）；§3.3 的 202 条探针；§5 GC harness 7 镜像 × 普通/stress 14/14 无对象增长；ex28/nx01 跨模块正负例；ctest 29/29 |
| 3. 旧回归 fixtures、旧镜像、诊断 JSON、CLI、ctest 无回归；compiler/src bootstrap-safe；单 stage 候选 validate 0 并记录哈希 | **PASS** | §7 旧 fixture 差分 467/467（161 镜像逐字节相同；306 负例不写镜像；诊断 JSON 完全相等；run/VM 输出相同；HEAD CLI 对比相同）；旧镜像 validate/info/dump 9/9 逐字节相同；旧 probe 语料 6 个 oracle 重放全过 + 5 个 native 复核 1191/1191；ctest 29/29；§2 候选 1,279,731 B / `596a433d…` validate 0，旧 seed 成功编译新源，`build/selfhost` 未动 |
| 4. 产出 PASS/FAIL 独立报告、原始日志与复现脚本；不修改生产源码 | **PASS** | 本报告 + `reproduce_t5.ps1` + `independent\*.py`/`gc-harness\` + `logs\`（91 个原始文件，约 103 MB）+ `t5_summary.json`；`git status` 验前/验后相同、`build/selfhost` 哈希未变，全部写入均在 `C:\temp\jadeer-t5-verifier\` |

## 9. 差异 / 备注 / 残余限制

- 未发现任何阻塞性差异；所有门禁 0 failed。`info` 存档（7 条）按契约不门禁，其与 oracle 的差异均属已登记的 D-02/D-03/§1.2 边界（见 §6）。
- 唯一与 HEAD 的 CLI 文本差异是工作树里本批之前已有的 `jadeer new/init` 项目 UX 改动（顶层 `--help` 文案）；`check/build/run` 子命令帮助与旧行为逐字节一致。
- 本验证在 Debug 构建下进行（与 t2–t4 实现者证据口径一致）；未运行 Release 三级固定点（按 t9 职责留给集成任务）。
- 未做 ASan 复核（t4 已做 5 个新 ctest 的 ASan；t5 的 GC 独立 harness 使用普通 Debug runtime + stress；ASan 不在 t5 验收条款内）。
- 自写脚本在定稿前的两处 harness 自身修正（非产品问题）：(a) HEAD 版 CLI 需要 `JADEER_SOURCE_ROOT` 指向其 HEAD 导出树（工作树 CLI 已由 VM 提供 Unicode 表）；(b) `jadeer run` 对无 `main` 的旧 fixture 在 stderr 输出含 `jadeer-<pid>-<n>` 的临时镜像路径，已只对该临时路径归一化后整轮重跑。另有 extras 首轮 6 条因验证者源/期望书写错误（oracle 要求显式泛型类型实参、块 lambda 不能直接放调用实参括号内、一处期望手算错误），按契约修正测试后 59/59 通过；未据此改任何生产代码。
- 证据均为临时目录产物；`C:\temp\jadeer-t5-verifier\src`（空目录）、`baseline-tree`、`baseline-build`、`build`、`gc-build`、`out` 可随临时目录清理。

## 10. 证据/脚本索引（绝对路径）

| 路径 | 内容 |
|---|---|
| `C:\temp\jadeer-t5-verifier\independent\independent_compare.py` | 自写 202 探针独立对拍器（含拒绝不写镜像、build→validate→vm 第二路径） |
| `C:\temp\jadeer-t5-verifier\independent\extras.py` | 自写 59 条边界语料 + 执行器 |
| `C:\temp\jadeer-t5-verifier\independent\legacy_diff.py` | 自写 467 项旧 fixture 差分（旧 seed/候选 + HEAD CLI/新 CLI + 旧 VM/新 VM） |
| `C:\temp\jadeer-t5-verifier\independent\gc-harness\gc_harness.c`, `CMakeLists.txt` | 自写 GC 对象计数/stress harness |
| `C:\temp\jadeer-t5-verifier\reproduce_t5.ps1` | 复现脚本（配置/构建/候选/对拍/旧回归/ctest/GC） |
| `C:\temp\jadeer-t5-verifier\t5_summary.json` | 机器可读汇总（哈希与各门禁数字） |
| `C:\temp\jadeer-t5-verifier\out\candidate-stage1.jbc` | 单 stage 候选（1,279,731 B / `596a433d…`） |
| `C:\temp\jadeer-t5-verifier\out\candidate-stage1.json` | 候选编译诊断 JSON（ok=true，0 诊断） |
| `C:\temp\jadeer-t5-verifier\logs\` | 原始日志（`independent_compare.log/json`、`extras.log/json`、`legacy_diff.log/json`、`ctest_fresh_debug.log`、`oracle_run_probes.log`、`oracle_gen_cases_check.log`、`compare_native_gate.log/json`、`legacy_*.log/json`、`gc_harness_runs.log`、`jbc_*.txt`、`cli_help_diff.txt`、`git_status_*.txt`、`candidate_*.log/json` 等） |
| `C:\temp\jadeer-t5-verifier\logs\independent_compare_report.json` | 202 条逐条 checks/detail（L1 want/got、native codes 等） |
| `C:\temp\jadeer-t5-verifier\logs\extras_report.json` | 59 条逐条 checks/detail | 
| `C:\temp\jadeer-t5-verifier\logs\legacy_diff_report.json` | 467 项逐项结果 |

### 复现命令（要点；完整见 `reproduce_t5.ps1`）

```powershell
$ev = 'C:\temp\jadeer-t5-verifier'
$cmake = 'Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
# 1) 独立构建
& $cmake -S S:\jadeer\runtime-native -B "$ev\build" -G "Visual Studio 17 2022" -A x64
& $cmake --build "$ev\build" --config Debug
# 2) 候选（当前 seed -> 当前 compiler/src；不得写 build\selfhost）
$env:JADEER_STAGE1 = 'S:\jadeer\build\selfhost\stage1.jbc'
& "$ev\build\Debug\jadeer.exe" build S:\jadeer\compiler\src\main.jde --sema-root S:\jadeer\compiler\src -o "$ev\out\candidate-stage1.jbc" --diagnostics-json "$ev\out\candidate-stage1.json"
& "$ev\build\Debug\jadeer-jbc.exe" validate "$ev\out\candidate-stage1.jbc"
# 3) oracle 重放
python S:\jadeer\docs\probes\closures\run_probes.py
python S:\jadeer\docs\probes\closures\gen_cases.py --check
# 4) 独立对拍 + 边界 + 旧回归（详见 reproduce_t5.ps1 的完整参数）
python "$ev\independent\independent_compare.py" --native "$ev\build\Debug\jadeer.exe" --vm "$ev\build\Debug\jadeer-vm.exe" --jbc "$ev\build\Debug\jadeer-jbc.exe" --stage1 "$ev\out\candidate-stage1.jbc" --cases S:\jadeer\docs\probes\closures\cases.json --report "$ev\logs\independent_compare_report.json" --workroot "$ev\out\indep_cases"
python "$ev\independent\extras.py" --native "$ev\build\Debug\jadeer.exe" --vm "$ev\build\Debug\jadeer-vm.exe" --jbc "$ev\build\Debug\jadeer-jbc.exe" --stage1 "$ev\out\candidate-stage1.jbc" --oracle S:\jadeer\runtime\target\release\jadeer.exe --report "$ev\logs\extras_report.json" --workroot "$ev\out\extras_work"
python "$ev\independent\legacy_diff.py" --fresh-dir "$ev\build\Debug" --baseline-dir "$ev\baseline-build\Debug" --old-seed S:\jadeer\build\selfhost\stage1.jbc --candidate "$ev\out\candidate-stage1.jbc" --fixtures S:\jadeer\compiler\fixtures --baseline-fixtures "$ev\baseline-tree\compiler\fixtures" --tmp "$ev\out\legacy_work" --report "$ev\logs\legacy_diff_report.json" --workers 4
# 5) ctest / GC harness / jbc 旧镜像差分见脚本
```

---

**最终结论：PASS。** 未发现需要退回实现者的缺陷；单 stage 候选哈希、全部门禁数字、原始日志与可复现脚本已记录于上述临时目录。
