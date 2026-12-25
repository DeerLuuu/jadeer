'use strict';

// T-VSC-P11 / T-VSC-P12 / T-VSC-N03 / T-VSC-N05 / T-VSC-N06 / T-VSC-N10 /
// T-VSC-GC05 / T-VSC-GC08 — diagnostic bridge.

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const {
  runCheck,
  parseCheckOutput,
  writeTempRoot,
  cleanupTempRoot,
  DEFAULT_CHECK_TIMEOUT_MS
} = require('../../src/vscode/checkCli');

const NODE = process.execPath;
const REAL_CLI = (() => {
  const base = path.resolve(__dirname, '..', '..', 'runtime', 'target', 'debug');
  for (const name of ['jadeer.exe', 'jadeer']) {
    const p = path.join(base, name);
    try { if (fs.existsSync(p) && fs.statSync(p).isFile()) return p; } catch (_) { /* ignore */ }
  }
  return null;
})();

function makeRoot(scriptBody) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'jadeer-check-test-'));
  if (scriptBody !== undefined && scriptBody !== null) {
    fs.writeFileSync(path.join(root, 'check'), scriptBody, 'utf8');
  }
  return root;
}

function removeRoot(root) {
  try { fs.rmSync(root, { recursive: true, force: true }); } catch (_) { /* ignore */ }
}

function sleep(ms) { return new Promise((resolve) => setTimeout(resolve, ms)); }

async function waitFor(fn, timeoutMs) {
  const limit = timeoutMs || 3000;
  const start = Date.now();
  while (Date.now() - start < limit) {
    if (fn()) return true;
    await sleep(15);
  }
  return false;
}

function processAlive(pid) {
  try { process.kill(pid, 0); return true; } catch (err) { return err.code === 'EPERM'; }
}

// ---------------------------------------------------------------- parseCheckOutput

test('P11: parseCheckOutput parses all four categories, positional & position-less headers, payload codes and related notes', () => {
  const text = [
    'main.jde:2:18: semantic[TypeMismatch]: cannot initialize a value of type int with String',
    '        var x: int = "s"',
    '                     ^^^',
    '    = note: declared here (1:5)',
    '    = note: second note with (parens) (3:4)',
    'game/main.jde:10:3: parse[Parse(ExpectedToken)]: expected token',
    '    bad line',
    '        ^^',
    'semantic[ProjectRootInvalid]: project root is invalid',
    'lower[MissingSemanticInfo]: boom',
    'runtime[InternalError]: odd',
    ''
  ].join('\n');
  const diags = parseCheckOutput(text);
  assert.equal(diags.length, 5);

  assert.equal(diags[0].path, 'main.jde');
  assert.equal(diags[0].line, 1, '1-based line 2 → 0-based 1');
  assert.equal(diags[0].character, 17, '1-based column 18 → 0-based 17');
  assert.equal(diags[0].category, 'semantic');
  assert.equal(diags[0].code, 'TypeMismatch');
  assert.equal(diags[0].message, 'cannot initialize a value of type int with String');
  assert.deepEqual(diags[0].related, [
    { message: 'declared here', line: 0, character: 4 },
    { message: 'second note with (parens)', line: 2, character: 3 }
  ]);

  assert.equal(diags[1].path, 'game/main.jde');
  assert.equal(diags[1].line, 9);
  assert.equal(diags[1].character, 2);
  assert.equal(diags[1].category, 'parse');
  assert.equal(diags[1].code, 'Parse(ExpectedToken)', 'payload in brackets is preserved');
  assert.equal(diags[1].message, 'expected token');

  assert.deepEqual(diags[2], {
    path: null, line: null, character: null, category: 'semantic', code: 'ProjectRootInvalid',
    message: 'project root is invalid', related: []
  });
  assert.equal(diags[3].category, 'lower');
  assert.equal(diags[3].code, 'MissingSemanticInfo');
  assert.equal(diags[3].message, 'boom');
  assert.equal(diags[3].line, null);
  assert.equal(diags[4].category, 'runtime');
  assert.equal(diags[4].code, 'InternalError');
  assert.deepEqual(diags[4].related, []);

  // Every diagnostic has the frozen RawDiagnostic key set.
  for (const d of diags) assert.deepEqual(Object.keys(d).sort(), ['category', 'character', 'code', 'line', 'message', 'path', 'related']);
});

test('P11: CRLF input parses identically; malformed / empty / non-diagnostic text yields []', () => {
  const lf = 'main.jde:1:1: semantic[TypeMismatch]: bad\n    x\n    ^\n    = note: see (2:3)\n';
  const crlf = lf.replace(/\n/g, '\r\n');
  assert.deepEqual(parseCheckOutput(crlf), parseCheckOutput(lf));
  assert.equal(parseCheckOutput(lf)[0].related[0].message, 'see');
  assert.equal(parseCheckOutput(lf)[0].related[0].line, 1);
  assert.equal(parseCheckOutput(lf)[0].related[0].character, 2);

  for (const junk of ['', '   \n', 'error: something went wrong', 'Usage: jadeer <COMMAND> <SOURCE_ROOT>\n', 'main.jde:1:2: unknown[Code]: nope\n', 'semantic[]: empty code\n', 'semantic[Bad]:missing space\n']) {
    assert.deepEqual(parseCheckOutput(junk), [], 'junk yields []: ' + JSON.stringify(junk));
  }
  assert.throws(() => parseCheckOutput(123), TypeError);

  // Indented lines belong to the previous diagnostic; a header-looking line with
  // 4-space indentation is a continuation (source/caret line) and must not start a block.
  const text = [
    'a.jde:1:1: semantic[X]: first',
    '    a.jde:2:2: semantic[Y]: not a header because it is indented',
    'b.jde:3:4: parse[Z]: second',
    ''
  ].join('\n');
  const diags = parseCheckOutput(text);
  assert.equal(diags.length, 2);
  assert.equal(diags[0].code, 'X');
  assert.equal(diags[1].code, 'Z');

  // A blank line ends the indented continuation, so a header after it is parsed.
  const afterBlank = 'a.jde:1:1: semantic[X]: first\n    src\n\nb.jde:2:2: semantic[Y]: second\n';
  assert.equal(parseCheckOutput(afterBlank).length, 2);
});

// ---------------------------------------------------------------- temp roots

test('writeTempRoot / cleanupTempRoot create nested files under os.tmpdir, strip traversal, and clean up', async () => {
  const marker = 'jadeer-vscode-test-' + process.pid + '-';
  const files = [
    { relativePath: 'main.jde', text: 'func main() -> void:\n    pass\n' },
    { relativePath: 'game/util.jde', text: 'func helper() -> int:\n    return 1\n' },
    { relativePath: '..\\escape.txt', text: 'must stay inside root' }
  ];
  const root = await writeTempRoot(marker, files);
  try {
    assert.ok(fs.existsSync(root));
    assert.ok(path.basename(root).startsWith(marker));
    assert.equal(fs.readFileSync(path.join(root, 'main.jde'), 'utf8'), files[0].text);
    assert.equal(fs.readFileSync(path.join(root, 'game', 'util.jde'), 'utf8'), files[1].text);
    assert.equal(fs.readFileSync(path.join(root, 'escape.txt'), 'utf8'), 'must stay inside root', 'traversal is stripped, file kept inside root');
    assert.equal(fs.existsSync(path.join(path.dirname(root), 'escape.txt')), false);
  } finally {
    await cleanupTempRoot(root);
  }
  assert.equal(fs.existsSync(root), false);
  await cleanupTempRoot(root); // idempotent, never throws
  await cleanupTempRoot('');
  await cleanupTempRoot(null);
  await cleanupTempRoot(undefined);
});

// ---------------------------------------------------------------- runCheck via node-as-cli stubs

test('runCheck maps exit codes / stderr to clean, diagnostics, invalid-output, usage-error and spawn-error', async () => {
  // clean (exit 0)
  {
    const root = makeRoot('process.stderr.write(""); process.exit(0);');
    try {
      const r = await runCheck({ cliPath: NODE, rootPath: root });
      assert.equal(r.kind, 'clean');
      assert.equal(r.exitCode, 0);
      assert.deepEqual(r.diagnostics, []);
      assert.equal(r.stderr, '');
    } finally { removeRoot(root); }
  }
  // diagnostics (exit 1 with parseable stderr)
  {
    const root = makeRoot([
      'process.stderr.write("main.jde:2:4: semantic[TypeMismatch]: bad value\\n    var x: int = 1\\n       ^\\n");',
      'process.exit(1);',
      ''
    ].join('\n'));
    try {
      const r = await runCheck({ cliPath: NODE, rootPath: root });
      assert.equal(r.kind, 'diagnostics');
      assert.equal(r.exitCode, 1);
      assert.equal(r.diagnostics.length, 1);
      assert.equal(r.diagnostics[0].path, 'main.jde');
      assert.equal(r.diagnostics[0].line, 1);
      assert.equal(r.diagnostics[0].character, 3);
      assert.equal(r.diagnostics[0].code, 'TypeMismatch');
      assert.ok(r.stderr.includes('semantic[TypeMismatch]'));
    } finally { removeRoot(root); }
  }
  // invalid-output (exit 1, stderr not parseable)
  {
    const root = makeRoot('process.stderr.write("this is not a diagnostic at all\\n"); process.exit(1);');
    try {
      const r = await runCheck({ cliPath: NODE, rootPath: root });
      assert.equal(r.kind, 'invalid-output');
      assert.equal(r.exitCode, 1);
      assert.deepEqual(r.diagnostics, []);
      assert.ok(r.stderr.includes('not a diagnostic'));
    } finally { removeRoot(root); }
  }
  // invalid-output (exit 1, empty stderr)
  {
    const root = makeRoot('process.exit(1);');
    try {
      const r = await runCheck({ cliPath: NODE, rootPath: root });
      assert.equal(r.kind, 'invalid-output');
      assert.deepEqual(r.diagnostics, []);
    } finally { removeRoot(root); }
  }
  // usage-error (exit 2)
  {
    const root = makeRoot('process.stderr.write("error: bad args\\nUsage: jadeer <COMMAND> <SOURCE_ROOT> [-- ARG...]\\n"); process.exit(2);');
    try {
      const r = await runCheck({ cliPath: NODE, rootPath: root });
      assert.equal(r.kind, 'usage-error');
      assert.equal(r.exitCode, 2);
      assert.deepEqual(r.diagnostics, []);
      assert.ok(r.stderr.includes('Usage: jadeer'));
    } finally { removeRoot(root); }
  }
  // unexpected exit code → spawn-error (with stderr kept for logging)
  {
    const root = makeRoot('process.stderr.write("crash detail\\n"); process.exit(3);');
    try {
      const r = await runCheck({ cliPath: NODE, rootPath: root });
      assert.equal(r.kind, 'spawn-error');
      assert.equal(r.exitCode, 3);
      assert.deepEqual(r.diagnostics, []);
      assert.ok(r.stderr.includes('crash detail'));
    } finally { removeRoot(root); }
  }
});

test('N03: missing CLI → tool-missing (including the Windows .exe retry path); directory CLI → spawn-error', async () => {
  // absolute path with a dot in the basename → no .exe retry, ENOENT → tool-missing
  const missing = path.join(os.tmpdir(), 'jadeer-definitely-missing-' + process.pid + '.bin');
  const r = await runCheck({ cliPath: missing, rootPath: makeRoot('process.exit(0);') });
  // root was only used to run; CLI path missing regardless
  assert.equal(r.kind, 'tool-missing');
  assert.equal(r.exitCode, null);
  assert.deepEqual(r.diagnostics, []);
  assert.ok(typeof r.stderr === 'string' && r.stderr.length > 0);

  // basename without a dot: on win32 a '.exe' retry happens, still missing → tool-missing.
  const missingNoExt = path.join(os.tmpdir(), 'jadeer-definitely-missing-' + process.pid);
  const r2 = await runCheck({ cliPath: missingNoExt });
  assert.equal(r2.kind, 'tool-missing');

  // cliPath points at a directory → spawn-error (not "tool missing").
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'jadeer-check-dir-'));
  try {
    const r3 = await runCheck({ cliPath: dir });
    assert.equal(r3.kind, 'spawn-error');
    assert.deepEqual(r3.diagnostics, []);
  } finally { removeRoot(dir); }
});

test('runCheck writes the document buffers into rootPath and leaves a caller-owned root intact', async () => {
  const marker = path.join(os.tmpdir(), 'jadeer-check-seen-' + process.pid + '-' + Date.now() + '.json');
  const script = [
    'const fs = require("fs"); const path = require("path");',
    'fs.writeFileSync(' + JSON.stringify(marker) + ', JSON.stringify({ root: process.cwd(), main: fs.readFileSync(path.join(process.cwd(), "main.jde"), "utf8") }));',
    'process.exit(0);'
  ].join('\n');
  const root = makeRoot(script);
  try {
    const text = 'func main() -> void:\n    print(42)\n';
    const r = await runCheck({ cliPath: NODE, rootPath: root, files: [{ relativePath: 'main.jde', text }, { relativePath: 'sub/extra.jde', text: 'var x: int = 1\n' }] });
    assert.equal(r.kind, 'clean');
    const seen = JSON.parse(fs.readFileSync(marker, 'utf8'));
    assert.equal(seen.main, text);
    assert.equal(fs.existsSync(root), true, 'a caller-provided root is NOT deleted by runCheck');
    assert.equal(fs.readFileSync(path.join(root, 'sub', 'extra.jde'), 'utf8'), 'var x: int = 1\n');
    assert.equal(fs.existsSync(marker), true);
  } finally {
    removeRoot(root);
    try { fs.unlinkSync(marker); } catch (_) { /* ignore */ }
  }
});

test('GC08: runCheck creates its own temp root from files when rootPath is absent and removes it in finally', async () => {
  const marker = path.join(os.tmpdir(), 'jadeer-check-root-' + process.pid + '-' + Date.now() + '.json');
  const script = [
    'const fs = require("fs"); const path = require("path");',
    'fs.writeFileSync(' + JSON.stringify(marker) + ', JSON.stringify({ root: process.cwd(), main: fs.readFileSync(path.join(process.cwd(), "main.jde"), "utf8") }));',
    'process.exit(0);'
  ].join('\n');
  try {
    const text = 'func main() -> void:\n    pass\n';
    const r = await runCheck({
      cliPath: NODE,
      files: [{ relativePath: 'check', text: script }, { relativePath: 'main.jde', text }]
    });
    assert.equal(r.kind, 'clean');
    const seen = JSON.parse(fs.readFileSync(marker, 'utf8'));
    assert.ok(seen.root && path.isAbsolute(seen.root));
    assert.ok(seen.root.startsWith(os.tmpdir()));
    assert.equal(seen.main, text);
    assert.equal(fs.existsSync(seen.root), false, 'temp root removed before runCheck resolved');
  } finally {
    try { fs.unlinkSync(marker); } catch (_) { /* ignore */ }
  }
});

test('T-VSC timeout: a hanging CLI is killed and reported as timeout', async () => {
  const root = makeRoot('setInterval(() => {}, 1000);');
  try {
    const start = Date.now();
    const r = await runCheck({ cliPath: NODE, rootPath: root, timeoutMs: 250 });
    const elapsed = Date.now() - start;
    assert.equal(r.kind, 'timeout');
    assert.deepEqual(r.diagnostics, []);
    assert.ok(elapsed >= 200 && elapsed < 3000, 'timeout mapping resolves promptly, took ' + elapsed + 'ms');
    assert.equal(DEFAULT_CHECK_TIMEOUT_MS, 10000);
  } finally { removeRoot(root); }
});

test('GC05: aborting the signal kills the child quickly and discards the result', async () => {
  const pidFile = path.join(os.tmpdir(), 'jadeer-check-pid-' + process.pid + '-' + Date.now() + '.txt');
  const script = [
    'const fs = require("fs");',
    'fs.writeFileSync(' + JSON.stringify(pidFile) + ', String(process.pid));',
    'process.stderr.write("started\\n");',
    'setInterval(() => {}, 1000);'
  ].join('\n');
  const root = makeRoot(script);
  let pid = null;
  try {
    const controller = new AbortController();
    const promise = runCheck({ cliPath: NODE, rootPath: root, timeoutMs: 30000, signal: controller.signal });
    const started = await waitFor(() => fs.existsSync(pidFile), 3000);
    assert.ok(started, 'stub child started');
    pid = Number(fs.readFileSync(pidFile, 'utf8'));
    assert.ok(Number.isInteger(pid) && pid > 0);
    const t0 = Date.now();
    controller.abort();
    const r = await promise;
    const elapsed = Date.now() - t0;
    assert.ok(elapsed < 2000, 'abort settles quickly, took ' + elapsed + 'ms');
    assert.notEqual(r.kind, 'diagnostics');
    assert.equal(r.exitCode, null);
    assert.deepEqual(r.diagnostics, []);
    // The process must actually be gone (kill was delivered).
    const dead = await waitFor(() => !processAlive(pid), 1500);
    assert.ok(dead, 'child process was killed');
  } finally {
    if (pid && processAlive(pid)) { try { process.kill(pid); } catch (_) { /* ignore */ } }
    removeRoot(root);
    try { fs.unlinkSync(pidFile); } catch (_) { /* ignore */ }
  }
});

test('N05: runCheck never rejects for broken output or bad params', async () => {
  const root = makeRoot('process.stderr.write("garbage only\\n"); process.exit(1);');
  try {
    const r = await runCheck({ cliPath: NODE, rootPath: root });
    assert.equal(r.kind, 'invalid-output');
    // Missing params must not throw.
    const r2 = await runCheck();
    assert.ok(r2 && typeof r2.kind === 'string');
    assert.ok(Array.isArray(r2.diagnostics));
  } finally { removeRoot(root); }
});

// ---------------------------------------------------------------- real CLI integration

test('P12: real jadeer CLI integration (clean exit 0, semantic error exit 1, exit 2 usage code)', async (t) => {
  if (!REAL_CLI) {
    t.skip('runtime/target/debug/jadeer[.exe] not built — real CLI integration skipped');
    return;
  }
  // 1) clean program → exit 0 / clean
  {
    const text = 'func main() -> void:\n    print(1)\n';
    const r = await runCheck({ cliPath: REAL_CLI, files: [{ relativePath: 'main.jde', text }], timeoutMs: 60000 });
    assert.equal(r.kind, 'clean', 'clean program: ' + JSON.stringify(r).slice(0, 500));
    assert.equal(r.exitCode, 0);
    assert.deepEqual(r.diagnostics, []);
  }
  // 2) semantic error → exit 1 / diagnostics with correct path/line/col
  {
    const text = 'func main() -> void:\n    var x: int = "s"\n';
    const r = await runCheck({ cliPath: REAL_CLI, files: [{ relativePath: 'main.jde', text }], timeoutMs: 60000 });
    assert.equal(r.kind, 'diagnostics', 'error program: ' + JSON.stringify(r).slice(0, 500));
    assert.equal(r.exitCode, 1);
    assert.ok(r.diagnostics.length >= 1);
    const d = r.diagnostics[0];
    assert.equal(d.path, 'main.jde');
    assert.equal(d.category, 'semantic');
    assert.equal(d.code, 'TypeMismatch');
    assert.equal(d.line, 1, 'line is 0-based (CLI line 2)');
    assert.equal(d.character, 17, 'column is 0-based (CLI column 18)');
    assert.ok(d.message.includes('cannot initialize'));
    assert.ok(r.stderr.includes('semantic[TypeMismatch]'));
  }
  // 3) exit code 2 is the CLI's usage-error code for `check --`.
  {
    const run = spawnSync(REAL_CLI, ['check', '--'], { windowsHide: true, encoding: 'utf8', timeout: 30000 });
    assert.equal(run.status, 2, 'real CLI exits 2 on a usage error');
    assert.ok(String(run.stderr).includes('Usage:'));
  }
  // 3b) exit-2 classification through runCheck itself (node-as-cli stub already
  // covered above; re-assert here so the real-CLI section documents it).
  {
    const root = makeRoot('process.stderr.write("error: bad args\\nUsage: jadeer <COMMAND>\\n"); process.exit(2);');
    try {
      const r = await runCheck({ cliPath: NODE, rootPath: root });
      assert.equal(r.kind, 'usage-error');
      assert.equal(r.exitCode, 2);
    } finally { removeRoot(root); }
  }
  // 4) Windows: bare `jadeer` (without .exe) is retried as jadeer.exe.
  if (process.platform === 'win32') {
    const dir = path.dirname(REAL_CLI);
    const withoutExt = path.join(dir, path.basename(REAL_CLI).replace(/\.exe$/i, ''));
    if (withoutExt !== REAL_CLI) {
      const r = await runCheck({ cliPath: withoutExt, files: [{ relativePath: 'main.jde', text: 'func main() -> void:\n    print(2)\n' }], timeoutMs: 60000 });
      assert.equal(r.kind, 'clean', '.exe retry works: ' + JSON.stringify(r).slice(0, 500));
      assert.equal(r.exitCode, 0);
    }
  }
});
