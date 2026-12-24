# -*- coding: utf-8 -*-
"""t7 integration regression: every pre-signal fixture compiled by the old fixed
point (510117...) and by the new signal fixed point (225E...) must produce the
same exit code, stdout+stderr and byte-identical .jbc (SHA-256/size).

Adapted from the t5 verifier's independent old-fixture comparator (same idea,
t7 runs it on the final fixed-point images installed in build/selfhost).
"""
import concurrent.futures, hashlib, json, os, re, subprocess, sys, time

T = os.path.dirname(os.path.abspath(__file__))
ROOT = r"S:\jadeer"
BUILD = os.path.join(ROOT, "build", "t7-signal-integration")
VM = os.path.join(BUILD, "release", "jadeer-vm.exe")
FIX = os.path.join(ROOT, "compiler", "fixtures")
OUT = os.path.join(BUILD, "old-fixture-out")
os.makedirs(OUT, exist_ok=True)

IMAGES = {
    "old": os.path.join(BUILD, "old-selfhost", "stage1.jbc"),
    "new": os.path.join(ROOT, "build", "selfhost", "stage1.jbc"),
}


def cases():
    out = []
    for name in sorted(os.listdir(FIX)):
        if name.startswith("signal_"):
            continue
        p = os.path.join(FIX, name)
        if name.endswith(".jde") and os.path.isfile(p):
            out.append((name, p, ""))
        elif os.path.isdir(p) and not name.endswith("_tests") and os.path.isfile(os.path.join(p, "main.jde")):
            out.append((name + "/main.jde", os.path.join(p, "main.jde"), p))
    return out


def one(args):
    label, entry, root, image, tag, seq = args
    d = os.path.join(OUT, "w%d_%s_%d" % (os.getpid(), tag, seq))
    os.makedirs(d, exist_ok=True)
    out_jbc = os.path.join(d, "out.jbc")
    if os.path.exists(out_jbc):
        os.remove(out_jbc)
    cmd = [VM, image, "--entry", "main", "--max-steps", "unlimited", "--max-depth", "unlimited",
           "--max-stack-slots", "unlimited", "--", entry, "--emit-jbc", out_jbc]
    if root:
        cmd += ["--sema-root", root]
    env = {k: v for k, v in os.environ.items() if not k.startswith("JADEER_")}
    try:
        r = subprocess.run(cmd, capture_output=True, timeout=300, env=env)
        rc = r.returncode
        txt = (r.stdout + r.stderr).decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        rc = -99
        txt = "TIMEOUT"
    sha = ""
    size = 0
    if os.path.exists(out_jbc):
        data = open(out_jbc, "rb").read()
        sha = hashlib.sha256(data).hexdigest().upper()
        size = len(data)
        os.remove(out_jbc)
    txt = txt.replace(d, "<WORK>")
    txt = re.sub(r"w\d+_\d+_\d+", "<W>", txt)
    return (label, tag, {"rc": rc, "sha": sha, "size": size, "text": txt})


def main():
    cs = cases()
    print("old (pre-signal) fixtures:", len(cs))
    jobs = []
    seq = 0
    for label, entry, root in cs:
        for tag in ("old", "new"):
            jobs.append((label, entry, root, IMAGES[tag], tag, seq))
            seq += 1
    res = {"old": {}, "new": {}}
    t0 = time.time()
    with concurrent.futures.ThreadPoolExecutor(max_workers=6) as ex:
        futs = [ex.submit(one, j) for j in jobs]
        for i, f in enumerate(concurrent.futures.as_completed(futs)):
            label, tag, rec = f.result()
            res[tag][label] = rec
            if (i + 1) % 200 == 0:
                print("... %d/%d (%ds)" % (i + 1, len(jobs), round(time.time() - t0)), flush=True)
    print("collected %d compiles in %ds" % (len(jobs), round(time.time() - t0, 1)))
    diffs = []
    for k in sorted(set(res["old"]) | set(res["new"])):
        ra, rb = res["old"].get(k), res["new"].get(k)
        if ra is None or rb is None:
            diffs.append((k, "missing on one side"))
            continue
        if (ra["rc"], ra["sha"], ra["size"], ra["text"]) != (rb["rc"], rb["sha"], rb["size"], rb["text"]):
            detail = []
            for fld in ("rc", "sha", "size"):
                if ra[fld] != rb[fld]:
                    detail.append("%s %r -> %r" % (fld, ra[fld], rb[fld]))
            if ra["text"] != rb["text"]:
                detail.append("text differs")
            diffs.append((k, "; ".join(detail)))
    report = {"cases": len(cs), "compiles": len(jobs), "seconds": round(time.time() - t0, 1),
              "old_image": IMAGES["old"], "new_image": IMAGES["new"],
              "old_image_sha256": hashlib.sha256(open(IMAGES["old"], "rb").read()).hexdigest().upper(),
              "new_image_sha256": hashlib.sha256(open(IMAGES["new"], "rb").read()).hexdigest().upper(),
              "differences": diffs}
    with open(os.path.join(T, "old_fixture_compare_results.json"), "w", encoding="utf-8", newline="\n") as fh:
        json.dump(report, fh, ensure_ascii=False, indent=1)
    with open(os.path.join(T, "old_fixture_differences.txt"), "w", encoding="utf-8", newline="\n") as fh:
        for k, why in diffs:
            fh.write("DIFF %s: %s\n" % (k, why.replace("\n", "\\n")))
    print("old-vs-new fixed-point fixture compare: cases=%d differences=%d" % (len(cs), len(diffs)))
    print("OLD FIXTURE COMPARE:", "PASS" if not diffs else "FAIL")
    return 0 if not diffs else 1


if __name__ == "__main__":
    sys.exit(main())
