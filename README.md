# Jadeer

Jadeer 是一门面向本地软件的静态类型编程语言：默认非空、以缩进分块、语法克制，源码（`.jde`）编译为 `.jbc` 字节码镜像，再由 C11 编写的原生虚拟机执行。

本仓库公开的是 Jadeer 的**自举编译器**与**原生运行时**：

- **自举编译器**（`compiler/`）——用 Jadeer 自己编写的编译器前端：Lexer、Parser、Sema、HIR、字节码发射器，共 17 个模块，全部是 `.jde` 源码。
- **原生运行时**（`runtime-native/`）——C11 实现的 `jadeer_rt` 静态库（GC、值与容器、类与对象、VM、`.jbc` 加载与校验、Host Builtins），以及两个命令行工具：`jadeer-vm`（运行器）和 `jadeer-jbc`（只读检查器）。

> **自举固定点已达成**：编译器编译自己得到 stage2，再用 stage2 编译自己得到 stage3，三个镜像**逐字节相同**——
> `stage1.jbc == stage2.jbc == stage3.jbc`，均为 **585,048 bytes**，
> SHA-256 `d8222570327e0a8d423c9a303336b57b1c2fc8863a9f6e63a2f6116ffa9ef1c3`，`fixed_point: TRUE`。

## 仓库内容

```text
.
├── LICENSE                      MIT 许可证
├── compiler/
│   ├── src/                     自举编译器源码（Jadeer 编写）
│   │   ├── main.jde             编译器入口：命令行参数解析与各阶段驱动
│   │   ├── lexer/               词法分析（含 unicode_scalars.txt，Unicode 标量表）
│   │   ├── parser/              语法分析 → AST
│   │   ├── ast/                 AST 定义、文本 dump、交互式 HTML 视图
│   │   ├── sema/                语义分析（单文件分析与跨模块项目分析）
│   │   ├── hir/                 高层 IR：lower / link / dump
│   │   └── bytecode/            .jbc 发射器
│   └── fixtures/                回归 fixture：正例 jbc_*.jde / sample.jde，反例 neg_*.jde
├── runtime-native/
│   ├── CMakeLists.txt           CMake 工程（C11，无第三方依赖）
│   ├── include/jadeer_rt.h      运行时公开 C API
│   ├── src/                     GC、值/容器、类与对象、VM、.jbc 格式、平台层、Host Builtins
│   ├── tools/                   vm_runner.c（jadeer-vm）、jbc_tool.c（jadeer-jbc）
│   └── tests/                   ctest 单元测试，以及 tests/*-independent 独立验证套件
└── build/selfhost/              自举固定点镜像与报告：stage1/2/3.jbc、fixpoint.txt
```

## 环境要求

- **Windows x64**（原生 VM 目前主要在该平台验证；`CMakeLists.txt` 含非 MSVC 分支，但其它平台未经系统性验证）
- **Visual Studio 2022**，安装"使用 C++ 的桌面开发"工作负载（MSVC v143、Windows SDK、内置 CMake 与 Ninja）
- 命令示例以 PowerShell 给出；`--` 之后的内容会原样传给原生程序

## 构建原生运行时

在仓库根目录执行（Visual Studio 生成器，无需开发者命令行环境）：

```powershell
cmake -S runtime-native -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target jadeer-vm jadeer-jbc
```

产物：`build\Release\jadeer-vm.exe` 与 `build\Release\jadeer-jbc.exe`。
若本机 Visual Studio 版本不同，请按 `cmake --help` 列出的生成器名称调整 `-G`。

也可以在 "x64 Native Tools Command Prompt for VS 2022" 中使用 Ninja：

```powershell
cmake -S runtime-native -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target jadeer-vm jadeer-jbc
```

此时产物直接位于 `build\`（下文命令中的 `.\build\Release\` 相应改为 `.\build\`）。构建全部目标（含测试程序）并运行 ctest：

```powershell
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

共 17 个 ctest 目标（GC、值、BigInt、容器、对象、可调用、VM、异常、任务、挂起、平台层、语言语义、字节码格式、运行器、检查工具、Host Builtins），在 Windows x64 Release 构建下 17/17 通过。`runtime-native/tests/` 下的 `independent`、`host-builtins-independent`、`jbc-tool-independent`、`vm-runner-independent` 四个子目录是各自独立的 CMake 工程，可按同样方式单独配置与构建。

## 快速开始

1. 新建 `hello.jde`：

   ```jadeer
   func greet(name: String) -> String:
       return "你好, " + name

   func main() -> void:
       var who: String = "Jadeer"
       print(greet(who))
       print("len:", len(who))
   ```

2. 用仓库自带的 `stage1.jbc` 编译它（**在仓库根目录执行**，见下文说明）：

   ```powershell
   .\build\Release\jadeer-vm.exe .\build\selfhost\stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- .\hello.jde --emit-jbc .\hello.jbc
   ```

   预期输出：

   ```text
   file: .\hello.jde
   chars: 164 tokens: 54 errors: 0
   comments: 0
   SEMA: diagnostics 0
   JBC: wrote .\hello.jbc bytes 459 functions 2 classes 0
   ```

   （`chars` 随源码换行符 LF / CRLF 与末尾换行略有差异；`tokens` 与 `bytes` 不变。）

3. 运行生成的镜像：

   ```powershell
   .\build\Release\jadeer-vm.exe .\hello.jbc
   ```

   ```text
   你好, Jadeer
   len: 6
   ```

命令要点：

- `jadeer-vm` 的选项放在 `--` 之前；`--` 之后的参数通过进程参数注册表交给程序，编译器的 `main()` 用 `std.env.args()` 读取。
- `--entry main` 指定入口函数（默认即 `main`），入口函数必须无参。
- `--max-steps / --max-depth / --max-stack-slots unlimited` 解除 VM 的步数、调用深度与栈槽预算（默认分别为 10,000,000 / 256 / 1,048,576）。编译器自举需要远超默认值的预算；运行自己编出的小程序时可以省略。
- `--emit-jbc <out.jbc>` 写出镜像；输出目录需已存在。
- **为什么要在仓库根目录执行**：自举编译器的词法分析器按相对路径 `compiler/src/lexer/unicode_scalars.txt` 加载 Unicode 标量表，源码中出现 `\u` / `\U` 转义时需要它；编译 `compiler/src` 自身时必须满足这一点。
- **成功判据**：前端在词法/语法/语义/发射阶段报错时只打印诊断，并以状态码 0 退出且不写出 `.jbc`。请以是否出现 `JBC: wrote` 行（或输出文件是否生成）为准。

`jadeer-vm` 的退出码：

| 退出码 | 含义 |
|---|---|
| 0 | 成功（含 `--help` / `--version`） |
| 1 | 未捕获的异常 |
| 2 | 用法错误 |
| 3 | 模块加载失败（文件不存在、镜像无效、缺少 builtin） |
| 4 | 入口函数不存在，或参数个数不为 0 |
| 5 | 运行时错误（栈溢出、步数耗尽、除零等） |

### 单文件模式与项目模式

- **单文件模式**（不传 `--sema-root`）：只编译入口文件，不能 import 其它用户模块。
- **项目模式**（传 `--sema-root <dir>`）：入口模块名由入口文件相对 `<dir>` 的路径推出；编译器递归加载整张 import 图，lower + link 后写出**单个** `.jbc`。import 路径以 `.` 分隔并映射到文件（`from util.greet import greet` → `<dir>/util/greet.jde`），`..` 表示上一级目录，用户模块支持 `from mod import *`。

多文件示例：

```text
hello/
├── main.jde            from util.greet import greet
└── util/greet.jde      func greet(name: String) -> String: ...
```

```powershell
.\build\Release\jadeer-vm.exe .\build\selfhost\stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- .\hello\main.jde --emit-jbc .\hello\app.jbc --sema-root .\hello
.\build\Release\jadeer-vm.exe .\hello\app.jbc
```

编译器输出中的 `modules 2 ... entry main` 表示两个模块已被链接进一个镜像。

### 查看编译器选项与中间结果

编译器自己的参数通过 `--` 传入，`-- --help` 列出全部选项。除 `--emit-jbc` 外，常用的还有 `--parse`（AST 摘要与语法错误）、`--sema`（语义诊断）、`--hir`（HIR dump）、`--dump`（完整 AST 文本）、`--dump-view <out.html>`（交互式 AST 视图）：

```powershell
.\build\Release\jadeer-vm.exe .\build\selfhost\stage1.jbc -- .\hello.jde --parse
```

（`--help` 文本中的 `jadeer run compiler/src -- ...` 是编译器沿用的历史调用写法；在本仓库中，等价写法就是上面的 `jadeer-vm <stage>.jbc -- ...`。）

### 检查 .jbc 镜像

`jadeer-jbc` 是只读检查工具，从不执行字节码（子命令 `info` / `validate` / `dump`；退出码 0 成功、2 用法错误、3 文件或加载错误、4 镜像无效）：

```powershell
.\build\Release\jadeer-jbc.exe info .\build\selfhost\stage1.jbc
.\build\Release\jadeer-jbc.exe validate .\build\selfhost\stage1.jbc      # 输出 valid，退出码 0
.\build\Release\jadeer-jbc.exe dump .\hello.jbc --max-string unlimited   # 常量池、函数反汇编与元数据
```

`info` 对 stage1.jbc 的输出开头如下（镜像格式 `JADEERBC v2`，带校验和）：

```text
size: 585048 bytes
format: JADEERBC v2
flags: checksum
checksum: present
pool: 10305 records
root: #10304 module "main"
module: "main" functions=468 globals=5
```

## 自举固定点

三个镜像的关系：

| 镜像 | 产生方式 | 大小 | SHA-256 |
|---|---|---|---|
| `build/selfhost/stage1.jbc` | 自举编译器镜像；首次由参考实现（不随本仓库发布）编译 `compiler/src` 得到 | 585,048 bytes | `d8222570…f1c3` |
| `build/selfhost/stage2.jbc` | `jadeer-vm` 运行 **stage1** 编译 `compiler/src` | 585,048 bytes | `d8222570…f1c3` |
| `build/selfhost/stage3.jbc` | `jadeer-vm` 运行 **stage2** 编译 `compiler/src` | 585,048 bytes | `d8222570…f1c3` |

完整的 SHA-256 均为 `d8222570327e0a8d423c9a303336b57b1c2fc8863a9f6e63a2f6116ffa9ef1c3`；`build/selfhost/fixpoint.txt` 记录了 stage2/stage3 的长度、哈希与 `fixed_point: TRUE`。镜像内含 17 个模块、468 个函数、155 个类、10 个枚举。由于三者相同，其中任意一个都可以作为"当前编译器"使用，也能再次编译出与自身完全相同的镜像。

**校验仓库中的镜像：**

```powershell
Get-FileHash .\build\selfhost\stage*.jbc -Algorithm SHA256
```

**在本机复现固定点**（仓库根目录；Release 构建下一次自编译约需 3 分钟）：

```powershell
$out = "$env:TEMP\jadeer-selfhost"
New-Item -ItemType Directory -Force $out | Out-Null

.\build\Release\jadeer-vm.exe .\build\selfhost\stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- .\compiler\src\main.jde --emit-jbc "$out\stage2.jbc" --sema-root .\compiler\src
.\build\Release\jadeer-vm.exe "$out\stage2.jbc" --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- .\compiler\src\main.jde --emit-jbc "$out\stage3.jbc" --sema-root .\compiler\src

Get-FileHash "$out\stage2.jbc", "$out\stage3.jbc" -Algorithm SHA256   # 两者均应为 d8222570…f1c3
```

每次自编译成功时编译器打印的最后一行为：

```text
JBC: wrote <path> bytes 585048 modules 17 functions 468 classes 155 enums 10 entry main
```

## 语言能力概览

以下是**自举编译器当前能编译并通过 `jadeer-vm` 运行**的子集（以 `compiler/fixtures/` 中的 fixture 为回归依据）：

| 领域 | 支持内容 |
|---|---|
| 值与类型 | `int`、`float`（IEEE 754 binary64）、`bool`、`String`、`void`；默认非空，可空类型 `T?` 与 `null`（可空值目前只支持相等比较） |
| 运算符 | `+ - * / // % **`（`/` 为真除法）、位运算 `& \| ^ ~ << >>`、比较 `== != < <= > >=`、短路 `and` / `or` / `not`、字符串成员测试 `in` / `not in`、条件表达式 `a if cond else b`、复合赋值（作用于局部变量、全局变量与字段；数组元素暂不支持） |
| 控制流 | `if / elif / else`、`while`、`for x in <Array>`、`break`、`continue`、`pass` |
| 函数 | 顶层函数、递归、带类型标注的参数与返回值、`return`、顶层 `var` / `const` 全局变量 |
| 类 | `class`、带初始值的实例字段、实例方法与 `self`、构造器 `_init`、`Type.new(args)`、`extends` 单继承、继承字段与方法、方法覆写与基类引用上的动态分派 |
| 枚举 | `enum Color { Red, Green, Blue }`，支持显式值、负值与别名值；`Color.Red` 访问；`==` / `!=` 比较 |
| 类型测试 | `is` / `is not` / `as`，目标类型支持类与枚举 |
| 模块 | `from a.b import name as alias`、相对导入 `from ..sibling.mod import x`、`from mod import *`（用户模块）、项目模式整图链接 |
| 内建 | 动态 `print(...)`（接受 `String` / `int` / `bool` / `null` 及其可空形式，多参数以空格分隔，无参数时输出空行）、`len`、`range(n)` / `range(a, b)`（物化为 `Array[int]`） |
| 字符串 | UTF-8 字面量（含 `\u` / `\U` 转义）、按 Unicode 标量的 `len` 与 `s[i]`、`+` 拼接、`starts_with` / `ends_with`、`in` 子串测试 |
| 浮点 | 十进制与科学记数法字面量，正确舍入（round-to-nearest-even）到 binary64；算术与比较 |
| 标准库 | `std.fs`：`read_text` / `write_text` / `read_bytes` / `write_bytes`；`std.env`：`args`；`std.text`：`utf8_bytes`；`std.num`：`float_bits`；`std.bytes`：`concat` / `fnv1a64` |

`jadeer-vm` 默认注入 Host Builtins（fs / stdout / stderr / proc / time / bc / str / num / bytes），自举编译器生成的 v2 镜像依赖其中一部分；`--no-builtins` 可关闭注入，但此时引用 builtin 的镜像会加载失败。

## 已知限制

- **自举前端仍是最小子集**：泛型（类与方法）、`interface` / `implements` / `trait` / `abstract`、`static` 成员、类内 `const` 成员、`async`、带默认值 / 可变参数 / `out` 参数、关键字实参与展开实参、`match` / `try` / `raise` / `with` / `await` 等语法尚未纳入或会被发射器拒绝。
- **类相关**：实例字段必须带初始值；派生类不能用 `_init` 覆写继承来的构造器（不支持 `super._init`）；派生类字段不能遮蔽继承字段；`is` / `as` 只支持类与枚举目标类型。
- **表达式与语句**：`for` 只遍历 `Array`；索引赋值只支持 `Array` 元素，且不支持对元素的复合赋值（请写成 `xs[i] = xs[i] + v`）；`range` 只支持 1–2 个参数；不支持闭包 / 自由变量捕获。
- **内建与标准库**：`print` 不接受 `float` 实参；`int()` / `float()` / `bool()` / `String()` 转换、`abs` / `min` / `max`、`assert` 能通过 Sema，但发射器尚不支持；标准模块仅上表所列函数，且只接受位置参数；不支持通配符导入标准模块。
- **编译器行为**：编译失败时退出码仍为 0，需检查 `JBC: wrote` 行；词法分析器按相对路径加载 Unicode 标量表，需在仓库根目录运行。
- **原生 VM**：目前主要在 Windows x64 上验证；其它平台（POSIX 分支）未经系统性测试。

## 许可

本仓库以 [MIT 许可证](LICENSE) 发布，Copyright (c) 2026 DeerLuuu。

## 文档

完整的语言指南、运行时架构、工具契约与开发文档将另行发布，不在本仓库范围内；本 README 中的命令与路径均对应本仓库当前内容。
