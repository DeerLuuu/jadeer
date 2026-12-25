'use strict';

// DIAG: native diagnostics through the real LSP server + the real
// build/Release/jadeer.exe, plus deterministic fake-CLI children through the
// official createServer({ spawnImpl }) seam for timeouts, bad output,
// concurrency and stale-result scenarios.

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const { spawnRealServer, startInProcessServer, REPO_ROOT } = require('../lib/peer');
const reference = require('../lib/reference');
const {
  fileUri, virtualUri, makeTempDir, removeTree, writeFile, snapshotTree, sha256File,
  listJadeerLspTempDirs, sleep, waitUntil, median
} = require('../lib/util');
const { createScriptedSpawn, createRealSpawnRecorder, respondDocument, makeDoc, diag, okDoc } = require('../lib/fakeCli');
const positions = require(path.join(REPO_ROOT, 'lsp', 'positions.js'));
const diagnosticsModule = require(path.join(REPO_ROOT, 'lsp', 'diagnostics.js'));

const NATIVE = path.join(REPO_ROOT, 'build', 'Release', 'jadeer.exe');
const FIX = path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json');
const HELLO = path.join(FIX, 'hello.jde');
const SEMA = path.join(FIX, 'sema_undefined.jde');
const PROJ = path.join(FIX, 'proj');
const PROJ_MAIN = path.join(PROJ, 'app', 'main.jde');
const PROJ_UTIL = path.join(PROJ, 'lib', 'util.jde');
const FAKE_CLI = path.join('C:\\', 'fake-t5', 'jadeer.exe');

function native(args, timeout) {
  const r = spawnSync(NATIVE, ['check'].concat(args).concat(['--json']), {
    encoding: 'utf8', windowsHide: true, timeout: timeout || 30000, maxBuffer: 64 * 1024 * 1024
  });
  let doc = null;
  try { doc = r.stdout ? JSON.parse(r.stdout) : null; } catch (_) { doc = null; }
  return { code: r.status, stdout: r.stdout || '', stderr: r.stderr || '', doc };
}

function readText(file) { return fs.readFileSync(file, 'utf8'); }

async function withRealDiagServer(fn, extraInit) {
  const peer = spawnRealServer();
  try {
    const init = await peer.initialize(Object.assign({
      enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000
    }, extraInit || {}));
    assert.ok(init.result, 'initialize failed: ' + JSON.stringify(init.error));
    return await fn(peer);
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1500)]);
  }
}

async function withInProcess(fn, options) {
  const o = options || {};
  const peer = startInProcessServer({ spawnImpl: o.spawnImpl, features: o.features });
  try {
    const init = await peer.initialize(Object.assign({
      enableDiagnostics: true, cliPath: FAKE_CLI, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000
    }, o.init || {}));
    assert.ok(init.result, 'initialize failed: ' + JSON.stringify(init.error));
    return await fn(peer);
  } finally {
    peer.dispose();
  }
}

function okEcho(call) {
  const i = call.args.indexOf('--sema-root');
  if (i >= 0) return makeDoc({ mode: 'project', semaRoot: call.args[i + 1], entry: call.args[1], module: 'main' });
  return makeDoc({ entry: call.args[1], module: 'main' });
}

async function assertNoNewTempDirs(baseline, timeoutMs) {
  const ok = await waitUntil(() => listJadeerLspTempDirs().filter((d) => !baseline.includes(d)).length === 0, timeoutMs || 2500, 30);
  const now = listJadeerLspTempDirs();
  const added = now.filter((d) => !baseline.includes(d));
  assert.ok(ok && added.length === 0, 'leftover jadeer-lsp-* temp dirs: ' + JSON.stringify(added));
}

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

function assertNativePresent() {
  assert.ok(fs.existsSync(NATIVE), 'real native CLI must exist: ' + NATIVE);
}

// --------------------------------------------------------------- real native

test('D01', 'didOpen hello.jde (real CLI exit 0) publishes [] with the document version', async () => {
  assertNativePresent();
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(HELLO);
    await peer.open(uri, readText(HELLO), 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.deepStrictEqual(msg.params.diagnostics, []);
    assert.strictEqual(msg.params.version, 1);
    const direct = native([HELLO]);
    assert.strictEqual(direct.code, 0);
    assert.strictEqual(direct.doc.ok, true);
    assert.deepStrictEqual(direct.doc.diagnostics, []);
  });
});

test('D02/POS16', 'sema_undefined.jde: UndefinedName mapped exactly (range, severity, code, source, message, data)', async () => {
  assertNativePresent();
  const text = readText(SEMA);
  const direct = native([SEMA]);
  assert.strictEqual(direct.code, 4);
  assert.strictEqual(direct.doc.ok, false);
  assert.strictEqual(direct.doc.diagnostics.length, 1);
  const nativeDiag = direct.doc.diagnostics[0];
  assert.strictEqual(nativeDiag.code, 'UndefinedName');
  assert.deepStrictEqual(nativeDiag.span, { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 });
  const expected = [reference.diagnostic(text, nativeDiag)];
  assert.deepStrictEqual(expected[0].range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(SEMA);
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.deepStrictEqual(msg.params.diagnostics, expected);
    const d = msg.params.diagnostics[0];
    assert.strictEqual(d.code, 'UndefinedName');
    assert.strictEqual(d.severity, 1);
    assert.strictEqual(d.source, 'jadeer-cli');
    assert.strictEqual(d.message, "undefined name 'undefined_name'");
    assert.deepStrictEqual(d.data, { phase: 'sema', module: 'sema_undefined' });
    assert.deepStrictEqual(Object.keys(d).sort(), ['code', 'data', 'message', 'range', 'severity', 'source']);
    assert.ok(!('tags' in d) && !('relatedInformation' in d) && !('codeDescription' in d));
  });
});

test('D03/POS05', 'emoji source: native span 2:16–2:30 maps to LSP (1,16)–(1,30), not the naive -1 range', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const text = 'func main() -> void:\n    print("😀", undefined_name)\n';
  const file = writeFile(dir, 'emoji.jde', text);
  const direct = native([file]);
  assert.strictEqual(direct.code, 4);
  const nd = direct.doc.diagnostics.find((d) => d.code === 'UndefinedName');
  assert.deepStrictEqual(nd.span, { startLine: 2, startColumn: 16, endLine: 2, endColumn: 30 });
  const expected = [reference.diagnostic(text, nd)];
  const range = expected[0].range;
  assert.deepStrictEqual(range, { start: { line: 1, character: 16 }, end: { line: 1, character: 30 } });
  assert.strictEqual(text.slice(reference.positionToOffset(text, range.start), reference.positionToOffset(text, range.end)), 'undefined_name');
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(file);
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 10000);
    assert.deepStrictEqual(msg.params.diagnostics, expected);
  });
  removeTree(dir);
});

test('D04/POS16', 'CRLF source: diagnostic range ignores \\r and keeps the 0-based line', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const text = 'func main() -> void:\r\n    print(undefined_name)\r\n';
  const file = writeFile(dir, 'crlf.jde', text);
  const direct = native([file]);
  assert.strictEqual(direct.code, 4);
  const nd = direct.doc.diagnostics[0];
  assert.deepStrictEqual(nd.span, { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 });
  const expected = [reference.diagnostic(text, nd)];
  assert.deepStrictEqual(expected[0].range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(file);
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 10000);
    assert.deepStrictEqual(msg.params.diagnostics, expected);
  });
  removeTree(dir);
});

test('D05', 'app/lib project: import-resolution root (proj), argv carries --sema-root, other-file diagnostic filtered -> []', async () => {
  assertNativePresent();
  const text = readText(PROJ_MAIN);
  const root = PROJ;
  const direct = native([PROJ_MAIN, '--sema-root', root]);
  assert.strictEqual(direct.code, 4);
  assert.strictEqual(direct.doc.mode, 'project');
  assert.ok(direct.doc.diagnostics.length >= 1, 'native reports a diagnostic in lib.util');
  assert.ok(direct.doc.diagnostics.every((d) => path.resolve(d.file).toLowerCase() !== path.resolve(PROJ_MAIN).toLowerCase()), 'no diagnostic for the trigger file itself');
  const rec = createRealSpawnRecorder();
  await withInProcess(async (peer) => {
    const uri = fileUri(PROJ_MAIN);
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 15000);
    assert.deepStrictEqual(msg.params.diagnostics, [], 'diagnostics belonging to lib.util are not published for app/main.jde');
    assert.strictEqual(rec.calls.length, 1);
    const args = rec.calls[0].args;
    assert.strictEqual(rec.calls[0].exe, NATIVE);
    assert.strictEqual(args[0], 'check');
    assert.strictEqual(args[1], PROJ_MAIN);
    assert.strictEqual(args[2], '--sema-root');
    assert.strictEqual(path.resolve(args[3]).toLowerCase(), path.resolve(PROJ).toLowerCase());
    assert.strictEqual(args[4], '--json');
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D06/POS16', 'opening proj/lib/util.jde publishes its own UndefinedName at (1,11)-(1,22)', async () => {
  assertNativePresent();
  const text = readText(PROJ_UTIL);
  const direct = native([PROJ_UTIL]);
  assert.strictEqual(direct.code, 4);
  const nd = direct.doc.diagnostics.find((d) => d.code === 'UndefinedName');
  assert.ok(nd, 'native single-file check reports UndefinedName');
  assert.deepStrictEqual(nd.span, { startLine: 2, startColumn: 12, endLine: 2, endColumn: 23 });
  const expected = [reference.diagnostic(text, nd)];
  assert.deepStrictEqual(expected[0].range, { start: { line: 1, character: 11 }, end: { line: 1, character: 22 } });
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(PROJ_UTIL);
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.deepStrictEqual(msg.params.diagnostics, expected);
  });
});

test('D07', 'project-root matrix: import-resolution first, then nearest main.jde, else single-file', async () => {
  assertNativePresent();
  const tmp = makeTempDir();
  // (4) temp file with no import and no main.jde ancestor
  const single = writeFile(tmp, 'plain/thing.jde', 'func main() -> void:\n    print(1)\n');
  // (5) app/lib layout with a misspelled absolute import: fallback nearest main.jde = app
  const badApp = writeFile(tmp, 'proj5/app/main.jde', 'from lib.missing import x\nfunc main() -> void:\n    print(1)\n');
  writeFile(tmp, 'proj5/lib/util.jde', 'func util() -> int:\n    return 1\n');
  // (6) lib file with misspelled import, no main.jde anywhere -> single-file
  const badLib = writeFile(tmp, 'proj6/lib/mod.jde', 'from lib.missing import x\nfunc f() -> void:\n    print(1)\n');
  writeFile(tmp, 'proj6/lib/other.jde', 'func g() -> int:\n    return 1\n');
  const cases = [
    { file: path.join(REPO_ROOT, 'compiler', 'src', 'main.jde'), root: path.resolve(REPO_ROOT, 'compiler', 'src') },
    { file: path.join(REPO_ROOT, 'compiler', 'fixtures', 'arr_methods_t7_project', 'main.jde'), root: path.resolve(REPO_ROOT, 'compiler', 'fixtures', 'arr_methods_t7_project') },
    { file: PROJ_MAIN, root: path.resolve(PROJ) },
    { file: single, root: null },
    { file: badApp, root: path.resolve(tmp, 'proj5', 'app') },
    { file: badLib, root: null }
  ];
  for (const c of cases) {
    assert.ok(fs.existsSync(c.file), 'missing fixture ' + c.file);
    const rec = createScriptedSpawn((call, child) => respondDocument(child, okEcho(call), 0, 2));
    await withInProcess(async (peer) => {
      const uri = fileUri(c.file);
      await peer.open(uri, readText(c.file), 1);
      await peer.waitDiagnostics(uri, (p) => p.version === 1, 5000);
      assert.strictEqual(rec.calls.length, 1, c.file);
      const args = rec.calls[0].args;
      if (c.root === null) {
        assert.deepStrictEqual(args, ['check', c.file, '--json'], 'single-file argv for ' + c.file);
        assert.ok(!args.includes('--sema-root'));
      } else {
        assert.deepStrictEqual(args, ['check', c.file, '--sema-root', c.root, '--json'], 'project argv for ' + c.file);
        assert.ok(fs.statSync(args[3]).isDirectory());
      }
    }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  }
  removeTree(tmp);
});

test('D08', 'spawn audit (all real-native calls in this suite): shell:false, array argv, --json last, no forbidden flags', async () => {
  assertNativePresent();
  const rec = createRealSpawnRecorder();
  const tmp = makeTempDir();
  // inputs: real fixtures + a dirty single-file shadow + a dirty project shadow
  const dirtySingle = writeFile(tmp, 'single/clean.jde', 'func main() -> void:\n    print("ok")\n');
  const projMain = writeFile(tmp, 'proj/app/main.jde', 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n    print(undefined_main)\n');
  const projUtil = writeFile(tmp, 'proj/lib/util.jde', 'func helper() -> int:\n    return missing_var\n');
  await withInProcess(async (peer) => {
    const docs = [
      [fileUri(HELLO), readText(HELLO)],
      [fileUri(SEMA), readText(SEMA)],
      [fileUri(PROJ_MAIN), readText(PROJ_MAIN)],
      [fileUri(PROJ_UTIL), readText(PROJ_UTIL)],
      [fileUri(dirtySingle), readText(dirtySingle)],
      [fileUri(projMain), readText(projMain)],
      [fileUri(projUtil), readText(projUtil)]
    ];
    for (const [uri, text] of docs) await peer.open(uri, text, 1);
    await sleep(600);
    // make single-file and the project dirty -> shadow calls
    peer.change(fileUri(dirtySingle), 2, readText(dirtySingle) + '\nfunc extra() -> void:\n    print(undefined_extra)\n');
    peer.change(fileUri(projUtil), 2, readText(projUtil) + '\n');
    await peer.waitDiagnostics(fileUri(dirtySingle), (p) => p.version === 2, 15000);
    peer.save(fileUri(projMain));
    await peer.waitDiagnostics(fileUri(projMain), (p) => p.version === 1, 15000);
    await sleep(300);
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  assert.ok(rec.calls.length >= 5, 'expected several native calls, got ' + rec.calls.length);
  for (const call of rec.calls) {
    const a = call.args;
    assert.strictEqual(call.exe, NATIVE, 'executable is the configured cliPath');
    assert.strictEqual(call.opts.shell, false, 'shell:false');
    assert.strictEqual(call.opts.windowsHide, true, 'windowsHide:true');
    assert.deepStrictEqual(call.opts.stdio, ['ignore', 'pipe', 'pipe']);
    assert.strictEqual(call.opts.env, process.env, 'env inherits process.env without overriding JADEER_*');
    assert.strictEqual(a[0], 'check', 'args[0] = check');
    assert.strictEqual(a[a.length - 1], '--json', '--json is last');
    for (const forbidden of ['--diagnostics-json', '-o', '--', 'build', 'run']) assert.ok(!a.includes(forbidden), 'forbidden argv token ' + forbidden + ' in ' + JSON.stringify(a));
    const entry = a[1];
    assert.ok(path.isAbsolute(entry), 'entry is absolute: ' + entry);
    assert.strictEqual(call.entryIsFileAtSpawn, true, 'entry was an existing file at spawn time: ' + entry);
    const i = a.indexOf('--sema-root');
    if (i >= 0) {
      assert.strictEqual(i, 2, '--sema-root position');
      assert.strictEqual(a.length, 5, 'project argv shape');
      assert.strictEqual(call.rootIsDirAtSpawn, true, 'sema-root was an existing directory at spawn time');
      assert.strictEqual(call.entryUnderRootAtSpawn, true, 'entry was under sema-root at spawn time');
    } else {
      assert.strictEqual(a.length, 3, 'single argv shape');
    }
  }
  assert.ok(rec.calls.some((c) => c.args[1].includes('jadeer-lsp-')), 'dirty buffer checks used a temp shadow entry');
  removeTree(tmp);
});

test('D09', 'untitled document with UndefinedName: temp single-file native check, publish to the untitled URI, temp cleaned', async () => {
  assertNativePresent();
  const baseline = listJadeerLspTempDirs();
  const uri = 'untitled:Untitled-9';
  const text = 'func main() -> void:\n    print(undefined_name)\n';
  await withRealDiagServer(async (peer) => {
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.strictEqual(msg.params.diagnostics.length, 1);
    const d = msg.params.diagnostics[0];
    assert.strictEqual(d.code, 'UndefinedName');
    assert.deepStrictEqual(d.range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
    assert.deepStrictEqual(d.data, { phase: 'sema', module: 'main' });
    await assertNoNewTempDirs(baseline);
  });
  await assertNoNewTempDirs(baseline);
});

test('D10/D27', 'dirty single-file buffer: diagnostic reflects unsaved text; user tree snapshot (content+size+mtime) unchanged; no temp residue', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const clean = 'func main() -> void:\n    print("ok")\n';
  const dirty = 'func main() -> void:\n    print(undefined_name)\n';
  const file = writeFile(dir, 'clean.jde', clean);
  const before = snapshotTree(dir);
  const baseline = listJadeerLspTempDirs();
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(file);
    await peer.open(uri, clean, 1);
    await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    peer.change(uri, 2, dirty);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 2, 10000);
    assert.strictEqual(msg.params.diagnostics.length, 1);
    const d = msg.params.diagnostics[0];
    assert.strictEqual(d.code, 'UndefinedName');
    assert.deepStrictEqual(d.range, reference.nativeSpanToRange(dirty, { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 }));
    const after = snapshotTree(dir);
    assert.deepStrictEqual(after, before, 'user tree must be byte- and mtime-identical after diagnostics');
    assert.deepStrictEqual(Object.keys(after), ['clean.jde']);
    assert.strictEqual(readText(file), clean, 'disk file was not overwritten by the dirty buffer');
    assert.ok(!fs.existsSync(path.join(dir, 'clean.jbc')));
    await assertNoNewTempDirs(baseline);
  });
  await assertNoNewTempDirs(baseline);
  assert.deepStrictEqual(snapshotTree(dir), before);
  removeTree(dir);
});

test('D11', 'dirty project cross-module overlay: lib/util.jde unsaved change makes app/main.jde report TypeMismatch; disks unchanged', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const mainText = 'from lib.util import helper\nfunc main() -> void:\n    var x: int = helper()\n    print(x)\n';
  const utilClean = 'func helper() -> int:\n    return 1\n';
  const utilDirty = 'func helper() -> String:\n    return "s"\n';
  const mainFile = writeFile(dir, 'proj/app/main.jde', mainText);
  const utilFile = writeFile(dir, 'proj/lib/util.jde', utilClean);
  // Independent oracle: simulate the shadow workspace by copying the same
  // buffers to a separate temp project and running the native CLI there.
  const sim = makeTempDir();
  writeFile(sim, 'app/main.jde', mainText);
  writeFile(sim, 'lib/util.jde', utilDirty);
  const oracle = native([path.join(sim, 'app', 'main.jde'), '--sema-root', sim]);
  assert.strictEqual(oracle.code, 4);
  const tm = oracle.doc.diagnostics.find((d) => d.code === 'TypeMismatch');
  assert.ok(tm, 'oracle produced a TypeMismatch: ' + JSON.stringify(oracle.doc.diagnostics));
  const expected = oracle.doc.diagnostics.filter((d) => path.resolve(d.file).toLowerCase() === path.resolve(path.join(sim, 'app', 'main.jde')).toLowerCase())
    .map((d) => reference.diagnostic(mainText, d));
  assert.ok(expected.length >= 1);
  const before = snapshotTree(dir);
  const baseline = listJadeerLspTempDirs();
  await withRealDiagServer(async (peer) => {
    const mainUri = fileUri(mainFile);
    const utilUri = fileUri(utilFile);
    await peer.open(mainUri, mainText, 1);
    await peer.open(utilUri, utilClean, 1);
    await peer.waitDiagnostics(mainUri, (p) => p.version === 1, 10000);
    await peer.waitDiagnostics(utilUri, (p) => p.version === 1, 10000);
    peer.change(utilUri, 2, utilDirty);
    await peer.waitDiagnostics(utilUri, (p) => p.version === 2, 10000);
    peer.save(mainUri);
    const msg = await peer.waitDiagnostics(mainUri, (p) => p.diagnostics.some((d) => d.code === 'TypeMismatch'), 15000);
    assert.strictEqual(msg.params.version, 1);
    const tmDiag = msg.params.diagnostics.find((d) => d.code === 'TypeMismatch');
    assert.strictEqual(tmDiag.message, 'cannot assign String to int');
    assert.deepStrictEqual(tmDiag, expected[0], 'mapped diagnostic equals the independently run oracle');
    assert.deepStrictEqual(snapshotTree(dir), before, 'both project files and their mtimes are untouched');
    assert.strictEqual(readText(utilFile), utilClean);
    assert.strictEqual(readText(mainFile), mainText);
    await assertNoNewTempDirs(baseline);
  });
  await assertNoNewTempDirs(baseline);
  removeTree(dir);
  removeTree(sim);
});

test('D12', 'clean project uses direct mode: real entry + real --sema-root, no shadow dir, no writes', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const mainText = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n';
  const utilText = 'func helper() -> int:\n    return missing_var\n';
  const mainFile = writeFile(dir, 'app/main.jde', mainText);
  const utilFile = writeFile(dir, 'lib/util.jde', utilText);
  const before = snapshotTree(dir);
  const baseline = listJadeerLspTempDirs();
  const rec = createRealSpawnRecorder();
  await withInProcess(async (peer) => {
    const uri = fileUri(mainFile);
    await peer.open(uri, mainText, 1);
    await peer.open(fileUri(utilFile), utilText, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 15000);
    // helper's internal error is in lib.util -> filtered out of app/main.jde
    assert.deepStrictEqual(msg.params.diagnostics, []);
    const mainCalls = rec.calls.filter((cc) => cc.args[1] === mainFile);
    assert.strictEqual(mainCalls.length, 1);
    const a = mainCalls[0].args;
    assert.strictEqual(a[1], mainFile, 'entry is the real file, not a shadow copy');
    assert.strictEqual(a[2], '--sema-root');
    assert.strictEqual(path.resolve(a[3]).toLowerCase(), path.resolve(dir).toLowerCase());
    assert.ok(!a.some((x) => String(x).includes('jadeer-lsp-')));
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  await assertNoNewTempDirs(baseline);
  assert.deepStrictEqual(snapshotTree(dir), before);
  removeTree(dir);
});

test('D13/D32', 'debounce: rapid didChange spawns once; didOpen immediate; didSave immediate even same version; change+save coalesces', async () => {
  const rec = createScriptedSpawn((call, child) => respondDocument(child, okEcho(call), 0, 2));
  await withInProcess(async (peer) => {
    const uri = virtualUri('d13.jde');
    const base = 'func main() -> void:\n    print(1)\n';
    await peer.open(uri, base, 1);
    await peer.waitDiagnostics(uri, (p) => p.version === 1, 3000);
    assert.strictEqual(rec.calls.length, 1, 'didOpen spawns immediately');
    // 5 rapid didChange within the 120ms debounce window
    for (let v = 2; v <= 6; v++) {
      peer.change(uri, v, base + '\nfunc f' + v + '() -> void:\n    print(' + v + ')\n');
    }
    await peer.waitDiagnostics(uri, (p) => p.version === 6, 5000);
    await sleep(260);
    assert.strictEqual(rec.calls.length, 2, 'only one check for five rapid changes (last version)');
    // didSave at the same version re-checks immediately
    const beforeSave = rec.calls.length;
    peer.save(uri);
    await sleep(200);
    assert.strictEqual(rec.calls.length, beforeSave + 1, 'didSave with the same version triggers a new check');
    // change then immediate save: the pending debounce timer is cancelled
    const beforeCoalesce = rec.calls.length;
    peer.change(uri, 7, base + '\nfunc g() -> void:\n    print(7)\n');
    peer.save(uri);
    await peer.waitDiagnostics(uri, (p) => p.version === 7, 5000);
    await sleep(260);
    assert.strictEqual(rec.calls.length, beforeCoalesce + 1, 'didSave cancelled the pending didChange timer');
  }, { spawnImpl: rec.spawnImpl, init: { diagnosticDebounceMs: 120 } });
});

test('D14', 'timeout: sleeping CLI is killed after checkTimeoutMs, publishes [] and later checks still work', async () => {
  const rec = createScriptedSpawn((call, child) => {
    if (call.index === 0) { child.onKill = () => { /* closes via FakeChild autoCloseOnKill */ }; return; }
    respondDocument(child, makeDoc({
      entry: call.args[1],
      diagnostics: [diag({ code: 'StillWorks', message: 'recovered', span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 }, file: call.args[1] })]
    }), 4, 2);
  });
  await withInProcess(async (peer) => {
    const uri = virtualUri('d14.jde');
    const text = 'func main() -> void:\n    print(1)\n';
    const t0 = Date.now();
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 4000);
    const dt = Date.now() - t0;
    assert.deepStrictEqual(msg.params.diagnostics, []);
    assert.ok(dt >= 950 && dt <= 3500, 'timeout settle took ' + dt + ' ms (expected ~1.0–2.5 s)');
    assert.strictEqual(rec.calls[0].killed, true);
    assert.ok(rec.calls[0].signals.includes('SIGTERM'));
    assert.ok(peer.stderrText.includes('timeout'), 'stderr logs the timeout kind');
    peer.change(uri, 2, text + '\nfunc more() -> void:\n    print(2)\n');
    const msg2 = await peer.waitDiagnostics(uri, (p) => p.version === 2, 5000);
    assert.strictEqual(msg2.params.diagnostics.length, 1);
    assert.strictEqual(msg2.params.diagnostics[0].code, 'StillWorks');
  }, { spawnImpl: rec.spawnImpl, init: { checkTimeoutMs: 1000 } });

  // Grace expiry: a child that ignores SIGTERM is force-settled after 1.5 s.
  const rec2 = createScriptedSpawn((call, child) => { child.autoCloseOnKill = false; });
  await withInProcess(async (peer) => {
    const uri = virtualUri('d14b.jde');
    const t0 = Date.now();
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 5000);
    const dt = Date.now() - t0;
    assert.deepStrictEqual(msg.params.diagnostics, []);
    assert.ok(dt >= 2400 && dt <= 4500, 'grace-expiry settle took ' + dt + ' ms (expected ~2.5 s)');
    assert.ok(rec2.calls[0].signals.includes('SIGKILL'), 'escalates to SIGKILL after the grace period');
  }, { spawnImpl: rec2.spawnImpl, init: { checkTimeoutMs: 1000 } });
});

test('D15', 'degradation matrix: exit 2/3, ENOENT, empty stdout, bad JSON, schemaVersion 2, exit/ok mismatch, >16MiB -> [] + log; next check recovers', async () => {
  const big = Buffer.alloc(16 * 1024 * 1024 + 10, 0x20);
  const behaviors = [
    { name: 'exit 2', run: (child) => { child.writeStderr('usage: ...'); child.finish(2); } },
    { name: 'exit 3', run: (child) => { child.writeStderr('jadeer: error: entry file not found'); child.finish(3); } },
    { name: 'ENOENT', run: (child) => { const e = new Error('spawn ENOENT'); e.code = 'ENOENT'; setImmediate(() => { child.emit('error', e); child.finish(null, null); }); } },
    { name: 'exit 0 empty stdout', run: (child) => { child.finish(0); } },
    { name: 'exit 0 bad JSON', run: (child) => { child.writeStdout('{not json'); child.finish(0); } },
    { name: 'schemaVersion 2', run: (child, call) => { const doc = Object.assign(okDoc(call.args[1]), { schemaVersion: 2 }); respondDocument(child, doc, 0); } },
    { name: 'exit 4 + ok=true', run: (child, call) => respondDocument(child, okDoc(call.args[1]), 4) },
    { name: 'exit 0 + ok=false', run: (child, call) => respondDocument(child, makeDoc({ entry: call.args[1], diagnostics: [diag({ file: call.args[1] })] }), 0) },
    { name: 'stdout > 16 MiB', run: (child) => { child.writeStdout(big); /* keep alive until nativeCheck kills it on oversize */ } }
  ];
  const rec = createScriptedSpawn((call, child) => {
    if (call.index < behaviors.length) { behaviors[call.index].run(child, call); return; }
    respondDocument(child, makeDoc({
      entry: call.args[1],
      diagnostics: [diag({ code: 'Recovered', message: 'recovered', file: call.args[1], span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })]
    }), 4, 2);
  });
  await withInProcess(async (peer) => {
    for (let i = 0; i < behaviors.length; i++) {
      const uri = virtualUri('d15-' + i + '.jde');
      await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
      const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 6000);
      assert.deepStrictEqual(msg.params.diagnostics, [], behaviors[i].name + ' must clear diagnostics');
      // next iteration's document must still be served: the server is alive
    }
    await waitUntil(() => rec.calls.length >= behaviors.length, 2000);
    const skipped = behaviors.filter((b, i) => !rec.calls[i] || rec.calls[i].killed && b.name !== 'stdout > 16 MiB');
    // (the >16MiB child is killed by the size guard; the others are not)
    for (let i = 0; i < behaviors.length - 1; i++) assert.strictEqual(rec.calls[i].killed, false, behaviors[i].name + ' should not be killed');
    const kinds = { 0: 'usage-error', 1: 'env-error', 2: 'tool-missing', 3: 'invalid-output', 4: 'invalid-output', 5: 'invalid-output', 6: 'invalid-output', 7: 'invalid-output', 8: 'invalid-output' };
    for (const [i, kind] of Object.entries(kinds)) {
      assert.ok(peer.stderrText.includes(kind), 'stderr mentions degradation kind ' + kind + ' for ' + behaviors[i].name);
    }
    assert.ok(peer.stderrText.includes('diagnostics cleared'));
    // Recovery: next check returns a real diagnostic.
    const uri = virtualUri('d15-recover.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 5000);
    assert.strictEqual(msg.params.diagnostics[0].code, 'Recovered');
    void skipped;
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: FAKE_CLI } });
});

test('D16', 'exit 4 with a valid ok=false document is a normal diagnostic path (no file writes)', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const text = 'func main() -> void:\n    print(undefined_name)\n';
  const file = writeFile(dir, 'exit4.jde', text);
  const before = snapshotTree(dir);
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(file);
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 10000);
    assert.strictEqual(msg.params.diagnostics[0].code, 'UndefinedName');
    assert.deepStrictEqual(snapshotTree(dir), before, 'no .jbc or other files written for exit 4');
  });
  removeTree(dir);
});

test('D17', 'stale/superseded check: old child is killed, its version is never published; only the latest version is', async () => {
  const rec = createScriptedSpawn((call, child) => {
    if (call.index === 0) {
      // First check is slow; if not killed it would publish a v1 diagnostic after 1.2 s.
      setTimeout(() => {
        if (child.ended) return;
        respondDocument(child, makeDoc({ entry: call.args[1], diagnostics: [diag({ code: 'OldResult', message: 'old', file: call.args[1], span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })] }), 4);
      }, 1200);
      return;
    }
    respondDocument(child, makeDoc({ entry: call.args[1], diagnostics: [diag({ code: 'NewResult', message: 'new', file: call.args[1], span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })] }), 4, 3);
  });
  await withInProcess(async (peer) => {
    const uri = virtualUri('d17.jde');
    const text1 = 'func main() -> void:\n    print(1)\n';
    const text2 = text1 + '\nfunc added() -> void:\n    print(2)\n';
    await peer.open(uri, text1, 1);
    await waitUntil(() => rec.calls.length >= 1, 1000);
    await sleep(60);
    peer.change(uri, 2, text2);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 2, 5000);
    assert.strictEqual(msg.params.diagnostics[0].code, 'NewResult');
    assert.strictEqual(rec.calls[0].killed, true, 'superseded child killed');
    assert.ok(rec.calls[0].signals.includes('SIGTERM'));
    await sleep(1400); // wait beyond the old child's scheduled late reply
    const pubs = peer.diagnosticsFor(uri);
    assert.ok(pubs.length >= 1);
    assert.ok(pubs.every((p) => p.params.version === 2), 'no publish for the superseded version: ' + JSON.stringify(pubs.map((p) => p.params.version)));
    assert.ok(pubs.every((p) => p.params.diagnostics.every((d) => d.code !== 'OldResult')));
  }, { spawnImpl: rec.spawnImpl, init: { diagnosticDebounceMs: 20 } });
});

test('D18', 'didClose while in-flight: child killed immediately, clearing publish has no version, late result never published', async () => {
  const rec = createScriptedSpawn((call, child) => {
    child.autoCloseOnKill = false; // simulate a child that lingers after SIGTERM
    setTimeout(() => {
      // late reply after the close
      try {
        respondDocument(child, makeDoc({ entry: call.args[1], diagnostics: [diag({ code: 'Late', message: 'late', file: call.args[1], span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })] }), 4);
      } catch (_) { /* ignore */ }
    }, 700);
  });
  await withInProcess(async (peer) => {
    const uri = virtualUri('d18.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    await waitUntil(() => rec.calls.length >= 1, 1000);
    await sleep(50);
    peer.close(uri);
    const msg = await peer.waitDiagnostics(uri, (p) => Array.isArray(p.diagnostics) && p.diagnostics.length === 0, 3000);
    assert.ok(!('version' in msg.params), 'didClose clearing notification omits version');
    assert.strictEqual(rec.calls[0].killed, true, 'in-flight child killed on close');
    await sleep(1100);
    const pubs = peer.diagnosticsFor(uri);
    assert.strictEqual(pubs.length, 1, 'only the close-clear publish: ' + JSON.stringify(pubs.map((p) => p.params)));
    assert.strictEqual(pubs[0].params.diagnostics.length, 0);
    for (const method of ['textDocument/completion', 'textDocument/hover', 'textDocument/definition', 'textDocument/documentSymbol', 'textDocument/foldingRange']) {
      peer.request(method, { textDocument: { uri }, position: { line: 0, character: 0 } }, 500 + method.length);
      const r = await peer.waitResponse(500 + method.length);
      assert.ok(!r.error);
      assert.deepStrictEqual(r.result, method === 'textDocument/hover' || method === 'textDocument/definition' ? null : [], 'closed doc ' + method);
    }
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D18b', 'real native: didClose clears diagnostics without version', async () => {
  assertNativePresent();
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(SEMA);
    await peer.open(uri, readText(SEMA), 1);
    const first = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 10000);
    assert.strictEqual(first.params.version, 1);
    const beforeClose = peer.diagnosticsFor(uri).length;
    peer.close(uri);
    const cleared = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length === 0, 5000);
    assert.ok(!('version' in cleared.params), 'close clearing omits version');
    await sleep(200);
    const afterClose = peer.diagnosticsFor(uri).slice(beforeClose);
    assert.ok(afterClose.length >= 1 && afterClose.every((p) => p.params.diagnostics.length === 0), 'no late stale result after close');
  });
});

test('D19', 'concurrency: 5 docs at once -> max 2 native children, FIFO, all publish; closing one does not affect the others', async () => {
  const rec = createScriptedSpawn((call, child) => {
    const text = call.args[1];
    setTimeout(() => {
      if (child.ended) return;
      respondDocument(child, makeDoc({ entry: text, diagnostics: [diag({ code: 'D19', message: 'x', file: text, span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })] }), 4, 0);
    }, 150);
  });
  await withInProcess(async (peer) => {
    const uris = [];
    const text = 'func main() -> void:\n    print(1)\n';
    for (let i = 0; i < 5; i++) { uris.push(virtualUri('d19-' + i + '.jde')); await peer.open(uris[i], text, 1); }
    for (let i = 0; i < 5; i++) await peer.waitDiagnostics(uris[i], (p) => p.version === 1, 8000);
    assert.strictEqual(rec.calls.length, 5);
    assert.strictEqual(rec.maxActive, 2, 'global native concurrency is exactly 2');
    assert.ok(rec.maxActive <= 2);
    const names = rec.calls.map((c) => path.basename(c.args[1])).sort();
    assert.deepStrictEqual(names, ['d19-0.jde', 'd19-1.jde', 'd19-2.jde', 'd19-3.jde', 'd19-4.jde'], 'every queued job was spawned exactly once');
    // Phase 2: edit all five; close #1 immediately -> its queued job is dropped, others still publish v2.
    const before = rec.calls.length;
    for (let i = 0; i < 5; i++) peer.change(uris[i], 2, text + '\n## v2 ' + i + '\n');
    peer.close(uris[1]);
    for (const i of [0, 2, 3, 4]) await peer.waitDiagnostics(uris[i], (p) => p.version === 2, 8000);
    const closed = peer.diagnosticsFor(uris[1]);
    assert.ok(closed.some((p) => p.params.diagnostics.length === 0 && !('version' in p.params)), 'closed doc cleared without version');
    assert.ok(!closed.some((p) => p.params.version === 2), 'closed doc never receives a v2 publish');
    await sleep(300);
    assert.strictEqual(rec.calls.length, before + 4, 'only four new checks after one of five docs was closed');
    assert.ok(rec.maxActive <= 2, 'concurrency still ≤ 2');
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D20', 'enableDiagnostics=false: zero spawns and zero publishes for open/change/save/close; features still work', async () => {
  const rec = createScriptedSpawn((call, child) => respondDocument(child, okEcho(call), 0, 2));
  await withInProcess(async (peer) => {
    const uri = virtualUri('d20.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    peer.change(uri, 2, 'func main() -> void:\n    print(2)\n');
    peer.save(uri);
    peer.close(uri);
    await sleep(350);
    assert.strictEqual(rec.calls.length, 0, 'no native spawn when diagnostics are disabled');
    assert.strictEqual(peer.diagnosticsFor(uri).length, 0, 'no publishDiagnostics at all (including close clear)');
    const uri2 = virtualUri('d20-features.jde');
    await peer.open(uri2, 'func helper() -> int:\n    return 1\n\nfunc main() -> void:\n    print(helper())\n', 1);
    peer.request('textDocument/documentSymbol', { textDocument: { uri: uri2 } }, 520);
    const r = await peer.waitResponse(520);
    assert.ok(Array.isArray(r.result) && r.result.length === 2, 'features work with diagnostics disabled');
    await sleep(150);
    assert.strictEqual(rec.calls.length, 0);
  }, { spawnImpl: rec.spawnImpl, init: { enableDiagnostics: false } });
});

test('D21', 'document over maxDocumentChars: no spawn, publish [] with version, features empty; still oversize keeps silent; shrinking recovers', async () => {
  const rec = createScriptedSpawn((call, child) => respondDocument(child, okEcho(call), 0, 2));
  await withInProcess(async (peer) => {
    const uri = virtualUri('d21.jde');
    const long = 'func main() -> void:\n    print(1)\n' + '## ' + 'x'.repeat(120) + '\n';
    await peer.open(uri, long, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 3000);
    assert.deepStrictEqual(msg.params.diagnostics, []);
    assert.strictEqual(rec.calls.length, 0, 'no spawn for an oversized document');
    assert.ok(peer.stderrText.includes('exceeds maxDocumentChars'));
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 530);
    assert.deepStrictEqual((await peer.waitResponse(530)).result, []);
    peer.change(uri, 2, long + '## more\n');
    const msg2 = await peer.waitDiagnostics(uri, (p) => p.version === 2, 3000);
    assert.deepStrictEqual(msg2.params.diagnostics, []);
    assert.strictEqual(rec.calls.length, 0, 'still oversized: still no spawn');
    const small = 'func main() -> void:\n    print(1)\n';
    peer.change(uri, 3, small);
    await peer.waitDiagnostics(uri, (p) => p.version === 3, 4000);
    assert.strictEqual(rec.calls.length, 1, 'in-limit change spawns again');
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 531);
    assert.ok(Array.isArray((await peer.waitResponse(531)).result));
  }, { spawnImpl: rec.spawnImpl, init: { maxDocumentChars: 64 } });
});

test('D22', 'diagnostic without file/span falls back to (0,0)-(0,1); empty document falls back to (0,0)-(0,0)', async () => {
  const rec = createScriptedSpawn((call, child) => {
    respondDocument(child, makeDoc({
      entry: call.args[1], module: '',
      diagnostics: [diag({ severity: 'error', phase: 'emit', code: 'EmitError', message: 'no position here', module: '' })]
    }), 4, 2);
  });
  await withInProcess(async (peer) => {
    const uri1 = virtualUri('d22-a.jde');
    await peer.open(uri1, 'func main() -> void:\n    print(1)\n', 1);
    const m1 = await peer.waitDiagnostics(uri1, (p) => p.diagnostics.length > 0, 4000);
    const d1 = m1.params.diagnostics[0];
    assert.deepStrictEqual(d1.range, { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } });
    assert.deepStrictEqual(d1.data, { phase: 'emit', module: '' });
    assert.strictEqual(d1.code, 'EmitError');
    assert.strictEqual(d1.message, 'no position here');
    assert.strictEqual(d1.severity, 1);
    const uri2 = virtualUri('d22-empty.jde');
    await peer.open(uri2, '', 1);
    const m2 = await peer.waitDiagnostics(uri2, (p) => p.diagnostics.length > 0, 4000);
    assert.deepStrictEqual(m2.params.diagnostics[0].range, { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } });
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D23', 'attribution filter: only trigger-document (or file-less) diagnostics are published; all-other-file -> []', async () => {
  const rec = createScriptedSpawn((call, child) => {
    const entry = call.args[1];
    const other = path.join(path.dirname(entry), 'other.jde');
    const mode = call.index;
    if (mode === 0) {
      respondDocument(child, makeDoc({
        entry, diagnostics: [
          diag({ code: 'Mine', message: 'mine', file: entry, span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } }),
          diag({ code: 'Other', message: 'other', file: other, span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } }),
          diag({ code: 'NoFile', message: 'no file', module: '' })
        ]
      }), 4, 2);
    } else {
      respondDocument(child, makeDoc({
        entry, diagnostics: [diag({ code: 'OtherOnly', message: 'elsewhere', file: other, span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })]
      }), 4, 2);
    }
  });
  await withInProcess(async (peer) => {
    const uri1 = virtualUri('d23-a.jde');
    await peer.open(uri1, 'func main() -> void:\n    print(1)\n', 1);
    const m1 = await peer.waitDiagnostics(uri1, (p) => p.diagnostics.length > 0, 4000);
    assert.deepStrictEqual(m1.params.diagnostics.map((d) => d.code), ['Mine', 'NoFile'], 'order preserved, other-file filtered');
    const uri2 = virtualUri('d23-b.jde');
    await peer.open(uri2, 'func main() -> void:\n    print(1)\n', 1);
    const m2 = await peer.waitDiagnostics(uri2, (p) => p.version === 1, 4000);
    assert.deepStrictEqual(m2.params.diagnostics, [], 'all diagnostics belong to another file -> []');
    assert.ok(!peer.messages.some((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri !== uri1 && m.params.uri !== uri2), 'never publishes to another URI');
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D24', 'span boundaries: cross-line, over-long endColumn, startLine beyond EOF via fake CLI; reversed/zero-width via mapping function', async () => {
  const text = 'alpha beta\nsecond line\ngamma\n';
  const spans = [
    { startLine: 1, startColumn: 1, endLine: 2, endColumn: 3 },
    { startLine: 1, startColumn: 1, endLine: 1, endColumn: 999 },
    { startLine: 99, startColumn: 1, endLine: 99, endColumn: 2 }
  ];
  const rec = createScriptedSpawn((call, child) => {
    respondDocument(child, makeDoc({
      entry: call.args[1],
      diagnostics: spans.map((span, i) => diag({ code: 'Span' + i, message: 'span ' + i, file: call.args[1], span }))
    }), 4, 2);
  });
  await withInProcess(async (peer) => {
    const uri = virtualUri('d24.jde');
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 4000);
    assert.strictEqual(msg.params.diagnostics.length, 3);
    for (let i = 0; i < spans.length; i++) {
      const expected = reference.nativeSpanToRange(text, spans[i]);
      assert.deepStrictEqual(msg.params.diagnostics[i].range, expected, 'span ' + i);
      assert.ok(msg.params.diagnostics[i].range.start.line <= msg.params.diagnostics[i].range.end.line);
    }
    // cross-line keeps end line 1 / start line 0
    assert.strictEqual(msg.params.diagnostics[0].range.start.line, 0);
    assert.strictEqual(msg.params.diagnostics[0].range.end.line, 1);
    // over-long end clamps to the UTF-16 content length
    assert.strictEqual(msg.params.diagnostics[1].range.end.character, reference.lineContent(text, 0).length);
    // startLine beyond EOF clamps to the last line
    assert.strictEqual(msg.params.diagnostics[2].range.start.line, reference.lineTable(text).count - 1);
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });

  // Reversed and zero-width spans never reach native validation (schema forbids
  // start > end), so verify the mapping function directly as frozen §5.3 says.
  const plan = { comparePaths: [path.join('C:', 'fake', 'x.jde')], baseDir: 'C:/fake' };
  const doc = {
    diagnostics: [
      diag({ code: 'Reversed', file: 'C:/fake/x.jde', span: { startLine: 2, startColumn: 8, endLine: 2, endColumn: 3 } }),
      diag({ code: 'ZeroWidth', file: 'C:/fake/x.jde', span: { startLine: 2, startColumn: 5, endLine: 2, endColumn: 5 } })
    ]
  };
  const mapped = diagnosticsModule.mapDocumentDiagnostics(doc, text, plan);
  assert.deepStrictEqual(mapped[0].range, reference.nativeSpanToRange(text, doc.diagnostics[0].span));
  assert.deepStrictEqual(mapped[1].range, reference.nativeSpanToRange(text, doc.diagnostics[1].span));
  assert.deepStrictEqual(mapped[0].range.start, mapped[0].range.end, 'reversed collapses to zero width');
  assert.deepStrictEqual(mapped[1].range.start, mapped[1].range.end, 'zero width stays zero width');
});

test('D25', 'severity mapping: warning -> 2, note -> 3 (exit 0 doc with warnings), error -> 1 (exit 4)', async () => {
  const rec = createScriptedSpawn((call, child) => {
    if (call.index === 0) {
      respondDocument(child, makeDoc({
        entry: call.args[1],
        diagnostics: [
          diag({ severity: 'warning', code: 'WarnOne', message: 'w', file: call.args[1], span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } }),
          diag({ severity: 'note', code: 'NoteOne', message: 'n', module: '' })
        ]
      }), 0, 2);
    } else {
      respondDocument(child, makeDoc({ entry: call.args[1], diagnostics: [diag({ file: call.args[1], span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })] }), 4, 2);
    }
  });
  await withInProcess(async (peer) => {
    const uri = virtualUri('d25.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    const m = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 4000);
    assert.deepStrictEqual(m.params.diagnostics.map((d) => d.severity), [2, 3]);
    assert.deepStrictEqual(m.params.diagnostics.map((d) => d.code), ['WarnOne', 'NoteOne']);
    assert.strictEqual(m.params.diagnostics[1].range.end.character, 1, 'file-less note uses the fallback range');
    const uri2 = virtualUri('d25b.jde');
    await peer.open(uri2, 'func main() -> void:\n    print(1)\n', 1);
    const m2 = await peer.waitDiagnostics(uri2, (p) => p.diagnostics.length > 0, 4000);
    assert.strictEqual(m2.params.diagnostics[0].severity, 1);
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D26', 'control: running native on proj/app/main.jde without --sema-root yields emit/EmitError pseudo-diagnostics', async () => {
  assertNativePresent();
  const noRoot = native([PROJ_MAIN]);
  assert.strictEqual(noRoot.code, 4);
  assert.ok(noRoot.doc.diagnostics.length >= 1);
  assert.ok(noRoot.doc.diagnostics.some((d) => d.phase === 'emit' && d.code === 'EmitError' && !d.file && !d.span), 'single-file mode produces position-less EmitError');
  const withRoot = native([PROJ_MAIN, '--sema-root', PROJ]);
  assert.strictEqual(withRoot.code, 4);
  assert.ok(withRoot.doc.diagnostics.every((d) => d.code !== 'EmitError'), 'with --sema-root no EmitError pseudo diagnostic');
  assert.ok(withRoot.doc.diagnostics.some((d) => d.module === 'lib.util'));
});

test('D27', 'zero user-tree writes with a dirty project overlay and an exit-4 result: snapshot equal, shadow used, clean after', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const mainText = 'from lib.util import helper\nfunc main() -> void:\n    var x: int = helper()\n    print(x)\n    print(undefined_main)\n';
  const utilClean = 'func helper() -> int:\n    return 1\n';
  const utilDirty = 'func helper() -> String:\n    return "s"\n';
  const mainFile = writeFile(dir, 'app/main.jde', mainText);
  const utilFile = writeFile(dir, 'lib/util.jde', utilClean);
  // sentinel files that must not be touched
  writeFile(dir, '.git/HEAD', 'ref: refs/heads/main\n');
  writeFile(dir, 'app/notes.txt', 'user notes\r\n');
  const before = snapshotTree(dir);
  const baseline = listJadeerLspTempDirs();
  const rec = createRealSpawnRecorder();
  await withInProcess(async (peer) => {
    const mainUri = fileUri(mainFile);
    const utilUri = fileUri(utilFile);
    await peer.open(mainUri, mainText, 1);
    await peer.open(utilUri, utilClean, 1);
    await peer.waitDiagnostics(mainUri, (p) => p.version === 1, 15000);
    await peer.waitDiagnostics(utilUri, (p) => p.version === 1, 15000);
    peer.change(utilUri, 2, utilDirty);
    await peer.waitDiagnostics(utilUri, (p) => p.version === 2, 15000);
    peer.save(mainUri);
    const msg = await peer.waitDiagnostics(mainUri, (p) => p.diagnostics.some((d) => d.code === 'UndefinedName'), 15000);
    const codes = msg.params.diagnostics.map((d) => d.code);
    assert.ok(codes.includes('UndefinedName'), 'own UndefinedName published: ' + codes.join(','));
    assert.ok(codes.includes('TypeMismatch'), 'cross-module dirty overlay visible: ' + codes.join(','));
    // the check that produced this result ran in a shadow temp dir
    const last = rec.calls[rec.calls.length - 1];
    assert.ok(last.args[1].includes('jadeer-lsp-'), 'shadow entry used for dirty project: ' + last.args[1]);
    const shadowRoot = path.resolve(path.dirname(last.args[1]), '..');
    assert.ok(path.basename(shadowRoot).startsWith('jadeer-lsp-'), 'shadow root basename: ' + shadowRoot);
    assert.strictEqual(path.resolve(last.args[3]).toLowerCase(), shadowRoot.toLowerCase(), 'sema-root is the shadow root');
    assert.deepStrictEqual(snapshotTree(dir), before, 'project tree content/size/mtime unchanged');
    assert.ok(!fs.readdirSync(dir).some((n) => n.endsWith('.jbc')), 'no .jbc produced');
    await assertNoNewTempDirs(baseline);
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  await assertNoNewTempDirs(baseline);
  assert.deepStrictEqual(snapshotTree(dir), before, 'still identical after cleanup');
  removeTree(dir);
});

test('D28', 'path with spaces / Chinese / & ; $ (v2): real native diagnostics work; argv is literal, no shell', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const sub = path.join(dir, '我的 项目 (v2)&x;y $z');
  const text = 'func main() -> void:\n    print(undefined_name)\n';
  const file = writeFile(sub, 'sema u.jde', text);
  const before = snapshotTree(sub);
  const rec = createRealSpawnRecorder();
  await withInProcess(async (peer) => {
    const uri = fileUri(file);
    assert.ok(uri.startsWith('file:') && uri.includes('%20') && !uri.includes(' '), 'URI is percent-encoded (space -> %20, non-ASCII -> UTF-8 escapes)');
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 15000);
    assert.strictEqual(msg.params.uri, uri, 'publishDiagnostics uri equals the exact didOpen uri string');
    assert.strictEqual(msg.params.diagnostics[0].code, 'UndefinedName');
    assert.strictEqual(rec.calls.length, 1);
    const a = rec.calls[0].args;
    assert.strictEqual(a[1], file, 'argv entry is the literal path (absolute, with spaces/non-ASCII)');
    assert.strictEqual(rec.calls[0].opts.shell, false);
    assert.deepStrictEqual(snapshotTree(sub), before, 'no shell side effects or writes in the path');
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  removeTree(dir);
});

test('D29', 'Windows attribution: forward slashes and a differently-cased drive letter still match the trigger file', async () => {
  if (process.platform !== 'win32') {
    // On POSIX paths are case-sensitive: only the forward-slash form is meaningful.
  }
  const rec = createScriptedSpawn((call, child) => {
    const entry = call.args[1];
    let file = entry.replace(/\\/g, '/');
    if (process.platform === 'win32') file = file.charAt(0).toLowerCase() + file.slice(1);
    respondDocument(child, makeDoc({
      entry, diagnostics: [diag({ code: 'CaseSlash', message: 'm', file, span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })]
    }), 4, 2);
  });
  await withInProcess(async (peer) => {
    const uri = virtualUri('d29.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 4000);
    assert.strictEqual(msg.params.diagnostics[0].code, 'CaseSlash', 'mixed slash / drive-letter case still attributed to the trigger document');
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D30', 'shutdown with an in-flight check: response null, child killed, no publishDiagnostics afterwards, exit code 0', async () => {
  const rec = createScriptedSpawn((call, child) => { /* never answers until killed */ });
  const peer = startInProcessServer({ spawnImpl: rec.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: FAKE_CLI, diagnosticDebounceMs: 0 });
    const uri = virtualUri('d30.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    await waitUntil(() => rec.calls.length >= 1, 1000);
    const msgsBefore = peer.messages.length;
    peer.request('shutdown', undefined, 600);
    const res = await peer.waitResponse(600, 3000);
    assert.strictEqual(res.result, null);
    assert.strictEqual(rec.calls[0].killed, true, 'in-flight native child killed on shutdown');
    assert.ok(rec.calls[0].signals.includes('SIGTERM'));
    await sleep(350);
    const after = peer.messages.slice(msgsBefore).filter((m) => m && m.method === 'textDocument/publishDiagnostics');
    assert.strictEqual(after.length, 0, 'no publishDiagnostics after the shutdown response');
    peer.notify('exit');
    const ex = await peer.waitExit(4000);
    assert.strictEqual(ex.exited, true);
    assert.strictEqual(ex.info.code, 0);
  } finally {
    peer.dispose();
  }
});

test('D31', 'missing cliPath: degrade to [] + tool-missing log; a restarted server with a valid CLI recovers', async () => {
  assertNativePresent();
  const missing = path.join('C:\\', 'definitely-missing-t5', 'jadeer.exe');
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(SEMA);
    await peer.open(uri, readText(SEMA), 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.deepStrictEqual(msg.params.diagnostics, [], 'missing CLI clears diagnostics');
    assert.ok(peer.stderrText.includes('tool-missing'), 'logs tool-missing: ' + peer.stderrText.slice(-200));
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 601);
    const r = await peer.waitResponse(601);
    assert.ok(!r.error && Array.isArray(r.result), 'server alive after missing CLI');
  }, { cliPath: missing });
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(SEMA);
    await peer.open(uri, readText(SEMA), 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 10000);
    assert.strictEqual(msg.params.diagnostics[0].code, 'UndefinedName', 'valid CLI after restart recovers diagnostics');
  });
});

test('D33', 'two dirty documents of the same project: independent shadow roots, correct attribution, no residue', async () => {
  assertNativePresent();
  const dir = makeTempDir();
  const mainText = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n    print(undefined_main)\n';
  const utilText = 'func helper() -> int:\n    return missing_var\n';
  const mainFile = writeFile(dir, 'app/main.jde', mainText);
  const utilFile = writeFile(dir, 'lib/util.jde', utilText);
  const before = snapshotTree(dir);
  const baseline = listJadeerLspTempDirs();
  const rec = createRealSpawnRecorder();
  await withInProcess(async (peer) => {
    const mainUri = fileUri(mainFile);
    const utilUri = fileUri(utilFile);
    await peer.open(mainUri, mainText, 1);
    await peer.open(utilUri, utilText, 1);
    await peer.waitDiagnostics(mainUri, (p) => p.version === 1, 15000);
    await peer.waitDiagnostics(utilUri, (p) => p.version === 1, 15000);
    peer.change(mainUri, 2, mainText + '\n## dirty\n');
    peer.change(utilUri, 2, utilText + '\n## dirty\n');
    const mMain = await peer.waitDiagnostics(mainUri, (p) => p.version === 2 && p.diagnostics.length > 0, 15000);
    const mUtil = await peer.waitDiagnostics(utilUri, (p) => p.version === 2 && p.diagnostics.length > 0, 15000);
    assert.deepStrictEqual(mMain.params.diagnostics.map((d) => d.code), ['UndefinedName']);
    assert.deepStrictEqual(mMain.params.diagnostics[0].data, { phase: 'sema', module: 'app.main' });
    assert.deepStrictEqual(mUtil.params.diagnostics.map((d) => d.code), ['UndefinedName']);
    assert.deepStrictEqual(mUtil.params.diagnostics[0].data, { phase: 'sema', module: 'util' }, 'lib/util.jde has no absolute import and no main.jde ancestor -> single-file module util');
    const entries = rec.calls.map((c) => c.args[1]).filter((e) => e.includes('jadeer-lsp-'));
    const roots = new Set(entries.map((e) => path.dirname(path.dirname(e))));
    assert.ok(entries.length >= 2, 'both dirty checks ran in a shadow');
    assert.ok(roots.size >= 2, 'each shadow check used its own temporary root: ' + JSON.stringify([...roots]));
    assert.ok(entries.every((e) => path.resolve(e).toLowerCase().startsWith(path.resolve(os.tmpdir()).toLowerCase())), 'shadow entries are under os.tmpdir()');
    assert.deepStrictEqual(snapshotTree(dir), before, 'project files unchanged');
    await assertNoNewTempDirs(baseline);
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  await assertNoNewTempDirs(baseline);
  removeTree(dir);
});

test('D34', 'native stdout with BOM / trailing garbage / non-object JSON -> invalid-output, cleared + logged', async () => {
  const valid = JSON.stringify(okDoc('C:/tmp/x.jde'));
  const outputs = ['\uFEFF' + valid, valid + 'garbage', '[]', '42', '"a string"'];
  const rec = createScriptedSpawn((call, child) => {
    child.writeStdout(outputs[call.index % outputs.length]);
    child.finish(0);
  });
  await withInProcess(async (peer) => {
    for (let i = 0; i < outputs.length; i++) {
      const uri = virtualUri('d34-' + i + '.jde');
      await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
      const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 4000);
      assert.deepStrictEqual(msg.params.diagnostics, [], 'output case ' + i + ' must degrade to []');
    }
    assert.ok(peer.stderrText.includes('invalid-output'));
    assert.ok(peer.stderrText.includes('diagnostics cleared'));
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
});

test('D35', 'diagnostic file as a relative path is resolved against the run root; inside belongs, outside is dropped', async () => {
  const dir = makeTempDir();
  const mainText = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n';
  writeFile(dir, 'main.jde', mainText);
  writeFile(dir, 'lib/util.jde', 'func helper() -> int:\n    return 1\n');
  const mainFile = path.join(dir, 'main.jde');
  const rec = createScriptedSpawn((call, child) => {
    const i = call.args.indexOf('--sema-root');
    const mode = i >= 0 ? 'project' : 'single';
    respondDocument(child, makeDoc({
      entry: call.args[1], mode, semaRoot: i >= 0 ? call.args[i + 1] : null, module: 'main',
      diagnostics: [
        diag({ code: 'RelMine', message: 'relative mine', file: 'main.jde', span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } }),
        diag({ code: 'RelOutside', message: 'relative other', file: 'other/other.jde', span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } }),
        diag({ code: 'AbsOutside', message: 'absolute other', file: path.join(dir, 'other', 'other.jde'), span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 } })
      ]
    }), 4, 2);
  });
  await withInProcess(async (peer) => {
    const uri = fileUri(mainFile);
    await peer.open(uri, mainText, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 5000);
    assert.deepStrictEqual(msg.params.diagnostics.map((d) => d.code), ['RelMine']);
    assert.ok(rec.calls[0].args.includes('--sema-root'), 'the absolute import lib.util fixes root at the project dir');
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  removeTree(dir);
});

test('D36', 'file without imports but with an ancestor main.jde is checked in project mode (root = that ancestor)', async () => {
  const dir = makeTempDir();
  writeFile(dir, 'main.jde', 'func main() -> void:\n    print(1)\n');
  const libText = 'func helper() -> int:\n    return 2\n';
  const libFile = writeFile(dir, 'sub/lib.jde', libText);
  const rec = createScriptedSpawn((call, child) => respondDocument(child, okEcho(call), 0, 2));
  await withInProcess(async (peer) => {
    const uri = fileUri(libFile);
    await peer.open(uri, libText, 1);
    await peer.waitDiagnostics(uri, (p) => p.version === 1, 5000);
    assert.strictEqual(rec.calls.length, 1);
    const a = rec.calls[0].args;
    assert.strictEqual(a[2], '--sema-root');
    assert.strictEqual(path.resolve(a[3]).toLowerCase(), path.resolve(dir).toLowerCase(), 'nearest main.jde ancestor is the project root');
  }, { spawnImpl: rec.spawnImpl, init: { cliPath: NATIVE } });
  removeTree(dir);
});

test('D-extra1', 'didSave extra text field is ignored (diagnostics use the open buffer, not the save payload)', async () => {
  assertNativePresent();
  await withRealDiagServer(async (peer) => {
    const uri = fileUri(HELLO);
    await peer.open(uri, readText(HELLO), 1);
    await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    peer.notify('textDocument/didSave', { textDocument: { uri }, text: 'func main() -> void:\n    print(undefined_name)\n' });
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.deepStrictEqual(msg.params.diagnostics, [], 'save payload text must not be used for checking');
  });
});

test('D-extra2', 'real native timer path: debounce 300 default then publish within hard bound', async () => {
  assertNativePresent();
  await withRealDiagServer(async (peer) => {
    const dir = makeTempDir();
    const file = writeFile(dir, 'timed.jde', 'func main() -> void:\n    print(1)\n');
    const uri = fileUri(file);
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    const t0 = Date.now();
    peer.change(uri, 2, 'func main() -> void:\n    print(undefined_name)\n');
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 2, 10000);
    const dt = Date.now() - t0;
    assert.strictEqual(msg.params.diagnostics[0].code, 'UndefinedName');
    assert.ok(dt >= 250 && dt <= 5000, 'debounced (300ms) diagnostic roundtrip took ' + dt + ' ms');
    removeTree(dir);
  }, { diagnosticDebounceMs: 300 });
});

module.exports = { group: 'D', title: 'Diagnostics / native / shadow / degradation', tests };
