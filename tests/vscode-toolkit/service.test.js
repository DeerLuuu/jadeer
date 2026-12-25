'use strict';

// T-VSC-P13 / T-VSC-N01 / T-VSC-GC02 / T-VSC-GC05 / T-VSC-GC06 —
// narrow service facade + diagnostics concurrency control.

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { createToolkitService } = require('../../src/vscode/service');

const NODE = process.execPath;

const SRC = [
  '## Adds two values.',
  'func add(a: int, b: int) -> int:',
  '    return a + b',
  '',
  'class Player:',
  '    var hp: int = 100',
  '    func heal(n: int) -> int:',
  '        return self.hp + n',
  '',
  'func main() -> void:',
  '    var p: Player = Player.new()',
  '    print(add(1, 2))',
  '    std.fs.',
  ''
].join('\n');

function applyEdits(text, edits) {
  let out = text;
  for (const e of edits.slice().sort((a, b) => b.start - a.start)) out = out.slice(0, e.start) + e.newText + out.slice(e.end);
  return out;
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

test('P13: setDocument / analyze / removeDocument keep version & analysis state consistent', () => {
  const logs = [];
  const service = createToolkitService({ log: (level, message) => logs.push([level, message]) });
  const uri = 'file:///project/main.jde';
  service.setDocument({ uri, text: SRC, version: 7 });
  const info = service.analyze({ uri });
  assert.equal(info.version, 7);
  assert.equal(info.symbolCount, 5); // add, Player, hp, heal, main
  assert.equal(info.truncated, false);

  // Candidate queries through the facade agree with the document.
  const cands = service.completions({ uri, offset: SRC.indexOf('std.') + 'std.'.length });
  assert.ok(cands.some((c) => c.label === 'fs'));
  assert.ok(service.hover({ uri, offset: SRC.indexOf('add(1, 2)') + 1 }).markdown.includes('Adds two values.'));
  assert.equal(service.definition({ uri, offset: SRC.indexOf('add(1, 2)') + 1 }).symbol.name, 'add');
  assert.deepEqual(service.documentSymbols({ uri }).map((n) => n.name), ['add', 'Player', 'main']);
  assert.ok(service.foldingRanges({ uri }).length > 0);
  assert.deepEqual(service.format({ uri, options: {} }), []); // already formatted

  // New version replaces the analysis.
  const next = 'func other() -> void:\n    pass\n';
  service.setDocument({ uri, text: next, version: 8 });
  assert.equal(service.analyze({ uri }).version, 8);
  assert.equal(service.analyze({ uri }).symbolCount, 1);
  assert.ok(service.hover({ uri, offset: next.indexOf('other') + 1 }).markdown.includes('other'));
  assert.equal(service.completions({ uri, offset: next.length }).some((c) => c.label === 'fs'), false, 'old text analysis is gone');
  assert.equal(service.definition({ uri, offset: 2 }), null, 'old symbols are gone');

  // Version omitted → service increments its own counter.
  service.setDocument({ uri, text: 'var x: int = 1\n' });
  const implied = service.analyze({ uri }).version;
  assert.ok(implied > 8);

  service.removeDocument({ uri });
  assert.equal(service.analyze({ uri }), null);
  assert.deepEqual(service.completions({ uri, offset: 0 }), []);
  assert.equal(service.hover({ uri, offset: 0 }), null);
  assert.equal(service.definition({ uri, offset: 0 }), null);
  assert.deepEqual(service.documentSymbols({ uri }), []);
  assert.deepEqual(service.foldingRanges({ uri }), []);
  assert.deepEqual(service.format({ uri, options: {} }), []);
  assert.deepEqual(logs.filter(([l]) => l === 'error'), []);
});

test('P13: formatSource works without any open document state; facade returns independent edits', () => {
  const service = createToolkitService();
  const text = 'func main() -> void:   \n\tprint(1)\t \n\n\n';
  const edits = service.formatSource({ text, options: { tabSize: 4 } });
  assert.ok(edits.length > 0);
  assert.equal(applyEdits(text, edits), 'func main() -> void:\n    print(1)\n');
  // formatSource does not touch the document registry.
  assert.equal(service.analyze({ uri: 'file:///none' }), null);
  const ranged = service.formatSource({ text, range: { start: { line: 0, character: 0 }, end: { line: 0, character: 10 } } });
  assert.equal(applyEdits(text, ranged), 'func main() -> void:\n\tprint(1)\t \n\n\n');
});

test('N01: empty/whitespace documents and malformed calls return empty/null and never throw', () => {
  const logs = [];
  const service = createToolkitService({ log: (level, message) => logs.push([level, message]) });
  for (const [i, text] of ['', '   \n\t\n', '\n\n'].entries()) {
    const uri = 'untitled:empty-' + i;
    service.setDocument({ uri, text, version: 1 });
    assert.deepEqual(service.analyze({ uri }), { version: 1, symbolCount: 0, truncated: false });
    assert.deepEqual(service.completions({ uri, offset: 0 }), []);
    assert.equal(service.hover({ uri, offset: 0 }), null);
    assert.equal(service.definition({ uri, offset: 0 }), null);
    assert.deepEqual(service.documentSymbols({ uri }), []);
    assert.deepEqual(service.foldingRanges({ uri }), []);
    assert.deepEqual(service.format({ uri, options: {} }), []);
  }
  // Malformed calls: no throw, sensible empties.
  const calls = [
    () => service.setDocument(),
    () => service.setDocument(null),
    () => service.setDocument({}),
    () => service.setDocument({ uri: 'x', text: 123 }),
    () => service.removeDocument(),
    () => service.removeDocument(null),
    () => service.analyze(),
    () => service.analyze({}),
    () => service.analyze({ uri: 'missing' }),
    () => service.completions(),
    () => service.completions({ uri: 'missing', offset: 0 }),
    () => service.completions({ uri: 'missing', offset: NaN }),
    () => service.hover(),
    () => service.hover({ uri: 'missing', offset: 'x' }),
    () => service.definition(null),
    () => service.documentSymbols(),
    () => service.foldingRanges(undefined),
    () => service.format(),
    () => service.format(null),
    () => service.formatSource(),
    () => service.formatSource({ text: 42 }),
    () => service.formatSource({ text: 'x', range: 'bad' })
  ];
  for (const call of calls) assert.doesNotThrow(call);
  assert.deepEqual(service.completions(), []);
  assert.equal(service.hover(), null);
  assert.deepEqual(service.formatSource({ text: 42 }), []);
  assert.deepEqual(service.format(), []);
  assert.equal(service.analyze({ uri: 'missing' }), null);
  // Setting a document with a non-string text coerces to an empty string, and a
  // non-numeric version is replaced by an internal counter.
  service.setDocument({ uri: 'x', text: 123 });
  assert.deepEqual(service.documentSymbols({ uri: 'x' }), []);
  assert.equal(typeof service.analyze({ uri: 'x' }).version, 'number');
  // A throwing logger must not break the service.
  const svc2 = createToolkitService({ log: () => { throw new Error('logger boom'); } });
  svc2.setDocument({ uri: 'u', text: 'func f() -> void:\n    pass\n', version: 1 });
  assert.equal(svc2.analyze({ uri: 'u' }).symbolCount, 1);
});

test('GC02: maxScanChars caps analysis; oversized input reports truncated and stays fast', () => {
  const service = createToolkitService({ maxScanChars: 200, maxSymbols: 50 });
  const text = 'func main() -> void:\n' + '    pass\n'.repeat(20000) + '    std.\n';
  const start = Date.now();
  service.setDocument({ uri: 'big', text, version: 1 });
  const elapsed = Date.now() - start;
  assert.ok(elapsed < 2000, 'oversized analysis remains linear: ' + elapsed + 'ms');
  const info = service.analyze({ uri: 'big' });
  assert.equal(info.truncated, true);
  assert.equal(info.version, 1);
  assert.ok(info.symbolCount <= 50);
  // The tail of the document is beyond the scanned prefix → no completion there.
  assert.deepEqual(service.completions({ uri: 'big', offset: text.length }), []);
  // Truncated symbol index still reports the truncation flag.
  const svcSymbols = createToolkitService({ maxSymbols: 2 });
  const many = Array.from({ length: 20 }, (_, i) => 'func f' + i + '() -> void:\n    pass').join('\n') + '\n';
  svcSymbols.setDocument({ uri: 'many', text: many, version: 1 });
  assert.equal(svcSymbols.analyze({ uri: 'many' }).truncated, true);
  assert.equal(svcSymbols.documentSymbols({ uri: 'many' }).length, 2);
});

test('maxCompletionItems config limits candidates; dispose cancels and clears', () => {
  const service = createToolkitService({ maxCompletionItems: 7 });
  service.setDocument({ uri: 'c', text: 'func main() -> void:\n    pass\n', version: 1 });
  assert.equal(service.completions({ uri: 'c', offset: 'func main() -> void:\n    pass\n'.length }).length, 7);
  const info = service.completions({ uri: 'c', offset: 'func main() -> void:\n    pass\n'.length })[0];
  assert.ok(info && typeof info.label === 'string');

  service.setDocument({ uri: 'd', text: 'func main() -> void:\n    pass\n', version: 1 });
  service.dispose();
  assert.equal(service.analyze({ uri: 'd' }), null);
  assert.deepEqual(service.completions({ uri: 'd', offset: 5 }), []);
  assert.equal(service.isDisposed(), true);
  assert.doesNotThrow(() => service.dispose());
});

// ---------------------------------------------------------------- diagnostics concurrency

function makeScriptRoot(id, behaviour, logFile) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), 'jadeer-service-' + id + '-'));
  const lines = [
    'const fs = require("fs");',
    'const id = ' + JSON.stringify(id) + ';',
    'const log = ' + JSON.stringify(logFile) + ';',
    'function rec(kind) { fs.appendFileSync(log, kind + " " + id + " " + Date.now() + "\\n"); }'
  ];
  if (behaviour === 'hang') {
    lines.push('rec("START");', 'setInterval(() => {}, 1000);');
  } else if (behaviour === 'quick') {
    lines.push('rec("START");', 'setTimeout(() => { rec("END"); process.exit(0); }, 60);');
  } else if (behaviour === 'clean') {
    lines.push('rec("START");', 'rec("END");', 'process.exit(0);');
  }
  fs.writeFileSync(path.join(root, 'check'), lines.join('\n'), 'utf8');
  return root;
}

function removeDir(root) {
  try { fs.rmSync(root, { recursive: true, force: true }); } catch (_) { /* ignore */ }
}

test('GC06: a second check for the same document cancels the first; distinct keys respect the global limit of 2', async () => {
  const log = path.join(os.tmpdir(), 'jadeer-service-log-' + process.pid + '-' + Date.now() + '.txt');
  const roots = [];
  try {
    // --- same-key cancellation ---
    const hangRoot = makeScriptRoot('A', 'hang', log);
    const cleanRoot = makeScriptRoot('B', 'clean', log);
    roots.push(hangRoot, cleanRoot);
    const service = createToolkitService();
    const p1 = service.diagnostics.runCheck({ uri: 'doc://same', cliPath: NODE, rootPath: hangRoot, timeoutMs: 30000 });
    assert.ok(await waitFor(() => fs.existsSync(log) && fs.readFileSync(log, 'utf8').includes('START A ')), 'first check started');
    const t0 = Date.now();
    const p2 = service.diagnostics.runCheck({ uri: 'doc://same', cliPath: NODE, rootPath: cleanRoot, timeoutMs: 30000 });
    const r2 = await p2;
    assert.equal(r2.kind, 'clean');
    const r1 = await p1;
    assert.equal(r1.kind, 'spawn-error', 'cancelled run resolves with a non-diagnostic degraded kind');
    assert.equal(r1.exitCode, null);
    assert.deepEqual(r1.diagnostics, []);
    assert.ok(Date.now() - t0 < 3000, 'cancelled first check settles promptly');

    // --- global limit: three concurrent jobs, never more than two active ---
    fs.writeFileSync(log, '');
    const svc2 = createToolkitService();
    const jobs = ['J1', 'J2', 'J3'].map((id) => {
      const root = makeScriptRoot(id, 'quick', log);
      roots.push(root);
      return svc2.diagnostics.runCheck({ uri: 'doc://' + id, cliPath: NODE, rootPath: root, timeoutMs: 30000 });
    });
    const results = await Promise.all(jobs);
    for (const r of results) {
      assert.equal(r.kind, 'clean', 'queued job completed: ' + JSON.stringify(r).slice(0, 200));
      assert.equal(r.exitCode, 0);
    }
    const records = fs.readFileSync(log, 'utf8').trim().split('\n').map((line) => line.split(' '));
    assert.equal(records.length, 6, 'each job records a START and an END');
    let active = 0;
    let maxActive = 0;
    const started = new Set();
    const ended = new Set();
    for (const [kind, id] of records) {
      if (kind === 'START') { active += 1; started.add(id); }
      else { active -= 1; ended.add(id); }
      maxActive = Math.max(maxActive, active);
    }
    assert.ok(maxActive <= 2, 'at most 2 concurrent checks, observed ' + maxActive);
    assert.equal(maxActive, 2, 'two slots are actually used');
    assert.equal(started.size, 3);
    assert.equal(ended.size, 3);
    assert.equal(active, 0);
  } finally {
    for (const r of roots) removeDir(r);
    try { fs.unlinkSync(log); } catch (_) { /* ignore */ }
  }
});

test('GC05 / cancelAll: external signal abort and cancelAll settle cancelled checks and free their slots', async () => {
  const log = path.join(os.tmpdir(), 'jadeer-service-abort-' + process.pid + '-' + Date.now() + '.txt');
  const roots = [];
  try {
    const service = createToolkitService();
    const hangRoot = makeScriptRoot('H1', 'hang', log);
    const cleanRoot = makeScriptRoot('H2', 'clean', log);
    roots.push(hangRoot, cleanRoot);

    // external abort signal
    const ac = new AbortController();
    const p1 = service.diagnostics.runCheck({ uri: 'doc://abort', cliPath: NODE, rootPath: hangRoot, timeoutMs: 30000, signal: ac.signal });
    assert.ok(await waitFor(() => fs.existsSync(log) && fs.readFileSync(log, 'utf8').includes('START H1 ')), 'hanging job started');
    const t0 = Date.now();
    ac.abort();
    const r1 = await p1;
    assert.equal(r1.kind, 'spawn-error');
    assert.deepEqual(r1.diagnostics, []);
    assert.ok(Date.now() - t0 < 3000, 'external abort settled promptly');
    // slot freed → a subsequent check runs normally
    const r2 = await service.diagnostics.runCheck({ uri: 'doc://after-abort', cliPath: NODE, rootPath: cleanRoot, timeoutMs: 30000 });
    assert.equal(r2.kind, 'clean');

    // pre-aborted signal never starts a child
    fs.writeFileSync(log, '');
    const ac2 = new AbortController();
    ac2.abort();
    const r3 = await service.diagnostics.runCheck({ uri: 'doc://pre-aborted', cliPath: NODE, rootPath: hangRoot, timeoutMs: 30000, signal: ac2.signal });
    assert.equal(r3.kind, 'spawn-error');
    assert.equal(fs.readFileSync(log, 'utf8'), '', 'pre-aborted check did not spawn');

    // cancelAll aborts every in-flight check
    const countStarts = () => (fs.readFileSync(log, 'utf8').match(/START H1 /g) || []).length;
    const beforeStarts = countStarts();
    const p4 = service.diagnostics.runCheck({ uri: 'doc://c1', cliPath: NODE, rootPath: hangRoot, timeoutMs: 30000 });
    assert.ok(await waitFor(() => countStarts() > beforeStarts, 3000), 'cancelAll target started');
    const t1 = Date.now();
    service.diagnostics.cancelAll();
    const r4 = await p4;
    assert.equal(r4.kind, 'spawn-error');
    assert.ok(Date.now() - t1 < 3000, 'cancelAll settled the in-flight check promptly');
    assert.equal(fs.existsSync(log), true);
  } finally {
    for (const r of roots) removeDir(r);
    try { fs.unlinkSync(log); } catch (_) { /* ignore */ }
  }
});

test('diagnostics validate their result shape and dispose() cancels queued/in-flight checks', async () => {
  const log = path.join(os.tmpdir(), 'jadeer-service-dispose-' + process.pid + '-' + Date.now() + '.txt');
  const roots = [];
  try {
    const service = createToolkitService();
    const hangRoot = makeScriptRoot('D1', 'hang', log);
    const cleanRoot = makeScriptRoot('D2', 'hang', log);
    roots.push(hangRoot, cleanRoot);
    const p1 = service.diagnostics.runCheck({ uri: 'doc://d1', cliPath: NODE, rootPath: hangRoot, timeoutMs: 30000 });
    const p2 = service.diagnostics.runCheck({ uri: 'doc://d2', cliPath: NODE, rootPath: cleanRoot, timeoutMs: 30000 });
    assert.ok(await waitFor(() => fs.existsSync(log) && fs.readFileSync(log, 'utf8').includes('START D1 ') && fs.readFileSync(log, 'utf8').includes('START D2 ')), 'both jobs started');
    const t0 = Date.now();
    service.dispose();
    const [r1, r2] = await Promise.all([p1, p2]);
    assert.equal(r1.kind, 'spawn-error');
    assert.equal(r2.kind, 'spawn-error');
    assert.ok(Date.now() - t0 < 3000);
    // A runCheck call with no uri and no root still returns a CheckRunResult-like shape.
    const svc2 = createToolkitService();
    const r = await svc2.diagnostics.runCheck({ cliPath: path.join(os.tmpdir(), 'jadeer-missing-cli-test-' + process.pid) });
    assert.equal(typeof r.kind, 'string');
    assert.ok(Array.isArray(r.diagnostics));
    assert.equal(r.kind, 'tool-missing');
  } finally {
    for (const r of roots) removeDir(r);
    try { fs.unlinkSync(log); } catch (_) { /* ignore */ }
  }
});
