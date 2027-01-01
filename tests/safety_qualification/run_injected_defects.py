#!/usr/bin/env python3
"""Injected-defect gate verification (issue #441 acceptance criteria).

Deliberately injects one representative defect per class, rebuilds when the
defect is in the compiler, runs the real qualification gate command and asserts
the gate exits non-zero (status FAIL). The original file content is restored
and the compiler rebuilt after every defect, also on failure.

Defects:
  compiler_crash       __builtin_trap() at the entry of checkAstSafety
  safety_bypass        checkAstSafety() call disabled in the driver
  wrong_code           static `.len` lowering emits extent+1
  abi_break            -fpack-struct=1 added to the backend arguments
  security_regression  API filename validation accepts path separators

Usage:
  python3 tests/safety_qualification/run_injected_defects.py [--only id,...]

Exit code 0 only when every injected defect makes its gate fail.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
REPORT_DIR = os.path.join(ROOT, "build", "safety-qualification")

DEFECTS = [
    {
        "id": "compiler_crash",
        "kind": "compiler_crash",
        "file": "compiler/Sema/AstSafetyCheck.cpp",
        "old": "    const std::map<std::string, OwnershipSummary> &siblingSummaries) {\n  // A prior TU must not leak its sites into this one.",
        "new": "    const std::map<std::string, OwnershipSummary> &siblingSummaries) {\n  __builtin_trap();\n  // A prior TU must not leak its sites into this one.",
        "rebuild": True,
        "gate": "strict-fail-closed",
    },
    {
        "id": "safety_bypass",
        "kind": "safety-check-bypass",
        "file": "compiler/Driver/Driver.cpp",
        "old": "      checkAstSafety(loweredText, input, astArgs, diags, opts.strict,\n                     siblingSummaries);",
        "new": "      if (false)\n        checkAstSafety(loweredText, input, astArgs, diags, opts.strict,\n                       siblingSummaries);",
        "rebuild": True,
        "gate": "strict-fail-closed",
    },
    {
        "id": "wrong_code",
        "kind": "wrong-code",
        "file": "compiler/Sema/CPlusRewriter.cpp",
        "old": "      emit(\"(\" + std::to_string(staticArray->extent) + \")\");",
        "new": "      emit(\"(\" + std::to_string(staticArray->extent + 1) + \")\");",
        "rebuild": True,
        "gate": "conformance-spec",
    },
    {
        "id": "abi_break",
        "kind": "abi-break",
        "file": "compiler/Driver/Driver.cpp",
        "old": "  args.push_back(opts.mode == Mode::LegacyC ? \"-std=gnu89\" : \"-std=gnu17\");\n  args.push_back(\"-fno-common\");",
        "new": "  args.push_back(opts.mode == Mode::LegacyC ? \"-std=gnu89\" : \"-std=gnu17\");\n  args.push_back(\"-fpack-struct=1\");\n  args.push_back(\"-fno-common\");",
        "rebuild": True,
        "gate": "abi-interop",
    },
    {
        "id": "security_regression",
        "kind": "security-regression",
        "file": "services/api/src/validate.js",
        "old": "const FILENAME = /^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$/;",
        "new": "const FILENAME = /^[^\\0]{1,128}$/;",
        "rebuild": False,
        "gate": "api-security",
        "gate_timeout": 1800,
    },
]


def gate_map():
    with open(os.path.join(HERE, "gates.json"), encoding="utf-8") as f:
        return {g["id"]: g for g in json.load(f)["gates"]}


def build_compiler():
    cmake = shutil.which("cmake")
    if not cmake:
        raise RuntimeError("cmake is not available")
    cmd = [cmake, "--build", "build", "--target", "c+", "--parallel", "2"]
    nice = shutil.which("nice")
    if nice:
        cmd = [nice, "-n", "10"] + cmd
    p = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, timeout=2400)
    if p.returncode != 0:
        raise RuntimeError("compiler rebuild failed (rc=%d): %s" % (p.returncode, p.stdout[-2000:]))


def run_gate(gate, timeout):
    env = os.environ.copy()
    ctx = {"cplus": os.path.join(ROOT, "build", "c+"), "root": ROOT,
           "report_dir": REPORT_DIR}
    env.update({k: v.replace("{cplus}", ctx["cplus"]).replace("{root}", ROOT)
                .replace("{report_dir}", REPORT_DIR)
                for k, v in gate.get("env", {}).items()})
    cwd = os.path.join(ROOT, gate.get("cwd", "."))
    started = time.time()
    try:
        p = subprocess.run(gate["command"], cwd=cwd, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, timeout=timeout)
        return p.returncode, round(time.time() - started, 2), (p.stdout or "")[-2000:]
    except subprocess.TimeoutExpired as e:
        out = e.stdout.decode("utf-8", "replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        return 124, round(time.time() - started, 2), out[-2000:]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only")
    ap.add_argument("--report", default=os.path.join(REPORT_DIR, "injected-defects.json"))
    args = ap.parse_args()
    gates = gate_map()
    defects = DEFECTS
    if args.only:
        wanted = set(args.only.split(","))
        defects = [d for d in DEFECTS if d["id"] in wanted]
        if not defects:
            print("error: no matching defect id", file=sys.stderr)
            return 2
    os.makedirs(REPORT_DIR, exist_ok=True)
    results = []
    all_caught = True
    for d in defects:
        path = os.path.join(ROOT, d["file"])
        original = open(path, "r", encoding="utf-8").read()
        if d["old"] not in original:
            print("ERROR: injection anchor not found in %s for %s" % (d["file"], d["id"]))
            results.append({"id": d["id"], "kind": d["kind"], "caught": False,
                            "reason": "anchor not found"})
            all_caught = False
            continue
        print("== injecting %s (%s) into %s" % (d["id"], d["kind"], d["file"]), flush=True)
        gate = gates[d["gate"]]
        timeout = d.get("gate_timeout", gate.get("timeout", 600))
        try:
            patched = original.replace(d["old"], d["new"], 1)
            with open(path, "w", encoding="utf-8") as f:
                f.write(patched)
            if d["rebuild"]:
                build_compiler()
            rc, secs, tail = run_gate(gate, timeout)
            caught = rc != 0
            if not caught:
                all_caught = False
            print("   gate %s rc=%d caught=%s (%.1fs)" % (gate["id"], rc, caught, secs), flush=True)
            results.append({"id": d["id"], "kind": d["kind"], "file": d["file"],
                            "gate": gate["id"], "gate_exit_code": rc,
                            "caught": caught, "duration_seconds": secs,
                            "output_tail": tail})
        finally:
            with open(path, "w", encoding="utf-8") as f:
                f.write(original)
            if d["rebuild"]:
                print("   restoring and rebuilding compiler", flush=True)
                build_compiler()
    with open(args.report, "w", encoding="utf-8") as f:
        json.dump({"schema": 1, "defects": results, "all_caught": all_caught}, f, indent=2)
        f.write("\n")
    caught = sum(1 for r in results if r.get("caught"))
    print("injected defects: %d/%d gates blocked the defect" % (caught, len(results)))
    print("report: %s" % os.path.relpath(args.report, ROOT))
    return 0 if all_caught else 1


if __name__ == "__main__":
    sys.exit(main())
