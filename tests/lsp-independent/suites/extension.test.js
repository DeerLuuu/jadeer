'use strict';

// Extension integration (COMPAT C02-C07, BOOT B03-B10, RESTART R01-R09,
// EXT E01-E17) against an independent mock of the VS Code API, the real
// lsp/server.js via the real lsp/client.js, and controllable fake clients.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const childProcess = require('child_process');
const Module = require('module');
const { spawnRealServer, REPO_ROOT, SERVER_PATH, CLIENT_PATH, initializeParams } = require('../lib/peer');
const reference = require('../lib/reference');
const { createMockVscode, parseUri, MockDocument, Position, Range } = require('../lib/mockVscode');
const { createFakeClientFactory } = require('../lib/fakeClient');
const { createToolkitService } = require(path.join(REPO_ROOT, 'src', 'vscode', 'service.js'));
const { createLspClient } = require(CLIENT_PATH);
const { virtualUri, fileUri, sleep, waitUntil, makeTempDir, removeTree, writeFile, deferred } = require('../lib/util');

const EXT_PATH = path.join(REPO_ROOT, 'extension.js');
const extension = require(EXT_PATH);
const FEATURES = fs.readFileSync(path.join(__dirname, '..', 'fixtures', 'features.jde'), 'utf8');
const UNICODE = fs.readFileSync(path.join(__dirname, '..', 'fixtures', 'unicode.jde'), 'utf8');
const NATIVE = path.join(REPO_ROOT, 'build', 'Release', 'jadeer.exe');
const FIX = path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json');
const SEMA = path.join(FIX, 'sema_undefined.jde');
const SILENT_SERVER = path.join(__dirname, '..', 'fixtures', 'silent-server.js');
const RECORDING_SERVER = path.join(__dirname, '..', 'fixtures', 'recording-server.js');

const LSP_COMPLETION_KIND_NAMES = {
  1: 'Text', 2: 'Method', 3: 'Function', 4: 'Constructor', 5: 'Field', 6: 'Variable',
  7: 'Class', 8: 'Interface', 9: 'Module', 10: 'Property', 11: 'Unit', 12: 'Value',
  13: 'Enum', 14: 'Keyword', 15: 'Snippet', 16: 'Color', 17: 'File', 18: 'Reference',
  19: 'Folder', 20: 'EnumMember', 21: 'Constant', 22: 'Struct', 23: 'Event', 24: 'Operator',
  25: 'TypeParameter'
};
const LSP_SYMBOL_KIND_NAMES = {
  1: 'File', 2: 'Module', 3: 'Namespace', 4: 'Package', 5: 'Class', 6: 'Method', 7: 'Property',
  8: 'Field', 9: 'Constructor', 10: 'Enum', 11: 'Interface', 12: 'Function', 13: 'Variable',
  14: 'Constant', 15: 'String', 16: 'Number', 17: 'Boolean', 18: 'Array', 19: 'Object', 20: 'Key',
  21: 'Null', 22: 'EnumMember', 23: 'Struct', 24: 'Event', 25: 'Operator', 26: 'TypeParameter'
};

const FAST_TIMINGS = {
  autoRestartDelayMs: 25, stableWindowMs: 60000, maxAutoRestarts: 3,
  initializeTimeoutMs: 500, shutdownTimeoutMs: 500, exitTimeoutMs: 300, stopHardTimeoutMs: 1000
};

function makeHarness(options) {
  const o = options || {};
  const mock = createMockVscode({ toolkit: o.toolkit, lsp: o.lsp, workspaceFolders: o.workspaceFolders });
  const service = createToolkitService({});
  const calls = {
    completions: 0, hover: 0, definition: 0, documentSymbols: 0, foldingRanges: 0,
    format: 0, formatSource: 0, setDocument: 0, removeDocument: 0, runCheck: 0
  };
  for (const name of ['completions', 'hover', 'definition', 'documentSymbols', 'foldingRanges', 'format', 'formatSource', 'setDocument', 'removeDocument']) {
    const orig = service[name].bind(service);
    service[name] = (...args) => { calls[name] += 1; return orig(...args); };
  }
  service.diagnostics.runCheck = () => { calls.runCheck += 1; return Promise.resolve({ kind: 'clean', exitCode: 0, diagnostics: [], stderr: '' }); };
  const logs = [];
  const infos = [];
  const errors = [];
  const timings = Object.assign({}, FAST_TIMINGS, o.timings || {});
  const env = {
    log: (level, message) => { logs.push({ level, message: String(message) }); },
    getConfig: () => Object.assign({}, mock.__mock.config.toolkit),
    getLspConfig: () => Object.assign({}, mock.__mock.config.lsp, { cliPath: mock.__mock.config.toolkit.cliPath }),
    showOutput() {},
    showInformationMessage: (m) => { infos.push(String(m)); return Promise.resolve(undefined); },
    showErrorMessage: (m) => { errors.push(String(m)); },
    openSettings() {},
    createService: () => createToolkitService({}),
    lspTimings: timings
  };
  if (o.factory) env.createLspClient = o.factory;
  if (o.wrapClient) env.createLspClient = o.wrapClient;
  const providers = createProviders(mock, service, env);
  const text = () => logs.map((l) => l.message).join('\n');
  return {
    mock, service, calls, logs, infos, errors, timings, providers, env, text,
    waitLog: (substr, timeout) => waitUntil(() => text().includes(substr), timeout || 5000, 15),
    waitReadyCount: (n, timeout) => waitUntil(() => logs.filter((l) => l.message.includes('LSP server ready')).length >= n, timeout || 5000, 15),
    dispose: () => { try { providers.dispose(); } catch (_) { /* ignore */ } try { service.dispose(); } catch (_) { /* ignore */ } }
  };
}

const { createProviders } = extension;

function token() {
  return { isCancellationRequested: false, onCancellationRequested: () => ({ dispose() {} }) };
}

function vdoc(mock, text, options) {
  const o = options || {};
  return new MockDocument({ text, languageId: o.languageId || 'jadeer', version: o.version || 1, uri: o.uri ? parseUri(o.uri) : parseUri(virtualUri(o.name || 't5.jde')), fsPath: o.fsPath });
}

function collectionOf(h) {
  return h.mock.__mock.collections[0];
}

function pidAlive(pid) {
  try { process.kill(pid, 0); return true; } catch (_) { return false; }
}

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

// ------------------------------------------------------------------ C03

test('C03', 'manifest: 7 jadeer.lsp.* settings with frozen defaults, 4 commands, no dependencies / vscode-languageclient', () => {
  const pkg = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, 'package.json'), 'utf8'));
  assert.strictEqual(pkg.name, 'jadeer-language');
  assert.strictEqual(pkg.version, '0.11.0');
  assert.strictEqual(pkg.main, './extension.js');
  assert.deepStrictEqual(pkg.activationEvents, ['onLanguage:jadeer']);
  assert.strictEqual(pkg.engines.vscode, '^1.80.0');
  assert.ok(!pkg.dependencies && !pkg.devDependencies, 'no npm dependencies');
  const props = pkg.contributes.configuration.properties;
  const expectedLsp = {
    'jadeer.lsp.enabled': ['boolean', true],
    'jadeer.lsp.nodePath': ['string', ''],
    'jadeer.lsp.serverPath': ['string', ''],
    'jadeer.lsp.enableDiagnostics': ['boolean', true],
    'jadeer.lsp.diagnosticDebounceMs': ['number', 300],
    'jadeer.lsp.checkTimeoutMs': ['number', 10000],
    'jadeer.lsp.maxDocumentChars': ['number', 400000]
  };
  for (const [key, [type, def]] of Object.entries(expectedLsp)) {
    assert.ok(props[key], 'missing setting ' + key);
    assert.strictEqual(props[key].type, type, key + ' type');
    assert.strictEqual(props[key].default, def, key + ' default');
  }
  const legacy = {
    'jadeer.toolkit.cliPath': ['string', 'jadeer'],
    'jadeer.toolkit.enableDiagnostics': ['boolean', true],
    'jadeer.toolkit.debounceMs': ['number', 300],
    'jadeer.toolkit.checkTimeoutMs': ['number', 10000],
    'jadeer.toolkit.enableFormatting': ['boolean', true],
    'jadeer.toolkit.maxAnalysisChars': ['number', 400000]
  };
  for (const [key, [type, def]] of Object.entries(legacy)) {
    assert.ok(props[key], 'legacy setting kept: ' + key);
    assert.strictEqual(props[key].type, type);
    assert.strictEqual(props[key].default, def);
  }
  assert.ok(!('jadeer.lsp.cliPath' in props), 'must reuse jadeer.toolkit.cliPath, not add jadeer.lsp.cliPath');
  const cmds = pkg.contributes.commands;
  const byId = Object.fromEntries(cmds.map((c) => [c.command, c.title]));
  assert.deepStrictEqual(Object.keys(byId).sort(), ['jadeer.lsp.restart', 'jadeer.toolkit.checkNow', 'jadeer.toolkit.resetService', 'jadeer.toolkit.showOutput']);
  assert.strictEqual(byId['jadeer.lsp.restart'], 'Jadeer: Restart LSP Server');
  const clientSrc = fs.readFileSync(CLIENT_PATH, 'utf8');
  assert.ok(!/require\(['"]vscode['"]\)/.test(clientSrc), 'lsp/client.js must not require vscode');
  assert.ok(!clientSrc.includes('vscode-languageclient'));
  for (const file of ['package.json', 'extension.js', 'lsp/client.js', 'lsp/server.js']) {
    const content = fs.readFileSync(path.join(REPO_ROOT, file), 'utf8');
    assert.ok(!content.includes('vscode-languageclient'), file + ' must not reference vscode-languageclient');
  }
  const lockFiles = ['package-lock.json', 'pnpm-lock.yaml', 'yarn.lock'].filter((f) => fs.existsSync(path.join(REPO_ROOT, f)));
  assert.deepStrictEqual(lockFiles, [], 'no lockfile introduced for LSP');
});

// ---------------------------------------------- C02 / C04 / C05 / C06

test('C02', 'enabled=true: legacy runCheck is called 0 times in starting/ready/restarting/failed/budget-exhausted states', async () => {
  let failFrom = Infinity;
  const fake = createFakeClientFactory({
    start(client) {
      if (client.index >= failFrom) return Promise.reject(new Error('simulated start failure'));
      return Promise.resolve({ capabilities: {}, serverInfo: { name: 'jadeer-lsp', version: '1.0.0' } });
    }
  });
  const h = makeHarness({ factory: fake.factory });
  try {
    const doc = vdoc(h.mock, FEATURES, { name: 'c02.jde' });
    h.mock.__mock.addDocument(doc);
    h.mock.__mock.setActiveEditor({ document: doc });
    await h.waitReadyCount(1, 3000);
    assert.strictEqual(fake.created.length, 1);
    assert.strictEqual(h.calls.runCheck, 0, 'after initial ready');

    // ready: every legacy trigger must stay off
    h.mock.__mock.openDocument(doc);
    h.mock.__mock.changeDocument(doc, FEATURES + '\nfunc extra() -> void:\n    print(1)\n', 2);
    h.mock.__mock.saveDocument(doc);
    h.mock.__mock.fireConfigurationChange();
    await h.mock.commands.executeCommand('jadeer.toolkit.checkNow');
    h.mock.__mock.closeDocument(doc);
    h.mock.__mock.fireConfigurationChange('jadeer.toolkit.enableDiagnostics');
    await sleep(80);
    assert.strictEqual(h.calls.runCheck, 0, 'while ready');

    // restarting after a crash; triggers while restarting must stay off
    h.mock.__mock.openDocument(doc);
    failFrom = 1;
    fake.created[0].emitExit({ code: 1, signal: null });
    h.mock.__mock.changeDocument(doc, FEATURES + '\nfunc duringRestart() -> void:\n    print(1)\n', 3);
    h.mock.__mock.saveDocument(doc);
    await h.mock.commands.executeCommand('jadeer.toolkit.checkNow');
    assert.strictEqual(h.calls.runCheck, 0, 'immediately after crash / during restart');
    await h.waitLog('automatic restart budget exhausted', 5000);
    // failed / budget-exhausted: local providers fall back, legacy diagnostics still off
    const failedLog = h.text();
    assert.ok(failedLog.includes('budget exhausted'), 'budget exhaustion logged');
    h.mock.__mock.openDocument(doc);
    h.mock.__mock.changeDocument(doc, FEATURES, 4);
    h.mock.__mock.saveDocument(doc);
    await h.mock.commands.executeCommand('jadeer.toolkit.checkNow');
    await h.mock.commands.executeCommand('jadeer.toolkit.resetService');
    await sleep(120);
    assert.strictEqual(h.calls.runCheck, 0, 'in failed state: runCheck stays 0');
    // local language fallback is active in failed state
    const before = h.calls.completions;
    const items = await h.mock.__mock.invokeProvider('completion', doc, new Position(0, 0), token());
    assert.ok(Array.isArray(items), 'failed-state completion returns legacy items');
    assert.ok(h.calls.completions > before, 'failed-state completion goes through the local service');
    assert.strictEqual(h.calls.runCheck, 0, 'still 0 after fallback provider call');
    assert.strictEqual(h.infos.length, 1, 'at most one non-modal information message for degradation');
  } finally {
    h.dispose();
    await sleep(60);
  }
});

test('C02-starting', 'enabled=true while the client is starting: no legacy timer/runCheck; local providers return empty', async () => {
  const startDeferred = deferred();
  const fake = createFakeClientFactory({ start() { return startDeferred.promise; } });
  const h = makeHarness({ factory: fake.factory });
  try {
    const doc = vdoc(h.mock, FEATURES, { name: 'c02-starting.jde' });
    h.mock.__mock.addDocument(doc);
    h.mock.__mock.setActiveEditor({ document: doc });
    await waitUntil(() => fake.created.length >= 1, 1000);
    h.mock.__mock.openDocument(doc);
    h.mock.__mock.changeDocument(doc, FEATURES + '\nfunc s() -> void:\n    print(1)\n', 2);
    h.mock.__mock.saveDocument(doc);
    await h.mock.commands.executeCommand('jadeer.toolkit.checkNow');
    const items = await h.mock.__mock.invokeProvider('completion', doc, new Position(0, 0), token());
    assert.deepStrictEqual(items, [], 'starting state suppresses local language providers');
    await sleep(80);
    assert.strictEqual(h.calls.runCheck, 0, 'no legacy runCheck while starting');
    assert.strictEqual(h.calls.completions, 0, 'local service not used while starting');
    startDeferred.resolve({ capabilities: {}, serverInfo: { name: 'jadeer-lsp', version: '1.0.0' } });
    await h.waitReadyCount(1, 2000);
    assert.strictEqual(h.calls.runCheck, 0);
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('C04/E09', 'real server ready: five providers use LSP only (local core untouched), formatting stays local', async () => {
  const h = makeHarness({ lsp: { enabled: true, enableDiagnostics: false, diagnosticDebounceMs: 0 }, toolkit: { cliPath: NATIVE } });
  try {
    await h.waitReadyCount(1, 20000);
    const doc = vdoc(h.mock, FEATURES, { name: 'c04.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(60);
    const c0 = { ...h.calls };
    const comp = await h.mock.__mock.invokeProvider('completion', doc, doc.positionAt(FEATURES.length), token());
    const hov = await h.mock.__mock.invokeProvider('hover', doc, reference.offsetToPosition(FEATURES, FEATURES.indexOf('helper(1') + 1), token());
    const def = await h.mock.__mock.invokeProvider('definition', doc, reference.offsetToPosition(FEATURES, FEATURES.indexOf('helper(1') + 1), token());
    const syms = await h.mock.__mock.invokeProvider('documentSymbol', doc, token());
    const folds = await h.mock.__mock.invokeProvider('foldingRange', doc, {}, token());
    assert.ok(Array.isArray(comp) && comp.length > 10, 'completion from LSP');
    assert.ok(hov && hov.contents && typeof hov.contents.value === 'string', 'hover from LSP');
    assert.ok(Array.isArray(def) && def.length === 1 && def[0].uri.toString() === doc.uri.toString(), 'definition from LSP');
    assert.ok(Array.isArray(syms) && syms.length > 0, 'documentSymbol from LSP');
    assert.ok(Array.isArray(folds) && folds.length > 0, 'foldingRange from LSP');
    assert.deepStrictEqual(h.calls.completions, c0.completions, 'local completions not called in ready state');
    assert.deepStrictEqual(h.calls.hover, c0.hover, 'local hover not called');
    assert.deepStrictEqual(h.calls.definition, c0.definition, 'local definition not called');
    assert.deepStrictEqual(h.calls.documentSymbols, c0.documentSymbols, 'local documentSymbols not called');
    assert.deepStrictEqual(h.calls.foldingRanges, c0.foldingRanges, 'local foldingRanges not called');
    // formatting is always local
    const edits = await h.mock.__mock.invokeProvider('documentFormatting', doc, { tabSize: 4 });
    assert.ok(Array.isArray(edits));
    assert.strictEqual(h.calls.format, 1, 'local format called by the formatting provider');
    assert.strictEqual(h.calls.runCheck, 0);
  } finally {
    h.dispose();
    await sleep(200);
  }
});

test('C05/E15', 'failed server -> local fallback for all five features + formatting; diagnostics empty; runCheck 0; one info message', async () => {
  const h = makeHarness({ lsp: { enabled: true, serverPath: path.join('Z:\\', 'no-such-t5', 'server.js'), enableDiagnostics: true }, toolkit: { cliPath: NATIVE } });
  try {
    await h.waitLog('failed to start', 3000);
    assert.ok(h.text().includes('LSP is unavailable'));
    const doc = vdoc(h.mock, FEATURES, { name: 'c05.jde' });
    h.mock.__mock.addDocument(doc);
    h.mock.__mock.openDocument(doc);
    h.mock.__mock.setActiveEditor({ document: doc });
    await sleep(60);
    const comp = await h.mock.__mock.invokeProvider('completion', doc, doc.positionAt(FEATURES.length), token());
    const hov = await h.mock.__mock.invokeProvider('hover', doc, reference.offsetToPosition(FEATURES, FEATURES.indexOf('helper(1') + 1), token());
    const def = await h.mock.__mock.invokeProvider('definition', doc, reference.offsetToPosition(FEATURES, FEATURES.indexOf('helper(1') + 1), token());
    const syms = await h.mock.__mock.invokeProvider('documentSymbol', doc, token());
    const folds = await h.mock.__mock.invokeProvider('foldingRange', doc, {}, token());
    assert.ok(Array.isArray(comp) && comp.length > 10, 'fallback completion');
    assert.ok(hov && hov.contents && typeof hov.contents.value === 'string', 'fallback hover');
    assert.ok((Array.isArray(def) && def.length === 1) || (def && def.uri && def.range), 'fallback definition (legacy returns a single Location)');
    assert.ok(Array.isArray(syms) && syms.length > 0, 'fallback documentSymbol');
    assert.ok(Array.isArray(folds) && folds.length > 0, 'fallback folding');
    assert.ok(h.calls.completions > 0 && h.calls.hover > 0 && h.calls.definition > 0 && h.calls.documentSymbols > 0 && h.calls.foldingRanges > 0, 'local core used in failed state');
    const edits = await h.mock.__mock.invokeProvider('documentFormatting', doc, { tabSize: 4 });
    assert.ok(Array.isArray(edits) && h.calls.format === 1, 'formatting local');
    assert.strictEqual(h.calls.runCheck, 0, 'legacy diagnostics never run even though LSP failed');
    assert.strictEqual(collectionOf(h).map.size, 0, 'diagnostic collection stays empty in failed state');
    assert.strictEqual(h.infos.length, 1, 'one non-modal info message');
    assert.ok(h.mock.__mock.statusBarItems[0].text === 'Jadeer: LSP 不可用', 'status bar: ' + h.mock.__mock.statusBarItems[0].text);
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('C05/E15b', 'failed server (factory throws) -> fail-soft, local fallback, no unhandled error', async () => {
  const fake = createFakeClientFactory({});
  const boom = () => { throw new Error('client factory exploded'); };
  const h = makeHarness({ factory: boom });
  try {
    await h.waitLog('failed to start', 2000);
    assert.ok(h.text().includes('client factory exploded'));
    const doc = vdoc(h.mock, FEATURES, { name: 'c05b.jde' });
    h.mock.__mock.openDocument(doc);
    const items = await h.mock.__mock.invokeProvider('completion', doc, doc.positionAt(FEATURES.length), token());
    assert.ok(Array.isArray(items) && items.length > 0);
    assert.strictEqual(h.calls.runCheck, 0);
    assert.strictEqual(fake.created.length, 0);
  } finally {
    h.dispose();
    await sleep(30);
  }
});

test('E15-no-node', 'enabled=true with an invalid nodePath (no usable Node): fail-soft → failed, local fallback, diagnostics empty, runCheck 0, one info hint', async () => {
  const h = makeHarness({
    lsp: { enabled: true, nodePath: path.join('C:\\', 'no-such-t5-node', 'node.exe'), enableDiagnostics: true, diagnosticDebounceMs: 0 },
    toolkit: { cliPath: NATIVE }
  });
  try {
    await h.waitLog('LSP is unavailable', 5000);
    assert.ok(!h.text().includes('LSP server ready'), 'never ready without Node');
    assert.strictEqual(h.calls.runCheck, 0, 'no legacy runCheck while failed');
    const doc = vdoc(h.mock, FEATURES, { name: 'e15-nonode.jde' });
    h.mock.__mock.openDocument(doc);
    h.mock.__mock.setActiveEditor({ document: doc });
    await sleep(50);
    const comp = await h.mock.__mock.invokeProvider('completion', doc, doc.positionAt(FEATURES.length), token());
    assert.ok(Array.isArray(comp) && comp.length > 10, 'local fallback completion');
    assert.ok(h.calls.completions > 0, 'local core used as fallback');
    const edits = await h.mock.__mock.invokeProvider('documentFormatting', doc, { tabSize: 4 });
    assert.ok(Array.isArray(edits), 'local formatting works');
    assert.strictEqual(collectionOf(h).map.size, 0, 'diagnostics stay empty');
    assert.strictEqual(h.calls.runCheck, 0, 'legacy diagnostics remain disabled even with no Node');
    assert.strictEqual(h.infos.length, 1, 'one non-modal info hint');
    assert.strictEqual(h.mock.__mock.statusBarItems[0].text, 'Jadeer: LSP 不可用');
  } finally {
    h.dispose();
    await sleep(80);
  }
});

test('C06/E10', 'enabled=false: legacy behavior returns: runCheck called, local providers serve, no client creation', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory, lsp: { enabled: false, enableDiagnostics: false }, toolkit: { cliPath: NATIVE, enableDiagnostics: true, debounceMs: 10 } });
  try {
    const doc = vdoc(h.mock, FEATURES, { name: 'c06.jde' });
    h.mock.__mock.addDocument(doc);
    h.mock.__mock.openDocument(doc);
    await sleep(120);
    assert.strictEqual(fake.created.length, 0, 'no LSP client when jadeer.lsp.enabled=false');
    assert.ok(h.calls.runCheck >= 1, 'legacy diagnostics runCheck is called when enabled=false');
    assert.ok(!h.text().includes('[lsp]'), 'no LSP logs when disabled');
    const items = await h.mock.__mock.invokeProvider('completion', doc, doc.positionAt(FEATURES.length), token());
    assert.ok(Array.isArray(items) && items.length > 0, 'legacy local completion works');
    assert.ok(h.calls.completions >= 1);
  } finally {
    h.dispose();
    await sleep(40);
  }
});

// ---------------------------------------------------------------- E01-E06

test('E01/E02-E06', 'real client+server: VS Code objects, enum mapping by NAME, ranges and content', async () => {
  const h = makeHarness({ lsp: { enabled: true, enableDiagnostics: false, diagnosticDebounceMs: 0 }, toolkit: { cliPath: NATIVE } });
  try {
    await h.waitReadyCount(1, 20000);
    assert.strictEqual(h.mock.__mock.providers.completion.length, 1);
    assert.strictEqual(h.mock.__mock.providers.hover.length, 1);
    assert.strictEqual(h.mock.__mock.providers.definition.length, 1);
    assert.strictEqual(h.mock.__mock.providers.documentSymbol.length, 1);
    assert.strictEqual(h.mock.__mock.providers.foldingRange.length, 1);
    assert.strictEqual(h.mock.__mock.providers.documentFormatting.length, 1);
    assert.strictEqual(h.mock.__mock.providers.documentRangeFormatting.length, 1);
    assert.strictEqual(h.mock.__mock.collections.length, 1, 'single diagnostic collection');
    for (const cmd of ['jadeer.toolkit.checkNow', 'jadeer.toolkit.showOutput', 'jadeer.toolkit.resetService', 'jadeer.lsp.restart']) {
      assert.ok(h.mock.__mock.registeredCommands.has(cmd), 'command registered: ' + cmd);
    }
    const doc = vdoc(h.mock, FEATURES, { name: 'e02.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(80);

    // --- reference expectations from the shared core through the independent mapper
    const svc = createToolkitService({});
    svc.setDocument({ uri: doc.uri.toString(), text: FEATURES, version: 1 });
    const V = h.mock;

    // E02 completion
    const endPos = reference.offsetToPosition(FEATURES, FEATURES.length);
    const expectedItems = reference.completionItems(svc.completions({ uri: doc.uri.toString(), offset: FEATURES.length }));
    const items = await h.mock.__mock.invokeProvider('completion', doc, new Position(endPos.line, endPos.character), token());
    assert.deepStrictEqual(items.map((i) => i.label), expectedItems.map((i) => i.label), 'labels/order equal the independent mapping');
    assert.ok(items.every((i) => i instanceof V.CompletionItem));
    const byLabel = (l) => items.find((i) => i.label === l);
    const print = byLabel('print');
    assert.strictEqual(print.kind, V.CompletionItemKind.Function, 'LSP Function (3) → VS Code Function (2)');
    assert.strictEqual(V.CompletionItemKind.Function, 2);
    assert.strictEqual(byLabel('if').kind, V.CompletionItemKind.Keyword, 'LSP Keyword (14) → VS Code Keyword (13)');
    assert.strictEqual(V.CompletionItemKind.Keyword, 13);
    assert.strictEqual(print.detail, 'print(...)');
    assert.ok(print.documentation instanceof V.MarkdownString);
    assert.ok(print.documentation.value.includes('内建函数'));
    assert.ok(print.insertText instanceof V.SnippetString, 'insertTextFormat 2 → SnippetString');
    assert.strictEqual(print.insertText.value, 'print(${1:value})');
    assert.strictEqual(print.sortText, '2_api_print');
    assert.strictEqual(print.filterText, 'print');
    assert.strictEqual(print.range, undefined, 'no explicit range (VS Code default word range)');
    assert.ok(!(byLabel('helper').insertText instanceof V.SnippetString), 'no insertText for plain symbol');
    for (const expected of expectedItems) {
      const actual = byLabel(expected.label);
      const kindName = LSP_COMPLETION_KIND_NAMES[expected.kind];
      if (kindName) assert.strictEqual(actual.kind, V.CompletionItemKind[kindName], 'kind mapping for ' + expected.label);
    }

    // E03 hover
    const hoverOffset = FEATURES.indexOf('helper(1') + 1;
    const hpos = reference.offsetToPosition(FEATURES, hoverOffset);
    const expHover = reference.hover(FEATURES, svc.hover({ uri: doc.uri.toString(), offset: hoverOffset }));
    const hov = await h.mock.__mock.invokeProvider('hover', doc, new Position(hpos.line, hpos.character), token());
    assert.ok(hov instanceof V.Hover);
    assert.ok(hov.contents instanceof V.MarkdownString);
    assert.strictEqual(hov.contents.value, expHover.contents.value);
    assert.ok(hov.contents.value.includes('func helper'));
    assert.ok(hov.range instanceof V.Range);
    assert.deepStrictEqual([hov.range.start.line, hov.range.start.character, hov.range.end.line, hov.range.end.character],
      [expHover.range.start.line, expHover.range.start.character, expHover.range.end.line, expHover.range.end.character]);
    const noHover = await h.mock.__mock.invokeProvider('hover', doc, new Position(2, 0), token()); // blank line
    assert.ok(noHover === undefined || noHover === null, 'null hover → undefined/empty');
    const xLine = FEATURES.split('\n').findIndex((l) => l.includes('"x"'));
    const xChar = FEATURES.split('\n')[xLine].indexOf('"x"') + 1;
    const hoverInString = await h.mock.__mock.invokeProvider('hover', doc, new Position(xLine, xChar), token());
    assert.ok(hoverInString === undefined || hoverInString === null);

    // E04 definition
    const expDef = reference.definition(FEATURES, doc.uri.toString(), svc.definition({ uri: doc.uri.toString(), offset: hoverOffset }));
    const defs = await h.mock.__mock.invokeProvider('definition', doc, new Position(hpos.line, hpos.character), token());
    assert.ok(Array.isArray(defs) && defs.length === 1);
    assert.ok(defs[0] instanceof V.Location);
    assert.strictEqual(defs[0].uri.toString(), expDef[0].uri);
    assert.deepStrictEqual([defs[0].range.start.line, defs[0].range.start.character, defs[0].range.end.line, defs[0].range.end.character],
      [expDef[0].range.start.line, expDef[0].range.start.character, expDef[0].range.end.line, expDef[0].range.end.character]);
    const noDef = await h.mock.__mock.invokeProvider('definition', doc, new Position(2, 0), token());
    assert.ok(noDef === undefined || noDef === null || (Array.isArray(noDef) && noDef.length === 0));

    // E05 documentSymbol
    const expSyms = reference.documentSymbols(FEATURES, svc.documentSymbols({ uri: doc.uri.toString() }));
    const syms = await h.mock.__mock.invokeProvider('documentSymbol', doc, token());
    assert.ok(Array.isArray(syms));
    const checkSym = (actual, expected) => {
      assert.ok(actual instanceof V.DocumentSymbol);
      assert.strictEqual(actual.name, expected.name);
      assert.strictEqual(actual.kind, V.SymbolKind[LSP_SYMBOL_KIND_NAMES[expected.kind]], 'symbol kind by name for ' + expected.name);
      assert.strictEqual(actual.detail, '');
      assert.deepStrictEqual([actual.range.start.line, actual.range.start.character, actual.range.end.line, actual.range.end.character], [expected.range.start.line, expected.range.start.character, expected.range.end.line, expected.range.end.character]);
      assert.deepStrictEqual([actual.selectionRange.start.line, actual.selectionRange.start.character, actual.selectionRange.end.line, actual.selectionRange.end.character], [expected.selectionRange.start.line, expected.selectionRange.start.character, expected.selectionRange.end.line, expected.selectionRange.end.character]);
      assert.strictEqual(actual.children.length, expected.children.length, 'children count for ' + actual.name);
      expected.children.forEach((c, i) => checkSym(actual.children[i], c));
    };
    assert.strictEqual(syms.length, expSyms.length);
    expSyms.forEach((e, i) => checkSym(syms[i], e));
    const widget = syms.find((s) => s.name === 'Widget');
    assert.strictEqual(widget.kind, V.SymbolKind.Class, 'LSP Class (5) → VS Code Class (4)');
    const helperSym = syms.find((s) => s.name === 'helper');
    assert.strictEqual(helperSym.kind, V.SymbolKind.Function, 'LSP Function (12) → VS Code Function (11)');
    assert.strictEqual(V.SymbolKind.Function, 11);
    assert.strictEqual(widget.children.find((c) => c.name === 'changed').kind, V.SymbolKind.Event, 'LSP Event (24) → VS Code Event (23)');
    assert.strictEqual(syms.find((s) => s.name === 'Color').children[0].kind, V.SymbolKind.EnumMember, 'LSP EnumMember (22) → VS Code EnumMember (21)');

    // E06 folding
    const expFold = reference.foldingRanges(svc.foldingRanges({ uri: doc.uri.toString() }));
    const folds = await h.mock.__mock.invokeProvider('foldingRange', doc, {}, token());
    assert.strictEqual(folds.length, expFold.length);
    for (let i = 0; i < expFold.length; i++) {
      assert.ok(folds[i] instanceof V.FoldingRange);
      assert.strictEqual(folds[i].start, expFold[i].startLine);
      assert.strictEqual(folds[i].end, expFold[i].endLine);
      const expectedKind = expFold[i].kind === 'comment' ? V.FoldingRangeKind.Comment : expFold[i].kind === 'imports' ? V.FoldingRangeKind.Imports : undefined;
      assert.strictEqual(folds[i].kind, expectedKind, 'folding kind for range ' + i);
    }
    assert.ok(folds.some((f) => f.kind === V.FoldingRangeKind.Comment));
    assert.ok(folds.some((f) => f.kind === V.FoldingRangeKind.Imports));
    assert.ok(h.calls.runCheck === 0);
  } finally {
    h.dispose();
    await sleep(250);
  }
});

test('E07', 'diagnostics → VS Code collection mapping (severity 1..4, source/code/message/range, data ignored, empty clears, stale version dropped)', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory, lsp: { enabled: true, enableDiagnostics: true, diagnosticDebounceMs: 0 } });
  try {
    await h.waitReadyCount(1, 3000);
    const doc = vdoc(h.mock, 'func main() -> void:\n    print(1)\n', { name: 'e07.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(40);
    const client = fake.created[0];
    const base = { uri: doc.uri.toString(), version: 1 };
    const mk = (severity, line, code) => ({
      range: { start: { line, character: 0 }, end: { line, character: 5 } },
      severity, code, source: 'jadeer-cli', message: 'message ' + code,
      data: { phase: 'sema', module: 'main' }
    });
    client.emitDiagnostics(Object.assign({ diagnostics: [mk(1, 0, 'Err'), mk(2, 1, 'Warn'), mk(3, 1, 'Info'), mk(4, 1, 'Hint')] }, base));
    const col = collectionOf(h);
    let diags = col.map.get(doc.uri.toString());
    assert.strictEqual(diags.length, 4);
    for (const d of diags) assert.ok(d instanceof (h.mock.Diagnostic));
    assert.deepStrictEqual(diags.map((d) => d.severity), [h.mock.DiagnosticSeverity.Error, h.mock.DiagnosticSeverity.Warning, h.mock.DiagnosticSeverity.Information, h.mock.DiagnosticSeverity.Hint]);
    assert.deepStrictEqual(diags.map((d) => d.code), ['Err', 'Warn', 'Info', 'Hint']);
    assert.ok(diags.every((d) => d.source === 'jadeer-cli'));
    assert.strictEqual(diags[0].message, 'message Err');
    assert.deepStrictEqual([diags[0].range.start.line, diags[0].range.start.character, diags[0].range.end.line, diags[0].range.end.character], [0, 0, 0, 5]);
    assert.strictEqual(diags[0].data, undefined, 'data is ignored');
    assert.strictEqual(diags[0].relatedInformation, undefined);

    // a newer publish replaces the previous array
    client.emitDiagnostics(Object.assign({ diagnostics: [mk(1, 0, 'Only')] }, base));
    diags = col.map.get(doc.uri.toString());
    assert.deepStrictEqual(diags.map((d) => d.code), ['Only'], 'new publish replaces the old diagnostics');

    // stale version (< open document version) is dropped
    h.mock.__mock.changeDocument(doc, 'func main() -> void:\n    print(2)\n', 5);
    await sleep(20);
    client.emitDiagnostics({ uri: doc.uri.toString(), version: 4, diagnostics: [mk(1, 0, 'Stale')] });
    assert.deepStrictEqual(col.map.get(doc.uri.toString()).map((d) => d.code), ['Only'], 'stale version ignored');

    // empty array clears
    client.emitDiagnostics({ uri: doc.uri.toString(), version: 5, diagnostics: [] });
    assert.deepStrictEqual(col.map.get(doc.uri.toString()), [], 'empty array clears');

    // malformed notification is ignored without throwing
    client.emitDiagnostics({ uri: doc.uri.toString() });
    client.emitDiagnostics(null);
    // a set for a closed/unknown document with diagnostics is ignored; empty clears are allowed
    client.emitDiagnostics({ uri: 'file:///C:/not-open-e07.jde', version: 1, diagnostics: [mk(1, 0, 'Ghost')] });
    assert.ok(!col.map.has('file:///C:/not-open-e07.jde'), 'no diagnostics resurrected for unopened doc');
    assert.strictEqual(h.logs.filter((l) => l.level === 'error').length, 0, 'no internal error logged for malformed publishes');
    assert.strictEqual(h.calls.runCheck, 0);
  } finally {
    h.dispose();
    await sleep(40);
  }
});

test('E07/E11/E12', 'real native: diagnostics collection gets real UndefinedName; Windows URI with spaces/CJK/emoji; untitled; didClose clears', async () => {
  assert.ok(fs.existsSync(NATIVE), 'native CLI missing');
  const h = makeHarness({ lsp: { enabled: true, enableDiagnostics: true, diagnosticDebounceMs: 0, checkTimeoutMs: 10000 }, toolkit: { cliPath: NATIVE } });
  const tmp = makeTempDir();
  try {
    await h.waitReadyCount(1, 20000);
    // real disk file with Chinese/emoji/space in its path
    const dir = path.join(tmp, '张三 项目 🚀');
    const file = writeFile(dir, 'a b ✓.jde', 'func main() -> void:\n    print(undefined_name)\n');
    const realUri = fileUri(file);
    const doc = new MockDocument({ uri: parseUri(realUri), text: fs.readFileSync(file, 'utf8'), version: 1 });
    h.mock.__mock.openDocument(doc);
    const col = collectionOf(h);
    const ok = await waitUntil(() => { const d = col.map.get(realUri); return Array.isArray(d) && d.length === 1; }, 15000, 30);
    assert.ok(ok, 'real native diagnostic arrived in the VS Code collection');
    const diag = col.map.get(realUri)[0];
    assert.ok(diag instanceof h.mock.Diagnostic);
    assert.strictEqual(diag.code, 'UndefinedName');
    assert.strictEqual(diag.source, 'jadeer-cli');
    assert.strictEqual(diag.severity, h.mock.DiagnosticSeverity.Error);
    assert.strictEqual(diag.message, "undefined name 'undefined_name'");
    assert.deepStrictEqual([diag.range.start.line, diag.range.start.character, diag.range.end.line, diag.range.end.character], [1, 10, 1, 24]);
    assert.strictEqual(h.mock.DiagnosticSeverity.Error, 0, 'VS Code Error enum value');
    // features on the same URI work end-to-end
    const syms = await h.mock.__mock.invokeProvider('documentSymbol', doc, token());
    assert.ok(Array.isArray(syms) && syms.some((s) => s.name === 'main'));
    const comp = await h.mock.__mock.invokeProvider('completion', doc, new Position(0, 0), token());
    assert.ok(Array.isArray(comp) && comp.length > 0);
    // closing clears the collection entry (didClose → server publishes [] without version)
    h.mock.__mock.closeDocument(doc);
    const cleared = await waitUntil(() => { const d = col.map.get(realUri); return Array.isArray(d) && d.length === 0; }, 5000, 25);
    assert.ok(cleared, 'didClose clears diagnostics through the LSP publish []');

    // untitled document: diagnostics arrive for the untitled URI
    const untitledUri = 'untitled:Untitled-77';
    const udoc = new MockDocument({ uri: parseUri(untitledUri), text: 'func main() -> void:\n    print(undefined_name)\n', version: 1 });
    h.mock.__mock.openDocument(udoc);
    const uok = await waitUntil(() => { const d = col.map.get(untitledUri); return Array.isArray(d) && d.length === 1; }, 15000, 30);
    assert.ok(uok, 'untitled diagnostics published to the untitled uri');
    assert.strictEqual(col.map.get(untitledUri)[0].code, 'UndefinedName');
    const ucomp = await h.mock.__mock.invokeProvider('completion', udoc, new Position(0, 0), token());
    assert.ok(Array.isArray(ucomp) && ucomp.length > 0, 'features work for untitled docs');
    h.mock.__mock.closeDocument(udoc);
    assert.strictEqual(h.calls.runCheck, 0, 'legacy runCheck never called');
  } finally {
    h.dispose();
    await sleep(300);
    removeTree(tmp);
  }
});

test('E08', 'event forwarding: open/change/save/close → exact notifications (fake client), non-jadeer ignored, new docs while not ready are synced on ready', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  try {
    const doc = vdoc(h.mock, 'func main() -> void:\n    print(1)\n', { name: 'e08.jde' });
    h.mock.__mock.openDocument(doc);
    await h.waitReadyCount(1, 3000);
    const client = fake.created[0];
    const notes = () => client.records.notifications;
    assert.ok(notes().some((n) => n.method === 'textDocument/didOpen' && n.params.textDocument.uri === doc.uri.toString()), 'didOpen on ready');
    h.mock.__mock.changeDocument(doc, 'func main() -> void:\n    print(2)\n', 2);
    const ch = notes().filter((n) => n.method === 'textDocument/didChange').pop();
    assert.deepStrictEqual(ch.params, { textDocument: { uri: doc.uri.toString(), version: 2 }, contentChanges: [{ text: 'func main() -> void:\n    print(2)\n' }] });
    assert.ok(!('range' in ch.params.contentChanges[0]) && !('rangeLength' in ch.params.contentChanges[0]));
    h.mock.__mock.saveDocument(doc);
    const sv = notes().filter((n) => n.method === 'textDocument/didSave').pop();
    assert.deepStrictEqual(sv.params, { textDocument: { uri: doc.uri.toString() } });
    h.mock.__mock.closeDocument(doc);
    assert.ok(notes().some((n) => n.method === 'textDocument/didClose' && n.params.textDocument.uri === doc.uri.toString()));
    const countBefore = notes().length;
    const py = vdoc(h.mock, 'print(1)\n', { name: 'e08.py', languageId: 'python' });
    h.mock.__mock.openDocument(py);
    h.mock.__mock.changeDocument(py, 'print(2)\n', 2);
    h.mock.__mock.saveDocument(py);
    h.mock.__mock.closeDocument(py);
    await sleep(40);
    assert.strictEqual(notes().length, countBefore, 'non-jadeer documents produce no notifications');
  } finally {
    h.dispose();
    await sleep(40);
  }
  // opened while starting → didOpen is sent during the ready resync
  const startDeferred = deferred();
  const fake2 = createFakeClientFactory({ start() { return startDeferred.promise; } });
  const h2 = makeHarness({ factory: fake2.factory });
  try {
    const doc = vdoc(h2.mock, 'func main() -> void:\n    print(1)\n', { name: 'e08-resync.jde' });
    h2.mock.__mock.openDocument(doc);
    await sleep(40);
    assert.strictEqual(fake2.created[0].records.notifications.filter((n) => n.method === 'textDocument/didOpen').length, 0, 'no didOpen before ready');
    startDeferred.resolve({ capabilities: {}, serverInfo: { name: 'jadeer-lsp', version: '1.0.0' } });
    await h2.waitReadyCount(1, 2000);
    assert.ok(fake2.created[0].records.notifications.some((n) => n.method === 'textDocument/didOpen' && n.params.textDocument.uri === doc.uri.toString()), 'didOpen re-sent on ready');
  } finally {
    h2.dispose();
    await sleep(40);
  }
});

test('E10/R04', 'config changes: clamp + initializationOptions, every lsp setting and toolkit.cliPath restarts, toolkit diagnostic settings do not', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({
    factory: fake.factory,
    lsp: { enabled: true, enableDiagnostics: true, diagnosticDebounceMs: 300, checkTimeoutMs: 10000, maxDocumentChars: 400000, nodePath: '', serverPath: '' },
    toolkit: { cliPath: 'jadeer', enableDiagnostics: true, debounceMs: 300, checkTimeoutMs: 10000 }
  });
  try {
    await h.waitReadyCount(1, 3000);
    const initOpts = (c) => c.opts.initializeParams.initializationOptions;
    assert.deepStrictEqual(initOpts(fake.created[0]), { cliPath: 'jadeer', enableDiagnostics: true, diagnosticDebounceMs: 300, checkTimeoutMs: 10000, maxDocumentChars: 400000 });
    const caps = fake.created[0].opts.initializeParams.capabilities;
    assert.deepStrictEqual(caps.general.positionEncodings, ['utf-16']);
    assert.strictEqual(fake.created[0].opts.initializeParams.processId !== undefined, true);
    assert.ok(fake.created[0].opts.initializeParams.clientInfo && fake.created[0].opts.initializeParams.clientInfo.name);

    // clamp all numeric options with out-of-range values
    const mock = h.mock.__mock;
    mock.config.lsp.diagnosticDebounceMs = 99999;
    mock.config.lsp.checkTimeoutMs = 50;
    mock.config.lsp.maxDocumentChars = 0;
    mock.config.lsp.enableDiagnostics = false;
    mock.fireConfigurationChange('jadeer.lsp');
    await waitUntil(() => fake.created.length >= 2 && fake.created[1].records.startCalls >= 1, 2000);
    await h.waitReadyCount(2, 2000);
    assert.strictEqual(fake.created[0].records.stops, 1, 'old client stopped on config change');
    assert.deepStrictEqual(initOpts(fake.created[1]), { cliPath: 'jadeer', enableDiagnostics: false, diagnosticDebounceMs: 5000, checkTimeoutMs: 1000, maxDocumentChars: 1 });

    // toolkit.cliPath change restarts and is forwarded (including spaces/non-ASCII)
    mock.config.toolkit.cliPath = 'C:\\Program Files\\Jadeer ✓\\jadeer.exe';
    mock.fireConfigurationChange('jadeer.toolkit');
    await waitUntil(() => fake.created.length >= 3, 2000);
    await h.waitReadyCount(3, 2000);
    assert.strictEqual(initOpts(fake.created[2]).cliPath, 'C:\\Program Files\\Jadeer ✓\\jadeer.exe');

    // legacy-only diagnostic settings must NOT restart the LSP client
    const n = fake.created.length;
    mock.config.toolkit.enableDiagnostics = false;
    mock.config.toolkit.debounceMs = 123;
    mock.config.toolkit.checkTimeoutMs = 2222;
    mock.fireConfigurationChange('jadeer.toolkit');
    await sleep(100);
    assert.strictEqual(fake.created.length, n, 'toolkit diagnostic settings do not restart the server while LSP is enabled');

    // enabled=false stops the client and falls back to legacy providers
    mock.config.lsp.enabled = false;
    mock.fireConfigurationChange('jadeer.lsp');
    await waitUntil(() => fake.created[n - 1].records.stops >= 1, 2000);
    const doc = vdoc(h.mock, FEATURES, { name: 'e10.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(60);
    const items = await h.mock.__mock.invokeProvider('completion', doc, doc.positionAt(FEATURES.length), token());
    assert.ok(Array.isArray(items) && items.length > 0, 'disabled: legacy completion');
    assert.ok(h.calls.completions > 0);
    assert.strictEqual(fake.created.length, n, 'no new client while disabled');

    // enabled=true again starts a fresh client
    mock.config.lsp.enabled = true;
    mock.fireConfigurationChange('jadeer.lsp');
    await waitUntil(() => fake.created.length >= n + 1, 2000);
    await h.waitReadyCount(4, 2000);
    assert.ok(h.calls.runCheck === 0, 'legacy runCheck never invoked across all config transitions');
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('E13', 'no duplicate collection/provider; new diagnostics replace old; crash clears; restart re-publishes', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  try {
    await h.waitReadyCount(1, 3000);
    const doc = vdoc(h.mock, 'func main() -> void:\n    print(1)\n', { name: 'e13.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(30);
    const col = collectionOf(h);
    const c = fake.created[0];
    const mk = (code) => ({ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code, source: 'jadeer-cli', message: code });
    c.emitDiagnostics({ uri: doc.uri.toString(), version: 1, diagnostics: [mk('A'), mk('B')] });
    assert.deepStrictEqual(col.map.get(doc.uri.toString()).map((d) => d.code), ['A', 'B']);
    c.emitDiagnostics({ uri: doc.uri.toString(), version: 1, diagnostics: [mk('C')] });
    assert.deepStrictEqual(col.map.get(doc.uri.toString()).map((d) => d.code), ['C'], 'new publish replaces the old array');
    assert.strictEqual(h.mock.__mock.collections.length, 1, 'one collection only');
    // crash clears the collection and restarts; providers not re-registered
    const counts = JSON.stringify(Object.fromEntries(Object.entries(h.mock.__mock.providers).map(([k, v]) => [k, v.length])));
    c.emitExit({ code: 1, signal: null });
    assert.strictEqual(col.map.size, 0, 'crash clears the diagnostic collection');
    await waitUntil(() => fake.created.length >= 2, 2000);
    await h.waitReadyCount(2, 2000);
    assert.strictEqual(JSON.stringify(Object.fromEntries(Object.entries(h.mock.__mock.providers).map(([k, v]) => [k, v.length]))), counts, 'no duplicate provider registrations after restart');
    assert.strictEqual(h.mock.__mock.collections.length, 1, 'still a single collection');
    fake.created[1].emitDiagnostics({ uri: doc.uri.toString(), version: doc.version, diagnostics: [mk('AfterRestart')] });
    assert.deepStrictEqual(col.map.get(doc.uri.toString()).map((d) => d.code), ['AfterRestart'], 'new server publishes replace after restart');
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('E14', 'checkNow → LSP didSave notification (no legacy runCheck); resetService → LSP restart (not legacy service rebuild)', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  try {
    await h.waitReadyCount(1, 3000);
    const doc = vdoc(h.mock, FEATURES, { name: 'e14.jde' });
    h.mock.__mock.openDocument(doc);
    h.mock.__mock.setActiveEditor({ document: doc });
    await sleep(30);
    const c = fake.created[0];
    const beforeSave = c.records.notifications.filter((n) => n.method === 'textDocument/didSave').length;
    await h.mock.commands.executeCommand('jadeer.toolkit.checkNow');
    await sleep(30);
    assert.strictEqual(c.records.notifications.filter((n) => n.method === 'textDocument/didSave').length, beforeSave + 1, 'checkNow sends didSave to the LSP server');
    assert.strictEqual(h.calls.runCheck, 0, 'checkNow does not touch legacy runCheck');
    await h.mock.commands.executeCommand('jadeer.toolkit.resetService');
    await waitUntil(() => fake.created.length >= 2, 2000);
    await h.waitReadyCount(2, 2000);
    assert.strictEqual(c.records.stops, 1, 'resetService restarted the LSP client (old stopped)');
    assert.strictEqual(h.calls.runCheck, 0);
    // manual restart command works and resets the client too
    await h.mock.commands.executeCommand('jadeer.lsp.restart');
    await waitUntil(() => fake.created.length >= 3, 2000);
    await h.waitReadyCount(3, 2000);
    assert.strictEqual(fake.created[1].records.stops, 1);
    // restart while disabled only logs
    h.mock.__mock.config.lsp.enabled = false;
    h.mock.__mock.fireConfigurationChange('jadeer.lsp');
    await sleep(50);
    const n = fake.created.length;
    await h.mock.commands.executeCommand('jadeer.lsp.restart');
    await sleep(60);
    assert.strictEqual(fake.created.length, n, 'restart command ignored while disabled');
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('E16', 'dispose/deactivate: stop initiated synchronously, repeated dispose safe, no further client starts', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  await h.waitReadyCount(1, 3000);
  const client = fake.created[0];
  h.providers.dispose();
  assert.strictEqual(client.records.stops, 1, 'stop called synchronously by dispose');
  assert.strictEqual(client.records.kills, 0);
  h.providers.dispose();
  h.providers.dispose();
  assert.strictEqual(client.records.stops, 1, 'repeated dispose is idempotent for the client');
  await sleep(80);
  assert.strictEqual(fake.created.length, 1, 'no new client started after dispose');
  h.service.dispose();
});

// ------------------------------------------------------------------ B tests

test('B03', 'real client spawn: argv [serverPath,--stdio], cwd extension root, windowsHide, shell:false, pipes, ELECTRON_RUN_AS_NODE for candidate A', async () => {
  const calls = [];
  const spawnImpl = (exe, args, opts) => {
    calls.push({ exe, args: args.slice(), opts: Object.assign({}, opts) });
    return childProcess.spawn(exe, args, opts);
  };
  const client = createLspClient({
    serverPath: SERVER_PATH, cwd: REPO_ROOT, spawnImpl,
    initializeParams: initializeParams({ enableDiagnostics: false }),
    initializeTimeoutMs: 8000, shutdownTimeoutMs: 2000, exitTimeoutMs: 1000,
    log: () => {}
  });
  try {
    const res = await client.start();
    assert.ok(res && res.serverInfo && res.serverInfo.name === 'jadeer-lsp');
    assert.strictEqual(calls.length, 1);
    assert.strictEqual(calls[0].exe, process.execPath);
    assert.deepStrictEqual(calls[0].args, [SERVER_PATH, '--stdio']);
    assert.strictEqual(calls[0].opts.cwd, REPO_ROOT);
    assert.strictEqual(calls[0].opts.windowsHide, true);
    assert.strictEqual(calls[0].opts.shell, false);
    assert.deepStrictEqual(calls[0].opts.stdio, ['pipe', 'pipe', 'pipe']);
    assert.strictEqual(calls[0].opts.env.ELECTRON_RUN_AS_NODE, '1');
    assert.strictEqual(client.getState(), 'ready');
    const pid = client.getPid();
    assert.ok(Number.isInteger(pid) && pid > 0);
    const t0 = Date.now();
    await client.stop();
    const dt = Date.now() - t0;
    assert.strictEqual(client.getState(), 'stopped');
    assert.ok(dt <= 3500, 'stop completed in ' + dt + ' ms (<= 2s shutdown + 1s exit + kill grace)');
    await waitUntil(() => !pidAlive(pid), 1500, 20);
    assert.strictEqual(pidAlive(pid), false, 'server process is gone after stop');
  } finally {
    try { await client.stop(); } catch (_) { /* ignore */ }
  }
});

test('B04', 'explicit invalid nodePath fails with one candidate; automatic candidate A failure falls back to `node` (B) and becomes ready', async () => {
  // explicit invalid nodePath → exactly one candidate
  const attempts = [];
  const spawnExplicit = (exe, args, opts) => { attempts.push(exe); return childProcess.spawn(exe, args, opts); };
  const c1 = createLspClient({
    serverPath: SERVER_PATH, nodePath: path.join('C:\\', 'no-such-t5-node', 'node.exe'), cwd: REPO_ROOT,
    spawnImpl: spawnExplicit, initializeParams: initializeParams({ enableDiagnostics: false }), initializeTimeoutMs: 800, log: () => {}
  });
  let err1 = null;
  try { await c1.start(); } catch (err) { err1 = err; }
  assert.ok(err1, 'explicit invalid nodePath must fail');
  assert.strictEqual(attempts.length, 1, 'explicit nodePath: only that executable is tried');
  assert.ok(/nodePath|Node\.js/i.test(err1.message), 'error mentions nodePath / Node.js: ' + err1.message);
  assert.strictEqual(c1.getState(), 'failed');

  // automatic: A (process.execPath) fails with ENOENT, B (`node`) is real
  const tries = [];
  const fakeChild = () => {
    const { EventEmitter } = require('events');
    const { PassThrough } = require('stream');
    const ch = new EventEmitter();
    ch.stdout = new PassThrough(); ch.stderr = new PassThrough(); ch.stdin = new PassThrough();
    ch.pid = 424242; ch.killed = false; ch.exitCode = null;
    ch.kill = () => { ch.killed = true; setImmediate(() => ch.emit('close', null, 'SIGTERM')); return true; };
    setImmediate(() => { const e = new Error('spawn ENOENT'); e.code = 'ENOENT'; ch.emit('error', e); setImmediate(() => ch.emit('close', null, null)); });
    return ch;
  };
  const spawnAuto = (exe, args, opts) => {
    tries.push({ exe, env: opts.env });
    if (exe === process.execPath) return fakeChild();
    return childProcess.spawn(exe, args, opts);
  };
  const c2 = createLspClient({
    serverPath: SERVER_PATH, nodePath: '', cwd: REPO_ROOT, env: process.env, spawnImpl: spawnAuto,
    initializeParams: initializeParams({ enableDiagnostics: false }), initializeTimeoutMs: 8000, log: () => {}
  });
  try {
    const res = await c2.start();
    assert.ok(res && res.serverInfo && res.serverInfo.name === 'jadeer-lsp', 'candidate B (`node`) must succeed');
    assert.strictEqual(tries.length, 2, 'both candidates were attempted');
    assert.strictEqual(tries[0].exe, process.execPath);
    assert.strictEqual(tries[0].env.ELECTRON_RUN_AS_NODE, '1', 'candidate A sets ELECTRON_RUN_AS_NODE=1');
    assert.strictEqual(tries[1].exe, 'node');
    assert.ok(!tries[1].env.ELECTRON_RUN_AS_NODE, 'candidate B does not set ELECTRON_RUN_AS_NODE');
  } finally {
    try { await c2.stop(); } catch (_) { /* ignore */ }
  }
});

test('B05', 'client without serverPath rejects immediately (LSP_NO_SERVER); nonexistent serverPath with node exits early and fails', async () => {
  const c1 = createLspClient({ serverPath: '', cwd: REPO_ROOT, nodePath: process.execPath, log: () => {} });
  let e1 = null;
  try { await c1.start(); } catch (err) { e1 = err; }
  assert.ok(e1);
  assert.strictEqual(e1.code, 'LSP_START_FAILED');
  assert.ok(/serverPath/i.test(e1.message), 'message mentions serverPath: ' + e1.message);
  assert.strictEqual(c1.getState(), 'failed');

  const c2 = createLspClient({
    serverPath: path.join(ROOT, 'no-such-t5-server.js'), cwd: REPO_ROOT, nodePath: process.execPath,
    initializeParams: initializeParams({}), initializeTimeoutMs: 2000, log: () => {}
  });
  let e2 = null;
  const t0 = Date.now();
  try { await c2.start(); } catch (err) { e2 = err; }
  assert.ok(e2, 'node exits with code 1 for a missing script → start fails');
  assert.ok(Date.now() - t0 < 5000);
  assert.strictEqual(c2.getState(), 'failed');
});

const ROOT = REPO_ROOT;

test('B06', 'initialize timeout: a silent fake server is killed after initializeTimeoutMs and start rejects', async () => {
  const logs = [];
  const client = createLspClient({
    serverPath: SILENT_SERVER, cwd: REPO_ROOT, nodePath: process.execPath,
    initializeParams: initializeParams({}), initializeTimeoutMs: 350, log: (l, m) => logs.push(m)
  });
  const t0 = Date.now();
  let err = null;
  try { await client.start(); } catch (e) { err = e; }
  const dt = Date.now() - t0;
  assert.ok(err, 'start must reject on initialize timeout');
  assert.ok(/timed out/i.test(err.message), 'timeout message: ' + err.message);
  assert.ok(dt >= 300 && dt <= 2500, 'timeout fired after ~350ms: ' + dt);
  assert.strictEqual(client.getState(), 'failed');
  assert.strictEqual(client.getPid(), null, 'failed candidate child cleared');
  assert.ok(logs.some((m) => /timed out/i.test(m)), 'timeout is logged');
});

test('B07', 'handshake order on the wire: initialize → initialized → didOpen (extension resync); shutdown → exit on stop', async () => {
  const tmp = makeTempDir();
  const recordFile = path.join(tmp, 'record.jsonl');
  const client = createLspClient({
    serverPath: RECORDING_SERVER, cwd: REPO_ROOT, nodePath: process.execPath,
    env: Object.assign({}, process.env, { T5_RECORD: recordFile }),
    initializeParams: initializeParams({}), initializeTimeoutMs: 4000, log: () => {}
  });
  try {
    const res = await client.start();
    assert.strictEqual(res.serverInfo.name, 't5-recording-server');
    client.notify('textDocument/didOpen', { textDocument: { uri: 'file:///C:/t5/b07.jde', languageId: 'jadeer', version: 1, text: 'x' } });
    await sleep(80);
    let msgs = fs.readFileSync(recordFile, 'utf8').trim().split('\n').map((l) => JSON.parse(l));
    assert.deepStrictEqual(msgs.map((m) => m.method), ['initialize', 'initialized', 'textDocument/didOpen']);
    await client.stop();
    await sleep(80);
    msgs = fs.readFileSync(recordFile, 'utf8').trim().split('\n').map((l) => JSON.parse(l));
    assert.deepStrictEqual(msgs.map((m) => m.method).slice(-2), ['shutdown', 'exit']);
  } finally {
    try { await client.stop(); } catch (_) { /* ignore */ }
    removeTree(tmp);
  }

  // extension-level: after the fake server answers initialize, the open docs are synced with didOpen
  const tmp2 = makeTempDir();
  const record2 = path.join(tmp2, 'record2.jsonl');
  const realFactory = require(CLIENT_PATH).createLspClient;
  const h = makeHarness({
    factory: (opts) => realFactory(Object.assign({}, opts, { serverPath: RECORDING_SERVER, nodePath: process.execPath, env: Object.assign({}, process.env, { T5_RECORD: record2 }) })),
    lsp: { enabled: true, enableDiagnostics: false }
  });
  try {
    const doc = vdoc(h.mock, 'func main() -> void:\n    print(1)\n', { name: 'b07-extension.jde' });
    h.mock.__mock.addDocument(doc);
    h.mock.__mock.fireConfigurationChange();
    await h.waitReadyCount(1, 5000);
    await sleep(150);
    const msgs = fs.readFileSync(record2, 'utf8').trim().split('\n').map((l) => JSON.parse(l));
    const methods = msgs.map((m) => m.method).filter(Boolean);
    assert.deepStrictEqual(methods.slice(0, 3), ['initialize', 'initialized', 'textDocument/didOpen']);
    assert.strictEqual(msgs[2].params.textDocument.uri, doc.uri.toString());
    assert.strictEqual(msgs[2].params.textDocument.text, doc.getText());
  } finally {
    h.dispose();
    await sleep(200);
    removeTree(tmp2);
  }
});

test('B08', 'enabled=false: no client factory call, no LSP log; providers still registered', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory, lsp: { enabled: false }, toolkit: { enableDiagnostics: false } });
  try {
    await sleep(80);
    assert.strictEqual(fake.created.length, 0);
    assert.ok(!h.text().includes('[lsp]'));
    assert.strictEqual(h.mock.__mock.providers.completion.length, 1);
    assert.strictEqual(h.mock.__mock.providers.hover.length, 1);
    assert.strictEqual(h.mock.__mock.providers.documentFormatting.length, 1);
    assert.strictEqual(h.mock.__mock.registeredCommands.size, 4);
  } finally {
    h.dispose();
  }
});

test('B09/R08', 'stop() during initialize: start rejects with LSP_STOPPED, child is killed, no unhandled rejection', async () => {
  const client = createLspClient({
    serverPath: SILENT_SERVER, cwd: REPO_ROOT, nodePath: process.execPath,
    initializeParams: initializeParams({}), initializeTimeoutMs: 5000, log: () => {}
  });
  let startError = null;
  const startPromise = client.start().catch((e) => { startError = e; });
  await sleep(200);
  const pid = client.getPid();
  assert.ok(pid, 'child started');
  assert.strictEqual(client.getState(), 'starting');
  await client.stop();
  await startPromise;
  assert.ok(startError, 'start must reject when stopped during initialize');
  assert.strictEqual(startError.code, 'LSP_STOPPED');
  assert.strictEqual(client.getState(), 'stopped');
  await waitUntil(() => !pidAlive(pid), 2000, 20);
  assert.strictEqual(pidAlive(pid), false, 'silent child process was killed');

  // extension-level: dispose while the fake client start is pending
  const d = deferred();
  const fake = createFakeClientFactory({ start() { return d.promise; } });
  const h = makeHarness({ factory: fake.factory });
  await waitUntil(() => fake.created.length >= 1, 1000);
  h.providers.dispose();
  assert.strictEqual(fake.created[0].records.stops, 1);
  d.resolve({ capabilities: {}, serverInfo: { name: 'jadeer-lsp', version: '1.0.0' } });
  await sleep(80);
  assert.strictEqual(fake.created.length, 1, 'no restart after dispose');
  assert.ok(!h.text().includes('LSP server ready'), 'late resolve after dispose does not mark ready');
});

test('B10', 'candidate A exits before initialize → candidate B is tried and succeeds; when B also fails the client reports both failures', async () => {
  const { EventEmitter } = require('events');
  const { PassThrough } = require('stream');
  const makeExiter = () => {
    const ch = new EventEmitter();
    ch.stdout = new PassThrough(); ch.stderr = new PassThrough(); ch.stdin = new PassThrough();
    ch.pid = 555001; ch.killed = false; ch.exitCode = null;
    ch.kill = () => { ch.killed = true; setImmediate(() => ch.emit('close', null, 'SIGTERM')); return true; };
    setImmediate(() => setImmediate(() => ch.emit('close', 1, null)));
    return ch;
  };
  let calls = 0;
  const spawnImpl = (exe, args, opts) => {
    calls += 1;
    if (calls === 1) return makeExiter();
    return childProcess.spawn(exe, args, opts);
  };
  const c = createLspClient({
    serverPath: SERVER_PATH, nodePath: '', cwd: REPO_ROOT, env: process.env, spawnImpl,
    initializeParams: initializeParams({ enableDiagnostics: false }), initializeTimeoutMs: 5000, log: () => {}
  });
  try {
    const res = await c.start();
    assert.ok(res && res.serverInfo.name === 'jadeer-lsp', 'candidate B succeeded');
    assert.strictEqual(calls, 2);
    assert.ok(c.getState() === 'ready');
  } finally {
    try { await c.stop(); } catch (_) { /* ignore */ }
  }
  // both candidates fail with an immediate exit
  const c2 = createLspClient({
    serverPath: SERVER_PATH, nodePath: '', cwd: REPO_ROOT, env: process.env,
    spawnImpl: () => makeExiter(),
    initializeParams: initializeParams({}), initializeTimeoutMs: 1500, log: () => {}
  });
  let err = null;
  try { await c2.start(); } catch (e) { err = e; }
  assert.ok(err);
  assert.strictEqual(err.code, 'LSP_START_FAILED');
  assert.ok(Array.isArray(err.failures) && err.failures.length === 2, 'both candidates reported');
  assert.ok(err.failures.every((f) => /before initialize/i.test(f.message)));
  assert.strictEqual(c2.getState(), 'failed');
});

// ------------------------------------------------------------ R tests

test('R01', 'crash with a pending request: pending rejects, diagnostics clear, auto restart after delay, didOpen resync, new diagnostics publish', async () => {
  const fake = createFakeClientFactory({
    request(client, method, params) {
      if (method === 'textDocument/completion') {
        return new Promise((resolve, reject) => {
          client.pending.push({ resolve, reject });
          client.pendingInflight = { resolve, reject };
        });
      }
      return Promise.resolve(null);
    }
  });
  const h = makeHarness({ factory: fake.factory });
  try {
    await h.waitReadyCount(1, 3000);
    const doc = vdoc(h.mock, FEATURES, { name: 'r01.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(30);
    const c1 = fake.created[0];
    const pending = h.mock.__mock.invokeProvider('completion', doc, new Position(0, 0), token());
    await waitUntil(() => !!c1.pendingInflight, 1000);
    c1.emitDiagnostics({ uri: doc.uri.toString(), version: 1, diagnostics: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code: 'Before', source: 'jadeer-cli', message: 'before' }] });
    const col = collectionOf(h);
    assert.strictEqual(col.map.get(doc.uri.toString()).length, 1);
    const t0 = Date.now();
    c1.emitExit({ code: 1, signal: null });
    assert.strictEqual(col.map.size, 0, 'collection cleared immediately on crash');
    const result = await pending; // provider catches the rejection and returns []
    assert.deepStrictEqual(result, [], 'pending provider request settles (rejects locally → [])');
    await waitUntil(() => fake.created.length >= 2, 2000);
    await h.waitReadyCount(2, 3000);
    assert.ok(h.logs.some((l) => l.message.includes('exited unexpectedly')), 'crash logged');
    const c2 = fake.created[1];
    assert.ok(c2.records.notifications.some((n) => n.method === 'textDocument/didOpen' && n.params.textDocument.uri === doc.uri.toString()), 'open documents re-sent with didOpen after restart');
    c2.emitDiagnostics({ uri: doc.uri.toString(), version: doc.version, diagnostics: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code: 'After', source: 'jadeer-cli', message: 'after' }] });
    assert.deepStrictEqual(col.map.get(doc.uri.toString()).map((d) => d.code), ['After'], 'new diagnostics after restart');
    void t0;
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('R02', 'restart budget: 3 automatic restarts within the window then failed; manual restart resets the budget; no infinite loop', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  try {
    await h.waitReadyCount(1, 3000);
    const doc = vdoc(h.mock, FEATURES, { name: 'r02.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(30);
    // crash → auto restart #1 (client 2) ... until failed
    for (let i = 0; i < 4; i++) {
      const current = fake.created[fake.created.length - 1];
      current.emitExit({ code: 1, signal: null });
      if (i < 3) {
        await waitUntil(() => fake.created.length >= i + 2, 2000);
        await h.waitReadyCount(i + 2, 2000);
      }
    }
    await h.waitLog('budget exhausted', 3000);
    assert.strictEqual(fake.created.length, 4, 'initial client + 3 automatic restarts');
    await sleep(200);
    assert.strictEqual(fake.created.length, 4, 'no further automatic restart after budget exhaustion');
    assert.strictEqual(collectionOf(h).map.size, 0);
    assert.strictEqual(h.calls.runCheck, 0, 'still no legacy runCheck in failed state');
    const before = h.calls.completions;
    const items = await h.mock.__mock.invokeProvider('completion', doc, new Position(0, 0), token());
    assert.ok(Array.isArray(items) && h.calls.completions > before, 'local fallback active once failed');
    // manual restart resets the budget and starts a fresh client
    await h.mock.commands.executeCommand('jadeer.lsp.restart');
    await waitUntil(() => fake.created.length >= 5, 2000);
    await h.waitReadyCount(5, 3000);
    assert.ok(h.text().includes('automatic-restart budget reset'));
    // a new crash after the manual restart gets its automatic restarts again
    fake.created[4].emitExit({ code: 2, signal: null });
    await waitUntil(() => fake.created.length >= 6, 2000);
    await h.waitReadyCount(6, 3000);
    assert.strictEqual(fake.created.length, 6, 'auto restart budget was reset by the manual restart');
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('R03', 'manual jadeer.lsp.restart: old client stopped, diagnostics cleared, new client gets didOpen, diagnostics replaced, no duplicate providers', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  try {
    await h.waitReadyCount(1, 3000);
    const doc = vdoc(h.mock, FEATURES, { name: 'r03.jde' });
    h.mock.__mock.openDocument(doc);
    await sleep(30);
    const c1 = fake.created[0];
    c1.emitDiagnostics({ uri: doc.uri.toString(), version: 1, diagnostics: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code: 'Old', source: 'jadeer-cli', message: 'old' }] });
    await h.mock.commands.executeCommand('jadeer.lsp.restart');
    await waitUntil(() => fake.created.length >= 2, 2000);
    await h.waitReadyCount(2, 3000);
    assert.strictEqual(c1.records.stops, 1, 'old client stopped');
    const c2 = fake.created[1];
    assert.ok(c2.records.notifications.some((n) => n.method === 'textDocument/didOpen' && n.params.textDocument.uri === doc.uri.toString()), 'didOpen resent to the new client');
    assert.strictEqual(collectionOf(h).map.size, 0, 'previous diagnostics cleared before the new result');
    c2.emitDiagnostics({ uri: doc.uri.toString(), version: 2, diagnostics: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code: 'New', source: 'jadeer-cli', message: 'new' }] });
    assert.deepStrictEqual(collectionOf(h).map.get(doc.uri.toString()).map((d) => d.code), ['New']);
    assert.strictEqual(h.mock.__mock.collections.length, 1, 'no duplicate collection');
    assert.strictEqual(h.mock.__mock.providers.completion.length, 1, 'no duplicate provider registration');
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('R05', 'real client stop: shutdown→exit→process gone; pending/requests after stop are rejected with LSP_NOT_READY', async () => {
  const client = createLspClient({
    serverPath: SERVER_PATH, cwd: REPO_ROOT, nodePath: process.execPath,
    initializeParams: initializeParams({ enableDiagnostics: false }), initializeTimeoutMs: 6000,
    shutdownTimeoutMs: 2000, exitTimeoutMs: 1000, log: () => {}
  });
  const res = await client.start();
  assert.ok(res.result === undefined || res.serverInfo);
  const pid = client.getPid();
  assert.strictEqual(client.getState(), 'ready');
  await client.stop();
  assert.strictEqual(client.getState(), 'stopped');
  await waitUntil(() => !pidAlive(pid), 1500, 20);
  assert.strictEqual(pidAlive(pid), false, 'real server process is gone');
  let err = null;
  try { await client.request('textDocument/documentSymbol', { textDocument: { uri: virtualUri('r05.jde') } }); } catch (e) { err = e; }
  assert.ok(err);
  assert.strictEqual(err.code, 'LSP_NOT_READY');
  assert.strictEqual(client.notify('textDocument/didSave', { textDocument: { uri: virtualUri('r05.jde') } }), false, 'notify after stop returns false');
  await client.stop();
  assert.strictEqual(client.getState(), 'stopped', 'second stop is safe');
});

test('R07', 'rapid restarts/config changes: at most one active client at a time, old stopped last, eventually ready', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  try {
    await h.waitReadyCount(1, 3000);
    await sleep(20);
    h.mock.__mock.config.lsp.diagnosticDebounceMs = 101;
    h.mock.__mock.fireConfigurationChange('jadeer.lsp');
    h.mock.__mock.config.lsp.diagnosticDebounceMs = 102;
    h.mock.__mock.fireConfigurationChange('jadeer.lsp');
    h.mock.__mock.config.lsp.diagnosticDebounceMs = 103;
    h.mock.__mock.fireConfigurationChange('jadeer.lsp');
    await waitUntil(() => fake.created.length >= 2, 2000);
    await h.waitLog('LSP server ready', 3000);
    await waitUntil(() => fake.created.some((c) => c.opts.initializeParams.initializationOptions.diagnosticDebounceMs === 103 && c.state === 'ready'), 3000);
    await sleep(120);
    assert.ok(fake.maxActive <= 1, 'never more than one active client during rapid restarts: maxActive=' + fake.maxActive);
    assert.strictEqual(fake.active, 1, 'exactly one active client at the end');
    const last = fake.created[fake.created.length - 1];
    assert.strictEqual(last.opts.initializeParams.initializationOptions.diagnosticDebounceMs, 103, 'final config wins');
    for (const c of fake.created.slice(0, -1)) assert.ok(c.records.stops >= 1, 'every superseded client was stopped');
    assert.strictEqual(h.calls.runCheck, 0);
  } finally {
    h.dispose();
    await sleep(50);
  }
});

test('R09', 'stable ready window restores the auto-restart budget', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory, timings: { autoRestartDelayMs: 10, stableWindowMs: 90, maxAutoRestarts: 2 } });
  try {
    await h.waitReadyCount(1, 3000);
    // crash #1 → auto restart #1
    fake.created[0].emitExit({ code: 1, signal: null });
    await waitUntil(() => fake.created.length >= 2, 1500);
    await h.waitReadyCount(2, 2000);
    // crash #2 → auto restart #2 (budget now full)
    fake.created[1].emitExit({ code: 1, signal: null });
    await waitUntil(() => fake.created.length >= 3, 1500);
    await h.waitReadyCount(3, 2000);
    // stay ready longer than the stable window → budget reset
    await sleep(160);
    fake.created[2].emitExit({ code: 1, signal: null });
    await waitUntil(() => fake.created.length >= 4, 2000);
    await h.waitReadyCount(4, 2000);
    assert.strictEqual(fake.created.length, 4, 'crash after the stable window is auto-restarted (budget restored)');
    assert.ok(!h.text().includes('budget exhausted'));
  } finally {
    h.dispose();
    await sleep(40);
  }
});

// ------------------------------------------------ activate() with mocked vscode

test('E01b', 'activate() with a mocked vscode module (real client/server): providers/commands/collection; ready; deactivate stops', async () => {
  const mockVscode = createMockVscode({ lsp: { enabled: true, enableDiagnostics: false, diagnosticDebounceMs: 0 }, toolkit: { cliPath: NATIVE } });
  const doc = new MockDocument({ text: FEATURES, version: 1, uri: parseUri(virtualUri('activate.jde')) });
  mockVscode.__mock.addDocument(doc);
  const origLoad = Module._load;
  Module._load = function patched(request, parent, isMain) {
    if (request === 'vscode') return mockVscode;
    return origLoad.apply(this, arguments);
  };
  try {
    const context = { subscriptions: [] };
    assert.doesNotThrow(() => extension.activate(context));
    const channel = mockVscode.__mock.outputChannels[0];
    assert.ok(channel, 'output channel created');
    const ok = await waitUntil(() => channel.lines.some((l) => l.includes('LSP server ready')), 20000, 30);
    assert.ok(ok, 'real server became ready through activate(); output:\n' + channel.lines.slice(-10).join('\n'));
    assert.strictEqual(mockVscode.__mock.providers.completion.length, 1);
    assert.strictEqual(mockVscode.__mock.collections.length, 1);
    assert.strictEqual(mockVscode.__mock.registeredCommands.size, 4);
    await sleep(100);
    const syms = await mockVscode.__mock.invokeProvider('documentSymbol', doc, token());
    assert.ok(Array.isArray(syms) && syms.some((s) => s.name === 'helper'), 'documentSymbol via activated extension (real server)');
    assert.ok(context.subscriptions.length > 0, 'subscriptions registered');
    assert.doesNotThrow(() => extension.deactivate());
    assert.doesNotThrow(() => extension.deactivate(), 'repeated deactivate is safe');
    assert.strictEqual(channel.disposed, true, 'output channel disposed by deactivate');
    let threw = false;
    try { await mockVscode.commands.executeCommand('jadeer.lsp.restart'); } catch (_) { threw = true; }
    assert.strictEqual(threw, false, 'command still callable after deactivate without throwing');
  } finally {
    Module._load = origLoad;
    try { extension.deactivate(); } catch (_) { /* ignore */ }
    await sleep(300);
  }
});

test('B08-activate', 'activate() with enabled=false (mocked vscode): no LSP logs, legacy providers registered, no exception', () => {
  const mockVscode = createMockVscode({ lsp: { enabled: false }, toolkit: { enableDiagnostics: false } });
  const origLoad = Module._load;
  Module._load = function patched(request, parent, isMain) {
    if (request === 'vscode') return mockVscode;
    return origLoad.apply(this, arguments);
  };
  try {
    assert.doesNotThrow(() => extension.activate({ subscriptions: [] }));
    const channel = mockVscode.__mock.outputChannels[0];
    assert.ok(channel);
    assert.ok(!channel.lines.some((l) => l.includes('[lsp]')), 'no [lsp] logs when disabled');
    assert.strictEqual(mockVscode.__mock.providers.completion.length, 1);
    assert.strictEqual(mockVscode.__mock.providers.documentFormatting.length, 1);
    assert.strictEqual(mockVscode.__mock.registeredCommands.size, 4);
    assert.ok(channel.lines.some((l) => l.includes('Jadeer Toolkit activated')));
  } finally {
    try { extension.deactivate(); } catch (_) { /* ignore */ }
    Module._load = origLoad;
  }
});

test('E17', 'status bar: ready shows LSP state/diagnostic count; failed shows LSP unavailable (never "ok")', async () => {
  const fake = createFakeClientFactory({});
  const h = makeHarness({ factory: fake.factory });
  try {
    const doc = vdoc(h.mock, 'func main() -> void:\n    print(1)\n', { name: 'e17.jde' });
    h.mock.__mock.openDocument(doc);
    h.mock.__mock.setActiveEditor({ document: doc });
    await h.waitReadyCount(1, 3000);
    const sb = h.mock.__mock.statusBarItems[0];
    assert.strictEqual(sb.text, 'Jadeer: LSP 就绪');
    fake.created[0].emitDiagnostics({ uri: doc.uri.toString(), version: 1, diagnostics: [
      { range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, severity: 1, code: 'X', source: 'jadeer-cli', message: 'x' }
    ] });
    assert.strictEqual(sb.text, 'Jadeer: 1 问题');
    fake.created[0].emitExit({ code: 1, signal: null });
    assert.ok(!sb.text.includes('ok'), 'no misleading ok after crash');
  } finally {
    h.dispose();
    await sleep(40);
  }
  const h2 = makeHarness({ lsp: { enabled: true, serverPath: path.join('Z:\\', 'nope-t5', 'server.js') } });
  try {
    await h2.waitLog('failed to start', 2000);
    const doc = vdoc(h2.mock, 'func main() -> void:\n    print(1)\n', { name: 'e17b.jde' });
    h2.mock.__mock.setActiveEditor({ document: doc });
    await sleep(20);
    assert.strictEqual(h2.mock.__mock.statusBarItems[0].text, 'Jadeer: LSP 不可用');
    assert.ok(!h2.mock.__mock.statusBarItems[0].text.includes('ok'));
  } finally {
    h2.dispose();
  }
});

module.exports = { group: 'E', title: 'Extension integration / restart / boot', tests };
