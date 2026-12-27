#!/bin/sh
# C+ gate for the four heap-free STL memory policies.  POSIX sh only; no
# Python.  One static source audit plus one build/run case per policy tag.
# Prints: CPLUS_STL_POLICIES <cases> <pass> <fail>
set -u

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/../.." && pwd)
HDR="$ROOT_DIR/stdlib/stl_policies.hp"
SRC="$SCRIPT_DIR/examples/policy_case.cp"
PSRC="$SCRIPT_DIR/examples/pool_rewind_case.cp"

if [ -n "${CPLUS_BIN:-}" ]; then
  COMPILER=$CPLUS_BIN
elif [ -n "${CPLUS_BUILD_ROOT:-}" ]; then
  COMPILER=$CPLUS_BUILD_ROOT/build-alpha/c+
elif [ -x "$ROOT_DIR/build/c+" ]; then
  COMPILER=$ROOT_DIR/build/c+
else
  COMPILER=$ROOT_DIR/build-alpha/c+
fi
if [ ! -x "$COMPILER" ]; then
  echo "CPLUS_STL_POLICIES FAIL compiler not found: $COMPILER" >&2
  echo "CPLUS_STL_POLICIES 5 0 5"
  exit 1
fi
case "$COMPILER" in
  /*) ;;
  *) COMPILER=$(CDPATH= cd -- "$(dirname -- "$COMPILER")" && pwd)/$(basename -- "$COMPILER") ;;
esac

WORK_DIR=${TMPDIR:-/tmp}/cplus_stl_policies_$$
mkdir -p "$WORK_DIR" || exit 2
trap 'rm -rf "$WORK_DIR"' EXIT HUP INT TERM

cd "$ROOT_DIR" || exit 2

total=0
pass=0
fail=0
note() { echo "CPLUS_STL_POLICIES note $*" >&2; }

# Static audit: no allocator call token may appear in the policy header or in
# the example source.  This is the grep-side assertion of zero allocator calls.
total=$((total + 1))
if grep -nEw 'malloc|calloc|realloc|free|cplus_alloc|cplus_realloc|cplus_release|stdlib_alloc|stdlib_calloc|stdlib_realloc|stdlib_release' \
      "$HDR" "$SRC" "$PSRC" >"$WORK_DIR/audit.log" 2>&1; then
  note "allocator call token found"
  cat "$WORK_DIR/audit.log" >&2
  fail=$((fail + 1))
else
  pass=$((pass + 1))
fi

for tag in arena stack data_stack scope; do
  total=$((total + 1))
  bin="$WORK_DIR/$tag.bin"
  out="$WORK_DIR/$tag.out"
  log="$WORK_DIR/$tag.log"
  enum_tag=$tag
  [ "$tag" = arena ] && enum_tag=cplus_stl_policy_arena
  if ! "$COMPILER" "$SRC" --default --sanitize=none -I. \
        -DPOLICY_TAG=$enum_tag -o "$bin" >"$log" 2>&1; then
    note "$tag build failed"
    tail -6 "$log" >&2
    fail=$((fail + 1))
    continue
  fi
  if ! "$bin" >"$out" 2>"$log"; then
    note "$tag run failed"
    tail -6 "$log" >&2
    fail=$((fail + 1))
    continue
  fi
  expected="POLICY $enum_tag alloc=1 grown=1 stable=1 reused=1 alloc_calls=0 release_calls=0"
  if ! grep -qx "$expected" "$out"; then
    note "$tag output mismatch"
    cat "$out" >&2
    fail=$((fail + 1))
    continue
  fi
  pass=$((pass + 1))
done

# Issue #258: the pool policy also needs rewind coverage.  Its slot class caps
# a request at CPLUS_STL_POOL_SLOT, so it cannot share policy_case.cp.
total=$((total + 1))
bin="$WORK_DIR/pool.bin"
out="$WORK_DIR/pool.out"
log="$WORK_DIR/pool.log"
if ! "$COMPILER" "$PSRC" --default --sanitize=none -I. -o "$bin" >"$log" 2>&1; then
  note "pool build failed"
  tail -6 "$log" >&2
  fail=$((fail + 1))
elif ! "$bin" >"$out" 2>"$log"; then
  note "pool run failed"
  tail -6 "$log" >&2
  fail=$((fail + 1))
elif ! grep -qx "POOL_REWIND distinct=1" "$out"; then
  note "pool output mismatch"
  cat "$out" >&2
  fail=$((fail + 1))
else
  pass=$((pass + 1))
fi

echo "CPLUS_STL_POLICIES $total $pass $fail"
[ "$fail" -eq 0 ]
