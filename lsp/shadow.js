'use strict';

// Shadow workspace + isolated single-file workspace helpers (§6.6).
// All writes go to a fresh `os.tmpdir()/jadeer-lsp-*` directory; the user's
// project tree is only read. Symlinks/junctions are never followed.
//
// Temp directories are tracked in a TempRegistry so that shutdown/exit can
// make a bounded synchronous cleanup attempt even while async jobs unwind.

const fs = require('fs');
const os = require('os');
const path = require('path');
const { MAX_SHADOW_FILES, MAX_SHADOW_BYTES } = require('./config');

const TEMP_PREFIX = 'jadeer-lsp-';
const SKIP_DIR_NAMES = new Set(['.git', 'node_modules']);

class ShadowError extends Error {
  constructor(code, message) {
    super(message);
    this.name = 'ShadowError';
    this.code = code;
  }
}

/** True when `p` is strictly inside directory `base` (lexical, resolved). */
function isPathInside(base, p) {
  const rel = path.relative(path.resolve(base), path.resolve(p));
  return rel !== '' && rel !== '..' && !rel.startsWith('..' + path.sep) && !path.isAbsolute(rel);
}

/**
 * Lexical relative path of `target` under `root` (native separators), or null
 * when `target` is not inside `root`. On Windows the comparison is
 * case-insensitive (returns the relative path from the resolved target).
 */
function relativeInside(root, target) {
  if (typeof root !== 'string' || typeof target !== 'string' || root.length === 0 || target.length === 0) return null;
  const rAbs = path.resolve(root);
  const tAbs = path.resolve(target);
  const ci = process.platform === 'win32';
  const rCmp = ci ? rAbs.toLowerCase() : rAbs;
  const tCmp = ci ? tAbs.toLowerCase() : tAbs;
  if (tCmp === rCmp) return '';
  const prefix = rCmp.endsWith(path.sep) ? rCmp : rCmp + path.sep;
  if (!tCmp.startsWith(prefix)) return null;
  return tAbs.slice(rAbs.length + 1);
}

class TempRegistry {
  constructor(options) {
    const opts = options || {};
    this.dirs = new Set();
    this._log = typeof opts.log === 'function' ? opts.log : null;
  }

  add(dir) {
    this.dirs.add(dir);
  }

  remove(dir) {
    this.dirs.delete(dir);
  }

  has(dir) {
    return this.dirs.has(dir);
  }

  size() {
    return this.dirs.size;
  }

  list() {
    return Array.from(this.dirs);
  }

  /** Best-effort synchronous cleanup used right before process exit. */
  cleanupAllSync(log) {
    const logger = typeof log === 'function' ? log : this._log;
    for (const dir of Array.from(this.dirs)) {
      try {
        fs.rmSync(dir, { recursive: true, force: true, maxRetries: 2 });
        this.dirs.delete(dir);
      } catch (err) {
        if (logger) logger('warn', 'cannot remove temp dir synchronously: ' + dir + ' (' + ((err && err.code) || err) + ')');
      }
    }
  }
}

async function removeDir(dir, log) {
  try {
    await fs.promises.rm(dir, { recursive: true, force: true, maxRetries: 2 });
    return true;
  } catch (err) {
    if (typeof log === 'function') log('warn', 'temp dir cleanup failed: ' + dir + ' (' + ((err && err.code) || err) + ')');
    return false;
  }
}

function throwIfAborted(signal) {
  if (signal && signal.aborted) throw new ShadowError('cancelled', 'workspace materialization aborted');
}

function makeWorkspace(dir, entry, extra, registry, log) {
  let cleaned = false;
  return Object.assign({
    dir,
    entry,
    async cleanup() {
      if (cleaned) return;
      cleaned = true;
      const ok = await removeDir(dir, log);
      if (ok && registry) registry.remove(dir);
    },
    cleanupSync() {
      try {
        fs.rmSync(dir, { recursive: true, force: true, maxRetries: 2 });
        cleaned = true;
        if (registry) registry.remove(dir);
      } catch (_) { /* registry keeps the dir for a later retry */ }
    }
  }, extra);
}

/** Map a path inside the shadow back to the real project root, or null. */
function mapBack(file, tempRoot, realRoot) {
  const rel = relativeInside(tempRoot, file);
  return rel === null ? null : path.resolve(realRoot, rel);
}

/** True when `rel` is a plain relative path that cannot escape its base directory. */
function isSafeShadowRelative(rel) {
  if (typeof rel !== 'string' || rel.length === 0) return false;
  if (path.isAbsolute(rel)) return false;
  if (process.platform === 'win32' && /^[A-Za-z]:/.test(rel)) return false;
  const normalized = path.normalize(rel);
  if (normalized === '..' || normalized.startsWith('..' + path.sep)) return false;
  return true;
}

/**
 * Read-only pre-scan of the candidate files of a shadow workspace (PF-I):
 * walks the project root (skipping symlinks/junctions and .git/node_modules
 * at any depth, counting only regular *.jde files) WITHOUT copying anything
 * and before any temp directory is created.
 *
 * Count is checked while walking (a 4001-file tree aborts without any stat);
 * sizes are then added in bounded parallel batches and checked against
 * maxBytes. Throws ShadowError('shadow-limit' | 'copy-failed' | 'cancelled').
 */
async function scanShadowCandidates(root, limits, signal) {
  const files = [];
  const stack = [root];
  while (stack.length > 0) {
    throwIfAborted(signal);
    const current = stack.pop();
    let entries;
    try {
      entries = await fs.promises.readdir(current, { withFileTypes: true });
    } catch (err) {
      throw new ShadowError('copy-failed', 'cannot read directory ' + current + ': ' + ((err && err.code) || err));
    }
    for (const ent of entries) {
      if (ent.isSymbolicLink()) continue; // never follow symlinks / junctions
      const src = path.join(current, ent.name);
      if (ent.isDirectory()) {
        if (SKIP_DIR_NAMES.has(ent.name.toLowerCase())) continue;
        stack.push(src);
        continue;
      }
      if (!ent.isFile()) continue;
      if (!ent.name.toLowerCase().endsWith('.jde')) continue;
      files.push(src);
      if (files.length > limits.maxFiles) {
        throw new ShadowError('shadow-limit', 'shadow workspace exceeds limits (files=' + files.length + ' > ' + limits.maxFiles + ')');
      }
    }
  }
  let bytes = 0;
  const batchSize = 64;
  for (let i = 0; i < files.length; i += batchSize) {
    throwIfAborted(signal);
    const batch = files.slice(i, i + batchSize);
    const stats = await Promise.all(batch.map(async (src) => {
      try {
        return await fs.promises.stat(src);
      } catch (err) {
        throw new ShadowError('copy-failed', 'cannot stat ' + src + ': ' + ((err && err.code) || err));
      }
    }));
    for (const st of stats) {
      if (!st.isFile()) continue;
      bytes += st.size;
      if (bytes > limits.maxBytes) {
        throw new ShadowError('shadow-limit', 'shadow workspace exceeds limits (bytes=' + bytes + ' > ' + limits.maxBytes + ')');
      }
    }
  }
  return { files, bytes };
}

/**
 * Create a shadow copy of project root `root` at a fresh temp directory.
 *
 * Preferred call: materialize({ root, entryRelPath, overlayDocs, limits, log, registry, signal })
 * Positional form (contract pseudo signature): materialize(root, entryRelPath, overlayDocs, limits)
 *
 * overlayDocs: [{ relativePath, text }]; limits: { maxFiles, maxBytes }.
 * Only regular *.jde files are copied (symlinks and .git/node_modules are
 * skipped); overlays overwrite copied files (or add new ones) preserving the
 * relative directory structure. Throws ShadowError on limit/copy/abort.
 */
async function materialize(options, positionalEntryRelPath, positionalOverlays, positionalLimits) {
  let o;
  if (typeof options === 'string') {
    o = {
      root: options,
      entryRelPath: positionalEntryRelPath,
      overlayDocs: positionalOverlays,
      limits: positionalLimits
    };
  } else {
    o = options || {};
  }
  if (typeof o.root !== 'string' || o.root.length === 0) throw new ShadowError('invalid-root', 'materialize requires a root directory');
  const root = path.resolve(o.root);
  const entryRelPath = o.entryRelPath;
  if (typeof entryRelPath !== 'string' || entryRelPath.length === 0) throw new ShadowError('invalid-entry', 'entryRelPath must be a non-empty string');
  const overlayDocs = Array.isArray(o.overlayDocs) ? o.overlayDocs : [];
  const limits = {
    maxFiles: o.limits && typeof o.limits.maxFiles === 'number' ? o.limits.maxFiles : MAX_SHADOW_FILES,
    maxBytes: o.limits && typeof o.limits.maxBytes === 'number' ? o.limits.maxBytes : MAX_SHADOW_BYTES
  };
  const log = typeof o.log === 'function' ? o.log : null;
  const registry = o.registry || null;
  const signal = o.signal || null;

  throwIfAborted(signal);
  if (!isSafeShadowRelative(entryRelPath)) throw new ShadowError('shadow-escape', 'entry path escapes the temp directory');

  // Validate overlays and account for them in the limit budget BEFORE any
  // directory is created or any byte is copied.
  let overlayBytes = 0;
  for (const ov of overlayDocs) {
    throwIfAborted(signal);
    if (!ov || typeof ov.relativePath !== 'string' || typeof ov.text !== 'string' || ov.relativePath.length === 0) {
      throw new ShadowError('invalid-overlay', 'overlay document requires relativePath and text');
    }
    if (!isSafeShadowRelative(ov.relativePath)) throw new ShadowError('shadow-escape', 'overlay path escapes the temp directory');
    overlayBytes += Buffer.byteLength(ov.text, 'utf8');
  }
  if (overlayDocs.length > limits.maxFiles || overlayBytes > limits.maxBytes) {
    throw new ShadowError('shadow-limit', 'shadow workspace exceeds limits with overlays (files=' + overlayDocs.length + ', bytes=' + overlayBytes + ')');
  }

  // PF-I: read-only pre-scan of every candidate (count + inflated size) before
  // any temp dir is created or any file is copied. A 4001-file tree aborts
  // during the walk without reading a single file.
  const scan = await scanShadowCandidates(root, {
    maxFiles: limits.maxFiles - overlayDocs.length,
    maxBytes: limits.maxBytes - overlayBytes
  }, signal);
  throwIfAborted(signal);

  const dir = await fs.promises.mkdtemp(path.join(os.tmpdir(), TEMP_PREFIX));
  if (registry) registry.add(dir);
  const counter = { files: 0, bytes: 0 };

  try {
    // Copy phase: only the files already counted by the pre-scan are read.
    for (const src of scan.files) {
      throwIfAborted(signal);
      const rel = path.relative(root, src);
      const dest = path.resolve(dir, rel);
      if (!isPathInside(dir, dest)) throw new ShadowError('shadow-escape', 'shadow destination escapes the temp directory');
      let data;
      try {
        data = await fs.promises.readFile(src);
      } catch (err) {
        throw new ShadowError('copy-failed', 'cannot read ' + src + ': ' + ((err && err.code) || err));
      }
      counter.files += 1;
      counter.bytes += data.length;
      // Re-check with the actual copied bytes (guards against files growing
      // between the pre-scan stat and the read).
      if (counter.files + overlayDocs.length > limits.maxFiles || counter.bytes + overlayBytes > limits.maxBytes) {
        throw new ShadowError('shadow-limit', 'shadow workspace exceeds limits (files=' + (counter.files + overlayDocs.length) + ', bytes=' + (counter.bytes + overlayBytes) + ')');
      }
      try {
        await fs.promises.mkdir(path.dirname(dest), { recursive: true });
        await fs.promises.writeFile(dest, data);
      } catch (err) {
        throw new ShadowError('copy-failed', 'cannot write shadow file: ' + ((err && err.code) || err));
      }
    }

    for (const ov of overlayDocs) {
      throwIfAborted(signal);
      const dest = path.resolve(dir, ov.relativePath);
      if (!isPathInside(dir, dest)) throw new ShadowError('shadow-escape', 'overlay path escapes the temp directory');
      const bytes = Buffer.byteLength(ov.text, 'utf8');
      counter.files += 1;
      counter.bytes += bytes;
      if (counter.files > limits.maxFiles || counter.bytes > limits.maxBytes) {
        throw new ShadowError('shadow-limit', 'shadow workspace exceeds limits with overlays (files=' + counter.files + ', bytes=' + counter.bytes + ')');
      }
      try {
        await fs.promises.mkdir(path.dirname(dest), { recursive: true });
        await fs.promises.writeFile(dest, ov.text, 'utf8');
      } catch (err) {
        throw new ShadowError('copy-failed', 'cannot write overlay: ' + ((err && err.code) || err));
      }
    }

    const entry = path.resolve(dir, entryRelPath);
    if (!isPathInside(dir, entry)) throw new ShadowError('shadow-escape', 'entry path escapes the temp directory');
    return makeWorkspace(dir, entry, {
      mode: 'shadow',
      root,
      entryRelPath,
      files: counter.files,
      bytes: counter.bytes
    }, registry, log);
  } catch (err) {
    const ok = await removeDir(dir, log);
    if (ok && registry) registry.remove(dir);
    if (err instanceof ShadowError) throw err;
    throw new ShadowError('copy-failed', String((err && err.message) || err));
  }
}

/**
 * Create an isolated temp workspace holding exactly one buffer file.
 * Used for untitled documents, deleted files and dirty single-file documents.
 */
async function createIsolatedWorkspace(options) {
  const o = options || {};
  const name = typeof o.name === 'string' && o.name.length > 0 ? o.name : 'main.jde';
  if (name !== path.basename(name) || name === '.' || name === '..') {
    throw new ShadowError('invalid-entry', 'isolated workspace name must be a plain basename');
  }
  const text = typeof o.text === 'string' ? o.text : '';
  const log = typeof o.log === 'function' ? o.log : null;
  const registry = o.registry || null;
  const signal = o.signal || null;
  throwIfAborted(signal);
  const dir = await fs.promises.mkdtemp(path.join(os.tmpdir(), TEMP_PREFIX));
  if (registry) registry.add(dir);
  try {
    throwIfAborted(signal);
    const entry = path.join(dir, name);
    await fs.promises.writeFile(entry, text, 'utf8');
    return makeWorkspace(dir, entry, {
      mode: 'isolated',
      files: 1,
      bytes: Buffer.byteLength(text, 'utf8')
    }, registry, log);
  } catch (err) {
    const ok = await removeDir(dir, log);
    if (ok && registry) registry.remove(dir);
    if (err instanceof ShadowError) throw err;
    throw new ShadowError('copy-failed', String((err && err.message) || err));
  }
}

module.exports = {
  TEMP_PREFIX,
  SKIP_DIR_NAMES,
  ShadowError,
  TempRegistry,
  isPathInside,
  relativeInside,
  mapBack,
  isSafeShadowRelative,
  scanShadowCandidates,
  materialize,
  createIsolatedWorkspace,
  removeDir,
  throwIfAborted
};
