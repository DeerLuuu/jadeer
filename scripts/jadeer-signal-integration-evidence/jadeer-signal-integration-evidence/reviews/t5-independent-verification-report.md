# t5 独立验证报告（attempt 2 · 修复后复核）— emitter 清理 + signal 系统

- **任务**：t5（verification），attempt 2 `a7246c9b-cba6-4074-afcd-d6c9b7b51d09`，验证人 `verifier`
- **结论**：**PASS** — attempt 1 的两个诊断偏差 F-1、F-2 均已修复并独立复核通过；其余全部验收项在本 attempt 的 fresh 构建/证据中重新验证通过，无阻塞项、无回归。
- **仓库**：`S:\jadeer`，HEAD `102f90c`；工作树 74 条改动（t1–t4 + t8 修复：28 个已跟踪文件修改 + 46 个未跟踪新文件）。验证前后 `git status --porcelain` 逐行相同（74 行）；`git diff --check` exit 0。
- **验证人未修改任何生产源码/文档/固定点**；仅向本临时目录写入脚本/日志/镜像（未在 repo 产生 `__pycache__`；最终 status 与开始时完全一致）。
- **attempt 2 证据根目录**：`%TEMP%\jadeer-t5-attempt-a7246c9b`（下称 `%T5%`）= `C:\Users\17359\AppData\Local\Temp\jadeer-t5-attempt-a7246c9b`
- 平台：Windows x64 / MSVC 14.44.35207 / Ninja / CMake (VS 2022 自带)；**POSIX 未实跑**。
- attempt 1 证据仍保留在 `%TEMP%\jadeer-t5-attempt-d5376e35\`（供对照；含当时 2 个 FAIL 的原始复现与报告）。

---

## 1. 结论摘要

| 验收项 | 结果 | 关键证据 |
|---|---|---|
| attempt 1 F-1 / F-2 修复复核 | **PASS** | F-1：UnknownMember@成员名；F-2：仅 UnsupportedCallableSignature；见 §2 |
| fresh Release / Debug / ASan 构建 | PASS | `log-release-build.txt`、`log-debug-build.txt`、`log-asan-build.txt` |
| fresh ctest Release / Debug / ASan | PASS 38/38、38/38、38/38 | `ctest-fresh-release.log`、`ctest-fresh-debug.log`、`ctest-asan-final.log` |
| 四个独立套件 | PASS 65/65、4/4、5/5、5/5 | `ctest-fresh-independent*.log` |
| 单 stage 候选（seed = tracked stage1） | PASS | 1,378,183 B / `225E678E…15E301`，两次一致，validate 0（= t8 报告锚点） |
| t1 清理复核（按 erratum 口径） | PASS | base=comments-only=`510117EB…44EC3`；cleanup-only=`D86594A0…20C2`；25/25 `jbc_*` 相同 |
| 旧 fixtures / 旧字节回归 | PASS | 899 旧 fixtures cleanup-vs-candidate 0 差异；140 抽样 pre-t1-vs-cleanup 0 差异 |
| host ABI / 旧 96 行 / 无新 opcode·tag·kind | PASS | 96/96 旧行逐字段相同；新行 97..100 正确；`J_HOST_ABI_VERSION==1` |
| signal 契约正例（运行期/静态） | PASS | 实现者门禁 **38/38** + 11/11；独立正例 **19/19**（各 3 种 GC 模式）+ oracle 对拍 10/10 |
| signal 契约负例 | **PASS** | 独立负例 **49/49**（含 F-1/F-2 的 exact 断言）；全 49 项 exit 4 / ok=false / build 不落盘 |
| 独立 C / GC 探针（Release + ASan） | PASS | `t5_cprobe.c`：registry/semantics/handlers/GC/stress 全过 |
| ASan 语言程序 | PASS | 30 个程序 × 2 种 GC 模式（60 次），无 AddressSanitizer 报告 |
| CLI / 诊断 JSON | PASS | CLI 套件 844/844 assertions；diagnostics_json 25/25 |
| 旧 `.jbc` validate / SHA 不变 | PASS | stage1..3 + rnib + 6 benchmark generated，10/10 validate 0，SHA 不变 |
| bootstrap / 自检 | PASS | 旧 seed 与 candidate-as-stage1 的 `jadeer check compiler/src` 均 exit 0；候选 validate 0 |
| 性能/内存 ABAB | PASS（无意外大回归） | 12 格 wall 中位比 0.868–1.130，peak WS 比 0.994–1.032（见 §5） |
| 不修改生产源码 | PASS | `git-status-before.txt` == `git-status-after.txt`（74 行）；`build/selfhost` 未动 |

**无阻塞 findings；无未关闭失败项。**

---

## 2. attempt 1 失败项修复复核（F-1 / F-2）

### 2.1 修复范围（独立 diff 核对）

以 attempt 1 保存的 `worktree.diff`（全部已跟踪文件 diff）与当前 `git diff` 逐文件比较：**28 个已跟踪文件中只有 `compiler/src/sema/sema.jde` 的 diff 发生变化**（两处 hunk），并新增 2 个未跟踪 fixture + `signal_run_tests.py` 门禁增强；`runtime-native/**`、`compiler/src/bytecode/emitter.jde`、`compiler/src/hir/link.jde` 等其余文件 diff **完全相同**（未变）。sema 的净增量 +6 行（`28 files changed, 1010 insertions(+), 64 deletions(-)`，attempt 1 为 1004 insertions）。当前 `sema.jde` SHA-256 `53E854BC24DE6CA4AF7D0B57E46E1C96B9C1F549D5EE252910F610F2B63F45BD`。

- **F-1 修复（sema.jde `check_signal_member_op`，现 7046–7060）**：先按成员名分派——非四操作名（无论读或调用）→ `UnknownMember @ member.member.span`；四操作名仅在非调用读时 → `InvalidSignalUse @ marker.signal_span`。
- **F-2 修复（sema.jde signal op handler 分支，现 7167–7175）**：仅当 `is_plain_callable_signature(h_ty) && !sig_has_out(h_ty)` 才做 `signal_handler_matches` 并可能发 `SignalHandlerMismatch`；out/默认值/varargs 目标只保留引用点已有的 `UnsupportedCallableSignature`。

### 2.2 最小复现（`%T5%\findings\`，用我 fresh 构建的 `jadeer.exe` + 新候选 `cand-a.jbc` 跑 `check --json`）

**F-1 复现** `findings\F2_signal_unknown_member_read\main.jde`（`var a: any = c.s.foo`、`var b: any = c.s.name`）→ **修复后**：
- exit 4 / ok=false；`UnknownMember @ 6:22-6:25` (`signal 's' has no member 'foo'`)、`UnknownMember @ 7:22-7:26` (`... 'name'`)
- 不再有 `InvalidSignalUse`；与契约 §3.3 表第 2 行 / §10.3 SIG-N21 / oracle 一致（oracle 同报 UnknownMember @6:22/7:22）。

**F-2 复现** `findings\F1_handler_out_param\main.jde`（`func h(out x: int)` 作 `c.s.connect(h)`）→ **修复后**：
- exit 4 / ok=false；**仅 1 条** `UnsupportedCallableSignature @ 9:17-9:18`（`'h' cannot be used as a Callable target: only plain required parameters are supported in v1`）
- 不再有 `SignalHandlerMismatch`；符合 §4.3(1)（oracle 只报 `SignalHandlerMismatch`，属 SD-03 既有收窄差异，不设门禁）。

**同形 3 探针 exact 断言**（`%T5%\run_neg_results.json`）：
- `t5_n09_handler_out_param` / `t5_n10_handler_default_param` / `t5_n11_handler_varargs`：错误诊断集合精确等于 `{UnsupportedCallableSignature @ 9:17}`（各 1 条；**无** `SignalHandlerMismatch`）。
- `t5_n32_unknown_member_ops`：错误诊断集合精确等于 `{UnknownMember@6:17, UnknownMember@7:17, InvalidSignalUse@8:15, InvalidSignalUse@9:15, InvalidSignalUse@10:15}`（前两行为 `foo`/`name` 读取 → UnknownMember @成员；后三行为 `connect`/`disconnect`/`is_connected` 非调用读 → InvalidSignalUse @信号名）。

**无回归的相邻负例**（全部仍 PASS）：
- plain handler 的 `SignalHandlerMismatch` 仍完整：`t5_n05`（nullable 参数）、`t5_n06`（any vs int）、`t5_n07`（int vs any）、`t5_n08`、`t5_n12`（非 void 返回在 connect/disconnect/is_connected 三处各报一次）；实现者 n14 仍 5 条。
- `c.s.foo()`（调用）→ UnknownMember 仍正确（实现者 n21 及信号门禁）。
- `var x = c.s` 裸值逃逸 / `c.s.emit` 非调用读的 InvalidSignalUse 语义不变（n19/n21/n30 仍 PASS）。
- 实现者新增 `signal_n21b_signal_read_unknown_member.jde`、`signal_n14b_handler_nonplain.jde` 与其 FORBIDDEN 断言：`signal_run_tests.py` **38/38 PASS**（`gate-t3-fixtures.log`）；旧 36 项仍全过。

---

## 3. 本 attempt 全量证据

### 3.1 fresh 构建与 ctest（均在 `%T5%\` 新目录）

- `fresh-release`：Release，105 个构建步，含 38 个测试目标（`log-release-build.txt`）。
- `fresh-debug`：Debug（`log-debug-build.txt`）。
- `fresh-asan`：`RelWithDebInfo` + `CMAKE_C_FLAGS="/fsanitize=address /Zi"` + `CMAKE_EXE_LINKER_FLAGS="/fsanitize=address"`；`ASAN_OPTIONS=detect_leaks=0`（Windows MSVC ASan 不支持 leak detection，与 t4 记录一致）。
- 四个独立套件 fresh 构建：`fresh-independent`、`fresh-host-builtins-independent`、`fresh-jbc-tool-independent`、`fresh-vm-runner-independent`。
- ctest：Release **38/38**（32.94 s）、Debug **38/38**（41.41 s）、ASan **38/38**（78.40 s，单独隔离跑，无并发 CLI 活动）、独立套件 **65/65**（25.61 s）、**4/4**（8.44 s）、**5/5**（3.67 s）、**5/5**（3.81 s）。日志：`ctest-fresh-*.log`、`ctest-asan-final.log`。

### 3.2 单 stage 候选 / bootstrap（fresh Release 工具链）

seed = 已跟踪 `build/selfhost/stage1.jbc`（1,310,181 B / `510117EB27F7E0626A40E6C350928180D1346E9E1C90B868573D2F74DDF44EC3`）：

| 项 | 结果 |
|---|---|
| 第 1 次 `cand-a.jbc` | exit 0；1,378,183 B；SHA-256 `225E678E81FE6BA4A57AAD63A0A34AAB6ABDE37E8CEB16062CB2A0E8C215E301`；49.65 s |
| 第 2 次 `cand-b.jbc` | exit 0；1,378,183 B；同一 SHA；44.28 s |
| `jadeer-jbc validate` | 两次 exit 0（`cand-a-validate.log`、`cand-b-validate.log`） |
| 与 t8 修复报告锚点 | 完全一致（1,378,183 B / `225E678E…15E301`）；attempt 1 旧树锚点为 1,378,123 B / `2CF13164…AD06C3`，差异来自 sema 两处诊断修复并已在 t8 报告记录 |

- `jadeer check compiler\src\main.jde --sema-root compiler\src`：`JADEER_STAGE1=cand-a.jbc` → exit 0 `jadeer: check ok`；`JADEER_STAGE1=tracked stage1` → exit 0 `jadeer: check ok`（`check-compiler-candidate.log`、`check-compiler-oldseed.log`）。
- 未做三级固定点（t7 职责）、未写 `build/selfhost/**`；`git diff --quiet -- build/selfhost` exit 0；`stage{1,2,3}.jbc` SHA 仍 `510117EB…44EC3`；`fixpoint.txt` 未改。
- 静态：`compiler/src/**/*.jde` 无 `signal <name>(` 成员声明行（旧 seed 能编译新源码 + 产出 validate 0 候选亦为 bootstrap-safe 证据）。

### 3.3 t1 emitter 清理复核（独立重建三个变体，`cleanup_verify.py`）

| 变体（pristine HEAD + 指定改动） | 字节 | SHA-256 | validate | 时间 |
|---|---:|---|---|---:|
| base | 1,310,181 | `510117EB27F7E0626A40E6C350928180D1346E9E1C90B868573D2F74DDF44EC3` | 0 | 44.55 s |
| comments-only（3 注释，不删死行） | 1,310,181 | `510117EB…44EC3` | 0 | 45.16 s |
| cleanup-only（3 注释 + 删重复 proc.args 两行） | 1,310,139 | `D86594A049BD613712A0E1F0390F7FA52FDAF9A0122B1F47BF4AB531585220C2` | 0 | 42.49 s |

- cleanup 源码 diff `+6/−8 行`（−136 源码字节），仅含 3 处注释改写与末尾重复 `if name == "proc.args": return 0` 两行；首个合法分支保留；二进制 −42 B 来自 selfhost 把 `host_builtin_arity` 编入镜像（t1 erratum）。
- **25/25 个 `jbc_*.jde`** 用 `base.jbc` 与 `cleanup-only.jbc` 分别编译：rc、stdout、`.jbc` SHA-256、diagnostics JSON SHA、运行 rc/stdout **全部相同**（`cleanup_verify_results.json`、`cleanup_verify.log`）。

### 3.4 旧 fixtures / 旧字节回归

- `old_fixture_compare.py`：**899** 个旧 fixtures（844 单文件 + 55 项目；排除新 `signal_*`）用 `cleanup-only.jbc`（t1 树）vs `cand-a.jbc`（修复后 signal 树 + t8）→ rc / stdout+stderr / `.jbc` SHA / size **0 差异**（1,798 次编译，13 s；`old_fixture_compare_results.json`、`old_fixture_differences.txt` 为空）。
- **140** 抽样（全部 `jbc_*`、`batch1*`、`closures*`）：pre-t1 `stage1.jbc` vs `cleanup-only.jbc` → **0 差异**（280 次编译）。
- 旧 `.jbc` 资产（10 个：`build/selfhost/stage{1,2,3}.jbc` = `510117EB…44EC3`、`rnib_probe_file.jbc` = `7202D0D4…D541`、`benchmark/_generated/jadeer/*.jbc` 6 个）fresh `jadeer-jbc validate` **10/10 exit 0**，SHA 与开始记录一致（`old-jbc-validate.txt`）；旧 `cpu_loop.jbc` 运行 rc 0 输出不变。
- `tests/diagnostics_json/run_tests.py --mode vm --stage1 cand-a --vm fresh-vm` → **25/25 passed**（`diag-json.log`）。
- CLI 套件 `scripts\test-jadeer-cli.ps1 -Jadeer fresh-release\jadeer.exe -Vm fresh-release\jadeer-vm.exe -Stage1 cand-a.jbc -WorkRoot %T5%\cli-suite -SkipSlow`（无并发 CLI 活动）→ **ALL 844 assertions passed**（`cli-suite.log`）。

### 3.5 host ABI / `.jbc` 兼容

- `compare_host_table.py`：HEAD 与当前 `host_builtins.c` 表**前 96 行 96/96 逐字段相同**；新增行：
  `signal.connect 97 arity3 variadic=false J_HOST_CAP_SIGNAL`、`signal.disconnect 98 3`、`signal.is_connected 99 3`、`signal.snapshot 100 2`（`host-table-compare.txt`）。
- `J_HOST_BUILTIN_COUNT==100`、`J_HOST_CLASS_COUNT==9`、`J_HOST_REGISTRY_SLOTS==109`、`J_HOST_ABI_VERSION==1`（独立 C 探针运行时 + `_Static_assert`）。
- `jadeer_rt.h` 相对 HEAD：只追加 `#define J_HOST_CAP_SIGNAL (1u << 8)` 与注释；无新增 JTag/JObjKind/JOp；`JV_RANGE==15`、`OBJ_RANGE==17`、`J_GC_KIND_MAX==18`、`JO_BIND_METHOD==0x4E`、`J_BC_FORMAT_VERSION==1`、`_VERSION_2==2`（独立 C `_Static_assert`）。
- signal 程序镜像：`JADEERBC v2`、validate 0、dump 显示 `builtin "signal.connect/disconnect/is_connected/snapshot"`；`--no-builtins` → exit 3 `missing builtin`（既有前向兼容通道）。
- 实现者门禁：`signal_run_tests.py` **38/38**（`gate-t3-fixtures.log`）、`signal_t4_runtime_gate.py` **11/11**（default / `JADEER_GC_DISABLE=1` / `JADEER_GC_THRESHOLD=1+JADEER_GC_BYTES=1` 三模式一致；`gate-t4-runtime.log`）——均用我 fresh 工具链 + 我复现的候选独立重跑。

### 3.6 独立正例（19 个，全部 PASS）

`%T5%\probes\pos\`，脚本 `gen_pos1.py`/`gen_pos2.py`/`gen_pos3.py` + `run_pos.py`，`run_pos_final.log` = **19/19 passed**。每个探针：fresh Release `jadeer-vm cand-a` 编译（rc 0 且 `SEMA: diagnostics 0`）→ 在 **default、`JADEER_GC_DISABLE=1`、`JADEER_GC_THRESHOLD=1 & JADEER_GC_BYTES=1`** 三种环境运行，要求 rc 0、stderr 空、stdout 与期望逐字节相同（57 次）。其中 10 个另跑 **Rust oracle** `run <probe dir>`，stdout/rc 同为期望（`run_pos_results.json`）。

| 探针 | 覆盖点 |
|---|---|
| `t5_p01_control_flow` | is_connected 条件/布尔；emit 在 while、try/with、match 中；disconnect 后 no-op |
| `t5_p02_param_types` | 9 参 signal（int/String/float/bool/`int?`/`any`/`Callable`/类/Array[int]）；对象/数组引用语义；handler 内调用 Callable 参数 |
| `t5_p03_isolation_and_refs` | 两类实例独立；Base/Sub 引用同一表；同对象两 signal 独立；同 handler 连两实例 |
| `t5_p04_handlers_lambdas` | 绑定方法身份；顶层函数重复引用；lambda 变量身份 vs 两个字面量；块 lambda 捕获 self 字段+局部 cell；多参/零参 lambda |
| `t5_p05_traits_diamond` | trait `uses` 传递、每使用类/实例独立、trait 方法裸 emit、类自身兼容 signal 优先 |
| `t5_p06_interface_more` | interface extends 继承 signal 要求；trait 复制满足 interface；abstract 延迟满足由具体子类补；接口引用操作 |
| `t5_p07_generics_substitution` | 泛型类继承 `NamedBox[T] extends Box[T]`；泛型函数 `subscribe[T](Box[T], Callable)`；嵌套 `Array[T]`/`T?` 替换；实例独立 |
| `t5_p08_exception_interaction` | handler 内 emit 另一 signal 再抛异常 → 外层剩余 handler 不执行；finally 仍执行；异常前 connect/disconnect 保留 |
| `t5_p09_reentrant_changes` | 同对象 handler 内 disconnect 自己+connect 新 handler+嵌套 emit；重复 handler 在快照中仍各调一次 |
| `t5_p10_cross_module_same_name` | 本地类与 `lib` 别名类同名 signal `fired` 各自独立 |
| `t5_p11_override_refs` | `s.on` → Sub.on，`b.on`（Base 引用）→ Base.on；身份不同 |
| `t5_p12_opaque_callable` | 不透明 Callable 指向顶层函数/绑定方法/闭包：可连、is_connected 匹配、可断、可再连 |
| `t5_p13_cross_module_emit_name` | lib 内 `e.fired.emit` 与 main 侧命中同一列表（P17 内容名） |
| `t5_p14_many_ops_order` | 4 次 connect（含重复）顺序、逐次 disconnect 首个、is_connected 变化 |
| `t5_p15_generic_interface_and_trait` | 泛型接口 `Producer[T]` + trait signal + 类实现组合；接口引用与类侧同表 |
| `t5_p16_nullable_receiver_narrow` | nullable receiver 收窄后四操作；null 分支不执行 |
| `t5_p17_interface_two_impls` | 两个实现类经同一接口类型引用，各表独立 |
| `t5_p18_opaque_arity` | 不透明 Callable 少参/多参 → emit 时 TypeError 可捕获，中止剩余 handler；disconnect 后正常 |
| `t5_p19_bare_signal_in_method` | 实例方法内裸 `ring.emit` 与 `self.ring.emit` 同表；次数正确 |

Oracle 未对拍的 9 个正例：lambdas（oracle 无 lambda，SD-08）、公开声明里的 `any`（oracle `AnyNotAllowed`，native 既有接受面按契约允许 signal `any` 参）、oracle lower 对 interface 继承 signal 的限制（oracle 侧限制，非 native 偏差）。

### 3.7 独立负例（49 个，**49/49 PASS**）

`%T5%\probes\neg\`，`gen_neg.py` + `run_neg.py`，`run_neg_final.log`、`run_neg_results.json`。每个负例：native `jadeer.exe check <entry> --json`（`JADEER_STAGE1=cand-a`、`JADEER_VM=fresh-vm`）断言 exit 4、`ok=false`、期望 `(code,startLine)` 全部出现；`jadeer.exe build <entry> -o <out>` 断言 exit 4 且不写产物（49/49 满足）。对 F-1/F-2 相关 4 个探针增加 **exact 断言**（错误诊断集合精确等于期望集合）：
- `t5_n09/n10/n11`：`{UnsupportedCallableSignature @9:17}`（无 SignalHandlerMismatch）。
- `t5_n32`：`{UnknownMember@6:17, UnknownMember@7:17, InvalidSignalUse@8:15, InvalidSignalUse@9:15, InvalidSignalUse@10:15}`。

覆盖矩阵（全部 PASS）：

- **结果误用/void**：emit/connect 结果赋 int → TypeMismatch；is_connected 赋 int → TypeMismatch；`print(s.emit())` → EmitError（emit 阶段，既有 void 通道）。
- **静态 handler 签名**：`int?` vs `int`、`any` vs `int`（两向）→ SignalHandlerMismatch @handler；非 void 返回在 connect/disconnect/is_connected 三处各报；out/default/varargs → 仅既有 UnsupportedCallableSignature；`c._init` → UnknownMember（既有 native 规则）。
- **重复/继承/trait/interface**：类自身不兼容 signal vs trait → TraitMemberConflict；类字段 vs trait signal → TraitMemberConflict；两 trait 同名不同参 → TraitMemberConflict；跨接口 signal vs 父 interface method → **InterfaceMemberConflict @ 接口名**（t5_n48，oracle 一致）；interface 缺失 signal / 具体子类补不齐 → InterfaceNotSatisfied；实现参数/可空不符 → InterfaceImplementationMismatch；同名普通 method 不能充当 signal 实现 → InterfaceNotSatisfied；同接口体内重复/跨种类 → DuplicateMember（native == oracle，见 §4）。
- **语法/保留名**：`signal s() -> void`、`signal s`、`static signal s()`、函数体内 signal、`signal s(int)` → parse error 且不写 .jbc；`signal _init(...)` → UnexpectedToken；`signal new(...)` → ReservedName。
- **值位置/类型/成员**：`[sig]`、`{"k": sig}`、`sig == sig`、`sig += 1`、`Callable = sig`、`return sig`、`emit(sig)`、`connect(sig)` → InvalidSignalUse @信号名；`sig?` / `Array[sig]` / `Box[sig]` / `is sig` → UnknownType；`a: any` 上 `a.s.emit/connect` → UnknownMember（拒绝）；nullable 未收窄 → NullableAccess；`C.s...` → InstanceMemberViaClass；`c.s.foo()` → UnknownMember；**`c.s.foo`/`c.s.name` 非调用读 → UnknownMember @成员（F-1 已修）**；四操作名非调用读 → InvalidSignalUse @信号名。
- **参数形态**：emit 个/型错 → CallArgumentCount/CallArgumentType；泛型替换后错型；emit/connect/disconnect/is_connected 上 spread → InvalidSpreadArgument（另附既有 CallArgumentType）；out → InvalidOutArgument；keyword → UnknownKeywordArgument；handler 0/2 参 → CallArgumentCount；`connect(null/"x"/any)` → CallArgumentType；`emit(null)` for int → CallArgumentType；`emit(["a"], null)` → ArrayElementTypeMismatch（既有数组字面量诊断）+ 第二实参 CallArgumentType。

### 3.8 独立 C 运行时/GC 探针（Verifier 自写）

`%T5%\t5_cprobe.c`（链接 fresh Release / fresh ASan 的 `jadeer_rt.lib`；`build_cprobe.cmd`）：Release 与 MSVC ASan 均 exit 0、无 ASan 报告（`log-cprobe-release-run.txt`、`log-cprobe-asan-run.txt`）。覆盖：

- **T5-C-REGISTRY**：100 行 id 连续 1..100；旧 96 行 caps 不含 SIGNAL 位；新 4 行 name/arity/caps/variadic 正确；首尾旧行锚点。
- **T5-C-SEMANTICS**：两份不同分配但内容相等的 name 命中同一列表；append 顺序 [f1,f2,f1]；快照是拷贝；每对象/每名隔离；disconnect 首个匹配、无匹配 no-op；is_connected any-match。
- **T5-C-HANDLERS**：函数 vs 绑定方法跨种类不等；同 (fn,receiver) 新绑定值相等；不同 receiver/fn 不等；非 Callable → JR_ERR_THROWN 且表不变；错 arity → JR_ERR_ARITY；坏 obj/name → JR_ERR_BAD_TAG；防御错误后 collect，对象计数回基线。
- **T5-C-GC**：owner 仅自身可达 → 表不保活 owner；释放后复用对象 signals 为空；`a.sig.connect(b.m)` 后仅 root a：b+绑定方法存活（base+3）；disconnect 后 base+1；恢复根后 base；closure↔cell↔object 环回收；object→绑定方法→自身 环回收；rooted 闭包保活 captures（owner 已死），去根后回 base。
- **T5-C-STRESS**：`j_gc_set_stress(true)` 下 8 轮 connect/snapshot/disconnect/is_connected，快照长度/内容正确；关闭后 collect 正常。结束时 `j_rt_free` 带活连接表（ASan 无 UAF/double-free）。

### 3.9 GC 生命周期的语言级 / ASan / 限制

- 19 独立正例 × 3 GC 模式（默认、关闭自动 GC、`THRESHOLD=1/BYTES=1`）逐字节一致；实现者 11 个门禁程序 3 模式一致。
- ASan：`asan_lang.py` 用 fresh ASan `jadeer-vm` 跑 **19 独立正例 + 11 个 t4 门禁程序**，各 default 与 aggro GC 两模式（60 次），全部 rc 0、stdout 匹配、stderr 无 AddressSanitizer（`asan_lang_results.json`、`asan_lang.log`）。
- fresh Release/Debug/ASan ctest 中的 `test_signal` 均通过（含实现者 ABI/TABLE/HANDLER/DEFEND/GC1/GC2）；独立 C 探针见 §3.8。
- 递归 emit 限制（SIG-INT10）：无限递归 emit 程序 `%T5%\scratch\deep\main.jde`：`--max-depth 40` → exit 5 `runtime error vm-stack-overflow at recur:0`；`--max-steps 5000` → exit 5 `runtime error step-limit at recur:0`；不崩溃（`deep-depth.log`、`deep-steps.log`）。

### 3.10 性能 / 内存 ABAB（修复树）

方法：同一批旧 benchmark 产物 `benchmark/_generated/jadeer/*.jbc` 喂给
A = `%T5%\base-release\jadeer-vm.exe`（pristine HEAD `runtime-native` fresh Release）
B = `%T5%\fresh-release\jadeer-vm.exe`（当前树 fresh Release）
每 workload 各 warm-up 1 次，然后 ABBA 交替 9 轮；`GetProcessMemoryInfo.PeakWorkingSetSize` 取峰值；A/B 输出逐字节相同（`abab_perf.py`、`abab_perf_results.json`、`abab_perf.log`）：

| config | workload | wall 中位 A→B | 比 | peakWS 比 |
|---|---|---:|---:|---:|
| default | closure_churn | 0.4077→0.4489 s | 1.101 | 0.994 |
| default | container_churn | 0.5327→0.5291 s | 0.993 | 1.001 |
| default | cpu_loop | 0.1223→0.1214 s | 0.993 | 1.003 |
| default | live_set_churn | 0.3466→0.3521 s | 1.016 | 1.032 |
| default | retained_churn | 0.5031→0.4943 s | 0.983 | 1.001 |
| default | string_churn | 0.3105→0.3075 s | 0.990 | 1.000 |
| disabled | closure_churn | 0.6275→0.6156 s | 0.981 | 1.000 |
| disabled | container_churn | 0.6989→0.6065 s | 0.868 | 1.000 |
| disabled | cpu_loop | 0.1243→0.1205 s | 0.969 | 1.000 |
| disabled | live_set_churn | 0.3841→0.3961 s | 1.031 | 1.006 |
| disabled | retained_churn | 0.5822→0.6580 s | 1.130 | 1.000 |
| disabled | string_churn | 0.4093→0.4318 s | 1.055 | 1.000 |

- 单次基准仅 0.1–0.7 s，±13% 为短基准调度噪声；**没有一致方向的大回归**，内存峰值几乎不变（最大 +3.2%）。ABBA 交替下多数比值在 1±0.05 内。
- 编译耗时参考（单次）：candidate 49.65/44.28 s；t1 cleanup-only 42.49 s（本 attempt），与新增 signal 前端代码量相称，无数量级异常。
- `benchmark/` 验证前后 `git diff --quiet -- benchmark` exit 0。

### 3.11 状态完整性

- 验证开始/结束 `git status --porcelain` 均 74 行且逐行相同（`git-status-before.txt`、`git-status-after.txt`）；验证期间未在 repo 生成 `__pycache__`（`asan_lang.py` 设 `sys.dont_write_bytecode = True`）。
- `git diff --check` exit 0；`git diff --quiet -- build/selfhost` exit 0；`git diff --quiet -- benchmark` exit 0。
- `build/selfhost/fixpoint.txt` 未改；`stage1..3.jbc` SHA 仍 `510117EB…44EC3`。

---

## 4. 非阻塞观察（与 attempt 1 相同；不影响 PASS）

1. **同 interface 声明体内重复/冲突 = DuplicateMember（native 与 oracle 相同）**：`signal ping` 重复、`signal ping` + `func ping`、`signal ping` + `var ping` → DuplicateMember @后出现成员名（t5_n17/n18/n19）；跨接口闭包冲突（父接口 `func ping` + 子接口 `signal ping`）→ InterfaceMemberConflict @子接口名（t5_n48，oracle 一致）。7B 既有契约（`JADEER_GENERICS_ABSTRACT_CONTRACT.md:462`）把 InterfaceMemberConflict 定义为“多个接口声明冲突（或自身重声明父成员）”，按接口声明处名字 span；同一声明体内的重复走后端既有 DuplicateMember。契约 §3.6/§9.2 的措辞可被读得更宽，建议 t7 用 errata 限定。**不计为失败。**
2. **`c._init` 作 handler 实参 → UnknownMember**：native 既有 closures 规则（实现者 n24 EXPECTED 也写 UnknownMember@12）；oracle 给 InvalidCallableTarget。属既有 native/oracle parity 差，本批未引入。
3. **spread/out 实参同时附带 CallArgumentType**：native 调用实参检查在 InvalidSpreadArgument/InvalidOutArgument 外同时报 CallArgumentType（实现者 n16/n17 同样含此额外项）；要求的 code 均出现、仍拒绝。不是本批新增缺陷。
4. **`print(c.s.emit(1))` → emit 阶段 EmitError（无 span）**：走既有 void 值使用通道，仍拒绝且不写 .jbc。
5. **oracle 侧限制（对应 probe 标 oracle=False，不算 native 缺陷）**：oracle `AnyNotAllowed`（公开声明中的 `any`）、无 lambda（SD-08）、`lower[MissingSemanticInfo]` 不处理继承来的 interface signal。
6. **ASan leak detection 在 Windows MSVC 不支持**（Windows 上 `detect_leaks=1` 报错）；ASan 覆盖 UAF/越界/重复释放，生命周期以 object_count/GC 探针与 ASan 双重覆盖。**POSIX 未实跑**。
7. attempt 1 证据里 `test_jadeer_cli_integration` 一次 temp-count flake 已确认是当时并发 CLI 探针干扰；本 attempt 全部 CLI/ctest 均在无并发 CLI 活动下运行，ASan ctest 与 CLI 套件均一次通过。

---

## 5. 复现命令（PowerShell；`$T = %TMP%\jadeer-t5-attempt-a7246c9b`）

```powershell
# 1) fresh 构建（需 VS2022 x64 开发者环境；ctest 在 VS 自带 CMake 目录）
cmd /c "$T\build_fresh.cmd"        # Release/Debug/4 独立套件
cmd /c "$T\build_asan.cmd"         # fresh-asan (RelWithDebInfo + /fsanitize=address)
& 'Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\ctest.exe' --test-dir "$T\fresh-release" --output-on-failure
# 2) 候选（旧 seed 编译当前 compiler/src，两次）
powershell -NoProfile -File "$T\candidate.ps1"
# 3) t1 清理变体与 25 个 jbc_* 对比
python "$T\cleanup_verify.py"
# 4) 899 旧 fixtures 全量 + 140 项 t1 抽样
python "$T\old_fixture_compare.py"
# 5) 独立正/负探针
python "$T\gen_pos1.py"; python "$T\gen_pos2.py"; python "$T\gen_pos3.py"; python "$T\run_pos.py"
python "$T\gen_neg.py"; python "$T\run_neg.py"
# 6) 独立 C/GC 探针（Release+ASan）
cmd /c "$T\build_cprobe.cmd"
# 7) ASan 语言程序
python "$T\asan_lang.py"
# 8) 性能 ABAB
python "$T\abab_perf.py" 9 default,disabled
# 9) 实现者门禁 / CLI / 诊断 JSON / 自检
python compiler\fixtures\signal_run_tests.py "$T\fresh-release\jadeer-vm.exe" "$T\cand-a.jbc"
python compiler\fixtures\signal_t4_runtime_gate.py "$T\fresh-release\jadeer-vm.exe" "$T\cand-a.jbc"
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1 -Jadeer "$T\fresh-release\jadeer.exe" -Vm "$T\fresh-release\jadeer-vm.exe" -Stage1 "$T\cand-a.jbc" -WorkRoot "$T\cli-suite" -SkipSlow
python tests\diagnostics_json\run_tests.py --mode vm --stage1 "$T\cand-a.jbc" --vm "$T\fresh-release\jadeer-vm.exe"
$env:JADEER_STAGE1="$T\cand-a.jbc"; $env:JADEER_VM="$T\fresh-release\jadeer-vm.exe"; $env:JADEER_SOURCE_ROOT='S:\jadeer'
& "$T\fresh-release\jadeer.exe" check compiler\src\main.jde --sema-root compiler\src
```

**F-1/F-2 修复后的直接复现**：
```powershell
$env:JADEER_STAGE1="$T\cand-a.jbc"; $env:JADEER_VM="$T\fresh-release\jadeer-vm.exe"; $env:JADEER_SOURCE_ROOT='S:\jadeer'
& "$T\fresh-release\jadeer.exe" check "$T\findings\F2_signal_unknown_member_read\main.jde" --json   # UnknownMember@6:22 foo, @7:22 name
& "$T\fresh-release\jadeer.exe" check "$T\findings\F1_handler_out_param\main.jde" --json           # only UnsupportedCallableSignature@9:17
```

---

## 6. 证据文件索引（均在 `%T5%`）

- **结论/修复复核**：`T5_INDEPENDENT_VERIFICATION_REPORT.md`（本文件）、`FINDINGS_RESOLUTION.json`
- **构建/测试**：`build_fresh.cmd`、`build_asan.cmd`、`build_base.cmd`、`build_cprobe.cmd`、`log-*-build.txt`、`log-*-configure.txt`、`ctest-fresh-release.log`、`ctest-fresh-debug.log`、`ctest-fresh-independent.log`、`ctest-fresh-host-builtins-independent.log`、`ctest-fresh-jbc-tool-independent.log`、`ctest-fresh-vm-runner-independent.log`、`ctest-asan-final.log`、`asan-ctest-driver.log`
- **候选/修复范围**：`candidate.ps1`、`cand-a.jbc`、`cand-b.jbc`、`candidate-run.log`、`cand-a-validate.log`、`cand-b-validate.log`、`worktree.diff`、`git-status-before.txt`、`git-status-after.txt`
- **t1 清理**：`cleanup_verify.py`、`cleanup_verify_results.json`、`cleanup_verify.log`、`cleanup\head\`、`cleanup\{comments-only,cleanup-only}\`、`cleanup\{base,comments-only,cleanup-only}.jbc`、`cleanup\fixtures\`
- **旧 fixtures/字节**：`old_fixture_compare.py`、`old_fixture_compare_results.json`、`old_fixture_compare.log`、`old_fixture_differences.txt`（空）、`old-jbc-validate.txt`、`old-validate-one.log`、`host-table-compare.txt`、`compare_host_table.py`、`old_host_builtins.c/.h`、`old_runtime_internal.h`、`old_jadeer_rt.h`
- **独立探针**：`gen_pos1.py`/`gen_pos2.py`/`gen_pos3.py`、`pos_cases.json`、`run_pos.py`、`run_pos_final.log`、`run_pos_results.json`、`probes\pos\`（19）；`gen_neg.py`、`neg_cases.json`、`run_neg.py`、`run_neg_final.log`、`run_neg_results.json`、`probes\neg\`（49）；`findings\F1_handler_out_param\`、`findings\F2_signal_unknown_member_read\`
- **C/GC/ASan**：`t5_cprobe.c`、`t5_cprobe_release.exe`、`t5_cprobe_asan.exe`、`log-cprobe-*-build.txt`、`log-cprobe-*-run.txt`、`asan_lang.py`、`asan_lang_results.json`、`asan_lang.log`、`asan-lang-jbc\`
- **门禁/CLI/诊断**：`gate-t3-fixtures.log`（38/38）、`gate-t4-runtime.log`（11/11）、`cli-suite.log`（844/844）、`diag-json.log`（25/25）、`check-compiler-candidate.log`、`check-compiler-oldseed.log`
- **性能**：`abab_perf.py`、`abab_perf_results.json`、`abab_perf.log`、`base-release\`
- **其它**：`git-status-*.txt`、`deep-compile.log`、`deep-depth.log`、`deep-steps.log`、`scratch\deep\`、`cprobe-driver.log`
- **attempt 1 对照**：`%TEMP%\jadeer-t5-attempt-d5376e35\T5_INDEPENDENT_VERIFICATION_REPORT.md`（当时 FAIL 的 F-1/F-2 原始证据与 19/49 探针集）。
