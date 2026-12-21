#!/usr/bin/env bash
# Measures the Centurion window on this machine: startup time, memory, idle CPU use (window
# open, tray only, after every tab was visited), tab switch times, the programs it starts and
# how memory grows in the first 30 s.
#
#   tools/perf-measure.sh <centurion binary> <output dir> [startup runs=5] [idle seconds=60]
#
# Uses the CENTURION_PERF_LOG probe (gui/src/perfprobe.h). Close the installed Centurion first:
# only one copy may run. Every start passes --theme-restart so no startup scene is applied.
# Visiting every tab wakes the NVIDIA GPU (its tab reads nvidia-smi) and may show a polkit
# prompt; cancelling it is fine. For before/after comparisons keep the same power profile,
# charger state and background load. Results: <output dir>/summary.md and the .tsv files.
set -euo pipefail

[[ $# -ge 2 ]] || { sed -n '2,11p' "$0"; exit 2; }
bin=$(realpath "$1")
out=$2
runs=${3:-5}
idle=${4:-60}
mkdir -p "$out"
out=$(realpath "$out")
if pgrep -u "$(id -u)" -x centurion >/dev/null; then
    echo "Centurion is running. Quit it (tray → Quit) and start again." >&2
    exit 1
fi
hz=$(getconf CLK_TCK)

{
    echo "date: $(date -Is)"
    echo "binary: $bin ($("$bin" --version 2>/dev/null || echo '?'))"
    echo "git: $(git -C "$(dirname "$0")" rev-parse --short HEAD 2>/dev/null || echo '?')"
    echo "kernel: $(uname -r)"
    echo "cpu: $(awk -F': ' '/model name/ {print $2; exit}' /proc/cpuinfo) ($(nproc) threads)"
    echo "power profile: $(powerprofilesctl get 2>/dev/null || cat /sys/firmware/acpi/platform_profile 2>/dev/null || echo '?')"
    echo "governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null || echo '?')"
    echo "on AC: $(cat /sys/class/power_supply/A*/online 2>/dev/null | head -1 || echo '?')"
    echo "session: ${XDG_SESSION_TYPE:-?} ${XDG_CURRENT_DESKTOP:-?}"
    echo "load: $(cut -d' ' -f1-3 /proc/loadavg)"
} >"$out/env.txt"

pid=
launch() {  # launch <log> [env assignments...] -- [centurion args...]
    local log=$1; shift
    local envs=()
    while [[ $1 != -- ]]; do envs+=("$1"); shift; done
    shift
    rm -f "$log"
    t0=$(date +%s%N)
    env CENTURION_PERF_LOG="$log" "${envs[@]}" "$bin" --theme-restart "$@" >"$log.stderr" 2>&1 &
    pid=$!
}
stop() {
    kill -TERM "$pid" 2>/dev/null || true
    for _ in $(seq 100); do kill -0 "$pid" 2>/dev/null || break; sleep 0.1; done
    kill -KILL "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
}
wait_mark() {  # wait_mark <log> <mark> <timeout s>
    for _ in $(seq $(($3 * 10))); do
        grep -q "^mark	$2	" "$1" 2>/dev/null && return 0
        kill -0 "$pid" 2>/dev/null || { echo "centurion exited early, see $1.stderr" >&2; exit 1; }
        sleep 0.1
    done
    echo "no '$2' mark after $3 s, see $1.stderr" >&2
    stop
    exit 1
}
ticks() { awk '{ sub(/.*\) /, ""); print $12 + $13, $14 + $15 }' "/proc/$pid/stat"; }  # self, reaped children
status() { awk -v k="$1:" '$1 == k { print $2 }' "/proc/$pid/status"; }
dgpu() {  # runtime PM state of the NVIDIA GPU, "-" without one
    local d
    for d in /sys/bus/pci/devices/*; do
        [[ $(cat "$d/vendor") == 0x10de && $(cat "$d/class") == 0x03* ]] && { cat "$d/power/runtime_status"; return; }
    done
    echo -
}
idle_sample() {  # idle_sample <scenario>: settles 10 s, then measures for $idle seconds
    sleep 10
    local g0 a b s0 s1
    g0=$(dgpu); read -r -a a < <(ticks); s0=$(date +%s%N)
    sleep "$idle"
    read -r -a b < <(ticks); s1=$(date +%s%N)
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$1" \
        "$(awk -v d=$((b[0] - a[0])) -v hz="$hz" -v s="$idle" 'BEGIN { printf "%.2f", 100 * d / hz / s }')" \
        "$(awk -v d=$((b[1] - a[1])) -v hz="$hz" -v s="$idle" 'BEGIN { printf "%.2f", 100 * d / hz / s }')" \
        "$(status VmRSS)" "$(status VmHWM)" "$(status Threads)" "$g0" "$(dgpu)" "$s0" "$s1" >>"$out/idle.tsv"
}

echo "1/5 startup, $runs runs"
printf 'run\tmark\tms\trss_kb\tpss_kb\n' >"$out/startup.tsv"
for r in $(seq "$runs"); do
    log="$out/startup-$r.log"
    launch "$log" -- --window
    wait_mark "$log" first_idle 60
    sleep 2
    stop
    awk -F'\t' -v r="$r" -v t0="$t0" '$1 == "mark" { printf "%s\t%s\t%.1f\t%s\t%s\n", r, $2, ($3 - t0) / 1e6, $4, $5 }' "$log" >>"$out/startup.tsv"
done

printf 'scenario\tcpu_self_pct\tcpu_children_pct\trss_kb\thwm_kb\tthreads\tdgpu_before\tdgpu_after\tfrom_ns\tto_ns\n' >"$out/idle.tsv"
echo "2/5 idle with the window open (~$((idle + 15)) s)"
launch "$out/window.log" -- --window
wait_mark "$out/window.log" first_idle 60
idle_sample window
stop

echo "3/5 idle in the tray (~$((idle + 15)) s)"
launch "$out/tray.log" --
wait_mark "$out/tray.log" tray_ready 60
idle_sample tray
stop

echo "4/5 every tab twice, then idle (a few minutes)"
launch "$out/tabs.log" CENTURION_PERF_TABS=1 -- --window
wait_mark "$out/tabs.log" walk_done 900
idle_sample after_tabs
stop
printf 'round\ttab\tms\trss_kb\n' >"$out/tabs.tsv"
awk -F'\t' '$1 == "tab" { print $2 "\t" $3 "\t" $4 "\t" $5 }' "$out/tabs.log" >>"$out/tabs.tsv"

echo "5/5 memory over the first 30 s, window and tray (~70 s)"
for mode in window tray; do
    args=(); [[ $mode == window ]] && args=(--window)
    launch "$out/mem-$mode.log" CENTURION_PERF_MEM=1 -- "${args[@]}"
    wait_mark "$out/mem-$mode.log" tray_ready 60
    sleep 32
    stop
    echo "$t0" >"$out/mem-$mode.t0"
done

python3 - "$out" <<'PY'
import csv, statistics, sys, collections, os
out = sys.argv[1]
rows = lambda f: list(csv.DictReader(open(os.path.join(out, f)), delimiter='\t'))
md = ["# Centurion measurement", "", "```", open(os.path.join(out, "env.txt")).read().strip(), "```", ""]

md += ["## Startup (ms after launch, median of runs)", "", "| mark | ms | min | max | rss MiB | pss MiB |", "|---|---|---|---|---|---|"]
marks = collections.OrderedDict()
for r in rows("startup.tsv"):
    marks.setdefault(r["mark"], []).append(r)
for name, rs in marks.items():
    ms = [float(r["ms"]) for r in rs]
    rss = statistics.median(int(r["rss_kb"]) for r in rs) / 1024
    pss = [int(r["pss_kb"]) for r in rs if int(r["pss_kb"]) >= 0]
    md.append(f"| {name} | {statistics.median(ms):.0f} | {min(ms):.0f} | {max(ms):.0f} | {rss:.1f} | "
              + (f"{statistics.median(pss) / 1024:.1f}" if pss else "") + " |")

md += ["", "## Idle", "", "| scenario | CPU % | children CPU % | RSS MiB | peak RSS MiB | threads | dGPU before → after | programs started |",
       "|---|---|---|---|---|---|---|---|"]
for r in rows("idle.tsv"):
    log = {"window": "window.log", "tray": "tray.log", "after_tabs": "tabs.log"}[r["scenario"]]
    execs = collections.Counter()
    for line in open(os.path.join(out, log)):
        f = line.rstrip("\n").split("\t")
        if f[0] == "exec" and int(r["from_ns"]) <= int(f[2]) <= int(r["to_ns"]):
            execs[f[1]] += 1
    md.append(f"| {r['scenario']} | {r['cpu_self_pct']} | {r['cpu_children_pct']} | {int(r['rss_kb']) / 1024:.1f} | "
              f"{int(r['hwm_kb']) / 1024:.1f} | {r['threads']} | {r['dgpu_before']} → {r['dgpu_after']} | "
              + (", ".join(f"{k}×{v}" for k, v in execs.most_common()) or "none") + " |")

tabs = rows("tabs.tsv")
md += ["", "## Tab switches (ms until painted; slowest first visits)", "", "| tab | first visit | second visit | RSS after first MiB |", "|---|---|---|---|"]
second = {r["tab"]: r["ms"] for r in tabs if r["round"] == "2"}
first = sorted((r for r in tabs if r["round"] == "1"), key=lambda r: -float(r["ms"]))
for r in first:
    md.append(f"| {r['tab']} | {float(r['ms']):.0f} | {float(second.get(r['tab'], 'nan')):.0f} | {int(r['rss_kb']) / 1024:.1f} |")

startup_execs = collections.Counter()
for line in open(os.path.join(out, "startup-1.log")):
    f = line.rstrip("\n").split("\t")
    if f[0] == "exec": startup_execs[f[1]] += 1
md += ["", "## Programs started during the first startup run", "",
       ", ".join(f"{k}×{v}" for k, v in startup_execs.most_common()) or "none", ""]
for mode in ("window", "tray"):
    t0 = int(open(os.path.join(out, f"mem-{mode}.t0")).read())
    md += ["", f"## Memory over time, {mode} (MiB; malloc free = freed but kept by malloc)", "",
           "| s | RSS | malloc in use | malloc free | malloc mmap | threads | programs started since the last row |",
           "|---|---|---|---|---|---|---|"]
    execs, last = [], None
    for line in open(os.path.join(out, f"mem-{mode}.log")):
        f = line.rstrip("\n").split("\t")
        if f[0] == "exec":
            execs.append(f[1])
        elif f[0] == "mem":
            s = (int(f[1]) - t0) / 1e9
            if last is not None and s - last < 1 and not execs:
                continue
            last = s
            md.append(f"| {s:.1f} | {int(f[2]) / 1024:.0f} | {int(f[3]) / 1024:.0f} | {int(f[4]) / 1024:.0f} | "
                      f"{int(f[5]) / 1024:.0f} | {f[6]} | {', '.join(execs)} |")
            execs = []
open(os.path.join(out, "summary.md"), "w").write("\n".join(md))
PY
echo "done: $out/summary.md"
