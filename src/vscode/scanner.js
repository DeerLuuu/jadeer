'use strict';

// Lightweight single-pass lexical scanner for Jadeer (pre-LSP toolkit).
// It never throws for arbitrary string input and always terminates.
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.3.

const { KEYWORDS } = require('./tokenLists');

const MAX_SCAN_CHARS = 400000;
const MAX_INTERPOLATION_DEPTH = 100;

const KEYWORD_SET = new Set(KEYWORDS);

// Grammar operator table, longest match first. ':=' is in the grammar's
// (invalid.illegal) operator rule and is scanned as an operator token too.
const OPERATORS = [
  '**=', '//=', '<<=', '>>=', '...', ':=',
  '**', '//', '<<', '>>', '==', '!=', '<=', '>=', '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '->',
  '+', '-', '*', '/', '%', '=', '<', '>', '&', '|', '^', '~'
];
const PUNCTUATION = '()[]{},:.;';
const HEX_DIGITS = '0123456789abcdefABCDEF';
const ID_START_RE = /[\p{L}_]/u;
const ID_PART_RE = /[\p{L}\p{N}_]/u;

function isWhitespaceCode(c) {
  return c === 32 || c === 9 || c === 13 || c === 10 || c === 12 || c === 11;
}

/** Code point at index i (surrogate pair aware). */
function codePointAt(source, i) {
  const hi = source.charCodeAt(i);
  if (hi >= 0xd800 && hi <= 0xdbff && i + 1 < source.length) {
    const lo = source.charCodeAt(i + 1);
    if (lo >= 0xdc00 && lo <= 0xdfff) {
      return ((hi - 0xd800) << 10) + (lo - 0xdc00) + 0x10000;
    }
  }
  return hi;
}

function isIdentStart(cp) {
  if (cp < 128) {
    return (cp >= 65 && cp <= 90) || (cp >= 97 && cp <= 122) || cp === 95;
  }
  return ID_START_RE.test(String.fromCodePoint(cp));
}

function isIdentPart(cp) {
  if (cp < 128) {
    return (cp >= 65 && cp <= 90) || (cp >= 97 && cp <= 122) || (cp >= 48 && cp <= 57) || cp === 95;
  }
  return ID_PART_RE.test(String.fromCodePoint(cp));
}

function scan(source, options) {
  if (typeof source !== 'string') {
    throw new TypeError('scan(source, options): source must be a string');
  }
  const opts = options === undefined || options === null ? {} : options;
  if (typeof opts !== 'object') {
    throw new TypeError('scan(source, options): options must be an object');
  }
  let maxChars = MAX_SCAN_CHARS;
  if (opts.maxChars !== undefined && opts.maxChars !== null) {
    if (typeof opts.maxChars !== 'number' || !Number.isFinite(opts.maxChars)) {
      throw new TypeError('scan(source, options): options.maxChars must be a finite number');
    }
    maxChars = Math.max(0, Math.floor(opts.maxChars));
  }

  const total = source.length;
  const len = Math.min(total, maxChars);
  const truncated = total > len;

  const mask = new Uint8Array(len);
  const tokens = [];
  const strings = [];
  const comments = [];
  const docs = [];
  const interpolations = [];

  // ----- position bookkeeping (tokens are emitted in non-decreasing start order) -----
  const lineStarts = [0];
  for (let k = 0; k < len; k++) {
    if (source.charCodeAt(k) === 10) lineStarts.push(k + 1);
  }
  let lineCursor = 0;
  function posAt(offset) {
    while (lineCursor + 1 < lineStarts.length && lineStarts[lineCursor + 1] <= offset) lineCursor++;
    return { line: lineCursor, character: offset - lineStarts[lineCursor] };
  }
  function pushToken(type, start, end) {
    const p = posAt(start);
    const token = {
      type,
      start,
      end,
      line: p.line,
      character: p.character,
      text: source.slice(start, end)
    };
    tokens.push(token);
    return token;
  }

  // ----- state machine (explicit stacks; no recursion) -----
  // codeStack[0] is the root code context. Every prompt interpolation pushes a
  // code frame with `until: 'interp'`; braces inside it are counted.
  const codeStack = [{
    until: 'eof', braces: 0, promptDepth: 0, pendingPrompt: false, interpSpan: null, owner: null
  }];
  // Active string literal context (linked list through `parent` so strings
  // nested inside interpolation expressions can restore the outer literal).
  let stringCtx = null;
  let interpFrameCount = 0;
  let i = 0;

  function closeString(ctx, end) {
    ctx.token.end = end;
    ctx.token.text = source.slice(ctx.start, end);
    ctx.span.end = end;
  }

  while (i < len) {
    // =========================== string literal mode ===========================
    if (stringCtx !== null) {
      const ctx = stringCtx;
      const c = source.charCodeAt(i);

      if (ctx.triple) {
        if (c === ctx.q && source.charCodeAt(i + 1) === ctx.q && source.charCodeAt(i + 2) === ctx.q) {
          i += 3;
          closeString(ctx, i);
          stringCtx = ctx.parent;
          continue;
        }
      } else if (c === ctx.q) {
        i += 1;
        closeString(ctx, i);
        stringCtx = ctx.parent;
        continue;
      }

      if (c === 92) { // backslash escape: consumes the next code unit
        i += i + 1 < len ? 2 : 1;
        continue;
      }

      if (ctx.prompt && !ctx.exhausted && c === 123) { // '{'
        if (source.charCodeAt(i + 1) === 123) { // '{{' literal
          i += 2;
          continue;
        }
        if (interpFrameCount >= MAX_INTERPOLATION_DEPTH) {
          // Too deeply nested: treat the rest of this string as literal text.
          ctx.exhausted = true;
          i += 1;
          continue;
        }
        const frame = {
          until: 'interp',
          braces: 0,
          promptDepth: 0,
          pendingPrompt: false,
          interpSpan: { start: i, end: -1 },
          owner: ctx
        };
        interpolations.push(frame.interpSpan);
        interpFrameCount += 1;
        mask[i] = 1; // the opening brace is part of the code-bearing interpolation region
        pushToken('operator', i, i + 1);
        codeStack.push(frame);
        stringCtx = null; // suspend the literal; code mode lexes the expression
        i += 1;
        continue;
      }

      // Any other character is literal string content (mask stays 0).
      // Advance by a full code point so astral characters stay intact.
      const cp = codePointAt(source, i);
      i += cp > 0xffff ? 2 : 1;
      continue;
    }

    // ================================ code mode ================================
    const fr = codeStack[codeStack.length - 1];
    const c = source.charCodeAt(i);

    if (isWhitespaceCode(c)) {
      mask[i] = 1;
      i += 1;
      continue;
    }

    // ---- comments ----
    if (c === 35) { // '#'
      const isDoc = i + 1 < len && source.charCodeAt(i + 1) === 35;
      let j = i + 1;
      while (j < len) {
        const cc = source.charCodeAt(j);
        if (cc === 10 || cc === 13) break;
        j += 1;
      }
      const span = { start: i, end: j };
      if (isDoc) docs.push(span); else comments.push(span);
      pushToken(isDoc ? 'doc-comment' : 'comment', i, j);
      i = j;
      continue;
    }

    // ---- string literal start ----
    if (c === 34 || c === 39) { // '"' or "'"
      const q = c;
      let triple = false;
      if (i + 2 < len && source.charCodeAt(i + 1) === q && source.charCodeAt(i + 2) === q) {
        triple = true;
      }
      const openLen = triple ? 3 : 1;
      const span = { start: i, end: -1 };
      strings.push(span);
      const token = pushToken('string', i, i + openLen);
      // pushToken computed end=i+openLen; finalize later
      token.end = i;
      token.text = '';
      const ctx = {
        q,
        triple,
        prompt: fr.promptDepth > 0,
        start: i,
        token,
        span,
        exhausted: false,
        parent: stringCtx
      };
      // Opening quotes are string content (mask 0, already default).
      i += openLen;
      stringCtx = ctx;
      continue;
    }

    // ---- identifier / keyword ----
    const cp = codePointAt(source, i);
    if (isIdentStart(cp)) {
      let j = i + (cp > 0xffff ? 2 : 1);
      while (j < len) {
        const p = codePointAt(source, j);
        if (!isIdentPart(p)) break;
        j += p > 0xffff ? 2 : 1;
      }
      for (let k = i; k < j; k++) mask[k] = 1;
      const text = source.slice(i, j);
      if (KEYWORD_SET.has(text)) pushToken('keyword', i, j);
      else pushToken('identifier', i, j);

      if (text === 'prompt' && source.charCodeAt(i - 1) !== 46) { // not preceded by '.'
        let k = j;
        while (k < len && isWhitespaceCode(source.charCodeAt(k))) k += 1;
        if (k < len && source.charCodeAt(k) === 40) fr.pendingPrompt = true;
      }
      i = j;
      continue;
    }

    // ---- number literal ----
    if (c >= 48 && c <= 57) {
      let j = i;
      let isHexBinOct = false;
      const second = j + 1 < len ? source.charCodeAt(j + 1) : -1;
      if (c === 48 && (second === 120 || second === 88)) { // 0x
        isHexBinOct = true;
        j += 2;
        const first = j < len ? source.charCodeAt(j) : -1;
        if (first >= 0 && HEX_DIGITS.indexOf(String.fromCharCode(first)) !== -1) {
          j = scanDigitRun(source, j, len, (d) => HEX_DIGITS.indexOf(d) !== -1);
        }
      } else if (c === 48 && (second === 98 || second === 66)) { // 0b
        isHexBinOct = true;
        j += 2;
        if (j < len && (source.charCodeAt(j) === 48 || source.charCodeAt(j) === 49)) {
          j = scanDigitRun(source, j, len, (d) => d === '0' || d === '1');
        }
      } else if (c === 48 && (second === 111 || second === 79)) { // 0o
        isHexBinOct = true;
        j += 2;
        if (j < len && source.charCodeAt(j) >= 48 && source.charCodeAt(j) <= 55) {
          j = scanDigitRun(source, j, len, (d) => d >= '0' && d <= '7');
        }
      } else {
        j = scanDigitRun(source, j, len, (d) => d >= '0' && d <= '9');
        if (j + 1 < len && source.charCodeAt(j) === 46 && source.charCodeAt(j + 1) >= 48 && source.charCodeAt(j + 1) <= 57) {
          j = scanDigitRun(source, j + 1, len, (d) => d >= '0' && d <= '9');
        }
        if (j < len && (source.charCodeAt(j) === 101 || source.charCodeAt(j) === 69)) { // e / E
          let k = j + 1;
          if (k < len && (source.charCodeAt(k) === 43 || source.charCodeAt(k) === 45)) k += 1;
          if (k < len && source.charCodeAt(k) >= 48 && source.charCodeAt(k) <= 57) {
            j = scanDigitRun(source, k, len, (d) => d >= '0' && d <= '9');
          }
        }
      }
      void isHexBinOct;

      // A number immediately followed by identifier characters is not a valid
      // literal (grammar uses a word boundary): swallow it as an unknown word.
      let type = 'number';
      if (j < len) {
        const next = codePointAt(source, j);
        if (isIdentStart(next)) {
          type = 'unknown';
          j += next > 0xffff ? 2 : 1;
          while (j < len) {
            const p = codePointAt(source, j);
            if (!isIdentPart(p)) break;
            j += p > 0xffff ? 2 : 1;
          }
        }
      }
      if (type === 'number') {
        // numeric literal: not code for the purposes of mask-based providers
        // (mask remains 0).
      } else {
        for (let k = i; k < j; k++) mask[k] = 1;
      }
      pushToken(type, i, j);
      i = j;
      continue;
    }

    // ---- annotation ----
    if (c === 64) { // '@'
      const next = i + 1 < len ? codePointAt(source, i + 1) : -1;
      if (next >= 0 && isIdentStart(next)) {
        let j = i + 1 + (next > 0xffff ? 2 : 1);
        while (j < len) {
          const p = codePointAt(source, j);
          if (!isIdentPart(p)) break;
          j += p > 0xffff ? 2 : 1;
        }
        for (let k = i; k < j; k++) mask[k] = 1;
        pushToken('annotation', i, j);
        i = j;
        continue;
      }
      // bare '@' falls through to operator/unknown handling
    }

    // ---- operators & punctuation ----
    let op = null;
    for (let k = 0; k < OPERATORS.length; k++) {
      if (source.startsWith(OPERATORS[k], i)) { op = OPERATORS[k]; break; }
    }
    if (op === null && PUNCTUATION.indexOf(String.fromCharCode(c)) !== -1) op = String.fromCharCode(c);
    if (op !== null) {
      // prompt call parentheses bookkeeping
      if (c === 40) { // '('
        if (fr.pendingPrompt) {
          fr.promptDepth = 1;
          fr.pendingPrompt = false;
        } else if (fr.promptDepth > 0) {
          fr.promptDepth += 1;
        }
      } else {
        fr.pendingPrompt = false;
      }
      if (op === ')') {
        if (fr.promptDepth > 0) fr.promptDepth -= 1;
      }

      // interpolation closing / nested brace counting
      if (fr.until === 'interp') {
        if (op === '{') {
          if (fr.braces >= MAX_INTERPOLATION_DEPTH) {
            // Depth limit exceeded: the remainder of the owning string literal
            // is treated as plain string content.
            if (fr.owner) fr.owner.exhausted = true;
            fr.interpSpan.end = i;
            codeStack.pop();
            interpFrameCount -= 1;
            stringCtx = fr.owner; // resume the owning literal; '{' is literal text
            continue; // do not consume
          }
          fr.braces += 1;
        } else if (op === '}') {
          if (fr.braces === 0) {
            mask[i] = 1;
            pushToken('operator', i, i + 1);
            fr.interpSpan.end = i + 1;
            codeStack.pop();
            interpFrameCount -= 1;
            stringCtx = fr.owner; // resume the owning string literal
            i += 1;
            continue;
          }
          fr.braces -= 1;
        }
      }

      for (let k = 0; k < op.length; k++) mask[i + k] = 1;
      pushToken('operator', i, i + op.length);
      i += op.length;
      continue;
    }

    // ---- anything else: one unknown code unit ----
    fr.pendingPrompt = false;
    {
      const size = cp > 0xffff ? 2 : 1;
      for (let k = i; k < i + size && k < len; k++) mask[k] = 1;
      pushToken('unknown', i, Math.min(len, i + size));
      i += size;
    }
  }

  // ----- finalize unterminated constructs at EOF / truncation -----
  if (stringCtx !== null) closeString(stringCtx, len);
  for (let k = 0; k < codeStack.length; k++) {
    const frame = codeStack[k];
    if (frame.until === 'interp') {
      if (frame.interpSpan && frame.interpSpan.end === -1) frame.interpSpan.end = len;
      if (frame.owner) closeString(frame.owner, len);
    }
  }

  // Frozen shape of `strings`: string-literal regions including the quotes but
  // NOT the interior of prompt interpolation expressions (that region is code
  // and is recorded in `interpolations` instead). The `string` tokens above
  // still span the whole literal text.
  if (interpolations.length > 0) {
    const splitStrings = [];
    for (let s = 0; s < strings.length; s++) {
      const span = strings[s];
      const inner = [];
      for (let k = 0; k < interpolations.length; k++) {
        const it = interpolations[k];
        if (it.start >= span.start && it.end <= span.end) inner.push(it);
      }
      if (inner.length === 0) { splitStrings.push(span); continue; }
      inner.sort((a, b) => (a.start - b.start) || (b.end - a.end));
      let cursor = span.start;
      for (let k = 0; k < inner.length; k++) {
        const it = inner[k];
        if (it.start > cursor) splitStrings.push({ start: cursor, end: it.start });
        if (it.end > cursor) cursor = it.end;
      }
      if (span.end > cursor) splitStrings.push({ start: cursor, end: span.end });
    }
    strings.length = 0;
    for (let k = 0; k < splitStrings.length; k++) strings.push(splitStrings[k]);
  }

  return {
    truncated,
    tokens,
    strings,
    comments,
    docs,
    interpolations,
    mask
  };
}

/** Scan a run of digits with single '_' separators (grammar `d(?:_?d)*`). */
function scanDigitRun(source, start, len, isDigit) {
  let j = start + 1;
  while (j < len) {
    const ch = source[j];
    if (isDigit(ch)) {
      j += 1;
      continue;
    }
    if (ch === '_' && j + 1 < len && isDigit(source[j + 1])) {
      j += 2;
      continue;
    }
    break;
  }
  return j;
}

/** Innermost token containing `offset` (start <= offset < end), or null. */
function scanTokenAt(scanResult, offset) {
  if (!scanResult || !Array.isArray(scanResult.tokens) || typeof offset !== 'number' || !Number.isFinite(offset)) {
    return null;
  }
  const tokens = scanResult.tokens;
  let best = null;
  let bestLen = Infinity;
  for (let k = 0; k < tokens.length; k++) {
    const t = tokens[k];
    if (!t || typeof t.start !== 'number' || typeof t.end !== 'number') continue;
    if (t.start <= offset && offset < t.end) {
      const span = t.end - t.start;
      if (span < bestLen || (span === bestLen && best && t.start > best.start)) {
        best = t;
        bestLen = span;
      }
    }
  }
  return best;
}

/** mask lookup; out of range → false. */
function isCode(scanResult, offset) {
  if (!scanResult || !scanResult.mask || typeof scanResult.mask.length !== 'number') return false;
  if (typeof offset !== 'number' || !Number.isInteger(offset)) return false;
  if (offset < 0 || offset >= scanResult.mask.length) return false;
  return scanResult.mask[offset] === 1;
}

/**
 * Convenience used by completion/hover/definition: is the cursor position
 * `offset` (a gap between code units) inside code? At EOF the position is code
 * when the last scanned code unit was code.
 */
function isCodeAtCursor(scanResult, offset) {
  if (!scanResult || !scanResult.mask || typeof scanResult.mask.length !== 'number') return false;
  if (typeof offset !== 'number' || !Number.isFinite(offset)) return false;
  const o = Math.floor(offset);
  const len = scanResult.mask.length;
  if (o < 0) return false;
  if (o < len) return scanResult.mask[o] === 1;
  if (o === len) return len === 0 ? true : scanResult.mask[len - 1] === 1;
  return false;
}

module.exports = {
  scan,
  scanTokenAt,
  isCode,
  isCodeAtCursor,
  MAX_SCAN_CHARS
};
