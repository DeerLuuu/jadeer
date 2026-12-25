# t7 `%TEMP%` cleanup record (R6-5)

Date: 2026-12-25 (Asia/Shanghai), during t7. Scope: `%TEMP%` only; no repository
or user-project file was touched.

Before the CLI-suite rerun, the following stale test temp directories left by
earlier harness teardowns (SIGKILL after publish) were listed and removed:

- `jadeer-<pid>-<counter>` directories: **93**
- `jadeer-lsp-??????` shadow directories: **12**
- total removed: **105**

Only names matching those two exact patterns were candidates; every removal
was verified to be under `$env:TEMP`. Kept untouched: `jadeer-t6-review-*`,
`jadeer-lsp-audit-*` (t1 probe scripts), `jadeer-t5-*`/`jadeer-t7-*` scratch,
and any non-matching directory. After cleanup the CLI suite (`cli-suite.log`)
and the independent suite reported no new residue from the rerun.

Note: `jadeer-34768-1` observed during the first CLI-suite attempt was a
transient workspace from a concurrently running
`jadeer check compiler/src/main.jde --sema-root compiler/src --json`, not a
leak of the implementation under test. The first-attempt log is kept as
`cli-suite-attempt1-repo-workroot.log`.

Follow-up (not done here, non-blocking R6-5): make the t5 harness teardown
graceful (shutdown → exit) instead of SIGKILL.
