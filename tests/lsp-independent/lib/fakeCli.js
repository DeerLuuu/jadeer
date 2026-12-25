'use strict';

// Deterministic fake native-CLI children used through the official
// createServer({ spawnImpl }) seam. No production code is replaced.

const { EventEmitter } = require('events');
const { PassThrough } = require('stream');
const childProcess = require('child_process');
const fs = require('fs');
const path = require('path');

let nextPid = 910000;

class FakeChild extends EventEmitter {
  constructor(call) {
    super();
    this.call = call;
    this.stdout = new PassThrough();
    this.stderr = new PassThrough();
    this.stdin = new PassThrough();
    this.pid = nextPid++;
    this.exitCode = null;
    this.killed = false;
    this.signals = [];
    this.ended = false;
    this.autoCloseOnKill = true;
    this.killDelayMs = 0;
  }

  writeStdout(data) {
    this.stdout.write(Buffer.isBuffer(data) ? data : Buffer.from(String(data), 'utf8'));
  }

  writeStderr(data) {
    this.stderr.write(Buffer.isBuffer(data) ? data : Buffer.from(String(data), 'utf8'));
  }

  finish(code, signal) {
    if (this.ended) return;
    this.ended = true;
    this.exitCode = code;
    setImmediate(() => this.emit('close', code === undefined ? null : code, signal || null));
  }

  kill(signal) {
    const sig = signal || 'SIGTERM';
    this.killed = true;
    this.signals.push(sig);
    if (this.call) { this.call.killed = true; this.call.signals.push(sig); }
    if (typeof this.onKill === 'function') {
      try { this.onKill(sig); } catch (_) { /* ignore */ }
    }
    if (!this.ended && this.autoCloseOnKill) {
      const close = () => this.finish(null, sig);
      if (this.killDelayMs > 0) setTimeout(close, this.killDelayMs);
      else setImmediate(close);
    }
    return true;
  }
}

/**
 * script(call, child, index): decides how the fake CLI behaves for this spawn.
 * call = { exe, args, opts, argv, startedAt, endedAt, exitCode, killed, index }
 */
function createScriptedSpawn(script) {
  const calls = [];
  let active = 0;
  let maxActive = 0;
  const activeByEntry = new Map();
  const maxActiveByEntry = new Map();

  function spawnImpl(exe, args, opts) {
    const call = {
      exe,
      args: Array.isArray(args) ? args.slice() : [],
      opts: opts ? Object.assign({}, opts) : {},
      startedAt: Date.now(),
      endedAt: null,
      exitCode: null,
      killed: false,
      signals: [],
      index: calls.length
    };
    calls.push(call);
    const child = new FakeChild(call);
    call.child = child;
    active += 1;
    call.activeAtStart = active;
    if (active > maxActive) maxActive = active;
    const entry = call.args[1];
    activeByEntry.set(entry, (activeByEntry.get(entry) || 0) + 1);
    const cur = activeByEntry.get(entry);
    if (!maxActiveByEntry.has(entry) || cur > maxActiveByEntry.get(entry)) maxActiveByEntry.set(entry, cur);
    const origFinish = child.finish.bind(child);
    child.finish = (code, signal) => {
      if (child.ended) return;
      call.endedAt = Date.now();
      call.exitCode = code === undefined ? null : code;
      active -= 1;
      activeByEntry.set(entry, Math.max(0, (activeByEntry.get(entry) || 1) - 1));
      origFinish(code, signal);
    };
    child.on('close', () => {
      call.childClosedAt = Date.now();
      if (call.endedAt === null) { call.endedAt = call.childClosedAt; active -= 1; activeByEntry.set(entry, Math.max(0, (activeByEntry.get(entry) || 1) - 1)); }
    });
    child.on('kill', () => {});
    try {
      script(call, child, call.index);
    } catch (err) {
      child.writeStderr('fake script error: ' + (err && err.stack || err));
      child.finish(1);
    }
    return child;
  }

  return {
    spawnImpl,
    calls,
    get active() { return active; },
    get maxActive() { return maxActive; },
    maxActiveFor(entry) { return maxActiveByEntry.get(entry) || 0; }
  };
}

/** Script helper: reply with a document then exit with `code`. */
function respondDocument(child, doc, exitCode, delayMs, stderrText) {
  const send = () => {
    if (stderrText) child.writeStderr(stderrText);
    child.writeStdout(typeof doc === 'string' || Buffer.isBuffer(doc) ? doc : JSON.stringify(doc));
    child.finish(exitCode === undefined ? 0 : exitCode, null);
  };
  if (delayMs && delayMs > 0) setTimeout(send, delayMs);
  else setImmediate(send);
}

/** Build a schemaVersion 1 document from diagnostic entries. */
function makeDoc(options) {
  const o = options || {};
  const diagnostics = Array.isArray(o.diagnostics) ? o.diagnostics : [];
  const errors = diagnostics.filter((d) => d.severity === 'error').length;
  const warnings = diagnostics.filter((d) => d.severity === 'warning').length;
  const notes = diagnostics.filter((d) => d.severity === 'note').length;
  const mode = o.mode || 'single';
  return {
    schemaVersion: 1,
    ok: errors === 0,
    entry: o.entry || 'C:/tmp/fake/main.jde',
    mode,
    semaRoot: mode === 'project' ? (o.semaRoot || 'C:/tmp/fake') : null,
    module: o.module || 'main',
    summary: { errors, warnings, notes, total: diagnostics.length },
    diagnostics
  };
}

function diag(overrides) {
  return Object.assign({
    severity: 'error',
    phase: 'sema',
    code: 'UndefinedName',
    message: "undefined name 'undefined_name'",
    module: 'main'
  }, overrides || {});
}

function okDoc(entry) {
  return makeDoc({ entry: entry || 'C:/tmp/fake/main.jde' });
}

/** Wrap the real child_process.spawn and record argv/cwd/env/options/concurrency. */
function createRealSpawnRecorder() {
  const calls = [];
  let active = 0;
  let maxActive = 0;
  const activeByEntry = new Map();
  const maxActiveByEntry = new Map();
  function spawnImpl(exe, args, opts) {
    const call = {
      exe,
      args: Array.isArray(args) ? args.slice() : [],
      opts: opts ? { shell: opts.shell, windowsHide: opts.windowsHide, cwd: opts.cwd, env: opts.env, stdio: opts.stdio } : {},
      startedAt: Date.now(),
      endedAt: null,
      exitCode: null,
      killed: false,
      signals: [],
      index: calls.length,
      real: true
    };
    calls.push(call);
    // facts observed at spawn time (temp shadow entries disappear after cleanup)
    try { call.entryIsFileAtSpawn = fs.statSync(args[1]).isFile(); } catch (_) { call.entryIsFileAtSpawn = false; }
    const rootIdx = args.indexOf('--sema-root');
    if (rootIdx >= 0) {
      try { call.rootIsDirAtSpawn = fs.statSync(args[rootIdx + 1]).isDirectory(); } catch (_) { call.rootIsDirAtSpawn = false; }
      try {
        const rel = path.relative(path.resolve(args[rootIdx + 1]), path.resolve(args[1]));
        call.entryUnderRootAtSpawn = rel !== '' && !rel.startsWith('..') && !path.isAbsolute(rel);
      } catch (_) { call.entryUnderRootAtSpawn = false; }
    }
    const child = childProcess.spawn(exe, args, opts);
    call.pid = child.pid;
    active += 1;
    if (active > maxActive) maxActive = active;
    const entry = call.args[1];
    activeByEntry.set(entry, (activeByEntry.get(entry) || 0) + 1);
    const cur = activeByEntry.get(entry);
    if (!maxActiveByEntry.has(entry) || cur > maxActiveByEntry.get(entry)) maxActiveByEntry.set(entry, cur);
    const origKill = child.kill.bind(child);
    child.kill = (sig) => { call.killed = true; call.signals.push(sig || 'SIGTERM'); return origKill(sig); };
    child.on('close', (code, signal) => {
      call.endedAt = Date.now();
      call.exitCode = code;
      call.signal = signal;
      active -= 1;
      activeByEntry.set(entry, Math.max(0, (activeByEntry.get(entry) || 1) - 1));
    });
    child.on('error', (err) => {
      call.spawnError = err && err.code ? err.code : String(err);
      if (call.endedAt === null) {
        call.endedAt = Date.now();
        active -= 1;
        activeByEntry.set(entry, Math.max(0, (activeByEntry.get(entry) || 1) - 1));
      }
    });
    return child;
  }
  return {
    spawnImpl,
    calls,
    get active() { return active; },
    get maxActive() { return maxActive; },
    maxActiveFor(entry) { return maxActiveByEntry.get(entry) || 0; }
  };
}

module.exports = { FakeChild, createScriptedSpawn, createRealSpawnRecorder, respondDocument, makeDoc, diag, okDoc };
