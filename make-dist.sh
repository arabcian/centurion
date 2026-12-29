#!/bin/bash
# Builds a self-contained release tarball (crates vendored, builds offline).
set -euo pipefail
cd "$(dirname "$0")"
V=$(sed -n 's/^version = "\([0-9.]*\)".*/\1/p' Cargo.toml)
[[ -n $V ]] || { echo "cannot read version from Cargo.toml" >&2; exit 1; }
P=centurion-experimental-$V
rm -rf "dist/$P" && mkdir -p "dist/$P"
list() {
    # No pipe here: under pipefail `grep -q` closing early made git "fail" and the find below ran at random.
    if [[ -n $(git ls-files 2>/dev/null) ]]; then git ls-files -z
    else find . -path ./.git -prune -o -path ./dist -prune -o -path ./target -prune -o -path ./gui/build -prune -o -path ./gui/build-pgo -prune -o -type f -printf '%P\0'; fi
}
# Work-in-progress leftovers never ship, tracked or not (stale *.patch files in the
# tree root used to end up in the release tarball).
keep() { case $1 in *.patch|*.diff|*.orig|*.rej) echo "not shipped: $1" >&2; return 1 ;; esac; }
while IFS= read -r -d '' f; do
    [[ -L $f ]] && { echo "skipping symlink $f" >&2; continue; }
    keep "$f" || continue
    install -D -m "$(printf '%o' $(( 0$(stat -c %a "$f") & 0777 )))" "$f" "dist/$P/$f"
done < <(list)
(cd "dist/$P" && mkdir -p .cargo && cargo vendor --locked vendor > .cargo/config.toml)
tar -C dist -cJf "dist/$P.tar.xz" "$P"
echo "dist/$P.tar.xz"
