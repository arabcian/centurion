#!/usr/bin/env bash
# The checks of .github/workflows/ci.yml on your own computer, without root and without device access.
#   scripts/ci-local.sh                    this checkout, every part
#   scripts/ci-local.sh gui rust           only these parts: rust gpustress deny gui python
#   scripts/ci-local.sh --prs 71 72        experimental with these pull requests merged in, tested once together
#   scripts/ci-local.sh --prs 71 72 gui    the same, only these parts
#   scripts/ci-local.sh --base main        main as it is on GitHub; with --prs the pull requests are merged into it
# Exit code 0: at least one check ran and nothing failed. A part whose tool is missing is reported as SKIPPED, not as passed.
set -uo pipefail
self="$(readlink -f "${BASH_SOURCE[0]}")"
root="$(dirname "$(dirname "$self")")"
work="${CENTURION_CI_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/centurion-ci}"

prs=(); parts=(); want_prs=0; base=""
while (($#)); do
  arg="$1"; shift
  case "$arg" in
    --prs) want_prs=1 ;;
    --base)
      if [[ -z ${1:-} || $1 == -* ]]; then echo "--base needs a branch name" >&2; exit 2; fi
      base="$1"; shift ;;
    -h|--help) sed -n '2,8s/^# \{0,1\}//p' "$self"; exit 0 ;;
    rust|gpustress|deny|gui|python) parts+=("$arg") ;;
    *) if ((want_prs)) && [[ $arg =~ ^#?[0-9]+$ ]]; then prs+=("${arg#\#}")
       else echo "unknown argument: $arg (see --help)" >&2; exit 2; fi ;;
  esac
done
if ((want_prs && ${#prs[@]} == 0)); then echo "--prs needs at least one pull request number" >&2; exit 2; fi
if ((${#parts[@]} == 0)); then parts=(rust gpustress deny gui python); fi
if ((EUID == 0)) && [[ -z ${CENTURION_CI_ALLOW_ROOT:-} ]]; then
  echo "Run this as your own user, not as root: as root the tests could reach the hardware." >&2; exit 2
fi

mkdir -p "$work" || exit 1
exec 9>"$work/lock"
flock -n 9 || { echo "another ci-local.sh is already running in $work" >&2; exit 2; }

tree="$root"; own_tree=0
if ((want_prs)) || [[ -n $base ]]; then
  own_tree=1; base="${base:-experimental}"
  # A worktree of its own: the checkout you work in is not touched. It stays, so the next round builds only what changed.
  tree="$work/tree"
  refs=(); for n in "${prs[@]}"; do refs+=("+refs/pull/$n/head:refs/ci-local/$n"); done
  git -C "$root" fetch origin "+refs/heads/$base:refs/ci-local/base" "${refs[@]}" || exit 1
  if [[ -e $tree/.git ]]; then
    git -C "$tree" merge --abort 2>/dev/null
    git -C "$tree" checkout -q --force --detach refs/ci-local/base && git -C "$tree" clean -fdq || exit 1
  else
    git -C "$root" worktree prune
    git -C "$root" worktree add -q --detach "$tree" refs/ci-local/base || exit 1
  fi
  # Nearly every pull request adds to the top of the changelog; here both sides are simply kept.
  echo 'CHANGELOG.md merge=union' >"$work/attributes"
  for n in "${prs[@]}"; do
    if ! git -C "$tree" -c core.attributesFile="$work/attributes" -c user.name=ci-local -c user.email=ci-local@localhost -c commit.gpgsign=false \
        merge -q --no-edit -m "ci-local: #$n" "refs/ci-local/$n"; then
      echo "#$n does not merge with $base and the pull requests before it. Conflicts:" >&2
      git -C "$tree" diff --name-only --diff-filter=U >&2
      git -C "$tree" merge --abort; exit 1
    fi
  done
fi
cd "$tree" || exit 1

logs="$work/logs"; rm -rf "$logs"; mkdir -p "$logs"
cores="$(nproc)"
# A sanitizer compile takes up to about 1.5 GiB.
mem=$(( $(awk '/^MemAvailable/ {print $2}' /proc/meminfo) / 1572864 ))
jobs=$(( mem < cores ? mem : cores )); ((jobs < 1)) && jobs=1
# Some tests check times: half of the threads, so that load alone does not fail them.
test_jobs=$(( cores > 4 ? cores / 2 : cores ))

# Like the CI machine: no desktop session, no settings of yours. The tests cannot reach your running Centurion.
export CARGO_HOME="${CARGO_HOME:-$HOME/.cargo}" RUSTUP_HOME="${RUSTUP_HOME:-$HOME/.rustup}"
export CCACHE_DIR="${CCACHE_DIR:-$work/ccache}" CCACHE_MAXSIZE="${CCACHE_MAXSIZE:-5G}"
scratch="$(mktemp -d)"; trap 'rm -rf "$scratch"' EXIT
mkdir -m 700 "$scratch/run"; mkdir "$scratch/home"
export HOME="$scratch/home" XDG_RUNTIME_DIR="$scratch/run"
unset DISPLAY WAYLAND_DISPLAY DBUS_SESSION_BUS_ADDRESS XDG_CONFIG_HOME XDG_CACHE_HOME XDG_DATA_HOME XDG_STATE_HOME
export QT_QPA_PLATFORM=offscreen ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

summary=(); failed=0
report() { summary+=("$(printf '%-8s %-34s %s' "$1" "$2" "${3:-}")"); printf '%s  %s  %s\n' "$1" "$2" "${3:-}"; }
run() {  # run NAME COMMAND...: output goes to a log, its end is shown on failure
  local name="$1" start=$SECONDS; shift
  printf '...   %s\n' "$name"
  if "$@" >"$logs/$name.log" 2>&1; then report PASS "$name" "$((SECONDS - start)) s"; return 0; fi
  failed=1; report FAIL "$name" "$((SECONDS - start)) s, $logs/$name.log"; tail -n 25 "$logs/$name.log"; return 1
}
need() {  # need PART TOOL...
  local part="$1" tool; shift
  for tool in "$@"; do
    command -v "$tool" >/dev/null || { report SKIPPED "$part" "needs $tool"; return 1; }
  done
}

part_rust() {
  need rust cargo || return
  run cargo-test cargo test --workspace --locked --no-fail-fast
  if cargo clippy --version >/dev/null 2>&1; then run cargo-clippy cargo clippy --workspace --all-targets --locked -- -D warnings
  else report SKIPPED cargo-clippy "needs clippy"; fi
  # CI repeats these as root; here they run in a private namespace of your own user, or say that they were skipped.
  if grep -q 'skipped, no private mount namespace' "$logs/cargo-test.log"; then
    report SKIPPED "tune_trial, kwcn54_writes, backup_restore" "no private mount namespace for your user"
  fi
}
part_gpustress() {
  need gpustress cargo || return
  local icd
  icd="$(find /usr/share/vulkan/icd.d /etc/vulkan/icd.d -name 'lvp_icd*.json' 2>/dev/null | grep -v i686 | sort | head -n 1)"
  [[ -n $icd ]] || { report SKIPPED gpustress "needs Mesa lavapipe (lvp_icd.json)"; return; }
  # Only the software device is visible, so no real graphics card is loaded.
  local vk=(env VK_ICD_FILENAMES="$icd" VK_DRIVER_FILES="$icd" CENTURION_REQUIRE_LAVAPIPE=1)
  run gpustress "${vk[@]}" cargo test --release --locked --no-fail-fast -p centurion-gpustress
  run gpustress-faults "${vk[@]}" cargo test --release --locked --no-fail-fast -p centurion-gpustress --features fault-inject
  need spirv-val spirv-val || return
  run spirv-val bash -c 'set -eo pipefail
    find target/release/build -path "*centurion-gpustress*" -name "*.spv" -print0 > "$1"
    test "$(tr -cd "\0" < "$1" | wc -c)" -ge 3
    for v in vulkan1.1 vulkan1.2; do xargs -0 -n1 spirv-val --target-env "$v" < "$1"; done' _ "$scratch/spv"
}
part_deny() {
  need deny cargo cargo-deny || return
  run cargo-deny cargo deny --all-features check
}
part_gui() {
  need gui cmake ctest || return
  local launcher=()
  if command -v ccache >/dev/null; then launcher=(-DCMAKE_CXX_COMPILER_LAUNCHER=ccache); fi
  run gui-configure cmake -S gui -B build-ci -DCMAKE_BUILD_TYPE=Debug -DCENTURION_BUILD_TESTS=ON -DCENTURION_SANITIZE=ON \
    -DCENTURION_LTO=OFF -DCENTURION_HELPER_DIR=/nonexistent-centurion-test "${launcher[@]}" || return
  run gui-build cmake --build build-ci --parallel "$jobs" || return
  run gui-ctest ctest --test-dir build-ci --output-on-failure --parallel "$test_jobs" && return
  # Told apart: a real failure fails again alone, one caused by load does not. Both stay failures.
  run gui-ctest-failed-again-alone ctest --test-dir build-ci --output-on-failure --rerun-failed
}
part_python() {
  need python python3 || return
  local script name scripts
  # The list is the workflow's own, so a test added there runs here too.
  mapfile -t scripts < <(sed -nE 's/^ *- run: python3 ([^ ]+\.py)$/\1/p' .github/workflows/ci.yml)
  if ((${#scripts[@]} == 0)); then failed=1; report FAIL python "no test found in ci.yml"; return; fi
  for script in "${scripts[@]}"; do
    name="$(basename "$script" .py)"
    if [[ $name == test_lpm_collect_privacy ]] && ! command -v iasl >/dev/null; then
      report SKIPPED "$name" "needs iasl (acpica)"; continue
    fi
    run "$name" python3 "$script"
  done
}

echo "Testing $(git rev-parse --short HEAD) in $tree ($jobs compile jobs, $test_jobs test jobs)"
if [[ -n $(git status --porcelain --untracked-files=no) ]]; then echo "with changes that are not committed"; fi
for part in "${parts[@]}"; do "part_$part"; done

{
  echo "commit $(git rev-parse HEAD)"
  if ((own_tree)); then
    echo "$base $(git rev-parse --short refs/ci-local/base)"
    for n in "${prs[@]}"; do echo "#$n $(git rev-parse --short "refs/ci-local/$n")"; done
  fi
  printf '%s\n' "${summary[@]}"
  echo "total $((SECONDS / 60)) min $((SECONDS % 60)) s"
  skipped=0; for line in "${summary[@]}"; do [[ $line == SKIPPED* ]] && skipped=$((skipped + 1)); done
  result=PASSED; ((failed)) && result=FAILED
  ((skipped == ${#summary[@]})) && result="NOTHING RAN"
  echo "RESULT: $result, $skipped skipped"
} >"$logs/summary.txt"
printf '\n'; cat "$logs/summary.txt"; printf '\nLogs: %s\n' "$logs"
[[ $(tail -n 1 "$logs/summary.txt") == "RESULT: PASSED,"* ]]
