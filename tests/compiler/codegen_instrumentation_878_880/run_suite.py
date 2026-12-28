#!/usr/bin/env python3
"""Codegen instrumentation regressions for issues #878, #879 and #880.

#878: native checked-arithmetic guards took the address of bit-fields and
      vector elements and rejected valid programs under --no-sanitize.
#879: the safe-mode non-null pass wrapped vector subscripts in CPLUS_NONNULL,
      emitting invalid C for vector-extension variables.
#880: `auto` initialised from a bit-field emitted `__typeof__(s.field)`.

Each case must compile, run and produce the expected output; the checks stay
enabled (an overflow through a non-addressable lvalue still traps, and pointer
dereferences are still wrapped in CPLUS_NONNULL).

Run: CPLUS_BIN=$PWD/build/c+ python3 \
        tests/compiler/codegen_instrumentation_878_880/run_suite.py
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))


def run(argv, timeout=90):
    p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


BF_INC = r'''#include <stdio.h>
typedef struct { unsigned int b : 5; } B;
int main(void) {
  B s = {3};
  s.b++;
  printf("%u\n", s.b);
  return s.b == 4 ? 0 : 1;
}
'''

BF_CMPD = r'''#include <stdio.h>
typedef struct { int b : 5; } B;
int main(int argc, char **argv) {
  (void)argv;
  B s = {3};
  int k = argc + 1;
  s.b += k;
  printf("%d\n", s.b);
  return 0;
}
'''

VEC_INC = r'''#include <stdio.h>
typedef int v4si __attribute__((vector_size(16)));
int main(void) {
  v4si v = {1, 2, 3, 4};
  v[1]++;
  printf("%d\n", v[1]);
  return v[1] == 3 ? 0 : 1;
}
'''

VEC_INDEX_SIDE_EFFECT_INC = r'''#include <stdio.h>
typedef int v4si __attribute__((vector_size(16)));
int main(void) {
  v4si v = {1, 2, 3, 4};
  int i = 0;
  v[i++]++;
  printf("%d %d\n", v[0], i);
  return 0;
}
'''

VEC_INDEX_SIDE_EFFECT_CMPD = r'''#include <stdio.h>
typedef int v4si __attribute__((vector_size(16)));
int main(void) {
  v4si v = {1, 2, 3, 4};
  int i = 0;
  v[i++] += 10;
  printf("%d %d\n", v[0], i);
  return 0;
}
'''

BITFIELD_BASE_SIDE_EFFECT = r'''#include <stdio.h>
typedef struct { int b : 5; } B;
int main(void) {
  B arr[2] = { {3}, {4} };
  int j = 0;
  arr[j++].b++;
  printf("%d %d\n", arr[0].b, j);
  return 0;
}
'''

VEC_TRAP = r'''#include <stdio.h>
#include <limits.h>
typedef int v4si __attribute__((vector_size(16)));
int main(int argc, char **argv) {
  (void)argv;
  v4si v = {INT_MAX, 2, 3, 4};
  v[0] += argc;
  printf("%d\n", v[0]);
  return 0;
}
'''

VEC_SUBSCRIPT_CALL = r'''#include <stdio.h>
typedef int v4si __attribute__((vector_size(16)));
static int take(int x) { return x; }
int main(void) {
  v4si v = {1, 2, 3, 4};
  printf("%d\n", take(v[2]));
  return 0;
}
'''

PTR_DEREF_CALL = r'''#include <stdio.h>
static int take(int x) { return x; }
int main(void) {
  int x = 5;
  int *p = &x;
  int y = *p;
  printf("%d\n", take(y));
  return 0;
}
'''

AUTO_BITFIELD = r'''#include <stdio.h>
typedef struct { int a : 5; unsigned int b : 4; } S;
int main(void) {
  S s = { -3, 9 };
  auto x = s.a;
  auto y = s.b;
  printf("%d %u\n", x, y);
  return 0;
}
'''

AUTO_BITFIELD_PAREN = r'''#include <stdio.h>
typedef struct { int a : 5; unsigned int b : 4; } S;
int main(void) {
  S s = { -3, 9 };
  auto y = (s.b);
  printf("%u\n", y);
  return 0;
}
'''


def main():
    if not os.path.exists(BIN):
        print("missing c+ binary at " + BIN, file=sys.stderr)
        return 2
    failures = 0

    def record(name, ok, detail):
        nonlocal failures
        if not ok:
            failures += 1
        print(("PASS " if ok else "FAIL ") + name + ": " + detail)

    with tempfile.TemporaryDirectory(prefix="cplus_codegen_878_880_") as td:
        def compile_run(name, src, expected, flags=None, extra_check=None):
            path = os.path.join(td, name + ".cp")
            with open(path, "w") as f:
                f.write(src)
            exe = os.path.join(td, name + ".bin")
            argv = [BIN] + (flags or ["--no-sanitize"]) + [path, "-o", exe]
            rc, out, err = run(argv)
            if rc != 0:
                record(name, False, "compile rc=%d %s" % (rc, (out + err)[:400]))
                return
            rc2, o2, e2 = run([exe])
            ok = rc2 == 0 and o2.strip() == expected
            detail = "run rc=%d out=%r want=%r" % (rc2, o2.strip(), expected)
            if ok and extra_check:
                c_rc, c_out, c_err = run([
                    BIN] + (flags or ["--no-sanitize"]) + ["-E", path])
                text = c_out + c_err
                c_ok, c_detail = extra_check(text)
                ok = c_ok
                detail += " " + c_detail
            record(name, ok, detail)

        compile_run("issue878_bitfield_inc", BF_INC, "4",
                    extra_check=lambda t: (
                        "CPLUS_INC_BF(" in t,
                        "emitted CPLUS_INC_BF(%s)" % ("CPLUS_INC_BF(" in t)))
        compile_run("issue878_bitfield_compound", BF_CMPD, "5",
                    extra_check=lambda t: (
                        "CPLUS_CMPD_BIN_BF(" in t,
                        "emitted CPLUS_CMPD_BIN_BF(%s)" %
                        ("CPLUS_CMPD_BIN_BF(" in t)))
        compile_run("issue878_vector_inc", VEC_INC, "3",
                    extra_check=lambda t: (
                        "CPLUS_INC_VEC(" in t,
                        "emitted CPLUS_INC_VEC(%s)" % ("CPLUS_INC_VEC(" in t)))
        compile_run("issue878_vector_index_inc_once",
                    VEC_INDEX_SIDE_EFFECT_INC, "2 1")
        compile_run("issue878_vector_index_compound_once",
                    VEC_INDEX_SIDE_EFFECT_CMPD, "11 1")
        compile_run("issue878_bitfield_base_index_once",
                    BITFIELD_BASE_SIDE_EFFECT, "4 1")
        compile_run("issue879_vector_subscript_call", VEC_SUBSCRIPT_CALL, "3",
                    extra_check=lambda t: (
                        "CPLUS_NONNULL(v)" not in t,
                        "vector subscript not wrapped (%s)" %
                        ("CPLUS_NONNULL(v)" not in t)))
        compile_run("issue879_vector_subscript_call_default",
                    VEC_SUBSCRIPT_CALL, "3", flags=["--no-werror"])
        compile_run("issue879_pointer_deref_still_checked", PTR_DEREF_CALL, "5",
                    extra_check=lambda t: (
                        "CPLUS_NONNULL(p)" in t,
                        "pointer deref still wrapped (%s)" %
                        ("CPLUS_NONNULL(p)" in t)))
        compile_run("issue880_auto_bitfield", AUTO_BITFIELD, "-3 9",
                    extra_check=lambda t: (
                        "__typeof__((0," in t,
                        "bit-field auto decayed (%s)" %
                        ("__typeof__((0," in t)))
        compile_run("issue880_auto_bitfield_default", AUTO_BITFIELD, "-3 9",
                    flags=["--no-werror"])
        compile_run("issue880_auto_bitfield_paren", AUTO_BITFIELD_PAREN, "9",
                    extra_check=lambda t: (
                        "__typeof__((0," in t,
                        "parenthesized bit-field auto decayed (%s)" %
                        ("__typeof__((0," in t)))

        # The checked-arithmetic guard must still trap on overflow through a
        # non-addressable vector element.
        path = os.path.join(td, "issue878_vector_overflow_trap.cp")
        with open(path, "w") as f:
            f.write(VEC_TRAP)
        exe = os.path.join(td, "issue878_vector_overflow_trap.bin")
        rc, out, err = run([BIN, "--no-sanitize", path, "-o", exe])
        if rc != 0:
            record("issue878_vector_overflow_trap", False,
                   "compile rc=%d %s" % (rc, (out + err)[:400]))
        else:
            rc2, o2, e2 = run([exe])
            text = o2 + e2
            ok = rc2 != 0 and "signed integer overflow" in text
            record("issue878_vector_overflow_trap", ok,
                   "run rc=%d text=%r" % (rc2, text.strip()[:200]))

    print("\ncodegen_instrumentation_878_880: %d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
