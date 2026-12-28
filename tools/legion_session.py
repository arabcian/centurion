#!/usr/bin/env python3
"""Records a hardware acceptance session (docs/LEGION_KABUL_OTURUMU_2026-12-26_TR.md).

  legion_session.py start               machine, versions and init system -> env.txt
  legion_session.py snap NAME           GPU offsets and lock records (wakes the NVIDIA GPU, asks for sudo)
  legion_session.py compare A B         SAME or DIFFERENT for two snaps
  legion_session.py trial               follow the next GPU trial started in Centurion to its end
  legion_session.py trial --kill gui    ... and SIGKILL Centurion as soon as the trial is active
  sudo legion_session.py trial --kill helper [--after MS]
                                        ... and SIGKILL the root helper while it applies
  legion_session.py last                how the last trial ended (after a logout)
  legion_session.py idle SECONDS        does the NVIDIA GPU stay asleep? (sysfs only, never wakes it)

It never writes a GPU, CPU or firmware setting: Centurion makes every change. Results go to
~/centurion-legion, without serial numbers and GPU UUIDs. Exit code 1: failed or different.
"""
import argparse
import datetime
import json
import os
import platform
import pwd
import signal
import stat
import subprocess
import sys
import time
from pathlib import Path

RUN = Path("/run/nvcurve-gui")
JOURNAL = "nvcurve_trial_owner.json"
WORKER_ARG = b"--gpu-trial-worker"
ENDED = ("kept", "restored", "stock", "superseded", "unknown")
UNKNOWN = "unknown"
LATE_MS = 10_000  # the worker looks twice a second and the rollback takes a moment
WAKE_MS = 15_000  # after a resume it may first read the card again for this long (trial.rs, WAKE_READS)


def user():
    """The person at the machine, also under sudo."""
    return pwd.getpwuid(int(os.environ.get("SUDO_UID", os.getuid())))


def out_dir():
    d = Path(user().pw_dir) / "centurion-legion"
    d.mkdir(exist_ok=True)
    fd = open_dir(d)
    try:
        own(fd)
    finally:
        os.close(fd)
    return d


def open_dir(path):
    return os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)


def own(fd):
    if os.geteuid() == 0:
        os.fchown(fd, user().pw_uid, user().pw_gid)


def save(name, body, append=False):
    """Writes a result file. The user can put anything in this directory and root writes here too: a link is refused."""
    folder = open_dir(out_dir())
    try:
        fd = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_APPEND | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC, 0o644, dir_fd=folder)
    finally:
        os.close(folder)
    with open(fd, "a", encoding="utf-8") as f:
        meta = os.fstat(fd)
        if not stat.S_ISREG(meta.st_mode) or meta.st_nlink != 1:
            raise OSError(f"{name} is not a plain file of its own; nothing written")
        own(fd)
        if not append:
            os.ftruncate(fd, 0)
        f.write(body)


def report(text):
    print(text, flush=True)
    save("results.log", f"{datetime.datetime.now():%Y-%m-%d %H:%M:%S}  {text}\n", append=True)


def text(path):
    try:
        return Path(path).read_text(errors="replace").strip()
    except OSError:
        return "?"


def command(*argv):
    try:
        p = subprocess.run(argv, capture_output=True, text=True, timeout=120, check=False)
    except (OSError, subprocess.TimeoutExpired):
        return None
    return p.stdout.strip() if p.returncode == 0 else None


def boot_ms():
    return time.clock_gettime_ns(time.CLOCK_BOOTTIME) // 1_000_000


def suspended_ms():
    return boot_ms() - time.monotonic_ns() // 1_000_000


def journal():
    """(trial, CLOCK_BOOTTIME ms of its last change), or (None, 0)."""
    try:
        with (RUN / JOURNAL).open(encoding="utf-8") as f:
            changed = os.fstat(f.fileno()).st_mtime_ns // 1_000_000
            v = json.load(f)
    except (OSError, ValueError):
        return None, 0
    return v, boot_ms() - (time.time_ns() // 1_000_000 - changed)


def processes():
    for p in Path("/proc").iterdir():
        if p.name.isdigit():
            try:
                yield int(p.name), p.stat().st_uid, (p / "comm").read_text().strip(), (p / "cmdline").read_bytes()
            except OSError:
                continue


def cgroup(pid):
    """Whose end takes the process along: a user unit or session, or nobody's (/)."""
    return " ".join(l for l in text(f"/proc/{pid}/cgroup").splitlines() if l.startswith("0::") or "name=" in l)


def nvidia_gpu():
    for d in sorted(Path("/sys/bus/pci/devices").glob("*")):
        if text(d / "vendor") == "0x10de" and text(d / "class").startswith("0x03"):
            return d
    return None


def start():
    gpu = nvidia_gpu()
    dmi = Path("/sys/class/dmi/id")
    cpu = next((l.split(":", 1)[1].strip() for l in text("/proc/cpuinfo").splitlines() if l.startswith("model name")), "?")
    release = dict(l.split("=", 1) for l in text("/etc/os-release").splitlines() if "=" in l)
    rows = {
        "date": datetime.datetime.now().isoformat(timespec="minutes"),
        "machine": f"{text(dmi / 'product_name')} · {text(dmi / 'product_version')} · BIOS {text(dmi / 'bios_version')}",
        "cpu": f"{cpu} ({os.cpu_count()} threads)",
        "nvidia": f"{text(gpu / 'device')} · driver {text('/sys/module/nvidia/version')} · {text(gpu / 'power/runtime_status')}" if gpu else "none",
        "system": f"{release.get('PRETTY_NAME', '?').strip(chr(34))} · kernel {platform.release()} · init {text('/proc/1/comm')}",
        "session": f"{os.environ.get('XDG_SESSION_TYPE', '?')} · {os.environ.get('XDG_CURRENT_DESKTOP', '?')}",
        "centurion": command("centurion", "--version") or "?",
        "nvcurve": command("nvcurve", "--version") or "?",
        "source": command("git", "-C", str(Path(__file__).resolve().parent), "rev-parse", "--short", "HEAD") or "?",
        "power": f"{text('/sys/firmware/acpi/platform_profile')}",
    }
    body = "\n".join(f"{k}: {v}" for k, v in rows.items())
    save("env.txt", body + "\n")
    print(body)
    report(f"start: saved {out_dir() / 'env.txt'}")
    return 0


def lock_record(kind):
    try:
        v = json.loads((RUN / f"{kind}_0.json").read_text())
        return "released" if v["max_mhz"] is None else [v["min_mhz"], v["max_mhz"]]
    except FileNotFoundError:
        return "never written this boot"
    except (OSError, ValueError, KeyError, TypeError):
        return UNKNOWN  # nvcurve leaves {"unknown": true} behind when a write did not end cleanly


def snap(name):
    raw = command("nvcurve", "read", "--json")
    if not raw:
        report(f"snap {name}: FAILED, 'nvcurve read --json' gave no curve")
        return 1
    curve = json.loads(raw)
    kernel = command("journalctl", "-k", "-b", "--no-pager", "-o", "cat") or command("dmesg") or ""
    v = {
        "gpu": curve["gpu"],
        "offsets_khz": {str(p["index"]): p["freq_offset_kHz"] for p in curve["vf_curve"]},
        "domains": {str(p["index"]): p["domain"] for p in curve["vf_curve"]},
        "core_cap": lock_record("core_cap"),
        "vram_lock": lock_record("mem_lock"),
        # Shown, not compared: Dynamic Boost moves the limit by itself.
        "power_limit_w": command("nvidia-smi", "--query-gpu=power.limit", "--format=csv,noheader,nounits"),
        "xid": [l for l in kernel.splitlines() if "Xid" in l][-5:] if kernel else "kernel log not readable",
    }
    save(f"snap-{name}.json", json.dumps(v, indent=1))
    report(f"snap {name}: {summary(v)}")
    return 0


def summary(v):
    def spread(domain):
        o = [d for i, d in v["offsets_khz"].items() if v["domains"][i] == domain and d]
        return f"{min(o) / 1000:+g}…{max(o) / 1000:+g} MHz on {len(o)} points" if o else "0"
    xid = v["xid"] if isinstance(v["xid"], str) else len(v["xid"])
    return (f"core {spread('gpu')}, memory points {spread('memory')}, core cap {v['core_cap']}, "
            f"VRAM lock {v['vram_lock']}, power limit {v['power_limit_w']} W, Xid lines {xid}")


def compare(a, b):
    x, y = (json.loads((out_dir() / f"snap-{n}.json").read_text()) for n in (a, b))
    diff = [k for k in ("gpu", "core_cap", "vram_lock") if x[k] != y[k]]
    # What nobody knows cannot be called the same, not even as another unknown.
    diff += [f"{k} (unknown)" for k in ("core_cap", "vram_lock") if x[k] == y[k] == UNKNOWN]
    points = [i for i in sorted(set(x["offsets_khz"]) | set(y["offsets_khz"]), key=int)
              if x["offsets_khz"].get(i) != y["offsets_khz"].get(i)]
    if points:
        diff.append(f"offsets of {len(points)} points (first: {points[0]})")
    report(f"compare {a} {b}: " + (f"DIFFERENT: {', '.join(diff)}" if diff else "SAME"))
    return 1 if diff else 0


def verdict(v, end, resumed=0, kill=None):
    """(ok, words) for a trial that ended at `end`; resumed: when the machine last woke during it."""
    state, detail = v["state"], v.get("detail")
    late = end - max(v["deadline_ms"], resumed)
    when = f"{late / 1000:+.1f} s from its deadline" + (" (counted from the resume)" if resumed > v["deadline_ms"] else "")
    # Only an apply that died may end at stock: its half-written curve is not put back.
    ok = state in ("restored", "stock") if kill == "helper" else state == "restored" and late <= LATE_MS + (WAKE_MS if resumed > v["deadline_ms"] else 0)
    if state in ("kept", "superseded"):
        return True, f"{state}, {when}"
    return ok, f"{state}, {when}" + (f"; {detail}" if detail else "")


def kill_now(target, trial_id):
    if target == "gui":
        found = [p for p, uid, comm, _ in processes() if comm == "centurion" and uid == user().pw_uid]
    else:  # comm is cut to 15 characters; the rollback worker runs the same file and must live
        found = [p for p, uid, comm, cmd in processes() if comm == "nvcurve-root-he" and uid == 0 and WORKER_ARG not in cmd]
    for p in found:
        os.kill(p, signal.SIGKILL)
    report(f"trial {trial_id[:8]}: killed {target} {found}" if found else f"trial {trial_id[:8]}: no {target} process to kill")
    return bool(found)


def trial(kill, after, wait_s):
    if kill == "helper" and os.geteuid() != 0:
        sys.exit("--kill helper needs root: run it with sudo")
    old = (journal()[0] or {}).get("request_id")
    print("Waiting: start the trial in Centurion now.", flush=True)
    give_up = time.monotonic() + wait_s
    seen, killed, resumed, asleep = None, False, 0, suspended_ms()
    while True:
        time.sleep(0.005 if seen in (None, "pending") else 0.1)
        if suspended_ms() - asleep > 1000:
            asleep, resumed = suspended_ms(), boot_ms()
        v, changed = journal()
        if not v or v.get("request_id") == old:
            if time.monotonic() > give_up:
                report("trial: none started")
                return 1
            continue
        tid, state = v["request_id"], v["state"]
        if state == "pending" and kill == "helper" and not killed:
            time.sleep(after / 1000)
            if journal()[0]["state"] != "pending":
                report(f"trial {tid[:8]}: the apply was over before the kill; use a smaller --after")
                kill = None
            else:
                killed = kill_now("helper", tid)
        if state != seen:
            seen = state
            report(f"trial {tid[:8]}: {state}")
            if state == "active":
                worker = [p for p, _, _, cmd in processes() if cmd.endswith(WORKER_ARG + b"\0" + tid.encode() + b"\0")]
                report(f"trial {tid[:8]}: rollback worker {worker or 'NOT FOUND'}" + "".join(f", {cgroup(p)}" for p in worker))
                if kill == "gui":
                    killed = kill_now("gui", tid)
        if state in ENDED:
            ok, words = verdict(v, changed, resumed, kill)
            ok = ok and (killed or kill is None)
            report(f"trial {tid[:8]}: {'OK' if ok else 'FAILED'}: {words}")
            return 0 if ok else 1
        if boot_ms() > max(v["deadline_ms"], resumed) + 3 * LATE_MS:
            report(f"trial {tid[:8]}: FAILED: still {state} {3 * LATE_MS // 1000} s after its deadline. Run: sudo nvcurve reset-all")
            return 1


def last():
    v, changed = journal()
    if not v:
        report("last: no trial since the last boot")
        return 1
    if v["state"] not in ENDED:
        over = boot_ms() - v["deadline_ms"]
        report(f"last: {v['state']}, " + (f"FAILED: {over / 1000:.0f} s past its deadline. Run: sudo nvcurve reset-all" if over > LATE_MS else "still running"))
        return 1
    ok, words = verdict(v, changed)
    report(f"last: {'OK' if ok else 'FAILED'}: {words}")
    return 0 if ok else 1


def idle(seconds):
    gpu = nvidia_gpu()
    if not gpu:
        report("idle: no NVIDIA GPU")
        return 1
    node = gpu / "power/runtime_status"
    first = seen = text(node)
    begin, wakes = time.monotonic(), 0
    print(f"{seen}; watching for {seconds} s", flush=True)
    while time.monotonic() - begin < seconds:
        time.sleep(0.2)
        now = text(node)
        if now != seen:
            print(f"{time.monotonic() - begin:6.1f} s  {seen} -> {now}", flush=True)
            wakes += seen == "suspended"
            seen = now
    ok = first == "suspended" and not wakes
    report(f"idle {seconds} s: " + ("OK: stayed suspended" if ok else f"started {first}, woke {wakes} times, now {seen}"))
    return 0 if ok else 1


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = p.add_subparsers(dest="cmd", required=True)
    s.add_parser("start")
    s.add_parser("snap").add_argument("name")
    c = s.add_parser("compare")
    c.add_argument("a")
    c.add_argument("b")
    t = s.add_parser("trial")
    t.add_argument("--kill", choices=("gui", "helper"))
    t.add_argument("--after", type=int, default=0, metavar="MS")
    t.add_argument("--wait", type=int, default=600, metavar="S")
    s.add_parser("last")
    s.add_parser("idle").add_argument("seconds", type=int)
    a = p.parse_args()
    if a.cmd == "snap":
        return snap(a.name)
    if a.cmd == "compare":
        return compare(a.a, a.b)
    if a.cmd == "trial":
        return trial(a.kill, a.after, a.wait)
    if a.cmd == "idle":
        return idle(a.seconds)
    return {"start": start, "last": last}[a.cmd]()


if __name__ == "__main__":
    sys.exit(main())
