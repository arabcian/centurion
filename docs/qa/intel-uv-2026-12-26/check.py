#!/usr/bin/env python3
"""Runs the real intel-uv-helper / centurion-intel-uv against simulated Intel CPUs. Usage: check.py SO BINDIR [name...]"""
import concurrent.futures as cf, json, os, random, stat, subprocess, sys, textwrap, time, traceback
from sim import *

SO, BIN = sys.argv[1], sys.argv[2]
VERIFIED = [m for m in MODELS if m != "meteor"]
class Fail(Exception): pass
def ok(c, what, got=""):
    if not c: raise Fail(f"{what} | {got}")
def diff(a, b): return {k: (a[k], b[k]) for k in a if a[k] != b[k]}
def make(model="coffee", **kw): return Sim(model, so=SO, bindir=BIN, **kw)
def field(r, what): return next((x for x in r.get("results", []) if x["what"] == what), None)

def full(s, rng=None):
    """A profile that uses every field this model accepts; random within the documented ranges when rng is given."""
    r = rng or random.Random(1)
    floor = 50 if s.model == "arrow" else 200
    mv = lambda: -round(r.uniform(0, floor), 1)
    c = mv(); a, b = s.watts(); st = s.op("status")
    p = {"voltage": {"core": c, "cache": c, "gpu": mv()}, "tjoffset": r.randint(0, 15), "disable_bdprochot": r.random() < .5,
         "c1e": r.random() < .5, "pkg_cstate_limit": r.randint(0, 8),
         "power": {"pl1": {"watts": r.randint(10, int(a) + 20), "seconds": r.choice([1, 8, 28, 56]), "clamp": r.random() < .5},
                   "pl2": {"watts": r.randint(int(a) + 20, 250), "seconds": 0.002}, "mchbar": r.random() < .7,
                   "pl4": r.randint(100, 230), "pp0": r.randint(20, 100), "mchbar_disable": False},
         "hwp": {"min_pct": r.randint(8, 50), "max_pct": r.randint(51, 100), "epp": r.choice(["power", "balance_power", "performance"])}}
    p["iccmax"] = {k: float(max(5, int(v["amps"] * r.uniform(.5, 1)))) for k, v in st["iccmax"].items() if "amps" in v}
    if st["turbo_ratio"]["programmable"]: p["turbo_ratio_max"] = r.randint(st["turbo_ratio"]["base"], st["turbo_ratio"]["stock_max"])
    if st["ctdp"]["programmable"]: p["ctdp"] = r.randint(0, st["ctdp"]["levels"])
    if "min_khz" in st["uncore"]: lo = r.randint(8, 40); p["uncore"] = {"min_khz": lo * 100000, "max_khz": r.randint(lo, 46) * 100000}
    return p

def t_status():
    for m in MODELS:
        s = make(m); r = s.op("status")
        ok(r["ok"] and r["power"]["pl1"]["watts"] == s.watts()[0], m, r)
        for k, i in (("core", 0), ("gpu", 1), ("cache", 2)): ok(r["voltage"][k]["status"] == 0, m + " " + k, r["voltage"][k])
        ok((r["voltage"].get("ngu", {}).get("status") == 0) == (m == "arrow"), m + " NGU only on Arrow Lake", r["voltage"])
        ok(not s.log(), m + " reading writes nothing", s.log()); s.close()

def t_round_trip():
    """apply -> every value is in the registers -> reset -> exactly the firmware's state again."""
    for m in VERIFIED:
        s = make(m); a = s.snapshot(); p = full(s); r = s.op("apply", profile=p)
        ok(r["ok"], m + " apply", [x for x in r.get("results", []) if not x["ok"]] or r)
        ok(abs(s.mv(0) - p["voltage"]["core"]) < .5 and abs(s.mv(2) - p["voltage"]["cache"]) < .5, m + " offsets", (s.mv(0), p["voltage"]))
        ok(s.watts() == (p["power"]["pl1"]["watts"], p["power"]["pl2"]["watts"]), m + " PL", s.watts())
        ok((s.reg(0x1A2) >> 24 & 63) == p["tjoffset"], m + " TCC"); ok((s.reg(0x1FC) & 1 == 0) == p["disable_bdprochot"], m + " BD PROCHOT")
        r = s.op("reset"); ok(r["ok"] and not diff(a, s.snapshot()), m + " reset gives the firmware state back", (diff(a, s.snapshot()), r)); s.close()

def t_random_sequences(seed=0, n=12):
    """Random profiles on top of each other, then reset; no write ever leaves the documented range."""
    for m in VERIFIED:
        rng = random.Random(f"{seed}{m}"); s = make(m); a = s.snapshot()
        for _ in range(n):
            p = full(s, rng)
            for k in rng.sample(sorted(p), rng.randint(0, len(p) - 1)): del p[k]
            r = s.op("apply", profile=p); ok(r["ok"], f"{m} apply {p}", [x for x in r.get("results", []) if not x["ok"]] or r)
        r = s.op("reset"); ok(r["ok"] and not diff(a, s.snapshot()), f"{m} seed {seed} reset", (diff(a, s.snapshot()), r))
        low = -50.5 if m == "arrow" else -200.5
        for l in s.log():
            f = l.split()
            if f[1] == "oc" and int(f[2], 16) >> 32 & 0xFF == 0x11: ok(low <= to_mv(int(f[2], 16)) <= 0, m + " offset range", l)
            ok("BUSY" not in l, "mailbox overwritten", l)
        s.close()

def t_random_faults():
    """Any field failing in the middle: everything already written is put back."""
    for m in VERIFIED:
        rng = random.Random(m)
        for i in range(8):
            s = make(m); s.op("apply", profile=full(s, rng)); fault = rng.choice(["domain", "pl", "tcc", "icc", "cst", "ignore", "bd"])
            if fault == "domain": s.set(refuse_domain=2 + 1)
            if fault == "pl": s.reg(0x610, flags=WR | IGNORE)
            if fault == "tcc": s.reg(0x1A2, s.reg(0x1A2) | 1 << 31)
            if fault == "icc": s.reg(OC_I | 1, 40 | 5 << 32)
            if fault == "cst": s.reg((s.cpus) << 32 | 0xE2, 1 << 15 | 0x1E000008)
            if fault == "ignore": s.set(uv_mode=1)
            if fault == "bd": s.reg(0x1FC, flags=0)
            a = s.snapshot(); p = full(s, rng); p["tjoffset"] = (s.reg(0x1A2) >> 24 & 63) + 1; p["disable_bdprochot"] = bool(s.reg(0x1FC) & 1); p["pkg_cstate_limit"] = 3
            if fault == "icc": p["iccmax"] = {"core": 60.0, "gpu": 10.0}
            r = s.op("apply", profile=p)
            ok(not r["ok"], f"{m} {fault} is reported", r); ok(r.get("state") == "original", f"{m} {fault} state", r)
            ok(not diff(a, s.snapshot()), f"{m} {fault} rolled back", (diff(a, s.snapshot()), r)); s.close()

def t_locked():
    for mode, word in ((1, "locked"), (2, "refused")):
        s = make(); s.set(uv_mode=mode); a = s.snapshot()
        r = s.op("apply", profile={"voltage": {"core": -50, "cache": -50}, "tjoffset": 5})
        ok(not r["ok"] and r["state"] == "original" and word in field(r, "voltage.core")["message"], "BIOS lock named", r)
        ok(not diff(a, s.snapshot()), "nothing left", diff(a, s.snapshot()))
        r = s.op("probe_uv_lock"); ok(r["ok"] and r["uv_locked"] and r["restored"], "probe sees the lock", r); s.close()
    s = make(); s.op("apply", profile={"voltage": {"core": -50, "cache": -50}}); a = s.snapshot(); s.clear_log()
    r = s.op("probe_uv_lock"); ok(r["ok"] and not r["uv_locked"] and not diff(a, s.snapshot()), "probe on an open CPU", r)
    ok(all(to_mv(int(l.split()[2], 16)) >= s.mv(0) - .01 for l in s.log()), "probe never goes deeper", s.log()); s.close()

def t_lockdown():
    s = make("raptor"); s.file("/sys/kernel/security/lockdown", "none [integrity] confidentiality\n"); s.set(lockdown=1); a = s.snapshot()
    r = s.op("status"); ok(r["ok"] and r["lockdown"] == "integrity" and r["kernel_writes"]["power"], "status", r)
    r = s.op("apply", profile={"power": {"pl1": {"watts": 40, "seconds": 28}, "pl2": {"watts": 100, "seconds": 0.002}}, "tjoffset": 10})
    ok(r["ok"] and s.watts() == (40, 100) and s.reg(0x1A2) >> 24 == 10, "PL and TCC through the kernel's drivers", (r, s.watts()))
    r = s.op("reset"); d = diff(a, s.snapshot()); ok(set(d) <= {"0x610"} and s.watts() == (55, 157), "reset", (d, r))
    a = s.snapshot(); r = s.op("apply", profile={"voltage": {"core": -50, "cache": -50}}); ok(not r["ok"] and not diff(a, s.snapshot()), "voltage is refused", r); s.close()

def t_never_touched():
    s = make("meteor"); a = s.snapshot()
    r = s.op("apply", profile={"voltage": {"core": -30, "cache": -30}}); ok(not r["ok"] and "not verified" in json.dumps(r), "unmapped CPU", r)
    ok(not s.op("probe_uv_lock")["ok"], "no probe there"); ok(not any(" oc " in l for l in s.log()) and not diff(a, s.snapshot()), "no voltage write", s.log()); s.close()
    s = make(); s.file("/proc/cpuinfo", "processor\t: 0\nvendor_id\t: AuthenticAMD\ncpu family\t: 26\nmodel\t\t: 68\nmodel name\t: AMD Ryzen\nstepping\t: 0\n\n"); a = s.snapshot()
    for op in ("status", "reset", "probe_uv_lock", "monitor"): ok(not s.op(op)["ok"], "AMD " + op)
    ok(not s.op("apply", profile={"voltage": {"core": -30}})["ok"] and not s.log(), "AMD: no write at all", s.log()); s.close()

def t_limits():
    s = make("arrow"); a = s.snapshot(); s.clear_log()
    for p in ({"voltage": {"core": -51}}, {"voltage": {"core": 5}}, {"voltage": {"core": 51}, "allow_positive": True}, {"power": {"pl1": {"watts": 300}}}, {"tjoffset": 70},
              {"voltage": {"core": "x"}}, {"nonsense": 1, "voltage": {"nope": -5}}, {"ctdp": 7}, {"iccmax": {"core": 1}}, {"power": {"pl1": {"watts": 100}, "pl2": {"watts": 50}}}):
        r = s.op("apply", profile=p)
        if r["ok"]: print("  accepted:", p, [x["message"] for x in r.get("results", [])])
        else: ok(not diff(a, s.snapshot()), str(p), diff(a, s.snapshot()))
    s.close()
    for m, amps, good in (("raptor", 300, True), ("raptor", 301, False), ("coffee", 160, True), ("coffee", 161, False)):
        s = make(m); r = s.op("apply", profile={"iccmax": {"core": amps}}); ok(r["ok"] == good, f"{m} IccMax {amps}", r); s.close()
    s = make("haswell"); r = s.op("apply", profile={"tjoffset": 16}); ok(not r["ok"] and "at most 15" in json.dumps(r), "4-bit TCC field", r); s.close()

def t_mailbox():
    s = make(); s.set(busy_reads=3); r = s.op("apply", profile={"voltage": {"core": -40, "cache": -40}}); ok(r["ok"] and not any("BUSY" in l for l in s.log()), "a slow mailbox", r)
    s.set(stuck=1); s.reg(0x150, 1 << 63); a = s.snapshot(); t = time.time(); r = s.op("apply", profile={"voltage": {"core": -60, "cache": -60}})
    ok(not r["ok"] and time.time() - t < 5 and "busy" in json.dumps(r) and not diff(a, s.snapshot()), "a stuck mailbox", r); s.close()

def t_locked_power():
    s = make("coffee"); s.reg(0x610, s.reg(0x610) | 1 << 63); a = s.snapshot()
    r = s.op("apply", profile={"voltage": {"core": -40, "cache": -40}, "power": {"pl1": {"watts": 60}}}); ok(not r["ok"] and r["state"] == "original" and not diff(a, s.snapshot()), "firmware lock", r)
    s.op("apply", profile={"voltage": {"core": -40, "cache": -40}}); r = s.op("reset"); ok(r["ok"] and not diff(a, s.snapshot()), "reset beside a lock", r); s.close()
    s = make("coffee"); r = s.op("apply", profile={"power": {"pl1": {"watts": 60}}, "lock_power": True}); ok(r["ok"] and s.reg(0x610) >> 63, "lock", r)
    r = s.op("reset"); ok(r["ok"] and s.watts()[0] == 60, "reset leaves a locked limit", r); s.close()

def t_firmware_positive():
    """A positive offset the BIOS had set comes back on reset, not 0 mV."""
    s = make(); s.reg(OC_V | 0, ticks(20)); s.reg(OC_V | 2, ticks(20)); a = s.snapshot()
    ok(s.op("apply", profile={"voltage": {"core": -40, "cache": -40}})["ok"] and s.op("reset")["ok"] and not diff(a, s.snapshot()), "positive stock", diff(a, s.snapshot())); s.close()

def t_monitor():
    for m in MODELS:
        s = make(m); r = s.op("monitor", clear_logs=False); ok(r["ok"] and r["pkg_temp"] == MODELS[m][9] - 40 and len(r["percpu"]) == s.cpus, m, r); ok(not s.log(), "monitor writes nothing", s.log()); s.close()
    s = make(); p = subprocess.Popen([BIN + "/intel-uv-helper"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=s.env)
    p.stdin.write('{"op":"monitor_stream","interval_ms":500,"clear_logs":false}\n'); p.stdin.flush(); a = [json.loads(p.stdout.readline()) for _ in range(2)]
    p.stdin.write("clear\n"); p.stdin.flush(); p.stdout.readline(); p.stdin.close(); p.wait(5); ok(all(x["ok"] for x in a) and p.returncode == 0, "stream", a); ok(s.log(), "clear reaches the log bits"); s.close()

def t_cli():
    s = make("raptor"); a = s.snapshot(); c, o = s.cli("read"); ok(c == 0 and "PL1" in o, "read", o)
    c, o = s.cli("apply", "--core", "-60", "--cache", "-60", "--tjoffset", "5", "--pl1", "70/28", "--pl2", "150", "--bdprochot", "off", "--ctdp", "1", "--iccmax-core", "290")
    ok(c == 0 and abs(s.mv(0) + 60) < .5 and s.watts() == (70, 150) and s.reg(0x1A2) >> 24 == 5, "apply", o); c, o = s.cli("reset"); ok(c == 0 and not diff(a, s.snapshot()), "reset", (o, diff(a, s.snapshot())))
    ini = s.dir + "/ts.ini"; open(ini, "w").write("[ThrottleStop]\nFIVRVoltage00=0xF0000000\nFIVRVoltage20=0xF0000000\n"); c, o = s.cli("throttlestop", ini, "--apply"); ok(c == 0 and abs(s.mv(0) + 125) < .5, "ThrottleStop.ini", o)
    c, o = s.cli("probe-fabric"); ok(c == 0, "probe-fabric", o); s.close()

# ── service ──
BOOT = {"ac": {"voltage": {"core": -80, "cache": -80}, "power": {"pl1": {"watts": 60, "seconds": 28}}}, "battery": {"voltage": {"core": -50, "cache": -50}, "tjoffset": 10}, "daemon": {"interval_ms": 500, "reapply": True}}
def boot(s, cfg=BOOT): r = s.op("set_boot", config=cfg); ok(r["ok"], "set_boot", r)
def served(s, mv): return wait(lambda: abs(s.mv(0) - mv) < .5 and abs(s.mv(2) - mv) < .5)

def t_daemon_sources():
    s = make("raptor"); a = s.snapshot(); boot(s); s.daemon(); ok(served(s, -80) and wait(lambda: s.watts()[0] == 60), "AC profile", s.daemon_log())
    s.reg(0x610, pl(35, 45)); ok(wait(lambda: s.watts()[0] == 60, 3), "a limit the EC changed is written again", s.watts())
    s.ac(False); ok(served(s, -50) and wait(lambda: s.watts()[0] == 55 and s.reg(0x1A2) >> 24 == 10), "battery profile, PL1 back to the firmware's", (s.watts(), s.daemon_log()))
    s.ac(True); ok(served(s, -80) and wait(lambda: s.reg(0x1A2) >> 24 == 0), "and back", s.daemon_log())
    for d in s.planes: s.reg(OC_V | d, 0)   # suspend loses the offsets
    s.set(suspended_ms=60000); ok(served(s, -80), "after a resume", s.daemon_log())
    j = json.loads(s.file("/run/centurion/intel-uv-transitions.json")); ok(j["entries"] and j["entries"][-1]["event"] == "resume", "journal", j)
    ok(not any("BUSY" in l for l in s.log()), "mailbox"); s.close()

def t_daemon_no_battery_profile():
    s = make("raptor"); boot(s, {**BOOT, "battery": None}); s.daemon(); ok(served(s, -80), "AC"); s.ac(False); ok(served(s, 0), "stock on battery", s.daemon_log())
    j = json.loads(s.file("/run/centurion/intel-uv-transitions.json"))["entries"]; ok(j[-1]["source"] == "BATTERY", "the journal names the switch to stock", j); s.close()

def t_daemon_scene():
    s = make("raptor"); boot(s); s.daemon(); ok(served(s, -80), "boot")
    ok(s.op("apply", hold=True, profile={"voltage": {"core": -30, "cache": -30}, "power": {"pl1": {"watts": 40, "seconds": 28}}})["ok"], "scene"); time.sleep(1.5)
    ok(served(s, -30) and s.watts()[0] == 40, "the scene's profile stays", s.daemon_log())
    for d in s.planes: s.reg(OC_V | d, 0)
    s.set(suspended_ms=60000); ok(served(s, -30), "also after a resume", s.daemon_log()); s.close()

def t_reset_stays():
    """Reset in the tab, the tray and the crash guard: nothing brings the suspect profile back by itself."""
    s = make("raptor"); a = s.snapshot(); boot(s); s.daemon(); ok(served(s, -80), "boot"); r = s.op("reset", **RESET); ok(r["ok"], "reset", r); time.sleep(2.5)
    ok(not diff(a, s.snapshot()), "the service writes its limits over a reset", diff(a, s.snapshot()))
    s.ac(False); time.sleep(4); ok(abs(s.mv(0)) < .5, "unplugging brings the undervolt back after a reset", s.mv(0)); s.close()
RESET = json.loads(os.environ.get("RESET", '{"hold": true}'))  # what the tab sends with "reset"

def t_oneshot_scene():
    """Without the service: the resume hook must not write the boot profile over a scene."""
    s = make("raptor"); boot(s); ok(s.op("boot")["ok"] and served(s, -80), "boot")
    s.op("apply", hold=True, profile={"voltage": {"core": -30, "cache": -30}})
    for d in s.planes: s.reg(OC_V | d, 0)
    s.op("boot"); ok(abs(s.mv(0) + 30) < .5, "resume gives the scene's profile back", s.mv(0))
    s.op("reset", hold=True); s.op("boot"); ok(abs(s.mv(0)) < .5, "resume keeps a scene's reset", s.mv(0))
    boot(s); s.op("boot"); ok(abs(s.mv(0) + 80) < .5, "a saved boot profile takes over again", s.mv(0)); s.close()

def t_daemon_alarm():
    s = make("raptor"); boot(s, {**BOOT, "daemon": {"interval_ms": 500, "reapply": True, "alarm": {"temp_c": 90, "pl1_w": 25, "pl2_w": 35}}}); s.daemon(); ok(served(s, -80), "boot")
    s.reg(0x1B1, 1 << 31 | 5 << 16); ok(wait(lambda: s.watts() == (25, 35)), "alarm lowers", (s.watts(), s.daemon_log())); time.sleep(1.2); ok(s.watts() == (25, 35), "and keeps it", s.watts())
    s.reg(0x1B1, 1 << 31 | 30 << 16); ok(wait(lambda: s.watts() == (60, 157)), "and gives it back", (s.watts(), s.daemon_log())); s.close()

def t_daemon_quarantine():
    s = make("raptor"); a = s.snapshot(); boot(s); s.daemon(); ok(served(s, -80), "boot"); s.d.kill(); s.d.wait()   # the machine dies under the profile
    s.reg(OC_V | 0, 0); s.reg(OC_V | 2, 0); s.reg(0x610, a["0x610"]); s.file("/proc/sys/kernel/random/boot_id", "22222222-aaaa-bbbb-cccc-000000000002\n")
    s.daemon(); time.sleep(2); ok(abs(s.mv(0)) < .5 and "NOT applying" in s.daemon_log(), "a profile that killed the last boot is not applied", s.daemon_log()); s.close()

def t_concurrent():
    s = make("raptor"); boot(s); s.set(busy_reads=2); s.daemon()
    def go(i): return [s.op("status")["ok"] if i % 2 else s.op("apply", profile={"voltage": {"core": -10 * i - 10, "cache": -10 * i - 10}})["ok"] for _ in range(6)]
    with cf.ThreadPoolExecutor(6) as ex: r = list(ex.map(go, range(6)))
    ok(all(all(x) for x in r), "all operations finish", r); ok(not any("BUSY" in l for l in s.log()), "no command over another one"); ok(s.mv(0) == s.mv(2), "core and cache belong together", (s.mv(0), s.mv(2))); s.close()

# ── uvsearch: the stress tools are stand-ins that fail when the simulated chip would ──
def silicon(s, limit, kind="fail", tool="centurion-cpustress"):
    """A chip whose core/cache rail computes correctly down to `limit` mV."""
    d = s.dir + "/bin"; os.makedirs(d, exist_ok=True)
    if not os.path.exists(d + "/centurion-intel-uv"): os.link(BIN + "/centurion-intel-uv", d + "/centurion-intel-uv") if os.stat(BIN).st_dev == os.stat(d).st_dev else __import__("shutil").copy(BIN + "/centurion-intel-uv", d)
    plane = 1 if tool == "centurion-gpustress" else 0
    act = {"fail": "sys.exit(1)", "mce": "open(D+'/root/dev/kmsg','a').write('2,200,2000,-;mce: [Hardware Error]: Machine check events logged\\n')", "crash": "os.kill(os.getppid(),9)", "lost": "sys.exit(2)"}[kind]
    with open(f"{d}/{tool}", "w") as f:
        f.write(textwrap.dedent(f"""\
        #!/usr/bin/python3 -I
        import sys, os
        D={s.dir!r}
        sys.path.insert(0,{os.path.dirname(os.path.abspath(__file__))!r})
        if sys.argv[1:2]==['list']:
            print('[{{"pci":"0000:01:00.0","name":"dGPU","vendor_id":4318,"type":"discrete"}},{{"pci":"0000:00:02.0","name":"iGPU","vendor_id":32902,"type":"integrated"}}]'); sys.exit(0)
        import struct
        from sim import HDR, OC_V, to_mv
        raw=open(D+'/hw','rb').read(); e=[struct.unpack_from('<QQQ',raw,8*len(HDR)+24*i) for i in range(512)]
        mv=min(to_mv(v) for k,v,_ in e if k in ({[OC_V | 1] if plane else [OC_V, OC_V | 2]}))
        open(D+'/stress.log','a').write(' '.join(sys.argv[1:])+' @ %.1f\\n'%mv)
        if mv < {limit}: {act}
        sys.exit(0)
        """))
    os.chmod(f"{d}/{tool}", 0o755); os.chmod(d, 0o755); os.chmod(s.dir, 0o755)
def search(s, *a): 
    env = {k: v for k, v in s.env.items()}
    r = subprocess.run([s.dir + "/bin/centurion-intel-uv", "uvsearch", *a], capture_output=True, text=True, env=env, timeout=60); return r.returncode, r.stdout + r.stderr

def t_uvsearch():
    s = make(); silicon(s, -63); s.op("apply", profile={"voltage": {"gpu": -20}}); c, o = search(s, "start", "--step", "10", "--seconds", "5", "--idle", "0")
    ok(c == 0 and abs(s.mv(0) + 50) < .5 and abs(s.mv(2) + 50) < .5, "last pass -60, margin 10 -> -50", (o, s.mv(0))); ok(abs(s.mv(1) + 20) < .5, "the iGPU offset is kept", s.mv(1)); s.close()
    s = make(); silicon(s, -63, "mce"); c, o = search(s, "start", "--step", "10", "--seconds", "5", "--idle", "0"); ok(c == 0 and abs(s.mv(0) + 50) < .5 and "kernel" in o, "a machine check fails the step", o); s.close()
    s = make("arrow"); silicon(s, -500); c, o = search(s, "start", "--step", "10", "--floor", "-50", "--seconds", "5", "--idle", "0"); ok(c == 0 and abs(s.mv(0) + 40) < .5, "Core Ultra stops at its -50 mV floor", (o, s.mv(0)))
    c, o = search(s, "start", "--floor", "-100"); ok(c != 0 and "floor" in o, "deeper is refused", o); s.close()

def t_uvsearch_crash():
    s = make(); silicon(s, -63, "crash"); c, o = search(s, "start", "--step", "10", "--seconds", "5", "--idle", "0"); ok(c == -9, "the machine died", (c, o))
    s.reg(OC_V | 0, 0); s.reg(OC_V | 2, 0); s.file("/proc/sys/kernel/random/boot_id", "33333333-aaaa-bbbb-cccc-000000000003\n")
    c, o = search(s); ok(c == 0 and "counted as failed" in o and abs(s.mv(0) + 50) < .5, "the next boot counts it as failed", (o, s.mv(0))); s.close()

def t_uvsearch_gpu():
    s = make("raptor"); silicon(s, -33, "lost", "centurion-gpustress"); c, o = search(s, "start", "--plane", "gpu", "--step", "10", "--seconds", "5", "--idle", "0")
    ok(c == 0 and abs(s.mv(1) + 20) < .5 and s.mv(0) == 0, "iGPU search", (o, s.mv(1))); a = open(s.dir + "/stress.log").read(); ok("core --device 0000:00:02.0 --seconds 5" in a, "the integrated GPU is the one tested", a); s.close()

def t_uvsearch_locked():
    s = make(); s.set(uv_mode=1); silicon(s, -63); a = s.snapshot(); c, o = search(s, "start"); ok(c == 1 and "not writable" in o and not diff(a, s.snapshot()), "locked", o); s.close()

TESTS = {k[2:]: v for k, v in list(globals().items()) if k.startswith("t_")}
def seq(i): return lambda: t_random_sequences(i, 6)
for i in range(1, 6): TESTS[f"random_sequences_{i}"] = seq(i)
if __name__ == "__main__":
    names = sys.argv[3:] or list(TESTS); bad = 0
    def one(n):
        try: TESTS[n](); return n, None
        except Fail as e: return n, str(e)
        except Exception: return n, traceback.format_exc()
    with cf.ThreadPoolExecutor(os.cpu_count()) as ex:
        for n, e in ex.map(one, names):
            print("ok  " if e is None else "FAIL", n, "" if e is None else e[:1500], flush=True); bad += e is not None
    print(f"{len(names) - bad} of {len(names)} passed"); sys.exit(bad > 0)
