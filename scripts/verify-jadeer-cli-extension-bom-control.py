#!/usr/bin/env python3
"""t4 control experiment: was B-03 pre-existing, or introduced by t2's script edit?

t2's diff of scripts/test-jadeer-cli.ps1 is not limited to the two --version
expectation lines: it also drops the UTF-8 BOM that HEAD has.  Windows
PowerShell 5.1 then reads the no-BOM file using the ANSI code page and the
`hi 你` literal in B-03 is mojibake.

This control runs, with identical scratch conditions (cwd outside the repo,
private TEMP, -WorkRoot under %TEMP%, -SkipSlow), three byte-variants of the
script with BOTH binaries:

  A. HEAD blob              (git cat-file blob HEAD:scripts/test-jadeer-cli.ps1, UTF-8 BOM)
  B. working-tree current   (t2 edit: --version two lines, BOM dropped, UTF-8 no BOM)
  C. working-tree + BOM     (current bytes with EF BB BF prepended)

Only snapshots are written under scripts/ (verify-jadeer-cli-extension-*.ps1);
the working-tree script is never modified.
"""
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def sha(b):
    return hashlib.sha256(b).hexdigest()


def git_bytes(repo, spec):
    return subprocess.run(["git", "-C", str(repo), "cat-file", "blob", spec],
                          stdout=subprocess.PIPE, check=True).stdout


def run_variant(name, script, exe, repo, scratch):
    runroot = scratch / f"{name}-{exe.parent.parent.name}"
    work = runroot / "work"
    temp = runroot / "temp"
    work.mkdir(parents=True, exist_ok=True)
    temp.mkdir(parents=True, exist_ok=True)
    cwd = runroot / "cwd"
    cwd.mkdir(exist_ok=True)
    log = scratch / f"bom-control-{name}.stdout.log"
    errlog = scratch / f"bom-control-{name}.stderr.log"
    env = dict(os.environ)
    for k in list(env):
        if k.upper().startswith("JADEER_") or k.upper() in ("FOO_MARKER",):
            env.pop(k)
    env["TEMP"] = str(temp)
    env["TMP"] = str(temp)
    cmd = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script),
           "-Jadeer", str(exe), "-WorkRoot", str(work), "-SkipSlow"]
    t0 = time.time()
    with open(log, "wb") as fo, open(errlog, "wb") as fe:
        p = subprocess.run(cmd, cwd=str(cwd), env=env, stdout=fo, stderr=fe, timeout=1200)
    text = log.read_bytes().decode("utf-8", "replace")
    m = None
    for line in text.splitlines():
        mm = re.search(r"test-jadeer-cli: (?:ALL (\d+) assertions passed|(\d+) assertion\(s\) FAILED, (\d+) passed)", line)
        if mm:
            m = mm
    counts = {"passed": int(m.group(1)), "failed": 0} if (m and m.group(1)) else (
        {"passed": int(m.group(3)), "failed": int(m.group(2))} if m else {})
    fails = [ln.strip() for ln in text.splitlines() if re.match(r"^\s*(FAIL:|\[FAIL\])", ln)]
    return {"variant": name, "script": str(script), "exe": str(exe), "rc": p.returncode,
            "seconds": round(time.time() - t0, 1), "counts": counts, "failedLines": fails,
            "stdoutLog": str(log), "stderrLog": str(errlog)}


def main():
    repo = Path(__file__).resolve().parent.parent
    scratch_root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(tempfile.mkdtemp(prefix="jadeer-t4-bom-"))
    evidence = Path(sys.argv[2]) if len(sys.argv) > 2 else None
    if evidence is None:
        evidence = repo / "docs" / "JADEER_CLI_EXTENSION_VERIFICATION_EVIDENCE_2026-12-28" / "baseline"
    evidence.mkdir(parents=True, exist_ok=True)
    # baseline exe path
    baseline = Path(sys.argv[3]) if len(sys.argv) > 3 else Path(
        r"C:\Users\17359\AppData\Local\Temp\jadeer-t4-verify-20261228-0440\head-build\Release\jadeer.exe")
    current = repo / "build" / "Release" / "jadeer.exe"
    scratch = scratch_root / "bom-control"
    if scratch.exists():
        shutil.rmtree(scratch)
    scratch.mkdir(parents=True)

    head = git_bytes(repo, "HEAD:scripts/test-jadeer-cli.ps1")
    cur = (repo / "scripts" / "test-jadeer-cli.ps1").read_bytes()
    bom = b"\xef\xbb\xbf"

    p_head = repo / "scripts" / "verify-jadeer-cli-extension-head-test-jadeer-cli.ps1"
    p_cur = repo / "scripts" / "test-jadeer-cli.ps1"
    p_bom = repo / "scripts" / "verify-jadeer-cli-extension-bom-restored-test-jadeer-cli.ps1"
    p_head.write_bytes(head)
    p_bom.write_bytes(bom + cur if not cur.startswith(bom) else cur)

    info = {
        "head": {"len": len(head), "sha256": sha(head), "hasBom": head.startswith(bom)},
        "workingTree": {"len": len(cur), "sha256": sha(cur), "hasBom": cur.startswith(bom)},
        "bomRestored": {"len": len(p_bom.read_bytes()), "sha256": sha(p_bom.read_bytes())},
        "note": "HEAD contains U+FEFF (EF BB BF) at the start; t2's rewritten working-tree script starts with '<#' (no BOM).",
    }
    print(json.dumps(info, indent=1))

    results = []
    b_label = "B-working-tree-with-bom" if cur.startswith(bom) else "B-working-tree-no-bom"
    for vname, script in (("A-head-bom", p_head), (b_label, p_cur), ("C-current-plus-bom", p_bom)):
        for which, exe in (("current", current), ("baseline", baseline)):
            name = f"{vname}__{which}-binary"
            r = run_variant(name, script, exe, repo, scratch)
            results.append(r)
            print(f"{name}: rc={r['rc']} counts={r['counts']} fails={len(r['failedLines'])}")
            for ln in r["failedLines"]:
                print("    " + ln)

    out = {"generatedAt": time.strftime("%Y-%m-%dT%H:%M:%S%z"), "info": info, "results": results}
    (evidence / "bom-control-results.json").write_text(json.dumps(out, ensure_ascii=False, indent=1), encoding="utf-8")
    # move logs or copy them into evidence?
    for p in scratch.glob("bom-control-*.log"):
        shutil.copyfile(p, evidence / p.name)

    print("\nSUMMARY")
    for r in results:
        print(f"  {r['variant']:24s} counts={r['counts']} failedLines={len(r['failedLines'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
