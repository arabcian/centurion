#!/bin/bash
# Installs the package from /out in a clean container and checks that it starts.
#   test-package.sh arch|fedora|debian <version>      (called by build-package.sh docker)
set -euo pipefail
kind=$1 version=$2
case $kind in
    arch) pacman -Syu --noconfirm; pacman -U --noconfirm /out/centurion-*.pkg.tar.zst ;;
    fedora) dnf -y install /out/centurion-*.rpm ;;
    debian) export DEBIAN_FRONTEND=noninteractive; apt-get update; apt-get install -y /out/centurion-experimental_*.deb ;;
esac
bad=0
for f in /usr/bin/centurion* /usr/bin/nvcurve /usr/libexec/centurion/*; do
    if ldd "$f" 2>/dev/null | grep 'not found'; then echo "missing libraries: $f" >&2; bad=1; fi
done
[[ $(stat -c '%u %a' /usr/libexec/centurion/tune-helper) == '0 755' ]] || { echo "helper owner or mode is wrong" >&2; bad=1; }
[[ $(stat -c '%u %a' /usr/libexec/centurion/nvcurve-root-helper) == '0 700' ]] || { echo "nvcurve helper owner or mode is wrong" >&2; bad=1; }
[[ -f /usr/share/polkit-1/rules.d/49-centurion.rules && -f /usr/share/polkit-1/actions/com.centurion.policy ]] || { echo "polkit files missing" >&2; bad=1; }
if compgen -G '/etc/systemd/system/*.wants/*' | grep -E 'centurion|nvcurve'; then echo "a boot service was enabled" >&2; bad=1; fi
centurion-collect --help >/dev/null || { echo "the report tool does not start" >&2; bad=1; }
export QT_QPA_PLATFORM=offscreen
[[ $(centurion --version) == "centurion-experimental $version" ]] || { echo "wrong version" >&2; bad=1; }
# The window opens and stays up: timeout has to end it.
rc=0; XDG_RUNTIME_DIR=$(mktemp -d) timeout 15 centurion --window || rc=$?
[[ $rc -eq 124 ]] || { echo "the window ended by itself: exit $rc" >&2; bad=1; }
# Removing it must work without systemd or the hardware.
case $kind in
    arch) pacman -R --noconfirm centurion-experimental ;;
    fedora) dnf -y remove centurion-experimental ;;
    debian) apt-get remove -y centurion-experimental ;;
esac
[[ ! -e /usr/bin/centurion && ! -e /usr/libexec/centurion/tune-helper ]] || { echo "files left after removal" >&2; bad=1; }
exit "$bad"
