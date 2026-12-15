#!/usr/bin/env python3
"""Run Health Center reports against a sleeping NVIDIA dGPU and summarise the result.

    python3 gui/tests/live/run_health_live.py --binary build-live/health-live [--codes HC14,HC30] [--out runs.jsonl]

Each report runs on its own through health-live (see health_live.cpp). A run counts only when every NVIDIA GPU
was "suspended" when it started. When a counted run woke the GPU twice in a row (the first try and the repeat
after the GPU went back to sleep by itself), the report runs once more under strace, and the files and commands
opened shortly before the first non-"suspended" sample are listed as the likely source.
"""
import argparse
import json
import shutil
import subprocess
import sys
from datetime import datetime


def run(binary, code, args, prefix=()):
    cmd = [*prefix, binary, "--codes", code, "--settle-s", str(args.settle), "--interval-ms", str(args.interval),
           "--retries", "1"]
    out = subprocess.run(cmd, capture_output=True, text=True, timeout=args.timeout).stdout
    return [json.loads(line) for line in out.splitlines() if line.startswith("{") and '"code"' in line]


def isolate(binary, code, args):
    """Repeats one report under strace and lists what it opened or started before the wake."""
    trace = f"{args.out or 'health-live'}.{code}.strace"
    runs = run(binary, code, args, ("strace", "-f", "-ttt", "-e", "trace=openat,execve", "-o", trace))
    woke = [r for r in runs if r["counted"] and r["woke"] and r["wake"]]
    if not woke:
        return {"code": code, "strace": trace, "note": "no wake while traced"}
    t = woke[-1]["wake"]["t_ms"] / 1000.0
    noise = ("/lib/", "/lib64/", "/usr/lib", "/etc/ld.so", "/usr/share/locale", "/usr/share/zoneinfo", "/proc/self/")
    commands, files = [], []
    with open(trace) as f:
        for line in f:
            parts = line.split(None, 2)
            if len(parts) < 3 or not parts[1].replace(".", "", 1).isdigit() or float(parts[1]) > t or "ENOENT" in parts[2]:
                continue
            text = f"{parts[1]} {parts[2].strip()[:160]}"
            if parts[2].startswith("execve("):
                commands.append(text)
            elif not any(f'"{n}' in parts[2] or f'"{n.rstrip("/")}' in parts[2] for n in noise):
                files.append(text)
    return {"code": code, "strace": trace, "wake": woke[-1]["wake"], "commands_before_wake": commands[-args.context:],
            "files_before_wake": files[-args.context:]}


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--binary", required=True)
    p.add_argument("--codes", default="")
    p.add_argument("--out", default="")
    p.add_argument("--settle", type=int, default=180, help="seconds to wait for a natural suspend before each report")
    p.add_argument("--interval", type=int, default=20, help="sampling interval in ms")
    p.add_argument("--timeout", type=int, default=900)
    p.add_argument("--context", type=int, default=25)
    args = p.parse_args()
    codes = [c for c in args.codes.split(",") if c] or [
        line.split("\t")[0] for line in subprocess.run([args.binary, "--list"], capture_output=True, text=True).stdout.splitlines()]
    sink = open(args.out, "a") if args.out else None
    summary = {"counted": 0, "not_counted": [], "no_result": [], "woke_once": [], "woke_twice": [], "isolated": []}
    for code in codes:
        runs = run(args.binary, code, args)
        for r in runs:
            r["recorded_at"] = datetime.now().isoformat(timespec="seconds")
            if sink:
                sink.write(json.dumps(r) + "\n")
                sink.flush()
        counted = [r for r in runs if r["counted"]]
        if not counted:
            summary["not_counted"].append(code)
            continue
        summary["counted"] += 1
        if not all(r["result"] for r in runs):
            summary["no_result"].append(code)
        wakes = [r for r in counted if r["woke"]]
        if len(wakes) >= 2:
            summary["woke_twice"].append(code)
            if shutil.which("strace"):
                summary["isolated"].append(isolate(args.binary, code, args))
        elif wakes:
            summary["woke_once"].append(code)
        print(f"{code}: runs={len(runs)} counted={len(counted)} woke={[r['wake'].get('phase') if r['wake'] else 'active_time' for r in wakes]}",
              file=sys.stderr)
    print(json.dumps(summary, indent=2))
    return 1 if summary["woke_twice"] or summary["no_result"] else 0


if __name__ == "__main__":
    sys.exit(main())
