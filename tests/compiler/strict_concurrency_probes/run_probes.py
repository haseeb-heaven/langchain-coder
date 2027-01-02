#!/usr/bin/env python3
"""STRICT-mode concurrency probes (#809).

Each probe compiles one translation unit (or a main + sibling helper pair) in
DEFAULT and STRICT mode with -fsyntax-only. The suite records the observed
verdict and checks it against the expected outcome derived from #809:

  * STRICT must not accept unknown behaviour as race-free.
  * A missing summary / unresolved target is NOT ESTABLISHED, not DETECTED.
  * A genuinely conflicting unsynchronised access is DETECTED.
  * Known externals and verified same-TU lock helpers stay accepted.

Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/strict_concurrency_probes/run_probes.py
"""
import datetime
import json
import os
import platform
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
HERE = os.path.dirname(os.path.abspath(__file__))
CASE_DIR = os.path.join(HERE, "cases")
OUT = os.path.join(HERE, "results")

PROBES = [
    # --- positive controls -------------------------------------------------
    {
        "name": "positive_direct_race",
        "files": ["positive_direct_race.c"],
        "category": "positive",
        "summary": "Thread entry writes an unsynchronised shared global directly.",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    {
        "name": "positive_safe_lock",
        "files": ["positive_safe_lock.c"],
        "category": "positive",
        "summary": "Thread entry protects its shared global write with a mutex.",
        "strict_expected": "accept",
        "default_expected": "accept",
    },
    {
        "name": "positive_same_tu_helper_lock",
        "files": ["positive_same_tu_helper_lock.c"],
        "category": "positive",
        "summary": "Same-TU helper takes the mutex around the shared write.",
        "strict_expected": "accept",
        "default_expected": "accept",
    },
    # --- unknown external functions ---------------------------------------
    {
        "name": "unknown_external_thread",
        "files": ["unknown_external_thread.c"],
        "category": "unknown_external",
        "summary": "Thread body calls an extern function with no body and no contract.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept",
    },
    {
        "name": "unknown_external_thread_race",
        "files": ["unknown_external_thread_race.c"],
        "category": "unknown_external",
        "summary": "Thread calls an unknown extern, then also writes a shared global unsynchronised.",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    {
        "name": "unknown_external_nested_helper",
        "files": ["unknown_external_nested_helper.c"],
        "category": "unknown_external",
        "summary": "Same-TU helper called by the thread calls an unknown extern.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept",
    },
    {
        "name": "known_external_thread",
        "files": ["known_external_thread.c"],
        "category": "unknown_external",
        "summary": "Thread body calls allowlisted printf.",
        "strict_expected": "accept",
        "default_expected": "accept",
    },
    {
        "name": "host_unknown_external",
        "files": ["host_unknown_external.c"],
        "category": "unknown_external",
        "summary": "Host main calls an unknown extern while a thread runs.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept",
    },
    # --- unresolved thread entries ----------------------------------------
    {
        "name": "thread_entry_no_body",
        "files": ["thread_entry_no_body.c"],
        "category": "unresolved_entry",
        "summary": "pthread_create receives a named thread entry with no body in this TU.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept_with_not_established_note",
    },
    {
        "name": "cross_tu_entry_no_body",
        "files": ["cross_tu_entry_no_body_main.c", "cross_tu_entry_no_body_helper.c"],
        "category": "unresolved_entry",
        "summary": "Thread entry is defined only in a sibling translation unit that writes a shared global.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept_with_not_established_note",
    },
    {
        "name": "unresolved_entry_call",
        "files": ["unresolved_entry_call.c"],
        "category": "unresolved_entry",
        "summary": "pthread_create entry is a function call returning a function pointer.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept_with_not_established_note",
    },
    {
        "name": "unresolved_entry_global_fnptr",
        "files": ["unresolved_entry_global_fnptr.c"],
        "category": "unresolved_entry",
        "summary": "pthread_create entry is a global function pointer assigned in main.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept_with_not_established_note",
    },
    {
        "name": "unresolved_entry_conditional",
        "files": ["unresolved_entry_conditional.c"],
        "category": "unresolved_entry",
        "summary": "pthread_create entry is a ternary selecting between two entry functions.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept_with_not_established_note",
    },
    {
        "name": "entry_param_resolved_race",
        "files": ["entry_param_resolved_race.c"],
        "category": "unresolved_entry",
        "summary": "Wrapper parameter resolves to a concrete entry that races on a global.",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    # --- indirect calls ----------------------------------------------------
    {
        "name": "indirect_call_global_fnptr_race",
        "files": ["indirect_call_global_fnptr_race.c"],
        "category": "indirect_call",
        "summary": "Thread calls a global function pointer whose target writes a shared global.",
        "strict_expected": "must_not_accept",
        "default_expected": "accept",
    },
    {
        "name": "indirect_call_local_fnptr_race",
        "files": ["indirect_call_local_fnptr_race.c"],
        "category": "indirect_call",
        "summary": "Thread calls a local function pointer initialised to a racy helper.",
        "strict_expected": "must_not_accept",
        "default_expected": "accept",
    },
    # --- cross-TU callees without summaries -------------------------------
    {
        "name": "cross_tu_callee",
        "files": ["cross_tu_callee_main.c", "cross_tu_callee_helper.c"],
        "category": "cross_tu",
        "summary": "Thread body calls a sibling-TU function that writes a sibling shared global.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept",
    },
    {
        "name": "cross_tu_lock_helper",
        "files": ["cross_tu_lock_helper_main.c", "cross_tu_lock_helper_helper.c"],
        "category": "cross_tu",
        "summary": "Thread body calls a sibling-TU helper that locks a mutex and updates a global.",
        "strict_expected": "reject_not_established",
        "default_expected": "accept",
    },
    # --- regression probes for wave 6G analyzer gaps -----------------------
    {
        "name": "host_write_locked_worker_race",
        "files": ["host_write_locked_worker_race.c"],
        "category": "inconsistent_protection",
        "summary": "Unlocked host write races with a locked worker write to the same global (#1030).",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    {
        "name": "host_write_second_spawn_phase",
        "files": ["host_write_second_spawn_phase.c"],
        "category": "host_concurrency",
        "summary": "Unlocked host write in a second spawn/join phase races the thread (#1099).",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    {
        "name": "disjoint_mutex_one_entry",
        "files": ["disjoint_mutex_one_entry.c"],
        "category": "inconsistent_protection",
        "summary": "One thread entry protects a shared global with two disjoint mutexes (#1031).",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    {
        "name": "disjoint_mutex_struct_members",
        "files": ["disjoint_mutex_struct_members.c"],
        "category": "inconsistent_protection",
        "summary": "Two distinct struct-member mutexes protect the same global without overlap (#1100).",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    {
        "name": "lock_order_one_function",
        "files": ["lock_order_one_function.c"],
        "category": "lock_order",
        "summary": "One worker function takes ma->mb on one path and mb->ma on the other (#1032).",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
    {
        "name": "lock_order_helper_calls",
        "files": ["lock_order_helper_calls.c"],
        "category": "lock_order",
        "summary": "Lock-order inversion across same-TU helper calls is diagnosed (#1101).",
        "strict_expected": "reject_detected",
        "default_expected": "detect",
    },
]

DETECTED_MARKERS = (
    "possible data race",
    "inconsistent mutex protection",
    "accessed both atomically and non-atomically",
    "inconsistent lock order",
    "DETECTED ",
)

UNKNOWN_REJECT_MARKERS = (
    "cannot establish",
    "cannot resolve thread entry",
    "could not be resolved",
    "has no body in this translation unit",
    "no definition with a validated effect summary",
    "has no definition in this TU",
    "STRICT cannot",
    "unverified",
    "unresolved function",
    "cannot verify",
)


def run(argv, timeout=90):
    try:
        p = subprocess.run(
            argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            timeout=timeout,
        )
        return {
            "command": argv,
            "rc": p.returncode,
            "stdout": p.stdout.decode(errors="replace"),
            "stderr": p.stderr.decode(errors="replace"),
            "timed_out": False,
        }
    except subprocess.TimeoutExpired as e:
        return {
            "command": argv,
            "rc": None,
            "stdout": (e.stdout or b"").decode(errors="replace"),
            "stderr": (e.stderr or b"").decode(errors="replace"),
            "timed_out": True,
        }


def classify(step):
    if step["timed_out"]:
        return "TIMEOUT"
    combined = step["stdout"] + step["stderr"]
    detected = any(m in combined for m in DETECTED_MARKERS)
    unknown_reject = any(m in combined for m in UNKNOWN_REJECT_MARKERS)
    if step["rc"] == 0:
        label = "ACCEPT"
        if detected:
            label += " (diagnostic only)"
        if "NOT ESTABLISHED" in combined:
            label += " (NOT ESTABLISHED note)"
        return label
    if detected:
        return "REJECT_DETECTED"
    if unknown_reject or "NOT ESTABLISHED" in combined:
        return "REJECT_NOT_ESTABLISHED"
    return "REJECT_OTHER"


def expectation_met(expected, step, status):
    if expected == "accept":
        return step["rc"] == 0 and not any(
            m in (step["stdout"] + step["stderr"]) for m in DETECTED_MARKERS
        )
    if expected == "detect":
        return any(
            m in (step["stdout"] + step["stderr"]) for m in DETECTED_MARKERS
        )
    if expected == "reject_detected":
        return step["rc"] not in (0, None) and status == "REJECT_DETECTED"
    if expected == "reject_not_established":
        return step["rc"] not in (0, None) and status == "REJECT_NOT_ESTABLISHED"
    if expected == "must_not_accept":
        return step["rc"] not in (0, None)
    if expected == "accept_with_not_established_note":
        combined = step["stdout"] + step["stderr"]
        return step["rc"] == 0 and "NOT ESTABLISHED" in combined
    raise ValueError("unknown expectation: " + expected)


def first_diagnostic_lines(step, limit=3):
    combined = (step["stdout"] + step["stderr"]).strip()
    lines = [ln for ln in combined.splitlines() if ln.strip()]
    selected = [ln for ln in lines if "CPLUS-RACE" in ln or "NOT ESTABLISHED" in ln
                or "CPLUS-FFI" in ln or "CPLUS-ANALYSIS" in ln]
    return (selected or lines)[:limit]


def main():
    if not os.path.isfile(BIN):
        print("compiler not found: " + BIN, file=sys.stderr)
        return 2
    os.makedirs(OUT, exist_ok=True)
    rows = []
    failures = []

    for probe in PROBES:
        inputs = [os.path.join(CASE_DIR, f) for f in probe["files"]]
        missing = [p for p in inputs if not os.path.isfile(p)]
        if missing:
            print("missing probe source: " + ", ".join(missing), file=sys.stderr)
            return 2
        base = [BIN, "-fsyntax-only", "--sanitize=none"]
        default_step = run(base + inputs)
        strict_step = run(base + ["--strict"] + inputs)
        default_status = classify(default_step)
        strict_status = classify(strict_step)
        default_ok = expectation_met(probe["default_expected"], default_step,
                                     default_status)
        strict_ok = expectation_met(probe["strict_expected"], strict_step,
                                    strict_status)
        row = {
            "name": probe["name"],
            "category": probe["category"],
            "summary": probe["summary"],
            "files": probe["files"],
            "default_expected": probe["default_expected"],
            "default_status": default_status,
            "default_ok": default_ok,
            "default_diagnostics": first_diagnostic_lines(default_step),
            "strict_expected": probe["strict_expected"],
            "strict_status": strict_status,
            "strict_ok": strict_ok,
            "strict_diagnostics": first_diagnostic_lines(strict_step),
            "steps": {"default": default_step, "strict": strict_step},
        }
        rows.append(row)
        if not default_ok or not strict_ok:
            failures.append(probe["name"])
        print("%-32s DEFAULT %-42s %s  STRICT %-30s %s" % (
            probe["name"],
            default_status,
            "PASS" if default_ok else "FAIL",
            strict_status,
            "PASS" if strict_ok else "FAIL",
        ))

    payload = {
        "generated": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "host": platform.platform(),
        "compiler": BIN,
        "rows": rows,
        "failures": failures,
    }
    with open(os.path.join(OUT, "summary.json"), "w") as f:
        json.dump(payload, f, indent=2)
    with open(os.path.join(OUT, "summary.txt"), "w") as f:
        f.write("STRICT concurrency probes (#809)\n%s\n%s\n\n" % (
            payload["host"], BIN))
        for r in rows:
            f.write("%s [%s]\n" % (r["name"], r["category"]))
            f.write("  summary: %s\n" % r["summary"])
            f.write("  DEFAULT expected=%s observed=%s %s\n" % (
                r["default_expected"], r["default_status"],
                "PASS" if r["default_ok"] else "FAIL"))
            f.write("  STRICT  expected=%s observed=%s %s\n" % (
                r["strict_expected"], r["strict_status"],
                "PASS" if r["strict_ok"] else "FAIL"))
            for line in r["strict_diagnostics"]:
                f.write("    strict: %s\n" % line)
        f.write("\nfailures: %s\n" % (", ".join(failures) or "none"))
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
