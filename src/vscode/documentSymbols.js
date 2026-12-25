'use strict';

// Document outline tree built from the flat symbol index.
// Contract: docs/JADEER_VSCODE_TOOLKIT_CONTRACT.md §4.8.

const { indexSymbols } = require('./symbols');

const CONTAINER_KINDS = { class: true, trait: true, interface: true, enum: true };

function getDocumentSymbols(source, scanResult, options) {
  if (typeof source !== 'string') {
    throw new TypeError('getDocumentSymbols(source, scanResult): source must be a string');
  }
  const index = indexSymbols(source, scanResult, options);
  const starts = index._lineStarts;
  const lineCount = index._lineCount;
  const textLen = typeof index._textLength === 'number' ? index._textLength : source.length;
  const rawLines = source.slice(0, textLen).split('\n');

  function lineEndCharacter(line) {
    if (line < 0 || line >= rawLines.length) return 0;
    let t = rawLines[line];
    if (t.length > 0 && t.charCodeAt(t.length - 1) === 13) t = t.slice(0, -1);
    return t.length;
  }

  const roots = [];
  const nodes = []; // parallel to index.symbols
  const lastContainerByName = new Map(); // `${kind}|${name}` → DocSymbol

  for (let k = 0; k < index.symbols.length; k++) {
    const sym = index.symbols[k];
    if (!sym) continue;
    let headerLine = typeof sym.headerLine === 'number' && sym.headerLine >= 0 ? sym.headerLine : 0;
    if (headerLine >= lineCount) headerLine = Math.max(0, lineCount - 1);
    let blockStartLine = typeof sym.blockStartLine === 'number' ? sym.blockStartLine : headerLine;
    let blockEndLine = typeof sym.blockEndLine === 'number' ? sym.blockEndLine : headerLine;
    if (!Number.isFinite(blockStartLine) || blockStartLine < 0) blockStartLine = headerLine;
    if (blockStartLine > headerLine) blockStartLine = headerLine;
    if (!Number.isFinite(blockEndLine) || blockEndLine < headerLine) blockEndLine = headerLine;
    if (blockEndLine >= lineCount) blockEndLine = Math.max(0, lineCount - 1);
    if (blockStartLine >= lineCount) blockStartLine = Math.max(0, lineCount - 1);

    const lineStartAbs = starts[headerLine] || 0;
    const nameRange = sym.nameRange || { start: lineStartAbs, end: lineStartAbs + String(sym.name || '').length };
    const selStartChar = Math.max(0, nameRange.start - lineStartAbs);
    const selEndChar = Math.max(selStartChar, nameRange.end - lineStartAbs);

    const node = {
      name: String(sym.name),
      kind: sym.kind,
      range: {
        startLine: blockStartLine,
        startCharacter: 0,
        endLine: blockEndLine,
        endCharacter: lineEndCharacter(blockEndLine)
      },
      selectionRange: {
        startLine: headerLine,
        startCharacter: selStartChar,
        endLine: headerLine,
        endCharacter: selEndChar
      },
      children: []
    };
    nodes.push(node);

    if (sym.container === null || sym.container === undefined) {
      roots.push(node);
    } else {
      const key = String(sym.containerKind) + '|' + String(sym.container);
      const parent = lastContainerByName.get(key);
      if (parent) parent.children.push(node);
      else roots.push(node);
    }
    if (CONTAINER_KINDS[sym.kind]) {
      lastContainerByName.set(String(sym.kind) + '|' + String(sym.name), node);
    }
  }

  return roots;
}

module.exports = { getDocumentSymbols };
