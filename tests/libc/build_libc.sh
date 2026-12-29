#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CC=${CPLUS_CLANG:-clang}
OUT=${CPLUS_LIBC_OUT:-"$ROOT/build/libc"}
mkdir -p "$OUT"
CFLAGS="-O2 -Wall -Wextra -pedantic -std=c99 -fno-builtin-fmax -fno-builtin-fmin -fno-builtin-fmaxf -fno-builtin-fminf -fno-builtin-fmaxl -fno-builtin-fminl -I$ROOT/libc -I$ROOT/libc/include -I$ROOT/libc/install-include"

# Probe host C23 symbols instead of trusting a glibc version macro. Ubuntu
# 24.04 is glibc 2.39 and declares memset_explicit()/timespec_getres(), but
# does not export either symbol, so delegating to them failed to link. Only
# enable the wrapper when the symbol actually resolves.
probe_symbol() {
    _name=$1
    # Declare the prototype locally so the probe answers exactly one
    # question: does this C library export the symbol? A header-only
    # declaration (Ubuntu 24.04 declares both and exports neither) must not
    # satisfy it.
    cat >"$OUT/probe_$_name.c" <<EOF
#include <stddef.h>
#include <time.h>
extern void *memset_explicit(void *, int, size_t);
extern int timespec_getres(struct timespec *, int);
int main(void) { volatile void *p = (void *)$_name; (void)p; return 0; }
EOF
    if "$CC" -std=c99 $PROBE_FLAGS "$OUT/probe_$_name.c" -o "$OUT/probe_$_name" \
            >/dev/null 2>&1; then
        printf '%s' "-DCPLUS_C23_HOST_HAS_$(printf '%s' "$_name" | tr '[:lower:]' '[:upper:]')"
    fi
    rm -f "$OUT/probe_$_name.c" "$OUT/probe_$_name"
}
PROBE_FLAGS=""
case "$(uname -s)" in Linux) PROBE_FLAGS="-D_GNU_SOURCE" ;; esac
C23_HOST_FLAGS=""
for _sym in memset_explicit timespec_getres; do
    _flag=$(probe_symbol "$_sym")
    if [ -n "$_flag" ]; then
        CFLAGS="$CFLAGS $_flag"
        C23_HOST_FLAGS="$C23_HOST_FLAGS $_flag"
        echo "build_libc: host exports $_sym" >&2
    fi
done
# Tests must see the same answer the archive was built with; publishing the
# flags keeps a test from referencing a wrapper that was compiled out.
printf '%s\n' "${C23_HOST_FLAGS:-}" >"$OUT/c23_host_flags.txt"

OBJECTS=""
for f in "$ROOT"/libc/log/log.c "$ROOT"/libc/src/errno/errno.c "$ROOT"/libc/src/stdlib/alloc.c "$ROOT"/libc/src/stdlib/stdlib_extra.c "$ROOT"/libc/src/stdlib/stdlib_extra2.c "$ROOT"/libc/src/stdlib/stdlib_extra3.c "$ROOT"/libc/src/stdlib/stdlib_extra4.c "$ROOT"/libc/src/stdlib/stdlib_extra5.c "$ROOT"/libc/src/stdlib/stdlib_extra6.c "$ROOT"/libc/src/stdlib/assert_extra.c "$ROOT"/libc/src/stdlib/musl_stdlib_extra.c "$ROOT"/libc/src/string/extra2.c "$ROOT"/libc/src/string/extra3.c "$ROOT"/libc/src/string/string_extra4.c "$ROOT"/libc/src/string/string_extra5.c "$ROOT"/libc/src/string/string_extra6.c "$ROOT"/libc/src/string/strtok.c "$ROOT"/libc/src/string/musl_extra.c "$ROOT"/libc/src/string/strndup.c "$ROOT"/libc/src/string/strerror.c "$ROOT"/libc/src/string/memory.c "$ROOT"/libc/src/string/bounded.c "$ROOT"/libc/src/string/string.c "$ROOT"/libc/src/string/extra.c "$ROOT"/libc/src/string/upstream_safecrt.c "$ROOT"/libc/src/math/c23_nextup.c "$ROOT"/libc/src/math/c23_arith.c "$ROOT"/libc/src/math/c23_hypot16.c "$ROOT"/libc/src/stdlib/c23_time_unicode.c "$ROOT"/libc/src/thread/sync_checked.c "$ROOT"/libc/src/stdlib/alloc_hardened.c "$ROOT"/libc/src/runtime/violation_log.c "$ROOT"/libc/src/stdlib/datastack_tls.c "$ROOT"/libc/src/stdio/stdio.c "$ROOT"/libc/src/stdio/stdio2.c "$ROOT"/libc/src/ctype/ctype.c "$ROOT"/libc/src/wchar/wchar.c "$ROOT"/libc/src/wctype/wctype.c "$ROOT"/libc/src/ctype/ctype2.c "$ROOT"/libc/src/ctype/ctype3.c "$ROOT"/libc/src/math/math.c "$ROOT"/libc/src/math/math2.c "$ROOT"/libc/src/math/math3.c "$ROOT"/libc/src/math/math4.c "$ROOT"/libc/src/time/time.c "$ROOT"/libc/src/time/time_extra.c "$ROOT"/libc/src/locale/locale.c "$ROOT"/libc/src/signal/signal.c "$ROOT"/libc/src/signal/signal2.c "$ROOT"/libc/src/stdio/stdio3.c "$ROOT"/libc/src/fenv/fenv.c "$ROOT"/libc/src/complex/complex.c "$ROOT"/libc/src/thread/thread.c "$ROOT"/libc/src/thread/threads_c11.c "$ROOT"/libc/src/fenv/fenv_extra.c "$ROOT"/libc/src/time/time_ascii.c "$ROOT"/libc/src/wchar/wchar_numeric.c "$ROOT"/libc/src/wchar/wchar_multibyte.c "$ROOT"/libc/src/wchar/wchar_format.c "$ROOT"/libc/src/wctype/wctype_extra.c "$ROOT"/libc/src/complex/complex_extra.c "$ROOT"/libc/src/complex/complex_inverse.c "$ROOT"/libc/src/wchar/wchar_gaps.c "$ROOT"/libc/src/uchar/uchar.c "$ROOT"/libc/src/c23_small_gaps.c "$ROOT"/libc/src/c23_upstream_small.c "$ROOT"/libc/src/uchar/uchar_c23.c "$ROOT"/libc/src/math/math_c23_upstream.c "$ROOT"/libc/src/math/math_c23.c "$ROOT"/libc/src/math/math_c23_hypot3_f16.c "$ROOT"/libc/src/math/math_c23_next.c "$ROOT"/libc/src/math/math_c23_musl.c "$ROOT"/libc/src/math/math_gaps.c "$ROOT"/libc/src/math/math_float.c "$ROOT"/libc/src/math/math_ldouble.c "$ROOT"/libc/src/stdlib/stdlib_c17.c "$ROOT"/libc/src/stdlib/inttypes_wide.c "$ROOT"/libc/src/stdlib/atomic_wrappers.c; do
  b="$OUT/$(basename "$f" .c).o"
  # Incremental: rebuild only when the object is missing or its source is newer.
  if [ ! -f "$b" ] || [ "$f" -nt "$b" ]; then
    "$CC" $CFLAGS -c "$f" -o "$b"
  fi
  OBJECTS="$OBJECTS $b"
done
# Archive ONLY the objects built from the explicit source list above.  Using
# "$OUT"/*.o also swept in stale test objects left by other runners (e.g.
# test_agent2_*_ubsan.o), which define duplicate symbols and silently override
# hardened wrappers with older versions.
rm -f "$OUT/libcplus_hardened.a"
# shellcheck disable=SC2086  # deliberate word splitting of object paths
ar rcs "$OUT/libcplus_hardened.a" $OBJECTS
echo "$OUT/libcplus_hardened.a"
