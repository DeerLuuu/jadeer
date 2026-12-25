'use strict';

// t4 — RESTART / lifecycle tests driven through the extension with a
// controllable in-process fake client (FakeLspClient): manual restart,
// crash → automatic restart budget, stable-window budget reset, rapid
// restarts, dispose/stop-while-starting and real-client initialize timeout.
// Contract §8.2, §10.7 (B06), §10.8 (R01–R09).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const path = require('path');

const {
  FAKE_SERVER_PATH, createHarness, makeTempDir, removeDir, sleep, waitFor
} = require('./lsp-helpers');

const TEXT = 'func main() -> void:\n    print(1)\n';

async function waitReady(h) {
  await waitFor(() => h.status() === 'Jadeer: LSP 就绪' || /\d+ 问题/.test(h.status()), 8000, 'LSP ready status');
}

function diagAt(code) {
  return { range: { start: { line: 0, character: 0 }, end: { line: 0, character: 3 } }, severity: 1, code, source: 'fake', message: 'm-' + code };
}

test('R03/R01 fake: manual restart stops the old client, clears diagnostics and resyncs; a crash rejects pending requests, clears diagnostics, auto-restarts and republishes', async () => {
  const dir = makeTempDir('jadeer-restart-');
  const h = createHarness({ fakePlan: ['manual', 'manual'], timings: { autoRestartDelayMs: 15 } });
  try {
    const { mock, clients } = h;
    await waitFor(() => clients.length === 1, 3000, 'initial fake client');
    const doc = mock.openDocument({ fsPath: path.join(dir, 'main.jde'), text: TEXT, version: 1 });
    mock.setActiveEditor(doc);
    const uri = doc.uri.toString();
    const c0 = clients[0];
    c0.resolveReady();
    await waitFor(() => c0.notificationsOf('textDocument/didOpen').length === 1, 3000, 'initial didOpen');
    await waitReady(h);

    c0.publish({ uri, version: 1, diagnostics: [diagAt('A')] });
    assert.deepEqual(mock.diagnosticsFor(doc).map((d) => d.code), ['A']);

    // ---- manual restart → old stopped, collection cleared, new server resynced ----
    await mock.executeCommand('jadeer.lsp.restart');
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'manual restart clears the old diagnostics immediately');
    await waitFor(() => clients.length === 2, 3000, 'new client after manual restart');
    assert.equal(c0.stopCalls, 1, 'old client stop() was called');
    const c1 = clients[1];
    assert.equal(c1.startCalls, 1);
    c1.resolveReady();
    await waitFor(() => c1.notificationsOf('textDocument/didOpen').length === 1, 3000, 'didOpen resync on the new client');
    assert.deepEqual(c1.notificationsOf('textDocument/didOpen')[0].params.textDocument, { uri, languageId: 'jadeer', version: 1, text: TEXT });
    await waitReady(h);
    assert.equal(h.mock.registered.completion.length, 1, 'no duplicate providers after restart');
    assert.equal(mock.diagnosticCollections.length, 1, 'no duplicate diagnostic collection after restart');
    c1.publish({ uri, version: 1, diagnostics: [diagAt('B')] });
    assert.deepEqual(mock.diagnosticsFor(doc).map((d) => d.code), ['B'], 'new server diagnostics replace the old generation');

    // ---- crash with a pending feature request ------------------------------
    c1.holdRequests = true;
    const pending = mock.provider('documentSymbol').provideDocumentSymbols(doc);
    assert.equal(typeof pending.then, 'function', 'LSP-backed provider returns a thenable');
    assert.equal(c1.held.length, 1, 'request reached the fake server and is pending');
    c1.crash({ code: 9, signal: null });
    const afterCrash = await pending;
    assert.deepEqual(afterCrash, [], 'pending provider resolves to the empty value after the client rejects it');
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'crash clears diagnostics immediately');
    assert.notEqual(h.status(), 'Jadeer: LSP 就绪');
    assert.equal(h.runCheckCalls, 0, 'crash/restart never falls back to legacy diagnostics');

    // ---- automatic restart (~15 ms) → new client → resync → new diagnostics ----
    await waitFor(() => clients.length === 3, 3000, 'automatic restart client');
    const c2 = clients[2];
    c2.resolveReady();
    await waitFor(() => c2.notificationsOf('textDocument/didOpen').length === 1, 3000, 'didOpen resync after auto-restart');
    await waitReady(h);
    c2.publish({ uri, version: 1, diagnostics: [diagAt('C')] });
    assert.deepEqual(mock.diagnosticsFor(doc).map((d) => d.code), ['C'], 'new diagnostics publish after the automatic restart');
    assert.equal(c0.stopCalls, 1, 'the crashed client is not stopped twice');
    assert.equal(c1.stopCalls, 0, 'crash is not an intentional stop');
    assert.equal(mock.diagnosticCollections.length, 1);
    assert.equal(h.infoDialogs, 0, 'a recoverable crash does not show a dialog');
  } finally {
    h.dispose();
    removeDir(dir);
    await sleep(40);
  }
});

test('R02 fake: 3 automatic restarts inside the window → failed (no infinite loop) → local fallback; manual restart resets the budget', async () => {
  const dir = makeTempDir('jadeer-budget-');
  const h = createHarness({
    fakePlan: ['ready', 'fail'],
    timings: { autoRestartDelayMs: 8, maxAutoRestarts: 3, stableWindowMs: 60000 }
  });
  try {
    const { mock, clients, service } = h;
    const doc = mock.openDocument({ fsPath: path.join(dir, 'main.jde'), text: TEXT, version: 1 });
    mock.setActiveEditor(doc);
    await waitFor(() => clients.length === 1, 3000, 'initial client');
    assert.equal(clients[0].state, 'ready', 'fakePlan ready → initial client auto-ready');
    await waitReady(h);

    clients[0].crash();
    await waitFor(() => h.status() === 'Jadeer: LSP 不可用', 5000, 'failed state after the restart budget is exhausted');
    assert.equal(clients.length, 4, 'initial client + exactly 3 automatic restart attempts');
    for (let i = 1; i <= 3; i += 1) {
      assert.equal(clients[i].startCalls, 1, 'automatic restart attempt #' + i + ' called start()');
      assert.equal(clients[i].state, 'stopped', 'a failed start is cleaned up with stop()');
    }
    assert.equal(h.infoDialogs, 1, 'one non-modal info hint when the budget is exhausted');
    assert.ok(h.textLogs().includes('budget exhausted'), 'the log explains the exhausted budget');
    assert.equal(mock.latestStatus().text, 'Jadeer: LSP 不可用');

    // No runaway restarts.
    await sleep(120);
    assert.equal(clients.length, 4, 'no further automatic restarts after failed');

    // Local fallback is active; diagnostics stay empty; legacy runCheck stays off.
    const localItems = mock.provider('completion').provideCompletionItems(doc, doc.positionAt(4));
    assert.ok(Array.isArray(localItems), 'failed state serves local completion synchronously');
    assert.ok(localItems.length > 0, 'local completion has candidates');
    assert.ok(Array.isArray(mock.provider('documentSymbol').provideDocumentSymbols(doc)));
    mock.changeDocument(doc, TEXT + '\n');
    mock.saveDocument(doc);
    await mock.executeCommand('jadeer.toolkit.checkNow');
    mock.fireDidChangeConfiguration();
    await sleep(80);
    assert.equal(h.runCheckCalls, 0, 'failed LSP mode never calls legacy runCheck');
    assert.deepEqual(mock.diagnosticsFor(doc), [], 'diagnostics stay empty in failed state');
    assert.equal(h.infoDialogs, 1, 'still only one info hint');

    // ---- manual restart resets the budget and tries again ------------------
    h.setFakePlan(['ready']);
    await mock.executeCommand('jadeer.lsp.restart');
    await waitFor(() => clients.length === 5, 3000, 'manual restart after failed');
    assert.equal(clients[4].state, 'ready');
    await waitReady(h);
    assert.equal(clients[4].notificationsOf('textDocument/didOpen').length, 1, 'manual restart resynced the open document');
    const lspItems = await mock.provider('documentSymbol').provideDocumentSymbols(doc);
    assert.equal(lspItems[0].name, 'outer', 'LSP results are back after the manual restart');
    assert.equal(h.infoDialogs, 1, 'the info hint is never repeated');

    // Budget was reset: the next crash gets 3 fresh automatic attempts again.
    h.setFakePlan(['fail']);
    clients[4].crash();
    await waitFor(() => h.status() === 'Jadeer: LSP 不可用', 5000, 'failed again after the reset budget');
    assert.equal(clients.length, 8, 'manual restart reset the budget: 3 more automatic attempts are allowed');
    assert.equal(h.infoDialogs, 1, 'no second dialog');
    assert.equal(h.runCheckCalls, 0);
  } finally {
    h.dispose();
    removeDir(dir);
    await sleep(40);
  }
});

test('R09 fake: staying ready for the stable window restores the automatic-restart budget', async () => {
  const dir = makeTempDir('jadeer-stable-');
  const h = createHarness({
    fakePlan: ['ready', 'fail', 'fail', 'ready'],
    timings: { autoRestartDelayMs: 5, maxAutoRestarts: 3, stableWindowMs: 80 }
  });
  try {
    const { mock, clients } = h;
    const doc = mock.openDocument({ fsPath: path.join(dir, 'main.jde'), text: TEXT, version: 1 });
    mock.setActiveEditor(doc);
    await waitFor(() => clients.length === 1, 3000, 'initial client');
    await waitReady(h);

    // One crash + two failed restarts + one successful restart consumes the
    // whole budget (times array length 3) but the server becomes ready again.
    clients[0].crash();
    await waitFor(() => clients.length === 4, 5000, 'three automatic restart attempts');
    await waitReady(h);
    assert.equal(clients[1].state, 'stopped', 'failed restart attempt cleaned up');
    assert.equal(clients[2].state, 'stopped', 'failed restart attempt cleaned up');
    assert.equal(clients[3].state, 'ready');

    // Stay ready for longer than the stable window: the budget is restored.
    await sleep(160);
    clients[3].crash();
    await waitFor(() => clients.length === 5, 3000, 'a new automatic restart after the stable window reset the budget');
    await waitReady(h);
    assert.equal(clients[4].state, 'ready', 'the server is ready again after the reset');
    assert.equal(h.status(), 'Jadeer: LSP 就绪');
  } finally {
    h.dispose();
    removeDir(dir);
    await sleep(40);
  }
});

test('R07/R05/R08 fake: rapid manual restarts collapse into one final launch (≤1 client alive), dispose stops once and is idempotent, stopping while starting is clean', async () => {
  const dir = makeTempDir('jadeer-rapid-');
  const h = createHarness({ fakePlan: ['manual'], timings: { autoRestartDelayMs: 10 } });
  try {
    const { mock, clients } = h;
    await waitFor(() => clients.length === 1, 3000, 'initial client');
    const c0 = clients[0];
    c0.stopDelayMs = 15; // slow stop: makes overlapping restarts possible if not serialized
    const doc = mock.openDocument({ fsPath: path.join(dir, 'main.jde'), text: TEXT, version: 1 });
    mock.setActiveEditor(doc);

    await mock.executeCommand('jadeer.lsp.restart');
    await mock.executeCommand('jadeer.lsp.restart');
    await mock.executeCommand('jadeer.lsp.restart');
    await sleep(150);
    assert.equal(clients.length, 2, 'three rapid restarts collapse into one final launch');
    assert.equal(c0.stopCalls, 1, 'the old client is stopped exactly once');
    assert.equal(h.maxConcurrentClients, 1, 'never more than one starting/ready/idle client at a time');
    const c1 = clients[1];
    c1.resolveReady();
    await waitFor(() => c1.notificationsOf('textDocument/didOpen').length === 1, 3000, 'didOpen on the final client');
    await waitReady(h);
    assert.equal(c1.stopCalls, 0);

    // dispose: stop initiated synchronously, only once even if called repeatedly.
    h.dispose();
    assert.equal(c1.stopCalls, 1, 'dispose() initiated stop() synchronously');
    h.dispose();
    for (const d of h.result.subscriptions) { try { d.dispose(); } catch (_) { /* ignore */ } }
    assert.equal(c1.stopCalls, 1, 'dispose is idempotent');
    assert.equal(c1.notificationsOf('textDocument/didOpen').length, 1, 'no notifications after dispose');

    // ---- R08: dispose while initialize is still pending ---------------------
    const h2 = createHarness({ fakePlan: ['manual'] });
    try {
      await waitFor(() => h2.clients.length === 1, 3000, 'pending client');
      const p = h2.clients[0];
      h2.dispose();
      assert.equal(p.stopCalls, 1, 'stop while starting kills the candidate immediately');
      // A late rejection from the aborted initialize must be ignored silently.
      p.rejectStart(new Error('late failure after dispose'));
      await sleep(60);
      assert.equal(h2.clients.length, 1, 'no restart after dispose');
      assert.equal(h2.infoDialogs, 0, 'no dialog after a disposed start');
    } finally {
      h2.dispose();
    }

    // ---- disable while the start is still pending ---------------------------
    const h3 = createHarness({ fakePlan: ['manual'] });
    try {
      await waitFor(() => h3.clients.length === 1, 3000, 'pending client');
      const p = h3.clients[0];
      h3.setLsp({ enabled: false });
      h3.fireConfigurationChange();
      assert.equal(p.stopCalls, 1, 'disabling LSP stops the starting candidate');
      p.resolveReady(); // late success must be ignored (generation changed)
      await sleep(60);
      assert.equal(h3.clients.length, 1, 'no client is started while disabled');
      assert.notEqual(h3.status(), 'Jadeer: LSP 就绪');
      // and a disabled-mode restart command only logs, never starts a server
      await h3.mock.executeCommand('jadeer.lsp.restart');
      await sleep(30);
      assert.equal(h3.clients.length, 1, 'jadeer.lsp.restart is a no-op while disabled');
      assert.ok(h3.textLogs().includes('ignored: jadeer.lsp.enabled is false'));
    } finally {
      h3.dispose();
    }
  } finally {
    h.dispose();
    removeDir(dir);
    await sleep(40);
  }
});

test('B06 extension: a server that never answers initialize → both candidates time out → failed fallback, one hint, no legacy checks', async () => {
  const savedMode = process.env.JADEER_LSP_FAKE_MODE;
  const savedLog = process.env.JADEER_LSP_FAKE_LOG;
  process.env.JADEER_LSP_FAKE_MODE = 'silent';
  delete process.env.JADEER_LSP_FAKE_LOG;
  const h = createHarness({
    lsp: { serverPath: FAKE_SERVER_PATH, enableDiagnostics: true },
    timings: { initializeTimeoutMs: 150, autoRestartDelayMs: 10 },
    toolkit: { enableDiagnostics: true, debounceMs: 0 }
  });
  try {
    const { mock } = h;
    const doc = mock.openDocument({ fsPath: path.join(makeTempDir('jadeer-timeout-'), 'main.jde'), text: TEXT });
    mock.setActiveEditor(doc);
    await waitFor(() => h.status() === 'Jadeer: LSP 不可用', 5000, 'failed state after initialize timeouts');
    const logs = h.textLogs();
    assert.ok(logs.includes('timed out'), 'the timeout is logged: ' + logs.slice(-2000));
    assert.ok(logs.includes('no usable Node.js') || logs.includes('failed to start'), 'a descriptive start failure is logged');
    assert.equal(h.infoDialogs, 1, 'one non-modal info hint');
    assert.equal(h.errorDialogs, 0, 'no modal error dialogs');
    // local fallback + no legacy diagnostics
    assert.ok(Array.isArray(mock.provider('completion').provideCompletionItems(doc, doc.positionAt(4))));
    mock.changeDocument(doc, TEXT + '\n');
    mock.saveDocument(doc);
    await mock.executeCommand('jadeer.toolkit.checkNow');
    await sleep(80);
    assert.equal(h.runCheckCalls, 0);
    assert.deepEqual(mock.diagnosticsFor(doc), []);
  } finally {
    h.dispose();
    await sleep(60);
    if (savedMode === undefined) delete process.env.JADEER_LSP_FAKE_MODE; else process.env.JADEER_LSP_FAKE_MODE = savedMode;
    if (savedLog === undefined) delete process.env.JADEER_LSP_FAKE_LOG; else process.env.JADEER_LSP_FAKE_LOG = savedLog;
  }
});
