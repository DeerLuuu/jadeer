# t9 集成证据（闭包 / lambda / 函数值 / Callable 批次，2026-12-24）

本目录是 [docs/JADEER_CLOSURES_INTEGRATION_REPORT_2026-12-24.md](../../docs/JADEER_CLOSURES_INTEGRATION_REPORT_2026-12-24.md) 的原始证据。
所有日志由 t9（architect）在最终稳定工作树、fresh out-of-tree Release 工具链 + 新 `build/selfhost/stage1.jbc` 上运行产生。
证据日志的 `.log` 由根 `.gitignore` 的 `!scripts/jadeer-t9-integration-evidence/**` 放行。

| 文件 | 内容 / 结果 |
|---|---|
| `fixedpoint.log` / `fixedpoint-summary.txt` | fresh Release 三级固定点重建全过程：stage1 71.95 s、stage2 73.53 s、stage3 70.22 s；三者 1,279,731 B / `596a433d9de0a0737c43210f24ef7e6b8b19d95ac81adaaa38b5220b7067073c`；validate 0；`fixed_point=True`；旧种子 1,235,294 B / `52d22269…ed1d9` |
| `fresh-build.log`、`fresh-release-binaries.tsv` | Release 构建（86 步）与三个新二进制的大小/SHA-256 |
| `oracle-probes.log` | `oracle probes: 202 run, 202 passed, 0 failed` |
| `gen-check.log` | `measure check: 202 cases, 0 differ` |
| `compare-native.log` + `compare-native-report.json` | `native compare: 195 selected, 195 passed, 0 failed (ext,parity,reject_ok)` |
| `compare-info.log` + JSON | `native compare: 7 selected, 7 passed, 0 failed (info)`（存档） |
| `t2-frontend.log` + JSON | `closures_t2 frontend fixtures: 202 selected, 202 passed, 0 failed` |
| `t3-run.log` + JSON | `closures t3 fixtures: 127 selected, 127 passed, 0 failed` |
| `legacy-467.log` | `legacy regression: 467 fixtures (434 top-level, 33 project dirs), 467 passed, 0 failed`（161 正例 `.jbc` 逐字节同、306 负例一致） |
| `ctest-release.log` | `100% tests passed, 0 tests failed out of 29`（25.26 s，隔离 TEMP） |
| `cli-script-skipslow-isolated.log` | `test-jadeer-cli: ALL 844 assertions passed`（隔离 TEMP 复跑） |
| `cli-script-skipslow.log` | 首次与其它后台 gate **并发**跑：842 passed / 2 failed（仅 `R-13/J` 看到其它 jadeer 进程在共享 TEMP 留下的 `jadeer-<pid>-<counter>` 目录）；保留作对照 |
| `diagnostics-json-vm.log` | `25/25 tests passed`（vm 模式，新 stage1 + fresh jadeer-vm） |
| `old-oracle-{batch1,call_syntax,exceptions,generics_abstract,match_case,with}.log` | oracle 重放 285 / 278 / 218 / 277 / 270 / 229 全部 0 failed |
| `old-native-{call_syntax,exceptions,generics_abstract,match_case,with}.log` + JSON | native 对拍 263 / 199 / 255 / 260 / 214 全部 0 failed |
| `docs-site-build.log` / `docs-site-check.log` / `docs-site-verify-examples.log` / `docs-site-verify-toolchain.log` | build 23 pages + search index；check 24 HTML / 1832 links + 22 search entries；verify 14 examples；verify:toolchain 固定点已验证 + 28 fixtures |
| `git-status-final.txt` | 集成完成后的 `git status --short` 快照 |
| `reviews/` | t5 独立验证报告 + t6/t7/t8 GLM 5.4 审核报告副本（原文在 `C:\temp\...`） |

## 复现命令

见 `docs/JADEER_CLOSURES_INTEGRATION_REPORT_2026-12-24.md` §8。固定点脚本等价物：`%TEMP%\jadeer-t9\fixedpoint.ps1`
（三文件 iso：`jadeer.exe` + `jadeer-vm.exe` + 上一 stage1.jbc；cwd=iso、`JADEER_*` 清除、无 compiler/src/unicode_scalars.txt）。

## 说明

- CLI 脚本的 TEMP 残留检查在**并发**跑其它 jadeer 进程时会出现假阳性；复现/复核请让其它 gate 结束或给该脚本隔离 TEMP。
- `docs-site/` 在根仓库被 `.gitignore` 忽略（独立文档仓库）；其上 2026-12-24 的改动需由 captain 同步到文档仓库。
- 生产源码（`compiler/src`、`compiler/fixtures`、`runtime-native`）是 t2–t4 的既成改动，t9 未改。
