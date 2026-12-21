# Jadeer

Jadeer 是一门面向本地软件的静态类型编程语言：源码（`.jde`）编译为 `.jbc` 字节码镜像，再由 C11 编写的原生虚拟机执行。

公开仓库 `DeerLuuu/jadeer` 是一套**纯 native VM + 自举固定点 + 统一命令行工具**发布，包含：

- **自举编译器**（`compiler/`）：用 Jadeer 自己编写的 Lexer、Parser、AST、Sema、HIR、链接器、`.jbc` v2 发射器与结构化诊断输出；
- **原生运行时**（`runtime-native/`）：C11 实现的 `jadeer_rt`（GC、值与容器、类与对象、VM、`.jbc` 加载/校验、Host Builtins）及三个命令行工具：统一入口 **`jadeer`**（`build` / `run` / `check`）、**`jadeer-vm`**、**`jadeer-jbc`**；
- **固定点种子**（`build/selfhost/`）：可直接由 `jadeer-vm` 执行的 `stage1.jbc`、`stage2.jbc`、`stage3.jbc` 与 `fixpoint.txt`。

**公开版本只通过 native VM 运行自举编译器镜像，只需要 C11 原生工具与仓库附带的固定点种子；`jadeer` 自身不依赖 Rust、Node 或任何第三方库。**

## 在线文档

- **GitHub Pages**：<https://deerluuu.github.io/jadeer-docs/>
- **独立文档仓库**：<https://github.com/DeerLuuu/jadeer-docs>（MIT License）
- **Jadeer 主仓库**：<https://github.com/DeerLuuu/jadeer>（MIT License）

文档覆盖纯 native 快速开始、当前语言子集、标准库、自举编译器、原生运行时、工具与诊断、下一阶段路线；所有未实现能力明确标注。

## 快速开始（纯 native）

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

结构化诊断（`schemaVersion 1`，完整 schema、排序/转义规则与验收矩阵见[文档站的工具与诊断页](https://deerluuu.github.io/jadeer-docs/)）：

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

> 直接经 `jadeer-vm` 运行编译器镜像时，编译失败仍不会改变 VM 的退出码（仍为 0）；脚本请使用统一 `jadeer build/check/run` 的退出码，或读取 `--diagnostics-json` 文档的 `ok` 字段。`jadeer` 在任意 cwd 都能找到 `stage1.jbc`、`jadeer-vm` 与 `compiler/src/lexer/unicode_scalars.txt`；直接用 `jadeer-vm` 运行 stage1 时仍需在仓库根目录执行（或设置 `JADEER_SOURCE_ROOT` 后经 `jadeer` 调用）。

## 统一 `jadeer` 命令

```text
jadeer build <entry.jde> [-o <out.jbc>] [--sema-root <dir>] [--diagnostics-json <path>]
jadeer check <entry.jde> [--sema-root <dir>] [--json] [--diagnostics-json <path>]
jadeer run   <entry.jde> [--sema-root <dir>] [--diagnostics-json <path>] [-- <program args>...]
jadeer --help | -h            jadeer --version        # jadeer 1.0.0
```

- 源码 `runtime-native/tools/jadeer.c`，CMake target `jadeer`，Windows 产物 `build\Release\jadeer.exe`；C11、自包含、不链接 `jadeer_rt`、不调用 Rust/Node。
- **工具链定位**：默认从可执行文件目录与祖先目录查找 `stage1.jbc`、`jadeer-vm`、源码根；可用 `JADEER_STAGE1`、`JADEER_VM`、`JADEER_SOURCE_ROOT` 显式覆盖（覆盖无效即退出 3，不回退默认）。
- `build` 默认输出为入口的 `.jde`→`.jbc`（同目录）；成功时同目录临时文件 + 原子替换发布；失败不创建/不修改目标。`check` 跑到 emit 阶段但从不发布 `.jbc`；`run` 编译到私有临时镜像后用 `jadeer-vm` 运行，stdout/stderr 逐字节透传程序输出。
- **退出码**：`0` 成功；`1` `run` 未捕获异常（VM 1）；`2` 用法错误；`3` 环境/工具链/输入/内部 I/O 错误（含缺失入口、缺失工具链、编译器未产出合法诊断文档）；`4` 编译失败（编译器给出合法 `ok=false` 文档）；`5` `run` 运行期失败（VM 退出 3/4/5 等映射）。`run` 的编译失败（4）与运行期失败（1/5）可区分。
- **结构化诊断**：`check --json` 把文档原样写到 stdout；`--diagnostics-json <path>`（`build`/`check`/`run`）在编译结束（退出码 0 或 4）时发布文档。文档为紧凑单行 UTF-8 JSON + LF，含 `schemaVersion:1`、`ok`、`entry`、`mode`、`semaRoot`、`module`、`summary{errors,warnings,notes,total}`、`diagnostics[]`；每条含 `severity,phase,code,message,module` 与可选的 `file`、`span{startLine,startColumn,endLine,endColumn}`（1 基、左闭右开）。`phase` ∈ `lex/parse/sema/hir/lower/link/emit`；emitter/link 等字符串型错误不伪造位置；成功是合法空诊断文档。完整 schema、排序、转义与验收矩阵见契约文档。
- 已知边界：非目标 `new`/`test`/LSP/watch；缺失被导入模块、无效 UTF-8、写盘失败等 I/O 异常以退出码 3 报告而不产生 schema 诊断；Windows 不支持超过 260 字符的路径；`entry` 与 `--sema-root` 应共享同一拼写前缀（别名路径可能得到 `EntryOutsideSemaRoot`）；Ctrl+C 清理为 best-effort；Rust oracle（`runtime/`）的 `jadeer check/run <source-root>` 行为保持不变，与本 native `jadeer` 是不同产物。

## 自举固定点

```text
stage1.jbc（678,869 B，仓库附带的可执行自举编译器种子）
    │  编译 compiler/src/main.jde --sema-root compiler/src --emit-jbc ...
    ▼
stage2.jbc（678,869 B）
    │  再编译 compiler/src
    ▼
stage3.jbc（678,869 B）
stage1 == stage2 == stage3；fixed_point: TRUE
```

- 三级镜像 SHA-256 均为 `0113a6181edbdc185379ba0c9cec4346e6ce55356da96f26bdd9d22f2ef3eade`；`jadeer-jbc validate` 均返回 0。
- 用统一 CLI 重建（在仓库根执行）：

  ```powershell
  .\build\Release\jadeer.exe build .\compiler\src\main.jde --sema-root .\compiler\src -o .\stage2-check.jbc --diagnostics-json .\stage2-check.json
  $env:JADEER_STAGE1 = (Resolve-Path .\stage2-check.jbc).Path
  .\build\Release\jadeer.exe build .\compiler\src\main.jde --sema-root .\compiler\src -o .\stage3-check.jbc --diagnostics-json .\stage3-check.json
  Remove-Item Env:JADEER_STAGE1
  Get-FileHash .\build\selfhost\stage1.jbc, .\stage2-check.jbc, .\stage3-check.jbc -Algorithm SHA256
  ```

  每一步约需 5 分钟（VM 需完整运行编译器）。也可以用 `jadeer-vm` + `stage1.jbc` 的底层命令完成同样的事。
- `build/selfhost/fixpoint.txt` 记录最近一次重建的 stage2/stage3 体积、SHA-256 与 `fixed_point: True`。
- 编译器源码为 `compiler/src/`，包含跨模块 HIR（`hir/project.jde`）、项目级链接（`hir/link.jde`）与项目模式 `--emit-jbc <out> --sema-root <root>`；结构化诊断位于 `compiler/src/diagnostics/json.jde`。
- 自举成功不等于语言功能完整：当前只覆盖固定子集，详见下文与在线语言概览。

## 当前语言子集

| 领域 | 支持内容 |
|---|---|
| 值与类型 | `int`（任意精度大整数）、`float`（binary64，正确舍入）、`bool`、`String`（UTF-8）、`void`；`T?` 与 `null` |
| 容器 | `Array[T]`、`Dictionary[K, V]`、`Set[T]`、`Tuple[...]`（元组元素不可变、下标须为常量、不能遍历/作键） |
| 运算符 | 算术、比较、逻辑、位运算、字符串/容器成员测试、条件表达式、复合赋值 |
| 控制流 | `if/elif/else`、`while`、`for x in Array/Dictionary/Set`、`break`、`continue`、`pass` |
| 函数 | 顶层函数、递归、显式参数/返回类型；顶层 `var`/`const`；`print(...)` 支持 0..n 个实参 |
| 类与继承 | 普通非泛型类、带初始值字段、实例方法、`self`、`_init`、`Type.new(args)`、`extends` 单继承、字段/方法继承、覆写动态分派 |
| 枚举与类型测试 | 顶层 enum（显式值、负值、别名）、`Color.Red` 访问；类与枚举目标上的 `is`/`is not`/`as` |
| 模块 | `from a.b import name as alias`、相对导入、用户模块 `from mod import *`、项目模式整图链接（`--sema-root`；循环导入报 `ImportCycle`） |
| 内建与字符串 | 动态 `print`（String/int/bool/null；不支持 float 与容器）、`len`、`range(n)` / `range(a,b)`、UTF-8 字面量与标量索引、`starts_with`/`ends_with`、`in`/`not in`、`Array.append/pop` 等内建方法 |
| 标准库 | `std.fs` 文本与原始字节读写、`std.env.args`、`std.text.utf8_bytes`、`std.num.float_bits`、`std.bytes.concat` / `fnv1a64` |

Host Builtins 核心表共 **26 项 / 34 slots**，`jadeer-vm` 默认注入；`.jbc` 支持 v1/v2，v2 带 FNV-1a 64 校验和。

## 当前限制（摘要）

- **未进入自举编译器的特性**：泛型、`interface`/`implements`/`trait`/`abstract`、`static` 成员、类内 `const`、`super`、`match`、`try/except/finally`、`raise`、`with`、`await`/async、`Callable`/闭包/函数引用、默认参数、varargs、`out`、关键字实参/展开实参。写出这些语法会产生诊断，程序不会编译。（Rust oracle 对这些特性另有 Stage 8A–8C-min 支持；native 自举编译器以这里列出的子集为准。）
- **容器**：`Tuple` 元素不可变、下标必须是常量、不能遍历、不能作 `Dictionary` 键或 `Set` 元素；`Set` 没有下标；`const` 不能是容器；`print` 不支持容器。
- **可空性**：不做流敏感收窄（判空之后仍需显式 `as`/类型检查）；可空值不能参与算术、取下标或调用方法。
- **类**：单继承；字段必须有初始值；子类字段不能遮蔽父类字段；父类有 `_init` 时子类不能再定义 `_init`；没有 `static`/`super`。
- **内建**：`print(float)` 与 `print(容器)` 不支持；`int()`/`float()`/`bool()`/`String()`、`abs/min/max`、`assert` 尚未进入自举编译器。
- **编译器/工具链**：直接 `jadeer-vm ... stage1.jbc -- ... --emit-jbc` 时编译失败仍是 VM 退出 0，需用统一 `jadeer` 的退出码或 `--diagnostics-json` 的 `ok`；统一 `jadeer` 的已知边界见上一节；编译器不做缺失返回值检查（缺少返回值的路径运行到时会以 `bad-tag` 终止）。
- **平台/工具**：目前主要在 Windows x64 验证；没有 `new`/`test` 子命令、包管理、正式 LSP、REPL、debugger；没有网络、std.scene 或完整 AI 运行时。

## 验证基线（2026-12-21，t7 集成）

- 自举固定点：stage1/2/3 均 **678,869 B**，SHA-256 `0113a6181edbdc185379ba0c9cec4346e6ce55356da96f26bdd9d22f2ef3eade`，`fixed_point: True`，`jadeer-jbc validate` 均 0。
- native 主 ctest：**19/19**（17 个既有测试 + `test_jadeer_cli`、`test_jadeer_cli_integration`）；独立测试集 `tests/independent` 65/65、vm-runner 5/5、jbc-tool 5/5、host-builtins 4/4。
- 统一 CLI 验收：`scripts\test-jadeer-cli.ps1` 对真实工具链 **847 条断言通过**；独立验证 t4 自写矩阵 109 用例 / 1434 断言 / 0 失败、320 次子进程调用零 TEMP 残留；GLM 5.4 审核 t5（诊断）/ t6（CLI）均 **PASS**（0 blocking）。
- 自举 fixtures：顶层 42 个 = 正例 26 / 负例 16；旧种子与新 stage1 的 exit/stdout/stderr/镜像 SHA 全一致（0 mismatch），正例镜像 `validate` 0；`compiler/fixtures/containers_project` 一致。结构化诊断回归 `tests/diagnostics_json/run_tests.py` 24/24 通过（另有合成 serializer 自测覆盖 warning/note/link/lower 与控制字符转义）。
- 集成复核：t7 `acceptance.py` 34 项检查全过（12 份 JSON 文档经契约 schema 与独立校验器核验）。
- 文档站：15 篇文档、10 个示例；示例与工具链验证均由自举 stage1 + native VM 完成。

> 上述验证全部来自 C11 原生测试与纯 native 自举链路；公开仓库与文档站都以这套 native 行为为唯一基线。

## 许可

本仓库以 [MIT License](LICENSE) 发布，Copyright (c) 2026 DeerLuuu。

## 文档

完整文档位于独立仓库 **<https://github.com/DeerLuuu/jadeer-docs>**，在线阅读 **<https://deerluuu.github.io/jadeer-docs/>**。本仓库不包含文档站源码、文档目录或 `.github/workflows`；文档站由独立的文档仓库构建并部署。

- 工具与诊断文档（统一 CLI、退出码、结构化诊断）：<https://deerluuu.github.io/jadeer-docs/>
- 快速开始：<https://deerluuu.github.io/jadeer-docs/>
- 诊断回归测试说明：[tests/diagnostics_json/README.md](tests/diagnostics_json/README.md)
