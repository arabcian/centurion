//! Health → Advanced → Testing → Sleep: puts the machine to sleep and wakes it with the RTC alarm, up to 20 times, and
//! says after each cycle what did not come back.
//!
//! The suspend goes through logind, like the one from the desktop, so the NVIDIA services and every sleep hook run too.
//! The alarm is armed before the suspend is asked for and pushed ahead until this process is frozen, so a slow way into
//! sleep has `AHEAD` seconds left: an alarm that fires before the machine sleeps would not wake it. `+=` changes a set
//! alarm in one write, so there is no moment without one. A sleep that never ends is on record in /var/lib/centurion/sleep-inflight,
//! written by the sleep hook.

use serde_json::{json, Value};
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};

const MAX_CYCLES: u64 = 20;
/// Seconds between the last push and the alarm.
const AHEAD: i64 = 45;
/// Awake time in which the machine has to fall asleep.
const ENTER_MS: i64 = 90_000;
/// How long devices and settings may take to come back.
const SETTLE_MS: i64 = 15_000;
const PAUSE_MS: i64 = 10_000;

fn read(path: &Path) -> Option<String> { crate::read_trimmed(path).ok() }
fn number(path: &Path) -> Option<i64> { read(path)?.parse().ok() }

/// What the loop needs from the machine besides files, so that it can be tested without sleeping.
trait Machine {
    /// Whatever takes time before a suspend, and whether one is possible at all.
    fn prepare(&mut self) -> Result<(), String>;
    /// Asks for a suspend; it may start after this returns.
    fn suspend(&mut self) -> Result<(), String>;
    /// The service manager is done with the last suspend.
    fn idle(&mut self) -> bool;
    /// (time including sleep, time awake) in ms.
    fn clocks(&self) -> (i64, i64);
    /// Waits; false once the user asked to stop.
    fn wait(&mut self, ms: u64) -> bool;
    /// Kernel log since the last call: events and the duration of (suspend, resume) in ms.
    fn log(&mut self) -> (Vec<Value>, Option<f64>, Option<f64>);
    fn emit(&mut self, line: &Value) -> bool;
}

/// The RTC whose alarm can wake the machine.
struct Alarm { dir: PathBuf }

impl Alarm {
    fn find(root: &Path) -> Result<Alarm, String> {
        let mut clocks: Vec<_> = fs::read_dir(root.join("sys/class/rtc")).into_iter().flatten().flatten().map(|e| e.path()).collect();
        clocks.sort();
        let dir = clocks.into_iter().find(|d| d.join("wakealarm").exists() && read(&d.join("device/power/wakeup")).as_deref() == Some("enabled"))
            .ok_or("No real-time clock on this machine can wake it")?;
        let alarm = Alarm { dir };
        if alarm.at().is_some() { return Err("Another program has set the wake-up alarm of the real-time clock".into()); }
        Ok(alarm)
    }
    fn at(&self) -> Option<i64> { number(&self.dir.join("wakealarm")) }
    fn now(&self) -> Option<i64> { number(&self.dir.join("since_epoch")) }
    fn write(&self, value: &str) -> Result<(), String> {
        fs::write(self.dir.join("wakealarm"), value).map_err(|e| format!("The wake-up alarm could not be set: {e}"))
    }
    /// Moves a set alarm to `AHEAD` seconds from now. It fails harmlessly when the alarm has just fired.
    fn push(&self) {
        if let (Some(at), Some(now)) = (self.at(), self.now()) {
            if at > now && at < now + AHEAD { let _ = self.write(&format!("+={}", now + AHEAD - at)); }
        }
    }
}

/// Everything that should look the same after waking: devices with their driver, and settings with their value.
fn devices(root: &Path) -> Vec<String> {
    let mut out = Vec::new();
    let list = |dir: &str| fs::read_dir(root.join(dir)).into_iter().flatten().flatten().map(|e| (e.file_name().to_string_lossy().into_owned(), e.path()));
    let driver = |dev: &Path| fs::read_link(dev.join("driver")).ok().and_then(|p| p.file_name().map(|n| format!(" ({})", n.to_string_lossy()))).unwrap_or_default();
    for (name, path) in list("sys/bus/pci/devices") { out.push(format!("PCI {name}{}", driver(&path))); }
    for (name, path) in list("sys/bus/usb/devices").filter(|(n, _)| !n.contains(':') && !n.starts_with("usb")) {
        let id = |f| read(&path.join(f)).unwrap_or_default();
        out.push(format!("USB {name} {}:{} {}", id("idVendor"), id("idProduct"), id("product")).trim_end().to_owned());
    }
    for (name, path) in list("sys/class/nvme") {
        if read(&path.join("state")).as_deref() == Some("live") { out.push(format!("NVMe {name}")); }
    }
    for (name, _) in list("sys/class/net").filter(|(_, p)| p.join("device").exists()) { out.push(format!("Network {name}")); }
    for (name, _) in list("sys/class/bluetooth").filter(|(n, _)| !n.contains(':')) { out.push(format!("Bluetooth {name}")); }
    out.sort();
    out
}

fn settings(root: &Path) -> BTreeMap<String, String> {
    let mut out = BTreeMap::new();
    let mut add = |path: PathBuf| {
        if let (Some(value), Ok(name)) = (read(&path), path.strip_prefix(root)) {
            out.insert(name.display().to_string(), value.chars().take(200).collect());
        }
    };
    for file in ["sys/firmware/acpi/platform_profile", "sys/module/pcie_aspm/parameters/policy", "sys/devices/system/cpu/cpufreq/boost",
                 "sys/devices/system/cpu/amd_pstate/status"] { add(root.join(file)); }
    let each = |dir: &Path| { let mut v: Vec<_> = fs::read_dir(dir).into_iter().flatten().flatten().map(|e| e.path()).collect(); v.sort(); v };
    for file in ["scaling_governor", "energy_performance_preference", "scaling_max_freq"] {
        add(root.join("sys/devices/system/cpu/cpu0/cpufreq").join(file));
    }
    for class in each(&root.join("sys/class/firmware-attributes")) {
        for attribute in each(&class.join("attributes")) { add(attribute.join("current_value")); }
    }
    for supply in each(&root.join("sys/class/power_supply")) {
        for file in ["charge_control_end_threshold", "charge_types"] { add(supply.join(file)); }
    }
    for device in each(&root.join("sys/bus/pci/devices")) {
        for file in ["power/control", "d3cold_allowed", "link/l1_aspm", "link/l1_1_aspm", "link/l1_2_aspm"] { add(device.join(file)); }
    }
    out
}

struct State { devices: Vec<String>, settings: BTreeMap<String, String> }

impl State {
    fn read(root: &Path) -> State { State { devices: devices(root), settings: settings(root) } }
    fn missing(&self, now: &State) -> Vec<String> { self.devices.iter().filter(|d| !now.devices.contains(d)).cloned().collect() }
    /// Settings with another value. One that cannot be read any more went with its device or is reported as "".
    fn changed(&self, now: &State) -> Vec<Value> {
        self.settings.iter().filter_map(|(name, was)| {
            let is = now.settings.get(name).cloned().unwrap_or_default();
            (is != *was).then(|| json!({"name": name, "from": was, "to": is}))
        }).collect()
    }
}

/// One sleep, or why there was none.
fn cycle(root: &Path, alarm: &Alarm, before: &State, m: &mut dyn Machine) -> Result<Value, String> {
    let stats = root.join("sys/power/suspend_stats");
    let count = |name: &str| number(&stats.join(name)).unwrap_or(0);
    let (success, fail) = (count("success"), count("fail"));
    m.prepare()?;
    alarm.write(&format!("+{AHEAD}"))?;
    let started = m.clocks();
    m.suspend()?;
    loop {
        m.wait(500);
        if count("success") + count("fail") != success + fail { break; }
        if m.clocks().1 - started.1 > ENTER_MS { return Err("The machine did not go to sleep".into()); }
        alarm.push();
    }
    let woke = m.clocks();
    // Before the alarm: something else woke it. Long after: the alarm did not.
    let early = matches!((alarm.at(), alarm.now()), (Some(at), Some(now)) if at > now);
    let asleep = (woke.0 - started.0) - (woke.1 - started.1);
    alarm.write("0")?;
    let slept = count("success") > success;
    let mut line = json!({"ok": slept, "asleep_ms": asleep});
    if slept {
        line["wake"] = json!(if early { "early" } else if asleep > (AHEAD + 30) * 1000 { "late" } else { "alarm" });
        line["hw_sleep_ms"] = json!(number(&stats.join("last_hw_sleep")).map(|us| us / 1000));
        if let Some(irq) = read(&root.join("sys/power/pm_wakeup_irq")).filter(|s| !s.is_empty()) {
            let actions = read(&root.join("sys/kernel/irq").join(&irq).join("actions")).unwrap_or_default();
            line["irq"] = json!(format!("{irq} {actions}").trim_end());
        }
    } else {
        for name in ["last_failed_dev", "last_failed_errno", "last_failed_step"] { line[name] = json!(read(&stats.join(name))); }
    }
    let mut now;
    loop {
        let idle = m.idle();
        now = State::read(root);
        let same = before.missing(&now).is_empty() && before.changed(&now).is_empty();
        if (idle && same) || m.clocks().1 - woke.1 > SETTLE_MS { break; }
        m.wait(500);
    }
    line["back_ms"] = json!(m.clocks().1 - woke.1);
    line["missing"] = json!(before.missing(&now));
    line["settings"] = json!(before.changed(&now));
    let (events, suspend, resume) = m.log();
    line["events"] = json!(events);
    line["suspend_ms"] = json!(suspend);
    line["resume_ms"] = json!(resume);
    Ok(line)
}

/// Why the loop ended: "done", "stopped", "devices" (something is missing) or "failed" (two failed sleeps in a row).
fn cycles(root: &Path, count: u64, m: &mut dyn Machine) -> Result<&'static str, String> {
    let alarm = Alarm::find(root)?;
    let before = State::read(root);
    m.log();
    let mut failed = 0;
    for n in 1..=count {
        let result = cycle(root, &alarm, &before, m);
        if result.is_err() { let _ = alarm.write("0"); }
        let mut line = result?;
        line["cycle"] = json!(n);
        failed = if line["ok"] == true { 0 } else { failed + 1 };
        let lost = line["missing"].as_array().is_some_and(|v| !v.is_empty());
        let wanted = m.emit(&line);
        if lost { return Ok("devices"); }
        if !wanted { return Ok("stopped"); }
        if failed == 2 { return Ok("failed"); }
        if n == count { break; }
        let end = m.clocks().1 + PAUSE_MS;
        while m.clocks().1 < end { if !m.wait(500) { return Ok("stopped"); } }
    }
    Ok("done")
}

/// The real machine. `stopped`: stdin has closed.
struct Laptop { cursor: u64, pending: Vec<u8>, stopped: bool, systemd: bool }

fn clock(id: libc::clockid_t) -> i64 {
    let mut time = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(id, &mut time) };
    time.tv_sec * 1000 + time.tv_nsec / 1_000_000
}

impl Machine for Laptop {
    fn prepare(&mut self) -> Result<(), String> {
        crate::watchdog(300); // awake time per cycle: the alarm clock stands still during the sleep
        let (good, blockers) = crate::sysadmin::run("busctl", &["get-property", "org.freedesktop.login1", "/org/freedesktop/login1",
            "org.freedesktop.login1.Manager", "BlockInhibited"], 10);
        if good && blockers.split(|c: char| !c.is_ascii_lowercase() && c != '-').any(|w| w == "sleep") {
            return Err("Another program is blocking sleep (systemd-inhibit --list names it)".into());
        }
        unsafe { libc::sync(); }
        Ok(())
    }
    fn suspend(&mut self) -> Result<(), String> {
        // Given up well before the alarm fires.
        let (good, text) = crate::sysadmin::run(if self.systemd { "systemctl" } else { "loginctl" }, &["suspend"], 30);
        if good { Ok(()) } else { Err(text.trim().to_owned()) }
    }
    fn idle(&mut self) -> bool {
        !self.systemd || crate::sysadmin::run("systemctl", &["is-active", "systemd-suspend.service"], 10).1.trim() != "activating"
    }
    fn clocks(&self) -> (i64, i64) { (clock(libc::CLOCK_BOOTTIME), clock(libc::CLOCK_MONOTONIC)) }
    fn wait(&mut self, ms: u64) -> bool {
        if !self.stopped { self.stopped = crate::stream::wait_stdin(ms.max(1), &mut self.pending).is_none(); }
        else { std::thread::sleep(std::time::Duration::from_millis(ms)); }
        !self.stopped
    }
    fn log(&mut self) -> (Vec<Value>, Option<f64>, Option<f64>) {
        let (events, suspend, resume, cursor) = crate::health::sleep_log(self.cursor);
        self.cursor = cursor;
        (events, suspend, resume)
    }
    fn emit(&mut self, line: &Value) -> bool { crate::stream::emit_line(line) && !self.stopped }
}

fn battery_too_low() -> bool {
    let (ac, batteries) = crate::power::source_and_capacities();
    ac != Some(true) && batteries.iter().any(|(_, percent)| *percent < 20)
}

/// sysadmin-helper {"op": "sleep_cycles", "cycles": 1..20}: one line about the run, one per cycle, then the reply.
pub fn run(request: &Value) -> Value {
    let fail = |e: &str| json!({"ok": false, "error": e});
    let Some(count) = request["cycles"].as_u64().filter(|n| (1..=MAX_CYCLES).contains(n)) else { return fail("cycles must be 1 to 20") };
    if let Some(refusal) = crate::refuse_during_calibration() { return refusal; }
    if battery_too_low() { return fail("The battery is under 20%. Connect the charger first."); }
    let root = Path::new("/");
    let mode = read(&root.join("sys/power/mem_sleep")).unwrap_or_default();
    let mode = mode.split(['[', ']']).nth(1).unwrap_or("").to_owned();
    if !crate::stream::emit_line(&json!({"cycles": count, "mode": mode})) { return fail("No reader"); }
    // The kernel logs how long each phase took only with this switch on.
    let debug = root.join("sys/power/pm_debug_messages");
    let quiet = read(&debug).as_deref() == Some("0") && fs::write(&debug, "1").is_ok();
    let mut laptop = Laptop { cursor: 0, pending: Vec::new(), stopped: false, systemd: Path::new("/run/systemd/system").exists() };
    let result = cycles(root, count, &mut laptop);
    if quiet { let _ = fs::write(&debug, "0"); }
    match result { Ok(why) => json!({"ok": true, "stopped": why}), Err(e) => fail(&e) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Clone, Copy, PartialEq)]
    enum Night { Normal, Early, Late, Refused, Never, Broken, Slow }

    /// Sleeps in no time: every suspend changes the files the way the kernel would. The RTC follows `boot`.
    struct Fake { root: PathBuf, nights: Vec<Night>, boot: i64, mono: i64, lines: Vec<Value>, stop_after: usize, entering: Option<i64>, alarms: Vec<String> }

    impl Fake {
        fn new(name: &str, nights: &[Night]) -> Fake {
            let root = std::env::temp_dir().join(format!("centurion-sleep-{name}-{}", std::process::id()));
            let _ = fs::remove_dir_all(&root);
            let fake = Fake { root, nights: nights.to_vec(), boot: 1_000_000, mono: 500_000, lines: vec![], stop_after: 99, entering: None, alarms: vec![] };
            for (file, value) in [("sys/class/rtc/rtc0/wakealarm", ""), ("sys/class/rtc/rtc0/since_epoch", "1000"), ("sys/class/rtc/rtc0/device/power/wakeup", "enabled"),
                ("sys/power/suspend_stats/success", "3"), ("sys/power/suspend_stats/fail", "1"), ("sys/power/suspend_stats/last_hw_sleep", "40000000"),
                ("sys/power/pm_wakeup_irq", "8"), ("sys/kernel/irq/8/actions", "rtc0"),
                ("sys/firmware/acpi/platform_profile", "balanced"), ("sys/bus/pci/devices/0000:01:00.0/power/control", "auto"),
                ("sys/class/nvme/nvme0/state", "live"), ("sys/bus/usb/devices/1-2/idVendor", "046d"), ("sys/bus/usb/devices/1-2/idProduct", "c52b"),
                ("sys/bus/usb/devices/1-2:1.0/x", "")] { fake.put(file, value); }
            fake
        }
        fn put(&self, file: &str, value: &str) {
            let path = self.root.join(file);
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(path, value).unwrap();
        }
        fn bump(&self, name: &str) {
            let path = format!("sys/power/suspend_stats/{name}");
            self.put(&path, &(number(&self.root.join(&path)).unwrap() + 1).to_string());
        }
        /// The kernel's side of the alarm: turns what was written into a time.
        fn rtc(&mut self) -> Option<i64> {
            let file = "sys/class/rtc/rtc0/wakealarm";
            let now = self.boot / 1000;
            let text = read(&self.root.join(file)).unwrap();
            let last = self.alarms.last().and_then(|a| a.parse::<i64>().ok());
            let at = match text.as_str() {
                "" | "0" => None,
                t if t.starts_with("+=") => last.map(|l| l + t[2..].parse::<i64>().unwrap()),
                t if t.starts_with('+') => Some(now + t[1..].parse::<i64>().unwrap()),
                t => t.parse().ok(),
            }.filter(|at| *at > now);
            let text = at.map(|a| a.to_string()).unwrap_or_default();
            self.put(file, &text);
            if self.alarms.last() != Some(&text) { self.alarms.push(text); }
            self.put("sys/class/rtc/rtc0/since_epoch", &now.to_string());
            at
        }
        fn pass(&mut self, awake: i64, asleep: i64) { self.mono += awake; self.boot += awake + asleep; self.rtc(); }
        fn sleep(&mut self) {
            let at = self.rtc().expect("asleep without an alarm");
            let left = at * 1000 - self.boot;
            match self.nights.remove(0) {
                Night::Early => { self.put("sys/power/pm_wakeup_irq", "9"); self.pass(0, 12_000); }
                Night::Late => self.pass(0, 600_000),
                Night::Refused => { self.put("sys/power/suspend_stats/last_failed_dev", "0000:01:00.0"); self.bump("fail"); return; }
                Night::Broken => {
                    self.pass(0, left);
                    self.put("sys/class/nvme/nvme0/state", "dead");
                    self.put("sys/firmware/acpi/platform_profile", "performance");
                }
                _ => self.pass(0, left),
            }
            self.bump("success");
        }
        fn run(&mut self, count: u64) -> Result<&'static str, String> { let root = self.root.clone(); cycles(&root, count, self) }
    }
    impl Drop for Fake { fn drop(&mut self) { let _ = fs::remove_dir_all(&self.root); } }

    impl Machine for Fake {
        fn prepare(&mut self) -> Result<(), String> { self.pass(60_000, 0); Ok(()) }
        fn suspend(&mut self) -> Result<(), String> {
            self.rtc();
            // The way into sleep takes 3 s, a slow one a minute, and it never ends when the suspend is lost.
            self.entering = Some(match self.nights[0] { Night::Never => i64::MAX, Night::Slow => self.mono + 60_000, _ => self.mono + 3_000 });
            Ok(())
        }
        fn idle(&mut self) -> bool { true }
        fn clocks(&self) -> (i64, i64) { (self.boot, self.mono) }
        fn wait(&mut self, ms: u64) -> bool {
            self.pass(ms as i64, 0);
            if self.entering.is_some_and(|t| self.mono >= t) { self.entering = None; self.sleep(); }
            self.lines.len() < self.stop_after
        }
        fn log(&mut self) -> (Vec<Value>, Option<f64>, Option<f64>) { (vec![], Some(900.0), Some(1500.0)) }
        fn emit(&mut self, line: &Value) -> bool { self.lines.push(line.clone()); self.lines.len() < self.stop_after }
    }

    #[test]
    fn every_cycle_is_timed_and_named() {
        let mut fake = Fake::new("named", &[Night::Normal, Night::Early, Night::Late]);
        assert_eq!(fake.run(3), Ok("done"));
        let [normal, early, late] = fake.lines.as_slice() else { panic!("{:?}", fake.lines) };
        assert_eq!((&normal["ok"], &normal["wake"], &normal["irq"], &normal["hw_sleep_ms"]), (&json!(true), &json!("alarm"), &json!("8 rtc0"), &json!(40_000)));
        let asleep = normal["asleep_ms"].as_i64().unwrap();
        assert!((38_000..=45_000).contains(&asleep), "{asleep}");
        assert_eq!((&normal["missing"], &normal["settings"], &normal["resume_ms"], &normal["cycle"]), (&json!([]), &json!([]), &json!(1500.0), &json!(1)));
        assert_eq!((&early["wake"], &early["irq"], &early["asleep_ms"]), (&json!("early"), &json!("9"), &json!(12_000)));
        assert_eq!(late["wake"], "late");
        assert_eq!(fake.rtc(), None, "the alarm is off at the end");
    }

    #[test]
    fn a_slow_way_into_sleep_still_has_an_alarm() {
        // 60 s before the freeze is more than the alarm's 45 s: only the pushes keep it in the future.
        let mut fake = Fake::new("slow", &[Night::Slow]);
        assert_eq!(fake.run(1), Ok("done"));
        assert!(fake.lines[0]["asleep_ms"].as_i64().unwrap() >= 43_000);
    }

    #[test]
    fn it_ends_at_the_first_loss() {
        let mut fake = Fake::new("loss", &[Night::Broken, Night::Normal]);
        assert_eq!(fake.run(5), Ok("devices"));
        assert_eq!(fake.lines.len(), 1);
        assert_eq!(fake.lines[0]["missing"], json!(["NVMe nvme0"]));
        assert_eq!(fake.lines[0]["settings"], json!([{"name": "sys/firmware/acpi/platform_profile", "from": "balanced", "to": "performance"}]));
        assert!(fake.lines[0]["back_ms"].as_i64().unwrap() >= SETTLE_MS);
    }

    #[test]
    fn refused_and_lost_sleeps_and_a_stop() {
        let mut fake = Fake::new("refused", &[Night::Refused, Night::Normal, Night::Refused, Night::Refused]);
        assert_eq!(fake.run(9), Ok("failed"));
        assert_eq!(fake.lines.iter().map(|l| l["ok"] == true).collect::<Vec<_>>(), [false, true, false, false]);
        assert_eq!(fake.lines[0]["last_failed_dev"], "0000:01:00.0");
        assert!(fake.lines[0].get("wake").is_none());

        let mut fake = Fake::new("never", &[Night::Never]);
        assert_eq!(fake.run(2), Err("The machine did not go to sleep".into()));
        assert_eq!((fake.lines.len(), fake.rtc()), (0, None));

        let mut fake = Fake::new("stop", &[Night::Normal; 5]);
        fake.stop_after = 2;
        assert_eq!(fake.run(5), Ok("stopped"));
        assert_eq!((fake.lines.len(), fake.rtc()), (2, None));
    }

    #[test]
    fn only_a_free_alarm_that_can_wake_is_used() {
        let mut fake = Fake::new("alarm", &[Night::Normal]);
        fake.put("sys/class/rtc/rtc0/wakealarm", "5000");
        assert!(fake.run(1).unwrap_err().contains("Another program"));
        fake.put("sys/class/rtc/rtc0/wakealarm", "");
        fake.put("sys/class/rtc/rtc0/device/power/wakeup", "disabled");
        assert!(fake.run(1).is_err() && fake.lines.is_empty());
    }

    #[test]
    fn devices_are_compared_with_their_driver() {
        let fake = Fake::new("devices", &[]);
        let gpu = fake.root.join("sys/bus/pci/devices/0000:01:00.0/driver");
        std::os::unix::fs::symlink("/bus/pci/drivers/nvidia", &gpu).unwrap();
        let before = State::read(&fake.root);
        assert_eq!(before.devices, ["NVMe nvme0", "PCI 0000:01:00.0 (nvidia)", "USB 1-2 046d:c52b"]);
        fs::remove_file(gpu).unwrap();
        assert_eq!(before.missing(&State::read(&fake.root)), ["PCI 0000:01:00.0 (nvidia)"]);
    }
}
