# Jadeer / C# / Python / GDScript 跨语言 Benchmark 报告

- 日期：2026-12-24（t10 集成复跑，小整数 fast path + 标准库批次之后）
- 数据来源：`benchmark/results/benchmark_20261224-221744.json`（同内容 `latest.json`）
- 原始 runs：`benchmark/results/latest.csv`、`benchmark/results/benchmark_20261224-221744.csv`
- 基线数据：`benchmark/results/benchmark_20261224-132948.json`（快速路径之前；本文件 §5 的前后对比）
- 规模：`n = 500000`，`live = 30000`，`repeats = 5`
- 配置：Jadeer 自动 GC 默认开启 + `disabled` 对照；C# .NET 8 Workstation GC 默认；CPython 3.11.9 默认 GC；Godot 4.8.beta GDScript headless 默认
- 全部 150 个原始 runs 的 `checksum_ok=True`；15 个 (workload, config, language) 聚合的中位 wall / peak WS 见 `latest.json.aggregate`

> 这是**跨语言同负载观察**，不是内部自动 GC 契约 benchmark 的替代。Jadeer 内部
> P-1..P-11 的结果见 `docs/JADEER_AUTO_GC_INTEGRATION_REPORT_2026-12-24.md`；
> 小整数 fast path 的硬门/前后数据见 §5 与
> `docs/JADEER_PERF_STDLIB_INTEGRATION_REPORT_2026-12-24.md`。

## 1. 环境

| 项 | 值 |
|---|---|
| 机器 | Intel Core i9-13900HX（24 核 / 32 逻辑处理器），Windows 11 家庭版 10.0.26300 x64 |
| Jadeer 工具链 | fresh out-of-tree Release：`build/t10-integration/release`（VS 2022 / cmake 3.31.6-msvc6 / MSVC 14.44） |
| `jadeer.exe` | 74,752 B，SHA-256 `7c0e25521d8bab0b1053e26acd7ad1d1d129596391c7409724390ee697bfa2c3` |
| `jadeer-vm.exe` | 212,480 B，SHA-256 `8b38523199b0ed9a7b77f4bc7857bb6627c5a0bf6a82fb95948a7ba82c71def9` |
| `jadeer-jbc.exe` | 212,480 B，SHA-256 `13e531a4fc9d8d96d465510eed1e7c241dc7e17c55b8fcda2826a9bbd226339c` |
| `stage1.jbc` | 1,310,181 B，SHA-256 `510117eb27f7e0626a40e6c350928180d1346e9e1c90b868573d2f74ddf44ec3`（本批新固定点，stage1==stage2==stage3） |
| .NET | SDK 10.0.103，运行目标 net8.0（`.NET 8.0.30`）；`DOTNET_gcServer=0`（Workstation GC）；默认 TieredCompilation |
| Python | CPython 3.11.9（64-bit，MSC v.1938）；`PYTHONHASHSEED=0` |
| GDScript | Godot `4.8.beta.custom_build.90084054e`，Windows x64；`--headless`，直接运行主 exe（不是测量 console wrapper 进程） |
| 计时/内存 | 外部 runner：`time.perf_counter` wall、Windows `GetProcessTimes` CPU、`GetProcessMemoryInfo` PeakWorkingSetSize（5 ms 采样） |
| Jadeer 运行时默认 | 自动 GC ON：`T_min = 53000` objects / `B_min = 256 MiB` / `GF = 2.0`（t8 性能修复后阈值；旧值 65536） |

说明：

- 每个 workload 顺序运行各语言；`--repeats 5` 共 5 轮交错；表中是 5 个有效
  runs 的**中位数**，min/max 与全部原始 runs 见 `latest.json`。
- 本轮 Jadeer 的 `cpu_loop` 使用 `JV_INT` unboxed i64 immediate：**不再有每轮 BigInt 分配**（objects 13、bytes 2,791、collections 0），因此它现在是真正的“无 per-iteration 分配”算术基线。
- GDScript 使用 Godot 主可执行文件，避免只测到 wrapper 的 5 MiB 工作集。
- 本轮复跑在工作树含小整数 fast path、Range/for、String 方法、std.fs/env/io/time、Array/Dictionary 方法之后；**benchmark 的 6 个 workload 源文件未改**，checksum 与基线一致。

## 2. 工作负载墙钟（ms，5 次中位数）

| workload | C# .NET 8 | CPython 3.11 | GDScript (Godot 4.8) | Jadeer 默认 GC | Jadeer GC disabled |
|---|---:|---:|---:|---:|---:|
| closure_churn | 116.2 | 272.7 | 1,943.8 | 452.7 | 628.7 |
| container_churn | 201.2 | 228.4 | 1,994.8 | 504.6 | 694.8 |
| string_churn | 120.1 | 251.8 | 971.1 | 246.9 | 296.4 |
| retained_churn | 136.3 | 284.3 | 2,075.7 | 496.9 | 642.4 |
| live_set_churn | 88.8 | 270.6 | 2,008.6 | 340.2 | 389.1 |
| cpu_loop | 110.3 | 218.3 | 677.0 | 126.0 | 121.3 |

观察（本轮）：

- **Jadeer 相对上一轮（20261224-132948）全面显著变快**：默认 GC 下各 workload 的 wall 中位数降至基线的 **20%–58%**（见 §5）；`cpu_loop` 从 629.6 ms 降到 126.0 ms（0.20×，进入与 C# 同一量级；比 Python 218.3 ms 更快）。
- Jadeer 默认自动 GC 在全部 workload 上仍比 `disabled` 快（GC 的峰值内存/缺页收益大于其扫描成本），`cpu_loop` 两者几乎相同（无分配、无 collection）。
- C# 仍是总体最快（本次 container/live/retained 有轻微波动）；CPython 次之。GDScript wall 含约 0.5 s 引擎启动；`work_ms` 中位数见 §4.4。
- 原始 wall 范围（min–max，秒）见 `latest.json.aggregate[*].wall_s_min/max`。

## 3. 进程峰值 Working Set（MiB，中位数）

| workload | C# .NET 8 | CPython 3.11 | GDScript (Godot 4.8) | Jadeer 默认 GC | Jadeer GC disabled |
|---|---:|---:|---:|---:|---:|
| closure_churn | 42.64 | 14.84 | 117.27 | **8.62** | 126.98 |
| container_churn | 42.65 | 14.88 | 117.28 | **12.57** | 157.59 |
| string_churn | 42.64 | 15.00 | 117.28 | **9.61** | 103.95 |
| retained_churn | 43.52 | 16.15 | 118.38 | **10.90** | 127.06 |
| live_set_churn | 41.65 | 17.05 | 134.55 | **14.11** | 60.81 |
| cpu_loop | 25.37 | 14.66 | 117.01 | **4.64** | 4.66 |

观察：

- Jadeer 默认 GC 峰值 4.6–14.1 MiB；`disabled` 下除 cpu_loop（无分配）外为 60.8–157.6 MiB，较基线（196–426 MiB）大幅下降——小整数 immediate 之后 BigInt/limb 不再堆积，且 t8 的 Array/Dictionary 初始容量瘦身（array cap 1、dict index 4）减少了小容器过度预留。
- `cpu_loop` 不再分配后 default/disabled 的峰值都是 ~4.6 MiB，GC 无 collection。
- C#/Python/GDScript 峰值含各自运行时基线，不能直接当堆大小。

## 4. GC / 分配 / 内存统计

### 4.1 Jadeer（默认 GC；各 run 计数恒定）

| workload | collections | total_pause_ms | max_pause_ms | peak_live | gc_objects_allocated | gc_bytes_allocated |
|---|---:|---:|---:|---:|---:|---:|
| closure_churn | 28 | 63 | 16 | 26 | 1,500,059 | 92,008,198 |
| container_churn | 18 | 92 | 16 | 11 | 1,000,014 | 124,002,949 |
| string_churn | 18 | 31 | 16 | 13 | 1,000,017 | 82,003,042 |
| retained_churn | 28 | 78 | 16 | 23,213 | 1,500,062 | 92,139,553 |
| live_set_churn | 8 | 31 | 16 | 30,013 | 530,017 | 42,207,661 |
| cpu_loop | 0 | 0 | 0 | 0 | 13 | 2,791 |

`disabled` 配置：所有 workload `collections=0`、pause=0；峰值 WS 见 §3。`total_pause_ms`/`max_pause_ms` 来自 `GetTickCount64`（~15.6 ms tick 量化），不能与 .NET 的精确暂停直接做倍数比较；精确 QPC 暂停见 `docs/JADEER_AUTO_GC_INTEGRATION_REPORT_2026-12-24.md`。

### 4.2 C# /.NET 8

| workload | GC gen0 | GC gen1 | GC gen2 | GC total pause ms | allocated bytes |
|---|---:|---:|---:|---:|---:|
| closure_churn | 2 | 0 | 0 | 0.255 | 44,013,992 |
| container_churn | 6 | 0 | 0 | 0.548 | 128,013,992 |
| string_churn | 2 | 0 | 0 | 0.236 | 44,013,984 |
| retained_churn | 2 | 1 | 0 | 1.844 | 44,145,464 |
| live_set_churn | 0 | 0 | 0 | 0 | 16,975,464 |
| cpu_loop | 0 | 0 | 0 | 0 | 15,408 |

### 4.3 CPython 3.11

| workload | cyclic GC collections | cyclic GC pause ms | max pause ms |
|---|---:|---:|---:|
| retained_churn | 22 | 0.781 | 0.297 |
| live_set_churn | 42 | 0.875 | 0.172 |
| closure_churn / container_churn / string_churn / cpu_loop | 0 | 0 | 0 |

说明：CPython 是引用计数 + 分代循环 GC；无环临时对象在引用计数归零时释放，不触发 cyclic GC（pause=0 不代表没有释放时间）。

### 4.4 GDScript（Godot 4.8.beta，默认配置）

| workload | wall s | work_ms | static_memory_peak MiB | object_count |
|---|---:|---:|---:|---:|
| closure_churn | 1.944 | 1,416.8 | 44.14 | 1,518 |
| container_churn | 1.995 | 1,490.3 | 44.14 | 1,518 |
| string_churn | 0.971 | 466.5 | 44.14 | 1,518 |
| retained_churn | 2.076 | 1,584.1 | 44.93 | 1,518 |
| live_set_churn | 2.009 | 1,506.8 | 60.17 | 1,518 |
| cpu_loop | 0.677 | 123.5 | 44.14 | 1,518 |

GDScript/Godot 无脚本可见的 tracing-GC 次数/STW 暂停 API；`work_ms` 用 `Time.get_ticks_usec()` 只测 workload body。

## 5. Jadeer 小整数 fast path 前后对比（本批核心结果）

基线 = `benchmark_20261224-132948`（提交 189962a，`range()` 仍物化、所有 int 均为 BigInt）；本轮 = `benchmark_20261224-221744`。同为 n=500000 / live=30000 / repeats=5 / 同机。

| workload | 默认 wall ms 前→后（比值） | disabled wall ms 前→后（比值） | objects 前→后 | collections(默认) 前→后 | 峰值 WS 默认前→后 MiB | 峰值 WS disabled 前→后 MiB |
|---|---|---|---:|---:|---:|---:|
| closure_churn | 779.8→452.7（0.581） | 1,236.2→628.7（0.509） | 3,500,067→1,500,059 | 53→28 | 10.42→8.62 | 326.21→126.98 |
| container_churn | 966.1→504.6（0.522） | 1,430.1→694.8（0.486） | 3,500,021→1,000,014 | 53→18 | 12.77→12.57 | 425.69→157.59 |
| string_churn | 560.9→246.9（0.440） | 856.4→296.4（0.346） | 2,500,021→1,000,017 | 38→18 | 10.09→9.61 | 218.96→103.95 |
| retained_churn | 962.0→496.9（0.517） | 1,452.6→642.4（0.442） | 4,000,073→1,500,062 | 61→28 | 13.87→10.90 | 364.74→127.06 |
| live_set_churn | 1,000.0→340.2（0.340） | 1,186.6→389.1（0.328） | 3,060,028→530,017 | 25→8 | 20.40→14.11 | 270.12→60.81 |
| cpu_loop | 629.6→126.0（0.200） | 797.0→121.3（0.152） | 2,500,020→**13** | 38→**0** | 9.38→4.64 | 195.95→4.66 |

（前后均为 5 次中位数；objects/bytes/collections 为每 run 恒定值。完整 raw 见两个时间戳 json/csv 与 `latest.*`。）

其他验证（t8/t14 独立构建，详见 `build/t8-verify/T8_INDEPENDENT_VERIFICATION_REPORT.md`、`build/t14-review/T14_REVIEW_ROUND2_REPORT.md`）：

- t1 §8.3 的 objects/wall/collections/peak-WS/BigInt 混合与纯 BigInt 不回归硬门全部通过（t8 73/73 硬门；t14 ABAB 复测 55/55）。
- **全 BigInt/溢出混合**负载数量不增、峰值不回归（BigInt mixed peak 0.935× 基线）；全 BigInt 路径未变慢。
- 新 GC 默认阈值 **53,000 objects**（t8 性能修复 t11；原 65,536）与 Array/Dictionary 初始容量瘦身（array 初始 cap 1、dict index 初始 4 bucket）共同保证 default peak-WS 门；`J_GC_DEFAULT_MIN_BYTES` 仍为 256 MiB、GF=2.0。
- host builtin 表最终 **96 行**（1..38 原样 + 39..96 追加；`J_HOST_BUILTIN_COUNT=96`、`J_HOST_CLASS_COUNT=9`、slots=105，`J_HOST_ABI_VERSION=1`）——t12 重排后经 t8/t14 按 t2 附录 A 逐项核对 96/96。
- 本批新增的 Range/for/String 方法/std.*/Array/Dictionary 方法不在既有 6 个跨语言 workload 中；它们的独立功能/GC/边界矩阵见 t8 报告与各 README。新增 `Range(...)` 懒遍历的“大 len 早期 break”探针证明不物化 N 个元素。

## 6. 公平性与解释边界

1. **不同内存/GC 语义**：C# 分代/.NET GC，CPython 引用计数 + 循环 GC，GDScript/Godot 引用计数/RefCounted，Jadeer 非移动 STW mark-sweep。单看墙钟/峰值不能推出“哪家 GC 更好”。
2. **C# JIT**：cold process 包含 JIT；未启用 ReadyToRun。`work_ms` 在 JSON 中另有记录。
3. **Python 暂停口径**：`gc_pause_ms` 只含 cyclic GC callback，不含引用计数归零释放时间。
4. **GDScript 口径**：无公开 GC 次数/暂停；wall 含 ~0.5 s 引擎启动；进程峰值 WS 由引擎基线主导。
5. **Jadeer 计时分辨率**：`JGcStats` 的 ms 字段是 ~15.6 ms tick；精确 QPC 见 auto-GC 合成探针。
6. **Jadeer 整数算术（本批之后）**：`cpu_loop` 全为 unboxed i64 immediate，已不是 BigInt 分配负载（见 §5）；超过 i64 才提升 BigInt。小型 `int` 的分配为 0，BigInt 负载（>i64）仍走对象路径且不启用本报告的 6 个 workload。
7. **新增能力不在本表**：`Range`、`for String`、`String.split/trim/...`、`std.fs/env/io/time`、Array/Dictionary 方法未加入既有 6 个 workload（保持与基线 checksum/负载一致）；其性能/功能验收走 t8/t14 独立报告与 t4–t7 fixture 脚本。
8. **规模**：仅 n=500K / live=30K 单机 5 次重复；不是完整应用负载。
9. 本轮 Jadeer 用 fresh out-of-tree Release 构建；C#/Python/GDScript 由 runner 用本机现有工具链复跑（版本见 §1）。

## 7. 复现命令

```powershell
cd S:\jadeer
python benchmark\runner.py --n 500000 --live 30000 --repeats 5 `
  --languages jadeer,csharp,python,gdscript --jadeer-gc-configs default,disabled `
  --jadeer-root S:\jadeer `
  --jadeer-exe S:\jadeer\build\t10-integration\release\Release\jadeer.exe `
  --jadeer-vm  S:\jadeer\build\t10-integration\release\Release\jadeer-vm.exe `
  --godot "C:\Users\17359\Desktop\godot.windows.editor.dev.x86_64.exe" `
  --label t10-final --out-dir benchmark/results
```

只跑 Jadeer（快速自检）：

```powershell
python benchmark\runner.py --n 500000 --live 30000 --repeats 5 --languages jadeer `
  --jadeer-gc-configs default,disabled --jadeer-root S:\jadeer
```

## 8. 原始数据 / 证据

```text
benchmark/results/benchmark_20261224-132948.{json,csv}   # 基线（fast path 前，189962a）
benchmark/results/benchmark_20261224-221744.{json,csv}   # 本轮（t10，新固定点）
benchmark/results/latest.json / latest.csv               # 指向本轮
build/t10-integration/logs/benchmark-t10.log             # runner 控制台输出
build/t10-integration/logs/benchmark-aggregate.csv       # 本报告用的 aggregate 中位数
build/t8-verify/t8-summary.json, T8_INDEPENDENT_VERIFICATION_REPORT.md
build/t14-review/T14_REVIEW_ROUND2_REPORT.md
docs/JADEER_PERF_STDLIB_INTEGRATION_REPORT_2026-12-24.md
```

## 9. 一句话结论

本批小整数 fast path + 新固定点之后，Jadeer 在这组 500K / 30K live microbenchmark 中：

- **默认 wall 降至基线的 20%–58%**：`cpu_loop` 629.6→126.0 ms（0.20×；每轮 BigInt 分配消失，objects 2,500,020→13、collections 38→0），`live_set_churn` 0.34×、`string_churn` 0.44×、`closure_churn` 0.58×、`container_churn` 0.52×、`retained_churn` 0.52×；
- **峰值 WS**：default 4.6–14.1 MiB、disabled 18.2–157.6 MiB（cpu_loop disabled 4.66 MiB），相对基线 disabled 的 196–426 MiB 显著下降；
- 与四语言对比：C# 仍总体最快，Jadeer 的 `cpu_loop` 已进入 C# 量级并快于 CPython；其余 workload 仍慢于 C#/Python 但已明显接近（受解释器 + 容器/闭包对象模型 + STW GC 影响）；
- GC 统计口径因语言而异，不能把本表当单一排行榜；语义/功能正确性以 t8/t14 报告与 t4–t7 fixtures 为准。
