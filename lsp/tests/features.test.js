'use strict';

// LSP-P language-feature tests (§10.2), feature-side POS/N checks and feature
// PERF for lsp/features.js, exercised through the real server dispatch
// (createServer + real frame codec, diagnostics disabled unless stated).
//
// Expectations are computed INDEPENDENTLY of the production mapping code, as
// §10.2 requires: the shared analysis core facade (src/vscode/service.js) runs
// on the same text, and its output is mapped to LSP shapes here with the
// frozen §7 tables and a §5.1/§5.2 conversion re-implemented in this file.
// The server response must equal that reference (semantic-consistency proof).

const test = require('node:test');
const assert = require('node:assert/strict');
const { spawn } = require('node:child_process');
const path = require('node:path');

const { startInProcess, delay, encodeFrame } = require('./helpers/harness');
const { strictParseFrames } = require('./helpers/peer');
const { createFakeCli } = require('./helpers/fakeCli');
const { REPO_ROOT, readFixture } = require('./helpers/tmp');
const { createToolkitService } = require('../../src/vscode/service');
const featuresModule = require('../features');

// ---------------------------------------------------------------- fixtures

const OUTLINE = readFixture('features_outline.jde');
const UNICODE = readFixture('features_unicode.jde');

const WIN = process.platform === 'win32';
const DOC_URI = WIN ? 'file:///C:/virtual/features-test.jde' : 'file:///virtual/features-test.jde';

// ------------------------------------------------------- §5.1/§5.2 reference

function refLines(text) {
  const rawLines = text.split('\n');
  const starts = [];
  let off = 0;
  for (const l of rawLines) { starts.push(off); off += l.length + 1; }
  const contents = rawLines.map((l, i) => {
    if (i === rawLines.length - 1) return l;
    return l.length > 0 && l.charCodeAt(l.length - 1) === 13 ? l.slice(0, -1) : l;
  });
  return { starts, contents };
}

/** §5.2 offsetToPosition on arbitrary (already computed) offsets. */
function refPosition(text, offset) {
  const { starts, contents } = refLines(text);
  let o = typeof offset === 'number' && Number.isFinite(offset) ? Math.floor(offset) : 0;
  if (o < 0) o = 0;
  if (o > text.length) o = text.length;
  let line = 0;
  for (let i = 0; i < starts.length; i++) if (starts[i] <= o) line = i;
  return { line, character: Math.min(o - starts[line], contents[line].length) };
}

/** §5.2 positionToOffset (clamped), as the server applies it. */
function refOffsetOf(text, position) {
  const { starts, contents } = refLines(text);
  let line = position && Number.isFinite(position.line) ? Math.floor(position.line) : 0;
  if (line < 0) line = 0;
  if (line >= contents.length) line = contents.length - 1;
  let character = position && Number.isFinite(position.character) ? Math.floor(position.character) : 0;
  if (character < 0) character = 0;
  if (character > contents[line].length) character = contents[line].length;
  return starts[line] + character;
}

function refRange(text, startOffset, endOffset) {
  return { start: refPosition(text, startOffset), end: refPosition(text, endOffset) };
}

function offsetOfN(text, needle, n) {
  let idx = -1;
  for (let k = 0; k <= n; k++) {
    idx = text.indexOf(needle, idx + 1);
    assert.ok(idx >= 0, 'fixture text must contain ' + JSON.stringify(needle) + ' occurrence #' + n);
  }
  return idx;
}

/** Position of the n-th (0-based) occurrence of `needle`. */
function posOfN(text, needle, n) {
  return refPosition(text, offsetOfN(text, needle, n));
}

// ------------------------------------------- frozen §7 tables (contract copy)

const P_KIND = {
  keyword: 14, type: 25, class: 7, trait: 8, interface: 8, enum: 13,
  function: 3, method: 2, field: 5, property: 10, variable: 6, const: 21, annotation: 10
};
const S_KIND = {
  function: 12, class: 5, trait: 11, interface: 11, enum: 10, enumMember: 22,
  method: 6, field: 7, property: 7, const: 14, variable: 13, signal: 24
};

const P_KIND_VALUES = new Set(Object.values(P_KIND));

function kindByTable(table, fallback, key) {
  if (typeof key === 'string' && Object.prototype.hasOwnProperty.call(table, key)) return table[key];
  return fallback;
}

// --------------------------------------------------- independent core + mappers

const CORE_URI = 'test://reference-core';

function coreFor(text) {
  const svc = createToolkitService({ log: () => {} });
  svc.setDocument({ uri: CORE_URI, text, version: 1 });
  return svc;
}

function refCompletionItems(text, position) {
  const svc = coreFor(text);
  const candidates = svc.completions({ uri: CORE_URI, offset: refOffsetOf(text, position) });
  svc.dispose();
  assert.ok(Array.isArray(candidates), 'reference core must return a candidate array');
  return candidates.map((c) => {
    const label = c.label === undefined || c.label === null ? '' : String(c.label);
    const item = { label, kind: kindByTable(P_KIND, 1, c.kind) };
    if (typeof c.detail === 'string' && c.detail !== '') item.detail = c.detail;
    if (typeof c.documentation === 'string' && c.documentation !== '') {
      item.documentation = { kind: 'markdown', value: c.documentation };
    }
    if (typeof c.insertText === 'string') {
      item.insertText = c.insertText;
      item.insertTextFormat = 2;
    }
    const sortGroup = c.sortGroup === undefined || c.sortGroup === null ? '' : String(c.sortGroup);
    item.sortText = sortGroup + '_' + label;
    item.filterText = label;
    return item;
  });
}

function refHover(text, position) {
  const svc = coreFor(text);
  const info = svc.hover({ uri: CORE_URI, offset: refOffsetOf(text, position) });
  svc.dispose();
  if (!info || typeof info.markdown !== 'string' || !info.range) return null;
  return {
    contents: { kind: 'markdown', value: info.markdown },
    range: refRange(text, info.range.start, info.range.end)
  };
}

function refDefinition(text, position, uri) {
  const svc = coreFor(text);
  const target = svc.definition({ uri: CORE_URI, offset: refOffsetOf(text, position) });
  svc.dispose();
  if (!target || !target.symbol || !target.symbol.nameRange) return null;
  return [{
    uri,
    range: refRange(text, target.symbol.nameRange.start, target.symbol.nameRange.end)
  }];
}

function refDocumentSymbols(text) {
  const svc = coreFor(text);
  const tree = svc.documentSymbols({ uri: CORE_URI });
  svc.dispose();
  const { contents } = refLines(text);
  const lineEnd = (i) => (i >= 0 && i < contents.length ? contents[i].length : 0);
  const convert = (node) => ({
    name: String(node.name),
    kind: kindByTable(S_KIND, 13, node.kind),
    range: {
      start: { line: node.range.startLine, character: node.range.startCharacter },
      end: { line: node.range.endLine, character: Math.min(node.range.endCharacter, lineEnd(node.range.endLine)) }
    },
    selectionRange: {
      start: { line: node.selectionRange.startLine, character: node.selectionRange.startCharacter },
      end: { line: node.selectionRange.endLine, character: Math.min(node.selectionRange.endCharacter, lineEnd(node.selectionRange.endLine)) }
    },
    children: (node.children || []).map(convert)
  });
  return tree.map(convert);
}

function refFoldingRanges(text) {
  const svc = coreFor(text);
  const ranges = svc.foldingRanges({ uri: CORE_URI });
  svc.dispose();
  const out = [];
  for (const r of ranges) {
    if (r.endLine <= r.startLine) continue;
    const item = { startLine: r.startLine, endLine: r.endLine };
    if (r.kind === 'comment' || r.kind === 'imports') item.kind = r.kind;
    out.push(item);
  }
  return out;
}

// ------------------------------------------------------------ server helpers

async function initFeatures(api, options) {
  const res = await api.initialize(Object.assign({ enableDiagnostics: false }, options || {}));
  assert.equal(res.error, undefined, 'initialize must succeed');
  assert.ok(Object.prototype.hasOwnProperty.call(res, 'result'));
  return res;
}

async function shutdownExit(api) {
  const r = await api.request('shutdown');
  assert.equal(r.result, null);
  api.notify('exit');
  return api.waitExit(5000);
}

function featureParams(method, uri, position) {
  const params = { textDocument: { uri: uri || DOC_URI } };
  if (method === 'textDocument/completion' || method === 'textDocument/hover' || method === 'textDocument/definition') {
    params.position = position;
  }
  return params;
}

/** Assert an LSP Hover or null. */
function assertHoverShape(hover) {
  if (hover === null) return;
  assert.equal(typeof hover, 'object');
  assert.deepEqual(Object.keys(hover).sort(), ['contents', 'range']);
  assert.deepEqual(hover.contents.kind, 'markdown');
  assert.equal(typeof hover.contents.value, 'string');
  assertRangeShape(hover.range);
}

function assertRangeShape(range) {
  assert.equal(typeof range.start.line, 'number');
  assert.equal(typeof range.start.character, 'number');
  assert.equal(typeof range.end.line, 'number');
  assert.equal(typeof range.end.character, 'number');
  assert.ok(range.start.line <= range.end.line);
}

// ------------------------------------------------- §3.2 direct module contract

test('F-IFACE features module exports the frozen five handlers + lifecycle hooks', () => {
  for (const name of ['completion', 'hover', 'definition', 'documentSymbol', 'foldingRange']) {
    assert.equal(typeof featuresModule[name], 'function', name + ' must be exported');
  }
  assert.equal(typeof featuresModule.onDocumentClosed, 'function');
  assert.equal(typeof featuresModule.dispose, 'function');
});

test('F-IFACE direct handler calls with mock ctx: empty shapes for unknown/oversize docs, LSP shapes otherwise', () => {
  const text = 'func alpha() -> void:\n    return 0\n';
  const doc = { uri: 'mock://a.jde', languageId: 'jadeer', version: 3, text };
  let logCalls = 0;
  const ctx = {
    getDocument: (uri) => (uri === doc.uri ? doc : null),
    getMaxDocumentChars: () => 400000,
    log: () => { logCalls += 1; }
  };
  try {
    const pos = { line: 1, character: 4 }; // inside `return` keyword region → safe positions below
    const items = featuresModule.completion(featureParams('textDocument/completion', doc.uri, { line: 1, character: 0 }), ctx);
    assert.ok(Array.isArray(items) && items.length > 0);
    const hover = featuresModule.hover(featureParams('textDocument/hover', doc.uri, { line: 0, character: 5 }), ctx);
    assert.ok(hover === null || (hover.contents && hover.contents.kind === 'markdown' && hover.range));
    const def = featuresModule.definition(featureParams('textDocument/definition', doc.uri, { line: 0, character: 7 }), ctx);
    assert.ok(def === null || (Array.isArray(def) && def[0].uri === doc.uri));
    const outlineNodes = featuresModule.documentSymbol({ textDocument: { uri: doc.uri } }, ctx);
    assert.ok(Array.isArray(outlineNodes) && outlineNodes.length === 1 && outlineNodes[0].name === 'alpha');
    assert.deepEqual(featuresModule.foldingRange({ textDocument: { uri: doc.uri } }, ctx),
      [{ startLine: 0, endLine: 1 }]);
    // Unknown document → empty shapes (ctx.getDocument returns null).
    assert.deepEqual(featuresModule.completion(featureParams('textDocument/completion', 'mock://none', { line: 0, character: 0 }), ctx), []);
    assert.equal(featuresModule.hover(featureParams('textDocument/hover', 'mock://none', { line: 0, character: 0 }), ctx), null);
    assert.equal(featuresModule.definition(featureParams('textDocument/definition', 'mock://none', { line: 0, character: 0 }), ctx), null);
    assert.deepEqual(featuresModule.documentSymbol({ textDocument: { uri: 'mock://none' } }, ctx), []);
    assert.deepEqual(featuresModule.foldingRange({ textDocument: { uri: 'mock://none' } }, ctx), []);
    // Oversize document (handler-level guard mirrors the server guard).
    const smallCtx = { getDocument: ctx.getDocument, getMaxDocumentChars: () => 4, log: ctx.log };
    assert.deepEqual(featuresModule.completion(featureParams('textDocument/completion', doc.uri, { line: 0, character: 0 }), smallCtx), []);
    assert.equal(featuresModule.hover(featureParams('textDocument/hover', doc.uri, { line: 0, character: 0 }), smallCtx), null);
    // didClose bookkeeping is idempotent and safe; dispose twice is safe.
    featuresModule.onDocumentClosed(doc.uri);
    featuresModule.onDocumentClosed(doc.uri);
    featuresModule.onDocumentClosed('mock://never-synced');
    // After close + dispose the handler still works (service is rebuilt).
    featuresModule.dispose();
    featuresModule.dispose();
    const again = featuresModule.documentSymbol({ textDocument: { uri: doc.uri } }, ctx);
    assert.ok(Array.isArray(again) && again.length === 1 && again[0].name === 'alpha',
      'handlers recover after dispose (service rebuilt + buffer resynced)');
    const foldAgain = featuresModule.foldingRange({ textDocument: { uri: doc.uri } }, ctx);
    assert.deepEqual(foldAgain, [{ startLine: 0, endLine: 1 }]);
  } finally {
    featuresModule.dispose();
  }
});

test('F-IFACE server invokes the optional features.onDocumentClosed on didClose; a throwing hook stays fail-soft', async () => {
  const uri = process.platform === 'win32' ? 'file:///C:/virtual/hook-test.jde' : 'file:///virtual/hook-test.jde';
  const closed = [];
  const fakeFeatures = {
    completion: () => [],
    hover: () => null,
    definition: () => null,
    documentSymbol: () => [],
    foldingRange: () => [],
    onDocumentClosed: (closedUri) => { closed.push(closedUri); }
  };
  const api = startInProcess({ features: fakeFeatures });
  try {
    await initFeatures(api);
    api.open({ uri, languageId: 'jadeer', version: 1, text: 'func a() -> void:\n' });
    api.close(uri);
    await delay(30);
    assert.deepEqual(closed, [uri], 'didClose notified the features hook exactly once');
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }

  const api2 = startInProcess({
    features: Object.assign({}, fakeFeatures, { onDocumentClosed() { throw new Error('boom'); } })
  });
  try {
    await initFeatures(api2);
    api2.open({ uri, languageId: 'jadeer', version: 1, text: 'x' });
    api2.close(uri);
    await delay(30);
    assert.equal(api2.handle.getStore().has(uri), false, 'store close is unaffected by hook failures');
    assert.match(api2.stderr(), /onDocumentClosed failed/, 'hook failure is logged');
    assert.equal(await shutdownExit(api2), 0);
  } finally {
    api2.dispose();
  }
});

// ----------------------------------------------------------------- LSP-P §10.2

test('P01: top-level completion on an empty line returns keywords/types/builtins/std APIs/module locals (≤300), equal to the reference mapping', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const position = { line: 2, character: 0 }; // empty line
    const r = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, position));
    assert.ok(Object.prototype.hasOwnProperty.call(r, 'result'));
    const items = r.result;
    const expected = refCompletionItems(OUTLINE, position);
    assert.deepEqual(items, expected, 'server completion must equal core candidates mapped per §7.2');
    assert.ok(items.length > 0 && items.length <= 300, 'candidate count ' + items.length + ' within the 300 cap');
    const byLabel = new Map(items.map((i) => [i.label, i]));
    for (const label of ['if', 'func', 'while']) {
      assert.equal(byLabel.get(label).kind, 14, 'keyword kind ' + label);
    }
    for (const label of ['int', 'String', 'bool']) {
      assert.ok(byLabel.has(label), 'type candidate ' + label);
      assert.equal(byLabel.get(label).kind, 25, 'type kind ' + label);
    }
    assert.equal(byLabel.get('print').kind, 3, 'builtin function kind');
    assert.ok(byLabel.has('read_text'), 'std API candidate read_text (top context flattens std APIs)');
    for (const local of ['VERSION', 'Greets', 'Sized', 'Color', 'Widget', 'helper', 'main']) {
      const item = byLabel.get(local);
      assert.ok(item, 'module-level local symbol ' + local);
      assert.equal(item.sortText.slice(0, '3_local'.length), '3_local', 'locals keep sortGroup 3_local: ' + local);
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P02: member completion for std. / std.fs. / self. equals the reference mapping', async () => {
  const stdDoc = 'func main() -> void:\n    std.\n';
  const fsDoc = 'func main() -> void:\n    std.fs.\n';
  const selfDoc = 'class C:\n    var hp: int = 0\n    func bump(n: int) -> int:\n        return self.\n';
  const cases = [
    ['std-namespaces', stdDoc, { line: 1, character: 8 }, (items) => {
      assert.ok(items.length > 0);
      assert.ok(items.every((i) => i.kind === 25), 'std sub-namespaces use kind TypeParameter');
      assert.ok(items.some((i) => i.label === 'fs'));
    }],
    ['std.fs-apis', fsDoc, { line: 1, character: 11 }, (items) => {
      assert.ok(items.length > 0);
      assert.ok(items.some((i) => i.label === 'read_text'), 'std.fs API surface');
      assert.ok(items.every((i) => i.kind === 25 || i.kind === 3), 'API kinds are function/type only');
    }],
    ['self-members', selfDoc, { line: 3, character: 20 }, (items) => {
      const labels = items.map((i) => i.label).sort();
      assert.deepEqual(labels, ['bump', 'hp', 'super'], 'self members of C plus super keyword');
    }]
  ];
  for (const [name, text, position, extra] of cases) {
    const api = startInProcess();
    try {
      await initFeatures(api);
      api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text });
      const r = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, position));
      const expected = refCompletionItems(text, position);
      assert.deepEqual(r.result, expected, name + ' must match the reference mapping');
      extra(r.result);
      assert.equal(await shutdownExit(api), 0);
    } finally {
      api.dispose();
    }
  }
});

test('P03: annotation completion after @ keeps the @ in label, strips it in insertText with insertTextFormat 2', async () => {
  const text = '@tool\nfunc add(a: int) -> int:\n    return a\n';
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text });
    const position = { line: 0, character: 1 };
    const r = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, position));
    const expected = refCompletionItems(text, position);
    assert.deepEqual(r.result, expected);
    const tool = r.result.find((i) => i.label === '@tool');
    assert.ok(tool, '@tool candidate present');
    assert.equal(tool.kind, 10, 'annotation → CompletionItemKind.Property (10)');
    assert.equal(tool.insertText, 'tool', 'insertText omits the @');
    assert.equal(tool.insertTextFormat, 2, 'snippet format');
    assert.equal(tool.filterText, '@tool');
    assert.equal(tool.sortText, '0_keyword_@tool');
    assert.equal(typeof tool.documentation.value, 'string');
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P04: import-list completion — `from std.fs import` yields std.fs APIs, `from lib.util import` yields module-level locals', async () => {
  // a) std.fs import list: use the OUTLINE line 0 (cursor at end of line).
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const posA = { line: 0, character: 28 }; // end of `from std.fs import read_file`
    const ra = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, posA));
    assert.deepEqual(ra.result, refCompletionItems(OUTLINE, posA));
    assert.ok(ra.result.some((i) => i.label === 'read_text'), 'import list of std.fs contains read_text');
  } finally {
    api.dispose();
  }

  // b) non-std module: module-level local symbols.
  const impDoc = 'from lib.util import \nfunc local_one() -> void:\n    return 0\nconst LIMIT: int = 4\n';
  const api2 = startInProcess();
  try {
    await initFeatures(api2);
    api2.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: impDoc });
    const posB = { line: 0, character: 21 };
    const rb = await api2.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, posB));
    assert.deepEqual(rb.result, refCompletionItems(impDoc, posB));
    assert.deepEqual(rb.result.map((i) => i.label), ['local_one', 'LIMIT'], 'module-level locals only');
    assert.equal(await shutdownExit(api2), 0);
  } finally {
    api2.dispose();
  }
});

test('P05: no completion inside strings/comments or on whitespace-only documents', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const inString = await api.request('textDocument/completion',
      featureParams('textDocument/completion', DOC_URI, { line: 37, character: 21 })); // inside "x"
    assert.deepEqual(inString.result, []);
    const inComment = await api.request('textDocument/completion',
      featureParams('textDocument/completion', DOC_URI, { line: 3, character: 5 })); // inside ## comment
    assert.deepEqual(inComment.result, []);
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }

  const api2 = startInProcess();
  try {
    await initFeatures(api2);
    api2.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: '   \n\t  \n' });
    for (const position of [{ line: 0, character: 0 }, { line: 0, character: 3 }, { line: 1, character: 2 }]) {
      const r = await api2.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, position));
      assert.deepEqual(r.result, [], 'whitespace-only document has no completion');
    }
    assert.equal(await shutdownExit(api2), 0);
  } finally {
    api2.dispose();
  }
});

test('P06: every CompletionItem follows the §7.2 field table; minimal and full key sets are exact', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const position = { line: 2, character: 0 };
    const r = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, position));
    const items = r.result;
    const FORBIDDEN = ['textEdit', 'additionalTextEdits', 'command', 'data'];
    for (const item of items) {
      assert.equal(typeof item.label, 'string');
      assert.ok(Number.isInteger(item.kind) && item.kind >= 1 && item.kind <= 25, 'kind in LSP range');
      assert.ok(P_KIND_VALUES.has(item.kind) || item.kind === 1, 'kind from the frozen table or 1');
      assert.equal(item.filterText, item.label, 'filterText = label');
      assert.ok(item.sortText.endsWith('_' + item.label), 'sortText = sortGroup + "_" + label');
      for (const key of FORBIDDEN) {
        assert.equal(Object.prototype.hasOwnProperty.call(item, key), false, 'no ' + key + ' on completion items');
      }
      if (Object.prototype.hasOwnProperty.call(item, 'documentation')) {
        assert.deepEqual(Object.keys(item.documentation).sort(), ['kind', 'value']);
        assert.equal(item.documentation.kind, 'markdown');
        assert.equal(typeof item.documentation.value, 'string');
      }
      if (Object.prototype.hasOwnProperty.call(item, 'insertText')) {
        assert.equal(item.insertTextFormat, 2, 'insertText implies snippet format');
      } else {
        assert.equal(Object.prototype.hasOwnProperty.call(item, 'insertTextFormat'), false,
          'insertTextFormat only set together with insertText');
      }
    }
    // Local item without docs/insertText must not carry optional keys.
    const main = items.find((i) => i.label === 'main');
    assert.ok(main, 'local item main present');
    assert.equal(main.kind, 3);
    assert.equal(main.sortText, '3_local_main');
    assert.equal(Object.prototype.hasOwnProperty.call(main, 'insertText'), false);
    assert.equal(Object.prototype.hasOwnProperty.call(main, 'insertTextFormat'), false);
    // Full item: builtin print (8 keys).
    const full = items.find((i) => i.label === 'print');
    assert.ok(full, 'builtin item print present');
    assert.deepEqual(Object.keys(full).sort(),
      ['detail', 'documentation', 'filterText', 'insertText', 'insertTextFormat', 'kind', 'label', 'sortText']);
    assert.equal(full.kind, 3);
    assert.equal(full.insertText, 'print(${1:value})');
    assert.deepEqual(full.documentation, {
      kind: 'markdown',
      value: '内建函数：把参数按单值格式化规则打印到标准输出并换行。'
    });
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P07: hover on local symbol / builtin / annotation / keyword equals the reference mapping', async () => {
  const atDoc = '@tool\nfunc add(a: int) -> int:\n    return a\n';
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const cases = [
      ['local field hp', OUTLINE, { line: 24, character: 13 }],
      ['builtin print', OUTLINE, { line: 32, character: 5 }],
      ['std API read_text', OUTLINE, { line: 37, character: 11 }],
      ['keyword func', OUTLINE, { line: 27, character: 1 }],
      ['annotation @tool', atDoc, { line: 0, character: 1 }]
    ];
    for (const [name, text, position] of cases) {
      if (text !== OUTLINE) {
        api.close(DOC_URI);
        api.open({ uri: DOC_URI, languageId: 'jadeer', version: 2, text });
      }
      const r = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, position));
      const expected = refHover(text, position);
      assert.ok(expected, 'reference core must provide hover for ' + name);
      assert.deepEqual(r.result, expected, name);
      assertHoverShape(r.result);
      assert.ok(r.result.contents.value.indexOf('```jadeer') !== -1, 'markdown keeps the core code fence: ' + name);
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P08: hover is null inside strings/comments/numbers/whitespace/EOF', async () => {
  const numDoc = 'var n: int = 42\nfunc main() -> void:\n    print(n)\n';
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const cases = [
      ['string', OUTLINE, { line: 37, character: 21 }],
      ['comment', OUTLINE, { line: 19, character: 7 }],
      ['EOF', OUTLINE, { line: 999999, character: 999999 }]
    ];
    for (const [name, text, position] of cases) {
      const r = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, position));
      assert.equal(r.result, null, name);
    }
    api.close(DOC_URI);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 2, text: numDoc });
    const onNumber = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 0, character: 13 }));
    assert.equal(onNumber.result, null, 'number literal');
    api.close(DOC_URI);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 3, text: '   \n' });
    const onWhitespace = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 0, character: 1 }));
    assert.equal(onWhitespace.result, null, 'whitespace');
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P09: definition — reference, declaration itself, container member; null for unknown/string/comment/imported names', async () => {
  const ghostDoc = 'func main() -> void:\n    print(ghost)\n';
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });

    // a) reference w.bump → the (single) Location of the declaration name.
    const refPos = { line: 32, character: 13 };
    const rr = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, refPos));
    const expectedRef = refDefinition(OUTLINE, refPos, DOC_URI);
    assert.ok(Array.isArray(expectedRef) && expectedRef.length === 1);
    assert.deepEqual(rr.result, expectedRef);
    assert.deepEqual(Object.keys(rr.result[0]).sort(), ['range', 'uri']);
    assert.equal(rr.result[0].uri, DOC_URI, 'Location.uri is the verbatim triggering uri');
    assert.ok(rr.result[0].range.start.character === 9 && rr.result[0].range.end.character === 13,
      'bump nameRange on its header line (UTF-16 characters)');

    // b) declaration name itself → itself.
    const declPos = { line: 23, character: 9 };
    const rd = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, declPos));
    assert.deepEqual(rd.result, refDefinition(OUTLINE, declPos, DOC_URI));
    assert.equal(rd.result[0].range.start.line, 23, 'definition of a declaration is the declaration');

    // c) innermost-container member: self.hp inside Widget.bump → field hp.
    const memberPos = { line: 24, character: 13 };
    const rm = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, memberPos));
    assert.deepEqual(rm.result, refDefinition(OUTLINE, memberPos, DOC_URI));
    assert.equal(rm.result[0].range.start.line, 20, 'hp field declaration line');

    // d/e/f) null cases: imported names (abs/read_file), string, comment.
    for (const [name, position] of [
      ['imported abs', { line: 28, character: 11 }],
      ['imported read_text', { line: 37, character: 11 }],
      ['inside string', { line: 37, character: 21 }],
      ['inside comment', { line: 19, character: 7 }]
    ]) {
      const rx = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, position));
      assert.equal(rx.result, null, 'definition must be null: ' + name);
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }

  // Unknown identifier → null (single-file boundary; no cross-file resolution).
  const api2 = startInProcess();
  try {
    await initFeatures(api2);
    api2.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: ghostDoc });
    const r = await api2.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, { line: 1, character: 10 }));
    assert.equal(r.result, null, 'unknown identifier ghost');
    assert.equal(await shutdownExit(api2), 0);
  } finally {
    api2.dispose();
  }
});

test('P10: documentSymbol recursive tree equals the reference mapping; kinds/containment/no-detail verified', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const r = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    const expected = refDocumentSymbols(OUTLINE);
    assert.deepEqual(r.result, expected, 'server tree must equal the independently mapped core tree');

    // Structure spot checks (contract §7.5 table).
    assert.deepEqual(r.result.map((n) => n.name), ['VERSION', 'Greets', 'Sized', 'Color', 'Widget', 'helper', 'main']);
    const byName = new Map(r.result.map((n) => [n.name, n]));
    assert.equal(byName.get('VERSION').kind, 14);
    assert.equal(byName.get('Greets').kind, 11);
    assert.equal(byName.get('Greets').children[0].kind, 6);
    assert.equal(byName.get('Sized').kind, 11);
    assert.equal(byName.get('Sized').children[0].kind, 7);
    assert.equal(byName.get('Color').kind, 10);
    assert.deepEqual(byName.get('Color').children.map((c) => [c.name, c.kind]), [['RED', 22], ['GREEN', 22]]);
    assert.equal(byName.get('Widget').kind, 5);
    assert.deepEqual(byName.get('Widget').children.map((c) => [c.name, c.kind]),
      [['hp', 7], ['changed', 24], ['bump', 6]]);
    assert.equal(byName.get('helper').kind, 12);
    assert.equal(byName.get('main').kind, 12);

    // Invariants: selection inside range; no detail/tags/deprecated keys.
    const walk = (node) => {
      assert.deepEqual(Object.keys(node).sort(), ['children', 'kind', 'name', 'range', 'selectionRange']);
      const before = (a, b) => a.line < b.line || (a.line === b.line && a.character <= b.character);
      assert.ok(before(node.range.start, node.selectionRange.start), 'range starts before selection');
      assert.ok(before(node.selectionRange.end, node.range.end), 'selection ends before range');
      for (const child of node.children) walk(child);
    };
    for (const node of r.result) walk(node);
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P11: foldingRange covers indent blocks/comment runs/imports/triple-quote strings and equals the reference mapping', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    const r = await api.request('textDocument/foldingRange', featureParams('textDocument/foldingRange'));
    const expected = refFoldingRanges(OUTLINE);
    assert.deepEqual(r.result, expected);
    assert.ok(r.result.length >= 5, 'several folds found');
    for (const f of r.result) {
      assert.ok(f.startLine < f.endLine, 'startLine < endLine');
      assert.deepEqual(Object.keys(f).filter((k) => k !== 'startLine' && k !== 'endLine' && k !== 'kind'), []);
      if (Object.prototype.hasOwnProperty.call(f, 'kind')) {
        assert.ok(f.kind === 'comment' || f.kind === 'imports', 'kind is comment/imports only');
      }
    }
    assert.deepEqual(
      r.result.filter((f) => Object.prototype.hasOwnProperty.call(f, 'kind')),
      [{ startLine: 0, endLine: 1, kind: 'imports' }, { startLine: 3, endLine: 4, kind: 'comment' }],
      'exactly the import group and the comment block carry a kind'
    );
    assert.ok(r.result.some((f) => f.startLine === 33 && f.endLine === 36 && !Object.prototype.hasOwnProperty.call(f, 'kind')),
      'triple-quote string fold has no kind');
    assert.ok(r.result.some((f) => f.startLine === 18 && f.endLine === 25), 'class Widget block folds');
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P12: didChange is reflected immediately; didClose/unopened documents yield empty shapes', async () => {
  const textA = 'func alpha() -> void:\n    return 0\n';
  const textB = 'func beta() -> void:\n    return 1\n';
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: textA });
    let r = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 2, character: 0 }));
    assert.ok(r.result.some((i) => i.label === 'alpha'), 'buffer A local visible');
    assert.ok(!r.result.some((i) => i.label === 'beta'));

    api.change(DOC_URI, 2, textB);
    r = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 2, character: 0 }));
    assert.ok(r.result.some((i) => i.label === 'beta'), 'buffer B local visible right after didChange');
    assert.ok(!r.result.some((i) => i.label === 'alpha'));

    // hover + definition reflect buffer B.
    const rh = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 0, character: 5 }));
    assert.deepEqual(rh.result, refHover(textB, { line: 0, character: 5 }));
    const rd = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, { line: 0, character: 5 }));
    assert.deepEqual(rd.result, refDefinition(textB, { line: 0, character: 5 }, DOC_URI));

    // didClose → all five requests empty.
    api.close(DOC_URI);
    const empties = [
      ['textDocument/completion', []],
      ['textDocument/hover', null],
      ['textDocument/definition', null],
      ['textDocument/documentSymbol', []],
      ['textDocument/foldingRange', []]
    ];
    for (const [method, expected] of empties) {
      const rx = await api.request(method, featureParams(method, DOC_URI, { line: 0, character: 0 }));
      assert.deepEqual(rx.result, expected, method + ' after didClose');
    }
    // Unopened uri → empty shapes (fresh server instance to prove it).
    const api2 = startInProcess();
    try {
      await initFeatures(api2);
      for (const [method, expected] of empties) {
        const ry = await api2.request(method, featureParams(method, 'file:///never-opened-p12.jde', { line: 0, character: 0 }));
        assert.deepEqual(ry.result, expected, method + ' for unopened uri');
      }
      assert.equal(await shutdownExit(api2), 0);
    } finally {
      api2.dispose();
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P13: non-jadeer languageId is ignored entirely (no store entry, five requests empty)', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'python', version: 1, text: 'print(1)\n' });
    assert.equal(api.handle.getStore().has(DOC_URI), false, 'python document is not stored');
    const empties = [
      ['textDocument/completion', []],
      ['textDocument/hover', null],
      ['textDocument/definition', null],
      ['textDocument/documentSymbol', []],
      ['textDocument/foldingRange', []]
    ];
    for (const [method, expected] of empties) {
      const r = await api.request(method, featureParams(method, DOC_URI, { line: 0, character: 0 }));
      assert.deepEqual(r.result, expected, method);
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P14: maxDocumentChars=64 with a longer document → five requests empty', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api, { maxDocumentChars: 64 });
    const longText = 'func main() -> void:\n    print("' + 'x'.repeat(60) + '")\n';
    assert.ok(longText.length > 64);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: longText });
    const empties = [
      ['textDocument/completion', []],
      ['textDocument/hover', null],
      ['textDocument/definition', null],
      ['textDocument/documentSymbol', []],
      ['textDocument/foldingRange', []]
    ];
    for (const [method, expected] of empties) {
      const r = await api.request(method, featureParams(method, DOC_URI, { line: 0, character: 0 }));
      assert.deepEqual(r.result, expected, method + ' for oversize document');
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P15: out-of-range/line-end/CRLF-line-end positions are clamped and answered without crashing', async () => {
  const crlfText = ['func outer() -> void:', '    var inner: int = 0', '    print(inner)', ''].join('\r\n');
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE });
    // Extreme positions → clamped to EOF; shapes stay valid.
    const rc = await api.request('textDocument/completion',
      featureParams('textDocument/completion', DOC_URI, { line: 999999, character: 999999 }));
    assert.ok(Array.isArray(rc.result), 'completion at clamped EOF is an array');
    const rh = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 999999, character: 999999 }));
    assert.equal(rh.result, null, 'hover at EOF');
    const rd = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, { line: 999999, character: 999999 }));
    assert.equal(rd.result, null, 'definition at EOF');
    // End of line 32 content (character == content length, no crash).
    const lineEnd = { line: 32, character: 20 };
    const rc2 = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, lineEnd));
    assert.ok(Array.isArray(rc2.result));
    const rh2 = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, lineEnd));
    assertHoverShape(rh2.result);
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }

  // CRLF line-end requests.
  const api2 = startInProcess();
  try {
    await initFeatures(api2);
    api2.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: crlfText });
    const crlfLineEnd = { line: 1, character: 22 }; // end of `    var inner: int = 0` (22 chars), before \r
    const rc = await api2.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, crlfLineEnd));
    assert.deepEqual(rc.result, refCompletionItems(crlfText, crlfLineEnd), 'clamped CRLF line-end completion');
    const rh = await api2.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, crlfLineEnd));
    assert.deepEqual(rh.result, refHover(crlfText, crlfLineEnd), 'CRLF line-end hover (null or valid)');
    assertHoverShape(rh.result);
    assert.equal(await shutdownExit(api2), 0);
  } finally {
    api2.dispose();
  }
});

test('P16/POS13: emoji lines — hover/definition/documentSymbol ranges are UTF-16 (emoji adds 2 per pair)', async () => {
  const emojiDoc = [
    'func helper() -> void:',
    '    var note: String = "😀😀"',
    '    return 0',
    'func main() -> void:',
    '    print("😀", helper)',
    ''
  ].join('\n');
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: emojiDoc });

    // hover on `helper` after the emoji string: request position derived from
    // the §5.2 reference, and the character must be the concrete UTF-16 17.
    const hoverPos = refPosition(emojiDoc, offsetOfN(emojiDoc, 'helper', 1));
    assert.equal(hoverPos.line, 4);
    assert.equal(hoverPos.character, 16, 'UTF-16 character (15 scalars precede the token; two UTF-16 units per emoji make 16)');
    const rh = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, hoverPos));
    const expectedH = refHover(emojiDoc, hoverPos);
    assert.ok(expectedH, 'core must hover the local helper');
    assert.deepEqual(rh.result, expectedH);
    assert.equal(rh.result.range.start.character, 16);
    assert.equal(rh.result.range.end.character, 22);

    // definition from that same emoji line → declaration nameRange on line 0.
    const rd = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, hoverPos));
    const expectedD = refDefinition(emojiDoc, hoverPos, DOC_URI);
    assert.deepEqual(rd.result, expectedD);
    assert.deepEqual(rd.result[0].range, { start: { line: 0, character: 5 }, end: { line: 0, character: 11 } });

    // documentSymbol: main's block ends on the emoji line → endCharacter is UTF-16.
    const rs = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    assert.deepEqual(rs.result, refDocumentSymbols(emojiDoc));
    const main = rs.result.find((n) => n.name === 'main');
    assert.equal(main.range.end.line, 4);
    assert.equal(main.range.end.character, 23, 'UTF-16 length of `    print("😀", helper)` (21 scalars, emoji +2 → 23; naive column-1 would say 20)');
    assert.deepEqual(main.selectionRange, { start: { line: 3, character: 5 }, end: { line: 3, character: 9 } });
    const helper = rs.result.find((n) => n.name === 'helper');
    assert.equal(helper.range.end.line, 2);
    assert.equal(helper.range.end.character, 12);

    // completion after an emoji on a code line stays context-correct.
    const posAfterEmojiLine = { line: 5, character: 0 };
    const rc = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, posAfterEmojiLine));
    assert.deepEqual(rc.result, refCompletionItems(emojiDoc, posAfterEmojiLine));
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P17: feature requests never spawn the native CLI and never read the disk (buffer-only)', async () => {
  const fake = createFakeCli(() => ({ stdout: '', exitCode: 0 }));
  const api = startInProcess({ spawnImpl: fake.spawnImpl });
  try {
    await initFeatures(api, { enableDiagnostics: true, diagnosticDebounceMs: 5 });
    // A path that does not exist on disk: features must still serve the buffer.
    const missingUri = WIN ? 'file:///C:/virtual/definitely-missing-p17.jde' : 'file:///virtual/definitely-missing-p17.jde';
    api.open({ uri: missingUri, languageId: 'jadeer', version: 1, text: OUTLINE });
    // Diagnostics do spawn on didOpen (fake CLI, clean); wait for the publish.
    await api.waitFor(
      (m) => m.method === 'textDocument/publishDiagnostics' && m.params && m.params.uri === missingUri,
      { timeoutMs: 8000, label: 'diagnostics publish for missing path' }
    );
    const spawnsAfterOpen = fake.calls.length;
    assert.ok(spawnsAfterOpen >= 1, 'diagnostics spawned (control observation)');

    const position = { line: 2, character: 0 };
    const rc = await api.request('textDocument/completion', featureParams('textDocument/completion', missingUri, position));
    assert.ok(Array.isArray(rc.result) && rc.result.length > 0, 'completion served from the in-memory buffer');
    const rh = await api.request('textDocument/hover', featureParams('textDocument/hover', missingUri, { line: 23, character: 9 }));
    assert.deepEqual(rh.result, refHover(OUTLINE, { line: 23, character: 9 }));
    const rd = await api.request('textDocument/definition', featureParams('textDocument/definition', missingUri, { line: 32, character: 13 }));
    assert.deepEqual(rd.result, refDefinition(OUTLINE, { line: 32, character: 13 }, missingUri));
    const rs = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol', missingUri));
    assert.deepEqual(rs.result, refDocumentSymbols(OUTLINE));
    const rf = await api.request('textDocument/foldingRange', featureParams('textDocument/foldingRange', missingUri));
    assert.deepEqual(rf.result, refFoldingRanges(OUTLINE));

    assert.equal(fake.calls.length, spawnsAfterOpen, 'feature requests must not spawn the CLI');
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P18: empty result shapes for a fresh server (unopened uri) are exactly [] / null', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    const empties = [
      ['textDocument/completion', []],
      ['textDocument/hover', null],
      ['textDocument/definition', null],
      ['textDocument/documentSymbol', []],
      ['textDocument/foldingRange', []]
    ];
    for (const [method, expected] of empties) {
      const r = await api.request(method, featureParams(method, 'file:///never.jde', { line: 0, character: 0 }));
      assert.ok(Object.prototype.hasOwnProperty.call(r, 'result'));
      assert.deepEqual(r.result, expected, method);
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P19: interleaved requests + didChange with out-of-order ids — responses match the buffer at processing time', async () => {
  const textA = 'func alpha() -> void:\n    return 0\n';
  const textB = 'func beta() -> void:\n    return 1\n';
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: textA });
    // One stdin batch: completion(id 10) + didChange(v2) + completion(id 3).
    api.sendRaw(Buffer.concat([
      encodeFrame({ jsonrpc: '2.0', id: 10, method: 'textDocument/completion', params: featureParams('textDocument/completion', DOC_URI, { line: 2, character: 0 }) }),
      encodeFrame({ jsonrpc: '2.0', method: 'textDocument/didChange', params: { textDocument: { uri: DOC_URI, version: 2 }, contentChanges: [{ text: textB }] } }),
      encodeFrame({ jsonrpc: '2.0', id: 3, method: 'textDocument/completion', params: featureParams('textDocument/completion', DOC_URI, { line: 2, character: 0 }) })
    ]));
    const first = await api.waitFor((m) => m.id === 10 && (Object.prototype.hasOwnProperty.call(m, 'result') || Object.prototype.hasOwnProperty.call(m, 'error')), { label: 'response id 10' });
    const second = await api.waitFor((m) => m.id === 3 && (Object.prototype.hasOwnProperty.call(m, 'result') || Object.prototype.hasOwnProperty.call(m, 'error')), { label: 'response id 3' });
    assert.ok(Object.prototype.hasOwnProperty.call(first, 'result') && Array.isArray(first.result));
    assert.ok(Object.prototype.hasOwnProperty.call(second, 'result') && Array.isArray(second.result));
    // Both were processed after the didChange was applied → both see buffer B.
    for (const [name, response] of [['id 10', first], ['id 3', second]]) {
      const labels = response.result.map((i) => i.label);
      assert.ok(labels.includes('beta'), name + ' reflects the new buffer');
      assert.ok(!labels.includes('alpha'), name + ' no longer offers the old local');
    }
    // The expected full mapping equals buffer B at the same position.
    assert.deepEqual(second.result, refCompletionItems(textB, { line: 2, character: 0 }));
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P20: large documents — symbol/fold caps honored, completion keeps ≤300 with locals-first truncation', async () => {
  // a) 1500 functions: counts equal the core; each response within PF-B hard budget.
  const lines = [];
  for (let i = 0; i < 1500; i++) lines.push('func f' + i + '(a: int) -> int:', '    return a + ' + i, '');
  const medium = lines.join('\n');
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: medium });
    const t0 = Date.now();
    const rs = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    const dsMs = Date.now() - t0;
    assert.ok(rs.result.length === 1500, 'all 1500 top-level functions indexed (got ' + rs.result.length + ')');
    const t1 = Date.now();
    const rf = await api.request('textDocument/foldingRange', featureParams('textDocument/foldingRange'));
    const frMs = Date.now() - t1;
    assert.ok(rf.result.length === 1500, 'one indent fold per function (got ' + rf.result.length + ')');
    const t2 = Date.now();
    const rc = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 0, character: 0 }));
    const compMs = Date.now() - t2;
    assert.equal(rc.result.length, 300, 'completion capped at 300');
    assert.ok(rc.result.every((i) => /^f\d+$/.test(i.label)), 'locals-only truncation (locals first)');
    assert.ok(dsMs < 1000, 'PF-B documentSymbol ' + dsMs + 'ms < 1000ms hard budget');
    assert.ok(frMs < 1000, 'PF-B foldingRange ' + frMs + 'ms < 1000ms hard budget');
    assert.ok(compMs < 1000, 'PF-B completion ' + compMs + 'ms < 1000ms hard budget');

    // b) >300 locals: the truncation keeps the first 300 locals.
    const varLines = [];
    for (let i = 0; i < 400; i++) varLines.push('var v' + i + ': int = ' + i);
    const manyLocals = varLines.join('\n') + '\n';
    api.change(DOC_URI, 2, manyLocals);
    const r2 = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 0, character: 0 }));
    assert.equal(r2.result.length, 300);
    assert.ok(r2.result.every((i) => /^v\d+$/.test(i.label)), '400 locals truncate to the first 300');
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('P21: CJK identifiers complete/hover/define with UTF-16 ranges (BMP, 1 unit per char)', async () => {
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: UNICODE });
    // completion at end of line 7 offers the CJK locals.
    const pos = { line: 7, character: 13 };
    const rc = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, pos));
    assert.deepEqual(rc.result, refCompletionItems(UNICODE, pos));
    const labels = rc.result.map((i) => i.label);
    assert.ok(labels.includes('名字') && labels.includes('main'), 'CJK local 名字 present (计数 is function-local and correctly absent)');

    // hover on 名字 (usage line 6) → local markdown incl. the emoji doc comment.
    const hoverPos = { line: 6, character: 18 }; // 名 at UTF-16 18 (after the emoji pair)
    const rh = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, hoverPos));
    const expectedH = refHover(UNICODE, hoverPos);
    assert.ok(expectedH, 'core must hover the CJK identifier');
    assert.deepEqual(rh.result, expectedH);
    assert.ok(rh.result.contents.value.includes('名字'));
    assert.deepEqual(rh.result.range, { start: { line: 6, character: 18 }, end: { line: 6, character: 20 } });

    // definition of 名字 → declaration nameRange (line 1, chars 5..7).
    const rd = await api.request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, hoverPos));
    assert.deepEqual(rd.result, refDefinition(UNICODE, hoverPos, DOC_URI));
    assert.deepEqual(rd.result[0].range, { start: { line: 1, character: 5 }, end: { line: 1, character: 7 } });
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

// --------------------------------------------------- POS feature side (§10.5)

test('POS13: feature ranges on emoji lines match the independent §5.2 conversion (covered with P16 above)', () => {
  // Covered by P16/POS13 test; this placeholder documents the matrix mapping.
  assert.ok(true);
});

test('POS14: documentSymbol ranges/selectionRanges on a CRLF document (no \\r in characters, containment holds)', async () => {
  const crlfText = ['func outer() -> void:', '    var inner: int = 0', '    print(inner)'].join('\r\n');
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: crlfText });
    const r = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    assert.deepEqual(r.result, refDocumentSymbols(crlfText), 'CRLF tree equals the reference mapping');
    const outer = r.result[0];
    assert.equal(outer.name, 'outer');
    assert.equal(outer.range.end.line, 2);
    assert.equal(outer.range.end.character, 16, 'endCharacter excludes the \\r (16 = `    print(inner)`)');
    assert.deepEqual(outer.selectionRange, { start: { line: 0, character: 5 }, end: { line: 0, character: 10 } });

    // hover of the declared function on a CRLF document → UTF-16 range.
    const rh = await api.request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 0, character: 9 }));
    assert.deepEqual(rh.result, refHover(crlfText, { line: 0, character: 9 }));
    assert.deepEqual(rh.result.range, { start: { line: 0, character: 5 }, end: { line: 0, character: 10 } });
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

// --------------------------------------------------------- N (feature side)

test('N02-feature: an incremental-looking didChange is ignored — feature requests keep serving the old buffer', async () => {
  const textA = 'func alpha() -> void:\n    return 0\n';
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: textA });
    api.notify('textDocument/didChange', {
      textDocument: { uri: DOC_URI, version: 2 },
      contentChanges: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, text: 'func beta() -> void:\n' }]
    });
    await delay(30);
    const r = await api.request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 2, character: 0 }));
    const labels = r.result.map((i) => i.label);
    assert.ok(labels.includes('alpha'), 'old buffer still served');
    assert.ok(!labels.includes('beta'), 'ignored change must not leak into analysis');
    assert.equal(api.handle.getStore().get(DOC_URI).text, textA);
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

// ------------------------------------------------------------- PERF (feature)

function makeBigDoc(targetChars) {
  const lines = [];
  let size = 0;
  for (let i = 0; ; i++) {
    const l1 = 'func g' + i + '(a: int, b: int) -> int:';
    const l2 = '    return a + b + ' + i;
    const next = size === 0
      ? l1.length + 1 + l2.length + 1
      : size + 1 + l1.length + 1 + l2.length + 1;
    if (next > targetChars - 4096) break;
    lines.push(l1, l2, '');
    size = next;
  }
  let text = lines.join('\n');
  if (text.length > targetChars) text = text.slice(0, targetChars);
  else if (text.length < targetChars) text += '## ' + 'x'.repeat(targetChars - text.length - 3);
  return text;
}

test('PERF PF-B: 100k document — each of the five feature requests answers within the 1000 ms hard budget', async () => {
  const big = makeBigDoc(100000);
  assert.ok(big.length >= 100000 && big.length < 110000, 'doc size ' + big.length);
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: big });
    const requests = [
      ['completion', 'textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 0, character: 0 })],
      ['hover', 'textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 1, character: 11 })],
      ['definition', 'textDocument/definition', featureParams('textDocument/definition', DOC_URI, { line: 1, character: 11 })],
      ['documentSymbol', 'textDocument/documentSymbol', featureParams('textDocument/documentSymbol')],
      ['foldingRange', 'textDocument/foldingRange', featureParams('textDocument/foldingRange')]
    ];
    for (const [name, method, params] of requests) {
      const t0 = Date.now();
      const r = await api.request(method, params);
      const ms = Date.now() - t0;
      assert.ok(ms < 1000, 'PF-B ' + name + ' took ' + ms + ' ms (hard budget 1000 ms)');
      if (name === 'documentSymbol') assert.ok(r.result.length > 1000, 'symbols present: ' + r.result.length);
      if (name === 'foldingRange') assert.ok(r.result.length > 1000, 'folds present: ' + r.result.length);
      if (name === 'completion') assert.equal(r.result.length, 300);
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('PERF PF-C: ~400k document — each feature request answers within the 4000 ms hard budget; caps enforced', async () => {
  const big = makeBigDoc(400000);
  assert.equal(big.length, 400000, 'exactly 400k code units (at the default maxDocumentChars boundary, still analyzable)');
  const api = startInProcess();
  try {
    await initFeatures(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: big });
    const requests = [
      ['completion', 'textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 0, character: 0 })],
      ['hover', 'textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 1, character: 14 })],
      ['definition', 'textDocument/definition', featureParams('textDocument/definition', DOC_URI, { line: 1, character: 14 })],
      ['documentSymbol', 'textDocument/documentSymbol', featureParams('textDocument/documentSymbol')],
      ['foldingRange', 'textDocument/foldingRange', featureParams('textDocument/foldingRange')]
    ];
    for (const [name, method, params] of requests) {
      const t0 = Date.now();
      const r = await api.request(method, params);
      const ms = Date.now() - t0;
      assert.ok(ms < 4000, 'PF-C ' + name + ' took ' + ms + ' ms (hard budget 4000 ms)');
      if (name === 'documentSymbol') assert.ok(r.result.length <= 5000, 'symbol cap 5000 (got ' + r.result.length + ')');
      if (name === 'foldingRange') assert.ok(r.result.length <= 5000, 'fold cap 5000 (got ' + r.result.length + ')');
      if (name === 'completion') assert.equal(r.result.length, 300, 'completion cap 300 (locals only)');
    }
    assert.equal(await shutdownExit(api), 0);
  } finally {
    api.dispose();
  }
});

// ----------------------------------------------------- real stdio round trip

test('stdio: real `node lsp/server.js --stdio` process serves the five features over Content-Length frames', async () => {
  const { createFrameDecoder } = require('../jsonrpc');
  const child = spawn(process.execPath, [path.join(REPO_ROOT, 'lsp', 'server.js'), '--stdio'], {
    stdio: ['pipe', 'pipe', 'pipe'],
    cwd: REPO_ROOT,
    windowsHide: true
  });
  const rawChunks = [];
  const responses = new Map();
  let stderr = '';
  child.stdin.on('error', () => { /* EPIPE after exit is harmless */ });
  child.on('error', () => { /* spawn/pipe errors surface via the timeouts below */ });
  const decoder = createFrameDecoder({
    onFrame: (body) => {
      const msg = JSON.parse(body.toString('utf8'));
      if (Object.prototype.hasOwnProperty.call(msg, 'id') && (Object.prototype.hasOwnProperty.call(msg, 'result') || Object.prototype.hasOwnProperty.call(msg, 'error'))) {
        responses.set(msg.id, msg);
      }
    }
  });
  child.stdout.on('data', (d) => { rawChunks.push(Buffer.from(d)); decoder.feed(d); });
  child.stderr.on('data', (d) => { stderr += d.toString('utf8'); });

  const waitForResponse = (id, label) => new Promise((resolve, reject) => {
    const started = Date.now();
    const timer = setInterval(() => {
      if (responses.has(id)) { clearInterval(timer); resolve(responses.get(id)); return; }
      if (Date.now() - started > 10000) {
        clearInterval(timer);
        reject(new Error('timeout waiting for ' + label + '; stderr: ' + stderr));
      }
    }, 10);
  });

  const write = (msg) => child.stdin.write(encodeFrame(msg));
  let nextId = 1;
  const request = (method, params) => {
    const id = nextId++;
    write({ jsonrpc: '2.0', id, method, params });
    return waitForResponse(id, method + ' id=' + id);
  };

  try {
    const init = await request('initialize', {
      processId: null,
      capabilities: { general: { positionEncodings: ['utf-16'] } },
      initializationOptions: { enableDiagnostics: false }
    });
    assert.ok(Object.prototype.hasOwnProperty.call(init, 'result'));
    write({ jsonrpc: '2.0', method: 'initialized', params: {} });
    write({ jsonrpc: '2.0', method: 'textDocument/didOpen', params: { textDocument: { uri: DOC_URI, languageId: 'jadeer', version: 1, text: OUTLINE } } });

    const comp = await request('textDocument/completion', featureParams('textDocument/completion', DOC_URI, { line: 2, character: 0 }));
    assert.deepEqual(comp.result, refCompletionItems(OUTLINE, { line: 2, character: 0 }), 'stdio completion equals reference');
    assert.ok(comp.result.some((i) => i.label === 'helper'), 'module-level local helper offered');

    const hover = await request('textDocument/hover', featureParams('textDocument/hover', DOC_URI, { line: 32, character: 13 }));
    assert.deepEqual(hover.result, refHover(OUTLINE, { line: 32, character: 13 }));
    assert.equal(hover.result.contents.kind, 'markdown');

    const def = await request('textDocument/definition', featureParams('textDocument/definition', DOC_URI, { line: 32, character: 13 }));
    assert.deepEqual(def.result, refDefinition(OUTLINE, { line: 32, character: 13 }, DOC_URI));
    assert.equal(def.result[0].uri, DOC_URI);

    const syms = await request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol', DOC_URI));
    assert.deepEqual(syms.result, refDocumentSymbols(OUTLINE));
    assert.ok(syms.result.some((n) => n.name === 'Widget' && n.children.length === 3));

    const folds = await request('textDocument/foldingRange', featureParams('textDocument/foldingRange', DOC_URI));
    assert.deepEqual(folds.result, refFoldingRanges(OUTLINE));
    assert.ok(folds.result.some((f) => f.kind === 'imports'));

    const shutdown = await request('shutdown', undefined);
    assert.equal(shutdown.result, null);
    write({ jsonrpc: '2.0', method: 'exit' });
    const exitCode = await new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('server did not exit after shutdown+exit')), 5000);
      child.on('close', (code) => { clearTimeout(timer); resolve(code); });
    });
    assert.equal(exitCode, 0);

    // stdout purity: every byte belongs to a strict Content-Length frame.
    const frames = strictParseFrames(Buffer.concat(rawChunks));
    assert.equal(frames.length, responses.size, 'each response is exactly one frame');
    assert.equal(rawChunks.toString('latin1').includes('[jadeer-lsp]'), false, 'no log lines on stdout');
  } finally {
    try { child.kill(); } catch (_) { /* already closed */ }
  }
});
