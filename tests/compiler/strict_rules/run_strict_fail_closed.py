#!/usr/bin/env python3
"""STRICT fail-closed diagnostic matrix runner.

Pins the level of every C+ safety diagnostic in `--strict --no-werror`:
an `error` entry must fail the compile with an error-level diagnostic (so it
is not merely a warning promoted by the default warning policy), and an
`advisory` entry must stay a note with exit 0.  It also checks that every
diagnostic tag found in compiler sources is represented in the catalogue.

Run:
  CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/strict_rules/run_strict_fail_closed.py
"""
import datetime
import glob
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
FIXTURES = os.path.join(HERE, "fixtures")
MATRIX = os.path.join(HERE, "fail_closed_matrix.json")
RESULTS = os.path.join(HERE, "results")
TIMEOUT = int(os.environ.get("CPLUS_STRICT_TIMEOUT", "45"))


def run(cmd, env=None):
    start = time.time()
    rec = {"command": cmd, "exit_code": None, "stdout": "", "stderr": "",
           "timed_out": False, "duration_s": 0.0}
    merged = os.environ.copy()
    if env:
        for k, v in env.items():
            merged[k] = v.replace("@FIXTURES@", FIXTURES)
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=TIMEOUT, cwd=ROOT, env=merged)
        rec["exit_code"] = p.returncode
        rec["stdout"] = p.stdout.decode("utf-8", errors="replace")
        rec["stderr"] = p.stderr.decode("utf-8", errors="replace")
    except subprocess.TimeoutExpired as e:
        rec["timed_out"] = True
        rec["exit_code"] = "TIMEOUT"
        rec["stdout"] = (e.stdout or b"").decode("utf-8", errors="replace")
        rec["stderr"] = (e.stderr or b"").decode("utf-8", errors="replace")
    rec["duration_s"] = round(time.time() - start, 3)
    return rec


def source_tags():
    tags = set()
    for base in ("compiler", "runtime"):
        pat = os.path.join(ROOT, base, "**", "*.*")
        for path in glob.glob(pat, recursive=True):
            if not path.endswith((".cpp", ".h", ".c")):
                continue
            try:
                text = open(path, encoding="utf-8", errors="ignore").read()
            except OSError:
                continue
            for m in re.findall(r"CPLUS-[A-Z0-9_-]+", text):
                tags.add(m.rstrip("-"))
    return tags


def main():
    with open(MATRIX, encoding="utf-8") as fh:
        doc = json.load(fh)
    os.makedirs(RESULTS, exist_ok=True)
    records = []
    failures = []

    for entry in doc["diagnostics"]:
        fixtures = [os.path.join(FIXTURES, name) for name in entry["fixture"]]
        cmd = [BIN, "check", "--strict", "--no-werror", "--sanitize=none"]
        cmd += entry.get("args", [])
        cmd += fixtures
        rec = run(cmd, entry.get("env"))
        out = rec["stdout"] + rec["stderr"]
        missing = [s for s in entry.get("must_contain", []) if s not in out]
        forbidden = [s for s in entry.get("forbid_contain", []) if s in out]
        missing.extend("forbidden:" + s for s in forbidden)
        tag = entry.get("tag", "")
        if tag and ("[" + tag + "]") not in out:
            missing.append("[" + tag + "]")
        if entry["expect"] == "error":
            ok = (not rec["timed_out"] and rec["exit_code"] == 1 and
                  "error:" in out and not missing)
            want = "exit 1 with error-level diagnostic"
        else:
            ok = (not rec["timed_out"] and rec["exit_code"] == 0 and
                  "error:" not in out and "note:" in out and not missing)
            want = "exit 0 with note-level diagnostic"
        pos_fixture = entry.get("positive_fixture")
        pos_ok = True
        pos_exit = None
        if pos_fixture:
            pos_cmd = [BIN, "check", "--strict", "--no-werror",
                       "--sanitize=none"]
            pos_cmd += entry.get("args", [])
            pos_cmd.append(os.path.join(FIXTURES, pos_fixture))
            pos_rec = run(pos_cmd, entry.get("env"))
            pos_out = pos_rec["stdout"] + pos_rec["stderr"]
            pos_exit = pos_rec["exit_code"]
            pos_ok = (not pos_rec["timed_out"] and pos_exit == 0 and
                      "error:" not in pos_out)
            if not pos_ok:
                failures.append(entry["id"] + ":positive")
                print("FAIL " + entry["id"] + " [positive] rc=" +
                      str(pos_exit))
        if not ok:
            failures.append(entry["id"])
        records.append({
            "id": entry["id"], "tag": tag, "expect": entry["expect"],
            "fixture": entry["fixture"], "exit_code": rec["exit_code"],
            "timed_out": rec["timed_out"], "missing": missing,
            "passed": ok, "positive_fixture": pos_fixture,
            "positive_exit_code": pos_exit, "positive_passed": pos_ok,
            "want": want, "documented": entry.get("documented", ""),
            "output_head": " ".join(out.split())[:400],
            "command": rec["command"],
        })
        print(("PASS " if ok else "FAIL ") + entry["id"] + " [" +
              entry["expect"] + "] rc=" + str(rec["exit_code"]) +
              ("" if ok else " missing=" + str(missing)))

    covered = {e["tag"] for e in doc["diagnostics"] if e.get("tag")}
    for e in doc.get("untested_categories", []):
        tag = e["tag"]
        if not tag.startswith("CPLUS-"):
            tag = "CPLUS-" + tag
        covered.add(tag)
    discovered = source_tags()
    prefix_artifacts = {"CPLUS-SAFE"}
    uncovered = sorted(discovered - covered - prefix_artifacts)
    if uncovered:
        failures.append("uncovered-tags")
        print("FAIL uncovered compiler diagnostic tags: " + ", ".join(uncovered))
    else:
        print("PASS every compiler diagnostic tag is classified in the matrix")

    summary = {
        "generated_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "spec_version": doc["spec_version"],
        "compiler_binary": BIN,
        "mode": doc["mode"],
        "entries_total": len(records),
        "entries_passed": sum(1 for r in records if r["passed"]),
        "entries_failed": len(failures),
        "failures": failures,
        "uncovered_tags": uncovered,
        "records": records,
    }
    with open(os.path.join(RESULTS, "summary_fail_closed.json"), "w",
              encoding="utf-8") as fh:
        json.dump(summary, fh, indent=2)
        fh.write("\n")
    lines = [
        "STRICT fail-closed diagnostic matrix (spec %s)" % doc["spec_version"],
        "compiler: %s" % BIN,
        "mode: %s" % doc["mode"],
        "entries: %d total, %d PASS, %d FAIL" % (
            len(records), summary["entries_passed"], summary["entries_failed"]),
        "uncovered compiler tags: %s" % (uncovered or "none"),
        "",
    ]
    for r in records:
        lines.append("%-28s %-8s %-5s rc=%-5s %s" % (
            r["id"], r["tag"] or "(untagged)", r["expect"],
            str(r["exit_code"]), "PASS" if r["passed"] else "FAIL"))
    with open(os.path.join(RESULTS, "summary_fail_closed.txt"), "w",
              encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    print("\n%d entries, %d PASS, %d FAIL" % (
        len(records), summary["entries_passed"], summary["entries_failed"]))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
