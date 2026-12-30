# Jadeer Runtime

Jadeer 是一门面向本地软件的静态类型编程语言：`.jde` 源码编译为 `.jbc` 字节码，由 C11 编写的高性能 native VM 执行。

本仓库是 **Jadeer 公开运行时发布仓库**，只包含编译器、原生 VM、统一 CLI、自举固定点及其可复现测试。

## 仓库内容

```text
compiler/              Jadeer 自举编译器（Lexer / Parser / AST / Sema / HIR / 字节码 emitter / 诊断 / symbols 导出）
runtime-native/        C11 原生运行时、VM、CLI 与原生扩展 ABI
build/selfhost/        自举固定点 seeds：stage1/2/3.jbc、fixpoint.txt 与必要构建日志
scripts/               可复现构建与运行测试脚本
tests/                 运行时/诊断相关测试夹具（runtime-native/tests 下还有核心单测）
benchmark/             运行时基准
```

不属于本仓库的内容：

- 文档站：[DeerLuuu/jadeer-docs](https://github.com/DeerLuuu/jadeer-docs)
- VS Code 扩展 / LSP / snippets / syntax highlighting：[DeerLuuu/jadeer-lsp](https://github.com/DeerLuuu/jadeer-lsp)
- 示例与可选库不在本公开运行时仓库内

## 当前状态

- 自举固定点：`stage1.jbc == stage2.jbc == stage3.jbc`
  - 大小：`1,494,794 B`
  - SHA-256：`96029079b4a3a0203a33a0aff11e56aa5a76ba26fb190759bfd774fcb35efb46`
  - 验证：`jadeer-jbc validate` 通过，`fixpoint.txt` 记录 `fixed_point TRUE`
- 已包含的运行时能力（不限于）：
  - 自举编译器、HIR/字节码生成、结构化诊断 JSON
  - 自动 GC、闭包/Callable、泛型/抽象类型、异常、signal
  - native async/await 事件循环与 VM v3 性能改进
  - `std.fs`、`std.json`、`std.process`、`std.path`、`std.log`、`std.random`、`std.io` 等标准库
  - 统一 `jadeer` CLI：`new` / `init` / `build` / `run` / `check` / `symbols` / `deps`，以及 CLI 扩展机制
  - `jadeer symbols`：将单文件或项目导出为确定性 UTF-8 JSON 符号文档（`schemaVersion: 1`、`format: "jadeer-symbols"`）
  - 离线 vendored 包管理：`jadeer deps install/check/tree/list/why`，自动生成 `jadeer.lock.json` 与 `.jadeer/modules.json`，编译器按 module map 解析包命名空间

## 构建（Windows x64，Visual Studio 2022）

```powershell
cmake -S runtime-native -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target jadeer jadeer-vm jadeer-jbc
```

产物：

```text
build\Release\jadeer.exe      统一 CLI
build\Release\jadeer-vm.exe   native VM
build\Release\jadeer-jbc.exe  字节码工具
```

自举编译器固定点为仓库内已提交的 `build/selfhost/stage1.jbc`；修改 `compiler/src` 后需要按 `scripts/selfhost-bootstrap.ps1` 重新自举并重建 seeds。

## 快速开始

```powershell
.\build\Release\jadeer.exe new demo   # 生成 main.jde + jadeer.json
cd demo
..\build\Release\jadeer.exe run main.jde
```

更完整的语言与标准库文档请见 [jadeer-docs](https://deerluuu.github.io/jadeer-docs/)。

## 结构化符号导出

```powershell
.\build\Release\jadeer.exe symbols <entry.jde> [--sema-root <dir>] (-o <out.json> | --stdout)
```

示例（本仓库自带契约夹具）：

```powershell
.\build\Release\jadeer.exe symbols .\compiler\fixtures\json_symbol_export\main.jde `
  --sema-root .\compiler\fixtures\json_symbol_export `
  -o .\build\symbols.json
```

- 顶层 8 键：`schemaVersion / format / mode / entry / files / modules / symbols / edges`
- 12 种符号 kind；6 种边：`imports / extends / implements / uses / calls / references`
- 输出 UTF-8 无 BOM、确定性排序；`-o` 原子发布
- 退出码：`0` 成功，`2` 用法错误，`3` 环境/输入/输出错误，`4` 编译失败

## jadeer.json 项目配置

`jadeer new` / `init` 会生成完整默认 `jadeer.json`：`name` 取目标目录名，`description` 为 `""`，`semaRoot` 为 `"."`，`entry` 为 `"main.jde"`，`build.outDir` 为 `"build"`、`build.artifactName` 为 `"main.jbc"`，`run.maxSteps` 为 `"unlimited"`。当前支持字段：

- `$schema`、`name`、`description`：元数据 / 编辑器提示
- `semaRoot`：源码根（默认清单所在目录）
- `entry`：默认入口；`jadeer build` / `check` / `run` / `symbols` 省略入口参数时使用
- `build.outDir`、`build.artifactName`：`jadeer build` 未给 `-o` 时的默认输出目录与文件名（`outDir` 自动创建）
- `run.maxSteps`：`jadeer run` 未给 `--max-steps` 时的默认步数预算（`"unlimited"` 或非负整数）

显式入口参数、`-o`、`--max-steps` 优先于清单配置；显式入口加 `--sema-root` 仍绕过清单。字段类型/取值错误会以退出码 3 报 `invalid jadeer.json`，未知字段被忽略。完整字段、优先级与校验规则见 [jadeer-docs 项目结构](https://deerluuu.github.io/jadeer-docs/docs/project-structure/#项目清单-jadeerjson)。

## 离线包管理

Jadeer 提供离线、vendored-first 的源码包管理，不访问网络、不自动下载：

```text
project/
├── jadeer.json                 # dependencies: { "<name>": { "version": "..." } }
├── jadeer.lock.json            # 相对路径与内容 hash
├── .jadeer/modules.json        # 生成文件（不提交）
└── vendor/
    └── <name>/
        ├── jadeer.json         # 可选 name/version/sourceRoot/exports
        └── src/...
```

```powershell
jadeer deps install
jadeer deps check --locked
jadeer deps tree
jadeer deps list
jadeer deps why <package>
```

包内 `sourceRoot` 下所有 `.jde` 自动暴露到包命名空间，例如 `jadeer-collections` 的 `sourceRoot: "src"` 允许 `from jadeer_collections.graph import Graph`。已有库保持旧式 `from src.graph` 导入也可以直接使用：编译器会在包上下文自动重映射；包清单中的 `name`、`version`、`sourceRoot`、`exports` 均可按 vendor 目录与依赖声明推断。

完整说明见 [jadeer-docs 离线包管理](https://deerluuu.github.io/jadeer-docs/docs/package-management/)。

## 验证

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli-extension.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-project-commands.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\jadeer_symbols_json_smoke.ps1
```

其它运行时测试脚本见 [scripts/README.md](scripts/README.md)。

## 相关仓库

- 文档：<https://github.com/DeerLuuu/jadeer-docs>
- VS Code 扩展 / LSP：<https://github.com/DeerLuuu/jadeer-lsp>
- 在线文档：<https://deerluuu.github.io/jadeer-docs/>

## 许可

MIT License。

---

最后一次公开运行时同步：2026-12-29（JSON 符号导出 Phase 0 / 最新运行时）。
