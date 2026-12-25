'use strict';

// t4 — BOOT/RESTART client-side tests for the embedded minimal LSP client
// (lsp/client.js) plus real-server round trips. Contract §2.4, §8.2, §8.8,
// §8.9, §10.7 (B03–B10), §10.8 (client side).

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const path = require('path');
const childProcess = require('child_process');

const {
  ROOT, SERVER_PATH, FAKE_SERVER_PATH, makeTempDir, removeDir, sleep, waitFor
} = require('./lsp-helpers');
const { createLspClient, buildNodeCandidates } = require('../../lsp/client');

function initParams(overrides) {
  return Object.assign({
    processId: process.pid,
    clientInfo: { name: 'jadeer-t4-test', version: '0.11.0' },
    rootUri: null,
    workspaceFolders: null,
    capabilities: { general: { positionEncodings: ['utf-16'] } },
    initializationOptions: {
      cliPath: 'jadeer-does-not-exist',
      enableDiagnostics: false,
      diagnosticDebounceMs: 300,
      checkTimeoutMs: 10000,
      maxDocumentChars: 400000
    }
  }, overrides || {});
}

/** Run fn while the fake fixture server sees the given mode / log file. */
async function withFakeEnv(mode, logFile, fn) {
  const savedMode = process.env.JADEER_LSP_FAKE_MODE;
  const savedLog = process.env.JADEER_LSP_FAKE_LOG;
  process.env.JADEER_LSP_FAKE_MODE = mode;
  if (logFile) process.env.JADEER_LSP_FAKE_LOG = logFile;
  else delete process.env.JADEER_LSP_FAKE_LOG;
  try {
    return await fn();
  } finally {
    if (savedMode === undefined) delete process.env.JADEER_LSP_FAKE_MODE;
    else process.env.JADEER_LSP_FAKE_MODE = savedMode;
    if (savedLog === undefined) delete process.env.JADEER_LSP_FAKE_LOG;
    else process.env.JADEER_LSP_FAKE_LOG = savedLog;
  }
}

function readRecords(logFile) {
  let text = '';
  try { text = fs.readFileSync(logFile, 'utf8'); } catch (_) { return []; }
  const out = [];
  for (const line of text.split('\n')) {
    if (!line.trim()) continue;
    try { out.push(JSON.parse(line)); } catch (_) { /* partial line while the server is writing */ }
  }
  return out;
}

function messagesOf(records) {
  return records.filter((r) => r.type === 'message');
}

function makeClient(options) {
  return createLspClient(Object.assign({
    serverPath: SERVER_PATH,
    cwd: ROOT,
    initializeParams: initParams(),
    log: () => {}
  }, options || {}));
}

function realServerOptions(overrides) {
  return Object.assign({
    serverPath: SERVER_PATH,
    cwd: ROOT,
    initializeParams: initParams(),
    log: () => {}
  }, overrides || {});
}

// --------------------------------------------------------------------- BOOT

test('buildNodeCandidates: explicit nodePath is the only candidate; empty tries process.execPath+ELECTRON_RUN_AS_NODE then PATH node', () => {
  const explicit = buildNodeCandidates('C:/Program Files/Node JS/node.exe', { PATH: 'x' });
  assert.equal(explicit.length, 1);
  assert.equal(explicit[0].command, 'C:/Program Files/Node JS/node.exe');
  assert.equal(explicit[0].env.ELECTRON_RUN_AS_NODE, undefined, 'explicit nodePath env is not modified');

  const auto = buildNodeCandidates('', { PATH: 'x', ELECTRON_RUN_AS_NODE: undefined });
  assert.equal(auto.length, 2);
  assert.equal(auto[0].command, process.execPath);
  assert.equal(auto[0].env.ELECTRON_RUN_AS_NODE, '1');
  assert.equal(auto[1].command, 'node');
  assert.notEqual(auto[1].env.ELECTRON_RUN_AS_NODE, '1');
  assert.equal(auto[1].env.PATH, 'x', 'base env entries are inherited');

  const whitespace = buildNodeCandidates('   ', {});
  assert.equal(whitespace[0].command, process.execPath, 'blank nodePath counts as empty');
});

test('B03 real server: spawn arguments/options are frozen; initialize result is the frozen capability set; requests work; stop kills the process', async () => {
  const spawnCalls = [];
  let child = null;
  const spawnImpl = (command, args, options) => {
    const c = childProcess.spawn(command, args, options);
    spawnCalls.push({ command, args, options, child: c });
    child = c;
    return c;
  };
  const logs = [];
  const client = makeClient({ spawnImpl, log: (level, msg) => logs.push(level + ': ' + msg) });
  try {
    assert.equal(client.getState(), 'idle');
    await assert.rejects(() => client.request('textDocument/documentSymbol', { textDocument: { uri: 'file:///a.jde' } }),
      (err) => err.code === 'LSP_NOT_READY');
    assert.equal(client.notify('textDocument/didOpen', {}), false, 'notify is refused before ready');

    const result = await client.start();
    assert.equal(client.getState(), 'ready');
    assert.equal(client.isReady(), true);
    assert.equal(result.serverInfo.name, 'jadeer-lsp');
    assert.equal(result.serverInfo.version, '1.0.0');
    assert.deepEqual(result.capabilities, {
      positionEncoding: 'utf-16',
      textDocumentSync: { openClose: true, change: 1, save: { includeText: false } },
      completionProvider: { triggerCharacters: ['.', '@'], resolveProvider: false },
      hoverProvider: true,
      definitionProvider: true,
      documentSymbolProvider: true,
      foldingRangeProvider: true
    });

    assert.equal(spawnCalls.length, 1, 'candidate A (process.execPath) succeeds, no fallback');
    const call = spawnCalls[0];
    assert.equal(call.command, process.execPath);
    assert.deepEqual(call.args, [SERVER_PATH, '--stdio']);
    assert.equal(call.options.cwd, ROOT);
    assert.equal(call.options.windowsHide, true);
    assert.equal(call.options.shell, false);
    assert.deepEqual(call.options.stdio, ['pipe', 'pipe', 'pipe']);
    assert.equal(call.options.env.ELECTRON_RUN_AS_NODE, '1');
    assert.ok(typeof call.child.pid === 'number' && call.child.pid > 0);

    const uri = 'file:///S:/jadeer-t4-nonexistent/roundtrip.jde';
    const text = 'func helper() -> int:\n    return 1\n\nfunc main() -> void:\n    print(helper())\n';
    assert.equal(client.notify('textDocument/didOpen', {
      textDocument: { uri, languageId: 'jadeer', version: 1, text }
    }), true);

    const symbols = await client.request('textDocument/documentSymbol', { textDocument: { uri } });
    assert.ok(Array.isArray(symbols));
    assert.deepEqual(symbols.map((s) => s.name), ['helper', 'main']);
    assert.equal(symbols[0].kind, 12, 'server emits standard LSP SymbolKind.Function = 12');

    const hover = await client.request('textDocument/hover', { textDocument: { uri }, position: { line: 4, character: 11 } });
    assert.ok(hover && hover.contents && typeof hover.contents.value === 'string');
    assert.ok(hover.contents.value.includes('helper'));

    const completion = await client.request('textDocument/completion', { textDocument: { uri }, position: { line: 4, character: 10 } });
    assert.ok(Array.isArray(completion) && completion.length > 0);

    // Absent document → empty result, not an error.
    assert.deepEqual(await client.request('textDocument/documentSymbol', { textDocument: { uri: 'file:///nope.jde' } }), []);

    // The real server answers an unknown method with a JSON-RPC error.
    let unknownError = null;
    try { await client.request('textDocument/formatting', { textDocument: { uri } }); } catch (err) { unknownError = err; }
    assert.ok(unknownError, 'formatting is not part of LSP v1');
    assert.equal(unknownError.code, -32601);
    assert.equal(client.getState(), 'ready', 'a JSON-RPC error keeps the connection alive');

    const exited = new Promise((resolve) => call.child.once('exit', (code, signal) => resolve({ code, signal })));
    await client.stop();
    const info = await exited;
    assert.equal(info.code, 0, 'graceful shutdown → exit yields exit code 0');
    assert.equal(client.getState(), 'stopped');
    assert.equal(call.child.exitCode, 0);
    await assert.rejects(() => client.request('textDocument/hover', { textDocument: { uri }, position: { line: 0, character: 0 } }),
      (err) => err.code === 'LSP_NOT_READY');
    await client.stop();
    assert.equal(client.getState(), 'stopped', 'stop is idempotent');
  } finally {
    client.kill();
  }
});

test('B07 fake server: initialize → initialized → didOpen order and diagnostics callback', async () => {
  const dir = makeTempDir('jadeer-lsp-client-');
  const logFile = path.join(dir, 'record.jsonl');
  try {
    await withFakeEnv('stderr', logFile, async () => {
      const logs = [];
      const diagnostics = [];
      const client = makeClient({
        serverPath: FAKE_SERVER_PATH,
        nodePath: process.execPath, // explicit: exactly one candidate
        initializeParams: initParams({ initializationOptions: { cliPath: 'x', enableDiagnostics: true, diagnosticDebounceMs: 300, checkTimeoutMs: 10000, maxDocumentChars: 400000 } }),
        log: (level, msg) => logs.push(level + ': ' + msg),
        onDiagnostics: (p) => diagnostics.push(p)
      });
      try {
        await client.start();
        const uri = 'file:///S:/jadeer-t4-nonexistent/fake.jde';
        assert.equal(client.notify('textDocument/didOpen', { textDocument: { uri, languageId: 'jadeer', version: 3, text: 'func main() -> void:\n    pass\n' } }), true);
        await waitFor(() => diagnostics.length > 0, 3000, 'publishDiagnostics from the fake server');
        assert.equal(diagnostics[0].uri, uri);
        assert.equal(diagnostics[0].version, 3);
        assert.equal(diagnostics[0].diagnostics[0].code, 'FakeWarn');
        assert.equal(diagnostics[0].diagnostics[0].severity, 2);
        assert.deepEqual(Object.keys(diagnostics[0].diagnostics[0]).sort(), ['code', 'data', 'message', 'range', 'severity', 'source']);

        const symbols = await client.request('textDocument/documentSymbol', { textDocument: { uri } });
        assert.equal(symbols[0].name, 'outer');
        assert.equal(symbols[0].children[0].name, 'inner');
        const folding = await client.request('textDocument/foldingRange', { textDocument: { uri } });
        assert.deepEqual(folding.map((r) => r.kind || null), [null, 'comment', 'imports']);

        // stderr lines are forwarded line-by-line to the logger.
        await waitFor(() => logs.some((l) => l.includes('fake-server stderr line one')), 2000, 'first stderr line');
        assert.ok(logs.some((l) => l.includes('second stderr line')));
        assert.ok(logs.every((l) => l.startsWith('info: ')), 'stderr is forwarded as info logs');

        await client.stop();

        const msgs = messagesOf(readRecords(logFile));
        const methods = msgs.map((m) => m.method);
        assert.deepEqual(methods.slice(0, 3), ['initialize', 'initialized', 'textDocument/didOpen']);
        assert.equal(msgs[0].params.initializationOptions.enableDiagnostics, true);
        assert.equal(msgs[0].params.clientInfo.name, 'jadeer-t4-test');
        assert.deepEqual(msgs[0].params.capabilities.general.positionEncodings, ['utf-16']);
        assert.deepEqual(methods.slice(-2), ['shutdown', 'exit'], 'shutdown must be sent before exit');
        const exitRecord = readRecords(logFile).find((r) => r.type === 'exit');
        assert.ok(exitRecord, 'server received exit');
      } finally {
        await client.stop().catch(() => {});
        client.kill();
      }
    });
  } finally {
    removeDir(dir);
  }
});

// --------------------------------------------------------------- COMAPT / boot

test('B04 client: explicit invalid nodePath is the ONLY candidate and fails with a hint; auto candidate A failure falls back to PATH node', async () => {
  // Explicit invalid nodePath → no fallback to PATH node.
  {
    const missing = path.join(makeTempDir('jadeer-node-missing-'), 'no-such-node.exe');
    const calls = [];
    const client = makeClient({
      nodePath: missing,
      spawnImpl: (command, args, options) => {
        calls.push({ command, args, options });
        return childProcess.spawn(command, args, options);
      }
    });
    let error = null;
    try { await client.start(); } catch (err) { error = err; }
    assert.ok(error, 'start must fail when nodePath is invalid');
    assert.equal(client.getState(), 'failed');
    assert.equal(calls.length, 1, 'no second candidate is tried when nodePath is explicit');
    assert.equal(calls[0].command, missing);
    assert.ok(error.message.includes(missing), 'error names the path: ' + error.message);
    assert.ok(error.message.includes('jadeer.lsp.nodePath'), 'error mentions the setting');
    assert.ok(error.message.includes('Node.js'));
    await client.stop();
    removeDir(path.dirname(missing));
  }

  // Auto: candidate A fails to spawn → candidate B ("node" on PATH) is used.
  {
    const calls = [];
    const bogusA = path.join(makeTempDir('jadeer-node-bogus-a-'), 'not-node.exe');
    const spawnImpl = (command, args, options) => {
      calls.push({ command, args, env: options.env });
      if (command === process.execPath) {
        // Simulate candidate A being unusable (e.g. an Electron binary that is not node).
        return childProcess.spawn(bogusA, args, options);
      }
      return childProcess.spawn(command, args, options);
    };
    const client = makeClient({ spawnImpl, initializeParams: initParams() });
    try {
      await client.start();
      assert.equal(client.getState(), 'ready');
      assert.equal(calls.length, 2, 'both candidates are attempted');
      assert.equal(calls[0].command, process.execPath);
      assert.equal(calls[0].env.ELECTRON_RUN_AS_NODE, '1');
      assert.equal(calls[1].command, 'node');
      assert.notEqual(calls[1].env.ELECTRON_RUN_AS_NODE, '1');
    } finally {
      await client.stop().catch(() => {});
      client.kill();
      removeDir(path.dirname(bogusA));
    }
  }
});

test('B05/B09 client: spawnImpl throwing synchronously rejects start cleanly (no unhandled throw)', async () => {
  const client = makeClient({
    nodePath: process.execPath,
    spawnImpl: () => { throw new Error('simulated spawn failure (no child_process in this host)'); }
  });
  let error = null;
  try { await client.start(); } catch (err) { error = err; }
  assert.ok(error, 'start rejects');
  assert.ok(error.message.includes('simulated spawn failure'));
  assert.equal(client.getState(), 'failed');
  await client.stop();
});

test('B06 client: initialize timeout kills the silent candidate; both candidates time out and start rejects', async () => {
  const dir = makeTempDir('jadeer-lsp-silent-');
  const logFile = path.join(dir, 'record.jsonl');
  try {
    await withFakeEnv('silent', logFile, async () => {
      let spawned = 0;
      const pids = [];
      const client = makeClient({
        serverPath: FAKE_SERVER_PATH,
        initializeTimeoutMs: 180,
        spawnImpl: (command, args, options) => {
          spawned += 1;
          const c = childProcess.spawn(command, args, options);
          pids.push(c.pid);
          return c;
        }
      });
      const startedAt = Date.now();
      let error = null;
      try { await client.start(); } catch (err) { error = err; }
      const elapsed = Date.now() - startedAt;
      assert.ok(error, 'start must reject after the initialize timeout');
      assert.equal(client.getState(), 'failed');
      assert.equal(spawned, 2, 'both automatic candidates are tried once');
      assert.ok(elapsed >= 300, 'waited for both initialize timeouts (' + elapsed + ' ms)');
      assert.ok(elapsed < 5000, 'no hang: bounded by the short injected timeout (' + elapsed + ' ms)');
      assert.ok(/timed out/.test(error.message), 'error mentions the timeout: ' + error.message);
      assert.ok(error.message.includes('no usable Node.js') && error.message.includes('jadeer.lsp.nodePath'));
      assert.equal(error.failures.length, 2);
      // Both silent processes were killed: wait until neither PID is alive.
      for (const pid of pids) {
        await waitFor(() => {
          try { process.kill(pid, 0); return false; } catch (_) { return true; }
        }, 3000, 'silent server pid ' + pid + ' to exit');
      }
      await client.stop();
    });
  } finally {
    removeDir(dir);
  }
});

test('B10 client: a candidate that exits before initialize fails and the next one is tried (both fail → descriptive rejection)', async () => {
  const dir = makeTempDir('jadeer-lsp-exit-');
  try {
    await withFakeEnv('exit-immediately', null, async () => {
      const calls = [];
      const client = makeClient({
        serverPath: FAKE_SERVER_PATH,
        spawnImpl: (command, args, options) => {
          calls.push(command);
          return childProcess.spawn(command, args, options);
        }
      });
      let error = null;
      try { await client.start(); } catch (err) { error = err; }
      assert.ok(error, 'start rejects when every candidate exits immediately');
      assert.equal(client.getState(), 'failed');
      assert.equal(calls.length, 2, 'candidate A then candidate B');
      assert.ok(error.message.includes('exited before initialize'));
      assert.ok(error.failures.length === 2 && error.failures.every((f) => /exited before initialize/.test(f.message)));
      await client.stop();
    });
  } finally {
    removeDir(dir);
  }
});

test('stderr/stdout separation and real-server invalid-arg handling belong to the server; client never throws on a late/unknown response', async () => {
  const dir = makeTempDir('jadeer-lsp-slow-');
  const logFile = path.join(dir, 'record.jsonl');
  try {
    await withFakeEnv('slow', logFile, async () => {
      const logs = [];
      const client = makeClient({
        serverPath: FAKE_SERVER_PATH,
        nodePath: process.execPath,
        log: (level, msg) => logs.push(level + ': ' + msg)
      });
      try {
        await client.start();
        const uri = 'file:///S:/jadeer-t4-nonexistent/slow.jde';
        client.notify('textDocument/didOpen', { textDocument: { uri, languageId: 'jadeer', version: 1, text: 'func main() -> void:\n    pass\n' } });

        // --- cancellation via a VS Code-like CancellationToken -----------------
        let cancelCallback = null;
        let disposed = false;
        const token = {
          isCancellationRequested: false,
          onCancellationRequested(fn) { cancelCallback = fn; return { dispose() { disposed = true; } }; }
        };
        const pending = client.request('textDocument/hover', { textDocument: { uri }, position: { line: 1, character: 4 } }, { token });
        assert.equal(typeof cancelCallback, 'function', 'client subscribes to the cancellation token');
        token.isCancellationRequested = true;
        cancelCallback();
        let cancelled = null;
        try { await pending; } catch (err) { cancelled = err; }
        assert.ok(cancelled, 'a cancelled request rejects');
        assert.equal(cancelled.code, -32800);
        assert.equal(cancelled.cancelled, true);
        await waitFor(() => messagesOf(readRecords(logFile)).some((m) => m.method === '$/cancelRequest'), 3000, '$/cancelRequest to reach the server');
        const cancelMessage = messagesOf(readRecords(logFile)).find((m) => m.method === '$/cancelRequest');
        assert.equal(typeof cancelMessage.params.id, 'number');
        assert.equal(disposed, true, 'cancellation listener is disposed after settling');

        // A late response for the cancelled id is ignored (not resolved twice).
        await waitFor(() => logs.some((l) => l.includes('unknown or cancelled request id')), 4000, 'late response to be ignored');
        assert.equal(client.getState(), 'ready', 'the connection is still usable after a cancellation');

        // --- cancellation via AbortSignal -------------------------------------
        const controller = new AbortController();
        const viaSignal = client.request('textDocument/documentSymbol', { textDocument: { uri } }, { signal: controller.signal });
        controller.abort();
        await assert.rejects(() => viaSignal, (err) => err.code === -32800);

        // --- pre-aborted token: nothing is sent, rejects immediately -----------
        const pre = client.request('textDocument/completion', { textDocument: { uri }, position: { line: 0, character: 0 } }, { token: { isCancellationRequested: true } });
        await assert.rejects(() => pre, (err) => err.code === -32800);

        // A normal request still resolves after all that.
        const symbols = await client.request('textDocument/documentSymbol', { textDocument: { uri } });
        assert.equal(symbols[0].name, 'outer');
      } finally {
        await client.stop().catch(() => {});
        client.kill();
      }
    });
  } finally {
    removeDir(dir);
  }
});

test('R01 client: a crash after ready rejects pending requests and invokes onExit exactly once; stop afterwards is safe', async () => {
  const dir = makeTempDir('jadeer-lsp-crash-');
  const logFile = path.join(dir, 'record.jsonl');
  try {
    await withFakeEnv('crash-after-ready', logFile, async () => {
      const exits = [];
      const logs = [];
      const client = makeClient({
        serverPath: FAKE_SERVER_PATH,
        nodePath: process.execPath,
        log: (level, msg) => logs.push(level + ': ' + msg),
        onExit: (info) => exits.push(info)
      });
      try {
        await client.start();
        const uri = 'file:///S:/jadeer-t4-nonexistent/crash.jde';
        client.notify('textDocument/didOpen', { textDocument: { uri, languageId: 'jadeer', version: 1, text: 'func main() -> void:\n    pass\n' } });
        const pending = client.request('textDocument/hover', { textDocument: { uri }, position: { line: 0, character: 0 } });
        const pendingError = pending.then(() => ({ resolved: true }), (err) => err);
        await waitFor(() => exits.length === 1, 4000, 'onExit for the crashed server');
        const err = await pendingError;
        assert.ok(!err.resolved, 'pending request must reject');
        assert.equal(err.code, 'LSP_SERVER_EXITED');
        assert.equal(exits.length, 1);
        assert.equal(exits[0].code, 3);
        await sleep(60);
        assert.equal(exits.length, 1, 'onExit is called exactly once');
        assert.equal(client.getState(), 'exited');
        await client.stop();
        assert.equal(client.getState(), 'stopped');
        assert.equal(exits.length, 1, 'stop after a crash does not fire onExit again');
      } finally {
        await client.stop().catch(() => {});
        client.kill();
      }
    });
  } finally {
    removeDir(dir);
  }
});

test('client module never requires vscode and never introduces third-party dependencies', () => {
  const source = fs.readFileSync(path.join(ROOT, 'lsp', 'client.js'), 'utf8');
  assert.ok(!/require\s*\(\s*['"]vscode['"]\s*\)/.test(source), 'lsp/client.js must not require vscode');
  assert.ok(!/vscode-languageclient/.test(source));
  const requires = Array.from(source.matchAll(/require\s*\(\s*['"]([^'"]+)['"]\s*\)/g)).map((m) => m[1]);
  for (const r of requires) {
    assert.ok(r.startsWith('./') || ['child_process', 'path', 'fs', 'url', 'util', 'events', 'os'].includes(r), 'unexpected require in lsp/client.js: ' + r);
  }
  const pkg = JSON.parse(fs.readFileSync(path.join(ROOT, 'package.json'), 'utf8'));
  assert.equal(pkg.dependencies, undefined);
  assert.equal(pkg.devDependencies, undefined);
  assert.ok(!JSON.stringify(pkg).includes('vscode-languageclient'), 'manifest never references vscode-languageclient');
  const extensionSource = fs.readFileSync(path.join(ROOT, 'extension.js'), 'utf8');
  assert.ok(!extensionSource.includes('vscode-languageclient'), 'extension.js never requires vscode-languageclient');
  const clientRequires = Array.from(extensionSource.matchAll(/require\s*\(\s*['"]([^'"]+)['"]\s*\)/g)).map((m) => m[1]);
  for (const r of clientRequires) {
    assert.ok(!/languageclient/.test(r), 'extension.js must not require a language client library, got ' + r);
  }
  const allLsp = fs.readdirSync(path.join(ROOT, 'lsp')).filter((f) => f.endsWith('.js'));
  for (const f of allLsp) {
    const text = fs.readFileSync(path.join(ROOT, 'lsp', f), 'utf8');
    assert.ok(!/require\s*\(\s*['"]vscode-languageclient['"]\s*\)/.test(text), f + ' must not require vscode-languageclient');
  }
});
