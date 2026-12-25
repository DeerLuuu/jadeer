# t5 独立验证原始证据索引（最终，attempt 2 — PASS）

完整报告：`tests/lsp-independent/REPORT.md`（PASS/FAIL 表、修复复验、性能实测、限制、复现命令）。
本目录只放原始证据；独立 harness 在 `tests/lsp-independent/`。

## 最终结论速览

- **尝试 2 最终全套：`171 checks / 171 passed / 0 failed`，exit 0**（2026-12-25 14:44:00–14:45:14 +08:00，约 74 s）。
- 尝试 1 曾报告 2 项硬阈值 FAIL：`PF-F`（同文档取代时瞬态 2 个 native CLI）与 `PF-I`（4001 文件影子超限中止 6023 ms > 2000 ms）。t8 在 `lsp/` 内修复（`lsp/diagnostics.js` 每 URI 在途门控；`lsp/shadow.js` 只读预扫描）后，本任务重跑全部通过：
  - PF-F：`native spawns=51, max in-flight=1, overlapping pairs=0, max overlap=0 ms, final version=51, final latency after last change=41 ms`（定向 33 ms）。
  - PF-I：`4001 files: aborted in 9 ms, spawns=0, temp cleaned; >32MiB: 2 ms, spawns=0, temp cleaned`（定向 23 / 10 ms）。
- 其余组（A 协议、P 语言功能、POS、D 真实 native 诊断、E 扩展/B/R、SEC、INV）全部 PASS，无回归。
- 尝试 2 既有自测：`node lsp/tests/run.js` → 13 文件 **178 tests / 178 pass**（+5 t8 回归测试）；`node tests/vscode-toolkit/run.js` → **137/137**；旧工具包子集 → **109/109**。
- 候选树 `HEAD = ca936054c1c171eb3f1d27b67608ce3bf727c3af`；`git diff --name-only` 为空；禁改范围无改动；固定点 `225e678e…e301` 未变；`docs/JADEER_LSP_CONTRACT.md` SHA-256 `1257D024…43CA7` 未变。
- 验证者未修改任何生产源码；52 个生产/被忽略测试文件哈希在整套验证前后一致（snapshot 为修复后最终状态）。

## 文件

| 文件 | 说明 |
|---|---|
| `raw/independent-results.txt` | **尝试 2 最终全套**逐项 PASS/FAIL 文本输出（171/171） |
| `raw/independent-results.json` | **尝试 2 最终全套**机器可读结果（含所有 PF 实测 detail） |
| `raw/attempt2-PF-F-and-PF-I.txt` | 修复后 PF-F / PF-I 定向复验的控制台输出（exit 0） |
| `raw/filtered-results.json` / `raw/filtered-results.txt` | 同上定向运行的机器可读/文本结果 |
| `raw/finding-PF-F.txt` / `raw/finding-PF-I.txt` | **尝试 1（修复前）**的失败复现输出（exit 1），仅作历史 |
| `history/attempt-1/REPORT.md` | 尝试 1 的 FAIL 版报告（169/171，2 FAIL） |
| `history/attempt-1/independent-run.txt` | 尝试 1 全套输出（169/171，PF-F / PF-I FAIL） |
| `history/attempt-1/finding-PF-F.txt` / `finding-PF-I.txt` | 尝试 1 失败复现归档 |
| `raw/worktree-evidence.json` | HEAD/status/diff/禁改范围/固定点/ignored 生产文件说明/52 文件 SHA-256（修复后） |
| `raw/t5-production-hashes.json` | 同上哈希（INV-hashes） |
| `raw/environment.txt` | 时间、Node/npm、OS、CPU、内存、PowerShell、HEAD |
| `raw/native-cli-evidence.txt` | `jadeer --version`、`check hello --json`（exit 0）、`check sema_undefined --json`（exit 4）原始输出 |
| `raw/base-lsp-tests.txt` | 尝试 2 `node lsp/tests/run.js`：13 文件，178 tests / 178 pass |
| `raw/base-vscode-toolkit-tests.txt` | 尝试 2 `node tests/vscode-toolkit/run.js`：137 tests / 137 pass |
| `raw/c01-legacy-only-109.txt` | 仅 13 个旧测试文件：109 tests / 109 pass / 0 fail / 0 skip |
| `raw/c01-full-toolkit-137.txt` | 尝试 2 重跑全套：137 tests / 137 pass |

## 复现

```powershell
node tests/lsp-independent/run.js                        # 全套：当前 exit 0（171/171）
node tests/lsp-independent/run.js --list                 # 171 个 check
node tests/lsp-independent/run.js --suite=perf --id=PF-F,PF-I   # 历史失败点定向复验（exit 0）
```

过滤运行写 `raw/filtered-results.{json,txt}`，不覆盖 canonical `raw/independent-results.*`。
`.txt/.json/.md` 未被 `.gitignore` 忽略（`.log` 会被忽略，未使用）；`tests/lsp-independent/**` 仍被 `/tests/*` 忽略，t7 需 `git add -f` 或加例外。

## 时间线备注

尝试 1 完成于 14:29–14:34。t8 随后在 `lsp/` 内修复（仅 `lsp/diagnostics.js`、`lsp/shadow.js`、新 `lsp/tests/perf-repair.test.js`、`lsp/README.md`、`lsp/IMPLEMENTATION_REPORT_t8.md`，均已核对修改时间；契约/extension/package/src 未动）。t8 修复期间运行过 t5 套件并刷新过 `raw/` 的 runner 输出；尝试 1 的失败证据已另行归档于 `history/attempt-1/`。本索引与报告引用的 canonical 结果均为尝试 2（14:44–14:45）的最终运行。
