# Runtime Foundations t13 — review-round-3（GLM 5.4）审核报告

- 任务：t13 review-round-3——复审 t12（repair-round-3）对 t11 唯一阻塞 finding R-F1b 的修复，确认最新实现是否满足目标（对照 `docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md`）
- 审核员：reviewer（attempt 1）；日期：2026-12-26（Asia/Shanghai）
- 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` SHA-256 `708aa77d1c25f1d3f0f8940a2687753a3e53c02b6dd730f570c5d2745f7fc402`（未变）
- 审核员未改任何生产源码；本次只新增 `tests/runtime_foundations/t13/**`

## 0. 结论（verdict）

**verdict = pass**（无阻塞 finding；1 项 low 记录项 R-F1c 关于新测试的有效性，不阻塞 t8）。

- **R-F1b 已关闭**：`rtf_fs_ext.c` 把真实目录的身份解析从 Windows 列举阶段推迟到 `walk_collect` 已决定下降之后（新增 `fs_dir_identity`；Windows 列举只用 `dwFileAttributes` 分类、不再打开子目录；`copy_tree` 用自身 `lstat` 的 `si.ident`）。t11 复现 `walk("C:\\", 1)` 在两套重建后的 Release 工具上均 exit 0，返回与 `list_dir("C:\\")` 相同的 29 个顶层条目（含 `System Volume Information`）；`walk("C:\\", 0)` → `[]`。POSIX 非 root：`walk("/", 1)` 22 项、`walk("/", 0)` `[]`；t7 复现 A/C 与 t11 复现 B 全部 PASS。
- 全部门禁在 t12 重建产物上独立重跑通过：Release C 测试 8 个全过（fs_ext 803,583）、ASan 6 个 0 报告、fixture 20/19/24/22/15、POSIX 门禁 4/4、POSIX C 测试（root 与非 root 201,691）、t7 全部 fs 探针与 31 条错误通道用例、t6 独立 harness 183/183、ABI 五指纹相等、固定点 225e…/候选 513a… 未变。
- Low：`test_walk_maxdepth_boundary` 新增的目录 `c`（Everyone deny `FILE_READ_ATTRIBUTES`）与 `check_path_fs.ps1` 的 `c`（当前用户 deny `ReadAttributes`）在本机（目录所有者 = 提权管理员）**并不使** `CreateFileW(FILE_READ_ATTRIBUTES)` 失败（所有者隐式可读属性；t13 用同参数直接探测 `open=ok`），因此该用例在所有者上下文中对 R-F1b 回归**没有判别力**（修复前后都通过），t12 报告"修复前会因 c 失败"在本机不可复现。真正有效的回归防护是实机复现 `tests/runtime_foundations/t11/repro_walk_identity_probe.ps1`。建议（不阻塞）让该测试自校验：先断言对 `c` 的属性打开确实失败，否则显式 skip 或把 `c` 的所有者改为其他主体。

## 1. 审核对象与稳定树状态

| 项 | 值 |
|---|---|
| `git HEAD` | `33b8407cd8119f9cce1d5ff0751bb7775c653396` |
| t12 实际改动（mtime 06:48–07:05） | `runtime-native/src/rtf_fs_ext.c`（71 KB，2134 行）、`runtime-native/tests/test_rtf_fs_ext.c`、`compiler/fixtures/runtime_foundations/check_path_fs.ps1`、`runtime-native/tests/T10_REPAIR_ROUND2_REPORT.md`（t11 更正注记）、新增 `runtime-native/tests/T12_REPAIR_ROUND3_REPORT.md`——与 t12 报告 §5 一致；`compiler/src/**`（02:38）、`rtf_process.c`、`host_builtins.c`、host 表、`docs/`、`runtime/crates`、`benchmark/`、`build/selfhost/` 未改 |
| 跟踪固定点 `build/selfhost/stage{1,2,3}.jbc` | 1,378,183 B / `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`（未变；`git diff build/selfhost` 空） |
| 候选镜像（compiler/src 未改 → 同 t6） | `attempt2/bootstrap/stage1.jbc` 1,399,284 B / `513a739da9e6dc3c861e75cd10d3f0f44004f07d1932f3f00cd24cf66fa57479`，`jadeer-jbc validate` exit 0；POSIX 候选同 SHA |
| 审核所用二进制（均在 06:48:09 源码改动之后重建） | Windows：`build/t6-runtime-foundations/release/Release`（jadeer-vm 06:51:04，fs_ext 06:50:57）、`asan`（06:52）、`attempt2/release/Release`（06:49）；`runtime-native/out/build/x64-Release`（06:48:53）；POSIX：`build/t6-runtime-foundations/posix`（jadeer-vm 06:53:01，libjadeer_rt.a 06:52:59，fs_ext 06:53:04） |
| ABI | 从当前 `host_builtins.c` 独立复算：`1..100 d40bc08d…9992ed`、`1..148 9665cfed…751bf9`（与契约 D.2 逐字相等）；`host_builtins.c` 删除行仍为 5（原 4 + strtod 替换）；`jadeer_rt.h` 0 删除；148/9/157 |

## 2. R-F1b 修复审查（源码）

1. `DirEntry` 增 `ident_ok`（`rtf_fs_ext.c:443-449`）。
2. Windows `fs_list_dir_entries`（491-569）：仅按 `fd.dwFileAttributes` 分类——`REPARSE_POINT` → `is_real_dir=0`；`DIRECTORY` → `is_real_dir=1, ident_ok=0`；不再 `fs_join_child`/`fs_open_path`/`fs_win_ident`。POSIX 列举仍 `lstat` 分类（分类所需），`ident_ok=0`（637）。
3. 新增 `fs_dir_identity`（330-360）：Win `fs_win_utf8_to_wide`→`fs_open_path(wp,0)`→`fs_win_ident`→`CloseHandle`，任一失败 → `JR_ERR_IO`；POSIX `fs_lstat` → `info.ident`。
4. `walk_collect`（807-889）：对 `e->is_real_dir` 先算 `may_descend`（`max_depth < 0 ? 1 : child_depth < max_depth`，不变）；仅 `may_descend` 时 join child、解析身份（`ident_ok` 缓存；失败 → `free(child); free(rel); rc = IO; break`）、再 `identset_contains`（已访问 → 输出不下降）/`fs_list_dir_entries`/`identset_add`/压栈。错误路径的 `rel`/`child` 释放完整（t10 R-F5 保持）。
5. `rtf_fs_copy_tree`（1807-1853）：对每个条目的 `fs_lstat(src_child, &si)` 先于访问集检查，`identset_contains/add(&visited, si.ident)`；真实目录一律下降，故此处属性打开失败 → `IO` 合理（契约 §5.11 要下降的目录必须可访问）。
6. 循环防护语义不变：根身份在开始时 `fs_stat_follow` 加入；只有会下降的真实目录才取身份；reparse point/符号链接从不取身份、不下降。

审查结论：修复与 t11 §3 的必需修复步骤 1–3 一致；未发现回归或新的资源/语义问题。

## 3. 独立验证记录（t13，全部为本次实跑）

| 门禁 | 结果 | 证据 |
|---|---|---|
| **t11 复现 B** `repro_walk_identity_probe.ps1`（fresh Release 与 attempt2） | `CreateFileW(FILE_READ_ATTRIBUTES\|BACKUP_SEMANTICS\|OPEN_REPARSE_POINT)` on `C:\System Volume Information` → `FAIL err=5`（形态仍在）；`walk("C:\\", 1)` → exit 0，`list_dir` 29 项 == `walk` 29 项（含 `System Volume Information`）；**`WALK_IDENTITY_PROBE: PASS`** ×2 | `evidence_walk_identity_probe_windows_t13.txt` |
| `walk("C:\\", 0)`（`t11_walk_cdrive0.jde`，fresh Release） | exit 0，`[]` | 同上 |
| t7 复现 A `repro_walk_boundary.ps1`（t12 报告；t13 以两套工具重跑 walk(C:\\) 等价覆盖） | PASS（见 t12 §4；t13 的 `walk("C:\\",1)`/`(0)` 直接验证） | — |
| t7 复现 C `repro_walk_boundary_posix.sh`（WSL uid 65534） | depth 0 `[]`、depth 1 `["a","b","f.txt"]`、depth 2/-1 io、`walk("/",1)` 22 项 | `evidence_t13_posix.txt` |
| POSIX `walk("/", 0)` / `walk("/", 1)`（uid 65534） | `[]` / 22 项（== `list_dir("/")`） | 同上 |
| POSIX `check_path_fs_posix.sh`（uid 65534） | `rtf_path_fs_posix: PASS (4 checks)` | 同上 |
| POSIX rtf C 测试（root） | json 405 / process 118 / log 200 / random 1510 / path 128 / fs_ext 201,630，全部 exit 0 | 同上 |
| POSIX `test_rtf_fs_ext` 非 root | 201,691 checks passed，exit 0 | 同上 |
| Release C 测试（t12 fresh：`release/Release`）8 个 | json 405 / path 123 / random 1510 / log 200 / process 121 / **fs_ext 803,583** / host_builtins 1,056,702 / signal 全过（252 s） | `evidence_t13_release_ctests.txt` |
| ASan（t12 fresh）6 个 rtf C 测试 | 全部 exit 0，`AddressSanitizer` 0 次 | `evidence_t13_asan_rtf_tests.txt` |
| 实现者 5 个 fixture 脚本（attempt2 jadeer + 候选） | json 20 / process 19 / **path_fs 24**（walk-boundary 0/1/2/-1）/ log 22 / random 15；`[FAIL]` 0 | `evidence_t13_fixture_scripts.txt` |
| t6 独立语言 harness | **TOTAL 183 PASS 183 FAIL 0** | `evidence_t13_t6_independent_rerun.txt` |
| t7 语言探针 fs_pos / path / json / random / junction | 0 fails（path 的 1 条 FAIL 行为审核员期望笔误，t7 已说明） | `evidence_t13_t7_probes_rerun.txt` |
| t7 错误通道批次 `rte/rte_fs.txt`（含不可列目录 → io、copy_file/copy_tree 全部错误类） | 31/31 | 同上 |
| ABI / append-only / 固定点 / 候选 | D.2 指纹相等；`host_builtins.c` 删除行 5；`jadeer_rt.h` 0；固定点 225e… 未变；候选 513a… validate 0 | §1 |
| 静态审计（`rtf_fs_ext.c`） | 无文件级可变 static、无 `j_gc_collect/j_gc_set_stress/j_vm_run/longjmp` | — |

## 4. Findings

### R-F1c — LOW（测试有效性）：`test_walk_maxdepth_boundary` 的目录 `c` 与 `check_path_fs.ps1` 的 `c` 在所有者上下文中不起作用

- 位置：`runtime-native/tests/test_rtf_fs_ext.c:1362-1363`（`win_deny_access(b, FILE_LIST_DIRECTORY)`、`win_deny_access(cdir, FILE_READ_ATTRIBUTES)`，Everyone DENY）；`compiler/fixtures/runtime_foundations/check_path_fs.ps1:111-113`（当前用户 deny `ReadAttributes`）。
- 实测（t13，本机提权管理员，新建目录所有者 = `BUILTIN\Administrators`）：对 `c` 施加 Everyone deny `ReadAttributes`（`ContainerInherit|ObjectInherit`）后，`CreateFileW(c, FILE_READ_ATTRIBUTES, share 7, OPEN_EXISTING, BACKUP_SEMANTICS|OPEN_REPARSE_POINT)` 仍返回 `ok`（所有者隐式可读属性）；`walk(root, 1)` → `["c"]`，`walk(root, 2)` → `["c","c\\x"]`（身份可取、目录可列，均成功）。因此 `c` 的断言（`walk(root,1)` 含 c、`walk(root,2)` → io）在修复前后都成立（`walk(root,2)` 的 io 来自 `b`），该用例对"列举阶段提前打开目录"的回归**没有判别力**；t12 报告 §3.1"该用例在修复前会因 c 的 READ_ATTRIBUTES 身份探测失败而 walk(root,1)/(root,0) → HostIO"在本机不可复现。
- 影响：不影响产品行为（R-F1b 的产品修复由实机 `walk("C:\\",1)` 复现验证）；仅降低回归防护强度，且 t12 报告的测试有效性表述不准确。
- 建议（不阻塞，可由 t8 或后续处理）：(a) C 测试在施加 deny 后先探测 `CreateFileW(c, FILE_READ_ATTRIBUTES)`，`CHECK` 其失败；若因所有者隐式权限而成功，则显式打印 `skip c-shape (owner may read attributes)` 而非静默通过，或把 `c` 的所有者改为其他主体（`SetNamedSecurityInfoW(..., OWNER_SECURITY_INFORMATION, SYSTEM SID, ...)`，需 SeRestorePrivilege）；(b) `check_path_fs.ps1` 同理；(c) 修正 T12 报告 §3.1 的表述。实机回归防护以 `tests/runtime_foundations/t11/repro_walk_identity_probe.ps1` 为准（每台 Windows 的 `C:\System Volume Information` 都是该形态）。

### 观察（不阻塞，建议 t8 errata/记录）

- R-O1（契约 §2.5/§8.1 `len(String)` 字节/标量措辞）、R-O2（gc.c 必要范围例外）沿用 t7。
- t7 R-F7 文件名勘误已在 t11 §5 记录；t10 报告已按 t11 §6.2 加 t11 更正注记（`T10_REPAIR_ROUND2_REPORT.md:39`）。

## 5. 关闭状态总览（t7 → t11 → t13）

| finding | 状态 |
|---|---|
| t7 R-F1（A 合成树 / C POSIX） | 关闭（t10），t13 复验 |
| t7 R-F1 复现 B / t11 R-F1b（Windows 身份探针） | **关闭（t12）**，t13 实机复验 ×2 构建 + POSIX 对应 |
| t7 R-F2..R-F7 | 关闭（t10），t11 复验；t13 回归（process/json/signal C 测试、fixture、t6 harness）通过 |
| t13 R-F1c（测试有效性） | low，不阻塞；建议 t8 顺手处理或记录 |
| t7 R-O1 / R-O2 | errata 候选（t8） |

## 6. 给 t8 的交接

- 稳定树 = 当前工作树（t12 后无再变更；候选 513a739d… 可继续作为 t6/t8 的 previous-compiler 候选；固定点 225e… 待 t8 fresh 重建）。
- t8 全量门禁复跑时请把 `tests/runtime_foundations/t11/repro_walk_identity_probe.ps1`（Windows）与 `tests/runtime_foundations/t7/repro/repro_walk_boundary*.ps1/.sh` 纳入证据；`.gitignore` 例外需覆盖 `tests/runtime_foundations/{t6,t7,t11,t13}`。
- R-F1c 可与 errata 一并处理（非阻塞）。

## 7. 证据索引（`tests/runtime_foundations/t13/`）

- `evidence_walk_identity_probe_windows_t13.txt`（R-F1b 关闭）、`evidence_t13_release_ctests.txt`、`evidence_t13_asan_rtf_tests.txt`、`evidence_t13_fixture_scripts.txt`、`evidence_t13_posix.txt`、`evidence_t13_t7_probes_rerun.txt`、`evidence_t13_t6_independent_rerun.txt`
- R-F1c 的探测过程见本报告 §4（同参数 `CreateFileW` 对所有者目录 deny RA 仍 `ok`；`walk(root,1)`/`(2)` 均成功）
