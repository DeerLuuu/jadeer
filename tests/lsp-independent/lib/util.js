'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const crypto = require('crypto');
const { execFileSync } = require('child_process');
const url = require('url');

const REPO_ROOT = path.resolve(__dirname, '..', '..', '..');
const TMP_PREFIX = 'jadeer-lsp-';

/** file: URI for an absolute path (percent-encoded, platform-correct drive). */
function fileUri(fsPath) {
  return url.pathToFileURL(fsPath).href;
}

/** A valid file: URI that need not exist on disk (valid on Windows: drive letter). */
function virtualUri(name) {
  return url.pathToFileURL(path.join(os.tmpdir(), 'jadeer-t5-virtual', name)).href;
}

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function sha256(buffer) {
  return crypto.createHash('sha256').update(buffer).digest('hex');
}

function sha256File(file) {
  return sha256(fs.readFileSync(file));
}

/** Create an isolated test temp dir. Registered so the runner can clean up. */
const createdDirs = [];
function makeTempDir(prefix) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), prefix || 'jadeer-t5-'));
  createdDirs.push(dir);
  return dir;
}

function removeTree(dir) {
  try { fs.rmSync(dir, { recursive: true, force: true, maxRetries: 3 }); } catch (_) { /* best effort */ }
}

function cleanupTempDirs() {
  while (createdDirs.length > 0) removeTree(createdDirs.pop());
}

function writeFile(dir, rel, content, encoding) {
  const file = path.join(dir, rel);
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, content, encoding || 'utf8');
  return file;
}

/** Snapshot of a tree: relative path → { sha256, size, mtimeMs }. */
function snapshotTree(root, options) {
  const o = options || {};
  const out = {};
  const walk = (dir) => {
    let entries;
    try { entries = fs.readdirSync(dir, { withFileTypes: true }); } catch (_) { return; }
    entries.sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
    for (const ent of entries) {
      if (o.skip && o.skip.includes(ent.name)) continue;
      const full = path.join(dir, ent.name);
      if (ent.isSymbolicLink()) continue;
      if (ent.isDirectory()) { walk(full); continue; }
      if (!ent.isFile()) continue;
      const st = fs.statSync(full);
      out[path.relative(root, full).split(path.sep).join('/')] = {
        sha256: sha256File(full),
        size: st.size,
        mtimeMs: Math.floor(st.mtimeMs)
      };
    }
  };
  walk(root);
  return out;
}

function listJadeerLspTempDirs() {
  let names = [];
  try { names = fs.readdirSync(os.tmpdir()); } catch (_) { return []; }
  return names.filter((n) => n.startsWith(TMP_PREFIX)).sort();
}

/** Wait until predicate() is truthy; returns true/false. */
async function waitUntil(predicate, timeoutMs, intervalMs) {
  const started = Date.now();
  while (Date.now() - started <= timeoutMs) {
    let ok = false;
    try { ok = await predicate(); } catch (_) { ok = false; }
    if (ok) return true;
    await sleep(intervalMs || 20);
  }
  return false;
}

function withTimeout(promise, ms, label) {
  let timer;
  return Promise.race([
    Promise.resolve(promise),
    new Promise((_, reject) => {
      timer = setTimeout(() => reject(new Error('timeout after ' + ms + ' ms: ' + (label || 'operation'))), ms);
      if (timer.unref) timer.unref();
    })
  ]).finally(() => clearTimeout(timer));
}

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((res, rej) => { resolve = res; reject = rej; });
  return { promise, resolve, reject };
}

function median(numbers) {
  const a = numbers.slice().sort((x, y) => x - y);
  if (a.length === 0) return NaN;
  const mid = Math.floor(a.length / 2);
  return a.length % 2 === 1 ? a[mid] : (a[mid - 1] + a[mid]) / 2;
}

/** Working-set / RSS in MiB for a live pid (Windows tasklist or POSIX ps). */
function rssMiB(pid) {
  try {
    if (process.platform === 'win32') {
      const out = execFileSync('tasklist.exe', ['/FI', 'PID eq ' + pid, '/FO', 'CSV', '/NH'], { encoding: 'utf8', windowsHide: true });
      const line = out.split(/\r?\n/).find((l) => l.includes('"' + pid + '"'));
      if (!line) return null;
      const cols = line.match(/"([^"]*)"/g) || [];
      const mem = cols[cols.length - 1];
      if (!mem) return null;
      const kb = Number(String(mem).replace(/[^0-9]/g, ''));
      return Number.isFinite(kb) ? kb / 1024 : null;
    }
    const out = execFileSync('ps', ['-o', 'rss=', '-p', String(pid)], { encoding: 'utf8' });
    const kb = Number(out.trim());
    return Number.isFinite(kb) ? kb / 1024 : null;
  } catch (_) {
    return null;
  }
}

function loadJson(file) {
  return JSON.parse(fs.readFileSync(file, 'utf8'));
}

module.exports = {
  REPO_ROOT,
  TMP_PREFIX,
  fileUri,
  virtualUri,
  sleep,
  sha256,
  sha256File,
  makeTempDir,
  removeTree,
  cleanupTempDirs,
  writeFile,
  snapshotTree,
  listJadeerLspTempDirs,
  waitUntil,
  withTimeout,
  deferred,
  median,
  rssMiB,
  loadJson
};
