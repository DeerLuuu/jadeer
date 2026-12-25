'use strict';

// Line-level folding ranges (indent blocks, comment blocks, multiline strings,
// import groups). Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.9.

const { scan } = require('./scanner');

const MAX_FOLDING_RANGES = 5000;

function indentColumns(line) {
  let cols = 0;
  for (let k = 0; k < line.length; k++) {
    const ch = line.charAt(k);
    if (ch === ' ') cols += 1;
    else if (ch === '\t') cols += 4;
    else break;
  }
  return cols;
}

function getFoldingRanges(source, scanResult, options) {
  if (typeof source !== 'string') {
    throw new TypeError('getFoldingRanges(source, scanResult, options): source must be a string');
  }
  const opts = options === undefined || options === null ? {} : options;
  if (typeof opts !== 'object') {
    throw new TypeError('getFoldingRanges(source, scanResult, options): options must be an object');
  }
  let maxRanges = MAX_FOLDING_RANGES;
  if (opts.maxRanges !== undefined && opts.maxRanges !== null) {
    if (typeof opts.maxRanges !== 'number' || !Number.isFinite(opts.maxRanges)) {
      throw new TypeError('getFoldingRanges: options.maxRanges must be a finite number');
    }
    maxRanges = Math.max(0, Math.floor(opts.maxRanges));
  }
  if (maxRanges === 0) return [];

  let scanRes = scanResult;
  if (!scanRes || !scanRes.mask || typeof scanRes.mask.length !== 'number' || !Array.isArray(scanRes.tokens)) {
    scanRes = scan(source);
  }

  const rawLines = source.split('\n');
  const lineCount = rawLines.length;
  const lineStarts = new Array(lineCount);
  {
    let off = 0;
    for (let k = 0; k < lineCount; k++) {
      lineStarts[k] = off;
      off += rawLines[k].length + 1;
    }
  }
  const contents = rawLines.map((l) => (l.length > 0 && l.charCodeAt(l.length - 1) === 13 ? l.slice(0, -1) : l));

  // Per-line comment-only / import-line flags.
  const commentLine = new Uint8Array(lineCount);
  for (const tok of scanRes.tokens) {
    if (!tok) continue;
    if (tok.type !== 'comment' && tok.type !== 'doc-comment') continue;
    const li = tok.line;
    if (li < 0 || li >= lineCount) continue;
    const before = contents[li].slice(0, Math.max(0, tok.start - lineStarts[li]));
    if (before.trim() === '') commentLine[li] = 1;
  }
  const importLine = new Uint8Array(lineCount);
  const IMPORT_RE = /^(?:from\s+\S+\s+import\b|import\b)/;
  for (let li = 0; li < lineCount; li++) {
    const content = contents[li];
    const trimmed = content.trim();
    if (trimmed === '') continue;
    const firstNonWs = content.length - content.trimStart().length;
    const abs = lineStarts[li] + firstNonWs;
    if (abs >= scanRes.mask.length || scanRes.mask[abs] !== 1) continue; // comment/string
    if (IMPORT_RE.test(trimmed)) importLine[li] = 1;
  }

  const ranges = [];

  // 1) Indentation blocks.
  {
    const stack = []; // { baseIndent, startLine }
    let prevLine = -1;
    let prevIndent = -1;
    for (let li = 0; li < lineCount; li++) {
      const content = contents[li];
      if (content.trim() === '') continue;
      const indent = indentColumns(content);
      while (stack.length > 0 && indent <= stack[stack.length - 1].baseIndent) {
        const r = stack.pop();
        if (prevLine > r.startLine) ranges.push({ startLine: r.startLine, endLine: prevLine, kind: null });
      }
      if (prevLine >= 0 && indent > prevIndent) {
        stack.push({ baseIndent: prevIndent, startLine: prevLine });
      }
      prevLine = li;
      prevIndent = indent;
    }
    while (stack.length > 0) {
      const r = stack.pop();
      if (prevLine > r.startLine) ranges.push({ startLine: r.startLine, endLine: prevLine, kind: null });
    }
  }

  // 2) Comment blocks: >= 2 consecutive comment/doc-comment-only lines.
  {
    let li = 0;
    while (li < lineCount) {
      if (!commentLine[li]) { li += 1; continue; }
      const start = li;
      while (li + 1 < lineCount && commentLine[li + 1]) li += 1;
      if (li > start) ranges.push({ startLine: start, endLine: li, kind: 'comment' });
      li += 1;
    }
  }

  // 3) Multiline triple-quoted strings.
  function lineForOffset(offset) {
    let lo = 0;
    let hi = lineCount - 1;
    let ans = 0;
    while (lo <= hi) {
      const mid = (lo + hi) >> 1;
      if (lineStarts[mid] <= offset) { ans = mid; lo = mid + 1; } else hi = mid - 1;
    }
    return ans;
  }
  for (const tok of scanRes.tokens) {
    if (!tok || tok.type !== 'string') continue;
    if (!(tok.text && (tok.text.startsWith('"""') || tok.text.startsWith("'''")))) continue;
    if (tok.end <= tok.start) continue;
    const startLine = lineForOffset(tok.start);
    const endLine = lineForOffset(Math.min(tok.end - 1, Math.max(0, source.length - 1)));
    if (endLine > startLine) ranges.push({ startLine, endLine, kind: null });
  }

  // 4) Import groups: >= 2 consecutive import lines.
  {
    let li = 0;
    while (li < lineCount) {
      if (!importLine[li]) { li += 1; continue; }
      const start = li;
      while (li + 1 < lineCount && importLine[li + 1]) li += 1;
      if (li > start) ranges.push({ startLine: start, endLine: li, kind: 'imports' });
      li += 1;
    }
  }

  // 5) Dedupe by startLine (union), sort, truncate.
  const byStart = new Map();
  for (const r of ranges) {
    if (!r || r.endLine <= r.startLine) continue;
    const existing = byStart.get(r.startLine);
    if (!existing) {
      byStart.set(r.startLine, { startLine: r.startLine, endLine: r.endLine, kind: r.kind });
    } else {
      if (r.endLine > existing.endLine) existing.endLine = r.endLine;
      if (r.kind === 'comment' || (r.kind === 'imports' && existing.kind !== 'comment')) {
        if (existing.kind !== 'comment') existing.kind = r.kind;
      }
    }
  }
  const merged = Array.from(byStart.values()).sort((a, b) => (a.startLine - b.startLine) || (b.endLine - a.endLine));
  return merged.slice(0, maxRanges);
}

module.exports = { getFoldingRanges, MAX_FOLDING_RANGES };
