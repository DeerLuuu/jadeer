# Runtime Foundations t4 — `std.path` 与 `std.fs` 扩展实现报告

> 任务：t4「实现：std.path + std.fs temp/walk/copy 扩展」
> 执行：process-dev（attempt 2；接手 fs-dev 停止前的未提交实现，复核/修复/补写报告）
> 契约：`docs/JADEER_RUNTIME_FOUNDATIONS_CONTRACT.md` §5 / 附录 A 115–129 / 附录 B / §12.4 PA / §12.5 F / §9 / §10
> 基线提交：`33b8407`（工作区另含 t1 契约、t2 std.json、t3 std.process 改动）
> 日期：2026-12-26

## 1. 范围与修改文件（全部 in-scope；append-only）

完成后：**129 builtins / 9 classes / 138 registry slots**，`J_HOST_ABI_VERSION == 1`，无新
`JTag`/`JObjKind`/`JOp`/`JResult`/Host 异常类/`.jbc` 版本/记录。旧 100 行 + t2 12 行 + t3 2 行
host 描述符逐字段未改（`git diff` 中 `j_host_core_table` 仅显示新增行）；旧 11 个 `std.fs` API
（`read_text/write_text/read_bytes/write_bytes/list_dir/exists/is_dir/is_file/mkdir/remove/rename`）
签名、`type_name`、错误映射与行为未动；`list_dir` 的 OS 枚举序保持（未被 `walk` 排序"统一"）。
旧 fixtures、旧 `.jbc`、`build/selfhost/**`（stage1 SHA-256 仍 `225e678e…c215e301`）、`docs/`、
`runtime/crates/`、`benchmark/` 未改。

| 文件 | 改动 |
|---|---|
| `runtime-native/src/rtf_path.c`（**新增**，713 行）、`rtf_path.h`（**新增**） | `std.path` 9 行的纯词法层：平台族参数化（`RTP_FAMILY_WINDOWS/POSIX`，host 用 `jpl_platform()`）；Windows 前缀判定顺序（盘符绝对 → 盘符相对 → 设备命名空间 → UNC → 根相对 → 相对）、component 栈 normalize、basename/dirname/extname/stem、is_absolute、relative、separator。 |
| `runtime-native/src/rtf_fs_ext.c`（**新增**，约 2090 行）、`rtf_fs_ext.h`（**新增**） | 6 个 `std.fs` 新行的平台层：temp_dir/temp_file/temp_directory、walk（排序 DFS、链接不跟随、访问集环防护、深度/条目上限）、copy_file（staging + 原子 rename）、copy_tree（合并、包含判定、链接/特殊文件跳过、部分失败保留）。平台原语：Windows `CreateFileW/FindFirstFileExW/CreateDirectoryW/MoveFileExW/GetTempPathW/GetFinalPathNameByHandleW` + `rand_s`；POSIX `lstat/stat/opendir/mkdir/rename/realpath/open/read/write` + `/dev/urandom`。 |
| `runtime-native/include/jadeer_rt.h` | 末尾追加 `J_HOST_CAP_PATH (1u<<10)`、`J_FS_WALK_MAX_ENTRIES 200000`、`J_FS_WALK_MAX_DEPTH 256`（注释/冻结说明）；旧宏逐字未动 |
| `runtime-native/src/host_builtins.c` | 追加 `HB_PATH_JOIN..HB_PATH_SEPARATOR`（ids 115..123）与 `HB_FS_TEMP_DIR..HB_FS_COPY_TREE`（124..129）枚举；`j_host_core_table[129]` 追加 15 行；`host_dispatch` 追加 15 个 case（join 收集非空项→平台分隔符拼接→normalize；其余 path 行转调 `rtf_path_*`；fs 行转调 `rtf_fs_*`）；thunk 114..128；`host_thunk_table[129]` |
| `runtime-native/src/host_builtins.h` | `j_host_core_table[129]` 声明与注释追加 115..129 |
| `runtime-native/src/runtime_internal.h` | `J_HOST_BUILTIN_COUNT 114u → 129u`、注释追加两段（JState 无新字段：path 无状态；fs 扩展无持久状态） |
| `runtime-native/CMakeLists.txt` | 库源追加 `src/rtf_path.c`、`src/rtf_fs_ext.c`；新增 `test_rtf_path`、`test_rtf_fs_ext` 目标/CTest 注册 |
| `runtime-native/tests/independent/CMakeLists.txt`、`tests/host-builtins-independent/CMakeLists.txt`、`tests/jbc-tool-independent/CMakeLists.txt`、`tests/vm-runner-independent/CMakeLists.txt` | 源列表追加 `../../src/rtf_path.c`、`../../src/rtf_fs_ext.c`（4 个独立套件全部同步） |
| `compiler/src/sema/sema.jde` | `standard_module_function_type`：`std.fs` 追加 `temp_dir/temp_file/temp_directory/walk/copy_file/copy_tree`（required 0/0/0/1/2/2）；新增 `"std.path"` 分支（9 签名，required=全部）；`is_standard_signature_module` 追加 `"std.path"` |
| `compiler/src/hir/lower.jde` | 白名单 `std.path`；`std.fs` known 名追加 6 个；`std.path` 9 个 builtin_name/type_name 映射；`std_full_param_count`（temp_* 1、walk 2、copy_* 3）、`std_default_literal`（`"jadeer-"`、`-1`、`false`） |
| `compiler/src/bytecode/emitter.jde` | `host_builtin_arity`：path.* 各 arity（join 1、normalize..is_absolute 1、relative 2、separator 0）；fs.temp_dir 0、temp_file/temp_directory 1、walk 2、copy_file/copy_tree 3 |
| `runtime-native/tests/test_rtf_path.c`（**新增**，约 839 行，**123 checks**） | C 白盒：registry anchors、**POSIX 表 + Windows 表**（经 family 参数化内部层在单进程内都测）、不支持形态、join/relative 规则、NUL、1 MiB 长输入、GC stress、两 JState 隔离、运行平台 host 行直调 |
| `runtime-native/tests/test_rtf_fs_ext.c`（**新增**，约 2385 行，Windows **803,518 checks**、Linux 201,619 checks） | C 白盒：temp_dir/temp_file/temp_directory（前缀/独占/为空/唯一/权限/TMPDIR/TEMP 重定向/非法 UTF-8/长度上限）、walk（排序 DFS 前序、隐藏项、symlink/junction 不跟随、悬空链接、深度 0/1/2/-1、硬 256 上限、根错误、junction 环、根为链接、相对分隔符）、copy_file（二进制/大文件/覆盖两向/目录/特殊/缺失/父目录错误/同身份 no-op 含硬链接与符号链接/符号链接替换语义/原子失败保持目标/只读目标）、copy_tree（新建/合并/覆盖两向/类型冲突/等根 no-op 含 Windows 大小写变体/两向包含/链接 junction 跳过/junction 环/部分失败保留）、Unicode 路径、GC stress、200001 条目上限（计时）、清理临时树 |
| `compiler/fixtures/runtime_foundations/check_path_fs.ps1`（**新增**，150 行） | 语言夹具驱动（`-Stage1`/`-Jadeer`；`$env:TEMP` 临时目录自清理；**20 checks**：5 正例 + 10 运行期错误 + 5 编译期负例） |
| `compiler/fixtures/runtime_foundations/path_fs/*.jde`（**新增** 20 个） | 5 正例：`path_pos_basic.jde`（§5.4 冻结表，按运行平台分支，自校验打印 `…: ok`）、`path_pos_join_relative.jde`、`fs_pos_temp.jde`、`fs_pos_walk_copy.jde`、`fs_pos_defaults.jde`；10 运行期错误：`path_rte_normalize_unsupported`、`path_rte_relative_crossdrive`、`path_rte_nul`、`fs_rte_walk_missing`、`fs_rte_walk_rootfile`、`fs_rte_walk_depth`、`fs_rte_copyfile_missing`、`fs_rte_copyfile_overwrite`、`fs_rte_copytree_containment`、`fs_rte_temp_prefix`；5 编译期负例：`path_neg_import_unknown/wildcard/namespace/call_shapes`、`fs_neg_call_shapes` |
| 锚点测试（仅计数/名册/新行）：`tests/test_host_builtins.c`、`tests/test_collection_methods.c`、`tests/test_signal.c`、`tests/test_rtf_json.c`、`tests/test_rtf_process.c`、`tests/host-builtins-independent/test_hbi_gc.c`、`tests/independent/rnj_check.h`、`tests/independent/test_rnj_gc.c`、`tests/independent/test_rnj_registry.c` | 114→129 / 123→138；`k_builtin_*`、`want[]`、`names[]`、`handles[]` 追加 path.* 9 行与 fs.* 6 行（旧行原样）；`test_rtf_json.c`/`test_rtf_process.c` 只改计数断言（其 batch 名册保持自身 14/2 行） |
| `runtime-native/RUNTIME_FOUNDATIONS_PATH_FS_REPORT.md` | 本报告 |

**out-of-scope 零改动**：`docs/`（仅 t1 契约 untracked 原样）、`runtime/crates/`、`build/selfhost/`、
`benchmark/`、旧 fixtures、旧 `.jbc`。

## 2. API / 签名对照（附录 B，ids 115..129）

| id | builtin | 导出 | 签名（Jadeer） | required | 缺省 | lower `type_name` |
|---|---|---|---|---|---|---|
| 115 | `path.join` | `std.path.join` | `join(parts: Array[String])` | 1 | — | `String` |
| 116 | `path.normalize` | `std.path.normalize` | `normalize(path: String)` | 1 | — | `String` |
| 117 | `path.basename` | `std.path.basename` | `basename(path: String)` | 1 | — | `String` |
| 118 | `path.dirname` | `std.path.dirname` | `dirname(path: String)` | 1 | — | `String` |
| 119 | `path.extname` | `std.path.extname` | `extname(path: String)` | 1 | — | `String` |
| 120 | `path.stem` | `std.path.stem` | `stem(path: String)` | 1 | — | `String` |
| 121 | `path.is_absolute` | `std.path.is_absolute` | `is_absolute(path: String)` | 1 | — | `bool` |
| 122 | `path.relative` | `std.path.relative` | `relative(from: String, to: String)` | 2 | — | `String` |
| 123 | `path.separator` | `std.path.separator` | `separator()` | 0 | — | `String` |
| 124 | `fs.temp_dir` | `std.fs.temp_dir` | `temp_dir()` | 0 | — | `String` |
| 125 | `fs.temp_file` | `std.fs.temp_file` | `temp_file(prefix: String)` | 0 | `"jadeer-"` | `String` |
| 126 | `fs.temp_directory` | `std.fs.temp_directory` | `temp_directory(prefix: String)` | 0 | `"jadeer-"` | `String` |
| 127 | `fs.walk` | `std.fs.walk` | `walk(root: String, max_depth: int)` | 1 | `-1` | `Array[String]` |
| 128 | `fs.copy_file` | `std.fs.copy_file` | `copy_file(from: String, to: String, overwrite: bool)` | 2 | `false` | `void` |
| 129 | `fs.copy_tree` | `std.fs.copy_tree` | `copy_tree(from: String, to: String, overwrite: bool)` | 2 | `false` | `void` |

caps：9 个 path 行 `J_HOST_CAP_PATH (1u<<10)`（新追加的描述位）；6 个 fs 行沿用既有
`J_HOST_CAP_FS (1u<<0)`；variadic 全 false；旧 caps 数值不变。
`std.path` 与 `std.fs` 互相不调用（path 纯词法不访问 FS；fs 层原样交 OS，不做 `path.normalize`）。

## 3. 实现要点（对照契约 §5）

### 3.1 `std.path`（`rtf_path.c` + `host_builtins.c` 的 `HB_PATH_JOIN`）
- 平台族显式参数化；host 只传 `jpl_platform()`。C 测试可在同一进程直测两套规则（纯内部层）。
- **Windows 前缀识别顺序**（§5.2）：`DRIVE_ABS`（`[A-Za-z]:`+分隔符，根 `X:\`，盘符字母保留输入大小写）→
  `DRIVE_REL`（`C:foo`/`C:`，不支持：`is_absolute` false、其它 → `bad-arg`）→
  `DEVICE`（恰两分隔符+`?`/`.`+分隔符；`is_absolute` true、其它 → `bad-arg`）→
  `UNC`（server/share 均非空；根 `\\server\share` 无尾分隔符）→ 畸形 UNC（缺 share/空 server/≥3 前导分隔符：
  `is_absolute` false、其它 bad-arg）→ `ROOT_REL`（恰一分隔符，非绝对）→ 相对。
  输入 `/` 与 `\` 都是分隔符；输出恒 `\`。
- **normalize**：component 栈；`.` 丢弃；`..` 弹栈或（有根时）忽略、无根时保留；相对空 → `"."`；盘符根 `X:\`、
  UNC `\\server\share`、根相对 `\`、POSIX `/` 无尾分隔符（根形式除外）；不越过根。
- **basename/dirname/extname/stem**：原始段（不解析 `.`/`..`）；dirname 统一分隔符、根/相对规则、`a/./b` → `a/.`；
  ext/stem 的“全点 basename”“leading dot 非扩展名”“最后一点”规则逐条实现（§5.3.4）。
- **is_absolute**：只拒绝 NUL（`HostBadArg`）；其它形态按上表返回 bool（不报不支持形态）。
- **relative**：两侧先 normalize；必须绝对；Windows 比较根种类与根文本（ASCII 大小写折叠：盘符、UNC server/share），
  分量按平台规则（Windows ASCII 折叠、POSIX 字节）求最长公共前缀；结果用平台分隔符、空 → `"."`、永不以分隔符首尾。
- **join**（host）：跳过空串；无任何非空项 → `""`（不归一化）；否则平台分隔符拼接后 normalize；不把后续绝对路径/盘符当重置。
- 任一实参含 NUL → `path.<fn>: bad-arg`（含 `is_absolute`、join 的任一元素）；无长度上限；不触 OS。

### 3.2 `std.fs` 扩展（`rtf_fs_ext.c`）
- 路径文本统一前置：空 / 内嵌 NUL / UTF-8 字节数 > `J_PLATFORM_MAX_TEXT_BYTES`(4096) → `bad-arg`；原样交 OS。
- **temp_dir**：Windows `GetTempPathW`（TMP→TEMP→USERPROFILE→Windows 的 OS 顺序）→ UTF-8（失败 →
  `invalid-utf8`）→ 去尾部 `/\` 除非盘符根 `X:\`；POSIX `TMPDIR` 非空否则 `/tmp`，去尾部 `/` 除非 `/`，`TMPDIR`
  非法 UTF-8 → `invalid-utf8`；不 stat / 不创建 / 不缓存。
- **temp_file / temp_directory**：prefix 非空、≤200 字节、不含 `/`、`\`、NUL → 否则 `bad-arg`；
  路径 = temp_dir + 分隔符 + prefix + **16 位小写十六进制**（64 位 OS 熵：Windows `rand_s`，POSIX `/dev/urandom`）；
  先检长度 >4096 → `range`（创建前）；独占创建：Windows `CreateFileW(CREATE_NEW)` / `CreateDirectoryW`，
  POSIX `open(O_CREAT|O_EXCL, 0600)` / `mkdir(0700)`；冲突重取后缀最多 128 次；其它 OS 失败 → `io`；熵失败 → `io`；
  temp_file 创建空文件后立即关闭。
- **walk**：root 先 `stat` 跟随链接：缺失 → `not-found`，非目录 → `bad-arg`，其它 → `io`；`max_depth ∈ {-1} ∪ 0..256`
  否则 `bad-arg`。每目录列出条目按 **UTF-8 字节字典序**（`memcmp` + 长度）排序后 DFS 前序输出相对 root 的路径（平台分隔符）。
  隐藏/系统项包含；`.`/`..` 永不出现；reparse point / symlink / junction 仅作为条目输出、不下降（lstat / 目录枚举属性判定，
  不 stat 目标 → 悬空链接照常输出）；真实目录下降前查 **(dev,ino)/(volume,file id)** 访问集，重复 → 输出但不下降（环防护），
  每真实目录最多下降一次；root 自身若为链接则跟随。`max_depth=0` → `[]`；显式 `max_depth` ≤256 只输出 ≤max_depth 的条目、
  更深不访问不报错；`max_depth=-1` 时任何深度 >256（硬上限；根=0）的条目/下降 → `HostRange`（整调用失败，见 §8.1）；
  输出 >200000 条目 → `HostRange`；任何列目/symlink/stat/名字转换失败 → 整调用失败。
  POSIX 条目名必须合法 UTF-8 否则 `invalid-utf8`；`readdir` 出错（errno）→ `io`。
- **copy_file**：`stat(from)` 跟随链接：缺失/悬空 → `not-found`；非 regular（目录/FIFO/设备/socket）→ `bad-arg`；其它 → `io`。
  `lstat(to)` 判目录项存在：不存在 → 父必须存在且是目录（缺 → `not-found`，非目录 → `bad-arg`，其它 → `io`）→ 创建；
  存在 → `stat(to)` 跟随：与源**同身份**（dev+ino / volume+file id；硬链接、符号链接到源、同路径、大小写变体）→ **成功 no-op**；
  目录/特殊/悬空 → `bad-arg`；常规文件（含 to 是指向常规文件的符号链接）→ `overwrite=false` → `bad-arg`，
  `true` → 在 to 所在目录独占创建唯一暂存文件（`~jadeer_cp_<16hex>`），按 64 KiB 块复制全部字节、关闭、原子
  `MoveFileExW(MOVEFILE_REPLACE_EXISTING)` / `rename` 替换 **目录项本身**（符号链接被替换成新常规文件，不改链接目标）；
  rename 前任何失败 → 目标保持原样、尽力删暂存；新文件用默认创建权限（POSIX `0666 & ~umask`，不保留源 mode/时间/ACL）。
- **copy_tree**：`stat(from)` 跟随：缺失 → `not-found`，非目录 → `bad-arg`；to 存在 → `lstat` 必须是真实目录
  （符号链接/junction/reparse/文件 → `bad-arg`）→ 合并；to 不存在 → 父必须存在且是目录 → 创建。
  **同路径/包含判定先于任何修改**：from 用 `realpath`/`GetFinalPathNameByHandleW` 规范；to 存在则 realpath，
  不存在则最长存在前缀 realpath + 剩余词法拼接 + normalize；相等 → **成功 no-op**（含 Windows 大小写变体）；
  双向真包含 → `bad-arg`（Windows 比较 ASCII 大小写不敏感）。遍历与 walk 同样的排序/DFS（迭代栈，非递归）：
  真实目录 → 目标存在必须为真实目录（合并）否则 `bad-arg`，不存在则 mkdir；常规文件 → 不存在复制、同身份 no-op、
  目标常规且 `overwrite=true` 原子替换、否则 `bad-arg`；**符号链接 / junction / 其它 reparse point / FIFO / socket / 设备 → 跳过**
  （不复制、不重建、不进入、不报错，但计入条目预算）→ **copy_tree 不复制链接与特殊文件**（契约要求显著说明；
  调用方用 `walk` 自行发现）。重复目录身份 → `io`（不静默跳过）；源深度 >256 / 访问条目 >200000 → `range`；
  POSIX 非法 UTF-8 名字 → `invalid-utf8`；不原子/不回滚（错误前已创建/覆盖的保留；单文件替换原子）。

## 4. limits / caps（追加到 `include/jadeer_rt.h`）

`J_HOST_CAP_PATH (1u<<10)`、`J_FS_WALK_MAX_ENTRIES 200000`、`J_FS_WALK_MAX_DEPTH 256`（值冻结）。
`J_PLATFORM_MAX_TEXT_BYTES=4096`（既有）用于 fs 路径文本与 temp 拼接长度。`J_HOST_ABI_VERSION==1`。

## 5. 测试与门禁结果（原始摘要）

环境：Windows x64（VS 2022 17.14 / MSVC 14.44 / CMake 4.2.3 / Ninja，经 `vcvars64.bat` + VS 自带 cmake/ninja；
仓库 shell PATH 默认无 cmake）；WSL Ubuntu-26.04 / gcc 15.2（POSIX 分支实编实跑）。

| 命令 | 结果 |
|---|---|
| `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc` | exit 0；新增/修改文件 0 warning（既有 `test_jbc_tool.c` / `test_host_builtins.c` 旧警告除外） |
| `runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src` | exit 0，`jadeer: check ok: compiler\src\main.jde` |
| `cmake --build runtime-native\out\build\x64-Release` + `ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure` | **42/42 passed**：`test_rtf_path` 0.05 s（123 checks）、`test_rtf_fs_ext` 198.4 s（**803,518 checks**；其中 200001 文件创建 160.3 s）、`test_rtf_process`、`test_rtf_json` 及全部旧 36 个套件全绿 |
| 4 个独立套件（x64-Debug-independent / host-builtins-independent / jbc-tool-independent / vm-runner-independent；重新构建 + `ctest -C Debug`） | **65 / 4 / 5 / 5 passed**（100%；含新源 `rtf_path.c`/`rtf_fs_ext.c` 与 129/123 锚点） |
| 候选镜像：`jadeer-vm.exe build\selfhost\stage1.jbc --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited -- compiler\src\main.jde --emit-jbc <tmp>\candidate_t4.jbc --sema-root compiler\src` | exit 0；`jadeer-jbc validate` exit 0；体积 **1,392,050 B**；SHA-256 **`dccef6d92f508ed054566c309b7245a5e1417bb3950acc549dd1304d84de88a9`**（旧 seed 225E… 未动） |
| `check_path_fs.ps1 -Stage1 <candidate_t4.jbc> -Jadeer <jadeer.exe>` | **PASS (20 checks)**：5 正例 + 10 运行期错误 + 5 编译期负例 |
| `check_json.ps1` / `check_process.ps1`（t2/t3 回归，同一候选镜像） | PASS (20 checks) / PASS (19 checks) |
| WSL：`cmake -S runtime-native -B runtime-native/out/build/posix-t3 -DCMAKE_BUILD_TYPE=Release`（ignored 目录）+ 构建 `test_rtf_path test_rtf_fs_ext test_rtf_json test_host_builtins test_signal test_collection_methods test_rtf_process rtf_proc_helper jadeer-jbc jadeer-vm` | 成功；`rtf_path.c`/`rtf_fs_ext.c` 0 warning（仅 `test_rtf_fs_ext.c` 测试代码有既有 `-Wformat-truncation` 提示） |
| WSL：`ctest -R 'test_rtf_process|test_rtf_json|test_host_builtins|test_signal|test_collection_methods|test_rtf_path|test_rtf_fs_ext'` | **7/7 passed**；POSIX 直跑 `test_rtf_fs_ext`：201,619 checks passed（200001 文件 0.5 s） |
| tracked stage1 SHA-256 / `git diff build/selfhost` | 仍 `225e678e81fe6ba4a57aad63a0a34aab6abde37e8ceb16062cb2a0e8c215e301` / 0 行 |

**C 测试覆盖（摘要）**：见 §1 文件表；`test_rtf_path.c` 在单进程内通过 family 参数化层同时验证 **POSIX 表与 Windows 表**
（§5.4 全表、unsupported 形态、join/relative 规则、NUL、1 MiB 输入无 4096 上限、GC stress）；`test_rtf_fs_ext.c` 覆盖
§12.5 F-01..F-26（见 §1 列表），其中 F-11 生成 200001 文件验证 walk → `HostRange`（Windows 耗时 160.3 s，测试内打印；
F-08 硬深度 256 用 `\\?\` 长路径在 Windows 构造 260 层目录：walk(-1) → `HostRange`，walk(256) 返回恰 256 条；
另构造浅一层“深度 257 的直接文件”验证修正后的边界见 §8.1）。

**语言夹具**：5 正例（自校验打印 `…: ok`，期望文本平台无关）、10 运行期错误（首行 `Uncaught Host*: <builtin>: <code-name>`）、
5 编译期负例（`UnresolvedImportName` / `UnsupportedSemanticFeature(StdNamespace)` / `CallArity` /
`UnknownKeywordArgument` / `CallArgType`）——全部 PASS。静态负例覆盖 `from std.path import *`、未知导出、
`import std.path`、关键字实参、arity 错、参数类型错（`join(String)`、walk bool 等）。

## 6. 锚点计数

- `J_HOST_BUILTIN_COUNT = 129u`、`J_HOST_CLASS_COUNT = 9u`、`J_HOST_REGISTRY_SLOTS = 138u`、
  `j_host_core_table[129]`、`host_thunk_table[129]`。
- 追加行（顺序=id 顺序）：115 `path.join`(1)…123 `path.separator`(0)（全 `J_HOST_CAP_PATH`）；124 `fs.temp_dir`(0)、
  125 `fs.temp_file`(1)、126 `fs.temp_directory`(1)、127 `fs.walk`(2)、128 `fs.copy_file`(3)、129 `fs.copy_tree`(3)
  （全 `J_HOST_CAP_FS`）；variadic 全 false。
- 锚点测试全部更新到 129/138 并追加 15 行（旧行未动）；`test_rtf_json.c`/`test_rtf_process.c` 仅更新计数断言
  （batch 名册保持自身 14/2 行）。`test_rtf_json.c` 的 114→129、`test_rtf_process.c` 的 114→129 静态断言已同步。

## 7. GC / 内存 / 临时资源

- walk/copy_tree 用显式堆栈（非递归；深度上限 256）；列目 `DirList`、`WalkFrame`/`CopyFrame`、访问集 `IdentSet`、
  暂存路径、缓冲区全部在成功/失败路径释放（`walkframe_free`/`copyframe_free`/`dirlist_free`/`identset_free`/`fs_staging_discard`）。
- walk 结果数组先 `j_array_new` + `j_root_push` 成根再填充（`j_string_new` 每个元素，GC stress 下有效）；
  `rtf_fs_walk` 只在 `JR_OK` 时写 `*out`；所有 fs 新行失败路径不写 `*out`。
- copy_file 暂存文件：rename 前任何失败/rename 失败 → 关闭并删除暂存（"尽力"）；成功 rename 后不删。
- 测试在 `$env:TEMP`/`GetTempPath` 下自建 `jadeer_rtf_fs_<pid>` 根并递归清理（junction 先删链接本身）；
  C 测试含 `j_gc_set_stress(true)` + auto GC 的 walk/temp/copy 成功与失败路径；两 JState 隔离有独立断言。
- 实测：Windows `test_rtf_fs_ext` 803,518 checks 全过；POSIX 201,619 checks 全过；清理后无遗留临时树。

## 8. 复核记录 / 偏差 / 决定 / 疑点（attempt 2 补记）

原 fs-dev 留下全部实现与测试并报告“检查点均通过、正在写报告”；本次接手后复核了契约 §5、`rtf_path.c` 全文、
`rtf_fs_ext.c` 全文与两份 C 测试，重跑了全部门禁，并做以下 5 处加固（均不改变既有公开行为，只把边角对齐契约）：

1. **walk `max_depth=-1` 的深度 257 边界（行为修正）**：原实现仅在“深度 257 的目录非空（探测到更深条目）”时报
   `HostRange`，深度 257 的直接文件或空目录会被静默输出/忽略。按 §5.9（“max_depth=-1 时若需要下降到深度 257 的目录/
   输出更深条目 → HostRange”）与 F-08（“深度 257 时 HostRange”）改为：`max_depth=-1` 时任何 `child_depth > 256`
   的条目在输出前即 `HostRange`（整调用失败）；显式 `max_depth ≤256` 不变（更深不访问、不报错）。新增 C 测试：
   “256 层目录 + 深度 257 的直接文件” → walk(-1) `HostRange`、walk(256) 返回 256 条。
2. **copy_tree 包含判定的 Windows 大小写**：`fs_contains` 原用 `memcmp`，在 Windows 上对代码规范（“Windows ASCII
   大小写不敏感”）不严谨（当缺失后缀含大小写变体时可能漏判包含）。改为 Windows 上用 `fs_same_real_text`（ASCII 折叠）、
   POSIX 上字节精确；等根判定原本已用该折叠函数。
3. **POSIX readdir 错误检测**：原实现未在 `readdir` 返回 NULL 后查 `errno`（列目录中途 I/O 错误会被当作正常结束 →
   静默部分结果）。改为每次读前置 `errno=0`，NULL 且 `errno!=0` → `JR_ERR_IO`（整调用失败，符合 §5.9 错误策略）。
4. **Windows 宽→UTF-8 的非法代理**：`fs_win_wide_to_utf8` 原用 flags=0（未配对代理会替换成 U+FFFD 而非失败）。
   改为 `WC_ERR_INVALID_CHARS`（列出/遍历遇到非法 UTF-16 名字 → `HostInvalidUtf8`，符合 §2.5/§5.9）；同时让
   Windows `fs_temp_dir_text` 像 POSIX 一样区分“OS 失败 → `io`”与“转换失败 → `invalid-utf8`”（§5.8）。
5. **编译整洁**：`fs_ascii_letter` 移入 `#if defined(_WIN32)`（GCC 下 Windows-only 未用函数警告）；
   测试里 `"\xFF\xFEbad"` → `"\xFF\xFE" "bad"`（避免 C 十六进制转义吞掉 `b` 的 `-Whex-escape` 警告与歧义）；
   修复 `rtf_fs_ext.c` 首行及一处注释的 UTF-8 乱码碎片（仅注释）。

**与契约的疑点/说明（非阻塞）**：
- §5.9 “max_depth=-1 时若需要下降到深度 257 的目录/输出更深条目 → HostRange”存在“深度 257 的空目录是否允许被输出”的
  细节歧义；本实现取“任何深度 >256 的条目都 `HostRange`”（与 F-08 字面一致，见 1）。
- §5.4 的 Windows 表注明“以单反斜杠显示”（Markdown 转义）；`normalize` 输出对盘符根 `X:\`、UNC 根
  `\\server\share`（无尾分隔符）、根相对 `\`、POSIX `/` 均按 §5.2 规范形式；`dirname` 对 UNC 根补 `\` 再拼分量。
- Windows `\\?\` 前缀：`path.*` 除 `is_absolute`(=true) 外一律 `HostBadArg`（契约）；`fs.*` 把路径文本原样交 OS
  （契约；C 测试即用 `\\?\` 长路径构造 260 层目录做 F-08）。
- Windows `GetTempPathW` 返回值理论上是合法 UTF-16；`WC_ERR_INVALID_CHARS` 后若其含未配对代理，`fs.temp_dir` 映射
  `invalid-utf8`（已实现）、`temp_file/temp_directory` 同样传播该错误。
- POSIX 全量 root 构建（fresh Release，WSL）仍被**既有** `tests/test_gc_auto.c` / `test_gc_vm_integration.c` 的
  `setenv`/`popen` 隐式声明阻断（与 t3 报告 §8.6 相同、与 t4 无关）；t4 以目标集合构建并运行（上表 7 个 CTest 全过）。
  `test_rtf_fs_ext.c` 在 GCC `-O2` 下有若干测试代码的 `-Wformat-truncation` 提示（测试缓冲区 300 字节，非产品代码）。
- 性能观察（Windows）：`test_rtf_fs_ext` 约 198 s，其中 F-11 的 200001 文件创建 160.3 s（契约要求/允许）；其余
  walk/copy/GC 测试合计约 38 s。POSIX（WSL ext4）整个 fs 测试约 1 s。t6 需为 Windows F-11 预留 ~3 分钟。
- `copy_tree` 不复制链接/特殊文件（跳过）；`walk` 会列出它们但不跟随——文档/夹具已体现，t8 文档需显著说明。
- 无已知未修复的行为偏差；除上面 5 处加固外，未改动 fs-dev 已实现的公开语义。

## 9. 交接给 t5（ids 130..148 起）

- **129 builtins / 9 classes / 138 slots** 已落地；ABI 1；旧 100+14 行/旧 std.fs 11 API/旧 fixtures/旧 `.jbc`/
  tracked 固定点（225E…）未变。
- 新增源：`src/rtf_path.c/.h`、`src/rtf_fs_ext.c/.h`，已加入根 `CMakeLists.txt` 与 4 个独立套件 CMakeLists；
  t5 新增 OS 源文件需同样加 5 处；新增测试目标 `test_rtf_path`、`test_rtf_fs_ext`（CTest 已注册）。
- 缺省实参机制 `std_full_param_count`/`std_default_literal` 已含 fs 扩展表项（t5 的 log 缺省 `null` 等可沿用同一函数）。
- 编译命令提醒：本机需 `vcvars64.bat` + VS 自带 cmake/ninja 的 PATH；4 个独立套件为 VS multi-config 生成器，
  ctest 需 `-C Debug`。candidate 镜像用 `jadeer-vm build\selfhost\stage1.jbc ... --emit-jbc <tmp>`（不覆盖 build/selfhost）。
- `runtime-native/tests/` 现含 t2/t3/t4 测试：`test_rtf_json`、`test_rtf_process`+`rtf_proc_helper`、`test_rtf_path`、
  `test_rtf_fs_ext`；t5 可直接参考其 harness（registry anchors 需推进到 148/157）。
- 未跟踪候选镜像仅在 `%TEMP%\jadeer_t3_work\candidate_t4.jbc`（不入库）；WSL 构建目录
  `runtime-native/out/build/posix-t3` 在 `.gitignore` 的 `runtime-native/out/` 内。
