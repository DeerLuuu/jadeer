# T6 — 最终代码审核报告（GLM 5.4）：emitter 清理 + signal 系统

- 团队/任务：jadeer-signals / t6（reviewedTaskId = t4，覆盖 t1/t3/t5 交叉证据）
- 审核员：reviewer（attempt 1，attempt_id 3a2e61d9-8219-4ca8-a9ef-1e675613b0fa）
- 日期：2026-12-25（Windows x64 / MSVC 14.44 / Ninja / Python 3.11.9）
- **Verdict：PASS**（无阻塞 findings；无未关闭失败项；若干 low/info 观察见 §4）
- 约束遵守：未改任何生产源码/文档/固定点；全部产物在 `%TEMP%\jadeer-t6-review\`（副本 `S:\jadeer\build\t6-signal-review\`，`/build/*` 已被 .gitignore 忽略）。

## 0. 被审核树（稳定树）与锚点

| 项 | 值 |
|---|---|
| HEAD | `102f90c`（Add small-int fast path, Range iteration, String methods, stdlib I/O, and collection APIs） |
| `git status --short` | 74 行（28 个 `M` + 46 个 `??`），全部在本批 in-scope 路径：`compiler/src/**`、`compiler/fixtures/signal_*`、`runtime-native/**`、`docs/JADEER_SIGNAL_CONTRACT.md`；`build/selfhost/**`、`fixpoint.txt`、`runtime/crates/**`、`benchmark/**`、`tests/**`、`scripts/**` 无改动（SIG-C09 ✓） |
| `git diff --stat` | 28 files, +1010 / −64 |
| 契约 | `docs/JADEER_SIGNAL_CONTRACT.md` 93,729 B / SHA256 `CADA3955B82C6C8653C26909A97A36ACBC78F67030EAFBD77E877F5048D12CD2`（与 t2 一致） |
| 已跟踪固定点（未动） | `build/selfhost/stage{1,2,3}.jbc` 均 1,310,181 B / `510117EB27F7E0626A40E6C350928180D1346E9E1C90B868573D2F74DDF44EC3`，新 `jadeer-jbc validate` 均 exit 0 |
| **单 stage 候选**（本审核独立重建两次） | **1,378,183 B / SHA256 `225E678E81FE6BA4A57AAD63A0A34AAB6ABDE37E8CEB16062CB2A0E8C215E301`**，两次逐字节相同，validate 0 —— 与 t5 attempt-2 / t8 报告锚点一致（SIG-B01/B04/C10 ✓） |
| 候选构建命令 | `jadeer-vm build/selfhost/stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- compiler/src/main.jde --emit-jbc <tmp>\cand-run{1,2}.jbc --sema-root compiler/src`（46.4 s；`SEMA: diagnostics 0`；927 functions / 239 classes / 19 modules） |

## 1. 静态代码审核（对照契约逐节）

### 1.1 t1 `emitter.jde` 清理（契约 §1.1 erratum 口径）

- diff 仅 3 处注释改写（`host_builtin_arity` 内 t5/t6/t7 行的 id 说明）+ 删除末尾重复的 `if name == "proc.args": return 0` 两行死分支（保留首个合法分支，现 3596 行所在的 `proc.args or ...` 组）。注释中的 id 区间与实际 `j_host_core_table` 逐一核对：String 45..63（19 行）、std.fs/env/io 39..44 + 90..96、Array/Dictionary 71..89、Range 64..70 —— 全部正确。
- 行为/字节不变：本审核用 **t1 之前的旧 seed（510117…）与新候选（225E…）直接对比**（比 t5 的 cleanup-vs-candidate 更强）：844 个非 signal 单文件 fixtures + 55 个非 signal 项目 fixtures，rc / `.jbc` 字节数 / SHA256 / 编译 stdout 全部相同，0 差异（§8.2、SIG-C03/C04 ✓）。`jadeer check compiler/src/main.jde --sema-root compiler/src` 用旧 seed 与用候选作 stage1 均 exit 0（SIG-C07/B03 ✓）。

### 1.2 t3 前端 / 类型检查 / HIR / emitter

- **AST**（`ast.jde`/`dump.jde`/`view.jde`）：`SignalDecl`/`SignalMember`/`InterfaceSignalMember` 追加；`CallExpr` 追加 `signal_op/signal_name/signal_receiver_self/signal_param_types` 标注（默认空 → 旧程序 HIR 不变）。dump/view 可表示（SIG-A08）。
- **Parser**（`parser.jde`）：`parse_member` 在 `var/const/func` 之后追加 `accept(Signal)`；`static/async signal` → `UnexpectedToken`；`parse_signal_decl` 与 `parse_func_after_keyword` 同一参数循环（尾逗号行为与函数一致），`-> T` → `UnexpectedToken`，`:` 体 → `UnexpectedToken` 并跳到行尾；`_init` 名双报（parser + sema）；interface 体从"不允许"列表移除 `Signal` 并追加解析。顶层/函数体内 `signal` 走既有语句/声明解析错误族（SIG-N01 ✓，不产出 `.jbc`）。
- **Sema**（`sema.jde`，+407）：
  - `SymbolKind.Signal` / `TypeKind.Signal`（内部标记类型，携带 sym/span/recv_type/self_recv）；signal 符号类型是 `Function` 视图（全普通形参、返回 void），仅供匹配/替换比较，不会成为任何表达式的对外类型。
  - 成员登记：类/trait 体 `SignalMember`、interface 体 `InterfaceSignalMember` 均经 `validate_signal_params`（默认/out/varargs → `InvalidParameterList`；缺类型 → `MissingType`；保留名/重复名沿用既有码）；与字段/方法/const 共享命名空间（`add_member` → `DuplicateMember`）。
  - 四操作解析：`check_member` 对 `r.sig` 返回标记；外层 `r.sig.<op>` 在 callee 链上由 `check_signal_member_op` 分派（未知 op → `UnknownMember` @ 成员名；四操作名非调用 → `InvalidSignalUse` @ 信号名；四操作名调用 → 写 `pending_signal_op`，紧随的 `check_call` 立即消费 → `check_signal_op_call`）。裸名 `sig.op()` 走 NameExpr 路径（`signal_self_recv=true`）；静态上下文先被既有 `InstanceMemberInStaticContext` 拒绝。标记逃出表达式检查（`signal_chain_depth==0`）→ `InvalidSignalUse`（值位置/直接调用/作 Callable 实参均覆盖）。`C.sig` / `C[int].sig` → `InstanceMemberViaClass`。`any` 接收者两段链 `a.sig.<op>()` → 既有 `UnknownMember`。
  - 实参检查：emit 恰好 n 个位置实参，类型 `call_assignable`；关键字/spread/out 分别 `UnknownKeywordArgument`/`InvalidSpreadArgument`/`InvalidOutArgument`；handler 恰 1 个、静态类型 `Callable`（`Callable?` 未收窄 → `NullableAccess`；非 Callable → `CallArgumentType`）；静态可解析且 plain 的 handler 做个数/逐位结构相等/全普通形参/返回 void 检查 → `SignalHandlerMismatch`（非 plain 目标沿用引用点既有 `UnsupportedCallableSignature`，不再叠加，F-2 已复核）。
  - trait 合并：自身同名同参 → 跳过 trait signal；不同参 → `TraitMemberConflict`；两 trait 同名 → `TraitMemberConflict`；与继承成员同名 → `TraitMemberConflict`。interface 满足性：`find_member_inherited` 找同名 Signal 且（替换后）参数逐位相同 → 满足；缺失/同名非 signal → `InterfaceNotSatisfied`；参数不符 → `InterfaceImplementationMismatch`；抽象类延迟。
  - `member_is_instance(Signal)=true`（lambda 内裸用记 self 捕获）。
- **HIR / lower / link**：`HirSignalOpExpr{op, receiver, signal_name, args, type_name, unsupported_args}`；`lower_call` 在最前面消费 `call.signal_op`，接收者 `r` 只 lower 一次，emit 实参按替换后期望类型 lower，`uses_exceptions=true`（守卫路径需内建异常类表）；`link.jde` `relink_expr` 追加分支（t4 发现的跨模块缺陷已修，+13 行）；`dump.jde` 可打印。
- **Emitter**（`emit_signal_op`）：逐条与 §5.4 模板对照——接收者/实参各求值一次并存 `alloc_temp_local()` 帧槽（索引 ≥ `len(fn.locals)`，不会被 out/boxed 盒化逻辑误判；`local_count = len(locals)+temp_count`）；`signal.snapshot` 走 `HOST_BUILTIN(0x0C 池记录，按名)+CALL 2`；`JO_LEN`；循环 `JO_CMP_LT/JUMP_IF_FALSE`、`JO_ARRAY_GET`、`JO_IS_CALLABLE` 守卫→`TypeError("signal handler is not callable")`、`JO_CALLABLE_ARITY` + 与 closures `emit_callable_call` **完全相同**的 `JO_EQ/JUMP_IF_TRUE`、`JO_CMP_LT/JUMP_IF_FALSE` 编号检查（`missing required argument` / `too many positional arguments`）、`LOAD handler + args → JO_CALL n → JO_POP`；结束 `LOAD_NULL`（void 表达式值）。connect/disconnect/is_connected：守卫 → `HOST_BUILTIN(97/98/99) + CALL 3(obj, name 常量, handler)`。`host_builtin_arity` 仅在末尾追加 4 名。无新 opcode（`JO_BIND_METHOD=0x4E` 仍末位，`_Static_assert` 锁定）。VM `JO_CALLABLE_ARITY` 对 `OBJ_METHOD` 返回 arity−1（不含 receiver），与 emitter 的 `== n` 检查一致。

### 1.3 t4 运行时 / 对象 / 连接表 / GC / ABI

- **`signal.c`**：`signal_object_ok/name_ok/handler_ok` 防御（非对象/非字符串名 → `JR_ERR_BAD_TAG`；非语言 Callable → `JR_ERR_BAD_ARG` 无副作用）；`connect` 追加尾部（允许重复）；`disconnect` 按名字内容 + `j_lang_value_eq` 找**首个**匹配并 `memmove` 移除一条；`is_connected` 任一匹配；`snapshot` 新 Array（`j_array_new` 可能 GC：obj/name 由 `j_function_call` 根住、handler 经 obj→表 可达；Array 建后 `j_root_push` 根住再填充；`j_array_push` 仅 realloc）。表为 `malloc` 存储（`j_gc_account` 只计数不触发 GC），失败走 `j_rt_oom`。
- **相等语义**（`j_lang_value_eq`）：`JV_BYTECODE_FN` 指针身份；`OBJ_METHOD` fn 相等 && receiver 身份；`OBJ_CLOSURE` 指针身份；跨种类永不相等 —— 与 §5.3 逐条一致。
- **GC**（`gc.c`）：`OBJ_OBJECT` 分支追踪表内 name（JV_STRING）与 handler（JV_VALUE），进而经既有 `OBJ_METHOD/OBJ_CLOSURE/JV_BYTECODE_FN` 分支保活 receiver/captures；`gc_destroy_payload(OBJ_OBJECT)` 先 `j_signal_table_destroy` 再 `free(fields)`，sweep（`gc_reclaim_node`）与 `j_rt_free`（`gc_destroy_object`）两条路径都恰经此一次；`gc_heap_take` 复用 free-list 节点时 `memset` 清零 + `j_object_new` 显式 `signals=NULL`；无全局根。`gc_payload_estimate` 可选计入表字节（饱和加法，不影响对象计数）。
- **ABI/host 表**：`j_host_core_table` 前 96 行与 `HEAD` 逐字相同（脚本比对），追加 97..100 四行（name/arity/variadic=false/caps=`J_HOST_CAP_SIGNAL`）；`J_HOST_BUILTIN_COUNT 100`、`J_HOST_CLASS_COUNT 9`、`J_HOST_REGISTRY_SLOTS 109`、thunk 96..99 追加、`J_HOST_ABI_VERSION 1`；`jadeer_rt.h` 仅 +4 行（`J_HOST_CAP_SIGNAL (1u<<8)` + 注释），无 `JTag/JObjKind/JOp/.jbc` tag/版本变化（`_Static_assert`：`JV_RANGE==15`、`OBJ_RANGE==17`、`J_GC_KIND_MAX==18`、`JO_BIND_METHOD==0x4E`、`J_BC_FORMAT_VERSION{,_2}==1/2`）。`JObject` 尾部追加 `signals` 指针（offsetof 断言：`class/fields` 偏移不变，size 40→48，内部结构）。
- **CMake/测试锚点**：`CMakeLists.txt` 与 4 个独立套件的 `RT_SOURCES` 均加入 `src/signal.c`；`test_host_builtins.c`/`test_objects.c`/`rnj_check.h`/`test_rnj_registry.c`/`test_rnj_gc.c`/`test_hbi_gc.c` 的 96→100、105→109、names/arity/caps/variadic 表追加 4 行，旧 96 行断言未改。

### 1.4 bootstrap-safe

`compiler/src/**/*.jde` 无任何 `signal` 成员声明语法（仅 `SymbolKind.Signal`/`TypeKind.Signal` 枚举成员）；旧 seed（510117…）可把当前 `compiler/src` 编译成 validate 0 的候选（SIG-B02 ✓）。

## 2. 本审核独立重跑（全部 fresh 证据，产物在 `%TEMP%\jadeer-t6-review\`）

| # | 项目 | 命令/方法 | 结果 |
|---|---|---|---|
| 1 | fresh out-of-tree Release 构建 | `cmake -S runtime-native -B runtime-native/out/build/x64-Release-t6-signal -G Ninja -DCMAKE_BUILD_TYPE=Release` + `--build` | 105/105 步成功；`runtime-native/src/**` 0 warning；仅测试文件有既有 C4702/C4127 类 warning |
| 2 | Release ctest | `cmake --build … --target test`（JADEER_* 清空） | **38/38 passed**（28.03 s） |
| 3 | 单 stage 候选 ×2 + validate | 见 §0 | 2×`225E678E…E301` 1,378,183 B；`jadeer-jbc validate` exit 0 |
| 4 | `jadeer check compiler/src` | 旧 seed 作 stage1；候选作 stage1（`JADEER_STAGE1`） | 均 `check ok` exit 0 |
| 5 | 旧固定点 | `jadeer-jbc validate build/selfhost/stage{1,2,3}.jbc` + SHA256 | 3×valid exit 0；SHA 仍 `510117…44EC3` |
| 6 | t3 门禁 | `python compiler/fixtures/signal_run_tests.py <vm> <cand>` | **38/38**（8 正例 + 1 项目正例 + 28 负例 + N01） |
| 7 | t4 运行时门禁 | `python compiler/fixtures/signal_t4_runtime_gate.py <vm> <cand>` | **11/11**（每例 default / `JADEER_GC_DISABLE=1` / `THRESHOLD=1,BYTES=1` 三模式 stdout 字节相同） |
| 8 | 旧 fixtures 字节回归 | `compare-fixtures.ps1`：旧 seed(510117) vs 候选(225E)，rc/bytes/SHA/stdout | **844/844 单文件 + 55/55 项目 fixtures 0 差异**（72 s） |
| 9 | host 表锚点 | `git show HEAD:…host_builtins.c` vs 工作区逐行 | 96→100 行；差异恰为追加 4 行；前 96 行逐字相同 |
| 10 | 4 个独立套件 fresh 构建 + ctest | `tests/{independent,host-builtins-independent,vm-runner-independent,jbc-tool-independent}`（Ninja Release） | **65/65、4/4、5/5、5/5** |
| 11 | ASan（Debug + `/fsanitize=address`，fresh） | `test_signal/test_objects/test_gc/test_host_builtins` + 全量 ctest | 4 个关键套件全 OK、**38/38 passed**；日志 0 条 AddressSanitizer 报告 |
| 12 | ASan 语言级 | 3 个探针 + 11 个 signal 正例（含 2 项目）× {default, aggro-GC} = 28 次运行 | 0 ASan 报告；stdout 与 Release 一致 |
| 13 | 独立探针（见 §3） | `runprobes.ps1`（default / GC 关 / 激进 GC 三模式） | 全部三模式一致、rc 符合预期 |
| 14 | 负例诊断 | 22 个负例探针 `--diagnostics-json` | 全部 ok=false、不写 `.jbc`、code/span 符合 §9（详见 §3.2） |
| 15 | CLI | `JADEER_STAGE1=<cand> jadeer check/run/build` | check 负例 exit 4 + JSON（`InvalidSignalUse`）；build 负例 exit 4 不落盘；build 正例落盘 validate 0；run 正例 rc 0 |
| 16 | 前向兼容 | signal 镜像在本批前 runtime（`x64-Release-t4`）与 `--no-builtins` | 均 exit 3 `cannot load module …: missing builtin`（既有通道，无新错误码） |
| 17 | 性能 ABAB | 6 个 `benchmark/_generated/jadeer/*.jbc`，旧 runtime(`x64-Release-t4`) vs 新 runtime，4 轮 ABAB，取中位 | wall 比 0.865–1.112（closure 0.950 / container 1.002 / cpu 1.021 / live_set 1.112 / retained 0.865 / string 0.992），stdout 全部相同 → 无显著回归 |
| 18 | 自举耗时参考 | 候选自编译 46.4 s（fixpoint.txt 上一批 45.58 s，同机不同日） | 噪声范围内 |

## 3. 独立探针（`%TEMP%\jadeer-t6-review\probes\`，结果 `probes-run-*.log` / `probes-neg-*.log`）

### 3.1 正例（三模式一致）

- **probe1 嵌套异常**：outer handler 内嵌套 emit，内层 handler 抛 `ValueError` → `finally` 执行 → 外层 `except ValueError` 捕获；**外层剩余 handler 与内层剩余 handler 均未调用**；两张表连接状态保留；移除抛异常 handler 后外层 emit 恢复继续。0 参信号 + 绑定方法（`JO_CALLABLE_ARITY` 不含 receiver）/静态方法/lambda 三种 handler；重复 connect、首匹配 disconnect 逐个移除、`is_connected` 直到最后一个移除才 false；`p.m` vs `q.m` 按接收者区分。
- **probe3 GC 压力**：2000 次 self 捕获闭包 handler（对象→表→闭包→cell→对象 环）churn + 跨对象绑定方法 handler（receiver 仅经表可达）+ 全局保活 listener；激进 GC 下无崩溃、输出正确（`total 5997000`、`keep 12`、`kept 1000`）。
- **probe4 独立性**：同一 handler 连到同对象两个信号/同类两实例/不同类同名信号，disconnect 只影响自身列表。
- **probe7/8**：trait 复制方法 handler、泛型类 `Box[T]` 实例的 signal、泛型接口 `Watcher[T]` 由 `GenBox[T]: implements Watcher[T]` 的 `signal tick(n: T)` 满足、抽象类延迟满足、接口类型接收者按实际对象分派。
- **probe9 递归 emit 超限**：默认限制与 `--max-depth unlimited` 均 `runtime error vm-stack-overflow at again:0`，exit 5，<250 ms，无崩溃。
- **probe10 基类捕获**：不透明 handler 个数不符 → `except Exception` 可捕获（message `missing required argument`），后续 handler 中止，表状态保留。

### 3.2 负例（全部 ok=false、不落盘）

| 探针 | 诊断 |
|---|---|
| 子类 signal 与继承方法/字段同名 | `DuplicateMember`（既有继承重名路径；文案为既有通用文案 "field '…' redeclares an inherited member"） |
| `I[int]` 要求 `tick(n: int)` 而实现 `tick(n: String)` | `InterfaceImplementationMismatch` @6:12 |
| `static signal` / `signal x() -> int` / `signal x():` 体 / 函数体内 `signal` | parser 既有错误族（`UnexpectedToken`/`ExpectedExpression`） |
| `signal new()` | `ReservedName` |
| `emit(n=1)` | `UnknownKeywordArgument` |
| `var c: Callable = a.x`、`a.x.connect(a.y)`、`take(a.x.emit)`、`a.x()` | `InvalidSignalUse` @ 信号名 |
| signal 与类 const 同名 | `DuplicateMember` |
| `super.ping.emit()` | 既有 `InvalidSuperUse`（契约允许按既有 super 规则拒绝） |
| 静态方法内裸用实例方法作 handler | 既有 `InstanceMemberInStaticContext` |
| 接口 signal 要求 vs 同名方法 | `InterfaceNotSatisfied`（无同名 signal → 缺失） |
| `var v: int = a.x.emit()` | 既有 `TypeMismatch: cannot assign void to int` |
| trait signal vs 使用类同名方法 | `TraitMemberConflict` |
| 绑定方法 `s.on_str`/静态 `Sink.two` 作不匹配 handler（connect/disconnect/is_connected） | `SignalHandlerMismatch` @ handler span（4 条），匹配的 `s.ok` 无诊断 |

## 4. Findings（结构化；全部 non-blocking）

| id | severity | 位置 | 问题 | 建议 |
|---|---|---|---|---|
| OB-1 | low（文案） | `compiler/src/sema/sema.jde:4441` | trait signal 与继承**非 signal**成员同名时，`TraitMemberConflict` 文案固定为 "… conflicts with an inherited signal"（code/span 正确） | 后续批次按继承成员种类泛化文案；不改 code |
| OB-2 | low（文案） | sema 既有继承重名路径（`DuplicateMember`） | 子类 signal 与继承方法/字段同名时沿用既有通用文案 "field '…' redeclares an inherited member"（code/span 正确；契约不逐字门禁新情形文案） | 可选：按成员种类泛化 |
| OB-3 | low（契约文字 vs 实现） | `sema.jde` interface 成员登记（`add_member`） | **同一 interface 体内**重复 `signal` 报 `DuplicateMember` 而非 §3.6/§9.2 文字的 `InterfaceMemberConflict`；`extends` 闭包重复正确报 `InterfaceMemberConflict`（n13）。t5 已核对 oracle 同体重复亦为 `DuplicateMember` | 建议 t7 在 §13.2 追加 errata 说明"同体重复沿用既有 interface 成员重复码"，无需改码 |
| OB-4 | info | `sema.jde` any 接收者规则 | 仅 `a.sig.<op>()`（两段链，`a: any`）被静态拒绝（§3.3 要求）；更深的 `a.b.sig.emit()` 落入既有 any 动态成员语义，运行期无法把 signal 当值解析 → 既有运行期错误通道，不会误发射 | 建议 t7 在 v1 边界文档明示 |
| OB-5 | info | 旧 runtime 前向兼容 | 本批前 runtime 对 signal 镜像报 `cannot load module …: missing builtin`（exit 3），未内嵌 `'signal.*'` 名字（既有 loader 文案，本批未改 vm.c/loader） | 记录即可 |
| PRE-1 | pre-existing（本批 out-of-scope） | `runtime-native`（`as` 转换 / `str.at`） | `var f: Foo? = null; var g: Foo = f as Foo` 在 `null` 上抛 `Uncaught HostRange: str.at: range`（用**无 signal 的普通类**复现，probe6）→ 与本批无关的既有缺陷 | 建议另开任务修复 `null as T` 的运行期路径 |
| PRE-2 | info | 平台 | Windows ASan 无 leak detection；POSIX 未实跑（与 t4/t5 一致） | 记录 |

未发现：emit 快照/重入/递归/异常中止偏差、opaque handler 运行期 TypeError 形态偏差、相等语义偏差、GC 漏追踪/提前回收/泄漏/double free、新增 opcode/JTag/JObjKind/记录 tag、host 旧行改动、旧 `.jbc`/fixtures 字节变化、bootstrap 不安全。

## 5. 证据索引

- 主目录：`C:\Users\17359\AppData\Local\Temp\jadeer-t6-review\`
  - 构建/测试：`build.log`、`ctest.log`、`build-asan.log`、`asan-tests.{cmd,log}`、`asan-ctest.{cmd,log}`、`asan-lang.{cmd,log}`、`indep.{cmd,log}`
  - 候选：`cand-run1.jbc`/`cand-run2.jbc`（`225E678E…E301`）、`cand-run{1,2}.log`
  - 门禁：`gate-t3.log`、`gate-t4.log`；回归：`compare-fixtures.{ps1,log}`、`compare-projects.{ps1,log}`；host 表：`host-old.txt`/`host-new.txt`；锚点 diff：`tests.diff`、`jadeer-t6-sema.diff`、`jadeer-t6-hir.diff`、`jadeer-t6-ast.diff`
  - 探针：`probes\*.jde`、`runprobes.ps1`、`probes-run-{a,b,c}.log`、`probes-neg{,-b,-c}.log`、`probes-out\`
  - 性能：`perf-abab.{ps1,log}`
  - （同目录内 `base/ old/ new/ oracle/ bench_*/ pipeline*.{ps1,log} parse_*` 为上一批次 t6 遗留，非本审核产物）
- 副本：`S:\jadeer\build\t6-signal-review\`（本报告 + 关键日志；`/build/*` 被忽略，不入库）
- 新建构建目录（均 gitignored）：`runtime-native/out/build/x64-Release-t6-signal`、`x64-Debug-asan-t6-signal`、`x64-Release-t6-{independent,host-builtins-independent,vm-runner-independent,jbc-tool-independent}`
