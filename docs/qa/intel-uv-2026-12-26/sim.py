"""A simulated Intel laptop for the real Centurion binaries. See intelsim.c and run.sh."""
import json, mmap, os, random, shutil, signal, struct, subprocess, tempfile, time

HDR = ["magic", "lockdown", "uv_mode", "busy_reads", "busy_left", "stuck", "refuse_domain", "mb_writes", "suspended_ms"]
WR, LOCK63, LOCK31, LOCK15, IGNORE = 1, 2, 4, 8, 16
OC_V, OC_I = 0x100000000000, 0x200000000000
NREG = 512
UNIT = 0xA0E03  # 1/8 W, 2^-14 J, 2^-10 s


def ticks(mv): return (round(mv * 1.024) & 0x7FF) << 21
def to_mv(raw):
    t = raw >> 21 & 0x7FF
    return (t - 0x800 if t & 0x400 else t) / 1.024
def pl(pl1, pl2, tw1=0x6E, tw2=0x21): return (int(pl1 * 8) | 1 << 15 | 1 << 16 | tw1 << 17) | (int(pl2 * 8) | 1 << 15 | tw2 << 17) << 32
def watts(raw): return (raw & 0x7FFF) / 8, (raw >> 32 & 0x7FFF) / 8


# name, model, stepping, host bridge, MCHBAR, planes, unlocked ratio, base ratio, turbo table, TjMax, PL, IccMax core/gpu/cache, cTDP levels
MODELS = {
    "haswell":  ("Intel(R) Core(TM) i7-4720HQ CPU @ 2.60GHz", 60, 3, None, 0, [0, 1, 2, 3, 4], 0, 26, [36, 35, 34, 34], 100, pl(47, 58.75), [96, 55, 96], 0),
    "coffee":   ("Intel(R) Core(TM) i7-9750H CPU @ 2.60GHz", 158, 10, 0x3E10, 0xFED10000, [0, 1, 2, 3, 4], 0, 26, [45, 45, 44, 43, 42, 42], 100, pl(45, 90), [128, 32, 128], 2),
    "rocket":   ("11th Gen Intel(R) Core(TM) i9-11980HK @ 2.60GHz", 141, 1, 0x9A36, 0xFEDC0000, [0, 1, 2, 3, 4], 1, 26, [50, 50, 49, 49, 47, 47, 45, 45], 100, pl(65, 109), [165, 50, 165], 2),
    "raptor":   ("13th Gen Intel(R) Core(TM) i9-13980HX", 183, 1, 0xA702, 0xFEDC0000, [0, 1, 2, 4], 1, 22, [56, 56, 53, 53, 52, 52, 52, 52], 100, pl(55, 157), [280, 40, 280], 1),
    "arrow":    ("Intel(R) Core(TM) Ultra 9 275HX", 198, 2, 0x7D1C, 0xFEDC0000, [0, 1, 2, 6, 7], 1, 27, [54, 54, 53, 53, 52, 52, 52, 52], 105, pl(55, 160), [263, 40, 263], 1),
    "meteor":   ("Intel(R) Core(TM) Ultra 7 155H", 170, 4, 0x7D01, 0xFEDC0000, [0, 1, 2], 0, 14, [48, 48, 45, 45, 45, 45], 110, pl(28, 64), [120, 60, 120], 1),
}


class Sim:
    def __init__(self, model="coffee", cpus=4, so="intelsim.so", bindir="."):
        # Root-owned all the way up: the tools run a stress program only from such a directory.
        top = os.path.expanduser("~/.cache/intelsim"); os.makedirs(top, exist_ok=True)
        self.dir = tempfile.mkdtemp(dir=top)
        self.so, self.bin, self.model, self.cpus = os.path.abspath(so), os.path.abspath(bindir), model, cpus
        name, num, step, bridge, bar, planes, unlocked, base, turbo, tj, limits, icc, levels = MODELS[model]
        self.planes, self.bar = planes, bar if bridge else 0
        f = lambda p, t: self.file(p, t)
        f("/proc/cpuinfo", "".join(f"processor\t: {i}\nvendor_id\t: GenuineIntel\ncpu family\t: 6\nmodel\t\t: {num}\nmodel name\t: {name}\nstepping\t: {step}\n\n" for i in range(cpus)))
        f("/proc/iomem", "00001000-0009ffff : System RAM\n00100000-7fffffff : System RAM\nfed00000-fedfffff : Reserved\n100000000-47fffffff : System RAM\n")
        f("/proc/stat", "cpu  0 0 0 0\n" + "".join(f"cpu{i} 100 0 100 1000 0 0 0 0 0 0\n" for i in range(cpus)))
        f("/proc/sys/kernel/random/boot_id", "11111111-aaaa-bbbb-cccc-000000000001\n")
        f("/dev/kmsg", "6,100,1000,-;intelsim: boot\n")
        for i in range(cpus): f(f"/dev/cpu/{i}/msr", "")
        with open(self.p("/dev/mem"), "wb") as m: m.truncate(0x100000000)
        f("/sys/devices/virtual/dmi/id/sys_vendor", "LENOVO\n"); f("/sys/devices/virtual/dmi/id/product_name", "82WQ\n")
        f("/sys/devices/virtual/dmi/id/product_version", "Legion Pro 7 16IRX8H\n"); f("/sys/devices/virtual/dmi/id/product_family", "Legion Pro 7 16IRX8H\n")
        os.makedirs(self.p("/sys/class/dmi"), exist_ok=True); os.symlink(self.p("/sys/devices/virtual/dmi/id"), self.p("/sys/class/dmi/id"))
        f("/sys/kernel/security/lockdown", "[none] integrity confidentiality\n")
        f("/sys/module/msr/parameters/allow_writes", "on\n")
        if bridge:
            f("/sys/bus/pci/devices/0000:00:00.0/vendor", "0x8086\n"); f("/sys/bus/pci/devices/0000:00:00.0/device", f"{bridge:#06x}\n")
            with open(self.p("/sys/bus/pci/devices/0000:00:00.0/config"), "wb") as c: c.write(b"\0" * 0x48 + struct.pack("<Q", bar | 1) + b"\0" * 0xB0)
        f("/sys/bus/pci/devices/0000:00:04.0/tcc_offset_degree_celsius", "0\n")
        r = "/sys/class/powercap/intel-rapl:0"
        f(r + "/name", "package-0\n"); f(r + "/enabled", "1\n"); f(r + "/energy_uj", "123456\n"); f(r + "/max_energy_range_uj", "262143328850\n")
        for i, n in enumerate(["long_term", "short_term", "peak_power"]): f(f"{r}/constraint_{i}_name", n + "\n")
        for i in (0, 1): f(f"{r}/constraint_{i}_power_limit_uw", "0\n"); f(f"{r}/constraint_{i}_time_window_us", "0\n")
        f(r + "/constraint_2_power_limit_uw", "230000000\n")
        f(r + ":0/name", "core\n"); f(r + ":0/enabled", "0\n"); f(r + ":0/constraint_0_name", "long_term\n"); f(r + ":0/constraint_0_power_limit_uw", "0\n")
        f(r + ":0/energy_uj", "1\n"); f(r + ":0/max_energy_range_uj", "262143328850\n")
        ps = "/sys/devices/system/cpu/intel_pstate"
        f(ps + "/min_perf_pct", "8\n"); f(ps + "/max_perf_pct", "100\n"); f(ps + "/no_turbo", "0\n"); f(ps + "/status", "active\n")
        f("/sys/devices/system/cpu/online", f"0-{cpus-1}\n"); f("/sys/devices/system/cpu/offline", "\n")
        for i in range(cpus):
            f(f"/sys/devices/system/cpu/cpufreq/policy{i}/energy_performance_preference", "balance_performance\n")
            f(f"/sys/devices/system/cpu/cpufreq/policy{i}/energy_performance_available_preferences", "default performance balance_performance balance_power power\n")
        if model not in ("haswell",):
            u = "/sys/devices/system/cpu/intel_uncore_frequency/package_00_die_00"
            for k, v in (("min", 800000), ("max", 4600000), ("initial_min", 800000), ("initial_max", 4600000)): f(f"{u}/{k}_freq_khz", f"{v}\n")
        f("/sys/class/power_supply/ADP0/type", "Mains\n"); f("/sys/class/power_supply/ADP0/online", "1\n")
        f("/sys/class/power_supply/BAT0/type", "Battery\n"); f("/sys/class/power_supply/BAT0/present", "1\n"); f("/sys/class/power_supply/BAT0/status", "Full\n")
        for d in ("/run/centurion", "/etc/centurion", "/var/lib/centurion"): os.makedirs(self.p(d), exist_ok=True)
        size = 8 * len(HDR) + 24 * NREG
        with open(self.dir + "/hw", "wb") as h: h.write(b"\0" * size)
        self.h = open(self.dir + "/hw", "r+b"); self.m = mmap.mmap(self.h.fileno(), size)
        self.idx = {}
        pi = base << 8 | (unlocked << 28) | (1 << 30) | ((1 << 29 | levels << 33) if levels else 0)
        for a, v, fl in [(0xCE, pi, 0), (0x150, 0, WR), (0x194, 0, WR), (0x1A2, tj << 16, WR | LOCK31), (0x1FC, 0x2C005F, WR),
                         (0x1AD, sum(x << 8 * i for i, x in enumerate(turbo)), WR if unlocked else 0), (0x606, UNIT, 0), (0x610, limits, WR | LOCK63),
                         (0x198, 0x25000000 << 8, 0), (0x611, 1000, 0), (0x639, 500, 0), (0x641, 10, 0), (0x1B1, 1 << 31 | 40 << 16, WR),
                         (0x64B, 0, WR | LOCK31), (0x690 if model == "haswell" else 0x64F, 0, WR), (0x6B0, 0, WR), (0x6B1, 0, WR)]: self.add(a, v, fl)
        for i in range(cpus):
            for a, v, fl in [(0xE2, 0x1E000008, WR | LOCK15), (0x19C, 1 << 31 | (40 + i) << 16, WR), (0x10, 10**9, 0), (0xE7, 10**8, 0), (0xE8, 2 * 10**8, 0)]: self.add((i + 1) << 32 | a, v, fl)
        for d in planes: self.add(OC_V | d, 0, WR)
        for d, a in zip((0, 1, 2), icc): self.add(OC_I | d, int(a * 4), WR)
        if self.bar: self.mem(limits & ~(1 << 16))
        self.env = {**os.environ, "LD_PRELOAD": self.so, "INTELSIM": self.dir}
        self.env.pop("PKEXEC_UID", None)

    # state
    def p(self, path): 
        q = self.dir + "/root" + path; os.makedirs(os.path.dirname(q), exist_ok=True); return q
    def file(self, path, text=None):
        if text is None:
            try: return open(self.p(path)).read().strip()
            except FileNotFoundError: return None
        with open(self.p(path), "w") as f: f.write(text)
    def add(self, key, val, flags):
        i = self.idx[key] = len(self.idx); struct.pack_into("<QQQ", self.m, 8 * len(HDR) + 24 * i, key, val, flags)
    def reg(self, key, val=None, flags=None):
        o = 8 * len(HDR) + 24 * self.idx[key]
        if val is not None: struct.pack_into("<Q", self.m, o + 8, val)
        if flags is not None: struct.pack_into("<Q", self.m, o + 16, flags)
        return struct.unpack_from("<Q", self.m, o + 8)[0]
    def set(self, **kw):
        for k, v in kw.items(): struct.pack_into("<Q", self.m, 8 * HDR.index(k), v)
    def mem(self, val=None):
        with open(self.p("/dev/mem"), "r+b") as f:
            f.seek(self.bar + 0x59A0)
            if val is not None: f.write(struct.pack("<Q", val)); return val
            return struct.unpack("<Q", f.read(8))[0]
    def mv(self, plane): return to_mv(self.reg(OC_V | plane))
    def watts(self): return watts(self.reg(0x610))
    def snapshot(self):
        """Every register and file a write can reach (not the mailbox interface itself or read-only counters)."""
        s = {hex(k): self.reg(k) for k in self.idx if k != 0x150}
        for p in ["/sys/class/powercap/intel-rapl:0/constraint_2_power_limit_uw", "/sys/class/powercap/intel-rapl:0:0/constraint_0_power_limit_uw",
                  "/sys/class/powercap/intel-rapl:0:0/enabled", "/sys/devices/system/cpu/intel_pstate/min_perf_pct", "/sys/devices/system/cpu/intel_pstate/max_perf_pct",
                  *(f"/sys/devices/system/cpu/cpufreq/policy{i}/energy_performance_preference" for i in range(self.cpus)),
                  "/sys/devices/system/cpu/intel_uncore_frequency/package_00_die_00/min_freq_khz", "/sys/devices/system/cpu/intel_uncore_frequency/package_00_die_00/max_freq_khz"]:
            s[p] = self.file(p)
        if self.bar: s["mchbar"] = self.mem()
        return s
    def log(self):
        try: return open(self.dir + "/log").read().splitlines()
        except FileNotFoundError: return []
    def clear_log(self):
        try: os.remove(self.dir + "/log")
        except FileNotFoundError: pass

    # programs
    def op(self, op, **kw):
        r = subprocess.run([self.bin + "/intel-uv-helper"], input=json.dumps({"op": op, **kw}) + "\n", capture_output=True, text=True, env=self.env, timeout=60)
        try: return json.loads(r.stdout.strip().splitlines()[-1])
        except (IndexError, ValueError): raise RuntimeError(f"{op}: no JSON answer: {r.stdout!r} {r.stderr!r}")
    def cli(self, *a, timeout=60):
        r = subprocess.run([self.bin + "/centurion-intel-uv", *a], capture_output=True, text=True, env=self.env, timeout=timeout)
        return r.returncode, r.stdout + r.stderr
    def daemon(self):
        self.dlog = open(self.dir + "/daemon.log", "a")
        self.d = subprocess.Popen([self.bin + "/centurion-intel-uv", "daemon"], stdout=self.dlog, stderr=self.dlog, env=self.env)
        return self.d
    def daemon_log(self): return open(self.dir + "/daemon.log").read()
    def ac(self, on): self.file("/sys/class/power_supply/ADP0/online", "1\n" if on else "0\n"); self.file("/sys/class/power_supply/BAT0/status", "Full\n" if on else "Discharging\n")
    def close(self):
        if getattr(self, "d", None) and self.d.poll() is None: self.d.terminate(); self.d.wait(10)
        self.m.close(); self.h.close(); shutil.rmtree(self.dir, ignore_errors=True)


def wait(cond, secs=8.0):
    end = time.time() + secs
    while time.time() < end:
        if cond(): return True
        time.sleep(0.05)
    return bool(cond())
