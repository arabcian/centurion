#!/bin/bash
# Usage: run.sh BUILD_DIR [PATCH]. BUILD_DIR is a cmake -G Ninja build of gui/ (-DCENTURION_BUILD_TESTS=ON) in which
# "ninja centurion-hometab-test" has finished. With PATCH, the patched copies of the sources are tested instead.
# Works in a temporary folder: no root, no hardware, nothing in the repository or the user's settings is written.
set -e
B=$(cd "$1" && pwd); PATCH=${2:+$(realpath "$2")}
Q=$(cd "$(dirname "$0")" && pwd); R=$(cd "$Q/../../.." && pwd); G=$R/gui/src
W=$(mktemp -d); export W; trap 'rm -rf "$W"' EXIT; mkdir -p "$W/gui/src" "$W/helpers"
cp "$Q/harness.cpp" "$W"; cp "$Q/fake-pkexec.py" "$W/pkexec"; chmod +x "$W/pkexec"
cp "$G"/scenes.cpp "$G"/scenestab.cpp "$G"/*.inc "$G"/scenepolicy.h "$W/gui/src"
[ -z "$PATCH" ] || (cd "$W" && patch -s -p1 < "$PATCH")
# Same source, with the pkexec, helper and platform-profile paths pointed at the fixture.
sed 's|QStringLiteral(CENTURION_HELPER_DIR "/") + relative|qEnvironmentVariable("AUD_HELP") + QLatin1Char(\x27/\x27) + relative|; s|{QStringLiteral("/usr/bin/pkexec"), QStringLiteral("/bin/pkexec")}|{qEnvironmentVariable("AUD_PKEXEC")}|' "$G/privileged.cpp" > "$W/gui/src/privileged.cpp"
sed 's|CLASS_DIR = QStringLiteral("/sys/class/platform-profile")|CLASS_DIR = qEnvironmentVariable("AUD_PP")|' "$G/platformprofile.cpp" > "$W/gui/src/platformprofile.cpp"
for n in legion-profile-helper tune-helper tune-profile-helper nvcurve-root-helper fwattr-helper legion-gpu-helper; do echo '#!/bin/sh' > "$W/helpers/$n"; chmod +x "$W/helpers/$n"; done
cd "$B"
F=$(ninja -t commands centurion-hometab-test | grep -- "-c .*tests/hometab_test.cpp" | tail -1 | sed -E 's/ -MD -MT [^ ]+ -MF [^ ]+//; s/ -o [^ ]+ -c [^ ]+.*//')
L=$(ninja -t commands centurion-hometab-test | tail -1 | sed -E "s#[^ ]*hometab_test.cpp.o#$W/harness.o#; s#-o centurion-hometab-test#-o $W/t#")
P=; eval "$F -fno-access-control -I$G -o $W/harness.o -c $W/harness.cpp" & P=$!
for f in scenes scenestab privileged platformprofile; do
    eval "$F -I$W/gui/src -I$G -o $W/$f.o -c $W/gui/src/$f.cpp" & P="$P $!"
    L=$(echo "$L" | sed -E "s#[^ ]*/src/$f.cpp.o#$W/$f.o#")
done
for p in $P; do wait "$p"; done
eval "$L"
one() {
    D=$W/run.$1; mkdir -p "$D"/{run/centurion,cfg,home}; chmod 700 "$D/run"; cd "$D"
    env AUD_DIR="$D" AUD_PP="$D/pp" AUD_HELP="$W/helpers" AUD_PKEXEC="$W/pkexec" XDG_RUNTIME_DIR="$D/run" XDG_CONFIG_HOME="$D/cfg" \
        XDG_STATE_HOME="$D/state" XDG_CACHE_HOME="$D/cache" XDG_DATA_HOME="$D/data" HOME="$D/home" QT_QPA_PLATFORM=offscreen \
        DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent timeout 75 "$W/t" "$1" > out 2>&1
    { echo "== $1 (exit $?)"; grep -A1 AUDIT out | grep -v -e '^--$' -e '^centurion:' -e QIODevice -e QStandardPaths | cut -c1-900; } > "$W/result.$1"
}
export -f one
T="lock lockmanual exit after cond gamehook amd policy restart pending rule pop refresh autosave layers names"
echo $T | xargs -n1 -P4 bash -c 'one "$0"'
for t in $T; do cat "$W/result.$t"; done
