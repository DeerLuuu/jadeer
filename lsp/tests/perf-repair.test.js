'use strict';

// Regression tests for the two t5 hard-threshold failures fixed in t8:
//   PF-F — per-document dying-child gate: never two native children alive for
//          the same document (old child killed but not yet reaped included).
//   PF-I — read-only shadow pre-scan: over-limit trees abort before any copy
//          (and before a temp dir is created) in well under 2 seconds.

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const shadow = require('../shadow');
const { startInProcess, waitDiagnostics, delay } = require('./helpers/harness');
const { createFakeCli } = require('./helpers/fakeCli');
const {
  makeTempDir,
  removeDir,
  writeFile,
  listLspTempDirs,
  leftoverLspTempDirs,
  fileUrl
} = require('./helpers/tmp');

const MB = 1024 * 1024;

function cleanSpec(call) {
  const entry = call.args[1];
  const si = call.args.indexOf('--sema-root');
  const doc = {
    schemaVersion: 1,
    ok: true,
    entry,
    mode: si === -1 ? 'single' : 'project',
    semaRoot: si === -1 ? null : call.args[si + 1],
    module: 'x',
    summary: { errors: 0, warnings: 0, notes: 0, total: 0 },
    diagnostics: []
  };
  return { stdout: JSON.stringify(doc), exitCode: 0 };
}

function virtualFileUri(name) {
  return (process.platform === 'win32' ? 'file:///C:/jadeer-virtual-perf/' : 'file:///jadeer-virtual-perf/') + name;
}

async function waitPublish(api, uri, predicate, timeoutMs) {
  return api.waitFor(
    (m) => m.method === 'textDocument/publishDiagnostics' && m.params && m.params.uri === uri && predicate(m.params),
    { timeoutMs: timeoutMs || 15000, label: 'publishDiagnostics for ' + uri }
  );
}

test('PF-F regression: one document with 12 rapid replacements (debounce=0) never has two children alive; versions monotonic; final publish prompt', async () => {
  const perDocActive = new Map();
  const perDocMax = new Map();
  let globalActive = 0;
  let globalMax = 0;
  const fake = createFakeCli((call) => {
    const spec = cleanSpec(call);
    spec.delayMs = 45;
    spec.killBehavior = 'close';
    spec.killCloseDelayMs = 35; // a killed child stays "dying" for 35 ms
    spec.onSpawn = (child, c) => {
      const key = path.basename(c.args[1]);
      const cur = (perDocActive.get(key) || 0) + 1;
      perDocActive.set(key, cur);
      perDocMax.set(key, Math.max(perDocMax.get(key) || 0, cur));
      globalActive += 1;
      globalMax = Math.max(globalMax, globalActive);
      child.on('close', () => {
        perDocActive.set(key, Math.max(0, (perDocActive.get(key) || 1) - 1));
        globalActive -= 1;
      });
    };
    return spec;
  });
  const api = startInProcess({ spawnImpl: fake.spawnImpl });
  try {
    const res = await api.initialize({
      cliPath: 'fake-cli.exe',
      enableDiagnostics: true,
      diagnosticDebounceMs: 0,
      checkTimeoutMs: 5000,
      maxDocumentChars: 400000
    });
    assert.equal(Object.prototype.hasOwnProperty.call(res, 'result'), true, 'initialize: ' + JSON.stringify(res.error || res));

    const uri = virtualFileUri('pff-regression.jde');
    const base = 'func main() -> void:\n    print(1)\n';
    api.open({ uri, languageId: 'jadeer', version: 1, text: base });
    const first = await waitDiagnostics(api, uri, { timeoutMs: 5000 });
    assert.equal(first.params.version, 1);
    assert.equal(fake.calls.length, 1);
    assert.equal(fake.calls[0].child.killed, false);

    const LAST = 13;
    for (let v = 2; v <= LAST; v++) {
      api.change(uri, v, base + '\n## change ' + v + '\n');
      await delay(10);
    }
    const tLast = Date.now();
    const last = await waitDiagnostics(api, uri, { timeoutMs: 5000 });
    const latency = Date.now() - tLast;
    assert.equal(last.params.version, LAST, 'final publish has the latest version');
    assert.ok(latency <= 5000, 'final diagnostics arrived ' + latency + ' ms after the last input');

    // The key assertion: the per-document gate kept max in-flight children at 1
    // (before the fix the killed-but-not-yet-closed child and its successor overlapped).
    const perDocEntry = 'pff-regression.jde';
    assert.equal(perDocMax.get(perDocEntry), 1, 'max children alive at once for this document must be 1, got ' + perDocMax.get(perDocEntry));
    assert.ok(globalMax <= 1, 'single-document burst must not exceed 1 concurrent child, got ' + globalMax);

    // Published versions are monotonic and the final one is the last input.
    const versions = api.peer.messages
      .filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri === uri && typeof m.params.version === 'number')
      .map((m) => m.params.version);
    assert.ok(versions.length >= 2);
    for (let i = 1; i < versions.length; i++) {
      assert.ok(versions[i] >= versions[i - 1], 'versions must be monotonic: ' + JSON.stringify(versions));
    }
    assert.equal(versions[versions.length - 1], LAST);
    assert.ok(versions.every((v) => v >= 1 && v <= LAST), 'no unknown version published: ' + JSON.stringify(versions));

    await api.handle.waitForDiagnosticsIdle();
    const stats = api.handle.getDiagnostics().stats();
    assert.equal(stats.active, 0);
    assert.equal(stats.queued, 0);
    assert.equal(stats.activeDocs, 0, 'no document keeps an active (dying) job after idle');
    assert.equal(stats.tempDirs, 0, 'isolated temp workspaces were cleaned');

    const sd = await api.request('shutdown');
    assert.equal(sd.result, null);
    api.notify('exit');
    assert.equal(await api.waitExit(5000), 0);
  } finally {
    api.dispose();
  }
});

test('PF-F regression: two documents interleaved still overlap across documents (global limit 2 preserved) but never within one document', async () => {
  const perDocActive = new Map();
  const perDocMax = new Map();
  let globalActive = 0;
  let globalMax = 0;
  const fake = createFakeCli((call) => {
    const spec = cleanSpec(call);
    spec.delayMs = 60;
    spec.killBehavior = 'close';
    spec.killCloseDelayMs = 20;
    spec.onSpawn = (child, c) => {
      const key = path.basename(c.args[1]);
      const cur = (perDocActive.get(key) || 0) + 1;
      perDocActive.set(key, cur);
      perDocMax.set(key, Math.max(perDocMax.get(key) || 0, cur));
      globalActive += 1;
      globalMax = Math.max(globalMax, globalActive);
      child.on('close', () => {
        perDocActive.set(key, Math.max(0, (perDocActive.get(key) || 1) - 1));
        globalActive -= 1;
      });
    };
    return spec;
  });
  const api = startInProcess({ spawnImpl: fake.spawnImpl });
  try {
    const res = await api.initialize({
      cliPath: 'fake-cli.exe', enableDiagnostics: true, diagnosticDebounceMs: 0,
      checkTimeoutMs: 5000, maxDocumentChars: 400000
    });
    assert.equal(Object.prototype.hasOwnProperty.call(res, 'result'), true);
    const text = 'func main() -> void:\n    print(1)\n';
    const uriA = virtualFileUri('two-a.jde');
    const uriB = virtualFileUri('two-b.jde');
    api.open({ uri: uriA, languageId: 'jadeer', version: 1, text });
    api.open({ uri: uriB, languageId: 'jadeer', version: 1, text });
    await Promise.all([waitDiagnostics(api, uriA, { timeoutMs: 5000 }), waitDiagnostics(api, uriB, { timeoutMs: 5000 })]);
    assert.equal(globalMax, 2, 'different documents must still use both global slots (FIFO/limit 2 not serialized)');
    assert.ok(perDocMax.get('two-a.jde') <= 1 && perDocMax.get('two-b.jde') <= 1);

    // Interleaved edits on both documents: each doc is gated independently.
    globalMax = 0;
    for (let v = 2; v <= 6; v++) {
      api.change(uriA, v, text + '\n## A' + v + '\n');
      api.change(uriB, v, text + '\n## B' + v + '\n');
      await delay(12);
    }
    const lastA = await waitPublish(api, uriA, (p) => p.version === 6, 8000);
    const lastB = await waitPublish(api, uriB, (p) => p.version === 6, 8000);
    assert.equal(lastA.params.version, 6);
    assert.equal(lastB.params.version, 6);
    assert.ok(globalMax <= 2, 'global concurrency must stay <= 2, got ' + globalMax);
    assert.equal(perDocMax.get('two-a.jde'), 1, 'doc A had overlapping children: ' + perDocMax.get('two-a.jde'));
    assert.equal(perDocMax.get('two-b.jde'), 1, 'doc B had overlapping children: ' + perDocMax.get('two-b.jde'));
    // both documents progress (no starvation by the gate)
    for (const uri of [uriA, uriB]) {
      const versions = api.peer.messages
        .filter((m) => m.method === 'textDocument/publishDiagnostics' && m.params.uri === uri && typeof m.params.version === 'number')
        .map((m) => m.params.version);
      for (let i = 1; i < versions.length; i++) assert.ok(versions[i] >= versions[i - 1], 'monotonic for ' + uri + ': ' + JSON.stringify(versions));
      assert.equal(versions[versions.length - 1], 6);
    }
    await api.handle.waitForDiagnosticsIdle();
    assert.equal(api.handle.getDiagnostics().stats().tempDirs, 0);
    const sd = await api.request('shutdown');
    assert.equal(sd.result, null);
    api.notify('exit');
    assert.equal(await api.waitExit(5000), 0);
  } finally {
    api.dispose();
  }
});

test('PF-I regression: 4001-file tree aborts in the read-only pre-scan (<2s), before any read/write/temp dir, no CLI spawn; server publishes [] with shadow-limit log', async () => {
  const tmp = makeTempDir();
  const tempBefore = listLspTempDirs();
  try {
    const mainText = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n';
    writeFile(path.join(tmp, 'app', 'main.jde'), mainText);
    writeFile(path.join(tmp, 'lib', 'util.jde'), 'func helper() -> int:\n    return 1\n');
    for (let i = 0; i < 4001; i++) writeFile(path.join(tmp, 'm', 'f' + i + '.jde'), '## f' + i + '\n');

    // ---- direct shadow.materialize: pre-scan aborts without copying anything
    const origReadFile = fs.promises.readFile;
    const origWriteFile = fs.promises.writeFile;
    let reads = 0;
    let writes = 0;
    fs.promises.readFile = async function patchedReadFile(...args) { reads += 1; return origReadFile.apply(this, args); };
    fs.promises.writeFile = async function patchedWriteFile(...args) { writes += 1; return origWriteFile.apply(this, args); };
    let elapsed;
    try {
      const t0 = Date.now();
      await assert.rejects(
        shadow.materialize({
          root: tmp,
          entryRelPath: path.join('app', 'main.jde'),
          overlayDocs: [{ relativePath: path.join('app', 'main.jde'), text: mainText + '## dirty\n' }],
          limits: { maxFiles: 4000, maxBytes: 32 * MB }
        }),
        (err) => err && err.code === 'shadow-limit' && /shadow workspace exceeds limits/.test(err.message)
      );
      elapsed = Date.now() - t0;
    } finally {
      fs.promises.readFile = origReadFile;
      fs.promises.writeFile = origWriteFile;
    }
    assert.ok(elapsed < 2000, '4001-file shadow-limit abort exceeded 2000 ms: ' + elapsed);
    assert.equal(reads, 0, 'no file was read/copied before the shadow-limit abort');
    assert.equal(writes, 0, 'nothing was written before the shadow-limit abort');
    assert.deepEqual(leftoverLspTempDirs(tempBefore), [], 'no temp dir may be created/left for a pre-scan limit abort');

    // ---- end-to-end through the server: publishes [] with version, logs shadow-limit, zero spawns, <2s
    const fake = createFakeCli((call) => cleanSpec(call));
    const api = startInProcess({ spawnImpl: fake.spawnImpl });
    try {
      const init = await api.initialize({
        cliPath: 'fake-cli.exe', enableDiagnostics: true, diagnosticDebounceMs: 0,
        checkTimeoutMs: 5000, maxDocumentChars: 400000
      });
      assert.equal(Object.prototype.hasOwnProperty.call(init, 'result'), true);
      const uri = fileUrl(path.join(tmp, 'app', 'main.jde'));
      const t1 = Date.now();
      api.open({ uri, languageId: 'jadeer', version: 1, text: mainText + '## dirty\n' });
      const pub = await waitDiagnostics(api, uri, { timeoutMs: 15000 });
      const dt = Date.now() - t1;
      assert.equal(pub.params.version, 1);
      assert.deepEqual(pub.params.diagnostics, [], 'shadow-limit clears diagnostics');
      assert.equal(fake.calls.length, 0, 'no CLI spawn after the 4001-file shadow limit was hit');
      assert.match(api.stderr(), /shadow-limit/, 'shadow-limit is logged to stderr');
      assert.ok(dt < 2000, 'server-level 4001-file shadow-limit publish took ' + dt + ' ms (> 2000)');
      await api.handle.waitForDiagnosticsIdle();
      assert.equal(api.handle.getDiagnostics().stats().tempDirs, 0);
      assert.deepEqual(leftoverLspTempDirs(tempBefore), [], 'no temp residue after shadow-limit abort');
      const sd = await api.request('shutdown');
      assert.equal(sd.result, null);
      api.notify('exit');
      assert.equal(await api.waitExit(5000), 0);
    } finally {
      api.dispose();
    }
  } finally {
    removeDir(tmp);
  }
});

test('PF-I regression: >32MiB tree aborts in the read-only pre-scan (<2s) before any read/write/temp dir; server publishes [] with shadow-limit log', async () => {
  const tmp = makeTempDir();
  const tempBefore = listLspTempDirs();
  try {
    const mainText = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n';
    writeFile(path.join(tmp, 'app', 'main.jde'), mainText);
    writeFile(path.join(tmp, 'lib', 'util.jde'), 'func helper() -> int:\n    return 1\n');
    const mb = '##' + 'y'.repeat(MB - 3) + '\n';
    for (let i = 0; i < 33; i++) writeFile(path.join(tmp, 'big', 'b' + i + '.jde'), mb);

    const origReadFile = fs.promises.readFile;
    const origWriteFile = fs.promises.writeFile;
    let reads = 0;
    let writes = 0;
    fs.promises.readFile = async function patchedReadFile(...args) { reads += 1; return origReadFile.apply(this, args); };
    fs.promises.writeFile = async function patchedWriteFile(...args) { writes += 1; return origWriteFile.apply(this, args); };
    let elapsed;
    try {
      const t0 = Date.now();
      await assert.rejects(
        shadow.materialize({
          root: tmp,
          entryRelPath: path.join('app', 'main.jde'),
          overlayDocs: [{ relativePath: path.join('app', 'main.jde'), text: mainText + '## dirty\n' }],
          limits: { maxFiles: 4000, maxBytes: 32 * MB }
        }),
        (err) => err && err.code === 'shadow-limit' && /shadow workspace exceeds limits/.test(err.message)
      );
      elapsed = Date.now() - t0;
    } finally {
      fs.promises.readFile = origReadFile;
      fs.promises.writeFile = origWriteFile;
    }
    assert.ok(elapsed < 2000, '>32MiB shadow-limit abort exceeded 2000 ms: ' + elapsed);
    assert.equal(reads, 0, 'no file was read/copied before the byte-limit abort');
    assert.equal(writes, 0, 'nothing was written before the byte-limit abort');
    assert.deepEqual(leftoverLspTempDirs(tempBefore), [], 'no temp dir may be created/left for a byte-limit abort');

    const fake = createFakeCli((call) => cleanSpec(call));
    const api = startInProcess({ spawnImpl: fake.spawnImpl });
    try {
      const init = await api.initialize({
        cliPath: 'fake-cli.exe', enableDiagnostics: true, diagnosticDebounceMs: 0,
        checkTimeoutMs: 5000, maxDocumentChars: 400000
      });
      assert.equal(Object.prototype.hasOwnProperty.call(init, 'result'), true);
      const uri = fileUrl(path.join(tmp, 'app', 'main.jde'));
      const t1 = Date.now();
      api.open({ uri, languageId: 'jadeer', version: 1, text: mainText + '## dirty\n' });
      const pub = await waitDiagnostics(api, uri, { timeoutMs: 15000 });
      const dt = Date.now() - t1;
      assert.equal(pub.params.version, 1);
      assert.deepEqual(pub.params.diagnostics, [], 'byte-limit clears diagnostics');
      assert.equal(fake.calls.length, 0, 'no CLI spawn after the >32MiB shadow limit was hit');
      assert.match(api.stderr(), /shadow-limit/, 'shadow-limit is logged to stderr');
      assert.ok(dt < 2000, 'server-level >32MiB shadow-limit publish took ' + dt + ' ms (> 2000)');
      await api.handle.waitForDiagnosticsIdle();
      assert.equal(api.handle.getDiagnostics().stats().tempDirs, 0);
      assert.deepEqual(leftoverLspTempDirs(tempBefore), [], 'no temp residue after byte-limit abort');
      const sd = await api.request('shutdown');
      assert.equal(sd.result, null);
      api.notify('exit');
      assert.equal(await api.waitExit(5000), 0);
    } finally {
      api.dispose();
    }
  } finally {
    removeDir(tmp);
  }
});

test('PF-I boundary: a tree exactly at maxFiles/maxBytes (including overlays) is still materialized with overlays intact', async () => {
  const root = makeTempDir();
  try {
    writeFile(path.join(root, 'a.jde'), 'AAAA'); // 4 bytes
    writeFile(path.join(root, 'b.jde'), 'BBBB'); // 4 bytes
    writeFile(path.join(root, 'skip.txt'), 'not counted');
    const overlayText = 'A-OVERLAY'; // 9 bytes
    // copies: 2 files, 8 bytes; overlays: 1 file, 9 bytes → exactly files=3, bytes=17
    const ws = await shadow.materialize({
      root,
      entryRelPath: 'a.jde',
      overlayDocs: [{ relativePath: 'a.jde', text: overlayText }],
      limits: { maxFiles: 3, maxBytes: 4 + 4 + Buffer.byteLength(overlayText, 'utf8') }
    });
    try {
      assert.equal(fs.readFileSync(ws.entry, 'utf8'), overlayText, 'overlay applied at the exact limit');
      assert.equal(fs.readFileSync(path.join(ws.dir, 'b.jde'), 'utf8'), 'BBBB');
      assert.equal(fs.existsSync(path.join(ws.dir, 'skip.txt')), false);
      assert.equal(ws.files, 3);
      assert.equal(ws.bytes, 4 + 4 + Buffer.byteLength(overlayText, 'utf8'));
    } finally {
      await ws.cleanup();
    }
    // One byte below the byte budget for that same tree → shadow-limit.
    await assert.rejects(
      shadow.materialize({
        root, entryRelPath: 'a.jde',
        overlayDocs: [{ relativePath: 'a.jde', text: overlayText }],
        limits: { maxFiles: 3, maxBytes: 4 + 4 + Buffer.byteLength(overlayText, 'utf8') - 1 }
      }),
      (err) => err && err.code === 'shadow-limit'
    );
    assert.equal(fs.existsSync(path.join(root, 'a.jde')) && fs.readFileSync(path.join(root, 'a.jde'), 'utf8') === 'AAAA', true, 'source tree untouched');
  } finally {
    removeDir(root);
  }
});
