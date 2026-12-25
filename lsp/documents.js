'use strict';

// In-memory store of open Jadeer documents (full text sync, §4.4).
// Only `languageId === 'jadeer'` documents are stored. Text is kept verbatim
// (no newline/BOM normalization, no trimming).

const positions = require('./positions');

const JADEER_LANGUAGE_ID = 'jadeer';

function isJadeerLanguage(languageId) {
  return languageId === JADEER_LANGUAGE_ID;
}

class TextDocumentStore {
  constructor(options) {
    const opts = options || {};
    this._log = typeof opts.log === 'function' ? opts.log : function () {};
    this._docs = new Map();
    this._generation = 0;
  }

  _nextGeneration() {
    this._generation += 1;
    return this._generation;
  }

  /**
   * didOpen. Returns the stored document record or null when ignored.
   * A non-jadeer document is not stored at all.
   */
  open(input) {
    const p = input && typeof input === 'object' ? input : {};
    if (typeof p.uri !== 'string' || p.uri.length === 0) return null;
    if (typeof p.languageId !== 'string') return null;
    if (!isJadeerLanguage(p.languageId)) return null;
    if (typeof p.text !== 'string') return null;
    if (!Number.isInteger(p.version)) return null;
    const previous = this._docs.get(p.uri);
    if (previous) this._log('info', 'didOpen for already-open document; replacing buffer: ' + p.uri);
    const doc = {
      uri: p.uri,
      languageId: p.languageId,
      version: p.version,
      text: p.text,
      generation: this._nextGeneration()
    };
    this._docs.set(p.uri, doc);
    return doc;
  }

  /**
   * didChange with one already-resolved full text (the caller validates the
   * contentChanges array; the last item wins). Returns the updated record or
   * null when the document is not open.
   */
  change(uri, version, text) {
    const previous = this._docs.get(uri);
    if (!previous) return null;
    if (!Number.isInteger(version) || typeof text !== 'string') return null;
    const doc = {
      uri,
      languageId: previous.languageId,
      version,
      text,
      generation: this._nextGeneration()
    };
    this._docs.set(uri, doc);
    return doc;
  }

  /** didSave: bump the generation (even when the version is unchanged). */
  save(uri) {
    const previous = this._docs.get(uri);
    if (!previous) return null;
    const doc = {
      uri,
      languageId: previous.languageId,
      version: previous.version,
      text: previous.text,
      generation: this._nextGeneration()
    };
    this._docs.set(uri, doc);
    return doc;
  }

  /** didClose: remove and return the removed record (or null). */
  close(uri) {
    const previous = this._docs.get(uri) || null;
    if (previous) this._docs.delete(uri);
    return previous;
  }

  /** Return the stored record, or null. The object is treated as read-only. */
  get(uri) {
    return this._docs.get(uri) || null;
  }

  has(uri) {
    return this._docs.has(uri);
  }

  /** Map-style [uri, doc] pairs (snapshot). */
  entries() {
    return Array.from(this._docs.entries());
  }

  /** Snapshot array of the stored document records. */
  values() {
    return Array.from(this._docs.values());
  }

  /** Snapshot array of open document records (alias of values()). */
  all() {
    return this.values();
  }

  uris() {
    return Array.from(this._docs.keys());
  }

  get size() {
    return this._docs.size;
  }

  clear() {
    this._docs.clear();
  }
}

module.exports = {
  TextDocumentStore,
  JADEER_LANGUAGE_ID,
  isJadeerLanguage,
  positionToOffset: positions.positionToOffset,
  offsetToPosition: positions.offsetToPosition
};
