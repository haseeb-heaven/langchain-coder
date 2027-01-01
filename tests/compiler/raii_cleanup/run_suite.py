#!/usr/bin/env python3
"""RAII cleanup / control-flow regression suite.

Negative cases must be rejected by `c+ -fsyntax-only --strict`; positive cases must
build, run and produce exact destructor-counter stdout. Fixtures use Clang-declaration
identity through the resource-owner lowering; no case is skipped and no
failure is suppressed. Hard timeouts throughout.

Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/raii_cleanup/run_suite.py
"""
import datetime
import json
import os
import platform
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
HERE = os.path.dirname(os.path.abspath(__file__))
CASE_DIR = os.path.join(HERE, "cases")
OUT = os.path.join(HERE, "results")
os.makedirs(CASE_DIR, exist_ok=True)
os.makedirs(OUT, exist_ok=True)

PRE = ('#include "cplus/cplus.h"\n#include <stdio.h>\n'
       'resource struct R { int id; };\n'
       'void R_drop(R *r){ if(r->id){ printf("D%d ",r->id); r->id=0; } }\n')

NEG = [
    ("neg_multi_declarator",
     PRE + "int main(void){ R a={1}, b={2}; printf(\"BODY\\n\"); return 0; }\n",
     "declare one owning resource per statement"),
    ("neg_goto_out_of_scope",
     PRE + "int main(void){ { R x={1}; goto L; } L: printf(\"OUT\\n\"); return 0; }\n",
     "goto' bypasses C+ cleanup"),
    ("neg_goto_into_scope",
     PRE + "int main(void){ int c=1; if(c) goto L; { R x={1}; L: printf(\"IN\\n\"); } return 0; }\n",
     "jumps over the declaration of a C+ owner"),
    ("neg_setjmp_assignment",
     PRE + "#include <setjmp.h>\nstatic jmp_buf jb;\n"
     "int main(void){ int j=setjmp(jb); if(j==0){ R x={1}; longjmp(jb,1); } "
     "printf(\"L\\n\"); return 0; }\n",
     "setjmp' bypasses C+ deterministic cleanup"),
    # Issue #288: a second explicit destroy of the same binding is rejected.
    ("neg_explicit_drop_repeat",
     PRE + "int main(void){ R a={1}; R_drop(&a); R_drop(&a); return 0; }\n",
     "explicitly dropped more than once"),
    # Issue #288: a use after the destroy dominates the scope exit is rejected.
    ("neg_use_after_drop",
     PRE + "int main(void){ R a={1}; R_drop(&a); return a.id; }\n",
     "use of destroyed resource 'a'"),
    ("neg_longjmp_from_callback",
     PRE + "#include <setjmp.h>\nstatic jmp_buf jb;\n"
     "static void escape(void){ longjmp(jb,1); }\n"
     "int main(void){ if(setjmp(jb)==0){ R x={1}; escape(); } "
     "printf(\"A\\n\"); return 0; }\n",
     "longjmp' bypasses C+ deterministic cleanup"),
    # Issue #380: move / borrow / return after an explicit destroy is still a
    # use of a destroyed object until the binding is validly reinitialised.
    ("neg_move_after_drop",
     PRE + "int main(void){ R a={1}; R_drop(&a); R b=cplus_move(a); "
     "(void)b; return 0; }\n",
     "move of destroyed resource 'a'"),
    ("neg_borrow_after_drop",
     PRE + "int main(void){ R a={1}; R_drop(&a); R *p = &a; (void)p; "
     "return 0; }\n",
     "borrow of destroyed resource 'a'"),
    ("neg_return_after_drop",
     PRE + "static R make(void){ R a={1}; R_drop(&a); return a; }\n"
     "int main(void){ R r=make(); (void)r; return 0; }\n",
     "return of destroyed resource 'a'"),
    # A conditional explicit destroy still leaves the object dead on the
    # branch that ran it; the field read is diagnosed.
    ("neg_field_after_cond_drop",
     PRE + "static int go(int c){ R a={1}; if(c) R_drop(&a); return a.id; }\n"
     "int main(void){ return go(1); }\n",
     "use of destroyed resource 'a'"),
    # A throw or potentially-throwing call that can bypass a live owner's
    # cleanup must fail closed.  Each spelling is diagnosed at its call site.
    ("neg_throw_live_owner",
     PRE + "int main(void){ try { R a={1}; throw \"x\"; } "
     "catch (Exception e) { printf(\"C\\n\"); } return 0; }\n",
     "'throw' bypasses C+ cleanup"),
    ("neg_direct_throw_helper",
     PRE + "static void g(void){ throw \"x\"; }\n"
     "int main(void){ try { R a={1}; g(); } catch (Exception e) { "
     "printf(\"C\\n\"); } return 0; }\n",
     "call through 'g' may throw and bypass C+ cleanup"),
    ("neg_fnptr_throw_helper",
     PRE + "static void g(void){ throw \"x\"; }\n"
     "int main(void){ void (*fp)(void)=g; try { R a={1}; fp(); } "
     "catch (Exception e) { printf(\"C\\n\"); } return 0; }\n",
     "function pointer 'fp' may throw and bypass C+ cleanup"),
    ("neg_transitive_throw_helper",
     PRE + "static void g(void){ throw \"x\"; }\n"
     "static void h(void){ g(); }\n"
     "int main(void){ try { R a={1}; h(); } catch (Exception e) { "
     "printf(\"C\\n\"); } return 0; }\n",
     "call through 'h' may throw and bypass C+ cleanup"),
    ("neg_cross_tu_throw_call",
     PRE + "extern void ext(void);\n"
     "int main(void){ try { R a={1}; ext(); } catch (Exception e) { "
     "printf(\"C\\n\"); } return 0; }\n",
     "external function 'ext' may throw and bypass C+ cleanup"),
    # Issue #932: a prototype without the `extern` keyword has external
    # linkage and no visible body; STRICT must fail closed exactly like the
    # explicit `extern` spelling.
    ("neg_bodyless_throw_call",
     PRE + "void ext(void);\n"
     "int main(void){ try { R a={1}; ext(); } catch (Exception e) { "
     "printf(\"C\\n\"); } return 0; }\n",
     "external function 'ext' may throw and bypass C+ cleanup"),
    # A comma-separated prototype list must record every declarator, not just
    # the last one, so the first bodyless callee still fails closed.
    ("neg_comma_bodyless_throw_call",
     PRE + "void ext(void), other(void);\n"
     "int main(void){ try { R a={1}; ext(); } catch (Exception e) { "
     "printf(\"C\\n\"); } return 0; }\n",
     "external function 'ext' may throw and bypass C+ cleanup"),
    # Issue #944: an attribute suffix on a file-scope prototype must not hide
    # the fact that the declaration is bodyless; STRICT fails closed exactly
    # like the plain prototype spelling.
    ("neg_attr_bodyless_throw_call",
     PRE + "void ext(void) __attribute__((unused));\n"
     "int main(void){ try { R a={1}; ext(); } catch (Exception e) { "
     "printf(\"C\\n\"); } return 0; }\n",
     "external function 'ext' may throw and bypass C+ cleanup"),
    ("neg_opaque_fnptr_throw_call",
     PRE + "int main(void){ void (*fp)(void) = 0; "
     "try { R a={1}; fp(); } catch (Exception e) { "
     "printf(\"C\\n\"); } return 0; }\n",
     "indirect call through 'fp' may throw and bypass C+ cleanup"),
]

POS = [
    ("pos_shadow_order",
     PRE + "int main(void){ R x={1}; { R x={2}; } printf(\"END\\n\"); return 0; }\n",
     "D2 END\nD1 "),
    ("pos_loop_cleanup",
     PRE + "int main(void){ for(int i=1;i<=3;i++){ R x={i}; } "
     "printf(\"END\\n\"); return 0; }\n", "D1 D2 D3 END\n"),
    ("pos_switch_break",
     PRE + "int main(void){ int c=1; switch(c){ case 1: { R x={1}; break; } "
     "case 2: { R y={2}; break; } } printf(\"END\\n\"); return 0; }\n",
     "D1 END\n"),
    ("pos_return_order",
     PRE + "int main(void){ R a={1}; { R b={2}; return 0; } }\n", "D2 D1 "),
    ("pos_move_transfer",
     PRE + "int main(void){ R a={1}; R b=cplus_move(a); printf(\"END\\n\"); "
     "return 0; }\n", "END\nD1 "),
    ("pos_continue_cleanup",
     PRE + "int main(void){ for(int i=1;i<=2;i++){ R x={i}; if(i==1) continue; "
     "printf(\"B%d \",i); } return 0; }\n", "D1 B2 D2 "),
    ("pos_explicit_helper_drop",
     PRE + "static void drop2(R *a,R *b){ R_drop(a); R_drop(b); }\n"
     "int main(void){ R x={1}; R y={2}; drop2(&x,&y); "
     "printf(\"END\\n\"); return 0; }\n", "D1 D2 END\n"),
    ("pos_separate_declarations",
     PRE + "int main(void){ R a={1}; R b={2}; printf(\"END\\n\"); return 0; }\n",
     "END\nD2 D1 "),
    # Issue #288: an explicit destructor discharges that binding's automatic
    # cleanup, so the destructor runs exactly once instead of being replayed on
    # a destroyed value at scope exit.
    ("pos_explicit_drop_once",
     PRE + "int main(void){ R a={1}; R_drop(&a); printf(\"END\\n\"); "
     "return 0; }\n", "D1 END\n"),
    # A drop on one branch only keeps the automatic cleanup for the other path.
    ("pos_explicit_drop_conditional",
     PRE + "static void go(int c){ R a={5}; if(c) R_drop(&a); }\n"
     "int main(void){ go(0); go(1); printf(\"END\\n\"); return 0; }\n",
     "D5 D5 END\n"),
    # Discharging follows the binding, not the name.
    ("pos_explicit_drop_shadow",
     PRE + "int main(void){ R a={1}; R_drop(&a); { R a={2}; R_drop(&a); } "
     "printf(\"END\\n\"); return 0; }\n", "D1 D2 END\n"),
    # A destroy inside a loop body belongs to that iteration's object.
    ("pos_explicit_drop_loop_body",
     PRE + "int main(void){ for(int i=1;i<=2;i++){ R a={i}; R_drop(&a); } "
     "printf(\"END\\n\"); return 0; }\n", "D1 D2 END\n"),
    # Issue #380: destroys in mutually exclusive branches are not a second
    # destroy of the same object; each path still destroys exactly once.
    ("pos_explicit_drop_both_branches",
     PRE + "static void go(int c){ R a={5}; if(c) R_drop(&a); else R_drop(&a); }\n"
     "int main(void){ go(0); go(1); printf(\"END\\n\"); return 0; }\n",
     "D5 D5 END\n"),
    ("pos_explicit_drop_switch_cases",
     PRE + "static void go(int c){ R a={5}; switch(c){ "
     "case 1: R_drop(&a); break; default: R_drop(&a); break; } }\n"
     "int main(void){ go(1); go(0); printf(\"END\\n\"); return 0; }\n",
     "D5 D5 END\n"),
    # A branch that returns after destroying the owner cannot reach the destroy
    # on the fall-through path either.
    ("pos_explicit_drop_arm_returns",
     PRE + "static int go(int c){ R a={5}; "
     "if(c) { R_drop(&a); return 1; } R_drop(&a); return 0; }\n"
     "int main(void){ go(1); go(0); printf(\"END\\n\"); return 0; }\n",
     "D5 D5 END\n"),
    # A valid re-initialisation re-arms the automatic destroy.
    ("pos_explicit_drop_reinit_again",
     PRE + "static void R_reinit(R *r, int v){ r->id=v; }\n"
     "static void go(void){ R a={1}; R_drop(&a); R_reinit(&a, 2); }\n"
     "int main(void){ go(); printf(\"END\\n\"); return 0; }\n",
     "D1 D2 END\n"),
    # Issue #932 positive: a prototype followed by its same-TU definition is
    # not a bodyless external function, so a proven non-throwing call stays
    # accepted while the owner is live.
    ("pos_prototype_defined_call",
     PRE + "void ext(void);\nvoid ext(void) { }\n"
     "int main(void){ try { R a={1}; ext(); } catch (Exception e) { "
     "printf(\"C\\n\"); } printf(\"END\\n\"); return 0; }\n",
     "D1 END\n"),
]

# Exception-path cleanup regressions.  These are built in the default safe
# mode: STRICT additionally rejects every lowered try/catch program today
# because the generated runtime-helper declarations trip the reserved-helper
# FFI rule (pre-existing, tracked separately from issue #380).
EXC = [
    # The catch handler's own owner is destroyed before an early return.
    ("exc_catch_return_cleanup",
     PRE + "static int f(int k){ try { R a={1}; R_drop(&a); if(k==0) throw \"x\"; "
     "printf(\"t \"); } catch (Exception e) { R b={2}; if(k==0) return 7; "
     "printf(\"c \"); } printf(\"after \"); return 0; }\n"
     "int main(void){ printf(\"[%d] \", f(0)); printf(\"[%d] \", f(1)); "
     "printf(\"END\\n\"); return 0; }\n",
     "D1 D2 [7] D1 t after [0] END\n"),
    # break/continue out of a catch handler destroy its local owner.
    ("exc_catch_break_cleanup",
     PRE + "int main(void){ for(int i=0;i<2;i++){ "
     "try { R a={1}; R_drop(&a); throw \"x\"; } catch (Exception e) { "
     "R b={2}; if(i==0) break; printf(\"i%d \", i); } printf(\"tail \"); } "
     "printf(\"END\\n\"); return 0; }\n",
     "D1 D2 END\n"),
    ("exc_catch_continue_cleanup",
     PRE + "int main(void){ for(int i=0;i<2;i++){ "
     "try { R a={1}; R_drop(&a); throw \"x\"; } catch (Exception e) { "
     "R b={2}; if(i==0) continue; printf(\"i%d \", i); } printf(\"tail \"); } "
     "printf(\"END\\n\"); return 0; }\n",
     "D1 D2 D1 i1 D2 tail END\n"),
    # Nested catch/rethrow with explicitly released owners on both paths.
    ("exc_nested_rethrow_cleanup",
     PRE + "int main(void){ try { try { R a={1}; R_drop(&a); throw \"x\"; } "
     "catch (Exception e) { R b={2}; R_drop(&b); throw; } } "
     "catch (Exception e) { printf(\"O \"); } printf(\"END\\n\"); return 0; }\n",
     "D1 D2 O END\n"),
]

# Issue #288 generated-C evidence: the emitted C must call the destructor
# exactly once for an explicit destroy that dominates the scope exit.  Call
# counts include the `void R_drop(R *r)` definition from PRE, hence the +1.
CODE = [
    ("code_explicit_drop_once",
     PRE + "static void go(void){ R a={1}; R_drop(&a); }\n"
     "int main(void){ go(); return 0; }\n",
     {"calls": 2, "guarded": 0, "zeroing": 0}),
    ("code_auto_drop_once",
     PRE + "static void go(void){ R a={1}; printf(\"E\"); }\n"
     "int main(void){ go(); return 0; }\n",
     {"calls": 2, "guarded": 0, "zeroing": 0}),
    ("code_conditional_drop_guarded",
     PRE + "static void go(int c){ R a={c}; if(c) R_drop(&a); }\n"
     "int main(void){ go(1); return 0; }\n",
     {"calls": 3, "guarded": 1, "zeroing": 0}),
    # Destroys on both arms stay guarded by the runtime drop-state flag, so
    # exactly one destructor invocation runs on either path.
    ("code_drop_both_branches_guarded",
     PRE + "static void go(int c){ R a={c}; if(c) R_drop(&a); else R_drop(&a); }\n"
     "int main(void){ go(1); return 0; }\n",
     {"calls": 4, "guarded": 1, "zeroing": 0}),
    # A valid re-initialisation emits the scope-exit destructor again.
    ("code_reinit_after_drop",
     PRE + "static void R_reinit(R *r, int v){ r->id=v; }\n"
     "static void go(void){ R a={1}; R_drop(&a); R_reinit(&a, 2); }\n"
     "int main(void){ go(); return 0; }\n",
     {"calls": 3, "guarded": 0, "zeroing": 0}),
]

# Control-flow fuzz: varying loop bound, branch shape and nesting depth.
FUZZ = []
for n in (1, 2, 4, 8, 16):
    # One owner per statement: multiple declarators are intentionally rejected
    # by STRICT and are covered by neg_multi_declarator.
    body = " ".join("R x%d={%d};" % (i + 1, i + 1) for i in range(n))
    expected = " ".join("D%d" % (i + 1) for i in reversed(range(n))) + " END\n"
    FUZZ.append(("fuzz_chain_%02d" % n,
                 PRE + "int main(void){ { %s } printf(\"END\\n\"); return 0; }\n" % body,
                 expected))
for n in (1, 3, 7):
    FUZZ.append(("fuzz_branch_%02d" % n,
                 PRE + "int main(void){ int c=1; for(int i=1;i<=%d;i++){ "
                 "R x={i}; if(c) { } else { } } printf(\"END\\n\"); return 0; }\n" % n,
                 " ".join("D%d" % i for i in range(1, n + 1)) + " END\n"))


def run(argv, timeout=90):
    try:
        p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=timeout)
        return {"command": argv, "rc": p.returncode,
                "stdout": p.stdout.decode(errors="replace"),
                "stderr": p.stderr.decode(errors="replace"), "timed_out": False}
    except subprocess.TimeoutExpired as e:
        return {"command": argv, "rc": None,
                "stdout": (e.stdout or b"").decode(errors="replace"),
                "stderr": (e.stderr or b"").decode(errors="replace"),
                "timed_out": True}


def main():
    rows, fails = [], []
    for name, src, diag in NEG:
        path = os.path.join(CASE_DIR, name + ".cp")
        with open(path, "w") as f:
            f.write(src)
        step = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none", path])
        ok = step["rc"] not in (0, None) and diag in step["stderr"]
        rows.append({"case": name, "status": "PASS" if ok else "FAIL",
                     "expected": diag, "steps": [step]})
        if not ok:
            fails.append(name)
        print("%-30s %s" % (name, "PASS" if ok else "FAIL"))
    for name, src, expected in POS + FUZZ:
        path = os.path.join(CASE_DIR, name + ".cp")
        with open(path, "w") as f:
            f.write(src)
        exe = os.path.join(OUT, name + ".bin")
        b = run([BIN, "--strict", "--sanitize=none", path, "-o", exe])
        steps = [b]
        ok = b["rc"] == 0 and os.path.exists(exe)
        if ok:
            r = run([exe])
            steps.append(r)
            ok = r["rc"] == 0 and r["stdout"] == expected
        rows.append({"case": name, "status": "PASS" if ok else "FAIL",
                     "expected": expected, "steps": steps})
        if not ok:
            fails.append(name)
        print("%-30s %s" % (name, "PASS" if ok else "FAIL"))
    for name, src, expected in EXC:
        path = os.path.join(CASE_DIR, name + ".cp")
        with open(path, "w") as f:
            f.write(src)
        exe = os.path.join(OUT, name + ".bin")
        b = run([BIN, "--default", "--sanitize=none", path,
                 "-o", exe])
        steps = [b]
        ok = b["rc"] == 0 and os.path.exists(exe)
        if ok:
            r = run([exe])
            steps.append(r)
            ok = r["rc"] == 0 and r["stdout"] == expected
        rows.append({"case": name, "status": "PASS" if ok else "FAIL",
                     "expected": expected, "steps": steps})
        if not ok:
            fails.append(name)
        print("%-30s %s" % (name, "PASS" if ok else "FAIL"))
    for name, src, checks in CODE:
        path = os.path.join(CASE_DIR, name + ".cp")
        with open(path, "w") as f:
            f.write(src)
        emitted = os.path.join(OUT, name + ".c")
        b = run([BIN, "--strict", "--sanitize=none", path,
                 "--emit-c", emitted, "-o", os.path.join(OUT, name + ".bin")])
        steps = [b]
        ok = b["rc"] == 0 and os.path.exists(emitted)
        seen = {}
        if ok:
            with open(emitted) as f:
                text = f.read()
            seen = {"calls": len(re.findall(r"R_drop\s*\(", text)),
                    "guarded": text.count("if (!__cplus_dropped_"),
                    "zeroing": text.count("cplus_zero(&a")}
            ok = seen == checks
        rows.append({"case": name, "status": "PASS" if ok else "FAIL",
                     "expected": str(checks), "observed": seen, "steps": steps})
        if not ok:
            fails.append(name)
        print("%-30s %s" % (name, "PASS" if ok else "FAIL"))

    payload = {"generated": datetime.datetime.now(datetime.timezone.utc).isoformat(),
               "host": platform.platform(), "compiler": BIN,
               "results": rows, "failures": fails}
    with open(os.path.join(OUT, "summary.json"), "w") as f:
        json.dump(payload, f, indent=2)
    with open(os.path.join(OUT, "summary.txt"), "w") as f:
        f.write("RAII cleanup regression suite\n%s\n%s\n\n" % (payload["host"], BIN))
        for r in rows:
            f.write("%-30s %s\n" % (r["case"], r["status"]))
            for s in r["steps"]:
                f.write("  cmd: %s\n  rc=%s out=%r err=%r\n" %
                        (" ".join(s["command"]), s["rc"], s["stdout"][:200],
                         s["stderr"][:500]))
        f.write("\ncases=%d passed=%d failed=%d\n" %
                (len(rows), len(rows) - len(fails), len(fails)))
    print("raii_cleanup: %d cases, %d failures" % (len(rows), len(fails)))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
