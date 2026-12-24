# Jadeer / C# / Python / GDScript 跨语言 Benchmark 报告

- 日期：2026-12-24
- 数据来源：`benchmark/results/benchmark_20261224-132948.json`（同内容 `latest.json`）
- 原始 runs：`benchmark/results/latest.csv`、`benchmark/results/run_console.log`
- 规模：`n = 500000`，`live = 30000`，`repeats = 5`
- 配置：Jadeer 自动 GC 默认开启 + `disabled` 对照；C# .NET 8 Workstation GC 默认；CPython 3.11.9 默认 GC；Godot 4.8.beta GDScript headless 默认

> 这是**跨语言同负载观察**，不是内部自动 GC 契约 benchmark 的替代。Jadeer 内部
> P-1..P-11 的结果见 `docs/JADEER_AUTO_GC_INTEGRATION_REPORT_2026-12-24.md`。

## 1. 环境

| 项 | 值 |
|---|---|
| 机器 | Intel Core i9-13900HX（24 核 / 32 逻辑处理器），Windows 11 家庭版 10.0.26300 |
| Jadeer | Release auto-GC 构建：`jadeer-vm.exe` 170,496 B，SHA-256 `3e780c2d…e0e6`；`jadeer.exe` 74,752 B，SHA-256 `451fa781…e6a3`；`stage1.jbc` 1,279,731 B，SHA-256 `596a433d…7073c` |
| .NET | SDK 10.0.103，运行目标 net8.0，实际框架 `.NET 8.0.30`；`DOTNET_gcServer=0`（Workstation GC）；默认 TieredCompilation |
| Python | CPython 3.11.9（64-bit，MSC v.1938）；`PYTHONHASHSEED=0` |
| GDScript | Godot `4.8.beta.custom_build.90084054e`，Windows x64；`--headless`，直接运行主 exe（不是测量 console wrapper 进程） |
| 计时/内存 | 外部 runner：`time.perf_counter` wall、Windows `GetProcessTimes` CPU、`GetProcessMemoryInfo` PeakWorkingSetSize（5 ms 采样） |

说明：

- 当前 runner 默认优先选择 `runtime-native/out/build/x64-Release` 的最新自动 GC
  构建；`build/Release` 是较早的构建。
- 每个 workload 顺序运行各语言；`--repeats 5` 共 5 轮交错；表中是 5 个有效
  runs 的**中位数**，min/max 与全部原始 runs 见 `latest.json`。
- 全部 150 个原始 runs 的 checksum 均与独立公式一致（`checksum_ok=True`）。
- GDScript 使用 Godot 主可执行文件（`godot.windows.editor.dev.x86_64.exe`），
  runner 会把 `*.console.exe` 自动映射到同目录主 exe，避免只测到 wrapper 的
  5 MiB 工作集。

## 2. 工作负载墙钟（ms，5 次中位数）

| workload | C# .NET 8 | CPython 3.11 | GDScript (Godot 4.8) | Jadeer 默认 GC | Jadeer GC disabled |
|---|---:|---:|---:|---:|---:|
| closure_churn | **131.5** | 223.4 | 1,894.2 | 779.8 | 1,236.2 |
| container_churn | **182.8** | 253.1 | 1,987.4 | 966.1 | 1,430.1 |
| string_churn | **127.5** | 218.9 | 956.7 | 560.9 | 856.4 |
| retained_churn | **130.6** | 275.8 | 2,094.4 | 962.0 | 1,452.6 |
| live_set_churn | **123.2** | 247.9 | 1,978.6 | 1,000.0 | 1,186.6 |
| cpu_loop（见注意） | **116.6** | 191.3 | 662.4 | 629.6 | 797.0 |

GDScript 的 `wall_s` 包含 Godot headless 引擎启动/脚本加载（约 0.5 s），不能
直接与脚本内部 `work_ms` 混用；`work_ms` 中位数见 §4.4。

原始 wall 范围（min–max，秒）见 `latest.json` 的 `aggregate[*].wall_s_min/max`。

观察：

- 本轮 microbenchmark 中 C# 最快；CPython 约 2×；GDScript/Jadeer 受运行时与
  对象模型影响，整体慢于 C#/Python，但各自差异不同。
- GDScript 的 `work_ms`（不含启动）：closure 1,385.6 ms、container 1,479.0、
  string 465.5、retained 1,546.3、live_set 1,486.1、cpu 120.7。C#/Python/Jadeer
  的 `wall_s` 也包含各自进程启动，但 Jadeer 启动很小，GDScript 启动较大。
- Jadeer 默认自动 GC 在所有负载上都比 `disabled` 快，同时峰值内存大幅下降，
  说明本轮 free-list 复用 + 避免无界分配/缺页的收益超过 GC 扫描成本。
- `cpu_loop` 在 Jadeer 侧并非零分配：当前整数算术走 BigInt 对象路径，实测约
  分配 2.5M 个对象（见 §5），所以它只是算术/VM 基线，不是三语言纯计算对照。

## 3. 进程峰值 Working Set（MiB，中位数）

| workload | C# .NET 8 | CPython 3.11 | GDScript (Godot 4.8) | Jadeer 默认 GC | Jadeer GC disabled |
|---|---:|---:|---:|---:|---:|
| closure_churn | 42.63 | 14.96 | 117.06 | **10.42** | 326.21 |
| container_churn | 42.65 | 14.93 | 117.34 | **12.77** | 425.69 |
| string_churn | 42.62 | 14.87 | 117.27 | **10.09** | 218.96 |
| retained_churn | 43.52 | 16.04 | 118.04 | **13.87** | 364.74 |
| live_set_churn | 41.70 | 16.84 | 134.56 | **20.40** | 270.12 |
| cpu_loop | 25.36 | 14.95 | 117.18 | **9.38** | 195.95 |

观察：

- 这里包含各语言运行时/解释器基线：C# 约 25–44 MiB，Python 约 15–17 MiB，
  GDScript/Godot 约 117–135 MiB（其中 Godot 静态内存约 44–60 MiB），Jadeer
  约 9–20 MiB；**不能直接当作“堆大小”**。
- Jadeer 自动 GC 相对 disabled 明显降低峰值工作集（例如 container 425.69 →
  12.77 MiB）；`live_set_churn` 保留 30,000 个 Box 时峰值 20.40 MiB。
- GDScript 进程峰值主要由 Godot 引擎基线主导，五种 churn 间仅小幅变化
  （117→135 MiB），因此峰值 WS 不能反映 GDScript 对象分配/释放细节。

## 4. GC / 分配 / 内存统计

### 4.1 Jadeer（`JADEER_GC_DEBUG=stats`，5 次中位数）

| workload | collections | total_pause_ms | max_pause_ms | peak_live |
|---|---:|---:|---:|---:|
| closure_churn | 53 | 140 | 16 | 39 |
| container_churn | 53 | 203 | 16 | 25 |
| string_churn | 38 | 108 | 16 | 20 |
| retained_churn | 61 | 187 | 16 | 31,269 |
| live_set_churn | 25 | 267 | 16 | 60,027 |
| cpu_loop | 38 | 31 | 16 | 18 |

`disabled` 配置：所有 workload `collections=0`、`pause=0`，但峰值 WS 见 §3。

注意：

- `total_pause_ms` / `max_pause_ms` 来自 Windows `GetTickCount64`（约 15.6 ms
  tick，`max_pause_ms=16` 只是“一个 tick”的量化读数）；**不能**与 .NET 的
  `GC.GetTotalPauseDuration` 精确值直接做倍数比较。
- 精确 QPC 暂停在内部自动 GC 探针中测得：低存活 churn p50 2.6–2.9 ms、max
  5.9–7.6 ms；live 60K max 16.9–18.8 ms（见 `docs/JADEER_AUTO_GC_INTEGRATION_REPORT_2026-12-24.md`）。
  这是合成 C harness 的自动 GC 负载，不是本报告每个 `.jde` workload 的逐暂停分布。
- `live_set_churn` peak_live=60,027（30,000 live Box + cell/数组/其它对象），
  对应更高的 mark 成本与更高的 total_pause（tick 量化）。

### 4.2 C# /.NET 8

| workload | GC gen0 | GC gen1 | GC gen2 | GC total pause ms | allocated bytes |
|---|---:|---:|---:|---:|---:|
| closure_churn | 2 | 0 | 0 | 0.234 | 44,013,992 |
| container_churn | 6 | 0 | 0 | 0.571 | 128,013,992 |
| string_churn | 2 | 0 | 0 | 0.235 | 44,013,984 |
| retained_churn | 2 | 1 | 0 | 2.224 | 44,145,464 |
| live_set_churn | 0 | 0 | 0 | 0 | 16,975,464 |
| cpu_loop | 0 | 0 | 0 | 0 | 15,408 |

说明：.NET 分代 GC 在本轮 500K 小负载下主要发生 gen0（container 6 次），
`retained_churn` 有 1 次 gen1；`GC.CollectionCount(0/1/2)` 是各代计数，不能简单
相加当“GC 事件数”。`GC.GetTotalPauseDuration` 以 `gc_total_pause_ms` 记录；
`allocated bytes` 为 `GC.GetTotalAllocatedBytes(true)` 差。

### 4.3 CPython 3.11

| workload | cyclic GC collections | cyclic GC pause ms | max pause ms |
|---|---:|---:|---:|
| closure_churn | 0 | 0 | 0 |
| container_churn | 0 | 0 | 0 |
| string_churn | 0 | 0 | 0 |
| retained_churn | 22 | 0.729 | 0.310 |
| live_set_churn | 42 | 1.188 | 0.236 |
| cpu_loop | 0 | 0 | 0 |

说明：CPython 是**引用计数 + 分代循环 GC**。无环临时对象（closure、array、
string、dict 等）通常在引用计数归零时立即释放，不触发 cyclic GC，也没有
`gc.callbacks` start/stop 事件；所以 `cyclic GC pause=0` **不代表没有内存释放
或没有暂停**，只是这部分时间不在 `gc.callbacks` 的统计范围内。`retained_churn`
和 `live_set_churn` 因捕获/容器引用树产生 cyclic GC 事件。

### 4.4 GDScript（Godot 4.8.beta）

| workload | wall s | work_ms | static_memory_peak MiB | static_memory_used MiB | object_count |
|---|---:|---:|---:|---:|---:|
| closure_churn | 1.894 | 1,385.6 | 44.14 | 43.43 | 1,518 |
| container_churn | 1.987 | 1,479.0 | 44.14 | 43.43 | 1,518 |
| string_churn | 0.957 | 465.5 | 44.14 | 43.43 | 1,518 |
| retained_churn | 2.094 | 1,546.3 | 44.93 | 43.43 | 1,518 |
| live_set_churn | 1.979 | 1,486.1 | 60.17 | 43.90 | 1,518 |
| cpu_loop | 0.662 | 120.7 | 44.14 | 43.43 | 1,518 |

说明：

- GDScript/Godot 使用 Godot 对象/引用计数内存管理，**没有脚本可见的 tracing-GC
  集合次数或 STW 暂停 API**；所以本报告没有 GDScript 的 “GC pause” 数字。
- `OS.get_static_memory_peak_usage()` / `OS.get_static_memory_usage()` 是 Godot
  的静态内存计数（MiB），`Performance.OBJECT_COUNT` 为脚本结束时对象数；它们
  不是堆/RSS/GC 暂停的等价物。
- `work_ms` 用 `Time.get_ticks_usec()` 只测 workload body，不含 Godot 启动。
- `wall_s` 包含 Godot headless 启动（约 0.5 s）和脚本加载，所以小负载/短
  workload 的 wall 会明显大于 work_ms。

## 5. 公平性与解释边界

1. **不同内存/GC 语义**：C# 分代/.NET GC，CPython 引用计数 + 循环 GC，
   GDScript/Godot 的引用计数/RefCounted 对象系统，Jadeer 非移动
   Stop-the-world mark-sweep。单看墙钟/峰值不能推出“哪家 GC 更好”。
2. **C# JIT**：本轮 cold process 包含 JIT；未启用 ReadyToRun。`work_ms` 在 JSON
   中另有记录（body 内部 Stopwatch），但表中 `wall_s` 是整进程。
3. **Python 暂停口径**：`gc_pause_ms` 只含 cyclic GC callback，不含引用计数
   归零释放时间；不能与 .NET/Jadeer STW 暂停直接比较。
4. **GDScript 口径**：没有公开的 GC 次数/暂停统计；Godot 启动成本大；进程峰值
   WS 由引擎基线主导；`static_memory_*` 不是 heap/RSS。`object_count` 是结束
   时的对象计数，不反映过程中的 GC 次数。GDScript 的 `cpu_loop` 使用 64-bit
   int，不涉及 BigInt 对象分配。
5. **Jadeer 计时分辨率**：`JGcStats` 的 ms 字段是 ~15.6 ms tick；QPC 真值用
   `docs/probes/auto_gc/probe_pause_qpc.c` 的合成负载。
6. **Jadeer 整数算术**：`cpu_loop` 源面“无对象创建”，但当前 VM 中整数算术
   走 BigInt 分配（500K 次约 2.5M 对象，见 `latest.json` raw `gc.objects`）；
   它不是四语言零分配基线。
7. **峰值内存含运行时基线**：C# ~25–44 MiB、Python ~15–17 MiB、Godot ~117–135 MiB、
   Jadeer ~9–20 MiB；需要扣基线时请看各 workload 的相对差异与 `cpu_loop`。
8. **规模**：仅 `n=500K, live=30K`、单机、单次会话 5 次重复；不是完整应用
   负载，也不是多线程 GC 测试。

## 6. 建议的后续对比维度

- .NET Server GC（`DOTNET_gcServer=1`）、ReadyToRun / composite R2R、不同
  `GCLatencyMode`
- Python `gc.disable()` / `gc.set_threshold` / `gc.freeze()` / PyPy
- GDScript/Godot 不同版本、渲染后端、是否启用 `--headless` 之外配置；若要
  采集 Godot 内存/GC 事件可用 Godot 内建 profiler / 引擎监测（当前报告未做）
- Jadeer 自动 GC 的 `JADEER_GC_DISABLE=1` 对照已包含；可增加
  `JADEER_GC_THRESHOLD`/`JADEER_GC_BYTES` 调参组
- 为 Jadeer `.jde` 工作负载添加 QPC 级暂停分布（需要 runtime 导出更多暂停
  事件或 C harness 绑定同一 workload）
- 扩展 N=1M/4M/10M 与 live=100K/1M 的规模测试，观察 STW 暂停随 live 增长
- 线程/并发 GC、大对象/长字符串、容器容量扩展、异常/任务/闭包交互

## 7. 复现命令

```powershell
cd S:\jadeer
python benchmark\runner.py --n 500000 --live 30000 --repeats 5 --jadeer-gc-configs default,disabled
```

只跑部分：

```powershell
python benchmark\runner.py --workloads closure_churn,container_churn --n 500000 --repeats 5 --jadeer-gc-configs default,disabled
```

Godot 定位：

```powershell
# 自动查找 GODOT_BIN / PATH / Desktop/Downloads 的 godot*.console.exe，
# 并优先使用同目录的主 godot*.exe 以获得准确进程 WS。
python benchmark\runner.py --godot "C:\Users\17359\Desktop\godot.windows.editor.dev.x86_64.console.exe" ...
```

原始数据：

```text
benchmark/results/latest.json
benchmark/results/latest.csv
benchmark/results/benchmark_20261224-132948.json
benchmark/results/benchmark_20261224-132948.csv
benchmark/results/run_console.log
```

工具链/方法说明：`benchmark/README.md`。

## 8. 一句话结论

在这组 500K / 30K live 的 microbenchmark 中：

- **C#/.NET 8** 本轮最快，峰值 WS 约 25–44 MiB，GC total pause 低于约
  2.3 ms（本负载）；
- **CPython 3.11** 墙钟约 C# 的 2×：峰值约 15–17 MiB，循环 GC 暂停低于
  1.2 ms，但引用计数释放时间不在该统计内；
- **GDScript/Godot 4.8** 墙钟包含约 0.5 s 引擎启动；`work_ms` 显示脚本体
  与 Jadeer 各有快慢（cpu/string GDScript 更快，closure/container/retained/live
  Jadeer 更快）；进程峰值约 117–135 MiB（Godot 引擎基线主导）；没有公开的
  GC 暂停统计；
- **Jadeer 自动 GC 默认开启**：相对 Jadeer 自身 GC disabled，峰值内存从
  196–426 MiB 降到 9–20 MiB，墙钟也更快；但相对 C#/Python 的绝对性能更慢
  （解释器 + BigInt/对象模型 + STW GC），且 STW 暂停随 live set 增长；
- 各语言的“GC 暂停”统计口径不同，不能把本表当成单一排行榜。建议把本报告与
  `docs/JADEER_AUTO_GC_INTEGRATION_REPORT_2026-12-24.md` 的内部 P 门及
  `probe_pause_qpc.c` 的精确暂停一起看。
