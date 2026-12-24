# t12 — 修复 t8 F-3：host builtin 表按 Appendix A 最终 id 39–96 重排

任务：t12（owner: range-dev；attempt 1，attempt_id `75070fe4-9105-4d08-a5e2-717f0d23db85`）。
依据：t8 独立验证 F-3（blocker-final）；`docs/JADEER_RANGE_STDLIB_CONTRACT.md` §21 附录 A
（id 39–96，共 58 行）与 §2.5/§20 的 ABI 约定。
范围：仅 `runtime-native/`、`compiler/fixtures/`（未改 `compiler/src/`：无需改动；未改
`docs/`、`build/selfhost/`、`benchmark/`；未触碰 GC 默认阈值，t11 的改动原样保留）。

## 1. 改了什么

| 文件 | 改动 |
|---|---|
| `runtime-native/src/host_builtins.c` | ① `HB_*` 枚举重排：0..37 既有 38 行不变；38..95 按 Appendix A 最终顺序排列（t6 fs/env → t5 str.* → t4 range.* → t7 arr/dict → t6 io.*）。② `j_host_core_table[96]` 的 58 个追加行按最终 id 39..96 重排并重写 `id` 字段（每行 name/arity/variadic/caps 逐字保留，只改顺序与 `id`；前 38 行逐字节相同）。③ 无逻辑改动：`host_thunk_table[96]` 仍是 `host_thunk_0..95` → `host_call(index)` → `j_host_core_table[index]` → `host_dispatch(index)`；dispatch 的 `case HB_*:` 与 `index == HB_*` 判断使用枚举常量，枚举随行一起重排后语义不变；绑定仍由 `host_find_builtin` 线性按 **name** 查找。`J_HOST_BUILTIN_COUNT=96` / `J_HOST_CLASS_COUNT=9` / `J_HOST_REGISTRY_SLOTS=105` / `J_HOST_ABI_VERSION=1` 均未变；`.jbc` 格式未动。 |
| `runtime-native/src/host_builtins.h` | 更新表注释：96 行按最终 Appendix A id 顺序，逐段说明 id 区间（无声明/ABI 变更，`j_host_core_table[96]` 不变）。 |
| `runtime-native/tests/test_host_builtins.c` | `k_builtin_names/arity/caps/variadic[96]` 按最终顺序重排（原为 t4→t5→t6→t7 临时尾序）。 |
| `runtime-native/tests/test_collection_methods.c` | registry 断言改为 `j_host_core_table[70+i]`、`d->id == 71+i`；新增/更新锚点：`[38]`=id39 `fs.is_file`、`[70]`=id71 `arr.size`、`[88]`=id89 `dict.duplicate`、`[95]`=id96 `io.read_all_bytes`。 |
| `runtime-native/tests/independent/test_rnj_registry.c` | `want[96]` 按最终顺序重排，`id` 39..96。 |
| `runtime-native/tests/independent/test_rnj_gc.c` | `names[96]` 按最终顺序重排。 |
| `runtime-native/tests/host-builtins-independent/test_hbi_gc.c` | `want[96]` 重排 + `id` 39..96；两处 `names[96]` 重排。 |
| `compiler/fixtures/host_builtins_t12_README.md`（新增） | 本报告。 |
| `compiler/fixtures/range_for_t4_README.md`、`str_methods_t5_README.md`、`std_t6_README.md`、`collections_t7_README.md` | 顶部各加一条 t12 更新说明：文中“当前 id / 临时表尾 / 待 t10 重排”为历史记录，现表已是最终顺序（未改正文历史证据）。 |

> `runtime-native/tests/independent/rnj_check.h` 只有计数断言（96/9/105），无需改；
> `test_exceptions_v1.c` 仅检查既有前 38 行（`[35..37]`），未受影响；
> 其它 C 测试（`test_range.c`、`test_string_methods.c`、`test_std_fs_io.c` 等）按名字绑定，不依赖 id。

## 2. 最终 id 映射（Appendix A，逐项核对通过）

前 38 行（id 1..38）保持原样、逐字节相同（id = 行号）。

| id | name | arity | 来源 |
|---:|---|---:|---|
| 39 | fs.is_file | 1 | t6 |
| 40 | fs.mkdir | 2 | t6 |
| 41 | fs.remove | 1 | t6 |
| 42 | fs.rename | 2 | t6 |
| 43 | proc.env_has | 1 | t6 |
| 44 | proc.env_or | 2 | t6 |
| 45 | str.split | 2 | t5 |
| 46 | str.trim | 1 | t5 |
| 47 | str.trim_start | 1 | t5 |
| 48 | str.trim_end | 1 | t5 |
| 49 | str.trim_chars | 2 | t5 |
| 50 | str.trim_start_chars | 2 | t5 |
| 51 | str.trim_end_chars | 2 | t5 |
| 52 | str.strip_edges | 3 | t5 |
| 53 | str.contains | 2 | t5 |
| 54 | str.find | 2 | t5 |
| 55 | str.rfind | 2 | t5 |
| 56 | str.replace | 3 | t5 |
| 57 | str.to_upper | 1 | t5 |
| 58 | str.to_lower | 1 | t5 |
| 59 | str.substr | 3 | t5 |
| 60 | str.left | 2 | t5 |
| 61 | str.right | 2 | t5 |
| 62 | str.repeat | 2 | t5 |
| 63 | str.join | 2 | t5 |
| 64 | range.new | 3 | t4 |
| 65 | range.start | 1 | t4 |
| 66 | range.stop | 1 | t4 |
| 67 | range.step | 1 | t4 |
| 68 | range.size | 1 | t4 |
| 69 | range.is_empty | 1 | t4 |
| 70 | range.has | 2 | t4 |
| 71 | arr.size | 1 | t7 |
| 72 | arr.is_empty | 1 | t7 |
| 73 | arr.insert | 3 | t7 |
| 74 | arr.erase | 2 | t7 |
| 75 | arr.pop_at | 2 | t7 |
| 76 | arr.clear | 1 | t7 |
| 77 | arr.has | 2 | t7 |
| 78 | arr.find | 2 | t7 |
| 79 | arr.slice | 3 | t7 |
| 80 | arr.reverse | 1 | t7 |
| 81 | arr.sort | 1 | t7 |
| 82 | arr.duplicate | 1 | t7 |
| 83 | dict.size | 1 | t7 |
| 84 | dict.is_empty | 1 | t7 |
| 85 | dict.has | 2 | t7 |
| 86 | dict.erase | 2 | t7 |
| 87 | dict.clear | 1 | t7 |
| 88 | dict.merge | 3 | t7 |
| 89 | dict.duplicate | 1 | t7 |
| 90 | io.write_line | 1 | t6 |
| 91 | io.write_err_line | 1 | t6 |
| 92 | io.write_bytes | 1 | t6 |
| 93 | io.write_err_bytes | 1 | t6 |
| 94 | io.read_line | 0 | t6 |
| 95 | io.read_all | 0 | t6 |
| 96 | io.read_all_bytes | 0 | t6 |

（每行 variadic=false；caps：fs.*=FS、proc.env_has/env_or=PROC、str.*=STR、
range.*/arr.*/dict.*=NUM、io.*=IO。）旧临时顺序（39=range.new … 65=fs.is_file … 77=io.read_all_bytes）
已被上表完全取代；t10 不再需要重排。

## 3. 验证证据（Windows x64，Release runtime）

| 验证 | 结果 |
|---|---|
| 机器核对（`build/t12/verify_table.py`，临时脚本）：从契约附录 A 解析 58 行 (id,name,arity)，与 `j_host_core_table` 的 58 个追加行逐项比较 | **58/58 一致**；全部 96 行 `id == index+1`；前 38 行与修改前备份逐字段相同；`enum` 顺序与表顺序一致（96 个枚举名按表行映射），前 38 个枚举名不变；`J_HOST_BUILTIN_COUNT=96`；`J_HOST_ABI_VERSION=1` |
| `cmake --build runtime-native\out\build\x64-Release --target jadeer jadeer-vm jadeer-jbc`（另含全部测试目标的完整构建） | 通过，rc=0 |
| `ctest --test-dir runtime-native\out\build\x64-Release --output-on-failure -j 4` | **37/37 通过** |
| `runtime-native\out\build\x64-Release\jadeer.exe check compiler\src\main.jde --sema-root compiler\src`（旧 seed `build/selfhost/stage1.jbc`） | `jadeer: check ok`，rc=0（42.1 s，bootstrap-safe） |
| 用旧 seed 由当前 `compiler/src` 重建 candidate → `build/t12/candidate.jbc` | rc=0，1,310,181 B，SHA-256 `510117EB27F7E0626A40E6C350928180D1346E9E1C90B868573D2F74DDF44EC3`，与 t8-verify 的 candidate **完全相同**（t12 未改前端编译输出） |
| t4 `range_for_t4_check.ps1 -Stage1 build\t12\candidate.jbc` | PASS（10 positive / 14 negative / 4 runtime-error） |
| t5 `str_methods_t5_check.ps1 -Stage1 build\t12\candidate.jbc` | PASS（7 positive / 5 negative / 3 runtime-error） |
| t6 `std_t6_check.ps1 -Stage1 build\t12\candidate.jbc` | PASS（30 checks） |
| t7 `collections_t7_check.ps1 -Stage1 build\t12\candidate.jbc` | PASS（10 positive / 1 project / 10 negative / 2 emit-error / 7 runtime-error） |
| `scripts/test-jadeer-cli.ps1`（candidate，**不带** `-SkipSlow`） | **ALL 846 assertions passed**（带 `-SkipSlow` 时 R-07 跳过 2 条 → 844，属脚本预期） |
| `scripts/test-jadeer-project-commands.ps1` | RESULT PASS（额外回归） |
| 旧 `.jbc` 字节抽样（旧 seed vs t12 candidate，同源码重建）：16 个单文件（`jbc_smoke`、`jbc_while`、`jbc_fs_bytes`、`jbc_class_ctor`、`jbc_class_inherit`、`jbc_containers_frontend`、`jbc_container_dict`、`jbc_container_set`、`jbc_container_tuple`、`jbc_enum`、`jbc_phase2_std`、`jbc_phase2_utf8_float`、`jbc_phase2_ops`、`closures_t2_l22_capture_for_loop_variable_per_iteration`、`exc_t3_finally_matrix_pos`、`batch1_t2_flow_pos`） | **16/16 SHA-256 SAME** |
| 旧项目模式 `.jbc`：`call_t3_project`、`gen_t2_project` | **2/2 SAME**（old/new rc=0） |
| `jadeer-jbc validate build/selfhost/stage{1,2,3}.jbc` | 全部 `valid`，rc=0 |
| 独立测试 `x64-Release-independent` 重建；`test_rnj_registry/call/format/error` | 重建 rc=0；**4/4 通过**（96 行最终顺序名单） |
| `test_rnj_gc.exe`（Release-independent） | `rnj gc OK (25898 checks)`，rc=0 |
| `x64-Debug-host-builtins-independent` 重建 + `ctest -C Debug` | **4/4 通过**（`test_hbi_runner`、`test_hbi_tool`、`test_hbi_smoke`、`test_hbi_gc`）；`test_hbi_gc` = `hbi gc OK (27560 checks)` |

## 4. 说明 / 限制

- 未改 `compiler/src/`：lower/emitter 的 `host_builtin_arity` 与 host 行绑定均按**名字**，
  行号重排不影响 `.jbc` 生成（§3 的 candidate 与旧 .jbc 抽样为证）。
- 未改 `runtime-native/src/runtime_internal.h`（counts 已是 96/9/105）、`jadeer_rt.h`（ABI 1）、
  `platform.c`、`array.c`/`dict.c` 等；t11 的 GC 阈值/峰值修复原样保留。
- `host_dispatch` 的 switch 仍用 `case HB_*`（枚举常量），编译器会检查重复/遗漏；没有新增/删除 case。
- 无已知遗留偏差；t8 F-3 可关闭。临时脚本/备份/构建产物在 `build/t12/`（未入库）。

## 5. 交接

- **t8 复审**：核对 `host_builtins.c` 表 id39..96 与附录 A、前 38 行、ABI/计数、t4–t7 脚本、CLI 846、旧 .jbc 抽样、ctest 37/37。
- **t10**：无需再重排 host 表；如需更新 t4–t7 README 的“待重排”历史段落可保留（已加 t12 顶部说明）。
