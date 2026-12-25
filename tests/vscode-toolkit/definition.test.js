'use strict';

// T-VSC-P07 / T-VSC-N08 / T-VSC-N13 (same-document definition).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { scan } = require('../../src/vscode/scanner');
const { indexSymbols } = require('../../src/vscode/symbols');
const { getDefinition } = require('../../src/vscode/definition');

function setup(text) {
  const s = scan(text);
  return { s, idx: indexSymbols(text, s) };
}

const SRC = [
  'from utils import double',
  '',
  'func add(a: int, b: int) -> int:',
  '    return a + b',
  '',
  'class Player:',
  '    var hp: int = 100',
  '    func heal(n: int) -> int:',
  '        return self.hp + n',
  '    func run() -> void:',
  '        self.heal(1)',
  '        var total: int = self.hp + add(1, 2)',
  '',
  'func main() -> void:',
  '    var p: Player = Player.new()',
  '    print(add(1, 2))',
  '    print(double(21))',
  ''
].join('\n');
const { s: scanRes, idx } = setup(SRC);

function defAt(needle, delta, occurrence) {
  let at = -1;
  let from = 0;
  const n = occurrence === undefined ? 0 : occurrence;
  for (let k = 0; k <= n; k++) {
    at = SRC.indexOf(needle, from);
    assert.ok(at !== -1, 'needle exists: ' + JSON.stringify(needle));
    from = at + 1;
  }
  return getDefinition(SRC, scanRes, at + (delta === undefined ? 0 : delta), idx);
}

function assertTarget(result, source, name, needleOccurrence) {
  assert.ok(result && result.symbol, 'definition target exists for ' + name);
  assert.equal(result.symbol.name, name);
  assert.equal(source.slice(result.symbol.nameRange.start, result.symbol.nameRange.end), name);
  return result.symbol;
}

test('P07: module function / class / method / field / declaration itself', () => {
  // module-level function call
  const add = assertTarget(defAt('print(add(1, 2))', 'print('.length, 0), SRC, 'add');
  assert.equal(add.container, null);
  assert.equal(add.kind, 'function');

  // class usage in a type annotation / constructor call
  const player = assertTarget(defAt('var p: Player = Player.new()', 'var p: '.length, 0), SRC, 'Player');
  assert.equal(player.kind, 'class');
  const playerUse = assertTarget(defAt('Player.new()', 2, 0), SRC, 'Player');

  // method call on self → member of enclosing container
  const heal = assertTarget(defAt('self.heal(1)', 'self.'.length, 0), SRC, 'heal');
  assert.equal(heal.container, 'Player');
  assert.equal(heal.kind, 'method');

  // field access on self
  const hp = assertTarget(defAt('return self.hp + n', 'return self.'.length, 0), SRC, 'hp');
  assert.equal(hp.container, 'Player');
  assert.equal(hp.kind, 'field');

  // directly on a declaration name → that declaration itself
  const declAdd = assertTarget(defAt('func add(a: int, b: int)', 'func '.length, 0), SRC, 'add');
  assert.equal(declAdd.headerLine, 2);
  const declHeal = assertTarget(defAt('func heal(n: int) -> int:', 'func '.length, 0), SRC, 'heal');
  assert.equal(declHeal.container, 'Player');
  const declHp = assertTarget(defAt('var hp: int = 100', 'var '.length, 0), SRC, 'hp');

  // the returned object is the very SymbolEntry of the index
  assert.ok(idx.symbols.includes(add));
});

test('P07: imported names are not resolved across files (no local declaration → null)', () => {
  const at = SRC.indexOf('double(21)');
  assert.equal(getDefinition(SRC, scanRes, at + 1, idx), null);
  // the `double` inside the import statement itself does not resolve either
  const importAt = SRC.indexOf('double');
  assert.equal(getDefinition(SRC, scanRes, importAt + 1, idx), null);
  // a local declaration with the same name would make it a local definition
  const src2 = 'from utils import double\nfunc double(x: int) -> int:\n    return x * 2\nfunc main() -> void:\n    print(double(21))\n';
  const x = setup(src2);
  const hit = getDefinition(src2, x.s, src2.indexOf('double(21)') + 1, x.idx);
  assert.ok(hit && hit.symbol.kind === 'function' && hit.symbol.headerLine === 1);
});

test('P07: deterministic priority a (innermost enclosing container member) > b (module-level) > c (first declaration)', () => {
  const src = [
    'func foo() -> int:',
    '    return 1',
    '',
    'class A:',
    '    func foo() -> int:',
    '        return 2',
    '    func use() -> int:',
    '        return foo()',
    '',
    'class B:',
    '    func use2() -> int:',
    '        return foo()',
    '',
    'func top() -> int:',
    '    return foo()',
    ''
  ].join('\n');
  const x = setup(src);
  const usageFooInA = src.indexOf('return foo()') + 'return '.length;
  const usageFooInB = src.indexOf('return foo()', usageFooInA + 1) + 'return '.length;
  const usageFooTop = src.indexOf('return foo()', usageFooInB + 1) + 'return '.length;
  const inA = getDefinition(src, x.s, usageFooInA + 1, x.idx);
  assert.equal(inA.symbol.container, 'A', 'priority a: innermost enclosing container member');
  const inB = getDefinition(src, x.s, usageFooInB + 1, x.idx);
  assert.equal(inB.symbol.container, null, 'priority b: falls back to module-level declaration');
  const top = getDefinition(src, x.s, usageFooTop + 1, x.idx);
  assert.equal(top.symbol.container, null);
  assert.equal(top.symbol.name, 'foo');

  // priority c: two class members with the same name, usage at module level → first declaration in the file.
  const src2 = [
    'class A:',
    '    func bar() -> int:',
    '        return 1',
    'class C:',
    '    func bar() -> int:',
    '        return 2',
    'func top() -> int:',
    '    return bar()',
    ''
  ].join('\n');
  const y = setup(src2);
  const firstBarLine = src2.indexOf('func bar');
  const hit = getDefinition(src2, y.s, src2.indexOf('return bar()') + 'return '.length + 1, y.idx);
  assert.equal(hit.symbol.container, 'A');
  assert.ok(hit.symbol.nameRange.start > firstBarLine);

  // When an enclosing container has no matching member, module-level wins over
  // another container's member even if that member appears earlier.
  const src3 = [
    'class A:',
    '    func shared() -> int:',
    '        return 1',
    'func shared() -> int:',
    '    return 2',
    'class C:',
    '    func use() -> int:',
    '        return shared()',
    ''
  ].join('\n');
  const z = setup(src3);
  const hit3 = getDefinition(src3, z.s, src3.indexOf('return shared()') + 'return '.length + 1, z.idx);
  assert.equal(hit3.symbol.container, null, 'module-level declaration preferred over another container member');
});

test('N08 / N13: non-identifier positions, masked positions, malformed offsets and indices return null', () => {
  // string content
  const strAt = SRC.indexOf('return a + b');
  assert.equal(getDefinition('var s: String = "add Player"', scan('var s: String = "add Player"'), 20, null), null);
  void strAt;
  // comment
  const srcC = 'func add() -> void:\n    pass\n# add\n';
  const c = setup(srcC);
  assert.equal(getDefinition(srcC, c.s, srcC.indexOf('# add') + 3, c.idx), null);
  // keyword / number / punctuation / annotation
  assert.equal(defAt('func add', 1), null);
  assert.equal(defAt('return a + b', 'return '.length + 1), null, 'variable/literal char');
  assert.equal(defAt('return a + b', 'return a '.length), null, 'operator +');
  assert.equal(getDefinition('@tool\nfunc f() -> void:\n    pass\n', scan('@tool\nfunc f() -> void:\n    pass\n'), 3, null), null);
  // unknown name
  assert.equal(defAt('print(double(21))', 'print('.length), null);
  // out of range / malformed
  assert.equal(getDefinition(SRC, scanRes, -1, idx), null);
  assert.equal(getDefinition(SRC, scanRes, SRC.length + 100, idx), null);
  assert.equal(getDefinition(SRC, scanRes, SRC.length, idx), null);
  assert.equal(getDefinition(SRC, scanRes, NaN, idx), null);
  assert.equal(defAt('print(add(1, 2))', 'print('.length) !== null, true);
  // A plain {symbols} index (no non-enumerable line map) still resolves via the
  // module-level candidate and must not throw.
  const plainIndex = { symbols: idx.symbols };
  assert.equal(getDefinition(SRC, scanRes, SRC.indexOf('print(add') + 'print('.length + 1, plainIndex).symbol.name, 'add');
  assert.equal(getDefinition(SRC, scanRes, SRC.indexOf('print(add') + 'print('.length + 1, null), null);
  // Structurally malformed indices fail soft.
  assert.equal(getDefinition(SRC, scanRes, SRC.indexOf('print(add') + 'print('.length + 1, { symbols: 'nope' }), null);
  assert.doesNotThrow(() => getDefinition(SRC, scanRes, SRC.indexOf('print(add') + 'print('.length + 1, { symbols: [null, { name: 'add' }] }));
  // declaration self-hit still works with a plain symbol list (byName / nameRange only)
  const plain = { symbols: idx.symbols };
  const decl = getDefinition(SRC, scanRes, SRC.indexOf('func add') + 'func '.length + 1, plain);
  assert.equal(decl.symbol.name, 'add');
  // mask protection inside strings even if a local declaration has the same name
  const srcS = 'func add() -> void:\n    pass\nfunc main() -> void:\n    var s: String = "add"\n';
  const st = setup(srcS);
  const at = srcS.indexOf('"add"') + 1;
  assert.equal(getDefinition(srcS, st.s, at, st.idx), null);
});

test('programming errors: non-string source throws TypeError', () => {
  assert.throws(() => getDefinition(42, null, 0, null), TypeError);
  assert.throws(() => getDefinition(null, null, 0, null), TypeError);
});
