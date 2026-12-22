#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t2 泛型前端 fixtures 自测脚本（compiler/fixtures 内；不依赖第三方包）。

用法（仓库根）：
  python compiler/fixtures/gen_t2_run_tests.py \
      --native runtime-native/out/build/x64-Debug/jadeer.exe \
      --stage1 %TEMP%/ga_t2_candidate.jbc

覆盖：
  * 正例 gen_t2_positive_matrix.jde / gen_t2_bound_views.jde / gen_t2_erasure_runtime.jde
    -> `jadeer run <file>` exit 0 且 stdout 逐行等于期望；
  * 正例项目 gen_t2_project/main.jde（--sema-root gen_t2_project）-> 输出 5/hi/6（含 D-06
    跨模块泛型继承 native-only 输出 6）；
  * 负例 gen_t2_neg_*.jde：`jadeer build <file> -o <tmp>` 必须 exit 4、ok=false（build 不产生
    诊断 JSON 时用 check --json 复核）、诊断含期望 code（语法负例只要求 parse 拒绝），
    且目标 .jbc 不存在（不写镜像）。

脚本只读 fixtures；临时输出放系统临时目录。
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def norm(text):
    return text.replace("\r\n", "\n").strip("\n")


POS = [
    ("gen_t2_positive_matrix.jde", None,
     "4\n5\n2\n5\nu\n9\n7\n1\nk\n3\n8\n2\n4\n4\nhi\nhi\n5\nwoof\n1\n2\n2\n5\n9\nhi jade\n4\ntrue\ntrue\n1\n3"),
    ("gen_t2_bound_views.jde", None, "6\n11\nwoof\n...\nj\ntrue\nfalse"),
    ("gen_t2_erasure_runtime.jde", None, "true\ntrue\ntrue\ntrue\n1\n2\n2\n1\nz"),
    ("gen_t2_positive_is_as_bounds.jde", None, "true\nfalse\nwoof"),
    ("gen_t2_old_index_member.jde", None, "2\n5\n7\n1"),
]

# (fixture, expected diagnostic code or None for any parse/sema rejection)
NEG = [
    ("gen_t2_neg_dup_tp.jde", "TypeParamNameConflict"),
    ("gen_t2_neg_shadow_tp.jde", "TypeParamNameConflict"),
    ("gen_t2_neg_bound_nullable.jde", "InvalidTypeParamBound"),
    ("gen_t2_neg_bound_cycle.jde", "TypeParamBoundCycle"),
    ("gen_t2_neg_bound_cycle_nested.jde", "TypeParamBoundCycle"),
    ("gen_t2_neg_bound_mismatch_type.jde", "TypeArgumentBoundMismatch"),
    ("gen_t2_neg_bound_mismatch_call.jde", "TypeArgumentBoundMismatch"),
    ("gen_t2_neg_static_class_tp.jde", "ClassTypeParamInStaticMember"),
    ("gen_t2_neg_static_field_class_tp.jde", "ClassTypeParamInStaticMember"),
    ("gen_t2_neg_tp_value.jde", "InvalidTypeParamUse"),
    ("gen_t2_neg_tp_bare_value.jde", "InvalidTypeParamUse"),
    ("gen_t2_neg_tp_not_allowed_main.jde", "TypeParamNotAllowed"),
    ("gen_t2_neg_bare_generic.jde", "TypeArgumentCount"),
    ("gen_t2_neg_no_inference.jde", "TypeArgumentCount"),
    ("gen_t2_neg_wrong_count.jde", "TypeArgumentCount"),
    ("gen_t2_neg_non_generic_args.jde", "TypeArgumentCount"),
    ("gen_t2_neg_ctor_extra_args.jde", "TypeArgumentCount"),
    ("gen_t2_neg_ctor_no_class_args.jde", "TypeArgumentCount"),
    ("gen_t2_neg_invariance.jde", "TypeMismatch"),
    ("gen_t2_neg_unbounded_add.jde", "InvalidOperator"),
    ("gen_t2_neg_hash_unbounded.jde", "UnhashableDictionaryKey"),
    ("gen_t2_neg_is_typeparam.jde", "InvalidTypeTest"),
    ("gen_t2_neg_override_mismatch.jde", "OverrideSignatureMismatch"),
    ("gen_t2_neg_extends_bare_generic.jde", "TypeArgumentCount"),
    ("gen_t2_neg_extends_bound_mismatch.jde", "TypeArgumentBoundMismatch"),
    ("gen_t2_neg_tp_not_allowed_init.jde", "TypeParamNotAllowed"),
    ("gen_t2_neg_reserved_tp_underscore.jde", "ReservedName"),
    ("gen_t2_neg_syntax_trailing_comma_tp.jde", None),
    ("gen_t2_neg_syntax_empty_tp.jde", None),
    ("gen_t2_neg_syntax_multi_bound.jde", None),
    ("gen_t2_neg_syntax_generic_trait.jde", None),
    ("gen_t2_neg_syntax_file_trait.jde", None),
    ("gen_t2_neg_syntax_generic_enum.jde", None),
    ("gen_t2_neg_tp_shadow_new.jde", "InvalidTypeParamUse"),
    ("gen_t2_neg_tp_shadow_static.jde", "InvalidTypeParamUse"),
    ("gen_t2_neg_tp_shadow_const.jde", "InvalidTypeParamUse"),
    ("gen_t2_neg_tp_shadow_builtin.jde", "InvalidTypeParamUse"),
    ("gen_t2_neg_is_unbounded.jde", "InvalidTypeTest"),
    ("gen_t2_neg_as_generic_nonany.jde", "InvalidTypeTest"),
    ("gen_t2_neg_bound_unknown_once.jde", "UnknownType"),
]


def make_env(args):
    env = dict(os.environ)
    if args.stage1:
        env["JADEER_STAGE1"] = os.path.abspath(args.stage1)
    if args.vm:
        env["JADEER_VM"] = os.path.abspath(args.vm)
    return env


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default="")
    ap.add_argument("--vm", default="")
    args = ap.parse_args()
    env = make_env(args)
    tmp = tempfile.mkdtemp(prefix="ga_t2_fixtures_")
    failed = []

    def report(ok, label, detail=""):
        print(("PASS " if ok else "FAIL ") + label + ((" :: " + detail) if (detail and not ok) else ""))
        if not ok:
            failed.append(label)

    for name, sema_root, expected in POS:
        path = os.path.join(HERE, name)
        cmd = [args.native, "run", path]
        if sema_root:
            cmd += ["--sema-root", os.path.join(HERE, sema_root)]
        proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=os.path.dirname(HERE) + os.sep + "..")
        out = proc.stdout.decode("utf-8", "replace")
        err = proc.stderr.decode("utf-8", "replace")
        ok = proc.returncode == 0 and norm(out) == expected
        report(ok, "positive " + name, "exit=%d out=%r err=%s" % (proc.returncode, out[-400:], err[-600:]))

    # 跨模块项目正例（D-06 输出 6 为 native-only 期望）。
    pentry = os.path.join(HERE, "gen_t2_project", "main.jde")
    proc = subprocess.run([args.native, "run", pentry, "--sema-root", os.path.join(HERE, "gen_t2_project")],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=os.path.dirname(HERE) + os.sep + "..")
    out = proc.stdout.decode("utf-8", "replace")
    err = proc.stderr.decode("utf-8", "replace")
    report(proc.returncode == 0 and norm(out) == "5\nhi\n6", "positive gen_t2_project/main.jde",
           "exit=%d out=%r err=%s" % (proc.returncode, out[-400:], err[-600:]))

    for name, code in NEG:
        path = os.path.join(HERE, name)
        out_jbc = os.path.join(tmp, name.replace(".jde", ".jbc"))
        proc = subprocess.run([args.native, "check", path, "--json"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
                              cwd=os.path.dirname(HERE) + os.sep + "..")
        doc = None
        text = proc.stdout.decode("utf-8", "replace")
        try:
            doc = json.loads(text)
        except Exception:
            doc = None
        codes = [d.get("code") for d in (doc or {}).get("diagnostics", [])]
        ok = proc.returncode == 4 and doc is not None and doc.get("ok") is False
        if ok and code is not None:
            ok = code in codes
        # t10 F-6：未知上界只报一次 UnknownType（签名多趟解析去重）。
        if ok and name == "gen_t2_neg_bound_unknown_once.jde":
            ok = codes.count("UnknownType") == 1
        # build 必须失败且不写 .jbc
        if ok:
            bproc = subprocess.run([args.native, "build", path, "-o", out_jbc], stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
                                   cwd=os.path.dirname(HERE) + os.sep + "..")
            ok = bproc.returncode == 4 and not os.path.exists(out_jbc)
        report(ok, "negative " + name, "exit=%d codes=%r" % (proc.returncode, codes[:8]))

    print("gen_t2 fixtures: %d passed, %d failed" % (len(POS) + 1 + len(NEG) - len(failed), len(failed)))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
