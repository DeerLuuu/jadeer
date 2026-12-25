'use strict';

// Controllable fake of the extension's LSP client contract (start/request/
// notify/stop/kill/onDiagnostics/onExit) used to drive extension.js state
// machine tests (B/R/E groups). The real client is exercised separately with
// the real lsp/server.js.

function createFakeClientFactory(behavior) {
  const b = behavior || {};
  const created = [];
  let active = 0;
  let maxActive = 0;

  function factory(opts) {
    const client = {
      opts,
      index: created.length,
      state: 'idle',
      records: { startCalls: 0, requests: [], notifications: [], stops: 0, kills: 0 },
      pending: [],
      activeCounted: false,
      start() {
        this.records.startCalls += 1;
        this.state = 'starting';
        active += 1;
        this.activeCounted = true;
        if (active > maxActive) maxActive = active;
        let result;
        try {
          result = typeof b.start === 'function' ? b.start(this) : Promise.resolve({ capabilities: {}, serverInfo: { name: 'jadeer-lsp', version: '1.0.0' } });
        } catch (err) {
          result = Promise.reject(err);
        }
        return Promise.resolve(result).then((r) => {
          if (this.state === 'starting' || this.state === 'idle') this.state = 'ready';
          return r;
        });
      },
      request(method, params, o) {
        this.records.requests.push({ method, params });
        if (typeof b.request === 'function') return b.request(this, method, params, o);
        return Promise.resolve(null);
      },
      notify(method, params) {
        this.records.notifications.push({ method, params });
        if (typeof b.notify === 'function') return b.notify(this, method, params);
        return this.state === 'ready' || this.records.startCalls > 0;
      },
      stop() {
        this.records.stops += 1;
        return this._finishStop();
      },
      _finishStop() {
        if (this.activeCounted) {
          this.activeCounted = false;
          active -= 1;
        }
        this.state = 'stopped';
        for (const p of this.pending.splice(0)) p.reject(new Error('LSP client stopped'));
        if (typeof b.stop === 'function') {
          try { return Promise.resolve(b.stop(this)); } catch (err) { return Promise.reject(err); }
        }
        return Promise.resolve();
      },
      kill() { this.records.kills += 1; this._finishStop(); },
      getState() { return this.state; },
      isReady() { return this.state === 'ready'; },
      getPid() { return null; },
      // test-side controls
      emitDiagnostics(params) {
        if (typeof this.opts.onDiagnostics === 'function') this.opts.onDiagnostics(params);
      },
      emitExit(info) {
        this.state = 'exited';
        if (this.activeCounted) {
          this.activeCounted = false;
          active -= 1;
        }
        for (const pen of this.pending.splice(0)) pen.reject(new Error('LSP server exited unexpectedly'));
        if (typeof this.opts.onExit === 'function') this.opts.onExit(info || { code: 1, signal: null });
      },
      emitStartResolved(result) { /* only meaningful with a deferred start */ }
    };
    created.push(client);
    if (typeof b.onCreate === 'function') b.onCreate(client);
    return client;
  }

  return {
    factory,
    created,
    get active() { return active; },
    get maxActive() { return maxActive; }
  };
}

module.exports = { createFakeClientFactory };
