'use strict';

// Safe formatter: ONLY the three contract operations
//   1) trim trailing whitespace  2) normalize leading tabs  3) final newline
// No re-indentation, no operator spacing, no parser-dependent rewriting.
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.10.

const { scan } = require('./scanner');

function normalizeOptions(options) {
  if (options !== undefined && options !== null && typeof options !== 'object') {
    throw new TypeError('format options must be an object');
  }
  const opts = options || {};
  let tabSize = 4;
  if (opts.tabSize !== undefined && opts.tabSize !== null) {
    if (typeof opts.tabSize === 'number' && Number.isFinite(opts.tabSize)) {
      tabSize = Math.min(32, Math.max(1, Math.floor(opts.tabSize)));
    }
  }
  return {
    tabSize,
    normalizeTabs: opts.normalizeTabs !== false,
    trimTrailingWhitespace: opts.trimTrailingWhitespace !== false,
    ensureFinalNewline: opts.ensureFinalNewline !== false
  };
}

function splitLineRecords(source) {
  const records = [];
  let pos = 0;
  for (;;) {
    const nl = source.indexOf('\n', pos);
    if (nl === -1) {
      records.push({ start: pos, contentEnd: source.length, end: source.length, terminator: '' });
      break;
    }
    let contentEnd = nl;
    if (contentEnd > pos && source.charCodeAt(contentEnd - 1) === 13) contentEnd -= 1;
    records.push({ start: pos, contentEnd, end: nl + 1, terminator: source.slice(contentEnd, nl + 1) });
    pos = nl + 1;
    if (pos >= source.length) {
      if (pos === source.length) records.push({ start: pos, contentEnd: pos, end: pos, terminator: '' });
      break;
    }
  }
  return records;
}

function formatDocument(source, options) {
  if (typeof source !== 'string') throw new TypeError('formatDocument(source, options): source must be a string');
  const opts = normalizeOptions(options);
  if (source.length === 0) return [];
  // N01: empty / whitespace-only documents are left untouched.
  if (source.trim() === '') return [];

  const scanRes = scan(source, { maxChars: source.length });
  const strSpans = scanRes.strings;
  const overlapsString = (start, end) => {
    if (end <= start) return false;
    for (let k = 0; k < strSpans.length; k++) {
      const s = strSpans[k];
      if (s.start < end && s.end > start) return true;
    }
    return false;
  };

  const records = splitLineRecords(source);
  const lineEdits = [];
  const newContents = new Array(records.length);
  let processed = '';

  for (let i = 0; i < records.length; i++) {
    const rec = records[i];
    const orig = source.slice(rec.start, rec.contentEnd);
    let line = orig;
    let changed = false;

    // 1) trim trailing [ \t] (skip the line when the removed span overlaps a string)
    if (opts.trimTrailingWhitespace) {
      const m = /[ \t]+$/.exec(line);
      if (m) {
        const delStart = rec.start + m.index;
        const delEnd = rec.contentEnd;
        if (!overlapsString(delStart, delEnd)) {
          line = line.slice(0, m.index);
          changed = true;
        }
      }
    }

    // 2) normalize tabs in the line's leading whitespace (skip when overlapping a string)
    if (opts.normalizeTabs) {
      let leadEnd = 0;
      while (leadEnd < line.length) {
        const ch = line.charAt(leadEnd);
        if (ch === ' ' || ch === '\t') leadEnd += 1; else break;
      }
      const lead = line.slice(0, leadEnd);
      if (lead.indexOf('\t') !== -1) {
        const absStart = rec.start;
        const absEnd = rec.start + leadEnd;
        if (!overlapsString(absStart, absEnd)) {
          line = lead.replace(/\t/g, ' '.repeat(opts.tabSize)) + line.slice(leadEnd);
          changed = true;
        }
      }
    }

    newContents[i] = line;
    if (changed) lineEdits.push({ start: rec.start, end: rec.contentEnd, newText: line });
    processed += line + rec.terminator;
  }

  // 3) final newline (document formatting only)
  let finalEdit = null;
  if (opts.ensureFinalNewline && processed.length > 0) {
    const EOL = source.indexOf('\r\n') !== -1 ? '\r\n' : '\n';
    let bodyEnd = processed.length;
    while (bodyEnd > 0 && processed.charCodeAt(bodyEnd - 1) === 10) {
      bodyEnd -= 1;
      if (bodyEnd > 0 && processed.charCodeAt(bodyEnd - 1) === 13) bodyEnd -= 1;
    }
    const suffix = processed.slice(bodyEnd);
    if (suffix !== EOL) {
      if (bodyEnd === processed.length) {
        // no trailing newline at all → append EOL at the original EOF
        finalEdit = { start: source.length, end: source.length, newText: EOL };
      } else {
        // find the original offset where the trailing newline run starts
        let origSuffixStart = -1;
        let p = 0;
        for (let i = 0; i < records.length; i++) {
          const contentLen = newContents[i].length;
          if (bodyEnd >= p && bodyEnd <= p + contentLen) {
            // bodyEnd is inside/at the end of content: the suffix starts at this line's terminator
            if (bodyEnd === p + contentLen) origSuffixStart = records[i].contentEnd;
            else origSuffixStart = records[i].contentEnd; // defensive
            break;
          }
          p += contentLen;
          if (bodyEnd >= p && bodyEnd <= p + records[i].terminator.length) {
            origSuffixStart = records[i].contentEnd;
            break;
          }
          p += records[i].terminator.length;
        }
        if (origSuffixStart < 0) origSuffixStart = source.length;
        finalEdit = { start: origSuffixStart, end: source.length, newText: EOL };
        // Any per-line edit fully inside the replaced suffix is subsumed.
        for (let k = lineEdits.length - 1; k >= 0; k--) {
          if (lineEdits[k].start >= origSuffixStart) lineEdits.splice(k, 1);
        }
      }
    }
  }

  const edits = lineEdits.slice();
  if (finalEdit) edits.push(finalEdit);
  edits.sort((a, b) => (a.start - b.start) || (a.end - b.end));
  return edits;
}

function rangeLineBounds(range) {
  if (!range || typeof range !== 'object') return null;
  if (range.start && range.end && typeof range.start.line === 'number' && typeof range.end.line === 'number') {
    return { start: range.start.line, end: range.end.line };
  }
  if (typeof range.startLine === 'number' && typeof range.endLine === 'number') {
    return { start: range.startLine, end: range.endLine };
  }
  return null;
}

function formatRange(source, range, options) {
  if (typeof source !== 'string') throw new TypeError('formatRange(source, range, options): source must be a string');
  const opts = normalizeOptions(options);
  opts.ensureFinalNewline = false; // range formatting never touches the final newline
  const bounds = rangeLineBounds(range);
  if (!bounds) return [];
  if (source.length === 0) return [];
  if (source.trim() === '') return [];
  const records = splitLineRecords(source);
  let from = Math.floor(bounds.start);
  let to = Math.floor(bounds.end);
  if (!Number.isFinite(from) || !Number.isFinite(to)) return [];
  from = Math.max(0, from);
  to = Math.min(records.length - 1, to);
  if (from > to) return [];

  const scanRes = scan(source, { maxChars: source.length });
  const strSpans = scanRes.strings;
  const overlapsString = (start, end) => {
    if (end <= start) return false;
    for (let k = 0; k < strSpans.length; k++) {
      const s = strSpans[k];
      if (s.start < end && s.end > start) return true;
    }
    return false;
  };

  const edits = [];
  for (let i = from; i <= to; i++) {
    const rec = records[i];
    const orig = source.slice(rec.start, rec.contentEnd);
    let line = orig;
    let changed = false;
    if (opts.trimTrailingWhitespace) {
      const m = /[ \t]+$/.exec(line);
      if (m) {
        const delStart = rec.start + m.index;
        if (!overlapsString(delStart, rec.contentEnd)) {
          line = line.slice(0, m.index);
          changed = true;
        }
      }
    }
    if (opts.normalizeTabs) {
      let leadEnd = 0;
      while (leadEnd < line.length) {
        const ch = line.charAt(leadEnd);
        if (ch === ' ' || ch === '\t') leadEnd += 1; else break;
      }
      const lead = line.slice(0, leadEnd);
      if (lead.indexOf('\t') !== -1 && !overlapsString(rec.start, rec.start + leadEnd)) {
        line = lead.replace(/\t/g, ' '.repeat(opts.tabSize)) + line.slice(leadEnd);
        changed = true;
      }
    }
    if (changed) edits.push({ start: rec.start, end: rec.contentEnd, newText: line });
  }
  return edits;
}

module.exports = { formatDocument, formatRange };
