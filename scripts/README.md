# Scripts

本目录只保留可复现的运行时构建与验证脚本；历史 evidence / 报告已移出公开运行时仓库。

| 脚本 | 用途 |
|---|---|
| `selfhost-bootstrap.ps1` / `.cmd` | 重新自举编译器并验证固定点 |
| `test-jadeer-cli.ps1` | 统一 `jadeer` CLI 回归测试 |
| `test-jadeer-cli-extension.ps1` | CLI 扩展机制测试 |
| `test-jadeer-project-commands.ps1` | 项目命令测试 |
| `test-jadeer-project-manifest.ps1` | 扩展 `jadeer.json` 字段（entry / build / run / 校验）测试 |
| `jadeer_symbols_json_smoke.ps1` | `jadeer symbols` JSON 导出 smoke（235 assertions） |
| `t5-async-independent-verify.ps1` / `.py` | async/await 事件循环独立验证 |
| `t6-semantic-fixtures.txt` | t6 语义夹具列表 |
| `verify-jadeer-t6-format.py` / `verify-jadeer-t6-semantics.py` | t6 格式/语义验证 |
| `verify-jadeer-cli-extension-*.py` / `.ps1` | CLI 扩展独立验证辅助 |
| `test-jadeer-t5-independent.ps1` | 运行时独立验证（历史检查点脚本，保留可复现性） |
| `test-jadeer-unicode-resource.ps1` | Unicode 资源验证（历史检查点脚本，保留可复现性） |

所有脚本默认使用本仓库的 `build\Release\jadeer.exe`（扩展测试会构建 `ext_fixture` 目标）。
