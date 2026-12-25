# t3 实现报告 — LSP 语言功能（completion / hover / definition / documentSymbol / foldingRange）

> 任务：jadeer-minimal-lsp / t3（lsp-features-dev）
> 契约基线：docs/JADEER_LSP_CONTRACT.md v1.0 FROZEN（§3.2、§5、§7、§10.2、§10.5、§11.2）
> 验证命令：`node lsp/tests/run.js` → **12 文件 / 12 PASS / 0 FAIL / 173 tests / 0 skip**
> 回归：`node tests/vscode-toolkit/run.js` → **109 pass / 0 fail**（不变）
> 范围审计：`git status --porcelain` 仅 `lsp/`（新增）+ 既有 `docs/JADEER_LSP_CONTRACT.md`（t1）；
> `git diff --name-only` 为空 —— 未触碰任何 tracked 文件（extension.js / package.json /
> src/vscode / compiler / runtime / runtime-native / build/selfhost 均无 diff）。

## 1. 改动文件（全部在 in-scope `lsp/` 内）

| 文件 | 类型 | 内容 |
|---|---|---|
| `lsp/features.js` | **重写**（t2 占位 → 真实现，331 行） | 五个 handler + `onDocumentClosed(uri)` + `dispose()` |
| `lsp/server.js` | 最小修改（§11.2 明示允许） | `handleDidClose` 末尾新增可选 `features.onDocumentClosed(uri)` 调用（fail-soft，~8 行）；其余零改动 |
| `lsp/tests/features.test.js` | **新增**（30 个 test） | LSP-P P01–P21、F-IFACE 模块契约、POS13/POS14 功能侧、N02 功能侧、PERF PF-B/PF-C、真实 stdio 子进程往返 |
| `lsp/tests/fixtures/features_outline.jde` | 新增 | 富大纲 fixture（trait/interface/enum/enumMember/const/field/property/signal/method/class/function + imports 组 + 注释块 + 三引号字符串），覆盖 §7.5 全部 kind 表项与 §7.6 全部折叠来源 |
| `lsp/tests/fixtures/features_unicode.jde` | 新增 | emoji（astral）+ CJK（BMP）标识符/注释 fixture（P21/POS13） |
| `lsp/tests/server.test.js` | 测试调整（见 §5） | 四处依赖 t2 占位 handler 的断言改为真实现形状（场景语义不变） |
| `lsp/README.md` | 最小更新 | features.js 行改为真实现描述 + t3 语义/`onDocumentClosed` 说明（t7 定稿仍归 t7） |

`t2` 既有生产模块（jsonrpc/documents/positions/config/nativeCheck/shadow/diagnostics/rootProbe）与 `src/vscode/*` 一行未改。

## 2. 实现要点（对照冻结契约）

### 2.1 共享分析层（G2/D2）
- `lsp/features.js` 仅 `require('../src/vscode/service')`（`createToolkitService` 门面）与
  `require('./positions')`（§5.2 换算，t2 冻结实现）；**不** require scanner/symbols/completion/
  hover 等内部模块，**不**复制任何 token 表/扫描/符号算法。
- **不使用** `service.format/formatSource`（格式化非 v1）、**不使用** `service.diagnostics`
  （旧诊断桥禁用）。**不** spawn CLI、**不**读盘、**不**联网（静态审计：features.js 仅上述两个
  require；无 fs/child_process/eval/Function/http/net/process.*）。
- 每个 handler 入口从 `ctx.getDocument(uri)` 取**当前缓冲快照**，按 `(version, text)` 与上次同步
  记录比较后调用 `service.setDocument({uri, text, version})`（幂等；脏缓冲/未保存即时生效，§7.1）。
  server 的 drain 循环串行执行请求且 handler 为同步函数，请求与 didChange 之间无撕裂窗口
  （P19 用同一 stdin 块交错「请求 + didChange + 请求」实证：两个响应都反映处理时的当前缓冲）。

### 2.2 五个功能映射（§7.2–§7.6，逐字段冻结）
- **completion** → `CompletionItem[]`：kind 表（keyword 14 / type 25 / class 7 / trait 8 /
  interface 8 / enum 13 / function 3 / method 2 / field 5 / property 10 / variable 6 / const 21 /
  annotation 10 / 未知 1，查表用 `hasOwnProperty` 防原型键）；`detail` 仅非空字符串；
  `documentation` 仅非空 → `{kind:'markdown', value}`；`insertText` 存在 ⇒ 同时 `insertTextFormat:2`；
  `sortText = String(sortGroup ?? '') + '_' + label`；`filterText = label`；永不设置
  textEdit/additionalTextEdits/command/data（P06 全数组逐项校验 + print 8 键 / main 无可选键实证）。
- **hover** → `Hover|null`：`{contents:{kind:'markdown',value: 原样}, range:{start,end}}`，range 由
  核心 UTF-16 offset 经 `offsetToPosition` 换算；非法/缺失 → null。
- **definition** → `Location[]|null`：恰好一个 `{uri: 触发文档 uri 原样, range: nameRange 换算}`；
  单文件边界（import 名/未知名 → null，P09 实证 abs/read_file(→read_text) 均 null）。
- **documentSymbol** → 递归 `DocumentSymbol[]`：kind 表（function 12 / class 5 / trait 11 /
  interface 11 / enum 10 / enumMember 22 / method 6 / field 7 / property 7 / const 14 / variable 13 /
  signal 24 / 未知 13）；行/字符 0 基 UTF-16 并对行内容长度钳制（§5.4）；selectionRange 钳入 range
  内（pos 比较 + min/max + 退化合并）；children 恒为数组；无 detail/tags/deprecated。
- **foldingRange** → `FoldingRange[]`：`startLine<endLine` 强制（异常项过滤）；仅
  `comment`/`imports` 输出 `kind`，其余省略；顺序 = 核心顺序。

### 2.3 server 最小改动（didClose 同步，§2.2/§11.2）
`handleDidClose` 在 `store.close(uri)` 后调用可选 `features.onDocumentClosed(uri)`：
- features 在首个功能请求前为 null（短路）；缺失/抛错均 fail-soft（记 stderr warn）。
- 效果：关闭文档时同步 `service.removeDocument` 并丢弃同步缓存（对齐 §2.2 “didClose 调
  removeDocument”），消除长会话下已关闭文档的镜像内存驻留。
- F-IFACE 新测试钉住：正常路径恰好通知一次；hook 抛错不影响 close/后续请求（store 移除 + stderr
  日志 + 正常 shutdown/exit 0）。

## 3. 测试与证据（`lsp/tests/features.test.js`，30 tests）

**期望值独立来源（§10.2 要求）**：测试自带 §5.1/§5.2 参考实现（refLines/refPosition/refOffsetOf，
不 import 生产 positions.js）与按 §7 冻结表独立书写的 LSP mapper（refCompletionItems/refHover/
refDefinition/refDocumentSymbols/refFoldingRanges）；每个 P 断言 = **同一文本上共享核的原始输出**
（测试自建 `createToolkitService` 实例）经参考 mapper 映射后与 server 响应 `deepEqual`——即
“同一输入：核输出 vs LSP 输出”的逐字节对照证据（§11.2 交付 4）。契约数字（kind 表、上限 300/5000、
UTF-16 concrete 值）按契约硬编码于测试。

| 组 | 用例 | 关键断言 |
|---|---|---|
| F-IFACE | 2 + hook 钉住 | §3.2 五导出 + 生命周期钩子；mock ctx 直调：未知 uri/超限 → 空形状；dispose×2 后 handler 可复用；server didClose 通知 hook 恰一次 + 抛错 fail-soft |
| P01 | 顶层补全（空行） | = 参考映射；含关键字/类型/内建/std API/模块级本地符号；≤300；本地符号 sortGroup `3_local` |
| P02 | `std.` / `std.fs.` / `self.` | = 参考映射；std 子命名空间 kind 25；std.fs API 面；self 成员 [bump,hp,super] |
| P03 | `@` 注解 | label 带 `@`、insertText 去 `@`、`insertTextFormat:2`、kind 10、sortText `0_keyword_@tool` |
| P04 | import 列表 | `from std.fs import` → std.fs API；`from lib.util import` → 模块级本地符号（[local_one, LIMIT]） |
| P05 | 字符串/注释/纯空白 | 全 `[]` |
| P06 | 逐项字段表 | 全数组：kind ∈ 冻结表∪{1}、filterText=label、sortText 后缀、无 4 个禁键、documentation 形状、insertText⟺insertTextFormat；print=8 键精确、main 无可选键 |
| P07 | hover 四类 | 本地/内建/std API/关键字/注解 = 参考映射；markdown 含 ```jadeer 围栏 |
| P08 | hover null | 字符串/注释/数字/空白/EOF 全 null |
| P09 | definition | 引用→单 Location（uri 原样）；声明自身→自身；容器成员→最内层；import 名/未知/字符串/注释→null |
| P10 | documentSymbol | = 参考映射；7 根 + 全 kind 表项；selection ⊆ range；键集恰 5 |
| P11 | foldingRange | = 参考映射；恰 {0,1,imports}/{3,4,comment} 带 kind；三引号 {33,36} 无 kind；startLine<endLine |
| P12 | didChange/didClose/未打开 | 改文本即时生效（alpha→beta）；关闭后/未打开 → 五空形状 |
| P13 | python didOpen | 不入 store；五请求空 |
| P14 | maxDocumentChars=64 | 五请求空 |
| P15 | 越界/行尾/CRLF 行尾 | 钳制后合法形状，无崩溃 |
| P16/POS13 | emoji 行 | hover 位置/范围 character=16（标量-1 会得 14/15）；definition→(0,5)-(0,11)；documentSymbol end.character=23（21 标量+2）；全部 = §5.2 参考换算 |
| P17 | 无 spawn/无读盘 | fake spawn 计数在五个功能请求前后不变；文档路径不存在仍按缓冲出全量结果 |
| P18 | 空形状 | 恰 `[]`/`null` |
| P19 | 交错 + 乱序 id | 同块 [completion#10, didChange, completion#3] → 两响应均见新缓冲、id 精确回显 |
| P20 | 大文档 | 1500 函数 → 1500 符号/1500 折叠；>300 本地 → 300 且仅本地（locals-first 截断） |
| P21 | CJK 标识符 | 补全/hover/definition 正常；range UTF-16（(6,18)-(6,20)/(1,5)-(1,7)）；计数（函数内）正确缺席 |
| POS14 | CRLF documentSymbol | = 参考映射；end.character=16（去 `\r`）；selection 在 range 内 |
| N02-feat | 增量形 didChange | 整条忽略 → 补全仍见旧缓冲（无 beta） |
| PERF PF-B | 100k 文档 | 五请求各 < 1000ms（实测 20–40ms 级） |
| PERF PF-C | 恰 400,000 code unit | 五请求各 < 4000ms；符号/折叠 ≤5000、补全 =300 |
| stdio | 真实子进程 | `node lsp/server.js --stdio`：initialize→didOpen→五请求 → 全部 = 参考映射 → shutdown/exit 0；stdout 严格帧（strictParseFrames 全量重解析）+ 无日志混入 |

**全量结果**：`node lsp/tests/run.js` → 12 files / 12 PASS / **173 tests / 173 pass / 0 fail / 0 skip**
（t2 基线 143 + t3 新增 30）。PF-B/PF-C 原始耗时写于各断言消息（阈值用 §9.7 硬线）。

## 4. 与 t2 测试的接口确认（无回归）

server 层行为零改动（除 §2.3 的可选 hook）；t2 测试全部按原样通过。有四处 t2 测试段在
「文档已打开」时断言了 t2 占位 handler 的空结果（各自注释里写明 “placeholder”）；真实现落地后
按契约 §10.2（打开文档必须返回真实结果）将**精确值断言改为形状/真实值断言，场景本身不变**：

1. `N01`（未打开/已关闭 → 空形状）打开段：改为形状断言（completion 非空数组 / hover null-或-Hover /
   definition=null（关键字）/ documentSymbol=[main] / foldingRange≥1）。
2. `A14`（stdout 纯净全会话）五请求段：同上改为形状断言（请求次数不变，帧数断言不受影响）。
3. `N12/N13`（超限文档 → 空；改小后恢复）：改小后的 completion 改断言非空数组（证明恢复服务）。
4. `N07b`（URI 往返）：documentSymbol 改断言 `[main]`（证明打开缓冲按 URI 原样服务）。

`tests/vscode-toolkit/`（109）与 `src/vscode` 无任何改动。

## 5. 已知限制 / 非目标（契约 §7.7/§12，非缺陷）

- 五个语言功能**只分析当前打开文档的缓冲**：不跨文件、不解析 import 目标、不索引工作区、不使用
  native CLI；`definition` 跨文件恒 null；项目/跨模块语义只在 native 诊断（t2 已交付）。
- 诊断语义与语言功能严格分离：功能请求路径零 spawn、零磁盘访问（P17 实证）。
- `createServer({features})` 注入表仍完全可用（t2 N08/F-IFACE 钩子测试继续走注入路径）。
- features.js 的服务实例为每 server 进程单例（多 server 并存于测试进程时按
  `(uri, version, text)` 每请求再同步，正确性不受影响；`dispose` 后惰性重建）。
- 性能目标值（≤200ms/≤800ms）未在本机逐项报告——t5 用真实 CLI/参考机复验 §9.7；本批仅按硬阈值
  （1000ms/4000ms）设 FAIL 线并记录实测（均远低于硬线）。
- 非 v1：resolve 补全、CompletionList.isIncomplete、formatting/rename/references/workspaceSymbol、
  跨模块 hover/定义（契约 §3 G3、§12）。

## 6. 给 t4（vscode-dev）的确认

- server 能力/启动/握手/重同步与 t2 报告一致，无变化；新增通知面为零（`onDocumentClosed` 是
  server 内部调用 features 的反向钩子，不是协议消息）。
- 五个功能的 LSP 响应形状见本文 §2.2；客户端转换按契约 §8.3（`insertTextFormat===2` →
  SnippetString；`documentation` → MarkdownString；`sortText`/`filterText` 原样；不设 range）。
- `shutdown/exit/dispose` 时 server 会调用可选 `features.dispose()`（已实现，幂等）。
