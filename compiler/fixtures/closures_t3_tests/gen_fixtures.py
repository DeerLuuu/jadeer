#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""t3: generate run-level closure fixtures from the frozen oracle probe corpus.

Reads docs/probes/closures/cases.json and writes, for every positive run probe
(parity run 56 + ext run 69 = 125):

  compiler/fixtures/closures_t3_<id>.jde            (single source probes)
  compiler/fixtures/closures_t3_<id>/<file>         (project probes, 10 dirs)

plus compiler/fixtures/closures_t3_tests/manifest.json with the expected
stdout/exit for the native toolchain (ext probes use native_expect; parity
probes use the oracle expect).  Nothing here executes a compiler.
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FIXTURES = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(FIXTURES))
CASES = os.path.join(ROOT, "docs", "probes", "closures", "cases.json")


def main():
    with open(CASES, encoding="utf-8") as handle:
        cases = json.load(handle)["cases"]
    items = []
    written = 0
    for case in cases:
        if case.get("mode") != "run":
            continue
        if case.get("native") not in ("parity", "ext"):
            continue
        if case["native"] == "ext":
            expect = case.get("native_expect") or {}
            if expect.get("kind") != "run":
                continue
            stdout = expect.get("stdout", "")
            exit_code = expect.get("exit", 0)
        else:
            expect = case.get("expect") or {}
            stdout = expect.get("stdout", "")
            exit_code = expect.get("exit", 0)
        if exit_code != 0:
            raise SystemExit("positive run probe has non-zero expect: " + case["id"])
        name = "closures_t3_" + case["id"]
        if "files" in case and case["files"]:
            target = os.path.join(FIXTURES, name)
            os.makedirs(target, exist_ok=True)
            for fname, text in sorted(case["files"].items()):
                with open(os.path.join(target, fname), "w", encoding="utf-8", newline="\n") as f:
                    f.write(text)
            entry = name + "/main.jde"
            kind = "project"
        else:
            target = os.path.join(FIXTURES, name + ".jde")
            with open(target, "w", encoding="utf-8", newline="\n") as f:
                f.write(case["source"])
            entry = name + ".jde"
            kind = "single"
        written += 1
        items.append({
            "id": case["id"],
            "fixture": entry,
            "kind": kind,
            "group": case.get("group", ""),
            "native": case["native"],
            "exit": exit_code,
            "stdout": stdout,
        })
    extras_path = os.path.join(HERE, "extras.json")
    if os.path.isfile(extras_path):
        with open(extras_path, encoding="utf-8") as handle:
            extras = json.load(handle).get("cases", [])
        for extra in extras:
            if not os.path.isfile(os.path.join(FIXTURES, extra["fixture"])):
                raise SystemExit("extra fixture missing: " + extra["fixture"])
            items.append(extra)
    manifest = {
        "generator": "compiler/fixtures/closures_t3_tests/gen_fixtures.py",
        "source": "docs/probes/closures/cases.json",
        "count": len(items),
        "cases": items,
    }
    with open(os.path.join(HERE, "manifest.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=1)
        f.write("\n")
    print("closures_t3 fixtures generated: %d (%d single, %d project)" % (
        written,
        sum(1 for it in items if it["kind"] == "single"),
        sum(1 for it in items if it["kind"] == "project")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
