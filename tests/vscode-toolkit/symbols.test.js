'use strict';

// T-VSC-P04 / T-VSC-N01 / T-VSC-N13 / T-VSC-GC03 (symbol index).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { scan } = require('../../src/vscode/scanner');
const { indexSymbols, symbolAt, enclosingChain, MAX_SYMBOLS } = require('../../src/vscode/symbols');

const SRC = [
  '## Adds two values.',
  '## @param a: first value',
  '## @param b: second value',
  '## @return: sum of both',
  '@tool',
  'func add(a: int, b: int) -> int:',
  '    return a + b',
  '',
  '## A player',
  'class Player:',
  '    extends Base',
  '    @export',
  '    var hp: int = 100',
  '    var hidden: int = 0',
  '    static var total: int = 0',
  '    const LIMIT: int = 3',
  '    signal fired(x: int, y: String)',
  '    enum Mode { FAST, SLOW }',
  '    func _init(hp: int):',
  '        self.hp = hp',
  '        var local: int = 1',
  '    static func describe() -> String:',
  '        return self.name',
  '    func abstractOne() -> float',
  '    async func fetch() -> int:',
  '        return 1',
  'abstract class Shape:',
  "    var name: String = 'shape'",
  '',
  '    func area() -> float',
  '',
  'interface Named:',
  '    func title() -> String',
  '    var label: String',
  'trait Loud:',
  "    var prefix: String = 'hi'",
  '    func greet(who: String) -> String:',
  '        return self.prefix',
  'enum Color {',
  '    RED,',
  '    GREEN = 3,',
  '    BLUE',
  '}',
  'var g: int = 0',
  'const K: int = 1',
  'signal topSig(x: int)',
  'func main() -> void:',
  '    print(add(1, 2))',
  ''
].join('\n');

function byName(index, name) {
  return index.symbols.filter((s) => s.name === name);
}

test('P04: module-level declarations get the frozen kinds, containers and modifiers', () => {
  const idx = indexSymbols(SRC, scan(SRC));
  const names = idx.symbols.map((s) => s.name);
  assert.ok(names.includes('add'));
  assert.ok(names.includes('Player'));
  assert.ok(names.includes('Shape'));
  assert.ok(names.includes('Named'));
  assert.ok(names.includes('Loud'));
  assert.ok(names.includes('Color'));
  assert.ok(names.includes('g'));
  assert.ok(names.includes('K'));
  assert.ok(names.includes('topSig'));
  assert.ok(names.includes('main'));

  const add = byName(idx, 'add')[0];
  assert.equal(add.kind, 'function');
  assert.equal(add.container, null);
  assert.equal(add.containerKind, null);
  assert.equal(add.headerLine, 5);
  assert.equal(add.blockStartLine, 5);
  assert.equal(add.blockEndLine, 6);
  assert.equal(add.signature, 'func add(a: int, b: int) -> int:');
  assert.equal(add.doc, 'Adds two values.\n@param a: first value\n@param b: second value\n@return: sum of both');
  assert.equal(SRC.slice(add.nameRange.start, add.nameRange.end), 'add');

  const player = byName(idx, 'Player')[0];
  assert.equal(player.kind, 'class');
  assert.equal(player.doc, 'A player');
  assert.equal(player.isAbstract, false);
  assert.equal(player.blockStartLine, 9);
  assert.equal(player.blockEndLine, 25);

  const shape = byName(idx, 'Shape')[0];
  assert.equal(shape.kind, 'class');
  assert.equal(shape.isAbstract, true);
  assert.equal(shape.signature, 'abstract class Shape:');

  assert.equal(byName(idx, 'Named')[0].kind, 'interface');
  assert.equal(byName(idx, 'Loud')[0].kind, 'trait');
  assert.equal(byName(idx, 'g')[0].kind, 'variable');
  assert.equal(byName(idx, 'K')[0].kind, 'const');
  assert.equal(byName(idx, 'topSig')[0].kind, 'signal');
  assert.equal(byName(idx, 'main')[0].kind, 'function');
  // No special "main" marker beyond kind function / container null.
  assert.equal(byName(idx, 'main')[0].container, null);
});

test('P04: class/trait/interface members: method, _init, static, abstract, field, const, signal, nested enum', () => {
  const idx = indexSymbols(SRC, scan(SRC));
  const get = (name) => {
    const list = idx.symbols.filter((s) => s.name === name && s.container !== null);
    assert.ok(list.length > 0, 'member ' + name + ' exists');
    return list[0];
  };

  const hp = get('hp');
  assert.equal(hp.kind, 'field');
  assert.equal(hp.container, 'Player');
  assert.equal(hp.containerKind, 'class');
  assert.equal(hp.signature, 'var hp: int = 100');
  assert.equal(hp.headerLine, 12);
  assert.equal(hp.isStatic, false);

  assert.equal(get('total').kind, 'field');
  assert.equal(get('total').isStatic, true);
  assert.equal(get('LIMIT').kind, 'const');
  assert.equal(get('LIMIT').isStatic, false);
  assert.equal(get('LIMIT').container, 'Player');

  const fired = get('fired');
  assert.equal(fired.kind, 'signal');
  assert.equal(fired.container, 'Player');

  const init = get('_init');
  assert.equal(init.kind, 'method');
  assert.equal(init.name, '_init');
  assert.equal(init.isStatic, false);
  assert.equal(init.blockStartLine, 18);
  assert.equal(init.blockEndLine, 20);

  const describe = get('describe');
  assert.equal(describe.kind, 'method');
  assert.equal(describe.isStatic, true);
  assert.equal(describe.blockEndLine, 22);

  const abstractOne = get('abstractOne');
  assert.equal(abstractOne.kind, 'method');
  assert.equal(abstractOne.isAbstract, true, 'a method without a trailing colon is abstract');
  assert.equal(abstractOne.blockEndLine, abstractOne.headerLine);

  const fetch = get('fetch');
  assert.equal(fetch.kind, 'method');
  assert.equal(fetch.isAsync, true);
  assert.equal(fetch.blockStartLine, 24);
  assert.equal(fetch.blockEndLine, 25);

  const area = get('area');
  assert.equal(area.container, 'Shape');
  assert.equal(area.isAbstract, true);

  const title = get('title');
  assert.equal(title.kind, 'method');
  assert.equal(title.container, 'Named');
  assert.equal(title.isAbstract, true);

  const label = get('label');
  assert.equal(label.kind, 'property');
  assert.equal(label.container, 'Named');

  assert.equal(get('prefix').container, 'Loud');
  assert.equal(get('prefix').kind, 'field');
  assert.equal(get('greet').container, 'Loud');
  assert.equal(get('greet').blockEndLine, 37);

  // Nested single-line enum + members.
  const mode = get('Mode');
  assert.equal(mode.kind, 'enum');
  assert.equal(mode.container, 'Player');
  assert.equal(mode.containerKind, 'class');
  const fast = idx.symbols.filter((s) => s.name === 'FAST')[0];
  const slow = idx.symbols.filter((s) => s.name === 'SLOW')[0];
  assert.equal(fast.kind, 'enumMember');
  assert.equal(fast.container, 'Mode');
  assert.equal(fast.containerKind, 'enum');
  assert.equal(slow.kind, 'enumMember');
  assert.equal(slow.headerLine, mode.headerLine);
  assert.equal(SRC.slice(slow.nameRange.start, slow.nameRange.end), 'SLOW');

  // Module-level multiline enum + members.
  const color = byName(idx, 'Color')[0];
  assert.equal(color.kind, 'enum');
  assert.equal(color.blockStartLine, 38);
  assert.equal(color.blockEndLine, 41);
  const green = byName(idx, 'GREEN')[0];
  assert.equal(green.kind, 'enumMember');
  assert.equal(green.container, 'Color');
  assert.equal(green.containerKind, 'enum');
  assert.equal(green.headerLine, 40);
  assert.equal(green.signature, 'GREEN = 3');
  assert.equal(byName(idx, 'RED')[0].headerLine, 39);
  assert.equal(byName(idx, 'BLUE')[0].headerLine, 41);

  // Local variables inside method/function bodies are NOT indexed as fields.
  assert.equal(byName(idx, 'local').length, 0);
});

test('P04: doc capture takes at most 10 consecutive ## lines and strips the prefix; trailing comments are removed from signatures', () => {
  const lines = [];
  for (let i = 0; i < 12; i++) lines.push('## doc line ' + i);
  lines.push('func documented(x: int) -> int:   # trailing comment');
  lines.push('    return x');
  lines.push('');
  lines.push('## only one line');
  lines.push('func single() -> void:');
  lines.push('    pass');
  lines.push('');
  lines.push('func undocumented() -> void:');
  lines.push('    pass');
  const src = lines.join('\n');
  const idx = indexSymbols(src, scan(src));
  const doc = byName(idx, 'documented')[0];
  assert.equal(doc.doc, Array.from({ length: 10 }, (_, k) => 'doc line ' + (k + 2)).join('\n'));
  assert.equal(doc.signature, 'func documented(x: int) -> int:');
  assert.equal(byName(idx, 'single')[0].doc, 'only one line');
  assert.equal(byName(idx, 'undocumented')[0].doc, '');
});

test('P04: generics, `#` inside strings, CRLF and indentation variants still index correctly', () => {
  const src = [
    '## generic helper',
    'func identity[T](x: T) -> T:',
    '    var s: String = "## not a doc # not a comment"',
    '    return x',
    'class Box[T]:',
    '    var value: T',
    '    static func id[U](x: U) -> U:',
    '        return x',
    '    enum Kind { A, B }',
    'func tail() -> void:',
    '    pass'
  ].join('\r\n');
  const idx = indexSymbols(src, scan(src));
  assert.equal(byName(idx, 'identity')[0].kind, 'function');
  assert.equal(byName(idx, 'identity')[0].doc, 'generic helper');
  assert.equal(byName(idx, 'identity')[0].blockEndLine, 3);
  assert.equal(byName(idx, 'Box')[0].kind, 'class');
  assert.equal(byName(idx, 'value')[0].kind, 'field');
  assert.equal(byName(idx, 'value')[0].container, 'Box');
  assert.equal(byName(idx, 'id')[0].isStatic, true);
  assert.equal(byName(idx, 'Kind')[0].kind, 'enum');
  assert.equal(byName(idx, 'Kind')[0].container, 'Box');
  assert.equal(byName(idx, 'A')[0].container, 'Kind');
  assert.equal(byName(idx, 'tail')[0].kind, 'function');
  // The string containing "## not a doc" did not create a spurious doc line.
  assert.equal(byName(idx, 'identity')[0].doc.indexOf('not a doc'), -1);
});

test('symbolAt returns the innermost declaration; enclosingChain returns containers inner→outer', () => {
  const idx = indexSymbols(SRC, scan(SRC));
  const bodyOffset = SRC.indexOf('print(add(1, 2))');
  assert.equal(symbolAt(idx, bodyOffset).name, 'main');
  assert.deepEqual(enclosingChain(idx, bodyOffset), []);

  const inMethod = SRC.indexOf('return self.hp + n');
  // Player no longer has that body; use the _init body line.
  const initBody = SRC.indexOf('self.hp = hp');
  assert.equal(symbolAt(idx, initBody).name, '_init');
  assert.deepEqual(enclosingChain(idx, initBody).map((s) => s.name), ['Player']);
  assert.equal(enclosingChain(idx, initBody)[0].kind, 'class');

  const inMethod2 = SRC.indexOf('return self.name');
  assert.equal(symbolAt(idx, inMethod2).name, 'describe');
  assert.deepEqual(enclosingChain(idx, inMethod2).map((s) => s.name), ['Player']);

  const memberDecl = SRC.indexOf('var hp');
  assert.equal(symbolAt(idx, memberDecl).name, 'hp');
  assert.deepEqual(enclosingChain(idx, memberDecl).map((s) => s.name), ['Player']);

  const enumMember = SRC.indexOf('GREEN');
  assert.equal(symbolAt(idx, enumMember).name, 'GREEN');

  assert.equal(symbolAt(idx, -1), null);
  assert.equal(symbolAt(idx, SRC.length), null);
  assert.equal(symbolAt(idx, 1.5), null);
  assert.equal(symbolAt(null, 0), null);
});

test('N01/N13: empty docs, documents without main, and malformed indices return null/[] without throwing', () => {
  for (const text of ['', '   \n\t\n', '\n\n']) {
    const idx = indexSymbols(text, scan(text));
    assert.deepEqual(idx.symbols, []);
    assert.equal(idx.truncated, false);
    assert.equal(symbolAt(idx, 0), null);
    assert.deepEqual(enclosingChain(idx, 0), []);
  }
  const noMain = 'func helper() -> int:\n    return 1\n';
  const idx = indexSymbols(noMain, scan(noMain));
  assert.equal(idx.symbols.length, 1);
  assert.equal(idx.symbols[0].name, 'helper');
  assert.equal(symbolAt(idx, 3).name, 'helper');

  // Malformed index: blockEndLine beyond the document must be rejected, not trusted.
  const malformed = JSON.parse(JSON.stringify(idx));
  malformed.symbols[0].blockEndLine = 999;
  assert.equal(symbolAt(malformed, 3), null);
  assert.deepEqual(enclosingChain(malformed, 3), []);

  // Plain JSON round-trip loses the non-enumerable helper fields: queries must
  // fail soft instead of throwing.
  assert.doesNotThrow(() => symbolAt(JSON.parse(JSON.stringify(idx)), 3));
  assert.equal(symbolAt(JSON.parse(JSON.stringify(idx)), 3), null);

  assert.equal(symbolAt({ symbols: [{ name: 'x', blockStartLine: 'a', blockEndLine: null }], _lineStarts: [0], _lineCount: 1, _textLength: 1 }, 0), null);
  assert.doesNotThrow(() => indexSymbols('', undefined));
  assert.doesNotThrow(() => indexSymbols('func a() -> void:\n    pass\n', { bogus: true }));
});

test('GC03: maxSymbols truncates the index and sets truncated=true', () => {
  const src = Array.from({ length: 30 }, (_, i) => 'func f' + i + '() -> void:\n    pass').join('\n') + '\n';
  const full = indexSymbols(src, scan(src));
  assert.equal(full.truncated, false);
  assert.equal(full.symbols.length, 30);

  const limited = indexSymbols(src, scan(src), { maxSymbols: 5 });
  assert.equal(limited.truncated, true);
  assert.equal(limited.symbols.length, 5);
  assert.deepEqual(limited.symbols.map((s) => s.name), ['f0', 'f1', 'f2', 'f3', 'f4']);
  assert.equal(limited.byName.get('f0').length, 1);
  assert.equal(limited.byName.has('f29'), false);

  const none = indexSymbols(src, scan(src), { maxSymbols: 0 });
  assert.equal(none.truncated, true);
  assert.equal(none.symbols.length, 0);
  assert.equal(MAX_SYMBOLS, 5000);
});

test('byName preserves declaration order for duplicate names', () => {
  const src = 'func dup() -> void:\n    pass\nclass C:\n    func dup() -> void:\n        pass\n';
  const idx = indexSymbols(src, scan(src));
  const list = idx.byName.get('dup');
  assert.equal(list.length, 2);
  assert.equal(list[0].kind, 'function');
  assert.equal(list[1].kind, 'method');
  assert.equal(list[1].container, 'C');
});
