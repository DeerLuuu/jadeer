'use strict';

// Independent, minimal VS Code API mock for t5 extension-integration checks.
// It is written from the surface that extension.js uses, with the real numeric
// values of VS Code's enums so that LSP→VS Code kind mapping by NAME (not by
// blind subtraction) is actually exercised.

const path = require('path');
const url = require('url');

function makeEvent() {
  const listeners = [];
  return {
    event(fn) {
      listeners.push(fn);
      return { dispose() { const i = listeners.indexOf(fn); if (i !== -1) listeners.splice(i, 1); } };
    },
    fire(...args) { for (const fn of listeners.slice()) fn(...args); },
    get listenerCount() { return listeners.length; }
  };
}

class Position {
  constructor(line, character) { this.line = line; this.character = character; }
}

class Range {
  constructor(a, b, c, d) {
    if (a && typeof a === 'object') {
      this.start = new Position(a.line, a.character);
      this.end = new Position(b.line, b.character);
    } else {
      this.start = new Position(a, b);
      this.end = new Position(c, d);
    }
  }
}

// VS Code CompletionItemKind values (0-based; names match LSP's 1-based enum).
const CompletionItemKind = Object.freeze({
  Text: 0, Method: 1, Function: 2, Constructor: 3, Field: 4, Variable: 5, Class: 6,
  Interface: 7, Module: 8, Property: 9, Unit: 10, Value: 11, Enum: 12, Keyword: 13,
  Snippet: 14, Color: 15, File: 16, Reference: 17, Folder: 18, EnumMember: 19,
  Constant: 20, Struct: 21, Event: 22, Operator: 23, TypeParameter: 24
});

// VS Code SymbolKind values (0-based).
const SymbolKind = Object.freeze({
  File: 0, Module: 1, Namespace: 2, Package: 3, Class: 4, Method: 5, Property: 6,
  Field: 7, Constructor: 8, Enum: 9, Interface: 10, Function: 11, Variable: 12,
  Constant: 13, String: 14, Number: 15, Boolean: 16, Array: 17, Object: 18, Key: 19,
  Null: 20, EnumMember: 21, Struct: 22, Event: 23, Operator: 24, TypeParameter: 25
});

const DiagnosticSeverity = Object.freeze({ Error: 0, Warning: 1, Information: 2, Hint: 3 });
const FoldingRangeKind = Object.freeze({ Comment: 1, Imports: 2 });
const StatusBarAlignment = Object.freeze({ Left: 1, Right: 2 });

class CompletionItem {
  constructor(label, kind) {
    this.label = label;
    this.kind = kind;
    this.detail = undefined;
    this.documentation = undefined;
    this.insertText = undefined;
    this.sortText = undefined;
    this.filterText = undefined;
    this.range = undefined;
    this.textEdit = undefined;
    this.command = undefined;
  }
}

class SnippetString { constructor(value) { this.value = value; } }
class MarkdownString { constructor(value) { this.value = value; this.isTrusted = undefined; } }
class Hover { constructor(contents, range) { this.contents = contents; this.range = range; } }
class Location { constructor(uri, range) { this.uri = uri; this.range = range; } }
class DocumentSymbol {
  constructor(name, detail, kind, range, selectionRange) {
    this.name = name; this.detail = detail; this.kind = kind;
    this.range = range; this.selectionRange = selectionRange; this.children = [];
    this.tags = undefined;
  }
}
// VS Code's FoldingRange exposes numeric `start`/`end` (not startLine/endLine).
class FoldingRange {
  constructor(start, end, kind) {
    if (typeof start === 'number') { this.start = start; this.end = end; }
    else { this.start = start; this.end = end; }
    this.kind = kind;
  }
}
class Diagnostic {
  constructor(range, message, severity) {
    this.range = range; this.message = message; this.severity = severity;
    this.source = undefined; this.code = undefined; this.tags = undefined; this.relatedInformation = undefined;
  }
}
class TextEdit {
  constructor(range, newText) { this.range = range; this.newText = newText; }
  static replace(range, newText) { return new TextEdit(range, newText); }
}

function parseUri(raw) {
  const s = String(raw);
  const m = /^([A-Za-z][A-Za-z0-9+.-]*):(.*)$/.exec(s);
  const scheme = m ? m[1] : '';
  const rest = m ? m[2] : s;
  let fsPath = '';
  if (scheme === 'file') {
    try { fsPath = url.fileURLToPath(s); } catch (_) { fsPath = decodeURIComponent(rest.replace(/^\/+/, '')); }
  }
  const uri = {
    scheme,
    path: rest,
    fsPath,
    raw: s,
    toString() { return s; },
    with() { return uri; }
  };
  return uri;
}

function fileUri(fsPath) {
  return parseUri(url.pathToFileURL(path.resolve(fsPath)).href);
}

class MockDocument {
  constructor(options) {
    const o = options || {};
    this.uri = o.uri || fileUri(o.fsPath || path.join(process.cwd(), 'untitled.jde'));
    this.languageId = o.languageId || 'jadeer';
    this.version = typeof o.version === 'number' ? o.version : 1;
    this._text = typeof o.text === 'string' ? o.text : '';
    this.isDirty = !!o.isDirty;
  }

  get fileName() { return this.uri.fsPath || this.uri.path; }
  getText() { return this._text; }

  setText(text, version) {
    this._text = text;
    if (typeof version === 'number') this.version = version;
    this.isDirty = true;
  }

  _lines() {
    const starts = [0];
    for (let i = 0; i < this._text.length; i++) if (this._text.charCodeAt(i) === 10) starts.push(i + 1);
    return starts;
  }

  offsetAt(position) {
    const starts = this._lines();
    const line = Math.max(0, Math.min(starts.length - 1, position.line));
    const lineEnd = line + 1 < starts.length ? starts[line + 1] - 1 : this._text.length;
    const ch = Math.max(0, Math.min(position.character, lineEnd - starts[line]));
    return starts[line] + ch;
  }

  positionAt(offset) {
    const starts = this._lines();
    let o = Math.max(0, Math.min(this._text.length, offset));
    let line = 0;
    for (let i = 0; i < starts.length; i++) if (starts[i] <= o) line = i;
    const lineEnd = line + 1 < starts.length ? starts[line + 1] - 1 : this._text.length;
    return new Position(line, Math.min(o - starts[line], lineEnd - starts[line]));
  }
}

const DEFAULT_TOOLKIT = {
  cliPath: 'jadeer', enableDiagnostics: true, debounceMs: 300, checkTimeoutMs: 10000,
  enableFormatting: true, maxAnalysisChars: 400000
};
const DEFAULT_LSP = {
  enabled: true, nodePath: '', serverPath: '', enableDiagnostics: true,
  diagnosticDebounceMs: 300, checkTimeoutMs: 10000, maxDocumentChars: 400000
};

function createMockVscode(options) {
  const o = options || {};
  const toolkit = Object.assign({}, DEFAULT_TOOLKIT, o.toolkit || {});
  const lsp = Object.assign({}, DEFAULT_LSP, o.lsp || {});
  const config = { toolkit, lsp };

  const outputChannels = [];
  const statusBarItems = [];
  const collections = [];
  const registeredCommands = new Map();
  const providers = {
    completion: [], hover: [], definition: [], documentSymbol: [], foldingRange: [],
    documentFormatting: [], documentRangeFormatting: []
  };
  const infoMessages = [];
  const errorMessages = [];
  const warnings = [];
  let activeTextEditor = null;

  const events = {
    open: makeEvent(), change: makeEvent(), save: makeEvent(), close: makeEvent(),
    configuration: makeEvent(), activeEditor: makeEvent()
  };

  const workspace = {
    textDocuments: [],
    workspaceFolders: o.workspaceFolders === undefined ? null : o.workspaceFolders,
    getConfiguration(section) {
      return {
        get(key, fallback) {
          if (section === 'jadeer.toolkit') return Object.prototype.hasOwnProperty.call(toolkit, key) ? toolkit[key] : fallback;
          if (section === 'jadeer.lsp') return Object.prototype.hasOwnProperty.call(lsp, key) ? lsp[key] : fallback;
          return fallback;
        },
        update() { return Promise.resolve(); }
      };
    },
    onDidOpenTextDocument: events.open.event,
    onDidChangeTextDocument: events.change.event,
    onDidSaveTextDocument: events.save.event,
    onDidCloseTextDocument: events.close.event,
    onDidChangeConfiguration: events.configuration.event
  };

  const windowObject = {
    get activeTextEditor() { return activeTextEditor; },
    onDidChangeActiveTextEditor: events.activeEditor.event,
    createStatusBarItem(alignment, priority) {
      const item = {
        alignment, priority, text: '', tooltip: '', command: undefined, visible: false, disposed: false,
        show() { this.visible = true; }, hide() { this.visible = false; },
        dispose() { this.disposed = true; }
      };
      statusBarItems.push(item);
      return item;
    },
    createOutputChannel(name) {
      const channel = {
        name, lines: [], disposed: false, shown: false,
        appendLine(line) { this.lines.push(String(line)); },
        append(text) { this.lines.push(String(text)); },
        show() { this.shown = true; },
        clear() { this.lines.length = 0; },
        dispose() { this.disposed = true; }
      };
      outputChannels.push(channel);
      return channel;
    },
    showInformationMessage(message) { infoMessages.push(String(message)); return Promise.resolve(undefined); },
    showErrorMessage(message) { errorMessages.push(String(message)); return Promise.resolve(undefined); },
    showWarningMessage(message) { warnings.push(String(message)); return Promise.resolve(undefined); }
  };

  function addProvider(kind) {
    return function register(selector, provider, ...rest) {
      const entry = { selector, provider, rest };
      providers[kind].push(entry);
      return {
        dispose() {
          const i = providers[kind].indexOf(entry);
          if (i !== -1) providers[kind].splice(i, 1);
        }
      };
    };
  }

  const languages = {
    registerCompletionItemProvider: addProvider('completion'),
    registerHoverProvider: addProvider('hover'),
    registerDefinitionProvider: addProvider('definition'),
    registerDocumentSymbolProvider: addProvider('documentSymbol'),
    registerFoldingRangeProvider: addProvider('foldingRange'),
    registerDocumentFormattingEditProvider: addProvider('documentFormatting'),
    registerDocumentRangeFormattingEditProvider: addProvider('documentRangeFormatting'),
    createDiagnosticCollection(name) {
      const map = new Map();
      const history = [];
      const collection = {
        name, map, history, disposed: false,
        set(uri, diagnostics) {
          const key = typeof uri === 'string' ? uri : uri.toString();
          map.set(key, Array.isArray(diagnostics) ? diagnostics.slice() : diagnostics);
          history.push({ op: 'set', key, count: Array.isArray(diagnostics) ? diagnostics.length : -1 });
        },
        delete(uri) {
          const key = typeof uri === 'string' ? uri : uri.toString();
          map.delete(key);
          history.push({ op: 'delete', key });
        },
        clear() { map.clear(); history.push({ op: 'clear' }); },
        get(uri) { return map.get(typeof uri === 'string' ? uri : uri.toString()); },
        has(uri) { return map.has(typeof uri === 'string' ? uri : uri.toString()); },
        forEach(cb) { for (const [k, v] of map) cb(v, k); },
        dispose() { this.disposed = true; this.map.clear(); }
      };
      collections.push(collection);
      return collection;
    }
  };

  const commands = {
    registerCommand(name, handler) {
      registeredCommands.set(name, handler);
      return { dispose() { if (registeredCommands.get(name) === handler) registeredCommands.delete(name); } };
    },
    async executeCommand(name, ...args) {
      const fn = registeredCommands.get(name);
      if (typeof fn !== 'function') throw new Error('command not found: ' + name);
      return fn(...args);
    }
  };

  const vscode = {
    Position, Range, CompletionItemKind, SymbolKind, DiagnosticSeverity, FoldingRangeKind, StatusBarAlignment,
    CompletionItem, SnippetString, MarkdownString, Hover, Location, DocumentSymbol, FoldingRange, Diagnostic, TextEdit,
    Uri: { parse: parseUri, file: fileUri },
    workspace, window: windowObject, languages, commands,
    __mock: {
      config, events, outputChannels, statusBarItems, collections, registeredCommands, providers,
      infoMessages, errorMessages, warnings,
      get activeTextEditor() { return activeTextEditor; },
      setActiveEditor(editor) { activeTextEditor = editor; events.activeEditor.fire(editor); },
      createDocument(opts) { return new MockDocument(opts); },
      addDocument(doc) { if (!workspace.textDocuments.includes(doc)) workspace.textDocuments.push(doc); return doc; },
      openDocument(opts) {
        const doc = opts instanceof MockDocument ? opts : new MockDocument(opts);
        if (!workspace.textDocuments.includes(doc)) workspace.textDocuments.push(doc);
        events.open.fire(doc);
        return doc;
      },
      changeDocument(doc, newText, newVersion) {
        doc.setText(newText, newVersion);
        events.change.fire({ document: doc, contentChanges: [{ text: newText }] });
      },
      saveDocument(doc) {
        doc.isDirty = false;
        events.save.fire(doc);
      },
      closeDocument(doc) {
        const i = workspace.textDocuments.indexOf(doc);
        if (i !== -1) workspace.textDocuments.splice(i, 1);
        events.close.fire(doc);
      },
      fireConfigurationChange(affected) {
        events.configuration.fire({ affectsConfiguration: (section) => !affected || section.indexOf(affected) === 0 });
      },
      fireActiveEditor(editor) {
        activeTextEditor = editor;
        events.activeEditor.fire(editor);
      },
      invokeProvider(kind, ...args) {
        const list = providers[kind];
        if (!list || list.length === 0) throw new Error('no provider registered for ' + kind);
        const p = list[0].provider;
        switch (kind) {
          case 'completion': return p.provideCompletionItems(...args);
          case 'hover': return p.provideHover(...args);
          case 'definition': return p.provideDefinition(...args);
          case 'documentSymbol': return p.provideDocumentSymbols(...args);
          case 'foldingRange': return p.provideFoldingRanges(args[0], args[1] || {}, args[2]);
          case 'documentFormatting': return p.provideDocumentFormattingEdits(...args);
          case 'documentRangeFormatting': return p.provideDocumentRangeFormattingEdits(...args);
          default: throw new Error('unknown provider kind ' + kind);
        }
      }
    }
  };
  return vscode;
}

module.exports = {
  createMockVscode, MockDocument, parseUri, fileUri, Position, Range,
  CompletionItemKind, SymbolKind, DiagnosticSeverity, FoldingRangeKind, StatusBarAlignment,
  DEFAULT_TOOLKIT, DEFAULT_LSP
};
