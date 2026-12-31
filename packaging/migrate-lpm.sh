# shellcheck shell=bash
# ── Migration: Legion Power Manager (lpm-*) → Centurion ──────────────────────
# Sourced by install.sh on every real install; does nothing once no old path is left.
OLD=legion-power-manager
OLD_SVCS=(lpm-tune lpm-intel-uv lpm-intel-uv-daemon lpm-boot-guard lpm-netguard lpm-calibrate-boot)
# Move $1 → $2. Directories merge (files already at the new place win), files only move if the target is absent.
mig_move() {
    local src=$1 dst=$2
    [[ -e $src || -L $src ]] || return 0
    if [[ -d $src && ! -L $src ]]; then
        if [[ -e $dst ]]; then
            { cp -a --update=none "$src/." "$dst/" 2>/dev/null || cp -a -n "$src/." "$dst/"; } && rm -rf "$src"
        else
            install -d "$(dirname "$dst")" && mv "$src" "$dst"
        fi
    elif [[ -e $dst ]]; then
        rm -f "$src"
    else
        mv "$src" "$dst"
    fi
    echo "  migrated $src → $dst"
}
migrate_legacy() {
    local found=0 p s rl u home user
    for p in /etc/$OLD /var/lib/$OLD /var/log/$OLD /var/cache/$OLD /usr/libexec/$OLD /etc/init.d/lpm-tune \
             /etc/modprobe.d/nvidia-lpm.conf /etc/modprobe.d/zz-$OLD-nvidia.conf "$UNITDIR/lpm-tune.service"; do
        [[ -e $p ]] && found=1
    done
    for home in /root /home/*; do [[ -d $home/.config/$OLD || -d $home/.local/state/$OLD ]] && found=1; done
    (( found )) || return 0
    echo "Migrating the Legion Power Manager install to Centurion…"

    # 1. Services: remember where each old one was enabled, stop it, enable the new one the same way.
    declare -A RL=() SD=()
    for s in "${OLD_SVCS[@]}"; do
        if [[ -d /run/systemd/system ]]; then
            systemctl is-enabled -q "$s.service" 2>/dev/null && SD[$s]=1
            systemctl disable --now "$s.service" 2>/dev/null || true
        elif command -v rc-update >/dev/null; then
            for rl in /etc/runlevels/*/; do
                [[ -e $rl$s ]] && RL[$s]+="$(basename "$rl") "
            done
            rc-service "$s" --ifstarted stop 2>/dev/null || true
            for rl in ${RL[$s]:-}; do rc-update del "$s" "$rl" >/dev/null 2>&1 || true; done
        fi
        rm -f "/etc/init.d/$s" "$UNITDIR/$s.service" "/etc/systemd/system/$s.service"
    done
    command -v nft >/dev/null && nft delete table inet lpm_netguard 2>/dev/null || true
    rmdir /sys/fs/cgroup/lpm-game 2>/dev/null || true

    # 2. System state, config, logs.
    mig_move /etc/$OLD /etc/centurion
    mig_move /var/lib/$OLD /var/lib/centurion
    mig_move /var/log/$OLD /var/log/centurion
    mig_move /var/cache/$OLD /var/cache/centurion
    mig_move /run/$OLD /run/centurion
    mig_move /etc/modprobe.d/nvidia-lpm.conf /etc/modprobe.d/nvidia-centurion.conf
    mig_move /etc/modprobe.d/zz-$OLD-nvidia.conf /etc/modprobe.d/zz-centurion-nvidia.conf
    mig_move /etc/NetworkManager/conf.d/90-$OLD-wifi-powersave.conf /etc/NetworkManager/conf.d/90-centurion-wifi-powersave.conf

    # 3. Old binaries, helpers and integration files.
    rm -rf "/usr/libexec/$OLD" "$PREFIX/libexec/$OLD" "/usr/share/doc/$OLD"
    rm -f "$PREFIX/bin/$OLD" "$PREFIX"/bin/lpm-{gamemode,intel-uv,autotune,calibrate,netguard}
    rm -f "$PREFIX/share/applications/$OLD.desktop" "/etc/xdg/autostart/$OLD.desktop" \
          "$PREFIX/share/icons/hicolor/scalable/apps/$OLD.svg"
    rm -f "$PREFIX/share/polkit-1/actions/com.$OLD.policy" "/etc/polkit-1/rules.d/49-$OLD.rules"
    rm -f "$UDEVDIR/70-$OLD-lighting.rules" /etc/udev/rules.d/70-$OLD-lighting.rules
    [[ -n ${ELOGIND_SLEEP:-} ]] && rm -f "$ELOGIND_SLEEP/50-lpm-intel-uv"

    # 4. Per-user data, plus game-launch hooks that call the old binary. Runs as the owner of the
    #    home: run as root, a symlink planted by that user (~/.config/centurion -> /etc, a Steam
    #    userdata link) turned the cp -a / mv / sed -i below into root writes anywhere on the system.
    mig_user() {
        local home=$1 OLD=$2 user u
        user=$(id -un)
        mig_move "$home/.config/$OLD" "$home/.config/centurion"
        mig_move "$home/.cache/$OLD" "$home/.cache/centurion"
        mig_move "$home/.local/state/$OLD" "$home/.local/state/centurion"
        mig_move "$home/Backups/$OLD" "$home/Backups/centurion"
        mig_move "$home/.config/plasma-workspace/env/$OLD-igpu.sh" "$home/.config/plasma-workspace/env/centurion-igpu.sh"
        rm -f "$home/.config/autostart/$OLD.desktop" "$home/.config/autostart/$OLD-autostart.desktop"
        # Lutris (per-game + global system options) and Steam launch options.
        while IFS= read -r -d '' u; do
            grep -q 'lpm-gamemode' "$u" || continue
            cp -p "$u" "$u.pre-centurion" && sed -i 's/lpm-gamemode/centurion-gamemode/g' "$u" && echo "  updated hook in $u"
        done < <(find "$home/.config/lutris" "$home/.local/share/lutris" -name '*.yml' -print0 2>/dev/null)
        if pgrep -u "$user" -x steam >/dev/null 2>&1; then
            grep -rlq 'lpm-gamemode' "$home/.steam/steam/userdata" "$home/.local/share/Steam/userdata" 2>/dev/null &&
                echo "  !! Steam is running — close it and re-run the installer to update launch options (lpm-gamemode → centurion-gamemode)"
        else
            while IFS= read -r -d '' u; do
                grep -q 'lpm-gamemode' "$u" || continue
                cp -p "$u" "$u.pre-centurion" && sed -i 's/lpm-gamemode/centurion-gamemode/g' "$u" && echo "  updated launch options in $u"
            done < <(find -L "$home/.local/share/Steam/userdata" "$home/.steam/steam/userdata" -name localconfig.vdf -print0 2>/dev/null | sort -zu)
        fi
    }
    for home in /root /home/*; do
        [[ -d $home && ! -L $home ]] || continue
        user=$(stat -c %U "$home")
        if [[ $user == root ]]; then
            [[ $home == /root ]] && mig_user "$home" "$OLD"
        elif [[ $user != UNKNOWN ]]; then
            runuser -u "$user" -- bash -c "$(declare -f mig_move mig_user); mig_user \"\$1\" \"\$2\"" bash "$home" "$OLD" ||
                echo "  !! could not migrate $home as $user (runuser)" >&2
            # Leave ownership from older migrations alone. Root must not traverse
            # paths under a home directory whose parent entries the user can replace.
        fi
    done

    # 5. Re-enable the new services exactly where the old ones were.
    for s in "${!SD[@]}"; do
        systemctl daemon-reload 2>/dev/null || true
        systemctl enable "centurion-${s#lpm-}.service" && echo "  enabled centurion-${s#lpm-}.service"
    done
    for s in "${!RL[@]}"; do
        for rl in ${RL[$s]}; do
            rc-update add "centurion-${s#lpm-}" "$rl" >/dev/null && echo "  rc-update add centurion-${s#lpm-} $rl"
        done
    done
    echo "Migration done. Restart (or re-login) so the services and the tray app run under the new names."
}
