#!/bin/bash
# Simulated Intel CPU for the real programs: builds the shim, the helpers and the page, then runs every check.
# Needs: gcc, g++, cargo, python3, qt6-base-dev, qt6-svg-dev. Nothing on the real machine is written: the simulated
# files are in ~/.cache/intelsim while it runs. Run it as root, as the helpers expect (a container is fine).
#   run.sh [test names]     SHOTS=<folder>: also save screenshots of the page     BIN=<folder>: use these helpers
set -e
Q=$(cd "$(dirname "$0")" && pwd); R=$(cd "$Q/../../.." && pwd); G=$R/gui/src
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
gcc -O1 -Wall -shared -fPIC "$Q/intelsim.c" -o "$W/intelsim.so" -ldl
if [ -z "$BIN" ]; then (cd "$R" && cargo build -q -p centurion-helpers); BIN=$R/target/debug; fi
export PYTHONDONTWRITEBYTECODE=1
RC=0
python3 "$Q/check.py" "$W/intelsim.so" "$BIN" "$@" || RC=1
[ $# -gt 0 ] && exit $RC
mkdir "$W/p"; cd "$W/p"; mkdir obj
MOC=$(command -v moc6 || echo /usr/lib/qt6/libexec/moc)
# The page reads two files itself: point them at the simulation.
sed -e "s#\"/etc/centurion/intel-uv-boot.json\"#\"$W/now/root/etc/centurion/intel-uv-boot.json\"#" "$G/inteltab.cpp" > inteltab.cpp
for f in trialbar unlock theme charts consolelog userhelper diagsources; do ln -s "$G/$f.cpp" .; done
ln -s "$Q/page.cpp" .
for h in inteltab trialbar unlock theme charts consolelog userhelper diagsources operationevents diagreportview; do
    "$MOC" -DQT_NO_KEYWORDS "$G/$h.h" -o moc_$h.cpp -p "$G" 2>/dev/null; done
echo "-std=c++20 -O0 -fPIC -DQT_NO_KEYWORDS -DCENTURION_HELPER_DIR=\\\"/opt/fake\\\" -DCENTURION_VERSION=\\\"0\\\" -I$G $(pkg-config --cflags Qt6Widgets Qt6Network Qt6DBus Qt6Svg)" > flags
ls *.cpp | xargs -P"$(nproc)" -I{} sh -c 'g++ @flags -c {} -o obj/{}.o'
g++ obj/*.o -o page $(pkg-config --libs Qt6Widgets Qt6Network Qt6DBus Qt6Svg) -ldl
python3 "$Q/page.py" "$W/intelsim.so" "$BIN" "$W/p/page" "$W/now" || RC=1
exit $RC
