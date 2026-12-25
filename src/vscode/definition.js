'use strict';

// Same-document go-to-definition (pure data). Cross-file resolution is a
// non-goal of the pre-LSP toolkit (contract §4.7).

const { scan, scanTokenAt, isCodeAtCursor } = require('./scanner');
const { enclosingChain, symbolsByName } = require('./symbols');

function getDefinition(source, scanResult, offset, symbolIndex) {
  if (typeof source !== 'string') {
    throw new TypeError('getDefinition(source, scanResult, offset, symbolIndex): source must be a string');
  }
  if (typeof offset !== 'number' || !Number.isFinite(offset)) return null;
  const o = Math.floor(offset);
  if (o < 0 || o > source.length) return null;
  let scanRes = scanResult;
  if (!scanRes || !scanRes.mask || typeof scanRes.mask.length !== 'number' || !Array.isArray(scanRes.tokens)) {
    scanRes = scan(source);
  }
  if (!isCodeAtCursor(scanRes, o)) return null;
  if (o >= source.length) return null;
  const token = scanTokenAt(scanRes, o);
  if (!token || token.type !== 'identifier') return null;
  if (!symbolIndex || !Array.isArray(symbolIndex.symbols)) return null;
  const symbols = symbolIndex.symbols;

  // 3) On a declaration's own name → itself.
  for (const sym of symbols) {
    if (!sym || !sym.nameRange) continue;
    if (sym.nameRange.start <= o && o < sym.nameRange.end) return { symbol: sym };
  }

  const candidates = symbolsByName(symbolIndex, token.text);
  if (candidates.length === 0) return null;

  // 4a) member of the innermost enclosing container.
  let chain = [];
  try { chain = enclosingChain(symbolIndex, o); } catch (_) { chain = []; }
  if (chain.length > 0) {
    const container = chain[0];
    const hit = candidates.find((s) => s.container === container.name && s.containerKind === container.kind);
    if (hit) return { symbol: hit };
    const hitByName = candidates.find((s) => s.container === container.name);
    if (hitByName) return { symbol: hitByName };
  }
  // 4b) module-level declaration.
  const moduleLevel = candidates.find((s) => s.container === null);
  if (moduleLevel) return { symbol: moduleLevel };
  // 4c) first declaration in the file.
  return { symbol: candidates[0] };
}

module.exports = { getDefinition };
