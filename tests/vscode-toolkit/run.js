'use strict';

// Entry point for the main-repository toolkit tests (Node >= 18).
//   node tests/vscode-toolkit/run.js
// It simply invokes Node's built-in test runner over every *.test.js file in
// this directory and forwards its exit code.

const fs = require('fs');
const path = require('path');
const { spawnSync } = require('child_process');

const dir = __dirname;
const files = fs.readdirSync(dir)
  .filter((name) => name.endsWith('.test.js'))
  .sort()
  .map((name) => path.join(dir, name));

if (files.length === 0) {
  console.error('No test files found in ' + dir);
  process.exit(1);
}

// Never leak the parent test runner's context to the nested run (this script
// is also loaded as a "test file" by Node versions that resolve a directory
// argument to its index.js).
const env = Object.assign({}, process.env);
delete env.NODE_TEST_CONTEXT;

// t4: the suite now includes LSP integration files that spawn real server /
// native CLI child processes. Running test files one at a time keeps the
// pre-existing timing-sensitive service tests (e.g. GC06's two-slot
// observation) deterministic under that extra load; it does not change any
// assertion. `--test-concurrency` is supported by every Node >= 18.
const result = spawnSync(process.execPath, ['--test', '--test-concurrency=1', ...files], {
  stdio: 'inherit',
  windowsHide: true,
  env
});

if (result.error) {
  console.error(result.error);
  process.exit(1);
}
process.exit(typeof result.status === 'number' ? result.status : 1);
