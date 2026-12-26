#!/bin/bash
# t7 finding R-F1 reproducer (POSIX): run as a NON-ROOT uid, e.g.
#   wsl -d Ubuntu-26.04 -- bash -c "setpriv --reuid=65534 --regid=65534 --clear-groups bash /mnt/s/jadeer/tests/runtime_foundations/t7/repro/repro_walk_boundary_posix.sh"
# Uses the t6 POSIX build (build/t6-runtime-foundations/posix/{jadeer,candidate.jbc}).
cd /mnt/s/jadeer
P=build/t6-runtime-foundations/posix
export JADEER_STAGE1=/mnt/s/jadeer/$P/candidate.jbc
export TMPDIR=/tmp
HERE=/mnt/s/jadeer/tests/runtime_foundations/t7/repro
echo "whoami=$(whoami) uid=$(id -u)"
R=/tmp/t7_walkroot_u_$$
mkdir -p $R/a/sub $R/b
echo x > $R/f.txt; echo x > $R/a/x; echo x > $R/a/sub/deep.txt; echo y > $R/b/y
chmod 000 $R/b
export T7_ROOT=$R
for d in 0 1 2 -1; do
  export T7_DEPTH=$d
  echo "=== walk(<root with chmod-000 subdir b>, $d) [POSIX non-root] ==="
  (cd /tmp && /mnt/s/jadeer/$P/jadeer run $HERE/t7_walk.jde 2>&1 | head -3; echo "exit=${PIPESTATUS[0]}")
done
chmod 755 $R/b; rm -rf $R
echo "=== walk(/, 1) [POSIX non-root] ==="
(cd /tmp && /mnt/s/jadeer/$P/jadeer run $HERE/t7_walk_root.jde 2>&1 | head -4; echo "exit=${PIPESTATUS[0]}")
ls -ld /root
