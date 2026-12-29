#!/usr/bin/env python3
"""t4 independent token/isolation/fixed-point scans (R-04/R-05 helpers)."""
import hashlib
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

TOKEN = re.compile(rb"godot|libgodot|gdextension|jadeer-godot|std\.godot|jadeer_godot", re.IGNORECASE)
CMAKE_TOKEN = re.compile(rb"godot|jadeer-godot|extensions/|extensions\\", re.IGNORECASE)
SCAN_ROOTS = ["runtime-native/include", "runtime-native/src", "runtime-native/tools",
              "runtime-native/tests", "compiler/src"]
SCAN_FILES = ["runtime-native/CMakeLists.txt"]


def main():
    repo = Path(__file__).resolve().parent.parent
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else (
        repo / "docs" / "JADEER_CLI_EXTENSION_VERIFICATION_EVIDENCE_2026-12-28" / "regression")
    out.mkdir(parents=True, exist_ok=True)
    res = {"generatedAt": time.strftime("%Y-%m-%dT%H:%M:%S%z"), "tokenHits": [], "cmakeHits": [],
           "binaryGodotHits": [], "scannedFiles": 0, "skippedLarge": [],
           "errors": []}
    files = []
    for rel in SCAN_ROOTS:
        root = repo / rel
        if root.is_file():
            files.append(root)
        elif root.is_dir():
            for p in sorted(root.rglob("*")):
                if p.is_file():
                    files.append(p)
    for rel in SCAN_FILES:
        p = repo / rel
        if p.is_file():
            files.append(p)
    for p in files:
        rel = p.relative_to(repo).as_posix()
        try:
            if p.stat().st_size > 5 * 1024 * 1024:
                res["skippedLarge"].append(rel)
                continue
            data = p.read_bytes()
        except OSError as e:
            res["errors"].append(f"{rel}: {e}")
            continue
        res["scannedFiles"] += 1
        for m in TOKEN.finditer(data):
            line = data.count(b"\n", 0, m.start()) + 1
            snippet = data[max(0, m.start() - 40):m.end() + 40].decode("utf-8", "replace")
            res["tokenHits"].append({"file": rel, "line": line, "match": m.group(0).decode(),
                                     "snippet": snippet})
    # all runtime-native CMakeLists/.cmake files: no extensions/ path, no product token
    cmake_files = []
    for p in sorted((repo / "runtime-native").rglob("*")):
        if p.is_file() and p.name.lower() == "cmakelists.txt" or (p.is_file() and p.suffix.lower() == ".cmake"):
            cmake_files.append(p)
    for p in cmake_files:
        rel = p.relative_to(repo).as_posix()
        try:
            data = p.read_bytes()
        except OSError:
            continue
        for m in CMAKE_TOKEN.finditer(data):
            line = data.count(b"\n", 0, m.start()) + 1
            res["cmakeHits"].append({"file": rel, "line": line, "match": m.group(0).decode("utf-8", "replace")})
    # binary raw byte scan for (?i)godot
    for bn in ("build/Release/jadeer.exe", "build/Release/test_jadeer_cli_extension_foo.exe",
               "build/Release/test_jadeer_cli_extension.exe"):
        p = repo / bn
        if not p.is_file():
            continue
        data = p.read_bytes()
        hits = [m.start() for m in re.finditer(rb"godot", data, re.IGNORECASE)]
        res["binaryGodotHits"].append({"file": bn, "bytes": len(data),
                                       "sha256": hashlib.sha256(data).hexdigest(), "hits": len(hits)})
    # git controls
    def git(*args):
        return subprocess.run(["git", "-C", str(repo)] + list(args), stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE)
    d = git("diff", "HEAD", "--name-only", "--", "runtime-native/src", "compiler", "build/selfhost")
    res["gitDiffProtectedPaths"] = [x for x in d.stdout.decode("utf-8", "replace").splitlines() if x.strip()]
    d2 = git("diff", "--name-only", "--", "runtime-native/src/extension.c")
    res["gitDiffExtensionC"] = [x for x in d2.stdout.decode("utf-8", "replace").splitlines() if x.strip()]
    st = git("status", "--porcelain")
    res["gitStatusCliTaskPaths"] = [ln for ln in st.stdout.decode("utf-8", "replace").splitlines()
                                    if any(k in ln for k in ("runtime-native", "jadeer-cli-extension",
                                                             "sys/cli", "JADEER_CLI_EXTENSION",
                                                             "test-jadeer-cli-extension", "test-jadeer-godot-cli",
                                                             "JADEER_GODOT_CLI", "B03_BOM",
                                                             "scripts/test-jadeer-cli.ps1",
                                                             "scripts/test-jadeer-project-commands.ps1",
                                                             "extensions/jadeer-godot/jadeer-cli-extension.json"))]
    log = git("log", "--oneline", "-3")
    res["gitHead"] = log.stdout.decode("utf-8", "replace").splitlines()
    (out / "scans.json").write_text(json.dumps(res, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"scannedFiles={res['scannedFiles']} skippedLarge={len(res['skippedLarge'])}")
    print(f"tokenHits={len(res['tokenHits'])} cmakeHits={len(res['cmakeHits'])}")
    print(f"binaryGodotHits={res['binaryGodotHits']}")
    print(f"gitDiffProtectedPaths={res['gitDiffProtectedPaths']}")
    print(f"gitDiffExtensionC={res['gitDiffExtensionC']}")
    for h in res["tokenHits"][:20]:
        print("TOKEN", h)
    for h in res["cmakeHits"][:20]:
        print("CMAKE", h)
    return 0


if __name__ == "__main__":
    sys.exit(main())
