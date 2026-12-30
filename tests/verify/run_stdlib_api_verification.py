#!/usr/bin/env python3
"""Verification framework for new C+ stdlib public APIs (AGENT 8, CPLU-260).

Reads ``stdlib_api_registry.json``, which records every stdlib modernization
workstream that adds public APIs (PR, headers, tests, key public API terms and
the test commands).  For each workstream:

  * headers absent on this head  -> NOT_TESTED ("pending PR #NNN"), never PASS
  * headers present, tests missing -> FAIL
  * headers present, an API term unreferenced by any listed test -> FAIL
  * headers present, a test command exits non-zero -> FAIL
  * otherwise -> PASS

The report is written to ``build/verification/stdlib-api-report.{json,md}``.
The runner exits non-zero when any landed workstream fails.

Usage:
  CPLUS_BIN=$PWD/build/c+ python3 tests/verify/run_stdlib_api_verification.py
  python3 tests/verify/run_stdlib_api_verification.py --no-run --list
"""

import argparse
import datetime
import json
import os
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_REGISTRY = HERE / "stdlib_api_registry.json"
DEFAULT_REPORT_DIR = ROOT / "build" / "verification"

STATUSES = ("PASS", "FAIL", "UNSUPPORTED", "NOT_TESTED", "UNAVAILABLE", "INFRA_ERROR")


def substitute(value, cplus):
    return value.replace("{cplus}", cplus).replace("{root}", str(ROOT))


def read_text(path):
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""


def check_workstream(entry, cplus, run_commands, log_dir):
    headers = [ROOT / item for item in entry.get("headers", [])]
    tests = [ROOT / item for item in entry.get("tests", [])]
    missing_headers = [str(path.relative_to(ROOT)) for path in headers if not path.is_file()]
    result = {
        "id": entry["id"],
        "title": entry.get("title", ""),
        "pr": entry.get("pr"),
        "headers": entry.get("headers", []),
        "tests": entry.get("tests", []),
        "status": "NOT_TESTED",
        "detail": "",
        "api_terms": entry.get("api_terms", []),
        "untested_terms": [],
        "commands": [],
    }
    if missing_headers:
        result["detail"] = "pending PR #%s (headers absent on this head: %s)" % (
            entry.get("pr", "?"),
            ", ".join(missing_headers),
        )
        return result

    header_text = "\n".join(read_text(path) for path in headers)
    api_missing = [term for term in entry.get("api_terms", []) if term not in header_text]
    if api_missing:
        result["detail"] = "pending PR #%s (new API terms not yet on this head: %s)" % (
            entry.get("pr", "?"),
            ", ".join(api_missing),
        )
        return result

    missing_tests = [str(path.relative_to(ROOT)) for path in tests if not path.is_file()]
    if missing_tests:
        result["status"] = "FAIL"
        result["detail"] = "public API landed without its tests: %s" % ", ".join(missing_tests)
        return result

    corpus = "\n".join(read_text(path) for path in tests)
    untested = [term for term in entry.get("api_terms", []) if term not in corpus]
    result["untested_terms"] = untested
    if untested:
        result["status"] = "FAIL"
        result["detail"] = "no listed test references: %s" % ", ".join(untested)
        return result

    if not run_commands:
        result["status"] = "PASS"
        result["detail"] = "%d test file(s), all %d API terms referenced (commands not run)" % (
            len(tests),
            len(entry.get("api_terms", [])),
        )
        return result

    log_dir.mkdir(parents=True, exist_ok=True)
    failures = []
    for command in entry.get("commands", []):
        argv = [substitute(part, cplus) for part in command["command"]]
        env = os.environ.copy()
        env.update({key: substitute(val, cplus) for key, val in command.get("env", {}).items()})
        started = time.time()
        try:
            import subprocess

            proc = subprocess.run(
                argv,
                cwd=str(ROOT),
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                timeout=int(command.get("timeout", 600)),
            )
            code = proc.returncode
            output = proc.stdout.decode("utf-8", errors="replace")
        except Exception as exc:  # timeout or launch error
            code = None
            output = str(exc)
        (log_dir / ("%s.log" % command["id"])).write_text(output, encoding="utf-8", errors="replace")
        result["commands"].append(
            {
                "id": command["id"],
                "command": argv,
                "exit_code": code,
                "duration_s": round(time.time() - started, 3),
            }
        )
        if code != 0:
            failures.append("%s exit %s" % (command["id"], code))

    if failures:
        result["status"] = "FAIL"
        result["detail"] = "test command failed: %s" % ", ".join(failures)
    else:
        result["status"] = "PASS"
        result["detail"] = "%d test file(s), %d command(s) passed, all %d API terms referenced" % (
            len(tests),
            len(result["commands"]),
            len(entry.get("api_terms", [])),
        )
    return result


def render_markdown(report):
    lines = [
        "# New stdlib API verification status",
        "",
        "- commit: `%s`" % report["commit"],
        "- generated: %s" % report["generated_at"],
        "- summary: %s" % ", ".join("%s=%d" % (key, report["summary"][key]) for key in STATUSES),
        "",
        "| workstream | PR | status | detail |",
        "| --- | --- | --- | --- |",
    ]
    for item in report["workstreams"]:
        lines.append(
            "| %s %s | %s | %s | %s |"
            % (
                item["id"],
                item["title"],
                "#%s" % item["pr"] if item.get("pr") else "-",
                item["status"],
                item["detail"],
            )
        )
    lines.append("")
    lines.append(
        "A landed workstream is PASS only when its headers exist, its tests exist, every API term is referenced by those tests and every test command exits 0."
    )
    return "\n".join(lines) + "\n"


def git_commit():
    import subprocess

    try:
        proc = subprocess.run(
            ["git", "rev-parse", "HEAD"], cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=10
        )
        if proc.returncode == 0:
            return proc.stdout.decode("utf-8", errors="replace").strip()
    except Exception:
        pass
    return "unknown"


def main(argv=None):
    parser = argparse.ArgumentParser(description="New stdlib API verification status")
    parser.add_argument("--registry", default=str(DEFAULT_REGISTRY))
    parser.add_argument("--cplus", default=os.environ.get("CPLUS_BIN", str(ROOT / "build" / "c+")))
    parser.add_argument("--report-dir", default=str(DEFAULT_REPORT_DIR))
    parser.add_argument("--json", default=None)
    parser.add_argument("--md", default=None)
    parser.add_argument("--no-run", action="store_true", help="only check coverage presence, do not run commands")
    parser.add_argument("--list", action="store_true", help="list registered workstreams and exit")
    args = parser.parse_args(argv)

    with open(args.registry, "r", encoding="utf-8") as handle:
        registry = json.load(handle)
    workstreams = registry["workstreams"]
    if args.list:
        for entry in workstreams:
            print("%s (PR #%s) %s" % (entry["id"], entry.get("pr", "?"), entry.get("title", "")))
        return 0

    cplus = os.path.abspath(args.cplus)
    report_dir = Path(args.report_dir)
    results = [
        check_workstream(entry, cplus, not args.no_run, report_dir / "logs" / "stdlib_api" / entry["id"])
        for entry in workstreams
    ]
    summary = {status: 0 for status in STATUSES}
    for item in results:
        summary[item["status"]] += 1
        print("[%s] %s PR #%s: %s" % (item["status"], item["id"], item.get("pr", "?"), item["detail"]))

    report = {
        "schema": 1,
        "commit": git_commit(),
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "summary": summary,
        "workstreams": results,
    }
    report_dir.mkdir(parents=True, exist_ok=True)
    json_path = Path(args.json) if args.json else report_dir / "stdlib-api-report.json"
    md_path = Path(args.md) if args.md else report_dir / "stdlib-api-report.md"
    json_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    md_path.write_text(render_markdown(report), encoding="utf-8")
    print("stdlib api summary: " + ", ".join("%s=%d" % (key, summary[key]) for key in STATUSES))
    print("report: %s  %s" % (json_path, md_path))
    return 1 if summary["FAIL"] else 0


if __name__ == "__main__":
    sys.exit(main())
