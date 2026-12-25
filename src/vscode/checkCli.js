'use strict';

// Reference-compiler diagnostic bridge: spawns `jadeer check <root>` and
// parses the human-readable blocks written to stderr.
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §5.

const { spawn } = require('child_process');
const fs = require('fs');
const path = require('path');
const os = require('os');

const DEFAULT_CHECK_TIMEOUT_MS = 10000;
const MIN_CHECK_TIMEOUT_MS = 1;
const MAX_CHECK_TIMEOUT_MS = 120000;
const MAX_STDERR_CHARS = 8 * 1024 * 1024;

// Frozen header grammar of render.rs blocks.
const HEADER_RE = /^(?:(.+?):(\d+):(\d+):\s+)?(parse|semantic|lower|runtime)\[([A-Za-z0-9_]+(?:\([^)]*\))?)\]:\s(.*)$/;
const NOTE_RE = /^ {4}= note: (.*) \((\d+):(\d+)\)\s*$/;

/**
 * Parse `jadeer check` stderr blocks into RawDiagnostic[] (0-based positions).
 * Lines that do not start a recognizable block are ignored.
 */
function parseCheckOutput(text) {
  if (typeof text !== 'string') {
    throw new TypeError('parseCheckOutput(text): text must be a string');
  }
  const lines = text.split('\n');
  const out = [];
  let current = null;
  let inBlock = false;
  for (let k = 0; k < lines.length; k++) {
    let line = lines[k];
    if (line.length > 0 && line.charCodeAt(line.length - 1) === 13) line = line.slice(0, -1);
    if (inBlock && line.startsWith('    ')) {
      // Indented continuation lines belong to the current diagnostic: source
      // line / caret line are skipped, notes become `related` entries.
      if (current) {
        const note = NOTE_RE.exec(line);
        if (note) {
          current.related.push({
            message: note[1],
            line: Number(note[2]) - 1,
            character: Number(note[3]) - 1
          });
        }
      }
      continue;
    }
    inBlock = false;
    current = null;
    const m = HEADER_RE.exec(line);
    if (!m) continue;
    const hasLocation = m[1] !== undefined;
    const diag = {
      path: hasLocation ? m[1] : null,
      line: hasLocation ? Number(m[2]) - 1 : null,
      character: hasLocation ? Number(m[3]) - 1 : null,
      category: m[4],
      code: m[5],
      message: m[6],
      related: []
    };
    out.push(diag);
    current = diag;
    inBlock = true;
  }
  return out;
}

/** Sanitize a document-relative path so it can never escape the root. */
function safeRelativePath(relativePath) {
  let rel = typeof relativePath === 'string' ? relativePath : '';
  rel = rel.replace(/\\/g, '/');
  const parts = [];
  for (const seg of rel.split('/')) {
    if (seg === '' || seg === '.') continue;
    if (seg === '..') continue;
    parts.push(seg);
  }
  if (parts.length === 0) return 'main.jde';
  return parts.join('/');
}

async function writeFilesInto(root, files) {
  if (!Array.isArray(files)) return;
  const rootAbs = path.resolve(root);
  for (const f of files) {
    if (!f || typeof f.text !== 'string') continue;
    const rel = safeRelativePath(f.relativePath);
    const dest = path.resolve(rootAbs, rel);
    if (dest !== rootAbs && !dest.startsWith(rootAbs + path.sep)) continue;
    await fs.promises.mkdir(path.dirname(dest), { recursive: true });
    await fs.promises.writeFile(dest, f.text, 'utf8');
  }
}

/** mkdtemp under os.tmpdir() with `prefix`, then write the given files. */
async function writeTempRoot(prefix, files) {
  const raw = typeof prefix === 'string' && prefix.length > 0 ? prefix : 'jadeer-vscode-check-';
  const safePrefix = raw.replace(/[\\/:*?"<>|]/g, '_');
  const root = await fs.promises.mkdtemp(path.join(os.tmpdir(), safePrefix));
  try {
    await writeFilesInto(root, files);
    return root;
  } catch (err) {
    await cleanupTempRoot(root);
    throw err;
  }
}

/** Recursively remove a temp root; failures are only logged (never thrown). */
async function cleanupTempRoot(root, log) {
  if (typeof root !== 'string' || root.length === 0) return;
  try {
    await fs.promises.rm(root, { recursive: true, force: true });
  } catch (err) {
    try {
      if (typeof log === 'function') log('warn', 'Jadeer: 清理临时目录失败: ' + root + ' — ' + String(err && err.message ? err.message : err));
    } catch (_) { /* ignore logging failures */ }
  }
}

function clampTimeout(timeoutMs) {
  if (typeof timeoutMs !== 'number' || !Number.isFinite(timeoutMs)) return DEFAULT_CHECK_TIMEOUT_MS;
  return Math.min(MAX_CHECK_TIMEOUT_MS, Math.max(MIN_CHECK_TIMEOUT_MS, Math.floor(timeoutMs)));
}

function cancelledResult(stderrSoFar) {
  return {
    kind: 'spawn-error',
    exitCode: null,
    diagnostics: [],
    stderr: stderrSoFar && stderrSoFar.length > 0 ? stderrSoFar : 'jadeer: check cancelled'
  };
}

/** Classify a spawn 'error' event. May return the retry sentinel. */
async function classifySpawnError(err, cliPath) {
  const code = err && err.code;
  const message = err && err.message ? err.message : String(err);
  if (code === 'ENOENT' || code === 'EACCES') {
    let stat = null;
    try { stat = await fs.promises.stat(cliPath); } catch (_) { stat = null; }
    if (stat && stat.isDirectory()) {
      // A directory is a configuration mistake, not a missing CLI → spawn-error.
      return { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: message };
    }
    if (code === 'ENOENT' && process.platform === 'win32' && path.basename(cliPath).indexOf('.') === -1) {
      return { kind: '__retry-exe' };
    }
    return { kind: 'tool-missing', exitCode: null, diagnostics: [], stderr: message };
  }
  return { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: message };
}

/** Spawn one `jadeer check` process; resolves to CheckRunResult (or retry sentinel). */
function spawnAttempt(cliPath, rootPath, timeoutMs, signal) {
  return new Promise((resolve) => {
    let child;
    try {
      child = spawn(cliPath, ['check', rootPath], {
        cwd: rootPath,
        windowsHide: true,
        shell: false
      });
    } catch (err) {
      resolve({ kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: String(err && err.message ? err.message : err) });
      return;
    }

    let settled = false;
    let stderr = '';
    let exitCode = null;
    let timedOut = false;
    let aborted = false;
    let spawnErr = null;
    let timer = null;
    let graceTimer = null;
    let abortHandler = null;

    function detachAbort() {
      if (signal && abortHandler && typeof signal.removeEventListener === 'function') {
        try { signal.removeEventListener('abort', abortHandler); } catch (_) { /* ignore */ }
      }
      abortHandler = null;
    }
    function finish(result) {
      if (settled) return;
      settled = true;
      if (timer) { clearTimeout(timer); timer = null; }
      if (graceTimer) { clearTimeout(graceTimer); graceTimer = null; }
      detachAbort();
      resolve(result);
    }
    function killChild() {
      try { if (!child.killed) child.kill(); } catch (_) { /* ignore */ }
      try { if (child.exitCode === null && child.signalCode === null) child.kill('SIGKILL'); } catch (_) { /* ignore */ }
    }
    function timeoutResult() {
      return { kind: 'timeout', exitCode: typeof exitCode === 'number' ? exitCode : null, diagnostics: [], stderr };
    }

    child.on('error', (err) => {
      if (spawnErr) return;
      spawnErr = err;
      classifySpawnError(err, cliPath).then((result) => {
        finish(result);
      }).catch((e) => {
        finish({ kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: String(e && e.message ? e.message : e) });
      });
    });

    if (child.stdout) {
      child.stdout.on('data', () => { /* drain; diagnostics live on stderr */ });
      child.stdout.on('error', () => { /* ignore */ });
    }
    if (child.stderr) {
      child.stderr.on('data', (chunk) => {
        if (stderr.length < MAX_STDERR_CHARS) {
          stderr += chunk.toString('utf8');
          if (stderr.length > MAX_STDERR_CHARS) stderr = stderr.slice(0, MAX_STDERR_CHARS);
        }
      });
      child.stderr.on('error', () => { /* ignore */ });
    }

    timer = setTimeout(() => {
      timedOut = true;
      killChild();
      // Safety net: resolve even if the process never emits 'close'.
      graceTimer = setTimeout(() => { finish(timeoutResult()); }, 1500);
    }, timeoutMs);
    if (timer && typeof timer.unref === 'function') timer.unref();

    abortHandler = () => {
      if (aborted) return;
      aborted = true;
      killChild();
      graceTimer = setTimeout(() => { finish(cancelledResult(stderr)); }, 1500);
    };
    if (signal) {
      try {
        if (signal.aborted) abortHandler();
        else if (typeof signal.addEventListener === 'function') signal.addEventListener('abort', abortHandler, { once: true });
      } catch (_) { /* ignore */ }
    }

    child.on('close', (code) => {
      exitCode = typeof code === 'number' ? code : null;
      if (spawnErr) return; // classification is in flight
      if (aborted) { finish(cancelledResult(stderr)); return; }
      if (timedOut) { finish(timeoutResult()); return; }
      if (code === 0) {
        finish({ kind: 'clean', exitCode: 0, diagnostics: [], stderr });
        return;
      }
      if (code === 1) {
        const diagnostics = parseCheckOutput(stderr);
        if (diagnostics.length > 0) finish({ kind: 'diagnostics', exitCode: 1, diagnostics, stderr });
        else finish({ kind: 'invalid-output', exitCode: 1, diagnostics: [], stderr });
        return;
      }
      if (code === 2) {
        finish({ kind: 'usage-error', exitCode: 2, diagnostics: [], stderr });
        return;
      }
      finish({ kind: 'spawn-error', exitCode: typeof code === 'number' ? code : null, diagnostics: [], stderr });
    });
  });
}

/**
 * Run `jadeer check` once. Never rejects: every failure mode maps to a
 * CheckRunResult.kind. When rootPath is absent a temp root is created from
 * `files` and removed in finally.
 */
async function runCheck(params) {
  const p = params && typeof params === 'object' ? params : {};
  const log = typeof p.log === 'function' ? p.log : null;
  const cliPath = typeof p.cliPath === 'string' && p.cliPath.length > 0 ? p.cliPath : 'jadeer';
  const timeoutMs = clampTimeout(p.timeoutMs);
  const signal = p.signal;
  let rootPath = typeof p.rootPath === 'string' && p.rootPath.length > 0 ? p.rootPath : null;
  let tempRoot = null;
  try {
    if (!rootPath) {
      try {
        tempRoot = await writeTempRoot('jadeer-vscode-check-', p.files);
        rootPath = tempRoot;
      } catch (err) {
        return { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: 'jadeer: failed to prepare temp root: ' + String(err && err.message ? err.message : err) };
      }
    } else {
      try {
        await writeFilesInto(rootPath, p.files);
      } catch (err) {
        return { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: 'jadeer: failed to write document buffer: ' + String(err && err.message ? err.message : err) };
      }
    }

    if (signal && signal.aborted) return cancelledResult('');

    let result = await spawnAttempt(cliPath, rootPath, timeoutMs, signal);
    if (result && result.kind === '__retry-exe') {
      result = await spawnAttempt(cliPath + '.exe', rootPath, timeoutMs, signal);
      if (result && result.kind === '__retry-exe') {
        result = { kind: 'tool-missing', exitCode: null, diagnostics: [], stderr: 'jadeer: executable not found' };
      }
    }
    return result;
  } catch (err) {
    return { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: String(err && err.stack ? err.stack : err) };
  } finally {
    if (tempRoot) await cleanupTempRoot(tempRoot, log);
  }
}

module.exports = {
  runCheck,
  parseCheckOutput,
  writeTempRoot,
  cleanupTempRoot,
  DEFAULT_CHECK_TIMEOUT_MS
};
