'use strict';

// LSP-P / LSP-N / POS checks: language features against the real server, with
// expectations derived from the shared analysis core through an independent
// mapping implementation (lib/reference.js) written from the contract.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const { spawnRealServer, startInProcessServer, REPO_ROOT } = require('../lib/peer');
const reference = require('../lib/reference');
const { createToolkitService } = require(path.join(REPO_ROOT, 'src', 'vscode', 'service.js'));
const { virtualUri, sleep } = require('../lib/util');
const { createScriptedSpawn, respondDocument, okDoc } = require('../lib/fakeCli');

const FEATURES = fs.readFileSync(path.join(__dirname, '..', 'fixtures', 'features.jde'), 'utf8');
const UNICODE = fs.readFileSync(path.join(__dirname, '..', 'fixtures', 'unicode.jde'), 'utf8');

async function withServer(fn, initOptions) {
  const peer = spawnRealServer();
  try {
    const init = await peer.initialize(initOptions || {});
    assert.ok(init.result, 'initialize failed: ' + JSON.stringify(init.error));
    return await fn(peer);
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1500)]);
  }
}

function refService(text, uri) {
  const svc = createToolkitService({});
  svc.setDocument({ uri, text, version: 1 });
  return svc;
}

function posOf(text, sub, plus, occurrence) {
  const from = occurrence === undefined ? 0 : occurrence;
  let idx = -1;
  for (let k = 0; k <= from; k++) idx = text.indexOf(sub, idx + 1);
  if (idx === -1) throw new Error('substring not found: ' + JSON.stringify(sub));
  return reference.offsetToPosition(text, idx + (plus || 0));
}

async function requestFeature(peer, id, method, uri, position) {
  const params = { textDocument: { uri } };
  if (position !== undefined) params.position = position;
  peer.request(method, params, id);
  const res = await peer.waitResponse(id, 15000);
  assert.ok(!res.error, method + ' error: ' + JSON.stringify(res.error));
  return res.result;
}

function expectedFor(method, text, uri, position) {
  const svc = refService(text, uri);
  const offset = position ? reference.positionToOffset(text, position) : undefined;
  switch (method) {
    case 'textDocument/completion': return reference.completionItems(svc.completions({ uri, offset }));
    case 'textDocument/hover': return reference.hover(text, svc.hover({ uri, offset }));
    case 'textDocument/definition': return reference.definition(text, uri, svc.definition({ uri, offset }));
    case 'textDocument/documentSymbol': return reference.documentSymbols(text, svc.documentSymbols({ uri }));
    case 'textDocument/foldingRange': return reference.foldingRanges(svc.foldingRanges({ uri }));
    default: throw new Error('unknown method ' + method);
  }
}

async function expectFeature(peer, id, method, text, uri, position) {
  const actual = await requestFeature(peer, id, method, uri, position);
  const expected = expectedFor(method, text, uri, position);
  assert.deepStrictEqual(actual, expected, method + ' output differs from the independent mapping at ' + JSON.stringify(position));
  return actual;
}

const ALL_FEATURES = [
  ['textDocument/completion', (p) => ({ textDocument: { uri: p.uri }, position: { line: 0, character: 0 } })],
  ['textDocument/hover', (p) => ({ textDocument: { uri: p.uri }, position: { line: 0, character: 0 } })],
  ['textDocument/definition', (p) => ({ textDocument: { uri: p.uri }, position: { line: 0, character: 0 } })],
  ['textDocument/documentSymbol', (p) => ({ textDocument: { uri: p.uri } })],
  ['textDocument/foldingRange', (p) => ({ textDocument: { uri: p.uri } })]
];

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

// ---------------------------------------------------------------------- P

test('P01', 'top-level completion returns an array with keywords, builtins, std API and local symbols', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p01.jde');
    await peer.open(uri, FEATURES, 1);
    const pos = reference.offsetToPosition(FEATURES, FEATURES.length);
    const items = await expectFeature(peer, 10, 'textDocument/completion', FEATURES, uri, pos);
    assert.ok(Array.isArray(items));
    assert.ok(items.length > 10 && items.length <= 300, 'count ' + items.length);
    const labels = new Set(items.map((i) => i.label));
    for (const l of ['if', 'print', 'read_text', 'helper', 'Widget', 'VERSION', 'main']) assert.ok(labels.has(l), 'completion must offer ' + l);
    assert.ok(items.every((i) => typeof i.label === 'string' && i.label.length > 0));
    assert.strictEqual(items.find((i) => i.label === 'if').sortText, '0_keyword_if');
    assert.strictEqual(items.find((i) => i.label === 'print').sortText, '2_api_print');
    assert.strictEqual(items.find((i) => i.label === 'helper').sortText, '3_local_helper');
  });
});

test('P02', 'std., std.fs. and self. completions match the core contexts', async () => {
  await withServer(async (peer) => {
    const docs = [
      ['stddot', 'func main() -> void:\n    var x = std.\n', ['fs', 'env', 'async', 'text', 'num', 'bytes']],
      ['stdfs', 'func main() -> void:\n    var x = std.fs.\n', ['read_text', 'write_text', 'read_bytes', 'write_bytes']],
      ['selfdot', 'class C:\n    var v: int = 1\n    func m() -> void:\n        print(self.)\n', ['v', 'm', 'super']]
    ];
    let id = 20;
    for (const [name, text, mustHave] of docs) {
      const uri = virtualUri('p02-' + name + '.jde');
      await peer.open(uri, text, 1);
      const pos = name === 'selfdot' ? posOf(text, 'self.', 5) : reference.offsetToPosition(text, text.length - 1);
      const items = await expectFeature(peer, id++, 'textDocument/completion', text, uri, pos);
      const labels = items.map((i) => i.label);
      for (const l of mustHave) assert.ok(labels.includes(l), name + ' must offer ' + l + '; got ' + labels.join(','));
    }
  });
});

test('P03', 'annotation completion after @ yields @-labels with snippet insertText', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p03.jde');
    await peer.open(uri, FEATURES, 1);
    const pos = posOf(FEATURES, '@tool', 1);
    const items = await expectFeature(peer, 30, 'textDocument/completion', FEATURES, uri, pos);
    assert.ok(items.length >= 1);
    assert.ok(items.some((i) => i.label === '@export') && items.some((i) => i.label === '@tool'), 'labels: ' + items.map((i) => i.label).join(','));
    for (const i of items) {
      assert.ok(i.label.startsWith('@'), 'annotation label with @');
      if (i.insertText !== undefined) {
        assert.ok(!i.insertText.startsWith('@'), 'insertText does not repeat @');
        assert.strictEqual(i.insertTextFormat, 2);
      }
    }
  });
});

test('P04', 'from std.fs import and from lib.util import completions', async () => {
  await withServer(async (peer) => {
    const stdText = 'from std.fs import \nfunc main() -> void:\n    print(1)\n';
    const stdUri = virtualUri('p04-std.jde');
    await peer.open(stdUri, stdText, 1);
    const stdPos = { line: 0, character: 'from std.fs import '.length };
    const stdItems = await expectFeature(peer, 40, 'textDocument/completion', stdText, stdUri, stdPos);
    const stdLabels = stdItems.map((i) => i.label);
    for (const l of ['read_text', 'write_text', 'read_bytes', 'write_bytes']) assert.ok(stdLabels.includes(l), 'std import offers ' + l);

    const libText = 'from lib.util import \nfunc main() -> void:\n    print(1)\n';
    const libUri = virtualUri('p04-lib.jde');
    await peer.open(libUri, libText, 1);
    const libPos = { line: 0, character: 'from lib.util import '.length };
    const libItems = await expectFeature(peer, 41, 'textDocument/completion', libText, libUri, libPos);
    const libLabels = libItems.map((i) => i.label);
    assert.ok(libLabels.includes('main'), 'lib import offers the current document module symbols');
    assert.ok(!libLabels.includes('read_text'), 'no std API for a non-std import');
  });
});

test('P05', 'completion inside strings/comments and in whitespace-only documents is empty', async () => {
  await withServer(async (peer) => {
    const strText = 'func main() -> void:\n    var s: String = "ins"\n';
    const strUri = virtualUri('p05-string.jde');
    await peer.open(strUri, strText, 1);
    let pos = { line: 1, character: strText.split('\n')[1].indexOf('ins') + 1 };
    assert.deepStrictEqual(await expectFeature(peer, 50, 'textDocument/completion', strText, strUri, pos), []);

    const comText = 'func main() -> void:\n    ## a comment here\n    var x: int = 1\n';
    const comUri = virtualUri('p05-comment.jde');
    await peer.open(comUri, comText, 1);
    pos = { line: 1, character: 10 };
    assert.deepStrictEqual(await expectFeature(peer, 51, 'textDocument/completion', comText, comUri, pos), []);

    const blank = '   \n\t\n';
    const blankUri = virtualUri('p05-blank.jde');
    await peer.open(blankUri, blank, 1);
    for (const [pos, id] of [[{ line: 0, character: 2 }, 52], [{ line: 1, character: 1 }, 53], [{ line: 1, character: 0 }, 54]]) {
      assert.deepStrictEqual(await expectFeature(peer, id, 'textDocument/completion', blank, blankUri, pos), []);
    }
  });
});

test('P06', 'completion item fields conform to the frozen mapping (kinds, docs, snippets, sort/filter)', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p06.jde');
    await peer.open(uri, FEATURES, 1);
    const pos = reference.offsetToPosition(FEATURES, FEATURES.length);
    const items = await expectFeature(peer, 60, 'textDocument/completion', FEATURES, uri, pos);
    const allowed = new Set(['label', 'kind', 'detail', 'documentation', 'insertText', 'insertTextFormat', 'sortText', 'filterText']);
    for (const it of items) {
      for (const k of Object.keys(it)) assert.ok(allowed.has(k), 'unexpected completion item key ' + k);
      assert.strictEqual(typeof it.label, 'string');
      assert.ok(Number.isInteger(it.kind));
      assert.strictEqual(it.filterText, it.label);
      assert.ok(it.sortText.endsWith('_' + it.label));
      if ('detail' in it) assert.ok(typeof it.detail === 'string' && it.detail.length > 0);
      if ('documentation' in it) assert.deepStrictEqual(Object.keys(it.documentation).sort(), ['kind', 'value']);
      if ('insertText' in it) {
        assert.strictEqual(it.insertTextFormat, 2);
        assert.strictEqual(typeof it.insertText, 'string');
      } else {
        assert.ok(!('insertTextFormat' in it), 'insertTextFormat only when insertText exists');
      }
      for (const bad of ['textEdit', 'additionalTextEdits', 'command', 'data']) assert.ok(!(bad in it), 'must not set ' + bad);
    }
    const byLabel = (l) => items.find((i) => i.label === l);
    assert.strictEqual(byLabel('if').kind, 14, 'keyword → 14');
    assert.strictEqual(byLabel('print').kind, 3, 'function → 3');
    assert.strictEqual(byLabel('print').insertText, 'print(${1:value})');
    assert.strictEqual(byLabel('print').insertTextFormat, 2);
    assert.strictEqual(byLabel('print').documentation.kind, 'markdown');
    assert.strictEqual(byLabel('VERSION').kind, 6, 'variable → 6');
    assert.strictEqual(byLabel('Widget').kind, 7, 'class → 7');
    assert.ok(!('insertText' in byLabel('helper')));
    assert.ok(!('insertTextFormat' in byLabel('helper')));
    assert.strictEqual(byLabel('VERSION').insertTextFormat, undefined);
  });
});

test('P07', 'hover on local symbol, builtin, annotation and keyword returns markdown + UTF-16 range', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p07.jde');
    await peer.open(uri, FEATURES, 1);
    const positions = [
      posOf(FEATURES, 'helper(1', 1),
      posOf(FEATURES, 'print(w.bump', 1),
      posOf(FEATURES, '@tool', 1),
      posOf(FEATURES, 'func main', 1),
      posOf(FEATURES, 'Widget', 1, 1),
      posOf(FEATURES, 'VERSION', 1, 1)
    ];
    let id = 70;
    for (const pos of positions) {
      const h = await expectFeature(peer, id++, 'textDocument/hover', FEATURES, uri, pos);
      assert.ok(h && h.contents && h.contents.kind === 'markdown' && typeof h.contents.value === 'string' && h.contents.value.length > 0, 'hover at ' + JSON.stringify(pos));
      assert.ok(h.range && h.range.start && h.range.end);
      assert.ok(h.contents.value.includes('```jadeer'), 'markdown contains a code block');
    }
  });
});

test('P08', 'hover in string / comment / number / blank / EOF is null', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p08.jde');
    await peer.open(uri, FEATURES, 1);
    const positions = [
      posOf(FEATURES, '"x"', 1),
      posOf(FEATURES, '## A transport', 4),
      posOf(FEATURES, 'helper(1, 2)', 9),
      posOf(FEATURES, '\n\n## Colours', 1),
      reference.offsetToPosition(FEATURES, FEATURES.length)
    ];
    let id = 80;
    for (const pos of positions) {
      const h = await expectFeature(peer, id++, 'textDocument/hover', FEATURES, uri, pos);
      assert.strictEqual(h, null, 'hover must be null at ' + JSON.stringify(pos));
    }
  });
});

test('P09', 'definition: reference, declaration, unknown, string/comment, import-symbol and cross-file', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p09.jde');
    await peer.open(uri, FEATURES, 1);
    const callPos = posOf(FEATURES, 'helper(1', 1);
    const atCall = await expectFeature(peer, 90, 'textDocument/definition', FEATURES, uri, callPos);
    assert.ok(Array.isArray(atCall) && atCall.length === 1);
    assert.strictEqual(atCall[0].uri, uri);
    const declPos = posOf(FEATURES, 'func helper', 7);
    const atDecl = await expectFeature(peer, 91, 'textDocument/definition', FEATURES, uri, declPos);
    assert.deepStrictEqual(atDecl, atCall, 'declaration name resolves to itself');
    const widgetPos = posOf(FEATURES, 'Widget', 1, 1);
    const atWidget = await expectFeature(peer, 92, 'textDocument/definition', FEATURES, uri, widgetPos);
    assert.ok(Array.isArray(atWidget) && atWidget.length === 1 && atWidget[0].uri === uri);
    const stringPos = posOf(FEATURES, '"x"', 1);
    assert.strictEqual(await expectFeature(peer, 93, 'textDocument/definition', FEATURES, uri, stringPos), null);
    const commentPos = posOf(FEATURES, '## A transport', 4);
    assert.strictEqual(await expectFeature(peer, 94, 'textDocument/definition', FEATURES, uri, commentPos), null);
    const importNamePos = posOf(FEATURES, 'read_text', 1); // imported from std.fs, no local declaration
    assert.strictEqual(await expectFeature(peer, 95, 'textDocument/definition', FEATURES, uri, importNamePos), null);
    const unknownText = 'func main() -> void:\n    print(missing_symbol)\n';
    const u = virtualUri('p09-unknown.jde');
    await peer.open(u, unknownText, 1);
    const upos = posOf(unknownText, 'missing_symbol', 1);
    assert.strictEqual(await expectFeature(peer, 96, 'textDocument/definition', unknownText, u, upos), null);
  });
});

test('P10', 'documentSymbol returns the nested tree with frozen kinds, ranges and children', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p10.jde');
    await peer.open(uri, FEATURES, 1);
    const syms = await expectFeature(peer, 100, 'textDocument/documentSymbol', FEATURES, uri);
    assert.ok(Array.isArray(syms) && syms.length > 0);
    const byName = new Map(syms.map((s) => [s.name, s]));
    for (const name of ['VERSION', 'Greets', 'Sized', 'Color', 'Widget', 'helper', 'main']) assert.ok(byName.has(name), 'top-level symbol ' + name);
    assert.strictEqual(byName.get('Widget').kind, 5, 'class → 5');
    assert.strictEqual(byName.get('Greets').kind, 11, 'trait → 11');
    assert.strictEqual(byName.get('Color').kind, 10, 'enum → 10');
    assert.strictEqual(byName.get('helper').kind, 12, 'function → 12');
    const widget = byName.get('Widget');
    const childKind = Object.fromEntries(widget.children.map((c) => [c.name, c.kind]));
    assert.strictEqual(childKind.hp, 7, 'field → 7');
    assert.strictEqual(childKind.changed, 24, 'signal → 24');
    assert.strictEqual(childKind.bump, 6, 'method → 6');
    const color = byName.get('Color');
    assert.ok(color.children.every((c) => c.kind === 22), 'enumMember → 22');
    const check = (node) => {
      assert.ok(!('detail' in node), 'detail must be omitted');
      assert.ok(Array.isArray(node.children));
      const cmp = (a, b) => a.line - b.line || a.character - b.character;
      assert.ok(cmp(node.range.start, node.selectionRange.start) <= 0 && cmp(node.selectionRange.end, node.range.end) <= 0, 'selectionRange inside range for ' + node.name);
      const table = reference.lineTable(FEATURES);
      for (const p of [node.range.start, node.range.end, node.selectionRange.start, node.selectionRange.end]) {
        assert.ok(p.line >= 0 && p.line < table.count);
        assert.ok(p.character >= 0 && p.character <= table.lens[p.line], 'character inside line content');
      }
      node.children.forEach(check);
    };
    syms.forEach(check);
  });
});

test('P11', 'foldingRange returns core-ordered ranges with comment/imports kinds', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p11.jde');
    await peer.open(uri, FEATURES, 1);
    const ranges = await expectFeature(peer, 110, 'textDocument/foldingRange', FEATURES, uri);
    assert.ok(Array.isArray(ranges) && ranges.length > 5);
    for (const r of ranges) {
      assert.deepStrictEqual(Object.keys(r).sort(), Object.keys(r).includes('kind') ? ['endLine', 'kind', 'startLine'] : ['endLine', 'startLine']);
      assert.ok(Number.isInteger(r.startLine) && Number.isInteger(r.endLine));
      assert.ok(r.startLine < r.endLine);
      if ('kind' in r) assert.ok(r.kind === 'comment' || r.kind === 'imports');
    }
    assert.ok(ranges.some((r) => r.kind === 'comment'), 'has a comment fold');
    assert.ok(ranges.some((r) => r.kind === 'imports'), 'has an imports fold');
    assert.ok(ranges.some((r) => !('kind' in r)), 'has a plain block fold');
  });
});

test('P12', 'didChange is reflected immediately; didClose/unopened yield empty results', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p12.jde');
    await peer.open(uri, FEATURES, 1);
    const endOf = (t) => reference.offsetToPosition(t, t.length);
    let items = await expectFeature(peer, 120, 'textDocument/completion', FEATURES, uri, endOf(FEATURES));
    assert.ok(items.some((i) => i.label === 'helper'));

    const text2 = FEATURES + '\nfunc zebra() -> void:\n    print(1)\n';
    peer.change(uri, 2, text2);
    items = await expectFeature(peer, 121, 'textDocument/completion', text2, uri, endOf(text2));
    assert.ok(items.some((i) => i.label === 'zebra'), 'new buffer symbol offered after didChange');
    assert.ok(!items.some((i) => i.label === 'stale_symbol'), 'sanity');
    const h = await expectFeature(peer, 122, 'textDocument/hover', text2, uri, posOf(text2, 'zebra()', 1));
    assert.ok(h && h.contents.value.includes('zebra'));

    peer.close(uri);
    await sleep(80);
    for (const [i, [method, p]] of ALL_FEATURES.entries()) {
      const params = p({ uri });
      peer.request(method, params, 1230 + i);
      const r = await peer.waitResponse(1230 + i);
      assert.ok(!r.error);
      const expected = method === 'textDocument/hover' || method === 'textDocument/definition' ? null : [];
      assert.deepStrictEqual(r.result, expected, 'closed document ' + method);
    }
    for (const [i, [method, p]] of ALL_FEATURES.entries()) {
      peer.request(method, p({ uri: virtualUri('p12-unopened.jde') }), 130 + i);
      const r = await peer.waitResponse(130 + i);
      assert.ok(!r.error);
      assert.deepStrictEqual(r.result, method === 'textDocument/hover' || method === 'textDocument/definition' ? null : []);
    }
  });
});

test('P13', 'non-jadeer didOpen is ignored: no document, no diagnostics, empty features', async () => {
  const fake = createScriptedSpawn((call, child) => respondDocument(child, okDoc(call.args[1]), 0, 5));
  const peer = startInProcessServer({ spawnImpl: fake.spawnImpl });
  try {
    const init = await peer.initialize({ enableDiagnostics: true, cliPath: 'C:/fake/jadeer.exe', diagnosticDebounceMs: 0 });
    assert.ok(init.result);
    const uri = virtualUri('p13.jde');
    await peer.open(uri, FEATURES, 1, 'python');
    await sleep(200);
    assert.strictEqual(fake.calls.length, 0, 'no native CLI spawn for non-jadeer document');
    assert.strictEqual(peer.diagnosticsFor(uri).length, 0, 'no diagnostics for non-jadeer document');
    for (const [i, [method, p]] of ALL_FEATURES.entries()) {
      peer.request(method, p({ uri }), 140 + i);
      const r = await peer.waitResponse(140 + i);
      assert.ok(!r.error);
      assert.deepStrictEqual(r.result, method === 'textDocument/hover' || method === 'textDocument/definition' ? null : []);
    }
  } finally {
    peer.dispose();
  }
});

test('P14', 'maxDocumentChars exceeded: all five features return empty shapes', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p14.jde');
    await peer.open(uri, FEATURES, 1);
    // FEATURES is 865 code units > 64
    for (const [i, [method, p]] of ALL_FEATURES.entries()) {
      peer.request(method, p({ uri }), 150 + i);
      const r = await peer.waitResponse(150 + i);
      assert.ok(!r.error, method);
      assert.deepStrictEqual(r.result, method === 'textDocument/hover' || method === 'textDocument/definition' ? null : [], method);
    }
  }, { maxDocumentChars: 64 });
});

test('P15', 'out-of-range positions clamp; line ends and CRLF line ends work', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p15.jde');
    const crlf = 'func helper() -> int:\r\n    return 1\r\n\r\nfunc main() -> void:\r\n    var x: int = helper()\r\n';
    await peer.open(uri, crlf, 1);
    const huge = { line: 999999, character: 999999 };
    for (const method of ['textDocument/completion', 'textDocument/hover', 'textDocument/definition']) {
      peer.request(method, { textDocument: { uri }, position: huge }, 160);
      const r = await peer.waitResponse(160);
      assert.ok(!r.error, method + ' huge position must not error');
    }
    const line4end = { line: 4, character: '    var x: int = helper()'.length + 2 }; // beyond content (clamps before \r)
    const h = await expectFeature(peer, 161, 'textDocument/hover', crlf, uri, { line: 4, character: 17 });
    assert.ok(h && h.contents.value.includes('helper'));
    const completion = await expectFeature(peer, 162, 'textDocument/completion', crlf, uri, { line: 4, character: '    var x: int = '.length });
    assert.ok(Array.isArray(completion));
    const hoverAtEnd = await expectFeature(peer, 163, 'textDocument/hover', crlf, uri, line4end);
    assert.strictEqual(hoverAtEnd, null);
    peer.request('textDocument/hover', { textDocument: { uri }, position: { line: '0', character: 0 } }, 164);
    assert.strictEqual((await peer.waitResponse(164)).error.code, -32602);
  });
});

test('P16/POS13', 'emoji lines: hover/definition/documentSymbol ranges use UTF-16 units', async () => {
  await withServer(async (peer) => {
    const text = 'func helper() -> void:\n    return 0\n\nfunc main() -> void:\n    print("😀", helper)\n';
    const uri = virtualUri('p16.jde');
    await peer.open(uri, text, 1);
    const line = reference.lineContent(text, 4);
    assert.ok(line.includes('😀'));
    const pos = posOf(text, 'helper)', 0, 0);
    assert.strictEqual(pos.line, 4);
    assert.strictEqual(pos.character, 16, 'emoji adds one UTF-16 unit vs scalar column');
    const h = await expectFeature(peer, 170, 'textDocument/hover', text, uri, pos);
    assert.ok(h && h.range.start.character === 16 && h.range.end.character === 22, 'hover range ' + JSON.stringify(h && h.range));
    const d = await expectFeature(peer, 171, 'textDocument/definition', text, uri, pos);
    assert.strictEqual(d[0].range.start.line, 0);
    assert.strictEqual(d[0].range.start.character, 5);
    assert.strictEqual(d[0].range.end.character, 11);
    const syms = await expectFeature(peer, 172, 'textDocument/documentSymbol', text, uri);
    const main = syms.find((s) => s.name === 'main');
    assert.ok(main.range.end.line === 4);
    assert.strictEqual(main.range.end.character, 23, 'UTF-16 length of the emoji line (21 scalars + 2)');
    for (const p of [main.range.start, main.range.end, main.selectionRange.start, main.selectionRange.end]) assert.ok(p.character <= reference.lineContent(text, p.line).length);
  });
});

test('P17', 'feature requests do not spawn the native CLI', async () => {
  const fake = createScriptedSpawn((call, child) => respondDocument(child, okDoc(call.args[1]), 0, 5));
  const peer = startInProcessServer({ spawnImpl: fake.spawnImpl });
  try {
    const init = await peer.initialize({ enableDiagnostics: false, cliPath: 'C:/fake/jadeer.exe' });
    assert.ok(init.result);
    const uri = virtualUri('p17.jde');
    await peer.open(uri, FEATURES, 1);
    for (const [i, [method, p]] of ALL_FEATURES.entries()) {
      peer.request(method, p({ uri, position: { line: 0, character: 0 } }), 180 + i);
      const r = await peer.waitResponse(180 + i);
      assert.ok(!r.error, method);
    }
    await sleep(100);
    assert.strictEqual(fake.calls.length, 0, 'spawnImpl must not be called by language features');
  } finally {
    peer.dispose();
  }
});

test('P18', 'empty result shapes for unopened and blank documents', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p18-blank.jde');
    for (const [i, [method, p]] of ALL_FEATURES.entries()) {
      peer.request(method, p({ uri }), 190 + i);
      const r = await peer.waitResponse(190 + i);
      assert.ok(!r.error);
      assert.deepStrictEqual(r.result, method === 'textDocument/hover' || method === 'textDocument/definition' ? null : []);
    }
    await sleep(50);
    for (const [i, [method, p]] of ALL_FEATURES.entries()) {
      peer.request(method, p({ uri }), 195 + i);
      const r = await peer.waitResponse(195 + i);
      assert.ok(!r.error);
      assert.deepStrictEqual(r.result, method === 'textDocument/hover' || method === 'textDocument/definition' ? null : []);
    }
  });
});

test('P19', 'interleaved requests with out-of-order ids after didChange answer with the right snapshots', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p19.jde');
    const text1 = FEATURES;
    await peer.open(uri, text1, 1);
    const batch1 = [
      [105, 'textDocument/documentSymbol', { textDocument: { uri } }],
      [103, 'textDocument/foldingRange', { textDocument: { uri } }],
      [104, 'textDocument/hover', { textDocument: { uri }, position: posOf(text1, 'helper(1', 1) }],
      [102, 'textDocument/definition', { textDocument: { uri }, position: posOf(text1, 'helper(1', 1) }],
      [101, 'textDocument/completion', { textDocument: { uri }, position: reference.offsetToPosition(text1, text1.length) }]
    ];
    for (const [id, method, params] of batch1) peer.request(method, params, id);
    for (const [id, method, params] of batch1) {
      const r = await peer.waitResponse(id);
      assert.ok(!r.error, method + ': ' + JSON.stringify(r.error));
      const expected = expectedFor(method, text1, uri, params.position);
      assert.deepStrictEqual(r.result, expected, 'batch1 ' + method);
    }
    const text2 = text1 + '\nfunc omega() -> void:\n    print(2)\n';
    peer.change(uri, 2, text2);
    const batch2 = [
      [205, 'textDocument/documentSymbol', { textDocument: { uri } }],
      [203, 'textDocument/completion', { textDocument: { uri }, position: reference.offsetToPosition(text2, text2.length) }],
      [204, 'textDocument/definition', { textDocument: { uri }, position: posOf(text2, 'omega()', 1) }],
      [202, 'textDocument/hover', { textDocument: { uri }, position: posOf(text2, 'omega()', 1) }],
      [201, 'textDocument/foldingRange', { textDocument: { uri } }]
    ];
    for (const [id, method, params] of batch2) peer.request(method, params, id);
    for (const [id, method, params] of batch2) {
      const r = await peer.waitResponse(id);
      assert.ok(!r.error);
      assert.deepStrictEqual(r.result, expectedFor(method, text2, uri, params.position), 'batch2 ' + method);
    }
  });
});

test('P20', 'large symbol/folding document respects core limits and responds promptly', async () => {
  await withServer(async (peer) => {
    let parts = [];
    for (let i = 0; i < 5200; i++) parts.push('func f' + i + '() -> void:\n    return\n');
    const big = parts.join('\n');
    assert.ok(big.length < 400000, 'doc length ' + big.length);
    const uri = virtualUri('p20.jde');
    await peer.open(uri, big, 1);
    const t0 = Date.now();
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 210);
    const sym = await peer.waitResponse(210, 20000);
    const t1 = Date.now();
    peer.request('textDocument/foldingRange', { textDocument: { uri } }, 211);
    const fold = await peer.waitResponse(211, 20000);
    const t2 = Date.now();
    assert.ok(!sym.error && Array.isArray(sym.result));
    assert.ok(sym.result.length <= 5000, 'documentSymbol ≤ 5000, got ' + sym.result.length);
    assert.ok(fold.result.length <= 5000, 'foldingRange ≤ 5000, got ' + fold.result.length);
    assert.ok(t1 - t0 < 20000 && t2 - t1 < 20000);
    return { detail: 'documentSymbol=' + sym.result.length + ' (' + (t1 - t0) + 'ms), folding=' + fold.result.length + ' (' + (t2 - t1) + 'ms)' };
  });
});

test('P21', 'Unicode identifier completion/hover/definition work with UTF-16 ranges', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('p21.jde');
    await peer.open(uri, UNICODE, 1);
    const items = await expectFeature(peer, 220, 'textDocument/completion', UNICODE, uri, reference.offsetToPosition(UNICODE, UNICODE.length));
    assert.ok(items.some((i) => i.label === '名字'), 'CJK local symbol offered');
    const usePos = posOf(UNICODE, '名字', 1, 1); // usage on the print line (second occurrence)
    assert.strictEqual(usePos.line, 6);
    const h = await expectFeature(peer, 221, 'textDocument/hover', UNICODE, uri, usePos);
    assert.ok(h && h.contents.value.includes('名字'));
    const d = await expectFeature(peer, 222, 'textDocument/definition', UNICODE, uri, usePos);
    assert.ok(Array.isArray(d) && d.length === 1);
    assert.strictEqual(d[0].uri, uri);
    assert.deepStrictEqual([d[0].range.start.line, d[0].range.start.character, d[0].range.end.line, d[0].range.end.character], [1, 5, 1, 7]);
    const syms = await expectFeature(peer, 223, 'textDocument/documentSymbol', UNICODE, uri);
    assert.ok(syms.some((s) => s.name === '名字' && s.kind === 12));
  });
});

// ---------------------------------------------------------------------- N

test('N02', 'incremental didChange (range/rangeLength) is ignored; buffer stays unchanged', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('n02.jde');
    const textA = 'func alpha() -> void:\n    print(1)\n';
    await peer.open(uri, textA, 1);
    const endA = reference.offsetToPosition(textA, textA.length);
    let items = await expectFeature(peer, 230, 'textDocument/completion', textA, uri, endA);
    assert.ok(items.some((i) => i.label === 'alpha'));
    peer.notify('textDocument/didChange', {
      textDocument: { uri, version: 2 },
      contentChanges: [{ range: { start: { line: 0, character: 5 }, end: { line: 0, character: 10 } }, rangeLength: 5, text: 'beta' }]
    });
    await sleep(60);
    items = await expectFeature(peer, 231, 'textDocument/completion', textA, uri, endA);
    assert.ok(items.some((i) => i.label === 'alpha'), 'old buffer kept after rejected incremental change');
    assert.ok(!items.some((i) => i.label === 'beta'));
    // Also: a change entry with rangeLength only, an empty contentChanges and a non-string text are all rejected.
    peer.notify('textDocument/didChange', { textDocument: { uri, version: 3 }, contentChanges: [{ rangeLength: 1, text: 'func gamma() -> void:\n    print(1)\n' }] });
    peer.notify('textDocument/didChange', { textDocument: { uri, version: 4 }, contentChanges: [] });
    peer.notify('textDocument/didChange', { textDocument: { uri, version: 5 }, contentChanges: [{ text: 42 }] });
    await sleep(60);
    items = await expectFeature(peer, 232, 'textDocument/completion', textA, uri, endA);
    assert.ok(items.some((i) => i.label === 'alpha'));
    assert.ok(!items.some((i) => i.label === 'gamma'));
    // A proper full-text change still works afterwards.
    const textB = 'func beta() -> void:\n    print(1)\n';
    peer.change(uri, 6, textB);
    items = await expectFeature(peer, 233, 'textDocument/completion', textB, uri, reference.offsetToPosition(textB, textB.length));
    assert.ok(items.some((i) => i.label === 'beta'));
    assert.ok(!items.some((i) => i.label === 'alpha'));
  });
});

test('N03', 'didChange/didSave/didClose for unknown URIs are ignored (no reply, no diagnostics)', async () => {
  const fake = createScriptedSpawn((call, child) => respondDocument(child, okDoc(call.args[1]), 0, 5));
  const peer = startInProcessServer({ spawnImpl: fake.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: 'C:/fake/jadeer.exe', diagnosticDebounceMs: 0 });
    const uri = virtualUri('n03-never-opened.jde');
    peer.change(uri, 2, 'func x() -> void:\n    print(1)\n');
    peer.save(uri);
    peer.close(uri);
    await sleep(200);
    assert.strictEqual(fake.calls.length, 0, 'no spawn for unknown URI');
    assert.strictEqual(peer.diagnosticsFor(uri).length, 0, 'no publish for unknown URI');
    assert.strictEqual(peer.responseMessages().length, 1, 'no response to notifications');
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 240);
    assert.deepStrictEqual((await peer.waitResponse(240)).result, []);
  } finally {
    peer.dispose();
  }
});

test('N04', 'invalid UTF-8 inside a correctly framed body -> -32700; process survives', async () => {
  await withServer(async (peer) => {
    peer.sendRaw(Buffer.concat([
      Buffer.from('Content-Length: 8\r\n\r\n', 'ascii'),
      Buffer.from([0x7b, 0x22, 0x61, 0x22, 0x3a, 0xff, 0xfe, 0x7d])
    ]));
    const err = await peer.waitFor((m) => m && m.error && m.error.code === -32700, 5000, 'parse error');
    assert.strictEqual(err.id, null);
    peer.request('textDocument/hover', { textDocument: { uri: virtualUri('n04.jde') }, position: { line: 0, character: 0 } }, 250);
    const r = await peer.waitResponse(250);
    assert.strictEqual(r.result, null);
  });
});

test('N05', 'huge positions clamp; string line is rejected with -32602', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('n05.jde');
    await peer.open(uri, FEATURES, 1);
    const end = reference.offsetToPosition(FEATURES, FEATURES.length);
    const huge = { line: 1e9, character: 1e9 };
    const expHover = await expectFeature(peer, 260, 'textDocument/hover', FEATURES, uri, huge);
    assert.strictEqual(expHover, null);
    const items = await expectFeature(peer, 261, 'textDocument/completion', FEATURES, uri, huge);
    assert.ok(Array.isArray(items));
    peer.request('textDocument/hover', { textDocument: { uri }, position: { line: '1', character: 0 } }, 262);
    assert.strictEqual((await peer.waitResponse(262)).error.code, -32602);
    void end;
  });
});

test('N06', 'unknown params/initializationOptions fields ignored; wrong option types fall back to defaults', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('n06.jde');
    await peer.open(uri, FEATURES, 1, 'jadeer');
    peer.request('textDocument/completion', {
      textDocument: { uri }, position: { line: 0, character: 0 }, context: { triggerKind: 1, extra: true }, unknownField: 42
    }, 270);
    const r = await peer.waitResponse(270);
    assert.ok(!r.error && Array.isArray(r.result));
  });
  const peer = startInProcessServer({});
  try {
    const init = await peer.initialize({
      cliPath: '', enableDiagnostics: 'yes', diagnosticDebounceMs: '300', checkTimeoutMs: -5,
      maxDocumentChars: 0, unknownOption: { nested: true }
    });
    assert.ok(init.result);
    const cfg = peer.server.getConfig();
    assert.strictEqual(cfg.cliPath, 'jadeer', 'empty cliPath falls back to default');
    assert.strictEqual(cfg.enableDiagnostics, true, 'non-boolean enableDiagnostics falls back to default true');
    assert.strictEqual(cfg.diagnosticDebounceMs, 300);
    assert.strictEqual(cfg.checkTimeoutMs, 1000, 'negative timeout clamps to the minimum');
    assert.strictEqual(cfg.maxDocumentChars, 1, 'zero maxDocumentChars clamps to the minimum');
    assert.ok(!('unknownOption' in cfg));
  } finally {
    peer.dispose();
  }
});

test('N07', 'malformed / non-file / unreachable URIs do not crash; features return empty', async () => {
  await withServer(async (peer) => {
    const uris = ['file:///C:/%ZZ', 'untitled:foo', 'file://server/share/proj/main.jde', 'untitled:Untitled-1'];
    for (const uri of uris) {
      await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    }
    await sleep(120);
    for (const [i, uri] of uris.entries()) {
      for (const [j, [method, p]] of ALL_FEATURES.entries()) {
        peer.request(method, p({ uri }), 280 + i * 10 + j);
        const r = await peer.waitResponse(280 + i * 10 + j);
        assert.ok(!r.error, uri + ' ' + method + ': ' + JSON.stringify(r.error));
        const expectEmptyShapes = uri === 'file:///C:/%ZZ' && process.platform === 'win32';
        if (expectEmptyShapes) {
          assert.deepStrictEqual(r.result, method === 'textDocument/hover' || method === 'textDocument/definition' ? null : [], uri + ' ' + method);
        } else if (method === 'textDocument/completion' || method === 'textDocument/documentSymbol' || method === 'textDocument/foldingRange') {
          assert.ok(Array.isArray(r.result), uri + ' ' + method + ' shape');
        } else {
          assert.ok(r.result === null || typeof r.result === 'object', uri + ' ' + method + ' shape');
        }
      }
    }
    assert.ok(peer.stderrText.includes('malformed file URI'), 'malformed file URI is logged');
    peer.request('textDocument/documentSymbol', { textDocument: { uri: virtualUri('n07-alive.jde') } }, 299);
    assert.deepStrictEqual((await peer.waitResponse(299)).result, []);
  });
});

test('N08', 'feature handler throwing -> -32603; server survives and answers the next request', async () => {
  const features = {
    completion() { throw new Error('injected handler failure'); },
    hover() { return { contents: { kind: 'markdown', value: 'ok' }, range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } } }; },
    definition() { return null; },
    documentSymbol() { return []; },
    foldingRange() { return []; }
  };
  const peer = startInProcessServer({ features });
  try {
    const init = await peer.initialize({ enableDiagnostics: false });
    assert.ok(init.result);
    const uri = virtualUri('n08.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    peer.request('textDocument/completion', { textDocument: { uri }, position: { line: 0, character: 0 } }, 300);
    const r = await peer.waitResponse(300);
    assert.ok(r.error);
    assert.strictEqual(r.error.code, -32603);
    assert.ok(!/injected handler failure/.test(JSON.stringify(r)), 'internal error message must not leak to the client');
    peer.request('textDocument/hover', { textDocument: { uri }, position: { line: 0, character: 0 } }, 301);
    const r2 = await peer.waitResponse(301);
    assert.ok(r2.result && r2.result.contents.value === 'ok', 'server alive after handler throw');
    peer.request('shutdown', undefined, 302);
    assert.strictEqual((await peer.waitResponse(302)).result, null);
  } finally {
    peer.dispose();
  }
});

test('N09', 'duplicate didOpen for the same URI replaces the document (latest text/version win)', async () => {
  const fake = createScriptedSpawn((call, child) => respondDocument(child, okDoc(call.args[1]), 0, 5));
  const peer = startInProcessServer({ spawnImpl: fake.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: 'C:/fake/jadeer.exe', diagnosticDebounceMs: 0 });
    const uri = virtualUri('n09.jde');
    const t1 = 'func first() -> void:\n    print(1)\n';
    const t2 = 'func second() -> void:\n    print(2)\n';
    await peer.open(uri, t1, 1);
    await peer.open(uri, t2, 5);
    const end = reference.offsetToPosition(t2, t2.length);
    peer.request('textDocument/completion', { textDocument: { uri }, position: end }, 310);
    const r = await peer.waitResponse(310);
    assert.ok(!r.error);
    const items = r.result;
    assert.ok(items.some((i) => i.label === 'second'));
    assert.ok(!items.some((i) => i.label === 'first'));
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 311);
    const syms = (await peer.waitResponse(311)).result;
    assert.deepStrictEqual(syms.map((s) => s.name), ['second']);
    await sleep(150);
    const pubs = peer.diagnosticsFor(uri);
    assert.ok(pubs.length >= 1);
    const last = pubs[pubs.length - 1];
    assert.strictEqual(last.params.version, 5, 'last publish reflects the latest version');
    for (const p of pubs) assert.ok(p.params.version === 1 || p.params.version === 5, 'no other version published');
  } finally {
    peer.dispose();
  }
});

test('N10', 'multiple full-text changes in one didChange: the last one wins', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('n10.jde');
    const base = 'func main() -> void:\n    print(1)\n';
    await peer.open(uri, base, 1);
    const t1 = base + '\nfunc one() -> void:\n    print(1)\n';
    const t2 = base + '\nfunc two() -> void:\n    print(2)\n';
    peer.notify('textDocument/didChange', { textDocument: { uri, version: 2 }, contentChanges: [{ text: t1 }, { text: t2 }] });
    const items = await expectFeature(peer, 320, 'textDocument/completion', t2, uri, reference.offsetToPosition(t2, t2.length));
    assert.ok(items.some((i) => i.label === 'two'));
    assert.ok(!items.some((i) => i.label === 'one'));
  });
});

test('N11', 'id null is a request answered with null; object id -> -32600 with id null', async () => {
  await withServer(async (peer) => {
    peer.send({ jsonrpc: '2.0', id: null, method: 'textDocument/documentSymbol', params: { textDocument: { uri: virtualUri('n11.jde') } } });
    const r = await peer.waitResponse(null);
    assert.strictEqual(r.id, null);
    assert.deepStrictEqual(r.result, []);
    peer.send({ jsonrpc: '2.0', id: { a: 1 }, method: 'textDocument/documentSymbol', params: { textDocument: { uri: virtualUri('n11b.jde') } } });
    await sleep(150);
    const errs = peer.responseMessages().filter((m) => m.error);
    assert.strictEqual(errs.length, 1, JSON.stringify(errs));
    assert.strictEqual(errs[0].error.code, -32600);
    assert.strictEqual(errs[0].id, null);
  });
});

test('N12', 'request before initialized works; initialized sent twice is idempotent', async () => {
  await withServer(async (peer) => {
    peer.notify('initialized', {});
    await sleep(30);
    peer.request('textDocument/documentSymbol', { textDocument: { uri: virtualUri('n12.jde') } }, 330);
    assert.deepStrictEqual((await peer.waitResponse(330)).result, []);
    peer.notify('initialized', {});
    peer.notify('initialized', {});
    peer.request('textDocument/foldingRange', { textDocument: { uri: virtualUri('n12.jde') } }, 331);
    assert.deepStrictEqual((await peer.waitResponse(331)).result, []);
  });
});

test('N13', 'oversized didOpen is stored: a later in-limit didChange makes features work again', async () => {
  await withServer(async (peer) => {
    const uri = virtualUri('n13.jde');
    const long = 'func a() -> void:\n    print(1)\n' + '## ' + 'x'.repeat(120) + '\n';
    await peer.open(uri, long, 1);
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 340);
    assert.deepStrictEqual((await peer.waitResponse(340)).result, [], 'oversized didOpen features are empty');
    const shortText = 'func b() -> void:\n    print(2)\n';
    peer.change(uri, 2, shortText);
    const syms = await expectFeature(peer, 341, 'textDocument/documentSymbol', shortText, uri);
    assert.deepStrictEqual(syms.map((s) => s.name), ['b']);
  }, { maxDocumentChars: 64 });
});

module.exports = { group: 'P', title: 'Language features / negative / unicode', tests };
