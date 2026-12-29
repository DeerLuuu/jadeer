#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""async v1 compiler fixture gate (task t2).

Runs the self-hosted native compiler (``jadeer check``) over the async v1 compiler
fixtures and asserts:
  * positives: clean Sema + lowering + bytecode emission (exit 0);
  * negatives: the exact expected (diagnostic code, line) multiset;
  * determinism: two runs of the same negative fixture produce identical JSON;
  * bytecode shape (C-ASY-13): the visible slot is a wrapper which calls
    ``async.new_task`` with ``CALL arity+1`` and RET, a synthetic
    ``<name>$async`` body holds JO_AWAIT, and the module function table only
    holds visible names (bodies are extra pool records reachable from wrapper
    constants only);
  * optional legacy byte-identity: with --baseline-stage1, old fixtures built by
    the baseline compiler and by the current compiler must be byte-identical.

The runner never executes async bytecode: the runtime side (host builtins
149..152 / event loop) lands in t3/t4; this gate is the compiler-only layer.

Usage (repo root):
    python compiler/fixtures/async_t1_tests/run_async_tests.py
    python compiler/fixtures/async_t1_tests/run_async_tests.py --only neg_await_placement
    python compiler/fixtures/async_t1_tests/run_async_tests.py --baseline-stage1 build/async-t2-stage0.jbc

Environment:
    JADEER_STAGE1  compiler image (default: build/selfhost/stage1.jbc)
    JADEER_VM      native VM executable (default: next to jadeer.exe)
"""

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def find_root(start):
    cur = os.path.abspath(start)
    while True:
        if os.path.isdir(os.path.join(cur, "compiler", "src")):
            return cur
        parent = os.path.dirname(cur)
        if parent == cur:
            return os.path.abspath(start)
        cur = parent


ROOT = find_root(HERE)

POSITIVES = [
    "pos_imports_and_aliases.jde",
    "pos_coroutine_basic.jde",
    "pos_await_expressions.jde",
    "pos_std_async_types.jde",
    "pos_async_contracts.jde",
    "pos_generic_coroutine.jde",
    "pos_async_placement_skips.jde",
    "pos_bytecode_shape.jde",
    "pos_spawn_shape.jde",
]

# Project-mode positives: directory name, entry main.jde, --sema-root <dir>.
POSITIVE_PROJECTS = ["project_async"]

# Exact expected (code, start line) multiset for every negative fixture.
NEGATIVES = {
    "neg_task_discarded.jde": [
        ("TaskDiscarded", 9), ("TaskDiscarded", 10), ("TaskDiscarded", 11),
        ("TaskDiscarded", 13), ("TaskDiscarded", 15),
    ],
    "neg_await_target.jde": [
        ("InvalidAwaitTarget", 13), ("InvalidAwaitTarget", 17),
        ("InvalidAwaitTarget", 19), ("InvalidAwaitTarget", 21),
        ("NullableAccess", 23),
    ],
    "neg_await_placement.jde": [
        ("InvalidAwaitPlacement", 5), ("InvalidAwaitPlacement", 6),
        ("InvalidAwaitPlacement", 9), ("InvalidAwaitPlacement", 10),
        ("InvalidAwaitPlacement", 11), ("InvalidAwaitPlacement", 14),
        ("InvalidAwaitPlacement", 16), ("NotConstantExpression", 16),
        ("InvalidAwaitPlacement", 21), ("TypeMismatch", 23),
    ],
    "neg_async_modifier.jde": [
        ("AsyncModifierNotAllowed", 6), ("AsyncModifierNotAllowed", 10),
        ("AsyncModifierNotAllowed", 12), ("AbstractMethodNotAllowed", 12),
        ("AsyncModifierNotAllowed", 21),
    ],
    "neg_override_mismatch.jde": [
        ("OverrideCoroutineMismatch", 11), ("OverrideCoroutineMismatch", 22),
        ("OverrideCoroutineMismatch", 30), ("OverrideCoroutineMismatch", 39),
        ("OverrideCoroutineMismatch", 47),
    ],
    "neg_coroutine_out.jde": [
        ("CoroutineOutParameter", 6), ("CoroutineOutParameter", 12),
    ],
    "neg_coroutine_variadic.jde": [
        ("CoroutineVariadicUnsupported", 5), ("CoroutineVariadicUnsupported", 9),
    ],
    "neg_spawn_generic_args.jde": [
        ("TypeArgumentCount", 13), ("CallArgType", 14), ("CallArgType", 15),
        ("CallArgType", 17), ("CallArity", 18), ("UnknownKeywordArgument", 19),
        ("InvalidSpreadArgument", 21), ("InvalidOutArgument", 23),
    ],
    "neg_imports_unresolved.jde": [("UnresolvedImportName", 3)],
    "neg_import_module.jde": [("UnsupportedSemanticFeature(StdNamespace)", 3)],
    "neg_callable_await.jde": [("InvalidAwaitTarget", 11)],
    "neg_trait_override_mismatch.jde": [
        ("OverrideCoroutineMismatch", 13), ("OverrideCoroutineMismatch", 22),
        ("OverrideCoroutineMismatch", 32),
    ],
    "neg_task_existing_rules.jde": [
        ("InvalidCondition", 12), ("UnhashableDictionaryKey", 14),
        ("UnknownMember", 15), ("InvalidTypeTest", 16), ("InvalidTypeTest", 17),
    ],
}

# Old sync fixtures used for the optional byte-identity regression (C-ASY-14).
LEGACY_FIXTURES = [
    "compiler/fixtures/arr_methods_t7_pos_basic.jde",
    "compiler/fixtures/batch1_t2_flow_pos.jde",
    "compiler/fixtures/batch1_t2_narrow_pos.jde",
    "compiler/fixtures/batch1_t3_const_mixed_pos.jde",
    "compiler/fixtures/batch1_t3_super_pos.jde",
    "compiler/fixtures/batch1_t4_assert_pos.jde",
    "compiler/fixtures/batch1_t4_print_containers_pos.jde",
    "compiler/fixtures/call_t2_keyword_pos.jde",
    "compiler/fixtures/call_t2_default_pos.jde",
]


# --------------------------------------------------------------------------- jbc reader
# Minimal reader for the .jbc v3 records we assert on (BC tag values are the
# format-local BC tags of docs/RUNTIME_NATIVE_BYTECODE_FORMAT_CONTRACT.md).

BC_STRING = 0x04
BC_OBJECT = 0x09
BC_FUNCTION = 0x0A
BC_HOST_BUILTIN = 0x0C


def load_jbc(path):
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:8] != b"JADEERBC":
        raise AssertionError("not a JADEERBC image: %s" % path)
    version, flags, count, root, _a, _b = struct.unpack_from("<6I", data, 8)
    if version != 3:
        raise AssertionError("unexpected .jbc version %d" % version)
    off = 8 + 24
    recs = []
    for _ in range(count):
        tag = data[off]
        ln = struct.unpack_from("<I", data, off + 1)[0]
        body = data[off + 5:off + 5 + ln]
        off += 5 + ln
        recs.append((tag, body))
    return flags, root, recs


def u32(buf, off):
    return struct.unpack_from("<I", buf, off)[0]


def jstr(recs, ref):
    tag, body = recs[ref]
    if tag != BC_STRING:
        raise AssertionError("record %d is not a string (tag %d)" % (ref, tag))
    n = u32(body, 0)
    return body[4:4 + n].decode("utf-8")


def fn_record(recs, ref):
    tag, b = recs[ref]
    if tag != BC_FUNCTION:
        raise AssertionError("record %d is not a BYTECODE_FN (tag %d)" % (ref, tag))
    o = 0
    name_ref = u32(b, o); o += 4
    arity = u32(b, o); o += 4
    local_count = u32(b, o); o += 4
    flags = b[o]; o += 1
    nconst = u32(b, o); o += 4
    consts = list(struct.unpack_from("<%dI" % nconst, b, o)); o += 4 * nconst
    ncode = u32(b, o); o += 4
    code = list(struct.unpack_from("<%dI" % ncode, b, o)); o += 4 * ncode
    if flags & 2:
        o += 4 * ncode
    nex = u32(b, o); o += 4
    ex = list(struct.unpack_from("<%dI" % (5 * nex), b, o)); o += 20 * nex
    if flags & 4:
        o += 4
    if o != len(b):
        raise AssertionError("function record %d size mismatch (%d != %d)" % (ref, o, len(b)))
    return {
        "ref": ref, "name": jstr(recs, name_ref), "params": arity,
        "locals": local_count, "flags": flags, "consts": consts, "code": code,
        "ops": [(c >> 24, c & 0xFFFFFF) for c in code], "ex_count": nex, "ex": ex,
    }


def module_record(recs, ref):
    tag, b = recs[ref]
    if tag != BC_OBJECT or b[0] != 0x03:
        raise AssertionError("root record is not a module record")
    o = 1
    name = jstr(recs, u32(b, o)); o += 4
    nfn = u32(b, o); o += 4
    fns = list(struct.unpack_from("<%dI" % nfn, b, o)); o += 4 * nfn
    ng = u32(b, o); o += 4
    globals_ = [jstr(recs, u32(b, o + 4 * i)) for i in range(ng)]
    return name, fns, globals_


def host_builtin_name(recs, ref):
    tag, b = recs[ref]
    if tag != BC_HOST_BUILTIN:
        return None
    return jstr(recs, u32(b, 0))


def assert_try_start_callee_first(recs, fn, require_local_arg):
    """t8 regression: JO_CALL stack order is [callee][args...].

    `spawn` must emit: LOAD_CONST <async.try_start>; <arg>; CALL 1.  The old buggy
    order pushed <arg> first and then async.try_start, so CALL 1 called the Task
    value as callee (runtime JR_ERR_BAD_TAG).  `require_local_arg=True` is used
    for the dedicated fixture where the argument is a plain local (LOAD_LOCAL).
    """
    ops = fn["ops"]
    consts = fn["consts"]
    hits = 0
    for ci, ref in enumerate(consts):
        if host_builtin_name(recs, ref) != "async.try_start":
            continue
        for i in range(len(ops)):
            if ops[i] != (0x04, ci):
                continue
            hits += 1
            if i + 1 >= len(ops):
                raise AssertionError("async.try_start LOAD_CONST is the last instruction in %r" % fn["name"])
            if ops[i + 1] == (0x13, 1):
                raise AssertionError(
                    "%r emits [arg][async.try_start][CALL 1]: JO_CALL calls the Task as callee (old t8 bug)" % fn["name"])
            if require_local_arg:
                if ops[i + 1][0] != 0x07:
                    raise AssertionError(
                        "%r spawn arg must be the LOAD_LOCAL right after async.try_start, got %r" % (fn["name"], ops[i + 1]))
                if i + 2 >= len(ops) or ops[i + 2] != (0x13, 1):
                    raise AssertionError("%r spawn must emit CALL 1 after [try_start][arg]" % fn["name"])
                if i + 3 >= len(ops) or ops[i + 3][0] != 0x0B:
                    raise AssertionError("%r spawn must emit JUMP_IF_TRUE after CALL 1" % fn["name"])
    if hits == 0:
        raise AssertionError("%r has no async.try_start spawn call sequence" % fn["name"])
    return hits


def check_bytecode_shape(jbc_path):
    """C-ASY-13 assertions on the compiled pos_bytecode_shape image."""
    _flags, root, recs = load_jbc(jbc_path)
    _mname, mod_refs, _globals = module_record(recs, root)
    mod_fns = {fn_record(recs, r)["name"]: fn_record(recs, r) for r in mod_refs}

    expected_visible = ["co", "Box._init", "Box.get", "Box.sm", "UsesTr.tm", "main"]
    for name in expected_visible:
        if name not in mod_fns:
            raise AssertionError("visible function %r missing from module table: %s" % (name, sorted(mod_fns)))
    for name in mod_fns:
        if name.endswith("$async"):
            raise AssertionError("synthetic body %r must not appear in the module function table" % name)

    wrapped = {"co": 1, "Box.get": 2, "Box.sm": 0, "UsesTr.tm": 1, "main": 0}
    all_fn_refs = [i for i, (tag, _b) in enumerate(recs) if tag == BC_FUNCTION]
    body_by_name = {}
    for r in all_fn_refs:
        if r in mod_refs:
            continue
        rec = fn_record(recs, r)
        if not rec["name"].endswith("$async"):
            raise AssertionError("non-visible pool function %r is not a synthetic $async body" % rec["name"])
        body_by_name[rec["name"]] = rec
    if len(body_by_name) != len(wrapped):
        raise AssertionError("expected %d synthetic bodies, found %d: %s" % (len(wrapped), len(body_by_name), sorted(body_by_name)))

    for name, params in wrapped.items():
        w = mod_fns[name]
        if w["params"] != params:
            raise AssertionError("wrapper %r arity changed: %d != %d" % (name, w["params"], params))
        if w["locals"] != params:
            raise AssertionError("wrapper %r locals %d != arity %d" % (name, w["locals"], params))
        if any(op == 0x17 for op, _ in w["ops"]):
            raise AssertionError("wrapper %r must not contain JO_AWAIT" % name)
        if w["ex_count"] != 0:
            raise AssertionError("wrapper %r must not carry an exception table (ex_count=%d)" % (name, w["ex_count"]))
        expected_ops = [(0x04, 0), (0x04, 1)] + [(0x07, i) for i in range(params)] + [(0x13, params + 1), (0x14, 0)]
        if w["ops"] != expected_ops:
            raise AssertionError("wrapper %r has unexpected opcode shape: %s" % (name, w["ops"]))
        if len(w["consts"]) != 2:
            raise AssertionError("wrapper %r must have exactly 2 constants (builtin, body)" % name)
        if host_builtin_name(recs, w["consts"][0]) != "async.new_task":
            raise AssertionError("wrapper %r constant 0 is not the async.new_task host builtin" % name)
        body_ref = w["consts"][1]
        if recs[body_ref][0] != BC_FUNCTION:
            raise AssertionError("wrapper %r constant 1 is not a body function handle" % name)
        body = fn_record(recs, body_ref)
        if body["name"] != name + "$async":
            raise AssertionError("body for %r has wrong synthetic name %r" % (name, body["name"]))
        if body["params"] != params:
            raise AssertionError("body %r arity %d != wrapper arity %d" % (body["name"], body["params"], params))
        if body["locals"] < body["params"]:
            raise AssertionError("body %r local_count %d < arity" % (body["name"], body["locals"]))
        if not any(op == 0x17 and arg == 0 for op, arg in body["ops"]):
            raise AssertionError("body %r does not contain JO_AWAIT 0" % body["name"])
        if body_ref in mod_refs:
            raise AssertionError("body record %r must not be in the module function table" % body["name"])

    # Non-coroutine method stays unwrapped: _init has a normal body and no $async twin.
    init_rec = mod_fns["Box._init"]
    if any(op == 0x13 and arg == init_rec["params"] + 1 for op, arg in init_rec["ops"]):
        raise AssertionError("non-coroutine Box._init unexpectedly looks like a wrapper")
    if "Box._init$async" in body_by_name:
        raise AssertionError("non-coroutine Box._init must not get a synthetic body")
    # The synthetic bodies are reachable through wrapper constants only.
    refs_from_wrappers = {mod_fns[n]["consts"][1] for n in wrapped}
    for body in body_by_name.values():
        if body["ref"] not in refs_from_wrappers:
            raise AssertionError("body %r is not referenced by any wrapper constant" % body["name"])

    # t8: spawn inside main$async must push async.try_start BEFORE its argument.
    assert_try_start_callee_first(recs, body_by_name["main$async"], False)


def check_spawn_shape(jbc_path):
    """t8: dedicated fixture — spawn[int](t) on a local must be exactly
    LOAD_CONST async.try_start; LOAD_LOCAL t; CALL 1; JUMP_IF_TRUE."""
    _flags, root, recs = load_jbc(jbc_path)
    _mname, mod_refs, _globals = module_record(recs, root)
    mod_fns = {fn_record(recs, r)["name"]: fn_record(recs, r) for r in mod_refs}
    if "main" not in mod_fns:
        raise AssertionError("spawn-shape fixture: visible main wrapper missing")
    body_ref = mod_fns["main"]["consts"][1]
    body = fn_record(recs, body_ref)
    if body["name"] != "main$async":
        raise AssertionError("spawn-shape fixture: main wrapper const#1 is not main$async")
    hits = assert_try_start_callee_first(recs, body, True)
    if hits != 1:
        raise AssertionError("spawn-shape fixture: expected exactly 1 spawn sequence, found %d" % hits)


# --------------------------------------------------------------------------- runner


def run_check(jadeer, stage1, entry, tmp, label, sema_root=None):
    diag = os.path.join(tmp, label + ".json")
    env = dict(os.environ)
    env["JADEER_STAGE1"] = stage1
    cmd = [jadeer, "check", entry, "--diagnostics-json", diag]
    if sema_root:
        cmd += ["--sema-root", sema_root]
    proc = subprocess.run(
        cmd,
        capture_output=True, text=True, encoding="utf-8", errors="replace", env=env,
    )
    doc = None
    if os.path.isfile(diag):
        with open(diag, encoding="utf-8") as handle:
            doc = json.load(handle)
    return proc, doc, diag


def build_jbc(jadeer, stage1, entry, out_jbc, tmp, label):
    env = dict(os.environ)
    env["JADEER_STAGE1"] = stage1
    proc = subprocess.run(
        [jadeer, "build", entry, "-o", out_jbc],
        capture_output=True, text=True, encoding="utf-8", errors="replace", env=env,
    )
    return proc


def main():
    parser = argparse.ArgumentParser(description="async v1 compiler fixture gate (t2)")
    parser.add_argument("--jadeer", default="")
    parser.add_argument("--stage1", default="")
    parser.add_argument("--baseline-stage1", default="",
                        help="optional previous compiler image for C-ASY-14 byte-identity sampling")
    parser.add_argument("--only", default="", help="substring filter for fixture names")
    parser.add_argument("--skip-legacy", action="store_true")
    args = parser.parse_args()

    jadeer = args.jadeer
    if not jadeer:
        for cand in ("build/Release/jadeer.exe", "build/Release/jadeer", "build/jadeer.exe", "build/jadeer"):
            p = os.path.join(ROOT, cand)
            if os.path.isfile(p):
                jadeer = p
                break
    if not jadeer or not os.path.isfile(jadeer):
        print("FAIL: jadeer executable not found (build with: cmake --build build --config Release --target jadeer)")
        return 2
    jadeer = os.path.abspath(jadeer)

    stage1 = args.stage1 or os.environ.get("JADEER_STAGE1", "")
    if not stage1:
        for cand in ("build/selfhost/stage1.jbc", "build/Release/stage1.jbc"):
            p = os.path.join(ROOT, cand)
            if os.path.isfile(p):
                stage1 = p
                break
    if not stage1 or not os.path.isfile(stage1):
        print("FAIL: stage1.jbc not found; rebuild it with scripts/selfhost-bootstrap.ps1 or pass --stage1 / JADEER_STAGE1")
        return 2
    stage1 = os.path.abspath(stage1)

    tmp = tempfile.mkdtemp(prefix="jadeer_async_t1_")
    failures = []
    passed = 0

    def wanted(name):
        return not args.only or args.only in name

    try:
        for name in POSITIVES:
            if not wanted(name):
                continue
            entry = os.path.join(HERE, name)
            proc, doc, _diag = run_check(jadeer, stage1, entry, tmp, "pos_" + name)
            if proc.returncode != 0:
                failures.append("%s: jadeer check rc=%d stderr=%s" % (name, proc.returncode, proc.stderr[-400:]))
                print("FAIL positive %s" % name)
                continue
            if doc is not None and doc.get("ok") is not True:
                failures.append("%s: check rc=0 but diagnostics json ok=%r" % (name, doc.get("ok")))
                print("FAIL positive %s (json ok)" % name)
                continue
            passed += 1
            print("PASS positive %s" % name)

        for pname in POSITIVE_PROJECTS:
            if not wanted(pname):
                continue
            pdir = os.path.join(HERE, pname)
            entry = os.path.join(pdir, "main.jde")
            proc, doc, _diag = run_check(jadeer, stage1, entry, tmp, "pos_project_" + pname, sema_root=pdir)
            if proc.returncode != 0:
                failures.append("%s (project): jadeer check rc=%d stderr=%s" % (pname, proc.returncode, proc.stderr[-400:]))
                print("FAIL positive project %s" % pname)
                continue
            if doc is not None and doc.get("ok") is not True:
                failures.append("%s (project): check rc=0 but diagnostics json ok=%r" % (pname, doc.get("ok")))
                print("FAIL positive project %s (json ok)" % pname)
                continue
            passed += 1
            print("PASS positive project %s" % pname)

        for name, expected in NEGATIVES.items():
            if not wanted(name):
                continue
            entry = os.path.join(HERE, name)
            proc, doc, diag = run_check(jadeer, stage1, entry, tmp, "neg_" + name)
            if proc.returncode == 0:
                failures.append("%s: negative fixture compiled clean (expected diagnostics %s)" % (name, expected))
                print("FAIL negative %s (compiled clean)" % name)
                continue
            if doc is None:
                failures.append("%s: diagnostics json not written" % name)
                print("FAIL negative %s (no json)" % name)
                continue
            if doc.get("ok") is not False:
                failures.append("%s: diagnostics json ok=%r" % (name, doc.get("ok")))
                print("FAIL negative %s (json ok)" % name)
                continue
            actual = sorted((d.get("code"), d.get("span", {}).get("startLine")) for d in (doc.get("diagnostics") or []) if d.get("severity") == "error")
            want = sorted(expected)
            if actual != want:
                failures.append("%s: diagnostics mismatch\n  expected: %s\n  actual:   %s" % (name, want, actual))
                print("FAIL negative %s (diagnostics mismatch)" % name)
                continue
            # C-ASY-15: same fixture analysed twice must yield byte-identical JSON.
            proc2, _doc2, diag2 = run_check(jadeer, stage1, entry, tmp, "neg_again_" + name)
            if proc2.returncode != proc.returncode:
                failures.append("%s: second run rc differs" % name)
                print("FAIL determinism %s (rc)" % name)
                continue
            with open(diag, "rb") as h1, open(diag2, "rb") as h2:
                if h1.read() != h2.read():
                    failures.append("%s: diagnostics JSON differs between two runs" % name)
                    print("FAIL determinism %s (json)" % name)
                    continue
            passed += 1
            print("PASS negative %s (%d diagnostics, deterministic)" % (name, len(actual)))

        if wanted("pos_bytecode_shape"):
            entry = os.path.join(HERE, "pos_bytecode_shape.jde")
            out_jbc = os.path.join(tmp, "shape.jbc")
            proc = build_jbc(jadeer, stage1, entry, out_jbc, tmp, "shape")
            if proc.returncode != 0 or not os.path.isfile(out_jbc):
                failures.append("bytecode shape: build rc=%d stderr=%s" % (proc.returncode, proc.stderr[-400:]))
                print("FAIL bytecode shape build")
            else:
                try:
                    check_bytecode_shape(out_jbc)
                    passed += 1
                    print("PASS bytecode shape (wrappers, $async bodies, JO_AWAIT, async.new_task)")
                except AssertionError as exc:
                    failures.append("bytecode shape: %s" % exc)
                    print("FAIL bytecode shape: %s" % exc)

        if wanted("pos_spawn_shape"):
            entry = os.path.join(HERE, "pos_spawn_shape.jde")
            out_jbc = os.path.join(tmp, "spawn_shape.jbc")
            proc = build_jbc(jadeer, stage1, entry, out_jbc, tmp, "spawn_shape")
            if proc.returncode != 0 or not os.path.isfile(out_jbc):
                failures.append("spawn shape: build rc=%d stderr=%s" % (proc.returncode, proc.stderr[-400:]))
                print("FAIL spawn shape build")
            else:
                try:
                    check_spawn_shape(out_jbc)
                    passed += 1
                    print("PASS spawn shape (LOAD_CONST async.try_start; LOAD_LOCAL arg; CALL 1; JUMP_IF_TRUE)")
                except AssertionError as exc:
                    failures.append("spawn shape: %s" % exc)
                    print("FAIL spawn shape: %s" % exc)

        baseline = args.baseline_stage1
        if baseline and not args.skip_legacy and not args.only:
            baseline = os.path.abspath(baseline)
            for rel in LEGACY_FIXTURES:
                entry = os.path.join(ROOT, rel)
                if not os.path.isfile(entry):
                    failures.append("legacy baseline: missing %s" % rel)
                    continue
                old_jbc = os.path.join(tmp, "old.jbc")
                new_jbc = os.path.join(tmp, "new.jbc")
                p_old = build_jbc(jadeer, baseline, entry, old_jbc, tmp, "old")
                p_new = build_jbc(jadeer, stage1, entry, new_jbc, tmp, "new")
                if p_old.returncode != 0 or p_new.returncode != 0:
                    failures.append("legacy baseline %s: build rc old=%d new=%d" % (rel, p_old.returncode, p_new.returncode))
                    continue
                with open(old_jbc, "rb") as h1, open(new_jbc, "rb") as h2:
                    if h1.read() != h2.read():
                        failures.append("legacy baseline %s: byte output differs" % rel)
                        print("FAIL legacy byte-identity %s" % rel)
                    else:
                        passed += 1
                        print("PASS legacy byte-identity %s" % rel)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print("")
    if failures:
        print("ASYNC T1 COMPILER GATE: FAIL (%d failure(s), %d passed)" % (len(failures), passed))
        for f in failures:
            print("  - " + f)
        return 1
    print("ASYNC T1 COMPILER GATE: PASS (%d checks)" % passed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
