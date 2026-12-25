'use strict';

// Read-only bridge to the unified native CLI:
//   jadeer check <absEntry> [--sema-root <absRoot>] --json
// Only stdout is interpreted (schemaVersion 1 document); stderr is retained as
// a bounded tail for logging only. No files are written by this module.
// Contract: docs/JADEER_LSP_CONTRACT.md §2.3, §6.2, §6.3.

const childProcess = require('child_process');
const fs = require('fs');
const path = require('path');
const {
  MAX_CLI_STDOUT_BYTES,
  MAX_CLI_STDERR_BYTES,
  KILL_GRACE_MS
} = require('./config');

const VALID_SEVERITIES = ['error', 'warning', 'note'];
const VALID_PHASES = ['lex', 'parse', 'sema', 'hir', 'lower', 'link', 'emit'];
const CODE_RE = /^[A-Za-z][A-Za-z0-9_()]*$/;

function isNonNegInt(v) {
  return typeof v === 'number' && Number.isInteger(v) && v >= 0;
}

function isPosInt(v) {
  return typeof v === 'number' && Number.isInteger(v) && v >= 1;
}

function isPlainObject(v) {
  return v !== null && typeof v === 'object' && !Array.isArray(v);
}

/**
 * Build the frozen argv (§6.2). `--json` is always last; never
 * `--diagnostics-json`, `-o`, `--`, `build` or `run`.
 */
function buildArgv(entry, semaRoot) {
  if (typeof entry !== 'string' || entry.length === 0) throw new TypeError('entry must be a non-empty string');
  const argv = ['check', entry];
  if (typeof semaRoot === 'string' && semaRoot.length > 0) argv.push('--sema-root', semaRoot);
  argv.push('--json');
  return argv;
}

/** Validate one diagnostic entry of a schemaVersion 1 document. */
function validateDiagnostic(d) {
  if (!isPlainObject(d)) return 'diagnostic is not an object';
  if (VALID_SEVERITIES.indexOf(d.severity) === -1) return 'invalid severity';
  if (VALID_PHASES.indexOf(d.phase) === -1) return 'invalid phase';
  if (typeof d.code !== 'string' || !CODE_RE.test(d.code)) return 'invalid code';
  if (typeof d.message !== 'string' || d.message.length === 0) return 'invalid message';
  if (typeof d.module !== 'string') return 'invalid module';
  if (d.file !== undefined) {
    if (typeof d.file !== 'string' || d.file.length === 0) return 'invalid file';
  }
  if (d.span !== undefined) {
    if (d.file === undefined) return 'span without file';
    const s = d.span;
    if (!isPlainObject(s)) return 'span is not an object';
    if (!isPosInt(s.startLine) || !isPosInt(s.startColumn) || !isPosInt(s.endLine) || !isPosInt(s.endColumn)) {
      return 'span positions must be positive integers';
    }
    if (s.startLine > s.endLine || (s.startLine === s.endLine && s.startColumn > s.endColumn)) {
      return 'span start after end';
    }
  }
  return null;
}

/**
 * §6.3 minimal validation of a parsed diagnostic document.
 * Returns { ok: true } or { ok: false, reason }.
 * `exitCode` is 0 or 4 when called for a CLI result.
 */
function validateDiagnosticDocument(doc, exitCode) {
  const bad = (reason) => ({ ok: false, reason });
  if (!isPlainObject(doc)) return bad('document is not a JSON object');
  if (doc.schemaVersion !== 1) return bad('schemaVersion must be 1');
  if (typeof doc.ok !== 'boolean') return bad('ok must be a boolean');
  if (typeof doc.entry !== 'string') return bad('entry must be a string');
  if (typeof doc.module !== 'string') return bad('module must be a string');
  if (doc.mode !== 'single' && doc.mode !== 'project') return bad('mode must be "single" or "project"');
  if (doc.mode === 'single') {
    if (doc.semaRoot !== null) return bad('semaRoot must be null in single mode');
  } else if (typeof doc.semaRoot !== 'string') {
    return bad('semaRoot must be a string in project mode');
  }
  const summary = doc.summary;
  if (!isPlainObject(summary)) return bad('summary must be an object');
  for (const key of ['errors', 'warnings', 'notes', 'total']) {
    if (!isNonNegInt(summary[key])) return bad('summary.' + key + ' must be a non-negative integer');
  }
  if (!Array.isArray(doc.diagnostics)) return bad('diagnostics must be an array');
  if (summary.total !== doc.diagnostics.length) return bad('summary.total !== diagnostics.length');
  if (summary.total !== summary.errors + summary.warnings + summary.notes) return bad('summary.total !== errors+warnings+notes');
  if (doc.ok !== (summary.errors === 0)) return bad('ok must equal (errors === 0)');
  for (let i = 0; i < doc.diagnostics.length; i++) {
    const why = validateDiagnostic(doc.diagnostics[i]);
    if (why) return bad('diagnostics[' + i + ']: ' + why);
  }
  if (exitCode === 0 && doc.ok !== true) return bad('exit 0 requires ok === true');
  if (exitCode === 4 && doc.ok !== false) return bad('exit 4 requires ok === false');
  return { ok: true };
}

function appendTail(current, chunk, maxBytes) {
  if (!chunk || chunk.length === 0) return current;
  if (chunk.length >= maxBytes) return chunk.slice(chunk.length - maxBytes);
  const combined = current.length === 0 ? chunk : Buffer.concat([current, chunk]);
  if (combined.length <= maxBytes) return combined;
  return combined.slice(combined.length - maxBytes);
}

function statIsDirectory(p) {
  try {
    return fs.statSync(p).isDirectory();
  } catch (_) {
    return false;
  }
}

function classifySpawnError(err, cliPath) {
  const code = err && err.code;
  if (code === 'ENOENT') return 'tool-missing';
  if (code === 'EACCES') {
    if (statIsDirectory(cliPath)) return 'spawn-error';
    return 'tool-missing';
  }
  return 'spawn-error';
}

function errorInfo(err) {
  if (!err) return { code: null, message: 'unknown error' };
  return { code: err.code || null, message: String(err.message || err) };
}

/**
 * Run one native check.
 *
 * options: {
 *   cliPath, entry, semaRoot, cwd, timeoutMs, signal (AbortSignal),
 *   spawnImpl (default child_process.spawn), maxStdoutBytes, maxStderrBytes,
 *   killGraceMs, env (testing only; default process.env)
 * }
 *
 * Resolves (never rejects) with:
 *   { kind: 'ok', exitCode: 0|4, document, ... }
 *   { kind: 'cancelled' | 'timeout' | 'usage-error' | 'env-error' |
 *           'tool-missing' | 'spawn-error' | 'invalid-output', exitCode, reason?, error?, ... }
 * plus { durationMs, argv, stderrTail, exitCode }.
 */
function runNativeCheck(options) {
  const o = options && typeof options === 'object' ? options : {};
  const startedAt = Date.now();
  const cliPath = typeof o.cliPath === 'string' && o.cliPath.length > 0 ? o.cliPath : 'jadeer';
  const entry = path.resolve(typeof o.entry === 'string' ? o.entry : '');
  const semaRoot = typeof o.semaRoot === 'string' && o.semaRoot.length > 0 ? path.resolve(o.semaRoot) : null;
  const cwd = typeof o.cwd === 'string' && o.cwd.length > 0 ? path.resolve(o.cwd) : (semaRoot || path.dirname(entry));
  const timeoutMs = typeof o.timeoutMs === 'number' && Number.isFinite(o.timeoutMs) && o.timeoutMs > 0 ? o.timeoutMs : 10000;
  const maxStdoutBytes = typeof o.maxStdoutBytes === 'number' && o.maxStdoutBytes > 0 ? o.maxStdoutBytes : MAX_CLI_STDOUT_BYTES;
  const maxStderrBytes = typeof o.maxStderrBytes === 'number' && o.maxStderrBytes > 0 ? o.maxStderrBytes : MAX_CLI_STDERR_BYTES;
  const killGraceMs = typeof o.killGraceMs === 'number' && o.killGraceMs >= 0 ? o.killGraceMs : KILL_GRACE_MS;
  const spawnImpl = typeof o.spawnImpl === 'function' ? o.spawnImpl : childProcess.spawn;
  const signal = o.signal && typeof o.signal === 'object' ? o.signal : null;
  const env = o.env && typeof o.env === 'object' ? o.env : process.env;

  const argv = buildArgv(entry, semaRoot);

  return new Promise((resolve) => {
    let settled = false;
    let state = 'running'; // running | timedout | cancelled
    let finishedAttempt = null; // token for ignoring events from superseded attempts
    let activeChild = null;
    let timeoutTimer = null;
    let graceTimer = null;
    let stdoutChunks = [];
    let stdoutBytes = 0;
    let stderrTail = Buffer.alloc(0);
    let onAbort = null;

    function cleanupTimers() {
      if (timeoutTimer) {
        clearTimeout(timeoutTimer);
        timeoutTimer = null;
      }
      if (graceTimer) {
        clearTimeout(graceTimer);
        graceTimer = null;
      }
    }

    function finish(result) {
      if (settled) return;
      settled = true;
      cleanupTimers();
      if (signal && onAbort) {
        try { signal.removeEventListener('abort', onAbort); } catch (_) { /* ignore */ }
      }
      result.durationMs = Date.now() - startedAt;
      result.exitCode = result.exitCode === undefined ? null : result.exitCode;
      result.argv = argv.slice();
      result.stderrTail = stderrTail.toString('utf8');
      resolve(result);
    }

    function killChild(child, sig) {
      try {
        if (child && typeof child.kill === 'function') child.kill(sig || 'SIGTERM');
      } catch (_) { /* ignore */ }
    }

    function armGrace(child) {
      if (graceTimer) return;
      graceTimer = setTimeout(() => {
        graceTimer = null;
        if (settled) return;
        // Grace expired: escalate and force-settle with the pending kind.
        killChild(child, 'SIGKILL');
        finish({ kind: state === 'cancelled' ? 'cancelled' : 'timeout' });
      }, killGraceMs);
    }

    function beginAttempt(executable, isRetry) {
      stdoutChunks = [];
      stdoutBytes = 0;
      stderrTail = Buffer.alloc(0);
      const token = { isRetry };
      finishedAttempt = token;
      timeoutTimer = setTimeout(() => {
        timeoutTimer = null;
        if (settled || finishedAttempt !== token || state !== 'running') return;
        state = 'timedout';
        killChild(activeChild, 'SIGTERM');
        armGrace(activeChild);
      }, timeoutMs);

      let child;
      try {
        child = spawnImpl(executable, argv.slice(), {
          shell: false,
          windowsHide: true,
          stdio: ['ignore', 'pipe', 'pipe'],
          cwd,
          env
        });
      } catch (err) {
        if (finishedAttempt === token && state === 'running') {
          finish({ kind: classifySpawnError(err, executable), error: errorInfo(err) });
        }
        return;
      }
      activeChild = child;
      const live = () => finishedAttempt === token && !settled;

      if (child && child.stdout && typeof child.stdout.on === 'function') {
        child.stdout.on('data', (chunk) => {
          if (!live()) return;
          if (state !== 'running') return;
          const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
          stdoutChunks.push(buf);
          stdoutBytes += buf.length;
          if (stdoutBytes > maxStdoutBytes) {
            stdoutChunks = [];
            stdoutBytes = 0;
            killChild(child, 'SIGKILL');
            finish({ kind: 'invalid-output', reason: 'CLI stdout exceeded ' + maxStdoutBytes + ' bytes' });
          }
        });
        child.stdout.on('error', () => { /* treated like EOF; close decides */ });
      }
      if (child && child.stderr && typeof child.stderr.on === 'function') {
        child.stderr.on('data', (chunk) => {
          if (!live()) return;
          const buf = Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk);
          stderrTail = appendTail(stderrTail, buf, maxStderrBytes);
        });
        child.stderr.on('error', () => { /* ignore */ });
      }
      if (child && typeof child.on === 'function') {
        child.on('error', (err) => {
          if (!live()) return;
          if (state !== 'running') return;
          const code = err && err.code;
          const canRetry = !isRetry && process.platform === 'win32' && code === 'ENOENT' && path.extname(executable) === '';
          if (canRetry) {
            cleanupTimers();
            finishedAttempt = null; // detach this attempt's remaining events
            beginAttempt(executable + '.exe', true);
            return;
          }
          finish({ kind: classifySpawnError(err, executable), error: errorInfo(err) });
        });
        child.on('close', (code, sig) => {
          if (!live()) return;
          if (state === 'timedout') {
            finish({ kind: 'timeout', exitCode: code === undefined ? null : code, signal: sig || null });
            return;
          }
          if (state === 'cancelled') {
            finish({ kind: 'cancelled', exitCode: code === undefined ? null : code, signal: sig || null });
            return;
          }
          if (code === 0 || code === 4) {
            const raw = Buffer.concat(stdoutChunks, stdoutBytes).toString('utf8');
            let doc;
            try {
              doc = JSON.parse(raw);
            } catch (err) {
              finish({ kind: 'invalid-output', exitCode: code, reason: 'CLI stdout is not valid JSON' });
              return;
            }
            const verdict = validateDiagnosticDocument(doc, code);
            if (!verdict.ok) {
              finish({ kind: 'invalid-output', exitCode: code, reason: verdict.reason });
              return;
            }
            finish({ kind: 'ok', exitCode: code, document: doc });
            return;
          }
          if (code === 2) {
            finish({ kind: 'usage-error', exitCode: code });
            return;
          }
          if (code === 3) {
            finish({ kind: 'env-error', exitCode: code });
            return;
          }
          finish({ kind: 'spawn-error', exitCode: code === undefined ? null : code, signal: sig || null });
        });
      }
    }

    onAbort = () => {
      if (settled || state !== 'running') return;
      state = 'cancelled';
      cleanupTimers();
      killChild(activeChild, 'SIGTERM');
      // Do not resolve until the child closes or the grace expires so the
      // caller can clean up its shadow directory only after the child is gone.
      armGrace(activeChild);
    };

    if (signal) {
      if (signal.aborted) {
        finish({ kind: 'cancelled' });
        return;
      }
      try {
        signal.addEventListener('abort', onAbort, { once: true });
      } catch (_) { /* ignore */ }
    }

    beginAttempt(cliPath, false);
  });
}

module.exports = {
  VALID_SEVERITIES,
  VALID_PHASES,
  CODE_RE,
  buildArgv,
  validateDiagnostic,
  validateDiagnosticDocument,
  runNativeCheck
};
