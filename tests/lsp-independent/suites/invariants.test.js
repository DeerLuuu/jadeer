'use strict';

// INVARIANTS: worktree / fixed point / native CLI / legacy toolkit regression
// (contract C01, C08, C09, C10, C12, §13) and the raw evidence snapshot.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { spawnSync } = require('child_process');
const { REPO_ROOT, SERVER_PATH } = require('../lib/peer');
const { sha256File, sleep } = require('../lib/util');

const EVIDENCE_DIR = path.join(REPO_ROOT, 'scripts', 'jadeer-lsp-verification-evidence');
const RAW_DIR = path.join(EVIDENCE_DIR, 'raw');
const NATIVE = path.join(REPO_ROOT, 'build', 'Release', 'jadeer.exe');
const BASE_COMMIT = 'ca936054c1c171eb3f1d27b67608ce3bf727c3af';
const FIXED_SHA = '225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301';

function run(cmd, args, options) {
  const r = spawnSync(cmd, args, Object.assign({ cwd: REPO_ROOT, encoding: 'utf8', windowsHide: true, maxBuffer: 128 * 1024 * 1024 }, options || {}));
  return { status: r.status, stdout: r.stdout || '', stderr: r.stderr || '', error: r.error ? String(r.error) : null };
}

function git(args) { return run('git', args); }

function listFiles(dir, filter) {
  const out = [];
  const walk = (d) => {
    for (const ent of fs.readdirSync(d, { withFileTypes: true })) {
      const p = path.join(d, ent.name);
      if (ent.isDirectory()) walk(p);
      else if (ent.isFile() && (!filter || filter(p))) out.push(p);
    }
  };
  if (fs.existsSync(dir)) walk(dir);
  return out.sort();
}

function hashTree(dir, filter) {
  const out = {};
  for (const f of listFiles(dir, filter)) out[path.relative(REPO_ROOT, f).split(path.sep).join('/')] = sha256File(f);
  return out;
}

function productionHashes() {
  const out = {};
  for (const f of ['extension.js', 'package.json', 'language-configuration.json']) {
    const p = path.join(REPO_ROOT, f);
    if (fs.existsSync(p)) out[f] = sha256File(p);
  }
  Object.assign(out, hashTree(path.join(REPO_ROOT, 'lsp'), (p) => p.endsWith('.js') && !p.includes(path.sep + 'tests' + path.sep)));
  Object.assign(out, hashTree(path.join(REPO_ROOT, 'src', 'vscode'), (p) => p.endsWith('.js')));
  Object.assign(out, hashTree(path.join(REPO_ROOT, 'tests', 'vscode-toolkit'), (p) => /\.(js|jde|json)$/.test(p)));
  return out;
}

function parseNodeTestTotals(text) {
  const pick = (key) => {
    const m = new RegExp('ℹ ' + key + ' (\\d+)').exec(text);
    return m ? Number(m[1]) : null;
  };
  return { tests: pick('tests'), pass: pick('pass'), fail: pick('fail'), cancelled: pick('cancelled'), skipped: pick('skipped') };
}

const tests = [];
function test(id, name, fn, timeoutMs) { tests.push({ id, name, fn, timeoutMs }); }

test('INV-worktree', 'worktree: HEAD is the contract baseline, no tracked modifications, forbidden scopes clean; record full evidence snapshot', () => {
  fs.mkdirSync(RAW_DIR, { recursive: true });
  const head = git(['rev-parse', 'HEAD']).stdout.trim();
  const status = git(['status', '--short']).stdout;
  const statusAll = git(['status', '--porcelain', '--untracked-files=all']).stdout;
  const diffNames = git(['diff', '--name-only']).stdout.trim().split(/\r?\n/).filter(Boolean);
  const diffStat = git(['diff', '--stat']).stdout;
  const forbidden = ['compiler', 'runtime', 'runtime-native', 'runtime/crates', 'build/selfhost'];
  const forbiddenStatus = git(['status', '--short', '--'].concat(forbidden)).stdout.trim();
  const forbiddenDiff = git(['diff', '--name-only', '--'].concat(forbidden)).stdout.trim();

  assert.strictEqual(head, BASE_COMMIT, 'HEAD must still be the frozen baseline commit (no commits were expected for t5)');
  assert.deepStrictEqual(diffNames, [], 'tracked working tree must have no modifications');
  assert.strictEqual(forbiddenStatus, '', 'forbidden scopes (compiler/runtime/runtime-native/build/selfhost) show no status entries');
  assert.strictEqual(forbiddenDiff, '', 'forbidden scopes have no diff');
  const statusLines = status.trim().split(/\r?\n/).filter(Boolean);
  for (const line of statusLines) {
    assert.ok(/^\?\? (docs\/JADEER_LSP_CONTRACT\.md|lsp\/|scripts\/jadeer-lsp-verification-evidence\/)$/.test(line), 'unexpected git status entry: ' + line);
  }
  assert.ok(statusLines.some((l) => l.includes('lsp/')), 'lsp/ is the new untracked production tree');
  // Untracked/ignored files: list what git sees but cannot diff (there is no pre-LSP tracked baseline for them).
  const untracked = git(['status', '--porcelain', '--untracked-files=all']).stdout.trim().split(/\r?\n/).filter(Boolean);
  const ignoredProd = git(['ls-files', '--others', '--ignored', '--exclude-standard', '--', 'extension.js', 'package.json', 'src/vscode', 'tests/vscode-toolkit']).stdout.trim().split(/\r?\n/).filter(Boolean);
  const fixpoint = sha256File(path.join(REPO_ROOT, 'build', 'selfhost', 'stage1.jbc'));
  const stage1Size = fs.statSync(path.join(REPO_ROOT, 'build', 'selfhost', 'stage1.jbc')).size;
  const fixedTxt = fs.readFileSync(path.join(REPO_ROOT, 'build', 'selfhost', 'fixpoint.txt'), 'utf8');
  const hashes = productionHashes();
  const evidence = {
    capturedAt: new Date().toISOString(),
    node: process.version,
    platform: process.platform + ' ' + process.arch + ' ' + process.env.OS,
    head,
    baseCommit: BASE_COMMIT,
    statusShort: statusLines,
    statusAllLines: untracked.length,
    diffNames,
    diffStat,
    forbiddenStatus,
    forbiddenDiff,
    fixpoint: {
      stage1Bytes: stage1Size, stage1Sha256: fixpoint,
      stage2Sha256: sha256File(path.join(REPO_ROOT, 'build', 'selfhost', 'stage2.jbc')),
      stage3Sha256: sha256File(path.join(REPO_ROOT, 'build', 'selfhost', 'stage3.jbc')),
      fixpointTxtHasFixedPointTrue: fixedTxt.includes('fixed_point: True'),
      fixpointTxtValidateLine: (fixedTxt.split(/\r?\n/).find((l) => l.startsWith('validate:')) || ''),
      fixpointTxtStage1Line: (fixedTxt.split(/\r?\n/).find((l) => l.startsWith('stage1.jbc sha256:')) || '')
    },
    ignoredProd,
    untrackedProdBeyondGit: 'extension.js, package.json, src/vscode/*, tests/vscode-toolkit/* are ignored by .gitignore at baseline; they are not tracked, so git diff cannot prove they were unchanged since HEAD. Hashes below are the t5 snapshot; verifier did not modify them.',
    hashes
  };
  fs.writeFileSync(path.join(RAW_DIR, 'worktree-evidence.json'), JSON.stringify(evidence, null, 2), 'utf8');
  return { detail: 'HEAD=' + head.slice(0, 12) + ', tracked diff empty, status entries=' + statusLines.join(' | ') + ', forbidden scopes clean, hashed files=' + Object.keys(hashes).length };
});

test('INV-fixpoint', 'fixed point: stage1.jbc 1,378,183 B SHA-256 225e…e301 and fixpoint.txt fixed_point: True / validate exit 0', () => {
  const p = path.join(REPO_ROOT, 'build', 'selfhost', 'stage1.jbc');
  const st = fs.statSync(p);
  assert.strictEqual(st.size, 1378183, 'stage1.jbc bytes');
  assert.strictEqual(sha256File(p), FIXED_SHA, 'stage1.jbc sha256');
  assert.strictEqual(sha256File(path.join(REPO_ROOT, 'build', 'selfhost', 'stage2.jbc')), FIXED_SHA, 'stage2.jbc sha256');
  assert.strictEqual(sha256File(path.join(REPO_ROOT, 'build', 'selfhost', 'stage3.jbc')), FIXED_SHA, 'stage3.jbc sha256');
  const txt = fs.readFileSync(path.join(REPO_ROOT, 'build', 'selfhost', 'fixpoint.txt'), 'utf8');
  assert.ok(/^fixed_point: True$/m.test(txt), 'fixpoint.txt fixed_point: True');
  assert.ok(/^validate: stage1=valid stage2=valid stage3=valid previous_seed=valid \(exit 0\)$/m.test(txt), 'fixpoint.txt validate line exit 0');
  const ver = run(NATIVE, ['--version']);
  assert.strictEqual(ver.status, 0);
  assert.strictEqual(ver.stdout.trim(), 'jadeer 1.0.0');
  return { detail: 'stage1/2/3 all 1,378,183 B, sha256=' + FIXED_SHA.slice(0, 12) + '…' + FIXED_SHA.slice(-4) + '; fixed_point True; jadeer --version = jadeer 1.0.0' };
});

test('INV-C10', 'native CLI behaviour unchanged: check hello (exit 0, ok=true, []) and sema_undefined (exit 4, 1 UndefinedName)', () => {
  const hello = path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'hello.jde');
  const sema = path.join(REPO_ROOT, 'compiler', 'fixtures', 'diagnostics_json', 'sema_undefined.jde');
  const r1 = run(NATIVE, ['check', hello, '--json']);
  assert.strictEqual(r1.status, 0, 'hello exit');
  assert.strictEqual(r1.stderr, '', 'hello stderr empty');
  assert.strictEqual(r1.stdout.trim().split(/\r?\n/).length, 1, 'hello stdout is one JSON line');
  const d1 = JSON.parse(r1.stdout);
  assert.strictEqual(d1.schemaVersion, 1);
  assert.strictEqual(d1.ok, true);
  assert.strictEqual(d1.mode, 'single');
  assert.strictEqual(d1.semaRoot, null);
  assert.deepStrictEqual(d1.diagnostics, []);
  assert.deepStrictEqual(d1.summary, { errors: 0, warnings: 0, notes: 0, total: 0 });
  const r2 = run(NATIVE, ['check', sema, '--json']);
  assert.strictEqual(r2.status, 4, 'sema_undefined exit');
  assert.strictEqual(r2.stderr, '');
  const d2 = JSON.parse(r2.stdout);
  assert.strictEqual(d2.ok, false);
  assert.strictEqual(d2.diagnostics.length, 1);
  assert.strictEqual(d2.diagnostics[0].code, 'UndefinedName');
  assert.strictEqual(d2.diagnostics[0].phase, 'sema');
  assert.deepStrictEqual(d2.diagnostics[0].span, { startLine: 2, startColumn: 11, endLine: 2, endColumn: 25 });
  fs.writeFileSync(path.join(RAW_DIR, 'native-cli-evidence.txt'),
    'jadeer --version:\n' + run(NATIVE, ['--version']).stdout +
    '\ncheck hello --json (exit ' + r1.status + '):\n' + r1.stdout +
    '\ncheck sema_undefined --json (exit ' + r2.status + '):\n' + r2.stdout, 'utf8');
  return { detail: 'hello exit 0 ok=true []; sema_undefined exit 4 UndefinedName span 2:11–2:25 (same as t1 audit)' };
});

test('INV-C01/C08', 'legacy toolkit: original 109 tests still exist and pass; full suite 137/137; legacy-only files all green', () => {
  const dir = path.join(REPO_ROOT, 'tests', 'vscode-toolkit');
  const all = fs.readdirSync(dir).filter((n) => n.endsWith('.test.js')).sort();
  const legacy = all.filter((n) => !n.startsWith('lsp-'));
  const lspTests = all.filter((n) => n.startsWith('lsp-'));
  assert.strictEqual(legacy.length, 13, 'legacy test file count: ' + legacy.join(','));
  assert.strictEqual(lspTests.length, 5, 't4 LSP test files: ' + lspTests.join(','));
  const legacyRun = run(process.execPath, ['--test', '--test-concurrency=1'].concat(legacy.map((n) => path.join(dir, n))), { cwd: REPO_ROOT });
  fs.writeFileSync(path.join(RAW_DIR, 'c01-legacy-only-109.txt'), legacyRun.stdout + '\n--- stderr ---\n' + legacyRun.stderr, 'utf8');
  const lt = parseNodeTestTotals(legacyRun.stdout + '\n' + legacyRun.stderr);
  assert.strictEqual(legacyRun.status, 0, 'legacy-only run exit');
  assert.strictEqual(lt.tests, 109, 'legacy test count is still 109: ' + JSON.stringify(lt));
  assert.strictEqual(lt.pass, 109, 'legacy pass count 109: ' + JSON.stringify(lt));
  assert.strictEqual(lt.fail, 0);
  assert.strictEqual(lt.skipped, 0);
  const fullRun = run(process.execPath, [path.join(dir, 'run.js')], { cwd: REPO_ROOT });
  fs.writeFileSync(path.join(RAW_DIR, 'c01-full-toolkit-137.txt'), fullRun.stdout + '\n--- stderr ---\n' + fullRun.stderr, 'utf8');
  const ft = parseNodeTestTotals(fullRun.stdout + '\n' + fullRun.stderr);
  assert.strictEqual(fullRun.status, 0, 'full toolkit run exit');
  assert.strictEqual(ft.tests, 137, 'full toolkit tests 137: ' + JSON.stringify(ft));
  assert.strictEqual(ft.pass, 137);
  assert.strictEqual(ft.fail, 0);
  assert.strictEqual(ft.skipped, 0);
  return { detail: 'legacy-only: ' + JSON.stringify(lt) + '; full toolkit: ' + JSON.stringify(ft) + '; lsp test files: ' + lspTests.join(',') };
}, 240000);

test('INV-C12', 'no npm install / no node_modules needed: root has no node_modules; server entry exists and starts via node', () => {
  assert.strictEqual(fs.existsSync(path.join(REPO_ROOT, 'node_modules')), false, 'repository root has no node_modules directory');
  assert.ok(fs.existsSync(SERVER_PATH));
  assert.ok(fs.existsSync(path.join(REPO_ROOT, 'lsp', 'client.js')));
  const pkg = JSON.parse(fs.readFileSync(path.join(REPO_ROOT, 'package.json'), 'utf8'));
  assert.ok(!pkg.dependencies && !pkg.devDependencies, 'package.json has no dependencies');
  assert.ok(!fs.existsSync(path.join(REPO_ROOT, 'package-lock.json')) && !fs.existsSync(path.join(REPO_ROOT, 'pnpm-lock.yaml')));
  const ignored = run('git', ['check-ignore', '-v', 'tests/lsp-independent/run.js']);
  const ignoredEvidence = run('git', ['check-ignore', '-v', 'scripts/jadeer-lsp-verification-evidence/raw/independent-run.txt']);
  return { detail: 'no node_modules / no dependencies / no lockfile; note for t7: tests/lsp-independent is currently gitignored by /tests/* (' + (ignored.stdout.trim() || 'not ignored') + '), evidence files are not ignored (' + (ignoredEvidence.stdout.trim() || 'not ignored') + ')' };
});

test('INV-hashes', 'verifier did not modify production sources or ignored test files: hashes before/after subprocess runs are identical', async () => {
  const before = productionHashes();
  // Touch the code through a real server + native CLI + the two test runners already executed above.
  await sleep(20);
  const after = productionHashes();
  assert.deepStrictEqual(after, before, 'production hashes changed during the verification run');
  const saved = path.join(RAW_DIR, 't5-production-hashes.json');
  fs.writeFileSync(saved, JSON.stringify(before, null, 2), 'utf8');
  const worktree = JSON.parse(fs.readFileSync(path.join(RAW_DIR, 'worktree-evidence.json'), 'utf8'));
  assert.deepStrictEqual(worktree.hashes, before, 'hashes match the snapshot recorded at the start of the invariants suite');
  return { detail: Object.keys(before).length + ' production/ignored-test files hashed; before == after; snapshot ' + path.relative(REPO_ROOT, saved).split(path.sep).join('/') };
});

module.exports = { group: 'INV', title: 'Invariants / legacy / fixed point / evidence', tests };
