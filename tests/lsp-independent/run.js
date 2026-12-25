'use strict';

// t5 independent verification entry point:
//   node tests/lsp-independent/run.js [--group=A] [--id=A01,A02] [--list]
//
// Runs every suite sequentially, prints one PASS/FAIL line per check and
// writes machine-readable results + a transcript under
// scripts/jadeer-lsp-verification-evidence/raw/.
// Exit code 0 only when every executed check passed.

const fs = require('fs');
const path = require('path');

const REPO_ROOT = path.resolve(__dirname, '..', '..');
const EVIDENCE_RAW = path.join(REPO_ROOT, 'scripts', 'jadeer-lsp-verification-evidence', 'raw');
const SUITE_NAMES = ['protocol', 'features', 'pos', 'diagnostics', 'extension', 'perf', 'security', 'invariants'];

function parseArgs(argv) {
  const out = { group: null, ids: null, list: false };
  for (const a of argv) {
    if (a === '--list') out.list = true;
    else if (a.startsWith('--group=')) out.group = a.slice(8).toUpperCase();
    else if (a.startsWith('--id=')) out.ids = a.slice(5).split(',').map((s) => s.trim().toUpperCase()).filter(Boolean);
    else if (a.startsWith('--suite=')) out.suite = a.slice(8);
  }
  return out;
}

function fmtDuration(ms) {
  return ms < 1000 ? ms.toFixed(0) + ' ms' : (ms / 1000).toFixed(2) + ' s';
}

async function main() {
  const args = parseArgs(process.argv.slice(2));
  const lines = [];
  const emit = (line) => { lines.push(line); process.stdout.write(line + '\n'); };
  const startedAt = new Date();
  emit('===== t5 independent verification run =====');
  emit('started: ' + startedAt.toISOString());
  emit('node: ' + process.version + ' (' + process.execPath + ')');
  emit('platform: ' + process.platform + ' ' + process.arch + ' ' + (process.env.OS || ''));

  const results = [];
  for (const suiteName of SUITE_NAMES) {
    if (args.suite && args.suite !== suiteName) continue;
    let mod;
    try {
      // eslint-disable-next-line global-require
      mod = require('./suites/' + suiteName + '.test.js');
    } catch (err) {
      results.push({ suite: suiteName, id: 'SUITE-LOAD', name: 'load suite', status: 'failed', durationMs: 0, error: err && err.stack ? err.stack : String(err) });
      emit('[FAIL] SUITE-LOAD ' + suiteName + ': ' + (err && err.message ? err.message : err));
      continue;
    }
    const group = mod.group;
    if (args.group && args.group !== group.toUpperCase()) continue;
    emit('\n=== ' + group + ' [' + suiteName + '] ' + (mod.title || '') + ' ===');
    for (const t of mod.tests) {
      if (args.ids && !args.ids.includes(t.id.toUpperCase())) continue;
      if (args.list) { emit('  ' + t.id + '  ' + t.name); continue; }
      const started = Date.now();
      let timer = null;
      let status = 'passed';
      let error = null;
      let detail = null;
      try {
        const timeoutMs = t.timeoutMs || 30000;
        let timeoutHandle;
        const timeout = new Promise((_, reject) => {
          timeoutHandle = setTimeout(() => reject(new Error('check timed out after ' + timeoutMs + ' ms')), timeoutMs);
          if (timeoutHandle.unref) timeoutHandle.unref();
        });
        const value = await Promise.race([Promise.resolve().then(() => t.fn()), timeout]);
        clearTimeout(timeoutHandle);
        if (value && typeof value === 'object' && value.detail !== undefined) detail = value.detail;
      } catch (err) {
        status = 'failed';
        error = err && err.stack ? err.stack : String(err);
      } finally {
        if (timer) clearTimeout(timer);
      }
      const durationMs = Date.now() - started;
      results.push({ suite: suiteName, group, id: t.id, name: t.name, status, durationMs, error, detail });
      emit('[' + (status === 'passed' ? 'PASS' : 'FAIL') + '] ' + t.id + ' ' + t.name + ' (' + fmtDuration(durationMs) + ')' + (detail ? ' — ' + detail : ''));
      if (status === 'failed') emit('      ' + String(error).split('\n').join('\n      '));
    }
  }

  if (!args.list) {
    const total = results.length;
    const passed = results.filter((r) => r.status === 'passed').length;
    const failed = total - passed;
    emit('\n===== summary =====');
    emit('checks: ' + total + ', passed: ' + passed + ', failed: ' + failed);
    for (const r of results) emit((r.status === 'passed' ? 'PASS ' : 'FAIL ') + r.id + ' (' + fmtDuration(r.durationMs) + ')');
    const finishedAt = new Date();
    emit('finished: ' + finishedAt.toISOString() + ' (wall ' + fmtDuration(finishedAt - startedAt) + ')');
    try {
      fs.mkdirSync(EVIDENCE_RAW, { recursive: true });
      const payload = {
        tool: 'tests/lsp-independent/run.js',
        startedAt: startedAt.toISOString(),
        finishedAt: finishedAt.toISOString(),
        node: process.version,
        platform: process.platform + '-' + process.arch,
        results
      };
      const filtered = !!(args.group || args.ids || args.suite);
      const base = filtered ? 'filtered-results' : 'independent-results';
      fs.writeFileSync(path.join(EVIDENCE_RAW, base + '.json'), JSON.stringify(payload, null, 2), 'utf8');
      fs.writeFileSync(path.join(EVIDENCE_RAW, base + '.txt'), lines.join('\n') + '\n', 'utf8');
    } catch (err) {
      process.stderr.write('could not write evidence: ' + (err && err.stack || err) + '\n');
    }
    process.exitCode = failed === 0 ? 0 : 1;
  }
}

main().catch((err) => {
  process.stderr.write('fatal: ' + (err && err.stack || err) + '\n');
  process.exitCode = 1;
});
