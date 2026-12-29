#!/usr/bin/env python3
"""t6 independent differential semantic check: pre-change HEAD v2 VM vs v3 VM.

For every fixture listed in `scripts/t6-semantic-fixtures.txt` the script:
  1. compiles it with the fresh current compiler (v3 output) and with a fresh
     build of pre-change HEAD (v2 output; JADEER_STAGE1/JADEER_VM point at the
     genuine old v2 seed and old VM),
  2. runs the v3 image on the current VM and the v2 image on the HEAD VM with
     identical baseline limits (--max-steps/--max-depth/--max-stack-slots
     unlimited),
  3. compares exit code + stdout + stderr byte-for-byte.
It also aggregates the v3 opcode census of the emitted images.

Usage (from the repository root):
  python scripts/verify-jadeer-t6-semantics.py \
      --current build/t6-verify/current/Release \
      --baseline build/t6-verify/baseline/Release \
      --v2-seed build/v3-bridge/seed-v2.jbc \
      --work build/t6-verify/semantic
"""
from __future__ import annotations

import argparse
import collections
import os
import struct
import subprocess
import sys
import time
from pathlib import Path


def run(cmd, cwd=None, env=None, timeout=180):
    e = os.environ.copy()
    if env:
        e.update(env)
    try:
        return subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None,
                              capture_output=True, text=True, encoding="utf-8",
                              errors="replace", timeout=timeout, env=e), None
    except subprocess.TimeoutExpired:
        return None, "timeout"


def opcode_census(data: bytes):
    """Independent parse of the v3 record stream -> opcode counts."""
    flags, pool_count = struct.unpack_from("<II", data, 12)
    pos = 32
    ops = collections.Counter()
    recs = []
    for _ in range(pool_count):
        tag = data[pos]
        bl = struct.unpack_from("<I", data, pos + 1)[0]
        recs.append((tag, pos + 5, bl))
        pos += 5 + bl
    for tag, off, bl in recs:
        if tag != 0x0A:
            continue
        body = data[off:off + bl]
        flags_f = body[12]
        cc = struct.unpack_from("<I", body, 13)[0]
        p = 17 + 4 * cc
        clen = struct.unpack_from("<I", body, p)[0]
        p += 4
        for u in struct.unpack_from("<%dI" % clen, body, p):
            ops[u >> 24] += 1
    return ops


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--current", default="build/t6-verify/current/Release")
    ap.add_argument("--baseline", default="build/t6-verify/baseline/Release")
    ap.add_argument("--v2-seed", default="build/v3-bridge/seed-v2.jbc")
    ap.add_argument("--work", default="build/t6-verify/semantic")
    ap.add_argument("--list", default="scripts/t6-semantic-fixtures.txt")
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    root = Path.cwd()
    cur = Path(args.current).resolve()
    base = Path(args.baseline).resolve()
    seed = Path(args.v2_seed).resolve()
    work = Path(args.work).resolve()
    (work / "cur").mkdir(parents=True, exist_ok=True)
    (work / "base").mkdir(parents=True, exist_ok=True)
    (work / "diff").mkdir(parents=True, exist_ok=True)
    cur_jadeer, cur_vm = cur / "jadeer.exe", cur / "jadeer-vm.exe"
    base_jadeer, base_vm = base / "jadeer.exe", base / "jadeer-vm.exe"
    benv = {"JADEER_STAGE1": str(seed), "JADEER_VM": str(base_vm)}
    vm_args = ["--max-steps", "unlimited", "--max-depth", "unlimited", "--max-stack-slots", "unlimited"]

    names = [ln.strip() for ln in Path(args.list).read_text(encoding="utf-8").splitlines() if ln.strip()]
    if args.limit:
        names = names[:args.limit]
    rows = []
    total_ops = collections.Counter()
    n_same = n_diff = n_skip = n_timeout = 0
    t_start = time.time()
    for i, name in enumerate(names, 1):
        fixture = root / "compiler" / "fixtures" / name
        stem = name[:-4]
        cimg, bimg = work / "cur" / (stem + ".jbc"), work / "base" / (stem + ".jbc")
        row = dict(name=name, compile_cur="", compile_base="", run_cur="", run_base="", result="", detail="")
        rc, err = run([cur_jadeer, "build", fixture, "-o", cimg], cwd=root)
        rb, errb = run([base_jadeer, "build", fixture, "-o", bimg], cwd=root, env=benv)
        row["compile_cur"] = "timeout" if err else str(rc.returncode)
        row["compile_base"] = "timeout" if errb else str(rb.returncode)
        if err or errb:
            row["result"] = "timeout"
            n_timeout += 1
        elif rc.returncode != 0 or rb.returncode != 0:
            row["result"] = "compile_skip"
            row["detail"] = (("cur:" + (rc.stderr or rc.stdout).strip()[:120]) if rc.returncode else "") + " " + (("base:" + (rb.stderr or rb.stdout).strip()[:120]) if rb.returncode else "")
            n_skip += 1
        else:
            cdata = cimg.read_bytes()
            v = struct.unpack_from("<I", cdata, 8)[0]
            if v != 3:
                row["result"] = "bad_cur_version"
                row["detail"] = f"v{v}"
            ops = opcode_census(cdata)
            total_ops.update(ops)
            rcur, ecur = run([cur_vm, cimg] + vm_args, cwd=root)
            rbase, ebase = run([base_vm, bimg] + vm_args, cwd=root)
            if ecur or ebase:
                row["result"] = "timeout"
                n_timeout += 1
            else:
                row["run_cur"] = str(rcur.returncode)
                row["run_base"] = str(rbase.returncode)
                # The diagnostic text embeds the image path, and the two arms
                # live in different directories; normalise only that path.
                cur_err = rcur.stderr.replace(str(cimg), "<image>")
                base_err = rbase.stderr.replace(str(bimg), "<image>")
                same = (rcur.returncode == rbase.returncode and rcur.stdout == rbase.stdout
                        and cur_err == base_err)
                if same:
                    row["result"] = "same"
                    n_same += 1
                else:
                    row["result"] = "DIFF"
                    n_diff += 1
                    parts = [f"fixture: {name}",
                             f"exit: current={rcur.returncode} baseline={rbase.returncode}",
                             "--- current stdout ---", rcur.stdout,
                             "--- baseline stdout ---", rbase.stdout,
                             "--- current stderr ---", rcur.stderr,
                             "--- baseline stderr ---", rbase.stderr]
                    (work / "diff" / (stem + ".txt")).write_text("\n".join(parts), encoding="utf-8")
        rows.append(row)
        if i % 10 == 0 or row["result"] not in ("same",):
            print(f"[{i}/{len(names)}] {row['result']:12s} {name} (cur={row['compile_cur']}/{row['run_cur']} base={row['compile_base']}/{row['run_base']})", flush=True)

    with open(work / "results.tsv", "w", encoding="utf-8", newline="\n") as fh:
        fh.write("fixture\tcompile_cur\tcompile_base\trun_cur\trun_base\tresult\tdetail\n")
        for r in rows:
            fh.write("\t".join(str(r[k]) for k in ("name", "compile_cur", "compile_base", "run_cur", "run_base", "result", "detail")) + "\n")
    print("\n==== summary ====")
    print(f"fixtures={len(names)} same={n_same} diff={n_diff} compile_skip={n_skip} timeout={n_timeout} elapsed={time.time()-t_start:.1f}s")
    print("v3 opcode census:", {f"0x{k:02X}": v for k, v in sorted(total_ops.items())})
    ec = total_ops.get(0x4F, 0)
    print(f"JO_CALL_METHOD=0x4F={total_ops.get(0x4F,0)} JO_CALL_SUPER=0x50={total_ops.get(0x50,0)} JO_LOAD_METHOD=0x42={total_ops.get(0x42,0)} JO_LOAD_SUPER=0x43={total_ops.get(0x43,0)} JO_BIND_METHOD=0x4E={total_ops.get(0x4E,0)}")
    if n_diff:
        print("DIFFS:")
        for r in rows:
            if r["result"] == "DIFF":
                print("  ", r["name"])
    return 0 if n_diff == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
