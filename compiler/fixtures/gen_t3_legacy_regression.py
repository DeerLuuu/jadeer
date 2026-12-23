#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t3 旧行为回归：旧种子 vs 本批候选镜像（只用标准库）。

对每个“旧” fixture（不属本批新增前缀）分别用
  * 旧种子（build/selfhost/stage1.jbc，本批开工前的镜像）与
  * 本批候选（%TEMP% 下的单 stage 候选 .jbc）
编译并比较：
  * `build` exit 相同；成功时产出的 .jbc 逐字节相同（SHA-256 相同）；失败时双方
    都不写 .jbc，且 `check --json` 的完整诊断文档逐字段相同；
  * `run` exit 与 stdout 相同；
  * 候选产出（成功 build）的镜像 `jadeer-jbc validate` exit 0。
项目 fixture（直接子目录含 main.jde）用 `--sema-root <dir>` 做同样比较。

用法（仓库根）：
  python compiler/fixtures/gen_t3_legacy_regression.py \
      --native runtime-native/out/build/x64-Debug/jadeer.exe \
      --old-seed build/selfhost/stage1.jbc \
      --candidate %TEMP%/ga_t3_candidate.jbc \
      [--jbc runtime-native/out/build/x64-Debug/jadeer-jbc.exe]
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
# 批次 3 调用语法新增 fixtures（t2/t3）使用独立前缀；旧行为回归不把新语法
# fixtures 当作“旧 fixture”与开工种子比较（旧种子不支持新语法）。
NEW_PREFIXES = ("gen_t2_", "gen_t3_", "oop_", "ga_", "call_t2_", "call_t3_", "call_t8_", "call_t9_", "match_t2_", "match_t3_", "is_narrow_", "with_t2_", "with_t3_")


def norm(text):
    return text.replace("\r\n", "\n").replace("\r", "\n")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", default=os.path.join("runtime-native", "out", "build", "x64-Debug", "jadeer.exe"))
    ap.add_argument("--old-seed", default=os.path.join("build", "selfhost", "stage1.jbc"))
    ap.add_argument("--candidate", required=True)
    ap.add_argument("--jbc", default="")
    args = ap.parse_args()
    native = os.path.abspath(args.native)
    old_seed = os.path.abspath(args.old_seed)
    candidate = os.path.abspath(args.candidate)
    jbc = os.path.abspath(args.jbc) if args.jbc else os.path.join(os.path.dirname(native), "jadeer-jbc.exe")
    tmp = tempfile.mkdtemp(prefix="ga_t3_legacy_")
    env_old = dict(os.environ)
    env_old["JADEER_STAGE1"] = old_seed
    env_new = dict(os.environ)
    env_new["JADEER_STAGE1"] = candidate

    def run(cmd, env, cwd=REPO_ROOT):
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, cwd=cwd)
        return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")

    def parse_json(text):
        for t in (text.strip(),):
            try:
                return json.loads(t)
            except Exception:
                pass
        return None

    failed = []
    counts = {"files": 0, "positive": 0, "negative": 0, "projects": 0, "project_positive": 0}

    def check_one(label, entry, extra):
        counts["files"] += 1
        img_old = os.path.join(tmp, label.replace("/", "_") + ".old.jbc")
        img_new = os.path.join(tmp, label.replace("/", "_") + ".new.jbc")
        for p in (img_old, img_new):
            if os.path.exists(p):
                os.remove(p)
        rc_o, out_o, err_o = run([native, "build", entry, "-o", img_old] + extra, env_old)
        rc_n, out_n, err_n = run([native, "build", entry, "-o", img_new] + extra, env_new)
        problems = []
        if rc_o != rc_n:
            problems.append("build exit old=%d new=%d" % (rc_o, rc_n))
        if rc_n == 0:
            counts["positive"] += 1
            if not (os.path.isfile(img_old) and os.path.isfile(img_new)):
                problems.append("image file missing")
            else:
                so, sn = sha256(img_old), sha256(img_new)
                if so != sn:
                    problems.append("image bytes differ old=%s new=%s" % (so, sn))
                if os.path.isfile(jbc):
                    rc_v, _, _ = run([jbc, "validate", img_new], env_new)
                    if rc_v != 0:
                        problems.append("candidate image validate exit=%d" % rc_v)
        else:
            counts["negative"] += 1
            if os.path.exists(img_new) or os.path.exists(img_old):
                problems.append("failed build wrote an image")
            j_o, jo_out, _ = run([native, "check", entry, "--json"] + extra, env_old)
            j_n, jn_out, _ = run([native, "check", entry, "--json"] + extra, env_new)
            do, dn = parse_json(jo_out), parse_json(jn_out)
            if j_o != j_n or do is None or dn is None or do != dn:
                problems.append("check --json diagnostics differ (old exit=%d new exit=%d)" % (j_o, j_n))
        # run: compare exit + stdout for every fixture (compile failure -> exit 4 both sides).
        rc_ro, out_ro, _ = run([native, "run", entry] + extra, env_old)
        rc_rn, out_rn, _ = run([native, "run", entry] + extra, env_new)
        if rc_ro != rc_rn or norm(out_ro) != norm(out_rn):
            problems.append("run differs old exit=%d new exit=%d old_out=%r new_out=%r" % (
                rc_ro, rc_rn, out_ro[-200:], out_rn[-200:]))
        if problems:
            failed.append((label, problems))
            print("FAIL " + label)
            for pr in problems:
                print("     - " + pr)
        else:
            print("PASS " + label + (" [positive]" if rc_n == 0 else " [negative]"))

    # 顶层旧 fixture
    names = sorted(n for n in os.listdir(HERE) if n.endswith(".jde") and not n.startswith(NEW_PREFIXES))
    for n in names:
        check_one(n, os.path.join(HERE, n), [])

    # 旧项目 fixture（直接子目录含 main.jde，排除本批新增前缀）
    for d in sorted(os.listdir(HERE)):
        full = os.path.join(HERE, d)
        if not os.path.isdir(full) or d.startswith(NEW_PREFIXES):
            continue
        entry = os.path.join(full, "main.jde")
        if os.path.isfile(entry):
            counts["projects"] += 1
            check_one("project/" + d, entry, ["--sema-root", full])

    print("legacy regression: %d fixtures (%d top-level, %d project dirs), %d passed, %d failed" % (
        counts["files"], len(names), counts["projects"], counts["files"] - len(failed), len(failed)))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
