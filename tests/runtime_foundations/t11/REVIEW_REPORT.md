# Runtime Foundations t11 — review-round-2（GLM 5.4）审核报告

- 任务：t11 review-round-2——复审 t10（repair-round-2）对 t7 findings R-F1..R-F7 的修复，确认最新实现是否满足目标（对照 `docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md`）
- 审核员：reviewer（attempt 1）；日期：2026-12-26（Asia/Shanghai）
- 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` SHA-256 `708aa77d1c25f1d3f0f8940a2687753a3e53c02b6dd730f570c5d2745f7fc402`（未变）
- 审核员未改任何生产源码；本次只新增 `tests/runtime_foundations/t11/**`（并修正了 t7 repro 目录内两处属于审核员自身的期望值笔误，见 §5）

## 0. 结论（verdict）

**verdict = needs_revision**（1 项阻塞 finding：R-F1 的 Windows 实机复现 B 未关闭；其余全部关闭）。

- t10 对 R-F1 的核心修复正确：`walk_collect` 的 `may_descend` 改为 `child_depth < max_depth`，合成树（Windows ACL 拒绝 `ListDirectory`、POSIX `chmod 000`）在 Windows 与 POSIX 非 root 下 `walk(root, 1)` 均已成功，`walk("/", 1)`（POSIX 非 root）返回 22 个顶层条目——t7 的复现 A/C 关闭。
- **但 t7 R-F1 明列的复现 B 仍失败**：Windows 实机 `walk("C:\\", 1)` → `Uncaught HostIO: fs.walk: io`（`list_dir("C:\\")` 正常返回 29 个顶层条目），甚至 `walk("C:\\", 0)`（契约要求 `[]`）也 → `HostIO`。根因是 Windows 目录列举 `fs_list_dir_entries`（`rtf_fs_ext.c:504-533`）对**每个**真实目录条目都立即 `CreateFileW(FILE_READ_ATTRIBUTES|BACKUP_SEMANTICS|OPEN_REPARSE_POINT)` 取文件身份——包括永远不会被下降的边界深度目录；`C:\System Volume Information` 的 DACL 仅 `SYSTEM`，该打开对本机所有用户（含管理员）返回 `ERROR_ACCESS_DENIED(5)`（本次用同一 `CreateFileW` 参数直接复现），于是整个根目录列举失败。契约 §5.9 只要求"下降某目录前"取身份、"用 `lstat`/目录枚举属性判定"类别，边界深度目录不下降即不需要身份。t10 报告 §2 R-F1 声称 `walk("C:\\", 1)` 已修复，与实测不符（t10 只跑了合成树）。记为 **R-F1b（high，阻塞）**，修复仍是一处局部改动（身份解析推迟到下降时）。
- R-F2..R-F7 全部按建议修复并经本次独立复验（源码审查 + 全部门禁重跑），无回归。

## 1. 审核对象与稳定树状态

| 项 | 值 |
|---|---|
| `git HEAD` | `33b8407cd8119f9cce1d5ff0751bb7775c653396` |
| t10 实际改动（mtime 05:40–05:49） | `runtime-native/src/rtf_fs_ext.c`、`rtf_process.c`、`host_builtins.c`、`runtime-native/tests/test_rtf_fs_ext.c`、`test_signal.c`、`runtime-native/CMakeLists.txt`（`test_rtf_fs_ext` 链 `advapi32`）、`tests/host-builtins-independent/CMakeLists.txt`、`tests/vm-runner-independent/CMakeLists.txt`、`compiler/fixtures/runtime_foundations/check_path_fs.ps1`（20→24）、新增 `check_path_fs_posix.sh`、`path_fs/fs_walk_boundary.jde`、`runtime-native/tests/T10_REPAIR_ROUND2_REPORT.md`——与 t10 报告 §4 一致；`compiler/src/**`（02:38）、`docs/`、`runtime/crates`、`benchmark/`、`build/selfhost/` 未改 |
| 跟踪固定点 `build/selfhost/stage{1,2,3}.jbc` | 1,378,183 B / `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301`（未变；`git diff build/selfhost` 空） |
| 候选镜像（compiler/src 未改 → 同 t6） | `attempt2/bootstrap/stage1.jbc` 1,399,284 B / `513a739da9e6dc3c861e75cd10d3f0f44004f07d1932f3f00cd24cf66fa57479`，`jadeer-jbc validate` exit 0；POSIX 候选同 SHA |
| 审核所用二进制（均在 05:40 源码改动之后重建） | Windows：`build/t6-runtime-foundations/release/Release`（jadeer-vm 05:48）、`debug/Debug`、`asan`、`attempt2/release/Release`（jadeer-vm 05:42）；POSIX：`build/t6-runtime-foundations/posix`（jadeer-vm 05:46:48、libjadeer_rt.a 05:46:46） |
| ABI | 从当前 `host_builtins.c` 独立复算 D.2 指纹：`1..100 d40bc08d…`、`1..112 1b552c6a…`、`1..114 ec5b08ac…`、`1..129 000f8264…`、`1..148 9665cfed…`——与契约逐字相等；`host_builtins.c` diff 的删除行仅 4 行原追加行 + 1 行 `*out = strtod(buf, NULL);`（R-F6 替换）；`jadeer_rt.h` 0 删除 |

## 2. t7 findings 关闭状态

| t7 finding | t10 修复 | t11 复验 | 状态 |
|---|---|---|---|
| **R-F1** BLOCKER：边界深度目录仍下降 | `may_descend = max_depth < 0 ? 1 : child_depth < max_depth` + C 测试 `test_walk_maxdepth_boundary`（Win ACL deny `ListDirectory` / POSIX `chmod 000`）+ `fs_walk_boundary.jde` + `check_path_fs.ps1` 4 项 + `check_path_fs_posix.sh` | 源码确认（`rtf_fs_ext.c:790-797`）；t7 复现 A（`repro_walk_boundary.ps1`，两套 Release 工具）**PASS**；复现 C（WSL `setpriv uid 65534` `repro_walk_boundary_posix.sh`）depth 0/1 成功、depth 2/-1 io、`walk("/",1)` 22 项 **PASS**；实现者 `check_path_fs` 24/24、`check_path_fs_posix` 4/4（非 root 与 root 自降权）；C 测试 Win 803,570 / POSIX 非 root 201,687 checks | **A、C 关闭；B 未关闭 → R-F1b（见 §3）** |
| R-F2 LOW：排空阶段不查 `evError` | drain + writer join 后 `WaitForSingleObject(evError,0)==WAIT_OBJECT_0 → ioerr` | 源码确认（`rtf_process.c:921-929`）；process C 测试 121 checks、t7 process 探针 0 fails | 关闭 |
| R-F3 LOW：POSIX 捕获 OOM → range | `r == 1 → overflow`，`r == 2 → ioerr` | 源码确认（`rtf_process.c:1693-1706`）；POSIX `test_rtf_process` 118 checks | 关闭 |
| R-F4 LOW：取消线程竞态 | `volatile LONG stop` + 读/写循环每次 I/O 前检查 + `win_worker_join`（取消失败置 stop、重试 join），三条路径统一使用 | 源码审查：`win_worker_join`（834-845）有界（grace + 20×250 ms + 5 s）；`stop` 在 `win_run` 1374/1379/1384 清零；正常路径/超时路径/创建后失败路径均 join；process C 测试与探针（超时部分输出、EPIPE、大双向）全过 | 关闭（残余：取消持续失败且线程阻塞 >~10 s 的理论窗口，LOW） |
| R-F5 LOW：错误 break 泄漏 | `walk_collect` 5 处、`copy_tree` 2 处 break 前 free | 源码确认（782/787/805/812/820；所有权转移路径不变）；ASan fs_ext 0 报告 | 关闭 |
| R-F6 LOW：裸 `strtod` | `host_strtod_c`：Win `_create_locale(LC_NUMERIC,"C")`+`_strtod_l`，POSIX `newlocale`+`strtod_l`；替换 `conv.float` 与 JSON float 两处 | 源码确认（`host_builtins.c:1-57`、1480、2602）；`runtime-native` 仍无 `setlocale`；JSON C 测试 405、`test_host_builtins` 1,056,702、t7 json 探针 0 fails；POSIX 405；性能实测 200k 与 1M 个 float 的 JSON 解析总耗时（含编译）≈1.4 s，与整数数组相同 → 每次 locale 创建开销可忽略 | 关闭（性能顾虑实测不成立） |
| R-F7 COSMETIC | `test_signal.c:4` → 148/157；两处 CMake 注释 `??a` → ASCII | 确认：`test_signal.c:4` 现为 "148 / class count 9 / registry 157"；`tests/host-builtins-independent/CMakeLists.txt:13` 为 `--`、`tests/vm-runner-independent/CMakeLists.txt:55` 为 `; a`；`git diff -- '*.txt'` 新增行中 `??a` 计数 0 | 关闭（注：t7 报告把两处文件名误写为 `independent`/`jbc-tool-independent`，实际为上述两文件；乱码本身是真实的） |

## 3. R-F1b — **BLOCKER**（high）：Windows 目录列举对边界深度目录预先取身份，`walk("C:\\", 1)` / `walk("C:\\", 0)` 仍抛 `HostIO`

- **位置**：`runtime-native/src/rtf_fs_ext.c` `fs_list_dir_entries`（Windows 分支）504–533 行：对每个 `FILE_ATTRIBUTE_DIRECTORY && !REPARSE_POINT` 的条目执行 `fs_open_path(wchild, 0)`（`CreateFileW(FILE_READ_ATTRIBUTES | FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT)`）+ `GetFileInformationByHandle` 取 volume/file-index；任一失败 → `rc = JR_ERR_IO`，整个父目录列举失败 → `walk` 整调用 `HostIO`。该探针与条目是否会被下降无关。
- **契约**：§5.9 "深度可等于 `max_depth` 的目录条目被输出但不下降（因为其子项深度会超）"；"循环防护：对真实目录用 OS 身份维护已访问集合；开始前把根目录身份加入。**下降某目录前**若身份已在集合中 → 输出该目录条目但不下降"；"不 `stat` 每个条目的目标（用 `lstat`/目录枚举属性判定）"。身份只在下降前需要；边界深度目录不下降 → 不应需要；"`max_depth=0` → `[]`"。
- **复现（本机 Windows，t10 fresh Release 与 attempt2 均同）**：`tests/runtime_foundations/t11/repro_walk_identity_probe.ps1`（证据 `evidence_walk_identity_probe_windows.txt`）：
  - `[IO.File]::GetAttributes("C:\System Volume Information")` → `Hidden, System, Directory`（枚举属性可用，`list_dir("C:\\")` 返回 29 项）；
  - 同参数 `CreateFileW(...FILE_READ_ATTRIBUTES...)` → `FAIL err=5`（DACL 仅 `SYSTEM:(F)`，所有普通用户与管理员均被拒）；
  - `walk("C:\\", 1)` → exit 1 `Uncaught HostIO: fs.walk: io`（**期望**：与 `list_dir` 相同的 29 个顶层条目，排序后）；`walk("C:\\", 0)` → `HostIO`（**期望** `[]`）。
- **为何 POSIX 不受影响**：POSIX 列举用 `lstat(child)`（只需父目录的搜索权限），`/root` 等条目身份可取；`walk("/", 1)` 非 root 返回 22 项（本次 WSL 复验）。
- **为何 t10 的测试未发现**：`test_walk_maxdepth_boundary` 与 `fs_walk_boundary.jde` 只拒绝 `ListDirectory`（刻意保留 `FILE_READ_ATTRIBUTES` 以便"父层 identity 探测可成功"，见 t10 报告 §2 R-F1 表），因此身份探针仍成功；而 `C:\System Volume Information` 是"枚举可用但不可打开"的另一类。t10 报告 §2 R-F1 声称"`walk("C:\\", 1)`…不再…HostIO"未经实机验证，与实测不符。
- **影响**：Windows 上任何盘符根（必含 `System Volume Information`）或任何含"不可打开但可枚举"目录的树，`walk(root, d)` 对所有 `d`（含 0）都失败；这正是 R-F1 要消除的用户可见症状。
- **必需修复**（t10 拥有者，`rtf_fs_ext.c`）：把身份解析从列举阶段推迟到**决定下降之后**：
  1. `DirEntry` 增加 `ident_ok`；Windows `fs_list_dir_entries` 不再打开子目录，只用 `fd.dwFileAttributes` 判定 `is_real_dir`（REPARSE_POINT → 非真实目录；否则 DIRECTORY → 真实目录），`ident_ok = 0`；POSIX 可同样推迟（或保留 lstat）。
  2. `walk_collect`：先算 `may_descend`；仅当 `may_descend` 时对 `child` 取身份（Win：`fs_open_path(child,0)`+`fs_win_ident`；POSIX：`fs_lstat`），失败 → `JR_ERR_IO`（此目录必须被列目录，失败属"列目录失败/权限"）；成功后再 `identset_contains`（已访问 → 输出不下降）/`identset_add`。
  3. `rtf_fs_copy_tree`：真实目录一律下降，故在 `identset_contains` 之前取身份；失败 → `JR_ERR_IO`。
  4. 测试：`test_walk_maxdepth_boundary`（Windows）增加"目录可枚举但不可打开（DACL 仅 SYSTEM / 拒绝 FILE_READ_ATTRIBUTES 且非所有者）"的用例：`walk(root,0)==[]`、`walk(root,1)` 含该目录、`walk(root,2)`→io；语言层 `check_path_fs.ps1` 同步加一例；POSIX 对应用 `chmod 000` 已覆盖（lstat 不受影响，`walk(root,1)` 成功）。修复后 `repro_walk_identity_probe.ps1`（`walk("C:\\",1)` 与 `walk("C:\\",0)`）须 PASS，并重跑 fresh Release/Debug/ASan `test_rtf_fs_ext`、`check_path_fs.ps1`、`check_path_fs_posix.sh`、t6 独立 harness。

## 4. 独立验证记录（t11，全部为本次实跑）

| 门禁 | 结果 | 证据 |
|---|---|---|
| Release `test_rtf_{json,path,random,log,process,fs_ext}` + `test_host_builtins` + `test_signal`（`build/t6-runtime-foundations/release/Release`，t10 fresh） | 全部 exit 0：405 / 123 / 1510 / 200 / 121 / **803,570** / 1,056,702 checks / signal 全过（238 s） | `evidence_t11_release_ctests.txt` |
| ASan（t10 fresh，`clang_rt.asan_dbg_dynamic` 在 PATH）6 个 rtf C 测试 | 全部 exit 0；5 个 stderr 0 B，fs_ext stderr 仅测试自身的 `GROUP` 进度行；`AddressSanitizer` 出现 0 次 | `evidence_t11_asan_rtf_tests.txt` |
| 实现者 5 个 fixture 脚本（attempt2 jadeer + 候选） | json 20 / process 19 / **path_fs 24**（含 walk-boundary 0/1/2/-1 全 PASS）/ log 22 / random 15；`[FAIL]` 0 | `evidence_t11_fixture_scripts.txt` |
| POSIX `check_path_fs_posix.sh`（WSL，uid 65534 与 root 自降权） | `rtf_path_fs_posix: PASS (4 checks)` ×2 | `evidence_t11_posix.txt` |
| POSIX rtf C 测试（WSL root） | json 405 / process 118 / log 200 / random 1510 / path 128 / fs_ext 201,627，全部 exit 0 | 同上 |
| POSIX `test_rtf_fs_ext` 非 root（`setpriv` 65534） | 201,687 checks passed，exit 0，boundary 组执行 | 同上 |
| t7 复现 A（`repro_walk_boundary.ps1`） | 两套 Release 工具均 `WALK_BOUNDARY: PASS` | `evidence_walk_boundary_windows_t11.txt` |
| t7 复现 C（`repro_walk_boundary_posix.sh`，非 root） | depth 0 `[]`、depth 1 `["a","b","f.txt"]`、depth 2/-1 io、`walk("/",1)` 22 项 | `evidence_t11_posix.txt` |
| t7 复现 B（`walk("C:\\",1)`） | **仍 HostIO**（R-F1b） | `evidence_walk_identity_probe_windows.txt` |
| t7 全部语言探针（random/json/path/fs_pos/junction/log/log_streams/proc/proc_big） | 0 fails（path 的 1 条 FAIL 行为审核员期望值笔误，已在 t7 说明） | `evidence_t11_t7_probes_rerun.txt` |
| t7 错误通道批次 json/path/fs/log/proc | 35/35、23/23、31/31、22/22、28/28（修正审核员自身 2 处期望笔误后） | 同上 |
| t6 独立语言 harness | **TOTAL 183 PASS 183 FAIL 0** | `evidence_t11_t6_independent_rerun.txt` |
| ABI / append-only / 固定点 / 候选 | D.2 五指纹逐字相等；`host_builtins.c` 删除行仅原 4 行 + 1 行 strtod 替换；`jadeer_rt.h` 0 删除；固定点 225e… 未变；候选 513a… validate 0 | §1 |
| 静态审计 | 新 runtime 源无 `j_gc_collect/j_gc_set_stress/j_vm_run/j_task_*/j_io_set_*_sink/longjmp`、无 `system/popen/ShellExecute/execvp`、无文件级可变 static（`test_rtf_fs_ext.c` 的 ACL 保存 static 仅测试）；`runtime-native` 无 `setlocale` | — |
| R-F6 性能 | 200k float（2.4 MB）与 1M float（12 MB）JSON parse 总耗时（含编译）≈1.4 s，与同规模整数数组相同 | — |

## 5. 其他观察（不阻塞）

1. t10 报告 §2 R-F1 关于 `walk("C:\\", 1)` 已修复的表述不准确（未实机验证）；t11 要求修复后以 `repro_walk_identity_probe.ps1` 实测为准。
2. t7 报告 R-F7 的两处乱码文件名写错：实际为 `tests/host-builtins-independent/CMakeLists.txt:13` 与 `tests/vm-runner-independent/CMakeLists.txt:55`（乱码本身真实，t10 已修）。t11 已修正 t7 repro 清单中两处审核员自身的期望值笔误（`p_join_mid_ok` 的归一化输出、`pr_argv_empty_later` 空 argv 合法应 exit 0），不改变 t7 结论。
3. R-F4 残余：`win_worker_join` 在取消持续失败且线程仍阻塞 >~10 s 时仍可能残留线程（理论；LOW）。
4. t7 的 R-O1（`len` 字节/标量措辞 errata）、R-O2（gc.c 范围例外）仍建议 t8 记录。

## 6. 必需修复清单（供 captain 派发）

1. **R-F1b（阻塞，t10 拥有者）**：`rtf_fs_ext.c` 将真实目录的身份解析从 `fs_list_dir_entries`（Windows 504–533）推迟到 `walk_collect`/`rtf_fs_copy_tree` 决定下降之后（详见 §3 步骤 1–3）；`test_walk_maxdepth_boundary` 增加"可枚举但不可打开"目录用例（如 DACL 仅 SYSTEM / 设置所有者为其他主体），`check_path_fs.ps1` 同步；门禁：fresh Release/Debug/ASan `test_rtf_fs_ext`、`check_path_fs.ps1`、`check_path_fs_posix.sh`、t6 独立 harness；`tests/runtime_foundations/t11/repro_walk_identity_probe.ps1` 由 FAIL 转 PASS 后再复审。
2. 修正 `T10_REPAIR_ROUND2_REPORT.md` §2 R-F1 关于 `walk("C:\\", 1)` 的表述（或在新修复报告中说明）。
3. errata（t8）：R-O1、R-O2。

## 7. 证据索引（`tests/runtime_foundations/t11/`）

- `repro_walk_identity_probe.ps1`、`t11_walk_cdrive.jde`、`t11_walk_cdrive0.jde`、`repro_float_parse.jde`
- `evidence_walk_identity_probe_windows.txt`（R-F1b）、`evidence_walk_boundary_windows_t11.txt`、`evidence_walk_boundary_readattributes_t11.txt`（所有者/提权目录的受控变体：身份打开对拥有者成功，故 R-F1b 以 `C:\System Volume Information` 为规范复现）
- `evidence_t11_release_ctests.txt`、`evidence_t11_asan_rtf_tests.txt`、`evidence_t11_fixture_scripts.txt`、`evidence_t11_posix.txt`、`evidence_t11_t7_probes_rerun.txt`、`evidence_t11_t6_independent_rerun.txt`
