'use strict';

// Self-test entry point: `node lsp/tests/run.js`.
// Runs every lsp/tests/*.test.js in its own Node process, sequentially (so
// tests never share temp-directory snapshots or module state), and exits
// non-zero when any file fails. Tests use the built-in `node:test` module and
// require Node >= 18; the production server only requires Node >= 16.17.

const { spawnSync } = require('child_process');
const fs = require('fs');
const path = require('path');

const testsDir = __dirname;
const repoRoot = path.resolve(testsDir, '..', '..');

function main() {
  const major = Number(process.versions.node.split('.')[0]);
  if (!Number.isFinite(major) || major < 18) {
    process.stderr.write('[jadeer-lsp tests] Node >= 18 is required to run the test suite (found ' + process.version + ')\n');
    process.exitCode = 2;
    return;
  }

  const files = fs.readdirSync(testsDir)
    .filter((name) => name.endsWith('.test.js'))
    .sort();
  if (files.length === 0) {
    process.stderr.write('[jadeer-lsp tests] no *.test.js files found in ' + testsDir + '\n');
    process.exitCode = 1;
    return;
  }

  const results = [];
  let failed = 0;
  for (const file of files) {
    const full = path.join(testsDir, file);
    process.stdout.write('\n===== lsp/tests/' + file + ' =====\n');
    const started = Date.now();
    const res = spawnSync(process.execPath, [full], {
      cwd: repoRoot,
      stdio: 'inherit',
      windowsHide: true
    });
    const ms = Date.now() - started;
    let status = res.status;
    if (status === null) status = 1;
    results.push({ file, status, ms });
    if (status !== 0) failed += 1;
    process.stdout.write('===== ' + file + ': ' + (status === 0 ? 'PASS' : 'FAIL') + ' (' + ms + ' ms) =====\n');
  }

  process.stdout.write('\n===== lsp test summary =====\n');
  for (const r of results) {
    process.stdout.write((r.status === 0 ? 'PASS ' : 'FAIL ') + r.file + ' (' + r.ms + ' ms)\n');
  }
  process.stdout.write(results.length + ' file(s), ' + (results.length - failed) + ' passed, ' + failed + ' failed\n');
  process.exitCode = failed === 0 ? 0 : 1;
}

main();
