#!/bin/bash
# Builds and runs harness.cpp in a temporary folder. Needs: g++, qt6-base-dev, qt6-svg-dev. ~1 minute.
set -e
Q=$(cd "$(dirname "$0")" && pwd); G=$(cd "$Q/../../../gui/src" && pwd); export G
W=$(mktemp -d); export W; trap 'rm -rf "$W"' EXIT; FX=$W/fx; cd "$W"; mkdir obj
MOC=$(command -v moc6 || echo /usr/lib/qt6/libexec/moc)
# Same source, with the sysfs / procfs / run paths pointed at the fixture.
sed -e "s#/sys/kernel/ryzen_smu_drv#$FX/smu#g; s#/sys/devices/system/cpu#$FX/cpu#g; s#/run/centurion#$FX/run#g; s#\"/proc/cpuinfo\"#\"$FX/cpuinfo\"#g; s#/sys/class/hwmon#$FX/hwmon#g; s#/sys/bus/platform#$FX/platform#g" "$G/ryzentab.cpp" > ryzentab.cpp
cp "$Q/harness.cpp" "$Q/stubs.cpp" .
for h in ryzentab ryzenadvanced trialbar smutelemetrytab unlock livetiles operationevents platformprofile theme mainwindow cosearchdialog consolelog; do "$MOC" -DQT_NO_KEYWORDS "$G/$h.h" -o moc_$h.cpp -p "$G"; done
for f in ryzenadvanced livetiles trialbar theme platformprofile sysinfo smutelemetrytab smulayout cpustress consolelog; do ln -s "$G/$f.cpp" .; done
echo "-std=c++20 -O0 -fPIC -DQT_NO_KEYWORDS -DCENTURION_HELPER_DIR=\\\"/opt/fake\\\" -DCENTURION_VERSION=\\\"0\\\" -DFX=\\\"$FX\\\" -DOUTD=\\\"$W\\\" -I$G $(pkg-config --cflags Qt6Widgets Qt6Network Qt6DBus Qt6Svg)" > flags
ls *.cpp | xargs -P"$(nproc)" -I{} sh -c 'g++ @flags -c {} -o obj/{}.o'
g++ obj/*.o -o t $(pkg-config --libs Qt6Widgets Qt6Network Qt6DBus Qt6Svg) -Wl,--unresolved-symbols=ignore-all
fixture() {  # 2 x 8 cores, SMT, V-Cache on CCD0
    rm -rf "$FX"; mkdir -p "$FX"/{cpu,run,smu,hwmon,platform,rt,cfg,data}; chmod 700 "$FX/rt"; echo 23 > "$FX/smu/codename"
    echo 0-31 | tee "$FX/cpu/online" > "$FX/cpu/present"; echo '{"state":"reset"}' > "$FX/run/co-state.json"
    for i in $(seq 0 31); do c=$((i%16)); d=$((c/8)); p=$FX/cpu/cpu$i; mkdir -p "$p"/{cache/index3,topology,acpi_cppc}
        echo 3 > "$p/cache/index3/level"; echo $d > "$p/cache/index3/id"
        if [ $d = 0 ]; then echo 98304K > "$p/cache/index3/size"; echo 0-7,16-23 > "$p/cache/index3/shared_cpu_list"
        else echo 32768K > "$p/cache/index3/size"; echo 8-15,24-31 > "$p/cache/index3/shared_cpu_list"; fi
        echo $c > "$p/topology/core_id"; echo $c,$((c+16)) > "$p/topology/core_cpus_list"; echo $((200-c)) > "$p/acpi_cppc/highest_perf"
        printf 'processor\t: %d\ncpu family\t: 26\nmodel\t\t: 68\ncpu MHz\t\t: %d\n\n' $i $((3000+c)) >> "$FX/cpuinfo"; done
}
export XDG_RUNTIME_DIR=$FX/rt XDG_CONFIG_HOME=$FX/cfg XDG_DATA_HOME=$FX/data QT_QPA_PLATFORM=offscreen
RC=0; go() { echo "== ${1:-main}"; timeout 60 ./t "$@" > out 2>&1 || RC=1; grep -v propagateSizeHints out || true; }
fixture; go
fixture; echo 0-15 > "$FX/cpu/online"; for i in $(seq 16 31); do rm -r "$FX/cpu/cpu$i"/{cache,topology}; echo $((i-16)) > "$FX/cpu/cpu$((i-16))/topology/core_cpus_list"; done; go smtoff
fixture; mkdir "$FX/run/tune"; echo '{"cpus":[8,9,10,11,12,13,14,15,24,25,26,27,28,29,30,31]}' > "$FX/run/tune/ccd-park.json"; echo 0-7,16-23 > "$FX/cpu/online"; go parked
fixture; sed -i 's/^model.*/model\t\t: 112/' "$FX/cpuinfo"; go strix
fixture; for i in 2 5 18 21; do rm -r "$FX/cpu/cpu$i"; done   # CCD0 without physical cores 2 and 5
echo 0-1,3-4,6-17,19-20,22-31 | tee "$FX/cpu/online" > "$FX/cpu/present"
for i in 0 1 3 4 6 7 16 17 19 20 22 23; do echo 0-1,3-4,6-7,16-17,19-20,22-23 > "$FX/cpu/cpu$i/cache/index3/shared_cpu_list"; done; go harv
fixture; for i in 6 7 22 23; do rm -r "$FX/cpu/cpu$i"; done   # two cores fused off, Linux numbers the rest 0..5
echo 0-5,8-21,24-31 | tee "$FX/cpu/online" > "$FX/cpu/present"
for i in 0 1 2 3 4 5 16 17 18 19 20 21; do echo 0-5,16-21 > "$FX/cpu/cpu$i/cache/index3/shared_cpu_list"; done; go fused
if [ -n "$SHOTS" ]; then fixture; go shot "$SHOTS"; fi  # SHOTS=<folder>: also save screenshots, in the language of QM=<.qm file>
exit $RC
