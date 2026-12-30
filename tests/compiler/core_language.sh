#!/bin/sh
# Regression test for the core-language/type-system extensions:
#   static_assert, type aliases (using), decltype, scoped enums (enum class),
#   static class data members, and the destructor-spelling / missing-destructor
#   diagnostics for resource types.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-core-language.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "core_language: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

cat > features.cp <<'EOF'
#include <stdio.h>

enum class Color : int { Red = 1, Green = 2, Blue };
enum struct Shape { Circle = 10, Square };

using Int = int;

class Counter {
    int value;
public:
    static int created;
    Counter(void) { this->value = 0; Counter::created = Counter::created + 1; }
    void bump(void) { this->value = this->value + 1; }
    int get(void) { return this->value; }
};

int Counter::created = 0;

int main(void) {
    static_assert(sizeof(int) == 4, "int must be 4 bytes");
    static_assert(1 + 1 == 2);
    Int x = 5;
    decltype(x) y = x + 1;
    Color c = Color::Green;
    Shape s = Shape::Square;
    Counter a;
    Counter b;
    a.bump();
    b.bump();
    b.bump();
    printf("%d %d %d %d %d %d\n", x, y, (int)c, (int)s, a.get(), b.get());
    printf("created=%d\n", Counter::created);
    return 0;
}
EOF
if ! run_timeout 60 "$CPLUS" features.cp -o features >features.log 2>&1; then
  fail "core language features failed to compile" features.log
fi
out=$(./features)
want="5 6 2 11 1 2
created=2"
[ "$out" = "$want" ] || fail "unexpected output: $out"

cat > static_assert_fail.cp <<'EOF'
static_assert(1 == 2, "bad math");
int main(void) { return 0; }
EOF
if run_timeout 60 "$CPLUS" static_assert_fail.cp -o saf >saf.log 2>&1; then
  fail "false static_assert compiled"
fi
grep -q "bad math" saf.log || fail "static_assert message missing" saf.log

cat > enum_bad.cp <<'EOF'
enum class Color { Red = 1 };
int main(void) { return Color::Bogus; }
EOF
if run_timeout 60 "$CPLUS" enum_bad.cp -o enum_bad >enum_bad.log 2>&1; then
  fail "unknown enum class enumerator compiled"
fi
grep -q "not a member of enum class 'Color'" enum_bad.log ||
  fail "missing enum class diagnostic" enum_bad.log

cat > dtor_spelling.cp <<'EOF'
class T { int x; ~T() { } };
int main(void) { return 0; }
EOF
if run_timeout 60 "$CPLUS" dtor_spelling.cp -o dtor_spelling \
    >dtor_spelling.log 2>&1; then
  fail "~T() destructor spelling compiled"
fi
grep -q "C+ has no '~T()' destructor" dtor_spelling.log ||
  fail "missing destructor-spelling diagnostic" dtor_spelling.log

cat > missing_drop.cp <<'EOF'
resource struct R { int x; };
int main(void) { R r = {1}; return r.x; }
EOF
if run_timeout 60 "$CPLUS" missing_drop.cp -o missing_drop \
    >missing_drop.log 2>&1; then
  fail "resource without destructor compiled"
fi
grep -q "resource type 'R' has no destructor" missing_drop.log ||
  fail "missing resource destructor diagnostic" missing_drop.log

echo "core_language: PASS"
exit 0
