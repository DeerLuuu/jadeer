'use strict';

// Unit tests for lsp/jsonrpc.js: Content-Length framing (§4.9) and JSON-RPC
// message classification / constructors (§4.8).

const test = require('node:test');
const assert = require('node:assert/strict');

const {
  ERROR_CODES,
  createFrameDecoder,
  encodeFrame,
  classifyMessage,
  makeResponse,
  makeError,
  makeNotification,
  makeRequest,
  parseHeaderBlock
} = require('../jsonrpc');
const { MAX_MESSAGE_BYTES, MAX_HEADER_BYTES } = require('../config');

function decoderHarness(options) {
  const frames = [];
  const fatals = [];
  const decoder = createFrameDecoder(Object.assign({
    onFrame: (b) => frames.push(b),
    onFatal: (err) => fatals.push(err)
  }, options || {}));
  return { decoder, frames, fatals };
}

test('encodeFrame: Content-Length is the UTF-8 byte length (not charCount); frame round-trips', () => {
  const msg = { jsonrpc: '2.0', id: 1, method: 'x', params: { text: '中文😀é' } };
  const frame = encodeFrame(msg);
  const sep = frame.indexOf(Buffer.from('\r\n\r\n', 'ascii'));
  assert.ok(sep > 0);
  const header = frame.slice(0, sep).toString('ascii');
  const body = frame.slice(sep + 4);
  const json = JSON.stringify(msg);
  assert.equal(header, 'Content-Length: ' + Buffer.byteLength(json, 'utf8'));
  assert.equal(Number(header.split(':')[1].trim()), body.length);
  assert.notEqual(body.length, json.length, 'byte length must differ from UTF-16 length for this payload');
  assert.deepEqual(JSON.parse(body.toString('utf8')), msg);
  // No trailing newline / BOM / banner bytes.
  assert.equal(frame.slice(sep + 4 + body.length).length, 0);
  assert.notEqual(frame[0], 0xef);
});

test('decoder: byte-by-byte split frames, many frames in one chunk, and assorted chunk sizes', () => {
  const messages = [
    { jsonrpc: '2.0', id: 1, method: 'initialize', params: { name: '中文😀' } },
    { jsonrpc: '2.0', id: 2, result: null },
    { jsonrpc: '2.0', method: 'exit' }
  ];
  const all = Buffer.concat(messages.map((m) => encodeFrame(m)));
  for (const size of [1, 2, 3, 5, 7, 13, all.length]) {
    const h = decoderHarness();
    for (let i = 0; i < all.length; i += size) h.decoder.feed(all.slice(i, i + size));
    assert.equal(h.fatals.length, 0, 'no fatal for chunk size ' + size);
    assert.equal(h.frames.length, 3, 'all frames delivered for chunk size ' + size);
    assert.deepEqual(h.frames.map((b) => JSON.parse(b.toString('utf8'))), messages);
  }
});

test('decoder: several frames in one chunk are delivered in order without swallowing bytes', () => {
  const h = decoderHarness();
  const m1 = { jsonrpc: '2.0', id: 1, result: { a: 1 } };
  const m2 = { jsonrpc: '2.0', id: 2, result: ['x'] };
  h.decoder.feed(Buffer.concat([encodeFrame(m1), encodeFrame(m2)]));
  assert.equal(h.frames.length, 2);
  assert.deepEqual(JSON.parse(h.frames[0].toString('utf8')), m1);
  assert.deepEqual(JSON.parse(h.frames[1].toString('utf8')), m2);
});

test('decoder: Content-Length 0 delivers an empty body (parse error happens one layer up)', () => {
  const h = decoderHarness();
  h.decoder.feed(Buffer.from('Content-Length: 0\r\n\r\n', 'ascii'));
  assert.equal(h.frames.length, 1);
  assert.equal(h.frames[0].length, 0);
  assert.equal(h.fatals.length, 0);
  // A following frame still works.
  h.decoder.feed(encodeFrame({ jsonrpc: '2.0', id: 7, result: null }));
  assert.equal(h.frames.length, 2);
  assert.equal(JSON.parse(h.frames[1].toString('utf8')).id, 7);
});

test('decoder: header names are case-insensitive, other headers are ignored, spaces around the value allowed', () => {
  const h = decoderHarness();
  const body = '{"a":1}';
  const raw = 'Content-Type: application/vscode-jsonrpc; charset=utf-8\r\n' +
    'content-length:   ' + Buffer.byteLength(body) + '  \r\n' +
    'X-Custom: anything\r\n\r\n' + body;
  h.decoder.feed(Buffer.from(raw, 'ascii'));
  assert.equal(h.fatals.length, 0);
  assert.equal(h.frames.length, 1);
  assert.equal(h.frames[0].toString('utf8'), body);
});

test('decoder: non-ASCII header bytes are fatal', () => {
  const h = decoderHarness();
  h.decoder.feed(Buffer.from('Content-Length: 2\r\nX-Name: ', 'ascii'));
  h.decoder.feed(Buffer.from([0xc3, 0xa9]));
  h.decoder.feed(Buffer.from('\r\n\r\n{}', 'ascii'));
  assert.equal(h.fatals.length, 1);
  assert.match(h.fatals[0].message, /non-ASCII|control/);
  assert.equal(h.frames.length, 0);
});

test('decoder fatal table (§4.9): missing/duplicate/non-numeric/negative/oversize Content-Length, oversized or LF-only headers', () => {
  const bad = [
    ['missing Content-Length', 'Content-Type: text/plain\r\n\r\n{}'],
    ['duplicate Content-Length', 'Content-Length: 2\r\nContent-Length: 2\r\n\r\n{}'],
    ['non-numeric', 'Content-Length: abc\r\n\r\n{}'],
    ['negative', 'Content-Length: -1\r\n\r\n'],
    ['plus sign', 'Content-Length: +5\r\n\r\n12345'],
    ['fraction', 'Content-Length: 1.5\r\n\r\nx'],
    ['oversize', 'Content-Length: ' + (MAX_MESSAGE_BYTES + 1) + '\r\n\r\n'],
    ['garbage header without terminator', 'x'.repeat(MAX_HEADER_BYTES + 16)],
    ['header longer than 16 KiB', 'X-Pad: ' + 'a'.repeat(MAX_HEADER_BYTES) + '\r\nContent-Length: 2\r\n\r\n{}'],
    ['LF-only terminator', 'Content-Length: 2\n\n{}'],
    ['LF-only header line', 'Content-Length: 2\n\r\n\r\n{}'],
    ['empty header block', '\r\n\r\n{}'],
    ['line without colon', 'Content-Length\r\n\r\n']
  ];
  for (const [label, raw] of bad) {
    const h = decoderHarness();
    h.decoder.feed(Buffer.from(raw, 'ascii'));
    assert.equal(h.fatals.length, 1, label + ' must be fatal');
    assert.equal(h.frames.length, 0, label + ' must not deliver a frame');
    // Once fatal the decoder never yields another frame.
    h.decoder.feed(encodeFrame({ jsonrpc: '2.0', id: 1, result: null }));
    assert.equal(h.frames.length, 0, label + ' must stay dead');
    assert.equal(h.fatals.length, 1, label + ' fatal raised once');
  }
});

test('parseHeaderBlock: exact Content-Length bounds and duplicates', () => {
  assert.equal(parseHeaderBlock(Buffer.from('Content-Length: 0', 'ascii')).contentLength, 0);
  assert.equal(parseHeaderBlock(Buffer.from('content-length: 0007', 'ascii')).contentLength, 7);
  assert.equal(parseHeaderBlock(Buffer.from('Content-Length: ' + MAX_MESSAGE_BYTES, 'ascii')).contentLength, MAX_MESSAGE_BYTES);
  assert.throws(() => parseHeaderBlock(Buffer.from('Content-Length: ' + (MAX_MESSAGE_BYTES + 1), 'ascii')), /exceeds/);
  assert.throws(() => parseHeaderBlock(Buffer.from('Content-Length: 1\r\nContent-Length: 1', 'ascii')), /duplicate/);
  assert.throws(() => parseHeaderBlock(Buffer.from('X: 1', 'ascii')), /missing Content-Length/);
});

test('classifyMessage: request / notification / response / invalid according to §4.8', () => {
  const req = classifyMessage({ jsonrpc: '2.0', id: 1, method: 'initialize', params: {} });
  assert.equal(req.kind, 'request');
  assert.equal(req.id, 1);
  assert.equal(req.method, 'initialize');
  assert.equal(req.hasParams, true);

  const reqNull = classifyMessage({ jsonrpc: '2.0', id: null, method: 'shutdown' });
  assert.equal(reqNull.kind, 'request');
  assert.equal(reqNull.id, null);

  const notif = classifyMessage({ jsonrpc: '2.0', method: 'initialized', params: {} });
  assert.equal(notif.kind, 'notification');
  assert.equal(notif.method, 'initialized');

  const res = classifyMessage({ jsonrpc: '2.0', id: 3, result: null });
  assert.equal(res.kind, 'response');
  const errRes = classifyMessage({ jsonrpc: '2.0', id: 'a', error: { code: -1, message: 'x' } });
  assert.equal(errRes.kind, 'response');

  const invalidCases = [
    [[], null],
    [42, null],
    ['x', null],
    [null, null],
    [{ jsonrpc: '1.0', id: 1, method: 'x' }, 1],
    [{ jsonrpc: '1.0', method: 'x' }, null],
    [{ jsonrpc: '2.0', id: 1 }, 1],
    [{ jsonrpc: '2.0', id: true, method: 'x' }, null],
    [{ jsonrpc: '2.0', id: {}, method: 'x' }, null],
    [{ jsonrpc: '2.0', id: [1], method: 'x' }, null],
    [{ jsonrpc: '2.0', id: 1, method: 5 }, 1],
    [{ jsonrpc: '2.0', id: 1, method: '' }, 1],
    [{ jsonrpc: '2.0', method: 5 }, null],
    [{ jsonrpc: '2.0', 'method-name': 'x', id: 1 }, 1]
  ];
  for (const [msg, expectedId] of invalidCases) {
    const c = classifyMessage(msg);
    assert.equal(c.kind, 'invalid', JSON.stringify(msg));
    assert.deepEqual(c.id, expectedId, 'error id for ' + JSON.stringify(msg));
    assert.equal(typeof c.reason, 'string');
  }
});

test('constructors & frozen error codes', () => {
  assert.deepEqual(ERROR_CODES, {
    ParseError: -32700,
    InvalidRequest: -32600,
    MethodNotFound: -32601,
    InvalidParams: -32602,
    InternalError: -32603,
    ServerNotInitialized: -32002,
    RequestCancelled: -32800
  });
  assert.deepEqual(makeResponse(1, { ok: true }), { jsonrpc: '2.0', id: 1, result: { ok: true } });
  assert.deepEqual(makeResponse(null, null), { jsonrpc: '2.0', id: null, result: null });
  assert.deepEqual(makeError('x', -32601, 'nope'), { jsonrpc: '2.0', id: 'x', error: { code: -32601, message: 'nope' } });
  assert.equal(hasOwn(makeError(1, -1, 'm'), 'data'), false);
  assert.deepEqual(makeNotification('initialized', {}), { jsonrpc: '2.0', method: 'initialized', params: {} });
  assert.deepEqual(makeNotification('exit'), { jsonrpc: '2.0', method: 'exit' });
  assert.deepEqual(makeRequest(9, 'shutdown'), { jsonrpc: '2.0', id: 9, method: 'shutdown' });
});

function hasOwn(obj, key) {
  return Object.prototype.hasOwnProperty.call(obj, key);
}
