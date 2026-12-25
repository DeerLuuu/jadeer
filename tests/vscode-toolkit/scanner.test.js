'use strict';

// T-VSC-P03 / T-VSC-N02 / T-VSC-N07 / T-VSC-GC07 (scanner).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { scan, scanTokenAt, isCode, isCodeAtCursor, MAX_SCAN_CHARS } = require('../../src/vscode/scanner');

function positionOf(source, offset) {
  let line = 0;
  let lineStart = 0;
  for (let i = 0; i < offset; i++) {
    if (source.charCodeAt(i) === 10) { line += 1; lineStart = i + 1; }
  }
  return { line, character: offset - lineStart };
}

function tokensOfType(result, type) {
  return result.tokens.filter((t) => t.type === type);
}

test('P03: comments, doc comments, strings, numbers, annotations, operators with exact 0-based positions', () => {
  const src = [
    'func main() -> void:',
    '    # plain comment',
    '    ## Doc comment',
    '    var n: int = 0xF_F + 0b10 + 0o17 + 1_000 + 1.5e-3',
    '    var s: String = "a\\"b#c" + \'x\'',
    '    @tool',
    '    x := 1',
    ''
  ].join('\n');
  const r = scan(src);
  assert.equal(r.truncated, false);
  assert.equal(r.mask.length, src.length);

  assert.equal(tokensOfType(r, 'comment').length, 1);
  assert.equal(tokensOfType(r, 'comment')[0].text, '# plain comment');
  assert.equal(tokensOfType(r, 'doc-comment').length, 1);
  assert.equal(tokensOfType(r, 'doc-comment')[0].text, '## Doc comment');
  assert.equal(r.comments.length, 1);
  assert.equal(r.docs.length, 1);

  const func = r.tokens.find((t) => t.text === 'func');
  assert.equal(func.type, 'keyword');
  assert.equal(func.line, 0);
  assert.equal(func.character, 0);
  const main = r.tokens.find((t) => t.text === 'main');
  assert.equal(main.type, 'identifier');
  assert.equal(main.line, 0);
  assert.equal(main.character, 5);

  const comments = r.tokens.find((t) => t.type === 'comment');
  assert.equal(comments.line, 1);
  assert.equal(comments.character, 4);

  // Numbers: hex/binary/octal with '_' separators, decimal with '_', float + exponent.
  const numbers = tokensOfType(r, 'number').map((t) => t.text);
  assert.deepEqual(numbers, ['0xF_F', '0b10', '0o17', '1_000', '1.5e-3', '1']);

  // Strings keep escapes intact and do not close on an escaped quote; '#' inside a string is not a comment.
  const strings = tokensOfType(r, 'string');
  assert.deepEqual(strings.map((t) => t.text), ['"a\\"b#c"', "'x'"]);
  assert.equal(tokensOfType(r, 'comment').length, 1);
  const strSpan = r.strings.find((s) => src.slice(s.start, s.end) === '"a\\"b#c"');
  assert.ok(strSpan, 'string span covers the whole literal including quotes');

  const annotation = r.tokens.find((t) => t.type === 'annotation');
  assert.equal(annotation.text, '@tool');
  assert.equal(annotation.line, 5);
  assert.equal(annotation.character, 4);

  const colonEq = r.tokens.find((t) => t.text === ':=');
  assert.ok(colonEq, ':= is tokenized');
  assert.equal(colonEq.type, 'operator');
  assert.equal(colonEq.line, 6);
  assert.equal(colonEq.character, 6);
  assert.equal(r.tokens.find((t) => t.text === '->').type, 'operator');

  // Every token's text/line/character agree with its offsets.
  for (const t of r.tokens) {
    assert.equal(t.text, src.slice(t.start, t.end));
    const p = positionOf(src, t.start);
    assert.equal(t.line, p.line, 'line for ' + JSON.stringify(t.text));
    assert.equal(t.character, p.character, 'character for ' + JSON.stringify(t.text));
    assert.ok(t.end > t.start);
  }
});

test('P03: triple-quoted strings span lines, escapes work, spans include quotes', () => {
  const src = 'var a: String = """line1\nline2 \\" still\nline3"""\nvar b: String = \'\'\'x\'\'\'\n';
  const r = scan(src);
  const strings = tokensOfType(r, 'string');
  assert.equal(strings.length, 2);
  assert.equal(strings[0].text, '"""line1\nline2 \\" still\nline3"""');
  assert.equal(strings[0].line, 0);
  assert.equal(strings[1].text, "'''x'''");
  assert.equal(r.strings.length, 2);
  assert.equal(r.strings[0].start, src.indexOf('"""'));
  assert.equal(r.strings[0].end, r.strings[0].start + strings[0].text.length);
  // A word on the second line of the triple string is not code.
  assert.equal(isCode(r, src.indexOf('line2') + 1), false);
  // Code after the string is code again.
  assert.equal(isCode(r, src.indexOf('var b')), true);
});

test('P03: mask marks interpolation expressions as code and literal text as non-code; {{ }} are literal', () => {
  const src = [
    'func main() -> void:',
    '    var s: String = prompt("Hello {name}, {{literal}} and {a + {k: 1}}!")',
    '    var t: String = "{notInterpolated}"',
    '    obj.prompt("{notAPromptCall}")',
    '    var u: String = prompt ("{spaced}")',
    ''
  ].join('\n');
  const r = scan(src);
  assert.equal(r.interpolations.length, 3);
  const texts = r.interpolations.map((s) => src.slice(s.start, s.end));
  assert.ok(texts.includes('{name}'));
  assert.ok(texts.includes('{a + {k: 1}}'));
  assert.ok(texts.includes('{spaced}'));
  assert.ok(!texts.some((t) => t.includes('literal')), '{{literal}} is not an interpolation');
  assert.ok(!texts.some((t) => t.includes('notInterpolated')), 'plain strings do not interpolate');
  assert.ok(!texts.some((t) => t.includes('notAPromptCall')), 'obj.prompt is not a prompt call');

  // inside expression → code
  assert.equal(isCode(r, src.indexOf('name}')), true);
  assert.equal(r.tokens.find((t) => t.text === 'name' && t.line === 1).type, 'identifier');
  // literal text → not code
  assert.equal(isCode(r, src.indexOf('Hello')), false);
  assert.equal(isCode(r, src.indexOf('literal')), false);
  assert.equal(isCode(r, src.indexOf('!')), false);
  // nested braces stay in the same interpolation; identifiers inside are code
  assert.equal(isCode(r, src.indexOf('k: 1')), true);
  assert.equal(r.tokens.find((t) => t.text === 'k' && t.line === 1).type, 'identifier');
  // the interpolation span includes the braces; the string token spans the full literal
  const interp = r.interpolations.find((s) => src.slice(s.start, s.end) === '{name}');
  assert.equal(isCode(r, interp.start), true);
  assert.equal(isCode(r, interp.end - 1), true);
  const stringToken = r.tokens.find((t) => t.type === 'string' && t.line === 1);
  assert.ok(stringToken.text.startsWith('"Hello {name}'));
  assert.ok(stringToken.text.endsWith('}!"'));

  // Nested prompt call inside an interpolation is scanned too.
  const nested = scan('prompt("{prompt(\\"inner {x}\\")}")');
  assert.ok(nested.interpolations.length >= 1);
  assert.equal(isCode(nested, nested.tokens.find((t) => t.text === 'x' && t.type === 'identifier').start), true);
});

test('N02: unterminated string / triple string / comment / interpolation terminate and clamp to EOF', () => {
  for (const src of [
    'var a: int = "abc',
    "var a: String = 'abc",
    'var a: String = """abc\ndef',
    "var a: String = '''abc\ndef",
    '# comment with no newline',
    '## doc with no newline',
    'prompt("start {name',
    'prompt("start {name + {k: 1'
  ]) {
    const r = scan(src);
    assert.equal(r.mask.length, src.length);
    for (const span of [...r.strings, ...r.comments, ...r.docs, ...r.interpolations]) {
      assert.ok(span.start >= 0 && span.end <= src.length && span.end >= span.start, 'span clamped: ' + JSON.stringify(span));
    }
    for (const t of r.tokens) {
      assert.ok(t.end <= src.length && t.end >= t.start);
      assert.equal(t.text, src.slice(t.start, t.end));
    }
  }
  const unclosed = scan('var a: int = "abc');
  assert.deepEqual(unclosed.strings, [{ start: 13, end: 17 }]);
  assert.equal(unclosed.tokens[unclosed.tokens.length - 1].text, '"abc');

  const unclosedInterp = scan('prompt("start {name');
  assert.equal(unclosedInterp.interpolations.length, 1);
  assert.equal(unclosedInterp.interpolations[0].start, 'prompt("start '.length);
  assert.equal(unclosedInterp.interpolations[0].end, 'prompt("start {name'.length);
  assert.equal(isCode(unclosedInterp, unclosedInterp.interpolations[0].start), true);
  assert.equal(isCode(unclosedInterp, 'prompt("'.length), false);

  // Escaped closing quote and escaped backslash at EOF.
  const esc = scan('"abc\\\\');
  assert.equal(esc.strings[0].end, 6);
  assert.doesNotThrow(() => scan('"\\'));
});

test('P03: strings spans cover literal regions (quotes included) but exclude interpolation interiors', () => {
  const src = 'var s: String = prompt("Hello {name}!")';
  const r = scan(src);
  assert.deepEqual(
    r.strings.map((s) => src.slice(s.start, s.end)),
    ['"Hello ', '!"'],
    'string literal regions exclude the {name} interpolation (which is code)'
  );
  for (const span of r.strings) {
    assert.equal(isCode(r, span.start) || isCode(r, span.end - 1), false, 'quotes/literal text are mask 0');
    assert.ok(src.slice(span.start, span.end).indexOf('name') === -1);
  }
  const interp = r.interpolations[0];
  assert.equal(src.slice(interp.start, interp.end), '{name}');
  assert.equal(isCode(r, interp.start), true);
  assert.equal(isCode(r, interp.end - 1), true);
  // The string token still spans the complete literal text.
  const token = r.tokens.find((t) => t.type === 'string');
  assert.equal(token.text, '"Hello {name}!"');
  assert.equal(token.start, src.indexOf('"Hello'));
  assert.equal(token.end, src.length - 1, 'the string token ends at the closing quote (the trailing ) is code)');
  // Adjacent interpolations do not create empty literal spans.
  const adjacent = scan('prompt("{a}{b}")');
  assert.deepEqual(adjacent.strings.map((s) => 'prompt("{a}{b}")'.slice(s.start, s.end)), ['"', '"']);
  assert.equal(adjacent.interpolations.length, 2);
  // Non-prompt strings are a single span.
  const plain = scan('var s: String = "{notInterpolated}"');
  assert.equal(plain.strings.length, 1);
  assert.equal('var s: String = "{notInterpolated}"'.slice(plain.strings[0].start, plain.strings[0].end), '"{notInterpolated}"');
});

test('GC07: deep interpolation nesting is capped at 100 levels and terminates quickly', () => {
  // First '{' opens the interpolation; the following '{' characters are
  // nested braces inside the expression (not the '{{' literal escape).
  const inner = 149;
  // The first '{' is followed by a space (not '{'), so it opens an
  // interpolation expression; the following '{' are nested braces in it.
  const src = 'prompt("{ ' + '{'.repeat(inner) + 'x' + '}'.repeat(inner) + ' }")';
  const start = Date.now();
  const r = scan(src);
  const elapsed = Date.now() - start;
  assert.ok(elapsed < 2000, 'scan of deep interpolation must stay under 2s, took ' + elapsed + 'ms');
  assert.equal(r.interpolations.length, 1);
  // 1 opening brace + 100 nested braces were lexed as code; the 101st nested
  // '{' exceeds the limit and the remainder becomes plain string content.
  const firstInner = src.indexOf('{', src.indexOf('{') + 1);
  assert.equal(r.interpolations[0].end, firstInner + 100);
  for (const s of r.interpolations) assert.ok(s.end <= src.length && s.start >= 0);
  assert.equal(isCode(r, firstInner), true);
  assert.equal(isCode(r, firstInner + 99), true);
  assert.equal(isCode(r, firstInner + 100), false);
  // After the limit the rest of the string is literal (mask 0).
  assert.equal(isCode(r, src.indexOf('x')), false);
  assert.equal(r.mask.length, src.length);

  // A nesting depth within the limit stays code throughout its expression.
  const ok = 'prompt("{ ' + '{'.repeat(49) + 'x' + '}'.repeat(49) + ' }")';
  const rok = scan(ok);
  assert.equal(rok.interpolations.length, 1);
  assert.equal(ok.slice(rok.interpolations[0].start, rok.interpolations[0].end), '{ ' + '{'.repeat(49) + 'x' + '}'.repeat(49) + ' }');
  assert.equal(isCode(rok, ok.indexOf('x')), true);
});

test('GC07: pathological inputs (100k lines, unclosed triple string over everything, binary noise) terminate', () => {
  // 100k lines
  const manyLines = 'x\n'.repeat(100000);
  let t0 = Date.now();
  const r1 = scan(manyLines);
  assert.ok(Date.now() - t0 < 2000, '100k-line scan under 2s');
  assert.equal(r1.truncated, false);
  assert.equal(r1.tokens.length, 100000);

  // unclosed triple quote wrapping the whole rest of the file
  const unclosed = '"""' + 'abcdefghij\n'.repeat(20000);
  t0 = Date.now();
  const r2 = scan(unclosed);
  assert.ok(Date.now() - t0 < 2000, 'unclosed triple scan under 2s');
  assert.equal(r2.tokens.length, 1);
  assert.equal(r2.tokens[0].type, 'string');
  assert.equal(r2.tokens[0].end, unclosed.length);
  assert.equal(r2.strings[0].end, unclosed.length);

  // binary noise including NULs, control bytes and lone surrogate halves
  let noise = '';
  let state = 123456789;
  for (let i = 0; i < 50000; i++) {
    state = (state * 1103515245 + 12345) & 0x7fffffff;
    const pick = state % 8;
    if (pick === 0) noise += '\uD800';
    else if (pick === 1) noise += String.fromCharCode(state % 32);
    else noise += String.fromCharCode(33 + (state % 0x5fff));
  }
  t0 = Date.now();
  const r3 = scan(noise);
  assert.ok(Date.now() - t0 < 2000, 'binary noise scan under 2s');
  assert.equal(r3.mask.length, noise.length);
  for (const t of r3.tokens) assert.ok(t.start >= 0 && t.end <= noise.length && t.end > t.start);
  // random data with a NUL byte
  assert.doesNotThrow(() => scan('\u0000\u0001\u0002\uFFFF\uD800'));
});

test('N02 / truncation: maxChars truncates the scan; mask length equals scanned length; spans clamped', () => {
  const r = scan('"abcdef', { maxChars: 4 });
  assert.equal(r.truncated, true);
  assert.equal(r.mask.length, 4);
  assert.deepEqual(r.strings, [{ start: 0, end: 4 }]);
  assert.equal(r.tokens[0].text, '"abc');

  const r2 = scan('abcdef', { maxChars: 3 });
  assert.equal(r2.truncated, true);
  assert.equal(r2.mask.length, 3);
  assert.equal(r2.tokens[0].text, 'abc');

  const r3 = scan('abc', { maxChars: 0 });
  assert.equal(r3.truncated, true);
  assert.equal(r3.mask.length, 0);
  assert.deepEqual(r3.tokens, []);
  assert.equal(isCode(r3, 0), false);

  assert.equal(MAX_SCAN_CHARS, 400000);
  const big = 'a'.repeat(MAX_SCAN_CHARS + 10);
  const r4 = scan(big);
  assert.equal(r4.truncated, true);
  assert.equal(r4.mask.length, MAX_SCAN_CHARS);
  assert.equal(r4.tokens[0].end, MAX_SCAN_CHARS);
});

test('scanTokenAt/isCode are bounds-safe and pick the innermost token', () => {
  const src = 'var s: String = prompt("x {name} y") + 12\n# tail';
  const r = scan(src);
  assert.equal(scanTokenAt(r, src.indexOf('prompt')).text, 'prompt');
  assert.equal(scanTokenAt(r, src.indexOf('name') + 1).text, 'name');
  assert.equal(scanTokenAt(r, src.indexOf('x {name') ).type, 'string');
  assert.equal(scanTokenAt(r, src.indexOf('12')).type, 'number');
  assert.equal(scanTokenAt(r, src.indexOf('# tail') + 1).type, 'comment');
  assert.equal(scanTokenAt(r, src.length - 1).type, 'comment');
  assert.equal(scanTokenAt(r, -1), null);
  assert.equal(scanTokenAt(r, r.tokens[0].end - 1).text, 'var');
  assert.equal(scanTokenAt(r, src.length), null);
  assert.equal(scanTokenAt(null, 0), null);
  assert.equal(scanTokenAt(r, NaN), null);

  assert.equal(isCode(r, src.indexOf('var')), true);
  assert.equal(isCode(r, src.indexOf('# tail')), false);
  assert.equal(isCode(r, src.indexOf('tail')), false);
  assert.equal(isCode(r, src.indexOf('x {name')), false);
  assert.equal(isCode(r, src.indexOf('name')), true);
  assert.equal(isCode(r, -1), false);
  assert.equal(isCode(r, src.length), false);
  assert.equal(isCode(r, 1.5), false);
  assert.equal(isCode(null, 0), false);

  // Cursor semantics used by completion/hover/definition: EOF after code is code;
  // EOF right after a string literal is not.
  assert.equal(isCodeAtCursor(scan('var x: int'), 10), true);
  assert.equal(isCodeAtCursor(scan('"abc"'), 5), false);
  assert.equal(isCodeAtCursor(scan(''), 0), true);
});

test('programming errors surface as TypeError (non-string source, invalid options)', () => {
  assert.throws(() => scan(123), TypeError);
  assert.throws(() => scan(null), TypeError);
  assert.throws(() => scan('x', { maxChars: 'ten' }), TypeError);
  assert.throws(() => scan('x', { maxChars: NaN }), TypeError);
  assert.throws(() => scan('x', 'nope'), TypeError);
  assert.doesNotThrow(() => scan('x', undefined));
  assert.doesNotThrow(() => scan('x', null));
});
