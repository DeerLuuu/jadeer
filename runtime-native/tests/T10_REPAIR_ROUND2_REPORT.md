# t10 — repair-round-2 报告（t7 R-F1..R-F7 修复）

> 任务：t10「repair-round-2」（t7 最终审核 findings 的修复）
> 执行：util-dev（attempt 1；本任务由 t5 owner 接手）
> 来源：`tests/runtime_foundations/t7/REVIEW_REPORT.md` §2/§5（R-F1 BLOCKER；R-F2..R-F7 LOW/COSMETIC）
> 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` §5.9 / §4.7 / §2.5 / §2.6
> 日期：2026-12-26

## 1. 结论

- **R-F1（唯一 BLOCKER）已修复**：`walk_collect` 的 `may_descend` 从
  `child_depth <= max_depth` 改为 `child_depth < (int)max_depth`（`max_depth < 0 ? 1 : ...`），
  深度恰等于 `max_depth` 的目录只输出、不下降。Windows ACL / POSIX chmod 000 两种不可列目录
  用例均验证：`walk(root, max_depth)` 成功且不列该目录；`max_depth + 1`（或 `-1`）才 `HostIO`。
- t7 其余 LOW / COSMETIC 项 **R-F2..R-F7 全部处理**（R-F4 为可选的 stop-flag 加固，已实现）。
- 所有门禁重跑通过；旧 ABI/旧固定点/compiler/src 未动。

## 2. 逐项修复

### R-F1 — BLOCKER：`walk_collect` 边界深度目录仍下降

文件：`runtime-native/src/rtf_fs_ext.c`（`walk_collect`）

```c
if (e->is_real_dir && !identset_contains(&visited, e->ident)) {
    /* 深度 == max_depth 的目录条目被输出但不下降（契约 §5.9）。 */
    int may_descend = max_depth < 0
                          ? 1
                          : child_depth < (int)max_depth;
    if (may_descend) { ... fs_list_dir_entries(child, ...) ... }
}
```

- `max_depth < 0`（`-1`）：行为不变（硬上限 256 仍由 `child_depth > J_FS_WALK_MAX_DEPTH`
  的 `RANGE` 检查守住）。
- 显式 `max_depth = d ∈ 0..256`：深度 `d` 的目录被输出后不再打开列目录；
  只有 `child_depth < d` 的目录会下降。这使常见用法（`walk(root, 1)`、
  非 root `walk("/", 1)`）不再因为边界层存在不可列目录而整调用 `HostIO`。
- **t11 更正（R-F1b）**：t10 当时把 `walk("C:\\", 1)` 也列为已修复，但未实机验证；t11 实测它
  仍 `HostIO`——Windows 列举阶段对每个真实目录条目预先用 `FILE_READ_ATTRIBUTES` 打开取身份，
  `C:\System Volume Information` 的 DACL 拒绝该打开（即使该目录在边界深度、永不需要下降）。
  身份解析已推迟到决定下降之后，详见 `T12_REPAIR_ROUND3_REPORT.md`。
- `max_depth = 0` 仍未访问任何条目并返回 `[]`。

新增测试（同批）：

| 位置 | 内容 |
|---|---|
| `runtime-native/tests/test_rtf_fs_ext.c` → `test_walk_maxdepth_boundary` | 树 `root/{a/{…}, b/{inner.txt}, f.txt}`；Windows：用 ACL 对 `b` 添加 `Everyone` 的 `DENY FILE_LIST_DIRECTORY`（继承到子项，`FILE_READ_ATTRIBUTES` 仍允许，父层 identity 探测可成功）；POSIX：`chmod(b, 0000)`（`geteuid()==0` 时按既有惯例 skip 并打印）。断言：`walk(root, 0) == []`；`walk(root, 1) == ["a","b","f.txt"]`（成功且不列 `b`）；`walk(root, 2)` 与 `walk(root, -1)` → `HostIO: fs.walk: io`。Windows ACL helper 用 `GetNamedSecurityInfoW`/`AllocateAndInitializeSid(World)`/`SetEntriesInAclW`/`SetNamedSecurityInfoW`，测试结束恢复原 DACL。 |
| `runtime-native/CMakeLists.txt` | `test_rtf_fs_ext` 在 `WIN32` 下追加链接 `advapi32`（上述 ACL helper 用）。仅测试目标。 |
| `compiler/fixtures/runtime_foundations/path_fs/fs_walk_boundary.jde`（**新增**） | 共享语言夹具：读 `JADEER_RTF_WALK_ROOT`/`JADEER_RTF_WALK_DEPTH`（`std.env.get_or`），`print(stringify(walk(root, depth)))`。 |
| `compiler/fixtures/runtime_foundations/check_path_fs.ps1` | 新增「walk boundary ACL」段：在 `$Work` 建 `walk_acl_root/{a/{x,sub/deep.txt}, b/{y}, f.txt}`，对 `b` 加当前用户 `ListDirectory`（`ContainerInherit|ObjectInherit`，Deny）规则；对深度 `0/1/2/-1` 运行 `fs_walk_boundary.jde` 并断言：depth 0 → exit 0 `[]`；depth 1 → exit 0 `["a","b","f.txt"]`；depth 2/-1 → exit 1 首行 `Uncaught HostIO: fs.walk: io`。结束删除 deny 规则。**20 → 24 checks**。 |
| `compiler/fixtures/runtime_foundations/check_path_fs_posix.sh`（**新增**） | POSIX 对应语言门禁：非 root 用户（root 时自动 `setpriv --reuid=65534 --regid=65534 --clear-groups` 重入）建树 `chmod 000 b`，运行同一 `fs_walk_boundary.jde` 对 4 个深度断言（**4 checks**，`rtf_path_fs_posix: PASS (4 checks)`）。 |

### R-F2 — LOW：Windows `win_pump` 正常退出排空后不检查 `evError`

文件：`runtime-native/src/rtf_process.c`（`win_pump` 正常路径）

- 排空循环（等两个 reader 线程结束）并 `win_worker_join(thWriter, …)` 之后、`GetExitCodeProcess`
  之前新增：
  ```c
  if (!overflow && !ioerr &&
      WaitForSingleObject(p->evError, 0) == WAIT_OBJECT_0) {
      ioerr = 1;
  }
  ```
  此时两个 reader 已退出、writer 已回收，`evError` 对本轮已是最终状态；命中后走既有
  `timed_out||overflow||ioerr` 分支的 `rc = JR_ERR_IO`（`overflow` 优先 `RANGE`）。
- 主等待循环原本已把 `evError` 放进等待集（进程退出前的读写错误已走 `ioerr`）；本修复补上
  的是「进程退出之后、排空阶段」的 I/O 错误。

### R-F3 — LOW：POSIX `p_read_stream` 把缓冲 OOM 误映射为 `HostRange`

文件：`runtime-native/src/rtf_process.c`（`p_read_stream`）

```c
int r = pbuf_append_limited(b, tmp, (size_t)n,
                            (size_t)J_PROC_MAX_CAPTURE_BYTES);
if (r == 1) { *overflow = 1; return; }   /* 超 16 MiB -> RANGE */
if (r == 2) { *ioerr = 1; return; }      /* 缓冲 OOM -> IO（契约 4.7） */
```

与 Windows reader 的 `r == 1 -> evOverflow` / `r == 2 -> evError` 对齐。

### R-F4 — LOW（可选加固）：Windows 取消线程 I/O 的理论竞态

文件：`runtime-native/src/rtf_process.c`

- `WinReaderArg` / `WinWriterArg` 各追加 `volatile LONG stop;`；reader 循环在**每次 ReadFile
  之前**、writer 循环在每次 WriteFile 之前用 `InterlockedCompareExchange(&stop,0,0) != 0`
  检查并退出。（`stop` 在 `win_run` 创建线程前清零。）
- 新增 `win_worker_join(HANDLE th, volatile LONG* stop, DWORD grace_ms)`：
  先 `WaitForSingleObject(th, grace_ms)`；未退出则循环 20 次 `CancelSynchronousIo(th)`，
  若取消失败（线程处于两次 I/O 之间，无同步 I/O 可取消）→ `InterlockedExchange(stop, 1)`
  并 `WaitForSingleObject(th, 250)` 重试 join；最后再兜底等 5000 ms。
- `WinPumpIn` 追加 `stOut/stErr/stWriter` 指针，`win_run` 把 `&rout.stop/&rerr.stop/&wwr.stop`
  传入；以下路径都改用该 helper：
  - 正常退出路径的 writer（`grace 5000`；原实现只 cancel 不再 join）；
  - timeout / overflow / ioerr 路径的 out/err/writer（原 200 ms 宽限后 cancel + 各自 wait）；
  - `win_run` 的 `process_created` 清理路径（CreateProcess 后、win_pump 之前失败时）。
- 这消除了「`CancelSynchronousIo` 失败后线程再次阻塞并在 `win_run` 返回后仍引用栈上
  `WinReaderArg`/`WinWriterArg`」的窗口；残余（取消持续失败且线程仍阻塞超过 ~10 s 的 join
  循环）仅剩理论可能，已在 t7 报告标为 LOW。

### R-F5 — LOW：错误 break 路径泄漏 `rel` / `src_child` / `dst`

文件：`runtime-native/src/rtf_fs_ext.c`

- `walk_collect`：在以下 `break` 前 `free(rel)`：
  - `out_count > J_FS_WALK_MAX_ENTRIES`（`RANGE`）；
  - `walk_push_string` 失败；
  - `fs_join_child` 失败；
  - `fs_list_dir_entries(child)` 失败（已 `free(child)`）；
  - `identset_add` 失败（已 `dirlist_free(&cl); free(child)`）。
  （`realloc` 失败路径此前已 `walkframe_free(&nf)` 释放已移交所有权的 `rel`；`rel` 尚未分配
  的 break 无需释放。）
- `rtf_fs_copy_tree`：`src_child == NULL` 的 break 前 `free(rel)`；`dst == NULL` 的 break 前
  `free(rel); free(src_child)`。（其余错误只是置 `rc` 后落到循环尾部的
  `free(rel); free(src_child); free(dst);`；正常/所有权移交路径不变。）

### R-F6 — LOW（建议加固）：JSON float 解析依赖进程永不 `setlocale`

文件：`runtime-native/src/host_builtins.c`

- 文件顶部（所有 include 之前）对非 Windows 定义 `_GNU_SOURCE 1`（`strtod_l/newlocale/
  freelocale` 的声明需要），并 `#include <locale.h>`。
- 新增 `static double host_strtod_c(const char* s)`：
  - Windows：`_create_locale(LC_NUMERIC, "C")` + `_strtod_l` + `_free_locale`；
  - POSIX：`newlocale(LC_NUMERIC_MASK, "C", 0)` + `strtod_l` + `freelocale`；
  - 分配失败时回退 `strtod`（仅防御；正常不触发）。
  每次调用创建/释放私有 locale 对象：不读取、不修改进程全局 locale 状态。
- 两处 `strtod` 调用改为 `host_strtod_c`：
  - `host_parse_float_string`（`conv.float` / 文本浮点解析）；
  - `json_parse_value` 的 float 分支（JSON 数字解析，`.` 固定为小数点，locale-independent）。
- 回归：`test_rtf_json` 405 checks 通过（覆盖 `0.1`/`1e308`/`5e-324`/`1e-324`/`-0.0` 等
  位精确解析）；`check_json.ps1` 20/20 通过。

### R-F7 — COSMETIC：注释/编码

- `runtime-native/tests/test_signal.c` 顶部注释 `112 / 121` → `148 / 157`（与代码断言一致）。
- `runtime-native/tests/host-builtins-independent/CMakeLists.txt:13`：`??a` → `--`。
- `runtime-native/tests/vm-runner-independent/CMakeLists.txt:55`：`??a` → `; a`。
  两处均为注释损坏，不影响构建。

### 同批顺带修复（POSIX 非 root 验证暴露的既有测试 bug）

- `runtime-native/tests/test_rtf_fs_ext.c` 的 `copy_tree` 部分失败（不可列目录→io）分支：
  原断言 `CHECK(!t_exists(bad))` 中的 `bad` 是**源**目录（必然存在），因此该分支在
  `geteuid()!=0` 时永远失败（以前 WSL 都以 root 跑，`geteuid()==0` 直接 skip 从未暴露）。
  现在改为断言目标端 `dstf/z_bad/b.txt` 不存在（`z_bad` 目录本身可能在列源失败前被 mkdir
  创建，故不断言目录不存在），并保留「a_ok/g.txt 已复制、dstf 存在」的断言。
- 这是测试断言的纠错（未弱化语义：仍验证部分失败保留已完成项、失败项内容不落地）。

## 3. 验证证据（本机 Windows x64 + WSL Ubuntu gcc 15.2）

| 门禁 | 结果 |
|---|---|
| fresh Release：`build/t6-runtime-foundations/release/Release/test_rtf_fs_ext.exe` | **803,570 checks passed**，exit **0**（运行时显式捕获；0 FAIL 行） |
| fresh Debug：`build/t6-runtime-foundations/debug/Debug/test_rtf_fs_ext.exe` | **803,570 checks passed**，0 FAIL |
| fresh ASan：`build/t6-runtime-foundations/asan/test_rtf_fs_ext.exe`（vcvars PATH 下） | **803,570 checks passed**，0 FAIL；stderr 无 `AddressSanitizer` 报告（grep 计数 0） |
| `check_path_fs.ps1`（fresh release `jadeer.exe` + `bootstrap/stage1.jbc`） | **PASS 24 checks**（原 20 + 4 boundary；新增 4 项全 PASS） |
| `check_path_fs_posix.sh`（WSL；自动 setpriv nobody uid 65534） | **PASS 4 checks**（depth 0 `[]`；depth 1 `["a","b","f.txt"]` 成功；depth 2/-1 `Uncaught HostIO: fs.walk: io`） |
| WSL 非 root `test_rtf_fs_ext`（`setpriv --reuid=65534`，`TMPDIR=/tmp`） | **201,687 checks passed**（含真实 `chmod 000` boundary 用例；0 FAIL） |
| WSL root ctest 子集 `test_rtf_fs_ext|test_rtf_process|test_rtf_json|test_rtf_log|test_rtf_random|test_host_builtins|test_collection_methods|test_signal` | **8/8 passed** |
| t7 repro `tests/runtime_foundations/t7/repro/repro_walk_boundary.ps1`（attempt2 Release jadeer） | `[PASS] walk(root, 0) -> []`；`[PASS] walk(root, 1) -> ["a","b","f.txt"]`；**WALK_BOUNDARY: PASS**，exit 0（修复前 FAIL） |
| t7 repro `repro_walk_boundary_posix.sh`（WSL setpriv uid 65534，`build/t6-runtime-foundations/posix/jadeer`+`candidate.jbc`） | depth 0 → `[]` exit 0；depth 1 → `["a","b","f.txt"]` exit 0；depth 2 / -1 → `Uncaught HostIO: fs.walk: io` exit 1；额外 `walk("/", 1)` → exit 0（22 个顶层条目，含不可读 `/root`）。（修复前 depth 1 是 HostIO） |
| `runtime-native/out/build/x64-Release` 全量 ctest | **44/44 passed**（229.45 s；`test_rtf_fs_ext` 191.18 s / 803,570 checks；`test_rtf_log` 200；`test_rtf_random` 1510；`test_rtf_process` 121；`test_rtf_json` 405；全绿） |
| fresh 独立套件（x64-Debug-t5-* 重 build + ctest） | **65 / 4 / 5 / 5 passed** |
| fixture gates（x64-Release jadeer + t6 candidate） | `check_json` 20、`check_process` 19、`check_path_fs` 24、`check_log` 22、`check_random` 15 — 全 PASS |
| `test_rtf_process.exe` / `test_rtf_json.exe` / `test_signal.exe`（x64-Release，改动后） | 121 checks / 405 checks / 全部 signal tests 通过 |
| 契约 Verify 1：`cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | exit 0（改动后的库/工具已重建；最终 `ninja: no work to do`） |
| 契约 Verify 2：`runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | `jadeer: check ok: compiler\src\main.jde`，exit 0 |
| 旧固定点 / 范围 | `build/selfhost/stage1.jbc` SHA-256 仍 `225E…c215e301`（1,378,183 B）；compiler/src 未改 → t6 candidate 仍 `513A739D…FA57479`（1,399,284 B）；`docs/`、`runtime/crates/`、`build/selfhost/`、`benchmark/` 无改动 |

> 备注：fresh Debug/ASan 的 fs_ext 运行输出末行是 `test_rtf_fs_ext: 803570 checks passed`
> 且 stderr 0 条 FAIL（该末行只在 `g_fail == 0` 时打印；`main` 否则打印 `N FAILED` 并 return 1）。

## 4. 变更文件（本次 t10 实际修改/新增；均为 in-scope）

| 文件 | 改动 |
|---|---|
| `runtime-native/src/rtf_fs_ext.c` | R-F1 `may_descend` 条件；R-F5 walk_collect 5 处 + copy_tree 2 处 break 前 free。 |
| `runtime-native/src/rtf_process.c` | R-F4 stop 字段/循环检查/`win_worker_join`/`WinPumpIn` 指针/3 条路径；R-F2 排空后 `evError`；R-F3 `r==1`/`r==2` 分流。 |
| `runtime-native/src/host_builtins.c` | R-F6 `_GNU_SOURCE` + `<locale.h>` + `host_strtod_c`，替换 2 处 `strtod`。 |
| `runtime-native/tests/test_rtf_fs_ext.c` | 新增 Windows ACL helper + `test_walk_maxdepth_boundary`（main 调用）；修正 copy_tree 非 root 断言。 |
| `runtime-native/CMakeLists.txt` | `test_rtf_fs_ext` 在 WIN32 下链接 `advapi32`。 |
| `runtime-native/tests/test_signal.c` | R-F7 注释 112/121 → 148/157（仅注释）。 |
| `runtime-native/tests/host-builtins-independent/CMakeLists.txt`、`runtime-native/tests/vm-runner-independent/CMakeLists.txt` | R-F7 注释乱码 `??a` → ASCII。 |
| `runtime-native/tests/test_rtf_fs_ext.c` / `compiler/fixtures/runtime_foundations/check_path_fs.ps1` | 见 R-F1 测试表。 |
| `compiler/fixtures/runtime_foundations/path_fs/fs_walk_boundary.jde`（**新增**） | 共享 walk-boundary 语言夹具。 |
| `compiler/fixtures/runtime_foundations/check_path_fs_posix.sh`（**新增**） | POSIX chmod-000 语言夹具门禁（4 checks，自动降权）。 |
| `runtime-native/tests/T10_REPAIR_ROUND2_REPORT.md`（**新增**） | 本报告。 |

不在 git 跟踪内的 `build/t6-runtime-foundations/**`、`runtime-native/out/build/**` 的构建产物
已用新源码重建（不是源码改动；`build/selfhost/**` 未触碰）。`compiler/src/**`、`docs/`、
`runtime/crates/`、`benchmark/` 未改。t9 的 `test_rtf_log.c`/`test_rtf_json.c`/`test_rtf_process.c`
根修复保留原样。

## 5. 残余风险 / 观察（不阻塞）

1. **R-F4 残余**：`win_worker_join` 在 `CancelSynchronousIo` 持续失败且工作线程仍阻塞时，最多
   20×250 ms + 5000 ms 后返回（与原实现同样有界等待）；若届时线程仍存活，仍属理论上的
   UAF 窗口。已把「取消失败 → 置 stop → 线程在下一次循环退出」的常见窗口关闭，并在三条路径
   都加入 join。仅有孙进程长期持有管道且 OS 拒绝取消时可能残留。
2. **R-F6 性能**：每次浮点解析创建/释放一个 C locale 对象（`_create_locale` / `newlocale`）；
   正确性不受影响，未测 float-heavy 大输入的吞吐（t6 性能观察不设硬阈值）。若后续关注性能，
   可改为每次 JSON parse 用一个 locale 或进程级一次性常量 locale（会引入进程级 static）。
3. **POSIX 边界用例**在 root 下仍按既有惯例 skip（`chmod 000` 对 root 无效）；非 root 运行
   （`setpriv` / 普通用户）才执行。Windows ACL 用例对普通用户/管理员均可运行（deny ACE 对
   当前用户生效；测试后恢复 DACL）。
4. `check_path_fs_posix.sh` 为新增 POSIX 侧语言门禁脚本（Windows 侧仍为
   `check_path_fs.ps1`；两者共用 `path_fs/fs_walk_boundary.jde`）。

---

*本报告由 t10 attempt 1（util-dev）生成。t6 定向复验与 t7 复审请直接运行
`tests/runtime_foundations/t7/repro/repro_walk_boundary.ps1`（Windows）与
`repro_walk_boundary_posix.sh`（WSL 非 root），以及本报告 §3 的 fresh 构建测试。*
