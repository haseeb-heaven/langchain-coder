#!/usr/bin/env python3
"""Regression for issue #930: `auto` initialized from a function returning a
class declared in a `.hp` header must lower method calls on the result.

The class lives in a lowered `.hp` header, so the translation unit never sees
its declaration; the function that returns it is either declared only in the
header or defined locally right after the include directive.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))

HDR = """#ifndef SHAPES_HP
#define SHAPES_HP
class Counter {
  int v;
public:
  Counter(int x) { this->v = x; }
  void add(int x) { this->v += x; }
  int get(void) { return this->v; }
};
Counter make_counter(int start);
#endif
"""

DEFS = """#include "shapes.hp"
Counter make_counter(int start) { Counter c = Counter(start); return c; }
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
        shapes = os.path.join(td, "shapes.hp")
        with open(shapes, "w") as f:
            f.write(HDR)
        defs = os.path.join(td, "shapes.cp")
        with open(defs, "w") as f:
            f.write(DEFS)

        cases = [
            ("hp_auto_function_two_tu", [MAIN_TWO_TU], [defs]),
            ("hp_auto_function_one_tu", [MAIN_ONE_TU], []),
            ("hp_explicit_class_control", [MAIN_EXPLICIT], [defs]),
        ]
        for name, mains, extra in cases:
            main_path = os.path.join(td, name + ".cp")
            with open(main_path, "w") as f:
                f.write(mains[0])
            exe = os.path.join(td, name)
            rc, out, err = run([BIN, "--sanitize=none", main_path] + extra +
                               ["-o", exe])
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
