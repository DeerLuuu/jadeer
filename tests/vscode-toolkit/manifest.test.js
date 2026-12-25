'use strict';

// T-VSC-P01 / P02 / P14 / N12 — manifest, grammar/snippet regression and
// data-table ↔ grammar synchronisation (contract §3, §7, §11.1, §12).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const path = require('path');
const tables = require('../../src/vscode/tokenLists');

const ROOT = path.resolve(__dirname, '..', '..');
const readJson = (rel) => JSON.parse(fs.readFileSync(path.join(ROOT, rel), 'utf8'));
const readText = (rel) => fs.readFileSync(path.join(ROOT, rel), 'utf8');

const pkg = readJson('package.json');
const grammar = readJson('syntaxes/jadeer.tmLanguage.json');
const snippets = readJson('snippets/jadeer.json');
const languageConfig = readJson('language-configuration.json');

const EXISTING_SNIPPETS = ['main', 'func', 'asyncfunc', 'class', 'classext', 'trait', 'interface', 'try', 'await', 'for', 'import-fs', 'import-env'];
const NEW_SNIPPETS = ['toolfunc', 'exportfield', 'dict', 'set', 'tuple'];
const SETTINGS = {
  'jadeer.lsp.enabled': { type: 'boolean', default: true },
  'jadeer.lsp.nodePath': { type: 'string', default: '' },
  'jadeer.lsp.serverPath': { type: 'string', default: '' },
  'jadeer.lsp.enableDiagnostics': { type: 'boolean', default: true },
  'jadeer.lsp.diagnosticDebounceMs': { type: 'number', default: 300 },
  'jadeer.lsp.checkTimeoutMs': { type: 'number', default: 10000 },
  'jadeer.lsp.maxDocumentChars': { type: 'number', default: 400000 },
  'jadeer.toolkit.cliPath': { type: 'string', default: 'jadeer' },
  'jadeer.toolkit.enableDiagnostics': { type: 'boolean', default: true },
  'jadeer.toolkit.debounceMs': { type: 'number', default: 300 },
  'jadeer.toolkit.checkTimeoutMs': { type: 'number', default: 10000 },
  'jadeer.toolkit.enableFormatting': { type: 'boolean', default: true },
  'jadeer.toolkit.maxAnalysisChars': { type: 'number', default: 400000 }
};
const COMMANDS = ['jadeer.toolkit.checkNow', 'jadeer.toolkit.showOutput', 'jadeer.toolkit.resetService', 'jadeer.lsp.restart'];

test('P01: all four JSON files parse and the language/grammar/snippet wiring points at existing files', () => {
  assert.equal(pkg.contributes.languages.length, 1);
  const lang = pkg.contributes.languages[0];
  assert.equal(lang.id, 'jadeer');
  assert.ok(lang.aliases.includes('Jadeer'));
  assert.deepEqual(lang.extensions, ['.jde']);
  assert.equal(lang.configuration, './language-configuration.json');

  assert.equal(pkg.contributes.grammars.length, 1);
  const gram = pkg.contributes.grammars[0];
  assert.equal(gram.language, 'jadeer');
  assert.equal(gram.scopeName, 'source.jadeer');
  assert.equal(gram.path, './syntaxes/jadeer.tmLanguage.json');

  assert.equal(pkg.contributes.snippets.length, 1);
  const snip = pkg.contributes.snippets[0];
  assert.equal(snip.language, 'jadeer');
  assert.equal(snip.path, './snippets/jadeer.json');

  for (const rel of ['syntaxes/jadeer.tmLanguage.json', 'snippets/jadeer.json', 'language-configuration.json', 'extension.js', 'src/vscode/service.js']) {
    assert.ok(fs.existsSync(path.join(ROOT, rel)), 'referenced file exists: ' + rel);
  }

  // Grammar baseline is intact (highlight-only extras stay; scope names survive).
  assert.equal(grammar.name, 'Jadeer');
  assert.equal(grammar.scopeName, 'source.jadeer');
  assert.deepEqual(grammar.fileTypes, ['jde']);
  for (const key of ['doc-comments', 'comments', 'annotations', 'prompt-call', 'strings', 'declarations', 'keywords', 'types', 'builtins', 'numbers', 'operators']) {
    assert.ok(Object.prototype.hasOwnProperty.call(grammar.repository, key), 'grammar rule present: ' + key);
  }
  // Highlight-only pseudo types are preserved in the grammar (not an implementation claim).
  for (const t of ['Object', 'LLM', 'Tensor', 'Vector2', 'Color', 'Transform2D']) {
    assert.ok(grammar.repository.types.patterns[0].match.includes(t), 'highlight-only type stays in grammar: ' + t);
  }
  // language-configuration baseline
  assert.equal(languageConfig.comments.lineComment, '#');
  assert.deepEqual(languageConfig.brackets, [['{', '}'], ['[', ']'], ['(', ')']]);
  assert.ok(Array.isArray(languageConfig.autoClosingPairs));
  assert.ok(languageConfig.autoClosingPairs.some((p) => p[0] === '"' && p[1] === '"'));
  assert.ok(languageConfig.autoClosingPairs.some((p) => p[0] === "'" && p[1] === "'"));
  assert.equal(typeof languageConfig.indentationRules.increaseIndentPattern, 'string');
  assert.equal(typeof languageConfig.indentationRules.decreaseIndentPattern, 'string');
});

test('P02: keywords are in two-way sync with the grammar keyword regexes', () => {
  const grammarKeywords = new Set();
  for (const pattern of grammar.repository.keywords.patterns) {
    // Patterns look like "\\b(if|elif|...)\\b" or "\\bawait\\b" in the raw JSON;
    // after JSON parsing the regex source has single backslashes.
    let s = String(pattern.match || '').trim();
    if (s.startsWith('\\b')) s = s.slice(2);
    if (s.endsWith('\\b')) s = s.slice(0, -2);
    if (s.startsWith('(') && s.endsWith(')')) s = s.slice(1, -1);
    for (const word of s.split('|')) {
      if (word) grammarKeywords.add(word);
    }
  }
  const tableKeywords = new Set(tables.KEYWORDS);
  assert.deepEqual(Array.from(tableKeywords).sort(), Array.from(grammarKeywords).sort(), 'KEYWORDS must equal the grammar keyword set');
  assert.equal(tables.KEYWORDS.length, 45);
  assert.equal(new Set(tables.KEYWORDS).size, tables.KEYWORDS.length, 'KEYWORDS has no duplicates');
  // Spot check: every keyword also has a hover doc.
  for (const k of tables.KEYWORDS) assert.equal(typeof tables.KEYWORD_DOCS[k], 'string', 'KEYWORD_DOCS covers ' + k);
  assert.deepEqual(Object.keys(tables.KEYWORD_DOCS).sort(), tables.KEYWORDS.slice().sort());
});

test('P02: types / exceptions / builtins in the data tables all exist in the grammar (tokenLists ⊆ grammar)', () => {
  // Collect every regex-ish string in the parsed grammar repository (keywords,
  // types, builtins, prompt-call, declarations, ...).
  const regexTexts = [];
  (function collect(value) {
    if (typeof value === 'string') regexTexts.push(value);
    else if (Array.isArray(value)) value.forEach(collect);
    else if (value && typeof value === 'object') Object.values(value).forEach(collect);
  })(grammar.repository);
  const grammarRegexText = regexTexts.join('\n');
  const baseTypes = tables.TYPES.filter((t) => !tables.EXCEPTIONS.includes(t) && t.indexOf('.') === -1);

  assert.equal(baseTypes.length, 13, '13 implemented base types');
  assert.equal(tables.EXCEPTIONS.length, 19, '19 predefined exception classes');
  // The only qualified type entry is std.async.CancelledError (grammar has no such rule; it is namespace-only).
  const qualified = tables.TYPES.filter((t) => t.indexOf('.') !== -1);
  assert.deepEqual(qualified, ['std.async.CancelledError']);

  for (const t of baseTypes) {
    assert.ok(new RegExp('\\b' + t + '\\b').test(grammarRegexText), 'base type present in grammar regexes: ' + t);
    assert.equal(typeof tables.TYPE_DOCS[t], 'string', 'TYPE_DOCS covers ' + t);
  }
  for (const e of tables.EXCEPTIONS) {
    assert.ok(new RegExp('\\b' + e + '\\b').test(grammarRegexText), 'exception present in grammar regexes: ' + e);
    assert.equal(typeof tables.TYPE_DOCS[e], 'string', 'TYPE_DOCS covers ' + e);
    assert.ok(tables.TYPES.includes(e), 'TYPES includes every exception');
  }
  const typesRegexText = grammar.repository.types.patterns.map((p) => String(p.match || '')).join('\n');
  for (const fn of tables.BUILTIN_FUNCTIONS) {
    const inTypesOrBuiltins = new RegExp('\\b' + fn.name + '\\b').test(typesRegexText);
    const inGrammar = grammarRegexText.includes(fn.name);
    assert.ok(inGrammar || inTypesOrBuiltins, 'builtin present in grammar: ' + fn.name);
  }
  for (const ns of Object.keys(tables.STD_APIS)) {
    for (const entry of tables.STD_APIS[ns]) {
      assert.equal(typeof tables.API_DOCS[entry.name], 'string', 'API_DOCS covers ' + entry.name);
      assert.equal(typeof entry.doc, 'string');
      assert.equal(typeof entry.signature, 'string');
      assert.equal(typeof entry.insert, 'string');
    }
  }
  // Every completion label used by frozen contexts has a doc (hover completeness).
  for (const m of tables.CONTAINER_METHODS) {
    assert.equal(typeof tables.API_DOCS[m.name], 'string', 'API_DOCS covers container method ' + m.name);
    assert.equal(typeof m.owner, 'string');
  }
  assert.deepEqual(tables.ANNOTATIONS, ['@export', '@tool']);
  assert.ok(!tables.ANNOTATIONS.includes('@prompt'));

  // Excluded, unimplemented types / APIs must not be offered.
  for (const bad of ['Object', 'LLM', 'Tensor', 'Iterable', 'Iterator', 'Vector2', 'Vector3', 'Vector4', 'Vector2i', 'Vector3i', 'Vector4i', 'Transform2D', 'Transform3D', 'Color', 'Rect2', 'Quaternion', 'Basis']) {
    assert.ok(!tables.TYPES.includes(bad), 'unimplemented type must not be in TYPES: ' + bad);
    assert.ok(!Object.prototype.hasOwnProperty.call(tables.TYPE_DOCS, bad), 'unimplemented type must not be in TYPE_DOCS: ' + bad);
  }
  assert.ok(!Object.prototype.hasOwnProperty.call(tables.API_DOCS, 'model'));
});

test('P02: std async/text/num/bytes APIs are included and no @prompt / @model completion data exists', () => {
  assert.deepEqual(tables.STD_NAMESPACES, { std: ['fs', 'env', 'async', 'text', 'num', 'bytes'] });
  assert.deepEqual(Object.keys(tables.STD_APIS).sort(), ['std.async', 'std.bytes', 'std.env', 'std.fs', 'std.num', 'std.text']);
  assert.deepEqual(tables.STD_APIS['std.fs'].map((e) => e.name), ['read_text', 'write_text', 'read_bytes', 'write_bytes']);
  assert.deepEqual(tables.STD_APIS['std.env'].map((e) => e.name), ['args']);
  assert.deepEqual(tables.STD_APIS['std.async'].map((e) => e.name), ['spawn', 'CancelledError']);
  assert.ok(tables.STD_APIS['std.async'][0].signature.includes('spawn[T](task)'));
  assert.deepEqual(tables.STD_APIS['std.text'].map((e) => e.name), ['utf8_bytes']);
  assert.deepEqual(tables.STD_APIS['std.num'].map((e) => e.name), ['float_bits']);
  assert.deepEqual(tables.STD_APIS['std.bytes'].map((e) => e.name), ['concat', 'fnv1a64']);
  // Exact frozen counts of the API universe.
  assert.equal(tables.BUILTIN_FUNCTIONS.length, 5);
  assert.deepEqual(tables.BUILTIN_FUNCTIONS.map((e) => e.name), ['print', 'len', 'assert', 'range', 'prompt']);
  assert.equal(tables.CONTAINER_METHODS.length, 15);
  assert.deepEqual(
    tables.CONTAINER_METHODS.filter((m) => m.owner === 'signal').map((m) => m.name).sort(),
    ['connect', 'disconnect', 'emit', 'is_connected']
  );
  assert.deepEqual(
    tables.CONTAINER_METHODS.filter((m) => m.owner === 'Array').map((m) => m.name).sort(),
    ['append', 'pop']
  );
  assert.deepEqual(
    tables.CONTAINER_METHODS.filter((m) => m.owner === 'String').map((m) => m.name).sort(),
    ['ends_with', 'split', 'starts_with', 'trim']
  );
});

test('P14: exactly 12 existing + 5 new snippets, unique prefixes, string-array bodies', () => {
  const entries = Object.entries(snippets);
  assert.equal(entries.length, 17);
  const prefixes = entries.map(([, s]) => s.prefix);
  for (const prefix of prefixes) assert.equal(typeof prefix, 'string');
  assert.equal(new Set(prefixes).size, prefixes.length, 'snippet prefixes are unique');
  assert.deepEqual(prefixes.slice().sort(), [...EXISTING_SNIPPETS, ...NEW_SNIPPETS].sort());
  for (const p of EXISTING_SNIPPETS) assert.ok(prefixes.includes(p), 'existing snippet kept: ' + p);
  for (const p of NEW_SNIPPETS) assert.ok(prefixes.includes(p), 'new snippet added: ' + p);
  for (const [name, s] of entries) {
    assert.ok(Array.isArray(s.body), name + ' body is an array');
    assert.ok(s.body.length > 0);
    for (const line of s.body) assert.equal(typeof line, 'string', name + ' body lines are strings');
    assert.equal(typeof s.description, 'string', name + ' has a description');
  }
  const tool = entries.find(([, s]) => s.prefix === 'toolfunc')[1];
  const toolBody = tool.body.join('\n');
  assert.ok(toolBody.includes('@tool'));
  assert.ok(toolBody.includes('func ${1:name}(${2:x: int}) -> ${3:int}:'));
  assert.ok(tool.body.some((l) => l.startsWith('    ')), 'toolfunc has an indented body placeholder');
  assert.ok(toolBody.includes('## @param'));
  assert.ok(toolBody.includes('## @return'));
  const exp = entries.find(([, s]) => s.prefix === 'exportfield')[1];
  assert.deepEqual(exp.body, ['@export', 'var ${1:field}: ${2:int} = ${3:0}']);
  // No snippet for unimplemented syntax.
  const allText = JSON.stringify(snippets);
  assert.ok(!allText.includes('@model'));
  assert.ok(!allText.includes('std.ai'));
  assert.ok(!allText.includes('?.'));
});

test('manifest: settings match the frozen table exactly (keys / types / defaults)', () => {
  const conf = pkg.contributes.configuration;
  assert.equal(conf.title, 'Jadeer Toolkit');
  const props = conf.properties;
  assert.deepEqual(Object.keys(props).sort(), Object.keys(SETTINGS).sort());
  for (const [key, expected] of Object.entries(SETTINGS)) {
    assert.equal(props[key].type, expected.type, key + ' type');
    assert.deepEqual(props[key].default, expected.default, key + ' default');
    assert.equal(typeof props[key].description, 'string', key + ' has a description');
  }
});

test('manifest: four commands (three legacy + jadeer.lsp.restart), activation, engines, main and no third-party dependencies', () => {
  const cmds = pkg.contributes.commands;
  assert.equal(cmds.length, 4);
  assert.deepEqual(cmds.map((c) => c.command), COMMANDS);
  const titles = Object.fromEntries(cmds.map((c) => [c.command, c.title]));
  assert.equal(titles['jadeer.toolkit.checkNow'], 'Jadeer: Check Now');
  assert.equal(titles['jadeer.toolkit.showOutput'], 'Jadeer: Show Toolkit Output');
  assert.equal(titles['jadeer.toolkit.resetService'], 'Jadeer: Reset Toolkit Service');
  assert.equal(titles['jadeer.lsp.restart'], 'Jadeer: Restart LSP Server');

  assert.deepEqual(pkg.activationEvents, ['onLanguage:jadeer']);
  assert.equal(pkg.engines.vscode, '^1.80.0');
  assert.equal(pkg.main, './extension.js');
  assert.equal(pkg.publisher, 'jadeer');
  assert.equal(pkg.version, '0.11.0');
  assert.equal(pkg.dependencies, undefined, 'no runtime dependencies');
  assert.equal(pkg.devDependencies, undefined, 'no dev dependencies');
  assert.ok(!('dependencies' in pkg));
  assert.ok(!('devDependencies' in pkg));
  assert.ok(!fs.existsSync(path.join(ROOT, 'package-lock.json')), 'no npm lockfile introduced');
});

test('N12: src/vscode/** never requires vscode (grep-level static assertion); extension.js only goes through the service facade', () => {
  const coreDir = path.join(ROOT, 'src', 'vscode');
  const files = fs.readdirSync(coreDir).filter((f) => f.endsWith('.js'));
  assert.ok(files.length >= 11, 'core modules exist: ' + files.length);
  for (const f of files) {
    const text = fs.readFileSync(path.join(coreDir, f), 'utf8');
    assert.ok(!/require\s*\(\s*['"]vscode['"]\s*\)/.test(text), f + ' must not require vscode');
    assert.ok(!/from\s+['"]vscode['"]/.test(text), f + ' must not import vscode');
    assert.ok(!/\bnew\s+Function\s*\(/.test(text) && !/\beval\s*\(/.test(text), f + ' must not use eval/new Function');
  }
  const expectedModules = ['tokenLists.js', 'scanner.js', 'symbols.js', 'completion.js', 'hover.js', 'definition.js', 'documentSymbols.js', 'folding.js', 'formatting.js', 'checkCli.js', 'service.js'];
  for (const m of expectedModules) assert.ok(files.includes(m), 'core module exists: ' + m);

  const ext = fs.readFileSync(path.join(ROOT, 'extension.js'), 'utf8');
  // extension.js must not bypass the narrow facade: only service.js may be required from src/vscode.
  const coreRequires = Array.from(ext.matchAll(/require\s*\(\s*['"](\.\/src\/vscode\/[^'"]+)['"]\s*\)/g)).map((m) => m[1]);
  assert.ok(coreRequires.length > 0, 'activate loads the service facade');
  for (const r of coreRequires) assert.equal(r, './src/vscode/service', 'extension.js only requires the service facade, got ' + r);
  for (const m of ['scanner', 'symbols', 'completion', 'hover', 'definition', 'documentSymbols', 'folding', 'formatting', 'checkCli', 'tokenLists']) {
    assert.ok(!new RegExp("require\\s*\\(\\s*['\"](\\./|\\.\\./)*(src/vscode/)?" + m + "(\\.js)?['\"]\\s*\\)").test(ext), 'extension.js must not require ' + m + ' directly');
  }
  // It also must not define its own language data tables (single source of truth).
  assert.ok(!/const\s+KEYWORDS\s*=/.test(ext), 'extension.js has no KEYWORDS table');
  assert.ok(!/const\s+TYPES\s*=/.test(ext), 'extension.js has no TYPES table');
  assert.ok(!/const\s+ANNOTATIONS\s*=/.test(ext), 'extension.js has no ANNOTATIONS table');
  // Top-level require('vscode') would break plain-Node tests of createProviders: it is loaded lazily in activate.
  assert.ok(!/^\s*(?:const|let|var)\s+\w+\s*=\s*require\s*\(\s*['"]vscode['"]\s*\)/m.test(ext), 'vscode is required lazily inside activate');
});

test('manifest scripts: npm test runs the Node test entry; extension entry exports the frozen API', () => {
  assert.equal(pkg.scripts.test, 'node tests/vscode-toolkit/run.js');
  const ext = require('../../extension.js');
  assert.deepEqual(Object.keys(ext).sort(), ['activate', 'createProviders', 'deactivate']);
  assert.equal(typeof ext.activate, 'function');
  assert.equal(typeof ext.deactivate, 'function');
  assert.equal(typeof ext.createProviders, 'function');
  assert.equal(ext.createProviders.length, 3);
});
