'use strict';

// LSP-A protocol / lifecycle / framing checks against the real
// `node lsp/server.js --stdio` subprocess, plus BOOT-B01/B02 (server side).

const assert = require('assert');
const { spawnSync } = require('child_process');
const path = require('path');
const { spawnRealServer, initializeParams, SERVER_PATH, REPO_ROOT } = require('../lib/peer');
const frames = require('../lib/frames');
const { sleep, virtualUri } = require('../lib/util');

const UNOPENED = virtualUri('unopened.jde');

async function withServer(fn) {
  const peer = spawnRealServer();
  try {
    return await fn(peer);
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(2000)]);
  }
}

async function shutdownAndExit(peer, id) {
  const sid = id === undefined ? 9001 : id;
  peer.request('shutdown', undefined, sid);
  const res = await peer.waitResponse(sid, 5000);
  peer.notify('exit');
  const ex = await peer.waitExit(5000);
  return { res, ex };
}

const EXPECTED_CAPABILITIES = {
  positionEncoding: 'utf-16',
  textDocumentSync: { openClose: true, change: 1, save: { includeText: false } },
  completionProvider: { triggerCharacters: ['.', '@'], resolveProvider: false },
  hoverProvider: true,
  definitionProvider: true,
  documentSymbolProvider: true,
  foldingRangeProvider: true
};

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

test('A01', 'initialize returns the frozen capabilities/serverInfo and echoes the id', async () => {
  await withServer(async (peer) => {
    const res = await peer.initialize({});
    assert.strictEqual(res.jsonrpc, '2.0');
    assert.strictEqual(res.id, 1);
    assert.deepStrictEqual(res.result.capabilities, EXPECTED_CAPABILITIES);
    assert.deepStrictEqual(res.result.serverInfo, { name: 'jadeer-lsp', version: '1.0.0' });
    const capKeys = Object.keys(res.result.capabilities).sort();
    assert.deepStrictEqual(capKeys, Object.keys(EXPECTED_CAPABILITIES).sort());
    for (const forbidden of ['workspace', 'executeCommandProvider', 'semanticTokensProvider', 'codeActionProvider', 'diagnosticProvider', 'renameProvider', 'referencesProvider', 'documentFormattingProvider']) {
      assert.ok(!(forbidden in res.result.capabilities), 'capability must be absent: ' + forbidden);
    }
    const r = await shutdownAndExit(peer, 77);
    assert.strictEqual(r.res.result, null);
    assert.strictEqual(r.ex.exited, true);
    assert.strictEqual(r.ex.info.code, 0);
  });
});

test('A02', 'initialize with only utf-8 encoding -> -32602 and state stays Uninitialized', async () => {
  await withServer(async (peer) => {
    const params = initializeParams({});
    params.capabilities = { general: { positionEncodings: ['utf-8'] } };
    peer.request('initialize', params, 1);
    const res = await peer.waitResponse(1);
    assert.ok(res.error, 'expected error');
    assert.strictEqual(res.error.code, -32602);
    assert.ok(/position encoding/i.test(res.error.message), 'message mentions position encoding: ' + res.error.message);
    assert.ok(res.error.message.includes('utf-16'));
    assert.strictEqual(res.result, undefined);
    peer.request('textDocument/hover', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, 2);
    const r2 = await peer.waitResponse(2);
    assert.strictEqual(r2.error.code, -32002);
  });
});

test('A03', 'requests before initialize -> -32002; didOpen before initialize is ignored', async () => {
  await withServer(async (peer) => {
    peer.request('textDocument/completion', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, 2);
    assert.strictEqual((await peer.waitResponse(2)).error.code, -32002);
    peer.request('shutdown', undefined, 3);
    assert.strictEqual((await peer.waitResponse(3)).error.code, -32002);
    const uri = virtualUri('preinit.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    // Notification must produce no response and no diagnostics.
    await sleep(80);
    assert.strictEqual(peer.responseMessages().length, 2);
    assert.strictEqual(peer.diagnosticsFor(uri).length, 0);
    const init = await peer.initialize({});
    assert.ok(init.result);
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 4);
    assert.deepStrictEqual((await peer.waitResponse(4)).result, []);
  });
});

test('A04', 'second initialize while Running -> -32600; state keeps working', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    peer.request('initialize', initializeParams({}), 2);
    const res = await peer.waitResponse(2);
    assert.strictEqual(res.error.code, -32600);
    peer.request('textDocument/documentSymbol', { textDocument: { uri: UNOPENED } }, 3);
    assert.deepStrictEqual((await peer.waitResponse(3)).result, []);
  });
});

test('A05', 'requests work with or without the initialized notification; notification has no reply', async () => {
  await withServer(async (peer) => {
    peer.request('initialize', initializeParams({}), 1);
    assert.ok((await peer.waitResponse(1)).result);
    const before = peer.messages.length;
    peer.request('textDocument/hover', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, 2);
    assert.strictEqual((await peer.waitResponse(2)).result, null);
    peer.notify('initialized', {});
    await sleep(60);
    // Only the hover response exists; the initialized notification has no reply.
    assert.strictEqual(peer.responseMessages().filter((m) => m.id === 2).length, 1);
    assert.strictEqual(peer.messages.length, before + 1 + 0);
    peer.notify('initialized', {});
    peer.request('textDocument/foldingRange', { textDocument: { uri: UNOPENED } }, 3);
    assert.deepStrictEqual((await peer.waitResponse(3)).result, []);
  });
});

test('A06', 'shutdown -> result null; later requests -> -32600; exit -> code 0', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    peer.request('shutdown', undefined, 7);
    const res = await peer.waitResponse(7);
    assert.strictEqual(res.result, null);
    peer.request('textDocument/hover', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, 8);
    const r8 = await peer.waitResponse(8);
    assert.strictEqual(r8.error.code, -32600);
    peer.request('shutdown', undefined, 9);
    const r9 = await peer.waitResponse(9);
    assert.strictEqual(r9.error.code, -32600);
    peer.notify('exit');
    const ex = await peer.waitExit(5000);
    assert.strictEqual(ex.exited, true);
    assert.strictEqual(ex.info.code, 0);
  });
});

test('A07', 'exit without shutdown -> 1; EOF without shutdown -> 1; EOF after shutdown -> 0', async () => {
  {
    const peer = spawnRealServer();
    await peer.initialize({});
    peer.notify('exit');
    const ex = await peer.waitExit(5000);
    assert.strictEqual(ex.exited, true, 'exit-without-shutdown');
    assert.strictEqual(ex.info.code, 1);
  }
  {
    const peer = spawnRealServer();
    await peer.initialize({});
    peer.stdin.end();
    const ex = await peer.waitExit(5000);
    assert.strictEqual(ex.exited, true, 'EOF-without-shutdown');
    assert.strictEqual(ex.info.code, 1);
  }
  {
    const peer = spawnRealServer();
    await peer.initialize({});
    peer.request('shutdown', undefined, 2);
    await peer.waitResponse(2);
    peer.stdin.end();
    const ex = await peer.waitExit(5000);
    assert.strictEqual(ex.exited, true, 'EOF-after-shutdown');
    assert.strictEqual(ex.info.code, 0);
  }
});

test('A08', 'unknown requests -> -32601; unknown notifications/cancel/response produce no output', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const methods = [
      'textDocument/rename', 'workspace/symbol', 'textDocument/formatting', 'textDocument/rangeFormatting',
      'completionItem/resolve', 'textDocument/diagnostic', 'workspace/didChangeConfiguration',
      'window/showMessage', '$/setTrace', 'textDocument/references', 'textDocument/codeAction',
      'textDocument/semanticTokens/full', 'workspace/executeCommand'
    ];
    const before = peer.messages.length;
    methods.forEach((m, i) => peer.request(m, {}, 100 + i));
    for (const m of methods) {
      const r = await peer.waitResponse(100 + methods.indexOf(m));
      assert.ok(r.error, m + ' should error');
      assert.strictEqual(r.error.code, -32601, m);
    }
    peer.notify('workspace/didChangeWatchedFiles', { changes: [] });
    peer.notify('window/logMessage', { type: 3, message: 'x' });
    peer.notify('$/setTrace', { value: 'off' });
    peer.notify('textDocument/didSomething', {});
    peer.notify('$/cancelRequest', { id: 424242 });
    peer.send({ jsonrpc: '2.0', id: 777, result: { ok: true } });
    await sleep(120);
    assert.strictEqual(peer.responseMessages().length, before + methods.length, 'no extra responses');
    assert.strictEqual(peer.diagnosticsFor('file:///t5/unopened.jde').length, 0);
    peer.request('textDocument/hover', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, 300);
    assert.strictEqual((await peer.waitResponse(300)).result, null);
  });
});

test('A09', 'invalid JSON body between two valid frames -> -32700 id null; neighbours answered', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    peer.send({ jsonrpc: '2.0', id: 2, method: 'textDocument/documentSymbol', params: { textDocument: { uri: UNOPENED } } });
    peer.sendRaw(frames.encodeBody(Buffer.from('{bad json', 'utf8')));
    peer.send({ jsonrpc: '2.0', id: 3, method: 'textDocument/documentSymbol', params: { textDocument: { uri: UNOPENED } } });
    const r2 = await peer.waitResponse(2);
    const r3 = await peer.waitResponse(3);
    assert.deepStrictEqual(r2.result, []);
    assert.deepStrictEqual(r3.result, []);
    const errs = peer.responseMessages().filter((m) => m.error);
    assert.strictEqual(errs.length, 1);
    assert.strictEqual(errs[0].error.code, -32700);
    assert.strictEqual(errs[0].id, null);
    peer.request('textDocument/hover', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, 4);
    assert.strictEqual((await peer.waitResponse(4)).result, null);
  });
});

test('A10', 'malformed JSON-RPC messages -> -32600; process survives', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const bodies = [
      '[]',
      '42',
      '"x"',
      '{"jsonrpc":"1.0","id":1,"method":"textDocument/hover","params":{"textDocument":{"uri":"file:///x.jde"},"position":{"line":0,"character":0}}}',
      '{"jsonrpc":"2.0","id":1}',
      '{"jsonrpc":"2.0","id":true,"method":"textDocument/hover","params":{}}',
      '{"jsonrpc":"2.0","id":{"a":1},"method":"textDocument/hover","params":{}}'
    ];
    for (const b of bodies) peer.sendRaw(frames.encodeBody(Buffer.from(b, 'utf8')));
    await sleep(250);
    const errs = peer.responseMessages().filter((m) => m.error);
    assert.strictEqual(errs.length, bodies.length, 'one InvalidRequest per malformed message');
    for (const e of errs) {
      assert.strictEqual(e.error.code, -32600, JSON.stringify(e));
      assert.ok(e.id === null || e.id === 1, 'echoable id rules: ' + JSON.stringify(e.id));
    }
    peer.request('textDocument/hover', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, 500);
    assert.strictEqual((await peer.waitResponse(500)).result, null);
  });
});

test('A11', 'non-ASCII initialize params and emoji document with byte-counted Content-Length', async () => {
  await withServer(async (peer) => {
    const p = initializeParams({});
    p.clientInfo = { name: '验证者 😀 中文', version: '1.0.0' };
    peer.request('initialize', p, 1);
    const res = await peer.waitResponse(1);
    assert.ok(res.result, 'initialize must succeed with non-ASCII clientInfo');
    peer.notify('initialized', {});
    const uri = virtualUri('unicode.jde');
    const text = '## 😀 注释\nfunc 名字() -> void:\n    print("😀😀", 名字)\n';
    await peer.open(uri, text, 1);
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 2);
    const r = await peer.waitResponse(2);
    assert.ok(Array.isArray(r.result) && r.result.some((s) => s.name === '名字'), 'unicode symbol decoded from body framed by bytes');
  });
});

test('A12', 'byte-by-byte split frame is reassembled; three frames in one write are handled in order', async () => {
  await withServer(async (peer) => {
    const initFrame = frames.encode({ jsonrpc: '2.0', id: 1, method: 'initialize', params: initializeParams({}) });
    for (let i = 0; i < initFrame.length; i++) {
      peer.sendRaw(initFrame.slice(i, i + 1));
      if (i % 8 === 0) await sleep(1);
    }
    const initRes = await peer.waitResponse(1, 8000);
    assert.ok(initRes.result);
    peer.notify('initialized', {});
    const batch = Buffer.concat([10, 11, 12].map((id) => frames.encode({
      jsonrpc: '2.0', id, method: 'textDocument/hover',
      params: { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }
    })));
    peer.sendRaw(batch);
    const r10 = await peer.waitResponse(10);
    const r11 = await peer.waitResponse(11);
    const r12 = await peer.waitResponse(12);
    assert.strictEqual(r10.result, null);
    assert.strictEqual(r11.result, null);
    assert.strictEqual(r12.result, null);
    const order = peer.responseMessages().filter((m) => [10, 11, 12].includes(m.id)).map((m) => m.id);
    assert.deepStrictEqual(order, [10, 11, 12]);
  });
});

test('A13', 'fatal framing errors -> stderr log, no stdout bytes, exit 1', async () => {
  const cases = [
    ['missing Content-Length', Buffer.from('Content-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n{}', 'ascii')],
    ['duplicate Content-Length', Buffer.from('Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}', 'ascii')],
    ['non-numeric Content-Length', Buffer.from('Content-Length: abc\r\n\r\n{}', 'ascii')],
    ['negative Content-Length', Buffer.from('Content-Length: -1\r\n\r\n{}', 'ascii')],
    ['Content-Length over 32 MiB', Buffer.from('Content-Length: 33554433\r\n\r\n', 'ascii')],
    ['header over 16 KiB without terminator', Buffer.from('X-Pad: ' + 'a'.repeat(17000), 'ascii')],
    ['bare LF header terminator', Buffer.from('Content-Length: 2\n\n{}', 'ascii')]
  ];
  for (const [label, raw] of cases) {
    const peer = spawnRealServer();
    peer.sendRaw(raw);
    const ex = await peer.waitExit(5000);
    assert.strictEqual(ex.exited, true, label + ': process must exit');
    assert.strictEqual(ex.info.code, 1, label + ': exit code');
    assert.strictEqual(peer.stdoutBytes(), 0, label + ': no stdout output');
    assert.ok(peer.stderrText.length > 0, label + ': stderr must log the framing error');
    assert.ok(peer.stderrText.includes('[jadeer-lsp]'), label + ': stderr log prefix');
    peer.dispose();
  }
});

test('A14', 'full session stdout is a pure Content-Length frame stream; logs only on stderr', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const uri = virtualUri('session.jde');
    const text = '## demo\nfunc add(a: int, b: int) -> int:\n    return a + b\n\nfunc main() -> void:\n    print(add(1, 2))\n';
    await peer.open(uri, text, 1);
    peer.notify('unknown/notification.for.logging', { x: 1 });
    for (const [id, method, params] of [
      [20, 'textDocument/completion', { textDocument: { uri }, position: { line: 5, character: 10 } }],
      [21, 'textDocument/hover', { textDocument: { uri }, position: { line: 5, character: 11 } }],
      [22, 'textDocument/definition', { textDocument: { uri }, position: { line: 5, character: 11 } }],
      [23, 'textDocument/documentSymbol', { textDocument: { uri } }],
      [24, 'textDocument/foldingRange', { textDocument: { uri } }]
    ]) {
      peer.request(method, params, id);
      const r = await peer.waitResponse(id);
      assert.ok(!r.error, method + ' must succeed: ' + JSON.stringify(r.error));
    }
    peer.request('shutdown', undefined, 25);
    assert.strictEqual((await peer.waitResponse(25)).result, null);
    peer.notify('exit');
    const ex = await peer.waitExit(5000);
    assert.strictEqual(ex.exited, true);
    assert.strictEqual(ex.info.code, 0);
    const all = peer.stdoutAll();
    const parsed = frames.parseAllStrict(all);
    assert.strictEqual(parsed.length, 7, 'initialize + 5 feature responses + shutdown');
    for (const f of parsed) assert.strictEqual(f.message.jsonrpc, '2.0');
    assert.strictEqual(peer.framesSeen, parsed.length, 'no stray bytes were reported by the streaming parser');
    assert.ok(!peer.hasStrictErrors(), 'strict parser errors: ' + JSON.stringify(peer.strictErrors));
    assert.ok(peer.stderrText.includes('[jadeer-lsp]'), 'logs go to stderr');
    assert.ok(!/^Content-Length/m.test(peer.stderrText), 'stderr must not contain frames');
    assert.ok(!/^\s*\{/.test(peer.stdoutRaw), 'stdout frame starts with header');
  });
});

test('A15', 'invalid feature params -> -32602; server continues to answer valid requests', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const uri = virtualUri('params.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    const bad = [
      {},
      { textDocument: { uri: '' }, position: { line: 0, character: 0 } },
      { textDocument: { uri }, },
      { textDocument: { uri }, position: { line: 0 } },
      { textDocument: { uri }, position: { line: 0, character: -1 } },
      { textDocument: { uri }, position: { line: 0, character: 1.5 } },
      { textDocument: { uri }, position: { line: 0, character: '1' } },
      { textDocument: { uri }, position: { line: 0, character: null } },
      { textDocument: { uri }, position: { line: -1, character: 0 } },
      { textDocument: { uri }, position: { line: null, character: 0 } },
      { textDocument: { uri }, position: null },
      null
    ];
    let id = 100;
    for (const params of bad) {
      const myId = id++;
      peer.request('textDocument/completion', params, myId);
      const r = await peer.waitResponse(myId);
      assert.ok(r.error, 'expected -32602 for ' + JSON.stringify(params));
      assert.strictEqual(r.error.code, -32602, JSON.stringify(params));
    }
    peer.request('textDocument/documentSymbol', { textDocument: {} }, 200);
    assert.strictEqual((await peer.waitResponse(200)).error.code, -32602);
    peer.request('textDocument/documentSymbol', null, 201);
    assert.strictEqual((await peer.waitResponse(201)).error.code, -32602);
    peer.request('textDocument/hover', { textDocument: { uri }, position: { line: 1, character: 5 } }, 202);
    const ok = await peer.waitResponse(202);
    assert.ok(!ok.error && ok.result, 'valid hover still works after invalid params');
  });
});

test('A16', 'same-chunk cancel -> single -32800; late cancel ignored; initialize/shutdown cancel ignored', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const uri = virtualUri('cancel.jde');
    const text = 'func helper() -> int:\n    return 1\n\nfunc main() -> void:\n    var x: int = helper()\n';
    await peer.open(uri, text, 1);
    const req = frames.encode({ jsonrpc: '2.0', id: 7, method: 'textDocument/completion', params: { textDocument: { uri }, position: { line: 4, character: 20 } } });
    const cancel = frames.encode({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 7 } });
    peer.sendRaw(Buffer.concat([req, cancel]));
    const r7 = await peer.waitResponse(7);
    assert.ok(r7.error, 'cancelled request must error');
    assert.strictEqual(r7.error.code, -32800);
    assert.strictEqual(r7.error.message, 'Request cancelled');
    assert.ok(!('result' in r7));
    await sleep(150);
    assert.strictEqual(peer.responsesWithId(7).length, 1, 'exactly one response for id 7');
    // Normal completion then cancel after completion: cancel ignored, no extra reply.
    peer.request('textDocument/completion', { textDocument: { uri }, position: { line: 4, character: 20 } }, 8);
    const r8 = await peer.waitResponse(8);
    assert.ok(Array.isArray(r8.result));
    peer.notify('$/cancelRequest', { id: 8 });
    await sleep(120);
    assert.strictEqual(peer.responsesWithId(8).length, 1);
    assert.ok(!peer.responsesWithId(8)[0].error);
    // cancel of shutdown (queued in the same chunk) is ignored
    const sd = frames.encode({ jsonrpc: '2.0', id: 9, method: 'shutdown' });
    const c9 = frames.encode({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 9 } });
    peer.sendRaw(Buffer.concat([sd, c9]));
    const r9 = await peer.waitResponse(9);
    assert.strictEqual(r9.result, null);
    peer.notify('exit');
    await peer.waitExit(3000);
  });
  {
    const peer = spawnRealServer();
    const init = frames.encode({ jsonrpc: '2.0', id: 1, method: 'initialize', params: initializeParams({}) });
    const cancel = frames.encode({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 1 } });
    peer.sendRaw(Buffer.concat([init, cancel]));
    const r = await peer.waitResponse(1, 8000);
    assert.ok(r.result, 'initialize is not cancellable');
    assert.strictEqual(peer.responsesWithId(1).length, 1);
    peer.dispose();
  }
});

test('A17', 'request ids 0, "", "abc", big integer echo with identical type', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const ids = [0, '', 'abc', 9007199254740991];
    for (const id of ids) peer.request('textDocument/hover', { textDocument: { uri: UNOPENED }, position: { line: 0, character: 0 } }, id);
    for (const id of ids) {
      const r = await peer.waitResponse(id);
      assert.strictEqual(r.id, id);
      assert.strictEqual(typeof r.id, typeof id);
      assert.strictEqual(r.jsonrpc, '2.0');
      assert.strictEqual(r.result, null);
    }
  });
});

test('A18', 'Content-Length: 0 -> -32700 (id null); subsequent frames still work', async () => {
  await withServer(async (peer) => {
    peer.sendRaw(Buffer.from('Content-Length: 0\r\n\r\n', 'ascii'));
    const err = await peer.waitFor((m) => m && m.error && m.error.code === -32700, 5000, 'parse error');
    assert.strictEqual(err.id, null);
    const init = await peer.initialize({});
    assert.ok(init.result);
  });
});

test('A19', 'lower-case header names, extra Content-Type header and spaces around the value are accepted', async () => {
  await withServer(async (peer) => {
    const body = Buffer.from(JSON.stringify({ jsonrpc: '2.0', id: 5, method: 'initialize', params: initializeParams({}) }), 'utf8');
    const header = Buffer.from('content-type: application/vscode-jsonrpc; charset=utf-8\r\ncontent-length :   ' + body.length + '  \r\n\r\n', 'ascii');
    peer.sendRaw(Buffer.concat([header, body]));
    const r = await peer.waitResponse(5, 8000);
    assert.ok(r.result, 'lower-case/mixed headers must be accepted');
  });
});

test('A20', 'didOpen / didChange / didSave / didClose notifications never get a response', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const uri = virtualUri('notify.jde');
    await peer.open(uri, 'func main() -> void:\n    print(1)\n', 1);
    peer.change(uri, 2, 'func main() -> void:\n    print(2)\n');
    peer.save(uri);
    peer.close(uri);
    await sleep(150);
    assert.strictEqual(peer.responseMessages().length, 1, 'only the initialize response');
  });
});

test('A24', 'cancel matches ids strictly: numeric 1 and string "1" are different', async () => {
  await withServer(async (peer) => {
    await peer.initialize({});
    const uri = virtualUri('cancel-types.jde');
    const text = 'func helper() -> int:\n    return 1\n\nfunc main() -> void:\n    var x: int = helper()\n';
    await peer.open(uri, text, 1);
    const params = { textDocument: { uri }, position: { line: 4, character: 20 } };
    const raw = Buffer.concat([
      frames.encode({ jsonrpc: '2.0', id: 41, method: 'textDocument/completion', params }),
      frames.encode({ jsonrpc: '2.0', id: '41', method: 'textDocument/completion', params }),
      frames.encode({ jsonrpc: '2.0', method: '$/cancelRequest', params: { id: 41 } })
    ]);
    peer.sendRaw(raw);
    const num = await peer.waitResponse(41);
    const str = await peer.waitResponse('41');
    assert.strictEqual(num.error && num.error.code, -32800, 'numeric id cancelled');
    assert.ok(Array.isArray(str.result), 'string id "1" not cancelled');
    assert.strictEqual(peer.responsesWithId(41).length, 1);
    assert.strictEqual(peer.responsesWithId('41').length, 1);
  });
});

// ------------------------------------------------------------------- BOOT

test('B01', 'server started with --stdio and no input writes 0 stdout bytes and stays alive', async () => {
  const peer = spawnRealServer();
  try {
    await sleep(350);
    assert.strictEqual(peer.exitInfo, undefined, 'process still alive');
    assert.strictEqual(peer.stdoutBytes(), 0, 'no banner/log on stdout');
    const init = await peer.initialize({});
    assert.ok(init.result);
  } finally {
    peer.dispose();
  }
});

test('B02', 'usage errors exit 2 with empty stdout; --help/--version behave as frozen', async () => {
  const run = (args) => spawnSync(process.execPath, [SERVER_PATH].concat(args), { cwd: REPO_ROOT, encoding: 'utf8', windowsHide: true });
  for (const args of [[], ['--bogus'], ['--stdio', '--version'], ['--stdio', 'extra']]) {
    const r = run(args);
    assert.strictEqual(r.status, 2, JSON.stringify(args) + ' exit');
    assert.strictEqual(r.stdout, '', JSON.stringify(args) + ' stdout');
    assert.ok(r.stderr.length > 0 && r.stderr.includes('Usage'), JSON.stringify(args) + ' stderr usage');
  }
  const help = run(['--help']);
  assert.strictEqual(help.status, 0);
  assert.ok(help.stdout.includes('--stdio'));
  const version = run(['--version']);
  assert.strictEqual(version.status, 0);
  assert.strictEqual(version.stdout, 'jadeer-lsp 1.0.0\n');
  assert.strictEqual(version.stderr, '');
});

module.exports = { group: 'A', title: 'Protocol / lifecycle / framing', tests };
