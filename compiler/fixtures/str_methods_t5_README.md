> **t12 更新（t8 F-3 修复）**：host builtin 表已按 Appendix A 最终顺序重排为 id 39..96
> （当前表就是最终表；`J_HOST_BUILTIN_COUNT=96` / `J_HOST_REGISTRY_SLOTS=105`，ABI=1）。
> 本文中“当前 id / 临时表尾 / 待 t10 重排 / 77/86 名单”等表述是当时 task 的历史记录；
> 最终映射与验证证据见 `compiler/fixtures/host_builtins_t12_README.md`。
# t5 实现报告：String 方法 v1（split / trim / find / replace / case / substr / repeat / join）

任务：t5（本 attempt 改派给 range-dev；string-dev 的未提交部分改动已在其基础上补齐/修正）。
依据：`docs/JADEER_RANGE_STDLIB_CONTRACT.md` §2.4、§2.5、§5（5.1–5.17）、§11、§12、§13、
§15.3、§16.2、附录 A（str.* 行 45–63）与附录 B。基线：`189962a` + t3/t4 已落地改动。
本任务只改 `compiler/src/`、`runtime-native/`、`compiler/fixtures/`；未改 `docs/`、
`runtime/crates/`、`build/selfhost/`、`benchmark/`。

## 0. 结论

- 19 个新 String 方法全部落地：`split`、`trim`、`trim_start`、`trim_end`、`trim_chars`、
  `trim_start_chars`、`trim_end_chars`、`strip_edges`、`contains`、`find`、`rfind`、
  `replace`、`to_upper`、`to_lower`、`substr`、`left`、`right`、`repeat`、`join`；
  `begins_with` 作为 `starts_with` 的别名（不新增 host 行）。既有 `starts_with`/
  `ends_with`/`s[i]`/`len(s)`/`in` 的行为与字节不变。
- 单位一律 Unicode 标量；ASCII 空白集合为 `' ' \t \n \r \v \f`（NBSP/全角空格不删）；
  `trim_chars*` 以 chars 为标量集合；大小写仅 ASCII；`find/rfind` 返回标量索引
  （空 needle：find→0、rfind→len(s)）；`substr` 默认 `len=-1`、`strip_edges(left=true,
  right=true)` 只允许尾随省略；所有方法 positional-only。
- 放大类方法 `repeat/join/replace` 结果 > `J_STD_STRING_MAX_BYTES`（16 MiB = `1<<24`）→
  `JR_ERR_RANGE` → `HostRange`（不可被语言 `except` 捕获；先校验、无部分结果）。
  `join` 动态非 String 元素 / 参数动态类型错误 → `JR_ERR_BAD_TAG`（VM 运行期错误）。
- 运行时：7 个共享 helper + 19 个 `HB_STR_*` dispatch 分支，纯读 JString（复用
  `j_string_scalar_offsets` 懒缓存，不改字节/cp_count/cp_offsets 语义）；结果均经
  `j_string_new`（先复制后分配）构造，stress-GC 安全；无变更时返回接收者本身（契约允许）。
- 编译器：Sema `builtin_method_type` 的 String 分支（含 optional 参数
  `make_method_type_optional`）；Lower 把新方法降为 `HirHostBuiltinCallExpr`（receiver 第
  1 实参，不重复求值）；emitter `host_builtin_arity` 追加 19 个名字的固定 arity
  （含 receiver；默认值在 lower 补常量，运行时永远定 arity）。未新增 opcode / 记录 tag；
  `.jbc` 格式与版本不变；未改既有方法 lowering/字节。
- bootstrap-safe：旧 seed `build/selfhost/stage1.jbc` 可编译当前 `compiler/src`（check ok）；
  candidate 由旧 seed 编出，且 candidate 自编译得字节相同 stage2。
- 旧源码 `.jbc` 字节兼容抽样 16 单文件 + 2 项目全部 SHA-256 相同。

## 1. 改动文件

### 1.1 runtime-native

| 文件 | 改动 |
|---|---|
| `src/host_builtins.c` | 枚举追加 `HB_STR_SPLIT…HB_STR_JOIN`（19 行）；`j_host_core_table[64]` 追加 19 行（`str.split`(2)、`str.trim`(1)、`str.trim_start`(1)、`str.trim_end`(1)、`str.trim_chars`(2)、`str.trim_start_chars`(2)、`str.trim_end_chars`(2)、`str.strip_edges`(3)、`str.contains`(2)、`str.find`(2)、`str.rfind`(2)、`str.replace`(3)、`str.to_upper`(1)、`str.to_lower`(1)、`str.substr`(3)、`str.left`(2)、`str.right`(2)、`str.repeat`(2)、`str.join`(2)，args 含 receiver）；thunk 45–63 / thunk table[64]；helper `host_scalar_byte_at`、`host_str_find_byte`、`host_str_find_scalar`、`HostScalarSet`/`host_scalar_set_has`/`host_str_trim_range`、`host_str_trim_impl`、`host_str_case_impl`、`host_str_arg_is_int`、`J_STD_STRING_MAX_BYTES`（共享定义见 runtime_internal.h）；`host_dispatch` 的 19 个 `case HB_STR_*`。既有 38 行/9 Host 类/既有 str.* 行为不变。 |
| `src/host_builtins.h` | `j_host_core_table[64]` 声明与注释。 |
| `src/runtime_internal.h` | `J_HOST_BUILTIN_COUNT 45 → 64`；共享 `J_STD_STRING_MAX_BYTES ((size_t)1 << 24)`（`#ifndef` 保护，t6/t7 可复用）。 |
| `CMakeLists.txt` | 追加 `test_string_methods` 目标（`tests/test_string_methods.c`，链接 `jadeer_rt`，ctest）。 |
| `tests/test_string_methods.c`（新增，本 attempt 修正/补强） | 942 checks：注册名/arity、split、trim 空白、trim_chars、find 家族、replace、case、substr/left/right、repeat/join、cp_offsets 缓存复用、GC stress、UTF-8 边界（U+007F/U+0080/U+07FF/U+0800/U+FFFF/U+10000/U+10FFFF、组合序列、NUL；非法 UTF-8 被 `j_string_new` 拒绝）、16 MiB 边界（恰好 16 MiB 通过 / +1 为 `JR_ERR_THROWN` HostRange）、动态 BAD_TAG。 |
| `tests/test_host_builtins.c` | t5 时先更新计数断言 `J_HOST_BUILTIN_COUNT==64`、`J_HOST_REGISTRY_SLOTS==73`（名单数组当时仍只列前 45 行，字符串行未入表；t6 已统一补齐到 77 行 / 86 slots，含 19 个 `str.*` + 13 个 t6 行）。 |
| `tests/independent/rnj_check.h`、`test_rnj_registry.c`、`test_rnj_gc.c`、`tests/host-builtins-independent/test_hbi_gc.c` | t5 时只更新了计数断言（名单数组未随 t5 扩展）；t6 已统一补齐：`test_host_builtins` 名单 45→77、`test_rnj_registry` want 45→77、`test_rnj_gc` names/handles 45→77、`test_hbi_gc` want 64→77 且 names/handles 45→77，计数 77 / 86。 |

### 1.2 compiler/src（仅旧 seed 支持的语法 → bootstrap-safe）

| 文件 | 改动 |
|---|---|
| `sema/sema.jde` | `make_method_type_optional(params, required, ret)`（尾随可省）；`builtin_method_type` 的 String 分支：`begins_with` 别名、`split`→`Array[String]`、`trim/trim_start/trim_end/to_upper/to_lower`→String、`trim_*_chars`、`strip_edges`(bool,bool; required 0)、`contains`、`find/rfind`→int、`replace`(String,String)、`substr`(int,int; required 1)、`left/right/repeat`(int)、`join(Array[String])`。既有 `starts_with/ends_with` 签名未变。 |
| `hir/lower.jde` | `builtin_method_param_types` 的 String 表（供实参期望类型/字面量消歧）：新方法参数类型；`lower_call` 的 `recv_type == "String"` 块追加 19 个方法（含 `begins_with`→`str.starts_with`）→ `HirHostBuiltinCallExpr`，receiver 为第 1 实参（先于实参求值、只 lower 一次），`std_name="String.<name>"`；尾随省略的默认实参在调用点补常量：`strip_edges` 补布尔 `true` 至 3 个实参、`substr` 补 `-1`；带关键字/spread/out 的调用保持 `unsupported_args=true`（Sema 已报三条之一）。 |
| `bytecode/emitter.jde` | `host_builtin_arity` 追加 19 个 `str.*` 名字的固定 arity（receiver 计入：1/2/3）；`emit_host_builtin_call` 既有精确 arity 检查不变。无新 opcode；旧 `starts_with/ends_with` 的原有发射路径未变。 |

### 1.3 compiler/fixtures（新增）

- 正例 7：`str_methods_t5_pos_split.jde`、`_pos_trim.jde`、`_pos_find.jde`、
  `_pos_case_slice.jde`、`_pos_repeat_join.jde`、`_pos_interactions.jde`、
  `_pos_utf8_bounds.jde`（本 attempt 新增）。
- 负例 5：`str_methods_t5_neg_types.jde`、`_neg_count.jde`、`_neg_forms.jde`、
  `_neg_nullable.jde`、`_neg_types2.jde`（本 attempt 新增）。
- 运行期错误 3：`str_methods_t5_rte_repeat_cap.jde`、`_rte_join_cap.jde`、
  `_rte_replace_cap.jde`。
- `str_methods_t5_check.ps1`（可重复执行的精确验证脚本，Pos/Neg/Rte 期望表；本 attempt
  追加了新正例/负例条目）；本 README。

## 2. 语义实现落点（对照契约 §5.3–§5.14）

| 方法 | 实现要点 |
|---|---|
| `split(delimiter)` | 空 delimiter：按 Unicode 标量逐一切片（`""`→`[]`）；非空：`host_str_find_byte` 在标量边界上从左到右找非重叠匹配（`memcmp`），保留全部空段（前导/尾随/相邻）；无匹配 → `[s]`（`""`→`[""]`）；分隔符可多标量/含 NUL/非 ASCII；返回新 `Array[String]`。 |
| `trim` / `trim_start` / `trim_end` | 从对应端删 6 个 ASCII 空白字节；只删两端，中间不动；NBSP/全角空格不动；无变化返回接收者。 |
| `trim_chars` / `trim_start_chars` / `trim_end_chars` | chars 按标量集合（重复/顺序无关，多字节/emoji 正常参与）；反复删边界标量直至不在集合；`chars==""` 不删；只删两端。 |
| `strip_edges(left=true,right=true)` | 布尔开关控制两端 ASCII 空白删除；`(true,true)=trim`、`(true,false)=trim_start`、`(false,true)=trim_end`、`(false,false)` 不变；默认由 lower 补 `true/true`。 |
| `contains` | `find != -1`；空 needle true（含 `""`）。 |
| `begins_with` / `starts_with` / `ends_with` | `begins_with`→同一 `str.starts_with` 行；既有 starts_with/ends_with 的 host 行为不变（字节前缀/后缀，空 true）。 |
| `find` / `rfind` | 标量索引；空 needle → 0 / len(s)；可重叠候选（find "aa" in "aaa"→0，rfind→1）；找不到 −1；结果 `JV_INT`。 |
| `replace(what, with)` | `what==""` → 接收者内容不变；否则全量非重叠左到右替换（替换文本不再扫描）；`with==""` 删除；UTF-8 字节精确（标量边界扫描）；结果 > 16 MiB → `JR_ERR_RANGE`（先统计、后分配，零部分结果）。 |
| `to_upper` / `to_lower` | 仅 ASCII A–Z↔a–z 字节映射；其余字节逐字节不变（含多字节标量/组合/NUL）。 |
| `substr(from, len=-1)` | n=标量数；`from<0 || from>n`→`""`；`len<0`→到末尾；否则 `min(len, avail)`；BigInt 越界安全（from 不 fits i64→`""`；len 不 fits 或负→到末尾）；`from==n`→`""`；结果字节 ≤ 输入。 |
| `left(length)` / `right(length)` | `length<=0`→`""`；`length>=n`→全串（接收者）；否则前/后 length 个标量；BigInt 负→`""`、大正→全串。 |
| `repeat(count)` | `count<=0` 或 `s==""`→`""`（空串任意 count 不分配）；非空且 count 不 fits i64 正数→`JR_ERR_RANGE`；`len*count > 16 MiB`→`JR_ERR_RANGE`；恰好 16 MiB 允许；按字节重复（标量序列完整）。 |
| `join(parts)` | receiver 为分隔符；`parts.len()==0`→`""`；按索引顺序连接；两遍：先校验每元素为 String（否则 BAD_TAG）并精确算总长（含分隔符），超 16 MiB→`JR_ERR_RANGE`（分配前失败）；空分隔符直接拼接；不修改 parts/接收者。 |

共用：`host_scalar_byte_at` 用 `j_string_scalar_offsets`（`count+1` 的 uint32 表；>4GiB
的极端回退逐标量扫描）；`host_str_trim_impl` 仅在 bytes 域处理单字节 ASCII 空白、
标量域处理 trim_chars；结果构造统一 `j_string_new`（先复制后分配）；临时缓冲 malloc/free；
stress-GC 下先后分配的结果通过 rooted array / args 根保护。

## 3. 调用语法、默认参数、诊断（实测，脚本内为精确期望）

- 默认参数：`strip_edges()`、`strip_edges(true)`、`substr(1)` 合法（补 true/true 或 -1）；
  关键字即使与概念参数同名也 `UnknownKeywordArgument`（如 `strip_edges(right=false)`、
  `substr(from=1)`）；`*`/`**` → `InvalidSpreadArgument`；`out` → `InvalidOutArgument`。
- 编译期负例（`jadeer check --json` exit 4、ok=false；`line:col code`，脚本 `$Neg`）：
  - `str_methods_t5_neg_types.jde`：`split(1)`/`left("1")`/`replace(1,"b")`/`trim_chars(1)`/
    `find(true)`/`substr(1.0)`/`contains(2)`/`begins_with(3)`/`repeat(1.5)`/`right(null)`/
    `join(Array[int])` → `CallArgumentType`（10 条）；`trim_chars("a","b")` → `CallArgumentCount`。
  - `str_methods_t5_neg_types2.jde`：`strip_edges(1)`、`substr(1,"x")`、`replace("a",1)`、
    `repeat("2")`、`contains(1)`、`right(true)`、`split(true)` → `CallArgumentType`；
    `to_upper(1)`、`trim_start(1)` → `CallArgumentCount`；`join(["a",1])` →
    `ArrayElementTypeMismatch`（既有的数组字面量期望类型模板，见 §4 偏差）。
  - `str_methods_t5_neg_count.jde`：`split()`、`split("x","y")`、`trim_chars()`、`trim("x")`、
    `replace("a")`、`replace("a","b","c")`、`left()`、`left(1,2)`、`join()`、`join([],[])`、
    `strip_edges(true,true,true)`、`repeat()`、`contains()`、`find("a",1)` → `CallArgumentCount`。
  - `str_methods_t5_neg_forms.jde`：keyword ×3、spread ×2 → `InvalidSpreadArgument`、out →
    `InvalidOutArgument`、keyword → `UnknownKeywordArgument`。
  - `str_methods_t5_neg_nullable.jde`：`String?` 上 `trim/begins_with/split/left` →
    `NullableAccess`（既有诊断）。
- 运行期错误（exit 1，stderr；Host* 不可被语言 except 捕获）：
  - `str_methods_t5_rte_repeat_cap.jde`：`Uncaught HostRange: str.repeat: range`。
  - `str_methods_t5_rte_join_cap.jde`：`Uncaught HostRange: str.join: range`。
  - `str_methods_t5_rte_replace_cap.jde`：`Uncaught HostRange: str.replace: range`。
- 动态类型错误（C 级测试）：非 String receiver/参数、非 int 的 int 参数、非 bool 的
  `strip_edges` 参数、非 Array / 元素非 String 的 `join`、越界 BigInt 语义 → 见
  `test_string_methods` 的 `JR_ERR_BAD_TAG` / `JR_ERR_THROWN` 断言。

## 4. 对契约的偏差 / errata（t10 记录）

1. **host 表行序（临时）**：t4 已把 7 个 `range.*` 追加在表尾（id 39–45，最终 64–70）；
   t5 的 19 个 `str.*` 行因此临时追加在其后（当前 id/行 46–64，`J_HOST_BUILTIN_COUNT=64`，
   `J_HOST_REGISTRY_SLOTS=73`）。**最终集成/t10 必须按附录 A 的最终顺序重排**：`str.*` →
   id 45–63、`range.*` → id 64–70，总 96 行 / 105 slots。`.jbc` 的 HOST_BUILTIN 按**名字**
   绑定，行为不受临时行号影响；C 测试硬编码的 64/73 名单届时需同步到 96/105。
2. **`join(["a", 1])` 的诊断码**：契约 §5.16 写 `CallArgumentType`，但把带类型的数组
   字面量直接传给 `Array[String]` 形参时，既有编译器的"期望类型"机制给出
   `ArrayElementTypeMismatch`（span=字面量元素）；改成 `var xs: Array[int] = [1,2];
   "a".join(xs)` 则是 `CallArgumentType`（两个用例都覆盖）。为不改既有诊断模板，保留此行为。
3. **未知 String 方法的诊断**：契约 §5.15 提到 `Split`（不存在）走 `UnknownMember`；但基线
   Sema 对 String 未知成员返回 `any`，最终由 emitter 报 `EmitError: method call not
   resolved to an instance method in minimal emitter: .Split`（旧 seed 实测同样）。为保持
   "既有诊断不变"未改该路径；方法名仍大小写敏感（`Split` 不存在）。
4. **`begins_with`**：没有 `str.begins_with` host 行，别名在 Sema/Lower 映射到
   `str.starts_with`（契约）。C 测试直接调 `str.starts_with`；语言 fixture 测别名。
5. **`J_STD_STRING_MAX_BYTES`**：定义放在 `runtime_internal.h`（`#ifndef` 保护），
   `host_builtins.c` 不再重复 `#define`；值 `(size_t)1 << 24`。仅作用于
   `repeat/join/replace`。
6. **无变化时返回接收者自身**（契约允许：身份不可观察）；所有方法绝不原地改字节。
7. `trim_chars("")`、`replace("", x)` 等空集合/空 needle 直接返回接收者内容。
8. `repeat` 对空串的任意 count（含 BigInt 巨大/负数）返回 `""`，不触发上限。

## 5. Fixtures 与覆盖（§15.3 STR 矩阵）

正例（`jadeer run` exit 0，stdout 精确匹配；脚本 `$Pos`）：
- `str_methods_t5_pos_split.jde`：空分隔符（ASCII/emoji/空/非 ASCII/组合/NUL/CRLF）、
  多字符分隔、空段（前导/尾随/相邻/仅分隔符）、重叠不复用、无匹配、分隔符更长、NUL 分隔、
  CRLF 分隔、返回新 Array 顺序。
- `str_methods_t5_pos_trim.jde`：trim 两端 6 字节空白/空/纯空白/中间保留；NBSP 与全角空格
  不删；trim_start/trim_end；trim_chars 系列自定义集合/重复/顺序/空集/多字节/emoji；
  strip_edges 四种 `(l,r)` + 缺省 + 单实参。
- `str_methods_t5_pos_find.jde`：contains/find/rfind 的 ASCII/空/重叠/多字节/NUL/emoji；
  begins_with/starts_with/ends_with；空 needle 约定；`-1` 与 `s[i]`/`substr` 组合；
  `in` 与 contains 一致；不修改接收者。
- `str_methods_t5_pos_case_slice.jde`：to_upper/to_lower ASCII-only（含 é/É/ß/CJK/emoji/NUL、
  空串）；substr 的 from 负/越界/len 负/0/大/多字节/NUL；left/right 负/0/大/多字节/NUL。
- `str_methods_t5_pos_repeat_join.jde`：repeat 0/负/空串/emoji/算术 count；join 空数组/
  单元素/空串分隔/多元素/空元素/变量数组/构建数组；split↔join 往返；replace 的
  身份/删除/重叠/不匹配/NUL/空串。
- `str_methods_t5_pos_interactions.jde`：receiver 只求值一次、方法链嵌套、默认参数、
  数组元素 receiver、split 结果 for-in（t4）、for String 与 split("") 计数一致、
  `Range`/索引与 `find/rfind/substr` 组合、int fast path（find 结果运算/len）、
  cp_offsets 复用、nullable String 收窄后使用。
- `str_methods_t5_pos_utf8_bounds.jde`（本 attempt 新增）：U+007F/U+0080/U+07FF/U+0800/
  U+FFFF 边界标量与 4 字节 emoji、组合序列、NUL；split("") 标量数/逐标量字节长度；
  find/rfind 标量索引；substr/left/right/trim_chars/replace/case/repeat 的标量切片；
  BigInt（`10^20`、`-10^20`）作为 substr/left/right 的 from/len（越界安全）；
  `repeat(big-big+2)` 等结果正确。

负例/运行期错误：见 §3（5 个负例文件、3 个 rte 文件）。

边界/UTF-8/GC（C 级）：`test_string_methods.c` —— 942 checks，含
`test_gc_stress`（stress 下 split/join/replace+trim/split("")；所有临时实参 root）、
`test_cache_reuse`（先 str.at 暖 cp_offsets 后反复 substr/find/rfind/left 结果精确且
接收者字节不变）、`test_utf8_boundaries`（四类长度代表与边界、非字符 U+FFFF/U+10FFFF 合法、
surrogate/overlong/truncated 被 `j_string_new` 拒绝）。

## 6. 验证命令与证据（仓库根）

```powershell
# 必需命令（在 VS2022 vcvars64 环境下；本 shell 的 cmake 不在 PATH）
cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc
runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src
# → "jadeer: check ok: compiler\src\main.jde"（exit 0；旧 seed bootstrap-safe）

# 由旧 seed 编出 candidate（不覆盖 build/selfhost）
runtime-native\out\build\x64-Release\jadeer-vm.exe build\selfhost\stage1.jbc --entry main `
  --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- `
  compiler/src/main.jde --emit-jbc build\t5\candidate.jbc --sema-root compiler/src
# → 1,298,117 B，SHA-256 AA9B73813F19E5F846E260FF388B06EF3FEABCCC0B5F33A63C62EC220B9E15D8
# candidate 再编译 compiler/src → candidate_stage2.jbc：字节/哈希相同（自编译固定点，临时目录）

powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\str_methods_t5_check.ps1 `
    -Stage1 build\t5\candidate.jbc
# → str_methods_t5: PASS (7 positive, 5 negative, 3 runtime-error)

powershell -NoProfile -ExecutionPolicy Bypass -File compiler\fixtures\range_for_t4_check.ps1 `
    -Stage1 build\t5\candidate.jbc
# → range_for_t4: PASS (10 positive, 14 negative, 4 runtime-error)   [t4 无回归]

ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure -j 4
# → 100% tests passed, 0 failed out of 35（含 test_string_methods 与 t4 的 test_range）

runtime-native\out\build\x64-Release\test_string_methods.exe
# → t5 string methods: all 942 checks passed
```

其它实测：
- `scripts\test-jadeer-cli.ps1 -Jadeer <jadeer.exe> -Vm <jadeer-vm.exe> -Stage1 build\t5\candidate.jbc -SkipSlow`
  → `ALL 844 assertions passed`。
- `scripts\test-jadeer-project-commands.ps1 -Jadeer <jadeer.exe>`（`JADEER_STAGE1=candidate`）
  → `passed=690 failed=0 skipped=1`，`RESULT PASS`。
- 旧源码 → `.jbc` SHA-256 相同（旧 compiler=`build/selfhost/stage1.jbc`，新=`build/t5/candidate.jbc`；
  同源同路径）：`jbc_smoke`、`jbc_while`、`jbc_fs_bytes`、`jbc_class_ctor`、`jbc_class_inherit`、
  `jbc_containers_frontend`、`jbc_container_dict`、`jbc_container_set`、`jbc_container_tuple`、
  `jbc_enum`、`jbc_phase2_std`、`jbc_phase2_utf8_float`、`jbc_phase2_ops`（starts_with/ends_with）、
  `closures_t2_l22_capture_for_loop_variable_per_iteration`、`exc_t3_finally_matrix_pos`、
  `batch1_t2_flow_pos`（旧 range）全部 SAME；项目模式 `call_t3_project`、`gen_t2_project` SAME。
- `jadeer-jbc validate build/selfhost/stage{1,2,3}.jbc` 均 `valid`（新 runtime 可加载旧镜像）。
- 独立测试 `x64-Release-independent` 重建通过；`test_rnj_registry/call/format/error` 4/4 通过。
  `test_rnj_gc.exe` 通过（t5 时 `rnj gc OK (25847 checks)`）。
  `x64-Debug-host-builtins-independent` 的 `test_hbi_gc` 重建并运行通过
  （t5 时 `hbi gc OK (26979 checks)`）。**t6 后**这些名单/计数统一为 77 行 / 86 slots：
  RNJ 4/4 通过、`test_hbi_gc` `hbi gc OK (27294 checks)`（见 `std_t6_README.md`）。

## 7. 给 t8 / t9 / t10 的交接

- **t8**：按 §6 重建 candidate 后重跑 t5 脚本、t4 脚本、ctest、旧字节抽样与 CLI/项目命令脚本；
  独立 C 级验证 `test_string_methods`；如需 oracle parity，for String 属语义无分歧候选，
  其余 String 新方法为 native 扩展（oracle 未改；本任务未运行 oracle）。
- **t9**：审核 §4 的偏差（尤其 host 行序、join 字面量诊断码、未知 String 方法诊断）、
  `test_string_methods.c` 的修正是否合理（原 string-dev 测试存在测试自身的期望错误，
  本 attempt 已修正并新增 UTF-8 边界/17 个 fixture 条目）、以及 bootstrap-safe。
- **t10**：把 `str.*` 行重排到附录 A 的最终 id 45–63（`range.*` 64–70；总 96 行/105 slots），
  同步 docs（String 方法、`J_STD_STRING_MAX_BYTES`、errata §4），重跑固定点与 benchmark。
