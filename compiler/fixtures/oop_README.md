# t4 实现报告：abstract / trait / interface / implements / uses 全链路

日期：2026-12-22　执行：oop-dev（attempt 1）　契约：`docs/JADEER_GENERICS_ABSTRACT_CONTRACT.md` §4/§5.3/§6.2–§6.5/§7/§9

本报告记录 t4 在 `compiler/src/`、`compiler/fixtures/`、`runtime-native/` 内的实现、fixtures、实测命令与限制。
未修改 `docs/`、`runtime/crates/`、`scripts/`、`build/selfhost/` 或 oracle。

## 0. 交付产物（候选，不覆盖 build/selfhost）

- 候选镜像：`%TEMP%\ga_t4_cand5.jbc`，**979,644 B**，
  SHA-256 `1F148E1105E73E83C60E8E52D408B614E50D94EDB71639CF3251215AD1C08480`。
  由开工前旧种子 `build/selfhost/stage1.jbc`（834,366 B / `27e8dd…779a`）经 native 统一 CLI
  `jadeer build compiler\src\main.jde --sema-root compiler\src -o %TEMP%\ga_t4_cand5.jbc` 编译，
  exit 0、ok=true、`jadeer-jbc validate` exit 0。
- 旧种子可编译新 `compiler/src` ⇒ bootstrap-safe；新源码只使用旧子集语法。
- 新增 fixtures（全部 `git check-ignore` 不忽略）：`compiler/fixtures/oop_*.jde`、
  `compiler/fixtures/oop_project_iface/`、`compiler/fixtures/oop_project_trait/`。
- 新增测试：`compiler/fixtures/oop_run_tests.py`（136 断言，含可选 oracle 对拍），
  `compiler/fixtures/oop_make_fixtures.py`（fixtures 生成器，幂等）。

## 1. 改动文件（均在 in-scope）

| 文件 | 内容 |
|---|---|
| `compiler/src/ast/ast.jde` | `ClassDecl.copied_members: Array[Member]`（Sema 展开 uses 后复制到类的有效 trait 成员 AST 节点，Lower 在自身 members 之前发射）；`IsExpr.is_trait/trait_name`（trait 测试） |
| `compiler/src/sema/sema.jde` | Symbol/Sema 新字段（Trait kind、trait 注册表、origin、显式实现列表、interface_spans 等）；trait 骨架/uses 诊断/环检测/递归成员展开与冲突/菱形去重/trait 成员体分析；类 uses 合并（递归基类优先）；接口继承闭包/环/成员冲突/多实例化；implements 合法性/重复；显式实现校验；满足性检查（泛型实参替换、方法签名/属性类型）；抽象方法规则与具体化检查；接口 `.new`、trait 名非法使用、trait `is`、`self` trait 视图、接口成员闭包查找、接口 receiver 类型名、`sema_type` 覆盖辅助 |
| `compiler/src/sema/project.jde` | 两阶段项目加载（先全部 Lex/Parse，再按依赖序 Sema）；共享全局 trait 注册表；`set_extra_modules_csv`（`--project-modules`）；`set_project_trait_symbols` |
| `compiler/src/hir/hir.jde` | `HirClass.is_abstract/is_interface/trait_names/direct_interfaces/slot_entries/iface_methods/iface_props`；`HirIfaceMember`、`HirSlotEntry`；`HirMethod.is_explicit/explicit_iface/return_type`；`HirIsExpr.is_trait`；`HirIfacePropTarget`（接口属性写目标） |
| `compiler/src/hir/lower.jde` | 接口记录加入 `program.classes`（`predeclare_interface_shell`）；copied_members 顺序；抽象方法/显式实现 lowering；接口方法槽与属性 getter/setter 合成函数与槽条目；接口 receiver 的调用/读/写/复合赋值 lowering；trait `is`；接口导入绑定（kind `interface`）；Sema `sema_type` 覆盖守卫（trait 视图类型名不覆盖 Lower 推断） |
| `compiler/src/hir/project.jde` | 导出 `InterfaceDecl`（kind `interface`，local_index 在 classes 中查找）；`lower_project_with_modules(root, entry, csv)`；旧 `lower_project` 委托传空串 |
| `compiler/src/hir/link.jde` | `relink_class` 重定位接口槽条目的 function_index（`HirSlotEntry.module_name/function_index`） |
| `compiler/src/main.jde` | 解析 `--project-modules <csv>`；传给 ProjectSema / `lower_project_with_modules` |
| `compiler/src/bytecode/emitter.jde` | 类记录既有字段填充：flags（is_abstract=1 / is_interface=2）、traits（直接 uses 名）、interfaces（直接 implements 接口 class ref）；公开方法表跳过 abstract/explicit；追加接口槽条目；接口记录校验；抽象方法（function_index=-1）在抽象类中跳过函数体检查；抽象类 receiver 的方法调用（function_index=-1）按公开名动态分派；`iface_method` 调用（LOAD_METHOD 槽名 + CALL）；接口属性赋值/复合赋值（setter/getter 槽）；`is TraitName`（JO_HAS_TRAIT） |
| `runtime-native/tools/jadeer.c` | t4 项目模块扫描：仅当 stage1 镜像含新编译器 `--project-modules` 选项字面量时，递归列出 `--sema-root` 下全部 `.jde` 模块名（逗号分隔）并追加 `--project-modules <csv>`；旧种子/旧候选的 argv 不变。含 Windows/POSIX 目录枚举与 UTF-8 转换；RunCtx 释放。 |
| `compiler/fixtures/oop_*.jde`、`oop_project_*`、`oop_run_tests.py`、`oop_make_fixtures.py`、本报告 | 新增 t4 fixtures 与自测门禁 |

> 注：`parser/parser.jde`、`ast/dump.jde`、`ast/view.jde` 中的泛型/abstract/trait/interface 解析与
> AST 视图改动由 t2 完成；t4 未再改 parser（解析形状已满足 §2.4/§4.2/§4.7/§4.9）。

## 2. 关键设计

### 2.1 trait（§4.2–§4.6）
- trait 不进入类型/值命名空间，不产生 `TypeDef`；Sema 用 `SymbolKind.Trait` 的**全局注册表**
  `trait_symbols: Array[Symbol]`（项目模式由 `ProjectSema` 在任一 Sema 运行前用全部已解析模块的
  TraitDecl 预建骨架并交给每个 Sema 共享填充；单文件由本 Sema 自建）。`uses`/`is` 直接查该表。
- trait 成员按 trait 作用域 Sema 分析：`self` 静态类型是 trait 视图（`current_class` = trait 符号）；
  访问 trait 有效成员之外的成员/未声明名字报既有 `UnknownMember`（消息 `trait view has no member '<m>'`）；
  `super` 在 trait 内 `InvalidSuperUse`；`_init` → `InvalidConstructor`；无体方法 → `AbstractMethodNotAllowed`。
- uses 展开：按直接 uses 顺序递归展开（组合在前、自身声明在后），同一来源成员按 `origin_trait + origin_pos`
  去重（菱形只计一次）；目标自身声明优先（兼容跳过 trait 成员、不兼容 `TraitMemberConflict` @ trait 侧）；
  两个 trait 来源同名（即使签名相同）→ 后来源 `TraitMemberConflict`；trait 内自身冲突文案使用
  `... conflicts with the trait's own declaration`。
- 类合并（`merge_class_traits`，基类递归优先）：先自身优先，再两 trait 来源冲突，再与基类关系：
  - 基类同 static 性且同型字段 → 跳过 trait 字段（被继承字段遮蔽；警告可选，见 §5 限制）；
  - 基类方法 → trait 方法按 §3.7 重写兼容（兼容→作为本类成员覆盖继承方法，`super` 仍到基类方法）；
    不兼容 → `TraitMemberConflict` "trait method '<m>' is incompatible with the inherited method"；
  - 基类 const/enum/signal 等非字段成员 → `TraitMemberConflict` "trait member '<m>' conflicts with an inherited non-field member"；
    基类字段 vs trait 非字段 → 同类冲突；
  - 接受成员的 AST 节点写入 `ClassDecl.copied_members`（有效顺序），Lower 先于自身 members 发射：
    字段 slot 顺序、实例字段初始化器顺序、静态初始化器顺序均为 基类 → trait（展开序）→ 自身；
    `static var` 每使用类独立 static 槽；`const` 每个使用类复制（函数体内裸名可读）；
    `self` 调用按使用类实例虚分派（自己的兼容同名方法覆盖 trait 方法 → 钩子）。
- `expr is TraitName`：Sema 仅在右侧单段名不是可解析类型且 trait 表命中时置 `IsExpr.is_trait`；
  Lower 置 `HirIsExpr.is_trait`；emitter 发 `JO_HAS_TRAIT`（常量槽 trait 名字符串；`is not` 取反）。
  运行期只沿实际类→基类链的**直接** trait 表判断（传递 trait 不算，符合 `gr_is_trait`）。

### 2.2 abstract（§4.1）
- `abstract class` 仍是 Class 类型（`Symbol.is_abstract` / `HirClass.is_abstract`）；Parser 已由 t2 接受。
- 无体实例方法：抽象类内合法（`is_abstract=true`，无发射函数，签名保留）；普通类 → `AbstractMethodNotAllowed`；
  abstract 类中 static/`_init` 无体 → `InvalidAbstractMethod`（消息按 §7.2 B2）；抽象类重新声明继承的
  具体方法或非方法成员 → `InvalidAbstractMethod` "abstract method '<m>' cannot re-abstract an inherited concrete or non-method member"。
- 抽象类 `.new`（含泛型 `A[T].new`）→ `InstantiateAbstractClass` @ 类指定表达式 span（沿用 t2 已接好的检查）。
- 具体类：沿基类链收集仍为抽象的实例方法名，用 `find_member_inherited(class_sym, name)` 取最派生定义；
  仍 abstract 则每个未实现方法一条 `UnimplementedAbstractMethod` @ 类名 ident span（`add_error`，
  不被 (code,span) 去重合并；`ab_unimplemented_two` 需要两条相同元组）。
- `ab_trait_implements_abstract`：类自身 uses 复制来的具体 trait 方法在合并后成为最派生成员 → 实现成立；
  abstract 子类可延迟；`super._init` 泛型替换沿用 t2/t3 既有机制。

### 2.3 interface / implements（§4.7–§4.11）
- 接口是 `SymbolKind.Interface` / `TypeKind.Interface` 类型（可与类/枚举/泛型同级；可 import/export）。
  接口 `extends` 闭包：`interface_types` = 直接父接口实例化；Sema 做环（`InheritanceCycle` L2）、
  闭包内同名成员来自多个声明（含自身重声明父成员）→ `InterfaceMemberConflict` @ 该接口名字 ident span、
  同一原始接口多实例化 → `DuplicateInterface`。
- 类 `implements`：目标非接口 → `InvalidImplementedType` @ TypeExpr span；行内重复同应用 →
  `DuplicateInterface` "interface is listed more than once in this implements row" @ 后项 TypeExpr span；
  同原始接口不同实例化（行内或基类闭包）→ `DuplicateInterface` "interface is implemented with a different instantiation"；
  经基类/接口菱形到达的相同应用去重。
- 满足性（`check_interface_satisfaction`，具体类；抽象类跳过未满足但显式实现结构/签名照常检查）：
  对类实现闭包内每个接口自身声明的成员，按接口实例化实参 + 类级类型参数替换后逐项检查：
  - 方法：显式实现（C 自身或继承，最派生优先）→ 用接口方法兼容规则（参数个数/类型结构相同、返回协变、
    实现不得有自有类型参数、variadic 相同）；否则沿继承链找公开实例方法（含 trait 复制/继承）；缺失 →
    `InterfaceNotSatisfied` @ 类名 span；签名不符 → `InterfaceImplementationMismatch` @ 候选方法名 span；
    抽象方法不算具体实现。
  - 属性：同名公开实例字段（非 static/const，非 `_` 开头），类型结构完全相同；缺失 → `InterfaceNotSatisfied`；
    类型不符 → `InterfaceImplementationMismatch` `property '<p>' has an incompatible type for interface '<I>'`。
- 显式实现 `func IFoo.m(...)`：Sema 存入 `class_sym.explicit_methods`（不进公开成员表 ⇒ 类类型不可见
  `UnknownMember`，`super` 不解析显式实现）；校验 qualifier 必须在实现闭包中（`InvalidExplicitInterfaceImplementation`
  "interface '<X>' is not implemented by this class"）、方法必须由该接口**自己**声明、不得 static/无体；
  签名不符 → `InterfaceImplementationMismatch`（explicit 文案）。子类 `func I.m` 覆盖继承显式实现（最派生优先）。
  子类公开同名方法不会优先于继承显式实现（D-07 oracle quirk，不设门禁）。
- 类型关系：`Class(D)`→`Interface(I)` / `Interface(I)`→`Interface(J)` 可赋性、接口→`any`、可空、`is/as`
  沿用 t2 已接入 `is_assignable`/`iface_closure_matches`/`class_satisfies_interface`；接口 `.new()`/`I[T].new()`
  → `InstantiateInterface` @ 类指定表达式 span（`receiver_class_symbol` 现也识别接口名）。
- 接口属性名 `_` 前缀 → `InvalidInterfaceMember`；参数化接口方法的自有类型参数沿用 `TypeParamNotAllowed`。
- interface extends 非接口 → `InvalidInterfaceParent` @ TypeExpr span；implements 非接口 → `InvalidImplementedType`。

### 2.4 运行期表示与分派（§6.2–§6.5；无新 opcode/格式）
- `.jbc` 格式、记录布局、opcode 未变；只填既有 class record 字段：
  `flags`（bit0 is_abstract / bit1 is_interface）、`traits`（本类直接 uses 的 trait 名，有序）、
  `interfaces`（本类 implements 行直接列出的接口 class record 引用；接口记录则为 extends 的直接父接口记录）。
  接口记录 `flags=2`、`base=NULL`、fields/methods/statics=0。
- 接口方法槽（mangled）：`$iface$<接口规范名>$<方法名>`；属性访问器槽：
  `$iface$<接口规范名>$get$<属性>` / `$iface$<接口规范名>$set$<属性>`。
  接口规范名：单文件 = 源码名；项目模式 = `<module>::<Name>`（与类记录名一致；泛型实参擦除）。
  槽按**声明该成员的原始接口**命名（调用处静态类型是子接口/泛型父接口时也回查声明接口），
  子接口继承来的成员不会生成错误槽名。
- Lowerer 的 `build_interface_slots()` 为每个类（含抽象类、子类、trait 复制/继承结果的类）生成其实现闭包内
  全部接口方法与属性的槽条目（追加在类记录方法表公开方法之后）：
  - 方法槽指向：显式实现函数（内部名 `$impl$<iface>$<method>`，不在公开方法表/类类型调用不可见）；
    否则最派生公开实例方法函数（本类声明、trait 复制、继承覆盖后的实际实现；即使来自基类也在本类记录重新写槽）。
  - 属性槽指向合成的 getter/setter 函数：`LOAD_LOCAL 0; GET_FIELD slot; RET` /
    `LOAD_LOCAL 0; LOAD_LOCAL 1; SET_FIELD slot; RET`，`slot` 为该类最终 layout 中该公开实例字段的槽位
    （含继承字段前缀、trait 复制字段的实际槽），从而不同实现类不同字段布局均正确。
- 接口类型 receiver 的 Lowering：方法调用 → `HirCallExpr(kind="iface_method", method_name=槽名)`；
  属性读取 → getter 槽 `CALL 0`；属性赋值 → `HirIfacePropTarget` → setter 槽 `CALL 1`（普通赋值先 RHS 后 receiver，
  与既有字段赋值求值序一致）；`i.x += v` → receiver 求值一次 → getter → RHS → 运算 → setter。
- 抽象类类型的 receiver 方法调用仍用公开方法名 `LOAD_METHOD "m"` 动态分派（方法表目标可 `function_index=-1`，
  发射器不再要求静态函数存在；调用结果类型由 `HirMethod.return_type` 提供）。
- `is`/`as` 到接口沿用 `JO_IS_KIND`（VM 已按 `is_interface` + `j_class_implements` 闭包处理）；
  `is TraitName` 用 `JO_HAS_TRAIT`；非对象值均为 false。
- `check_class_layout`：接口记录须无 fields/methods/slot_entries 且无 base；抽象类中无函数体的方法条目跳过校验；
  `HirClass.methods` 中 `is_explicit` 的条目仍校验 owner/method metadata（函数名 `$impl$...`）。

### 2.5 项目模式 / trait 全局命名空间（§4.2/§5.5/§6.9）
- `ProjectSema` 改为“先全部 Lex/Parse，再按依赖完成序逐个 Sema”；`trait_symbols` 在任一 Sema 前由全部解析
  模块的 TraitDecl 建骨架并共享。
- `--project-modules <csv>`：native CLI 在项目模式下仅当 stage1 镜像含新编译器 `main.jde` 中的选项字面量
  `--project-modules` 时，递归扫描 `--sema-root` 下全部 `*.jde`（含子目录，点分模块名）并追加该选项；
  旧种子/旧候选镜像没有该字面量 ⇒ argv 逐字节不变（旧行为、旧字节不变）。编译器 `main.jde` 把它传给
  `ProjectSema.set_extra_modules_csv` / `lower_project_with_modules`。未 import 的 trait 声明模块因此被加载。
- HIR 项目导出：`hir_project_decl_kind` 增 `interface`（local_index 在 classes 中按规范名查找）；
  from-import 绑定的 kind `interface` 参与 `resolve_type_name` / `resolve_class_ref_name`。

## 3. 新增诊断码与消息（L1 对齐）

本批新码中 t4 实现并 L1 逐字/span 对齐的：`AbstractMethodNotAllowed`、`InvalidAbstractMethod`、
`UnimplementedAbstractMethod`、`InstantiateAbstractClass`、`UnknownTrait`、`TraitUseCycle`、`DuplicateTraitUse`、
`TraitMemberConflict`、`InvalidTraitUse`、`InterfaceMemberConflict`、`DuplicateInterface`、`InvalidInterfaceParent`、
`InvalidImplementedType`、`InvalidExplicitInterfaceImplementation`、`InterfaceNotSatisfied`、
`InterfaceImplementationMismatch`、`InstantiateInterface`、`InvalidInterfaceMember`。
复用既有码：`OverrideSignatureMismatch`、`DuplicateMember`、`InvalidConstructor`、`InvalidSuperUse`、`UnknownMember`、
`InheritanceCycle`、`InvalidBaseClass`、`TypeMismatch`、`TypeParamNotAllowed`、`UnsupportedExceptionClass` 等。
全部新诊断走 `add_generic_error` 去重（除 `UnimplementedAbstractMethod` 必须每方法一条而用 `add_error`），
未改动既有旧诊断的文案/span。候选镜像的 compare_native L1 逐项比较全绿（见 §4）。

## 4. 实测证据（命令 → 观测）

构建（VS dev 环境；cmake 位于 VS 安装目录）：
```
cmake --build runtime-native\out\build\x64-Debug --target jadeer jadeer-vm jadeer-jbc
  → exit 0（ninja: no work to do / 此前已重编 jadeer.c → 链接成功）
runtime\target\release\jadeer.exe check compiler\src → exit 0
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\fixtures\jbc_container_dict.jde -o C:\temp\jadeer_oop_smoke.jbc
  → exit 0；jadeer: built；4206 B
```
单 stage 候选（旧种子 → 当前源码，输出放 %TEMP%，未覆盖 build/selfhost）：
```
jadeer build compiler\src\main.jde --sema-root compiler\src -o %TEMP%\ga_t4_cand5.jbc --diagnostics-json %TEMP%\ga_t4_cand5.json
  → exit 0, ok=true, diagnostics 0；979644 B；SHA-256 1F148E11…C08480
jadeer-jbc validate %TEMP%\ga_t4_cand5.jbc → exit 0 (valid)
```
A 组探针（`--stage1 %TEMP%\ga_t4_cand5.jbc`）：
```
python docs\probes\generics_abstract\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 <cand>
  → native compare: 239 selected, 239 passed, 0 failed (match)
python ... --native-class reject_ok
  → native compare: 6 selected, 6 passed, 0 failed (reject_ok)
```
（含 abstract 21/21、trait+interface 85/85、generics_*、cross_module 全部、interactions 全部。）

B/C/D 组与回归：
```
python compiler\fixtures\oop_run_tests.py --native ...\jadeer.exe --stage1 <cand> --oracle runtime\target\release\jadeer.exe
  → oop fixtures: 136 passed, 0 failed（11 个正例含 2 个项目：run/stdout 对拍 oracle、build+validate、两次 build 字节相同；
    22 个负例：check --json exit4/ok=false/期望码、build 不写镜像；oracle 对负例均拒绝，exception 组合为 D-01 收窄 native 拒绝/oracle 接受）
python compiler\fixtures\gen_t3_legacy_regression.py --old-seed build\selfhost\stage1.jbc --candidate <cand>
  → legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed
    （旧正例候选 .jbc 与旧种子逐字节相同；旧负例 check JSON 文档完整相同且不写镜像；run exit/stdout 相同）
python compiler\fixtures\gen_t3_run_tests.py --stage1 <cand> → gen_t3 fixtures: 37 passed, 0 failed
python compiler\fixtures\gen_t2_run_tests.py --stage1 <cand> → gen_t2 fixtures: 37 passed, 0 failed
python tests\diagnostics_json\run_tests.py --mode vm --stage1 <cand> --vm ...\jadeer-vm.exe → 25/25 tests passed
python tests\diagnostics_json\run_tests.py --mode oracle → 25/25 tests passed
powershell -File scripts\test-jadeer-cli.ps1 -Jadeer ...\jadeer.exe -Vm ...\jadeer-vm.exe -Stage1 <cand> -SkipSlow
  → test-jadeer-cli: ALL 844 assertions passed
ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure → 100% tests passed, 0 failed out of 20
```
候选 `validate` exit 0；`.jbc` 格式版本/头/池记录/类记录布局/opcode 编码未改（新增字段仅填既有值）。

额外自洽（非 t4 门禁，供 t5/t9 参考）：用候选自身作为 stage1 再编译同一 `compiler/src`
（`JADEER_STAGE1=cand5 jadeer build compiler\src\main.jde --sema-root compiler\src -o %TEMP%\ga_t4_stageB.jbc`）
exit 0、ok=true、0 diagnostics，产出 **979,644 B**，SHA-256 与候选**完全相同**
（`1F148E…C08480`）——即旧种子→cand5→cand5 已达到 stageB==stageC 的单 stage 固定点。
（t4 只做单 stage 候选验证；build/selfhost 未被覆盖，正式三级重建仍由 t9 执行。）

## 5. 新增 fixtures 与契约矩阵对应

| fixture | 覆盖（矩阵/§） |
|---|---|
| `oop_abstract_basic.jde` | B4：抽象类/抽象方法声明、抽象子类重声明、具体子类实现、`super._init`、`Array[Abstract]` 动态分派、`is Abstract/Concrete`、抽象类 `var`/`_init` |
| `oop_abstract_generic.jde` | B4/B7：泛型抽象类 + 泛型抽象方法（自有类型参数）+ 泛型/具体子类重写替换 + `T: Repo[int]` 上界视图与调用替换（§4.12） |
| `oop_trait_basic.jde` | B5：字段/实例方法/static var/static func/const 复制、目标自身优先覆盖钩子（`who`/`call_who`）、传递组合（`Mid uses Base`）、两 trait 菱形去重、trait const 裸名、static 每类独立、trait 方法覆盖继承方法、`super` 跳过 trait 复制覆盖、trait `is`（直接 uses 真/传递 trait 为假）、`is` 基类 |
| `oop_trait_static_order.jde` | B12：trait static 初始化器先于自身 static；实例字段初始化顺序：基类字段 → trait 字段（uses 展开序：T → Own）→ 自身字段；const 复制；用全局 `mark()` 观察顺序 |
| `oop_interface_basic.jde` | B6/B11：接口声明、方法满足性、属性要求满足、接口类型调用/属性读改写、不同实现类不同字段布局的接口属性读/写/多态数组、`is/as` 类↔接口、for 循环动态分派 |
| `oop_interface_explicit.jde` | B6：显式实现、子类覆盖继承显式实现、公开方法满足、类类型/接口类型两种调用路径（显式仅接口可见） |
| `oop_interface_inherit.jde` | B6：接口多级继承、父接口赋值、接口→接口变量、接口属性跨继承写、`is`（含 any 源）、`any -> as 接口`、接口到父接口调用槽（声明接口回查） |
| `oop_interface_generic.jde` | B6/B7：泛型接口属性/方法实参替换、`Pair[A,B] extends Boxed[A]` 继承替换、泛型接口属性写、`any` 上 `is Boxed[int]/Boxed[String]` 擦除均为真、可空接口收窄、方法槽按声明接口 |
| `oop_interface_aug.jde` | §6.4：接口属性 `+=`/字符串 `+=`（receiver 求值一次 → getter → RHS → 运算 → setter）、经接口调用 bump 修改字段后再读 |
| `oop_generic_combos.jde` | B7/§4.12：泛型类 extends 泛型抽象类 + implements 泛型接口 + uses trait（trait 方法满足接口要求）、泛型字段同名 trait 字段、泛型类类型替换签名、抽象类作上界 |
| `oop_project_iface/` | C-03..C-06：import 接口并 implements、接口 extends 导入接口、显式实现导入接口、import 泛型接口并实现实例化、跨模块 `any is Boxed[int]` |
| `oop_project_trait/` | C-07/C-08/C-09：trait 全局命名空间（无需 import）、跨模块 trait 传递组合、泛型类 uses 导入模块 trait、`is TraitName` 跨模块、基类 uses 的 trait 继承 `is` |
| `oop_neg_*.jde`（22 个） | B2/B4/B5/B6/B10：`InstantiateAbstractClass`、`UnimplementedAbstractMethod`、`AbstractMethodNotAllowed`、`InvalidAbstractMethod`（static/reabstract）、`UnknownTrait`、`TraitMemberConflict`（两 trait/自身不兼容/基类非字段）、`TraitUseCycle`、`InvalidTraitUse`、`InterfaceNotSatisfied`、`InterfaceImplementationMismatch`、`InvalidExplicitInterfaceImplementation`（错方法/static）、`DuplicateInterface`、`InterfaceMemberConflict`、`InvalidInterfaceParent`、`InvalidImplementedType`、`InstantiateInterface`、`InvalidInterfaceMember`、异常类+trait → `UnsupportedExceptionClass`（D-01）；均验证 check exit4/ok=false 且 build 不写 `.jbc` |

## 6. 非目标 / 限制 / 未实现事项（供 t5/t8 关注）

- `TraitMemberShadowedByBase`（Warning，B9）：按契约 §4.4/§9.2 B5“接受 + 可选 warning”处理——同型继承字段遮蔽
  trait 字段时**跳过该 trait 字段并接受程序，不发出 warning 诊断**（当前诊断通道把 SemaDiagnostic 全部映射为
  error；未扩展 severity 以免影响旧回归/JSON 摘要语义）。这是本批唯一未发出的新码（warning）。
- trait 全局命名空间的“未 import 模块发现”依赖 native 统一 CLI（`jadeer build/check/run`）扫描 `--sema-root`
  并向新编译器追加 `--project-modules`；直接调用 `jadeer-vm stage1 ... --sema-root <dir>`（旧诊断脚本的直连
  VM 模式）不带该选项，此时只加载 import 图（旧行为不变）。仅新增 trait 的未导入模块在直连 VM 路径下不参与。
- 跨模块 trait：trait 成员体在其声明模块 Sema 中以 trait 作用域分析；成员签名在被引用时按 `ProjectSema`
  的模块完成序解析（通常声明模块在前）。若未 import 的 trait 声明模块在入口模块之后才 Sema，其成员签名会在
  使用模块的 Sema 上下文中解析（仅依赖内建/全局名时可解析）；声明模块私有类型出现在 trait 成员签名中的
  极端跨模块组合未在探针中覆盖，属已知限制。
- 非目标保持拒绝/既有行为：泛型 trait/文件级 trait（Parser L3）、trait enum（Parser L3）、接口默认方法体/
  const/static（Parser L3）、接口方法自有类型参数（`TypeParamNotAllowed` L3）、异常类泛型/抽象/trait/接口
  （`UnsupportedExceptionClass`，D-01）等。
- 接口属性经 `with`/异常等其它组合、默认参数/out/varargs 接口方法仍按非目标处理；显式接口实现带注解等
  非目标未扩展。
- `build_interface_slots` 对所有类（含抽象类）在可解析实现时生成槽；抽象类缺失实现不写该槽（不可实例化，
  具体子类必须补齐并有自己的槽条目）。

## 7. t12 返修（repair-round-2）：t8 F-1 / F-2 / F-3

inScope：`compiler/src/sema/sema.jde`、`compiler/src/parser/parser.jde`、`compiler/fixtures/`、
`docs/probes/generics_abstract/`、`docs/JADEER_GENERICS_ABSTRACT_CONTRACT.md`。

### 7.1 F-1（high）严格结构相等（含可空性）
- 新增 `same_structural_type(a, b)` / `same_type_args_structural`：递归比较 `is_nullable`、容器元素
  （Array/Set/Task/Dictionary key+value）、Tuple 分量与 variadic、函数参数/返回、泛型 type_args；
  `Unknown/Error` 仍为错误恢复占位（返回 true）；`same_nonnull` 原样保留（既有覆写路径不变）。
- 四处改用严格相等：
  1. `trait_member_compatible`：trait 字段/const 的类型（字段同 static 性且严格同型；const 严格同型同值）；
     方法改用新 `trait_signature_compatible`（规则同 §3.7 重写兼容，但参数类型用严格结构相等）→ 覆盖
     `tr_own_field_nullable_conflict`、`tr_own_method_nullable_conflict` 与 trait 对 trait 的情形；
  2. `merge_class_traits`：与基类字段的遮蔽/冲突判定严格同型（`int?` trait 字段不再静默遮蔽 `int` 基类字段）；
     与基类方法的兼容判定改用 `trait_signature_compatible`（`trait f(int?)` vs 基类 `f(int)` → `TraitMemberConflict`
     "trait method 'f' is incompatible with the inherited method"）；
  3. `iface_method_signature_compatible`：接口方法参数与实现参数严格结构相等（返回类型仍协变 `is_assignable`）；
  4. `check_interface_satisfaction`：接口属性要求与字段类型严格结构相等（替换后 `T?` vs `T` 拒绝）。
- 按 t8 requiredFix：既有类覆写 `override_signature_compatible` 的 `same_nonnull` 参数比较未改（不在本轮范围）。
- 新增 fixtures：`oop_neg_iface_nullable_property.jde`、`oop_neg_iface_nullable_param.jde`、
  `oop_neg_generic_nullable_property.jde`（x15 形态：`Cell[T]` 的 `var value: T?` 实现 `Boxed[T]` 的 `var value: T`）、
  `oop_neg_trait_nullable_field_conflict.jde`、`oop_neg_trait_nullable_method_conflict.jde`、
  `oop_neg_trait_base_nullable_conflict.jde`；正例 `oop_interface_nullable_ok.jde`（接口属性 `int?` 与实现字段
  `int?` 严格同型：读 null、写 5 后读 5）。

### 7.2 F-2（medium）trait 分析期 `current_decl_pos`
- `analyze_trait_decl` 保存/恢复 `current_decl_pos`，并设为该 TraitDecl 在 `module.decls` 中的下标
  （按名字在本模块 decls 中查得）；`evaluate_class_const(tsym, cms, cie, trait_decl_pos)` 同样使用该下标
  （trait const 初始化器引用先声明的模块 const 不再误报 ForwardReference）。
- `prepare_traits` 的成员体分析循环改为下标遍历并在调用前后保存/恢复 `current_decl_pos`。
- 新 fixture：`oop_trait_module_const_init.jde`（`const M: int = 5; var G: int = 7` 先于 trait；trait 字段
  `a = M`、`b = G + M`、`c = bump()` → 5 / 12 / 1，与 oracle 一致）。

### 7.3 F-3（low）头部子句顺序：`uses` 先于 `extends`
- `parser.jde` 的 `parse_class_after_keyword` 增加 `saw_uses` 标志：`uses` 分支置 true；`extends` 分支的
  顺序检查加入 `saw_uses` → 触发既有 `MisplacedHeaderClause`（L3 拒绝）。旧合法顺序（extends → uses* →
  implements → members）不受影响。
- 新 fixture：`oop_neg_uses_before_extends.jde`（`uses T` 在 `extends B` 之前 → check --json exit 4，
  parse 诊断 `MisplacedHeaderClause`，不写 `.jbc`）。

### 7.4 语料增补（docs/probes/generics_abstract；t12 合同允许的 scope）
- `corpus_oop.py` 追加 6 条 oracle 实测探针并重新生成 `cases.json`：
  `in_wrong_property_type_nullable`（L1，x15 形态 T? vs T）、`in_wrong_param_type_nullable`（L1）、
  `tr_own_field_nullable_conflict`（L1）、`tr_own_method_nullable_conflict`（L1）、
  `tr_field_init_module_const`（run，输出 5）、`tr_uses_before_extends`（L3）。
- 探针总数 266→272：`match` 252、`reject_ok` 6、`info` 14；level L1 63、L2 35、L3 25、无 149；
  oracle 接受 146、拒绝 126。合同 §11 追加 E-02，§1/§9/§12/README 的当前计数同步更新
  （E-01 与 §12.6 的 t10 历史记录保持原值）。

### 7.5 t12 候选与实测（单 stage，%TEMP%\\ga_t12_cand1.jbc）
- 旧种子 `build/selfhost/stage1.jbc` 编译当前 `compiler/src`：exit 0、ok=true、0 diagnostics；
  **989,213 B**，SHA-256 `313183F2452D53B2717A18AB82231620A3FFB7B7B00561D48D751F29BCE19659`；
  `jadeer-jbc validate` exit 0。
- `compare_native.py`（`--stage1 %TEMP%\\ga_t12_cand1.jbc`）：**match 252/252 passed**、**reject_ok 6/6 passed**
  （含新增 6 条；`in_wrong_property_type_nullable` 等 L1 message/span 逐项一致）。
- `oop_run_tests.py --oracle ...`：**172 passed, 0 failed**（新增 1 正例 + 7 负例含 parse 级；全部 oracle 对拍/拒绝）。
- `gen_cases.py --check` → `measure check: 272 cases, 0 differ`；`run_probes.py` → `oracle probes: 272 run, 272 passed, 0 failed`。
- 回归：`gen_t3_legacy_regression.py` 124/124（旧正例 .jbc 逐字节相同）；`gen_t3_run_tests.py` 37/37；
  `gen_t2_run_tests.py` 46/46（t10/t11 增补后）；`tests/diagnostics_json` --mode vm 25/25、--mode oracle 25/25；
  `test-jadeer-cli.ps1 -SkipSlow` 844 assertions；`ctest` 20/20；cmake 三目标 exit 0；oracle check compiler/src exit 0；
  verify smoke build `jbc_container_dict.jde` → 4206 B exit 0。
- 自洽：`JADEER_STAGE1=%TEMP%\\ga_t12_cand1.jbc jadeer build compiler\\src\\main.jde --sema-root compiler\\src`
  exit 0，产出 **989,213 B / SHA `313183F2…9659`**，与候选逐字节相同（stageB==stageC）。
- 说明：class 覆写路径 `override_signature_compatible` 的可空参数比较保持 t2 的 `same_nonnull` 行为（t8 requiredFix
  明确保留，不在 t12 修复范围）；trait/接口的所有“结构完全相同”判定已改为严格结构相等。

## 8. t16 返修（t13 review medium）：trait 同名 const 兼容判定的求值顺序

### 8.1 问题与根因
`trait T: const K: int = 3` + `class C: uses T; const K: int = 3`（同名同型同值）被 native
误报 `TraitMemberConflict@trait const name`，oracle 接受并输出 3。根因：`ensure_traits_merged`
（`prepare_classes`）在 `analyze_decls` 的类 const 求值之前运行；合并时类自身 const 的 `const_value`
为 null，`const_values_equal(cand.const_value, own.const_value)` 为假 → 误判不兼容。trait 间的 const
合并（`resolve_trait_members`）也早于 `analyze_trait_decl` 的 trait const 求值，同样无法比较值。

### 8.2 修复（compiler/src/sema/sema.jde）
- 新增 `TraitConstCheck`（owner_name / owner_is_trait / member_name / origin_trait / cand_span）与
  `Sema.pending_trait_const_checks`；`analyze()` 在 `analyze_decls()` 之后调用
  `finalize_pending_trait_const_checks()`。
- `const_compat_deferred(cand, own)`：双方均为 const、static 相同、类型严格相同（`same_structural_type`），
  但任一方尚未求值（`const_state != 2`）→ 返回 true。
- `resolve_trait_members`（trait 自身 const vs 用入 trait 的 const）与 `merge_class_traits`
  （类自身 const vs trait const）命中该情形时：登记待复核并跳过 trait 成员（自身 const 优先，成员表/layout
  与“同值兼容”路径一致；不产生即时冲突诊断）。
- `finalize_pending_trait_const_checks()`：按 owner（class 或 trait）名取回符号，按 origin_trait 取回
  源 trait 的 const；双方 `const_state == 2` 时用结构化 `const_values_equal` 比较：
  - 相同 → 兼容，无诊断（t13 repro 输出 3）；
  - 不同 → `TraitMemberConflict`，span = trait 成员声明名 ident；消息：类自身 →
    `trait member '<m>' conflicts with the class's own declaration`；trait 组合 →
    `trait member '<m>' conflicts with the trait's own declaration`（与 §7.2 B8 模板一致）。
- 类型不同（或非 const/static 不同）仍在合并阶段立即报 `TraitMemberConflict`（不进入待复核）。
- 既有 `same_nonnull`/覆写路径未动；`trait_member_compatible` 的已求值 const 路径仍使用
  `const_values_equal`。

### 8.3 契约裁定与 errata（oracle 更宽松）
- oracle 实测（`%TEMP%\\ga_t16_oracle.py`，2026-12-22）：同名同型时 **oracle 只比类型、不比常量值**——
  类自身 `const K: int = 4` 覆盖 trait `const K: int = 3` 被接受并输出 4；trait 组合
  `trait B: uses A; const K: int = 4`（A.K=3）同样接受并输出 4。
- 按 t16 任务默认：**遵循契约 §4.4**“const：类型相同且常量值相同（结构化常量值）”——同值兼容 / 异值
  `TraitMemberConflict`。已在契约 §1.3 登记 **D-15**（oracle 更宽松、native 按契约拒绝）并在 §11 登记
  **E-03**；新增 2 条 `reject_ok` 探针（oracle 接受、native 必须拒绝）与 2 条 match 正例、1 条 L1 类型冲突探针。

### 8.4 新增 fixtures / 探针
- fixtures（`compiler/fixtures/`，已加入 `oop_run_tests.py`）：
  - `oop_trait_const_same_ok.jde`（正例，类自身 const K=3 vs trait K=3 → 3）
  - `oop_trait_uses_const_same_ok.jde`（正例，trait 组合 B uses A，自身 K=3 vs A.K=3 → 3）
  - `oop_neg_trait_const_diff_conflict.jde`（负例：类自身 K=4 vs trait K=3 → TraitMemberConflict@2:11；
    `ORACLE_ACCEPTS` 登记：oracle 接受、native 按 D-15 拒绝）
  - `oop_neg_trait_uses_const_diff_conflict.jde`（负例：trait 组合异值 → TraitMemberConflict@2:11；同上）
  - `oop_neg_trait_const_type_conflict.jde`（负例：类自身 K:String vs trait K:int → TraitMemberConflict@2:11；
    oracle 同样拒绝）
- 探针（`docs/probes/generics_abstract/corpus_oop.py`，已重新 oracle 实测生成 `cases.json`）：
  `tr_own_const_same_value_ok`（match run 3）、`tr_uses_const_same_value_ok`（match run 3）、
  `tr_own_const_type_conflict`（L1 TraitMemberConflict）、`tr_own_const_diff_value_v1_conflict`（reject_ok）、
  `tr_uses_const_diff_value_v1_conflict`（reject_ok）。
- 计数 272→277：`match` 255、`reject_ok` 8、`info` 14；L1 64、L2 35、L3 25、无 153；
  oracle 接受 150、拒绝 127。契约 §1.3 D-15、§1.5、§9.1、§11 E-03、§12.8、§14 与 probes README 同步更新。

### 8.5 t16 候选与实测（`%TEMP%\\ga_t16_cand1.jbc`）
- 旧种子 `build/selfhost/stage1.jbc` 编译当前 `compiler/src`：exit 0、ok=true、0 diagnostics；
  **991,862 B**，SHA-256 `FE6C7E6B6B86D6C5D6430DE3665B5413D149B6386CE517970A6F06AD0C6DE686`；
  `jadeer-jbc validate` exit 0。
- `compare_native.py --stage1 %TEMP%\\ga_t16_cand1.jbc`：**match 255/255 passed**、**reject_ok 8/8 passed**。
- `gen_cases.py --check` → `measure check: 277 cases, 0 differ`；`run_probes.py` → `oracle probes: 277 run, 277 passed, 0 failed`。
- `oop_run_tests.py --oracle ...`：**192 passed, 0 failed**（新增 2 正例 + 3 负例）。
- 回归：`gen_t3_legacy_regression.py` 124/124（旧正例 .jbc 逐字节相同）；`gen_t3_run_tests.py` 37/37；
  `gen_t2_run_tests.py` 46/46；`tests/diagnostics_json` vm 25/25、oracle 25/25；`test-jadeer-cli.ps1 -SkipSlow`
  844 assertions passed（第一次运行有 1 条“usage errors leave no jadeer-* temp entries”环境性瞬态失败，重跑同一命令全过）；
  `ctest` 20/20；verify 三命令：oracle check compiler/src exit 0、cmake 三目标 exit 0（no work）、smoke build
  `jbc_container_dict.jde` → 4206 B exit 0。
- 自洽：`JADEER_STAGE1=%TEMP%\\ga_t16_cand1.jbc jadeer build compiler\\src\\main.jde --sema-root compiler\\src`
  exit 0，产出 **991,862 B / SHA `FE6C7E6B…E686`**，与候选逐字节相同（stageB==stageC）。
- t13 repro 实测：native `run` exit 0、stdout `3`、stderr 空；异值 class K=4/trait K=3 → check exit 4
  `TraitMemberConflict@2:11`（按 D-15 契约从严）；trait 组合异值同样 `TraitMemberConflict@2:11`。


