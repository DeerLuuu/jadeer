# t12 — repair-round-3 报告（t11 R-F1b：Windows 目录身份解析推迟到下降时）

> 任务：t12「repair-round-3」——t11（review-round-2）唯一阻塞 finding **R-F1b** 的修复
> 执行：util-dev（attempt 1）
> 来源：`tests/runtime_foundations/t11/REVIEW_REPORT.md` §3 / §6
> 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` §5.9（walk 深度与循环防护）
> 日期：2026-12-26

## 1. 根因与结论

- **R-F1b（BLOCKER）**：`fs_list_dir_entries` 的 Windows 分支在**列举**父目录时，对每个真实
  目录条目都立即 `fs_open_path(child, 0)`（`CreateFileW(FILE_READ_ATTRIBUTES |
  FILE_BACKUP_SEMANTICS | FILE_OPEN_REPARSE_POINT)`）+ `fs_win_ident` 取文件身份。该打开与
  条目是否会被下降无关：`C:\System Volume Information` 的 DACL 仅 SYSTEM，普通用户（含
  管理员）即使能通过父目录枚举看到它，也打不开；于是 `walk("C:\\", 1)`（乃至 `walk("C:\\", 0)`）
  整调用 `HostIO`。t10 只验证了「ACL 拒绝 ListDirectory、允许 READ_ATTRIBUTES」的合成树。
- **修复**：把真实目录的**身份解析从 `fs_list_dir_entries` 推迟到 `walk_collect` 已决定
  要下降（`may_descend`）之后；`rtf_fs_copy_tree` 在 `identset_contains` 前用它自己已取到的
  `lstat` 身份（真实目录一律下降）。边界深度的目录只被输出，不再被打开。
- 结论：`tests/runtime_foundations/t11/repro_walk_identity_probe.ps1` 由 FAIL 转 **PASS**
  （`walk("C:\\",1)` 返回与 `list_dir("C:\\")` 相同的 29 个顶层条目，含
  `System Volume Information`）；`walk("C:\\",0)` → `[]` exit 0；全部 fresh 门禁通过。

## 2. 代码改动（`runtime-native/src/rtf_fs_ext.c`）

1. **`DirEntry` 增 `ident_ok`**：
   ```c
   typedef struct DirEntry {
       char* name;
       size_t len;
       int is_real_dir;
       int ident_ok;      /* ident holds a resolved directory identity */
       FsIdent ident;     /* valid when is_real_dir && ident_ok */
   } DirEntry;
   ```
2. **Windows `fs_list_dir_entries` 不再打开子目录**：只按 `fd.dwFileAttributes` 分类——
   `FILE_ATTRIBUTE_REPARSE_POINT` → `is_real_dir=0`（链接/junction 输出不下降）；否则
   `FILE_ATTRIBUTE_DIRECTORY` → `is_real_dir=1, ident_ok=0`。不再 `fs_join_child` +
   `fs_win_utf8_to_wide` + `fs_open_path` + `fs_win_ident` 身份探测（整段删除）。
   POSIX 列举仍用 `lstat` 来区分真实目录（分类所需），但不再把 `ci.ident` 记入
   `DirEntry`（`ident_ok=0`）——身份同样延迟解析（与 Windows 对称）。
3. **新增 `fs_dir_identity(path, path_len, FsIdent* out)`**（在 `fs_stat_follow` 之后）：
   - Windows：`fs_win_utf8_to_wide` → `fs_open_path(wp, 0)` → `fs_win_ident` → `CloseHandle`；
     任何一步失败返回 `JR_ERR_IO`。
   - POSIX：`fs_lstat(path, len, &info)`；失败返回 `JR_ERR_IO`，成功 `*out = info.ident`。
   注释记录：只在决定下降后调用；边界深度目录永不打开（DACL 拒绝 `FILE_READ_ATTRIBUTES`
   也不影响列举）；失败是“要列目录/要下降”的失败 → `HostIO`。
4. **`walk_collect`**：对每个 `e->is_real_dir` 条目
   - 先算 `may_descend = max_depth < 0 ? 1 : child_depth < (int)max_depth`（不变）；
   - `may_descend` 为假 → 只已输出该条目，**不 join child、不取身份、不列目录**；
   - `may_descend` 为真 → join child → 若 `e->ident_ok` 已有身份则复用，否则
     `fs_dir_identity(child, …, &cid)`；失败 → `free(child); free(rel); rc = JR_ERR_IO; break;`
     → 成功则回填 `e->ident = cid; e->ident_ok = 1`；
   - 然后才 `identset_contains(&visited, cid)`（已访问 → 输出该条目但不下降：
     `free(child); free(rel); continue;`）→ `fs_list_dir_entries(child)` →
     `identset_add(&visited, cid)` → 压栈下降。
   - 既有的 `RANGE`、`walk_push_string`、`children/realloc` 失败路径与 `free(rel)` 清理保持不变
     （t10 R-F5）。
5. **`rtf_fs_copy_tree`**：`fs_lstat(src_child, …, &si)` 已在本轮开头对每个条目调用（真实目录
   判定 `si.is_dir`）；`identset_contains(&visited, e->ident)` / `identset_add(&visited,
   e->ident)` 改用 `si.ident`（`si` 的 `lstat` 先于两次调用；Windows 该 lstat 的
   `fs_open_path` 打开失败 → `skk != FS_STAT_OK` → `rc = JR_ERR_IO`；copy_tree 对真实目录
   一律尝试下降，故这里打开失败是合法的 `HostIO`）。`DirEntry.ident` 不再被 copy_tree 使用。
   （`e` 在 copy_tree 仍是 `const DirEntry*`，无需回填。)

未改：`fs_dir_identity` 之外的 walk/copy 语义、`J_FS_WALK_MAX_DEPTH/ENTRIES`、ABI、host 表、
`compiler/src`、`rtf_process.c`、`host_builtins.c`（t10 的 R-F2..R-F6 修复保持原样）。

## 3. 测试与夹具改动

### 3.1 `runtime-native/tests/test_rtf_fs_ext.c`

- ACL helper 泛化为 `win_deny_access(dir, access)`：支持为多个目录保存/恢复 DACL
  （`WIN_ACL_MAX_SAVED=4` 的 saved 数组），仍用 Everyone 的 `DENY_ACCESS`。
- `test_walk_maxdepth_boundary`（t7 R-F1 的树）**增加目录 `c`**：
  - `root/walk_bound/c/inner.txt`（先创建、写文件）；
  - Windows：`win_deny_access(c, FILE_READ_ATTRIBUTES)` —— **可枚举（父目录列表包含 c）但
    不可打开**（`CreateFileW(FILE_READ_ATTRIBUTES…)` 被拒，等价
    `C:\System Volume Information` 形态）；`b` 仍为 deny `FILE_LIST_DIRECTORY`（“可打开但
    不可列目录”形态）；
  - POSIX：保持 `chmod(b, 0000)`（“不可列”已覆盖；lstat 对 chmod 000 不受影响）；
  - 断言：`walk(root, 0) == []`；`walk(root, 1) == ["a","b","c","f.txt"]`
    （含 `b`、`c` 两个边界条目，成功，无需打开 c/列 b）；`walk(root, 2)` 与
    `walk(root, -1)` → `HostIO: fs.walk: io`。
  - 测试结束 `win_acl_restore()` 恢复 b、c 的原 DACL，再 `rm_rf`。
  - 该用例在修复前会因 `c` 的 READ_ATTRIBUTES 身份探测失败而 `walk(root,1)`/`walk(root,0)`
    → HostIO；修复后通过（C 测试 Win checks 803,570 → **803,583**，Linux 非 root
    201,687 → **201,691**）。
- 备注：`test_walk_maxdepth_boundary` 的 c 用例依赖 Windows ACL API；
  `runtime-native/CMakeLists.txt` 已（t10）为 `test_rtf_fs_ext` 在 WIN32 链接 `advapi32`。

### 3.2 `compiler/fixtures/runtime_foundations/check_path_fs.ps1`

- walk-boundary ACL 段同步加目录 `c`：`New-Item …\c`、写 `c\y`，对 c 加当前用户的
  `FileSystemRights.ReadAttributes` Deny ACE（`ContainerInherit|ObjectInherit`）；
  depth 1 期望改为 `["a","b","c","f.txt"]`；depth 0/2/-1 不变；结束同样删除 c 的 Deny 规则。
- 运行结果：**`rtf_path_fs: PASS (24 checks)`**（4 项 walk-boundary 全 PASS，depth 1 含 c）。

### 3.3 `T10_REPAIR_ROUND2_REPORT.md` 更正

按 t11 §6.2，在 §2 R-F1 段加「t11 更正（R-F1b）」注记：t10 对 `walk("C:\\",1)` 已修复的
表述未经实机验证，实际仍有 R-F1b；已由 t12 修复（见本报告）。

## 4. 验证证据（Windows x64 + WSL gcc 15.2）

| 门禁 | 结果 |
|---|---|
| `runtime-native/out/build/x64-Release` 全量 build | exit 0（rtf_fs_ext.c / test_rtf_fs_ext.c 重建无警告） |
| `test_rtf_fs_ext`（x64-Release，直接跑） | **803,583 checks passed**，exit 0（含新 c 用例） |
| fresh Release：`build/t6-runtime-foundations/release/Release/test_rtf_fs_ext.exe` | **803,583 checks passed**，exit **0**；0 FAIL 行 |
| fresh Debug：`build/t6-runtime-foundations/debug/Debug/test_rtf_fs_ext.exe` | **803,583 checks passed**，exit **0**；0 FAIL 行 |
| fresh ASan：`build/t6-runtime-foundations/asan/test_rtf_fs_ext.exe`（vcvars PATH） | **803,583 checks passed**，exit **0**；`AddressSanitizer`/`runtime error` 命中 0，0 FAIL 行 |
| `check_path_fs.ps1`（fresh release jadeer + `bootstrap/stage1.jbc`） | **PASS 24 checks**（含 walk-boundary depth 0/1/2/-1；depth 1 期望含 c） |
| `check_path_fs_posix.sh`（WSL 自动 `setpriv` uid 65534） | **PASS 4 checks** |
| WSL 非 root `test_rtf_fs_ext`（`setpriv --reuid=65534`，TMPDIR=/tmp） | **201,691 checks passed**，exit 0，0 FAIL |
| WSL root ctest 子集（fs_ext/process/json/log/random/host_builtins/collection_methods/signal） | **8/8 passed** |
| t6 独立语言 harness：`tests/runtime_foundations/t6/run_independent.ps1 -Jadeer build/t6-runtime-foundations/release/Release/jadeer.exe -Stage1 build/t6-runtime-foundations/bootstrap/stage1.jbc` | **TOTAL 183 PASS 183 FAIL 0**，exit 0 |
| **t11 repro** `tests/runtime_foundations/t11/repro_walk_identity_probe.ps1` | **`WALK_IDENTITY_PROBE: PASS`**，exit 0：`CreateFileW(FILE_READ_ATTRIBUTES…)` on `C:\System Volume Information` 仍 FAIL err=5（探测证明该目录不可打开），而 `walk("C:\\",1)` exit 0 输出 29 项（与 `list_dir("C:\\")` 的 29 项一致，含 `System Volume Information`）——修复前 FAIL；t11 `t11_walk_cdrive0.jde`（`walk("C:\\",0)`）→ **EXIT 0，`[]`** |
| t7 repro A（Windows ACL ListDirectory 树） | `WALK_BOUNDARY: PASS`（depth 0/1 成功，原期望不变） |
| t7 repro C（WSL 非 root chmod 000 树） | depth 0 `[]` exit 0；depth 1 `["a","b","f.txt"]` exit 0；depth 2/-1 exit 1；`walk("/",1)` exit 0 22 项 |
| `runtime-native/out/build/x64-Release` 全量 ctest | **44/44 passed**（见 §6；test_rtf_fs_ext 803,583） |
| 契约 Verify 1：`cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | exit 0 |
| 契约 Verify 2：`runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | `jadeer: check ok: compiler\src\main.jde`，exit 0 |
| 固定点 / 范围 | `build/selfhost/stage1.jbc` 仍 `225E…c215e301`（1,378,183 B）；`compiler/src/**` 未改 → candidate 仍 `513A739D…FA57479`；`docs/`、`runtime/crates/`、`build/selfhost/`、`benchmark/` 未改 |

> ASan 运行证据：`t12_fs_ext_asan.err` 中 `AddressSanitizer|runtime error` 命中数 0；
> 末行 `test_rtf_fs_ext: 803583 checks passed`（仅 `g_fail == 0` 时打印）。

## 5. 变更文件（本次 t12）

| 文件 | 改动 |
|---|---|
| `runtime-native/src/rtf_fs_ext.c` | `DirEntry.ident_ok`；Windows 列举不再打开目录、POSIX 列举不再记录身份；新增 `fs_dir_identity`；`walk_collect` 先 `may_descend` 后取身份/contains/add；`rtf_fs_copy_tree` 用 `si.ident`。 |
| `runtime-native/tests/test_rtf_fs_ext.c` | ACL helper 泛化（多目录 saved DACL）；`test_walk_maxdepth_boundary` 增 c（deny `FILE_READ_ATTRIBUTES`）用例，期望列表更新。 |
| `compiler/fixtures/runtime_foundations/check_path_fs.ps1` | walk-boundary 树加 c + `ReadAttributes` Deny；depth 1 期望 `["a","b","c","f.txt"]`；清理 c 规则。 |
| `runtime-native/tests/T10_REPAIR_ROUND2_REPORT.md` | 更正 t10 关于 `walk("C:\\",1)` 的表述（t11 R-F1b 注记）。 |
| `runtime-native/tests/T12_REPAIR_ROUND3_REPORT.md`（**新增**） | 本报告。 |

未改：`compiler/fixtures/runtime_foundations/path_fs/fs_walk_boundary.jde`（同一夹具、depth 由
harness 的环境变量决定）、`check_path_fs_posix.sh`（depth 1 期望仍 `["a","b","f.txt"]`——POSIX
树不含 c）、`compiler/src/**`、`rtf_process.c`、`host_builtins.c`、host 表/计数（148/9/157）。
`build/t6-runtime-foundations/**` 与 `runtime-native/out/build/**` 为构建产物（已用新源码重建）。

## 6. 残余 / 交接

- 身份解析现在只发生在：walk 中 `may_descend` 为真的真实目录（`fs_dir_identity`）；
  copy_tree 对每个条目的 `fs_lstat`（真实目录必下降）。边界深度目录/不可下降目录不再触发
  Windows 属性打开。symlink/junction（reparse point）从不取身份、不下降（不变）。
- `walk` 的循环防护语义不变：对会下降的目录，身份若已在 visited → 输出条目但不下降；
  首次下降才 `identset_add`；根目录身份在开始时加入（`fs_stat_follow`，follow 根规则不变）。
- `fs_dir_identity` 在 Windows 打开失败（如 `C:\System Volume Information` 在
  `max_depth >= 2` 时需下降）→ `JR_ERR_IO`（`Uncaught HostIO: fs.walk: io`）：契约
  “更深的不访问、不报错”只适用于超出 `max_depth` 的条目；要下降的不可打开目录属列目录/下降
  失败。
- 请 t11/t6 以 `tests/runtime_foundations/t11/repro_walk_identity_probe.ps1` 实机复核
  `WALK_IDENTITY_PROBE: PASS` 与 `t11_walk_cdrive0.jde` 的 `[]`；其余门禁见 §4。

---

*本报告由 t12 attempt 1（util-dev）生成。*
