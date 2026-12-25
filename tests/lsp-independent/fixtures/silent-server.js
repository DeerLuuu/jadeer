'use strict';

// t5 fixture: an LSP "server" that reads stdin forever and never answers.
// Used to exercise the client's initialize timeout, stop-during-initialize
// and pending-request rejection paths. It never writes to stdout.
process.stdin.resume();
process.stdin.on('data', () => { /* swallow, never reply */ });
setInterval(() => {}, 1000);
