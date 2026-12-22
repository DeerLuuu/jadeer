#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t4 abstract / trait / interface / implements / uses fixture gate.

Runs the `oop_*` fixtures with a single-stage native candidate (JADEER_STAGE1):

  * positives (`oop_*.jde`, `oop_project_*` dirs): `run` must exit 0 and print the
    expected stdout; `build` + `jadeer-jbc validate` must succeed;
  * negatives (`oop_neg_*.jde`): `check --json` must exit 4 / ok=false with the
    expected diagnostic code, and `build` must not write the target `.jbc`.

Optional `--oracle <rust jadeer.exe>` re-measures the positives with the oracle and
requires byte-identical stdout (negatives: the oracle must also reject, except the
documented native v1 narrowing `oop_neg_exception_combo`).

Usage (repo root):
  python compiler/fixtures/oop_run_tests.py \
      --native runtime-native/out/build/x64-Debug/jadeer.exe \
      --stage1 %TEMP%/ga_t4_candidate.jbc \
      [--jbc runtime-native/out/build/x64-Debug/jadeer-jbc.exe] \
      [--oracle runtime/target/release/jadeer.exe]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))

POSITIVE = {
    "oop_abstract_basic.jde": "4\nsq:a\na\n6\nbox:b\nb\ntrue\ntrue\nfalse\n",
    "oop_abstract_generic.jde": "10\n4\n7\n11\ns\nok\n",
    "oop_trait_basic.jde": "1\n1\n12\n3\nclass\nclass\n9\n1\n2\n1\ntrue\ntrue\nfalse\n20\n10\n3\ntrue\ntrue\n",
    "oop_trait_static_order.jde": "9\n7\ntrait-static\nclass-static\nbase-field\ntrait-field\nown-trait-field\nclass-field\n",
    "oop_interface_basic.jde": "P:p\nq\nP:q/q\nR:r/r\nz\nP:z\nR:r\n9\n10\ntrue\nfalse\ntrue\nr\n",
    "oop_interface_explicit.jde": "7\n8\n10\n5\n",
    "oop_interface_inherit.jde": "3\n1\n1\nt\nu\ntrue\ntrue\ntrue\ntrue\n1\n",
    "oop_interface_generic.jde": "3\ns\n6\n6\ntrue\ntrue\n6\n",
    "oop_interface_aug.jde": "2\n6\nc!\n9\n9\n10\n10\n",
    "oop_interface_nullable_ok.jde": "null\n5\n",
    "oop_trait_module_const_init.jde": "5\n12\n1\n",
    "oop_trait_const_same_ok.jde": "3\n",
    "oop_trait_uses_const_same_ok.jde": "3\n",
    "oop_generic_combos.jde": "3\n2\nshown\n4\n4\n8\n8\n5\nhi!\nok!\n",
    "oop_project_iface": "P:p\np\n1\n5\nE:e\ntrue\n",
    "oop_project_trait": "hi\nhi!\ntrue\nfalse\nhi\ntrue\n",
}

NEGATIVE = {
    "oop_neg_abstract_instantiate.jde": "InstantiateAbstractClass",
    "oop_neg_abstract_unimplemented.jde": "UnimplementedAbstractMethod",
    "oop_neg_bodyless_plain.jde": "AbstractMethodNotAllowed",
    "oop_neg_abstract_static.jde": "InvalidAbstractMethod",
    "oop_neg_reabstract.jde": "InvalidAbstractMethod",
    "oop_neg_trait_unknown.jde": "UnknownTrait",
    "oop_neg_trait_conflict.jde": "TraitMemberConflict",
    "oop_neg_trait_cycle.jde": "TraitUseCycle",
    "oop_neg_trait_as_type.jde": "InvalidTraitUse",
    "oop_neg_trait_own_conflict.jde": "TraitMemberConflict",
    "oop_neg_trait_base_conflict.jde": "TraitMemberConflict",
    "oop_neg_interface_missing.jde": "InterfaceNotSatisfied",
    "oop_neg_interface_mismatch.jde": "InterfaceImplementationMismatch",
    "oop_neg_explicit_wrong.jde": "InvalidExplicitInterfaceImplementation",
    "oop_neg_explicit_static.jde": "InvalidExplicitInterfaceImplementation",
    "oop_neg_interface_duplicate.jde": "DuplicateInterface",
    "oop_neg_interface_conflict.jde": "InterfaceMemberConflict",
    "oop_neg_interface_parent.jde": "InvalidInterfaceParent",
    "oop_neg_implements_non_interface.jde": "InvalidImplementedType",
    "oop_neg_interface_instantiate.jde": "InstantiateInterface",
    "oop_neg_underscore_property.jde": "InvalidInterfaceMember",
    "oop_neg_exception_combo.jde": "UnsupportedExceptionClass",
    "oop_neg_iface_nullable_property.jde": "InterfaceImplementationMismatch",
    "oop_neg_iface_nullable_param.jde": "InterfaceImplementationMismatch",
    "oop_neg_generic_nullable_property.jde": "InterfaceImplementationMismatch",
    "oop_neg_trait_nullable_field_conflict.jde": "TraitMemberConflict",
    "oop_neg_trait_nullable_method_conflict.jde": "TraitMemberConflict",
    "oop_neg_trait_base_nullable_conflict.jde": "TraitMemberConflict",
    "oop_neg_uses_before_extends.jde": "MisplacedHeaderClause",
    "oop_neg_trait_const_diff_conflict.jde": "TraitMemberConflict",
    "oop_neg_trait_uses_const_diff_conflict.jde": "TraitMemberConflict",
    "oop_neg_trait_const_type_conflict.jde": "TraitMemberConflict",
}

# Oracle accepts, native must reject by contract/errata:
#   * D-01: exception classes cannot mix in traits (UnsupportedExceptionClass);
#   * D-15 (t16): contract §4.4 requires trait/class const compatibility to compare
#     structural constant values; oracle is more lenient and lets the derived const
#     win even when the values differ. Native follows the contract and reports
#     TraitMemberConflict for different values.
ORACLE_ACCEPTS = {
    "oop_neg_exception_combo.jde",
    "oop_neg_trait_const_diff_conflict.jde",
    "oop_neg_trait_uses_const_diff_conflict.jde",
}


def norm(data):
    return data.replace(b"\r\n", b"\n").replace(b"\r", b"\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", required=True)
    ap.add_argument("--jbc", default="")
    ap.add_argument("--oracle", default="")
    args = ap.parse_args()
    native = os.path.abspath(args.native)
    candidate = os.path.abspath(args.stage1)
    jbc = os.path.abspath(args.jbc) if args.jbc else os.path.join(os.path.dirname(native), "jadeer-jbc.exe")
    oracle = os.path.abspath(args.oracle) if args.oracle else ""
    env = dict(os.environ)
    env["JADEER_STAGE1"] = candidate
    tmp = tempfile.mkdtemp(prefix="ga_t4_oop_")
    passed = 0
    failed = 0

    def report(ok, label, detail=""):
        nonlocal passed, failed
        if ok:
            passed += 1
            print("PASS " + label)
        else:
            failed += 1
            print("FAIL " + label + ((" :: " + detail) if detail else ""))

    def run(cmd, cwd=REPO_ROOT, use_oracle=False):
        e = dict(os.environ) if use_oracle else env
        if use_oracle:
            e.pop("JADEER_STAGE1", None)
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=cwd, env=e)
        return p.returncode, p.stdout, p.stderr

    for name, expected in sorted(POSITIVE.items()):
        path = os.path.join(HERE, name)
        is_dir = os.path.isdir(path)
        entry = os.path.join(path, "main.jde") if is_dir else path
        extra = ["--sema-root", path] if is_dir else []
        rc, out, err = run([native, "run", entry] + extra)
        report(rc == 0 and norm(out).decode("utf-8", "replace") == expected, "run " + name,
               "rc=%d out=%r err=%r" % (rc, out[:300], err[:300]))
        img = os.path.join(tmp, name + ".jbc")
        rc, out, err = run([native, "build", entry, "-o", img] + extra)
        ok = rc == 0 and os.path.isfile(img)
        if ok:
            vrc, _vo, _ve = run([jbc, "validate", img])
            ok = vrc == 0
        report(ok, "build+validate " + name, "rc=%d err=%r" % (rc, err[:300]))
        # determinism: second build must be byte-identical
        img2 = os.path.join(tmp, name + ".2.jbc")
        rc2, _o2, _e2 = run([native, "build", entry, "-o", img2] + extra)
        same = rc2 == 0 and os.path.isfile(img2) and open(img, "rb").read() == open(img2, "rb").read()
        report(same, "deterministic " + name)
        if oracle:
            if is_dir:
                orc, oout, oerr = run([oracle, "run", path], use_oracle=True)
            else:
                od = tempfile.mkdtemp(prefix="ga_t4_oop_or_", dir=tmp)
                shutil.copyfile(path, os.path.join(od, "main.jde"))
                orc, oout, oerr = run([oracle, "run", od], use_oracle=True)
            report(orc == 0 and norm(oout).decode("utf-8", "replace") == expected, "oracle " + name,
                   "rc=%d out=%r err=%r" % (orc, oout[:300], oerr[:300]))

    for name, code in sorted(NEGATIVE.items()):
        path = os.path.join(HERE, name)
        rc, out, err = run([native, "check", path, "--json"])
        ok = rc == 4
        codes = []
        try:
            doc = json.loads(out.decode("utf-8", "replace"))
            ok = ok and doc.get("ok") is False
            codes = [d.get("code") for d in doc.get("diagnostics", [])]
            ok = ok and code in codes
        except Exception:
            ok = False
        report(ok, "reject " + name + " [" + code + "]", "rc=%d codes=%r" % (rc, codes[:6]))
        img = os.path.join(tmp, name + ".jbc")
        rc, out, err = run([native, "build", path, "-o", img])
        report(rc != 0 and not os.path.exists(img), "neg no-write " + name)
        report(not os.path.exists(img), "neg no-image " + name)
        if oracle:
            od = tempfile.mkdtemp(prefix="ga_t4_oop_or_", dir=tmp)
            shutil.copyfile(path, os.path.join(od, "main.jde"))
            orc, oout, oerr = run([oracle, "check", od], use_oracle=True)
            accepted = orc == 0
            if name in ORACLE_ACCEPTS:
                report(accepted, "oracle narrowing accepts " + name)
            else:
                report(not accepted, "oracle rejects " + name)

    shutil.rmtree(tmp, ignore_errors=True)
    print("oop fixtures: %d passed, %d failed" % (passed, failed))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
