# t4 实现报告 — signal 运行时 / 对象 / 连接表 / GC（signal-runtime-dev）

日期：2026-12-25（Asia/Shanghai）。
契约：`docs/JADEER_SIGNAL_CONTRACT.md`（t2 冻结版，本任务只读）。
任务：t4 `signal 实现：运行时对象/连接表/发射/GC`。
范围：`runtime-native/**`、必要的最小 `compiler/**` 配合、`compiler/fixtures/**`（未改 `docs/`、`runtime/crates/`、`build/selfhost/`、`benchmark/`）。

---

## 0. 一页摘要

- 新增 4 个 **append-only** host builtin 行（id 97..100）：`signal.connect`(3)、`signal.disconnect`(3)、`signal.is_connected`(3)、`signal.snapshot`(2)，caps = `J_HOST_CAP_SIGNAL = 1u<<8`；计数 100 / 9 / 109；旧 96 行（id/name/arity/variadic/caps/实现）逐项不变；`J_HOST_ABI_VERSION` 仍 1。
- 每个 `JObject` 尾部追加内部字段 `JSignalTable* signals`（既有字段偏移不变：`class`@24、`fields`@32、`signals`@40，`sizeof(JObject)` 40→48）。连接表是普通 `malloc` 存储、惰性创建、**只经所属对象可达**、不注册为 GC 根；对象不可达时表连同 handler 引用一起回收。
- `gc.c`：`OBJ_OBJECT` 精确追踪表内每个条目的 signal 名（JString）与 handler（JValue），并统计表字节；sweep 与 `j_rt_free` 经 `j_signal_table_destroy` 恰一次释放表；`j_object_new` 显式把 `signals` 置 NULL（free-list 复用节点也由 `gc_heap_take` 的 memset 清零）。
- 新增 `runtime-native/src/signal.c`（四原语 + 表销毁）与 C 测试 `runtime-native/tests/test_signal.c`（ctest 新增第 38 项）。
- 未新增 opcode / `JTag` / `JObjKind` / `.jbc` 记录 tag / 公开 `jadeer_rt.h` 既有声明；只追加了 `J_HOST_CAP_SIGNAL` 宏与注释。
- **最小 compiler 修正（captain 已批准保留）**：`compiler/src/hir/link.jde` 的 `relink_expr` 增加 `HirSignalOpExpr` 分支（relink receiver + args）。这修复了项目模式 link 后 signal 实参（handler 函数引用等）未重定位的问题；见 §3。
- 候选锚点因该 compiler 修正从 t3 的 `941F…0BA4` 变为 **`2CF131646DDDFAEFA8C3F8D0BFA18083C54932731209A3B199D27CA803AD06C3`（1,378,123 B）**，两次构建一致、validate 0；t5 必须用最终树复现该新值。
- 验证：Release ctest **38/38**；四个独立套件 65/65、4/4、5/5、5/5；`jadeer check compiler/src` exit 0；t3 signal 门禁 36/36；新 runtime gate 11/11（default + 激进 GC）；844 个旧单文件 fixtures + 20 个旧项目 fixtures 在 t3-cand 与 t4-cand 下 rc/stdout/.jbc SHA **0 差异**；Debug 与 MSVC ASan 通过。

---

## 1. 运行时实现（契约 §5 / §6 / §8.3）

### 1.1 存储模型（`runtime_internal.h`、`signal.c`）

```c
typedef struct JSignalEntry { JString* name; JValue handler; } JSignalEntry;
typedef struct JSignalTable { JSignalEntry* entries; size_t len; size_t cap; } JSignalTable;
struct JObject { JGcObject header; JClass* class; JValue* fields; JSignalTable* signals; };
```

- 表按连接成功顺序保存扁平条目 `(name, handler)`；对同一对象取某 signal 的快照 = 按顺序过滤与 `name` **内容相等**（`j_string_equal`）的条目。按名而不用指针同一性，独立发射的同内容常量命中同一列表。
- 每实例独立：表挂在 `JObject` 上，不同对象永不共享；继承/接口/trait 复制/泛型擦除在运行期都只是“同一对象 + 同名”的自然结果（无 signal id、无类元数据/字段数/vtable 改动）。
- 惰性创建：`signals == NULL` 直到第一次成功 connect；`connect` 用 `realloc` 扩容（0→4→×2，溢出/失败走 `j_rt_oom`），并通过 `j_gc_account` 计入持久字节（只更新计数，**不触发** collection）。connect/disconnect/is_connected 不分配 GC 对象。
- 表/条目只有 malloc 内存；handler 与 name 是 GC 对象，由 §1.4 追踪。

### 1.2 四个原语（`signal.c`，`host_builtins.c` 分发）

统一校验（防御通道，不 abort）：`obj` 必须是 `JV_OBJECT` 且 kind `OBJ_OBJECT`；`name` 必须是 `JV_STRING` 且 kind `OBJ_STRING`；`handler` 必须是三种语言 Callable 表示之一（`JV_BYTECODE_FN` 且 kind 正确、`JV_OBJECT` 且 kind 为 `OBJ_METHOD` 或 `OBJ_CLOSURE`）——与 `JO_IS_CALLABLE` **同一谓词**。坏 obj/name → `JR_ERR_BAD_TAG`；非语言 Callable handler → `JR_ERR_BAD_ARG`（无副作用；host bridge 包装为既有 HostBadArg throwable，`j_function_call` 观察为 `JR_ERR_THROWN` + throwable）。

| id | 名字 | arity | 行为 |
|---|---|---|---|
| 97 | `signal.connect` | 3 | 校验后尾部追加 `(name, handler)`；允许重复；返回 void（`JV_NULL`） |
| 98 | `signal.disconnect` | 3 | 找**第一个** name 内容相等且 handler 相等的条目，`memmove` 保持其余条目相对顺序后移除；无匹配静默 `JR_OK`/void；无表亦 no-op |
| 99 | `signal.is_connected` | 3 | 存在任一匹配 → `JV_BOOL(true)`，否则 false；总读当前表 |
| 100 | `signal.snapshot` | 2 | 新建 `JV_ARRAY`，按连接顺序 push 所有 name 匹配的 handler；空表/无匹配 → 空 Array；每次返回新 Array |

**handler 相等** 直接使用 `j_lang_value_eq`（与 `JO_VALUE_EQ` 同一闭包契约 §2.4 通道）：`JV_BYTECODE_FN` 同一函数句柄；`OBJ_METHOD` 为 fn 句柄相等且 receiver 身份相等（两次求值的 `p.m` 相等）；`OBJ_CLOSURE` 对象身份相等；跨种类不相等（tag 不同或 `JV_OBJECT` 下 method/closure 不互等）；宿主 `JV_FUNCTION`/`JV_CALLABLE` 不是语言 Callable，被拒绝且不参与相等。

`host_builtins.c`：`HB_SIGNAL_CONNECT/DISCONNECT/IS_CONNECTED/SNAPSHOT` 追加在 enum 末尾；`j_host_core_table[100]` 追加 4 行；`host_thunk_96..99` 与 `host_thunk_table[100]`；`host_dispatch` 四个 case 直接调用 `j_signal_*`。旧 96 行与 `host_map_error`/bridge 未动。旧名/旧 arity 行为不变；只在使用 signal 的镜像里才会出现 `signal.*` 的 `HOST_BUILTIN` 常量（t3 emitter 已实现）。

### 1.3 错误 / 异常通道

- 运行期 handler 个数检查由 t3 emitter 的 `JO_CALLABLE_ARITY` + `JO_THROW` 模板产生可捕获 TypeError；t4 的 emit 路径未改 opcode。`JO_CALL n` 的异常在 VM 内传播，handler 异常立即中止后续（t3 模板的循环顺序保证），t4 C 测试的字节码 driver 也复验了该顺序。
- host builtin 防御错误只走既有 bridge（BAD_TAG 原样；BAD_ARG → HostBadArg）。未新增异常类/JResult 码。
- 无匹配 disconnect / 空表 emit（emitter snapshot 得空 Array → 循环体 0 次）均为正常路径，不抛错。

### 1.4 GC（`gc.c`、`object.c`）

- `gc_push_children` 的 `OBJ_OBJECT` 分支：原 class+fields 之后，对 `inst->signals->entries[0..len)` 各 push `JV_STRING(name)` 与 `handler`。于是 `OBJ_METHOD → fn + receiver`、`OBJ_CLOSURE → fn + captures(Array)`、cell/容器等既有分支自动把绑定 receiver、捕获变量与闭包引用一起保活；对象→表→closure→cell→对象、对象→表→bound method→对象 的环由 epoch 标记闭合后 sweep 回收（非移动 GC，身份不变）。
- 表**不是根**：没有全局 registry / C 根 / 条件根；owner 不可达时整组可回收（C 测试逐项验证 `j_gc_object_count` 回落）。
- `gc_destroy_payload` 的 `OBJ_OBJECT`：先 `j_signal_table_destroy(inst)`（free entries + free table + `signals = NULL`），再 `free(fields)`；sweep 回收与 `j_rt_free` 全量销毁走同一析构，恰一次；无 GC 子对象被 deref。
- `gc_payload_estimate(OBJ_OBJECT)` 追加 `sizeof(JSignalTable) + cap*sizeof(JSignalEntry)`（可选的表字节统计；不改变对象计数、不改变自动策略常量）。
- `j_object_new`：`signals = NULL`；`gc_heap_take` 的 calloc / free-list memset 都清零整个节点，复用节点无 stale 指针（C 测试在 `GC_REUSE=1` 的 Release 下覆盖）。
- 根纪律：snapshot 的新 Array 在 `j_array_new` 返回后立即 `j_root_push`，填完再 `j_root_restore`；`j_array_new` 的 stress/自动收集发生在分配节点**之前**，`j_array_push` 只 `realloc` C 缓冲（不是 GC 安全点）。调用期间 `obj/name` 由 `j_function_call` 的实参 root 持有。emitter 的临时值全在 VM 帧局部槽（VM stack buffer root）；handler 调用期间 callee/args 由 JO_CALL 的既有根规则持有。
- 未新增 `JObjKind`（`OBJ_RANGE=17`、`J_GC_KIND_MAX=18` 不变）、`JTag`（`JV_RANGE=15`）、opcode（`JO_BIND_METHOD=0x4E`）、`.jbc` tag/版本；公开 `JValue` 布局不变。

### 1.5 ABI 锚点（§8.3 / SIG-C01/C02）

- `jadeer_rt.h`：仅在既有 `J_HOST_CAP_*` 之后追加 `#define J_HOST_CAP_SIGNAL (1u << 8)` 与注释；`J_HOST_ABI_VERSION 1u` 不变。
- `runtime_internal.h`：`J_HOST_BUILTIN_COUNT 100u`、`J_HOST_CLASS_COUNT 9u`、`J_HOST_REGISTRY_SLOTS 109u`（由前两者派生）。
- `host_builtins.h`：`extern const JHostBuiltinDesc j_host_core_table[100]`。
- 行 97..100：`{"signal.connect",97,3,false,J_HOST_CAP_SIGNAL}`、`{"signal.disconnect",98,3,false,...}`、`{"signal.is_connected",99,3,false,...}`、`{"signal.snapshot",100,2,false,...}`。
- `J_HOST_SET_NONE` / 未配置：四个名字查无 → `JV_NULL`（既有行为）；旧镜像不含 signal 常量，加载/运行不受影响。
- 新 signal 语言镜像为 v2（`HOST_BUILTIN` 记录，按名绑定）；新 runtime 可 validate/run（见 §4）；旧 96 行 runtime 加载预期走既有 missing builtin 通道（t3 已记录）。

---

## 2. 改动文件（t4 自身）

运行时生产代码：
- `runtime-native/include/jadeer_rt.h`（仅追加 cap 宏）
- `runtime-native/src/runtime_internal.h`（JSignalEntry/JSignalTable、JObject.signals、计数 100/109、内部 API 声明与注释）
- `runtime-native/src/signal.c`（**新增**：四原语 + `j_signal_table_destroy`）
- `runtime-native/src/gc.c`（OBJ_OBJECT 追踪、payload 估算、析构释放）
- `runtime-native/src/object.c`（新对象 signals=NULL）
- `runtime-native/src/host_builtins.h` / `-src/host_builtins.c`（行 97..100、enum、thunk、dispatch、表长）
- `runtime-native/CMakeLists.txt`（`src/signal.c` 源列表；新增 `test_signal` 目标 + ctest）
- 四个独立套件 CMake 源列表均加 `../../src/signal.c`：`tests/independent/CMakeLists.txt`、`tests/host-builtins-independent/CMakeLists.txt`、`tests/jbc-tool-independent/CMakeLists.txt`、`tests/vm-runner-independent/CMakeLists.txt`

测试：
- `runtime-native/tests/test_signal.c`（**新增**，6 组：ABI / TABLE / HANDLER / DEFEND / GC1 / GC2）
- `runtime-native/tests/test_host_builtins.c`（static_assert 100/109、新增 cap、四张 k_builtin 表扩到 100 行、循环 100）
- `runtime-native/tests/test_objects.c`（`offsetof(JObject,signals)==40`、`sizeof(JObject)==48`，原有偏移断言保留）
- `runtime-native/tests/test_collection_methods.c`（计数 100/109 + 新行 spot 锚点）
- `runtime-native/tests/host-builtins-independent/test_hbi_gc.c`（want[100]、counts、names[100]×2、handles[100]）
- `runtime-native/tests/independent/rnj_check.h`（static_assert 100/109 + cap）
- `runtime-native/tests/independent/test_rnj_registry.c`（want[100] + 4 行）
- `runtime-native/tests/independent/test_rnj_gc.c`（names/handles 100 + 循环）

compiler 最小配合（已由 captain 批准保留）：
- `compiler/src/hir/link.jde`（+13 行，仅 `relink_expr` 的 `HirSignalOpExpr` 分支，见 §3）

新增语言 fixtures / gate：
- `compiler/fixtures/signal_p_runtime_extra.jde`（SIG-INT02/03/04/05/13/14、SIG-P08/P09 运行期补充；另含 SIG-P18 `_init` 内 connect/emit、不透明 handler 非 void 返回值丢弃、绑定方法 receiver 在 handler 求值时绑定）
- `compiler/fixtures/signal_a07_cross_module_handlers/{lib,main}.jde`（跨模块导入函数 / 静态方法 / 绑定方法 handler）
- `compiler/fixtures/signal_t4_runtime_gate.py`（编译+运行 11 个正例，default 与激进 GC 各一次，逐字节 stdout 对拍）

未改：`docs/**`、`runtime/crates/**`、`build/selfhost/**`、`fixpoint.txt`、`benchmark/**`、`compiler/src` 其余文件（t1/t3 的既有改动保持原样）。

---

## 3. 发现的 t3 缺陷与最小修复（compiler 配合）

**现象**：用 t3 候选编译通过并产出的 `signal_a06_project` 镜像，在 t4 运行时报
`jadeer-vm: runtime error bad-tag at lib::Emitter.fire:0`。

**定位**：HIR dump 显示 `main` 里 `SignalOp(connect...)` 的 handler 是
`FunctionRef(index=0, name="on_fired")` —— 这是 `main` 模块内下标 0；但
`compiler/src/hir/link.jde` 的 `relink_expr` 没有 `HirSignalOpExpr` 分支，项目
link 后该下标没被加上 `function_base["main"]`，仍为 0；合并程序里 function #0
是 `lib::Emitter.fire`。于是 `e.fired.connect(on_fired)` 实际连接了 `Emitter.fire`
方法本身，`JO_IS_CALLABLE` 通过、connect 成功，随后 `fire` 的 emit 循环
`JO_CALLABLE_ARITY` 得到 arity 1-1=0 与期望 1 不符前的 `JO_CALL` 路径
（bound method 的 fn 为 bytecode fn 但 receiver 是 `e`，实际在 `JO_CALL` 里
对 `Emitter.fire` 调用时 `self`=e、参数 1 与 `JO_CALLABLE_ARITY` 结果一致——
错误最终在 handler 内部 `JO_GET_FIELD` 之类处报 bad-tag）。HIR 的 signal
节点是 t3 新增，link 的表达式遍历没有同步加入它。

**修复**（`compiler/src/hir/link.jde`，紧接 `HirHostBuiltinCallExpr` 分支）：
```jadeer
if expr is HirSignalOpExpr:
    var hso: HirSignalOpExpr = expr as HirSignalOpExpr
    if hso.receiver != null:
        var hso_recv: HirExpr = hso.receiver as HirExpr
        self.relink_expr(hso_recv)
    for hso_arg in hso.args:
        self.relink_expr(hso_arg)
    return
```
`signal_name` 是字符串不重定位；receiver（含 `self`/local/global/调用表达式）
与全部实参（emit 实参、connect/disconnect/is_connected 的 handler 实参，含
`HirFunctionRefExpr`/`HirMethodRefExpr`/`HirLambdaExpr`/`HirGlobalExpr` 等）都
递归 relink。单文件模式不经过 link，旧程序无 `HirSignalOpExpr`，因此旧字节
不受影响（§4 实测 844+20 fixtures 0 差异）。

**修复后**：a06 输出 `fired 1 / true / false / produced 1 / true`；新增 a07
（导入函数、静态方法、绑定方法 handler）也输出正确；jadeer check
compiler/src exit 0；候选 SHA 变化见 §4。

---

## 4. 验证证据（命令 / 结果 / 日志在 `%TEMP%\jadeer-t4\`）

环境：Windows x64，MSVC 14.44 / Ninja，CMake 位于 VS 安装目录（PATH 未预置，
经 `vcvars64.bat` 加载环境后构建）。日志文件均为 UTF-8。

### 4.1 任务卡 verify 两命令

| 命令 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | exit 0（`ninja: no work to do.`；`verify-build.log`） |
| `runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | exit 0：`jadeer: check ok: compiler\src\main.jde`（`verify-check.log`） |

### 4.2 测试套件

| 套件 | 结果 | 日志 |
|---|---|---|
| Release `ctest --test-dir runtime-native\out\build\x64-Release -C Release` | **38/38 passed**（原 37 + `test_signal`） | `verify-ctest.log` |
| Debug（fresh `build\debug`, GC_REUSE=0）6 个 GC/对象/host/signal 测试 | **6/6 passed** | 构建输出 / ctest |
| MSVC ASan（fresh `build\asan`, `/fsanitize=address`）`test_signal` / `test_objects` / `test_gc` / `test_host_builtins` | 全部 exit 0，无 ASan 报告（`asan-*.log`）；`jadeer-vm` ASan 版运行 11 个 signal 语言程序全 exit 0、输出正确、日志无 AddressSanitizer/error | `asan-*.log`, `asan-run-*.log` |
| 独立 `independent` | **65/65 passed** | `build\independent` |
| 独立 `host-builtins-independent` | **4/4 passed** | `build\host-builtins-independent` |
| 独立 `jbc-tool-independent` | **5/5 passed** | `build\jbc-tool-independent` |
| 独立 `vm-runner-independent` | **5/5 passed** | `build\vm-runner-independent` |

> 注：Windows 上 MSVC ASan 不支持 `detect_leaks=1`（运行时报
> `detect_leaks is not supported on this platform`）；上述 ASan 运行是
> `halt_on_error=1:detect_leaks=0`。泄漏面由：显式释放路径（sweep 与
> `j_rt_free` 同一 `j_signal_table_destroy`）、free-list 清零、churn/多
> JState 反复建/销毁测试（C `test_signal` GC1(D)/(E)、GC2）与 t5 的独立
> ASan/valgrind 复核共同覆盖。

### 4.3 单 stage 候选（SIG-B01/C10）

seed = 当前已跟踪 `build/selfhost/stage1.jbc`（1,310,181 B / SHA256
`510117EB27F7E0626A40E6C350928180D1346E9E1C90B868573D2F74DDF44EC3`）。
命令：
```
runtime-native\out\build\x64-Release\jadeer-vm.exe build\selfhost\stage1.jbc ^
  --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- ^
  compiler\src\main.jde --emit-jbc %TEMP%\jadeer-t4\cand-t4.jbc --sema-root compiler\src
```
- 结果：**1,378,123 B / SHA256 `2CF131646DDDFAEFA8C3F8D0BFA18083C54932731209A3B199D27CA803AD06C3`**
- 两次独立构建（`cand-t4.jbc`、`cand-t4-b.jbc`）字节/大小/SHA 完全一致；`jadeer-jbc validate` exit 0（`valid`）。
- **相对 t3 变更**：t3 记录为 1,377,799 B / SHA256 `941F2CA52CEDE047A57796B387C55F39FD547E461DAC8B69537EC9A7BF010BA4`（从 `build/selfhost/stage1.jbc` 编译 t3 树）。t4 只因 `compiler/src/hir/link.jde` 增加 `HirSignalOpExpr` relink 分支（+324 B）而改变，属已批准的最小 compiler 配合；t5 须用最终树复现新锚点。t4 未改 `build/selfhost/**` / `fixpoint.txt`（三级固定点由 t7 重建）。
- `%TEMP%\jadeer-t4\cand-t4-build.log` / `cand-t4-build-b.log` 记录编译输出（SEMA diagnostics 0，wrote … bytes 1378123）。

### 4.4 语言级 signal 门禁（t3 脚本 + t4 runtime gate）

- `python compiler\fixtures\signal_run_tests.py <vm> %TEMP%\jadeer-t4\cand-t4.jbc`
  → **36/36 PASS**（t3 原有正/负 fixtures 在新候选上全通过；`signal-fixture-gate-t4.log`）。
- `python compiler\fixtures\signal_t4_runtime_gate.py <vm> %TEMP%\jadeer-t4\cand-t4.jbc`
  → **11/11 PASS**（`signal-t4-runtime-gate.log`）。每个 case 在 default、
  `JADEER_GC_DISABLE=1`、`JADEER_GC_THRESHOLD=1` + `JADEER_GC_BYTES=1`（每次分配
  触发完整 GC）三种环境下各跑一次，stdout 逐字节与期望一致、stderr 空、exit 0。覆盖：
  - t3 正例 8 个：`signal_a01_class_basic`、`a02_abstract`、`a03_trait`、
    `a04_interface`、`a05_generic`、`h_handlers`、`p_semantics`、
    `n10_trait_own_compatible`（编译+运行；修复前它们只做过 check/compile）
  - t4 新增 `signal_p_runtime_extra`（INT02/03/04/05/13/14、P08/P09；另含 SIG-P18
    `_init` 内 connect/emit、不透明 handler 非 void 返回值丢弃、绑定方法 receiver
    求值时绑定；stdout 期望见 fixture 头部与 gate 脚本）
  - t4 新增 `signal_a07_cross_module_handlers`（导入顶层函数/静态方法/绑定方法
    handler；跨模块 HirSignalOpExpr relink）
  - t3 `signal_a06_project`（跨模块 class/trait/interface；t4 修复后输出
    `fired 1 / true / false / produced 1 / true`）
- 另：`jadeer.exe` 在 `JADEER_STAGE1=%TEMP%\jadeer-t4\cand-t4.jbc` 下
  `check`/`run` 新 fixture 均 exit 0，输出与 gate 一致（`cli-run-extra.log`）。
- t3 原候选对 a06 的失败（bad-tag）及 t4 候选修复后通过：见 §3；证据
  `lang\signal_a06_project.dump.txt`、`lang\signal_a06_project.t4.out.txt`。

### 4.5 旧字节 / 旧 fixtures / 旧资产 / bootstrap 兼容

| 检查 | 结果 |
|---|---|
| 844 个旧单文件 fixtures（`compiler/fixtures/*.jde`，排除 `signal_*`）分别用 t3-cand 与 t4-cand 编译，比较 rc、stdout+stderr、输出 `.jbc` SHA256 | **844/844 相同，0 差异**（`old-fixture-compare/differences.txt` 为空；约 63 s） |
| 20 个旧项目 fixtures（`compiler/fixtures/*/main.jde`，排除 signal，带 `--sema-root`）同上 | **20/20 相同，0 差异**（输出见会话日志） |
| 已跟踪旧 `.jbc` 资产 SHA | `build/selfhost/stage{1,2,3}.jbc` 均 1,310,181 B / `510117EB…44EC3`（逐字节未变；git status 未列为改动） |
| 旧 `.jbc` validate（新 `jadeer-jbc`） | stage1/2/3 + `rnib_probe_file.jbc` + 6 个 `benchmark/_generated/jadeer/*.jbc` 全 exit 0 |
| `git status`（t4 结束） | 未改 `build/selfhost/**`、`fixpoint.txt`、`benchmark/**`、`runtime/crates/**`；`docs/` 仅 t2 既有未跟踪的 `JADEER_SIGNAL_CONTRACT.md`（非 t4 改动） |
| `git diff --check` | exit 0 |

### 4.6 `test_signal.c` 覆盖面（C 层）

- **ABI**：100/9/109、`J_HOST_CAP_SIGNAL==1<<8`、ABI 1、旧行 spot 锚点、4 行逐字段（id/name/arity/variadic/caps）、NONE registry → JV_NULL、CORE 绑定与 arity-1/arity+1 → `JR_ERR_ARITY`。
- **TABLE**：空快照空 Array、connect 尾部追加、重复 connect、内容相同独立名字（两个字符串对象）、不同名字/对象隔离、snapshot 是新 Array 且改动 snapshot 不影响表、is_connected any-match、disconnect 仅移除首个匹配（连 3 同 handler 等）、无匹配/无表 no-op、void 返回 JV_NULL。
- **HANDLER**：bytecode fn 身份、bound method（fn+receiver）、closure 对象身份、跨种类不等、重复条目逐个 disconnect、非匹配 bound method 不误删。
- **DEFEND**：坏 obj/name tag → `JR_ERR_BAD_TAG`；5 种非语言 Callable（int/null/String/`JV_FUNCTION`/`JV_CALLABLE`）× 三个 handler 操作 → `JR_ERR_THROWN` + throwable 且表无副作用；6 个错 arity 调用 → `JR_ERR_ARITY`。
- **GC1**：表不保活 owner（回收后 object_count==base）；free-list 复用对象 signals 为空（无 stale）；a.connect(b.m) 后 b 仅由表保活（object_count==base+3：a,b,bm；GC 后仍可由 `j_object_class(b)` 访问且 snapshot 命中 bm）；disconnect 后 b/bm 回收（base+1）；丢 a 全回收；o→table→closure→captures→cell→o 环全回收；o→table→bound method→o 环全回收；64 连+32 断 churn 后计数回落；`j_rt_free` 带存活连接表不崩溃/不重复释放。
- **GC2（stress）**：`j_gc_set_stress(true)` 下 16 轮 snapshot（cl/bm 只经表保活）指针与长度一致 → 组快照/then disconnect 全部表条目/在 handler 内分配 array 的字节码 emit driver（snapshot→disconnect loop→call loop，每轮 `NEW_ARRAY` 触发 full GC）→ snapshot Array 是未调用 handler 的唯一根（断开表后）仍被正确追踪；闭包 handler 捕获的 String 在多次 GC 后仍可经 driver 调用读回同一对象；捕获 cell 计数为 1（h_other 在 disconnect 后仍从快照被调用一次）；64 个重复 connect 后 len 66、逐个 disconnect 回 len 2；stress 关后显式 collect，表仍持有 cl/bm、capture 值仍有效。

---

## 5. 备注 / 残余与交接

- **t3 原锚点 941F…0BA4 → t4 2CF1…06C3**：唯一原因是 `compiler/src/hir/link.jde` 的 `HirSignalOpExpr` relink 修复（§3）。除该 13 行外未动 compiler 源码；t1/t3 既有改动保持原样。t5 复现候选必须用最终树（含 link.jde 修复）；t7 三级固定点也需从此树重建。
- **t3 fixture 缺口**：t3 的 `signal_p_semantics.jde` 中 `recursive` 实际 emit 的是新建（未连接）box，未形成递归；t4 新增 `signal_p_runtime_extra.jde` 用同一 `rec_box` 真正递归并覆盖 INT02/03/04/13/14/P08/P09。`signal_a06_project` 跨模块 handler 引用在 t3 仅编译未运行，t4 发现并修复了 link 缺陷；新增 a07 进一步覆盖导入函数/静态方法/绑定方法 handler。
- **POSIX 未实跑**（Windows x64/Release+Debug+ASan 已跑）；t5 按团队做法记录。
- **ASan leak detection** 在 Windows MSVC 不受支持（见 §4.2 注）；UAF/越界/重复释放由 ASan 覆盖，leak 复核交 t5（可用 valgrind/Linux 或逐对象计数/分配器统计）。
- **未新增** opcode/JTag/JObjKind/.jbc 记录 tag；`JObject` 是 runtime-internal 布局（`sizeof` 40→48，既有字段偏移不变），公开 `jadeer_rt.h` 旧声明未改，仅追加 `J_HOST_CAP_SIGNAL`。`test_objects.c` 的内部布局锚点相应从 40 改为 48 并新增 `signals` 偏移 40 断言。
- 证据根目录：`%TEMP%\jadeer-t4\`（报告副本 `t4-signal-runtime-report.md`）；`build\debug`、`build\asan`、`build\{independent,host-builtins-independent,jbc-tool-independent,vm-runner-independent}` 为 fresh out-of-tree 构建目录；`cand-t4.jbc` / `cand-t4-b.jbc` 为候选。
- 本报告不自行判定 t6 审核结论；t6 复核时请重点看 §1.4 根纪律、§3 link 修复范围与 §4.4 的 GC 压力门禁。
