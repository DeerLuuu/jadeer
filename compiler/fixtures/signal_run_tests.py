#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t3 signal fixtures 门禁（SIG-A/P/N/H 前端面）。

用 t3 候选镜像（jadeer-vm <cand> -- compiler/src/main.jde 的编译器行为）跑
compiler/fixtures/signal_*：

  * 正例：--emit-jbc 要求 SEMA diagnostics 0 且写出 .jbc（运行期对拍由 t4/t5 完成）。
  * 项目正例：--sema-root 项目模式 diagnostics 0。
  * 负例：--emit-jbc --diagnostics-json 要求 ok=false、不写 .jbc、且期望的
    (code, line) 组合全部出现（span 列按契约 §9 记录在 EXPECTED 里，列不一致时
    以实际诊断为准修正表格并复核契约）。

用法（仓库根目录）：
  python compiler\\fixtures\\signal_run_tests.py <jadeer-vm.exe> <candidate.jbc>
"""

import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXTURES = os.path.join(ROOT, "fixtures")

# 期望（code, line）：负例必须出现的诊断组合（同一 fixture 可多条）。
FORBIDDEN = {
    # t8 F-2：非 plain handler 目标不得额外报 SignalHandlerMismatch（§4.3(1)）。
    "signal_n14b_handler_nonplain.jde": ["SignalHandlerMismatch"],
}
EXPECTED = {
    "signal_n02_param_default.jde": [("InvalidParameterList", 3)],
    "signal_n03_param_out.jde": [("InvalidParameterList", 3)],
    "signal_n04_param_varargs.jde": [("InvalidParameterList", 3)],
    "signal_n05_param_missing_type.jde": [("MissingType", 3)],
    "signal_n06_dup_signal.jde": [("DuplicateMember", 4)],
    "signal_n07_signal_vs_field.jde": [("DuplicateMember", 4)],
    "signal_n07b_signal_vs_method.jde": [("DuplicateMember", 5)],
    "signal_n08_subclass_redeclare.jde": [("DuplicateMember", 7)],
    "signal_n08b_sub_member_vs_inherited_signal.jde": [("DuplicateMember", 7)],
    "signal_n09a_trait_vs_inherited.jde": [("TraitMemberConflict", 6)],
    "signal_n09b_two_traits_same_signal.jde": [("TraitMemberConflict", 6)],
    "signal_n09c_trait_signal_vs_method.jde": [("DuplicateMember", 8)],
    "signal_n11_iface_missing.jde": [("InterfaceNotSatisfied", 5)],
    "signal_n12_iface_param_mismatch.jde": [("InterfaceImplementationMismatch", 8)],
    "signal_n13_iface_closure_dup.jde": [("InterfaceMemberConflict", 5)],
    "signal_n14_handler_mismatch.jde": [
        ("SignalHandlerMismatch", 20),
        ("SignalHandlerMismatch", 21),
        ("SignalHandlerMismatch", 22),
        ("SignalHandlerMismatch", 24),
        ("SignalHandlerMismatch", 25),
    ],
    "signal_n15_emit_args.jde": [
        ("CallArgumentCount", 7),
        ("CallArgumentCount", 8),
        ("CallArgumentType", 9),
    ],
    "signal_n16_spread.jde": [
        ("InvalidSpreadArgument", 8),
        ("InvalidSpreadArgument", 9),
    ],
    "signal_n17_keyword_out.jde": [
        ("UnknownKeywordArgument", 11),
        ("CallArgumentType", 13),
        ("InvalidOutArgument", 13),
        ("UnknownKeywordArgument", 14),
    ],
    "signal_n18_handler_not_callable.jde": [
        ("CallArgumentType", 9),
        ("CallArgumentType", 11),
        ("NullableAccess", 13),
    ],
    "signal_n19_value_use.jde": [
        ("InvalidSignalUse", 10),
        ("InvalidSignalUse", 11),
        ("InvalidSignalUse", 12),
        ("InvalidSignalUse", 13),
        ("InvalidSignalUse", 14),
        ("InvalidSignalUse", 15),
    ],
    "signal_n20_signal_as_type.jde": [("UnknownType", 8)],
    "signal_n21_unknown_op.jde": [
        ("UnknownMember", 8),
        ("InvalidSignalUse", 9),
    ],
    "signal_n21b_signal_read_unknown_member.jde": [
        ("UnknownMember", 8),
        ("UnknownMember", 9),
        ("InvalidSignalUse", 10),
        ("InvalidSignalUse", 11),
    ],
    "signal_n14b_handler_nonplain.jde": [
        ("UnsupportedCallableSignature", 17),
        ("UnsupportedCallableSignature", 18),
        ("UnsupportedCallableSignature", 19),
    ],
    "signal_n22_unknown_receiver_member.jde": [
        ("UnknownMember", 11),
        ("InstanceMemberViaClass", 12),
        ("InvalidTraitUse", 13),
    ],
    "signal_n23_nullable_receiver.jde": [("NullableAccess", 7)],
    "signal_n24_callable_target_reject.jde": [
        ("InvalidCallableTarget", 11),
        ("UnknownMember", 12),
        ("InvalidCallableTarget", 13),
    ],
}

POSITIVES = [
    "signal_a01_class_basic.jde",
    "signal_a02_abstract.jde",
    "signal_a03_trait.jde",
    "signal_a04_interface.jde",
    "signal_a05_generic.jde",
    "signal_h_handlers.jde",
    "signal_p_semantics.jde",
    "signal_n10_trait_own_compatible.jde",
]

PROJECT_POSITIVE = ("signal_a06_project", "main.jde")


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                          errors="replace", timeout=240)


def check_positive(vm, cand, entry, project_root, tmp):
    out_jbc = os.path.join(tmp, "pos.jbc")
    if os.path.exists(out_jbc):
        os.remove(out_jbc)
    cmd = [vm, cand, "--entry", "main", "--max-steps", "unlimited",
           "--max-depth", "unlimited", "--max-stack-slots", "unlimited",
           "--", entry, "--emit-jbc", out_jbc]
    if project_root:
        cmd += ["--sema-root", project_root]
    r = run(cmd)
    out = r.stdout + r.stderr
    if r.returncode != 0:
        return False, "rc=%s tail=%s" % (r.returncode, out[-400:])
    if "SEMA: diagnostics 0" not in out:
        return False, "sema diagnostics not 0: %s" % out[-400:]
    if not os.path.exists(out_jbc):
        return False, ".jbc not written: %s" % out[-300:]
    return True, ""


def check_negative(vm, cand, entry, expect, tmp):
    out_jbc = os.path.join(tmp, "neg.jbc")
    diag = os.path.join(tmp, "neg.json")
    if os.path.exists(out_jbc):
        os.remove(out_jbc)
    if os.path.exists(diag):
        os.remove(diag)
    cmd = [vm, cand, "--entry", "main", "--max-steps", "unlimited",
           "--max-depth", "unlimited", "--max-stack-slots", "unlimited",
           "--", entry, "--emit-jbc", out_jbc, "--diagnostics-json", diag]
    r = run(cmd)
    out = r.stdout + r.stderr
    if not os.path.exists(diag):
        return False, "diagnostics JSON not written; tail=%s" % out[-400:]
    with open(diag, encoding="utf-8") as fh:
        doc = json.load(fh)
    if doc.get("ok") is not False:
        return False, "ok is not false"
    if os.path.exists(out_jbc):
        return False, ".jbc written for a rejected fixture"
    diags = doc.get("diagnostics") or []
    got = [(d.get("code"), (d.get("span") or {}).get("startLine")) for d in diags
           if d.get("severity") == "error"]
    for want_code, want_line in expect:
        if (want_code, want_line) not in got:
            return False, "missing (%s, %s); got %s" % (want_code, want_line, got[:8])
    return True, ""


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    vm, cand = sys.argv[1], sys.argv[2]
    tmp = tempfile.mkdtemp(prefix="signal_t3_fix_")
    passed, failed = 0, []
    for name in POSITIVES:
        ok, why = check_positive(vm, cand, os.path.join(FIXTURES, name), "", tmp)
        print(("PASS" if ok else "FAIL"), name, why)
        if ok:
            passed += 1
        else:
            failed.append(name)
    proj_entry = os.path.join(FIXTURES, PROJECT_POSITIVE[0], PROJECT_POSITIVE[1])
    ok, why = check_positive(vm, cand, proj_entry, os.path.join(FIXTURES, PROJECT_POSITIVE[0]), tmp)
    print(("PASS" if ok else "FAIL"), PROJECT_POSITIVE[0], why)
    if ok:
        passed += 1
    else:
        failed.append(PROJECT_POSITIVE[0])
    for name, expect in sorted(EXPECTED.items()):
        ok, why = check_negative(vm, cand, os.path.join(FIXTURES, name), expect, tmp)
        if ok and name in FORBIDDEN:
            with open(os.path.join(tmp, "neg.json"), encoding="utf-8") as fh:
                doc = json.load(fh)
            codes = [d.get("code") for d in (doc.get("diagnostics") or [])]
            for banned in FORBIDDEN[name]:
                if banned in codes:
                    ok, why = False, "forbidden code %s present" % banned
        print(("PASS" if ok else "FAIL"), name, why)
        if ok:
            passed += 1
        else:
            failed.append(name)
    # SIG-N01：顶层 signal 是解析错误：不写 .jbc、stdout 有 parse 错误
    #（native jadeer check 的 exit 4 由 CLI 包装层映射；jadeer-vm 直跑 rc 不变）。
    n01 = os.path.join(FIXTURES, "signal_n01_top_level.jde")
    out_jbc = os.path.join(tmp, "n01.jbc")
    if os.path.exists(out_jbc):
        os.remove(out_jbc)
    r = run([vm, cand, "--entry", "main", "--max-steps", "unlimited", "--",
             n01, "--emit-jbc", out_jbc])
    n01_ok = (not os.path.exists(out_jbc)) and "PARSE ERROR" in (r.stdout + r.stderr)
    print(("PASS" if n01_ok else "FAIL"), "signal_n01_top_level.jde")
    if n01_ok:
        passed += 1
    else:
        failed.append("signal_n01_top_level.jde")
    total = len(POSITIVES) + 1 + len(EXPECTED) + 1
    print("signal fixtures: %d/%d passed" % (passed, total))
    if failed:
        print("failed:", ", ".join(failed))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
