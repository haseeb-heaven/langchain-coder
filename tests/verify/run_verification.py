#!/usr/bin/env python3
"""Unified verification matrix runner for C+ (CPLU-260, Agent 10).

Runs the verification dimensions declared in ``dimensions.json`` and records
one fail-closed status per probe and per dimension:

  PASS         the probe ran and met its exact expectation
  FAIL         wrong exit code, stdout mismatch, missing diagnostic, timeout
  UNSUPPORTED  the probe explicitly reported the target/tool combination
               unsupported (exit 4)
  UNAVAILABLE  the probe explicitly reported a missing required tool (exit 3)
  NOT_TESTED   a dimension/fixture produced no execution evidence
  INFRA_ERROR  the probe could not be launched at all

Only PASS is a pass.  The runner exits non-zero unless every selected
dimension is PASS.

Probe kinds:
  command   run an existing suite (or any command) from the repository root.
            Exit 0 is PASS, exit 3 is UNAVAILABLE, exit 4 is UNSUPPORTED,
            a timeout is FAIL and a launch error is INFRA_ERROR.
  fixtures  run the dimension fixtures under ``cases/<dir>``:
              <name>.pass.c/cp   compile with `c+ --no-werror` and run; exit 0
                                 and exact stdout match against <name>.expected
              <name>.fail.c/cp   `c+ -fsyntax-only` must exit 1 and stderr must
                                 contain the <name>.fail.err substring
              <name>.trap.c/cp   compile and run; the exit code must equal the
                                 <name>.trap.exit file (default 134) and stderr
                                 must contain the <name>.trap.stderr substring
            <name>.extra lists further source files for the same compilation.

Usage:
  CPLUS_BIN=$PWD/build/c+ python3 tests/verify/run_verification.py
  python3 tests/verify/run_verification.py --list
  python3 tests/verify/run_verification.py --only boundary_conditions,move_copy
  python3 tests/verify/run_verification.py --fast         # skip slow probes
  python3 tests/verify/run_verification.py --report-dir build/verification
"""

import argparse
import datetime
import json
import os
import platform
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_MANIFEST = HERE / "dimensions.json"
DEFAULT_REPORT_DIR = ROOT / "build" / "verification"

STATUSES = ("PASS", "FAIL", "UNSUPPORTED", "NOT_TESTED", "UNAVAILABLE", "INFRA_ERROR")
FAIL_CLOSED = ("FAIL", "NOT_TESTED", "INFRA_ERROR")


def load_manifest(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def substitute(value, context):
    return (
        value.replace("{cplus}", context["cplus"])
        .replace("{root}", str(ROOT))
        .replace("{report_dir}", context["report_dir"])
    )


def write_log(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8", errors="replace")


def decode(data):
    if data is None:
        return ""
    if isinstance(data, bytes):
        return data.decode("utf-8", errors="replace")
    return data


def run_process(command, cwd, env, timeout):
    try:
        proc = subprocess.run(
            command,
            cwd=str(cwd),
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
        return {
            "state": "completed",
            "returncode": proc.returncode,
            "stdout": decode(proc.stdout),
            "stderr": decode(proc.stderr),
        }
    except subprocess.TimeoutExpired as exc:
        return {
            "state": "timeout",
            "returncode": None,
            "stdout": decode(exc.stdout),
            "stderr": decode(exc.stderr),
            "detail": "timed out after %ss" % timeout,
        }
    except OSError as exc:
        return {
            "state": "launch_error",
            "returncode": None,
            "stdout": "",
            "stderr": "",
            "detail": str(exc),
        }


def run_command_probe(probe, context, log_dir):
    command = [substitute(part, context) for part in probe["command"]]
    env = os.environ.copy()
    env.update({key: substitute(val, context) for key, val in probe.get("env", {}).items()})
    timeout = int(probe.get("timeout", 600))
    started = time.time()
    result = run_process(command, ROOT, env, timeout)
    duration = round(time.time() - started, 3)
    log_path = log_dir / ("%s.log" % probe["id"])
    output = result["stdout"] + result["stderr"]
    write_log(log_path, "$ %s\n\n%s" % (" ".join(command), output))

    if result["state"] == "timeout":
        status, detail = "FAIL", result["detail"]
    elif result["state"] == "launch_error":
        status, detail = "INFRA_ERROR", result["detail"]
    else:
        code = result["returncode"]
        if code == 0:
            status, detail = "PASS", "exit 0"
        elif code == 4:
            status, detail = "UNSUPPORTED", "exit 4 (unsupported by this target/tool)"
        elif code == 3:
            status, detail = "UNAVAILABLE", "exit 3 (required tool unavailable)"
        else:
            tail = output.strip().splitlines()[-1:] or ["no output"]
            status, detail = "FAIL", "exit %d: %s" % (code, tail[0][:200])

    return {
        "id": probe["id"],
        "kind": "command",
        "description": probe.get("description", ""),
        "status": status,
        "detail": detail,
        "exit_code": result["returncode"],
        "duration_s": duration,
        "command": command,
        "log": str(log_path.relative_to(ROOT)) if log_path.is_relative_to(ROOT) else str(log_path),
    }


def discover_fixtures(cases_dir):
    fixtures = []
    for kind in ("pass", "fail", "trap"):
        for ext in (".cp", ".c"):
            for path in sorted(cases_dir.glob("*.%s%s" % (kind, ext))):
                stem = path.name[: -len(".%s%s" % (kind, ext))]
                fixtures.append((stem, kind, path))
    return fixtures


def extra_sources(cases_dir, stem):
    extra_file = cases_dir / ("%s.extra" % stem)
    if not extra_file.is_file():
        return []
    paths = []
    for line in extra_file.read_text(encoding="utf-8").splitlines():
        item = line.strip()
        if item and not item.startswith("#"):
            paths.append(str(cases_dir / item))
    return paths


def trap_rc_matches(actual, wanted):
    """Match a shell-style wait status (134) or its raw signal form (-6)."""
    if actual == wanted:
        return True
    if actual < 0 and wanted >= 128 and -actual == wanted - 128:
        return True
    return False


def run_fixture(context, cases_dir, out_dir, stem, kind, source):
    cplus = context["cplus"]
    timeout = int(context.get("case_timeout", 60))
    extras = extra_sources(cases_dir, stem)
    sources = [str(source)] + extras
    exe = out_dir / stem
    record = {"name": stem, "kind": kind, "source": str(source.relative_to(ROOT))}

    if kind == "fail":
        command = [cplus, "-fsyntax-only"] + sources
        result = run_process(command, ROOT, os.environ.copy(), timeout)
        log_path = out_dir / ("%s.log" % stem)
        write_log(log_path, "$ %s\n\n%s%s" % (" ".join(command), result["stdout"], result["stderr"]))
        if result["state"] == "timeout":
            record.update(status="FAIL", detail=result["detail"])
        elif result["state"] == "launch_error":
            record.update(status="INFRA_ERROR", detail=result["detail"])
        elif result["returncode"] == 0:
            record.update(status="FAIL", detail="expected compilation to fail, but it exited 0")
        elif result["returncode"] != 1:
            record.update(
                status="INFRA_ERROR",
                detail="compiler exited %d, expected rejection exit 1" % result["returncode"],
            )
        else:
            combined = result["stdout"] + result["stderr"]
            want_file = cases_dir / ("%s.fail.err" % stem)
            if want_file.is_file():
                want = want_file.read_text(encoding="utf-8").strip()
                if want and want not in combined:
                    record.update(status="FAIL", detail="diagnostic does not contain %r" % want)
                else:
                    record.update(status="PASS", detail="rejected with expected diagnostic")
            else:
                record.update(status="PASS", detail="rejected (exit 1)")
        return record

    command = [cplus, "--no-werror"] + sources + ["-o", str(exe)]
    compiled = run_process(command, ROOT, os.environ.copy(), timeout)
    log_path = out_dir / ("%s.log" % stem)
    write_log(log_path, "$ %s\n\n%s%s" % (" ".join(command), compiled["stdout"], compiled["stderr"]))
    if compiled["state"] == "timeout":
        record.update(status="FAIL", detail="compilation " + compiled["detail"])
        return record
    if compiled["state"] == "launch_error":
        record.update(status="INFRA_ERROR", detail=compiled["detail"])
        return record
    if compiled["returncode"] != 0:
        record.update(status="FAIL", detail="compilation failed (exit %d)" % compiled["returncode"])
        return record

    stdin_path = cases_dir / ("%s.stdin" % stem)
    stdin_data = stdin_path.read_bytes() if stdin_path.is_file() else b""
    started = time.time()
    try:
        ran = subprocess.run(
            [str(exe)],
            cwd=str(ROOT),
            input=stdin_data,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired:
        record.update(status="FAIL", detail="program timed out after %ss" % timeout)
        return record
    except OSError as exc:
        record.update(status="INFRA_ERROR", detail="cannot execute fixture: %s" % exc)
        return record
    duration = round(time.time() - started, 3)
    out_text = decode(ran.stdout)
    err_text = decode(ran.stderr)
    write_log(out_dir / ("%s.run.log" % stem), "stdout:\n%s\nstderr:\n%s" % (out_text, err_text))

    if kind == "pass":
        if ran.returncode != 0:
            record.update(
                status="FAIL",
                detail="program exited %d; stderr: %s"
                % (ran.returncode, err_text.strip().splitlines()[:1]),
            )
            return record
        expected_path = cases_dir / ("%s.expected" % stem)
        if expected_path.is_file():
            expected = expected_path.read_text(encoding="utf-8")
            if out_text != expected:
                record.update(status="FAIL", detail="stdout mismatch against %s.expected" % stem)
                return record
        record.update(status="PASS", detail="exit 0, stdout matches", duration_s=duration)
        return record

    # trap
    wanted_exit = 134
    exit_file = cases_dir / ("%s.trap.exit" % stem)
    if exit_file.is_file():
        wanted_exit = int(exit_file.read_text(encoding="utf-8").strip())
    if not trap_rc_matches(ran.returncode, wanted_exit):
        record.update(
            status="FAIL",
            detail="program exited %d, expected trap exit %d" % (ran.returncode, wanted_exit),
        )
        return record
    stderr_file = cases_dir / ("%s.trap.stderr" % stem)
    if stderr_file.is_file():
        want = stderr_file.read_text(encoding="utf-8").strip()
        if want and want not in err_text and want not in out_text:
            record.update(status="FAIL", detail="stderr does not contain %r" % want)
            return record
    record.update(status="PASS", detail="trapped with exit %d" % wanted_exit, duration_s=duration)
    return record


def run_fixtures_probe(probe, context, log_dir):
    cases_dir = HERE / probe["dir"]
    fixtures = discover_fixtures(cases_dir) if cases_dir.is_dir() else []
    cases = []
    if not fixtures:
        return {
            "id": probe["id"],
            "kind": "fixtures",
            "description": probe.get("description", ""),
            "status": "NOT_TESTED",
            "detail": "no fixtures found under tests/verify/%s" % probe["dir"],
            "cases": cases,
        }
    out_dir = log_dir / probe["id"]
    out_dir.mkdir(parents=True, exist_ok=True)
    for stem, kind, source in fixtures:
        cases.append(run_fixture(context, cases_dir, out_dir, stem, kind, source))

    bad = [case for case in cases if case["status"] != "PASS"]
    if not bad:
        status, detail = "PASS", "%d/%d fixtures passed" % (len(cases), len(cases))
    else:
        first = bad[0]
        status = "FAIL"
        detail = "%d/%d fixtures failed (%s: %s)" % (
            len(bad),
            len(cases),
            first["name"],
            first["detail"],
        )
    return {
        "id": probe["id"],
        "kind": "fixtures",
        "description": probe.get("description", ""),
        "status": status,
        "detail": detail,
        "cases": cases,
    }


def combine_dimension_status(probes):
    """Fail-closed aggregation: PASS only when every probe is PASS."""
    statuses = [probe["status"] for probe in probes]
    if not statuses:
        return "NOT_TESTED"
    if all(status == "PASS" for status in statuses):
        return "PASS"
    for status in FAIL_CLOSED:
        if status in statuses:
            return status
    for status in ("UNAVAILABLE", "UNSUPPORTED"):
        if status in statuses:
            return status
    return "FAIL"


def run_dimension(dimension, context, log_dir):
    log_dir.mkdir(parents=True, exist_ok=True)
    probes = []
    skipped = []
    for probe in dimension["probes"]:
        if context["fast"] and probe.get("slow") and dimension["id"] not in context["deep_only"]:
            skipped.append(probe["id"])
            continue
        if probe["kind"] == "command":
            probes.append(run_command_probe(probe, context, log_dir))
        elif probe["kind"] == "fixtures":
            probes.append(run_fixtures_probe(probe, context, log_dir))
        else:
            probes.append(
                {
                    "id": probe.get("id", "unknown"),
                    "kind": probe["kind"],
                    "status": "INFRA_ERROR",
                    "detail": "unknown probe kind %r in dimensions.json" % probe["kind"],
                }
            )
    status = combine_dimension_status(probes)
    return {
        "id": dimension["id"],
        "title": dimension["title"],
        "description": dimension.get("description", ""),
        "status": status,
        "probes": probes,
        "skipped": skipped,
    }


def cplus_version(cplus):
    try:
        proc = subprocess.run([cplus, "--version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        if proc.returncode == 0:
            return decode(proc.stdout).strip().splitlines()[0]
    except (OSError, subprocess.TimeoutExpired):
        pass
    return "unknown"


def render_markdown(report):
    lines = [
        "# C+ unified verification matrix",
        "",
        "- commit: `%s`" % report["commit"],
        "- generated: %s" % report["generated_at"],
        "- compiler: `%s`" % report["cplus_version"],
        "- host: %s" % report["host"],
        "- selection: %s" % ", ".join(report["selection"]),
        "- summary: %s" % ", ".join("%s=%d" % (key, report["summary"][key]) for key in STATUSES),
        "",
        "| dimension | status | probes | detail |",
        "| --- | --- | --- | --- |",
    ]
    for dimension in report["dimensions"]:
        details = "; ".join(
            "%s: %s" % (probe["id"], probe["status"]) for probe in dimension["probes"]
        )
        lines.append(
            "| %s | %s | %s | %s |"
            % (dimension["id"], dimension["status"], details, dimension.get("title", ""))
        )
    lines.append("")
    lines.append("A PASS covers only the probe's declared scope; it is not a proof of whole-program safety.")
    return "\n".join(lines) + "\n"


def git_commit():
    try:
        proc = subprocess.run(
            ["git", "rev-parse", "HEAD"], cwd=str(ROOT), stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=10
        )
        if proc.returncode == 0:
            return decode(proc.stdout).strip()
    except (OSError, subprocess.TimeoutExpired):
        pass
    return "unknown"


def main(argv=None):
    parser = argparse.ArgumentParser(description="C+ unified verification matrix")
    parser.add_argument("--manifest", default=str(DEFAULT_MANIFEST))
    parser.add_argument("--cplus", default=os.environ.get("CPLUS_BIN", str(ROOT / "build" / "c+")))
    parser.add_argument("--report-dir", default=str(DEFAULT_REPORT_DIR))
    parser.add_argument("--json", default=None, help="write the JSON report to this path")
    parser.add_argument("--md", default=None, help="write the Markdown report to this path")
    parser.add_argument("--only", default="", help="comma-separated dimension ids")
    parser.add_argument("--fast", action="store_true", help="skip probes marked slow")
    parser.add_argument("--list", action="store_true", help="list dimensions and probes, do not run")
    parser.add_argument("--case-timeout", type=int, default=60)
    args = parser.parse_args(argv)

    manifest = load_manifest(args.manifest)
    dimensions = manifest["dimensions"]
    ids = [dimension["id"] for dimension in dimensions]

    if args.list:
        for dimension in dimensions:
            print("%s: %s" % (dimension["id"], dimension["title"]))
            for probe in dimension["probes"]:
                flags = " (slow)" if probe.get("slow") else ""
                print("  - %s [%s]%s" % (probe["id"], probe["kind"], flags))
        return 0

    selected = dimensions
    if args.only:
        wanted = [item.strip() for item in args.only.split(",") if item.strip()]
        unknown = [item for item in wanted if item not in ids]
        if unknown:
            print("error: unknown dimension(s): %s" % ", ".join(unknown), file=sys.stderr)
            return 2
        selected = [dimension for dimension in dimensions if dimension["id"] in wanted]

    cplus = os.path.abspath(args.cplus)
    report_dir = Path(args.report_dir)
    context = {
        "cplus": cplus,
        "report_dir": str(report_dir),
        "fast": args.fast,
        "deep_only": set([item.strip() for item in args.only.split(",") if item.strip()]),
        "case_timeout": args.case_timeout,
    }

    started = time.time()
    results = []
    for dimension in selected:
        log_dir = report_dir / "logs" / dimension["id"]
        result = run_dimension(dimension, context, log_dir)
        results.append(result)
        print("[%s] %s" % (result["status"], result["id"]))
        for probe in result["probes"]:
            if probe["status"] != "PASS":
                print("    %s: %s" % (probe["id"], probe["detail"]))

    summary = {status: 0 for status in STATUSES}
    for result in results:
        summary[result["status"]] += 1

    report = {
        "schema": 1,
        "commit": git_commit(),
        "generated_at": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "host": "%s/%s" % (platform.system().lower(), platform.machine()),
        "cplus": cplus,
        "cplus_version": cplus_version(cplus) if os.path.isfile(cplus) and os.access(cplus, os.X_OK) else "missing",
        "selection": [result["id"] for result in results],
        "summary": summary,
        "duration_s": round(time.time() - started, 3),
        "dimensions": results,
    }

    report_dir.mkdir(parents=True, exist_ok=True)
    json_path = Path(args.json) if args.json else report_dir / "verification-report.json"
    md_path = Path(args.md) if args.md else report_dir / "verification-report.md"
    json_path.parent.mkdir(parents=True, exist_ok=True)
    md_path.parent.mkdir(parents=True, exist_ok=True)
    json_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    md_path.write_text(render_markdown(report), encoding="utf-8")

    print(
        "verification summary: "
        + ", ".join("%s=%d" % (status, summary[status]) for status in STATUSES)
        + " (%ss)" % report["duration_s"]
    )
    print("report: %s  %s" % (json_path, md_path))
    return 0 if summary["PASS"] == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
