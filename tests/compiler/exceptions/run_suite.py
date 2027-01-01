#!/usr/bin/env python3
"""C+ exception syntax: safe-mode lowering + LEGACY source preservation.

Cases:
- demo.cp: the user's try/catch program with arr.len and scan() compiles and
  runs; invalid runtime input still produces the named rc=111 conversion trap.
- throw/catch: `throw "boom"` is caught, handler sees code and message, and
  execution continues after the try.
- nested try: inner throw is handled by the inner catch, outer continues.
- issue #252 additive error-handling regressions: Result/Optional-style flows
  built from existing constructs (`error` + return code + out parameter, and a
  struct with a presence flag), error propagation through a call chain, bare
  `throw;` rethrow, and consistent runtime failure handling (a fatal bounds
  trap and a catchable conversion trap with the same code 111).
- LEGACY: emitted C is byte-identical to source after one leading #line for
  cases whose source uses only preserved C/C+ syntax.
"""
import json, os, re, subprocess, sys, datetime

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
OUT = os.path.dirname(os.path.abspath(__file__))
CASES = {
    "throw_catch": '''#include "cplus/cplus.h"
int main(void){ try { print("before"); throw "boom"; print("after"); }
 catch (Exception ex) { print("caught", ex.code, ex.message); }
 print("done"); return 0; }
''',
    "nested": '''#include "cplus/cplus.h"
int main(void){ try { try { throw 42; } catch (Exception e) { print("inner", e.code); }
 print("middle"); } catch (Exception e) { print("outer"); } print("end"); return 0; }
''',
    "demo": '''#include "cplus/cplus.h"
int main(void) {
  try { short arr[] = {10,30,50,50};
    for (int idx=0; idx<arr.len; idx++) {
      if (idx==2) { print("Enter value:"); scan(arr[3]); }
      print("Arr is ", arr[idx]);
    }
  } catch (Exception ex) { print("heaven here ;)"); }
  return 0;
}
''',
    # ---- issue #252: Result/Optional-style flows, existing constructs only -
    "result_ok": '''#include "cplus/cplus.h"
#include "stdlib/error.hp"
struct result_int { int ok; int value; };
static int checked_double(int input, struct result_int *out, error *why) {
    error_reset(why);
    if (input < 0) {
        error_fail(why, CPLUS_EXIT_CONVERSION, "negative input");
        out->ok = 0; out->value = -1; return STDLIB_FAIL;
    }
    out->ok = 1; out->value = input * 2; return STDLIB_OK;
}
int main(void) {
    error why = error();
    struct result_int r;
    int rc = checked_double(21, &r, &why);
    print("ok", rc, r.ok, r.value, why.ok(), why.code(), why.category());
    return 0;
}
''',
    "result_fail": '''#include "cplus/cplus.h"
#include "stdlib/error.hp"
struct result_int { int ok; int value; };
static int checked_double(int input, struct result_int *out, error *why) {
    error_reset(why);
    if (input < 0) {
        error_fail(why, CPLUS_EXIT_CONVERSION, "negative input");
        out->ok = 0; out->value = -1; return STDLIB_FAIL;
    }
    out->ok = 1; out->value = input * 2; return STDLIB_OK;
}
int main(void) {
    error why = error();
    struct result_int r;
    int rc = checked_double(-7, &r, &why);
    print("bad", rc, r.ok, why.ok(), why.code(), why.category(), why.what());
    return 0;
}
''',
    "optional_lookup": '''#include "cplus/cplus.h"
struct maybe_int { int present; int value; };
static struct maybe_int find_value(const int *data, int count, int target) {
    struct maybe_int found;
    found.present = 0; found.value = -1;
    for (int i = 0; i < count; ++i) {
        if (data[i] == target) { found.present = 1; found.value = data[i]; break; }
    }
    return found;
}
int main(void) {
    int data[4] = {4, 8, 15, 16};
    struct maybe_int hit = find_value(data, 4, 15);
    struct maybe_int miss = find_value(data, 4, 99);
    print("present", hit.present, hit.value, miss.present, miss.value);
    return 0;
}
''',
    "error_chain": '''#include "cplus/cplus.h"
#include "stdlib/error.hp"
static int leaf(int input, error *why) {
    if (input <= 0) { error_fail(why, CPLUS_EXIT_IO, "leaf refused input"); return STDLIB_FAIL; }
    return STDLIB_OK;
}
static int middle(int input, error *why) {
    int rc = leaf(input, why);
    if (rc != STDLIB_OK) return rc;
    return leaf(input + 1, why);
}
static int top(int input, error *why) { return middle(input, why); }
int main(void) {
    error why = error();
    int rc = top(0, &why);
    print("top", rc, why.ok(), why.code(), why.category(), why.what());
    return 0;
}
''',
    "rethrow_chain": '''#include "cplus/cplus.h"
int main(void) {
    try {
        try { throw "inner boom"; }
        catch (Exception e) { print("inner", e.code, e.message); throw; }
    } catch (Exception e) { print("outer", e.code, e.message); }
    print("done"); return 0;
}
''',
    "auto_runtime_catch": '''#include "cplus/cplus.h"
int main(void) {
    short v = 0;
    print("start");
    try { scan(v); print("value", v); }
    catch (Exception ex) { print("caught", ex.code, ex.message); }
    print("done"); return 0;
}
''',
    "fatal_bounds_trap": '''#include "cplus/cplus.h"
int main(void) {
    int a[4] = {1, 2, 3, 4};
    int i = 0;
    print("idx"); scan(i); print(a[i]);
    return 0;
}
''',
}

# Cases whose C+ syntax is lowered (class methods / `arr.len`) cannot have
# byte-identical LEGACY source.  Every other case still asserts preservation.
NO_LEGACY_ASSERT = {"demo", "result_ok", "result_fail", "error_chain"}
EXTRA_BUILD_FLAGS = {"auto_runtime_catch": ["--auto-runtime"]}
EXPECT_STDOUT = {
    "result_ok": "ok 0 1 42 1 0 0\n",
    "result_fail": "bad -1 0 0 111 1 negative input\n",
    "optional_lookup": "present 1 15 0 -1\n",
    "error_chain": "top -1 0 109 3 leaf refused input\n",
    "rethrow_chain": "inner 1 inner boom\nouter 1 inner boom\ndone\n",
}


def run(args, data=None):
    return subprocess.run(args, input=(data.encode() if data else None),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=60)


def main():
    rows, fails = [], []
    for name, src in CASES.items():
        path = os.path.join(OUT, name + ".cp")
        open(path, "w").write(src)
        exe = os.path.join(OUT, name + ".bin")
        build_cmd = ([BIN, "--default", "--sanitize=none"] +
                     EXTRA_BUILD_FLAGS.get(name, []) + [path, "-o", exe])
        b = run(build_cmd)
        rec = {"case": name, "build_rc": b.returncode,
               "build_cmd": build_cmd,
               "build_stderr": b.stderr.decode(errors="replace")[:400]}
        if name == "throw_catch":
            r = run([exe])
            rec["run_rc"] = r.returncode
            rec["stdout"] = r.stdout.decode(errors="replace")
            ok = rec["stdout"] == "before\ncaught 1 boom\ndone\n" and r.returncode == 0
        elif name == "nested":
            r = run([exe])
            rec["run_rc"] = r.returncode
            rec["stdout"] = r.stdout.decode(errors="replace")
            ok = rec["stdout"] == "inner 42\nmiddle\nend\n" and r.returncode == 0
        elif name == "demo":
            good = run([exe], "123\n")
            bad = run([exe], "0xFFFFFF\n")
            rec["good_rc"] = good.returncode
            rec["bad_rc"] = bad.returncode
            rec["bad_stderr"] = bad.stderr.decode(errors="replace")[:300]
            ok = (good.returncode == 0 and "Arr is  123" in good.stdout.decode() and
                  bad.returncode == 111 and "input overflow" in rec["bad_stderr"])
        elif name in EXPECT_STDOUT:
            r = run([exe])
            rec["run_rc"] = r.returncode
            rec["stdout"] = r.stdout.decode(errors="replace")
            ok = (r.returncode == 0 and rec["stdout"] == EXPECT_STDOUT[name])
        elif name == "auto_runtime_catch":
            good = run([exe], "123\n")
            bad = run([exe], "0xFFFFFF\n")
            rec["good_rc"] = good.returncode
            rec["good_stdout"] = good.stdout.decode(errors="replace")
            rec["bad_rc"] = bad.returncode
            rec["bad_stdout"] = bad.stdout.decode(errors="replace")
            rec["bad_stderr"] = bad.stderr.decode(errors="replace")[:300]
            ok = (good.returncode == 0 and
                  rec["good_stdout"] == "start\nvalue 123\ndone\n" and
                  bad.returncode == 0 and
                  rec["bad_stdout"] == "start\ncaught 111 input overflow\ndone\n" and
                  "input overflow" in rec["bad_stderr"] and
                  "cannot store '0xFFFFFF' into 'v'" in rec["bad_stderr"])
        elif name == "fatal_bounds_trap":
            good = run([exe], "0\n")
            bad = run([exe], "9\n")
            rec["good_rc"] = good.returncode
            rec["good_stdout"] = good.stdout.decode(errors="replace")
            rec["bad_rc"] = bad.returncode
            rec["bad_stdout"] = bad.stdout.decode(errors="replace")
            rec["bad_stderr"] = bad.stderr.decode(errors="replace")[:300]
            ok = (good.returncode == 0 and rec["good_stdout"] == "idx\n1\n" and
                  bad.returncode == -6 and rec["bad_stdout"] == "idx\n" and
                  rec["bad_stderr"] ==
                  "C+ error: index 9 is outside the bounds of 'a' (length 4)\n")
        # LEGACY preserves the original source bytes after #line.
        gen = os.path.join(OUT, name + ".legacy.c")
        lb = run([BIN, "--legacy-c", "--sanitize=none", "--emit-c",
                  gen, path, "-o", os.path.join(OUT, name + ".legacy.bin")])
        raw = open(path, "rb").read()
        em = open(gen, "rb").read() if os.path.exists(gen) else b""
        m = re.match(rb'^#line \d+ "[^"]*"\n', em)
        rec["legacy_build_rc"] = lb.returncode
        rec["legacy_source_identical"] = bool(m) and em[m.end():] == raw
        # LEGACY preserves ordinary C bytes; C+ syntax such as `arr.len` or
        # class methods is still lowered, and `try` is not plain C (so its
        # build may fail).
        if name not in NO_LEGACY_ASSERT:
            ok = ok and rec["legacy_source_identical"]
        rec["status"] = "PASS" if ok else "FAIL"
        rows.append(rec)
        if not ok:
            fails.append(name)
        print("%-14s %s" % (name, rec["status"]))
    payload = {"generated": datetime.datetime.now(datetime.timezone.utc).isoformat(),
               "binary": BIN, "results": rows, "failures": fails}
    json.dump(payload, open(os.path.join(OUT, "summary.json"), "w"), indent=2)
    with open(os.path.join(OUT, "summary.txt"), "w") as f:
        f.write("C+ exception handling evidence\n")
        for r in rows:
            f.write("%-14s %s\n" % (r["case"], r["status"]))
        f.write("\nfailures: %d\n" % len(fails))
    print("exceptions: %d cases, %d failures" % (len(rows), len(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
