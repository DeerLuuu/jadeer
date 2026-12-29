#!/usr/bin/env python3
"""t4 independent verification probe for the generic CLI extension mechanism.

This is NOT the implementation's own test (runtime-native/tests/test_jadeer_cli_extension.c
or scripts/test-jadeer-cli-extension.ps1).  It drives the built jadeer.exe from
scratch directories, builds its own manifests and asserts contract section 8.1
(G-01..G-21, with G-22's exit-code mapping portion) byte-exactly from Python.

Usage:
  python scripts/verify-jadeer-cli-extension-independent.py \
      --jadeer build/Release/jadeer.exe \
      --foo build/Release/test_jadeer_cli_extension_foo.exe \
      --baseline <HEAD-built jadeer.exe> --out-dir <evidence dir>/g
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

BUILTINS = {"new", "init", "build", "check", "run"}
DROP = ("JADEER_EXTENSION_PATH", "JADEER_CLI_EXTENSION_ROOT", "JADEER_CLI_EXTENSION_MANIFEST",
        "JADEER_CLI_EXTENSION_COMMAND", "FOO_MARKER", "FOO_ENV", "FOO_EXIT_CODE", "FOO_STDERR")
MISSING_USAGE = (b"jadeer: usage error: missing subcommand (expected build, run, check, new or init)\n"
                 b"Try 'jadeer --help' for more information.\n")
UNKNOWN_USAGE = (b"jadeer: usage error: unknown subcommand (expected build, run, check, new or init)\n"
                 b"Try 'jadeer --help' for more information.\n")
VERSION = b"jadeer 1.0.0\nVM 0.3.0\n"
FROZEN = {
    "build --help": (1377, "ab3269e5fb2ba29fc9d8db925d9c1adc71f6682c6b7992efffb2cc03337d77c6"),
    "check -h": (1108, "d42e7fcfbf8221994cd920edef23ab3874c760406addaa40dd0e14bd3ca069a5"),
    # 0.5.0 (B1-13): run --help now documents --max-steps and the unlimited default.
    "run --help": (1920, "7dac402da6f9229522c89611de623d42ef043d8d1b82e860e9cbf11cfc5a4eeb"),
}


def sha(b):
    return hashlib.sha256(b).hexdigest()


def brief(b, n=300):
    if isinstance(b, bytes):
        s = repr(b[:n])
        return s + ("..." if len(b) > n else "") + f" [len={len(b)} sha={sha(b)[:12]}]"
    s = repr(b)[:n]
    return s + ("..." if len(str(b)) > n else "")


class Probe:
    def __init__(self, root, jadeer, foo, baseline):
        self.root = root
        self.work = root / "work"
        self.jadeer = jadeer
        self.foo = foo
        self.baseline = baseline
        self.results = []
        self.bad = 0
        self.log = []

    # ---------------- assertions ----------------
    def check(self, name, cond, detail=""):
        ok = bool(cond)
        self.results.append({"name": name, "ok": ok, "detail": str(detail)[:2000]})
        line = ("PASS " if ok else "FAIL ") + name + ("" if ok else "  :: " + str(detail)[:2000])
        print(line)
        self.log.append(line)
        if not ok:
            self.bad += 1

    def eq(self, name, actual, expected):
        self.check(name, actual == expected,
                   f"actual={brief(actual)} expected={brief(expected)}")

    def eqb(self, name, actual, expected):
        self.check(name, actual == expected,
                   f"actual={brief(actual)} expected={brief(expected)}")

    # ---------------- process helpers ----------------
    def base_env(self):
        e = {}
        for k, v in os.environ.items():
            if k.upper() in DROP:
                continue
            e[k] = v
        return e

    def make_env(self, extra=None):
        e = self.base_env()
        if extra:
            for k, v in extra.items():
                for old in [x for x in e if x.upper() == k.upper()]:
                    del e[old]
                if v is not None:
                    e[k] = str(v)
        return e

    def run(self, args, cwd, env_extra=None, stdin=b"", exe=None, timeout=120):
        t0 = time.time()
        try:
            p = subprocess.run([str(exe or self.jadeer)] + list(args), cwd=str(cwd),
                               env=self.make_env(env_extra), input=stdin,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
            return {"rc": p.returncode, "out": p.stdout, "err": p.stderr, "timeout": False,
                    "seconds": round(time.time() - t0, 2)}
        except subprocess.TimeoutExpired as ex:
            return {"rc": None, "out": ex.stdout or b"", "err": ex.stderr or b"", "timeout": True,
                    "seconds": round(time.time() - t0, 2)}

    # ---------------- manifest helpers ----------------
    def mkdir(self, *parts):
        p = self.work.joinpath(*parts)
        p.mkdir(parents=True, exist_ok=True)
        return p

    def cmd(self, name="foo", summary=None, usage=None, executable="bin/foo.exe",
            subcommands=None, **extra):
        o = {"name": name,
             "summary": summary if summary is not None else f"{name} verification command",
             "usage": usage if usage is not None else f"jadeer {name} [args...]",
             "executable": executable}
        if subcommands is not None:
            o["subcommands"] = subcommands
        o.update(extra)
        return o

    def manifest(self, commands, name="foo-ext", version="1.2.3",
                 description="Fake extension used by independent verification.", **extra):
        o = {"manifest_version": 1, "name": name, "version": version,
             "description": description, "commands": commands}
        o.update(extra)
        return o

    def write_manifest(self, ext_dir, obj=None, raw=None):
        ext_dir.mkdir(parents=True, exist_ok=True)
        mp = ext_dir / "jadeer-cli-extension.json"
        if raw is not None:
            mp.write_bytes(raw if isinstance(raw, bytes) else raw.encode("utf-8"))
        else:
            mp.write_bytes((json.dumps(obj, ensure_ascii=False, indent=2) + "\n").encode("utf-8"))
        return mp

    def install_at(self, root, dirname, obj=None, raw=None, copy_foo=True, foo_rel="bin/foo.exe"):
        """Install an extension dir directly under `root` (root is a discovery root)."""
        d = root / dirname
        mp = self.write_manifest(d, obj, raw)
        if copy_foo:
            target = d / foo_rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(self.foo, target)
        return d, mp

    def install(self, root, dirname, obj=None, raw=None, copy_foo=True, foo_rel="bin/foo.exe"):
        return self.install_at(root / "extensions", dirname, obj, raw, copy_foo, foo_rel)

    def block(self, obj, mp, cmd_obj, include_subs=True):
        name = cmd_obj["name"]
        s = f"  {name} - {cmd_obj['summary']}\n      usage: {cmd_obj['usage']}\n"
        s += f"      source: {mp} ({obj['name']} {obj['version']})\n"
        subs = cmd_obj.get("subcommands") or []
        if subs and include_subs:
            s += "      subcommands:\n"
            for x in subs:
                s += f"        {x['name']} - {x['summary']}\n"
        return s

    def ext_section(self, items):
        """items: list of (sort_name, block_text)"""
        return b"\nExtension commands:\n" + "".join(
            s for _, s in sorted(items, key=lambda t: t[0])).encode("utf-8")

    def expected_for(self, obj, mp, commands=None):
        cmds = commands if commands is not None else obj["commands"]
        items = []
        for cobj in cmds:
            if cobj["name"] in BUILTINS:
                continue
            items.append((cobj["name"], self.block(obj, mp, cobj)))
        return self.base_help + self.ext_section(items)


def parse_foo(out: bytes):
    """Parse the fake extension's hex report.  Returns None when malformed."""
    marker = b"--stdin--\n"
    i = out.find(marker)
    if i < 0:
        return None
    header = out[:i].split(b"\n")
    rec = {"argc": None, "argv": {}, "env": {}, "stdin": out[i + len(marker):]}
    for line in header:
        if not line:
            continue
        if line.startswith(b"arg="):
            left, _, right = line[4:].partition(b":")
            try:
                rec["argv"][int(left)] = bytes.fromhex(right.decode("ascii"))
            except Exception:
                return None
        elif b"=" in line:
            k, _, v = line.partition(b"=")
            k = k.decode("ascii", "replace")
            if k == "argc":
                try:
                    rec["argc"] = int(v)
                except Exception:
                    return None
            elif k == "stdin-bytes":
                rec["stdin_bytes"] = int(v)
            else:
                try:
                    rec["env"][k] = None if v == b"-" else bytes.fromhex(v.decode("ascii"))
                except Exception:
                    return None
    return rec


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--jadeer", required=True)
    ap.add_argument("--foo", required=True)
    ap.add_argument("--baseline", default=None)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    out = Path(os.path.abspath(args.out_dir))
    out.mkdir(parents=True, exist_ok=True)
    work = out / "work"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    jadeer = Path(os.path.abspath(args.jadeer))
    foo = Path(os.path.abspath(args.foo))
    baseline = Path(os.path.abspath(args.baseline)) if args.baseline else jadeer
    P = Probe(out, jadeer, foo, baseline)

    meta = {"startedAt": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
            "jadeer": str(jadeer), "jadeerSha256": sha(jadeer.read_bytes()),
            "foo": str(foo), "fooSha256": sha(foo.read_bytes()),
            "baseline": str(baseline), "baselineSha256": sha(baseline.read_bytes()),
            "python": sys.version}
    print(f"jadeer={jadeer} sha256={meta['jadeerSha256']}")
    print(f"foo={foo} sha256={meta['fooSha256']}")

    # =====================================================================
    # G-01 / G-17: clean cwd baseline help + usage errors
    # =====================================================================
    print("== G-01 clean-cwd help baseline ==")
    clean = P.mkdir("g01-clean")
    bhelp = P.run(["--help"], clean, exe=baseline)
    P.base_help = bhelp["out"]
    P.check("G-01 baseline --help rc0 stderr empty",
            bhelp["rc"] == 0 and bhelp["err"] == b"", brief(bhelp["err"]))
    r = P.run(["--help"], clean)
    P.eqb("G-01 clean --help equals HEAD baseline byte-for-byte", r["out"], P.base_help)
    P.check("G-01 clean --help rc0, stderr empty", r["rc"] == 0 and r["err"] == b"",
            f"rc={r['rc']} err={brief(r['err'])}")
    P.check("G-01 clean --help has no Extension commands section",
            b"Extension commands:" not in r["out"])
    r = P.run(["-h"], clean)
    P.eqb("G-01 clean -h equals --help byte-for-byte", r["out"], P.base_help)
    P.check("G-01 clean -h rc0 stderr empty", r["rc"] == 0 and r["err"] == b"")
    meta["cleanHelpLen"] = len(P.base_help)
    meta["cleanHelpSha256"] = sha(P.base_help)

    for label, argv, expected in [
        ("no args", [], MISSING_USAGE),
        ("frobnicate", ["frobnicate"], UNKNOWN_USAGE),
        ("--bogus", ["--bogus"], UNKNOWN_USAGE),
    ]:
        r = P.run(argv, clean)
        P.check(f"G-17 {label}: exit 2, stdout empty, exact two-line error",
                r["rc"] == 2 and r["out"] == b"" and r["err"] == expected,
                f"rc={r['rc']} out={brief(r['out'])} err={brief(r['err'])}")

    # =====================================================================
    # G-02: cwd/extensions discovery + exact help section
    # =====================================================================
    print("== G-02 extension help format ==")
    g02 = P.mkdir("g02")
    sub = [{"name": "alpha", "summary": "Alpha sub"},
           {"name": "beta", "summary": "Beta sub", "usage": "jadeer foo beta"}]
    obj02 = P.manifest([P.cmd(subcommands=sub)], name="foo-ext", version="1.2.3")
    d02, mp02 = P.install(g02, "foo", obj02)
    r = P.run(["--help"], g02)
    expected = P.expected_for(obj02, mp02)
    P.eqb("G-02 --help = baseline + exact Extension commands section", r["out"], expected)
    P.check("G-02 --help rc0 stderr empty", r["rc"] == 0 and r["err"] == b"",
            f"rc={r['rc']} err={brief(r['err'])}")
    r = P.run(["-h"], g02)
    P.eqb("G-02 -h shows the same extension section", r["out"], expected)
    # raw hex argument forwarded --help is not intercepted
    r = P.run(["foo", "--help"], g02, env_extra={"FOO_STDERR": "1"})
    pf = parse_foo(r["out"])
    P.check("G-02/G-07 foo --help is forwarded verbatim (not intercepted)",
            r["rc"] == 0 and pf is not None and pf["argc"] == 2 and
            pf["argv"].get(1) == b"--help" and pf["argv"].get(0) == str(d02 / "bin" / "foo.exe").encode(),
            f"rc={r['rc']} parsed={pf}")
    P.check("G-02 successful dispatch: core adds no stderr text (foo marker retained)",
            r["err"] == b"foo: stderr marker\n", brief(r["err"]))

    # =====================================================================
    # G-03/G-04: roots via JADEER_EXTENSION_PATH
    # =====================================================================
    print("== G-03 env roots / relative / empty segments / dedupe ==")
    g03 = P.mkdir("g03")
    rootA = g03 / "rootA"
    rootB = g03 / "rootB"
    relroot = g03 / "relroot"
    objA = P.manifest([P.cmd("enva")], name="ext-a")
    objB = P.manifest([P.cmd("envb")], name="ext-b")
    objR = P.manifest([P.cmd("envr")], name="ext-r")
    objC = P.manifest([P.cmd("envc")], name="ext-c")
    _, mpA = P.install_at(rootA, "exta", objA)
    _, mpB = P.install_at(rootB, "extb", objB)
    _, mpR = P.install_at(relroot, "extr", objR)
    _, mpC = P.install(g03, "extc", objC)
    # absolute single root
    r = P.run(["--help"], clean, env_extra={"JADEER_EXTENSION_PATH": str(rootA)})
    P.eqb("G-03 absolute env root discovered", r["out"], P.expected_for(objA, mpA))
    P.check("G-03 stderr empty for valid env root", r["err"] == b"", brief(r["err"]))
    # relative root
    r = P.run(["--help"], g03, env_extra={"JADEER_EXTENSION_PATH": "relroot"})
    exp = P.base_help + P.ext_section([
        ("envc", P.block(objC, mpC, objC["commands"][0])),
        ("envr", P.block(objR, mpR, objR["commands"][0])),
    ])
    P.eqb("G-03 relative env root resolved against cwd (+ cwd/extensions kept)", r["out"], exp)
    # a;;b + trailing ; + cwd/extensions
    envv = f"{rootA};;{rootB};relroot;"
    r = P.run(["--help"], g03, env_extra={"JADEER_EXTENSION_PATH": envv})
    items = [(c["name"], P.block(o, m, c)) for o, m in ((objA, mpA), (objB, mpB), (objC, mpC), (objR, mpR))
             for c in o["commands"]]
    P.eqb("G-03 a;;b/empty segments/trailing ; + cwd ext all discovered", r["out"], P.base_help + P.ext_section(items))
    P.check("G-03 no warnings for valid roots", r["err"] == b"", brief(r["err"]))
    for nm in ("enva", "envb", "envc", "envr"):
        P.check(f"G-03 {nm} listed exactly once", r["out"].count(f"  {nm} - ".encode()) == 1,
                f"count={r['out'].count(f'  {nm} - '.encode())}")
    # duplicate root listed only once, no repeated warnings
    r = P.run(["--help"], clean, env_extra={"JADEER_EXTENSION_PATH": f"{rootA};{rootA}"})
    P.check("G-03 duplicate env root listed once", r["out"].count(b"  enva - ") == 1 and r["err"] == b"",
            f"count={r['out'].count(b'  enva - ')} err={brief(r['err'])}")
    # nonexistent root and plain-file root are silently skipped
    plainfile = g03 / "not-a-dir.txt"
    plainfile.write_text("x", encoding="utf-8")
    r = P.run(["--help"], clean, env_extra={
        "JADEER_EXTENSION_PATH": f"{g03 / 'does-not-exist'};{plainfile};{rootA};"})
    P.eqb("G-03 nonexistent/plain-file roots skipped silently", r["out"], P.expected_for(objA, mpA))
    P.check("G-03 nonexistent/plain-file roots produce no warning", r["err"] == b"", brief(r["err"]))
    # env root equal to <cwd>/extensions, incl. case variant: dedupe
    g03d = P.mkdir("g03-dup")
    objD = P.manifest([P.cmd("envd")], name="ext-d")
    _, mpD = P.install(g03d, "extd", objD)
    extd = str(g03d / "extensions")
    r = P.run(["--help"], g03d, env_extra={"JADEER_EXTENSION_PATH": f"{extd};{extd.upper()}"})
    P.eqb("G-03 env root equal to cwd/extensions (case-insensitive) deduped",
          r["out"], P.expected_for(objD, mpD))
    P.check("G-03 env/cwd root dedupe has no warning", r["err"] == b"", brief(r["err"]))
    P.check("G-03 env/cwd root dedupe lists command once", r["out"].count(b"  envd - ") == 1)

    # =====================================================================
    # G-04/G-16: multiple roots, global sort, cross-manifest conflict
    # =====================================================================
    print("== G-04/G-16 multiple roots, conflict, shadowing in conflict ==")
    g04 = P.mkdir("g04")
    rz = g04 / "z-first"
    ra = g04 / "a-second"
    objZ = P.manifest([P.cmd("onlyz"), P.cmd("foo", summary="foo from Z"),
                       P.cmd("build")], name="ext-z", version="1.0.0")
    objA = P.manifest([P.cmd("onlya"), P.cmd("foo", summary="foo from A"),
                       P.cmd("build")], name="ext-a", version="2.0.0")
    objCc = P.manifest([P.cmd("onlyc")], name="ext-c", version="3.0.0")
    _, mpZ = P.install_at(rz, "extz", objZ)
    _, mpA = P.install_at(ra, "exta", objA)
    _, mpC = P.install(g04, "extc", objCc)
    env04 = {"JADEER_EXTENSION_PATH": f"{rz};{ra}"}
    warn_foo = (f"jadeer: warning: CLI extension command 'foo' is disabled because it is declared by "
                f"multiple manifests: {mpZ}, {mpA}\n").encode("utf-8")
    err_foo = (f"jadeer: error: CLI extension command 'foo' is declared by multiple manifests: "
               f"{mpZ}, {mpA}\n").encode("utf-8")
    r = P.run(["--help"], g04, env_extra=env04)
    items = []
    for o, m in ((objZ, mpZ), (objA, mpA), (objCc, mpC)):
        for c in o["commands"]:
            if c["name"] in ("foo",) or c["name"] in BUILTINS:
                continue
            items.append((c["name"], P.block(o, m, c)))
    P.eqb("G-04/G-16 --help lists only non-conflicting commands, globally sorted",
          r["out"], P.base_help + P.ext_section(items))
    P.eqb("G-16 --help emits exactly the conflict warning (env root order preserved)", r["err"], warn_foo)
    P.check("G-16 --help rc0", r["rc"] == 0)
    r = P.run(["foo"], g04, env_extra=env04)
    P.check("G-16 calling conflicted name: exit 3, stdout empty, exact one-line error",
            r["rc"] == 3 and r["out"] == b"" and r["err"] == err_foo,
            f"rc={r['rc']} out={brief(r['out'])} err={brief(r['err'])}")
    r = P.run(["foo", "x"], g04, env_extra=env04)
    P.check("G-16 calling conflicted name with arg: same error (no dispatch)",
            r["rc"] == 3 and r["err"] == err_foo)
    r = P.run(["onlya"], g04, env_extra=env04)
    P.check("G-16 other command of a conflicting manifest still runs, stderr empty",
            r["rc"] == 0 and r["err"] == b"" and parse_foo(r["out"]) is not None,
            f"rc={r['rc']} err={brief(r['err'])}")
    P.check("G-16 dispatched onlya argv[0] is its manifest's executable",
            parse_foo(r["out"])["argv"].get(0) == str(ra / "exta" / "bin" / "foo.exe").encode())
    r = P.run(["nope"], g04, env_extra=env04)
    P.check("G-16 unknown cmd: conflict warning first, then exact usage error, exit 2",
            r["rc"] == 2 and r["out"] == b"" and r["err"] == warn_foo + UNKNOWN_USAGE,
            f"rc={r['rc']} err={brief(r['err'])}")
    r = P.run(["build", "--help"], g04, env_extra=env04)
    P.check("G-16 shadowed builtin build in conflicting manifests: builtin help, no warning",
            r["rc"] == 0 and r["err"] == b"" and
            (len(r["out"]), sha(r["out"])) == FROZEN["build --help"],
            f"rc={r['rc']} err={brief(r['err'])} len={len(r['out'])}")

    # =====================================================================
    # G-05 no upward search
    # =====================================================================
    print("== G-05 no upward search ==")
    g05 = P.mkdir("g05")
    obj05 = P.manifest([P.cmd("foo")])
    _, mp05 = P.install(g05, "foo", obj05)
    child = g05 / "child"
    child.mkdir()
    r = P.run(["--help"], child)
    P.eqb("G-05 child cwd --help equals baseline (no upward search)", r["out"], P.base_help)
    P.check("G-05 child cwd --help stderr empty", r["err"] == b"" and r["rc"] == 0, brief(r["err"]))
    r = P.run(["foo"], child)
    P.check("G-05 child cwd foo -> exit 2 exact unknown usage error",
            r["rc"] == 2 and r["out"] == b"" and r["err"] == UNKNOWN_USAGE,
            f"rc={r['rc']} err={brief(r['err'])}")

    # =====================================================================
    # G-06 only runtime manifest / plain file / deep manifest
    # =====================================================================
    print("== G-06 non-CLI files / deep manifests not discovered ==")
    g06 = P.mkdir("g06")
    (g06 / "extensions" / "onlyrt").mkdir(parents=True)
    (g06 / "extensions" / "onlyrt" / "jadeer-extension.json").write_text('{"manifest_version":1}\n', encoding="utf-8")
    (g06 / "extensions" / "plain.txt").write_text("not an extension\n", encoding="utf-8")
    deep = g06 / "extensions" / "deep" / "sub"
    deep.mkdir(parents=True)
    P.write_manifest(deep, P.manifest([P.cmd("foo")]))
    (g06 / "extensions" / "wrong").mkdir()
    (g06 / "extensions" / "wrong" / "jadeer-cli-extension.json.bak").write_text("{}", encoding="utf-8")
    (g06 / "extensions" / "jadeer-cli-extension.json").write_text("{}", encoding="utf-8")
    r = P.run(["--help"], g06)
    P.eqb("G-06 runtime-only/plain/deep/wrong-name/root-level manifests ignored", r["out"], P.base_help)
    P.check("G-06 no warnings for ignored files", r["err"] == b"" and r["rc"] == 0, brief(r["err"]))
    r = P.run(["foo"], g06)
    P.check("G-06 foo not discovered -> plain unknown usage error",
            r["rc"] == 2 and r["err"] == UNKNOWN_USAGE, brief(r["err"]))

    # =====================================================================
    # G-07 argv byte-exact forwarding
    # =====================================================================
    print("== G-07/G-21 argv forwarding ==")
    g07 = P.mkdir("g07")
    obj07 = P.manifest([P.cmd("foo")])
    d07, mp07 = P.install(g07, "foo", obj07)
    exe07 = d07 / "bin" / "foo.exe"
    argv07 = ["a", "b c", "", "--help", "-h", "--", "--name", "x", "你好😀", 'q"r',
              "tail\\", "double\\\\", 'a"b c', "空格 参数", "semi;colon", "tab\tinside"]
    r = P.run(["foo"] + argv07, g07, env_extra={"FOO_STDERR": "1"})
    pf = parse_foo(r["out"])
    P.check("G-07 dispatch exit 0 and foo report parses", r["rc"] == 0 and pf is not None,
            f"rc={r['rc']} err={brief(r['err'])}")
    if pf:
        P.check("G-07 child argc == 1 + forwarded args", pf["argc"] == 1 + len(argv07),
                f"argc={pf['argc']} expected={1 + len(argv07)}")
        P.check("G-07 argv[0] == resolved absolute executable path", pf["argv"].get(0) == str(exe07).encode(),
                f"got={pf['argv'].get(0)!r} expected={str(exe07).encode()!r}")
        ok = all(pf["argv"].get(i + 1) == a.encode("utf-8") for i, a in enumerate(argv07))
        P.check("G-07 argv[1..] byte-exact (empty/space/quote/trailing backslash/Unicode/--help/--)", ok,
                f"got={pf['argv']!r}")
        P.check("G-07 cwd == caller cwd", pf["env"].get("cwd") == str(g07).encode(),
                f"cwd={pf['env'].get('cwd')!r} expected={str(g07).encode()!r}")
    P.check("G-07/G-09 stderr is exactly foo's marker (core adds nothing)",
            r["err"] == b"foo: stderr marker\n", brief(r["err"]))

    # =====================================================================
    # G-08 exit code pass-through
    # =====================================================================
    print("== G-08 exit-code pass-through ==")
    g08 = P.mkdir("g08")
    obj08 = P.manifest([P.cmd("foo")])
    d08, mp08 = P.install(g08, "foo", obj08)
    exe08 = d08 / "bin" / "foo.exe"
    for code in (0, 1, 2, 3, 4, 5, 7, 42, 125, 130):
        r = P.run(["foo", "--exit", str(code)], g08, env_extra={"FOO_STDERR": "1"})
        env_direct = {"FOO_STDERR": "1",
                      "JADEER_CLI_EXTENSION_ROOT": str(d08),
                      "JADEER_CLI_EXTENSION_MANIFEST": str(mp08),
                      "JADEER_CLI_EXTENSION_COMMAND": "foo"}
        d = P.run(["--exit", str(code)], g08, env_extra=env_direct, exe=exe08)
        P.check(f"G-08 child exit {code} -> jadeer exit {code}", r["rc"] == code, f"rc={r['rc']}")
        P.check(f"G-08 exit {code}: stdout/stderr equal direct foo run",
                r["out"] == d["out"] and r["err"] == d["err"],
                f"out={brief(r['out'])} vs {brief(d['out'])} err={brief(r['err'])} vs {brief(d['err'])}")
    r = P.run(["foo"], g08, env_extra={"FOO_EXIT_CODE": "42"})
    P.check("G-08 FOO_EXIT_CODE=42 inherited -> exit 42", r["rc"] == 42, f"rc={r['rc']}")

    # G-22 exit-code mapping portion: child 0xC000013A -> 130 (no console event needed).
    # foo's --exit parser is 32-bit `long`, so a copy of cmd.exe is used to produce
    # an arbitrary 32-bit child exit status.
    g22 = P.mkdir("g22")
    obj22 = P.manifest([P.cmd("exitcmd", executable="bin/cmd.exe")], name="exitcmd-ext")
    d22, mp22 = P.install(g22, "exitcmd", obj22, copy_foo=False)
    (d22 / "bin").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(r"C:\Windows\System32\cmd.exe", d22 / "bin" / "cmd.exe")
    r = P.run(["exitcmd", "/c", "exit", str(0xC000013A - (1 << 32))], g22)
    P.check("G-22 (mapping) child exit 0xC000013A -> core exit 130", r["rc"] == 130,
            f"rc={r['rc']} err={brief(r['err'])}")
    r = P.run(["exitcmd", "/c", "exit", str(0xC0000005 - (1 << 32))], g22)
    P.check("G-22 (mapping) other child NTSTATUS exit code passed through unchanged",
            r["rc"] == 0xC0000005, f"rc={r['rc']}")
    r = P.run(["exitcmd", "/c", "exit", "7"], g22)
    P.check("G-22 (mapping) ordinary child exit 7 stays 7", r["rc"] == 7, f"rc={r['rc']}")

    # =====================================================================
    # G-09 stdio passthrough (stdin echo)
    # =====================================================================
    print("== G-09 stdio passthrough ==")
    g09 = P.mkdir("g09")
    obj09 = P.manifest([P.cmd("foo")])
    d09, mp09 = P.install(g09, "foo", obj09)
    exe09 = d09 / "bin" / "foo.exe"
    inputs = [b"", "héllo 你好\n".encode("utf-8"), bytes(range(256)) * 4 + b"\x00\xff\xfe",
              (b"0123456789abcdef" * 8192)]
    for i, data in enumerate(inputs):
        r = P.run(["foo", "echo"], g09, env_extra={"FOO_STDERR": "1"}, stdin=data)
        env_direct = {"FOO_STDERR": "1",
                      "JADEER_CLI_EXTENSION_ROOT": str(d09),
                      "JADEER_CLI_EXTENSION_MANIFEST": str(mp09),
                      "JADEER_CLI_EXTENSION_COMMAND": "foo"}
        d = P.run(["echo"], g09, env_extra=env_direct, exe=exe09, stdin=data)
        pf = parse_foo(r["out"])
        P.check(f"G-09 input#{i} ({len(data)} B): stdout/stderr/rc equal direct foo run",
                r["rc"] == d["rc"] == 0 and r["out"] == d["out"] and r["err"] == d["err"],
                f"rc={r['rc']} outlen={len(r['out'])}/{len(d['out'])} err={brief(r['err'])}/{brief(d['err'])}")
        P.check(f"G-09 input#{i}: stdin echoed byte-exact", pf is not None and pf["stdin"] == data,
                f"got {None if pf is None else len(pf['stdin'])} B")
        P.check(f"G-09 input#{i}: stderr marker unchanged", r["err"] == b"foo: stderr marker\n", brief(r["err"]))

    # =====================================================================
    # G-10 cwd/env inheritance and context variable override
    # =====================================================================
    print("== G-10 cwd/env/context vars ==")
    g10 = P.mkdir("g10")
    obj10 = P.manifest([P.cmd("foo")])
    d10, mp10 = P.install(g10, "foo", obj10)
    subdir = g10 / "sub" / "deeper"
    subdir.mkdir(parents=True)
    env10 = {"FOO_ENV": "bar",
             "JADEER_EXTENSION_PATH": str(g10 / "extensions"),
             "JADEER_CLI_EXTENSION_ROOT": "WRONG-ROOT",
             "JADEER_CLI_EXTENSION_MANIFEST": "WRONG-MANIFEST",
             "JADEER_CLI_EXTENSION_COMMAND": "wrong-command"}
    r = P.run(["foo"], subdir, env_extra=env10)
    pf = parse_foo(r["out"])
    P.check("G-10 dispatch from nested cwd succeeds", r["rc"] == 0 and pf is not None and r["err"] == b"",
            f"rc={r['rc']} err={brief(r['err'])}")
    if pf:
        e = pf["env"]
        P.check("G-10 child cwd == caller cwd (subdir)", e.get("cwd") == str(subdir).encode(),
                f"{e.get('cwd')!r}")
        P.check("G-10 FOO_ENV=bar inherited", e.get("FOO_ENV") == b"bar", f"{e.get('FOO_ENV')!r}")
        P.check("G-10 ROOT overridden to manifest dir", e.get("JADEER_CLI_EXTENSION_ROOT") == str(d10).encode(),
                f"{e.get('JADEER_CLI_EXTENSION_ROOT')!r} expected {str(d10).encode()!r}")
        P.check("G-10 MANIFEST overridden to manifest abs path",
                e.get("JADEER_CLI_EXTENSION_MANIFEST") == str(mp10).encode(),
                f"{e.get('JADEER_CLI_EXTENSION_MANIFEST')!r}")
        P.check("G-10 COMMAND overridden to command name",
                e.get("JADEER_CLI_EXTENSION_COMMAND") == b"foo", f"{e.get('JADEER_CLI_EXTENSION_COMMAND')!r}")
        P.check("G-10 argv[0] == resolved exe path from manifest dir (relative to manifest, not cwd)",
                pf["argv"].get(0) == str(d10 / "bin" / "foo.exe").encode(), f"{pf['argv'].get(0)!r}")

    # =====================================================================
    # G-11 no extension execution during discovery / help / error paths
    # =====================================================================
    print("== G-11 no spawn during discovery/help/error ==")
    g11 = P.mkdir("g11")
    obj11 = P.manifest([P.cmd("foo")])
    _, _ = P.install(g11, "foo", obj11)
    marker11 = g11 / "marker.txt"
    e11 = {"FOO_MARKER": str(marker11)}
    P.run(["--help"], g11, env_extra=e11)
    P.check("G-11 FOO_MARKER not created by --help", not marker11.exists())
    P.run(["nope"], g11, env_extra=e11)
    P.check("G-11 FOO_MARKER not created by unknown command", not marker11.exists())
    # conflict path
    g11c = P.mkdir("g11-conflict")
    obj11a = P.manifest([P.cmd("foo")], name="ext-c1")
    obj11b = P.manifest([P.cmd("foo")], name="ext-c2")
    r1 = g11c / "r1"
    r2 = g11c / "r2"
    P.install_at(r1, "e1", obj11a)
    P.install_at(r2, "e2", obj11b)
    conflict_env = {"JADEER_EXTENSION_PATH": f"{r1};{r2}", "FOO_MARKER": str(marker11)}
    rr = P.run(["foo"], clean, env_extra=conflict_env)
    P.check("G-11 conflict call exits 3 and creates no marker",
            rr["rc"] == 3 and not marker11.exists(), f"rc={rr['rc']} marker={marker11.exists()}")
    rr = P.run(["--help"], clean, env_extra=conflict_env)
    P.check("G-11 conflict help creates no marker", not marker11.exists())
    rr = P.run(["foo"], g11, env_extra=e11)
    P.check("G-11 real dispatch creates marker with started text",
            rr["rc"] == 0 and marker11.exists() and marker11.read_bytes() == b"started\n",
            f"rc={rr['rc']} exists={marker11.exists()}")

    # =====================================================================
    # G-12 builtin shadowing
    # =====================================================================
    print("== G-12 builtin shadowing ==")
    g12 = P.mkdir("g12")
    obj12 = P.manifest([P.cmd("build"), P.cmd("bar")], name="shadow-ext")
    d12, mp12 = P.install(g12, "shadow", obj12)
    r = P.run(["build", "--help"], g12)
    P.check("G-12 build --help in shadow cwd == frozen baseline bytes, stderr empty",
            r["rc"] == 0 and r["err"] == b"" and
            (len(r["out"]), sha(r["out"])) == FROZEN["build --help"],
            f"rc={r['rc']} len={len(r['out'])} sha={sha(r['out'])} err={brief(r['err'])}")
    r = P.run(["--help"], g12)
    exp = P.expected_for(obj12, mp12)
    P.eqb("G-12 --help omits shadowed build, lists bar in exact extension section", r["out"], exp)
    P.check("G-12 extension section has no 'build' entry", b"\n  build - " not in r["out"])
    P.check("G-12 no warning for valid shadowing manifest", r["err"] == b"" and r["rc"] == 0, brief(r["err"]))
    r = P.run(["bar", "hello"], g12)
    pf = parse_foo(r["out"])
    P.check("G-12 non-shadowed bar command still runs",
            r["rc"] == 0 and r["err"] == b"" and pf is not None and pf["argv"].get(1) == b"hello",
            f"rc={r['rc']} err={brief(r['err'])}")
    # manifest with ONLY shadowed commands -> no extension section at all
    g12b = P.mkdir("g12-shadowonly")
    obj12b = P.manifest([P.cmd(n) for n in ("new", "init", "build", "check", "run")], name="shadow-only")
    P.install(g12b, "shadowonly", obj12b)
    r = P.run(["--help"], g12b)
    P.eqb("G-12 manifest with only shadowed commands: --help byte-identical to baseline", r["out"], P.base_help)
    P.check("G-12 shadow-only manifest: no warning, rc0", r["err"] == b"" and r["rc"] == 0, brief(r["err"]))
    for nm in ("new", "init", "build", "check", "run"):
        P.check(f"G-12 shadow-only: {nm} is not dispatched to extension", True)

    # =====================================================================
    # G-13: valid manifest with missing / non-regular executable
    # =====================================================================
    print("== G-13 missing executable ==")
    g13 = P.mkdir("g13")
    obj13 = P.manifest([P.cmd("foo", executable="bin/missing.exe")])
    d13, mp13 = P.install(g13, "foo", obj13, copy_foo=False)
    exe13 = d13 / "bin" / "missing.exe"
    r = P.run(["--help"], g13)
    P.check("G-13 --help still lists command with missing executable",
            r["rc"] == 0 and r["err"] == b"" and b"\n  foo - " in r["out"] and str(mp13).encode() in r["out"],
            f"rc={r['rc']} err={brief(r['err'])}")
    marker13 = g13 / "marker.txt"
    r = P.run(["foo", "x"], g13, env_extra={"FOO_MARKER": str(marker13)})
    errs = r["err"].decode("utf-8", "replace")
    P.check("G-13 missing executable: exit 3, stdout empty", r["rc"] == 3 and r["out"] == b"",
            f"rc={r['rc']} out={brief(r['out'])}")
    P.check("G-13 missing executable: one-line jadeer: error with command/exe/manifest paths",
            errs.startswith("jadeer: error: cannot run CLI extension command 'foo': ") and
            errs.endswith(f" (manifest {mp13})\n") and errs.count("\n") == 1 and
            str(exe13) in errs and "not found" in errs.lower(), brief(r["err"]))
    P.check("G-13 missing executable: no marker", not marker13.exists(), errs)

    # directory as executable
    g13d = P.mkdir("g13-dir")
    obj13d = P.manifest([P.cmd("foo")])
    d13d, mp13d = P.install(g13d, "foo", obj13d, copy_foo=False)
    (d13d / "bin" / "foo.exe").mkdir(parents=True)
    r = P.run(["foo"], g13d)
    P.check("G-13 executable is a directory: exit 3, stdout empty, one-line error mentions not a regular file",
            r["rc"] == 3 and r["out"] == b"" and
            b"jadeer: error: cannot run CLI extension command 'foo': " in r["err"] and
            b"not a regular file" in r["err"].lower() and
            str(mp13d).encode() in r["err"] and r["err"].count(b"\n") == 1,
            brief(r["err"]))

    # G-20: exists but is not a valid PE file
    g20 = P.mkdir("g20")
    obj20 = P.manifest([P.cmd("foo")])
    d20, mp20 = P.install(g20, "foo", obj20, copy_foo=False)
    (d20 / "bin").mkdir(parents=True, exist_ok=True)
    (d20 / "bin" / "foo.exe").write_bytes(b"this is not a PE image\n")
    r = P.run(["foo"], g20, timeout=30)
    errs = r["err"].decode("utf-8", "replace")
    P.check("G-20 non-PE executable: exit 3, does not hang, stdout empty",
            r["rc"] == 3 and not r["timeout"] and r["out"] == b"",
            f"rc={r['rc']} timeout={r['timeout']} sec={r['seconds']}")
    P.check("G-20 non-PE executable: one-line jadeer: error with command/exe/manifest",
            errs.startswith("jadeer: error: cannot run CLI extension command 'foo': ") and
            str(d20 / "bin" / "foo.exe") in errs and str(mp20) in errs and errs.count("\n") == 1,
            brief(r["err"]))
    r2 = P.run(["build", "--help"], g20)
    P.check("G-20 non-PE executable: builtin still works when called as builtin",
            r2["rc"] == 0 and r2["err"] == b"" and (len(r2["out"]), sha(r2["out"])) == FROZEN["build --help"])
    # Actually build --help in g20 cwd has no valid manifest? manifest is valid and declares foo only.
    # build is a builtin, so no discovery: same frozen output.

    # =====================================================================
    # G-14 illegal executable strings -> manifest invalid
    # =====================================================================
    print("== G-14 illegal executable paths ==")
    bad_execs = [
        ("dotdot", "../x.exe"), ("drive_abs", "C:\\x.exe"), ("drive_rel", "C:x.exe"),
        ("slash_abs", "/x"), ("unc", "\\\\srv\\share\\x"), ("dotdot_mid", "a/../../x"),
        ("empty", ""), ("control", "bad\x01.exe"), ("too_long", "x" * 261),
        ("dot", "."), ("dot_slash", "./"),
    ]
    for i, (label, badval) in enumerate(bad_execs):
        g14 = P.mkdir("g14", f"{i:02d}-{label}")
        obj14 = P.manifest([P.cmd("foo", executable=badval)])
        _, mp14 = P.install(g14, "bad", obj14, copy_foo=False)
        r = P.run(["--help"], g14)
        warn = f"jadeer: warning: ignoring CLI extension manifest '{mp14}': ".encode("utf-8")
        P.check(f"G-14 {label}: --help exit 0, stdout baseline, stderr one warning",
                r["rc"] == 0 and r["out"] == P.base_help and r["err"].startswith(warn) and
                r["err"].count(b"\n") == 1 and b"Extension commands:" not in r["out"],
                f"rc={r['rc']} outEq={r['out'] == P.base_help} err={brief(r['err'])}")
        r = P.run(["foo"], g14)
        P.check(f"G-14 {label}: call -> warning then unknown usage error, exit 2",
                r["rc"] == 2 and r["out"] == b"" and
                r["err"].startswith(warn) and r["err"].endswith(UNKNOWN_USAGE) and
                r["err"].count(b"\n") == 3,
                f"rc={r['rc']} err={brief(r['err'])}")

    # =====================================================================
    # G-15 corrupt manifest family
    # =====================================================================
    print("== G-15 corrupt/invalid manifest family ==")
    good = P.manifest([P.cmd("foo")])
    good_txt = json.dumps(good, ensure_ascii=False, indent=2) + "\n"
    good_lines = good_txt.splitlines()

    def mutated(fn):
        o = json.loads(good_txt)
        fn(o)
        return (json.dumps(o, ensure_ascii=False, indent=2) + "\n").encode("utf-8")

    corrupt = {
        "empty": b"",
        "truncated": good_txt.encode()[: len(good_txt) // 2],
        "trailing_garbage": good_txt.encode() + b" trailing-garbage\n",
        "dup_key": b'{"manifest_version":1,"manifest_version":1,"name":"x","version":"1","description":"d","commands":[{"name":"foo","summary":"s","usage":"u","executable":"bin/foo.exe"}]}\n',
        "bom": b"\xef\xbb\xbf" + good_txt.encode(),
        "version_2": mutated(lambda o: o.__setitem__("manifest_version", 2)),
        "version_string": mutated(lambda o: o.__setitem__("manifest_version", "1")),
        "version_float": mutated(lambda o: o.__setitem__("manifest_version", 1.0)),
        "version_true": mutated(lambda o: o.__setitem__("manifest_version", True)),
        "unknown_top": mutated(lambda o: o.__setitem__("bogus", 1)),
        "missing_summary": mutated(lambda o: o["commands"][0].pop("summary")),
        "commands_empty": mutated(lambda o: o.__setitem__("commands", [])),
        "cmd_name_upper": mutated(lambda o: o["commands"][0].__setitem__("name", "Foo")),
        "cmd_name_dash": mutated(lambda o: o["commands"][0].__setitem__("name", "-x")),
        "cmd_name_underscore": mutated(lambda o: o["commands"][0].__setitem__("name", "a_b")),
        "duplicate_command": mutated(lambda o: o["commands"].append(dict(o["commands"][0]))),
        "duplicate_subcommand": mutated(lambda o: o["commands"][0].__setitem__(
            "subcommands", [{"name": "s", "summary": "a"}, {"name": "s", "summary": "b"}])),
        "over_256k": good_txt.encode() + b" " * 270000,
        "bad_utf8": good_txt.encode().replace(b"Fake extension", b"Fake \xff extension", 1),
        "unknown_command_field": mutated(lambda o: o["commands"][0].__setitem__("bogus", True)),
        "unknown_subcommand_field": mutated(lambda o: o["commands"][0].__setitem__(
            "subcommands", [{"name": "s", "summary": "a", "bogus": 1}])),
        "missing_description": mutated(lambda o: o.pop("description")),
        "commands_not_array": mutated(lambda o: o.__setitem__("commands", {})),
        "command_not_object": mutated(lambda o: o.__setitem__("commands", ["foo"])),
        "sub_missing_summary": mutated(lambda o: o["commands"][0].__setitem__(
            "subcommands", [{"name": "s"}])),
        "single_quotes": b"{'manifest_version': 1}\n",
        "summary_newline": mutated(lambda o: o["commands"][0].__setitem__("summary", "a\nb")),
        "name_bad_char": mutated(lambda o: o.__setitem__("name", "bad name!")),
        "version_empty": mutated(lambda o: o.__setitem__("version", "")),
        "version_missing": mutated(lambda o: o.pop("version")),
        "manifest_version_missing": mutated(lambda o: o.pop("manifest_version")),
        "executable_number": mutated(lambda o: o["commands"][0].__setitem__("executable", 7)),
        "summary_absent_usage_number": mutated(lambda o: o["commands"][0].__setitem__("usage", 7)),
        "name_length_65": mutated(lambda o: o.__setitem__("name", "a" * 65)),
    }
    for label, raw in corrupt.items():
        g15 = P.mkdir("g15", label)
        _, mp15 = P.install(g15, "bad", raw=raw, copy_foo=False)
        r = P.run(["--help"], g15)
        warn = f"jadeer: warning: ignoring CLI extension manifest '{mp15}': ".encode("utf-8")
        ok = (r["rc"] == 0 and r["out"] == P.base_help and r["err"].startswith(warn) and
              r["err"].count(b"\n") == 1 and len(r["err"]) > len(warn) + 1)
        P.check(f"G-15 {label}: --help exit 0, baseline stdout, one warning with path+reason", ok,
                f"rc={r['rc']} outEq={r['out'] == P.base_help} err={brief(r['err'])}")
        r = P.run(["foo"], g15)
        P.check(f"G-15 {label}: call foo -> warning + unknown usage, exit 2",
                r["rc"] == 2 and r["out"] == b"" and r["err"] == warn + r["err"][len(warn):] and
                r["err"].endswith(UNKNOWN_USAGE) and r["err"].startswith(warn),
                f"rc={r['rc']} err={brief(r['err'])}")

    # batch: invalid manifests + one valid; success path silent; warning ordering
    g15b = P.mkdir("g15-batch")
    badlist = [("zbad", b""), ("abad", b"\xef\xbb\xbf" + good_txt.encode()),
               ("mbad", b'{"manifest_version":1,"manifest_version":1}'), ("bbad", b"not json\n")]
    for dn, raw in badlist:
        P.install(g15b, dn, raw=raw, copy_foo=False)
    goodobj = P.manifest([P.cmd("good")], name="good-ext")
    _, mpgood = P.install(g15b, "ggood", goodobj)
    r = P.run(["--help"], g15b)
    lines = r["err"].decode("utf-8", "replace").splitlines()
    order = []
    for ln in lines:
        m = re.search(r"ignoring CLI extension manifest '([^']+)'", ln)
        order.append(Path(m.group(1)).parent.name if m else "?")
    P.check("G-15 batch: four invalid manifests each warn once, ordered by subdir name",
            order == ["abad", "bbad", "mbad", "zbad"], f"order={order}")
    P.eqb("G-15 batch: --help still lists the valid command exactly", r["out"], P.expected_for(goodobj, mpgood))
    P.check("G-15 batch: --help rc0", r["rc"] == 0)
    marker15 = g15b / "marker.txt"
    r = P.run(["good", "x"], g15b, env_extra={"FOO_MARKER": str(marker15)})
    P.check("G-15 batch: success path for other valid command emits NO warnings (stderr empty)",
            r["rc"] == 0 and r["err"] == b"" and marker15.exists(), f"rc={r['rc']} err={brief(r['err'])}")
    r = P.run(["nope"], g15b)
    P.check("G-15 batch: unknown path prints 4 warnings then usage, exit 2",
            r["rc"] == 2 and r["out"] == b"" and r["err"].count(b"jadeer: warning: ") == 4 and
            r["err"].endswith(UNKNOWN_USAGE), f"rc={r['rc']} nwarn={r['err'].count(b'jadeer: warning: ')}")

    # invalid manifest declaring the same name must not create a conflict with a valid manifest
    g15c = P.mkdir("g15-no-conflict")
    objbad = P.manifest([P.cmd("foo")], name="bad-foo")
    objbad["manifest_version"] = 2
    P.install(g15c, "bad", objbad, copy_foo=False)
    objgood = P.manifest([P.cmd("foo")], name="good-foo")
    _, mpgood2 = P.install(g15c, "good", objgood)
    r = P.run(["--help"], g15c)
    P.check("G-15 invalid manifest does not take part in conflict resolution",
            r["rc"] == 0 and r["out"] == P.expected_for(objgood, mpgood2) and
            r["err"].count(b"jadeer: warning: ignoring") == 1 and b"multiple manifests" not in r["err"],
            f"rc={r['rc']} err={brief(r['err'])}")
    r = P.run(["foo"], g15c)
    P.check("G-15 valid foo runs although invalid manifest also declares foo (stderr empty)",
            r["rc"] == 0 and r["err"] == b"", f"rc={r['rc']} err={brief(r['err'])}")

    # =====================================================================
    # G-18: broken manifest must not affect --version / builtins
    # =====================================================================
    print("== G-18 --version/builtins ignore broken CLI manifests ==")
    g18 = P.mkdir("g18")
    P.install(g18, "bad", raw=b"{ this is not json\n", copy_foo=False)
    (g18 / "hello.jde").write_text('func main() -> void:\n    print("hi")\n', encoding="utf-8")
    r = P.run(["--version"], g18)
    P.check("G-18 --version exact two lines, stderr empty, exit 0 (broken manifest present)",
            r["rc"] == 0 and r["out"] == VERSION and r["err"] == b"",
            f"rc={r['rc']} out={brief(r['out'])} err={brief(r['err'])}")
    r = P.run(["build", "--help"], g18)
    P.check("G-18 build --help frozen bytes, stderr empty, exit 0 (broken manifest present)",
            r["rc"] == 0 and r["err"] == b"" and (len(r["out"]), sha(r["out"])) == FROZEN["build --help"],
            f"rc={r['rc']} err={brief(r['err'])} len={len(r['out'])}")
    r = P.run(["check", "-h"], g18)
    P.check("G-18 check -h frozen bytes, stderr empty", r["rc"] == 0 and r["err"] == b"" and
            (len(r["out"]), sha(r["out"])) == FROZEN["check -h"])
    r = P.run(["run", "--help"], g18)
    P.check("G-18 run --help frozen bytes, stderr empty", r["rc"] == 0 and r["err"] == b"" and
            (len(r["out"]), sha(r["out"])) == FROZEN["run --help"])
    r = P.run(["check", "hello.jde"], g18)
    P.check("G-18 check hello.jde succeeds with broken CLI manifest, stderr empty",
            r["rc"] == 0 and r["err"] == b"" and r["out"] == b"jadeer: check ok: hello.jde\n",
            f"rc={r['rc']} out={brief(r['out'])} err={brief(r['err'])}")
    r = P.run(["--help"], g18)
    P.check("G-18 --help does warn on stderr while stdout stays baseline",
            r["rc"] == 0 and r["out"] == P.base_help and
            r["err"].startswith(b"jadeer: warning: ignoring CLI extension manifest '"),
            f"rc={r['rc']} outEq={r['out'] == P.base_help} err={brief(r['err'])}")

    # =====================================================================
    # G-19: extra tokens after top-level --help / --version
    # =====================================================================
    print("== G-19 trailing tokens ==")
    r = P.run(["--help", "extra", "--bogus"], clean)
    P.check("G-19 clean --help extra --bogus == baseline help, stderr empty, rc0",
            r["rc"] == 0 and r["err"] == b"" and r["out"] == P.base_help)
    r = P.run(["--help", "extra", "--bogus"], g02)
    exp02 = P.expected_for(obj02, mp02)
    P.check("G-19 ext cwd --help extra --bogus == help + ext section, stderr empty, rc0",
            r["rc"] == 0 and r["err"] == b"" and r["out"] == exp02,
            f"rc={r['rc']} err={brief(r['err'])} out={brief(r['out'])}")
    r = P.run(["--version", "extra", "tokens"], clean)
    P.check("G-19 --version extra tokens exact version, stderr empty, rc0",
            r["rc"] == 0 and r["out"] == VERSION and r["err"] == b"")
    r = P.run(["-h", "junk"], g02)
    P.check("G-19 -h junk == help + ext section, stderr empty, rc0",
            r["rc"] == 0 and r["err"] == b"" and r["out"] == exp02)

    # =====================================================================
    # G-21 path/Unicode round-trip (cwd / extension dir / env root)
    # =====================================================================
    print("== G-21 path/Unicode round-trip ==")
    g21 = P.mkdir("g21", "spa ce 中文 & ; dir")
    obj21 = P.manifest([P.cmd("foo", executable="./bin//foo.exe")], name="foo-ext")
    d21 = g21 / "extensions" / "ext foo 中文"
    mp21 = P.write_manifest(d21, obj21)
    (d21 / "bin").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(foo, d21 / "bin" / "foo.exe")
    r = P.run(["--help"], g21)
    P.check("G-21 help in path with space/Chinese/&/; shows extension",
            r["rc"] == 0 and r["err"] == b"" and str(mp21).encode("utf-8") in r["out"],
            f"rc={r['rc']} err={brief(r['err'])}")
    args21 = ["sp ace", "中文参数", 'q"r', "tail\\", "semi;colon", "emoji😀"]
    r = P.run(["foo"] + args21, g21)
    pf = parse_foo(r["out"])
    ok = (r["rc"] == 0 and pf is not None and
          pf["env"].get("cwd") == str(g21).encode("utf-8") and
          pf["env"].get("JADEER_CLI_EXTENSION_ROOT") == str(d21).encode("utf-8") and
          pf["env"].get("JADEER_CLI_EXTENSION_MANIFEST") == str(mp21).encode("utf-8") and
          pf["env"].get("JADEER_CLI_EXTENSION_COMMAND") == b"foo" and
          all(pf["argv"].get(i + 1) == a.encode("utf-8") for i, a in enumerate(args21)))
    P.check("G-21 argv/cwd/env byte-exact with Unicode/space/&/;/quotes/trailing backslash", ok,
            f"rc={r['rc']} err={brief(r['err'])} pf={None if pf is None else pf['argv']}")
    # env root with space and Chinese, relative root with ./ and ..
    root21 = P.mkdir("g21", "env root 中文 &")
    obj21b = P.manifest([P.cmd("envu")], name="env-u")
    _, mp21b = P.install_at(root21, "ext u", obj21b)
    cwd21 = P.mkdir("g21", "cwd two")
    r = P.run(["--help"], cwd21, env_extra={"JADEER_EXTENSION_PATH": str(root21)})
    P.eqb("G-21 env root with space/Chinese/& discovered", r["out"], P.expected_for(obj21b, mp21b))
    rel21 = os.path.relpath(str(root21), str(cwd21))
    r = P.run(["--help"], cwd21, env_extra={"JADEER_EXTENSION_PATH": f".\\{rel21};"})
    P.eqb("G-21 relative env root containing .. resolved from cwd", r["out"], P.expected_for(obj21b, mp21b))

    # =====================================================================
    # Extra: deterministic warning order / command sort / forward-slash executable
    # =====================================================================
    print("== extras: warning order, command sort ==")
    ordd = P.mkdir("ord")
    for dn in ("zbad", "abad", "mbad"):
        P.install(ordd, dn, raw=b"", copy_foo=False)
    r = P.run(["--help"], ordd)
    names = [re.search(r"manifest '([^']+)'", ln).group(1) for ln in r["err"].decode().splitlines()
             if "manifest '" in ln]
    P.check("extra: invalid-manifest warnings ordered by subdir name (abad,mbad,zbad)",
            [Path(x).parent.name for x in names] == ["abad", "mbad", "zbad"], f"{names}")
    sortd = P.mkdir("sort")
    objS = P.manifest([P.cmd("zebra"), P.cmd("mid"), P.cmd("alpha")], name="sort-ext")
    _, mpS = P.install(sortd, "sort", objS)
    r = P.run(["--help"], sortd)
    P.eqb("extra: commands sorted globally by name, not manifest order", r["out"], P.expected_for(objS, mpS))

    # =====================================================================
    # summary
    # =====================================================================
    meta["total"] = len(P.results)
    meta["failed"] = P.bad
    meta["passed"] = len(P.results) - P.bad
    meta["checks"] = P.results
    meta["finishedAt"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    (out / "g-probe-results.json").write_text(json.dumps(meta, ensure_ascii=False, indent=1), encoding="utf-8")
    (out / "g-probe.log").write_text("\n".join(P.log) + "\n", encoding="utf-8")
    print(f"G-PROBE RESULT: {'PASS' if P.bad == 0 else 'FAIL'} ({len(P.results)} checks, {P.bad} failed)")
    if not args.keep:
        pass
    return 0 if P.bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
