# t5 独立验证报告 — Jadeer 最小 LSP（server + VS Code 接入）

> 验证者：verifier（t5，独立于 t2/t3/t4 实现）
> 日期：2026-12-25（Asia/Shanghai）· 完整运行 14:31:21–14:32:41 + 之前 14:29–14:31 的若干次重复/定位运行
> 环境：Windows 10.0.26300 x64 · Node v24.13.0 · npm 11.6.2 · i9-13900HX（32 逻辑处理器 / 31.7 GB）
> 候选树：`HEAD = ca936054c1c171eb3f1d27b67608ce3bf727c3af`（与契约基线相同；无新提交）
> 交付物：`tests/lsp-independent/**`（独立 harness/fixtures/本报告）、`scripts/jadeer-lsp-verification-evidence/**`（原始证据）、`build/lsp-verification/**`（scratch，git 忽略、非交付）

## 0. 结论（VERDICT）

**FAIL — t5 门禁未通过：171 项独立检查中 169 PASS / 2 FAIL。**

| 组 | 检查数 | PASS | FAIL |
|---|---|---|---|
| A 协议/生命周期/分帧（含 B01/B02） | 23 | 23 | 0 |
| P 语言功能正/负向 + POS13/POS16 功能侧 | 33 | 33 | 0 |
| POS 位置/Unicode 纯函数与功能 range | 15 | 15 | 0 |
| D 真实 native 诊断 / 项目 / 影子 / 降级 / 伪造 CLI | 38 | 38 | 0 |
| E 扩展集成 / C02–C07 / B03–B10 / R01–R09 / E01–E17 | 33 | 33 | 0 |
| PERF（PF-A…PF-L） | 13 | 11 | **2** |
| SEC（S1…S10） | 10 | 10 | 0 |
| INV（worktree / 固定点 / 旧工具包 / native CLI / C12 / 哈希） | 6 | 6 | 0 |
| **合计** | **171** | **169** | **2** |

失败项（均为契约 §9.7 的**硬阈值**，且可稳定复现）：

1. **T5-F1 / PF-F**：同一文档被新 `didChange` 取代时，旧 native child 已收到 SIGTERM 但尚未 close，新 child 已 spawn → OS 层面同文档同时存在 **2** 个 native CLI 子进程。阈值：`不得出现 >1 在途/同文档`。实测 `maxActive=2`，50 次输入中 5–8 次取代点重叠，单次重叠 3–14 ms。**未发布旧版本**、版本单调、最终版本与最终时延断言均通过（失败在 maxActive 断言）。
2. **T5-F2 / PF-I**：4001 个 `.jde` 的影子超限场景**耗时约 5.8–6.4 s**（多次运行 5833 / 6023 / 6210 / 6361 ms），超过 `≤ 2 s` 硬阈值。原因：实现先把约 4000 个文件复制到临时目录，再在第 4001 个文件计数时中止（"立即中止"未达成）。>32 MiB 场景正常（33×1 MiB → 69–108 ms 中止）。两种场景都：**0 次 CLI spawn、发布 `[]`、临时目录清理干净、无残留**。

其余全部通过；包括真实 LSP 帧、真实 `lsp/server.js` 子进程、真实 `build/Release/jadeer.exe`、真实 `lsp/client.js`、真实 `extension.js`（mock VS Code API + activate/createProviders 两条路径）、旧工具包原 109 测试、137 全套、t2/t3/t4 自测、固定点与 native CLI 不变量。详见 §4–§8。

> 按契约 §11.4："仅当全部为 PASS（允许环境 SKIP 且说明）→ 任务 completed；任何 FAIL/阻塞 → failed 并给出复现"。故 t5 任务状态为 **failed**，由 captain/t6 裁决。契约 §9.7 亦规定："若硬阈值在某机器不达标：t5 记录 FAIL 及机器信息；不得以'机器慢'直接 PASS，需 captain/t6 裁决。"

---

## 1. 候选树、工作树与不变量

原始证据：`scripts/jadeer-lsp-verification-evidence/raw/worktree-evidence.json`、`raw/t5-production-hashes.json`、`raw/environment.txt`、`raw/native-cli-evidence.txt`。

- `git rev-parse HEAD` = `ca936054c1c171eb3f1d27b67608ce3bf727c3af`（= 契约冻结基线；t5 期间无人提交）。
- `git diff --name-only` = **空**（已跟踪文件无改动）；`git status --short` 仅：
  `?? docs/JADEER_LSP_CONTRACT.md`、`?? lsp/`、`?? scripts/jadeer-lsp-verification-evidence/`。
- 禁改范围 `compiler/ runtime/ runtime-native/ runtime/crates/ build/selfhost/`：`git status --short -- <范围>` 空、`git diff --name-only -- <范围>` 空。
- 固定点（本次重新读取）：`build/selfhost/stage1.jbc` / `stage2.jbc` / `stage3.jbc` 均 **1,378,183 B** 且 SHA-256 均为
  `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`；`fixpoint.txt` 含 `fixed_point: True` 与
  `validate: stage1=valid stage2=valid stage3=valid previous_seed=valid (exit 0)`；`jadeer --version` → `jadeer 1.0.0`。
- native CLI（`--json` 行为未变）：`check hello.jde` → exit 0，stdout 单行 JSON，`ok:true`、`diagnostics:[]`、`summary{0,0,0,0}`、stderr 空；`check sema_undefined.jde` → exit 4，1 条 `UndefinedName`（`sema`，span `2:11–2:25`），stderr 空。与 t1 审计值一致。
- **哈希自证**：52 个文件（`extension.js`、`package.json`、`language-configuration.json`、`lsp/*.js`（非 tests）、`src/vscode/*.js`、`tests/vscode-toolkit/**`）的 SHA-256 在整套验证运行前后完全一致，且与运行开始时快照一致（`INV-hashes`）。验证者**未修改任何生产源码/文档/契约/固定点**；只新增了 `tests/lsp-independent/**`、`scripts/jadeer-lsp-verification-evidence/**`、`build/lsp-verification/**`。
- **基线限制（必须向 t6 说明）**：`extension.js`、`package.json`、`src/vscode/*`、`tests/vscode-toolkit/*` 在本仓库从基线起就被 `.gitignore` 忽略（`git ls-files` 为空），**不存在可 diff 的 HEAD 版本**。因此：
  - "无 compiler/runtime 改动" 由已跟踪范围的 git 证据证明；
  - 对这些 ignored 文件，独立证据是：旧工具包**恰好 109 个测试仍存在且 109/109 通过**（与 t1 审计的 109 一致）、全套 137/137、t2/t3/t4 自测原样通过、内容哈希在验证前后不变；以及 t4 报告对测试/基线调整的自述（adapter harness 强制 `lsp.enabled=false`、activate 命令数 3→4、manifest 期望扩展等）。**无法从 git 独立证明 t4 修改前后的字节级一致**——这是仓库基线限制，不是验证遗漏。

---

## 2. 独立方法与独立性声明

harness 全部为本任务新写（`tests/lsp-independent/**`），**没有 require 生产自测断言、没有复用 t2/t3/t4 的测试辅助**：

- `lib/frames.js`：独立实现的 Content-Length 编码/严格流式解析器（不复用 `lsp/jsonrpc.js`）；任何非帧字节都记录为错误。
- `lib/peer.js`：真实 `node lsp/server.js --stdio` 子进程会话（原始 stdout 字节抓取、严格解析、id/通知等待）；以及契约 §2.1 的 `createServer({stdin,stdout,stderr,spawnImpl})` 进程内接缝（仅用于 fake CLI 的确定性超时/坏输出/并发/取代测试——真实 native 场景优先用真实子进程或"记录型真实 spawn"包装）。
- `lib/reference.js`：只依据契约 §5/§7 文本重写的换算与 LSP 映射参考实现（`positionToOffset/offsetToPosition/scalarColumnToUtf16/nativeSpanToRange/fallbackRange` 与 completion/hover/definition/documentSymbol/folding/diagnostic 映射/kind 表）。语言功能期望 = 共享分析核（`src/vscode/service.js`，契约允许的语义 oracle）在同一文本上的原始输出经**独立映射**；结构/字段/范围逐项 `deepStrictEqual`，另有显式语义断言（标签、kind、range、排序、UTF-16 切词等）。
- `lib/mockVscode.js`：独立编写的 VS Code API mock（真实 VS Code 0-based 枚举数值；`CompletionItemKind.Function=2`、`SymbolKind.Function=11`、`DiagnosticSeverity.Error=0`、`FoldingRangeKind.Comment=1/Imports=2` 等），覆盖 `extension.js` 用到的 API 面。
- `lib/fakeClient.js`：可控的 LSP client 假实现（start/request/notify/stop/kill/onExit/onDiagnostics），用于扩展状态机（starting/ready/restarting/failed/预算耗尽）测试。
- `lib/fakeCli.js`：经官方 `spawnImpl` 接缝注入的 fake CLI child（EventEmitter + PassThrough）；`createRealSpawnRecorder()` 包装真实 `child_process.spawn` 记录每次 argv/cwd/env/shell/时间戳/退出/并发（用于真实 native 的 argv 审计与并发观测）。
- 真实 native：`build/Release/jadeer.exe`（`--json` 只读 stdout；任何对照用 oracle 都在独立临时目录另行运行）。
- 真实 server：所有“真实链路”检查都通过实际 `Content-Length` 帧与真实 `lsp/server.js` 子进程（或契约规定的 createServer 接缝）通信；扩展集成走真实 `lsp/client.js` → 真实 server 子进程。

验证者未改动生产代码；发现只报告，不修。

---

## 3. 命令与结果

全部在仓库根 `S:\jadeer` 执行：

```powershell
# 独立验证套件（自写 runner；逐项 PASS/FAIL；写出 raw/independent-results.{json,txt}）
node tests/lsp-independent/run.js
# → exit 1（2 FAIL）；171 checks, 169 passed, 2 failed（约 80 s）

# 单个失败项的独立复现（过滤运行；不覆盖 canonical 结果文件）
node tests/lsp-independent/run.js --suite=perf --id=PF-F   # exit 1, maxActive=2
node tests/lsp-independent/run.js --suite=perf --id=PF-I   # exit 1, 4001 files: 6023 ms

# 既有自测（验证开始时与 INV-C01 中重跑）
node lsp/tests/run.js                       # exit 0：12 files, 12 passed, 0 failed；合计 173 tests / 173 pass
node tests/vscode-toolkit/run.js            # exit 0：137 tests / 137 pass / 0 fail / 0 skipped
node --test --test-concurrency=1 tests/vscode-toolkit/<13 个旧 *.test.js>   # 109 tests / 109 pass / 0 fail
```

日志：`raw/base-lsp-tests.txt`（173/173）、`raw/base-vscode-toolkit-tests.txt`（137/137）、`raw/c01-legacy-only-109.txt`、`raw/c01-full-toolkit-137.txt`、`raw/independent-results.txt`（完整逐项输出）、`raw/independent-results.json`（机器可读，含每项耗时、error stack、detail）。

> 备注：独立 runner 被过滤参数（`--group/--id/--suite`）调用时不写 canonical `independent-results.*`，避免覆盖全套结果；控制台重定向到 `raw/finding-PF-F.txt` / `raw/finding-PF-I.txt`。

---

## 4. 测试矩阵覆盖一览（全部独立脚本）

契约 §10 的 ID 与 harness check 对应关系（括号内为独立 check id；所有组均通过，除列出的 2 项）：

### 4.1 LSP-A / BOOT（server 侧）— 23/23 PASS
A01–A18 全部覆盖（A11 非 ASCII/emoji 帧、A12 逐字节/三帧、A13 七种帧级致命错误各起新进程、A14 完整会话 stdout 逐字节严格解析、A15 12 种非法 params、A16 同 chunk 取消/迟到取消/取消 initialize、shutdown、A17 id 0/""/"abc"/大整数、A18 CL:0）；额外 A19（小写/混合头 + Content-Type）、A20（四种 doc 通知无响应）、A24（数字 `1` 与字符串 `"1"` 取消严格区分）。B01（stdio 静默 0 字节且存活）、B02（无参/`--bogus`/`--stdio --version`/多余参数 exit 2 stdout 空；`--help`；`--version` 精确 `jadeer-lsp 1.0.0\n`）。
要点：capabilities 与 §4.3 逐字段相等且无排除项；initialize 结果 id 回显；`-32002/-32600/-32601/-32602/-32603/-32700/-32800` 均实际观测；stdout 只出现帧（`parseAllStrict` 消费全部字节且流式解析 0 错误），日志只去 stderr。

### 4.2 LSP-P / LSP-N / POS — 33 + 15 PASS
P01–P21 全部覆盖；N02–N13 全部覆盖（N01 在 P12/P18：未打开/已关闭五功能均空）；POS01–POS17 全部覆盖。
- 每项语言功能均与"共享核原始结果 + 独立映射"`deepStrictEqual`；补加显式断言：顶层补全含 `if/print/read_text/helper/Widget/VERSION/main` 且 ≤300；`std.`→fs/env/async/text/num/bytes、`std.fs.`→read_text/write_text/read_bytes/write_bytes、`self.`→v/m/super；`@` 补全 label 带 `@`、`insertText` 不带 `@` 且 `insertTextFormat:2`；`from std.fs import ` 4 项、`from lib.util import ` 当前文档符号且无 std API；字符串/注释/纯空白 → `[]`；kind 表（if=14、print=3、VERSION=6、Widget=7；docSymbol function=12、class=5、trait=11、enum=10、enumMember=22、method=6、field=7、signal=24）；`sortText=sortGroup+'_'+label`（`0_keyword_if` / `2_api_print` / `3_local_helper`）；无 `textEdit/additionalTextEdits/command/data`；hover markdown+UTF-16 range；definition 只同 URI（声明自身→自身、未知/字符串/注释/导入名→null）；documentSymbol 嵌套/children/selectionRange⊂range/无 detail；folding 的 comment/imports/无 kind 且 startLine<endLine；didChange 即时生效、didClose/未打开空；非 jadeer 忽略且 0 诊断；maxDocumentChars=64 → 五功能空；越界位置钳制；emoji 行 hover `(4,16)-(4,22)`、definition `(0,5)-(0,11)`、main 结束 `4:23`（UTF-16）；功能请求 0 次 CLI spawn；乱序 id 批 + didChange 后快照正确；5200 函数文档 ≤5000；Unicode 标识符 `名字` 补全/hover/definition `(1,5)-(1,7)`。
- N：增量 change（range/rangeLength/空数组/非字符串 text）整条忽略且旧缓冲保留；未知 URI 无发布无响应；非法 UTF-8 → -32700；极大位置钳制/字符串行号 -32602；未知字段忽略 + initializationOptions 错类型回退/钳制（`getConfig()`：cliPath 空→jadeer、enableDiagnostics 'yes'→true、debounce '300'→300、timeout -5→1000、maxChars 0→1）；畸形 URI（`file:///C:/%ZZ`、`untitled:foo`、不可达 UNC、`untitled:Untitled-1`）不崩溃；注入 handler 抛错 → -32603 且不泄露内部文案，下一请求正常；同 URI 重复 didOpen 以最新 version/text 为准且只发布最新版本；一个 didChange 多个全量 change 最后生效；`id:null` → id null 正常响应，对象 id → -32600 id null；未发 initialized 直接请求可用、initialized 两次幂等；超大 didOpen 仍存储、缩小后恢复。
- POS：ASCII 全 offset 往返；CRLF `\r` 归终止符、character 永不在终止符内、offset 落 `\r`/`\n` 钳到行尾、下一行首 offset；LF/尾换行/空文档 lineCount；孤立 `\r` 为内容；单/多 astral（😀😀、𝄞、𠀀𠀀𠀀、混合）每个 +1 UTF-16；CJK BMP 与标量列一致；组合字符不合并（e+U+0301=2/2）；Tab=1/1；越界/反向/零宽/跨行；endColumn=scalar+1→UTF-16 行内容长度；`[...line].slice(0,c-1).reduce(cp.length)` 独立期望逐列对照；CRLF 文档 documentSymbol range 逐项对照；行尾/代理对中间/极大 character 请求（完成/hover/定义）与独立映射一致且不崩。

### 4.3 DIAG — 38/38 PASS（真实 native 为主）
D01–D36 全部覆盖；额外 D18b（真实 didClose 清空无 version）、D-extra1（didSave 的 `text` 字段被忽略）、D-extra2（默认 300ms 防抖真实 native 往返）。
真实 native 关键结果：
- D02 `sema_undefined.jde`：发布 1 条且**与独立 native 直跑 oracle + reference.diagnostic 逐字段相等**：range `(1,10)-(1,24)`、severity 1、code `UndefinedName`、source `jadeer-cli`、message `undefined name 'undefined_name'`、data `{phase:'sema',module:'sema_undefined'}`、键集仅 6 个、无 tags/relatedInformation/codeDescription。
- D03 emoji：native 直跑 span `2:16–2:30` → LSP `(1,16)-(1,30)`，slice 得 `undefined_name`（并断言不是 naive `15..29`）。D04 CRLF span `2:11–2:25` → `(1,10)-(1,24)`。
- D05 app/lib：`proj/app/main.jde` 的 root = `proj`；真实 spawn 记录 argv = `['check', <main>, '--sema-root', <proj>, '--json']`；native 诊断属 `lib.util` → 触发文档发布 `[]`。D06 `proj/lib/util.jde` → 发布自身 `UndefinedName (1,11)-(1,22)`（与直跑一致）。
- D07 root 矩阵（6 例）：`compiler/src/main.jde`→`compiler/src`；`compiler/fixtures/arr_methods_t7_project/main.jde`→该 fixture 目录；`proj/app/main.jde`→`proj`；无 import 无 main 的临时文件→不传 `--sema-root`（argv 恰 3 项）；app/lib 拼错 import（`main.jde` 为入口）→最近 main.jde 祖先 `temp/app`；无 main 祖先的库文件→单文件。
- D08 spawn 审计（真实 spawn 记录）：`exe` = 配置 cliPath；`shell:false`、`windowsHide:true`、`stdio:['ignore','pipe','pipe']`、`env === process.env`（不覆盖 JADEER_*）；argv[0]=`check`、末项=`--json`、无 `--diagnostics-json`/`-o`/`--`/`build`/`run`；entry 绝对且在 spawn 时是文件；有 `--sema-root` 时必在索引 2、其后的目录存在且 entry 在其下；脏缓冲场景 entry 在 `jadeer-lsp-*` 临时目录。
- D09 untitled → 临时单文件 native → 诊断发布到**原 untitled URI**，临时目录清理。D10 脏单文件：诊断反映未保存缓冲（`UndefinedName`），磁盘文件内容/文件集合/size/mtime **逐项不变**、无 `.jbc`、`jadeer-lsp-*` 无残留。D11 脏项目跨模块 overlay：改 `lib/util.jde`（不保存）→ `app/main.jde` 得 `TypeMismatch "cannot assign String to int"`，与独立 oracle（另一临时项目同内容直跑 native）逐字段相等；两文件磁盘字节与 mtime 不变。D12 干净项目走直接模式：entry=真实文件、--sema-root=真实 root、argv 无 jadeer-lsp、无临时目录/写入。D16 exit 4 合法文档正常发布且目录快照不变。
- D13/D32 防抖（fake）：didOpen 立即 1 次 spawn；5 次快速 didChange 只多 1 次；didSave 同版本立即再 spawn 一次；change 后紧跟 didSave 只 1 次（取消 pending timer）。D14 超时（checkTimeoutMs=1000）：~1.0 s kill，发布 `[]`，stderr 有 timeout，下一次检查恢复；另测子进程忽略 SIGTERM 时 ~2.5 s 宽限后 SIGKILL 强制 settle。D15 降级矩阵：exit2→usage-error、exit3→env-error、ENOENT→tool-missing、exit0 空 stdout/坏 JSON/schemaVersion2/exit4+ok=true/exit0+ok=false→invalid-output、stdout>16MiB→invalid-output 并 kill；每例均发布 `[]`、stderr 含对应 kind、服务器存活；下一次正常 doc 恢复并发布诊断。D17 取代：旧 child `killed=true`（SIGTERM），旧版本从未发布，最终只发布最新版本 2 与 `NewResult`。D18 在途 didClose：kill、清空发布**无 version**、迟到结果不发布、关闭后五功能空。D19 5 文档：`maxActive=2`（恰好用满并 ≤2）、5 次 spawn 各一次、5 个最终发布；随后 5 文档再改并关闭其 1：只新增 4 次 spawn，关闭者只收到无 version 清空、不收 v2。D20 enableDiagnostics=false：open/change/save/close 零 spawn 零 publish，功能可用。D21 超限：0 spawn、发布 `[]` 带 version、stderr `exceeds maxDocumentChars`、功能空；再超限仍 0 spawn；缩小后恢复 spawn 与功能。D22 无 file/span → `(0,0)-(0,1)`；空文档 → `(0,0)-(0,0)`；data 保留。D23 归属过滤：只留 `file=触发文档` 与无 file，其它文件丢弃（顺序保留）；全部他文件 → `[]`，从不向其它 URI 发布。D24 跨行/超长 endColumn/startLine 超 EOF 经 fake CLI 端到端与 reference 相等；反向/零宽 span 直接调用 `mapDocumentDiagnostics` 验证零宽折叠（schema 禁止反向 span 经 nativeCheck 进入，故只能对该冻结映射函数验证）。D25 warning→2、note→3（exit 0 带 warnings）、error→1。D26 对照：不带 `--sema-root` 直跑 native 得 `emit/EmitError` 无位置伪诊断；带 root 无 EmitError 且诊断在 `lib.util`。D27 零写入：含 `.git/HEAD`、`notes.txt` 与脏 overlay 的 exit-4 项目，检查前后文件集合+sha256+size+mtime 完全相等，shadow 运行于 `jadeer-lsp-*`，无 `.jbc`，无残留。D28 路径 `我的 项目 (v2)&x;y $z`：URI 百分号编码、publish uri 与 didOpen 原串相等、argv entry 为字面绝对路径、shell:false、目录快照不变。D29 Windows：`file` 用正斜杠 + 盘符小写仍归属触发文档。D30 shutdown 时有在途 child：响应 null、child 被 SIGTERM、之后 0 条 publish、exit 0。D31 缺失 cliPath：`tool-missing` → `[]` + 日志、服务器存活；换有效 cliPath 的新 server 恢复 `UndefinedName`。D33 同项目两脏文档：不同 shadow 目录（`jadeer-lsp-*` 各一）、各自诊断 module `app.main` / `util`（后者单文件，符合 §6.5 回退）、用户树不变、无残留。D34 BOM 前缀/尾随垃圾/`[]`/`42`/字符串 → invalid-output。D35 `file:'main.jde'` 相对路径按根解析归属；`other/other.jde` 与绝对外部路径丢弃。D36 无 import 但有祖先 `main.jde` → 以该祖先为 `--sema-root`。
- 所有真实/模拟诊断场景在 server 存活期间等待临时目录清零并断言无 `jadeer-lsp-*` 残留。

### 4.4 EXT / COMPAT / BOOT / RESTART — 33/33 PASS
（真实 `extension.js` 的 `createProviders` + 独立 mock；`activate` 通过临时替换 `Module._load('vscode')` 调真实导出；真实 `lsp/client.js` + 真实 server + 真实 native 的端到端用例见 E01/E01b/E07-E12。）
- C02（硬门）：enabled=true 在 **starting**（start pending）、**ready**、**restarting**（崩溃后立即）、**failed/预算耗尽** 各状态下，用 open/change/save/checkNow/resetService/配置变更触发，注入 spy 的 `activeService.diagnostics.runCheck` 计数**恒 0**；starting 五 provider 返回空且不调用本地核；failed 后本地五 provider 回退（本地核计数 >0）、格式化本地可用、诊断集合空、runCheck 仍 0、仅 1 条非模态信息提示。
- C04/C05：真实 server ready 时五 provider 全走 LSP、本地核计数 0、格式化调用本地 `format=1`；缺 serverPath、factory 抛错、无效 nodePath（无可用 Node）三条失败路径均 fail-soft → failed → 本地回退、诊断空、runCheck 0、一次提示、状态栏 `Jadeer: LSP 不可用`。
- C06：enabled=false → 不创建 client、无 `[lsp]` 日志、旧 runCheck 被调用、本地补全返回。
- C03 manifest：7 个 `jadeer.lsp.*` 的类型/默认值逐一断言（enabled true、nodePath ""、serverPath ""、enableDiagnostics true、diagnosticDebounceMs 300、checkTimeoutMs 10000、maxDocumentChars 400000）；旧 6 项配置末变；无 `jadeer.lsp.cliPath`；4 命令与标题（含 `Jadeer: Restart LSP Server`）；version 0.11.0、`main:./extension.js`、`activationEvents:["onLanguage:jadeer"]`、`engines.vscode ^1.80.0`；无 dependencies/devDependencies/lockfile；package/extension/client/server 均无 `vscode-languageclient`；`lsp/client.js` 不 require `vscode`。
- E01/E01b：providers 5 语言 + 2 格式化各 1、4 命令、1 个 diagnostic collection；`activate()`（mock vscode）真实启动 server 到 ready，经处于激活态的扩展调用真实 server 的 documentSymbol 得到 `helper` 等；`deactivate()` 同步 dispose 通道、重复安全、之后 command 不抛。
- E02–E06 真实链路：completion labels 顺序与独立映射一致；`print.kind === CompletionItemKind.Function (2)`（LSP Function 3）、`if.kind === Keyword (13)`；detail/MarkdownString/SnippetString `print(${1:value})`/sortText/filterText/无 range；hover 的 MarkdownString 值与独立期望相等、Range 逐字段相等，空白行/字符串内 → undefined；definition 为 `Location(Uri, Range)` 且 URI 原样、range 为声明 nameRange；documentSymbol 与独立树逐节点（name/kind 按名字映射：Function 12→11、Class 5→4、EnumMember 22→21、Event 24→23…、range、selectionRange、children、detail=''）；folding 的 `start/end` 与 core 一致、Comment=1/Imports=2/无 kind 正确。
- E07 映射：severity 1..4 → Error/Warning/Information/Hint（0..3）；source/code/message/range 赋值；`data` 被忽略；新发布替换旧数组；`version < 打开文档版本` 丢弃；空数组清空；对未打开文档带诊断的发布被忽略；畸形通知不抛、不记 error。E07/E11/E12 真实 native：`张三 项目 🚀/a b ✓.jde` 的集合条目为 `UndefinedName`、Error(0)、range `(1,10)-(1,24)`、URI 原串；同 URI 的 documentSymbol/completion 可用；didClose 后集合被清空到 `[]`；`untitled:Untitled-77` 得真实诊断（uri 为 untitled 原串）且补全可用。
- E08：open/change/save/close → 精确 `didOpen / didChange{uri,version,contentChanges:[{text}] 无 range} / didSave{uri} / didClose`；非 jadeer 零通知；starting 时打开的文档在 ready resync 时补发 didOpen。E10/R04：initializationOptions 初值精确；越界数值被钳制（debounce 99999→5000、timeout 50→1000、maxChars 0→1、enableDiagnostics 透传 false）；改 `jadeer.toolkit.cliPath`（含空格/✓）重启并传递新值；工具包三个诊断设置变化**不**重启；enabled=false 停 server 并恢复旧完成；enabled=true 再启动新 client；全程 runCheck 0。
- E13：新发布替换旧；崩溃清集合；重启后无重复 collection/provider；新 client 发布替换。E14：checkNow → didSave 通知、runCheck 0；resetService → 旧 client stop + 新 client；`jadeer.lsp.restart` 同理、disabled 时被忽略。E16：dispose 同步调用 stop 一次、重复幂等、之后不再创建 client。E17：ready `Jadeer: LSP 就绪` → publish 后 `Jadeer: 1 问题`；failed `Jadeer: LSP 不可用`，不出现 `ok`。
- B03 真实 client：argv `[SERVER_PATH,'--stdio']`、cwd=扩展根、windowsHide、shell:false、三管道、候选 A `ELECTRON_RUN_AS_NODE=1`、exe=process.execPath；stop 后 state stopped、进程消失、耗时在 2s+1s 预算内。B04：显式无效 nodePath 只尝试 1 个可执行并以含 nodePath/Node.js 信息失败；自动候选 A 失败（注入 ENOENT）→ B=`node` 成功，A 带 ELECTRON_RUN_AS_NODE、B 不带。B05：serverPath 空 → 快速 LSP_START_FAILED；不存在的 serverPath → node 早退 → 失败。B06：静默假 server，initializeTimeoutMs=350 → ~350–400 ms 后拒绝、消息 timed out、子进程被清理、状态 failed。B07：录制型假 server 的消息顺序 `initialize → initialized → didOpen`，stop 尾部 `shutdown → exit`；扩展级同样前三者顺序正确。B08：enabled=false 0 factory 调用、无 [lsp] 日志、providers/4 命令仍在。B09/R08：初始化中途 stop → start 以 `LSP_STOPPED` 拒绝、无声子进程被杀、无未处理 rejection；扩展 dispose 时 pending start 迟到 resolve 不会 ready/重启。B10：候选 A 在 initialize 前退出 → 试 B 成功；两候选都立即退出 → `LSP_START_FAILED` 且 failures 两项。
- R01：有 pending 请求时崩溃 → pending 拒绝并 settle（provider 返回 `[]`）、集合立即清空、~25ms 后自动重启、新 client 收到 didOpen、新诊断替换。R02：3 次自动重启后 budget exhausted → failed、不再自动重启（等待后 client 数不变）、本地回退、runCheck 0；手动 restart 重置预算（再崩溃仍会自动重启）。R03：手动重启旧 client stop、清诊断、didOpen 重发、新诊断替换、无重复 provider/collection。R05：真实 client stop 后进程消失、`request` 拒绝 `LSP_NOT_READY`、`notify` 返回 false、重复 stop 安全。R07：连续 3 次配置变更 → 任一时刻活跃 client ≤1（maxActive=1）、最终只有一个 ready、最后配置生效、被取代的 client 都被 stop。R09：stableWindowMs=90、maxAutoRestarts=2 时，稳定窗口内两次崩溃耗尽预算，但 ready 超过窗口后再崩溃仍能自动重启（预算恢复）。
- C01/C08/C09/C10/C12 见 §1 与 §5。

### 4.5 SEC — 10/10 PASS
S1：所有 spawn 无 `shell:true`、都带 `shell:false` 与数组 argv；extension.js 不直接 spawn（经 client）。S2：`buildArgv` 数组输出固定、`--json` 最后、无禁用 token、绝对 entry 不以 `-` 开头。S3：直接对 `lsp/shadow.js::materialize` 验证——只复制普通 `.jde`（含大写 `.JDE`），跳过 `.git`、`node_modules`、`.txt`，Windows junction 指向外部目录时**未**复制其内容（本机 junction 创建成功，非 SKIP）；overlay 覆盖磁盘副本、保留相对结构；`../` overlay 与 entry 逃逸被 `shadow-escape` 拒绝且外部无写入；临时根在 `os.tmpdir()`/`jadeer-lsp-*`；cleanup 删除；maxFiles=1 触发 `shadow-limit` 且无残留。S4：`diagnostics.js`/`server.js` 均用 `fileURLToPath`；`untitled:../../evil-t5-sec4.jde` 只把 **basename** 放进临时目录，不在 `os.tmpdir()` 上一级或 cwd 写出任何文件（`fs.existsSync` 断言），诊断仍发布到原 untitled URI、临时目录随后清理；畸形 `%ZZ` 被忽略（0 spawn、无崩溃、功能空、stderr 记录 malformed file URI）。S5：fake CLI 写 200 KiB stderr → `stderrTail` ≤ 64 KiB 且保留末尾 marker；帧/头/stdout/文档/影子上限由 A13/D15/D21/PF-I 各自验证。S6：生产文件无 http/https/net/tls/dgram/ws/dns require、无 fetch/WebSocket/`.listen(`；真实 native 诊断会话中 stderr 含 `diagnostics published` 日志，但**不含**文档正文里的唯一 secret token，也不含诊断 message 文本；stdout 也不含 secret。S7：生产文件无 `eval(`、`new Function(`，所有 `require(...)` 参数均为字符串字面量。S8：一次真实 untitled 隔离检查成功后 temp 清零、native child pid 已消失。S9：只有 `lsp/shadow.js` 做文件系统写操作；所有写路径均由 `os.tmpdir()`+`jadeer-lsp-` 前缀派生；生产代码中 `process.env` 只以整个 `process.env` 形式出现（继承给 CLI/候选环境），无 `process.env.JADEER*` 读写、无用户 HOME/cache 路径引用。S10：`lsp/*.js` 的 require 全为 Node 内置或仓库内相对模块；extension.js 额外仅 `vscode`（宿主提供）；无 dependencies；以 `cwd=os.tmpdir()` 启动真实 server 并完成 initialize + documentSymbol，证明零安装、cwd 无关。

### 4.6 INV — 6/6 PASS
见 §1。INV-C01：旧工具包（去掉 `lsp-*.test.js` 的 13 个旧测试文件）`tests 109 / pass 109 / fail 0 / skipped 0`；全套 `137/137`，t4 的 5 个新测试文件仍存在（28 个新增 = 137−109）。INV-C10 native CLI 行为与原审计一致。INV-C12：仓库根无 `node_modules`、无 dependencies/lockfile；`node lsp/server.js --stdio` 直接可运行。

---

## 5. 失败项详情（blocking findings）

### T5-F1 · PF-F — 同文档取代时瞬态 2 个 native CLI（硬阈值 FAIL）

- **契约依据**：§9.7 PF-F 硬阈值"不得出现 >1 在途/同文档或发布旧版本；最终诊断在最后输入后 ≤ 10 s 到达"；目标列"≤ 1/文档"；§9.2 "每文档至多 1 在途"；§6.1 "任何时刻每文档至多一个 timer、一个排队或一个在途任务。新调度先取消旧的 timer/in-flight（kill child）并递增 generation"。
- **复现**：
  ```powershell
  node tests/lsp-independent/run.js --suite=perf --id=PF-F
  ```
  - 输入：真实 `lsp/server.js`（进程内 createServer + 记录型**真实** spawn）、真实 `build/Release/jadeer.exe`；`diagnosticDebounceMs=0`；一个文件系统上不存在的虚拟文档；`didOpen` 后等待 v1 发布；然后 50 次 `didChange`（每次间隔 20 ms，正文加一行注释）；daemon 并发上限 2。
  - 期望：同文档任一时刻在途 native child ≤ 1；版本单调且只发布最新；最后一次输入后 ≤10 s 得到最终发布。
  - 实际（canonical 全套运行，`raw/independent-results.json`）：`maxActive=2`，`overlapping pairs=5`：`[{"prev":22,"cur":23,"overlapMs":13},{"prev":27,"cur":28,"overlapMs":11},{"prev":32,"cur":33,"overlapMs":4},{"prev":37,"cur":38,"overlapMs":5},{"prev":49,"cur":50,"overlapMs":5}]`，`maxOverlapMs=13`。此前多次运行也观测到 2（重叠 4–14 ms，5–8 对 / 49 次取代）。
  - 已通过的相邻断言（同一测试内先于失败断言执行）：最终发布延迟 ≤10 s、发布版本单调不降、最终版本 = 51。被取代的旧 child 确实 `killed=true` 且收到 `SIGTERM`。**未发布旧版本**。
- **机制定位（只读观察）**：`lsp/diagnostics.js` `_cancelState()`（约 259–272 行）对旧 job 调 `controller.abort()` 并清 `st.job`，但 `this.active` 只在 `_jobFinished()`（约 312–317 行）——即 `_runJob()` 中 `await this.runCheck(...)`（约 358 行）真正 settle 之后——才减 1。`nativeCheck.js` 的 abort 路径（约 334–342 行）在 `kill('SIGTERM')` 后要等 child `close`（或 1.5 s grace）才 resolve。于是 `_startJob → _pump()` 看到 `active(1) < 2` 就启动新 job，旧 child 仍在退出过程中 → 同文档 2 个 CLI 共存一小段时间。全局并发仍 ≤2（PF-G PASS）、旧版本不外泄（D17 PASS）。
- **影响**：短时资源超限（每文档多一个正在退出的 CLI）；不影响诊断正确性、不写用户树、不无限循环。按硬阈值字面判 FAIL；若把"在途"定义为"未取消的逻辑 job"则可判 PASS——**需要 captain/t6 裁决**（修实现或加 errata 明确"在途"口径）。
- **建议修复（t2 范围，验证者未改）**：在旧 child 真正 settle 前，不允许同一文档的下一个 job 进入 spawn（例如每文档保留 `dyingChild`/promise，`_runJob` 在 `runCheck` 前 await 它；或 `_pump` 跳过仍有已取消但未 close 的 child 的文档；或把 `active` 槽位保留到旧 child close）。须保持全局 ≤2 与最终 ≤10 s。
- **证据**：`raw/finding-PF-F.txt`、`raw/independent-results.json`（PF-F 的 error 与 detail=null/failed）。

### T5-F2 · PF-I — 4001 文件影子超限不是"立即中止"：约 6 s > 2 s 硬阈值

- **契约依据**：§9.7 PF-I"影子上限：4001 个 `.jde` 或 >32 MiB（单测可注入更小 limits）｜立即中止并清理｜不 spawn CLI、不残留临时目录、≤ 2 s"；§6.6 超限 → 中止并清理（只复制 `.jde`、有界）；§9.6 S5/S8。
- **复现**：
  ```powershell
  node tests/lsp-independent/run.js --suite=perf --id=PF-I
  ```
  - 输入：进程内真实 `lsp/server.js` + 记录型真实 spawn；临时项目根含 `main.jde`（`from lib.util import helper`）、`lib/util.jde` 与 `m/` 下 **4001** 个 `.jde`（合计 4003 个 `.jde`）；`didOpen` 的 main 文本与磁盘不同（强制影子）；启诊断；测量 didOpen → publishDiagnostics 的时间；`rec.calls` 统计 CLI spawn。
  - 期望：超限立即中止（≤2 s），0 spawn，发布 `[]`，temp 清理。
  - 实际（canonical 全套运行）：`[{"case":"4001 files","ms":6023,"spawns":0,"cleanup":true},{"case":">32MiB (33x1MiB)","ms":108,"spawns":0,"cleanup":true}]`；多次运行 4001 文件 = 5833 / 6023 / 6210 / 6361 ms（稳定 >2 s）；>32 MiB 场景 69–108 ms（PASS）。两场景 0 spawn、`[]`、`shadow-limit` 日志存在、临时目录清理干净（`baseline + waitUntil` 断言通过）。
- **机制定位（只读观察）**：`lsp/shadow.js::materialize()`（约 173–224 行）在遍历中逐文件 `counter.files += 1; counter.bytes += st.size` 后才与 limits 比较（约 203–207 行），比较在读取/写入该文件之前，但**之前的 4000 个文件已经逐个 `readFile`+`mkdir`+`writeFile`**（约 213–219 行）；第 4001 个才抛出 `shadow-limit` → 总耗时 ≈ 复制 4000 个文件的 I/O（本机约 6 s）。这满足"有界/不 spawn/清理"，但不满足"立即中止 ≤2 s"。
- **影响**：超限项目会占用诊断调度约 6 s（仍会清空诊断、不 spawn、不写用户树、清理临时目录）；不是正确性/安全问题。>32 MiB 路径在字节超限时很快中止，说明问题只在**按文件数**的上限判定顺序。
- **建议修复（t2 范围，验证者未改）**：先做只读预扫描（统计候选 `.jde` 常规文件数量与总字节，跳过目录/链接与 `.git/node_modules`），一旦发现将超过 `MAX_SHADOW_FILES`/`MAX_SHADOW_BYTES` 就在**任何复制之前**抛 `shadow-limit`；或把逐文件"计数-比较"提前到遍历/复制之前。
- **裁决提示**：契约 §9.7 允许"单测可注入更小 limits"；t2 自测可能用注入小 limits 在 <2 s 内通过，但 t5 按契约字面用真实 4001 文件树测得 FAIL。是否把 2 s 阈值的适用场景限定为小 limits 注入，或要求真实 4001 树也 ≤2 s，请 captain/t6 明确。

---

## 6. 性能/内存实测（canonical 全套运行；`raw/independent-results.json` 的 detail）

方法：真实 `lsp/server.js` 子进程（除注明"进程内 + 真实 native 记录"者用于观测 child 并发/在途）+ 真实 `build/Release/jadeer.exe`；Node v24.13.0；预热 3 次后取 5 次中位数（PF-A 为 3 次 spawn 预热 + 5 次新进程 initialize 往返）。RSS 由 `tasklist /FI "PID eq <pid>" /FO CSV /NH` 取 Working Set（MiB）。

| ID | 实测 | 目标 | 硬阈值 | 判定 |
|---|---|---|---|---|
| PF-A | 中位 **107.0 ms**（warmups 114,95,109；samples 124,106,107,128,92） | ≤300 ms | ≤1500 ms | PASS |
| PF-B | 最差中位 **18.9 ms**：completion 2.4 / hover 0.8 / definition 0.8 / documentSymbol 18.9 [2973] / folding 5.7 [2973] | ≤200 ms | ≤1000 ms | PASS |
| PF-C | 最差中位 **36.1 ms**：completion 3.5 / hover 3.2 / definition 2.9 / documentSymbol 36.1 [5000] / folding 14.9 [5000] | ≤800 ms | ≤4000 ms | PASS |
| PF-D | RSS **49.1 MiB**（3 次读数 49.1,49.1,49.1） | ≤70 MiB | ≤120 MiB | PASS |
| PF-E | 峰值 RSS **61.8 MiB**（before 50.1；12 个采样） | ≤250 MiB | ≤400 MiB | PASS |
| PF-F | **maxActive=2**，5 对重叠（4–13 ms）；最终版本 51、版本单调、最终延迟断言通过 | ≤1/文档 | 不得 >1 在途/同文档 | **FAIL** |
| PF-G | 5 文档：`max concurrent native children=2`，10 次 spawn，5 个最终发布共 **217 ms** | 2 | ≤2 且全部 ≤20 s | PASS |
| PF-H | 200 个 `.jde` 影子 + native check **750 ms**（RSS 53.3 MiB） | ≤2000 ms | ≤5000 ms | PASS |
| PF-I | 4001 files **6023 ms（FAIL）**；>32 MiB 33×1 MiB **108 ms**；两例 spawns=0、cleanup=true | 立即中止并清理 | ≤2000 ms | **FAIL** |
| PF-J | 2 s 空闲 spawn=0；in-process shutdown/exit 退出 0 ms；真实子进程 shutdown→exit 后退出 **8 ms** | 退出≤1 s | 退出≤2 s | PASS |
| PF-K | didSave→publish 中位 **61.0 ms**（samples 56.9,61.0,65.3,54.5,74.6） | ≤1500 ms | ≤5000 ms | PASS |
| PF-L | RSS baseline 52.4 → after 52.5 MiB，增长 **+0.1 MiB**（100 cycles） | ≤50 MiB | ≤100 MiB | PASS |

其余实测（非 PF 表但对性能有关）：`lsp/tests/run.js` 约 35.8 s（验证开始时的基线运行）；`tests/vscode-toolkit/run.js` 约 13.6 s；独立全套约 80 s（其中 INV 重跑旧套件约 19 s）。

---

## 7. 残余限制 / 未覆盖 / SKIP（均不构成本次 FAIL）

1. **真实 VS Code GUI 未运行**：扩展集成由独立 mock VS Code API（真实枚举数值）覆盖，包括真实 client/server/native 的端到端链路与 `activate()`/`deactivate()`；t4 报告 §7 的手动步骤（F5 → 打开 sample → 补全/悬停/诊断/重启/禁用）**未在真实窗口逐步执行**（本环境无交互式 GUI 自动化）。手动步骤可复现性依据：命令/配置名/标题/默认值/激活事件已由 C03 核对，扩展行为由 mock 链路覆盖。
2. **UNC 端到端 SKIP（环境）**：无 SMB 共享可测。N07 仅验证了不可达 `file://server/share/proj/main.jde` 不会崩溃/不报错（在 Windows 上该 URI 被接受为路径，feature 返回合法空形状）；未验证真实 UNC 上的 native 诊断/补全。
3. **POSIX 未执行**：本次仅在 Windows 10.0.26300 验证；POSIX 分支（大小写精确比较、`ps -o rss=`、`/` 路径）仅代码审阅，无实机结果。
4. **R06 组合场景**：server 侧"shutdown 时在途 native child 被 kill 且不再 publish"由 D30（fake child）验证；扩展侧"重启停旧 client、重同步、重算"由 R03/R07 与真实 stop 验证；**未**在一次运行中真实地让"扩展 → 真实 server → 慢 native check 进行中 → 重启"并观测 native 子进程 PID 消失（native 单文件检查约 50 ms，窗口极短且跨进程无法用 spawnImpl 记录）。按组合证据接受，但如实记为未直接观测。
5. **"机器上没有 Node"**：无法真的卸载 Node。用显式无效 `nodePath`（客户端只尝试该可执行并失败）、自动候选中 A 失败（注入 ENOENT）/B 成功、两候选都失败 → `LSP_START_FAILED`、扩展 failed → 本地回退且 runCheck 0 来覆盖"无可用 Node"的降级路径。
6. **ignored 文件无 git 基线**：见 §1；`extension.js`/`package.json`/`src/vscode/*`/`tests/vscode-toolkit/*` 不能与 HEAD 逐字节 diff。独立证据为 109 旧测试仍在且全过、137 全过、哈希前后不变。
7. **t7 文档一致性（C11）**、最终 README/docs-site 集成与全量回归属 t7 范围，本次未评。
8. **t5 交付路径的 git 状态**：`tests/lsp-independent/**` 被 `.gitignore` 的 `/tests/*` 忽略（`git check-ignore -v` 命中 `.gitignore:6:/tests/*`）；`scripts/jadeer-lsp-verification-evidence/` 未被忽略（其中 `.txt/.json` 可追踪；若写 `.log` 会被 `*.log` 忽略）。t7 需 `git add -f tests/lsp-independent` 或加 `.gitignore` 例外（captain 已知，architect 负责）。
9. 验证者未改任何生产文件；未执行 `git add/commit`。

---

## 8. 原始证据索引（`scripts/jadeer-lsp-verification-evidence/raw/`）

| 文件 | 内容 |
|---|---|
| `independent-results.txt` | 最终全套运行的完整 PASS/FAIL 逐项输出（171 行 + 摘要；Node runner 直接写，UTF-8） |
| `independent-results.json` | 机器可读：每组每项 `{suite, group, id, name, status, durationMs, error, detail}`；含 2 个 FAIL 的完整 stack 与实测值 |
| `finding-PF-F.txt` / `finding-PF-I.txt` | 两个失败项各自过滤运行的复现输出（exit 1） |
| `worktree-evidence.json` | HEAD、status（short + untracked 统计）、diff、禁改范围、固定点文件/哈希、ignored 生产文件清单、52 个文件 SHA-256 快照、说明 |
| `t5-production-hashes.json` | 同一 52 文件哈希（INV-hashes 写入） |
| `environment.txt` | 日期、Node/npm、OS、CPU、逻辑处理器、内存、PowerShell、HEAD |
| `native-cli-evidence.txt` | `jadeer --version`、`check hello --json`（exit 0）、`check sema_undefined --json`（exit 4）的原始 stdout/exit |
| `base-lsp-tests.txt` | 验证开始时 `node lsp/tests/run.js`：12 文件 PASS，合计 173 tests / 173 pass（UTF-8 已归一） |
| `base-vscode-toolkit-tests.txt` | 验证开始时 `node tests/vscode-toolkit/run.js`：137/137 pass |
| `c01-legacy-only-109.txt` | 仅 13 个旧测试文件的 `node --test --test-concurrency=1`：109 tests / 109 pass / 0 fail / 0 skip |
| `c01-full-toolkit-137.txt` | 全套工具包测试（INV-C01 中重跑）：137 tests / 137 pass |

独立 harness 文件（`tests/lsp-independent/`）：`run.js`；`lib/{frames,peer,util,reference,fakeCli,fakeClient,mockVscode}.js`；`suites/{protocol,features,pos,diagnostics,extension,perf,security,invariants}.test.js`（`.test.js` 后缀是历史命名，runner 用自有注册器，不依赖 node:test）；`fixtures/{features.jde,unicode.jde,silent-server.js,recording-server.js}`。`build/lsp-verification/` 含探针/中间输出（scratch，非交付、被 git 忽略）。

复现：

```powershell
node tests/lsp-independent/run.js                      # 全套；当前应 exit 1（2 FAIL）
node tests/lsp-independent/run.js --list               # 列出 171 个 check
node tests/lsp-independent/run.js --group=A            # 按组（A/P/POS/D/E/PERF/SEC/INV）
node tests/lsp-independent/run.js --suite=perf --id=PF-F
node tests/lsp-independent/run.js --suite=perf --id=PF-I
```

---

## 9. 给 captain / t6 / t7 的结论

- **t5 判定：FAIL（门禁未过）**。不是因为协议、功能、诊断、扩展、兼容或安全问题——这些全部 PASS（169 项），而是两条契约 §9.7 的硬阈值：PF-F 同文档瞬态 2 个在途 CLI（逻辑 job 已取消、旧 child 已 SIGTERM，仅 close 前重叠 3–14 ms），PF-I 4001 文件影子超限中止耗时 ~6 s（>2 s；原因是已复制 4000 文件才判定超限）。两条都带稳定复现、原始日志与代码定位。
- 请 captain 决定：(a) 让 t2 在 `lsp/` 内按 §5 建议修复 PF-F/PF-I 后由 t5 复验这两项（其余 169 项已 PASS，可只重跑受影响组）；或 (b) 由 t6/契约明确"在途"口径或 PF-I 阈值适用场景（errata），再据此判定。在裁决前 **t5 状态为 failed**，与契约 §11.4 一致。
- 若修复/裁决后需快速复验：`node tests/lsp-independent/run.js`（约 80 s）或 `--suite=perf --id=PF-F,PF-I`（约 15 s）；修复后 canonical `independent-results.json` 应为 171/171 PASS、exit 0。
- 给 t7：`tests/lsp-independent/**` 目前被 `/tests/*` 忽略，请 `git add -f` 或加 `.gitignore` 例外；`scripts/jadeer-lsp-verification-evidence/raw/` 的 `.txt/.json` 未被忽略可直接 add；本报告即 `tests/lsp-independent/REPORT.md`。
- 未发现：旧工具包/CLI/诊断/固定点回归、`enabled=true` 时旧 runCheck 被调用（任何状态 0 次）、写用户树/影子逃逸/shell 注入/网络访问/无上限内存增长。所有 PASS 项与其证据均可由上面的命令与文件独立复核。
