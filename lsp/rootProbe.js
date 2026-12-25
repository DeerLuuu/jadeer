'use strict';

// Project-root heuristic (§6.5): import resolution first, then nearest
// `main.jde`, else single-file mode. Uses the shared toolkit scanner read-only
// to obtain import tokens (it does NOT re-implement any lexer).

const fs = require('fs');
const path = require('path');

let sharedScanner = null;
function defaultScan(text) {
  if (sharedScanner === null) {
    // Read-only reuse of the one scanner implementation; never copied.
    sharedScanner = require('../src/vscode/scanner');
  }
  return sharedScanner.scan(text).tokens;
}

function defaultIsFile(p) {
  try {
    return fs.statSync(p).isFile();
  } catch (_) {
    return false;
  }
}

/**
 * Read a dotted module spec starting at tokens[index].
 * Returns { spec, next } or null. Accepts leading dots (relative import) and
 * `ident ('.' ident)*`; a trailing dot is kept as part of the spec so it will
 * simply fail the isFile check.
 */
function readModuleSpec(tokens, index) {
  let i = index;
  let spec = '';
  while (i < tokens.length && tokens[i].type === 'operator' && tokens[i].text === '.') {
    spec += '.';
    i += 1;
  }
  let sawIdentifier = false;
  while (i < tokens.length && tokens[i].type === 'identifier') {
    spec += tokens[i].text;
    sawIdentifier = true;
    i += 1;
    if (i < tokens.length && tokens[i].type === 'operator' && tokens[i].text === '.') {
      spec += '.';
      i += 1;
      continue;
    }
    break;
  }
  if (!sawIdentifier) return null;
  return { spec, next: i };
}

/**
 * Extract absolute (project-root-relative) imports from the token stream.
 * Handles `from a.b import x` and `import a.b as c`; drops relative imports
 * (starting with '.') and `std` / `std.*` built-ins.
 */
function extractAbsoluteImports(text, scanImpl) {
  let tokens;
  try {
    tokens = typeof scanImpl === 'function' ? scanImpl(text) : defaultScan(text);
  } catch (_) {
    return [];
  }
  if (!Array.isArray(tokens)) return [];
  const specs = [];
  for (let i = 0; i < tokens.length; i++) {
    const t = tokens[i];
    if (!t || t.type !== 'keyword') continue;
    if (t.text === 'from') {
      const r = readModuleSpec(tokens, i + 1);
      if (r && r.next < tokens.length && tokens[r.next].type === 'keyword' && tokens[r.next].text === 'import') {
        specs.push(r.spec);
        i = r.next; // skip the `import` keyword that closes the from-clause
      }
      continue;
    }
    if (t.text === 'import') {
      const r = readModuleSpec(tokens, i + 1);
      if (r) {
        specs.push(r.spec);
        i = r.next - 1;
      }
    }
  }
  const seen = new Set();
  const absolute = [];
  for (const spec of specs) {
    if (typeof spec !== 'string' || spec.length === 0) continue;
    if (spec.startsWith('.')) continue;
    if (spec === 'std' || spec.startsWith('std.')) continue;
    if (seen.has(spec)) continue;
    seen.add(spec);
    absolute.push(spec);
  }
  return absolute;
}

/** Ancestor directories of a file: its dir, then parents, at most `maxLevels`. */
function ancestorsOf(fsPath, maxLevels) {
  const limit = typeof maxLevels === 'number' && maxLevels > 0 ? maxLevels : 12;
  const list = [];
  let d = path.dirname(path.resolve(fsPath));
  for (let k = 0; k < limit; k++) {
    list.push(d);
    const parent = path.dirname(d);
    if (parent === d) break;
    d = parent;
  }
  return list;
}

/**
 * findProjectRoot(fsPath, text, options?) → absolute root dir or null.
 * options.isFile / options.scan allow deterministic unit tests.
 */
function findProjectRoot(fsPath, text, options) {
  const opts = options || {};
  const isFile = typeof opts.isFile === 'function' ? opts.isFile : defaultIsFile;
  const ancestors = ancestorsOf(fsPath, 12);
  const imports = extractAbsoluteImports(typeof text === 'string' ? text : '', opts.scan);
  if (imports.length > 0) {
    for (const d of ancestors) {
      let all = true;
      for (const m of imports) {
        const parts = m.split('.');
        const candidate = path.join.apply(path, [d].concat(parts)) + '.jde';
        if (!isFile(candidate)) {
          all = false;
          break;
        }
      }
      if (all) return d;
    }
  }
  for (const d of ancestors) {
    if (isFile(path.join(d, 'main.jde'))) return d;
  }
  return null;
}

module.exports = {
  extractAbsoluteImports,
  readModuleSpec,
  ancestorsOf,
  findProjectRoot
};
