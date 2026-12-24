#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""closures_t2_* 前端（Parser/AST/Sema/HIR）fixture 门禁（t2）。

设计：t2 交付时 native 自举镜像的 emitter 尚未实现闭包/动态调用/函数值发射
（t3 负责），所以这里用 **Rust oracle 运行 compiler/src**（即用 oracle VM 执行本批
修改后的自举编译器源码）来做纯前端验证：

  * 正例：`run compiler/src -- <fixture> --hir [--sema-root <dir>]`
         要求 Sema 诊断数为 0 且 lowering 产出 HIR（单文件 "HIR: functions"，
          项目模式 "HIR PROJECT: ... diagnostics 0"）。
  * 负例：`run compiler/src -- <fixture> --emit-jbc <tmp>/out.jbc --diagnostics-json <tmp>/diag.json`
         要求诊断 JSON ok=false、至少一条 error、且 **不写 .jbc 镜像**；
         另外按 manifest 里的 oracle 期望验证：
           - parity L1：oracle 的每条 primary semantic 诊断的 (code,message,span) 按序
             出现在 native phase="sema" 诊断中；
           - parity L2：至少一条诊断 code 属于 oracle primary codes；
           - parity L3 / ext_reject `*`：任意编译失败；
           - ext_reject codes：至少一条诊断 code ∈ codes；
           - reject_ok：编译期拒绝（任意 code）。

运行期 stdout 的逐字节对拍由 `docs/probes/closures/compare_native.py` 在 t3/t4
完成后用候选 stage1 验证（本脚本只负责 t2 前端范围）。

用法（仓库根目录）：
    python compiler/tests/closures_t2/run_frontend_tests.py
    python compiler/tests/closures_t2/run_frontend_tests.py --only l01
    python compiler/tests/closures_t2/run_frontend_tests.py --oracle runtime/target/release/jadeer.exe
"""

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile


def find_root(start):
    cur = os.path.abspath(start)
    while True:
        if os.path.isdir(os.path.join(cur, "compiler", "src")):
            return cur
        parent = os.path.dirname(cur)
        if parent == cur:
            return os.path.abspath(start)
        cur = parent


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")


def check_positive(case, root, oracle, compiler, fixtures):
    entry = os.path.join(fixtures, case["fixture"])
    cmd = [oracle, "run", compiler, "--", entry, "--hir"]
    if case.get("project"):
        cmd += ["--sema-root", os.path.dirname(entry)]
    r = run(cmd)
    out = r.stdout
    if case.get("project"):
        m = re.search(r"HIR PROJECT: modules \d+ entry \S+ diagnostics (\d+)", out)
        n = int(m.group(1)) if m else -1
        lowered = "HIR PROJECT:" in out
    else:
        m = re.search(r"SEMA: diagnostics (\d+)", out)
        n = int(m.group(1)) if m else -1
        lowered = "HIR: functions" in out
    if n == 0 and lowered and r.returncode == 0:
        return True, ""
    return False, "sema diagnostics=%s lowered=%s rc=%s; stdout tail: %s" % (n, lowered, r.returncode, out[-300:])


def check_negative(case, root, oracle, compiler, fixtures):
    entry = os.path.join(fixtures, case["fixture"])
    tmp = tempfile.mkdtemp(prefix="closures_t2_neg_")
    out_jbc = os.path.join(tmp, "out.jbc")
    diag_json = os.path.join(tmp, "diag.json")
    cmd = [oracle, "run", compiler, "--", entry, "--emit-jbc", out_jbc, "--diagnostics-json", diag_json]
    if case.get("project"):
        cmd += ["--sema-root", os.path.dirname(entry)]
    r = run(cmd)
    if not os.path.exists(diag_json):
        return False, "diagnostics JSON not written; stdout tail: " + r.stdout[-300:]
    with open(diag_json, encoding="utf-8") as handle:
        doc = json.load(handle)
    diags = doc.get("diagnostics") or []
    errors = [d for d in diags if d.get("severity") == "error"]
    if doc.get("ok") is not False:
        return False, "ok is not false (diagnostics=%d)" % len(diags)
    if len(errors) == 0:
        return False, "no error diagnostics"
    if os.path.exists(out_jbc):
        return False, ".jbc image was written for a rejected fixture"
    exp = case.get("expect") or {}
    kind = exp.get("kind")
    if kind == "reject_ok":
        return True, ""
    if kind == "ext_reject":
        want = exp.get("codes") or ["*"]
        if want == ["*"]:
            return True, ""
        got = [d.get("code") for d in errors]
        if any(c in want for c in got):
            return True, ""
        return False, "codes %s not in expected %s" % (got, want)
    if kind == "parity_negative":
        level = exp.get("level")
        if level == "L3":
            return True, ""
        if level == "L2":
            oc = exp.get("oracle_codes") or []
            got = [d.get("code") for d in errors]
            if any(c in oc for c in got):
                return True, ""
            return False, "codes %s not in oracle primary codes %s" % (got, oc)
        if level == "L1":
            want = exp.get("l1") or []
            sema = [d for d in diags if d.get("phase") == "sema"]
            pos = 0
            for w in want:
                found = False
                while pos < len(sema):
                    g = sema[pos]
                    pos += 1
                    sp = g.get("span") or {}
                    if (g.get("code") == w["code"] and g.get("message") == w["message"]
                            and sp.get("startLine") == w["line"] and sp.get("startColumn") == w["col"]
                            and sp.get("endLine") == w["line"] and sp.get("endColumn") == w["endCol"]):
                        found = True
                        break
                if not found:
                    return False, "L1 diagnostic not matched in order: %r; got %r" % (w, sema[:3])
            return True, ""
        return False, "unknown parity level %r" % level
    return False, "unknown expected kind %r" % kind


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    default_root = find_root(os.path.join(here, "..", "..", ".."))
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=default_root)
    ap.add_argument("--oracle", default="")
    ap.add_argument("--compiler", default="")
    ap.add_argument("--fixtures", default="")
    ap.add_argument("--only", default="")
    ap.add_argument("--report", default="")
    args = ap.parse_args()
    root = os.path.abspath(args.root)
    oracle = args.oracle or os.path.join(root, "runtime", "target", "release", "jadeer.exe")
    compiler = args.compiler or os.path.join(root, "compiler", "src")
    fixtures = args.fixtures or os.path.join(root, "compiler", "fixtures")
    for p, what in ((oracle, "oracle"), (compiler, "compiler source"), (fixtures, "fixtures")):
        if not os.path.exists(p):
            print("missing %s: %s" % (what, p))
            return 2
    manifest_path = os.path.join(here, "manifest.json")
    with open(manifest_path, encoding="utf-8") as handle:
        manifest = json.load(handle)
    cases = manifest["cases"]
    if args.only:
        cases = [c for c in cases if args.only in c["fixture"] or args.only in c["probe"]]
    passed = 0
    failed = []
    for i, case in enumerate(cases):
        if case["kind"] == "positive":
            ok, why = check_positive(case, root, oracle, compiler, fixtures)
        else:
            ok, why = check_negative(case, root, oracle, compiler, fixtures)
        if ok:
            passed += 1
        else:
            failed.append((case["fixture"], case["probe"], why))
            print("FAIL", case["fixture"], "-", why)
        if (i + 1) % 25 == 0:
            print("... %d/%d" % (i + 1, len(cases)), flush=True)
    print("closures_t2 frontend fixtures: %d selected, %d passed, %d failed" % (len(cases), passed, len(failed)))
    if args.report:
        with open(args.report, "w", encoding="utf-8", newline="\n") as handle:
            json.dump({"selected": len(cases), "passed": passed, "failed": [{"fixture": f, "probe": p, "why": w} for f, p, w in failed]}, handle, ensure_ascii=False, indent=1)
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
