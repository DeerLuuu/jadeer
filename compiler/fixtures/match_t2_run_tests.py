#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t2 frontend fixture tests for match / case (batch 4).

Usage:
    python compiler/fixtures/match_t2_run_tests.py \
        --native runtime-native/out/build/x64-Debug/jadeer.exe \
        --stage1 <candidate.jbc> [--strict-emit] [--verbose]

What it checks (t2 = frontend only):
  * positive fixtures (`match_t2_*_pos.jde` and the `match_t2_project_*_pos`
    directories): native `check --json` finishes with zero lex/parse/sema
    diagnostics.  The emitter belongs to t3, so emit-phase problems are tolerated
    by default (pass --strict-emit after t3 to require exit 0 / ok=true).
  * negative fixtures: `jadeer build` fails (exit 4) and writes no image; the
    structured diagnostics contain a semantic diagnostic whose code is in the
    expected set.  For parser rejects (codes is None) any lex/parse diagnostic
    is enough (and the build must fail).
  * project fixtures (a directory with main.jde + lib.jde) run with
    --sema-root <dir>.

The expected codes match the frozen contract (docs/JADEER_MATCH_CASE_CONTRACT.md
§7).  Standard library only.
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
    ("match_t2_basic_pos.jde", "single"),
    ("match_t2_literals_pos.jde", "single"),
    ("match_t2_enums_pos.jde", "single"),
    ("match_t2_or_as_pos.jde", "single"),
    ("match_t2_containers_pos.jde", "single"),
    ("match_t2_classes_pos.jde", "single"),
    ("match_t2_bind_guard_pos.jde", "single"),
    ("match_t2_interactions_pos.jde", "single"),
    ("match_t2_project_pos", "project"),
    ("match_t2_project_alias_pos", "project"),
    ("match_t2_project_wildcard_pos", "project"),
    ("match_t2_project_trait_pos", "project"),
]

# (fixture, kind, expected codes or None for a lex/parse reject)
NEGATIVE = [
    # ---- L1: new match/case diagnostics ----
    ("match_t2_neg_exh_any.jde", "single", ["MatchNotExhaustive"]),
    ("match_t2_neg_exh_bool.jde", "single", ["MatchNotExhaustive"]),
    ("match_t2_neg_exh_enum_missing.jde", "single", ["MatchNotExhaustive"]),
    ("match_t2_neg_exh_nullable_enum.jde", "single", ["MatchNotExhaustive"]),
    ("match_t2_neg_exh_guard.jde", "single", ["MatchNotExhaustive"]),
    ("match_t2_neg_unreachable_wildcard.jde", "single", ["UnreachableMatchArm"]),
    ("match_t2_neg_unreachable_enum.jde", "single", ["UnreachableMatchArm"]),
    ("match_t2_neg_unreachable_comment.jde", "single", ["UnreachableMatchArm"]),
    ("match_t2_neg_pattern_literal.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_enum.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_void.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_tuple_rest.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_tuple_len.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_tuple_variadic.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_sequence.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_map.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_map_dup_key.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_class.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_pattern_interface.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_or_binding.jde", "single", ["PatternBindingMismatch"]),
    ("match_t2_neg_dup_binding.jde", "single", ["DuplicatePatternBinding"]),
    ("match_t2_neg_guard_bool.jde", "single", ["GuardMustBeBool"]),
    ("match_t2_neg_class_head_builtin.jde", "single", ["InvalidClassPatternType"]),
    ("match_t2_neg_class_head_trait.jde", "single", ["InvalidClassPatternType"]),
    ("match_t2_neg_class_head_interface_fields.jde", "single", ["InvalidClassPatternType"]),
    ("match_t2_neg_class_field_static.jde", "single", ["InvalidClassPatternField"]),
    ("match_t2_neg_class_field_method.jde", "single", ["InvalidClassPatternField"]),
    ("match_t2_neg_class_field_unknown.jde", "single", ["InvalidClassPatternField"]),
    # ---- L2: reused existing codes ----
    ("match_t2_neg_l2_undefined_enum.jde", "single", ["UndefinedName"]),
    ("match_t2_neg_l2_scope.jde", "single", ["UndefinedName"]),
    ("match_t2_neg_l2_member.jde", "single", ["UnknownMember"]),
    ("match_t2_neg_l2_static_path.jde", "single", ["UnknownMember"]),
    ("match_t2_neg_l2_type.jde", "single", ["UnknownType"]),
    ("match_t2_neg_l2_reserved.jde", "single", ["ReservedName"]),
    ("match_t2_neg_l2_generic_head.jde", "single", ["TypeArgumentCount"]),
    ("match_t2_neg_l2_nullable_op.jde", "single", ["InvalidOperator"]),
    ("match_t2_neg_l2_missing_return.jde", "single", ["MissingReturn"]),
    ("match_t2_neg_l2_unassigned.jde", "single", ["UnassignedLocal"]),
    ("match_t2_neg_l2_break.jde", "single", ["BreakOutsideLoop"]),
    # ---- reject_ok (D-04 / D-05) ----
    ("match_t2_neg_d04_alias_enum.jde", "single", ["PatternTypeMismatch"]),
    ("match_t2_neg_d05_assign_binding.jde", "single", ["AssignToConst"]),
    ("match_t2_neg_d05_aug_binding.jde", "single", ["AssignToConst"]),
    ("match_t2_neg_d05_out_binding.jde", "single", ["AssignToConst"]),
    # ---- L3: parser rejects ----
    ("match_t2_neg_parse_single_line_arm.jde", "single", None),
    ("match_t2_neg_parse_match_expr_var.jde", "single", None),
    ("match_t2_neg_parse_match_expr_return.jde", "single", None),
    ("match_t2_neg_parse_empty_match.jde", "single", None),
    ("match_t2_neg_parse_empty_arm.jde", "single", None),
    ("match_t2_neg_parse_negative_literal.jde", "single", None),
    ("match_t2_neg_parse_when.jde", "single", None),
    ("match_t2_neg_parse_else.jde", "single", None),
    ("match_t2_neg_parse_comma.jde", "single", None),
    ("match_t2_neg_parse_rest_not_last.jde", "single", None),
    ("match_t2_neg_parse_array_doublestar.jde", "single", None),
    ("match_t2_neg_parse_map_key.jde", "single", None),
    ("match_t2_neg_parse_class_positional.jde", "single", None),
    ("match_t2_neg_parse_class_shorthand.jde", "single", None),
    ("match_t2_neg_parse_generic_head.jde", "single", None),
    ("match_t2_neg_parse_generic_enum.jde", "single", None),
    ("match_t2_neg_parse_case_outside.jde", "single", None),
    ("match_t2_neg_parse_missing_colon.jde", "single", None),
    ("match_t2_neg_parse_guard_break.jde", "single", None),
    # ---- cross-module negatives ----
    ("match_t2_neg_project_exh", "project", ["MatchNotExhaustive"]),
    ("match_t2_neg_project_enum", "project", ["PatternTypeMismatch"]),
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


def entry_and_extra(rel, kind):
    entry = os.path.join(HERE, rel)
    extra = []
    if kind == "project":
        entry = os.path.join(HERE, rel, "main.jde")
        extra = ["--sema-root", os.path.join(HERE, rel)]
    return entry, extra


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
    tmp = tempfile.mkdtemp(prefix="match_t2_fixtures_")
    passed = 0
    failed = []
    try:
        for rel, kind in POSITIVE:
            entry, extra = entry_and_extra(rel, kind)
            rc, out, err = run([native, "check", entry, "--json"] + extra, env)
            doc = parse_doc(out) or parse_doc(err)
            problems = []
            if doc is None:
                problems.append("no JSON diagnostics document (exit=%d)" % rc)
            else:
                front = [d for d in doc.get("diagnostics", []) if d.get("phase") in ("lex", "parse", "sema")]
                if front:
                    problems.append("frontend diagnostics: %r" % (
                        [(d.get("phase"), d.get("code"), d.get("message")) for d in front[:5]],))
                if args.strict_emit and (rc != 0 or not doc.get("ok", False)):
                    problems.append("strict-emit: exit=%d ok=%r stderr=%s" % (rc, doc.get("ok"), err[:300]))
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
        for rel, kind, codes in NEGATIVE:
            entry, extra = entry_and_extra(rel, kind)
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
                problems.append("no JSON diagnostics document (exit=%d)" % jrc)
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
                        problems.append("expected one of %r in sema diagnostics, got %r" % (
                            sorted(want), sorted(str(x) for x in got)))
            if args.verbose:
                print(("PASS " if not problems else "FAIL ") + rel)
            if problems:
                failed.append((rel, problems))
            else:
                passed += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    total = passed + len(failed)
    print("match t2 fixtures: %d selected, %d passed, %d failed" % (total, passed, len(failed)))
    for rel, problems in failed:
        print("FAIL " + rel)
        for p in problems:
            print("   - " + p)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
