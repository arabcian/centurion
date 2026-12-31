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
if [[ -d /run/systemd/system ]]; then
    systemctl disable nvcurve-autoload.service centurion-tune.service centurion-intel-uv.service centurion-boot-guard.service 2>/dev/null || true
    systemctl disable --now centurion-netguard.service 2>/dev/null || true
    systemctl disable --now centurion-intel-uv-daemon.service 2>/dev/null || true
    systemctl disable centurion-calibrate-boot.service 2>/dev/null || true
else
    # -a: every runlevel, wherever the service was added.
    rc-update -a del nvcurve-autoload 2>/dev/null || true
    rc-update -a del centurion-tune 2>/dev/null || true
    rc-update -a del centurion-intel-uv 2>/dev/null || true
    rc-service centurion-intel-uv-daemon stop 2>/dev/null || true
    rc-update -a del centurion-intel-uv-daemon 2>/dev/null || true
    rc-update -a del centurion-boot-guard 2>/dev/null || true
    rc-service centurion-netguard stop 2>/dev/null || true
    rc-update -a del centurion-netguard 2>/dev/null || true
    rc-update -a del centurion-calibrate-boot 2>/dev/null || true
fi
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
rm -f {/lib64,/usr/lib64,/lib,/usr/lib}/elogind/system-sleep/60-centurion-amdgpu {/usr/lib,/lib}/systemd/system-sleep/centurion-amdgpu
rm -f {/lib64,/usr/lib64,/lib,/usr/lib}/elogind/system-sleep/40-centurion-sleep-log {/usr/lib,/lib}/systemd/system-sleep/centurion-sleep-log "$PREFIX/bin/centurion-display" "$PREFIX/bin/centurion-export"
rm -f "$PREFIX/bin/centurion-cooltest" "$PREFIX/bin/centurion-gpustress" "$PREFIX/bin/centurion-cpustress" "$PREFIX/bin/centurion-safe-mode" "$PREFIX/bin/centurion-purge" "$PREFIX/bin/centurion-collect" \
      /etc/logrotate.d/centurion "$PREFIX/share/metainfo/io.github.arabcian.centurion.metainfo.xml"
rm -f "$PREFIX/bin/centurion" "$PREFIX/bin/centurion-health-collector" "$PREFIX/bin/nvcurve" "$PREFIX/bin/centurion-gamemode" "$PREFIX/bin/centurion-intel-uv" "$PREFIX/bin/centurion-autotune" "$PREFIX/bin/centurion-calibrate" "$PREFIX/bin/centurion-netguard" /etc/init.d/centurion-netguard "$UNITDIR/centurion-netguard.service" /etc/init.d/centurion-calibrate-boot "$UNITDIR/centurion-calibrate-boot.service" \
      /etc/init.d/centurion-tune /etc/init.d/centurion-intel-uv /etc/init.d/centurion-intel-uv-daemon /etc/init.d/centurion-boot-guard {/lib64,/usr/lib64,/lib,/usr/lib}/elogind/system-sleep/50-centurion-intel-uv \
      "$PREFIX/share/applications/centurion.desktop" \
      "$PREFIX/share/icons/hicolor/scalable/apps/centurion.svg" \
      "$PREFIX/share/polkit-1/actions/com.centurion.policy" \
      /etc/xdg/autostart/centurion.desktop /etc/xdg/autostart/centurion-health-collector.desktop \
      /etc/polkit-1/rules.d/49-centurion.rules /etc/init.d/nvcurve-autoload
rm -f "${UDEVDIR:-$PREFIX/lib/udev/rules.d}/70-centurion-lighting.rules" "${UDEVDIR:-$PREFIX/lib/udev/rules.d}/90-centurion-dgpu.rules"
command -v udevadm >/dev/null && udevadm control --reload 2>/dev/null || true
rm -f "$UNITDIR/nvcurve-autoload.service" "$UNITDIR/centurion-tune.service" "$UNITDIR/centurion-intel-uv.service" "$UNITDIR/centurion-intel-uv-daemon.service" "$UNITDIR/centurion-boot-guard.service"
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
