#!/usr/bin/env python3
"""Regression for issue #930: `auto` initialized from a function returning a
class declared in a `.hp` header must lower method calls on the result.

The class lives in a lowered `.hp` header, so the translation unit never sees
its declaration; the function that returns it may be declared only in the
header (directly or through a header chain) or defined locally right after the
include directive, even with another include before it.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))

CLASS_BODY = """class Counter {
  int v;
public:
  Counter(int x) { this->v = x; }
  void add(int x) { this->v += x; }
  int get(void) { return this->v; }
};
"""

HDR = """#ifndef SHAPES_HP
#define SHAPES_HP
""" + CLASS_BODY + """Counter make_counter(int start);
#endif
"""

CLASS_ONLY_HDR = """#ifndef CLS_HP
#define CLS_HP
""" + CLASS_BODY + """#endif
"""

BASE_HDR = """#ifndef BASE_HP
#define BASE_HP
""" + CLASS_BODY + """#endif
"""

CHAIN_HDR = """#ifndef CHAIN_HP
#define CHAIN_HP
#include "base.hp"
Counter make_pipeline(int start);
#endif
"""

DEFS = """#include "shapes.hp"
Counter make_counter(int start) { Counter c = Counter(start); return c; }
"""

PIPELINE_DEFS = """#include "chain.hp"
Counter make_pipeline(int start) { Counter c = Counter(start); return c; }
"""

MAIN_TWO_TU = """#include <stdio.h>
#include "shapes.hp"
int main(void) { auto c = make_counter(4); c.add(2); printf("%d\\n", c.get()); return 0; }
"""

MAIN_ONE_TU = """#include <stdio.h>
#include "shapes.hp"
Counter make_counter(int start) { Counter c = Counter(start); return c; }
int main(void) { auto c = make_counter(4); c.add(2); printf("%d\\n", c.get()); return 0; }
"""

MAIN_STDIO_BEFORE = """#include <stdio.h>
#include "cls.hp"
Counter make_counter(int start) { Counter c = Counter(start); return c; }
int main(void) { auto c = make_counter(4); c.add(2); printf("%d\\n", c.get()); return 0; }
"""

MAIN_CHAIN = """#include <stdio.h>
#include "chain.hp"
int main(void) { auto c = make_pipeline(4); c.add(2); printf("%d\\n", c.get()); return 0; }
"""

MAIN_EXPLICIT = """#include <stdio.h>
#include "shapes.hp"
int main(void) { Counter c = make_counter(4); c.add(2); printf("%d\\n", c.get()); return 0; }
"""


def run(cmd, timeout=120):
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       text=True, timeout=timeout)
    return p.returncode, p.stdout, p.stderr


def main():
    if not os.path.exists(BIN):
        print("missing c+ binary at " + BIN, file=sys.stderr)
        return 2
    failures = []

    def record(name, ok, detail):
        print(("PASS " if ok else "FAIL ") + name + ": " + detail)
        if not ok:
            failures.append(name)

    with tempfile.TemporaryDirectory(prefix="cplus_hp_auto_") as td:
        files = {
            "shapes.hp": HDR,
            "cls.hp": CLASS_ONLY_HDR,
            "base.hp": BASE_HDR,
            "chain.hp": CHAIN_HDR,
            "shapes.cp": DEFS,
        }
        for name, text in files.items():
            with open(os.path.join(td, name), "w") as f:
                f.write(text)
        other_sources = {
            "pipeline.cp": PIPELINE_DEFS,
        }
        for name, text in other_sources.items():
            with open(os.path.join(td, name), "w") as f:
                f.write(text)

        cases = [
            ("hp_auto_function_two_tu", MAIN_TWO_TU, ["shapes.cp"]),
            ("hp_auto_function_one_tu", MAIN_ONE_TU, []),
            ("hp_auto_function_stdio_before_include", MAIN_STDIO_BEFORE, []),
            ("hp_auto_function_header_chain", MAIN_CHAIN, ["pipeline.cp"]),
            ("hp_explicit_class_control", MAIN_EXPLICIT, ["shapes.cp"]),
        ]
        for name, main_src, extra in cases:
            main_path = os.path.join(td, name + ".cp")
            with open(main_path, "w") as f:
                f.write(main_src)
            exe = os.path.join(td, name)
            cmd = [BIN, "--sanitize=none", main_path]
            cmd += [os.path.join(td, src) for src in extra]
            cmd += ["-o", exe]
            rc, out, err = run(cmd)
            if rc != 0:
                record(name, False, "compile rc=%d %s" % (rc, (out + err).strip()[:400]))
                continue
            rc, out, err = run([exe])
            ok = rc == 0 and out.strip() == "6"
            record(name, ok, "run rc=%d stdout=%r" % (rc, out.strip()))

    if failures:
        print("hp_auto_class_return: failed: " + ", ".join(failures))
        return 1
    print("hp_auto_class_return: all cases passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
