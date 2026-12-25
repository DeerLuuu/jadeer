'use strict';

// Extension-side minimal LSP client for the Jadeer language server.
// Contract: docs/JADEER_LSP_CONTRACT.md §2.4, §8.2, §8.8, §8.9.
//
// - Zero third-party dependencies: Node built-ins + ./jsonrpc only.
// - NEVER requires 'vscode': every VS Code type conversion lives in
//   extension.js. Everything here is testable with plain Node.
// - Content-Length framing is shared with the server through
//   ./jsonrpc (encodeFrame / createFrameDecoder) so both sides speak the
//   exact same wire format.
// - This module only sends LSP frames on the child's stdin and never writes
//   to the extension host's stdout; diagnostics/logs go through options.log.
//
// The handle returned by createLspClient(options):
//   start()                       -> Promise<InitializeResult>  (tries node
//                                    candidates in order, then sends 'initialized')
//   request(method, params, o?)   -> Promise<result>  (o.token is a VS Code
//                                    CancellationToken-like object; o.signal an
//                                    AbortSignal; cancellation sends
//                                    $/cancelRequest and rejects locally)
//   notify(method, params)        -> boolean (false when not ready)
//   stop()                        -> Promise<void>  (shutdown <=2s -> exit ->
//                                    wait <=1s -> SIGTERM/SIGKILL fallback)
//   kill()                        -> immediate SIGKILL (emergency cleanup)
//   getState() / isReady()        -> 'idle'|'starting'|'ready'|'stopping'|
//                                    'stopped'|'exited'|'failed'
//
// options:
//   serverPath, cwd, env, nodePath
//   initializeParams              -> object passed verbatim to initialize
//   log(level, message)           -> receives stderr lines and client logs
//   onDiagnostics(params)         -> textDocument/publishDiagnostics
//   onNotification(method, params)
//   onExit({ code, signal })      -> unexpected exit of a READY server only
//   spawnImpl                     -> child_process.spawn-compatible (tests)
//   initializeTimeoutMs / shutdownTimeoutMs / exitTimeoutMs / killGraceMs

const childProcess = require('child_process');
const jsonrpc = require('./jsonrpc');

const DEFAULT_INITIALIZE_TIMEOUT_MS = 10000;
const DEFAULT_SHUTDOWN_TIMEOUT_MS = 2000;
const DEFAULT_EXIT_TIMEOUT_MS = 1000;
const DEFAULT_KILL_GRACE_MS = 500;
const MAX_STDERR_BUFFER_CHARS = 64 * 1024;

function positiveNumber(value, fallback) {
  return typeof value === 'number' && Number.isFinite(value) && value > 0 ? value : fallback;
}

function unrefTimer(timer) {
  try {
    if (timer && typeof timer.unref === 'function') timer.unref();
  } catch (_) { /* ignore */ }
  return timer;
}

function errorMessage(err) {
  if (err && typeof err.message === 'string') return err.message;
  return String(err);
}

function makeClientError(message, code) {
  const e = new Error(message);
  if (code !== undefined) e.code = code;
  return e;
}

/** Convert a JSON-RPC error response into an Error (code preserved). */
function rpcError(error, method) {
  const message = error && typeof error.message === 'string' && error.message.length > 0
    ? error.message
    : 'LSP request failed';
  const e = new Error(method + ': ' + message);
  e.code = error && typeof error.code === 'number' ? error.code : jsonrpc.ERROR_CODES.InternalError;
  e.isLspError = true;
  if (error && error.data !== undefined) e.data = error.data;
  return e;
}

/**
 * Resolve the Node executable candidates (§8.1 / §8.2):
 *   - explicit nodePath (non-empty string) => ONLY that executable;
 *   - otherwise A = process.execPath with ELECTRON_RUN_AS_NODE=1, then
 *     B = `node` resolved through PATH.
 */
function buildNodeCandidates(nodePath, baseEnv) {
  const envSource = baseEnv && typeof baseEnv === 'object' ? baseEnv : process.env;
  if (typeof nodePath === 'string' && nodePath.trim() !== '') {
    return [{
      id: 'explicit',
      label: nodePath,
      command: nodePath,
      env: Object.assign({}, envSource)
    }];
  }
  const aEnv = Object.assign({}, envSource, { ELECTRON_RUN_AS_NODE: '1' });
  return [
    { id: 'execPath', label: process.execPath, command: process.execPath, env: aEnv },
    { id: 'path', label: 'node (PATH)', command: 'node', env: Object.assign({}, envSource) }
  ];
}

function createLspClient(options) {
  const opts = options && typeof options === 'object' ? options : {};
  const serverPath = typeof opts.serverPath === 'string' && opts.serverPath.length > 0 ? opts.serverPath : null;
  const cwd = typeof opts.cwd === 'string' && opts.cwd.length > 0 ? opts.cwd : process.cwd();
  const baseEnv = opts.env && typeof opts.env === 'object' ? opts.env : process.env;
  const spawnImpl = typeof opts.spawnImpl === 'function' ? opts.spawnImpl : childProcess.spawn;
  const log = typeof opts.log === 'function' ? opts.log : function () {};
  const onDiagnostics = typeof opts.onDiagnostics === 'function' ? opts.onDiagnostics : null;
  const onNotification = typeof opts.onNotification === 'function' ? opts.onNotification : null;
  const onExit = typeof opts.onExit === 'function' ? opts.onExit : null;
  const initializeParams = opts.initializeParams && typeof opts.initializeParams === 'object'
    ? opts.initializeParams
    : {};
  const initializeTimeoutMs = positiveNumber(opts.initializeTimeoutMs, DEFAULT_INITIALIZE_TIMEOUT_MS);
  const shutdownTimeoutMs = positiveNumber(opts.shutdownTimeoutMs, DEFAULT_SHUTDOWN_TIMEOUT_MS);
  const exitTimeoutMs = positiveNumber(opts.exitTimeoutMs, DEFAULT_EXIT_TIMEOUT_MS);
  const killGraceMs = positiveNumber(opts.killGraceMs, DEFAULT_KILL_GRACE_MS);

  const nodeCandidates = buildNodeCandidates(opts.nodePath, baseEnv);

  let state = 'idle'; // idle | starting | ready | stopping | stopped | exited | failed
  let child = null;
  let stopRequested = false;
  let startPromise = null;
  let stopPromise = null;
  let nextId = 1;
  const pending = new Map(); // id -> { resolve, reject, method, cleanup }
  let lastInitializeResult = null;

  function safeLog(level, message) {
    try { log(level, message); } catch (_) { /* logging must never break the client */ }
  }

  // ------------------------------------------------------------ outgoing

  function writeMessage(message) {
    const proc = child;
    if (!proc || !proc.stdin) return false;
    const stream = proc.stdin;
    if (stream.destroyed) return false;
    if (stream.writable === false) return false;
    let frame;
    try {
      frame = jsonrpc.encodeFrame(message);
    } catch (err) {
      safeLog('error', 'cannot encode LSP message: ' + errorMessage(err));
      return false;
    }
    try {
      stream.write(frame, (err) => {
        if (err && !stopRequested) safeLog('warn', 'LSP stdin write failed: ' + errorMessage(err));
      });
      return true;
    } catch (err) {
      safeLog('warn', 'LSP stdin write failed: ' + errorMessage(err));
      return false;
    }
  }

  function sendNotification(method, params) {
    const msg = jsonrpc.makeNotification(method, params);
    return writeMessage(msg);
  }

  // --------------------------------------------------------------- pending

  function rejectAllPending(err) {
    const entries = Array.from(pending.values());
    pending.clear();
    for (const entry of entries) {
      try {
        if (entry && typeof entry.cleanup === 'function') entry.cleanup();
      } catch (_) { /* ignore */ }
      try {
        if (entry && typeof entry.reject === 'function') entry.reject(err);
      } catch (_) { /* never let a pending rejection break the exit path */ }
    }
  }

  /**
   * Low-level request used by initialize/shutdown: no state check and an
   * optional internal timeout. Public feature requests go through request().
   */
  function requestRaw(method, params, timeoutMs) {
    return new Promise((resolve, reject) => {
      const id = nextId++;
      let timer = null;
      const entry = {
        method,
        cleanup() {
          if (timer) { clearTimeout(timer); timer = null; }
        },
        resolve(value) {
          entry.cleanup();
          resolve(value);
        },
        reject(err) {
          entry.cleanup();
          reject(err);
        }
      };
      pending.set(id, entry);
      const message = jsonrpc.makeRequest(id, method, params);
      if (!writeMessage(message)) {
        pending.delete(id);
        entry.cleanup();
        reject(makeClientError('cannot write LSP request "' + method + '" to the server', 'LSP_WRITE_FAILED'));
        return;
      }
      if (typeof timeoutMs === 'number' && timeoutMs > 0) {
        timer = unrefTimer(setTimeout(() => {
          if (pending.get(id) !== entry) return;
          pending.delete(id);
          entry.cleanup();
          reject(makeClientError('LSP request "' + method + '" timed out after ' + timeoutMs + ' ms', 'LSP_TIMEOUT'));
        }, timeoutMs));
      }
    });
  }

  // -------------------------------------------------------------- incoming

  function handleNotificationMessage(method, params) {
    if (method === 'textDocument/publishDiagnostics') {
      if (onDiagnostics) {
        try { onDiagnostics(params); } catch (err) { safeLog('error', 'onDiagnostics handler threw: ' + errorMessage(err)); }
      }
      if (onNotification) {
        try { onNotification(method, params); } catch (err) { safeLog('error', 'onNotification handler threw: ' + errorMessage(err)); }
      }
      return;
    }
    if (onNotification) {
      try { onNotification(method, params); } catch (err) { safeLog('error', 'onNotification handler threw: ' + errorMessage(err)); }
    } else {
      safeLog('info', 'ignoring server notification: ' + method);
    }
  }

  function handleFrame(body) {
    let message;
    try {
      message = JSON.parse(body.toString('utf8'));
    } catch (err) {
      safeLog('warn', 'ignoring a server frame that is not valid JSON: ' + errorMessage(err));
      return;
    }
    if (message === null || typeof message !== 'object' || Array.isArray(message)) {
      safeLog('warn', 'ignoring a server frame that is not a JSON object');
      return;
    }
    const hasMethod = Object.prototype.hasOwnProperty.call(message, 'method');
    if (hasMethod) {
      const method = typeof message.method === 'string' ? message.method : '';
      if (Object.prototype.hasOwnProperty.call(message, 'id')) {
        // The Jadeer server never sends requests to the client (v1). Answer
        // defensively so a future server cannot hang forever.
        safeLog('warn', 'unexpected server request: ' + method);
        if (state === 'ready' || state === 'stopping') {
          writeMessage(jsonrpc.makeError(message.id, jsonrpc.ERROR_CODES.MethodNotFound, 'Method not found: ' + method));
        }
        return;
      }
      handleNotificationMessage(method, message.params);
      return;
    }
    if (!Object.prototype.hasOwnProperty.call(message, 'id')) {
      safeLog('warn', 'ignoring a server frame without method or id');
      return;
    }
    const entry = pending.get(message.id);
    if (!entry) {
      // Late response for a cancelled/abandoned request: discard (§4.7).
      safeLog('info', 'ignoring a response for an unknown or cancelled request id');
      return;
    }
    pending.delete(message.id);
    if (message.error !== undefined && message.error !== null) {
      entry.reject(rpcError(message.error, entry.method));
    } else {
      entry.resolve(message.result === undefined ? null : message.result);
    }
  }

  // ------------------------------------------------------- child management

  function flushStderr(proc) {
    const rest = proc && proc.__jadeerStderr;
    if (!proc) return;
    proc.__jadeerStderr = '';
    if (typeof rest === 'string' && rest.length > 0) {
      const line = rest.replace(/\r$/, '');
      if (line.length > 0) safeLog('info', line);
    }
  }

  function forwardStderr(proc, chunk) {
    let text;
    try { text = Buffer.isBuffer(chunk) ? chunk.toString('utf8') : String(chunk); } catch (_) { return; }
    proc.__jadeerStderr = (proc.__jadeerStderr || '') + text;
    let buf = proc.__jadeerStderr;
    while (true) {
      const idx = buf.indexOf('\n');
      if (idx === -1) break;
      let line = buf.slice(0, idx);
      if (line.endsWith('\r')) line = line.slice(0, -1);
      buf = buf.slice(idx + 1);
      if (line.length > 0) safeLog('info', line.length > 8000 ? line.slice(0, 8000) + '…' : line);
    }
    if (buf.length > MAX_STDERR_BUFFER_CHARS) {
      safeLog('info', buf.slice(0, MAX_STDERR_BUFFER_CHARS) + '…');
      buf = '';
    }
    proc.__jadeerStderr = buf;
  }

  function killProcess(proc, signal) {
    if (!proc) return;
    try {
      if (proc.exitCode !== null && proc.exitCode !== undefined) return;
      if (proc.killed) return;
    } catch (_) { /* ignore */ }
    try {
      if (signal) proc.kill(signal);
      else proc.kill();
    } catch (err) {
      try { proc.kill(); } catch (_) { /* already gone */ }
    }
  }

  function whenExited(proc, timeoutMs) {
    if (!proc) return Promise.resolve(true);
    if (proc.__jadeerExited) return Promise.resolve(true);
    if (proc.exitCode !== null && proc.exitCode !== undefined && proc.__jadeerExitInfo) return Promise.resolve(true);
    return new Promise((resolve) => {
      let done = false;
      const finish = (value) => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        resolve(value);
      };
      const timer = unrefTimer(setTimeout(() => finish(false), timeoutMs));
      if (proc.__jadeerExitPromise) proc.__jadeerExitPromise.then(() => finish(true), () => finish(true));
    });
  }

  function markExited(proc, info) {
    if (!proc || proc.__jadeerExited) return;
    proc.__jadeerExited = true;
    proc.__jadeerExitInfo = info;
    if (proc.__jadeerResolveExit) proc.__jadeerResolveExit(info);
  }

  // --------------------------------------------------------------- start

  async function startCandidate(candidate) {
    if (!serverPath) {
      throw makeClientError('LSP serverPath is empty (set jadeer.lsp.serverPath)', 'LSP_NO_SERVER');
    }
    state = 'starting';
    stopRequested = false;
    let proc;
    try {
      proc = spawnImpl(candidate.command, [serverPath, '--stdio'], {
        cwd,
        windowsHide: true,
        shell: false,
        stdio: ['pipe', 'pipe', 'pipe'],
        env: candidate.env
      });
    } catch (err) {
      throw makeClientError('cannot start Node.js using ' + candidate.label + ': ' + errorMessage(err), 'LSP_SPAWN_FAILED');
    }
    if (!proc || typeof proc.on !== 'function' || !proc.stdin || !proc.stdout) {
      try { if (proc && typeof proc.kill === 'function') proc.kill(); } catch (_) { /* ignore */ }
      throw makeClientError('cannot start Node.js using ' + candidate.label + ': spawn returned no usable child process', 'LSP_SPAWN_FAILED');
    }

    proc.__jadeerStderr = '';
    proc.__jadeerExitPromise = new Promise((resolve) => { proc.__jadeerResolveExit = resolve; });
    child = proc;

    const localDecoder = jsonrpc.createFrameDecoder({
      onFrame: handleFrame,
      onFatal: (err) => {
        safeLog('error', 'server stdout is not a valid LSP frame stream: ' + errorMessage(err));
        if (state === 'starting') {
          rejectAllPending(makeClientError('invalid LSP frame stream during initialize', 'LSP_PROTOCOL'));
          killProcess(proc);
        } else if (state === 'ready') {
          // Let the close handler report the unexpected exit.
          killProcess(proc);
        }
      }
    });

    proc.stdout.on('data', (chunk) => {
      try { localDecoder.feed(chunk); } catch (err) {
        safeLog('error', 'frame decoder failed: ' + errorMessage(err));
      }
    });
    if (proc.stderr && typeof proc.stderr.on === 'function') {
      proc.stderr.on('data', (chunk) => forwardStderr(proc, chunk));
    }
    proc.stdin.on('error', (err) => {
      safeLog('warn', 'LSP stdin error: ' + errorMessage(err));
    });

    proc.on('error', (err) => {
      safeLog('error', 'Node.js process error using ' + candidate.label + ': ' + errorMessage(err));
      if (state === 'starting' && child === proc) {
        rejectAllPending(makeClientError('cannot start Node.js using ' + candidate.label + ': ' + errorMessage(err), 'LSP_SPAWN_FAILED'));
      }
    });

    proc.on('close', (code, signal) => {
      flushStderr(proc);
      markExited(proc, { code, signal });
      if (child !== proc) return;
      if (state === 'starting') {
        rejectAllPending(makeClientError(
          'server exited before initialize completed (code=' + code + ', signal=' + signal + ') using ' + candidate.label,
          'LSP_EARLY_EXIT'
        ));
      } else if (state === 'ready' && !stopRequested) {
        child = null;
        state = 'exited';
        rejectAllPending(makeClientError(
          'LSP server exited unexpectedly (code=' + code + ', signal=' + signal + ')',
          'LSP_SERVER_EXITED'
        ));
        if (onExit) {
          try { onExit({ code, signal }); } catch (err) { safeLog('error', 'onExit handler threw: ' + errorMessage(err)); }
        }
      }
    });

    try {
      const result = await requestRaw('initialize', initializeParams, initializeTimeoutMs);
      if (stopRequested) throw makeClientError('LSP client stopped during initialize', 'LSP_STOPPED');
      if (child !== proc) throw makeClientError('server exited during initialize', 'LSP_EARLY_EXIT');
      // Handshake: initialized notification immediately after the response.
      if (!sendNotification('initialized', {})) {
        throw makeClientError('cannot send the initialized notification', 'LSP_WRITE_FAILED');
      }
      state = 'ready';
      lastInitializeResult = result;
      return result;
    } catch (err) {
      rejectAllPending(makeClientError(errorMessage(err), err && err.code));
      try { if (proc.stdin) proc.stdin.end(); } catch (_) { /* ignore */ }
      killProcess(proc);
      await whenExited(proc, exitTimeoutMs + killGraceMs);
      if (!proc.__jadeerExited) {
        killProcess(proc, 'SIGKILL');
        await whenExited(proc, killGraceMs);
      }
      try { if (proc.stdout && typeof proc.stdout.removeAllListeners === 'function') proc.stdout.removeAllListeners('data'); } catch (_) { /* ignore */ }
      if (child === proc) child = null;
      // The caller decides whether another candidate is tried. If stop() was
      // requested while this candidate was starting, do not overwrite the
      // stopping/stopped state.
      if (!stopRequested) state = 'starting';
      throw err;
    }
  }

  function describeFailures(candidates, failures) {
    const parts = [];
    for (let i = 0; i < candidates.length; i++) {
      const c = candidates[i];
      const f = failures.find((x) => x.id === c.id);
      if (f) parts.push(c.label + ': ' + f.message);
    }
    return 'no usable Node.js executable for the Jadeer LSP server (tried ' + parts.join('; ') + '). ' +
      'Set jadeer.lsp.nodePath to a Node.js >= 16.17 executable, or install Node.js on PATH.';
  }

  function start() {
    if (state === 'ready') return Promise.resolve(lastInitializeResult);
    if (startPromise) return startPromise;
    startPromise = (async () => {
      const failures = [];
      for (const candidate of nodeCandidates) {
        if (stopRequested) break;
        try {
          const result = await startCandidate(candidate);
          return result;
        } catch (err) {
          failures.push({ id: candidate.id, label: candidate.label, message: errorMessage(err) });
          safeLog('warn', 'LSP node candidate failed (' + candidate.label + '): ' + errorMessage(err));
          if (child) {
            // startCandidate already killed and awaited it on failure; make sure.
            killProcess(child);
            child = null;
          }
        }
      }
      state = stopRequested ? 'stopped' : 'failed';
      const message = stopRequested
        ? 'LSP client was stopped before the server became ready'
        : describeFailures(nodeCandidates, failures);
      const err = makeClientError(message, stopRequested ? 'LSP_STOPPED' : 'LSP_START_FAILED');
      err.failures = failures;
      safeLog('error', message);
      throw err;
    })();
    // Avoid an unhandled rejection if a caller ignores the returned promise
    // (the real consumer always awaits/catches it).
    startPromise.catch(() => {});
    return startPromise;
  }

  // -------------------------------------------------------------- requests

  function cancelledError(method) {
    const e = new Error(method + ': Request cancelled');
    e.code = jsonrpc.ERROR_CODES.RequestCancelled;
    e.isLspError = true;
    e.cancelled = true;
    return e;
  }

  /**
   * Public feature request. Allowed only while the client is ready; there is
   * deliberately no short timeout (the server's analysis is bounded and
   * in-process). Pending requests are rejected on crash/stop.
   */
  function request(method, params, options) {
    const o = options && typeof options === 'object' ? options : {};
    return new Promise((resolve, reject) => {
      if (state !== 'ready' || !child) {
        reject(makeClientError('LSP client is not ready (state=' + state + ')', 'LSP_NOT_READY'));
        return;
      }
      const token = o.token && typeof o.token === 'object' ? o.token : null;
      const signal = o.signal && typeof o.signal === 'object' ? o.signal : null;
      try {
        if ((token && token.isCancellationRequested === true) || (signal && signal.aborted === true)) {
          reject(cancelledError(method));
          return;
        }
      } catch (_) { /* fall through: treat an unreadable token as not cancelled */ }

      const id = nextId++;
      let settled = false;
      let cancelDisposable = null;
      let onAbort = null;
      let cleanup = function () {};

      const settle = (fn, value) => {
        if (settled) return;
        settled = true;
        pending.delete(id);
        try { cleanup(); } catch (_) { /* ignore */ }
        fn(value);
      };

      const entry = {
        method,
        cleanup() { try { cleanup(); } catch (_) { /* ignore */ } },
        resolve(value) { settle(resolve, value); },
        reject(err) { settle(reject, err); }
      };
      pending.set(id, entry);

      const cancel = () => {
        if (settled) return;
        // §4.7: tell the server, then discard any late response locally.
        if (child) writeMessage(jsonrpc.makeNotification('$/cancelRequest', { id }));
        settle(reject, cancelledError(method));
      };

      cleanup = () => {
        if (cancelDisposable) {
          try {
            if (typeof cancelDisposable.dispose === 'function') cancelDisposable.dispose();
          } catch (_) { /* ignore */ }
          cancelDisposable = null;
        }
        if (onAbort && signal && typeof signal.removeEventListener === 'function') {
          try { signal.removeEventListener('abort', onAbort); } catch (_) { /* ignore */ }
        }
        onAbort = null;
      };

      if (token && typeof token.onCancellationRequested === 'function') {
        try {
          cancelDisposable = token.onCancellationRequested(() => cancel());
        } catch (err) {
          safeLog('warn', 'cannot subscribe to the cancellation token: ' + errorMessage(err));
        }
      }
      if (signal && typeof signal.addEventListener === 'function') {
        onAbort = () => cancel();
        try { signal.addEventListener('abort', onAbort, { once: true }); } catch (_) { onAbort = null; }
      }

      if (!writeMessage(jsonrpc.makeRequest(id, method, params))) {
        settle(reject, makeClientError('cannot write LSP request "' + method + '" to the server', 'LSP_WRITE_FAILED'));
      }
    });
  }

  function notify(method, params) {
    if (state !== 'ready') return false;
    return sendNotification(method, params);
  }

  // ----------------------------------------------------------------- stop

  async function performStop() {
    stopRequested = true;
    if (state === 'starting' || state === 'idle') state = 'stopping';
    const proc = child;
    if (!proc) {
      rejectAllPending(makeClientError('LSP client stopped', 'LSP_STOPPED'));
      state = 'stopped';
      return;
    }
    if (state === 'ready') {
      state = 'stopping';
      try {
        await requestRaw('shutdown', undefined, shutdownTimeoutMs);
      } catch (err) {
        safeLog('warn', 'LSP shutdown handshake did not complete: ' + errorMessage(err));
      }
      sendNotification('exit', undefined);
      try { proc.stdin.end(); } catch (_) { /* ignore */ }
      let exited = await whenExited(proc, exitTimeoutMs);
      if (!exited) {
        killProcess(proc, 'SIGTERM');
        exited = await whenExited(proc, killGraceMs);
      }
      if (!exited) {
        killProcess(proc, 'SIGKILL');
        await whenExited(proc, killGraceMs);
      }
    } else {
      // starting / stopping / exited: no handshake, kill immediately.
      rejectAllPending(makeClientError('LSP client stopped', 'LSP_STOPPED'));
      try { if (proc.stdin) proc.stdin.end(); } catch (_) { /* ignore */ }
      killProcess(proc, 'SIGTERM');
      let exited = await whenExited(proc, exitTimeoutMs);
      if (!exited) {
        killProcess(proc, 'SIGKILL');
        exited = await whenExited(proc, killGraceMs);
      }
    }
    rejectAllPending(makeClientError('LSP client stopped', 'LSP_STOPPED'));
    if (child === proc) child = null;
    try { if (proc.stdout && typeof proc.stdout.removeAllListeners === 'function') proc.stdout.removeAllListeners('data'); } catch (_) { /* ignore */ }
    state = 'stopped';
  }

  function stop() {
    if (stopPromise) return stopPromise;
    stopRequested = true;
    stopPromise = performStop().catch((err) => {
      safeLog('error', 'error while stopping the LSP client: ' + errorMessage(err));
      rejectAllPending(makeClientError('LSP client stopped', 'LSP_STOPPED'));
      state = 'stopped';
    });
    return stopPromise;
  }

  function kill() {
    stopRequested = true;
    if (startPromise) startPromise.catch(() => {});
    rejectAllPending(makeClientError('LSP client killed', 'LSP_STOPPED'));
    const proc = child;
    if (proc) {
      try { if (proc.stdin) proc.stdin.end(); } catch (_) { /* ignore */ }
      killProcess(proc, 'SIGKILL');
    }
    if (state !== 'stopped') state = 'stopped';
  }

  return {
    start,
    request,
    notify,
    stop,
    kill,
    dispose: stop,
    getState() { return state; },
    isReady() { return state === 'ready'; },
    getInitializeResult() { return lastInitializeResult; },
    getPid() { return child && typeof child.pid === 'number' ? child.pid : null; }
  };
}

module.exports = {
  createLspClient,
  buildNodeCandidates,
  DEFAULT_INITIALIZE_TIMEOUT_MS,
  DEFAULT_SHUTDOWN_TIMEOUT_MS,
  DEFAULT_EXIT_TIMEOUT_MS,
  DEFAULT_KILL_GRACE_MS
};
