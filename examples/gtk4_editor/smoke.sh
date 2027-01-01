#!/bin/sh
# Smoke test for the GTK4 + GtkSourceView proof of concept.
#
#   sh examples/gtk4_editor/smoke.sh [path-to-gtk4_editor] [output-dir] [language-dir]
#
# Drives every part of the app through the C+ API (window, menu bar, toolbar,
# explorer, editor, C+ language definition, output panel, save/open), writes a
# PNG screenshot and requires the GTK4_POC marker to report zero failures.
# Every path may be relative to the caller's directory or absolute; all of them
# are resolved before the script changes to the example source directory.
# Needs a reachable display server; on macOS that is the logged-in session.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 2

# Absolute path of a file, resolved against the caller's current directory
# (the file itself need not exist yet; its directory must).
resolve_file() {
    _parent=$(CDPATH= cd -- "$(dirname -- "$1")" 2>/dev/null && pwd) || return 1
    printf '%s/%s\n' "$_parent" "$(basename -- "$1")"
}

BIN_ARG=${1:-"$HERE/build/gtk4_editor"}
OUT_ARG=${2:-"$HERE/build"}
LANG_ARG=${3:-"$HERE/lang-specs"}

BIN=$(resolve_file "$BIN_ARG") || {
    echo "GTK4_POC FAIL binary directory not found: $BIN_ARG" >&2
    exit 2
}
if [ ! -x "$BIN" ] && [ -x "$BIN.exe" ]; then
    BIN="$BIN.exe"
fi
if [ ! -x "$BIN" ]; then
    echo "GTK4_POC FAIL binary not found: $BIN_ARG" >&2
    exit 2
fi

if [ ! -d "$LANG_ARG" ]; then
    echo "GTK4_POC FAIL language directory not found: $LANG_ARG" >&2
    exit 2
fi
LANG_DIR=$(CDPATH= cd -- "$LANG_ARG" && pwd) || exit 2

mkdir -p "$OUT_ARG" || exit 2
OUT=$(CDPATH= cd -- "$OUT_ARG" && pwd) || exit 2

saved="$OUT/cplus_smoke_saved.cp"
shot="$OUT/cplus_smoke_editor.png"
probe="$OUT/explorer_probe"
rm -f "$saved" "$shot"
rm -rf "$probe"
mkdir -p "$probe/alpha/beta/gamma" || exit 2

if ! ( cd "$HERE" && "$BIN" --smoke "$LANG_DIR" "$HERE/main.cp" "$saved" "$shot" "$probe" ) \
        >"$OUT/smoke.log" 2>&1; then
    echo "GTK4_POC FAIL run failed; see $OUT/smoke.log" >&2
    tail -20 "$OUT/smoke.log" >&2
    rm -rf "$probe"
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
