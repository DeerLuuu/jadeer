# scripts/jadeer-signal-integration-evidence

t7（architect）signal 系统批次集成证据目录（2026-12-25）。只读证据 + 复现脚本；生产源码由 t1/t3/t4/t5 修改，t7 未改。

- 总报告：`docs/JADEER_SIGNAL_INTEGRATION_REPORT_2026-12-25.md`
- 契约：`docs/JADEER_SIGNAL_CONTRACT.md`
- 固定点：`build/selfhost/stage{1,2,3}.jbc`（1,378,183 B / `225E678E81FE6BA4A57AAD63A0A34AAB6ABDE37E8CEB16062CB2A0E8C215E301`）

## 门禁汇总

见 `gates-summary.md`：fresh Release/Debug/ASan ctest 38/38；signal front-end 38/38；signal runtime gate 11/11；旧 fixtures 旧/新固定点 899 个 0 差异；CLI 844/844；project-commands PASS；diagnostics JSON 25/25；旧 `.jbc` 7/7 SHA 不变；docs-site check/build/verify/verify:toolchain exit 0；t5 PASS、t6 PASS。

## 关键文件

| 文件 | 说明 |
|---|---|
| `fixedpoint-rebuild.log` | 三级固定点 bootstrap 全输出（stage1/2/3 日志 + fixpoint 比较） |
| `fresh-{release,debug,asan}-*.log` | fresh 构建/配置日志 |
| `ctest-{release,debug,asan}.log` | ctest 38/38 日志 |
| `signal-frontend-gate.log` / `signal-runtime-gate.log` | t3/t4 signal 门禁输出 |
| `old_fixture_compare.py` + `old-fixture-compare.log` + `old_fixture_compare_results.json` + `old_fixture_differences.txt` | 旧/新固定点在全部旧 fixtures（899 个）上的 rc/text/`.jbc` SHA/size 对比（0 差异） |
| `cli-suite.log` | `scripts/test-jadeer-cli.ps1 -SkipSlow`（844 assertions） |
| `project-commands-suite.log` | `scripts/test-jadeer-project-commands.ps1` |
| `diagnostics-json.log` | `tests/diagnostics_json/run_tests.py --mode vm`（25/25） |
| `old-jbc-validate.tsv` | 旧 `.jbc` 工件 SHA + 新 `jadeer-jbc validate` 结果 |
| `check-compiler-src.log` | 新 `jadeer.exe check compiler/src/main.jde --sema-root compiler/src` |
| `docs-site-*.log` | docs-site check/build/verify/verify:toolchain |
| `reviews/` | t3/t4/t5/t6 报告副本 |
| `git-status-final.txt` | t7 完成时工作树状态 |
| `key-hashes.txt` | 关键文件 SHA-256/大小 |

## 复现

```powershell
# 1) fresh Release 构建（需要 VS 2022 x64 vcvars 环境 + cmake/ninja）
cmake -S runtime-native -B build/t7-signal-integration/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/t7-signal-integration/release
# 2) ctest
ctest --test-dir build/t7-signal-integration/release --output-on-failure
# 3) signal 门禁（用新固定点作为编译器镜像）
python compiler/fixtures/signal_run_tests.py build/t7-signal-integration/release/jadeer-vm.exe build/selfhost/stage1.jbc
python compiler/fixtures/signal_t4_runtime_gate.py build/t7-signal-integration/release/jadeer-vm.exe build/selfhost/stage1.jbc
# 4) 旧 fixtures 旧/新固定点回归
python scripts/jadeer-signal-integration-evidence/old_fixture_compare.py
# 5) docs-site
cd docs-site; npm run check; npm run build; npm run verify; npm run verify:toolchain
```

构建目录（未跟踪）：`build/t7-signal-integration/`（release/debug/asan/fixedpoint/old-selfhost/cli-suite/old-fixture-out）；CLI/project-commands/diagnostics 的外部临时工作根在 `%TEMP%`。
