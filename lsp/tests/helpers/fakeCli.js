'use strict';

// A deterministic child_process.spawn stand-in used by nativeCheck/diagnostics
// tests (in-process createServer({spawnImpl}) — no executable stubs needed).

const { EventEmitter } = require('events');

/**
 * createFakeCli(handler) → { spawnImpl, calls, setHandler }
 * handler(call) returns a spec:
 *   { stdout, stderr, exitCode, signal, delayMs, closeDelayMs, hang,
 *     killBehavior: 'close'|'ignore'|'sigkill-only', error: {code,message},
 *     emitCloseAfterError, manual, onSpawn(child, call) }
 */
function createFakeCli(handler) {
  let currentHandler = typeof handler === 'function' ? handler : () => ({ stdout: '', exitCode: 0 });
  const calls = [];

  function spawnImpl(command, args, options) {
    const call = {
      command,
      args: Array.isArray(args) ? args.slice() : [],
      options: options && typeof options === 'object' ? Object.assign({}, options) : options,
      child: null
    };
    calls.push(call);
    let spec;
    try {
      spec = currentHandler(call);
    } catch (err) {
      spec = { error: err };
    }
    if (!spec || typeof spec !== 'object') spec = { stdout: '', exitCode: 0 };
    const child = makeChild(spec, call);
    call.child = child;
    return child;
  }

  return {
    spawnImpl,
    calls,
    setHandler(fn) { currentHandler = fn; }
  };
}

function makeChild(spec, call) {
  const child = new EventEmitter();
  child.stdout = new EventEmitter();
  child.stderr = new EventEmitter();
  child.killSignals = [];
  child.closed = false;
  child.killed = false;
  child._spec = spec;
  let closeEmitted = false;

  function emitClose(code, signal) {
    if (closeEmitted) return;
    closeEmitted = true;
    child.closed = true;
    child.emit('close', code, signal === undefined ? null : signal);
  }
  child._emitClose = emitClose;

  child.kill = function kill(sig) {
    const s = sig || 'SIGTERM';
    child.killSignals.push(s);
    child.killed = true;
    const behavior = spec.killBehavior || 'close';
    if (behavior === 'ignore') return true;
    if (behavior === 'sigkill-only' && s !== 'SIGKILL') return true;
    const t = setTimeout(() => emitClose(null, s), spec.killCloseDelayMs === undefined ? 0 : spec.killCloseDelayMs);
    if (t && typeof t.unref === 'function') { /* keep referenced so tests observe it */ }
    return true;
  };

  if (typeof spec.onSpawn === 'function') {
    try { spec.onSpawn(child, call); } catch (_) { /* test callback error surfaces later */ }
  }

  if (spec.error) {
    const t = setTimeout(() => {
      const base = typeof spec.error === 'string' ? { message: spec.error } : spec.error;
      const err = new Error(base.message || base.code || 'fake spawn error');
      if (base.code) err.code = base.code;
      child.emit('error', err);
      if (spec.emitCloseAfterError) {
        const t2 = setTimeout(() => emitClose(base.code === 'ENOENT' ? -4058 : -1, null), 0);
        if (t2 && typeof t2.unref === 'function') t2.unref();
      }
    }, spec.errorDelayMs || 0);
    return child;
  }

  if (spec.manual) return child;

  const delay = spec.delayMs || 0;
  const t = setTimeout(() => {
    if (spec.stdout !== undefined && spec.stdout !== null && spec.stdout.length > 0) {
      child.stdout.emit('data', Buffer.isBuffer(spec.stdout) ? spec.stdout : Buffer.from(spec.stdout, 'utf8'));
    }
    if (spec.stderr !== undefined && spec.stderr !== null && spec.stderr.length > 0) {
      child.stderr.emit('data', Buffer.isBuffer(spec.stderr) ? spec.stderr : Buffer.from(spec.stderr, 'utf8'));
    }
    if (!spec.hang) {
      const t2 = setTimeout(() => emitClose(spec.exitCode === undefined ? 0 : spec.exitCode, spec.signal || null), spec.closeDelayMs || 0);
      if (t2 && typeof t2.unref === 'function') t2.unref();
    }
  }, delay);
  return child;
}

module.exports = { createFakeCli, makeChild };
