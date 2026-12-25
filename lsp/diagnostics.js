'use strict';

// Per-document diagnostics scheduler (§6):
//  - didOpen / didSave: immediate; didChange: debounced (per-document timer);
//  - at most one generation per document; stale results are never published;
//  - process-wide at most MAX_CONCURRENT_CHECKS native children, FIFO queue;
//  - direct mode when all overlays match disk, shadow workspace otherwise;
//  - attribution filter (only diagnostics of the triggering document);
//  - native schemaVersion 1 → LSP Diagnostic mapping (UTF-16 ranges);
//  - downgrade kinds publish an empty array (latest version only).
//
// This module never spawns anything itself: it calls runNativeCheck (injectable
// for tests) and uses read-only fs access for comparisons.

const fs = require('fs');
const path = require('path');
const url = require('url');

const positions = require('./positions');
const rootProbe = require('./rootProbe');
const shadow = require('./shadow');
const nativeCheck = require('./nativeCheck');
const {
  MAX_CONCURRENT_CHECKS,
  MAX_SHADOW_FILES,
  MAX_SHADOW_BYTES,
  normalizeInitializationOptions
} = require('./config');

const IS_WIN = process.platform === 'win32';
const SEVERITY_MAP = { error: 1, warning: 2, note: 3 };

function describeError(err) {
  if (err && err.stack) return String(err.stack);
  return String(err);
}

function isFileUri(uri) {
  return typeof uri === 'string' && /^file:/i.test(uri);
}

/** file: URI → fs path via url.fileURLToPath; returns null on failure / non-file URI. */
function uriToFsPath(uri) {
  if (!isFileUri(uri)) return null;
  try {
    return url.fileURLToPath(uri);
  } catch (_) {
    return null;
  }
}

function normalizeForCompare(p) {
  const abs = path.resolve(p);
  return IS_WIN ? abs.toLowerCase() : abs;
}

function uriBasename(uri) {
  let s = String(uri);
  const cut = s.search(/[?#]/);
  if (cut !== -1) s = s.slice(0, cut);
  s = s.replace(/^[a-zA-Z][a-zA-Z0-9+.-]*:/, '');
  const parts = s.split(/[\\/]/);
  for (let i = parts.length - 1; i >= 0; i--) {
    let p = parts[i];
    try { p = decodeURIComponent(p); } catch (_) { /* keep raw */ }
    if (p.length > 0) return p;
  }
  return null;
}

function summarizeStderr(tail) {
  if (typeof tail !== 'string' || tail.length === 0) return '';
  const lines = tail.split(/\r?\n/).map((s) => s.trim()).filter((s) => s.length > 0);
  return lines.slice(-3).map((s) => (s.length > 300 ? s.slice(0, 300) + '…' : s)).join(' / ');
}

/**
 * Map a validated native document to the LSP diagnostics of the triggering
 * document (§6.4, §6.7). Exported for unit tests.
 */
function mapDocumentDiagnostics(document, text, plan) {
  const targets = new Set();
  for (const p of plan.comparePaths || []) targets.add(normalizeForCompare(p));
  // A single document-like wrapper lets positions.js cache the line table for
  // the whole batch (all spans are converted against the same snapshot text).
  const textDoc = { text };
  const out = [];
  for (const d of document.diagnostics) {
    let belongs = false;
    if (d.file === undefined) {
      belongs = true;
    } else {
      let abs = path.isAbsolute(d.file) ? path.resolve(d.file) : path.resolve(plan.baseDir, d.file);
      if (typeof plan.mapBack === 'function') {
        const mapped = plan.mapBack(abs);
        if (mapped !== null && mapped !== undefined) abs = mapped;
      }
      belongs = targets.has(normalizeForCompare(abs));
    }
    if (!belongs) continue;
    const range = d.span ? positions.nativeSpanToRange(textDoc, d.span) : positions.fallbackRange(textDoc);
    out.push({
      range,
      severity: SEVERITY_MAP[d.severity],
      code: d.code,
      source: 'jadeer-cli',
      message: d.message,
      data: { phase: d.phase, module: d.module }
    });
  }
  return out;
}

class Diagnostics {
  constructor(options) {
    const o = options && typeof options === 'object' ? options : {};
    this.store = o.store;
    this.config = o.config || normalizeInitializationOptions({});
    this.publish = typeof o.publish === 'function' ? o.publish : function () {};
    this.log = typeof o.log === 'function' ? o.log : function () {};
    this.spawnImpl = typeof o.spawnImpl === 'function' ? o.spawnImpl : undefined;
    this.runCheck = typeof o.runNativeCheck === 'function' ? o.runNativeCheck : nativeCheck.runNativeCheck;
    this.enabled = this.config.enableDiagnostics === true;
    this.disposed = false;
    this.states = new Map(); // uri → { uri, generation, timer, job }
    this.queue = [];
    this.active = 0;
    // Number of active jobs per uri. A "job" stays active until its native
    // child has closed/settled (including kill + reap after supersession) AND
    // its temp workspace has been cleaned, so this map is the per-document
    // dying-child gate for _pump (PF-F).
    this.activeByUri = new Map();
    this.maxConcurrent = MAX_CONCURRENT_CHECKS;
    this.registry = new shadow.TempRegistry({ log: this.log });
    this.limits = {
      maxFiles: MAX_SHADOW_FILES,
      maxBytes: MAX_SHADOW_BYTES
    };
    this._idleWaiters = [];
  }

  // ------------------------------------------------------------- public API

  onOpen(doc) {
    this._schedule(doc, true);
  }

  onChange(doc) {
    this._schedule(doc, false);
  }

  onSave(doc) {
    this._schedule(doc, true);
  }

  onClose(uri) {
    if (typeof uri !== 'string' || uri.length === 0) return;
    if (this.disposed) return;
    const st = this.states.get(uri);
    if (st) {
      st.generation += 1;
      this._cancelState(st);
      this.states.delete(uri);
    }
    if (this.enabled) this._emit({ uri, diagnostics: [] }); // no version on close
  }

  /** Stop everything; emit no further diagnostics. */
  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    for (const st of this.states.values()) {
      if (st.timer) {
        clearTimeout(st.timer);
        st.timer = null;
      }
      st.generation += 1;
      const job = st.job;
      st.job = null;
      if (job) {
        job.cancelled = true;
        try { job.controller.abort(); } catch (_) { /* ignore */ }
      }
    }
    this.states.clear();
    this.queue.length = 0;
    this._checkIdle();
  }

  /** Resolves when no job is active or queued (after dispose: when aborted jobs finished). */
  whenIdle() {
    if (this.active === 0 && this.queue.length === 0) return Promise.resolve();
    return new Promise((resolve) => this._idleWaiters.push(resolve));
  }

  /** Best-effort synchronous removal of still-registered temp dirs (before process exit). */
  cleanupSync() {
    this.registry.cleanupAllSync(this.log);
  }

  stats() {
    return {
      active: this.active,
      activeDocs: this.activeByUri.size,
      queued: this.queue.length,
      states: this.states.size,
      tempDirs: this.registry.size(),
      disposed: this.disposed
    };
  }

  // ------------------------------------------------------------- scheduling

  _emit(params) {
    if (this.disposed) return;
    try {
      this.publish(params);
    } catch (err) {
      this.log('error', 'publish callback failed: ' + describeError(err));
    }
  }

  _emitEmpty(uri, version, withVersion) {
    if (this.disposed || !this.enabled) return;
    const params = { uri, diagnostics: [] };
    if (withVersion !== false) params.version = version;
    this._emit(params);
  }

  _schedule(doc, immediate) {
    if (!this.enabled || this.disposed) return;
    const uri = doc && doc.uri;
    if (typeof uri !== 'string' || uri.length === 0) return;
    const current = this.store.get(uri);
    if (!current) return;
    let st = this.states.get(uri);
    if (!st) {
      st = { uri, generation: 0, timer: null, job: null };
      this.states.set(uri, st);
    }
    st.generation += 1;
    const generation = st.generation;
    this._cancelState(st);

    const snapshot = { uri, version: current.version, text: current.text };
    if (current.text.length > this.config.maxDocumentChars) {
      this.log('warn', 'document length ' + current.text.length + ' exceeds maxDocumentChars (' + this.config.maxDocumentChars + '); diagnostics skipped: ' + uri);
      this._emitEmpty(uri, current.version, true);
      return;
    }

    const fire = () => {
      st.timer = null;
      if (this.disposed || st.generation !== generation) return;
      this._startJob(st, snapshot, generation);
    };
    if (immediate) {
      fire();
    } else {
      const ms = this.config.diagnosticDebounceMs;
      st.timer = setTimeout(fire, ms > 0 ? ms : 0);
    }
  }

  _cancelState(st) {
    if (st.timer) {
      clearTimeout(st.timer);
      st.timer = null;
    }
    const job = st.job;
    if (job) {
      st.job = null;
      job.cancelled = true;
      const idx = this.queue.indexOf(job);
      if (idx !== -1) this.queue.splice(idx, 1);
      try { job.controller.abort(); } catch (_) { /* ignore */ }
    }
  }

  _startJob(st, snapshot, generation) {
    const job = {
      uri: snapshot.uri,
      version: snapshot.version,
      text: snapshot.text,
      generation,
      controller: new AbortController(),
      cancelled: false,
      state: st
    };
    st.job = job;
    this.queue.push(job);
    this._pump();
  }

  _pump() {
    if (this.disposed) return;
    while (this.active < this.maxConcurrent && this.queue.length > 0) {
      // Choose the first queued job whose document has no active job. A job
      // for a document whose previous child is still dying (SIGTERM sent,
      // close/settle pending) must wait, but it must not block jobs for other
      // documents behind it (global FIFO among eligible jobs, max 2 overall).
      let pick = -1;
      for (let i = 0; i < this.queue.length; i++) {
        const cand = this.queue[i];
        if (!cand || cand.cancelled) {
          pick = i; // drop cancelled entries immediately
          break;
        }
        if (this.activeByUri.has(cand.uri)) continue;
        pick = i;
        break;
      }
      if (pick === -1) break; // everything queued is waiting on a dying child
      const job = this.queue.splice(pick, 1)[0];
      if (!job || job.cancelled) continue;
      this.active += 1;
      this.activeByUri.set(job.uri, (this.activeByUri.get(job.uri) || 0) + 1);
      let p;
      try {
        p = this._runJob(job);
      } catch (err) {
        this.log('error', 'diagnostics job crashed: ' + describeError(err));
        p = Promise.resolve();
      }
      Promise.resolve(p).then(
        () => this._jobFinished(job),
        (err) => {
          this.log('error', 'diagnostics job rejected: ' + describeError(err));
          this._jobFinished(job);
        }
      );
    }
  }

  _jobFinished(job) {
    this.active -= 1;
    if (this.active < 0) this.active = 0;
    if (job) {
      const left = (this.activeByUri.get(job.uri) || 0) - 1;
      if (left > 0) this.activeByUri.set(job.uri, left);
      else this.activeByUri.delete(job.uri);
    }
    if (!this.disposed) this._pump();
    this._checkIdle();
  }

  _checkIdle() {
    if (this.active === 0 && this.queue.length === 0 && this._idleWaiters.length > 0) {
      const waiters = this._idleWaiters.splice(0, this._idleWaiters.length);
      for (const resolve of waiters) {
        try { resolve(); } catch (_) { /* ignore */ }
      }
    }
  }

  _isCurrent(job) {
    if (this.disposed) return false;
    const st = this.states.get(job.uri);
    if (!st || st.generation !== job.generation || st.job !== job) return false;
    const doc = this.store.get(job.uri);
    return !!(doc && doc.version === job.version);
  }

  // ------------------------------------------------------------------- jobs

  async _runJob(job) {
    let workspace = null;
    try {
      if (job.cancelled || this.disposed || !this._isCurrent(job)) return;
      let plan;
      try {
        plan = await this._buildPlan(job);
      } catch (err) {
        const cancelled = (err && err.code === 'cancelled') || job.cancelled || job.controller.signal.aborted || this.disposed;
        if (cancelled) return;
        this.log('warn', 'diagnostics preparation failed (' + ((err && err.code) || 'error') + '): ' + describeError(err));
        if (this._isCurrent(job)) this._emitEmpty(job.uri, job.version, true);
        return;
      }
      if (!plan) return;
      workspace = plan.workspace || null;
      if (this.disposed || job.cancelled || job.controller.signal.aborted || !this._isCurrent(job)) return;

      let result;
      try {
        result = await this.runCheck({
          cliPath: this.config.cliPath,
          entry: plan.entry,
          semaRoot: plan.semaRoot,
          cwd: plan.cwd,
          timeoutMs: this.config.checkTimeoutMs,
          signal: job.controller.signal,
          spawnImpl: this.spawnImpl
        });
      } catch (err) {
        result = { kind: 'spawn-error', error: { message: describeError(err) } };
      }
      if (!result || typeof result !== 'object') result = { kind: 'spawn-error' };
      if (result.kind === 'cancelled' || job.cancelled || job.controller.signal.aborted || this.disposed) return;
      if (!this._isCurrent(job)) return;

      if (result.kind === 'ok') {
        let diagnostics;
        try {
          diagnostics = mapDocumentDiagnostics(result.document, job.text, plan);
        } catch (err) {
          this.log('error', 'diagnostic mapping failed: ' + describeError(err));
          this._emitEmpty(job.uri, job.version, true);
          return;
        }
        this._emit({ uri: job.uri, version: job.version, diagnostics });
        this.log('info', 'diagnostics published: ' + job.uri + ' v' + job.version + ' (' + diagnostics.length + ' of ' + result.document.diagnostics.length + ' kept, exit ' + result.exitCode + ', ' + result.durationMs + ' ms)');
      } else {
        const tail = summarizeStderr(result.stderrTail);
        this.log('warn', 'diagnostics cleared for ' + job.uri + ' v' + job.version + ': ' + result.kind +
          (result.exitCode !== null && result.exitCode !== undefined ? ' (exit ' + result.exitCode + ')' : '') +
          (result.reason ? ' - ' + result.reason : '') +
          (tail ? ' | stderr: ' + tail : ''));
        this._emitEmpty(job.uri, job.version, true);
      }
    } catch (err) {
      this.log('error', 'diagnostics job failed: ' + describeError(err));
      if (this._isCurrent(job) && !job.cancelled) this._emitEmpty(job.uri, job.version, true);
    } finally {
      if (workspace) {
        try {
          await workspace.cleanup();
        } catch (err) {
          this.log('warn', 'shadow cleanup error: ' + describeError(err));
        }
      }
      if (job.state && job.state.job === job) job.state.job = null;
    }
  }

  async _buildPlan(job) {
    const uri = job.uri;
    const text = job.text;
    const signal = job.controller.signal;
    shadow.throwIfAborted(signal);

    const fileUri = isFileUri(uri);
    let fsPath = null;
    if (fileUri) {
      try {
        fsPath = url.fileURLToPath(uri);
      } catch (err) {
        this.log('warn', 'cannot convert file URI to a path; diagnostics skipped: ' + uri);
        return null;
      }
    }
    let onDisk = false;
    if (fsPath !== null) {
      try { onDisk = fs.statSync(fsPath).isFile(); } catch (_) { onDisk = false; }
    }

    if (onDisk) {
      let root = null;
      try {
        root = rootProbe.findProjectRoot(fsPath, text);
      } catch (err) {
        this.log('warn', 'project root probe failed: ' + describeError(err));
        root = null;
      }
      const relEntry = root === null ? null : shadow.relativeInside(root, fsPath);

      if (root !== null && relEntry !== null) {
        // Overlay set: every open jadeer document lexically under R.
        const overlays = [];
        let triggerIncluded = false;
        for (const doc of this.store.values()) {
          const dp = uriToFsPath(doc.uri);
          if (dp === null) continue;
          const rel = shadow.relativeInside(root, dp);
          if (rel === null || rel === '') continue;
          overlays.push({ relativePath: rel, text: doc.text });
          if (rel === relEntry) triggerIncluded = true;
        }
        if (!triggerIncluded) overlays.push({ relativePath: relEntry, text });

        let dirty = false;
        for (const ov of overlays) {
          let same = false;
          try {
            const disk = await fs.promises.readFile(path.join(root, ov.relativePath), 'utf8');
            same = disk === ov.text;
          } catch (_) {
            same = false;
          }
          if (!same) dirty = true;
        }
        shadow.throwIfAborted(signal);

        if (!dirty) {
          return {
            mode: 'direct-project',
            entry: fsPath,
            semaRoot: root,
            cwd: root,
            baseDir: root,
            mapBack: null,
            comparePaths: [fsPath],
            workspace: null,
            tempDir: null
          };
        }

        const ws = await shadow.materialize({
          root,
          entryRelPath: relEntry,
          overlayDocs: overlays,
          limits: this.limits,
          log: this.log,
          registry: this.registry,
          signal
        });
        return {
          mode: 'shadow',
          entry: ws.entry,
          semaRoot: ws.dir,
          cwd: ws.dir,
          baseDir: ws.dir,
          realRoot: root,
          tempDir: ws.dir,
          workspace: ws,
          comparePaths: [fsPath],
          mapBack: (abs) => shadow.mapBack(abs, ws.dir, root)
        };
      }

      // Single-file mode for a file that exists on disk.
      let same = false;
      try {
        const disk = await fs.promises.readFile(fsPath, 'utf8');
        same = disk === text;
      } catch (_) {
        same = false;
      }
      shadow.throwIfAborted(signal);
      if (same) {
        return {
          mode: 'direct-single',
          entry: fsPath,
          semaRoot: null,
          cwd: path.dirname(fsPath),
          baseDir: path.dirname(fsPath),
          mapBack: null,
          comparePaths: [fsPath],
          workspace: null,
          tempDir: null
        };
      }
      const bn = path.basename(fsPath);
      const name = bn.toLowerCase().endsWith('.jde') ? bn : 'main.jde';
      const ws = await shadow.createIsolatedWorkspace({ name, text, log: this.log, registry: this.registry, signal });
      return {
        mode: 'isolated',
        entry: ws.entry,
        semaRoot: null,
        cwd: ws.dir,
        baseDir: ws.dir,
        mapBack: null,
        comparePaths: [ws.entry, fsPath],
        workspace: ws,
        tempDir: ws.dir
      };
    }

    // File URI that does not exist on disk, or a non-file URI (untitled: …).
    let name = 'main.jde';
    if (fsPath !== null) {
      const bn = path.basename(fsPath);
      if (bn.toLowerCase().endsWith('.jde')) name = bn;
    } else {
      const bn = uriBasename(uri);
      if (bn && bn.toLowerCase().endsWith('.jde')) name = bn;
    }
    const ws = await shadow.createIsolatedWorkspace({ name, text, log: this.log, registry: this.registry, signal });
    const comparePaths = [ws.entry];
    if (fsPath !== null) comparePaths.push(fsPath);
    return {
      mode: 'isolated',
      entry: ws.entry,
      semaRoot: null,
      cwd: ws.dir,
      baseDir: ws.dir,
      mapBack: null,
      comparePaths,
      workspace: ws,
      tempDir: ws.dir
    };
  }
}

module.exports = {
  Diagnostics,
  mapDocumentDiagnostics,
  summarizeStderr,
  uriToFsPath,
  uriBasename,
  isFileUri,
  normalizeForCompare,
  SEVERITY_MAP
};
