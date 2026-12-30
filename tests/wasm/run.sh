#!/bin/sh
# WASI target conformance suite (issue #438).
#
# Builds every case twice - native and `--target=wasm32-wasi` - runs both, and
# compares stdout, exit status and diagnostics. Also checks the negative paths
# (unsupported target, sanitizers, threads, STRICT rejection) and reproducible
# builds. Outcomes are classified PASS / FAIL / UNSUPPORTED / INFRA; skipped or
# unsupported cases are never counted as passes.
#
# Usage: CPLUS_BIN=build/c+ sh tests/wasm/run.sh

set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
. "$ROOT/scripts/portable_timeout.sh"
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
NODE=${NODE:-node}
OUT=${WASM_TEST_OUT:-"$ROOT/tests/out/wasm"}

PASS=0
FAIL=0
UNSUPPORTED=0
INFRA=0
FAILED=""

pass() { PASS=$((PASS + 1)); printf '  PASS %s\n' "$1"; }
unsupported() { UNSUPPORTED=$((UNSUPPORTED + 1)); printf '  UNSUPPORTED %s (%s)\n' "$1" "$2"; }
infra() { INFRA=$((INFRA + 1)); printf '  INFRA %s (%s)\n' "$1" "$2"; }
fail() {
  FAIL=$((FAIL + 1))
  FAILED="$FAILED
  - $1: $2"
  printf '  FAIL %s (%s)\n' "$1" "$2"
}

rm -rf "$OUT"
mkdir -p "$OUT/native" "$OUT/wasm"

if [ ! -x "$CPLUS" ]; then
  echo "error: c+ compiler not found at $CPLUS" >&2
  exit 1
fi
if ! command -v "$NODE" >/dev/null 2>&1; then
  echo "error: node is required to run WASI modules (set NODE=...)" >&2
  exit 1
fi

RUNNER="$ROOT/tests/wasm/wasi-run.mjs"

# Run a host binary via a child shell so a signal-terminated run (C+ trap abort)
# does not print the parent shell's "Abort trap" notice; the exit status is
# preserved.
run_native() {
  sh -c 'exec "$1"' _ "$1" >"$2" 2>"$3"
}


# --- positive cases: identical stdout and exit status on both targets -------
positive_cases="basic raii_defer exceptions ctl_string runtime_services"
for name in $positive_cases; do
  src="$ROOT/tests/wasm/cases/$name.cp"
  exp="$ROOT/tests/wasm/cases/$name.expected"
  exp_exit=0
  [ -f "$ROOT/tests/wasm/cases/$name.exit" ] && exp_exit=$(cat "$ROOT/tests/wasm/cases/$name.exit")

  if ! "$CPLUS" "$src" -o "$OUT/native/$name" >"$OUT/$name.native.build" 2>&1; then
    fail "$name" "native build failed"
    continue
  fi
  if ! "$CPLUS" --target=wasm32-wasi "$src" -o "$OUT/wasm/$name.wasm" >"$OUT/$name.wasm.build" 2>&1; then
    fail "$name" "wasm build failed: $(head -1 "$OUT/$name.wasm.build")"
    continue
  fi

  run_native "$OUT/native/$name" "$OUT/$name.native.stdout" "$OUT/$name.native.stderr"; nrc=$?
  ("$NODE" "$RUNNER" "$OUT/wasm/$name.wasm" >"$OUT/$name.wasm.stdout" 2>"$OUT/$name.wasm.stderr"); wrc=$?

  ok=1
  if ! cmp -s "$OUT/$name.native.stdout" "$exp"; then
    ok=0; echo "    native stdout differs from $name.expected"
  fi
  if ! cmp -s "$OUT/$name.wasm.stdout" "$exp"; then
    ok=0; echo "    wasm stdout differs from $name.expected"
  fi
  if [ "$nrc" != "$exp_exit" ]; then
    ok=0; echo "    native exit $nrc != expected $exp_exit"
  fi
  if [ "$wrc" != "$exp_exit" ]; then
    ok=0; echo "    wasm exit $wrc != expected $exp_exit"
  fi
  if [ "$ok" = 1 ]; then pass "$name"; else fail "$name" "output/exit mismatch"; fi
done

# --- trap cases: both targets fail with the same safety diagnostic ---------
trap_cases="bounds_trap overflow_trap"
for name in $trap_cases; do
  src="$ROOT/tests/wasm/cases/$name.cp"
  exp="$ROOT/tests/wasm/cases/$name.expected"
  needle=$(cat "$ROOT/tests/wasm/cases/$name.stderr")

  if ! "$CPLUS" "$src" -o "$OUT/native/$name" >"$OUT/$name.native.build" 2>&1; then
    fail "$name" "native build failed"
    continue
  fi
  if ! "$CPLUS" --target=wasm32-wasi "$src" -o "$OUT/wasm/$name.wasm" >"$OUT/$name.wasm.build" 2>&1; then
    fail "$name" "wasm build failed: $(head -1 "$OUT/$name.wasm.build")"
    continue
  fi

  run_native "$OUT/native/$name" "$OUT/$name.native.stdout" "$OUT/$name.native.stderr"; nrc=$?
  ("$NODE" "$RUNNER" "$OUT/wasm/$name.wasm" >"$OUT/$name.wasm.stdout" 2>"$OUT/$name.wasm.stderr"); wrc=$?

  ok=1
  if [ "$nrc" = 0 ]; then ok=0; echo "    native did not trap (exit 0)"; fi
  if [ "$wrc" = 0 ]; then ok=0; echo "    wasm did not trap (exit 0)"; fi
  if ! cmp -s "$OUT/$name.native.stdout" "$exp"; then
    ok=0; echo "    native stdout differs from $name.expected"
  fi
  if ! cmp -s "$OUT/$name.wasm.stdout" "$exp"; then
    ok=0; echo "    wasm stdout differs from $name.expected"
  fi
  if ! grep -Fq "$needle" "$OUT/$name.native.stderr"; then
    ok=0; echo "    native stderr missing '$needle'"
  fi
  if ! grep -Fq "$needle" "$OUT/$name.wasm.stderr"; then
    ok=0; echo "    wasm stderr missing '$needle'"
  fi
  if [ "$ok" = 1 ]; then pass "$name"; else fail "$name" "trap mismatch"; fi
done

# --- negative compile cases: rejected by both targets ----------------------
negative_cases="null_deref bounds_static"
for name in $negative_cases; do
  src="$ROOT/tests/wasm/negative/$name.cp"
  needle=$(cat "$ROOT/tests/wasm/negative/$name.diag")
  "$CPLUS" --strict "$src" -o "$OUT/native/${name}_neg" >"$OUT/$name.native.log" 2>&1; nrc=$?
  "$CPLUS" --strict --target=wasm32-wasi "$src" -o "$OUT/wasm/${name}_neg.wasm" >"$OUT/$name.wasm.log" 2>&1; wrc=$?

  ok=1
  if [ "$nrc" = 0 ]; then ok=0; echo "    native accepted a program it must reject"; fi
  if [ "$wrc" = 0 ]; then ok=0; echo "    wasm accepted a program it must reject"; fi
  if ! grep -Fq "$needle" "$OUT/$name.native.log"; then ok=0; echo "    native diagnostic missing '$needle'"; fi
  if ! grep -Fq "$needle" "$OUT/$name.wasm.log"; then ok=0; echo "    wasm diagnostic missing '$needle'"; fi
  if [ "$ok" = 1 ]; then pass "reject:$name"; else fail "reject:$name" "diagnostic mismatch"; fi
done

# --- unsupported source API: pthread is compile-rejected on wasm -----------
{
  src="$ROOT/tests/wasm/negative/threads_unsupported.cp"
  if "$CPLUS" "$src" -o "$OUT/native/threads" >"$OUT/threads.native.log" 2>&1; then
    unsupported "threads" "pthread program compiles natively; wasm32-wasi is single-threaded"
  else
    fail "threads" "native pthread baseline build failed"
  fi
  "$CPLUS" --legacy-c --target=wasm32-wasi "$src" -o "$OUT/wasm/threads.wasm" >"$OUT/threads.wasm.log" 2>&1; wrc=$?
  if [ "$wrc" = 0 ]; then
    fail "threads" "wasm target accepted pthread_create"
  elif grep -q "does not have threads enabled" "$OUT/threads.wasm.log"; then
    pass "reject:threads-wasm"
  else
    fail "threads" "unexpected diagnostic: $(head -1 "$OUT/threads.wasm.log")"
  fi
}

# --- flag/target contract negative tests -----------------------------------
check_reject_flag() {
  label=$1; needle=$2
  shift 2
  "$@" >"$OUT/$label.log" 2>&1; rc=$?
  if [ "$rc" = 0 ]; then
    fail "$label" "accepted an unsupported configuration"
  elif grep -q "$needle" "$OUT/$label.log"; then
    pass "$label"
  else
    fail "$label" "expected '$needle', got: $(head -1 "$OUT/$label.log")"
  fi
}
SRC="$ROOT/tests/wasm/cases/basic.cp"
# --- unsupported host API fails with a deterministic link-time diagnostic ---
check_reject_flag "clock-unsupported" "undefined symbol: clock" \
  "$CPLUS" --legacy-c --target=wasm32-wasi "$ROOT/tests/wasm/negative/clock_unsupported.cp" \
  -o "$OUT/wasm/clock.wasm"
check_reject_flag "target-unknown" "unsupported target" \
  "$CPLUS" --target=wasm32-unknown-unknown "$SRC" -o "$OUT/wasm/unknown.wasm"
check_reject_flag "sanitizer-unsupported" "not supported for target wasm32-wasi" \
  "$CPLUS" --sanitize=address --target=wasm32-wasi "$SRC" -o "$OUT/wasm/san.wasm"
check_reject_flag "auto-runtime-unsupported" "not supported for target wasm32-wasi" \
  "$CPLUS" --auto-runtime --target=wasm32-wasi "$SRC" -o "$OUT/wasm/ar.wasm"
check_reject_flag "run-unsupported" "not supported for target wasm32-wasi" \
  "$CPLUS" --target=wasm32-wasi run "$SRC"

# --- target reporting -------------------------------------------------------
if "$CPLUS" --print-targets | grep -q "wasm32-wasi"; then
  pass "print-targets"
else
  fail "print-targets" "wasm32-wasi missing"
fi
if "$CPLUS" --print-target-capabilities=wasm32-wasi | grep -q "target: wasm32-wasi"; then
  pass "print-target-capabilities"
else
  fail "print-target-capabilities" "missing capability report"
fi
if "$CPLUS" --print-target-capabilities=wasm32-wasi | grep -q "status: supported"; then
  pass "target-available"
else
  fail "target-available" "wasm32-wasi toolchain reported unavailable"
fi
if "$CPLUS" --print-target-capabilities=wasm32-wasi --format=json >"$OUT/caps.json" 2>"$OUT/caps.err"; then
  if "$NODE" -e "JSON.parse(require('fs').readFileSync('$OUT/caps.json','utf8'))" 2>/dev/null; then
    pass "print-target-capabilities-json"
  else
    fail "print-target-capabilities-json" "invalid JSON"
  fi
else
  fail "print-target-capabilities-json" "exit $?"
fi

# --- STRICT passes on wasm for a clean program, and never downgrades -------
if "$CPLUS" --strict --target=wasm32-wasi "$SRC" -o "$OUT/wasm/strict_basic.wasm" >"$OUT/strict.log" 2>&1; then
  pass "strict-clean"
else
  fail "strict-clean" "STRICT rejected a clean program"
fi

# --- reproducible builds: identical bytes across clean rebuilds -------------
repro_case() {
  mode=$1
  out="$OUT/wasm/repro.wasm"
  rm -f "$out" "$OUT/wasm/repro.first"
  if ! "$CPLUS" $mode --target=wasm32-wasi "$SRC" -o "$out" >"$OUT/repro1.log" 2>&1; then
    fail "reproducible$mode" "first build failed"
    return
  fi
  cp "$out" "$OUT/wasm/repro.first"
  if ! "$CPLUS" $mode --target=wasm32-wasi "$SRC" -o "$out" >"$OUT/repro2.log" 2>&1; then
    fail "reproducible$mode" "second build failed"
    return
  fi
  if cmp -s "$out" "$OUT/wasm/repro.first"; then
    pass "reproducible$mode"
  else
    fail "reproducible$mode" "two clean rebuilds differ"
  fi
}
repro_case ""
repro_case "--release"

# --- host containment: a non-terminating module is killable by the host -----
cat >"$OUT/wasm/loop.cp" <<'EOF'
int main(void) {
  volatile int keep = 1;
  while (keep) { }
  return 0;
}
EOF
if "$CPLUS" --release --target=wasm32-wasi "$OUT/wasm/loop.cp" -o "$OUT/wasm/loop.wasm" >"$OUT/loop.build.log" 2>&1; then
  timeout 3 "$NODE" "$RUNNER" "$OUT/wasm/loop.wasm" >"$OUT/loop.out" 2>"$OUT/loop.err"; lrc=$?
  if [ "$lrc" = 124 ] || [ "$lrc" = 137 ]; then
    pass "host-timeout-contains-loop"
  else
    fail "host-timeout-contains-loop" "expected timeout termination, exit $lrc"
  fi
else
  fail "host-timeout-contains-loop" "build failed"
fi

# --- filesystem API: capability denial and preopened directory -------------
fs_cap_name="filesystem_capability"
fs_cap_src="$ROOT/tests/wasm/cases/$fs_cap_name.cp"
fs_cap_exp="$ROOT/tests/wasm/cases/$fs_cap_name.expected"
if "$CPLUS" --target=wasm32-wasi "$fs_cap_src" -o "$OUT/wasm/$fs_cap_name.wasm" >"$OUT/$fs_cap_name.build" 2>&1; then
  "$NODE" "$RUNNER" "$OUT/wasm/$fs_cap_name.wasm" >"$OUT/$fs_cap_name.stdout" 2>"$OUT/$fs_cap_name.stderr"; fs_rc=$?
  if [ "$fs_rc" = 0 ] && cmp -s "$OUT/$fs_cap_name.stdout" "$fs_cap_exp"; then
    pass "$fs_cap_name"
  else
    fail "$fs_cap_name" "exit $fs_rc or stdout mismatch"
  fi
else
  fail "$fs_cap_name" "wasm build failed"
fi

fs_pre_name="filesystem_preopen"
fs_pre_src="$ROOT/tests/wasm/cases/$fs_pre_name.cp"
fs_pre_exp="$ROOT/tests/wasm/cases/$fs_pre_name.expected"
fs_pre_host="$OUT/wasm/preopen_host"
rm -rf "$fs_pre_host"
mkdir -p "$fs_pre_host"
if "$CPLUS" --target=wasm32-wasi "$fs_pre_src" -o "$OUT/wasm/$fs_pre_name.wasm" >"$OUT/$fs_pre_name.build" 2>&1; then
  "$NODE" "$RUNNER" "--preopen=$fs_pre_host:/work" "$OUT/wasm/$fs_pre_name.wasm" >"$OUT/$fs_pre_name.stdout" 2>"$OUT/$fs_pre_name.stderr"; fs_rc=$?
  if [ "$fs_rc" = 0 ] && cmp -s "$OUT/$fs_pre_name.stdout" "$fs_pre_exp"; then
    pass "$fs_pre_name"
  else
    fail "$fs_pre_name" "exit $fs_rc or stdout mismatch"
  fi
else
  fail "$fs_pre_name" "wasm build failed"
fi

echo
echo "WASI conformance summary: PASS=$PASS FAIL=$FAIL UNSUPPORTED=$UNSUPPORTED INFRA=$INFRA"
if [ -n "$FAILED" ]; then
  printf 'failures:%s\n' "$FAILED"
fi
if [ "$FAIL" -ne 0 ] || [ "$INFRA" -ne 0 ]; then
  exit 1
fi
exit 0
