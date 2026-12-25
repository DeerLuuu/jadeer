'use strict';

// t4 — activate()/deactivate() integration through a mocked `vscode` module
// (BOOT B08, EXT E01/E15/E16, manifest/activation compatibility).
// The built-in client factory is replaced in-process so no real server spawn
// is needed for the activation assertions; real-server end-to-end coverage
// lives in lsp-extension.test.js / lsp-native.test.js.

const { test } = require('node:test');
const assert = require('node:assert/strict');
const Module = require('module');

const {
  ROOT, READY_RESULT, FakeLspClient, waitFor, sleep
} = require('./lsp-helpers');
const { createMockVscode } = require('./mock-vscode');
const clientModule = require('../../lsp/client');

async function withMockVscode(mock, fn) {
  const originalLoad = Module._load;
  const extPath = require.resolve('../../extension.js');
  Module._load = function (request, parent, isMain) {
    if (request === 'vscode') return mock;
    return originalLoad.apply(this, arguments);
  };
  try {
    delete require.cache[extPath];
    const ext = require('../../extension.js');
    return await fn(ext);
  } finally {
    Module._load = originalLoad;
    delete require.cache[extPath];
  }
}

async function withPatchedFactory(factory, fn) {
  const original = clientModule.createLspClient;
  clientModule.createLspClient = factory;
  try {
    return await fn();
  } finally {
    clientModule.createLspClient = original;
  }
}

test('activate/deactivate (mocked vscode): reads jadeer.lsp.* via getConfiguration, hands initializationOptions to the client, registers providers/commands/collection, forwards features, stops on deactivate and is repeatable', async () => {
  const mock = createMockVscode();
  mock.configuration['jadeer.toolkit.cliPath'] = 'C:/Program Files/Jadeer CLI/jadeer.exe';
  mock.configuration['jadeer.lsp.enableDiagnostics'] = false;
  mock.configuration['jadeer.lsp.diagnosticDebounceMs'] = 123;
  mock.configuration['jadeer.lsp.checkTimeoutMs'] = 4321;
  mock.configuration['jadeer.lsp.maxDocumentChars'] = 250000;
  mock.workspace.workspaceFolders = [{ uri: { toString: () => 'file:///S:/jadeerWorkspace' }, name: 'jadeerWorkspace' }];

  const created = [];
  const factory = (options) => {
    const c = new FakeLspClient(options);
    c.auto = { result: READY_RESULT };
    created.push(c);
    return c;
  };

  await withPatchedFactory(factory, async () => {
    await withMockVscode(mock, async (ext) => {
      assert.equal(typeof ext.activate, 'function');
      assert.equal(typeof ext.deactivate, 'function');
      assert.deepEqual(Object.keys(ext).sort(), ['activate', 'createProviders', 'deactivate']);
      const context = { subscriptions: [] };
      let returned = 'not-called';
      assert.doesNotThrow(() => { returned = ext.activate(context); });
      assert.equal(returned, undefined, 'activate stays fail-soft and returns undefined');

      // Registrations happen synchronously during activate.
      assert.equal(mock.registered.completion.length, 1);
      assert.equal(mock.registered.hover.length, 1);
      assert.equal(mock.registered.definition.length, 1);
      assert.equal(mock.registered.documentSymbol.length, 1);
      assert.equal(mock.registered.folding.length, 1);
      assert.equal(mock.registered.formatting.length, 1);
      assert.equal(mock.registered.rangeFormatting.length, 1);
      assert.equal(mock.outputChannels.length, 1);
      assert.equal(mock.outputChannels[0].name, 'Jadeer Toolkit');
      assert.equal(mock.diagnosticCollections.length, 1, 'LSP mode creates the jadeer collection eagerly');
      assert.equal(mock.diagnosticCollections[0].name, 'jadeer');
      assert.deepEqual(Array.from(mock.registeredCommands.keys()).sort(),
        ['jadeer.lsp.restart', 'jadeer.toolkit.checkNow', 'jadeer.toolkit.resetService', 'jadeer.toolkit.showOutput']);
      for (const d of context.subscriptions) assert.equal(typeof d.dispose, 'function');
      assert.ok(context.subscriptions.length > 10);

      // The client factory is called asynchronously (after activate returns)
      // with settings read from the mocked workspace configuration.
      await waitFor(() => created.length === 1, 3000, 'client factory call');
      const client = created[0];
      const options = client.options;
      assert.equal(options.cwd, ROOT, 'cwd = extension root');
      assert.ok(options.serverPath.endsWith('server.js') || /lsp[\\/]server\.js$/.test(options.serverPath), 'default serverPath = <extensionRoot>/lsp/server.js: ' + options.serverPath);
      assert.equal(options.nodePath, '', 'empty nodePath → automatic node selection');
      const params = options.initializeParams;
      assert.deepEqual(params.initializationOptions, {
        cliPath: 'C:/Program Files/Jadeer CLI/jadeer.exe',
        enableDiagnostics: false,
        diagnosticDebounceMs: 123,
        checkTimeoutMs: 4321,
        maxDocumentChars: 250000
      });
      assert.deepEqual(params.capabilities.general.positionEncodings, ['utf-16']);
      assert.deepEqual(params.workspaceFolders, [{ uri: 'file:///S:/jadeerWorkspace', name: 'jadeerWorkspace' }]);
      assert.equal(params.rootUri, 'file:///S:/jadeerWorkspace');
      assert.equal(params.clientInfo.name, 'jadeer-vscode');

      // fake client auto-resolves start(); the extension marks ready after resync.
      await waitFor(() => mock.outputChannels[0].lines.join('\n').includes('[lsp] LSP server ready'), 3000, 'LSP ready log');

      // Feature round trip through the vscode-facing provider.
      const doc = mock.openDocument({ fsPath: 'S:/jadeerWorkspace/demo.jde', text: 'func main() -> void:\n    pass\n', version: 4 });
      mock.setActiveEditor(doc);
      assert.equal(client.notificationsOf('textDocument/didOpen').length, 1);
      assert.equal(client.notificationsOf('textDocument/didOpen')[0].params.textDocument.text, doc.getText());
      const items = await mock.provider('completion').provideCompletionItems(doc, doc.positionAt(4));
      assert.equal(items[0].label, 'fakeFn');
      assert.equal(items[0].kind, mock.CompletionItemKind.Function, 'LSP CompletionItemKind.Function 3 → vscode Function 2');
      assert.ok(items[0].insertText instanceof mock.SnippetString);
      assert.ok(items[0].documentation instanceof mock.MarkdownString);
      assert.equal(items[0].range, undefined);
      const hover = await mock.provider('hover').provideHover(doc, doc.positionAt(0));
      assert.ok(hover instanceof mock.Hover);
      const locs = await mock.provider('definition').provideDefinition(doc, doc.positionAt(0));
      assert.equal(locs[0].uri.toString(), doc.uri.toString());
      const symbols = await mock.provider('documentSymbol').provideDocumentSymbols(doc);
      assert.equal(symbols[0].kind, mock.SymbolKind.Class);
      assert.equal(symbols[0].children[0].kind, mock.SymbolKind.Function);
      const folds = await mock.provider('folding').provideFoldingRanges(doc);
      assert.equal(folds.length, 3);

      // ---- deactivate: stop initiated synchronously, channel disposed, no throw ----
      assert.doesNotThrow(() => ext.deactivate());
      assert.equal(client.stopCalls, 1, 'deactivate() calls client.stop() synchronously');
      assert.equal(mock.outputChannels[0].disposed, true);
      assert.doesNotThrow(() => ext.deactivate());
      ext.deactivate();
      assert.equal(client.stopCalls, 1, 'repeated deactivate is safe and does not stop twice');

      // Disposing the context subscriptions afterwards is also a no-op for the client.
      for (const d of context.subscriptions) { try { d.dispose(); } catch (_) { /* ignore */ } }
      assert.equal(client.stopCalls, 1);
      assert.equal(created.length, 1, 'no additional client is created during teardown');

      const out = mock.outputChannels[0].lines.join('\n');
      assert.ok(out.includes('[lsp]'), 'LSP logs go through the Jadeer Toolkit output channel with the [lsp] prefix');
      assert.ok(!out.includes('[ERROR]'), 'no error-level logs during a successful activation: ' + out);
    });
  });
});

test('B08: activate with jadeer.lsp.enabled=false never calls the client factory (no spawn, no node/server path resolution) and legacy behaviour is intact', async () => {
  const mock = createMockVscode();
  mock.configuration['jadeer.lsp.enabled'] = false;
  mock.configuration['jadeer.toolkit.enableDiagnostics'] = false;
  mock.configuration['jadeer.toolkit.cliPath'] = 'jadeer';
  let factoryCalls = 0;
  const factory = () => { factoryCalls += 1; throw new Error('factory must not be called when disabled'); };

  await withPatchedFactory(factory, async () => {
    await withMockVscode(mock, async (ext) => {
      const context = { subscriptions: [] };
      assert.doesNotThrow(() => ext.activate(context));
      await sleep(120);
      assert.equal(factoryCalls, 0, 'no LSP client is created when disabled');
      assert.equal(mock.registered.completion.length, 1);
      assert.equal(mock.registered.hover.length, 1);
      assert.equal(mock.registered.definition.length, 1);
      assert.equal(mock.registered.documentSymbol.length, 1);
      assert.equal(mock.registered.folding.length, 1);
      assert.equal(mock.registered.formatting.length, 1);
      assert.equal(mock.diagnosticCollections.length, 0, 'legacy diagnostics disabled via settings → no collection (HEAD behaviour)');
      const out = mock.outputChannels[0].lines.join('\n');
      assert.ok(!out.includes('[lsp]'), 'disabled mode logs nothing LSP-related: ' + out);
      assert.ok(out.includes('Jadeer Toolkit activated'));
      // Legacy completion still works synchronously without any LSP.
      const doc = mock.openDocument({ fsPath: 'S:/proj/a.jde', text: 'func main() -> void:\n    ' });
      mock.setActiveEditor(doc);
      const items = mock.provider('completion').provideCompletionItems(doc, doc.positionAt(doc.getText().length));
      assert.ok(Array.isArray(items), 'legacy completion provider is synchronous again');
      assert.ok(items.length > 0, 'legacy completion candidates are served');
      assert.doesNotThrow(() => ext.deactivate());
    });
  });
});

test('E15 fail-soft: a client factory that throws does not break activation; the extension logs and falls back locally; deactivate still works', async () => {
  const mock = createMockVscode();
  mock.configuration['jadeer.lsp.enableDiagnostics'] = false;
  let factoryCalls = 0;
  const factory = () => { factoryCalls += 1; throw new Error('simulated client factory failure'); };

  await withPatchedFactory(factory, async () => {
    await withMockVscode(mock, async (ext) => {
      const context = { subscriptions: [] };
      let returned;
      assert.doesNotThrow(() => { returned = ext.activate(context); });
      assert.equal(returned, undefined);
      await waitFor(() => factoryCalls === 1, 3000, 'factory call');
      await waitFor(() => mock.outputChannels[0].lines.join('\n').includes('LSP server failed to start'), 3000, 'failure log');
      const out = mock.outputChannels[0].lines.join('\n');
      assert.ok(out.includes('simulated client factory failure'));
      assert.ok(out.includes('[lsp]'), 'failure logged through the output channel with [lsp]');
      assert.equal(mock.messages.error.length, 0, 'no modal error dialogs');
      assert.equal(mock.messages.info.length, 1, 'one non-modal info hint');
      assert.ok(mock.registered.completion.length === 1 && mock.registered.formatting.length === 1, 'providers are still registered');
      const doc = mock.openDocument({ fsPath: 'S:/proj/fallback.jde', text: 'func main() -> void:\n    ' });
      mock.setActiveEditor(doc);
      const items = mock.provider('completion').provideCompletionItems(doc, doc.positionAt(doc.getText().length));
      assert.ok(Array.isArray(items) && items.length > 0, 'local fallback serves completion');
      assert.equal(mock.latestStatus().text, 'Jadeer: LSP 不可用');
      assert.doesNotThrow(() => ext.deactivate());
      assert.equal(mock.outputChannels[0].disposed, true);
    });
  });
});
