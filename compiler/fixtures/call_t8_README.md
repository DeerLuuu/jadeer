# t8 修复报告：调用语法前端 repair-round-2（t5 findings F-1/F-2/F-4/F-6/F-7；F-3 文档归 captain/t7）

- 任务：t8（call-frontend-dev，attempt `ff26e36e-2211-4463-b757-2925b052b884`）。
- 范围（captain 批准加入 emitter）：`compiler/src/sema/sema.jde`、`compiler/src/hir/lower.jde`、
  `compiler/src/bytecode/emitter.jde`（仅 `emit_ext_call`）、`compiler/src/parser/parser.jde`、
  `compiler/fixtures/**`。未改 `compiler/src/hir/hir.jde`（字段/类定义沿用 t2，无 t8 改动；新 kinds 约定见
  `call_t2_README.md` §6.1）、`runtime/**`、`runtime-native/**`、`docs/**`（errata/文档归 captain/t7）、
  `build/**`、`tests/**`。
- 上轮：t2（call_t2_README.md）、t3（call_t3_README.md）。本报告只记 t8 修复。

## 1. 修复一览（对应 t5 findings）

### F-1（high）out 左值分析的 DA/收窄豁免只作用于左值根

- **根因**：`analyze_out_lvalue` 对 MemberExpr/IndexExpr/其它表达式调用 `check_expr` 时把 `in_out_lvalue=true`
  套在整个子树上；NameExpr 读取分支据此跳过 UnassignedLocal 与流收窄。违反 §6.3（豁免仅左值本身）/§6.5/§6.6。
- **修复（sema.jde）**：
  - 删除 `Sema.in_out_lvalue` 字段及 NameExpr 读取分支里的两处豁免；局部/参数读取一律照常做 DA 检查与流收窄。
  - 左值根 NameExpr 仍由 `analyze_out_lvalue` 的 NameExpr 分支直接处理（不读原值、不做 DA、按声明类型），
    这正是“豁免只作用于最终左值根（局部/参数名本身）”。
  - MemberExpr / IndexExpr / 其它表达式的 out 左值分析照常 `check_expr`（**不设**任何读取豁免）：基对象、
    下标操作数、嵌套位置子表达式都是普通读取（含 DA 与收窄）。
  - 新增 `Sema.out_lvalue_ctx:int`（>0 表示正在 out 左值子树中）：只用于 `record_out_member` 是否记录位置键
    （见 F-7），不影响读取语义。
  - 新增 `last_index_base_error` / `last_index_index_error`（IndexExpr 检查时设置），让 `analyze_out_lvalue`
    精确复现 oracle 的 hard_error 语义：
    * 基表达式出错（未赋值/未定义等）→ 不再补 InvalidOutArgument（oracle：`put(c.v)` 未赋值 c 只报 UnassignedLocal；
      `put(arr[0])` 未赋值 arr 只报 UnassignedLocal；`put(o.inner.v)` 未赋值 o 只报 UnassignedLocal）；
    * 下标操作数出错（未赋值/类型不符）→ 仍补 InvalidOutArgument（oracle：`var i:int; put(arr[i])` 报
      UnassignedLocal + InvalidOutArgument；`put(arr["x"])`/`put(d[1])` 报 Index 诊断 + InvalidOutArgument）；
    * MemberExpr 的 `hard_error`：若分析期间出现 NullableAccess、或没有任何新诊断（动态 any 基）→ hard_error=false
      （仍补 InvalidOutArgument）；否则（UnassignedLocal/UnknownMember 等）hard_error=true（只报原诊断）。
    * 其它表达式（`put(a + 1)` 等）：`hard_error = is_errorish(ty)`；`a` 未赋值时 check_expr 返回 errorish →
      只报 UnassignedLocal（oracle 同）。
- **验证**：`call_t8_out_da_index_neg.jde`（InvalidOutArgument + UnassignedLocal）、
  `call_t8_out_da_field_neg.jde`（只 UnassignedLocal）、`call_t8_out_badexpr_neg.jde`（只 UnassignedLocal）、
  `call_t8_out_anybase_neg.jde`（只 InvalidOutArgument）、`call_t8_out_narrow_pos.jde`（收窄后的 `c.v` 接受，
  运行输出 `1`，oracle 同）、`call_t8_out_narrow_key_pos.jde`（收窄后的 `d[k]` 接受，输出 `1`，oracle 同）。
  另手工复核 `put(d[k])`（k 未赋值）→ InvalidOutArgument + UnassignedLocal、`put(o.inner.v)`（o 未赋值）→ UnassignedLocal。
  既有 278 探针（含全部 out 正例）`compare_native` match 263/263 + reject_ok 5/5 仍全过。

### F-4（low）nullable 基对象 out 成员补 InvalidOutArgument

- 修复并入 F-1 的 MemberExpr `hard_error` 逻辑：分析期间出现 `NullableAccess` → hard_error=false →
  `bind_out_argument` 仍发 `InvalidOutArgument "'out' argument must be a writable lvalue"`，span=out 实参整段
  （`c.v` 3 列）；`NullableAccess` span 仍为基对象 `c`。`call_t8_out_nullable_base_neg.jde` 验证：
  native `NullableAccess @8:9-8:10` + `InvalidOutArgument @8:9-8:12`，与 oracle 一致（oracle 仅这两条）。

### F-2（medium）`**kwargs` 收集项/`*args` 多余项与固定关键字求值顺序

- **根因**：lowering 把进入 `**kwargs` 的关键字项合并为一个末尾 `HirDictExpr`（`*args` 的多余位置项合并为
  一个末尾 `HirTupleExpr`），导致这些值在固定形参关键字之后才求值（`f(log(1), x=log(2), b=log(3))` 输出
  1,3,2 而非 1,2,3）。
- **修复（lower.jde + emitter.jde，captain 批准的方案 (a)）**：静态绑定（非 spread）的 `ext_args` 改为
  **每个显式实参按源码顺序各成一条**：
  - 普通位置/固定关键字/out 条目不变（`positional`/`keyword`/`out`，`ext_slots` = 各自形参槽）；
  - 多余位置实参（进 `*args`）→ 新 `kind="positem"`（expr=值；`ext_slots=-1`）；
  - 未命中固定形参的关键字（进 `**kwargs`）→ 新 `kind="kwitem"`（name=关键字名；expr=值；`ext_slots=-1`）；
  - 所有显式实参之后、缺省条目之前：`kind="varargs"` 占位（ext_slots=varargs 槽，expr=null）、
    `kind="kwargs"` 占位（ext_slots=kwargs 槽，expr=null）——有该槽时总是追加（0 项也追加，构造空 Tuple/空 Dict）。
  - **emitter `emit_ext_call`**（仅此函数内新增分支，其它路径不动）：按 `ext_args` 顺序逐条求值；
    `positem`/`kwitem` 值求值后存临时量并分别累积；`varargs` 占位处 `LOAD 各 positem 临时量 → JO_NEW_TUPLE n`
    合成 Tuple；`kwargs` 占位处 `JO_NEW_DICT 0 →（DUP; LOAD 常量名; LOAD kwitem 临时量; JO_DICT_PUT）`
    按 name 出现序（插入序）建字典；两条占位各存一个临时量作为该槽的值。`ext_slots` 查找/槽压栈、
    out 写回、构造器、sentinel/default 逻辑均不变。
  - 取消 `emit_ext_call` 里 “ext_param_count < arg_count” 检查（`positem`/`kwitem` 是聚合条目，
    `arg_count` 可大于形参数）；改为仅检查负数。`ext_slots` 与实际形参槽仍是双射（positem/kwitem 为 -1）。
  - `call_t2_README.md` §6.1 已同步新 kinds 与约定（`hir.jde` 无代码改动，t8 未改其注释）。
- **验证**：
  - `call_t8_kw_eval_order_pos.jde`：`f(log(1), x=log(2), b=log(3))` → 输出 `1\n2\n3\n131\n`（oracle 同；修复前 1,3,2）。
  - `call_t8_varargs_eval_order_pos.jde`：`g(log(1), log(2), x=log(3), y=log(4))`（g(int, *rest, **kw)）→
    输出 `1\n2\n3\n4\n1120\n`（oracle 同；覆盖 *args 多余项与 **kwargs 项交错）。
  - 回归：`call_t3_run_tests.py` 11/11（extra checks 5）；`call_t2_run_tests.py --strict-emit` 23/23；
    `compare_native.py` match 263/263、reject_ok 5/5；`gen_t3_legacy_regression.py` 124/124（旧正例字节相同）。

### F-6（low）`f(b = 1, out n)` 重复 parse 诊断

- parser.jde `parse_call_args`：每个实参加局部 `order_reported:bool`；`out`（及 `*`）分支报过
  `PositionalArgumentAfterKeyword` 后通用 else 分支不再重复报。
- 验证：`call_t8_parse_dup_neg.jde` → parse 诊断恰 1 条 `PositionalArgumentAfterKeyword @6:16-6:19`（`out` token），
  仍编译失败不写镜像（`call_t8_run_tests.py` 断言 count==1）。

### F-7（low，性能）`record_out_member` 对普通成员访问的线性表 O(N²)

- sema.jde `record_out_member` 首行：`if self.out_lvalue_ctx <= 0: return`——只有正在分析 out 左值子树时才
  记录 `last_member_writable_kind/key` 与 `out_key_exprs/values`。普通成员访问不再触碰该表。
  `analyze_out_lvalue` 在调用 `check_expr` 前后增减 `out_lvalue_ctx`；嵌套基对象的键仍在 out 子树内被记录，
  重复位置检测（o11/o20/o21/o22/… 与 spread 后静态）行为不变（compare_native 全过）。
- 实测（同机、同一 `compiler/src` 源码、Debug 工具链、`jadeer check compiler/src/main.jde --sema-root compiler/src --json`）：
  - 修复后候选 `C:\temp\t8-cand.jbc`：**193.1 s**；
  - 修复前 t5 候选 `C:\temp\jadeer_call_t5_review_20261222\t5-cand.jbc`（同源码、含 O(N²) 缺陷）：**328.6 s**；
  - 旧种子直接 check 当前 `compiler/src`（源码编译基线量级）：190.3 s。
  → 修复后回到基线量级（193 s），相对含缺陷版本 −41%。

### F-3（low）旧语法用户调用诊断码对齐 oracle（需 errata/文档）

- 行为已在 t2 对齐（旧形状用户调用：`CallArity`→`CallArgumentCount` oracle 文案、
  `CallArgType`→`CallArgumentType` oracle 文案、`UnknownKeywordArg`→`UnknownKeywordArgument`；
  详情见 call_t2_README §4.4.9）。t8 按验收可选项新增两个旧形状负例 fixture 固化新码：
  `call_t8_old_user_call_count_neg.jde`（→`CallArgumentCount` "call argument count or keyword binding does not
  match the signature"）、`call_t8_old_user_call_type_neg.jde`（→`CallArgumentType` "argument 1 has type String
  but the parameter expects int"），并纳入 `call_t8_run_tests.py`。
- 旧 std/内建方法 legacy 路径的旧码保持不变（旧 124 回归通过）。**契约 §14 errata 登记由 captain 完成；
  `docs/JADEER_CURRENT_CAPABILITIES.md` / FINAL_LANGUAGE_SUMMARY 的 CallArity/CallArgType/user-call 表述由 t7 同步**
  （t8 不改 docs；截至提交时点请 captain 核对这两项）。

## 2. 改动文件（t8，in-scope）

| 文件 | 改动 |
|---|---|
| `compiler/src/sema/sema.jde` | F-1：移除 `in_out_lvalue` 子树豁免（字段+NameExpr 读取分支）；`analyze_out_lvalue` Member/Index/其它分支重写（普通读取 + hard_error 语义）；`out_lvalue_ctx`；`last_index_base_error`/`last_index_index_error`（IndexExpr 检查内设置）；`record_out_member` ctx 守卫（F-7）。 |
| `compiler/src/hir/lower.jde` | F-2：`build_extended_call` 显式实参各成 ext_arg（`positem`/`kwitem`），末尾 `varargs`/`kwargs` 占位条目；移除合成 Tuple/Dict 实参。 |
| `compiler/src/bytecode/emitter.jde` | F-2：仅 `emit_ext_call` 新增 `positem`/`kwitem`/`varargs`/`kwargs` 分支（源码序求值到临时量、合成 Tuple/Dict、写入占位槽）；放宽 arg_count 检查为仅负数；其余发射路径未动。 |
| `compiler/src/parser/parser.jde` | F-6：`order_reported` 去重。 |
| `compiler/fixtures/call_t8_*.jde`（12 个）+ `call_t8_run_tests.py` | 新探针与 runner（见 §4）。 |
| `compiler/fixtures/call_t2_README.md` | §6.1 ext_args 约定按 F-2 新 kinds 更新。 |
| `compiler/fixtures/gen_t3_legacy_regression.py` | `NEW_PREFIXES` 追加 `call_t8_`、`call_t9_`（不对旧种子比新探针）。 |

未改：`runtime-native/**`、`runtime/**`、`docs/**`、`build/**`、`tests/**`、`scripts/**`（t8 期间未触碰）。

## 3. 命令与证据

```powershell
# 旧种子 → 单 stage 候选（bootstrap-safe）
$env:JADEER_STAGE1 = 'S:\jadeer\build\selfhost\stage1.jbc'   # 991,862 B / fe6c7e6b…e686
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
  -o C:\temp\t8-cand.jbc --diagnostics-json C:\temp\t8-cand.json
# exit 0, 217.7 s → 1,101,498 B / SHA-256 CC5973CF448ACB748C026D882262A46647403A2BC24E8BF68F1B76E787BB1941
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\t8-cand.jbc   # valid, exit 0

# 契约 Verify（oracle）
runtime\target\release\jadeer.exe check compiler\src                                  # exit 0 (1.1 s)
runtime\target\release\jadeer.exe run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde `
  --emit-jbc C:\temp\jadeer_call_frontend_smoke.jbc                                 # exit 0 (2.0 s), SEMA diagnostics 0, bytes 6786

# oracle 探针全量（candidate t8-cand）
python docs\probes\call_syntax\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 C:\temp\t8-cand.jbc
#   native compare: 263 selected, 263 passed, 0 failed (match)
python docs\probes\call_syntax\compare_native.py --native ... --stage1 C:\temp\t8-cand.jbc --native-class reject_ok
#   native compare: 5 selected, 5 passed, 0 failed (reject_ok)

# 实现者 fixtures
python compiler\fixtures\call_t2_run_tests.py --native ... --stage1 C:\temp\t8-cand.jbc --strict-emit
#   call t2 fixtures: 23 selected, 23 passed, 0 failed
python compiler\fixtures\call_t3_run_tests.py --native ... --stage1 C:\temp\t8-cand.jbc
#   call t3 fixtures: 11 selected, 11 passed, 0 failed (extra checks: 5)
python compiler\fixtures\call_t8_run_tests.py --native ... --stage1 C:\temp\t8-cand.jbc
#   call t8 probes: 12 selected, 12 passed, 0 failed

# 旧行为回归
python compiler\fixtures\gen_t3_legacy_regression.py --native ... --old-seed build\selfhost\stage1.jbc `
  --candidate C:\temp\t8-cand.jbc --jbc runtime-native\out\build\x64-Debug\jadeer-jbc.exe
#   legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed
```

t8 新探针（`call_t8_run_tests.py`；期望经 oracle `check`/`run` 实测）：

| fixture | 模式 | 期望（native；oracle 一致） |
|---|---|---|
| `call_t8_out_da_index_neg.jde` | check | sema `InvalidOutArgument` + `UnassignedLocal`（`i` 未赋值；“arr[i]” 整个实参 span=InvalidOutArgument；UnassignedLocal native span=索引名 i，oracle=整个 bracket——既有 DA span 差异，同普通 `arr[i]=v`，见 §5） |
| `call_t8_out_da_field_neg.jde` | check | 仅 `UnassignedLocal`（c） |
| `call_t8_out_nullable_base_neg.jde` | check | `NullableAccess`（c）+ `InvalidOutArgument`（c.v 整段） |
| `call_t8_out_badexpr_neg.jde` | check | 仅 `UnassignedLocal`（a，`put(a + 1)`） |
| `call_t8_out_anybase_neg.jde` | check | 仅 `InvalidOutArgument`（a.v，dynamic any 基） |
| `call_t8_out_narrow_pos.jde` | run | `1`（`var c: C? = C.new(); if c != null: put(c.v); print(c.v)` 接受） |
| `call_t8_out_narrow_key_pos.jde` | run | `1`（`var k: String? = "a"; if k != null: put(d[k]); print(d["a"])` 接受） |
| `call_t8_kw_eval_order_pos.jde` | run | `1\n2\n3\n131\n`（F-2 kwargs 项与固定关键字交错，副作用序 1,2,3） |
| `call_t8_varargs_eval_order_pos.jde` | run | `1\n2\n3\n4\n1120\n`（F-2 *args 多余项/kwargs 项/固定关键字源码序） |
| `call_t8_parse_dup_neg.jde` | check | parse 诊断恰 1 条 `PositionalArgumentAfterKeyword`（`put(v = 1, out n)`） |
| `call_t8_old_user_call_count_neg.jde` | check | sema `CallArgumentCount`（F-3 新码固化） |
| `call_t8_old_user_call_type_neg.jde` | check | sema `CallArgumentType`（F-3 新码固化） |

## 4. 设计说明（F-2 HIR 新约定，t6/t9 复核用）

- `HirExtArg.kind` 在 t2 的 `positional|keyword|spread|keyword_spread|out|default|sentinel` 基础上新增：
  `positem`（多余位置实参→*args 的独立求值条目；`ext_slots=-1`）、`kwitem`（未命中固定形参的关键字→
  **kwargs 的独立求值条目；`name`=键；`ext_slots=-1`）、`varargs`（*args 槽占位；`expr=null`；
  `ext_slots`=varargs 槽）、`kwargs`（**kwargs 槽占位；`expr=null`；`ext_slots`=kwargs 槽）。
- 静态绑定 ext_args 顺序 = 显式实参源码顺序（含 positem/kwitem 在各自源码位置）→ `varargs` 占位（若有）→
  `kwargs` 占位（若有）→ 按形参声明序的 `default`/`sentinel`。`ext_slots` 等长并行；固定/out 槽各恰一次；
  两占位槽各恰一次；`positem`/`kwitem` 为 -1。
- emitter `emit_ext_call`：`positem`/`kwitem`→求值+存临时量+累积；`varargs`→`LOAD` 各 positem 临时量→
  `JO_NEW_TUPLE n`；`kwargs`→`JO_NEW_DICT 0` + 每项 `DUP; LOAD 常量 name; LOAD kwitem 临时量; JO_DICT_PUT`。
  其它（out 盒/写回、sentinel、default、槽压栈、CALL）不变。spread 路径（`has_spread=true`）完全未动。
- `link.jde` 无需改动：`positem`/`kwitem` 的 expr 是普通 HirExpr，`ext_args[*].expr` 仍被重定位；
  占位条目 expr/target 为 null。`hir/dump.jde` 按 kind 原样打印。
- 旧程序：无 ext_args → 旧路径一字节不变（旧 124 回归通过）。

## 5. 残余/说明

- `put(arr[i])`（i 未赋值）的 `UnassignedLocal` span：oracle 报整个 `arr[i]` bracket span，native 报索引名 `i`
  span。原生对普通赋值 `arr[i] = v` 同样如此（本轮前即存在、与 t2 无关）；语义/code/message 一致。新增探针
  只断言 code 集合，未引入回归。如果需要完全对齐该 span，属既有 DA 诊断 span 规则调整（不在 t8 范围）。
- oracle 对 `put(c.v)`（c 未赋值）只报 UnassignedLocal（无 InvalidOutArgument）：t8 后 native 一致；
  `put(c.v)`（c: C? 未收窄）两者都报 NullableAccess+InvalidOutArgument；`put(a.v)`（a:any）两者只报 InvalidOutArgument。
- F-5（info，枚举同值不同成员下标键）未改（t2 README §9.5 已记录，不影响门禁）。
- 契约 §14 errata 与 `JADEER_CURRENT_CAPABILITIES.md` / FINAL_LANGUAGE_SUMMARY 的旧诊断码表述：由 captain/t7
  处理（t8 不改 docs）；旧形状新码已加 fixture 固化，可据此同步。
- 复核：t6（emitter 审核）之后请对 t8 修改的 `emit_ext_call` 复核；t9 复审全部 t5 findings。
