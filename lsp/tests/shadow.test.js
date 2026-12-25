'use strict';

// lsp/shadow.js: shadow workspace materialization (§6.6) — only temp writes,
// only .jde files, no symlink following, bounded by limits, cleaned up.

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const path = require('path');

const shadow = require('../shadow');
const { makeTempDir, removeDir, writeFile, listLspTempDirs } = require('./helpers/tmp');

function listTree(root) {
  const out = [];
  (function walk(dir) {
    for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
      const p = path.join(dir, ent.name);
      if (ent.isDirectory()) walk(p);
      else out.push(path.relative(root, p).split(path.sep).join('/'));
    }
  })(root);
  out.sort();
  return out;
}

test('materialize: copies only regular .jde files, skips .git/node_modules/symlinks, applies overlays', async () => {
  const root = makeTempDir();
  let tempBefore = listLspTempDirs();
  const registry = new shadow.TempRegistry();
  try {
    writeFile(path.join(root, 'a.jde'), 'a-disk');
    writeFile(path.join(root, 'sub', 'b.jde'), 'b-disk');
    writeFile(path.join(root, 'sub', 'c.txt'), 'not jadeer');
    writeFile(path.join(root, '.hidden.jde'), 'hidden');
    writeFile(path.join(root, 'UPPER.JDE'), 'upper');
    writeFile(path.join(root, '.git', 'config.jde'), 'git-should-skip');
    writeFile(path.join(root, '.git', 'config'), 'git-config');
    writeFile(path.join(root, 'node_modules', 'pkg', 'x.jde'), 'nm-should-skip');
    writeFile(path.join(root, 'sub', 'node_modules', 'deep.jde'), 'nm-deep-skip');
    writeFile(path.join(root, 'readme.md'), 'not jadeer');

    // Symlink/junction to an external directory containing a .jde file.
    const outside = makeTempDir('jadeer-test-outside-');
    writeFile(path.join(outside, 'evil.jde'), 'outside-should-not-be-copied');
    let linkCreated = false;
    try {
      fs.symlinkSync(outside, path.join(root, 'linked'), process.platform === 'win32' ? 'junction' : 'dir');
      linkCreated = true;
    } catch (_) { /* environment may forbid symlink creation */ }

    const ws = await shadow.materialize({
      root,
      entryRelPath: 'a.jde',
      overlayDocs: [
        { relativePath: 'a.jde', text: 'a-overlay' },
        { relativePath: 'new/n.jde', text: 'new-overlay' }
      ],
      registry,
      limits: { maxFiles: 100, maxBytes: 1024 * 1024 }
    });
    try {
      assert.ok(ws.dir.startsWith(path.join(os.tmpdir(), 'jadeer-lsp-')));
      assert.equal(path.resolve(ws.entry).toLowerCase(), path.resolve(ws.dir, 'a.jde').toLowerCase());
      assert.equal(fs.readFileSync(ws.entry, 'utf8'), 'a-overlay');
      assert.equal(fs.readFileSync(path.join(ws.dir, 'sub', 'b.jde'), 'utf8'), 'b-disk');
      assert.equal(fs.readFileSync(path.join(ws.dir, '.hidden.jde'), 'utf8'), 'hidden');
      assert.equal(fs.readFileSync(path.join(ws.dir, 'UPPER.JDE'), 'utf8'), 'upper');
      assert.equal(fs.readFileSync(path.join(ws.dir, 'new', 'n.jde'), 'utf8'), 'new-overlay');
      assert.equal(fs.existsSync(path.join(ws.dir, 'sub', 'c.txt')), false);
      assert.equal(fs.existsSync(path.join(ws.dir, '.git')), false);
      assert.equal(fs.existsSync(path.join(ws.dir, 'node_modules')), false);
      assert.equal(fs.existsSync(path.join(ws.dir, 'sub', 'node_modules')), false);
      assert.equal(fs.existsSync(path.join(ws.dir, 'readme.md')), false);
      if (linkCreated) {
        assert.equal(fs.existsSync(path.join(ws.dir, 'linked')), false, 'symlinked directory must not be followed');
        assert.equal(fs.existsSync(path.join(ws.dir, 'linked', 'evil.jde')), false);
      }
      // 4 copied files + 2 overlays
      assert.equal(ws.files, 6);
      const copiedBytes = ['a-disk', 'b-disk', 'hidden', 'upper'].reduce((n, s) => n + Buffer.byteLength(s, 'utf8'), 0);
      assert.equal(ws.bytes, copiedBytes + Buffer.byteLength('a-overlay') + Buffer.byteLength('new-overlay'));
      assert.ok(registry.has(ws.dir));
      // Source tree is untouched.
      assert.equal(fs.readFileSync(path.join(root, 'a.jde'), 'utf8'), 'a-disk');

      await ws.cleanup();
      assert.equal(fs.existsSync(ws.dir), false);
      assert.equal(registry.has(ws.dir), false);
      assert.equal(registry.size(), 0);
      await ws.cleanup(); // idempotent
    } finally {
      await ws.cleanup();
      removeDir(outside);
    }
    const leaked = listLspTempDirs().filter((n) => !tempBefore.includes(n));
    assert.deepEqual(leaked, [], 'no managed temp dir may remain');
  } finally {
    removeDir(root);
  }
});

test('materialize: file-count and byte limits abort, throw shadow-limit and leave no temp directory', async () => {
  const root = makeTempDir();
  try {
    writeFile(path.join(root, 'a.jde'), '12345');
    writeFile(path.join(root, 'b.jde'), '67890');
    for (const limits of [{ maxFiles: 1, maxBytes: 1e9 }, { maxFiles: 100, maxBytes: 8 }]) {
      const registry = new shadow.TempRegistry();
      const before = listLspTempDirs();
      await assert.rejects(
        shadow.materialize({ root, entryRelPath: 'a.jde', overlayDocs: [], limits, registry }),
        (err) => err && err.code === 'shadow-limit'
      );
      assert.equal(registry.size(), 0);
      assert.deepEqual(listLspTempDirs().filter((n) => !before.includes(n)), []);
    }
    // Overlays are counted too.
    const registry = new shadow.TempRegistry();
    const before = listLspTempDirs();
    await assert.rejects(
      shadow.materialize({
        root,
        entryRelPath: 'a.jde',
        overlayDocs: [{ relativePath: 'x.jde', text: 'x' }, { relativePath: 'y.jde', text: 'y' }],
        limits: { maxFiles: 2, maxBytes: 1e9 },
        registry
      }),
      (err) => err && err.code === 'shadow-limit'
    );
    assert.equal(registry.size(), 0);
    assert.deepEqual(listLspTempDirs().filter((n) => !before.includes(n)), []);
  } finally {
    removeDir(root);
  }
});

test('materialize: overlay/entry path traversal is rejected and cleaned up', async () => {
  const root = makeTempDir();
  try {
    writeFile(path.join(root, 'a.jde'), 'a');
    for (const overlayDocs of [
      [{ relativePath: '../escape.jde', text: 'evil' }],
      [{ relativePath: '..\\escape.jde', text: 'evil' }],
      [{ relativePath: path.resolve(os.tmpdir(), 'abs-escape.jde'), text: 'evil' }],
      [{ relativePath: '', text: 'evil' }]
    ]) {
      const registry = new shadow.TempRegistry();
      const before = listLspTempDirs();
      await assert.rejects(
        shadow.materialize({ root, entryRelPath: 'a.jde', overlayDocs, registry, limits: { maxFiles: 1000, maxBytes: 1e7 } }),
        (err) => err && (err.code === 'shadow-escape' || err.code === 'invalid-overlay')
      );
      assert.equal(registry.size(), 0);
      assert.deepEqual(listLspTempDirs().filter((n) => !before.includes(n)), []);
    }
    const registry = new shadow.TempRegistry();
    await assert.rejects(
      shadow.materialize({ root, entryRelPath: '../outside.jde', overlayDocs: [], registry }),
      (err) => err && err.code === 'shadow-escape'
    );
    assert.equal(registry.size(), 0);
  } finally {
    removeDir(root);
  }
});

test('materialize: pre-aborted signal rejects with cancelled without creating a temp dir', async () => {
  const root = makeTempDir();
  try {
    writeFile(path.join(root, 'a.jde'), 'a');
    const controller = new AbortController();
    controller.abort();
    const before = listLspTempDirs();
    const registry = new shadow.TempRegistry();
    await assert.rejects(
      shadow.materialize({ root, entryRelPath: 'a.jde', overlayDocs: [], registry, signal: controller.signal }),
      (err) => err && err.code === 'cancelled'
    );
    assert.equal(registry.size(), 0);
    assert.deepEqual(listLspTempDirs().filter((n) => !before.includes(n)), []);
  } finally {
    removeDir(root);
  }
});

test('createIsolatedWorkspace: exact single buffer file (BOM/CRLF/emoji preserved), cleanup, safe names', async () => {
  const text = '\uFEFFfunc main() -> void:\r\n    print("😀", undefined_name)\r\n';
  const registry = new shadow.TempRegistry();
  const ws = await shadow.createIsolatedWorkspace({ name: 'foo.jde', text, registry });
  try {
    assert.ok(ws.dir.startsWith(path.join(os.tmpdir(), 'jadeer-lsp-')));
    assert.equal(path.basename(ws.entry), 'foo.jde');
    assert.deepEqual(listTree(ws.dir), ['foo.jde']);
    assert.equal(fs.readFileSync(ws.entry, 'utf8'), text, 'text is written verbatim (BOM + CRLF + emoji)');
    assert.equal(fs.readFileSync(ws.entry).length, Buffer.byteLength(text, 'utf8'));
    assert.equal(ws.files, 1);
    assert.ok(registry.has(ws.dir));
    await ws.cleanup();
    assert.equal(fs.existsSync(ws.dir), false);
    assert.equal(registry.size(), 0);
  } finally {
    await ws.cleanup();
  }

  // default name main.jde
  const ws2 = await shadow.createIsolatedWorkspace({ text: 'x' });
  try {
    assert.equal(path.basename(ws2.entry), 'main.jde');
  } finally {
    await ws2.cleanup();
  }

  for (const name of ['../evil.jde', 'a/b.jde', 'a\\b.jde', '.', '..']) {
    await assert.rejects(
      shadow.createIsolatedWorkspace({ name, text: 'x', registry }),
      (err) => err && err.code === 'invalid-entry'
    );
  }
  assert.equal(registry.size(), 0);
});

test('TempRegistry.cleanupAllSync removes tracked dirs synchronously (exit fallback)', async () => {
  const registry = new shadow.TempRegistry();
  const ws = await shadow.createIsolatedWorkspace({ text: 'bye', registry });
  assert.equal(fs.existsSync(ws.dir), true);
  registry.cleanupAllSync();
  assert.equal(fs.existsSync(ws.dir), false);
  assert.equal(registry.size(), 0);
});

test('materialize accepts the positional contract form (root, entryRelPath, overlayDocs, limits); mapBack reverses shadow paths', async () => {
  const root = makeTempDir();
  try {
    writeFile(path.join(root, 'a.jde'), 'disk-a');
    writeFile(path.join(root, 'lib', 'u.jde'), 'disk-u');
    const ws = await shadow.materialize(root, 'a.jde', [{ relativePath: 'lib/u.jde', text: 'overlay-u' }], { maxFiles: 100, maxBytes: 100000 });
    try {
      assert.equal(fs.readFileSync(ws.entry, 'utf8'), 'disk-a');
      assert.equal(fs.readFileSync(path.join(ws.dir, 'lib', 'u.jde'), 'utf8'), 'overlay-u');
      const inside = path.join(ws.dir, 'lib', 'u.jde');
      assert.equal(shadow.mapBack(inside, ws.dir, root).toLowerCase(), path.join(root, 'lib', 'u.jde').toLowerCase());
      assert.equal(shadow.mapBack(root, ws.dir, root), null, 'a real-root path is not inside the temp root');
      assert.equal(shadow.mapBack(path.join(ws.dir, '..', 'elsewhere'), ws.dir, root), null);
    } finally {
      await ws.cleanup();
    }
  } finally {
    removeDir(root);
  }
});

test('relativeInside / isPathInside: lexical containment, sibling prefix guard, Windows case-insensitivity', () => {
  const root = path.resolve(os.tmpdir(), 'jadeer-test-rel-root');
  assert.equal(shadow.relativeInside(root, path.join(root, 'a', 'b.jde')), path.join('a', 'b.jde'));
  assert.equal(shadow.relativeInside(root, root), '');
  assert.equal(shadow.relativeInside(root, path.join(path.dirname(root), 'other.jde')), null);
  assert.equal(shadow.relativeInside(root, root + '-sibling' + path.sep + 'x.jde'), null);
  assert.equal(shadow.relativeInside(root, path.join(root, '..', 'escape.jde')), null);
  assert.equal(shadow.isPathInside(root, path.join(root, 'a')), true);
  assert.equal(shadow.isPathInside(root, root), false);
  assert.equal(shadow.isPathInside(root, path.join(root, '..', 'x')), false);
  assert.equal(shadow.isPathInside(root, root + '-sibling'), false);
  if (process.platform === 'win32') {
    assert.equal(shadow.relativeInside(root.toLowerCase(), path.join(root.toUpperCase(), 'A', 'b.jde')), path.join('A', 'b.jde'));
    assert.equal(shadow.relativeInside(root.toUpperCase(), path.join(root, 'x.jde')), 'x.jde');
  }
});
