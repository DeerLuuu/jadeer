# t5 独立验证报告 — Jadeer 最小 LSP（server + VS Code 接入）

> **最终状态：PASS（attempt 2，复验后 171/171 项全部通过）**
> 验证者：verifier（t5，独立于 t2/t3/t4/t8 实现）
> 日期：2026-12-25（Asia/Shanghai）。Attempt 1 于 14:29–14:34 完成并报告 2 项硬阈值 FAIL；t8 在 `lsp/` 内修复后，Attempt 2 于 14:42–14:46 重跑全套与定向复验并通过。
> 环境：Windows 10.0.26300 x64 · Node v24.13.0 · npm 11.6.2 · i9-13900HX（32 逻辑处理器 / 31.7 GB）
> 候选树：`HEAD = ca936054c1c171eb3f1d27b67608ce3bf727c3af`（与契约基线相同；无新提交）
> 交付物：`tests/lsp-independent/**`（独立 harness/fixtures/本报告）、`scripts/jadeer-lsp-verification-evidence/**`（原始证据 + attempt-1 历史）、`build/lsp-verification/**`（scratch，git 忽略、非交付）

## 0. 结论（VERDICT）

**PASS — 171 项独立检查全部通过（169 项原本通过 + 尝试 1 发现的 PF-F、PF-I 两项在 t8 修复后复验通过）。**

| 组 | 检查数 | PASS | FAIL |
|---|---|---|---|
| A 协议/生命周期/分帧（含 B01/B02） | 23 | 23 | 0 |
| P 语言功能正/负向 + POS13/POS16 功能侧 | 33 | 33 | 0 |
| POS 位置/Unicode 纯函数与功能 range | 15 | 15 | 0 |
| D 真实 native 诊断 / 项目 / 影子 / 降级 / 伪造 CLI | 38 | 38 | 0 |
| E 扩展集成 / C02–C07 / B03–B10 / R01–R09 / E01–E17 | 33 | 33 | 0 |
| PERF（PF-A…PF-L） | 13 | 13 | 0 |
| SEC（S1…S10） | 10 | 10 | 0 |
| INV（worktree / 固定点 / 旧工具包 / native CLI / C12 / 哈希） | 6 | 6 | 0 |
| **合计** | **171** | **171** | **0** |

最终命令结果（正文命令，见 §3）：`node tests/lsp-independent/run.js` → **exit 0**，`171 checks, 171 passed, 0 failed`（约 74 s）；`node lsp/tests/run.js` → exit 0，13 文件，**178 tests / 178 pass**；`node tests/vscode-toolkit/run.js` → exit 0，137/137；旧工具包子集 → 109/109；固定点与 native CLI 不变量不变；验证者未修改生产源码。

### 尝试 1 → 修复 → 尝试 2 摘要

| # | 检查 | 尝试 1（修复前） | 修复（t8，`lsp/` 内） | 尝试 2（复验） |
|---|---|---|---|---|
| T5-F1 | PF-F：同文档 `didChange` 取代时在途 native CLI | **FAIL**：`maxActive=2`；49 次取代中 5–8 对 child 重叠 3–14 ms | `lsp/diagnostics.js`：`activeByUri` 每文档在途门控——`_pump` 只启动"该 URI 无 active job"的最早排队 job；job 直到 native child close/grace settle **且** temp 清理完成才在 `_jobFinished(job)` 释放槽位 | **PASS**：`native spawns=51, max in-flight=1, overlapping pairs=0, max overlap=0 ms, final version=51, final latency after last change=41 ms` |
| T5-F2 | PF-I：4001 文件影子超限中止时延 | **FAIL**：6023 ms（多次 5833–6361 ms）> 2000 ms 硬阈值（>32 MiB 场景 108 ms 通过） | `lsp/shadow.js`：`materialize` 先做只读预扫描 `scanShadowCandidates`（readdir 计数，遍历中即对 `files > maxFiles` 抛 `shadow-limit`；计数通过后再分批 stat 累加字节；overlay 字节/数量先计入预算；`isSafeShadowRelative` 先拒绝逃逸），**在 mkdtemp 与任何读取/复制之前**判定；复制阶段仅用预扫描清单并复检实际字节 | **PASS**：`4001 files: aborted in 9 ms, spawns=0, temp cleaned; >32MiB (33x1MiB): aborted in 2 ms, spawns=0, temp cleaned`（定向运行 23 ms / 10 ms） |

- 修复后**只**改动：`lsp/diagnostics.js`、`lsp/shadow.js`（生产）、新增 `lsp/tests/perf-repair.test.js`（5 个回归测试）、`lsp/README.md`、`lsp/IMPLEMENTATION_REPORT_t8.md`。`docs/JADEER_LSP_CONTRACT.md`（SHA-256 `1257D024…43CA7`）、`extension.js`、`package.json`、`src/`、compiler/runtime/fixpoint 均未改动（文件修改时间与哈希核对）。
- 修复后重跑：独立全套 **171/171 PASS（exit 0）**；`lsp/tests` 13 文件 **178/178**（原 173 + t8 新增 5）；`tests/vscode-toolkit` **137/137**；旧工具包子集 **109/109**；所有尝试 1 已通过的 169 项无回归。
- 尝试 1 的失败证据原样归档在 `scripts/jadeer-lsp-verification-evidence/history/attempt-1/`（`independent-run.txt`、`finding-PF-F.txt`、`finding-PF-I.txt`、`REPORT.md`）。t8 在修复期间运行过 t5 套件，曾刷新 `raw/` 下 canonical 文件；**本报告所引用的 canonical 结果均为尝试 2 在 2026-12-25T06:44:00Z–06:45:14Z 的最终运行重新生成的版本**。
- 对修复代码的复核（只读）：`lsp/diagnostics.js` `_pump`（每 URI 门控 + 跳过被阻塞 job 但不丢、取第一个可运行、全局上限 2 不变）、`_jobFinished(job)`（按 URI 释放）、`whenIdle` 语义（active+queue 双空）；`lsp/shadow.js` 预扫描与复制两阶段、overlay 预算、逃逸校验、cleanup 未变。未见对冻结契约的偏离；相关回归面（D13/D17/D18/D19/D30/D33/D36、PF-G/PF-H/PF-K、SEC-S3/S4/S8、INV 全部）在尝试 2 再次通过。

---

## 1. 候选树、工作树与不变量（尝试 2 复核）

原始证据：`scripts/jadeer-lsp-verification-evidence/raw/worktree-evidence.json`（尝试 2 的 INV 重新生成）、`raw/t5-production-hashes.json`、`raw/environment.txt`、`raw/native-cli-evidence.txt`。

- `git rev-parse HEAD` = `ca936054c1c171eb3f1d27b67608ce3bf727c3af`（= 契约冻结基线；t5 期间无提交）。
- `git diff --name-only` = **空**；`git status --short` 仅 `?? docs/JADEER_LSP_CONTRACT.md`、`?? lsp/`、`?? scripts/jadeer-lsp-verification-evidence/`。
- 禁改范围 `compiler/ runtime/ runtime-native/ runtime/crates/ build/selfhost/`：`git status --short -- <范围>` 空、`git diff --name-only -- <范围>` 空。
- 固定点（重新读取）：`build/selfhost/stage1.jbc` / `stage2.jbc` / `stage3.jbc` 均 **1,378,183 B**，SHA-256 均
  `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`；`fixpoint.txt` 含 `fixed_point: True` 与
  `validate: stage1=valid stage2=valid stage3=valid previous_seed=valid (exit 0)`；`jadeer --version` → `jadeer 1.0.0`。
- native CLI（`--json` 行为未变）：`check hello.jde` → exit 0，单行 JSON，`ok:true`、`diagnostics:[]`、`summary{0,0,0,0}`、stderr 空；`check sema_undefined.jde` → exit 4，1 条 `UndefinedName`（`sema`，span `2:11–2:25`），stderr 空。与 t1 审计一致。
- **哈希自证**：52 个文件（`extension.js`、`package.json`、`language-configuration.json`、`lsp/*.js` 非 tests、`src/vscode/*.js`、`tests/vscode-toolkit/**`）的 SHA-256 在整套验证运行前后完全一致（`INV-hashes`）；该快照是**修复后**的最终生产状态。验证者未修改生产源码/文档/契约/固定点；只新增 `tests/lsp-independent/**`、`scripts/jadeer-lsp-verification-evidence/**`、`build/lsp-verification/**`。
- **基线限制（必须向 t6 说明）**：`extension.js`、`package.json`、`src/vscode/*`、`tests/vscode-toolkit/*` 从基线起就被 `.gitignore` 忽略（`git ls-files` 为空），**不存在可 diff 的 HEAD 版本**。
  - "无 compiler/runtime 改动" 由已跟踪范围的 git 证据证明；
  - 对这些 ignored 文件，独立证据是：旧工具包**恰好 109 个测试仍存在且 109/109 通过**（与 t1 审计的 109 一致）、全套 137/137、t2–t4 自测原样通过（尝试 2 再跑）、内容哈希在验证前后不变；以及 t4 报告对测试/基线调整的自述。**无法从 git 独立证明 t4 修改前后的字节级一致**——这是仓库基线限制。

---

## 2. 独立方法与独立性声明

harness 全部为本任务新写（`tests/lsp-independent/**`），**没有 require 生产自测断言、没有复用 t2/t3/t4 的测试辅助**：

- `lib/frames.js`：独立实现的 Content-Length 编码/严格流式解析器（不复用 `lsp/jsonrpc.js`）；任何非帧字节都记为错误。
- `lib/peer.js`：真实 `node lsp/server.js --stdio` 子进程会话（原始 stdout 字节、严格解析、id/通知等待）；以及契约 §2.1 的 `createServer({stdin,stdout,stderr,spawnImpl})` 进程内接缝（仅用于 fake CLI 的确定性超时/坏输出/并发/取代测试；真实 native 场景优先真实子进程或"记录型真实 spawn"包装）。
- `lib/reference.js`：只依据契约 §5/§7 文本重写的换算与 LSP 映射参考实现。语言功能期望 = 共享分析核（`src/vscode/service.js`，契约允许的语义 oracle）在同一文本上的原始输出经**独立映射**；逐项 `deepStrictEqual` + 显式语义断言。
- `lib/mockVscode.js`：独立编写的 VS Code API mock（VS Code 0-based 枚举真实数值：`CompletionItemKind.Function=2`、`SymbolKind.Function=11`、`DiagnosticSeverity.Error=0`、`FoldingRangeKind.Comment=1/Imports=2` 等）。
- `lib/fakeClient.js`：可控 LSP client 假实现（start/request/notify/stop/kill/onExit/onDiagnostics），用于扩展状态机。
- `lib/fakeCli.js`：经官方 `spawnImpl` 接缝注入的 fake CLI child；`createRealSpawnRecorder()` 包装真实 `child_process.spawn` 记录 argv/cwd/env/shell/时间戳/退出/并发。
- 真实 native：`build/Release/jadeer.exe`（`--json` 只读 stdout；对照 oracle 在独立临时目录另行运行）。
- 真实 server：所有真实链路检查都通过实际 `Content-Length` 帧；扩展集成走真实 `lsp/client.js` → 真实 server 子进程（另有 mock vscode 的具体 API 面与 `activate()` 路径）。

验证者未改动生产代码；发现只报告，不修。

---

## 3. 命令与结果（尝试 2 最终运行）

全部在仓库根 `S:\jadeer` 执行：

```powershell
# 独立验证全套（自写 runner；逐项 PASS/FAIL；写出 raw/independent-results.{json,txt}）
node tests/lsp-independent/run.js
# → exit 0；171 checks, 171 passed, 0 failed（约 74 s，2026-12-25T06:44:00Z–06:45:14Z）

# 失败项的定向复验（t8 修复后；写 raw/attempt2-PF-F-and-PF-I.txt 与 raw/filtered-results.*）
node tests/lsp-independent/run.js --suite=perf --id=PF-F,PF-I
# → exit 0；PF-F: max in-flight=1, overlapping pairs=0, final latency 33 ms；PF-I: 23 ms / 10 ms

# 既有自测（尝试 2 重跑）
node lsp/tests/run.js                 # exit 0：13 files / 13 passed；178 tests / 178 pass / 0 fail / 0 skip
node tests/vscode-toolkit/run.js      # exit 0：137 tests / 137 pass / 0 fail / 0 skipped
node --test --test-concurrency=1 tests/vscode-toolkit/<13 个旧 *.test.js>   # 109 tests / 109 pass（INV-C01 内重跑）
```

日志：`raw/base-lsp-tests.txt`（尝试 2：178/178）、`raw/base-vscode-toolkit-tests.txt`（137/137）、`raw/c01-legacy-only-109.txt`、`raw/c01-full-toolkit-137.txt`（INV 于尝试 2 重新生成）、`raw/independent-results.txt`（最终逐项输出）、`raw/independent-results.json`（机器可读，含每项耗时、error、detail）。

> 过滤运行（`--group/--id/--suite`）写 `raw/filtered-results.{json,txt}`，不覆盖 canonical `independent-results.*`。

---

## 4. 测试矩阵覆盖一览（全部独立脚本；尝试 2 全部 PASS）

契约 §10 的 ID 与 harness check 对应关系。所有组通过。

### 4.1 LSP-A / BOOT（server 侧）— 23/23 PASS
A01–A18 全部覆盖（A11 非 ASCII/emoji 帧、A12 逐字节/三帧、A13 七种帧级致命错误各起新进程、A14 完整会话 stdout 逐字节严格解析、A15 12 种非法 params、A16 同 chunk 取消/迟到取消/取消 initialize、shutdown、A17 id 0/""/"abc"/大整数、A18 CL:0）；额外 A19（小写/混合头 + Content-Type）、A20（四种 doc 通知无响应）、A24（数字 `1` 与字符串 `"1"` 取消严格区分）。B01（stdio 静默 0 字节且存活）、B02（无参/`--bogus`/`--stdio --version`/多余参数 exit 2 stdout 空；`--help`；`--version` 精确 `jadeer-lsp 1.0.0\n`）。
要点：capabilities 与 §4.3 逐字段相等且无排除项；id 回显；`-32002/-32600/-32601/-32602/-32603/-32700/-32800` 均实际观测；stdout 只出现帧（`parseAllStrict` 消费全部字节，流式解析 0 错误），日志只去 stderr。

### 4.2 LSP-P / LSP-N / POS — 33 + 15 PASS
P01–P21 全部覆盖；N02–N13 全部覆盖（N01 在 P12/P18）；POS01–POS17 全部覆盖。
- 每项语言功能与"共享核原始结果 + 独立映射"`deepStrictEqual`；显式断言：顶层补全含 `if/print/read_text/helper/Widget/VERSION/main` 且 ≤300；`std.`→fs/env/async/text/num/bytes、`std.fs.`→read_text/write_text/read_bytes/write_bytes、`self.`→v/m/super；`@` 补全 label 带 `@`、`insertText` 不带 `@` 且 `insertTextFormat:2`；`from std.fs import ` 4 项、`from lib.util import ` 当前文档符号且无 std API；字符串/注释/纯空白 → `[]`；kind 表（if=14、print=3、VERSION=6、Widget=7；docSymbol function=12、class=5、trait=11、enum=10、enumMember=22、method=6、field=7、signal=24）；`sortText`（`0_keyword_if` / `2_api_print` / `3_local_helper`）；无 `textEdit/additionalTextEdits/command/data`；hover markdown+UTF-16 range；definition 只同 URI（声明自身→自身、未知/字符串/注释/导入名→null）；documentSymbol 嵌套/children/selectionRange⊂range/无 detail；folding 的 comment/imports/无 kind 且 startLine<endLine；didChange 即时生效、didClose/未打开空；非 jadeer 忽略且 0 诊断；maxDocumentChars=64 → 五功能空；越界位置钳制；emoji 行 hover `(4,16)-(4,22)`、definition `(0,5)-(0,11)`、main 结束 `4:23`（UTF-16）；功能请求 0 次 CLI spawn；乱序 id 批 + didChange 后快照正确；5200 函数文档 ≤5000；Unicode 标识符 `名字` 补全/hover/definition `(1,5)-(1,7)`。
- N：增量 change（range/rangeLength/空数组/非字符串 text）整条忽略且旧缓冲保留；未知 URI 无发布无响应；非法 UTF-8 → -32700；极大位置钳制/字符串行号 -32602；未知字段忽略 + initializationOptions 错类型回退/钳制；畸形 URI 不崩溃；注入 handler 抛错 → -32603 且不泄露内部文案，下一请求正常；同 URI 重复 didOpen 以最新 version/text 为准且只发布最新版本；一个 didChange 多个全量 change 最后生效；`id:null` 正常、对象 id → -32600 id null；未发 initialized 直接请求可用、initialized 两次幂等；超大 didOpen 仍存储、缩小后恢复。
- POS：ASCII 全 offset 往返；CRLF `\r` 归终止符、character 永不在终止符内、offset 落 `\r`/`\n` 钳到行尾、下一行首 offset；LF/尾换行/空文档 lineCount；孤立 `\r` 为内容；单/多 astral（😀😀、𝄞、𠀀𠀀𠀀、混合）每个 +1 UTF-16；CJK BMP 与标量列一致；组合字符不合并（e+U+0301=2/2）；Tab=1/1；越界/反向/零宽/跨行；endColumn=scalar+1→UTF-16 行内容长度；`[...line].slice(0,c-1).reduce(cp.length)` 独立期望逐列对照；CRLF 文档 documentSymbol range 逐项对照；行尾/代理对中间/极大 character 请求与独立映射一致且不崩。

### 4.3 DIAG — 38/38 PASS（真实 native 为主）
D01–D36 全部覆盖；额外 D18b（真实 didClose 清空无 version）、D-extra1（didSave 的 `text` 字段被忽略）、D-extra2（默认 300ms 防抖真实 native 往返）。
真实 native 关键结果：
- D02 `sema_undefined.jde`：1 条，**与独立 native 直跑 oracle + reference.diagnostic 逐字段相等**：range `(1,10)-(1,24)`、severity 1、code `UndefinedName`、source `jadeer-cli`、message `undefined name 'undefined_name'`、data `{phase:'sema',module:'sema_undefined'}`、键集仅 6 个、无 tags/relatedInformation/codeDescription。
- D03 emoji：native span `2:16–2:30` → LSP `(1,16)-(1,30)`，slice 得 `undefined_name`（非 naive `15..29`）。D04 CRLF `2:11–2:25` → `(1,10)-(1,24)`。
- D05 app/lib：`proj/app/main.jde` 的 root = `proj`；真实 spawn 记录 argv = `['check', <main>, '--sema-root', <proj>, '--json']`；native 诊断属 `lib.util` → 触发文档发布 `[]`。D06 `proj/lib/util.jde` → 发布自身 `UndefinedName (1,11)-(1,22)`。
- D07 root 矩阵 6 例：`compiler/src/main.jde`→`compiler/src`；`arr_methods_t7_project/main.jde`→该目录；`proj/app/main.jde`→`proj`；无 import 无 main → 不传 `--sema-root`（argv 恰 3 项）；app/lib 拼错 import → 最近 main.jde 祖先；无 main 祖先的库文件 → 单文件。
- D08 spawn 审计（真实 spawn 记录）：`exe`=配置 cliPath；`shell:false`、`windowsHide:true`、`stdio:['ignore','pipe','pipe']`、`env === process.env`；argv[0]=`check`、末项=`--json`、无 `--diagnostics-json`/`-o`/`--`/`build`/`run`；entry 绝对且 spawn 时为文件；`--sema-root` 在索引 2、目录存在且 entry 在其下；脏缓冲 entry 在 `jadeer-lsp-*` 临时目录。
- D09 untitled → 临时单文件 → 诊断发布到原 untitled URI、清理。D10 脏单文件：反映未保存缓冲、磁盘内容/文件集合/size/mtime 不变、无 `.jbc`、无残留。D11 脏项目跨模块：改 `lib/util.jde`（不保存）→ `app/main.jde` 得 `TypeMismatch "cannot assign String to int"`（与独立 oracle 逐字段相等）；磁盘字节与 mtime 不变。D12 干净项目直接模式：真 entry/真 root、argv 无 jadeer-lsp、无临时目录/写入。D16 exit 4 合法文档正常发布且目录快照不变。
- D13/D32 防抖（fake）：didOpen 立即 1 次；5 次快速 didChange 只多 1 次；didSave 同版本立即再 spawn；change+didSave 只 1 次。D14 超时：~1.0 s kill、发布 `[]`、下一次恢复；忽略 SIGTERM 时 ~2.5 s 宽限后 SIGKILL 强制 settle。D15 降级矩阵：exit2/exit3/ENOENT/exit0 空 stdout/坏 JSON/schemaVersion2/exit4+ok=true/exit0+ok=false/stdout>16MiB → 对应 kind 的 `[]` + 日志，存活，下一次恢复。D17 取代：旧 child `killed=true`（SIGTERM）、旧版本未发布、最终只发最新版本与 `NewResult`。D18 在途 didClose：kill、清空发布无 version、迟到结果不发布、关闭后五功能空。D19 5 文档：`maxActive=2`、5 次 spawn、5 个最终发布；关闭其 1 后再改：只新增 4 次 spawn，关闭者只收到无 version 清空。D20 enableDiagnostics=false：零 spawn 零 publish，功能可用。D21 超限：0 spawn、`[]` 带 version、stderr 日志、功能空；再超限仍 0 spawn；缩小后恢复。D22 无 file/span → `(0,0)-(0,1)`；空文档 → `(0,0)-(0,0)`；data 保留。D23 归属过滤：只留触发文档与无 file；全部他文件 → `[]`；从不向其它 URI 发布。D24 跨行/超长 endColumn/startLine 超 EOF 经 fake CLI 端到端与 reference 相等；反向/零宽 span 直接调用 `mapDocumentDiagnostics` 验证零宽折叠（schema 禁止反向 span 进入 nativeCheck）。D25 warning→2、note→3（exit 0 带 warnings）、error→1。D26 对照：不带 `--sema-root` 直跑得 `emit/EmitError` 无位置伪诊断；带 root 无 EmitError 且诊断在 `lib.util`。D27 零写入：含 `.git/HEAD`、`notes.txt` 与脏 overlay 的 exit-4 项目，检查前后文件集合+sha256+size+mtime 完全相等，shadow 在 `jadeer-lsp-*`，无 `.jbc`，无残留。D28 路径 `我的 项目 (v2)&x;y $z`：URI 百分号编码、publish uri 与 didOpen 原串相等、argv entry 字面绝对路径、shell:false、快照不变。D29 Windows：`file` 正斜杠 + 盘符小写仍归属。D30 shutdown 在途 child：响应 null、SIGTERM、之后 0 publish、exit 0。D31 缺失 cliPath：`tool-missing` → `[]` + 日志、存活；新 server 有效 cliPath 恢复。D33 同项目两脏文档：不同 shadow 目录、各自诊断 module `app.main` / `util`、用户树不变、无残留。D34 BOM/尾随垃圾/`[]`/`42`/字符串 → invalid-output。D35 `file:'main.jde'` 相对路径按根解析；`other/other.jde` 与绝对外部丢弃。D36 无 import 但有祖先 `main.jde` → 以该祖先为 `--sema-root`。
- 所有诊断场景在 server 存活期间等待临时目录清零并断言无 `jadeer-lsp-*` 残留。

### 4.4 EXT / COMPAT / BOOT / RESTART — 33/33 PASS
（真实 `extension.js` 的 `createProviders` + 独立 mock；`activate` 通过临时替换 `Module._load('vscode')` 调真实导出；真实 `lsp/client.js` + 真实 server + 真实 native 端到端。）
- C02（硬门）：enabled=true 在 **starting / ready / restarting / failed（预算耗尽）** 各状态，用 open/change/save/checkNow/resetService/配置变更触发，spy `activeService.diagnostics.runCheck` 计数**恒 0**；starting 五 provider 返回空且不调用本地核；failed 后本地五 provider 回退（本地核计数 >0）、格式化本地可用、诊断集合空、runCheck 仍 0、仅 1 条非模态信息。
- C04/C05：真实 server ready 时五 provider 全走 LSP、本地核计数 0、格式化调用本地 `format=1`；缺 serverPath、factory 抛错、无效 nodePath（无可用 Node）三条失败路径均 fail-soft → failed → 本地回退、诊断空、runCheck 0、一次提示、状态栏 `Jadeer: LSP 不可用`。
- C06：enabled=false → 不创建 client、无 `[lsp]` 日志、旧 runCheck 被调用、本地补全返回。
- C03 manifest：7 个 `jadeer.lsp.*` 类型/默认值逐一断言；旧 6 项配置未变；无 `jadeer.lsp.cliPath`；4 命令与标题（含 `Jadeer: Restart LSP Server`）；version 0.11.0、`main:./extension.js`、`activationEvents:["onLanguage:jadeer"]`、`engines.vscode ^1.80.0`；无 dependencies/devDependencies/lockfile；package/extension/client/server 无 `vscode-languageclient`；`lsp/client.js` 不 require `vscode`。
- E01/E01b：providers 5 语言 + 2 格式化各 1、4 命令、1 个 diagnostic collection；`activate()`（mock vscode）真实启动 server 到 ready，激活态扩展调用真实 server 的 documentSymbol 得到 `helper`；`deactivate()` 同步 dispose 通道、重复安全、之后 command 不抛。
- E02–E06 真实链路：completion labels 顺序与独立映射一致；`print.kind === CompletionItemKind.Function (2)`、`if.kind === Keyword (13)`；detail/MarkdownString/SnippetString `print(${1:value})`/sortText/filterText/无 range；hover 值/范围与独立期望相等，空白行/字符串内 → undefined；definition 为 `Location(Uri, Range)` 且 URI 原样、range 为声明 nameRange；documentSymbol 与独立树逐节点（name/kind 按名字映射：Function 12→11、Class 5→4、EnumMember 22→21、Event 24→23…、range、selectionRange、children、detail=''）；folding 的 `start/end` 与 core 一致、Comment=1/Imports=2/无 kind 正确。
- E07 映射：severity 1..4 → Error/Warning/Information/Hint（0..3）；source/code/message/range 赋值；`data` 被忽略；新发布替换旧数组；`version < 打开文档版本` 丢弃；空数组清空；对未打开文档带诊断的发布被忽略；畸形通知不抛、不记 error。E07/E11/E12 真实 native：`张三 项目 🚀/a b ✓.jde` 的集合条目为 `UndefinedName`、Error(0)、range `(1,10)-(1,24)`、URI 原串；同 URI 的 documentSymbol/completion 可用；didClose 后集合清空到 `[]`；`untitled:Untitled-77` 得真实诊断且补全可用。
- E08：open/change/save/close → 精确 `didOpen / didChange{uri,version,contentChanges:[{text}] 无 range} / didSave{uri} / didClose`；非 jadeer 零通知；starting 时打开的文档在 ready resync 时补发 didOpen。E10/R04：initializationOptions 初值精确；越界数值钳制（debounce 99999→5000、timeout 50→1000、maxChars 0→1、enableDiagnostics 透传 false）；改 `jadeer.toolkit.cliPath`（含空格/✓）重启并传递新值；工具包三个诊断设置变化**不**重启；enabled=false 停 server 并恢复旧完成；enabled=true 再启动新 client；全程 runCheck 0。
- E13：新发布替换旧；崩溃清集合；重启后无重复 collection/provider；新 client 发布替换。E14：checkNow → didSave 通知、runCheck 0；resetService → 旧 client stop + 新 client；`jadeer.lsp.restart` 同理、disabled 时被忽略。E16：dispose 同步调用 stop 一次、重复幂等、之后不再创建 client。E17：ready `Jadeer: LSP 就绪` → publish 后 `Jadeer: 1 问题`；failed `Jadeer: LSP 不可用`，不出现 `ok`。
- B03 真实 client：argv `[SERVER_PATH,'--stdio']`、cwd=扩展根、windowsHide、shell:false、三管道、候选 A `ELECTRON_RUN_AS_NODE=1`、exe=process.execPath；stop 后 state stopped、进程消失、耗时在 2s+1s 预算内。B04：显式无效 nodePath 只尝试 1 个可执行并以含 nodePath/Node.js 信息失败；自动候选 A 失败（注入 ENOENT）→ B=`node` 成功，A 带 ELECTRON_RUN_AS_NODE、B 不带。B05：serverPath 空 → 快速 LSP_START_FAILED；不存在的 serverPath → node 早退 → 失败。B06：静默假 server，initializeTimeoutMs=350 → ~350–400 ms 后拒绝、timed out、子进程清理、状态 failed。B07：录制型假 server 消息顺序 `initialize → initialized → didOpen`，stop 尾部 `shutdown → exit`；扩展级同样前三者顺序正确。B08：enabled=false 0 factory 调用、无 [lsp] 日志、providers/4 命令仍在。B09/R08：初始化中途 stop → start 以 `LSP_STOPPED` 拒绝、无声子进程被杀、无未处理 rejection；扩展 dispose 时 pending start 迟到 resolve 不会 ready/重启。B10：候选 A 在 initialize 前退出 → 试 B 成功；两候选都立即退出 → `LSP_START_FAILED` 且 failures 两项。
- R01：有 pending 请求时崩溃 → pending 拒绝并 settle（provider 返回 `[]`）、集合立即清空、~25ms 后自动重启、新 client 收到 didOpen、新诊断替换。R02：3 次自动重启后 budget exhausted → failed、不再自动重启、本地回退、runCheck 0；手动 restart 重置预算（再崩溃仍会自动重启）。R03：手动重启旧 client stop、清诊断、didOpen 重发、新诊断替换、无重复 provider/collection。R05：真实 client stop 后进程消失、`request` 拒绝 `LSP_NOT_READY`、`notify` 返回 false、重复 stop 安全。R07：连续 3 次配置变更 → 任一时刻活跃 client ≤1（maxActive=1）、最终只有一个 ready、最后配置生效、被取代的 client 都被 stop。R09：stableWindowMs=90、maxAutoRestarts=2 时，稳定窗口内两次崩溃耗尽预算，但 ready 超过窗口后再崩溃仍能自动重启（预算恢复）。

### 4.5 SEC — 10/10 PASS
S1：所有 spawn 无 `shell:true`、都带 `shell:false` 与数组 argv；extension.js 不直接 spawn（经 client）。S2：`buildArgv` 数组输出固定、`--json` 最后、无禁用 token、绝对 entry 不以 `-` 开头。S3：直接对 `lsp/shadow.js::materialize` 验证——只复制普通 `.jde`（含大写 `.JDE`），跳过 `.git`、`node_modules`、`.txt`，Windows junction 指向外部目录时**未**复制其内容（本机 junction 创建成功，非 SKIP）；overlay 覆盖磁盘副本、保留相对结构；`../` overlay 与 entry 逃逸被 `shadow-escape` 拒绝且外部无写入；临时根在 `os.tmpdir()`/`jadeer-lsp-*`；cleanup 删除；maxFiles=1 触发 `shadow-limit` 且无残留。**（尝试 2 再次通过；该检查同时覆盖 t8 预扫描改动的安全性）** S4：`diagnostics.js`/`server.js` 均用 `fileURLToPath`；`untitled:../../evil-t5-sec4.jde` 只把 basename 放进临时目录，不在 `os.tmpdir()` 上一级或 cwd 写出任何文件，诊断仍发布到原 untitled URI、临时目录随后清理；畸形 `%ZZ` 被忽略（0 spawn、无崩溃、功能空、stderr 记录 malformed file URI）。S5：fake CLI 写 200 KiB stderr → `stderrTail` ≤ 64 KiB 且保留末尾 marker；帧/头/stdout/文档/影子上限由 A13/D15/D21/PF-I 验证。S6：生产文件无 http/https/net/tls/dgram/ws/dns require、无 fetch/WebSocket/`.listen(`；真实 native 诊断会话中 stderr 含 `diagnostics published` 日志，但不含文档正文 secret token，也不含诊断 message 文本；stdout 也不含 secret。S7：生产文件无 `eval(`、`new Function(`，所有 `require(...)` 参数均为字符串字面量。S8：一次真实 untitled 隔离检查成功后 temp 清零、native child pid 已消失。S9：只有 `lsp/shadow.js` 做文件系统写操作；所有写路径由 `os.tmpdir()`+`jadeer-lsp-` 前缀派生；`process.env` 只以整个形式出现；无 `process.env.JADEER*`、无用户 HOME/cache 引用。S10：`lsp/*.js` require 全为 Node 内置或仓库内相对模块；extension.js 额外仅 `vscode`；无 dependencies；`cwd=os.tmpdir()` 启动真实 server 完成 initialize + documentSymbol。

### 4.6 INV — 6/6 PASS
见 §1。INV-C01：旧工具包（13 个非 `lsp-*` 测试文件）`tests 109 / pass 109 / fail 0 / skipped 0`；全套 `137/137`，t4 的 5 个新测试文件仍存在（28 个新增 = 137−109）。INV-C10 native CLI 行为与原审计一致。INV-C12：仓库根无 `node_modules`、无 dependencies/lockfile；`node lsp/server.js --stdio` 直接可运行。

---

## 5. 尝试 1 的失败项与 t8 修复复核（历史记录，现已 PASS）

### T5-F1 · PF-F — 同文档取代时瞬态 2 个 native CLI（已修复并复验）

- **契约依据**：§9.7 PF-F 硬阈值"不得出现 >1 在途/同文档或发布旧版本；最终诊断在最后输入后 ≤ 10 s 到达"；§9.2 "每文档至多 1 在途"；§6.1 "任何时刻每文档至多一个 timer、一个排队或一个在途任务。新调度先取消旧的 timer/in-flight（kill child）并递增 generation"。
- **尝试 1 复现**：`node tests/lsp-independent/run.js --suite=perf --id=PF-F` → `maxActive=2`，49 次取代中 5–8 对重叠 3–14 ms（`raw/finding-PF-F.txt`、`history/attempt-1/`）。原因：旧 job abort+SIGTERM 后 `active` 只在 `await runCheck` settle 后减 1，`_pump` 看到 `active(1) < 2` 即给同文档启动新 child。
- **t8 修复**（`lsp/diagnostics.js`）：新增 `activeByUri` 每 URI 在途计数；`_pump` 只选择"该 URI 无 active job"的最早排队 job（被阻塞的 job 留在队列原位、不阻塞其它文档使用空槽）；`_jobFinished(job)` 按 URI 释放；job 在 native child close/grace settle **且** `finally` 中 temp 清理完成之后才 resolve；`stats()` 增加只读 `activeDocs`。
- **尝试 2 复验（canonical 全套）**：`native spawns=51, max in-flight=1, overlapping pairs=0, max overlap=0 ms, publishes=2, final version=51, final latency after last change=41 ms`；定向运行：`max in-flight=1, overlapping pairs=0, final latency 33 ms`。仍满足：版本单调、只发布最新、最终 ≤10 s、旧 child killed（D17 再通过）、全局并发 ≤2（PF-G 再通过：`max concurrent native children=2`）。
- **复核结论**：修复直接针对根因，无放宽阈值、无新循环/死锁迹象；`whenIdle` 仍要求 active===0 且 queue 为空（blocked job 保留在 queue，死亡 child 保持 active），shutdown/exit 语义不变（D30 再通过）。

### T5-F2 · PF-I — 4001 文件影子超限"立即中止"（已修复并复验）

- **契约依据**：§9.7 PF-I"影子上限：4001 个 `.jde` 或 >32 MiB｜立即中止并清理｜不 spawn CLI、不残留临时目录、≤ 2 s"；§6.6；§9.6 S5/S8。
- **尝试 1 复现**：`node tests/lsp-independent/run.js --suite=perf --id=PF-I` → 4001 文件场景 6023 ms（多次 5833–6361 ms）> 2000 ms；原因：逐文件复制到 4000 个后才在第 4001 个计数时抛 `shadow-limit`（`raw/finding-PF-I.txt`、`history/attempt-1/`）。
- **t8 修复**（`lsp/shadow.js`）：`materialize` 在 `mkdtemp`/任何 `readFile`/`writeFile` 之前调用只读 `scanShadowCandidates(root, limits, signal)`：readdir(withFileTypes) 遍历（跳过符号链接/junction、`.git`、`node_modules`），仅计常规 `.jde`，**遍历中**一旦 `files.length > maxFiles` 立即抛 `shadow-limit`（不 stat/不读）；计数通过后以 64 个一批 stat 累加字节并对照 `maxBytes`；overlay 的数量/UTF-8 字节先计入预算（`limits.maxFiles - overlays.length` 等）；entry/overlay 相对路径先经 `isSafeShadowRelative` 校验（拒绝绝对/盘符/`..`）；复制阶段只用预扫描清单并用实际读入字节复检；正常语义（.jde-only、overlay 覆盖、结构保留、cleanup）不变。
- **尝试 2 复验（canonical 全套）**：`4001 files: aborted in 9 ms, spawns=0, temp cleaned; >32MiB (33x1MiB): aborted in 2 ms, spawns=0, temp cleaned`；定向运行：`23 ms / 10 ms`。两例均：0 CLI spawn、发布 `[]`（带 version）、`shadow-limit` 日志、临时目录无残留。
- **复核结论**：预扫描把超限判定提前到任何写入之前，满足"立即中止"与 ≤2 s；安全边界（junction 不跟随、`../` 拒绝、overlay 预算、cleanup）在 SEC-S3/S4/S8、D10/D11/D27/D33、PF-H（200 文件影子 703 ms，仍 ≤2000 目标）中再次通过；`scanShadowCandidates` 内的边界（恰好 4000 / 超 1 字节）由 t8 新增测试覆盖并由本次全套 `lsp/tests` 178/178 再跑。

---

## 6. 性能/内存实测（尝试 2 canonical 全套；`raw/independent-results.json` 的 detail）

方法：真实 `lsp/server.js` 子进程（除注明"进程内 + 真实 native 记录"者用于观测 child 并发/在途）+ 真实 `build/Release/jadeer.exe`；Node v24.13.0；预热 3 次后取 5 次中位数（PF-A 为 3 次 spawn 预热 + 5 次新进程 initialize 往返）。RSS 由 `tasklist /FI "PID eq <pid>" /FO CSV /NH` 取 Working Set（MiB）。

| ID | 实测（尝试 2） | 目标 | 硬阈值 | 判定 |
|---|---|---|---|---|
| PF-A | 中位 **113.0 ms**（warmups 109,126,94；samples 121,114,91,113,93） | ≤300 ms | ≤1500 ms | PASS |
| PF-B | 最差中位 **18.5 ms**：completion 2.3 / hover 0.9 / definition 0.8 / documentSymbol 18.5 [2973] / folding 3.6 [2973] | ≤200 ms | ≤1000 ms | PASS |
| PF-C | 最差中位 **36.7 ms**：completion 4.2 / hover 3.1 / definition 3.0 / documentSymbol 36.7 [5000] / folding 13.7 [5000] | ≤800 ms | ≤4000 ms | PASS |
| PF-D | RSS **49.6 MiB**（3 次读数 49.6） | ≤70 MiB | ≤120 MiB | PASS |
| PF-E | 峰值 RSS **61.9 MiB**（before 50.1；12 个采样） | ≤250 MiB | ≤400 MiB | PASS |
| PF-F | **max in-flight=1，overlapping pairs=0，max overlap=0 ms**；spawns=51；publishes=2；最终版本 51；最终延迟 **41 ms**（定向 33 ms） | ≤1/文档 | 不得 >1 在途/同文档；最终 ≤10 s | **PASS** |
| PF-G | 5 文档：`max concurrent native children=2`，10 次 spawn，5 个最终发布共 **223 ms** | 2 | ≤2 且全部 ≤20 s | PASS |
| PF-H | 200 个 `.jde` 影子 + native check **703 ms**（RSS 53.3 MiB） | ≤2000 ms | ≤5000 ms | PASS |
| PF-I | 4001 files **9 ms**（定向 23 ms）；>32 MiB 33×1 MiB **2 ms**（定向 10 ms）；两例 spawns=0、cleanup=true | 立即中止并清理 | ≤2000 ms | **PASS** |
| PF-J | 2 s 空闲 spawn=0；in-process shutdown/exit 退出 0 ms；真实子进程 shutdown→exit 后退出 **5 ms** | 退出≤1 s | 退出≤2 s | PASS |
| PF-K | didSave→publish 中位 **63.0 ms**（samples 63.5,54.2,93.9,60.8,63.0） | ≤1500 ms | ≤5000 ms | PASS |
| PF-L | RSS baseline 51.0 → after 52.2 MiB，增长 **+1.2 MiB**（100 cycles） | ≤50 MiB | ≤100 MiB | PASS |

其余：`lsp/tests/run.js` 约 45 s（13 文件 178 tests）；`tests/vscode-toolkit/run.js` 约 13.1 s；独立全套约 74 s（其中 INV 重跑旧套件约 19 s）。

---

## 7. 残余限制 / 未覆盖 / SKIP（均不构成本次 FAIL）

1. **真实 VS Code GUI 未运行**：扩展集成由独立 mock VS Code API（真实枚举数值）覆盖，包括真实 client/server/native 的端到端链路与 `activate()`/`deactivate()`；t4 报告 §7 的手动步骤（F5 → 打开 sample → 补全/悬停/诊断/重启/禁用）**未在真实窗口逐步执行**。命令/配置名/标题/默认值/激活事件已由 C03 核对，扩展行为由 mock 链路覆盖。
2. **UNC 端到端 SKIP（环境）**：无 SMB 共享可测。N07 仅验证不可达 `file://server/share/proj/main.jde` 不会崩溃/不报错；未验证真实 UNC 上的 native 诊断/补全。
3. **POSIX 未执行**：仅在 Windows 10.0.26300 验证；POSIX 分支仅代码审阅。
4. **R06 组合场景**：server 侧"shutdown 时在途 native child 被 kill 且不再 publish"由 D30（fake child）验证；扩展侧"重启停旧 client、重同步、重算"由 R03/R07 与真实 stop 验证；未在一次运行中真实地让"扩展 → 真实 server → 慢 native check 进行中 → 重启"并观测 native 子进程 PID 消失。按组合证据接受，如实记为未直接观测。
5. **"机器上没有 Node"**：无法真的卸载 Node。用显式无效 `nodePath`（客户端只尝试该可执行并失败）、自动候选中 A 失败（注入 ENOENT）/B 成功、两候选都失败 → `LSP_START_FAILED`、扩展 failed → 本地回退且 runCheck 0 来覆盖"无可用 Node"的降级路径。
6. **ignored 文件无 git 基线**：见 §1；`extension.js`/`package.json`/`src/vscode/*`/`tests/vscode-toolkit/*` 不能与 HEAD 逐字节 diff。独立证据为 109 旧测试仍在且全过、137 全过、哈希前后不变。
7. **t7 文档一致性（C11）**、最终 README/docs-site 集成与全量回归属 t7 范围，本次未评。
8. **t5 交付路径的 git 状态**：`tests/lsp-independent/**` 被 `.gitignore` 的 `/tests/*` 忽略（`git check-ignore -v` 命中 `.gitignore:6:/tests/*`）；`scripts/jadeer-lsp-verification-evidence/` 未被忽略（`.txt/.json/.md` 可追踪；若写 `.log` 会被 `*.log` 忽略）。t7 需 `git add -f tests/lsp-independent` 或加 `.gitignore` 例外。
9. 验证者未改生产文件；t8 的修复是另一任务（`lsp/` 内）的改动，t5 只做复核与复验；未执行 `git add/commit`。
10. **证据时间线**：t8 修复期间运行过 `tests/lsp-independent/run.js` 并刷新了 `raw/` 下由 runner 写出的文件；尝试 1 的原始失败输出已单独归档在 `history/attempt-1/`，本报告引用的 canonical 结果为尝试 2 的最终运行。`raw/finding-PF-F.txt`/`raw/finding-PF-I.txt` 仍是尝试 1（修复前）的失败复现；尝试 2 的通过复验见 `raw/attempt2-PF-F-and-PF-I.txt` 与 `raw/filtered-results.*`。

---

## 8. 原始证据索引（`scripts/jadeer-lsp-verification-evidence/`）

| 文件 | 内容 |
|---|---|
| `raw/independent-results.txt` | 尝试 2 最终全套的逐项 PASS/FAIL 输出（171 行 + 摘要；UTF-8） |
| `raw/independent-results.json` | 尝试 2 最终全套的机器可读结果（每项 `{suite, group, id, name, status, durationMs, error, detail}`） |
| `raw/attempt2-PF-F-and-PF-I.txt` | t8 修复后 PF-F / PF-I 定向复验的控制台输出（exit 0） |
| `raw/filtered-results.json` / `.txt` | 同上定向运行的机器可读/文本结果 |
| `raw/finding-PF-F.txt` / `finding-PF-I.txt` | **尝试 1（修复前）**失败复现输出（exit 1），保留作为历史 |
| `history/attempt-1/` | 尝试 1 归档：`REPORT.md`（FAIL 版报告）、`independent-run.txt`（169/171）、`finding-PF-F.txt`、`finding-PF-I.txt` |
| `raw/worktree-evidence.json` | HEAD、status、diff、禁改范围、固定点、ignored 生产文件清单、52 文件 SHA-256（修复后最终状态） |
| `raw/t5-production-hashes.json` | 同 52 文件哈希（INV-hashes） |
| `raw/environment.txt` | 日期、Node/npm、OS、CPU、逻辑处理器、内存、PowerShell、HEAD |
| `raw/native-cli-evidence.txt` | `jadeer --version`、`check hello --json`（exit 0）、`check sema_undefined --json`（exit 4）原始输出 |
| `raw/base-lsp-tests.txt` | 尝试 2 `node lsp/tests/run.js`：13 文件 PASS，178 tests / 178 pass |
| `raw/base-vscode-toolkit-tests.txt` | 尝试 2 `node tests/vscode-toolkit/run.js`：137 tests / 137 pass |
| `raw/c01-legacy-only-109.txt` | 仅 13 个旧测试文件：109 tests / 109 pass / 0 fail / 0 skip（尝试 2） |
| `raw/c01-full-toolkit-137.txt` | 全套工具包测试（尝试 2 INV-C01 中重跑）：137 / 137 |
| `INDEX.md` | 证据索引与复现命令 |

其他参考（非 t5 产出、t8 写入）：`lsp/IMPLEMENTATION_REPORT_t8.md`（修复报告）、`lsp/tests/perf-repair.test.js`（5 个新回归测试）。

独立 harness 文件（`tests/lsp-independent/`）：`run.js`；`lib/{frames,peer,util,reference,fakeCli,fakeClient,mockVscode}.js`；`suites/{protocol,features,pos,diagnostics,extension,perf,security,invariants}.test.js`；`fixtures/{features.jde,unicode.jde,silent-server.js,recording-server.js}`。`build/lsp-verification/` 含探针/中间输出（scratch，非交付、被 git 忽略）。

复现：

```powershell
node tests/lsp-independent/run.js                      # 全套；当前应 exit 0（171/171）
node tests/lsp-independent/run.js --list               # 列出 171 个 check
node tests/lsp-independent/run.js --group=A            # 按组（A/P/POS/D/E/PERF/SEC/INV）
node tests/lsp-independent/run.js --suite=perf --id=PF-F,PF-I   # 两处历史失败点的定向复验
```

---

## 9. 给 captain / t6 / t7 的结论

- **t5 最终判定：PASS**。独立全套 171/171（exit 0）；尝试 1 的两项硬阈值失败（PF-F 同文档瞬态 2 个在途 CLI；PF-I 4001 文件影子超限中止 ~6 s）在 t8 修复后由本任务独立复验通过（PF-F：max in-flight=1、0 重叠、最终延迟 41 ms；PF-I：4001 文件 9 ms、>32 MiB 2 ms，0 spawn、temp 清理、发布 `[]`）。其余 169 项无回归。旧工具包 109/109、全套 137/137、lsp 自测 178/178、固定点 225e… 与 native CLI 行为不变，禁改范围无改动，验证者未改生产源码。
- 对 t6（GLM 5.4 审核）：可审的最终生产状态 = `HEAD ca936054…` + 工作树 `lsp/`（含 t8 修复后的 `lsp/diagnostics.js`、`lsp/shadow.js`、新 `lsp/tests/perf-repair.test.js`、`lsp/README.md`、`lsp/IMPLEMENTATION_REPORT_t8.md`）+ `docs/JADEER_LSP_CONTRACT.md`（SHA-256 `1257D024…43CA7`，未变）+ 被忽略的 `extension.js`/`package.json`/`src/vscode/*`/`tests/vscode-toolkit/*`；证据版本 = 本报告 + `history/attempt-1/` + 尝试 2 的 `raw/independent-results.*`。
- 给 t7：`tests/lsp-independent/**` 目前被 `/tests/*` 忽略，请 `git add -f` 或加 `.gitignore` 例外；`scripts/jadeer-lsp-verification-evidence/**`（含 `history/attempt-1/`）的 `.txt/.json/.md` 未被忽略可直接 add；本报告即 `tests/lsp-independent/REPORT.md`。
- 未发现：旧工具包/CLI/诊断/固定点回归、`enabled=true` 时旧 runCheck 被调用（任何状态 0 次）、写用户树/影子逃逸/shell 注入/网络访问/无上限内存增长、修复引入的并发或清理回归。所有 PASS 项与证据均可由 §3/§8 的命令与文件独立复核。
