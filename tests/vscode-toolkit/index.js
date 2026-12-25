'use strict';

// Some Node versions treat `node --test <directory>/` as "run this directory
// as a test file" rather than searching it. This tiny entry makes the
// documented acceptance command (`node --test tests/vscode-toolkit/`) work on
// those versions too: it delegates to run.js which runs every *.test.js here
// through Node's built-in test runner.
require('./run.js');
