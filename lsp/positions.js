'use strict';

// Pure position/offset conversion helpers (UTF-16 code units) and native
// 1-based Unicode-scalar-column span → LSP 0-based UTF-16 range conversion.
// Contract: docs/JADEER_LSP_CONTRACT.md §5.
//
// All functions accept either a raw string or a document-like object with a
// string `text` property. Line tables are cached per document object.

const lineIndexCache = new WeakMap();

function textOf(input) {
  if (typeof input === 'string') return input;
  if (input && typeof input === 'object' && typeof input.text === 'string') return input.text;
  throw new TypeError('expected a string or a document with a string .text');
}

/**
 * Build the line table of §5.1:
 *  - lines split only at '\n' (U+000A);
 *  - lineStarts[i] is the UTF-16 offset of line i;
 *  - a '\r' immediately before '\n' belongs to the line terminator and is
 *    not part of the line content;
 *  - a trailing lone '\r' (no following '\n') is content.
 */
function buildLineIndex(text) {
  const starts = [0];
  for (let i = 0; i < text.length; i++) {
    if (text.charCodeAt(i) === 10) starts.push(i + 1);
  }
  const lineCount = starts.length;
  const contentLengths = new Array(lineCount);
  for (let i = 0; i < lineCount; i++) {
    let end = i + 1 < lineCount ? starts[i + 1] - 1 : text.length;
    if (i + 1 < lineCount && end > starts[i] && text.charCodeAt(end - 1) === 13) end -= 1;
    contentLengths[i] = end - starts[i];
  }
  return { text, lineStarts: starts, contentLengths, lineCount };
}

/** Return the cached line index for a document object / string. */
function getLineIndex(input) {
  let text;
  if (typeof input === 'string') {
    text = input;
    return buildLineIndex(text);
  }
  text = textOf(input);
  let idx = lineIndexCache.get(input);
  if (!idx || idx.text !== text) {
    idx = buildLineIndex(text);
    lineIndexCache.set(input, idx);
  }
  return idx;
}

function lineContentAt(input, line) {
  const idx = getLineIndex(input);
  const i = line < 0 ? 0 : line >= idx.lineCount ? idx.lineCount - 1 : line;
  const start = idx.lineStarts[i];
  return idx.text.slice(start, start + idx.contentLengths[i]);
}

/**
 * §5.2 positionToOffset(doc, {line, character}).
 * The request layer validates types before calling; this helper additionally
 * clamps defensively so out-of-range positions never throw.
 */
function positionToOffset(doc, position) {
  const idx = getLineIndex(doc);
  const pos = position && typeof position === 'object' ? position : {};
  let line = typeof pos.line === 'number' && Number.isFinite(pos.line) ? Math.floor(pos.line) : 0;
  let character = typeof pos.character === 'number' && Number.isFinite(pos.character) ? Math.floor(pos.character) : 0;
  if (line < 0) line = 0;
  if (line >= idx.lineCount) line = idx.lineCount - 1;
  if (character < 0) character = 0;
  const c = Math.min(character, idx.contentLengths[line]);
  return idx.lineStarts[line] + c;
}

/**
 * §5.2 offsetToPosition(doc, offset). `offset` may be any integer; it is
 * clamped to [0, text.length]. The returned character never points into a
 * line terminator.
 */
function offsetToPosition(doc, offset) {
  const idx = getLineIndex(doc);
  let o = typeof offset === 'number' && Number.isFinite(offset) ? Math.floor(offset) : 0;
  if (o < 0) o = 0;
  if (o > idx.text.length) o = idx.text.length;
  // Largest i with lineStarts[i] <= o.
  let lo = 0;
  let hi = idx.lineCount - 1;
  while (lo < hi) {
    const mid = (lo + hi + 1) >> 1;
    if (idx.lineStarts[mid] <= o) lo = mid;
    else hi = mid - 1;
  }
  const line = lo;
  const character = Math.min(o - idx.lineStarts[line], idx.contentLengths[line]);
  return { line, character };
}

/**
 * §5.3 scalarColumnToUtf16(lineContent, column1): native columns are 1-based
 * counts of Unicode scalars; the result is the UTF-16 code-unit length of
 * the first (column1 - 1) scalars, clamped to the line.
 */
function scalarColumnToUtf16(lineContent, column1) {
  if (typeof lineContent !== 'string') lineContent = String(lineContent === undefined || lineContent === null ? '' : lineContent);
  if (typeof column1 !== 'number' || !Number.isFinite(column1) || column1 <= 1) return 0;
  let units = 0;
  let k = 1;
  for (const cp of lineContent) {
    if (k >= column1) break;
    units += cp.length;
    k += 1;
  }
  return units;
}

function clampInt(value, lo, hi, fallback) {
  if (typeof value !== 'number' || !Number.isFinite(value)) value = fallback;
  const n = Math.floor(value);
  if (n < lo) return lo;
  if (n > hi) return hi;
  return n;
}

/**
 * §5.3 nativeSpanToRange(text, span): 1-based scalar columns → 0-based
 * UTF-16 LSP range, half-open. Out-of-range values are clamped; reversed
 * spans collapse to zero width at the start.
 */
function nativeSpanToRange(text, span) {
  const idx = getLineIndex(text);
  const lineCount = idx.lineCount;
  const s = span && typeof span === 'object' ? span : {};
  let sLine = clampInt(s.startLine, 1, lineCount, 1);
  let eLine = clampInt(s.endLine, 1, lineCount, 1);
  const sCol = typeof s.startColumn === 'number' && Number.isFinite(s.startColumn) ? s.startColumn : 1;
  const eCol = typeof s.endColumn === 'number' && Number.isFinite(s.endColumn) ? s.endColumn : 1;
  const lineText = (line1) => idx.text.slice(idx.lineStarts[line1 - 1], idx.lineStarts[line1 - 1] + idx.contentLengths[line1 - 1]);
  let sChar = scalarColumnToUtf16(lineText(sLine), sCol);
  let eChar = scalarColumnToUtf16(lineText(eLine), eCol);
  if (sLine > eLine || (sLine === eLine && sChar > eChar)) {
    eLine = sLine;
    eChar = sChar;
  }
  return {
    start: { line: sLine - 1, character: sChar },
    end: { line: eLine - 1, character: eChar }
  };
}

/**
 * §6.4 fallback range for a diagnostic without `span`: 0:0–0:1 when the first
 * line has at least one UTF-16 unit of content, otherwise 0:0–0:0.
 */
function fallbackRange(text) {
  const idx = getLineIndex(text);
  const end = idx.contentLengths[0] >= 1 ? 1 : 0;
  return { start: { line: 0, character: 0 }, end: { line: 0, character: end } };
}

/** Number of lines in `text` (§5.1). */
function lineCount(text) {
  return getLineIndex(text).lineCount;
}

/** UTF-16 length of the content of line `line` (0-based, clamped). */
function lineContentLength(text, line) {
  const idx = getLineIndex(text);
  const i = typeof line === 'number' && Number.isFinite(line) ? Math.floor(line) : 0;
  const clamped = i < 0 ? 0 : i >= idx.lineCount ? idx.lineCount - 1 : i;
  return idx.contentLengths[clamped];
}

module.exports = {
  buildLineIndex,
  getLineIndex,
  textOf,
  lineContentAt,
  lineContentLength,
  lineCount,
  positionToOffset,
  offsetToPosition,
  scalarColumnToUtf16,
  nativeSpanToRange,
  fallbackRange
};
