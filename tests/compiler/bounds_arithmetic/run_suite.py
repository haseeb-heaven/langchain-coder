#!/usr/bin/env python3
"""Bounds and arithmetic regressions for issues #830, #831 and #832.

Covers static constant folding (integer narrowing and unsigned wrap), commuted
pointer arithmetic guard generation, pointer increment unproven-offset checks,
and generated checks under optimization. Valid cases are compared against the
host C compiler when available.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
OUT = os.path.dirname(os.path.abspath(__file__))
CC = shutil.which("cc") or shutil.which("clang")


def run(cmd, timeout=120):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def main():
    if not os.path.exists(BIN):
        print("missing c+ binary at " + BIN, file=sys.stderr)
        return 2
    records = []
    failures = []

    def record(name, ok, detail):
        records.append({"name": name, "passed": bool(ok), "detail": detail})
        print(("PASS " if ok else "FAIL ") + name + ": " + detail)
        if not ok:
            failures.append(name)

    with tempfile.TemporaryDirectory(prefix="cplus_bounds_arith_") as td:
        def casedir(name):
            d = os.path.join(td, name)
            os.makedirs(d, exist_ok=True)
            return d

        def write_case(name, src, ext=".cp"):
            d = casedir(name)
            path = os.path.join(d, name + ext)
            with open(path, "w") as f:
                f.write(src)
            return path

        def compile_and_run(name, src, mode_flags, want_out, extra=None, args=None):
            d = casedir(name)
            path = write_case(name, src)
            exe = os.path.join(d, name + ".bin")
            rc, out, err = run([BIN] + mode_flags + [path, "-o", exe])
            if rc != 0:
                record(name, False, "compile rc=%d %s" % (rc, (out + err)[:300]))
                return
            rc2, o2, e2 = run([exe] + (args or []))
            ok = rc2 == 0 and o2.strip() == want_out
            if ok and extra:
                ok = extra in (o2 + e2)
            ref = "n/a"
            if ok and CC:
                ref_src = os.path.join(d, name + ".c")
                with open(ref_src, "w") as f:
                    f.write(src)
                ref_bin = os.path.join(d, name + ".ref")
                rrc, _, rerr = run([CC, "-w", ref_src, "-o", ref_bin])
                if rrc == 0:
                    rrc2, ro2, _ = run([ref_bin] + (args or []))
                    ok = rrc2 == 0 and ro2.strip() == want_out
                    ref = "native=%r" % ro2.strip()
                else:
                    ref = "native-build-failed:%s" % rerr.strip()[:80]
            record(name, ok, "out=%r want=%r %s" % (o2.strip(), want_out, ref))

        def expect_reject(name, src, flags, needles, forbidden=()):
            d = casedir(name)
            path = write_case(name, src)
            rc, out, err = run([BIN] + flags + [path])
            text = out + err
            ok = rc != 0 and all(n in text for n in needles) and                 all(n not in text for n in forbidden)
            record(name, ok,
                   "rc=%d found=%s" % (rc, {n: (n in text) for n in noodles(needles, forbidden)}))

        def noodles(needles, forbidden):
            return list(needles) + list(forbidden)

        narrow_ok = r'''#include <stdio.h>
int main(void) {
  int a[64] = {0};
  unsigned char idx = 260;
  a[idx] = 7;
  printf("%d\n", a[4]);
  return 0;
}
'''
        compile_and_run("narrowed_local_const_default", narrow_ok,
                        ["--default", "--no-werror", "--sanitize=none"], "7")
        compile_and_run("narrowed_local_const_legacy", narrow_ok,
                        ["--legacy-c", "--sanitize=none"], "7")
        expect_reject("narrowed_local_const_strict", narrow_ok,
                      ["-fsyntax-only", "--strict", "--sanitize=none"],
                      ["CPLUS-FFI"], ["CPLUS-BOUNDS"])

        narrow_oob = r'''#include <stdio.h>
int main(void) {
  int a[8] = {0};
  unsigned char idx = 300;
  a[idx] = 1;
  return 0;
}
'''
        expect_reject("narrowed_local_oob_value", narrow_oob,
                      ["-fsyntax-only", "--default", "--no-werror",
                       "--sanitize=none"],
                      ["CPLUS-BOUNDS", "constant array index 44"])

        wrap_src = r'''#include <stdio.h>
int main(void) {
  int a[8] = {0};
  a[0xFFFFFFFFU + 1U] = 7;
  a[-18446744073709551615ULL] = 9;
  printf("%d %d\n", a[0], a[1]);
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"]),
                            ("legacy", ["--legacy-c", "--sanitize=none"])]:
            compile_and_run("unsigned_wrap_index_" + mode, wrap_src, flags, "7 9")

        commute_ok = r'''#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int a[4] = {1, 2, 3, 4};
  int *p = a;
  int k = argc;
  p = k + p;
  printf("%d\n", p[0]);
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"]),
                            ("legacy", ["--legacy-c", "--sanitize=none"])]:
            compile_and_run("commuted_pointer_ok_" + mode, commute_ok, flags, "2")

        commute_oob = r'''#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int a[4] = {0};
  int *p = a;
  int k = argc + 4;
  p = k + p;
  int v = p[0];
  printf("%d\n", v);
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            d = casedir("commuted_pointer_oob_" + mode)
            path = write_case("commuted_pointer_oob_" + mode, commute_oob)
            exe = os.path.join(d, "a.out")
            rc, out, err = run([BIN] + flags + [path, "-o", exe])
            if rc != 0:
                record("commuted_pointer_oob_" + mode, False,
                       "compile rc=%d %s" % (rc, (out + err)[:200]))
            else:
                rc2, o2, e2 = run([exe])
                ok = rc2 != 0 and "out-of-bounds pointer formation" in (o2 + e2)
                record("commuted_pointer_oob_" + mode, ok,
                       "run rc=%d err=%r" % (rc2, (o2 + e2).strip()[:160]))

        inc_bad = r'''#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int a[4] = {1, 2, 3, 4};
  int *p = a;
  int k = argc + 4;
  for (int i = 0; i < k; ++i) p++;
  int v = p[0];
  printf("v=%d\n", v);
  return 0;
}
'''
        expect_reject("pointer_increment_unproven_postfix", inc_bad,
                      ["-fsyntax-only", "--default", "--sanitize=none"],
                      ["advanced by an unproven offset"])
        expect_reject("pointer_increment_unproven_prefix", inc_bad.replace("p++;", "++p;"),
                      ["-fsyntax-only", "--strict", "--sanitize=none"],
                      ["advanced by an unproven offset"])
        expect_reject("pointer_increment_unproven_legacy", inc_bad,
                      ["-fsyntax-only", "--legacy-c", "--sanitize=none"],
                      ["advanced by an unproven offset"])

        inc_ok = r'''#include <stdio.h>
int main(void) {
  int a[4] = {0, 1, 2, 3};
  int *p = a;
  int sum = 0;
  for (int i = 0; i < 4; i++) { sum += *p; p++; }
  printf("%d\n", sum);
  return 0;
}
'''
        prefix_base_ok = r'''#include <stdio.h>
int main(void) {
  int zlib[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  int z = 1;
  int *p = zlib + z;
  printf("%d\n", p[0]);
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("pointer_base_index_prefix_" + mode,
                            prefix_base_ok, flags, "2")
        member_walk_ok = r'''#include <stdio.h>
struct W { const char *s; };
static size_t length(const char *s) {
  size_t n = 0;
  for (; *s; ++s) n++;
  return n;
}
int main(void) {
  char input[8] = "abc";
  struct W w;
  w.s = input;
  printf("%zu %zu\n", length(w.s), sizeof(input));
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("member_pointer_walk_" + mode, member_walk_ok,
                            flags, "3 8")
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("pointer_increment_bounded_" + mode, inc_ok, flags, "6")

        # --- issue #882: one-past dereference via `p = p + 4` -------------
        one_past_deref = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *p = a;
  p = p + 4;
  int x = *p;
  printf("%d\n", x);
  return 0;
}
'''
        one_past_subscript = one_past_deref.replace("int x = *p;",
                                                    "int x = p[0];")
        for mode, flags in [
            ("default", ["-fsyntax-only", "--default", "--no-werror",
                         "--sanitize=none"]),
            ("strict", ["-fsyntax-only", "--strict", "--no-werror",
                        "--sanitize=none"]),
        ]:
            expect_reject("chained_pointer_one_past_deref_" + mode,
                          one_past_deref, flags,
                          ["CPLUS-BOUNDS", "out-of-bounds access",
                           "via pointer 'p'"])
            expect_reject("chained_pointer_one_past_subscript_" + mode,
                          one_past_subscript, flags,
                          ["CPLUS-BOUNDS", "out-of-bounds access",
                           "via pointer 'p'"])
        chained_in_bounds = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *p = a;
  p = p + 3;
  printf("%d\n", *p);
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("chained_pointer_in_bounds_" + mode,
                            chained_in_bounds, flags, "4")
        paren_template = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *p = a;
  %s
  int x = *p;
  printf("%%d\n", x);
  return 0;
}
'''
        for label, stmt in [
            ("paren_rhs", "p = (p + 4);"),
            ("paren_add_eq", "p += (4);"),
            ("paren_rhs_add", "p = p + (4);"),
            ("paren_lhs_var", "p = ((p) + 4);"),
        ]:
            src = paren_template % stmt
            for mode, flags in [
                ("default", ["-fsyntax-only", "--default", "--no-werror",
                             "--sanitize=none"]),
                ("strict", ["-fsyntax-only", "--strict", "--no-werror",
                            "--sanitize=none"]),
            ]:
                expect_reject("chained_pointer_one_past_%s_%s" %
                              (label, mode), src, flags,
                              ["CPLUS-BOUNDS", "out-of-bounds access"])

        # --- issue #884: `&a[N]` one-past pointer formation ----------------
        one_past_addr = r'''int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = &a[4];
  return end == a + 4 ? 0 : 1;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("one_past_address_formation_" + mode,
                            one_past_addr, flags, "")
        one_past_paren_addr = r'''int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = &(a[4]);
  return end == a + 4 ? 0 : 1;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("one_past_paren_address_formation_" + mode,
                            one_past_paren_addr, flags, "")
        past_one_addr = r'''int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *p = &a[5];
  return p == a;
}
'''
        for mode, flags in [
            ("default", ["-fsyntax-only", "--default", "--no-werror",
                         "--sanitize=none"]),
            ("strict", ["-fsyntax-only", "--strict", "--no-werror",
                        "--sanitize=none"]),
        ]:
            expect_reject("past_one_address_formation_" + mode,
                          past_one_addr, flags,
                          ["CPLUS-BOUNDS", "constant array index 5"])

        # --- issue #885: bounded pointer-walk for loop ---------------------
        ptr_walk = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = a + 4;
  int sum = 0;
  for (int *p = a; p != end; ++p) sum += *p;
  printf("%d\n", sum);
  return 0;
}
'''
        ptr_walk_predeclared = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = &a[4];
  int *p = a;
  int sum = 0;
  for (; p != end; ++p) sum += *p;
  printf("%d\n", sum);
  return 0;
}
'''
        ptr_walk_inline = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int sum = 0;
  for (int *p = a; p != a + 4; ++p) sum += *p;
  printf("%d\n", sum);
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("pointer_walk_for_loop_" + mode, ptr_walk,
                            flags, "10")
            compile_and_run("pointer_walk_for_predeclared_" + mode,
                            ptr_walk_predeclared, flags, "10")
            compile_and_run("pointer_walk_for_inline_bound_" + mode,
                            ptr_walk_inline, flags, "10")
        ptr_walk_write_through = r'''int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = a + 4;
  for (int *p = a; p != end; ++p) *p = 7;
  return a[1] == 7 ? 0 : 1;
}
'''
        ptr_walk_write_variants = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = a + 4;
  for (int *p = a; p != end; ++p) (*p) = 5;
  for (int *p = a; p != end; ++p) *(p) = 6;
  for (int *p = a; p != end; ++p) p[0] = 8;
  for (int *p = a; p != end; ++p) *p += 1;
  printf("%d\n", a[1]);
  return 0;
}
'''
        for mode, flags in [("default", ["--default", "--sanitize=none"]),
                            ("strict", ["--strict", "--sanitize=none"])]:
            compile_and_run("pointer_walk_write_through_" + mode,
                            ptr_walk_write_through, flags, "")
            compile_and_run("pointer_walk_write_variants_" + mode,
                            ptr_walk_write_variants, flags, "9")
        ptr_walk_past_end = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int sum = 0;
  for (int *p = a; p != a + 8; ++p) sum += *p;
  printf("%d\n", sum);
  return 0;
}
'''
        ptr_walk_inclusive = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int sum = 0;
  for (int *p = a; p <= a + 4; ++p) sum += *p;
  printf("%d\n", sum);
  return 0;
}
'''
        ptr_walk_body_assign = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = a + 4;
  int s = 0;
  for (int *p = a; p != end; ++p) { p = &a[4]; s += *p; }
  printf("%d\n", s);
  return 0;
}
'''
        ptr_walk_body_add = r'''#include <stdio.h>
int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *end = a + 4;
  int s = 0;
  for (int *p = a; p != end; ++p) { p = p + 4; s += *p; }
  printf("%d\n", s);
  return 0;
}
'''
        for mode, flags in [
            ("default", ["-fsyntax-only", "--default", "--no-werror",
                         "--sanitize=none"]),
            ("strict", ["-fsyntax-only", "--strict", "--no-werror",
                        "--sanitize=none"]),
        ]:
            expect_reject("pointer_walk_for_past_end_" + mode,
                          ptr_walk_past_end, flags, ["CPLUS-BOUNDS"])
            expect_reject("pointer_walk_for_inclusive_" + mode,
                          ptr_walk_inclusive, flags,
                          ["CPLUS-BOUNDS", "unproven offset"])
            expect_reject("pointer_walk_for_body_assign_" + mode,
                          ptr_walk_body_assign, flags, ["CPLUS-BOUNDS"])
            expect_reject("pointer_walk_for_body_add_" + mode,
                          ptr_walk_body_add, flags, ["CPLUS-BOUNDS"])

        vla_oob = r'''#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = argc + 3;
  int a[n];
  for (int i = 0; i < n; ++i) a[i] = i;
  printf("%d\n", a[argc + 3]);
  return 0;
}
'''
        arith_oob = r'''#include <stdio.h>
#include <limits.h>
int main(int argc, char **argv) {
  (void)argv;
  int x = argc > 1 ? INT_MAX : 1;
  int y = x + argc;
  printf("%d\n", y);
  return 0;
}
'''
        for name, src, want in [
            ("optimized_vla_oob_O3", vla_oob, "outside the bounds"),
            ("optimized_arith_overflow_O3", arith_oob, "signed integer overflow"),
        ]:
            d = casedir(name)
            path = write_case(name, src)
            exe = os.path.join(d, name + ".bin")
            rc, out, err = run([BIN, "-O3", "--default", "--sanitize=none",
                                path, "-o", exe])
            if rc != 0:
                record(name, False, "compile rc=%d %s" % (rc, (out + err)[:200]))
            else:
                rc2, o2, e2 = run([exe, "x"])
                ok = rc2 != 0 and want in (o2 + e2)
                record(name, ok, "run rc=%d text=%r" % (rc2, (o2 + e2).strip()[:160]))

    payload = {
        "binary": BIN,
        "passed": len(records) - len(failures),
        "failed": len(failures),
        "failures": failures,
        "records": records,
    }
    with open(os.path.join(OUT, "summary.json"), "w") as f:
        json.dump(payload, f, indent=2)
    print("\nbounds_arithmetic: %d passed / %d failed" %
          (payload["passed"], payload["failed"]))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
