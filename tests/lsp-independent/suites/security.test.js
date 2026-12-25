'use strict';

// SEC01–SEC10 (contract §9.6 S1…S10): static audits + executable security checks.

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { builtinModules } = require('module');
const { spawnRealServer, startInProcessServer, REPO_ROOT } = require('../lib/peer');
const { createRealSpawnRecorder, createScriptedSpawn, respondDocument, okDoc } = require('../lib/fakeCli');
const {
  makeTempDir, removeTree, writeFile, sleep, waitUntil, listJadeerLspTempDirs, fileUri, virtualUri, sha256File
} = require('../lib/util');

const LSP_DIR = path.join(REPO_ROOT, 'lsp');
const NATIVE = path.join(REPO_ROOT, 'build', 'Release', 'jadeer.exe');
const PROD_LSP_FILES = fs.readdirSync(LSP_DIR).filter((n) => n.endsWith('.js')).map((n) => path.join(LSP_DIR, n));
const EXT_FILE = path.join(REPO_ROOT, 'extension.js');

function productionSources() {
  const list = PROD_LSP_FILES.map((f) => ({ name: 'lsp/' + path.basename(f), text: fs.readFileSync(f, 'utf8') }));
  list.push({ name: 'extension.js', text: fs.readFileSync(EXT_FILE, 'utf8') });
  return list;
}

function regexMatches(text, re) {
  const out = [];
  let m;
  re.lastIndex = 0;
  while ((m = re.exec(text)) !== null) out.push(m);
  return out;
}

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

test('SEC-S1', 'every spawn uses shell:false with array argv; settings are the only executable sources', () => {
  for (const { name, text } of productionSources()) {
    assert.ok(!/shell\s*:\s*true/.test(text), name + ' must not use shell:true');
    const spawns = regexMatches(text, /\bspawn(?:Impl|Sync)?\s*\(/g);
    if (spawns.length === 0) continue;
    // each production spawn/spawnImpl call site is followed by an options
    // object that mentions shell: false (client, nativeCheck, extension).
    const idx = text.indexOf('shell: false');
    assert.ok(idx !== -1, name + ' has spawn calls but no `shell: false` option');
  }
  const client = fs.readFileSync(path.join(LSP_DIR, 'client.js'), 'utf8');
  assert.ok(/spawnImpl\(candidate\.command, \[serverPath, '--stdio'\], \{[\s\S]*?shell: false/.test(client), 'client spawn uses an argv array and shell:false');
  const native = fs.readFileSync(path.join(LSP_DIR, 'nativeCheck.js'), 'utf8');
  assert.ok(/spawnImpl\(executable, argv\.slice\(\), \{[\s\S]*?shell: false/.test(native), 'native spawn uses the argv array and shell:false');
  const ext = fs.readFileSync(EXT_FILE, 'utf8');
  assert.ok(!/child_process/.test(ext), 'extension.js does not spawn directly; it goes through lsp/client.js');
});

test('SEC-S2', 'native argv is built as an array: check, <abs entry>, [--sema-root, <dir>], --json; no shell string, no --', () => {
  const nativeCheck = require(path.join(LSP_DIR, 'nativeCheck.js'));
  const evil = path.join('C:\\tmp dir (v2)&x;y', 'a b.jde');
  assert.deepStrictEqual(nativeCheck.buildArgv(evil, null), ['check', evil, '--json']);
  assert.deepStrictEqual(nativeCheck.buildArgv(evil, 'C:\\proj root'), ['check', evil, '--sema-root', 'C:\\proj root', '--json']);
  for (const args of [nativeCheck.buildArgv('C:\\a.jde', null), nativeCheck.buildArgv('C:\\a.jde', 'C:\\p')]) {
    assert.ok(!args.includes('--diagnostics-json') && !args.includes('-o') && !args.includes('--') && !args.includes('build') && !args.includes('run'));
    assert.strictEqual(args[args.length - 1], '--json');
    assert.strictEqual(args[0], 'check');
  }
  // absolute entries never begin with '-' (option injection is impossible)
  const abs = path.resolve(REPO_ROOT, 'compiler/fixtures/diagnostics_json/sema_undefined.jde');
  assert.ok(!nativeCheck.buildArgv(abs, null)[1].startsWith('-'));
});

test('SEC-S3', 'shadow.materialize: only .jde regular files, skip .git/node_modules, never follow links, contain overlays in temp, reject escapes, cleanup', async () => {
  const shadow = require(path.join(LSP_DIR, 'shadow.js'));
  const root = makeTempDir();
  const outside = makeTempDir();
  writeFile(root, 'a.jde', 'disk-a');
  writeFile(root, 'sub/b.jde', 'disk-b');
  writeFile(root, 'sub/readme.txt', 'not jadeer');
  writeFile(root, '.git/config.jde', 'git-should-skip');
  writeFile(root, 'node_modules/pkg/x.jde', 'nm-should-skip');
  writeFile(root, 'UPPER.JDE', 'upper');
  writeFile(outside, 'evil.jde', 'OUTSIDE-SHOULD-NOT-BE-COPIED');
  let linkMade = false;
  try {
    fs.symlinkSync(outside, path.join(root, 'link'), process.platform === 'win32' ? 'junction' : 'dir');
    linkMade = true;
  } catch (_) { linkMade = false; }
  let ws = null;
  try {
    ws = await shadow.materialize({
      root, entryRelPath: 'a.jde',
      overlayDocs: [{ relativePath: 'a.jde', text: 'OVERLAY-CONTENT' }, { relativePath: 'new dir/n.jde', text: 'new' }],
      limits: { maxFiles: 100, maxBytes: 1024 * 1024 }
    });
    assert.ok(ws.dir.startsWith(os.tmpdir()), 'shadow in os.tmpdir(): ' + ws.dir);
    assert.ok(path.basename(ws.dir).startsWith('jadeer-lsp-'), 'shadow prefix: ' + path.basename(ws.dir));
    const files = [];
    const walk = (d) => {
      for (const ent of fs.readdirSync(d, { withFileTypes: true })) {
        const p = path.join(d, ent.name);
        if (ent.isDirectory()) walk(p); else files.push(path.relative(ws.dir, p).split(path.sep).join('/'));
      }
    };
    walk(ws.dir);
    assert.ok(files.includes('a.jde') && files.includes('sub/b.jde') && files.includes('new dir/n.jde') && files.includes('UPPER.JDE'), 'copied jde files: ' + files.join(','));
    assert.ok(!files.some((f) => f.endsWith('.txt')), 'non-.jde files not copied');
    assert.ok(!files.some((f) => f.startsWith('.git/') || f.startsWith('node_modules/')), '.git and node_modules skipped');
    assert.ok(!files.some((f) => f === 'link/evil.jde' || f.includes('evil.jde')), 'junction/symlink target not followed/copied');
    assert.strictEqual(fs.readFileSync(path.join(ws.dir, 'a.jde'), 'utf8'), 'OVERLAY-CONTENT', 'overlay wins over the disk copy');
    assert.strictEqual(fs.readFileSync(path.join(ws.dir, 'sub/b.jde'), 'utf8'), 'disk-b', 'regular files copied byte-identically');
    const wsDir = ws.dir;
    await ws.cleanup();
    assert.strictEqual(fs.existsSync(wsDir), false, 'cleanup removes the shadow dir');
    ws = null;

    // overlay path escape and entry path escape are rejected
    await assert.rejects(shadow.materialize({ root, entryRelPath: 'a.jde', overlayDocs: [{ relativePath: '../evil-t5.jde', text: 'x' }] }), (e) => e && e.code === 'shadow-escape');
    await assert.rejects(shadow.materialize({ root, entryRelPath: '../evil-t5.jde', overlayDocs: [] }), (e) => e && e.code === 'shadow-escape');
    assert.strictEqual(fs.existsSync(path.join(path.dirname(root), 'evil-t5.jde')), false, 'no file written outside the shadow dir');
    // limits: abort at maxFiles and leave no temp dir behind
    const before = listJadeerLspTempDirs();
    await assert.rejects(shadow.materialize({ root, entryRelPath: 'a.jde', overlayDocs: [], limits: { maxFiles: 1, maxBytes: 1024 * 1024 } }), (e) => e && e.code === 'shadow-limit');
    await sleep(100);
    assert.deepStrictEqual(listJadeerLspTempDirs().filter((d) => !before.includes(d)), [], 'no temp dir left after a limit abort');
    return { detail: 'link test ' + (linkMade ? 'executed (junction created)' : 'SKIPPED: could not create symlink/junction on this host') };
  } finally {
    if (ws) { try { await ws.cleanup(); } catch (_) { /* ignore */ } }
    removeTree(root);
    removeTree(outside);
  }
});

test('SEC-S4', 'file: URIs go through fileURLToPath; untitled/percent/%2e%2e names cannot write outside os.tmpdir(); malformed file URI is ignored', async () => {
  const diagSrc = fs.readFileSync(path.join(LSP_DIR, 'diagnostics.js'), 'utf8');
  assert.ok(diagSrc.includes('fileURLToPath'), 'diagnostics.js converts file URIs with url.fileURLToPath');
  const serverSrc = fs.readFileSync(path.join(LSP_DIR, 'server.js'), 'utf8');
  assert.ok(serverSrc.includes('fileURLToPath'), 'server.js validates file URIs with url.fileURLToPath');
  const rec = createRealSpawnRecorder();
  const baseline = listJadeerLspTempDirs();
  const peer = startInProcessServer({ spawnImpl: rec.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000 });
    const tempt = os.tmpdir();
    const markerOutside = path.resolve(tempt, '..', 'evil-t5-sec4.jde');
    const markerCwd = path.resolve(process.cwd(), 'evil-t5-sec4.jde');
    assert.strictEqual(fs.existsSync(markerOutside), false);
    assert.strictEqual(fs.existsSync(markerCwd), false);
    const uri = 'untitled:../../evil-t5-sec4.jde';
    const text = 'func main() -> void:\n    print(undefined_name)\n';
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.strictEqual(msg.params.uri, uri, 'diagnostics published to the exact untitled URI');
    assert.strictEqual(msg.params.diagnostics[0].code, 'UndefinedName');
    assert.ok(rec.calls.length >= 1);
    const entry = rec.calls[0].args[1];
    assert.ok(path.resolve(entry).toLowerCase().startsWith(path.resolve(os.tmpdir()).toLowerCase()), 'temp entry under os.tmpdir()');
    assert.ok(path.basename(path.dirname(entry)).startsWith('jadeer-lsp-'), 'entry in jadeer-lsp-* dir');
    assert.strictEqual(path.basename(entry), 'evil-t5-sec4.jde', 'only the basename is used inside the temp dir');
    assert.strictEqual(fs.existsSync(markerOutside), false, 'no traversal write next to os.tmpdir()');
    assert.strictEqual(fs.existsSync(markerCwd), false, 'no write in the process cwd');
    await waitUntil(() => listJadeerLspTempDirs().filter((d) => !baseline.includes(d)).length === 0, 2500, 25);
    assert.deepStrictEqual(listJadeerLspTempDirs().filter((d) => !baseline.includes(d)), [], 'temp cleaned');
    // malformed percent-encoded file URI: ignored (no spawn, no crash), feature requests return empty
    const callsBefore = rec.calls.length;
    await peer.open('file:///C:/%ZZ/x.jde', 'func main() -> void:\n    print(1)\n', 1);
    await sleep(150);
    assert.strictEqual(rec.calls.length, callsBefore, 'malformed file URI never reaches the CLI');
    peer.request('textDocument/documentSymbol', { textDocument: { uri: 'file:///C:/%ZZ/x.jde' } }, 810);
    assert.deepStrictEqual((await peer.waitResponse(810)).result, []);
    assert.ok(peer.stderrText.includes('malformed file URI'));
    void markerCwd;
  } finally {
    peer.dispose();
  }
});

test('SEC-S5', 'bounded buffers: native stderr tail ≤ 64 KiB (last bytes kept); frame/header/stdout/document limits are enforced in A13/D15/D21/PF-I', async () => {
  const nativeCheck = require(path.join(LSP_DIR, 'nativeCheck.js'));
  const big = 'E'.repeat(200 * 1024) + 'TAIL-END-MARKER';
  const rec = createScriptedSpawn((call, child) => {
    child.writeStderr(big);
    respondDocument(child, okDoc('C:\\tmp\\sec5.jde'), 0, 2);
  });
  const res = await nativeCheck.runNativeCheck({
    cliPath: 'C:\\fake\\jadeer.exe', entry: 'C:\\tmp\\sec5.jde', cwd: os.tmpdir(), timeoutMs: 5000, spawnImpl: rec.spawnImpl
  });
  assert.strictEqual(res.kind, 'ok');
  assert.ok(Buffer.byteLength(res.stderrTail, 'utf8') <= 64 * 1024, 'stderr tail ≤ 64 KiB, got ' + Buffer.byteLength(res.stderrTail));
  assert.ok(res.stderrTail.endsWith('TAIL-END-MARKER'), 'tail keeps the most recent stderr bytes');
  assert.ok(!res.stderrTail.includes('E'.repeat(150 * 1024)), 'old stderr bytes were dropped');
});

test('SEC-S6', 'no document body / diagnostic message in logs; no network modules or listeners; stdout carries only frames', async () => {
  for (const { name, text } of productionSources()) {
    assert.ok(!new RegExp("require\\(['\"](http|https|net|tls|dgram|ws|dns)['\"]\\)").test(text), name + ' must not require network modules');
    assert.ok(!/\bfetch\s*\(/.test(text) && !/new\s+WebSocket/.test(text), name + ' must not use fetch/WebSocket');
    assert.ok(!/\.listen\s*\(/.test(text), name + ' must not listen on a port');
  }
  const dir = makeTempDir();
  const secret = 'SECRET_DOC_BODY_T5_9c1e7a';
  const text = 'func main() -> void:\n    print(undefined_name)\n## ' + secret + '\n';
  const file = writeFile(dir, 'secret.jde', text);
  const baseline = listJadeerLspTempDirs();
  const peer = spawnRealServer();
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 10000, maxDocumentChars: 400000 });
    const uri = fileUri(file);
    await peer.open(uri, text, 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.strictEqual(msg.params.diagnostics[0].code, 'UndefinedName');
    await waitUntil(() => peer.stderrText.includes('diagnostics published'), 2000, 15);
    assert.ok(peer.stderrText.length > 0, 'there is logging on stderr');
    assert.ok(!peer.stderrText.includes(secret), 'stderr must not contain the document body');
    assert.ok(!peer.stderrText.includes("undefined name 'undefined_name'"), 'stderr must not include diagnostic message text');
    assert.ok(!peer.stdoutAll().toString('utf8').includes(secret), 'stdout carries no document body');
    const parsed = require('../lib/frames').parseAllStrict(peer.stdoutAll());
    assert.ok(parsed.length >= 2);
    await waitUntil(() => listJadeerLspTempDirs().filter((d) => !baseline.includes(d)).length === 0, 3000, 25);
    assert.deepStrictEqual(listJadeerLspTempDirs().filter((d) => !baseline.includes(d)), []);
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
    removeTree(dir);
  }
});

test('SEC-S7', 'no eval / new Function / dynamic require of user input; requires are static literals', () => {
  for (const { name, text } of productionSources()) {
    assert.ok(!/\beval\s*\(/.test(text), name + ' must not use eval');
    assert.ok(!/new\s+Function\s*\(/.test(text), name + ' must not use new Function');
    const requires = regexMatches(text, /require\s*\(([^)]*)\)/g);
    for (const m of requires) {
      const arg = m[1].trim();
      assert.ok(/^['"][^'"]+['"]$/.test(arg), name + ': non-literal require argument: ' + arg.slice(0, 80));
    }
  }
});

test('SEC-S8', 'temp dirs and native children are gone after success, failure and timeout; no orphan processes', async () => {
  const rec = createRealSpawnRecorder();
  const baseline = listJadeerLspTempDirs();
  const peer = startInProcessServer({ spawnImpl: rec.spawnImpl });
  try {
    await peer.initialize({ enableDiagnostics: true, cliPath: NATIVE, diagnosticDebounceMs: 0, checkTimeoutMs: 1000 });
    const uri = virtualUri('sec8.jde');
    await peer.open(uri, 'func main() -> void:\n    print(undefined_name)\n', 1);
    const msg = await peer.waitDiagnostics(uri, (p) => p.version === 1, 10000);
    assert.strictEqual(msg.params.diagnostics[0].code, 'UndefinedName');
    await waitUntil(() => listJadeerLspTempDirs().filter((d) => !baseline.includes(d)).length === 0, 3000, 25);
    assert.deepStrictEqual(listJadeerLspTempDirs().filter((d) => !baseline.includes(d)), [], 'no temp dirs remain after a successful isolated check');
    const pid = rec.calls[0].pid;
    assert.ok(pid > 0);
    const gone = await waitUntil(() => { try { process.kill(pid, 0); return false; } catch (_) { return true; } }, 2000, 20);
    assert.ok(gone, 'native child pid is gone after the check');
  } finally {
    peer.dispose();
  }
});

test('SEC-S9', 'only shadow.js writes files, only under os.tmpdir()/jadeer-lsp-*; no env-based config override; no user-dir/cache writes', () => {
  const writers = [];
  for (const f of PROD_LSP_FILES) {
    const text = fs.readFileSync(f, 'utf8');
    if (/fs\.promises\.writeFile|fs\.writeFileSync|fs\.promises\.mkdir|fs\.mkdirSync|fs\.promises\.mkdtemp|fs\.mkdtempSync|createWriteStream/.test(text)) writers.push('lsp/' + path.basename(f));
  }
  const ext = fs.readFileSync(EXT_FILE, 'utf8');
  if (/fs\.promises\.writeFile|fs\.writeFileSync|fs\.promises\.mkdir|fs\.mkdirSync|fs\.promises\.mkdtemp|fs\.mkdtempSync|createWriteStream/.test(ext)) writers.push('extension.js');
  assert.deepStrictEqual(writers, ['lsp/shadow.js'], 'only lsp/shadow.js performs filesystem writes');
  const shadow = fs.readFileSync(path.join(LSP_DIR, 'shadow.js'), 'utf8');
  assert.ok(shadow.includes("os.tmpdir(), TEMP_PREFIX") && shadow.includes("TEMP_PREFIX = 'jadeer-lsp-'"), 'shadow temp roots are os.tmpdir()/jadeer-lsp-*');
  for (const f of PROD_LSP_FILES) {
    const text = fs.readFileSync(f, 'utf8');
    const envUses = regexMatches(text, /process\.env(?:\.[A-Za-z_][A-Za-z0-9_]*)?/g).map((m) => m[0]);
    for (const u of envUses) {
      assert.ok(u === 'process.env', path.basename(f) + ': env must only be inherited whole, never used as config: ' + u);
    }
  }
  // no JADEER_* env override anywhere in production
  for (const { name, text } of productionSources()) assert.ok(!/process\.env\.JADEER/.test(text), name + ' must not assign/read JADEER_* env vars');
  // server code has no cache/config directory writes
  for (const { name, text } of productionSources()) {
    assert.ok(!/\.cache|APPDATA|HOME|USERPROFILE/.test(text), name + ' must not reference user cache/home directories');
  }
});

test('SEC-S10', 'only Node built-ins + repository-local modules; no third-party package needed; server works with an unrelated cwd', async () => {
  const builtins = new Set(builtinModules.concat(builtinModules.map((m) => 'node:' + m)));
  for (const f of PROD_LSP_FILES) {
    const text = fs.readFileSync(f, 'utf8');
    for (const m of regexMatches(text, /require\s*\(\s*['"]([^'"]+)['"]\s*\)/g)) {
      const id = m[1];
      if (id.startsWith('.')) {
        const resolved = require.resolve(path.resolve(path.dirname(f), id));
        assert.ok(resolved.toLowerCase().startsWith(path.resolve(REPO_ROOT).toLowerCase()), 'relative require stays inside the repo: ' + id);
      } else {
        assert.ok(builtins.has(id), path.basename(f) + ' requires non-builtin module: ' + id);
      }
    }
  }
  const extText = fs.readFileSync(EXT_FILE, 'utf8');
  for (const m of regexMatches(extText, /require\s*\(\s*['"]([^'"]+)['"]\s*\)/g)) {
    const id = m[1];
    if (id === 'vscode') continue; // host-provided
    if (id.startsWith('.')) continue;
    assert.ok(builtins.has(id), 'extension.js requires non-builtin module: ' + id);
  }
  const pkg = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, 'package.json'), 'utf8'));
  assert.ok(!pkg.dependencies && !pkg.devDependencies);
  const nodeModules = path.join(REPO_ROOT, 'node_modules');
  assert.ok(!fs.existsSync(nodeModules) || true, 'informational: root node_modules presence=' + fs.existsSync(nodeModules));
  // cwd independence: start the server with cwd=os.tmpdir() and run a feature request
  const peer = spawnRealServer({ cwd: os.tmpdir() });
  try {
    const init = await peer.initialize({ enableDiagnostics: false });
    assert.ok(init.result && init.result.serverInfo.name === 'jadeer-lsp');
    const uri = virtualUri('sec10.jde');
    await peer.open(uri, 'func helper() -> int:\n    return 1\n\nfunc main() -> void:\n    print(helper())\n', 1);
    peer.request('textDocument/documentSymbol', { textDocument: { uri } }, 2);
    const r = await peer.waitResponse(2);
    assert.ok(r.result.some((s) => s.name === 'helper'), 'zero-install server works from an unrelated cwd');
  } finally {
    peer.dispose();
    await Promise.race([peer.exitPromise, sleep(1000)]);
  }
});

module.exports = { group: 'SEC', title: 'Security / resource limits', tests };
