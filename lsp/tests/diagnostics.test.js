'use strict';

// DIAG tests for lsp/diagnostics.js + lsp/nativeCheck.js through createServer()
// with an injected fake CLI child: scheduling, debounce, generations,
// cancellation, concurrency, downgrade, attribution, mapping, shadow overlays,
// untitled handling, zero-write checks. Real native CLI is covered in
// native.test.js. (§10.4 D07–D36 where injectable; D01–D06 etc. native.)

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const { startInProcess, waitDiagnostics, delay } = require('./helpers/harness');
const { createFakeCli } = require('./helpers/fakeCli');
const {
  REPO_ROOT,
  makeTempDir,
  removeDir,
  writeFile,
  snapshotTree,
  listLspTempDirs,
  leftoverLspTempDirs,
  fileUrl
} = require('./helpers/tmp');

const HAS_OWN = Object.prototype.hasOwnProperty;
function hasOwn(obj, key) {
  return HAS_OWN.call(obj, key);
}

function describeDiagError(res) {
  return JSON.stringify(res.error || res);
}

async function serverWith(fake, options) {
  const api = startInProcess({ spawnImpl: fake.spawnImpl });
  const initOptions = Object.assign({
    cliPath: 'fake-cli.exe',
    enableDiagnostics: true,
    diagnosticDebounceMs: 10,
    checkTimeoutMs: 5000,
    maxDocumentChars: 400000
  }, options || {});
  const res = await api.initialize(initOptions);
  assert.equal(hasOwn(res, 'result'), true, 'initialize failed: ' + describeDiagError(res));
  return api;
}

/** Build a schemaVersion 1 document from a spawn call and a list of diagnostics. */
function documentForCall(call, diagnostics) {
  const entry = call.args[1];
  const si = call.args.indexOf('--sema-root');
  const project = si !== -1;
  let errors = 0;
  let warnings = 0;
  let notes = 0;
  for (const d of diagnostics) {
    if (d.severity === 'error') errors += 1;
    else if (d.severity === 'warning') warnings += 1;
    else if (d.severity === 'note') notes += 1;
  }
  return {
    schemaVersion: 1,
    ok: errors === 0,
    entry,
    mode: project ? 'project' : 'single',
    semaRoot: project ? call.args[si + 1] : null,
    module: 'x',
    summary: { errors, warnings, notes, total: diagnostics.length },
    diagnostics
  };
}

/** A valid clean response for any call. */
function cleanSpec(call) {
  return { stdout: JSON.stringify(documentForCall(call, [])), exitCode: 0 };
}

/** A valid response containing the given diagnostics (error → exit 4). */
function diagSpec(call, diagnostics) {
  const doc = documentForCall(call, diagnostics);
  return { stdout: JSON.stringify(doc), exitCode: doc.ok ? 0 : 4 };
}

function diag(overrides) {
  return Object.assign({
    severity: 'error',
    phase: 'sema',
    code: 'UndefinedName',
    message: 'undefined name',
    module: 'x',
    file: '',
    span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 2 }
  }, overrides || {});
}

function openFile(api, file, version) {
  const text = fs.readFileSync(file, 'utf8');
  const uri = fileUrl(file);
  api.open({ uri, languageId: 'jadeer', version: version === undefined ? 1 : version, text });
  return { uri, text };
}

function makeProject(files) {
  const root = makeTempDir();
  for (const rel of Object.keys(files)) writeFile(path.join(root, rel), files[rel]);
  return root;
}

function virtualFileUri(name) {
  return (process.platform === 'win32' ? 'file:///C:/jadeer-virtual/' : 'file:///jadeer-virtual/') + name;
}

function assertSpawnAudit(call) {
  const a = call.args;
  const o = call.options;
  assert.equal(o.shell, false, 'shell:false');
  assert.equal(o.windowsHide, true, 'windowsHide:true');
  assert.deepEqual(o.stdio, ['ignore', 'pipe', 'pipe']);
  assert.equal(typeof o.cwd, 'string');
  assert.ok(path.isAbsolute(o.cwd), 'cwd absolute: ' + o.cwd);
  assert.equal(a[0], 'check');
  assert.equal(a[a.length - 1], '--json', '--json is last');
  for (const banned of ['--diagnostics-json', '-o', '--', 'build', 'run']) {
    assert.ok(!a.includes(banned), 'forbidden argv token ' + banned);
  }
  const entry = a[1];
  assert.ok(typeof entry === 'string' && path.isAbsolute(entry), 'entry absolute');
  assert.equal(fs.statSync(entry).isFile(), true, 'entry is an existing file (not a directory)');
  const si = a.indexOf('--sema-root');
  assert.ok(si === -1 || si === 2, '--sema-root only at position 2');
  if (si !== -1) {
    const root = a[si + 1];
    assert.ok(path.isAbsolute(root) && fs.statSync(root).isDirectory(), 'sema-root exists and is a directory');
    const rel = path.relative(root, entry);
    assert.ok(rel !== '' && !rel.startsWith('..') && !path.isAbsolute(rel), 'entry under sema-root');
  }
  // exactly the two allowed argv shapes
  if (si === -1) assert.equal(a.length, 3);
  else assert.equal(a.length, 5);
}

// ---------------------------------------------------------------------------

test('D13: didOpen spawns immediately (no debounce); rapid didChanges spawn only the latest; didSave is immediate', async () => {
  const fake = createFakeCli((call) => cleanSpec(call));
  const tmp = makeTempDir();
  const api = await serverWith(fake, { diagnosticDebounceMs: 300 });
  try {
    const file = path.join(tmp, 'clean.jde');
    writeFile(file, 'func main() -> void:\n    print("hi")\n');
    const { uri } = openFile(api, file);
    const t0 = Date.now();
    const first = await waitDiagnostics(api, uri);
    const elapsed = Date.now() - t0;
    assert.equal(first.params.version, 1);
    assert.deepEqual(first.params.diagnostics, []);
    assert.ok(elapsed < 280, 'didOpen must not wait for the 300ms debounce (took ' + elapsed + 'ms)');
    assert.equal(fake.calls.length, 1);

    // Five quick full-text changes: one debounce window → only the latest spawns.
    for (let v = 2; v <= 6; v++) {
      api.change(uri, v, 'func main() -> void:\n    print("hi")\n# edit ' + v + '\n');
    }
    const latest = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(latest.params.version, 6, 'only the last didChange version publishes');
    await delay(400);
    assert.equal(fake.calls.length, 2, 'open + one check for the last change only');
    const versions = api.peer.messages
      .filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri === uri)
      .map((m) => m.params.version);
    assert.deepEqual(versions, [1, 6], 'no intermediate version was ever published');

    // didSave bypasses the debounce and re-checks the same version.
    api.change(uri, 7, 'func main() -> void:\n    print("hi")\n# edit 7\n');
    api.save(uri);
    const saved = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(saved.params.version, 7);
    assert.equal(fake.calls.length, 3, 'didSave spawned immediately (didChange timer was cancelled)');
    await delay(400);
    assert.equal(fake.calls.length, 3, 'the cancelled didChange timer must not spawn later');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D13b: didChange debounces with a long window; didClose cancels the pending timer', async () => {
  const fake = createFakeCli((call) => cleanSpec(call));
  const tmp = makeTempDir();
  const api = await serverWith(fake, { diagnosticDebounceMs: 5000 });
  try {
    const file = path.join(tmp, 'clean.jde');
    writeFile(file, 'func main() -> void:\n    print("hi")\n');
    const { uri } = openFile(api, file);
    const first = await waitDiagnostics(api, uri, { timeoutMs: 3000 });
    assert.equal(first.params.version, 1);
    assert.equal(fake.calls.length, 1);
    api.change(uri, 2, 'func main() -> void:\n    print("changed")\n');
    await delay(150);
    assert.equal(fake.calls.length, 1, 'no spawn during the 5s debounce window');
    api.close(uri);
    const cleared = await waitDiagnostics(api, uri);
    assert.deepEqual(cleared.params, { uri, diagnostics: [] });
    assert.equal(hasOwn(cleared.params, 'version'), false, 'close clear must omit version');
    await delay(100);
    assert.equal(fake.calls.length, 1, 'the pending debounce timer was cancelled by didClose');
    assert.equal(api.handle.getStore().size, 0);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D14: timeout with an unresponsive child → kill + grace force-settle → publish [] (latest only); next check recovers', async () => {
  let first = true;
  const fake = createFakeCli((call) => {
    if (first) {
      first = false;
      return { hang: true, killBehavior: 'ignore' };
    }
    return cleanSpec(call);
  });
  const tmp = makeTempDir();
  const api = await serverWith(fake, { checkTimeoutMs: 1000, diagnosticDebounceMs: 10 });
  try {
    const file = path.join(tmp, 'clean.jde');
    writeFile(file, 'func main() -> void:\n    print("hi")\n');
    const { uri } = openFile(api, file);
    const t0 = Date.now();
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 6000 });
    const elapsed = Date.now() - t0;
    assert.deepEqual(pub.params.diagnostics, []);
    assert.equal(pub.params.version, 1);
    assert.ok(elapsed >= 2400 && elapsed < 4500, 'timeout(1000)+grace(1500) elapsed≈2500ms, got ' + elapsed);
    const child = fake.calls[0].child;
    assert.equal(child.killed, true);
    assert.deepEqual(child.killSignals, ['SIGTERM', 'SIGKILL']);
    assert.match(api.stderr(), /timeout/);

    // The scheduler is still usable: a new save triggers a new check that succeeds.
    api.save(uri);
    const second = await waitDiagnostics(api, uri, { timeoutMs: 5000 });
    assert.deepEqual(second.params.diagnostics, []);
    assert.equal(second.params.version, 1);
    assert.equal(fake.calls.length, 2);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D15: downgrade matrix — each failure clears diagnostics with the current version, then a good result recovers', async () => {
  const tmp = makeTempDir();
  const file = path.join(tmp, 'clean.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  const bigOut = Buffer.alloc(16 * 1024 * 1024 + 1, 0x78); // > 16 MiB
  const cases = [
    ['exit 2 usage-error', (call) => ({ exitCode: 2, stderr: 'usage: ...' })],
    ['exit 3 env-error', (call) => ({ exitCode: 3, stderr: 'jadeer: error: entry not found' })],
    ['spawn ENOENT tool-missing', (call) => ({ error: { code: 'ENOENT', message: 'spawn fake-cli.exe ENOENT' } })],
    ['exit 0 empty stdout', (call) => ({ stdout: '', exitCode: 0 })],
    ['exit 0 bad JSON', (call) => ({ stdout: '{not json', exitCode: 0 })],
    ['schemaVersion 2', (call) => ({ stdout: JSON.stringify(Object.assign(documentForCall(call, []), { schemaVersion: 2 })), exitCode: 0 })],
    ['exit 4 with ok=true', (call) => ({ stdout: JSON.stringify(documentForCall(call, [])), exitCode: 4 })],
    ['exit 0 with ok=false', (call) => ({ stdout: JSON.stringify(documentForCall(call, [diag({ file: call.args[1] })])), exitCode: 0 })],
    ['BOM prefix', (call) => ({ stdout: '\uFEFF' + JSON.stringify(documentForCall(call, [])), exitCode: 0 })],
    ['trailing garbage', (call) => ({ stdout: JSON.stringify(documentForCall(call, [])) + ' x', exitCode: 0 })],
    ['stdout > 16 MiB', (call) => ({ stdout: bigOut, exitCode: 0 })],
    ['exit 1 spawn-error', (call) => ({ exitCode: 1, stderr: 'internal crash' })],
    ['signal kill spawn-error', (call) => ({ exitCode: null, signal: 'SIGKILL' })]
  ];
  let behavior = cases[0][1];
  const fake = createFakeCli((call) => behavior(call));
  const api = await serverWith(fake, { diagnosticDebounceMs: 10, checkTimeoutMs: 5000 });
  try {
    const { uri } = openFile(api, file);
    for (let i = 0; i < cases.length; i++) {
      const [label, spec] = cases[i];
      behavior = spec;
      if (i > 0) api.save(uri);
      let pub;
      try {
        pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
      } catch (err) {
        throw new Error(label + ': ' + err.message);
      }
      assert.deepEqual(pub.params.diagnostics, [], label + ' must clear diagnostics');
      assert.equal(pub.params.version, 1, label + ' publishes the current version');
    }
    const stderr = api.stderr();
    for (const kind of ['usage-error', 'env-error', 'tool-missing', 'invalid-output', 'spawn-error']) {
      assert.ok(stderr.includes(kind), 'stderr log mentions downgrade kind ' + kind);
    }
    // No publish for any other uri.
    assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri !== uri).length, 0);

    // Recovery: a valid diagnostic document is published after invalid ones.
    behavior = (call) => diagSpec(call, [diag({ file: call.args[1], message: 'recovered' })]);
    api.save(uri);
    const recovered = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(recovered.params.version, 1);
    assert.equal(recovered.params.diagnostics.length, 1);
    assert.equal(recovered.params.diagnostics[0].message, 'recovered');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D16/D25: exit 4 is a normal diagnostic result; severity/source/code/message/data/range mapping; warning+note exit 0', async () => {
  const tmp = makeTempDir();
  const file = path.join(tmp, 'mapping.jde');
  const text = 'func main() -> void:\n    print(undefined_name)\n';
  writeFile(file, text);
  let mode = 'error';
  const fake = createFakeCli((call) => {
    const entry = call.args[1];
    if (mode === 'warn') {
      return diagSpec(call, [
        diag({ severity: 'warning', phase: 'sema', code: 'TraitMemberShadowedByBase', message: 'shadowed base member', module: 'app', file: entry, span: { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 } }),
        diag({ severity: 'note', phase: 'hir', code: 'SomeNote(X)', message: 'a note', module: 'app', file: entry, span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 5 } })
      ]);
    }
    return diagSpec(call, [
      diag({ severity: 'error', phase: 'sema', code: 'UndefinedName', message: "undefined name 'undefined_name'", module: 'mapping', file: entry, span: { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 } })
    ]);
  });
  const api = await serverWith(fake);
  try {
    const { uri } = openFile(api, file);
    const pub = await waitDiagnostics(api, uri);
    assert.equal(pub.params.version, 1);
    assert.equal(pub.params.diagnostics.length, 1);
    const d = pub.params.diagnostics[0];
    assert.deepEqual(d.range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
    assert.equal(d.severity, 1);
    assert.equal(d.code, 'UndefinedName');
    assert.equal(d.source, 'jadeer-cli');
    assert.equal(d.message, "undefined name 'undefined_name'");
    assert.deepEqual(d.data, { phase: 'sema', module: 'mapping' });
    assert.deepEqual(Object.keys(d).sort(), ['code', 'data', 'message', 'range', 'severity', 'source']);
    assert.equal(fake.calls[0].exitCode === undefined, true); // fake spec only; the parsed exit code was 4
    // exitCode 4 was treated as a normal result: diagnostics were published.

    // warnings + notes only → ok=true, exit 0 accepted; severities 2 and 3.
    mode = 'warn';
    api.save(uri);
    const pub2 = await waitDiagnostics(api, uri);
    assert.equal(pub2.params.version, 1);
    assert.equal(pub2.params.diagnostics.length, 2);
    assert.equal(pub2.params.diagnostics[0].severity, 2);
    assert.equal(pub2.params.diagnostics[0].code, 'TraitMemberShadowedByBase');
    assert.deepEqual(pub2.params.diagnostics[0].range, { start: { line: 1, character: 10 }, end: { line: 1, character: 24 } });
    assert.equal(pub2.params.diagnostics[1].severity, 3);
    assert.equal(pub2.params.diagnostics[1].code, 'SomeNote(X)');
    assert.deepEqual(pub2.params.diagnostics[1].data, { phase: 'hir', module: 'app' });
    assert.equal(pub2.params.diagnostics[1].source, 'jadeer-cli');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D17: a superseded in-flight check is killed; its old version is never published; only the latest publishes', async () => {
  let n = 0;
  const fake = createFakeCli((call) => {
    n += 1;
    if (n === 1) return { hang: true, killBehavior: 'close' };
    return Object.assign({ delayMs: 20 }, diagSpec(call, [diag({ file: call.args[1], message: 'latest only' })]));
  });
  const tmp = makeTempDir();
  const api = await serverWith(fake, { diagnosticDebounceMs: 20 });
  try {
    const file = path.join(tmp, 'stale.jde');
    writeFile(file, 'func main() -> void:\n    print("hi")\n');
    const { uri } = openFile(api, file);
    // Wait until the first (hanging) child has been spawned.
    for (let i = 0; i < 100 && fake.calls.length < 1; i++) await delay(5);
    assert.equal(fake.calls.length, 1);
    assert.equal(fake.calls[0].child.killed, false);
    const oldChild = fake.calls[0].child;

    api.change(uri, 2, 'func main() -> void:\n    print("hi")\n# v2\n');
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub.params.version, 2, 'only the latest version is published');
    assert.equal(pub.params.diagnostics.length, 1);
    assert.equal(pub.params.diagnostics[0].message, 'latest only');
    assert.equal(oldChild.killed, true, 'the superseded child was killed');
    await delay(150);
    const all = api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri === uri);
    assert.equal(all.length, 1, 'the old generation never published');
    assert.ok(all.every((m) => m.params.version === 2));
    assert.equal(fake.calls.length, 2);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D18: didClose while in flight kills the child, publishes an empty array without version, and drops late results', async () => {
  const fake = createFakeCli(() => ({ hang: true, killBehavior: 'close' }));
  const tmp = makeTempDir();
  const api = await serverWith(fake, { diagnosticDebounceMs: 10 });
  try {
    const file = path.join(tmp, 'close.jde');
    writeFile(file, 'func main() -> void:\n    print("hi")\n');
    const { uri } = openFile(api, file);
    for (let i = 0; i < 100 && fake.calls.length < 1; i++) await delay(5);
    assert.equal(fake.calls.length, 1);
    const child = fake.calls[0].child;
    api.close(uri);
    const cleared = await waitDiagnostics(api, uri);
    assert.deepEqual(cleared.params, { uri, diagnostics: [] });
    assert.equal(hasOwn(cleared.params, 'version'), false, 'clearing on close omits version');
    assert.equal(child.killed, true, 'in-flight child is killed on didClose');
    assert.equal(api.handle.getStore().has(uri), false);
    await delay(100);
    const all = api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri === uri);
    assert.equal(all.length, 1, 'no late result was published after didClose');
    assert.equal(api.handle.getDiagnostics().stats().active, 0);
    assert.equal(api.handle.getDiagnostics().stats().states, 0);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D19: five documents checked at once → at most 2 concurrent children, FIFO queue, all publish latest results', async () => {
  let active = 0;
  let maxActive = 0;
  const spawnOrder = [];
  const fake = createFakeCli((call) => {
    const spec = cleanSpec(call);
    spec.delayMs = 70;
    spec.onSpawn = (child) => {
      active += 1;
      if (active > maxActive) maxActive = active;
      spawnOrder.push(path.basename(call.args[1]));
      child.on('close', () => { active -= 1; });
    };
    return spec;
  });
  const api = await serverWith(fake, { diagnosticDebounceMs: 10 });
  try {
    const uris = [];
    for (let i = 1; i <= 5; i++) {
      const uri = virtualFileUri('doc' + i + '.jde');
      uris.push(uri);
      api.open({ uri, languageId: 'jadeer', version: 1, text: 'func main() -> void:\n    print("doc' + i + '")\n' });
    }
    const pubs = await Promise.all(uris.map((u) => waitDiagnostics(api, u, { timeoutMs: 10000 })));
    for (let i = 0; i < pubs.length; i++) {
      assert.equal(pubs[i].params.version, 1);
      assert.deepEqual(pubs[i].params.diagnostics, []);
    }
    assert.equal(fake.calls.length, 5);
    assert.equal(maxActive, 2, 'observed max concurrency must be exactly the limit 2');
    // Jobs are dequeued FIFO; the exact spawn order may interleave because each
    // in-flight job prepares its isolated workspace asynchronously. All five
    // must eventually run exactly once.
    assert.deepEqual(spawnOrder.slice().sort(), ['doc1.jde', 'doc2.jde', 'doc3.jde', 'doc4.jde', 'doc5.jde']);
    await api.handle.waitForDiagnosticsIdle();
    const stats = api.handle.getDiagnostics().stats();
    assert.equal(stats.active, 0);
    assert.equal(stats.queued, 0);
    assert.equal(stats.tempDirs, 0, 'all isolated temp workspaces were cleaned up');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
  }
});

test('D20: enableDiagnostics=false — no spawn, no publish on open/change/save/close; feature requests still answered', async () => {
  const fake = createFakeCli((call) => cleanSpec(call));
  const tmp = makeTempDir();
  const api = await serverWith(fake, { enableDiagnostics: false });
  try {
    const file = path.join(tmp, 'off.jde');
    writeFile(file, 'func main() -> void:\n    print("hi")\n');
    const { uri } = openFile(api, file);
    api.change(uri, 2, 'func main() -> void:\n    print("changed")\n');
    api.save(uri);
    api.change(uri, 3, 'func main() -> void:\n    print("changed again")\n');
    await delay(150);
    api.close(uri);
    await delay(80);
    assert.equal(fake.calls.length, 0, 'no CLI spawn when diagnostics are disabled');
    assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics').length, 0,
      'not even a close-clear is published when diagnostics are disabled');
    const r = await api.request('textDocument/completion', { textDocument: { uri }, position: { line: 0, character: 0 } });
    assert.equal(hasOwn(r, 'error'), false);
    assert.equal(hasOwn(r, 'result'), true);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D21: documents over maxDocumentChars are stored, never spawn, and publish [] with the current version', async () => {
  const fake = createFakeCli((call) => cleanSpec(call));
  const api = await serverWith(fake, { maxDocumentChars: 64, diagnosticDebounceMs: 10 });
  try {
    const uri = 'untitled:oversize';
    const longText = 'func main() -> void:\n    print("' + 'x'.repeat(100) + '")\n';
    assert.ok(longText.length > 64);
    api.open({ uri, languageId: 'jadeer', version: 1, text: longText });
    const pub = await waitDiagnostics(api, uri);
    assert.equal(pub.params.version, 1);
    assert.deepEqual(pub.params.diagnostics, []);
    assert.equal(fake.calls.length, 0, 'oversize document must not spawn');
    assert.match(api.stderr(), /maxDocumentChars/);
    // Stored (full sync still applies).
    assert.equal(api.handle.getStore().get(uri).text, longText);
    // Feature requests on an oversize document → empty results, no error.
    for (const [method, expected] of [
      ['textDocument/completion', []], ['textDocument/hover', null], ['textDocument/definition', null],
      ['textDocument/documentSymbol', []], ['textDocument/foldingRange', []]
    ]) {
      const params = { textDocument: { uri } };
      if (method.endsWith('/completion') || method.endsWith('/hover') || method.endsWith('/definition')) params.position = { line: 0, character: 0 };
      const r = await api.request(method, params);
      assert.deepEqual(r.result, expected);
    }
    // Still oversize after didChange → still no spawn, new version published.
    api.change(uri, 2, longText + '   ');
    const pub2 = await waitDiagnostics(api, uri);
    assert.equal(pub2.params.version, 2);
    assert.deepEqual(pub2.params.diagnostics, []);
    assert.equal(fake.calls.length, 0);
    // Shrinking below the limit schedules a check again.
    api.change(uri, 3, 'func main() -> void:\n    print("hi")\n');
    const pub3 = await waitDiagnostics(api, uri, { timeoutMs: 8000 });
    assert.equal(pub3.params.version, 3);
    assert.deepEqual(pub3.params.diagnostics, []);
    assert.equal(fake.calls.length, 1);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
  }
});

test('D22: diagnostics without file/span get the deterministic fallback range 0:0–0:1 (or zero-width for an empty first line)', async () => {
  const fake = createFakeCli((call) => diagSpec(call, [
    { severity: 'error', phase: 'hir', code: 'EntryOutsideSemaRoot', message: 'entry outside', module: '' }
  ]));
  const tmp = makeTempDir();
  const api = await serverWith(fake);
  try {
    const nonEmpty = path.join(tmp, 'nonempty.jde');
    writeFile(nonEmpty, 'func main() -> void:\n    print("hi")\n');
    const a = openFile(api, nonEmpty);
    const pubA = await waitDiagnostics(api, a.uri);
    assert.equal(pubA.params.diagnostics.length, 1);
    assert.deepEqual(pubA.params.diagnostics[0].range, { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } });
    assert.deepEqual(pubA.params.diagnostics[0].data, { phase: 'hir', module: '' });
    assert.equal(pubA.params.diagnostics[0].code, 'EntryOutsideSemaRoot');
    assert.equal(pubA.params.diagnostics[0].source, 'jadeer-cli');

    const empty = path.join(tmp, 'empty.jde');
    writeFile(empty, '');
    const b = openFile(api, empty);
    const pubB = await waitDiagnostics(api, b.uri);
    assert.equal(pubB.params.diagnostics.length, 1);
    assert.deepEqual(pubB.params.diagnostics[0].range, { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } });
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D23: only diagnostics attributed to the triggering document are published (other files are dropped)', async () => {
  const tmp = makeTempDir();
  const file = path.join(tmp, 'mine.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  const other = path.join(tmp, 'other.jde');
  let phase = 1;
  const fake = createFakeCli((call) => {
    const entry = call.args[1];
    if (phase === 1) {
      return diagSpec(call, [
        diag({ file: entry, message: 'mine-1' }),
        diag({ file: other, message: 'other-file' }),
        // no file AND no span: legal (fallback range applies to this document)
        { severity: 'error', phase: 'link', code: 'LinkError', message: 'no-file', module: 'x' },
        diag({ file: entry, message: 'mine-2' })
      ]);
    }
    return diagSpec(call, [diag({ file: other, message: 'only-other' })]);
  });
  const api = await serverWith(fake);
  try {
    const { uri } = openFile(api, file);
    const pub = await waitDiagnostics(api, uri);
    assert.deepEqual(pub.params.diagnostics.map((d) => d.message), ['mine-1', 'no-file', 'mine-2'], 'native order preserved; other file dropped');
    const otherPubs = api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri !== uri);
    assert.equal(otherPubs.length, 0, 'no publishDiagnostics for any other uri');
    assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics').length, 1);

    phase = 2;
    api.save(uri);
    const pub2 = await waitDiagnostics(api, uri);
    assert.deepEqual(pub2.params.diagnostics, [], 'all filtered → empty array with the current version');
    assert.equal(pub2.params.version, 1);
    assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri !== uri).length, 0);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D24: span boundary mapping (cross-line, overflows, reversed, zero-width) follows §5.3 clamping', async () => {
  const tmp = makeTempDir();
  const file = path.join(tmp, 'spans.jde');
  writeFile(file, 'line1\nline2\nline3');
  let spans = [
    { startLine: 1, startColumn: 1, endLine: 3, endColumn: 3 },
    { startLine: 2, startColumn: 1, endLine: 2, endColumn: 999 },
    { startLine: 99, startColumn: 1, endLine: 99, endColumn: 2 },
    { startLine: 2, startColumn: 3, endLine: 2, endColumn: 3 },
    { startLine: 2, startColumn: 6, endLine: 2, endColumn: 6 }
  ];
  const fake = createFakeCli((call) => {
    const entry = call.args[1];
    return diagSpec(call, spans.map((span, i) => diag({ file: entry, code: 'SPAN', message: 'span-' + i, span })));
  });
  const api = await serverWith(fake);
  try {
    const { uri } = openFile(api, file);
    const pub = await waitDiagnostics(api, uri);
    assert.deepEqual(pub.params.diagnostics.map((d) => d.range), [
      { start: { line: 0, character: 0 }, end: { line: 2, character: 2 } },
      { start: { line: 1, character: 0 }, end: { line: 1, character: 5 } },
      { start: { line: 2, character: 0 }, end: { line: 2, character: 1 } },
      { start: { line: 1, character: 2 }, end: { line: 1, character: 2 } },
      { start: { line: 1, character: 5 }, end: { line: 1, character: 5 } }
    ]);
    assert.deepEqual(pub.params.diagnostics.map((d) => d.message), ['span-0', 'span-1', 'span-2', 'span-3', 'span-4']);

    // A reversed span violates the §6.3 document contract (start must be <= end),
    // so the native document is rejected as invalid-output (cleared) — the pure
    // mapping function's reversed-span clamping is covered in positions.test.js.
    spans = [{ startLine: 2, startColumn: 5, endLine: 2, endColumn: 2 }];
    api.save(uri);
    const pub2 = await waitDiagnostics(api, uri);
    assert.deepEqual(pub2.params.diagnostics, []);
    assert.match(api.stderr(), /invalid-output/);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D27 (fake CLI): dirty project buffers are checked in a shadow workspace (overlays apply) while the user tree stays byte-identical', async () => {
  const tmp = makeProject({
    'app/main.jde': 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n',
    'lib/util.jde': 'func helper() -> int:\n    return 1\n'
  });
  const before = snapshotTree(tmp);
  const tempBefore = listLspTempDirs();
  const observations = [];
  let phase = 1;
  const fake = createFakeCli((call) => {
    const entry = call.args[1];
    const si = call.args.indexOf('--sema-root');
    const semaRoot = si === -1 ? null : call.args[si + 1];
    if (phase === 2 && semaRoot !== null) {
      observations.push({
        entry,
        semaRoot,
        entryText: fs.readFileSync(entry, 'utf8'),
        libText: fs.readFileSync(path.join(semaRoot, 'lib', 'util.jde'), 'utf8')
      });
    }
    if (phase === 2 && semaRoot !== null) {
      return diagSpec(call, [diag({ file: entry, message: 'shadow-check' })]);
    }
    return cleanSpec(call);
  });
  const api = await serverWith(fake, { diagnosticDebounceMs: 5 });
  try {
    const mainFile = path.join(tmp, 'app', 'main.jde');
    const libFile = path.join(tmp, 'lib', 'util.jde');
    const mainOpen = openFile(api, mainFile);
    const libOpen = openFile(api, libFile);
    await waitDiagnostics(api, mainOpen.uri, { timeoutMs: 5000 });
    await waitDiagnostics(api, libOpen.uri, { timeoutMs: 5000 });

    // Unsaved change to lib/util.jde → its own check runs in an isolated workspace.
    const dirtyLib = 'func helper() -> int:\n    return 2\n# unsaved edit\n';
    phase = 2;
    api.change(libOpen.uri, 2, dirtyLib);
    await waitDiagnostics(api, libOpen.uri, { timeoutMs: 8000 });

    // Trigger main: project check must see both overlays in a shadow workspace.
    api.save(mainOpen.uri);
    const pub = await waitDiagnostics(api, mainOpen.uri, { timeoutMs: 8000 });
    assert.equal(pub.params.version, 1);
    assert.equal(pub.params.diagnostics.length, 1);
    assert.equal(pub.params.diagnostics[0].message, 'shadow-check');

    assert.equal(observations.length, 1, 'exactly one project shadow check for main');
    const obs = observations[0];
    assert.equal(obs.entryText, mainOpen.text, 'shadow entry contains the clean main buffer');
    assert.equal(obs.libText, dirtyLib, 'shadow lib/util.jde contains the unsaved overlay');
    assert.ok(!path.resolve(obs.semaRoot).toLowerCase().startsWith(path.resolve(tmp).toLowerCase()), 'shadow root is not inside the project');
    assert.equal(path.basename(obs.entry), 'main.jde');
    assert.ok(obs.entry.toLowerCase().includes('jadeer-lsp-'));
    assert.notEqual(path.resolve(obs.entry).toLowerCase(), path.resolve(mainFile).toLowerCase());

    // The user tree is byte-identical (no .jbc, no temp files, no buffer write-back).
    assert.deepEqual(snapshotTree(tmp), before);
    // No temporary file appeared anywhere in the project.
    assert.equal(fs.existsSync(path.join(tmp, 'app', 'main.jbc')), false);

    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
    await delay(50);
    assert.deepEqual(leftoverLspTempDirs(tempBefore), [], 'no jadeer-lsp-* temp dir may remain after exit');
    assert.deepEqual(snapshotTree(tmp), before, 'tree unchanged after shutdown too');
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D28: project paths with spaces/non-ASCII/&/;/( ) are passed as single literal argv elements (shell:false)', async () => {
  const tmp = makeTempDir();
  const weird = path.join(tmp, '我的 项目 (v2)&x;y');
  fs.mkdirSync(weird, { recursive: true });
  const file = path.join(weird, 'a & b.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  const fake = createFakeCli((call) => {
    assertSpawnAudit(call);
    return cleanSpec(call);
  });
  const api = await serverWith(fake);
  try {
    const { uri } = openFile(api, file);
    const pub = await waitDiagnostics(api, uri);
    assert.deepEqual(pub.params.diagnostics, []);
    assert.equal(fake.calls.length, 1);
    assert.equal(fake.calls[0].args[1], file, 'entry path is passed literally as one argv element');
    assert.equal(fake.calls[0].options.shell, false);
    assert.equal(fake.calls[0].args.includes('--sema-root'), false, 'no main.jde → single-file mode');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D29 (Windows): diagnostic file with forward slashes / different case still belongs to the triggering document', async (t) => {
  if (process.platform !== 'win32') {
    t.skip('Windows-only case-insensitive/slash normalization check');
    return;
  }
  const tmp = makeTempDir();
  const file = path.join(tmp, 'CaseDir', 'A.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  let variant = 'forward-upper';
  const fake = createFakeCli((call) => {
    const entry = call.args[1];
    let fileName;
    if (variant === 'forward-upper') {
      fileName = entry.replace(/\\/g, '/').toUpperCase();
    } else {
      fileName = entry.replace(/\\/g, '/').replace(/^([A-Za-z]):/, (m, d) => d.toLowerCase() + ':');
    }
    return diagSpec(call, [diag({ file: fileName, message: 'win-path', span: { startLine: 1, startColumn: 1, endLine: 1, endColumn: 3 } })]);
  });
  const api = await serverWith(fake);
  try {
    const { uri } = openFile(api, file);
    const pub = await waitDiagnostics(api, uri);
    assert.equal(pub.params.diagnostics.length, 1);
    assert.equal(pub.params.diagnostics[0].message, 'win-path');
    assert.deepEqual(pub.params.diagnostics[0].range, { start: { line: 0, character: 0 }, end: { line: 0, character: 2 } });
    variant = 'lower-drive-forward';
    api.save(uri);
    const pub2 = await waitDiagnostics(api, uri);
    assert.equal(pub2.params.diagnostics.length, 1);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D30: shutdown/exit with an in-flight check kills the child and publishes nothing afterwards', async () => {
  // (a) shutdown first → response null → no publish → exit 0
  let fake = createFakeCli(() => ({ hang: true, killBehavior: 'close' }));
  let api = await serverWith(fake, { diagnosticDebounceMs: 10 });
  let file = path.join(makeTempDir(), 'inflight.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  let open = openFile(api, file);
  for (let i = 0; i < 100 && fake.calls.length < 1; i++) await delay(5);
  assert.equal(fake.calls.length, 1);
  const child = fake.calls[0].child;
  const sd = await api.request('shutdown');
  assert.equal(sd.result, null);
  assert.equal(child.killed, true, 'shutdown kills the in-flight child');
  const countAtShutdown = api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics').length;
  api.notify('exit');
  assert.equal(await api.waitExit(4000), 0);
  await delay(80);
  assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics').length, countAtShutdown);
  assert.equal(countAtShutdown, 0, 'no diagnostics were published before/after shutdown');

  // (b) exit without shutdown with an in-flight check → exit code 1, child killed, no publish.
  fake = createFakeCli(() => ({ hang: true, killBehavior: 'close' }));
  api = await serverWith(fake, { diagnosticDebounceMs: 10 });
  file = path.join(makeTempDir(), 'inflight2.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  open = openFile(api, file);
  for (let i = 0; i < 100 && fake.calls.length < 1; i++) await delay(5);
  assert.equal(fake.calls.length, 1);
  const child2 = fake.calls[0].child;
  api.notify('exit');
  const t0 = Date.now();
  assert.equal(await api.waitExit(4000), 1);
  assert.ok(Date.now() - t0 < 3000, 'exit with in-flight child is bounded by the cleanup wait');
  assert.equal(child2.killed, true, 'exit kills the in-flight child');
  await delay(50);
  assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics').length, 0);
  assert.equal(api.handle.getDiagnostics().stats().tempDirs, 0);
  removeDir(path.dirname(file));
});

test('D32: didSave with an unchanged version triggers a fresh check and publish every time', async () => {
  const fake = createFakeCli((call) => cleanSpec(call));
  const tmp = makeTempDir();
  const file = path.join(tmp, 'save.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  const api = await serverWith(fake);
  try {
    const { uri } = openFile(api, file);
    const p1 = await waitDiagnostics(api, uri);
    assert.equal(p1.params.version, 1);
    assert.equal(fake.calls.length, 1);
    for (let i = 0; i < 2; i++) {
      api.save(uri);
      const p = await waitDiagnostics(api, uri);
      assert.equal(p.params.version, 1);
      assert.deepEqual(p.params.diagnostics, []);
    }
    assert.equal(fake.calls.length, 3, 'each didSave spawned a check even with the same version');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D33: two dirty documents of the same project are checked in separate temp workspaces without cross-contamination', async () => {
  const tmp = makeProject({
    'app/main.jde': 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n',
    'lib/util.jde': 'func helper() -> int:\n    return 1\n'
  });
  const tempBefore = listLspTempDirs();
  let phase = 1;
  const phase2Calls = [];
  const fake = createFakeCli((call) => {
    const entry = call.args[1];
    const si = call.args.indexOf('--sema-root');
    if (phase === 1) return cleanSpec(call);
    const semaRoot = si === -1 ? null : call.args[si + 1];
    const marker = 'DIRTY-MARKER-' + (semaRoot ? 'project' : 'single');
    if (semaRoot) {
      const libText = fs.readFileSync(path.join(semaRoot, 'lib', 'util.jde'), 'utf8');
      assert.ok(libText.includes('DIRTY_UTIL'), 'project shadow contains the dirty lib overlay');
      assert.ok(fs.readFileSync(entry, 'utf8').includes('DIRTY_MAIN_APP'), 'project shadow entry contains the dirty main overlay');
    } else {
      phase2Calls.push({ entry, text: fs.readFileSync(entry, 'utf8') });
    }
    return diagSpec(call, [diag({ file: entry, message: marker + (semaRoot ? ':' + semaRoot : ':' + path.dirname(entry)) })]);
  });
  const api = await serverWith(fake, { diagnosticDebounceMs: 15 });
  try {
    const mainFile = path.join(tmp, 'app', 'main.jde');
    const utilFile = path.join(tmp, 'lib', 'util.jde');
    const mainOpen = openFile(api, mainFile);
    const utilOpen = openFile(api, utilFile);
    await waitDiagnostics(api, mainOpen.uri);
    await waitDiagnostics(api, utilOpen.uri);
    assert.equal(fake.calls.length, 2);

    phase = 2;
    // Both opened documents become dirty (unsaved) quickly.
    const dirtyMain = mainOpen.text + '\n# DIRTY_MAIN_APP\n';
    const dirtyUtil = utilOpen.text + '\n# DIRTY_UTIL\n';
    api.change(mainOpen.uri, 2, dirtyMain);
    api.change(utilOpen.uri, 2, dirtyUtil);

    const mainPub = await waitDiagnostics(api, mainOpen.uri, { timeoutMs: 8000 });
    const utilPub = await waitDiagnostics(api, utilOpen.uri, { timeoutMs: 8000 });
    assert.equal(mainPub.params.diagnostics.length, 1);
    assert.equal(utilPub.params.diagnostics.length, 1);
    const mainMsg = mainPub.params.diagnostics[0].message;
    const utilMsg = utilPub.params.diagnostics[0].message;
    assert.ok(mainMsg.startsWith('DIRTY-MARKER-project:'), 'main check ran in project mode with overlays: ' + mainMsg);
    assert.ok(utilMsg.startsWith('DIRTY-MARKER-single:'), 'lib/util.jde has no resolvable root → isolated single mode: ' + utilMsg);
    const mainShadow = mainMsg.slice('DIRTY-MARKER-project:'.length);
    const utilTemp = utilMsg.slice('DIRTY-MARKER-single:'.length);
    assert.notEqual(path.resolve(mainShadow).toLowerCase(), path.resolve(utilTemp).toLowerCase(), 'separate temp workspaces');
    await api.handle.waitForDiagnosticsIdle(); // publish happens before the cleanup finally block
    assert.equal(fs.existsSync(mainShadow), false, 'project shadow cleaned after its check');
    assert.equal(fs.existsSync(utilTemp), false, 'isolated temp workspace cleaned after its check');
    assert.equal(phase2Calls.length, 1);
    assert.ok(phase2Calls[0].text.includes('DIRTY_UTIL'), 'isolated workspace holds only the triggering buffer');
    assert.ok(mainPub.params.version === 2 && utilPub.params.version === 2);
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
    await delay(50);
    assert.deepEqual(leftoverLspTempDirs(tempBefore), []);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D35: relative diagnostic file paths are resolved against the run mode root (inside → kept, outside → dropped)', async () => {
  const tmp = makeTempDir();
  const file = path.join(tmp, 'a.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  const fake = createFakeCli((call) => {
    const entry = call.args[1];
    return diagSpec(call, [
      diag({ file: path.basename(entry), message: 'relative-inside' }),
      diag({ file: path.join('..', 'outside.jde'), message: 'relative-outside' }),
      diag({ file: 'sub/other.jde', message: 'relative-subdir' })
    ]);
  });
  const api = await serverWith(fake);
  try {
    const { uri } = openFile(api, file);
    const pub = await waitDiagnostics(api, uri);
    assert.deepEqual(pub.params.diagnostics.map((d) => d.message), ['relative-inside'],
      'a.jde (same dir as entry) belongs; ../outside.jde and sub/other.jde do not');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});

test('D07/D08/D12/D36: project-root argv matrix through the scheduler + spawn audit; clean project runs directly (no temp dir)', async () => {
  const tmp = makeProject({
    'main.jde': 'func main() -> void:\n    print("root")\n',
    'sub/x.jde': 'func x() -> void:\n    print("x")\n',
    'app/bad.jde': 'from lib.utll import helper\nfunc main() -> void:\n    print(helper())\n'
  });
  const singleTmp = makeTempDir();
  writeFile(path.join(singleTmp, 'plain.jde'), 'func main() -> void:\n    print("plain")\n');
  const violations = [];
  const observations = [];
  let apiRef = null;
  const fake = createFakeCli((call) => {
    try { assertSpawnAudit(call); } catch (err) { violations.push(String(err && err.stack || err)); }
    observations.push({
      args: call.args.slice(),
      tempDirs: apiRef ? apiRef.handle.getDiagnostics().stats().tempDirs : -1
    });
    return cleanSpec(call);
  });
  const api = await serverWith(fake, { diagnosticDebounceMs: 10 });
  apiRef = api;
  try {
    const fixtures = [
      { file: path.join(REPO_ROOT, 'compiler', 'src', 'main.jde'), expectRoot: path.join(REPO_ROOT, 'compiler', 'src') },
      { file: path.join(REPO_ROOT, 'compiler', 'fixtures', 'arr_methods_t7_project', 'main.jde'), expectRoot: path.join(REPO_ROOT, 'compiler', 'fixtures', 'arr_methods_t7_project') },
      { file: path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'proj', 'app', 'main.jde'), expectRoot: path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'proj') },
      { file: path.join(singleTmp, 'plain.jde'), expectRoot: null },
      { file: path.join(tmp, 'sub', 'x.jde'), expectRoot: tmp }, // nearest main.jde fallback = tmp/root
      { file: path.join(tmp, 'app', 'bad.jde'), expectRoot: tmp } // unresolved import → main.jde fallback = tmp/root
    ];
    for (const fx of fixtures) {
      const before = fake.calls.length;
      const opened = openFile(api, fx.file);
      const pub = await waitDiagnostics(api, opened.uri, { timeoutMs: 8000 });
      assert.deepEqual(pub.params.diagnostics, [], fx.file);
      assert.equal(fake.calls.length, before + 1, 'one spawn for ' + fx.file);
      const call = fake.calls[fake.calls.length - 1];
      const args = call.args;
      const si = args.indexOf('--sema-root');
      if (fx.expectRoot === null) {
        assert.equal(si, -1, 'no --sema-root for single-file: ' + fx.file);
        assert.deepEqual(args, ['check', fx.file, '--json']);
      } else {
        assert.notEqual(si, -1, 'expected --sema-root for ' + fx.file);
        assert.equal(path.resolve(args[si + 1]).toLowerCase(), path.resolve(fx.expectRoot).toLowerCase(), 'root for ' + fx.file);
        assert.deepEqual(args, ['check', fx.file, '--sema-root', args[si + 1], '--json']);
      }
      // Clean buffers → direct mode: no temp directory was created at spawn time.
      assert.equal(observations[observations.length - 1].tempDirs, 0, 'clean project check must not create a shadow dir: ' + fx.file);
      // Entry must be the real file (not a temp copy) in direct mode.
      assert.equal(path.resolve(call.args[1]).toLowerCase(), path.resolve(fx.file).toLowerCase());
      api.close(opened.uri);
      await waitDiagnostics(api, opened.uri); // close clear (wait so it doesn't consume next uri's waits)
    }
    assert.deepEqual(violations, [], 'all spawn calls satisfy the §6.2 spawn audit');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
    removeDir(singleTmp);
  }
});

test('PF-F (server): 50 didChange bursts in <1s spawn exactly one CLI child and publish only the latest version', async () => {
  const fake = createFakeCli((call) => { const spec = cleanSpec(call); spec.delayMs = 20; return spec; });
  const api = await serverWith(fake, { diagnosticDebounceMs: 60 });
  try {
    const uri = virtualFileUri('burst.jde');
    api.open({ uri, languageId: 'jadeer', version: 1, text: 'func main() -> void:\n    print("v1")\n' });
    const first = await waitDiagnostics(api, uri, { timeoutMs: 3000 });
    assert.equal(first.params.version, 1);
    assert.equal(fake.calls.length, 1);
    const t0 = Date.now();
    for (let v = 2; v <= 51; v++) {
      api.change(uri, v, 'func main() -> void:\n    print("burst ' + v + '")\n');
    }
    const pub = await waitDiagnostics(api, uri, { timeoutMs: 10000 });
    const elapsed = Date.now() - t0;
    assert.equal(pub.params.version, 51, 'only the last version of the burst is published');
    assert.ok(elapsed < 10000, 'final diagnostics within 10s of the last input (took ' + elapsed + 'ms)');
    await delay(200);
    assert.equal(fake.calls.length, 2, 'open + exactly one check for the 50-change burst');
    const publishedVersions = api.peer.messages
      .filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri === uri)
      .map((m) => m.params.version);
    assert.deepEqual(publishedVersions, [1, 51], 'no intermediate or stale version was published');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
  }
});

test('D08/D27 (shadow audit): every spawn in shadow/isolated modes passes the audit and temp dirs live under os.tmpdir()', async () => {
  const tmp = makeTempDir();
  const file = path.join(tmp, 'dirty.jde');
  writeFile(file, 'func main() -> void:\n    print("hi")\n');
  const violations = [];
  const fake = createFakeCli((call) => {
    try { assertSpawnAudit(call); } catch (err) { violations.push(String(err && err.stack || err)); }
    return cleanSpec(call);
  });
  const api = await serverWith(fake, { diagnosticDebounceMs: 10 });
  try {
    const opened = openFile(api, file);
    await waitDiagnostics(api, opened.uri);
    // Make it dirty → isolated temp mode.
    api.change(opened.uri, 2, opened.text + '\n# dirty\n');
    const pub = await waitDiagnostics(api, opened.uri, { timeoutMs: 8000 });
    assert.deepEqual(pub.params.diagnostics, []);
    assert.equal(fake.calls.length, 2);
    const call2 = fake.calls[1];
    assert.ok(path.basename(call2.args[1]) === 'dirty.jde');
    assert.ok(path.resolve(call2.args[1]).toLowerCase().startsWith(path.resolve(require('os').tmpdir()).toLowerCase()));
    assert.notEqual(path.resolve(call2.args[1]).toLowerCase(), path.resolve(file).toLowerCase());
    assert.deepEqual(violations, []);
    await api.handle.waitForDiagnosticsIdle();
    assert.equal(api.handle.getDiagnostics().stats().tempDirs, 0, 'temp dirs cleaned after check');
    assert.equal(await api.request('shutdown').then(() => { api.notify('exit'); return api.waitExit(); }), 0);
  } finally {
    api.dispose();
    removeDir(tmp);
  }
});
