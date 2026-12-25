'use strict';

// Shared helpers for the t4 LSP integration tests (lsp-*.test.js).
// Not a *.test.js file: run.js only discovers *.test.js.

const fs = require('fs');
const os = require('os');
const path = require('path');
const { createMockVscode } = require('./mock-vscode');
const { createToolkitService } = require('../../src/vscode/service');
const { createProviders } = require('../../extension.js');

const ROOT = path.resolve(__dirname, '..', '..');
const SERVER_PATH = path.join(ROOT, 'lsp', 'server.js');
const FAKE_SERVER_PATH = path.join(__dirname, 'fixtures', 'lsp-fake-server.js');
const NATIVE_CLI = path.join(ROOT, 'build', 'Release', process.platform === 'win32' ? 'jadeer.exe' : 'jadeer');
const HAS_NATIVE = fs.existsSync(NATIVE_CLI);

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function waitFor(predicate, timeoutMs, label) {
  const timeout = typeof timeoutMs === 'number' ? timeoutMs : 8000;
  const deadline = Date.now() + timeout;
  let lastError = null;
  while (Date.now() < deadline) {
    try {
      const value = predicate();
      if (value) return value;
    } catch (err) { lastError = err; }
    await sleep(10);
  }
  throw new Error('waitFor timed out after ' + timeout + ' ms' + (label ? ' waiting for ' + label : '') +
    (lastError ? ' (last error: ' + lastError.message + ')' : ''));
}

const READY_RESULT = {
  capabilities: {
    positionEncoding: 'utf-16',
    textDocumentSync: { openClose: true, change: 1, save: { includeText: false } },
    completionProvider: { triggerCharacters: ['.', '@'], resolveProvider: false },
    hoverProvider: true,
    definitionProvider: true,
    documentSymbolProvider: true,
    foldingRangeProvider: true
  },
  serverInfo: { name: 'fake-lsp', version: '0.0.1' }
};

const CANNED = {
  'textDocument/completion': [
    {
      label: 'fakeFn', kind: 3, detail: 'fake detail',
      documentation: { kind: 'markdown', value: '**fake doc**' },
      insertText: 'fakeFn(${1:x})', insertTextFormat: 2, sortText: '0_fakeFn', filterText: 'fakeFn'
    },
    {
      label: 'plainWord', kind: 13, detail: 'plain',
      insertText: 'plainWord', insertTextFormat: 1, sortText: '1_plainWord', filterText: 'plainWord'
    },
    {
      label: 'markdownWord', kind: 6,
      documentation: { kind: 'markdown', value: 'a *markdown* doc' },
      insertText: 'markdownWord', insertTextFormat: 2, sortText: '2_markdownWord', filterText: 'markdownWord'
    }
  ],
  'textDocument/hover': {
    contents: { kind: 'markdown', value: '```jadeer\nfake hover\n```' },
    range: { start: { line: 0, character: 0 }, end: { line: 0, character: 4 } }
  },
  'textDocument/documentSymbol': [{
    name: 'outer', detail: 'the outer symbol', kind: 5,
    range: { start: { line: 0, character: 0 }, end: { line: 2, character: 0 } },
    selectionRange: { start: { line: 0, character: 5 }, end: { line: 0, character: 10 } },
    children: [{
      name: 'inner', kind: 12,
      range: { start: { line: 1, character: 0 }, end: { line: 1, character: 9 } },
      selectionRange: { start: { line: 1, character: 4 }, end: { line: 1, character: 9 } },
      children: []
    }]
  }],
  'textDocument/foldingRange': [
    { startLine: 0, endLine: 2 },
    { startLine: 3, endLine: 4, kind: 'comment' },
    { startLine: 5, endLine: 6, kind: 'imports' }
  ]
};

function cannedReply(method, params) {
  if (method === 'textDocument/definition') {
    return [{
      uri: params && params.textDocument ? params.textDocument.uri : 'file:///fallback.jde',
      range: { start: { line: 1, character: 2 }, end: { line: 1, character: 6 } }
    }];
  }
  const reply = CANNED[method];
  return reply === undefined ? null : JSON.parse(JSON.stringify(reply));
}

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return { promise, resolve, reject };
}

/**
 * Controllable in-process fake of the minimal LSP client (same surface the
 * extension uses: start/request/notify/stop/kill + callbacks in options).
 */
class FakeLspClient {
  constructor(options) {
    this.options = options || {};
    this.state = 'idle';
    this.startCalls = 0;
    this.stopCalls = 0;
    this.notifications = [];
    this.requests = [];
    this.auto = null; // { result } | { error } | null (manual)
    this.holdRequests = false;
    this.held = [];
    this.stopDelayMs = 0;
    this.canned = null; // optional test-provided override object
    this._startDeferred = null;
  }

  start() {
    this.startCalls += 1;
    this.state = 'starting';
    const d = deferred();
    this._startDeferred = d;
    if (this.auto) {
      if (this.auto.error) {
        this.state = 'failed';
        return Promise.reject(this.auto.error);
      }
      this.state = 'ready';
      return Promise.resolve(this.auto.result || READY_RESULT);
    }
    return d.promise;
  }

  /** Manual: resolve a pending start() so the extension sees a ready server. */
  resolveReady(result) {
    this.state = 'ready';
    if (this._startDeferred) this._startDeferred.resolve(result || READY_RESULT);
  }

  /** Manual: reject a pending start(). */
  rejectStart(err) {
    this.state = 'failed';
    if (this._startDeferred) this._startDeferred.reject(err || new Error('fake client start failure'));
  }

  request(method, params, options) {
    this.requests.push({ method, params, options });
    if (this.holdRequests) {
      return new Promise((resolve, reject) => { this.held.push({ method, params, resolve, reject }); });
    }
    if (typeof this.requestHandler === 'function') return Promise.resolve(this.requestHandler(method, params, options, this));
    if (this.canned && Object.prototype.hasOwnProperty.call(this.canned, method)) {
      return Promise.resolve(JSON.parse(JSON.stringify(this.canned[method])));
    }
    return Promise.resolve(cannedReply(method, params));
  }

  notify(method, params) {
    if (this.state !== 'ready') return false;
    this.notifications.push({ method, params: params === undefined ? undefined : JSON.parse(JSON.stringify(params)) });
    return true;
  }

  /** Simulate publishDiagnostics from the server. */
  publish(params) {
    if (typeof this.options.onDiagnostics === 'function') this.options.onDiagnostics(params);
  }

  /** Simulate an unexpected server crash: reject pending, then call onExit. */
  crash(info) {
    this.state = 'exited';
    const err = new Error('fake LSP server exited unexpectedly');
    err.code = 'LSP_SERVER_EXITED';
    const held = this.held.splice(0);
    for (const h of held) h.reject(err);
    if (typeof this.options.onExit === 'function') this.options.onExit(info || { code: 1, signal: null });
  }

  stop() {
    this.stopCalls += 1;
    this.state = 'stopped';
    const held = this.held.splice(0);
    for (const h of held) h.reject(new Error('fake LSP client stopped'));
    const delay = this.stopDelayMs || 0;
    if (delay > 0) return new Promise((resolve) => setTimeout(resolve, delay));
    return Promise.resolve();
  }

  kill() {
    this.state = 'stopped';
  }

  notificationsOf(method) {
    return this.notifications.filter((n) => n.method === method);
  }
}

function defaultToolkit(overrides) {
  return Object.assign({
    cliPath: HAS_NATIVE ? NATIVE_CLI : 'jadeer-does-not-exist',
    enableDiagnostics: true,
    debounceMs: 0,
    checkTimeoutMs: 10000,
    enableFormatting: true,
    maxAnalysisChars: 400000
  }, overrides || {});
}

function defaultLsp(overrides) {
  return Object.assign({
    enabled: true,
    nodePath: '',
    serverPath: '',
    enableDiagnostics: true,
    diagnosticDebounceMs: 20,
    checkTimeoutMs: 10000,
    maxDocumentChars: 400000
  }, overrides || {});
}

/**
 * Build a createProviders() harness wired to mock-vscode. By default the real
 * built-in client and the real lsp/server.js are used; pass `fakePlan` (array
 * of 'ready' | 'fail' | 'manual') to use FakeLspClient instances instead, or
 * pass `createLspClient` for a custom factory.
 */
function createHarness(options) {
  const opts = options || {};
  const mock = opts.mock || createMockVscode();
  let toolkit = defaultToolkit(opts.toolkit);
  let lsp = defaultLsp(opts.lsp);
  const logs = [];
  let infoDialogs = 0;
  let errorDialogs = 0;

  const service = opts.service || createToolkitService({ log: (level, message) => logs.push(level + ' ' + message) });
  let runCheckCalls = 0;
  if (service.diagnostics && typeof service.diagnostics.runCheck === 'function' && !opts.skipRunCheckSpy) {
    const original = service.diagnostics.runCheck;
    service.diagnostics.runCheck = function (params) {
      runCheckCalls += 1;
      return original.call(this, params);
    };
  }

  const clients = [];
  let fakeIndex = 0;
  let factoryCalls = 0;
  let factoryOptions = [];
  let plan = Array.isArray(opts.fakePlan) ? opts.fakePlan : null;
  let maxConcurrentClients = 0;
  let createLspClient = opts.createLspClient || null;
  if (!createLspClient && plan) {
    createLspClient = (clientOptions) => {
      factoryCalls += 1;
      factoryOptions.push(clientOptions);
      const behavior = plan[Math.min(fakeIndex, plan.length - 1)];
      fakeIndex += 1;
      const liveBefore = clients.filter((c) => c.state === 'starting' || c.state === 'ready' || c.state === 'idle').length;
      if (liveBefore + 1 > maxConcurrentClients) maxConcurrentClients = liveBefore + 1;
      const client = new FakeLspClient(clientOptions);
      if (behavior !== 'manual') client.auto = behavior === 'fail' ? { error: new Error('fake client start failure') } : { result: READY_RESULT };
      clients.push(client);
      return client;
    };
  }

  const env = {
    log: (level, message) => logs.push(String(level) + ' ' + String(message)),
    getConfig: () => toolkit,
    getLspConfig: () => Object.assign({}, lsp, { cliPath: toolkit.cliPath }),
    showOutput: () => {},
    showInformationMessage: (message) => { infoDialogs += 1; logs.push('dialog-info: ' + message); return Promise.resolve(undefined); },
    showErrorMessage: (message) => { errorDialogs += 1; logs.push('dialog-error: ' + message); return Promise.resolve(undefined); },
    lspTimings: Object.assign({
      autoRestartDelayMs: 25,
      stableWindowMs: 60000,
      maxAutoRestarts: 3,
      initializeTimeoutMs: 8000,
      shutdownTimeoutMs: 1500,
      exitTimeoutMs: 500,
      stopHardTimeoutMs: 2500
    }, opts.timings || {})
  };
  if (createLspClient) {
    // Count the default factory path too: wrap to record options.
    const inner = createLspClient;
    env.createLspClient = (clientOptions) => {
      if (!plan) { factoryCalls += 1; factoryOptions.push(clientOptions); }
      return inner(clientOptions);
    };
  }

  const result = createProviders(mock, service, env);

  return {
    mock, env, logs, service, result, clients,
    get toolkit() { return toolkit; },
    get lsp() { return lsp; },
    get runCheckCalls() { return runCheckCalls; },
    get factoryCalls() { return factoryCalls; },
    get factoryOptions() { return factoryOptions; },
    get infoDialogs() { return infoDialogs; },
    get errorDialogs() { return errorDialogs; },
    get maxConcurrentClients() { return maxConcurrentClients; },
    setFakePlan(next) { plan = Array.isArray(next) ? next : plan; },
    setToolkit(patch) { toolkit = Object.assign({}, toolkit, patch); },
    setLsp(patch) { lsp = Object.assign({}, lsp, patch); },
    fireConfigurationChange() { mock.fireDidChangeConfiguration(); },
    status() { return mock.latestStatus() ? mock.latestStatus().text : ''; },
    textLogs() { return logs.join('\n'); },
    dispose() { try { result.dispose(); } catch (_) { /* ignore */ } },
    serviceCalls: { completion: 0, hover: 0, definition: 0, documentSymbols: 0, foldingRanges: 0, format: 0 }
  };
}

/** Create a unique temp directory (caller removes it). */
function makeTempDir(prefix) {
  return fs.mkdtempSync(path.join(os.tmpdir(), prefix || 'jadeer-t4-'));
}

function removeDir(dir) {
  try { fs.rmSync(dir, { recursive: true, force: true }); } catch (_) { /* ignore */ }
}

module.exports = {
  ROOT,
  SERVER_PATH,
  FAKE_SERVER_PATH,
  NATIVE_CLI,
  HAS_NATIVE,
  READY_RESULT,
  CANNED,
  cannedReply,
  FakeLspClient,
  createHarness,
  defaultToolkit,
  defaultLsp,
  makeTempDir,
  removeDir,
  sleep,
  waitFor
};
