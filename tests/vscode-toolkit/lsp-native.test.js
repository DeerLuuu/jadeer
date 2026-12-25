'use strict';

// t4 — real native CLI through the real LSP server and the embedded client
// (full extension stack with mock-vscode). DIAG/EXT E07/E08/E11/E12.
// Skipped only when the reference native binary is missing on this machine.

const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const path = require('path');
const { pathToFileURL } = require('url');

const {
  NATIVE_CLI, HAS_NATIVE, createHarness, makeTempDir, removeDir, sleep, waitFor
} = require('./lsp-helpers');

const DIAG_TEXT = 'func main() -> void:\n    print(undefined_name)\n';
const CLEAN_TEXT = 'func main() -> void:\n    print(1)\n';

async function waitReady(h) {
  await waitFor(() => h.status() === 'Jadeer: LSP 就绪' || /\d+ 问题/.test(h.status()), 12000, 'LSP ready status');
}

test('E07/E08 real native: dirty buffer diagnostics via shadow workspace, zero writes, change clears, save rechecks, close clears', { skip: !HAS_NATIVE }, async () => {
  const dir = makeTempDir('jadeer-t4-native-');
  const projDir = path.join(dir, 'not-on-disk');
  fs.mkdirSync(projDir);
  const fsPath = path.join(projDir, 'main.jde'); // deliberately does NOT exist on disk
  const h = createHarness({ lsp: { enableDiagnostics: true, diagnosticDebounceMs: 30, checkTimeoutMs: 10000 } });
  try {
    assert.equal(h.toolkit.cliPath, NATIVE_CLI);
    const doc = h.mock.openDocument({ fsPath, text: DIAG_TEXT, version: 1 });
    h.mock.setActiveEditor(doc);
    await waitReady(h);
    await waitFor(() => h.mock.diagnosticsFor(doc).length > 0, 15000, 'UndefinedName diagnostic from the real native CLI');
    const diags = h.mock.diagnosticsFor(doc);
    assert.equal(diags.length, 1);
    const d = diags[0];
    assert.equal(d.code, 'UndefinedName');
    assert.equal(d.source, 'jadeer-cli');
    assert.equal(d.severity, h.mock.DiagnosticSeverity.Error);
    assert.equal(d.message, "undefined name 'undefined_name'");
    assert.deepEqual([d.range.start.line, d.range.start.character, d.range.end.line, d.range.end.character], [1, 10, 1, 24],
      'native scalar columns 16..30 → LSP/vscode UTF-16 columns on "    print(undefined_name)"');
    assert.equal(h.mock.latestStatus().text, 'Jadeer: 1 问题');
    assert.equal(h.mock.diagnosticCollections.length, 1);
    // The unsaved buffer was NEVER written back into the user's tree (§6.8).
    assert.equal(fs.existsSync(fsPath), false, 'unsaved document must not be written to its real path');
    assert.deepEqual(fs.readdirSync(projDir), [], 'nothing was materialized in the user project directory');
    await waitFor(() => h.textLogs().includes('diagnostics published'), 3000, 'server stderr to report the published diagnostics');
    assert.ok(h.textLogs().includes('[lsp]'), 'server stderr is forwarded with the [lsp] prefix');
    assert.equal(h.runCheckCalls, 0, 'legacy CLI diagnostics bridge was never used');

    // Change to clean → didChange (debounced) → server republishes [].
    h.mock.changeDocument(doc, CLEAN_TEXT);
    await waitFor(() => h.mock.diagnosticsFor(doc).length === 0, 15000, 'diagnostics cleared after the buffer becomes clean');
    assert.equal(h.mock.latestStatus().text, 'Jadeer: LSP 就绪');

    // Introduce the error again, then didSave must recheck immediately (even
    // though the version did not change between save and the previous state).
    h.mock.changeDocument(doc, DIAG_TEXT);
    h.mock.saveDocument(doc);
    await waitFor(() => h.mock.diagnosticsFor(doc).length === 1, 15000, 'diagnostic after save');

    // Close → diagnostics cleared, still nothing written on disk.
    h.mock.closeDocument(doc);
    assert.deepEqual(h.mock.diagnosticsFor(doc), [], 'closing the document clears its diagnostics');
    assert.equal(fs.existsSync(fsPath), false);
    assert.deepEqual(fs.readdirSync(projDir), []);
    assert.equal(h.runCheckCalls, 0);
  } finally {
    h.dispose();
    await sleep(150);
    removeDir(dir);
  }
});

test('E11 real chain: percent-encoded Windows file URI with spaces + Chinese + emoji + drive-letter case; diagnostics and features work end to end', { skip: !HAS_NATIVE }, async () => {
  const dir = makeTempDir('jadeer-t4-uri-');
  const projDir = path.join(dir, '张三 项目 🚀');
  fs.mkdirSync(projDir, { recursive: true });
  const fsPath = path.join(projDir, 'a b ✓.jde');
  fs.writeFileSync(fsPath, DIAG_TEXT, 'utf8');
  const encoded = pathToFileURL(fsPath).toString(); // file:///S:/.../%E5%BC%A0%E4%B8%89%20...
  // Exercise Windows drive-letter case insensitivity with a lowercase letter.
  const lowered = encoded.replace(/^file:\/\/\/([A-Za-z]):/, (m, drive) => 'file:///' + drive.toLowerCase() + ':');
  const uri = {
    scheme: 'file',
    fsPath,
    path: fsPath,
    toString() { return lowered; }
  };
  const h = createHarness({ lsp: { enableDiagnostics: true, diagnosticDebounceMs: 30 } });
  try {
    const doc = h.mock.openDocument({ uri, text: DIAG_TEXT, version: 1, fileName: fsPath });
    h.mock.setActiveEditor(doc);
    await waitReady(h);
    await waitFor(() => h.mock.diagnosticsFor(doc).length > 0, 15000, 'diagnostics for the non-ASCII/spaced URI');
    const diags = h.mock.diagnosticsFor(doc);
    assert.equal(diags.length, 1);
    assert.equal(diags[0].code, 'UndefinedName');
    assert.deepEqual([diags[0].range.start.line, diags[0].range.start.character, diags[0].range.end.line, diags[0].range.end.character], [1, 10, 1, 24]);
    // The collection is keyed by the decoded/re-encoded Uri; the mock keys by toString(),
    // so a hit proves the publishDiagnostics uri round-tripped byte-for-byte.
    assert.ok(h.mock.diagnosticCollections[0].has({ toString: () => lowered }));

    // Feature requests work on the same URI string (no path decoding on the client side).
    const syms = await h.mock.provider('documentSymbol').provideDocumentSymbols(doc);
    assert.deepEqual(syms.map((s) => s.name), ['main']);
    const items = await h.mock.provider('completion').provideCompletionItems(doc, doc.positionAt(DIAG_TEXT.length));
    assert.ok(Array.isArray(items) && items.length > 0);
    const hover = await h.mock.provider('hover').provideHover(doc, doc.positionAt(DIAG_TEXT.indexOf('print') + 1));
    assert.ok(hover && hover.contents.value.length > 0);
    assert.equal(h.runCheckCalls, 0);
  } finally {
    h.dispose();
    await sleep(150);
    removeDir(dir);
  }
});

test('E12 real native: an untitled document gets diagnostics through a temp single-file shadow; diagnostics uri stays untitled:…', { skip: !HAS_NATIVE }, async () => {
  const h = createHarness({ lsp: { enableDiagnostics: true, diagnosticDebounceMs: 30 } });
  try {
    const doc = h.mock.openDocument({ scheme: 'untitled', fileName: 'Untitled-1', text: DIAG_TEXT, version: 1 });
    h.mock.setActiveEditor(doc);
    assert.equal(doc.uri.toString(), 'untitled:Untitled-1');
    await waitReady(h);
    await waitFor(() => h.mock.diagnosticsFor(doc).length > 0, 15000, 'diagnostics for the untitled document');
    const diags = h.mock.diagnosticsFor(doc);
    assert.equal(diags.length, 1);
    assert.equal(diags[0].code, 'UndefinedName');
    assert.deepEqual([diags[0].range.start.line, diags[0].range.start.character, diags[0].range.end.line, diags[0].range.end.character], [1, 10, 1, 24]);
    // Diagnostics are keyed under the original untitled: URI.
    assert.ok(h.mock.diagnosticCollections[0].has(doc.uri));

    const items = await h.mock.provider('completion').provideCompletionItems(doc, doc.positionAt(DIAG_TEXT.length));
    assert.ok(Array.isArray(items) && items.length > 0, 'completion works on untitled buffers');
    const syms = await h.mock.provider('documentSymbol').provideDocumentSymbols(doc);
    assert.deepEqual(syms.map((s) => s.name), ['main']);

    h.mock.closeDocument(doc);
    assert.deepEqual(h.mock.diagnosticsFor(doc), []);
    assert.equal(h.runCheckCalls, 0);
  } finally {
    h.dispose();
    await sleep(150);
  }
});
