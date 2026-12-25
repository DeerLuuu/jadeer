'use strict';

// POS01–POS17: pure position / Unicode conversion tests for lsp/positions.js.
// Expected values are derived from the §5 algorithm or from literal native
// output tables in the contract — never from `nativeColumn - 1`.

const test = require('node:test');
const assert = require('node:assert/strict');

const pos = require('../positions');

function referenceUtf16ForScalarColumn(line, column1) {
  if (column1 <= 1) return 0;
  return [...line].slice(0, column1 - 1).reduce((n, ch) => n + ch.length, 0);
}

test('POS01 ASCII: position ↔ offset round-trips for every in-line position (LF)', () => {
  const text = 'abc\ndef\nghi';
  assert.equal(pos.lineCount(text), 3);
  for (let line = 0; line < 3; line++) {
    for (let ch = 0; ch <= 3; ch++) {
      const off = pos.positionToOffset(text, { line, character: ch });
      assert.equal(off, line * 4 + ch);
      assert.deepEqual(pos.offsetToPosition(text, off), { line, character: ch });
    }
  }
  // End-of-file offset maps to the last position.
  assert.deepEqual(pos.offsetToPosition(text, text.length), { line: 2, character: 3 });
  // Offsets inside the '\n' clamp to the previous line's content end.
  assert.deepEqual(pos.offsetToPosition(text, 3), { line: 0, character: 3 });
  assert.deepEqual(pos.offsetToPosition(text, 7), { line: 1, character: 3 });
  // Any document-like object with .text is accepted.
  const doc = { text };
  assert.equal(pos.positionToOffset(doc, { line: 1, character: 2 }), 6);
  assert.deepEqual(pos.offsetToPosition(doc, 6), { line: 1, character: 2 });
  assert.equal(pos.lineContentAt(doc, 1), 'def');
});

test('POS02 CRLF: \\r belongs to the terminator, never to line content', () => {
  const text = 'ab\r\ncd\r\nef';
  const idx = pos.getLineIndex(text);
  assert.deepEqual(idx.contentLengths, [2, 2, 2]);
  assert.equal(idx.lineCount, 3);
  // Offsets pointing at '\r' or '\n' clamp to the content end of that line.
  for (const o of [2, 3]) assert.deepEqual(pos.offsetToPosition(text, o), { line: 0, character: 2 });
  assert.deepEqual(pos.offsetToPosition(text, 4), { line: 1, character: 0 });
  assert.deepEqual(pos.offsetToPosition(text, 5), { line: 1, character: 1 });
  assert.deepEqual(pos.offsetToPosition(text, 6), { line: 1, character: 2 });
  assert.deepEqual(pos.offsetToPosition(text, 8), { line: 2, character: 0 });
  assert.deepEqual(pos.offsetToPosition(text, 10), { line: 2, character: 2 });
  // Overlong characters clamp to content length, not past the '\r'.
  assert.equal(pos.positionToOffset(text, { line: 0, character: 99 }), 2);
  assert.equal(pos.positionToOffset(text, { line: 1, character: 99 }), 6);
  assert.equal(pos.positionToOffset(text, { line: 1, character: 1 }), 5);
  // A position never lands *inside* a line terminator: the clamped character
  // equals the line content length (which is at most the terminator's start).
  for (let line = 0; line < 3; line++) {
    const s = pos.positionToOffset(text, { line, character: 1000 });
    const p = pos.offsetToPosition(text, s);
    assert.equal(p.line, line);
    assert.equal(p.character, 2);
    assert.equal(pos.positionToOffset(text, p), s);
    assert.ok(p.character <= pos.lineContentLength(text, line));
  }
  // Line content helper strips the '\r'.
  assert.equal(pos.lineContentAt(text, 0), 'ab');
  assert.equal(pos.lineContentAt(text, 2), 'ef');
});

test('POS03 LF, trailing newline and empty document', () => {
  assert.equal(pos.lineCount(''), 1);
  assert.equal(pos.lineCount('a'), 1);
  assert.equal(pos.lineCount('a\n'), 2);
  assert.equal(pos.lineCount('a\n\nb'), 3);
  assert.deepEqual(pos.offsetToPosition('', 0), { line: 0, character: 0 });
  assert.deepEqual(pos.offsetToPosition('', 123), { line: 0, character: 0 });
  assert.equal(pos.positionToOffset('', { line: 0, character: 9 }), 0);
  assert.equal(pos.positionToOffset('', { line: 9, character: 9 }), 0);
  // 'a\n\nb' → lines 'a', '', 'b'
  assert.deepEqual(pos.offsetToPosition('a\n\nb', 2), { line: 1, character: 0 });
  assert.deepEqual(pos.offsetToPosition('a\n\nb', 3), { line: 2, character: 0 });
  // 'ab\n' produces a final empty line.
  assert.deepEqual(pos.offsetToPosition('ab\n', 3), { line: 1, character: 0 });
  assert.equal(pos.lineContentLength('ab\n', 1), 0);
  // Line out of range clamps to the last line.
  assert.equal(pos.positionToOffset('ab\n', { line: 99, character: 1 }), 3);
  assert.deepEqual(pos.offsetToPosition('ab\n', 99), { line: 1, character: 0 });
});

test('POS04 isolated \\r is not a newline (content), a trailing lone \\r is content too', () => {
  const text = 'a\rb\nc';
  assert.equal(pos.lineCount(text), 2);
  assert.equal(pos.lineContentAt(text, 0), 'a\rb');
  assert.deepEqual(pos.offsetToPosition(text, 2), { line: 0, character: 2 });
  assert.equal(pos.positionToOffset(text, { line: 0, character: 3 }), 3);
  assert.deepEqual(pos.offsetToPosition(text, 4), { line: 1, character: 0 });
  // trailing lone '\r' at EOF (no following '\n') counts as content
  assert.equal(pos.lineContentAt('ab\r', 0), 'ab\r');
  assert.deepEqual(pos.offsetToPosition('ab\r', 3), { line: 0, character: 3 });
  // 'ab\r\n': offset 3 is the '\n' (still line 0, clamped to content end); offset 4 starts line 1.
  assert.deepEqual(pos.offsetToPosition('ab\r\n', 3), { line: 0, character: 2 });
  assert.deepEqual(pos.offsetToPosition('ab\r\n', 4), { line: 1, character: 0 });
  assert.deepEqual(pos.getLineIndex('ab\r\n').contentLengths, [2, 0]);
});

test('POS05 emoji: native 2:16–2:30 → LSP (1,16)–(1,30); slice is undefined_name (not 15..29)', () => {
  const line = '    print("😀", undefined_name)';
  const text = 'func main() -> void:\n' + line + '\n';
  const range = pos.nativeSpanToRange(text, { startLine: 2, startColumn: 16, endLine: 2, endColumn: 30 });
  assert.deepEqual(range, { start: { line: 1, character: 16 }, end: { line: 1, character: 30 } });
  assert.equal(line.slice(range.start.character, range.end.character), 'undefined_name');
  // The naive `column - 1` mapping is demonstrably wrong here.
  assert.notEqual(line.slice(15, 29), 'undefined_name');
  // independent scalar reference agrees
  assert.equal(referenceUtf16ForScalarColumn(line, 16), 16);
  assert.equal(referenceUtf16ForScalarColumn(line, 30), 30);
});

test('POS06 multiple astral scalars: each astral adds +1 UTF-16 unit over scalar column − 1', () => {
  const cases = [
    { line: 'x = "😀😀" + bad', token: 'bad' },
    { line: 'x = "𝄞" + bad', token: 'bad' }, // U+1D11E
    { line: 'x = "𠀀" + bad', token: 'bad' }, // CJK extension B, U+20000
    { line: 'a😀b𝄞c𠀀d + bad', token: 'bad' }
  ];
  for (const { line, token } of cases) {
    const idx = line.indexOf(token);
    assert.ok(idx > 0);
    const before = line.slice(0, idx);
    const scalarsBefore = [...before].length;
    const astralCount = [...before].filter((ch) => ch.length === 2).length;
    assert.ok(astralCount >= 1, 'test line must contain an astral scalar');
    assert.equal(idx, scalarsBefore + astralCount);
    // native startColumn is 1-based scalar column of the token start.
    const startColumn = scalarsBefore + 1;
    const range = pos.nativeSpanToRange(line, { startLine: 1, startColumn, endLine: 1, endColumn: startColumn + token.length });
    assert.deepEqual(range.start, { line: 0, character: idx });
    assert.deepEqual(range.end, { line: 0, character: idx + token.length });
    assert.equal(line.slice(range.start.character, range.end.character), token);
    assert.equal(referenceUtf16ForScalarColumn(line, startColumn), idx);
    // astral +1 correction actually applies
    assert.equal(idx, startColumn - 1 + astralCount);
  }
});

test('POS07 CJK BMP: scalar column − 1 equals UTF-16 character', () => {
  const line = 'name = "中文字" + bad';
  const idx = line.indexOf('bad');
  const before = line.slice(0, idx);
  const scalarsBefore = [...before].length;
  assert.equal(idx, scalarsBefore);
  const startColumn = scalarsBefore + 1;
  const range = pos.nativeSpanToRange(line, { startLine: 1, startColumn, endLine: 1, endColumn: startColumn + 3 });
  assert.deepEqual(range.start, { line: 0, character: idx });
  assert.equal(line.slice(range.start.character, range.end.character), 'bad');
  assert.equal(referenceUtf16ForScalarColumn(line, startColumn), idx);
});

test('POS08 combining characters are counted as separate scalars (no grapheme merging)', () => {
  const line = 'x = "e\u0301" + bad';
  const idx = line.indexOf('bad');
  const scalarsBefore = [...line.slice(0, idx)].length;
  assert.equal(idx, scalarsBefore, 'e + combining accent = 2 scalars = 2 UTF-16 units');
  const startColumn = scalarsBefore + 1;
  const range = pos.nativeSpanToRange(line, { startLine: 1, startColumn, endLine: 1, endColumn: startColumn + 3 });
  assert.deepEqual(range.start, { line: 0, character: idx });
  assert.equal(line.slice(range.start.character, range.end.character), 'bad');
});

test('POS09 Tab counts as one scalar / one UTF-16 unit (not display width)', () => {
  const line = 'x = "\t" + bad';
  const idx = line.indexOf('bad');
  const startColumn = [...line.slice(0, idx)].length + 1;
  assert.equal(startColumn - 1, idx);
  const range = pos.nativeSpanToRange(line, { startLine: 1, startColumn, endLine: 1, endColumn: startColumn + 3 });
  assert.deepEqual(range.start, { line: 0, character: idx });
  assert.equal(line.slice(range.start.character, range.end.character), 'bad');
  assert.equal(pos.scalarColumnToUtf16('\tBad', 2), 1);
});

test('POS10 bounds: out-of-range lines/columns clamp; reversed spans collapse to zero width at start', () => {
  const text = 'first\nsecond\nthird';
  // startLine beyond lineCount clamps to last line; column beyond content clamps to line end.
  let r = pos.nativeSpanToRange(text, { startLine: 99, startColumn: 1, endLine: 99, endColumn: 999 });
  assert.deepEqual(r, { start: { line: 2, character: 0 }, end: { line: 2, character: 5 } });
  // end line before start line → zero width at start.
  r = pos.nativeSpanToRange(text, { startLine: 2, startColumn: 4, endLine: 1, endColumn: 2 });
  assert.deepEqual(r, { start: { line: 1, character: 3 }, end: { line: 1, character: 3 } });
  // reversed columns on the same line → zero width at start.
  r = pos.nativeSpanToRange(text, { startLine: 2, startColumn: 5, endLine: 2, endColumn: 2 });
  assert.deepEqual(r, { start: { line: 1, character: 4 }, end: { line: 1, character: 4 } });
  // zero-width span is NOT expanded to one character.
  r = pos.nativeSpanToRange(text, { startLine: 2, startColumn: 3, endLine: 2, endColumn: 3 });
  assert.deepEqual(r, { start: { line: 1, character: 2 }, end: { line: 1, character: 2 } });
  // column 0 / negative clamps to column 0.
  r = pos.nativeSpanToRange(text, { startLine: 1, startColumn: 0, endLine: 1, endColumn: 3 });
  assert.deepEqual(r, { start: { line: 0, character: 0 }, end: { line: 0, character: 2 } });
  // All produced ranges are valid (start <= end, lines in range, chars within line content).
  for (const span of [
    { startLine: 0, startColumn: 0, endLine: -5, endColumn: -1 },
    { startLine: 1.7, startColumn: 2, endLine: 2, endColumn: 2 },
    { startLine: 3, startColumn: 1, endLine: 3, endColumn: 1 }
  ]) {
    const range = pos.nativeSpanToRange(text, span);
    assert.ok(range.start.line >= 0 && range.end.line < pos.lineCount(text));
    assert.ok(range.start.line < range.end.line || (range.start.line === range.end.line && range.start.character <= range.end.character));
    for (const p of [range.start, range.end]) {
      assert.ok(p.character <= pos.lineContentLength(text, p.line));
    }
  }
});

test('POS11 endColumn == scalar count + 1 lands exactly on the line content end (no \\r/\\n)', () => {
  const lf = 'ab😀cd';
  const scalars = [...lf].length; // 5
  let r = pos.nativeSpanToRange(lf, { startLine: 1, startColumn: 1, endLine: 1, endColumn: scalars + 1 });
  assert.deepEqual(r.end, { line: 0, character: lf.length });
  assert.equal(r.end.character, 6);
  const crlfText = 'ab😀cd\r\nnext\r\n';
  r = pos.nativeSpanToRange(crlfText, { startLine: 1, startColumn: 1, endLine: 1, endColumn: scalars + 1 });
  assert.deepEqual(r, { start: { line: 0, character: 0 }, end: { line: 0, character: 6 } });
  assert.equal(crlfText.slice(r.start.character, r.end.character), 'ab😀cd');
  assert.equal(r.end.character, 6, 'end character equals the UTF-16 content length');
  assert.ok(!crlfText.slice(r.start.character, r.end.character).includes('\r'));
  // one past the line end clamps to the same content end (never past '\r').
  r = pos.nativeSpanToRange(crlfText, { startLine: 1, startColumn: 1, endLine: 1, endColumn: 999 });
  assert.deepEqual(r.end, { line: 0, character: 6 });
});

test('POS12 cross-line span keeps both lines and converts each independently', () => {
  const text = 'aa\nbbbb\ncc';
  const r = pos.nativeSpanToRange(text, { startLine: 1, startColumn: 2, endLine: 2, endColumn: 3 });
  assert.deepEqual(r, { start: { line: 0, character: 1 }, end: { line: 1, character: 2 } });
  // Astral on the end line: line 2 = '😀xyz' → column 3 = after emoji + x → 3 UTF-16 units.
  const t2 = 'first\n😀xyz\n';
  const r2 = pos.nativeSpanToRange(t2, { startLine: 1, startColumn: 1, endLine: 2, endColumn: 3 });
  assert.deepEqual(r2, { start: { line: 0, character: 0 }, end: { line: 1, character: 3 } });
  assert.equal(t2.split('\n')[1].slice(0, r2.end.character), '😀x');
});

test('POS15 scalarColumnToUtf16 equals an independent [...line].slice reduction for many columns', () => {
  const lines = [
    'plain ascii text',
    '中文 + mixed ASCII',
    '😀😀😀',
    'a𝄞b😀c𠀀d',
    'e\u0301 combining',
    '\t\tTabbed\t',
    ''
  ];
  for (const line of lines) {
    const scalars = [...line].length;
    for (let c = 0; c <= scalars + 3; c++) {
      const expected = referenceUtf16ForScalarColumn(line, c);
      const actual = pos.scalarColumnToUtf16(line, c);
      assert.equal(actual, expected, JSON.stringify(line) + ' column ' + c);
      assert.ok(actual >= 0 && actual <= line.length);
    }
  }
  // Sanity: astral lines are where naive c-1 differs.
  assert.equal(pos.scalarColumnToUtf16('😀bad', 2), 2);
  assert.notEqual(pos.scalarColumnToUtf16('😀bad', 2), 2 - 1);
});

test('POS16 native output table (literal spans) maps to the frozen LSP ranges', () => {
  // sema_undefined.jde: native span 2:11–2:25
  let text = 'func main() -> void:\n    print(undefined_name)\n';
  assert.deepEqual(
    pos.nativeSpanToRange(text, { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 }),
    { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } }
  );
  // emoji fixture: native span 2:16–2:30
  text = 'func main() -> void:\n    print("😀", undefined_name)\n';
  assert.deepEqual(
    pos.nativeSpanToRange(text, { startLine: 2, startColumn: 16, endLine: 2, endColumn: 30 }),
    { start: { line: 1, character: 16 }, end: { line: 1, character: 30 } }
  );
  // project lib.util: `    return missing_var` native span 2:12–2:23
  text = 'func helper() -> int:\n    return missing_var\n';
  assert.deepEqual(
    pos.nativeSpanToRange(text, { startLine: 2, startColumn: 12, endLine: 2, endColumn: 23 }),
    { start: { line: 1, character: 11 }, end: { line: 1, character: 22 } }
  );
  // CRLF file, line 2: native span 2:11–2:25
  text = 'func main() -> void:\r\n    print(undefined_name)\r\n';
  assert.deepEqual(
    pos.nativeSpanToRange(text, { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 }),
    { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } }
  );
});

test('fallbackRange: 0:0–0:1 when the first line has content, else zero width', () => {
  assert.deepEqual(pos.fallbackRange('non-empty first line\nsecond'), { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } });
  assert.deepEqual(pos.fallbackRange('😀x'), { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } });
  assert.deepEqual(pos.fallbackRange(''), { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } });
  assert.deepEqual(pos.fallbackRange('\nsecond'), { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } });
  assert.deepEqual(pos.fallbackRange('\r\nsecond'), { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } });
});

test('POS17 bounds & surrogate-middle positions do not crash and follow the UTF-16 model', () => {
  const text = 'a😀b';
  // Native columns of 'b' (scalar 3) → UTF-16 3 (a=1, emoji=2).
  const r = pos.nativeSpanToRange(text, { startLine: 1, startColumn: 3, endLine: 1, endColumn: 4 });
  assert.deepEqual(r, { start: { line: 0, character: 3 }, end: { line: 0, character: 4 } });
  assert.equal(text.slice(3, 4), 'b');
  // A character in the middle of the surrogate pair is allowed by the UTF-16 model.
  assert.equal(pos.positionToOffset(text, { line: 0, character: 1 }), 1);
  assert.equal(pos.positionToOffset(text, { line: 0, character: 2 }), 2);
  assert.deepEqual(pos.offsetToPosition(text, 1), { line: 0, character: 1 });
  assert.deepEqual(pos.offsetToPosition(text, 2), { line: 0, character: 2 });
  // Huge positions clamp.
  assert.equal(pos.positionToOffset(text, { line: 999999, character: 999999 }), text.length);
  // Negative/NaN offsets clamp to the document start; huge offsets to the end.
  assert.deepEqual(pos.offsetToPosition(text, -100), { line: 0, character: 0 });
  assert.deepEqual(pos.offsetToPosition(text, Number.NaN), { line: 0, character: 0 });
  assert.deepEqual(pos.offsetToPosition(text, 10 ** 12), { line: 0, character: text.length });
  // A line-end position round-trips.
  assert.equal(pos.offsetToPosition(text, pos.positionToOffset(text, { line: 0, character: text.length })).character, text.length);
});
