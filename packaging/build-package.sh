#!/bin/bash
# Builds one binary package from this source tree, for users who do not want to compile.
#
#   packaging/build-package.sh arch|fedora|debian        as root, in a disposable container (installs build tools)
#   packaging/build-package.sh docker <image> [outdir]   does that in Docker, then tests the package in a clean <image>
#
# e.g. packaging/build-package.sh docker ubuntu:26.04
# The package lands in dist/packages/<image>, or in $OUT without Docker. The program's tests are not run here: ci.yml does that.
set -euo pipefail
cd "$(dirname "$0")/.."
V=$(sed -n 's/^version = "\([0-9.]*\)".*/\1/p' Cargo.toml)
[[ -n $V ]] || { echo "cannot read version from Cargo.toml" >&2; exit 1; }
OUT=${OUT:-$PWD/dist/packages}

vendored_tarball() {  # self-contained source: dist/centurion-$V.tar.xz
    git config --global --add safe.directory "$PWD"
    bash make-dist.sh
}

case ${1:-} in
docker)
    image=${2:?image missing}; out=$(realpath -m "${3:-dist/packages/${image//:/-}}"); mkdir -p "$out"
    case $image in
        archlinux*) kind=arch ;;
        fedora*) kind=fedora ;;
        ubuntu*|debian*) kind=debian ;;
        *) echo "unknown image: $image" >&2; exit 2 ;;
    esac
    # The test installs what it finds there.
    [[ -z $(ls -A "$out") ]] || { echo "$out is not empty" >&2; exit 1; }
    # The tree is copied: the container's root must not leave files in the checkout.
    docker run --rm -v "$PWD:/src:ro" -v "$out:/out" -e OUT=/out "$image" \
        bash -c 'mkdir /build && tar -C /src --exclude=./target --exclude=./dist --exclude=./gui/build --exclude=./gui/build-pgo -c . | tar -C /build -x && exec bash /build/packaging/build-package.sh "$1"' _ "$kind"
    docker run --rm -v "$PWD/packaging/test-package.sh:/test-package.sh:ro" -v "$out:/out:ro" "$image" \
        bash /test-package.sh "$kind" "$V"
    ;;
arch)
    pacman -Syu --noconfirm --needed base-devel git rust
    work=$(mktemp -d); cp packaging/arch/centurion/{PKGBUILD,centurion.install} "$work"
    vendored_tarball
    cp "dist/centurion-$V.tar.xz" "$work"
    # The recipe pins a commit on GitHub; build this tree instead.
    sed -i -e "s|^pkgver=.*|pkgver=$V|" -e '/^_commit=/d' -e "s|^_source_dir=.*|_source_dir=centurion-$V|" \
        -e "s|^source=.*|source=(centurion-$V.tar.xz)|" \
        -e "s|^sha256sums=.*|sha256sums=($(sha256sum "$work/centurion-$V.tar.xz" | cut -d' ' -f1))|" "$work/PKGBUILD"
    # shellcheck disable=SC1091
    mapfile -t deps < <(. "$work/PKGBUILD"; printf '%s\n' "${depends[@]}" "${makedepends[@]}")
    pacman -S --noconfirm --needed "${deps[@]}"
    useradd -m builder; chown -R builder "$work"
    (cd "$work" && runuser -u builder -- makepkg --nocheck)
    install -d "$OUT"
    # Without the epoch in the name: neither GitHub nor its artifacts take a colon. pacman does not read the name.
    for f in "$work"/centurion-[0-9]*.pkg.tar.zst; do
        n=${f##*/}; install -m 0644 "$f" "$OUT/${n/-[0-9]:/-}"
    done
    ;;
fedora)
    dnf -y install 'dnf-command(builddep)' rpm-build git cargo xz
    dnf -y builddep packaging/fedora/centurion.spec
    vendored_tarball
    top=$(mktemp -d); mkdir -p "$top/SOURCES"; cp "dist/centurion-$V.tar.xz" "$top/SOURCES"
    rpmbuild -bb --nocheck --define "_topdir $top" packaging/fedora/centurion.spec
    install -d "$OUT"; install -m 0644 -t "$OUT" "$top"/RPMS/x86_64/*.rpm
    ;;
debian)
    export DEBIAN_FRONTEND=noninteractive
    apt-get update
    # Not in every supported release (needs LayerShellQt 6.6 / Qt Multimedia 6.8): the GUI does without them.
    optional=()
    for p in liblayershellqtinterface-dev qt6-multimedia-dev; do
        [[ $(apt-cache policy "$p" | sed -n 's/^ *Candidate: //p') == [0-9]* ]] && optional+=("$p")
    done
    apt-get install -y --no-install-recommends build-essential cmake rustup ca-certificates dpkg-dev \
        qt6-base-dev qt6-svg-dev qt6-tools-dev qt6-l10n-tools libgl-dev \
        libxkbcommon-dev libwayland-dev libpipewire-0.3-dev "${optional[@]}"
    rustup default stable   # the distributions' own Rust can be older than 1.89
    cargo build --release --locked
    # Portable binaries: no -march=native, no PGO (same as the Arch and Fedora packages).
    cmake -S gui -B gui/build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
        -DCENTURION_HELPER_DIR=/usr/libexec/centurion -DCENTURION_NATIVE=OFF -DCENTURION_PGO=
    cmake --build gui/build -j"$(nproc)"
    OUT=$OUT bash packaging/debian/build-deb.sh
    ;;
*) sed -n '2,8s/^# \{0,1\}//p' "$0"; exit 2 ;;
esac
