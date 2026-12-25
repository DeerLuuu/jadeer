'use strict';

// T-VSC-P05 / T-VSC-N08 / truncation behaviour for completion.

const { test } = require('node:test');
const assert = require('node:assert/strict');
const tables = require('../../src/vscode/tokenLists');
const { scan } = require('../../src/vscode/scanner');
const { indexSymbols } = require('../../src/vscode/symbols');
const { getCompletionContext, getCompletionCandidates, MAX_COMPLETION_ITEMS } = require('../../src/vscode/completion');

const SRC = [
  'class Player:',
  '    var hp: int = 100',
  '    signal fired(x: int)',
  '    func heal(n: int) -> int:',
  '        return self.hp + n',
  '    func run() -> void:',
  '        self.',
  '        self.hp = 1',
  '        var s: String = "hello print"',
  '        var t: String = prompt("x {hp}")',
  '        # print',
  '        var q: int = 7',
  '        std.',
  '        std.fs.',
  '        std.env.',
  '        std.async.',
  '        std.text.',
  '        std.num.',
  '        std.bytes.',
  '        anything.',
  '        from std.fs import ',
  '        from std.env import ',
  '        from std.async import ',
  '        from std.bytes import ',
  '        from utils import ',
  '        @',
  '        @to',
  '        helper()',
  '        unknownOne()',
  'func helper() -> int:',
  '    return 1',
  'class Other:',
  '    var otherField: int = 1',
  'var gv: int = 0',
  'const GC: int = 1',
  ''
].join('\n');

const scanRes = scan(SRC);
const index = indexSymbols(SRC, scanRes);

function endOf(needle) {
  const i = SRC.indexOf(needle);
  assert.ok(i !== -1, 'marker exists: ' + JSON.stringify(needle));
  return i + needle.length;
}

function candidatesAt(offset) {
  const context = getCompletionContext(SRC, scanRes, offset);
  return { context, candidates: getCompletionCandidates(context, index, tables) };
}

function labels(list) {
  return list.map((c) => c.label);
}

test('P05: top-level context surfaces keywords, implemented types, builtins/std APIs and module-level symbols only', () => {
  const { context, candidates } = candidatesAt(SRC.length);
  assert.equal(context.kind, 'top');
  assert.equal(context.prefix, '');
  assert.equal(context.receiver, null);

  const names = labels(candidates);
  for (const k of tables.KEYWORDS) assert.ok(names.includes(k), 'keyword ' + k);
  for (const t of ['int', 'float', 'bool', 'String', 'void', 'any', 'Array', 'Dictionary', 'Tuple', 'Set', 'Range', 'Callable', 'Task']) {
    assert.ok(names.includes(t), 'type ' + t);
  }
  for (const e of tables.EXCEPTIONS) assert.ok(names.includes(e), 'exception ' + e);
  for (const f of ['print', 'len', 'assert', 'range', 'prompt']) assert.ok(names.includes(f), 'builtin ' + f);
  for (const n of ['read_text', 'write_text', 'args', 'spawn', 'CancelledError']) assert.ok(names.includes(n), 'std api ' + n);
  for (const local of ['Player', 'helper', 'Other', 'gv', 'GC']) assert.ok(names.includes(local), 'local ' + local);

  // Excluded: unimplemented types, @prompt, members, qualified names.
  for (const bad of ['Object', 'LLM', 'Tensor', 'Iterable', 'Iterator', 'Vector2', 'Vector3', 'Vector4', 'Transform2D', 'Transform3D', 'Color', 'Rect2', 'Quaternion', 'Basis']) {
    assert.ok(!names.includes(bad), 'unimplemented type must not be completed: ' + bad);
  }
  for (const bad of ['@prompt', '@export', '@tool', 'std.async.CancelledError', 'hp', 'heal', 'fired', 'otherField', 'local']) {
    assert.ok(!names.includes(bad), 'must not appear at top-level: ' + bad);
  }
  // No duplicates.
  assert.equal(new Set(names).size, names.length);

  const byLabel = new Map(candidates.map((c) => [c.label, c]));
  assert.equal(byLabel.get('func').kind, 'keyword');
  assert.equal(byLabel.get('func').sortGroup, '0_keyword');
  assert.equal(byLabel.get('int').kind, 'type');
  assert.equal(byLabel.get('int').sortGroup, '1_type');
  assert.equal(byLabel.get('BaseException').kind, 'type');
  assert.equal(byLabel.get('print').kind, 'function');
  assert.equal(byLabel.get('print').sortGroup, '2_api');
  assert.ok(byLabel.get('print').insertText.includes('${1:'), 'builtin insertText is a snippet');
  assert.equal(byLabel.get('read_text').detail, 'std.fs.read_text');
  assert.equal(byLabel.get('spawn').detail, 'std.async.spawn');
  assert.equal(byLabel.get('CancelledError').kind, 'type');
  assert.equal(byLabel.get('CancelledError').detail, 'std.async.CancelledError');
  assert.equal(byLabel.get('helper').kind, 'function');
  assert.equal(byLabel.get('helper').sortGroup, '3_local');
  assert.equal(byLabel.get('Player').kind, 'class');
  assert.equal(byLabel.get('gv').kind, 'variable');
  assert.equal(byLabel.get('GC').kind, 'variable');
  assert.equal(byLabel.get('GC').detail, 'const GC: int = 1');
});

test('P05: member contexts — std, std.fs, std.env, std.async, std.text/num/bytes, self, arbitrary receiver', () => {
  // std. → six sub-namespaces as kind type with detail mentioning std.
  {
    const { context, candidates } = candidatesAt(endOf('        std.'));
    assert.equal(context.kind, 'member');
    assert.equal(context.receiver, 'std');
    assert.deepEqual(labels(candidates).sort(), ['async', 'bytes', 'env', 'fs', 'num', 'text']);
    for (const c of candidates) {
      assert.equal(c.kind, 'type');
      assert.ok(c.detail.includes('std'));
      assert.ok(c.documentation && c.documentation.includes('std.' + c.label));
    }
  }
  // std.fs.
  {
    const { context, candidates } = candidatesAt(endOf('        std.fs.'));
    assert.equal(context.receiver, 'std.fs');
    assert.deepEqual(labels(candidates).sort(), ['read_bytes', 'read_text', 'write_bytes', 'write_text']);
    for (const c of candidates) {
      assert.equal(c.kind, 'function');
      assert.equal(c.sortGroup, '2_api');
      assert.equal(c.detail, 'std.fs.' + c.label);
      assert.ok(c.insertText && c.insertText.includes('${'), 'snippet placeholders');
      assert.ok(c.documentation);
    }
  }
  // std.env.
  {
    const { context, candidates } = candidatesAt(endOf('        std.env.'));
    assert.equal(context.receiver, 'std.env');
    assert.deepEqual(labels(candidates), ['args']);
    assert.equal(candidates[0].detail, 'std.env.args');
  }
  // std.async.
  {
    const { context, candidates } = candidatesAt(endOf('        std.async.'));
    assert.equal(context.receiver, 'std.async');
    assert.deepEqual(labels(candidates).sort(), ['CancelledError', 'spawn']);
    const cancelled = candidates.find((c) => c.label === 'CancelledError');
    assert.equal(cancelled.kind, 'type');
    assert.equal(cancelled.detail, 'std.async.CancelledError');
    const spawn = candidates.find((c) => c.label === 'spawn');
    assert.equal(spawn.kind, 'function');
    assert.ok(spawn.insertText.includes('[${1:T}]'));
  }
  // std.text / std.num / std.bytes.
  {
    const text = candidatesAt(endOf('        std.text.'));
    assert.equal(text.context.receiver, 'std.text');
    assert.deepEqual(labels(text.candidates), ['utf8_bytes']);
    assert.equal(text.candidates[0].detail, 'std.text.utf8_bytes');
    const num = candidatesAt(endOf('        std.num.'));
    assert.equal(num.context.receiver, 'std.num');
    assert.deepEqual(labels(num.candidates), ['float_bits']);
    assert.equal(num.candidates[0].detail, 'std.num.float_bits');
    const bytes = candidatesAt(endOf('        std.bytes.'));
    assert.equal(bytes.context.receiver, 'std.bytes');
    assert.deepEqual(labels(bytes.candidates).sort(), ['concat', 'fnv1a64']);
    for (const c of bytes.candidates) {
      assert.equal(c.kind, 'function');
      assert.equal(c.sortGroup, '2_api');
      assert.equal(c.detail, 'std.bytes.' + c.label);
    }
  }
  // self. → own container members only + super.
  {
    const { context, candidates } = candidatesAt(endOf('        self.'));
    assert.equal(context.kind, 'member');
    assert.equal(context.receiver, 'self');
    const names = labels(candidates);
    for (const expected of ['hp', 'fired', 'heal', 'run', 'super']) assert.ok(names.includes(expected), 'self member ' + expected);
    assert.ok(!names.includes('otherField'), 'members of other containers are not offered');
    assert.ok(!names.includes('helper'), 'module-level functions are not members');
    assert.equal(candidates.find((c) => c.label === 'hp').kind, 'field');
    assert.equal(candidates.find((c) => c.label === 'heal').kind, 'method');
    assert.equal(candidates.find((c) => c.label === 'super').kind, 'keyword');
    assert.equal(candidates.find((c) => c.label === 'super').sortGroup, '0_keyword');
    assert.equal(candidates.find((c) => c.label === 'hp').sortGroup, '3_local');
    for (const c of candidates) if (['hp', 'fired', 'heal', 'run'].includes(c.label)) assert.equal(c.sortGroup, '3_local');
  }
  // Arbitrary receiver → every container method (full list + owner in detail).
  {
    const { context, candidates } = candidatesAt(endOf('        anything.'));
    assert.equal(context.receiver, 'anything');
    assert.equal(candidates.length, tables.CONTAINER_METHODS.length);
    assert.equal(candidates.length, 15);
    for (const c of candidates) {
      assert.equal(c.kind, 'method');
      assert.equal(c.sortGroup, '2_api');
      assert.ok(c.detail.includes('.'), 'detail shows owner: ' + c.detail);
      assert.ok(c.documentation);
    }
    assert.ok(candidates.some((c) => c.detail === 'Array.append'));
    assert.ok(candidates.some((c) => c.detail === 'signal.emit'));
    assert.ok(candidates.some((c) => c.detail === 'signal.is_connected'));
    assert.ok(candidates.some((c) => c.detail === 'Dictionary.get'));
  }
});

test('P05: annotation context (with @ in prefix and replaceStart), partial prefix, and no fuzzy filtering in the core', () => {
  {
    const offset = endOf('        @');
    const { context, candidates } = candidatesAt(offset);
    assert.equal(context.kind, 'annotation');
    assert.equal(context.prefix, '@');
    assert.equal(context.replaceStart, offset - 1);
    assert.deepEqual(labels(candidates), ['@export', '@tool']);
    for (const c of candidates) {
      assert.equal(c.kind, 'annotation');
      assert.ok(c.documentation);
      assert.ok(!String(c.insertText).startsWith('@'), 'insertText omits @ because VS Code replaces the word after it');
    }
    assert.ok(!labels(candidates).includes('@prompt'));
  }
  {
    const offset = endOf('        @to');
    const { context, candidates } = candidatesAt(offset);
    assert.equal(context.kind, 'annotation');
    assert.equal(context.prefix, '@to');
    assert.equal(context.replaceStart, offset - 3);
    assert.equal(candidates.length, 2, 'core does not filter by prefix; VS Code filters');
  }
  // Partial member prefix: still a member context, receiver extraction ignores the prefix.
  {
    const partial = 'func f() -> void:\n    self.h';
    const s = scan(partial);
    const idx = indexSymbols(partial, s);
    const ctx = getCompletionContext(partial, s, partial.length);
    assert.equal(ctx.kind, 'member');
    assert.equal(ctx.prefix, 'h');
    assert.equal(ctx.receiver, 'self');
    assert.equal(ctx.replaceStart, partial.length - 1);
    assert.ok(getCompletionCandidates(ctx, idx, tables).some((c) => c.label === 'heal') === false, 'self is not inside a container here');
    const selfOnly = getCompletionCandidates(ctx, idx, tables).map((c) => c.label);
    assert.ok(selfOnly.includes('super'));
  }
  {
    const partial = 'anything.re';
    const s = scan(partial);
    const ctx = getCompletionContext(partial, s, partial.length);
    assert.equal(ctx.kind, 'member');
    assert.equal(ctx.prefix, 're');
    assert.equal(ctx.receiver, 'anything');
    assert.equal(getCompletionCandidates(ctx, indexSymbols(partial, s), tables).length, 15);
  }
});

test('P05: import context resolves std modules and user modules (current document module-level symbols only)', () => {
  {
    const { context, candidates } = candidatesAt(endOf('        from std.fs import '));
    assert.equal(context.kind, 'import');
    assert.equal(context.prefix, '');
    assert.deepEqual(labels(candidates), ['read_text', 'write_text', 'read_bytes', 'write_bytes']);
    assert.equal(candidates[0].detail, 'std.fs.read_text');
    assert.equal(candidates[0].sortGroup, '2_api');
  }
  {
    const { context, candidates } = candidatesAt(endOf('        from std.env import '));
    assert.equal(context.kind, 'import');
    assert.deepEqual(labels(candidates), ['args']);
  }
  {
    const { context, candidates } = candidatesAt(endOf('        from std.async import '));
    assert.equal(context.kind, 'import');
    assert.deepEqual(labels(candidates).sort(), ['CancelledError', 'spawn']);
    assert.equal(candidates.find((c) => c.label === 'CancelledError').kind, 'type');
  }
  {
    const { context, candidates } = candidatesAt(endOf('        from std.bytes import '));
    assert.equal(context.kind, 'import');
    assert.deepEqual(labels(candidates).sort(), ['concat', 'fnv1a64']);
  }
  {
    const { context, candidates } = candidatesAt(endOf('        from utils import '));
    assert.equal(context.kind, 'import');
    assert.equal(context.receiver, 'utils');
    const names = labels(candidates);
    assert.deepEqual(names.sort(), ['GC', 'Other', 'Player', 'gv', 'helper']);
    assert.ok(!names.includes('hp'));
    for (const c of candidates) assert.equal(c.sortGroup, '3_local');
    assert.equal(candidates.find((c) => c.label === 'Other').kind, 'class');
    assert.equal(candidates.find((c) => c.label === 'helper').kind, 'function');
  }
  // Partial name after import keeps the import context and prefix.
  {
    const src = 'from std.fs import re';
    const s = scan(src);
    const ctx = getCompletionContext(src, s, src.length);
    assert.equal(ctx.kind, 'import');
    assert.equal(ctx.prefix, 're');
    assert.equal(ctx.receiver, 'std.fs');
    assert.equal(ctx.replaceStart, src.length - 2);
  }
});

test('N08: string / comment / numeric-literal positions never produce completion candidates', () => {
  // inside a string literal
  {
    const offset = SRC.indexOf('hello print') + 3;
    const { context, candidates } = candidatesAt(offset);
    assert.equal(context.kind, 'none');
    assert.deepEqual(candidates, []);
  }
  // at the end of a word inside a string
  {
    const offset = SRC.indexOf('hello print') + 'hello print'.length;
    assert.equal(getCompletionContext(SRC, scanRes, offset).kind, 'none');
  }
  // inside a comment
  {
    const offset = SRC.indexOf('# print') + 3;
    const { context, candidates } = candidatesAt(offset);
    assert.equal(context.kind, 'none');
    assert.deepEqual(candidates, []);
  }
  // inside a prompt string literal (literal 'x', not in its interpolation)
  {
    const offset = SRC.indexOf('prompt("x {hp}")') + 'prompt("'.length + 1;
    assert.equal(getCompletionContext(SRC, scanRes, offset).kind, 'none');
  }
  // inside the interpolation expression of a prompt string → code context
  {
    const offset = SRC.indexOf('prompt("x {hp}")') + 'prompt("x {hp'.length;
    const ctx = getCompletionContext(SRC, scanRes, offset);
    assert.equal(ctx.kind, 'top');
    assert.equal(ctx.prefix, 'hp');
  }
  // numeric literal interior (numbers are literals; mask=0)
  {
    const offset = SRC.indexOf('var q: int = 7') + 'var q: int = '.length;
    assert.equal(getCompletionContext(SRC, scanRes, offset).kind, 'none');
  }
  // out-of-range / malformed offsets are clamped / fail soft
  assert.equal(getCompletionContext(SRC, scanRes, -5).kind, 'top');
  assert.equal(getCompletionContext(SRC, scanRes, -5).replaceStart, 0);
  assert.equal(getCompletionContext(SRC, scanRes, 1e9).kind, 'top');
  assert.equal(getCompletionContext(SRC, scanRes, 1e9).replaceStart, SRC.length);
  assert.equal(getCompletionContext(SRC, scanRes, NaN).kind, 'none');
  assert.equal(getCompletionContext('', scan(''), 0).kind, 'none');
  assert.equal(getCompletionContext('   \n\t\n', scan('   \n\t\n'), 2).kind, 'none');
  assert.equal(getCompletionContext('abc', null, 3).kind, 'top');
});

test('candidates are JSON-serializable plain objects with only frozen kind/sortGroup vocabulary', () => {
  const allowedKinds = new Set(['keyword', 'type', 'function', 'method', 'field', 'variable', 'class', 'trait', 'interface', 'enum', 'annotation']);
  const allowedGroups = new Set(['0_keyword', '1_type', '2_api', '3_local']);
  const all = [
    ...candidatesAt(SRC.length).candidates,
    ...candidatesAt(endOf('        self.')).candidates,
    ...candidatesAt(endOf('        anything.')).candidates,
    ...candidatesAt(endOf('        from std.fs import ')).candidates,
    ...candidatesAt(endOf('        @')).candidates
  ];
  for (const c of all) {
    assert.deepEqual(Object.keys(c).sort(), ['detail', 'documentation', 'insertText', 'kind', 'label', 'sortGroup']);
    assert.equal(typeof c.label, 'string');
    assert.ok(allowedKinds.has(c.kind), 'kind ' + c.kind);
    assert.ok(allowedGroups.has(c.sortGroup), 'sortGroup ' + c.sortGroup);
    assert.equal(typeof c.detail, 'string');
    assert.ok(c.insertText === null || typeof c.insertText === 'string');
    assert.ok(c.documentation === null || typeof c.documentation === 'string');
    assert.deepEqual(JSON.parse(JSON.stringify(c)), c);
  }
});

test('truncation: MAX_COMPLETION_ITEMS=300, local symbols survive first', () => {
  assert.equal(MAX_COMPLETION_ITEMS, 300);
  const big = { ...tables };
  big.KEYWORDS = Array.from({ length: 400 }, (_, i) => 'kw' + i);
  big.KEYWORD_DOCS = {};
  for (const k of big.KEYWORDS) big.KEYWORD_DOCS[k] = 'doc ' + k;
  big.TYPES = [];
  big.TYPE_DOCS = {};
  big.EXCEPTIONS = [];
  big.BUILTIN_FUNCTIONS = [];
  big.STD_APIS = {};
  big.CONTAINER_METHODS = [];
  const src = Array.from({ length: 8 }, (_, i) => 'var local' + i + ': int = 0').join('\n') + '\n';
  const s = scan(src);
  const idx = indexSymbols(src, s);
  const ctx = getCompletionContext(src, s, src.length);
  assert.equal(ctx.kind, 'top');
  const full = getCompletionCandidates(ctx, idx, big);
  assert.equal(full.length, 300);
  for (let i = 0; i < 8; i++) assert.ok(full.some((c) => c.label === 'local' + i), 'local symbol survives truncation: local' + i);
  assert.equal(full.filter((c) => c.sortGroup === '3_local').length, 8);

  const small = getCompletionCandidates(ctx, idx, big, { maxItems: 5 });
  assert.equal(small.length, 5);
  assert.deepEqual(small.map((c) => c.label).sort(), ['local0', 'local1', 'local2', 'local3', 'local4']);

  const zero = getCompletionCandidates(ctx, idx, big, { maxItems: 0 });
  assert.deepEqual(zero, []);

  // With only a few locals and a global cap, the remaining slots come from the tables.
  const small2 = getCompletionCandidates(ctx, idx, big, { maxItems: 12 });
  assert.equal(small2.length, 12);
  assert.equal(small2.filter((c) => c.sortGroup === '3_local').length, 8);
  assert.equal(small2.filter((c) => c.sortGroup === '0_keyword').length, 4);
});

test('context detection is independent of symbol index and handles missing/empty doc gracefully', () => {
  const s = scan('self.');
  const ctx = getCompletionContext('self.', s, 5);
  assert.equal(ctx.kind, 'member');
  assert.equal(ctx.receiver, 'self');
  assert.deepEqual(getCompletionCandidates(ctx, null, tables).map((c) => c.label), ['super']);
  assert.deepEqual(getCompletionCandidates({ kind: 'none', prefix: '', receiver: null, replaceStart: 0 }, null, tables), []);
  assert.deepEqual(getCompletionCandidates(null, null, tables), []);
  assert.throws(() => getCompletionContext(42, null, 0), TypeError);
});
