'use strict';

// Entry-point tests for lsp/server.js: --version / --help / --stdio /
// invalid usage (exit 2, nothing on stdout) and the require.main guard (§2.1).

const test = require('node:test');
const assert = require('node:assert/strict');
const childProcess = require('node:child_process');
const path = require('node:path');

const { REPO_ROOT } = require('./helpers/tmp');

const SERVER = path.join(REPO_ROOT, 'lsp', 'server.js');

function run(args, input) {
  return new Promise((resolve, reject) => {
    const child = childProcess.spawn(process.execPath, [SERVER].concat(args), {
      stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true
    });
    let stdout = '';
    let stderr = '';
    child.stdout.on('data', (d) => { stdout += d.toString('utf8'); });
    child.stderr.on('data', (d) => { stderr += d.toString('utf8'); });
    child.on('error', reject);
    child.on('close', (code, signal) => resolve({ code, signal, stdout, stderr }));
    if (input !== undefined) child.stdin.end(input); else child.stdin.end();
  });
}

test('--version prints exactly "jadeer-lsp 1.0.0\\n" on stdout and exits 0', async () => {
  const r = await run(['--version']);
  assert.equal(r.code, 0);
  assert.equal(r.stdout, 'jadeer-lsp 1.0.0\n');
  assert.equal(r.stderr, '');
});

test('--help prints usage on stdout and exits 0 (no stderr)', async () => {
  const r = await run(['--help']);
  assert.equal(r.code, 0);
  assert.match(r.stdout, /--stdio/);
  assert.match(r.stdout, /--version/);
  assert.match(r.stdout, /--help/);
  assert.match(r.stdout, /Usage/i);
  assert.equal(r.stderr, '');
});

test('invalid usage: no args / unknown args / extra args / --stdio with --version or --help → exit 2, usage on stderr, stdout empty', async () => {
  const cases = [
    [],
    ['--unknown'],
    ['--stdio', '--version'],
    ['--stdio', '--help'],
    ['--version', '--help'],
    ['--version', 'extra'],
    ['--help', 'extra'],
    ['--stdio', 'extra'],
    ['stdio'],
    ['--STDIO']
  ];
  for (const args of cases) {
    const r = await run(args);
    assert.equal(r.code, 2, JSON.stringify(args) + ' → exit 2');
    assert.equal(r.stdout, '', JSON.stringify(args) + ' → nothing on stdout');
    assert.match(r.stderr, /Usage/i, JSON.stringify(args) + ' → usage on stderr');
  }
});

test('--stdio with an immediate exit notification exits 1 (no initialize/shutdown)', async () => {
  const { encodeFrame } = require('../jsonrpc');
  const r = await run(['--stdio'], encodeFrame({ jsonrpc: '2.0', method: 'exit' }));
  assert.equal(r.code, 1);
  assert.equal(r.stdout, '', 'no frame output for a bare exit notification');
  assert.equal(typeof r.stderr, 'string'); // logs (if any) live on stderr only
});

test('--stdio with a full initialize→shutdown→exit handshake exits 0 and writes only frames', async () => {
  const { encodeFrame, createFrameDecoder } = require('../jsonrpc');
  const { strictParseFrames } = require('./helpers/peer');
  const frames = [];
  const rawChunks = [];
  const result = await new Promise((resolve, reject) => {
    const child = childProcess.spawn(process.execPath, [SERVER, '--stdio'], { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
    let stderr = '';
    const decoder = createFrameDecoder({
      onFrame: (body) => {
        const msg = JSON.parse(body.toString('utf8'));
        frames.push(msg);
        if (msg.id === 1) {
          child.stdin.write(encodeFrame({ jsonrpc: '2.0', id: 2, method: 'shutdown' }));
        } else if (msg.id === 2) {
          child.stdin.write(encodeFrame({ jsonrpc: '2.0', method: 'exit' }));
        }
      }
    });
    child.stdout.on('data', (d) => { rawChunks.push(Buffer.from(d)); decoder.feed(d); });
    child.stderr.on('data', (d) => { stderr += d.toString('utf8'); });
    child.on('error', reject);
    child.on('close', (code) => resolve({ code, stderr, raw: Buffer.concat(rawChunks) }));
    child.stdin.write(encodeFrame({
      jsonrpc: '2.0', id: 1, method: 'initialize',
      params: { processId: null, capabilities: { general: { positionEncodings: ['utf-16'] } }, initializationOptions: { enableDiagnostics: false } }
    }));
  });
  assert.equal(result.code, 0);
  assert.equal(frames.length, 2);
  assert.equal(frames[0].id, 1);
  assert.equal(frames[1].id, 2);
  assert.equal(frames[1].result, null);
  assert.ok(result.raw.length > 0);
  // Exact strict re-parse: every stdout byte belongs to a Content-Length frame.
  const reparsed = strictParseFrames(result.raw);
  assert.equal(reparsed.length, 2);
  assert.deepEqual(reparsed, frames);
  assert.ok(!result.raw.toString('utf8').includes('[jadeer-lsp]'), 'no log lines on stdout');
});

test('require("lsp/server.js") has no side effects (no stdin read, no stdout output, no timers)', async () => {
  const script = "require(" + JSON.stringify(SERVER) + "); process.stdout.write('REQUIRED-ONLY');";
  const r = await new Promise((resolve, reject) => {
    const child = childProcess.spawn(process.execPath, ['-e', script], { stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
    let stdout = '';
    let stderr = '';
    child.stdout.on('data', (d) => { stdout += d.toString('utf8'); });
    child.stderr.on('data', (d) => { stderr += d.toString('utf8'); });
    child.on('error', reject);
    const timer = setTimeout(() => { child.kill(); reject(new Error('require() kept the process alive')); }, 5000);
    child.on('close', (code) => { clearTimeout(timer); resolve({ code, stdout, stderr }); });
    // Keep stdin open: a side effect that reads stdin would hang the process.
    setTimeout(() => { try { child.stdin.end(); } catch (_) { /* ignore */ } }, 300);
  });
  assert.equal(r.stdout, 'REQUIRED-ONLY', 'require() must not write anything to stdout');
  assert.equal(r.code, 0);
});
