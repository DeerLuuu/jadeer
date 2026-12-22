#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Jadeer 自举编译器结构化诊断（--diagnostics-json）回归测试。

契约：docs/JADEER_CLI_DIAGNOSTICS_CONTRACT.md（schemaVersion 1，§5–§7、§9 P-01..P-05）。

运行模式（自举编译器直接调用，不经过 native jadeer 包装）：
  oracle（默认）：由 Rust 参考解释器直接解释执行 compiler/src：
      runtime/target/release/jadeer.exe run compiler/src -- <entry> --emit-jbc <out> --diagnostics-json <json> [--sema-root <root>]
  vm：由 native jadeer-vm 运行一个已构建的 stage1.jbc（必须带 --diagnostics-json 支持）：
      jadeer-vm <stage1.jbc> --entry main --max-steps unlimited --max-depth unlimited --max-stack-slots unlimited --
          <entry> --emit-jbc <out> --diagnostics-json <json> [--sema-root <root>]

用法（仓库根）：
    python tests/diagnostics_json/run_tests.py
    python tests/diagnostics_json/run_tests.py --mode vm --stage1 build/selfhost/stage1.jbc --vm runtime-native/out/build/x64-Debug/jadeer-vm.exe
    python tests/diagnostics_json/run_tests.py --selftest          # 另跑序列化器自测（编译较慢，数分钟）
    python tests/diagnostics_json/run_tests.py project sema        # 只跑名字含给定子串的用例

本脚本只用 Python 标准库；JSON 校验器（validate_document）按 §6.8/§6.9 独立实现：
键序、紧凑规范序列化、UTF-8/无 BOM/仅末尾一个 LF、summary/ok 不变量、span/file 搭配、
code 正则、§6.6 比较器的非降序、各 phase 的键存在性规则。
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
FIX = REPO / "compiler" / "fixtures" / "diagnostics_json"
SELFTEST = HERE / "serializer_selftest.jde"

EMIT_CLASS_MSG = (
    "print argument type 'C' is not supported by dynamic print "
    "(supported: String, int, bool, Null and their nullable String?/int?/bool? forms)"
)

PHASES = ("lex", "parse", "sema", "hir", "lower", "link", "emit")
PHASE_RANK = {p: i for i, p in enumerate(PHASES)}
SEVERITIES = ("error", "warning", "note")
DOC_KEYS = ["schemaVersion", "ok", "entry", "mode", "semaRoot", "module", "summary", "diagnostics"]
SUMMARY_KEYS = ["errors", "warnings", "notes", "total"]
DIAG_REQUIRED = ["severity", "phase", "code", "message", "module"]
DIAG_OPTIONAL = ["file", "span"]
SPAN_KEYS = ["startLine", "startColumn", "endLine", "endColumn"]
CODE_RE = re.compile(r"^[A-Za-z][A-Za-z0-9_()]*$")


class ContractError(AssertionError):
    pass


# ---------------------------------------------------------------------------
# 独立 JSON 契约校验器（§6.8 / §6.9）
# ---------------------------------------------------------------------------

def _jstr(s):
    # Python 的 ensure_ascii=False 转义规则与 §6.7 一致：
    #   " -> \"   \ -> \\   \b \f \n \r \t 用短转义   其余 <0x20 -> \u00xx（小写）
    #   非 ASCII、'/'、U+007F、U+2028/U+2029 原样输出。
    return json.dumps(s, ensure_ascii=False)


def _is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def canonical_diag(d):
    parts = [
        '{"severity":' + _jstr(d["severity"]),
        ',"phase":' + _jstr(d["phase"]),
        ',"code":' + _jstr(d["code"]),
        ',"message":' + _jstr(d["message"]),
        ',"module":' + _jstr(d["module"]),
    ]
    if "file" in d:
        parts.append(',"file":' + _jstr(d["file"]))
    if "span" in d:
        s = d["span"]
        parts.append(
            ',"span":{"startLine":%d,"startColumn":%d,"endLine":%d,"endColumn":%d}'
            % (s["startLine"], s["startColumn"], s["endLine"], s["endColumn"])
        )
    parts.append("}")
    return "".join(parts)


def canonical_doc(d):
    s = d["summary"]
    return (
        '{"schemaVersion":%d,"ok":%s,"entry":%s,"mode":%s,"semaRoot":%s,"module":%s,'
        '"summary":{"errors":%d,"warnings":%d,"notes":%d,"total":%d},"diagnostics":[%s]}'
        % (
            d["schemaVersion"],
            "true" if d["ok"] else "false",
            _jstr(d["entry"]),
            _jstr(d["mode"]),
            "null" if d["semaRoot"] is None else _jstr(d["semaRoot"]),
            _jstr(d["module"]),
            s["errors"], s["warnings"], s["notes"], s["total"],
            ",".join(canonical_diag(x) for x in d["diagnostics"]),
        )
    )


def sort_key(d):
    """§6.6 比较键（无 span 时四项跳过）。"""
    span = d.get("span")
    if span is None:
        span_key = (1, 0, 0, 0, 0)
    else:
        span_key = (0, span["startLine"], span["startColumn"], span["endLine"], span["endColumn"])
    return (
        0 if d["module"] != "" else 1,
        d["module"].encode("utf-8"),
        span_key[0],
        span_key[1], span_key[2], span_key[3], span_key[4],
        PHASE_RANK[d["phase"]],
        d["code"].encode("utf-8"),
        d["message"].encode("utf-8"),
    )


def _reject_duplicate_keys(pairs):
    out = {}
    for k, v in pairs:
        if k in out:
            raise ContractError("duplicate object key: %r" % (k,))
        out[k] = v
    return out


def validate_document(raw, label="document"):
    """校验一份诊断文档的字节与全部 schema/不变量；返回解析后的 dict。"""
    if not isinstance(raw, (bytes, bytearray)):
        raise ContractError("%s: raw document must be bytes" % label)
    raw = bytes(raw)
    if raw.startswith(b"\xef\xbb\xbf"):
        raise ContractError("%s: document starts with a UTF-8 BOM" % label)
    if not raw.endswith(b"\n"):
        raise ContractError("%s: document does not end with LF" % label)
    if raw.count(b"\n") != 1:
        raise ContractError("%s: document must contain exactly one LF byte (at the end); found %d" % (label, raw.count(b"\n")))
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ContractError("%s: document is not valid UTF-8: %s" % (label, exc))
    try:
        d = json.loads(text, object_pairs_hook=_reject_duplicate_keys)
    except ContractError:
        raise
    except Exception as exc:
        raise ContractError("%s: not valid JSON: %s" % (label, exc))
    if not isinstance(d, dict):
        raise ContractError("%s: top-level JSON value is not an object" % label)

    # ---- 顶层键序 / 字段类型 ----
    if list(d.keys()) != DOC_KEYS:
        raise ContractError("%s: top-level keys/order mismatch: %r" % (label, list(d.keys())))
    if not _is_int(d["schemaVersion"]) or d["schemaVersion"] != 1:
        raise ContractError("%s: schemaVersion must be integer 1" % label)
    if not isinstance(d["ok"], bool):
        raise ContractError("%s: ok must be boolean" % label)
    if not isinstance(d["entry"], str):
        raise ContractError("%s: entry must be string" % label)
    if d["mode"] not in ("single", "project"):
        raise ContractError("%s: bad mode %r" % (label, d["mode"]))
    if d["mode"] == "single":
        if d["semaRoot"] is not None:
            raise ContractError("%s: single mode must have semaRoot null" % label)
    else:
        if not isinstance(d["semaRoot"], str):
            raise ContractError("%s: project mode must have string semaRoot" % label)
    if not isinstance(d["module"], str):
        raise ContractError("%s: module must be string" % label)

    s = d["summary"]
    if not isinstance(s, dict) or list(s.keys()) != SUMMARY_KEYS:
        raise ContractError("%s: summary keys/order mismatch: %r" % (label, list(s.keys()) if isinstance(s, dict) else s))
    for k in SUMMARY_KEYS:
        if not _is_int(s[k]) or s[k] < 0:
            raise ContractError("%s: summary.%s must be a non-negative integer, got %r" % (label, k, s[k]))

    ds = d["diagnostics"]
    if not isinstance(ds, list):
        raise ContractError("%s: diagnostics must be an array" % label)

    counts = {"error": 0, "warning": 0, "note": 0}
    for i, diag in enumerate(ds):
        where = "%s: diagnostics[%d]" % (label, i)
        if not isinstance(diag, dict):
            raise ContractError("%s: not an object" % where)
        keys = list(diag.keys())
        for k in DIAG_REQUIRED:
            if k not in diag:
                raise ContractError("%s: missing required key %r" % (where, k))
        for k in keys:
            if k not in DIAG_REQUIRED + DIAG_OPTIONAL:
                raise ContractError("%s: unknown key %r" % (where, k))
        req_present = [k for k in keys if k in DIAG_REQUIRED]
        if req_present != DIAG_REQUIRED:
            raise ContractError("%s: required keys out of order: %r" % (where, keys))
        opt_present = [k for k in keys if k in DIAG_OPTIONAL]
        expected_opt = [k for k in DIAG_OPTIONAL if k in diag]
        if opt_present != expected_opt:
            raise ContractError("%s: optional keys out of order: %r" % (where, keys))

        sev = diag["severity"]
        if sev not in SEVERITIES:
            raise ContractError("%s: invalid severity %r" % (where, sev))
        counts[sev] += 1
        phase = diag["phase"]
        if phase not in PHASES:
            raise ContractError("%s: invalid phase %r" % (where, phase))
        code = diag["code"]
        if not isinstance(code, str) or len(code) == 0 or CODE_RE.match(code) is None:
            raise ContractError("%s: invalid code %r" % (where, code))
        msg = diag["message"]
        if not isinstance(msg, str) or len(msg) == 0:
            raise ContractError("%s: message must be a non-empty string" % where)
        if not isinstance(diag["module"], str):
            raise ContractError("%s: module must be a string" % where)
        if "file" in diag and not isinstance(diag["file"], str):
            raise ContractError("%s: file must be a string when present" % where)
        if "span" in diag:
            if "file" not in diag:
                raise ContractError("%s: span present without file" % where)
            sp = diag["span"]
            if not isinstance(sp, dict) or list(sp.keys()) != SPAN_KEYS:
                raise ContractError("%s: span keys/order mismatch: %r" % (where, list(sp.keys()) if isinstance(sp, dict) else sp))
            for k in SPAN_KEYS:
                if not _is_int(sp[k]) or sp[k] < 1:
                    raise ContractError("%s: span.%s must be an integer >= 1, got %r" % (where, k, sp[k]))
            if (sp["startLine"], sp["startColumn"]) > (sp["endLine"], sp["endColumn"]):
                raise ContractError("%s: span start is after span end" % where)

    # ---- 文档级不变量 ----
    if s["errors"] != counts["error"] or s["warnings"] != counts["warning"] or s["notes"] != counts["note"]:
        raise ContractError("%s: summary counts %r do not match severity counts %r" % (label, s, counts))
    if s["total"] != len(ds):
        raise ContractError("%s: summary.total (%d) != len(diagnostics) (%d)" % (label, s["total"], len(ds)))
    if s["total"] != s["errors"] + s["warnings"] + s["notes"]:
        raise ContractError("%s: summary.total != errors+warnings+notes" % label)
    if d["ok"] != (s["errors"] == 0):
        raise ContractError("%s: ok (%r) != (summary.errors == 0) (errors=%d)" % (label, d["ok"], s["errors"]))

    # ---- 特定 phase 的键存在性（§5.4 / §6.9 #8） ----
    for i, diag in enumerate(ds):
        where = "%s: diagnostics[%d]" % (label, i)
        phase = diag["phase"]
        if phase in ("lex", "parse", "sema"):
            if not diag.get("file"):
                raise ContractError("%s: %s diagnostic must carry a non-empty file" % (where, phase))
            if diag["module"] == "" and d["module"] != "":
                raise ContractError("%s: %s diagnostic has empty module but document module is %r" % (where, phase, d["module"]))
        if phase in ("emit", "link"):
            if "file" in diag or "span" in diag:
                raise ContractError("%s: %s diagnostic must not carry file/span" % (where, phase))
            if diag["module"] != "":
                raise ContractError("%s: %s diagnostic must have module \"\"" % (where, phase))
        if diag["code"] == "EntryOutsideSemaRoot":
            if phase != "hir" or diag["module"] != "" or "file" in diag or "span" in diag:
                raise ContractError("%s: EntryOutsideSemaRoot must be hir/module=\"\"/no file/no span" % where)

    # ---- §6.6 排序（非降序） ----
    keys = [sort_key(x) for x in ds]
    for i in range(1, len(keys)):
        if keys[i - 1] > keys[i]:
            raise ContractError(
                "%s: diagnostics not sorted per §6.6 at index %d: %r > %r"
                % (label, i, keys[i - 1], keys[i])
            )

    # ---- §6.1 规范序列化：逐字节等于独立构造的紧凑单行 + LF ----
    canon = canonical_doc(d) + "\n"
    if canon.encode("utf-8") != raw:
        # 给出首个差异位置方便定位
        cb = canon.encode("utf-8")
        n = min(len(cb), len(raw))
        pos = next((k for k in range(n) if cb[k] != raw[k]), n)
        raise ContractError(
            "%s: document bytes differ from the canonical serialization at byte %d (raw len %d, canonical len %d)"
            % (label, pos, len(raw), len(cb))
        )
    return d


# ---------------------------------------------------------------------------
# 进程运行器
# ---------------------------------------------------------------------------

class RunResult:
    def __init__(self, argv, rc, stdout, stderr):
        self.argv = argv
        self.rc = rc
        self.stdout = stdout
        self.stderr = stderr

    def __repr__(self):
        return "RunResult(rc=%r, stdout=%r, stderr=%r)" % (self.rc, self.stdout[-300:], self.stderr[-300:])


class Runner:
    def __init__(self, mode, oracle=None, vm=None, stage1=None):
        self.mode = mode
        self.oracle = oracle
        self.vm = vm
        self.stage1 = stage1
        self.env = os.environ.copy()
        if mode == "oracle":
            # 与 scripts/selfhost-bootstrap.ps1 相同的参考解释器预算放大（整编译器/项目模式
            # 远超默认 10,000,000 步）。
            self.env.setdefault("JADEER_MAX_STEPS", "100000000000")
            self.env.setdefault("JADEER_MAX_HEAP_OBJECTS", "20000000")
            self.env.setdefault("JADEER_MAX_HEAP_ARRAYS", "20000000")
            self.env.setdefault("JADEER_MAX_HEAP_DICTIONARIES", "2000000")
            self.env.setdefault("JADEER_MAX_HEAP_SETS", "1000000")
            self.env.setdefault("JADEER_MAX_CALL_DEPTH", "4096")

    def compiler_argv(self, args):
        if self.mode == "oracle":
            return [str(self.oracle), "run", "compiler/src", "--"] + [str(a) for a in args]
        return [
            str(self.vm), str(self.stage1),
            "--entry", "main", "--max-steps", "unlimited", "--max-depth", "unlimited",
            "--max-stack-slots", "unlimited", "--",
        ] + [str(a) for a in args]

    def run_compiler(self, args, cwd=REPO):
        argv = self.compiler_argv(args)
        cp = subprocess.run(argv, cwd=str(cwd), capture_output=True, env=self.env)
        return RunResult(argv, cp.returncode, cp.stdout.decode("utf-8", "replace"), cp.stderr.decode("utf-8", "replace"))

    def run_vm_program(self, jbc, extra=None):
        argv = [str(self.vm), str(jbc), "--entry", "main"] + [str(a) for a in (extra or [])]
        cp = subprocess.run(argv, cwd=str(REPO), capture_output=True)
        return RunResult(argv, cp.returncode, cp.stdout.decode("utf-8", "replace"), cp.stderr.decode("utf-8", "replace"))


def _compare_doc(actual, expected, label):
    """expected 用契约键序的 dict 表示（Python dict 顺序 = 契约顺序）；给出精确差异。"""
    if actual != expected:
        raise ContractError("%s: document mismatch\n--- expected ---\n%s\n--- actual ---\n%s" % (
            label, json.dumps(expected, ensure_ascii=False, indent=1), json.dumps(actual, ensure_ascii=False, indent=1)))
    # 键序也必须一致
    if not _same_key_order(actual, expected):
        raise ContractError("%s: key order mismatch (expected contract order)" % label)


def _same_key_order(a, b):
    if isinstance(a, dict) and isinstance(b, dict):
        if list(a.keys()) != list(b.keys()):
            return False
        return all(_same_key_order(a[k], b[k]) for k in a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(_same_key_order(x, y) for x, y in zip(a, b))
    return True


def diag(severity, phase, code, message, module, file=None, span=None):
    """按契约键序构造期望诊断 dict。"""
    d = {"severity": severity, "phase": phase, "code": code, "message": message, "module": module}
    if file is not None:
        d["file"] = file
    if span is not None:
        d["span"] = {"startLine": span[0], "startColumn": span[1], "endLine": span[2], "endColumn": span[3]}
    return d


def doc(ok, entry, mode, sema_root, module, diagnostics):
    s = {"errors": 0, "warnings": 0, "notes": 0, "total": len(diagnostics)}
    for d in diagnostics:
        s[{"error": "errors", "warning": "warnings", "note": "notes"}[d["severity"]]] += 1
    return {
        "schemaVersion": 1, "ok": ok, "entry": entry, "mode": mode, "semaRoot": sema_root,
        "module": module, "summary": s, "diagnostics": diagnostics,
    }


class Ctx:
    def __init__(self, runner, workdir, keep=False):
        self.runner = runner
        self.work = Path(workdir)
        self.keep = keep
        self.seq = 0
        self.failures = []
        self.passes = 0

    def subdir(self, tag):
        self.seq += 1
        p = self.work / ("%s-%03d" % (tag, self.seq))
        p.mkdir(parents=True, exist_ok=True)
        return p

    def copy_fixture(self, name, tag=None):
        d = self.subdir(tag or ("copy-" + name))
        src = FIX / name
        dst = d / name
        if src.is_dir():
            shutil.copytree(src, dst)
        else:
            shutil.copyfile(src, dst)
        return dst

    def run_emit(self, entry, sema_root=None, tag="emit", pre_jbc=None, pre_json=None, extra=None):
        """调用编译器 --emit-jbc/--diagnostics-json；返回 (RunResult, jbc_path, json_path)。"""
        d = self.subdir(tag)
        jbc = d / "out.jbc"
        dj = d / "diag.json"
        if pre_jbc is not None:
            jbc.write_bytes(pre_jbc)
        if pre_json is not None:
            dj.write_bytes(pre_json)
        args = [str(entry), "--emit-jbc", str(jbc), "--diagnostics-json", str(dj)]
        if sema_root is not None:
            args += ["--sema-root", str(sema_root)]
        if extra:
            args += [str(x) for x in extra]
        r = self.runner.run_compiler(args)
        return r, jbc, dj

    def emit_and_validate(self, entry, sema_root=None, tag="emit", pre_jbc=None, pre_json=None):
        r, jbc, dj = self.run_emit(entry, sema_root, tag, pre_jbc, pre_json)
        if r.rc != 0:
            raise ContractError("compiler process exited %d (expected 0 from the VM; stderr: %r)" % (r.rc, r.stderr[-500:]))
        if not dj.exists():
            raise ContractError("diagnostics JSON was not written (stdout tail: %r)" % (r.stdout[-400:],))
        raw = dj.read_bytes()
        dv = validate_document(raw, "%s [%s]" % (tag, entry))
        return r, jbc, raw, dv


# ---------------------------------------------------------------------------
# 测试用例
# ---------------------------------------------------------------------------

TESTS = []


def test(fn):
    TESTS.append((fn.__name__, fn))
    return fn


def _expect_doc(dv, expected, label):
    _compare_doc(dv, expected, label)


@test
def test_single_success(ctx):
    entry = FIX / "hello.jde"
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-ok")
    expected = doc(True, str(entry), "single", None, "hello", [])
    _expect_doc(dv, expected, "single success")
    if not jbc.exists() or jbc.stat().st_size == 0:
        raise ContractError("success must write a non-empty .jbc")
    for needle in ("SEMA: diagnostics 0", "JBC: wrote", str(jbc)):
        if needle not in r.stdout:
            raise ContractError("stdout missing %r (stdout=%r)" % (needle, r.stdout[-400:]))
    if "JBC: skipped" in r.stdout:
        raise ContractError("successful compile must not print JBC: skipped")


@test
def test_single_success_replaces_existing_json(ctx):
    entry = FIX / "hello.jde"
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-ok-overwrite",
                                            pre_jbc=b"OLD-BYTE-CODE", pre_json=b'{"schemaVersion":0,"stale":true}\n')
    _expect_doc(dv, doc(True, str(entry), "single", None, "hello", []), "success overwrite")
    if not jbc.exists() or jbc.stat().st_size == 0:
        raise ContractError("success must replace the .jbc image")
    if jbc.read_bytes() == b"OLD-BYTE-CODE":
        raise ContractError("successful build must replace the old .jbc")


@test
def test_single_sema_failure(ctx):
    entry = FIX / "sema_undefined.jde"
    expected_diag = diag("error", "sema", "UndefinedName", "undefined name 'undefined_name'", "sema_undefined",
                         str(entry), (2, 11, 2, 25))
    expected = doc(False, str(entry), "single", None, "sema_undefined", [expected_diag])
    # 不存在的 .jbc：失败后仍不存在
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-sema")
    _expect_doc(dv, expected, "single sema failure")
    if jbc.exists():
        raise ContractError("failed compile must not create the .jbc")
    if "JBC: skipped due to Sema diagnostics" not in r.stdout:
        raise ContractError("existing human stdout line missing")
    if "  SEMA ERROR: UndefinedName undefined name 'undefined_name' 2 11" not in r.stdout:
        raise ContractError("existing SEMA ERROR line missing")


@test
def test_single_sema_failure_keeps_existing_jbc(ctx):
    entry = FIX / "sema_undefined.jde"
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-sema-keep", pre_jbc=b"SENTINEL")
    if jbc.read_bytes() != b"SENTINEL":
        raise ContractError("failed compile must leave an existing .jbc byte-identical")
    _expect_doc(dv, doc(False, str(entry), "single", None, "sema_undefined", [
        diag("error", "sema", "UndefinedName", "undefined name 'undefined_name'", "sema_undefined",
             str(entry), (2, 11, 2, 25))
    ]), "single sema failure with sentinel")


@test
def test_single_lex_failure(ctx):
    entry = FIX / "lex_unterminated.jde"
    diags = [
        diag("error", "lex", "UnterminatedString", "unterminated string literal", "lex_unterminated",
             str(entry), (2, 21, 2, 26)),
        diag("error", "parse", "ExpectedExpression", "expected expression", "lex_unterminated",
             str(entry), (2, 21, 2, 26)),
        diag("error", "parse", "ExpectedExpression", "expected expression", "lex_unterminated",
             str(entry), (2, 21, 2, 26)),
    ]
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-lex")
    _expect_doc(dv, doc(False, str(entry), "single", None, "lex_unterminated", diags), "single lex failure")
    if jbc.exists():
        raise ContractError("lex failure must not create the .jbc")
    if "  LEX ERROR: UnterminatedString unterminated string literal 2 21" not in r.stdout:
        raise ContractError("existing LEX ERROR stdout line missing")
    if "SEMA/HIR/JBC: skipped due to lex/parse errors" not in r.stdout:
        raise ContractError("existing skip line missing")


@test
def test_single_parse_failure(ctx):
    entry = FIX / "parse_expected_token.jde"
    diags = [diag("error", "parse", "ExpectedToken", "expected token", "parse_expected_token",
                  str(entry), (1, 20, 2, 1))]
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-parse")
    _expect_doc(dv, doc(False, str(entry), "single", None, "parse_expected_token", diags), "single parse failure")
    if jbc.exists():
        raise ContractError("parse failure must not create the .jbc")


@test
def test_single_emit_failure(ctx):
    entry = FIX / "emit_print_class.jde"
    diags = [diag("error", "emit", "EmitError", EMIT_CLASS_MSG, "")]
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-emit")
    _expect_doc(dv, doc(False, str(entry), "single", None, "emit_print_class", diags), "single emit failure")
    if jbc.exists():
        raise ContractError("emit failure must not create the .jbc")
    d = dv["diagnostics"][0]
    if "file" in d or "span" in d:
        raise ContractError("emit error must not fabricate a file/span")
    if "JBC: errors 1" not in r.stdout or "  JBC ERROR: " + EMIT_CLASS_MSG not in r.stdout:
        raise ContractError("existing JBC ERROR stdout lines missing")


@test
def test_single_print_float_now_supported(ctx):
    # batch1 t4：print(float) 已合法（§6.2），原 emit 负例 emit_print_float.jde 改为成功用例。
    entry = FIX / "emit_print_float.jde"
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="single-float")
    _expect_doc(dv, doc(True, str(entry), "single", None, "emit_print_float", []), "single float print success")
    if "JBC: wrote" not in r.stdout or "JBC: errors" in r.stdout:
        raise ContractError("print(float) should emit without JBC errors; stdout tail=%r" % (r.stdout[-300:],))
    if not jbc.exists() or jbc.stat().st_size == 0:
        raise ContractError("print(float) must write a non-empty .jbc")
    pr = ctx.runner.run_vm_program(jbc)
    if pr.rc != 0 or pr.stdout != "1.5\n":
        raise ContractError("print(float) should print 1.5; rc=%r stdout=%r stderr=%r" % (
            pr.rc, pr.stdout, pr.stderr[-300:]))


@test
def test_determinism(ctx):
    for entry, tag in ((FIX / "hello.jde", "det-ok"), (FIX / "sema_undefined.jde", "det-fail"),
                       (FIX / "emit_print_class.jde", "det-emit")):
        a = ctx.run_emit(entry, tag=tag + "-a")[2].read_bytes()
        b = ctx.run_emit(entry, tag=tag + "-b")[2].read_bytes()
        validate_document(a, tag + "-a")
        validate_document(b, tag + "-b")
        if a != b:
            raise ContractError("%s: two identical runs produced different document bytes" % tag)


@test
def test_project_sema_failure(ctx):
    proj = ctx.copy_fixture("proj")
    entry = proj / "app" / "main.jde"
    root = proj
    util_file = str(root).replace("\\", "/") + "/lib/util.jde"
    expected_diags = [diag("error", "sema", "UndefinedName", "undefined name 'missing_var'", "lib.util",
                           util_file, (2, 12, 2, 23))]
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=root, tag="proj-sema")
    _expect_doc(dv, doc(False, str(entry), "project", str(root), "app.main", expected_diags), "project sema")
    if jbc.exists():
        raise ContractError("project sema failure must not create the .jbc")
    if "  SEMA ERROR: lib.util UndefinedName undefined name 'missing_var' 2 12" not in r.stdout:
        raise ContractError("existing project SEMA ERROR line missing")
    if "JBC: skipped due to Sema diagnostics" not in r.stdout:
        raise ContractError("existing project skip line missing")


@test
def test_project_success_and_run(ctx):
    proj = ctx.copy_fixture("proj")
    util = proj / "lib" / "util.jde"
    util.write_text(util.read_text(encoding="utf-8").replace("missing_var", "42"), encoding="utf-8")
    entry = proj / "app" / "main.jde"
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=proj, tag="proj-ok")
    _expect_doc(dv, doc(True, str(entry), "project", str(proj), "app.main", []), "project success")
    if not jbc.exists() or jbc.stat().st_size == 0:
        raise ContractError("project success must write a non-empty .jbc")
    pr = ctx.runner.run_vm_program(jbc)
    if pr.rc != 0 or pr.stdout != "42\n":
        raise ContractError("compiled project .jbc should print 42; rc=%r stdout=%r stderr=%r" % (pr.rc, pr.stdout, pr.stderr[-300:]))


@test
def test_entry_outside_sema_root(ctx):
    entry = FIX / "outside.jde"
    root = FIX / "proj"
    expected_diags = [diag("error", "hir", "EntryOutsideSemaRoot",
                           "entry file is not under --sema-root: " + str(entry), "")]
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=root, tag="outside")
    _expect_doc(dv, doc(False, str(entry), "project", str(root), "", expected_diags), "entry outside sema root")
    if jbc.exists():
        raise ContractError("EntryOutsideSemaRoot must not create the .jbc")
    if "JBC: skipped: entry file is not under --sema-root: " + str(entry) not in r.stdout:
        raise ContractError("existing JBC skip line missing")
    d = dv["diagnostics"][0]
    if set(d.keys()) != {"severity", "phase", "code", "message", "module"}:
        raise ContractError("EntryOutsideSemaRoot must have exactly the 5 required keys")


@test
def test_import_cycle_has_no_span(ctx):
    cyc = ctx.copy_fixture("cyc")
    entry = cyc / "a.jde"
    expected_diags = [diag("error", "sema", "ImportCycle", "circular import involving 'a'", "a",
                           str(cyc).replace("\\", "/") + "/a.jde")]
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=cyc, tag="cycle")
    _expect_doc(dv, doc(False, str(entry), "project", str(cyc), "a", expected_diags), "import cycle")
    if "span" in dv["diagnostics"][0]:
        raise ContractError("ImportCycle placeholder span must be omitted")
    if b'"startLine":1,"startColumn":1,"endLine":1,"endColumn":1' in raw:
        raise ContractError("placeholder span leaked into the document bytes")
    if jbc.exists():
        raise ContractError("ImportCycle must not create the .jbc")


@test
def test_project_dependency_lex_error_restores_phase_and_code(ctx):
    proj = ctx.copy_fixture("proj")
    util = proj / "lib" / "util.jde"
    util.write_text('func helper() -> int:\n    return "oops\n', encoding="utf-8", newline="\n")
    entry = proj / "app" / "main.jde"
    util_file = str(proj).replace("\\", "/") + "/lib/util.jde"
    diags = [
        diag("error", "lex", "UnterminatedString", "unterminated string literal", "lib.util", util_file, (2, 12, 2, 17)),
        diag("error", "parse", "ExpectedExpression", "expected expression", "lib.util", util_file, (2, 12, 2, 17)),
        diag("error", "parse", "ExpectedExpression", "expected expression", "lib.util", util_file, (2, 12, 2, 17)),
    ]
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=proj, tag="proj-deplex")
    _expect_doc(dv, doc(False, str(entry), "project", str(proj), "app.main", diags), "project dependency lex error")
    codes = [d["code"] for d in dv["diagnostics"]]
    if "Lexical" in codes:
        raise ContractError("project dependency lex diagnostic must keep the original code, not 'Lexical'")
    if "  SEMA ERROR: lib.util Lexical unterminated string literal 2 12" not in r.stdout:
        raise ContractError("existing human stdout for dependency lex errors changed (expected the legacy 'Lexical' line)")


@test
def test_project_dependency_parse_error_restores_phase_and_code(ctx):
    proj = ctx.copy_fixture("proj")
    util = proj / "lib" / "util.jde"
    util.write_text("func helper() -> int:\n    return (\n", encoding="utf-8", newline="\n")
    entry = proj / "app" / "main.jde"
    util_file = str(proj).replace("\\", "/") + "/lib/util.jde"
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=proj, tag="proj-depparse")
    phases = [d["phase"] for d in dv["diagnostics"]]
    if "parse" not in phases:
        raise ContractError("project dependency parse error must surface as phase 'parse': %r" % dv["diagnostics"])
    for d in dv["diagnostics"]:
        if d["module"] != "lib.util" or d["file"] != util_file:
            raise ContractError("project dependency diagnostics must be attributed to lib.util: %r" % d)
        if d["phase"] == "parse" and (not d["code"] or d["code"] == "Lexical"):
            raise ContractError("parse diagnostic must keep its original code: %r" % d)
    # 该输入既有 lex (UnclosedDelimiter) 也有 parse 诊断；逐条核对实际集合。
    expected = [
        diag("error", "lex", "UnclosedDelimiter", "unclosed delimiter", "lib.util", util_file, (2, 12, 2, 13)),
        diag("error", "parse", "ExpectedExpression", "expected expression", "lib.util", util_file, (3, 1, 3, 1)),
        diag("error", "parse", "ExpectedToken", "expected ',' or ')'", "lib.util", util_file, (3, 1, 3, 1)),
    ]
    _expect_doc(dv, doc(False, str(entry), "project", str(proj), "app.main", expected), "project dependency parse error")


@test
def test_project_emit_error_is_unattributed(ctx):
    proj = ctx.copy_fixture("proj")
    util = proj / "lib" / "util.jde"
    util.write_text("class C:\n    var x: int = 1\nfunc helper() -> int:\n    print(C.new())\n    return 42\n",
                    encoding="utf-8", newline="\n")
    entry = proj / "app" / "main.jde"
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=proj, tag="proj-emit")
    # 项目模式下类类型名带模块限定（lib.util::C），emit 错误仍不带 module/file/span。
    proj_msg = EMIT_CLASS_MSG.replace("'C'", "'lib.util::C'")
    expected_diags = [diag("error", "emit", "EmitError", proj_msg, "")]
    _expect_doc(dv, doc(False, str(entry), "project", str(proj), "app.main", expected_diags), "project emit error")
    d = dv["diagnostics"][0]
    if "file" in d or "span" in d:
        raise ContractError("project emit errors must not guess a module/file/span")
    if jbc.exists():
        raise ContractError("project emit failure must not create the .jbc")


@test
def test_project_entry_parse_error_short_circuits(ctx):
    # 入口自身有 parse 错误：不加载导入图（import 的 lib.missing 根本不存在），也不产生
    # EntryOutsideSemaRoot；诊断只含入口文件的 lex/parse 诊断，module = 文档级入口模块名。
    proj = ctx.copy_fixture("proj")
    entry = proj / "app" / "main.jde"
    entry.write_text("from lib.missing import x\nfunc main() -> void\n    pass\n", encoding="utf-8", newline="\n")
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=proj, tag="proj-entryparse")
    if dv["ok"] is not False or not dv["diagnostics"]:
        raise ContractError("entry parse error must produce an ok=false document")
    if dv["mode"] != "project" or dv["module"] != "app.main" or dv["entry"] != str(entry):
        raise ContractError("short-circuit document header is wrong: %r" % {k: dv[k] for k in ("mode", "module", "entry")})
    for d in dv["diagnostics"]:
        if d["phase"] != "parse":
            raise ContractError("entry short-circuit must only contain entry parse diagnostics, got %r" % d)
        if d["module"] != "app.main" or d["file"] != str(entry):
            raise ContractError("entry short-circuit diagnostics must use the document module and entry path: %r" % d)
        if "span" not in d:
            raise ContractError("entry parse diagnostics carry a real span: %r" % d)
    if any(d["code"] in ("EntryOutsideSemaRoot", "UnresolvedModule") for d in dv["diagnostics"]):
        raise ContractError("entry short-circuit must not load the import graph: %r" % dv["diagnostics"])
    if "SEMA/HIR/JBC: skipped due to lex/parse errors" not in r.stdout:
        raise ContractError("existing short-circuit stdout line missing")


@test
def test_project_entry_outside_with_syntax_error(ctx):
    proj = ctx.copy_fixture("proj")
    d = ctx.subdir("outside-syntax")
    entry = d / "outside_bad.jde"
    entry.write_text("func main() -> void\n    pass\n", encoding="utf-8", newline="\n")
    r, jbc, raw, dv = ctx.emit_and_validate(entry, sema_root=proj, tag="outside-syntax")
    if dv["mode"] != "project" or dv["semaRoot"] != str(proj):
        raise ContractError("document header must remain project mode")
    if dv["module"] != "":
        raise ContractError("doc module must be \"\" when entry is lexically outside the sema-root")
    if not dv["diagnostics"]:
        raise ContractError("expected a parse diagnostic")
    for g in dv["diagnostics"]:
        if g["phase"] != "parse" or g["module"] != "" or g["file"] != str(entry):
            raise ContractError("outside-root entry syntax errors: expected parse/module \"\"/entry file, got %r" % g)
        if g["code"] == "EntryOutsideSemaRoot":
            raise ContractError("EntryOutsideSemaRoot must not be emitted when the entry itself has syntax errors")
    if jbc.exists():
        raise ContractError("failure must not create the .jbc")


@test
def test_non_ascii_paths_and_messages(ctx):
    d = ctx.subdir("unicode")
    sub = d / "中文 目录"
    sub.mkdir(parents=True, exist_ok=True)
    entry = sub / "你好.jde"
    entry.write_text("func main() -> void:\n    print(缺失名称)\n", encoding="utf-8", newline="\n")
    r, jbc, raw, dv = ctx.emit_and_validate(entry, tag="unicode-path")
    # 列号按 Unicode 标量计：`缺失名称` 是 4 个标量，从第 11 列起 → 结束列 15。
    expected_diags = [diag("error", "sema", "UndefinedName", "undefined name '缺失名称'", "你好",
                           str(entry), (2, 11, 2, 15))]
    _expect_doc(dv, doc(False, str(entry), "single", None, "你好", expected_diags), "non-ASCII path/message")
    text = raw.decode("utf-8")
    # 反斜杠必须转义为 \\；非 ASCII 必须是原始 UTF-8，而不是 \uXXXX。
    if '"entry":"' + str(entry).replace("\\", "\\\\") + '"' not in text:
        raise ContractError("entry path backslashes must be serialized as \\\\")
    if "中文 目录" not in text or "你好" not in text or "缺失名称" not in text:
        raise ContractError("non-ASCII text must be emitted as raw UTF-8")
    if "\\u4f60" in text.lower() or "\\u7f3a" in text.lower():
        raise ContractError("non-ASCII characters must not be escaped as \\uXXXX")
    if raw != canonical_doc(dv).encode("utf-8") + b"\n":
        raise ContractError("canonical UTF-8 serialization mismatch")


@test
def test_diagnostics_json_requires_emit(ctx):
    entry = FIX / "hello.jde"
    d = ctx.subdir("requires-emit")
    out = d / "never.json"
    base_parse = ctx.runner.run_compiler([str(entry), "--parse"])
    with_flag = ctx.runner.run_compiler([str(entry), "--parse", "--diagnostics-json", str(out)])
    if with_flag.rc != 0:
        raise ContractError("compiler process should still exit 0, got %d: %r" % (with_flag.rc, with_flag.stderr[-300:]))
    if "--diagnostics-json requires --emit-jbc" not in with_flag.stdout:
        raise ContractError("missing '--diagnostics-json requires --emit-jbc' line: %r" % with_flag.stdout[-300:])
    if out.exists():
        raise ContractError("--diagnostics-json without --emit-jbc must not write the JSON file")
    stripped = "\n".join(line for line in with_flag.stdout.split("\n") if line != "--diagnostics-json requires --emit-jbc")
    if stripped != base_parse.stdout or with_flag.stderr != base_parse.stderr:
        raise ContractError("other output must be unchanged when --diagnostics-json is ignored\nbase=%r\nnew=%r" % (base_parse.stdout, with_flag.stdout))
    # 默认（无 --parse）模式同样：既有 token dump 输出不变。
    base_default = ctx.runner.run_compiler([str(entry)])
    flagged_default = ctx.runner.run_compiler([str(entry), "--diagnostics-json", str(out)])
    stripped2 = "\n".join(line for line in flagged_default.stdout.split("\n") if line != "--diagnostics-json requires --emit-jbc")
    if stripped2 != base_default.stdout:
        raise ContractError("default-mode output changed when --diagnostics-json is ignored")
    if out.exists():
        raise ContractError("default mode must not write the JSON file either")


@test
def test_missing_paths_after_new_and_old_flags(ctx):
    entry = FIX / "hello.jde"
    d = ctx.subdir("missing-paths")
    jbc = d / "x.jbc"
    r1 = ctx.runner.run_compiler([str(entry), "--emit-jbc", str(jbc), "--diagnostics-json"])
    if "missing output path after --diagnostics-json" not in r1.stdout:
        raise ContractError("expected the missing-output-path message, stdout=%r" % r1.stdout[-300:])
    if jbc.exists() or list(d.glob("*.json")):
        raise ContractError("missing --diagnostics-json value must not produce files")
    out = d / "d.json"
    r2 = ctx.runner.run_compiler([str(entry), "--diagnostics-json", str(out), "--emit-jbc"])
    if "missing output path after --emit-jbc" not in r2.stdout:
        raise ContractError("expected legacy missing-output-path message for --emit-jbc, stdout=%r" % r2.stdout[-300:])
    if out.exists() or jbc.exists():
        raise ContractError("missing --emit-jbc value must not produce files")


@test
def test_duplicate_flag_last_wins_and_option_order_irrelevant(ctx):
    """重复 --diagnostics-json 时最后一次为准（只写最后一个目标）；选项可出现在入口之前。"""
    entry = FIX / "hello.jde"
    d = ctx.subdir("dup-flag")
    jbc = d / "out.jbc"
    first = d / "a.json"
    last = d / "b.json"
    r = ctx.runner.run_compiler(["--diagnostics-json", str(first), str(entry), "--emit-jbc", str(jbc),
                                 "--diagnostics-json", str(last)])
    if r.rc != 0:
        raise ContractError("compiler process exited %d" % r.rc)
    if first.exists():
        raise ContractError("an earlier --diagnostics-json target must not be written (last occurrence wins)")
    if not last.exists():
        raise ContractError("the last --diagnostics-json target was not written")
    dv = validate_document(last.read_bytes(), "dup-flag")
    _expect_doc(dv, doc(True, str(entry), "single", None, "hello", []), "duplicate flag / option order")
    if not jbc.exists() or jbc.stat().st_size == 0:
        raise ContractError("--emit-jbc before/after the entry must still emit")


@test
def test_new_flag_is_pure_addition_to_stdout(ctx):
    """同一命令加不加 --diagnostics-json，既有人类可读 stdout 必须逐字节相同。"""
    cases = [
        (FIX / "hello.jde", None),
        (FIX / "sema_undefined.jde", None),
        (FIX / "emit_print_class.jde", None),
        (FIX / "lex_unterminated.jde", None),
        (FIX / "parse_expected_token.jde", None),
        (FIX / "outside.jde", FIX / "proj"),
    ]
    for entry, root in cases:
        d = ctx.subdir("pure-addition")
        jbc = d / "out.jbc"
        args = [str(entry), "--emit-jbc", str(jbc)]
        if root is not None:
            args += ["--sema-root", str(root)]
        a = ctx.runner.run_compiler(args)
        if jbc.exists():
            jbc.unlink()
        b = ctx.runner.run_compiler(args + ["--diagnostics-json", str(d / "d.json")])
        if a.rc != b.rc or a.stdout != b.stdout or a.stderr != b.stderr:
            raise ContractError("adding --diagnostics-json changed existing stdout/stderr for %s\n--- without ---\n%r\n--- with ---\n%r" % (entry, a.stdout, b.stdout))
        if not (d / "d.json").exists():
            raise ContractError("document missing for %s" % entry)


@test
def test_old_flags_still_work(ctx):
    entry = FIX / "hello.jde"
    d = ctx.subdir("old-flags")
    checks = [
        (["--parse"], "AST: imports"),
        (["--sema"], "SEMA: diagnostics 0"),
        (["--hir"], "HIR: functions"),
        (["--dump"], "FuncDecl"),
        (["--values"], "idx  pos"),
        (["--no-eof"], "idx  pos"),
    ]
    for flags, needle in checks:
        r = ctx.runner.run_compiler([str(entry)] + flags)
        if r.rc != 0 or needle not in r.stdout:
            raise ContractError("legacy flag %r broke: rc=%r, missing %r (stdout head=%r)" % (flags, r.rc, needle, r.stdout[:200]))
    view = d / "view.html"
    rv = ctx.runner.run_compiler([str(entry), "--dump-view", str(view)])
    if rv.rc != 0 or not view.exists() or view.stat().st_size == 0 or "AST view written:" not in rv.stdout:
        raise ContractError("--dump-view broke")
    rh = ctx.runner.run_compiler(["--help"])
    if rh.rc != 0 or "--emit-jbc" not in rh.stdout or "--sema-root" not in rh.stdout or "--diagnostics-json" not in rh.stdout:
        raise ContractError("--help output lost legacy flags or the new flag: %r" % rh.stdout[:400])
    # 查看模式 + --diagnostics-json（无 --emit-jbc）：只多一行提示，既有输出不变，不写文件。
    out = d / "view.json"
    base = ctx.runner.run_compiler([str(entry), "--sema"])
    flagged = ctx.runner.run_compiler([str(entry), "--sema", "--diagnostics-json", str(out)])
    stripped = "\n".join(x for x in flagged.stdout.split("\n") if x != "--diagnostics-json requires --emit-jbc")
    if stripped != base.stdout or out.exists():
        raise ContractError("view mode + --diagnostics-json changed existing output or wrote a file")


@test
def test_view_flag_precedence_with_emit_untouched(ctx):
    """既有分派优先级：--sema --emit-jbc out 仍只做 sema 查看，不写 .jbc；也不产生伪造的 ok 文档。"""
    entry = FIX / "hello.jde"
    d = ctx.subdir("precedence")
    jbc = d / "never.jbc"
    dj = d / "never.json"
    r = ctx.runner.run_compiler([str(entry), "--sema", "--emit-jbc", str(jbc), "--diagnostics-json", str(dj)])
    if "SEMA: diagnostics 0" not in r.stdout:
        raise ContractError("existing show_sema precedence changed: %r" % r.stdout[-300:])
    if jbc.exists():
        raise ContractError("--sema --emit-jbc must not emit a .jbc (legacy precedence)")
    if dj.exists():
        raise ContractError("no diagnostics document should be written when the emit branch did not run")


# ---------- 序列化器自测（opt-in；需先编译 selftest，较慢） ----------

SELFTEST_INPUTS = [
    "abc", 'a"b', "a\\b", "a/b", "a'b", "a\nb", "a\rb", "a\tb",
    "a\x08b", "a\x0cb", "a\x00b", "a\x01b", "a\x1fb", "a\x7fb", "中文 你好", "a\U0001F600b",
    "\u2028\u2029", "".join(chr(i) for i in range(32)), "q\"\\\n\t\x00\x1f你/'",
]
SELFTEST_INTS = ["0", "7", "10", "12345", "2147483647", "-42"]


def _selftest_expected_lines():
    lines = ["INT|" + x for x in SELFTEST_INTS]
    for s in SELFTEST_INPUTS:
        lines.append("ESC|" + json.dumps(s, ensure_ascii=False)[1:-1])

    def emit_doc(entry, mode, root, module, items):
        items = sorted(enumerate(items), key=lambda p: (sort_key(p[1]), p[0]))
        sorted_items = [x for _, x in items]
        d = doc(None, entry, mode, root, module, sorted_items)
        d["ok"] = d["summary"]["errors"] == 0
        lines.append("DOC|" + canonical_doc(d))

    emit_doc("C:\\tmp\\a.jde", "single", None, "a", [])

    doc2_items = [
        diag("error", "sema", "UndefinedName", "zeta", "b", "root/b.jde", (3, 1, 3, 5)),
        diag("error", "link", "LinkError", "link msg", ""),
        diag("error", "sema", "UndefinedName", "alpha", "a", "root/a.jde", (2, 5, 2, 7)),
        diag("error", "emit", "EmitError", "emit msg", ""),
        diag("error", "parse", "ExpectedToken", "expected token", "a", "root/a.jde", (2, 1, 2, 4)),
        diag("error", "lex", "UnterminatedString", "unterminated \"q\" \\ \n \u0001 中文", "a", "root/a.jde", (1, 10, 1, 20)),
        diag("error", "emit", "EmitError", "a-module emit", "a"),
        diag("warning", "sema", "Deprecated", "b warning", "b"),
    ]
    emit_doc("C:\\tmp\\proj\\app\\main.jde", "project", "C:\\tmp\\proj", "app.main", doc2_items)

    w = diag("warning", "sema", "SomeWarning", "warn msg", "m")
    n = diag("note", "lex", "SomeNote", "note msg", "m")
    e = diag("error", "emit", "EmitError", "err msg", "")
    emit_doc("e.jde", "single", None, "e", [e, w, n])
    emit_doc("e.jde", "single", None, "e", [w, n])

    doc5_items = [
        diag("error", "lower", "LowerPlaceholder", "lower diag", "m.n", "root/m/n.jde"),
        diag("error", "hir", "HirPlaceholder", "hir diag", "m.n", "root/m/n.jde"),
        diag("error", "hir", "EntryOutsideSemaRoot", "entry file is not under --sema-root: x.jde", ""),
    ]
    emit_doc("x.jde", "project", "root", "", doc5_items)
    lines.append("SELFTEST DONE")
    return lines


@test
def test_serializer_selftest(ctx):
    r, jbc, raw, dv = ctx.emit_and_validate(SELFTEST, sema_root=REPO, tag="selftest-compile")
    if not dv["ok"]:
        raise ContractError("selftest did not compile cleanly: %r" % dv["diagnostics"])
    _expect_doc(dv, doc(True, str(SELFTEST), "project", str(REPO), "tests.diagnostics_json.serializer_selftest", []),
                "selftest compile document")
    pr = ctx.runner.run_vm_program(jbc)
    if pr.rc != 0:
        raise ContractError("selftest jbc exited %d: stderr=%r" % (pr.rc, pr.stderr[-500:]))
    got = [ln for ln in pr.stdout.split("\n") if ln != ""]
    want = _selftest_expected_lines()
    if got != want:
        for i in range(max(len(got), len(want))):
            g = got[i] if i < len(got) else "<missing>"
            w = want[i] if i < len(want) else "<unexpected>"
            if g != w:
                raise ContractError("selftest output differs at line %d:\n  got : %s\n  want: %s" % (i, g[:500], w[:500]))
    if "SELFTEST DONE" not in got:
        raise ContractError("selftest did not finish")


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def detect_vm():
    candidates = [
        REPO / "runtime-native" / "out" / "build" / "x64-Debug" / "jadeer-vm.exe",
        REPO / "build" / "Release" / "jadeer-vm.exe",
        REPO / "build" / "jadeer-vm.exe",
        REPO / "runtime-native" / "out" / "build" / "x64-Release" / "jadeer-vm.exe",
    ]
    for c in candidates:
        if c.exists():
            return c
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description="Jadeer compiler structured diagnostics regression suite")
    ap.add_argument("--mode", choices=["oracle", "vm"], default="oracle")
    ap.add_argument("--oracle", default=str(REPO / "runtime" / "target" / "release" / "jadeer.exe"))
    ap.add_argument("--vm", default=None)
    ap.add_argument("--stage1", default=str(REPO / "build" / "selfhost" / "stage1.jbc"))
    ap.add_argument("--selftest", action="store_true", help="also run the serializer self-test (compiles the front-end; slow)")
    ap.add_argument("--keep", action="store_true", help="keep the temporary work directory")
    ap.add_argument("filters", nargs="*", help="only run tests whose name contains one of these substrings")
    args = ap.parse_args(argv)

    vm = Path(args.vm) if args.vm else detect_vm()
    oracle = Path(args.oracle)
    stage1 = Path(args.stage1)
    if args.mode == "oracle" and not oracle.exists():
        ap.error("Rust oracle not found: %s (pass --oracle)" % oracle)
    if vm is None or not vm.exists():
        ap.error("jadeer-vm not found (pass --vm)")
    if args.mode == "vm" and not stage1.exists():
        ap.error("stage1.jbc not found: %s (pass --stage1)" % stage1)
    runner = Runner(args.mode, oracle=oracle, vm=vm, stage1=stage1)

    work = Path(tempfile.mkdtemp(prefix="jadeer-diag-tests-"))
    ctx = Ctx(runner, work, keep=args.keep)

    selected = []
    for name, fn in TESTS:
        if name == "test_serializer_selftest" and not args.selftest:
            continue
        if args.filters and not any(f in name for f in args.filters):
            continue
        selected.append((name, fn))

    print("mode=%s vm=%s stage1=%s" % (args.mode, vm, stage1 if args.mode == "vm" else "(unused)"))
    print("work=%s" % work)
    failed = 0
    for name, fn in selected:
        try:
            fn(ctx)
        except ContractError as exc:
            failed += 1
            print("FAIL %s: %s" % (name, exc))
        except Exception as exc:  # noqa: BLE001
            failed += 1
            import traceback
            print("ERROR %s: %s" % (name, exc))
            traceback.print_exc()
        else:
            print("ok   %s" % name)
    print("")
    print("%d/%d tests passed" % (len(selected) - failed, len(selected)))
    if failed:
        print("work directory kept for inspection: %s" % work)
        return 1
    if args.keep:
        print("work directory kept: %s" % work)
    else:
        shutil.rmtree(work, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
