'use strict';

// T-VSC-P08 (document symbols / outline tree).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const { scan } = require('../../src/vscode/scanner');
const { indexSymbols } = require('../../src/vscode/symbols');
const { getDocumentSymbols } = require('../../src/vscode/documentSymbols');

const SRC = [
  '## Adds two values.',
  'func add(a: int, b: int) -> int:',
  '    return a + b',
  '',
  'class Player:',
  '    var hp: int = 100',
  '    signal fired(x: int)',
  '    func _init(hp: int):',
  '        self.hp = hp',
  '    static func describe() -> String:',
  '        return self.name',
  '    func abstractOne() -> float',
  '    enum Mode { FAST, SLOW }',
  '',
  'enum Color {',
  '    RED,',
  '    GREEN = 3,',
  '    BLUE',
  '}',
  '',
  'var g: int = 0',
  'const K: int = 1',
  'signal topSig(x: int)',
  '',
  'func main() -> void:',
  '    print(add(1, 2))',
  ''
].join('\n');

test('P08: outline hierarchy and declaration order', () => {
  const tree = getDocumentSymbols(SRC, scan(SRC));
  assert.deepEqual(tree.map((n) => n.name), ['add', 'Player', 'Color', 'g', 'K', 'topSig', 'main']);
  assert.deepEqual(tree.map((n) => n.kind), ['function', 'class', 'enum', 'variable', 'const', 'signal', 'function']);

  const player = tree[1];
  assert.deepEqual(player.children.map((n) => n.name), ['hp', 'fired', '_init', 'describe', 'abstractOne', 'Mode']);
  assert.deepEqual(player.children.map((n) => n.kind), ['field', 'signal', 'method', 'method', 'method', 'enum']);
  const mode = player.children[5];
  assert.equal(mode.kind, 'enum');
  assert.deepEqual(mode.children.map((n) => n.name), ['FAST', 'SLOW']);
  assert.deepEqual(mode.children.map((n) => n.kind), ['enumMember', 'enumMember']);

  const color = tree[2];
  assert.deepEqual(color.children.map((n) => n.name), ['RED', 'GREEN', 'BLUE']);
  assert.ok(color.children.every((n) => n.kind === 'enumMember'));

  // Module-level declarations stay roots; no children arrays aliasing.
  assert.deepEqual(tree[0].children, []);
  assert.notEqual(tree[0].children, tree[1].children);
});

test('P08: ranges come from the symbol block, selectionRanges from the declaration name; selection is inside range', () => {
  const idx = indexSymbols(SRC, scan(SRC));
  const tree = getDocumentSymbols(SRC, scan(SRC));
  const lines = SRC.split('\n');

  function walk(nodes, visit) {
    for (const n of nodes) { visit(n); walk(n.children, visit); }
  }

  walk(tree, (node) => {
    const sym = idx.symbols.find((s) => s.name === node.name && s.kind === node.kind && s.headerLine === node.selectionRange.startLine);
    assert.ok(sym, 'node matches a symbol: ' + node.name);
    assert.equal(node.range.startLine, sym.blockStartLine, 'range.startLine ' + node.name);
    assert.equal(node.range.endLine, sym.blockEndLine, 'range.endLine ' + node.name);
    assert.equal(node.range.startCharacter, 0);
    let lineText = lines[node.range.endLine];
    if (lineText.endsWith('\r')) lineText = lineText.slice(0, -1);
    assert.equal(node.range.endCharacter, lineText.length, 'range.endCharacter ' + node.name);
    assert.equal(node.selectionRange.startLine, sym.headerLine);
    assert.equal(node.selectionRange.endLine, sym.headerLine);
    const nameText = lines[sym.headerLine].slice(node.selectionRange.startCharacter, node.selectionRange.endCharacter);
    assert.equal(nameText, sym.name);
    assert.equal(SRC.slice(sym.nameRange.start, sym.nameRange.end), sym.name);
    // VS Code requires selectionRange ⊆ range.
    const afterStart = node.selectionRange.startLine > node.range.startLine ||
      (node.selectionRange.startLine === node.range.startLine && node.selectionRange.startCharacter >= node.range.startCharacter);
    const beforeEnd = node.selectionRange.endLine < node.range.endLine ||
      (node.selectionRange.endLine === node.range.endLine && node.selectionRange.endCharacter <= node.range.endCharacter);
    assert.ok(afterStart && beforeEnd, 'selectionRange inside range for ' + node.name);
    assert.ok(Array.isArray(node.children));
  });

  const player = tree[1];
  assert.equal(player.range.startLine, 4);
  assert.equal(player.range.endLine, 12);
  assert.deepEqual(player.selectionRange, { startLine: 4, startCharacter: 6, endLine: 4, endCharacter: 12 });

  const add = tree[0];
  assert.equal(add.range.startLine, 1);
  assert.equal(add.range.endLine, 2);
  assert.deepEqual(add.selectionRange, { startLine: 1, startCharacter: 5, endLine: 1, endCharacter: 8 });

  const green = colorChild(tree, 'GREEN');
  assert.deepEqual(green.range, { startLine: 16, startCharacter: 0, endLine: 16, endCharacter: '    GREEN = 3,'.length });
  assert.deepEqual(green.selectionRange, { startLine: 16, startCharacter: 4, endLine: 16, endCharacter: 9 });
});

function colorChild(tree, name) {
  const color = tree.find((n) => n.name === 'Color');
  return color.children.find((n) => n.name === name);
}

test('P08: empty / whitespace documents produce an empty tree; JSON round-trip is plain data', () => {
  assert.deepEqual(getDocumentSymbols('', scan('')), []);
  assert.deepEqual(getDocumentSymbols('   \n\t\n', scan('   \n\t\n')), []);
  const tree = getDocumentSymbols(SRC, scan(SRC));
  assert.deepEqual(JSON.parse(JSON.stringify(tree)), tree);
  assert.throws(() => getDocumentSymbols(123, null), TypeError);
  // malformed scan falls back to an internal scan
  assert.equal(getDocumentSymbols(SRC, null).length, tree.length);
});
