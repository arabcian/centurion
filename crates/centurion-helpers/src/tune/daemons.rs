//! System services: start and stop, and the daemons that are paused while settings are applied.

use super::*;

// ── nvidia-powerd guard ──────────────────────────────────────────────────
// nvidia-powerd (Dynamic Boost) walks every CPU's cpuid/cpufreq data and does
// not survive hot-unplugged CPUs ("malformed CPU data" / cpuid_error, NVIDIA
// bug 4782702). Its PMGR control on Blackwell laptops then hangs the GSP as
// soon as a game loads the GPU: Xid 79/119 -> Xid 154 "reboot required".
// So it is stopped before any CPU goes offline and started again once the
// offline set is back to what it was before (SMT/park both count).

pub const POWERD_MARK: &str = "/run/centurion/tune/powerd-paused.json";

/// Pids whose comm is `comm` under a /proc-like `root`.
pub(super) fn pids_by_comm(root: &Path, comm: &str) -> Vec<i32> {
    std::fs::read_dir(root).into_iter().flatten().flatten()
        .filter_map(|e| e.file_name().to_str()?.parse::<i32>().ok())
        .filter(|pid| read(&root.join(pid.to_string()).join("comm")).as_deref() == Some(comm))
        .collect()
}

/// Polls `done` for up to `ms`.
fn wait_until(ms: u64, done: impl Fn() -> bool) -> bool {
    let end = std::time::Instant::now() + std::time::Duration::from_millis(ms);
    loop {
        if done() { return true; }
        if std::time::Instant::now() >= end { return false; }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
}

fn powerd_pids() -> Vec<i32> { pids_by_comm(Path::new("/proc"), "nvidia-powerd") }
fn powerd_wait(running: bool, ms: u64) -> bool { wait_until(ms, || powerd_pids().is_empty() != running) }

// ── irqbalance ─────────────────────────────────────────────────────────────
// A running irqbalance daemon rewrites smp_affinity_list every few seconds and quietly undoes
// irq.affinity. Applying an affinity stops it (marked first, like nvidia-powerd); restoring
// irq.affinity starts it again, but only when we were the ones who stopped it.

pub const IRQBALANCE_MARK: &str = "/run/centurion/tune/irqbalance-paused.json";

pub fn irqbalance_running() -> bool { !pids_by_comm(Path::new("/proc"), "irqbalance").is_empty() }
fn irqbalance_wait(running: bool, ms: u64) -> bool { wait_until(ms, || irqbalance_running() == running) }

/// Before an IRQ affinity write. Ok(true): it ran and is stopped now (marked); Ok(false): it was not
/// running (no mark: restore will not start it). Err: still running.
pub fn irqbalance_pause() -> Result<bool, String> {
    if !irqbalance_running() { return Ok(false); }
    crate::write_root_file(IRQBALANCE_MARK, json!({"via": "service"}).to_string().as_bytes())?;
    if service_ctl("irqbalance", "stop") && irqbalance_wait(false, 3000) { return Ok(true); }
    let _ = std::fs::remove_file(IRQBALANCE_MARK);
    Err("irqbalance is running and could not be stopped: it will undo the IRQ affinity within seconds".into())
}

/// After irq.affinity is restored (or set back to "all"). Ok(true) = restarted.
pub fn irqbalance_resume() -> Result<bool, String> {
    let marked = crate::read_root_file(IRQBALANCE_MARK, 4096).is_some();
    if !marked || system_stopping() { return Ok(false); }
    resume_marked(irqbalance_running,
        || if service_ctl("irqbalance", "start") && irqbalance_wait(true, 3000) { Ok(()) } else { Err("irqbalance service did not start again".into()) },
        || { let _ = std::fs::remove_file(IRQBALANCE_MARK); })
}

/// Restart of a daemon we stopped (its mark present). The mark goes only once the daemon is seen running,
/// either already (started by someone else, or a late start of ours: never a second copy) or after `start`
/// succeeded. A failed start keeps the mark, so the next restore retries.
pub(super) fn resume_marked(running: impl Fn() -> bool, start: impl FnOnce() -> Result<(), String>, clear: impl FnOnce()) -> Result<bool, String> {
    if running() { clear(); return Ok(false); }
    start()?;
    clear();
    Ok(true)
}

fn systemctl() -> Option<PathBuf> { crate::trusted_bin(&["/usr/bin", "/bin"], "systemctl") }
fn openrc_bin(name: &str) -> Option<PathBuf> { crate::trusted_bin(&["/sbin", "/usr/sbin", "/bin", "/usr/bin"], name) }

/// `systemctl <action> <name>.service` / `rc-service <name> <action>` (name must be a plain daemon name).
pub fn service_ctl(name: &str, action: &str) -> bool {
    if !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') || !matches!(action, "start" | "stop") { return false; }
    let unit = format!("{name}.service");
    let t = std::time::Duration::from_secs(15);
    if Path::new("/run/systemd/system").is_dir() {
        systemctl().and_then(|b| run_tool(&b, &[action, &unit], t)).is_some_and(|(ok, _)| ok)
    } else if Path::new("/run/openrc").is_dir() {
        openrc_bin("rc-service").and_then(|b| run_tool(&b, &[name, action], t)).is_some_and(|(ok, _)| ok)
    } else { false }
}

/// Adds / removes a service from the boot (`rc-update add|del <name> default` /
/// `systemctl enable|disable <name>.service`). Already in the wanted state counts as success.
pub fn service_boot(name: &str, on: bool) -> bool {
    if !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') { return false; }
    let unit = format!("{name}.service");
    let t = std::time::Duration::from_secs(15);
    if Path::new("/run/systemd/system").is_dir() {
        systemctl().and_then(|b| run_tool(&b, &[if on { "enable" } else { "disable" }, &unit], t)).is_some_and(|(ok, _)| ok)
    } else if Path::new("/run/openrc").is_dir() {
        let linked = Path::new("/etc/runlevels/default").join(name).exists();
        if linked == on { return true; }
        openrc_bin("rc-update")
            .and_then(|b| run_tool(&b, &[if on { "add" } else { "del" }, name, "default"], t)).is_some_and(|(ok, _)| ok)
    } else { false }
}

/// True for a hot-plug write that takes CPUs offline (park "0", SMT "off").
pub fn offlines_cpus(key: &str, data: &str) -> bool {
    is_hotplug(key) && matches!(data, "0" | "off" | "forceoff")
}

/// Shutdown/reboot in progress: never (re)start a daemon then.
fn system_stopping() -> bool {
    if let Some(l) = read(Path::new("/run/openrc/softlevel")) { return l == "shutdown" || l == "reboot"; }
    if Path::new("/run/systemd/system").is_dir() {
        return systemctl().and_then(|b| run_tool(&b, &["is-system-running"], std::time::Duration::from_secs(5)))
            .is_some_and(|(_, out)| out.trim() == "stopping");
    }
    false
}

fn powerd_mark(exe: &str, via: &str, offline: &[usize]) -> Result<(), String> {
    crate::write_root_file(POWERD_MARK, json!({"exe": exe, "via": via, "offline": offline}).to_string().as_bytes())
}

/// Call before writes that take CPUs offline. Ok(true): it was running and is
/// stopped now. Err: still running, the caller must not offline anything.
pub fn powerd_pause() -> Result<bool, String> {
    let pids = powerd_pids();
    if pids.is_empty() { return Ok(false); }
    let exe = std::fs::read_link(format!("/proc/{}/exe", pids[0])).map(|p| p.display().to_string()).unwrap_or_default();
    let offline = offline_cpus();
    // Marked before it is touched: a powerd stopped without a mark would never come back.
    powerd_mark(&exe, "exe", &offline)?;
    // Service first, so a supervisor does not respawn it; plain signals otherwise.
    if service_ctl("nvidia-powerd", "stop") && powerd_wait(false, 3000) {
        powerd_mark(&exe, "service", &offline)?;
        return Ok(true);
    }
    for pid in powerd_pids() { unsafe { libc::kill(pid, libc::SIGTERM); } }
    if powerd_wait(false, 3000) { return Ok(true); }
    for pid in powerd_pids() { unsafe { libc::kill(pid, libc::SIGKILL); } }
    if powerd_wait(false, 2000) { return Ok(true); }
    let _ = std::fs::remove_file(POWERD_MARK);
    Err("nvidia-powerd could not be stopped".into())
}

/// Call after hot-plug writes. Restarts nvidia-powerd once no CPU beyond the
/// ones already offline at pause time is offline. Ok(true) = restarted.
pub fn powerd_resume() -> Result<bool, String> {
    let Some(v) = crate::read_root_file(POWERD_MARK, 4096).and_then(|s| serde_json::from_str::<Value>(&s).ok()) else { return Ok(false) };
    let before: Vec<usize> = v["offline"].as_array().map(|a| a.iter().filter_map(|x| x.as_u64().map(|n| n as usize)).collect()).unwrap_or_default();
    if !offline_cpus().iter().all(|c| before.contains(c)) || system_stopping() { return Ok(false); }
    let clear = || { let _ = std::fs::remove_file(POWERD_MARK); };
    if v["via"] == "service" {
        return resume_marked(|| !powerd_pids().is_empty(),
            || if service_ctl("nvidia-powerd", "start") && powerd_wait(true, 3000) { Ok(()) } else { Err("nvidia-powerd service did not start again".into()) },
            clear);
    }
    // Not started by a service manager we know: relaunch the same binary, detached.
    let exe = PathBuf::from(v["exe"].as_str().unwrap_or(""));
    if powerd_pids().is_empty() && (!exe.is_absolute() || !crate::trusted_path(&exe)) {
        // No retry can succeed: drop the mark with the error.
        clear();
        return Err("nvidia-powerd could not be restarted (untrusted or unknown binary)".into());
    }
    resume_marked(|| !powerd_pids().is_empty(), || {
        use std::os::unix::process::CommandExt;
        let mut cmd = std::process::Command::new(&exe);
        cmd.env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").current_dir("/")
            .stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
        unsafe { cmd.pre_exec(|| { libc::setsid(); Ok(()) }); }
        cmd.spawn().map_err(|e| format!("nvidia-powerd: {e}"))?;
        if powerd_wait(true, 3000) { Ok(()) } else { Err("nvidia-powerd was started but is not running yet".into()) }
    }, clear)
}
