#!/bin/bash
# Runtime Foundations t10 — POSIX language-fixture gate for the fs.walk
# max_depth boundary (t7 R-F1), the POSIX counterpart of the Windows ACL
# block in check_path_fs.ps1.  A directory at depth == max_depth is emitted
# but must NOT be listed (contract 5.9), so making it un-listable with
# chmod 000 must not fail walk(root, max_depth); max_depth+1 is HostIO.
#
# Usage (repository root; absolute paths or paths relative to it):
#   bash compiler/fixtures/runtime_foundations/check_path_fs_posix.sh \
#       <jadeer> <candidate.jbc>
# Must run as a non-root user (chmod 000 is bypassed by root).  When started
# as root with setpriv available, the script re-executes itself as uid 65534.
set -u

SELF="$(cd "$(dirname "$0")" && pwd)/$(basename "$0")"
if [ "$(id -u)" = "0" ]; then
    if command -v setpriv >/dev/null 2>&1; then
        exec setpriv --reuid=65534 --regid=65534 --clear-groups bash "$SELF" "$@"
    fi
    echo "check_path_fs_posix: SKIP (root; run as a non-root user)" >&2
    exit 0
fi

JADEER=${1:-runtime-native/out/build/posix-t3/jadeer}
STAGE1=${2:-}
if [ -z "$STAGE1" ]; then
    echo "usage: bash check_path_fs_posix.sh <jadeer> <candidate.jbc>" >&2
    exit 2
fi
case "$JADEER" in /*) ;; *) JADEER="$(pwd)/$JADEER" ;; esac
case "$STAGE1" in /*) ;; *) STAGE1="$(pwd)/$STAGE1" ;; esac
if [ ! -x "$JADEER" ] || [ ! -f "$STAGE1" ]; then
    echo "check_path_fs_posix: missing jadeer or candidate: $JADEER / $STAGE1" >&2
    exit 2
fi
HERE="$(cd "$(dirname "$0")" && pwd)"
FX="$HERE/path_fs/fs_walk_boundary.jde"
W=$(mktemp -d "${TMPDIR:-/tmp}/jadeer_rtf_walk_boundary.XXXXXX") || exit 2
cleanup() { chmod -R u+rwx "$W" 2>/dev/null; rm -rf "$W"; }
trap cleanup EXIT
R="$W/root"
mkdir -p "$R/a/sub" "$R/b"
printf 'x\n' > "$R/f.txt"
printf 'x\n' > "$R/a/x"
printf 'x\n' > "$R/a/sub/deep.txt"
printf 'x\n' > "$R/b/y"
chmod 000 "$R/b"
export JADEER_STAGE1="$STAGE1"
export JADEER_RTF_WALK_ROOT="$R"
PASS=0
FAIL=0
run_case() {
    local depth="$1" want_exit="$2" want_out="$3" want_err="$4"
    local out err code outText first
    export JADEER_RTF_WALK_DEPTH="$depth"
    out="$W/out_$depth"
    err="$W/err_$depth"
    ( cd "$W" && "$JADEER" run "$FX" >"$out" 2>"$err" )
    code=$?
    outText=$(tr -d '\r' < "$out")
    first=$(head -n 1 "$err" | tr -d '\r')
    if [ "$code" = "$want_exit" ] && [ "$outText" = "$want_out" ] && [ "$first" = "$want_err" ]; then
        PASS=$((PASS + 1))
        echo "[PASS] walk-boundary depth $depth (exit $code)"
    else
        FAIL=$((FAIL + 1))
        echo "[FAIL] walk-boundary depth $depth: exit=$code out=[$outText] err=[$first] (want exit=$want_exit out=[$want_out] err=[$want_err])"
    fi
}
run_case 0 0 '[]' ''
run_case 1 0 '["a","b","f.txt"]' ''
run_case 2 1 '' 'Uncaught HostIO: fs.walk: io'
run_case -1 1 '' 'Uncaught HostIO: fs.walk: io'

echo
if [ "$FAIL" -eq 0 ]; then
    echo "rtf_path_fs_posix: PASS ($PASS checks)"
    exit 0
fi
echo "rtf_path_fs_posix: FAIL ($FAIL failed, $PASS passed)"
exit 1
