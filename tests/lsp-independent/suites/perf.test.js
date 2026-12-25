'use strict';

// PERF (PF-A … PF-L): measured on the real lsp/server.js subprocess + the
// real native build/Release/jadeer.exe, thresholds per contract §9.7.

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnRealServer, startInProcessServer, REPO_ROOT, SERVER_PATH } = require('../lib/peer');
const { createRealSpawnRecorder, createScriptedSpawn, respondDocument, okDoc } = require('../lib/fakeCli');
const { makeTempDir, removeTree, writeFile, sleep, waitUntil, median, rssMiB, listJadeerLspTempDirs } = require('../lib/util');

const NATIVE = path.join(REPO_ROOT, 'build', 'Release', 'jadeer.exe');

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

function bigDoc(targetLength) {
  const parts = [];
  let len = 0;
  let i = 0;
  const next = () => 'func f' + i + '() -> void:\n    return\n\n';
  while (len + next().length + 20 < targetLength) {
    const piece = next();
    parts.push(piece);
    len += piece.length;
    i += 1;
  }
  const rest = targetLength - len;
  if (rest >= 4) {
    const comment = '##' + 'x'.repeat(rest - 3) + '\n';
    parts.push(comment);
    len += comment.length;
  } else if (rest > 0) {
    parts[parts.length - 1] = parts[parts.length - 1].slice(0, parts[parts.length - 1].length - rest);
    len += rest;
  }
  const text = parts.join('');
  assert.strictEqual(text.length, targetLength);
  return text;
}

async function startDiagServer(extra) {
  const peer = spawnRealServer();
  const init = await peer.initialize(Object.assign({
    enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000
  }, extra || {}));
  assert.ok(init.result, 'initialize failed');
  return peer;
}

async function timedRequest(peer, id, method, params) {
  const t0 = process.hrtime.bigint();
  peer.request(method, params, id);
  const r = await peer.waitResponse(id, 30000);
  const t1 = process.hrtime.bigint();
  assert.ok(!r.error, method + ' returned ' + JSON.stringify(r.error));
  return { ms: Number(t1 - t0) / 1e6, result: r.result };
}

function sum(ms) { return ms.reduce((a, b) => a + b, 0); }

test('PF-A', 'initialize round-trip (local spawn): median of 5 after 3 warmups ≤ 1500 ms hard (target 300 ms)', async () => {
  const warm = [];
  for (let i = 0; i < 3; i++) {
    const t0 = Date.now();
    const p = spawnRealServer();
    await p.initialize({ enableDiagnostics: false });
    warm.push(Date.now() - t0);
    p.dispose();
    await Promise.race([p.exitPromise, sleep(1000)]);
  }
  const samples = [];
  for (let i = 0; i < 5; i++) {
    const t0 = Date.now();
    const p = spawnRealServer();
    const init = await p.initialize({ enableDiagnostics: false });
    assert.ok(init.result);
    samples.push(Date.now() - t0);
    p.request('shutdown', undefined, 99);
    await p.waitResponse(99);
    p.notify('exit');
    await Promise.race([p.waitExit(2000), sleep(2000)]);
  }
  const med = median(samples);
  assert.ok(med <= 1500, 'PF-A median ' + med.toFixed(1) + ' ms exceeds hard threshold 1500 ms (samples ' + samples.join(',') + ')');
  return { detail: 'warmups=' + warm.join(',') + ' ms; samples=' + samples.map((n) => n.toFixed(1)).join(',') + ' ms; median=' + med.toFixed(1) + ' ms (target ≤300, hard ≤1500)' };
});

test('PF-B', '≤100,000 code-unit document: all five feature round-trips ≤ 1000 ms hard (target 200 ms)', async () => {
  const peer = await startDiagServer({ enableDiagnostics: false });
  try {
    const text = bigDoc(100000);
    const uri = 'file:///C:/t5/pfb.jde';
    await peer.open(uri, text, 1);
    const params = {
      'textDocument/completion': { textDocument: { uri }, position: { line: 0, character: 0 } },
      'textDocument/hover': { textDocument: { uri }, position: { line: 1, character: 5 } },
      'textDocument/definition': { textDocument: { uri }, position: { line: 1, character: 5 } },
      'textDocument/documentSymbol': { textDocument: { uri } },
      'textDocument/foldingRange': { textDocument: { uri } }
    };
    const out = [];
    let id = 1000;
    for (const [method, p] of Object.entries(params)) {
      for (let w = 0; w < 3; w++) await timedRequest(peer, id++, method, p);
      const samples = [];
      let last;
      for (let k = 0; k < 5; k++) {
        const r = await timedRequest(peer, id++, method, p);
        samples.push(r.ms);
        last = r.result;
      }
      assert.ok(!(method === 'textDocument/documentSymbol' && last.length === 0), 'documentSymbol must produce results');
      const med = median(samples);
      out.push({ method: method.split('/')[1], medianMs: Math.round(med * 10) / 10, samples: samples.map((n) => Math.round(n * 10) / 10), count: Array.isArray(last) ? last.length : null });
      assert.ok(med <= 1000, method + ' median ' + med.toFixed(1) + ' ms > hard 1000 ms');
    }
    const worst = Math.max(...out.map((o) => o.medianMs));
    return { detail: out.map((o) => o.method + '=' + o.medianMs + 'ms' + (o.count !== null ? '[' + o.count + ']' : '')).join(' ') + '; worst median=' + worst + ' ms (target ≤200, hard ≤1000)' };
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
  }
}, 180000);

test('PF-C', '=400,000 code-unit document: all five feature round-trips ≤ 4000 ms hard (target 800 ms)', async () => {
  const peer = await startDiagServer({ enableDiagnostics: false });
  try {
    const text = bigDoc(400000);
    const uri = 'file:///C:/t5/pfc.jde';
    await peer.open(uri, text, 1);
    const params = {
      'textDocument/completion': { textDocument: { uri }, position: { line: 0, character: 0 } },
      'textDocument/hover': { textDocument: { uri }, position: { line: 1, character: 5 } },
      'textDocument/definition': { textDocument: { uri }, position: { line: 1, character: 5 } },
      'textDocument/documentSymbol': { textDocument: { uri } },
      'textDocument/foldingRange': { textDocument: { uri } }
    };
    const out = [];
    let id = 2000;
    for (const [method, p] of Object.entries(params)) {
      for (let w = 0; w < 3; w++) await timedRequest(peer, id++, method, p);
      const samples = [];
      let last;
      for (let k = 0; k < 5; k++) {
        const r = await timedRequest(peer, id++, method, p);
        samples.push(r.ms);
        last = r.result;
      }
      const med = median(samples);
      out.push({ method: method.split('/')[1], medianMs: Math.round(med * 10) / 10, samples: samples.map((n) => Math.round(n * 10) / 10), count: Array.isArray(last) ? last.length : null });
      assert.ok(med <= 4000, method + ' median ' + med.toFixed(1) + ' ms > hard 4000 ms');
      if (method === 'textDocument/documentSymbol') assert.ok(last.length > 0 && last.length <= 5000, 'docSymbols len ' + last.length);
      if (method === 'textDocument/foldingRange') assert.ok(last.length <= 5000, 'folding len ' + last.length);
    }
    const worst = Math.max(...out.map((o) => o.medianMs));
    return { detail: out.map((o) => o.method + '=' + o.medianMs + 'ms' + (o.count !== null ? '[' + o.count + ']' : '')).join(' ') + '; worst median=' + worst + ' ms (target ≤800, hard ≤4000)' };
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
  }
}, 300000);

test('PF-D', 'idle server RSS after opening one 100 KB document ≤ 120 MiB hard (target 70 MiB)', async () => {
  const peer = await startDiagServer({ enableDiagnostics: false });
  try {
    const pid = peer.pid;
    await peer.open('file:///C:/t5/pfd.jde', bigDoc(100000), 1);
    await sleep(500);
    const readings = [];
    for (let i = 0; i < 3; i++) { readings.push(rssMiB(pid)); await sleep(150); }
    const rss = median(readings.filter((n) => typeof n === 'number'));
    assert.ok(typeof rss === 'number' && rss > 0, 'could not measure RSS');
    assert.ok(rss <= 120, 'PF-D RSS ' + rss.toFixed(1) + ' MiB > hard 120 MiB');
    return { detail: 'RSS=' + rss.toFixed(1) + ' MiB (target ≤70, hard ≤120); readings=' + readings.map((n) => n === null ? 'null' : n.toFixed(1)).join(',') };
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
  }
});

test('PF-E', '400k document + 50 full didChange (with diagnostic scheduling) + close: RSS peak ≤ 400 MiB hard (target 250 MiB)', async () => {
  const peer = await startDiagServer({ diagnosticDebounceMs: 5000 });
  try {
    const pid = peer.pid;
    const small = 'func main() -> void:\n    print(1)\n';
    await peer.open('file:///C:/t5/pfe.jde', small, 1);
    await peer.waitDiagnostics('file:///C:/t5/pfe.jde', (p) => p.version === 1, 10000);
    const big = bigDoc(400000);
    const before = rssMiB(pid);
    peer.change('file:///C:/t5/pfe.jde', 2, big);
    const samples = [before];
    for (let v = 3; v <= 52; v++) {
      peer.change('file:///C:/t5/pfe.jde', v, big.slice(0, 399990 - (v % 5)) + '\n\n## ' + v + '\n');
      if (v % 5 === 0) samples.push(rssMiB(pid));
      await sleep(5);
    }
    samples.push(rssMiB(pid));
    peer.close('file:///C:/t5/pfe.jde');
    await sleep(120);
    const peak = Math.max(...samples.filter((n) => typeof n === 'number'));
    assert.ok(peak <= 400, 'PF-E peak RSS ' + peak.toFixed(1) + ' MiB > hard 400 MiB');
    return { detail: 'peak RSS=' + peak.toFixed(1) + ' MiB (target ≤250, hard ≤400); before=' + (typeof before === 'number' ? before.toFixed(1) : String(before)) + '; samples=' + samples.map((n) => n === null ? 'null' : n.toFixed(1)).join(',') };
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
  }
}, 120000);

test('PF-F', '50 didChange in ~1 s (same doc, real CLI): in-flight ≤1, versions monotonic, final publish ≤10 s after the last input', async () => {
  const rec = createRealSpawnRecorder();
  const peer = startInProcessServer({ spawnImpl: rec.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000 });
    const uri = 'file:///C:/t5/pff.jde';
    const base = 'func main() -> void:\n    print(1)\n';
    await peer.open(uri, base, 1);
    await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    for (let v = 2; v <= 51; v++) {
      peer.change(uri, v, base + '\n## change ' + v + '\n');
      await sleep(20);
    }
    const tLast = Date.now();
    const last = await peer.waitDiagnostics(uri, (p) => p.version === 51, 10000 + 2000);
    const latency = Date.now() - tLast;
    assert.ok(latency <= 10000, 'final diagnostics arrived ' + latency + ' ms after the last input (> 10 s)');
    const versions = peer.diagnosticsFor(uri).map((m) => m.params.version).filter((v) => typeof v === 'number');
    for (let i = 1; i < versions.length; i++) assert.ok(versions[i] >= versions[i - 1], 'published versions must not go backwards: ' + JSON.stringify(versions));
    assert.ok(versions[versions.length - 1] === 51);
    const overlaps = [];
    for (let i = 1; i < rec.calls.length; i++) {
      const prev = rec.calls[i - 1];
      const cur = rec.calls[i];
      const prevEnd = prev.endedAt || prev.childClosedAt || Date.now();
      if (cur.startedAt < prevEnd) overlaps.push({ prev: i - 1, cur: i, overlapMs: prevEnd - cur.startedAt });
    }
    const maxOverlapMs = overlaps.reduce((m, x) => Math.max(m, x.overlapMs), 0);
    const calls = rec.calls.length;
    assert.ok(rec.maxActive <= 1, 'more than one native child in flight for a single document: maxActive=' + rec.maxActive + ', overlapping pairs=' + overlaps.length + ' (' + JSON.stringify(overlaps.slice(0, 8)) + '), maxOverlapMs=' + maxOverlapMs);
    return { detail: 'native spawns=' + calls + ', max in-flight=' + rec.maxActive + ', overlapping pairs=' + overlaps.length + ', max overlap=' + maxOverlapMs + ' ms, publishes=' + versions.length + ', final version=' + last.params.version + ', final latency after last change=' + latency + ' ms' };
  } finally {
    peer.dispose();
  }
}, 120000);

test('PF-G', '5 documents edited together: global native concurrency ≤2, all final publishes ≤20 s', async () => {
  const rec = createRealSpawnRecorder();
  const peer = startInProcessServer({ spawnImpl: rec.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000 });
    const text = 'func main() -> void:\n    print(1)\n';
    const uris = [];
    for (let i = 0; i < 5; i++) { uris.push('file:///C:/t5/pfg-' + i + '.jde'); await peer.open(uris[i], text, 1); }
    for (const u of uris) await peer.waitDiagnostics(u, (p) => p.version === 1, 15000);
    await sleep(50);
    const t0 = Date.now();
    for (const u of uris) peer.change(u, 2, text + '\n## edited\n');
    for (const u of uris) await peer.waitDiagnostics(u, (p) => p.version === 2, 20000);
    const elapsed = Date.now() - t0;
    assert.ok(elapsed <= 20000, 'final publishes took ' + elapsed + ' ms (> 20 s)');
    assert.ok(rec.maxActive <= 2, 'global native concurrency exceeded 2: ' + rec.maxActive);
    return { detail: 'max concurrent native children=' + rec.maxActive + ' (limit 2), total spawns=' + rec.calls.length + ', all 5 final publishes in ' + elapsed + ' ms' };
  } finally {
    peer.dispose();
  }
}, 120000);

test('PF-H', 'shadow copy of 200 .jde files (≤1 MiB) + native check ≤ 5000 ms hard (target 2000 ms)', async () => {
  const dir = makeTempDir();
  const mainText = 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n';
  const utilText = 'func helper() -> int:\n    return 1\n';
  writeFile(dir, 'app/main.jde', mainText);
  writeFile(dir, 'lib/util.jde', utilText);
  for (let i = 0; i < 198; i++) writeFile(dir, 'extra/mod' + i + '.jde', '## filler module ' + i + '\nfunc extra' + i + '() -> int:\n    return ' + i + '\n');
  const peer = await startDiagServer({ diagnosticDebounceMs: 0 });
  try {
    // dirty buffer (differs from disk) forces the shadow workspace
    const pid = peer.pid;
    const dirty = mainText + '## dirty overlay\n';
    const uri = require('url').pathToFileURL(path.join(dir, 'app/main.jde')).href;
    const t0 = Date.now();
    await peer.open(uri, dirty, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 15000);
    const dt = Date.now() - t0;
    assert.ok(Array.isArray(msg.params.diagnostics), 'diagnostics published');
    assert.ok(dt <= 5000, 'PF-H shadow copy+check took ' + dt + ' ms (> 5000 ms hard)');
    return { detail: 'shadow 200 files + native check: ' + dt + ' ms (target ≤2000, hard ≤5000); rss=' + (rssMiB(pid) === null ? 'n/a' : rssMiB(pid).toFixed(1) + ' MiB') };
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
    removeTree(dir);
  }
}, 120000);

test('PF-I', 'shadow limit: 4001 .jde files or >32 MiB aborts before spawning, publishes [], cleans up, ≤2 s', async () => {
  const baseline = listJadeerLspTempDirs();
  let tmpB = null;
  const tmpA = makeTempDir();
  for (let i = 0; i < 4001; i++) writeFile(tmpA, 'm/f' + i + '.jde', '## f' + i + '\n');
  writeFile(tmpA, 'main.jde', 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n');
  writeFile(tmpA, 'lib/util.jde', 'func helper() -> int:\n    return 1\n');
  const rec = createRealSpawnRecorder();
  const peer = startInProcessServer({ spawnImpl: rec.spawnImpl });
  const observed = [];
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000 });
    const uri = require('url').pathToFileURL(path.join(tmpA, 'main.jde')).href;
    const t0 = Date.now();
    await peer.open(uri, 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n## dirty\n', 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 15000);
    const dt = Date.now() - t0;
    assert.deepStrictEqual(msg.params.diagnostics, [], 'over-limit shadow → [] diagnostics');
    assert.strictEqual(rec.calls.length, 0, 'no CLI spawn after the 4001-file shadow limit was hit');
    assert.ok(peer.stderrText.includes('shadow-limit') || peer.stderrText.includes('shadow workspace exceeds limits'), 'shadow-limit logged: ' + peer.stderrText.slice(-200));
    await waitUntil(() => listJadeerLspTempDirs().filter((d) => !baseline.includes(d)).length === 0, 8000, 30);
    assert.deepStrictEqual(listJadeerLspTempDirs().filter((d) => !baseline.includes(d)), [], 'no temp residue after shadow-limit abort');
    observed.push({ case: '4001 files', ms: dt, spawns: 0, cleanup: true });

    // > 32 MiB: 33 files of ~1 MiB each
    tmpB = makeTempDir();
    const mb = '##' + 'y'.repeat(1024 * 1024 - 3) + '\n';
    for (let i = 0; i < 33; i++) writeFile(tmpB, 'big/b' + i + '.jde', mb);
    writeFile(tmpB, 'main.jde', 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n');
    writeFile(tmpB, 'lib/util.jde', 'func helper() -> int:\n    return 1\n');
    rec.calls.length = 0;
    const uriB = require('url').pathToFileURL(path.join(tmpB, 'main.jde')).href;
    const t1 = Date.now();
    await peer.open(uriB, 'from lib.util import helper\nfunc main() -> void:\n    print(helper())\n## dirty\n', 1);
    const msgB = await peer.waitDiagnostics(uriB, (p) => p.version === 1, 15000);
    const dtB = Date.now() - t1;
    assert.deepStrictEqual(msgB.params.diagnostics, [], 'over-32MiB shadow → [] diagnostics');
    assert.strictEqual(rec.calls.length, 0, 'no CLI spawn after the shadow byte limit was hit');
    await waitUntil(() => listJadeerLspTempDirs().filter((d) => !baseline.includes(d)).length === 0, 8000, 30);
    assert.deepStrictEqual(listJadeerLspTempDirs().filter((d) => !baseline.includes(d)), [], 'no temp residue after byte-limit abort');
    observed.push({ case: '>32MiB (33x1MiB)', ms: dtB, spawns: 0, cleanup: true });

    const slow = observed.filter((o) => o.ms > 2000);
    assert.strictEqual(slow.length, 0, 'PF-I shadow-limit abort exceeded the 2000 ms hard threshold: ' + JSON.stringify(observed));
    return { detail: observed.map((o) => o.case + ': aborted in ' + o.ms + ' ms, spawns=0, temp cleaned').join('; ') + ' (hard ≤2000 ms each)' };
  } finally {
    peer.dispose();
    removeTree(tmpA);
    if (tmpB) removeTree(tmpB);
  }
}, 180000);

test('PF-J', 'idle 2 s: no CLI spawn, no polling; shutdown/exit completes in ≤1 s (hard ≤2 s)', async () => {
  const rec = createRealSpawnRecorder();
  const peer = startInProcessServer({ spawnImpl: rec.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000 });
    const uri = 'file:///C:/t5/pfj.jde';
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    const n = rec.calls.length;
    await sleep(2000);
    assert.strictEqual(rec.calls.length, n, 'no CLI spawn while idle for 2 s');
    peer.request('shutdown', undefined, 700);
    assert.strictEqual((await peer.waitResponse(700)).result, null);
    peer.notify('exit');
    const t0 = Date.now();
    const ex = await peer.waitExit(3000);
    const dt = Date.now() - t0;
    assert.ok(ex.exited, 'in-process server exit callback fired');
    assert.ok(dt <= 1000, 'shutdown/exit took ' + dt + ' ms (> 1000 ms target; hard 2000)');
    return { detail: 'spawns during 2 s idle=0; exit after notify took ' + dt + ' ms' };
  } finally {
    peer.dispose();
  }
});

test('PF-J2', 'real subprocess: shutdown → exit completes ≤ 1 s (hard ≤ 2 s)', async () => {
  const peer = await startDiagServer({ enableDiagnostics: false });
  await peer.open('file:///C:/t5/pfj2.jde', 'func main() -> void:\n    print(1)\n', 1);
  await sleep(100);
  peer.request('shutdown', undefined, 800);
  assert.strictEqual((await peer.waitResponse(800)).result, null);
  const t0 = Date.now();
  peer.notify('exit');
  const ex = await peer.waitExit(3000);
  const dt = Date.now() - t0;
  assert.ok(ex.exited && ex.info.code === 0, 'clean exit 0');
  assert.ok(dt <= 1000, 'real server exit took ' + dt + ' ms (> 1000 ms target; hard 2000)');
  return { detail: 'real server exit after exit notification: ' + dt + ' ms' };
});

test('PF-K', 'diagnostic round-trip (single-file native, didSave → publish): median of 5 after 3 warmups ≤ 5000 ms hard (target 1500 ms)', async () => {
  const peer = await startDiagServer({ diagnosticDebounceMs: 0 });
  try {
    const uri = require('url').pathToFileURL(path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'sema_undefined.jde')).href;
    await peer.open(uri, fs.readFileSync(path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'sema_undefined.jde'), 'utf8'), 1);
    await peer.waitDiagnostics(uri, (p) => p.diagnostics.length > 0, 10000);
    const one = async () => {
      const before = peer.diagnosticsFor(uri).length;
      const t0 = process.hrtime.bigint();
      peer.save(uri);
      await waitUntil(() => peer.diagnosticsFor(uri).length > before, 15000, 5);
      const t1 = process.hrtime.bigint();
      assert.ok(peer.diagnosticsFor(uri).length > before, 'publish arrived after didSave');
      return Number(t1 - t0) / 1e6;
    };
    for (let i = 0; i < 3; i++) await one();
    const samples = [];
    for (let i = 0; i < 5; i++) samples.push(await one());
    const med = median(samples);
    assert.ok(med <= 5000, 'PF-K median ' + med.toFixed(1) + ' ms > hard 5000 ms');
    return { detail: 'didSave→publish samples=' + samples.map((n) => n.toFixed(1)).join(',') + ' ms; median=' + med.toFixed(1) + ' ms (target ≤1500, hard ≤5000)' };
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
  }
}, 120000);

test('PF-L', '100 didOpen→didChange→didClose cycles (100 KB doc): RSS growth from warm baseline ≤ 100 MiB hard (target 50 MiB)', async () => {
  const peer = await startDiagServer({ enableDiagnostics: false });
  try {
    const pid = peer.pid;
    const uri = 'file:///C:/t5/pfl.jde';
    const text = bigDoc(100000);
    for (let i = 0; i < 5; i++) {
      await peer.open(uri, text, 1);
      peer.change(uri, 2, text + '\n## cycle\n');
      peer.close(uri);
    }
    await sleep(500);
    const baseline = rssMiB(pid);
    for (let i = 0; i < 100; i++) {
      await peer.open(uri, text, 1);
      peer.change(uri, 2, text + '\n## cycle ' + i + '\n');
      peer.close(uri);
    }
    await sleep(600);
    const readings = [];
    for (let i = 0; i < 3; i++) { readings.push(rssMiB(pid)); await sleep(120); }
    const after = median(readings.filter((n) => typeof n === 'number'));
    const growth = after - baseline;
    assert.ok(growth <= 100, 'PF-L RSS growth ' + growth.toFixed(1) + ' MiB > hard 100 MiB');
    return { detail: 'RSS baseline=' + baseline.toFixed(1) + ' MiB, after=' + after.toFixed(1) + ' MiB, growth=' + growth.toFixed(1) + ' MiB (target ≤50, hard ≤100)' };
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
  }
}, 180000);

module.exports = { group: 'PERF', title: 'Performance / memory', tests };
