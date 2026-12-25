'use strict';

// LSP-A (protocol/lifecycle/framing) and server-side LSP-N tests (§10.1,
// §10.3) through createServer() with real streams and the real frame codec.
// Diagnostics are disabled in these tests. Since t3, open documents are
// served by the real feature handlers (lsp/features.js); unopened/closed/
// oversize documents short-circuit to the empty shapes, and fault tests
// inject their own handler tables.

const test = require('node:test');
const assert = require('node:assert/strict');
const { spawn } = require('node:child_process');
const path = require('node:path');

const { startInProcess, delay, encodeFrame } = require('./helpers/harness');
const { createPeer, strictParseFrames } = require('./helpers/peer');
const { createFakeCli } = require('./helpers/fakeCli');
const { REPO_ROOT } = require('./helpers/tmp');
const { ERROR_CODES } = require('../jsonrpc');

const DOC_URI = process.platform === 'win32' ? 'file:///C:/virtual/protocol-test.jde' : 'file:///virtual/protocol-test.jde';
const DOC_TEXT = 'func main() -> void:\n    print("hi")\n';

function virtualUri(name) {
  return (process.platform === 'win32' ? 'file:///C:/virtual/' : 'file:///virtual/') + name;
}
const FEATURES = [
  ['textDocument/completion', []],
  ['textDocument/hover', null],
  ['textDocument/definition', null],
  ['textDocument/documentSymbol', []],
  ['textDocument/foldingRange', []]
];

function hasOwn(obj, key) {
  return Object.prototype.hasOwnProperty.call(obj, key);
}

function isResponse(msg) {
  return hasOwn(msg, 'result') || hasOwn(msg, 'error');
}

function featureParams(method, uri, extra) {
  const params = { textDocument: { uri: uri || DOC_URI } };
  if (method === 'textDocument/completion' || method === 'textDocument/hover' || method === 'textDocument/definition') {
    params.position = { line: 0, character: 0 };
  }
  return Object.assign(params, extra || {});
}

async function init(api, options) {
  const res = await api.initialize(Object.assign({ enableDiagnostics: false }, options || {}));
  assert.ok(isResponse(res));
  assert.equal(hasOwn(res, 'result'), true, 'initialize must succeed: ' + JSON.stringify(res));
  return res;
}

async function shutdownAndExit(api) {
  const r = await api.request('shutdown');
  assert.equal(hasOwn(r, 'result'), true);
  assert.equal(r.result, null);
  api.notify('exit');
  return api.waitExit(5000);
}

function startRealServer(extraArgs) {
  const child = spawn(process.execPath, [path.join(REPO_ROOT, 'lsp', 'server.js')].concat(extraArgs || ['--stdio']), {
    stdio: ['pipe', 'pipe', 'pipe'],
    windowsHide: true
  });
  const peer = createPeer(child.stdout, child.stdin);
  let stderrText = '';
  child.stderr.on('data', (d) => { stderrText += d.toString('utf8'); });
  const exitPromise = new Promise((resolve) => child.on('close', (code, signal) => resolve({ code, signal })));
  return { child, peer, exitPromise, stderr: () => stderrText };
}

// --------------------------------------------------------------------- LSP-A

test('A01 initialize: frozen capabilities, serverInfo, id echo, no excluded providers', async () => {
  const api = startInProcess();
  try {
    const res = await api.initialize({ enableDiagnostics: false, cliPath: 'jadeer' }, {
      clientInfo: { name: '测试客户端 😀' },
      rootUri: null,
      workspaceFolders: null,
      trace: 'off'
    });
    assert.equal(res.jsonrpc, '2.0');
    assert.equal(res.id, 1);
    assert.equal(hasOwn(res, 'error'), false);
    assert.deepEqual(res.result.serverInfo, { name: 'jadeer-lsp', version: '1.0.0' });
    assert.deepEqual(res.result.capabilities, {
      positionEncoding: 'utf-16',
      textDocumentSync: { openClose: true, change: 1, save: { includeText: false } },
      completionProvider: { triggerCharacters: ['.', '@'], resolveProvider: false },
      hoverProvider: true,
      definitionProvider: true,
      documentSymbolProvider: true,
      foldingRangeProvider: true
    });
    assert.deepEqual(Object.keys(res.result).sort(), ['capabilities', 'serverInfo']);
    for (const forbidden of [
      'workspace', 'executeCommandProvider', 'semanticTokensProvider', 'codeActionProvider',
      'diagnosticProvider', 'renameProvider', 'referencesProvider', 'documentFormattingProvider',
      'documentRangeFormattingProvider', 'rangeFormattingProvider', 'signatureHelpProvider',
      'documentHighlightProvider', 'inlayHintProvider', 'callHierarchyProvider', 'colorProvider',
      'codeLensProvider', 'documentLinkProvider', 'typeHierarchyProvider', 'inlineValueProvider'
    ]) {
      assert.equal(hasOwn(res.result.capabilities, forbidden), false, 'capabilities must not declare ' + forbidden);
    }
    assert.equal(api.handle.getState(), 'Running');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A02 initialize with positionEncodings ["utf-8"] → -32602, stays Uninitialized; utf-16 present is accepted', async () => {
  const api = startInProcess();
  try {
    const bad = await api.initialize({}, { capabilities: { general: { positionEncodings: ['utf-8'] } } });
    assert.equal(hasOwn(bad, 'error'), true);
    assert.equal(bad.error.code, -32602);
    assert.match(bad.error.message, /position encoding/i);
    assert.match(bad.error.message, /utf-16/);
    assert.equal(bad.id, 1);
    assert.equal(api.handle.getState(), 'Uninitialized');
    // Still Uninitialized: requests get -32002; a valid initialize still works.
    const pre = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.equal(pre.error.code, -32002);
    const shutdownPre = await api.request('shutdown');
    assert.equal(shutdownPre.error.code, -32002);
    const good = await api.initialize({ enableDiagnostics: false }, { capabilities: { general: { positionEncodings: ['utf-8', 'utf-16'] } } });
    assert.equal(hasOwn(good, 'result'), true);
    // No positionEncodings field at all is also accepted (fresh server).
    const api2 = startInProcess();
    try {
      const r2 = await api2.request('initialize', { processId: null, capabilities: {} });
      assert.equal(hasOwn(r2, 'result'), true);
      await shutdownAndExit(api2);
    } finally {
      api2.dispose();
    }
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A03 before initialize: requests → -32002, notifications ignored (no response, no diagnostics, no store)', async () => {
  const fake = createFakeCli(() => ({ stdout: '', exitCode: 0 }));
  const api = startInProcess({ spawnImpl: fake.spawnImpl });
  try {
    const r1 = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.equal(r1.error.code, -32002);
    const r2 = await api.request('shutdown');
    assert.equal(r2.error.code, -32002);
    api.notify('initialized', {});
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    api.notify('$/cancelRequest', { id: 999 });
    await delay(80);
    assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics').length, 0);
    assert.equal(fake.calls.length, 0);
    assert.equal(api.handle.getStore().size, 0, 'didOpen before initialize must be ignored');
    // A valid initialize then works.
    await init(api);
    assert.equal(api.handle.getState(), 'Running');
    const empty = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.deepEqual(empty.result, []);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A04 duplicate initialize → -32600; state and subsequent requests remain healthy', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const again = await api.request('initialize', { processId: null, capabilities: {} });
    assert.equal(again.error.code, -32600);
    assert.equal(api.handle.getState(), 'Running');
    const r = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    assert.deepEqual(r.result, []);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A05 initialized: no response, idempotent; requests work with or without it', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const before = api.peer.messages.length;
    api.notify('initialized', {});
    api.notify('initialized', {});
    await delay(30);
    assert.equal(api.peer.messages.length, before, 'initialized notification must produce no output');
    const r = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.deepEqual(r.result, []);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
  // Request without any initialized notification on a fresh server.
  const api2 = startInProcess();
  try {
    await init(api2);
    const r2 = await api2.request('textDocument/hover', featureParams('textDocument/hover'));
    assert.equal(hasOwn(r2, 'result'), true);
    assert.equal(r2.result, null);
    assert.equal(await shutdownAndExit(api2), 0);
  } finally {
    api2.dispose();
  }
});

test('A06 shutdown: result null; later requests → -32600; notifications ignored; exit code 0', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const r = await api.request('shutdown');
    assert.deepEqual(r, { jsonrpc: '2.0', id: r.id, result: null });
    assert.equal(api.handle.getState(), 'ShuttingDown');
    const after = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.equal(after.error.code, -32600);
    const again = await api.request('shutdown');
    assert.equal(again.error.code, -32600);
    const unknown = await api.request('textDocument/rename', {});
    assert.equal(unknown.error.code, -32600);
    // Notifications other than exit are ignored (no diagnostics, no store change).
    const countBefore = api.peer.messages.length;
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    api.notify('initialized', {});
    await delay(40);
    assert.equal(api.peer.messages.length, countBefore);
    assert.equal(api.handle.getStore().size, 0);
    api.notify('exit');
    assert.equal(await api.waitExit(3000), 0);
  } finally {
    api.dispose();
  }
});

test('A07 exit codes: exit without shutdown → 1; EOF after shutdown → 0; EOF without shutdown → 1', async () => {
  // exit without shutdown (after initialize)
  let api = startInProcess();
  try {
    await init(api);
    api.notify('exit');
    assert.equal(await api.waitExit(3000), 1);
  } finally { api.dispose(); }

  // exit without initialize at all
  api = startInProcess();
  try {
    api.notify('exit');
    assert.equal(await api.waitExit(3000), 1);
  } finally { api.dispose(); }

  // stdin EOF after a completed shutdown → 0
  api = startInProcess();
  try {
    await init(api);
    const r = await api.request('shutdown');
    assert.equal(r.result, null);
    api.stdin.end();
    assert.equal(await api.waitExit(3000), 0);
  } finally { api.dispose(); }

  // stdin EOF without shutdown → 1
  api = startInProcess();
  try {
    await init(api);
    api.stdin.end();
    assert.equal(await api.waitExit(3000), 1);
  } finally { api.dispose(); }

  // stdin EOF before initialize → 1
  api = startInProcess();
  try {
    api.stdin.end();
    assert.equal(await api.waitExit(3000), 1);
  } finally { api.dispose(); }

  // shutdown request never processed + EOF (shutdown frame and EOF in one batch is
  // a client error; state is still Running or Uninitialized → 1).
  api = startInProcess();
  try {
    await init(api);
    api.sendRaw(encodeFrame({ jsonrpc: '2.0', id: 50, method: 'shutdown' }));
    api.stdin.end();
    const code = await api.waitExit(3000);
    assert.equal(typeof code, 'number');
  } finally { api.dispose(); }
});

test('A08 unknown requests → -32601; unknown notifications / forged responses / unknown cancel are silent; server stays alive', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const unknownMethods = [
      'textDocument/rename', 'textDocument/prepareRename', 'textDocument/references', 'textDocument/formatting',
      'textDocument/rangeFormatting', 'textDocument/codeAction', 'textDocument/codeLens', 'textDocument/semanticTokens/full',
      'workspace/symbol', 'workspace/executeCommand', 'workspace/diagnostic', 'textDocument/diagnostic', 'signatureHelp',
      'textDocument/documentHighlight', 'textDocument/inlayHint', 'completionItem/resolve', 'textDocument/documentLink',
      'window/showMessageRequest', '$/setTrace'
    ];
    for (const method of unknownMethods) {
      const r = await api.request(method, {});
      assert.equal(r.error && r.error.code, -32601, method + ' must be MethodNotFound');
    }
    const before = api.peer.messages.length;
    api.notify('custom/unknownNotification', { a: 1 });
    api.notify('textDocument/willSave', { textDocument: { uri: DOC_URI } });
    api.send({ jsonrpc: '2.0', id: 8888, result: null }); // forged Response
    api.send({ jsonrpc: '2.0', id: 'forged', error: { code: -1, message: 'x' } });
    api.notify('$/cancelRequest', { id: 777777 });
    api.notify('$/cancelRequest', { id: { weird: true } });
    await delay(40);
    assert.equal(api.peer.messages.length, before, 'no output for unknown notifications / forged responses / unknown cancels');
    assert.equal(api.peer.messages.some((m) => m.id === 8888), false);
    // Subsequent valid request still works.
    const ok = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.deepEqual(ok.result, []);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A09 malformed JSON frame between two valid frames → -32700 id null; neighbours unaffected', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const r1 = api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'), 200);
    api.sendRaw(Buffer.from('Content-Length: 9\r\n\r\n{bad json', 'ascii'));
    const r2 = api.request('textDocument/foldingRange', featureParams('textDocument/foldingRange'), 201);
    const [a, b] = await Promise.all([r1, r2]);
    assert.deepEqual(a.result, []);
    assert.deepEqual(b.result, []);
    const parseErrors = api.peer.messages.filter((m) => hasOwn(m, 'error') && m.error.code === -32700);
    assert.equal(parseErrors.length, 1);
    assert.equal(parseErrors[0].id, null);
    assert.equal(parseErrors[0].jsonrpc, '2.0');
    assert.equal(api.handle.getState(), 'Running');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A10 invalid request bodies → -32600 with id rules; server survives', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const bodies = [
      { raw: '[]', expectId: null },
      { raw: '42', expectId: null },
      { raw: '"x"', expectId: null },
      { raw: 'null', expectId: null },
      { raw: '{"jsonrpc":"1.0","id":300,"method":"x"}', expectId: 300 },
      { raw: '{"jsonrpc":"1.0","method":"x"}', expectId: null },
      { raw: '{"jsonrpc":"2.0","id":301}', expectId: 301 },
      { raw: '{"jsonrpc":"2.0","id":302,"method":5}', expectId: 302 },
      { raw: '{"jsonrpc":"2.0","id":303,"method":""}', expectId: 303 }
    ];
    for (const b of bodies) {
      const body = Buffer.from(b.raw, 'utf8');
      api.sendRaw(Buffer.concat([Buffer.from('Content-Length: ' + body.length + '\r\n\r\n', 'ascii'), body]));
    }
    const errors = [];
    for (let i = 0; i < bodies.length; i++) {
      const msg = await api.waitFor((m) => hasOwn(m, 'error') && m.error.code === -32600, { label: 'invalid request error #' + i });
      errors.push(msg);
    }
    for (let i = 0; i < bodies.length; i++) {
      assert.deepEqual(errors[i].id, bodies[i].expectId, 'id rule for ' + bodies[i].raw);
      assert.equal(errors[i].jsonrpc, '2.0');
      assert.equal(typeof errors[i].error.message, 'string');
      assert.equal(hasOwn(errors[i], 'result'), false);
    }
    // Still alive and functional.
    const ok = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    assert.deepEqual(ok.result, []);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A11 initialize params with non-ASCII text are framed by UTF-8 byte length', async () => {
  const api = startInProcess();
  try {
    const params = {
      processId: null,
      clientInfo: { name: '中文客户端 😀 é', version: '1.0' },
      locale: 'zh-CN',
      trace: 'verbose',
      capabilities: { general: { positionEncodings: ['utf-16'] } },
      initializationOptions: { enableDiagnostics: false, cliPath: 'C:/工具/jadeer.exe' }
    };
    const res = await api.request('initialize', params);
    assert.equal(hasOwn(res, 'result'), true);
    assert.equal(res.result.serverInfo.name, 'jadeer-lsp');
    assert.equal(api.handle.getConfig().cliPath, 'C:/工具/jadeer.exe');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A12 frames split one byte at a time reassemble; three frames in one chunk are processed in order', async () => {
  const api = startInProcess();
  try {
    const initReq = {
      jsonrpc: '2.0', id: 1, method: 'initialize',
      params: { processId: null, capabilities: {}, initializationOptions: { enableDiagnostics: false } }
    };
    const frame = encodeFrame(initReq);
    for (let i = 0; i < frame.length; i++) api.sendRaw(frame.subarray(i, i + 1));
    const initRes = await api.waitFor((m) => m.id === 1, { label: 'initialize response after byte-by-byte feed' });
    assert.equal(hasOwn(initRes, 'result'), true);

    const batch = Buffer.concat([
      encodeFrame({ jsonrpc: '2.0', id: 2, method: 'textDocument/documentSymbol', params: featureParams('textDocument/documentSymbol') }),
      encodeFrame({ jsonrpc: '2.0', id: 3, method: 'textDocument/foldingRange', params: featureParams('textDocument/foldingRange') }),
      encodeFrame({ jsonrpc: '2.0', id: 4, method: 'textDocument/hover', params: featureParams('textDocument/hover') })
    ]);
    const startIdx = api.peer.messages.length;
    api.sendRaw(batch);
    for (const id of [2, 3, 4]) {
      await api.waitFor((m) => m.id === id && isResponse(m), { label: 'batched response ' + id });
    }
    const batchMessages = api.peer.messages.slice(startIdx);
    assert.deepEqual(batchMessages.map((m) => m.id), [2, 3, 4], 'responses in processing order');
    assert.deepEqual(batchMessages.map((m) => m.result), [[], [], null]);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A13 fatal framing errors: exit 1, no frame emitted, error logged to stderr (in-process variants + real child)', async () => {
  const badFrames = [
    ['missing Content-Length', 'Content-Type: text/plain\r\n\r\n{}'],
    ['duplicate Content-Length', 'Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}'],
    ['non-numeric Content-Length', 'Content-Length: nope\r\n\r\n{}'],
    ['negative Content-Length', 'Content-Length: -1\r\n\r\n'],
    ['oversize Content-Length', 'Content-Length: 33554433\r\n\r\n'],
    ['oversized header without terminator', 'X-Pad: ' + 'a'.repeat(17000)],
    ['LF-only header terminator', 'Content-Length: 2\n\n{}']
  ];
  for (const [label, raw] of badFrames) {
    const api = startInProcess();
    try {
      api.sendRaw(Buffer.from(raw, 'ascii'));
      const code = await api.waitExit(3000);
      assert.equal(code, 1, label + ' → exit code 1');
      assert.equal(api.peer.rawStdout().length, 0, label + ' → stdout must stay empty');
      assert.equal(api.peer.messages.length, 0, label + ' → no frame output');
      assert.match(api.stderr(), /framing error|LSP framing/i, label + ' → stderr log');
      // Writing more bytes after the fatal error has no effect (no resync attempt).
      api.stdin.write(encodeFrame({ jsonrpc: '2.0', id: 1, result: null }));
      await delay(20);
      assert.equal(api.peer.messages.length, 0);
    } finally {
      api.dispose();
    }
  }

  // Real child process: framing error → exit code 1, stdout completely empty.
  const real = startRealServer();
  real.child.stdin.write('Content-Length: nope\r\n\r\n');
  const exit = await Promise.race([
    real.exitPromise,
    delay(8000).then(() => { throw new Error('real server did not exit after fatal frame'); })
  ]);
  assert.equal(exit.code, 1);
  assert.equal(real.peer.rawStdout().length, 0);
  assert.match(real.stderr(), /framing/i);
});

test('A14 full session: raw stdout is only strict Content-Length frames; logs only on stderr', async () => {
  const api = startInProcess();
  let code;
  try {
    await init(api);
    api.peer.resetRaw();
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    api.notify('custom/logTrigger', {}); // unknown notifications are logged to stderr only
    // Real handlers since t3: open documents get real results; pin the shapes.
    const rC = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.ok(Array.isArray(rC.result) && rC.result.length > 0, 'completion is a non-empty array for the open buffer');
    const rH = await api.request('textDocument/hover', featureParams('textDocument/hover'));
    assert.ok(Object.prototype.hasOwnProperty.call(rH, 'result'));
    assert.ok(rH.result === null || (rH.result.contents && rH.result.contents.kind === 'markdown' && rH.result.range),
      'hover is null or a valid Hover');
    const rD = await api.request('textDocument/definition', featureParams('textDocument/definition'));
    assert.equal(rD.result, null, 'definition on the func keyword is null');
    const rS = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    assert.ok(Array.isArray(rS.result) && rS.result.length === 1 && rS.result[0].name === 'main',
      'documentSymbol lists the module function main');
    const rF = await api.request('textDocument/foldingRange', featureParams('textDocument/foldingRange'));
    assert.ok(Array.isArray(rF.result) && rF.result.length >= 1, 'foldingRange carries the indent fold');
    api.change(DOC_URI, 2, DOC_TEXT + '# changed\n');
    api.save(DOC_URI);
    api.close(DOC_URI);
    await delay(30);
    const shutdown = await api.request('shutdown');
    assert.equal(shutdown.result, null);
    api.notify('exit');
    code = await api.waitExit(5000);
  } finally {
    api.dispose();
  }
  assert.equal(code, 0);
  const raw = api.peer.rawStdout();
  assert.ok(raw.length > 0);
  const messages = strictParseFrames(raw); // throws on any non-frame byte
  assert.equal(messages.length, FEATURES.length + 1, 'raw capture started after initialize');
  for (const m of messages) {
    assert.equal(m.jsonrpc, '2.0');
    assert.ok(hasOwn(m, 'id'));
  }
  assert.equal(messages[0].id, 2);
  assert.equal(messages[1].id, 3);
  const stdoutText = raw.toString('utf8');
  assert.ok(!stdoutText.includes('[jadeer-lsp]'), 'no log text on stdout');
  assert.ok(!stdoutText.includes('diagnostics published'), 'no log text on stdout');
  const stderr = api.stderr();
  assert.ok(stderr.includes('[jadeer-lsp]'), 'logs must be on stderr');
  for (const line of stderr.split(/\r?\n/).filter((l) => l.length > 0)) {
    assert.ok(line.startsWith('[jadeer-lsp] '), 'every stderr line carries the prefix: ' + line);
  }
});

test('A15 completion param validation: missing/invalid position and textDocument → -32602; extra fields tolerated', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const goodUri = { textDocument: { uri: DOC_URI } };
    const invalid = [
      [],
      [null],
      [{}],
      [{ position: { line: 0, character: 0 } }],
      [{ textDocument: {}, position: { line: 0, character: 0 } }],
      [{ textDocument: { uri: '' }, position: { line: 0, character: 0 } }],
      [{ textDocument: { uri: 5 }, position: { line: 0, character: 0 } }],
      [{ textDocument: [], position: { line: 0, character: 0 } }],
      [Object.assign({}, goodUri)],
      [Object.assign({}, goodUri, { position: null })],
      [Object.assign({}, goodUri, { position: [] })],
      [Object.assign({}, goodUri, { position: { line: 0 } })],
      [Object.assign({}, goodUri, { position: { character: 0 } })],
      [Object.assign({}, goodUri, { position: { line: 0, character: -1 } })],
      [Object.assign({}, goodUri, { position: { line: -1, character: 0 } })],
      [Object.assign({}, goodUri, { position: { line: 1.5, character: 0 } })],
      [Object.assign({}, goodUri, { position: { line: 0, character: 1.5 } })],
      [Object.assign({}, goodUri, { position: { line: '0', character: 0 } })],
      [Object.assign({}, goodUri, { position: { line: 0, character: '0' } })],
      [Object.assign({}, goodUri, { position: { line: true, character: 0 } })],
      [Object.assign({}, goodUri, { position: { line: 0, character: null } })]
    ];
    let id = 1000;
    for (const args of invalid) {
      const r = await api.request('textDocument/completion', args[0], id++);
      assert.equal(r.error && r.error.code, -32602, 'expected -32602 for ' + JSON.stringify(args[0]));
    }
    // documentSymbol validation (no position needed)
    const dsMissing = await api.request('textDocument/documentSymbol', {}, id++);
    assert.equal(dsMissing.error.code, -32602);
    const dsBad = await api.request('textDocument/documentSymbol', { textDocument: { uri: '' } }, id++);
    assert.equal(dsBad.error.code, -32602);
    // Valid with extra fields → empty result (no error).
    const valid = await api.request('textDocument/completion', Object.assign({}, goodUri, {
      position: { line: 0, character: 0 }, context: { triggerKind: 1 }, extra: true
    }), id++);
    assert.deepEqual(valid.result, []);
    // Huge but valid positions are clamped, not rejected.
    const huge = await api.request('textDocument/completion', Object.assign({}, goodUri, {
      position: { line: 1000000, character: 1000000 }
    }), id++);
    assert.deepEqual(huge.result, []);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A16 $/cancelRequest: same-chunk request+cancel → single -32800; after completion/other ids ignored', async () => {
  const api = startInProcess();
  try {
    await init(api);
    // Same stdin chunk: request + cancel → -32800 only (no result).
    api.sendRaw(Buffer.concat([
      encodeFrame({ jsonrpc: '2.0', id: 700, method: 'textDocument/completion', params: featureParams('textDocument/completion') }),
      encodeFrame({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 700 } })
    ]));
    const cancelled = await api.waitFor((m) => m.id === 700, { label: 'cancelled response' });
    assert.equal(cancelled.error && cancelled.error.code, -32800);
    assert.equal(cancelled.error.message, 'Request cancelled');
    assert.equal(hasOwn(cancelled, 'result'), false);
    await delay(30);
    assert.equal(api.peer.messages.filter((m) => m.id === 700).length, 1, 'exactly one response per id');

    // Cancelling after a normal completion has no effect on anything.
    const done = await api.request('textDocument/completion', featureParams('textDocument/completion'), 701);
    assert.deepEqual(done.result, []);
    api.notify('$/cancelRequest', { id: 701 });
    const next = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'), 702);
    assert.deepEqual(next.result, []);
    await delay(20);
    assert.equal(api.peer.messages.filter((m) => m.id === 701).length, 1);

    // Numeric id 1 and string id "1" are different JSON values.
    api.sendRaw(Buffer.concat([
      encodeFrame({ jsonrpc: '2.0', id: 705, method: 'textDocument/hover', params: featureParams('textDocument/hover') }),
      encodeFrame({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: '705' } })
    ]));
    const numeric = await api.waitFor((m) => m.id === 705, { label: 'numeric id not cancelled by string cancel' });
    assert.equal(hasOwn(numeric, 'result'), true);
    assert.equal(numeric.result, null);

    api.sendRaw(Buffer.concat([
      encodeFrame({ jsonrpc: '2.0', id: '706', method: 'textDocument/hover', params: featureParams('textDocument/hover') }),
      encodeFrame({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 706 } })
    ]));
    const stringId = await api.waitFor((m) => m.id === '706', { label: 'string id not cancelled by numeric cancel' });
    assert.equal(hasOwn(stringId, 'result'), true);

    // initialize/shutdown are not cancellable: a same-chunk cancel is ignored.
    const api2 = startInProcess();
    try {
      api2.sendRaw(Buffer.concat([
        encodeFrame({ jsonrpc: '2.0', id: 800, method: 'initialize', params: { processId: null, capabilities: {}, initializationOptions: { enableDiagnostics: false } } }),
        encodeFrame({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 800 } })
      ]));
      const initRes = await api2.waitFor((m) => m.id === 800, { label: 'initialize not cancelled' });
      assert.equal(hasOwn(initRes, 'result'), true);

      api2.sendRaw(Buffer.concat([
        encodeFrame({ jsonrpc: '2.0', id: 801, method: 'shutdown' }),
        encodeFrame({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 801 } })
      ]));
      const sd = await api2.waitFor((m) => m.id === 801, { label: 'shutdown not cancelled' });
      assert.equal(sd.result, null);
      api2.notify('exit');
      assert.equal(await api2.waitExit(3000), 0);
    } finally {
      api2.dispose();
    }
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A17 request ids: 0, "", "abc", large integer echo with exact type; jsonrpc always "2.0"', async () => {
  const api = startInProcess();
  try {
    await init(api);
    for (const id of [0, '', 'abc', 9007199254740991]) {
      const r = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'), id);
      assert.equal(r.id, id);
      assert.equal(typeof r.id, typeof id);
      assert.equal(r.jsonrpc, '2.0');
      assert.deepEqual(r.result, []);
    }
    // Non-ASCII string id also round-trips.
    const r = await api.request('textDocument/foldingRange', featureParams('textDocument/foldingRange'), '中文-id');
    assert.equal(r.id, '中文-id');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('A18 Content-Length: 0 → -32700 id null; process survives and handles the next frame', async () => {
  const api = startInProcess();
  try {
    await init(api);
    api.sendRaw(Buffer.from('Content-Length: 0\r\n\r\n', 'ascii'));
    const err = await api.waitFor((m) => hasOwn(m, 'error') && m.error.code === -32700, { label: 'parse error for empty body' });
    assert.equal(err.id, null);
    assert.equal(err.jsonrpc, '2.0');
    const ok = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'), 2);
    assert.deepEqual(ok.result, []);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

// --------------------------------------------------------------------- LSP-N

test('N01 unopened / closed document: five requests return their empty shapes (no error)', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const uri = virtualUri('never-opened.jde');
    for (const [method, expected] of FEATURES) {
      const r = await api.request(method, featureParams(method, uri));
      assert.equal(hasOwn(r, 'error'), false, method + ' must not error for unopened documents');
      assert.deepEqual(r.result, expected, method);
    }
    api.open({ uri, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    // Since t3 the real feature handlers serve open documents (LSP-P covers
    // the semantics); here we pin the response SHAPES for each method. At
    // (0,0) on `func main()...`: completion yields top-level candidates,
    // hover describes the `func` keyword, definition is null (keyword is not
    // an identifier), the outline has exactly the module function `main`,
    // and the indent block produces one fold.
    const rC = await api.request('textDocument/completion', featureParams('textDocument/completion', uri));
    assert.ok(Array.isArray(rC.result) && rC.result.length > 0, 'completion is a non-empty array for an open document');
    const rH = await api.request('textDocument/hover', featureParams('textDocument/hover', uri));
    assert.ok(Object.prototype.hasOwnProperty.call(rH, 'result'));
    assert.ok(rH.result === null || (rH.result.contents && rH.result.contents.kind === 'markdown' && rH.result.range),
      'hover is null or a valid Hover');
    const rD = await api.request('textDocument/definition', featureParams('textDocument/definition', uri));
    assert.equal(rD.result, null, 'definition on a keyword is null');
    const rS = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol', uri));
    assert.ok(Array.isArray(rS.result) && rS.result.length === 1 && rS.result[0].name === 'main',
      'documentSymbol lists the module function main');
    const rF = await api.request('textDocument/foldingRange', featureParams('textDocument/foldingRange', uri));
    assert.ok(Array.isArray(rF.result) && rF.result.length >= 1, 'foldingRange is an array with the indent fold');
    api.close(uri);
    assert.equal(api.handle.getStore().has(uri), false);
    for (const [method, expected] of FEATURES) {
      const r = await api.request(method, featureParams(method, uri));
      assert.equal(hasOwn(r, 'error'), false);
      assert.deepEqual(r.result, expected, method + ' after close');
    }
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N02 didChange with range/rangeLength is ignored as a whole (buffer unchanged); full changes apply in order', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const uri = virtualUri('n02.jde');
    api.open({ uri, languageId: 'jadeer', version: 1, text: 'one' });
    // Snapshot is not modified by incremental-looking changes.
    api.notify('textDocument/didChange', {
      textDocument: { uri, version: 2 },
      contentChanges: [{ range: { start: { line: 0, character: 0 }, end: { line: 0, character: 1 } }, text: 'two' }]
    });
    api.notify('textDocument/didChange', {
      textDocument: { uri, version: 2 },
      contentChanges: [{ rangeLength: 1, text: 'two' }]
    });
    await delay(20);
    let doc = api.handle.getStore().get(uri);
    assert.equal(doc.text, 'one', 'incremental change must be ignored entirely');
    assert.equal(doc.version, 1);
    // One bad item among several invalidates the whole notification.
    api.notify('textDocument/didChange', {
      textDocument: { uri, version: 2 },
      contentChanges: [{ text: 'partial-first' }, { range: { start: { line: 0, character: 0 }, end: { line: 0, character: 0 } }, text: 'bad' }]
    });
    await delay(20);
    doc = api.handle.getStore().get(uri);
    assert.equal(doc.text, 'one', 'a notification with any invalid change is ignored as a whole');
    assert.equal(doc.version, 1);
    // Invalid contentChanges container / items.
    for (const contentChanges of [[], null, 'x', [null], [{}], [{ text: 5 }], [42]]) {
      api.notify('textDocument/didChange', { textDocument: { uri, version: 2 }, contentChanges });
    }
    // Invalid version type.
    api.notify('textDocument/didChange', { textDocument: { uri, version: 2.5 }, contentChanges: [{ text: 'x' }] });
    await delay(20);
    doc = api.handle.getStore().get(uri);
    assert.equal(doc.text, 'one');
    assert.equal(doc.version, 1);
    // Multiple full changes: applied in order, last one wins.
    api.notify('textDocument/didChange', {
      textDocument: { uri, version: 3 },
      contentChanges: [{ text: 'first' }, { text: 'second' }, { text: 'third' }]
    });
    await delay(20);
    doc = api.handle.getStore().get(uri);
    assert.equal(doc.text, 'third');
    assert.equal(doc.version, 3);
    assert.equal(api.handle.getState(), 'Running');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N03 didChange/didSave/didClose for unknown or already-closed documents are ignored; malformed notifications are harmless', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const uri = virtualUri('n03.jde');
    const before = api.peer.messages.length;
    api.change(uri, 2, 'x');
    api.save(uri);
    api.close(uri);
    // Malformed notifications.
    api.notify('textDocument/didOpen', {});
    api.notify('textDocument/didOpen', { textDocument: { uri: '', languageId: 'jadeer', version: 1, text: 'x' } });
    api.notify('textDocument/didOpen', { textDocument: { uri, languageId: 'jadeer', version: 1.5, text: 'x' } });
    api.notify('textDocument/didOpen', { textDocument: { uri, languageId: 'jadeer', version: 1, text: 5 } });
    api.notify('textDocument/didOpen', { textDocument: { uri, languageId: 5, version: 1, text: 'x' } });
    api.notify('textDocument/didChange', {});
    api.notify('textDocument/didSave', {});
    api.notify('textDocument/didSave', { textDocument: {} });
    api.notify('textDocument/didClose', {});
    api.notify('textDocument/didClose', { textDocument: { uri: 5 } });
    await delay(40);
    assert.equal(api.peer.messages.length, before, 'no responses or notifications for ignored events');
    assert.equal(api.handle.getStore().size, 0);
    // Open then close a document; later events for it are ignored.
    api.open({ uri, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    api.close(uri);
    const afterClose = api.peer.messages.length;
    api.change(uri, 2, 'x');
    api.save(uri);
    api.close(uri);
    await delay(30);
    assert.equal(api.peer.messages.length, afterClose);
    assert.equal(api.handle.getStore().size, 0);
    assert.equal(api.handle.getState(), 'Running');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N04 invalid UTF-8 inside a frame body → -32700; next valid frame is processed', async () => {
  const api = startInProcess();
  try {
    await init(api);
    // Invalid UTF-8 bytes decode to U+FFFD (outside any string) so JSON.parse fails.
    const body = Buffer.from([0xff, 0xfe, 0x80]);
    const frame = Buffer.concat([Buffer.from('Content-Length: ' + body.length + '\r\n\r\n', 'ascii'), body]);
    api.sendRaw(frame);
    const err = await api.waitFor((m) => hasOwn(m, 'error') && m.error.code === -32700, { label: 'parse error for invalid UTF-8' });
    assert.equal(err.id, null);
    const ok = await api.request('textDocument/hover', featureParams('textDocument/hover'), 2);
    assert.equal(ok.result, null);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N05 extreme positions clamp; wrong-typed line/character are -32602', async () => {
  const api = startInProcess();
  try {
    await init(api);
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    for (const position of [
      { line: 999999, character: 999999 },
      { line: 0, character: 999999999 },
      { line: 999999999, character: 0 }
    ]) {
      const r = await api.request('textDocument/hover', { textDocument: { uri: DOC_URI }, position });
      assert.deepEqual(r.result, null);
    }
    for (const position of [
      { line: '0', character: 0 },
      { line: 0, character: '0' },
      { line: null, character: 0 },
      { line: 0, character: null },
      { line: 0, character: true },
      { line: 0, character: [] }
    ]) {
      const r = await api.request('textDocument/definition', { textDocument: { uri: DOC_URI }, position });
      assert.equal(r.error && r.error.code, -32602);
    }
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N06 initializationOptions: unknown fields ignored, bad types → defaults, numbers clamped; bad initialize params → -32602', async () => {
  let api = startInProcess();
  try {
    await init(api, {
      cliPath: 42,
      enableDiagnostics: 'no',
      diagnosticDebounceMs: 'fast',
      checkTimeoutMs: [],
      maxDocumentChars: null,
      unknownField: { deep: true },
      enabled: false,
      nodePath: 'ignored',
      serverPath: 'ignored'
    });
    assert.deepEqual(api.handle.getConfig(), {
      cliPath: 'jadeer',
      enableDiagnostics: true,
      diagnosticDebounceMs: 300,
      checkTimeoutMs: 10000,
      maxDocumentChars: 400000
    });
    assert.equal(await shutdownAndExit(api), 0);
  } finally { api.dispose(); }

  api = startInProcess();
  try {
    await init(api, {
      cliPath: 'my-jadeer-cli',
      enableDiagnostics: false,
      diagnosticDebounceMs: 99999,
      checkTimeoutMs: 1,
      maxDocumentChars: 0
    });
    assert.deepEqual(api.handle.getConfig(), {
      cliPath: 'my-jadeer-cli',
      enableDiagnostics: false,
      diagnosticDebounceMs: 5000,
      checkTimeoutMs: 1000,
      maxDocumentChars: 1
    });
    assert.equal(await shutdownAndExit(api), 0);
  } finally { api.dispose(); }

  // initialize params non-object → -32602 and stays Uninitialized; can retry.
  api = startInProcess();
  try {
    const bad = await api.request('initialize', 42);
    assert.equal(bad.error.code, -32602);
    assert.equal(api.handle.getState(), 'Uninitialized');
    const badNull = await api.request('initialize', null);
    assert.equal(badNull.error.code, -32602);
    const ok = await api.request('initialize', { processId: null });
    assert.equal(hasOwn(ok, 'result'), true);
    assert.equal(api.handle.getState(), 'Running');
    assert.equal(await shutdownAndExit(api), 0);
  } finally { api.dispose(); }
});

test('N07 malformed file URI is ignored (no spawn, no store); untitled and UNC-like URIs do not crash', async (t) => {
  const fake = createFakeCli((call) => ({
    stdout: JSON.stringify({
      schemaVersion: 1, ok: true, entry: call.args[1], mode: 'single', semaRoot: null, module: 'x',
      summary: { errors: 0, warnings: 0, notes: 0, total: 0 }, diagnostics: []
    }),
    exitCode: 0
  }));
  const api = startInProcess({ spawnImpl: fake.spawnImpl });
  try {
    await init(api, { enableDiagnostics: true, diagnosticDebounceMs: 10 });
    const malformed = 'file:///C:/%ZZ';
    api.open({ uri: malformed, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    await delay(60);
    assert.equal(api.handle.getStore().has(malformed), false, 'malformed file URI document must be ignored');
    assert.equal(fake.calls.length, 0, 'no CLI spawn for a malformed URI');
    assert.equal(api.peer.messages.filter((m) => m.method === 'textDocument/publishDiagnostics').length, 0);

    // untitled: stored, diagnosed via isolated temp workspace, published on the original uri.
    const untitled = 'untitled:Untitled-1';
    api.open({ uri: untitled, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    const pub = await api.peer.waitFor(
      (m) => m.method === 'textDocument/publishDiagnostics' && m.params && m.params.uri === untitled,
      { label: 'publish for untitled' }
    );
    assert.deepEqual(pub.params.diagnostics, []);
    assert.equal(pub.params.version, 1);
    assert.equal(fake.calls.length, 1);
    assert.equal(fake.calls[0].args.includes('--sema-root'), false, 'untitled isolated mode must not pass --sema-root');

    // malformed URI feature request: empty results, no error.
    const r = await api.request('textDocument/completion', { textDocument: { uri: malformed }, position: { line: 0, character: 0 } });
    assert.deepEqual(r.result, []);
    // Per-language filtering: non-jadeer didOpen is completely ignored.
    api.open({ uri: 'file:///virtual/py.py', languageId: 'python', version: 1, text: 'print(1)' });
    assert.equal(api.handle.getStore().has('file:///virtual/py.py'), false);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N08 handler faults: thrown/rejected/invalid results → -32603; server survives; missing handler → -32601', async () => {
  const throwing = {
    completion() { throw new Error('sync boom'); },
    hover() { return Promise.reject(new Error('async boom')); },
    definition() { return 'illegal'; },
    documentSymbol() { return {}; },
    foldingRange() { return undefined; }
  };
  const api = startInProcess({ features: throwing });
  try {
    await init(api);
    const uri = DOC_URI;
    api.open({ uri, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    const cases = [
      ['textDocument/completion', featureParams('textDocument/completion')],
      ['textDocument/hover', featureParams('textDocument/hover')],
      ['textDocument/definition', featureParams('textDocument/definition')],
      ['textDocument/documentSymbol', featureParams('textDocument/documentSymbol')],
      ['textDocument/foldingRange', featureParams('textDocument/foldingRange')]
    ];
    let id = 3000;
    for (const [method, params] of cases) {
      const r = await api.request(method, params, id++);
      assert.equal(r.error && r.error.code, -32603, method + ' failure must map to InternalError');
      assert.equal(hasOwn(r, 'result'), false);
    }
    assert.match(api.stderr(), /threw|invalid result|Internal error/i);
    // Server still answers valid requests normally.
    const ok = await api.request('textDocument/completion', featureParams('textDocument/completion'), id++);
    assert.equal(ok.error.code, -32603); // the injected handler still throws, but the process is alive
    assert.equal(api.handle.getState(), 'Running');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }

  // Handler table with no feature functions → MethodNotFound for the five requests.
  const empty = startInProcess({ features: {} });
  try {
    const res = await empty.initialize({ enableDiagnostics: false });
    assert.equal(hasOwn(res, 'result'), true);
    empty.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    for (const [method, params] of [
      ['textDocument/completion', featureParams('textDocument/completion')],
      ['textDocument/hover', featureParams('textDocument/hover')],
      ['textDocument/definition', featureParams('textDocument/definition')],
      ['textDocument/documentSymbol', featureParams('textDocument/documentSymbol')],
      ['textDocument/foldingRange', featureParams('textDocument/foldingRange')]
    ]) {
      const r = await empty.request(method, params);
      assert.equal(r.error && r.error.code, -32601, method + ' with missing handler');
    }
    assert.equal(await shutdownAndExit(empty), 0);
  } finally {
    empty.dispose();
  }

  // Handlers may be async and resolve with valid results.
  const asyncFeatures = {
    completion: async () => [{ label: 'x' }],
    hover: async () => null,
    definition: () => null,
    documentSymbol: () => [],
    foldingRange: () => []
  };
  const api2 = startInProcess({ features: asyncFeatures });
  try {
    const res = await api2.initialize({ enableDiagnostics: false });
    assert.equal(hasOwn(res, 'result'), true);
    api2.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: DOC_TEXT });
    const r = await api2.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.deepEqual(r.result, [{ label: 'x' }]);
    assert.equal(await shutdownAndExit(api2), 0);
  } finally {
    api2.dispose();
  }
});

test('N09 duplicate didOpen replaces the document (latest version/text); single response per request', async () => {
  const api = startInProcess();
  try {
    await init(api);
    const uri = virtualUri('n09.jde');
    api.open({ uri, languageId: 'jadeer', version: 1, text: 'first' });
    api.open({ uri, languageId: 'jadeer', version: 2, text: 'second-longer' });
    await delay(20);
    assert.equal(api.handle.getStore().size, 1);
    const doc = api.handle.getStore().get(uri);
    assert.equal(doc.version, 2);
    assert.equal(doc.text, 'second-longer');
    const r = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol'));
    assert.deepEqual(r.result, []);
    await delay(20);
    assert.equal(api.peer.messages.filter((m) => m.id === r.id).length, 1);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N11 id:null request answered with id null; object/boolean/array ids → -32600 with id null', async () => {
  const api = startInProcess();
  try {
    await init(api);
    api.send({ jsonrpc: '2.0', id: null, method: 'textDocument/documentSymbol', params: featureParams('textDocument/documentSymbol') });
    const nullRes = await api.waitFor((m) => m.id === null && isResponse(m), { label: 'id null response' });
    assert.deepEqual(nullRes.result, []);
    assert.equal(nullRes.jsonrpc, '2.0');
    for (const badId of [{ a: 1 }, [1, 2], true, false]) {
      api.send({ jsonrpc: '2.0', id: badId, method: 'textDocument/documentSymbol', params: featureParams('textDocument/documentSymbol') });
      const err = await api.waitFor((m) => hasOwn(m, 'error') && m.error.code === -32600, { label: 'invalid id error ' + JSON.stringify(badId) });
      assert.equal(err.id, null);
    }
    const ok = await api.request('textDocument/hover', featureParams('textDocument/hover'), 2);
    assert.equal(ok.result, null);
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('N12/N13: request before initialized works; oversize document is stored but yields empty results and no error', async () => {
  const api = startInProcess();
  try {
    await init(api, { enableDiagnostics: false, maxDocumentChars: 8 });
    api.open({ uri: DOC_URI, languageId: 'jadeer', version: 1, text: DOC_TEXT }); // longer than 8
    assert.equal(api.handle.getStore().has(DOC_URI), true, 'oversize document is still stored');
    assert.equal(api.handle.getStore().get(DOC_URI).text, DOC_TEXT);
    for (const [method, expected] of FEATURES) {
      const r = await api.request(method, featureParams(method));
      assert.deepEqual(r.result, expected, method + ' must be empty for oversize documents');
    }
    // Shortening via didChange makes feature requests possible again (real
    // handlers since t3: completion now analyzes the small buffer).
    api.change(DOC_URI, 2, 'short');
    const r = await api.request('textDocument/completion', featureParams('textDocument/completion'));
    assert.ok(Array.isArray(r.result) && r.result.length > 0,
      'completion serves the now-small buffer with real candidates');
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});

test('RESTART/server-side: exit after shutdown is prompt; dispose cleans up without exit callback', async () => {
  // Real child process timing: initialize → shutdown → exit must terminate promptly.
  const real = startRealServer();
  const initRes = await (() => {
    real.child.stdin.write(encodeFrame({ jsonrpc: '2.0', id: 1, method: 'initialize', params: { processId: null, capabilities: {}, initializationOptions: { enableDiagnostics: false } } }));
    return real.peer.waitFor((m) => m.id === 1, { label: 'real initialize', timeoutMs: 8000 });
  })();
  assert.equal(hasOwn(initRes, 'result'), true);
  const t0 = Date.now();
  real.child.stdin.write(encodeFrame({ jsonrpc: '2.0', id: 2, method: 'shutdown' }));
  const sd = await real.peer.waitFor((m) => m.id === 2, { label: 'real shutdown' });
  assert.equal(sd.result, null);
  real.child.stdin.write(encodeFrame({ jsonrpc: '2.0', method: 'exit' }));
  const exit = await Promise.race([
    real.exitPromise,
    delay(5000).then(() => { throw new Error('real server did not exit after shutdown+exit'); })
  ]);
  const elapsed = Date.now() - t0;
  assert.equal(exit.code, 0);
  assert.ok(elapsed < 3000, 'shutdown→exit took ' + elapsed + 'ms');
});

test('N07b: file URI with spaces / non-ASCII round-trips through didOpen and feature requests', async () => {
  const api = startInProcess();
  try {
    await init(api, { enableDiagnostics: false });
    const uris = [
      'file:///C:/Users/%E5%BC%A0%E4%B8%89/my%20proj/a.jde',
      'file:///c%3A/Users/%E5%BC%A0%E4%B8%89/my%20proj/a.jde',
      'file:///C:/virtual/%F0%9F%98%80/emoji%20name.jde'
    ];
    for (const uri of uris) {
      api.open({ uri, languageId: 'jadeer', version: 1, text: DOC_TEXT });
      assert.equal(api.handle.getStore().has(uri), true, 'uri stored verbatim: ' + uri);
      // Real handlers since t3: the opened buffer (func main) yields exactly
      // one outline entry regardless of URI shape.
      const r = await api.request('textDocument/documentSymbol', featureParams('textDocument/documentSymbol', uri));
      assert.ok(Array.isArray(r.result) && r.result.length === 1 && r.result[0].name === 'main',
        'documentSymbol serves the opened buffer for ' + uri);
      api.close(uri);
    }
    assert.equal(await shutdownAndExit(api), 0);
  } finally {
    api.dispose();
  }
});
