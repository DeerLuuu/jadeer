# t2 实现报告：模式匹配 `match` / `case` 前端（Parser/AST/Sema/HIR/lowering/link）

任务：t2（match-frontend-dev）。范围：`compiler/src/**`（lexer 已就绪的 Match/Case token 不动；parser/AST/dump/view/Sema/HIR/lowering/link/diagnostics）与
`compiler/fixtures/**` 新增 `match_t2_*` fixtures/测试/本报告。**未修改** `compiler/src/bytecode/emitter.jde`、
`runtime-native/**`、`runtime/**`（Rust oracle）、`docs/**`、`scripts/**`、`build/**`。
契约：`docs/JADEER_MATCH_CASE_CONTRACT.md`（v1 冻结，§2–§5、§7、§8）。

## 1. 结论（t2 前端）

- 按契约实现 `match` 语句、`case` 臂、全部 v1 模式（wildcard / capture / literal / enum member / OR / as /
  array+`*rest` / fixed-tuple / map+`**rest` / class fields / 空 class 类型测试 / 接口 `I()` / 任意嵌套）、
  guard、臂体 suite；Parser/AST dump/view/Sema/HIR lowering/link/dump 全部接通。
- **oracle 探针前端门禁全绿**（候选 = 旧种子编译当前 `compiler/src` 的单 stage 镜像）：
  - L1 **63/63**、L2 **17/17**、L3 **33/33**（`compare_native.py --level L1 --level L2 --level L3` → 113 selected, 113 passed）；
  - `reject_ok` **2/2**（`pat36` D-05、`ng01` D-04）；
  - oracle 接受的 `check` 探针 **2/2**（`sem40`、`sem42`，走完整 emit 管线；t2 未改 emitter，`HirMatchStmt` 被旧 emitter
    的 `emit_stmt` 跳过、不报错，属 t3 范围）；
  - `legacy_smoke` **4/4**（旧行为无回归）。
- oracle 接受的 `run` 探针在 t2 阶段仍失败，原因是 **t3 的 emitter 尚未发射 `HirMatchStmt`**（match 被跳过：stdout 为空、
  部分运行期 exit 5）。全量 `compare_native.py`：255 selected, 121 passed, 134 failed——失败全部是 run 探针。
  其中 `syn41_match_inside_try` 在编译期额外撞到**既有 emitter 限制**（`print(e)` 的实参静态类型是 `Exception`，
  旧 emitter 报 `EmitError: print argument type 'Exception' is not supported by dynamic print`；t2 未改 emitter，
  无 match 的同形程序同样失败）。这是交给 t3 的提示（见 §8），不是本批 Sema 问题。
- 新增 fixtures：**76/76 PASS**（8 个单文件正例 + 4 个项目正例；62 个单文件负例 = L1 28 + L2 11 + reject_ok 4 + L3 19；2 个项目负例）。
- 旧行为回归：`gen_t3_legacy_regression.py`（旧种子 vs 候选）**124/124 PASS**（116 个顶层旧 fixture + 8 个项目目录的逐字节
  `.jbc` / 诊断 JSON / run 输出）；旧批次 native 对拍 `call_syntax` 263/263、`generics_abstract` 255/255、`exceptions` 199/199。
- bootstrap-safe：旧种子 `build/selfhost/stage1.jbc`（1,101,498 B，SHA-256 `CC5973CF…BB1941`）成功编译当前 `compiler/src`
  → 候选 `C:\temp\mc-candidate.jbc`（1,184,835 B，SHA-256 `CC5D5B52…98B0D2`），`jadeer-jbc validate` exit 0；
  `compiler/src` 自身不含 `match`/`case` 语句（只用既有语言子集）。
- 契约 Verify 两条命令均通过（见 §6）。

## 2. 改动文件清单（in-scope）

| 文件 | 改动摘要 |
|---|---|
| `compiler/src/ast/ast.jde` | 新增 `Pattern` 及 9 个子类（`WildcardPattern`/`CapturePattern`/`LiteralPattern`/`EnumPattern`/`OrPattern`/`AsPattern`/`ArrayPattern`/`MapPattern`/`ClassPattern`/`ErrorPattern`）、`MapPatternEntry`、`ClassPatternField`、`MatchArm`、`MatchStmt`；模式上的 Sema→Lower 标注字段（见 §3.1）。 |
| `compiler/src/parser/parser.jde` | `parse_stmt` 接入 `match`；新增 `parse_match_stmt`/`parse_match_arm`/`parse_match_arm_suite`/`parse_pattern`/`parse_primary_pattern`/`parse_class_pattern`/`parse_array_pattern`/`parse_map_pattern`。suite 强制缩进块；错误恢复保证不死循环。 |
| `compiler/src/ast/dump.jde` | 新增 `dump_pattern`/`dump_match_arm` + `MatchStmt` 分支；旧节点文本不变。 |
| `compiler/src/ast/view.jde` | 新增 `pattern_node`/`match_arm_node` + `MatchStmt` 分支（HTML AST 视图）。 |
| `compiler/src/sema/sema.jde` | `check_match_stmt`（模式→绑定→guard→臂体，逐臂流状态重置/join）；`check_pattern`/`check_pattern_inner` 全部模式规则与绑定收集；穷尽性/不可达（oracle `checker_match.rs` 逐条）；`EnumPatternResolution`、`PatternBindingInfo`；D-04 别名枚举检测、D-05 只读绑定；`sort_pos` 排序键；模块别名表；§7 全部诊断码；`K.A` 别名枚举表达式解析修复（cm08）。 |
| `compiler/src/diagnostics/json.jde` | `JsonDiagnostic.has_order/order_pos` + `jd_from_sema` 复制 `SemaDiagnostic.sort_pos`；`jd_less` 先比较排序位置（默认 span.start；deferred match 诊断为 match 语句末尾），再按原键。旧诊断键等价（span.start 单调）。 |
| `compiler/src/hir/hir.jde` | 新增 `HirPattern` 及 `HirWildcardPattern`/`HirBindingPattern`/`HirLiteralPattern`/`HirNullPattern`/`HirEnumPattern`/`HirOrPattern`/`HirAsPattern`/`HirArrayPattern`/`HirMapPatternEntry`/`HirMapPattern`/`HirClassPatternField`/`HirClassPattern`、`HirMatchArm`、`HirMatchStmt`；`HirLocal.kind`。 |
| `compiler/src/hir/lower.jde` | `lower_match_stmt`/`lower_pattern`/`pattern_binding_local`；`lower_stmt` 的 Match 分支；`erase_stmt_tree` 处理 Match（泛型擦除）；OR 分支按名字共享局部槽。 |
| `compiler/src/hir/link.jde` | `relink_pattern`（enum/class/interface 下标按 module 重定位到合并程序）+ `relink_match_stmt` + `relink_stmt` 分支。 |
| `compiler/src/hir/dump.jde` | `dump_hir_pattern`/`dump_hir_match_arm` + Match 分支；`HirLocal` 仅 `kind != ""` 时追加 `kind="match"`（旧 dump 文本不变）。 |
| `compiler/fixtures/gen_t3_legacy_regression.py` | `NEW_PREFIXES` 追加 `match_t2_`、`match_t3_`（新语法 fixtures 不当作旧 fixture 比较）。 |
| `compiler/fixtures/match_t2_*` | 新增 fixtures、`match_t2_run_tests.py`、本报告（见 §5）。 |

未改动 `compiler/src/bytecode/emitter.jde`、`runtime-native/**`、`runtime/**`、`docs/**`、`scripts/**`、`build/**`。

## 3. 契约接口映射（实际字段）

### 3.1 AST（`ast/ast.jde`）

```
MatchStmt extends Stmt:   subject: Expr?; arms: Array[MatchArm]; span
MatchArm:                 pattern: Pattern; guard: Expr?; body: Block; span   # span = case 关键字 → 臂体末 token
Pattern (base):           span; sema_type: String; bind_type: String          # Sema 标注（不进入 dump）
WildcardPattern:          （`_`）
CapturePattern:           name: Ident
LiteralPattern:           kind("int"|"float"|"String"|"bool"|"null"); radix/digits/raw/float_value/string_value/bool_value
EnumPattern:              path: NamePath; enum_type: String; resolved_member_index: int   # 后两者 Sema 填
OrPattern:                branches: Array[Pattern]
AsPattern:                inner: Pattern?; name: Ident
ArrayPattern:             elems: Array[Pattern]; has_rest: bool; rest: Ident; rest_type: String
MapPatternEntry:          key: String; key_span: Span; value: Pattern?; span
MapPattern:               entries: Array[MapPatternEntry]; has_rest: bool; rest: Ident; rest_type: String
ClassPatternField:        name: Ident; pattern: Pattern?; span
ClassPattern:             path: NamePath; fields: Array[ClassPatternField]; head_span: Span;
                          head_type: String; is_interface: bool                # 后两者 Sema 填
ErrorPattern:             （恢复占位）
```

Sema 标注语义（供 lowering，不进入 AST dump）：
`sema_type` = 该模式所匹配值的**擦除后语义类型文本**（`any` / `Array[int]` / `Tuple[int, String]` /
`Dictionary[String, int]` / `int?` / `C?` / 项目模式规范名 `lib::C` 等；无上界 T → `any`，有界 T → 上界文本）；
`bind_type` = capture/as 的绑定类型文本；`rest_type` = `*rest`/`**rest` 绑定类型文本；
`head_type` = 类/接口头的规范名；`is_interface` = 接口头；`enum_type` = 枚举规范名；`resolved_member_index` = 成员下标。

### 3.2 Sema 结果（`sema/sema.jde`）

- `PatternBindingInfo { name, ty: SemaType, span }`：每臂绑定表（首次出现顺序；OR 合并后的集合）；
  `EnumPatternResolution { resolved, enum_sym, enum_type, enum_orig_name, member_name, member_index }`。
- 每条臂声明独立 `Scope` 并插入 `Symbol(kind=Variable, type=绑定类型, span=标识符 span)`，置
  `Symbol.is_match_binding = true`（D-05 只读拒绝用）；进入 guard/body 前 `flow_add_assigned` + `flow_remove_narrow`。
- 枚举成员模式在 Sema 解析为 `(EnumPattern.enum_type 规范名, resolved_member_index)`；类/接口头解析为
  `(ClassPattern.head_type 规范名, is_interface)`，字段类型用 `member_type_for_receiver` 做泛型基类实例化代入。
- 诊断排序：`SemaDiagnostic.sort_pos`（-1 = 用 span.start；`MatchNotExhaustive`/`UnreachableMatchArm` = `MatchStmt.span.end`）。
  `diagnostics/json.jde` 的 `JsonDiagnostic.order_pos` 排序先于原 span 键 → 与 oracle
  `diagnostic_order_position` 一致（臂内诊断在源位置，先于 deferred 的 MatchNotExhaustive，再按臂顺序的 Unreachable）。
- 穷尽性/不可达完全按 oracle `checker_match.rs`：`pattern_is_irrefutable`（Wildcard/Capture；Or 任一分支；As 内层；
  空 Map 且 view(S)=Dictionary[String,_]）、`match_is_exhaustive`（先不可反驳；否则 `pattern_inner(view(S)) == Enum(E)`
  的全部成员 index 覆盖 + nullable 时顶层 null；guarded arm 不计）；U1（第一个无守卫不可反驳臂之后的全部臂）；
  U2（所有主题都跑：无守卫臂顶层 enum 成员集合与 covered 有交集 → unreachable；guarded 跳过）。
- `void` 主题：每臂 `PatternTypeMismatch` "a match subject of type void has no value to match"（span=该臂 pattern），
  仍以 `Error` 主题做模式检查（绑定仍收集），不做穷尽/不可达；`Error` 主题同理但不发 void 文案。

### 3.3 HIR / lowering / link（冻结最小接口的**实际字段**，t3 emitter 直接消费）

```
HirMatchStmt extends HirStmt:   span; subject: HirExpr?; arms: Array[HirMatchArm]      # arms ≥ 1（源码顺序）
HirMatchArm:                    span（整条 arm：case→臂体末）; pattern: HirPattern;
                                guard: HirExpr?（null=无守卫）; body: HirBlock
HirPattern (base):              span; type_name; tag
HirWildcardPattern:             tag="wildcard"
HirBindingPattern:              tag="binding"; local_index; name
HirLiteralPattern:              tag="literal"; lit_kind("int"|"float"|"String"|"bool");
                                int_radix; int_digits; int_raw; float_value; float_raw;
                                string_value; string_raw; bool_value
HirNullPattern:                 tag="null"
HirEnumPattern:                 tag="enum"; enum_index; enum_name; enum_module; enum_symbol_id;
                                member_index; member_name
HirOrPattern:                   tag="or"; branches: Array[HirPattern]
HirAsPattern:                   tag="as"; inner: HirPattern?; local_index; name
HirArrayPattern:                tag="array"; elems: Array[HirPattern]; has_rest: bool;
                                rest_local; rest_name
HirMapPattern:                  tag="map"; entries: Array[HirMapPatternEntry]; has_rest: bool;
                                rest_local; rest_name
HirMapPatternEntry:             key: String（已解码字面量）; pattern: HirPattern?
HirClassPattern:                tag="class"|"interface"; class_index; class_name; class_module;
                                class_symbol_id; is_interface: bool; fields: Array[HirClassPatternField]
HirClassPatternField:           slot; name; type_name; pattern: HirPattern?
```

要点（t3 请按此发射）：

- **`HirPattern.type_name`** 是该位置被匹配值的**静态类型文本**（Sema `semantic_type_text`，擦除后）：
  `"any"` 时需要运行期 kind/tag 测试；`"Array[...]"`/`"Tuple[...]"`/`"Dictionary[String, ...]"` 静态已知；
  保留 nullable（`"int?"`/`"C?"` 等）。子模式各自带有自己的 `type_name`（数组元素、字典值、类字段等）。
  无上界类型参数 → `"any"`；有界 → 上界文本；项目模式类/接口/枚举为规范名 `module::Name`。
- **`tag`** 是总分派标签（`"wildcard"|"binding"|"literal"|"null"|"enum"|"or"|"as"|"array"|"map"|"class"|"interface"`）。
- **枚举**：`enum_index` 是 `program.enums` 下标（项目模式下 lowering 为模块内下标，`link` 后为合并下标）；
  `member_index` 是 `program.enums[enum_index].members` 的 0-based 下标（不随 link 变）；
  `enum_module`/`enum_symbol_id` 仅用于 link/诊断。emitter 用 `(enum_index, member_index)` 定位 `enum_member_refs`。
- **类/接口**：`class_index` 是 `program.classes` 下标（接口记录也在这里，`is_interface=true`）；`link` 后为合并下标。
  `HirClassPatternField.slot` 是**绝对实例字段槽**（含继承前缀；`JO_GET_FIELD` 操作数）；
  `field.type_name` 是字段子模式的静态类型文本（泛型基类字段已代入）。字段按**模式源码顺序**。
- **绑定槽**：`HirBindingPattern.local_index`、`HirAsPattern.local_index`、`HirArrayPattern.rest_local`、
  `HirMapPattern.rest_local` 都是所属 `HirFunction.locals` 的下标。新局部 `HirLocal.kind = "match"`、
  `is_const = true`；每条 arm 的绑定是不同槽（同名不同槽）；同一 arm 的 OR 各分支按名字**共享同一槽**。
  局部在 lowering pattern 时预分配（先于 guard/body 表达式 lowering），因此 guard/body 的 `NameExpr` 解析到它们。
  `HirLocal.index = len(fn.locals)` 递增，emitter 的 `local_count = locals + temps` 既有逻辑覆盖。
- **数组/映射 rest**：`has_rest` 为真时才有效；rest 槽已含在 locals 中；`rest_name` 仅展示。
- **默认行为 / join / fallthrough**：HIR 不表达 match 的结果值/临时槽/join/next 标签——按契约 §2.6(c) 由 emitter
  自行 `alloc_temp_local()`（subject 只求值一次）与标签管理；`arms` 顺序即源码顺序，臂体正常结束落 `end`，
  不存在隐式 fallthrough 到下一臂（语义由 emitter 按 §6.2 发射）。
- **span**：`HirPattern.span` 供 rest 上限错误等使用；`HirMatchArm.span` 是整条 arm 的自然 span（可跨行）。
  `HirMatchStmt.span` 是整个 match 语句 span。
- **link**：`hir/link.jde` 的 `relink_pattern` 重定位 `HirEnumPattern.enum_index`（按 `enum_module`）、
  `HirClassPattern.class_index`（按 `class_module`）；`relink_match_stmt` 重定位 subject/guard/臂体里的表达式与
  arm 内嵌套 match。单文件模式不调用 link。
- **不变式（构造保证 + fixtures/HIR dump 验证）**：arms ≥ 1（仅在无 parse 错误时 lowering）；模式引用合法；
  每个绑定 local 恰在一个 arm 的模式位置定义（OR 各分支同名共享槽）；OR 分支同名同类型（Sema 已诊断）；
  class 字段槽在头类布局内（`find_field_in_hierarchy`）；enum/member 下标由 Sema 解析的规范名再查 HIR 表。
  自举 HIR 没有 validate 段；未新增运行期校验。

### 3.4 Sema → Lower 的特别口径

- **D-04**（`ng01`）：`enum_has_alias_values` 在预声明枚举时按隐式递增值/显式整数常量（支持整数字面量、正负号、
  位运算、四则常量表达式、引用先前成员）检测底层值重复；写入 `Symbol.enum_alias_values`（导入符号克隆保留）。
  一旦枚举成员模式解析到该枚举 → `PatternTypeMismatch`（message 含 `alias`）。oracle 接受的别名 quirk 在 native 被拒。
- **D-05**（`pat36`）：`Symbol.is_match_binding` → 赋值/复合赋值 `AssignToConst`（span=目标标识符）；
  `out` 实参同理（`analyze_out_lvalue` 直接报 `AssignToConst` + hard_error，不再补 `InvalidOutArgument`）。
- **D-06**：接口模式分支 `check_pattern_inner` 返回**接口类型**作为匹配类型 → `as` 绑定静态类型 = 接口类型
  （`pat77`/`ix31` 可调用接口方法；`ix14` native 可运行）。
- **L2 复用码**：`UndefinedName`/`UnknownMember`（路径首段未解析 → 首段 span；其余失败 → 末段 span）/
  `UnknownType`/`ReservedName`（`as _` / `*_` / `**_` 的 oracle 文案）/`TypeArgumentCount`/`InvalidOperator`/
  `MissingReturn`/`UnassignedLocal`/`BreakOutsideLoop`（match 臂内 `loop_depth==0` 的 break；match 外旧码
  `InvalidBreak` 保持不变；continue 同理，新臂内码 `ContinueOutsideLoop`）。
- **cm08 修复**：表达式位置 `K.A`（`from lib import Kind as K`）此前 `check_member` 按 `obj_t.name("Kind")`
  找不到别名符号 → `UnknownMember`；现 fallback 扫描顶层枚举符号的 `type.name`。旧程序行为不变（有前缀
  回归 124/124 + 三个旧批次对拍全绿）。
- **别名导入安全标注**：`match_annotation_text`（`sema.jde`）是 `semantic_type_text` 的递归版本：Class/Interface/Enum
  按实体符号的 `module_name` 归一（修 `from lib import Point as P` 时把 `P` 的绑定类型写成当前模块 `main::Point`
  的问题，实际应为 `lib::Point`）；容器元素/字典键值/Tuple 分量递归；内置异常类保持裸名；擦除泛型实参；保留 nullable。
  用于 `Pattern.sema_type/bind_type/rest_type` 标注（HIR `type_name` 与绑定局部类型经此生成）；`head_type`/`enum_type`
  仍用 `canonical_entity_name`。`match_t2_project_alias_pos` 含 `P(x = 4) as whole` 覆盖绑定类型标注
  （HIR `Local`/`AsPattern` 链路的类型文本应为 `lib::Point`）。注意：别名导入类的**成员访问**（`whole.x`）
  仍受既有 `lookup_class_symbol` 仅对异常类回退的限制（非本批引入、不在探针门禁内；本批未扩大该接受面）。

## 4. 诊断实现对照（§7）

### 4.1 新增 8 码（全部 Error，phase=sema；L1 全量 63 探针逐 code/message/span/顺序一致）

| code | message（逐字） | span | 实现位置 |
|---|---|---|---|
| `MatchNotExhaustive` | `match statement is not exhaustive` | subject 表达式 span（排序位置=match 语句 end） | `check_match_stmt` |
| `UnreachableMatchArm` | `match arm is unreachable` | 整条 arm 自然 span（排序位置=match 语句 end） | `check_match_stmt` |
| `PatternTypeMismatch` | `literal pattern cannot match the subject type` | 字面量 pattern span | `check_pattern_inner` Literal |
| | `enum member pattern does not match the subject enum` | 枚举路径 pattern span | Enum |
| | `a fixed-length tuple cannot be matched with a rest pattern` | rest 标识符 span | Array/Tuple |
| | `sequence pattern length does not match the tuple type` | 整个数组 pattern span | Array/Tuple |
| | `a variadic tuple cannot be matched by a sequence pattern` | 整个数组 pattern span | Array/Tuple |
| | `sequence pattern requires an Array or fixed-length Tuple subject` | 整个数组 pattern span | Array |
| | `map pattern requires a Dictionary[String, V] subject` | 整个映射 pattern span | Map |
| | `duplicate map pattern key '<key>'` | 重复的 key 字符串字面量 span | Map |
| | `class pattern cannot match the subject type` | 头类型名 span（`ClassPattern.head_span`） | Class |
| | `interface pattern cannot match the subject type` | 头类型名 span | Interface |
| | `a match subject of type void has no value to match` | 该臂 pattern span（每臂一条） | `check_match_stmt` |
| | `enum member pattern on an enum with aliased member values is not supported (alias)` | 枚举模式 span（D-04 native 自有，仅 reject_ok） | Enum |
| `PatternBindingMismatch` | `OR-pattern branches must bind the same names with the same types` | 整个 OR pattern span | Or |
| `DuplicatePatternBinding` | `pattern binding '<name>' is repeated in this arm` | 第二次出现的标识符 span | `pattern_binding_add`/Or 合并/As |
| `GuardMustBeBool` | `match guard expression must have type bool` | guard 表达式 span | `check_match_stmt` |
| `InvalidClassPatternType` | `a class pattern head must be a concrete user class` | 头类型名 span | Class 内置/其它 |
| | `a trait cannot be used as a class pattern head` | 头类型名 span | trait 预检 |
| | `an interface class pattern head cannot have property sub-patterns` | 头类型名 span | Interface 带字段 |
| `InvalidClassPatternField` | `'<field>' is not an instance field of the class pattern head` | 字段名 span | Class 字段 |

### 4.2 复用码（L2：code 对齐）

`UndefinedName`、`UnknownMember`、`UnknownType`、`ReservedName`（3 种文案）、`TypeArgumentCount`、
`InvalidOperator`、`MissingReturn`、`UnassignedLocal`、`BreakOutsideLoop`（臂内越界 break），以及 D-05 的 `AssignToConst`。

### 4.3 L3 / 语法拒绝

parser 新增诊断：`ExpectedBlock`（"expected a newline and indented match arms" / "expected an indented match body" /
"expected an indented block on the following line"）、`ExpectedToken`（"expected ':'" / "expected 'case' in match body" /
"expected ']' after the rest pattern" / "expected '=' after the field name" / "expected '}' after the rest pattern"）、
`ExpectedPattern`（"expected a pattern" / "'**name' is not allowed in an array pattern" /
"expected a string literal as a map pattern key"）、`ExpectedIdentifier`。L3 仅要求编译失败，33/33 探针被拒且不写镜像
（`check --json` exit 4 / `ok=false`）。

## 5. Fixtures 与测试脚本

生成并提交 `compiler/fixtures/match_t2_*`（当前目录；全部 UTF-8、LF）。

### 正例（单文件，8）

| 文件 | 覆盖 |
|---|---|
| `match_t2_basic_pos.jde` | match+缩进臂、多语句臂、pass、嵌套 match、if/while 内 match、注释/空行、尾逗号、跨行 []/{} /tuple 模式 |
| `match_t2_literals_pos.jde` | int(0x…)/float/String/bool/null(nullable)、wildcard、capture、遮蔽外层、裸类型名 capture、const 名 capture |
| `match_t2_enums_pos.jde` | 全成员穷尽、OR 覆盖、nullable 枚举 + null、any 主体枚举 |
| `match_t2_or_as_pos.jde` | 同名同型 OR 绑定、`as` 整体绑定、链式 as、`1|2 as n` 优先级、类模式 as |
| `match_t2_containers_pos.jde` | 数组精确/`*rest`、空数组、固定 Tuple 精确、映射(额外键/`**rest`/空 `{}`)、嵌套、any 主体 Array/Dict |
| `match_t2_classes_pos.jde` | 类字段、继承字段、`Class()` 类型测试、子类/父类模式、abstract 头、接口 `I()`、实现类模式、any 主体、`as` 收窄、nullable 类主体 |
| `match_t2_bind_guard_pos.jde` | 绑定作用域/遮蔽恢复、guard 真假、guard 收窄(`!= null`、`is T`)、OR 分支绑定、guard 默认参数调用 |
| `match_t2_interactions_pos.jde` | 无界/有界类型参数、泛型类方法内 match、泛型类 capture、用户异常类模式、try/except/finally 内 match、static 方法内 match、默认/关键字/varargs 调用作 subject、trait guard `is T` |

### 正例（项目模式，4 目录：`main.jde` + `lib.jde`）

`match_t2_project_pos/`（from-import 枚举/类/接口/用户异常 + `import lib` 的 `lib.Kind.B` 模式路径 + 导入函数 subject/guard）、
`match_t2_project_alias_pos/`（`from lib import Kind as K`，`K.A` 模式与表达式；`from lib import Point as P` 的
`P(x = 4) as whole` 别名类 as 绑定类型标注）、
`match_t2_project_wildcard_pos/`（`from lib import *`）、`match_t2_project_trait_pos/`（lib 的 trait 全局命名空间 + guard `is T`）。

### 负例（单文件 62：L1 28 + L2 11 + reject_ok 4 + L3 19）

- L1 新码（28）：`match_t2_neg_exh_{any,bool,enum_missing,nullable_enum,guard}`、`match_t2_neg_unreachable_{wildcard,enum,comment}`、
  `match_t2_neg_pattern_{literal,enum,void,tuple_rest,tuple_len,tuple_variadic,sequence,map,map_dup_key,class,interface}`、
  `match_t2_neg_or_binding`、`match_t2_neg_dup_binding`、`match_t2_neg_guard_bool`、
  `match_t2_neg_class_head_{builtin,trait,interface_fields}`、`match_t2_neg_class_field_{static,method,unknown}`。
  覆盖 §7.2 每个 code 的每种文案（类头 3 种、字段、PatternTypeMismatch 的 11 种新文案 + void）。
- L2（11）：`match_t2_neg_l2_{undefined_enum,scope,member,static_path,type,reserved,generic_head,nullable_op,missing_return,unassigned,break}`。
- reject_ok（4）：`match_t2_neg_d04_alias_enum`（D-04 → PatternTypeMismatch）、
  `match_t2_neg_d05_{assign_binding,aug_binding,out_binding}`（D-05 → AssignToConst）。
- L3 parser 拒绝（19）：`match_t2_neg_parse_{single_line_arm,match_expr_var,match_expr_return,empty_match,empty_arm,negative_literal,when,else,comma,rest_not_last,array_doublestar,map_key,class_positional,class_shorthand,generic_head,generic_enum,case_outside,missing_colon,guard_break}`。

### 项目负例（2 目录）

`match_t2_neg_project_exh/`（lib 内 `MatchNotExhaustive`，module 归属 lib）、`match_t2_neg_project_enum/`（跨模块错枚举 → `PatternTypeMismatch`）。

### 自测脚本

```powershell
python compiler\fixtures\match_t2_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --stage1 C:\temp\mc-candidate.jbc [--strict-emit] [--verbose]
# match t2 fixtures: 76 selected, 76 passed, 0 failed
```

- 正例：`jadeer check entry --json`（含 `--sema-root` 项目模式）→ lex/parse/sema 诊断为空；`--strict-emit` 还要求
  exit 0 / `ok=true`（当前也通过：旧 emitter 对 `HirMatchStmt` 静默跳过、不报错）。
- 负例：`jadeer build entry -o tmp.jbc` 非 0 且**不写镜像**；`check --json` 的 `ok=false` 且 sema 诊断命中预期 code；
  L3 只需任意 lex/parse 诊断。

## 6. 命令与证据（本机实测，2026-12-23）

```powershell
# (1) Rust oracle 对当前 compiler/src 做完整检查（必须）
runtime\target\release\jadeer.exe check compiler\src
# exit 0

# (2) 契约 Verify：oracle run 自举编译器编译旧 fixture
runtime\target\release\jadeer.exe run compiler\src -- compiler\fixtures\jbc_phase2_ops.jde `
  --emit-jbc C:\temp\jadeer_match_frontend_smoke.jbc
# exit 0；SEMA: diagnostics 0；JBC: wrote ... bytes 6786 functions 6 classes 4
#   C:\temp\jadeer_match_frontend_smoke.jbc SHA-256 246E9AA75C9A6B1DC3BDA7A08AE3EDFC6E8F895D07DD0BB8636E30BE7662A8F6

# (3) bootstrap-safe：旧种子（build/selfhost/stage1.jbc，1,101,498 B / CC5973CF…BB1941）编译当前 compiler/src
$env:JADEER_STAGE1 = (Resolve-Path 'build\selfhost\stage1.jbc').Path
runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src `
  -o C:\temp\mc-candidate.jbc --diagnostics-json C:\temp\mc-candidate.json
# exit 0（约 214 s）；built C:\temp\mc-candidate.jbc
#   1,184,835 B；SHA-256 CC5D5B5299D647213137B9965401AF7C9689E684D4697C5686ADA3A7D698B0D2
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\mc-candidate.jbc
# valid C:\temp\mc-candidate.jbc（exit 0）

# (4) oracle 探针（候选 = C:\temp\mc-candidate.jbc，native = runtime-native Debug 工具链）
python docs\probes\match_case\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --stage1 C:\temp\mc-candidate.jbc --level L1 --level L2 --level L3
# native compare: 113 selected, 113 passed, 0 failed (match)   （L1 63 / L2 17 / L3 33）
python docs\probes\match_case\compare_native.py ... --native-class reject_ok
# native compare: 2 selected, 2 passed, 0 failed (reject_ok)
python docs\probes\match_case\compare_native.py ... --id sem40 --id sem42
# native compare: 2 selected, 2 passed, 0 failed (match)        （oracle 接受的 check 探针）
python docs\probes\match_case\compare_native.py ... --group legacy_smoke
# native compare: 4 selected, 4 passed, 0 failed (match)
python docs\probes\match_case\compare_native.py ... --report C:\temp\mc_full_report_final.json
# 255 selected, 121 passed, 134 failed（失败全部是 oracle 接受、需要 t3 emitter 的 run 探针：stdout 为空/运行期
#   no-match fallthrough；其中 syn41 额外命中既有 emitter 的 print(Exception) 限制）

# (5) 新 fixtures（--strict-emit）
python compiler\fixtures\match_t2_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --stage1 C:\temp\mc-candidate.jbc --strict-emit
# match t2 fixtures: 76 selected, 76 passed, 0 failed

# (6) 旧行为回归（旧种子 vs 候选；逐字节 .jbc / 诊断 JSON / run 输出）
python compiler\fixtures\gen_t3_legacy_regression.py --native runtime-native\out\build\x64-Debug\jadeer.exe `
  --old-seed build\selfhost\stage1.jbc --candidate C:\temp\mc-candidate.jbc `
  --jbc runtime-native\out\build\x64-Debug\jadeer-jbc.exe
# legacy regression: 124 fixtures (116 top-level, 8 project dirs), 124 passed, 0 failed

# (7) 旧批次 native 对拍（不再门禁 match）
python docs\probes\call_syntax\compare_native.py --native ... --stage1 C:\temp\mc-candidate.jbc
# native compare: 263 selected, 263 passed, 0 failed (match)
python docs\probes\generics_abstract\compare_native.py --native ... --stage1 C:\temp\mc-candidate.jbc
# native compare: 255 selected, 255 passed, 0 failed (match)
python docs\probes\exceptions\compare_native.py --native ... --stage1 C:\temp\mc-candidate.jbc
# 199 cases, 199 passed, 0 failed
```

（`...` 为完整 `--native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 C:\temp\mc-candidate.jbc`。）

## 7. bootstrap-safe 证据

- `compiler/src/**/*.jde` 本次新增代码全部使用既有语言子集（if/elif/while/class/methods/arrays），**未使用**
  `match`/`case` 语句、未使用任何旧种子不支持的特性；只改现有文件，未新增 Jadeer 源文件。
- 旧种子成功编译当前 `compiler/src`（§6 (3)），候选 `validate` exit 0；`build/selfhost/**` 未被修改（SHA 仍为开工基线）。
- 新建的 `match_t2_*` fixtures 不会被 `gen_t3_legacy_regression.py` 当作旧 fixture（`NEW_PREFIXES` 已追加）。
- 未运行三级固定点（t7 专属）；未覆盖 `build/selfhost/{stage1,stage2,stage3}.jbc` / `fixpoint.txt`。

## 8. 残余限制 / 交给 t3 的提示

1. **emitter 尚未实现 match 发射**（t2 明确不改 emitter）：`HirMatchStmt` 目前被 `emit_stmt` 末尾静默忽略；
   `run` 探针输出为空 / 运行期 exit 5 属预期。按契约 §6.2–§6.6 发射即可消费 §3.3 的 HIR。
2. **`syn41_match_inside_try`**：`try` 的 except 体里 `print(e)`（`e: Exception`）触发既有 emitter 限制
   `print argument type 'Exception' is not supported by dynamic print`，与 match 无关（无 match 的同形程序也 exit 4）。
   t3 要过全量 255 门禁需让 emitter 接受/发射 Exception 类型的 `print`（或等价处理），或由 captain 判为契约外/登记偏差。
3. `HirPattern.type_name` 是**擦除后的语义类型文本**；`any` 判定用字面量 `"any"`。`Array`/`Tuple`/`Dictionary`
   的 `JO_IS_TAG` 动态测试由 emitter 按 `type_name == "any"` 选择（`any` 上数组模式要同时尝试 Array 与 Tuple）。
4. 类级枚举（`Class.Enum.Member`）在本前端/自举 parser 中本就不存在（非本批引入）；≥3 段枚举路径仅实现了
   `模块别名.枚举.成员`（cm02）。其它 ≥3 段按 oracle 给 `UnknownMember`（首段未解析给 `UndefinedName`）。
5. 泛型类模式头（`Box(...)` / `Box[int](...)`）按契约拒绝（`TypeArgumentCount` / parse error）；泛型枚举声明是
   既有语法错误（pat17/ng04）。
6. 别名枚举成员模式 D-04 在 Sema 直接拒绝（reject_ok），别名枚举的 wildcard/capture 不受影响。
7. 本次没有新增任何 `match` 诊断的 warning；所有新增码均为 error。
