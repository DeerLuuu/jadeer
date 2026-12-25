'use strict';

// lsp/config.js: frozen constants and initializationOptions normalization (§4.9, §8.1).

const test = require('node:test');
const assert = require('node:assert/strict');

const cfg = require('../config');

test('frozen hard-limit and default constants', () => {
  assert.equal(cfg.SERVER_NAME, 'jadeer-lsp');
  assert.equal(cfg.SERVER_VERSION, '1.0.0');
  assert.equal(cfg.MAX_MESSAGE_BYTES, 32 * 1024 * 1024);
  assert.equal(cfg.MAX_HEADER_BYTES, 16 * 1024);
  assert.equal(cfg.MAX_CLI_STDOUT_BYTES, 16 * 1024 * 1024);
  assert.equal(cfg.MAX_CLI_STDERR_BYTES, 64 * 1024);
  assert.equal(cfg.MAX_SHADOW_FILES, 4000);
  assert.equal(cfg.MAX_SHADOW_BYTES, 32 * 1024 * 1024);
  assert.equal(cfg.MAX_CONCURRENT_CHECKS, 2);
  assert.equal(cfg.KILL_GRACE_MS, 1500);
  assert.deepEqual(cfg.normalizeInitializationOptions(undefined), {
    cliPath: 'jadeer',
    enableDiagnostics: true,
    diagnosticDebounceMs: 300,
    checkTimeoutMs: 10000,
    maxDocumentChars: 400000
  });
  assert.ok(Object.isFrozen(cfg.DEFAULT_CONFIG));
});

test('normalizeInitializationOptions: missing / wrong-typed / non-object input falls back to defaults', () => {
  for (const raw of [null, undefined, 'x', 42, [], true]) {
    assert.deepEqual(cfg.normalizeInitializationOptions(raw), cfg.normalizeInitializationOptions({}));
  }
  const r = cfg.normalizeInitializationOptions({
    cliPath: 123,
    enableDiagnostics: 'yes',
    diagnosticDebounceMs: 'fast',
    checkTimeoutMs: null,
    maxDocumentChars: {},
    unknownField: 'ignored',
    enabled: true,
    nodePath: 'x',
    serverPath: 'y'
  });
  assert.deepEqual(r, {
    cliPath: 'jadeer',
    enableDiagnostics: true,
    diagnosticDebounceMs: 300,
    checkTimeoutMs: 10000,
    maxDocumentChars: 400000
  });
  assert.deepEqual(Object.keys(r).sort(), ['checkTimeoutMs', 'cliPath', 'diagnosticDebounceMs', 'enableDiagnostics', 'maxDocumentChars']);
});

test('normalizeInitializationOptions: numbers are floored and clamped to the allowed ranges', () => {
  const r = cfg.normalizeInitializationOptions({
    cliPath: '  C:\\Program Files\\Jadeer Tools\\jadeer.exe  ',
    enableDiagnostics: false,
    diagnosticDebounceMs: 99999,
    checkTimeoutMs: 1,
    maxDocumentChars: 0
  });
  assert.equal(r.cliPath, '  C:\\Program Files\\Jadeer Tools\\jadeer.exe  ', 'a non-empty cliPath is kept verbatim');
  assert.equal(r.enableDiagnostics, false);
  assert.equal(r.diagnosticDebounceMs, 5000);
  assert.equal(r.checkTimeoutMs, 1000);
  assert.equal(r.maxDocumentChars, 1);

  const r2 = cfg.normalizeInitializationOptions({
    diagnosticDebounceMs: -5,
    checkTimeoutMs: 999999,
    maxDocumentChars: 999999999999
  });
  assert.equal(r2.diagnosticDebounceMs, 0);
  assert.equal(r2.checkTimeoutMs, 120000);
  assert.equal(r2.maxDocumentChars, 10000000);

  const r3 = cfg.normalizeInitializationOptions({
    diagnosticDebounceMs: 12.9,
    checkTimeoutMs: 5000.9,
    maxDocumentChars: 64.7
  });
  assert.equal(r3.diagnosticDebounceMs, 12);
  assert.equal(r3.checkTimeoutMs, 5000);
  assert.equal(r3.maxDocumentChars, 64);

  assert.equal(cfg.normalizeInitializationOptions({ diagnosticDebounceMs: 0 }).diagnosticDebounceMs, 0);
  assert.equal(cfg.normalizeInitializationOptions({ diagnosticDebounceMs: 5000 }).diagnosticDebounceMs, 5000);
  assert.equal(cfg.normalizeInitializationOptions({ checkTimeoutMs: 120000 }).checkTimeoutMs, 120000);
  assert.equal(cfg.normalizeInitializationOptions({ maxDocumentChars: 10000000 }).maxDocumentChars, 10000000);
});

test('normalizeInitializationOptions: NaN / Infinity are invalid (defaults); whitespace-only cliPath defaults', () => {
  const r = cfg.normalizeInitializationOptions({
    cliPath: '   ',
    diagnosticDebounceMs: Number.NaN,
    checkTimeoutMs: Number.POSITIVE_INFINITY,
    maxDocumentChars: Number.NEGATIVE_INFINITY
  });
  assert.equal(r.cliPath, 'jadeer');
  assert.equal(r.diagnosticDebounceMs, 300);
  assert.equal(r.checkTimeoutMs, 10000);
  assert.equal(r.maxDocumentChars, 400000);
});
