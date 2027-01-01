#!/bin/bash
# Debian / Ubuntu package from the built tree (target/release and gui/build). File layout: packaging/install-files.sh
# (same list as install.sh). Library dependencies come from the binaries, so build it on the release it is for:
# packaging/build-package.sh docker ubuntu:26.04 does all of it.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${OUT:-$PWD/dist/packages}
V=$(sed -n 's/^version = "\([0-9.]*\)".*/\1/p' Cargo.toml)
# shellcheck disable=SC1091
R=$(. /etc/os-release; echo "$ID$VERSION_ID")
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
root=$work/debian/centurion-experimental
install -d -m 0755 "$root/DEBIAN"
DESTDIR=$root PREFIX=/usr LIBEXEC=/usr/libexec/centurion UNITDIR=/usr/lib/systemd/system \
    UDEVDIR=/usr/lib/udev/rules.d SYSTEMD_SLEEP=/usr/lib/systemd/system-sleep \
    POLKIT_RULESDIR=/usr/share/polkit-1/rules.d bash packaging/install-files.sh
rm -r "$root/etc/init.d"  # OpenRC
install -D -m 0644 -t "$root/usr/share/doc/centurion-experimental" README.md NOTICE DISCLAIMER.md docs/HANDBOOK.md docs/TUTORIAL.md docs/TUTORIAL_TR.md docs/TECHNICAL.md docs/AUTOTUNE.md docs/AUTOTUNE_ESTIMATES.md docs/HEALTH_CENTER_FEATURES.md docs/HEALTH_DIAGNOSTICS.md docs/RYZEN_TRIALS.md gui/data/fonts/OFL-*.txt
install -m 0644 LICENSE "$root/usr/share/doc/centurion-experimental/copyright"
chmod -R go-w "$root"

# dpkg-shlibdeps wants a source package's control file next to the tree.
printf 'Source: centurion-experimental\n\nPackage: centurion-experimental\nArchitecture: amd64\n' > "$work/debian/control"
mapfile -t bins < <(find "$root/usr/bin" "$root/usr/libexec/centurion" -type f -exec sh -c 'head -c4 "$1" | grep -q ELF' _ {} \; -print)
libs=$(cd "$work" && dpkg-shlibdeps -O "${bins[@]}" | sed -n 's/^shlibs:Depends=//p')
[[ -n $libs ]] || { echo "dpkg-shlibdeps found no libraries" >&2; exit 1; }
cat > "$root/DEBIAN/control" <<C
Package: centurion-experimental
Version: $V-1~$R
Architecture: amd64
Maintainer: Cihan <arabcian@users.noreply.github.com>
Section: utils
Priority: optional
Homepage: https://github.com/arabcian/centurion
Installed-Size: $(du -sk --exclude=DEBIAN "$root" | cut -f1)
Depends: $libs, polkitd, pkexec, hicolor-icon-theme
Recommends: qt6-wayland, nftables, pigz, zstd, libvulkan1, pulseaudio-utils, python3
Suggests: mangohud, age, mosquitto-clients, libkscreen-bin, wlr-randr, x11-xserver-utils, x11-xkb-utils, brightnessctl, iw, ethtool, traceroute, whois, lm-sensors, dmidecode, smartmontools, nvme-cli, pciutils, usbutils, linux-cpupower | linux-tools-generic, numactl, fwupd, mokutil, memtester, vulkan-tools, mesa-utils
Provides: centurion
Conflicts: centurion
Replaces: centurion
Description: power, fan, undervolt and lighting control for Lenovo Legion laptops
 Qt 6 tray application with Rust root helpers for Lenovo Legion (and related)
 laptops: power profiles, firmware limits, fans, NVIDIA / Ryzen / Intel curves,
 keyboard lighting, scenes, system optimizations and health checks.
 Not an official Lenovo product.
 .
 This is the experimental branch with the new interface. It replaces the
 centurion package.
C
# Not the autostart entries: as conffiles they would outlive the program after "apt remove".
echo /etc/logrotate.d/centurion > "$root/DEBIAN/conffiles"
install -m 0755 packaging/debian/{postinst,prerm,postrm} "$root/DEBIAN/"
install -d "$OUT"
dpkg-deb --root-owner-group -Zxz --build "$root" "$OUT/centurion-experimental_$V-1_${R}_amd64.deb"  # no ~ in the name: GitHub renames such a file
