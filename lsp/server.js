'use strict';

// Jadeer minimal LSP server — entry point, lifecycle state machine, request
// dispatch, capabilities and diagnostics wiring.
// Contract: docs/JADEER_LSP_CONTRACT.md §2.1, §3.2, §4.
//
// Only Node.js built-ins + repository-local modules are required. stdout is
// reserved for LSP frames; every log line goes to stderr.

const childProcess = require('child_process');
const url = require('url');

const {
  SERVER_NAME,
  SERVER_VERSION,
  EXIT_CLEANUP_WAIT_MS,
  normalizeInitializationOptions
} = require('./config');
const jsonrpc = require('./jsonrpc');
const { ERROR_CODES } = jsonrpc;
const { TextDocumentStore, isJadeerLanguage } = require('./documents');
const { Diagnostics } = require('./diagnostics');

const FEATURE_METHODS = Object.freeze([
  'textDocument/completion',
  'textDocument/hover',
  'textDocument/definition',
  'textDocument/documentSymbol',
  'textDocument/foldingRange'
]);

const FEATURE_SPECS = Object.freeze({
  'textDocument/completion': { handler: 'completion', needsPosition: true, empty: 'array' },
  'textDocument/hover': { handler: 'hover', needsPosition: true, empty: 'null' },
  'textDocument/definition': { handler: 'definition', needsPosition: true, empty: 'null' },
  'textDocument/documentSymbol': { handler: 'documentSymbol', needsPosition: false, empty: 'array' },
  'textDocument/foldingRange': { handler: 'foldingRange', needsPosition: false, empty: 'array' }
});

const USAGE = [
  'Usage:',
  '  node lsp/server.js --stdio      Start the Jadeer LSP server over stdin/stdout',
  '  node lsp/server.js --version    Print the server version and exit',
  '  node lsp/server.js --help       Print this help and exit',
  ''
].join('\n');

function isPlainObject(v) {
  return v !== null && typeof v === 'object' && !Array.isArray(v);
}

function hasOwn(obj, key) {
  return Object.prototype.hasOwnProperty.call(obj, key);
}

function describeError(err) {
  if (err && err.stack) return String(err.stack);
  return String(err);
}

function emptyResultFor(spec) {
  if (spec.empty === 'array') return [];
  return null;
}

function isValidFeatureResult(spec, result) {
  if (spec.handler === 'hover') return result === null || isPlainObject(result);
  if (spec.handler === 'definition') return result === null || Array.isArray(result);
  return Array.isArray(result);
}

function isSupportedDocumentUri(uri) {
  if (typeof uri !== 'string' || uri.length === 0) return false;
  if (!/^file:/i.test(uri)) return true;
  try {
    url.fileURLToPath(uri);
    return true;
  } catch (_) {
    return false;
  }
}

function validateFeatureParams(spec, params) {
  if (!isPlainObject(params)) return 'Invalid params: params must be an object';
  const td = params.textDocument;
  if (!isPlainObject(td)) return 'Invalid params: textDocument must be an object';
  if (typeof td.uri !== 'string' || td.uri.length === 0) return 'Invalid params: textDocument.uri must be a non-empty string';
  if (spec.needsPosition) {
    const pos = params.position;
    if (!isPlainObject(pos)) return 'Invalid params: position must be an object';
    if (!Number.isInteger(pos.line) || pos.line < 0) return 'Invalid params: position.line must be a non-negative integer';
    if (!Number.isInteger(pos.character) || pos.character < 0) return 'Invalid params: position.character must be a non-negative integer';
  }
  return null;
}

/** Frozen initialize result (§4.3). */
function buildInitializeResult() {
  return {
    capabilities: {
      positionEncoding: 'utf-16',
      textDocumentSync: { openClose: true, change: 1, save: { includeText: false } },
      completionProvider: { triggerCharacters: ['.', '@'], resolveProvider: false },
      hoverProvider: true,
      definitionProvider: true,
      documentSymbolProvider: true,
      foldingRangeProvider: true
    },
    serverInfo: { name: SERVER_NAME, version: SERVER_VERSION }
  };
}

/**
 * Create a server handle bound to the given streams.
 *
 * options: {
 *   stdin, stdout, stderr   — Node readable/writable streams (default process.*)
 *   spawnImpl               — child_process.spawn-compatible (tests)
 *   exit                    — function(code) called on exit (default process.exit)
 *   log                     — function(level, message) overriding stderr logging
 * }
 *
 * Returns a handle with start(), dispose()/stop(), terminate(code), plus a
 * few read-only inspection helpers for tests.
 */
function createServer(options) {
  const opts = options && typeof options === 'object' ? options : {};
  const stdin = opts.stdin || process.stdin;
  const stdout = opts.stdout || process.stdout;
  const stderr = opts.stderr || process.stderr;
  const spawnImpl = typeof opts.spawnImpl === 'function' ? opts.spawnImpl : childProcess.spawn;
  const exitFn = typeof opts.exit === 'function' ? opts.exit : function (code) { process.exit(code); };
  const externalLog = typeof opts.log === 'function' ? opts.log : null;

  function log(level, message) {
    const lvl = typeof level === 'string' && level.length > 0 ? level : 'info';
    const text = message === undefined || message === null ? '' : String(message);
    if (externalLog) {
      try { externalLog(lvl, text); } catch (_) { /* logging must never break the server */ }
      return;
    }
    const lines = text.split(/\r?\n/);
    for (const line of lines) {
      try {
        stderr.write('[jadeer-lsp] ' + lvl + ' ' + line + '\n');
      } catch (_) { /* ignore broken stderr */ }
    }
  }

  const store = new TextDocumentStore({ log });
  // Tests may inject a custom handler table (`features` option). In normal
  // operation lsp/features.js is loaded lazily on the first feature request.
  const injectedFeatures = Object.prototype.hasOwnProperty.call(opts, 'features');
  let features = injectedFeatures && opts.features && typeof opts.features === 'object' ? opts.features : null;
  let featuresLoaded = injectedFeatures;
  let config = null;
  let diagnostics = null;
  let state = 'Uninitialized';
  let queue = [];
  let draining = false;
  let drainScheduled = false;
  let decoder = null;
  let started = false;
  let disposed = false;
  let exited = false;
  let cleanedUp = false;
  let exitTimer = null;
  let eofHandled = false;

  // ---------------------------------------------------------- outgoing frames

  function writeFrame(frame) {
    if (exited || disposed) return false;
    try {
      stdout.write(frame);
      return true;
    } catch (err) {
      log('error', 'stdout write failed: ' + ((err && err.message) || err));
      terminate(1);
      return false;
    }
  }

  function sendResult(id, result) {
    if (exited || disposed) return;
    let frame;
    try {
      frame = jsonrpc.encodeFrame(jsonrpc.makeResponse(id, result));
    } catch (err) {
      log('error', 'cannot serialize response result: ' + ((err && err.message) || err));
      sendError(id, ERROR_CODES.InternalError, 'Internal error');
      return;
    }
    writeFrame(frame);
  }

  function sendError(id, code, message) {
    if (exited || disposed) return;
    try {
      writeFrame(jsonrpc.encodeFrame(jsonrpc.makeError(id === undefined ? null : id, code, String(message))));
    } catch (err) {
      log('error', 'cannot serialize error response: ' + ((err && err.message) || err));
    }
  }

  function sendNotification(method, params) {
    if (exited || disposed) return;
    try {
      writeFrame(jsonrpc.encodeFrame(jsonrpc.makeNotification(method, params)));
    } catch (err) {
      log('error', 'cannot serialize notification: ' + ((err && err.message) || err));
    }
  }

  // -------------------------------------------------------------- lifecycle

  function detachStreams() {
    try {
      stdin.removeListener('data', onStdinData);
      stdin.removeListener('end', onStdinEnd);
      stdin.removeListener('close', onStdinClose);
      stdin.removeListener('error', onStdinError);
      stdout.removeListener('error', onStdoutError);
    } catch (_) { /* ignore */ }
  }

  /**
   * Shutdown/exit path: stop emitting frames, cancel diagnostics (kills
   * children), wait a bounded time for temp-dir cleanup, then exit.
   */
  function terminate(code) {
    if (exited || disposed) return;
    exited = true;
    state = 'Exited';
    detachStreams();
    queue = [];
    if (diagnostics) {
      try { diagnostics.dispose(); } catch (err) { log('error', 'diagnostics dispose failed: ' + describeError(err)); }
    }
    if (features && typeof features.dispose === 'function') {
      try { features.dispose(); } catch (err) { log('error', 'features dispose failed: ' + describeError(err)); }
    }

    const finish = () => {
      if (exitTimer) {
        clearTimeout(exitTimer);
        exitTimer = null;
      }
      if (cleanedUp) return;
      cleanedUp = true;
      if (diagnostics) {
        try { diagnostics.cleanupSync(); } catch (_) { /* ignore */ }
      }
      try { exitFn(code); } catch (err) { /* exit callback must not loop */ }
    };

    let pending = null;
    if (diagnostics) {
      try { pending = diagnostics.whenIdle(); } catch (_) { pending = null; }
    }
    if (pending && typeof pending.then === 'function') {
      exitTimer = setTimeout(finish, EXIT_CLEANUP_WAIT_MS);
      pending.then(finish, finish);
    } else {
      finish();
    }
  }

  /** Cleanup without invoking the exit callback (for embedding/tests). */
  function dispose() {
    if (disposed || exited) return;
    disposed = true;
    detachStreams();
    queue = [];
    if (diagnostics) {
      try { diagnostics.dispose(); } catch (err) { log('error', 'diagnostics dispose failed: ' + describeError(err)); }
    }
    if (features && typeof features.dispose === 'function') {
      try { features.dispose(); } catch (err) { log('error', 'features dispose failed: ' + describeError(err)); }
    }
    try { stdout.removeListener('error', onStdoutError); } catch (_) { /* ignore */ }
  }

  // ------------------------------------------------------------- input events

  function onStdinData(chunk) {
    if (exited || disposed || !decoder) return;
    let buf;
    try {
      buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
    } catch (_) {
      return;
    }
    try {
      decoder.feed(buf);
    } catch (err) {
      log('error', 'unexpected error while decoding stdin: ' + describeError(err));
      terminate(1);
    }
  }

  function onStdinEnd() {
    if (exited || disposed || eofHandled) return;
    eofHandled = true;
    // EOF is equivalent to exit without completing shutdown unless we already
    // processed a shutdown request.
    terminate(state === 'ShuttingDown' ? 0 : 1);
  }

  function onStdinClose() {
    if (exited || disposed || eofHandled) return;
    eofHandled = true;
    terminate(state === 'ShuttingDown' ? 0 : 1);
  }

  function onStdinError(err) {
    log('error', 'stdin error: ' + ((err && err.message) || err));
    if (!exited && !disposed) terminate(state === 'ShuttingDown' ? 0 : 1);
  }

  function onStdoutError(err) {
    log('error', 'stdout error: ' + ((err && err.message) || err));
    if (!exited && !disposed) terminate(1);
  }

  // ------------------------------------------------------------ incoming data

  function handleFrame(body) {
    if (exited || disposed) return;
    let message;
    try {
      message = JSON.parse(body.toString('utf8'));
    } catch (_) {
      sendError(null, ERROR_CODES.ParseError, 'Parse error');
      return;
    }
    const cls = jsonrpc.classifyMessage(message);
    if (cls.kind === 'invalid') {
      sendError(cls.id === undefined ? null : cls.id, ERROR_CODES.InvalidRequest, 'Invalid Request: ' + cls.reason);
      return;
    }
    if (cls.kind === 'response') {
      log('info', 'ignoring unsolicited client response for id ' + JSON.stringify(cls.id));
      return;
    }
    if (cls.kind === 'notification') {
      handleNotification(cls.method, cls.params, cls.hasParams);
      return;
    }
    // Requests are queued and executed after the current stdin batch has been
    // fully dispatched, so a $/cancelRequest in the same chunk can win.
    queue.push({
      id: cls.id,
      method: cls.method,
      params: cls.params,
      hasParams: cls.hasParams,
      cancelled: false
    });
    scheduleDrain();
  }

  function scheduleDrain() {
    if (drainScheduled || draining || exited || disposed) return;
    drainScheduled = true;
    setImmediate(() => {
      drainScheduled = false;
      if (draining || exited || disposed) return;
      drain().catch((err) => {
        log('error', 'request drain failed: ' + describeError(err));
        draining = false;
      });
    });
  }

  async function drain() {
    if (draining || exited || disposed) return;
    draining = true;
    try {
      while (queue.length > 0 && !exited && !disposed) {
        const req = queue.shift();
        try {
          await processRequest(req);
        } catch (err) {
          log('error', 'request handling failed: ' + describeError(err));
          sendError(req.id, ERROR_CODES.InternalError, 'Internal error');
        }
      }
    } finally {
      draining = false;
    }
    if (queue.length > 0 && !exited && !disposed) scheduleDrain();
  }

  // ----------------------------------------------------------- request handling

  async function processRequest(req) {
    if (exited || disposed) return;
    const id = req.id;
    const method = req.method;
    if (state === 'ShuttingDown') {
      sendError(id, ERROR_CODES.InvalidRequest, 'Invalid Request: server is shutting down');
      return;
    }
    if (state === 'Uninitialized') {
      if (method === 'initialize') {
        handleInitialize(req);
        return;
      }
      sendError(id, ERROR_CODES.ServerNotInitialized, 'Server not initialized');
      return;
    }
    // state === 'Running'
    if (method === 'initialize') {
      sendError(id, ERROR_CODES.InvalidRequest, 'Invalid Request: server is already initialized');
      return;
    }
    if (method === 'shutdown') {
      handleShutdown(req);
      return;
    }
    if (hasOwn(FEATURE_SPECS, method)) {
      await handleFeatureRequest(req);
      return;
    }
    sendError(id, ERROR_CODES.MethodNotFound, 'Method not found: ' + method);
  }

  function handleInitialize(req) {
    let p = req.hasParams ? req.params : undefined;
    if (p === undefined) p = {};
    if (!isPlainObject(p)) {
      sendError(req.id, ERROR_CODES.InvalidParams, 'Invalid params: initialize params must be an object');
      return;
    }
    const caps = isPlainObject(p.capabilities) ? p.capabilities : {};
    const general = isPlainObject(caps.general) ? caps.general : null;
    const encodings = general ? general.positionEncodings : undefined;
    if (Array.isArray(encodings) && encodings.length > 0 && encodings.indexOf('utf-16') === -1) {
      sendError(req.id, ERROR_CODES.InvalidParams, 'Unsupported position encoding; utf-16 is required');
      return; // state remains Uninitialized (§4.3)
    }
    config = normalizeInitializationOptions(p.initializationOptions);
    try {
      diagnostics = new Diagnostics({
        store,
        config,
        log,
        spawnImpl,
        publish: (params) => {
          if (state !== 'Running') return;
          sendNotification('textDocument/publishDiagnostics', params);
        }
      });
    } catch (err) {
      log('error', 'cannot create diagnostics scheduler: ' + describeError(err));
      diagnostics = null;
    }
    state = 'Running';
    sendResult(req.id, buildInitializeResult());
  }

  function handleShutdown(req) {
    state = 'ShuttingDown';
    if (diagnostics) {
      try { diagnostics.dispose(); } catch (err) { log('error', 'diagnostics dispose failed: ' + describeError(err)); }
    }
    sendResult(req.id, null);
  }

  function getFeatureHandler(name) {
    if (!featuresLoaded) {
      featuresLoaded = true;
      try {
        // Static, repository-local module (t3). Its absence is tolerated.
        const mod = require('./features');
        if (mod && typeof mod === 'object') features = mod;
      } catch (err) {
        log('warn', 'feature handlers unavailable: ' + ((err && err.message) || err));
        features = null;
      }
    }
    if (features && typeof features[name] === 'function') return features[name];
    return null;
  }

  function buildContext() {
    return {
      getDocument(uri) {
        const d = store.get(uri);
        if (!d) return null;
        return { uri: d.uri, languageId: d.languageId, version: d.version, text: d.text };
      },
      getMaxDocumentChars() {
        return config ? config.maxDocumentChars : normalizeInitializationOptions({}).maxDocumentChars;
      },
      log(level, message) {
        log(level || 'info', typeof message === 'string' ? message : String(message));
      }
    };
  }

  async function handleFeatureRequest(req) {
    const spec = FEATURE_SPECS[req.method];
    const problem = validateFeatureParams(spec, req.params);
    if (problem) {
      sendError(req.id, ERROR_CODES.InvalidParams, problem);
      return;
    }
    if (req.cancelled) {
      sendError(req.id, ERROR_CODES.RequestCancelled, 'Request cancelled');
      return;
    }
    const uri = req.params.textDocument.uri;
    const doc = store.get(uri);
    if (!doc || doc.languageId !== 'jadeer') {
      sendResult(req.id, emptyResultFor(spec));
      return;
    }
    if (doc.text.length > config.maxDocumentChars) {
      sendResult(req.id, emptyResultFor(spec));
      return;
    }
    const handler = getFeatureHandler(spec.handler);
    if (typeof handler !== 'function') {
      sendError(req.id, ERROR_CODES.MethodNotFound, 'Method not found: ' + req.method);
      return;
    }
    let result;
    try {
      result = handler(req.params, buildContext());
      if (result && typeof result.then === 'function') result = await result;
    } catch (err) {
      log('error', 'feature handler ' + spec.handler + ' threw: ' + describeError(err));
      sendError(req.id, ERROR_CODES.InternalError, 'Internal error');
      return;
    }
    if (exited || disposed) return;
    if (state !== 'Running') {
      sendError(req.id, ERROR_CODES.InvalidRequest, 'Invalid Request: server is shutting down');
      return;
    }
    if (!isValidFeatureResult(spec, result)) {
      log('error', 'feature handler ' + spec.handler + ' returned an invalid result');
      sendError(req.id, ERROR_CODES.InternalError, 'Internal error');
      return;
    }
    sendResult(req.id, result);
  }

  // ------------------------------------------------------------- notifications

  function handleNotification(method, params, hasParams) {
    if (exited || disposed) return;
    if (method === 'exit') {
      terminate(state === 'ShuttingDown' ? 0 : 1);
      return;
    }
    if (state !== 'Running') {
      log('info', 'ignoring notification "' + method + '" in state ' + state);
      return;
    }
    switch (method) {
      case 'initialized':
        return; // no-op, idempotent
      case 'textDocument/didOpen':
        handleDidOpen(params);
        return;
      case 'textDocument/didChange':
        handleDidChange(params);
        return;
      case 'textDocument/didSave':
        handleDidSave(params);
        return;
      case 'textDocument/didClose':
        handleDidClose(params);
        return;
      case '$/cancelRequest':
        handleCancel(params);
        return;
      default:
        log('info', 'ignoring unknown notification: ' + method);
    }
  }

  function handleDidOpen(params) {
    if (!isPlainObject(params) || !isPlainObject(params.textDocument)) {
      log('warn', 'ignoring didOpen with invalid params');
      return;
    }
    const td = params.textDocument;
    if (typeof td.uri !== 'string' || td.uri.length === 0) {
      log('warn', 'ignoring didOpen with invalid textDocument.uri');
      return;
    }
    if (typeof td.languageId !== 'string' || !Number.isInteger(td.version) || typeof td.text !== 'string') {
      log('warn', 'ignoring didOpen with invalid textDocument fields');
      return;
    }
    if (!isJadeerLanguage(td.languageId)) return; // completely ignored
    if (!isSupportedDocumentUri(td.uri)) {
      log('warn', 'ignoring didOpen with malformed file URI: ' + td.uri);
      return;
    }
    const doc = store.open({ uri: td.uri, languageId: td.languageId, version: td.version, text: td.text });
    if (!doc) return;
    if (diagnostics) diagnostics.onOpen(doc);
  }

  function handleDidChange(params) {
    if (!isPlainObject(params) || !isPlainObject(params.textDocument)) {
      log('warn', 'ignoring didChange with invalid params');
      return;
    }
    const td = params.textDocument;
    if (typeof td.uri !== 'string' || td.uri.length === 0 || !Number.isInteger(td.version)) {
      log('warn', 'ignoring didChange with invalid textDocument fields');
      return;
    }
    if (!store.has(td.uri)) return; // not open: ignore silently
    const changes = params.contentChanges;
    if (!Array.isArray(changes) || changes.length === 0) {
      log('warn', 'ignoring didChange with invalid contentChanges');
      return;
    }
    let text = null;
    for (const ch of changes) {
      if (!isPlainObject(ch)) {
        log('warn', 'ignoring didChange: content change is not an object');
        return;
      }
      if (hasOwn(ch, 'range') || hasOwn(ch, 'rangeLength')) {
        log('warn', 'ignoring didChange: incremental range changes are not supported');
        return;
      }
      if (typeof ch.text !== 'string') {
        log('warn', 'ignoring didChange: content change text must be a string');
        return;
      }
      text = ch.text; // last full-text change wins
    }
    const doc = store.change(td.uri, td.version, text);
    if (!doc) return;
    if (diagnostics) diagnostics.onChange(doc);
  }

  function handleDidSave(params) {
    if (!isPlainObject(params) || !isPlainObject(params.textDocument)) {
      log('warn', 'ignoring didSave with invalid params');
      return;
    }
    const uri = params.textDocument.uri;
    if (typeof uri !== 'string' || uri.length === 0) {
      log('warn', 'ignoring didSave with invalid textDocument.uri');
      return;
    }
    if (!store.has(uri)) return; // not open: ignore
    // The `text` field is ignored (includeText:false); never written to disk.
    const doc = store.save(uri);
    if (doc && diagnostics) diagnostics.onSave(doc);
  }

  function handleDidClose(params) {
    if (!isPlainObject(params) || !isPlainObject(params.textDocument)) {
      log('warn', 'ignoring didClose with invalid params');
      return;
    }
    const uri = params.textDocument.uri;
    if (typeof uri !== 'string' || uri.length === 0) {
      log('warn', 'ignoring didClose with invalid textDocument.uri');
      return;
    }
    if (!store.has(uri)) return; // not open: ignore
    if (diagnostics) diagnostics.onClose(uri);
    store.close(uri);
    // t3 (features.js) mirrors open buffers into the shared analysis core
    // (§2.2 didClose → removeDocument). Optional + fail-soft; absent before
    // the first feature request loads the module.
    if (features && typeof features.onDocumentClosed === 'function') {
      try { features.onDocumentClosed(uri); } catch (err) {
        log('warn', 'features onDocumentClosed failed: ' + describeError(err));
      }
    }
  }

  function handleCancel(params) {
    if (!isPlainObject(params)) return;
    const id = params.id;
    if (id === undefined) return;
    for (const req of queue) {
      if (req.cancelled) continue;
      if (req.id === id && hasOwn(FEATURE_SPECS, req.method)) {
        req.cancelled = true;
      }
    }
    // Requests whose handler has already started are not interrupted; the
    // analysis core is a synchronous bounded call (LSP allows ignoring this).
  }

  // ------------------------------------------------------------------- handle

  function start() {
    if (started) return handle;
    if (exited || disposed) return handle;
    started = true;
    decoder = jsonrpc.createFrameDecoder({
      onFrame: handleFrame,
      onFatal: (err) => {
        log('error', err && err.message ? err.message : String(err));
        terminate(1);
      }
    });
    stdin.on('data', onStdinData);
    stdin.on('end', onStdinEnd);
    stdin.on('close', onStdinClose);
    stdin.on('error', onStdinError);
    stdout.on('error', onStdoutError);
    if (typeof stdin.resume === 'function') {
      try { stdin.resume(); } catch (_) { /* ignore */ }
    }
    return handle;
  }

  const handle = {
    start,
    dispose,
    stop: dispose,
    terminate,
    getState() { return state; },
    isExited() { return exited; },
    getStore() { return store; },
    getConfig() { return config; },
    getDiagnostics() { return diagnostics; },
    waitForDiagnosticsIdle() { return diagnostics ? diagnostics.whenIdle() : Promise.resolve(); }
  };

  return handle;
}

function writeStderrLine(line) {
  try {
    process.stderr.write('[jadeer-lsp] error ' + line + '\n');
  } catch (_) { /* ignore */ }
}

function runStdio() {
  process.on('uncaughtException', (err) => {
    writeStderrLine('uncaught exception: ' + ((err && err.stack) || err));
    process.exit(1);
  });
  process.on('unhandledRejection', (reason) => {
    writeStderrLine('unhandled rejection: ' + ((reason && reason.stack) || reason));
    process.exit(1);
  });
  const server = createServer({ stdin: process.stdin, stdout: process.stdout, stderr: process.stderr });
  server.start();
  process.on('SIGTERM', () => { server.terminate(143); });
  process.on('SIGINT', () => { server.terminate(130); });
}

/**
 * Entry logic. Returns an exit code for non-stdio modes, or null when the
 * stdio server was started (process stays alive until exit/EOF).
 */
function main(argv) {
  const args = Array.isArray(argv) ? argv : [];
  if (args.length === 1 && args[0] === '--stdio') {
    runStdio();
    return null;
  }
  if (args.length === 1 && args[0] === '--version') {
    process.stdout.write(SERVER_NAME + ' ' + SERVER_VERSION + '\n');
    return 0;
  }
  if (args.length === 1 && args[0] === '--help') {
    process.stdout.write(USAGE);
    return 0;
  }
  process.stderr.write(USAGE);
  return 2;
}

if (require.main === module) {
  const code = main(process.argv.slice(2));
  if (typeof code === 'number') process.exitCode = code;
}

module.exports = {
  createServer,
  buildInitializeResult,
  main,
  USAGE,
  SERVER_NAME,
  SERVER_VERSION,
  FEATURE_METHODS
};
