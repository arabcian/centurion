#!/usr/bin/env bash
# Runs a command as if this computer were another laptop, so that a test which reads the real machine fails here before it
# fails for a user of that laptop. The DMI fields, processor, power profiles, firmware limits, sensors, battery and drives
# are made up, and TLP is set up in /etc. Only the command sees them: it has a mount namespace of its own.
#   sudo scripts/as-laptop.sh 16irx8 ctest --test-dir build
#   CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_RUNNER="sudo $PWD/scripts/as-laptop.sh 16afr10h" cargo test -p centurion-helpers
# The command runs as the user who called sudo. A new laptop is one more entry in the list below.
set -euo pipefail
if (($# < 2)); then sed -n '2,7s/^# \{0,1\}//p' "$0" >&2; exit 2; fi
if ((EUID != 0)); then echo "needs root for the mount namespace: sudo $0 $*" >&2; exit 2; fi
if [[ -z ${CENTURION_AS_LAPTOP:-} ]]; then CENTURION_AS_LAPTOP=1 exec unshare --mount --propagation private "$BASH" "$0" "$@"; fi

case "$1" in
  16irx8)
    dmi=(82WK "Legion Pro 5 16IRX8" KWCN47WW) cpu=(GenuineIntel "13th Gen Intel(R) Core(TM) i7-13700HX") threads=24 sensor=coretemp
    profiles="low-power balanced balanced-performance performance custom" ;;
  16afr10h)
    dmi=(83RU "Legion Pro 7 16AFR10H" SMCN19WW) cpu=(AuthenticAMD "AMD Ryzen 9 9955HX3D 16-Core Processor") threads=32 sensor=k10temp
    profiles="low-power balanced performance max-power custom" ;;
  *) echo "unknown laptop: $1" >&2; exit 2 ;;
esac
shift

put() { mkdir -p "$(dirname "$1")"; printf '%s\n' "$2" >"$1"; }  # put FILE VALUE
for d in /sys/class /sys/bus; do mount -t tmpfs tmpfs $d; done
cd /sys/class
for f in product_name=0 product_version=1 product_family=1 bios_version=2; do put "dmi/id/${f%=*}" "${dmi[${f#*=}]}"; done
for f in sys_vendor board_vendor bios_vendor; do put "dmi/id/$f" LENOVO; done
put platform-profile/platform-profile-0/name lenovo-wmi-gamezone
put platform-profile/platform-profile-0/choices "$profiles"
put platform-profile/platform-profile-0/profile balanced
for f in ppt_pl1_spl=80 ppt_pl2_sppt=110 ppt_pl3_fppt=140; do
  a=firmware-attributes/lenovo-wmi-other-0/attributes/${f%=*}
  put "$a/current_value" "${f#*=}"; put "$a/default_value" "${f#*=}"; put "$a/min_value" 15; put "$a/max_value" 175; put "$a/scalar_increment" 1
  put "$a/type" integer; put "$a/display_name" "${f%=*}"
done
put hwmon/hwmon0/name "$sensor"; put hwmon/hwmon0/temp1_input 48000; put hwmon/hwmon0/temp1_label Package
put hwmon/hwmon1/name lenovo_wmi_other
for n in 1 2 3; do put "hwmon/hwmon1/fan${n}_input" 2100; put "hwmon/hwmon1/fan${n}_target" 0; put "hwmon/hwmon1/fan${n}_max" 5000; done
for n in 2 3; do put "hwmon/hwmon$n/name" nvme; put "hwmon/hwmon$n/temp1_input" 39850; done
for n in 4 5; do put "hwmon/hwmon$n/name" spd5118; put "hwmon/hwmon$n/temp1_input" 41000; done
put power_supply/ADP0/type Mains; put power_supply/ADP0/online 1
for f in type=Battery status=Full capacity=79 present=1 cycle_count=120 energy_full=74000000 energy_full_design=80000000 energy_now=58000000 power_now=0 voltage_now=16200000; do
  put "power_supply/BAT0/${f%=*}" "${f#*=}"
done
put net/lo/ifindex 1
gpu() { local d="/sys/bus/pci/devices/$1"; put "$d/class" 0x030000; put "$d/vendor" "$2"; put "$d/device" "$3"; put "$d/power/runtime_status" active; }
gpu 0000:01:00.0 0x10de 0x2860
if [[ ${cpu[0]} == GenuineIntel ]]; then gpu 0000:00:02.0 0x8086 0x4688; fi
# Lenovo's firmware interfaces: GameZone, Other Method, fan curve.
for g in 887B54E3-DDDC-4B2C-8B88-68A26A8835D0 DC2A8805-3A8C-41BA-A6F7-092E0089CD3B 92549549-4BDE-4F06-AC04-CE8BF898DBAA; do mkdir -p "/sys/bus/wmi/devices/$g"; done

tmp=/sys/class/.as-laptop; mkdir -p "$tmp/upper" "$tmp/work"
for ((n = 0; n < threads; n++)); do
  printf 'processor\t: %s\nvendor_id\t: %s\nmodel name\t: %s\ncpu cores\t: %s\n\n' "$n" "${cpu[@]}" 16
done >"$tmp/cpuinfo"
mount --bind "$tmp/cpuinfo" /proc/cpuinfo
printf 'TLP_ENABLE=1\nPLATFORM_PROFILE_ON_AC=performance\nPLATFORM_PROFILE_ON_BAT=low-power\n' >"$tmp/upper/tlp.conf"
mount -t overlay overlay -o "lowerdir=/etc,upperdir=$tmp/upper,workdir=$tmp/work" /etc
cd "$OLDPWD"
uid="${SUDO_UID:-0}"
exec setpriv --reuid "$uid" --regid "${SUDO_GID:-0}" --init-groups env -u CENTURION_AS_LAPTOP HOME="$(getent passwd "$uid" | cut -d: -f6)" "$@"
