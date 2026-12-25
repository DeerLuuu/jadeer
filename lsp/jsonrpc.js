'use strict';

// LSP / JSON-RPC 2.0 framing and message helpers shared by the server and the
// extension-side client (t4). Zero third-party dependencies.
// Contract: docs/JADEER_LSP_CONTRACT.md §4.8, §4.9.

const { MAX_HEADER_BYTES, MAX_MESSAGE_BYTES } = require('./config');

const HEADER_END = Buffer.from('\r\n\r\n', 'ascii');

const ERROR_CODES = Object.freeze({
  ParseError: -32700,
  InvalidRequest: -32600,
  MethodNotFound: -32601,
  InvalidParams: -32602,
  InternalError: -32603,
  ServerNotInitialized: -32002,
  RequestCancelled: -32800
});

function hasOwn(obj, key) {
  return Object.prototype.hasOwnProperty.call(obj, key);
}

/** A JSON-RPC id usable on a request (number | string | null). */
function isValidRequestId(id) {
  return id === null || typeof id === 'string' || (typeof id === 'number' && Number.isFinite(id));
}

/**
 * Parse and validate a header block (bytes before the CRLFCRLF terminator).
 * Returns { contentLength } or throws an Error whose message is safe to log.
 */
function parseHeaderBlock(block, maxMessageBytes) {
  const limit = maxMessageBytes === undefined ? MAX_MESSAGE_BYTES : maxMessageBytes;
  const text = block.toString('latin1');
  const lines = text.length === 0 ? [] : text.split('\r\n');
  let contentLength = -1;
  let seen = 0;
  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    if (line.length === 0) throw new Error('empty header line');
    for (let k = 0; k < line.length; k++) {
      const c = line.charCodeAt(k);
      if (c > 0x7e || (c < 0x20 && c !== 0x09)) throw new Error('non-ASCII or control byte in header');
    }
    const colon = line.indexOf(':');
    if (colon <= 0) throw new Error('malformed header line: ' + JSON.stringify(line.slice(0, 40)));
    const name = line.slice(0, colon).trim();
    const value = line.slice(colon + 1).trim();
    if (name.length === 0) throw new Error('empty header name');
    if (name.toLowerCase() === 'content-length') {
      seen += 1;
      if (seen > 1) throw new Error('duplicate Content-Length header');
      if (!/^[0-9]+$/.test(value)) throw new Error('invalid Content-Length value');
      const n = Number(value);
      if (!Number.isFinite(n) || n > limit) throw new Error('Content-Length exceeds maximum message size (' + limit + ' bytes)');
      contentLength = n;
    }
    // Any other header (Content-Type, ...) is ignored.
  }
  if (contentLength < 0) throw new Error('missing Content-Length header');
  return { contentLength };
}

/**
 * Incremental frame decoder.
 *
 * options.onFrame(Buffer)  — called once per complete body (exactly N bytes).
 * options.onFatal(Error)   — called once on a fatal framing error; the decoder
 *                            stops permanently (no resynchronisation is tried).
 *
 * Header limit: the terminating CRLFCRLF must complete within maxHeaderBytes.
 * Body limit: Content-Length must be <= maxMessageBytes.
 */
function createFrameDecoder(options) {
  const opts = options || {};
  const onFrame = typeof opts.onFrame === 'function' ? opts.onFrame : function () {};
  const onFatal = typeof opts.onFatal === 'function' ? opts.onFatal : function () {};
  const maxHeaderBytes = opts.maxHeaderBytes === undefined ? MAX_HEADER_BYTES : opts.maxHeaderBytes;
  const maxMessageBytes = opts.maxMessageBytes === undefined ? MAX_MESSAGE_BYTES : opts.maxMessageBytes;

  let dead = false;
  let headerBuf = Buffer.alloc(0);
  let bodyChunks = [];
  let bodyBytes = 0;
  let bodyExpected = -1;

  function fatal(message) {
    if (dead) return;
    dead = true;
    const err = new Error('LSP framing error: ' + message);
    err.code = 'LSP_FRAME_FATAL';
    try {
      onFatal(err);
    } catch (_) {
      /* a fatal listener must never crash the decoder */
    }
  }

  function hasBareLf(buf) {
    for (let i = 0; i < buf.length; i++) {
      if (buf[i] === 10 && (i === 0 || buf[i - 1] !== 13)) return true;
    }
    return false;
  }

  function feed(chunk) {
    if (dead || chunk === undefined || chunk === null) return;
    let buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    if (buf.length === 0) return;
    while (buf.length > 0 && !dead) {
      if (bodyExpected >= 0) {
        const need = bodyExpected - bodyBytes;
        const take = Math.min(need, buf.length);
        if (take > 0) {
          bodyChunks.push(take === buf.length ? buf : buf.slice(0, take));
          bodyBytes += take;
          buf = buf.slice(take);
        }
        if (bodyBytes === bodyExpected) {
          const body = bodyChunks.length === 0
            ? Buffer.alloc(0)
            : bodyChunks.length === 1
              ? bodyChunks[0]
              : Buffer.concat(bodyChunks, bodyBytes);
          bodyChunks = [];
          bodyBytes = 0;
          bodyExpected = -1;
          onFrame(body);
        }
        continue;
      }

      // ---- header state ----
      headerBuf = headerBuf.length === 0 ? buf : Buffer.concat([headerBuf, buf]);
      buf = Buffer.alloc(0);
      const endIdx = headerBuf.indexOf(HEADER_END);
      if (endIdx === -1) {
        if (hasBareLf(headerBuf)) {
          fatal('header lines must be terminated with CRLF');
          return;
        }
        if (headerBuf.length > maxHeaderBytes) {
          fatal('header block exceeds ' + maxHeaderBytes + ' bytes without CRLFCRLF');
          return;
        }
        return; // wait for more bytes
      }
      const headerBlock = headerBuf.slice(0, endIdx);
      if (hasBareLf(headerBlock)) {
        fatal('header lines must be terminated with CRLF');
        return;
      }
      if (endIdx > maxHeaderBytes) {
        fatal('header block exceeds ' + maxHeaderBytes + ' bytes');
        return;
      }
      const rest = headerBuf.slice(endIdx + HEADER_END.length);
      headerBuf = Buffer.alloc(0);
      let parsed;
      try {
        parsed = parseHeaderBlock(headerBlock, maxMessageBytes);
      } catch (err) {
        fatal(err.message);
        return;
      }
      bodyExpected = parsed.contentLength;
      bodyChunks = [];
      bodyBytes = 0;
      buf = rest;
      if (bodyExpected === 0) {
        bodyExpected = -1;
        onFrame(Buffer.alloc(0));
      }
    }
  }

  return {
    feed,
    isDead() { return dead; },
    reset() {
      dead = false;
      headerBuf = Buffer.alloc(0);
      bodyChunks = [];
      bodyBytes = 0;
      bodyExpected = -1;
    }
  };
}

/** Encode one message as a complete Content-Length frame (Buffer). */
function encodeFrame(message) {
  const json = JSON.stringify(message);
  if (typeof json !== 'string') throw new TypeError('message is not JSON-serializable');
  const body = Buffer.from(json, 'utf8');
  const header = Buffer.from('Content-Length: ' + body.length + '\r\n\r\n', 'ascii');
  return Buffer.concat([header, body]);
}

function makeResponse(id, result) {
  return { jsonrpc: '2.0', id, result };
}

function makeError(id, code, message, data) {
  const error = { code, message };
  if (data !== undefined) error.data = data;
  return { jsonrpc: '2.0', id, error };
}

function makeNotification(method, params) {
  const msg = { jsonrpc: '2.0', method };
  if (params !== undefined) msg.params = params;
  return msg;
}

function makeRequest(id, method, params) {
  const msg = { jsonrpc: '2.0', id, method };
  if (params !== undefined) msg.params = params;
  return msg;
}

/**
 * Classify a parsed JSON value (§4.8):
 *   { kind: 'request', id, method, params, hasParams }
 *   { kind: 'notification', method, params, hasParams }
 *   { kind: 'response', id, message }        // client → server response (ignored)
 *   { kind: 'invalid', id, reason }          // id is the echoable id or null
 */
function classifyMessage(message) {
  if (Array.isArray(message)) return { kind: 'invalid', id: null, reason: 'batch arrays are not supported' };
  if (message === null || typeof message !== 'object') return { kind: 'invalid', id: null, reason: 'message is not an object' };
  const hasMethod = hasOwn(message, 'method');
  const hasId = hasOwn(message, 'id');
  const echoableId = hasId && isValidRequestId(message.id) ? message.id : null;

  if (message.jsonrpc !== '2.0') return { kind: 'invalid', id: echoableId, reason: 'jsonrpc must be "2.0"' };

  if (hasMethod) {
    if (typeof message.method !== 'string' || message.method.length === 0) {
      return { kind: 'invalid', id: echoableId, reason: 'method must be a non-empty string' };
    }
    const hasParams = hasOwn(message, 'params');
    if (hasId) {
      if (!isValidRequestId(message.id)) return { kind: 'invalid', id: null, reason: 'invalid request id type' };
      return { kind: 'request', id: message.id, method: message.method, params: message.params, hasParams };
    }
    return { kind: 'notification', method: message.method, params: message.params, hasParams };
  }

  if (hasId && (hasOwn(message, 'result') || hasOwn(message, 'error'))) {
    return { kind: 'response', id: message.id, message };
  }
  return { kind: 'invalid', id: echoableId, reason: 'missing method' };
}

module.exports = {
  ERROR_CODES,
  HEADER_END,
  isValidRequestId,
  parseHeaderBlock,
  createFrameDecoder,
  encodeFrame,
  makeResponse,
  makeError,
  makeNotification,
  makeRequest,
  classifyMessage
};
