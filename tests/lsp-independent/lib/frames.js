'use strict';

// Independent implementation of the LSP base-protocol framing (Content-Length
// over a byte stream). Written for t5 verification only: it deliberately does
// NOT require lsp/jsonrpc.js so that encoder and decoder bugs in the
// production module cannot hide behind themselves.

const HEADER_TERMINATOR = Buffer.from('\r\n\r\n', 'ascii');

function encode(message) {
  const body = Buffer.from(JSON.stringify(message), 'utf8');
  return Buffer.concat([
    Buffer.from('Content-Length: ' + body.length + '\r\n\r\n', 'ascii'),
    body
  ]);
}

function encodeBody(bodyBuffer) {
  const body = Buffer.isBuffer(bodyBuffer) ? bodyBuffer : Buffer.from(bodyBuffer);
  return Buffer.concat([
    Buffer.from('Content-Length: ' + body.length + '\r\n\r\n', 'ascii'),
    body
  ]);
}

/** Strictly parse a buffer that is expected to contain only complete frames. */
function parseAllStrict(buffer) {
  let offset = 0;
  const frames = [];
  while (offset < buffer.length) {
    const end = buffer.indexOf(HEADER_TERMINATOR, offset);
    if (end === -1) throw new Error('trailing bytes without CRLFCRLF at offset ' + offset);
    const head = buffer.slice(offset, end).toString('latin1');
    let contentLength = null;
    for (const line of head.split('\r\n')) {
      const m = /^content-length\s*:\s*(\d+)\s*$/i.exec(line);
      if (m) {
        if (contentLength !== null) throw new Error('duplicate Content-Length');
        contentLength = Number(m[1]);
      } else if (line.trim().length > 0 && !/^[A-Za-z0-9-]+\s*:/.test(line)) {
        throw new Error('malformed header line: ' + JSON.stringify(line));
      }
    }
    if (contentLength === null) throw new Error('missing Content-Length at offset ' + offset);
    const bodyStart = end + 4;
    const bodyEnd = bodyStart + contentLength;
    if (bodyEnd > buffer.length) throw new Error('truncated body: need ' + contentLength + ' bytes, have ' + (buffer.length - bodyStart));
    frames.push({
      headerBytes: end - offset + 4,
      contentLength,
      body: buffer.slice(bodyStart, bodyEnd),
      message: JSON.parse(buffer.slice(bodyStart, bodyEnd).toString('utf8'))
    });
    offset = bodyEnd;
  }
  return frames;
}

/**
 * Incremental parser used for live sessions. It never resynchronises: any
 * byte that is not part of a well-formed frame is reported as an error.
 */
class StrictStreamParser {
  constructor(options) {
    const o = options || {};
    this.onFrame = typeof o.onFrame === 'function' ? o.onFrame : function () {};
    this.onError = typeof o.onError === 'function' ? o.onError : function () {};
    this.buf = Buffer.alloc(0);
    this.bytes = 0;
    this.frames = 0;
    this.errors = [];
    this.dead = false;
  }

  push(chunk) {
    const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    this.bytes += buf.length;
    if (this.dead) return;
    this.buf = this.buf.length === 0 ? buf : Buffer.concat([this.buf, buf]);
    this._drain();
  }

  _drain() {
    while (true) {
      const end = this.buf.indexOf(HEADER_TERMINATOR);
      if (end === -1) {
        if (this.buf.length > 64 * 1024) this._fail('no header terminator in first 64 KiB');
        return;
      }
      const head = this.buf.slice(0, end).toString('latin1');
      let contentLength = null;
      for (const line of head.split('\r\n')) {
        const m = /^content-length\s*:\s*(\d+)\s*$/i.exec(line);
        if (m) {
          if (contentLength !== null) { this._fail('duplicate Content-Length'); return; }
          contentLength = Number(m[1]);
        } else if (line.trim().length > 0 && !/^[A-Za-z0-9-]+\s*:/.test(line)) {
          this._fail('malformed header line ' + JSON.stringify(line));
          return;
        }
      }
      if (contentLength === null) { this._fail('missing Content-Length'); return; }
      if (contentLength > 32 * 1024 * 1024) { this._fail('Content-Length exceeds 32 MiB'); return; }
      if (this.buf.length < end + 4 + contentLength) return;
      const body = this.buf.slice(end + 4, end + 4 + contentLength);
      this.buf = this.buf.slice(end + 4 + contentLength);
      this.frames += 1;
      let message;
      try {
        message = JSON.parse(body.toString('utf8'));
      } catch (err) {
        this._fail('frame body is not valid JSON: ' + err.message);
        return;
      }
      this.onFrame(message, body);
    }
  }

  _fail(message) {
    this.errors.push(message);
    this.dead = true;
    this.onError(new Error(message));
  }
}

module.exports = { encode, encodeBody, parseAllStrict, StrictStreamParser, HEADER_TERMINATOR };
