> **t12 更新（t8 F-3 修复）**：host builtin 表已按 Appendix A 最终顺序重排为 id 39..96
> （当前表就是最终表；`J_HOST_BUILTIN_COUNT=96` / `J_HOST_REGISTRY_SLOTS=105`，ABI=1）。
> 本文中“当前 id / 临时表尾 / 待 t10 重排 / 77/86 名单”等表述是当时 task 的历史记录；
> 最终映射与验证证据见 `compiler/fixtures/host_builtins_t12_README.md`。
# t7 实现报告：Array / Dictionary 更多方法

任务：t7（collections-dev）— 按 `docs/JADEER_RANGE_STDLIB_CONTRACT.md` §10 / §15.8 / 附录 A 实现
Array 12 个与 Dictionary 7 个新方法，保持旧 API / 旧 `.jbc` 字节 / 旧 fixtures 行为不变。
契约本身（docs/）与 `runtime/crates/`、`build/selfhost/` 未改。

## 1. 交付范围

| 接收者 | 新方法（全部 positional-only；方法第 1 实参 = receiver） |
|---|---|
| `Array[T]` | `size() -> int`、`is_empty() -> bool`、`insert(position: int, value: T) -> void`、`erase(value: T) -> void`、`pop_at(position: int) -> T`、`clear() -> void`、`has(value: T) -> bool`、`find(value: T) -> int`、`slice(begin: int, end: int) -> Array[T]`、`reverse() -> void`、`sort() -> void`、`duplicate() -> Array[T]` |
| `Dictionary[K,V]` | `size() -> int`、`is_empty() -> bool`、`has(key: K) -> bool`、`erase(key: K) -> bool`、`clear() -> void`、`merge(other: Dictionary[K,V], overwrite: bool = false) -> void`、`duplicate() -> Dictionary[K,V]` |

既有 `Array.append/pop`、`Dictionary.get/keys/values`、`Set.add/remove` 的 opcode 路径、
lowering 与字节码**未动**；`Array.pop()` 空数组仍走既有 `str.at("",0)` → `HostRange: str.at: range`
（`arr_methods_t7_rte_pop_empty.jde` 回归）。

## 2. 实现

### 2.1 运行时内部 helper（`runtime-native/src/array.c`、`dict.c`、`runtime_internal.h`）

追加（不改公共 API / `JArray`/`JDict` 布局 / 既有函数行为）：

| helper | 语义 |
|---|---|
| `j_array_insert(s, a, position, value)` | 语言 int（`JV_INT`/`JV_BIGINT`，经 t1 helper `j_value_is_int`/`j_value_to_i64`，**不用** `tag == JV_BIGINT` 接受判断）；非 int → `BAD_TAG`；超 int64 或不在 `[0,len]` → `RANGE` 且不改动；`position==len` 追加；扩容规则与 `j_array_push` 相同。 |
| `j_array_erase(s, a, value, *removed)` | 首个 `j_lang_value_eq` 相等元素；不存在 no-op；`*removed` 报告；比较深度错误（`RANGE`）在修改前返回。 |
| `j_array_pop_at(s, a, position, *out)` | 合法 `0 ≤ position < len`，否则 `RANGE` 且不改动；`*out` 仅在 `JR_OK` 写。 |
| `j_array_find(s, a, value, *out)` | 首个语言相等索引（NF int）或 `-1`；`has` 由 host 层复用 find 判定。 |
| `j_array_slice(s, a, begin, end, *out)` | `clamp(begin,0,len)` / `clamp(end,0,len)`（BigInt 大值 clamp，永不回绕；非 int → `BAD_TAG`）；`b ≥ e` → 空新数组；浅拷贝，源数组 rooted 跨 `j_array_new`。 |
| `j_array_reverse(s, a)` | 原地交换；空/1 元素 no-op。 |
| `j_array_sort(s, a)` | 原地 heapsort（O(n log n)，**无临时副本/无分配**）；仅 int 家族 / float / String / bool；见 §3.2 动态族规则。 |
| `j_dict_merge(s, d, other, overwrite)` | 按 `other` 插入序；缺键追加；存在且 overwrite 才覆盖（原位，不改变该键位置）；`other == self` 安全（所有键存在 → 只跳过或原位写同值，不重分配）；不改 other；不分配 GC 对象。 |
| `j_dict_clone(s, d)` | 新 `JDict`，相同键/值引用与插入序；source/result 均 rooted（`j_dict_new` 的分配可触发 stress GC）。 |

`Array.duplicate` 复用既有 `j_array_clone`（已正确 root source）；`dict.size/is_empty/has/erase/clear`
复用既有 `j_dict_len`/`j_dict_contains`/`j_dict_remove`/`j_dict_clear`。

`Array.erase/has/find` 用语言相等 `j_lang_value_eq`（int 两表示互等、int↔float 数值相等、NaN 永不等于自身、
Array/Tuple/Dictionary 深结构相等、深度 >256 → `RANGE`）；`Dictionary` 的键仍走既有 tag-sensitive
`j_value_equal`/`j_value_hash` 通道（int 两表示同键；int/float/bool/String 互不相同；NaN/容器/Range
→ `UNHASHABLE`）。

### 2.2 host builtin 行（`runtime-native/src/host_builtins.c` / `.h`，19 行）

追加于当前表尾（枚举顺序 = 表顺序 = thunk 顺序；`_Static_assert` 仍校验 thunk 表与表同长）：

| 当前 id | 名 | arity | 最终 Appendix A id | caps |
|---:|---|---:|---:|---|
| 78 | `arr.size` | 1 | 71 | `J_HOST_CAP_NUM` |
| 79 | `arr.is_empty` | 1 | 72 | NUM |
| 80 | `arr.insert` | 3 | 73 | NUM |
| 81 | `arr.erase` | 2 | 74 | NUM |
| 82 | `arr.pop_at` | 2 | 75 | NUM |
| 83 | `arr.clear` | 1 | 76 | NUM |
| 84 | `arr.has` | 2 | 77 | NUM |
| 85 | `arr.find` | 2 | 78 | NUM |
| 86 | `arr.slice` | 3 | 79 | NUM |
| 87 | `arr.reverse` | 1 | 80 | NUM |
| 88 | `arr.sort` | 1 | 81 | NUM |
| 89 | `arr.duplicate` | 1 | 82 | NUM |
| 90 | `dict.size` | 1 | 83 | NUM |
| 91 | `dict.is_empty` | 1 | 84 | NUM |
| 92 | `dict.has` | 2 | 85 | NUM |
| 93 | `dict.erase` | 2 | 86 | NUM |
| 94 | `dict.clear` | 1 | 87 | NUM |
| 95 | `dict.merge` | 3 | 88 | NUM |
| 96 | `dict.duplicate` | 1 | 89 | NUM |

- 追加后 `J_HOST_BUILTIN_COUNT = 96`、`J_HOST_CLASS_COUNT = 9`、`J_HOST_REGISTRY_SLOTS = 105`
  （**数值已达到契约最终值**；只是新行仍排在表尾，Appendix A 的 id 重排留给 t10，见 §3.1）。
  既有前 77 行 id/名字/arity/顺序/语义逐字未变（C 测试断言整表前缀 + 19 新行）。
- caps 仅描述性（`JHostBuiltinDesc.caps` descriptive only）；19 行统一 `J_HOST_CAP_NUM`（纯内存容器 helper，
  与 t4 `range.*` 同类别），无 ABI 语义。
- 成功返回：int 结果一律 NF（`JV_INT`），bool 为 `j_value_bool`，void 为 `JV_NULL`；`arr.pop_at`/`arr.slice`/
  `arr.duplicate`/`dict.duplicate` 返回新/取出的值引用。
- 错误通道：`RANGE` → `host_throw` → 不可捕获 `HostRange`（`arr.insert: range` / `arr.pop_at: range`），
  越界时 helper 已保证未修改；receiver/动态类型错 → `JR_ERR_BAD_TAG` 直通（VM runtime error，不可捕获）。
- **`JR_ERR_UNHASHABLE` 直通**（`host_call` 新增一条 `if (rc == JR_ERR_UNHASHABLE) return rc;`）：t7 之前
  没有任何 host 行会返回该码，所以既有行行为不变；t7 的 `dict.has`/`dict.erase`（及 hypothetically merge）
  遇到运行期不可哈希键（容器、NaN、Range 等经擦除/any 到达）保持原生 `JR_ERR_UNHASHABLE` 的不可捕获
  VM runtime error（CLI exit 5，`jadeer-vm: runtime error unhashable at main:N`），与既有 `Dictionary`
  opcode 路径一致，而不是包装成 Host* 或语言异常。

### 2.3 编译器（`compiler/src/`；仅旧 seed 已支持的语法，bootstrap-safe）

| 文件 | 改动 |
|---|---|
| `sema/sema.jde` | `builtin_method_type` 追加 Array 12 + Dictionary 7 签名（`merge` 用 `make_method_type_optional([Dictionary[K,V], bool], required=1)`，other 参数类型 = receiver 的 `obj_t` 精确同型；`slice`/`duplicate` 返回 `Array[elem]`；`Dictionary.duplicate` 返回 `clone_type(obj_t)`）。新增 `array_sortable_element(t)`（非 nullable 且 kind ∈ {Int,Float,String,Bool}）。`check_member` 的 Array 分支在 `node_is_callee && name=="sort"` 且元素不可排序时发 **`CallArgumentType`**：`Array.sort requires an Array with int, float, String or bool elements, found <T>`（L2 文案；span = member 名）。 |
| `hir/lower.jde` | `builtin_method_param_types` 同步（insert: int,T；erase/has/find: T；pop_at: int；slice: int,int；dict has/erase: K；merge: recv_type, bool）。`lower_call`：Array 既有 `append`/`pop` 分支**原样在前**，随后 12 个新名 → `arr.*` `HirHostBuiltinCallExpr`（receiver 第 1 实参一次求值）；Dictionary 既有 `get/keys/values` 分支**原样**，随后 7 个新名 → `dict.*`；`merge(other)` 纯位置仅 1 个实参时补 `false` 字面量（带关键字/spread/out 不补，`unsupported_args = true`）。 |
| `bytecode/emitter.jde` | `host_builtin_arity` 追加 19 名（arr.size/is_empty/clear/reverse/sort/duplicate、dict.size/is_empty/clear/duplicate = 1；arr.erase/pop_at/has/find、dict.has/erase = 2；arr.insert/slice、dict.merge = 3）。`emit_host_builtin_call` 逻辑未动。 |

- 无新 opcode、无新 `.jbc` 记录 tag、`.jbc` 格式/版本/AUTH 不变、常量池/ABI 不变。
- 旧 lowered 字节：旧方法仍走同一分支，旧的 `array_append`/`array_pop`/`dict_get/keys/values`/`set_*`
  代码未改；16 单文件 + 2 项目 `.jbc` 旧/新 SHA-256 全同（§5）。
- 未在 `compiler/src` 使用任何新方法/新语法（旧 seed 编译当前 `compiler/src` 通过，§5）。

## 3. 语义决定、偏差与 errata（明确记录）

1. **host 行临时顺序**：为与 t4/t5/t6 的落地方式一致，19 行追加在表尾（id 78..96），对应 Appendix A
   71..89 的顺序与名字、arity。t10 必须把整表按 Appendix A 一次重排为 39..96（保持名字/arity/caps），
   并同步更新 C 测试里硬编码的当前 id（见 §7）。`J_HOST_BUILTIN_COUNT=96`/`slots=105` 已是最终值。
2. **`Array.sort` 的静态元素类型限制** 只在**直接调用**（节点是 callee）时发 `CallArgumentType`；
   `var f = a.sort` 这种函数引用仍按既有 `InvalidCallableTarget` 报告，不叠加 sort 专属错误。
   静态允许的四种元素类型必须**精确**（`int`/`float`/`String`/`bool`，非 nullable；`any`、类型参数 `T`、
   `int?`、容器元素、类、Tuple 均报 `CallArgumentType`）。
3. **`Array.sort` 动态（擦除/any）路径的族判定**：运行期 `JArray` 不携带元素类型元数据，因此非空数组
   「由第一个元素确定族，所有元素必须同族」：全 int 家族（JV_INT 与 JV_BIGINT 可混）、全 float、全 String、
   全 bool；否则 `JR_ERR_BAD_TAG` 且不改动数组。空数组恒 no-op（无法也无需判族）。这与契约
   「擦除路径遇到非允许元素类型 → BAD_TAG」一致；混合族/非法族由 C 测试覆盖（语言静态类型无法触发）。
   该规则在 fixture README 与本表记录，供 t9 审核。
4. **`sort` 不稳定**：实现为原地 heapsort（无临时数组）。`arr_methods_t7_pos_sort.jde` 中
   `[-0.0, 0.0]` 的相对次序反映当前实现，不是稳定性承诺；测试只断言 `-0.0/+0.0` 数值等价且 NaN 恒在末尾。
5. **未知 Array/Dictionary 方法**（`a.merge(...)`、`d.merged(...)`）：沿用基线路径——Array/Dictionary 的
   `check_member` 对未命中方法返回 `any`，由 emitter 报 **无 span 的 `EmitError`**
   （`method call not resolved to an instance method in minimal emitter: .merge`），不是 Sema `UnknownMember`。
   `arr_methods_t7_neg_unknown.jde` / `dict_methods_t7_neg_unknown.jde` 与脚本的 `Emit` 段专门冻结这一行为
   （exit 4、ok=false、恰好 1 条 span-less EmitError）。
6. **erase/has/find 的深比较错误**：`j_lang_value_eq` 在超过 `J_VALUE_EQ_MAX_DEPTH=256` 时返回 `RANGE`；
   `arr.has/arr.erase` 会映射为未捕获的 `HostRange: arr.has: range` / `arr.erase: range`，且 `erase` 在任何
   修改前返回（C 测试 `test_array_erase` 末尾的 258 层嵌套用例）。属于契约未单列的边界，按 Host* 通用通道处理。
7. **`Array.slice`/`duplicate` 的返回类型文本**：lower 里为 receiver 的 `Array[T]` 文本（`slice`/`duplicate`），
   Sema 返回 `array_type(elem)`；`Dictionary.duplicate` 返回 `clone_type(obj_t)`。语义上与 receiver 同型。
8. **`Array.erase` 只在比较成功时移动元素**；未找到时是纯 no-op（`removed=false`）。`Array.has/find`
   对 NaN 恒 false/−1（IEEE 不等）；`Array.erase(NaN)` 不命中。
9. **`Dictionary.merge` 的 other 精确同型**：`Dictionary[any,int]` / `Dictionary[String,String]` 等
   不等价类型 → `CallArgumentType`；`overwrite` 非 bool → `CallArgumentType`；关键字 `overwrite=...`
   → `UnknownKeywordArgument`（内建方法 param_names 为空，positional-only）。默认值 `false` 只在纯位置
   且恰好 1 个实参（other）时由 lower 补齐；`d.merge(d)` 由 `helper` 的「所有键存在」路径保证安全。
10. **`Array.sort` 异常/GC**：排序只交换 `JValue`（不分配、不创建临时 GC 根）；`sort` 不调用用户代码。
11. **未改 docs/runtime/crates/build/selfhost**；`build/t7/` 下 candidate / compat / 生成的临时
    `gen_check.ps1` 均为未跟踪临时证据，不是交付物。
12. **不实现**（契约非目标，确认未加）：`sort_custom`/`shuffle`/`filter`/`map`/`reduce`/`resize`/`fill`/
    `bsearch`/`get_or_add`/`has_all`/`merged`/`find_key`/`from_keys`、`duplicate(deep=true)`、
    `slice` 的 step/负索引/deep、`Array.join` 成员、typed 元数据。

## 4. 测试

### 4.1 C 测试：`runtime-native/tests/test_collection_methods.c`（新增目标 `test_collection_methods`，ctest 第 37 个）

**2668 checks 全通过**。覆盖（对应契约 §15.8）：

- registry：19 行名称/arity/非 variadic/caps/id（当前表尾 78..96）、前缀旧行 spot check、`J_HOST_ABI_VERSION`、
  96/9/105、近名 miss。
- `test_array_empty_basics`：空数组 size/is_empty/has/find/erase/clear/reverse/sort、duplicate/slice 新对象与
  独立性、insert(0)/pop_at(0)、空 pop_at/insert 越界 → HostRange 不改。
- `test_array_size_has_find`：size NF `JV_INT`、首现 find、跨表示 int（`force_bigint_obj`）、大 BigInt、
  String 值相等/空串/NUL 串。
- `test_array_insert`：首/中/尾/空、别名可见、越界（−1、len+1、INT64_MIN/MAX、±10^30 BigInt）HostRange 不改、
  非 int BAD_TAG、BigInt 表示 in-range position、100 次头部/50 次尾部扩容。
- `test_array_erase`：首现/重复/不存在 no-op、`removed`、String、NaN 不命中、int 表示跨表示、int↔float
  语言相等（`Array[any]` 形状）、大 BigInt、嵌套 Array/Tuple 深等、深比较超限 → HostRange 不改、逐个删光、非法 receiver。
- `test_array_pop_at`：首/中/尾/单元素/空/7 元每个位置、错误 HostRange 不改、非 int BAD_TAG、BigInt 表示位置、String 元素。
- `test_array_clear`：扩容后清空、别名、复用、空/重复 clear、非法 receiver。
- `test_array_slice`：中间/全量/负数与超 len clamp/begin≥end/空/±10^30 clamp、返回新数组独立、嵌套元素共享、
  BigInt in-range、非 int BAD_TAG。
- `test_array_reverse`：长度 0..7（偶数/奇数）、二次反转还原、别名、String/null 元素、非法 receiver。
- `test_array_sort_int`：乱序/逆序/已排序/重复/单/空、int64 边界 ±2^63、±2^127、±(10^50−1)、JV_INT 与
  强制 JV_BIGINT 混合、513 元素伪随机排列（非降序 + 和/多重集保持）。
- `test_array_sort_float`：NaN 末尾/NaN 间等价、±0 等价、±inf、重复、全 NaN、单 NaN、单值、空。
- `test_array_sort_string_bool`：UTF-8 字节序（空串/前缀/é/😀）、NUL 嵌入串、重复、bool false<true、
  动态错误（容器元素/混合 int+float/String+int/null 元素/bool+int）→ BAD_TAG 不改、非法 receiver。
- `test_array_duplicate`：空/多、修改副本（push/set/erase/sort/clear）不影响原、嵌套元素共享引用、String 数组。
- `test_dict_basic`：空/有、size NF、is_empty、has/erase 不插入、erase 存在→true/缺失→false/再次→false、
  erase 后顺序、get/keys/values 回归、clear 后重插顺序重置、空 clear、7 个方法的非法 receiver BAD_TAG。
- `test_dict_keys`：int 两表示同键（`force_bigint_obj`）、int/float/bool/String 不同键族、String 值键/空串键、
  NaN/容器键 → `JR_ERR_UNHASHABLE` 且无副作用。
- `test_dict_merge`：缺省/显式 false 保留旧值 + 新键按 other 序追加；true 覆盖原位（含中位键）+ 新键追加；
  other 不变；空 other/空 receiver；self-merge 两模式；int 表示同键；浅值共享；错误 other/overwrite/self → BAD_TAG 不改。
- `test_dict_duplicate`：顺序、独立 merge/erase/clear、浅共享 Array 值、空、非法 receiver。
- `test_arity_and_tags`：19 行各少 1/多 1 实参 → `JR_ERR_ARITY` 且 `*out` 未写；错族 receiver → BAD_TAG。
- `test_gc_stress`：**`j_gc_set_stress(true)`** 下 String/BigInt/嵌套 Array/Dictionary 值：先 warm 全部 binding
  再开 stress；所有临时量 rooted；覆盖 insert/erase/pop_at/clear/reverse/sort/slice/duplicate/size/has/find/
  dict size/is_empty/has/erase/clear/merge（含 self-merge）/duplicate；中间与末尾 `j_gc_collect` 后验证值仍完整。
- `test_helper_api`：直接调用 helper 的返回码/`*out`/`*removed` 与 BAD_TAG/RANGE 恢复路径、`j_dict_clone`。

### 4.2 编译器 fixtures（29 个单文件 `.jde` + 1 个项目 fixture + `collections_t7_check.ps1`）

正例（10）：`arr_methods_t7_pos_{basic,slice_reverse,sort,duplicate,equality,interactions}.jde`、
`dict_methods_t7_pos_{basic,merge,duplicate,interactions}.jde`（out-of-tree 不依赖 std）。

负例（10；期望序列见脚本；全部 `jadeer check --json` exit 4 / ok=false）：

| fixture | 诊断（line:col code 序列） |
|---|---|
| `arr_methods_t7_neg_types.jde` | `4:14 CallArgumentType \| 5:17 \| 6:11 \| 7:12 \| 8:13 \| 9:13 \| 10:16 \| 11:14 \| 13:17 \| 14:11 \| 16:11 \| 17:12 CallArgumentType`（全 CallArgumentType） |
| `arr_methods_t7_neg_count.jde` | 17 条 `CallArgumentCount`（4:5 … 20:5） |
| `arr_methods_t7_neg_forms.jde` | `6:14 UnknownKeywordArgument \| 6:26 UnknownKeywordArgument \| 7:11 UnknownKeywordArgument \| 8:13 UnknownKeywordArgument \| 8:22 UnknownKeywordArgument \| 9:13 InvalidSpreadArgument \| 10:14 InvalidSpreadArgument \| 11:12 InvalidOutArgument` |
| `arr_methods_t7_neg_sort.jde` | `7:7 CallArgumentType`（泛型 `Array[T]`）`\| 11:8`（`Array[Array[int]]`）`\| 13:8`（`int?`）`\| 15:8`（`any`）`\| 17:8`（`bool?`）`\| 19:8`（`Tuple`）`\| 21:8`（`Box` 类）— 全 `CallArgumentType`，文案含实际 found 类型 |
| `arr_methods_t7_neg_nullable.jde` | 7 条 `NullableAccess`（4:11、6:11..11:11） |
| `dict_methods_t7_neg_types.jde` | `7:13 CallArgumentType`（other 异型 `Dictionary[String,String]`）`\| 8:13`（`Dictionary[any,int]`）`\| 9:23`/`10:23`（overwrite 非 bool）`\| 11:13`（other 非 dict）`\| 12:13` `\| 13:11` `\| 14:13` `\| 15:11` `\| 16:11`（has/erase 键型错；均 CallArgumentType） |
| `dict_methods_t7_neg_count.jde` | 10 条 `CallArgumentCount`（4:5 … 13:5；`merge()` 也在内） |
| `dict_methods_t7_neg_forms.jde` | `6:11 UnknownKeywordArgument \| 7:13 UnknownKeywordArgument \| 8:13 UnknownKeywordArgument \| 9:23 UnknownKeywordArgument \| 10:11 InvalidSpreadArgument \| 11:13 InvalidSpreadArgument \| 12:17 InvalidOutArgument` |
| `dict_methods_t7_neg_nullable.jde` | 7 条 `NullableAccess`（4:11、6:11..11:11） |
| `dict_methods_t7_neg_hash.jde` | `5:23 UnhashableDictionaryKey \| 5:43 \| 6:24 \| 6:39 \| 7:24`（容器/Range/Tuple-with-Array 键） |

Emitter-only（2；脚本 `Emit` 段，exit 4 / ok=false / 恰好 1 条 **无 span** 的 `EmitError`）：
`arr_methods_t7_neg_unknown.jde`（`.merge`）、`dict_methods_t7_neg_unknown.jde`（`.merged`）。

运行期错误（7；脚本 `Rte` 段）：

| fixture | exit | 期望 stderr 子串 |
|---|---:|---|
| `arr_methods_t7_rte_insert_range.jde` | 1 | `Uncaught HostRange: arr.insert: range`（并校验失败前 stdout `before [1, 2]`） |
| `arr_methods_t7_rte_insert_big.jde` | 1 | `Uncaught HostRange: arr.insert: range` |
| `arr_methods_t7_rte_pop_at_range.jde` | 1 | `Uncaught HostRange: arr.pop_at: range` |
| `arr_methods_t7_rte_pop_at_empty.jde` | 1 | `Uncaught HostRange: arr.pop_at: range` |
| `arr_methods_t7_rte_pop_empty.jde`（旧 pop 回归） | 1 | `Uncaught HostRange: str.at: range` |
| `dict_methods_t7_rte_unhashable.jde`（`Dictionary[any,int].has(Array)`） | 5 | `runtime error unhashable` |
| `dict_methods_t7_rte_unhashable_float.jde`（NaN 键） | 5 | `runtime error unhashable` |

正例输出逐行冻结在 `collections_t7_check.ps1` 的 `$script:Pos`（由实际 candidate 输出采集）；
`arr_methods_t7_pos_sort.jde` 覆盖 int / float(NaN,±0,±inf) / String(Unicode) / bool 的原地排序与空/单；
`arr_methods_t7_pos_equality.jde` 用 `Array[any]` 覆盖跨类型语言相等；`..._interactions.jde` 覆盖
Range for、闭包捕获 Array/Dictionary 句柄、int 快路径/BigInt 边界、String.join、for Dictionary 插入序。

别名：脚本名 `collections_t7_check.ps1`（同时覆盖 arr 与 dict 两组）。

跨模块项目 fixture（`arr_methods_t7_project/lib.jde` + `main.jde`，`--sema-root` 该项目目录）：
导入函数返回/接收 `Array[int]`/`Dictionary[String,int]` 并调用新方法、擦除泛型 `first_size[T](a: Array[T]) -> int`
（显式 `first_size[int](a)`）调用 `a.size()`、跨模块 `bump`/`bump_at` 原地 insert、`extend` 合并字典、
`duplicate`/`erase`/`merge`/`slice`/`reverse`/`pop_at`/`sort` 等。脚本 `Proj` 段逐行精确比较输出。

## 5. 验证证据（Windows x64，Release runtime，2026-12-24）

所有命令在仓库根（`S:\jadeer`）执行；本机 `cmake`/`cl` 不在默认 PATH，构建命令经
`vcvars64.bat` 进入 VS2022 开发者环境（`Z:\Program Files\Microsoft Visual Studio\2022\Community\...`）后执行
等价的 `cmake --build runtime-native\out\build\x64-Release ...`。

| 验证 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc`（vcvars64） | **exit 0**，无 error（全部 64 个 runtime 目标也可构建） |
| 旧 seed：`jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | **`check ok`，exit 0**（~48 s，bootstrap-safe） |
| candidate 构建（旧 seed `build/selfhost/stage1.jbc` + 新 `jadeer-vm` 编译当前 `compiler/src/main.jde`） | **1,310,181 B**，SHA-256 `510117EB27F7E0626A40E6C350928180D1346E9E1C90B868573D2F74DDF44EC3`，46.9 s |
| candidate 再编译 `compiler/src/main.jde` 得 stage2 | **字节完全相同**（同 SHA-256 / 大小，单 stage fixed point） |
| `jadeer-jbc validate build\t7\candidate.jbc` | `valid` |
| `jadeer-jbc validate build\selfhost\stage{1,2,3}.jbc` | 全部 `valid` |
| `ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure` | **37/37 通过**（新增 #37 `test_collection_methods`，2668 checks） |
| `compiler\fixtures\collections_t7_check.ps1 -Stage1 build\t7\candidate.jbc` | **PASS（10 positive, 1 project, 10 negative, 2 emit-error, 7 runtime-error）** |
| 回归 `range_for_t4_check.ps1 -Stage1 build\t7\candidate.jbc` | PASS（10 positive / 14 negative / 4 runtime-error） |
| 回归 `str_methods_t5_check.ps1 -Stage1 build\t7\candidate.jbc` | PASS（7 positive / 5 negative / 3 runtime-error） |
| 回归 `std_t6_check.ps1 -Stage1 build\t7\candidate.jbc` | PASS（30 checks） |
| 旧 `.jbc` 字节兼容：t6 candidate（前 t7 基线）vs t7 candidate，16 个单文件 `.jbc`（`jbc_smoke`、`jbc_while`、`jbc_fs_bytes`、`jbc_class_ctor`、`jbc_class_inherit`、`jbc_containers_frontend`、`jbc_container_dict`、`jbc_container_set`、`jbc_container_tuple`、`jbc_enum`、`jbc_phase2_std`、`jbc_phase2_utf8_float`、`jbc_phase2_ops`、`closures_t2_l22_capture_for_loop_variable_per_iteration`、`exc_t3_finally_matrix_pos`、`batch1_t2_flow_pos`） | **16/16 SHA-256 SAME** |
| 同上，项目模式 `call_t3_project`、`gen_t2_project`（`--sema-root` 各自目录） | **2/2 SAME**，rc=0；合计 **18/18 SAME** |
| `scripts/test-jadeer-cli.ps1 -Jadeer ... -Vm ... -Stage1 build\t7\candidate.jbc` | **ALL 846 assertions passed**（exit 0） |
| `scripts/test-jadeer-project-commands.ps1 -Jadeer ...` | **passed=690 failed=0 skipped=1，RESULT PASS** |
| `x64-Release-independent` 重建 + ctest `-C Release` | **65/65 通过**（含 `test_rnj_registry`/`test_rnj_call`/`test_rnj_format`/`test_rnj_error`/`test_rnj_gc`；名单已扩到 96） |
| `x64-Debug-host-builtins-independent` 重建 + ctest `-C Debug` | **4/4 通过**（`test_hbi_runner` 45 checks、`test_hbi_tool` 45、`test_hbi_smoke` 13、`test_hbi_gc` **27560 checks**，96 行名单，在 Debug + GC stress 下运行） |
| 旧 `jcb` 名单测试更新 | `test_host_builtins.c`（96/105、names/arity/caps/variadic 表）、`test_hbi_gc.c`、`test_rnj_registry.c`、`test_rnj_gc.c`、`rnj_check.h` 同步到 96 行 / 105 slots，全部通过 |

### 5.1 Debug host-builtins independent（GC stress）

`cmake --build runtime-native\out\build\x64-Debug-host-builtins-independent --config Debug` 构建通过；
`ctest --test-dir runtime-native\out\build\x64-Debug-host-builtins-independent -C Debug --output-on-failure`
→ **4/4 通过**（`test_hbi_gc`：`hbi gc OK (27560 checks)`，在 `j_gc_set_stress(true)` 下遍历 96 行 registry；
t6 时 77 行 / 27294 checks，t7 增加 19 行与新增 19 行的 registry rooting 覆盖）。

## 6. 改动文件（全部属于 in-scope：`compiler/src/`、`runtime-native/`、`compiler/fixtures/`）

- 运行时：`runtime-native/src/array.c`、`runtime-native/src/dict.c`、`runtime-native/src/runtime_internal.h`、
  `runtime-native/src/host_builtins.c`、`runtime-native/src/host_builtins.h`、`runtime-native/CMakeLists.txt`
- 编译器：`compiler/src/sema/sema.jde`、`compiler/src/hir/lower.jde`、`compiler/src/bytecode/emitter.jde`
- 测试：`runtime-native/tests/test_collection_methods.c`（新）、`runtime-native/tests/test_host_builtins.c`、
  `runtime-native/tests/host-builtins-independent/test_hbi_gc.c`、
  `runtime-native/tests/independent/{rnj_check.h,test_rnj_gc.c,test_rnj_registry.c}`
- fixtures：`compiler/fixtures/arr_methods_t7_*.jde`（17 个）、`compiler/fixtures/dict_methods_t7_*.jde`（12 个）、
  `compiler/fixtures/arr_methods_t7_project/{lib,main}.jde`（跨模块项目，新）、
  `compiler/fixtures/collections_t7_check.ps1`（新）、本 README（新）

未改：`docs/`、`runtime/crates/`、`build/selfhost/`、公共头 `runtime-native/include/jadeer_rt.h` 中既有声明
（t7 未新增/修改公共 API 签名）、旧 fixtures、既有测试断言（仅把必然随注册表扩容的 77/86 名单/计数同步为 96/105
并追加 19 行新行名/arity/caps）。

## 7. 给 t10 的重排提示（host ABI Appendix A）

当前 `j_host_core_table` 末尾顺序（78..96）= Appendix A 71..89 的相对顺序：
`arr.size, arr.is_empty, arr.insert, arr.erase, arr.pop_at, arr.clear, arr.has, arr.find, arr.slice, arr.reverse, arr.sort, arr.duplicate, dict.size, dict.is_empty, dict.has, dict.erase, dict.clear, dict.merge, dict.duplicate`。
t10 按 Appendix A 一次性重排整表（39..96）时，须保持每行 name/arity/variadic/caps 与 `host_thunk_table` 的
parity（枚举顺序同步），并同步以下硬编码当前位置的测试表：
`test_host_builtins.c` 的 `k_builtin_names/arity/caps/variadic` 与 `for i < 96` 的断言（只需按新顺序重排 96 行，
total 不变）；`test_hbi_gc.c` 的 `want[96]` 与两个 `names[96]`；`test_rnj_registry.c` 的 `want[96]`；
`test_rnj_gc.c` 的 `names[96]`；`test_collection_methods.c::test_registry` 目前断言
`j_host_core_table[77+i].id == 78+i`，重排后应改为 `j_host_core_table[70+i].id == 71+i`（其余断言不变；
`J_HOST_BUILTIN_COUNT=96`/`J_HOST_REGISTRY_SLOTS=105` 不变）。
