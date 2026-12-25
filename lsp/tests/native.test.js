'use strict';

// Real native CLI tests (build/Release/jadeer.exe) through createServer() with
// a recording wrapper around child_process.spawn. Covers D01–D06, D09–D11,
// D27/D28, D31, POS16 real output and PF-A/PF-J/PF-K server-side timing.

const test = require('node:test');
const assert = require('node:assert/strict');
const childProcess = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const { startInProcess, waitDiagnostics, delay, encodeFrame } = require('./helpers/harness');
const { createPeer, strictParseFrames } = require('./helpers/peer');
const {
  REPO_ROOT,
  FIXTURES_DIR,
  NATIVE_CLI,
  makeTempDir,
  removeDir,
  writeFile,
  snapshotTree,
  listLspTempDirs,
  leftoverLspTempDirs,
  fileUrl,
  readFixture,
  nativeCliAvailable
} = require('./helpers/tmp');

const NATIVE_SKIP = nativeCliAvailable() ? false : 'build/Release/jadeer.exe not available on this machine';
const DIAG_FIXTURES = path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json');
const fixtureSnapshotsBefore = {
  diag: snapshotTree(DIAG_FIXTURES),
  lsp: snapshotTree(FIXTURES_DIR)
};

function hasOwn(obj, key) {
  return Object.prototype.hasOwnProperty.call(obj, key);
}

function auditNativeCall(call) {
  const a = call.args;
  const o = call.options;
  assert.equal(o.shell, false, 'shell:false');
  assert.equal(o.windowsHide, true, 'windowsHide:true');
  assert.deepEqual(o.stdio, ['ignore', 'pipe', 'pipe']);
  assert.equal(o.env, process.env, 'env must be inherited process.env unchanged');
  assert.ok(path.isAbsolute(o.cwd), 'cwd absolute');
  assert.equal(a[0], 'check');
  assert.equal(a[a.length - 1], '--json');
  assert.ok(typeof a[1] === 'string' && path.isAbsolute(a[1]), 'absolute entry');
  assert.equal(fs.statSync(a[1]).isFile(), true, 'entry is a file at spawn time');
  for (const banned of ['--diagnostics-json', '-o', '--', 'build', 'run']) {
    assert.ok(!a.includes(banned), 'forbidden argv token ' + banned);
  }
  const si = a.indexOf('--sema-root');
  if (si === -1) assert.equal(a.length, 3);
  else {
    assert.equal(si, 2);
    assert.equal(a.length, 5);
    assert.ok(fs.statSync(a[3]).isDirectory());
    const rel = path.relative(a[3], a[1]);
    assert.ok(rel !== '' && !rel.startsWith('..') && !path.isAbsolute(rel));
  }
}

async function realServer(options) {
  const calls = [];
  const spawnImpl = (command, args, spawnOptions) => {
    const call = { command, args: args.slice(), options: spawnOptions };
    calls.push(call);
    auditNativeCall(call);
    return childProcess.spawn(command, args, spawnOptions);
  };
  const api = startInProcess({ spawnImpl });
  const initOptions = Object.assign({
    cliPath: NATIVE_CLI,
    enableDiagnostics: true,
    diagnosticDebounceMs: 20,
    checkTimeoutMs: 10000,
    maxDocumentChars: 400000
  }, options || {});
  const res = await api.initialize(initOptions);
  assert.equal(hasOwn(res, 'result'), true, 'initialize failed: ' + JSON.stringify(res.error || res));
  api.nativeCalls = calls;
  return api;
}

function openExisting(api, file, version) {
  const text = fs.readFileSync(file, 'utf8');
  const uri = fileUrl(file);
  api.open({ uri, languageId: 'jadeer', version: version === undefined ? 1 : version, text });
  return { uri, text };
}

async function shutdownAndExit(api) {
  const r = await api.request('shutdown');
  assert.equal(r.result, null);
  api.notify('exit');
  return api.waitExit(5000);
}

function startRealServerChild() {
  const child = childProcess.spawn(process.execPath, [path.join(REPO_ROOT, 'lsp', 'server.js'), '--stdio'], {
    stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true
  });
  const peer = createPeer(child.stdout, child.stdin);
  let stderrText = '';
  child.stderr.on('data', (d) => { stderrText += d.toString('utf8'); });
  const exitPromise = new Promise((resolve) => child.on('close', (code, signal) => resolve({ code, signal })));
  return { child, peer, exitPromise, stderr: () => stderrText };
}

// ---------------------------------------------------------------------------

test('D01 (real): clean hello.jde → publishDiagnostics [] with version, single-file argv, no sema-root', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  const tempBefore = listLspTempDirs();
  try {
    const file = path.join(DIAG_FIXTURES, 'hello.jde');
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.version, 1);
    assert.deepEqual(pub.params.diagnostics, []);
    assert.equal(api.nativeCalls.length, 1);
    assert.deepEqual(api.nativeCalls[0].args, ['check', file, '--json'], 'hello has no imports/main.jde → single-file mode');
    assert.equal(api.nativeCalls[0].command, NATIVE_CLI);
    assert.equal(path.resolve(api.nativeCalls[0].options.cwd).toLowerCase(), path.resolve(DIAG_FIXTURES).toLowerCase());
    assert.equal(await shutdownAndExit(api), 0);
    await delay(40);
    assert.deepEqual(leftoverLspTempDirs(tempBefore), [], 'direct mode creates no temp directory');
  } finally {
    api.dispose();
  }
});

test('D02 (real): sema_undefined.jde exit 4 → exact Diagnostic fields and UTF-16 range (PF-K timing included)', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  try {
    const file = path.join(DIAG_FIXTURES, 'sema_undefined.jde');
    const { uri } = openExisting(api, file);
    const t0 = Date.now();
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    const elapsed = Date.now() - t0;
    assert.ok(elapsed < 5000, 'PF-K: didOpen/open → publish within 5s hard threshold (took ' + elapsed + 'ms)');
    assert.equal(pub.params.version, 1);
    assert.deepEqual(pub.params.diagnostics, [{
      range: { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } },
      severity: 1,
      code: 'UndefinedName',
      source: 'jadeer-cli',
      message: "undefined name 'undefined_name'",
      data: { phase: 'sema', module: 'sema_undefined' }
    }]);
    assert.equal(api.nativeCalls.length, 1);
    assert.deepEqual(api.nativeCalls[0].args, ['check', file, '--json']);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('D03 (real): emoji fixture → native 2:16–2:30 maps to (1,16)–(1,30), not 15..29', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  try {
    const file = path.join(FIXTURES_DIR, 'emoji.jde');
    assert.equal(readFixture('emoji.jde'), 'func main() -> void:\n    print("😀", undefined_name)\n');
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.diagnostics.length, 1);
    const d = pub.params.diagnostics[0];
    assert.equal(d.code, 'UndefinedName');
    assert.equal(d.severity, 1);
    assert.equal(d.source, 'jadeer-cli');
    assert.deepEqual(d.range, { start: { line: 1, character: 16 }, end: { line: 1, character: 30 } });
    const line = '    print("😀", undefined_name)';
    assert.equal(line.slice(d.range.start.character, d.range.end.character), 'undefined_name');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('D04 (real): CRLF fixture → range (1,10)–(1,24), line unaffected by \\r', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  try {
    const file = path.join(FIXTURES_DIR, 'crlf.jde');
    const raw = fs.readFileSync(file);
    assert.ok(raw.includes(Buffer.from('\r\n')));
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.diagnostics.length, 1);
    assert.deepEqual(pub.params.diagnostics[0].range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
    assert.equal(pub.params.diagnostics[0].code, 'UndefinedName');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('D05 (real): proj/app/main.jde → --sema-root proj (import resolution), diag in lib.util filtered → []', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  try {
    const proj = path.join(DIAG_FIXTURES, 'proj');
    const file = path.join(proj, 'app', 'main.jde');
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.version, 1);
    assert.deepEqual(pub.params.diagnostics, [], 'the only native diagnostic belongs to lib.util → filtered for the trigger document');
    assert.equal(api.nativeCalls.length, 1);
    const args = api.nativeCalls[0].args;
    const si = args.indexOf('--sema-root');
    assert.notEqual(si, -1, 'project mode must pass --sema-root');
    assert.equal(path.resolve(args[si + 1]).toLowerCase(), path.resolve(proj).toLowerCase());
    assert.equal(fs.existsSync(path.join(proj, 'main.jde')), false, 'fixture has no root main.jde: root came from import resolution');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('D06 (real): proj/lib/util.jde publishes its own UndefinedName at (1,11)–(1,22)', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  try {
    const file = path.join(DIAG_FIXTURES, 'proj', 'lib', 'util.jde');
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.diagnostics.length, 1);
    const d = pub.params.diagnostics[0];
    assert.deepEqual(d.range, { start: { line: 1, character: 11 }, end: { line: 1, character: 22 } });
    assert.equal(d.code, 'UndefinedName');
    assert.equal(d.data.module, 'util');
    // No imports and no main.jde ancestor → single-file mode (acceptable limit §6.5.5).
    assert.equal(api.nativeCalls[0].args.includes('--sema-root'), false);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('D09 (real): untitled document is checked in an isolated temp workspace and published on the untitled uri', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  const tempBefore = listLspTempDirs();
  try {
    const uri = 'untitled:Untitled-1';
    const text = 'func main() -> void:\n    print(undefined_name)\n';
    api.open({ uri, languageId: 'jadeer', version: 1, text });
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.uri, uri, 'uri is the original untitled uri');
    assert.equal(pub.params.version, 1);
    assert.equal(pub.params.diagnostics.length, 1);
    const d = pub.params.diagnostics[0];
    assert.equal(d.code, 'UndefinedName');
    assert.deepEqual(d.range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
    assert.equal(api.nativeCalls.length, 1);
    const args = api.nativeCalls[0].args;
    assert.equal(args.includes('--sema-root'), false, 'isolated temp single-file mode has no --sema-root');
    const tempEntry = args[1];
    assert.equal(path.basename(tempEntry), 'main.jde');
    assert.ok(path.resolve(tempEntry).toLowerCase().startsWith(path.resolve(os.tmpdir()).toLowerCase()));
    assert.ok(path.resolve(tempEntry).toLowerCase().includes('jadeer-lsp-'));
    await api.handle.waitForDiagnosticsIdle();
    assert.equal(fs.existsSync(path.dirname(tempEntry)), false, 'isolated temp dir cleaned after the check');
    assert.equal(await shutdownAndExit(api), 0);
    await delay(30);
    assert.deepEqual(leftoverLspTempDirs(tempBefore), []);
  } finally {
    api.dispose();
  }
});

test('D10 (real): unsaved buffer text is diagnosed; the disk file and tree stay byte-identical; temp workspace cleaned', { skip: NATIVE_SKIP }, async () => {
  const tmp = makeTempDir();
  const tempBefore = listLspTempDirs();
  const api = await realServer();
  try {
    const file = path.join(tmp, 'clean.jde');
    const original = 'func main() -> void:\n    print("hi")\n';
    writeFile(file, original);
    const snapshotBefore = snapshotTree(tmp);
    const uri = fileUrl(file);
    const { text } = openExisting(api, file);
    const first = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.deepEqual(first.params.diagnostics, []);
    assert.equal(api.nativeCalls.length, 1);
    assert.equal(api.nativeCalls[0].args[1], file, 'clean buffer → direct mode on the real file');

    const dirty = 'func main() -> void:\n    print(undefined_name)\n';
    assert.notEqual(dirty.length, original.length);
    api.change(uri, 2, dirty); // no save
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.version, 2);
    assert.equal(pub.params.diagnostics.length, 1);
    assert.deepEqual(pub.params.diagnostics[0].range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
    assert.equal(pub.params.diagnostics[0].code, 'UndefinedName');
    assert.equal(api.nativeCalls.length, 2);
    const tempEntry = api.nativeCalls[1].args[1];
    assert.notEqual(path.resolve(tempEntry).toLowerCase(), path.resolve(file).toLowerCase(), 'dirty buffer must not be written to the real file path');
    assert.ok(tempEntry.toLowerCase().includes('jadeer-lsp-'));
    assert.deepEqual(fs.readFileSync(file, 'utf8'), original, 'disk file unchanged');
    assert.deepEqual(snapshotTree(tmp), snapshotBefore, 'no new/modified/deleted files in the user tree');
    assert.equal(fs.readdirSync(tmp).some((n) => n.endsWith('.jbc')), false, 'no .jbc side effect');
    await api.handle.waitForDiagnosticsIdle();
    assert.equal(fs.existsSync(path.dirname(tempEntry)), false, 'temp workspace cleaned');
    assert.equal(await shutdownAndExit(api), 0);
    await delay(30);
    assert.deepEqual(leftoverLspTempDirs(tempBefore), []);
    assert.deepEqual(snapshotTree(tmp), snapshotBefore);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D11 (real): dirty lib overlay in a project shadow produces a TypeMismatch diagnostic in app/main while both disk files stay unchanged', { skip: NATIVE_SKIP }, async () => {
  const tmp = makeTempDir();
  const tempBefore = listLspTempDirs();
  const api = await realServer();
  try {
    const mainFile = path.join(tmp, 'app', 'main.jde');
    const utilFile = path.join(tmp, 'lib', 'util.jde');
    const mainText = 'from lib.util import helper\nfunc main() -> void:\n    var x: int = helper()\n';
    const utilClean = 'func helper() -> int:\n    return 1\n';
    const utilDirty = 'func helper() -> String:\n    return 1\n';
    writeFile(mainFile, mainText);
    writeFile(utilFile, utilClean);
    const before = snapshotTree(tmp);

    const mainOpen = openExisting(api, mainFile);
    const utilOpen = openExisting(api, utilFile);
    const pubMainClean = await waitDiagnostics(api, mainOpen.uri, { timeoutMs: 8000 });
    const pubUtilClean = await waitDiagnostics(api, utilOpen.uri, { timeoutMs: 8000 });
    assert.deepEqual(pubMainClean.params.diagnostics, [], 'clean project check is clean');
    assert.deepEqual(pubUtilClean.params.diagnostics, []);
    // Main check used the real project root (import resolution → tmp).
    const mainCall = api.nativeCalls.find((c) => c.args[1] === mainFile);
    assert.ok(mainCall, 'clean project check used the real entry (direct mode)');
    assert.equal(path.resolve(mainCall.args[3]).toLowerCase(), path.resolve(tmp).toLowerCase());

    // Unsaved change in lib/util.jde (return type becomes String) — do not save.
    api.change(utilOpen.uri, 2, utilDirty);
    const pubUtilDirty = await waitDiagnostics(api, utilOpen.uri, { timeoutMs: 8000 });
    // util itself has no project root: it is checked in an isolated workspace and reports its own mismatch.
    assert.ok(pubUtilDirty.params.diagnostics.some((d) => d.code === 'ReturnTypeMismatch' || d.code === 'TypeMismatch'),
      'the dirty library buffer reports its own type error');

    // Trigger main: must be checked in a shadow workspace with both overlays.
    api.save(mainOpen.uri);
    const pubMain = await waitDiagnostics(api, mainOpen.uri, { timeoutMs: 8000 });
    assert.equal(pubMain.params.version, 1);
    const codes = pubMain.params.diagnostics.map((d) => d.code);
    assert.ok(codes.includes('TypeMismatch'), 'expected TypeMismatch from the shadow overlay, got: ' + JSON.stringify(codes));
    const tm = pubMain.params.diagnostics.find((d) => d.code === 'TypeMismatch');
    assert.equal(tm.severity, 1);
    assert.equal(tm.source, 'jadeer-cli');
    assert.deepEqual(tm.data, { phase: 'sema', module: 'app.main' });
    assert.deepEqual(tm.range, { start: { line: 2, character: 4 }, end: { line: 2, character: 25 } });
    assert.equal(tm.message, 'cannot assign String to int');
    // ReturnTypeMismatch (file lib.util) is filtered out of main's publish.
    assert.equal(pubMain.params.diagnostics.some((d) => d.code === 'ReturnTypeMismatch'), false,
      'diagnostics of other files are not attached to the trigger document');

    const shadowMainCall = api.nativeCalls[api.nativeCalls.length - 1];
    const args = shadowMainCall.args;
    const si = args.indexOf('--sema-root');
    assert.notEqual(si, -1, 'shadow project check passes --sema-root <temp>');
    const shadowRoot = args[si + 1];
    assert.notEqual(path.resolve(shadowRoot).toLowerCase(), path.resolve(tmp).toLowerCase());
    assert.notEqual(path.resolve(args[1]).toLowerCase(), path.resolve(mainFile).toLowerCase());
    assert.equal(fs.readFileSync(path.join(shadowRoot, 'lib', 'util.jde'), 'utf8'), utilDirty, 'shadow contains dirty util overlay');
    assert.equal(fs.readFileSync(path.join(shadowRoot, 'app', 'main.jde'), 'utf8'), mainText, 'shadow contains main buffer');
    assert.notEqual(path.resolve(shadowRoot).toLowerCase(), path.resolve(tmp).toLowerCase());

    // User tree is byte-identical — neither file was written back.
    assert.deepEqual(snapshotTree(tmp), before, 'disk files unchanged after dirty project diagnostics');
    assert.equal(fs.readFileSync(utilFile, 'utf8'), utilClean);
    assert.equal(fs.readFileSync(mainFile, 'utf8'), mainText);

    await api.handle.waitForDiagnosticsIdle();
    assert.equal(fs.existsSync(shadowRoot), false, 'shadow workspace removed after the check');
    assert.equal(await shutdownAndExit(api), 0);
    await delay(30);
    assert.deepEqual(leftoverLspTempDirs(tempBefore), [], 'no jadeer-lsp-* residue');
    assert.deepEqual(snapshotTree(tmp), before);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D28 (real): paths with spaces/non-ASCII/&/;/( ) work end-to-end through the native CLI', { skip: NATIVE_SKIP }, async () => {
  const tmp = makeTempDir();
  const api = await realServer();
  try {
    const dir = path.join(tmp, '我的 项目 (v2)&x;y');
    fs.mkdirSync(dir, { recursive: true });
    const file = path.join(dir, 'a & b.jde');
    writeFile(file, 'func main() -> void:\n    print(undefined_name)\n');
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.diagnostics.length, 1);
    assert.equal(pub.params.diagnostics[0].code, 'UndefinedName');
    assert.deepEqual(pub.params.diagnostics[0].range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
    assert.equal(api.nativeCalls[0].args[1], file, 'literal path passed as one argv element (shell:false)');
    assert.equal(api.nativeCalls[0].options.shell, false);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D31 (real): nonexistent cliPath → cleared diagnostics + log; a fresh server with a valid cliPath recovers', { skip: NATIVE_SKIP }, async () => {
  const tmp = makeTempDir();
  const bad = path.join(tmp, 'definitely-not-jadeer.exe');
  const file = path.join(DIAG_FIXTURES, 'sema_undefined.jde');
  let api = await realServer({ cliPath: bad });
  try {
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.deepEqual(pub.params.diagnostics, []);
    assert.equal(pub.params.version, 1);
    assert.match(api.stderr(), /tool-missing/);
    assert.ok(!api.nativeCalls[0].args.includes('--diagnostics-json'));
    assert.ok(!api.nativeCalls[0].args.includes('-o'));
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
  api = await realServer();
  try {
    const { uri } = openExisting(api, file);
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.diagnostics.length, 1);
    assert.equal(pub.params.diagnostics[0].code, 'UndefinedName');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D26 (real control): without --sema-root the app/lib fixture yields pseudo EmitError diagnostics — why the server always resolves a root', { skip: NATIVE_SKIP }, async () => {
  const file = path.join(DIAG_FIXTURES, 'proj', 'app', 'main.jde');
  const run = childProcess.spawnSync(NATIVE_CLI, ['check', file, '--json'], {
    encoding: 'utf8', windowsHide: true, timeout: 10000
  });
  assert.equal(run.status, 4, 'single-file mode exit 4: ' + run.stderr);
  const doc = JSON.parse(run.stdout);
  assert.equal(doc.mode, 'single');
  assert.equal(doc.semaRoot, null);
  assert.equal(doc.ok, false);
  assert.equal(doc.diagnostics.length, 2);
  for (const d of doc.diagnostics) {
    assert.equal(d.code, 'EmitError');
    assert.equal(d.phase, 'emit');
    assert.equal(d.module, '');
    assert.equal(hasOwn(d, 'file'), false);
    assert.equal(hasOwn(d, 'span'), false);
  }
  // Contrast: D05 shows the server passes --sema-root <proj> for the same entry
  // and filters the lib.util diagnostic, so no pseudo EmitError is published.
});

test('D08 (real): every native spawn satisfies the argv/options audit; D01–D06 used no --diagnostics-json/-o', { skip: NATIVE_SKIP }, async () => {
  const api = await realServer();
  try {
    const files = [
      path.join(DIAG_FIXTURES, 'hello.jde'),
      path.join(DIAG_FIXTURES, 'sema_undefined.jde'),
      path.join(DIAG_FIXTURES, 'proj', 'app', 'main.jde'),
      path.join(DIAG_FIXTURES, 'proj', 'lib', 'util.jde')
    ];
    for (const file of files) {
      const { uri } = openExisting(api, file);
      await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    }
    assert.equal(api.nativeCalls.length, files.length);
    for (const call of api.nativeCalls) {
      auditNativeCall(call);
      assert.equal(fs.existsSync(call.args[1]), true);
      assert.equal(call.options.env, process.env);
    }
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('BOOT/PF-A/PF-J/RESTART (real child): initialize round-trip < 1.5s, idle 300ms spawns nothing, shutdown+exit prompt', { skip: NATIVE_SKIP }, async () => {
  const real = startRealServerChild();
  try {
    const t0 = Date.now();
    real.child.stdin.write(encodeFrame({
      jsonrpc: '2.0', id: 1, method: 'initialize',
      params: {
        processId: null,
        clientInfo: { name: 'jadeer-lsp-tests' },
        capabilities: { general: { positionEncodings: ['utf-16'] } },
        initializationOptions: { cliPath: NATIVE_CLI, enableDiagnostics: true, diagnosticDebounceMs: 300, checkTimeoutMs: 10000, maxDocumentChars: 400000 }
      }
    }));
    const initRes = await real.peer.waitFor((m) => m.id === 1, { label: 'real initialize', timeoutMs: 8000 });
    const initMs = Date.now() - t0;
    assert.equal(hasOwn(initRes, 'result'), true);
    assert.equal(initRes.result.serverInfo.name, 'jadeer-lsp');
    assert.ok(initMs < 1500, 'PF-A hard threshold: initialize round-trip ' + initMs + 'ms');
    real.peer.send({ jsonrpc: '2.0', method: 'initialized', params: {} });

    // PF-J: idle for 300ms → no notifications/requests from the server, no output at all.
    const msgCount = real.peer.messages.length;
    await delay(300);
    assert.equal(real.peer.messages.length, msgCount, 'idle server must not emit anything');

    const t1 = Date.now();
    real.peer.send({ jsonrpc: '2.0', id: 2, method: 'shutdown' });
    const sd = await real.peer.waitFor((m) => m.id === 2, { label: 'real shutdown' });
    assert.equal(sd.result, null);
    real.peer.send({ jsonrpc: '2.0', method: 'exit' });
    const exit = await Promise.race([
      real.exitPromise,
      delay(5000).then(() => { throw new Error('real server did not exit after shutdown+exit'); })
    ]);
    const elapsed = Date.now() - t1;
    assert.equal(exit.code, 0);
    assert.ok(elapsed < 2000, 'shutdown→exit+process exit took ' + elapsed + 'ms (hard budget 2s)');
    // Every byte the server wrote can be parsed as a strict Content-Length frame.
    const raw = real.peer.rawStdout();
    assert.ok(raw.length > 0);
    assert.doesNotThrow(() => strictParseFrames(raw));
  } finally {
    try { real.child.kill(); } catch (_) { /* ignore */ }
  }
});

test('D27/invariant: native fixture trees are untouched by all real-CLI tests (no .jbc, no buffer write-back)', { skip: NATIVE_SKIP }, async () => {
  await delay(50);
  assert.deepEqual(snapshotTree(DIAG_FIXTURES), fixtureSnapshotsBefore.diag, 'compiler/fixtures/diagnostics_json must be byte-identical');
  assert.deepEqual(snapshotTree(FIXTURES_DIR), fixtureSnapshotsBefore.lsp, 'lsp/tests/fixtures must be byte-identical');
  const names = fs.readdirSync(DIAG_FIXTURES).filter((n) => n.endsWith('.jbc') || n.includes('jadeer-tmp'));
  assert.deepEqual(names, []);
});
