#!/usr/bin/env python3
"""Cross-language benchmark workloads for the Jadeer benchmark suite.

Run: python benchmark/python/bench.py <workload> --n <N> --live <LIVE>

The program prints one JSON object to stdout. GC statistics are for CPython:
`gc.collections` and `gc.pause_ms` count cyclic-GC runs through gc.callbacks;
reference-count deallocations happen outside that callback and are not timed
as pauses. See benchmark/README.md for interpretation notes.
"""
from __future__ import annotations

import argparse
import gc
import json
import platform
import sys
import time


_gc_start = 0.0
_gc_pauses_ms: list[float] = []
_gc_events: list[int] = []


def _gc_callback(phase: str, info: dict) -> None:
    global _gc_start
    if phase == "start":
        _gc_start = time.perf_counter()
    elif phase == "stop":
        now = time.perf_counter()
        _gc_pauses_ms.append((now - _gc_start) * 1000.0)
        _gc_events.append(int(info.get("generation", 0)))


class Box:
    __slots__ = ("v",)

    def __init__(self, v: int) -> None:
        self.v = v


def closure_churn(n: int, live: int) -> str:
    acc = 0
    i = 0
    while i < n:
        x = i
        f = lambda y: x + y  # noqa: E731 - deliberately allocates a function object per iteration
        acc += f(1)
        i += 1
    return str(acc)


def container_churn(n: int, live: int) -> str:
    acc = 0
    i = 0
    while i < n:
        a = [i, i + 1, i + 2]
        d = {"k": i}
        acc += a[1] + d["k"]
        i += 1
    return str(acc)


def string_churn(n: int, live: int) -> str:
    base = "abcdefghij"
    acc = 0
    i = 0
    while i < n:
        s = base + base
        t = s + base
        acc += len(t)
        i += 1
    return str(acc)


def retained_churn(n: int, live: int) -> str:
    keep = []
    acc = 0
    i = 0
    while i < n:
        x = i
        f = lambda y: x + y  # noqa: E731
        acc += f(1)
        if i % 64 == 0:
            keep.append(f)
        i += 1
    return f"{acc} {len(keep)}"


def live_set_churn(n: int, live_count: int) -> str:
    live = [Box(i) for i in range(live_count)]
    acc = 0
    i = 0
    while i < n:
        t = [i, i + 1]
        b = live[i % live_count]
        acc += t[0] + b.v
        i += 1
    return str(acc)


def cpu_loop(n: int, live: int) -> str:
    acc = 0
    i = 0
    while i < n:
        acc += (i * 7 + 3) % 1000003
        i += 1
    return str(acc)


WORKLOADS = {
    "closure_churn": closure_churn,
    "container_churn": container_churn,
    "string_churn": string_churn,
    "retained_churn": retained_churn,
    "live_set_churn": live_set_churn,
    "cpu_loop": cpu_loop,
}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("workload", choices=sorted(WORKLOADS))
    ap.add_argument("--n", type=int, default=500_000)
    ap.add_argument("--live", type=int, default=30_000)
    a = ap.parse_args()
    if a.n <= 0 or a.live <= 0:
        ap.error("--n and --live must be positive")

    gc.collect()
    before = gc.get_stats()
    _gc_pauses_ms.clear()
    _gc_events.clear()
    gc.callbacks.append(_gc_callback)
    started = time.perf_counter()
    checksum = WORKLOADS[a.workload](a.n, a.live)
    elapsed = time.perf_counter() - started
    gc.callbacks.remove(_gc_callback)
    after = gc.get_stats()

    collections = sum(int(x.get("collections", 0)) for x in after) - sum(
        int(x.get("collections", 0)) for x in before
    )
    result = {
        "language": "python",
        "runtime": f"{platform.python_implementation()} {platform.python_version()}",
        "arch": platform.machine(),
        "workload": a.workload,
        "n": a.n,
        "live": a.live,
        "checksum": checksum,
        "work_ms": elapsed * 1000.0,
        "gc_collections": collections,
        "gc_events": len(_gc_events),
        "gc_pause_ms": sum(_gc_pauses_ms),
        "gc_max_pause_ms": max(_gc_pauses_ms) if _gc_pauses_ms else 0.0,
        "gc_enabled": gc.isenabled(),
        "gc_threshold": list(gc.get_threshold()),
    }
    print(json.dumps(result, separators=(",", ":")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
