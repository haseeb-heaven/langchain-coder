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


cat > audit_regressions.cp <<'EOF'
#include <stdio.h>

class T {
    int x;
public:
    T(int v) { this->x = v; }
    T(const T &other) = delete;
    int get(void) { return this->x; }
};

class Point {
public:
    int x;
    int y;
};

Point same(Point p) { return p; }

template <typename T> T copyv(T a) { return a; }
template <typename T> T id(T a) { return a; }

struct S { int v; };
template <typename T> T getx(T a) { return a; }

template <typename T> struct Box { T value; };
template <typename T> struct Node { T value; Node<T> *next; };

class Holder {
public:
    int v;
    template <typename T> T scaled(T x) { return x + this->v; }
};

class Explicit {
    int x;
public:
    explicit Explicit(int v) { this->x = v; }
    int get(void) { return this->x; }
};

int main(void) {
    T t = T(5);
    Point p;
    p.x = 3;
    p.y = 4;
    Point q = same(p);
    Point c = copyv(p);
    int x = 9;
    int *ip = id(&x);
    struct S s;
    s.v = 4;
    struct S r = getx(s);
    Box<bool> b;
    b.value = 1;
    Node<int> n;
    n.value = 2;
    n.next = 0;
    Holder h;
    h.v = 3;
    Explicit e = Explicit(7);
    printf("%d %d %d %d %d %d %d %d %d\n", t.get(), q.x, c.y, *ip, r.v,
           (int)b.value, n.value, h.scaled(5), e.get());
    return 0;
}
EOF
if ! run_timeout 60 "$CPLUS" audit_regressions.cp -o audit_regressions \
    >audit_regressions.log 2>&1; then
  fail "core language audit regressions failed to compile" audit_regressions.log
fi
out=$(./audit_regressions)
[ "$out" = "5 3 4 9 4 1 2 8 7" ] || fail "unexpected audit regression output: $out"

cat > deleted_copy.cp <<'EOF'
class T { int x; public: T(int v) { this->x = v; } T(const T &o) = delete; int get(void) { return this->x; } };
int main(void) { T a = T(1); T b = T(a); return b.get(); }
EOF
if run_timeout 60 "$CPLUS" deleted_copy.cp -o deleted_copy \
    >deleted_copy.log 2>&1; then
  fail "deleted copy constructor call compiled"
fi
grep -q "copy constructor of 'T' is deleted" deleted_copy.log ||
  fail "missing deleted copy-constructor diagnostic" deleted_copy.log

cat > deleted_default.cp <<'EOF'
class T { int x; public: T() = delete; T(int v) { this->x = v; } };
int main(void) { T t; return 0; }
EOF
if run_timeout 60 "$CPLUS" deleted_default.cp -o deleted_default \
    >deleted_default.log 2>&1; then
  fail "deleted default constructor declaration compiled"
fi
grep -q "constructor 'T()' is deleted" deleted_default.log ||
  fail "missing deleted default-constructor diagnostic" deleted_default.log

cat > deduce_conflict.cp <<'EOF'
template <typename T> T addv(T a, T b) { return a + b; }
int main(void) { return addv(1, 2.5); }
EOF
if run_timeout 60 "$CPLUS" deduce_conflict.cp -o deduce_conflict \
    >deduce_conflict.log 2>&1; then
  fail "conflicting template deduction compiled"
fi
grep -q "deduced conflicting types" deduce_conflict.log ||
  fail "missing conflicting-deduction diagnostic" deduce_conflict.log

cat > deduce_noarg.cp <<'EOF'
template <typename T> T id(T a) { return a; }
int main(void) { return id(); }
EOF
if run_timeout 60 "$CPLUS" deduce_noarg.cp -o deduce_noarg \
    >deduce_noarg.log 2>&1; then
  fail "zero-argument template deduction compiled"
fi
grep -q "cannot deduce template parameter" deduce_noarg.log ||
  fail "missing zero-argument deduction diagnostic" deduce_noarg.log

cat > concept_unsupported.cp <<'EOF'
template <typename T> concept Addable = requires(T a, T b) { a + b; };
int main(void) { return 0; }
EOF
if run_timeout 60 "$CPLUS" concept_unsupported.cp -o concept_unsupported \
    >concept_unsupported.log 2>&1; then
  fail "concept declaration compiled silently"
fi
grep -q "concepts are not supported" concept_unsupported.log ||
  fail "missing concept diagnostic" concept_unsupported.log

cat > tmpl_static_assert.cp <<'EOF'
template <typename T> struct Box {
    T v;
    _Static_assert(sizeof(T) == 4, "four");
};
int main(void) { Box<double> b; b.v = 1.0; return 0; }
EOF
if run_timeout 60 "$CPLUS" tmpl_static_assert.cp -o tmpl_static_assert \
    >tmpl_static_assert.log 2>&1; then
  fail "template-body static_assert was dropped"
fi
grep -q "static assertion failed" tmpl_static_assert.log ||
  fail "missing template static_assert failure" tmpl_static_assert.log

echo "core_language: PASS"
exit 0
