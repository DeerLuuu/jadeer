'use strict';

// t5 fixture: a tiny LSP peer that records every received message (in order)
// to the JSONL file named by env T5_RECORD and answers initialize/shutdown.
// It publishes no diagnostics and is NOT the production server.

const fs = require('fs');
const recordFile = process.env.T5_RECORD;
if (recordFile) fs.writeFileSync(recordFile, '', 'utf8');

let buffer = Buffer.alloc(0);

function record(message) {
  if (recordFile) fs.appendFileSync(recordFile, JSON.stringify(message) + '\n', 'utf8');
}

function send(message) {
  const body = Buffer.from(JSON.stringify(message), 'utf8');
  process.stdout.write(Buffer.concat([Buffer.from('Content-Length: ' + body.length + '\r\n\r\n', 'ascii'), body]));
}

process.stdin.on('data', (chunk) => {
  buffer = Buffer.concat([buffer, chunk]);
  while (true) {
    const end = buffer.indexOf('\r\n\r\n');
    if (end === -1) return;
    const head = buffer.slice(0, end).toString('ascii');
    const m = /content-length:\s*(\d+)/i.exec(head);
    if (!m) return;
    const length = Number(m[1]);
    if (buffer.length < end + 4 + length) return;
    const body = buffer.slice(end + 4, end + 4 + length);
    buffer = buffer.slice(end + 4 + length);
    let msg;
    try { msg = JSON.parse(body.toString('utf8')); } catch (_) { continue; }
    record(msg);
    if (Object.prototype.hasOwnProperty.call(msg, 'id')) {
      if (msg.method === 'initialize') {
        send({
          jsonrpc: '2.0', id: msg.id,
          result: {
            capabilities: {
              positionEncoding: 'utf-16',
              textDocumentSync: { openClose: true, change: 1, save: { includeText: false } },
              completionProvider: { triggerCharacters: ['.', '@'], resolveProvider: false },
              hoverProvider: true, definitionProvider: true, documentSymbolProvider: true, foldingRangeProvider: true
            },
            serverInfo: { name: 't5-recording-server', version: '0.0.1' }
          }
        });
      } else if (msg.method === 'shutdown') {
        send({ jsonrpc: '2.0', id: msg.id, result: null });
      } else if (msg.method === 'textDocument/documentSymbol') {
        send({ jsonrpc: '2.0', id: msg.id, result: [] });
      } else if (msg.method === 'textDocument/completion') {
        send({ jsonrpc: '2.0', id: msg.id, result: [] });
      } else if (msg.method === 'textDocument/hover' || msg.method === 'textDocument/definition') {
        send({ jsonrpc: '2.0', id: msg.id, result: null });
      } else if (msg.method === 'textDocument/foldingRange') {
        send({ jsonrpc: '2.0', id: msg.id, result: [] });
      }
    } else if (msg.method === 'exit') {
      process.exit(0);
    }
  }
});
process.stdin.on('end', () => process.exit(0));
