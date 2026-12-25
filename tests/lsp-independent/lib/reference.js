'use strict';

// Independent reference implementations written from docs/JADEER_LSP_CONTRACT.md
// §5 and §7. These are used to derive expected values for the real server's
// answers: the shared analysis core (src/vscode/service.js) supplies raw
// candidate data, and this file re-implements the LSP mapping/position rules
// from the contract text without importing any lsp/* mapping helper.

// ---------------------------------------------------------------- positions

function lineTable(text) {
  const starts = [0];
  for (let i = 0; i < text.length; i++) if (text.charCodeAt(i) === 10) starts.push(i + 1);
  const lens = [];
  for (let i = 0; i < starts.length; i++) {
    let end = i + 1 < starts.length ? starts[i + 1] - 1 : text.length;
    if (i + 1 < starts.length && end > starts[i] && text.charCodeAt(end - 1) === 13) end -= 1;
    lens.push(end - starts[i]);
  }
  return { starts, lens, count: starts.length };
}

function lineContent(text, line) {
  const t = lineTable(text);
  const i = Math.max(0, Math.min(t.count - 1, line));
  return text.slice(t.starts[i], t.starts[i] + t.lens[i]);
}

function positionToOffset(text, position) {
  const t = lineTable(text);
  let line = Number.isFinite(position.line) ? Math.floor(position.line) : 0;
  line = Math.max(0, Math.min(t.count - 1, line));
  let ch = Number.isFinite(position.character) ? Math.floor(position.character) : 0;
  ch = Math.max(0, Math.min(t.lens[line], ch));
  return t.starts[line] + ch;
}

function offsetToPosition(text, offset) {
  const t = lineTable(text);
  let o = Number.isFinite(offset) ? Math.floor(offset) : 0;
  o = Math.max(0, Math.min(text.length, o));
  let line = 0;
  for (let i = 0; i < t.count; i++) if (t.starts[i] <= o) line = i;
  return { line, character: Math.min(o - t.starts[line], t.lens[line]) };
}

function scalarColumnToUtf16(line, column1) {
  if (!(column1 > 1)) return 0;
  let scalars = 0;
  let units = 0;
  for (const cp of line) {
    if (scalars >= column1 - 1) break;
    scalars += 1;
    units += cp.length;
  }
  return units;
}

function nativeSpanToRange(text, span) {
  const t = lineTable(text);
  const clampLine = (v) => Math.max(1, Math.min(t.count, Math.floor(Number.isFinite(v) ? v : 1)));
  let sl = clampLine(span.startLine);
  let el = clampLine(span.endLine);
  const lineAt = (l) => text.slice(t.starts[l - 1], t.starts[l - 1] + t.lens[l - 1]);
  let sc = scalarColumnToUtf16(lineAt(sl), Number.isFinite(span.startColumn) ? span.startColumn : 1);
  let ec = scalarColumnToUtf16(lineAt(el), Number.isFinite(span.endColumn) ? span.endColumn : 1);
  if (sl > el || (sl === el && sc > ec)) { el = sl; ec = sc; }
  return { start: { line: sl - 1, character: sc }, end: { line: el - 1, character: ec } };
}

function fallbackRange(text) {
  const t = lineTable(text);
  return { start: { line: 0, character: 0 }, end: { line: 0, character: t.lens[0] >= 1 ? 1 : 0 } };
}

// ------------------------------------------------------------------ LSP maps

const COMPLETION_KIND = {
  keyword: 14, type: 25, class: 7, trait: 8, interface: 8, enum: 13, function: 3,
  method: 2, field: 5, property: 10, variable: 6, const: 21, annotation: 10
};

const SYMBOL_KIND = {
  function: 12, class: 5, trait: 11, interface: 11, enum: 10, enumMember: 22,
  method: 6, field: 7, property: 7, const: 14, variable: 13, signal: 24
};

function completionItem(c) {
  const item = {
    label: c.label === undefined || c.label === null ? '' : String(c.label),
    kind: Object.prototype.hasOwnProperty.call(COMPLETION_KIND, c.kind) ? COMPLETION_KIND[c.kind] : 1
  };
  if (typeof c.detail === 'string' && c.detail.length > 0) item.detail = c.detail;
  if (typeof c.documentation === 'string' && c.documentation.length > 0) item.documentation = { kind: 'markdown', value: c.documentation };
  if (typeof c.insertText === 'string') { item.insertText = c.insertText; item.insertTextFormat = 2; }
  item.sortText = (c.sortGroup === undefined || c.sortGroup === null ? '' : String(c.sortGroup)) + '_' + item.label;
  item.filterText = item.label;
  return item;
}

function completionItems(candidates) {
  return (Array.isArray(candidates) ? candidates : []).map(completionItem);
}

function hover(text, info) {
  if (!info || typeof info.markdown !== 'string' || !info.range) return null;
  return {
    contents: { kind: 'markdown', value: info.markdown },
    range: { start: offsetToPosition(text, info.range.start), end: offsetToPosition(text, info.range.end) }
  };
}

function definition(text, uri, target) {
  if (!target || !target.symbol || !target.symbol.nameRange) return null;
  return [{ uri, range: { start: offsetToPosition(text, target.symbol.nameRange.start), end: offsetToPosition(text, target.symbol.nameRange.end) } }];
}

function clampPosToText(pos, text, table) {
  const line = Math.max(0, Math.min(table.count - 1, Number.isFinite(pos.line) ? Math.floor(pos.line) : 0));
  const character = Math.max(0, Math.min(table.lens[line], Number.isFinite(pos.character) ? Math.floor(pos.character) : 0));
  return { line, character };
}

function cmp(a, b) { return a.line - b.line || a.character - b.character; }

function documentSymbolNode(node, table) {
  const clean = (r) => {
    const start = clampPosToText({ line: r.startLine, character: r.startCharacter }, '', table);
    const end = clampPosToText({ line: r.endLine, character: r.endCharacter }, '', table);
    if (cmp(end, start) < 0) return { start, end: start };
    return { start, end };
  };
  const range = clean(node.range);
  let selection = clean(node.selectionRange);
  if (cmp(selection.start, range.start) < 0) selection.start = Object.assign({}, range.start);
  if (cmp(selection.end, range.end) > 0) selection.end = Object.assign({}, range.end);
  if (cmp(selection.end, selection.start) < 0) selection.end = Object.assign({}, selection.start);
  return {
    name: node.name === undefined || node.name === null ? '' : String(node.name),
    kind: Object.prototype.hasOwnProperty.call(SYMBOL_KIND, node.kind) ? SYMBOL_KIND[node.kind] : 13,
    range,
    selectionRange: selection,
    children: (Array.isArray(node.children) ? node.children : []).map((c) => documentSymbolNode(c, table))
  };
}

function documentSymbols(text, tree) {
  const table = lineTable(text);
  return (Array.isArray(tree) ? tree : []).map((n) => documentSymbolNode(n, table));
}

function foldingRanges(coreRanges) {
  const out = [];
  for (const r of Array.isArray(coreRanges) ? coreRanges : []) {
    if (!r || typeof r.startLine !== 'number' || typeof r.endLine !== 'number') continue;
    const startLine = Math.floor(r.startLine);
    const endLine = Math.floor(r.endLine);
    if (endLine <= startLine) continue;
    const item = { startLine, endLine };
    if (r.kind === 'comment') item.kind = 'comment';
    else if (r.kind === 'imports') item.kind = 'imports';
    out.push(item);
  }
  return out;
}

const SEVERITY = { error: 1, warning: 2, note: 3 };

/** §6.4 mapping for a diagnostic already known to belong to the trigger doc. */
function diagnostic(text, d) {
  return {
    range: d.span ? nativeSpanToRange(text, d.span) : fallbackRange(text),
    severity: SEVERITY[d.severity],
    code: d.code,
    source: 'jadeer-cli',
    message: d.message,
    data: { phase: d.phase, module: d.module }
  };
}

module.exports = {
  lineTable,
  lineContent,
  positionToOffset,
  offsetToPosition,
  scalarColumnToUtf16,
  nativeSpanToRange,
  fallbackRange,
  COMPLETION_KIND,
  SYMBOL_KIND,
  completionItem,
  completionItems,
  hover,
  definition,
  documentSymbols,
  foldingRanges,
  SEVERITY,
  diagnostic
};
