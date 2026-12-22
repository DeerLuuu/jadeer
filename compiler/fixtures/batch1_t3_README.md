# Batch 1 t3 实现报告：`super` 调用与类 `static` / `const` 成员

任务：t3（object-dev）。依据：`docs/JADEER_LANGUAGE_BATCH1_CONTRACT.md` §3、§4、§7.1–7.4、§8、§9。
本报告只覆盖 t3 的 in-scope 改动（`compiler/src/`、`compiler/fixtures/`）；`runtime-native/` 未改
（复用既有 `JO_GET_STATIC 0x40` / `JO_SET_STATIC 0x41` / `JO_LOAD_SUPER 0x43` 与 `.jbc` 既有
`static_count` 名表、函数记录 `flags.bit2 + u32 super_target`；不新增 opcode，不改 `.jbc` 格式）。

## 1. 改动文件（8 个生产源码 + 新增 fixtures）

| 文件 | 改动 |
|---|---|
| `compiler/src/ast/ast.jde` | 新增 `ConstValue`（类 const 编译期值）；`ConstDecl.const_value`（Sema 求值 → Lower 折叠）。 |
| `compiler/src/parser/parser.jde` | 类成员 `static const` → parse error `expected 'var' or 'func' after 'static'`；类内 `const` 缺显式类型标注 → parse error（§4.1）。 |
| `compiler/src/sema/sema.jde` | §3 `super` 调用检查（`InvalidSuperUse`/`UnknownMember`/`InvalidSuperTarget`/`MissingSuperInit`/`DuplicateSuperInit`/`InvalidConstructor`/`InvalidSelfUse`）；§4 类成员 static/const 名字解析与诊断（`StaticViaInstance`/`InstanceMemberViaClass`/`InstanceMemberInStaticContext`/`MissingInitializer`/`ForwardReference`/`DuplicateMember`/`OverrideStaticMismatch`/`OverrideSignatureMismatch`/`UnsupportedStaticOverride`/`AssignToConst`/`NotConstantExpression`/`ConstTypeNotAllowed`/`ReservedName`/`UnsupportedStaticMember`）；类 const 编译期求值（int/float/bool/String/null/enum/Tuple 及常量运算）；同类 static 前向引用检查；模块级 static 拒绝；局部/参数 > 类成员 > 模块顶层的名字解析优先级。 |
| `compiler/src/sema/project.jde` | 项目模式为顶层导出符号记录定义模块名（类 const 中枚举值规范名 / 导入符号归属）。 |
| `compiler/src/hir/hir.jde` | 新增 `HirStaticFieldExpr`/`HirStaticFieldTarget`/`HirInitItem`；`HirField.static_slot`/`const_value`；`HirFunction.has_super_target`/`super_target_index`/`super_target_module`；`HirProgram.init_items`。 |
| `compiler/src/hir/lower.jde` | static var 初始化器按模块源码声明顺序与 global 初始化器交错（`init_items`）；类记录 static 槽位/类 const 折叠；static var 读/写/复合赋值与 `C.K`/`C.sf`/`C.sm()` 降低；static func 作为普通字节码函数（`is_method=false`、无 self、不进方法表）；`super.m(...)`/`super._init(...)` 降低为 `kind="super"`；去掉子类 `_init` 覆写继承构造器的旧拒绝；给含 super 的实例方法/`_init` 设 `has_super_target` 与直接基类 ref。 |
| `compiler/src/hir/link.jde` | 重定位 `HirStaticFieldExpr`/`HirStaticFieldTarget` 的类下标、`HirFunction.super_target_index`；合并各模块 `init_items`（global 用 `global_base`、static 用 `class_base`，依赖模块在前）。 |
| `compiler/src/bytecode/emitter.jde` | 类记录：`static_count` + 本类声明的 static var 名表（仅 static var；不含继承/const/实例字段/方法）；方法表排除 static func；函数记录 `flags.bit2` + 尾随 `u32 super_target`（仅含 super 的函数；其它函数仍 flags=0、不写尾随字段）；`HirStaticFieldExpr` 发 `LOAD_CONST <声明类 class 常量> → JO_GET_STATIC`；static 赋值/复合赋值 `cls → value → JO_SET_STATIC`（复合赋值 class 句柄只求值一次）；`super` 调用发 `receiver → LOAD_CONST 方法名 → JO_LOAD_SUPER → args → JO_CALL`；main 前按 `init_items` 发射模块初始化序列。 |

## 2. 新增 fixtures

正例（native `run` 均 exit 0，stdout 为下方期望）：

| fixture | 覆盖 | 期望 stdout |
|---|---|---|
| `batch1_t3_super_pos.jde` | 三级继承链 `super.m`/`super._init`、父构造器、虚分派 `self.who()`、`super.who()` 静态绑定、base→derived 字段初始化顺序（§3.2/§3.3） | `A.field` / `B.field` / `B._init before 1` / `A._init 6` / `B._init after 6` / `6 1` / `C hi C` / `hi C / A` / `C(A)` |
| `batch1_t3_static_pos.jde` | static var/static func/类 const、类内裸名与类名访问、继承共享静态槽（B.count 即 A.count）、static func 裸名调用、模块初始化按声明位置与 global 交错（§4.2/§4.3） | `m1` / `m2` / `values 1 2` / `0 4` / `1 2` / `12` / `12 12` / `17` / `13 4 4` / `17` / `13` |
| `batch1_t3_project/`（`base.jde`/`cfg.jde`/`main.jde`，`--sema-root`） | 跨模块继承 + `super._init`/`super.m`、跨模块 static var 读写、static func 调用、类 const 折叠；输出验证 | `3 B(A:B)` / `1 5` / `7 10` / `12 12` / `15` |

负例（native `check --json` 均 exit 4、`ok=false`，不写 `.jbc`；下列为实际产出的 sema code/span）：

| fixture | 诊断（行:列-列 code） |
|---|---|
| `batch1_t3_super_missing_init_neg.jde` | 8:10-15 `MissingSuperInit` |
| `batch1_t3_super_dup_init_neg.jde` | 10:9-22 `DuplicateSuperInit`（仅第二次） |
| `batch1_t3_super_use_neg.jde` | 10:9-14 `InvalidSuperUse` + 10:15-16 `InvalidAssignmentTarget`；12:15-18 `UnknownMember`（unknown super member 'zzz'）；14:9-14 `InvalidSuperUse`（static 内）；16:16-21 `InvalidSuperUse`（`super.f` 取值） |
| `batch1_t3_member_neg.jde` | 9:21-23 `StaticViaInstance`(static field)；11:21-23 `StaticViaInstance`(static method)；14:11-12 `AssignToConst`(const member)；15:21-22 `StaticViaInstance`(const 经实例，quirk 文案)；19:13-15 `StaticViaInstance`；20:13-15 `StaticViaInstance`；21:13-17 `InstanceMemberViaClass`(field)；22:13-14 `InstanceMemberViaClass`(method) |
| `batch1_t3_const_neg.jde` | 6:20-21 `ForwardReference`（`B`，前向引用/环）；8:20-23 `NotConstantExpression`（`f()`）；9:20-21 `ForwardReference`（`s`：const 初始化器里引用后声明的 static var） |
| `batch1_t3_const_type_neg.jde` | 3:14-24 `ConstTypeNotAllowed` + 3:27-33 `NotConstantExpression`（数组字面量） |
| `batch1_t3_override_neg.jde` | 11:17-18 `UnsupportedStaticOverride`；16:17-18 `OverrideSignatureMismatch`；21:17-18 `OverrideStaticMismatch`；26:16-17 `DuplicateMember`（field 's' redeclares an inherited member） |
| `batch1_t3_static_init_neg.jde` | 4:27-31 `InstanceMemberInStaticContext`；5:16-23 `MissingInitializer`；6:29-34 `ForwardReference`（static 'later'）；8:32-36 `InvalidSelfUse` |

## 3. 对拍与验证命令（仓库根执行）

```powershell
# 单 stage 候选：旧 seed build/selfhost/stage1.jbc（0113a618…，678869 B）→ 当前 compiler/src
$env:JADEER_STAGE1 = (Resolve-Path .\build\selfhost\stage1.jbc).Path
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
    -o C:\temp\t3_stage2_v3.jbc --diagnostics-json C:\temp\t3_stage2_v3.json
Remove-Item Env:JADEER_STAGE1

# 后续 native 验收都用候选镜像作为新编译器（不覆盖 build/selfhost）
$env:JADEER_STAGE1 = 'C:\temp\t3_stage2_v3.jbc'

# 新语义/回归 probes（harness：docs/probes/batch1/cases.json；见 C:\temp\t3_harness.py）
python C:\temp\t3_harness.py C:\temp\t3_stage2_v3.jbc
#   → TOTAL 239 PASS 237 FAIL 0 SKIP 2
#   SKIP = st30/st32（初始化顺序冒险，契约 §4.3 第 5 条 / D-13 不验收）

# 新 fixtures
runtime-native\out\build\x64-Debug\jadeer.exe run compiler\fixtures\batch1_t3_super_pos.jde
runtime-native\out\build\x64-Debug\jadeer.exe run compiler\fixtures\batch1_t3_static_pos.jde
runtime-native\out\build\x64-Debug\jadeer.exe run compiler\fixtures\batch1_t3_project\main.jde `
    --sema-root compiler\fixtures\batch1_t3_project
runtime-native\out\build\x64-Debug\jadeer.exe check compiler\fixtures\batch1_t3_member_neg.jde --json
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\batch1_t3_super_pos.jde -o C:\temp\t3_super_pos.jbc
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\t3_super_pos.jbc

# 旧行为回归（C:\temp\t3_regress.py / t3_runbase.py；新旧对比）
python C:\temp\t3_regress.py C:\temp\t3_stage2_v3.jbc v3   # 42 顶层旧 fixture + containers_project：exit/sha
python C:\temp\t3_runbase.py C:\temp\t3_stage2_v3.jbc v3   # 27 个旧正例 run：exit/stdout
python tests\diagnostics_json\run_tests.py --mode vm --stage1 C:\temp\t3_stage2_v3.jbc `
    --vm runtime-native\out\build\x64-Debug\jadeer-vm.exe
powershell -File scripts\test-jadeer-cli.ps1 -Stage1 C:\temp\t3_stage2_v3.jbc -SkipSlow

# 契约 §7.4 / 任务 verify 命令
runtime\target\release\jadeer.exe check compiler\src
cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_batch1_t3_dict.jbc
```

## 4. 实测结果

- **候选镜像**：`C:\temp\t3_stage2_v3.jbc`，747279 B，SHA-256 `B71376904F0617527C1A43E3658473C3D785A99000D50F94BCD9708CBD4E2142`；
  旧 seed 编译当前 `compiler/src` exit 0、`JBC: wrote`（bootstrap-safe 的单 stage 证据；未做三级固定点，按 captain 调整留 t9）。
- **probes（super 48 + static_const 59 + cross_module 9 + t2 回归 nullable 64 / missing_return 27 / definite_assignment 25 / existing_builtin 8，剔除 t4 的 multi_print_container）**：
  239 项：**237 PASS / 0 FAIL / 2 SKIP**（st30、st32）。L1 code/message/span 与 oracle 逐字段一致；契约改判项按契约断言：
  x09/x10 `UnsupportedStaticMember`、x12 `UnsupportedStaticOverride`、ct14/x13/x14 `ForwardReference`、mm08 运行输出 `B:A`、mm09 `MissingSuperInit` 均 PASS。
- **新正例**：三个正例 fixture 的 stdout 与上表逐字节一致、exit 0；`jadeer build` 产出的 `t3_super_pos.jbc`/`t3_static_pos.jbc`/`t3_project.jbc`
  均通过 `jadeer-jbc validate`（exit 0）。负例均 exit 4 且不写 `.jbc`（上表 span 为结构化 JSON 实测）。
- **旧行为回归**：42 个旧顶层 fixture + `containers_project` 共 43 项，`build` 的 exit 与 `.jbc` SHA-256 与批次前基线 **43/43 完全一致（0 diff）**；
  旧正例 `run` 的 exit/stdout 与旧 seed **27/27 一致（0 diff）**。未重新基线任何旧镜像。
- **diagnostics JSON（vm 模式）**：`24/24 tests passed`。
- **CLI 测试**：`scripts\test-jadeer-cli.ps1 -Stage1 C:\temp\t3_stage2_v3.jbc -SkipSlow` → 844 passed / 0 failed（见 §6 备注）。
- **契约 verify 命令**：oracle `check compiler/src` exit 0；`cmake --build … --target jadeer jadeer-vm` exit 0；
  `jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_batch1_t3_dict.jbc` exit 0，
  产物 SHA-256 `d9b4cec84b77ac1430b01db683b1ea254192d45baaa8bf1b2ee3e285879bd44c` 与旧 seed 逐字节相同，validate exit 0。
- **ctest**：`ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure` 全通过（`runtime-native/` 未改）。

## 5. 与 oracle 的偏差 / 限制

- 运行期 `runtime[UninitializedSlot]` 的初始化顺序冒险（`st30`、`st32`）不在本批验收范围（契约 §4.3 第 5 条 / D-13）：
  native 不做静态初始化拓扑重排/惰性初始化，也不复刻 oracle 的 `UninitializedSlot` 诊断。
  只实现“同一类成员初始化器直接引用后声明的 static var → sema `ForwardReference`”（`st18`）。
- `x12`（签名兼容的静态方法覆写）、`ct14`/`x13`/`x14`（类 const 前向引用/环）、模块级 `static`（x09/x10）按契约改判（见 §4），不是 oracle 行为。
- `mm08`/`mm09`：native 既有跨模块继承能力保留（oracle 拒绝 `extends` 导入类，D-10）。
- 类 const 求值支持：字面量（int/float/bool/String/null）、枚举成员、类 const / 模块 const 引用（更早声明或前向→`ForwardReference`）、
  这些值的算术/比较/逻辑/字符串拼接、Tuple 组合；不支持函数调用、static var/实例成员、容器字面量等 → `NotConstantExpression`。
- t4 范围（`print(float/容器)`、`int/float/bool/String` 转换、`abs/min/max`、`assert`）未在 t3 实现；t3 的 probe 只验证不属于 t4 的项。
- `static func` 不是虚方法；不进类方法表；`C.sm` 作为一等值/回调不在本批范围（`static func` 调用与裸名引用按契约）。

## 6. Repair-round-2（t15，对应 t7 复审）

t7 结论 needs_revision，唯一 high 阻断 F-1 及 6 条 low/info 的处理：

| finding | 处理 |
|---|---|
| **F-1（high）** 类 const 求值器无 int/float 提升、`int/int` 的 `/` 缺失 | `sema.jde` `eval_const_binary`：任一侧 float 时把 int 提升为 float（`+ - * / // % **` 与全部比较；混合除法/取模/幂与 VM/oracle 语义一致）；`int / int` 走 float 除法；纯 float 分支补齐 `// % **`；除零仍 `NotConstantExpression`。`emitter.jde` `parse_int_literal` 支持 const 折叠出的负整数（`"-<digits>"`，丢失符号的 bug 由矩阵 fixture 的数值对拍发现并修复）。 |
| F-2（low）模块级前向引用文案 | `const_module_ref` 与 NameExpr 的模块级前向引用统一为 oracle 文案 `'<name>' is referenced before its module-level declaration is initialized`（ForwardReference，span=引用名）。 |
| F-3（low）static/模块初始化器引用更晚声明的模块 var/const | 新增模块级前向引用检查（类成员初始化器 / 模块级 var·const 初始化器按 `decl_pos`；与 F-2 同文案）。见 `batch1_t3_forward_neg.jde`（5 条诊断与 oracle 逐字段一致）。 |
| F-4（low）子类方法同名继承字段 | `check_class_overrides` 改用 oracle 的 `DuplicateMember: method '<name>' conflicts with an inherited field`；`batch1_t3_override_neg.jde` 追加 class F 用例。 |
| F-5（info）实例方法覆写 message | 契约 §12.2 errata E6 记录统一为 `method '<name>' is not signature-compatible with the overridden method`。 |
| F-6（info）native 允许缺标注推断 | 契约 §12.2 errata E7（`static var x = 5` / `func f():` / `func _init():` 的既有宽松面保留）。 |
| F-7（info）`test_host_builtins` 偶发 | 契约 §12.2 errata E8；与本批无关，后续单列。 |

### 6.1 新增/更新的 fixtures（t15）

| fixture | 覆盖 | 期望 |
|---|---|---|
| `batch1_t3_const_mixed_pos.jde`（新增） | 46 项 class const 常量表达式矩阵：纯 int 17 / 纯 float 4 / int-float 混合 14（`+ - * % **` 与比较）/ 含 int 操作数的 `/` 4 / bool·String·enum·null·not·and·or 7；文件末 `# EXPECT` 为 oracle 实测 46 行 stdout | candidate `run` exit 0、stdout 与 oracle 46 行逐字节一致（本修复前 18 项被误报 `NotConstantExpression`） |
| `batch1_t3_const_mixed_divzero_neg.jde`（新增） | 提升后的除零：`1 / 0`、`1.0 / 0`、`1.5 % 0`、`7 // 0` | `check` exit 4、`ok=false`；4 条 `NotConstantExpression`，span 依次 4:22-27、5:22-29、6:22-29、7:20-26；不写 `.jbc` |
| `batch1_t3_forward_neg.jde`（新增） | F-2/F-3：类 const → 更晚模块 const；static var → 更晚模块 var/const；模块 var/const → 更晚模块 var/const | `check` exit 4；5 条 `ForwardReference`（6:20-25、9:25-26、12:25-26、18:18-22、21:18-21）与 oracle 逐字段一致 |
| `batch1_t3_override_neg.jde`（更新） | 追加 class F：方法 `s` 与继承 static var `s` 同名 | 新增第 5 条诊断 31:10-11 `DuplicateMember: method 's' conflicts with an inherited field`（其余 4 条不变） |

### 6.2 t15 验证（单 stage 候选）

- 候选：旧 seed `build/selfhost/stage1.jbc`（未变，0113a618…）编译当前 `compiler/src` → `C:\temp\t15\candidate.jbc`，**761,509 B**，
  SHA-256 `742A8C21F5E465DECCB795E5F7EC90744F10D1E9E40F8FB52D706AFB73D0985F`（ok=true，约 20 s）。以候选再编译 `compiler/src` 得
  `candidate_next.jbc`，字节相同（同 761,509 B / 同 SHA，约 22.7 s）→ 候选自持；未覆盖 `build/selfhost`，三级固定点留 t9。
- `C:\temp\t7\scripts\const_matrix.py`（t7 的 42 表达式矩阵）在 t15 候选上 **0 divergences**（此前 18 项 NCE）。
- `C:\temp\t3_harness.py`（super 48 + static_const 59 + cross_module 9 + t2 回归组 + existing_builtin，239 项）：**237 PASS / 0 FAIL / 2 SKIP**（st30/st32）。
- 全量 A 组语料（`C:\temp\t15\t5scripts\native_probes.py`，285 条，仅把候选路径替换为 t15 候选）：**PASS 283 / SKIP 2 / FAIL 0**
  （static_const 57 PASS + 2 SKIP；super 48 PASS；其余组全 PASS）。
- 旧 fixtures：42 顶层旧 fixture + containers_project（43 项）在 t13 候选（`C:\temp\t13\cand_t13.jbc`）与 t15 候选下 build exit、`.jbc` SHA-256、
  run exit/stdout/stderr 完全一致（0 实质差异；仅 `sample.jde` 无 main 的 stderr 临时路径 pid 文本不同）。
- `tests\diagnostics_json\run_tests.py --mode vm --stage1 candidate --vm x64-Release\jadeer-vm.exe`：**25/25 tests passed**。
- `scripts\test-jadeer-cli.ps1 -Stage1 candidate -SkipSlow`：**ALL 844 assertions passed**（单独运行）。
- verify：oracle `check compiler/src` exit 0；`cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm` exit 0（no work to do）；
  `jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_batch1_t3_dict.jbc` exit 0，产物 SHA-256
  `d9b4cec84b77ac1430b01db683b1ea254192d45baaa8bf1b2ee3e285879bd44c`（旧 seed 与候选相同），`jadeer-jbc validate` exit 0。
- 契约：新增 §9.2 **B11**（46 项矩阵必须入 t5/t9 B 组）与 §12.2 errata **E3–E8**、§12.3 t15 验证记录。
- 证据文件（C:\temp）：`t15\candidate.jbc`、`t15\candidate_next.jbc`、`t15_check_out.txt`、`t15_const_matrix_out.txt`、
  `t15_t3_harness.txt`、`t15_regress_out.txt`、`t15_diagjson_vm.txt`、`t15_cli_test.txt`、`t15_fixtures_check.txt`、`t15_verify_*.txt`。
