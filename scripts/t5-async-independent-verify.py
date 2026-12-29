#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t5 independent verification of Jadeer native async/await + event loop.

This runner is intentionally separate from the t2/t3/t4 self-test gates:
  * it compiles NEW .jde fixtures with the real ``jadeer`` CLI and runs them
    with the real ``jadeer-vm`` (and via ``jadeer run``) asserting exact
    rc / stdout / stderr and deterministic repetition;
  * it parses fresh .jbc v3 images with its own minimal reader to assert the
    wrapper / $async-body / JO_AWAIT / spawn (try_start before its argument)
    bytecode shape;
  * it checks the seven new sema diagnostic codes through ``jadeer check`` and
    the determinism of the diagnostics JSON;
  * it checks an old-compiler image still runs on the new runtime.

Fixtures: runtime-native/tests/async-independent/*.jde
Runtime C-level checks (layout counters, timers, GC roots): see
runtime-native/tests/async-independent/t5_async_runtime_independent.c, built and
run by scripts/t5-async-independent-verify.ps1.

Usage (repo root):
    python scripts/t5-async-independent-verify.py
    python scripts/t5-async-independent-verify.py --jadeer build/Release/jadeer.exe \
        --vm build/Release/jadeer-vm.exe --baseline build/async-t2-stage0.jbc
Exit code 0 means every check passed.
"""

import argparse
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
FIX = os.path.join(ROOT, "runtime-native", "tests", "async-independent")

BC_STRING = 0x04
BC_OBJECT = 0x09
BC_FUNCTION = 0x0A
BC_HOST_BUILTIN = 0x0C

JO_LOAD_CONST = 0x04
JO_LOAD_LOCAL = 0x07
JO_JUMP_IF_TRUE = 0x0B
JO_CALL = 0x13
JO_RET = 0x14
JO_AWAIT = 0x17

CHECKS = 0
FAILS = []


def check(cond, label, detail=""):
    global CHECKS
    CHECKS += 1
    if not cond:
        FAILS.append(label + ((" :: " + detail) if detail else ""))
        print("FAIL %s%s" % (label, (" :: " + detail) if detail else ""))
    return cond


def run(cmd, env=None, timeout=60):
    t0 = time.time()
    try:
        p = subprocess.run(cmd, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=timeout)
        return p, time.time() - t0
    except subprocess.TimeoutExpired:
        return None, time.time() - t0


def text(b):
    return b.decode("utf-8", "replace")


def show(p):
    if p is None:
        return "<timeout>"
    return "rc=%d out=%r err=%r" % (p.returncode, text(p.stdout)[:300],
                                    text(p.stderr)[:300])


# --------------------------------------------------------------- .jbc reader

def load_jbc(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:8] != b"JADEERBC":
        raise AssertionError("bad magic in " + path)
    version, _flags, count, root, _a, _b = struct.unpack_from("<6I", data, 8)
    if version != 3:
        raise AssertionError("unexpected .jbc version %d in %s" % (version, path))
    off = 8 + 24
    recs = []
    for _ in range(count):
        tag = data[off]
        ln = struct.unpack_from("<I", data, off + 1)[0]
        body = data[off + 5:off + 5 + ln]
        off += 5 + ln
        recs.append((tag, body))
    # v3 images with the checksum flag carry an 8-byte trailer after the
    # record stream (header flag bit 0); anything else is malformed.
    if off > len(data) or (off != len(data) and _flags & 1 and len(data) - off != 8):
        raise AssertionError("trailing bytes in .jbc: %d of %d records parsed" % (off, len(data)))
    return root, recs


def u32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def jstr(recs, ref):
    tag, body = recs[ref]
    if tag != BC_STRING:
        raise AssertionError("record %d is not a string (tag %#x)" % (ref, tag))
    n = u32(body, 0)
    return body[4:4 + n].decode("utf-8")


def parse_function(recs, ref):
    tag, b = recs[ref]
    if tag != BC_FUNCTION:
        raise AssertionError("record %d is not a BYTECODE_FN (tag %#x)" % (ref, tag))
    o = 0
    name_ref = u32(b, o); o += 4
    arity = u32(b, o); o += 4
    locals_ = u32(b, o); o += 4
    flags = b[o]; o += 1
    nconst = u32(b, o); o += 4
    consts = list(struct.unpack_from("<%dI" % nconst, b, o)); o += 4 * nconst
    ncode = u32(b, o); o += 4
    code = list(struct.unpack_from("<%dI" % ncode, b, o)); o += 4 * ncode
    if flags & 2:
        o += 4 * ncode
    nex = u32(b, o); o += 4
    o += 20 * nex
    if flags & 4:
        o += 4
    if o != len(b):
        raise AssertionError("function record %d size mismatch" % ref)
    return {
        "ref": ref, "name": jstr(recs, name_ref), "arity": arity,
        "locals": locals_, "flags": flags, "consts": consts,
        "ops": [(c >> 24, c & 0xFFFFFF) for c in code], "ex_count": nex,
    }


def parse_module(recs, root):
    tag, b = recs[root]
    if tag != BC_OBJECT or b[0] != 0x03:
        raise AssertionError("root record is not a module record")
    o = 1
    name = jstr(recs, u32(b, o)); o += 4
    nfn = u32(b, o); o += 4
    fns = list(struct.unpack_from("<%dI" % nfn, b, o)); o += 4 * nfn
    ng = u32(b, o); o += 4
    globals_ = [jstr(recs, u32(b, o + 4 * i)) for i in range(ng)]
    return name, fns, globals_


def builtin_name(recs, ref):
    tag, b = recs[ref]
    if tag != BC_HOST_BUILTIN:
        return None
    return jstr(recs, u32(b, 0))


# ----------------------------------------------------------- program cases
# Exact expectations derived from the contract (not from observed output):
#   section 2 (await/spawn/lazy/Task), 6.7 traces A/B, 6.4 drain rules,
#   E-ASY-03/04/05/06/07.
CASES = [
    dict(id="T5-E2E-01", file="t5_await_flow.jde", rc=0,
         out="consume 8 5\n[5, 7] 1 10 5 5\n", err=""),
    dict(id="T5-E2E-02", file="t5_await_finally_return.jde", rc=0,
         out="fin1\nfin2\nv 41\n", err=""),
    dict(id="T5-E2E-03", file="t5_await_chain.jde", rc=0,
         out="b-fin\nb-fin2\ncaught boom\nouter boom\nafter\n", err=""),
    dict(id="T5-E2E-04", file="t5_await_repeat_failure.jde", rc=0,
         out="first same\nsecond same\nend\n", err=""),
    dict(id="T5-E2E-05", file="t5_timer_order.jde", rc=0,
         out="M0\nL1\nE1\nX1\nZ1\nM1\nZ2\nE2\nX2\nL2\n", err="", twice=True),
    dict(id="T5-E2E-06", file="t5_sample_yield.jde", rc=0,
         out="A1\nB1\nM\nA2\nB2\n", err="", twice=True),
    dict(id="T5-E2E-07", file="t5_spawn_states.jde", rc=0,
         out="dup\nworker-start\nworker-end\nafter-done\ntimed\nimmediate-twice\nend\n",
         err="", twice=True),
    dict(id="T5-E2E-08", file="t5_lazy_identity.jde", rc=0,
         out="false\ntrue\n<task>\n[<task>, <task>]\nspawned\nnever-ran\ntrue\ndone\n",
         err=""),
    dict(id="T5-E2E-09", file="t5_drain_sync_main.jde", rc=0,
         out="main-done\nlate\n", err=""),
    dict(id="T5-E2E-10", file="t5_main_fail_no_drain.jde", rc=1,
         out="before-raise\n", err_prefix="Uncaught ValueError: main-boom\n",
         err_contains=["\n  at ", "main$async"], err_absent=["BG-RAN", "Traceback"]),
    dict(id="T5-E2E-11", file="t5_deadlock_cycle.jde", rc=5, out="",
         err_exact="jadeer-vm: runtime error deadlock at main$async:0\n"),
    dict(id="T5-E2E-12", file="t5_deadlock_self.jde", rc=5, out="",
         err_exact="jadeer-vm: runtime error deadlock at main$async:0\n"),
    dict(id="T5-E2E-13", file="t5_yield_forever.jde", rc=5, out="",
         vm_args=["--max-steps", "200"],
         err_prefix="jadeer-vm: runtime error step-limit at ", twice=True),
    dict(id="T5-E2E-14", file="t5_yield_pair_forever.jde", rc=5, out="",
         vm_args=["--max-steps", "500"],
         err_prefix="jadeer-vm: runtime error step-limit at ", twice=True),
    dict(id="T5-E2E-15", file="t5_sleep0_forever.jde", rc=5, out="",
         vm_args=["--max-steps", "300"],
         err_prefix="jadeer-vm: runtime error step-limit at ", twice=True),
    dict(id="T5-E2E-16", file="t5_uncaught_across_await.jde", rc=1,
         out="before\ncleanup\n", err_prefix="Uncaught ValueError: async boom\n",
         err_contains=["\n  at ", "main$async"], err_absent=["Traceback"]),
    dict(id="T5-E2E-17", file="t5_negative_sleep.jde", rc=0,
         out="neg-ok\nzero-ok\n", err=""),
    dict(id="T5-E2E-18", file="t5_virtual_time.jde", rc=0, out="virtual-ok\n",
         err="", wall_limit=3.0, twice=True),
    dict(id="T5-E2E-19", file="t5_dispatch_coroutines.jde", rc=0,
         out="11\n21\n9\n4\n2\n2\n", err=""),
    dict(id="T5-E2E-20", file="t5_generic_task.jde", rc=0, out="5\n7\n11\n", err=""),
    dict(id="T5-E2E-21", file="t5_gc_churn.jde", rc=0,
         out="dup-caught\nw 1\nw 2\nw 3\nfin 5\nfinv 7\nmain-done\n"
             "w-end 1 39\nw-end 2 39\nw-end 3 39\n",
         err="", twice=True, gc_env=True),
]

NEG_CHECKS = [
    ("t5_check_task_discarded.jde", "TaskDiscarded"),
    ("t5_check_await_target.jde", "InvalidAwaitTarget"),
    ("t5_check_await_placement.jde", "InvalidAwaitPlacement"),
    ("t5_check_async_modifier.jde", "AsyncModifierNotAllowed"),
    ("t5_check_coroutine_out.jde", "CoroutineOutParameter"),
    ("t5_check_coroutine_variadic.jde", "CoroutineVariadicUnsupported"),
    ("t5_check_override_mismatch.jde", "OverrideCoroutineMismatch"),
    ("t5_check_unresolved_import.jde", "UnresolvedImportName"),
    ("t5_check_import_module.jde", "UnsupportedSemanticFeature(StdNamespace)"),
    ("t5_check_spawn_typearg.jde", "TypeArgumentCount"),
]


def match_expect(case, label, p, wall):
    check(p is not None, label + " did not time out")
    if p is None:
        return
    check(p.returncode == case["rc"], label + " rc",
          "expected %d got %d (%r)" % (case["rc"], p.returncode, text(p.stderr)[:200]))
    check(text(p.stdout) == case["out"], label + " stdout",
          "expected %r got %r" % (case["out"], text(p.stdout)))
    err = text(p.stderr)
    if case.get("err_exact") is not None:
        check(err == case["err_exact"], label + " stderr exact",
              "expected %r got %r" % (case["err_exact"], err))
    if case.get("err_prefix") is not None:
        check(err.startswith(case["err_prefix"]), label + " stderr prefix",
              "expected prefix %r got %r" % (case["err_prefix"], err))
    if case.get("err") is not None:
        check(err == case["err"], label + " stderr empty/exact",
              "expected %r got %r" % (case["err"], err))
    for needle in case.get("err_contains", []):
        check(needle in err, label + " stderr contains %r" % needle, err[:200])
    for needle in case.get("err_absent", []):
        check(needle not in err, label + " stderr excludes %r" % needle, err[:200])
    lim = case.get("wall_limit")
    if lim is not None:
        check(wall < lim, label + " wall time < %.1fs" % lim,
              "took %.3fs" % wall)


def check_shape_await_flow(jbc_path):
    root, recs = load_jbc(jbc_path)
    _mname, mod_refs, _g = parse_module(recs, root)
    mod = {parse_function(recs, r)["name"]: parse_function(recs, r) for r in mod_refs}
    expected = ["val", "flag", "make", "nest", "consume", "main"]
    check(sorted(mod) == sorted(expected), "T5-SHAPE-01 module table is the visible names only",
          repr(sorted(mod)))
    check(all(not n.endswith("$async") for n in mod), "T5-SHAPE-02 no $async in module table")
    all_fns = [parse_function(recs, r) for r, (tag, _b) in enumerate(recs)
               if tag == BC_FUNCTION]
    bodies = {f["name"]: f for f in all_fns if f["ref"] not in mod_refs}
    check(sorted(bodies) == ["flag$async", "main$async", "nest$async", "val$async"],
          "T5-SHAPE-03 synthetic bodies for the four coroutines only", repr(sorted(bodies)))
    for name in ("val", "flag", "nest", "main"):
        w = mod[name]
        body = bodies[name + "$async"]
        params = w["arity"]
        expected_ops = ([(JO_LOAD_CONST, 0), (JO_LOAD_CONST, 1)]
                        + [(JO_LOAD_LOCAL, i) for i in range(params)]
                        + [(JO_CALL, params + 1), (JO_RET, 0)])
        check(w["ops"] == expected_ops, "T5-SHAPE-04 %s wrapper shape" % name,
              repr(w["ops"]))
        check(w["ex_count"] == 0, "T5-SHAPE-05 %s wrapper has no exception table" % name)
        check(len(w["consts"]) == 2 and
              builtin_name(recs, w["consts"][0]) == "async.new_task",
              "T5-SHAPE-06 %s wrapper calls async.new_task" % name)
        check(w["consts"][1] == body["ref"], "T5-SHAPE-07 %s wrapper references its body" % name)
        check(body["arity"] == params, "T5-SHAPE-08 %s body arity matches wrapper" % name)
        check((JO_AWAIT, 0) in body["ops"], "T5-SHAPE-09 %s body contains JO_AWAIT 0" % name,
              repr(body["ops"]))
        check(body["ref"] not in mod_refs, "T5-SHAPE-10 %s body is not exported" % name)
    for sync_name in ("make", "consume"):
        w = mod[sync_name]
        check(all(op != JO_AWAIT for op, _a in w["ops"]),
              "T5-SHAPE-11 %s stays a synchronous function (no JO_AWAIT)" % sync_name)
        check((sync_name + "$async") not in bodies,
              "T5-SHAPE-12 %s has no synthetic body" % sync_name)
    print("T5-SHAPE await_flow wrapper/body shape: %d checks so far" % CHECKS)


def check_shape_spawn(jbc_path):
    root, recs = load_jbc(jbc_path)
    _mname, mod_refs, _g = parse_module(recs, root)
    mod = {parse_function(recs, r)["name"]: parse_function(recs, r) for r in mod_refs}
    check("main" in mod, "T5-SPAWN-01 main wrapper present")
    w = mod["main"]
    body = parse_function(recs, w["consts"][1])
    check(body["name"] == "main$async", "T5-SPAWN-02 main wrapper body is main$async")
    try_ids = [i for i, ref in enumerate(body["consts"])
               if builtin_name(recs, ref) == "async.try_start"]
    check(len(try_ids) == 1, "T5-SPAWN-03 try_start is a body constant", repr(try_ids))
    ops = body["ops"]
    hits = 0
    bad = 0
    for i, (op, arg) in enumerate(ops):
        if op == JO_LOAD_CONST and arg in try_ids:
            if (i + 3 < len(ops) and ops[i + 1][0] == JO_LOAD_LOCAL and
                    ops[i + 2] == (JO_CALL, 1) and ops[i + 3][0] == JO_JUMP_IF_TRUE):
                hits += 1
            else:
                bad += 1
    check(bad == 0, "T5-SPAWN-04 every try_start LOAD_CONST is followed by [arg][CALL 1][JUMP_IF_TRUE]",
          "bad=%d ops=%r" % (bad, ops[:80]))
    check(hits == 6, "T5-SPAWN-05 six spawn sites use [try_start][LOAD_LOCAL][CALL 1][JUMP_IF_TRUE]",
          "hits=%d" % hits)
    print("T5-SHAPE spawn callee-first shape: %d checks so far" % CHECKS)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jadeer", default=os.path.join(ROOT, "build", "Release", "jadeer.exe"))
    ap.add_argument("--vm", default=os.path.join(ROOT, "build", "Release", "jadeer-vm.exe"))
    ap.add_argument("--jbc", default=os.path.join(ROOT, "build", "Release", "jadeer-jbc.exe"))
    ap.add_argument("--stage1", default=os.path.join(ROOT, "build", "selfhost", "stage1.jbc"))
    ap.add_argument("--baseline", default=os.path.join(ROOT, "build", "async-t2-stage0.jbc"))
    ap.add_argument("--harness",
                    default=os.path.join(ROOT, "build", "t5-verify",
                                         "t5_async_runtime_independent.exe"))
    ap.add_argument("--work", default=None)
    args = ap.parse_args()
    for name, p in (("jadeer", args.jadeer), ("jadeer-vm", args.vm),
                    ("jadeer-jbc", args.jbc), ("stage1.jbc", args.stage1)):
        if not os.path.isfile(p):
            print("missing %s: %s" % (name, p))
            return 2

    work = args.work or tempfile.mkdtemp(prefix="t5-async-")
    os.makedirs(work, exist_ok=True)
    base_env = dict(os.environ)
    base_env["JADEER_VM"] = args.vm
    base_env["JADEER_STAGE1"] = args.stage1

    def build(src, jbc, env):
        return run([args.jadeer, "build", src, "-o", jbc], env=env)

    # ---- E2E cases: jadeer run == direct jadeer-vm on the same image ----------
    for case in CASES:
        cid = case["id"]
        src = os.path.join(FIX, case["file"])
        jbc = os.path.join(work, case["file"][:-4] + ".jbc")
        bp, _ = build(src, jbc, base_env)
        check(bp is not None and bp.returncode == 0, cid + " build rc 0", show(bp))
        if bp is None or bp.returncode != 0:
            continue
        vp, wall = run([args.vm, jbc] + case.get("vm_args", []), timeout=30)
        match_expect(case, cid + " [jadeer-vm]", vp, wall)
        if vp is None:
            continue
        if case.get("twice"):
            vp2, _ = run([args.vm, jbc] + case.get("vm_args", []), timeout=30)
            check(vp2 is not None and vp2.returncode == vp.returncode and
                  vp2.stdout == vp.stdout and vp2.stderr == vp.stderr,
                  cid + " deterministic second jadeer-vm run")
        if case.get("gc_env"):
            genv = dict(base_env)
            genv["JADEER_GC_THRESHOLD"] = "1"
            genv["JADEER_GC_BYTES"] = "1"
            gp, _ = run([args.vm, jbc], env=genv, timeout=60)
            check(gp is not None and gp.returncode == vp.returncode and
                  gp.stdout == vp.stdout and gp.stderr == vp.stderr,
                  cid + " identical result with JADEER_GC_THRESHOLD=1/BYTES=1",
                  show(gp))
            genv["JADEER_GC_DEBUG"] = "stats"
            gd, _ = run([args.vm, jbc], env=genv, timeout=60)
            check(gd is not None and gd.returncode == 0 and gd.stdout == vp.stdout and
                  b"gc collections=" in gd.stderr,
                  cid + " aggressive-GC stats observable (collections > 0)", show(gd))
        if not case.get("vm_args"):
            rp, _ = run([args.jadeer, "run", src], env=base_env, timeout=60)
            check(rp is not None and rp.returncode == vp.returncode and
                  rp.stdout == vp.stdout and rp.stderr == vp.stderr,
                  cid + " jadeer run == jadeer-vm (E-ASY-08)",
                  "run=%s vm=%s" % (show(rp), show(vp)))
        # Every freshly built async image must validate.
        jp, _ = run([args.jbc, "validate", jbc], timeout=60)
        check(jp is not None and jp.returncode == 0, cid + " jadeer-jbc validate rc 0", show(jp))
        print("PASS %s %s" % (cid, case["file"]))

    # ---- --entry <coroutine>: adopt the wrapper's Task; main is not run ------
    src = os.path.join(FIX, "t5_entry_worker.jde")
    jbc = os.path.join(work, "t5_entry_worker.jbc")
    bp, _ = build(src, jbc, base_env)
    check(bp is not None and bp.returncode == 0, "T5-ENTRY-01 build rc 0", show(bp))
    ep, _ = run([args.vm, jbc, "--entry", "worker"], timeout=30)
    check(ep is not None and ep.returncode == 0 and
          text(ep.stdout) == "worker-start\nworker-end\n" and ep.stderr == b"",
          "T5-ENTRY-02 --entry worker adopts the Task", show(ep))
    dp, _ = run([args.vm, jbc], timeout=30)
    check(dp is not None and dp.returncode == 0 and
          text(dp.stdout) == "main-should-not-run\n" and dp.stderr == b"",
          "T5-ENTRY-03 default main still works", show(dp))
    print("PASS T5-ENTRY coroutine --entry adopt")

    # ---- E-ASY-12 --no-builtins: async image fails at load with rc 3 ---------
    nose = os.path.join(work, "nobuiltins.jbc")
    bp, _ = build(os.path.join(FIX, "t5_sample_yield.jde"), nose, base_env)
    check(bp is not None and bp.returncode == 0, "T5-NOB-01 build rc 0", show(bp))
    np_, _ = run([args.vm, nose, "--no-builtins"], timeout=30)
    check(np_ is not None and np_.returncode == 3 and np_.stdout == b"" and
          b"missing builtin" in np_.stderr and b"cannot load module" in np_.stderr,
          "T5-NOB-02 --no-builtins async image load failure is rc 3, not a crash",
          show(np_))
    print("PASS T5-NOB --no-builtins load failure")

    # ---- check negatives: seven new codes render, compile fails rc 4, no exec -
    # NOTE: contract E-ASY-10 says "exit 1 / semantic[Code] + caret"; the
    # established CLI diagnostics contract (docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md)
    # freezes compile failure as rc 4 and `path:line:col: error[sema:Code]: msg`.
    # The implementation follows the established CLI contract; this is recorded
    # in the t5 report as a contract-text discrepancy for the reviewer.
    for fname, code in NEG_CHECKS:
        src = os.path.join(FIX, fname)
        d1 = os.path.join(work, fname + ".1.json")
        d2 = os.path.join(work, fname + ".2.json")
        p1, _ = run([args.jadeer, "check", src, "--diagnostics-json", d1], env=base_env)
        p2, _ = run([args.jadeer, "check", src, "--diagnostics-json", d2], env=base_env)
        check(p1 is not None and p1.returncode == 4, "T5-CHECK %s rc 4" % code, show(p1))
        if p1 is None:
            continue
        check(p1.stdout == b"", "T5-CHECK %s stdout empty" % code)
        needle = "error[sema:%s]" % code
        check(needle in text(p1.stderr), "T5-CHECK %s rendered as %s" % (code, needle),
              text(p1.stderr)[:300])
        check("jadeer: compilation failed:" in text(p1.stderr),
              "T5-CHECK %s summary line" % code)
        check(p2 is not None and p2.returncode == p1.returncode and
              p2.stdout == p1.stdout and p2.stderr == p1.stderr,
              "T5-CHECK %s deterministic stderr across two runs" % code)
        try:
            j1 = open(d1, "rb").read()
            j2 = open(d2, "rb").read()
            doc = json.loads(j1.decode("utf-8"))
            codes = [d.get("code") for d in doc.get("diagnostics", [])]
            check(j1 == j2, "T5-CHECK %s diagnostics JSON byte-identical" % code)
            check(code in codes, "T5-CHECK %s in diagnostics JSON" % code, repr(codes))
        except (OSError, ValueError) as exc:
            check(False, "T5-CHECK %s diagnostics JSON readable" % code, str(exc))
        print("PASS T5-CHECK %s -> %s" % (code, fname))

    # clean check: rc 0, stderr empty, stdout `jadeer: check ok: <entry>` / --json ok
    clean = os.path.join(FIX, "t5_await_flow.jde")
    cp, _ = run([args.jadeer, "check", clean], env=base_env)
    check(cp is not None and cp.returncode == 0 and cp.stderr == b"" and
          text(cp.stdout).startswith("jadeer: check ok: "),
          "T5-CHECK clean check rc 0 with ok line", show(cp))
    cj, _ = run([args.jadeer, "check", clean, "--json"], env=base_env)
    try:
        ok = cj is not None and cj.returncode == 0 and cj.stderr == b"" and \
            json.loads(cj.stdout.decode("utf-8")).get("ok") is True
    except ValueError:
        ok = False
    check(ok, "T5-CHECK clean check --json ok=true, stderr empty", show(cj))
    print("PASS T5-CHECK clean check")

    # ---- bytecode shape: wrapper/body/JO_AWAIT + spawn callee-first ----------
    try:
        check_shape_await_flow(os.path.join(work, "t5_await_flow.jbc"))
        check_shape_spawn(os.path.join(work, "t5_spawn_states.jbc"))
    except AssertionError as exc:
        check(False, "T5-SHAPE parser assertion", str(exc))

    # ---- G-ASY-01: whole program under j_gc_set_stress(true) ------------------
    # The C harness (argv mode) loads the freshly compiled t5_gc_churn.jbc, runs
    # it through j_async_run_main with j_gc_set_stress(true), and checks the
    # object count returns to the post-load baseline (no leak).
    churn_jbc = os.path.join(work, "t5_gc_churn.jbc")
    churn_out = ("dup-caught\nw 1\nw 2\nw 3\nfin 5\nfinv 7\nmain-done\n"
                 "w-end 1 39\nw-end 2 39\nw-end 3 39\n")
    if os.path.isfile(args.harness) and os.path.isfile(churn_jbc):
        hp, _ = run([args.harness, churn_jbc], timeout=120)
        check(hp is not None and hp.returncode == 0 and text(hp.stdout) == churn_out,
              "T5-G-03 C harness plain full-program run: rc 0 + exact stdout", show(hp))
        hs, _ = run([args.harness, churn_jbc, "stress"], timeout=120)
        check(hs is not None and hs.returncode == 0 and text(hs.stdout) == churn_out,
              "T5-G-03 G-ASY-01 j_gc_set_stress(true) whole-program run: rc 0 + exact stdout",
              show(hs))
        if hs is not None:
            herr = text(hs.stderr)
            check("mode=stress" in herr and "leaked=0" in herr and
                  "loop_active=0" in herr and "timer_len=0 ready_len=0" in herr,
                  "T5-G-03 stress run: no object leak, queues empty, loop_active reset",
                  herr[:300])
        if hp is not None:
            check("mode=plain" in text(hp.stderr) and "leaked=0" in text(hp.stderr),
                  "T5-G-03 plain run: object count baseline restored", text(hp.stderr)[:300])
        print("PASS T5-G-03 G-ASY-01 whole program under j_gc_set_stress(true)")
    else:
        print("SKIP T5-G-03 (build the C harness with scripts/t5-async-independent-verify.ps1)")

    # ---- E-ASY-11 / REG-05: old compiler image still runs on the new runtime --
    if os.path.isfile(args.baseline):
        src = os.path.join(FIX, "t5_sync_old.jde")
        old_jbc = os.path.join(work, "t5_sync_old.old.jbc")
        new_jbc = os.path.join(work, "t5_sync_old.new.jbc")
        old_env = dict(base_env); old_env["JADEER_STAGE1"] = args.baseline
        op, _ = build(src, old_jbc, old_env)
        np_b, _ = build(src, new_jbc, base_env)
        check(op is not None and op.returncode == 0, "T5-OLD-01 baseline stage0 build rc 0", show(op))
        check(np_b is not None and np_b.returncode == 0, "T5-OLD-02 new compiler build rc 0", show(np_b))
        if op is not None and op.returncode == 0 and np_b is not None and np_b.returncode == 0:
            orr, _ = run([args.vm, old_jbc], timeout=30)
            nrr, _ = run([args.vm, new_jbc], timeout=30)
            check(orr is not None and orr.returncode == 0 and
                  text(orr.stdout) == "old-sync-ok\n6\n" and orr.stderr == b"",
                  "T5-OLD-03 old image runs unchanged on new runtime", show(orr))
            check(nrr is not None and orr is not None and
                  nrr.returncode == orr.returncode and nrr.stdout == orr.stdout and
                  nrr.stderr == orr.stderr,
                  "T5-OLD-04 new compiler image behaves identically for sync program")
            same = open(old_jbc, "rb").read() == open(new_jbc, "rb").read()
            check(same, "T5-OLD-05 sync program .jbc is byte-identical old vs new compiler")
            print("PASS T5-OLD old-image compatibility + sync byte-identity (same=%s)" % same)
    else:
        check(False, "T5-OLD-00 baseline stage0 image present", args.baseline)
    print()
    if FAILS:
        print("T5 INDEPENDENT VERIFY: FAIL (%d checks, %d failures)" % (CHECKS, len(FAILS)))
        for f in FAILS:
            print("  - " + f)
        return 1
    print("T5 INDEPENDENT VERIFY: PASS (%d checks)" % CHECKS)
    print("work dir: " + work)
    return 0


if __name__ == "__main__":
    sys.exit(main())
