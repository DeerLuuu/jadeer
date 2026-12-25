'use strict';

// Jadeer VS Code toolkit — adapter layer with an embedded minimal LSP client.
//
// Everything VS Code specific lives HERE. The pure JS analysis core lives in
// src/vscode/ and is reached only through createToolkitService()'s narrow
// facade (never by requiring scanner/symbols/... directly from this file).
//
// Two mutually exclusive modes (docs/JADEER_LSP_CONTRACT.md §8):
//   jadeer.lsp.enabled=true  (default) — the built-in stdio server (lsp/server.js)
//       provides diagnostics + completion/hover/definition/documentSymbol/
//       foldingRange. The legacy CLI diagnostics path (activeService.diagnostics
//       .runCheck / checkCli) is NEVER entered. If the server cannot start or
//       keeps crashing, the five local language providers are used as a
//       fallback while diagnostics stay empty (legacy diagnostics stay off).
//   jadeer.lsp.enabled=false — the legacy toolkit below behaves exactly as
//       before (including its old CLI diagnostics bridge and known limits).
//
// Formatting is always served locally. All LSP/server failures are fail-soft:
// activation never throws because the server or Node.js is missing.

const path = require('path');
const fs = require('fs');

const JADEER_LANGUAGE = 'jadeer';
const OUTPUT_CHANNEL_NAME = 'Jadeer Toolkit';
const MAX_RING_LINES = 500;
const ERROR_MESSAGE_INTERVAL_MS = 60000;
const LSP_CLIENT_VERSION = '0.11.0';
const LSP_MAX_AUTO_RESTARTS = 3;

const DEFAULT_CONFIG = {
  cliPath: 'jadeer',
  enableDiagnostics: true,
  debounceMs: 300,
  checkTimeoutMs: 10000,
  enableFormatting: true,
  maxAnalysisChars: 400000
};

// Frozen `jadeer.lsp.*` defaults (contract §8.1). `cliPath` is not a
// jadeer.lsp setting: it reuses jadeer.toolkit.cliPath.
const DEFAULT_LSP_CONFIG = Object.freeze({
  enabled: true,
  nodePath: '',
  serverPath: '',
  enableDiagnostics: true,
  diagnosticDebounceMs: 300,
  checkTimeoutMs: 10000,
  maxDocumentChars: 400000,
  cliPath: 'jadeer'
});
const LSP_CONFIG_KEYS = ['enabled', 'nodePath', 'serverPath', 'enableDiagnostics', 'diagnosticDebounceMs', 'checkTimeoutMs', 'maxDocumentChars'];

/** LSP CompletionItemKind (standard 1..25) → VS Code enum member name. */
const LSP_COMPLETION_KIND_NAMES = {
  1: 'Text', 2: 'Method', 3: 'Function', 4: 'Constructor', 5: 'Field', 6: 'Variable',
  7: 'Class', 8: 'Interface', 9: 'Module', 10: 'Property', 11: 'Unit', 12: 'Value',
  13: 'Enum', 14: 'Keyword', 15: 'Snippet', 16: 'Color', 17: 'File', 18: 'Reference',
  19: 'Folder', 20: 'EnumMember', 21: 'Constant', 22: 'Struct', 23: 'Event', 24: 'Operator',
  25: 'TypeParameter'
};

/** LSP SymbolKind (standard 1..26) → VS Code enum member name. */
const LSP_SYMBOL_KIND_NAMES = {
  1: 'File', 2: 'Module', 3: 'Namespace', 4: 'Package', 5: 'Class', 6: 'Method', 7: 'Property',
  8: 'Field', 9: 'Constructor', 10: 'Enum', 11: 'Interface', 12: 'Function', 13: 'Variable',
  14: 'Constant', 15: 'String', 16: 'Number', 17: 'Boolean', 18: 'Array', 19: 'Object', 20: 'Key',
  21: 'Null', 22: 'EnumMember', 23: 'Struct', 24: 'Event', 25: 'Operator', 26: 'TypeParameter'
};

/**
 * Normalize `jadeer.lsp.*` settings into the frozen, clamped shape.
 * `fallbackCliPath` is the raw jadeer.toolkit.cliPath (reused, §8.1).
 */
function normalizeLspConfig(raw, fallbackCliPath) {
  const r = raw && typeof raw === 'object' ? raw : {};
  const cliFromRaw = typeof r.cliPath === 'string' && r.cliPath.trim() !== '' ? r.cliPath : '';
  const cliFromToolkit = typeof fallbackCliPath === 'string' && fallbackCliPath.trim() !== '' ? fallbackCliPath : '';
  return {
    enabled: typeof r.enabled === 'boolean' ? r.enabled : DEFAULT_LSP_CONFIG.enabled,
    nodePath: typeof r.nodePath === 'string' ? r.nodePath : DEFAULT_LSP_CONFIG.nodePath,
    serverPath: typeof r.serverPath === 'string' ? r.serverPath : DEFAULT_LSP_CONFIG.serverPath,
    enableDiagnostics: typeof r.enableDiagnostics === 'boolean' ? r.enableDiagnostics : DEFAULT_LSP_CONFIG.enableDiagnostics,
    diagnosticDebounceMs: clampNumber(r.diagnosticDebounceMs, 0, 5000, DEFAULT_LSP_CONFIG.diagnosticDebounceMs),
    checkTimeoutMs: clampNumber(r.checkTimeoutMs, 1000, 120000, DEFAULT_LSP_CONFIG.checkTimeoutMs),
    maxDocumentChars: clampNumber(r.maxDocumentChars, 1, 10000000, DEFAULT_LSP_CONFIG.maxDocumentChars),
    cliPath: cliFromRaw || cliFromToolkit || DEFAULT_LSP_CONFIG.cliPath
  };
}

function lspConfigsEqual(a, b) {
  const x = a || {};
  const y = b || {};
  return x.enabled === y.enabled &&
    x.nodePath === y.nodePath &&
    x.serverPath === y.serverPath &&
    x.enableDiagnostics === y.enableDiagnostics &&
    x.diagnosticDebounceMs === y.diagnosticDebounceMs &&
    x.checkTimeoutMs === y.checkTimeoutMs &&
    x.maxDocumentChars === y.maxDocumentChars &&
    x.cliPath === y.cliPath;
}

/** Read `jadeer.lsp.*` (plus the reused jadeer.toolkit.cliPath) from VS Code. */
function readLspSettings(vscode) {
  let toolkit;
  try {
    toolkit = readSettings(vscode);
  } catch (_) {
    toolkit = normalizeRawConfig({});
  }
  const raw = {};
  try {
    const config = vscode.workspace.getConfiguration('jadeer.lsp');
    for (const key of LSP_CONFIG_KEYS) {
      try {
        raw[key] = config.get(key, DEFAULT_LSP_CONFIG[key]);
      } catch (_) {
        raw[key] = DEFAULT_LSP_CONFIG[key];
      }
    }
  } catch (_) {
    return normalizeLspConfig({}, toolkit.cliPath);
  }
  raw.cliPath = toolkit.cliPath;
  return normalizeLspConfig(raw, toolkit.cliPath);
}

const CONTAINER_KIND_TO_SYMBOL = {
  function: 'Function',
  class: 'Class',
  trait: 'Interface',
  interface: 'Interface',
  enum: 'Enum',
  enumMember: 'EnumMember',
  method: 'Method',
  field: 'Property',
  property: 'Property',
  const: 'Constant',
  variable: 'Variable',
  signal: 'Event'
};

const COMPLETION_KIND_TO_ENUM = {
  keyword: 'Keyword',
  type: 'TypeParameter',
  class: 'Class',
  trait: 'Interface',
  interface: 'Interface',
  enum: 'Enum',
  function: 'Function',
  method: 'Method',
  field: 'Property',
  property: 'Property',
  variable: 'Variable',
  const: 'Constant',
  annotation: 'Property'
};

function clampNumber(value, min, max, fallback) {
  if (typeof value !== 'number' || !Number.isFinite(value)) return fallback;
  return Math.min(max, Math.max(min, Math.floor(value)));
}

/** Normalize raw `jadeer.toolkit.*` settings into the frozen, clamped shape. */
function normalizeRawConfig(raw) {
  const r = raw && typeof raw === 'object' ? raw : {};
  const cliPath = typeof r.cliPath === 'string' && r.cliPath.trim() !== '' ? r.cliPath : DEFAULT_CONFIG.cliPath;
  return {
    cliPath,
    enableDiagnostics: typeof r.enableDiagnostics === 'boolean' ? r.enableDiagnostics : DEFAULT_CONFIG.enableDiagnostics,
    debounceMs: clampNumber(r.debounceMs, 0, 5000, DEFAULT_CONFIG.debounceMs),
    checkTimeoutMs: clampNumber(r.checkTimeoutMs, 1000, 120000, DEFAULT_CONFIG.checkTimeoutMs),
    enableFormatting: typeof r.enableFormatting === 'boolean' ? r.enableFormatting : DEFAULT_CONFIG.enableFormatting,
    maxAnalysisChars: clampNumber(r.maxAnalysisChars, 0, Number.MAX_SAFE_INTEGER, DEFAULT_CONFIG.maxAnalysisChars)
  };
}

/** Read settings from the VS Code workspace configuration (activate only). */
function readSettings(vscode) {
  const raw = {};
  try {
    const config = vscode.workspace.getConfiguration('jadeer.toolkit');
    for (const key of Object.keys(DEFAULT_CONFIG)) {
      try {
        raw[key] = config.get(key, DEFAULT_CONFIG[key]);
      } catch (_) {
        raw[key] = DEFAULT_CONFIG[key];
      }
    }
  } catch (_) {
    return normalizeRawConfig({});
  }
  return normalizeRawConfig(raw);
}

/** Normalize a relative path for attribution comparisons. */
function normalizeRelative(p) {
  let s = String(p).replace(/\\/g, '/').replace(/^\.\//, '');
  if (process.platform === 'win32') s = s.toLowerCase();
  return s;
}

function normalizeAbsolute(p) {
  let s = path.resolve(p);
  if (process.platform === 'win32') s = s.toLowerCase();
  return s;
}

/**
 * Pure factory: registers providers, diagnostics, listeners, status bar and
 * commands against the passed-in vscode / service. Does not read global
 * configuration by itself (env.getConfig is injected by activate).
 */
function createProviders(vscode, service, env) {
  const envObj = env && typeof env === 'object' ? env : {};
  const subscriptions = [];
  let activeService = service;

  function log(level, message) {
    try {
      if (typeof envObj.log === 'function') envObj.log(level, typeof message === 'string' ? message : String(message));
    } catch (_) { /* logging must never break a provider */ }
  }
  function logError(context, err) {
    const text = err && err.stack ? err.stack : String(err);
    log('error', '[Jadeer] ' + context + ': ' + text);
  }
  function readConfig() {
    let raw = null;
    try {
      if (typeof envObj.getConfig === 'function') raw = envObj.getConfig();
      else if (envObj.config && typeof envObj.config === 'object') raw = envObj.config;
    } catch (err) {
      logError('getConfig', err);
    }
    return normalizeRawConfig(raw);
  }
  const initialConfig = readConfig();

  /**
   * Read and normalize the LSP settings. `getLspConfig` (provided by activate)
   * returns raw jadeer.lsp.* values plus the reused toolkit cliPath; plain
   * createProviders() callers may instead put `lsp: { ... }` on getConfig().
   * Any read failure falls back to the frozen defaults (contract §8.1).
   */
  function readLspConfig() {
    let raw = null;
    try {
      if (typeof envObj.getLspConfig === 'function') raw = envObj.getLspConfig();
    } catch (err) {
      logError('getLspConfig', err);
    }
    let base = {};
    try {
      if (typeof envObj.getConfig === 'function') base = envObj.getConfig() || {};
      else if (envObj.config && typeof envObj.config === 'object') base = envObj.config;
    } catch (err) {
      logError('getConfig', err);
      base = {};
    }
    if (raw && typeof raw === 'object') return normalizeLspConfig(raw, base && base.cliPath);
    const nested = base && typeof base.lsp === 'object' && base.lsp ? base.lsp : {};
    return normalizeLspConfig(nested, base && base.cliPath);
  }

  // LSP state (declared before the status bar / providers so their handlers
  // can read it; the lifecycle functions live in the LSP section below).
  let lspSettings = readLspConfig();
  let lspState = lspSettings.enabled ? 'starting' : 'disabled'; // starting|ready|restarting|failed|disabled
  let lspClient = null;
  let lspGeneration = 0;
  let lspHadReady = false;
  let lspAutoCycle = false;
  let lspAutoRestartTimes = [];
  let lspRestartTimer = null;
  let lspStableTimer = null;
  let lspDisposed = false;
  let lspDegradedNotified = false;
  let lspDiagCounts = new Map();
  let lspStopChain = Promise.resolve(); // serializes stop→start so <=1 server runs

  function docKey(doc) {
    try { return String(doc.uri.toString()); } catch (_) { return String(doc && doc.uri); }
  }
  function isJadeerDoc(doc) {
    return !!(doc && doc.languageId === JADEER_LANGUAGE);
  }
  function docText(doc) {
    try { return doc && typeof doc.getText === 'function' ? String(doc.getText()) : ''; } catch (_) { return ''; }
  }
  function docOffsetAt(doc, position) {
    try { return doc.offsetAt(position); } catch (_) { return 0; }
  }
  function emptyIfInvalid(result, fallback) {
    return result === undefined || result === null ? fallback : result;
  }
  function safe(fn, fallback) {
    try { return fn(); } catch (err) { logError('provider', err); return fallback; }
  }

  // ------------------------------------------------------------ document sync

  const openDocs = new Map(); // uri → document
  const syncedVersions = new Map(); // uri → version last sent to the service

  function syncDoc(doc, force) {
    if (!isJadeerDoc(doc) || !doc.uri) return;
    const uri = docKey(doc);
    const version = typeof doc.version === 'number' ? doc.version : 0;
    if (!force && syncedVersions.get(uri) === version) return;
    try {
      activeService.setDocument({ uri, text: docText(doc), version });
      syncedVersions.set(uri, version);
    } catch (err) {
      logError('setDocument', err);
    }
  }

  // ------------------------------------------------------------ status/state

  const docStates = new Map(); // uri → { running, controller, runId, lastKind, lastCount, timer }
  const latestRunId = new Map(); // uri → runId
  let runSeq = 0;
  let disposed = false;
  let diagnosticCollection = null;
  let toolMissingNotified = false;
  let lastErrorMessageAt = 0;

  function getState(uri) {
    let st = docStates.get(uri);
    if (!st) {
      st = { running: false, controller: null, runId: 0, lastKind: null, lastCount: 0, timer: null };
      docStates.set(uri, st);
    }
    return st;
  }

  /**
   * Create the single 'jadeer' DiagnosticCollection on first use (contract
   * §8.3: one collection shared by both modes, never duplicated).
   */
  function createDiagnosticCollectionOnce() {
    if (diagnosticCollection) return diagnosticCollection;
    try {
      if (vscode.languages && typeof vscode.languages.createDiagnosticCollection === 'function') {
        diagnosticCollection = vscode.languages.createDiagnosticCollection('jadeer');
        if (diagnosticCollection) subscriptions.push(diagnosticCollection);
      }
    } catch (err) {
      logError('createDiagnosticCollection', err);
      diagnosticCollection = null;
    }
    return diagnosticCollection;
  }

  function ensureCollection(config) {
    if (!config.enableDiagnostics) return null;
    return createDiagnosticCollectionOnce();
  }

  // In LSP mode the collection exists even when LSP diagnostics are turned
  // off, so the status bar/clear paths always have a place to write to.
  function ensureLspCollection() {
    return createDiagnosticCollectionOnce();
  }

  function clearUriDiagnostics(uri, doc) {
    if (!diagnosticCollection) return;
    try {
      const target = doc && doc.uri ? doc.uri : uri;
      diagnosticCollection.delete(target);
    } catch (err) {
      logError('clearDiagnostics', err);
    }
  }

  // --------------------------------------------------------------- status bar

  let statusBarItem = null;
  try {
    if (vscode.window && typeof vscode.window.createStatusBarItem === 'function') {
      const alignment = vscode.StatusBarAlignment ? vscode.StatusBarAlignment.Right : 2;
      statusBarItem = vscode.window.createStatusBarItem(alignment, 100);
      if (statusBarItem) {
        try { statusBarItem.name = 'Jadeer Toolkit'; } catch (_) {}
        statusBarItem.command = 'jadeer.toolkit.showOutput';
        subscriptions.push(statusBarItem);
      }
    }
  } catch (err) {
    logError('createStatusBarItem', err);
    statusBarItem = null;
  }

  function activeDocument() {
    try {
      const editor = vscode.window ? vscode.window.activeTextEditor : null;
      return editor && editor.document ? editor.document : null;
    } catch (_) { return null; }
  }

  function refreshStatusBar() {
    try {
      if (!statusBarItem) return;
      const doc = activeDocument();
      if (!doc || !isJadeerDoc(doc)) {
        if (typeof statusBarItem.hide === 'function') statusBarItem.hide();
        return;
      }
      const config = readConfig();
      let text;
      if (lspSettings && lspSettings.enabled) {
        // LSP mode: never show legacy `jadeer check` state as if it were the
        // current result (contract §8.7). In particular `failed` must not
        // display "Jadeer: ok".
        if (lspState === 'failed') {
          text = 'Jadeer: LSP 不可用';
        } else if (lspState === 'starting' || lspState === 'restarting') {
          text = 'Jadeer: LSP 启动中…';
        } else if (lspState === 'ready') {
          if (docText(doc).length > lspSettings.maxDocumentChars) {
            text = 'Jadeer: 文件过大，已跳过分析';
          } else {
            const n = lspDiagCounts.get(docKey(doc)) || 0;
            text = n > 0 ? 'Jadeer: ' + n + ' 问题' : 'Jadeer: LSP 就绪';
          }
        } else {
          text = 'Jadeer: LSP';
        }
      } else if (docText(doc).length > config.maxAnalysisChars) {
        text = 'Jadeer: 文件过大，已跳过分析';
      } else {
        const st = docStates.get(docKey(doc));
        if (st && st.running) text = 'Jadeer: check…';
        else if (st && (st.lastKind === 'tool-missing' || st.lastKind === 'usage-error' || st.lastKind === 'spawn-error' || st.lastKind === 'invalid-output')) text = 'Jadeer: CLI 不可用';
        else if (st && st.lastKind === 'timeout') text = 'Jadeer: check 超时';
        else if (st && st.lastKind === 'diagnostics' && st.lastCount > 0) text = 'Jadeer: ' + st.lastCount + ' 问题';
        else text = 'Jadeer: ok';
      }
      statusBarItem.text = text;
      if (typeof statusBarItem.show === 'function') statusBarItem.show();
    } catch (err) {
      logError('refreshStatusBar', err);
    }
  }

  // ------------------------------------------------------------- diagnostics

  // Diagnostics must run against the project source root, not the directory of
  // the current file: files under `src/lexer`, `src/ast`, ... import sibling
  // packages via `..`. Walk up to the nearest ancestor containing `main.jde`
  // (our project source root); fall back to the file's directory otherwise.
  function findCheckRoot(fsPath) {
    try {
      let dir = path.dirname(fsPath);
      for (let depth = 0; depth < 12; depth++) {
        try {
          if (fs.existsSync(path.join(dir, 'main.jde'))) {
            return {
              rootPath: dir,
              relativePath: path.relative(dir, fsPath).split(path.sep).join('/')
            };
          }
        } catch (_) { /* keep walking */ }
        const parent = path.dirname(dir);
        if (parent === dir) break;
        dir = parent;
      }
    } catch (_) { /* fall through */ }
    return { rootPath: path.dirname(fsPath), relativePath: path.basename(fsPath) };
  }

  function checkTargetFor(doc) {
    let fsPath = '';
    let scheme = '';
    try {
      scheme = doc.uri && doc.uri.scheme ? String(doc.uri.scheme) : '';
      fsPath = doc.uri && typeof doc.uri.fsPath === 'string' ? doc.uri.fsPath : '';
    } catch (_) { fsPath = ''; }
    const isUnsaved = doc.isUntitled === true || scheme === 'untitled' || !fsPath;
    if (!isUnsaved) {
      const root = findCheckRoot(fsPath);
      return {
        tempMode: false,
        rootPath: root.rootPath,
        relativePath: root.relativePath,
        fsPath
      };
    }
    let name = '';
    try { name = typeof doc.fileName === 'string' ? path.basename(doc.fileName) : ''; } catch (_) { name = ''; }
    let relativePath = name;
    if (!relativePath || relativePath.toLowerCase().endsWith('.jde') === false) relativePath = 'main.jde';
    return { tempMode: true, rootPath: undefined, relativePath, fsPath: '' };
  }

  function normalizeRelativePath(p) {
    return normalizeRelative(p);
  }

  function diagnosticBelongsToDocument(raw, target, doc) {
    if (!raw || raw.path === null || raw.path === undefined) return true; // position-less → current document
    const diagPath = String(raw.path);
    if (target.tempMode) {
      return normalizeRelativePath(diagPath) === normalizeRelativePath(target.relativePath);
    }
    try {
      const diagAbs = normalizeAbsolute(path.resolve(target.rootPath, diagPath));
      const docAbs = normalizeAbsolute(target.fsPath);
      return diagAbs === docAbs;
    } catch (_) {
      return false;
    }
  }

  function toVscodeDiagnostic(raw) {
    const severityTable = { TraitMemberShadowedByBase: 'Warning' };
    const code = raw && raw.code !== undefined && raw.code !== null ? String(raw.code) : '';
    const severityName = severityTable[code] || 'Error';
    const sev = vscode.DiagnosticSeverity ? vscode.DiagnosticSeverity[severityName] : (severityName === 'Warning' ? 1 : 0);
    let range;
    if (raw.line === null || raw.line === undefined || raw.character === null || raw.character === undefined) {
      // Frozen: position-less diagnostics are placed at 0:0–0:1.
      range = new vscode.Range(0, 0, 0, 1);
    } else {
      const line = typeof raw.line === 'number' && raw.line >= 0 ? raw.line : 0;
      const character = typeof raw.character === 'number' && raw.character >= 0 ? raw.character : 0;
      range = new vscode.Range(line, character, line, character + 1);
    }
    const message = raw.message === undefined || raw.message === null ? '' : String(raw.message);
    const diagnostic = new vscode.Diagnostic(range, message, sev);
    diagnostic.source = 'jadeer-cli';
    diagnostic.code = code;
    return diagnostic;
  }

  function stderrTail(text, lines) {
    if (!text) return '';
    const all = String(text).split(/\r?\n/);
    return all.slice(Math.max(0, all.length - lines)).join('\n');
  }

  function showToolMissingOnce() {
    if (toolMissingNotified) return;
    toolMissingNotified = true;
    let promise;
    try {
      if (typeof envObj.showInformationMessage === 'function') {
        promise = envObj.showInformationMessage(
          'Jadeer: 找不到参考编译器（jadeer check）。请设置 jadeer.toolkit.cliPath 指向编译器可执行文件。',
          '打开设置'
        );
      } else if (vscode.window && typeof vscode.window.showInformationMessage === 'function') {
        promise = vscode.window.showInformationMessage(
          'Jadeer: 找不到参考编译器（jadeer check）。请设置 jadeer.toolkit.cliPath 指向编译器可执行文件。',
          '打开设置'
        );
      }
    } catch (err) {
      logError('showInformationMessage', err);
      return;
    }
    if (promise && typeof promise.then === 'function') {
      promise.then((choice) => {
        if (choice === '打开设置') openSettings();
      }, () => { /* ignore */ });
    }
  }

  function openSettings() {
    try {
      if (typeof envObj.openSettings === 'function') { envObj.openSettings(); return; }
      if (vscode.commands && typeof vscode.commands.executeCommand === 'function') {
        vscode.commands.executeCommand('workbench.action.openSettings', 'jadeer.toolkit.cliPath');
      }
    } catch (err) {
      logError('openSettings', err);
    }
  }

  function showErrorMessage(message) {
    try {
      if (typeof envObj.showErrorMessage === 'function') { envObj.showErrorMessage(message); return; }
      if (vscode.window && typeof vscode.window.showErrorMessage === 'function') vscode.window.showErrorMessage(message);
    } catch (err) {
      logError('showErrorMessage', err);
    }
  }

  function reportCommandError(err) {
    const text = err && err.stack ? err.stack : String(err);
    log('error', '[Jadeer] command failed: ' + text);
    const now = Date.now();
    if (now - lastErrorMessageAt >= ERROR_MESSAGE_INTERVAL_MS) {
      lastErrorMessageAt = now;
      showErrorMessage('Jadeer: ' + (err && err.message ? err.message : String(err)));
    }
  }

  function applyCheckResult(doc, result, config) {
    // C02 hard gate: while LSP is enabled the legacy CLI result must never
    // reach the shared 'jadeer' diagnostic collection.
    if (lspSettings.enabled) return;
    const uri = docKey(doc);
    const st = getState(uri);
    const kind = result && result.kind;
    if (kind === 'clean') {
      clearUriDiagnostics(uri, doc);
      st.lastKind = 'clean';
      st.lastCount = 0;
      return;
    }
    if (kind === 'diagnostics') {
      const target = checkTargetFor(doc);
      const applied = [];
      const list = Array.isArray(result.diagnostics) ? result.diagnostics : [];
      for (const raw of list) {
        if (!raw || typeof raw !== 'object') continue;
        if (!diagnosticBelongsToDocument(raw, target, doc)) continue;
        try { applied.push(toVscodeDiagnostic(raw)); } catch (err) { logError('mapDiagnostic', err); }
      }
      const collection = ensureCollection(config);
      if (collection) {
        try { collection.set(doc.uri, applied); } catch (err) { logError('diagnostics.set', err); }
      }
      st.lastKind = 'diagnostics';
      st.lastCount = applied.length;
      return;
    }
    // Every degraded kind clears this document's CLI diagnostics: never show a
    // stale result as if it were current.
    clearUriDiagnostics(uri, doc);
    st.lastKind = kind || 'spawn-error';
    st.lastCount = 0;
    const stderr = result && result.stderr ? String(result.stderr) : '';
    if (kind === 'tool-missing') {
      log('warn', 'Jadeer: CLI 不可用（tool-missing）: ' + stderrTail(stderr, 5));
      showToolMissingOnce();
    } else if (kind === 'timeout') {
      log('warn', 'Jadeer: check 超时（timeout）');
    } else if (kind === 'usage-error') {
      log('error', 'Jadeer: CLI 用法错误（usage-error）:\n' + stderr);
    } else if (kind === 'invalid-output') {
      log('error', 'Jadeer: CLI 输出无法解析（invalid-output）:\n' + String(stderr).split(/\r?\n/).slice(0, 20).join('\n'));
    } else {
      log('error', 'Jadeer: CLI 崩溃（spawn-error）:\n' + stderrTail(stderr, 20));
    }
  }

  function cancelUri(uri, keepState) {
    const st = docStates.get(uri);
    if (st) {
      if (st.timer) { try { clearTimeout(st.timer); } catch (_) {} st.timer = null; }
      if (st.controller) { try { st.controller.abort(); } catch (_) {} st.controller = null; }
      st.running = false;
    }
    latestRunId.delete(uri);
    if (!keepState) docStates.delete(uri);
  }

  function scheduleCheck(doc, immediate) {
    if (!isJadeerDoc(doc)) return;
    // LSP mode: no legacy timer, ever (contract §8.5).
    if (lspSettings.enabled) return;
    const uri = docKey(doc);
    const st = getState(uri);
    if (st.timer) { try { clearTimeout(st.timer); } catch (_) {} st.timer = null; }
    if (st.controller) { try { st.controller.abort(); } catch (_) {} st.controller = null; }
    st.running = false;
    const config = readConfig();
    if (!config.enableDiagnostics) return;
    const runId = ++runSeq;
    latestRunId.set(uri, runId);
    st.runId = runId;
    const version = typeof doc.version === 'number' ? doc.version : 0;
    if (immediate) {
      runCheckNow(doc, uri, version, runId);
    } else {
      st.timer = setTimeout(() => {
        st.timer = null;
        runCheckFor(doc, uri, version, runId);
      }, config.debounceMs);
    }
  }

  function runCheckNow(doc, uri, version, runId) {
    if (lspSettings.enabled) return;
    runCheckFor(doc, uri, version, runId);
  }

  function runCheckFor(doc, uri, version, runId) {
    try {
      // C02 hard gate: activeService.diagnostics.runCheck must not be called.
      if (lspSettings.enabled) return;
      if (disposed) return;
      if (latestRunId.get(uri) !== runId) return;
      const config = readConfig();
      if (!config.enableDiagnostics) return;
      const live = openDocs.get(uri);
      if (!live) return;
      const liveVersion = typeof live.version === 'number' ? live.version : 0;
      if (liveVersion !== version) return;
      const st = getState(uri);
      const controller = new AbortController();
      st.controller = controller;
      st.running = true;
      st.runId = runId;
      refreshStatusBar();

      const target = checkTargetFor(live);
      const text = docText(live);
      const params = {
        uri,
        cliPath: config.cliPath,
        rootPath: target.rootPath,
        files: [{ relativePath: target.relativePath, text }],
        timeoutMs: config.checkTimeoutMs,
        signal: controller.signal,
        log: (level, message) => log(level, '[check] ' + message)
      };
      let promise;
      try {
        promise = Promise.resolve(activeService.diagnostics.runCheck(params));
      } catch (err) {
        promise = Promise.resolve({ kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: String(err && err.message ? err.message : err) });
      }
      promise.then((result) => {
        handleResult(uri, runId, version, controller, result);
      }, (err) => {
        handleResult(uri, runId, version, controller, { kind: 'spawn-error', exitCode: null, diagnostics: [], stderr: String(err && err.stack ? err.stack : err) });
      });
    } catch (err) {
      logError('runCheck', err);
    }
  }

  function handleResult(uri, runId, version, controller, result) {
    try {
      if (lspSettings.enabled) return;
      if (disposed) return;
      const st = docStates.get(uri);
      if (!st) return;
      // Staleness guards: latest run for this uri, same controller, same
      // document version, document still open.
      if (latestRunId.get(uri) !== runId) return;
      if (st.controller !== controller) return;
      st.controller = null;
      st.running = false;
      const doc = openDocs.get(uri);
      if (!doc) return;
      const nowVersion = typeof doc.version === 'number' ? doc.version : 0;
      if (nowVersion !== version) return;
      const config = readConfig();
      if (!config.enableDiagnostics) return;
      applyCheckResult(doc, result, config);
      refreshStatusBar();
    } catch (err) {
      logError('handleResult', err);
    }
  }

  // ------------------------------------------------------------ event handlers

  function handleOpen(doc) {
    try {
      if (!isJadeerDoc(doc)) return;
      const uri = docKey(doc);
      openDocs.set(uri, doc);
      if (lspSettings.enabled) {
        lspHandleOpen(doc);
        refreshStatusBar();
        return;
      }
      syncDoc(doc, true);
      refreshStatusBar();
      scheduleCheck(doc, true);
    } catch (err) { logError('didOpenTextDocument', err); }
  }

  function handleChange(event) {
    try {
      const doc = event && event.document;
      if (!isJadeerDoc(doc)) return;
      openDocs.set(docKey(doc), doc);
      if (lspSettings.enabled) {
        lspHandleChange(doc);
        refreshStatusBar();
        return;
      }
      syncDoc(doc, true); // immediate document update for synchronous providers
      scheduleCheck(doc, false); // debounced reference check
    } catch (err) { logError('didChangeTextDocument', err); }
  }

  function handleSave(doc) {
    try {
      if (!isJadeerDoc(doc)) return;
      openDocs.set(docKey(doc), doc);
      if (lspSettings.enabled) {
        lspHandleSave(doc);
        refreshStatusBar();
        return;
      }
      syncDoc(doc, true);
      scheduleCheck(doc, true); // immediate check on save
    } catch (err) { logError('didSaveTextDocument', err); }
  }

  function handleClose(doc) {
    try {
      if (!isJadeerDoc(doc)) return;
      const uri = docKey(doc);
      if (lspSettings.enabled) {
        lspHandleClose(doc);
        cancelUri(uri);
        openDocs.delete(uri);
        syncedVersions.delete(uri);
        try { activeService.removeDocument({ uri }); } catch (err) { logError('removeDocument', err); }
        refreshStatusBar();
        return;
      }
      clearUriDiagnostics(uri, doc);
      cancelUri(uri);
      openDocs.delete(uri);
      syncedVersions.delete(uri);
      try { activeService.removeDocument({ uri }); } catch (err) { logError('removeDocument', err); }
      refreshStatusBar();
    } catch (err) { logError('didCloseTextDocument', err); }
  }

  function handleActiveEditorChange() {
    try { refreshStatusBar(); } catch (err) { logError('didChangeActiveTextEditor', err); }
  }

  function handleConfigurationChange() {
    try {
      // LSP settings first: enabled flips start/stop the server, every other
      // LSP setting (and jadeer.toolkit.cliPath) restarts it (§8.1, §8.2).
      const prevLsp = lspSettings;
      const nextLsp = readLspConfig();
      lspSettings = nextLsp;
      if (prevLsp.enabled !== nextLsp.enabled) {
        if (nextLsp.enabled) enableLsp('configuration: jadeer.lsp.enabled=true');
        else disableLsp('configuration: jadeer.lsp.enabled=false');
      } else if (nextLsp.enabled && !lspConfigsEqual(prevLsp, nextLsp)) {
        lspLog('info', 'LSP configuration changed; restarting the server');
        restartLsp('configuration', false);
      }
      if (nextLsp.enabled) {
        // §8.5: no legacy timer/check may be created while LSP is enabled,
        // including after a configuration change (toolkit diagnostics
        // settings are inactive in this mode).
        refreshStatusBar();
        return;
      }
      const config = readConfig();
      if (!config.enableDiagnostics) {
        for (const uri of Array.from(docStates.keys())) cancelUri(uri);
        docStates.clear();
        latestRunId.clear();
        if (diagnosticCollection) {
          try { diagnosticCollection.clear(); } catch (err) { logError('diagnostics.clear', err); }
        }
      } else {
        for (const doc of openDocs.values()) {
          if (isJadeerDoc(doc)) scheduleCheck(doc, false);
        }
      }
      refreshStatusBar();
    } catch (err) { logError('didChangeConfiguration', err); }
  }

  function registerListener(target, name, handler) {
    try {
      if (!target || typeof target[name] !== 'function') return;
      const disposable = target[name]((arg) => {
        try { handler(arg); } catch (err) { logError(name, err); }
      });
      if (disposable) subscriptions.push(disposable);
    } catch (err) {
      logError('register ' + name, err);
    }
  }

  // ------------------------------------------------------------- commands

  async function commandCheckNow() {
    try {
      const doc = activeDocument();
      if (!doc || !isJadeerDoc(doc)) return;
      const uri = docKey(doc);
      if (!openDocs.has(uri)) openDocs.set(uri, doc);
      if (lspSettings.enabled) {
        // §8.5: checkNow maps to an immediate LSP recheck (didSave on the
        // current buffer, no disk write); the legacy runCheck is never used.
        if (lspState === 'ready' && lspClient) {
          const ok = lspClient.notify('textDocument/didSave', { textDocument: { uri } });
          lspLog(ok ? 'info' : 'warn', ok ? 'checkNow: requested an immediate LSP recheck for ' + uri
            : 'checkNow: could not send the LSP recheck request');
        } else {
          lspLog('info', 'checkNow ignored: the LSP server is not ready (state=' + lspState + ')');
        }
        return;
      }
      syncDoc(doc, true); // re-read current buffer before checking
      scheduleCheck(doc, true); // skip debounce
    } catch (err) {
      reportCommandError(err);
    }
  }

  function commandShowOutput() {
    try {
      if (typeof envObj.showOutput === 'function') envObj.showOutput();
      else if (vscode.window && typeof vscode.window.showOutputChannel === 'function') { /* not a real API; no-op */ }
    } catch (err) {
      reportCommandError(err);
    }
  }

  function commandResetService() {
    try {
      if (lspSettings.enabled) {
        // §8.5: in LSP mode resetService must not rebuild/dispose the legacy
        // service or start old checks; map it to an LSP restart instead.
        lspLog('info', 'resetService: restarting the LSP server (legacy service is inactive while LSP is enabled)');
        restartLsp('resetService', false);
        return;
      }
      // cancel timers / in-flight checks and clear diagnostics + caches
      for (const uri of Array.from(docStates.keys())) cancelUri(uri);
      docStates.clear();
      latestRunId.clear();
      syncedVersions.clear();
      if (diagnosticCollection) {
        try { diagnosticCollection.clear(); } catch (err) { logError('diagnostics.clear', err); }
      }
      const old = activeService;
      try { if (old && old.diagnostics && typeof old.diagnostics.cancelAll === 'function') old.diagnostics.cancelAll(); } catch (err) { logError('cancelAll', err); }
      try { if (old && typeof old.dispose === 'function') old.dispose(); } catch (err) { logError('disposeService', err); }
      let fresh = null;
      try {
        if (typeof envObj.createService === 'function') fresh = envObj.createService(readConfig());
      } catch (err) { logError('createService', err); }
      if (fresh && typeof fresh === 'object') activeService = fresh;
      refreshStatusBar();
    } catch (err) {
      reportCommandError(err);
    }
  }

  async function commandLspRestart() {
    try {
      if (lspDisposed) return;
      if (!lspSettings.enabled) {
        lspLog('info', 'jadeer.lsp.restart ignored: jadeer.lsp.enabled is false');
        return;
      }
      lspLog('info', 'jadeer.lsp.restart: resetting the automatic-restart budget and restarting the LSP server');
      restartLsp('manual', true);
    } catch (err) {
      reportCommandError(err);
    }
  }

  function registerCommand(name, handler) {
    try {
      if (!vscode.commands || typeof vscode.commands.registerCommand !== 'function') return;
      const disposable = vscode.commands.registerCommand(name, handler);
      if (disposable) subscriptions.push(disposable);
    } catch (err) {
      logError('registerCommand ' + name, err);
    }
  }

  // ------------------------------------------------------------- providers

  function completionItemKind(kind) {
    const enumName = COMPLETION_KIND_TO_ENUM[kind];
    const kinds = vscode.CompletionItemKind || {};
    if (enumName && kinds[enumName] !== undefined) return kinds[enumName];
    return kinds.Text !== undefined ? kinds.Text : 0;
  }

  function toCompletionItem(candidate) {
    const c = candidate && typeof candidate === 'object' ? candidate : {};
    const label = c.label === undefined || c.label === null ? '' : String(c.label);
    const item = new vscode.CompletionItem(label, completionItemKind(c.kind));
    if (c.detail !== undefined && c.detail !== null) item.detail = String(c.detail);
    if (c.documentation !== undefined && c.documentation !== null && c.documentation !== '') {
      item.documentation = typeof vscode.MarkdownString === 'function'
        ? new vscode.MarkdownString(String(c.documentation))
        : String(c.documentation);
    }
    if (c.insertText !== undefined && c.insertText !== null) {
      item.insertText = typeof vscode.SnippetString === 'function'
        ? new vscode.SnippetString(String(c.insertText))
        : String(c.insertText);
    }
    const sortGroup = c.sortGroup === undefined || c.sortGroup === null ? '' : String(c.sortGroup);
    item.sortText = sortGroup + '_' + label;
    item.filterText = label;
    return item;
  }

  const legacyCompletionProvider = {
    provideCompletionItems(document, position) {
      try {
        if (!isJadeerDoc(document)) return [];
        const config = readConfig();
        if (docText(document).length > config.maxAnalysisChars) return [];
        syncDoc(document, false);
        const offset = docOffsetAt(document, position);
        const candidates = emptyIfInvalid(activeService.completions({ uri: docKey(document), offset }), []);
        const items = [];
        for (const candidate of candidates) {
          try { items.push(toCompletionItem(candidate)); } catch (err) { logError('completionItem', err); }
        }
        return items;
      } catch (err) {
        logError('completion', err);
        return [];
      }
    }
  };

  const legacyHoverProvider = {
    provideHover(document, position) {
      try {
        if (!isJadeerDoc(document)) return null;
        const config = readConfig();
        if (docText(document).length > config.maxAnalysisChars) return null;
        syncDoc(document, false);
        const info = activeService.hover({ uri: docKey(document), offset: docOffsetAt(document, position) });
        if (!info || typeof info.markdown !== 'string' || !info.range) return null;
        const range = new vscode.Range(document.positionAt(info.range.start), document.positionAt(info.range.end));
        const markdown = typeof vscode.MarkdownString === 'function' ? new vscode.MarkdownString(info.markdown) : info.markdown;
        return new vscode.Hover(markdown, range);
      } catch (err) {
        logError('hover', err);
        return null;
      }
    }
  };

  const legacyDefinitionProvider = {
    provideDefinition(document, position) {
      try {
        if (!isJadeerDoc(document)) return null;
        const config = readConfig();
        if (docText(document).length > config.maxAnalysisChars) return null;
        syncDoc(document, false);
        const target = activeService.definition({ uri: docKey(document), offset: docOffsetAt(document, position) });
        if (!target || !target.symbol || !target.symbol.nameRange) return null;
        const nr = target.symbol.nameRange;
        const range = new vscode.Range(document.positionAt(nr.start), document.positionAt(nr.end));
        return new vscode.Location(document.uri, range);
      } catch (err) {
        logError('definition', err);
        return null;
      }
    }
  };

  function symbolKindFor(kind) {
    const enumName = CONTAINER_KIND_TO_SYMBOL[kind];
    const kinds = vscode.SymbolKind || {};
    if (enumName && kinds[enumName] !== undefined) return kinds[enumName];
    return kinds.Variable !== undefined ? kinds.Variable : 0;
  }

  function rangeFromDescriptor(descriptor) {
    return new vscode.Range(
      descriptor.startLine,
      descriptor.startCharacter,
      descriptor.endLine,
      descriptor.endCharacter
    );
  }

  function toDocumentSymbol(node) {
    const ds = new vscode.DocumentSymbol(
      String(node.name),
      '',
      symbolKindFor(node.kind),
      rangeFromDescriptor(node.range),
      rangeFromDescriptor(node.selectionRange)
    );
    const children = Array.isArray(node.children) ? node.children : [];
    for (const child of children) {
      try { ds.children.push(toDocumentSymbol(child)); } catch (err) { logError('documentSymbolChild', err); }
    }
    return ds;
  }

  const legacyDocumentSymbolProvider = {
    provideDocumentSymbols(document) {
      try {
        if (!isJadeerDoc(document)) return [];
        const config = readConfig();
        if (docText(document).length > config.maxAnalysisChars) return [];
        syncDoc(document, false);
        const tree = activeService.documentSymbols({ uri: docKey(document) });
        if (!Array.isArray(tree)) return [];
        const out = [];
        for (const node of tree) {
          try { out.push(toDocumentSymbol(node)); } catch (err) { logError('documentSymbol', err); }
        }
        return out;
      } catch (err) {
        logError('documentSymbols', err);
        return [];
      }
    }
  };

  function foldingKindFor(kind) {
    if (!kind || !vscode.FoldingRangeKind) return undefined;
    if (kind === 'comment') return vscode.FoldingRangeKind.Comment;
    if (kind === 'imports') return vscode.FoldingRangeKind.Imports;
    return undefined;
  }

  const legacyFoldingProvider = {
    provideFoldingRanges(document) {
      try {
        if (!isJadeerDoc(document)) return [];
        const config = readConfig();
        if (docText(document).length > config.maxAnalysisChars) return [];
        syncDoc(document, false);
        const ranges = activeService.foldingRanges({ uri: docKey(document) });
        if (!Array.isArray(ranges)) return [];
        const out = [];
        for (const r of ranges) {
          if (!r || typeof r.startLine !== 'number' || typeof r.endLine !== 'number') continue;
          const kind = foldingKindFor(r.kind);
          try {
            out.push(kind === undefined ? new vscode.FoldingRange(r.startLine, r.endLine) : new vscode.FoldingRange(r.startLine, r.endLine, kind));
          } catch (err) { logError('foldingRange', err); }
        }
        return out;
      } catch (err) {
        logError('folding', err);
        return [];
      }
    }
  };

  function formatOptionsFrom(options) {
    const tabSize = options && typeof options.tabSize === 'number' ? options.tabSize : 4;
    return { tabSize };
  }

  function toVscodeTextEdits(document, edits) {
    if (!Array.isArray(edits)) return [];
    const out = [];
    for (const e of edits) {
      if (!e || typeof e.start !== 'number' || typeof e.end !== 'number') continue;
      try {
        out.push(vscode.TextEdit.replace(
          new vscode.Range(document.positionAt(e.start), document.positionAt(e.end)),
          String(e.newText === undefined || e.newText === null ? '' : e.newText)
        ));
      } catch (err) { logError('textEdit', err); }
    }
    return out;
  }

  const formattingProvider = {
    provideDocumentFormattingEdits(document, options) {
      try {
        if (!isJadeerDoc(document)) return [];
        const config = readConfig();
        if (!config.enableFormatting) return [];
        if (docText(document).length > config.maxAnalysisChars) return [];
        syncDoc(document, false);
        const edits = activeService.format({ uri: docKey(document), options: formatOptionsFrom(options) });
        return toVscodeTextEdits(document, edits);
      } catch (err) {
        logError('formatting', err);
        return [];
      }
    }
  };

  const rangeFormattingProvider = {
    provideDocumentRangeFormattingEdits(document, range, options) {
      try {
        if (!isJadeerDoc(document)) return [];
        const config = readConfig();
        if (!config.enableFormatting) return [];
        if (docText(document).length > config.maxAnalysisChars) return [];
        if (!range || !range.start || !range.end) return [];
        syncDoc(document, false);
        const plainRange = {
          start: { line: range.start.line, character: range.start.character },
          end: { line: range.end.line, character: range.end.character }
        };
        const edits = activeService.format({ uri: docKey(document), options: formatOptionsFrom(options), range: plainRange });
        return toVscodeTextEdits(document, edits);
      } catch (err) {
        logError('rangeFormatting', err);
        return [];
      }
    }
  };

  // ================================================================ LSP mode
  // Embedded minimal stdio JSON-RPC client lifecycle, document sync,
  // diagnostics mapping and feature forwarding (contract §2.4, §8). The
  // legacy toolkit above is untouched for enabled=false; while enabled=true
  // the legacy diagnostics path is hard-gated and local language providers
  // are suppressed unless the server reaches the `failed` state.

  function lspTiming() {
    const raw = envObj.lspTimings && typeof envObj.lspTimings === 'object' ? envObj.lspTimings : {};
    const pick = (key, fallback) => (typeof raw[key] === 'number' && Number.isFinite(raw[key]) && raw[key] >= 0 ? raw[key] : fallback);
    return {
      autoRestartDelayMs: pick('autoRestartDelayMs', 1000),
      stableWindowMs: pick('stableWindowMs', 60000),
      maxAutoRestarts: pick('maxAutoRestarts', LSP_MAX_AUTO_RESTARTS),
      initializeTimeoutMs: pick('initializeTimeoutMs', 10000),
      shutdownTimeoutMs: pick('shutdownTimeoutMs', 2000),
      exitTimeoutMs: pick('exitTimeoutMs', 1000),
      stopHardTimeoutMs: pick('stopHardTimeoutMs', 4000)
    };
  }

  function unref(timer) {
    try { if (timer && typeof timer.unref === 'function') timer.unref(); } catch (_) { /* ignore */ }
    return timer;
  }

  function lspLog(level, message) {
    log(level, '[lsp] ' + (typeof message === 'string' ? message : String(message)));
  }

  function clearLspStableTimer() {
    if (lspStableTimer) { try { clearTimeout(lspStableTimer); } catch (_) {} lspStableTimer = null; }
  }

  function clearLspRestartTimer() {
    if (lspRestartTimer) { try { clearTimeout(lspRestartTimer); } catch (_) {} lspRestartTimer = null; }
  }

  /** Clear every LSP-published diagnostic (crash / stop / disable / restart). */
  function lspClearDiagnostics() {
    lspDiagCounts.clear();
    if (diagnosticCollection) {
      try { diagnosticCollection.clear(); } catch (err) { logError('lsp diagnostics.clear', err); }
    }
  }

  function notifyLspDegradedOnce() {
    if (lspDegradedNotified) return;
    lspDegradedNotified = true;
    const message = 'Jadeer: LSP 不可用，已回退到本地语言功能（补全/悬停/跳转/符号/折叠）；诊断暂不可用。请检查 jadeer.lsp.nodePath / jadeer.lsp.serverPath。';
    try {
      let promise;
      if (typeof envObj.showInformationMessage === 'function') promise = envObj.showInformationMessage(message);
      else if (vscode.window && typeof vscode.window.showInformationMessage === 'function') promise = vscode.window.showInformationMessage(message);
      if (promise && typeof promise.then === 'function') promise.then(() => {}, () => {});
    } catch (err) { logError('showLspDegradedMessage', err); }
  }

  /**
   * Resolve/validate jadeer.lsp.serverPath: empty → <extensionRoot>/lsp/server.js,
   * relative → relative to the extension root, absolute → as-is.
   */
  function resolveLspServerPath() {
    const configured = typeof lspSettings.serverPath === 'string' ? lspSettings.serverPath : '';
    const candidate = configured.trim() !== '' ? configured : path.join(__dirname, 'lsp', 'server.js');
    let resolved;
    try { resolved = path.isAbsolute(candidate) ? candidate : path.resolve(__dirname, candidate); } catch (err) {
      return { ok: false, path: candidate, reason: err && err.message ? err.message : String(err) };
    }
    try {
      const stat = fs.statSync(resolved);
      if (!stat.isFile()) return { ok: false, path: resolved, reason: 'not a regular file' };
      fs.accessSync(resolved, fs.constants && fs.constants.R_OK !== undefined ? fs.constants.R_OK : 4);
      return { ok: true, path: resolved };
    } catch (err) {
      return { ok: false, path: resolved, reason: err && err.code ? err.code : (err && err.message ? err.message : String(err)) };
    }
  }

  function buildLspInitializeParams() {
    let workspaceFolders = null;
    let rootUri = null;
    try {
      const folders = vscode.workspace && vscode.workspace.workspaceFolders;
      if (Array.isArray(folders)) {
        workspaceFolders = [];
        for (const folder of folders) {
          let uri = '';
          try { uri = folder && folder.uri && typeof folder.uri.toString === 'function' ? folder.uri.toString() : String(folder && folder.uri ? folder.uri : ''); } catch (_) { uri = ''; }
          workspaceFolders.push({ uri, name: folder && typeof folder.name === 'string' ? folder.name : '' });
        }
        if (workspaceFolders.length > 0 && workspaceFolders[0].uri) rootUri = workspaceFolders[0].uri;
      }
    } catch (_) { workspaceFolders = null; rootUri = null; }
    const cfg = lspSettings;
    return {
      processId: typeof process !== 'undefined' && typeof process.pid === 'number' ? process.pid : null,
      clientInfo: { name: 'jadeer-vscode', version: LSP_CLIENT_VERSION },
      rootUri,
      workspaceFolders,
      capabilities: {
        general: { positionEncodings: ['utf-16'] },
        textDocument: {
          synchronization: { didSave: true },
          completion: {
            completionItem: {
              snippetSupport: true,
              documentationFormat: ['markdown'],
              commitCharactersSupport: false
            }
          },
          hover: { contentFormat: ['markdown'] },
          publishDiagnostics: { versionSupport: true }
        }
      },
      // Only the frozen server settings are sent; enabled/nodePath/serverPath
      // are client-side only (§8.1).
      initializationOptions: {
        cliPath: cfg.cliPath,
        enableDiagnostics: cfg.enableDiagnostics,
        diagnosticDebounceMs: cfg.diagnosticDebounceMs,
        checkTimeoutMs: cfg.checkTimeoutMs,
        maxDocumentChars: cfg.maxDocumentChars
      }
    };
  }

  function lspDocVersion(doc) {
    try {
      if (doc && typeof doc.version === 'number' && Number.isFinite(doc.version)) return Math.max(0, Math.floor(doc.version));
    } catch (_) { /* ignore */ }
    return 1;
  }

  /** All currently open jadeer documents: workspace.textDocuments ∪ openDocs. */
  function collectOpenJadeerDocs() {
    const docs = new Map();
    try {
      const list = vscode.workspace && Array.isArray(vscode.workspace.textDocuments) ? vscode.workspace.textDocuments : [];
      for (const doc of list) {
        if (!isJadeerDoc(doc) || !doc.uri) continue;
        const uri = docKey(doc);
        docs.set(uri, doc);
        openDocs.set(uri, doc);
      }
    } catch (err) { logError('collect workspace documents', err); }
    for (const [uri, doc] of openDocs) {
      if (isJadeerDoc(doc) && doc.uri && !docs.has(uri)) docs.set(uri, doc);
    }
    return docs;
  }

  function lspSendDidOpen(client, doc) {
    if (!client || typeof client.notify !== 'function') return false;
    const uri = docKey(doc);
    let ok = false;
    try {
      ok = client.notify('textDocument/didOpen', {
        textDocument: {
          uri,
          languageId: JADEER_LANGUAGE,
          version: lspDocVersion(doc),
          text: docText(doc)
        }
      });
    } catch (err) { logError('lsp didOpen', err); }
    if (!ok) lspLog('warn', 'didOpen could not be sent for ' + uri);
    return !!ok;
  }

  /** After every successful initialize: (re)open all currently open docs (§3.3). */
  function resyncLspDocuments() {
    const client = lspClient;
    if (!client) return 0;
    const docs = collectOpenJadeerDocs();
    let sent = 0;
    for (const doc of docs.values()) {
      if (lspSendDidOpen(client, doc)) sent += 1;
    }
    if (sent > 0) lspLog('info', 'synchronized ' + sent + ' open jadeer document(s) with the LSP server');
    return sent;
  }

  function lspHandleOpen(doc) {
    if (lspState === 'ready' && lspClient) lspSendDidOpen(lspClient, doc);
  }

  function lspHandleChange(doc) {
    if (lspState !== 'ready' || !lspClient) return;
    try {
      const ok = lspClient.notify('textDocument/didChange', {
        textDocument: { uri: docKey(doc), version: lspDocVersion(doc) },
        contentChanges: [{ text: docText(doc) }]
      });
      if (!ok) lspLog('warn', 'didChange could not be sent for ' + docKey(doc));
    } catch (err) { logError('lsp didChange', err); }
  }

  function lspHandleSave(doc) {
    if (lspState !== 'ready' || !lspClient) return;
    try {
      const ok = lspClient.notify('textDocument/didSave', { textDocument: { uri: docKey(doc) } });
      if (!ok) lspLog('warn', 'didSave could not be sent for ' + docKey(doc));
    } catch (err) { logError('lsp didSave', err); }
  }

  function lspHandleClose(doc) {
    const uri = docKey(doc);
    if (lspState === 'ready' && lspClient) {
      try {
        lspClient.notify('textDocument/didClose', { textDocument: { uri } });
      } catch (err) { logError('lsp didClose', err); }
    }
    lspDiagCounts.delete(uri);
    if (diagnosticCollection) {
      try { diagnosticCollection.delete(doc.uri); } catch (err) { logError('lsp diagnostics.delete', err); }
    }
  }

  // ---------------------------------------------------------- lifecycle

  /**
   * Try to stop a client without ever blocking the lifecycle on a hung
   * implementation: a hard timeout calls kill() and resolves anyway.
   */
  function stopClientSafely(client, timings) {
    return new Promise((resolve) => {
      if (!client) { resolve(); return; }
      let done = false;
      let timer = null;
      const finish = () => {
        if (done) return;
        done = true;
        if (timer) { try { clearTimeout(timer); } catch (_) {} }
        timer = null;
        resolve();
      };
      const emergency = () => {
        try {
          if (typeof client.kill === 'function') client.kill();
          else if (typeof client.dispose === 'function') client.dispose();
        } catch (_) { /* ignore */ }
        finish();
      };
      let p = null;
      try {
        if (typeof client.stop === 'function') p = client.stop();
        else if (typeof client.dispose === 'function') p = client.dispose();
      } catch (_) {
        emergency();
        return;
      }
      if (p && typeof p.then === 'function') p.then(finish, finish);
      else { finish(); return; }
      timer = unref(setTimeout(() => { if (!done) emergency(); }, timings.stopHardTimeoutMs));
    });
  }

  /**
   * Stop `client` and chain it behind any previous stop, so a rapid sequence
   * of restarts never launches a new server before the old one has exited
   * (R07: at most one server process at any time).
   */
  function stopLspClientTracked(client) {
    const stopPromise = stopClientSafely(client, lspTiming());
    lspStopChain = Promise.all([lspStopChain, stopPromise]).then(() => {}, () => {});
    return lspStopChain;
  }

  function launchLsp(gen, reason) {
    if (lspDisposed || !lspSettings.enabled || gen !== lspGeneration) return;
    const server = resolveLspServerPath();
    if (!server.ok) {
      handleLspStartFailure(gen, new Error(
        'LSP server file is missing or unreadable: ' + server.path + ' (' + server.reason + '). ' +
        'Set jadeer.lsp.serverPath to the path of lsp/server.js (bundled with the extension).'
      ));
      return;
    }
    let factory = null;
    try {
      factory = typeof envObj.createLspClient === 'function'
        ? envObj.createLspClient
        : require('./lsp/client').createLspClient;
      if (typeof factory !== 'function') throw new Error('LSP client factory is not a function');
    } catch (err) {
      handleLspStartFailure(gen, err);
      return;
    }
    const timings = lspTiming();
    let client = null;
    try {
      client = factory({
        serverPath: server.path,
        cwd: __dirname,
        nodePath: lspSettings.nodePath,
        initializeParams: buildLspInitializeParams(),
        initializeTimeoutMs: timings.initializeTimeoutMs,
        shutdownTimeoutMs: timings.shutdownTimeoutMs,
        exitTimeoutMs: timings.exitTimeoutMs,
        log: (level, message) => lspLog(level, message),
        onDiagnostics: (params) => handleLspPublishDiagnostics(client, gen, params),
        onExit: (info) => handleLspUnexpectedExit(client, info)
      });
    } catch (err) {
      handleLspStartFailure(gen, err);
      return;
    }
    if (!client || typeof client.start !== 'function') {
      handleLspStartFailure(gen, new Error('LSP client factory returned an invalid client (missing start())'));
      return;
    }
    lspClient = client;
    lspLog('info', 'starting LSP server (' + reason + '): ' + server.path +
      (lspSettings.nodePath ? ' (nodePath=' + lspSettings.nodePath + ')' : ' (automatic Node.js selection)'));
    let startPromise;
    try { startPromise = Promise.resolve(client.start()); } catch (err) { handleLspStartFailure(gen, err); return; }
    startPromise.then((initializeResult) => {
      if (lspDisposed || gen !== lspGeneration || client !== lspClient || !lspSettings.enabled) {
        // A stop/restart/disable happened while initialize was in flight.
        try {
          const p = typeof client.stop === 'function' ? client.stop() : null;
          if (p && typeof p.then === 'function') p.then(() => {}, () => {});
        } catch (_) { /* ignore */ }
        return;
      }
      try {
        onLspReady(client, initializeResult);
      } catch (err) {
        logError('lsp ready', err);
        handleLspStartFailure(gen, err);
      }
    }, (err) => {
      handleLspStartFailure(gen, err);
    });
  }

  function onLspReady(client, initializeResult) {
    clearLspStableTimer();
    // (Re)open every currently open jadeer document before reporting ready:
    // initialize → initialized → didOpen… → ready (§8.2.3, B07).
    resyncLspDocuments();
    lspState = 'ready';
    lspHadReady = true;
    lspAutoCycle = false;
    const info = initializeResult && initializeResult.serverInfo ? initializeResult.serverInfo : null;
    lspLog('info', 'LSP server ready' + (info && info.name ? ' (' + info.name + ' ' + (info.version || '') + ')' : ''));
    refreshStatusBar();
    const timings = lspTiming();
    lspStableTimer = unref(setTimeout(() => {
      lspStableTimer = null;
      if (lspDisposed) return;
      // A server that stayed ready for the stable window restores the budget.
      lspAutoRestartTimes = [];
      lspAutoCycle = false;
    }, timings.stableWindowMs));
  }

  function handleLspStartFailure(gen, err) {
    if (lspDisposed || gen !== lspGeneration) return;
    const failedClient = lspClient;
    lspClient = null;
    clearLspStableTimer();
    if (failedClient) {
      // Client.start() already killed every failed candidate; make sure an
      // injected/fake client is not left behind. Fire-and-forget.
      try {
        const p = typeof failedClient.stop === 'function' ? failedClient.stop() : null;
        if (p && typeof p.then === 'function') p.then(() => {}, () => {});
      } catch (_) { /* ignore */ }
    }
    const detail = err && err.message ? err.message : String(err);
    lspLog('error', 'LSP server failed to start: ' + detail);
    if (!lspSettings.enabled) { lspState = 'disabled'; refreshStatusBar(); return; }
    if (lspAutoCycle && lspHadReady) {
      // Automatic restart cycle: keep retrying within the frozen budget.
      lspState = 'restarting';
      refreshStatusBar();
      scheduleLspAutoRestart();
      return;
    }
    lspState = 'failed';
    lspClearDiagnostics();
    lspLog('error', 'LSP is unavailable: local completion/hover/definition/documentSymbol/folding fallback is active; ' +
      'diagnostics stay empty and the legacy CLI diagnostics path remains disabled while jadeer.lsp.enabled=true.');
    notifyLspDegradedOnce();
    refreshStatusBar();
  }

  function handleLspUnexpectedExit(client, info) {
    if (lspDisposed || client !== lspClient) return;
    lspClient = null;
    lspGeneration += 1; // ignore every late callback from the dead client
    clearLspStableTimer();
    clearLspRestartTimer();
    lspClearDiagnostics();
    lspLog('warn', 'LSP server exited unexpectedly (code=' + (info && info.code) + ', signal=' + (info && info.signal) + ')');
    if (!lspSettings.enabled) { lspState = 'disabled'; refreshStatusBar(); return; }
    lspState = 'restarting';
    lspAutoCycle = true;
    refreshStatusBar();
    scheduleLspAutoRestart();
  }

  /**
   * Schedule one automatic restart within the rolling budget: at most
   * maxAutoRestarts (3) attempts inside the stable window, then `failed`.
   */
  function scheduleLspAutoRestart() {
    if (lspDisposed || !lspSettings.enabled) return;
    if (lspRestartTimer) return;
    const timings = lspTiming();
    const now = Date.now();
    lspAutoRestartTimes = lspAutoRestartTimes.filter((t) => now - t < timings.stableWindowMs);
    if (lspAutoRestartTimes.length >= timings.maxAutoRestarts) {
      lspAutoCycle = false;
      lspState = 'failed';
      lspClearDiagnostics();
      lspLog('error', 'LSP automatic restart budget exhausted (' + lspAutoRestartTimes.length + ' automatic restarts within ' +
        timings.stableWindowMs + ' ms); giving up. Local language features are active; diagnostics stay empty. ' +
        'Run "Jadeer: Restart LSP Server" to reset the budget and try again.');
      notifyLspDegradedOnce();
      refreshStatusBar();
      return;
    }
    lspAutoRestartTimes.push(now);
    lspState = 'restarting';
    lspLog('info', 'restarting LSP server in ' + timings.autoRestartDelayMs + ' ms (automatic restart ' +
      lspAutoRestartTimes.length + '/' + timings.maxAutoRestarts + ')');
    refreshStatusBar();
    lspRestartTimer = unref(setTimeout(() => {
      lspRestartTimer = null;
      if (lspDisposed || !lspSettings.enabled) return;
      lspGeneration += 1;
      const gen = lspGeneration;
      lspStopChain.then(() => {
        if (lspDisposed || !lspSettings.enabled || gen !== lspGeneration) return;
        launchLsp(gen, 'automatic-restart');
      });
    }, timings.autoRestartDelayMs));
  }

  /** Initial start (activate or false→true enable). */
  function startLsp(reason) {
    if (lspDisposed || !lspSettings.enabled) return;
    lspGeneration += 1;
    const gen = lspGeneration;
    lspStopChain.then(() => {
      if (lspDisposed || !lspSettings.enabled || gen !== lspGeneration) return;
      launchLsp(gen, reason);
    });
  }

  /** Manual / configuration / resetService restart: stop old, then start new. */
  function restartLsp(reason, manual) {
    if (lspDisposed || !lspSettings.enabled) return;
    clearLspRestartTimer();
    clearLspStableTimer();
    if (manual) {
      lspAutoRestartTimes = [];
      lspLog('info', 'automatic-restart budget reset');
    }
    lspAutoCycle = false;
    lspGeneration += 1;
    const gen = lspGeneration;
    const old = lspClient;
    lspClient = null;
    lspClearDiagnostics();
    lspState = 'restarting';
    refreshStatusBar();
    stopLspClientTracked(old).then(() => {
      if (lspDisposed || !lspSettings.enabled || gen !== lspGeneration) return;
      launchLsp(gen, reason);
    });
  }

  /** false→true transition: cancel legacy work, then start the server. */
  function enableLsp(reason) {
    if (lspDisposed) return;
    clearLspRestartTimer();
    clearLspStableTimer();
    lspAutoRestartTimes = [];
    lspAutoCycle = false;
    lspHadReady = false;
    // Legacy checks that were in flight while disabled must not publish now.
    for (const uri of Array.from(docStates.keys())) cancelUri(uri);
    docStates.clear();
    latestRunId.clear();
    syncedVersions.clear();
    ensureLspCollection();
    lspClearDiagnostics();
    lspState = 'starting';
    refreshStatusBar();
    startLsp(reason);
  }

  /** true→false transition: stop the server and clear LSP diagnostics. */
  function disableLsp(reason) {
    clearLspRestartTimer();
    clearLspStableTimer();
    lspGeneration += 1;
    const old = lspClient;
    lspClient = null;
    lspState = 'disabled';
    lspAutoCycle = false;
    lspHadReady = false;
    lspAutoRestartTimes = [];
    lspClearDiagnostics();
    lspLog('info', 'LSP disabled (' + reason + '); stopping the server and switching to the legacy toolkit');
    refreshStatusBar();
    if (old) stopLspClientTracked(old);
  }

  /** Synchronous initiation of the final stop (deactivate / subscription dispose). */
  function disposeLsp() {
    if (lspDisposed) return;
    lspDisposed = true;
    clearLspRestartTimer();
    clearLspStableTimer();
    lspGeneration += 1;
    const old = lspClient;
    lspClient = null;
    lspState = 'disabled';
    lspClearDiagnostics();
    // Contract: deactivate returns synchronously but the stop must already be
    // initiated; the client bounds shutdown (<=2s) + exit (<=1s) + kill itself.
    if (old) {
      try {
        const p = typeof old.stop === 'function' ? old.stop() : null;
        if (p && typeof p.then === 'function') p.then(() => {}, () => {});
      } catch (err) { logError('lsp dispose', err); }
    }
  }

  // ------------------------------------------------------- diagnostics bridge

  function toVscodeLspDiagnostic(raw) {
    if (!raw || typeof raw !== 'object') return null;
    const range = lspRangeToVscode(raw.range);
    if (!range) return null;
    const severityNames = ['Error', 'Warning', 'Information', 'Hint']; // LSP severity 1..4
    const severityName = typeof raw.severity === 'number' && raw.severity >= 1 && raw.severity <= 4
      ? severityNames[raw.severity - 1]
      : 'Error';
    const enumValues = vscode.DiagnosticSeverity || {};
    const severity = enumValues[severityName] !== undefined ? enumValues[severityName] : Math.max(0, (typeof raw.severity === 'number' ? raw.severity : 1) - 1);
    const message = raw.message === undefined || raw.message === null ? '' : String(raw.message);
    let diagnostic;
    try { diagnostic = new vscode.Diagnostic(range, message, severity); } catch (err) { logError('lsp diagnostic', err); return null; }
    if (raw.source !== undefined && raw.source !== null) diagnostic.source = String(raw.source);
    if (raw.code !== undefined && raw.code !== null) diagnostic.code = raw.code;
    // `data` is intentionally ignored (§8.3).
    return diagnostic;
  }

  function handleLspPublishDiagnostics(client, gen, params) {
    try {
      if (lspDisposed || client !== lspClient || gen !== lspGeneration || !lspSettings.enabled) return;
      if (!params || typeof params !== 'object' || typeof params.uri !== 'string' || params.uri.length === 0 || !Array.isArray(params.diagnostics)) {
        lspLog('warn', 'ignoring a malformed textDocument/publishDiagnostics notification');
        return;
      }
      const uri = params.uri;
      const open = openDocs.get(uri);
      if (open && typeof params.version === 'number' && Number.isFinite(params.version) && params.version < lspDocVersion(open)) {
        lspLog('info', 'dropping stale diagnostics for ' + uri + ' (server version ' + params.version + ' < document version ' + lspDocVersion(open) + ')');
        return;
      }
      const diagnostics = [];
      for (const raw of params.diagnostics) {
        const mapped = toVscodeLspDiagnostic(raw);
        if (mapped) diagnostics.push(mapped);
        else lspLog('warn', 'skipping a malformed diagnostic for ' + uri);
      }
      if (!open && diagnostics.length > 0) {
        // A closed (or never-opened) document must not get diagnostics
        // resurrected by a late publish; empty arrays are still allowed to
        // clear a stale entry.
        lspLog('info', 'ignoring diagnostics for a document that is not open: ' + uri);
        return;
      }
      let vscodeUri;
      try {
        if (!vscode.Uri || typeof vscode.Uri.parse !== 'function') throw new Error('vscode.Uri.parse is unavailable');
        vscodeUri = vscode.Uri.parse(uri);
      } catch (err) {
        lspLog('warn', 'cannot parse diagnostic uri ' + uri + ': ' + (err && err.message ? err.message : String(err)));
        return;
      }
      const collection = ensureLspCollection();
      if (collection) {
        try { collection.set(vscodeUri, diagnostics); } catch (err) { logError('lsp diagnostics.set', err); return; }
      }
      lspDiagCounts.set(uri, diagnostics.length);
      refreshStatusBar();
    } catch (err) {
      logError('handleLspDiagnostics', err);
    }
  }

  // -------------------------------------------------- LSP → VS Code mapping

  function isLspPositionLike(p) {
    return !!p && typeof p === 'object' &&
      typeof p.line === 'number' && Number.isFinite(p.line) && p.line >= 0 &&
      typeof p.character === 'number' && Number.isFinite(p.character) && p.character >= 0;
  }

  function lspRangeToVscode(range) {
    if (!range || typeof range !== 'object' || !isLspPositionLike(range.start) || !isLspPositionLike(range.end)) return null;
    try {
      return new vscode.Range(
        Math.floor(range.start.line), Math.floor(range.start.character),
        Math.floor(range.end.line), Math.floor(range.end.character)
      );
    } catch (_) { return null; }
  }

  function vscodePositionToLsp(position) {
    const line = position && typeof position.line === 'number' && Number.isFinite(position.line) && position.line >= 0 ? Math.floor(position.line) : 0;
    const character = position && typeof position.character === 'number' && Number.isFinite(position.character) && position.character >= 0 ? Math.floor(position.character) : 0;
    return { line, character };
  }

  // LSP kind numbers are 1-based; VS Code's enums are 0-based with the same
  // member names. Resolve through the enum NAME (never by blind subtraction).
  function lspCompletionKindToVscode(kind) {
    const kinds = vscode.CompletionItemKind || {};
    const name = LSP_COMPLETION_KIND_NAMES[kind];
    if (name && kinds[name] !== undefined) return kinds[name];
    return kinds.Text !== undefined ? kinds.Text : 0;
  }

  function lspSymbolKindToVscode(kind) {
    const kinds = vscode.SymbolKind || {};
    const name = LSP_SYMBOL_KIND_NAMES[kind];
    if (name && kinds[name] !== undefined) return kinds[name];
    return kinds.Variable !== undefined ? kinds.Variable : 0;
  }

  function lspDocumentationToVscode(documentation) {
    let value = null;
    if (documentation && typeof documentation === 'object' && typeof documentation.value === 'string') value = documentation.value;
    else if (typeof documentation === 'string') value = documentation;
    if (value === null) return undefined;
    return typeof vscode.MarkdownString === 'function' ? new vscode.MarkdownString(value) : value;
  }

  function mapLspCompletionItems(result) {
    if (!Array.isArray(result)) return [];
    const items = [];
    for (const raw of result) {
      if (!raw || typeof raw !== 'object') continue;
      try {
        const label = raw.label === undefined || raw.label === null ? '' : String(raw.label);
        const item = new vscode.CompletionItem(label, lspCompletionKindToVscode(raw.kind));
        if (raw.detail !== undefined && raw.detail !== null) item.detail = String(raw.detail);
        const documentation = lspDocumentationToVscode(raw.documentation);
        if (documentation !== undefined) item.documentation = documentation;
        if (typeof raw.insertText === 'string') {
          item.insertText = raw.insertTextFormat === 2 && typeof vscode.SnippetString === 'function'
            ? new vscode.SnippetString(raw.insertText)
            : raw.insertText;
        }
        if (typeof raw.sortText === 'string') item.sortText = raw.sortText;
        if (typeof raw.filterText === 'string') item.filterText = raw.filterText;
        // No `range` is set: replacement uses VS Code's default word range,
        // matching the legacy provider's behaviour (§8.3).
        items.push(item);
      } catch (err) { logError('lsp completionItem', err); }
    }
    return items;
  }

  function mapLspHover(result) {
    if (!result || typeof result !== 'object') return undefined;
    const contents = result.contents;
    const value = contents && typeof contents === 'object' && typeof contents.value === 'string'
      ? contents.value
      : (typeof contents === 'string' ? contents : null);
    if (value === null) return undefined;
    try {
      const markdown = typeof vscode.MarkdownString === 'function' ? new vscode.MarkdownString(value) : value;
      const range = lspRangeToVscode(result.range);
      return range ? new vscode.Hover(markdown, range) : new vscode.Hover(markdown);
    } catch (err) { logError('lsp hover', err); return undefined; }
  }

  function mapLspDefinition(result) {
    if (result === null || result === undefined) return undefined;
    const list = Array.isArray(result) ? result : [result];
    const out = [];
    for (const loc of list) {
      if (!loc || typeof loc !== 'object' || typeof loc.uri !== 'string') continue;
      const range = lspRangeToVscode(loc.range);
      if (!range) continue;
      try {
        if (!vscode.Uri || typeof vscode.Uri.parse !== 'function') continue;
        out.push(new vscode.Location(vscode.Uri.parse(loc.uri), range));
      } catch (err) { logError('lsp location', err); }
    }
    return out;
  }

  function mapLspDocumentSymbol(node) {
    if (!node || typeof node !== 'object') return null;
    const range = lspRangeToVscode(node.range);
    if (!range) return null;
    const selectionRange = lspRangeToVscode(node.selectionRange) || range;
    const name = node.name === undefined || node.name === null ? '' : String(node.name);
    const detail = node.detail === undefined || node.detail === null ? '' : String(node.detail);
    let symbol;
    try {
      symbol = new vscode.DocumentSymbol(name, detail, lspSymbolKindToVscode(node.kind), range, selectionRange);
    } catch (err) { logError('lsp documentSymbol', err); return null; }
    const children = Array.isArray(node.children) ? node.children : [];
    for (const child of children) {
      const mapped = mapLspDocumentSymbol(child);
      if (mapped) { try { symbol.children.push(mapped); } catch (err) { logError('lsp documentSymbol child', err); } }
    }
    return symbol;
  }

  function mapLspDocumentSymbols(result) {
    if (!Array.isArray(result)) return [];
    const out = [];
    for (const node of result) {
      const mapped = mapLspDocumentSymbol(node);
      if (mapped) out.push(mapped);
    }
    return out;
  }

  function mapLspFoldingRanges(result) {
    if (!Array.isArray(result)) return [];
    const out = [];
    const kinds = vscode.FoldingRangeKind || {};
    for (const raw of result) {
      if (!raw || typeof raw !== 'object') continue;
      if (typeof raw.startLine !== 'number' || !Number.isFinite(raw.startLine) || typeof raw.endLine !== 'number' || !Number.isFinite(raw.endLine)) continue;
      try {
        if (raw.kind === 'comment' && kinds.Comment !== undefined) out.push(new vscode.FoldingRange(raw.startLine, raw.endLine, kinds.Comment));
        else if (raw.kind === 'imports' && kinds.Imports !== undefined) out.push(new vscode.FoldingRange(raw.startLine, raw.endLine, kinds.Imports));
        else out.push(new vscode.FoldingRange(raw.startLine, raw.endLine));
      } catch (err) { logError('lsp foldingRange', err); }
    }
    return out;
  }

  // -------------------------------------------------------- feature requests

  function lspFeatureRequest(method, params, token) {
    const client = lspClient;
    if (!client || lspState !== 'ready') {
      const err = new Error('LSP server is not ready (state=' + lspState + ')');
      err.code = 'LSP_NOT_READY';
      return Promise.reject(err);
    }
    try {
      return Promise.resolve(client.request(method, params, token ? { token } : undefined));
    } catch (err) {
      return Promise.reject(err);
    }
  }

  function isLspCancellation(err) {
    return !!(err && (err.cancelled === true || err.code === -32800));
  }

  async function requestLspCompletion(document, position, token) {
    try {
      const result = await lspFeatureRequest('textDocument/completion', {
        textDocument: { uri: docKey(document) },
        position: vscodePositionToLsp(position)
      }, token);
      return mapLspCompletionItems(result);
    } catch (err) {
      if (!isLspCancellation(err)) logError('lsp completion', err);
      return [];
    }
  }

  async function requestLspHover(document, position, token) {
    try {
      const result = await lspFeatureRequest('textDocument/hover', {
        textDocument: { uri: docKey(document) },
        position: vscodePositionToLsp(position)
      }, token);
      return mapLspHover(result);
    } catch (err) {
      if (!isLspCancellation(err)) logError('lsp hover', err);
      return undefined;
    }
  }

  async function requestLspDefinition(document, position, token) {
    try {
      const result = await lspFeatureRequest('textDocument/definition', {
        textDocument: { uri: docKey(document) },
        position: vscodePositionToLsp(position)
      }, token);
      return mapLspDefinition(result);
    } catch (err) {
      if (!isLspCancellation(err)) logError('lsp definition', err);
      return undefined;
    }
  }

  async function requestLspDocumentSymbol(document, token) {
    try {
      const result = await lspFeatureRequest('textDocument/documentSymbol', {
        textDocument: { uri: docKey(document) }
      }, token);
      return mapLspDocumentSymbols(result);
    } catch (err) {
      if (!isLspCancellation(err)) logError('lsp documentSymbol', err);
      return [];
    }
  }

  async function requestLspFoldingRange(document, token) {
    try {
      const result = await lspFeatureRequest('textDocument/foldingRange', {
        textDocument: { uri: docKey(document) }
      }, token);
      return mapLspFoldingRanges(result);
    } catch (err) {
      if (!isLspCancellation(err)) logError('lsp foldingRange', err);
      return [];
    }
  }

  // ------------------------------------------- mode-aware provider wrappers
  // enabled=false → legacy provider (synchronous, exactly as before).
  // enabled=true, state failed → legacy provider as the local fallback.
  // enabled=true, anything else → LSP only; empty until ready, and local
  // activeService is never touched (C04/C05).

  const completionProvider = {
    provideCompletionItems(document, position, token) {
      try {
        if (!isJadeerDoc(document)) return [];
        if (!lspSettings.enabled || lspState === 'failed') return legacyCompletionProvider.provideCompletionItems(document, position);
        if (lspState !== 'ready') return [];
        return requestLspCompletion(document, position, token);
      } catch (err) { logError('completion', err); return []; }
    }
  };

  const hoverProvider = {
    provideHover(document, position, token) {
      try {
        if (!isJadeerDoc(document)) return null;
        if (!lspSettings.enabled || lspState === 'failed') return legacyHoverProvider.provideHover(document, position);
        if (lspState !== 'ready') return null;
        return requestLspHover(document, position, token);
      } catch (err) { logError('hover', err); return null; }
    }
  };

  const definitionProvider = {
    provideDefinition(document, position, token) {
      try {
        if (!isJadeerDoc(document)) return null;
        if (!lspSettings.enabled || lspState === 'failed') return legacyDefinitionProvider.provideDefinition(document, position);
        if (lspState !== 'ready') return null;
        return requestLspDefinition(document, position, token);
      } catch (err) { logError('definition', err); return null; }
    }
  };

  const documentSymbolProvider = {
    provideDocumentSymbols(document, token) {
      try {
        if (!isJadeerDoc(document)) return [];
        if (!lspSettings.enabled || lspState === 'failed') return legacyDocumentSymbolProvider.provideDocumentSymbols(document);
        if (lspState !== 'ready') return [];
        return requestLspDocumentSymbol(document, token);
      } catch (err) { logError('documentSymbols', err); return []; }
    }
  };

  const foldingProvider = {
    provideFoldingRanges(document, context, token) {
      try {
        if (!isJadeerDoc(document)) return [];
        if (!lspSettings.enabled || lspState === 'failed') return legacyFoldingProvider.provideFoldingRanges(document);
        if (lspState !== 'ready') return [];
        return requestLspFoldingRange(document, token);
      } catch (err) { logError('folding', err); return []; }
    }
  };

  function registerProvider(registerFnName, selector, provider, ...extra) {
    try {
      if (!vscode.languages || typeof vscode.languages[registerFnName] !== 'function') return;
      const disposable = vscode.languages[registerFnName](selector, provider, ...extra);
      if (disposable) subscriptions.push(disposable);
    } catch (err) {
      logError('register ' + registerFnName, err);
    }
  }

  registerProvider('registerCompletionItemProvider', JADEER_LANGUAGE, completionProvider, '.', '@');
  registerProvider('registerHoverProvider', JADEER_LANGUAGE, hoverProvider);
  registerProvider('registerDefinitionProvider', JADEER_LANGUAGE, definitionProvider);
  registerProvider('registerDocumentSymbolProvider', JADEER_LANGUAGE, documentSymbolProvider);
  registerProvider('registerFoldingRangeProvider', JADEER_LANGUAGE, foldingProvider);
  if (initialConfig.enableFormatting) {
    registerProvider('registerDocumentFormattingEditProvider', JADEER_LANGUAGE, formattingProvider);
    registerProvider('registerDocumentRangeFormattingEditProvider', JADEER_LANGUAGE, rangeFormattingProvider);
  }

  registerCommand('jadeer.toolkit.checkNow', commandCheckNow);
  registerCommand('jadeer.toolkit.showOutput', commandShowOutput);
  registerCommand('jadeer.toolkit.resetService', commandResetService);
  registerCommand('jadeer.lsp.restart', commandLspRestart);

  registerListener(vscode.workspace, 'onDidOpenTextDocument', handleOpen);
  registerListener(vscode.workspace, 'onDidChangeTextDocument', handleChange);
  registerListener(vscode.workspace, 'onDidSaveTextDocument', handleSave);
  registerListener(vscode.workspace, 'onDidCloseTextDocument', handleClose);
  registerListener(vscode.workspace, 'onDidChangeConfiguration', handleConfigurationChange);
  registerListener(vscode.window, 'onDidChangeActiveTextEditor', handleActiveEditorChange);

  // Cleanup hook for timers / in-flight controllers / the LSP client. VS Code
  // disposes context subscriptions on deactivate; activeSession.dispose()
  // calls the same idempotent function directly.
  function disposeAll() {
    if (disposed) return;
    disposed = true;
    // Initiate the LSP stop first (bounded by the client's own timers), so
    // deactivate synchronously starts shutdown → exit → kill fallback.
    try { disposeLsp(); } catch (err) { logError('disposeLsp', err); }
    for (const uri of Array.from(docStates.keys())) cancelUri(uri);
    docStates.clear();
    latestRunId.clear();
    openDocs.clear();
    syncedVersions.clear();
    try {
      if (activeService && activeService.diagnostics && typeof activeService.diagnostics.cancelAll === 'function') {
        activeService.diagnostics.cancelAll();
      }
    } catch (err) { logError('dispose.cancelAll', err); }
  }
  subscriptions.push({ dispose: disposeAll });

  // The single 'jadeer' collection is created eagerly: in legacy mode only
  // when diagnostics are enabled (unchanged); in LSP mode always, so publish/
  // clear paths are deterministic even if LSP diagnostics are switched off.
  if (lspSettings.enabled) ensureLspCollection();
  else if (initialConfig.enableDiagnostics) ensureCollection(initialConfig);

  // Adopt documents that are already open when the extension activates (the
  // onDidOpenTextDocument event may have fired before our listener existed).
  try {
    const existing = vscode.workspace && Array.isArray(vscode.workspace.textDocuments) ? vscode.workspace.textDocuments : [];
    for (const doc of existing) {
      if (!isJadeerDoc(doc)) continue;
      const uri = docKey(doc);
      if (openDocs.has(uri)) continue;
      openDocs.set(uri, doc);
      if (lspSettings.enabled) continue; // the LSP startup resync sends didOpen for all open docs
      syncDoc(doc, true);
      scheduleCheck(doc, true);
    }
  } catch (err) {
    logError('adoptOpenDocuments', err);
  }

  if (lspSettings.enabled) startLsp('activate');
  refreshStatusBar();
  return { subscriptions, dispose: disposeAll };
}

// -------------------------------------------------------------- activate/deactivate

let activeSession = null;

function createOutputLogger(vscode) {
  const ring = [];
  let channel = null;
  try {
    if (vscode.window && typeof vscode.window.createOutputChannel === 'function') {
      channel = vscode.window.createOutputChannel(OUTPUT_CHANNEL_NAME);
    }
  } catch (_) { channel = null; }

  function log(level, message) {
    const lvl = level === 'error' || level === 'warn' ? level : 'info';
    const text = '[' + new Date().toISOString() + '] [' + lvl.toUpperCase() + '] ' + (typeof message === 'string' ? message : String(message));
    ring.push(text);
    while (ring.length > MAX_RING_LINES) ring.shift();
    try {
      if (channel && typeof channel.appendLine === 'function') channel.appendLine(text);
      else if (lvl === 'error' && typeof console !== 'undefined' && console.error) console.error(text);
    } catch (_) { /* logging must never throw */ }
  }
  return { log, channel, ring };
}

/**
 * Extension entry point. Fully fail-soft: a missing/broken core only logs an
 * error and leaves the grammar/snippets (which do not depend on this file).
 */
function activate(context) {
  let vscode = null;
  try {
    vscode = require('vscode');
    const logger = createOutputLogger(vscode);
    let service;
    try {
      const core = require('./src/vscode/service');
      if (!core || typeof core.createToolkitService !== 'function') {
        throw new Error('src/vscode/service.js does not export createToolkitService');
      }
      service = core.createToolkitService({ log: logger.log });
    } catch (err) {
      logger.log('error', 'Jadeer Toolkit failed to load the analysis core (fail-soft; highlighting/snippets remain available): ' + (err && err.stack ? err.stack : String(err)));
      return undefined;
    }

    const env = {
      log: logger.log,
      getConfig: () => readSettings(vscode),
      getLspConfig: () => readLspSettings(vscode),
      showOutput: () => {
        try { if (logger.channel && typeof logger.channel.show === 'function') logger.channel.show(true); } catch (_) { /* ignore */ }
      },
      showInformationMessage: (message, ...items) => {
        try { return vscode.window.showInformationMessage(message, ...items); } catch (_) { return undefined; }
      },
      showErrorMessage: (message) => {
        try { return vscode.window.showErrorMessage(message); } catch (_) { return undefined; }
      },
      openSettings: () => {
        try { vscode.commands.executeCommand('workbench.action.openSettings', 'jadeer.toolkit.cliPath'); } catch (_) { /* ignore */ }
      },
      createService: () => {
        const core = require('./src/vscode/service');
        return core.createToolkitService({ log: logger.log });
      }
    };

    const result = createProviders(vscode, service, env);
    if (context && Array.isArray(context.subscriptions)) {
      for (const d of result.subscriptions) {
        if (d) context.subscriptions.push(d);
      }
      if (logger.channel) context.subscriptions.push(logger.channel);
      context.subscriptions.push({
        dispose() {
          try { service.dispose(); } catch (_) { /* ignore */ }
        }
      });
    }
    activeSession = {
      logger,
      channel: logger.channel,
      dispose() {
        try { if (result && typeof result.dispose === 'function') result.dispose(); } catch (_) { /* ignore */ }
        try { service.dispose(); } catch (_) { /* ignore */ }
        try { if (logger.channel && typeof logger.channel.dispose === 'function') logger.channel.dispose(); } catch (_) { /* ignore */ }
      }
    };
    logger.log('info', 'Jadeer Toolkit activated');
    return undefined;
  } catch (err) {
    try {
      if (vscode && vscode.window && typeof vscode.window.createOutputChannel === 'function') {
        const ch = vscode.window.createOutputChannel(OUTPUT_CHANNEL_NAME);
        if (ch && typeof ch.appendLine === 'function') ch.appendLine('[error] Jadeer Toolkit activation failed: ' + (err && err.stack ? err.stack : String(err)));
      }
    } catch (_) { /* ignore */ }
    try { if (typeof console !== 'undefined' && console.error) console.error('[Jadeer Toolkit] activation failed: ' + (err && err.stack ? err.stack : String(err))); } catch (_) { /* ignore */ }
    return undefined;
  }
}

function deactivate() {
  try {
    if (activeSession) {
      const session = activeSession;
      activeSession = null;
      session.dispose();
    }
  } catch (_) { /* never throw from deactivate */ }
}

module.exports = { activate, deactivate, createProviders };
