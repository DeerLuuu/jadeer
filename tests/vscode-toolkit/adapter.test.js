'use strict';

// T-VSC-P15 / N03 / N04 / N09 / N10 / N11 / GC04 / GC05 / GC06 —
// adapter tests driven through mock-vscode.js and createProviders().

const { test } = require('node:test');
const assert = require('node:assert/strict');
const path = require('path');
const Module = require('module');
const { createMockVscode, applyTextEdits } = require('./mock-vscode');
const { createToolkitService } = require('../../src/vscode/service');
const { createProviders } = require('../../extension.js');

const flush = () => new Promise((resolve) => setImmediate(resolve));
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return { promise, resolve, reject };
}

function defaultConfig(overrides) {
  return Object.assign({
    cliPath: 'jadeer-test-cli',
    enableDiagnostics: true,
    debounceMs: 0,
    checkTimeoutMs: 10000,
    enableFormatting: true,
    maxAnalysisChars: 400000,
    // These legacy adapter tests exercise the jadeer.lsp.enabled=false branch
    // (contract §8.4): the pre-LSP toolkit must behave exactly as before.
    // The LSP-enabled branches live in tests/vscode-toolkit/lsp-*.test.js.
    lsp: { enabled: false }
  }, overrides || {});
}

function setup(service, options) {
  const opts = options || {};
  const mock = opts.mock || createMockVscode();
  let config = defaultConfig(opts.config);
  const logs = [];
  const infoMessages = [];
  const errorMessages = [];
  let showOutputCount = 0;
  const env = {
    log: (level, message) => logs.push({ level, message }),
    getConfig: () => config,
    showOutput: () => { showOutputCount += 1; if (opts.throwOnShowOutput) throw new Error('show output failed'); },
    showInformationMessage: (message, ...items) => { infoMessages.push({ message, items }); return Promise.resolve(undefined); },
    showErrorMessage: (message) => { errorMessages.push(message); return Promise.resolve(undefined); },
    createService: opts.createService
  };
  const result = createProviders(mock, service, env);
  return {
    mock, env, logs, infoMessages, errorMessages, subscriptions: result.subscriptions,
    setConfig(next) { config = Object.assign({}, config, next); },
    getConfig: () => config,
    get showOutputCount() { return showOutputCount; }
  };
}

function createDiagnosticsFake() {
  const calls = { runCheck: [], setDocument: [], removeDocument: [], cancelAll: 0, dispose: 0 };
  const service = {
    calls,
    diagnostics: {
      runCheck(params) {
        const d = deferred();
        calls.runCheck.push({ params, deferred: d });
        return d.promise;
      },
      cancelAll() { calls.cancelAll += 1; }
    },
    setDocument(p) { calls.setDocument.push(p); },
    removeDocument(p) { calls.removeDocument.push(p); },
    dispose() { calls.dispose += 1; },
    completions() { return []; },
    hover() { return null; },
    definition() { return null; },
    documentSymbols() { return []; },
    foldingRanges() { return []; },
    format() { return []; }
  };
  return service;
}

function fileDoc(mock, fsPath, text, languageId) {
  return mock.createDocument({ fsPath, text, languageId: languageId || 'jadeer' });
}

function result(kind, diagnostics) {
  return { kind, exitCode: kind === 'clean' ? 0 : (kind === 'diagnostics' ? 1 : null), diagnostics: diagnostics || [], stderr: 'stderr-' + kind };
}

// ------------------------------------------------------------------ registration

test('registration: all seven providers, three commands, diagnostics collection, status bar (priority 100), listeners', () => {
  const fake = createDiagnosticsFake();
  const t = setup(fake, { config: { enableDiagnostics: true } });
  const { mock } = t;

  assert.equal(mock.registered.completion.length, 1);
  assert.equal(mock.registered.completion[0].selector, 'jadeer');
  assert.deepEqual(mock.registered.completion[0].triggers, ['.', '@']);
  assert.equal(mock.registered.hover.length, 1);
  assert.equal(mock.registered.hover[0].selector, 'jadeer');
  assert.equal(mock.registered.definition.length, 1);
  assert.equal(mock.registered.definition[0].selector, 'jadeer');
  assert.equal(mock.registered.documentSymbol.length, 1);
  assert.equal(mock.registered.documentSymbol[0].selector, 'jadeer');
  assert.equal(mock.registered.folding.length, 1);
  assert.equal(mock.registered.folding[0].selector, 'jadeer');
  assert.equal(mock.registered.formatting.length, 1);
  assert.equal(mock.registered.rangeFormatting.length, 1);

  for (const name of ['jadeer.toolkit.checkNow', 'jadeer.toolkit.showOutput', 'jadeer.toolkit.resetService']) {
    assert.equal(typeof mock.registeredCommands.get(name), 'function', 'command registered: ' + name);
  }
  assert.equal(mock.diagnosticCollections.length, 1);
  assert.equal(mock.diagnosticCollections[0].name, 'jadeer');

  assert.equal(mock.statusBarItems.length, 1);
  const bar = mock.statusBarItems[0];
  assert.equal(bar.priority, 100);
  assert.equal(bar.command, 'jadeer.toolkit.showOutput');
  assert.equal(bar.shown, false, 'hidden while no jadeer document is active');

  // All returned subscriptions are Disposables.
  assert.ok(Array.isArray(t.subscriptions));
  assert.ok(t.subscriptions.length >= 10);
  for (const d of t.subscriptions) assert.equal(typeof d.dispose, 'function');
  assert.equal(fake.calls.runCheck.length, 0);
  assert.deepEqual(t.logs.filter((l) => l.level === 'error'), []);
});

test('enableFormatting=false does not register the formatting providers; enableDiagnostics=false creates no collection and runs no checks', () => {
  const offFormat = setup(createDiagnosticsFake(), { config: { enableFormatting: false, enableDiagnostics: true } });
  assert.equal(offFormat.mock.registered.formatting.length, 0);
  assert.equal(offFormat.mock.registered.rangeFormatting.length, 0);
  assert.equal(offFormat.mock.registered.completion.length, 1);
  assert.equal(offFormat.mock.registered.hover.length, 1);
  assert.equal(offFormat.mock.diagnosticCollections.length, 1);

  const fake = createDiagnosticsFake();
  const offDiag = setup(fake, { config: { enableDiagnostics: false } });
  assert.equal(offDiag.mock.diagnosticCollections.length, 0);
  assert.equal(offDiag.mock.registered.formatting.length, 1);
  const doc = offDiag.mock.openDocument({ fsPath: 'S:/p/a.jde', text: 'func main() -> void:\n    pass\n' });
  offDiag.mock.setActiveEditor(doc);
  offDiag.mock.changeDocument(doc, 'func main() -> void:\n    print(1)\n');
  offDiag.mock.saveDocument(doc);
  offDiag.mock.fireDidChangeConfiguration();
  assert.equal(fake.calls.runCheck.length, 0, 'no check is started when diagnostics are disabled');
  assert.equal(offDiag.mock.diagnosticsFor(doc).length, 0);

  // enableDiagnostics=false must also not break the other providers.
  const items = offDiag.mock.provider('completion').provideCompletionItems(doc, doc.positionAt(doc.getText().length));
  assert.ok(Array.isArray(items));
});

// ------------------------------------------------------------------ provider mapping

const DOC_TEXT = [
  'from std.fs import read_text',
  'from std.env import args',
  '',
  '## Adds two values.',
  'func add(a: int, b: int) -> int:',
  '    return a + b',
  '',
  '## A player',
  '## second doc line',
  'class Player:',
  '    ## hit points',
  '    var hp: int = 100',
  '    signal fired(x: int)',
  '    func heal(n: int) -> int:',
  '        return self.hp + n',
  '    enum Mode { FAST, SLOW }',
  '',
  'interface Named:',
  '    func title() -> String',
  '',
  'trait Loud:',
  '    func greet() -> String:',
  '        return "hi"',
  '',
  'const K: int = 1',
  'var g: int = 0',
  '',
  'func main() -> void:',
  '    var p: Player = Player.new()',
  '    var total: int = add(1, 2)',
  '    std.',
  '    std.fs.',
  '    @',
  '    from std.env import ',
  ''
].join('\n');

function providerDoc() {
  const mock = createMockVscode();
  const service = createToolkitService();
  const t = setup(service, { mock, config: { enableDiagnostics: false } });
  const doc = mock.openDocument({ fsPath: 'S:/proj/main.jde', text: DOC_TEXT });
  mock.setActiveEditor(doc);
  return { mock, service, t, doc };
}

function completionAt(doc, needle, add) {
  const at = DOC_TEXT.indexOf(needle) + (add === undefined ? needle.length : add);
  return { offset: at, position: doc.positionAt(at) };
}

test('P15: completion provider maps candidates to CompletionItem (kinds, snippets, documentation, sortText)', () => {
  const { mock, doc } = providerDoc();
  const provider = mock.provider('completion');

  // std. → fs/env/async/text/num/bytes with Kind TypeParameter for kind 'type'
  {
    const at = completionAt(doc, '    std.\n', '    std.'.length);
    const items = provider.provideCompletionItems(doc, at.position, { isCancellationRequested: false }, {});
    assert.deepEqual(items.map((i) => i.label).sort(), ['async', 'bytes', 'env', 'fs', 'num', 'text']);
    for (const item of items) {
      assert.ok(item instanceof mock.CompletionItem);
      assert.equal(item.kind, mock.CompletionItemKind.TypeParameter);
      assert.equal(item.sortText, '1_type_' + item.label);
      assert.ok(item.documentation instanceof mock.MarkdownString);
      assert.ok(item.documentation.value.includes('std.' + item.label));
    }
  }
  // std.fs. → read_text/write_text with snippet insertText & documentation
  {
    const at = completionAt(doc, '    std.fs.\n', '    std.fs.'.length);
    const items = provider.provideCompletionItems(doc, at.position);
    assert.deepEqual(items.map((i) => i.label).sort(), ['read_bytes', 'read_text', 'write_bytes', 'write_text']);
    for (const item of items) {
      assert.equal(item.kind, mock.CompletionItemKind.Function);
      assert.ok(item.insertText instanceof mock.SnippetString);
      assert.ok(item.insertText.value.includes('${1:'));
      assert.equal(item.detail, 'std.fs.' + item.label);
      assert.ok(item.documentation instanceof mock.MarkdownString);
      assert.equal(item.sortText, '2_api_' + item.label);
    }
  }
  // annotation @ → @export/@tool as Property; insertText omits the @
  {
    const at = completionAt(doc, '    @\n', '    @'.length);
    const items = provider.provideCompletionItems(doc, at.position);
    assert.deepEqual(items.map((i) => i.label), ['@export', '@tool']);
    for (const item of items) {
      assert.equal(item.kind, mock.CompletionItemKind.Property);
      assert.ok(item.insertText instanceof mock.SnippetString);
      assert.ok(!item.insertText.value.startsWith('@'));
    }
  }
  // top-level (at the newline right after the closing parenthesis of a call): keywords, types, functions, locals
  {
    const at = completionAt(doc, 'add(1, 2)', 'add(1, 2)'.length);
    const position = at.position;
    const items = provider.provideCompletionItems(doc, position);
    const byLabel = new Map(items.map((i) => [i.label, i]));
    assert.equal(byLabel.get('func').kind, mock.CompletionItemKind.Keyword);
    assert.equal(byLabel.get('func').sortText, '0_keyword_func');
    assert.equal(byLabel.get('int').kind, mock.CompletionItemKind.TypeParameter);
    assert.equal(byLabel.get('print').kind, mock.CompletionItemKind.Function);
    assert.ok(byLabel.get('print').insertText.value.includes('${1:value}'));
    assert.equal(byLabel.get('add').kind, mock.CompletionItemKind.Function);
    assert.ok(byLabel.get('add').sortText.startsWith('3_local_'));
    assert.equal(byLabel.get('add').documentation.value.includes('Adds two values.'), true);
    assert.equal(byLabel.get('Player').kind, mock.CompletionItemKind.Class);
    assert.ok(!byLabel.has('Object'));
    assert.ok(!byLabel.has('LLM'));
    assert.ok(!byLabel.has('@prompt'));
  }
  // non-jadeer documents are ignored
  {
    const other = mock.createDocument({ fsPath: 'S:/proj/a.txt', text: 'std.', languageId: 'plaintext' });
    assert.deepEqual(provider.provideCompletionItems(other, other.positionAt(4)), []);
  }
});

test('P15: hover / definition providers return mapped vscode.Hover and vscode.Location objects', () => {
  const { mock, doc } = providerDoc();
  const callAt = DOC_TEXT.lastIndexOf('add(1, 2)') + 1;

  const hover = mock.provider('hover').provideHover(doc, doc.positionAt(callAt));
  assert.ok(hover instanceof mock.Hover);
  assert.ok(hover.contents instanceof mock.MarkdownString);
  assert.ok(hover.contents.value.includes('func add(a: int, b: int) -> int:'));
  assert.ok(hover.contents.value.includes('Adds two values.'));
  const tokenStart = DOC_TEXT.lastIndexOf('add(1, 2)');
  assert.equal(hover.range.start.line, doc.positionAt(tokenStart).line);
  assert.equal(hover.range.start.character, doc.positionAt(tokenStart).character);
  assert.equal(hover.range.end.character, doc.positionAt(tokenStart + 3).character);

  const def = mock.provider('definition').provideDefinition(doc, doc.positionAt(callAt));
  assert.ok(def instanceof mock.Location);
  assert.equal(def.uri, doc.uri);
  assert.ok(def.range instanceof mock.Range);
  const declLine = DOC_TEXT.split('\n').findIndex((l) => l.startsWith('func add('));
  assert.equal(def.range.start.line, declLine);
  assert.equal(def.range.start.character, 5, "column of 'add' in 'func add('");
  assert.equal(def.range.end.character, 8);

  // hover inside a string → null (no throw)
  const strDoc = mock.openDocument({ fsPath: 'S:/proj/s.jde', text: 'func f() -> void:\n    var s: String = "func print"\n' });
  const strAt = strDoc.getText().indexOf('func print') + 2;
  assert.equal(mock.provider('hover').provideHover(strDoc, strDoc.positionAt(strAt)), null);
  // definition of an unresolvable foreign name → null
  const impDoc = mock.openDocument({ fsPath: 'S:/proj/i.jde', text: 'from utils import double\nfunc main() -> void:\n    print(double(1))\n' });
  assert.equal(mock.provider('definition').provideDefinition(impDoc, impDoc.positionAt(impDoc.getText().lastIndexOf('double') + 1)), null);
});

test('P15: document symbols provider maps kind vocabulary and the children hierarchy to vscode.DocumentSymbol', () => {
  const { mock, doc } = providerDoc();
  const tree = mock.provider('documentSymbol').provideDocumentSymbols(doc);
  assert.ok(Array.isArray(tree));
  const byName = new Map(tree.map((n) => [n.name, n]));
  assert.ok(byName.has('add'));
  assert.ok(byName.has('Player'));
  assert.ok(byName.has('main'));
  for (const node of tree) {
    assert.ok(node instanceof mock.DocumentSymbol);
    assert.ok(node.range instanceof mock.Range);
    assert.ok(node.selectionRange instanceof mock.Range);
    assert.ok(Array.isArray(node.children));
  }
  assert.equal(byName.get('add').kind, mock.SymbolKind.Function);
  assert.equal(byName.get('Player').kind, mock.SymbolKind.Class);
  assert.equal(byName.get('Loud').kind, mock.SymbolKind.Interface);
  assert.equal(byName.get('Named').kind, mock.SymbolKind.Interface);
  assert.equal(byName.get('K').kind, mock.SymbolKind.Constant);
  assert.equal(byName.get('g').kind, mock.SymbolKind.Variable);
  assert.equal(byName.get('main').kind, mock.SymbolKind.Function);

  const player = byName.get('Player');
  const children = new Map(player.children.map((n) => [n.name, n]));
  assert.equal(children.get('hp').kind, mock.SymbolKind.Property);
  assert.equal(children.get('fired').kind, mock.SymbolKind.Event);
  assert.equal(children.get('heal').kind, mock.SymbolKind.Method);
  assert.equal(children.get('Mode').kind, mock.SymbolKind.Enum);
  const modeChildren = children.get('Mode').children.map((n) => n.name);
  assert.deepEqual(modeChildren, ['FAST', 'SLOW']);
  for (const n of children.get('Mode').children) assert.equal(n.kind, mock.SymbolKind.EnumMember);
  // selectionRange is inside range
  for (const node of tree) {
    assert.ok(node.range.start.line <= node.selectionRange.start.line);
    assert.ok(node.selectionRange.end.line <= node.range.end.line);
  }
});

test('P15: folding provider maps kinds to vscode.FoldingRangeKind or omits the kind', () => {
  const { mock, doc } = providerDoc();
  const ranges = mock.provider('folding').provideFoldingRanges(doc);
  assert.ok(Array.isArray(ranges));
  assert.ok(ranges.length > 0);
  for (const r of ranges) {
    assert.ok(r instanceof mock.FoldingRange);
    assert.equal(typeof r.start, 'number');
    assert.equal(typeof r.end, 'number');
    assert.ok(r.end > r.start);
  }
  assert.ok(ranges.some((r) => r.kind === mock.FoldingRangeKind.Imports), 'imports group from lines 0-1');
  assert.ok(ranges.some((r) => r.kind === mock.FoldingRangeKind.Comment), 'doc comment block');
  assert.ok(ranges.some((r) => r.kind === undefined), 'indent blocks without a kind');
  // A single import line / single comment line gives no such range.
  const simple = mock.openDocument({ fsPath: 'S:/proj/simple.jde', text: 'from std.fs import read_text\n## lone doc\nvar x: int = 1\n' });
  const simpleRanges = mock.provider('folding').provideFoldingRanges(simple);
  assert.deepEqual(simpleRanges, []);
});

test('P15: document & range formatting providers return vscode.TextEdit.replace edits applicable to the document', () => {
  const mock = createMockVscode();
  const service = createToolkitService();
  setup(service, { mock, config: { enableDiagnostics: false } });
  const text = 'func main() -> void:   \n\tprint(1)\t \n\n\n';
  const doc = mock.openDocument({ fsPath: 'S:/proj/fmt.jde', text });

  const edits = mock.provider('formatting').provideDocumentFormattingEdits(doc, { tabSize: 4, insertSpaces: true });
  assert.ok(Array.isArray(edits) && edits.length > 0);
  for (const e of edits) {
    assert.ok(e instanceof mock.TextEdit);
    assert.ok(e.range instanceof mock.Range);
    assert.equal(typeof e.newText, 'string');
  }
  assert.equal(applyTextEdits(text, edits), 'func main() -> void:\n    print(1)\n');

  // Range formatting: only the first line is affected; the file keeps its trailing blank lines.
  const range = new mock.Range(0, 0, 0, 10);
  const rangeEdits = mock.provider('rangeFormatting').provideDocumentRangeFormattingEdits(doc, range, { tabSize: 4 });
  assert.ok(rangeEdits.length > 0);
  assert.equal(applyTextEdits(text, rangeEdits), 'func main() -> void:\n\tprint(1)\t \n\n\n');

  // A range that needs no changes → [].
  assert.deepEqual(mock.provider('formatting').provideDocumentFormattingEdits(mock.openDocument({ fsPath: 'S:/proj/clean.jde', text: 'func f() -> void:\n    pass\n' }), { tabSize: 4 }), []);

  // enableFormatting turned off at runtime → handlers return [].
  const off = setup(service, { config: { enableFormatting: true, enableDiagnostics: false } });
  const offDoc = off.mock.openDocument({ fsPath: 'S:/proj/fmt2.jde', text });
  assert.ok(off.mock.provider('formatting').provideDocumentFormattingEdits(offDoc, { tabSize: 4 }).length > 0);
  off.setConfig({ enableFormatting: false });
  assert.deepEqual(off.mock.provider('formatting').provideDocumentFormattingEdits(offDoc, { tabSize: 4 }), []);
  assert.deepEqual(off.mock.provider('rangeFormatting').provideDocumentRangeFormattingEdits(offDoc, new off.mock.Range(0, 0, 0, 10), { tabSize: 4 }), []);
});

// ------------------------------------------------------------------ diagnostics

function diagnosticsDoc(mock, text) {
  const doc = mock.openDocument({ fsPath: 'S:/proj/main.jde', text: text || 'func main() -> void:\n    var x: int = "s"\n' });
  mock.setActiveEditor(doc);
  return doc;
}

test('P15: open/change/save flow runs checks with the right params, maps diagnostics (severity, code, range, source, attribution) and status text', async () => {
  const fake = createDiagnosticsFake();
  const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 0, cliPath: 'C:/tools/jadeer.exe', checkTimeoutMs: 4321 } });
  const { mock } = t;
  const text = 'func main() -> void:\n    var x: int = "s"\n';
  const doc = diagnosticsDoc(mock, text);

  assert.equal(fake.calls.runCheck.length, 1, 'opening a .jde document starts a check immediately');
  const call = fake.calls.runCheck[0];
  assert.equal(call.params.uri, doc.uri.toString());
  assert.equal(call.params.cliPath, 'C:/tools/jadeer.exe');
  assert.equal(call.params.rootPath, path.dirname(doc.uri.fsPath));
  assert.deepEqual(call.params.files, [{ relativePath: 'main.jde', text }]);
  assert.equal(call.params.timeoutMs, 4321);
  assert.equal(call.params.signal.aborted, false);
  assert.equal(typeof call.params.log, 'function');
  assert.equal(mock.latestStatus().text, 'Jadeer: check…');
  assert.equal(mock.latestStatus().shown, true);

  // Resolve with a mix of own / foreign / position-less / warning diagnostics.
  call.deferred.resolve({
    kind: 'diagnostics', exitCode: 1, stderr: 's',
    diagnostics: [
      { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'TypeMismatch', message: 'cannot initialize a value of type int with String', related: [] },
      { path: 'other.jde', line: 0, character: 0, category: 'semantic', code: 'Elsewhere', message: 'foreign document diagnostic', related: [] },
      { path: null, line: null, character: null, category: 'semantic', code: 'ProjectRootInvalid', message: 'bad root', related: [] },
      { path: 'main.jde', line: 0, character: 2, category: 'semantic', code: 'TraitMemberShadowedByBase', message: 'shadowed', related: [] }
    ]
  });
  await flush();
  const diags = mock.diagnosticsFor(doc);
  assert.equal(diags.length, 3, 'foreign-document diagnostic is dropped; own two + position-less remain');
  const err = diags.find((d) => d.code === 'TypeMismatch');
  assert.ok(err instanceof mock.Diagnostic);
  assert.equal(err.source, 'jadeer-cli');
  assert.equal(err.message, 'cannot initialize a value of type int with String');
  assert.equal(err.severity, mock.DiagnosticSeverity.Error);
  assert.equal(err.range.start.line, 1);
  assert.equal(err.range.start.character, 17);
  assert.equal(err.range.end.line, 1);
  assert.equal(err.range.end.character, 18, 'single character range');
  const warn = diags.find((d) => d.code === 'TraitMemberShadowedByBase');
  assert.equal(warn.severity, mock.DiagnosticSeverity.Warning, 'the only code mapped to Warning');
  const noPos = diags.find((d) => d.code === 'ProjectRootInvalid');
  assert.equal(noPos.range.start.line, 0);
  assert.equal(noPos.range.start.character, 0);
  assert.equal(noPos.range.end.character, 1, 'position-less diagnostics are placed at 0:0–0:1');
  assert.equal(mock.latestStatus().text, 'Jadeer: 3 问题');

  // change → debounced check (debounceMs=0 → next timer tick), immediate setDocument for providers.
  mock.changeDocument(doc, 'func main() -> void:\n    var y: int = "s"\n');
  const newText = doc.getText();
  assert.equal(fake.calls.setDocument.length >= 1, true, 'change immediately updates the service document');
  assert.equal(fake.calls.setDocument[fake.calls.setDocument.length - 1].version, doc.version);
  assert.equal(fake.calls.setDocument[fake.calls.setDocument.length - 1].text, newText);
  assert.equal(fake.calls.runCheck.length, 1, 'check is debounced, not run synchronously on change');
  await sleep(25);
  assert.equal(fake.calls.runCheck.length, 2, 'debounced check started after the timer');
  assert.deepEqual(fake.calls.runCheck[1].params.files, [{ relativePath: 'main.jde', text: newText }]);

  // save → immediate check without waiting for debounce.
  mock.saveDocument(doc);
  assert.equal(fake.calls.runCheck.length, 3, 'save starts a check immediately');
  assert.equal(fake.calls.runCheck[2].params.signal.aborted, false);

  // resolve the latest check as clean → diagnostics cleared for the document, status ok
  fake.calls.runCheck[2].deferred.resolve(result('clean'));
  await flush();
  assert.deepEqual(mock.diagnosticsFor(doc), []);
  assert.equal(mock.latestStatus().text, 'Jadeer: ok');
});

test('N03/N04/N10: tool-missing, timeout, usage-error, spawn-error and invalid-output clear diagnostics, set the frozen status text and log', async () => {
  const cases = [
    { kind: 'tool-missing', status: 'Jadeer: CLI 不可用', level: 'warn' },
    { kind: 'usage-error', status: 'Jadeer: CLI 不可用', level: 'error' },
    { kind: 'spawn-error', status: 'Jadeer: CLI 不可用', level: 'error' },
    { kind: 'timeout', status: 'Jadeer: check 超时', level: 'warn' },
    { kind: 'invalid-output', status: 'Jadeer: CLI 不可用', level: 'error' }
  ];
  for (const c of cases) {
    const fake = createDiagnosticsFake();
    const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 0 } });
    const doc = diagnosticsDoc(t.mock);
    // First apply real diagnostics so we can observe the clearing.
    fake.calls.runCheck[0].deferred.resolve(result('diagnostics', [
      { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'TypeMismatch', message: 'x', related: [] }
    ]));
    await flush();
    assert.equal(t.mock.diagnosticsFor(doc).length, 1);
    assert.equal(t.mock.latestStatus().text, 'Jadeer: 1 问题');

    // Second check degrades.
    await t.mock.executeCommand('jadeer.toolkit.checkNow');
    assert.equal(fake.calls.runCheck.length, 2);
    const degraded = result(c.kind);
    if (c.kind === 'usage-error') degraded.stderr = 'error: bad args\nUsage: jadeer <COMMAND> <SOURCE_ROOT>';
    if (c.kind === 'invalid-output') degraded.stderr = 'not parseable line 1\nnot parseable line 2';
    if (c.kind === 'spawn-error') degraded.stderr = 'boom stack';
    fake.calls.runCheck[1].deferred.resolve(degraded);
    await flush();

    assert.deepEqual(t.mock.diagnosticsFor(doc), [], c.kind + ' clears stale diagnostics');
    assert.equal(t.mock.latestStatus().text, c.status, c.kind + ' status text');
    const errorsOrWarns = t.logs.filter((l) => l.level === 'error' || l.level === 'warn');
    assert.ok(errorsOrWarns.length > 0, c.kind + ' is logged');
    if (c.kind === 'usage-error') assert.ok(t.logs.some((l) => l.message.includes('Usage: jadeer')), 'usage text is logged');
    if (c.kind === 'invalid-output') assert.ok(t.logs.some((l) => l.message.includes('not parseable line 1')));
    if (c.kind === 'spawn-error') assert.ok(t.logs.some((l) => l.message.includes('boom stack')));

    if (c.kind === 'tool-missing') {
      // one-time information message with the settings button; no repeat in the same session
      assert.equal(t.infoMessages.length, 1);
      assert.ok(t.infoMessages[0].items.includes('打开设置'));
      await t.mock.executeCommand('jadeer.toolkit.checkNow');
      fake.calls.runCheck[2].deferred.resolve(result('tool-missing'));
      await flush();
      assert.equal(t.infoMessages.length, 1, 'tool-missing message is shown only once per session');
      assert.equal(t.mock.latestStatus().text, 'Jadeer: CLI 不可用');
    } else {
      assert.equal(t.infoMessages.length, 0, c.kind + ' must not show information popups');
    }
    assert.equal(t.errorMessages.length, 0, c.kind + ' must not show error popups either');
  }
});

test('GC04 / GC06: a stale result is discarded (old runId or changed document version); only the latest run applies', async () => {
  const fake = createDiagnosticsFake();
  const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 0 } });
  const { mock } = t;
  const doc = diagnosticsDoc(mock, 'func main() -> void:\n    var x: int = "old"\n');
  assert.equal(fake.calls.runCheck.length, 1);
  const first = fake.calls.runCheck[0];

  // edit to v2 while the v1 check is still in flight
  mock.changeDocument(doc, 'func main() -> void:\n    var x: int = "new"\n');
  assert.equal(first.params.signal.aborted, true, 'old in-flight check is aborted');
  await sleep(25);
  assert.equal(fake.calls.runCheck.length, 2);
  const second = fake.calls.runCheck[1];
  assert.equal(fake.calls.runCheck[0].params.signal.aborted, true);

  // v1 result arrives late with a diagnostic → MUST be discarded
  first.deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'OldError', message: 'from v1', related: [] }
  ]));
  await flush();
  assert.deepEqual(mock.diagnosticsFor(doc), [], 'stale v1 result was discarded');
  assert.equal(mock.latestStatus().text, 'Jadeer: check…');
  assert.equal(fake.calls.runCheck[1].params.signal.aborted, false);

  // v2 result applies
  second.deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'NewError', message: 'from v2', related: [] }
  ]));
  await flush();
  const applied = mock.diagnosticsFor(doc);
  assert.equal(applied.length, 1);
  assert.equal(applied[0].code, 'NewError');
  assert.equal(mock.latestStatus().text, 'Jadeer: 1 问题');

  // A result for a version that is no longer current is dropped even if it is
  // the latest runId (simulated by editing without letting the new check run).
  await mock.executeCommand('jadeer.toolkit.checkNow');
  const third = fake.calls.runCheck[2];
  assert.equal(third.params.signal.aborted, false);
  // change text but do not wait for the debounced run: bump version manually is
  // not needed — changeDocument schedules runId v4 so v3 becomes stale.
  mock.changeDocument(doc, 'func main() -> void:\n    var x: int = "v4"\n');
  third.deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'StaleAgain', message: 'v3', related: [] }
  ]));
  await flush();
  const stillOld = mock.diagnosticsFor(doc);
  assert.equal(stillOld.length, 1);
  assert.equal(stillOld[0].code, 'NewError', 'the discarded v3 result did not replace the last applied result');
  assert.ok(!stillOld.some((d) => d.code === 'StaleAgain'), 'v3 result is discarded after v4 edit');
  // The debounced v4 check runs and its clean result clears the previously applied diagnostics.
  await sleep(25);
  assert.equal(fake.calls.runCheck.length, 4, 'v4 check started after debounce');
  fake.calls.runCheck[3].deferred.resolve(result('clean'));
  await flush();
  assert.deepEqual(mock.diagnosticsFor(doc), []);
  assert.equal(mock.latestStatus().text, 'Jadeer: ok');
});

test('GC05 / close: closing a document cancels its in-flight check, clears diagnostics, removes the document and ignores late results', async () => {
  const fake = createDiagnosticsFake();
  const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 0 } });
  const { mock } = t;
  const doc = diagnosticsDoc(mock);
  const first = fake.calls.runCheck[0];

  await mock.executeCommand('jadeer.toolkit.checkNow');
  const second = fake.calls.runCheck[1];
  second.deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'Keep', message: 'will be cleared', related: [] }
  ]));
  await flush();
  assert.equal(mock.diagnosticsFor(doc).length, 1);

  await mock.executeCommand('jadeer.toolkit.checkNow');
  const third = fake.calls.runCheck[2];
  assert.equal(third.params.signal.aborted, false);
  mock.closeDocument(doc);
  assert.equal(third.params.signal.aborted, true, 'close aborts the in-flight check');
  assert.deepEqual(mock.diagnosticsFor(doc), [], 'close clears the document diagnostics');
  assert.equal(fake.calls.removeDocument.length >= 1, true);
  assert.equal(fake.calls.removeDocument[fake.calls.removeDocument.length - 1].uri, doc.uri.toString());

  // late result after close must not be applied
  third.deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'Late', message: 'too late', related: [] }
  ]));
  await flush();
  assert.deepEqual(mock.diagnosticsFor(doc), []);

  // with no active jadeer document the status bar hides
  mock.setActiveEditor(null);
  assert.equal(mock.latestStatus().shown, false);
  // non-jadeer document events / active editor hide the status bar and do nothing
  const plain = mock.openDocument({ fsPath: 'S:/proj/readme.md', text: 'hello', languageId: 'markdown' });
  mock.setActiveEditor(plain);
  assert.equal(mock.latestStatus().shown, false);
  fake.calls.runCheck.length = 0;
  mock.changeDocument(plain, 'hello again');
  assert.equal(fake.calls.runCheck.length, 0);
  assert.equal(first.params.signal.aborted, true);
});

// ------------------------------------------------------------------ isolation / clamping / commands

test('N09: a throwing service never propagates through providers; errors are logged with stack and no popups are shown', () => {
  const boom = () => { throw new Error('service boom'); };
  const service = {
    setDocument: () => {},
    removeDocument: () => {},
    completions: boom, hover: boom, definition: boom, documentSymbols: boom, foldingRanges: boom, format: boom,
    diagnostics: { runCheck: () => Promise.resolve(result('clean')), cancelAll: () => {} },
    dispose: () => {}
  };
  const t = setup(service, { config: { enableDiagnostics: false } });
  const { mock } = t;
  const doc = mock.openDocument({ fsPath: 'S:/proj/x.jde', text: 'func main() -> void:\n    var x: int = add(1, 1)\n' });
  mock.setActiveEditor(doc);
  assert.deepEqual(mock.provider('completion').provideCompletionItems(doc, doc.positionAt(5)), []);
  assert.equal(mock.provider('hover').provideHover(doc, doc.positionAt(5)), null);
  assert.equal(mock.provider('definition').provideDefinition(doc, doc.positionAt(5)), null);
  assert.deepEqual(mock.provider('documentSymbol').provideDocumentSymbols(doc), []);
  assert.deepEqual(mock.provider('folding').provideFoldingRanges(doc), []);
  assert.deepEqual(mock.provider('formatting').provideDocumentFormattingEdits(doc, { tabSize: 4 }), []);
  assert.deepEqual(mock.provider('rangeFormatting').provideDocumentRangeFormattingEdits(doc, new mock.Range(0, 0, 0, 3), { tabSize: 4 }), []);
  const errors = t.logs.filter((l) => l.level === 'error');
  assert.ok(errors.length >= 6, 'each failing provider logs an error: ' + errors.length);
  assert.ok(errors.every((l) => l.message.includes('service boom')), 'the log includes the error message');
  assert.ok(errors.some((l) => l.message.includes('Error: service boom\n')), 'the log includes the stack');
  assert.deepEqual(t.errorMessages, [], 'providers never show error popups');
  assert.deepEqual(t.infoMessages, []);
});

test('N09: a command failure logs and shows at most one error message per minute', async () => {
  const fake = createDiagnosticsFake();
  const t = setup(fake, { config: { enableDiagnostics: true }, throwOnShowOutput: true });
  const realNow = Date.now;
  try {
    await t.mock.executeCommand('jadeer.toolkit.showOutput');
    await t.mock.executeCommand('jadeer.toolkit.showOutput');
    await t.mock.executeCommand('jadeer.toolkit.showOutput');
    assert.equal(t.errorMessages.length, 1, 'rapid command failures show a single error message');
    assert.ok(t.errorMessages[0].includes('show output failed'));
    assert.ok(t.logs.filter((l) => l.level === 'error').length >= 3, 'every command failure is still logged');

    // after a minute another message is allowed
    const fakeNow = realNow() + 61000;
    const orig = Date.now;
    Date.now = () => fakeNow;
    try { await t.mock.executeCommand('jadeer.toolkit.showOutput'); } finally { Date.now = orig; }
    assert.equal(t.errorMessages.length, 2);
  } finally {
    Date.now = realNow;
  }
  // showOutput itself reaches env.showOutput when it does not throw
  const t2 = setup(createDiagnosticsFake(), { config: { enableDiagnostics: false } });
  await t2.mock.executeCommand('jadeer.toolkit.showOutput');
  assert.equal(t2.showOutputCount, 1);
});

test('N11: out-of-range debounceMs / checkTimeoutMs are clamped to the frozen boundaries; no error is raised', async () => {
  // lower bounds: debounceMs=-5 → 0, checkTimeoutMs=0 → 1000
  {
    const fake = createDiagnosticsFake();
    const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: -5, checkTimeoutMs: 0 } });
    const doc = t.mock.openDocument({ fsPath: 'S:/proj/c.jde', text: 'func main() -> void:\n    pass\n' });
    t.mock.setActiveEditor(doc);
    assert.equal(fake.calls.runCheck.length, 1);
    assert.equal(fake.calls.runCheck[0].params.timeoutMs, 1000, 'checkTimeoutMs=0 clamps up to 1000');

    let captured = null;
    const origSetTimeout = global.setTimeout;
    global.setTimeout = (fn, ms, ...args) => { captured = ms; return origSetTimeout(fn, ms, ...args); };
    try {
      t.mock.changeDocument(doc, 'func main() -> void:\n    pass\nvar g: int = 1\n');
    } finally {
      global.setTimeout = origSetTimeout;
    }
    assert.equal(captured, 0, 'debounceMs=-5 clamps to 0');
    t.mock.closeDocument(doc); // cancels the pending timer
    await sleep(10);
  }
  // upper bounds: debounceMs=99999 → 5000, checkTimeoutMs=999999 → 120000
  {
    const fake = createDiagnosticsFake();
    const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 99999, checkTimeoutMs: 999999 } });
    const doc = t.mock.openDocument({ fsPath: 'S:/proj/d.jde', text: 'func main() -> void:\n    pass\n' });
    assert.equal(fake.calls.runCheck[0].params.timeoutMs, 120000, 'checkTimeoutMs above 120000 clamps to 120000');

    let captured = null;
    const origSetTimeout = global.setTimeout;
    global.setTimeout = (fn, ms, ...args) => { if (ms > 1000) captured = ms; return origSetTimeout(fn, ms, ...args); };
    try {
      t.mock.changeDocument(doc, 'func main() -> void:\n    pass\nvar g: int = 1\n');
    } finally {
      global.setTimeout = origSetTimeout;
    }
    assert.equal(captured, 5000, 'debounceMs=99999 clamps to 5000');
    t.mock.closeDocument(doc);
  }
  // non-numeric settings fall back to the frozen defaults
  {
    const fake = createDiagnosticsFake();
    const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 'soon', checkTimeoutMs: null } });
    const doc = t.mock.openDocument({ fsPath: 'S:/proj/e.jde', text: 'func main() -> void:\n    pass\n' });
    assert.equal(fake.calls.runCheck[0].params.timeoutMs, 10000);
    t.mock.closeDocument(doc);
  }
});

test('commands: checkNow skips the debounce, resetService disposes/rebuilds the service and clears diagnostics & caches', async () => {
  const fake = createDiagnosticsFake();
  const fresh = createDiagnosticsFake();
  fresh.completions = () => [{ label: 'fresh-candidate', kind: 'keyword', detail: '', insertText: null, documentation: null, sortGroup: '0_keyword' }];
  const created = [];
  const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 5000 }, createService: () => { created.push(fresh); return fresh; } });
  const { mock } = t;
  const doc = diagnosticsDoc(mock);
  assert.equal(fake.calls.runCheck.length, 1);
  assert.equal(mock.latestStatus().text, 'Jadeer: check…');
  fake.calls.runCheck[0].deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'TypeMismatch', message: 'x', related: [] }
  ]));
  await flush();
  assert.equal(mock.latestStatus().text, 'Jadeer: 1 问题');

  // change → only a timer is scheduled (5s debounce); checkNow runs immediately.
  mock.changeDocument(doc, 'func main() -> void:\n    var y: int = 1\n');
  assert.equal(fake.calls.runCheck.length, 1, 'no check before the debounce timer fires');
  await mock.executeCommand('jadeer.toolkit.checkNow');
  assert.equal(fake.calls.runCheck.length, 2, 'checkNow starts immediately, bypassing debounce');
  assert.equal(fake.calls.runCheck[1].params.files[0].text, 'func main() -> void:\n    var y: int = 1\n');

  // resetService: dispose old, create new, clear diagnostics, no auto re-check.
  await mock.executeCommand('jadeer.toolkit.resetService');
  assert.equal(created.length, 1, 'createService hook used to rebuild the facade');
  assert.deepEqual(mock.diagnosticsFor(doc), [], 'diagnostics cleared');
  assert.equal(fake.calls.dispose >= 1, true);
  assert.equal(fake.calls.cancelAll >= 1, true);
  assert.equal(fake.calls.runCheck.length, 2, 'reset does not start a new check by itself');
  assert.equal(mock.latestStatus().text, 'Jadeer: ok');

  // providers now talk to the fresh service (and re-send the document to it).
  const at = doc.getText().length;
  const items = mock.provider('completion').provideCompletionItems(doc, doc.positionAt(at));
  assert.equal(items.length, 1);
  assert.equal(items[0].label, 'fresh-candidate');
  assert.equal(fresh.calls.setDocument.length, 1);
  assert.equal(fresh.calls.setDocument[0].text, doc.getText());

  // ensure the pending 5s debounce timer from before reset was cancelled (no late check on the old service)
  await sleep(30);
  assert.equal(fake.calls.runCheck.length, 2);
  mock.closeDocument(doc);
});

test('temp-root mode: untitled documents pass no rootPath and a .jde relativePath; saved docs use their directory', () => {
  const fake = createDiagnosticsFake();
  const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 0 } });
  const untitled = t.mock.openDocument({ scheme: 'untitled', fileName: 'Untitled-1', text: 'func main() -> void:\n    pass\n' });
  assert.equal(fake.calls.runCheck.length, 1);
  const p = fake.calls.runCheck[0].params;
  assert.equal(p.rootPath, undefined, 'untitled documents let the bridge create a temp root');
  assert.equal(p.files.length, 1);
  assert.equal(p.files[0].relativePath, 'main.jde', 'unsaved docs get a .jde file name so the CLI can see them');
  assert.equal(p.files[0].text, untitled.getText());
  assert.equal(p.signal.aborted, false);
  t.mock.closeDocument(untitled);

  const named = t.mock.openDocument({ scheme: 'untitled', fileName: 'scratch.jde', text: 'var x: int = 1\n' });
  const p2 = fake.calls.runCheck[1].params;
  assert.equal(p2.rootPath, undefined);
  assert.equal(p2.files[0].relativePath, 'scratch.jde');
  t.mock.closeDocument(named);

  const saved = t.mock.openDocument({ fsPath: 'S:/proj/game/main.jde', text: 'var x: int = 1\n' });
  const p3 = fake.calls.runCheck[2].params;
  assert.equal(p3.rootPath, path.dirname('S:/proj/game/main.jde'));
  assert.equal(p3.files[0].relativePath, 'main.jde');
  t.mock.closeDocument(saved);

  // A result for the temp-root doc is attributed by relativePath.
  const untitled2 = t.mock.openDocument({ scheme: 'untitled', fileName: 'Untitled-2', text: 'var x: int = 1\n' });
  fake.calls.runCheck[3].deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 0, character: 8, category: 'semantic', code: 'TypeMismatch', message: 'temp diag', related: [] },
    { path: 'other.jde', line: 0, character: 0, category: 'semantic', code: 'Other', message: 'foreign', related: [] }
  ]));
  return flush().then(() => {
    const ds = t.mock.diagnosticsFor(untitled2);
    assert.equal(ds.length, 1);
    assert.equal(ds[0].code, 'TypeMismatch');
  });
});

test('GC02: documents larger than maxAnalysisChars skip light providers and show the frozen status, but diagnostics still run', async () => {
  const fake = createDiagnosticsFake();
  const t = setup(fake, { config: { enableDiagnostics: true, debounceMs: 0, maxAnalysisChars: 20 } });
  const { mock } = t;
  const text = 'func main() -> void:\n    var total: int = add(1, 2)\n    print(total)\n';
  const doc = diagnosticsDoc(mock, text);
  assert.equal(fake.calls.runCheck.length, 1, 'CLI diagnostics are unaffected by maxAnalysisChars');
  assert.equal(mock.latestStatus().text, 'Jadeer: 文件过大，已跳过分析');
  assert.deepEqual(mock.provider('completion').provideCompletionItems(doc, doc.positionAt(5)), []);
  assert.equal(mock.provider('hover').provideHover(doc, doc.positionAt(5)), null);
  assert.equal(mock.provider('definition').provideDefinition(doc, doc.positionAt(5)), null);
  assert.deepEqual(mock.provider('documentSymbol').provideDocumentSymbols(doc), []);
  assert.deepEqual(mock.provider('folding').provideFoldingRanges(doc), []);
  assert.deepEqual(mock.provider('formatting').provideDocumentFormattingEdits(doc, { tabSize: 4 }), []);
  // diagnostics mapping still applies for the oversized doc
  fake.calls.runCheck[0].deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'TypeMismatch', message: 'x', related: [] }
  ]));
  await flush();
  assert.equal(mock.diagnosticsFor(doc).length, 1);
  assert.equal(mock.latestStatus().text, 'Jadeer: 文件过大，已跳过分析', 'the oversized notice takes precedence in the status bar');

  // A small document is analysed normally again.
  const small = mock.openDocument({ fsPath: 'S:/proj/small.jde', text: 'var x: int = 1\n' });
  mock.setActiveEditor(small);
  fake.calls.runCheck[fake.calls.runCheck.length - 1].deferred.resolve(result('clean'));
  await flush();
  assert.equal(mock.latestStatus().text, 'Jadeer: ok');
  assert.ok(mock.provider('folding').provideFoldingRanges(small) instanceof Array);
});

test('documents already open at activation are adopted; disposal cancels in-flight checks', async () => {
  const fake = createDiagnosticsFake();
  const mock = createMockVscode();
  const doc = fileDoc(mock, 'S:/proj/pre.jde', 'func main() -> void:\n    pass\n');
  mock.workspace.textDocuments.push(doc); // opened before the provider existed
  const t = setup(fake, { mock, config: { enableDiagnostics: true, debounceMs: 0 } });
  assert.equal(fake.calls.setDocument.length, 1);
  assert.equal(fake.calls.runCheck.length, 1, 'pre-opened document is checked');
  assert.equal(fake.calls.runCheck[0].params.files[0].text, doc.getText());

  // Config change re-schedules checks for open documents.
  t.mock.fireDidChangeConfiguration();
  await sleep(25);
  assert.equal(fake.calls.runCheck.length, 2, 'configuration change re-checks open documents');
  assert.equal(fake.calls.runCheck[0].params.signal.aborted, true);

  // Disposing the subscriptions aborts the in-flight check and drops late results.
  for (const d of t.subscriptions) d.dispose();
  assert.equal(fake.calls.runCheck[1].params.signal.aborted, true);
  fake.calls.runCheck[1].deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 0, character: 0, category: 'semantic', code: 'Late', message: 'late', related: [] }
  ]));
  await flush();
  assert.deepEqual(t.mock.diagnosticsFor(doc), []);

  // Disabling diagnostics via configuration cancels checks and clears the collection.
  const fake2 = createDiagnosticsFake();
  const t2 = setup(fake2, { config: { enableDiagnostics: true, debounceMs: 0 } });
  const doc2 = diagnosticsDoc(t2.mock);
  fake2.calls.runCheck[0].deferred.resolve(result('diagnostics', [
    { path: 'main.jde', line: 1, character: 17, category: 'semantic', code: 'X', message: 'x', related: [] }
  ]));
  await flush();
  assert.equal(t2.mock.diagnosticsFor(doc2).length, 1);
  t2.setConfig({ enableDiagnostics: false });
  t2.mock.fireDidChangeConfiguration();
  assert.deepEqual(t2.mock.diagnosticsFor(doc2), [], 'disabling diagnostics clears the collection');
  await t2.mock.executeCommand('jadeer.toolkit.checkNow');
  await sleep(25);
  assert.equal(fake2.calls.runCheck.length, 1, 'no new checks while diagnostics are disabled');
});

// ------------------------------------------------------------------ activate / fail-soft

function requireWithMockVscode(mock, options, fn) {
  const opts = options || {};
  const originalLoad = Module._load;
  const extPath = require.resolve('../../extension.js');
  Module._load = function (request, parent, isMain) {
    if (request === 'vscode') return mock;
    if (opts.failCore && parent && String(parent.filename || '').endsWith('extension.js') && /^\.\/src\/vscode/.test(request)) {
      throw new Error('simulated missing core: ' + request);
    }
    return originalLoad.apply(this, arguments);
  };
  try {
    delete require.cache[extPath];
    const ext = require('../../extension.js');
    return fn(ext);
  } finally {
    Module._load = originalLoad;
    delete require.cache[extPath];
  }
}

test('activate() assembles the toolkit from vscode config; a missing core fails soft (highlights/snippets remain, no dialogs)', () => {
  const mock = createMockVscode();
  mock.configuration['jadeer.toolkit.enableDiagnostics'] = false;
  mock.configuration['jadeer.toolkit.cliPath'] = 'jadeer';
  // Legacy-toolkit activation test: explicitly disable LSP so no server is
  // started and the pre-LSP behaviour (3 commands, no collection) is asserted.
  mock.configuration['jadeer.lsp.enabled'] = false;
  const context = { subscriptions: [] };
  requireWithMockVscode(mock, {}, (ext) => {
    assert.equal(typeof ext.activate, 'function');
    assert.equal(typeof ext.deactivate, 'function');
    assert.equal(typeof ext.createProviders, 'function');
    assert.doesNotThrow(() => ext.activate(context));
    assert.equal(mock.registered.completion.length, 1);
    assert.equal(mock.registered.hover.length, 1);
    assert.equal(mock.registered.definition.length, 1);
    assert.equal(mock.registered.documentSymbol.length, 1);
    assert.equal(mock.registered.folding.length, 1);
    assert.equal(mock.registered.formatting.length, 1);
    assert.equal(context.subscriptions.length > 10, true);
    assert.equal(mock.outputChannels.length, 1);
    assert.equal(mock.outputChannels[0].name, 'Jadeer Toolkit');
    const activated = mock.outputChannels[0].lines.join('\n');
    assert.ok(activated.includes('[INFO]'), 'logger writes a timestamped level-prefixed line');
    // t4: the frozen manifest adds `jadeer.lsp.restart` (registered, but a
    // no-op logger while jadeer.lsp.enabled=false); all three legacy commands
    // remain registered.
    assert.equal(mock.registeredCommands.size, 4);
    for (const name of ['jadeer.toolkit.checkNow', 'jadeer.toolkit.showOutput', 'jadeer.toolkit.resetService', 'jadeer.lsp.restart']) {
      assert.equal(typeof mock.registeredCommands.get(name), 'function', 'command registered: ' + name);
    }
    // output ring: keep logging through the output channel; no crash
    assert.equal(mock.diagnosticCollections.length, 0, 'diagnostics disabled via settings → no collection');
    assert.doesNotThrow(() => ext.deactivate());
    assert.equal(mock.outputChannels[0].disposed, true);
  });

  // fail-soft: core service module missing
  const mock2 = createMockVscode();
  const context2 = { subscriptions: [] };
  requireWithMockVscode(mock2, { failCore: true }, (ext) => {
    let returned;
    assert.doesNotThrow(() => { returned = ext.activate(context2); });
    assert.equal(returned, undefined);
    assert.equal(mock2.registered.completion.length, 0, 'no providers registered when the core is missing');
    assert.equal(mock2.registered.hover.length, 0);
    assert.equal(mock2.registeredCommands.size, 0);
    assert.equal(mock2.messages.error.length, 0, 'no crash dialogs');
    assert.equal(mock2.messages.info.length, 0);
    const logged = mock2.outputChannels.length > 0 ? mock2.outputChannels[0].lines.join('\n') : '';
    assert.ok(logged.includes('failed to load') || logged.includes('simulated missing core'), 'fail-soft logs an error');
  });
});
