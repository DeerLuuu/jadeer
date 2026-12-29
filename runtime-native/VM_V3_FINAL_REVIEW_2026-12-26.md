# Jadeer VM v3 最终代码审核报告（t7，attempt 2）

| 项 | 值 |
|---|---|
| 任务 | t7 — GLM-5.4 high 最终代码审核（VM v3 + 运行时表示 + GC） |
| 审核者 | deepseek-max（接力原 reviewer；GLM 席位停滞） |
| attempt / attempt_id | 2 / `a75142bf-0517-428d-8c48-a1f4ed69e466` |
| 被审对象 | `HEAD e02bfbc` + 工作树中 t1–t6 的未提交改动（最终树，2026-12-26 16:30 快照） |
| reviewedTaskId | t5（GC 调参）；覆盖 t3 / t4 / t5 / t6 的最终树 |
| 审核日期 | 2026-12-26 |
| 契约基准 | `docs/JADEER_VM_V3_CALL_CENTRIC_CONTRACT_2026-12-26.md`（FROZEN round 1 + §21–§23 后记） |

> # 结论：**needs_revision**
>
> t3 的 .jbc v3 call-centric、CALL_METHOD/CALL_SUPER、方法槽位、intern、fast/slow 帧、原地帧、
> ABI/固定点，以及 t4 的 u32 索引、A1、C1 与 t5 的阈值常量，**代码逐项对照契约未发现语义/ABI/
> bootstrap/GC 正确性缺陷**；确定性验证门（根 ctest 46/46、固定点三份同 SHA、validate、定向测试）
> 在本审核复跑中再次通过。
>
> 但有 **3 条 blocking findings**，因此不能给 pass：
> 1. **B1（high，性能）**：t4 的 D1 **单遍删除 + backward-shift** 是 t6 F1 的根因。
>    Collections `lru_cache` +约 115%、`sparse_set` +约 64% 相对 HEAD 的回退**由这段代码单独造成**；
>    我做了受控 A/B：仅把 `j_dict_remove`/`j_set_remove` 的删除路径换回原先的全表重建，
>    `lru_cache` 4047 → **1718 ms**、`sparse_set` 2797 → **1438 ms**、总墙钟 29,002 → **25,470 ms**，
>    u32 索引保留。必须修复（最小修法已验证）。
> 2. **B2（medium，验证门禁）**：契约 §19.1 保留的三个旧独立快照套件仍是
>    `jbc-tool-independent 2/5`、`vm-runner-independent 3/5`、`host-builtins-independent 0/4`。
>    失败是 pre-v3 期望文本/版本/计数快照，不是产品行为失败；但它们是 §19.1 的列出保留门禁，
>    未闭合。必须同步期望到 v3 并重跑至绿，或写入明确契约 errata 将其从门禁移除（二者其一）。
> 3. **B3（low，文档/契约）**：`jadeer-vm --help` 仍写 “v2 images …”、`jadeer-jbc --help` 仍写
>    “format v1 or v2”，与 v3-only 契约矛盾；工具文本与 `test_vm_runner.c`/`test_jbc_tool.c` 的
>    期望镜像需一并修。
>
> **裁决事项（不阻塞）**：
> - **F2（GC-P-6 口径）**：本审核**采用 E-07 的指定固定-live 探针口径**作为 GC-P-6 门禁的
>   正式测量协议 → `98,304` PASS，t5 的 `J_GC_DEFAULT_MIN_THRESHOLD=98304` **保留**。
>   若改采“逐次 collection 的 sweep 后 live”严格读法，98,304 与 53,000 **都失败**，§13.4 兜底
>   应为 53,000——本审核**不采用**该读法，理由与必须写入最终文档的措辞见 §4.1。
> - **C1**：保留 `J_ARRAY_INLINE_SLOTS=2` 默认（§4.2）。
> - **F3 / F4**：不作“接受遗留”处理，已并入 B2 / B3。

---

## 1. 审核范围、方法与已复跑证据

### 1.1 范围

按 t7 合同 in-scope：`runtime-native/src/`、`runtime-native/include/`、`runtime-native/tools/`、
`runtime-native/tests/`、`compiler/src/`、`compiler/fixtures/`、`docs/`；跳过（用户批准）：
docs-site、LSP / VS Code 独立套件、Rust `cargo test`、无关长套件。

**说明（工作树组成）**：`git status` 有 139 条非 build 改动，其中包含**早于本轮 VM v3 工作**的
未提交功能（例如 `jadeer.c` 的 `jadeer.json` 自动项目模式 `resolve_manifest_sema_root`，其契约
注记与 mtime 13:33 早于 t3；`build/t7-review` 以外的 `t6-runtime-foundations` 等旧构建目录）。
本次审核只针对 **t1 契约/t3/t4/t5/t6 声明的 VM v3 改动**（`git diff` 中与契约 §18 文件清单对应
的 hunk）；manifest 等既有未提交改动不在本次审核范围。t8 集成/提交时须保持这个边界。

### 1.2 审核方法

- 通读 t1 契约（FROZEN 正文 + §21–§23 后记）与 t3/t4/t5/t6 报告、t6 证据；
- 逐 hunk 读生产代码 diff：`vm.c`、`bc_format.c`、`lang_ops.c`、`class.c`、`string.c`、
  `value_hash.c`、`intern.c`（新）、`array.c`、`dict.c`、`set.c`、`gc.c`、`runtime_internal.h`、
  `jadeer_rt.h`、`tools/{vm_runner,jbc_tool,jadeer}.c`、`compiler/src/bytecode/emitter.jde`，
  以及相关测试与契约后记；
- 复跑（不是引用旧日志，2026-12-26 16:30–16:50，fresh t6 构建 `build/t6-verify/current`）：
  - 8 个定向二进制直接运行全部 exit 0：`test_vm_v3_call` / `test_vm_profile` / `test_collections` /
    `test_bytecode_format` / `test_gc_auto` / `test_exceptions` / `test_suspend` / `test_tasks`；
  - **根 ctest 46/46 passed，0 failed，239.00 s**（复跑日志
    `docs/jadeer-vm-v3-t7-review-evidence-2026-12-26/ctest_t7_confirm.log`）；
  - 固定点三份 SHA-256 均为 `0E0D659E…C0880`、1,372,098 B（含 t6 boot 的 stage2/3）；
    `jadeer-jbc validate build/selfhost/stage1.jbc` → exit 0 `valid`；
  - `--help` 文本抽查（确认 B3）；
  - **F1 根因实验**：复制 `runtime-native` 到 `build/t7-review/src-d1`，只替换 `dict.c`/`set.c`
    的删除块为 `dict_rebuild_index(d)` / `set_rebuild_index(set)`（u32 索引保留），
    仅构建 `jadeer-vm`；在同一 Collections 镜像（SHA
    `109F99078C679D691003D6358EDEE6EF14F97CA71647C6107DDB369210753A5E`）上
    与最终 `jadeer-vm` 做 3 轮交替 A/B；变体还跑了 `test_collections.exe`（exit 0）。见 §3.1。
- 未在本审核中重复的 t6 项目（引用 t6 报告 §12 证据）：RN-A..RN-J 65/65、自举三级固定点全流程、
  145 fixture 语义差分、黑盒格式 65/65（t6 已独立做）、全量 Collections runner 四臂。我复跑了
  与结论最相关的确定性门（46/46、定向测试、SHA/validate）与 F1 实验。

### 1.3 跳过项（用户许可，t6 §11 已记录，审核认可）

docs-site；LSP；VS Code；Rust `cargo test` 全量；`test-jadeer-t5-independent.ps1`、
unicode-resource、project-commands、`test-jadeer-cli.ps1` 全量；可选全量 ASan/UBSan 长跑；
POSIX/WSL 构建；全库 882 fixture 逐差（只做 145 分层）；无关游戏/库文档探针。
**不声称覆盖**以上项目。t6 已做、本审核未重跑的：RN 65/65、语义差分 143 same / 0 diff /
2 compile_skip、格式 65/65、bootstrap 全流程、inline0 8/8。

---

## 2. 契约符合性逐项结论（代码审读 + 复跑）

下表“通过”指**实现对照 t1 契约未发现问题**（除单列的 B1/B2/B3）。

| 契约项（t1） | 审读结论 | 依据（文件/行号为当前树） |
|---|---|---|
| `.jbc` v3 唯一读/恒写 v3（§4，D-01，INV-12） | 通过 | `bc_format.c:2080-2088` 版本门只接受 3；`:963-970` 写 `J_BC_FORMAT_VERSION_3`；tag 集为 v2 集 0x00..0x0D；`JOp` 追加 0x4F/0x50；0x51.. 经 validator `default` 拒绝 |
| 版本门诊断（§4.4）、工具版本 0.3.0、CLI stage1 预检 | 通过（文本见 B3 例外） | `jbc_tool.c` `diag_version_number`+exit 3；`vm_runner.c` `report_load_failure` v3-only 文本；`jadeer.c` `stage1_header_is_v3`（只对 magic 命中且 version≠3 的已读文件报错，读失败交 VM）；`--version` 串符合 t3 §21.2 澄清；v1/v2→BAD_VERSION 由 t6 黑盒 65/65 与 `test_vm_v3_call` 覆盖 |
| 指令编码 `argc:8<<16\|name_ci:16`、D-07 回退（§5.2，R-05） | 通过 | `emitter.jde` `emit_call_method_v3`/`_zero`/`_local1`、`emit_ext_call` 的 `ext_fast`/`init_fast` 判定（`argc<=255 && name_ci<=65535`，否则在实参前发 `LOAD_METHOD/LOAD_SUPER`）；ext 路径 pending kind/ci 保存在**局部变量**，实参求值中的嵌套调用不会覆盖；spread 仍 `LOAD_METHOD+LOAD_TUPLE` 不变 |
| validator V1'/V3'（§5.4） | 通过 | `vm.c:372-381` V3'（name_ci<const_count 且常量 STRING）；`default`（`:412-417`）拒绝所有未列入 opcode；`bc_format.c:1694-1706` `bc_check_code` 镜像（nci 界 + 引用的常量记录是 STRING） |
| CALL_METHOD / CALL_SUPER 执行（§6.1，§5.3，INV-02/03/04/08） | 通过 | `vm.c:2047-2128`：操作数/常量校验→recv 必为 OBJ_OBJECT→METHOD 用 recv 类 / SUPER 用 `cur->super_target`（未设→BAD_STATE）→`j_class_resolve_method`（未命中→NOT_FOUND）→BYTECODE_FN 走 `vm_enter_frame`，NATIVE 不注入 receiver（`j_function_call(fn,args,argc)`），非法→BAD_TAG；THROWN 走 `vm_start_dispatch`；单指令单元，异常覆盖 `ip-1` 语义不变 |
| 原地 `vm_enter_frame`（§6.2，§10，INV-05/06） | 通过 | `vm.c:1550-1643`：validated→arity→depth→slot→work_len 校验；`vm_stack_reserve(work_len)` 后所有指针经 `vm->stack` 重取；`prefix_n==1 && argc>0` 时 `memmove(stack+fb+2, stack+fb+1, argc)` 再写 `[fb]=callee、[fb+1]=prefix`；`[arity, local_count)` 清 NULL；变长在有 `stack_len` 已覆盖全部操作数并 sync 之后才 `j_tuple_new`，尾元从栈上取；fast 路径无分配/无 root push（闭包在 dispatch 保留一次 root push，契约允许）；`arg_shifts`/`variadic_packs` 计数 |
| 方法槽位哈希索引（§7，INV-11） | 通过 | `lang_ops.c:79-140` `j_class_set_method_table`：intern 后 `cap=next_pow2(max(2,2*count))`、`idx[slot]=i+1`、`mix=h^(h>>32)`；`j_class_resolve_method`（`:237-284`）沿 base 链逐类探测、指针命中计 `intern_hits`、按内容回退、`method_lookup_misses` 落空；`j_class_find_method` 改走 resolve；`method_index` 计入 `gc_payload_estimate` 并在 `gc_destroy_payload` free；`j_class_new` 初始化 NULL/0 |
| 名字 intern + 字符串哈希缓存（§8，INV-10） | 通过 | `intern.c` 开放寻址表（load≤0.5、grow、`j_intern_release`）；`gc.c:522-533` intern 表全部槽作为 GC 根；`j_rt_free` 释放表；`string.c:15-40` `j_string_hash` 与旧 `j_value_hash` JV_STRING 公式逐字一致（FNV-1a64 over LE u64 len ++ bytes），`value_hash.c:184-190` 改为调用；两个创建 JString 的地方（`j_string_new`、`j_string_concat`）都置 `hash=false`；`bc_format.c:2355 / 2426-2455 / 2637` intern 函数名/模块名/0x4F 0x50 0x42 0x43 0x3F 的名字常量；类名/字段名/方法名/static/trait/全局名经 `j_class_new`/setters/`j_vm_module_add_global` intern；运行期路径（grep）+ 审读未见 `j_intern_string` 调用 |
| 物化点清单（§9，INV-13） | 通过 | `j_lang_bound_method_new` 只加计数；`LOAD_METHOD/LOAD_SUPER/BIND_METHOD` 原样；`CALL_METHOD` 直调不物化；`lower_bound` 等不变 |
| fast/slow 帧（§11，INV-07） | 通过（R-02 断言缺失见 §5 O1） | `vm.c:461-464` validator 里按 `ex_count>0||variadic` 设 `J_FN_FF_SLOW`、扫 AWAIT/YIELD 设 `MAY_SUSPEND`；`:1634-1640` 仅 slow 在压栈时写 pending 并计 `frames_slow_pushed`；`:963-969`、`:1075-1081` 弹帧复位（另有既有 `vm_act_clear_frame` 也为每帧清 pending）；`vm_reset_run` 清全表；`vm_restore` 不新增断言（见 O1，非缺陷）；快照结构未改 |
| 参数去 malloc / 帧根同步（§10） | 通过 | 旧 `vm_bind_bytecode_frame` 与 `list` malloc/free 已删除；`vm_frame_roots_sync` 直接写 `s->buffers[handle-1].count`（与 `vm_root_buffer_set` 语义同，t2 的 profile 计数无关） |
| A1 pop 清槽（§12.3） | 通过 | `vm.c:2155-2171` `JO_ARRAY_POP` 与 `array.c:127-138` `j_array_pop` 都清 `JV_NULL`；新增 2 个 GC/字节码钉子测试 |
| D1 u32 索引语义（§12.2，INV-14） | 语义通过；**性能不通过 → B1** | 类型替换、`J_INDEX_EMPTY=UINT32_MAX`、index_cap≤2^31 的 `j_rt_oom`、`gc_payload_estimate` 改 4B、查找先比缓存 hash、remove 的 memmove 稠密序、backward-shift 修复**正确性**（3-collider 与 6000 步 String 模型测试过）均正确；但删除路径实测比旧重建慢（§3.1） |
| C1 内联 Array（§12.4 条件项） | 通过（保留 default=2，见 §4.2） | `runtime_internal.h` `J_ARRAY_INLINE_SLOTS=2`、`JArray` 80 B、`array_grow_one`（离开内联时 malloc 4 槽再翻倍）、`gc_destroy_payload` 仅非内联才 free、`gc_payload_estimate` 内联返回 0；clone/slice/snapshot 仍堆；`-DJ_ARRAY_INLINE_SLOTS=0` 回退 t6 已验 8/8 + checksum 全对齐 |
| GC profiling 字段/时钟（§13.1–13.2） | 通过 | `JGcStats` 尾部 append 9 字段；`j_time_monotonic_us`（platform.c QPC/CLOCK_MONOTONIC）；`JVmProfileStats` 常驻计数 + `J_PROFILE_INST` 每指令开关（默认 ON，vm_exec 外层折入）；`VM-PROFILE` 行字段顺序同结构体；`--profile`/env 触发；`JState` 尾部追加（sizeof(JVm) 不动） |
| GC 调参（§13.4） | 形式通过（F2 口径决定，见 §4.1） | 仅 `jadeer_rt.h` 常量 53000→98304 + 注释；B_min 未评估（字节触发 0%）；GF/停车公式未动；候选矩阵 50/31/38/20、peak WS 0.976/1.149/1.270 被 t5/t6 复现；refs 计数与 GC-P-7 通过 |
| ABI/布局（§15，INV-16） | 通过 | `J_HOST_ABI_VERSION==1`、148/9/157 未变（根 ctest/RN 断言）；`JClass` 176、`JString` 72、`JBytecodeFunction` 152（frame_flags@89）、`JArray` 80（C1）、JDict/JSet 64 不变；`JVm` 240、`JVmFrame` 24 不变；sizeof 断言已逐文件更新 |
| bridge/bootstrap/固定点（§14.3） | 通过（引用 t3/t6 实跑 + 本次 SHA/validate） | stage1=stage2=stage3 `0E0D659E…C0880` / 1,372,098 B；t6 自举脚本 `fixed_point TRUE`；三份 validate exit 0；bridge 旧 v2 seed 记录保留；`selfhost-bootstrap.ps1` 增 `-BridgeVm/-BridgeSeed` 与头断言（t3 §21.3） |
| 测试与回归 | 通过 | 本次复跑 8 定向 exit 0、ctest 46/46（239.00 s）；t6 RN 65/65、语义差分 0 diff、格式 65/65、Collections 11/11 checksum 一致 |
| 明确不做项（§0） | 通过 | 未见 i64/BigInt 语义改动、未见 JIT/native builtins/额外 Host、未见 per-call-site IC、未见 superinstruction/重编码、未见值模型 v2/分代/移动/TypedArray；`compiler/src` 只动 `emitter.jde` |

### 2.1 审读中确认不是缺陷的点（供复核者参考）

- `vm_enter_frame` 的 `work_len` 在 `local_count ≥ arity` 时等于 `new_len`（冗余但无害）；`prefix_n==1 && argc==0` 时不 memmove，只写 `[fb]=callee、[fb+1]=prefix`。
- 变长 + 方法：先 `memmove` 得 `[recv][arg…]` 作逻辑参数列，`fixed=arity-1`，尾元从 `stack[fb+1+fixed]` 打包；与 HEAD 的 `list=prefix+suffix` 等价；`stack_len` 在 `j_tuple_new` 前已被抬到覆盖所有操作数并 sync（GC 安全）。
- `CALL_METHOD` 的参数个数校验（`m==arity` 或变长 `m≥arity-1`）沿用 HEAD 的 `vm_bind_bytecode_frame` 语义（含 receiver），不是新引入的 off-by-one。
- `j_class_resolve_method` 的探测序列与插入序列一致（同 `mix(h)` + 同一 mask）；重复方法名时返回最小下标（与 HEAD 线性扫描一致）。
- intern 表在 GC 中是**全槽**扫描作为根，不依赖 `len` 或连续性；`j_intern_string` 只 malloc 表、不分配 GC 对象，调用者无需额外 root。
- `j_string_hash` 不分配不触发 GC；`j_value_hash` 对 NULL 指针的先验判断保留（`v.as.ptr==NULL → false`）。
- `j_class_new` 的字段名/类名 intern 发生在 `gc_alloc_object` 之前（只 malloc 表，不会 GC），对象分配后才把 interned 指针赋给 cls；合法。
- 快照 `vm_restore` 的 pending 数组整体转移，fast/slow 分类是「压栈时是否写 pending」的**成本**优化，不影响快照内容与恢复断言。

---

## 3. 阻塞 findings（必须修复）

### B1 [high · 性能 · 根因已定位] D1 单遍删除 + backward-shift 比 HEAD 的整表重建慢，造成 Collections `lru_cache` +115% / `sparse_set` +64%

| 项 | 内容 |
|---|---|
| 文件 | `runtime-native/src/dict.c` `j_dict_remove`（定义 :214；新删除块 :235–:279，首个主扫描循环 :249，backward-shift :261–:278）；`runtime-native/src/set.c` `j_set_remove`（定义 :175；新删除块 :195–:232） |
| 复现 | 见下 §3.1 命令；对照 t6 报告 §7.4 / §12 的 `bench-*.log`、`ab-summary.tsv` 与 `docs/jadeer-vm-v3-t6-verification-2026-12-26/` 的逐 workload 表；原 reviewer（attempt 1）的 `build/t7-review/ab_repro.txt` 同样 1906→3922（lru）/1719→2750（sparse） |
| 现象 | Collections（同一 v3 镜像 `109F9907…`）相对 fresh HEAD 构建：`lru_cache` 1876→4032 ms（**+115.0%**）、`sparse_set` 1704→2798 ms（**+64.2%**）（t6 4 轮交替 A/B）；runner 3-run 中位同向（1828→3922 / 1672→2734）。不是 C1（inline0 臂同样慢）、不是 t5 阈值（同二进制 `JADEER_GC_THRESHOLD=53000` 臂同样慢）、不是 t3（t3 记录 1891/1562，镜像 SHA 与当前一致） |
| 根因 | **t4 D1 的 remove 实现本身**。原 rebuild 是「向量化友好地清全表 + 对每个 entry 顺序重探」；新实现每个被删元素做 `index_cap` 次**数据相关分支**（`e==EMPTY` / `e==idx` / `e>idx`）的扫描 + backward-shift 循环，在 lru/sparse 这类「表大、删除频繁」的 workload 上实测显著更慢。u32 索引与 D1 其余改动无责（变体保留 u32 后即恢复） |
| 受控实验（本审核） | `build/t7-review/src-d1` 只把上述两处删除块换回 `dict_rebuild_index(d)`/`set_rebuild_index(set)`（其余逐文件相同，u32 索引保留），构建 `jadeer-vm`，与最终 VM 在同一镜像上 **3 轮交替 A/B**：`lru_cache` 4047→**1718** ms；`sparse_set` 2797→**1438** ms；**总墙钟中位 29,002→25,470 ms（−12.2%）**；其余 9 个 workload 同量级（无回归）。变体 `test_collections.exe` exit 0（含 `test_dict_delete_chain_colliders`、`test_dict_string_key_model`） |
| 必须修复项 | 1) 在 `j_dict_remove`/`j_set_remove` 的 `d->len--` 之后，**恢复调用 `dict_rebuild_index(d)`/`set_rebuild_index(set)`**（已验证：保留 u32 索引、`J_INDEX_EMPTY`、稠密插入序、backward-shift 的桶布局断言仍通过）；或改成实测**不慢于**旧重建的算法（须以本 A/B 复测为证）。**不得**只把 `==idx` 置空（会截断探测链）。2) 保留 u32 索引（无需回退整个 D1）。3) 同步订正 §22/ D1 报告中“单遍/不重哈希是收益”的表述（改为实测结论；t4 报告 §2.2 的复杂度论述不成立）。4) 重跑 `test_collections`、`test_vm_v3_call`、`test_gc_auto`、根 ctest、Collections runner（11/11 checksum）与至少 `lru_cache`/`sparse_set` 的直跑 A/B，证明回到 ≤2.0 s / ≤1.6 s 量级（或相对 HEAD 不超过小数个百分点） |
| 修复后验收 | `lru_cache`、`sparse_set` 相对 HEAD 不再 > 约 +5%；总墙钟保持当前或更好（我的变体显示还能再快约 12%）；checksum/固定点不变 |

#### 3.1 B1 复现命令（本审核实际执行）

```powershell
# 实验副本：只改 dict.c / set.c 的两处删除块（build/t7-review/make_variant.py 生成）
# src-d1 = runtime-native 的 src/include/tools/tests/CMakeLists.txt 副本（另补 tests/../tests/test_jadeer_project_commands.c）
python build\t7-review\make_variant.py build\t7-review\src-d1
$cmake = 'Z:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake -S build\t7-review\src-d1 -B build\t7-review\build-d1 -G "Visual Studio 17 2022" -A x64
& $cmake --build build\t7-review\build-d1 --config Release --target jadeer-vm --parallel 8
python build\t7-review\ab_quick.py `
  "cur=build\t6-verify\current\Release\jadeer-vm.exe,build\t6-verify\coll-current\collections\benchmarks\out\collections_bench.jbc" `
  "d1old=build\t7-review\build-d1\Release\jadeer-vm.exe,build\t6-verify\coll-current\collections\benchmarks\out\collections_bench.jbc" `
  --runs 3
```

证据：`docs/jadeer-vm-v3-t7-review-evidence-2026-12-26/ab_current_vs_d1_rebuild.txt`、
`experiment_only_delete_revert.diff`、`experiment_summary.txt`。

**定级理由**：这不是“用总墙钟更优换来的可接受取舍”——修好删除路径后总墙钟还能再快约 12%，
说明当前树白丢了 3.5 s；且回退集中在 Collections 的纯字典删除热点，正是本轮“运行时表示优化”
的目标负载。按合同“阻塞 findings 必须附文件/复现/必须修复项”，列为 high / blocking。

---

### B2 [medium · 验证门禁] 契约 §19.1 列为保留门禁的三个旧独立快照套件仍红：2/5、3/5、0/4

| 项 | 内容 |
|---|---|
| 契约 | t1 §19.1 G-A/G-B：保留「根 ctest 全部 + `tests/independent` 65 + `suite-vm-runner-independent`/`suite-jbc-tool-independent`/`suite-host-builtins-independent`」；§19.2 的跳过清单**不含**这三个套件 |
| 现状（t6 复跑；本审核读其日志确认失败均为快照期望） | `jbc-tool-independent` **2/5**：`test_jci_info`（990B v1 文本 vs 1012B v3）、`test_jci_validate`、`test_jci_gc` 期待旧 v1 可验证文本；`vm-runner-independent` **3/5**：`test_vmri_cli` 的 help 快照 1105B（`--profile` 前）vs 1249B、`test_vmri_load` 的“版本漂移”样本仍把 version=3 当作坏版本（v3 现在是合法版本，必须改成 version=4 等）；`host-builtins-independent` **0/4**：`test_hbi_tool` 期待 `h.version==1`、`test_hbi_smoke` 期待 `==2`、`test_hbi_gc` 期待头字节 version==2、`test_hbi_runner` 的精确 GC 计数未计入 interned 名字（`hbi_check.h:808`） |
| 性质 | **不是产品行为失败**——失败全是 pre-v3/v1/v2/旧 help 文本/旧 GC 计数快照；根 ctest 46/46、RN 65/65 通过。t3/t6 已如实记录但未修 |
| 必须修复项（二选一） | **(a) 推荐**：同步这三个套件到 v3 期望并重跑至全绿：`runtime-native/tests/jbc-tool-independent/{jci_check.h,test_jci_info.c,test_jci_validate.c,test_jci_gc.c,…}`、`runtime-native/tests/vm-runner-independent/{vmri_check.h,test_vmri_cli.c,test_vmri_load.c,…}`、`runtime-native/tests/host-builtins-independent/{hbi_check.h,test_hbi_tool.c,test_hbi_smoke.c,test_hbi_gc.c,test_hbi_runner.c}`（版本断言→3、v3-only 诊断/help 字节、version-drift 样本改用 4、GC 计数使用 interned 名字口径）。**不得用放宽断言掩盖真实失败**。**(b)** 若团队决定不再把它们作为门禁：在契约 §19.1 写入**明确的 errata**（谁决定/理由/残余风险/替代覆盖），并让 t8 最终报告引用它。二者完成其一即闭合 |
| 敏感性 | 这些套件不在根 ctest 里（独立 CMake 工程），所以 46/46 不会暴露它们；最终验收若声称“§19.1 保留项全过”会不实 |

**残余风险（若不修）**：永久红的独立套件会掩盖以后真实回归，并给“门禁全绿”的声明留下漏洞。

---

### B3 [low · 文档/契约一致性] `--help` 仍写 v1/v2

| 项 | 内容 |
|---|---|
| 位置 | `runtime-native/tools/vm_runner.c:45`：`"  --no-builtins                Run without host builtins; v2 images that\n"`；`runtime-native/tools/jbc_tool.c:130`：`"Inspect a Jadeer .jbc bytecode image (format v1 or v2). The tool never\n"` |
| 复现 | `build\t6-verify\current\Release\jadeer-vm.exe --help` / `jadeer-jbc.exe --help`（本审核已执行，输出如上） |
| 必须修复项 | 改为 v3 表述（如 “v3 images that reference builtins …” / “format v3”/“JADEERBC v3 only”），并同步镜像：`runtime-native/tests/test_vm_runner.c:697` 的 `k_expected_help` 与 `runtime-native/tests/test_jbc_tool.c:1062`；任何字节长度断言随重量；跑 `test_vm_runner`、`test_jbc_tool` 至绿。不能只改工具不改测试（或反之） |

**定级**：纯文本/契约一致性，无功能影响；与 B1/B2 同一次 repair 顺手修即可。

---

## 4. 需要 t7 落笔裁决的事项

### 4.1 F2 — GC-P-6 的 “live” 口径与 98,304 的去留

**裁决：采用 E-07 的“指定基准（固定-live 探针）”口径作为 GC-P-6 门禁的正式测量协议；
`J_GC_DEFAULT_MIN_THRESHOLD = 98304` 保留（t5 不改）。**

理由（逐条对应契约文字）：

1. t1 §13.3 明说 GC-P-6 是「沿用 JADEER_AUTO_GC_CONTRACT **现行 errata**」；E-07 修订后的
   GC-P-6 由三层组成：“**指定基准 w_*（存活 19–39 对象）真值 ≤20 ms（硬门）**；存活 ≤50K
   对象 ≤20 ms；存活 50K–100K 对象 ≤30 ms；>100K 为信息项（w_retained 62K–246K 存活：31–110 ms）”。
   它的测量形式是既有 `probe_pause_qpc` / w_* 的**固定 live 基准**：t5 的 3-rep 为
   6.17 / (8.64,43.96 outlier 见下) / 10.42 / 10.95 ms；t6 的独立 3-rep 为
   19.49 / 32.75(outlier) / 8.28（53,000）与 **5.21 / 5.00 / 6.45（98,304）**。
   两套独立重复下 98,304 的指定基准形态 PASS（≤20 ms）。
2. E-07 括号里的“w_retained 62K–246K 存活”把**档位对应 workload 的持有存活集**（固定 live
   基准的 live 参数），不是「某一次 collection sweep 之后的 survivors」。
3. Collections 逐次 trace 的尖峰（98,304：82.0 / 103.3 ms，该次 sweep 后 live=1,157；
   53,000：86.1 / 89.2 ms，live=1,687）发生在 **>100K live 相位之后**：前一次 collection 的
   live 是 136,564 / 160,356，冻结的 GC-B-6 自适应阈值把它设为 2×last-live = 273,128 / 320,712，
   下一次 sweep 约 27–32 万死对象 → 暂停 82–103 ms。这是**冻结的 GF=2.0 自适应阈值的既有性质**
   （§13.4 明确 GF 固定 2.0、T_min 候选无法改变它），**53,000 基线同样复现且量级相同**；
   t2 Phase 0 基线也记录过 Collections 越过固定 live 档（t5/t6 报告 §5.3/§8.4 有原始 trace）。
   它不是 T_min 候选引入的，也不是 T_min 能消除的。
4. 因此本审核**不采用**「逐次 collection 的 sweep 后 live」严格读法；但把该读法的后果写明：
   若采用严格读法，98,304（live 1,157 ≤50K 却 82–103 ms）与 53,000（live 1,687 却 86–89 ms）
   **都失败**，按 §13.4 第 3 条「53,000 以上无一通过，保持 53,000」的兜底应为 **53,000**，
   不能保留 98,304。

**必须在最终文档（t8 报告和/或契约 errata 一节）写入的措辞**（建议原文照录）：

> GC-P-6 的 “live” 按 t1 §13.3 所引 E-07 的**指定基准测量协议**解释：固定 live 探针
> （`probe_pause_qpc`，w_* 形态）的真值 ≤20 ms 为硬门；按此口径 `T_min=98,304` PASS（t5 3-rep
> max 10.42 ms；t6 独立 3-rep max 6.45 ms），是候选矩阵中通过全部门禁的最大者，保留。
> Collections 逐次 trace 中有一次低存活尖峰（98,304：82.0–103.3 ms；53,000：86.1–89.2 ms），
> 它由 >100K 存活相位之后的冻结自适应阈值（2×last-live）决定，**在 53,000 基线同样存在**，
> 是既有残余观察，不归因于本次调参。若改采“逐次 sweep 后 live ≤50K 要求 ≤20 ms”的严格读法，
> 则所有候选（含 53,000）都不通过，§13.4 兜底应为保持 53,000；本审核不采用该读法。

**并要求登记为后续项（非阻塞）**：高存活相位后的低存活暂停尖峰（adaptive threshold 2×last-live
在 live 骤降后的滞后）——本轮 GF 冻结、只允许改 T_min，故不在本轮修；建议在 GC 契约风险表
显式记录，作为未来 GC 策略/GF 议题的输入。

**关于 QPC 离群**：t6 扩展重复显示 98,304 10 次中 1 次 35.24 ms、53,000 3-rep 中有 32.75 ms、
65,536 一次 43.96 ms，且不可复现（探针把整段分配调用的 wall 计入 → OS 抢占会进 max）。
本审核视其为环境噪声：门禁按 t5/t6 的正式 3-rep（max ≤20 ms）与 E-05 的中位精神判定；
最终报告应保留全部原值并注明噪声，不应只报最好一次。除该噪声外，无其它候选通过问题。

### 4.2 C1 — 保留 `J_ARRAY_INLINE_SLOTS=2` 默认

**裁决：保留默认 2。不改回 0。**

- 进入条件满足：inline=0 构建下 `allocated_by_kind[OBJ_ARRAY]` 占 Collections 11.06% 对象 /
  自举 10.35%（≥5% 门）；items-buffer malloc 调用约 120 万次（t4 §4.1/t5）。
- 收益：小数组微基准 −12.1% / −20.5%；`grow-to-64` −5.4%（噪声内）；Collections 顺序平衡
  8 对 +0.32%（noise）、自举 +1.60%（noise）→ **大 workload 中性**；t6 的 inline0 臂与
  inline2 的 `lru_cache`（3937 vs 3922）、`sparse_set`（2735 vs 2734）几乎相同
  → C1 与 F1 无关（B1 已把 F1 归到删除路径）。
- 代价：`sizeof(JArray)` 48→80（每对象 +32 B），`bytes_allocated` +2.21%（Collections
  579,822,919→592,623,991）/ +2.90%（自举），**GC 对象数、collections、checksum、固定点 SHA
  不变**；内联在对象体内，GC 不移动，指针稳定。
- 回退：`-DJ_ARRAY_INLINE_SLOTS=0` 一个宏；t6 已验 fresh 构建 exit 0、8/8 定向测试通过、
  Collections checksum 11/11 对齐。
- 要求：t8 最终报告写明「每 Array +32 B 堆对象大小、bytes_allocated +2.2–2.9%」的代价和回退
  方法；若未来内存敏感场景可改回 0，但当前证据支持默认 2。

### 4.3 F3 / F4（旧快照套件、help 文案）— 未“接受遗留”，转为 B2 / B3 必须修复项

三者都是可机械修复、不值得冒「门禁不绿/文档与契约矛盾」的残余风险；详见 §3 的 B2 / B3。
若 team 决定不把它们纳入最终验收，则必须走契约 errata 并写明理由（B2 的 (b) 路径）。
注意：这些并非功能失败，修复时不要动生产行为，只同步期望文本/版本/计数。

---

## 5. 非阻塞观察（low / 建议，不要求本轮修）

| ID | 观察 | 建议 |
|---|---|---|
| O1 | 契约 R-02 建议的「`vm_restore` 增加 debug 断言：fast 帧的 pending_ex/pending_ret 必须为 NULL」**没有**落地（`vm_restore` 仅做原有结构断言）；`J_FN_FF_MAY_SUSPEND` 计算后在 vm.c 中无任何使用点 | 非缺陷：所有弹栈路径（`vm_complete_return`、`vm_walk`）与既有 `vm_act_clear_frame` 都清 pending；快照数组整体转移。可作为后续收紧断言/诊断元数据的工作项 |
| O2 | `vm.c:413-415` validator default 分支的注释仍写 “0x00..0x4E（0x4F..0xFF reserved）”（代码实际正确：0x4F/0x50 有 case，其余 default 拒绝） | 顺手更新注释为 0x00..0x50 / 0x51..0xFF 保留 |
| O3 | `JVmProfileStats` 在契约 §13.2 列出的字段之外，末尾多了 t2 Phase 0 的 `frame_bind_mallocs`、`frame_bind_malloc_bytes` 两个只读基线计数（现在恒 0）；`JGcStats` 同样在 t2 时 append 了契约 §13.1 的 9 字段 | 属 append-only 的 Phase 0 追加，未破坏冻结布局；建议在契约 errata 注明这两尾字段来自 t2 |
| O4 | 根/独立测试大量把 `j_gc_object_count(s)==0` 改成 `==jadeer_v3_interned_count(s)`（intern 名字是 GC 根） | 可接受：仍断言非 intern 对象全回收（A1 的 2→1 等），不是放宽到任意泄漏；但“恰好 0”类泄漏断言变弱了一点，最终报告可注明 |
| O5 | `test_jadeer_cli_integration` 对并发 TEMP 中 `jadeer-*` 目录敏感（t6 首轮 2 个假失败，隔离后 262 checks 通过）；`test_rnj_gc` 在共享 IO 忙时 227–325 s | CI 串行/隔离 TEMP；非产品缺陷 |
| O6 | runner wall 噪声大（同臂 3 次可差 >5 s；自举/参考计数为确定性，墙钟仅方向参考） | 性能结论引用交替 A/B + 确定性计数；我的 B1 A/B 也是交替 3 轮 |
| O7 | 工作树含本轮无关的既有未提交改动（`jadeer.json` 自动项目模式、std.* 等前批工作），未提交、混在 139 条 status 里 | t8 提交时按来源分桶（VM v3 单独成组，manifest 等另列）；不要把它们写进 VM v3 的 changedPaths |
| O8 | `benchmark/_generated/*.jbc` 与 `docs-site/.run/**` 下仍有 301 个 v2 镜像（均为 gitignore/生成物；runner 会重编）；`docs-site` 在跳过范围 | t8 若更新 benchmark 说明，注明需用 v3 重新生成；无需在仓库内“保留可运行 v2 样本”（违反 v3-only 策略） |
| O9 | 历史 `jadeer-jbc/jadeer-vm --help` 的期望镜像在 `test_vm_runner.c` / `test_jbc_tool.c`；RN 的 `vmri_check.h` 内部也内嵌旧 help | B3 修复时一起搜 `v1 or v2`/`v2 images` 全部替换（含独立套件） |
| O10 | 验证性脚本/证据（`scripts/verify-jadeer-t6-*.py`、54 文件 t6 证据、t5 evidence）为 t6 交付物，非生产代码；README/契约索引已列 | 保持；t8 报告索引 |

---

## 6. 对 t8 集成与最终提交的要求/建议

1. **先做 repair（B1/B2/B3）再集成**：B1 是生产代码修复（dict.c/set.c 删除路径）；B2/B3 是
   测试快照与 help 文本。修复后重跑：根 ctest、RN 65/65、三个旧独立套件（B2 要求至绿）、
   固定点自举（stage1=2=3 + validate）、Collections runner 11/11 checksum + 至少
   `lru_cache`/`sparse_set` 直跑 A/B、以及 `test_vm_runner`/`test_jbc_tool`。
2. **把 F2 的口径与严格读法兜底写进最终文档**（§4.1 的引用措辞），把低存活尖峰登记为既有残余；
   **保留 98304、保留 inline=2**。
3. **契约/报告订正**：t1 §22 的 D1 “单遍删除”实现说明（若 B1 按最小修法回退，应改成“实测
   backward-shift 单遍在删除密集负载上比整表重建慢，已恢复重建” + 实测数字）；t4 报告 §2.2
   的复杂度论述同样订正；`JADEER_VM_V3_T4_REPRESENTATION_REPORT`、contract §22/§23 后记补注。
4. **最终集成报告**须含：修复后的性能对比（对 HEAD 与对修复前）、checksum、固定点 SHA、
   GC 计数/暂停、测试清单与跳过项（docs-site/LSP/VS Code/无关长套件/ASan 全量/POSIX）、
   残余风险（低存活尖峰、未做全量 ASan、无 POSIX 复跑、旧独立套件修复情况）。
5. 不要自动 commit/push；提交时边界见 O7。

---

## 7. t7 合同验收映射

| 合同验收 | 本审核结果 | 证据 |
|---|---|---|
| verdict=pass 或 needs_revision；阻塞 findings 附文件/复现/必须修复项 | **needs_revision**；B1/B2/B3 各附文件、复现、必须修复项（§3） | 本报告 §3；`ab_current_vs_d1_rebuild.txt`；`targeted_checks.txt`；t6 报告 §3.4/§7/§8 |
| 覆盖 v3 call-centric、CALL_METHOD/方法槽位/fast-slow frame、字符串/字典/Array、GC 调参、bootstrap/回归 | 覆盖（§2 逐项 + §4 裁决） | 本报告 §2/§4；复跑 ctest 46/46、8 定向 exit 0、SHA/validate |
| 允许跳过 docs-site/LSP/VS Code 并记录；发现阻塞给出可修复清单 | 跳过项在 §1.3 与 t6 §11 记录；可修复清单 §3（B1/B2/B3）+ §6 | 本报告 §1.3/§3/§6 |

**可修复清单（按优先级）**：

1. **B1** `runtime-native/src/dict.c` `j_dict_remove`、`runtime-native/src/set.c` `j_set_remove`：
   删除路径换回整表重建（或实测不慢的等价实现）；订正 D1 报告文字；重测 Collections
   `lru_cache`/`sparse_set` + checksum + ctest。
2. **B2** 三个旧独立套件（jbc-tool-independent / vm-runner-independent / host-builtins-independent）
   同步 v3 期望至全绿，或在契约 §19.1 写明确 errata 移除。
3. **B3** `vm_runner.c:45`、`jbc_tool.c:130` help 文本 + `test_vm_runner.c:697`、
   `test_jbc_tool.c:1062` 期望镜像（及 RN 内嵌 help）改 v3。
4. 文档：契约 errata 写明 §4.1 的 GC-P-6 口径、C1 决定与 +32B 代价、低存活尖峰既有残余，
   以及 `JVmProfileStats` 追加字段说明（§5 O3）。
5. 低优先、可后置：O1（R-02 debug 断言/`FF_MAY_SUSPEND`）、O2（validator 注释）等。

---

## 8. 证据索引（本审核新增）

`docs/jadeer-vm-v3-t7-review-evidence-2026-12-26/`：

| 文件 | 内容 |
|---|---|
| `ctest_t7_confirm.log` | 本审核复跑根 ctest：46/46 passed，239.00 s |
| `targeted_checks.txt` | 8 定向测试 exit 0、stage1/2/3 SHA、validate、help 原文、A/B 表摘要 |
| `ab_current_vs_d1_rebuild.txt` | 3 轮交替 A/B 原始输出（cur vs 仅恢复删除路径的变体） |
| `experiment_only_delete_revert.diff` | 实验变体相对当前 `dict.c`/`set.c` 的唯一差异（删除块→rebuild） |
| `experiment_summary.txt` | 实验摘要（变体构成、数字、test_collections exit 0） |

实验副本/构建：`build/t7-review/src-d1`、`build/t7-review/build-d1`、
`build/t7-review/make_variant.py`、`build/t7-review/ab_quick.py`（来自 attempt 1 reviewer）、
`build/t7-review/ab_d1old.txt`。**本审核未修改任何生产源码**（改动仅新增本报告与上述
evidence 文件；实验构建均在 `build/t7-review/` 下）。

引用：t6 报告 `docs/JADEER_VM_V3_T6_INDEPENDENT_VERIFICATION_2026-12-26.md` 与
`docs/jadeer-vm-v3-t6-verification-2026-12-26/`；t3/t4/t5 报告与 contract §21–§23；
t5 证据 `docs/jadeer-vm-v3-t5-evidence-2026-12-26/`（trace/pause/matrix 原始文件）。
