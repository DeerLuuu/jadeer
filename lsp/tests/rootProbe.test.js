'use strict';

// lsp/rootProbe.js: import-resolution-first project root detection (§6.5),
// including the app/lib counter-example to "nearest main.jde".

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const path = require('path');

const rootProbe = require('../rootProbe');
const { REPO_ROOT, makeTempDir, removeDir, writeFile } = require('./helpers/tmp');

test('extractAbsoluteImports: from-imports and plain imports, skipping std and relative modules', () => {
  const text = [
    'from lib.util import helper',
    'import a.b as c',
    'from std.fs import read',
    'from .rel import x',
    'from ..up import y',
    'from std import something',
    'import lone',
    'from lib.util import again',
    ''
  ].join('\n');
  const imports = rootProbe.extractAbsoluteImports(text);
  assert.deepEqual(imports, ['lib.util', 'a.b', 'lone']);
});

test('extractAbsoluteImports: strings and comments never contribute tokens', () => {
  const text = [
    '# from fake.x import y',
    'func main() -> void:',
    '    print("from nope.x import z")',
    '    # import hidden.x',
    '    # from also.bad import thing',
    '    print("import bad.module")',
    ''
  ].join('\n');
  assert.deepEqual(rootProbe.extractAbsoluteImports(text), []);
});

test('extractAbsoluteImports: multi-line from-import and plain import; no false capture of imported names', () => {
  const text = [
    'from lib.util import (',
    '    helper,',
    '    other',
    ')',
    'import pkg.sub as alias',
    'import pkg.sub.deep',
    ''
  ].join('\n');
  // The scanner sees identifier tokens after the import keyword; only dotted
  // module specs are captured (never a bare imported name after `from ... import`).
  const imports = rootProbe.extractAbsoluteImports(text);
  assert.ok(imports.includes('lib.util'));
  assert.ok(imports.includes('pkg.sub'));
  assert.ok(imports.includes('pkg.sub.deep'));
  assert.ok(!imports.includes('helper'));
  assert.ok(!imports.includes('alias'));
});

test('findProjectRoot: repository fixtures (compiler/src, app/lib project, arr_methods project)', () => {
  const compilerMain = path.join(REPO_ROOT, 'compiler', 'src', 'main.jde');
  const compilerText = fs.readFileSync(compilerMain, 'utf8');
  assert.equal(rootProbe.findProjectRoot(compilerMain, compilerText).toLowerCase(), path.join(REPO_ROOT, 'compiler', 'src').toLowerCase());

  const projApp = path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'proj', 'app', 'main.jde');
  const projText = fs.readFileSync(projApp, 'utf8');
  assert.equal(rootProbe.findProjectRoot(projApp, projText).toLowerCase(), path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'proj').toLowerCase());

  const arrMain = path.join(REPO_ROOT, 'compiler', 'fixtures', 'arr_methods_t7_project', 'main.jde');
  const arrText = fs.readFileSync(arrMain, 'utf8');
  assert.equal(rootProbe.findProjectRoot(arrMain, arrText).toLowerCase(), path.dirname(arrMain).toLowerCase());
});

test('findProjectRoot: import resolution wins over a nearer main.jde (app/lib layout)', () => {
  const tmp = makeTempDir();
  try {
    const app = path.join(tmp, 'app');
    const lib = path.join(tmp, 'lib');
    fs.mkdirSync(app, { recursive: true });
    fs.mkdirSync(lib, { recursive: true });
    writeFile(path.join(lib, 'util.jde'), 'func helper() -> int:\n    return 1\n');
    // The nearest main.jde is in app/, but the absolute import only resolves at tmp/.
    writeFile(path.join(app, 'main.jde'), 'func main() -> void:\n    print("hi")\n');
    const entry = path.join(app, 'entry.jde');
    const text = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n';
    writeFile(entry, text);
    assert.equal(rootProbe.findProjectRoot(entry, text).toLowerCase(), tmp.toLowerCase());
    // The same layout without any main.jde still resolves through imports.
    fs.rmSync(path.join(app, 'main.jde'));
    assert.equal(rootProbe.findProjectRoot(entry, text).toLowerCase(), tmp.toLowerCase());
  } finally {
    removeDir(tmp);
  }
});

test('findProjectRoot: fallback to nearest main.jde when imports do not resolve / are absent', () => {
  const tmp = makeTempDir();
  try {
    const app = path.join(tmp, 'app');
    fs.mkdirSync(app, { recursive: true });
    writeFile(path.join(tmp, 'main.jde'), 'func main() -> void:\n    print("root")\n');
    const badText = 'from lib.utill import helper\nfunc main() -> void:\n    print(helper())\n';
    // misspelled absolute import on a non-main file: (a) fails at every
    // ancestor → (b) nearest main.jde = tmp.
    const other = path.join(app, 'other.jde');
    writeFile(other, badText);
    assert.equal(rootProbe.findProjectRoot(other, badText).toLowerCase(), tmp.toLowerCase());

    // A file named main.jde makes its own directory the nearest main.jde root
    // whenever the import-resolution step fails.
    const badMain = path.join(app, 'main.jde');
    writeFile(badMain, badText);
    assert.equal(rootProbe.findProjectRoot(badMain, badText).toLowerCase(), app.toLowerCase());
    // ...which also becomes the nearest main.jde ancestor for its siblings.
    assert.equal(rootProbe.findProjectRoot(other, badText).toLowerCase(), app.toLowerCase());

    // no imports at all + nearest main.jde is the file's own directory
    const nested = path.join(tmp, 'app', 'deep', 'main.jde');
    const nestedText = 'func main() -> void:\n    print("deep")\n';
    writeFile(nested, nestedText);
    assert.equal(rootProbe.findProjectRoot(nested, nestedText).toLowerCase(), path.dirname(nested).toLowerCase());
  } finally {
    removeDir(tmp);
  }
});

test('findProjectRoot: misspelled import with no main.jde → null (single-file); std-only imports are ignored', () => {
  const tmp = makeTempDir();
  try {
    const entry = path.join(tmp, 'a', 'b', 'entry.jde');
    fs.mkdirSync(path.dirname(entry), { recursive: true });
    const badText = 'from lib.utll import helper\nfunc main() -> void:\n    print(helper())\n';
    writeFile(entry, badText);
    assert.equal(rootProbe.findProjectRoot(entry, badText), null);
    const stdText = 'from std.fs import read\nfunc main() -> void:\n    print("hi")\n';
    writeFile(entry, stdText);
    assert.equal(rootProbe.findProjectRoot(entry, stdText), null);
    // a lone standalone file without imports/main.jde → single-file mode
    const single = path.join(tmp, 'lonely.jde');
    writeFile(single, 'func main() -> void:\n    print("hi")\n');
    assert.equal(rootProbe.findProjectRoot(single, fs.readFileSync(single, 'utf8')), null);
  } finally {
    removeDir(tmp);
  }
});

test('findProjectRoot: main.jde that is a directory does not count as a hit', () => {
  const tmp = makeTempDir();
  try {
    fs.mkdirSync(path.join(tmp, 'a', 'main.jde'), { recursive: true }); // directory named main.jde
    const entry = path.join(tmp, 'a', 'b', 'x.jde');
    const text = 'func main() -> void:\n    print("hi")\n';
    writeFile(entry, text);
    assert.equal(rootProbe.findProjectRoot(entry, text), null);
  } finally {
    removeDir(tmp);
  }
});

test('findProjectRoot: at most 12 ancestor directories are searched (dir itself included)', () => {
  const tmp = makeTempDir();
  try {
    let dir = tmp;
    for (let i = 1; i <= 12; i++) {
      dir = path.join(dir, 'l' + i);
      fs.mkdirSync(dir);
    }
    const entry = path.join(dir, 'x.jde');
    const text = 'func main() -> void:\n    print("hi")\n';
    writeFile(entry, text);
    // ancestors = l12, l11, ..., l1 (12 entries); tmp (the 13th) is NOT searched.
    writeFile(path.join(tmp, 'main.jde'), 'func main() -> void:\n    print("tmp")\n');
    assert.equal(rootProbe.findProjectRoot(entry, text), null);
    // A main.jde inside l1 (the 12th ancestor) is found.
    const l1 = path.join(tmp, 'l1');
    writeFile(path.join(l1, 'main.jde'), 'func main() -> void:\n    print("l1")\n');
    assert.equal(rootProbe.findProjectRoot(entry, text).toLowerCase(), l1.toLowerCase());

    // Import resolution also stops after 12 ancestors.
    const importText = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n';
    writeFile(entry, importText);
    fs.rmSync(path.join(l1, 'main.jde'));
    removeDir(path.join(l1)); // no main.jde anywhere in the 12 ancestors now
    assert.equal(rootProbe.findProjectRoot(entry, importText), null);
    writeFile(path.join(tmp, 'lib', 'util.jde'), 'func helper() -> int:\n    return 1\n');
    assert.equal(rootProbe.findProjectRoot(entry, importText), null, 'tmp/lib is beyond the 12-ancestor window');
    // Put the library at the 12th ancestor level → resolves.
    writeFile(path.join(l1, 'lib', 'util.jde'), 'func helper() -> int:\n    return 1\n');
    assert.equal(rootProbe.findProjectRoot(entry, importText).toLowerCase(), l1.toLowerCase());
  } finally {
    removeDir(tmp);
  }
});

test('ancestorsOf: includes the file directory and stops at a filesystem root', () => {
  const file = path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'proj', 'app', 'main.jde');
  const list = rootProbe.ancestorsOf(file, 12);
  // The repo path is shallower than 12 levels: the list stops at the drive root.
  assert.equal(list[list.length - 1], path.parse(file).root);
  assert.ok(list.length <= 12);
  assert.equal(list[0].toLowerCase(), path.dirname(file).toLowerCase());
  assert.equal(list[1].toLowerCase(), path.dirname(path.dirname(file)).toLowerCase());
  // A synthetic deep path is capped at exactly 12 entries (dir included).
  const deep = path.join(path.parse(file).root, 'd1', 'd2', 'd3', 'd4', 'd5', 'd6', 'd7', 'd8', 'd9', 'd10', 'd11', 'd12', 'd13', 'x.jde');
  const capped = rootProbe.ancestorsOf(deep, 12);
  assert.equal(capped.length, 12);
  assert.equal(capped[0], path.dirname(deep));
  assert.equal(capped[11], path.join(path.parse(file).root, 'd1', 'd2'));
  const root = path.parse(file).root;
  const atRoot = rootProbe.ancestorsOf(path.join(root, 'x.jde'), 12);
  assert.equal(atRoot[atRoot.length - 1], root);
  assert.ok(atRoot.length <= 12);
});
