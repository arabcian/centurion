//! Calibration at the next boot.

use super::*;
use centurion_helpers::calctx::{BOOT_FLAG, BOOT_STATUS};
const BOOT_LOG: &str = "/var/log/centurion/calibrate-boot.log";
/// The boot calibration gives up after this long without finishing (the machine stays in use).
const BOOT_DEADLINE_S: u64 = 4 * 3600;
/// Quiet time (no keyboard/mouse/touchpad event) before a session starts.
const BOOT_IDLE_S: u64 = 300;

/// A preset's saved originals that could bias a measurement. pci.latency_timer stays out: PCIe
/// functions hardwire the register to 0, the knob is never measured, and its restore is refused
/// while the device is suspended (GPU tree / runtime PM), which left the entry behind for good.
pub(super) fn preset_baseline(st: &Value) -> bool {
    st["baseline"].as_array().is_some_and(|a| a.iter().any(|e| e[0] != "pci.latency_timer"))
}

pub(super) fn boot_status() -> String {
    if let Some(s) = std::fs::read_to_string(BOOT_STATUS).ok().filter(|s| !s.trim().is_empty()) { return s.trim().to_owned(); }
    match centurion_helpers::read_root_file(BOOT_FLAG, centurion_helpers::calctx::BOOT_FLAG_MAX).and_then(|s| serde_json::from_str::<Value>(&s).ok()) {
        Some(v) => json!({"state": "scheduled", "sessions": v["sessions"], "budget": v["budget"], "scene": v["scene"]}).to_string(),
        None => json!({"state": "none"}).to_string(),
    }
}

fn set_status(v: Value) {
    let mut v = v;
    v["t"] = json!(now());
    if centurion_helpers::secure_dir("/run/centurion").is_ok() { let _ = centurion_helpers::write_root_file(BOOT_STATUS, v.to_string().as_bytes()); }
}

/// Unix time of the last keyboard / mouse / touchpad event, watched on every /dev/input/event*
/// (plain reads: nothing is grabbed, the desktop still gets every event).
static LAST_INPUT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

fn watch_input() {
    LAST_INPUT.store(now(), Ordering::SeqCst);
    std::thread::spawn(|| loop {
        let mut files: Vec<std::fs::File> = std::fs::read_dir("/dev/input").into_iter().flatten().flatten()
            .filter(|e| e.file_name().to_string_lossy().starts_with("event"))
            .filter_map(|e| std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NONBLOCK | libc::O_CLOEXEC).open(e.path()).ok()).collect();
        let rescan = Instant::now();
        while rescan.elapsed() < Duration::from_secs(30) {
            let mut fds: Vec<libc::pollfd> = files.iter().map(|f| libc::pollfd { fd: std::os::unix::io::AsRawFd::as_raw_fd(f), events: libc::POLLIN, revents: 0 }).collect();
            if fds.is_empty() { std::thread::sleep(Duration::from_secs(5)); break; }
            let n = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, 1000) };
            if n <= 0 { continue; }
            let mut buf = [0u8; 4096];
            let mut any = false;
            for (f, p) in files.iter_mut().zip(&fds) {
                if p.revents & libc::POLLIN != 0 { while matches!(std::io::Read::read(f, &mut buf), Ok(n) if n > 0) {} any = true; }
            }
            if any { LAST_INPUT.store(now(), Ordering::SeqCst); }
        }
    });
}

/// Why a boot session cannot start now (None = go).
fn boot_blocker() -> Option<String> {
    if centurion_helpers::power::on_ac() != Some(true) { return Some("waiting for AC power".into()); }
    let idle = now().saturating_sub(LAST_INPUT.load(Ordering::SeqCst));
    if idle < BOOT_IDLE_S { return Some(format!("waiting for {} min without keyboard/mouse use ({} s so far)", BOOT_IDLE_S / 60, idle)); }
    let psi = centurion_helpers::autotune::psi_avg10(&std::fs::read_to_string("/proc/pressure/cpu").unwrap_or_default(), "some").unwrap_or(0.0);
    if psi > 10.0 { return Some(format!("waiting for a quiet machine (CPU pressure {psi:.0} %)")); }
    let st: Value = std::fs::read_to_string(TUNE_STATE).ok().and_then(|s| serde_json::from_str(&s).ok()).unwrap_or(Value::Null);
    if centurion_helpers::live_game_sessions(&st) > 0 { return Some("waiting: a game is running".into()); }
    if preset_baseline(&st) { return Some("waiting: an Optimizations preset is active (Restore originals)".into()); }
    None
}

/// `centurion-calibrate --boot-run` (the centurion-calibrate-boot service): when a boot calibration is
/// scheduled, holds scenes from boot on (the calibration hold), waits for AC and an idle machine,
/// runs the sessions as children (a key press or mouse move stops the running one cleanly; it
/// resumes after the next quiet stretch), then applies the boot preset and releases the hold.
pub(super) fn boot_run() -> i32 {
    let Some(v) = centurion_helpers::read_root_file(BOOT_FLAG, centurion_helpers::calctx::BOOT_FLAG_MAX).and_then(|s| serde_json::from_str::<Value>(&s).ok()) else { return 0 };
    // Consumed at once: a crash during it must not start it again at every boot. The taken copy
    // carries this boot's id, so it holds the boot preset during this boot only.
    let mut taken = v.clone();
    taken["boot_id"] = json!(centurion_helpers::bootguard::boot_id());
    if centurion_helpers::write_root_file(BOOT_TAKEN, taken.to_string().as_bytes()).is_err() || std::fs::remove_file(BOOT_FLAG).is_err() { return 1; }
    // One-shot: out of the boot again as soon as the schedule is taken (a crash or shutdown mid-run
    // must not leave it enabled; the next "Calibrate at next boot" adds it back).
    let unlinked = centurion_helpers::tune::service_boot(centurion_helpers::calctx::BOOT_SERVICE, false);
    // Service stop / shutdown (SIGINT from both init systems, SIGTERM): end the wait or the running
    // session cleanly instead of being killed with the hold and the taken flag left behind.
    catch_stop_signals();
    let sessions = v["sessions"].as_u64().unwrap_or(2).clamp(1, 12);
    let budget = v["budget"].as_f64().unwrap_or(15.0).clamp(5.0, 60.0);
    let scene = v["scene"].as_str().map(str::to_owned);
    let options = match centurion_helpers::caljob::option_args(&v["options"]) {
        Ok(options) => options,
        Err(e) => { eprintln!("invalid scheduled calibration options: {e}"); return 1; }
    };
    let hold = take_hold("boot calibration");
    let me = std::process::id().to_string();
    watch_input();
    let t0 = now();
    let (mut done, mut stopped) = (0u64, 0u32);
    let _ = std::fs::create_dir_all("/var/log/centurion");
    let log = |m: &str| {
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(BOOT_LOG) { let _ = writeln!(f, "[{}] {m}", now()); }
    };
    log(&format!("boot calibration: {sessions} session(s) of {budget:.0} min{}", scene.as_deref().map(|s| format!(" in scene \"{s}\"")).unwrap_or_default()));
    if !unlinked { log("could not remove the boot service from the boot (rc-update / systemctl): remove it by hand"); }
    let note_rest = |done: u64| centurion_helpers::caljob::note_rest(&format!("boot-{t0}"), &v, (sessions - done) * budget as u64);
    while done < sessions && now() - t0 < BOOT_DEADLINE_S {
        if STOP.load(Ordering::SeqCst) { break; }
        if let Some(why) = boot_blocker() {
            set_status(json!({"state": "waiting", "why": why, "done": done, "sessions": sessions, "stopped": stopped}));
            std::thread::sleep(Duration::from_secs(10));
            continue;
        }
        set_status(json!({"state": "running", "session": done + 1, "sessions": sessions, "stopped": stopped}));
        log(&format!("session {} of {sessions} starts", done + 1));
        // What stays undone if this boot does not get to it: the calibration window offers to go on.
        note_rest(done);
        let out = std::fs::OpenOptions::new().create(true).append(true).open(BOOT_LOG);
        let mut cmd = std::process::Command::new(std::env::current_exe().unwrap_or_else(|_| PathBuf::from("/usr/bin/centurion-calibrate")));
        cmd.args(["--sessions", "1", "--budget", &format!("{budget}")]).args(&options).env("CENTURION_CALIBRATE_OWNER", &me);
        if let Some(sc) = &scene { cmd.args(["--scene", sc, "--boot-scene"]); }
        if let Ok(f) = out { if let Ok(f2) = f.try_clone() { cmd.stdout(f).stderr(f2); } }
        let started = now();
        let Ok(mut child) = cmd.spawn() else { log("could not start a session"); break };
        let mut interrupted = false;
        loop {
            if let Ok(Some(_)) = child.try_wait() { break; }
            if !interrupted && LAST_INPUT.load(Ordering::SeqCst) > started {
                // Someone is using the machine: stop cleanly (the child restores and keeps what it measured).
                unsafe { libc::kill(child.id() as i32, libc::SIGINT); }
                interrupted = true;
                log("input seen: session stopped (what it measured is kept)");
            }
            if STOP.load(Ordering::SeqCst) && !interrupted { unsafe { libc::kill(child.id() as i32, libc::SIGINT); } interrupted = true; }
            std::thread::sleep(Duration::from_millis(500));
        }
        let status = child.wait().ok();
        let ok = status.is_some_and(|s| s.success());
        if STOP.load(Ordering::SeqCst) { break; }
        // Unplugged mid-session: not a failure - wait for AC (boot_blocker) and run the session again.
        if status.and_then(|s| s.code()) == Some(EXIT_POWER) { log("the power source went away during the session: waiting for AC to resume"); interrupted = true; }
        if interrupted { stopped += 1; if stopped >= 6 { log("stopped six times: giving up for this boot"); break; } continue; }
        if !ok { log("session failed (see above): giving up"); break; }
        done += 1;
        note_rest(done);
    }
    let _ = std::fs::remove_file(BOOT_TAKEN);
    // Back to the normal state: the boot preset (held this boot whether or not a session ran — the
    // deadline can pass while waiting, a session can fail), then scenes (the GUI re-applies its
    // scene when the hold goes away). Not while the service is being stopped (shutdown).
    // Same gate as the centurion-tune service: presets paused by centurion-boot-guard stay paused.
    let guard = centurion_helpers::bootguard::should_skip();
    if let Some(why) = &guard { log(&format!("boot preset not applied: boot presets are paused ({why})")); }
    if !STOP.load(Ordering::SeqCst) && guard.is_none() {
        match centurion_helpers::calctx::run_helper("tune-helper", &json!({"op": "boot"})) {
            Ok(v) => log(&format!("boot preset: {}", v["note"].as_str().or(v["error"].as_str()).unwrap_or(if v["ok"] == true { "applied" } else { "failed" }))),
            Err(e) => log(&format!("boot preset not applied: {e}")),
        }
    }
    let state = if done >= sessions { "done" } else if STOP.load(Ordering::SeqCst) { "stopped" } else { "incomplete" };
    log(&format!("boot calibration {state}: {done} of {sessions} session(s), {stopped} interrupted"));
    set_status(json!({"state": state, "done": done, "sessions": sessions, "stopped": stopped}));
    if hold { let _ = std::fs::remove_file(centurion_helpers::CALIBRATION_HOLD); }
    0
}
