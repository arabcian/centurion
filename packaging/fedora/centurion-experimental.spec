# Fedora / COPR. Source0 is the self-contained tarball from ./make-dist.sh (crates vendored:
# COPR builds offline). File layout: packaging/install-files.sh (same list as install.sh).
#
#   ./make-dist.sh && cp dist/centurion-experimental-%{version}.tar.xz ~/rpmbuild/SOURCES/
#   rpmbuild -ba packaging/fedora/centurion-experimental.spec      (or: copr-cli build … the SRPM)
#
# SELinux: the helpers in %{_libexecdir}/centurion get the default bin_t context, the same as
# other pkexec targets there; no policy module is needed.

# No debuginfo package, so no debug information for the helpers either: Fedora's default RUSTFLAGS generate it in full
# (and override the strip of Cargo.toml), only for rpm to strip it again.
%global debug_package %{nil}
%global rustflags_debuginfo 0
%global _vpath_srcdir gui
%global _vpath_builddir gui/build
%global units centurion-boot-guard.service nvcurve-autoload.service centurion-tune.service centurion-netguard.service centurion-intel-uv.service centurion-intel-uv-daemon.service centurion-calibrate-boot.service

Name:           centurion-experimental
Version:        2027.1.1
Release:        1%{?dist}
Summary:        Centurion with the new interface: power profile, firmware attribute and CPU/GPU curve tuning for Lenovo Legion laptops
License:        GPL-3.0-or-later AND (Apache-2.0 OR MIT) AND Unicode-3.0 AND OFL-1.1
URL:            https://github.com/arabcian/centurion
Source0:        %{name}-%{version}.tar.xz
ExclusiveArch:  x86_64

BuildRequires:  cargo >= 1.89
BuildRequires:  rust >= 1.89
BuildRequires:  cmake >= 3.19
BuildRequires:  gcc-c++
BuildRequires:  qt6-qtbase-devel
BuildRequires:  qt6-qtsvg-devel
BuildRequires:  qt6-qtmultimedia-devel
BuildRequires:  qt6-linguist
BuildRequires:  libxkbcommon-devel
BuildRequires:  wayland-devel
BuildRequires:  pkgconfig(libpipewire-0.3) >= 0.3.40
BuildRequires:  cmake(LayerShellQt) >= 6.6
BuildRequires:  systemd-rpm-macros
BuildRequires:  desktop-file-utils

# Same files, helpers and polkit actions as centurion: one replaces the other.
Conflicts:      centurion
Requires:       polkit
Requires:       hicolor-icon-theme
Recommends:     nftables
Recommends:     pigz
Recommends:     zstd
Recommends:     vulkan-loader
Recommends:     pulseaudio-utils
# Hardware report (centurion-collect).
Recommends:     python3
Suggests:       mangohud
# Encrypted backups, MQTT export, screen settings of Scenes.
Suggests:       age
Suggests:       mosquitto
Suggests:       libkscreen
Suggests:       wlr-randr
Suggests:       xrandr
Suggests:       setxkbmap
Suggests:       brightnessctl
# Network settings and lookups.
Suggests:       iw
Suggests:       ethtool
Suggests:       traceroute
Suggests:       whois
# Health -> System tools.
Suggests:       lm_sensors
Suggests:       dmidecode
Suggests:       smartmontools
Suggests:       nvme-cli
Suggests:       pciutils
Suggests:       usbutils
Suggests:       kernel-tools
Suggests:       numactl
Suggests:       fwupd
Suggests:       mokutil
Suggests:       memtester
Suggests:       vulkan-tools
Suggests:       glx-utils

%description
Centurion is a Qt6 tray application with Rust root helpers for Lenovo Legion
(and related) laptops: power profiles, firmware limits, fans, NVIDIA / Ryzen /
Intel curves, keyboard lighting, scenes, system optimizations and health checks.
Not an official Lenovo product.

This is the experimental branch with the new interface. It cannot be installed
next to the centurion package.

%prep
%autosetup -p1

%build
# Vendored crates through .cargo/config.toml from make-dist.sh.
cargo build --release --frozen --offline
# Portable build: no -march=native, no PGO; Fedora's own flags (LTO, hardening) apply.
# CENTURION_HELPER_DIR must match the polkit exec.path annotations (LIBEXEC in %%install).
%cmake -DCENTURION_HELPER_DIR=%{_libexecdir}/centurion -DCENTURION_NATIVE=OFF -DCENTURION_PGO= -DCENTURION_LTO=OFF
%cmake_build

%check
# In a folder of their own and without LTO: fat LTO for every test program takes longer than the package itself.
CARGO_TARGET_DIR=target/tests CARGO_PROFILE_RELEASE_LTO=off CARGO_PROFILE_RELEASE_CODEGEN_UNITS=16 cargo test --release --frozen --offline
desktop-file-validate %{buildroot}%{_datadir}/applications/centurion.desktop

%install
# Root helpers are password-free for a wheel/sudo admin at the machine;
# firmware writes, backups and netguard rules always ask.
DESTDIR=%{buildroot} PREFIX=%{_prefix} LIBEXEC=%{_libexecdir}/centurion UNITDIR=%{_unitdir} \
    UDEVDIR=%{_udevrulesdir} SYSTEMD_SLEEP=%{_prefix}/lib/systemd/system-sleep \
    POLKIT_RULESDIR=%{_datadir}/polkit-1/rules.d \
    bash packaging/install-files.sh
# OpenRC scripts are of no use on Fedora.
rm -r %{buildroot}%{_sysconfdir}/init.d

# Nothing is enabled: every boot service is opt-in (no preset ships with the package).
%post
%systemd_post %{units}
%udev_rules_update

%preun
%systemd_preun %{units}
# Removal (not upgrade): put every tuned value back while the helper is still there.
if [ $1 -eq 0 ]; then
    printf '%s' '{"op":"restore"}' | %{_libexecdir}/centurion/tune-helper >/dev/null 2>&1 \
        || echo "centurion: warning: tune restore failed; some knobs may stay changed until reboot" >&2
    # Health > Misc settings have a record of their own.
    if [ -e /var/lib/centurion/testing-changes.json ]; then
        printf '%s' '{"op":"testing_restore","all":true}' | %{_libexecdir}/centurion/tune-helper >/dev/null 2>&1 \
            || echo "centurion: warning: Misc restore failed; some settings may stay changed until reboot" >&2
    fi
fi

%postun
%systemd_postun %{units}
%udev_rules_update
if [ $1 -eq 0 ]; then
    cat <<'MSG'
centurion: Removed. Left in place (delete by hand; centurion-purge, run before the removal, lets you choose):
  /etc/centurion, /etc/nvcurve   presets, boot profiles, network guard rules, GPU curves
  /var/lib/centurion             BIOS memory-timing backups (AodSetupRpl-*: keep these), calibration,
                                 boot history, kernel logs of crashes, data used per program and day
  /var/log/centurion             write log, network guard and connection logs
  /var/cache/centurion           probed values
  per user: ~/.config/centurion, ~/.config/ryzen-curve-optimizer, ~/.local/state/centurion,
            ~/.local/share/centurion, ~/.cache/centurion (settings, Health, process and game history)
MSG
fi

%files
%license LICENSE NOTICE gui/data/fonts/OFL-*.txt
%doc README.md DISCLAIMER.md docs/HANDBOOK.md docs/TUTORIAL.md docs/TUTORIAL_TR.md docs/TECHNICAL.md docs/AUTOTUNE.md docs/AUTOTUNE_ESTIMATES.md docs/HEALTH_CENTER_FEATURES.md docs/HEALTH_DIAGNOSTICS.md docs/RYZEN_TRIALS.md
%{_bindir}/centurion
%{_bindir}/centurion-health-collector
%{_bindir}/nvcurve
%{_bindir}/centurion-gamemode
%{_bindir}/centurion-safe-mode
%{_bindir}/centurion-purge
%{_bindir}/centurion-collect
%{_bindir}/centurion-intel-uv
%{_bindir}/centurion-autotune
%{_bindir}/centurion-calibrate
%{_bindir}/centurion-netguard
%{_bindir}/centurion-display
%{_bindir}/centurion-export
%{_bindir}/centurion-cooltest
%{_bindir}/centurion-gpustress
%{_bindir}/centurion-cpustress
%dir %{_libexecdir}/centurion
%{_libexecdir}/centurion/collect
%{_libexecdir}/centurion/legion-profile-helper
%{_libexecdir}/centurion/fwattr-helper
%{_libexecdir}/centurion/ryzen-co-helper
%{_libexecdir}/centurion/tune-helper
%{_libexecdir}/centurion/tune-profile-helper
%{_libexecdir}/centurion/intel-uv-helper
%{_libexecdir}/centurion/legion-gpu-helper
%{_libexecdir}/centurion/legion-firmware-helper
%{_libexecdir}/centurion/lighting-helper
%{_libexecdir}/centurion/amdgpu-helper
%{_libexecdir}/centurion/netguard-helper
%{_libexecdir}/centurion/backup-helper
%{_libexecdir}/centurion/sysadmin-helper
%{_libexecdir}/centurion/sysadmin-config-helper
%{_libexecdir}/centurion/tune-admin-helper
%{_libexecdir}/centurion/nvcurve-sensors
%{_libexecdir}/centurion/legion-ec-sensors
%{_libexecdir}/centurion/health-reader
%{_libexecdir}/centurion/centurion-boot-guard
%attr(0700,root,root) %{_libexecdir}/centurion/nvcurve-root-helper
%{_datadir}/applications/centurion.desktop
%{_datadir}/metainfo/io.github.arabcian.centurion.metainfo.xml
%config(noreplace) %{_sysconfdir}/logrotate.d/centurion
%{_datadir}/icons/hicolor/scalable/apps/centurion.svg
%{_sysconfdir}/xdg/autostart/centurion.desktop
%{_sysconfdir}/xdg/autostart/centurion-health-collector.desktop
%{_datadir}/polkit-1/actions/com.centurion.policy
%{_datadir}/polkit-1/rules.d/49-centurion.rules
%{_udevrulesdir}/90-centurion-dgpu.rules
%{_unitdir}/*.service
%{_prefix}/lib/systemd/system-sleep/centurion-sleep-log
%{_prefix}/lib/systemd/system-sleep/centurion-amdgpu
%dir %{_sysconfdir}/nvcurve
%dir %{_sysconfdir}/nvcurve/profiles

%changelog
* Sat Jan 02 2027 Cihan <arabcian@users.noreply.github.com> - 2027.1.1-1
- 2027.1.1 beta, see CHANGELOG.md

* Fri Jan 01 2027 Cihan <arabcian@users.noreply.github.com> - 2027.1.0-1
- 2027.1.0 beta, see CHANGELOG.md

* Wed Dec 30 2026 Cihan <arabcian@users.noreply.github.com> - 2026.12.4-1
- 2026.12.4, see CHANGELOG.md

* Tue Dec 29 2026 Cihan <arabcian@users.noreply.github.com> - 2026.12.3-1
- 2026.12.3, see CHANGELOG.md

* Mon Dec 28 2026 Cihan <arabcian@users.noreply.github.com> - 2026.12.2-1
- 2026.12.2, see CHANGELOG.md

* Fri Dec 25 2026 Cihan <arabcian@users.noreply.github.com> - 2026.12.1-1
- 2026.12.1, see CHANGELOG.md

* Wed Dec 23 2026 Cihan <arabcian@users.noreply.github.com> - 2026.12.0-1
- First package of the experimental branch under its own name and version
- Build with libpipewire (Wayland screen capture without GStreamer) and LayerShellQt (Quick Settings on Plasma)
