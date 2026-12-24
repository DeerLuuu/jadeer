# Jadeer 跨语言 Benchmark（Jadeer / C# / Python / GDScript）

本目录是 **跨语言对比** benchmark，独立于 Jadeer 内部自动 GC 契约的回归基准
（`docs/probes/auto_gc/`）。同一组工作负载分别用 Jadeer、C#（.NET）、CPython 和 GDScript（Godot 4）
实现，由 `runner.py` 统一启动、采样进程峰值 working set / CPU 时间、汇总 GC
统计并输出原始 JSON/CSV 与 median 表。

当前报告见 [REPORT.md](REPORT.md)；原始数据见 [results/](results/)。

## 目录

```text
benchmark/
├── README.md
├── REPORT.md
├── runner.py                 统一 runner（进程耗时 / 峰值 WS / CPU / GC 统计）
├── jadeer/                   Jadeer 源模板（__N__ / __LIVE__ 由 runner 替换）
│   ├── closure_churn.jde.in
│   ├── container_churn.jde.in
│   ├── string_churn.jde.in
│   ├── retained_churn.jde.in
│   ├── live_set_churn.jde.in
│   └── cpu_loop.jde.in
├── csharp/
│   ├── Benchmark.csproj      net8.0, Release, Workstation GC
│   └── Program.cs
├── python/
│   └── bench.py              CPython 默认 refcount + cyclic GC
├── gdscript/
│   ├── project.godot         最小 Godot 项目
│   └── bench.gd              Godot 4 GDScript 实现（headless 运行）
├── results/
│   ├── benchmark_*.json      原始 runs + aggregate + metadata
│   ├── benchmark_*.csv       原始 runs
│   ├── latest.json / latest.csv
│   └── run_console.log
└── _generated/               runner 生成（.gitignore；不提交）
```

## 快速运行

```powershell
cd S:\jadeer

python benchmark\runner.py --n 500000 --live 30000 --repeats 5 --jadeer-gc-configs default,disabled
```

默认输出到 `benchmark/results/`：

```text
benchmark_YYYYMMDD-HHMMSS.json / .csv
latest.json / latest.csv
```

当前报告的数据来自 `benchmark_20261224-221744.{json,csv}`（2026-12-24 t10 集成复跑；`latest.*` 指向它；快速路径之前的基线为 `benchmark_20261224-132948.{json,csv}`）：

```text
n = 500000
live = 30000
repeats = 5
workloads = closure_churn, container_churn, string_churn,
            retained_churn, live_set_churn, cpu_loop
languages = jadeer, csharp, python, gdscript
jadeer_gc_configs = default, disabled
```

### 参数

| 参数 | 默认 | 说明 |
|---|---:|---|
| `--n` | 500000 | 迭代次数（所有语言） |
| `--live` | 30000 | `live_set_churn` 保留的对象数 |
| `--repeats` | 5 | 每个 (语言, 配置, workload) 的重复次数 |
| `--workloads` | 全部 6 个 | 逗号分隔 |
| `--languages` | jadeer,csharp,python,gdscript | 逗号分隔 |
| `--jadeer-gc-configs` | default | `default,disabled`；disabled 用 `JADEER_GC_DISABLE=1` |
| `--jadeer-root` | 仓库根 | Jadeer 根（含 `build/selfhost/stage1.jbc`） |
| `--jadeer-exe` / `--jadeer-vm` | 自动查找 | 当前优先 `runtime-native/out/build/x64-Release/…`，再到 `build/Release/…` |
| `--python` | 当前解释器 | Python 可执行文件 |
| `--dotnet` | `dotnet` | .NET CLI |
| `--godot` | 自动查找（`GODOT_BIN`、PATH、Desktop/Downloads 的 `godot*.console.exe`） | GDScript 用 Godot 控制台/headless 可执行文件 |
| `--out-dir` | `benchmark/results` | 输出目录 |
| `--timeout` | 300 s | 单次进程超时 |

工具链解析：`runner.py` 默认优先使用**最新的 Release 自动 GC 构建**：

```text
runtime-native\out\build\x64-Release\jadeer.exe
runtime-native\out\build\x64-Release\jadeer-vm.exe
build\selfhost\stage1.jbc
```

如果这两个可执行文件不存在，请先构建/确认：

```powershell
cmake --build runtime-native\out\build\x64-Release --config Release --target jadeer jadeer-vm jadeer-jbc
```

`build\Release\jadeer-vm.exe` 在本仓库中可能是较早的构建（无自动 GC/或较旧版本），
所以 runner 优先选择 `runtime-native\out\build\x64-Release`。

## Workloads

所有循环使用 `while`/计数循环，**不使用 `range(N)` 物化**，避免 legacy
`range(N)` 物化 `Array[int]` 造成存活集与其它语言不同（2026-12-24 之后
`range(N)` 仍是物化数组；懒迭代请用本批新增的 `Range(...)` 值类型）。

| 名称 | 行为 |
|---|---|
| `closure_churn` | 每轮创建捕获 `x` 的闭包/lambda/delegate，调用后丢弃；低存活集 |
| `container_churn` | 每轮创建小数组 + 字典（C# `int[]` + `Dictionary`；Python `list` + `dict`；Jadeer `Array` + `Dictionary`） |
| `string_churn` | 每轮创建临时字符串（`base+base`、`s+base`），取长度累加 |
| `retained_churn` | 每轮创建并调用闭包；每 64 次保留一个闭包（保留约 N/64 个） |
| `live_set_churn` | 先创建 `LIVE` 个 `Box` 对象并保留，再跑 N 轮临时小数组 churn，并读取 live 对象字段 |
| `cpu_loop` | 纯整数算术循环（无显式对象创建）——见下方 Jadeer 注意 |

输出 checksum 由 runner 与 Python 独立公式结果核对，防止计算被消除。

### GDScript（Godot 4.x）版本

`benchmark/gdscript/bench.gd` 实现完全相同的 6 个 workload（`extends SceneTree`）：

- 闭包：`var f: Callable = func(y: int) -> int: return x + y`，`f.call(1)`
- 容器：`Array` + `Dictionary`
- 字符串：`String + String` / `length()`
- 保留闭包：每 64 次保留一个 `Callable`
- live set：Godot 脚本类 `Box`（默认 RefCounted 对象），保留 `LIVE` 个
- CPU loop：整数算术

运行入口：

```powershell
godot --headless --no-header --path benchmark\gdscript --script res://bench.gd -- <workload> --n N --live LIVE
```

注意：

- GDScript/Godot 使用 Godot 的对象/引用计数内存管理，**没有向脚本暴露 tracing-GC
  次数或 STW 暂停 API**。本测试记录 `OS.get_static_memory_usage()` /
  `OS.get_static_memory_peak_usage()` 和 `Performance.OBJECT_COUNT`，并用外部
  runner 测进程峰值 WS/墙钟；**不要把 GDScript 的 `0` GC 次数当成“没有内存管理”**。
- Godot headless 启动约 0.4–0.6 s，`wall_s` 是全进程时间，包含 Godot 引擎
  启动/脚本加载；小 N 时启动时间会占主导。报告中的 `work_ms`（脚本内部计时）
  更适合看 workload 本身。
- 本机 Godot 为 `4.8.beta.custom_build.90084054e`（console exe，Windows x64）。
- 若 `--godot` 指向 `godot*.console.exe`，runner 会自动改用同目录主
  `godot*.exe` 运行，避免只测到 console wrapper 的约 5 MiB 工作集；主 exe
  在 headless + 管道 stdout 下也能输出 JSON。
- runner 不加 `--quiet`（它会吞掉 stdout 的 JSON）；只取 stdout 最后一个 JSON
  对象行，Godot 启动日志不影响解析。

### 重要注意：`cpu_loop` 现在是 Jadeer 的零 per-iteration 分配基线

2026-12-24 小整数 fast path（`JV_INT` unboxed i64 immediate，溢出才提升
BigInt）之后，`cpu_loop` 的整数算术不再每轮分配：500K 次循环实测只有 13 个
对象 / 2,791 B / 0 次 collection（此前约 2.5M 个对象、disabled GC 下峰值约
196 MiB）。因此 `cpu_loop` 现在是**真正接近零分配的算术/解释执行基线**；
**超过 int64 的 BigInt 路径**仍是对象分配路径，但不在本表的 6 个 workload 中。
`Range`/`for String`/std.*/新容器方法也不在既有 6 个 workload 中（见
docs/JADEER_RANGE_STDLIB_CONTRACT.md 与 t8/t14 报告）。

## 测量与统计口径

### 进程级指标（runner 采集）

- `wall_s`：从 `Popen` 到进程退出（whole-process、cold run；包含语言运行时
  启动/C# JIT/VM 启动、工作负载、退出）
- `cpu_s`：Windows `GetProcessTimes` 的 user+kernel 时间
- `peak_ws_mib`：Windows `GetProcessMemoryInfo` 的 `PeakWorkingSetSize`（每 5 ms 采样）
- `checksum` / `checksum_ok`：输出与独立公式/各语言一致性

### GC 指标（各语言原生）

| 语言 | 字段 | 说明 |
|---|---|---|
| Jadeer | `gc_collections/pause_ms/max_pause_ms/peak_live/...` | 来自 stderr `JADEER_GC_DEBUG=stats` 的 `jadeer_rt: gc` 行（`JGcStats`）。Windows 计时基于 `GetTickCount64`，约 15.6 ms tick，`max_pause_ms`/`total_pause_ms` 是**量化**值；精确 QPC 暂停需用 `docs/probes/auto_gc/probe_pause_qpc.c`（合成 C harness，不是本 runner 的任意 `.jde` workload） |
| C#/.NET | `gc_gen0/1/2`、`gc_total_pause_ms`、`allocated_bytes` | .NET 8.0.30（SDK 10.0.103 构建），默认 **Workstation GC**（`DOTNET_gcServer=0`）、默认 TieredCompilation；`GC.GetTotalPauseDuration()` 通过反射读取（若不存在则为 null）；`allocated_bytes` 为 `GC.GetTotalAllocatedBytes(true)` 差值 |
| Python | `gc_collections`、`gc_events`、`gc_pause_ms`、`gc_max_pause_ms` | CPython 3.11.9，默认 GC 开启；`gc.callbacks` 只记录 **cyclic GC** 的 start/stop 时间。无环对象因引用计数归零而立即销毁，**不计入** `gc_pause_ms`，也不一定产生 GC 事件；`gc_collections` 为 `gc.get_stats()` 各代 collections 差值之和 |
| GDScript (Godot 4) | `static_memory_used_bytes`、`static_memory_peak_bytes`、`object_count`、`work_ms` | `OS.get_static_memory_usage/peak_usage` 与 `Performance.OBJECT_COUNT`（脚本结束时）。Godot 没有公开的 GC 暂停统计；进程 WS/墙钟由 runner 外部采样。`work_ms` 用 `Time.get_ticks_usec()` 仅测 workload body（不含 Godot 启动）。 |

注意：

- 三者的“GC 暂停”不是同一概念：
  - .NET：分代/后台/压缩等机制下的 GC 暂停
  - CPython：引用计数销毁 + cyclic GC；本表的 `gc_pause_ms` 只覆盖后者
  - Jadeer：非移动 STW mark-sweep，自动 GC 默认开启；tick 量化
  - GDScript：Godot 的 Reference/RefCounted + 引擎内存管理；没有脚本可见的
    tracing-GC 暂停计数；`static_memory_*` 是 Godot 内部静态内存统计，不等于
    heap 或 RSS
- `peak_ws_mib` 包含各语言运行时/解释器基线（C# 约 25–43 MiB、Python 约
  15–17 MiB、Jadeer 约 9–20 MiB、GDScript 含 Godot headless 运行时），不宜
  只拿绝对数当“堆大小”。
- 本 runner 不做 warmup（`cold` 进程）；C# JIT 的成本包含在 `wall_s` 中。
  正式对比可加 ReadyToRun/预热或拆出 `work_ms`（C#/Python/GDScript 有内部
  `work_ms`；Jadeer 的 stdout 只有 checksum，内部计时需另加 runtime/API 支持）。

## 公平性与解释

- 同一台机器、同一 OS、同一路径脚本顺序运行；`--repeats` 内按 workload
  交错执行各语言，减少单语言持续占用 CPU 带来的漂移。
- 每个 `(language, config, workload)` 至少 5 个有效 runs（checksum 必须一致），
  报告给 **median + min + max + 全部原始 runs**（JSON 内有 `raw`）。
- C# 侧默认 Workstation GC（`DOTNET_gcServer=0`），Python 默认 GC；Jadeer 默认
  自动 GC + `JADEER_GC_DEBUG=stats`。Jadeer `disabled` 行用
  `JADEER_GC_DISABLE=1`（仅作为自动 GC 关闭的对照，不是另一语言配置）。
- 如果要比较 .NET Server GC，请另跑一组并记录环境；不要把不同配置混在一列。
- 不要在 runner 运行期间并发执行 `ctest`/CLI/其它探针；峰值 WS/暂停会受干扰。
- 结果仅适用于本机、本输入规模、本版本；microbenchmark 不代表所有应用。

## 结果文件

`benchmark/results/latest.json` 包含：

```json
{
  "metadata": {"timestamp": "...", "platform": "...", "dotnet": "...", "python": "...",
               "jadeer_exe": "...", "jadeer_vm": "...", "n": 500000, "live": 30000,
               "repeats": 5},
  "expected_checksums": {...},
  "aggregate": [ {"language": "...", "config": "...", "workload": "...",
                  "wall_s_median": 0.0, "peak_ws_mib_median": 0.0, ...,
                  "raw": [...]} ],
  "raw_runs": [ ... ]
}
```

`latest.csv` 为原始 runs 的扁平表。

## 当前状态 / 限制

- 当前数据（20261224-221744）来自 Windows 11 x64、i9-13900HX、32 logical CPU、.NET 8.0.30、
  CPython 3.11.9、Godot 4.8.beta GDScript、Jadeer 自动 GC Release fresh 构建
  （`jadeer.exe` 7c0e2552…、`jadeer-vm.exe` 8b385231…、`stage1.jbc` 510117eb…，
  新固定点 1,310,181 B）；见 [REPORT.md](REPORT.md) 与 `results/latest.json` 的 metadata。
- 目前是单线程、单进程、cold run 的 Level-1 对比；未覆盖：
  - .NET Server GC / ReadyToRun / composite R2R
  - Python `gc.disable()` / `gc.freeze()` / PyPy
  - Godot `--headless` 不同版本/渲染后端；GDScript 没有公开的 GC 暂停统计
  - Jadeer 每 workload 的 QPC 逐暂停分布（需要 runtime 的 pause 事件或 C
    harness；当前只有 tick 量化 `JGcStats`）
  - 线程/并发 GC
  - 大量存活对象（>100K）与 10M 长跑（Jadeer 内部已有 `w_*`/longrun 证明，
    可扩展本 runner）
- Jadeer `cpu_loop` 的整数 fast path 结果见上（现在为 immediate、无每轮分配）；
  全 BigInt 路径与新增 stdlib 的限制见 docs/JADEER_SMALL_INT_FASTPATH_CONTRACT.md /
  docs/JADEER_RANGE_STDLIB_CONTRACT.md 与集成报告。

## 复现/扩展

```powershell
# 只跑两个负载，缩短
python benchmark\runner.py --workloads closure_churn,cpu_loop --n 200000 --repeats 3

# 只跑 Jadeer 默认 vs disabled
python benchmark\runner.py --languages jadeer --jadeer-gc-configs default,disabled

# 指定工具路径
python benchmark\runner.py --jadeer-exe runtime-native\out\build\x64-Release\jadeer.exe `
  --jadeer-vm runtime-native\out\build\x64-Release\jadeer-vm.exe `
  --python "C:\Users\17359\AppData\Local\Programs\Python\Python311\python.exe" `
  --godot "C:\Users\17359\Desktop\godot.windows.editor.dev.x86_64.console.exe"
```

新增 workload 时需同时修改：

- `jadeer/<name>.jde.in`
- `csharp/Program.cs`（switch 分支 + 方法）
- `python/bench.py`（`WORKLOADS` + 函数）
- `gdscript/bench.gd`（`match workload` 分支 + 函数）
- `runner.py` 的 `WORKLOADS` 和 `expected_checksum`

确保所有语言输出相同 checksum。
