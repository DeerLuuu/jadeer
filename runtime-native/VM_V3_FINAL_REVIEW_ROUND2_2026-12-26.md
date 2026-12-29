# Jadeer VM v3 最终代码审核 · 第 2 轮（t10 / attempt 1）

| 项 | 值 |
|---|---|
| 任务 | t10 — review-round-2（复核 t9 repair 是否闭合 t7 的 B1/B2/B3） |
| 审核者 | deepseek-max |
| attempt / attempt_id | 1 / `7f03eda8-c4c7-406c-861e-74040f760986` |
| 被审对象 | t9 修复后的最终树（`HEAD e02bfbc` + 工作树；2026-12-26 17:35–17:50 快照） |
| reviewedTaskId | t9（repair-round-2） |
| 上一轮 | t7 `needs_revision`（`runtime-native/VM_V3_FINAL_REVIEW_2026-12-26.md`，B1/B2/B3） |
| 审核日期 | 2026-12-26 |

> # 结论：**pass（verdict=pass）**
>
> t9 对 t7 三条 blocking findings 的修复均已核实闭合，且**没有引入新的阻塞问题**：
>
> - **B1 闭合**：`j_dict_remove` / `j_set_remove` 已恢复 `dict_rebuild_index(d)` / `set_rebuild_index(set)`
>   （u32 索引、缓存哈希查找、插入序、GC 语义保留）。当前 `dict.c`/`set.c` 与我在 t7 中做过受控
>   A/B 的已验证变体**代码完全相同**（仅多一段注释）。我独立重做 3 轮交替 A/B：
>   `lru_cache` 3844 → **1781 ms**、`sparse_set` 2719 → **1469 ms**、总墙钟 28,440 → **25,488 ms**
>   （−10.4%），checksum 11/11 = 基线。t9 自报 3922→1672 / 2766→1469 / 29,180→25,617（−12.2%）
>   同向同量级。
> - **B2 闭合**：三个旧独立快照套件已同步 v3 期望，我重新跑：`jbc-tool-independent` **5/5**、
>   `vm-runner-independent` **5/5**、`host-builtins-independent` **4/4**（未减测试数、未放宽为
>   “任意对象数”；hbi 的 GC 恒等式改为更紧的 `reg_held + interned − overlap`）。
> - **B3 闭合**：`jadeer-vm --help` / `jadeer-jbc --help` 已改 v3 文本，测试镜像同步。
> - **门禁**：我在修复后的 `build` 上复跑根 ctest **46/46**（251.32 s，0 failed）；用修复后的 VM
>   重跑自举，`fixed_point TRUE`，stage2=stage3 = 1,372,098 B /
>   `0e0d659e99bd2a0e8353605cefc29206a5d72cdb54068dd580a4ceb0389c0880`；v3 接受、v2 seed 被拒（exit 3）。
> - **t7 裁决维持不变**：F2 采 E-07 固定-live 探针口径、保留 `J_GC_DEFAULT_MIN_THRESHOLD=98304`；
>   C1 保留 `J_ARRAY_INLINE_SLOTS=2` 默认。两者本轮均未被改动（我 grep 确认）。
>
> 说明：captain 已告知 t9 的自动生成元数据有两处平台缺陷（inScope 被逗号错误拆分后由 captain
> 用 `deers_team_amend_task` 改正、objective 残留 t5 的 GC 调参措辞）。本审核按 t7 findings、
> t9 报告 §1–§5、t9 evidence 与实际文件改动（我按 mtime 列出，见 §5）判断，不受那些字段影响。

---

## 1. 本轮做了什么

- 读 `docs/JADEER_VM_V3_T9_REPAIR_REPORT_2026-12-26.md`（185 行）、契约 §24（990–1053 行）、
  t4 报告订正段落、t9 evidence（22 文件）；
- 读实际代码：`runtime-native/src/dict.c`（`j_dict_remove`）、`set.c`（`j_set_remove`）与
  t7 已验证变体 `build/t7-review/src-d1` 逐行 diff；抽查 B2/B3 修改后的测试期望与 helper；
- 用 mtime 列出 t9 实际碰过的源/测试/工具文件（§5），确认没有越界改动（无 compiler/include/
  GC 核心/ABI/阈值改动）；
- 复跑（均在修复后树/二进制上，结果在新证据目录
  `docs/jadeer-vm-v3-t10-review-evidence-2026-12-26/`）：
  - 3 个旧独立套件 ctest；RN 独立套件的 dict/set/hash/gc 子集；
  - 根 ctest 全量；自举三级固定点；
  - `--help`/`--version` 文本、v3 validate、v2 拒绝；
  - 独立 A/B（pre=修复前 `build/t6-verify/current/Release/jadeer-vm.exe`；post=修复后
    `build/Release/jadeer-vm.exe`，同一 Collections 镜像 SHA `109F9907…753A5E`，3 轮交替）
    与 checksum 复算。
- 未重复（引用 t9 evidence / t7 已验）：完整 RN 65/65、Collections runner 的 t9 全量重跑、
  格式黑盒 65/65、145 fixture 语义差分。这些在 t7 已独立验过，t9 未改相关代码（只改删除路径
  与测试期望/文本），且 t9 报告的证据日志存在（`ctest_indep_rn.log` 65/65、`collections_runner.log`
  checksums_match=True、`ctest_root.log` 46/46）。

---

## 2. B1（high，性能）— 闭合核实

### 2.1 代码

`runtime-native/src/dict.c` `j_dict_remove`（约 :229–:247）：`memmove` 紧凑 + `d->len--` 之后调用
`dict_rebuild_index(d)`；`runtime-native/src/set.c` `j_set_remove`（约 :190–:207）：
`set_rebuild_index(set)`。与 t7 的受控变体 `build/t7-review/src-d1` 的 diff 只有新增的 7 行注释
（`dict.c` 16 行 diff、`set.c` 16 行 diff），**重建调用与保留的 u32 字段完全一致**。
u32 索引、`J_INDEX_EMPTY`、`sizeof(JDict/JSet)==64`、缓存哈希查找、GC 记账（4B index）与
`j_dict_keys` 插入序均未动。契约 §24.1 已记录；§22.1 的 t9 订正段（:905–913）与 t4 报告 §2.2 的
订正段已把“单遍/不重哈希是收益”作废。**不是**“只把 ==idx 桶置空”的错误修法。

### 2.2 本审核独立 A/B（3 轮交替，同一镜像）

| workload | pre（单遍删除）ms | post（恢复重建）ms | 变化 |
|---|---:|---:|---:|
| **lru_cache** | 3844 | **1781** | **−53.7%** |
| **sparse_set** | 2719 | **1469** | **−46.0%** |
| queue_fifo | 2235 | 2297 | 噪声 |
| deque_ends | 687 | 687 | — |
| ring_buffer | 2406 | 2344 | 噪声 |
| priority_queue | 4407 | 4765 | 噪声 |
| int_priority_queue | 2578 | 2594 | 噪声 |
| trie | 797 | 813 | 噪声 |
| graph_bfs | 515 | 516 | — |
| bitset | 4766 | 4766 | — |
| union_find | 2203 | 2219 | 噪声 |
| **_wall（中位）** | **28440** | **25488** | **−10.4%** |

- 与 t7 审核的变体实验（lru 4047→1718、sparse 2797→1438、wall 29002→25470）同向同量级；
  t9 自报（3922→1672、2766→1469、29180→25617，−12.2%）也同向同量级。→ B1 修复真实有效。
- 修复后单次直跑 11/11 checksum 与基线映射逐项相同（证据
  `post_repair_single_run_stdout.txt`）；t9 的 66/66（6 次运行 × 11）0 mismatch 与 runner
  `checksums_match=True`（11/11，lru 1797 / sparse 1438、wall median 25,517 ms）已在其 evidence
  `ab_direct.txt` / `collections_runner.log` 中。
- 根 ctest 46/46 我在修复后的 `build` 上复跑通过（含 `test_collections` 的
  `test_dict_delete_chain_colliders`、`test_dict_string_key_model` 与 `test_vm_v3_call`、
  `test_gc_auto`）。

**B1：闭合，无残留阻塞。**

---

## 3. B2（medium，验证门禁）— 闭合核实

我直接对 t9 构建产物重新运行三个独立套件（ctest -C Release --output-on-failure）：

| 套件 | t7 时 | 本轮复审 | 用时 |
|---|---:|---:|---:|
| `build/v3-bridge/indep-jbc-tool-independent` | 2/5 | **5/5 passed** | 6.97 s |
| `build/v3-bridge/indep-vm-runner-independent` | 3/5 | **5/5 passed** | 9.22 s |
| `build/v3-bridge/indep-host-builtins-independent` | 0/4 | **4/4 passed** | 240.55 s |

抽查迁移的**性质**（不是放宽断言）：

- `vmri_check.h`：版本漂移负样本由 `VMRI_BAD_VERSION3` 改为 **`VMRI_BAD_VERSION4`**（写入字节 4）；
  对 version 4 的期望是 v3-only 编号诊断；help 快照加了 `--profile` 两行并用 v3 的
  `--no-builtins` 文案（1249 B）。原 “version=3 应失败” 的期望是因为当时 v3 是保留版本，现已按
  v3 为唯一合法版本迁移，符合契约。
- `jci_check.h` / `test_jci_{info,validate,gc}.c`：`format: JADEERBC v3`、info counts 追加
  `builtin=0 hostclass=0`、crafted 合法镜像 version 3、drift 样本 4、v3-only 编号诊断。
- `hbi_check.h` / `test_hbi_{tool,smoke,gc,runner}.c`：version 断言→3，golden/格式文本→v3；
  drift 样本→4；v1 头负样本→编号诊断；`hbi_fixture_end` 的恒等式从“只算 registry”改为
  **`objects == reg_held + interned − overlap`**（overlap 只计 registry 槽位自身 name 与 intern
  表的指针重叠），仍然是一个紧等式（任何额外 GC 对象都会让它失败），不是放宽。
- 测试数量未减：5/5、5/5、4/4；t9 报告 `hbi runner OK (45 checks)`、`tool OK (45 checks)`、
  `smoke OK (13 checks)`、`gc exit 0`（evidence `hbi_*.out.txt`）。
- 另：我在 `build/v3-bridge/indep` 重跑 RN 的 `test_rnb_hash` / `test_rnb_dict` / `test_rnb_set` /
  `test_rnb_gc` → **4/4 passed**（0.24 s）。完整 RN 65/65 由 t9 evidence `ctest_indep_rn.log`
  记录（239.93 s），本轮未重跑（t9 未改 RN 源文件）。
- `docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md` §24.2 已记录该选择（option (a)，无
  errata 出组），并写明“未放宽断言、未删测试”。

**B2：闭合，无残留阻塞。**

---

## 4. B3（low，文档）— 闭合核实

修复后 `build/Release`（16:53 重建）实测：

- `jadeer-vm --help`：`--no-builtins  Run without host builtins; v3 images that …`（原 v2 → v3）；
- `jadeer-jbc --help`：`Inspect a Jadeer .jbc bytecode image (format v3 only). …`（原 “format v1 or v2”）；
- 版本串：`jadeer-vm 0.3.0`、`jadeer-jbc 0.3.0`、`jadeer 1.0.0\nVM 0.3.0`；
- 测试镜像已同步：`test_vm_runner.c:697` → `v3 images that`、`test_jbc_tool.c:1062` → `format v3 only`，
  以及 `jci_check.h`、`vmri_check.h` 内嵌 help（`vmri_check.h:177` 等）。
- 根 ctest 46/46 包含 `test_vm_runner` / `test_jbc_tool`，两套件在 t9 evidence 与其根 ctest 中通过
  （我复跑的 46/46 也覆盖）。
- 顺带黑盒：`jadeer-jbc validate build/selfhost/stage1.jbc` → `valid` exit 0；
  `jadeer-vm build/v3-bridge/seed-v2.jbc` → exit 3 + v3-only 编号诊断；
  `jadeer-jbc validate ...seed-v2.jbc` → exit 3 + 工具诊断。

**B3：闭合，无残留阻塞。**

---

## 5. t9 实际改动边界（mtime > 16:50 的源/测试/工具文件）

`runtime-native/src/{dict.c,set.c}`；`runtime-native/tools/{vm_runner.c,jbc_tool.c}`；
`runtime-native/tests/{test_vm_runner.c,test_jbc_tool.c}`；
`runtime-native/tests/jbc-tool-independent/{jci_check.h,test_jci_gc.c,test_jci_info.c,test_jci_validate.c}`；
`runtime-native/tests/vm-runner-independent/{vmri_check.h,test_vmri_load.c}`；
`runtime-native/tests/host-builtins-independent/{hbi_check.h,test_hbi_gc.c,test_hbi_runner.c,test_hbi_smoke.c,test_hbi_tool.c}`；
文档：契约 §24 + §22 订正、t4 报告订正、t9 报告、t9 evidence。
**没有**改：`runtime-native/include/`、`src/vm.c`、`src/gc.c`、`src/array.c`、`src/intern.c`、
`compiler/`、GC 阈值常量。与 t9 报告 §5 相符。

## 6. 关键门禁（本轮在修复后树上复跑）

| 项 | 结果 | 证据 |
|---|---|---|
| 根 ctest（全部 46 项，`build` Release） | **100% tests passed, 0 failed out of 46；251.32 s** | `ctest_round2_post_repair.log` |
| jbc-tool-independent | **5/5** | 本轮复跑（6.97 s） |
| vm-runner-independent | **5/5** | 本轮复跑（9.22 s） |
| host-builtins-independent | **4/4** | 本轮复跑（240.55 s） |
| RN 独立 dict/set/hash/gc 子集 | **4/4** | 本轮复跑（0.24 s） |
| 自举（修复后 `build/Release/jadeer-vm.exe`，seed `build/selfhost/stage1.jbc`） | exit 0；stage2=stage3 = 1,372,098 B / `0e0d659e…c0880`；`fixed_point TRUE` | `boot_round2_fixpoint.txt`、`boot_round2_full.log` |
| `J_GC_DEFAULT_MIN_THRESHOLD` / `J_ARRAY_INLINE_SLOTS` / `J_HOST_ABI_VERSION` | 98304 / 2 / 1（未动） | grep 当前头文件（t10_verification_notes.txt） |
| v3 接受 / v2 拒绝 | validate stage1 exit 0 valid；v2 seed → vm/jbc exit 3 + 规定诊断 | `t10_verification_notes.txt` |
| 3 轮 A/B + checksum | lru 3844→1781、sparse 2719→1469、wall −10.4%；11/11 checksum 一致 | `ab_round2_pre_post.txt`、`post_repair_single_run_stdout.txt` |

## 7. 维持 t7 裁决 / 对 t8 最终集成的遗留要求（不阻塞 t10）

1. **F2（GC-P-6 口径）**：t7 §4.1 的裁决维持有效——采 E-07 的指定固定-live 探针口径为正式门禁
   协议，`98,304` PASS、保留；若采“逐次 sweep 后 live”严格读法，98,304 与 53,000 都失败，
   §13.4 兜底为 53,000，本审核不采用该读法。**该口径原文、严格读法兜底、低存活尖峰（>100K live
   相位后的自适应阈值 2×last-live）既有残余与后续项，目前只在 t7 报告与 t9 报告引用中，
   尚未写入 GC 契约或最终集成文档**。→ **t8 最终集成报告（与/或契约 errata）必须逐字写清**。
   这是 t7 裁决的文档交付要求，不是 t9 的缺陷（t9 只负责 B1/B2/B3，且未动阈值）。
2. **C1**：保留 `J_ARRAY_INLINE_SLOTS=2` 默认（+32 B/Array、bytes +2.2–2.9% 的代价与
   `-DJ_ARRAY_INLINE_SLOTS=0` 回退方法要在 t8 报告写明）；本轮确认常量仍为 2。
3. **t7 非阻塞观察原样结转**（t9 未处理，属可后置项）：O1 `vm_restore` 的 fast-frame pending
   debug 断言未落地 / `J_FN_FF_MAY_SUSPEND` 未用（非缺陷）；O2 validator 注释仍写 0x4F..0xFF
   reserved；O3 `JVmProfileStats` 2 个 t2 尾字段需 errata 说明；O4 根测试 GC 计数口径改为
   interned-count 需注明；O7 工作树混有前批未提交改动（t8 提交分桶）；O8 `benchmark/_generated`
   与 docs-site 仍有 v2 生成物（runner 重编即可）。t8 最终报告应列出这些残余。
4. **文档小 nit（非阻塞）**：契约 §12.1 表格 D1 行、§12.2 的 “单遍” 原文仍在（冻结正文未改）；
   §22.1 t9 订正段与 §24.1 已声明它们作废。建议 t8 在 §12.1/§12.2 原句旁加一行 inline
   “（已作废，见 §24）” 指针，避免读者只读前文时被误导。
5. **跳过项照旧记录**：docs-site、LSP/VS Code、Rust cargo 全量、无关长套件、可选全量 ASan/UBSan、
   POSIX/WSL、全库 882 fixture（只做 145 分层）——本审核认可 t6/t7 的记录，**不声称覆盖**。
   本轮未重跑：完整 RN 65/65（引用 t9 evidence）、145 语义差分、黑盒格式 65/65、Collections
   全量 runner（引用 t9 evidence）。t9 未改这些路径对应代码（只改删除路径与测试期望/help 文本）。

---

## 8. 验收映射（t10）

| t10 验收 | 结果 | 依据 |
|---|---|---|
| 覆盖 v3 call-centric、CALL_METHOD/方法槽位/fast-slow frame、字符串/字典/Array、GC 调参、bootstrap/回归 | 覆盖：t7 已逐项审读并复跑；本轮复核 B1/B2/B3 与回归/固定点；未改的 v3/VM/GC 代码未动 | t7 报告 §2；本轮 §2–§6 |
| 允许跳过非必要 docs-site/LSP/VS Code 测试并记录；发现阻塞则给出可修复清单 | 跳过项记录见 §7.5；本轮未发现新的阻塞 findings | 本报告 §7.5、§9 |
| verdict=pass（review 需 pass 才 complete） | **pass**；t7 的 B1/B2/B3 全部关闭 | §2–§4 |

**本轮 findings：无（0 blocking）。**

---

## 9. 证据索引

`docs/jadeer-vm-v3-t10-review-evidence-2026-12-26/`：

| 文件 | 内容 |
|---|---|
| `ctest_round2_post_repair.log` | 修复后 `build` 根 ctest：46/46 passed，251.32 s |
| `ab_round2_pre_post.txt` | 本审核独立 3 轮交替 A/B（pre=t6 build，post=修复后 build）原始输出 |
| `post_repair_single_run_stdout.txt` | 修复后单次直跑 11 workload stdout（checksum 全部 = 基线） |
| `boot_round2_fixpoint.txt`、`boot_round2_full.log` | 修复后 VM 自举：fixed_point TRUE、stage2=stage3 SHA 0e0d…c0880 |
| `t10_verification_notes.txt` | 三旧独立套件与 RN 子集复跑结果、help/version 文本、v3/v2 行为、常量、mtime 改动清单 |

引用：`docs/JADEER_VM_V3_T9_REPAIR_REPORT_2026-12-26.md`、`docs/jadeer-vm-v3-t9-evidence-2026-12-26/`、
`runtime-native/VM_V3_FINAL_REVIEW_2026-12-26.md`（t7）、t6 报告与证据、契约 §24。
**本审核未修改任何生产源码**（只新增本报告与本证据目录）。
