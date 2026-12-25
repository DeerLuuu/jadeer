'use strict';

// Test-only fake LSP server used by lsp-client.test.js / lsp-extension tests.
// It is launched exactly like the real server: `node lsp-fake-server.js --stdio`.
// Behaviour is selected with environment variables inherited from the test
// process (the client always passes [serverPath, '--stdio']):
//
//   JADEER_LSP_FAKE_MODE:
//     normal            initialize/shutdown + canned feature results +
//                       publishDiagnostics on didOpen
//     silent            read stdin but never answer (initialize timeout)
//     exit-immediately  exit 7 before reading anything (early-exit candidate)
//     slow              answer feature requests after 300 ms (cancellation)
//     crash-after-ready initialize, then exit 3 shortly after 'initialized'
//                       and never answer feature requests (crash with pending)
//     stderr            normal + a line written to stderr
//   JADEER_LSP_FAKE_LOG: append JSONL records ({type:'message',...}) so tests
//   can assert the exact order/payload of messages the client sent.
//
// This file is intentionally independent of lsp/jsonrpc.js: it is test data,
// not production code.

const fs = require('fs');

const mode = process.env.JADEER_LSP_FAKE_MODE || 'normal';
const logPath = process.env.JADEER_LSP_FAKE_LOG || '';

function record(entry) {
  if (!logPath) return;
  try { fs.appendFileSync(logPath, JSON.stringify(entry) + '\n'); } catch (_) { /* ignore */ }
}

record({
  type: 'start',
  argv: process.argv.slice(2),
  pid: process.pid,
  cwd: process.cwd(),
  electronRunAsNode: process.env.ELECTRON_RUN_AS_NODE || null
});

if (mode === 'exit-immediately') process.exit(7);
if (mode === 'stderr') process.stderr.write('fake-server stderr line one\nsecond stderr line\n');

function writeMessage(message) {
  const body = Buffer.from(JSON.stringify(message), 'utf8');
  process.stdout.write('Content-Length: ' + body.length + '\r\n\r\n');
  process.stdout.write(body);
}

function replyResult(method, params) {
  switch (method) {
    case 'textDocument/completion':
      return [{
        label: 'fakeFn',
        kind: 3,
        detail: 'fake detail',
        documentation: { kind: 'markdown', value: '**fake doc**' },
        insertText: 'fakeFn(${1:x})',
        insertTextFormat: 2,
        sortText: '0_fakeFn',
        filterText: 'fakeFn'
      }, {
        label: 'plainWord',
        kind: 13,
        detail: 'plain',
        insertText: 'plainWord',
        insertTextFormat: 1,
        sortText: '1_plainWord',
        filterText: 'plainWord'
      }];
    case 'textDocument/hover':
      return {
        contents: { kind: 'markdown', value: '```jadeer\nfake hover\n```' },
        range: { start: { line: 0, character: 0 }, end: { line: 0, character: 4 } }
      };
    case 'textDocument/definition':
      return [{
        uri: params && params.textDocument ? params.textDocument.uri : 'file:///fallback.jde',
        range: { start: { line: 1, character: 2 }, end: { line: 1, character: 6 } }
      }];
    case 'textDocument/documentSymbol':
      return [{
        name: 'outer',
        detail: 'the outer symbol',
        kind: 5,
        range: { start: { line: 0, character: 0 }, end: { line: 2, character: 0 } },
        selectionRange: { start: { line: 0, character: 5 }, end: { line: 0, character: 10 } },
        children: [{
          name: 'inner',
          kind: 12,
          range: { start: { line: 1, character: 0 }, end: { line: 1, character: 9 } },
          selectionRange: { start: { line: 1, character: 4 }, end: { line: 1, character: 9 } },
          children: []
        }]
      }];
    case 'textDocument/foldingRange':
      return [
        { startLine: 0, endLine: 2 },
        { startLine: 3, endLine: 4, kind: 'comment' },
        { startLine: 5, endLine: 6, kind: 'imports' }
      ];
    default:
      return null;
  }
}

function handleMessage(message) {
  record({
    type: 'message',
    method: typeof message.method === 'string' ? message.method : null,
    id: Object.prototype.hasOwnProperty.call(message, 'id') ? message.id : null,
    params: Object.prototype.hasOwnProperty.call(message, 'params') ? message.params : null
  });
  if (mode === 'silent') return;
  if (message.method === 'initialize') {
    writeMessage({
      jsonrpc: '2.0',
      id: message.id,
      result: {
        capabilities: {
          positionEncoding: 'utf-16',
          textDocumentSync: { openClose: true, change: 1, save: { includeText: false } },
          completionProvider: { triggerCharacters: ['.', '@'], resolveProvider: false },
          hoverProvider: true,
          definitionProvider: true,
          documentSymbolProvider: true,
          foldingRangeProvider: true
        },
        serverInfo: { name: 'fake-lsp', version: '0.0.1' }
      }
    });
    return;
  }
  if (message.method === 'initialized') {
    if (mode === 'crash-after-ready') setTimeout(() => process.exit(3), 40);
    return;
  }
  if (message.method === 'shutdown') {
    writeMessage({ jsonrpc: '2.0', id: message.id, result: null });
    return;
  }
  if (message.method === 'exit') {
    record({ type: 'exit' });
    process.exit(0);
  }
  if (message.method === 'textDocument/didOpen' && (mode === 'normal' || mode === 'stderr')) {
    const td = message.params && message.params.textDocument ? message.params.textDocument : {};
    setTimeout(() => {
      writeMessage({
        jsonrpc: '2.0',
        method: 'textDocument/publishDiagnostics',
        params: {
          uri: td.uri,
          version: td.version,
          diagnostics: [{
            range: { start: { line: 0, character: 0 }, end: { line: 0, character: 3 } },
            severity: 2,
            code: 'FakeWarn',
            source: 'fake-lsp',
            message: 'fake warning',
            data: { ignored: true }
          }]
        }
      });
    }, 0);
    return;
  }
  if (message.method === 'textDocument/didClose' && (mode === 'normal' || mode === 'stderr')) {
    const td = message.params && message.params.textDocument ? message.params.textDocument : {};
    setTimeout(() => {
      writeMessage({
        jsonrpc: '2.0',
        method: 'textDocument/publishDiagnostics',
        params: { uri: td.uri, diagnostics: [] }
      });
    }, 0);
    return;
  }
  if (typeof message.method === 'string' && message.method.indexOf('textDocument/') === 0 &&
      Object.prototype.hasOwnProperty.call(message, 'id') && message.id !== null) {
    if (mode === 'crash-after-ready') return; // stay pending until exit
    const delay = mode === 'slow' ? 300 : 0;
    setTimeout(() => {
      writeMessage({ jsonrpc: '2.0', id: message.id, result: replyResult(message.method, message.params) });
    }, delay);
  }
}

let buffer = Buffer.alloc(0);
let expectedBody = -1;

function processBuffer() {
  while (true) {
    if (expectedBody < 0) {
      const end = buffer.indexOf('\r\n\r\n');
      if (end === -1) return;
      const header = buffer.slice(0, end).toString('ascii');
      const match = /content-length:\s*(\d+)/i.exec(header);
      if (!match) { record({ type: 'error', message: 'bad header' }); process.exit(2); }
      expectedBody = Number(match[1]);
      buffer = buffer.slice(end + 4);
    }
    if (buffer.length < expectedBody) return;
    const body = buffer.slice(0, expectedBody);
    buffer = buffer.slice(expectedBody);
    expectedBody = -1;
    let message;
    try { message = JSON.parse(body.toString('utf8')); } catch (err) {
      record({ type: 'error', message: 'bad json: ' + err.message });
      continue;
    }
    handleMessage(message);
  }
}

process.stdin.on('data', (chunk) => {
  if (mode === 'silent') {
    record({ type: 'silent-bytes', bytes: chunk.length });
    return;
  }
  buffer = Buffer.concat([buffer, chunk]);
  processBuffer();
});
process.stdin.on('end', () => {
  record({ type: 'eof' });
  process.exit(0);
});
