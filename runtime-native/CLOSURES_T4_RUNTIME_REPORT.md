# 闭包 / lambda / 函数值 / Callable — t4 runtime-native 实现报告

任务：t4「闭包对象 / 捕获环境 / GC 与 VM 调用分派（runtime-native）」
依据：`docs/JADEER_CLOSURES_CONTRACT.md` §6.1–§6.6、§6.5；t3 交接的 scalar `as`
最小 append-only 方案（方案 A：扩展 `JO_IS_TAG` selector 0..6）；t3 追加的
项目模式 `print.render` 去 `::` 模块前缀要求。
改动范围：仅 `runtime-native/`（未改 `compiler/src/`、`docs/`、`runtime/`、`scripts/`）。
`compiler/fixtures/closures_t3_*` 为 t3 的 fixtures，本任务未改。

> 注意：`git status` 里 `runtime-native/CMakeLists.txt`、`src/host_builtins.c`、
> `tests/test_host_builtins.c`、`tests/test_jadeer_cli_integration.c`、
> `tools/jadeer.c` 在 t4 开工前已有上一批次未提交改动；本报告只描述 t4 追加的部分，
> 未回退任何既有改动。

---

## 1. 变更文件

| 文件 | 变更 |
|---|---|
| `include/jadeer_rt.h` | `JOp` append-only 追加 `JO_IS_CALLABLE=0x4B`、`JO_MAKE_CLOSURE=0x4C`、`JO_CALLABLE_ARITY=0x4D`、`JO_BIND_METHOD=0x4E`；`JO_IS_TAG` 注释更新 selector 0..6；既有枚举值/布局/API 签名未改 |
| `src/runtime_internal.h` | `JObjKind` 追加 `OBJ_CLOSURE = 16`（紧跟 `OBJ_METHOD = 15`）；新增 `JClosure{JGcObject header; JValue fn; JValue captures;}`（x64：fn@24、captures@40、sizeof==56，测试 static_assert 锁定） |
| `src/gc.c` | `gc_destroy_object`：`OBJ_CLOSURE` 无额外堆缓冲；`gc_mark_object` 新增 `OBJ_CLOSURE` → `gc_mark_value(fn)` + `gc_mark_value(captures)`（cell 是既有 `JV_ARRAY`，由既有 OBJ_ARRAY 分支精确追踪） |
| `src/vm.c` | `j_vm_validate`：V1 合法 opcode 扩至 0x00..0x4E，V2 四个新 opcode operand==0，`JO_IS_TAG` 合法 selector 0..6；dispatch 实现 4 个新 opcode；`JO_IS_TAG` 改为 7 项 tag 表；`vm_call_dispatch` 新增 `OBJ_CLOSURE` 分支 |
| `src/bc_format.c` | `bc_check_code`：0x4B..0x4E 要求 operand==0；`JO_IS_TAG` selector 上限 2→6；其余 V 规则不变。`bc_save_discover` 的 `JV_OBJECT` 分支对 `OBJ_CLOSURE` 仍落到 `else → JR_ERR_UNSERIALIZABLE`（新增回归测试） |
| `src/lang_ops.c` | `j_lang_value_eq` 新增 `case JV_OBJECT`：两边都是 `OBJ_METHOD` 时 `*out = j_value_equal(fn_a, fn_b) && j_value_equal(receiver_a, receiver_b)`；其它对象对（闭包/普通实例/class/module/throwable）保持指针身份。`j_lang_bound_method_new` 未改 |
| `src/host_builtins.c` | `host_render_value` 新增：`JV_BYTECODE_FN` → `<function NAME>` / 名含 `.` → `<static method NAME>`；`OBJ_METHOD` → `<bound method NAME>`；`OBJ_CLOSURE` → `<closure NAME>`（整名保留）。新增 `host_callable_name_offset`：`JV_BYTECODE_FN` 与 `OBJ_METHOD` 的 fn 名取最后一个 `::` 之后的可见名（`lib::add`→`add`，`lib::Player.make`→`Player.make`）；`OBJ_CLOSURE` 不去前缀。既有其它 tag 的渲染逐字节不变 |
| `tools/jbc_tool.c` | `k_opcode_names[0x4F]` 追加 4 个助记符；`emit_mnemonic` 上限 0x4E；`JO_IS_TAG` 注解追加 `int/float/bool/String`；validate 走 `j_bc_load`（bc_format 同步） |
| `CMakeLists.txt` | 新增 `test_is_callable`、`test_make_closure`、`test_callable_arity`、`test_bind_method`、`test_closure_call` 五个 ctest（含 MSVC / 非 MSVC 编译选项） |
| `tests/closure_test_helpers.h` | 5 个新测试共用的小工具（CHECK、cu/cstr/cfn、cmake_closure；cmake_closure 在入口 root 参数） |
| `tests/test_is_callable.c` | 新：0x4B 验证/操作数/执行全值域/不分配/GC stress |
| `tests/test_make_closure.c` | 新：0x4C 成功/零捕获/字段布局/边界预算/坏 tag/坏 handle/未验证 fn 验证/坏编码拒绝/GC 标记/环回收/图像 roundtrip/不可序列化 |
| `tests/test_callable_arity.c` | 新：0x4D 三种表示/边界（method arity 0、native fn 绑定）、非可调用值、坏 handle、下溢、算术衔接、GC stress 不泄漏 |
| `tests/test_bind_method.c` | 新：0x4E 静态绑定（不查类表）/任意非 null receiver/每次新对象/坏输入无泄漏/下溢/操作数/绑定方法相等（含容器递归）/不可哈希/GC stress |
| `tests/test_closure_call.c` | 新：闭包调用（参数+capture 槽布局、共享 cell、多捕获、每帧独立 cell、捕获数组替换）、递归自引用、arity 错误不执行 body、未验证/坏 fn、坏 captures/budget、异常经闭包帧到调用方 handler、未捕获路径、`JO_CALL_TUPLE`、GC 环回收、stress churn 不泄漏、`print.render` 三种表示 + `::` 去前缀 + 容器 |
| `tests/test_is_tag.c` | 按 append-only 语义迁移：selector 3..6 由非法改为合法并纳入执行矩阵；保留 opcode 样本 0x4B→0x4F |
| `tests/test_jbc_tool.c` | 新增 `test_closure_tool_names`：dump 出现 4 个新助记符与 `; tag=int/float/bool/String`；validate/info 正常；selector 7 与四个新 opcode 的非零 operand 在线上被拒（exit 4）；include `runtime_internal.h` 以便对已注册函数做 wire 级字节 mutation |
| 既有 ctests（8 个主 ctest + 6 个 independent 文件） | 仅迁移“首个保留 opcode”负样本 0x4B → 0x4F 及对应注释（上一批次同样做过 0x49→0x4B 的迁移） |

---

## 2. 运行期语义 / 对象布局 / GC

### 2.1 对象

```c
typedef struct JClosure {
    JGcObject header;   /* next@0, kind@8, size@12, mark@16, padding; header 24B */
    JValue    fn;       /* JV_BYTECODE_FN：lambda 合成函数句柄 */
    JValue    captures; /* JV_ARRAY：按 capture 顺序的 cell 盒；cell 为单元素 Array */
} JClosure;
```

- 闭包句柄是 `JV_OBJECT` 且 `((JGcObject*)ptr)->kind == OBJ_CLOSURE (16)`；不新增 `JTag`。
- 捕获 cell 复用既有单元素 `Array`；被捕获局部/参数槽内存放 cell（emitter 的 box-aware
  读写 / 建盒时机属 t3）。cell 对象由既有的 Array 精确标记递归。
- `OBJ_CLOSURE` 不序列化：`j_bc_save` 的图发现阶段遇 `OBJ_CLOSURE` → `JR_ERR_UNSERIALIZABLE`
  （直接常量或经数组间接都测试）。

### 2.2 GC

- `gc_mark_object` 的 `OBJ_CLOSURE` 分支用 `gc_mark_value` 标 `fn` 与 `captures`。
- `captures` 数组 → cell 数组 → 值；当 cell 里是闭包自身（自引用）或数组环时按标记-清除
  正常处理：不可达后 `j_gc_collect` 一次回收全部环成员，`j_gc_object_count` 回到基线。
- `JO_MAKE_CLOSURE`：两个操作数在 `gc_alloc_object` 可能触发的 stress 回收期间仍留在 VM
  操作数栈上（被 stack buffer root 标记），分配后才折叠栈。
- `JO_BIND_METHOD`：`j_lang_bound_method_new` 内部 root fn/receiver 后再分配；调用前先验证
  `fn` 合法，避免其内部 abort。
- 闭包调用建帧：`vm_bind_bytecode_frame` 可能 realloc `vm->stack`；调用期间把 `JValue clo`
  临时 `j_root_push`，绑定后从 root 的 `clo` 重新取 `cl`/`caps`，复制 capture cell 到帧
  local，再恢复 root 并 `vm_sync_stack_root`。帧 fn 槽是 `cl->fn`（`JV_BYTECODE_FN`），
  不是闭包句柄——`vm_exec` 仍按 `JBytecodeFunction*` 读取。

### 2.3 新 opcode（operand 必须为 0）

| opcode | 栈 | 语义 / 失败 |
|---|---|---|
| `JO_IS_CALLABLE` 0x4B | `[v]→[bool]` | true iff `v.tag == JV_BYTECODE_FN`，或 `v.tag == JV_OBJECT && ptr != NULL && kind ∈ {OBJ_METHOD, OBJ_CLOSURE}`。其余 tag（null/bool/int/float/String/容器/普通对象/throwable/class/module/`JV_FUNCTION`/`JV_CALLABLE`/`JV_TASK`）→ false；不分配、永不因值失败。按契约逐字：`JV_BYTECODE_FN` 仅凭 tag 为 true，不解引用（NULL handle 不会崩；调用时由 call 分支报 BAD_TAG） |
| `JO_MAKE_CLOSURE` 0x4C | `[fn][caps]→[closure]` | 弹 caps（须 `JV_ARRAY`，len 可为 0）与 fn（须合法 `JV_BYTECODE_FN` handle）；未 validated 先 `j_vm_validate`（坏编码→`JR_ERR_BAD_ENCODING`）；防御检查 `arity + caps.len ≤ local_count`（违反→`JR_ERR_BAD_TAG`）；`gc_alloc_object(OBJ_CLOSURE)`；结果 `JV_OBJECT` |
| `JO_CALLABLE_ARITY` 0x4D | `[v]→[int(bigint)]` | `JV_BYTECODE_FN`(合法 handle)→arity；`OBJ_METHOD` 且 fn 为合法 bytecode handle 且 arity≥1→arity-1；`OBJ_CLOSURE` 且 fn 为合法 bytecode handle→fn.arity；其它（含 native fn 绑定的 method、坏 handle、null、非调用值）→`JR_ERR_BAD_TAG` |
| `JO_BIND_METHOD` 0x4E | `[receiver][fn]→[OBJ_METHOD]` | 栈顶 fn 须合法 `JV_BYTECODE_FN` handle、receiver 须非 `JV_NULL`（任意非 null 值均可）；直接 `j_lang_bound_method_new`，**不查类表**；失败 `JR_ERR_BAD_TAG` |

`JO_IS_TAG` 0x49 扩展（scalar `as` 严格检查，方案 A）：

| selector | 0 | 1 | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|---|
| tag | `JV_ARRAY` Array | `JV_TUPLE` Tuple | `JV_DICT` Dictionary | `JV_BIGINT` int | `JV_FLOAT` float | `JV_BOOL` bool | `JV_STRING` String |

- `[v]→[bool]`，`v.tag == 对应 tag`；不分配、永不因值失败；selector > 6 或 opcode > 0x4E 在
  `j_vm_validate` / `bc_check_code` 均 `JR_ERR_BAD_ENCODING`。
- emitter 用它实现 `any as int/bool/String/float`（及可空）的运行期 tag 复查：失败分支由
  emitter 抛可捕获 TypeError（可空失败→null）；本任务只提供谓词，不改变既有类/枚举 `as`
  路径（`JO_IS_KIND` + 旧失败通道）的发射字节。

### 2.4 `vm_call_dispatch` 的 `OBJ_CLOSURE` 分支顺序

1. `cl = (JClosure*)callee.as.ptr`；`cl->fn` 须 `JV_BYTECODE_FN` 合法 handle（否则
   `JR_ERR_BAD_TAG`）；未 validated 先 validate（失败→`JR_ERR_BAD_ENCODING`）；
2. `argc_logical != fn->arity` → `JR_ERR_ARITY`（防御；emitter 先做编号检查）；
3. `captures` 须 `JV_ARRAY` 且 ptr 非 NULL（否则 `JR_ERR_BAD_TAG`）；
4. `arity + captures.len ≤ local_count` 否则 `JR_ERR_BAD_TAG`；
5. `j_root_push` 闭包句柄 → `vm_bind_bytecode_frame(... fn ..., callee_index, prefix=NULL,
   suffix=args)`（帧 fn 槽=fn，locals[0..arity)=实参，其余 null）；
6. `captures->items[i]` 依次复制到 `vm->stack[callee_index + 1 + arity + i]`
   （即帧 local 下标 `arity+i`）；恢复 root；`vm_sync_stack_root`；返回 `JR_OK`。
7. 既有 `JV_BYTECODE_FN` / `OBJ_METHOD` / `JV_FUNCTION` / `JV_CALLABLE` 分支未改；
   `JO_CALL_TUPLE` 展开参数后同样进入该 dispatch（已测试）。

### 2.5 相等 / print / 工具

- `j_lang_value_eq`：两个 `OBJ_METHOD` 比较 fn（`j_value_equal`）+ receiver
  （`j_value_equal`，对象接收者即指针身份）；其它对象对（含闭包、普通实例）为指针身份。
  `j_value_equal`/`j_value_hash` 不动：绑定方法与闭包键仍不可哈希。
- `host_render_value`：
  - `JV_BYTECODE_FN`：可见名含 `.` → `<static method NAME>`，否则 `<function NAME>`；
  - `OBJ_METHOD`：`<bound method NAME>`（fn 可为 bytecode 或 host `JV_FUNCTION`）；
  - `OBJ_CLOSURE`：`<closure NAME>`（完整 lambda 名，如 `lib$lambda$0`）；
  - 项目模式规范名 `lib::add` / `lib::Player.make` / `lib::Player.hit`：fn 名与方法 fn 名
    取最后一个 `::` 后的可见名再分类；lambda 名无 `::` 不受影响；容器递归复用既有逻辑。
- `jadeer-jbc`：`validate`/`dump`/`info` 同步新助记符与 `; tag=` 注解；旧镜像输出不变
  （`test_jbc_tool` 既有 T-JBC-P/N/GC 组全绿 + 新 `test_closure_tool_names`）。

---

## 3. 兼容性

- 未改 `.jbc` 魔数/版本/头/记录/字段/`JTag`/`JValue`/`JResult`；仅 append 4 个 opcode +
  `OBJ_CLOSURE` kind；`JO_IS_TAG` selector 域由 0..2 扩为 0..6。
- V1 合法 opcode 范围 0x00..0x4E；首个保留 opcode 为 **0x4F**（既有 8 个主 ctest 与 6 个
  independent 测试里的 0x4B 保留样本已迁移到 0x4F；上一批次已做过同样迁移）。
- 旧镜像（无新 opcode/selector）在新 loader 下验证/运行行为不变；canonical dump/info 测试
  全绿。新镜像在旧 loader 下仍按未知 opcode / 非法 selector 拒绝（可接受）。
- 旧 `.jbc` 字节不变由 t3 的字节比较证据负责；t4 未改 `compiler/src`。
- `gc_stress` 下全链路（MAKE_CLOSURE / CALL / BIND / ARITY / IS_CALLABLE / print / 递归）无
  崩溃、无泄漏（对象计数回落）。

---

## 4. 验证命令与结果

（工具链：`cmake` 不在 PATH，构建时先 `call vcvars64.bat`，再用
`Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe`。
以下为实际执行的结果；日志：`C:\temp\closures_t4_ctest_x64Debug.log`、
`C:\temp\closures_t4_native.json`。）

1. **规范构建**：`cmake --build runtime-native\out\build\x64-Debug` → 成功（70→ 全部目标）。
2. **ctest（x64-Debug，29 个 add_test：原 24 + 新 5）**：
   `ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure`
   → `100% tests passed, 0 tests failed out of 29`（25.04 s；保存于上方日志）。
   - 既有 24 个（含 `test_is_tag`(已迁移 0..6)、`test_get_pending`、`test_bytecode_format`、
     `test_vm`、`test_vm_language`、`test_tuple_from_array`、`test_suspend`、`test_exceptions*`、
     `test_vm_runner`、`test_jbc_tool`、`test_host_builtins`、`test_jadeer_cli*` 等）全绿。
   - 新增：`test_is_callable`、`test_make_closure`、`test_callable_arity`、`test_bind_method`、
     `test_closure_call` 全绿。
   - 备注：t3 并行运行 `jadeer` 时 `test_jadeer_cli_integration` 的 TEMP `jadeer-*` 目录计数
     检查会因并发新建临时目录而偶发失败（环境竞态）；t3 空闲时复跑通过，与 t4 改动无关。
3. **independent 测试（自行 CMake 构建全部 65 个）**：
   `cmake -S runtime-native\tests\independent -B runtime-native\out\build\x64-Debug-independent-t4 -G Ninja -DCMAKE_BUILD_TYPE=Debug`
   → 构建成功；`ctest --test-dir runtime-native\out\build\x64-Debug-independent-t4`
   → `100% tests passed, 0 tests failed out of 65`（含迁移后的 `test_rnd_exec`、
   `test_rne_task`、`test_rnf_error`、`test_rnia_error`、`test_rnib_validate`、`test_vm0_value`）。
4. **ASan**（MSVC `/fsanitize=address`，`x64-Debug-asan-t4`）：5 个新测试全 exit 0、无
   ASan 报告（`test_is_callable` / `test_make_closure` / `test_callable_arity` /
   `test_bind_method` / `test_closure_call`）。
5. **端到端 native 门禁**（t3 候选 `C:\temp\closures_t3\candidate-emitter2.jbc`，
   1,279,731 B，sha256 `596A433D9DE0A0737C43210F24EF7E6B8B19D95AC81ADAAA38B5220B7067073C`）：
   `python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 C:\temp\closures_t3\candidate-emitter2.jbc --report C:\temp\closures_t4_native.json`
   → `native compare: 195 selected, 195 passed, 0 failed (ext,parity,reject_ok)`。
   t3 的 `closures_t3_run_tests.py --stage1 candidate-emitter2.jbc` 另报
   `127 selected, 127 passed, 0 failed`（runtime 生效后的 build/validate/dump/vm/run 对拍）。
   info 7/7、legacy_smoke 4/4 见 t3 日志（`C:\temp\closures_t3\info.log`、
   `legacy_smoke.log`）。
6. **t4 verify 命令**：
   - `runtime\target\release\jadeer.exe check compiler\src` → exit 0；
   - `runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_closure_runtime_smoke.jbc`
     → `jadeer: built C:\temp\jadeer_closure_runtime_smoke.jbc` exit 0；
   - `jadeer-jbc.exe validate C:\temp\closures_t3\candidate-emitter2.jbc` → `valid ...` exit 0；
   - `jadeer-jbc.exe validate C:\temp\jadeer_closure_runtime_smoke.jbc` → valid（见下）。
7. **jbc_tool 新 opcode**：`test_closure_tool_names` 通过（dump 含
   `JO_IS_CALLABLE/JO_MAKE_CLOSURE/JO_CALLABLE_ARITY/JO_BIND_METHOD` 与
   `; tag=int/float/bool/String`；selector 7 与 4 个新 opcode 的非零 operand 的镜像
   `validate` 均 exit 4 + `invalid bytecode image`）。

---

## 5. Errata 登记建议（t7 写入契约 §13 / 父格式契约后记）

- **E-xx（t3/t4）**：`JO_IS_TAG` (0x49) 的合法 selector 域由 0..2 扩为 0..6：
  3=int(`JV_BIGINT`)、4=float(`JV_FLOAT`)、5=bool(`JV_BOOL`)、6=String(`JV_STRING`)；
  语义仍为 `[v]→[bool]` 纯 tag 谓词、不分配、永不因值失败；7+ 仍 `JR_ERR_BAD_ENCODING`。
  目的：captain 批准的 scalar `as` 严格检查（`any as int/bool/String/float` 及可空：失败分支
  可捕获 TypeError / 可空失败 null，由 emitter 抛）。测试：`test_is_tag.c` 旧断言
  “selector 3 非法”改为 0..6 合法；`test_closure_tool_names`。
- **E-xx（t4）**：首个保留 opcode 由 0x4B 移至 **0x4F**（0x4B..0x4E 分别
  `JO_IS_CALLABLE/JO_MAKE_CLOSURE/JO_CALLABLE_ARITY/JO_BIND_METHOD`，operand 必须 0）；
  既有 8 个主 ctest + 6 个 independent 测试的负样本从 0x4B 迁移到 0x4F。
- **E-xx（t4）**：`print.render` 项目模式名字：`JV_BYTECODE_FN` 与 `OBJ_METHOD` 的 fn 名
  取最后一个 `::` 之后的可见名再分类（`lib::add`→`<function add>`、
  `lib::Player.make`→`<static method Player.make>`、`lib::Player.hit`→
  `<bound method Player.hit>`）；`OBJ_CLOSURE` 保留整名 `<closure lib$lambda$0>`。
  依据 oracle `render_value` 使用未限定函数/类名；与 t2 README 提醒一致。
- **E-xx（t4，格式后记）**：`.jbc` 版本/头/记录/`JTag` 不变；运行期追加 OBJ_CLOSURE=16
  与 4 个 opcode；`JO_IS_TAG` selector 扩展；`OBJ_CLOSURE` 不可序列化
  （`JR_ERR_UNSERIALIZABLE`）。旧 `.jbc` 字节不变由 t3 证据负责。

---

## 6. 边界 / 已知限制

- **语言 Callable 仅三种表示**：`JV_BYTECODE_FN`、`OBJ_METHOD`、`OBJ_CLOSURE`；宿主
  `JV_FUNCTION` / `JV_CALLABLE` 明确不属于语言 `Callable`（`JO_IS_CALLABLE` 返回 false，
  `JO_CALLABLE_ARITY` 返回 BAD_TAG；native fn 的 OBJ_METHOD 也 BAD_TAG）。
- **JO_BIND_METHOD 不查类表**：静态解析目标由 emitter 决定；opcode 只把给定 fn+receiver
  包成 OBJ_METHOD（c12 静态解析语义）。receiver 只要求非 `JV_NULL`；VM 不校验其类型/类。
- **lambda 不可变参/默认参数**（契约 D-02）：闭包调用分支按 `argc == fn->arity` 检查；
  `variadic` bytecode fn 不应被 MAKE_CLOSURE 绑定（契约无此形态；未额外拒绝）。
- `JO_CALLABLE_ARITY` 只计“声明参数个数”（capture 槽不算；bound method 不计 receiver）；
  其结果用 `j_bigint_from_i64` 构造，arity > INT64_MAX 视为 BAD_TAG（不可达防御）。
- `JO_IS_CALLABLE` 对 `V.tag == JV_BYTECODE_FN` 仅按 tag 判定（契约文字）；非法 NULL
  bytecode handle 返回 true 但调用会 BAD_TAG。`JO_CALLABLE_ARITY` 对非法 handle 做
  `vm_handle_ok`/kind 检查后返回 BAD_TAG，不解引用坏指针。
- 异常表/栈展开/任务快照完全复用既有 VM 机制：闭包帧是普通 bytecode 帧，无需新字段；
  已测异常从闭包帧到调用方 handler、未捕获路径、递归 self-cell 在 stress 下存活。
- 未改 `compiler/fixtures/closures_t3_*`；t4 的 fixtures 级证据由 t3 的 127 条对拍 +
  `docs/probes/closures` 的 195 条 compare_native 覆盖，加上本任务 5 个 C ctest 与
  `test_jbc_tool` 新组。
