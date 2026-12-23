#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t3 泛型 emitter / 运行时 fixtures 自测脚本（compiler/fixtures 内；仅标准库）。

用法（仓库根）：
  python compiler/fixtures/gen_t3_run_tests.py \
      --native runtime-native/out/build/x64-Debug/jadeer.exe \
      --stage1 %TEMP%/ga_t3_candidate.jbc \
      [--jbc runtime-native/out/build/x64-Debug/jadeer-jbc.exe] \
      [--oracle runtime/target/release/jadeer.exe]

覆盖：
  * 正例 gen_t3_runtime_print / gen_t3_runtime_equality / gen_t3_erasure_identity /
    gen_t3_generic_methods_print：`jadeer run` exit 0 且 stdout 逐行等于期望；
    `jadeer build` -> jadeer-jbc validate exit 0；info/dump 各运行两次输出确定一致、
    info 含期望的类记录名（泛型类只发一条记录：Box/Counter/Base/IntBase）。
  * 正例项目 gen_t3_project/main.jde（--sema-root gen_t3_project）：只含泛型类型标注、
    没有显式类型实参表达式的模块也能得到替换后的静态类型 -> 输出 5/1/5。
  * 负例 gen_t3_neg_*：`check --json` exit 4 / ok=false 且含期望 code；
    `build -o tmp.jbc` exit 4 且不写镜像（既不新建也不覆盖已存在的哨兵文件）。
  * --oracle 给出时：把每个正例源码/项目放到临时目录交给 oracle `run`，要求
    oracle 与 native 的 exit/stdout 完全一致（逐字节，CRLF 归一）。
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

# (fixture, expected stdout without trailing newline, class names expected in info)
POS = [
    ("gen_t3_runtime_print.jde",
     "3\ns\ntrue\n1.5\n[1, 2]\n['a', 'b']\n(1, 'x')\n{'a': 1}\n{1, 2}\nnull\n5\nz\npair 1 2\n"
     "pair a b\n9\n9\n9\nw\nw\nw\n4\nr\n[1, 2]\n2\n1\n2\n['a', 'b']\n2\na\nb\n[[1, 2], [3]]\n1\n"
     "[['x']]\nx\n(1, 2)\n1\n('a', 2)\na\n{'k': 7}\n7\n{'m': 'v'}\nv\n12\nbs\n2.25\n[3, 4]",
     []),
    ("gen_t3_runtime_equality.jde",
     "true\nfalse\ntrue\nfalse\nfalse\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\n"
     "true\nfalse\ntrue\nfalse\ntrue\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\nfalse\n"
     "true\nfalse\ntrue\nfalse\ntrue\nfalse\nfalse\ntrue",
     []),
    ("gen_t3_erasure_identity.jde",
     "10\ns\n1\n1\ntrue\ntrue\ntrue\ntrue\nfalse\n2\n2\n7\n7\n1\n2\n2\n1\n2\n2\n4\n4\n4\n6",
     ["Box", "Counter", "Base", "IntBase"]),
    ("gen_t3_generic_methods_print.jde",
     "5\nv= 5\nhi\ns= hi\np\np\n7\n7\n8 q\n8\ntrue\n2.5\na\nb\n4",
     ["Box", "Base", "Sub"]),
    # t7 E-10 / D-08: explicit `any` print was rejected by the batch-3 emitter gate; batch 4 aligned it
    # with the oracle (print(any) -> dynamic print.render). Kept under its historical file name.
    ("gen_t3_neg_print_any.jde", "5", []),
]

PROJECT_POS = [("gen_t3_project", "5\n1\n5", ["Box"])]

# (fixture, expected diagnostic code; "EmitError" 表示 emit 阶段拒绝)
NEG = [
    ("gen_t3_neg_unbounded_len.jde", "CallArgumentType"),
    ("gen_t3_neg_unbounded_index.jde", "NotIndexable"),
    ("gen_t3_neg_unbounded_is.jde", "InvalidTypeTest"),
    ("gen_t3_neg_unbounded_compare.jde", "InvalidOperator"),
]


def norm(text):
    return text.replace("\r\n", "\n").replace("\r", "\n")


def expected_out(s):
    return s.strip("\n") + "\n"


def run(cmd, env, cwd):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=cwd)
    return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--stage1", default="")
    ap.add_argument("--jbc", default="")
    ap.add_argument("--oracle", default="")
    args = ap.parse_args()
    native = os.path.abspath(args.native)
    jbc = os.path.abspath(args.jbc) if args.jbc else os.path.join(os.path.dirname(native), "jadeer-jbc.exe")
    oracle = os.path.abspath(args.oracle) if args.oracle else ""
    env = dict(os.environ)
    if args.stage1:
        env["JADEER_STAGE1"] = os.path.abspath(args.stage1)
    tmp = tempfile.mkdtemp(prefix="ga_t3_fixtures_")
    failed = []
    total = [0]

    def report(ok, label, detail=""):
        total[0] += 1
        print(("PASS " if ok else "FAIL ") + label + ((" :: " + detail) if (detail and not ok) else ""))
        if not ok:
            failed.append(label)

    def oracle_check(name, src_path, sema_root=""):
        """把源码（或整目录）放临时目录交给 oracle；返回 (exit, stdout, stderr)。"""
        if sema_root:
            po = subprocess.run([oracle, "run", os.path.join(HERE, sema_root)],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        else:
            d = os.path.join(tmp, "oracle_" + name.replace(".jde", ""))
            os.makedirs(d, exist_ok=True)
            shutil.copyfile(src_path, os.path.join(d, "main.jde"))
            po = subprocess.run([oracle, "run", d], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        return po.returncode, po.stdout.decode("utf-8", "replace"), po.stderr.decode("utf-8", "replace")

    # ---- 正例（单文件） ----
    for name, expected, class_names in POS:
        path = os.path.join(HERE, name)
        rc, out, err = run([native, "run", path], env, REPO_ROOT)
        run_out = out
        report(rc == 0 and norm(out) == expected_out(expected), "positive run " + name,
               "exit=%d out=%r err=%s" % (rc, out[-300:], err[-600:]))
        img = os.path.join(tmp, name.replace(".jde", ".jbc"))
        rc, out, err = run([native, "build", path, "-o", img], env, REPO_ROOT)
        report(rc == 0 and os.path.isfile(img), "positive build " + name,
               "exit=%d err=%s" % (rc, err[-400:]))
        if os.path.isfile(img):
            rc, out, err = run([jbc, "validate", img], env, REPO_ROOT)
            report(rc == 0, "jbc validate " + name, "exit=%d out=%r err=%r" % (rc, out[-200:], err[-200:]))
            rc1, info1, err1 = run([jbc, "info", img], env, REPO_ROOT)
            rc2, info2, err2 = run([jbc, "info", img], env, REPO_ROOT)
            rc3, dump1, err3 = run([jbc, "dump", img], env, REPO_ROOT)
            rc4, dump2, err4 = run([jbc, "dump", img], env, REPO_ROOT)
            ok = rc1 == 0 and rc2 == 0 and rc3 == 0 and rc4 == 0 and info1 == info2 and dump1 == dump2 and len(info1) > 0 and len(dump1) > 0
            report(ok, "jbc info/dump deterministic " + name, "rc=%r,%r,%r,%r" % (rc1, rc2, rc3, rc4))
            for cn in class_names:
                present = ('class name="%s"' % cn) in dump1
                report(present, "jbc dump has class record %s in %s" % (cn, name),
                       "missing class %s" % cn)
        if oracle:
            orc, oout, oerr = oracle_check(name, path)
            report(orc == 0 and norm(oout) == norm(run_out) and norm(oout) == expected_out(expected),
                   "oracle parity " + name, "oracle exit=%d out=%r err=%s" % (orc, oout[-300:], oerr[-300:]))

    # ---- 正例（项目模式） ----
    for pdir, expected, class_names in PROJECT_POS:
        root = os.path.join(HERE, pdir)
        entry = os.path.join(root, "main.jde")
        rc, out, err = run([native, "run", entry, "--sema-root", root], env, REPO_ROOT)
        report(rc == 0 and norm(out) == expected_out(expected), "positive run project " + pdir,
               "exit=%d out=%r err=%s" % (rc, out[-300:], err[-600:]))
        img = os.path.join(tmp, pdir + ".jbc")
        rc, out, err = run([native, "build", entry, "--sema-root", root, "-o", img], env, REPO_ROOT)
        report(rc == 0 and os.path.isfile(img), "positive build project " + pdir,
               "exit=%d err=%s" % (rc, err[-400:]))
        if os.path.isfile(img):
            rc, out, err = run([jbc, "validate", img], env, REPO_ROOT)
            report(rc == 0, "jbc validate project " + pdir, "exit=%d out=%r" % (rc, out[-200:]))
            rc, info, err = run([jbc, "info", img], env, REPO_ROOT)
            ok = rc == 0
            for cn in class_names:
                ok = ok and (('class name="%s"' % cn) in info or cn in info)
            report(ok, "jbc info project " + pdir, "exit=%d" % rc)
        if oracle:
            orc, oout, oerr = oracle_check("project_" + pdir, entry, pdir)
            report(orc == 0 and norm(oout) == expected_out(expected), "oracle parity project " + pdir,
                   "oracle exit=%d out=%r err=%s" % (orc, oout[-300:], oerr[-300:]))

    # ---- 负例 ----
    for name, code in NEG:
        path = os.path.join(HERE, name)
        rc, out, err = run([native, "check", path, "--json"], env, REPO_ROOT)
        doc = None
        for text in (out.strip(), err.strip()):
            try:
                cand = json.loads(text)
                if isinstance(cand, dict) and "diagnostics" in cand:
                    doc = cand
                    break
            except Exception:
                pass
        codes = [d.get("code") for d in (doc or {}).get("diagnostics", [])]
        ok = rc == 4 and doc is not None and doc.get("ok") is False and code in codes
        report(ok, "negative check " + name, "exit=%d codes=%r" % (rc, codes[:8]))
        # build 必须失败且不写镜像（也不覆盖已存在的哨兵文件）。
        out_jbc = os.path.join(tmp, name.replace(".jde", ".jbc"))
        sentinel = b"T3-SENTINEL-NO-OVERWRITE"
        with open(out_jbc, "wb") as handle:
            handle.write(sentinel)
        rc, out, err = run([native, "build", path, "-o", out_jbc], env, REPO_ROOT)
        unchanged = os.path.isfile(out_jbc) and open(out_jbc, "rb").read() == sentinel
        report(rc == 4 and unchanged, "negative build no-write " + name,
               "exit=%d exists=%s" % (rc, os.path.isfile(out_jbc)))

    print("gen_t3 fixtures: %d passed, %d failed" % (total[0] - len(failed), len(failed)))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
