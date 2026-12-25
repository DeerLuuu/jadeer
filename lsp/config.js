'use strict';

// Frozen constants and configuration normalization for the Jadeer minimal LSP.
// Contract: docs/JADEER_LSP_CONTRACT.md §4.9, §6.2, §8.1.
// Zero third-party dependencies; CommonJS; Node.js >= 16.17 compatible.

const SERVER_NAME = 'jadeer-lsp';
const SERVER_VERSION = '1.0.0';

// §4.9 hard limits (exported so tests can reference the frozen values).
const MAX_MESSAGE_BYTES = 32 * 1024 * 1024;
const MAX_HEADER_BYTES = 16 * 1024;
const MAX_CLI_STDOUT_BYTES = 16 * 1024 * 1024;
const MAX_CLI_STDERR_BYTES = 64 * 1024;
const MAX_SHADOW_FILES = 4000;
const MAX_SHADOW_BYTES = 32 * 1024 * 1024;
const MAX_CONCURRENT_CHECKS = 2;
const KILL_GRACE_MS = 1500;

// §8.1 defaults / allowed ranges.
const DEFAULT_CLI_PATH = 'jadeer';
const DEFAULT_ENABLE_DIAGNOSTICS = true;
const DEFAULT_DIAGNOSTIC_DEBOUNCE_MS = 300;
const MIN_DIAGNOSTIC_DEBOUNCE_MS = 0;
const MAX_DIAGNOSTIC_DEBOUNCE_MS = 5000;
const DEFAULT_CHECK_TIMEOUT_MS = 10000;
const MIN_CHECK_TIMEOUT_MS = 1000;
const MAX_CHECK_TIMEOUT_MS = 120000;
const DEFAULT_MAX_DOCUMENT_CHARS = 400000;
const MIN_MAX_DOCUMENT_CHARS = 1;
const MAX_MAX_DOCUMENT_CHARS = 10000000;

// How long an exit waits (at most) for killed children / temp-dir cleanup.
const EXIT_CLEANUP_WAIT_MS = 600;

/**
 * Clamp a finite number into [min, max] using the same semantics as the
 * legacy toolkit (floor then clamp). Non-numbers / non-finite values fall
 * back to the default. This is the "钳制 + 非法/缺失 → 默认" rule of §8.1.
 */
function clampNumber(value, min, max, fallback) {
  if (typeof value !== 'number' || !Number.isFinite(value)) return fallback;
  return Math.min(max, Math.max(min, Math.floor(value)));
}

function normalizeCliPath(value) {
  if (typeof value === 'string' && value.trim() !== '') return value;
  return DEFAULT_CLI_PATH;
}

/** Normalize `initializationOptions` (unknown fields ignored, bad types → defaults). */
function normalizeInitializationOptions(raw) {
  let r = raw;
  if (r === null || r === undefined || typeof r !== 'object' || Array.isArray(r)) r = {};
  return {
    cliPath: normalizeCliPath(r.cliPath),
    enableDiagnostics: typeof r.enableDiagnostics === 'boolean' ? r.enableDiagnostics : DEFAULT_ENABLE_DIAGNOSTICS,
    diagnosticDebounceMs: clampNumber(r.diagnosticDebounceMs, MIN_DIAGNOSTIC_DEBOUNCE_MS, MAX_DIAGNOSTIC_DEBOUNCE_MS, DEFAULT_DIAGNOSTIC_DEBOUNCE_MS),
    checkTimeoutMs: clampNumber(r.checkTimeoutMs, MIN_CHECK_TIMEOUT_MS, MAX_CHECK_TIMEOUT_MS, DEFAULT_CHECK_TIMEOUT_MS),
    maxDocumentChars: clampNumber(r.maxDocumentChars, MIN_MAX_DOCUMENT_CHARS, MAX_MAX_DOCUMENT_CHARS, DEFAULT_MAX_DOCUMENT_CHARS)
  };
}

const DEFAULT_CONFIG = Object.freeze(normalizeInitializationOptions({}));

module.exports = {
  SERVER_NAME,
  SERVER_VERSION,
  MAX_MESSAGE_BYTES,
  MAX_HEADER_BYTES,
  MAX_CLI_STDOUT_BYTES,
  MAX_CLI_STDERR_BYTES,
  MAX_SHADOW_FILES,
  MAX_SHADOW_BYTES,
  MAX_CONCURRENT_CHECKS,
  KILL_GRACE_MS,
  DEFAULT_CLI_PATH,
  DEFAULT_ENABLE_DIAGNOSTICS,
  DEFAULT_DIAGNOSTIC_DEBOUNCE_MS,
  MIN_DIAGNOSTIC_DEBOUNCE_MS,
  MAX_DIAGNOSTIC_DEBOUNCE_MS,
  DEFAULT_CHECK_TIMEOUT_MS,
  MIN_CHECK_TIMEOUT_MS,
  MAX_CHECK_TIMEOUT_MS,
  DEFAULT_MAX_DOCUMENT_CHARS,
  MIN_MAX_DOCUMENT_CHARS,
  MAX_MAX_DOCUMENT_CHARS,
  EXIT_CLEANUP_WAIT_MS,
  clampNumber,
  normalizeCliPath,
  normalizeInitializationOptions,
  DEFAULT_CONFIG
};
