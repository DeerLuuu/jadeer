#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t4 signal runtime gate (SIG-P / SIG-H / SIG-INT language level).

Compiles the signal positive fixtures with a compiler candidate and runs the
emitted .jbc on the native jadeer-vm, comparing stdout byte-for-byte.  Each
case is run twice:

  * default runtime settings;
  * automatic GC disabled (JADEER_GC_DISABLE=1);
  * aggressive automatic GC (JADEER_GC_THRESHOLD=1, JADEER_GC_BYTES=1), which
    makes every GC allocation trigger a full collection.
  Output and exit code must be identical in all three runs.

The set covers the t3 positives (basic class / abstract / trait / interface /
generic / handler kinds / snapshot semantics / trait-own-compatible), the two
t4 additions (signal_p_runtime_extra.jde: INT02/03/04/05/13/14 + P08/P09;
signal_a07_cross_module_handlers: imported function / static-method /
bound-method handlers) and both multi-module projects.

Usage (repository root):
  python compiler\\fixtures\\signal_t4_runtime_gate.py <jadeer-vm.exe> <candidate.jbc>
"""

import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXTURES = os.path.join(ROOT, "fixtures")

# name -> (entry relative to fixtures, sema-root relative to fixtures or None,
#          expected stdout)
CASES = {
    "signal_a01_class_basic": ("signal_a01_class_basic.jde", None, (
        "true\n"
        "true\n"
        "changed 1\n"
        "moved 1 press 2\n"
        "click\n"
        "true\n"
        "true\n"
        "false\n"
        "changed 2\n"
    )),
    "signal_a02_abstract": ("signal_a02_abstract.jde", None, (
        "true\n"
        "reading 21.5\n"
        "reading 21.5\n"
        "true\n"
        "reading 21.5\n"
    )),
    "signal_a03_trait": ("signal_a03_trait.jde", None, (
        "A x\n"
        "A y\n"
        "B z\n"
        "A A\n"
        "B B\n"
        "true\n"
        "false\n"
    )),
    "signal_a04_interface": ("signal_a04_interface.jde", None, (
        "true\n"
        "click space\n"
        "false\n"
        "true\n"
        "renamed a b\n"
    )),
    "signal_a05_generic": ("signal_a05_generic.jde", None, (
        "int 2\n"
        "str b\n"
        "int 5\n"
    )),
    "signal_h_handlers": ("signal_h_handlers.jde", None, (
        "top 7\n"
        "static 7\n"
        "sub 7\n"
        "base 7\n"
        "extra 7\n"
        "lambda 21\n"
        "top 1\n"
        "static 1\n"
        "sub 1\n"
        "base 1\n"
        "extra 1\n"
        "lambda 3\n"
        "top 1\n"
        "true\n"
        "true\n"
        "true\n"
        "false\n"
        "true\n"
        "true\n"
        "true\n"
    )),
    "signal_p_semantics": ("signal_p_semantics.jde", None, (
        "h 1\n"
        "h 2\n"
        "first 0\n"
        "connect-during 0\n"
        "first 0\n"
        "connect-during 0\n"
        "second 0\n"
        "cross 3\n"
        "aux 3\n"
        "recur 2\n"
        "h 2\n"
        "h 2\n"
        "caught boom\n"
        "caught= true\n"
        "connected2= true\n"
        "h 0\n"
        "disc 0\n"
        "h 0\n"
        "after= true\n"
    )),
    "signal_n10_trait_own_compatible": (
        "signal_n10_trait_own_compatible.jde", None, (
            "ping 1\n"
        )),
    "signal_p_runtime_extra": ("signal_p_runtime_extra.jde", None, (
        "cut 1\n"
        "late 1\n"
        "late-connected= false\n"
        "cut 2\n"
        "self-connected= true\n"
        "self 5\n"
        "after 5\n"
        "self-connected= false\n"
        "after 6\n"
        "probe 9 true true\n"
        "never 9\n"
        "recur 2\n"
        "recur 1\n"
        "recur 0\n"
        "tail 0\n"
        "tail 1\n"
        "tail 2\n"
        "good 7\n"
        "missing-caught\n"
        "missing-caught= true\n"
        "bad-still-connected= true\n"
        "good 8\n"
        "after-arity 8\n"
        "good 9\n"
        "after-arity 9\n"
        "more-caught\n"
        "more-caught= true\n"
        "good 10\n"
        "after-arity 10\n"
        "arg-caught arg-boom\n"
        "arg-caught= true\n"
        "receiver-once\n"
        "arg 3\n"
        "arg 4\n"
        "pair 3 4\n"
        "side 5\n"
        "pair 5 6\n"
        "late-two 5 6\n"
        "pair 7 8\n"
        "late-two 7 8\n"
        "ready 11\n"
        "ready 12\n"
        "good 11\n"
        "after-arity 11\n"
        "ret 11\n"
        "sink first 12\n"
        "first-still= true\n"
        "second-connected= false\n"
    )),
    "signal_a06_project": (
        "signal_a06_project/main.jde", "signal_a06_project", (
            "fired 1\n"
            "true\n"
            "false\n"
            "produced 1\n"
            "true\n"
        )),
    "signal_a07_cross_module_handlers": (
        "signal_a07_cross_module_handlers/main.jde",
        "signal_a07_cross_module_handlers", (
            "lib-handler 1\n"
            "static 1\n"
            "sink k 1\n"
            "true\n"
            "true\n"
            "true\n"
            "false\n"
            "static 2\n"
            "sink k 2\n"
        )),
}


def run(cmd, env=None):
    return subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                          errors="replace", timeout=240, env=env)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    vm, cand = sys.argv[1], sys.argv[2]
    tmp = tempfile.mkdtemp(prefix="signal_t4_runtime_")
    passed = 0
    failed = []
    for name in sorted(CASES):
        entry_rel, root_rel, expected = CASES[name]
        entry = os.path.join(FIXTURES, entry_rel)
        out_jbc = os.path.join(tmp, name + ".jbc")
        cmd = [vm, cand, "--entry", "main", "--max-steps", "unlimited",
               "--max-depth", "unlimited", "--max-stack-slots", "unlimited",
               "--", entry, "--emit-jbc", out_jbc]
        if root_rel is not None:
            cmd += ["--sema-root", os.path.join(FIXTURES, root_rel)]
        rc = run(cmd)
        text = rc.stdout + rc.stderr
        if rc.returncode != 0 or "SEMA: diagnostics 0" not in text or \
                not os.path.exists(out_jbc):
            print("FAIL compile", name, text[-300:])
            failed.append(name + ":compile")
            continue
        ok = True
        why = ""
        for label, env in (
                ("default", None),
                ("gc-disabled",
                 dict(os.environ, JADEER_GC_DISABLE="1")),
                ("aggro-gc",
                 dict(os.environ, JADEER_GC_THRESHOLD="1",
                      JADEER_GC_BYTES="1"))):
            rr = run([vm, out_jbc], env=env)
            got = rr.stdout.replace("\r\n", "\n")
            if rr.returncode != 0 or got != expected or rr.stderr != "":
                ok = False
                why = ("%s: rc=%s stdout=%r stderr=%r" %
                       (label, rr.returncode, got[-200:], rr.stderr[-200:]))
                break
        print(("PASS" if ok else "FAIL"), name, why)
        if ok:
            passed += 1
        else:
            failed.append(name)
    total = len(CASES)
    print("signal t4 runtime gate: %d/%d passed" % (passed, total))
    if failed:
        print("failed:", ", ".join(failed))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
