#!/bin/bash
# Centurion 2 — build and install (Rust helpers + Qt6 GUI).
#
#   sudo ./install.sh                  build + install to /usr
#   sudo ./install.sh --remove-legacy  also remove the old Python install
#   DESTDIR=/tmp/stage ./install.sh --no-build   stage only (packaging)
#
# Build optimizations (local build → tuned for this machine by default):
#   --no-native   portable binaries (no -march=native / -C target-cpu=native)
#   --no-lto      disable link-time optimization for the GUI (Rust always uses fat LTO)
#   --no-pgo      skip the profile-guided GUI build (default: instrumented build,
#                 offscreen training
#                 run over every tab, then the final build with the profile)
#   --no-harden   drop stack protector / FORTIFY=3 / CET / full RELRO / PIE on the GUI
#   (The root helpers are password-free for a wheel/sudo admin at the machine;
#    writing new values needs the Centurion window unlocked with the user's PIN.
#    Firmware-persistent writes, backups, configuration files, boot presets and setting the PIN always
#    ask for the password; netguard rules and runtime system actions use polkit's keep
#    window. There is no --security-level option.)
#   --clang       build the GUI with clang++ (+ lld when present) and link the Rust
#                 helpers with clang; same as ./install-clang.sh
#
# Layout:
#   /usr/bin/centurion                   GUI (Qt6)
#   /usr/bin/centurion-health-collector  HC23 / HC10 / HC34 sampler, XDG autostart in each desktop session (user rights)
#   /usr/bin/nvcurve                                nvcurve CLI (Rust)
#   /usr/bin/centurion-gamemode                           Lutris/Steam game-mode hook (runs as the user)
#   /usr/bin/centurion-netguard                           network guard daemon (IP blacklist, Wine/.exe guard, connection log)
#   /usr/libexec/centurion/*-helper      pkexec targets (root:root)
#   $PREFIX/lib/udev/rules.d/90-centurion-dgpu.rules       "Keep the dGPU awake" re-apply
#   /usr/share/polkit-1/actions/com.centurion.policy
#   /etc/polkit-1/rules.d/49-centurion.rules
#   /etc/init.d/nvcurve-autoload                    OpenRC boot-time GPU profile
#   /etc/init.d/centurion-tune                            OpenRC boot-time tuning preset
#   /etc/init.d/centurion-calibrate-boot                  OpenRC: calibration scheduled for the next boot
#   $PREFIX/lib/systemd/system/{nvcurve-autoload,centurion-tune}.service   systemd equivalents
# Both init flavours are installed; only the running init uses its files.
set -euo pipefail
cd "$(dirname "$0")"

PREFIX=${PREFIX:-/usr}
DESTDIR=${DESTDIR:-}
LIBEXEC="$PREFIX/libexec/centurion"
UNITDIR=${UNITDIR:-$PREFIX/lib/systemd/system}
BUILD=1 LEGACY=0 NATIVE=1 LTO=1 PGO=1 HARDEN=1 CLANG=0
for a in "$@"; do
    case "$a" in
        --no-build) BUILD=0 ;;
        --remove-legacy) LEGACY=1 ;;
        --no-native) NATIVE=0 ;;
        --no-lto) LTO=0 ;;
        --pgo) PGO=1 ;;
        --no-pgo) PGO=0 ;;
        --no-harden) HARDEN=0 ;;
        --clang) CLANG=1 ;;
        *) echo "unknown option: $a" >&2; exit 2 ;;
    esac
done
[[ -n "$DESTDIR" || $EUID -eq 0 ]] || { echo "run as root (or set DESTDIR)" >&2; exit 1; }

as_user() { if [[ $EUID -eq 0 && -n "${SUDO_USER:-}" ]]; then sudo -u "$SUDO_USER" "$@"; else "$@"; fi; }

onoff() { (( $1 )) && echo ON || echo OFF; }

if (( BUILD )); then
    # ── Toolchain ──
    cmake_cc=() LLD=0 PROFDATA=llvm-profdata
    if (( CLANG )); then
        # sudo's secure_path drops the user's PATH: on Gentoo clang lives only in
        # /usr/lib/llvm/<N>/bin, so look there too and use absolute paths.
        llvm_find() {  # llvm_find <tool>
            local p; p=$(command -v "$1" 2>/dev/null) && { echo "$p"; return; }
            p=$(compgen -G "/usr/lib/llvm/*/bin/$1" | sort -V | tail -1) && [[ -n $p ]] && { echo "$p"; return; }
            p=$(compgen -c "$1-" | grep -E "^$1-[0-9]+$" | sort -V | tail -1) && [[ -n $p ]] && command -v "$p"
        }
        CLANGXX=$(llvm_find clang++ || true); CLANGC=$(llvm_find clang || true)
        [[ -n $CLANGXX && -n $CLANGC ]] || { echo "!! --clang: clang/clang++ not found (PATH or /usr/lib/llvm/*/bin)" >&2; exit 1; }
        echo ">> clang: $CLANGXX"
        cmake_cc=(-DCMAKE_CXX_COMPILER="$CLANGXX")  # the GUI is CXX-only
        # lld handles clang's LTO objects without the LLVMgold plugin.
        if LLDBIN=$(llvm_find ld.lld) && [[ -n $LLDBIN ]]; then
            LLD=1; cmake_cc+=(-DCMAKE_EXE_LINKER_FLAGS="-fuse-ld=lld --ld-path=$LLDBIN")
        fi
        PROFDATA=$(llvm_find llvm-profdata || true)
        if [[ -z $PROFDATA ]] && (( PGO )); then echo "!! llvm-profdata not found — building without PGO" >&2; PGO=0; fi
        # Its profiling runtime is a package of its own on some distributions; without it the training build fails at the link.
        if (( PGO )); then
            probe=$(mktemp)
            "$CLANGXX" -x c++ -fprofile-generate ${LLDBIN:+--ld-path="$LLDBIN"} -o "$probe" - <<<'int main() {}' 2>/dev/null \
                || { echo "!! clang's profiling runtime (compiler-rt) not found — building without PGO" >&2; PGO=0; }
            rm -f "$probe"
        fi
    fi
    # A build dir configured with the other compiler cannot be reused.
    for d in gui/build gui/build-pgo; do
        c=$(grep -s '^CMAKE_CXX_COMPILER:' "$d/CMakeCache.txt" | cut -d= -f2 || true)
        [[ -z $c ]] && continue
        if { (( CLANG )) && [[ $c != *clang* ]]; } || { (( !CLANG )) && [[ $c == *clang* ]]; }; then rm -rf "$d"; fi
    done

    # ── Rust: fat LTO + codegen-units=1 + panic=abort come from Cargo.toml ──
    rustflags=${RUSTFLAGS:-}
    (( NATIVE )) && rustflags+=" -C target-cpu=native"
    if (( CLANG )); then
        rustflags+=" -C linker=$CLANGC"
        (( LLD )) && rustflags+=" -C link-arg=-fuse-ld=lld -C link-arg=--ld-path=$LLDBIN"
    fi
    as_user env RUSTFLAGS="$rustflags" cargo build --release --locked

    # ── GUI ──
    gui_cmake() {  # gui_cmake <builddir> <pgo-mode>
        as_user cmake -S gui -B "$1" "${cmake_cc[@]}" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" \
            -DCENTURION_HELPER_DIR="$LIBEXEC" -DCENTURION_LTO="$(onoff $LTO)" -DCENTURION_NATIVE="$(onoff $NATIVE)" \
            -DCENTURION_HARDEN="$(onoff $HARDEN)" -DCENTURION_PGO="$2" -DCENTURION_PGO_DIR="$PWD/gui/build-pgo/profile"
        as_user cmake --build "$1" -j"$(nproc)"
    }
    if (( PGO )); then
        rm -rf gui/build-pgo gui/build
        gui_cmake gui/build-pgo generate
        echo ">> PGO training run (offscreen, every tab)…"
        # Private runtime dir: the single-instance lock must not see a running GUI.
        # Private HOME/config too: the training run must not read (or write)
        # the user's real scenes, presets and guards. The GUI itself also keeps
        # every root helper and automatic scene off while CENTURION_PGO_TRAIN is set.
        rt=$(as_user mktemp -d)
        as_user mkdir -p "$rt/home" "$rt/run" && as_user chmod 700 "$rt/run"
        as_user env QT_QPA_PLATFORM=offscreen XDG_RUNTIME_DIR="$rt/run" HOME="$rt/home" \
            XDG_CONFIG_HOME="$rt/home/.config" XDG_CACHE_HOME="$rt/home/.cache" XDG_DATA_HOME="$rt/home/.local/share" \
            XDG_STATE_HOME="$rt/home/.local/state" CENTURION_PGO_TRAIN=5 timeout 180 gui/build-pgo/centurion >/dev/null 2>&1 || true
        rm -rf "$rt"
        prof=gui/build-pgo/profile
        if compgen -G "$prof/*.profraw" >/dev/null; then    # clang
            # An unreadable profile (killed run, llvm-profdata of another version) counts as none.
            as_user "$PROFDATA" merge -o "$prof/default.profdata" "$prof"/*.profraw || rm -rf "$prof"
        fi
        if [[ -z $(find "$prof" -type f 2>/dev/null | head -1) ]]; then
            echo "!! training produced no usable profile — building without PGO" >&2
            gui_cmake gui/build ""
        else
            gui_cmake gui/build use
        fi
    else
        gui_cmake gui/build ""
    fi
fi

# File layout: shared with the distribution packages.
. packaging/install-files.sh

if (( LEGACY )) && [[ -z "$DESTDIR" ]]; then
    # Old Python layout (and the step-1/2 drop-in binaries that replaced its .py helpers).
    rm -rf /usr/lib/legion-power-manager
    rm -f /usr/local/bin/nvcurve /etc/xdg/autostart/legion-power-manager-autostart.desktop
    rm -f /etc/polkit-1/localauthority/50-local.d/49-legion-power-manager.pkla
    echo "Removed the legacy Python install."
fi

# Legion Power Manager (lpm-*) → Centurion
if [[ -z "$DESTDIR" ]]; then
    . packaging/migrate-lpm.sh
    migrate_legacy
fi

if [[ -z "$DESTDIR" ]]; then
    command -v gtk-update-icon-cache >/dev/null && gtk-update-icon-cache -q "$PREFIX/share/icons/hicolor" || true
    echo
    echo "Installed. Optional boot services (each pulls in centurion-boot-guard, which pauses them"
    echo "after a boot that crashed right after applying them):"
    if [[ -d /run/systemd/system ]]; then
        systemctl daemon-reload || true
        echo "  systemctl enable centurion-boot-guard.service     # records clean shutdowns (login-scene guard)"
        echo "  systemctl enable nvcurve-autoload.service   # GPU V/F profile"
        echo "  systemctl enable centurion-tune.service           # Optimizations boot preset"
        echo "  systemctl enable --now centurion-netguard.service # network guard (Health → Network; needs nftables)"
        echo "  systemctl enable centurion-calibrate-boot.service # runs a calibration scheduled for the next boot (idle otherwise)"
        grep -q GenuineIntel /proc/cpuinfo && echo "  systemctl enable centurion-intel-uv.service       # Intel undervolt boot/resume profile (or centurion-intel-uv-daemon)"
    else
        echo "  rc-update add centurion-boot-guard boot        # records clean shutdowns (login-scene guard)"
        echo "  rc-update add nvcurve-autoload default   # GPU V/F profile"
        echo "  rc-update add centurion-tune boot              # Optimizations boot preset"
        echo "  rc-update add centurion-netguard default       # network guard (Health → Network; needs nftables)"
        echo "  rc-update add centurion-calibrate-boot default # runs a calibration scheduled for the next boot (idle otherwise)"
        grep -q GenuineIntel /proc/cpuinfo && echo "  rc-update add centurion-intel-uv boot          # Intel undervolt boot profile (or centurion-intel-uv-daemon default)"
    fi
    # Runtime dependencies: [ok] found, [--] missing (only the tab/row that needs it is disabled).
    echo
    echo "Runtime dependencies:"
    dep() { printf '  [%s] %-34s %s\n' "$( ( eval "$2" ) >/dev/null 2>&1 && echo ok || echo -- )" "$1" "$3"; }
    # grep -c reads all of ldconfig's output: grep -q exits on the first match, ldconfig then dies of
    # SIGPIPE and pipefail reports a library that is present as missing.
    lib() { ldconfig -p | grep -c "$1" >/dev/null; }
    kmod() { [[ -d /sys/module/$1 ]] || modinfo "$1" >/dev/null 2>&1; }
    kcfg() { local c; c=$( { zcat /proc/config.gz 2>/dev/null || cat "/boot/config-$(uname -r)" 2>/dev/null; } ); for o in "$@"; do grep -Eq "^CONFIG_$o=(y|m)" <<<"$c" || return 1; done; }
    dep "polkit (pkexec)"                  "command -v pkexec"                         "required — every root helper"
    dep "platform_profile"                 "[[ -e /sys/firmware/acpi/platform_profile ]]" "required — power profiles"
    dep "Qt6 Widgets/Network/Svg/DBus"     "lib libQt6Widgets.so.6 && lib libQt6Svg.so.6 && lib libQt6DBus.so.6" "required — GUI"
    dep "libxkbcommon"                     "lib libxkbcommon.so"     "keyboard layout in Lighting"
    dep "lenovo-wmi-gamezone"              "kmod lenovo_wmi_gamezone"                  "firmware limits, fans"
    dep "lenovo-wmi-other"                 "kmod lenovo_wmi_other"                     "firmware attributes"
    dep "ideapad_laptop"                   "kmod ideapad_laptop"                       "battery, device toggles"
    dep "acpi_call"                        "kmod acpi_call"                            "GPU limits, fan curve, GPU mode, EC temps"
    dep "NVIDIA proprietary driver (NVML)" "lib libnvidia-ml.so"     "NVIDIA tab"
    dep "amdgpu (ppfeaturemask 0x4000)"    "(( \$(cat /sys/module/amdgpu/parameters/ppfeaturemask 2>/dev/null || echo 0) & 0x4000 ))" "AMD GPU tab Overdrive"
    dep "ryzen_smu or writable PCI config" "kmod ryzen_smu || [[ -w /sys/bus/pci/devices/0000:00:00.0/config ]]" "Ryzen tab"
    dep "ryzen_smu"                        "kmod ryzen_smu"                            "optional — live memory timings"
    dep "zenpower / zenergy"               "kmod zenpower || kmod zenergy"             "optional — extra CPU sensors"
    dep "efivarfs"                         "[[ -d /sys/firmware/efi/efivars ]]"        "BIOS memory timings"
    dep "logind/elogind (uaccess)"         "command -v loginctl"                       "Lighting without password"
    dep "GNU tar"                          "tar --version | grep -q GNU"               "Backup → system image"
    dep "pigz (or gzip)"                   "command -v pigz || command -v gzip"        "Backup compression"
    dep "zstd / xz"                        "command -v zstd || command -v xz"          "optional — Backup compression"
    dep "nftables (nft)"                   "command -v nft"                            "Health → Network"
    dep "kernel netfilter/diag options"    "kcfg NETFILTER_NETLINK_QUEUE NF_TABLES NF_TABLES_INET NFT_QUEUE NF_CONNTRACK NFT_CT INET_DIAG INET_TCP_DIAG INET_UDP_DIAG INET_DIAG_DESTROY" "Health → Network"
    if [[ -x /usr/local/bin/lutris-game-tune-wrapper ]]; then
        echo
        echo "Note: lutris-game-tune is still installed (setuid wrapper). centurion-gamemode replaces it;"
        echo "switch the Lutris hooks (Optimizations → Game launch) before running its uninstall.sh."
    fi
fi
