# t3 实现报告：调用语法 emitter 与 runtime-native 支持

任务：t3（call-emitter-dev）。范围：`compiler/src/**`（emitter/hir lowering 支撑）、
`compiler/fixtures/**`（新增 `call_t3_*`）、`runtime-native/**`。
契约：`docs/JADEER_CALL_SYNTAX_CONTRACT.md` v1.0（冻结）。
未修改 `runtime/crates/**`、`runtime/target/**`、`docs/**`、`build/**`、`tests/**`，
未覆盖 `build/selfhost/**`（t7 才落盘）；未重跑三级固定点。

## 1. 结论

- 按契约 §9.1–§9.5、§9.9 实现：默认参数被调 prologue（哨兵 + 调用点注入）、关键字实参
  重排、`*args`/`**kwargs` 物化、`out` 单元素 Array 盒读写与按声明序写回、
  `*Array/Tuple` 与 `**Dictionary` 的专用运行期绑定代码（§9.3.1）、内置 `TypeError`
  的可捕获抛出（`JO_THROW`）。
- 新增唯一 opcode `JO_TUPLE_FROM_ARRAY = 0x48`（enum / `j_vm_validate` / VM 执行 /
  `bc_check_code` / `jadeer-jbc` 助记符 / ctest）。
- **门禁实测（候选 `C:\temp\t3-cand1.jbc`）**：
  - `compare_native.py` match：**263 selected, 263 passed, 0 failed**；
  - `compare_native.py --native-class reject_ok`：**5 selected, 5 passed, 0 failed**；
  - `legacy_smoke`：4/4；
  - `call_t2_run_tests.py --strict-emit`：23/23；
  - `gen_t3_legacy_regression.py`：**124/124**（72 旧正例 `.jbc` 逐字节相同、52 旧负例诊断 JSON 相同）；
  - native `ctest`：**21/21**（20 旧 + 新 `test_tuple_from_array`）；
  - `tests/diagnostics_json/run_tests.py --mode vm`：25/25；
  - CLI 套件 `scripts/test-jadeer-cli.ps1 ... -SkipSlow`：**ALL 844 assertions passed**；
  - 独立套件（更新 0x48 保留样例为 0x49 后重建）：independent 65/65、jbc-tool-independent 5/5、
    vm-runner-independent 5/5、host-builtins-independent 4/4；
  - `runtime\target\release\jadeer.exe check compiler\src` exit 0；
  - 开工旧种子 `build\selfhost\stage1.jbc` → 候选 `C:\temp\t3-cand1.jbc`（1,100,346 B /
    SHA-256 `2177DC06164003AE6C091358E1829F94F5457105658CCF826B1367FCB46E7423`）成功，
    `jadeer-jbc validate` exit 0；
  - 契约 Verify 的 smoke `jadeer build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_call_emitter_smoke.jbc` exit 0（4206 B，validate 0）。
- 新增 `call_t3_*` fixtures：`call_t3_run_tests.py` **11 selected, 11 passed, 0 failed
  (extra checks: 5)**（6 个正例 fixture/项目 + 3 个负例 + 旧镜像 validate + 候选 validate）。

## 2. 改动文件清单（in-scope）

| 文件 | 改动摘要 |
|---|---|
| `compiler/src/bytecode/emitter.jde` | 新增调用语法 batch 3 发射实现（约 +870 行）：`ensure_sentinel`、`ensure_exception_class_table`、`emit_typeerror_from_stack` / `emit_throw_typeerror_literal` / `emit_throw_typeerror_wrapped`、`local_is_out_param`、`emit_load_local_slot` / `emit_store_local_slot`、`emit_param_prologue`、`emit_ext_call`、`emit_ext_callee_prelude`、`emit_ext_new_prelude`、`emit_out_writebacks`、`emit_single_out_writeback`、`emit_spread_call`；`emit_call` 顶部对 `ext_args` 非空的调用分流；HirLocalExpr / HirLocalTarget 读写 / HirVarInitStmt / for 目标改用盒感知 helper（非 out 局部仍发同一条 LOAD/STORE_LOCAL）。旧路径无新指令/常量。 |
| `compiler/src/hir/lower.jde` | **t2 跟随修复（1 处）**：`*args` 形参的 `HirLocal.type_name` 改为 `Tuple[T, ...]`、`**kwargs` 改为 `Dictionary[String, T]`（与 Sema 体内视图/契约 §5.2 一致）。此前 local 类型仍是元素类型 `T`，导致 emitter 的 `len(xs)`/`print(kw)`/下标等类型驱动路径误判（`len expects an Array, ... found int`）。`fn.param_types` 仍保留元素类型 T（绑定签名不变）。只影响有新形参的函数。 |
| `runtime-native/include/jadeer_rt.h` | `JOp` 末尾追加 `JO_TUPLE_FROM_ARRAY = 0x48`（注释；旧枚举值不变）。 |
| `runtime-native/src/vm.c` | `j_vm_validate` 把 0x48 加入无操作数 opcode 组（operand 必须 0）；执行 case：弹 Array → `j_tuple_new`（空数组传 NULL,0；元素引用共享）→ 栈顶换 Tuple，`vm_sync_stack_root`；非 Array tag → `JR_ERR_BAD_TAG`。 |
| `runtime-native/src/bc_format.c` | `bc_check_code` 增加 `case 0x48: bad = (arg != 0)`。 |
| `runtime-native/tools/jbc_tool.c` | `k_opcode_names[0x49]` 追加 `"JO_TUPLE_FROM_ARRAY"`；`emit_mnemonic` 上界 0x48。dump 行 `...: JO_TUPLE_FROM_ARRAY 0`，无新增 annotation。info 未改。 |
| `runtime-native/tests/test_tuple_from_array.c`（新） | ctest 新 opcode 单测：`_Static_assert(JO_TUPLE_FROM_ARRAY == 0x48)`、operand=0 通过 / operand=1 与 0x49 校验拒绝、空/单/多/嵌套/对象引用数组 → Tuple 等值/长度/顺序、源数组不变、非 Array tag（null/bool/tuple）→ `JR_ERR_BAD_TAG`、`j_gc_set_stress` 下 10 次运行、v1 保存→加载 roundtrip 及重存字节相同、篡改镜像 operand!=0 与 opcode 0x49 时 `j_bc_load` 拒绝。 |
| `runtime-native/CMakeLists.txt` | 注册 `test_tuple_from_array` 可执行/`add_test` 与 MSVC/其它编译选项。 |
| `runtime-native/tests/test_bytecode_format.c`、`test_exceptions.c`、`test_exceptions_v1.c`、`test_suspend.c`、`test_vm.c`、`test_vm_language.c` | 这些旧测试把“下一个保留 opcode”样例写死为 0x48；合法 opcode 集扩到 0x48 后把这些负样例迁移到 0x49（仅常量/注释；断言语义不变）。 |
| `runtime-native/tests/independent/test_rnd_exec.c`、`test_rne_task.c`、`test_rnf_error.c`、`test_rnia_error.c`、`test_rnib_validate.c`、`test_vm0_value.c` | 同上，独立套件里以 0x48 作保留 opcode 的负样例迁移到 0x49。 |
| `compiler/fixtures/call_t3_*`（见 §6） | 新增 t3 运行期 fixtures、项目 fixtures、负例、`call_t3_run_tests.py`、本报告。 |

（`compiler/fixtures/gen_t3_legacy_regression.py` 的 `NEW_PREFIXES` 含 `call_t3_` 是 t2 已加的，本任务未改。）

## 3. HIR 接口字段映射（§9.6 推荐名 → t2 实际名）

t2 已按推荐名落地，无改名/errata；emitter 直接读取：

| 契约字段 | 实际字段（t2 HIR） | emitter 使用 |
|---|---|---|
| `HirExtArg.kind/name/expr/target/span` | 同名（`HirExtArg`） | kind：positional/keyword/out/sentinel/default（静态）；positional/keyword/spread/keyword_spread（spread）。out 读 `target`（已解析 HirLValue）。 |
| `HirExtSig.param_names/param_kinds/has_default/default_exprs/default_mode` | 同名（`HirExtSig`） | spread 运行期绑定：fixed_count、varargs/kwargs 槽位、名字比较链、缺省策略（caller=接口，callee=哨兵）。 |
| `HirCallExpr.ext_args/ext_slots/ext_sig/has_spread/ext_param_count/ext_returns_void` | 同名 | `ext_args` 非空即走扩展路径；`has_spread` 选静态/运行期绑定；`ext_slots` 做槽位重排；`ext_param_count` 作 CALL argc。`ext_returns_void` 不参与控制流（返回值一律 STORE/LOAD 保留，void 时为 null）。 |
| `HirFunction.default_exprs/abstract_default_positions`（另有 `param_names`、`param_kinds`、`param_count`） | 同名 | `emit_param_prologue`：声明参数 i → 局部槽 `(param_count - len(param_names)) + i`（方法 1+i；static 方法按普通函数）；有默认 → 哨兵判等后求值 default_exprs[i]；抽象缺省位 → 抛 `missing required argument '<name>'`。 |
| `HirLocal.is_out_param` | 同名 | `local_is_out_param`；所有局部 read/write helper 依此走盒 `ARRAY_GET/SET` 0。 |
| `HirIfaceMember/HirMethod.param_names/param_kinds/default_exprs` | 同名，经 t2 lower 进入 `HirExtSig` | 仅 spread 的接口 caller-side default_exprs 在绑定处求值。 |

`--hir` 输出因 lower.jde 的 varargs/kwargs 局部类型修正，新语法函数会显示 `Tuple[...]`/`Dictionary[...]`；旧程序 HIR 输出不变。

## 4. Opcode / 记录 / 参数元数据映射（t3）

| 项 | 取值/映射 |
|---|---|
| 新 opcode | `JO_TUPLE_FROM_ARRAY = 0x48`（append-only；operand 必须 0；`[array] → [tuple]`；步数随既有 dispatch 计 1；非 Array → `JR_ERR_BAD_TAG`；GC 安全同 `JO_NEW_TUPLE`）。 |
| 校验器 | `j_vm_validate`（V2 组 → arg==0）与 `bc_check_code`（`case 0x48` arg==0）接受 0x48；0x49..0xFF 仍保留。旧 opcode 语义/枚举值未动；`.jbc` 版本/header/记录布局未动，保存/加载无需改（opcode 是 u32）。 |
| jbc 工具 | 助记符表追加 → dump 显示 `JO_TUPLE_FROM_ARRAY 0`；`info` 无新字段；旧镜像 dump/info 文本不变（工具单测/独立工具套件通过）。 |
| 缺省哨兵 | 程序级共享常量池记录：tag `0x05`（ARRAY 记录）body = `u32 0`（空数组）。`ensure_sentinel()` 只在首次需要时 `pool.add(0x05, …)` 并缓存下标；所有函数/调用点 `LOAD_CONST` 同一记录；`JO_EQ (0x0F)` 身份比较（`j_value_equal` 对 Array 按身份）。用户代码通过 `JO_NEW_ARRAY`/字面量无法构造同一对象；传入实参不能伪造哨兵。旧程序无默认 → 不建记录。 |
| `out` 盒 | `JO_NEW_ARRAY 0`（operand 必须 0）→ `JO_DUP` → `JO_LOAD_NULL` → `JO_ARRAY_PUSH` ⇒ 1 元素 `[null]` 的 Array（契约“JO_NEW_ARRAY 1”指长度 1；因 V2 校验要求无操作数 opcode 的编码 operand 必须为 0，故用 NEW_ARRAY+PUSH 建盒）。被调局部槽放盒：读 `LOAD_LOCAL slot; LOAD_CONST 0; ARRAY_GET`；写 `LOAD_LOCAL slot; LOAD_CONST 0; value; ARRAY_SET`。 |
| `*args` 槽 | 静态绑定：`ext_args` 中已由 t2 物化的 `HirTupleExpr`（`JO_NEW_TUPLE n`）；spread 运行期绑定：extras Array → `JO_TUPLE_FROM_ARRAY 0` → `ARRAY_PUSH` 到 argv。 |
| `**kwargs` 槽 | 静态绑定：`HirDictExpr`（`JO_NEW_DICT 0` + `JO_DICT_PUT`，常量名，关键字出现序）；spread 运行期绑定：`JO_NEW_DICT` + 逐项 `JO_DICT_PUT`（kxnames/kxvals 插入序）。 |
| 内置 TypeError | 既有 `exception.new`（JO_CALL 2，参数：TypeError 类句柄常量、消息 String）+ `JO_THROW`。错误消息：`too many positional arguments`、`multiple values for argument '<name>'`、`duplicate keyword argument '<name>'`、`unexpected keyword argument '<name>'`、`missing required argument '<name>'`（prologue/绑定共用），动态 name 用 `JO_STR_CONCAT` 拼。 |
| 异常类记录 | `uses_exceptions=true` 的程序：沿用既有 19 条预留/填充。`uses_exceptions=false` 但新语法代码需要抛 TypeError：首次调用 `ensure_exception_class_table()` 在池尾追加 19 条内置异常类 class record（名称/父类表同 `emit_builtin_exception_records`）并立即填充；此后该程序可 `except TypeError`/未捕获走既有 uncaught。旧程序不触发。 |
| 数组/字典/Tuple | 仅用既有 `JO_LEN/ARRAY_GET/TUPLE_GET/DICT_GET/DICT_KEYS/ARRAY_PUSH/ARRAY_SET/DICT_PUT/STR_CONCAT/JO_EQ/JUMP*` 等；新增唯一 opcode 是 0x48。 |

### 4.1 静态扩展调用（`has_spread=false`、`ext_args` 非空）— `emit_ext_call`

1. 先 `emit_ext_callee_prelude`：`function` → `LOAD_CONST fn`；`method`/`iface_method` →
   receiver 求值 + `JO_LOAD_METHOD name`；`super` → receiver + `JO_LOAD_SUPER name`；
   `new` → `JO_NEW_OBJECT` + 逐层字段默认初始化（新对象留栈）。这一步在**所有实参之前**。
2. 按 `ext_args` 源码顺序求值并存入 `alloc_temp_local` 临时槽：
   - positional/keyword/default：`emit_expr(expr)` → STORE tmp；
   - sentinel：`LOAD_CONST` 共享哨兵 → STORE tmp；
   - out：先按 §6.6 只求值捕获位置子表达式（字段 object；下标 base→index；局部/全局/static 无捕获）存入临时槽，再 `NEW_ARRAY`+`DUP`+`LOAD_NULL`+`ARRAY_PUSH` 建盒并 STORE tmp（**不读**左值原值）；关键字 out 同。
3. 按参数槽 `0..ext_param_count-1` 反查 `ext_slots` 依次 `LOAD_LOCAL tmp`。
4. 调用：函数/static → `JO_CALL ext_param_count`；method/iface/super（receiver 已在栈）→ 同；
   new → `DUP` → `LOAD_METHOD "_init"` → args → `JO_CALL` → `POP`（结果=新实例）。
5. 有 out：`STORE` 返回值临时槽（void 时为 null）→ 按**形参声明槽升序**逐个写回：
   `LOAD box; LOAD_CONST 0; ARRAY_GET` → 目标（local：`STORE_LOCAL` 或若外层是 out 形参再经外层盒 `ARRAY_SET`；
   global `SET_GLOBAL`；field `LOAD captured_obj; value; SET_FIELD slot`；static `LOAD_CONST class; value; SET_STATIC slot`；
   array `LOAD base; LOAD idx; value; ARRAY_SET`；dict `LOAD base; LOAD key; value; DICT_PUT`）→ 最后 `LOAD` 返回值作表达式结果。
   写回指令位于 CALL 之后正常路径：callee 抛异常由既有 ex_table 直接分发 handler，跳过所有写回。

### 4.2 含 spread 调用 — `emit_spread_call`（§9.3.1）

先 callee 前奏（同上，栈底保留 callee/对象）→ 生成专用绑定代码（循环用 JUMP 回填）：

1. `pos = NEW_ARRAY`、`knames = NEW_ARRAY`、`kvals = NEW_ARRAY`；`filled`/`slotv` 预置
   `fixed_count` 个 false/null（emitter 期循环展开 `LOAD arr; LOAD_FALSE/LOAD_NULL; ARRAY_PUSH`）；
   `extras`/`kxnames`/`kxvals` 空数组。
2. 源码顺序求值 `ext_args`：positional → `pos.push(v)`；keyword → `kvals.push(v)`, `knames.push(name)`；
   spread → 求值一次存 `svt`；若静态类型名以 `Tuple[` 开头则 `LEN` + `TUPLE_GET` 循环，否则 `LEN` + `ARRAY_GET`
   循环，逐元素 `pos.push`；keyword_spread → 求值存 `dvt`，`DICT_KEYS(dvt)` 快照按插入序循环
   `knames.push(key); kvals.push(dvt[key])`。
3. 位置绑定循环：`p < fixed_count` → `slotv[p]=pos[p]; filled[p]=true`；否则 `extras.push(pos[p])`；
   无 varargs 时若 `len(pos) > fixed_count` → 抛 `too many positional arguments`。
4. 关键字绑定循环（按 knames 顺序）：
   - 与所有更早 knames 比较 `JO_EQ`（String 值比较）→ 重复抛 `duplicate keyword argument '<name>'`；
   - 按 `sig.param_names[0..fixed_count-1]` 顺序展开比较链：命中且 `filled[p]` → 抛 `multiple values for argument '<name>'`；
     命中未填 → `slotv[p]=val; filled[p]=true`；不命中：有 `kwargs` 槽 → 追加 `kxnames/kxvals`，否则抛 `unexpected keyword argument '<name>'`。
5. 未绑定 fixed 槽（emitter 期对每个 p 展开）：`filled[p]` 为 true 跳过；否则
   `has_default[p]`：`default_mode=="caller"`（仅接口）→ 在该处求值 `default_exprs[p]`，`default_mode=="callee"` → `LOAD_CONST` 哨兵；
   写入 `slotv[p]`；无默认 → 抛 `missing required argument '<name>'`。
   （caller 默认只在槽未绑定时求值一次，按声明序，在所有显式实参求值之后。）
6. 依声明序构造 `argv`：normal/out 槽 → `slotv[p]`；varargs 槽 → `LOAD extras; JO_TUPLE_FROM_ARRAY 0; ARRAY_PUSH`；
   kwargs 槽 → `NEW_DICT` + 按 kxnames 插入序 `DICT_PUT`，再 push。
7. `LOAD argv; JO_CALL_TUPLE 0`（new：`DUP; LOAD_METHOD "_init"; LOAD argv; JO_CALL_TUPLE 0; POP`）。
   所有 throw 前把 `cur_line` 置为调用表达式 `span.start_line`（行表可映射到调用行）；
   `instr_lines` 随 `emit_op` 同步，无需额外处理。

### 4.3 被调 prologue — `emit_param_prologue`

在 `emit_function` 的 body 语句之前（main 的全局初始化之后）发射，旧函数（`default_exprs` 与
`abstract_default_positions` 均空）**零指令零常量**：

```
for i in 0..len(param_names)-1 where default_exprs[i] != null:
    LOAD_LOCAL (offset+i); LOAD_CONST SENTINEL; JO_EQ; JUMP_IF_FALSE skip
    <emit default_exprs[i]>; STORE_LOCAL (offset+i)
  skip:
for i where abstract_default_positions[i] == true and default_exprs[i] == null:
    LOAD_LOCAL (offset+i); LOAD_CONST SENTINEL; JO_EQ; JUMP_IF_FALSE skip
    <exception.new(TypeError, "missing required argument '<name>'")>; JO_THROW
  skip:
```

`offset = param_count - len(param_names)`（实例方法 1，普通/static 函数 0）。默认表达式每次进入在
哨兵命中时求值一次 → 可变默认容器每调用新鲜；显式实参时跳过；接口/非 spread 抽象调用由 caller
注入普通值不触发。默认表达式由 t2 在声明上下文 lower，模块 const/枚举引用随 link 正确。

## 5. 命令与证据（exit / stdout 摘录）

| 命令 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc test_tuple_from_array`（经 VsDevCmd 环境；等价 Verify 命令） | exit 0（随后各目标 up-to-date：`ninja: no work to do.`） |
| `runtime\target\release\jadeer.exe check compiler\src` | exit 0 |
| `runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_call_emitter_smoke.jbc` | exit 0；`jadeer-jbc validate` exit 0（4206 B） |
| 旧种子→候选：`JADEER_STAGE1=build\selfhost\stage1.jbc jadeer.exe build compiler\src\main.jde --sema-root compiler\src -o C:\temp\t3-cand1.jbc --diagnostics-json C:\temp\t3-cand1.json` | exit 0（约 3 分 06 秒）；1,100,346 B；SHA-256 `2177DC06164003AE6C091358E1829F94F5457105658CCF826B1367FCB46E7423`；`jadeer-jbc validate` exit 0 |
| `python docs\probes\call_syntax\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 C:\temp\t3-cand1.jbc --report C:\temp\t3work\match1.json` | `native compare: 263 selected, 263 passed, 0 failed (match)` |
| 同上 `--native-class reject_ok` | `native compare: 5 selected, 5 passed, 0 failed (reject_ok)` |
| 同上 `--group legacy_smoke` | `native compare: 4 selected, 4 passed, 0 failed (match)` |
| `python compiler\fixtures\call_t2_run_tests.py --native … --stage1 C:\temp\t3-cand1.jbc --strict-emit --verbose` | `call t2 fixtures: 23 selected, 23 passed, 0 failed` |
| `python compiler\fixtures\call_t3_run_tests.py --native … --stage1 C:\temp\t3-cand1.jbc --verbose` | `call t3 fixtures: 11 selected, 11 passed, 0 failed (extra checks: 5)`：6 正例/项目 stdout 与期望逐字节相同、validate/dump/info、统一 CLI `run` 对拍、3 负例 build 失败且不写镜像、0x48 operand!=0 镜像被 validate/VM 拒绝、旧 `stage1.jbc` validate/info/dump、候选 validate |
| `ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure` | `100% tests passed, 0 tests failed out of 21`（含新 `test_tuple_from_array`）；旧 20 项无回归 |
| `python compiler\fixtures\gen_t3_legacy_regression.py --native … --old-seed build\selfhost\stage1.jbc --candidate C:\temp\t3-cand1.jbc --jbc …\jadeer-jbc.exe` | `legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed`（旧正例 `.jbc` SHA 一致；旧负例诊断 JSON 一致） |
| `python tests\diagnostics_json\run_tests.py --mode vm --vm …\jadeer-vm.exe --stage1 C:\temp\t3-cand1.jbc` | `25/25 tests passed`（另 oracle 模式基线由 t4 复核） |
| `powershell -File scripts\test-jadeer-cli.ps1 -Jadeer … -Vm … -Stage1 C:\temp\t3-cand1.jbc -WorkRoot … -SkipSlow` | `test-jadeer-cli: ALL 844 assertions passed` |
| 独立套件（`runtime-native\out\build\x64-Debug-{independent,jbc-tool-independent,vm-runner-independent,host-builtins-independent}` 重建后 ctest） | 65/65、5/5、5/5、4/4 全部通过（0 failed） |
| 未捕获运行期绑定错误（i09 info 观察，`jadeer run` 临时程序） | exit 1，stderr `Uncaught TypeError: missing required argument 'b'`，之前已打印的 stdout 保留 |

说明：本机 PATH 没有 cmake，构建经 `VsDevCmd.bat -arch=x64` 环境调用 VS 自带 `cmake.exe` 完成；
等价于 Verify 命令（target 集合相同）。所有结果均在 `C:\temp` 保存，不写入 `build/selfhost`。

## 6. 新增 fixtures / 测试清单（对应矩阵 B4–B7、B10）

| fixture | 覆盖 |
|---|---|
| `call_t3_varargs_kwargs_pos.jde` | B4：`*args` 空/单/多值、体内 `Tuple[T,...]` 的 `len`/常量下标/`print`、`**kwargs` 收集与插入序、`**kwargs` 遍历求和、`*args`+`**kwargs`+默认混排、spread 转发、泛型函数/方法、普通方法、`_init`、static、trait `uses`、interface、abstract 目标的 varargs/kwargs。期望输出由 oracle 实测（与本 fixture 同源），native stdout 逐字节相同（35 行）。 |
| `call_t3_out_pos.jde` | B5：显式/隐式/关键字 out；local/global/field/static 字段/Array 元素/Dictionary 元素；`out` 目标捕获一次（`set_idx(out arr2[IDX])` 后 callee 改全局 IDX 仍写回旧下标；`make_cell().v` 仅求值一次）；按声明序写回与别名（`order(y = o2.v, x = o1.v)` 及同对象别名 → 最终 22）；callee 抛 ValueError 不写回 + finally 路径；构造器/实例方法/static 方法/接口/抽象/generic/super/两层转发/经普通局部中继；`void` 隐式返回；调用后 DA 分支提交（`if flag: put(da, 9)` 后读取）。 |
| `call_t3_spread_pos.jde` | B6：`*Array`/`*固定 Tuple`/`*可变 Tuple`/`*空`；前/中/后位置混合与多次 `*`；进 `*args`；默认/关键字混合；`**Dictionary`（变量/字面量/空/双 `**`/与显式关键字混排/与 `**kwargs` 收集/`**` 字面量展开顺序）；求值顺序 log（`ABD`、`aD`、`DQ`）；constructor/method/static/generic/super/trait/interface(with *args,**kwargs)/abstract 的 spread；接口 caller-side 默认缺失；abstract spread 用运行时目标默认（`av.am(*[1]) → 18`）；abstract 默认被实现删去时 spread 缺省抛 TypeError（`dropped-default`，d22 型）；运行期 TypeError 可捕获：too-many / unexpected / multiple values / duplicate keyword / missing required。期望输出由 oracle 实测，native 相同（46 行）。 |
| `call_t3_spread_native_only_pos.jde` | B6 的 native-only 正例（D-02）：接口声明**无** `*args` 的 `func dm(a:int=4,b:int=5)->int` 用 `*`/`**` 调用；接口默认 caller-side；运行期 too-many/unexpected TypeError 可捕获。oracle 对该形态报 lower InvariantViolation；native 期望手算（45/25/23/27/too-many/unexpected）并与 native 实测一致。 |
| `call_t3_project/`（`lib.jde`+`main.jde`） | B7 跨模块：导入函数的默认（引用 lib `const K`）/关键字/`*args`/`**kwargs`/out/spread；导入类构造器/实例方法/static；导入接口默认（`x: int = K`，声明模块 const）；trait 默认（全局 trait）；导入泛型函数 `take[T](x, *more, **kw)`；导入 enum 默认（`painted(c: Mode = Mode.Blue)`）；`from lib import add as plus` 别名。期望由 oracle 实测，native 相同（26 行）。 |
| `call_t3_project_native_only/`（`lib.jde`+`main.jde`） | B7 native-only：跨模块继承（`extends` 导入的抽象类 A）+ 抽象默认 caller 注入（`a.m()→104`）+ 基类抽象 out 方法默认（`a.put(n)→205`）+ spread 缺省在实现删默认时抛 TypeError（`dropped-default`）。oracle 拒绝 extends 导入类；期望手算，native 实测一致。 |
| `call_t3_neg_keyword.jde`、`call_t3_neg_out.jde`、`call_t3_neg_spread.jde` | 负例（`UnknownKeywordArgument` / `InvalidOutArgument` / `InvalidSpreadArgument`）：`build` 非 0、不写镜像；`check --json` ok=false 且含期望 code。 |
| `call_t3_run_tests.py` | 上述自动驱动（native `jadeer build/check/run` + `jadeer-jbc validate/info/dump` + `jadeer-vm`），并做：spread 镜像 dump 含 `JO_TUPLE_FROM_ARRAY 0`；切片 0x48 单元 operand 改 1 并重算 FNV-1a-64 校验和后 validate 必须 exit 4、VM 必须拒绝；旧 `build/selfhost/stage1.jbc` validate/info/dump 仍 exit 0；候选镜像 validate。 |

fixtures 的期望输出：oracle 可接受的 4 个 fixture 用 `runtime\target\release\jadeer.exe run <临时目录>` 实测
（stdout CRLF 归一后 native `jadeer-vm`/`jadeer run` 逐字节一致）；两个 `*_native_only_*` 是契约已登记的
native-only 形态，期望按语义手算并在文件头注明。

## 7. 旧字节不变 / 兼容性证据

- 旧正例 `.jbc` 逐字节不变：`gen_t3_legacy_regression.py` 124/124（72 旧正例 SHA-256 相同、52 旧负例
  诊断 JSON 相同、项目 fixtures 相同）。
- 旧镜像兼容：ctest `test_bytecode_format`/`test_vm_language`/`test_jbc_tool` 等 20 旧测试全过；
  `jadeer-jbc validate/info/dump` 对旧 `build/selfhost/stage1.jbc` exit 0（t3 runner 同时校验 info/dump）。
- 旧调用路径：`emit_call` 仅当 `len(call.ext_args) > 0` 分流；旧调用 `ext_args` 为空（t2 保证）→ 原有
  发射序列逐指令不变。`emit_function` 仅当函数有默认/抽象缺省位才发 prologue。局部 read/write helper
  对非 `is_out_param` 局部发同一条 `LOAD_LOCAL`/`STORE_LOCAL`。`ensure_sentinel` / 异常类表只在新语法
  命中时调用 → 旧程序不新增池记录、常量或指令。
- 旧测试中把 0x48 当“保留 opcode”样例的断言迁移到 0x49 是合法 opcode 集扩大的必然调整（见 §2），
  断言语义（下一个保留 opcode 被 V1 拒绝）不变。
- 格式版本/header/pool tag/类记录/函数记录字段布局均未改；没有新池 tag；只是合法 opcode 集 +0x48。
- `compiler/src` bootstrap-safe：所有新增代码为旧子集（无默认形参/关键字实参/`*args` 声明/out/spread
  语法、无新 builtin）；用开工旧种子成功编译整份 `compiler/src` 即证；oracle `check compiler/src` exit 0。

## 8. 旧镜像字节对比表

本任务未重定基线；旧正例 `.jbc` 全部与开工基线相同（`gen_t3_legacy_regression.py` 输出每项 `PASS`，
无 SHA 变化的 fixture）。候选镜像本身没有旧基线（编译器源码变了），旧程序“旧种子 vs 候选”产物仍
相同。未发现需 errata 的旧字节变化。

## 9. 限制 / 设计说明（非阻塞）

1. **D-10 不做运行期值类型再校验**：spread 操作数的遍历方式由静态类型名决定（`Tuple[` 前缀走
   `TUPLE_GET`，否则走 `ARRAY_GET`），未生成“非 Array/Tuple → TypeError”的防御分支；`**` 的 key 视为
   String（Sema 已拒绝非 `Dictionary[String,T]` 与非 String 键字面量）。若绕过前端塞入错误 tag，
   VM 走内部 `JR_ERR_BAD_TAG`/NOT_FOUND 通道。正常编译的正例/负例不受影响。
2. **写回与异常表**：out 写回指令在 CALL 之后正常路径发射，仍位于外层 `try` 的保护地址区间内；callee
   抛异常时由 ex_table 直接跳到 handler，写回完全跳过（o14/o44/i08 等 263 探针已验证）。写回自身运行期
   失败（如数组越界）会被同一 handler 捕获（D-07 允许；o53/o54 为 info，不门禁）。
3. **内置异常类记录的惰性追加**：当 `program.uses_exceptions=false` 但新语法需要抛 TypeError（spread
   绑定错误或抽象缺省抛错）时，19 条内置异常类记录在首次需要时追加到常量池尾（并立即填充），池记录
   顺序与旧程序的“用户类之后”布局不同；这是新程序专属、`.jbc` 校验通过且可被 `except TypeError` 匹配。
   有异常特性的程序沿用既有预留/填充。旧程序无变化。
4. **JO_NEW_ARRAY 的 operand**：V2 校验要求无操作数 opcode 的编码 operand==0；out 盒长度为 1 通过
   `NEW_ARRAY(0)` + `ARRAY_PUSH(null)` 实现（契约中“JO_NEW_ARRAY 1”的语义是长度 1，已满足）。
5. **lower.jde 的 shape 修正**：见 §2（`*args`/`**kwargs` 局部 `type_name` 改为 body 类型）；这是 t2
   留下的 HIR 类型文本缺口，若不修则 `len(xs)`/`print(kw)` 在 emitter 类型驱动路径会误报。修改只影响
   新形参函数，且不改变 `param_types`（绑定签名）。
6. **默认表达式求值时点**：callee-side（哨兵协议）在进入被调后求值；接口/非 spread 抽象在调用点 caller
   注入。默认常量表达式无副作用，故可观察结果与 oracle 一致（§9.4 已冻结该协议）。
7. 非目标：`any` 动态调用的关键字/spread/out（Sema D-05 拒绝）、builtin 的新实参形态（Sema 拒绝）、
   `*`/`**` 出现在非调用实参位置等，均未在 emitter 开新路径（Sema 已拦截，emitter 仍保留错误拒绝）。

## 10. 验收矩阵对照（t3 责任）

- A（native run/validate）：match 263/263、reject_ok 5/5、legacy_smoke 4/4；负例由 compare_native 的
  `check --json` 与 t3 runner 的 `build` 双重验证不落镜像。
- B4–B7：新增 `call_t3_*`（§6）；B8 旧行为：§7；B9 收窄：由探针 reject_ok 覆盖（Sema 拒绝）；B10：
  t2 诊断 JSON 基线 + diagnostics_json 25/25；t3 负例 `check --json` 校验。
- C：跨模块 18 条探针在 match 263 内全部通过；新增 `call_t3_project` 与 native-only 项目。
- D-01/D-05/D-06/D-07/D-09：旧字节 124/124、ctest 21/21、旧镜像 validate/dump/info、oracle check；
  未改 `runtime/crates`、`runtime/target`、`docs`、`build`。
- E：旧种子→候选单 stage 成功（§5）；未运行三级固定点、未改 `build/selfhost`。
- 独立复核（t4）与审核（t6）待执行；本报告不声称替代它们。
