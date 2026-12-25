'use strict';

// lsp/documents.js: full-sync document store (§4.4).

const test = require('node:test');
const assert = require('node:assert/strict');

const { TextDocumentStore, isJadeerLanguage, positionToOffset, offsetToPosition } = require('../documents');
const positions = require('../positions');

function newStore() {
  const logs = [];
  const store = new TextDocumentStore({ log: (level, msg) => logs.push([level, msg]) });
  return { store, logs };
}

test('didOpen: stores only jadeer documents, verbatim text, and validates fields', () => {
  const { store, logs } = newStore();
  assert.equal(isJadeerLanguage('jadeer'), true);
  assert.equal(isJadeerLanguage('python'), false);
  assert.equal(isJadeerLanguage(undefined), false);

  const text = '\uFEFFa\r\nb  \r\n\tc\r\n';
  const doc = store.open({ uri: 'file:///a.jde', languageId: 'jadeer', version: 3, text });
  assert.ok(doc);
  assert.equal(doc.uri, 'file:///a.jde');
  assert.equal(doc.languageId, 'jadeer');
  assert.equal(doc.version, 3);
  assert.equal(doc.text, text, 'text must be stored verbatim (BOM, CRLF, trailing spaces)');
  assert.equal(store.get('file:///a.jde'), doc);
  assert.equal(store.size, 1);

  // non-jadeer: completely ignored (not stored)
  assert.equal(store.open({ uri: 'file:///b.py', languageId: 'python', version: 1, text: 'x' }), null);
  assert.equal(store.has('file:///b.py'), false);
  assert.equal(store.size, 1);

  // invalid shapes are ignored
  assert.equal(store.open({ uri: '', languageId: 'jadeer', version: 1, text: 'x' }), null);
  assert.equal(store.open({ uri: 'file:///c.jde', languageId: 'jadeer', version: 1.5, text: 'x' }), null);
  assert.equal(store.open({ uri: 'file:///c.jde', languageId: 'jadeer', version: 1, text: 5 }), null);
  assert.equal(store.open({ uri: 'file:///c.jde', languageId: 7, version: 1, text: 'x' }), null);
  assert.equal(store.open(null), null);
  assert.equal(store.size, 1);
  assert.equal(store.get('file:///missing.jde'), null);
});

test('didOpen for an already-open uri replaces the document and logs a line', () => {
  const { store, logs } = newStore();
  const first = store.open({ uri: 'file:///a.jde', languageId: 'jadeer', version: 1, text: 'one' });
  const second = store.open({ uri: 'file:///a.jde', languageId: 'jadeer', version: 5, text: 'two' });
  assert.notEqual(first, second);
  assert.equal(store.size, 1);
  assert.equal(store.get('file:///a.jde').text, 'two');
  assert.equal(store.get('file:///a.jde').version, 5);
  assert.ok(second.generation > first.generation);
  assert.ok(logs.some(([, m]) => /already-open/.test(m)));
});

test('didChange: replaces text/version, bumps generation; unknown/invalid ignored', () => {
  const { store } = newStore();
  const a = store.open({ uri: 'u1', languageId: 'jadeer', version: 1, text: 'a' });
  const b = store.change('u1', 2, 'becomes longer\r\ntext');
  assert.equal(b.text, 'becomes longer\r\ntext');
  assert.equal(b.version, 2);
  assert.ok(b.generation > a.generation);
  assert.equal(store.get('u1'), b);
  assert.equal(store.change('unknown', 2, 'x'), null);
  assert.equal(store.change('u1', 1.5, 'x'), null);
  assert.equal(store.change('u1', 3, 42), null);
  // Version roll-back is not an error: the last written version wins.
  const c = store.change('u1', 1, 'v-back');
  assert.equal(c.version, 1);
  assert.equal(store.get('u1').text, 'v-back');
});

test('didSave: bumps generation only (same version/text)', () => {
  const { store } = newStore();
  const a = store.open({ uri: 'u1', languageId: 'jadeer', version: 4, text: 'x' });
  const b = store.save('u1');
  assert.ok(b.generation > a.generation);
  assert.equal(b.version, 4);
  assert.equal(b.text, 'x');
  assert.equal(store.save('unknown'), null);
});

test('didClose: removes the document; get returns null afterwards', () => {
  const { store } = newStore();
  store.open({ uri: 'u1', languageId: 'jadeer', version: 1, text: 'x' });
  store.open({ uri: 'u2', languageId: 'jadeer', version: 1, text: 'y' });
  const removed = store.close('u1');
  assert.ok(removed);
  assert.equal(removed.uri, 'u1');
  assert.equal(store.has('u1'), false);
  assert.equal(store.get('u1'), null);
  assert.deepEqual(store.uris(), ['u2']);
  assert.equal(store.size, 1);
  assert.equal(store.close('u1'), null);
});

test('entries/values/all expose snapshots; mutations of the store do not change old snapshots', () => {
  const { store } = newStore();
  store.open({ uri: 'u1', languageId: 'jadeer', version: 1, text: 'x' });
  store.open({ uri: 'u2', languageId: 'jadeer', version: 1, text: 'y' });
  const entries = store.entries();
  assert.equal(entries.length, 2);
  assert.equal(entries[0][0], 'u1');
  assert.equal(entries[0][1].text, 'x');
  assert.deepEqual(store.values().map((d) => d.uri).sort(), ['u1', 'u2']);
  assert.deepEqual(store.all().map((d) => d.uri).sort(), ['u1', 'u2']);
  store.close('u1');
  assert.equal(entries.length, 2, 'snapshot array keeps its entries');
  store.clear();
  assert.equal(store.size, 0);
});

test('re-exported position helpers work on stored documents (UTF-16 code units)', () => {
  const { store } = newStore();
  const doc = store.open({ uri: 'u', languageId: 'jadeer', version: 1, text: 'x = "😀" + bad\n' });
  assert.equal(typeof store.positionToOffset, 'undefined', 'helpers are module exports, not store methods');
  const off = positionToOffset(doc, { line: 0, character: 1 });
  assert.equal(off, 1);
  const p = offsetToPosition(doc, doc.text.indexOf('bad'));
  assert.equal(p.line, 0);
  assert.equal(p.character, 11);
  assert.equal(doc.text.slice(p.character), 'bad\n');
  assert.deepEqual(positions.offsetToPosition(doc, 0), { line: 0, character: 0 });
});
