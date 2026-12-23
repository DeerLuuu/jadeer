# t3 泛型 emitter / 运行时支持——实现报告与 fixtures

范围：`docs/JADEER_GENERICS_ABSTRACT_CONTRACT.md` §3.10、§6.1–§6.3（泛型部分）、
§6.6–§6.9（泛型部分）、§5.6.2/§5.6.3、§8/§9（A 的 generics_* + B1/B3）。
抽象类 / trait / interface 的类记录 flags/traits/interfaces、接口槽与属性访问器仍归 t4；
本报告只覆盖用户泛型（类 / 函数 / 方法 / 类型参数 / 类型实参 / 上界 / 擦除）的发射与运行期。

## 0. 一句话结论

泛型按 t2 的静态擦除表示发射：**没有新值种类、没有类型参数表、没有单态化、没有新 opcode、
没有 `.jbc` 格式/类记录布局变化、`runtime-native/` 无需改动**。t3 在 emitter 侧补齐了
“擦除后 `T` 的运行期动态语义”（`print(T)` 动态渲染、`T` 值 `==`/`!=` 动态相等），并修复了
“本模块只以类型标注 / 表达式类型出现泛型时 `Lower` 丢失替换后静态类型”的擦除门控缺口。

## 1. 改动文件（t3，全部 in-scope）

| 文件 | t3 改动 |
|---|---|
| `compiler/src/ast/ast.jde` | `Expr.erased_type_param: bool`（Sema 标注：表达式擦除后静态类型是否含**无上界类型参数**值）；`Module.uses_generics: bool`（Sema 标注本模块表达式类型涉及泛型） |
| `compiler/src/sema/sema.jde` | 新增 `sema_type_has_unbounded_type_param`、`sema_type_involves_generics`；`check_expr_expected` 在非 `suppress_diag` 轮写入 `expr.erased_type_param` 与 `module.uses_generics` |
| `compiler/src/hir/hir.jde` | `HirExpr.erased_type_param: bool`（旧程序恒 false） |
| `compiler/src/hir/lower.jde` | `lower_expr` 把 `Expr.erased_type_param` 复制到 `HirExpr.erased_type_param`（仅 `generic_erased` 模块）；`erase_type_expr` 擦除“用户泛型 AppliedType”或类型参数引用时也置 `generic_erased = true`；`lower_program` 读取 `module.uses_generics` 置 `generic_erased`（见 §2.3） |
| `compiler/src/bytecode/emitter.jde` | ① `emit_print_arg_string`：`erased_type_param` 实参走既有 `HOST_BUILTIN print.render` + `CALL 1`；② `emit_print` 错误门禁对 `erased_type_param` 放行；③ `emit_binary`：`==`/`!=` 任一侧 `erased_type_param` 时走 `JO_VALUE_EQ (0x30)` +（`!=` 时 `JO_NOT`） |
| `compiler/fixtures/gen_t3_*.jde`、`gen_t3_project/`、`gen_t3_*.py`、本 README | 新增泛型运行期 fixtures / 负例 / 自测脚本 / 旧回归脚本 / 报告（旧 fixtures 未改） |

未改：`runtime-native/`（无需改动）、`runtime/crates/`（oracle 不改）、`docs/`、`scripts/`、`build/`。
`compiler/fixtures/` 原有文件未删改。

## 2. 类型表示与设计

### 2.1 擦除（沿用 t2，t3 确认）

* 每个泛型类 / 接口只有一个运行期类记录（`class Box[T]` → 名为 `Box` 的一条 record）；
  `Box[int]`、`Box[String]` 静态类型不同、运行期同一类记录；类型实参不进入常量、签名、
  字段、静态槽或任何运行期值。
* 泛型函数 / 实例方法 / 静态方法 / `_init` 各只发一份；类型参数在签名中已由 t2 lowering 擦除：
  无上界 `T` → `any`，有上界 `T: B` → `B` 的擦除文本（容器内递归），用户泛型应用 → 原始类/接口名；
  表达式位置显式类型实参（`f[T](x)`、`obj.m[U]`、`Box[int].new`、`Box[int].K`、`Counter[int].bump()`）
  在 lowering 前删除。
* 因此字段/方法查找仍按普通类名 + 公开方法名；构造器是对唯一类记录的 `JO_NEW_OBJECT` + `_init`；
  静态成员只有一份槽（`Counter[int]`/`Counter[String]` 共享）；继承/重写/`super` 按普通类链；
  `is`/`as` 对泛型目标只剩原始类记录（`JO_IS_KIND`）；擦除后的方法体只有一份。
* 本批**未新增**任何 opcode、常量池记录种类、类记录字段、格式版本；`runtime-native` 无改动。

### 2.2 动态 print（§3.10 / §5.6.2）

擦除后 `T`（以及 `T?`、`Array[T]`、`Set[T]`、`Dictionary[K,V]`、`Tuple[T,...]` 等“含无上界类型
参数的容器”）的表达式静态类型文本仍是 `any` / `Array[any]` / `Tuple[any, int]` …，与显式 `any`
不可区分。Sema 现在为每个表达式额外写 `erased_type_param`（递归判断 SemaType：无上界
`TypeParam`，或容器 element/key/value/tuple_elements 里含之；bounded `T: B` 擦除为 `B`
文本，不需要动态路径；显式 `any` 不置位）。

emitter 对 `arg.erased_type_param == true` 的 print 实参发射（与既有 float/容器 print 相同的
`print.render` 路径）：

```
LOAD_CONST  HOST_BUILTIN "print.render"
<arg 值>
CALL 1
```

`print.render` 的既有 `host_render_value` 按**运行期实际值**渲染：
`null`、`bool`、`int`(bigint)、`float`、`String`（顶层裸串/嵌套单引号转义）、`Array`、`Tuple`、
`Dictionary`、`Set`（递归、插入序、单元素 Tuple 逗号、空 Set `set()`），与 oracle 逐字节一致。
有上界的 `T` 擦除为上界类型文本，仍走既有静态 print 路径（`T: int` → `str.from_int`，
`T: String` → 原串，`T: float`/`Array[...]` → `print.render`）。

边界（保持批次 1 D-14 既有行为，不因本批扩展）：

* 显式静态类型 `any` 的 `print(a)` 在批次 3 曾被 emitter 拒绝（EmitError）；**批次 4（模式匹配，D-08）已按 oracle 对齐放宽**：`print(any)` 走动态 `print.render`，`gen_t3_neg_print_any.jde`（历史文件名保留）现在期望 `run` 输出 `5`。该旧负例的翻转是预期行为，不是回归。
* `erased_type_param` 的值若运行期实际是**类实例 / 接口值 / 枚举 / 异常对象**：`print.render`
  不支持这些 Value 形态（`host_render_value` 返回 bad-tag），VM 以运行时错误（exit 5）失败；
  oracle 会打印 `<C>` / `E.B` / `Exception: m`。契约 §5.6.2 明确“类实例/接口值/枚举/any 的 print
  仍按批次 1 D-14 既有边界（不因本批支持）”，探针只测 int/String/bool，故按限制登记（见 §6）。
* 无上界 `T` 的 `len(x)` / `x[0]` / `x is C` / `x < y` 等仍由 Sema 拒绝（`CallArgumentType` /
  `NotIndexable` / `InvalidTypeTest` / `InvalidOperator`），见 `gen_t3_neg_unbounded_*.jde`。

### 2.3 动态相等（§3.6.2 / §5.6.3）

`T` 值的 `==`/`!=` 之前发射 `JO_EQ (0x0F)`（对容器只比身份、`1` 与 `1.0` 不等）——与 oracle 的
动态 `values_equal` 不一致。t3 对任一侧 `erased_type_param` 的 `==`/`!=` 改发既有
`JO_VALUE_EQ (0x30)`（`!=` 再 `JO_NOT`）：`j_lang_value_eq` 已与 oracle 对齐——BIGINT/FLOAT 跨
tag 数值比较、`Array/Tuple` 逐元素递归、`Dictionary` 值递归、对象身份；String/bool/null 既有规则。
有上界的 `T: B` 与普通 `B` 表达式走原静态相等路径（`JO_EQ` 或容器 `JO_VALUE_EQ`）。

已知边界：oracle 的动态 `any` 相等在**运行期形态互不兼容**的标量间（如 `same[any]("1", 1)`、
`same[any](true, 1)`）会抛 `InvalidOperation: equality operands have incompatible runtime types`；
native 的 `JO_VALUE_EQ` 对这些组合返回 `false`（这是 native 批次 1 既有 `any` 相等边界的一部分，
契约不要求改 `any` 规则；探针不覆盖）。`same[any](1, 1.0)` → true、容器内容相等、`null` 比较
等 oracle 行为均一致。

### 2.4 擦除门控修复（t3 发现）

t2 的 `Lowerer.generic_erased` 只在“本模块声明类型参数有/出现 TypeApplyExpr”时置位，只有置位时
`lower_expr` 才用 `Expr.sema_type` 覆盖 Lower 自己的推断。t3 发现：**本模块只写泛型类型标注**
（如仅 `func show(b: Box[int])` / `var b: Box[int] = make_box()`，不出现 `Box[int].new` 或
`f[T]()`）时 `generic_erased` 为 false → erasure 已把 `Box[int]` 变 `Box`，Lower 推断
`b.items[0]` 为 `any` → `print(b.items[0])` 被 emitter 当成显式 any 拒绝（oracle 打印 5）。
修复两处：

1. `erase_type_expr` 擦除“用户泛型 AppliedType”（或类型参数引用）时置 `generic_erased = true`
   （`Array/Dictionary/Set/Tuple/Task` 等既有容器分支不置位 → 旧程序不受影响）。
2. Sema 在表达式静态类型涉及泛型（`TypeParam`，或类/接口实例 `type_args` 非空，或容器元素
   递归含之）时置 `Module.uses_generics = true`；`lower_program` 据此置 `generic_erased`
   （作为第 1 条的补充防御；旧程序该标记恒为 false）。

回归 fixture：`gen_t3_project/`（main 只含 `Box[int]` 标注，不含显式类型实参表达式）→ `5\n1\n5\n`，
native 与 oracle 一致。旧程序的 `generic_erased` 仍为 false，`.jbc` 逐字节不变（见 §5）。

## 3. 新增 fixtures / 测试

| fixture | 内容（B1/B3） | 期望 stdout（行） |
|---|---|---|
| `gen_t3_runtime_print.jde` | 无上界 T / T? / 多参 / 返回值 / 嵌套调用 / `Array[T]`、`Array[Array[T]]`、`Tuple[T,int]`、`Dictionary[String,T]` 的动态 print；`Set[int]`、`Dictionary`、`Tuple` 作 T 实参；有上界 `T: int/String/float/Array[int]` 静态 print | 见脚本；oracle 逐字节一致（46 行） |
| `gen_t3_runtime_equality.jde` | `same[T]`/`diff[T]`：int/String/bool/float、Array/Tuple/Dictionary/Set 内容、`same[any]` 的 1==1.0、容器/对象身份；`Box[T]` 参数相等 | 见脚本；oracle 逐字节一致（36 行） |
| `gen_t3_erasure_identity.jde` | B3：`Box[int]`/`Box[String]` 同一类记录（`any` 上 `is Box[int]`/`is Box[String]` 都真、`x is Box[int]` 对 5 为假）、`as Box[int]` 成功、`Counter[int]`/`Counter[String]` 共享 static（1,2,2）、`Box[T]` static、类 const `Box[int].K`/`Box[String].K`、泛型类实例方法擦除体、`IntBase extends Base[int]` 继承/协变分派 | 23 行 |
| `gen_t3_generic_methods_print.jde` | 泛型类实例方法内 print `T`/`T?`、带自有 `[U]` 的方法（`obj.m[U]` / `self` 隐式调用擦除）、`static func emit[U]`、`Sub[U] extends Base[U]` 的继承方法体内 print `U` | 15 行 |
| `gen_t3_project/{main,lib}.jde` | 跨模块（`--sema-root`）：main 只含 `Box[int]` 标注（无显式类型实参表达式）→ 必须使用 Sema 替换后的静态类型（`b.items[0]` 是 int） | `5\n1\n5\n` |
| `gen_t3_neg_print_any.jde` | 显式 `any` print（历史负例名保留；批次 4 D-08 起按 oracle 接受） | 期望 `run` 输出 `5`（原 `EmitError` 边界已放宽） |
| `gen_t3_neg_unbounded_len.jde` | 无上界 T 的 `len(x)` → Sema `CallArgumentType` | |
| `gen_t3_neg_unbounded_index.jde` | 无上界 T 的 `x[0]` → Sema `NotIndexable` | |
| `gen_t3_neg_unbounded_is.jde` | 无上界 T 的 `x is int` → Sema `InvalidTypeTest` | |
| `gen_t3_neg_unbounded_compare.jde` | 无上界 T 的 `a < b` → Sema `InvalidOperator` | |

所有负例同时验证 `check --json` exit 4 / `ok=false` / 含期望 code，以及 `build -o` exit 4 且
**不新建、不覆盖**（预先写入哨兵字节）目标 `.jbc`。

测试脚本：

* `compiler/fixtures/gen_t3_run_tests.py`：正例 run/build（+ `jadeer-jbc validate`、`info`/`dump`
  各两次确定性且 `dump` 含期望类记录名）、负例 check/build、可选 `--oracle` 对拍。
* `compiler/fixtures/gen_t3_legacy_regression.py`：旧种子 vs 候选，对全部旧顶层 fixture 与旧项目
  fixture 比较 `build` exit、成功镜像 SHA-256、失败时 `check --json` 完整文档、`run` exit/stdout；
  并对候选成功镜像 `validate`。

## 4. 命令证据（2026-12-22，本机，候选在 %TEMP%，未覆盖 build/selfhost）

单 stage 候选（旧种子 `build/selfhost/stage1.jbc` 834,366 B / `27e8dd…779a` 编译当前 `compiler/src`）：

```
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src \
    -o %TEMP%\ga_t3_candidate3.jbc --diagnostics-json %TEMP%\ga_t3_candidate3.json
→ exit 0，909,856 B，SHA-256 A840C04AFA6361FDB35E61F41C9C632557F43A01B05CCE6B97F29B16721834C6，约 114 s
jadeer-jbc validate → exit 0
```

| 检查 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc` | exit 0（ninja: no work to do；无 native 源改动） |
| `runtime\target\release\jadeer.exe check compiler\src` | exit 0 |
| `jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_generics_emitter_smoke.jbc`（候选 stage1） | exit 0；4,206 B；SHA-256 `D9B4CEC84B77AC1430B01DB683B1EA254192D45BAAA8BF1B2EE3E285879BD44C`（= 旧种子同 fixture 镜像）；validate exit 0 |
| `python compiler\fixtures\gen_t3_run_tests.py --native ... --stage1 <cand> --jbc ... --oracle runtime\target\release\jadeer.exe` | `gen_t3 fixtures: 42 passed, 0 failed`（含 oracle parity 5 项、jbc validate/info/dump 项） |
| `python compiler\fixtures\gen_t2_run_tests.py --native ... --stage1 <cand>` | `gen_t2 fixtures: 37 passed, 0 failed` |
| `python docs\probes\generics_abstract\compare_native.py --native ... --stage1 <cand>`（match 239） | `239 selected, 128 passed, 111 failed`——**全部 111 个失败都需要 t4 的 abstract/trait/interface 功能**；泛型各组通过：generics_decl 40/42（余 `gd_bound_abstract`/`gd_bound_interface`）、generics_call 14/14、generics_types 22/23（余 `gt_bound_iface_generic_method`）、generics_inherit 13/16（余 `gi_generic_abstract`/`_abstract_method`/`_class_trait`）、generics_runtime 6/11（余 `gr_is_abstract`/`is_interface`/`is_trait`/`interface_dispatch`/`interface_props_runtime`）、generics_gaps 2/2；`gt_unbounded_print` 由失败变为通过 |
| `compare_native.py ... --native-class reject_ok` | `6 selected, 6 passed, 0 failed` |
| `python compiler\fixtures\gen_t3_legacy_regression.py --old-seed build\selfhost\stage1.jbc --candidate <cand>` | `124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed`（72 正例 `.jbc` SHA 完全相同 + 候选镜像 validate 0；52 负例 check JSON 完全相同且不写镜像；全部 run exit/stdout 相同） |
| `ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure` | `100% tests passed, 0 tests failed out of 20` |
| `scripts\test-jadeer-cli.ps1 -Jadeer ... -Vm ... -Stage1 <cand> -SkipSlow` | `ALL 844 assertions passed`，exit 0 |

补充的探索性 oracle 对拍（不进 fixtures / 探针）：`T: Exception` 的 `raise x`、泛型 `_init` +
可空字段 + 流收窄、泛型函数返回 `Tuple[T,T]` 后 caller print —— native 均与 oracle 一致。

## 5. 旧字节不变 / bootstrap 安全

* 旧（非泛型）程序：Sema 不置 `erased_type_param`/`uses_generics`，`generic_erased` 保持 false，
  emitter 三个新分支都不进入 → 代码发射与 t2 前完全一致。上面的旧回归脚本以旧种子为基线实测：
  **72 个旧正例 `.jbc` 逐字节相同**（含 `containers_project` 等 8 个旧项目），52 个旧负例诊断文档
  逐字段相同，全部旧 fixture 的 run exit/stdout 相同 → 无重新基线。
* `compiler/src` 只用旧子集写法（新增代码是 bool 字段/普通函数/既有 for-if 循环，无泛型/trait/
  interface 新语法、无新内建）。旧种子成功编译当前 `compiler/src` 产出上面的候选即证明
  bootstrap-safe；oracle `check compiler/src` exit 0。
* 未修改 `runtime/crates/**`、`runtime/target/**`、`build/**`、`docs/**`、`scripts/**`。

## 6. 限制 / 给 t4 的接口

1. **t4 不要丢 t3 的标记字段**：`Expr.erased_type_param`（Sema 写）、`HirExpr.erased_type_param`
   （Lower 写）、`Module.uses_generics`（Sema 写）。若 t4 做 trait 成员复制 / AST 或 HIR 表达式
   克隆 / 重新 lower，请连同这些 bool 字段一起复制（否则泛型 trait 方法体内 `print(T)`/`T == T`
   会退回静态 any 路径）；`erase_type_expr` 的 `generic_erased = true` 与 `module.uses_generics`
   门控也请保留。
2. **运行期限制**：`print` 擦除 T 值的动态渲染只覆盖既有 `host_render_value` 的可打印形态
   （null/bool/int/float/String/Array/Tuple/Dictionary/Set）；类实例、接口值、枚举、异常对象
   经擦除 T 打印在 native 以 `bad-tag` 运行时错误失败（exit 5），oracle 会打印 `<C>`/`E.B`/
   `Exception: m`——按契约 §5.6.2 属批次 1 D-14 边界，本批不扩展；显式 `any` print 仍 emit 拒绝。
   接口/抽象类型值参与 `print` 也保持既有拒绝。
3. **动态相等边界**：`JO_VALUE_EQ` 对运行期形态互不兼容的标量（如 `same[any]("1", 1)`）返回
   false，而 oracle 抛 `InvalidOperation`（native 既有 any 相等边界；契约不要求；探针不覆盖）。
4. **未做**：没有类型参数表 / 运行期类型实参 / 单态化 / 新 opcode / 新记录字段；没有改
   `runtime-native`（因此无新增 native C 测试；用 fixtures + 既有 ctest 20/20 覆盖）。
5. `jadeer-jbc info/dump` 无改动即可读泛型镜像：例如 `gen_t3_erasure_identity.jde` 的 info 只列出
   **一条** `class "Box"`（fields=1+0=1 methods=3 statics=1）、`Counter`、`Base`、`IntBase base=Base`；
   函数名 `Box.add`/`Box.first`/`Box.count`/`Box.bump`/`Counter.bump`/`Base.add`/`Base.first`/
   `IntBase.get0` 各一份；`dump` 两次输出完全相同（脚本断言）。
