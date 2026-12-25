'use strict';

// t4 — EXT / E01–E15 + COMPAT C02/C04/C05 + real-server end-to-end tests
// driven through mock-vscode (no real VS Code window needed).
// Contract §8, §10.6–§10.9.

const { test, after } = require('node:test');
const assert = require('node:assert/strict');
const path = require('path');

const {
  ROOT, SERVER_PATH, createHarness, makeTempDir, removeDir, sleep, waitFor
} = require('./lsp-helpers');

const FEATURE_TEXT = [
  'from std.fs import read_text',
  'from std.env import args',
  '',
  '## doc line one',
  '## doc line two',
  '',
  'func add(a: int, b: int) -> int:',
  '    return a + b',
  '',
  'func main() -> void:',
  '    var total: int = add(1, 2)',
  '    print(total)',
  ''
].join('\n');

const DIAG_TEXT = 'func main() -> void:\n    print(undefined_name)\n';

// Temp dirs created by this file are removed once all tests have finished.
const tempDirs = [];
function tempDir(prefix) {
  const dir = makeTempDir(prefix);
  tempDirs.push(dir);
  return dir;
}
after(() => { for (const dir of tempDirs) removeDir(dir); });

async function waitReady(h) {
  await waitFor(() => h.status() === 'Jadeer: LSP 就绪', 10000, 'LSP ready status');
}

function disposeHarness(h) {
  try { h.dispose(); } catch (_) { /* ignore */ }
}

// ================================================================ E01–E06

test('E01–E06 real server: registration, ready state and completion/hover/definition/documentSymbol/foldingRange mapped to VS Code types', async () => {
  const h = createHarness({ lsp: { enableDiagnostics: false } });
  try {
    const { mock } = h;
    assert.equal(mock.registered.completion.length, 1, 'exactly one completion provider (no duplicate)');
    const reg = mock.registered;
    assert.equal(reg.completion[0].selector, 'jadeer');
    assert.deepEqual(reg.completion[0].triggers, ['.', '@']);
    for (const kind of ['hover', 'definition', 'documentSymbol', 'folding', 'formatting', 'rangeFormatting']) {
      assert.equal(reg[kind].length, 1, 'exactly one registered ' + kind + ' provider');
    }
    for (const name of ['jadeer.toolkit.checkNow', 'jadeer.toolkit.showOutput', 'jadeer.toolkit.resetService', 'jadeer.lsp.restart']) {
      assert.equal(typeof mock.registeredCommands.get(name), 'function', 'command registered: ' + name);
    }
    assert.equal(mock.diagnosticCollections.length, 1, 'the single jadeer collection exists');
    assert.equal(mock.diagnosticCollections[0].name, 'jadeer');

    const doc = mock.openDocument({ fsPath: path.join(tempDir('jadeer-ext-features-'), 'main.jde'), text: FEATURE_TEXT });
    mock.setActiveEditor(doc);
    await waitReady(h);
    assert.equal(mock.latestStatus().text, 'Jadeer: LSP 就绪');

    // ---- completion -------------------------------------------------------
    const at = doc.getText().indexOf('    print(total)') + 4; // before "print(total)" on line 11
    const items = await mock.provider('completion').provideCompletionItems(doc, doc.positionAt(at));
    assert.ok(Array.isArray(items) && items.length > 20, 'a non-trivial top-level completion list came from the LSP server');
    const ifItem = items.find((i) => i.label === 'if');
    assert.ok(ifItem, 'keyword candidate present');
    assert.equal(ifItem.kind, mock.CompletionItemKind.Keyword, 'LSP keyword kind 14 → vscode Keyword 13');
    assert.equal(ifItem.detail, 'Jadeer 关键字');
    assert.equal(ifItem.sortText, '0_keyword_if');
    assert.equal(ifItem.filterText, 'if');
    assert.ok(ifItem.documentation instanceof mock.MarkdownString, 'documentation → MarkdownString');
    assert.ok(ifItem.documentation.value.length > 0);
    assert.equal(ifItem.range, undefined, 'LSP completion items never set a range');

    const printItem = items.find((i) => i.label === 'print');
    assert.ok(printItem, 'builtin print candidate present');
    assert.equal(printItem.kind, mock.CompletionItemKind.Function, 'LSP function kind 3 → vscode Function 2');
    assert.equal(printItem.detail, 'print(...)');
    assert.ok(printItem.insertText instanceof mock.SnippetString, 'insertTextFormat 2 → SnippetString');
    assert.equal(printItem.insertText.value, 'print(${1:value})');
    assert.equal(printItem.sortText, '2_api_print');
    assert.equal(printItem.filterText, 'print');
    assert.ok(printItem.documentation instanceof mock.MarkdownString);

    const localSymbol = items.find((i) => i.label === 'add');
    assert.ok(localSymbol, 'local symbol completion');
    assert.equal(localSymbol.kind, mock.CompletionItemKind.Function);

    // ---- hover -------------------------------------------------------------
    const addPos = doc.positionAt(doc.getText().indexOf('add(1, 2)') + 1);
    const hover = await mock.provider('hover').provideHover(doc, addPos);
    assert.ok(hover instanceof mock.Hover);
    assert.ok(hover.contents instanceof mock.MarkdownString);
    assert.ok(hover.contents.value.includes('func add(a: int, b: int) -> int:'), 'hover markdown comes from the shared core');
    assert.ok(hover.range instanceof mock.Range);
    assert.deepEqual([hover.range.start.line, hover.range.start.character, hover.range.end.line, hover.range.end.character], [10, 21, 10, 24]);
    // No information → undefined (inside a comment).
    const commentPos = doc.positionAt(doc.getText().indexOf('doc line one') + 3);
    const none = await mock.provider('hover').provideHover(doc, commentPos);
    assert.equal(none, undefined, 'null hover → undefined');

    // ---- definition --------------------------------------------------------
    const locations = await mock.provider('definition').provideDefinition(doc, addPos);
    assert.ok(Array.isArray(locations) && locations.length === 1);
    assert.ok(locations[0] instanceof mock.Location);
    assert.equal(locations[0].uri.toString(), doc.uri.toString());
    assert.deepEqual(
      [locations[0].range.start.line, locations[0].range.start.character, locations[0].range.end.line, locations[0].range.end.character],
      [6, 5, 6, 8], 'definition points at the declaration name in this document'
    );
    // A keyword has no definition → undefined.
    const noDef = await mock.provider('definition').provideDefinition(doc, doc.positionAt(doc.getText().indexOf('return') + 1));
    assert.equal(noDef, undefined);

    // ---- documentSymbol ----------------------------------------------------
    const symbols = await mock.provider('documentSymbol').provideDocumentSymbols(doc);
    assert.ok(Array.isArray(symbols));
    assert.deepEqual(symbols.map((s) => s.name), ['add', 'main']);
    for (const s of symbols) {
      assert.ok(s instanceof mock.DocumentSymbol);
      assert.equal(s.kind, mock.SymbolKind.Function, 'LSP SymbolKind.Function 12 → vscode SymbolKind.Function 11');
      assert.equal(s.detail, '');
      assert.ok(s.range instanceof mock.Range);
      assert.ok(s.selectionRange instanceof mock.Range);
      assert.ok(Array.isArray(s.children));
    }
    assert.deepEqual([symbols[0].range.start.line, symbols[0].range.start.character, symbols[0].range.end.line, symbols[0].range.end.character], [6, 0, 7, 16]);
    assert.deepEqual([symbols[0].selectionRange.start.line, symbols[0].selectionRange.start.character, symbols[0].selectionRange.end.line, symbols[0].selectionRange.end.character], [6, 5, 6, 8]);

    // ---- foldingRange ------------------------------------------------------
    const folds = await mock.provider('folding').provideFoldingRanges(doc);
    assert.ok(Array.isArray(folds));
    const foldKind = (r) => (r.kind === undefined ? null : r.kind);
    const importsFold = folds.find((r) => foldKind(r) === mock.FoldingRangeKind.Imports);
    assert.ok(importsFold, 'imports fold present');
    assert.deepEqual([importsFold.start, importsFold.end], [0, 1]);
    const commentFold = folds.find((r) => foldKind(r) === mock.FoldingRangeKind.Comment);
    assert.ok(commentFold, 'comment fold present');
    assert.deepEqual([commentFold.start, commentFold.end], [3, 4]);
    assert.ok(folds.some((r) => foldKind(r) === null && r.start === 6 && r.end === 7), 'plain block fold has no kind');
    for (const r of folds) assert.ok(r instanceof mock.FoldingRange);

    // ---- formatting stays local in LSP mode --------------------------------
    const edits = mock.provider('formatting').provideDocumentFormattingEdits(doc, { tabSize: 4 });
    assert.ok(Array.isArray(edits), 'formatting provider is local and synchronous');

    // The server never wrote anything into the workspace: only the mock's
    // in-memory document exists.
    assert.equal(h.runCheckCalls, 0, 'no legacy runCheck call in LSP mode');
    assert.ok(!h.textLogs().includes('[ERROR]'), 'no error logs: ' + h.textLogs());
  } finally {
    disposeHarness(h);
    await sleep(80);
  }
});

test('C04/E09 real server ready: the five local providers never touch activeService; formatting still uses the local core', async () => {
  const h = createHarness({ lsp: { enableDiagnostics: false } });
  try {
    const { mock, service } = h;
    const doc = mock.openDocument({ fsPath: path.join(tempDir('jadeer-ext-ready-'), 'main.jde'), text: FEATURE_TEXT });
    mock.setActiveEditor(doc);
    await waitReady(h);

    const calls = { completion: 0, hover: 0, definition: 0, documentSymbols: 0, foldingRanges: 0, format: 0 };
    service.completions = () => { calls.completion += 1; return [{ label: 'LOCAL_ONLY', kind: 'function' }]; };
    service.hover = () => { calls.hover += 1; return { markdown: 'LOCAL_HOVER', range: { start: 0, end: 1 } }; };
    service.definition = () => { calls.definition += 1; return { symbol: { nameRange: { start: 0, end: 1 } } }; };
    service.documentSymbols = () => { calls.documentSymbols += 1; return [{ name: 'LOCAL_SYMBOL', kind: 'function', range: { startLine: 0, startCharacter: 0, endLine: 0, endCharacter: 1 }, selectionRange: { startLine: 0, startCharacter: 0, endLine: 0, endCharacter: 1 }, children: [] }]; };
    service.foldingRanges = () => { calls.foldingRanges += 1; return [{ startLine: 0, endLine: 9 }]; };
    service.format = () => { calls.format += 1; return [{ start: 0, end: 0, newText: '' }]; };

    const addPos = doc.positionAt(doc.getText().indexOf('add(1, 2)') + 1);
    const items = await mock.provider('completion').provideCompletionItems(doc, addPos);
    assert.ok(items.length > 0);
    assert.ok(!items.some((i) => i.label === 'LOCAL_ONLY'), 'completion came from LSP, not the local fallback');
    const hover = await mock.provider('hover').provideHover(doc, addPos);
    assert.ok(hover && hover.contents.value !== 'LOCAL_HOVER');
    const loc = await mock.provider('definition').provideDefinition(doc, addPos);
    assert.ok(Array.isArray(loc) && loc.length === 1);
    const syms = await mock.provider('documentSymbol').provideDocumentSymbols(doc);
    assert.ok(syms.length > 0 && syms[0].name !== 'LOCAL_SYMBOL');
    const folds = await mock.provider('folding').provideFoldingRanges(doc);
    assert.ok(folds.length > 0 && !folds.some((f) => f.start === 0 && f.end === 9));
    assert.deepEqual(calls, { completion: 0, hover: 0, definition: 0, documentSymbols: 0, foldingRanges: 0, format: 0 },
      'no local language service call while ready');

    // Formatting is NOT suppressed in LSP mode: it still goes through the local core.
    const edits = mock.provider('formatting').provideDocumentFormattingEdits(doc, { tabSize: 4 });
    assert.equal(calls.format, 1, 'formatting used the local activeService');
    assert.ok(Array.isArray(edits) && edits.length === 1);
  } finally {
    disposeHarness(h);
    await sleep(80);
  }
});

// ============================================================ diagnostics (fake)

test('E07/E13 fake server: publishDiagnostics → single collection with frozen mapping; stale version dropped; empty clears; crash clears and re-publishes after restart', async () => {
  const h = createHarness({ fakePlan: ['manual'], lsp: { enableDiagnostics: true } });
  try {
    const { mock, clients } = h;
    await waitFor(() => clients.length === 1, 3000, 'first fake client creation');
    const client = clients[0];
    assert.equal(client.startCalls, 1);
    assert.equal(client.options.initializeParams.initializationOptions.enableDiagnostics, true);

    const doc = mock.openDocument({ fsPath: path.join(tempDir('jadeer-ext-diag-'), 'diag.jde'), text: 'func main() -> void:\n    print(x)\n' });
    mock.setActiveEditor(doc);
    // starting: local providers do not serve, no notification yet.
    assert.deepEqual(mock.provider('completion').provideCompletionItems(doc, doc.positionAt(0)), []);
    assert.equal(mock.provider('hover').provideHover(doc, doc.positionAt(0)), null);
    assert.deepEqual(await mock.provider('documentSymbol').provideDocumentSymbols(doc), []);
    assert.equal(client.notifications.length, 0, 'no didOpen before ready');

    client.resolveReady();
    await waitFor(() => client.notificationsOf('textDocument/didOpen').length === 1, 3000, 'didOpen after ready');
    await waitReady(h);
    assert.equal(mock.diagnosticCollections.length, 1, 'one collection even after ready + later crash');

    const uri = doc.uri.toString();
    const range = (line) => ({ start: { line, character: 2 }, end: { line, character: 5 } });
    client.publish({
      uri,
      version: doc.version,
      diagnostics: [
        { range: range(1), severity: 1, code: 'E1', source: 'jadeer-cli', message: 'error one', data: { phase: 'sema' } },
        { range: range(1), severity: 2, code: 42, source: 'jadeer-cli', message: 'warning two' },
        { range: range(0), severity: 3, code: 'I3', source: 'src', message: 'info three' },
        { range: range(0), severity: 4, code: 'H4', source: 'src', message: 'hint four' }
      ]
    });
    const published = mock.diagnosticsFor(doc);
    assert.equal(published.length, 4);
    assert.deepEqual(published.map((d) => d.severity),
      [mock.DiagnosticSeverity.Error, mock.DiagnosticSeverity.Warning, mock.DiagnosticSeverity.Information, mock.DiagnosticSeverity.Hint],
      'LSP severity 1..4 → vscode Error/Warning/Information/Hint');
    assert.equal(published[0].message, 'error one');
    assert.equal(published[0].source, 'jadeer-cli');
    assert.equal(published[0].code, 'E1');
    assert.equal(published[1].code, 42, 'numeric codes are preserved');
    assert.ok(published[0] instanceof mock.Diagnostic);
    assert.ok(published[0].range instanceof mock.Range);
    assert.deepEqual([published[0].range.start.line, published[0].range.start.character, published[0].range.end.line, published[0].range.end.character], [1, 2, 1, 5]);
    for (const d of published) assert.equal(d.data, undefined, 'LSP data is ignored');
    assert.equal(mock.diagnosticCollections.length, 1, 'still exactly one collection');
    assert.equal(mock.diagnosticCollections[0].map.size, 1, 'diagnostics are keyed by the publishDiagnostics uri');
    assert.equal(mock.latestStatus().text, 'Jadeer: 4 问题');

    // Stale version: params.version < current open document version → dropped.
    client.publish({ uri, version: doc.version - 1, diagnostics: [{ range: range(0), severity: 1, code: 'OLD', source: 's', message: 'stale' }] });
    assert.equal(mock.diagnosticsFor(doc).length, 4, 'stale-version publish is ignored');
    assert.ok(!mock.diagnosticsFor(doc).some((d) => d.code === 'OLD'));

    // A newer publish replaces the previous results entirely.
    client.publish({ uri, version: doc.version, diagnostics: [{ range: range(1), severity: 1, code: 'NEW', source: 'jadeer-cli', message: 'new one' }] });
    assert.deepEqual(mock.diagnosticsFor(doc).map((d) => d.code), ['NEW'], 'new publish replaces old results (no duplicates)');
    // Empty array clears the URI.
    client.publish({ uri, version: doc.version, diagnostics: [] });
    assert.deepEqual(mock.diagnosticsFor(doc), []);
    assert.equal(mock.latestStatus().text, 'Jadeer: LSP 就绪');

    // Publish again, then crash: collection is cleared immediately.
    client.publish({ uri, version: doc.version, diagnostics: [{ range: range(1), severity: 1, code: 'KEEP', source: 's', message: 'before crash' }] });
    assert.equal(mock.diagnosticsFor(doc).length, 1);
    client.crash();
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'crash clears diagnostics immediately');
    assert.equal(mock.diagnosticCollections.length, 1, 'crash does not create another collection');
    assert.equal(mock.registered.completion.length, 1);
    // A late publish from the dead client is ignored.
    client.publish({ uri, version: doc.version, diagnostics: [{ range: range(1), severity: 1, code: 'LATE', source: 's', message: 'late' }] });
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'late diagnostics from the crashed client are ignored');

    // Automatic restart after ~25ms creates client #2 (manual start).
    await waitFor(() => clients.length === 2, 3000, 'automatic restart client');
    const client2 = clients[1];
    assert.equal(h.factoryCalls, 2);
    // During restarting, local providers stay suppressed (never the legacy path).
    assert.deepEqual(mock.provider('completion').provideCompletionItems(doc, doc.positionAt(0)), []);
    client2.resolveReady();
    await waitFor(() => client2.notificationsOf('textDocument/didOpen').length === 1, 3000, 'didOpen resync after restart');
    assert.equal(client2.notificationsOf('textDocument/didOpen')[0].params.textDocument.uri, uri);
    assert.equal(client2.notificationsOf('textDocument/didOpen')[0].params.textDocument.text, doc.getText());
    await waitReady(h);
    client2.publish({ uri, version: doc.version, diagnostics: [{ range: range(1), severity: 1, code: 'AGAIN', source: 's', message: 'after restart' }] });
    assert.deepEqual(mock.diagnosticsFor(doc).map((d) => d.code), ['AGAIN'], 'new diagnostics publish after the restart');
    assert.equal(h.runCheckCalls, 0, 'legacy runCheck never called during crash/restart');
  } finally {
    disposeHarness(h);
    await sleep(30);
  }
});

// ============================================================ failure / fallback

test('C05/E09/E15 missing serverPath: fail-soft → local five providers fall back, formatting works, diagnostics empty, one info hint, no legacy runCheck, config fix recovers', async () => {
  const dir = tempDir('jadeer-ext-missing-');
  const missing = path.join(dir, 'does-not-exist', 'server.js');
  const h = createHarness({ lsp: { serverPath: missing, enableDiagnostics: true } });
  try {
    const { mock, service } = h;
    const doc = mock.openDocument({ fsPath: path.join(dir, 'main.jde'), text: FEATURE_TEXT });
    mock.setActiveEditor(doc);
    await waitFor(() => h.status() === 'Jadeer: LSP 不可用', 5000, 'failed state');
    assert.equal(h.factoryCalls, 0, 'no client is created when the server file is missing');
    assert.ok(h.textLogs().includes('missing or unreadable'), 'logs explain the missing server file: ' + h.textLogs());
    assert.ok(h.textLogs().includes('jadeer.lsp.serverPath'), 'logs mention the setting');
    assert.equal(h.infoDialogs, 1, 'exactly one non-modal info hint');
    assert.ok(mock.messages.error.length === 0, 'no modal error dialogs');

    // Local fallback: replace the shared service with sentinels to prove the
    // legacy providers serve the results (and NOT the LSP client).
    const calls = { completion: 0, hover: 0, definition: 0, documentSymbols: 0, foldingRanges: 0, format: 0 };
    service.completions = () => { calls.completion += 1; return [{ label: 'localFn', kind: 'function' }]; };
    service.hover = () => { calls.hover += 1; return { markdown: 'LOCAL_HOVER', range: { start: 0, end: 1 } }; };
    service.definition = () => { calls.definition += 1; return { symbol: { nameRange: { start: 0, end: 1 } } }; };
    service.documentSymbols = () => { calls.documentSymbols += 1; return [{ name: 'localSymbol', kind: 'function', range: { startLine: 0, startCharacter: 0, endLine: 0, endCharacter: 1 }, selectionRange: { startLine: 0, startCharacter: 0, endLine: 0, endCharacter: 1 }, children: [] }]; };
    service.foldingRanges = () => { calls.foldingRanges += 1; return [{ startLine: 0, endLine: 2 }]; };
    service.format = () => { calls.format += 1; return [{ start: 0, end: 0, newText: 'X' }]; };

    const items = mock.provider('completion').provideCompletionItems(doc, doc.positionAt(4));
    assert.ok(Array.isArray(items), 'legacy completion is served synchronously after failure');
    assert.equal(items[0].label, 'localFn');
    assert.equal(mock.provider('hover').provideHover(doc, doc.positionAt(4)).contents.value, 'LOCAL_HOVER');
    assert.equal(mock.provider('definition').provideDefinition(doc, doc.positionAt(4)).uri.toString(), doc.uri.toString());
    assert.equal(mock.provider('documentSymbol').provideDocumentSymbols(doc)[0].name, 'localSymbol');
    assert.deepEqual(mock.provider('folding').provideFoldingRanges(doc).map((r) => r.start), [0]);
    const edits = mock.provider('formatting').provideDocumentFormattingEdits(doc, { tabSize: 4 });
    assert.equal(edits.length, 1, 'formatting still works in failed state');
    assert.deepEqual(calls, { completion: 1, hover: 1, definition: 1, documentSymbols: 1, foldingRanges: 1, format: 1 });
    assert.equal(h.runCheckCalls, 0, 'failed LSP mode still never runs legacy diagnostics');

    // Driving every legacy trigger must not start the old CLI path either.
    mock.changeDocument(doc, FEATURE_TEXT + '\n');
    mock.saveDocument(doc);
    await mock.executeCommand('jadeer.toolkit.checkNow');
    mock.fireDidChangeConfiguration();
    await sleep(80);
    assert.equal(h.runCheckCalls, 0, 'open/change/save/checkNow/config never call activeService.diagnostics.runCheck');
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'diagnostics stay empty in failed state');
    assert.equal(mock.latestStatus().text, 'Jadeer: LSP 不可用', 'status never claims ok/LSP ready');

    // Fix the setting → config change restarts → real server becomes ready.
    const lspReal = { serverPath: SERVER_PATH };
    h.setLsp(lspReal);
    h.fireConfigurationChange();
    await waitReady(h);
    assert.ok(h.textLogs().includes('LSP server ready'), 'the real server started after fixing serverPath');
    const readyItems = await mock.provider('completion').provideCompletionItems(doc, doc.positionAt(4));
    assert.ok(readyItems.length > 0 && readyItems[0].label !== 'localFn', 'LSP results are back after recovery');
    assert.equal(h.runCheckCalls, 0);
  } finally {
    disposeHarness(h);
    removeDir(dir);
    await sleep(120);
  }
});

test('C02 hard gate: with jadeer.lsp.enabled=true the legacy diagnostics.runCheck is called 0 times in starting, ready, restarting and failed states', async () => {
  const h = createHarness({
    fakePlan: ['manual'],
    lsp: { enableDiagnostics: true },
    toolkit: { enableDiagnostics: true, debounceMs: 0 },
    timings: { autoRestartDelayMs: 20, maxAutoRestarts: 2, stableWindowMs: 60000 }
  });
  try {
    const { mock, clients } = h;
    const dir = tempDir('jadeer-ext-gate-');
    // ---- starting ---------------------------------------------------------
    const doc = mock.openDocument({ fsPath: path.join(dir, 'main.jde'), text: DIAG_TEXT });
    mock.setActiveEditor(doc);
    mock.changeDocument(doc, DIAG_TEXT + '\n');
    mock.saveDocument(doc);
    await mock.executeCommand('jadeer.toolkit.checkNow');
    await sleep(60);
    assert.equal(h.runCheckCalls, 0, 'starting: no legacy check');

    // ---- ready ------------------------------------------------------------
    clients[0].resolveReady();
    await waitReady(h);
    mock.changeDocument(doc, DIAG_TEXT + '\n\n');
    mock.saveDocument(doc);
    await mock.executeCommand('jadeer.toolkit.checkNow');
    mock.fireDidChangeConfiguration(); // no actual config change → no restart
    await sleep(60);
    assert.equal(h.runCheckCalls, 0, 'ready: no legacy check');
    assert.equal(clients[0].notificationsOf('textDocument/didSave').length >= 2, true, 'checkNow maps to an LSP didSave notification');
    assert.equal(clients.length, 1, 'irrelevant config event does not restart');
    const firstClient = clients[0];

    // ---- restarting (after a crash, before the automatic restart) ----------
    firstClient.crash();
    await sleep(5);
    mock.changeDocument(doc, DIAG_TEXT + '\n   \n');
    mock.saveDocument(doc);
    await mock.executeCommand('jadeer.toolkit.checkNow');
    await sleep(5);
    assert.equal(h.runCheckCalls, 0, 'restarting: no legacy check');
    await waitFor(() => clients.length === 2, 3000, 'automatic restart client #2');
    // ---- failed (reject every automatic restart until the budget is spent) -
    let index = 1;
    for (let guard = 0; guard < 10; guard += 1) {
      if (h.status() === 'Jadeer: LSP 不可用') break;
      const c = clients[index];
      if (!c) { await sleep(10); continue; }
      c.rejectStart(new Error('fake start failure ' + index));
      index += 1;
      await waitFor(() => clients.length > index || h.status() === 'Jadeer: LSP 不可用', 3000, 'next restart attempt');
    }
    assert.equal(h.status(), 'Jadeer: LSP 不可用', 'budget exhausted → failed');
    assert.equal(clients.length, 1 + 2, 'crash + 2 automatic restart attempts (maxAutoRestarts=2)');
    assert.equal(h.infoDialogs, 1, 'one non-modal info hint at most');

    mock.changeDocument(doc, DIAG_TEXT + '#\n');
    mock.saveDocument(doc);
    await mock.executeCommand('jadeer.toolkit.checkNow');
    mock.fireDidChangeConfiguration();
    await sleep(80);
    assert.equal(h.runCheckCalls, 0, 'failed: still no legacy check');
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'failed LSP diagnostics stay empty');

    // resetService in failed state maps to an LSP restart (never the old service path).
    await mock.executeCommand('jadeer.toolkit.resetService');
    await waitFor(() => clients.length === 4, 3000, 'resetService client');
    assert.equal(h.service.diagnostics.runCheck && h.runCheckCalls, 0);

    // open a second document in the failed/starting state as well
    const doc2 = mock.openDocument({ fsPath: path.join(dir, 'second.jde'), text: DIAG_TEXT });
    mock.setActiveEditor(doc2);
    mock.changeDocument(doc2, DIAG_TEXT + '\n');
    mock.saveDocument(doc2);
    await sleep(60);
    assert.equal(h.runCheckCalls, 0, 'new document events never fall back to legacy runCheck');
    assert.equal(h.serviceCalls.format, 0);
  } finally {
    disposeHarness(h);
    await sleep(80);
  }
});

// ============================================================ E08 sync forwarding

test('E08 fake client: open/change/save/close are forwarded as full-text didOpen/didChange/didSave/didClose with correct URIs, versions and texts', async () => {
  const h = createHarness({ fakePlan: ['manual'], lsp: { enableDiagnostics: true } });
  try {
    const { mock, clients } = h;
    await waitFor(() => clients.length === 1, 3000, 'first fake client creation');
    const client = clients[0];
    const dir = tempDir('jadeer-ext-sync-');
    const doc = mock.openDocument({ fsPath: path.join(dir, 'main.jde'), text: 'func main() -> void:\n    print(1)\n', version: 1 });
    mock.setActiveEditor(doc);
    // opened before the server is ready: nothing sent yet
    assert.equal(client.notifications.length, 0);

    client.resolveReady();
    await waitFor(() => client.notificationsOf('textDocument/didOpen').length === 1, 3000, 'initial didOpen');
    await waitReady(h);
    const uri = doc.uri.toString();
    const open0 = client.notificationsOf('textDocument/didOpen')[0].params.textDocument;
    assert.deepEqual(open0, { uri, languageId: 'jadeer', version: 1, text: doc.getText() });

    // change → full text (one contentChange, no range/rangeLength), version bumped
    const nextText = 'func main() -> void:\n    print(2)\n';
    mock.changeDocument(doc, nextText);
    const changes = client.notificationsOf('textDocument/didChange');
    assert.equal(changes.length, 1);
    assert.deepEqual(changes[0].params, { textDocument: { uri, version: 2 }, contentChanges: [{ text: nextText }] });
    assert.equal(changes[0].params.contentChanges[0].range, undefined);
    assert.equal('rangeLength' in changes[0].params.contentChanges[0], false);

    // save → didSave with the uri only (includeText:false; never the text)
    mock.saveDocument(doc);
    const saves = client.notificationsOf('textDocument/didSave');
    assert.equal(saves.length, 1);
    assert.deepEqual(saves[0].params, { textDocument: { uri } });
    assert.deepEqual(Object.keys(saves[0].params.textDocument), ['uri']);

    // a second change then close
    mock.changeDocument(doc, nextText + '\n');
    assert.equal(client.notificationsOf('textDocument/didChange').length, 2);
    assert.equal(client.notificationsOf('textDocument/didChange')[1].params.textDocument.version, 3);
    client.publish({ uri, version: 3, diagnostics: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code: 'C', source: 's', message: 'm' }] });
    assert.equal(mock.diagnosticsFor(doc).length, 1);
    mock.closeDocument(doc);
    const closes = client.notificationsOf('textDocument/didClose');
    assert.equal(closes.length, 1);
    assert.deepEqual(closes[0].params, { textDocument: { uri } });
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'closing a document clears its diagnostics');

    // Non-jadeer documents are never synchronized.
    const other = mock.openDocument({ fsPath: path.join(dir, 'notes.txt'), text: 'hello', languageId: 'plaintext' });
    mock.changeDocument(other, 'hello2');
    mock.saveDocument(other);
    mock.closeDocument(other);
    assert.equal(client.notifications.filter((n) => n.params && n.params.textDocument && n.params.textDocument.uri === other.uri.toString()).length, 0);
    assert.equal(client.notificationsOf('textDocument/didChange').length, 2, 'plaintext change was not forwarded');

    // A document opened while ready is sent immediately.
    const doc2 = mock.openDocument({ fsPath: path.join(dir, 'second.jde'), text: 'var x: int = 1\n', version: 7 });
    assert.equal(client.notificationsOf('textDocument/didOpen').length, 2);
    assert.equal(client.notificationsOf('textDocument/didOpen')[1].params.textDocument.version, 7);
    assert.equal(client.notificationsOf('textDocument/didOpen')[1].params.textDocument.text, 'var x: int = 1\n');
    mock.closeDocument(doc2);
    assert.equal(h.runCheckCalls, 0);
  } finally {
    disposeHarness(h);
    await sleep(30);
  }
});

// ============================================================ E10 config

test('E10 configuration: frozen clamps reach initializationOptions; every LSP setting and toolkit.cliPath restarts the server; enabled false↔true stops/starts it and old diagnostics return only after disable', async () => {
  const h = createHarness({
    fakePlan: ['ready'],
    toolkit: { cliPath: 'C:/Program Files/Jadeer/jadeer.exe', enableDiagnostics: true, debounceMs: 0, checkTimeoutMs: 777 },
    lsp: { enabled: true, enableDiagnostics: true, diagnosticDebounceMs: 'not-a-number', checkTimeoutMs: 5, maxDocumentChars: 999999999, nodePath: '   ', serverPath: '   ' }
  });
  try {
    const { mock, clients } = h;
    await waitFor(() => clients.length === 1, 3000, 'first client');
    const first = clients[0];
    const init0 = first.options.initializeParams;
    const io0 = init0.initializationOptions;
    assert.deepEqual(io0, {
      cliPath: 'C:/Program Files/Jadeer/jadeer.exe',
      enableDiagnostics: true,
      diagnosticDebounceMs: 300, // invalid → default
      checkTimeoutMs: 1000, // 5 → clamped to 1000
      maxDocumentChars: 10000000 // clamped
    }, 'invalid values fall back to defaults and out-of-range values are clamped');
    assert.equal(Object.prototype.hasOwnProperty.call(io0, 'enabled'), false, 'enabled is client-side only');
    assert.equal(Object.prototype.hasOwnProperty.call(io0, 'nodePath'), false);
    assert.equal(Object.prototype.hasOwnProperty.call(io0, 'serverPath'), false);
    assert.equal(init0.processId, process.pid);
    assert.equal(init0.clientInfo.name, 'jadeer-vscode');
    assert.deepEqual(init0.capabilities.general.positionEncodings, ['utf-16']);
    assert.equal(init0.capabilities.textDocument.completion.completionItem.snippetSupport, true);
    assert.deepEqual(init0.capabilities.textDocument.hover.contentFormat, ['markdown']);
    assert.equal(init0.rootUri, null);
    assert.equal(init0.workspaceFolders, null);
    assert.equal(first.options.cwd, ROOT, 'server cwd = extension root');
    assert.ok(/lsp[\\/]server\.js$/.test(first.options.serverPath), 'blank serverPath resolves to <extensionRoot>/lsp/server.js');

    const doc = mock.openDocument({ fsPath: path.join(tempDir('jadeer-ext-config-'), 'main.jde'), text: 'func main() -> void:\n    pass\n' });
    mock.setActiveEditor(doc);
    await waitReady(h);

    // ---- toolkit-only settings do NOT restart the LSP server --------------
    h.setToolkit({ enableDiagnostics: false, debounceMs: 5000, checkTimeoutMs: 99999 });
    h.fireConfigurationChange();
    await sleep(50);
    assert.equal(clients.length, 1, 'toolkit.enableDiagnostics/debounceMs/checkTimeoutMs are inactive while LSP is enabled');

    // ---- each LSP setting (and reused toolkit.cliPath) restarts -----------
    let expected = 1;
    const change = async (patchLsp, patchToolkit, verify) => {
      if (patchLsp) h.setLsp(patchLsp);
      if (patchToolkit) h.setToolkit(patchToolkit);
      h.fireConfigurationChange();
      expected += 1;
      await waitFor(() => clients.length === expected, 3000, 'restart for config change #' + expected);
      const c = clients[expected - 1];
      await waitFor(() => h.status() === 'Jadeer: LSP 就绪', 3000, 'ready after config change');
      if (verify) verify(c.options);
    };
    await change({ enableDiagnostics: false }, null, (o) => {
      assert.equal(o.initializeParams.initializationOptions.enableDiagnostics, false);
      assert.equal(o.initializeParams.initializationOptions.cliPath, 'C:/Program Files/Jadeer/jadeer.exe');
    });
    await change({ diagnosticDebounceMs: 1234 }, null, (o) => assert.equal(o.initializeParams.initializationOptions.diagnosticDebounceMs, 1234));
    await change({ checkTimeoutMs: 4321 }, null, (o) => assert.equal(o.initializeParams.initializationOptions.checkTimeoutMs, 4321));
    await change({ maxDocumentChars: 777 }, null, (o) => assert.equal(o.initializeParams.initializationOptions.maxDocumentChars, 777));
    await change({ nodePath: process.execPath }, null, (o) => assert.equal(o.nodePath, process.execPath));
    await change({ serverPath: path.join(ROOT, 'package.json') }, null, (o) => assert.equal(o.serverPath, path.join(ROOT, 'package.json')));
    await change(null, { cliPath: 'C:/tools with space/✓/jadeer.exe' }, (o) => assert.equal(o.initializeParams.initializationOptions.cliPath, 'C:/tools with space/✓/jadeer.exe'));

    for (let i = 0; i < clients.length - 1; i += 1) {
      assert.ok(clients[i].stopCalls >= 1, 'old client #' + i + ' was stopped before/at restart');
    }
    assert.equal(clients[clients.length - 1].state, 'ready');
    assert.equal(mock.diagnosticCollections.length, 1, 'restarts never create a second collection');
    assert.equal(mock.registered.completion.length, 1, 'restarts never register a second provider');

    // ---- enabled true → false: stop the server, clear diagnostics, resume legacy diagnostics ----
    const current = clients[clients.length - 1];
    current.publish({ uri: doc.uri.toString(), version: doc.version, diagnostics: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code: 'X', source: 's', message: 'm' }] });
    assert.equal(mock.diagnosticsFor(doc).length, 1);
    h.setLsp({ enabled: false });
    h.setToolkit({ enableDiagnostics: true, debounceMs: 0 });
    h.fireConfigurationChange();
    await waitFor(() => current.stopCalls >= 1, 3000, 'server stopped after disabling LSP');
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'disabling clears LSP diagnostics');
    await waitFor(() => h.runCheckCalls > 0, 5000, 'legacy diagnostics resume after jadeer.lsp.enabled=false');
    assert.ok(mock.provider('completion').provideCompletionItems(doc, doc.positionAt(4)) instanceof Array, 'legacy providers serve synchronously again');
    const legacyCount = h.runCheckCalls;
    assert.equal(clients.length, expected, 'no new LSP client is created while disabled');

    // ---- enabled false → true: the server starts again and local providers are suppressed ----
    h.setLsp({ enabled: true, enableDiagnostics: false });
    h.fireConfigurationChange();
    expected += 1;
    await waitFor(() => clients.length === expected, 4000, 'client created after re-enabling LSP');
    const reEnabled = clients[expected - 1];
    // Let it become ready (fakePlan 'ready' auto-starts).
    await waitReady(h);
    const reEnabledSymbols = await mock.provider('documentSymbol').provideDocumentSymbols(doc);
    assert.equal(reEnabledSymbols[0].name, 'outer', 'the fake LSP result is served again after re-enabling (local provider is suppressed)');
    assert.equal(reEnabled.stopCalls, 0);
    await sleep(40);
    assert.equal(h.runCheckCalls, legacyCount, 'legacy checks are not restarted while LSP is enabled again');
    assert.equal(reEnabled.options.initializeParams.initializationOptions.enableDiagnostics, false);
  } finally {
    disposeHarness(h);
    await sleep(80);
  }
});
