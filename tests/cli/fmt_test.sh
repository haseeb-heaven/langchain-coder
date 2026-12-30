#!/bin/sh
# Contract test for `c+ fmt` (source formatter).
#
# Asserts the layout rules, that formatting is idempotent, that -i and --check
# behave as documented, and — most importantly — that the token sequence of
# every formatted file (including the repository's own C+ sources) is
# unchanged, so formatting can never change what a program means.
#
# Usage: CPLUS_BIN=build/c+ sh tests/cli/fmt_test.sh
set -eu

BIN="${CPLUS_BIN:-$PWD/build/c+}"
if [ ! -x "$BIN" ]; then
  echo "fmt: SKIP (no executable at $BIN; set CPLUS_BIN)"
  exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
  echo "fmt: SKIP (python3 is required)"
  exit 0
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/cplus-fmt.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

FAILED=0
ok() { printf 'PASS %s\n' "$*"; }
bad() { printf 'FAIL %s\n' "$*"; FAILED=1; }

# --- 1. spacing and indentation rules --------------------------------------

cat > "$TMP/messy.cp" <<'EOF'
#include <stdio.h>
int   main( void )
{
int a[4]={1,2,3,4};
int s = 0;
for( int i=0;i<4;i++ ){
s+=a[i];
}
if( s > 5 ){
printf( "%d\n" , s );
}else{
printf( "small" );
}
return 0;
}
EOF

cat > "$TMP/messy.expected" <<'EOF'
#include <stdio.h>
int main(void)
{
    int a[4] = {1, 2, 3, 4};
    int s = 0;
    for (int i = 0; i < 4; i++) {
        s += a[i];
    }
    if (s > 5) {
        printf("%d\n", s);
    } else {
        printf("small");
    }
    return 0;
}
EOF

"$BIN" fmt "$TMP/messy.cp" > "$TMP/messy.out" 2> "$TMP/messy.err"
if diff -u "$TMP/messy.expected" "$TMP/messy.out" > "$TMP/messy.diff"; then
  ok "spacing and indentation"
else
  cat "$TMP/messy.diff"
  bad "spacing and indentation"
fi
[ -s "$TMP/messy.err" ] && bad "fmt wrote to stderr on success" || ok "clean stderr"

# --- 2. comments, directives, templates, labels ----------------------------

cat > "$TMP/mixed.cp" <<'EOF'
#define  MAX( a,b )  ((a)>(b)?(a):(b))   // keep directive
template<typename T>
class Box{
public:
T value;
Box(T v){this->value=v;}
};
/* multi
   line   comment */
map<string<arena>, int, data_stack> counts;
EOF

cat > "$TMP/mixed.expected" <<'EOF'
#define  MAX( a,b )  ((a)>(b)?(a):(b))   // keep directive
template<typename T>
class Box {
public:
    T value;
    Box(T v) {this->value = v;}
};
/* multi
   line   comment */
map<string<arena>, int, data_stack> counts;
EOF

"$BIN" fmt "$TMP/mixed.cp" > "$TMP/mixed.out" 2>/dev/null
if diff -u "$TMP/mixed.expected" "$TMP/mixed.out" > "$TMP/mixed.diff"; then
  ok "directives, comments, templates, labels"
else
  cat "$TMP/mixed.diff"
  bad "directives, comments, templates, labels"
fi

# switch labels sit one level out from their statements, and blank runs collapse
cat > "$TMP/labels.cp" <<'EOF'
int f(int x){
switch(x){
case 1:
return 10;
default:
return 0;
}
}
EOF

cat > "$TMP/labels.expected" <<'EOF'
int f(int x) {
    switch (x) {
    case 1:
        return 10;
    default:
        return 0;
    }
}
EOF

"$BIN" fmt "$TMP/labels.cp" > "$TMP/labels.out" 2>/dev/null
if diff -u "$TMP/labels.expected" "$TMP/labels.out" > "$TMP/labels.diff"; then
  ok "switch labels"
else
  cat "$TMP/labels.diff"
  bad "switch labels"
fi

printf 'int x;\n\n\n\nint y;\n' > "$TMP/blanks.cp"
printf 'int x;\n\nint y;\n' > "$TMP/blanks.expected"
"$BIN" fmt "$TMP/blanks.cp" > "$TMP/blanks.out" 2>/dev/null
if diff -u "$TMP/blanks.expected" "$TMP/blanks.out" > "$TMP/blanks.diff"; then
  ok "blank line runs collapse to one"
else
  cat "$TMP/blanks.diff"
  bad "blank line runs collapse to one"
fi

# --- 3. idempotence and -i/--check -----------------------------------------

"$BIN" fmt "$TMP/messy.out" > "$TMP/messy.out2" 2>/dev/null
if diff -u "$TMP/messy.expected" "$TMP/messy.out2" > /dev/null 2>&1; then
  ok "formatting is idempotent"
else
  bad "formatting is idempotent"
fi

cp "$TMP/messy.cp" "$TMP/ip.cp"
"$BIN" fmt -i "$TMP/ip.cp" 2>/dev/null
if diff -u "$TMP/messy.expected" "$TMP/ip.cp" > /dev/null 2>&1; then
  ok "-i rewrites the file in place"
else
  bad "-i rewrites the file in place"
fi

set +e
"$BIN" fmt --check "$TMP/ip.cp" > "$TMP/check.ok.out" 2> "$TMP/check.ok.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "--check accepts a formatted file" || bad "--check rejected a formatted file (rc=$rc)"

set +e
"$BIN" fmt --check "$TMP/messy.cp" > "$TMP/check.bad.out" 2> "$TMP/check.bad.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "--check rejects an unformatted file" || bad "--check exit was $rc for an unformatted file"
grep -q 'CPLUS-FMT' "$TMP/check.bad.err" && ok "--check reports CPLUS-FMT" || bad "--check message missing CPLUS-FMT"
[ ! -s "$TMP/check.bad.out" ] && ok "--check writes nothing to stdout" || bad "--check wrote to stdout"

# --- 4. stdin and argument errors ------------------------------------------

"$BIN" fmt - < "$TMP/messy.cp" > "$TMP/stdin.out" 2>/dev/null
if diff -u "$TMP/messy.expected" "$TMP/stdin.out" > /dev/null 2>&1; then
  ok "stdin ('-') formats to stdout"
else
  bad "stdin ('-') formats to stdout"
fi

set +e
"$BIN" fmt > /dev/null 2> "$TMP/empty.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && grep -q 'no input files' "$TMP/empty.err" && ok "no input files is an error" || bad "no input files handling"

set +e
"$BIN" fmt --bogus "$TMP/messy.cp" > /dev/null 2> "$TMP/bogus.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && grep -q 'unknown option' "$TMP/bogus.err" && ok "unknown option is rejected" || bad "unknown option handling"

set +e
"$BIN" fmt -i --check "$TMP/messy.cp" > /dev/null 2> "$TMP/combo.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "-i with --check is rejected" || bad "-i with --check was accepted"

# --- 5. token sequence is preserved on real C+ sources ----------------------

cat > "$TMP/tokens.py" <<'PY'
import pathlib, subprocess, sys

PUNCTS = ["...", "<<=", ">>=", "->*", "##", "<:", ":>", "<%", "%>", "%:",
          "::", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&",
          "||", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", ".*", "#"]

def lex(src):
    """Non-whitespace tokens; mirrors compiler/Sema/CPlusLexer.cpp."""
    toks, i, n = [], 0, len(src)
    if src[:3] == "\ufeff":
        i = 3
    while i < n:
        c = src[i]
        if c in " \t\r\n\v\f":
            i += 1
            continue
        if src.startswith("//", i):
            start = i
            i += 2
            while i < n:
                if src[i] == "\\" and i + 1 < n:
                    if src[i + 1] == "\n":
                        i += 2; continue
                    if src[i + 1] == "\r":
                        i += 3 if i + 2 < n and src[i + 2] == "\n" else 2
                        continue
                if src[i] in "\n\r":
                    break
                i += 1
            toks.append(src[start:i]); continue
        if src.startswith("/*", i):
            start = i; i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                i += 1
            i = min(n, i + 2)
            toks.append(src[start:i]); continue
        if c in "\"'" or (c in "uUL" and i + 1 < n and src[i + 1] in "\"'") or \
           (c == "u" and i + 2 < n and src[i + 1] == "8" and src[i + 2] in "\"'"):
            start = i
            if c in "\"'":
                quote = c; i += 1
            else:
                i += 2 if (c == "u" and i + 1 < n and src[i + 1] == "8") else 1
                quote = src[i]; i += 1
            while i < n and src[i] != quote:
                if src[i] in "\n\r":
                    break
                if src[i] == "\\" and i + 1 < n:
                    if src[i + 1] in "\n\r":
                        i += 3 if src[i + 1] == "\r" and i + 2 < n and src[i + 2] == "\n" else 2
                    else:
                        i += 2
                    continue
                i += 1
            if i < n and src[i] == quote:
                i += 1
            toks.append(src[start:i]); continue
        if c.isalpha() or c in "_$":
            start = i
            while i < n and (src[i].isalnum() or src[i] in "_$"):
                i += 1
            toks.append(src[start:i]); continue
        if c.isdigit() or (c == "." and i + 1 < n and src[i + 1].isdigit()):
            start = i
            while i < n:
                d = src[i]
                if d.isalnum() or d in "._":
                    i += 1
                elif d in "+-" and i > start and src[i - 1] in "eEpP":
                    i += 1
                else:
                    break
            toks.append(src[start:i]); continue
        for p in PUNCTS:
            if src.startswith(p, i):
                toks.append(p); i += len(p); break
        else:
            toks.append(c); i += 1
    return toks

bad = 0
for path in sys.argv[2:]:
    src = pathlib.Path(path).read_text(encoding="utf-8", errors="replace")
    proc = subprocess.run([sys.argv[1], "fmt", path], capture_output=True)
    if proc.returncode != 0:
        print("FAIL format failed:", path); bad += 1; continue
    out = proc.stdout.decode("utf-8", errors="replace")
    if lex(src) != lex(out):
        print("FAIL token sequence changed:", path); bad += 1; continue
    again = subprocess.run([sys.argv[1], "fmt", "-"], input=out.encode(),
                           capture_output=True)
    if again.stdout.decode("utf-8", errors="replace") != out:
        print("FAIL not idempotent:", path); bad += 1
print("checked", len(sys.argv) - 2, "files,", bad, "failures")
sys.exit(1 if bad else 0)
PY

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
FILES=""
for f in $(ls "$ROOT"/stdlib/*.hp | head -5) \
         $(ls "$ROOT"/tests/cases/*.cp | head -8) \
         $(ls "$ROOT"/examples/modern_c_ports/*.cp 2>/dev/null | head -2); do
  [ -f "$f" ] && FILES="$FILES $f"
done
if [ -z "$FILES" ]; then
  bad "no C+ sources found for the token-preservation sweep"
elif python3 "$TMP/tokens.py" "$BIN" $FILES > "$TMP/tokens.log" 2>&1; then
  ok "token sequence preserved and idempotent ($(cat "$TMP/tokens.log"))"
else
  tail -10 "$TMP/tokens.log"
  bad "token sequence preserved"
fi

# --- 6. a formatted C+ program still compiles and runs ---------------------

cat > "$TMP/prog.cp" <<'EOF'
#include <stdio.h>
class Box {
public:
    int value;
    Box(int v) { this->value = v; }
    int get() { return this->value; }
};
int main(void) {
    Box b = Box(7);
    printf("%d\n", b.get());
    return 0;
}
EOF

"$BIN" fmt "$TMP/prog.cp" > "$TMP/prog.formatted.cp" 2>/dev/null
if "$BIN" --sanitize=none "$TMP/prog.formatted.cp" -o "$TMP/prog.exe" > "$TMP/prog.build.log" 2>&1 \
    && [ "$("$TMP/prog.exe")" = "7" ]; then
  ok "formatted C+ program compiles and runs"
else
  tail -5 "$TMP/prog.build.log"
  bad "formatted C+ program compiles and runs"
fi

if [ "$FAILED" -ne 0 ]; then
  echo "fmt: FAILED"
  exit 1
fi
echo "fmt: all checks passed"
