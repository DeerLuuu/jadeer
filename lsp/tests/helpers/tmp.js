'use strict';

// Temp fixture helpers. Test fixtures use a distinct prefix so they can never
// be confused with the server's managed `jadeer-lsp-*` shadow directories.

const crypto = require('crypto');
const fs = require('fs');
const os = require('os');
const path = require('path');
const url = require('url');

const REPO_ROOT = path.resolve(__dirname, '..', '..', '..');
const FIXTURES_DIR = path.resolve(__dirname, '..', 'fixtures');
const NATIVE_CLI = process.platform === 'win32'
  ? path.join(REPO_ROOT, 'build', 'Release', 'jadeer.exe')
  : path.join(REPO_ROOT, 'build', 'Release', 'jadeer');

function makeTempDir(prefix) {
  return fs.mkdtempSync(path.join(os.tmpdir(), prefix || 'jadeer-test-fixture-'));
}

function removeDir(dir) {
  try {
    fs.rmSync(dir, { recursive: true, force: true, maxRetries: 3 });
  } catch (_) { /* best effort */ }
}

function writeFile(file, text) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, text, 'utf8');
  return file;
}

function sha256(buffer) {
  return crypto.createHash('sha256').update(buffer).digest('hex');
}

/** Recursive snapshot of every file under root: sorted [{ path, sha256, size }]. */
function snapshotTree(root) {
  const out = [];
  function walk(dir) {
    const entries = fs.readdirSync(dir, { withFileTypes: true });
    entries.sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
    for (const ent of entries) {
      const p = path.join(dir, ent.name);
      if (ent.isDirectory()) walk(p);
      else if (ent.isFile()) {
        const data = fs.readFileSync(p);
        out.push({ path: path.relative(root, p).split(path.sep).join('/'), sha256: sha256(data), size: data.length });
      } else {
        out.push({ path: path.relative(root, p), special: true });
      }
    }
  }
  walk(root);
  return out;
}

function listNames(dir) {
  try { return fs.readdirSync(dir); } catch (_) { return []; }
}

/** Names in os.tmpdir() that start with `jadeer-lsp-` (managed shadow dirs). */
function listLspTempDirs() {
  return listNames(os.tmpdir()).filter((name) => name.startsWith('jadeer-lsp-')).sort();
}

/** New managed temp dirs that appeared since `before` and are still present. */
function leftoverLspTempDirs(before) {
  const beforeSet = new Set(before);
  return listLspTempDirs().filter((name) => !beforeSet.has(name));
}

function fileUrl(file) {
  return url.pathToFileURL(file).href;
}

function readFixture(name) {
  return fs.readFileSync(path.join(FIXTURES_DIR, name), 'utf8');
}

function nativeCliAvailable() {
  try { return fs.statSync(NATIVE_CLI).isFile(); } catch (_) { return false; }
}

module.exports = {
  REPO_ROOT,
  FIXTURES_DIR,
  NATIVE_CLI,
  makeTempDir,
  removeDir,
  writeFile,
  sha256,
  snapshotTree,
  listLspTempDirs,
  leftoverLspTempDirs,
  fileUrl,
  readFixture,
  nativeCliAvailable
};
