#!/usr/bin/env python3
"""t6 independent black-box checks: .jbc v3 format / validator / old-format policy.

This script is a verifier deliverable; it does not modify any runtime source.
It compiles a small self-contained Jadeer program with a fresh `jadeer.exe`,
parses the v3 record stream independently of the C implementation, and drives
the command-line tools with tampered images (version bytes, checksum, opcodes,
CALL_METHOD name constants).

Usage (from the repository root):
  python scripts/verify-jadeer-t6-format.py \
      --current build/t6-verify/current/Release \
      --baseline build/t6-verify/baseline/Release \
      --v2-seed build/v3-bridge/seed-v2.jbc \
      --work build/t6-verify/work

--baseline is optional and is a build of the pre-change HEAD used as a control
(proves that the tampering helper preserves valid v2 images).
"""
from __future__ import annotations

import argparse
import collections
import shutil
import struct
import subprocess
import sys
from pathlib import Path

FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3

SAMPLE = """\
class Base:
    var x: int = 0
    func _init(x: int) -> void:
        self.x = x
    func f(a: int) -> int:
        return self.x + a
    func label() -> String:
        return "Base"

class Derived:
    extends Base
    func _init(x: int) -> void:
        super._init(x)
    func f(a: int) -> int:
        return super.f(a) * 2
    func label() -> String:
        return "Derived"

func main() -> void:
    var d: Derived = Derived.new(10)
    print(String(d.f(5)))
    print(d.label())
    var b: Base = d
    print(String(b.f(1)))
"""

SAMPLE_EXPECTED = "30\nDerived\n22\n"


def fnv1a64(data: bytes) -> int:
    h = FNV_OFFSET
    for byte in data:
        h ^= byte
        h = (h * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return h


def restamp(data: bytearray) -> bytearray:
    """Recompute the trailing FNV-1a checksum after a payload edit."""
    flags = struct.unpack_from("<I", data, 12)[0]
    assert flags & 1, "expected flags.bit0 (checksum) in test images"
    end = len(data) - 8
    struct.pack_into("<Q", data, end, fnv1a64(bytes(data[:end])))
    return data


def parse_image(data: bytes):
    magic = data[:8]
    version, flags, pool_count, root_index, r0, r1 = struct.unpack_from("<IIIIII", data, 8)
    end = len(data) - 8 if (flags & 1) else len(data)
    pos = 32
    recs = []
    for _ in range(pool_count):
        tag = data[pos]
        bl = struct.unpack_from("<I", data, pos + 1)[0]
        recs.append((tag, data[pos + 5:pos + 5 + bl]))
        pos += 5 + bl
    return dict(magic=magic, version=version, flags=flags, pool_count=pool_count,
                root_index=root_index, r0=r0, r1=r1, end=end, pos=pos, recs=recs,
                trailer=struct.unpack_from("<Q", data, end)[0] if (flags & 1) else None)


def parse_fn(body: bytes) -> dict:
    name_ref, arity, local_count = struct.unpack_from("<III", body, 0)
    flags = body[12]
    cc = struct.unpack_from("<I", body, 13)[0]
    p = 17 + 4 * cc
    code_len = struct.unpack_from("<I", body, p)[0]
    p += 4
    code = list(struct.unpack_from("<%dI" % code_len, body, p))
    p += 4 * code_len
    if flags & 2:
        p += 4 * code_len
    ex_count = struct.unpack_from("<I", body, p)[0]
    p += 4 + 20 * ex_count
    if flags & 4:
        p += 4
    return dict(name_ref=name_ref, arity=arity, locals=local_count, flags=flags,
                const_count=cc, code_len=code_len, code=code, ex=ex_count,
                consumed=p, blen=len(body))


def run(cmd: list[str], cwd: Path | None = None, env: dict | None = None) -> subprocess.CompletedProcess:
    import os
    e = os.environ.copy()
    if env:
        e.update(env)
    return subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None,
                          capture_output=True, text=True, encoding="utf-8",
                          errors="replace", env=e)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--current", default="build/t6-verify/current/Release")
    ap.add_argument("--baseline", default="")
    ap.add_argument("--v2-seed", default="build/v3-bridge/seed-v2.jbc")
    ap.add_argument("--work", default="build/t6-verify/work")
    args = ap.parse_args()
    cur = Path(args.current).resolve()
    base = Path(args.baseline).resolve() if args.baseline else None
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)

    jadeer = cur / "jadeer.exe"
    vm = cur / "jadeer-vm.exe"
    jbc = cur / "jadeer-jbc.exe"
    for exe in (jadeer, vm, jbc):
        if not exe.exists():
            print(f"missing {exe}")
            return 2

    checks: list[tuple[str, bool, str]] = []

    def check(name: str, ok: bool, detail: str = "") -> None:
        checks.append((name, ok, detail))
        print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))

    # ---- 1. tool versions / help -------------------------------------------------
    r = run([vm, "--version"]); check("jadeer-vm --version == 0.3.0", r.returncode == 0 and r.stdout.strip() == "jadeer-vm 0.3.0", repr(r.stdout.strip()))
    r = run([jbc, "--version"]); check("jadeer-jbc --version == 0.3.0", r.returncode == 0 and r.stdout.strip() == "jadeer-jbc 0.3.0", repr(r.stdout.strip()))
    r = run([jadeer, "--version"]); check("jadeer --version == 1.0.0 + VM 0.3.0", r.returncode == 0 and r.stdout.splitlines() == ["jadeer 1.0.0", "VM 0.3.0"], repr(r.stdout))

    # ---- 2. fresh compile: v3 header and round trip ------------------------------
    src = work / "hello_t6.jde"
    src.write_text(SAMPLE, encoding="utf-8")
    img = work / "hello_t6_v3.jbc"
    r = run([jadeer, "build", src.name, "-o", img.name], cwd=work)
    check("fresh compiler builds sample", r.returncode == 0 and img.exists(), (r.stdout + r.stderr).strip()[:200])
    data = img.read_bytes()
    im = parse_image(data)
    check("magic == JADEERBC", im["magic"] == b"JADEERBC")
    check("header version == 3", im["version"] == 3)
    check("header flags == 1 (checksum only)", im["flags"] == 1)
    check("header reserved fields == 0", im["r0"] == 0 and im["r1"] == 0)
    check("record stream consumes exactly the payload", im["pos"] == im["end"], f"pos={im['pos']} end={im['end']}")
    check("trailer == FNV-1a(header+records)", im["trailer"] == fnv1a64(data[:im["end"]]))

    r = run([jbc, "validate", img]); check("jadeer-jbc validate v3 exit 0", r.returncode == 0, (r.stdout + r.stderr).strip()[:200])
    r = run([jbc, "info", img]); check("jadeer-jbc info: format v3", r.returncode == 0 and "format: JADEERBC v3" in r.stdout and "flags: checksum" in r.stdout, (r.stdout or r.stderr).strip()[:200])
    r = run([vm, img], cwd=work); check("fresh VM runs fresh v3 image", r.returncode == 0 and r.stdout == SAMPLE_EXPECTED, repr(r.stdout) + " " + r.stderr.strip()[:120])
    r = run([jbc, "validate", img]); check("jadeer-jbc validate v3 determinism", r.returncode == 0)

    # ---- 3. independent opcode census -------------------------------------------
    fn_count = 0
    ops = collections.Counter()
    call_sites = []  # (fn index, code index, unit, fn dict)
    for idx, (tag, body) in enumerate(im["recs"]):
        if tag == 0x0A:
            fn_count += 1
            f = parse_fn(body)
            check(f"fn#{idx} record parses to exact length", f["consumed"] == f["blen"], f"{f['consumed']}/{f['blen']}")
            for ci, unit in enumerate(f["code"]):
                op = unit >> 24
                ops[op] += 1
                if op in (0x4F, 0x50):
                    call_sites.append((idx, ci, unit, f))
    check("sample has CALL_METHOD sites", ops[0x4F] >= 1, f"n={ops[0x4F]}")
    check("sample has CALL_SUPER sites", ops[0x50] >= 1, f"n={ops[0x50]}")
    check("sample has no LOAD_METHOD (0x42)", ops[0x42] == 0)
    check("sample has no LOAD_SUPER (0x43)", ops[0x43] == 0)
    check("only opcodes <= 0x50 in sample", max(ops) <= 0x50, f"max=0x{max(ops):02X}")

    def locate_call(kind: int):
        for idx, ci, unit, f in call_sites:
            if (unit >> 24) == kind:
                return idx, ci, unit, f
        return None

    cm = locate_call(0x4F)
    cs = locate_call(0x50)

    def patch_unit(src_bytes: bytes, fn_idx: int, code_idx: int, new_unit: int) -> bytes:
        # Rebuild only the function record's code unit at the same position by
        # locating it via the independent parser (record layout is fixed-size
        # for code units), then re-stamp the checksum.
        buf = bytearray(src_bytes)
        p = 32
        for i in range(im["pool_count"]):
            tag = buf[p]
            bl = struct.unpack_from("<I", buf, p + 1)[0]
            if i == fn_idx:
                assert tag == 0x0A
                body_off = p + 5
                f = parse_fn(bytes(buf[body_off:body_off + bl]))
                code_off = body_off + 17 + 4 * f["const_count"] + 4 + 4 * code_idx
                struct.pack_into("<I", buf, code_off, new_unit)
                return bytes(restamp(buf))
            p += 5 + bl
        raise AssertionError("function record not found")

    def validate_rejects(label: str, path: Path, expect_vm_load_fail: bool = True) -> None:
        r = run([jbc, "validate", path])
        check(f"{label}: jadeer-jbc validate rejects", r.returncode == 4, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        r = run([vm, path], cwd=work)
        ok = r.returncode == 3 if expect_vm_load_fail else r.returncode != 0
        check(f"{label}: jadeer-vm rejects", ok, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        check(f"{label}: VM stdout stays empty (no partial run)", r.stdout == "", repr(r.stdout[:80]))

    # ---- 4. version gate: 0,1,2,4,65535 -----------------------------------------
    for v in (0, 1, 2, 4, 0xFFFF):
        buf = bytearray(data)
        struct.pack_into("<I", buf, 8, v)
        restamp(buf)
        p = work / f"tamper_version_{v}.jbc"
        p.write_bytes(bytes(buf))
        # "exit-code mapping unchanged": the pre-change tool also mapped a
        # load/BAD_VERSION failure to exit 3 (file or load error), not 4.
        r = run([jbc, "validate", p])
        check(f"version {v}: jbc validate exit 3 + diagnostic", r.returncode == 3 and f"unsupported .jbc version {v}" in r.stderr and "this tool reads .jbc v3 only" in r.stderr, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        r = run([jbc, "info", p])
        check(f"version {v}: jbc info exit 3 + diagnostic", r.returncode == 3 and f"unsupported .jbc version {v}" in r.stderr and "this tool reads .jbc v3 only" in r.stderr, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        r = run([vm, p], cwd=work)
        check(f"version {v}: vm exit 3 + v3-only diagnostic", r.returncode == 3 and f"unsupported .jbc version {v}" in r.stderr and "this runtime reads .jbc v3 only; rebuild the image with the v3 compiler" in r.stderr and r.stdout == "", f"exit={r.returncode} stderr={r.stderr.strip()[:200]}")

    # ---- 5. checksum integrity ---------------------------------------------------
    bad = bytearray(data); bad[-1] ^= 0xFF
    p = work / "tamper_checksum.jbc"; p.write_bytes(bytes(bad))
    r = run([jbc, "validate", p]); check("checksum flip: jbc validate rejects (exit 4)", r.returncode == 4, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
    r = run([vm, p], cwd=work); check("checksum flip: vm rejects (exit 3, no stdout)", r.returncode == 3 and r.stdout == "", f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")

    # ---- 6. V1': 0x51 is reserved in v3 ------------------------------------------
    assert cm is not None
    fn_i, code_i, unit, f = cm
    p = work / "tamper_opcode_51.jbc"
    p.write_bytes(patch_unit(data, fn_i, code_i, (0x51 << 24) | (unit & 0xFFFFFF)))
    validate_rejects("opcode 0x51 (V1')", p)

    # ---- 7. V3': name_ci must be < const_count and point at a STRING -------------
    p = work / "tamper_name_ci_oob.jbc"
    p.write_bytes(patch_unit(data, fn_i, code_i, (unit & 0xFF000000) | 0xFFFF))
    validate_rejects("name_ci=0xFFFF (V3' out of range)", p)

    nonstring_site = None
    for idx, ci, u, fn in call_sites:
        if (u >> 24) != 0x4F:
            continue
        for j in range(fn["const_count"]):
            ref = struct.unpack_from("<I", im["recs"][idx][1], 17 + 4 * j)[0]
            if ref < len(im["recs"]) and im["recs"][ref][0] != 0x04:
                nonstring_site = (idx, ci, u, fn, j, ref, im["recs"][ref][0])
                break
        if nonstring_site:
            break
    if nonstring_site:
        idx, ci, u, fn, j, ref, tag = nonstring_site
        assert idx == fn_i
        # Patch the operand to point name_ci at that non-STRING record while
        # keeping the CALL_METHOD opcode unchanged.
        p = work / "tamper_name_ci_nonstring.jbc"
        p.write_bytes(patch_unit(data, idx, ci, (u & 0xFFFF0000) | j))
        # sanity: same fn/code site
        assert ci == code_i
        validate_rejects(f"name_ci={j} points at tag 0x{tag:02X} (V3' non-string)", p)
    else:
        print("NOTE no CALL_METHOD site with a non-STRING constant was found; V3' non-string case not exercised by black-box sample")

    # ---- 8. genuine v2 seed + freshly built HEAD baseline (control) ---------------
    if args.v2_seed and Path(args.v2_seed).exists():
        seed = Path(args.v2_seed).resolve()
        r = run([jbc, "validate", seed])
        check("genuine old v2 seed: current jbc validate rejects with diagnostic", r.returncode == 3 and "unsupported .jbc version 2" in r.stderr and "this tool reads .jbc v3 only" in r.stderr, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        r = run([vm, seed], cwd=work)
        check("genuine old v2 seed: current VM rejects exit 3", r.returncode == 3 and "this runtime reads .jbc v3 only; rebuild the image with the v3 compiler" in r.stderr and r.stdout == "", f"exit={r.returncode} stderr={r.stderr.strip()[:200]}")
        hdr = seed.read_bytes()[:12]
        check("old seed header version == 2", hdr[:8] == b"JADEERBC" and struct.unpack_from("<I", hdr, 8)[0] == 2, repr(hdr))

    if base is not None:
        bjadeer, bvm, bjbc = (base / "jadeer.exe", base / "jadeer-vm.exe", base / "jadeer-jbc.exe")
        r = run([bjbc, "validate", seed]); check("baseline (HEAD) tool accepts genuine v2 seed (control)", r.returncode == 0, f"exit={r.returncode} {(r.stdout + r.stderr).strip()[:160]}")
        r = run([bjbc, "validate", img])
        check("exit-code mapping control: baseline HEAD tool rejects a v3 image with exit 3 (same as current tool for old versions)", r.returncode == 3, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        benv = {"JADEER_STAGE1": str(seed), "JADEER_VM": str(bvm)}
        bimg = work / "hello_t6_head_v2.jbc"
        r = run([bjadeer, "build", src.name, "-o", bimg.name], cwd=work, env=benv)
        check("baseline HEAD compiler builds sample", r.returncode == 0 and bimg.exists(), (r.stdout + r.stderr).strip()[:200])
        bd = bimg.read_bytes()
        check("baseline HEAD output header version == 2", struct.unpack_from("<I", bd, 8)[0] == 2, f"version={struct.unpack_from('<I', bd, 8)[0]}")
        r = run([bjbc, "validate", bimg]); check("baseline HEAD tool accepts its own v2 image (control)", r.returncode == 0)
        r = run([bjbc, "info", bimg]); check("baseline HEAD tool reports format v2", "format: JADEERBC v2" in r.stdout, (r.stdout or r.stderr).strip()[:160])
        rb = run([bvm, bimg], cwd=work); check("baseline HEAD VM runs its own v2 image (control)", rb.returncode == 0 and rb.stdout == SAMPLE_EXPECTED, repr(rb.stdout) + " " + rb.stderr.strip()[:120])
        r = run([jbc, "validate", bimg]); check("current tool rejects freshly built HEAD v2 image", r.returncode == 3 and "unsupported .jbc version 2" in r.stderr, f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        r = run([vm, bimg], cwd=work); check("current VM rejects freshly built HEAD v2 image", r.returncode == 3 and "unsupported .jbc version 2" in r.stderr and r.stdout == "", f"exit={r.returncode} stderr={r.stderr.strip()[:160]}")
        # semantic cross-check: same sample gives same stdout on both engines
        r2 = run([vm, img], cwd=work)
        check("v2 baseline and v3 current produce identical sample output", rb.stdout == r2.stdout and rb.returncode == r2.returncode == 0)

    failed = [c for c in checks if not c[1]]
    print(f"\n{len(checks) - len(failed)}/{len(checks)} format/validator checks passed; failed={len(failed)}")
    for name, _, detail in failed:
        print("  FAILED:", name, "|", detail)
    return 0 if not failed else 1


if __name__ == "__main__":
    raise SystemExit(main())
