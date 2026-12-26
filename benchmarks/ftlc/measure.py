#!/usr/bin/env python3
"""Four-compiler benchmark: C+ (safe/legacy), GCC, Clang, FTLC.

Run from anywhere after installing gcc-14, clang, ftlc and c+:

  FTLC_BIN=~/.ftlc/bin/ftlc CPLUS_BIN=/path/to/c+ python3 benchmarks/ftlc/measure.py

It builds benchmarks/ftlc/bench8b.c and benchmarks/bounds_sum.c with every
compiler, verifies stdout + exit code, then times interleaved rounds and writes
raw samples to the path given by OUT (default benchmarks/ftlc/results-out.json).
"""
import json
import os
import shutil
import statistics
import subprocess
import time

ROOT = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(ROOT))
SOURCES = {
    "bench8b": os.path.join(ROOT, "bench8b.c"),
    "bounds_sum": os.path.join(REPO, "benchmarks", "bounds_sum.c"),
}
BIN = os.path.abspath(os.environ.get("BIN_DIR", os.path.join(ROOT, "bins")))
OUT = os.path.abspath(os.environ.get("OUT", os.path.join(ROOT, "results-out.json")))

GCC = os.environ.get("GCC_BIN", "/opt/homebrew/bin/gcc-14")
CLANG = os.environ.get("CLANG_BIN", "/usr/bin/clang")
FTLC = os.environ.get("FTLC_BIN", shutil.which("ftlc") or os.path.expanduser("~/.ftlc/bin/ftlc"))
CPLUS = os.environ.get("CPLUS_BIN", "c+")
NICE = ["nice", "-n", "10"]
CCS = ["clang", "cp_safe", "cp_legacy", "gcc", "ftlc"]
PROGS = ["bench8b", "bounds_sum"]
CC_SAMPLES = 6
ROUNDS = {"bench8b": 5, "bounds_sum": 15}


def cmd_for(cc, src, out):
    if cc == "gcc":
        return NICE + [GCC, "-O2", "-mmacosx-version-min=27.0", "-o", out, src]
    if cc == "clang":
        return NICE + [CLANG, "-O2", "-o", out, src]
    if cc == "ftlc":
        return NICE + [FTLC, "-o", out, src]
    if cc == "cp_safe":
        return NICE + [CPLUS, "build", src, "--release", "-o", out]
    if cc == "cp_legacy":
        return NICE + [CPLUS, "build", src, "--release", "--legacy-c", "-o", out]
    raise ValueError(cc)


def compile_once(cc, prog):
    src = SOURCES[prog]
    out = os.path.join(BIN, f"run_{prog}_{cc}")
    if os.path.exists(out):
        os.remove(out)
    t0 = time.perf_counter()
    p = subprocess.run(cmd_for(cc, src, out), capture_output=True, text=True)
    dt = time.perf_counter() - t0
    if p.returncode != 0:
        raise SystemExit(f"build failed: {prog} {cc}\n{p.stderr}")
    return round(dt, 4), out


def run_bin(path):
    t0 = time.perf_counter()
    p = subprocess.run([path], capture_output=True, text=True)
    return time.perf_counter() - t0, p.stdout.strip(), p.returncode


def load():
    return round(os.getloadavg()[0], 2)


def main():
    os.makedirs(BIN, exist_ok=True)
    out = {
        "host": subprocess.run(["uname", "-m"], capture_output=True, text=True).stdout.strip(),
        "os": subprocess.run(["sw_vers", "-productVersion"], capture_output=True, text=True).stdout.strip(),
        "load_at_start": load(),
        "compilers": {},
        "compile_samples_s": {},
        "runtime_samples_s": {},
        "runtime_median_s": {},
        "runtime_min_s": {},
        "runtime_max_s": {},
        "runtime_spread_pct": {},
        "correctness": {},
        "load_per_round": [],
    }
    out["compilers"] = {
        "gcc": subprocess.run([GCC, "--version"], capture_output=True, text=True).stdout.splitlines()[0],
        "clang": subprocess.run([CLANG, "--version"], capture_output=True, text=True).stdout.splitlines()[0],
        "ftlc": subprocess.run([FTLC, "--version"], capture_output=True, text=True).stdout.splitlines()[0],
        "cplus": subprocess.run([CPLUS, "--version"], capture_output=True, text=True).stdout.splitlines()[0],
    }
    for prog in PROGS:
        out["compile_samples_s"][prog] = {}
        out["runtime_samples_s"][prog] = {}
        out["correctness"][prog] = {}
        for cc in CCS:
            out["compile_samples_s"][prog][cc] = []
            for _ in range(CC_SAMPLES):
                dt, path = compile_once(cc, prog)
                out["compile_samples_s"][prog][cc].append(dt)
            # correctness first: same stdout and exit code across every build
            _, so, rc = run_bin(path)
            out["correctness"][prog][cc] = {"stdout": so, "rc": rc, "size_bytes": os.path.getsize(path)}
            print("compile", prog, cc, out["compile_samples_s"][prog][cc], flush=True)
        distinct = {json.dumps(v, sort_keys=True) for v in out["correctness"][prog].values() if "stdout" in v}
        outs = {(v["stdout"], v["rc"]) for v in out["correctness"][prog].values()}
        if len(outs) != 1:
            raise SystemExit(f"output mismatch for {prog}: {outs}")
        print("correctness", prog, outs, "distinct_outputs=", len(distinct), flush=True)

        times = {cc: [] for cc in CCS}
        for cc in CCS:
            path = os.path.join(BIN, f"run_{prog}_{cc}")
            dt, so, rc = run_bin(path)
            print(f"warmup {prog} {cc} {dt:.4f}s out={so} rc={rc}", flush=True)
        for r in range(ROUNDS[prog]):
            for cc in CCS:
                path = os.path.join(BIN, f"run_{prog}_{cc}")
                dt, so, rc = run_bin(path)
                if so != out["correctness"][prog][cc]["stdout"] or rc != out["correctness"][prog][cc]["rc"]:
                    raise SystemExit(f"checksum mismatch {prog} {cc}: {so} rc={rc}")
                times[cc].append(round(dt, 6))
            out["load_per_round"].append({"program": prog, "round": r + 1, "load_1m": load()})
            print(f"round {prog} {r + 1}/{ROUNDS[prog]} load={load():.2f} "
                  + " ".join(f"{cc}={times[cc][-1]:.4f}" for cc in CCS), flush=True)
        out["runtime_median_s"][prog] = {}
        out["runtime_min_s"][prog] = {}
        out["runtime_max_s"][prog] = {}
        out["runtime_spread_pct"][prog] = {}
        for cc in CCS:
            ts = times[cc]
            out["runtime_samples_s"][prog][cc] = ts
            med = statistics.median(ts)
            out["runtime_median_s"][prog][cc] = round(med, 4)
            out["runtime_min_s"][prog][cc] = min(ts)
            out["runtime_max_s"][prog][cc] = max(ts)
            out["runtime_spread_pct"][prog][cc] = round((max(ts) - min(ts)) / med * 100, 1)
            print(f"{prog} {cc} median={med:.4f}s min={min(ts):.4f}s max={max(ts):.4f}s", flush=True)
    out["load_at_end"] = load()
    json.dump(out, open(OUT, "w"), indent=1)
    print("wrote", OUT, flush=True)


if __name__ == "__main__":
    main()
