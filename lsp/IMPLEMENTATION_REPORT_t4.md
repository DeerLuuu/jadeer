# t4 实现报告 — VS Code 工具包接入最小 LSP 客户端

> 任务：t4（vscode-dev）· attempt `81dc7171-d44c-4cbe-b709-fb7c54f362c3`
> 契约：`docs/JADEER_LSP_CONTRACT.md` v1.0（FROZEN）§2.4、§3.3、§8、§10.6–§10.9、§11.3
> 依赖：t1（契约）、t2（server 核心）、t3（语言功能）的交付物；本任务**只改** inScope 文件
> （`extension.js`、`package.json`、`lsp/`、`tests/`；`language-configuration.json` 未改）。
> 环境：Windows x64、Node v24.13.0、`build/Release/jadeer.exe`（74,752 B）存在且用于真实链路测试。

## 1. 结论

`jadeer.lsp.enabled=true`（默认）时，VS Code 工具包内置一个零依赖的最小 stdio JSON-RPC LSP 客户端
（`lsp/client.js`，复用 `lsp/jsonrpc.js` 的编解码），由 `extension.js` 管理生命周期：

- 启动 `node <serverPath> --stdio`（cwd = 扩展根、`shell:false`、`windowsHide:true`、三条独立管道）；
  自动 Node 候选 A = `process.execPath` + `ELECTRON_RUN_AS_NODE=1`，失败才尝试候选 B = PATH 上的 `node`；
  显式 `jadeer.lsp.nodePath` 只使用该可执行文件。
- initialize（10 s 超时）→ `initialized` → 对当前所有打开的 jadeer 文档补发 `didOpen` → ready；
  运行期转发 didOpen/didChange(Full)/didSave/didClose 与 `$/cancelRequest`；
  shutdown（≤2 s）→ exit → 等退出 ≤1 s → SIGTERM/SIGKILL 兜底。
- `textDocument/publishDiagnostics` 映射进**唯一**的 `jadeer` DiagnosticCollection；
  completion/hover/definition/documentSymbol/foldingRange 五个 provider 经客户端请求并映射为 VS Code 类型。
- enabled=true 时旧 `activeService.diagnostics.runCheck` 路径在**任何状态**都不被调用（多次硬门控），
  本地语言 provider 仅在 `failed` 时回退；格式化始终本地。
- 崩溃（仅已 ready 的连接）→ 清空诊断、拒绝 pending、~1 s 后自动重启，滚动窗口内最多 3 次自动尝试，
  仍失败 → `failed`（本地语言功能回退、诊断保持为空、至多一次非模态提示）；手动 `jadeer.lsp.restart`
  重置预算并立即重启。
- enabled=false 时**不创建 client、不 spawn、不解析 node/server 路径**，旧工具箱行为保持。
- 新增 `jadeer.lsp.*` 7 项配置与 `jadeer.lsp.restart` 命令，版本 0.11.0；无 dependencies/devDependencies，
  不使用 `vscode-languageclient`；`engines.vscode` 保持 `^1.80.0`，`activationEvents` 保持 `["onLanguage:jadeer"]`。

**验证：`node tests/vscode-toolkit/run.js` → 137 tests / 137 pass / 0 fail / 0 skip，exit 0（约 13.2 s）；
`node lsp/tests/run.js` → 12 files / 12 PASS，exit 0（未回归 t2/t3）。**
其中原有 109 个测试仍为 109 个并全部通过（见 §6 对两个旧测试文件的最小适配说明），
新增 `lsp-*.test.js` 共 28 个测试。out-of-scope 目录（`src/vscode`、`compiler`、`runtime*`、`docs`、
`README.md`、`docs-site`）`git diff --name-only` 为空。

## 2. 改动文件（workspace-relative POSIX）

| 路径 | 类型 | 内容 |
|---|---|---|
| `extension.js` | 改 | LSP 配置读取/归一化、客户端生命周期、文档同步、诊断桥、五 provider 包装与映射、命令门控、状态栏、失败提示、`getLspConfig` 注入 |
| `package.json` | 改 | version 0.11.0；新增 7 个 `jadeer.lsp.*`；新增 `jadeer.lsp.restart`；描述含 LSP；旧 5 个配置项保留、描述更新（旧诊断项标注仅 enabled=false 生效 + F1/F2 警示）；无 dependencies |
| `lsp/client.js` | 新 | 扩展侧最小 LSP 客户端（§2.4）：spawn/分帧/请求/通知/取消/握手/超时/停止/崩溃回调/stderr 转发；不 require `vscode` |
| `lsp/IMPLEMENTATION_REPORT_t4.md` | 新 | 本报告 |
| `tests/vscode-toolkit/run.js` | 改 | 子进程 Node 测试加 `--test-concurrency=1`（原因见 §6.3；不改任何断言） |
| `tests/vscode-toolkit/mock-vscode.js` | 改 | 新增 `Uri.parse/file`（mock 原先没有 `vscode.Uri`，LSP 映射需要）；`parseUri` 导出；其余不变 |
| `tests/vscode-toolkit/adapter.test.js` | 改 | 测试 harness 默认把 `lsp.enabled` 置 false（旧 109 测试因此继续走 legacy 分支）；activate 测试显式关闭 LSP；命令数断言 3→4（新增契约命令） |
| `tests/vscode-toolkit/manifest.test.js` | 改 | SETTINGS 期望表加入 7 个 `jadeer.lsp.*`；COMMANDS 加入 `jadeer.lsp.restart`（4 个）；version 0.11.0；原有旧配置/命令/标题/依赖断言全部保留 |
| `tests/vscode-toolkit/lsp-helpers.js` | 新 | 测试 harness（mock vscode + createProviders + runCheck spy）、可控 `FakeLspClient`、waitFor 等 |
| `tests/vscode-toolkit/fixtures/lsp-fake-server.js` | 新 | 仅测试用的可控假 LSP server（normal/silent/exit-immediately/slow/crash-after-ready/stderr 模式 + JSONL 消息记录；独立于生产 jsonrpc） |
| `tests/vscode-toolkit/lsp-client.test.js` | 新 | 客户端 BOOT/取消/超时/崩溃/停止等 10 个测试 |
| `tests/vscode-toolkit/lsp-extension.test.js` | 新 | mock-vscode + 真实 server 的 E01–E10 与 C02/C04/C05 共 7 个测试 |
| `tests/vscode-toolkit/lsp-restart.test.js` | 新 | 假 client 驱动的 R01–R09/B06 重启预算与生命周期 5 个测试 |
| `tests/vscode-toolkit/lsp-native.test.js` | 新 | 真实 native CLI 全链路（脏缓冲影子诊断/零写入/E11 URI/E12 untitled）3 个测试 |
| `tests/vscode-toolkit/lsp-activate.test.js` | 新 | 经 mock `vscode` 的 activate/deactivate 3 个测试（真实 client factory 以进程内假实现替换） |

未改：`language-configuration.json`、`src/vscode/*`、`lsp/` 下 t2/t3 的生产文件（server/jsonrpc/features/...）、
`lsp/tests/*`、`docs/`、`README.md`、`docs-site/`、`compiler/`、`runtime*`、`build/selfhost/`。

> 注意：本仓库的 `.gitignore` 从基线起就忽略了 `/extension.js`、`/package.json`、`/tests/*`、
> `/language-configuration.json`。因此 `git status` 只显示 `lsp/` 与既有 `docs/JADEER_LSP_CONTRACT.md`；
> t7 若要提交这些文件需 `git add -f`，`git diff` 对它们没有输出并不表示未改动（已由测试与文件内容证明）。

## 3. 客户端 `lsp/client.js`（§2.4）

零第三方依赖，只 `require('child_process')` 与 `./jsonrpc`，不 require `vscode`，不写宿主 stdout。

- **导出**：`createLspClient(options)`、`buildNodeCandidates(nodePath, env)` 与默认超时常量。
- **options**：`serverPath`、`cwd`、`env`、`nodePath`、`initializeParams`、`log(level,msg)`、
  `onDiagnostics(params)`、`onNotification(method,params)`、`onExit({code,signal})`、
  `spawnImpl`（测试注入）、`initializeTimeoutMs=10000`、`shutdownTimeoutMs=2000`、`exitTimeoutMs=1000`、`killGraceMs=500`。
- **句柄**：`start()`（依次尝试 Node 候选；成功后发 `initialized` 再 resolve initialize result）、
  `request(method, params, {token?, signal?})`、`notify(method, params)`、`stop()`、`kill()`、`dispose()`、
  `getState()`（idle/starting/ready/stopping/stopped/exited/failed）、`isReady()`、`getPid()`。
- **分帧**：直接复用 `jsonrpc.createFrameDecoder` / `encodeFrame` / `makeRequest` / `makeNotification`；
  无效 JSON 或未知响应 id 只记日志忽略；server 主动请求（v1 不应出现）回 `-32601` 防御。
- **候选**：`nodePath.trim()!==''` → 仅该命令（env 不注入）；空 → A=`process.execPath`+`ELECTRON_RUN_AS_NODE=1`，
  B=`node`（继承 env）。候选 spawn 失败/提前退出/initialize 超时/initialize 返回 error → 杀进程（并等其退出）
  → 尝试下一个；全失败 → `Error.code='LSP_START_FAILED'`，message 列出每个候选与原因并提示
  `jadeer.lsp.nodePath` / Node.js ≥16.17（满足"无 Node 的错误提示"）。
- **取消**：VS Code `CancellationToken`（`isCancellationRequested` / `onCancellationRequested`）或 `AbortSignal`；
  取消时发送 `$/cancelRequest {id}`、本地以 code `-32800`、`cancelled:true` reject、丢弃迟到响应、
  dispose token 监听；已取消的 token 不发请求直接 reject。
- **stderr**：按行缓冲转发（跨 chunk 拼接、`\r\n` 归一、超长行截断到 8000 字符、缓冲上限 64 KiB），
  交给 `log('info', line)`（extension 再加 `[lsp]` 前缀写入 "Jadeer Toolkit" 输出通道）。stdout 只走帧解析器。
- **stop()**：ready 时 `shutdown`（≤ shutdownTimeoutMs）→ `exit` → 等子进程退出 ≤exitTimeoutMs →
  SIGTERM（等 killGraceMs）→ SIGKILL；starting/其它状态直接 SIGTERM→SIGKILL。拒绝全部 pending、关闭监听、
  state→stopped；幂等（返回同一个 stop promise）。**不**对 stop 引发的退出调用 `onExit`。
- **崩溃**：ready 后非主动退出 → state='exited'、拒绝全部 pending（`code='LSP_SERVER_EXITED'`）、
  调用 `onExit({code,signal})` 恰好一次；stdout 帧致命错误也会杀进程并按退出处理。
- **initialize 顺序**：`initialize` 请求 → 收到 result → 写 `initialized` 通知 → 客户端 state='ready'
  → extension 发 `didOpen` 后把扩展状态置 'ready'。真实 server 的 initialize result 被原样交回 extension。

## 4. `extension.js` 集成（§8）

### 4.1 配置（§8.1）

- `normalizeLspConfig(raw, fallbackCliPath)`：`enabled` 默认 true、`nodePath/serverPath` 默认 ''、
  `enableDiagnostics` 默认 true、`diagnosticDebounceMs` 整数钳制 [0,5000] 默认 300、
  `checkTimeoutMs` [1000,120000] 默认 10000、`maxDocumentChars` [1,10000000] 默认 400000；
  非数字/NaN/缺失 → 默认、小数 floor、越界钳制（与 server `lsp/config.js` 一致）。
  `cliPath` 只来自原始 `jadeer.toolkit.cliPath`（空/非字符串回退 `"jadeer"`），**没有** `jadeer.lsp.cliPath`。
- `readLspSettings(vscode)`：`getConfiguration('jadeer.lsp').get(key, default)` 逐项读取（单项异常回退默认），
  加上 `readSettings(vscode).cliPath`；读取整体抛异常 → 全默认并记日志。activate 通过
  `env.getLspConfig` 注入；`createProviders` 也接受 `getConfig()` 返回值上的 `lsp:{...}`（测试 harness 用）。
- `initializationOptions` 只发 5 个字段：`cliPath, enableDiagnostics, diagnosticDebounceMs, checkTimeoutMs,
  maxDocumentChars`；`enabled/nodePath/serverPath` 仅客户端使用，不发送。
- `initialize` params：`processId`、`clientInfo{name:'jadeer-vscode',version:'0.11.0'}`、`rootUri`/`workspaceFolders`
  （取自 `vscode.workspace.workspaceFolders`，可空）、capabilities（`general.positionEncodings:['utf-16']`；
  completion snippetSupport + documentationFormat markdown；hover contentFormat markdown；publishDiagnostics.versionSupport）。

### 4.2 状态机与调度（§8.2）

扩展侧状态：`starting | ready | restarting | failed | disabled`（`lspState`）。

| 触发 | 行为 |
|---|---|
| activate（enabled=true） | 读配置；state='starting'；旧语言 provider 暂不服务；最后 `startLsp('activate')`（经微任务 `lspStopChain` 启动） |
| `startLsp`/`launchLsp` | `resolveLspServerPath()`（空→`<__dirname>/lsp/server.js`；相对→相对扩展根；绝对→原样；`statSync` 是普通文件 + `accessSync(R_OK)` 校验，失败不创建 client）；工厂可注入 `env.createLspClient`，否则 `require('./lsp/client').createLspClient`；捕获同步/异步启动失败 |
| initialize 成功 | `resyncLspDocuments()`（`workspace.textDocuments` ∪ `openDocs` 去重，全部 jadeer 文档逐个 didOpen）→ state='ready' → 记日志/刷状态栏 → 启动稳定窗口定时器（默认 60 s 后清空自动重启计数） |
| didOpen/didChange/didSave/didClose | 仅 ready 时发对应通知（didChange 为单条全量 `{text}`，didSave 仅 uri，didClose 仅 uri）；关闭时同时 `collection.delete(doc.uri)` 并清计数；事件处理不经过旧 `activeService` |
| 配置变化 | `readLspConfig()` 与上一份比较：`enabled` true↔false → `enableLsp`/`disableLsp`；enabled 且其它字段（含 toolkit.cliPath、nodePath、serverPath）变化 → `restartLsp('configuration')`；toolkit.enableDiagnostics/debounceMs/checkTimeoutMs/enableFormatting/maxAnalysisChars 变化不会重启服务器（前三个在 LSP 模式不生效，后两个仅本地格式化/回退） |
| `jadeer.lsp.restart` | disabled → 只记日志；否则清空预算 → 停旧（等其真正退出）→ 启新 → 重同步。启动失败 → failed |
| `resetService` | enabled → 等价 LSP restart（绝不重建/启动旧诊断）；disabled → HEAD 行为 |
| `checkNow` | enabled → 对当前 jadeer 文档发 `didSave` 通知（server 立即重查当前缓冲，不写盘）；未 ready → 只记日志；disabled → HEAD |
| 崩溃（onExit） | `lspClient=null`、generation++（丢弃旧 client 的迟到通知）、清稳定/重启定时器、清空集合与计数、state='restarting'、`lspAutoCycle=true`、`scheduleLspAutoRestart()` |
| 自动重启 | 过滤窗口内时间戳；`length >= maxAutoRestarts(3)` → 清空诊断、state='failed'、记 error、`notifyLspDegradedOnce()`；否则 push 时间戳、1 s（20 ms 等可经 `env.lspTimings` 注入）后 generation++ → 等 `lspStopChain` → launch；自动重启的启动失败若仍在 autoCycle 且曾 ready 过 → 继续按预算调度 |
| 首次启动失败（从未 ready） | 直接 state='failed'（不在激活时无限重试）；修复配置后配置变化会重启，或手动 `jadeer.lsp.restart` |
| 停止（disable/deactivate/重启） | `stopClientSafely`：调用 client.stop() 并在硬超时（默认 4 s）时 kill 兜底；重启/启用经 `lspStopChain` 串行化，保证任一时刻 ≤1 个 server 进程。`deactivate` 同步返回前已调用 client.stop()（shutdown→exit→kill 由 client 的有界定时器推进） |
| 稳定恢复 | ready 后持续 60 s（可注入 stableWindowMs）→ 清空自动重启时间戳，预算恢复 |

`lspTimings`（仅测试注入，默认即契约值）：`autoRestartDelayMs=1000`、`stableWindowMs=60000`、
`maxAutoRestarts=3`、`initializeTimeoutMs=10000`、`shutdownTimeoutMs=2000`、`exitTimeoutMs=1000`、
`stopHardTimeoutMs=4000`；定时器 `unref()`（不阻止 Node 测试进程退出，扩展宿主内仍照常触发）。

### 4.3 旧诊断路径禁用（§8.5 / C02 硬断言）

多层门控（全部读 `lspSettings.enabled`，配置变化即时更新）：
`scheduleCheck`、`runCheckNow`、`runCheckFor`、`handleResult`、`applyCheckResult` 入口直接 return；
`handleOpen/handleChange/handleSave/handleClose` 在 enabled 时走 LSP 分支并 `return`，不创建旧 timer、
不调用 `scheduleCheck`；`handleConfigurationChange` 在 enabled 时只做 LSP 配置比较/重启然后 `return`；
`commandCheckNow`/`commandResetService` 在 enabled 时分别改走 didSave/LSP restart。
`enableLsp`（false→true）还会 abort 并清空全部旧 docStates/latestRunId。因此 enabled=true 的任何状态
（starting/ready/restarting/failed/崩溃后/server 缺失）`activeService.diagnostics.runCheck` 调用次数恒为 0。

### 4.4 Provider 包装与映射（§8.3 / §8.6）

五个注册的 provider 对象是模式感知包装（注册一次性完成，重启用同一组 provider，无重复）：

| 状态 | completion / hover / definition / documentSymbol / foldingRange |
|---|---|
| enabled=false | 直接调用旧同步 provider（与 HEAD 完全一致，旧测试同步断言仍然成立） |
| enabled=true，starting/restarting/ready | 只走 LSP；未 ready 时返回 `[]`/`null`/`undefined`，不触碰 `activeService`；ready 时返回 Promise |
| enabled=true，failed | 回退旧本地 provider（用 `jadeer.toolkit.maxAnalysisChars` 等旧配置） |
| 格式化（文档/范围） | 始终本地旧 provider；enabled 时 LSP 不声明 formatting |

请求参数：`{textDocument:{uri: doc.uri.toString()}, position:{line,character}}`（position 直接取 VS Code
0-based UTF-16 坐标；无信息文档的请求由 server 返回空）。VS Code token 作为 `{token}` 传给 client.request。

映射（全部在 `extension.js`）：

- **CompletionItem**：`new vscode.CompletionItem(label, kind)`；`detail` 字符串；`documentation`（MarkupContent）
  → `new vscode.MarkdownString(value)`；`insertText`：`insertTextFormat===2` → `new vscode.SnippetString(text)`，
  否则普通字符串（缺失则不设，沿用 label）；`sortText`/`filterText` 原样；**不设 range**；忽略 data/textEdit 等。
- **Hover**：`{contents:{kind:'markdown',value},range}` → `new vscode.Hover(new vscode.MarkdownString(value), range)`；
  null/畸形 → `undefined`。
- **Definition**：`Location[]` → 逐项 `new vscode.Location(vscode.Uri.parse(loc.uri), range)`；null → `undefined`。
- **DocumentSymbol**：递归 `new vscode.DocumentSymbol(name, detail ?? '', kind, range, selectionRange)` 并填 `children`。
- **FoldingRange**：`new vscode.FoldingRange(startLine, endLine[, kind])`；`kind==='comment'` →
  `vscode.FoldingRangeKind.Comment`，`'imports'` → `.Imports`，否则不传第三参。
- **publishDiagnostics** → `collection.set(vscode.Uri.parse(uri), diags)`：`new vscode.Diagnostic(range, message, severity)`，
  LSP severity 1..4 → `DiagnosticSeverity.Error/Warning/Information/Hint`；`source`、`code` 赋值；忽略 `data`。
  空数组 → 清空该 URI；`params.version` 存在且 `<` 当前打开文档版本 → 丢弃（过时）；**不在 `openDocs` 中的 URI
  收到非空诊断 → 丢弃**（防止关闭后的迟到发布复活）；畸形诊断逐条跳过并记日志。
- **Kind 数值**：t3 的 `features.js` 输出标准 LSP kind（CompletionItemKind 1..25、SymbolKind 1..26，1-based），
  而 `vscode.CompletionItemKind`/`SymbolKind` 枚举是 0-based 同名成员。映射通过**枚举成员名**解析
  （`LSP_COMPLETION_KIND_NAMES`/`LSP_SYMBOL_KIND_NAMES` → `vscode.*Kind[name]`），未知值回退 Text/Variable，
  不盲目减 1。实测：keyword LSP 14 → vscode Keyword 13；function LSP 3 → vscode Function 2；
  DocumentSymbol function LSP 12 → vscode SymbolKind.Function 11；class LSP 5 → vscode Class 4。
  这是对 §8.3 "kind 数值即 vscode.CompletionItemKind 数值" 的必要校正（否则真实 VS Code 中 function 会变成
  Constructor），t5/t6 请按此复核。

### 4.5 诊断集合、状态栏、日志、命令、提示（§8.7）

- 仍然**只创建一个** `createDiagnosticCollection('jadeer')`，`diagnostics` 的 URI 用 `vscode.Uri.parse(uri)` 原串；
  库内用 `doc.uri` 原对象。LSP 模式在激活时急切创建（即使 `jadeer.lsp.enableDiagnostics=false`，避免清空路径无集合）；
  legacy 模式维持 HEAD：仅 `toolkit.enableDiagnostics=true` 时创建。两种模式共用同一个 `diagnosticCollection` 变量。
- 状态栏（仅当前活动文档是 jadeer）：starting/restarting → `Jadeer: LSP 启动中…`；ready 且超限 →
  `Jadeer: 文件过大，已跳过分析`；ready 且诊断数 N>0 → `Jadeer: N 问题`；ready → `Jadeer: LSP 就绪`；
  failed → `Jadeer: LSP 不可用`；disabled → 原 legacy 文案。**failed 永远不会显示 ok**，也不把 LSP 计数
  冒充旧 check 结果。
- 日志统一走现有 `"Jadeer Toolkit"` OutputChannel：server stderr 逐行 `[lsp] <server line>`；
  启动/停止/重启/降级/预算耗尽/`checkNow` 映射等 `[lsp] ...` info/warn/error 行。
- 用户提示：进入 `failed` 时经 `window.showInformationMessage` 发**至多一次**非模态信息（整个激活期间）；
  无 modal error、无循环弹窗。
- 命令：保留 `jadeer.toolkit.checkNow/showOutput/resetService`；新增 `jadeer.lsp.restart`（标题
  `Jadeer: Restart LSP Server`）。命令无条件注册；`enabled=false` 时 `restart` 只记日志不启动。
- `deactivate()`：`activeSession.dispose()` 先 `result.dispose()`（= 订阅的同一 `disposeAll`，首行 `disposeLsp()`），
  再 `service.dispose()`、`channel.dispose()`；重复调用安全；上下文订阅随后 dispose 时因 `disposed` 幂等。

## 5. 测试与证据

### 5.1 命令与结果（本机实测）

```text
node tests/vscode-toolkit/run.js
  ℹ tests 137 / pass 137 / fail 0 / cancelled 0 / skipped 0 / todo 0
  duration_ms ≈ 13225  → exit 0
node lsp/tests/run.js
  12 file(s), 12 passed, 0 failed  → exit 0（t2/t3 无回归）
git diff --name-only -- src/vscode compiler runtime runtime-native build docs README.md docs-site
  （空）
```

新增测试文件分布：`lsp-client.test.js` 10 · `lsp-extension.test.js` 7 · `lsp-restart.test.js` 5 ·
`lsp-activate.test.js` 3 · `lsp-native.test.js` 3 = **28**；旧测试 109 → 总数 137。
`lsp-native.test.js` 使用真实 `build/Release/jadeer.exe`；在缺失该二进制的机器上这三个测试会 skip
（本机 0 skip）。其余测试只依赖 Node 与仓库内 `lsp/server.js`/假 server。

### 5.2 测试矩阵覆盖（契约 §10.6–§10.9）

| 组 | 覆盖位置（测试名关键字） | 关键断言/证据 |
|---|---|---|
| COMPAT C01 | 原 `adapter.test.js` 109 项（harness 强制 enabled=false）；`lsp-activate` B08 | 旧 provider 同步可用、旧 runCheck 仍被调用（旧测试语义）、旧命令 3 个仍在 |
| COMPAT C02 | `C02 hard gate: … starting, ready, restarting and failed`；`lsp-native` 断言 | 注入 `runCheck` spy 在所有状态、open/change/save/checkNow/resetService/配置变化后计数恒 0 |
| COMPAT C03 | `manifest.test.js`（更新后）+ `lsp-client` 静态测试 | 旧 5 配置 + 新 7 配置的 key/type/default；4 命令及标题；`engines.vscode ^1.80.0`、`main`、`activationEvents`、version 0.11.0、无 dependencies/devDependencies、无 `vscode-languageclient` 引用（package/extension/lsp） |
| COMPAT C04 | `C04/E09 real server ready` | ready 时把 `service.completions/hover/definition/documentSymbols/foldingRanges/format` 换成计数哨兵：五语言 provider 全走 LSP、计数全 0；格式化仍调用本地（format=1） |
| COMPAT C05 | `C05/E09/E15 missing serverPath` | 失败态下五个本地 provider 经哨兵返回值命中、格式化正常、诊断为空、runCheck=0、状态栏 `LSP 不可用`、恢复后重新走 LSP |
| COMPAT C06 | 旧 adapter 测试（enabled=false）；`E10` disable 段 | disabled 后旧 `runCheck` 恢复被调用；legacy completion 同步返回 |
| COMPAT C07 | `E10 configuration` | 改 `jadeer.toolkit.cliPath` → 旧 client stop、新 client 的 initializationOptions.cliPath 为新值（含空格/✓） |
| COMPAT C08 | git diff / 测试计数 | `src/vscode` 无 diff；109 个旧测试仍 109 个全过 |
| BOOT B01/B02 | t2 `server.test.js`/`entry.test.js` 未回归 | `node lsp/tests/run.js` 全 PASS |
| BOOT B03 | `B03 real server: spawn arguments/options…` | argv `[serverPath,'--stdio']`、cwd=扩展根、windowsHide、shell:false、stdio 三管道、env ELECTRON_RUN_AS_NODE=1 |
| BOOT B04 | `B04 client: explicit invalid nodePath…` | 显式无效 nodePath 只试 1 个候选并失败、错误含路径/设置名/Node.js；自动候选 A 失败后 B=`node` 成功 |
| BOOT B05 | `B05/B09 client: spawnImpl throwing…`；`C05/E15 missing serverPath` | server 缺失不创建 client、日志提示、降级 |
| BOOT B06 | `B06 client: initialize timeout…`；`B06 extension: a server that never answers…` | 150–180 ms 注入超时：两个静默候选各超时被杀（PID 消失）、start 拒绝、failed、本地回退、一次提示 |
| BOOT B07 | `B07 fake server: initialize → initialized → didOpen order…`；`E08` | 记录的前三条消息为 initialize、initialized、textDocument/didOpen；真实 server 同链路在 E01–E06 |
| BOOT B08 | `B08: activate with jadeer.lsp.enabled=false…` | factory 调用 0 次；provider/旧命令正常；旧诊断关闭时无 collection；无 `[lsp]` 日志 |
| BOOT B09 | `spawnImpl throwing`；`E15 fail-soft: a client factory that throws` | spawn 同步抛错 → start 正常 reject；扩展激活不抛、日志、本地回退 |
| BOOT B10 | `B10 client: a candidate that exits before initialize…` | exit-immediately 假 server：两个候选都被尝试、错误含 `exited before initialize`、failures 两项 |
| RESTART R01 | `R03/R01 fake…`；client `R01 client: a crash after ready…` | pending reject（LSP_SERVER_EXITED 码由真实 client 测试）；onExit 恰一次；诊断立即清空；~15–25 ms 后自动重启；didOpen 重发；新诊断替换 |
| RESTART R02 | `R02 fake: 3 automatic restarts … manual restart resets the budget` | 初次 ready 后崩溃：恰好 3 次自动尝试（client 总数 4）→ failed、无更多尝试、一次提示、本地回退、runCheck=0；手动 restart 后 budgets 重置，再崩溃又允许 3 次（client 总数 8） |
| RESTART R03 | `R03/R01 fake` 手动重启段 | 旧 client stop 一次、诊断立即清、新 client didOpen 重发、诊断替换、provider/collection 仍各 1 |
| RESTART R04 | `E10 configuration` | enableDiagnostics/diagnosticDebounceMs/checkTimeoutMs/maxDocumentChars/nodePath/serverPath 各自重启并生效；toolkit.cliPath 重启；toolkit 三个诊断项不重启 |
| RESTART R05 | `R07/R05/R08 fake…` | dispose 同步调用 stop 一次、重复 dispose 幂等；真实 client stop（shutdown→exit）在 `B03 real server` 断言 exit code 0、请求被拒 |
| RESTART R06 | t2 server 侧测试 + E10 重启 | 重启经 client.stop（shutdown 会让 server kill 在途 native child）；新 server 重算（t5 真实 native 复核） |
| RESTART R07 | `R07/R05/R08 fake…` 快速重启段 | 3 次连续 restart 合并为一次最终启动（client 总数 2、旧 stop 一次、`maxConcurrentClients===1`、最终 ready） |
| RESTART R08 | `R07/R05/R08 fake…` dispose/disable while starting；B06 | starting 时 dispose/disable → stop 同步一次；迟到 resolve/reject 被 generation 丢弃、无重启无弹窗 |
| RESTART R09 | `R09 fake: staying ready for the stable window restores…` | 预算耗到 3 但 server 再次 ready 并稳定超过窗口后，下一次崩溃仍得到自动重启（窗口重置） |
| EXT E01 | `E01–E06`、`activate/deactivate (mocked vscode)` | 5 语言 + 2 格式化 provider、4 命令、唯一 collection、无异常 |
| EXT E02–E06 | `E01–E06 real server` | 逐字段断言：kind 转换、detail、MarkdownString、SnippetString vs string、sortText/filterText、无 range；Hover(MarkdownString,Range)；Location(Uri,Range)；DocumentSymbol 树/kind/range/selectionRange/children；FoldingRange Comment/Imports/plain |
| EXT E07 | `E07/E13 fake…`、`lsp-native` | severity 1..4 映射、source/code/message/range、data 忽略、空数组清除、版本过时丢弃、替换无重复；真实 native `UndefinedName` range 16..30→10..24 |
| EXT E08 | `E08 fake client…`、`lsp-native` | didOpen/didChange（单条全量、无 range/rangeLength、版本自增）/didSave（仅 uri）/didClose 的 URI/版本/文本逐字段断言；非 jadeer 文档不同步；未 ready 不发；ready 后新开文档立即 didOpen；真实 native change/save 重查 |
| EXT E09 | `C04`、`C05`、`C02` | ready 抑制本地；failed 回退；starting/restarting 返回空 |
| EXT E10 | `E10 configuration`；activate 测试 | 钳制值传给 initializationOptions；enabled 翻转停/启；恢复后不重复 provider/collection |
| EXT E11 | `lsp-native` E11（真实 native） | 临时目录+文件名为 `张三 项目 🚀/a b ✓.jde`，URI 用 `pathToFileURL` 百分号编码并把盘符改成小写：诊断、documentSymbol、completion、hover 全链路成功，publishDiagnostics uri 原串往返 |
| EXT E12 | `lsp-native` E12 | untitled: 文档经临时单文件影子获得真实 native 诊断，collection 以 `untitled:Untitled-1` 为键；补全/符号可用；关闭清空 |
| EXT E13 | `E07/E13 fake…`、`lsp-native` | enabled=true 下只有 publishDiagnostics 写集合；旧桥 0 次；崩溃清空；新结果替换 |
| EXT E14 | `C02 hard gate` | ready 时 checkNow → didSave 通知（不落盘）；resetService → LSP restart（failed 时产生新 client）；runCheck 恒 0 |
| EXT E15 | `C05/E15 missing serverPath`、`E15 fail-soft: a client factory that throws`、activate 测试 | 激活不崩、providers 仍注册、本地回退、日志、一次提示、deactivate 正常 |
| EXT E16 | `activate/deactivate (mocked vscode)`、`R07/R05/R08` | deactivate 同步调用 client.stop 一次、channel disposed、重复 deactivate/dispose 安全、无新 client |
| EXT E17 | 状态栏断言 | failed → `Jadeer: LSP 不可用`；ready 计数来自 publishDiagnostics（`N 问题`/`LSP 就绪`）；不显示旧 kind 文案 |

### 5.3 真实链路证据摘要

- **脏缓冲影子诊断 + 零写入**（`lsp-native` 第 1 个测试）：在 `os.tmpdir()/jadeer-t4-native-*/not-on-disk/`
  打开一个**磁盘上不存在**的 `main.jde`（文本 `func main() -> void:\n    print(undefined_name)\n`）：
  server（真实进程）→ native CLI（真实 `build/Release/jadeer.exe`）→ 发布 1 条
  `UndefinedName / jadeer-cli / Error / range 1:10–1:24`；断言真实路径 `fs.existsSync === false`、
  用户目录 `readdirSync` 为空（未写回/未物化到用户树）；改成合法代码后（didChange 防抖）诊断被 `[]` 清除；
  再次改错并 didSave 后重新出现；关闭文档后清空；全程 `runCheck` spy == 0。
- **URI 路径**（E11）：见上表；真实 native 在含空格/中文/emoji 的路径上给出正确诊断。
- **untitled**（E12）：见上表。
- **feature 真实 server**（E01–E06）：对同一文档 `add`/`main` 的补全、悬停、跳转（声明位于 6:5–6:8）、
  文档符号（add/main，vscode Function 11）与折叠（imports 0–1、comment 3–4、块 6–7 与 9–11）逐项断言。

## 6. 对既有测试/基础设施的改动与理由

### 6.1 旧 adapter 测试（109 项中的大部分）

旧测试调用 `createProviders(mock, service, env)` 时没有 LSP 配置；新默认 `enabled=true` 会启动真实 server
并使本地 provider 被抑制。按契约 §8.4（"可保留注入点让测试强制 enabled:false"）在 `defaultConfig` 加
`lsp: { enabled: false }`，并在 `activate()` 旧测试的 mock 配置里显式 `jadeer.lsp.enabled=false`。
**所有旧断言保留**，唯有一处必须随契约变化：activate 测试原先断言注册命令恰好 3 个，现在冻结清单新增
`jadeer.lsp.restart` 且始终注册（disabled 时仅记日志），改为断言恰好 4 个且逐个检查原有 3 个 + 新命令。
测试个数、名称、其余断言未变。这样旧 109 个测试实际覆盖 `enabled=false` 分支（契约 C01/C06）。

### 6.2 manifest 测试

package.json 按契约新增 7 个 `jadeer.lsp.*`、4th 命令、版本 0.11.0。`manifest.test.js` 的期望表相应扩展：
SETTINGS 加入新 7 项（旧 6 项不变）；COMMANDS 变为旧 3 + 新 1；命令数 3→4；版本断言 0.10.0→0.11.0；
新增对新命令标题的断言。所有原有旧配置/命令/标题/依赖/激活等断言仍在。这是清单本身的预期变化，不是放宽。

### 6.3 `run.js` 并发度

新增的 LSP 文件会并发启动真实 server/native CLI 子进程；在默认 `--test-concurrency`（按 CPU 核数）下，
旧 `service.test.js` 的 **GC06**（"两个槽位确实被同时使用" 的时序观测）在满负载时曾出现
`maxActive 1 !== 2` 的抖动（单独运行必过）。因此 `tests/vscode-toolkit/run.js` 给 `node --test` 加
`--test-concurrency=1`：测试文件串行执行，旧断言一字未改。整套耗时从 ~2.5 s 变为 ~13 s，可接受。
（`--test-concurrency` 自 Node 18 起提供，run.js 原本就要求 Node ≥ 18。）

### 6.4 mock-vscode.js

补了 `vscode.Uri.parse/file`（真实 VS Code 必有；旧 mock 没有）。`parseUri` 返回含 scheme/path/fsPath
与 `toString()` 原串往返的普通对象；collection 仍按 toString() 键控。未改任何旧 mock 行为。

## 7. 手动 VS Code 验证步骤（F5 Extension Development Host）

无需 `npm install`（零依赖）。需要本机 Node ≥ 16.17（或设置 `jadeer.lsp.nodePath` 指向它）。

1. 用 VS Code（≥1.80）打开仓库根 `jadeer`；若没有 `.vscode/launch.json`，新建一个
   `{ "version":"0.2.0", "configurations":[ { "name":"Run Jadeer Extension", "type":"extensionHost",
   "request":"launch", "args":["--extensionDevelopmentPath=${workspaceFolder}"] } ] }`，按 F5 启动 Extension
   Development Host（`package.json` main=`./extension.js`，`lsp/server.js` 随扩展目录一起提供）。
2. 在新窗口打开任意 `.jde`（例如 `tests/vscode-toolkit/fixtures/sample.jde`）。右下状态栏应显示
   `Jadeer: LSP 就绪`。在函数体代码位置输入 `std.` 或按 Ctrl+Space：出现与内核一致的补全项（含 Markdown
   文档与 snippet 插入，如 `print(${1:value})`）；光标放在 `print`/本地函数名上悬停出现 Markdown 说明与范围；
   在本地函数**调用处**按 F12 跳到本文档声明（跨模块不支持是 v1 边界）；Ctrl+Shift+O 显示按类/函数层级组织的
   DocumentSymbol；代码块、≥2 行注释、≥2 行 import 有折叠箭头；Shift+Alt+F 仍由本地格式化处理。
3. 设置 `jadeer.toolkit.cliPath` 为 `S:\jadeer\build\Release\jadeer.exe`（或你的绝对路径）。在 `main` 里写
   `print(undefined_name)` 并保存：Problems/诊断出现 `UndefinedName`（source `jadeer-cli`，范围精确覆盖
   `undefined_name`）；改成合法代码并保存后诊断消失；检查该文件磁盘内容未被未保存缓冲覆盖（LSP 诊断不写
   用户树，脏缓冲走 `os.tmpdir()/jadeer-lsp-*` 影子）。
4. 命令面板运行 `Jadeer: Restart LSP Server`：状态栏短暂 `LSP 启动中…` 后回到就绪，诊断重新发布一次；
   Output 面板选择 "Jadeer Toolkit" 可见 `[lsp]` 前缀的启动/就绪/server stderr 行。
5. 把 `jadeer.lsp.enabled` 设为 false：Output 出现 `LSP disabled…`，状态栏回到旧检查文案；此时补全等仍工作，
   `jadeer.toolkit.enableDiagnostics=true` 时旧 CLI 诊断桥接管（注意其已知限制：向 `check` 传目录、可能把
   未保存缓冲写回项目树；推荐保持开启）。再设回 true：server 重新启动、诊断重新计算，本地五 provider 再次静默。
6. 失败演练：把 `jadeer.lsp.nodePath` 设为不存在的绝对路径（非空）：状态栏显示 `Jadeer: LSP 不可用`，
   仅一次非模态信息提示，本地补全/悬停/跳转/符号/折叠仍可用，诊断保持为空且旧 `runCheck` 不运行，
   格式化仍可用。把 `jadeer.lsp.serverPath` 设为不存在文件同理。修复设置后配置变化自动重试，或执行
   `Jadeer: Restart LSP Server`。
7. 新建一个语言模式为 Jadeer 的 untitled 文件，写入 `print(undefined_name)`：诊断应出现在 untitled 文档上
   （uri 保持 `untitled:…`）。
8. 把项目放在含空格/中文/emoji 的目录（如 `张三 项目 🚀`）下重复第 2–3 步：补全/诊断应正常。

## 8. 限制、回退与已知边界

- **v1 语言功能是单文件**：definition 只指向当前文档；无跨模块/工作区符号、引用、rename、semantic tokens、
  formatting（LSP 侧）；这些是契约非目标，不是回归。补全/hover 语义与共享内核一致。
- **诊断只发布触发文档的诊断**（其它文件的诊断由 server 丢弃，v1 限制）；诊断 `data` 被忽略；
  无 relatedInformation。
- **`jadeer.lsp.enableDiagnostics=false`**：server 完全不发布（含关闭清空）；本地在 didClose 时仍删除该 URI
  条目，但正常运行中集合保持为空（不会有陈旧项）。
- **首次启动失败不会自动重试**：两个候选都失败/超时或 serverPath 缺失 → 直接 `failed`；自动重启预算只作用于
  "至少成功 ready 过一次之后的意外退出"。修复配置或手动 restart 会重试一次（手动失败 → failed，无循环）。
- **自动重启预算**：滚动窗口（默认 60 s）内最多 3 次自动重启尝试；成功后需连续 ready 60 s 才清零
  （简单策略，契约允许）；手动 restart 无条件清零；配置变化触发的重启不清零但会退出 auto-cycle。
- **提示**：整个激活期间至多一次 `showInformationMessage`（首次进入 failed/预算耗尽时）；之后重复失败只写
  输出通道，不弹窗。恢复成功后再次失败也不会再弹（"至多一次"的保守实现）。
- **无 Node/受限宿主/Web 扩展宿主**：无法 spawn → 与启动失败同一路径（failed → 本地语言功能回退，诊断空、
  旧诊断仍禁用、格式化本地）。不声称支持 Web LSP。`lsp/client.js` 用 `child_process.spawn`，由 extension
  的 try/catch 与 client 的 spawn 错误处理兜底。
- **进程终止**：用 `child.kill()`（Node 在 Windows 上为 TerminateProcess）；server 收到 SIGTERM 会清理其
  native 子进程与临时影子；常规路径总是先 shutdown→exit 优雅退出（exit code 0）。不做进程组/JobObject
  级联（v1 非目标；server 自己管理子进程）。
- **server stderr**：逐行转发并截断超长行（>8000 字符）与单行缓冲上限 64 KiB；仅日志，不影响协议。
- **诊断版本守卫**：只有当 `params.version` 为有限数字且小于当前打开文档 version 时才丢弃；server 始终发
  最新版本，故正常不会再被丢弃。
- **enabled=false** 完整保留 HEAD 行为与已知缺陷（F1/F2）；设置描述已注明。
- **`jadeer.lsp.restart` 始终注册**：disabled 时仅写 `[lsp] … ignored` 日志（不启动服务器）。
- **本地回退的阈值**：failed 时五个语言 provider 使用 `jadeer.toolkit.maxAnalysisChars` 等旧配置
  （不是 `jadeer.lsp.maxDocumentChars`）；ready 时超限由 server 依 `maxDocumentChars` 返回空。
- **测试依赖**：`lsp-native.test.js` 需要 `build/Release/jadeer.exe`，缺失时自动 skip；其余不依赖 native。
- **未覆盖/留给 t5**：含真实 native 的 R06（重启杀死在途 native child）、极端性能/内存与完整 SEC 清单、
  真实 VS Code 窗口手工验证、UNC 路径的实测（代码路径与盘符/空格/中文/emoji 相同，未在本机跑 UNC 共享）。
- **契约文字的一处解释**：§8.3 的 kind 数值按标准 LSP→VS Code 枚举语义映射（见 §4.4）；如 t6 认为需严格
  "数值直传"，请以契约 errata 明确，但那样真实 VS Code 的图标/语义会错位，不建议。

## 9. 给 t5/t6/t7 的交接提示

- 复验入口：`node tests/vscode-toolkit/run.js`（137 tests，串行约 13 s）与 `node lsp/tests/run.js`
  （12 文件全 PASS）；新增测试都可用 `node --test tests/vscode-toolkit/lsp-<name>.test.js` 单独运行。
- LSP fixture 使用私有环境变量 `JADEER_LSP_FAKE_MODE` / `JADEER_LSP_FAKE_LOG`（仅测试进程/其子进程）；
  不影响生产代码。`lsp-fake-server.js` 不属于生产 `lsp/` 客户端/server 模块。
- 可调时序仅通过 `env.lspTimings`（测试 harness）；生产默认即契约值。
- 变更文件清单见 §2；被 `.gitignore` 忽略的 inScope 文件（extension.js/package.json/tests/*）在提交/打包时
  需确保包含（`git add -f`），t7 文档集成时注意 package.json 的版本/描述/设置描述与实现保持一致。
- 本报告是 t4 的实现记录；正式契约仍是 `docs/JADEER_LSP_CONTRACT.md`（t4 未修改 docs）。
