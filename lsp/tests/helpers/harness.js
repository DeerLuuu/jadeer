'use strict';

// In-process harness around createServer(): real streams + real frame codec,
// injectable spawnImpl / exit callback. Used for protocol and fake-CLI tests.

const { PassThrough } = require('stream');
const { createServer } = require('../../server');
const { createPeer, strictParseFrames } = require('./peer');
const { encodeFrame } = require('../../jsonrpc');

function startInProcess(options) {
  const o = options || {};
  const stdin = new PassThrough();
  const stdout = new PassThrough();
  const stderr = new PassThrough();

  const peer = createPeer(stdout, stdin);
  let stderrText = '';
  stderr.on('data', (d) => { stderrText += d.toString('utf8'); });

  let exitInfo = null;
  let exitResolve;
  const exitPromise = new Promise((resolve) => { exitResolve = resolve; });

  const spawnImpl = o.spawnImpl || function () {
    throw new Error('unexpected spawn in protocol test');
  };
  const serverOptions = {
    stdin,
    stdout,
    stderr,
    spawnImpl,
    exit: (code) => {
      exitInfo = { code };
      exitResolve(code);
    }
  };
  if (Object.prototype.hasOwnProperty.call(o, 'features')) serverOptions.features = o.features;
  const handle = createServer(serverOptions);
  handle.start();

  let nextId = 1;
  const api = {
    peer,
    stdin,
    stdout,
    stderr,
    handle,
    exitPromise,
    get exitInfo() { return exitInfo; },
    stderr() { return stderrText; },
    send(message) { peer.send(message); },
    sendRaw(data) { peer.sendRaw(data); },
    notify(method, params) {
      const msg = { jsonrpc: '2.0', method };
      if (params !== undefined) msg.params = params;
      peer.send(msg);
    },
    request(method, params, id) {
      const rid = id === undefined ? nextId++ : id;
      const msg = { jsonrpc: '2.0', id: rid, method };
      if (params !== undefined) msg.params = params;
      peer.send(msg);
      return peer.waitFor(
        (m) => Object.prototype.hasOwnProperty.call(m, 'id') && m.id === rid &&
          (Object.prototype.hasOwnProperty.call(m, 'result') || Object.prototype.hasOwnProperty.call(m, 'error')),
        { timeoutMs: o.timeoutMs || 5000, label: 'response for ' + method + ' id=' + rid }
      );
    },
    waitFor: peer.waitFor,
    waitExit(timeoutMs) {
      const ms = timeoutMs === undefined ? 5000 : timeoutMs;
      return Promise.race([
        exitPromise,
        new Promise((_, reject) => setTimeout(() => reject(new Error('timeout waiting for exit; stderr: ' + stderrText)), ms))
      ]);
    },
    initialize(initializationOptions, extraParams) {
      const params = Object.assign({
        processId: null,
        clientInfo: { name: 'jadeer-lsp-tests' },
        rootUri: null,
        capabilities: { general: { positionEncodings: ['utf-16'] } }
      }, extraParams || {});
      if (initializationOptions !== undefined) params.initializationOptions = initializationOptions;
      return api.request('initialize', params);
    },
    open(doc) {
      api.notify('textDocument/didOpen', { textDocument: doc });
    },
    change(uri, version, text) {
      api.notify('textDocument/didChange', {
        textDocument: { uri, version },
        contentChanges: [{ text }]
      });
    },
    save(uri) {
      api.notify('textDocument/didSave', { textDocument: { uri } });
    },
    close(uri) {
      api.notify('textDocument/didClose', { textDocument: { uri } });
    },
    dispose() {
      try { handle.dispose(); } catch (_) { /* ignore */ }
    },
    rawFrames() {
      return strictParseFrames(peer.rawStdout());
    }
  };
  return api;
}

function waitDiagnostics(api, uri, options) {
  const o = options || {};
  return api.waitFor(
    (m) => m.method === 'textDocument/publishDiagnostics' && m.params && m.params.uri === uri,
    { timeoutMs: o.timeoutMs || 8000, label: 'publishDiagnostics for ' + uri }
  );
}

function waitShutdownExit(api) {
  return api.request('shutdown').then(() => {
    api.notify('exit');
    return api.waitExit();
  });
}

function delay(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

module.exports = {
  startInProcess,
  waitDiagnostics,
  waitShutdownExit,
  delay,
  encodeFrame
};
