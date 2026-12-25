'use strict';

// LSP language-feature handlers: textDocument/completion, hover, definition,
// documentSymbol, foldingRange. Contract: docs/JADEER_LSP_CONTRACT.md §3.2, §7.
//
// Everything analysis-related goes through the shared pure-JS core facade
// `createToolkitService()` (D2: reuse in place, never copy). This module only
// maps core results into LSP shapes (§7.2–§7.6), converts UTF-16 offsets to
// LSP positions (§5.2/§5.4) and keeps its mirror documents in sync with the
// server's document store. No CLI spawn, no disk access, no network, no
// scanner/symbol logic duplicated here.
//
// Frozen t2 → t3 interface (server.js):
//   completion(params, ctx)     → CompletionItem[]
//   hover(params, ctx)          → Hover | null
//   definition(params, ctx)     → Location[] | null
//   documentSymbol(params, ctx) → DocumentSymbol[]
//   foldingRange(params, ctx)   → FoldingRange[]
//   ctx = { getDocument(uri), getMaxDocumentChars(), log(level, message) }
// The server validates params/state/cancellation, enforces maxDocumentChars
// for open jadeer documents, awaits sync or Promise results and maps thrown
// errors to JSON-RPC -32603. Additional optional exports:
//   onDocumentClosed(uri) — drop the mirror entry when a document closes.
//   dispose()             — drop all mirrors and dispose the core service.

const { createToolkitService } = require('../src/vscode/service');
const positions = require('./positions');

// §7.2 completion kind table (LSP CompletionItemKind values, frozen).
const COMPLETION_KIND = Object.freeze({
  keyword: 14,
  type: 25,
  class: 7,
  trait: 8,
  interface: 8,
  enum: 13,
  function: 3,
  method: 2,
  field: 5,
  property: 10,
  variable: 6,
  const: 21,
  annotation: 10
});
const COMPLETION_KIND_DEFAULT = 1; // Text

// §7.5 document-symbol kind table (LSP SymbolKind values, frozen).
const SYMBOL_KIND = Object.freeze({
  function: 12,
  class: 5,
  trait: 11,
  interface: 11,
  enum: 10,
  enumMember: 22,
  method: 6,
  field: 7,
  property: 7,
  const: 14,
  variable: 13,
  signal: 24
});
const SYMBOL_KIND_DEFAULT = 13; // Variable

// §7.6 folding kinds; anything else (including null) omits `kind`.
const FOLDING_KINDS = Object.freeze({ comment: 'comment', imports: 'imports' });

// One shared core-service instance per server process. The log target is the
// ctx of the most recent request; the facade is fail-soft so a missing logger
// is harmless.
let service = null;
let activeLog = null;

// uri → { version, text } of the last document pushed into `service`, so
// repeated requests on the same buffer skip the redundant re-analysis
// (§7.1: setDocument is idempotent; skipping by version+text is safe because
// the store record itself is compared, not trusted).
const synced = new Map();

function log(level, message) {
  const fn = activeLog;
  if (typeof fn === 'function') {
    try { fn(level, typeof message === 'string' ? message : String(message)); } catch (_) { /* never break a request */ }
  }
}

function ensureService() {
  if (!service) service = createToolkitService({ log });
  return service;
}

function isPlainObject(v) {
  return v !== null && typeof v === 'object' && !Array.isArray(v);
}

function hasOwn(obj, key) {
  return Object.prototype.hasOwnProperty.call(obj, key);
}

function kindFromTable(table, fallback, key) {
  if (typeof key === 'string' && hasOwn(table, key)) return table[key];
  return fallback;
}

/**
 * Shared request preamble (§7.1): resolve the document, enforce the size
 * limit again (the server already does; this also protects direct calls) and
 * mirror the exact buffer snapshot into the shared core service.
 * Returns the document snapshot or null (caller answers with the empty shape).
 */
function prepare(params, ctx, featureName) {
  const uri = params && isPlainObject(params.textDocument) && typeof params.textDocument.uri === 'string'
    ? params.textDocument.uri
    : null;
  if (uri === null || typeof ctx !== 'object' || ctx === null || typeof ctx.getDocument !== 'function') return null;
  const doc = ctx.getDocument(uri);
  if (!doc || typeof doc.text !== 'string') return null;
  const maxChars = typeof ctx.getMaxDocumentChars === 'function' ? ctx.getMaxDocumentChars() : Infinity;
  if (typeof maxChars === 'number' && Number.isFinite(maxChars) && doc.text.length > maxChars) return null;
  if (typeof ctx.log === 'function') activeLog = ctx.log;

  const svc = ensureService();
  const prev = synced.get(doc.uri);
  if (!prev || prev.version !== doc.version || prev.text !== doc.text) {
    svc.setDocument({ uri: doc.uri, text: doc.text, version: doc.version });
    synced.set(doc.uri, { version: doc.version, text: doc.text });
  }
  return { uri: doc.uri, text: doc.text, version: doc.version, featureName };
}

// ---------------------------------------------------------------- completion

/** §7.2 candidate → CompletionItem. Fail-soft per item. */
function toCompletionItem(candidate) {
  const c = isPlainObject(candidate) ? candidate : {};
  const label = c.label === undefined || c.label === null ? '' : String(c.label);
  const item = {
    label,
    kind: kindFromTable(COMPLETION_KIND, COMPLETION_KIND_DEFAULT, c.kind)
  };
  if (typeof c.detail === 'string' && c.detail !== '') item.detail = c.detail;
  if (typeof c.documentation === 'string' && c.documentation !== '') {
    item.documentation = { kind: 'markdown', value: c.documentation };
  }
  if (typeof c.insertText === 'string') {
    item.insertText = c.insertText;
    item.insertTextFormat = 2; // Snippet: core insert texts contain ${1:…}
  }
  const sortGroup = c.sortGroup === undefined || c.sortGroup === null ? '' : String(c.sortGroup);
  item.sortText = sortGroup + '_' + label;
  item.filterText = label;
  return item;
}

function completion(params, ctx) {
  const prep = prepare(params, ctx, 'completion');
  if (!prep) return [];
  const svc = ensureService();
  const offset = positions.positionToOffset(prep, params.position);
  const candidates = svc.completions({ uri: prep.uri, offset });
  if (!Array.isArray(candidates)) return [];
  const items = [];
  for (const candidate of candidates) items.push(toCompletionItem(candidate));
  return items;
}

// -------------------------------------------------------------------- hover

function isRangeLike(range) {
  return isPlainObject(range) &&
    typeof range.start === 'number' && Number.isFinite(range.start) &&
    typeof range.end === 'number' && Number.isFinite(range.end);
}

/** §7.3 → Hover | null (MarkdownContents + UTF-16 range). */
function hover(params, ctx) {
  const prep = prepare(params, ctx, 'hover');
  if (!prep) return null;
  const svc = ensureService();
  const offset = positions.positionToOffset(prep, params.position);
  const info = svc.hover({ uri: prep.uri, offset });
  if (!isPlainObject(info) || typeof info.markdown !== 'string' || !isRangeLike(info.range)) return null;
  return {
    contents: { kind: 'markdown', value: info.markdown },
    range: {
      start: positions.offsetToPosition(prep, info.range.start),
      end: positions.offsetToPosition(prep, info.range.end)
    }
  };
}

// --------------------------------------------------------------- definition

/** §7.4 → Location[] | null; single-file: always the triggering document. */
function definition(params, ctx) {
  const prep = prepare(params, ctx, 'definition');
  if (!prep) return null;
  const svc = ensureService();
  const offset = positions.positionToOffset(prep, params.position);
  const target = svc.definition({ uri: prep.uri, offset });
  const symbol = isPlainObject(target) ? target.symbol : null;
  if (!isPlainObject(symbol) || !isRangeLike(symbol.nameRange)) return null;
  return [
    {
      uri: prep.uri,
      range: {
        start: positions.offsetToPosition(prep, symbol.nameRange.start),
        end: positions.offsetToPosition(prep, symbol.nameRange.end)
      }
    }
  ];
}

// ----------------------------------------------------------- documentSymbol

function posLess(a, b) {
  return a.line < b.line || (a.line === b.line && a.character < b.character);
}

function posMin(a, b) { return posLess(a, b) ? a : b; }
function posMax(a, b) { return posLess(a, b) ? b : a; }

/**
 * Core descriptors use {startLine, startCharacter, endLine, endCharacter}
 * (0-based UTF-16, already \r-free). Sanitize into an LSP Range, clamping
 * characters to the current line content (§5.4).
 */
function toRangeNumbers(descriptor, lineCount, contentLengthOf) {
  const d = isPlainObject(descriptor) ? descriptor : {};
  let line = typeof d.startLine === 'number' && Number.isFinite(d.startLine) ? Math.floor(d.startLine) : 0;
  if (line < 0) line = 0;
  if (line >= lineCount) line = lineCount - 1;
  if (line < 0) line = 0; // empty text still has one line
  let startChar = typeof d.startCharacter === 'number' && Number.isFinite(d.startCharacter) ? Math.floor(d.startCharacter) : 0;
  if (startChar < 0) startChar = 0;
  if (startChar > contentLengthOf(line)) startChar = contentLengthOf(line);
  let endLine = typeof d.endLine === 'number' && Number.isFinite(d.endLine) ? Math.floor(d.endLine) : line;
  if (endLine < 0) endLine = 0;
  if (endLine >= lineCount) endLine = lineCount - 1;
  if (endLine < line) endLine = line;
  let endChar = typeof d.endCharacter === 'number' && Number.isFinite(d.endCharacter) ? Math.floor(d.endCharacter) : 0;
  if (endChar < 0) endChar = 0;
  if (endChar > contentLengthOf(endLine)) endChar = contentLengthOf(endLine);
  return {
    start: { line, character: startChar },
    end: { line: endLine, character: endChar }
  };
}

/** Recursive §7.5 conversion; selectionRange is clamped inside range. */
function toDocumentSymbolNode(node, lineCount, contentLengthOf) {
  const n = isPlainObject(node) ? node : {};
  const name = n.name === undefined || n.name === null ? '' : String(n.name);
  const kind = kindFromTable(SYMBOL_KIND, SYMBOL_KIND_DEFAULT, n.kind);
  const range = toRangeNumbers(n.range, lineCount, contentLengthOf);
  let selectionRange = toRangeNumbers(n.selectionRange, lineCount, contentLengthOf);
  selectionRange.start = posMax(range.start, selectionRange.start);
  selectionRange.end = posMin(range.end, selectionRange.end);
  if (posLess(selectionRange.end, selectionRange.start)) selectionRange.end = selectionRange.start;
  const childrenSrc = Array.isArray(n.children) ? n.children : [];
  const children = [];
  for (const child of childrenSrc) children.push(toDocumentSymbolNode(child, lineCount, contentLengthOf));
  return { name, kind, range, selectionRange, children };
}

function documentSymbol(params, ctx) {
  const prep = prepare(params, ctx, 'documentSymbol');
  if (!prep) return [];
  const svc = ensureService();
  const tree = svc.documentSymbols({ uri: prep.uri });
  if (!Array.isArray(tree)) return [];
  const idx = positions.getLineIndex(prep);
  const lineCount = idx.lineCount;
  const contentLengthOf = (line) => idx.contentLengths[line];
  const out = [];
  for (const node of tree) out.push(toDocumentSymbolNode(node, lineCount, contentLengthOf));
  return out;
}

// ------------------------------------------------------------- foldingRange

/** §7.6 → FoldingRange[]; startLine < endLine required, invalid items skipped. */
function foldingRange(params, ctx) {
  const prep = prepare(params, ctx, 'foldingRange');
  if (!prep) return [];
  const svc = ensureService();
  const ranges = svc.foldingRanges({ uri: prep.uri });
  if (!Array.isArray(ranges)) return [];
  const out = [];
  for (const r of ranges) {
    if (!isPlainObject(r)) continue;
    if (typeof r.startLine !== 'number' || !Number.isFinite(r.startLine)) continue;
    if (typeof r.endLine !== 'number' || !Number.isFinite(r.endLine)) continue;
    const startLine = Math.floor(r.startLine);
    const endLine = Math.floor(r.endLine);
    if (endLine <= startLine) continue;
    const item = { startLine, endLine };
    const kind = typeof r.kind === 'string' && hasOwn(FOLDING_KINDS, r.kind) ? FOLDING_KINDS[r.kind] : null;
    if (kind !== null) item.kind = kind;
    out.push(item);
  }
  return out;
}

// ----------------------------------------------------------- lifecycle hooks

/** didClose support (§2.2): drop the mirror so closed buffers free memory. */
function onDocumentClosed(uri) {
  if (typeof uri !== 'string' || uri.length === 0) return;
  synced.delete(uri);
  if (service) service.removeDocument({ uri });
}

/** Server shutdown/exit: clear mirrors and dispose the shared service. */
function dispose() {
  synced.clear();
  if (service) {
    try { service.dispose(); } catch (_) { /* fail-soft */ }
    service = null;
  }
  activeLog = null;
}

module.exports = {
  completion,
  hover,
  definition,
  documentSymbol,
  foldingRange,
  onDocumentClosed,
  dispose
};
