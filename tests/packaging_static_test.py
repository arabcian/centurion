#!/usr/bin/env python3
"""Every recipe in packaging/ must carry the same program: all binaries, services, polkit actions, user documents and one version.

    python3 tests/packaging_static_test.py
"""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EBUILD = 'packaging/gentoo/sys-power/centurion/centurion-9999.ebuild'
SPEC = 'packaging/fedora/centurion.spec'
PKGBUILD = 'packaging/arch/centurion-git/PKGBUILD'
# Pinned to a commit: it may be older than this tree, so its documents and pkgver are its own.
PINNED = 'packaging/arch/centurion/PKGBUILD'
DEB = 'packaging/debian/build-deb.sh'
LAYOUT = 'packaging/install-files.sh'

problems = []


def read(name):
    return (ROOT / name).read_text(encoding='utf-8')


def check(ok, message):
    if not ok:
        problems.append(message)


def names(text, name):
    return re.search(r'(?<![\w-])' + re.escape(name) + r'(?![\w-])', text) is not None


def binaries():
    found = set()
    for manifest in ROOT.glob('crates/*/Cargo.toml'):
        text = manifest.read_text(encoding='utf-8')
        found |= set(re.findall(r'\[\[bin\]\]\s*name = "(.+?)"', text))
        found |= {p.stem for p in (manifest.parent / 'src/bin').glob('*.rs')}
        if (manifest.parent / 'src/main.rs').exists():
            found.add(re.search(r'^name = "(.+?)"', text, re.M)[1])
    return found


def expand(text):
    """docs/{A,B}.md -> the names, together with plain docs/A.md."""
    found = set(re.findall(r'docs/([A-Z_]+)\.md', text))
    for group in re.findall(r'docs/\{([A-Z_,]+)\}\.md', text):
        found |= set(group.split(','))
    return found


bins = binaries()
check(len(bins) > 25, 'the binaries of the workspace were not found')
for recipe in (LAYOUT, SPEC, EBUILD):
    text = read(recipe)
    for name in sorted(bins):
        check(names(text, name), f'{recipe} does not install {name}')

units = {p.stem for p in (ROOT / 'packaging/systemd').glob('*.service')}
check(units == {p.name for p in (ROOT / 'packaging/openrc').iterdir()}, 'systemd and OpenRC do not have the same services')
for recipe in (LAYOUT, SPEC, EBUILD, 'uninstall.sh', 'packaging/debian/prerm', 'packaging/arch/centurion-git/centurion.install', 'packaging/arch/centurion/centurion.install'):
    text = read(recipe)
    for unit in sorted(units):
        check(names(text, unit), f'{recipe} does not know the service {unit}')

# uninstall.sh removes every file install-files.sh installs. The layout is installed with empty binaries into a
# temporary directory; of uninstall.sh only the list of what it removes is run.
with tempfile.TemporaryDirectory() as tmp:
    tree, dest = Path(tmp, 'tree'), Path(tmp, 'dest')
    for name in bins:
        path = tree / 'target/release' / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    for name in ('packaging', 'lpm-collect.sh', 'centurion-monitor.py'):
        (tree / name).symlink_to(ROOT / name)
    layout = read(LAYOUT)
    gui_install = 'cmake --install gui/build --strip'
    check(gui_install in layout, f'{LAYOUT} does not install the GUI')
    (tree / 'layout.sh').write_text(layout.replace(gui_install, 'true'), encoding='utf-8')
    # Sourced, as install.sh does: run by path it would leave the tree above.
    subprocess.run(['bash', '-euo', 'pipefail', '-c', '. ./layout.sh'], cwd=tree, check=True, stdin=subprocess.DEVNULL, env={
        'PATH': '/usr/sbin:/usr/bin:/sbin:/bin', 'DESTDIR': str(dest), 'PREFIX': '/usr', 'LIBEXEC': '/usr/libexec/centurion',
        'UNITDIR': '/usr/lib/systemd/system', 'SYSTEMD_SLEEP': '/usr/lib/systemd/system-sleep', 'ELOGIND_SLEEP': '/usr/lib/elogind/system-sleep'})
    installed = {'/' + str(p.relative_to(dest)) for p in dest.rglob('*') if p.is_file()}
gui_dirs = {'${CMAKE_INSTALL_BINDIR}': '/usr/bin', '${CMAKE_INSTALL_DATADIR}': '/usr/share', '${CMAKE_INSTALL_FULL_SYSCONFDIR}': '/etc'}
for source, base, rest, name in re.findall(r'^install\((?:TARGETS|FILES) (\S+) (?:RUNTIME )?DESTINATION (\$\{\w+\})([^\s)]*)(?:\s+RENAME (\S+?))?\)',
                                          read('gui/CMakeLists.txt'), re.M):
    installed.add(f'{gui_dirs[base]}{rest}/{name or Path(source).name}')
script = read('uninstall.sh')
lists = script[script.index('PREFIX='):script.index('for s in "${services[@]}"')]
removed = set(subprocess.run(['bash', '-c', lists + 'printf "%s\\n" "${files[@]}"; printf "$UNITDIR/%s.service\\n" "${services[@]}"'],
                             check=True, text=True, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, env={}).stdout.splitlines())
check(len(installed) > 50 and '/etc/xdg/autostart/centurion.desktop' in installed, f'only {len(installed)} installed files were found')
for path in sorted(installed - removed):
    check(path.startswith('/usr/libexec/centurion/'), f'uninstall.sh leaves {path}')

# Removing the program puts back what Optimize and Health > Misc changed, while the helper is still there.
for recipe in (SPEC, EBUILD, 'uninstall.sh', 'packaging/debian/prerm', 'packaging/arch/centurion-git/centurion.install', 'packaging/arch/centurion/centurion.install'):
    text = read(recipe)
    for request in ('{"op":"restore"}', '{"op":"testing_restore","all":true}'):
        check(request in text, f'{recipe} does not send {request} on removal')

# The boot guard writes /run/centurion/debugfs.json, and stopping it must not take the state of the other services along.
guard = read('packaging/systemd/centurion-boot-guard.service').splitlines()
check({'RuntimeDirectory=centurion', 'RuntimeDirectoryPreserve=yes'} <= set(guard), 'centurion-boot-guard.service cannot write /run/centurion, or empties it')

# A pull request that changes a source file which GUI tests read has to build the GUI.
gui_paths = re.search(r"grep -qE '(.+?)' <<<\"\$files\"", read('.github/workflows/ci.yml'))[1]
for source in re.findall(r'/\.\./(crates/\S+?\.rs)', read('gui/CMakeLists.txt')):
    check(re.search(gui_paths, source), f'CI skips the GUI tests that read {source} when only that file changes')

# What the README and the user documents link to, in every package.
wanted = expand(read(DEB))
linked = set(re.findall(r'\]\(docs/([A-Z_]+)\.md', read('README.md')))
linked |= set(re.findall(r'\]\(([A-Z_]+)\.md', ''.join(read(f'docs/{d}.md') for d in ('HANDBOOK', 'TECHNICAL', 'AUTOTUNE'))))
for doc in sorted(linked - wanted):
    check(False, f'docs/{doc}.md is linked for users but not packaged')
for doc in sorted(wanted):
    check((ROOT / f'docs/{doc}.md').is_file(), f'docs/{doc}.md is packaged but does not exist')
for recipe in (PKGBUILD, SPEC, EBUILD):
    check(expand(read(recipe)) == wanted, f'{recipe} packages other documents than {DEB}')

version = re.search(r'^version = "([\d.]+)"', read('Cargo.toml'), re.M)[1]
rust = re.search(r'Rust ([\d.]+) or later', read('README.md'))[1]
check(re.search(r'^Version:\s*(\S+)', read(SPEC), re.M)[1] == version, 'the spec has another version than Cargo.toml')
check(re.search(rf' - (\d+:)?{re.escape(version)}-1$', read(SPEC), re.M) is not None, 'the spec has no %changelog entry for this version')
check(re.search(r'^pkgver=([\d.]+)\.r', read(PKGBUILD), re.M)[1] == version, 'the PKGBUILD has another version than Cargo.toml')
check(f'<release version="{version}"' in read('gui/data/io.github.arabcian.centurion.metainfo.xml'), 'the metainfo has no release entry for this version')
check((ROOT / f'docs/releases/v{version}.md').is_file(), f'docs/releases/v{version}.md is missing')
check(f'rust >= {rust}' in read(SPEC) and f'RUST_MIN_VER="{rust}' in read(EBUILD), 'the recipes and the README name different Rust versions')


def optional(recipe):
    return re.search(r"^optdepends=\((.*?')\)$", read(recipe), re.M | re.S)[1]


check(optional(PINNED) == optional(PKGBUILD), 'the two PKGBUILDs have different optional packages')
check(read('packaging/arch/centurion/centurion.install') == read('packaging/arch/centurion-git/centurion.install'), 'the two centurion.install files differ')

flags = set(re.search(r'^IUSE="(.*?)"', read(EBUILD), re.M)[1].replace('+', '').split())
described = set(re.findall(r'<flag name="(.+?)"', read(str(Path(EBUILD).parent / 'metadata.xml'))))
check(described <= flags, f'metadata.xml describes USE flags the ebuild does not have: {sorted(described - flags)}')
# Flags with a description in Gentoo's own use.desc.
check(flags - described <= {'X', 'test', 'vulkan'}, f'USE flags without a description: {sorted(flags - described)}')

# install.sh stops at an unknown option before it does anything: the clang wrapper has to get that far.
wrapper = subprocess.run(['bash', str(ROOT / 'install-clang.sh'), '--no-such-option'], capture_output=True, text=True)
check('unknown option: --no-such-option' in wrapper.stderr, f'install-clang.sh does not start install.sh: {wrapper.stderr.strip()}')

package_job = read('.github/workflows/release.yml').split('\n  package:\n')[1].split('\n  draft-release:\n')[0]
check('persist-credentials: false' in package_job, 'the package job leaves the checkout token where the containers can read it')

if problems:
    raise SystemExit('\n'.join(problems))
print(f'PASS: {len(bins)} binaries, {len(units)} services and {len(wanted)} documents are in every recipe, version {version}')
