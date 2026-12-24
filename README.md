# Jadeer

Jadeer 是一门面向本地软件的静态类型编程语言：源码（`.jde`）编译为 `.jbc` 字节码镜像，再由 C11 编写的原生虚拟机执行。

公开仓库 `DeerLuuu/jadeer` 是一套**纯 native VM + 自举固定点 + 统一命令行工具**发布，包含：

- **自举编译器**（`compiler/`）：用 Jadeer 自己编写的 Lexer、Parser、AST、Sema、HIR、链接器、`.jbc` v2 发射器与结构化诊断输出；
- **原生运行时**（`runtime-native/`）：C11 实现的 `jadeer_rt`（**默认开启的自动垃圾回收**、值与容器、类与对象、VM、`.jbc` 加载/校验、Host Builtins）及三个命令行工具：统一入口 **`jadeer`**（`new` / `init` / `build` / `run` / `check`）、**`jadeer-vm`**、**`jadeer-jbc`**；
- **固定点种子**（`build/selfhost/`）：可直接由 `jadeer-vm` 执行的 `stage1.jbc`、`stage2.jbc`、`stage3.jbc` 与 `fixpoint.txt`。

**公开版本只通过 native VM 运行自举编译器镜像，只需要 C11 原生工具与仓库附带的固定点种子；`jadeer` 自身不依赖 Rust、Node 或任何第三方库。**

**新用户最小运行集合（2026-12-23 起）：只需三个文件** —— `jadeer.exe`、`jadeer-vm.exe`、`stage1.jbc`（放在同一目录即可）。不需要 `compiler/src/`、`unicode_scalars.txt`、Rust 或 Node：Unicode 标量资源由 `jadeer-vm.exe` 在运行时按需合成（仅在真实 `compiler/src/lexer/unicode_scalars.txt` 不存在时；真实文件优先）。详见 [docs/JADEER_UNICODE_RESOURCE_ADR.md](https://github.com/DeerLuuu/jadeer-docs)。

```powershell
.\jadeer.exe new demo          # 生成 demo\main.jde（90 字节模板），不生成 git/清单，不联网
cd demo
..\jadeer.exe run main.jde     # 输出 Hello, Jadeer!
```

`jadeer new <path>` 创建新项目目录（路径必选；目标可不存在或为已存在空目录；自动补齐缺失父目录，拒绝非空目录/非目录/文件系统根，绝不覆盖）；`jadeer init [path]` 为已有目录补上同一个 `main.jde`（默认当前目录，绝不创建目录；已有 `main.jde` 仅在内容逐字节等于模板时幂等成功，否则报告冲突）。两者只支持 `-h`/`--help`，成功退出 0、用法错误 2、路径/冲突/I/O 错误 3；完整契约见 [docs/JADEER_PROJECT_COMMANDS_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/project-commands/)。

## 在线文档

- **GitHub Pages**：<https://deerluuu.github.io/jadeer-docs/>
- **独立文档仓库**：<https://github.com/DeerLuuu/jadeer-docs>（MIT License）
- **Jadeer 主仓库**：<https://github.com/DeerLuuu/jadeer>（MIT License）

文档覆盖纯 native 快速开始、当前语言子集、标准库、自举编译器、原生运行时、工具与诊断、下一阶段路线；所有未实现能力明确标注。

## 快速开始（纯 native）

> 只拿到了三个发行文件（`jadeer.exe`、`jadeer-vm.exe`、`stage1.jbc`）？直接看上面的最小运行示例即可，无需构建。以下是从源码构建工具链的步骤。

需要 **Windows x64、Visual Studio 2022（含 C++ 桌面工作负载与 CMake）**。

```powershell
git clone https://github.com/DeerLuuu/jadeer.git
cd jadeer

cmake -S runtime-native -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target jadeer jadeer-vm jadeer-jbc
```

创建 `hello.jde`：

```jadeer
func main() -> void:
    print("Hello, Jadeer!")
```

用统一命令 `jadeer` 运行（推荐；可在任意 cwd 执行，工具链按可执行文件位置自动定位）：

```powershell
.\build\Release\jadeer.exe run .\hello.jde
.\build\Release\jadeer.exe build .\hello.jde -o .\hello.jbc
.\build\Release\jadeer.exe check .\hello.jde
```

输出 `Hello, Jadeer!`。`jadeer` 的退出码：`0` 成功、`1` 运行期未捕获异常、`2` 用法错误、`3` 环境/工具链/输入错误、`4` 编译失败、`5` 运行期失败；编译失败时不会发布或改动 `.jbc`。

结构化诊断（`schemaVersion 1`，契约见 [docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/cli-diagnostics/)）：

```powershell
.\build\Release\jadeer.exe check .\hello.jde --json                                # JSON 文档到 stdout
.\build\Release\jadeer.exe build .\hello.jde -o .\hello.jbc --diagnostics-json .\diag.json
```

项目模式（多模块）：

```powershell
.\build\Release\jadeer.exe run .\app\main.jde --sema-root .\app -- arg1 arg2
```

底层等价命令（`jadeer` 内部即如此驱动 `jadeer-vm` + `stage1.jbc`；直接调用时请留意下方的退出码提示）：

```powershell
.\build\Release\jadeer-vm.exe .\build\selfhost\stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- .\hello.jde --emit-jbc .\hello.jbc --diagnostics-json .\diag.json
.\build\Release\jadeer-jbc.exe validate .\hello.jbc
.\build\Release\jadeer-vm.exe .\hello.jbc
```

> 直接经 `jadeer-vm` 运行编译器镜像时，编译失败仍不会改变 VM 的退出码（仍为 0）；脚本请使用统一 `jadeer build/check/run` 的退出码，或读取 `--diagnostics-json` 文档的 `ok` 字段。`jadeer` 在任意 cwd 都能找到 `stage1.jbc` 与 `jadeer-vm`；Unicode 标量资源由 `jadeer-vm.exe` 提供（真实 `compiler/src/lexer/unicode_scalars.txt` 存在时照旧读取它；不存在且路径精确匹配时由 VM 按算法合成 4,382,592 字节表），因此**直接用 `jadeer-vm` 运行 stage1 不再要求仓库根 cwd，也不需要 `compiler/src`**。`JADEER_SOURCE_ROOT` 仍是可选的旧布局覆盖：显式设置后必须有效；未设置时若在可执行文件祖先中找到含该文件的旧源码根，编译器的 cwd 仍设为该根，否则使用调用方 cwd。详见 [docs/JADEER_UNICODE_RESOURCE_ADR.md](https://github.com/DeerLuuu/jadeer-docs)。

## 统一 `jadeer` 命令

```text
jadeer new <path>                      # 新建项目目录 + main.jde（仅 -h/--help）
jadeer init [path]                     # 初始化已有目录（默认当前目录；仅 -h/--help）
jadeer build <entry.jde> [-o <out.jbc>] [--sema-root <dir>] [--diagnostics-json <path>]
jadeer check <entry.jde> [--sema-root <dir>] [--json] [--diagnostics-json <path>]
jadeer run   <entry.jde> [--sema-root <dir>] [--diagnostics-json <path>] [-- <program args>...]
jadeer --help | -h            jadeer --version        # jadeer 1.0.0
```

- 源码 `runtime-native/tools/jadeer.c`，CMake target `jadeer`，Windows 产物 `build\Release\jadeer.exe`；C11、自包含、不链接 `jadeer_rt`、不调用 Rust/Node。
- **项目命令**：`jadeer new <path>` 在不存在或为空的目录创建 `main.jde`（补齐缺失父目录；非空目录/非目录/文件系统根拒绝；不覆盖）；`jadeer init [path]` 为已有目录补上同一模板（不创建目录；已有 `main.jde` 仅在字节等于模板时幂等成功）。两者只生成 90 字节模板，不生成 `.git`/清单/README，不联网、不启动编译器或 VM，只需要 `jadeer.exe` 本身；`-h`/`--help` 之外没有选项（无 `--name`/`--template`/`--force`/`--quiet`）。退出码 0/2/3；模板 `run` 输出 `Hello, Jadeer!`。完整矩阵见 [docs/JADEER_PROJECT_COMMANDS_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/project-commands/)。
- **工具链定位**：默认从可执行文件目录与祖先目录查找 `stage1.jbc`、`jadeer-vm`；`JADEER_STAGE1`、`JADEER_VM` 显式覆盖（覆盖无效即退出 3，不回退默认）。Unicode 标量资源由 `jadeer-vm.exe` 提供，默认**不再需要源码根**。`JADEER_SOURCE_ROOT` 仅作旧布局覆盖（显式无效仍退出 3）；未设置时先在可执行文件祖先中查找旧源码根（含 `compiler/src/lexer/unicode_scalars.txt`），找到则编译子进程 cwd = 该根（旧行为），找不到则用调用方 cwd。
- `build` 默认输出为入口的 `.jde`→`.jbc`（同目录）；成功时同目录临时文件 + 原子替换发布；失败不创建/不修改目标。`check` 跑到 emit 阶段但从不发布 `.jbc`；`run` 编译到私有临时镜像后用 `jadeer-vm` 运行，stdout/stderr 逐字节透传程序输出。
- **退出码**：`0` 成功；`1` `run` 未捕获异常（VM 1）；`2` 用法错误；`3` 环境/工具链/输入/内部 I/O 错误（含缺失入口、缺失工具链、编译器未产出合法诊断文档）；`4` 编译失败（编译器给出合法 `ok=false` 文档）；`5` `run` 运行期失败（VM 退出 3/4/5 等映射）。`run` 的编译失败（4）与运行期失败（1/5）可区分。
- **结构化诊断**：`check --json` 把文档原样写到 stdout；`--diagnostics-json <path>`（`build`/`check`/`run`）在编译结束（退出码 0 或 4）时发布文档。文档为紧凑单行 UTF-8 JSON + LF，含 `schemaVersion:1`、`ok`、`entry`、`mode`、`semaRoot`、`module`、`summary{errors,warnings,notes,total}`、`diagnostics[]`；每条含 `severity,phase,code,message,module` 与可选的 `file`、`span{startLine,startColumn,endLine,endColumn}`（1 基、左闭右开）。`phase` ∈ `lex/parse/sema/hir/lower/link/emit`；emitter/link 等字符串型错误不伪造位置；成功是合法空诊断文档。完整 schema、排序、转义与验收矩阵见契约文档。
- 已知边界：`jadeer test`、包管理、LSP、watch、格式化/REPL/调试器等仍为非目标；`jadeer new` / `jadeer init` 自 2026-12-23 起可用（契约见 [docs/JADEER_PROJECT_COMMANDS_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/project-commands/)）。缺失被导入模块、无效 UTF-8、写盘失败等 I/O 异常以退出码 3 报告而不产生 schema 诊断；Windows 不支持超过 260 字符的路径；`entry` 与 `--sema-root` 应共享同一拼写前缀（别名路径可能得到 `EntryOutsideSemaRoot`）；Ctrl+C 清理为 best-effort；Rust oracle（`runtime/`）的 `jadeer check/run <source-root>` 行为保持不变，与本 native `jadeer` 是不同产物。

## 当前语言子集

| 领域 | 支持内容 |
|---|---|
| 值与类型 | `int`（任意精度大整数）、`float`（binary64，正确舍入）、`bool`、`String`（UTF-8）、`void`；`T?` 与 `null`；**局部/参数的 nullable 流敏感收窄**（`if/elif/else`、早退 `return/break/continue`、`!= null`/`== null`（`null` 可在左）、`and`/`or`/`not (...)`、`while` 条件；赋值/复合赋值复位；字段/下标/模块变量/`const` 局部不收窄） |
| 容器 | `Array[T]`、`Dictionary[K, V]`、`Set[T]`、`Tuple[...]`（元组元素不可变、下标须为常量、不能遍历/作键） |
| 运算符 | 算术、比较、逻辑、位运算、字符串/容器成员测试、条件表达式、复合赋值 |
| 控制流 | `if/elif/else`、`while`、`for x in Array/Dictionary/Set`、`break`、`continue`、`pass`；**MissingReturn**（非 void 函数所有可达路径必须返回）与**局部/参数确定赋值**检查 |
| 模式匹配（v1） | `match <subject>:` + 缩进 `case <pattern> [if guard]:` 臂（**语句，非表达式**；suite 必须换行缩进）；模式：字面量（int/float/String/bool/null）/通配 `_`/capture/枚举成员 `Enum.Member`/OR `|`/`as`/数组（含 `*rest`）/固定 Tuple/映射（`{"k": p}` 含 `**rest`、`{}`）/类字段 `P(x = 1)` 与空括号类型测试/接口零字段 `I()`；嵌套；守卫（非可空 bool，收窄进臂体）；穷尽性（`_`/capture 兜底或枚举全成员 + nullable 枚举 `null`）与两条不可达规则（重复字面量臂不报）；绑定仅限该臂守卫/臂体、可遮蔽、OR 同名同型、只读；与 nullable/泛型/abstract/interface/异常/static/const/调用语法交互；详见 [docs/JADEER_MATCH_CASE_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/match-case/) |
| 上下文管理 `with`（v1） | `with <expr> [as name] (, <expr> [as name])*:` + 缩进 suite（语句，非表达式）；协议 `_enter() -> T`（实例方法、零显式参数）/`_exit(error: BaseException?) -> bool`（继承链查找、虚分派、trait `uses` 成员可用）；`as` 绑定类型=`_enter` 返回类型、作用域限 suite、可遮蔽外层、只读；多管理器左进右出、求值与 `_enter` 交错；正常/`return`/`break`/`continue` 的 `_exit(null)` 返回值无效；异常路径 `_exit(error)` 返回 true 可抑制、`_exit` 抛异常替换当前异常并复位抑制、进入失败按已进入前缀逆序清理；与 try/except/else/finally、match、nullable 收窄、泛型/有界类型参数/抽象/trait/interface、static/const/super、默认/关键字/varargs/out/spread 调用、跨模块项目模式交互。**v1 收窄**：`any` 管理器 Sema 拒绝（D-01）；`with` 别名赋值/`+=`/`out` 实参 Sema 拒绝（D-02）。详见 [docs/JADEER_WITH_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/with/) |
| 异常处理（v1） | `try` / `except` / `else` / `finally`（单个/多个 except、`except Type:` 与 `except Type as e:`、嵌套；**裸 `except:` 不支持**，catch-all 写 `except BaseException:`）；`raise expr`、`raise expr from expr`、handler 内裸 `raise` 重抛；19 个内置异常类（`BaseException`/`Exception` 等，按继承匹配）；用户异常类 v1 规范形状（`extends Exception`/内置异常类/用户异常类；可选 `_init(message: String) -> void` 恰为 `super._init(message)`，无 `_init` 则 `.new()`/`.new(msg)`）；异常未捕获输出 `Uncaught Class[: message]` + `  at fn:line` + `Caused by:` 链（退出码 1）；异常跨函数/方法/构造器/模块与跨模块传播；与 nullable 收窄/DA/MissingReturn 交互 |
| 函数 | 顶层函数、递归、显式参数/返回类型；顶层 `var`/`const`；`print(...)` 支持 0..n 个实参 |
| 函数值 / Callable / lambda / 闭包（v1） | `Callable`（不透明、不参数化、无成员）与 `Callable?`；函数值来源：顶层/导入函数、静态方法、绑定实例方法（静态解析 + 绑定接收者）、trait 复制方法、泛型函数/方法；方法引用 `p.m` / `C.m` / `self.m` / 裸方法名；动态调用 `f(args...)`（纯位置实参、实参先求值、个数不符抛可捕获 `TypeError`、结果静态 `any`；v1 收窄：仅普通必填位置形参目标，不做运行期实参类型复查）；`is Callable` / `as Callable` / `as Callable?`；`Callable == Callable`（函数身份 / 绑定的 fn+receiver 身份 / 闭包身份）；`print` 格式 `<function f>` / `<static method C.m>` / `<bound method C.m>` / `<closure main$lambda$N>`（含容器内与 `any` 持 Callable）；**lambda** `func(x: T) -> R: expr` 或换行缩进 block 体（返回/参数类型必填、仅普通必填位置参数）；**闭包捕获**按引用共享 cell（晚绑定、可写捕获、for 每轮新 cell、with 别名/match 绑定只读捕获、逃逸/嵌套/递归）；`self`（隐式捕获）/`super`/static/const/模块全局。详见 [docs/JADEER_CLOSURES_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/closures/)。 |
| 类与继承 | 类（含泛型类 `class Box[T]:`）；带初始值字段、实例方法、`self`、`_init`、`Type.new(args)`、`extends` 单继承、字段/方法继承、覆写动态分派；**`super.method(...)` / `super._init(...)`**（仅作为调用接收者；子类 `_init` 若祖先有 `_init` 必须至少调用一次 `super._init(...)`） |
| 静态成员与类常量 | 类内 `static var`（必须带初始化器）、`static func`、`const NAME: Type = <常量表达式>`；类名/类内裸名访问（`self.`/实例访问静态成员被拒）；静态存储按声明类唯一（继承共享）；初始化按模块声明顺序与全局交错、在 `main` 之前；类 `const` 为编译期常量、无运行期存储、不可写；静态方法不参与虚分派 |
| 用户泛型（v1） | 泛型类/函数/方法（多类型参数、每参数至多一个上界、实例方法与 `_init` 可用类级参数、`static func` 只能用自有参数）；类型应用 `Box[int]`/`Array[T]`/嵌套/可空；**显式类型实参、不做推断**（`id[int](x)`、`obj.m[int](...)`、`Box[int].new(...)`）；上界视图；泛型继承/重写/super/构造器替换/类 static 与 const；**类型擦除**（`Box[int]` 与 `Box[String]` 同一运行期类，`is`/`as` 只查原始类）；泛型抽象类、泛型接口、泛型类 `uses` trait |
| 调用语法增强（v1） | 默认参数 `name: T = expr`（默认常量表达式、每次调用新鲜、重写/抽象/接口/trait 规则）；关键字实参 `f(name = expr)`（乱序、与默认组合）；`*args: T` / `**kwargs: T`（体内 `Tuple[T, ...]` / `Dictionary[String, T]`）；`out name: T`（显式/隐式/关键字 out、可写左值、精确类型、确定赋值、声明序写回、异常不写回）；`*expr` / `**expr` 实参展开（含运行期绑定与可捕获 `TypeError`）。见 [docs/JADEER_CALL_SYNTAX_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/call-syntax/) |
| abstract / trait / interface | `abstract class` 与无体抽象方法（不可 `.new`，具体子类必须实现）；块式 `trait` + `uses` 成员复制（自身优先/冲突规则/与基类交互/静态每类独立/const 复制/trait 视图/钩子分派）；`interface`（泛型接口、`extends`、属性与方法要求、`implements`、满足性检查、显式实现 `func I.m`、动态分派、`is`/`as`）；`is TraitName` |
| 枚举与类型测试 | 顶层 enum（显式值、负值、别名）、`Color.Red` 访问；类与枚举目标上的 `is`/`is not`/`as` |
| 模块 | `from a.b import name as alias`、相对导入、用户模块 `from mod import *`、项目模式整图链接（`--sema-root`；循环导入报 `ImportCycle`） |
| 内建与字符串 | `print(...)` 支持 int/float/bool/String/null（含 nullable）与 `Array/Tuple/Dictionary/Set/Range`（可嵌套；float 按最短往返格式、嵌套字符串单引号+固定转义、空 Set `set()`、插入序）；`int(x)`/`float(x)`/`bool(x)`/`String(x)`；`abs(x)`/`min(a,b,...)`/`max(a,b,...)`；`assert(cond, msg?)`；`len`、旧 `range(stop)`/`range(start, stop)`（**仍物化 `Array[int]`**，3 参仍编译错误）、UTF-8 字面量与下标、`starts_with`/`ends_with`、`in`/`not in`、`Array.append/pop`；**2026-12-24 性能/标准库批次**：`Range(stop)` / `Range(start, stop)` / `Range(start, stop, step)` 懒值类型（`len/size/is_empty/has`、`start/stop/step` 只读、`r[i]`、`==/!=`、打印 `range(...)`、不可哈希；step==0 → 可捕获 `ValueError`；正索引任意精度）、`for` 遍历 `Range` 与 `String`（按 Unicode 标量产出单标量 String）、String 19 个方法（`split/trim/trim_start/trim_end/trim_chars 系/strip_edges/contains/find/rfind/replace/to_upper/to_lower/substr/left/right/repeat/join`，`begins_with`= `starts_with`；ASCII 空白集、ASCII-only 大小写、标量索引、16 MiB 放大上限）、Array 12 方法（`size/is_empty/insert/erase/pop_at/clear/has/find/slice/reverse/sort/duplicate`）、Dictionary 7 方法（`size/is_empty/has/erase/clear/merge(other, overwrite=false)/duplicate`） |
| 标准库 | `std.fs` 文本与原始字节读写 + **`list_dir/exists/is_dir/is_file/mkdir(path, recursive=false)/remove/rename`**；`std.env` 的 `args` + **`get(name)->String?` / `has(name)` / `get_or(name, default)`**；**新 `std.io`**（`read_line()->String?`、`read_all`、`read_all_bytes`、`write`、`write_line`、`write_err`、`write_err_line`、`write_bytes`、`write_err_bytes`、`flush`、`flush_err`）；**新 `std.time`**（`unix_ms()`、`monotonic_ms()`）；`std.text.utf8_bytes`、`std.num.float_bits`、`std.bytes.concat` / `fnv1a64`。错误经 Host* 异常（未捕获 exit 1；语言 `except` 不能捕获 Host*，`Range` step==0 的 `ValueError` 例外）；无 close/环境变量写入/递归删除等（见契约非目标） |

泛型 / 抽象类型批次（2026-12-22）**不新增 Host builtin 或 Host 类、不新增 opcode、不改 `.jbc` 格式**：最大 opcode 仍为 `JO_CLEAR_PENDING=0x47`；复用既有 class record 的 `flags`(abstract/interface)/`traits`/`interfaces` 字段与方法表（接口方法槽 + 属性访问器由 emitter 合成），runtime-native 源码零改动。

调用语法增强批次（2026-12-23）**不新增 Host builtin、不改 `.jbc` 格式版本/记录布局/旧 opcode**；追加唯一 opcode **`JO_TUPLE_FROM_ARRAY = 0x48`**（append-only：弹出 Array 压入同序 Tuple，仅用于 `*args` 动态物化；`jadeer_rt.h` enum、VM validate+execute、bc_check_code、jbc 工具助记符与 ctest）。`runtime-native` 仅此最小改动；旧镜像 validate 0、旧正例 `.jbc` 逐字节不变；`compiler/src` 仍 bootstrap-safe。

Host Builtins 核心表共 **38 项 builtin + 9 个 Host 异常类（47 slots）**（含 `conv.int/float/bool/string`、`num.abs/min/max`、`print.render`、`assert.fail` 与 `AssertionError`；异常批次追加 `exception.new`（id 36）、`exception.message`（37）、`exception.with_cause`（38）），`jadeer-vm` 默认注入；`.jbc` 支持 v1/v2，v2 带 FNV-1a 64 校验和；**不改 `.jbc` 记录布局/格式与 `JThrowable` 布局**。异常批次在既有 `JO_THROW`/`JO_END_FINALLY`/`JVX_EXCEPT`/`JVX_FINALLY`/`ex_table` 上实现，只追加一个 opcode **`JO_CLEAR_PENDING = 0x47`**（清当前帧挂起的 finally 激活）；`JO_END_FINALLY` 操作数携带 finally 的 `fin_entry`（0=手写 legacy 形态），VM 追加 finally activation stack（§13 E-05）。

闭包 / lambda / 函数值 / Callable 批次（2026-12-24）**不改 `.jbc` 魔数/版本/头/值池记录/函数/类/异常表布局，不新增 JTag/JResult**；只 append 4 个 opcode **`JO_IS_CALLABLE=0x4B`、`JO_MAKE_CLOSURE=0x4C`、`JO_CALLABLE_ARITY=0x4D`、`JO_BIND_METHOD=0x4E`**（首位保留 opcode 改为 0x4F）、新增 GC 对象 kind **`OBJ_CLOSURE=16`**（运行期对象，不可序列化）、把既有 `JO_IS_TAG=0x49` 的 selector 扩到 0..6（3=int/4=float/5=bool/6=String，用于标量 `as` 回顾 tag）、`j_lang_value_eq` 增补 `OBJ_METHOD` 相等、`print.render` 增补 fn/method/closure 渲染与项目名 `::` 去前缀。旧镜像 validate/执行不变、旧正例 `.jbc` 逐字节不变（差分 467/467：161 正例逐字节相同、306 负例一致）。探针语料 [docs/probes/closures/](https://github.com/DeerLuuu/jadeer-docs) **202 条**（parity 92 / ext 94 / reject_ok 9 / info 7；oracle 重放 202/202、native `compare_native` 195/195 + info 7/7）。完整规则/errata/验收证据见 [docs/JADEER_CLOSURES_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/closures/) 与 [docs/JADEER_CLOSURES_INTEGRATION_REPORT_2026-12-24.md](https://deerluuu.github.io/jadeer-docs/docs/closures/)。

自动垃圾回收批次（2026-12-24）**不改 `.jbc`/opcode/CLI/诊断/Host ABI，不改 `compiler/src`**；native VM 在正常执行路径按阈值自动触发**精确、非移动的 stop-the-world mark-sweep**：唯一触发点是分配安全点 `gc_alloc_object`（即既有 GC stress 的安全点，19 个分配点均经 stress 套件验证根完整），**分配计数 / 记账字节双阈值 OR 触发**（默认下限 **65,536 对象 / 256 MiB**），每次收集后阈值 = max(下限, 2 × 存活集)；epoch 标记（免整链清零遍）+ 显式工作栈标记（1,000,000 层深链可收集；原递归标记 20,000 层即栈溢出）+ 全局节点复用预算 clamp(阈值+64, 0, 400,000)。**默认开启**，程序语义/stdout/退出码/编译器输出字节不变（自举三级固定点仍为 1,279,731 B / `596a433d…7073c`，见下）。配置：环境变量 `JADEER_GC_DISABLE` / `JADEER_GC_THRESHOLD` / `JADEER_GC_BYTES` / `JADEER_GC_DEBUG=stats`（`j_rt_new` 读取，无效值静默回退；随仓库发布的脚本与 CI **不设置**任何 `JADEER_GC_*`）；C API `j_gc_set_auto` / `j_gc_set_threshold` / `j_gc_set_byte_threshold` / `j_gc_stats(JGcStats)`，旧 API（`j_gc_collect` / `j_gc_set_stress` / `j_gc_object_count`）全兼容。实测（fresh Release，A/B 同二进制）：自举单 stage **78.3 s vs 73.8 s（×1.06–1.10）**、峰值工作集 **653 MiB vs 11,308 MiB（5.8%）**、76 次自动收集、最长暂停 **687–765 ms**（硬门 ≤ 1 s；目标 250 ms 未达 → v1 残余，v2 增量标记）；小存活集 churn 1M 峰值 WS **10–22 MiB**（关闭自动 GC 为 434–847 MiB）且 10M 轮平台平坦、真值最长暂停 **5.9–7.6 ms**；全垃圾摊销成本 **27.5 ns/对象中位**（比"只分配不回收"的 78 ns 更便宜）。v1 非目标：分代/增量/并发/压缩/弱引用/终结器/堆上限/CLI 选项。契约（含 errata E-01…E-08）、探针与证据见 [docs/JADEER_AUTO_GC_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/native-runtime/)、[docs/probes/auto_gc/](https://github.com/DeerLuuu/jadeer-docs) 与集成报告 [docs/JADEER_AUTO_GC_INTEGRATION_REPORT_2026-12-24.md](https://deerluuu.github.io/jadeer-docs/docs/native-runtime/)。

性能与标准库批次（2026-12-24，t10 集成）**不改旧 `.jbc` 格式/版本/记录 tag，不新增 opcode，不改既有 38 个 Host builtin 的 id/名字/arity/语义**；append-only：新增 `JTag JV_RANGE=15` / `JObjKind OBJ_RANGE=17`，Host builtin 追加到 **96 行**（id 39..96：`fs.is_file/fs.mkdir/fs.remove/fs.rename/proc.env_has/proc.env_or/str.split…str.join/range.new…range.has/arr.*/dict.*/io.*`；`J_HOST_BUILTIN_COUNT=96`、`J_HOST_CLASS_COUNT=9`、`J_HOST_REGISTRY_SLOTS=105`、`J_HOST_ABI_VERSION=1`），新增 `J_STD_STRING_MAX_BYTES`/`J_STDIO_MAX_READ_BYTES`/`J_STDIO_MAX_LINE_BYTES` 上限与 `J_STDIO` 读取辅助。**小整数 unboxed i64 immediate**：`JV_INT` 现在承载所有 i64 内整数（`JValue.as.i`，不再分配 GC 对象），溢出才提升规范 BigInt；全部 opcode/公共 API/宿主 builtin/容器 hash/equal 接受 `JV_INT`+`JV_BIGINT`；`len`/索引/`j_bigint_from_i64` 等返回规范整数；**gc 默认对象阈值由 65,536 调为 53,000**（t8 性能修复，t1 契约原值 superseded；`B_min=256 MiB`、GF=2.0 不变），Array 初始 cap 由 4 改为 1、Dictionary 初始 index bucket 由 8 改为 4（降低小容器峰值 WS）。性能实测（`benchmark_20261224-221744`，fresh Release）：默认 GC wall 降到基线 **0.20×–0.58×**（`cpu_loop` 629.6→126.0 ms、objects 2,500,020→**13**、collections 38→**0**；`live_set_churn` 0.34×）；default peak WS 4.6–14.1 MiB，disabled 峰值为基线的 2.4%–48.6%（`cpu_loop` 195.95→4.66 MiB）；全 BigInt/溢出混合不回归（t8/t14 独立验证 PASS）。契约与证据：[docs/JADEER_SMALL_INT_FASTPATH_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/native-runtime/)、[docs/JADEER_RANGE_STDLIB_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/stdlib/)、[docs/JADEER_PERF_STDLIB_INTEGRATION_REPORT_2026-12-24.md](https://deerluuu.github.io/jadeer-docs/docs/stdlib/)、`benchmark/REPORT.md`、`build/t8-verify/T8_INDEPENDENT_VERIFICATION_REPORT.md`、`build/t14-review/T14_REVIEW_ROUND2_REPORT.md`。

已知残余（非阻塞，t10 登记）：既有镜像的 `save(load(X))==X` 在 baseline 已不成立（小整数 0x03 共享记录重存会展开；`save(load(save(M)))==save(M)` 稳定成立，见 t1 §5.3 errata 与集成报告）；`compiler/src/bytecode/emitter.jde` 的 host 表 tail 注释与 `host_builtin_arity` 末尾重复 `if name == "proc.args": return 0` 为 t14 复审记录的低优先清理项（t10 in-scope 不含 compiler/src，未改）；`range()` 旧内置仍物化数组、与 oracle 的 `range()->Range` 分歧保留（懒用 `Range(...)`）；String 大小写仅 ASCII、trim 仅 6 字节 ASCII 空白；std.* 的 Host* 异常不可被 `except` 捕获；POSIX std.fs/io 分支已实现但本机仅实测 Windows x64。

## 当前限制（摘要）

- **未进入自举编译器的特性（非目标）**：`await`/async/signal、注解/AI、包管理/LSP。写出这些语法会产生诊断，程序不会编译。（闭包 / lambda / 函数值 / Callable 自 2026-12-24 闭包批次起已支持，v1 边界见下一条；默认参数、关键字实参、varargs、`out`、`*`/`**` 实参展开自 2026-12-23 调用语法增强批次起已支持；`match`/`case` 与 `with` 分别自 2026-12-23 的模式匹配批次与 with 批次起已支持。）
- **调用语法增强 v1 边界（2026-12-23 批次）**：默认表达式仅限默认常量表达式（不能调用/引用变量/前序参数/`self`/条件表达式）；类 `const` 作默认与枚举成员作 `int` 默认在 Sema 拒绝（D-03/D-04）；`any` 动态调用只保留纯位置调用（关键字/spread/out 编译期拒绝，默认省略不支持；D-05）；不支持 `import lib` 模块别名常量作默认（D-06）；`out` 写回越界等故障走 native 运行期错误通道（D-07）；`*args` 动态长度物化用新 opcode `JO_TUPLE_FROM_ARRAY=0x48`；`out` 写回按参数声明顺序、callee 异常不写回；含 spread 的绑定错误抛可捕获 `TypeError`；接口属性不作 out 目标（D-11）；详细规则、L1/L2/L3 诊断与探针见 [docs/JADEER_CALL_SYNTAX_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/call-syntax/)。
- **模式匹配 match / case v1 边界（2026-12-23 批次）**：`match` 是语句（无值、非表达式）；suite 必须换行缩进（无单行臂）；`case` 多模式用 `|`（无逗号列表）；没有 `when`/`default` 关键字；单标识符/类型名/枚举名/常量名永远是 capture；没有负数字面量/常量/范围/类型测试模式。模式：字面量、`_`、capture、`Enum.Member`、`|`、`as`、数组（精确/末尾 `*rest` 新数组拷贝）、固定 Tuple（精确、无 rest）、映射（字符串字面量键、`**rest` 新字典、`{}` 不可反驳）、类字段/空括号类型测试/抽象头、接口零字段 `I()`、嵌套；无泛型类模式头（oracle 同拒）、无泛型枚举/接口属性子模式/trait 头。穷尽性：`_`/capture/`_ as x`（或含其的 OR）兜底，否则仅枚举全成员（nullable 枚举还要无守卫 `null`）；`bool` 的 true/false 不算穷尽；守卫臂不参与。不可达仅 U1（无守卫不可反驳臂之后全部）/U2（枚举成员被此前无守卫臂顶层覆盖）；重复字面量臂不报。绑定仅在该臂守卫/臂体可见、可遮蔽外层、OR 须同名同型、`_` 不能作 `as`/rest 名、**只读**（赋值在 Sema 拒绝，D-05）。与 oracle 的已登记差异：别名值枚举的成员模式拒绝（D-04）；`Interface() as n` 取接口类型（D-06，含 `any` 主体）；`print(any)` 枚举值显示 `<Kind>` 而非 `Kind.A`（D-09）；`print(any)`/异常类与 `is T` 收窄已按 oracle 放宽（D-08；旧负例 `gen_t3_neg_print_any.jde` 由 EmitError 翻转为接受输出 `5`，oracle 一致，非回归）；既有缺口 D-10..D-13。新增唯一 append-only opcode `JO_IS_TAG=0x49`（`any` 主体 Array/Tuple/Dictionary 种类测试）；复用 `JO_EQ`（不用 `JO_VALUE_EQ`）/`JO_IS_KIND`/`JO_LEN`/容器/字段 opcode；`.jbc` 格式与旧正例字节不变；探针语料 `docs/probes/match_case/`（270 条 oracle 实测：match 260/260、reject_ok 2/2、info 8），完整规则/诊断/errata 见 [docs/JADEER_MATCH_CASE_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/match-case/) 与 [docs/JADEER_MATCH_CASE_INTEGRATION_REPORT_2026-12-23.md](https://github.com/DeerLuuu/jadeer-docs)。
- **闭包 / lambda / 函数值 / Callable v1 边界（2026-12-24 批次）**：`Callable` 不透明、不可参数化、无成员；无函数签名类型语法；lambda 只有 `func(...) -> T:` 形式（block 体仅括号深度 0；表达式体单行；参数/返回类型必填且只能是普通必填位置参数；无默认/`*args`/`**kwargs`/`out`/类型参数/async；命名嵌套函数仍拒绝）；捕获按引用共享 cell（晚绑定、可写、for 每轮新 cell、with 别名/match 绑定只读）；捕获点须确定赋值（`CaptureNotInitialized`）、不能捕获 `out` 形参（`CaptureOutParameter`）；动态 Callable 调用只接受纯位置实参（关键字/spread Sema 拒绝）且目标签名只允许普通必填位置参数（`UnsupportedCallableSignature`），运行期只查个数、不复查实参类型，绑定失败抛可捕获 `TypeError`（文案不逐字门禁）；方法引用是静态解析 + 绑定接收者（`b: Base = Sub.new(); b.m` 绑定 `Base.m`，直接调用 `b.m()` 仍虚分派）。已知残余（errata E-01..E-09）：括号内换行表达式体 lambda 拒绝、`x is Callable?` 不支持、模块限定变量直接作 callee 走 emit 兜底、动态 arity TypeError 文案对调；**E-08"VM 不自动触发 GC"已由 2026-12-24 自动 GC 批次解决（默认开启，见上文）**；详见 [docs/JADEER_CLOSURES_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/closures/) §1.3/§13。
- **自动 GC v1 边界（2026-12-24 批次）**：完整 stop-the-world mark-sweep，**暂停与存活集成正比**——自举编译（≈250 万存活对象）最长暂停 687–765 ms（硬门 ≤ 1 s；250 ms 目标留待 v2 增量标记），小存活集 churn 真值 5.9–7.6 ms，存活 ≤ 60K 对象 ≤ 20 ms、≈100K 对象 ≈25 ms；`for i in range(n)` 会被前端物化为 n 元素数组（运行期存活集 ≈ n），GC 只能把其工作集压到 ≈3× 存活集，惰性 range 属后续编译器批次；`JGcStats.max_pause_ms` 以 `GetTickCount64`（≈15.6 ms 刻度）计量，读数 16 表示真值 < ~31 ms；不做分代/增量/并发/压缩/弱引用/终结器/堆上限，无 CLI 选项（只经环境变量与 C API 配置）；自举编译墙钟比关闭自动 GC 慢 6–10%（峰值内存降至 5.8%）。
- **泛型 / 抽象类型 v1 边界（2026-12-22 批次）**：显式类型实参必需、**不推断**；无默认类型实参、多上界、变型、高阶泛型、`Object` 根类型；泛型枚举/泛型 trait 被拒；`is`/`as` 目标不得含类型参数；类型参数不得作值（`T.new`/`T.member`）；`main`/`_init`/接口方法不得有自有类型参数；`uses` 每条只能一个 trait。**异常类仍为 message-only 规范形状**：泛型/抽象/trait/interface 异常类组合一律 `UnsupportedExceptionClass`（oracle 接受，契约 D-01）。仅支持块式 `trait Name:`；文件级 trait、类级/trait 级 `enum` 成员不在 v1（D-02/D-03）；trait 不可 `_init`/泛型/`extends`/抽象方法；同名 const 异值按契约 `TraitMemberConflict`（oracle 接受，D-15；t17 F-1：trait 所在模块未被 import、仅经项目全局命名空间可达时该异值检查退化为 oracle 宽松行为，属已知残余限制）。interface 无默认方法体、无 static/const/enum/signal/async/注解；接口属性要求名不能以 `_` 开头；接口值相等不设门禁（D-05）。运行期擦除、接口方法/属性分派走既有 method table + `LOAD_METHOD`，无新 opcode/格式；oracle 盲区/怪癖（D-05..D-14）见契约 §1.3。详见 [docs/JADEER_GENERICS_ABSTRACT_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/generics-abstractions/)
- **异常处理 v1 边界**（2026-12-22 异常批次）：裸 `except:` 不支持；用户异常类仅支持 message-only 规范形状（可选 `_init(message: String) -> void` 且体恰为 `super._init(message)`；额外字段/方法/static/泛型/任意 `_init` 体报 `UnsupportedExceptionClass`，oracle 支持而 v1 不做，契约 D-03）；运行期故障（除零、越界、缺键、`range` step 0、空 pop、Host builtin 失败等）仍按契约 D-01 **不可捕获**（exit 5，不执行 finally），`assert(false)` 经 `AssertionError` throwable **可**被 `except AssertionError`/`Exception`/`BaseException` 捕获；`print(exception)`、异常值 `==`/`is`/`as` 不承诺（D-08）；`std.async.CancelledError`/`std.ai.ModelError` 不可表达（D-09）；`raise from` 的 cause 附着在异常值上（D-05），裸重抛的未捕获 `at` 行指 bare raise 语句（D-06），finally 体内发生过被捕获内层派发后的未捕获 `at` 行偏差（E-06，非阻塞）。完整规则、L1 诊断、HIR/字节码契约与偏差见 [docs/JADEER_EXCEPTIONS_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/exceptions/)。
- **容器**：`Tuple` 元素不可变、下标必须是常量、不能遍历、不能作 `Dictionary` 键或 `Set` 元素；`Set` 没有下标；`const` 不能是容器。`for` 可遍历 `Array`/`Dictionary`/`Set`/`String`/`Range`（String 按 Unicode 标量→单标量 String；Range 懒生成→int；Tuple for 仍 `UnsupportedSemanticFeature(TupleIteration)`；`any` 迭代仍不支持）。2026-12-24 批次新增 Array/Dictionary 方法见上表；`Range` 不可哈希/不可排序/不支持 `in` 右侧；旧 `range()` 仍物化 `Array[int]`。
- **可空性**：收窄只对**局部 `var` 与参数**（`if/elif/else`、早退、`!= null`/`== null`（`null` 可左置）、`and`/`or`/`not (...)`、`while` 条件）生效；**字段、下标、`const` 局部、模块级变量不收窄**；`is null` 不是合法语法；`is T` 真分支的类型收窄自 2026-12-23 模式匹配批次起支持（D-08）；赋值/复合赋值复位事实；`while true` 不特殊化（仍算可能落空）；nullable 绑定的 `+=` 即使在收窄分支也按声明类型拒绝；裸 `null` 字面量需要 nullable 期望类型。
- **类**：单继承；字段必须有初始值；子类字段不能遮蔽父类字段；子类可定义 `_init`，若祖先有 `_init` 必须调用 `super._init(...)`（按语法出现计数，不按路径）；不支持多继承、`super` 属性访问、静态成员的 `super`。`static` 方法不参与虚分派：签名兼容的同名静态方法覆写、类 const 前向引用/环在 sema 被拒；类 const 经实例访问仍报 `StaticViaInstance`（沿用 oracle 文案）。类内 const 初始化器只可引用此前声明的 const/字面量/枚举/不可变 Tuple。
- **内建**：`print` 支持 float 与 Array/Tuple/Dictionary/Set（含嵌套/nullable）；自 2026-12-23 模式匹配批次（D-08）起 `print` 静态门禁允许 `any` 与异常类（异常值渲染 `Class: message` 或 `Class`；实例渲染 `<ClassName>`；普通类/接口/静态枚举值仍按既有 emit 门禁拒绝）；`print(any)` 持枚举值时显示 `<Kind>` 而非 oracle 的 `Kind.A`（D-09）；`Range`、`Task` 的 print 仍按既有 emit 错误拒绝（与 Rust oracle 的差异，见契约 §11 D-14）；`Callable` / `Callable?` 自 2026-12-24 闭包批次起可打印（`<function f>` / `<static method C.m>` / `<bound method C.m>` / `<closure main$lambda$N>`，含容器内与 `any` 持 Callable）。转换/数学是**本批新定义**的语义（oracle 没有这些内建）：`int(String)` 仅十进制、两端 ASCII 空白；`float(String)` 支持小数/指数/`inf`/`nan` 且按最近偶舍入；`int(float)` 向零截断，NaN/Inf 运行期失败；`float(int)` 溢出入 ±Inf；`bool`/`String` 的转换表见契约 §6.3；`abs(x)`/`min(a,b,...)`/`max(a,b,...)` 仅 `int`/`float`（`min/max` ≥2 个且同型，按左折叠）；`assert` 的消息只在条件为假时求值。转换失败仍是**不可捕获**的未捕获异常（`Uncaught HostBadArg: conv.int: bad-arg`，退出码 1）；`assert` 失败经 `AssertionError` throwable 终止（`Uncaught AssertionError: assertion failed[: <msg>]`，退出码 1），自异常批次起可被 `except AssertionError` 捕获（使用了异常特性的程序走内置 `AssertionError` 类）。
- **编译器/工具链**：直接 `jadeer-vm ... stage1.jbc -- ... --emit-jbc` 时编译失败仍是 VM 退出 0，需用统一 `jadeer` 的退出码或 `--diagnostics-json` 的 `ok`；统一 `jadeer` 的已知边界见上一节；`compiler/src` 保持 bootstrap-safe（仍可用旧种子编译、被 oracle 检查）。旧正例 fixture 的 `.jbc` 字节保持一致；本批已批准的 2 条 errata（`neg_container_print` 内容迁移、`neg_override_param_name` 文案改为 oracle 的 E6 文案）见契约 §12.2。
- **平台/工具**：目前主要在 Windows x64 验证（Linux/WSL 上已有本轮 CLI 与 Unicode 回退的交叉验证）；`jadeer new` / `jadeer init` 已提供，仍没有 `jadeer test`、包管理、正式 LSP、REPL、debugger；没有网络、std.scene 或完整 AI 运行时。

## 自举固定点

```text
stage1.jbc（1,279,731 B，仓库附带的可执行自举编译器种子）
    │  编译 compiler/src/main.jde --sema-root compiler/src --emit-jbc ...
    ▼
stage2.jbc（1,279,731 B）
    │  再编译 compiler/src
    ▼
stage3.jbc（1,279,731 B）
stage1 == stage2 == stage3；fixed_point: TRUE
```

- 三级镜像 SHA-256 均为 `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`；`jadeer-jbc validate` 均返回 0。上一固定点（with 批次）1,235,294 B / `52d22269…ed1d9`；更早固定点：模式匹配批次 1,206,895 B / `4fdd979a…ca8a`，调用语法增强批次 1,101,498 B / `cc5973cf…1941`，泛型/抽象类型批次 991,862 B / `fe6c7e6b…e686`，异常处理批次 834,366 B / `27e8dd81…779a`，批次 1 为 761,509 B / `742a8c21…985f`，再之前为 678,869 B / `0113a618…eade`（均已被取代）。
- 用统一 CLI 重建（在仓库根执行；**请使用 Release 构建**的 `jadeer`、`jadeer-vm`；当前编译器源码规模下每步约 72–78 秒，Debug 构建会慢一个数量级；务必在 header 布局变化后**清理并重新 configure/build**，见下文“使用注意”）：

  ```powershell
  .\build\Release\jadeer.exe build .\compiler\src\main.jde --sema-root .\compiler\src -o .\stage2-check.jbc --diagnostics-json .\stage2-check.json
  $env:JADEER_STAGE1 = (Resolve-Path .\stage2-check.jbc).Path
  .\build\Release\jadeer.exe build .\compiler\src\main.jde --sema-root .\compiler\src -o .\stage3-check.jbc --diagnostics-json .\stage3-check.json
  Remove-Item Env:JADEER_STAGE1
  Get-FileHash .\build\selfhost\stage1.jbc, .\stage2-check.jbc, .\stage3-check.jbc -Algorithm SHA256
  ```

  三步应得到同一个 SHA-256；也可用 `jadeer-vm` + `stage1.jbc` 的底层命令完成同样的事。每一步约需 72–78 秒（2026-12-24 自动 GC 批次 t7 fresh Release 实测 78.04/75.84/76.85 s，自动 GC 默认开启；闭包批次 fresh Release 实测 71.95/73.53/70.22 s；2026-12-23 with 批次实测 69.10/69.37/68.98 s；用临时目录里的 fresh Release 时需设置 `JADEER_SOURCE_ROOT`、`JADEER_VM`；见下节“性能”）。
- `build/selfhost/fixpoint.txt` 记录最近一次重建的 stage1/stage2/stage3 体积、SHA-256、`fixed_point: True`、validate 与耗时。**最近一次重建（2026-12-24 t7，自动 GC 批次）**：在最终稳定树（t2 GC 核心 + t3 分配路径集成 + t8/t9 修复 + t10 复验 PASS + t5/t6 GLM 5.4 审核 PASS）上用 fresh out-of-tree Release（三文件 iso，`JADEER_*` 清空，自动 GC 默认开启）重建：previous-seed（闭包批次固定点 1,279,731 B / `596a433d…7073c`）→ stage1 78.04 s → stage2 75.84 s → stage3 76.85 s，三者字节相同、validate 0；**字节与 previous_seed 相同**（本批只改运行时，不改 `compiler/src`；自动 GC 不改变编译器输出）。当前种子（**1,279,731 B / `596a433d…073c`**）的字节由 2026-12-24 t9 在闭包 / lambda / 函数值 / Callable 最终稳定树（t2 前端 + t3 emitter + t4 runtime + t5 独立验证 PASS + t6/t7/t8 GLM 5.4 审核 PASS）上首次重建：旧种子（with 批次 1,235,294 B / `52d22269…ed1d9`）→ stage1 71.95 s → stage2 73.53 s → stage3 70.22 s，三者字节相同、validate 0；详见 [docs/JADEER_CLOSURES_INTEGRATION_REPORT_2026-12-24.md](https://deerluuu.github.io/jadeer-docs/docs/closures/)。上一固定点（with 批次，**1,235,294 B / `52d22269…ed1d9`**）由 2026-12-23 t7 在 with 上下文管理最终稳定树（t2 前端 + t3 emitter/runtime + t8 repair-round-2 + t9 复审 PASS）上用 fresh Release 工具链（CMake/Ninja，VS 2022 x64）重建：旧种子 1,206,895 B / `4fdd979a…ca8a` → stage1 69.10 s → stage2 69.37 s → stage3 68.98 s，三者字节相同、validate 0；`previous_seed` 已记入 fixpoint.txt；详见 [docs/JADEER_WITH_INTEGRATION_REPORT_2026-12-23.md](https://github.com/DeerLuuu/jadeer-docs)。**2026-12-23 t8 在项目命令 + Unicode 自包含最终稳定树上用 fresh out-of-tree Release、仅三个文件的 iso 与无源码根 cwd 重新实测**（`compiler/src` 未变，种子字节与上表相同）：previous-seed→stage1 **73.34 s** → stage2 **67.85 s** → stage3 **70.02 s**，三者均 **1,235,294 B / `52d22269…ed1d9`**、validate 0、`fixed_point: True`；`previous_seed` 同哈希（本改动不改变编译器字节）；详见 [docs/JADEER_PROJECT_UX_INTEGRATION_REPORT_2026-12-23.md](https://deerluuu.github.io/jadeer-docs/docs/project-commands/)。上一固定点（模式匹配批次，1,206,895 B）由 2026-12-23 t7 重建（旧种子 1,101,498 B → 66.86/67.13/68.09 s）；见 [docs/JADEER_MATCH_CASE_INTEGRATION_REPORT_2026-12-23.md](https://github.com/DeerLuuu/jadeer-docs)。
- 编译器源码为 `compiler/src/`，包含跨模块 HIR（`hir/project.jde`）、项目级链接（`hir/link.jde`）与项目模式 `--emit-jbc <out> --sema-root <root>`；结构化诊断位于 `compiler/src/diagnostics/json.jde`。
- 自举成功不等于语言功能完整：当前只覆盖固定子集，详见下文与在线语言概览。

## 性能（2026-12-22）

- 自举编译（Release VM，旧种子编译当时 `compiler/src` 单 stage）从 **419.0 s 中位**（t10 基线 403.683 / 420.218 / 419.006；Debug 基线 939.4 s）降到 **19.0 s 中位**（19.285 / 19.031 / 18.951）——**−95.46%，22.02×**；t11 独立复测 419.5 s → 19.45 s（−95.36%，21.57×），t12 独立审核 429.1 s → 19.61 s（−95.43%，21.88×）。泛型/抽象类型批次 t9 最终固定点重建（fresh Release，991,862 B 镜像）：旧种子→stage1 35.71 s、stage1→stage2 45.80 s、stage2→stage3 45.76 s。调用语法增强批次 t7 最终固定点重建（fresh Release，1,101,498 B 镜像，旧种子 991,862 B）：53.73 / 56.54 / 57.29 s；模式匹配批次（t7 最终固定点，1,206,895 B，旧种子 1,101,498 B）66.86 / 67.13 / 68.09 s；with 批次（t7 最终固定点，1,235,294 B，旧种子 1,206,895 B）69.10 / 69.37 / 68.98 s。
- 根因与修复：`s[i]`（`str.at`）旧实现每次调用都全串数标量并从 0 走到 i，自举 lexer 逐字符访问大源码是 O(L²)（采样热点 `j_string_codepoint_count` 66.26% + `host_dispatch` 14.87% + `host_utf8_seq_len` 13.57% ≈ 94.7%）；修复为 JString 惰性 `cp_count` 缓存 + UTF-8 标量偏移表（首次 O(n)、之后 O(1)），并快路径化 `vm_push` / 栈根缓冲同步（仅 `runtime-native/src` 5 文件，+147/−51；不新增依赖）。
- 代价：峰值工作集中位 3345.71→3449.51 MB（+103.80 MB，+3.10%，t11）；CPU user 中位 375.44→16.41 s（t11）；优化前后输出镜像与基线逐字节相同（747,279 B / `b7137690…2142`）。之后 t13/t15/t17 的功能修复使固定点变为 761,509 B / `742a8c21…985f`；异常批次（t7 最终固定点）再增长为 834,366 B / `27e8dd81…779a`（旧种子→stage1 26.14 s、stage1→stage2 28.48 s、stage2→stage3 28.04 s）；泛型/抽象类型批次（t9 最终固定点）为 991,862 B / `fe6c7e6b…e686`（35.71/45.80/45.76 s，fresh Release）；调用语法增强批次（t7 最终固定点）为 1,101,498 B / `cc5973cf…1941`（53.73/56.54/57.29 s，fresh Release）。
- **使用注意**：自举/固定点验证请用 **Release** 构建的 `jadeer-vm`/`jadeer`（Debug 基线约慢 2.24×）；`runtime-native/out/build/x64-*` 在 header 布局变动后必须**清理后重新 configure/build**（旧的增量构建可能混用旧对象，见 t5 F-4）；t10/t11/t12 的完整报告见 [docs/JADEER_SELFHOST_PERFORMANCE_REPORT_2026-12-22.md](https://github.com/DeerLuuu/jadeer-docs)、[docs/JADEER_SELFHOST_PERFORMANCE_OPTIMIZATION_SUMMARY_2026-12-22.md](https://github.com/DeerLuuu/jadeer-docs)、[docs/JADEER_SELFHOST_PERFORMANCE_PLAN_2026-12-22.md](https://github.com/DeerLuuu/jadeer-docs)。

## 性能与内存（2026-12-24，自动 GC 批次）

- **自举编译（当前固定点源码，旧种子单 stage，fresh Release，同一二进制 A/B 交错 n=3）**：自动 GC 开 **78.3 s vs 关闭 73.8 s（×1.06–1.10）**；峰值工作集 **653 MiB vs 11,308 MiB（5.8%）**；76 次自动收集，`live = peak_live = 2,500,790`，`total_pause 23.8 s`，最长暂停 **687–765 ms**（GC 暂停被更便宜的 parked 节点分配与消失的 11 GB 缺页内核时间抵消，墙钟仅 +6–10%）。说明：闭包批次之前的 19.0 s / 3,450 MB 数字对应更小的旧编译器源码；当前源码在**关闭**自动 GC时的基线是 72–74 s / 11.3 GB。
- **长期运行 / churn（小存活集 while 循环程序）**：1M 轮峰值 WS **10–22 MiB**（关闭自动 GC 434–847 MiB），2M/4M 轮比值 ×1.00–1.01，10M 轮 **10.7–12.7 MiB 平坦**、`peak_live_objects` 39 / 25；墙钟比关闭自动 GC **快 1.5×**（堆常驻 10–13 MiB 工作集）；真值最长暂停（QPC）**5.9–7.6 ms**。`for i in range(n)` 循环的程序因 range 数组物化，运行期存活集 ≈ n，WS 随 n 线性（GC 仍把 WS 压到关闭时的 1/3–1/2）。
- **摊销分配成本**：全垃圾 n=4M 微基准 **27.5 ns/对象（中位，7 轮 23.5–35.0）**，低于"只分配不回收"的 78 ns——节点复用使"分配 + 自动收集"比不回收更便宜；10%/50% 存活比 105–145 ns/对象（标记成本，无门）。
- 完整预算表（P-1…P-11）、实测记录（t4 / t8 / t10 / t7）与测量方法见 [docs/JADEER_AUTO_GC_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/native-runtime/) §8 与集成报告。

## 验证基线（2026-12-24，性能/标准库批次集成，t10）

- 性能/标准库批次（2026-12-24 t10 在最终稳定树用 fresh out-of-tree Release 重建落盘）：previous seed 1,279,731 B / `596a433d…7073c`（189962a 的固定点）→ **stage1/2/3 均 1,310,181 B，SHA-256 `510117eb27f7e0626a40e6c350928180d1346e9e1c90b868573d2f74ddf44ec3`**，`fixed_point: True`；stage1（45.58 s）→ stage2（44.41 s）→ stage3（42.61 s）字节完全相同；`jadeer-jbc validate` 对 previous seed 与 stage1/2/3 均 `valid`（exit 0）。fresh build：`build/t10-integration/release`（jadeer.exe `7c0e2552…` / jadeer-vm.exe `8b385231…` / jadeer-jbc.exe `13e531a4…`）；fresh Release ctest **37/37**、fresh Debug ctest **37/37**、fresh ASan ctest **37/37（0 ASan 报告）**；t4/t5/t6/t7 fixture 脚本全 PASS（10+14+4 / 7+5+3 / 30 / 10+1+10+2+7）；`scripts/test-jadeer-cli.ps1` **846 assertions PASS**；`test-jadeer-project-commands.ps1` **690 passed / 0 failed / 1 skipped**。详见 [docs/JADEER_PERF_STDLIB_INTEGRATION_REPORT_2026-12-24.md](https://deerluuu.github.io/jadeer-docs/docs/stdlib/)。

## 验证基线（2026-12-24，自动垃圾回收批次集成）

- 自动 GC 批次（2026-12-24 t7 在最终稳定树重建落盘，自动 GC 默认开启）：stage1/2/3 均 **1,279,731 B**，SHA-256 `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`（与 previous_seed 相同：本批不改 `compiler/src`），`fixed_point: True`，`jadeer-jbc validate` 均 exit 0；previous-seed→stage1（78.04 s）→stage2（75.84 s）→stage3（76.85 s），三者字节相同（fresh out-of-tree Release，CMake/Ninja VS 2022 x64，三文件 iso，`JADEER_*` 清空）。验收（fresh Release/Debug）：`ctest` **31/31 × {Release, Debug} × {默认, 激进（`JADEER_GC_THRESHOLD=64 JADEER_GC_BYTES=65536`）, 禁用}**；独立套件 **65/65 × {Release(reuse ON), Debug} × 3 配置**；ASan（Debug reuse OFF / RelWithDebInfo reuse ON + 毒化）ctest **31/31 × {默认, 激进}**、0 报告；验证者 C harness **47/47 × {rel, dbg, dbg-asan, rwdi-asan}**（自动触发/间隔/字节阈值/环/身份/buffer root/任务快照条件根/stress+auto+explicit/1M 深链/64 MiB 大对象/1 万步统计不变式/重入/OOM/epoch 回绕/28 组环境变量）；Jadeer 语义程序 **11/11 × 3 配置**逐字节相同；统一 CLI 脚本 **ALL 846 assertions**；diagnostics JSON **25/25**；旧 fixtures **796/796 编译逐字节相同 + 369/369 运行相同**（3 配置）；closures 语料 native **195/195**；旧镜像 9 个（HEAD/94a14d9/e6e176a × stage1-3）validate 0 且三配置 validate/info/dump/smoke-compile 相同；docs-site `verify:toolchain` 通过；LLVM 独立（`dumpbin /dependents` 仅 KERNEL32 + VC runtime）。独立验证 t4（有条件 FAIL：P-6/P-7 与 range 模板）→ t8/t9 修复 → **t10 复验 PASS**；GLM 5.4 审核 **t5/t6 PASS**（非阻塞 low → 契约 E-08）。errata E-01…E-08 已登记于 [docs/JADEER_AUTO_GC_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/native-runtime/) §14；详见 [docs/JADEER_AUTO_GC_INTEGRATION_REPORT_2026-12-24.md](https://deerluuu.github.io/jadeer-docs/docs/native-runtime/)。

## 验证基线（2026-12-24，闭包 / lambda / 函数值 / Callable 批次集成）

- 闭包 / lambda / 函数值 / Callable 批次（2026-12-24 t9 在最终稳定树重建落盘）：stage1/2/3 均 **1,279,731 B**，SHA-256 `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`，`fixed_point: True`，`jadeer-jbc validate` 均 exit 0；旧种子（with 批次 1,235,294 B / `52d22269…ed1d9`）→ stage1（71.95 s）→ stage2（73.53 s）→ stage3（70.22 s），三者字节相同（fresh Release，CMake/Ninja VS 2022 x64，三文件 iso）。验收：oracle 探针重放 **202/202**（`gen_cases.py --check` 0 differ；parity 92 = 正例 56 + L1 6 + L2 29 + L3 1、ext 94 = run 69 + reject 25、reject_ok 9、info 7）；native `compare_native.py` **195/195**（parity 92 + ext 94 + reject_ok 9）＋ info **7/7**；t2 前端 fixtures **202/202**；t3 运行期 fixtures **127/127**；旧 fixtures **467/467**（434 顶层 + 33 项目；161 正例 `.jbc` 逐字节相同、306 负例一致）；`ctest`（fresh Release）**29/29**；统一 CLI 脚本 **ALL 844 assertions passed**（隔离 TEMP 复跑；并发混跑时 TEMP 残留检查会假阳性）；diagnostics JSON **25/25**；旧批次探针 oracle 重放 + native 对拍全过（见集成报告 §4）；docs-site check/build/examples/verify-toolchain 通过；t5 独立验证 PASS、t6/t7/t8 GLM 5.4 审核 PASS（无阻塞项）、errata E-01..E-09 已登记。详见 [docs/JADEER_CLOSURES_INTEGRATION_REPORT_2026-12-24.md](https://deerluuu.github.io/jadeer-docs/docs/closures/)。
- 调用语法增强批次（2026-12-23 t7 在最终稳定树重建落盘）：stage1/2/3 均 **1,101,498 B**，SHA-256 `cc5973cf448acb748c026d882262a46647403a2bc24e8bf68f1b76e787bb1941`，`fixed_point: True`，`jadeer-jbc validate` 均 exit 0；旧种子（991,862 B / `fe6c7e6b…e686`）→ stage1（53.73 s）→ stage2（56.54 s）→ stage3（57.29 s），三者字节相同（fresh Release，CMake/Ninja VS 2022 x64）。源码基线 = t2 前端 + t3 emitter/runtime + t8 repair-round-2（t9 复审 PASS）。
- 调用语法增强批次验收（详见 [docs/JADEER_CALL_SYNTAX_INTEGRATION_REPORT_2026-12-23.md](https://github.com/DeerLuuu/jadeer-docs)）：oracle 探针语料 **278 条重放 278/278**（`gen_cases.py --check` 0 differ；`match` 263 / `reject_ok` 5 / `info` 10；L1 86 / L2 20 / L3 9）；native `compare_native.py` **match 263/263 + reject_ok 5/5**；fixtures `call_t2` **23/23**（--strict-emit）、`call_t3` **11/11**（extra 5）、`call_t8` **12/12**；旧行为回归 **124/124**（116 顶层 + 8 项目目录；72 正例 `.jbc` 与旧种子逐字节相同、52 负例一致）；`ctest`（Debug，独占）**21/21**；`scripts\test-jadeer-cli.ps1 -SkipSlow` **844 assertions**；`tests/diagnostics_json/run_tests.py` oracle **25/25** + VM **25/25**；oracle `check compiler/src` exit 0；旧种子可编译最终 `compiler/src`（bootstrap-safe）。独立验证 t4 PASS；GLM 5.4 审核 t5/t6 与返修复审 t9 均 PASS；无阻塞 finding；残余 D-01..D-11 与 errata E-01..E-05。
- 历史（泛型 / 抽象类型批次，2026-12-22）：自举固定点（t9 在最终稳定树重建落盘）：stage1/2/3 均 **991,862 B**，SHA-256 `fe6c7e6b6b86d6c5d6430de3665b5413d149b6386ce517970a6f06ad0c6de686`，`fixed_point: True`，`jadeer-jbc validate` 均 exit 0；旧种子（834,366 B / `27e8dd81…779a`）→ stage1（35.71 s）→ stage2（45.80 s）→ stage3（45.76 s），三者字节相同。源码基线 = t14 parser AppliedType 多段 base 回退修复 + t16 trait const 兼容求值顺序修复（最终候选 = t16 `FE6C7E6B…E686`）。
- 历史验收（泛型 / 抽象类型批次，2026-12-22，详见 [docs/JADEER_GENERICS_ABSTRACT_INTEGRATION_REPORT_2026-12-22.md](https://github.com/DeerLuuu/jadeer-docs)）：oracle 探针语料 **277 条重放 277/277**（`gen_cases.py --check` 0 differ；`match` 255 / `reject_ok` 8 / `info` 14）；native 单 stage 候选（旧种子→候选 = 最终 stage1）`compare_native.py` **match 255/255 + reject_ok 8/8**；fixtures `oop` **192/192**、`gen_t2` **46/46**、`gen_t3` **42/42**；旧行为回归 **124/124**（116 顶层 + 8 项目目录；72 正例 `.jbc` 与旧种子逐字节相同、52 负例一致）；`ctest`（fresh Release）**20/20**；`scripts\test-jadeer-cli.ps1 -SkipSlow` **844 assertions**；`tests/diagnostics_json/run_tests.py` oracle **25/25** + VM（候选）**25/25**；oracle `check compiler/src` exit 0；`compiler/src` 仍由旧种子编译（bootstrap-safe）。独立验证 t5 PASS；GLM 5.4 审核 t6/t7/t8/t13/t15/t17 均 PASS；返修轮 t10/t12/t14/t16 已合入，无阻塞 finding。残余：D-01..D-15 为契约接受的 v1 收窄/偏差；t17 F-1（low，D-15 异值检查在 trait 所在模块未被 import 时退化为 oracle 宽松行为）登记为 errata/残余限制。
- 历史（仍成立）：异常处理批次固定点 834,366 B / `27e8dd81…779a`（t7 重建，旧种子 761,509 B）；oracle 218/218、match 199/199、ctest 20/20、CLI 844、diagnostics 25/25×2，详见 [docs/JADEER_EXCEPTIONS_INTEGRATION_REPORT_2026-12-22.md](https://github.com/DeerLuuu/jadeer-docs)。批次 1：oracle 285/285、native 283 PASS/2 SKIP、新增 48 fixtures 48/48，详见 [docs/JADEER_LANGUAGE_BATCH1_INTEGRATION_REPORT_2026-12-22.md](https://github.com/DeerLuuu/jadeer-docs)。
- 新增 fixtures/测试：`compiler/fixtures/gen_t2_*`、`gen_t3_*`、`oop_*`、`call_t2_*`、`call_t3_*`、`call_t8_*` 及各自 README/runner；语料 `docs/probes/generics_abstract/`（277 条）与 `docs/probes/call_syntax/`（278 条 oracle 实测）；全部新增文件 `git check-ignore` 不被忽略（t7 复核：最终 71 个可见 untracked 文件，0 被忽略）。
- 文档站与文档：README、契约/errata/验证记录、能力/语言总结/语言指南、Host Builtins/VM/JBC/CLI 契约追加注记、docs-site 的泛型与抽象类型章节/类/类型/路线图/自举编译器/快速开始/CLI 诊断/总览已同步（t9 复跑 `docs-site` 的 `check` / `build` / `verify` / `verify:toolchain` 通过）。**调用语法增强批次（2026-12-23）**：README、`JADEER_CALL_SYNTAX_CONTRACT.md` errata/验证记录、`JADEER_CURRENT_CAPABILITIES.md` §0.8、`JADEER_FINAL_LANGUAGE_SUMMARY.md`、`JADEER_LANGUAGE_GUIDE.md`、`JADEER_VM_VS_LANGUAGE_GAP_2026-12-22.md`、VM/Host/JBC/CLI 契约注记、docs-site 的 roadmap/functions/syntax-basics/selfhost-compiler/cli-diagnostics/runtime/index 与新增调用语法页已同步，并复跑 docs-site `check`/`build`/`verify`/`verify:toolchain` 通过；详见集成报告。

> 上述验证全部来自 C11 原生测试与纯 native 自举链路；公开仓库与文档站都以这套 native 行为为唯一基线。

## 验证基线（2026-12-23，模式匹配 match/case 批次集成）

- 模式匹配批次（2026-12-23 t7 在最终稳定树重建落盘）：stage1/2/3 均 **1,206,895 B**，SHA-256 `4fdd979a0dea958df4d6c5e4af236e29b126902a96e32c391abcbad7a1e2ca8a`，`fixed_point: True`，`jadeer-jbc validate` 均 exit 0；旧种子（1,101,498 B / `cc5973cf…1941`）→ stage1（66.86 s）→ stage2（67.13 s）→ stage3（68.09 s），三者字节相同（fresh Release，CMake/Ninja VS 2022 x64）。源码基线 = t2 前端 + t3 emitter/runtime + t8 repair-round-2 + t10 repair（`is T` 收窄规范名）+ t11 复审 PASS。
- 模式匹配批次验收（详见 [docs/JADEER_MATCH_CASE_INTEGRATION_REPORT_2026-12-23.md](https://github.com/DeerLuuu/jadeer-docs)）：oracle 探针语料 **270 条重放 270/270**（`gen_cases.py --check` 0 differ；`match` 260 / `reject_ok` 2 / `info` 8；L1 65 / L2 17 / L3 33）；native `compare_native.py` **match 260/260 + reject_ok 2/2**（+ info 8 记录）；fixtures `match_t2` **76/76**（--strict-emit）、`match_t3` **12/12**；旧行为回归 **124/124**（旧正例 `.jbc` 逐字节相同；唯一预期翻转 `gen_t3_neg_print_any`：EmitError→接受输出 `5`，oracle 一致，D-08）；旧批次对拍 call 263/263、gen 255/255、exc 199/199；`ctest` **22/22**（独占串行）；`scripts\test-jadeer-cli.ps1` **846 assertions**；`tests/diagnostics_json/run_tests.py` oracle **25/25** + VM **25/25**；oracle `check compiler/src` exit 0；旧种子可编译最终 `compiler/src`（bootstrap-safe）。独立验证 t4 PASS；GLM 5.4 审核 t5/t6、复审 t9/t11 PASS；返修轮 t8/t10 已合入；残余 D-01..D-15 与 errata E-01..E-18。
- 新增唯一 append-only opcode **`JO_IS_TAG = 0x49`**（`any` 主体 Array/Tuple/Dictionary 种类测试；header/VM validate+execute/bc_format validate/jbc_tool 名称与 dump/ctest）；`.jbc` 格式/版本/记录布局不变；旧镜像 validate 0、旧正例 `.jbc` 逐字节不变；`print(any)`/异常类与 `is T` 流收窄按 oracle 放宽（D-08：旧负例 `gen_t3_neg_print_any.jde` 翻转，非回归）、`print(any)` 枚举值显示 `<Kind>`（D-09）。

## 验证基线（2026-12-23，with 上下文管理批次集成）

- with 批次（2026-12-23 t7 在最终稳定树重建落盘）：stage1/2/3 均 **1,235,294 B**，SHA-256 `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9`，`fixed_point: True`，`jadeer-jbc validate` 均 exit 0；旧种子（1,206,895 B / `4fdd979a…ca8a`）→ stage1（69.10 s）→ stage2（69.37 s）→ stage3（68.98 s），三者字节相同（fresh Release，CMake/Ninja VS 2022 x64）。源码基线 = t2 前端 + t3 emitter/runtime + t8 repair-round-2（继承 hooks 的 exports 回退 + Unknown 签名 poison 吸收）+ t9 复审 PASS。
- with 批次验收（详见 [docs/JADEER_WITH_INTEGRATION_REPORT_2026-12-23.md](https://github.com/DeerLuuu/jadeer-docs)）：oracle 探针语料 **229 条重放 229/229**（`gen_cases.py --check` 0 differ；`with` 214 / `reject_ok` 4 / `info` 11；L1 46 / L2 15 / L3 17）；native `compare_native.py` **with 214/214 + reject_ok 4/4**（+ info 11 记录）；fixtures `with_t2` **90/90**、`with_t3` **22/22**；旧行为回归 **124/124**（官方脚本）与 **362/362**（全量 fixtures：140 正例 `.jbc` 与旧种子逐字节相同、222 负例诊断一致）；旧批次对拍 call 263/263、gen 255/255、exc 199/199、match 260/260；`ctest` **23/23**（含 `test_get_pending`）；`scripts\test-jadeer-cli.ps1` **846 assertions**；`tests/diagnostics_json/run_tests.py` oracle **25/25** + VM **25/25**；oracle `check compiler/src` exit 0；旧种子可编译最终 `compiler/src`（bootstrap-safe）。独立验证 t4 PASS；GLM 5.4 审核 t5/t6、复审 t9 PASS；返修轮 t8 已合入。
- with 批次新增唯一 append-only opcode **`JO_GET_PENDING = 0x4A`**（已实现并有原生 `ctest` `test_get_pending`；**本批 emitter 不发射**，with 的主体异常用既有通配 EXCEPT(JV_NULL) + FINALLY 每层 2 个表项捕获；with 程序新增恰 1 个 JV_NULL 池常量；`.jbc` 格式/版本/记录布局不变，旧镜像 validate 0、旧正例 `.jbc` 逐字节不变）。D-01（`any` 管理器 Sema 拒绝，reject_ok ng01）、D-02（with 别名只读：赋值/`+=`/`out` 实参 → AssignToConst，reject_ok ng02–ng04）为契约接受的 v1 收窄；D-03/D-04 为 oracle 跨模块 quirk 仅 info。

## 验证基线（2026-12-23，项目命令 + Unicode 自包含集成）

- **交付**：`jadeer new <path>` / `jadeer init [path]`（t1 契约冻结；模板 90 字节 `b86d0ea4…bc2d`；只生成 `main.jde`）；最小发行三件套 `jadeer.exe` + `jadeer-vm.exe` + `stage1.jbc`，无需 `compiler/src`/`unicode_scalars.txt`/源码根。Unicode C′：`jadeer-vm.exe` 仅在 `std.fs.read_text` 真实读取 `compiler/src/lexer/unicode_scalars.txt` 返回 not-found 且路径精确时，按算法合成 4,382,592 字节表（SHA-256 `e0a7693f…6847e`；1,112,064 标量）；真实文件优先；其它错误原样传播。`jadeer.exe` 的源码根改为可选：显式无效 `JADEER_SOURCE_ROOT` 仍 exit 3；未设置时祖先旧源码根若存在则沿用旧行为，否则编译 cwd=调用方 cwd。详见 [docs/JADEER_PROJECT_COMMANDS_CONTRACT.md](https://deerluuu.github.io/jadeer-docs/docs/project-commands/)、[docs/JADEER_UNICODE_RESOURCE_ADR.md](https://github.com/DeerLuuu/jadeer-docs)。
- **独立验证与审核**：t5 独立验证 **PASS**（285 pass / 0 fail / 1 skip；唯一 SKIP 为契约允许代码审查的 F-05；最小三件套 iso 上 new→run 输出 `Hello, Jadeer!\n`，`check` 输出 `jadeer: check ok: main.jde\n`；iso 始终恰 3 文件）；t6（new/init，verdict PASS，审核者矩阵 964/0/0）、t7（Unicode C′，verdict PASS，独立探针 177/0 Windows + Linux 24/0）；无阻塞 finding。详见 `scripts/jadeer-project-commands-t3-report.md`、`scripts/jadeer-unicode-resource-t4-report.md`、`scripts/jadeer-t5-independent-verification-report.md`。
- **t8 最终稳定树实测（fresh out-of-tree Release，三件套 iso，无源码根 cwd，JADEER_* 清空）**：`jadeer.exe` 74,752 B / `jadeer-vm.exe` 162,304 B / `jadeer-jbc.exe` 162,816 B；`jadeer-vm --version` 仍 `0.2.0`；`jadeer --version` 仍 `jadeer 1.0.0`。固定点重建 73.34 / 67.85 / 70.02 s，三级同哈希 `52d22269…ed1d9` / 1,235,294 B、validate 0、previous_seed 同哈希。ctest 24/24；`scripts/test-jadeer-project-commands.ps1` 690 pass / 0 fail / 1 skip；`scripts/test-jadeer-unicode-resource.ps1` 148 pass / 0 fail / 0 skip；旧 `test-jadeer-cli.ps1` 847 assertions；t5 独立脚本复跑结果见集成报告。`tests/test_jadeer_project_commands.c`、t5/t8 证据日志已从 `.gitignore` 放行可正常跟踪。详见 [docs/JADEER_PROJECT_UX_INTEGRATION_REPORT_2026-12-23.md](https://deerluuu.github.io/jadeer-docs/docs/project-commands/)。
- **残余限制**：Windows x64 为系统验证平台，Linux/WSL 有交叉验证，macOS 未验证；F-05 仅代码审查/白盒；无 `--force`/`--name`/`--template`/`--quiet`/`--no-git`；不实现 `jadeer test`/包管理/LSP/watch；`std.fs` 中用户可见的非回退项为 `read_bytes`/`write_text`/`write_bytes`；新 jadeer + 旧 VM 且无源码根不受支持（显式 exit 3 + hint，无产物）；docs-site 在本仓库按既有策略被忽略（独立文档仓库），本地已同步并通过 check/build/verify/verify:toolchain。

## 许可

本仓库以 [MIT License](LICENSE) 发布，Copyright (c) 2026 DeerLuuu。

## 文档

完整文档位于独立仓库 **<https://github.com/DeerLuuu/jadeer-docs>**，在线阅读 <https://deerluuu.github.io/jadeer-docs/>。本仓库不包含文档站源码或 `.github/workflows`；文档站由独立仓库构建并部署。

- 异常处理（v1）：<https://deerluuu.github.io/jadeer-docs/docs/exceptions/>
- 泛型与抽象类型（v1）：<https://deerluuu.github.io/jadeer-docs/docs/generics-abstractions/>
- 调用语法增强（v1）：<https://deerluuu.github.io/jadeer-docs/docs/call-syntax/>
- 模式匹配 match / case（v1）：<https://deerluuu.github.io/jadeer-docs/docs/match-case/>
- with 上下文管理（v1）：<https://deerluuu.github.io/jadeer-docs/docs/with/>
- 闭包 / lambda / Callable（v1）：<https://deerluuu.github.io/jadeer-docs/docs/closures/>
- 项目命令 `jadeer new` / `jadeer init`：<https://deerluuu.github.io/jadeer-docs/docs/project-commands/>
- 标准库（String、Range、std.*、Array/Dictionary 方法）：<https://deerluuu.github.io/jadeer-docs/docs/stdlib/>
- 原生运行时、自动 GC 与诊断：<https://deerluuu.github.io/jadeer-docs/docs/native-runtime/>、<https://deerluuu.github.io/jadeer-docs/docs/cli-diagnostics/>
- 诊断回归测试说明：[tests/diagnostics_json/README.md](tests/diagnostics_json/README.md)
- 跨语言 benchmark 套件与实测报告：[benchmark/README.md](benchmark/README.md)、[benchmark/REPORT.md](benchmark/REPORT.md)
