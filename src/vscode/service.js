'use strict';

// Narrow facade consumed by the VS Code adapter (and directly testable).
// Every method is fail-soft: malformed input returns an empty result and
// internal errors are logged, never thrown.
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.11.

const { scan, MAX_SCAN_CHARS } = require('./scanner');
const { indexSymbols, MAX_SYMBOLS } = require('./symbols');
const { getCompletionContext, getCompletionCandidates, MAX_COMPLETION_ITEMS } = require('./completion');
const { getHoverInfo } = require('./hover');
const { getDefinition } = require('./definition');
const { getDocumentSymbols } = require('./documentSymbols');
const { getFoldingRanges, MAX_FOLDING_RANGES } = require('./folding');
const { formatDocument, formatRange } = require('./formatting');
const defaultTables = require('./tokenLists');
const cli = require('./checkCli');

function positiveInt(value, fallback) {
  if (typeof value === 'number' && Number.isFinite(value)) {
    const n = Math.floor(value);
    if (n >= 0) return n;
  }
  return fallback;
}

const CANCELLED = Object.freeze({ kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: 'jadeer: check cancelled' });

function createToolkitService(config) {
  const cfg = config && typeof config === 'object' ? config : {};
  const logFn = typeof cfg.log === 'function' ? cfg.log : null;
  const maxScanChars = positiveInt(cfg.maxScanChars, MAX_SCAN_CHARS);
  const maxSymbols = positiveInt(cfg.maxSymbols, MAX_SYMBOLS);
  const maxFoldingRanges = positiveInt(cfg.maxFoldingRanges, MAX_FOLDING_RANGES);
  const maxCompletionItems = positiveInt(cfg.maxCompletionItems, MAX_COMPLETION_ITEMS);
  const tables = cfg.tables && typeof cfg.tables === 'object' ? cfg.tables : defaultTables;

  function log(level, message) {
    try {
      if (logFn) logFn(level, typeof message === 'string' ? message : String(message));
    } catch (_) { /* logging must never break a request */ }
  }

  function describeError(err) {
    if (err && err.stack) return String(err.stack);
    return String(err);
  }

  /** Documents: uri(string) → { uri, text, version, scan, index }. */
  const docs = new Map();
  let disposed = false;

  function uriOf(params) {
    if (!params || typeof params !== 'object') return null;
    let uri = params.uri;
    if (typeof uri === 'string') return uri.length > 0 ? uri : null;
    if (uri && typeof uri.toString === 'function') {
      try { return String(uri.toString()); } catch (_) { return null; }
    }
    return null;
  }

  function getDoc(params) {
    const uri = uriOf(params);
    if (uri === null) return null;
    return docs.get(uri) || null;
  }

  function buildDoc(uri, text, version) {
    const scanRes = scan(text, { maxChars: maxScanChars });
    const index = indexSymbols(text, scanRes, { maxSymbols });
    return { uri, text, version, scan: scanRes, index };
  }

  // ------------------------------------------------------------------ documents

  function setDocument(params) {
    try {
      if (!params || typeof params !== 'object') return;
      const uri = uriOf(params);
      if (uri === null) return;
      const text = typeof params.text === 'string' ? params.text : '';
      const prev = docs.get(uri);
      let version = params.version;
      if (typeof version !== 'number' || !Number.isFinite(version)) {
        version = prev ? prev.version + 1 : 0;
      }
      try {
        docs.set(uri, buildDoc(uri, text, version));
      } catch (err) {
        log('error', 'Jadeer service: setDocument analysis failed for ' + uri + ': ' + describeError(err));
        // Keep the document with an empty analysis so version bookkeeping works.
        docs.set(uri, {
          uri,
          text,
          version,
          scan: scan('', { maxChars: 0 }),
          index: { truncated: true, symbols: [], byName: new Map() }
        });
      }
    } catch (err) {
      log('error', 'Jadeer service: setDocument failed: ' + describeError(err));
    }
  }

  function removeDocument(params) {
    try {
      const uri = uriOf(params);
      if (uri !== null) docs.delete(uri);
    } catch (err) {
      log('error', 'Jadeer service: removeDocument failed: ' + describeError(err));
    }
  }

  function analyze(params) {
    try {
      const doc = getDoc(params);
      if (!doc) return null;
      return {
        version: doc.version,
        symbolCount: doc.index.symbols.length,
        truncated: !!(doc.scan.truncated || doc.index.truncated)
      };
    } catch (err) {
      log('error', 'Jadeer service: analyze failed: ' + describeError(err));
      return null;
    }
  }

  function offsetOf(params) {
    if (!params || typeof params !== 'object') return null;
    const o = params.offset;
    if (typeof o !== 'number' || !Number.isFinite(o)) return null;
    return o;
  }

  function completions(params) {
    try {
      const doc = getDoc(params);
      const offset = offsetOf(params);
      if (!doc || offset === null) return [];
      const context = getCompletionContext(doc.text, doc.scan, offset);
      return getCompletionCandidates(context, doc.index, tables, { maxItems: maxCompletionItems });
    } catch (err) {
      log('error', 'Jadeer service: completions failed: ' + describeError(err));
      return [];
    }
  }

  function hover(params) {
    try {
      const doc = getDoc(params);
      const offset = offsetOf(params);
      if (!doc || offset === null) return null;
      return getHoverInfo(doc.text, doc.scan, offset, doc.index);
    } catch (err) {
      log('error', 'Jadeer service: hover failed: ' + describeError(err));
      return null;
    }
  }

  function definition(params) {
    try {
      const doc = getDoc(params);
      const offset = offsetOf(params);
      if (!doc || offset === null) return null;
      return getDefinition(doc.text, doc.scan, offset, doc.index);
    } catch (err) {
      log('error', 'Jadeer service: definition failed: ' + describeError(err));
      return null;
    }
  }

  function documentSymbols(params) {
    try {
      const doc = getDoc(params);
      if (!doc) return [];
      return getDocumentSymbols(doc.text, doc.scan, { maxSymbols });
    } catch (err) {
      log('error', 'Jadeer service: documentSymbols failed: ' + describeError(err));
      return [];
    }
  }

  function foldingRanges(params) {
    try {
      const doc = getDoc(params);
      if (!doc) return [];
      return getFoldingRanges(doc.text, doc.scan, { maxRanges: maxFoldingRanges });
    } catch (err) {
      log('error', 'Jadeer service: foldingRanges failed: ' + describeError(err));
      return [];
    }
  }

  function format(params) {
    try {
      const doc = getDoc(params);
      if (!doc) return [];
      const options = params && typeof params.options === 'object' ? params.options : undefined;
      const range = params ? params.range : undefined;
      if (range !== undefined && range !== null) return formatRange(doc.text, range, options);
      return formatDocument(doc.text, options);
    } catch (err) {
      log('error', 'Jadeer service: format failed: ' + describeError(err));
      return [];
    }
  }

  function formatSource(params) {
    try {
      if (!params || typeof params !== 'object' || typeof params.text !== 'string') return [];
      const options = typeof params.options === 'object' ? params.options : undefined;
      const range = params.range;
      if (range !== undefined && range !== null) return formatRange(params.text, range, options);
      return formatDocument(params.text, options);
    } catch (err) {
      log('error', 'Jadeer service: formatSource failed: ' + describeError(err));
      return [];
    }
  }

  // ---------------------------------------------------------------- diagnostics
  // Per-document: at most one in-flight check (a new request cancels the old
  // one). Process-wide: at most two concurrent checks; the rest are queued.

  const MAX_CONCURRENT_CHECKS = 2;
  const inFlight = new Map(); // key → job
  const queue = [];
  let activeCount = 0;

  function jobKey(p) {
    if (typeof p.uri === 'string' && p.uri.length > 0) return p.uri;
    if (typeof p.key === 'string' && p.key.length > 0) return p.key;
    if (typeof p.rootPath === 'string' && p.rootPath.length > 0) return 'root:' + p.rootPath;
    return '__default__';
  }

  function settleJob(job, result) {
    if (job.settled) return;
    job.settled = true;
    if (job.external && job.onExternalAbort && typeof job.external.removeEventListener === 'function') {
      try { job.external.removeEventListener('abort', job.onExternalAbort); } catch (_) { /* ignore */ }
    }
    try { job.resolve(result); } catch (_) { /* ignore */ }
  }

  function removedFromQueue(job) {
    const idx = queue.indexOf(job);
    if (idx !== -1) queue.splice(idx, 1);
  }

  function abortJob(job) {
    if (!job || job.settled) return;
    if (!job.started) {
      removedFromQueue(job);
      settleJob(job, CANCELLED);
      return;
    }
    try { job.controller.abort(); } catch (_) { /* ignore */ }
  }

  function pump() {
    while (activeCount < MAX_CONCURRENT_CHECKS && queue.length > 0) {
      const job = queue.shift();
      if (!job || job.settled) continue;
      if (job.controller.signal.aborted) { settleJob(job, CANCELLED); continue; }
      startJob(job);
    }
  }

  function startJob(job) {
    if (job.settled) return;
    if (job.controller.signal.aborted) { settleJob(job, CANCELLED); return; }
    job.started = true;
    activeCount += 1;
    inFlight.set(job.key, job);
    const callParams = Object.assign({}, job.params, { signal: job.controller.signal });
    let promise;
    try {
      promise = Promise.resolve(cli.runCheck(callParams));
    } catch (err) {
      promise = Promise.resolve({ kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: describeError(err) });
    }
    promise.then((result) => {
      activeCount -= 1;
      if (inFlight.get(job.key) === job) inFlight.delete(job.key);
      let finalResult = result;
      if (!finalResult || typeof finalResult !== 'object' || typeof finalResult.kind !== 'string') {
        finalResult = { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: describeError(result) };
      }
      settleJob(job, finalResult);
      pump();
    }, (err) => {
      activeCount -= 1;
      if (inFlight.get(job.key) === job) inFlight.delete(job.key);
      settleJob(job, { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: describeError(err) });
      pump();
    });
  }

  function runDiagnosticCheck(params) {
    return new Promise((resolve) => {
      let p = params && typeof params === 'object' ? params : {};
      const key = jobKey(p);
      const external = p.signal && typeof p.signal === 'object' ? p.signal : null;

      // New request for the same document cancels the previous one.
      const previous = inFlight.get(key);
      if (previous) {
        try { if (inFlight.get(key) === previous) inFlight.delete(key); } catch (_) { /* ignore */ }
        abortJob(previous);
      }
      for (let k = queue.length - 1; k >= 0; k--) {
        if (queue[k] && queue[k].key === key) {
          const stale = queue[k];
          queue.splice(k, 1);
          settleJob(stale, CANCELLED);
        }
      }

      const controller = new AbortController();
      const job = {
        key,
        params: p,
        controller,
        resolve,
        settled: false,
        started: false,
        external,
        onExternalAbort: null
      };

      if (external) {
        job.onExternalAbort = () => {
          try { controller.abort(); } catch (_) { /* ignore */ }
          if (!job.started) {
            removedFromQueue(job);
            settleJob(job, CANCELLED);
          }
        };
        try {
          if (external.aborted) {
            settleJob(job, CANCELLED);
            return;
          }
          if (typeof external.addEventListener === 'function') {
            external.addEventListener('abort', job.onExternalAbort, { once: true });
          }
        } catch (_) { /* ignore */ }
      }

      queue.push(job);
      pump();
    });
  }

  function cancelAllDiagnostics() {
    for (const job of Array.from(inFlight.values())) abortJob(job);
    for (const job of queue.splice(0, queue.length)) abortJob(job);
  }

  const diagnostics = {
    runCheck: runDiagnosticCheck,
    cancelAll: cancelAllDiagnostics
  };

  function dispose() {
    try {
      disposed = true;
      cancelAllDiagnostics();
      docs.clear();
    } catch (err) {
      log('error', 'Jadeer service: dispose failed: ' + describeError(err));
    }
  }

  return {
    setDocument,
    removeDocument,
    analyze,
    completions,
    hover,
    definition,
    documentSymbols,
    foldingRanges,
    format,
    formatSource,
    diagnostics,
    dispose,
    isDisposed() { return disposed; }
  };
}

module.exports = { createToolkitService };
