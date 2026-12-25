'use strict';

// Completion context detection + candidate generation (pure data, no vscode).
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.5.

const defaultTables = require('./tokenLists');
const { scan, isCodeAtCursor } = require('./scanner');
const { enclosingChain } = require('./symbols');

const MAX_COMPLETION_ITEMS = 300;
const ID_PART_RE = /[\p{L}\p{N}_]/u;
const MODULE_LEVEL_KINDS = { function: true, class: true, trait: true, interface: true, enum: true, const: true, variable: true };
const SELF_MEMBER_KINDS = { method: true, field: true, property: true, signal: true };

function isIdentPartCp(cp) {
  if (cp < 128) {
    return (cp >= 65 && cp <= 90) || (cp >= 97 && cp <= 122) || (cp >= 48 && cp <= 57) || cp === 95;
  }
  return ID_PART_RE.test(String.fromCodePoint(cp));
}

/** Length (in UTF-16 code units) of the identifier-part ending at index `idx`, or 0. */
function identPartEndingAt(source, idx) {
  if (idx < 0 || idx >= source.length) return 0;
  const c = source.charCodeAt(idx);
  if (c < 128) return isIdentPartCp(c) ? 1 : 0;
  // surrogate pair
  if (c >= 0xdc00 && c <= 0xdfff && idx - 1 >= 0) {
    const hi = source.charCodeAt(idx - 1);
    if (hi >= 0xd800 && hi <= 0xdbff) {
      const cp = ((hi - 0xd800) << 10) + (c - 0xdc00) + 0x10000;
      return isIdentPartCp(cp) ? 2 : 0;
    }
  }
  return isIdentPartCp(c) ? 1 : 0;
}

function noneContext(offset) {
  return { kind: 'none', prefix: '', receiver: null, replaceStart: offset };
}

/** Determine the completion context at a cursor offset (0-based UTF-16). */
function getCompletionContext(source, scanResult, offset) {
  if (typeof source !== 'string') {
    throw new TypeError('getCompletionContext(source, scanResult, offset): source must be a string');
  }
  if (typeof offset !== 'number' || !Number.isFinite(offset)) return noneContext(0);
  const o = Math.max(0, Math.min(source.length, Math.floor(offset)));
  let scanRes = scanResult;
  if (!scanRes || !scanRes.mask || typeof scanRes.mask.length !== 'number') scanRes = scan(source);

  // N01: an empty / whitespace-only document has no completion (nothing to
  // complete yet); as soon as any non-whitespace character is typed the
  // normal context rules apply.
  if (source.trim() === '') return noneContext(o);

  // Hard rule: inside strings/comments (mask=0) → no completion, ever.
  if (!isCodeAtCursor(scanRes, o)) return noneContext(o);

  // Prefix = identifier characters directly before the cursor.
  let prefixStart = o;
  for (;;) {
    const size = identPartEndingAt(source, prefixStart - 1);
    if (size === 0) break;
    prefixStart -= size;
  }
  const prefix = source.slice(prefixStart, o);

  // 2) Annotation (includes the leading '@' in prefix and replaceStart).
  if (prefixStart > 0 && source.charAt(prefixStart - 1) === '@') {
    // '@' must be a code character (e.g. not inside a string -- already
    // guaranteed by the cursor mask check, but check the '@' itself too).
    if (scanRes.mask[prefixStart - 1] === 1) {
      return {
        kind: 'annotation',
        prefix: '@' + prefix,
        receiver: null,
        replaceStart: prefixStart - 1
      };
    }
  }

  // 3) Member access: an identifier chain before a dot.
  if (prefixStart > 0 && source.charAt(prefixStart - 1) === '.') {
    // Only horizontal whitespace may sit around the dot; never scan across a
    // line break into a previous statement's receiver.
    const isHSpace = (ch) => ch === ' ' || ch === '\t';
    let j = prefixStart - 2;
    while (j >= 0 && isHSpace(source.charAt(j))) j -= 1;
    const end = j + 1;
    let chainStart = end;
    let cursor = j;
    let found = false;
    while (cursor >= 0) {
      let k = cursor;
      while (k >= 0) {
        const size = identPartEndingAt(source, k);
        if (size === 0) break;
        k -= size;
      }
      if (k === cursor) break;
      chainStart = k + 1;
      found = true;
      let p = k;
      while (p >= 0 && isHSpace(source.charAt(p))) p -= 1;
      if (p >= 0 && source.charAt(p) === '.') {
        cursor = p - 1;
        while (cursor >= 0 && isHSpace(source.charAt(cursor))) cursor -= 1;
      } else {
        break;
      }
    }
    const receiver = found ? source.slice(chainStart, end).replace(/[ \t]+/g, '') : '';
    return { kind: 'member', prefix, receiver, replaceStart: prefixStart };
  }

  // 4) Import list: `from <module> import <names...>` anchored at line start.
  const lineStart = source.lastIndexOf('\n', o - 1) + 1;
  const lineBefore = source.slice(lineStart, o);
  const importMatch = /^\s*from\s+(\S+)\s+import\s+([\p{L}\p{N}_]*(?:\s*,\s*[\p{L}\p{N}_]*)*)$/u.exec(lineBefore);
  if (importMatch) {
    return { kind: 'import', prefix, receiver: importMatch[1], replaceStart: prefixStart };
  }

  // 5) Everything else is top-level.
  return { kind: 'top', prefix, receiver: null, replaceStart: prefixStart };
}

function makeCandidate(label, kind, detail, insertText, documentation, sortGroup) {
  return {
    label,
    kind,
    detail: detail || '',
    insertText: insertText === undefined ? null : insertText,
    documentation: documentation || null,
    sortGroup
  };
}

function stdNamespaceDocumentation(tables, ns) {
  const full = 'std.' + ns;
  const entries = (tables.STD_APIS && tables.STD_APIS[full]) || [];
  return 'Jadeer 标准库子命名空间 `' + full + '`。成员：' +
    entries.map((e) => '`' + e.name + '`').join('、') + '。';
}

function apiCandidate(tables, entry, sortGroup) {
  const isType = entry.name === 'CancelledError';
  return makeCandidate(
    entry.name,
    isType ? 'type' : 'function',
    entry.namespace === 'builtin' ? entry.signature : entry.namespace + '.' + entry.name,
    isType ? null : entry.insert,
    (tables.API_DOCS && tables.API_DOCS[entry.name]) || entry.doc || null,
    sortGroup
  );
}

function symbolCandidate(symbol, sortGroup) {
  let kind = symbol.kind;
  if (kind === 'const' || kind === 'variable') kind = 'variable';
  else if (kind === 'property') kind = 'field';
  else if (kind === 'signal') kind = 'method';
  return makeCandidate(
    symbol.name,
    kind,
    symbol.signature || '',
    null,
    symbol.doc || null,
    sortGroup
  );
}

/** Turn a completion context into candidates (≤ maxItems, local symbols kept first). */
function getCompletionCandidates(context, symbolIndex, tables, options) {
  if (!context || typeof context !== 'object') return [];
  const t = tables && typeof tables === 'object' ? tables : defaultTables;
  const opts = options && typeof options === 'object' ? options : {};
  let maxItems = MAX_COMPLETION_ITEMS;
  if (typeof opts.maxItems === 'number' && Number.isFinite(opts.maxItems)) {
    maxItems = Math.max(0, Math.floor(opts.maxItems));
  }
  if (maxItems === 0) return [];

  const list = [];
  const symbols = symbolIndex && Array.isArray(symbolIndex.symbols) ? symbolIndex.symbols : [];

  if (context.kind === 'annotation') {
    for (const a of t.ANNOTATIONS || []) {
      let doc = 'Jadeer 注解 `' + a + '`。';
      if (a === '@export') doc = '`@export`：标注实例字段（仅此一种注解，无参数）。字段必须有初始化器且类型可序列化；只产生 `is_export` 元数据，不改变普通读写。';
      else if (a === '@tool') doc = '`@tool`：把模块级函数/方法暴露为工具元数据（配合 `##` 文档注释的 `@param` / `@return`）。不改变普通调用语义；不适用于接口成员/抽象方法。';
      // insertText omits the '@': VS Code replaces the word range after '@',
      // so inserting '@export' there would duplicate the '@'.
      list.push(makeCandidate(a, 'annotation', 'Jadeer 注解', String(a).replace(/^@/, ''), doc, '0_keyword'));
    }
  } else if (context.kind === 'member') {
    const receiver = typeof context.receiver === 'string' ? context.receiver : '';
    if (receiver === 'std') {
      const names = (t.STD_NAMESPACES && t.STD_NAMESPACES.std) || [];
      for (const ns of names) {
        list.push(makeCandidate(ns, 'type', 'std 子命名空间 std.' + ns, null, stdNamespaceDocumentation(t, ns), '1_type'));
      }
    } else if (t.STD_APIS && Object.prototype.hasOwnProperty.call(t.STD_APIS, receiver)) {
      for (const entry of t.STD_APIS[receiver]) list.push(apiCandidate(t, entry, entry.name === 'CancelledError' ? '1_type' : '2_api'));
    } else if (receiver === 'self') {
      const offset = typeof context.replaceStart === 'number' ? context.replaceStart : 0;
      let chainNames = [];
      try { chainNames = enclosingChain(symbolIndex, offset).map((s) => s.name); } catch (_) { chainNames = []; }
      if (chainNames.length > 0) {
        const container = chainNames[0];
        for (const s of symbols) {
          if (!s || s.container !== container) continue;
          if (!SELF_MEMBER_KINDS[s.kind]) continue;
          list.push(symbolCandidate(s, '3_local'));
        }
      }
      list.push(makeCandidate('super', 'keyword', 'super', null, (t.KEYWORD_DOCS && t.KEYWORD_DOCS.super) || null, '0_keyword'));
    } else {
      for (const m of t.CONTAINER_METHODS || []) {
        list.push(makeCandidate(m.name, 'method', m.owner + '.' + m.name, m.insert, m.doc || null, '2_api'));
      }
    }
  } else if (context.kind === 'import') {
    const mod = typeof context.receiver === 'string' ? context.receiver : '';
    if (t.STD_APIS && Object.prototype.hasOwnProperty.call(t.STD_APIS, mod)) {
      for (const entry of t.STD_APIS[mod]) list.push(apiCandidate(t, entry, entry.name === 'CancelledError' ? '1_type' : '2_api'));
    } else {
      for (const s of symbols) {
        if (!s || s.container !== null) continue;
        if (!MODULE_LEVEL_KINDS[s.kind]) continue;
        list.push(symbolCandidate(s, '3_local'));
      }
    }
  } else if (context.kind === 'top') {
    for (const k of t.KEYWORDS || []) {
      list.push(makeCandidate(k, 'keyword', 'Jadeer 关键字', null, (t.KEYWORD_DOCS && t.KEYWORD_DOCS[k]) || null, '0_keyword'));
    }
    const seenTypes = new Set();
    for (const ty of t.TYPES || []) {
      if (ty.indexOf('.') !== -1) continue; // qualified std.async.CancelledError is not a top-level name
      if (seenTypes.has(ty)) continue;
      seenTypes.add(ty);
      list.push(makeCandidate(ty, 'type', 'Jadeer 类型', null, (t.TYPE_DOCS && t.TYPE_DOCS[ty]) || null, '1_type'));
    }
    for (const fn of t.BUILTIN_FUNCTIONS || []) list.push(apiCandidate(t, fn, '2_api'));
    for (const ns of Object.keys(t.STD_APIS || {})) {
      for (const entry of t.STD_APIS[ns]) list.push(apiCandidate(t, entry, entry.name === 'CancelledError' ? '1_type' : '2_api'));
    }
    for (const s of symbols) {
      if (!s || s.container !== null) continue;
      if (!MODULE_LEVEL_KINDS[s.kind]) continue;
      list.push(symbolCandidate(s, '3_local'));
    }
  }

  if (list.length <= maxItems) return list;

  // Truncate: local symbols always survive first.
  const locals = [];
  const others = [];
  for (const c of list) (c.sortGroup === '3_local' ? locals : others).push(c);
  if (locals.length >= maxItems) return locals.slice(0, maxItems);
  return locals.concat(others.slice(0, maxItems - locals.length));
}

module.exports = {
  getCompletionContext,
  getCompletionCandidates,
  MAX_COMPLETION_ITEMS
};
