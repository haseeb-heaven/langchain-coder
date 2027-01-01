#!/usr/bin/env python3
"""Cross-translation-unit ownership summary regression suite.

Builds a library translation unit on its own (`c+ -c`), asserts the
out-of-band ownership sidecar is emitted beside the object, then compiles and
links dependent translation units against the object only (no library source)
and checks that cross-file use-after-free, double-free, ownership leak,
invalid/duplicate transfer and missing destruction are detected while the
matching safe programs build and run.

Also exercises explicit ownership annotations for an external C function
through a hand-written summary sidecar (the same versioned format the compiler
emits). Every step records its exact command, exit code and output.

Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/ownership_summary/run_suite.py
"""
import json
import os
import platform
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "results")
CASE_DIR = os.path.join(OUT, "cases")


def run(cmd, timeout=90, env=None, cwd=None):
    p = subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=timeout,
        env=env,
        cwd=cwd,
    )
    return p.returncode, p.stdout, p.stderr


LIB_SRC = r"""
#include <stdlib.h>

void free_it(void *p) { free(p); }
void *make_thing(void) { return malloc(sizeof(int)); }
void borrow_thing(const int *p) { (void)*p; }
void *pass_through_owned(void *p) { return p; }

struct Box { int *p; int *q; };
void release_box(struct Box b) { free(b.p); }

typedef void (*release_cb)(void *);
void run_callback(release_cb cb, void *p) { cb(p); }
void run_callback_deref(release_cb cb, void *p) { (*cb)(p); }
"""


def main():
    os.makedirs(CASE_DIR, exist_ok=True)
    os.makedirs(OUT, exist_ok=True)
    for old in os.listdir(CASE_DIR):
        path = os.path.join(CASE_DIR, old)
        if os.path.isfile(path):
            os.remove(path)

    records = []

    def record(name, ok, detail):
        records.append({"name": name, "passed": ok, "detail": detail})
        print(("PASS " if ok else "FAIL ") + name + ": " + detail)

    lib = os.path.join(CASE_DIR, "lib.cp")
    with open(lib, "w") as f:
        f.write(LIB_SRC)
    obj = os.path.join(CASE_DIR, "lib.o")
    sidecar = obj + ".cplus-summary"

    rc, out, err = run([BIN, "-c", lib, "-o", obj])
    record(
        "separate_compile_lib",
        rc == 0 and os.path.exists(obj),
        f"rc={rc} object_exists={os.path.exists(obj)} stderr={err.strip()[:200]}",
    )
    if rc != 0:
        print(json.dumps({"passed": 0, "failed": len(records)}, indent=2))
        return 1

    sidecar_ok = os.path.exists(sidecar)
    sidecar_text = ""
    if sidecar_ok:
        with open(sidecar) as f:
            sidecar_text = f.read()
    expected_lines = [
        "fn free_it frees=0 borrows=- takes=- returns=0",
        "fn make_thing frees=- borrows=- takes=- returns=1",
        "fn borrow_thing frees=- borrows=0 takes=- returns=0",
        "fn pass_through_owned frees=- borrows=- takes=0 returns=0",
        "fn release_box frees=0.p borrows=- takes=- returns=0",
        "fn run_callback frees=1 borrows=0 takes=- returns=0",
        "fn run_callback_deref frees=1 borrows=0 takes=- returns=0",
    ]
    record(
        "sidecar_emitted_and_versioned",
        sidecar_ok
        and sidecar_text.startswith("cplus-ownership-summary 1\n")
        and all(line in sidecar_text for line in expected_lines),
        f"path={sidecar} lines={len(sidecar_text.splitlines())}",
    )

    headers = "#include <stdlib.h>\nvoid free_it(void *p);\n" \
              "void *make_thing(void);\nvoid borrow_thing(const int *p);\n" \
              "void *pass_through_owned(void *p);\n" \
              "struct Box { int *p; int *q; };\n" \
              "void release_box(struct Box b);\n" \
              "typedef void (*release_cb)(void *);\n" \
              "void run_callback(release_cb cb, void *p);\n" \
              "void run_callback_deref(release_cb cb, void *p);\n"

    check_cases = [
        (
            "cross_tu_use_after_free",
            headers
            + "int main(void) { int *p = malloc(sizeof(int)); *p = 42; "
              "free_it(p); return *p; }\n",
            True,
            "use-after-free",
        ),
        (
            "cross_tu_double_free",
            headers
            + "int main(void) { int *p = malloc(sizeof(int)); *p = 1; "
              "free(p); free_it(p); return 0; }\n",
            True,
            "double free",
        ),
        (
            "cross_tu_ownership_leak",
            headers
            + "int main(void) { int *p = make_thing(); *p = 7; return 0; }\n",
            True,
            "ownership leaked",
        ),
        (
            "cross_tu_transfer_then_use",
            headers
            + "int main(void) { int *p = make_thing(); *p = 3; "
              "pass_through_owned(p); return *p; }\n",
            True,
            "use-after-move",
        ),
        (
            "cross_tu_duplicate_transfer",
            headers
            + "int main(void) { int *p = make_thing(); "
              "int *q = pass_through_owned(p); pass_through_owned(p); "
              "free(q); return 0; }\n",
            True,
            "transferred twice",
        ),
        (
            "cross_tu_borrow_then_release_ok",
            headers
            + "#include <stdio.h>\nint main(void) { int *p = make_thing(); "
              "*p = 9; borrow_thing(p); free(p); puts(\"BORROW_OK\"); "
              "return 0; }\n",
            False,
            "",
        ),
        (
            "cross_tu_transfer_then_release_ok",
            headers
            + "#include <stdio.h>\nint main(void) { int *p = make_thing(); "
              "*p = 11; int *q = pass_through_owned(p); free(q); "
              "puts(\"TRANSFER_OK\"); return 0; }\n",
            False,
            "",
        ),
        (
            "cross_tu_byvalue_struct_field_use_after_free",
            headers
            + "int main(void) { struct Box b; b.p = malloc(sizeof(int)); "
              "b.q = malloc(sizeof(int)); *b.p = 5; *b.q = 6; "
              "release_box(b); return *b.p; }\n",
            True,
            "use-after-free",
        ),
        (
            "cross_tu_byvalue_struct_field_release_ok",
            headers
            + "int main(void) { struct Box b; b.p = malloc(sizeof(int)); "
              "b.q = malloc(sizeof(int)); *b.p = 5; *b.q = 6; "
              "release_box(b); free(b.q); return 0; }\n",
            False,
            "",
        ),
        (
            "cross_tu_deref_callback_use_after_free",
            headers
            + "int main(void) { int *p = malloc(sizeof(int)); *p = 7; "
              "run_callback_deref(free, p); return *p; }\n",
            True,
            "use-after-free",
        ),
        (
            "cross_tu_deref_callback_release_ok",
            headers
            + "int main(void) { int *p = malloc(sizeof(int)); *p = 8; "
              "run_callback_deref(free, p); return 0; }\n",
            False,
            "",
        ),
    ]

    for name, src, expect_reject, want in check_cases:
        main_path = os.path.join(CASE_DIR, name + ".c")
        with open(main_path, "w") as f:
            f.write(src)
        rc, out, err = run([BIN, "-fsyntax-only", main_path, obj])
        combined = (out + err).strip()
        if expect_reject:
            ok = rc != 0 and want in combined
            record(
                name,
                ok,
                f"rc={rc} want={want!r} found={want in combined} "
                f"diag={combined.splitlines()[:2]}",
            )
        else:
            ok = rc == 0
            record(name, ok, f"check rc={rc} output={combined[:200]}")

    # Safe cases must also build against the object and behave correctly.
    for name, expect_out in [
        ("cross_tu_borrow_then_release_ok", "BORROW_OK"),
        ("cross_tu_transfer_then_release_ok", "TRANSFER_OK"),
    ]:
        main_path = os.path.join(CASE_DIR, name + ".c")
        exe = os.path.join(CASE_DIR, name + ".bin")
        rc, out, err = run([BIN, main_path, obj, "-o", exe])
        if rc != 0:
            record(name + "_run", False, f"build rc={rc} stderr={err.strip()[:200]}")
            continue
        rc2, out2, err2 = run([exe])
        record(
            name + "_run",
            rc2 == 0 and expect_out in out2,
            f"exit={rc2} stdout={out2.strip()!r}",
        )

    # Issue #929: a library TU written in C+ syntax (auto, class, defer, ...)
    # must be summarized from its lowered C, otherwise the sidecar loses every
    # effect and a dependent TU accepts a cross-TU use-after-free.
    cplus_lib_src = (
        "#include <stdlib.h>\n"
        "void free_it(void *p) {\n"
        "    auto q = p;\n"
        "    free(q);\n"
        "}\n"
    )
    cplus_lib = os.path.join(CASE_DIR, "lib_cplus.cp")
    with open(cplus_lib, "w") as f:
        f.write(cplus_lib_src)
    cplus_obj = os.path.join(CASE_DIR, "lib_cplus.o")
    rc, out, err = run([BIN, "-c", cplus_lib, "-o", cplus_obj])
    cplus_sidecar = cplus_obj + ".cplus-summary"
    cplus_sidecar_text = ""
    if os.path.exists(cplus_sidecar):
        with open(cplus_sidecar) as f:
            cplus_sidecar_text = f.read()
    record(
        "cplus_syntax_lib_sidecar",
        rc == 0
        and "fn free_it frees=0 borrows=- takes=- returns=0"
        in cplus_sidecar_text,
        f"rc={rc} sidecar={cplus_sidecar_text.splitlines()[:3]}",
    )
    cplus_uaf_main = os.path.join(CASE_DIR, "lib_cplus_uaf_main.c")
    with open(cplus_uaf_main, "w") as f:
        f.write(
            "#include <stdlib.h>\n"
            "void free_it(void *p);\n"
            "int main(void) {\n"
            "    int *p = malloc(sizeof(int));\n"
            "    *p = 5;\n"
            "    free_it(p);\n"
            "    return *p;\n"
            "}\n"
        )
    rc, out, err = run([BIN, "-fsyntax-only", cplus_uaf_main, cplus_obj])
    combined = (out + err).strip()
    record(
        "cplus_syntax_lib_cross_tu_uaf_rejected",
        rc != 0 and "use-after-free" in combined,
        f"rc={rc} diag={combined.splitlines()[:2]}",
    )
    rc, out, err = run([BIN, "-fsyntax-only", cplus_uaf_main, cplus_lib])
    combined = (out + err).strip()
    record(
        "cplus_syntax_lib_oneshot_uaf_rejected",
        rc != 0 and "use-after-free" in combined,
        f"rc={rc} diag={combined.splitlines()[:2]}",
    )

    # Positive half of #929: a valid C+ library TU still lowers, summarizes
    # and compiles against a dependent TU.
    cplus_ok_src = (
        "#include <stdlib.h>\n"
        "void *make_thing(void) {\n"
        "    auto q = malloc(sizeof(int));\n"
        "    return q;\n"
        "}\n"
    )
    cplus_ok_lib = os.path.join(CASE_DIR, "lib_cplus_ok.cp")
    with open(cplus_ok_lib, "w") as f:
        f.write(cplus_ok_src)
    cplus_ok_obj = os.path.join(CASE_DIR, "lib_cplus_ok.o")
    rc, out, err = run([BIN, "-c", cplus_ok_lib, "-o", cplus_ok_obj])
    ok_sidecar_text = ""
    if os.path.exists(cplus_ok_obj + ".cplus-summary"):
        with open(cplus_ok_obj + ".cplus-summary") as f:
            ok_sidecar_text = f.read()
    record(
        "cplus_syntax_lib_positive_sidecar",
        rc == 0 and "fn make_thing" in ok_sidecar_text
        and "returns=1" in ok_sidecar_text,
        f"rc={rc} sidecar={ok_sidecar_text.splitlines()[:3]}",
    )
    ok_main = os.path.join(CASE_DIR, "lib_cplus_ok_main.c")
    with open(ok_main, "w") as f:
        f.write(
            "#include <stdlib.h>\n"
            "#include <stdio.h>\n"
            "void *make_thing(void);\n"
            "int main(void) {\n"
            "    int *p = (int *)make_thing();\n"
            "    *p = 9;\n"
            "    int v = *p;\n"
            "    free(p);\n"
            "    printf(\"%d\\n\", v);\n"
            "    return 0;\n"
            "}\n"
        )
    rc, out, err = run([BIN, "-fsyntax-only", ok_main, cplus_ok_obj])
    combined = (out + err).strip()
    record(
        "cplus_syntax_lib_positive_compiles",
        rc == 0,
        f"rc={rc} output={combined[:200]}",
    )

    # Explicit ownership annotation for an external C function through a
    # hand-written sidecar next to a stub object file.
    ext_src = (
        "#include <stdlib.h>\n"
        "void ext_free(void *p);\n"
        "void *ext_alloc(void);\n"
        "int main(void) { void *p = ext_alloc(); ext_free(p); "
        "return p != 0; }\n"
    )
    ext_main = os.path.join(CASE_DIR, "external_annotation.c")
    with open(ext_main, "w") as f:
        f.write(ext_src)
    ext_obj = os.path.join(CASE_DIR, "extstub.o")
    with open(ext_obj, "wb") as f:
        f.write(b"")
    with open(ext_obj + ".cplus-summary", "w") as f:
        f.write(
            "cplus-ownership-summary 1\n"
            "source annotation\n"
            "fn ext_free frees=0 borrows=- takes=- returns=0\n"
            "fn ext_alloc frees=- borrows=- takes=- returns=1\n"
        )
    rc, out, err = run([BIN, "-fsyntax-only", ext_main, ext_obj])
    combined = (out + err).strip()
    record(
        "external_annotation_accepts_release",
        rc == 0,
        f"rc={rc} output={combined[:160]}",
    )

    ext_bad = (
        "#include <stdlib.h>\n"
        "void ext_free(void *p);\n"
        "void *ext_alloc(void);\n"
        "int main(void) { void *p = ext_alloc(); ext_free(p); "
        "ext_free(p); return 0; }\n"
    )
    bad_main = os.path.join(CASE_DIR, "external_annotation_double_free.c")
    with open(bad_main, "w") as f:
        f.write(ext_bad)
    rc, out, err = run([BIN, "-fsyntax-only", bad_main, ext_obj])
    combined = (out + err).strip()
    record(
        "external_annotation_detects_double_free",
        rc != 0 and "double free" in combined,
        f"rc={rc} output={combined.splitlines()[:2]}",
    )

    passed = sum(1 for r in records if r["passed"])
    failed = len(records) - passed
    summary = {
        "platform": platform.platform(),
        "passed": passed,
        "failed": failed,
        "records": records,
    }
    with open(os.path.join(OUT, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2)
    print(f"\n{passed} passed / {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
