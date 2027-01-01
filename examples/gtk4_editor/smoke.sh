#!/bin/sh
# Smoke test for the GTK4 + GtkSourceView proof of concept.
#
#   sh examples/gtk4_editor/smoke.sh [path-to-gtk4_editor] [output-dir]
#
# Drives every part of the app through the C+ API (window, menu bar, toolbar,
# explorer, editor, C+ language definition, output panel, save/open), writes a
# PNG screenshot and requires the GTK4_POC marker to report zero failures.
# Needs a reachable display server; on macOS that is the logged-in session.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 2
BIN=${1:-"$HERE/build/gtk4_editor"}
OUT=${2:-"$HERE/build"}
mkdir -p "$OUT" || exit 2
OUT=$(CDPATH= cd -- "$OUT" && pwd) || exit 2

if [ ! -x "$BIN" ]; then
    echo "GTK4_POC FAIL binary not found: $BIN" >&2
    exit 2
fi
# The run below changes into $HERE, so a relative binary path must be made
# absolute first.
BIN=$(CDPATH= cd -- "$(dirname -- "$BIN")" && pwd)/$(basename -- "$BIN") || exit 2

saved="$OUT/cplus_smoke_saved.cp"
shot="$OUT/cplus_smoke_editor.png"
probe="$OUT/explorer_probe"
rm -f "$saved" "$shot"
rm -rf "$probe"
mkdir -p "$probe/alpha/beta/gamma" || exit 2

if ! ( cd "$HERE" && "$BIN" --smoke "$HERE/lang-specs" "$HERE/main.cp" "$saved" "$shot" "$probe" ) \
        >"$OUT/smoke.log" 2>&1; then
    echo "GTK4_POC FAIL run failed; see $OUT/smoke.log" >&2
    tail -20 "$OUT/smoke.log" >&2
    exit 1
fi

status=0
grep -q '^GTK4_POC 0$' "$OUT/smoke.log" || { echo "GTK4_POC FAIL marker" >&2; status=1; }
grep -q '^language loaded=1 id=cplus$' "$OUT/smoke.log" || { echo "GTK4_POC FAIL language" >&2; status=1; }
[ -s "$saved" ] || { echo "GTK4_POC FAIL save" >&2; status=1; }
cmp -s "$HERE/main.cp" "$saved" || { echo "GTK4_POC FAIL save roundtrip" >&2; status=1; }
[ -s "$shot" ] || { echo "GTK4_POC FAIL screenshot" >&2; status=1; }
grep -q '^explorer scanned=2$' "$OUT/smoke.log" || { echo "GTK4_POC FAIL explorer scan" >&2; status=1; }
rm -rf "$probe"

grep -E '^(part|language|opened|explorer|screenshot|GTK4_POC)' "$OUT/smoke.log"
if [ "$status" -eq 0 ]; then
    echo "GTK4_POC PASS"
else
    echo "GTK4_POC FAIL"
fi
exit "$status"
