'use strict';

// Test-side LSP peer. Two flavours share one message-tracking implementation:
//   spawnRealServer(options)  -> real `node lsp/server.js --stdio` subprocess
//   startInProcessServer(o)   -> createServer() with PassThrough streams and an
//                                injectable spawnImpl (the contract's official
//                                seam for timeout / crash / bad-output tests).
// Both are driven by bytes produced by lib/frames.js.

const { spawn } = require('child_process');
const { PassThrough } = require('stream');
const path = require('path');
const frames = require('./frames');

const REPO_ROOT = path.resolve(__dirname, '..', '..', '..');
const SERVER_PATH = path.join(REPO_ROOT, 'lsp', 'server.js');
const CLIENT_PATH = path.join(REPO_ROOT, 'lsp', 'client.js');

const DEFAULT_CAPABILITIES = {
  general: { positionEncodings: ['utf-16'] },
  textDocument: {
    completion: { completionItem: { snippetSupport: true, documentationFormat: ['markdown'] } },
    hover: { contentFormat: ['markdown'] },
    publishDiagnostics: { versionSupport: true }
  }
};

function initializeParams(initializationOptions) {
  const opts = Object.assign({
    cliPath: 'jadeer',
    enableDiagnostics: false,
    diagnosticDebounceMs: 0,
    checkTimeoutMs: 10000,
    maxDocumentChars: 400000
  }, initializationOptions || {});
  return {
    processId: process.pid,
    clientInfo: { name: 'jadeer-t5-independent', version: '1.0.0' },
    rootUri: null,
    workspaceFolders: null,
    capabilities: DEFAULT_CAPABILITIES,
    initializationOptions: opts
  };
}

class Peer {
  constructor(channels, meta) {
    this.stdin = channels.stdin;
    this.stdout = channels.stdout;
    this.stderr = channels.stderr;
    this.meta = meta || {};
    this.stdoutRaw = '';
    this.stdoutBuffers = [];
    this.stderrText = '';
    this.events = [];
    this.messages = [];
    this.framesSeen = 0;
    this.duplicateResponses = [];
    this.waiters = [];
    this.consumed = new Set();
    this.closed = false;
    this.strictErrors = [];
    this.parser = new frames.StrictStreamParser({
      onFrame: (message) => this._onMessage(message),
      onError: (err) => { this.strictErrors.push(err.message); }
    });
    this.stdout.on('data', (chunk) => {
      this.stdoutBuffers.push(chunk);
      this.stdoutRaw += chunk.toString('latin1');
      this.parser.push(chunk);
    });
    this.stderr.on('data', (chunk) => { this.stderrText += chunk.toString('utf8'); });
  }

  _onMessage(message) {
    this.framesSeen += 1;
    const index = this.messages.length;
    this.messages.push(message);
    this.events.push(message);
    const pending = this.waiters.slice();
    for (const w of pending) {
      let hit = false;
      try { hit = w.predicate(message); } catch (_) { hit = false; }
      if (hit) {
        this.waiters.splice(this.waiters.indexOf(w), 1);
        this.consumed.add(index);
        clearTimeout(w.timer);
        w.resolve(message);
      }
    }
  }

  send(message) {
    this.stdin.write(frames.encode(message));
    return message;
  }

  sendRaw(buffer) {
    this.stdin.write(buffer);
    return buffer;
  }

  notify(method, params) {
    const msg = { jsonrpc: '2.0', method };
    if (params !== undefined) msg.params = params;
    return this.send(msg);
  }

  request(method, params, id) {
    const msg = { jsonrpc: '2.0', id, method };
    if (params !== undefined) msg.params = params;
    return this.send(msg);
  }

  waitFor(predicate, timeoutMs, label) {
    // First look at messages that already arrived (and were not consumed by an
    // earlier wait). This makes prompt replies safe to await after sending.
    for (let i = 0; i < this.messages.length; i++) {
      if (this.consumed.has(i)) continue;
      let hit = false;
      try { hit = predicate(this.messages[i]); } catch (_) { hit = false; }
      if (hit) {
        this.consumed.add(i);
        return Promise.resolve(this.messages[i]);
      }
    }
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        const i = this.waiters.indexOf(waiter);
        if (i !== -1) this.waiters.splice(i, 1);
        reject(new Error('timeout waiting for ' + (label || 'message') + ' after ' + timeoutMs + ' ms; stderr tail: ' + this.stderrText.slice(-500)));
      }, timeoutMs);
      if (timer.unref) timer.unref();
      const waiter = { predicate, resolve, timer };
      this.waiters.push(waiter);
    });
  }

  waitResponse(id, timeoutMs) {
    const key = JSON.stringify(id);
    return this.waitFor((m) => m && typeof m === 'object' && !Array.isArray(m) &&
      Object.prototype.hasOwnProperty.call(m, 'id') && JSON.stringify(m.id) === key &&
      !Object.prototype.hasOwnProperty.call(m, 'method'), timeoutMs === undefined ? 8000 : timeoutMs, 'response ' + key);
  }

  waitDiagnostics(uri, predicate, timeoutMs) {
    return this.waitFor((m) => m && m.method === 'textDocument/publishDiagnostics' && m.params && m.params.uri === uri &&
      (!predicate || predicate(m.params)), timeoutMs === undefined ? 8000 : timeoutMs, 'publishDiagnostics ' + uri);
  }

  diagnosticsFor(uri) {
    return this.messages.filter((m) => m && m.method === 'textDocument/publishDiagnostics' && m.params && m.params.uri === uri);
  }

  responseMessages() {
    return this.messages.filter((m) => m && typeof m === 'object' && !Array.isArray(m) &&
      Object.prototype.hasOwnProperty.call(m, 'id') && !Object.prototype.hasOwnProperty.call(m, 'method'));
  }

  responsesWithId(id) {
    const key = JSON.stringify(id);
    return this.responseMessages().filter((m) => JSON.stringify(m.id) === key);
  }

  async initialize(options) {
    this.request('initialize', initializeParams(options), 1);
    const res = await this.waitResponse(1, 10000);
    if (res && res.result) this.notify('initialized', {});
    return res;
  }

  async open(uri, text, version, languageId) {
    this.notify('textDocument/didOpen', { textDocument: { uri, languageId: languageId || 'jadeer', version: version || 1, text } });
  }

  change(uri, version, text) {
    this.notify('textDocument/didChange', { textDocument: { uri, version }, contentChanges: [{ text }] });
  }

  save(uri) {
    this.notify('textDocument/didSave', { textDocument: { uri } });
  }

  close(uri) {
    this.notify('textDocument/didClose', { textDocument: { uri } });
  }

  hasStrictErrors() {
    return this.strictErrors.length > 0 || this.parser.errors.length > 0;
  }

  stdoutBytes() {
    return this.stdoutBuffers.reduce((n, b) => n + b.length, 0);
  }

  stdoutAll() {
    return Buffer.concat(this.stdoutBuffers);
  }
}

function spawnRealServer(options) {
  const o = options || {};
  const argv = Array.isArray(o.argv) ? o.argv : ['--stdio'];
  const proc = spawn(process.execPath, [SERVER_PATH].concat(argv), {
    cwd: o.cwd || REPO_ROOT,
    windowsHide: true,
    shell: false,
    stdio: ['pipe', 'pipe', 'pipe'],
    env: o.env || process.env
  });
  const peer = new Peer({ stdin: proc.stdin, stdout: proc.stdout, stderr: proc.stderr }, { proc, kind: 'process' });
  peer.proc = proc;
  peer.pid = proc.pid;
  peer.exitPromise = new Promise((resolve) => {
    let resolved = false;
    const done = (code, signal) => {
      if (resolved) return;
      resolved = true;
      peer.exitInfo = { code, signal, at: Date.now() };
      resolve(peer.exitInfo);
    };
    proc.on('close', done);
    proc.on('error', (err) => { peer.spawnError = err; done(null, null); });
  });
  peer.waitExit = (timeoutMs) => Promise.race([
    peer.exitPromise.then((info) => ({ exited: true, info })),
    new Promise((resolve) => { const t = setTimeout(() => resolve({ exited: false }), timeoutMs || 5000); if (t.unref) t.unref(); })
  ]);
  peer.kill = (signal) => { try { proc.kill(signal || 'SIGKILL'); } catch (_) { /* gone */ } };
  peer.dispose = () => { try { proc.kill('SIGKILL'); } catch (_) { /* gone */ } };
  return peer;
}

function startInProcessServer(options) {
  const o = options || {};
  // Resolve lazily to keep the suite importable if the production module is broken.
  const { createServer } = require(SERVER_PATH);
  const stdin = new PassThrough();
  const stdout = new PassThrough();
  const stderr = new PassThrough();
  let resolveExit;
  const exitPromise = new Promise((resolve) => { resolveExit = resolve; });
  const serverOptions = {
    stdin,
    stdout,
    stderr,
    spawnImpl: o.spawnImpl,
    exit: (code) => { resolveExit({ code, at: Date.now() }); }
  };
  if (o.features !== undefined) serverOptions.features = o.features;
  const server = createServer(serverOptions);
  const peer = new Peer({ stdin, stdout, stderr }, { kind: 'in-process' });
  peer.server = server;
  peer.exitPromise = exitPromise;
  peer.waitExit = (timeoutMs) => Promise.race([
    exitPromise.then((info) => ({ exited: true, info })),
    new Promise((resolve) => { const t = setTimeout(() => resolve({ exited: false }), timeoutMs || 5000); if (t.unref) t.unref(); })
  ]);
  peer.kill = () => peer.dispose();
  peer.dispose = () => {
    try { server.dispose(); } catch (_) { /* ignore */ }
  };
  server.start();
  return peer;
}

module.exports = {
  REPO_ROOT,
  SERVER_PATH,
  CLIENT_PATH,
  DEFAULT_CAPABILITIES,
  initializeParams,
  Peer,
  spawnRealServer,
  startInProcessServer
};
