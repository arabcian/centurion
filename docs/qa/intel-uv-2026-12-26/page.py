#!/usr/bin/env python3
"""Drives the real Intel Undervolt page (page.cpp) on simulated CPUs. Usage: page.py SO BINDIR PAGE LINK [name...]"""
import json, os, re, subprocess, sys, traceback
SO, BIN, PAGE, LINK = sys.argv[1:5]
NAMES = sys.argv[5:]
from sim import *

SHOTS = os.environ.get("SHOTS")
class Fail(Exception): pass
def ok(c, what, got=""):
    if not c: raise Fail(f"{what} | {got}")

PAGES = []
class Page:
    def __init__(self, s, trial=False):
        self.s = s; self.home = s.dir + "/home"; os.makedirs(self.home + "/run", mode=0o700)
        if os.path.islink(LINK): os.remove(LINK)
        os.symlink(s.dir, LINK)
        env = {**os.environ, "HOME": self.home, "XDG_RUNTIME_DIR": self.home + "/run", "SIM_SO": s.so, "INTELSIM": s.dir, "HELPER": BIN + "/intel-uv-helper"}
        for k in ("CONFIG", "DATA", "CACHE", "STATE"): env[f"XDG_{k}_HOME"] = self.home + "/" + k
        if SHOTS: env["THEMED"] = "1"
        self.d = subprocess.Popen([PAGE], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(s.dir + "/page.err", "w"), text=True, env=env); PAGES.append(self)
        self.do("show", wait_ms=200)
        if trial: self.do("trial")
    def do(self, cmd, **kw):
        self.d.stdin.write(json.dumps({"cmd": cmd, **kw}) + "\n"); self.d.stdin.flush()
        line = self.d.stdout.readline()
        if not line: raise Fail(f"the page ended at {cmd}: {open(self.s.dir + '/page.err').read()[-800:]}")
        self.st = json.loads(line); return self.st
    def row(self, n): return self.st["rows"][n]
    def shot(self, name):
        if SHOTS: self.do("shot", path=os.path.join(os.path.abspath(SHOTS), name + ".png"))
    def close(self): self.d.stdin.close(); self.d.wait(10); self.s.close()

def make(model="coffee"): return Sim(model, so=SO, bindir=BIN)
CV = {"voltage": {"core": -80, "cache": -80}}
RESET_HELD = '{"hold":true,"op":"reset"}'

def t_read():
    """What the page shows is what each CPU holds; ticking a limit changes nothing by itself."""
    for m in MODELS:
        s = make(m); p = Page(s); a, b = s.watts()
        shown = {k for k, r in p.st["rows"].items() if k.startswith("volt.") and r["shown"]}
        ok(("volt.core" in shown) and len(shown) >= 3, m + " planes", shown)
        ok(p.row("volt.core")["min"] == (-50 if m in ("arrow", "meteor") else -200), m + " floor", p.row("volt.core"))
        ok(f"{a:.1f} W" in p.row("pl1")["now"] and f"{b:.1f} W" in p.row("pl2")["now"], m + " power", (p.row("pl1"), p.row("pl2")))
        before = s.snapshot(); s.clear_log()
        for n in ("pl1", "pl2", "tcc", "cstate"): p.do("tick", name=n)
        ok(abs(p.row("pl1")["value"] - a) <= .5 and abs(p.row("pl2")["value"] - b) <= .5, m + " ticking keeps the live limits", (p.row("pl1"), p.row("pl2"), a, b))
        ok(p.row("tcc")["value"] == 0 and not s.log() and s.snapshot() == before, m + " nothing written", s.log())
        p.shot("read-" + m); p.close()
    s = make("rocket"); s.op("apply", profile={"tjoffset": 12, "power": {"pl1": {"watts": 40, "seconds": 8}}}); p = Page(s)
    ok(p.row("tcc")["value"] == 12 and p.row("pl1")["value"] == 40 and abs(p.row("pl1")["seconds"] - 8) < 1, "values set before are shown", p.st["rows"]); p.close()

def t_apply_reset():
    for m in ("haswell", "coffee", "rocket", "raptor"):
        s = make(m); a = s.snapshot(); stock = s.watts(); p = Page(s)
        p.do("load", profile={**CV, "tjoffset": 5, "power": {"pl1": {"watts": 35, "seconds": 28}, "pl2": {"watts": 55, "seconds": 0.002}}}); p.do("click", text="Apply", wait_ms=150)
        ok(abs(s.mv(0) + 80) < .6 and abs(s.mv(2) + 80) < .6 and s.watts() == (35, 55), m + " written", (s.mv(0), s.watts(), p.st["log"][-600:]))
        ok("-80" in p.row("volt.core")["now"] and "35.0 W" in p.row("pl1")["now"], m + " shown after the apply", p.st["rows"])
        p.shot("applied-" + m)
        p.do("click", text="Reset voltages", wait_ms=150); left = {k for k in a if a[k] != s.snapshot()[k]}
        ok(RESET_HELD in p.st["ops"] and s.mv(0) == 0 and s.watts() == stock and not left - {"0x610", "mchbar"}, m + " back to stock", (left, p.st["ops"]))
        ok(p.row("volt.core")["now"].replace("-", "").startswith("0.0"), m + " shows 0", p.row("volt.core")); p.close()

def t_trial():
    s = make(); p = Page(s, trial=True); p.do("load", profile=CV); p.do("click", text="Apply", wait_ms=100); ok(p.st["trial"] and s.mv(0) < -79, "running", p.st["log"])
    p.do("clock", ms=20000, wait_ms=1300); ok(p.st["trial"] and s.mv(0) < -79, "still running at 20 s")
    p.do("clock", ms=11000, wait_ms=1500); ok(not p.st["trial"] and s.mv(0) == 0 == s.mv(2), "expiry resets", (s.mv(0), p.st["log"]))
    ok(p.st["ops"] and '{"op":"reset"}' in p.st["ops"], "the automatic revert leaves the boot service alone", p.st["ops"])
    p.do("click", text="Apply", wait_ms=100); p.do("click", text="Keep"); p.do("clock", ms=40000, wait_ms=1300); ok(not p.st["trial"] and s.mv(0) < -79, "kept", s.mv(0))
    p.do("click", text="Apply", wait_ms=100); p.do("click", text="Revert now", wait_ms=100); ok(s.mv(0) == 0, "reverted", s.mv(0))
    p.do("click", text="Apply", wait_ms=100); p.do("clock", ms=31000, force={"op": "reset", "unreached": "dismissed"}, wait_ms=1300)
    ok(p.st["trial"] and s.mv(0) < -79, "a dismissed password prompt starts the countdown again", p.st["log"][-400:])
    p.do("clock", ms=31000, wait_ms=1500); ok(not p.st["trial"] and s.mv(0) == 0, "and the next one resets", s.mv(0)); p.close()

def t_locked():
    s = make(); s.set(uv_mode=2); a = s.snapshot(); p = Page(s, trial=True); p.do("load", profile=CV); p.do("click", text="Apply", wait_ms=100)
    ok("overclocking locked" in p.st["log"] and not p.st["trial"] and s.snapshot() == a, "BIOS lock", p.st["log"])
    p.do("click", text="Test UV lock", wait_ms=100); ok("LOCKED" in p.st["info"], "lock test", p.st["info"]); p.shot("locked"); p.close()

def t_lockdown():
    s = make("raptor"); s.file("/sys/kernel/security/lockdown", "none [integrity] confidentiality\n"); s.set(lockdown=1); p = Page(s)
    ok("lockdown: integrity" in p.st["info"] and "kernel's own drivers" in p.st["info"], "said on the page", p.st["info"]); p.shot("lockdown"); p.close()

def t_failed_read():
    """A read that fails keeps what is on the page and what is being edited."""
    s = make(); p = Page(s); p.do("load", profile={**CV, "tjoffset": 5, "power": {"pl1": {"watts": 40, "seconds": 28}}}); before = p.st["profile"]; rows = p.st["rows"]
    p.do("read", force={"op": "status", "reply": {"ok": False, "error": "/dev/cpu/0/msr: No such device"}})
    ok(p.st["profile"] == before and p.st["rows"] == rows and "No such device" in p.st["log"], "kept", p.st["rows"])
    ok(p.st["log"].strip().endswith("No such device"), "not reported as read", p.st["log"][-300:]); p.close()

def t_other_cpu():
    s = make(); s.file("/proc/cpuinfo", "processor\t: 0\nvendor_id\t: AuthenticAMD\ncpu family\t: 26\nmodel\t\t: 68\nmodel name\t: AMD\nstepping\t: 0\n\n"); p = Page(s)
    ok("not an Intel CPU" in p.st["info"], "named on the page", p.st["info"]); p.do("load", profile=CV); p.do("click", text="Apply", wait_ms=100); ok(not s.log(), "nothing written", s.log()); p.close()

def t_boot_and_service():
    """Store as boot profile, the service applies it; Reset on the page wins over the service."""
    s = make(); s.daemon(); p = Page(s); p.do("load", profile={**CV, "power": {"pl1": {"watts": 40, "seconds": 28}}}); p.do("click", text="Apply at boot", wait_ms=100)
    ok(s.file("/etc/centurion/intel-uv-boot.json") and "active" in p.st["boot"], "stored", p.st["log"])
    ok(wait(lambda: abs(s.mv(0) + 80) < .6 and s.watts()[0] == 40), "the service applies it", s.daemon_log())
    p.do("click", text="Apply", wait_ms=100)
    p.do("tray_reset", wait_ms=6500); ok(s.mv(0) == 0 and s.watts()[0] == 45, "stays reset", (s.mv(0), s.watts(), s.daemon_log()[-500:])); ok("boot service leaves" in p.st["log"], "and says so", p.st["log"])
    p.do("load", profile={"voltage": {"core": -30, "cache": -30}}); p.do("click", text="Apply at boot", wait_ms=100); ok(wait(lambda: abs(s.mv(0) + 30) < .6), "a new boot profile is served again", s.daemon_log()[-500:]); p.close()

def t_monitor():
    s = make(); a = s.snapshot(); p = Page(s); p.do("monitor", wait_ms=2500); ok(any("monitor" in o for o in p.st["ops"]) and re.search(r"\d", p.st["monitor"]), "samples", (p.st["ops"], p.st["monitor"]))
    p.shot("monitor"); p.do("hide", wait_ms=1500); p.do("read", wait_ms=1200); ok(not any("monitor" in o for o in p.st["ops"]) and s.snapshot() == a, "stops with the page", p.st["ops"]); p.close()

TESTS = {k[2:]: v for k, v in list(globals().items()) if k.startswith("t_")}
bad = 0
for n in NAMES or TESTS:
    try: TESTS[n](); print("ok   page", n, flush=True)
    except Exception as e: bad += 1; print("FAIL page", n, str(e)[:1500] if isinstance(e, Fail) else traceback.format_exc(), flush=True)
for p in PAGES:  # what a failed check left behind
    if p.d.poll() is None: p.d.kill(); p.d.wait(10); p.s.close()
print(f"{len(NAMES or TESTS) - bad} of {len(NAMES or TESTS)} page checks passed"); sys.exit(bad > 0)
