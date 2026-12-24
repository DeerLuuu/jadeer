# t7 signal 批次集成门禁汇总（2026-12-25）

固定点：`build/selfhost/stage{1,2,3}.jbc` = 1,378,183 B / `225E678E81FE6BA4A57AAD63A0A34AAB6ABDE37E8CEB16062CB2A0E8C215E301`（previous seed 1,310,181 B / `510117EB…44EC3`；validate 0；fresh Release 47.1 / 47.07 / 47.20 s）。

| 门禁 | 结果 | 日志/证据 |
|---|---|---|
| fresh Release 构建（Ninja/MSVC） | exit 0 | `fresh-release-configure.log`、`fresh-release-build.log` |
| fresh Release ctest | 38/38 | `ctest-release.log` |
| fresh Debug 构建 + ctest | 38/38 | `fresh-debug-*.log`、`ctest-debug.log` |
| fresh ASan Debug 构建 + ctest（vcvars，`ASAN_OPTIONS=detect_leaks=0`） | 38/38，0 ASan 报告 | `fresh-asan-*.log`、`ctest-asan.log` |
| signal front-end fixtures（`signal_run_tests.py`） | 38/38 | `signal-frontend-gate.log` |
| signal runtime gate（`signal_t4_runtime_gate.py`，default/GC_DISABLE/THRESHOLD=1+BYTES=1） | 11/11 | `signal-runtime-gate.log` |
| 旧 fixtures 旧固定点 vs 新固定点（899 个 / 1,798 次编译；rc/stdout+stderr/.jbc SHA/size） | 0 差异 | `old-fixture-compare.log`、`old_fixture_compare_results.json`、`old_fixture_differences.txt`（空） |
| CLI 脚本（`-SkipSlow`，外部隔离 WorkRoot） | 844/844 assertions | `cli-suite.log` |
| project-commands 脚本 | PASS | `project-commands-suite.log` |
| diagnostics JSON（vm，stage1=新固定点） | 25/25 | `diagnostics-json.log` |
| 旧 `.jbc` 工件（7 个非 selfhost） | SHA 不变，validate 0 | `old-jbc-validate.tsv` |
| 三级固定点 / validate | 225E… ×3，validate 0 | `fixedpoint-rebuild.log`、`build/selfhost/logs/` |
| `jadeer check compiler/src` | exit 0 | `check-compiler-src.log` |
| docs-site `check` / `build` / `verify` / `verify:toolchain` | 全 exit 0 | `docs-site-*.log` |
| t5 独立验证（attempt 2） | PASS（无阻塞） | `reviews/t5-independent-verification-report.md` |
| t6 GLM 5.4 最终审核 | PASS（无阻塞；6 条 non-blocking 观察） | `reviews/t6-signal-final-review-report.md` |
| 工作树 | 仅 in-scope；`git diff --check` exit 0 | `git-status-final.txt`、`key-hashes.txt` |

备注：
- CLI 脚本第一次把 `-WorkRoot` 放在仓库内（`build/t7-signal-integration/cli-suite`），B-06「isolated exe」用例因复制出来的 `jadeer.exe` 在祖先目录找到仓库内 stage1 而 3 条断言失败（环境布置问题，非产品缺陷）；改用外部 `%TEMP%\jadeer-t7-cli-suite` 后 844/844。脚本以 `-Keep` 保留临时目录。
- ASan ctest 必须在 `vcvars64.bat` 环境运行（ASan runtime DLL 在 PATH 中）；首次直接跑出现 0xc0000135（DLL not found），在 vcvars 环境下 38/38 通过。
- t7 未重跑完整 ABBA 性能（沿用 t5 attempt-2：9 轮 12 格 wall 比 0.868–1.130、peak WS 0.994–1.032；t6：6 bench × 4 轮 wall 0.865–1.112、stdout 相同）；无意外大回归。
- Windows ASan 无 leak detection；POSIX 未实跑。
