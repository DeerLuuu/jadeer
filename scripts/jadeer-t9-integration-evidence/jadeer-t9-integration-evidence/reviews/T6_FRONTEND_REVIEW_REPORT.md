# t6 审核报告：闭包 / lambda / 函数值 / Callable 前端（Parser/AST/Sema/HIR/lowering/link）

- 审核员：reviewer（GLM 5.4 独立审核员，团队 jadeer-closures）
- 任务：t6（审核 t2 前端实现）；依赖：t1 契约、t5 独立验证
- 日期：2026-12-23；工作树：`S:\jadeer`（HEAD 52c8dc1 + 批次 6 工作树改动，`git status --short` 403 行）
- 结论：**verdict = pass**（无阻塞项；9 条非阻塞发现，其中 3 条建议在 t9 集成前以修复或 errata 关闭）
- 约束遵守：未修改任何生产源码 / `build/selfhost/**` / oracle；全部证据写在本目录 `C:\temp\jadeer-t6-review\`。

---

## 1. 审核范围与方法

静态审查 `compiler/src` 的 t2 改动（`git diff HEAD -- compiler/src`，前端 11 文件中除 `bytecode/emitter.jde` 外的全部：
`parser/parser.jde`、`ast/ast.jde`、`ast/dump.jde`、`ast/view.jde`、`sema/sema.jde`、`hir/hir.jde`、`hir/lower.jde`、
`hir/link.jde`、`hir/project.jde`、`hir/dump.jde`）并与 `docs/JADEER_CLOSURES_CONTRACT.md` §2–§5、§6.3、§7、§8、§9 B/C/D 组逐条对照；
动态验证分四层：

1. 独立构建单 stage 候选（旧 seed → 当前 `compiler/src`），validate，跑全部官方门禁；
2. 旧回归差分（434 旧 fixtures `check --json` 旧 seed vs 候选；70 个旧程序 `--dump`/`--hir` HEAD 源码 vs 工作树）；
3. 自写独立探针 **329 条**（4 轮，单文件 + 8 个多文件项目），覆盖语法/类型/捕获/作用域/DA/只读/调用绑定/方法引用/
   动态调用/D-01/D-02/泛型/trait/interface/abstract/异常/match/with/跨模块/旧特性交互；parity 探针同时与 oracle 对拍
   （stdout 逐字节、oracle 拒绝 ⇔ native 拒绝且 code 相交、L1 级 code+message+span 逐项）；
4. 复跑实现者门禁（t2 fixtures 202、t3 运行期 fixtures 127）与 oracle 重放（202/202、`gen_cases --check` 0 differ）。

---

## 2. 独立构建与门禁证据

| 项 | 结果 |
|---|---|
| 旧 seed | `build/selfhost/stage1.jbc` 1,235,294 B / sha256 `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9`（stage1=stage2=stage3；审核前后未变） |
| 单 stage 候选（本审核独立构建） | `runtime-native\out\build\x64-Debug\jadeer.exe build compiler\src\main.jde --sema-root compiler\src -o C:\temp\jadeer-t6-review\candidate_t6.jbc`：exit 0，254 s，`candidate_t6.json` ok=true errors 0；**1,279,731 B / sha256 `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`**（与 t3/t4/t5 记录的字节相同）；`jadeer-jbc validate` → `valid`，exit 0（bootstrap-safe：旧 stage1 可编译含 lambda/Callable 代码的新编译器源码） |
| oracle 重放 | `python docs\probes\closures\run_probes.py` → `oracle probes: 202 run, 202 passed, 0 failed`；`gen_cases.py --check` → `measure check: 202 cases, 0 differ`（cases.json 未被改写，mtime 不变） |
| 官方 native 门禁（本候选） | `compare_native.py --stage1 candidate_t6.jbc` → **`native compare: 195 selected, 195 passed, 0 failed (ext,parity,reject_ok)`**；`--native-class info` → 7/7 记录（`compare_native_full.{log,json}`、`compare_native_info.{log,json}`） |
| 旧回归差分（`legacy_diff.py` → `legacy_diff.log`、`legacy_differential.json`） | `compiler/fixtures/*.jde` 去 `closures_*` 共 **434** 个：旧 seed vs 候选 `check --json` 的 (exit, ok, total, 每条 phase+code+message+span+module 排序签名) **434/434 相同**（旧 seed 下 134 个 ok）；70 个旧程序（class/generics/match/with/except/trait/interface/enum/project/nullable/flow 等关键字采样）`--dump`（AST）**0 差异**、`--hir` 去掉 Function 头新增的 4 个稳定字段后 **0 差异**，旧程序无 `boxed=true` |
| 实现者门禁独立复跑 | `closures_t2_tests/run_frontend_tests.py` → 202/202；`closures_t3_tests/closures_t3_run_tests.py --stage1 candidate` → 127/127 |
| 稳定工作树 | `git status --short` 审核前后 sha256 相同（`04DCAFFF…`，403 行，0 差异）；`build/selfhost/*` 与 `fixpoint.txt` 未变 |

---

## 3. 独立探针（`probes*/`，harness `harness/probe_run.py`，报告 `report_probes*.json`）

| 轮 | 探针数 | 通过 | 失败 |
|---|---|---|---|
| probes1（语法 p、类型 t、引用 r、D-02 ro、动态调用 d） | 221 | 220 | 1（p09 → 发现 F-1） |
| probes2（模块限定/`null is`/span/泛型上界） | 37 | 37 | 0 |
| probes3（self/super、泛型、static、match/with、项目模式） | 47 | 47 | 0 |
| probes4（from-import D-02、可空 Callable 形参、复合赋值捕获、传递捕获、逃逸） | 24 | 24 | 0 |
| **合计** | **329** | **328** | **1** |

`@info` 探针不判失败但记录诊断/输出，用于确认 §4 的发现。要点核对结果（均与契约/oracle 一致）：

- **Parser**：block 体仅深度 0（调用实参/数组字面量/圆括号内 block 体均 parse 拒绝）；表达式体归一化；语句开头 `func(` → parse 错误；
  `return` 作表达式体、缺 `->`、缺形参类型、尾随逗号、`_` 形参（ReservedName）、`async func(`、`func[T](`、体内命名函数、`await` 均 reject；
  `lambda` 仍是普通标识符；形参表内可换行；`ordinal` 按 `func` 记号源码顺序（嵌套/跨类体/跨函数/跨模块各自从 0），
  `<closure main$lambda$N>` / `<closure lib$lambda$N>` 与 HIR 函数名一致；AST dump/view 打印 ordinal/expression_body/参数+类型/返回类型/body。
- **Callable 类型**：所有类型位置（字段/static var/模块 var/形参/返回/容器/泛型实参/`[T: Callable]`/`Callable?`）；`Callable[int]` → TypeArgumentCount；
  裸 `Callable` → UndefinedName；`any→Callable` TypeMismatch / `as Callable`；`int as Callable`、`f as any` → InvalidTypeTest；
  `null→Callable` NullLiteralNotAllowed；`==`/`+`/条件/字典键/Set/成员/raise/`case Callable()`/字面量模式 码均与 oracle 一致；
  `is Callable` 对 int/String/类实例/Callable/`Callable?`/Tuple 与 oracle 逐字节相同；`in`/容器深相等、`as Callable?` 失败得 null、
  未捕获 `as Callable` 失败 exit 1；标量 `as int/float/bool/String`/`as int?` 与 oracle stdout 逐字节一致（t25），`String as int` 仍 InvalidTypeTest；
  const Callable（模块/类/局部/无标注/`Array[Callable]`）→ NotConstantExpression。
- **函数/方法引用**：顶层/静态（`C.stat`、`Sub.stat`、`G[int].s`、类体内裸静态名）/绑定（`p.m`、`self.m`、裸 `m`）/泛型函数/泛型类方法/
  trait 复制方法（使用类名）/`from lib import` 全部 print 格式与运行结果与 oracle 逐字节一致；c12 静态解析变体（`b.m` → Base.m、`b.m()` 虚分派）
  一致；接收者恰求值一次（`make().inc`）；拒绝表 ce01/ce02/ce07（内建方法）/ce03/ce04/ce10/ce11/ce12/ce13/ce15/ce16 码一致，
  其中 ce01/ce02 的 message+span 逐字一致（`new`、`len`）。D-02：默认/`*args`/`**kwargs`/`out` 目标（顶层/绑定/静态/模块 var 初始化器）→
  `UnsupportedCallableSignature`（message 模板逐字、span=被引用名），oracle 均接受（reject_ok）；泛型目标与直接调用不受影响。
- **动态调用**：关键字 → `UnknownKeywordArgument`@名字；`*`/`**` → `InvalidSpreadArgument`@实参（span 含 `*`）；`out x` → L1 逐字
  `dynamic calls do not support explicit 'out' arguments`，span `6:13-18` 与 oracle caret 投影相同；未收窄 `Callable?` → L1 逐字，span=整个调用；
  结果 `any` 用于初始化/赋值/实参 → TypeMismatch（与 oracle 码一致），`var r: any`/`as int`/`print`/链式调用正常；
  实参先求值再绑定失败（`caught 2`）、目标体不执行（`caught 0`）；字段/数组元素/`Callable` 形参/`[T: Callable]` 的 T 作 callee 均 OK；
  `(f)(1)` 与 `(print)(1)` native 与 oracle 同样接受。
- **捕获**：共享 cell 双向可见、晚绑定、`for`/`while` 体内每轮新 cell（循环变量声明在循环外则单 cell）、三层传递捕获、局部 const/带类型 for 变量/
  except 绑定/match 绑定（整值与类模式子绑定、rest 绑定、guard）/with 别名捕获与逃逸；捕获点 DA（条件分支单侧赋值/循环体赋值 → `CaptureNotInitialized`，
  与同位置读取 `UnassignedLocal` 一致）；只读 with/match 绑定在 lambda 内写 → `AssignToConst`；`break`/`continue` 越界 → BreakOutsideLoop/ContinueOutsideLoop，
  lambda 内自有循环可 break/continue；`self`/`super` 仅实例方法（含 `_init`、嵌套 lambda）合法，模块级/字段初始化器/static 内 → InvalidSelfUse，
  `super.m` 作值 → InvalidSuperUse；lambda 参数遮蔽外层、体内同名局部/内层块遮蔽、`var` 同名形参 → DuplicateName（与具名函数一致）；
  捕获后声明 → UndefinedName；递归/互递归（可空 Callable cell）、模块 var/static var 读写在调用时生效、复合赋值捕获（`+=`）正常。
- **交互**：泛型函数/类/方法中的 lambda（形参/返回类型含 T 擦除）、`ident[Callable](lambda)`、`Box[Callable]`、接口回调、abstract 覆写返回捕获 self 的 lambda、
  trait 方法返回 lambda/带 Callable 形参、异常穿 lambda、lambda 内 try/finally return、lambda 内/外 with/match/异常处理、`static var`/模块 var 中的 lambda。
- **跨模块**：lib 返回闭包跨模块存活并修改 cell；main 传 lambda 给 lib；`import lib as l` 的函数值/直接调用；模块级 lambda 名按模块计数
  （`main$lambda$0/1`、`lib$lambda$1`）且 link 后 `function_index` 重定位正确；lambda 诊断归属到源模块（lib/main 各自）。
- **HIR（§6.3，oracle 运行编译器 `--hir`）**：`HirFunction{name="main$lambda$0", is_lambda=true, capture_count=3, is_method=false, owner="B",
  self_type="B", self_index=1, has_super_target=true, super_target_index=0}`；locals = [参数 c][捕获 self/a/b（boxed=true, kind="capture"）][体局部]；
  `Lambda(function_index=3, capture_slots=[0,1,2])`；外层被捕获 local `boxed=true`，未捕获 local 不标；`Call(kind="callable", type="any")`；
  super 调用在 lambda 内 `kind="super"` 接收者为 self 捕获槽；运行结果 120 正确。

---

## 4. 发现（均非阻塞；按严重度）

### F-1（low，契约偏差，建议 t9 前修复或登记 errata）括号内换行的表达式体 lambda 被 parse 拒绝

- 复现：`probes\p09_expr_body_newline_inside_parens.jde`
  ```
  func apply(f: Callable) -> int:
      return f(1) as int
  func main() -> void:
      print(apply(func(x: int) -> int:
          x + 1))
  ```
  `jadeer check p09.jde --json`（候选）→ exit 4，`parse UnexpectedToken` **"a lambda expression body must be on the same line as ':'"**（5:9）。
- 期望（契约 §3.2 "冒号后同一逻辑行上的单个表达式"；§3.3(4) "否则按普通表达式解析一个 expr（同一逻辑行；遇到换行且不在括号内即结束）"；
  §3.5 仅 "表达式体跨行**且不在括号内**" 为语法错误）：括号内 lexer 不产生 NEWLINE，表达式体应可从下一物理行开始并求值为 2。
- 实际：`parser.jde parse_lambda` 额外检查 `body_first.span.start_line > colon_tok.span.start_line` 一律报错；t2 README §2.3 把它写成规则（"括号内换行 = 语法拒绝"），
  但契约 §13 errata 为空。两种关闭方式任选：(a) 删除该检查（按契约接受）；(b) 在契约 §13 追加 E-xx 并补一条 ext reject 探针。

### F-2（low，L2 诊断码）`return f(1)`（动态调用结果返回给具体类型）码为 TypeMismatch 而非契约表列的 ReturnTypeMismatch

- 复现：`probes1\d08_return_any_to_int.jde`
  ```
  func g(a: int) -> int:
      return a
  func h(f: Callable) -> int:
      return f(1)
  func main() -> void:
      pass
  ```
  native：`sema TypeMismatch 4:12-16 "cannot initialize a value of type int with any"`；oracle：`ReturnTypeMismatch 4:12 "returned a value of type any but the function returns int"`。
  契约 §7.3 L2 表把该 oracle 文案列在 `ReturnTypeMismatch` 行（"any 返回给 int"）。202 条探针只固定了 ce32（void 返回值）与 ce34（var 初始化），
  此形态未被门禁覆盖，故 195/195 不受影响。
- 附带：`r = f(1)`（赋值）与 `take(f(1))`（实参）也使用 "cannot initialize …" 文案（赋值场景 oracle 为 "cannot assign …"；实参场景 native 同时报
  `CallArgumentType` + `TypeMismatch`，oracle 只报 CallArgumentType）。码在赋值/实参场景仍属 oracle primary codes（L2 可过），仅 return 场景码不同。
- 建议：`check_return_stmt` 对动态调用结果按 `ReturnTypeMismatch` 报（或 `check_expr_expected` 的后置检查在 return 上下文让位）。

### F-3（low–medium，native 独有扩展的不完整；无 parity 影响）模块限定的 Callable 变量/调用结果作 callee 以及 D-02 在 `lib.x` 形态下失效

- 背景：`import lib` / `import lib as l` 的成员在 Sema 中注册为 `SymbolKind.Unknown`（`declare_imports` 注释："模块别名成员语义尚未接入；先注册为 unknown"），
  由 Lower 自行解析；t2 新增了 `lib.f`/`l.f` 函数值与直接调用、`lib.var` 读取（`HirGlobalExpr`）。oracle 对一切 `lib.x` 报 `UnsupportedSemanticFeature(ModuleValue)`，
  所以不是 parity 问题。
- 复现（`w2\` 项目，lib.jde 含 `add`、`var lib_cb: Callable = add`、`mk() -> Callable`、`bad(a: int, b: int = 2)`）：
  1. `print(lib.lib_cb(1, 1))` / `l.lib_cb(1, 1)`：Sema 0 诊断，**emit `EmitError: method call not resolved to an instance method in minimal emitter: .lib_cb`**（+ `print argument type ''`），exit 4；
     而 `var f: Callable = lib.lib_cb; print(f(1, 1))` 正常输出 2。原因：callee `sema_type` 为 ""（Unknown），`lower_call` 走不到 `kind="callable"`。
  2. `print(lib.mk()())` / `l.mk_inc()(5)`：**emit `EmitError: call kind not supported in minimal emitter: expr`**；`from lib import mk; mk()()` 与本地 `mk()()` 正常。
  3. `var f: Callable = lib.bad; print(f(1))`：**接受**（D-02 未在引用点拒绝，因 Sema 看不到签名），运行期 `Uncaught TypeError: too many positional arguments` exit 1（声明 arity 2），而不是编译期 `UnsupportedCallableSignature`。
- 期望：契约 §5.7 声称 `import lib`/`import lib as l` 的"模块级 Callable 变量等全部合法"，D-02 要求"Sema 在引用点拒绝"；t2 README §4 也声称模块限定的模块级 var 读取已 lowering。
  至少应：(a) Sema 解析模块限定导出（给 `lib.x` 真实类型并做 D-02），Lower 对 `global` 导出的 callee 生成 `kind="callable"`；或 (b) 在 Sema 以明确诊断拒绝这些形态，而不是 emit 兜底。
- 影响评估：仅 native 独有（oracle 拒绝）形态；不影响 195/195、旧回归、bootstrap；非阻塞，建议 t9 或后续批次处理。

### F-4（low，既有缺口，契约 §6.4(7) 提及）`x is Callable?` 被拒

- `var f: Callable = g; print(f is Callable?)` → native `InvalidTypeTest "'Callable?' is not a supported 'is' target type"`；oracle 接受（true）。
- 这是 native 既有通用缺口（旧 seed 同样拒绝 `p is P?`、`p is int?`，oracle 均接受），非 t2 引入；契约 §6.4(7) 写了"`is Callable?` 同"但无探针。建议登记 errata 或补实现。

### F-5（info，既有）`null is Callable` / `null is P` native 接受，oracle 报 `NullLiteralNotAllowed`（旧 seed 同样接受；与闭包无关）。

### F-6（info，属 t3/t7 范围）动态调用编号错误的 TypeError 文案对调

- `var f: Callable = g`（`g(a: int)`）：`f()` → native "too many positional arguments"（oracle "missing required argument 'a'"）；`f(1, 2)` → native "missing required argument"（oracle "too many positional arguments"）。
  lambda / 模块限定目标同样对调。根源：契约 §6.4(5) 伪码的分支标签写反，t3 按伪码实现。D-04 不逐字门禁，但建议 t7 复核并在 t9 修 emitter + 契约 errata。

### F-7（info，级联诊断）`f[int](1)` / `var f: Callable = id[int]`（`f: Callable`）除匹配码（NotIndexable / InvalidCallableTarget）外，还多报
`InvalidCallableTarget: builtin function 'int' cannot be used as a function reference`（把 `int` 当作值引用）。L2 只要求命中一码，不影响门禁；文案级联可清理。

### F-8（info）`with func() -> Res: Res.new():` 以 lambda 作 with 项头部 → parse 错误（`can_start_expr()` 不含 `Func`）。语义上 Callable 不是上下文管理器，
括号形式 `(func() -> Res: Res.new())` 可解析；无实际影响。

### F-9（info，既有）`lib.nope` / `lib.nope(1)`（模块限定但不存在的成员）Sema 0 诊断、emit 报错（旧 seed 相同，见 F-3 背景）。

---

## 5. 静态审查备注（未形成 finding）

- `parse_lambda`/`parse_lambda_param` 的错误恢复路径与既有 `parse_func_after_keyword`/`parse_param` 同构；`delim_depth` 在 `parse_call_args`/`parse_paren_expr`/
  数组/索引/花括号字面量成对增减，与 lexer 的括号计数一致（语句头 `if/while/for/match` 经 `parse_expr` 消费括号）。
- `check_lambda` 保存/恢复 flow、return 类型、loop/outcome 栈、handler/try 栈、dead 标记；新帧 id 与 `Scope.frame_id` 配合实现按 Symbol 身份的传递捕获；
  捕获点 DA 用入口处的 outer flow clone；`seed` 外层绑定仅影响 lambda 内读取不再重复 DA；`params_validated` 防止不动点探针轮重复报形参诊断。
- `note_capture` 在名字读取、简单赋值目标、复合赋值目标、out 左值根名、`self`/`super`/裸实例成员处均调用；模块/静态/导入/函数名不捕获。
- `is_assignable`/`join`/`same_nonnull`/条件检查把内部 `Function` 签名视图视同 `Callable`；`any → Callable` 不隐式；`is_supported_as_target` 追加标量与 `Callable?`。
- Lower：`lower_lambda_expr` 在切换作用域前解析外层捕获槽并置 `is_boxed`；`LambdaExpr` 参与泛型擦除遍历；`LowerScope.find` 反向扫描保证后声明同名局部遮蔽捕获；
  方法引用 `HirMethodRefExpr` 静态解析（`find_method_in_hierarchy`，不经接口）；`current_method_class()` 对捕获 self 的 lambda 返回所属类，`is_method` 保持 false；
  link 对 `HirLambdaExpr`/`HirMethodRefExpr` 按 `module_name` 重定位并递归 receiver。
- `hir/dump.jde` 对所有程序的 Function 头追加 `is_lambda/capture_count/has_super_target/super_target_index` 四个稳定字段（契约 §6.3 允许"仅多稳定空字段"）；
  已验证旧程序 `--hir` 无其它差异，仓库内无依赖 `--hir` 全文的 golden 测试（CLI 不暴露 `--hir`）。

---

## 6. 复现命令（仓库根 `S:\jadeer`）

```powershell
# 候选（本审核独立构建，已存在）
runtime-native\out\build\x64-Debug\jadeer-jbc.exe validate C:\temp\jadeer-t6-review\candidate_t6.jbc
$env:JADEER_STAGE1 = 'C:\temp\jadeer-t6-review\candidate_t6.jbc'
python docs\probes\closures\compare_native.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 $env:JADEER_STAGE1
python docs\probes\closures\run_probes.py
python docs\probes\closures\gen_cases.py --check
python compiler\fixtures\closures_t2_tests\run_frontend_tests.py --report C:\temp\jadeer-t6-review\t2_frontend_report.json
python compiler\fixtures\closures_t3_tests\closures_t3_run_tests.py --native runtime-native\out\build\x64-Debug\jadeer.exe --stage1 $env:JADEER_STAGE1 --report C:\temp\jadeer-t6-review\t3_run_report.json
# 旧回归差分（434 check --json + 70 dump/--hir）
python C:\temp\jadeer-t6-review\harness\legacy_diff.py
# 独立探针（4 轮）
python C:\temp\jadeer-t6-review\harness\probe_run.py runtime-native\out\build\x64-Debug\jadeer.exe C:\temp\jadeer-t6-review\candidate_t6.jbc runtime\target\release\jadeer.exe C:\temp\jadeer-t6-review\probes C:\temp\jadeer-t6-review\report_probes1.json
# （probes2/3/4 同理）
Remove-Item Env:JADEER_STAGE1
```

发现复现：F-1 `probes\p09_expr_body_newline_inside_parens.jde`；F-2 `probes1` 中的 `d08_return_any_to_int.jde`（`probes\d08_…`）；
F-3 `probes2\q04…q08`、`probes3\s42_project_module_qualified_callable_var_call`、`s43_project_d02_via_module_qualified_ref`；
F-4/F-5 见 §4 内联源码；F-6：`func g(a: int) -> int: return a` + `var f: Callable = g`，`try: var r: any = f() except TypeError as e: print(e.message)`
→ native 输出 "too many positional arguments"（oracle "missing required argument 'a'"），`f(1, 2)` 反之（`w2\` 手工复现，见 §4 F-6）。

---

## 7. 文件索引（`C:\temp\jadeer-t6-review\`）

- `candidate_t6.jbc` / `candidate_t6.json` / `candidate_t6_build.{log,meta}` / `candidate_t6_validate.log`
- `compare_native_full.{log,json}`、`compare_native_info.{log,json}`
- `legacy_diff.log`、`legacy_differential.json`、`head_src/`（`git archive HEAD compiler/src` 导出，只读对照）
- `probes/`、`probes2/`、`probes3/`、`probes4/` 与 `report_probes{1,2,3,4}.json`、`run1.log`、`run_probes{2,3,4}.log`
- `harness/`：`probe_run.py`、`legacy_diff.py`、`gen1..6.py`（探针生成）、`show_fail.py`/`show_ids.py`
- `t2_frontend_report.json`、`t3_run_report.json`、`git_status_before.txt`、`git_status_after.txt`
- `sema_diff.txt`、`lower_diff.txt`、`hir_small_diff.txt`（审核用 `git diff` 快照）
