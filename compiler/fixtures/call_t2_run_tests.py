#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t2 frontend fixture tests: new call-syntax positive/negative fixtures.

Usage:
    python compiler/fixtures/call_t2_run_tests.py \
        --native runtime-native/out/build/x64-Debug/jadeer.exe \
        --stage1 <candidate.jbc> [--strict-emit] [--verbose]

What it checks (t2 = frontend only):
  * positive fixtures: native compile reaches the end of Sema/HIR lowering with zero
    diagnostics in phases lex/parse/sema.  The emitter is owned by t3, so emit-phase
    errors are tolerated by default (pass --strict-emit once t3 is implemented to
    require exit 0 / ok=true and a written image).
  * negative fixtures: `jadeer build` fails (exit 4) without writing an image; the
    structured diagnostics document contains at least one semantic diagnostic whose
    code is in the expected code set (or, for L3 parse fixtures, a lex/parse error).
  * project fixtures (a directory containing main.jde + lib.jde) run with
    --sema-root <dir>.
Standard library only.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

POSITIVE = [
    ("call_t2_default_pos.jde", "single"),
    ("call_t2_keyword_pos.jde", "single"),
    ("call_t2_varargs_pos.jde", "single"),
    ("call_t2_out_pos.jde", "single"),
    ("call_t2_spread_pos.jde", "single"),
    ("call_t2_interaction_pos.jde", "single"),
    ("call_t2_project", "project"),
]

# (fixture, kind, expected codes) ; codes == None means: any lex/parse diagnostic (L3).
NEGATIVE = [
    ("call_t2_neg_param_list.jde", "single", ["InvalidParameterList"]),
    ("call_t2_neg_default_expr.jde", "single",
     ["TypeMismatch", "NotConstantExpression", "NullLiteralNotAllowed", "VoidTypeNotAllowed",
      "InvalidSelfUse", "UndefinedName"]),
    ("call_t2_neg_keyword.jde", "single",
     ["UnknownKeywordArgument", "DuplicateArgument", "CallArgumentCount"]),
    ("call_t2_neg_varargs.jde", "single",
     ["CallArgumentType", "UnknownKeywordArgument", "DuplicateArgument"]),
    ("call_t2_neg_out.jde", "single",
     ["InvalidOutArgument", "CallArgumentType", "OutParameterUnassigned", "DuplicateArgument",
      "UnassignedLocal"]),
    ("call_t2_neg_spread.jde", "single",
     ["InvalidSpreadArgument", "CallArgumentType", "CallArgumentCount"]),
    ("call_t2_neg_out_spread.jde", "single", ["InvalidOutArgument"]),
    ("call_t2_neg_builtin.jde", "single",
     ["UnknownKeywordArgument", "InvalidSpreadArgument", "InvalidOutArgument"]),
    ("call_t2_neg_override.jde", "single",
     ["OverrideSignatureMismatch", "TraitMemberConflict", "InterfaceImplementationMismatch"]),
    ("call_t2_neg_d03_class_const_default.jde", "single", ["NotConstantExpression"]),
    ("call_t2_neg_d04_enum_into_int.jde", "single", ["TypeMismatch"]),
    ("call_t2_neg_d05_dynamic.jde", "single",
     ["UnknownKeywordArgument", "InvalidSpreadArgument", "InvalidOutArgument"]),
    ("call_t2_neg_parse_positional_after_keyword.jde", "single", None),
    ("call_t2_neg_parse_star_default.jde", "single", None),
    ("call_t2_neg_parse_kwout.jde", "single", None),
    ("call_t2_project_neg", "project", ["UnknownKeywordArgument", "CallArgumentType"]),
]


def run(cmd, env):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
    return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")


def parse_doc(text):
    for t in (text.strip(),):
        try:
            d = json.loads(t)
            if isinstance(d, dict) and "diagnostics" in d:
                return d
        except Exception:
            pass
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default=os.environ.get("JADEER_STAGE1", ""))
    ap.add_argument("--strict-emit", action="store_true")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    if not args.stage1 or not os.path.isfile(args.stage1):
        print("--stage1 <candidate.jbc> is required (or set JADEER_STAGE1)")
        return 2
    native = os.path.abspath(args.native)
    stage1 = os.path.abspath(args.stage1)
    env = dict(os.environ)
    env["JADEER_STAGE1"] = stage1
    tmp = tempfile.mkdtemp(prefix="call_t2_fixtures_")
    passed = 0
    failed = []
    try:
        for rel, kind in POSITIVE:
            entry = os.path.join(HERE, rel)
            extra = []
            if kind == "project":
                entry = os.path.join(HERE, rel, "main.jde")
                extra = ["--sema-root", os.path.join(HERE, rel)]
            rc, out, err = run([native, "check", entry, "--json"] + extra, env)
            doc = parse_doc(out) or parse_doc(err)
            problems = []
            if doc is None:
                problems.append("no JSON diagnostics document (exit=%d)" % rc)
            else:
                front = [d for d in doc.get("diagnostics", []) if d.get("phase") in ("lex", "parse", "sema")]
                if front:
                    problems.append("frontend diagnostics: %r" % ([(d.get("phase"), d.get("code"), d.get("message")) for d in front[:5]],))
                if args.strict_emit and (rc != 0 or not doc.get("ok", False)):
                    problems.append("strict-emit: exit=%d ok=%r" % (rc, doc.get("ok")))
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
        for rel, kind, codes in NEGATIVE:
            entry = os.path.join(HERE, rel)
            extra = []
            if kind == "project":
                entry = os.path.join(HERE, rel, "main.jde")
                extra = ["--sema-root", os.path.join(HERE, rel)]
            img = os.path.join(tmp, rel.replace(os.sep, "_") + ".jbc")
            if os.path.exists(img):
                os.remove(img)
            rc, out, err = run([native, "build", entry, "-o", img] + extra, env)
            problems = []
            if rc == 0:
                problems.append("build accepted a negative fixture (exit 0)")
            if os.path.exists(img):
                problems.append("negative fixture wrote an image")
            jrc, jout, jerr = run([native, "check", entry, "--json"] + extra, env)
            doc = parse_doc(jout) or parse_doc(jerr)
            if doc is None:
                problems.append("no JSON diagnostics document")
            else:
                diags = doc.get("diagnostics", [])
                if doc.get("ok", True):
                    problems.append("check --json has ok=true")
                if codes is None:
                    if not any(d.get("phase") in ("lex", "parse") for d in diags):
                        problems.append("expected a lex/parse diagnostic, got %r" % ([d.get("code") for d in diags[:5]],))
                else:
                    got = set(d.get("code") for d in diags if d.get("phase") == "sema")
                    want = set(codes)
                    if not (got & want):
                        problems.append("expected one of %r in sema diagnostics, got %r" % (sorted(want), sorted(str(x) for x in got)))
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    total = passed + len(failed)
    print("call t2 fixtures: %d selected, %d passed, %d failed" % (total, passed, len(failed)))
    for rel, problems in failed:
        print("FAIL " + rel)
        for p in problems:
            print("   - " + p)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
