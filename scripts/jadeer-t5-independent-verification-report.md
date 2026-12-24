# t5 独立验证报告 —— `jadeer new/init` 项目创建命令 + Unicode 自包含三件套发行

> 角色：verifier（t5 独立验证工程师），不是 t3/t4 实现者。
> 日期：2026-12-23（最终完整运行 12:27–12:37 +08:00）。
> 依据：`docs/JADEER_PROJECT_COMMANDS_CONTRACT.md` v1.0（冻结）、`docs/JADEER_UNICODE_RESOURCE_ADR.md` v1.0（冻结）、t5 任务书。
> **结论：PASS** —— 独立脚本 `passed=285 failed=0 skipped=1 result=PASS`（exit 0）；唯一 SKIP 是契约规定只能代码审查的 **F-05**。无阻塞 finding；未发现产品缺陷。

---

## 0. 结论摘要

| 验收标准 | 结果 | 关键证据 |
|---|---|---|
| 新用户最小目录（仅 `jadeer.exe` + `jadeer-vm.exe` + `stage1.jbc`，无 `compiler/src`、无 `unicode_scalars.txt`、`JADEER_*` 清空，任意 cwd）能 `new` 项目并 `run`，输出正确；`init` 与全部路径/错误矩阵符合 t1 | **PASS** | H-01..H-12、N-01..N-11、I-01..I-10（含 I-extra）、F-01..F-04/F-06 全 PASS；N-01/I-01 `run` stdout = `Hello, Jadeer!\n`（15B）、`check` stdout = `jadeer: check ok: main.jde\n`、exit 0、stderr 空、项目目录只有 90B `main.jde`；iso 目录全程恰为 3 个文件 |
| Unicode 自包含/回退按 t2 ADR 验证；旧 seed/旧镜像/旧 fixtures/CLI/诊断 JSON/ctest/bootstrap-safe 无回归；新 stage 可自编译且 validate 0 | **PASS** | U-01..U-18 全 PASS（U-11 已实际执行，旧 VM = `build\Release\jadeer-vm.exe`）；ctest **24/24**；旧 CLI 脚本 **ALL 847**；诊断 JSON **25/25**；旧 fixture parity 17 个；stage1 = stage2 = stage3 = `52d22269…ed1d9`（1,235,294 B），两次 validate exit 0；旧三件套 + 外部表自编译同哈希 |
| 产出 PASS/FAIL 独立报告、原始日志、复现脚本、候选 SHA；不得修改生产源码 | **PASS** | 本报告、`scripts/test-jadeer-t5-independent.ps1`、`scripts/jadeer-t5-evidence/`（原始日志/results.tsv/候选哈希）；t5 仅新增 `scripts/` 下的文件，`git diff --name-only HEAD` 仍只有 t3/t4 的 5 个实现文件 |

**运行汇总（最终完整运行）**

```text
test-jadeer-t5-independent: passed=285 failed=0 skipped=1 result=PASS
[SKIP] F-05 code-review-only row (no non-deterministic race injection); static evidence recorded: ...
exit 0
```

- 结果明细：`scripts/jadeer-t5-evidence/results.tsv`（286 行 = 285 PASS + 1 SKIP；含 R-03/R-06/U-18 三个 roll-up 行）。
- 原始 transcript：`scripts/jadeer-t5-evidence/transcript.log`。
- 条件用例 **N-09 / I-10（subst 隔离根）、F-02 / F-03（icacls 拒写）、F-04（白盒回滚注入）全部实际执行并 PASS，无 SKIP**；U-11 也实际执行（旧 VM 可得）。唯一 SKIP = F-05（契约标注“条件（代码审查）”，不做非确定性竞态注入）。

---

## 1. 独立性 / 方法

1. **不采信实现者脚本**：t5 新写 `scripts/test-jadeer-t5-independent.ps1`（约 1,680 行，纯 PowerShell 5.1 标准库，纯 ASCII/LF），所有期望文本、退出码、模板/帮助 SHA-256 均直接取自冻结契约与 ADR；没有复用 t3/t4 脚本的断言函数。
2. **全新独立构建**：在仓库外的临时目录 `…\jadeer-t5-867dfaf6\build` 用 CMake（Ninja, Release, MSVC 14.44.35207 x64）从当前工作树重新 configure + build 全部目标（76 步，exit 0）。不修改 `runtime-native/out/**` 或 `build/**`。
3. **最小发行目录**：把 fresh build 的 `jadeer.exe`、`jadeer-vm.exe` 和仓库候选 `build\selfhost\stage1.jbc` 复制到 `…\jadeer-t5-867dfaf6\iso`，**目录中恰有这 3 个文件**（运行前后 snapshot 相同并作了 ISO-clean 断言）。iso 及其祖先**没有** `compiler/src`、`unicode_scalars.txt`、`build/selfhost/stage1.jbc`。每个子进程均由验证脚本显式删除全部 `JADEER_*` 环境变量（少数用例有意设置）。
4. **字节级断言**：所有子进程 stdout/stderr 通过 `ProcessStartInfo` 重定向的 **BaseStream** 读取为原始字节（不经过控制台代码页）；成功块、帮助、用法错误/错误行按 UTF-8 字节精确比较；文件系统用递归 snapshot（相对路径 + 类型 + 大小 + SHA-256）前后比较。
5. **隔离**：缺工具链/solo 用例放在独立临时根（os.getenv TEMP 下的 `jadeer-t5-isolation-*`），避免工作根作为祖先被 `resolve_vm()` 的 `build\Release\jadeer-vm.exe`/`build\jadeer-vm.exe` 祖先搜索命中；这是一次 harness 修正，不是产品缺陷。
6. **旧基线**：使用仓库 `build\Release\` 下 **t3/t4 改动前**的二进制（10:49 构建）作对比：旧 `jadeer.exe`（67,072 B，无 new/init，帮助无 `jadeer new <path>`）、旧 `jadeer-vm.exe`（162,304 B，无 Unicode 回退）、旧 `jadeer-jbc.exe`。
7. **t5 未改生产源码**：本次仅新增 `scripts/test-jadeer-t5-independent.ps1`、本报告、`scripts/jadeer-t5-evidence/**`。`git diff --name-only HEAD` 仍为 t3/t4 的 5 个文件（`runtime-native/tools/jadeer.c`、`runtime-native/src/host_builtins.c`、`runtime-native/CMakeLists.txt`、`runtime-native/tests/test_host_builtins.c`、`runtime-native/tests/test_jadeer_cli_integration.c`）。

### 1.1 环境

| 项 | 值 |
|---|---|
| 主机 / OS | Windows 11 x64，NT 10.0.26300.0（中文 zh-CN） |
| shell | Windows PowerShell 5.1.26100.10248（Desktop）；无 pwsh 7 |
| 编译器/构建 | VS 2022 Community 17.14.36511.14，MSVC cl.exe 14.44.35207 x64；CMake 3.31.6-msvc6；Ninja；Release |
| Python | 3.11.9（仅用于 `tests/diagnostics_json/run_tests.py`） |
| git | HEAD `52c8dc19472c11b34d3e1fdf090276a6a4e8a2b4`；5 个 tracked 文件已修改（t3+t4，未提交），其余为 t1/t2/t3/t4 未跟踪产物，t5 之前 `git-status-initial.txt` 与之后 `git-status-final.txt` 一致（除 t5 新增的 scripts 文件） |

---

## 2. 候选 SHA-256 / 大小（本次 fresh build；完整表见 `scripts/jadeer-t5-evidence/candidate-hashes.txt`）

| 文件 | 大小 (B) | SHA-256 |
|---|---:|---|
| **jadeer.exe**（fresh Release） | 74,752 | `3957801e4b4c1cc203d97aa3c211f5106e4ca449008f6b0f52fc1e0764d5c311` |
| **jadeer-vm.exe**（fresh Release） | 162,304 | `c20d95188039621310aeaddef24293ff3e5716fae6929997a096c829f277fcf9` |
| **stage1.jbc**（仓库 `build/selfhost/stage1.jbc`，未改动） | 1,235,294 | `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9` |
| jadeer-jbc.exe（fresh Release，验证用） | 162,816 | `48e854a5200f41f6826af882cd4664cbc4e3386f98a37f35ccd959449a6334d7` |
| test_jadeer_cli.exe | 111,104 | `e58cd8e111ad70ab9f326b8dfca994715e82c11f0aeded6f873ecd468a0a843c` |
| test_jadeer_cli_integration.exe | 66,560 | `6dbf0050f6083840f32f860de9b9618ed3ebfe4d58fa4966b57d8befe8e35414` |
| test_host_builtins.exe | 402,944 | `833736e95f29823c659f39f0360c36ec89410a3c7fc9ddafd63bd55b46e5843d` |
| test_jadeer_project_commands.exe | 84,480 | `d0748c7b0cc001f0a33bdcd7ba30476e74baf1149edf8e2fe67c09ddcc83f8da` |

旧基线（对比用，仓库 `build\Release`，t3/t4 前）：`jadeer.exe` 67,072 B `934503df…563b`；`jadeer-vm.exe` 162,304 B `61f97750…d706`；`jadeer-jbc.exe` 162,816 B `fdb9a9ea…a0f4`。

> 注：fresh 链接的 PE 文件 SHA 与嵌入的 PDB 路径相关；t8 最终重建后 jadeer.exe/jadeer-vm.exe 的 SHA 可能不同（大小应一致）。本报告的哈希属于本次构建。`stage1.jbc` 未重建，SHA 与冻结值一致。

冻结值复核：模板 90 B `b86d0ea4…bc2d`；`unicode_scalars.txt` 4,382,592 B `e0a7693f…6847e`；new 帮助 532 B `0ac29aae…f616`；init 帮助 493 B `255f4ddf…8013`；`jadeer --version` = `jadeer 1.0.0\n`；`jadeer-vm --version` = `jadeer-vm 0.2.0\n`；`jadeer-jbc --version` = `jadeer-jbc 0.2.0\n`（后两者与旧二进制输出逐字节相同）。

### 2.1 构建（R-04）

- configure + build 命令见 `scripts/jadeer-t5-evidence/environment.txt`；日志 `scripts/jadeer-t5-evidence/fresh-build.log`（88,824 B，76 步，exit 0）。
- 新增/修改的 C 源 **没有警告**：`jadeer.c`、`host_builtins.c`、`test_jadeer_project_commands.c` 均 0 warning。
- 全日志只有 7 条 **C4702 不可达代码**，位于既有测试文件（`test_vm.c:2703`、`test_exceptions.c:2812`、`test_tasks.c:1693`、`test_platform.c:1776`、`test_suspend.c:3542`、`test_vm_language.c:4173`、`test_host_builtins.c:5305`）；`test_host_builtins.c:5305` 在既有 `main()` 中，不在 t4 新增 hunk（`@@ -791,0 +792,251 @@`、`@@ -5076,0 +5328 @@`）内，属既有告警。
- `jadeer` target 仍不链接 `jadeer_rt`（CMakeLists 未添加链接）；未引入第三方库。

---

## 3. 验收矩阵结果（按契约行）

计数 = 该行前缀下的独立断言条数（PASS/FAIL/SKIP）。完整逐条明细见 `results.tsv`。

### 3.1 H —— 帮助/版本/用法（全部 PASS）

| 行 | P/F/S | 验证内容 / 证据 |
|---|:--:|---|
| H-01 | 5/0/0 | `--help`、`-h`：exit 0、stderr 空、含 12 项必需行（new/init 用法+描述、`'jadeer new --help'`/`'jadeer init --help'`、build/check/run、`--version`、`Exit codes:`）；无文件产生。top help 还含 `provided by jadeer-vm` / `no compiler source tree is`（t4 文案）→ `top-help.txt` |
| H-02 | 2/0/0 | `--version`、`--version extra tokens` → 精确 `jadeer 1.0.0\n`，stderr 空 |
| H-03 | 8/0/0 | 6 个 new 帮助变体（含 help 在路径前后、`--help --bogus`、`--bogus --help`）→ 逐字节等于冻结 532B 帮助；`some-new-dir` 未创建 |
| H-04 | 6/0/0 | 5 个 init 帮助变体 → 逐字节等于冻结 493B 帮助；无副作用 |
| H-05 | 2/0/0 | `new` 无参数 → exit 2，stdout 空，精确 `U("missing project path")`；无文件系统改动 |
| H-06 | 3/0/0 | `new ""`、`init ""` → exit 2，精确 `U("project path must not be empty")` |
| H-07 | 5/0/0 | `new a b`、`init a b` → 精确 `U("unexpected argument 'b': only one project path may be given")`；a 不存在/仍为空的快照不变 |
| H-08 | 36/0/0 | 18 个未知选项/命令（`--version`,`--name x`,`--template x`,`--force`,`--no-git`,`--quiet`,`--json`,`--sema-root x`,`-o x`,`-x`,`-`,`init --force`,`init --bogus`,`new existing-dir --bogus`,`new some-new-dir --bogus`,`--help=1`,`-hX`,`init --version`）→ exit 2、stdout 空、精确 `U("unknown option '<token>'")`、每个 cwd 快照不变 |
| H-09 | 4/0/0 | `new -- x`、`init -- x`、`new a -- b` → 精确 `U("'--' is only supported by 'jadeer run'")`；无改动 |
| H-10 | 7/0/0 | 无参数 → `missing subcommand (expected build, run, check, new or init)`；`frobnicate`/`--bogus`/`NEW`/`newx`/`test` → `unknown subcommand (expected build, run, check, new or init)`；exit 2；无改动 |
| H-11 | 3/0/0 | `build --help`、`check -h`、`run --help` 与旧 `jadeer.exe` 基线 stdout **逐字节相同**（exit 0、stderr 空） |
| H-12 | 5/0/0 | `new -myproj` → `U("unknown option '-myproj'")`、不创建；`new .\-myproj` → exit 0、stdout `C(".\-myproj")`、`-myproj\main.jde` = 模板、仅此条目 |

### 3.2 N —— `jadeer new`（全部 PASS）

| 行 | P/F/S | 验证内容 / 证据 |
|---|:--:|---|
| N-01 | 7/0/0 | 空 cwd `new proj`：exit 0、stdout 精确 `C("proj")`、stderr 空、cwd 仅新增 `proj`、`proj` 仅 `main.jde`（90B、SHA `b86d0ea4…bc2d`）；`run main.jde` → `Hello, Jadeer!\n`(15B, exit 0, stderr 空)；`check main.jde` → `jadeer: check ok: main.jde\n`(27B)；前后 snapshot 无 `.jbc`/临时文件 |
| N-02 | 5/0/0 | 绝对嵌套路径 `…\我的 项目 (v2)\子 目录`（父级缺失）：exit 0、stdout `C("<abs>")` 原样回显、目标仅 `main.jde`、所有父目录创建；在 Unicode 目录 `run` → `Hello, Jadeer!\n` |
| N-03 | 10/0/0 | `new a\b\c` 与 `new a/b/c`：stdout 分别 `C("a\b\c")`/`C("a/b/c")`；a/b/c 各级内容正确（各仅下一级，最后仅 `main.jde`） |
| N-04 | 4/0/0 | 空 cwd `new .` → `C(".")`、仅 `main.jde`、`run` 成功 |
| N-05 | 4/0/0 | 预建空目录 `empty`：exit 0、`C("empty")`、仅新增 `main.jde`、CreationTimeUtc 不变（目录未被删/重建）、模板 |
| N-06 | 8/0/0 | 4 个子例（普通文件/隐藏文件/仅空子目录/含模板的既有项目）：exit 3、stdout 空、精确 `E("project directory is not empty: <name>")`、各目录 snapshot 逐字节不变 |
| N-07 | 2/0/0 | 目标为普通文件 `afile`（KEEP）：exit 3、精确 `E("project path exists and is not a directory: afile")`、未改任何内容 |
| N-08 | 4/0/0 | 祖先为文件 `blocker`：`new blocker\child`、`new blocker\a\b` → exit 3、stdout 空、单行 `jadeer: error: cannot create project directory: …`、cwd 仅 `blocker` 且内容不变 |
| N-09 | 3/0/0 | `subst <letter>: <scratch>\rootmount` 隔离根：`new X:\` → exit 3、精确 `E("refusing to initialize a filesystem root: X:\")`；`new X:/` 同样被拒；隔离根无 `main.jde`、snapshot 不变；映射已删除 |
| N-10 | 3/0/0 | `new proj\` → `C("proj\")`、`proj\main.jde` = 模板、仅该条目 |
| N-11 | 4/0/0 | cwd=`parent\here` 执行 `new ..\sibling` → `C("..\sibling")`、`parent\sibling\main.jde` 存在且仅此；`parent\here` snapshot 不变 |

### 3.3 I —— `jadeer init`（全部 PASS）

| 行 | P/F/S | 验证内容 / 证据 |
|---|:--:|---|
| I-01 | 5/0/0 | 空 cwd `init` → `I(".")`、仅 `main.jde` = 模板；`run` → `Hello, Jadeer!\n`；无 `.jbc`/临时文件 |
| I-02 | 4/0/0 | 已有空目录 `init empty` → `I("empty")`；`init empty\` → `I("empty\")`（原文回显）；模板存在，仅新增 main.jde |
| I-03 | 2/0/0 | `busy` 目录含 notes.txt/.keep/sub/deep.txt/.git/config/.gitignore/README.md：exit 0、`I("busy")`；snapshot 证明**唯一变化是新增 main.jde**（既有条目字节不变、`.git` 未动） |
| I-04 | 3/0/0 | 绝对 Unicode/空格路径 `…\项目 空间\已有 文件`（含既有文件）：exit 0、`I("<abs>")`；仅新增 main.jde；在此目录 `run` → `Hello, Jadeer!\n` |
| I-05 | 3/0/0 | `init missing` → 精确 `E("project directory not found: missing")`；`init no\such\dir` → 精确 `E("project directory not found: no\such\dir")`；exit 3；**没有创建任何目录**（snapshot 不变） |
| I-06 | 2/0/0 | 文件目标 → 精确 `E("project path is not a directory: target")`；未改内容 |
| I-07 | 9/0/0 | 首次 `init fresh` → `I("fresh")`；再 `init fresh` → 单行 `A("fresh")`；cwd=fresh `init` → `A(".")`；`new made` 后 `init made` → `A("made")`；均 exit 0、stderr 空、snapshot 不变、模板仍在 |
| I-08 | 5/0/0 | 三子例 `edited`（`# custom\n`）、`crlf`（模板 LF→CRLF，94B）、`extra`（模板+LF，91B）：exit 3、stdout 空、精确 `E("main.jde already exists with different content: <dir>\main.jde")`；重复 crlf 仍同错；全部 snapshot 不变 |
| I-09 | 2/0/0 | `weird\main.jde` 是目录（含 x.txt）：exit 3、单行 `jadeer: error: cannot read main.jde: weird\main.jde…`；snapshot 不变 |
| I-10 | 2/0/0 | 同一 subst 隔离根：`init X:\` → exit 3、精确 `E("refusing to initialize a filesystem root: X:\")`；rootmount 不变、无 main.jde |
| I-extra | 4/0/0 | Windows 大小写折叠：既有 `MAIN.JDE`=模板 → `A("casesame")` no-op 且文件未被重命名；`Main.jde` 内容不同 → 精确冲突 `E("main.jde already exists with different content: casediff\main.jde")`、文件不变 |

### 3.4 F —— 失败/原子性/权限（全部 PASS，F-05 为契约允许的 code-review-only SKIP）

| 行 | P/F/S | 验证内容 / 证据 |
|---|:--:|---|
| F-01 | 10/0/0 | 9 条用法错误（`new`、`new ""`、`init ""`、`new a b`、`new --force`、`new -`、`init --bogus`、`new -- x`、`new -myproj`）→ exit 2、stdout 空、两行 usage 块；整批 cwd snapshot 为空不变 |
| F-02 | 3/0/0 | `icacls unwritable /deny <user>:(W)`（先验证探针文件创建失败=ACE 生效）：`new unwritable\child` → exit 3、stdout 空、单行 `jadeer: error: cannot create project directory: …`；`unwritable` 无新条目、无残留；finally 移除 ACE |
| F-03 | 3/0/0 | `ro` 目录（keep.txt，无 main.jde）deny (W)：`init ro` → exit 3、stdout 空、单行 `jadeer: error: …`；移除 ACE 后 `ro` 仅 `keep.txt`、字节不变、无 main.jde/半成品 |
| F-04 | 1/0/0 | fresh build 的 `test_jadeer_project_commands.exe` → exit 0，`test_jadeer_project_commands: ALL 40 assertions passed`（失败注入下的写失败/mkdir 失败回滚、既有空目录不被删、init 写失败无残留等；见 `f04-whitebox.log`） |
| F-05 | 0/0/1 | **SKIP（契约允许的代码审查项，无非确定性竞态注入）**。静态复核：`runtime-native/tools/jadeer.c:786` `CreateFileW(..., CREATE_NEW, ...)`、`:818` `open(path, O_WRONLY|O_CREAT|O_EXCL, 0666)`；new/init 写 main.jde 只调用 `plat_write_new_file`（`:2875`）；不存在“临时文件 + rename 覆盖既有 main.jde”的路径（该函数只在写失败时删除自己刚建的文件） |
| F-06 | 2/0/0 | 对 N-01 与 I-01 生成的 `main.jde` 逐字节断言：90B、模板 SHA、无 BOM（首字节非 EF）、无 0x0D、无 TAB、第 4 行恰 4 空格 + `print("Hello, Jadeer!")`、无行尾空格、末尾恰一个 LF |

另有 H-05..H-10 每次调用各自的 snapshot 断言，共同覆盖“用法错误不触碰文件系统”。

### 3.5 U —— Unicode 自包含 / 最小发行（ADR §7，全部 PASS）

| 行 | P/F/S | 验证内容 / 证据 |
|---|:--:|---|
| U-01 | 2/0/0 | cwd=iso：`check <abs>\uni.jde`（含 `\u4F60`）→ exit 0、stdout 精确 `jadeer: check ok: <abs>\uni.jde\n`、stderr 空；`run` → `hi 你\n`（UTF-8）、exit 0、stderr 空 |
| U-02 | 4/0/0 | cwd=无关目录 `elsewhere`：check/run 同上；`build … -o uni-build.jbc` → exit 0、stdout `jadeer: built <out>\n`、stderr 空；新 VM 运行产物 → `hi 你\n` |
| U-03 | 4/0/0 | iso (`new demo` → `C("demo")`；cwd=demo `run main.jde` → `Hello, Jadeer!\n`)；`init existing` → `I("existing")` 后 run 同样成功 |
| U-04 | 2/0/0 | 多模块项目 `app/main.jde` + `lib/util.jde`（含 `\u4F60`），`--sema-root <root>`：cwd=iso `run` → `hi 你\n`、exit 0、stderr 空；cwd=elsewhere `check` → exit 0、check-ok 行 |
| U-05 | 4/0/0 | 直接 `jadeer-vm.exe stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- <abs>\uni.jde --emit-jbc <out> --diagnostics-json <d>`，cwd=iso（相对 stage1.jbc）：exit 0、stderr 空、stdout 含 `JBC: wrote`、jbc 非空、diag JSON 可解析且 `schemaVersion=1, ok=true`；运行 jbc → `hi 你\n`。另一子例 cwd=elsewhere + 绝对 stage1/源/输出路径：同样 exit 0 并运行正确 |
| U-06 | 4/0/0 | 真实文件优先：cwd 中放真实完整 `unicode_scalars.txt` → 编译 exit 0、运行 `hi 你\n`；放 1 字节 `X` 文件 → 编译 exit 0、运行输出 **`hi \n`**（证明用了真实文件，未用合成 4.38MB 表） |
| U-07 | 1/0/0 | 真实路径是**目录** `compiler\src\lexer\unicode_scalars.txt`：直接 VM 编译 exit ≠ 0、stderr 非空、无 `.jbc` 产出（未用合成表掩盖错误） |
| U-08 | 1/0/0 | 无转义程序 `read_text("compiler/src/lexer/unicode_scalars.txt")`：运行输出两行 `1112064`、`10771696169951171557`（len + FNV-1a64），exit 0、stderr 空 → 回退内容与真实表逐字节等价的运行时校验 |
| U-09 | 1/0/0 | `\u0041`→A、`\u4F60`→你、`\U0001F600`→😀、`len("\u0000")`→1、`\x41`→A（按 UTF-8 字节精确断言） |
| U-10 | 3/0/0 | 旧布局：cwd=repo root 的 check/run → 正常；`JADEER_SOURCE_ROOT=repo` 从 elsewhere run → `hi 你\n`。此外旧脚本 847 通过、t3 脚本 PASS、t4 脚本 PASS、ctest 24/24（见下） |
| U-11 | 2/0/0 | **实际执行**（旧 VM = `build\Release\jadeer-vm.exe`，pre-t4，SHA `61f97750…d706`）：新 jadeer + 旧 VM + 无源码根 → exit 3、stdout 空、stderr 首行 `jadeer: error: compiler failed (jadeer-vm exit 1)` + hint 行、**未写 diagnostics JSON**；加有效 `JADEER_SOURCE_ROOT=repo` → exit 0、精确 check-ok 行、stderr 空 |
| U-12 | 3/0/0 | 无效 `JADEER_SOURCE_ROOT` + `--diagnostics-json` → exit 3、stdout 空、stderr 含 `jadeer: error:` 与 `JADEER_SOURCE_ROOT`、无 diagnostics 文件；缺 stage1 的隔离 jadeer.exe → exit 3、stderr 含 `stage1`；缺 jadeer-vm 的隔离 jadeer.exe → exit 3、stderr 含 `jadeer-vm`（两者 stdout 空） |
| U-13 | 1/0/0 | fresh build 的 `test_jadeer_cli_integration.exe` → exit 0，`all 242 checks passed`（含 J2：无源码根时 fake VM 记录的编译 cwd = 调用方 cwd；env/祖先根用例保持）；`test_host_builtins` 的 C 级资源测试在本轮 ctest 24/24 中通过 |
| U-14 | 17/0/0 | `jadeer-jbc validate stage1.jbc` → exit 0、精确 `valid <path>\n`，与旧 jbc 工具输出逐字节相同；`jadeer-jbc --version`、`jadeer-vm --version` 与旧二进制一致且为 `0.2.0`；3 个旧 fixture（sample/jbc_smoke/jbc_while）：旧 jadeer 与新 jadeer 的 `.jbc` **逐字节相同**、fresh jbc validate 通过、旧 `.jbc` 在新/旧 VM 上运行结果一致（jbc_smoke → `add ok`，jbc_while → `while ok`） |
| U-15 | 5/0/0 | `git status`/`git diff` 对 `compiler/src`、`runtime/crates`、`runtime-native/include`、`bc_format.c`、`vm.c`、`platform.c`、`jbc_tool.c`、`vm_runner.c`、`test_jadeer_cli.c` 均为空；`unicode_scalars.txt` SHA = 冻结值；stage1 = 1,235,294B / `52d22269…ed1d9`；`host_builtins.c` diff 未删除任何 builtin 表/ID 行（只删了旧 `return j_fs_read_string(...)` 一行并新增回退） |
| U-16 | 5/0/0 | iso jadeer（cwd=仓库外 `selfcompile` 目录，无源码根）`build <repo>\compiler\src\main.jde --sema-root <repo>\compiler\src -o stage2.jbc` → exit 0、精确 built 行、stderr 空；`JADEER_STAGE1=stage2.jbc` 同样构建 stage3 → exit 0；**stage1 == stage2 == stage3 = `52d22269…ed1d9`，1,235,294 B**；fresh `jadeer-jbc validate` 对 stage2、stage3 均 exit 0 `valid …`。耗时：stage2 **69,274 ms**，stage3 **69,368.2 ms**（参考基线 73,222 ms 同量级） |
| U-17 | 4/0/0 | 大小：`jadeer-vm.exe` 162,304（相对 162,304 基线 **+0 B** ≤32 KiB）；`jadeer.exe` 74,752（相对 t3 前 67,072 **+7,680 B** ≤8 KiB，含 t3 新代码）；`jadeer-jbc.exe` 162,816；stage1 1,235,294。生成器纯耗时（t5 独立按 ADR §5.1.2 写的 C 微基准，50 次纯生成循环）：**avg 2.450 ms/次**，输出 4,382,592 B，SHA `e0a7693f…6847e` 与冻结表一致。`check uni.jde` 5 次中位数（外部墙钟，含进程启动）见下节两轮均满足 `iso ≤ legacy + 20 ms` |
| U-18 | 2/0/0 | top-level help 的 Toolchain discovery 明确写 `The compiler's Unicode scalar resource is provided by jadeer-vm` 与 `no compiler source tree is required`（`top-help.txt`）；t1 的 new/init 帮助逐字节未变（532B/493B + SHA）。**文档同步（README/旧契约/docs-site）属 t8，尚未做，不计入 t5** |

### 3.6 R —— 回归 / 环境 / 旧兼容（全部 PASS）

| 行 | P/F/S | 验证内容 / 证据 |
|---|:--:|---|
| R-01 | 1/0/0 | `scripts\test-jadeer-cli.ps1 -Jadeer <iso jadeer> -WorkRoot …`，quiet TEMP：exit 0，**`ALL 847 assertions passed`**（不变；脚本文件相对 HEAD 无改动）。见 `r01-old-cli-script.log` |
| R-02 | 1/0/0 | fresh build dir 的 ctest：**24/24 passed, 0 failed**（12.70 s），含 `test_jadeer_cli`（白盒，从修改后的 jadeer.c 重新编译）、`test_jadeer_cli_integration`（242 checks）、`test_jadeer_project_commands`（40 assertions）、全部 VM/runtime 目标。`r02-ctest.log` |
| R-03 | 1/0/0 | roll-up（H-11 旧帮助逐字节相同 + H-02 版本 + N-01 单文件 hello check/run + U-04 `--sema-root` 项目模式）→ PASS |
| R-04 | report-level PASS | 见 §2.1：fresh configure/build exit 0；新/改 C 源无警告；仅 7 条既有测试 C4702；无新链接库/第三方依赖 |
| R-05 | 4/0/0 | 仅含一个 `jadeer.exe` 的隔离目录 + 故意设置无效 `JADEER_STAGE1/JADEER_VM/JADEER_SOURCE_ROOT`：`new <scratch>\proj` 与 `init <existing empty dir>` 均 exit 0、stdout 逐字节正确、模板 90B；solo 目录仍只有 jadeer.exe（无缓存/临时文件） |
| R-06 | 1/0/0 | roll-up（N-01 默认发现 `run`/`check` + 模板 hash）→ PASS |
| R-07 | 2/0/0 | tracked 修改仅 5 个实现文件（见 §1）；`test_jadeer_cli_integration.c` 的 numstat 为 `55 0`（仅新增、0 删除，未弱化既有断言）；`test_jadeer_cli.c` 无 diff；`jadeer.c` numstat `569 17`。无 `compiler/src`、`runtime/crates`、docs 改动（t5 自身只增 `scripts/` 文件） |

**额外回归/佐证（t5 独立执行）**

| 项 | 结果 |
|---|---|
| 旧三件套 + 真实外部表（旧 jadeer + 旧 VM + stage1，repo 布局） | `run uni.jde` → `hi 你\n`、`run hello.jde` → `Hello, Jadeer!\n`，均 exit 0、stderr 空；旧 jadeer 帮助确认无 `jadeer new <path>`（确为 pre-t3 基线） |
| 旧三件套自编译（旧 jadeer + 旧 VM + 外部 `unicode_scalars.txt`） | exit 0；`stage2-legacy.jbc` = `52d22269…ed1d9` / 1,235,294 B（= stage1），耗时 69,208.7 ms |
| t3 实现者脚本（iso 候选） | exit 0，`passed=687 failed=0 skipped=2`，RESULT PASS。两个 SKIP：F-05（恒为 code-review-only）与 F-04（脚本只在候选 exe **同目录**找 `test_jadeer_project_commands.exe`，iso 必须保持 3 文件故不在；t5 已从 fresh build 直接运行该 exe → F-04 PASS）。候选与测试 exe 同目录时该脚本即报 690/0/1（实现者报告值） |
| t4 实现者脚本（iso 候选 + 旧 VM） | exit 0，`passed=140 failed=0 skipped=2`，RESULT PASS。2 个 SKIP 仅因它期望 `test_host_builtins.exe` / `test_jadeer_cli_integration.exe` 位于候选 exe 旁（iso 只有 3 文件）；t5 已从 fresh build 直接运行这两者（ctest 24/24 中 host builtins 通过；integration 242 checks 通过） |
| 诊断 JSON 回归 | `python tests\diagnostics_json\run_tests.py --mode vm --vm <fresh jadeer-vm> --stage1 <stage1>` → exit 0，**25/25 tests passed**（`diagnostics-json-suite.log`） |
| 旧 fixture parity | 抽样 17 个 `compiler\fixtures\*.jde`：旧 jadeer 与 iso 候选 jadeer 的 `check` **exit/stdout/stderr 逐字节相同**（含负例） |
| t5 harness 自检 | 期望文本（模板/两段帮助）与契约 SHA 比对通过（SELF-0）；iso 运行前后 snapshot 相同（ISO-clean） |

---

## 4. 关键实测数字

### 4.1 最小三件套真实 `new → run`

```text
cwd = iso（只有 jadeer.exe, jadeer-vm.exe, stage1.jbc）；JADEER_* 全部清空
> jadeer new proj
exit 0, stderr 0B, stdout (逐字节):
jadeer: created project: proj

Next steps:
  cd "proj"
  jadeer run main.jde
> cd proj; jadeer run main.jde
exit 0, stderr 0B, stdout 15B: "Hello, Jadeer!\n"
> jadeer check main.jde
exit 0, stderr 0B, stdout 27B: "jadeer: check ok: main.jde\n"
main.jde: 90B, SHA-256 b86d0ea4b5f0c9ccb85512b9b19e536584b8a7ae374f46941399f51f0f16bc2d
proj 目录只有 main.jde；iso 仍只有 3 个文件
```

`init existing` → `jadeer: initialized project: existing\n\nNext steps:\n  cd "existing"\n  jadeer run main.jde\n`，run 同样输出 `Hello, Jadeer!\n`。重复 `init` → 单行 `jadeer: project already initialized: <D>\n`。

### 4.2 回退/真实文件优先（U-06/U-07/U-08）

- `uni.jde`（`print("hi \u4F60")`）：iso/任意 cwd 的 `check`/`run`/`build` 与直接 VM 均成功；直接 VM 从 iso cwd 与无关 cwd 都成功。
- cwd 中真实表为 1 字节 `X`：编译 exit 0，运行输出 `hi \n`（而非 `hi 你\n`）→ 真实文件优先。完整真实表：输出 `hi 你\n`。真实路径为目录：编译非零退出、stderr 非空、无 `.jbc`。
- 运行时 `read_text` 虚拟资源：len = `1112064`，FNV-1a64 = `10771696169951171557`。

### 4.3 自编译固定点（U-16）

| 阶段 | 大小 (B) | SHA-256 | 耗时 (ms) |
|---|---:|---|---:|
| stage1（候选） | 1,235,294 | `52d22269189ed492eb3971635353ed4a2598ebd9a71f10fe1e682661f52ed1d9` | — |
| stage2（iso jadeer，无源码根，cwd 在仓库外） | 1,235,294 | 同上 | 69,274 |
| stage3（`JADEER_STAGE1=stage2.jbc`，回退路径） | 1,235,294 | 同上 | 69,368.2 |
| stage2-legacy（旧三件套 + 外部表） | 1,235,294 | 同上 | 69,208.7 |

`jadeer-jbc validate stage2.jbc` 与 `validate stage3.jbc` 均 exit 0、输出 `valid <path>`。

### 4.4 性能（U-17，外部墙钟；5 次/组）

| 轮次 | iso 回退（无源码根）ms | 中位数 | legacy 真实文件 ms | 中位数 | 预算 |
|---|---|---|---|---|---:|
| 1 | 72.6, 63.2, 75.4, 79.3, 86.5 | **75.4** | 60.2, 77.4, 65.1, 94.3, 100.7 | **77.4** | 75.4 ≤ 97.4 ✔ |
| 2 | 95.7, 59.7, 92.9, 76.1, 67.5 | **76.1** | 98.3, 94.3, 65.7, 62.4, 78.4 | **78.4** | 76.1 ≤ 98.4 ✔ |

- 生成器纯耗时（t5 独立 C 微基准，`scripts/jadeer-t5-evidence/microbench/gen_bench.c`，按 ADR §5.1.2 从规范文本重写，非 t4 代码/原型）：50 次纯生成循环 **avg 2.450 ms**；输出 4,382,592 B，SHA-256 `e0a7693f…6847e`（与冻结真实表一致）。
- 时间含进程启动 + VM 加载 + 编译；测试机有负载波动（同一组内 59–101 ms），但两轮预算均满足。t4 的 C 级回退（含校验/GC 复制）7.823 ms 数字未被 t5 单独复测，t5 以独立微基准 + U-08 内容等价 + 用户可见延迟预算覆盖该项。

---

## 5. Findings / 差异 / 限制

**产品缺陷 finding：无。** 所有“必测”行 PASS；条件行中除契约明确允许 code-review-only 的 F-05 外全部实际执行并 PASS。

验证过程中出现并已澄清的非产品问题（记录以免误读）：

1. **旧 CLI 脚本断言数 847 vs 846**：若给 `test-jadeer-cli.ps1` 传 `-Stage1 …`，其文档化的 B-09 子检查会 SKIP，断言数变 846（仍 `ALL 846 assertions passed`、exit 0）。按契约 §10.2 只传 `-Jadeer <candidate>`（默认发现候选同目录的 jadeer-vm.exe / stage1）时 B-09 执行，**ALL 847 assertions passed**。属脚本既有的覆盖开关行为，非回归。
2. **t3 脚本 F-04 SKIP / t4 脚本 U-13 SKIP**：两个实现者脚本在候选 exe 同目录找测试 exe；最小 iso 目录必须恰为 3 文件，故在 iso 候选下这些子项按设计 SKIP（退出 0、failed=0、RESULT PASS）。t5 已从 fresh build 直接运行对应测试（F-04：40 assertions；U-13：integration 242 checks；host builtins 在 ctest 24/24 中），均通过。
3. **隔离目录祖先污染（harness 侧）**：工作根是 fresh build 目录的祖先，`resolve_vm()` 会沿祖先找到 `<work>\build\jadeer-vm.exe`；因此“缺 VM/缺 stage1/solo jadeer”用例改放到独立临时根（无 `build/`、无 `compiler/` 祖先）后正确复现错误/成功。产品发现逻辑按文档工作（还包含祖先 `build\Release`/`build` 查找）。

**限制（不影响 PASS 结论）**

- 仅 **Windows x64** 执行（POSIX 分支、Linux 未运行；无 Linux 主机）。
- **F-05** 仅代码审查（静态位置见 §3.4）；未做非确定性竞态注入。new/init 不启动子进程/不访问网络、`JADEER_*` 不生效，由 R-05（solo + bogus env 成功）与代码静态检查佐证；未用进程监视器单独抓取系统调用。
- **U-17 生成器纯耗时**由“按 ADR 重写的独立原型”测得（2.45 ms），不是直接隔离测量产品内 `static` 生成函数的耗时；产品路径验证为内容等价（U-08 FNV/len）与用户可见延迟预算（两轮满足）。
- 性能是墙钟测量，有噪声；两轮均满足预算。
- **U-18 文档部分（README / 旧契约 / 能力文档 / docs-site / 旧脚本注释）由 t8 同步**，t5 仅验证 `jadeer --help` 与 t1 帮助未变；报告不把未做的文档更新算作 t5 失败。
- 候选 PE 哈希与构建路径/PDB 相关；t8 最终重建后应记录新哈希（stage1/模板/表/帮助的哈希为内容冻结值，不随构建变）。
- 条件类“无法可靠构造”的极端路径（内存耗尽、无法取得 cwd、new 的目录枚举权限失败、长 token 截断）仍未被黑盒构造；与 t3 报告一致，属实现细节/OS 极端情形，契约未强制非破坏性构造。

---

## 6. 复现

```powershell
# 0) 环境：VS 2022 开发者环境（cmake/cl/ninja 在 VS 安装目录下）
# 1) 全新 out-of-tree Release 构建（示例路径可任取仓库外目录）
cmd /c "call `"<VS>\VC\Auxiliary\Build\vcvars64.bat`" && cmake -S S:\jadeer\runtime-native -B <work>\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl.exe && cmake --build <work>\build -- -v"
# 2) 最小三件套目录：只放 3 个文件
mkdir <work>\iso
copy <work>\build\jadeer.exe <work>\iso\jadeer.exe
copy <work>\build\jadeer-vm.exe <work>\iso\jadeer-vm.exe
copy S:\jadeer\build\selfhost\stage1.jbc <work>\iso\stage1.jbc
# 3) 完整独立验证（约 10 分钟；最后一行应 passed=285 failed=0 skipped=1 result=PASS，exit 0）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File S:\jadeer\scripts\test-jadeer-t5-independent.ps1 `
    -Iso <work>\iso -BuildDir <work>\build -WorkRoot <work>\full -Keep
# 快速模式（跳过旧脚本/ctest/自编译/性能/诊断JSON/fixture parity，仍覆盖 H/N/I/F/U 核心）：加 -Quick
# 4) 独立生成器微基准（见 scripts\jadeer-t5-evidence\microbench\gen_bench.c）
cmd /c "call `"<VS>\VC\Auxiliary\Build\vcvars64.bat`" && cd /d <work>\microbench && cl /nologo /O2 /W4 /Fe:gen_bench.exe gen_bench.c && gen_bench.exe gen.bin"
Get-FileHash -Algorithm SHA256 <work>\microbench\gen.bin   # e0a7693f…6847e
```

脚本参数：`-Iso`（必需，恰为三文件）`-BuildDir`（fresh build：jadeer-jbc、测试 exe、CTestTestfile）`-JbcTool/-OldVm/-OldJadeer/-OldJbcTool`（默认取 `<repo>\build\Release`）`-WorkRoot` `-Keep` `-Quick` `-SkipPerf` `-SkipDiagnostics`。脚本纯 ASCII、LF、无 BOM（PowerShell 5.1 可直接读）。运行输出 `passed/failed/skipped/result` 汇总行，退出码 0 当且仅当 failed==0；scratch 下写 `transcript.log`、`results.tsv` 及条目日志（本次 −Keep 保留在 `…\full2\jadeer-t5-verify-e4213aae`）。

---

## 7. 证据索引（`scripts/jadeer-t5-evidence/`）

| 文件 | 内容 |
|---|---|
| `results.tsv` | 最终运行 286 行：id / PASS\|FAIL\|SKIP / 断言描述（每行一个独立断言） |
| `transcript.log` | 最终完整运行的完整输出（环境、候选哈希、每项 PASS/SKIP、INFO 数字） |
| `candidate-hashes.txt` | 三件套 + fresh 工具/测试 exe + 旧基线 + 冻结值 SHA-256 |
| `environment.txt` | 环境、构建命令、脚本调用命令、警告分析 |
| `evidence-notes.txt` | 关键数字速查（汇总、F-05 静态位置、U-11 stderr、自编译哈希/耗时、性能、大小） |
| `fresh-build.log` | fresh Release configure+build 原始日志（76 步；只有 7 条既有 C4702） |
| `r01-old-cli-script.log` | 旧 CLI 回归脚本输出（`ALL 847 assertions passed`） |
| `r02-ctest.log` | ctest 24/24 原始输出 |
| `t3-project-commands-script.log` / `t4-unicode-resource-script.log` | 实现者脚本的佐证运行（iso 候选）输出 |
| `u16-selfcompile.txt` | stage1/2/3 SHA、大小、耗时 |
| `u17-perf.txt` | 两轮 `check uni.jde` iso vs legacy 计时与中位数 |
| `top-help.txt` | 候选 `jadeer --help` 原文（t4 Toolchain discovery 段） |
| `diagnostics-json-suite.log` | 诊断 JSON 回归 25/25 |
| `u13-integration.log` / `f04-whitebox.log` | integration 242 checks / project-commands 40 assertions |
| `git-status-initial.txt` / `git-status-final.txt` | 运行前后 git 工作树状态（t5 未改生产源码） |
| `microbench/gen_bench.c` / `microbench/microbench.log` | t5 独立 ADR 规格生成器微基准源码与输出（2.450 ms/次、SHA 与冻结表一致） |

脚本：`scripts/test-jadeer-t5-independent.ps1`。报告：本文件。

---

## 8. 签名结论

**t5 独立验证 PASS。**

- 最小三件套（仅 `jadeer.exe` + `jadeer-vm.exe` + `stage1.jbc`，无 `compiler/src`/Unicode 文件/`JADEER_*`，任意 cwd）下 `jadeer new` → `run` 输出 `Hello, Jadeer!\n`（exit 0、stderr 空），`init` 同样可用；t1 的 H/N/I/F 矩阵全部符合（唯一 SKIP 为契约允许 code-review-only 的 F-05）。
- Unicode 回退/真实文件优先/错误传播按 t2 ADR 成立；旧 seed（旧三件套 + 外部表）与旧 VM 配对、旧 `.jbc`、旧 fixtures、旧 CLI 脚本（847）、诊断 JSON（25/25）、ctest（24/24）无回归；新 stage 自编译到同一固定点（stage1=stage2=stage3=`52d22269…ed1d9`，1,235,294 B），validate exit 0。
- 本验证未修改任何生产源码；交付物（报告、原始日志、复现脚本、候选 SHA）均已落盘于 `scripts/`。
