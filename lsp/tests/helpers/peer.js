'use strict';

// Test-side peer: reads strict Content-Length frames from a readable stream,
// sends encoded frames to a writable stream and offers predicate-based waits.
// Every message can be consumed by at most one waitFor() call.

const { createFrameDecoder, encodeFrame } = require('../../jsonrpc');

function createPeer(readable, writable) {
  const messages = [];
  const waiters = [];
  const rawChunks = [];
  const consumed = new Set();
  let fatal = null;
  let ended = false;

  const decoder = createFrameDecoder({
    onFrame(body) {
      let msg;
      try {
        msg = JSON.parse(body.toString('utf8'));
      } catch (err) {
        msg = { __unparsable: body.toString('utf8') };
      }
      messages.push(msg);
      flush();
    },
    onFatal(err) {
      fatal = err;
      rejectAll(new Error('peer hit a fatal framing error: ' + err.message));
    }
  });

  readable.on('data', (chunk) => {
    rawChunks.push(Buffer.from(chunk));
    decoder.feed(chunk);
  });
  readable.on('end', () => { ended = true; });

  function rejectAll(message) {
    while (waiters.length > 0) {
      const wa = waiters.shift();
      clearTimeout(wa.timer);
      wa.reject(new Error(message));
    }
  }

  function flush() {
    for (let w = 0; w < waiters.length;) {
      const wa = waiters[w];
      let found = -1;
      for (let i = 0; i < messages.length; i++) {
        if (consumed.has(i)) continue;
        let ok = false;
        try { ok = !!wa.predicate(messages[i]); } catch (_) { ok = false; }
        if (ok) { found = i; break; }
      }
      if (found === -1) { w += 1; continue; }
      consumed.add(found);
      waiters.splice(w, 1);
      clearTimeout(wa.timer);
      wa.resolve(messages[found]);
    }
  }

  function waitFor(predicate, options) {
    const o = options || {};
    const timeoutMs = o.timeoutMs === undefined ? 5000 : o.timeoutMs;
    const label = o.label || 'message';
    return new Promise((resolve, reject) => {
      const waiter = { predicate, resolve, reject, timer: null };
      waiter.timer = setTimeout(() => {
        const idx = waiters.indexOf(waiter);
        if (idx !== -1) waiters.splice(idx, 1);
        const recent = messages.slice(-8).map((m) => JSON.stringify(m).slice(0, 300)).join('\n');
        reject(new Error('timed out after ' + timeoutMs + ' ms waiting for ' + label +
          '; recent messages:\n' + recent + (fatal ? '\nframing fatal: ' + fatal.message : '')));
      }, timeoutMs);
      waiters.push(waiter);
      flush();
    });
  }

  return {
    messages,
    waitFor,
    send(message) {
      writable.write(encodeFrame(message));
    },
    sendRaw(data) {
      writable.write(data);
    },
    rawStdout() {
      return Buffer.concat(rawChunks);
    },
    resetRaw() {
      rawChunks.length = 0;
    },
    isEnded() { return ended; },
    getFatal() { return fatal; },
    decoder
  };
}

/**
 * Strictly parse a byte buffer as a sequence of Content-Length frames.
 * Throws on any byte that is not part of a well-formed frame. Returns the
 * parsed message objects.
 */
function strictParseFrames(buffer) {
  const messages = [];
  let offset = 0;
  while (offset < buffer.length) {
    const idx = buffer.indexOf(Buffer.from('\r\n\r\n', 'ascii'), offset);
    if (idx === -1) throw new Error('strict parser: missing CRLFCRLF at byte ' + offset);
    const header = buffer.slice(offset, idx).toString('latin1');
    const m = /^Content-Length: ([0-9]+)$/.exec(header);
    if (!m) throw new Error('strict parser: unexpected header block ' + JSON.stringify(header.slice(0, 120)));
    const len = Number(m[1]);
    const start = idx + 4;
    if (buffer.length < start + len) throw new Error('strict parser: truncated frame body');
    const body = buffer.slice(start, start + len).toString('utf8');
    messages.push(JSON.parse(body));
    offset = start + len;
  }
  return messages;
}

module.exports = { createPeer, strictParseFrames };
