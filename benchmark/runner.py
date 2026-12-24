#!/usr/bin/env python3
"""Cross-language benchmark runner: Jadeer, C# (.NET 8), and CPython.

This is a *comparative* benchmark suite, separate from the internal Jadeer GC
audit (`docs/probes/auto_gc`).  All three languages run the same six workloads
from `benchmark/jadeer`, `benchmark/csharp`, and `benchmark/python`.

Examples:
    python benchmark/runner.py --n 500000 --live 30000 --repeats 5
    python benchmark/runner.py --workloads closure_churn,cpu_loop --repeats 3
    python benchmark/runner.py --jadeer-gc-configs default,disabled

Requirements: Windows x64 (for peak-working-set/CPU-time sampling), Python 3.10+,
.NET 8 SDK/runtime, and a built Jadeer auto-GC toolchain (Release `jadeer-vm.exe`
with `jadeer.exe` and `build/selfhost/stage1.jbc`).
"""
from __future__ import annotations

import argparse
import csv
import ctypes
import datetime as dt
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import threading
import time
import traceback
from pathlib import Path
from typing import Any


HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKLOADS = [
    "closure_churn",
    "container_churn",
    "string_churn",
    "retained_churn",
    "live_set_churn",
    "cpu_loop",
]
LANGUAGES = ["jadeer", "csharp", "python", "gdscript"]
GC_LINE_RE = re.compile(r"jadeer_rt: gc\s+(.*)$")


def expected_checksum(workload: str, n: int, live: int) -> str:
    if workload == "closure_churn":
        return str(n * (n + 1) // 2)
    if workload == "container_churn":
        return str(n * n)
    if workload == "string_churn":
        return str(30 * n)
    if workload == "retained_churn":
        return f"{n * (n + 1) // 2} {(n - 1) // 64 + 1}"
    if workload == "live_set_churn":
        full, rem = divmod(n, live)
        sum_i = n * (n - 1) // 2
        sum_mod = full * live * (live - 1) // 2 + rem * (rem - 1) // 2
        return str(sum_i + sum_mod)
    if workload == "cpu_loop":
        return str(sum((i * 7 + 3) % 1000003 for i in range(n)))
    raise ValueError(workload)


# ---- Windows process metrics (ctypes, no third-party dependency) ----------
if os.name == "nt":
    from ctypes import wintypes

    class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("PageFaultCount", wintypes.DWORD),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
        ]

    class FILETIME(ctypes.Structure):
        _fields_ = [("dwLowDateTime", wintypes.DWORD), ("dwHighDateTime", wintypes.DWORD)]

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _psapi = ctypes.WinDLL("psapi", use_last_error=True)
    _kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    _kernel32.OpenProcess.restype = wintypes.HANDLE
    _kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    _kernel32.CloseHandle.restype = wintypes.BOOL
    _psapi.GetProcessMemoryInfo.argtypes = [
        wintypes.HANDLE,
        ctypes.POINTER(PROCESS_MEMORY_COUNTERS),
        wintypes.DWORD,
    ]
    _psapi.GetProcessMemoryInfo.restype = wintypes.BOOL
    _kernel32.GetProcessTimes.argtypes = [
        wintypes.HANDLE,
        ctypes.POINTER(FILETIME),
        ctypes.POINTER(FILETIME),
        ctypes.POINTER(FILETIME),
        ctypes.POINTER(FILETIME),
    ]
    _kernel32.GetProcessTimes.restype = wintypes.BOOL

    def _open_process(pid: int) -> Any:
        # PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_QUERY_INFORMATION | PROCESS_VM_READ
        return _kernel32.OpenProcess(0x1000 | 0x0400 | 0x0010, False, pid)

    def _peak_ws(handle: Any) -> int | None:
        if not handle:
            return None
        pmc = PROCESS_MEMORY_COUNTERS()
        pmc.cb = ctypes.sizeof(pmc)
        if _psapi.GetProcessMemoryInfo(handle, ctypes.byref(pmc), pmc.cb):
            return int(pmc.PeakWorkingSetSize)
        return None

    def _cpu_seconds(handle: Any) -> float | None:
        if not handle:
            return None
        c = FILETIME()
        e = FILETIME()
        k = FILETIME()
        u = FILETIME()
        if not _kernel32.GetProcessTimes(
            handle, ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u)
        ):
            return None
        def ft(f: FILETIME) -> int:
            return (int(f.dwHighDateTime) << 32) | int(f.dwLowDateTime)
        return (ft(k) + ft(u)) / 1e7

    def _close_handle(handle: Any) -> None:
        if handle:
            _kernel32.CloseHandle(handle)
else:
    def _open_process(pid: int) -> Any:
        return None
    def _peak_ws(handle: Any) -> int | None:
        return None
    def _cpu_seconds(handle: Any) -> float | None:
        return None
    def _close_handle(handle: Any) -> None:
        pass


def run_process(
    cmd: list[str],
    cwd: Path,
    env: dict[str, str],
    timeout: float,
) -> dict[str, Any]:
    """Run one process; drain pipes while sampling Windows PeakWorkingSetSize."""
    start = time.perf_counter()
    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        bufsize=0,
    )
    out_chunks: list[bytes] = []
    err_chunks: list[bytes] = []

    def drain(pipe: Any, sink: list[bytes]) -> None:
        try:
            while True:
                chunk = pipe.read(65536)
                if not chunk:
                    break
                sink.append(chunk)
        except Exception:
            pass

    t_out = threading.Thread(target=drain, args=(proc.stdout, out_chunks), daemon=True)
    t_err = threading.Thread(target=drain, args=(proc.stderr, err_chunks), daemon=True)
    t_out.start()
    t_err.start()

    handle = _open_process(proc.pid)
    peak_bytes = 0
    timed_out = False
    try:
        while proc.poll() is None:
            b = _peak_ws(handle)
            if b:
                peak_bytes = max(peak_bytes, b)
            if time.perf_counter() - start > timeout:
                timed_out = True
                proc.kill()
                break
            time.sleep(0.005)
        b = _peak_ws(handle)
        if b:
            peak_bytes = max(peak_bytes, b)
        cpu_s = _cpu_seconds(handle)
    finally:
        _close_handle(handle)

    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
    t_out.join(timeout=5)
    t_err.join(timeout=5)
    wall_s = time.perf_counter() - start
    stdout = b"".join(out_chunks).decode("utf-8", "replace")
    stderr = b"".join(err_chunks).decode("utf-8", "replace")
    return {
        "returncode": proc.returncode,
        "wall_s": wall_s,
        "cpu_s": cpu_s,
        "peak_ws_mib": (peak_bytes / (1024 * 1024)) if peak_bytes else None,
        "stdout": stdout,
        "stderr": stderr,
        "timed_out": timed_out,
    }


def clean_gc_env(env: dict[str, str]) -> None:
    for k in list(env):
        if k.startswith("JADEER_GC_") or k in ("JADEER_STAGE1", "JADEER_VM", "JADEER_SOURCE_ROOT"):
            env.pop(k, None)


def parse_jadeer_stats(stderr: str) -> dict[str, int]:
    for line in stderr.splitlines():
        m = GC_LINE_RE.search(line)
        if not m:
            continue
        d: dict[str, int] = {}
        for part in m.group(1).split():
            if "=" in part:
                k, v = part.split("=", 1)
                try:
                    d[k] = int(v)
                except ValueError:
                    pass
        return d
    return {}


def last_json(stdout: str) -> dict[str, Any]:
    for line in reversed(stdout.strip().splitlines()):
        line = line.strip()
        if line.startswith("{"):
            try:
                return json.loads(line)
            except json.JSONDecodeError:
                pass
    raise ValueError("no JSON result line found")


def find_tool(root: Path, name: str, explicit: str | None) -> Path:
    if explicit:
        p = Path(explicit).resolve()
        if not p.is_file():
            raise FileNotFoundError(f"explicit {name} not found: {p}")
        return p
    candidates = [
        root / "runtime-native" / "out" / "build" / "x64-Release" / name,
        root / "build" / "Release" / name,
        root / "runtime-native" / "out" / "build" / "x64-Debug" / name,
    ]
    for p in candidates:
        if p.is_file():
            return p
    raise FileNotFoundError(
        f"could not locate {name}; pass --{name.replace('jadeer-vm.exe','jadeer-vm').replace('.exe','')} or build Release tools"
    )


def find_godot(explicit: str | None) -> Path | None:
    """Locate a Godot console/headless executable for GDScript benchmarks."""
    def prefer_main(p: Path) -> Path:
        # The small `godot*.console.exe` wrapper spawns the real Godot process.
        # Measuring the wrapper would report the wrapper's tiny working set, so
        # use the sibling main executable when present (it also prints JSON in
        # headless mode when stdout is piped).
        if p.name.lower().endswith(".console.exe"):
            main = p.with_name(p.name[: -len(".console.exe")] + ".exe")
            if main.is_file():
                return main.resolve()
        return p.resolve()

    if explicit:
        p = Path(explicit).resolve()
        if not p.is_file():
            raise FileNotFoundError(f"explicit Godot executable not found: {p}")
        return prefer_main(p)
    env = os.environ.get("GODOT_BIN")
    if env and Path(env).is_file():
        return Path(env).resolve()
    for name in ("godot", "godot4", "godot_console", "godot4_console"):
        p = shutil.which(name)
        if p:
            return Path(p).resolve()
    # Convenience for a local Godot download on Windows: prefer the console exe
    # (a Godot console wrapper/console build is needed to capture stdout JSON).
    for folder in (Path.home() / "Desktop", Path.home() / "Downloads"):
        if not folder.is_dir():
            continue
        matches = sorted(folder.glob("godot*.console.exe"), key=lambda p: p.stat().st_mtime, reverse=True)
        if not matches:
            matches = sorted(folder.glob("Godot*.exe"), key=lambda p: p.stat().st_mtime, reverse=True)
        if matches:
            return prefer_main(matches[0])
    return None


def make_env(base: dict[str, str] | None = None) -> dict[str, str]:
    env = dict(os.environ if base is None else base)
    clean_gc_env(env)
    return env


def median_of(values: list[float]) -> float | None:
    vals = [v for v in values if v is not None]
    return statistics.median(vals) if vals else None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--n", type=int, default=500_000)
    ap.add_argument("--live", type=int, default=30_000)
    ap.add_argument("--repeats", type=int, default=5)
    ap.add_argument("--workloads", default=",".join(WORKLOADS))
    ap.add_argument("--languages", default=",".join(LANGUAGES))
    ap.add_argument(
        "--jadeer-gc-configs",
        default="default",
        help="comma list: default,disabled (default: default)",
    )
    ap.add_argument("--jadeer-root", default=str(ROOT))
    ap.add_argument("--jadeer-exe", default=None)
    ap.add_argument("--jadeer-vm", default=None)
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("--dotnet", default="dotnet")
    ap.add_argument("--godot", default=None, help="Godot executable for GDScript benchmarks (or GODOT_BIN)")
    ap.add_argument("--out-dir", default=str(HERE / "results"))
    ap.add_argument("--timeout", type=float, default=300.0)
    ap.add_argument("--label", default="")
    args = ap.parse_args()

    workloads = [w.strip() for w in args.workloads.split(",") if w.strip()]
    languages = [l.strip() for l in args.languages.split(",") if l.strip()]
    gc_configs = [c.strip() for c in args.jadeer_gc_configs.split(",") if c.strip()]
    for w in workloads:
        if w not in WORKLOADS:
            ap.error(f"unknown workload: {w}")
    for l in languages:
        if l not in LANGUAGES:
            ap.error(f"unknown language: {l}")
    for c in gc_configs:
        if c not in ("default", "disabled"):
            ap.error(f"unknown Jadeer GC config: {c}")

    root = Path(args.jadeer_root).resolve()
    generated = HERE / "_generated"
    (generated / "jadeer").mkdir(parents=True, exist_ok=True)
    (generated / "csharp").mkdir(parents=True, exist_ok=True)
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    jadeer_exe = jadeer_vm = None
    if "jadeer" in languages:
        jadeer_exe = find_tool(root, "jadeer.exe", args.jadeer_exe)
        jadeer_vm = find_tool(root, "jadeer-vm.exe", args.jadeer_vm)
    py_exe = str(Path(args.python).resolve()) if args.python else sys.executable
    godot_exe = find_godot(args.godot) if "gdscript" in languages else None
    if "gdscript" in languages and godot_exe is None:
        raise SystemExit(
            "GDScript requested but no Godot executable found; pass --godot <godot*.console.exe> or set GODOT_BIN"
        )

    metadata: dict[str, Any] = {
        "timestamp": dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "label": args.label,
        "platform": platform.platform(),
        "machine": platform.machine(),
        "processor": os.environ.get("PROCESSOR_IDENTIFIER", platform.processor()),
        "python": sys.version,
        "python_executable": py_exe,
        "dotnet": None,
        "godot": str(godot_exe) if godot_exe else None,
        "jadeer_exe": str(jadeer_exe) if jadeer_exe else None,
        "jadeer_vm": str(jadeer_vm) if jadeer_vm else None,
        "jadeer_stage1": str(root / "build" / "selfhost" / "stage1.jbc") if "jadeer" in languages else None,
        "n": args.n,
        "live": args.live,
        "repeats": args.repeats,
        "workloads": workloads,
        "languages": languages,
        "jadeer_gc_configs": gc_configs,
    }
    try:
        r = subprocess.run(
            [args.dotnet, "--version"], capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=30
        )
        metadata["dotnet"] = r.stdout.strip() if r.returncode == 0 else None
    except Exception:
        pass
    if godot_exe is not None:
        try:
            r = subprocess.run(
                [str(godot_exe), "--version"], capture_output=True, text=True,
                encoding="utf-8", errors="replace", timeout=30
            )
            metadata["godot_version"] = r.stdout.strip().splitlines()[0] if r.stdout.strip() else None
        except Exception:
            pass

    # Build C# once.
    if "csharp" in languages:
        csproj = HERE / "csharp" / "Benchmark.csproj"
        print(f"[build] {csproj}")
        build = subprocess.run(
            [args.dotnet, "build", str(csproj), "-c", "Release", "-o", str(generated / "csharp"), "--nologo", "-v:q"],
            cwd=str(HERE),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=180,
        )
        if build.returncode != 0:
            print(build.stdout[-4000:])
            print(build.stderr[-4000:], file=sys.stderr)
            raise SystemExit("C# build failed")
        metadata["csharp_dll"] = str(generated / "csharp" / "Benchmark.dll")

    # Generate and compile Jadeer .jde.in templates.
    jadeer_jbc: dict[str, Path] = {}
    if "jadeer" in languages:
        compile_env = make_env()
        compile_env["JADEER_STAGE1"] = str(root / "build" / "selfhost" / "stage1.jbc")
        compile_env["JADEER_VM"] = str(jadeer_vm)
        compile_env["JADEER_SOURCE_ROOT"] = str(root)
        for w in workloads:
            if w in jadeer_jbc:
                continue
            src = HERE / "jadeer" / f"{w}.jde.in"
            text = src.read_text(encoding="utf-8")
            text = text.replace("__N__", str(args.n)).replace("__LIVE__", str(args.live))
            jde = generated / "jadeer" / f"{w}.jde"
            jbc = generated / "jadeer" / f"{w}.jbc"
            jde.write_text(text, encoding="utf-8")
            print(f"[jadeer] build {w}")
            b = subprocess.run(
                [str(jadeer_exe), "build", str(jde), "-o", str(jbc)],
                cwd=str(root),
                env=compile_env,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=300,
            )
            if b.returncode != 0:
                print("stdout:", b.stdout[-2000:])
                print("stderr:", b.stderr[-2000:], file=sys.stderr)
                raise SystemExit(f"Jadeer build failed for {w}")
            jadeer_jbc[w] = jbc
    else:
        for w in workloads:
            jadeer_jbc[w] = generated / "jadeer" / f"{w}.jbc"

    # Build task list: (language, config, workload, command, env-modifier).
    tasks: list[dict[str, Any]] = []
    for w in workloads:
        # C# defaults: Workstation GC, TieredCompilation default ON.
        if "csharp" in languages:
            tasks.append(
                {
                    "language": "csharp",
                    "config": "default",
                    "workload": w,
                    "cmd": [args.dotnet, str(generated / "csharp" / "Benchmark.dll"), w, "--n", str(args.n), "--live", str(args.live)],
                    "cwd": HERE,
                    "env": {**make_env(), "DOTNET_gcServer": "0"},
                }
            )
        if "python" in languages:
            tasks.append(
                {
                    "language": "python",
                    "config": "default",
                    "workload": w,
                    "cmd": [py_exe, str(HERE / "python" / "bench.py"), w, "--n", str(args.n), "--live", str(args.live)],
                    "cwd": HERE,
                    "env": {**make_env(), "PYTHONHASHSEED": "0"},
                }
            )
        if "gdscript" in languages:
            tasks.append(
                {
                    "language": "gdscript",
                    "config": "default",
                    "workload": w,
                    "cmd": [
                        str(godot_exe),
                        "--headless",
                        "--no-header",
                        "--path", str(HERE / "gdscript"),
                        "--script", "res://bench.gd",
                        "--",
                        w, "--n", str(args.n), "--live", str(args.live),
                    ],
                    "cwd": HERE,
                    "env": {**make_env(), "GODOT_SILENCE_ROOT_WARNING": "1"},
                }
            )
        if "jadeer" in languages:
            for cfg in gc_configs:
                env = make_env()
                env["JADEER_GC_DEBUG"] = "stats"
                if cfg == "disabled":
                    env["JADEER_GC_DISABLE"] = "1"
                tasks.append(
                    {
                        "language": "jadeer",
                        "config": cfg,
                        "workload": w,
                        "cmd": [str(jadeer_vm), "--max-steps", "unlimited", str(jadeer_jbc[w])],
                        "cwd": HERE,
                        "env": env,
                    }
                )

    rows: list[dict[str, Any]] = []
    expected = {w: expected_checksum(w, args.n, args.live) for w in workloads}
    for rep in range(1, args.repeats + 1):
        for task in tasks:
            row: dict[str, Any] = {
                "run": rep,
                "language": task["language"],
                "config": task["config"],
                "workload": task["workload"],
                "n": args.n,
                "live": args.live,
            }
            try:
                res = run_process(task["cmd"], task["cwd"], task["env"], args.timeout)
                row.update(
                    {
                        "returncode": res["returncode"],
                        "wall_s": res["wall_s"],
                        "cpu_s": res["cpu_s"],
                        "peak_ws_mib": res["peak_ws_mib"],
                    }
                )
                if task["language"] == "jadeer":
                    checksum = " ".join(res["stdout"].strip().splitlines())
                    stats = parse_jadeer_stats(res["stderr"])
                    row["checksum"] = checksum
                    row["gc"] = stats
                    row["gc_pause_ms"] = stats.get("total_pause_ms")
                    row["gc_max_pause_ms"] = stats.get("max_pause_ms")
                    row["gc_collections"] = stats.get("collections")
                    row["gc_peak_live"] = stats.get("peak_live")
                    row["gc_objects_allocated"] = stats.get("objects")
                    row["gc_bytes_allocated"] = stats.get("bytes")
                else:
                    data = last_json(res["stdout"])
                    row["checksum"] = data.get("checksum")
                    row["work_ms"] = data.get("work_ms")
                    row["gc"] = data
                    if task["language"] == "python":
                        row["gc_pause_ms"] = data.get("gc_pause_ms")
                        row["gc_max_pause_ms"] = data.get("gc_max_pause_ms")
                        row["gc_collections"] = data.get("gc_collections")
                    elif task["language"] == "gdscript":
                        row["gc_pause_ms"] = None
                        row["gc_collections"] = None
                        row["static_memory_used_bytes"] = data.get("static_memory_used_bytes")
                        row["static_memory_peak_bytes"] = data.get("static_memory_peak_bytes")
                        row["object_count"] = data.get("object_count")
                    else:
                        row["gc_pause_ms"] = data.get("gc_total_pause_ms")
                        row["gc_collections"] = None
                        row["gc_gen0"] = data.get("gc_gen0")
                        row["gc_gen1"] = data.get("gc_gen1")
                        row["gc_gen2"] = data.get("gc_gen2")
                        row["gc_allocated_bytes"] = data.get("allocated_bytes")
                row["checksum_ok"] = row.get("checksum") == expected[task["workload"]]
                row["error"] = None if res["returncode"] == 0 and not res["timed_out"] else (
                    "timeout" if res["timed_out"] else f"exit={res['returncode']}"
                )
                if res["returncode"] != 0:
                    row["stderr_tail"] = res["stderr"][-1000:]
            except Exception as exc:
                row["error"] = f"{type(exc).__name__}: {exc}"
                row["traceback"] = traceback.format_exc()
            rows.append(row)
            print(
                f"[{rep}/{args.repeats}] {task['language']:6} {task['config']:8} {task['workload']:16} "
                f"wall={row.get('wall_s', 0):.3f}s ws={row.get('peak_ws_mib')} MiB "
                f"ok={row.get('checksum_ok')} err={row.get('error')}"
            )

    # Aggregate medians by (language, config, workload).
    groups: dict[tuple[str, str, str], list[dict[str, Any]]] = {}
    for row in rows:
        groups.setdefault((row["language"], row["config"], row["workload"]), []).append(row)
    aggregate: list[dict[str, Any]] = []
    for (lang, cfg, w), items in sorted(groups.items()):
        good = [x for x in items if not x.get("error") and x.get("checksum_ok")]
        agg: dict[str, Any] = {
            "language": lang,
            "config": cfg,
            "workload": w,
            "runs": len(items),
            "good_runs": len(good),
            "checksum": expected[w],
            "checksum_ok": all(x.get("checksum_ok") for x in items),
            "error": next((x.get("error") for x in items if x.get("error")), None),
            "wall_s_median": median_of([x.get("wall_s") for x in good]),
            "wall_s_min": min((x["wall_s"] for x in good), default=None),
            "wall_s_max": max((x["wall_s"] for x in good), default=None),
            "peak_ws_mib_median": median_of([x.get("peak_ws_mib") for x in good]),
            "cpu_s_median": median_of([x.get("cpu_s") for x in good]),
            "work_ms_median": median_of([x.get("work_ms") for x in good]),
            "gc_collections_median": median_of([x.get("gc_collections") for x in good]),
            "gc_pause_ms_median": median_of([x.get("gc_pause_ms") for x in good]),
            "gc_max_pause_ms_median": median_of([x.get("gc_max_pause_ms") for x in good]),
            "gc_peak_live_median": median_of([x.get("gc_peak_live") for x in good]),
            "gc_allocated_bytes_median": median_of([x.get("gc_allocated_bytes") for x in good]),
            "static_memory_peak_mib_median": median_of([
                (x["static_memory_peak_bytes"] / (1024 * 1024)) if x.get("static_memory_peak_bytes") is not None else None
                for x in good
            ]),
            "static_memory_used_mib_median": median_of([
                (x["static_memory_used_bytes"] / (1024 * 1024)) if x.get("static_memory_used_bytes") is not None else None
                for x in good
            ]),
            "object_count_median": median_of([x.get("object_count") for x in good]),
            "gc_gen0_median": median_of([x.get("gc_gen0") for x in good]),
            "gc_gen1_median": median_of([x.get("gc_gen1") for x in good]),
            "gc_gen2_median": median_of([x.get("gc_gen2") for x in good]),
            "raw": items,
        }
        aggregate.append(agg)

    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    result_obj = {
        "metadata": metadata,
        "expected_checksums": expected,
        "aggregate": aggregate,
        "raw_runs": rows,
    }
    json_path = out_dir / f"benchmark_{stamp}.json"
    json_path.write_text(json.dumps(result_obj, ensure_ascii=False, indent=2), encoding="utf-8")
    latest = out_dir / "latest.json"
    shutil.copyfile(json_path, latest)

    fields = [
        "run", "language", "config", "workload", "n", "live", "returncode",
        "wall_s", "cpu_s", "peak_ws_mib", "work_ms", "checksum", "checksum_ok",
        "gc_collections", "gc_pause_ms", "gc_max_pause_ms", "gc_peak_live",
        "gc_objects_allocated", "gc_bytes_allocated", "gc_gen0", "gc_gen1", "gc_gen2",
        "static_memory_used_bytes", "static_memory_peak_bytes", "object_count",
        "error",
    ]
    csv_path = out_dir / f"benchmark_{stamp}.csv"
    with csv_path.open("w", newline="", encoding="utf-8") as f:
        wri = csv.DictWriter(f, fieldnames=fields, extrasaction="ignore")
        wri.writeheader()
        for row in rows:
            wri.writerow(row)
    shutil.copyfile(csv_path, out_dir / "latest.csv")

    print("\n=== median summary ===")
    print(f"{'language':8} {'config':8} {'workload':16} {'wall_s':>8} {'peakMiB':>9} {'gc_n':>5} {'gc_pause':>9} {'ok':>5}")
    for a in aggregate:
        print(
            f"{a['language']:8} {a['config']:8} {a['workload']:16} "
            f"{a['wall_s_median'] or 0:8.4f} {a['peak_ws_mib_median'] or 0:9.1f} "
            f"{a['gc_collections_median'] or 0:5.0f} {a['gc_pause_ms_median'] or 0:9.2f} "
            f"{str(a['checksum_ok']):>5}"
        )
    failed = [a for a in aggregate if a["error"] or not a["checksum_ok"]]
    print(f"\nresults: {json_path}\ncsv:     {csv_path}\nlatest:  {latest}")
    if failed:
        print(f"WARNING: {len(failed)} aggregate group(s) failed", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
