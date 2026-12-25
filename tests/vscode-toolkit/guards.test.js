'use strict';

// T-VSC-GC01 / GC07 / GC03 / N07 — performance, pathological-input and
// truncation guards.

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const path = require('path');
const { scan } = require('../../src/vscode/scanner');
const { indexSymbols } = require('../../src/vscode/symbols');
const { getDocumentSymbols } = require('../../src/vscode/documentSymbols');
const { getFoldingRanges } = require('../../src/vscode/folding');
const { getDefinition } = require('../../src/vscode/definition');
const { getHoverInfo } = require('../../src/vscode/hover');
const { getCompletionContext, getCompletionCandidates } = require('../../src/vscode/completion');
const { formatDocument } = require('../../src/vscode/formatting');
const tables = require('../../src/vscode/tokenLists');

function typicalDocument(targetChars) {
  const parts = [];
  let i = 0;
  while (parts.join('').length < targetChars) {
    parts.push([
      '## Computes value number ' + i + '.',
      '## @param a: first value',
      '## @return: the sum',
      'func compute' + i + '(a: int, b: int) -> int:',
      '    var total: int = a + b',
      '    # intermediate note ' + i,
      '    var label: String = "value {total}"',
      '    return total',
      '',
      'class Model' + i + ':',
      '    var value: int = ' + (i % 100),
      '    signal changed(x: int)',
      '    func get() -> int:',
      '        return self.value',
      '    static func kind() -> String:',
      '        return "model"',
      '',
      ''
    ].join('\n'));
    i += 1;
  }
  return parts.join('');
}

test('GC01: a ~100KB typical document scans + indexes in under 500ms (hard CI bound)', (t) => {
  const text = typicalDocument(100000);
  assert.ok(text.length >= 100000 && text.length < 160000, 'fixture size: ' + text.length);
  const start = process.hrtime.bigint();
  const scanned = scan(text);
  const index = indexSymbols(text, scanned);
  const elapsedMs = Number(process.hrtime.bigint() - start) / 1e6;
  assert.equal(scanned.truncated, false);
  assert.equal(index.truncated, false);
  assert.ok(index.symbols.length > 100, 'meaningful symbol count: ' + index.symbols.length);
  assert.ok(elapsedMs < 500, 'scan+index of ~100KB must be < 500ms, took ' + elapsedMs.toFixed(1) + 'ms');
  if (typeof t.diagnostic === 'function') t.diagnostic('100KB scan+index: ' + elapsedMs.toFixed(2) + 'ms (soft target 20ms)');
  // Also exercise every lightweight query once on the big document (still quick).
  const t0 = Date.now();
  const at = text.length - 1;
  const ctx = getCompletionContext(text, scanned, at);
  getCompletionCandidates(ctx, index, tables);
  getHoverInfo(text, scanned, text.indexOf('compute1(') + 1, index);
  getDefinition(text, scanned, text.indexOf('compute1(') + 1, index);
  getDocumentSymbols(text, scanned);
  getFoldingRanges(text, scanned);
  formatDocument(text);
  assert.ok(Date.now() - t0 < 1500, 'all queries on the ~100KB doc stay fast');
});

test('GC07: pathological fixtures (deep interpolation, 100k lines, unclosed triple string over everything) terminate under 2s each', (t) => {
  const fixturesDir = path.join(__dirname, 'fixtures');
  const fixtureFiles = ['sample.jde', 'unclosed-triple.jde', 'deep-interpolation.jde', 'crlf-mixed.jde'];
  for (const f of fixtureFiles) assert.ok(fs.existsSync(path.join(fixturesDir, f)), 'fixture exists: ' + f);

  const cases = [
    ['deep-interpolation.jde (fixture)', fs.readFileSync(path.join(fixturesDir, 'deep-interpolation.jde'), 'utf8')],
    ['unclosed-triple.jde (fixture)', fs.readFileSync(path.join(fixturesDir, 'unclosed-triple.jde'), 'utf8')],
    ['100k lines', 'x\n'.repeat(100000)],
    ['unclosed triple wrapping whole file', '"""' + 'abcdefghij\n'.repeat(30000)],
    ['deep interpolation generated (2000 levels)', 'prompt("{ ' + '{'.repeat(2000) + 'x' + '}'.repeat(2000) + ' }")'],
    ['100k-line code-ish body', 'func main() -> void:\n' + '    print(1)\n'.repeat(40000)]
  ];

  for (const [label, text] of cases) {
    const start = Date.now();
    const scanned = scan(text);
    const index = indexSymbols(text, scanned);
    const ctx = getCompletionContext(text, scanned, Math.min(text.length, 40));
    getCompletionCandidates(ctx, index, tables);
    getHoverInfo(text, scanned, Math.min(text.length - 1, 20), index);
    getDefinition(text, scanned, Math.min(text.length - 1, 20), index);
    getDocumentSymbols(text, scanned);
    getFoldingRanges(text, scanned);
    formatDocument(text);
    const elapsed = Date.now() - start;
    assert.ok(elapsed < 2000, label + ': full pipeline must stay under 2s, took ' + elapsed + 'ms');
    if (typeof t.diagnostic === 'function') t.diagnostic(label + ': ' + elapsed + 'ms');
    // Results are bounded / clamped.
    assert.equal(scanned.mask.length, Math.min(text.length, 400000));
    for (const tok of scanned.tokens) assert.ok(tok.start >= 0 && tok.end <= scanned.mask.length);
    for (const span of [...scanned.strings, ...scanned.comments, ...scanned.docs, ...scanned.interpolations]) {
      assert.ok(span.start >= 0 && span.end <= scanned.mask.length);
    }
    for (const r of getFoldingRanges(text, scanned)) assert.ok(r.startLine >= 0 && r.endLine < text.split('\n').length);
  }
});

test('N07: binary noise and very long single lines terminate, clamp and never throw', () => {
  // binary-ish noise: NULs, control chars, lone surrogates, random punctuation
  let noise = '';
  let state = 22222;
  for (let i = 0; i < 30000; i++) {
    state = (state * 1103515245 + 12345) & 0x7fffffff;
    const kind = state % 6;
    if (kind === 0) noise += '\uD800';
    else if (kind === 1) noise += '\u0000';
    else if (kind === 2) noise += '\n';
    else noise += String.fromCharCode(33 + (state % 0x4fff));
  }
  assert.doesNotThrow(() => {
    const s = scan(noise);
    const idx = indexSymbols(noise, s);
    getDocumentSymbols(noise, s);
    getFoldingRanges(noise, s);
    formatDocument(noise);
    assert.equal(s.mask.length, noise.length);
    assert.ok(idx.symbols.length <= 5000);
  });

  // one very long line (~120KB)
  const longLine = ('alpha + beta - gamma * ' .repeat(5000)) + 'omega';
  assert.ok(longLine.length > 100000);
  const t0 = Date.now();
  const s = scan(longLine);
  const idx = indexSymbols(longLine, s);
  assert.ok(Date.now() - t0 < 2000);
  assert.equal(s.truncated, false);
  assert.equal(s.mask.length, longLine.length);
  assert.ok(s.tokens.length > 10000 && s.tokens.length < longLine.length);
  assert.equal(idx.symbols.length, 0);
  assert.doesNotThrow(() => getFoldingRanges(longLine, s));
  assert.doesNotThrow(() => getDocumentSymbols(longLine, s));

  // A single huge identifier / comment / number literal stays a single token.
  assert.equal(scan('a'.repeat(50000)).tokens.length, 1);
  assert.equal(scan('#' + 'x'.repeat(50000)).tokens.length, 1);
  assert.equal(scan('1'.repeat(50000)).tokens[0].type, 'number');
});

test('GC03: symbol and folding truncation caps are enforced', () => {
  const manyFuncs = Array.from({ length: 40 }, (_, i) => 'func f' + i + '() -> void:\n    pass').join('\n') + '\n';
  const scanned = scan(manyFuncs);
  const limited = indexSymbols(manyFuncs, scanned, { maxSymbols: 7 });
  assert.equal(limited.symbols.length, 7);
  assert.equal(limited.truncated, true);
  const foldAll = getFoldingRanges(manyFuncs, scanned);
  assert.ok(foldAll.length >= 40);
  const foldLimited = getFoldingRanges(manyFuncs, scanned, { maxRanges: 3 });
  assert.equal(foldLimited.length, 3);
  assert.deepEqual(foldLimited.map((r) => r.startLine), [0, 2, 4]);
  // analysis outputs are always bounded by the configured limits
  assert.ok(limited.symbols.length <= 7);
  assert.ok(foldLimited.length <= 3);
});
