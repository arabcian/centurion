#!/bin/bash
# sudo bash uninstall.sh [--purge [options of packaging/centurion-purge]]
# --purge also deletes stored data: it asks about each group, or takes --delete LIST / --keep LIST / --yes.
set -euo pipefail
[[ $EUID -eq 0 ]] || { echo "run as root" >&2; exit 1; }
PREFIX=${PREFIX:-/usr}
UNITDIR=${UNITDIR:-$PREFIX/lib/systemd/system}
purge=
if [[ ${1:-} == --purge ]]; then
    shift
    purge=$(dirname "$0")/packaging/centurion-purge
    bash "$purge" --list "$@" >/dev/null  # a wrong option stops here, before anything is removed
elif (( $# )); then
    echo "usage: uninstall.sh [--purge [--delete LIST] [--keep LIST] [--yes]]" >&2; exit 2
fi
# What install.sh puts in place (packaging/install-files.sh and the GUI's install rules), and files of older versions.
services=(nvcurve-autoload centurion-tune centurion-intel-uv centurion-intel-uv-daemon centurion-boot-guard centurion-netguard centurion-calibrate-boot)
bins=(centurion centurion-health-collector nvcurve centurion-gamemode centurion-intel-uv centurion-autotune centurion-calibrate centurion-netguard
      centurion-display centurion-export centurion-cooltest centurion-gpustress centurion-cpustress centurion-safe-mode centurion-purge centurion-collect)
udevdir=${UDEVDIR:-$PREFIX/lib/udev/rules.d}
files=(
    "${bins[@]/#/$PREFIX/bin/}"
    "${services[@]/#//etc/init.d/}"
    {/lib64,/usr/lib64,/lib,/usr/lib}/elogind/system-sleep/{40-centurion-sleep-log,50-centurion-intel-uv,60-centurion-amdgpu}
    {/usr/lib,/lib}/systemd/system-sleep/{centurion-sleep-log,centurion-amdgpu}
    "$udevdir/70-centurion-lighting.rules" "$udevdir/90-centurion-dgpu.rules"
    "$PREFIX/share/polkit-1/actions/com.centurion.policy" /etc/polkit-1/rules.d/49-centurion.rules
    /etc/logrotate.d/centurion
    "$PREFIX/share/applications/centurion.desktop"
    "$PREFIX/share/icons/hicolor/scalable/apps/centurion.svg"
    "$PREFIX/share/metainfo/io.github.arabcian.centurion.metainfo.xml"
    /etc/xdg/autostart/centurion.desktop /etc/xdg/autostart/centurion-health-collector.desktop
)
for s in "${services[@]}"; do
    files+=("$UNITDIR/$s.service")
    # The two daemons are stopped too; the others have nothing running.
    case $s in centurion-netguard | centurion-intel-uv-daemon) stop=(--now) ;; *) stop=() ;; esac
    if [[ -d /run/systemd/system ]]; then
        systemctl disable "${stop[@]}" "$s.service" 2>/dev/null || true
    else
        if (( ${#stop[@]} )); then rc-service "$s" stop 2>/dev/null || true; fi
        # -a: every runlevel, wherever the service was added.
        rc-update -a del "$s" 2>/dev/null || true
    fi
done
if [[ -n $purge ]]; then
    # Still running until the next boot otherwise, and it writes its history at the end.
    if [[ -d /run/systemd/system ]]; then systemctl stop centurion-boot-guard.service 2>/dev/null || true
    else rc-service centurion-boot-guard stop 2>/dev/null || true; fi
fi
# Put every tuned value back before the helper disappears.
if [[ -x "$PREFIX/libexec/centurion/tune-helper" ]]; then
    th="$PREFIX/libexec/centurion/tune-helper"
    if [[ ! -L $th && $(stat -c '%u' "$th") == 0 && $(( 0$(stat -c '%a' "$th") & 022 )) == 0 ]]; then
        printf '%s' '{"op":"restore"}' | "$th" >/dev/null || echo "warning: tune restore failed; some knobs may stay changed until reboot" >&2
        # Health > Misc settings have a record of their own.
        if [[ -e /var/lib/centurion/testing-changes.json ]]; then
            printf '%s' '{"op":"testing_restore","all":true}' | "$th" >/dev/null || echo "warning: Misc restore failed; some settings may stay changed until reboot" >&2
        fi
    else
        echo "warning: $th is not root-owned/safe — skipping restore" >&2
    fi
fi
rm -rf "$PREFIX/libexec/centurion"
rm -f "${files[@]}"
command -v udevadm >/dev/null && udevadm control --reload 2>/dev/null || true
# Boot-guard state goes; the BIOS memory-timing backups (AodSetupRpl-*) stay:
# they are the only copy of the variable from before an edit.
rm -f /var/lib/centurion/boot-guard.json /var/lib/centurion/boot-guard.json.tmp \
      /var/lib/centurion/gpu-mode-pending.json /var/lib/centurion/gpu-mode-pending.json.tmp \
      /var/lib/centurion/fit-store.json
rm -rf /var/cache/centurion   # probed values only, rebuilt on demand
# Wi-Fi power-save drop-in written by the tuning (the restore above normally removes it).
if [[ -f /etc/NetworkManager/conf.d/90-centurion-wifi-powersave.conf ]]; then
    rm -f /etc/NetworkManager/conf.d/90-centurion-wifi-powersave.conf
    echo "removed the NetworkManager Wi-Fi power-save drop-in (restart NetworkManager to apply)"
fi
rmdir /var/lib/centurion 2>/dev/null || true
[[ -d /run/systemd/system ]] && systemctl daemon-reload 2>/dev/null || true
[[ -L /run/centurion ]] && rm -f /run/centurion || rm -rf /run/centurion
if [[ -n $purge ]]; then
    bash "$purge" "$@" || echo "warning: the stored data was not (fully) deleted; run: sudo bash $purge" >&2
fi
# Everything that is left on purpose, with what it is, so nothing stays behind unnoticed.
echo "Removed. Left in place (to choose what to delete: sudo bash packaging/centurion-purge):"
left() { [[ -e $1 ]] && printf '  %-34s %s\n' "$1" "$2"; return 0; }
left /etc/nvcurve                  "NVIDIA curve profiles and the default-profile setting"
left /etc/centurion     "boot presets, approved Optimizations presets, network guard rules"
left /var/lib/centurion "BIOS memory-timing backups (AodSetupRpl-*), calibration signature, boot defaults, boot and tuning history, kernel logs of crashes (pstore), data used per program and day (traffic.json), settings backups"
left /var/log/centurion "writes.log, network guard and connection logs"
# NVIDIA module options stay: dropping them under a loaded driver (VRAM preservation for suspend)
# would only change the behaviour at the next module load, unnoticed.
left /etc/modprobe.d/zz-centurion-nvidia.conf "NVIDIA module options set from the NVIDIA tab (applies at module load)"
left /etc/modprobe.d/nvidia-centurion.conf    "NVIDIA module options migrated from Legion Power Manager"
for b in /backup-*.tar.*; do left "$b" "system backup made from Health > Backup (others may be where you saved them)"; done
echo "  per user: ~/.config/centurion, ~/.config/ryzen-curve-optimizer (scenes, presets, profiles)"
echo "            ~/.local/state/centurion (Health and kernel-log history, which game was played when, frame times)"
echo "            ~/.local/share/centurion (process samples, incident notes, diagnostic records), ~/.cache/centurion"
