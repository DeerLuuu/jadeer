'use strict';

// POS checks: production pure position helpers vs. the contract-derived
// reference (lib/reference.js), plus function-side range verification through
// the real server.

const assert = require('assert');
const path = require('path');
const { spawnRealServer, REPO_ROOT } = require('../lib/peer');
const reference = require('../lib/reference');
const { createToolkitService } = require(path.join(REPO_ROOT, 'src', 'vscode', 'service.js'));
const positions = require(path.join(REPO_ROOT, 'lsp', 'positions.js'));
const { virtualUri, sleep } = require('../lib/util');

const FEATURES = require('fs').readFileSync(path.join(__dirname, '..', 'fixtures', 'features.jde'), 'utf8');

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

function eqRange(text, span) {
  const actual = positions.nativeSpanToRange(text, span);
  const expected = reference.nativeSpanToRange(text, span);
  assert.deepStrictEqual(actual, expected, 'span ' + JSON.stringify(span));
  return actual;
}

function spanAround(lineContent, token, prefixOffset) {
  const idx = lineContent.indexOf(token, prefixOffset || 0);
  assert.notStrictEqual(idx, -1, 'token not in line: ' + token);
  const before = [...lineContent.slice(0, idx)];
  return {
    startColumn: before.length + 1,
    endColumn: before.length + [...token].length + 1,
    utf16Index: idx
  };
}

test('POS01', 'ASCII: position↔offset round trips and matches the reference for every offset', () => {
  const text = 'abc def\n  ghi\nlast line';
  for (let o = 0; o <= text.length; o++) {
    const p = positions.offsetToPosition(text, o);
    assert.deepStrictEqual(p, reference.offsetToPosition(text, o), 'offset ' + o);
    assert.deepStrictEqual(positions.positionToOffset(text, p), reference.positionToOffset(text, p));
    assert.deepStrictEqual(positions.positionToOffset(text, p), o, 'round trip at ' + o);
  }
  for (let line = 0; line < 3; line++) {
    const len = reference.lineTable(text).lens[line];
    for (let ch = 0; ch <= len; ch++) {
      const p = { line, character: ch };
      assert.deepStrictEqual(positions.positionToOffset(text, p), reference.positionToOffset(text, p));
      assert.deepStrictEqual(positions.offsetToPosition(text, positions.positionToOffset(text, p)), p);
    }
  }
});

test('POS02', 'CRLF: \\r belongs to the terminator; characters never point at \\r; offsets clamp', () => {
  const text = 'abc\r\ndef\r\n\r\nxyz';
  const t = reference.lineTable(text);
  assert.deepStrictEqual(t.lens, [3, 3, 0, 3]);
  for (const ch of [3, 4, 50]) {
    const p = { line: 0, character: ch };
    assert.deepStrictEqual(positions.positionToOffset(text, p), t.starts[0] + Math.min(ch, 3), 'clamped character');
    assert.deepStrictEqual(positions.positionToOffset(text, p), reference.positionToOffset(text, p));
  }
  assert.deepStrictEqual(positions.offsetToPosition(text, 3), { line: 0, character: 3 }, 'offset on \\r clamps to content end');
  assert.deepStrictEqual(positions.offsetToPosition(text, 4), { line: 0, character: 3 }, 'offset on the \\n of CRLF clamps to the same line end');
  assert.deepStrictEqual(positions.offsetToPosition(text, 5), { line: 1, character: 0 }, 'first char of the next line');
  for (let o = 0; o <= text.length + 2; o++) {
    const p = positions.offsetToPosition(text, o);
    assert.deepStrictEqual(p, reference.offsetToPosition(text, o));
    assert.ok(p.character <= t.lens[p.line], 'never into terminator');
    assert.ok(p.character <= reference.lineContent(text, p.line).length);
  }
});

test('POS03', 'LF / trailing newline / empty document line counts and bounds', () => {
  const cases = ['', '\n', 'a\n', 'a\nb', 'a\n\n', '\n\n\n'];
  for (const text of cases) {
    const t = reference.lineTable(text);
    assert.strictEqual(positions.lineCount(text), t.count, JSON.stringify(text));
    for (const p of [{ line: 0, character: 0 }, { line: 0, character: 999 }, { line: 999, character: 999 }]) {
      const a = positions.positionToOffset(text, p);
      const b = reference.positionToOffset(text, p);
      assert.strictEqual(a, b, JSON.stringify([text, p]));
      assert.deepStrictEqual(positions.offsetToPosition(text, a), reference.offsetToPosition(text, b));
    }
  }
  assert.strictEqual(positions.lineCount(''), 1);
  assert.deepStrictEqual(positions.offsetToPosition('', 5), { line: 0, character: 0 });
  assert.strictEqual(positions.positionToOffset('', { line: 5, character: 5 }), 0);
  assert.strictEqual(positions.lineCount('a\n'), 2);
});

test('POS04', 'lone \\r is not a newline: it stays in the line content', () => {
  const text = 'ab\rcd';
  assert.strictEqual(positions.lineCount(text), 1);
  assert.strictEqual(reference.lineTable(text).lens[0], 5);
  assert.deepStrictEqual(positions.positionToOffset(text, { line: 0, character: 3 }), 3);
  assert.deepStrictEqual(positions.offsetToPosition(text, 2), { line: 0, character: 2 });
  assert.deepStrictEqual(positions.offsetToPosition(text, 3), { line: 0, character: 3 });
  const text2 = 'ab\r';
  assert.strictEqual(reference.lineTable(text2).lens[0], 3, 'trailing lone \\r is content');
  assert.deepStrictEqual(positions.offsetToPosition(text2, 3), { line: 0, character: 3 });
  for (const t of [text, text2]) for (let o = 0; o <= t.length; o++) assert.deepStrictEqual(positions.offsetToPosition(t, o), reference.offsetToPosition(t, o));
});

test('POS05', 'native emoji span 2:16–2:30 maps to (1,16)–(1,30); slice is undefined_name', () => {
  const text = 'func main() -> void:\n    print("😀", undefined_name)\n';
  const range = eqRange(text, { startLine: 2, startColumn: 16, endLine: 2, endColumn: 30 });
  assert.deepStrictEqual(range, { start: { line: 1, character: 16 }, end: { line: 1, character: 30 } });
  assert.strictEqual(text.slice(reference.positionToOffset(text, range.start), reference.positionToOffset(text, range.end)), 'undefined_name');
  assert.notDeepStrictEqual(range, { start: { line: 1, character: 15 }, end: { line: 1, character: 29 } }, 'not the naive column-1 result');
});

test('POS06', 'multiple astral characters each add one UTF-16 unit beyond the scalar column', () => {
  const lines = ['x = "😀😀" + bad', 'x = "𝄞" + bad', 'x = "𠀀𠀀𠀀" + bad', 'mix "😀中𝄞" + bad'];
  for (const line of lines) {
    const s = spanAround(line, 'bad');
    assert.ok(s.utf16Index > s.startColumn - 1, 'astral chars make UTF-16 index larger than scalar column-1: ' + line);
    assert.strictEqual(s.utf16Index - (s.startColumn - 1), [...line.slice(0, s.utf16Index)].filter((c) => c.length === 2).length, 'each astral adds one unit');
    const range = eqRange(line + '\n', { startLine: 1, startColumn: s.startColumn, endLine: 1, endColumn: s.endColumn });
    assert.strictEqual(range.start.character, s.utf16Index, line);
    assert.strictEqual(range.end.character, s.utf16Index + 3, line);
  }
});

test('POS07', 'CJK BMP before the token: scalar column-1 equals UTF-16 character', () => {
  const line = 'name = "中文字" + bad';
  const s = spanAround(line, 'bad');
  assert.strictEqual(s.utf16Index, s.startColumn - 1);
  const range = eqRange(line, { startLine: 1, startColumn: s.startColumn, endLine: 1, endColumn: s.endColumn });
  assert.strictEqual(range.start.character, s.utf16Index);
  assert.strictEqual(range.end.character, s.utf16Index + 3);
});

test('POS08', 'combining characters are not grapheme-merged (e + U+0301 = 2 scalars / 2 units)', () => {
  const line = 'x = "e\u0301" + bad';
  const s = spanAround(line, 'bad');
  assert.strictEqual(s.utf16Index, s.startColumn - 1);
  assert.strictEqual([...line.slice(0, s.utf16Index)].length, line.slice(0, s.utf16Index).length);
  const range = eqRange(line, { startLine: 1, startColumn: s.startColumn, endLine: 1, endColumn: s.endColumn });
  assert.strictEqual(range.start.character, s.utf16Index);
});

test('POS09', 'a real Tab counts as one scalar / one UTF-16 unit, not as display width', () => {
  const line = 'x = "\t" + bad';
  const s = spanAround(line, 'bad');
  assert.ok(line.includes('\t'));
  assert.strictEqual(s.utf16Index, s.startColumn - 1);
  const range = eqRange(line, { startLine: 1, startColumn: s.startColumn, endLine: 1, endColumn: s.endColumn });
  assert.strictEqual(range.start.character, s.utf16Index);
});

test('POS10', 'out-of-range, reversed and zero-width spans clamp to legal ranges', () => {
  const text = 'line one 😀 end\nsecond line\nthird\n';
  const t = reference.lineTable(text);
  const spans = [
    { startLine: 99, startColumn: 999, endLine: 99, endColumn: 999 },
    { startLine: 1, startColumn: 999, endLine: 1, endColumn: 2000 },
    { startLine: 2, startColumn: 8, endLine: 2, endColumn: 3 },
    { startLine: 1, startColumn: 5, endLine: 1, endColumn: 5 },
    { startLine: 0, startColumn: 0, endLine: 0, endColumn: 0 },
    { startLine: 3, startColumn: 1, endLine: 1, endColumn: 2 }
  ];
  for (const span of spans) {
    const r = eqRange(text, span);
    assert.ok(r.start.line >= 0 && r.end.line < t.count);
    assert.ok(r.start.character >= 0 && r.start.character <= t.lens[r.start.line]);
    assert.ok(r.end.character >= 0 && r.end.character <= t.lens[r.end.line]);
    assert.ok(r.start.line < r.end.line || (r.start.line === r.end.line && r.start.character <= r.end.character), 'start <= end for ' + JSON.stringify(span));
  }
  // reversed collapses to zero width at the (clamped) start
  const rev = eqRange(text, { startLine: 2, startColumn: 8, endLine: 2, endColumn: 3 });
  assert.deepStrictEqual(rev.start, rev.end);
  // zero width is not expanded
  const zero = eqRange(text, { startLine: 1, startColumn: 5, endLine: 1, endColumn: 5 });
  assert.deepStrictEqual(zero.start, zero.end);
});

test('POS11', 'endColumn == scalar count + 1 maps to the UTF-16 content length (never over \\r/\\n)', () => {
  for (const text of ['print("😀", bad)\n', 'print("😀", bad)\r\nnext\r\n', 'ab\rcd\n']) {
    const line0 = reference.lineContent(text, 0);
    const scalars = [...line0].length;
    const r = eqRange(text, { startLine: 1, startColumn: 1, endLine: 1, endColumn: scalars + 1 });
    assert.strictEqual(r.start.character, 0);
    assert.strictEqual(r.end.character, line0.length, JSON.stringify(text));
    assert.strictEqual(r.end.line, 0);
    const over = eqRange(text, { startLine: 1, startColumn: 1, endLine: 1, endColumn: scalars + 50 });
    assert.strictEqual(over.end.character, line0.length, 'over-long endColumn clamps to line content');
  }
});

test('POS12', 'cross-line span converts each line independently', () => {
  const text = 'alpha 😀 beta\ngamma 中 delta\nepsilon\n';
  const r = eqRange(text, { startLine: 1, startColumn: 7, endLine: 2, endColumn: 8 });
  assert.strictEqual(r.start.line, 0);
  assert.strictEqual(r.end.line, 1);
  const a = reference.lineContent(text, 0);
  const b = reference.lineContent(text, 1);
  assert.strictEqual(r.start.character, [...'alpha '].length, 'after alpha + space');
  assert.strictEqual(r.end.character, [...'gamma 中'].length, 'after gamma + space + CJK');
  assert.strictEqual(a.length, 13);
  assert.ok(r.start.character <= a.length && r.end.character <= b.length);
});

test('POS14', 'documentSymbol ranges on CRLF text: selection inside range, characters within content', async () => {
  const crlf = FEATURES.replace(/\n/g, '\r\n');
  assert.ok(crlf.includes('\r\n'));
  const peer = spawnRealServer();
  try {
    const init = await peer.initialize({ enableDiagnostics: false });
    assert.ok(init.result);
    const uri = virtualUri('pos14.jde');
    await peer.open(uri, crlf, 1);
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 2);
    const r = await peer.waitResponse(2);
    assert.ok(!r.error);
    const svc = createToolkitService({});
    svc.setDocument({ uri, text: crlf, version: 1 });
    const expected = reference.documentSymbols(crlf, svc.documentSymbols({ uri }));
    assert.deepStrictEqual(r.result, expected);
    const t = reference.lineTable(crlf);
    const check = (node) => {
      const cmp = (a, b) => a.line - b.line || a.character - b.character;
      assert.ok(cmp(node.range.start, node.selectionRange.start) <= 0);
      assert.ok(cmp(node.selectionRange.end, node.range.end) <= 0);
      for (const p of [node.range.start, node.range.end, node.selectionRange.start, node.selectionRange.end]) {
        assert.ok(p.character <= t.lens[p.line], 'character ' + p.character + ' ≤ content length ' + t.lens[p.line] + ' on line ' + p.line);
      }
      node.children.forEach(check);
    };
    r.result.forEach(check);
    assert.ok(r.result.length > 0);
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1500)]);
  }
});

test('POS15', 'independent expectation via [...line].slice(0,c-1).reduce(cp.length) holds for many columns', () => {
  const lines = [
    'x = "😀😀" + bad', 'name = "中文字" + bad', 'x = "e\u0301" + bad', 'x = "\t" + bad',
    'x = "𝄞" + bad', '𠀀😀 hello 中 𝄞', '', 'plain ascii line'
  ];
  for (const line of lines) {
    const scalars = [...line];
    for (let c = 0; c <= scalars.length + 4; c++) {
      const expected = scalars.slice(0, Math.max(0, c - 1)).reduce((n, ch) => n + ch.length, 0);
      assert.strictEqual(positions.scalarColumnToUtf16(line, c), expected, JSON.stringify([line, c]));
      assert.strictEqual(positions.scalarColumnToUtf16(line, c), reference.scalarColumnToUtf16(line, c));
    }
  }
});

test('POS17', 'line-end and mid-surrogate positions are clamped / handled without crashing', async () => {
  const text = 'func helper() -> void:\n    return 0\n\nfunc main() -> void:\n    print("😀", helper)\n';
  const peer = spawnRealServer();
  try {
    const init = await peer.initialize({ enableDiagnostics: false });
    assert.ok(init.result);
    const uri = virtualUri('pos17.jde');
    await peer.open(uri, text, 1);
    const svc = createToolkitService({});
    svc.setDocument({ uri, text, version: 1 });
    const positionsToTry = [
      { line: 4, character: 12 }, // low surrogate inside the emoji pair
      { line: 4, character: 11 }, // high surrogate
      { line: 4, character: 13 }, // just after the emoji pair
      { line: 4, character: 23 }, // line end (EOL)
      { line: 4, character: 500 }, // beyond line content
      { line: 99, character: 30 }, // beyond last line
      { line: 0, character: 500 }
    ];
    let id = 300;
    for (const pos of positionsToTry) {
      const offset = reference.positionToOffset(text, pos);
      for (const method of ['textDocument/completion', 'textDocument/hover', 'textDocument/definition']) {
        const myId = id++;
        peer.request(method, { textDocument: { uri }, position: pos }, myId);
        const r = await peer.waitResponse(myId);
        assert.ok(!r.error, method + ' at ' + JSON.stringify(pos) + ': ' + JSON.stringify(r.error));
        let expected;
        if (method === 'textDocument/completion') expected = reference.completionItems(svc.completions({ uri, offset }));
        else if (method === 'textDocument/hover') expected = reference.hover(text, svc.hover({ uri, offset }));
        else expected = reference.definition(text, uri, svc.definition({ uri, offset }));
        assert.deepStrictEqual(r.result, expected, method + ' at ' + JSON.stringify(pos));
      }
    }
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 399);
    assert.ok(Array.isArray((await peer.waitResponse(399)).result), 'server alive after edge positions');
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1500)]);
  }
});

module.exports = { group: 'POS', title: 'Positions / Unicode', tests };
