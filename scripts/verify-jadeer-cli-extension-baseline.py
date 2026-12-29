#!/usr/bin/env python3
"""t4 independent baseline control for the CLI extension change.

Compares a clean HEAD-built jadeer.exe (built by t4 in an isolated scratch
directory from `git archive HEAD runtime-native tests`) with the current
working-tree build/Release/jadeer.exe:

  1. stdout / stderr / exit code for the frozen built-in surfaces;
  2. the two pre-existing PowerShell regression suites, executed with each
     binary in the same scratch conditions.

No repository production files are modified.  Evidence (raw stdout/stderr
bytes, logs, JSON) is written below --out-dir.
"""
import argparse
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

CLEAN_ENV_DROP = (
    "JADEER_EXTENSION_PATH",
    "JADEER_CLI_EXTENSION_ROOT",
    "JADEER_CLI_EXTENSION_MANIFEST",
    "JADEER_CLI_EXTENSION_COMMAND",
    "JADEER_STAGE1",
)

# E-01 reference values (must hold for BOTH the baseline and current binary).
REFERENCE = {
    "build --help": (1377, "ab3269e5fb2ba29fc9d8db925d9c1adc71f6682c6b7992efffb2cc03337d77c6"),
    "check -h": (1108, "d42e7fcfbf8221994cd920edef23ab3874c760406addaa40dd0e14bd3ca069a5"),
    "run --help": (1340, "9ad0b9120e17ade382b03743dd823343dd6813d88d37c2f8b933754931bedfeb"),
}

CASES = [
    ("version", ["--version"]),
    ("help", ["--help"]),
    ("help-short", ["-h"]),
    ("build-help", ["build", "--help"]),
    ("check-help", ["check", "-h"]),
    ("run-help", ["run", "--help"]),
    ("missing-subcommand", []),
    ("unknown-subcommand", ["frobnicate"]),
    ("unknown-option", ["--bogus"]),
]

SUITES = [
    ("test-jadeer-cli", ["-SkipSlow"], r"test-jadeer-cli: (?:ALL (\d+) assertions passed|(\d+) assertion\(s\) FAILED, (\d+) passed)"),
    ("test-jadeer-project-commands", [], r"test-jadeer-project-commands: passed=(\d+) failed=(\d+) skipped=(\d+)"),
]


def sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def clean_env(extra=None, drop_jadeer_only=True):
    env = {}
    for k, v in os.environ.items():
        if drop_jadeer_only and k.upper() in CLEAN_ENV_DROP:
            continue
        env[k] = v
    if not drop_jadeer_only:
        env = dict(os.environ)
    if extra:
        for k, v in extra.items():
            if v is None:
                env.pop(k, None)
            else:
                env[k] = v
    return env


def run(exe, args, cwd, env, stdin=b"", timeout=180):
    t0 = time.time()
    p = subprocess.run([str(exe)] + list(args), cwd=str(cwd), env=env,
                       input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       timeout=timeout)
    return {"rc": p.returncode, "out": p.stdout, "err": p.stderr,
            "seconds": round(time.time() - t0, 3)}


def strip_volatile_paths(text: str, replacements) -> str:
    for old, new in replacements:
        if old:
            text = text.replace(old, new)
            text = text.replace(old.replace("\\", "/"), new)
    return text


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--current", required=True)
    ap.add_argument("--baseline", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--repo", default=str(Path(__file__).resolve().parent.parent))
    ap.add_argument("--skip-suites", action="store_true")
    ap.add_argument("--only-suites", action="store_true")
    ap.add_argument("--ext-cwd", default=None,
                    help="optional cwd that contains a runnable CLI extension (repo root)")
    ap.add_argument("--scratch", default=None,
                    help="scratch root OUTSIDE the repo (default: fresh dir under %%TEMP%%). "
                         "Keeping cwd below the repo tree would let the isolated-exe "
                         "stage1 ancestor search find S:\\jadeer\\build\\selfhost\\stage1.jbc.")
    ap.add_argument("--timeout", type=int, default=1200)
    args = ap.parse_args()

    repo = Path(args.repo).resolve()
    cur = Path(args.current).resolve()
    base = Path(args.baseline).resolve()
    out = Path(args.out_dir).resolve()
    out.mkdir(parents=True, exist_ok=True)
    (out / "bytes").mkdir(exist_ok=True)
    scratch = Path(os.path.abspath(args.scratch)) if args.scratch else Path(
        tempfile.mkdtemp(prefix="jadeer-t4-baseline-"))
    if scratch.exists():
        shutil.rmtree(scratch)
    scratch.mkdir(parents=True)
    clean = scratch / "clean-cwd"
    clean.mkdir(parents=True, exist_ok=True)
    summary = {
        "generatedAt": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "current": str(cur), "currentSha256": sha(cur.read_bytes()),
        "baseline": str(base), "baselineSha256": sha(base.read_bytes()),
        "python": sys.version, "byteCompare": [], "suites": [], "failures": [],
    }
    summary["scratch"] = str(scratch)
    env = clean_env()

    def fail(msg):
        summary["failures"].append(msg)
        print("FAIL: " + msg)

    # ------------------------------------------------------------------
    # 1. byte comparison
    # ------------------------------------------------------------------
    if not args.only_suites:
        print("== byte comparison (clean cwd, JADEER_EXTENSION_PATH unset) ==")
        for name, argv in CASES:
            b = run(base, argv, clean, env)
            c = run(cur, argv, clean, env)
            for who, r in (("baseline", b), ("current", c)):
                (out / "bytes" / f"{name}.{who}.stdout.bin").write_bytes(r["out"])
                (out / "bytes" / f"{name}.{who}.stderr.bin").write_bytes(r["err"])
            same = (b["rc"] == c["rc"] and b["out"] == c["out"] and b["err"] == c["err"])
            rec = {
                "case": name, "args": argv, "same": same, "seconds": [b["seconds"], c["seconds"]],
                "baseline": {"rc": b["rc"], "stdoutLen": len(b["out"]), "stdoutSha256": sha(b["out"]),
                             "stderrLen": len(b["err"]), "stderrSha256": sha(b["err"])},
                "current": {"rc": c["rc"], "stdoutLen": len(c["out"]), "stdoutSha256": sha(c["out"]),
                            "stderrLen": len(c["err"]), "stderrSha256": sha(c["err"])},
            }
            summary["byteCompare"].append(rec)
            label = " ".join(argv) if argv else "<no args>"
            print(f"  {label:28s} same={same} rc={b['rc']}/{c['rc']} out={len(b['out'])}/{len(c['out'])} B"
                  f" sha={sha(b['out'])[:12]}/{sha(c['out'])[:12]} err={len(b['err'])}/{len(c['err'])}")
            if not same:
                fail(f"byte compare differs: {label}")
            ref = REFERENCE.get(label)
            if ref:
                exp_len, exp_sha = ref
                for who, r in (("baseline", b), ("current", c)):
                    if len(r["out"]) != exp_len or sha(r["out"]) != exp_sha:
                        fail(f"{label}: {who} does not match E-01 reference {exp_len}/{exp_sha}"
                             f" (got {len(r['out'])}/{sha(r['out'])})")

        # '--help' when cwd contains a runnable extension: the ONLY allowed difference.
        ext_cwd = Path(args.ext_cwd).resolve() if args.ext_cwd else None
        if ext_cwd and (ext_cwd / "extensions").is_dir():
            b = run(base, ["--help"], ext_cwd, env)
            c = run(cur, ["--help"], ext_cwd, env)
            rec = {"extCwd": str(ext_cwd), "baselineLen": len(b["out"]), "currentLen": len(c["out"]),
                   "baselineSha256": sha(b["out"]), "currentSha256": sha(c["out"]),
                   "baselineRc": b["rc"], "currentRc": c["rc"],
                   "baselineStderrLen": len(b["err"]), "currentStderrLen": len(c["err"]),
                   "currentStartsWithBaseline": c["out"].startswith(b["out"]),
                   "appended": c["out"][len(b["out"]):].decode("utf-8", "replace") if c["out"].startswith(b["out"]) else None,
                   "allowedDifference": True,
                   "note": "top-level --help with a runnable extension command in cwd: extension section append is the only permitted difference"}
            summary["extHelp"] = rec
            (out / "bytes" / "exthelp.baseline.stdout.bin").write_bytes(b["out"])
            (out / "bytes" / "exthelp.current.stdout.bin").write_bytes(c["out"])
            print(f"  --help (ext cwd)           baseline={len(b['out'])} B current={len(c['out'])} B"
                  f" startsWithBaseline={rec['currentStartsWithBaseline']}")
            if b["out"] != run(base, ["--help"], clean, env)["out"]:
                fail("baseline --help in ext cwd differs from baseline --help in clean cwd")
            if not rec["currentStartsWithBaseline"]:
                fail("current --help in ext cwd does not start with baseline help bytes")
            if c["rc"] != 0 or b["rc"] != 0:
                fail("--help in ext cwd returned non-zero for a binary")
            if "Extension commands:" not in rec["appended"]:
                fail("current --help in ext cwd did not append an Extension commands section")
            summary["failures"] = summary["failures"]

        (out / "byte-compare.json").write_text(json.dumps(summary, ensure_ascii=False, indent=1), encoding="utf-8")

    # ------------------------------------------------------------------
    # 2. PowerShell suites, baseline vs current binary
    # ------------------------------------------------------------------
    if not args.skip_suites:
        print("== PowerShell suites (baseline vs current, same scratch conditions) ==")
        suites_results = []
        for which, exe in (("current", cur), ("baseline", base)):
            for sname, sargs, pattern in SUITES:
                script = repo / "scripts" / (sname + ".ps1")
                runroot = scratch / f"suite-{which}-{sname}"
                runroot.mkdir(parents=True, exist_ok=True)
                workroot = runroot / "work"
                workroot.mkdir(exist_ok=True)
                private_temp = runroot / "temp"
                private_temp.mkdir(exist_ok=True)
                log_out = out / f"suite-{which}-{sname}.stdout.log"
                log_err = out / f"suite-{which}-{sname}.stderr.log"
                cmd = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script),
                       "-Jadeer", str(exe), "-WorkRoot", str(workroot)] + sargs
                e = clean_env({"TEMP": str(private_temp), "TMP": str(private_temp)})
                t0 = time.time()
                with open(log_out, "wb") as fo, open(log_err, "wb") as fe:
                    p = subprocess.run(cmd, cwd=str(clean), env=e, stdout=fo, stderr=fe,
                                       timeout=args.timeout)
                secs = round(time.time() - t0, 1)
                out_text = log_out.read_bytes().decode("utf-8", "replace")
                err_text = log_err.read_bytes().decode("utf-8", "replace")
                m = None
                for line in out_text.splitlines():
                    mm = re.search(pattern, line)
                    if mm:
                        m = mm
                counts = {}
                if sname == "test-jadeer-cli":
                    if m and m.group(1) is not None:
                        counts = {"passed": int(m.group(1)), "failed": 0}
                    elif m:
                        counts = {"passed": int(m.group(3)), "failed": int(m.group(2))}
                else:
                    if m:
                        counts = {"passed": int(m.group(1)), "failed": int(m.group(2)),
                                  "skipped": int(m.group(3))}
                # failure identity lines (FAIL: ... / [FAIL] ...)
                failed_lines = [ln.strip() for ln in out_text.splitlines()
                                if re.match(r"^\s*(FAIL:|\[FAIL\])", ln)]
                failed_lines = [strip_volatile_paths(x, [(str(workroot), "<WORK>"),
                                                          (str(private_temp), "<TEMP>"),
                                                          (str(scratch), "<SCRATCH>")])
                                for x in failed_lines]
                skipped_lines = [ln.strip() for ln in out_text.splitlines() if re.match(r"^\s*\[SKIP\]", ln)]
                rec = {
                    "which": which, "script": sname, "args": sargs, "rc": p.returncode, "seconds": secs,
                    "counts": counts, "failedLines": failed_lines, "skippedLines": skipped_lines,
                    "stdoutLog": str(log_out), "stderrLog": str(log_err),
                    "stdoutLen": log_out.stat().st_size, "stdoutSha256": sha(log_out.read_bytes()),
                    "stderrLen": log_err.stat().st_size, "stderrSha256": sha(log_err.read_bytes()),
                }
                suites_results.append(rec)
                print(f"  [{which:8s}] {sname}: rc={p.returncode} counts={counts} seconds={secs}")
                for ln in failed_lines:
                    print(f"       {ln}")
                if not counts:
                    fail(f"could not parse summary for {which} {sname}; see {log_out}")
                if p.returncode not in (0, 1):
                    fail(f"unexpected script exit {p.returncode} for {which} {sname}")

        summary["suites"] = suites_results
        by = {}
        for r in suites_results:
            by.setdefault(r["script"], {})[r["which"]] = r
        for sname, pair in by.items():
            if set(pair) == {"current", "baseline"}:
                same_failed = sorted(pair["current"]["failedLines"]) == sorted(pair["baseline"]["failedLines"])
                same_counts = pair["current"]["counts"] == pair["baseline"]["counts"]
                same_rc = pair["current"]["rc"] == pair["baseline"]["rc"]
                print(f"  {sname}: sameCounts={same_counts} sameFailedSet={same_failed} sameRc={same_rc}")
                if not (same_failed and same_counts and same_rc):
                    fail(f"{sname}: current vs baseline suite result differs")
                # no new failure relative to baseline
                new = [x for x in pair["current"]["failedLines"] if x not in pair["baseline"]["failedLines"]]
                if new:
                    fail(f"{sname}: NEW failures vs baseline: {new}")

    (out / "baseline-summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=1), encoding="utf-8")
    print("RESULT:", "PASS" if not summary["failures"] else f"FAIL ({len(summary['failures'])} problems)")
    return 0 if not summary["failures"] else 1


if __name__ == "__main__":
    sys.exit(main())
