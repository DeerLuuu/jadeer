'use strict';

// Indentation-based, line-level symbol index for the current document.
// NOT a parser: signatures are kept as raw text (contract §4.4).
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.4.

const { scan } = require('./scanner');

const MAX_SYMBOLS = 5000;
const ID = '[\\p{L}_][\\p{L}\\p{N}_]*';

const FUNC_RE = new RegExp('^(\\s*)((?:(?:static|async|abstract)\\s+)*)func\\s+(' + ID + ')', 'u');
const CLASS_RE = new RegExp('^(\\s*)(?:(abstract)\\s+)?class\\s+(' + ID + ')', 'u');
const TRAIT_RE = new RegExp('^(\\s*)trait\\s+(' + ID + ')', 'u');
const INTERFACE_RE = new RegExp('^(\\s*)interface\\s+(' + ID + ')', 'u');
const ENUM_RE = new RegExp('^(\\s*)enum\\s+(' + ID + ')', 'u');
const SIGNAL_RE = new RegExp('^(\\s*)(?:(static)\\s+)?signal\\s+(' + ID + ')', 'u');
const VAR_RE = new RegExp('^(\\s*)(?:(static)\\s+)?var\\s+(' + ID + ')', 'u');
const CONST_RE = new RegExp('^(\\s*)(?:(static)\\s+)?const\\s+(' + ID + ')', 'u');
const ENUM_MEMBER_RE = new RegExp('^(' + ID + ')', 'u');
const ANNOTATION_ONLY_RE = new RegExp('^(?:@' + ID + '(?:\\([^)]*\\))?\\s*)+$', 'u');
const CONTAINER_KINDS = { class: true, trait: true, interface: true, enum: true };

/** Column count of leading whitespace; a tab counts as 4 columns. */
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

/** Doc text of a `## ...` line: strip leading whitespace, "##" and one space. */
function docLineText(content) {
  return content.replace(/^\s*##\s?/u, '');
}

/** Split a code fragment into top-level comma-separated segments (ignores nested brackets). */
function splitTopLevel(code, from, to) {
  const segs = [];
  let depth = 0;
  let segStart = from;
  for (let k = from; k < to; k++) {
    const ch = code.charAt(k);
    if (ch === '(' || ch === '[' || ch === '{') depth += 1;
    else if (ch === ')' || ch === ']' || ch === '}') depth = Math.max(0, depth - 1);
    else if (ch === ',' && depth === 0) {
      segs.push([segStart, k]);
      segStart = k + 1;
    }
  }
  segs.push([segStart, to]);
  return segs;
}

function indexSymbols(source, scanResult, options) {
  if (typeof source !== 'string') {
    throw new TypeError('indexSymbols(source, scanResult, options): source must be a string');
  }
  const opts = options === undefined || options === null ? {} : options;
  if (typeof opts !== 'object') {
    throw new TypeError('indexSymbols(source, scanResult, options): options must be an object');
  }
  let maxSymbols = MAX_SYMBOLS;
  if (opts.maxSymbols !== undefined && opts.maxSymbols !== null) {
    if (typeof opts.maxSymbols !== 'number' || !Number.isFinite(opts.maxSymbols)) {
      throw new TypeError('indexSymbols: options.maxSymbols must be a finite number');
    }
    maxSymbols = Math.max(0, Math.floor(opts.maxSymbols));
  }

  let scanRes = scanResult;
  if (!scanRes || !scanRes.mask || typeof scanRes.mask.length !== 'number' || !Array.isArray(scanRes.tokens)) {
    scanRes = scan(source);
  }

  const scannedLen = Math.min(source.length, scanRes.mask.length);
  const text = source.slice(0, scannedLen);
  const lines = text.split('\n');
  const lineStarts = [];
  {
    let off = 0;
    for (let k = 0; k < lines.length; k++) {
      lineStarts.push(off);
      off += lines[k].length + 1;
    }
  }
  const lineCount = lines.length;

  // Per-line metadata derived from the scan result.
  const docLine = new Uint8Array(lineCount);
  const commentStartOnLine = new Array(lineCount).fill(-1);
  for (let k = 0; k < scanRes.tokens.length; k++) {
    const tok = scanRes.tokens[k];
    if (!tok) continue;
    if (tok.type !== 'comment' && tok.type !== 'doc-comment') continue;
    const li = tok.line;
    if (li < 0 || li >= lineCount) continue;
    const rel = tok.start - lineStarts[li];
    if (rel >= 0 && rel <= lines[li].length) {
      const before = lines[li].slice(0, rel);
      // Earliest comment on the line (also trailing comments after code).
      commentStartOnLine[li] = commentStartOnLine[li] === -1 ? tok.start : Math.min(commentStartOnLine[li], tok.start);
      // Only a line whose first non-whitespace text is the doc comment is a doc line.
      if (before.trim() === '' && tok.type === 'doc-comment') docLine[li] = 1;
    }
  }

  function contentOf(li) {
    const raw = lines[li];
    return raw.length > 0 && raw.charCodeAt(raw.length - 1) === 13 ? raw.slice(0, -1) : raw;
  }

  function signatureOf(li) {
    const content = contentOf(li);
    const cs = commentStartOnLine[li];
    if (cs >= 0) {
      const rel = cs - lineStarts[li];
      if (rel >= 0 && rel <= content.length) return content.slice(0, rel).trim();
    }
    return content.trim();
  }

  function isAnnotationOnly(li) {
    const content = contentOf(li);
    if (content.trim() === '') return false;
    const masked = maskLine(li, content);
    if (masked.trim() === '') return false;
    return ANNOTATION_ONLY_RE.test(masked.trim());
  }

  function collectDoc(lineIndex) {
    let k = lineIndex - 1;
    // Skip annotation-only lines sitting between the doc block and the declaration.
    let guard = 0;
    while (k >= 0 && guard < 32 && isAnnotationOnly(k)) { k -= 1; guard += 1; }
    const collected = [];
    while (k >= 0 && docLine[k] === 1 && collected.length < 10) {
      collected.push(docLineText(contentOf(k)));
      k -= 1;
    }
    collected.reverse();
    return collected.join('\n');
  }

  function maskLine(li, content) {
    const out = new Array(content.length);
    const base = lineStarts[li];
    for (let k = 0; k < content.length; k++) {
      const abs = base + k;
      out[k] = abs < scanRes.mask.length && scanRes.mask[abs] === 1 ? content.charAt(k) : ' ';
    }
    return out.join('');
  }

  const symbols = [];
  const byName = new Map();
  let truncated = false;
  let stopped = false;
  const stack = []; // container frames { entry, headerIndent, memberIndent }

  function addSymbol(entry) {
    if (symbols.length >= maxSymbols) {
      truncated = true;
      stopped = true;
      return false;
    }
    symbols.push(entry);
    let list = byName.get(entry.name);
    if (!list) { list = []; byName.set(entry.name, list); }
    list.push(entry);
    return true;
  }

  function makeEntry(name, kind, nameAbs, headerLine, extra) {
    const e = {
      name,
      kind,
      nameRange: { start: nameAbs, end: nameAbs + name.length },
      headerLine,
      blockStartLine: headerLine,
      blockEndLine: headerLine,
      container: null,
      containerKind: null,
      signature: signatureOf(headerLine),
      doc: collectDoc(headerLine),
      isStatic: false,
      isAbstract: false,
      isAsync: false
    };
    if (extra) Object.assign(e, extra);
    return e;
  }

  function emitEnumMembers(code, lineAbsStart, from, to, enumEntry, headerLine) {
    const content = contentOf(headerLine);
    const segs = splitTopLevel(code, from, to);
    for (let s = 0; s < segs.length; s++) {
      let a = segs[s][0];
      let b = segs[s][1];
      // Trim based on the ORIGINAL text so numeric values (whose mask is 0)
      // stay part of the signature.
      while (a < b && /\s/.test(content.charAt(a))) a += 1;
      while (b > a && /\s/.test(content.charAt(b - 1))) b -= 1;
      if (b <= a) continue;
      const segCode = code.slice(a, b);
      const mm = ENUM_MEMBER_RE.exec(segCode);
      if (!mm) continue;
      const name = mm[1];
      const nameAbs = lineAbsStart + a;
      const entry = {
        name,
        kind: 'enumMember',
        nameRange: { start: nameAbs, end: nameAbs + name.length },
        headerLine,
        blockStartLine: headerLine,
        blockEndLine: headerLine,
        container: enumEntry.name,
        containerKind: 'enum',
        signature: content.slice(a, b).trim(),
        doc: '',
        isStatic: false,
        isAbstract: false,
        isAsync: false
      };
      if (!addSymbol(entry)) return false;
    }
    return true;
  }

  for (let li = 0; li < lineCount && !stopped; li++) {
    const content = contentOf(li);
    if (content.trim() === '') continue;
    const code = maskLine(li, content);
    if (code.trim() === '') continue; // pure comment / doc line
    const indent = indentColumns(content);
    const lineAbsStart = lineStarts[li];

    // 1) Close declaration blocks whose header indentation is >= this line's indent.
    while (stack.length > 0 && indent <= stack[stack.length - 1].headerIndent) {
      stack.pop();
    }
    // 2) Every still-open declaration gets this code line as block content.
    for (let k = 0; k < stack.length; k++) {
      const fr = stack[k];
      if (indent > fr.headerIndent) {
        if (li > fr.entry.blockEndLine) fr.entry.blockEndLine = li;
        if (fr.isContainer && (fr.memberIndent === null || indent < fr.memberIndent)) {
          fr.memberIndent = indent;
        }
      }
    }

    // Nearest enclosing container (a method block may sit between us and the class).
    let top = null;
    for (let k = stack.length - 1; k >= 0; k--) {
      if (stack[k].isContainer) { top = stack[k]; break; }
    }
    const atModule = stack.length === 0 && indent === 0;
    const isMember = top !== null && stack[stack.length - 1] === top &&
      top.memberIndent !== null && indent === top.memberIndent;
    if (!atModule && !isMember) continue;

    // Enum bodies: members only.
    if (top !== null && top.entry.kind === 'enum' && isMember) {
      // Trim on the ORIGINAL text: numeric enum values have mask 0 and would
      // otherwise be cut off from the signature.
      const trimmedStart = content.length - content.trimStart().length;
      const to = content.trimEnd().length;
      const segs = splitTopLevel(code, trimmedStart, to);
      for (let s = 0; s < segs.length; s++) {
        let a = segs[s][0];
        let b = segs[s][1];
        while (a < b && /\s/.test(content.charAt(a))) a += 1;
        while (b > a && /\s/.test(content.charAt(b - 1))) b -= 1;
        if (b <= a) continue;
        const mm = ENUM_MEMBER_RE.exec(code.slice(a, b));
        if (!mm) continue;
        const name = mm[1];
        const nameAbs = lineAbsStart + a;
        const entry = {
          name,
          kind: 'enumMember',
          nameRange: { start: nameAbs, end: nameAbs + name.length },
          headerLine: li,
          blockStartLine: li,
          blockEndLine: li,
          container: top.entry.name,
          containerKind: 'enum',
          signature: content.slice(a, b).trim(),
          doc: collectDoc(li),
          isStatic: false,
          isAbstract: false,
          isAsync: false
        };
        if (!addSymbol(entry)) break;
      }
      continue;
    }

    // 3) Function / method declarations.
    let m = FUNC_RE.exec(code);
    if (m) {
      const mods = m[2] || '';
      const name = m[3];
      const nameAbs = lineAbsStart + m[0].length - name.length;
      const isStatic = /\bstatic\b/.test(mods);
      const isAsync = /\basync\b/.test(mods);
      const hasBody = code.trimEnd().endsWith(':');
      if (atModule) {
        const entry = makeEntry(name, 'function', nameAbs, li, {
          isStatic, isAsync, isAbstract: /\babstract\b/.test(mods)
        });
        if (addSymbol(entry) && hasBody) {
          stack.push({ entry, headerIndent: indent, memberIndent: null, isContainer: false });
        }
      } else if (top !== null && top.entry.kind !== 'enum') {
        const entry = makeEntry(name, 'method', nameAbs, li, {
          container: top.entry.name,
          containerKind: top.entry.kind,
          isStatic,
          isAsync,
          isAbstract: /\babstract\b/.test(mods) || !hasBody
        });
        if (addSymbol(entry) && hasBody) {
          stack.push({ entry, headerIndent: indent, memberIndent: null, isContainer: false });
        }
      }
      continue;
    }

    // 4) Class / trait / interface declarations (module level only; classes are
    //    not nested in this language subset).
    if (atModule) {
      m = CLASS_RE.exec(code);
      if (m) {
        const name = m[3];
        const nameAbs = lineAbsStart + m[0].length - name.length;
        const entry = makeEntry(name, 'class', nameAbs, li, { isAbstract: !!m[2] });
        if (addSymbol(entry)) stack.push({ entry, headerIndent: indent, memberIndent: null, isContainer: true });
        continue;
      }
      m = TRAIT_RE.exec(code);
      if (m) {
        const name = m[2];
        const nameAbs = lineAbsStart + m[0].length - name.length;
        const entry = makeEntry(name, 'trait', nameAbs, li);
        if (addSymbol(entry)) stack.push({ entry, headerIndent: indent, memberIndent: null, isContainer: true });
        continue;
      }
      m = INTERFACE_RE.exec(code);
      if (m) {
        const name = m[2];
        const nameAbs = lineAbsStart + m[0].length - name.length;
        const entry = makeEntry(name, 'interface', nameAbs, li);
        if (addSymbol(entry)) stack.push({ entry, headerIndent: indent, memberIndent: null, isContainer: true });
        continue;
      }
    }

    // 5) Enum declarations (module level or nested inside a container).
    m = ENUM_RE.exec(code);
    if (m && (atModule || isMember)) {
      const name = m[2];
      const nameAbs = lineAbsStart + m[0].length - name.length;
      const extra = {};
      if (top !== null && isMember) {
        extra.container = top.entry.name;
        extra.containerKind = top.entry.kind;
      }
      const entry = makeEntry(name, 'enum', nameAbs, li, extra);
      if (!addSymbol(entry)) continue;
      const rest = code.slice(m[0].length);
      const braceRel = rest.indexOf('{');
      let singleLine = false;
      let membersFrom = -1;
      let membersTo = -1;
      if (braceRel >= 0) {
        const openAbsRel = lineAbsStart + m[0].length + braceRel;
        const closeRel = code.lastIndexOf('}');
        if (closeRel > m[0].length + braceRel) {
          singleLine = true;
          membersFrom = m[0].length + braceRel + 1;
          membersTo = closeRel;
        }
      }
      if (singleLine) {
        emitEnumMembers(code, lineAbsStart, membersFrom, membersTo, entry, li);
        continue;
      }
      stack.push({ entry, headerIndent: indent, memberIndent: null, isContainer: true });
      continue;
    }

    // 6) signal / var / const.
    m = SIGNAL_RE.exec(code);
    if (m) {
      const name = m[3];
      const nameAbs = lineAbsStart + m[0].length - name.length;
      const extra = { isStatic: !!m[2] };
      if (!atModule && top !== null) {
        extra.container = top.entry.name;
        extra.containerKind = top.entry.kind;
      }
      addSymbol(makeEntry(name, 'signal', nameAbs, li, extra));
      continue;
    }
    m = VAR_RE.exec(code);
    if (m) {
      const name = m[3];
      const nameAbs = lineAbsStart + m[0].length - name.length;
      const extra = { isStatic: !!m[2] };
      let kind;
      if (atModule) kind = 'variable';
      else if (top !== null && top.entry.kind === 'interface') kind = 'property';
      else kind = 'field';
      if (!atModule && top !== null) {
        extra.container = top.entry.name;
        extra.containerKind = top.entry.kind;
      }
      addSymbol(makeEntry(name, kind, nameAbs, li, extra));
      continue;
    }
    m = CONST_RE.exec(code);
    if (m) {
      const name = m[3];
      const nameAbs = lineAbsStart + m[0].length - name.length;
      const extra = { isStatic: !!m[2] };
      if (!atModule && top !== null) {
        extra.container = top.entry.name;
        extra.containerKind = top.entry.kind;
      }
      addSymbol(makeEntry(name, 'const', nameAbs, li, extra));
      continue;
    }
  }

  const index = { truncated, symbols, byName };
  Object.defineProperty(index, '_lineStarts', { value: lineStarts, enumerable: false });
  Object.defineProperty(index, '_lineCount', { value: lineCount, enumerable: false });
  Object.defineProperty(index, '_textLength', { value: text.length, enumerable: false });
  return index;
}

function indexIsUsable(index) {
  return !!(index && Array.isArray(index.symbols) && Array.isArray(index._lineStarts) && index._lineStarts.length > 0);
}

function lineForOffset(index, offset) {
  const starts = index._lineStarts;
  const textLength = index._textLength;
  if (typeof offset !== 'number' || !Number.isFinite(offset)) return -1;
  if (typeof textLength === 'number' && (offset < 0 || offset >= textLength)) return -1;
  let lo = 0;
  let hi = starts.length - 1;
  let ans = 0;
  while (lo <= hi) {
    const mid = (lo + hi) >> 1;
    if (starts[mid] <= offset) { ans = mid; lo = mid + 1; } else hi = mid - 1;
  }
  return ans;
}

function symbolContainsLine(sym, line, lineCount) {
  if (!sym || typeof sym !== 'object') return false;
  const s = sym.blockStartLine;
  const e = sym.blockEndLine;
  if (typeof s !== 'number' || typeof e !== 'number') return false;
  if (!Number.isInteger(s) || !Number.isInteger(e)) return false;
  if (s < 0 || e < 0 || s > e) return false;
  if (e >= lineCount) return false; // malformed index: refuse to answer
  return line >= s && line <= e;
}

/** Innermost declaration whose block range contains `offset`, or null. */
function symbolAt(symbolIndex, offset) {
  if (!indexIsUsable(symbolIndex)) return null;
  const line = lineForOffset(symbolIndex, offset);
  if (line < 0) return null;
  const lineCount = symbolIndex._lineCount;
  let best = null;
  let bestSpan = Infinity;
  let bestIdx = -1;
  const symbols = symbolIndex.symbols;
  for (let k = 0; k < symbols.length; k++) {
    const sym = symbols[k];
    if (!symbolContainsLine(sym, line, lineCount)) continue;
    const span = sym.blockEndLine - sym.blockStartLine;
    if (span < bestSpan || (span === bestSpan && k > bestIdx)) {
      best = sym;
      bestSpan = span;
      bestIdx = k;
    }
  }
  return best;
}

/** Enclosing container symbols (class/trait/interface/enum), innermost first. */
function enclosingChain(symbolIndex, offset) {
  if (!indexIsUsable(symbolIndex)) return [];
  const line = lineForOffset(symbolIndex, offset);
  if (line < 0) return [];
  const lineCount = symbolIndex._lineCount;
  const hits = [];
  const symbols = symbolIndex.symbols;
  for (let k = 0; k < symbols.length; k++) {
    const sym = symbols[k];
    if (!sym || !CONTAINER_KINDS[sym.kind]) continue;
    if (!symbolContainsLine(sym, line, lineCount)) continue;
    hits.push({ sym, span: sym.blockEndLine - sym.blockStartLine, idx: k });
  }
  hits.sort((a, b) => (a.span - b.span) || (b.idx - a.idx));
  return hits.map((h) => h.sym);
}

/** Look up symbols by name without relying on byName being a Map (JSON-safe). */
function symbolsByName(symbolIndex, name) {
  if (!symbolIndex || !Array.isArray(symbolIndex.symbols)) return [];
  if (symbolIndex.byName instanceof Map) {
    const list = symbolIndex.byName.get(name);
    return Array.isArray(list) ? list : [];
  }
  const out = [];
  for (const s of symbolIndex.symbols) if (s && s.name === name) out.push(s);
  return out;
}

module.exports = {
  indexSymbols,
  symbolAt,
  enclosingChain,
  symbolsByName,
  MAX_SYMBOLS
};
