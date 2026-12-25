'use strict';

// Hover info for the current document (pure markdown strings, no vscode).
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.6.

const defaultTables = require('./tokenLists');
const { scan, scanTokenAt, isCodeAtCursor } = require('./scanner');
const { symbolsByName } = require('./symbols');

const CODE_FENCE = '```jadeer\n';

function fence(signature) {
  return CODE_FENCE + signature + '\n```';
}

function trimDoc(doc, max) {
  if (!doc) return '';
  const limit = max || 1200;
  return doc.length > limit ? doc.slice(0, limit) + '…' : doc;
}

function localSymbolMarkdown(sym) {
  let md = fence(sym.signature || (sym.kind + ' ' + sym.name));
  const where = [];
  if (sym.container) {
    where.push('属于 ' + (sym.containerKind || 'container') + ' `' + sym.container + '`');
  } else {
    where.push('模块级 ' + sym.kind);
  }
  if (sym.isStatic) where.push('static');
  if (sym.isAsync) where.push('async');
  if (sym.isAbstract) where.push('abstract');
  where.push('`' + sym.kind + '`');
  md += '\n\n' + where.join(' · ');
  if (sym.doc) md += '\n\n' + trimDoc(sym.doc);
  return md;
}

function apiEntryMarkdown(entry) {
  const ns = entry.namespace;
  const code = ns === 'builtin' ? entry.signature : ns + '.' + entry.signature;
  let md = fence(code);
  md += '\n\n' + (ns === 'builtin' ? '内建函数' : '命名空间 `' + ns + '`');
  if (entry.doc) md += '\n\n' + trimDoc(entry.doc);
  return md;
}

function methodMarkdown(entry) {
  let md = fence(entry.owner + '.' + entry.signature);
  md += '\n\n' + '`' + entry.owner + '` 的' + (entry.owner === 'signal' ? ' signal 操作' : '内建方法');
  if (entry.doc) md += '\n\n' + trimDoc(entry.doc);
  return md;
}

function namespaceMarkdown(tables, ns) {
  const full = 'std.' + ns;
  const entries = (tables.STD_APIS && tables.STD_APIS[full]) || [];
  let md = fence(full) + '\n\nJadeer 标准库子命名空间 `' + full + '`。';
  for (const e of entries) {
    const sig = full + '.' + e.signature;
    const firstLine = String(e.doc || '').split('\n')[0];
    md += '\n\n- `' + sig + '`' + (firstLine ? ' — ' + firstLine : '');
  }
  return md;
}

function stdOverviewMarkdown(tables) {
  const names = (tables.STD_NAMESPACES && tables.STD_NAMESPACES.std) || [];
  let md = fence('std') + '\n\nJadeer 标准库命名空间 `std`。子命名空间：';
  md += names.map((n) => '`std.' + n + '`').join('、') + '。';
  for (const n of names) {
    const entries = (tables.STD_APIS && tables.STD_APIS['std.' + n]) || [];
    md += '\n\n- `std.' + n + '`：' + entries.map((e) => '`' + e.name + '`').join('、');
  }
  return md;
}

function getHoverInfo(source, scanResult, offset, symbolIndex) {
  if (typeof source !== 'string') {
    throw new TypeError('getHoverInfo(source, scanResult, offset, symbolIndex): source must be a string');
  }
  if (typeof offset !== 'number' || !Number.isFinite(offset)) return null;
  const o = Math.floor(offset);
  if (o < 0 || o > source.length) return null;
  let scanRes = scanResult;
  if (!scanRes || !scanRes.mask || typeof scanRes.mask.length !== 'number' || !Array.isArray(scanRes.tokens)) {
    scanRes = scan(source);
  }
  // mask protection: strings / comments / numeric literals are not code.
  if (!isCodeAtCursor(scanRes, o)) return null;
  if (o >= source.length) return null;
  const token = scanTokenAt(scanRes, o);
  if (!token) return null;
  if (token.type !== 'identifier' && token.type !== 'keyword' && token.type !== 'annotation') return null;

  const tables = defaultTables;
  const text = token.text;
  const range = { start: token.start, end: token.end };
  const result = (markdown) => (markdown ? { range, markdown } : null);

  // a. local symbols (first declaration wins)
  if (token.type === 'identifier') {
    const local = symbolsByName(symbolIndex, text);
    if (local.length > 0) return result(localSymbolMarkdown(local[0]));
  }

  // std namespace tokens (std, std.fs, std.env, std.async). Note that `async`
  // is also a keyword token, so both identifier and keyword tokens qualify.
  if (token.type === 'identifier' || token.type === 'keyword') {
    const namespaces = (tables.STD_NAMESPACES && tables.STD_NAMESPACES.std) || [];
    if (namespaces.indexOf(text) !== -1) {
      const before = source.slice(Math.max(0, token.start - 40), token.start);
      if (/(?:^|[^\w.])std\s*\.\s*$/.test(before)) {
        return result(namespaceMarkdown(tables, text));
      }
    }
    if (text === 'std') return result(stdOverviewMarkdown(tables));
  }

  // b. builtin functions + std APIs
  for (const entry of tables.BUILTIN_FUNCTIONS) {
    if (entry.name === text) return result(apiEntryMarkdown(entry));
  }
  const nsKeys = Object.keys(tables.STD_APIS);
  for (const ns of nsKeys) {
    for (const entry of tables.STD_APIS[ns]) {
      if (entry.name === text) return result(apiEntryMarkdown(entry));
    }
  }

  // c. container / signal methods
  for (const entry of tables.CONTAINER_METHODS) {
    if (entry.name === text) return result(methodMarkdown(entry));
  }

  // d. types / exceptions
  if (Object.prototype.hasOwnProperty.call(tables.TYPE_DOCS, text)) {
    return result(fence(text) + '\n\n' + tables.TYPE_DOCS[text]);
  }

  // e. keywords
  if (token.type === 'keyword' && Object.prototype.hasOwnProperty.call(tables.KEYWORD_DOCS, text)) {
    return result(fence(text) + '\n\n' + tables.KEYWORD_DOCS[text]);
  }

  // f. annotations
  if (token.type === 'annotation' && tables.ANNOTATIONS.indexOf(text) !== -1) {
    if (text === '@export') {
      return result(fence('@export') + '\n\n`@export` 注解：标注实例字段，使其携带 `is_export` 元数据（仅此作用，不改变普通读写行为）。字段必须有初始化器，类型必须可序列化。无参数；不能与 `@tool` 混用。');
    }
    if (text === '@tool') {
      return result(fence('@tool') + '\n\n`@tool` 注解：把函数/方法暴露为工具元数据（配合紧邻的 `##` 文档注释中的 `@param` / `@return`）。不改变普通调用语义；不适用于接口成员/抽象方法。无参数。');
    }
  }

  return null;
}

module.exports = { getHoverInfo };
