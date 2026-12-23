#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""with / t3 emitter + runtime fixtures (batch 5).

Usage:
    python compiler/fixtures/with_t3_run_tests.py \
        --native runtime-native/out/build/x64-Debug/jadeer.exe \
        --stage1 <single-stage-candidate.jbc> [--jbc <jadeer-jbc.exe>]
        [--oracle <rust oracle exe>] [--with-t2] [--verbose]

What it checks per positive fixture:
  * `jadeer run` exits 0 and stdout is byte-identical to the oracle-measured expectation;
  * `jadeer build` exits 0, writes an image; `jadeer-jbc validate` and `info` accept it;
  * with --oracle the Rust oracle is re-run on a temporary copy and cross-checked.
Negatives: `jadeer build` must fail and must not write an image; `check --json`
must report ok=false and (if given) the expected semantic diagnostic code.
Additionally a built image is patched (one LOAD_NULL -> JO_GET_PENDING, checksum
re-fixed) to prove `jadeer-jbc validate/dump/info` accept and name the appended
opcode 0x4A.

Standard library only.
"""
import argparse
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

# (fixture, expected stdout measured from the Rust oracle, kind)
FIXTURES = [
    ("with_t3_control_pos.jde",
     'enter r1\nbody-r1 v-r1\nexit r1 null\nr1 7\nenter r2\nbody-r2\nexit r2 null\nr2 3\nenter r3a\nenter r3b\nbody-r3 v-r3a v-r3b\nexit r3b null\nexit r3a null\nr3 9\nenter lb\nlb-body 1 v-lb\nexit lb null\nlb-after 1\nenter lb\nlb-body 2 v-lb\nexit lb null\nenter lc\nlc-body 1 v-lc\nexit lc null\nlc-after 1\nenter lc\nexit lc null\nenter lc\nlc-body 3 v-lc\nexit lc null\nlc-after 3\nenter inner-loop\nil-body 1 v-inner-loop\nil-body 3 v-inner-loop\nil-done 4\nexit inner-loop null\ninner 4\nenter ril\nril-body 1\nexit ril null\nril-after 1\nenter ril\nril-body 2\nexit ril null\nreturn-in-loop 20\nnormal-body 1\ntrue-exit true\nnormal-after\nreturn-body 1\ntrue-exit true\ndone\n', "single"),
    ("with_t3_enter_failure_pos.jde",
     'enter a\nfirst-caught enter-a\nenter a\nenter b\nexit a err enter-b\nsecond-caught enter-b\nenter a\nmake-boom\nexit a err make-boom\nsecond-eval-caught make-boom\nenter a\nenter b\nenter c\nexit b err enter-c\nexit a err enter-c\nthird-caught enter-c\nenter a\nenter b\nexit a err enter-b\nprefix-after\nenter a\nenter b\nenter c\nexit b err enter-c\nexit a err enter-c\nprefix2-after\ndone\n', "single"),
    ("with_t3_exceptions_pos.jde",
     '== unsuppressed\nenter u\nu-body\nexit u err boom-u\nu-caught boom-u\n== suppressed\nenter s\ns-body\nexit s err boom-s\ns-after\n== all exits\nenter outer\nenter inner\nexit inner err multi\nexit outer err multi\nmulti-after\n== outer true\nenter o\nenter i\nexit i err outer-true\nexit o err outer-true\nouter-true-after\n== nested exit raises\nenter outer\nenter inner\nnested-body\nexit inner null\nexit outer err exit-inner\nnested-caught exit-inner\n== normal path exit raises\nenter n\nnp-body\nexit n null\nnp-caught exit-n\n== outer suppresses new error\nenter outer\nenter inner\nos-body\nexit inner null\nexit outer err exit-inner\nos-after\n== inner suppresses then outer raises\nenter outer\nenter inner\nexit inner err src\nexit outer err src\nisr-caught exit-outer\n== type checks\nte-exit true true v\nvalue-not-suppressed v\nte-exit false true t\nte-suppress\nafter-typeerror\ndone\n', "single"),
    ("with_t3_gc_pos.jde",
     'mid 1131750\nalloc 100\ntotal 4513500\nafter-grab 4533600\ngrab-seen 3800\ndone\n', "single"),
    ("with_t3_generics_pos.jde",
     'trait 4\ntrait-exit\niface-enter\niface 3\niface-exit\nsub-enter\nabs-enter\nabstract 2\nabs-exit\nbox-enter\nbox 12\nbox-exit\nsub-enter\nabs-enter\nabs-exit\nbounded 3\nnc-enter\nnc-exit\nnarrowed 5\nnarrowed-null 0\nnc-enter\nany-narrowed 5\nnc-exit\nbox-enter\nbox-str 12\nbox-exit\ndone\n', "single"),
    ("with_t3_match_pos.jde",
     'enter mb\none v-mb\nexit mb\nenter mb\nother v-mb\nexit mb\nenter arm\narm v-arm\nexit arm\nno-arm\narm-other 1\nenter brk\nbrk-body v-brk\nexit brk\nafter-loop 2\nenter bound\nmatch-bind v-bound\nexit bound\nenter guard\nguard-hit\nexit guard\ndone\n', "single"),
    ("with_t3_order_pos.jde",
     'enter a\nbody-a v-a\nexit a null\n---\nenter x\nenter y\nenter z\nbody-multi v-x v-y\nexit z null\nexit y null\nexit x null\n---\nenter outer\nouter-body v-outer\nenter inner\ninner-body v-inner\nexit inner null\nouter-again v-outer\nexit outer null\n---\nenter loop\nloop-body 1 v-loop\nexit loop null\nenter loop\nloop-body 2 v-loop\nexit loop null\n---\nmake once\nenter once\nbody-once v-once\nexit once null\nmade 1\nenter p\nenter q\ninterleaved v-p v-q\nexit q null\nexit p null\ndone\n', "single"),
    ("with_t3_state_pos.jde",
     'body g\nglobals 1 1 1\nstatics 1 1\nafter-loop 3 3 3 3 3\nfmt-body 0\nfmt-exit 123 129 156\nout 4 g\nout-after 4\nsub-enter\nbase-enter\nsuper-body 11\nsub-exit true\nbase-exit\ndone\n', "single"),
    ("with_t3_try_finally_pos.jde",
     '== with_in_try\nenter try\nexit try err boom\ncaught boom\n== body_try\nenter bt\ncaught-inner inner\ninner-finally\nbody-after\nexit bt null\n== in_except\nenter except\nin-except x except\nexit except null\n== in_else\ntry-body\nenter else\nin-else else\nexit else null\n== in_finally\ntry-f\nenter finally\nin-finally finally\nexit finally null\n== try_finally_return\nenter tfr\ntfr-body\nexit tfr null\ntfr-finally\ntfr-got 5\n== ret_with_finally\nenter ret\nbody-ret\ninner-finally\nexit ret null\nret-got 4\n== suppressed_then_finally\nenter s\nexit s err boom\nouter-finally\nafter-suppressed\n== exit_exception_outer_finally\nenter a\nbody-a\nexit a null\nfinally-a\ncaught exit-a\n== pending_exception_survives_suppressed_with\nin-with 1\nW-exit err E2\nafter-inner-with\nouter-caught E\ndone\n', "single"),
    ("with_t3_user_exception_pos.jde",
     'ce-exit true true true mine\nce-suppress\nafter-user-with\nce-exit false true true ve\ncaught-ve ve\nenter h\nin-handler bare h\nexit h err bare\nouter-caught bare\nenter m\nin-match-handler match-bare m\nexit m err match-bare\nmatch-outer-caught match-bare\ndone\n', "single"),
    ("with_t3_project_runtime",
     'enter lib\nbody v-lib\nexit lib err boom\nafter suppressed\nenter d\nfactory v-d\nexit d null\nenter kw\nkw v-kw\nexit kw null\nbox enter\nbox 7\nbox exit\nenter in-lib\nlib body v-in-lib\nexit in-lib err lib-boom\ncaught lib-boom\ndone\n', "project"),
]

# (fixture, expected diagnostic code or "")
NEGATIVES = [
    ("with_t3_neg_missing_hooks.jde", "InvalidExitHook"),
    ("with_t3_neg_assign_binding.jde", "AssignToConst"),
    ("with_t3_neg_parse_single_line.jde", ""),
    ("with_t3_neg_type_mismatch.jde", "TypeMismatch"),
]

# The t2 positive fixtures (frontend-only fixtures, now also runnable). With --with-t2
# the oracle is re-run on a copy and native stdout/exit are compared with it.
T2_RUNNABLE = [
    "with_t2_syntax_pos.jde", "with_t2_protocol_pos.jde", "with_t2_scope_pos.jde",
    "with_t2_flow_pos.jde", "with_t2_interactions_pos.jde",
    "with_t2_project_pos", "with_t2_project_alias_pos",
]


def run(cmd, env=None, cwd=None):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=cwd)
    return (p.returncode, p.stdout.decode("utf-8", "replace"),
            p.stderr.decode("utf-8", "replace"))


def entry_and_extra(rel, kind):
    full = os.path.join(HERE, rel)
    if kind == "project":
        return os.path.join(full, "main.jde"), ["--sema-root", full]
    return full, []


def oracle_run(oracle, rel, kind, tmp):
    dst = os.path.join(tmp, "oracle_" + rel.replace(os.sep, "_"))
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    os.makedirs(dst)
    src = os.path.join(HERE, rel)
    if kind == "project":
        for name in os.listdir(src):
            if name.endswith(".jde"):
                shutil.copyfile(os.path.join(src, name), os.path.join(dst, name))
    else:
        shutil.copyfile(src, os.path.join(dst, "main.jde"))
    return run([oracle, "run", dst])


def fnv1a(data):
    h = 14695981039346656037
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def patch_get_pending(src_image, dst_image):
    """Patch the first with-level normal-entry (LOAD_NULL;STORE_LOCAL;LOAD_FALSE;
    STORE_LOCAL) LOAD_NULL into JO_GET_PENDING 0 and re-fix the v2 checksum.
    Returns True when the pattern was found."""
    with open(src_image, "rb") as f:
        data = bytearray(f.read())
    flags = struct.unpack_from("<I", data, 12)[0]
    hit = -1
    for i in range(len(data) - 16):
        if (data[i:i + 4] == b"\x00\x00\x00\x01" and data[i + 7] == 0x08 and
                data[i + 8:i + 12] == b"\x00\x00\x00\x03" and data[i + 15] == 0x08):
            hit = i
            break
    if hit < 0:
        return False
    data[hit + 3] = 0x4A  # JO_GET_PENDING, operand 0
    if flags & 1:
        h = fnv1a(bytes(data[:-8]))
        data[-8:] = struct.pack("<Q", h)
    with open(dst_image, "wb") as f:
        f.write(bytes(data))
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default=os.environ.get("JADEER_STAGE1", ""))
    ap.add_argument("--jbc", default="")
    ap.add_argument("--oracle", default="")
    ap.add_argument("--with-t2", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if not args.stage1 or not os.path.isfile(args.stage1):
        print("--stage1 <candidate.jbc> is required (or set JADEER_STAGE1)")
        return 2
    native = os.path.abspath(args.native)
    stage1 = os.path.abspath(args.stage1)
    jbc = args.jbc or os.path.join(os.path.dirname(native), "jadeer-jbc.exe")
    if not os.path.isfile(jbc):
        print("jadeer-jbc not found: " + jbc)
        return 2
    oracle = os.path.abspath(args.oracle) if args.oracle else ""
    env = dict(os.environ)
    env["JADEER_STAGE1"] = stage1
    tmp = tempfile.mkdtemp(prefix="with_t3_fixtures_")
    passed = 0
    failed = []
    try:
        for rel, expected, kind in FIXTURES:
            entry, extra = entry_and_extra(rel, kind)
            problems = []
            rc, out, err = run([native, "run", entry] + extra, env)
            if rc != 0:
                problems.append("run exit %d (expected 0): %s" % (rc, err[-400:]))
            if out != expected:
                problems.append("stdout differs:\n--- expected\n%r\n--- got\n%r" % (expected, out))
            if oracle:
                orc, oout, oerr = oracle_run(oracle, rel, kind, tmp)
                if orc != 0:
                    problems.append("oracle run exit %d: %s" % (orc, oerr[-300:]))
                if oout != expected:
                    problems.append("oracle stdout differs from embedded expectation: %r" % (oout,))
                if out != oout:
                    problems.append("native stdout differs from oracle: %r vs %r" % (out, oout))
            img = os.path.join(tmp, rel.replace(os.sep, "_") + ".jbc")
            if os.path.exists(img):
                os.remove(img)
            brc, bout, berr = run([native, "build", entry, "-o", img] + extra, env)
            if brc != 0 or not os.path.isfile(img):
                problems.append("build failed (exit %d, image=%r): %s" % (brc, os.path.isfile(img), berr[-400:]))
            else:
                vrc, vout, verr = run([jbc, "validate", img])
                if vrc != 0:
                    problems.append("jadeer-jbc validate exit %d: %s%s" % (vrc, vout[-200:], verr[-200:]))
                irc, iout, ierr = run([jbc, "info", img])
                if irc != 0:
                    problems.append("jadeer-jbc info exit %d: %s%s" % (irc, iout[-200:], ierr[-200:]))
                if rel == "with_t3_order_pos.jde":
                    patched = os.path.join(tmp, "get_pending_patched.jbc")
                    if not patch_get_pending(img, patched):
                        problems.append("could not locate the LOAD_NULL pattern to patch")
                    else:
                        prc, pout, perr = run([jbc, "validate", patched])
                        if prc != 0:
                            problems.append("patched JO_GET_PENDING image rejected by validate: %s%s" % (pout[-200:], perr[-200:]))
                        drc, dout, derr = run([jbc, "dump", patched])
                        if drc != 0:
                            problems.append("jadeer-jbc dump on patched image exit %d" % drc)
                        if "JO_GET_PENDING" not in dout:
                            problems.append("dump of patched image does not name JO_GET_PENDING")
                        irc2, iout2, ierr2 = run([jbc, "info", patched])
                        if irc2 != 0:
                            problems.append("jadeer-jbc info on patched image exit %d" % irc2)
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
        for rel, code in NEGATIVES:
            entry = os.path.join(HERE, rel)
            problems = []
            img = os.path.join(tmp, rel + ".jbc")
            if os.path.exists(img):
                os.remove(img)
            rc, out, err = run([native, "build", entry, "-o", img], env)
            if rc == 0:
                problems.append("negative fixture was accepted by build (exit 0)")
            if os.path.exists(img):
                problems.append("negative fixture wrote an image")
            crc, cout, cerr = run([native, "check", entry, "--json"], env)
            doc = None
            for text in (cout.strip(), cerr.strip()):
                if not text:
                    continue
                try:
                    d = json.loads(text)
                    if isinstance(d, dict) and "diagnostics" in d:
                        doc = d
                        break
                except Exception:
                    pass
            if doc is None:
                problems.append("no JSON diagnostics document from check --json (exit=%d)" % crc)
            else:
                if doc.get("ok", True):
                    problems.append("check --json reported ok=true for a negative fixture")
                if code:
                    codes = [d.get("code") for d in doc.get("diagnostics", [])]
                    if code not in codes:
                        problems.append("expected diagnostic code %r, got %r" % (code, codes[:8]))
                elif len(doc.get("diagnostics", [])) == 0:
                    problems.append("expected a syntax diagnostic, got none")
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
        if args.with_t2 and oracle:
            for rel in T2_RUNNABLE:
                kind = "project" if "project" in rel else "single"
                entry, extra = entry_and_extra(rel, kind)
                problems = []
                orc, oout, oerr = oracle_run(oracle, rel, kind, tmp)
                rc, out, err = run([native, "run", entry] + extra, env)
                if orc != 0:
                    problems.append("oracle run exit %d: %s" % (orc, oerr[-300:]))
                if rc != 0:
                    problems.append("native run exit %d: %s" % (rc, err[-300:]))
                if out != oout:
                    problems.append("native stdout differs from oracle: %r vs %r" % (out, oout))
                if args.verbose:
                    print(("PASS " if not problems else "FAIL ") + "(t2) " + rel)
                if problems:
                    failed.append(("(t2) " + rel, problems))
                else:
                    passed += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    total = passed + len(failed)
    print("with t3 fixtures: %d selected, %d passed, %d failed" % (total, passed, len(failed)))
    for rel, problems in failed:
        print("FAIL " + rel)
        for p in problems:
            print("   - " + p)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
