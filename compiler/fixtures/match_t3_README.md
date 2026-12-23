# t3 实现报告：match / case emitter 与 runtime-native 支持（批次 4）

任务：t3（match-emitter-dev）。范围：`compiler/src/**`（emitter + 一处 Sema 流收窄补齐）、
`compiler/fixtures/**`（新增 `match_t3_*` fixtures / 测试 / 本报告）、`runtime-native/**`。
**未修改** `runtime/**`（Rust oracle）、`docs/**`、`scripts/**`、`build/selfhost/**`。
契约：`docs/JADEER_MATCH_CASE_CONTRACT.md`（v1 冻结，§6、§8、§9 B3、§10.3）。

## 1. 结论

- `HirMatchStmt` 已完整发射（t2 之前被 `emit_stmt` 静默跳过）：
  subject 一次求值 → 每臂「纯测试 → 绑定提交 → guard → 臂体 → JUMP end」→ 下一臂 / end；
  无匹配自然落到 end（no-op）；嵌套/循环/return/raise/finally 走既有控制流与异常表。
- 新增唯一 opcode **`JO_IS_TAG = 0x49`**（append-only）：`runtime-native` 的头文件 / VM 校验+执行 /
  `bc_format` 校验 / `jbc_tool` 名称表+dump 注解 / ctest 全部就位；`.jbc` 版本、头、池记录格式不变。
- 为满足 D-08 放宽与 match 探针，对**既有**能力做了 append-only 语义扩展（不新增 opcode/记录）：
  - `JO_IS_KIND` 对 `OBJ_THROWABLE` 值按其异常类链匹配，**仅限异常类头**（用户异常类模式
    `case MyError():`）；`JV_NULL` 通配与普通类头对 throwable 仍为 false（保持旧 ctest 锚点）；
  - `HOST_BUILTIN print.render` 支持 `Throwable`（`Class: message` / `Class`）与普通实例（`<ClassName>`）；
  - emitter 的 `print` 静态门禁增加 `any` 与异常类类型（走 `print.render` 动态渲染）；
    **普通类/接口**的静态 `print` 仍保持既有 emit 门禁拒绝（旧负例 `neg_container_print.jde` 依赖它）；
  - Sema `narrow_condition` 补齐 `x is T` 的真分支流收窄（契约 §3.3.8）：guard 收窄后 `n.x` 降为 `HirFieldExpr`。
- 门禁（t3 自测，2026-12-23）：match 探针 **255/255**、`reject_ok` **2/2**；t2 fixtures（`--strict-emit`）
  **76/76**；新增 t3 fixtures **12/12**（含 `--oracle` 交叉核对）；旧回归 `gen_t3_legacy_regression.py`
  **124/124**；旧批次 native 对拍 `call_syntax 263/263`、`generics_abstract 255/255`、`exceptions 199/199`；
  native ctest **22/22**；Rust oracle `check compiler/src` exit 0。
- 单 stage 候选（旧种子 → 当前 `compiler/src`）：`C:\temp\mc-t3-candidate.jbc`，**1,202,079 B**，
  SHA-256 `21E408BE5FDC49C9CF7ABF1DB5DA387DDD5F384C200D66C008B19A04860DF5BE`，`validate` exit 0。
  （size/hash 在最后一次 emitter 改动后重测；见 §6。）
- 旧非 match 正例 `.jbc` 字节逐字节不变（§7）；`compiler/src` 未被旧种子以外的东西改写，仍 bootstrap-safe。

## 2. 改动文件清单（in-scope）

| 文件 | 改动摘要 |
|---|---|
| `compiler/src/bytecode/emitter.jde` | 新增 `emit_match` / `emit_pattern_test` / `emit_pattern_bind` / `emit_seq_test` / `emit_seq_bind` / `emit_array_bind` / `pattern_int_value`；`emit_stmt` 接入 `HirMatchStmt`；`print_type_supported` 增加 `any` 与异常类（走 `print.render`；普通类/接口仍拒绝）。 |
| `compiler/src/sema/sema.jde` | `narrow_condition` 新增 `IsExpr` 分支：`x is T` 真分支把简单名字局部/参数流收窄为 `T`（`resolve_type` 期间抑制重复诊断）。 |
| `runtime-native/include/jadeer_rt.h` | `JOp` 追加 `JO_IS_TAG = 0x49`（`JO_TUPLE_FROM_ARRAY = 0x48` 后）。 |
| `runtime-native/src/vm.c` | 校验 switch：`JO_IS_TAG` 操作数必须 ≤ 2；执行分支：`[v] → [bool]`，`0=Array/1=Tuple/2=Dictionary`，任意 tag 都不报错；`JO_IS_KIND` 增补 `OBJ_THROWABLE` 分支（仅当类头是内置异常类或其后代时 `j_throwable_matches`；`JV_NULL`/普通类头保持 false）；新增 `vm_class_is_exception_class`；注释更新（已定义范围到 0x49）。 |
| `runtime-native/src/bc_format.c` | 镜像结构校验：`0x49` 合法当且仅当 operand ≤ 2。 |
| `runtime-native/src/host_builtins.c` | `host_render_value` 的 `JV_OBJECT` 分支：`OBJ_THROWABLE` → `Class: message` / `Class`；`OBJ_OBJECT` → `<ClassName>`（其余 kind 仍返回 0 → `JR_ERR_BAD_TAG`）。emitter 的门禁仍只对异常类/`any`/擦除类型走 `print.render`。 |
| `runtime-native/tools/jbc_tool.c` | opcode 名称表 `k_opcode_names[0x4A]` 追加 `"JO_IS_TAG"`；`emit_mnemonic` 上界 `0x49`；`JO_IS_TAG` 注解 `; tag=Array/Tuple/Dictionary`（非法操作数显示 `?N`）。 |
| `runtime-native/CMakeLists.txt` | 新增可执行/测试 `test_is_tag`（第 22 个 ctest）。 |
| `runtime-native/tests/test_is_tag.c` | 新增：值/append-only 静态断言；选择子 0/1/2 合法、3 与 0xFFFFFF 非法；上一条 opcode 与 0x4A 保留检查；栈下溢运行期报错；所有 tag 值（null/bool/float/bigint/string/array/tuple/dict/set/object/throwable/function）三选择子真假；GC stress；`print.render` Throwable（有/无 message）与 `<Obj>`、类句柄仍 BAD_TAG；`JO_IS_KIND` throwable 类链（异常类头 true；普通类头与 `JV_NULL` 通配 false）；v2 镜像 save/load roundtrip。 |
| `runtime-native/tests/independent/test_rnd_exec.c`、`test_rne_task.c`、`test_rnf_error.c`、`test_rnia_error.c`、`test_rnib_validate.c`、`test_vm0_value.c`；`runtime-native/tests/test_bytecode_format.c`、`test_exceptions.c`、`test_exceptions_v1.c`、`test_suspend.c`、`test_vm.c`、`test_vm_language.c`、`test_tuple_from_array.c` | 把「保留/非法 opcode」负样本从 `0x49` 迁移到 `0x4A`（0x49 现在合法），并同步相关注释。只改测试常量与注释。 |
| `compiler/fixtures/match_t3_runtime_literals.jde` | 新增正例（字面量 / tag 严格 / OR 绑定 / as）。 |
| `compiler/fixtures/match_t3_runtime_semantics.jde` | 新增正例（subject 一次、顺序、guard 求值时机、嵌套、循环、返回、异常）。 |
| `compiler/fixtures/match_t3_runtime_containers.jde` | 新增正例（数组/Tuple/字典、rest 新容器、any 主体）。 |
| `compiler/fixtures/match_t3_runtime_classes.jde` | 新增正例（类字段、继承、abstract、接口、any/nullable、as）。 |
| `compiler/fixtures/match_t3_runtime_enums.jde` | 新增正例（枚举成员、OR、nullable、any）。 |
| `compiler/fixtures/match_t3_runtime_generics.jde` | 新增正例（泛型类/函数、无界 T 擦除 capture + 动态 print、有界 T 类模式）。 |
| `compiler/fixtures/match_t3_runtime_exceptions.jde` | 新增正例（用户异常类模式、match 在 try/except/finally、臂体/guard 抛异常、`print(e)`）。 |
| `compiler/fixtures/match_t3_runtime_gc.jde` | 新增正例（300 轮 rest 数组/字典分配，自然触发 GC）。 |
| `compiler/fixtures/match_t3_project_runtime/{main,lib}.jde` | 新增项目正例（跨模块 enum/class/interface/异常 pattern 的 link + 运行期）。 |
| `compiler/fixtures/match_t3_neg_nonexhaustive_guard.jde` | 新增负例：guard 不计穷尽 → `MatchNotExhaustive`，不写镜像。 |
| `compiler/fixtures/match_t3_neg_wrong_enum.jde` | 新增负例：错枚举 → `PatternTypeMismatch`，不写镜像。 |
| `compiler/fixtures/match_t3_neg_assign_binding.jde` | 新增负例：D-05 绑定赋值 → `AssignToConst`，不写镜像。 |
| `compiler/fixtures/match_t3_run_tests.py` | 新增 t3 自测脚本（run/stdout、build、validate、info、dump JO_IS_TAG、负数 build 拒绝且不写镜像；`--oracle` 交叉核对）。 |
| `compiler/fixtures/match_t3_README.md` | 本报告。 |

未改 `compiler/src/hir/**`、`compiler/src/ast/**`、`compiler/src/parser/**`、`compiler/src/hir/link.jde`
（t2 已就绪的接口直接消费）；未改 `docs/**`、`scripts/**`、`build/**`、`runtime/**`。

## 3. Emitter 方案（`compiler/src/bytecode/emitter.jde`）

### 3.1 `emit_match` 结构（契约 §6.2 伪码的直接实现）

```
subj_tmp = alloc_temp_local()
emit_expr(subject); STORE_LOCAL subj_tmp
for arm in arms:
    next_jumps = []
    emit_pattern_test(arm.pattern, subj_tmp, next_jumps)   # 纯测试，失败跳 next
    emit_pattern_bind(arm.pattern, subj_tmp)               # 整树成功后才提交
    if arm.guard: emit_expr(guard); next_jumps += JUMP_IF_FALSE
    emit_block(arm.body)
    end_jumps += JUMP end
    patch(next_jumps -> len(code))                          # next = 下一臂（末臂即 end）
patch(end_jumps -> len(code))                               # end
```

- `emit_pattern_test` 只写临时槽（`alloc_temp_local()`，帧局部槽）并做纯读取/比较/类型测试；
  不写绑定槽、不分配 rest、不调用用户代码/内建、对任何运行期类型错都只得到 false。
- `emit_pattern_bind` 只做 LOAD/SET_FIELD/GET 字段/GET 元素/NEW_ARRAY/ARRAY_PUSH/NEW_DICT/DICT_PUT
  等不会「失败跳转」的动作；`Or` 在 bind 阶段用同一纯测试重测选**首个**命中分支；
  `As` 先绑内层再写 as 槽；数组/映射/类字段按 HIR 源序。
- subject 在**任何**测试/guard 之前恰求值一次并存入 `subj_tmp`，之后只读该槽。
- arm body 正常结束 `JUMP end`；`return`/`raise`/`break`/`continue` 走既有发射路径
  （match 不压 `loop_stack`，也不入 `finally_frames`）；guard 为假 → `next`。
- 无匹配：末臂的 `next` 与 `end` 同一位置，正常落到 match 之后（no-op，不抛异常）。
- 所有 `next`/`end` 目标都 ≤ `len(code)` 且后面至少还有函数末尾的 `JO_RET`，满足 V5（target < code_len）。
- 所有路径操作数栈净空：每个比较/类型测试/`JO_IS_TAG` 结果都被 `JUMP_IF_FALSE/TRUE` 弹出；
  `Or` 的成功跳转与动态 any 的汇合点亦是基线栈深。

### 3.2 测试阶段 opcode 映射（模式 → 发射）

> 记号：`LOAD v = JO_LOAD_LOCAL v_slot`；`FAIL` = 把该跳转加入 arm 的 fail 集合；
> `LIT(k)` = `load_const_ref`（BigInt/float/String）或 `LOAD_TRUE/FALSE`。

| 模式（HIR） | 测试发射 |
|---|---|
| wildcard / binding | 无（恒真） |
| literal int | `LOAD v; emit_int_value(pattern_int_value(lit)); JO_EQ; JUMP_IF_FALSE FAIL`（`int_radix`/`int_digits` 与 `parse_int_literal` 同口径，支持 0x/0o/0b/下划线/大整数） |
| literal float | `LOAD v; LOAD_CONST(add_float_value(lit.float_value)); JO_EQ; JUMP_IF_FALSE FAIL` |
| literal String | `LOAD v; LOAD_CONST(intern_string(lit.string_value)); JO_EQ; JUMP_IF_FALSE FAIL` |
| literal bool | `LOAD v; LOAD_TRUE/FALSE; JO_EQ; JUMP_IF_FALSE FAIL` |
| null | `LOAD v; LOAD_NULL; JO_EQ; JUMP_IF_FALSE FAIL` |
| enum `E.M` | 校验 `enum_index`/`member_index`；`flat = enum_member_offsets[ei] + mi`；`LOAD v; LOAD_CONST(enum_member_refs[flat]); JO_EQ; JUMP_IF_FALSE FAIL`（单例常量身份相等；别名枚举由 D-04 静态拒绝） |
| as `p as n` | 只测试 `inner`（绑定在 bind 阶段） |
| OR `p1 \| p2 ...` | 逐个分支测试；非末分支失败跳下一分支起点，成功 `JUMP` 到 OR 之后；末分支失败入 FAIL |
| array（静态 `Array[...]`） | 无 kind 测试；`LOAD v; JO_LEN; LOAD n; JO_EQ; JUMP_IF_FALSE FAIL`（无 rest）或 `JO_CMP_LT; JUMP_IF_TRUE FAIL`（有 rest，判 `len < n`）；逐元素 `LOAD v; LOAD i; JO_ARRAY_GET; STORE tmp; test(elem,tmp)` |
| array（静态 `Tuple[...]`） | 长度等长；逐元素 `JO_TUPLE_GET`（rest 静态被拒，不发射） |
| array（`type_name == "any"`，无 rest） | 先 `LOAD v; JO_IS_TAG 0; JUMP_IF_FALSE -> tuple_try`，跑 Array 规则（其全部失败跳转汇到 tuple_try）；Array 成功 `JUMP ok`；`tuple_try:` `LOAD v; JO_IS_TAG 1; JUMP_IF_FALSE FAIL`，跑 Tuple 规则；`ok:` 汇合 |
| array（`any`，有 rest） | 只接受 Array：`LOAD v; JO_IS_TAG 0; JUMP_IF_FALSE FAIL` + Array 规则 |
| map（静态 `Dictionary[...]`） | 无 kind 测试；每 entry：`LOAD v; LOAD key; JO_DICT_CONTAINS; JUMP_IF_FALSE FAIL`；`LOAD v; LOAD key; JO_DICT_GET; STORE tmp; test(value,tmp)` |
| map（`any`/其它） | 先 `LOAD v; JO_IS_TAG 2; JUMP_IF_FALSE FAIL`，再同上 |
| class `C(f=p,...)` | `var cidx=const_index_of(class_refs[class_index]); LOAD v; JO_IS_KIND cidx; JUMP_IF_FALSE FAIL`；每字段 `LOAD v; JO_GET_FIELD slot; STORE tmp; test(field,tmp)` |
| interface `I()` | 同 class（`class_refs` 中是接口记录；`JO_IS_KIND` 内部走 `j_class_implements`） |

- **未用** `JO_VALUE_EQ`、`JO_HAS_TRAIT`；字面量一律 `JO_EQ`（tag 严格：`j_value_equal`；
  `any` 上的 `1`/`1.0`/`true`/`"1"` 互不匹配，见 literals fixture + `pat06`）。
- `JO_IS_KIND` 的操作数是**常量下标**（`const_index_of(cref)`），被测试值在栈顶；
  与 `emit_is` 同形（实现中曾误写成「压类常量」并在首轮探针发现/修正，最终 255/255）。

### 3.3 绑定提交阶段（`emit_pattern_bind`）

| 模式 | 提交发射 |
|---|---|
| binding | `LOAD v; STORE_LOCAL local_index` |
| as | 先 `bind(inner)`；再 `LOAD v; STORE_LOCAL local_index` |
| OR | 每个分支：`test(branch, bfails); bind(branch); JUMP done; patch(bfails -> 下一分支)`；全部失败落到 done（运行时不可达） |
| array elems | 逐元素 `LOAD v; LOAD i; JO_ARRAY_GET/JO_TUPLE_GET; STORE tmp; bind(elem,tmp)`；any 无 rest 时按 `JO_IS_TAG 0` 选取 Array/Tuple 绑定路径（有 rest 时必为 Array） |
| array rest | `NEW_ARRAY; STORE rest_tmp`；`LOAD n; STORE idx_tmp`；循环 `idx < len(v)`（`JO_LEN; JO_CMP_LT; JUMP_IF_FALSE done`）体：`LOAD rest_tmp; LOAD v; LOAD idx_tmp; JO_ARRAY_GET; JO_ARRAY_PUSH`；`idx = idx + 1`（`JO_ADD`）；`JUMP loop`；`done: LOAD rest_tmp; STORE rest_local`。新数组是**拷贝**（`rest[0]=99` 不改 subject，containers fixture） |
| map entries | 逐 entry（有 value 子模式时）：`LOAD v; LOAD key; JO_DICT_GET; STORE tmp; bind(value,tmp)` |
| map rest | `LOAD v; JO_DICT_KEYS; STORE keys_tmp`（源字典顺序）；`NEW_DICT; STORE rd_tmp`；`idx=0`；循环每个 key：`key = keys[idx]`；对每个 listed key `LOAD key; LOAD keyconst; JO_EQ; JUMP_IF_TRUE skip`；否则 `LOAD rd_tmp; LOAD key; LOAD v; LOAD key; JO_DICT_GET; JO_DICT_PUT`；`skip:`；`idx=idx+1`；`done: LOAD rd_tmp; STORE rest_local`。列出的键（含无子模式的）都跳过；源顺序保持 |
| class fields | 逐字段（有子模式时）：`LOAD v; JO_GET_FIELD slot; STORE tmp; bind(field,tmp)` |
| interface | 无绑定 |

- 失败的臂：测试阶段不写任何绑定槽、不分配 rest；进入 bind 的臂一定整树测试成功。
  guard 为假时已写入的绑定留在该臂自己的槽中（槽按 arm 独立、后续臂不读），无可观察影响；
  rest 只在 bind 阶段构造，失败臂不会触发 rest 分配。
- 子值临时槽与 rest 容器/索引临时槽都经 `alloc_temp_local()`（全局递增、不复用）；
  `emit_function` 的 `local_count = len(fn.locals) + temp_count` 覆盖它们 → 全是帧局部 GC 根。
  rest 容器在循环前 `STORE_LOCAL`，故后续分配触发 GC 时仍可达；匹配过程不把任何 `JValue`
  存到帧/操作数栈之外（没有 C 侧缓冲）。
- rest 构造使用既有容器 opcode 与既有资源上限机制（本批没有资源上限 oracle 探针；
  未命中臂不分配 rest 由上面的两阶段保证）。

### 3.4 控制流 / 嵌套 / 异常 / 验证

- **join**：所有臂正常结束 `JUMP end`；end 处栈深与 match 之前一致；match 无值（语句）。
- **嵌套**：臂体 `emit_block` 递归；内层 `end` 只覆盖内层；临时槽序号全局唯一递增。
- **循环**：match 不建立 `LoopContext`；臂体内 `break/continue` 走 `emit_loop_jump` 到最近循环
  （semantics fixture 的 `while` + break/continue 验证；probe sem50/sem51 通过）。
- **异常**：match 不 push handler；`emit_try` 的 handler 区间由 `try_start/try_end = len(code)`
  自然覆盖整段 match（含 subject/guard/body）。guard/body 抛出的异常由外层 try 捕获；
  `finally` 照常（semantics / exceptions fixtures + ix19/ix20 通过）。
- **return**：臂体内 `JO_RET` / finally 的 `JO_CLEAR_PENDING` 由既有 `emit_stmt` 发射，无特殊处理。
- **V5 验证**：所有跳转目标 < 该函数 `code_len`（函数末尾恒有 `JO_RET`）；`bc_format` 结构校验通过。

### 3.5 print 门禁的扩展（D-08 放宽）

- `print_type_supported` 现在额外接受：`any`（→ `print.render` 按运行期值渲染）；
  `program.classes` 中 `is_exception_class` 为真的 UserException 类名（以及 19 个内置异常名）。
  `emit_print_arg_string` 原本对 `print_type_supported(tn)` 为真的类型走
  `LOAD print.render; expr; CALL 1`，所以无需改其结构。
- **不**放行普通类 / abstract / interface 的静态 `print`：旧负例 `neg_container_print.jde`
  （`print(E.A)` / `print(C.new())` 期望 EmitError、不写 `.jbc`）依赖这门禁；实测放宽后
  `gen_t3_legacy_regression.py` 的 `neg_container_print.jde` 诊断 JSON 变化 → 已回退。
  运行时 `print.render` 对实例的 `<ClassName>` 支持因此只经 `any`/擦除类型路径可见。
- 旧类型的既有发射分支（String/int/bool/null 与 `?` 形式、`erased_type_param`）**未动**：
  旧程序不产生新常量/指令，`.jbc` 字节保持（§7 legacy 回归实测）。
- 效果：`except Exception as e: print(e)`、`case v if ...: print(v.message/e)`、
  从 `any` 捕获的 `print(x)` 等与 oracle 一致（§4.3 的 native 渲染扩展配合）。

## 4. runtime-native 实现

### 4.1 `JO_IS_TAG = 0x49`（契约 §6.4）

| 位置 | 实现 |
|---|---|
| `include/jadeer_rt.h` | `JO_TUPLE_FROM_ARRAY = 0x48,` 后追加 `JO_IS_TAG = 0x49`（`JOp` 枚举值）。 |
| `src/vm.c` 校验 switch | `case JO_IS_TAG: bad = (arg > 2); break;`（0/1/2 合法，其余 `JR_ERR_BAD_ENCODING`）。default 注释更新为 0x00..0x49 已定义。 |
| `src/vm.c` 执行 | `case JO_IS_TAG:` 不足一操作数 → `JR_ERR_VM_STACK_OVERFLOW`；取栈顶 `v`，`arg==0→JV_ARRAY / 1→JV_TUPLE / 2→JV_DICT`；`v.tag == target` 写回 `JV_BOOL`；其它 operand → `JR_ERR_BAD_ENCODING`（预校验已拦）；**不分配、不 GC、不抛语言异常**，任何值 tag 都只得到 false（Set/对象/throwable/大整数/浮点/字符串/null 等）。 |
| `src/bc_format.c` | `case 0x49: bad = (arg > 2); break;`（镜像加载的等价结构校验）。 |
| `tools/jbc_tool.c` | 名称表长度 0x49→0x4A，`"JO_TUPLE_FROM_ARRAY"` 后追加 `"JO_IS_TAG"`；`emit_mnemonic` 上界改 0x49；`emit_instruction_annotation` 为 0x49 输出 ` ; tag=Array` / `tag=Tuple` / `tag=Dictionary`（非法操作数 `?N`）。dump 例：`547: JO_IS_TAG 0 ; tag=Array`。`info` 不变（opcode 不计入 info 计数）；`validate` 接受新镜像。 |
| ctest | 新 `test_is_tag`（见 §2）；旧 21 个 ctest 全部保持通过 → 22/22。 |

- 未新增其它 opcode / 记录 / 常量种类；`.jbc` 版本、头、池记录格式不变。
- 旧 `.jbc`（不含 0x49）在新工具链下 validate 0、dump 输出与基线一致（`test_jbc_tool` 的 golden 断言通过）；
  含 0x49 的镜像在旧加载器按未知 opcode 拒绝（契约允许）。

### 4.2 `JO_IS_KIND` 对 Throwable 的扩展（D-08 放宽；不改 opcode 编码/旧对象路径）

`runtime-native/src/vm.c` 的 `JO_IS_KIND` 在原有 `OBJ_OBJECT` 路径之后增加
`OBJ_THROWABLE` 分支：仅当 `c != JV_NULL` 且 `vm_class_is_exception_class(c)`（c 的类名在
19 个内置异常名中，或沿 base 链命中其中之一）时调用 `j_throwable_matches(s, v, c)`；
throwable 的 class 沿 base 链按 `j_class_is_kind` 匹配。**`c == JV_NULL` 的通配与普通类头
对 throwable 仍为 false**——这保持旧的冻结锚点（`test_vm_language.c` 的
`test_static_kind_trait_interfaces`：`is_any`（JV_NULL 通配）/ `is_gb`（普通类）对 throwable
期望 false）。原因：异常值是带独立 `OBJ_THROWABLE`
头的 `JV_OBJECT` 句柄；不扩展时 `case MyError():` 对 `except MyError as e` 的 `e` 恒为 false
（首轮 255 探针中 ix16/ix17/cm07 暴露）。契约 §6.1 要求类模式复用 `JO_IS_KIND`，这是其语义补全：
普通对象/非对象/null 路径不变，throwable 之外的任何 tag 仍 false。用户异常类记录的 base 链
最终指向内置异常类记录（无继承的用户异常类 base 即内置 `Exception` 等），故可按类名识别
而不改 class record 格式、不加标志位（旧 `.jbc` 字节不变）。

### 4.3 `print.render` 的 append-only 扩展

`runtime-native/src/host_builtins.c` 的 `host_render_value` `case JV_OBJECT`：
- `OBJ_THROWABLE`：`<class name>` +（message 非 null 时 `": "` + message）→ 与 oracle 的
  `print(e)` 完全一致（`Exception: boom` / 空消息只有 `ValueError` / 用户异常类记录名用
  `emit_class_record` 的 `simple_class_name`，项目模式也是源码简单名 `LibError`）。
- `OBJ_OBJECT`：`<` + class name + `>`（oracle `print(P.new())` → `<P>`；可通过 `any`/擦除类型
  的 `print` 到达，普通类静态 print 仍被 emitter 门禁拒绝，见 §3.5）。
- 其它 `JV_OBJECT` kind（class 记录、模块等）仍返回 0 → `JR_ERR_BAD_TAG`（原行为）。
- 旧支持值（null/bool/float/bigint/string/array/tuple/dict/set）渲染逐字节不变（ctest `test_host_builtins` 通过）。
- 该扩展同时让 `erased_type_param` 的既有泛型动态 print 能渲染对象/异常（oracle 一致）；
  对 `any` 中枚举值渲染为 `<EnumName>`（oracle 为 `Enum.Member`）仍是限制，见 §8。

### 4.4 Sema 的 `is T` 流收窄（契约 §3.3.8）

`narrow_condition` 原来只处理 `not`、`and/or`、`==/!= null`，没有 `IsExpr` 分支；因此
`case n if n is P:` 的臂体内 `n` 仍按声明类型 `any` 降级为 `HirMemberExpr`，旧 emitter 报
`member expression not supported in minimal emitter`（ix02、t2 `match_t2_bind_guard_pos.jde`）。
t3 在 `narrow_condition` 中新增 `cond is IsExpr` 分支：仅当 `truth==true` 且非 negated、非 trait、
源是简单 `NameExpr`（局部/参数，已赋值）时，把 `resolve_type(ise.ty)` 的结果
（在临时 `suppress_diag=true` 下解析，避免对已诊断的坏目标重复报错）写入流收窄；
目标为 Error/Unknown/TypeParam/nullable 时放弃。这样：
- HIR lowering 的 `ne.read_type` 得到 `P` → `HirLocalExpr.type_name = "P"` → `HirFieldExpr`（slot 正确）→ emitter 正常发射；
- `n != null` 等既有 null 收窄路径未变；helper 调用不收窄（ix04/ix05 仍按原判）；
- 旧 fixtures 无 `if ... is ...` 收窄用法，legacy 回归 124/124 不受影响；oracle 探针 255/255。

### 4.5 保留 opcode 负样本迁移

`0x49` 现在合法，原有 13 个测试文件把「首个未定义 opcode」样本写成 `0x49`；统一改为 `0x4A`
（`0x4A000000u` / `(JOp)0x4A`），并同步注释。`test_tuple_from_array.c` 的线镜像 patch 字节
`0x49` 也改为 `0x4A`。`test_vm_language.c` 的「已定义集合 0x00..0x49，0x4A.. 保留」注释已同步。
仅测试文件；无生产语义变化。

## 5. 新增 fixtures / 测试脚本

`compiler/fixtures/match_t3_*`（全部 LF/UTF-8）：

正例（单文件 9）：
- `match_t3_runtime_literals.jde`：int（十进制/0x/0b/下划线）、float、String、bool、null（nullable）、
  `any` 上 tag 严格（1 vs 1.0 vs true vs "1" vs null）、重复字面量臂只首命中、wildcard/capture、
  OR 绑定只在命中分支生效、`as`、嵌套字面量。
- `match_t3_runtime_semantics.jde`：subject 一次求值（全局调用计数）、首命中、guard 仅在模式命中后
  求值（未命中臂的 guard 不调用）、guard 假续臂、guard 绑定可见、嵌套 match、while 中 break/continue、
  绑定遮蔽/恢复、guard 抛异常 → finally → 外层 except、`print(e)`。
- `match_t3_runtime_containers.jde`：数组精确/rest 新数组拷贝（改 rest 不改 subject）、空数组、
  固定 Tuple、字典子集/额外键/`**rest` 新字典（改 rest 不改原字典、保持源顺序）、emplace 的 `{}`、
  `any` 主体 Array/Tuple/Dictionary/非容器、嵌套数组/字典。
- `match_t3_runtime_classes.jde`：类字段、继承槽、abstract 头、子类父类测试、any/nullable 主体、
  接口 `I()`、实现类模式、接口 subject 上的实现类模式、`as` 绑定字段访问、不匹配不抛异常。
- `match_t3_runtime_enums.jde`：成员/OR/`as`、nullable enum + null、any 主体枚举。
- `match_t3_runtime_generics.jde`：泛型类 `T?` 字段、泛型方法内的 match、无界 T（擦除 any）capture+
  动态 print、有界 T 上界类模式。
- `match_t3_runtime_exceptions.jde`：内置/用户异常 `print(e)`（有消息/空消息/基类捕获子类）、
  用户异常类模式、guard 读 `e.message`、match 在 try/except/finally、臂体与 guard 抛异常、
  嵌套 try 在 except 内并打印内外异常。
- `match_t3_runtime_gc.jde`：300 轮 rest 数组（39 元素拷贝）与 rest 字典分配，自然触发 GC，
  验证 subject/绑定/rest 临时槽的根正确。
- `match_t3_project_runtime/{main.jde,lib.jde}`（项目模式）：导入 enum/class/interface/用户异常，
  `lib.Kind.B` 模式路径、跨模块 subclass/interface/exception 模式、guard 调用导入函数、
  nullable enum 穷尽；build/validate/run 输出与 oracle 一致。

负例（3，`check --json` code 断言 + build 非 0 且**不写镜像**）：
- `match_t3_neg_nonexhaustive_guard.jde` → `MatchNotExhaustive`
- `match_t3_neg_wrong_enum.jde` → `PatternTypeMismatch`
- `match_t3_neg_assign_binding.jde` → `AssignToConst`（D-05）
（t2 已有的 62 个 `match_t2_neg_*` 负例继续由 `match_t2_run_tests.py` 覆盖 L1/L2/L3。）

所有正例期望 stdout 都是从 Rust oracle 实测得到（`jadeer.exe run`），并写入脚本；
`--oracle <oracle.exe>` 时脚本会重新在临时目录跑 oracle 并三方比对（native stdout / oracle stdout / 期望）。

## 6. 命令与证据（本机实测，2026-12-23）

```powershell
# (1) 构建 native 目标（VS 2022 vcvars64 环境；cmake 不在默认 PATH 时调用 VS 自带 cmake）
cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc
# exit 0
cmake --build runtime-native\out\build\x64-Debug --target test_is_tag
# exit 0

# (2) Rust oracle 检查当前 compiler/src（必须）
runtime\target\release\jadeer.exe check compiler\src
# exit 0（无输出）

# (3) 契约 Verify：native 编译旧 fixture
$env:JADEER_STAGE1 = 'C:\temp\mc-t3-candidate.jbc'   # 或让 CLI 用默认 stage1
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde `
  -o C:\temp\jadeer_match_emitter_smoke.jbc
# exit 0；jadeer: built C:\temp\jadeer_match_emitter_smoke.jbc；validate exit 0

# (4) 单 stage 候选（旧种子 build/selfhost/stage1.jbc，1,101,498 B / CC5973CF…BB1941）
$env:JADEER_STAGE1 = (Resolve-Path 'build\selfhost\stage1.jbc').Path
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
  -o C:\temp\mc-t3-candidate.jbc --diagnostics-json C:\temp\mc-t3-candidate.json
# exit 0（约 200+ s）；built C:\temp\mc-t3-candidate.jbc
#   1,202,079 B；SHA-256 21E408BE5FDC49C9CF7ABF1DB5DA387DDD5F384C200D66C008B19A04860DF5BE
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\mc-t3-candidate.jbc
# valid C:\temp\mc-t3-candidate.jbc（exit 0）

# (5) oracle 探针（候选 = C:\temp\mc-t3-candidate.jbc）
python docs\probes\match_case\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --stage1 C:\temp\mc-t3-candidate.jbc
# native compare: 255 selected, 255 passed, 0 failed (match)
python docs\probes\match_case\compare_native.py --native ... --stage1 ... --native-class reject_ok
# native compare: 2 selected, 2 passed, 0 failed (reject_ok)
# （255 已含 L1 63 / L2 17 / L3 33 / legacy_smoke 4 / cross_module 17 / syntax 60 / patterns 88 / semantics 59 / interactions 31）

# (6) t2 前端 fixtures（严格 emit）
python compiler\fixtures\match_t2_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --stage1 C:\temp\mc-t3-candidate.jbc --strict-emit
# match t2 fixtures: 76 selected, 76 passed, 0 failed

# (7) 新增 t3 运行期 fixtures（+ oracle 交叉核对）
python compiler\fixtures\match_t3_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --stage1 C:\temp\mc-t3-candidate.jbc --oracle runtime\target\release\jadeer.exe --verbose
# match t3 fixtures: 12 selected, 12 passed, 0 failed
# 每个正例还跑：build → jadeer-jbc validate exit 0 → info exit 0；containers 的 dump 含 JO_IS_TAG

# (8) 旧行为回归（旧种子 vs 候选；逐字节 .jbc / 诊断 JSON / run 输出）
python compiler\fixtures\gen_t3_legacy_regression.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --old-seed build\selfhost\stage1.jbc --candidate C:\temp\mc-t3-candidate.jbc `
  --jbc runtime-native\out\build\x64-Debug\jadeer-jbc.exe
# legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed

# (9) 旧批次 native 对拍
python docs\probes\call_syntax\compare_native.py --native ... --stage1 ...
# native compare: 263 selected, 263 passed, 0 failed
python docs\probes\generics_abstract\compare_native.py --native ... --stage1 ...
# native compare: 255 selected, 255 passed, 0 failed
python docs\probes\exceptions\compare_native.py --native ... --stage1 ...
# 199 cases, 199 passed, 0 failed

# (10) native ctest（Debug）
ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure
# 22/22 passed（21 旧 + test_is_tag）；Total Test time ~27 s
```

> 提示：`test_jadeer_cli_integration` 会统计 `%TEMP%` 下 `jadeer-*` 工作目录数量，
> 请在没有并发 `jadeer` CLI/探针作业时单独运行 ctest；与探针/对拍脚本并发时该测试可能因
> 计数被别的进程扰动而偶发失败（与 t3 改动无关，单独重跑即通过）。

`jadeer-jbc dump` 新 opcode 证据（`match_t3_runtime_containers.jde` 的镜像）：
```
547: JO_IS_TAG 0 ; tag=Array
568: JO_IS_TAG 1 ; tag=Tuple
...
832: JO_IS_TAG 2 ; tag=Dictionary
```

`jadeer-jbc info` 对上述镜像 exit 0（format JADEERBC v2，pool 160 records，根 module "main"），
`validate` exit 0。旧镜像的 dump/info 输出由 `test_jbc_tool` golden 断言覆盖（通过）。

## 7. bootstrap-safe 与旧字节不变

- 旧种子 `build/selfhost/stage1.jbc`（未改动；1,101,498 B，SHA-256
  `CC5973CF448ACB748C026D882262A46647403A2BC24E8BF68F1B76E787BB1941`）成功编译当前
  `compiler/src` → 候选（§6 (4)），`validate` exit 0。
- `compiler/src/**/*.jde` 未使用 `match`/`case` 语句（被编译代码仍为旧语言子集）；t3 新增代码
  只用既有 if/elif/while/is/as/数组方法等。未运行三级固定点（t7 专属）；未覆盖 `build/selfhost/**`。
- 旧非 match 正例 `.jbc` 字节：`gen_t3_legacy_regression.py` 124/124（逐字节 `.jbc`、诊断 JSON、
  run 输出），即 t3 的 emitter/runtime 改动未改变任何旧程序的发射字节与行为。
- Rust oracle 未被修改（`runtime/**` 未触碰）；`git status` 中 runtime-native/tests 的 0x4A 迁移
  仅测试常量。

## 8. 残余限制 / 给 t4/t6 的提示

1. **动态 print 的枚举值**：`print(enumVal)`（静态枚举类型）在 native 仍被发射门禁拒绝；`any` 中的
   枚举值经 `print.render` 会打印 `<EnumName>`，而 oracle 打印 `EnumName.Member`。native 枚举表示是
   `(enum, value)` 单例对象、无成员名元数据，按契约 §6.1 不得改表示，因此本批未实现枚举成员级渲染。
   match 探针与 t3 fixtures 均未打印枚举值本身（只打印 String/数值/绑定字段）。
2. **`any`/擦除类型的动态 print 现在支持** null/bool/float/bigint/String/Array/Tuple/Dict/Set/Throwable/
   普通对象；函数/闭包/Task 等其它 tag 仍由 `print.render` 返回 `JR_ERR_BAD_TAG`（oracle 也无对拍探针）。
3. **`is T` 流收窄**只实现契约要求的「简单名字局部/参数 + 真分支」；`is not T` 的反向收窄、复合左值
   （下标/字段）不收窄（与 t2 文档的“仅直接可收窄条件”一致）。
4. **print 门禁放宽**（`any`、异常类类型）和 print.render 对 Throwable/实例的支持是 D-08
   「不承诺 → 自然支持」的 append-only 放宽：旧程序（不含这些静态类型）的 `.jbc` 字节不变（§7 实测）。
   普通类/接口的静态 `print` 门禁**未**放宽（旧负例 `neg_container_print.jde` 要求 EmitError）；
   曾尝试放宽，导致 `gen_t3_legacy_regression.py` 123/124，已回退到 124/124。
   若旧程序在 `any` 上 `print` 一个普通对象/异常，以前会 `JR_ERR_BAD_TAG`，现在会得到 oracle 风格
   的 `<Class>` / `Class: message`（旧对拍/ctest 未依赖该错误路径）。
5. **rest 资源上限**：沿用 native 既有数组/字典上限机制；本批没有资源上限 oracle 探针（契约 §6.5 同）。
6. **`JO_IS_KIND` throwable 分支**（仅异常类头）使 `e is UserError` 也自然为真（oracle 行为）；
   `as` 对异常值的转换仍由既有 `emit_as` 发射（走 `JO_IS_KIND`，因此也自然可用）。若 t6 认为这超出
   t3 范围，可单独评估，但 `case UserError():`（ix16/ix17/cm07/cross-module）必须依赖该分支才能通过
   255 探针。`JV_NULL` 通配与普通类头对 throwable 仍为 false（旧 ctest 锚点保持；见 §4.2）。
7. 未改动 `docs/**` 的偏差/erratum 记录；按契约由 t7 同步（如 D-08 放宽、`JO_IS_TAG` errata、枚举 print 限制）。
8. 未运行 `runtime\crates` 测试（Rust oracle 未改）；未运行三级固定点（t7 专属）；`generate_t3_legacy_regression.py`
   已含 `match_t2_`/`match_t3_` 前缀排除（t2 加）。

## 9. 交接

- 单 stage 候选：`C:\temp\mc-t3-candidate.jbc`（1,202,079 B / `21E408BE…60DF5BE`），`validate` 0。
- t4 应使用**自己从当前工作树 + 旧种子构建的候选**重新跑 A3/A4/A5/A7/A8、B3、C1–C3、D2–D7（不要复用本报告候选）。
- 复现 t3 自测最小集：
  - `python compiler\fixtures\match_t3_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 <cand>`
  - `python docs\probes\match_case\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 <cand>`
  - `python compiler\fixtures\gen_t3_legacy_regression.py --native ... --old-seed build\selfhost\stage1.jbc --candidate <cand> --jbc runtime-native\out\build\x64-Debug\jadeer-jbc.exe`
  - `ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure`
