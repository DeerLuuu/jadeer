'use strict';

// T-VSC-P06 / T-VSC-N08 (hover + full-table documentation completeness).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const tables = require('../../src/vscode/tokenLists');
const { scan } = require('../../src/vscode/scanner');
const { indexSymbols } = require('../../src/vscode/symbols');
const { getHoverInfo } = require('../../src/vscode/hover');
const { getCompletionContext, getCompletionCandidates } = require('../../src/vscode/completion');

const SRC = [
  '## Adds two values.',
  '## @param a: first value',
  '@tool',
  'func add(a: int, b: int) -> int:',
  '    return a + b',
  '',
  '## A player',
  'class Player:',
  '    ## hit points',
  '    var hp: int = 100',
  '    signal fired(x: int)',
  '    func heal(n: int) -> int:',
  '        return self.hp + n',
  '    func run() -> void:',
  '        self.heal(1)',
  '        var s: String = "hello add func print"',
  '        var t: String = prompt("x {hp}")  # add',
  '        std.fs.read_text("x")',
  '        std.async.spawn[int](task)',
  '        unknownName()',
  'func main() -> void:',
  '    var p: Player = Player.new()',
  '    var total: int = add(1, 2) + p.hp',
  ''
].join('\n');

const scanRes = scan(SRC);
const index = indexSymbols(SRC, scanRes);

function hoverAt(needle, delta) {
  const at = SRC.indexOf(needle);
  assert.ok(at !== -1, 'needle exists: ' + JSON.stringify(needle));
  return getHoverInfo(SRC, scanRes, at + (delta === undefined ? 1 : delta), index);
}

function hoverIn(source, needle, delta) {
  const at = source.indexOf(needle);
  assert.ok(at !== -1, 'needle exists: ' + JSON.stringify(needle));
  const s = scan(source);
  return getHoverInfo(source, s, at + (delta === undefined ? 1 : delta), indexSymbols(source, s));
}

function assertHas(hover, fragments, label) {
  assert.ok(hover, label + ': hover exists');
  assert.equal(typeof hover.markdown, 'string');
  for (const f of fragments) {
    assert.ok(hover.markdown.includes(f), label + ': markdown should include ' + JSON.stringify(f) + ' but was:\n' + hover.markdown);
  }
}

test('P06: keyword hover', () => {
  assertHas(hoverAt('func add', 1), ['func', '函数或方法声明'], 'func');
  assertHas(hoverIn('async func f() -> int:\n    return await task\n', 'await ', 1), ['await', 'Task'], 'await');
  assertHas(hoverAt('self.hp', 1), ['self'], 'self');
  assertHas(hoverIn('class A:\n    func f() -> void:\n        super.f()\n', 'super', 1), ['super'], 'super');
});

test('P06: type / exception hover from TYPE_DOCS (implemented types only)', () => {
  assertHas(hoverAt('int = 100', 0), ['int', '任意精度整数'], 'int');
  assertHas(hoverAt('String = "hello', 1), ['String', 'Unicode'], 'String');
  assertHas(hoverAt('Player = Player', 1), ['Player', 'class'], 'local class');
  // Exceptions are types too (use a synthetic source so no local shadows them).
  const src = 'func f() -> void:\n    var e: ValueError = ValueError.new("x")\n';
  const sc = scan(src);
  const h = getHoverInfo(src, sc, src.indexOf('ValueError') + 1, indexSymbols(src, sc));
  assertHas(h, ['ValueError', '预置异常类'], 'ValueError');
});

test('P06: builtin / std API hover', () => {
  assertHas(hoverIn('func f() -> void:\n    print(1)\n', 'print', 2), ['print(...)', '内建函数'], 'print');
  assertHas(hoverIn('func f() -> void:\n    len(x)\n    assert(true)\n    range(3)\n', 'len', 1), ['len(x)', '内建函数'], 'len');
  assertHas(hoverIn('func f() -> void:\n    assert(true)\n', 'assert', 1), ['assert(cond, msg?)'], 'assert');
  assertHas(hoverIn('func f() -> void:\n    range(3)\n', 'range', 1), ['range(start, stop?, step?)'], 'range');
  assertHas(hoverAt('prompt("x', 2), ['prompt(template)', '模板'], 'prompt');
  assertHas(hoverAt('std.fs.read_text', 'std.fs.'.length + 2), ['std.fs.read_text(path: String) -> String', '读取 UTF-8'], 'read_text');
  assertHas(hoverAt('std.async.spawn', 'std.async.'.length + 2), ['std.async.spawn[T](task) -> Task[T]', 'spawn'], 'spawn');
  assertHas(hoverAt('std.async.spawn', 'std.async.'.length + 2), ['std.async'], 'spawn namespace');
  // CancelledError is only reachable via std.async; hover resolves it through STD_APIS.
  const src = 'func f() -> void:\n    var e: std.async.CancelledError = null\n';
  const sc = scan(src);
  assertHas(getHoverInfo(src, sc, src.indexOf('CancelledError') + 1, indexSymbols(src, sc)), ['std.async.CancelledError', 'BaseException'], 'CancelledError');
});

test('P06: container methods and signal operations hover with owner.name + signature + doc', () => {
  const src = [
    'func f(xs: Array[int], d: Dictionary[String, int], s: Set[int], t: String) -> void:',
    '    xs.append(1)',
    '    xs.pop()',
    '    d.get("a", 0)',
    '    d.keys()',
    '    d.values()',
    '    s.add(1)',
    '    s.remove(1)',
    '    t.split(",")',
    '    t.trim()',
    '    t.starts_with("a")',
    '    t.ends_with("a")',
    '',
    'class E:',
    '    signal fired(x: int)',
    '    func go() -> void:',
    '        self.fired.emit(1)',
    '        self.fired.connect(self.go)',
    '        self.fired.disconnect(self.go)',
    '        self.fired.is_connected(self.go)',
    ''
  ].join('\n');
  const sc = scan(src);
  const idx = indexSymbols(src, sc);
  for (const entry of tables.CONTAINER_METHODS) {
    const at = src.indexOf('.' + entry.name + '(');
    assert.ok(at !== -1, 'call site for ' + entry.name);
    const h = getHoverInfo(src, sc, at + 2, idx);
    assert.ok(h, 'hover for ' + entry.name);
    assert.ok(h.markdown.includes(entry.owner + '.' + entry.signature), entry.owner + '.' + entry.signature + ' in hover');
    assert.ok(h.markdown.includes(entry.doc), 'doc for ' + entry.name);
    assert.ok(h.markdown.includes('`' + entry.owner + '`'), 'owner label for ' + entry.name);
  }
});

test('P06: local symbol hover — function, class, field (signature code block + container line + doc)', () => {
  // function with doc and @tool annotation above it
  const addHover = hoverAt('add(1, 2)', 1);
  assertHas(addHover, ['```jadeer\nfunc add(a: int, b: int) -> int:\n```', '模块级 function', 'Adds two values.'], 'local add');
  assert.deepEqual(addHover.range, { start: SRC.indexOf('add(1, 2)'), end: SRC.indexOf('add(1, 2)') + 3 });

  // class with doc
  const classHover = hoverAt('Player = Player', 2);
  assertHas(classHover, ['class Player:', '模块级 class', 'A player'], 'local Player');

  // field usage via self.hp inside heal → field declaration hover with doc + container
  const fieldAt = SRC.indexOf('return self.hp');
  const fieldHover = getHoverInfo(SRC, scanRes, fieldAt + 'return self.'.length + 1, index);
  assertHas(fieldHover, ['var hp: int = 100', '属于 class `Player`', 'hit points', '`field`'], 'local field hp');
  assert.deepEqual(fieldHover.range, { start: fieldAt + 'return self.'.length, end: fieldAt + 'return self.'.length + 2 });

  // declaration name itself
  const declAt = SRC.indexOf('func add');
  const declHover = getHoverInfo(SRC, scanRes, declAt + 'func '.length + 1, index);
  assertHas(declHover, ['func add(a: int, b: int) -> int:', 'Adds two values.'], 'declaration hover');
});

test('P06: annotations hover with fixed documentation; namespace hover', () => {
  const exportSrc = '@export\nclass A:\n    @export\n    var x: int = 1\n';
  const es = scan(exportSrc);
  assertHas(getHoverInfo(exportSrc, es, exportSrc.indexOf('@export') + 3, indexSymbols(exportSrc, es)), ['@export', 'is_export'], '@export');
  assertHas(hoverAt('@tool', 3), ['@tool', '@param', '@return'], '@tool');

  const nsSrc = 'func f() -> void:\n    std.fs.read_text("x")\n    std.env.args()\n    std.async.spawn[int](t)\n    std.fs.write_text("a", "b")\n';
  const ns = scan(nsSrc);
  const ni = indexSymbols(nsSrc, ns);
  assertHas(getHoverInfo(nsSrc, ns, nsSrc.indexOf('std.fs') + 5, ni), ['std.fs', 'read_text', 'write_text'], 'std.fs namespace');
  assertHas(getHoverInfo(nsSrc, ns, nsSrc.indexOf('std.env') + 5, ni), ['std.env', 'args'], 'std.env namespace');
  assertHas(getHoverInfo(nsSrc, ns, nsSrc.indexOf('std.async') + 5, ni), ['std.async', 'spawn', 'CancelledError'], 'std.async namespace');
  assertHas(getHoverInfo(nsSrc, ns, nsSrc.indexOf('std.fs'), ni), ['std.fs', 'std.env', 'std.async'], 'std overview');
});

test('P06: every completion label from the data tables has hover documentation', () => {
  const missing = [];
  const seen = new Set();
  function checkLabel(label, source, kind) {
    if (seen.has(label + '|' + kind)) return;
    seen.add(label + '|' + kind);
    const s = scan(source);
    const idx = indexSymbols(source, s);
    const at = source.indexOf(label);
    if (at === -1) { missing.push(label + ' (not present in synthetic source)'); return; }
    const h = getHoverInfo(source, s, at + Math.min(1, label.length - 1), idx);
    if (!h || !h.markdown) missing.push(label + ' [' + kind + ']');
  }

  const top = getCompletionCandidates(getCompletionContext('a', scan('a'), 1), { symbols: [] }, tables);
  for (const c of top) {
    if (c.kind === 'keyword') checkLabel(c.label, 'func f() -> void:\n    ' + c.label + ' x', c.kind);
    else if (c.kind === 'type') checkLabel(c.label, 'func f() -> void:\n    var x: ' + c.label + ' = 0', c.kind);
    else if (c.kind === 'function') checkLabel(c.label, 'func f() -> void:\n    ' + c.label + '(1)', c.kind);
    else checkLabel(c.label, 'func f() -> void:\n    ' + c.label + '(1)', c.kind);
  }
  for (const c of getCompletionCandidates({ kind: 'member', prefix: '', receiver: 'whatever', replaceStart: 0 }, { symbols: [] }, tables)) {
    checkLabel(c.label, 'func f() -> void:\n    x.' + c.label + '(1)', 'member ' + c.kind);
  }
  for (const ns of ['fs', 'env', 'async']) {
    checkLabel(ns, 'func f() -> void:\n    std.' + ns + '.x()', 'namespace');
  }
  for (const ann of ['@export', '@tool']) {
    const s = scan('func f() -> void:\n    ' + ann + '\n    pass');
    const idx = indexSymbols('func f() -> void:\n    ' + ann + '\n    pass', s);
    if (!getHoverInfo('func f() -> void:\n    ' + ann + '\n    pass', s, 'func f() -> void:\n    '.length + 2, idx)) missing.push(ann);
  }
  for (const name of ['print', 'len', 'assert', 'range', 'prompt', 'read_text', 'write_text', 'args', 'spawn', 'CancelledError']) {
    checkLabel(name, 'func f() -> void:\n    ' + name + ' ', 'api ' + name);
  }
  assert.deepEqual(missing, [], 'completion labels without hover documentation');
  assert.ok(seen.size > 80, 'checked a meaningful number of labels: ' + seen.size);
});

test('N08: hover returns null inside strings/comments, on numbers, unknown names, whitespace and out-of-range offsets', () => {
  // inside a string (words that WOULD resolve in code)
  const strAt = SRC.indexOf('hello add func print');
  assert.equal(getHoverInfo(SRC, scanRes, strAt + 1, index), null);
  assert.equal(getHoverInfo(SRC, scanRes, strAt + 'hello '.length + 1, index), null, 'print inside string');
  // inside a comment
  const commentAt = SRC.indexOf('# add');
  assert.equal(getHoverInfo(SRC, scanRes, commentAt + 3, index), null);
  // inside a string literal prompt text (not interpolation)
  const promptAt = SRC.indexOf('prompt("x {hp}")') + 'prompt("x '.length;
  assert.equal(getHoverInfo(SRC, scanRes, promptAt, index), null, 'literal text in prompt string');
  // number literal
  const numberAt = SRC.indexOf('var total: int = add(1, 2)');
  assert.equal(getHoverInfo(SRC, scanRes, SRC.indexOf('100'), index), null, 'numeric literal');
  void numberAt;
  // unknown identifier
  assert.equal(hoverAt('unknownName', 2), null);
  // whitespace only
  assert.equal(getHoverInfo(SRC, scanRes, 0, index), null, 'first char is inside the doc comment');
  assert.equal(getHoverInfo('   \n\t\n', scan('   \n\t\n'), 2, null), null);
  assert.equal(getHoverInfo('', scan(''), 0, null), null);
  // out of range / malformed
  assert.equal(getHoverInfo(SRC, scanRes, -3, index), null);
  assert.equal(getHoverInfo(SRC, scanRes, SRC.length + 100, index), null);
  assert.equal(getHoverInfo(SRC, scanRes, SRC.length, index), null);
  assert.equal(getHoverInfo(SRC, scanRes, NaN, index), null);
  assert.equal(getHoverInfo(SRC, scanRes, 1, null), null, 'offset 1 is inside the doc comment');
  // A keyword still resolves without a symbol index.
  assert.ok(getHoverInfo('func f() -> void:\n    pass\n', scan('func f() -> void:\n    pass\n'), 1, null));
});

test('hover fallback: local declaration shadows table entries (resolution order a→f)', () => {
  const src = 'func print(x: int) -> void:\n    pass\nfunc main() -> void:\n    print(1)\n';
  const s = scan(src);
  const h = getHoverInfo(src, s, src.lastIndexOf('print') + 1, indexSymbols(src, s));
  assertHas(h, ['func print(x: int) -> void:', '模块级 function'], 'local print');
  assert.ok(!h.markdown.includes('内建函数'), 'local symbol wins over builtin');
});

test('programming errors: non-string source throws TypeError; malformed index/scan fail soft', () => {
  assert.throws(() => getHoverInfo(123, null, 0, null), TypeError);
  const r = scan('func f() -> void:\n    pass\n');
  assert.doesNotThrow(() => getHoverInfo('func f() -> void:\n    pass\n', { bogus: true }, 1, null));
  // Malformed scan results fall back to a fresh internal scan (keyword still resolves).
  assert.ok(getHoverInfo('func f() -> void:\n    pass\n', null, 1, null));
  assert.equal(getHoverInfo('someUnknownWord', null, 2, null), null);
});
