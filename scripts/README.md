# Jadeer 自举第三阶段驱动脚本

`selfhost-bootstrap.ps1`（及 `.cmd` 包装）把“编译 `compiler/src/main.jde` → stage1 → stage2 → stage3
固定点比较”的步骤串起来。脚本只做驱动，不改源码；产物全部落在 `-OutDir`（默认 `build\selfhost\`）：

| 文件 | 说明 |
|---|---|
| `stage1.jbc` | 阶段 0（参考 CLI 解释执行 `compiler/src`，或 `-Stage0Jbc` 指定的镜像）产出的第一个自举编译器镜像 |
| `stage2.jbc` | `jadeer-vm` 运行 `stage1.jbc` 编译 `compiler/src/main.jde` 的产物 |
| `stage3.jbc` | `jadeer-vm` 运行 `stage2.jbc` 编译 `compiler/src/main.jde` 的产物 |
| `stage1.build.log` / `stage2.build.log` / `stage3.build.log` | 每一步编译器自身的 stdout/stderr |
| `fixpoint.txt` | stage2/stage3 的长度、SHA-256 与 `fixed_point` 结论 |

## 前置条件

- 参考 CLI：`runtime\target\debug\jadeer.exe`（`cargo build --manifest-path runtime/Cargo.toml -p jadeer-cli`），
  或 `-Jadeer <path>` 指定。
- 原生 VM：`runtime-native\out\build\x64-Debug\jadeer-vm.exe`（CMake 目标 `jadeer-vm`），
  或 `-Vm <path>` 指定。脚本会探测常见构建目录。
- 当前工作目录不重要：脚本会切到仓库根再执行。自 2026-12-23（Unicode C′）起，生成的镜像**不再必须**以仓库根为工作目录运行：`jadeer-vm.exe` 在真实 `compiler/src/lexer/unicode_scalars.txt` 不存在时会按算法合成 Unicode 标量表（真实文件优先）；仅 `std.fs.read_text` 有该回退。详见 `docs/JADEER_UNICODE_RESOURCE_ADR.md`。

## 用法（仓库根，PowerShell）

```powershell
# 完整流水线：stage1 -> stage2 -> stage3，并比较 stage2/stage3 是否逐字节相同（默认）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\selfhost-bootstrap.ps1

# 只产出 stage1.jbc（参考解释器步骤很慢；不运行 VM）
.\scripts\selfhost-bootstrap.ps1 -StopAfter Stage1

# 复用已有的 stage1.jbc，继续 stage2 -> stage3 -> 比较
.\scripts\selfhost-bootstrap.ps1 -Stage1Jbc build\selfhost\stage1.jbc

# 只产出到 stage2
.\scripts\selfhost-bootstrap.ps1 -Stage1Jbc build\selfhost\stage1.jbc -StopAfter Stage2

# 只比较已有 stage2.jbc / stage3.jbc（不运行任何编译器）
.\scripts\selfhost-bootstrap.ps1 -StopAfter Compare

# 已有预构建的阶段 0 编译器镜像（.jbc）：用 jadeer-vm 运行它产出 stage1.jbc
.\scripts\selfhost-bootstrap.ps1 -Stage0Jbc path\to\stage0-compiler.jbc -StopAfter Stage1

# 自定义输出目录 / 步数预算
.\scripts\selfhost-bootstrap.ps1 -OutDir D:\jadeer-selfhost -VmMaxSteps unlimited
```

`.\scripts\selfhost-bootstrap.cmd ...` 等价于上面的 `powershell -NoProfile -ExecutionPolicy Bypass -File ...`。

退出码：0 = 所请求阶段完成（Stage3 时还要求固定点成立）；1 = 某一步失败、产物缺失、
或固定点比较不一致。比较结果同时写入 `fixpoint.txt`。

## 每一步实际执行的命令

```text
stage0 -> stage1（默认，参考解释器）：
  $env:JADEER_MAX_STEPS=<OracleMaxSteps>            # 默认 100000000000
  jadeer.exe run compiler/src -- compiler/src/main.jde --emit-jbc <OutDir>\stage1.jbc --sema-root compiler/src

stageN -> stageN+1：
  jadeer-vm.exe <OutDir>\stageN.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited --
      compiler/src/main.jde --emit-jbc <OutDir>\stageN+1.jbc --sema-root compiler/src
```

`--` 之后的参数经 VM 的 process 参数注册成为编译器 `main()` 的 `std.env.args()`；`--sema-root` 让编译器按项目模式
lower + link 整个 import 图并写一个合并后的 `.jbc`。脚本在运行前删掉该步的目标文件、运行后要求它存在且非空，
因为直接经 VM 运行编译器镜像时编译失败仍以 0 退出（只打印 `JBC: errors` / `JBC: skipped`）。

> 日常重建固定点也可以用统一 native `jadeer build compiler/src/main.jde --sema-root compiler/src -o <out> --diagnostics-json <doc>`；
> 它会校验诊断文档并返回明确退出码（成功 0 / 编译失败 4），不再依赖文本。**当前固定点镜像为 1,310,181 字节 / SHA-256 `510117eb27f7e0626a40e6c350928180d1346e9e1c90b868573d2f74ddf44ec3`**（stage1==stage2==stage3；t10 于 2026-12-24 在性能/标准库批次最终稳定树 `build/t10-integration/release` 重建：previous seed 1,279,731 B → stage1 45.58 s → stage2 44.41 s → stage3 42.61 s；旧固定点 1,235,294 B / `52d22269…ed1d9` 是项目命令批次，前次 1,279,731 B / `596a433d…7073c` 是闭包+自动 GC 批次；旧描述：t8 于 2026-12-23 重建：73.34 / 67.85 / 70.02 s；`compiler/src` 未变，种子字节与 with 批次相同；previous_seed 同哈希）。旧固定点 1,206,895 B / `4fdd979a…ca8a`、834,366 B / `27e8dd81…779a`、761,509 B / `742a8c21…985f`、678,869 B / `0113a618…eade` 已被取代。统一 CLI 契约见
> `docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md`；本轮集成报告见 `docs/JADEER_PROJECT_UX_INTEGRATION_REPORT_2026-12-23.md`。结构化诊断回归测试见 `tests/diagnostics_json/README.md`。

## 未确认的假设（脚本没有替用户运行/验证这些步骤）

- `jadeer-vm` 的默认配置启用了 RN-J Host Builtins（脚本没有传 `--no-builtins`）。
- 阶段 0 的参考解释器只开放了 `JADEER_MAX_STEPS` 一个可调上限；`max_call_depth`（默认 256）、
  `max_heap_objects` 等若在全项目编译时耗尽，需要参考解释器侧另行放宽（不在本脚本范围内）。
- VM 三个 `--max-*` 均传 `unlimited`：编译器运行期栈槽/调用深度/步数远大于 VM 默认预算。
- 固定点判据是 `stage2.jbc` 与 `stage3.jbc` **逐字节相同**；前端发射顺序是确定性的这一前提尚未运行验证。
- 自举子集里 `range(...)` 只支持 `range(stop)` / `range(start, stop)`（步长 +1，物化为 `Array[int]`）；
  3 参 `range(start, stop, step)` 由 emitter 明确报错。编译 `compiler/src` 只用到 `range(n)`。
- 字符串 `in` / `not in` 现由 emitter 用 `str.len`/`str.at` 展开为子串扫描，因此需要 VM 端 Host Builtins 可用。
- 未加 `-Force` 之类的缓存判断：每次运行都会重新执行所请求的步骤；要跳过某一步请用 `-Stage1Jbc` 或 `-StopAfter Compare`。

## 统一 native `jadeer` CLI 的端到端验证脚本

`test-jadeer-cli.ps1` 按 `docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md` §7 的 fixtures 与 A/B/C/D/E/R 验收矩阵，
用真实的 `jadeer.exe` + `jadeer-vm.exe` + `build\selfhost\stage1.jbc` 黑盒验证统一命令
（`build` / `run` / `check`、`--help` / `--version`、`-o`、`--sema-root`、`--json`、`--diagnostics-json`、
run 参数透传、工具链定位与 `JADEER_*` 覆盖、原子发布、临时清理、退出码 0/1/2/3/4/5 与结构化诊断消费）。
脚本只使用 PowerShell 标准库（Windows PowerShell 5.1 / PowerShell 7 均可），在 `%TEMP%` 下新建
含空格与 Unicode 的临时目录，结束后清理；不修改仓库文件。

```powershell
# 默认：runtime-native\out\build\x64-Debug\jadeer.exe 与同目录的 jadeer-vm.exe
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1

# 自定义 jadeer.exe / VM；可选 -Stage1 指定尚未安装到 build\selfhost 的新 stage1.jbc
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1 `
    -Jadeer runtime-native\out\build\x64-Debug\jadeer.exe `
    -Vm runtime-native\out\build\x64-Debug\jadeer-vm.exe

# 保留临时目录以便排查；跳过较慢的 step-limit 运行期用例（R-07）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-jadeer-cli.ps1 -Keep -SkipSlow
```

输出按 Section 打印 `[PASS]` / `[FAIL]`，末尾给出断言总数，全部通过时退出码 0，否则 1。

> 环境假设（t6 O-5）：B-06 把 `jadeer.exe` 复制到隔离目录验证“找不到工具链”，它假定 `-WorkRoot`（默认在 `%TEMP%` 下新建）不在一个仍能向上找到 `build/selfhost/stage1.jbc` / `jadeer-vm.exe` 的目录树里；默认工作根满足该前提，手动指定 `-WorkRoot` 到仓库内部时请留意。另：A 组的临时目录快照会扫描 `%TEMP%\jadeer-*`，请勿与其它会创建 `jadeer-*` 临时目录的进程并发运行本脚本（推荐串行；t7 串行完整版 847/847 通过）。

native 侧另有随 ctest 运行的测试（`runtime-native\CMakeLists.txt` 追加的 target）：

- `test_jadeer_cli`：白盒单元测试（参数解析/帮助/用法错误、路径词法规范化、JSON 解析与 schemaVersion 1
  校验、人类诊断渲染、VM 退出码映射），不启动子进程。
- `test_jadeer_cli_integration`：黑盒集成测试，启动真实的 `jadeer.exe`，用 `test_jadeer_fake_vm`
  （按 `FAKE_JV_COMPILE` / `FAKE_JV_RUN` 扮演编译器或运行期 VM）覆盖工具链发现、编译子进程协议、
  文档校验失败 → 退出码 3、发布原子性、`run` 参数与退出码映射、临时工作区清理等；不依赖重建 stage1。

```powershell
cmake --build runtime-native\out\build\x64-Debug --target jadeer test_jadeer_cli test_jadeer_fake_vm test_jadeer_cli_integration
ctest --test-dir runtime-native\out\build\x64-Debug --output-on-failure
```

## 2026-12-23 项目命令 + Unicode 自包含：新增脚本

| 脚本 | 作用 | 报告/证据 |
|---|---|---|
| `test-jadeer-project-commands.ps1` | t1 契约的 `new`/`init` 全矩阵（H/N/I/F/R；Debug/Release 构建可跑；`-Jadeer`、`-Keep`、`-WorkRoot`） | `jadeer-project-commands-t3-report.md` |
| `test-jadeer-unicode-resource.ps1` | ADR C′ 与三件套最小发行（U-01..U-14/U-17；`-Jadeer`、`-Vm`、`-Stage1`、`-JbcTool`、`-OldVm`、`-SelfCompile`、`-Regression`、`-SkipPerf` 等；只复制三个文件到 iso） | `jadeer-unicode-resource-t4-report.md` |
| `test-jadeer-t5-independent.ps1` | verifier 独立验证（自写断言，不采信实现者脚本；`-Iso`、`-BuildDir`、旧工具链路径、`-Quick`/`-SkipPerf`/`-SkipDiagnostics`、`-Keep`） | `jadeer-t5-independent-verification-report.md`、`jadeer-t5-evidence/` |
| `jadeer-t8-integration-evidence/` | t8 最终稳定树复跑证据（fresh build 日志/二进制哈希、ctest、三轮固定点、t3/t4/t5 脚本输出、docs-site 校验等） | `docs/JADEER_PROJECT_UX_INTEGRATION_REPORT_2026-12-23.md` |

- 项目命令脚本的候选 `jadeer.exe` 需能按默认规则找到 `stage1.jbc` 与 `jadeer-vm.exe`；用仓库外的 fresh build 目录作为候选时，请把 `build/selfhost/stage1.jbc` 复制到候选旁（仅测试夹具需要；交付最小集合仍是三件套）。
- 旧 `test-jadeer-cli.ps1` 的 A 组会扫描 `%TEMP%\jadeer-*` 快照；请独占/串行运行，避免与其它创建 `jadeer-*` 临时目录的进程并发。
- `.gitignore`：`tests/test_jadeer_project_commands.c` 此前被 `/tests/*` 忽略但被 `runtime-native/CMakeLists.txt` 引用；t8 已追加 `!/tests/test_jadeer_project_commands.c`（以及 `!scripts/jadeer-t5-evidence/**`、`!scripts/jadeer-t8-integration-evidence/**` 使 `*.log` 证据不被忽略）。正常 `git add` 即可跟踪，无需 `-f`。

## 2026-12-24 t10 性能/标准库批次集成补充

- 工作树新增 t4–t7 fixture 校验脚本（位于 `compiler/fixtures/`，不属于 `scripts/`）：`range_for_t4_check.ps1`、`str_methods_t5_check.ps1`、`std_t6_check.ps1`、`collections_t7_check.ps1`（用法见各自 README；均接受 `-Jadeer <jadeer.exe>` 与 `-Stage1 <candidate.jbc>`；t10 fresh 运行全部 PASS）。
- t10 证据目录：`build/t10-integration/`（fresh Release/Debug/ASan 构建与 ctest 日志；stage1/2/3 构建日志；fixture/CLI/project-commands/benchmark 日志；`logs/benchmark-aggregate.csv`）。集成报告：`docs/JADEER_PERF_STDLIB_INTEGRATION_REPORT_2026-12-24.md`。
- 复现：`build/t10-integration/release/Release/jadeer-vm.exe build/t10-integration/previous_seed_stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- compiler/src/main.jde --emit-jbc build/t10-integration/stages/stage1.jbc --sema-root compiler/src`（stage2/3 把输入换成上一 stage 输出；`JADEER_*` 清空）。
- `test-jadeer-cli.ps1` 846 assertions、`test-jadeer-project-commands.ps1` 690 passed/0 failed/1 skipped（t10 fresh 工具链）；ctest Release/Debug/ASan 各 37/37。