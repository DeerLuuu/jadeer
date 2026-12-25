'use strict';

// Minimal in-memory VS Code API mock used by adapter.test.js.
// API surface is limited to what the adapter contract (§6.2) needs.

const path = require('path');

class Disposable {
  constructor(dispose) {
    this._dispose = dispose;
    this.disposed = false;
  }
  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    if (typeof this._dispose === 'function') this._dispose();
  }
}

class EventEmitter {
  constructor() {
    this._listeners = new Set();
    this.event = (listener) => {
      this._listeners.add(listener);
      return new Disposable(() => this._listeners.delete(listener));
    };
  }
  fire(value) {
    for (const listener of Array.from(this._listeners)) {
      try { listener(value); } catch (_) { /* ignore listener errors in the mock */ }
    }
  }
  dispose() { this._listeners.clear(); }
}

class Position {
  constructor(line, character) {
    this.line = line;
    this.character = character;
  }
}

class Range {
  constructor(a, b, c, d) {
    if (typeof a === 'number') {
      this.start = new Position(a, b);
      this.end = new Position(c, d);
    } else {
      this.start = a;
      this.end = b;
    }
  }
}

class Location {
  constructor(uri, range) {
    this.uri = uri;
    this.range = range;
  }
}

class MarkdownString {
  constructor(value) {
    this.value = value === undefined || value === null ? '' : String(value);
    this.isTrusted = false;
  }
}

class SnippetString {
  constructor(value) {
    this.value = value === undefined || value === null ? '' : String(value);
  }
}

class CompletionItem {
  constructor(label, kind) {
    this.label = label;
    this.kind = kind;
    this.detail = undefined;
    this.documentation = undefined;
    this.insertText = undefined;
    this.sortText = undefined;
    this.filterText = undefined;
  }
}

class Hover {
  constructor(contents, range) {
    this.contents = contents;
    this.range = range;
  }
}

class Diagnostic {
  constructor(range, message, severity) {
    this.range = range;
    this.message = message;
    this.severity = severity;
    this.source = undefined;
    this.code = undefined;
  }
}

class DocumentSymbol {
  constructor(name, detail, kind, range, selectionRange) {
    this.name = name;
    this.detail = detail;
    this.kind = kind;
    this.range = range;
    this.selectionRange = selectionRange;
    this.children = [];
  }
}

class FoldingRange {
  constructor(start, end, kind) {
    this.start = start;
    this.end = end;
    if (kind !== undefined) this.kind = kind;
  }
}

class TextEdit {
  constructor(range, newText) {
    this.range = range;
    this.newText = newText;
  }
  static replace(range, newText) {
    return new TextEdit(range, newText);
  }
}

class MockTextDocument {
  constructor(options) {
    const opts = options || {};
    this._text = typeof opts.text === 'string' ? opts.text : '';
    this.languageId = opts.languageId || 'jadeer';
    this.version = typeof opts.version === 'number' ? opts.version : 1;
    this.uri = opts.uri;
    this.fileName = opts.fileName || (opts.uri && (opts.uri.fsPath || opts.uri.path)) || 'Untitled-1';
    this.isUntitled = !!(opts.uri && opts.uri.scheme === 'untitled');
    this._lineStarts = null;
  }
  _starts() {
    if (this._lineStarts) return this._lineStarts;
    const starts = [0];
    for (let i = 0; i < this._text.length; i++) {
      if (this._text.charCodeAt(i) === 10) starts.push(i + 1);
    }
    this._lineStarts = starts;
    return starts;
  }
  get lineCount() { return this._starts().length; }
  getText(range) {
    if (!range) return this._text;
    return this._text.slice(this.offsetAt(range.start), this.offsetAt(range.end));
  }
  offsetAt(position) {
    const starts = this._starts();
    const line = Math.max(0, Math.min(starts.length - 1, position.line));
    const lineEnd = line + 1 < starts.length ? starts[line + 1] - 1 : this._text.length;
    const offset = starts[line] + Math.max(0, position.character);
    return Math.max(starts[line], Math.min(offset, lineEnd));
  }
  positionAt(offset) {
    const starts = this._starts();
    const o = Math.max(0, Math.min(this._text.length, offset));
    let line = 0;
    for (let i = 0; i < starts.length; i++) {
      if (starts[i] <= o) line = i; else break;
    }
    return new Position(line, o - starts[line]);
  }
  lineAt(line) {
    const starts = this._starts();
    const l = Math.max(0, Math.min(starts.length - 1, line));
    const end = l + 1 < starts.length ? starts[l + 1] - 1 : this._text.length;
    const text = this._text.slice(starts[l], end).replace(/\r$/, '');
    return { lineNumber: l, text, range: new Range(l, 0, l, text.length) };
  }
}

function makeFileUri(fsPath) {
  return {
    scheme: 'file',
    fsPath,
    path: fsPath,
    toString() { return 'file:///' + String(fsPath).replace(/\\/g, '/'); }
  };
}

function makeUntitledUri(name) {
  const n = name || 'Untitled-1';
  return {
    scheme: 'untitled',
    fsPath: '',
    path: n,
    toString() { return 'untitled:' + n; }
  };
}

/**
 * Minimal stand-in for vscode.Uri (needed by the LSP client adapter, which
 * follows the contract: parse the URI strings coming from the server instead
 * of reconstructing paths by hand). `toString()` round-trips the input.
 */
function parseUri(value) {
  const s = value === undefined || value === null ? '' : String(value);
  const match = /^([A-Za-z][A-Za-z0-9+.-]*):(.*)$/.exec(s);
  const scheme = match ? match[1] : '';
  let path = match ? match[2] : s;
  let fsPath = '';
  if (scheme === 'file') {
    try {
      let p = path;
      if (p.startsWith('//')) p = p.slice(2);
      if (/^\/[A-Za-z]:/.test(p)) p = p.slice(1);
      p = decodeURIComponent(p);
      fsPath = p;
      path = '/' + p.replace(/\\/g, '/');
    } catch (_) { fsPath = path; }
  } else {
    fsPath = '';
  }
  return {
    scheme,
    path,
    fsPath,
    toString() { return s; }
  };
}

function createMockVscode() {
  const disposables = [];
  const registered = {
    completion: [],
    hover: [],
    definition: [],
    documentSymbol: [],
    folding: [],
    formatting: [],
    rangeFormatting: []
  };
  const commands = new Map();
  const executedCommands = [];
  const diagnosticCollections = [];
  const statusBarItems = [];
  const outputChannels = [];
  const messages = { info: [], error: [] };

  const openEmitter = new EventEmitter();
  const changeEmitter = new EventEmitter();
  const saveEmitter = new EventEmitter();
  const closeEmitter = new EventEmitter();
  const configEmitter = new EventEmitter();
  const activeEditorEmitter = new EventEmitter();

  function disposeTracked(disposable) {
    if (disposable) disposables.push(disposable);
    return disposable;
  }

  function uriKey(uri) {
    try { return String(uri.toString()); } catch (_) { return String(uri); }
  }

  function makeCollection(name) {
    const map = new Map();
    const collection = {
      name,
      map,
      set(uri, diagnostics) {
        if (diagnostics && !Array.isArray(diagnostics) && Array.isArray(diagnostics.items)) diagnostics = diagnostics.items;
        if (Array.isArray(diagnostics)) map.set(uriKey(uri), diagnostics.slice());
        else map.delete(uriKey(uri));
      },
      delete(uri) { map.delete(uriKey(uri)); },
      clear() { map.clear(); },
      get(uri) { return map.get(uriKey(uri)) || []; },
      has(uri) { return map.has(uriKey(uri)); },
      forEach(callback) {
        for (const [key, list] of map) callback({ toString: () => key }, list);
      },
      dispose() { map.clear(); },
      _entries() { return Array.from(map.entries()); }
    };
    return collection;
  }

  const languages = {
    registerCompletionItemProvider(selector, provider, ...triggers) {
      registered.completion.push({ selector, provider, triggers });
      return disposeTracked(new Disposable());
    },
    registerHoverProvider(selector, provider) {
      registered.hover.push({ selector, provider });
      return disposeTracked(new Disposable());
    },
    registerDefinitionProvider(selector, provider) {
      registered.definition.push({ selector, provider });
      return disposeTracked(new Disposable());
    },
    registerDocumentSymbolProvider(selector, provider) {
      registered.documentSymbol.push({ selector, provider });
      return disposeTracked(new Disposable());
    },
    registerFoldingRangeProvider(selector, provider) {
      registered.folding.push({ selector, provider });
      return disposeTracked(new Disposable());
    },
    registerDocumentFormattingEditProvider(selector, provider) {
      registered.formatting.push({ selector, provider });
      return disposeTracked(new Disposable());
    },
    registerDocumentRangeFormattingEditProvider(selector, provider) {
      registered.rangeFormatting.push({ selector, provider });
      return disposeTracked(new Disposable());
    },
    createDiagnosticCollection(name) {
      const c = makeCollection(name);
      diagnosticCollections.push(c);
      return c;
    }
  };

  const workspace = {
    textDocuments: [],
    _emitters: { open: openEmitter, change: changeEmitter, save: saveEmitter, close: closeEmitter, config: configEmitter },
    onDidOpenTextDocument: openEmitter.event,
    onDidChangeTextDocument: changeEmitter.event,
    onDidSaveTextDocument: saveEmitter.event,
    onDidCloseTextDocument: closeEmitter.event,
    onDidChangeConfiguration: configEmitter.event,
    getConfiguration(section) {
      return {
        get(key, defaultValue) {
          const full = section ? section + '.' + key : key;
          const cfg = mock.configuration || {};
          if (Object.prototype.hasOwnProperty.call(cfg, full)) return cfg[full];
          if (Object.prototype.hasOwnProperty.call(cfg, key)) return cfg[key];
          return defaultValue;
        }
      };
    }
  };

  const window = {
    activeTextEditor: undefined,
    onDidChangeActiveTextEditor: activeEditorEmitter.event,
    createStatusBarItem(alignment, priority) {
      const item = {
        alignment,
        priority,
        text: '',
        tooltip: undefined,
        command: undefined,
        name: undefined,
        shown: false,
        visible: false,
        disposed: false,
        show() { this.shown = true; this.visible = true; },
        hide() { this.shown = false; this.visible = false; },
        dispose() { this.disposed = true; }
      };
      statusBarItems.push(item);
      return disposeTracked(item);
    },
    createOutputChannel(name) {
      const channel = {
        name,
        lines: [],
        shown: false,
        disposed: false,
        appendLine(line) { this.lines.push(String(line)); },
        append(text) { this.lines.push(String(text)); },
        clear() { this.lines.length = 0; },
        show() { this.shown = true; },
        hide() {},
        dispose() { this.disposed = true; }
      };
      outputChannels.push(channel);
      return disposeTracked(channel);
    },
    showInformationMessage(message, ...items) {
      messages.info.push({ message, items });
      if (mock.infoChoice && items.indexOf(mock.infoChoice) !== -1) return Promise.resolve(mock.infoChoice);
      return Promise.resolve(undefined);
    },
    showErrorMessage(message) {
      messages.error.push({ message });
      return Promise.resolve(undefined);
    }
  };

  const commandsNamespace = {
    registerCommand(name, handler) {
      commands.set(name, handler);
      return disposeTracked(new Disposable(() => commands.delete(name)));
    },
    executeCommand(name, ...args) {
      executedCommands.push({ name, args });
      if (commands.has(name)) return Promise.resolve(commands.get(name)(...args));
      return Promise.resolve(undefined);
    }
  };

  const mock = {
    // namespaces
    languages,
    workspace,
    window,
    commands: commandsNamespace,
    // test registries
    registered,
    registeredCommands: commands,
    executedCommands,
    diagnosticCollections,
    statusBarItems,
    outputChannels,
    messages,
    disposables,
    configuration: {},
    infoChoice: undefined,
    // class-like values
    Disposable,
    EventEmitter,
    Position,
    Range,
    Uri: { parse: parseUri, file: makeFileUri },
    Location,
    MarkdownString,
    SnippetString,
    CompletionItem,
    Hover,
    Diagnostic,
    DocumentSymbol,
    FoldingRange,
    TextEdit,
    CompletionItemKind: {
      Text: 0, Method: 1, Function: 2, Constructor: 3, Field: 4, Variable: 5, Class: 6,
      Interface: 7, Module: 8, Property: 9, Unit: 10, Value: 11, Enum: 12, Keyword: 13,
      Snippet: 14, Color: 15, File: 16, Reference: 17, Folder: 18, EnumMember: 19,
      Constant: 20, Struct: 21, Event: 22, Operator: 23, TypeParameter: 24
    },
    SymbolKind: {
      File: 0, Module: 1, Namespace: 2, Package: 3, Class: 4, Method: 5, Property: 6,
      Field: 7, Constructor: 8, Enum: 9, Interface: 10, Function: 11, Variable: 12,
      Constant: 13, String: 14, Number: 15, Boolean: 16, Array: 17, Object: 18, Key: 19,
      Null: 20, EnumMember: 21, Struct: 22, Event: 23, Operator: 24, TypeParameter: 25
    },
    DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2, Hint: 3 },
    FoldingRangeKind: { Comment: 1, Imports: 2, Region: 3 },
    StatusBarAlignment: { Left: 1, Right: 2 },

    // ---- document helpers -------------------------------------------------
    makeFileUri,
    makeUntitledUri,
    parseUri,
    createDocument(options) {
      const opts = options || {};
      let uri = opts.uri;
      if (!uri) {
        if (opts.scheme === 'untitled' || !opts.fsPath) uri = makeUntitledUri(opts.fileName || 'Untitled-1');
        else uri = makeFileUri(opts.fsPath);
      }
      return new MockTextDocument({ text: opts.text || '', languageId: opts.languageId || 'jadeer', version: opts.version || 1, uri, fileName: opts.fileName });
    },
    openDocument(options) {
      const doc = options instanceof MockTextDocument ? options : this.createDocument(options);
      if (!workspace.textDocuments.includes(doc)) workspace.textDocuments.push(doc);
      openEmitter.fire(doc);
      return doc;
    },
    changeDocument(doc, newText) {
      doc._text = String(newText);
      doc._lineStarts = null;
      doc.version += 1;
      changeEmitter.fire({ document: doc, contentChanges: [{ text: doc._text }] });
      return doc;
    },
    saveDocument(doc) {
      saveEmitter.fire(doc);
      return doc;
    },
    closeDocument(doc) {
      const idx = workspace.textDocuments.indexOf(doc);
      if (idx !== -1) workspace.textDocuments.splice(idx, 1);
      closeEmitter.fire(doc);
      return doc;
    },
    fireDidChangeConfiguration() {
      configEmitter.fire({ affectsConfiguration() { return true; } });
    },
    setActiveEditor(editorOrDoc) {
      let editor = editorOrDoc;
      if (editorOrDoc && typeof editorOrDoc.getText === 'function') editor = { document: editorOrDoc };
      window.activeTextEditor = editor || undefined;
      activeEditorEmitter.fire(window.activeTextEditor);
      return window.activeTextEditor;
    },
    diagnosticsFor(doc) {
      const c = diagnosticCollections[diagnosticCollections.length - 1];
      if (!c) return [];
      return c.get(doc.uri);
    },
    // ---- helpers ----------------------------------------------------------
    executeCommand(name, ...args) {
      return commandsNamespace.executeCommand(name, ...args);
    },
    latestStatus() {
      return statusBarItems[statusBarItems.length - 1];
    },
    // Every provider is registered with the single selector string 'jadeer'.
    provider(kind) {
      return registered[kind][0] && registered[kind][0].provider;
    }
  };

  return mock;
}

function applyTextEdits(text, edits) {
  let out = text;
  const sorted = edits.slice().sort((a, b) => b.range.start.line - a.range.start.line || b.range.start.character - a.range.start.character);
  for (const edit of sorted) {
    out = out.slice(0, offsetOfPosition(text, edit.range.start)) + edit.newText + out.slice(offsetOfPosition(text, edit.range.end));
  }
  return out;
}

function offsetOfPosition(text, position) {
  const starts = [0];
  for (let i = 0; i < text.length; i++) if (text.charCodeAt(i) === 10) starts.push(i + 1);
  const line = Math.max(0, Math.min(starts.length - 1, position.line));
  return Math.min(text.length, starts[line] + position.character);
}

module.exports = {
  createMockVscode,
  MockTextDocument,
  makeFileUri,
  makeUntitledUri,
  parseUri,
  applyTextEdits,
  offsetOfPosition,
  Disposable,
  EventEmitter,
  Position,
  Range,
  Location,
  MarkdownString,
  SnippetString,
  CompletionItem,
  Hover,
  Diagnostic,
  DocumentSymbol,
  FoldingRange,
  TextEdit
};
