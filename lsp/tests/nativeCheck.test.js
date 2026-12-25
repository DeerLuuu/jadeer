'use strict';

// lsp/nativeCheck.js: argv, schemaVersion 1 validation, exit classification,
// timeout/cancel/spawn-error handling (§6.2, §6.3), using injected fake children.

const test = require('node:test');
const assert = require('node:assert/strict');
const path = require('path');

const nc = require('../nativeCheck');
const { createFakeCli } = require('./helpers/fakeCli');
const { delay } = require('./helpers/harness');
const { makeTempDir, removeDir } = require('./helpers/tmp');

function cleanDoc(extra) {
  return Object.assign({
    schemaVersion: 1,
    ok: true,
    entry: 'C:/does/not/matter.jde',
    mode: 'single',
    semaRoot: null,
    module: 'x',
    summary: { errors: 0, warnings: 0, notes: 0, total: 0 },
    diagnostics: []
  }, extra || {});
}

function errorDoc(extra) {
  return Object.assign({
    schemaVersion: 1,
    ok: false,
    entry: 'C:/does/not/matter.jde',
    mode: 'single',
    semaRoot: null,
    module: 'x',
    summary: { errors: 1, warnings: 0, notes: 0, total: 1 },
    diagnostics: [{
      severity: 'error', phase: 'sema', code: 'UndefinedName', message: "undefined name 'x'", module: 'x',
      file: 'C:/does/not/matter.jde',
      span: { startLine: 2, startColumn: 11, endLine: 2, endColumn: 12 }
    }]
  }, extra || {});
}

function baseOptions(spawnImpl, extra) {
  return Object.assign({
    cliPath: 'fake-jadeer',
    entry: path.resolve('C:/proj/app/main.jde'),
    semaRoot: path.resolve('C:/proj'),
    cwd: path.resolve('C:/proj'),
    timeoutMs: 2000,
    spawnImpl
  }, extra || {});
}

test('buildArgv: frozen shapes; --json last; no forbidden flags', () => {
  assert.deepEqual(nc.buildArgv('C:/a/main.jde', null), ['check', 'C:/a/main.jde', '--json']);
  assert.deepEqual(nc.buildArgv('C:/a/main.jde', ''), ['check', 'C:/a/main.jde', '--json']);
  assert.deepEqual(nc.buildArgv('C:/a/main.jde', 'C:/proj'), ['check', 'C:/a/main.jde', '--sema-root', 'C:/proj', '--json']);
  assert.throws(() => nc.buildArgv('', null));
  assert.throws(() => nc.buildArgv(null, null));
  for (const argv of [nc.buildArgv('C:/a/main.jde', null), nc.buildArgv('C:/a/main.jde', 'C:/proj')]) {
    assert.equal(argv[0], 'check');
    assert.equal(argv[argv.length - 1], '--json');
    assert.ok(!argv.includes('--diagnostics-json'));
    assert.ok(!argv.includes('-o'));
    assert.ok(!argv.includes('--'));
    assert.ok(!argv.includes('build') && !argv.includes('run'));
  }
});

test('validateDiagnosticDocument: accepts canonical docs (exit 0/4, warnings, extra keys, file without span)', () => {
  assert.deepEqual(nc.validateDiagnosticDocument(cleanDoc(), 0), { ok: true });
  assert.deepEqual(nc.validateDiagnosticDocument(errorDoc(), 4), { ok: true });

  const withWarning = cleanDoc({
    summary: { errors: 0, warnings: 1, notes: 1, total: 2 },
    diagnostics: [
      { severity: 'warning', phase: 'sema', code: 'TraitMemberShadowedByBase', message: 'shadowed', module: 'm', file: 'C:/m.jde' },
      { severity: 'note', phase: 'hir', code: 'SomeNote(X)', message: 'note text', module: 'm' }
    ],
    extraTop: { anything: true }
  });
  withWarning.diagnostics[0].extraDiag = 123;
  assert.deepEqual(nc.validateDiagnosticDocument(withWarning, 0), { ok: true });

  const project = cleanDoc({ mode: 'project', semaRoot: 'C:/proj', entry: 'C:/proj/app/main.jde' });
  assert.deepEqual(nc.validateDiagnosticDocument(project, 0), { ok: true });
});

test('validateDiagnosticDocument: rejects every invalid shape with a reason', () => {
  const cases = [
    ['not object', [], 0],
    ['null', null, 0],
    ['schemaVersion', cleanDoc({ schemaVersion: 2 }), 0],
    ['schemaVersion string', cleanDoc({ schemaVersion: '1' }), 0],
    ['ok type', cleanDoc({ ok: 'true' }), 0],
    ['entry type', cleanDoc({ entry: 5 }), 0],
    ['module type', cleanDoc({ module: null }), 0],
    ['mode', cleanDoc({ mode: 'workspace' }), 0],
    ['single with semaRoot', cleanDoc({ semaRoot: 'C:/proj' }), 0],
    ['project with null semaRoot', cleanDoc({ mode: 'project', semaRoot: null }), 0],
    ['project with number semaRoot', cleanDoc({ mode: 'project', semaRoot: 5 }), 0],
    ['missing summary', (() => { const d = cleanDoc(); delete d.summary; return d; })(), 0],
    ['summary array', cleanDoc({ summary: [] }), 0],
    ['summary negative', cleanDoc({ summary: { errors: -1, warnings: 0, notes: 0, total: 0 } }), 0],
    ['summary float', cleanDoc({ summary: { errors: 0.5, warnings: 0, notes: 0, total: 0 } }), 0],
    ['summary missing notes', cleanDoc({ summary: { errors: 0, warnings: 0, total: 0 } }), 0],
    ['summary total != length', cleanDoc({ summary: { errors: 0, warnings: 0, notes: 0, total: 1 } }), 0],
    ['summary total != sum', cleanDoc({ summary: { errors: 0, warnings: 1, notes: 0, total: 0 } }), 0],
    ['ok != errors==0 (true)', cleanDoc({ ok: true, summary: { errors: 1, warnings: 0, notes: 0, total: 1 }, diagnostics: errorDoc().diagnostics }), 0],
    ['ok != errors==0 (false)', errorDoc({ summary: { errors: 0, warnings: 0, notes: 0, total: 0 }, diagnostics: [] }), 4],
    ['diagnostics not array', cleanDoc({ diagnostics: {} }), 0],
    ['diagnostic null', errorDoc({ diagnostics: [null] }), 4],
    ['bad severity', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { severity: 'info' })] }), 4],
    ['bad phase', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { phase: 'typecheck' })] }), 4],
    ['bad code lowercase start', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { code: '1Bad' })] }), 4],
    ['bad code space', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { code: 'Bad Code' })] }), 4],
    ['empty message', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { message: '' })] }), 4],
    ['message type', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { message: 5 })] }), 4],
    ['module type', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { module: 5 })] }), 4],
    ['empty file', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { file: '' })] }), 4],
    ['file type', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { file: 5 })] }), 4],
    ['span without file', errorDoc({ diagnostics: [(() => { const d = Object.assign({}, errorDoc().diagnostics[0]); delete d.file; return d; })()] }), 4],
    ['span startLine 0', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { span: { startLine: 0, startColumn: 1, endLine: 1, endColumn: 1 } })] }), 4],
    ['span float', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { span: { startLine: 1, startColumn: 1.5, endLine: 1, endColumn: 2 } })] }), 4],
    ['span reversed lines', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { span: { startLine: 2, startColumn: 1, endLine: 1, endColumn: 2 } })] }), 4],
    ['span reversed columns', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { span: { startLine: 1, startColumn: 5, endLine: 1, endColumn: 2 } })] }), 4],
    ['span not object', errorDoc({ diagnostics: [Object.assign({}, errorDoc().diagnostics[0], { span: 'x' })] }), 4],
    ['exit 0 with ok=false', errorDoc(), 0],
    ['exit 4 with ok=true', cleanDoc(), 4]
  ];
  for (const [label, doc, code] of cases) {
    const v = nc.validateDiagnosticDocument(doc, code);
    assert.equal(v.ok, false, label + ' must be rejected');
    assert.equal(typeof v.reason, 'string', label + ' must carry a reason');
  }
  // Valid edge: file present without span is legal; span with file is legal; empty span object? (must have ints)
  const fileOnly = errorDoc();
  delete fileOnly.diagnostics[0].span;
  assert.deepEqual(nc.validateDiagnosticDocument(fileOnly, 4), { ok: true });
  // code with parentheses payload is allowed
  const parenCode = errorDoc();
  parenCode.diagnostics[0].code = 'UnsupportedSemanticFeature(X)';
  assert.deepEqual(nc.validateDiagnosticDocument(parenCode, 4), { ok: true });
});

test('runNativeCheck: success (exit 0) — spawn options, argv, parsed document, inherited env', async () => {
  const fake = createFakeCli(() => ({ stdout: JSON.stringify(cleanDoc()), exitCode: 0, stderr: 'noise on stderr' }));
  const env = Object.assign({}, process.env, { JADEER_TEST_SENTINEL: 'keep-me' });
  const entry = path.resolve('C:/proj/app/main.jde');
  const semaRoot = path.resolve('C:/proj');
  const cwd = path.resolve('C:/proj');
  const result = await nc.runNativeCheck({
    cliPath: 'C:/tools/jadeer.exe', entry, semaRoot, cwd, timeoutMs: 2000, spawnImpl: fake.spawnImpl, env
  });
  assert.equal(result.kind, 'ok');
  assert.equal(result.exitCode, 0);
  assert.deepEqual(result.document, cleanDoc());
  assert.equal(result.stderrTail, 'noise on stderr');
  assert.ok(Array.isArray(result.argv));
  assert.equal(fake.calls.length, 1);
  const call = fake.calls[0];
  assert.equal(call.command, 'C:/tools/jadeer.exe');
  assert.deepEqual(call.args, ['check', entry, '--sema-root', semaRoot, '--json']);
  assert.equal(call.options.shell, false);
  assert.equal(call.options.windowsHide, true);
  assert.deepEqual(call.options.stdio, ['ignore', 'pipe', 'pipe']);
  assert.equal(call.options.cwd, cwd);
  assert.equal(call.options.env, env);
  assert.equal(call.options.env.JADEER_TEST_SENTINEL, 'keep-me');
  // The fake child was closed gracefully; no kill was requested.
  assert.equal(call.child.killed, false);
});

test('runNativeCheck: single-file argv omits --sema-root; cwd defaults to entry dir; absolute paths', async () => {
  const fake = createFakeCli(() => ({ stdout: JSON.stringify(errorDoc()), exitCode: 4 }));
  const entry = path.resolve('C:/single/file.jde');
  const result = await nc.runNativeCheck({ cliPath: 'jadeer', entry, timeoutMs: 2000, spawnImpl: fake.spawnImpl });
  assert.equal(result.kind, 'ok');
  assert.equal(result.exitCode, 4);
  assert.equal(result.document.ok, false);
  assert.equal(fake.calls.length, 1);
  assert.deepEqual(fake.calls[0].args, ['check', entry, '--json']);
  assert.equal(fake.calls[0].options.cwd, path.dirname(entry));
  assert.equal(fake.calls[0].options.env, process.env);
});

test('runNativeCheck: exit 2 → usage-error, exit 3 → env-error, other exits/signals → spawn-error', async () => {
  const cases = [
    [{ exitCode: 2 }, 'usage-error', 2],
    [{ exitCode: 3 }, 'env-error', 3],
    [{ exitCode: 1 }, 'spawn-error', 1],
    [{ exitCode: 127 }, 'spawn-error', 127],
    [{ exitCode: null, signal: 'SIGKILL' }, 'spawn-error', null]
  ];
  for (const [spec, kind, exitCode] of cases) {
    const fake = createFakeCli(() => spec);
    const result = await nc.runNativeCheck(baseOptions(fake.spawnImpl));
    assert.equal(result.kind, kind, JSON.stringify(spec));
    assert.equal(result.exitCode, exitCode);
  }
});

test('runNativeCheck: invalid output variants → invalid-output (never a thrown error)', async () => {
  const good = JSON.stringify(cleanDoc());
  const variants = [
    ['empty stdout', ''],
    ['not json', '{not json'],
    ['trailing garbage', good + ' garbage'],
    ['array', '[]'],
    ['number', '42'],
    ['BOM prefix', '\uFEFF' + good],
    ['schemaVersion 2', JSON.stringify(cleanDoc({ schemaVersion: 2 }))],
    ['exit 4 with ok=true', good, 4],
    ['exit 0 with ok=false', JSON.stringify(errorDoc()), 0],
    ['summary mismatch', JSON.stringify(cleanDoc({ summary: { errors: 0, warnings: 0, notes: 0, total: 3 } })), 0],
    ['exit 4 with errors 0', JSON.stringify(errorDoc({ ok: false, summary: { errors: 0, warnings: 0, notes: 0, total: 0 }, diagnostics: [] })), 4],
    ['exit 4 invalid json', '{', 4]
  ];
  for (const [label, stdout, exitCode] of variants) {
    const fake = createFakeCli(() => ({ stdout, exitCode: exitCode === undefined ? 0 : exitCode }));
    const result = await nc.runNativeCheck(baseOptions(fake.spawnImpl));
    assert.equal(result.kind, 'invalid-output', label);
    assert.equal(typeof result.reason, 'string', label + ' must carry a reason');
  }
  // A BOM-prefixed document must not be silently accepted via trimming.
  const bomFake = createFakeCli(() => ({ stdout: '\uFEFF' + good, exitCode: 0 }));
  const bom = await nc.runNativeCheck(baseOptions(bomFake.spawnImpl));
  assert.equal(bom.kind, 'invalid-output');
});

test('runNativeCheck: stderr is only a bounded tail and never parsed as diagnostics', async () => {
  const bigStderr = 'x'.repeat(300) + 'TAIL-END';
  const fake = createFakeCli(() => ({ stdout: JSON.stringify(cleanDoc()), exitCode: 0, stderr: bigStderr }));
  const result = await nc.runNativeCheck(baseOptions(fake.spawnImpl, { maxStderrBytes: 20 }));
  assert.equal(result.kind, 'ok');
  assert.equal(Buffer.byteLength(result.stderrTail, 'utf8'), 20);
  assert.ok(result.stderrTail.endsWith('TAIL-END'));
  assert.equal(result.document.diagnostics.length, 0);
  // Human stderr diagnostics with a clean stdout document do NOT produce LSP diagnostics.
  const fake2 = createFakeCli(() => ({ stdout: JSON.stringify(cleanDoc()), exitCode: 0, stderr: 'sema|UndefinedName: fake human block\n1 error' }));
  const r2 = await nc.runNativeCheck(baseOptions(fake2.spawnImpl));
  assert.equal(r2.kind, 'ok');
  assert.equal(r2.document.diagnostics.length, 0);
});

test('runNativeCheck: stdout over the byte limit is killed and classified invalid-output', async () => {
  const fake = createFakeCli(() => ({ stdout: 'x'.repeat(64), exitCode: 0 }));
  const result = await nc.runNativeCheck(baseOptions(fake.spawnImpl, { maxStdoutBytes: 16 }));
  assert.equal(result.kind, 'invalid-output');
  assert.equal(result.exitCode, null);
  const child = fake.calls[0].child;
  assert.equal(child.killed, true);
  assert.ok(child.killSignals.includes('SIGKILL'));
  // Late events after the forced settle must not change the result.
  const snapshot = JSON.stringify(result);
  await delay(30);
  assert.equal(JSON.stringify(result), snapshot);
});

test('runNativeCheck timeout: kill at timeout, grace force-settle; late output is dropped', async () => {
  // Child ignores SIGTERM → forced settle after killGraceMs and SIGKILL escalation.
  const fakeIgnore = createFakeCli(() => ({ hang: true, killBehavior: 'ignore' }));
  const started = Date.now();
  const r1 = await nc.runNativeCheck(baseOptions(fakeIgnore.spawnImpl, { timeoutMs: 30, killGraceMs: 40 }));
  const elapsed = Date.now() - started;
  assert.equal(r1.kind, 'timeout');
  assert.equal(r1.exitCode, null);
  assert.ok(elapsed >= 50 && elapsed < 1500, 'timeout + grace elapsed≈70ms, got ' + elapsed);
  const child1 = fakeIgnore.calls[0].child;
  assert.equal(child1.killed, true);
  assert.deepEqual(child1.killSignals, ['SIGTERM', 'SIGKILL']);

  // Child exits when SIGTERM arrives → settle at close, still 'timeout'.
  const fakeClose = createFakeCli(() => ({ hang: true, killBehavior: 'close' }));
  const r2 = await nc.runNativeCheck(baseOptions(fakeClose.spawnImpl, { timeoutMs: 30, killGraceMs: 5000 }));
  assert.equal(r2.kind, 'timeout');
  assert.deepEqual(fakeClose.calls[0].child.killSignals, ['SIGTERM']);

  // Output emitted after the timeout must not be parsed.
  const late = createFakeCli((call) => ({
    hang: true,
    killBehavior: 'ignore',
    onSpawn(child) {
      setTimeout(() => {
        try {
          child.stdout.emit('data', Buffer.from(JSON.stringify(errorDoc())));
          child._emitClose(4, null);
        } catch (_) { /* ignore */ }
      }, 120);
    }
  }));
  const r3 = await nc.runNativeCheck(baseOptions(late.spawnImpl, { timeoutMs: 20, killGraceMs: 30 }));
  assert.equal(r3.kind, 'timeout');
  await delay(140);
  assert.equal(r3.kind, 'timeout', 'late close/output after timeout must be ignored');
});

test('runNativeCheck cancel: aborts kill the child and resolve cancelled; pre-aborted never spawns', async () => {
  // pre-aborted
  const controller0 = new AbortController();
  controller0.abort();
  const fake0 = createFakeCli(() => ({ stdout: JSON.stringify(cleanDoc()), exitCode: 0 }));
  const r0 = await nc.runNativeCheck(baseOptions(fake0.spawnImpl, { signal: controller0.signal }));
  assert.equal(r0.kind, 'cancelled');
  assert.equal(fake0.calls.length, 0);

  // abort while running (child closes on SIGTERM)
  const fake = createFakeCli(() => ({ hang: true, killBehavior: 'close' }));
  const controller = new AbortController();
  const pending = nc.runNativeCheck(baseOptions(fake.spawnImpl, { signal: controller.signal, timeoutMs: 5000 }));
  await delay(10);
  assert.equal(fake.calls.length, 1);
  controller.abort();
  const r = await pending;
  assert.equal(r.kind, 'cancelled');
  const child = fake.calls[0].child;
  assert.equal(child.killed, true);
  assert.deepEqual(child.killSignals, ['SIGTERM']);

  // abort while the child ignores SIGTERM → grace escalates to SIGKILL, still cancelled
  const fakeI = createFakeCli(() => ({ hang: true, killBehavior: 'ignore' }));
  const controllerI = new AbortController();
  const pendingI = nc.runNativeCheck(baseOptions(fakeI.spawnImpl, { signal: controllerI.signal, timeoutMs: 5000, killGraceMs: 30 }));
  await delay(10);
  controllerI.abort();
  const rI = await pendingI;
  assert.equal(rI.kind, 'cancelled');
  assert.deepEqual(fakeI.calls[0].child.killSignals, ['SIGTERM', 'SIGKILL']);
});

test('runNativeCheck: spawn errors → tool-missing / spawn-error; EACCES on a directory → spawn-error', async () => {
  const enoent = createFakeCli(() => ({ error: { code: 'ENOENT', message: 'not found' } }));
  const r1 = await nc.runNativeCheck(baseOptions(enoent.spawnImpl, { cliPath: 'missing-tool.exe' }));
  assert.equal(r1.kind, 'tool-missing');
  assert.equal(r1.error.code, 'ENOENT');

  const eacces = createFakeCli(() => ({ error: { code: 'EACCES', message: 'denied' } }));
  const r2 = await nc.runNativeCheck(baseOptions(eacces.spawnImpl, { cliPath: 'denied-tool.exe' }));
  assert.equal(r2.kind, 'tool-missing');

  const dir = makeTempDir();
  try {
    const eaccesDir = createFakeCli(() => ({ error: { code: 'EACCES', message: 'denied' } }));
    const r3 = await nc.runNativeCheck(baseOptions(eaccesDir.spawnImpl, { cliPath: dir }));
    assert.equal(r3.kind, 'spawn-error', 'EACCES for a directory is a spawn error');
  } finally {
    removeDir(dir);
  }

  const einval = createFakeCli(() => ({ error: { code: 'EINVAL', message: 'bad' } }));
  const r4 = await nc.runNativeCheck(baseOptions(einval.spawnImpl, { cliPath: 'whatever.exe' }));
  assert.equal(r4.kind, 'spawn-error');

  // A synchronous throw from spawnImpl is contained as spawn-error.
  const r5 = await nc.runNativeCheck(baseOptions(() => { const e = new Error('boom'); e.code = 'EINVAL'; throw e; }));
  assert.equal(r5.kind, 'spawn-error');
});

test('runNativeCheck: Windows ENOENT on an extensionless cliPath retries with .exe once', async (t) => {
  if (process.platform !== 'win32') {
    t.skip('Windows-only .exe retry rule');
    return;
  }
  let n = 0;
  const fake = createFakeCli(() => {
    n += 1;
    if (n === 1) return { error: { code: 'ENOENT', message: 'not found' }, emitCloseAfterError: true };
    return { stdout: JSON.stringify(cleanDoc()), exitCode: 0 };
  });
  const r = await nc.runNativeCheck(baseOptions(fake.spawnImpl, { cliPath: 'jadeer-bare' }));
  assert.equal(r.kind, 'ok');
  assert.equal(fake.calls.length, 2);
  assert.equal(fake.calls[0].command, 'jadeer-bare');
  assert.equal(fake.calls[1].command, 'jadeer-bare.exe');
  assert.deepEqual(fake.calls[1].args, fake.calls[0].args);

  // With an extension present there is no retry.
  const noRetry = createFakeCli(() => ({ error: { code: 'ENOENT', message: 'not found' } }));
  const r2 = await nc.runNativeCheck(baseOptions(noRetry.spawnImpl, { cliPath: 'jadeer-bare.exe' }));
  assert.equal(r2.kind, 'tool-missing');
  assert.equal(noRetry.calls.length, 1);

  // ENOENT retry only once: the second ENOENT is terminal.
  const twice = createFakeCli(() => ({ error: { code: 'ENOENT', message: 'not found' } }));
  const r3 = await nc.runNativeCheck(baseOptions(twice.spawnImpl, { cliPath: 'absent-bare' }));
  assert.equal(r3.kind, 'tool-missing');
  assert.equal(twice.calls.length, 2);
});
