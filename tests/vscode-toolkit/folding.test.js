'use strict';

// T-VSC-P09 / T-VSC-GC03 (folding ranges).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { scan } = require('../../src/vscode/scanner');
const { getFoldingRanges, MAX_FOLDING_RANGES } = require('../../src/vscode/folding');

function hasRange(ranges, startLine, endLine, kind) {
  return ranges.some((r) => r.startLine === startLine && r.endLine === endLine && r.kind === kind);
}

test('P09: indentation blocks (nested, blank lines ignored, header line included)', () => {
  const src = [
    'func main() -> void:',
    '    if true:',
    '        print(1)',
    '    else:',
    '        print(2)',
    '',
    '',
    '    print(3)',
    '',
    'func next() -> void:',
    '    pass',
    ''
  ].join('\n');
  const r = getFoldingRanges(src, scan(src));
  assert.ok(hasRange(r, 0, 7, null), 'outer function region spans to last indented line, ignoring blanks');
  assert.ok(hasRange(r, 1, 2, null), 'if block');
  assert.ok(hasRange(r, 3, 4, null), 'else block');
  assert.ok(hasRange(r, 9, 10, null), 'second function');
  for (const x of r) {
    assert.ok(x.endLine > x.startLine, 'folding ranges cover at least two lines: ' + JSON.stringify(x));
    assert.ok(x.startLine >= 0 && x.endLine < src.split('\n').length);
    assert.ok(x.kind === null || x.kind === 'comment' || x.kind === 'imports');
  }
  // sorted by startLine
  for (let i = 1; i < r.length; i++) assert.ok(r[i - 1].startLine <= r[i].startLine);
});

test('P09: tabs count as 4 columns and CRLF is handled', () => {
  const src = 'func f() -> void:\r\n\tprint(1)\r\n\t\tprint(2)\r\n\tprint(3)\r\nvar x: int = 0\r\n';
  const r = getFoldingRanges(src, scan(src));
  assert.ok(hasRange(r, 0, 3, null), 'tab-indented function body');
  assert.ok(hasRange(r, 1, 2, null), 'nested tab block');
  assert.ok(!r.some((x) => x.startLine === 4));
});

test('P09: comment blocks (>=2 consecutive comment/doc lines), including mixed doc + line comments', () => {
  const src = [
    '## doc one',
    '## doc two',
    '# plain',
    'var a: int = 1',
    '',
    '# single line only',
    '',
    '## c1',
    'var b: int = 2',
    '## c2',
    '',
    ''
  ].join('\n');
  const r = getFoldingRanges(src, scan(src));
  assert.ok(hasRange(r, 0, 2, 'comment'), 'doc + comment block');
  assert.ok(!r.some((x) => x.startLine === 5 && x.kind === 'comment'), 'single comment line produces no comment range');
  assert.ok(!r.some((x) => x.startLine === 7 && x.kind === 'comment'), 'non-consecutive comment lines do not merge');
  assert.ok(!r.some((x) => x.startLine === 9 && x.kind === 'comment'));
});

test('P09: multiline triple-quoted strings produce a null-kind region; single-line strings do not', () => {
  const src = 'var a: String = "one line"\nvar s: String = """\nfirst\n  second\n"""\nvar b: int = 2\nvar t: String = \'\'\'\nmulti\nline\n\'\'\'\n';
  const r = getFoldingRanges(src, scan(src));
  assert.ok(hasRange(r, 1, 4, null), 'triple double-quoted string');
  assert.ok(hasRange(r, 6, 9, null), 'triple single-quoted string');
  assert.ok(!r.some((x) => x.startLine === 0 && x.endLine === 0));
  // unterminated triple string still yields a clamped range
  const unclosed = 'var s: String = """\nabc\ndef\n';
  const ru = getFoldingRanges(unclosed, scan(unclosed));
  assert.ok(hasRange(ru, 0, 2, null), 'unclosed triple string clamps to the last content line: ' + JSON.stringify(ru));
});

test('P09: import groups (>=2 consecutive import lines) get kind imports', () => {
  const src = [
    'from std.fs import read_text',
    'from std.env import args',
    'from std.async import spawn',
    'import os',
    '',
    'from utils import helper',
    '',
    'import single',
    'var x: int = 1',
    'import a',
    'import b',
    ''
  ].join('\n');
  const r = getFoldingRanges(src, scan(src));
  assert.ok(hasRange(r, 0, 3, 'imports'), 'four consecutive import/from lines');
  assert.ok(!r.some((x) => x.kind === 'imports' && x.startLine === 5), 'single from-import is not a group');
  assert.ok(!r.some((x) => x.kind === 'imports' && x.startLine === 7), 'single import is not a group');
  assert.ok(hasRange(r, 9, 10, 'imports'));
  // Import-looking text inside comments or strings is ignored.
  const decoy = '# import a\n# import b\nvar s: String = "import a\\nimport b"\n';
  const rd = getFoldingRanges(decoy, scan(decoy));
  assert.ok(!rd.some((x) => x.kind === 'imports'), 'decoy imports in comments/strings do not count');
});

test('P09: bounds / maxRanges truncation / malformed input', () => {
  assert.deepEqual(getFoldingRanges('', scan('')), []);
  assert.deepEqual(getFoldingRanges('   \n\t\n', scan('   \n\t\n')), []);
  assert.deepEqual(getFoldingRanges('var x: int = 1\n', scan('var x: int = 1\n')), []);

  const blocks = Array.from({ length: 12 }, (_, i) => 'func f' + i + '() -> void:\n    pass').join('\n') + '\n';
  const all = getFoldingRanges(blocks, scan(blocks));
  assert.equal(all.length, 12);
  const limited = getFoldingRanges(blocks, scan(blocks), { maxRanges: 5 });
  assert.equal(limited.length, 5);
  assert.deepEqual(limited.map((r) => r.startLine), [0, 2, 4, 6, 8]);
  assert.deepEqual(getFoldingRanges(blocks, scan(blocks), { maxRanges: 0 }), []);
  assert.equal(MAX_FOLDING_RANGES, 5000);

  assert.throws(() => getFoldingRanges(123, null), TypeError);
  assert.throws(() => getFoldingRanges('x', null, { maxRanges: 'many' }), TypeError);
  assert.doesNotThrow(() => getFoldingRanges('func f() -> void:\n    pass\n', { bogus: true }));
  // No duplicate startLine survives the union/dedupe step.
  const starts = all.map((r) => r.startLine);
  assert.equal(new Set(starts).size, starts.length);
});
