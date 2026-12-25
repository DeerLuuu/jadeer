'use strict';

// T-VSC-P10 / T-VSC-N01 (safe formatting: three operations only).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { formatDocument, formatRange } = require('../../src/vscode/formatting');

function applyEdits(text, edits) {
  let out = text;
  const sorted = edits.slice().sort((a, b) => b.start - a.start || b.end - a.end);
  for (const e of sorted) out = out.slice(0, e.start) + e.newText + out.slice(e.end);
  return out;
}

function assertEditsValid(text, edits) {
  for (let i = 0; i < edits.length; i++) {
    const e = edits[i];
    assert.equal(typeof e.start, 'number');
    assert.equal(typeof e.end, 'number');
    assert.equal(typeof e.newText, 'string');
    assert.ok(e.start >= 0 && e.end >= e.start && e.end <= text.length, 'edit bounds ' + JSON.stringify(e));
    if (i > 0) {
      assert.ok(edits[i - 1].end <= e.start, 'edits ascending & non-overlapping: ' + JSON.stringify(edits[i - 1]) + ' vs ' + JSON.stringify(e));
      assert.ok(edits[i - 1].start <= e.start, 'edits sorted');
    }
  }
}

test('P10: trims trailing spaces/tabs, but skips lines whose removed span overlaps a string region', () => {
  const src = 'var a: int = 1   \nvar b: String = "x y  "\t\nvar c: int = 2\t \n';
  const edits = formatDocument(src, { ensureFinalNewline: false });
  assertEditsValid(src, edits);
  const out = applyEdits(src, edits);
  assert.equal(out, 'var a: int = 1\nvar b: String = "x y  "\nvar c: int = 2\n');
  // The string's interior spaces before the closing quote are untouched.
  assert.ok(out.includes('"x y  "'));
});

test('P10: trailing whitespace inside a multiline triple string is protected; code lines around it are still trimmed', () => {
  const src = [
    'var s: String = """  ',
    'inside   ',
    '\tinside tab   ',
    '"""   ',
    'var x: int = 1   ',
    ''
  ].join('\n');
  const edits = formatDocument(src, { ensureFinalNewline: false });
  assertEditsValid(src, edits);
  const out = applyEdits(src, edits);
  const lines = out.split('\n');
  assert.equal(lines[0], 'var s: String = """  ', 'opening line ends inside the string literal → its trailing spaces are string content');
  assert.equal(lines[1], 'inside   ', 'string content line stays untouched');
  assert.equal(lines[2], '\tinside tab   ', 'leading tab + trailing spaces inside string stay untouched');
  assert.equal(lines[3], '"""', 'line after the closing delimiter is trimmed');
  assert.equal(lines[4], 'var x: int = 1');
});

test('P10: leading tabs are expanded to tabSize spaces when not inside a string', () => {
  const src = 'func f() -> void:\n\tvar a: int = 1\n\t\tvar b: int = 2\n \tvar c: int = 3\nvar s: String = """\n\ttabbed string line\n"""\n';
  const edits = formatDocument(src, { tabSize: 4, ensureFinalNewline: false });
  assertEditsValid(src, edits);
  const out = applyEdits(src, edits);
  assert.equal(out, [
    'func f() -> void:',
    '    var a: int = 1',
    '        var b: int = 2',
    '     var c: int = 3',
    'var s: String = """',
    '\ttabbed string line',
    '"""',
    ''
  ].join('\n'));
  // custom tabSize
  const out2 = applyEdits('func f() -> void:\n\tpass\n', formatDocument('func f() -> void:\n\tpass\n', { tabSize: 2 }));
  assert.equal(out2, 'func f() -> void:\n  pass\n');
});

test('P10: final newline — append when missing, collapse multiple trailing newlines, choose the file EOL', () => {
  // append LF
  const a = formatDocument('var x: int = 1');
  assertEditsValid('var x: int = 1', a);
  assert.equal(applyEdits('var x: int = 1', a), 'var x: int = 1\n');

  // collapse
  const b = 'var x: int = 1\n\n\n';
  const be = formatDocument(b);
  assertEditsValid(b, be);
  assert.equal(applyEdits(b, be), 'var x: int = 1\n');

  // already one newline → no edits
  assert.deepEqual(formatDocument('var x: int = 1\n'), []);

  // CRLF file → appended EOL is CRLF
  const c = 'var x: int = 1\r\nvar y: int = 2';
  const ce = formatDocument(c);
  assertEditsValid(c, ce);
  assert.equal(applyEdits(c, ce), 'var x: int = 1\r\nvar y: int = 2\r\n');

  // CRLF file with redundant trailing newlines → collapsed to one CRLF
  const d = 'var x: int = 1\r\n\r\n\r\n';
  const de = formatDocument(d);
  assert.equal(applyEdits(d, de), 'var x: int = 1\r\n');

  // trailing-whitespace-only last line: after trimming, exactly one newline remains
  assert.equal(applyEdits('var x: int = 1\n   ', formatDocument('var x: int = 1\n   ')), 'var x: int = 1\n');
  assert.equal(applyEdits('var x: int = 1   ', formatDocument('var x: int = 1   ')), 'var x: int = 1\n');

  // empty / whitespace-only documents are left untouched (N01)
  assert.deepEqual(formatDocument(''), []);
  assert.deepEqual(formatDocument('   '), []);
  assert.deepEqual(formatDocument('  \n\t\n'), []);
});

test('P10: options switch operations off; edits are ascending/non-overlapping and formatting is idempotent', () => {
  const src = 'func main() -> void:   \n\tvar x: int = 1\t \n\n\n';
  const all = formatDocument(src);
  assertEditsValid(src, all);
  const once = applyEdits(src, all);
  assert.equal(once, 'func main() -> void:\n    var x: int = 1\n');
  // Second run: zero edits (idempotent).
  assert.deepEqual(formatDocument(once), []);
  assert.deepEqual(formatRange(once, { start: { line: 0, character: 0 }, end: { line: 5, character: 0 } }), []);

  // Each operation can be disabled individually.
  assert.deepEqual(formatDocument('var x: int = 1   \n', { trimTrailingWhitespace: false }), []);
  assert.deepEqual(formatDocument('func f() -> void:\n\tpass\n', { normalizeTabs: false }), []);
  assert.deepEqual(formatDocument('var x: int = 1', { ensureFinalNewline: false }), []);
  // tabSize option does not enable anything else; only the three frozen operations exist
  const noop = formatDocument('func f() -> void:\nvar y:int=1\n', {});
  assert.deepEqual(noop, []);
});

test('P10: formatRange only touches intersecting lines and never the final newline', () => {
  const src = 'var a: int = 1   \n\tvar b: int = 2   \n\tvar c: int = 3   ';
  const range = { start: { line: 1, character: 0 }, end: { line: 1, character: 5 } };
  const edits = formatRange(src, range, { tabSize: 4 });
  assertEditsValid(src, edits);
  assert.equal(edits.length, 1);
  const out = applyEdits(src, edits);
  assert.equal(out, 'var a: int = 1   \n    var b: int = 2\n\tvar c: int = 3   ');
  // line numbers given as startLine/endLine also accepted
  const edits2 = formatRange(src, { startLine: 0, endLine: 0 });
  assert.equal(edits2.length, 1);
  assert.equal(applyEdits(src, edits2), 'var a: int = 1\n\tvar b: int = 2   \n\tvar c: int = 3   ');
  // range outside the document → no edits
  assert.deepEqual(formatRange(src, { start: { line: 10, character: 0 }, end: { line: 20, character: 0 } }), []);
  // no changes → empty array
  assert.deepEqual(formatRange('var x: int = 1\nvar y: int = 2\n', { start: { line: 0, character: 0 }, end: { line: 2, character: 0 } }), []);
  // whitespace-only line inside the range is cleaned like in document formatting
  assert.equal(applyEdits('a\n   \nb\n', formatRange('a\n   \nb\n', { start: { line: 1, character: 0 }, end: { line: 1, character: 3 } })), 'a\n\nb\n');
});

test('P10: edits reference original offsets even with CRLF and tabs (apply yields the same result as sequential operations)', () => {
  const src = 'func f() -> void:  \r\n\tvar a: int = 1  \r\n\r\n\r\n';
  const edits = formatDocument(src, { tabSize: 4 });
  assertEditsValid(src, edits);
  const once = applyEdits(src, edits);
  assert.equal(once, 'func f() -> void:\r\n    var a: int = 1\r\n');
  assert.deepEqual(formatDocument(once, { tabSize: 4 }), []);
});

test('N01: empty/whitespace documents and malformed inputs fail soft (no throw, empty or trivially-normalized output)', () => {
  for (const text of ['', '\n', '\n\n\n', '   ', '   \n\t\n']) {
    assert.doesNotThrow(() => formatDocument(text));
    for (const e of formatDocument(text)) {
      assert.equal(typeof e.newText, 'string');
      assert.ok(e.start <= e.end && e.end <= text.length);
    }
  }
  assert.deepEqual(formatDocument(''), []);
  assert.deepEqual(formatRange('', { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } }), []);
  assert.deepEqual(formatRange('var x: int = 1', null), []);
  assert.deepEqual(formatRange('var x: int = 1', {}), []);
  assert.throws(() => formatDocument(5), TypeError);
  assert.throws(() => formatDocument('x', 'bad-options'), TypeError);
  assert.throws(() => formatRange(5, {}, {}), TypeError);
  assert.doesNotThrow(() => formatDocument('x', { tabSize: NaN }));
  assert.doesNotThrow(() => formatDocument('x', { tabSize: -3 }));
});
