//! centurion-boot-guard — keeps an unstable boot preset from crash-looping the machine.
//!
//!   centurion-boot-guard arm      (root) start of boot: arm, or trip if the last boot died armed;
//!                                  archives and clears the pstore records of the last crash
//!   centurion-boot-guard watch    (root) arm, disarm after the stable window, stay up running the
//!                                  flight recorder (flight.rs); SIGTERM = clean shutdown
//!   centurion-boot-guard disarm   (root) this boot is fine (stable window over)
//!   centurion-boot-guard shutdown (root) clean shutdown/reboot: disarm + record it (OpenRC stop)
//!   centurion-boot-guard check    exit 0 = apply presets, 1 = skip (reason on stderr) — for
//!                           systemd ExecCondition= and the OpenRC scripts
//!   centurion-boot-guard status   print the state as JSON
//!   centurion-boot-guard dgpu-awake (root) re-apply the "Keep the dGPU awake" switch if it is on
//!                           (udev 90-centurion-dgpu.rules, whenever the NVIDIA GPU appears)
//!   centurion-boot-guard reset    (root) resume the presets after a trip
//!
//! See bootguard.rs for the state machine.

use centurion_helpers::{bootguard, flight, health_history};
use std::time::{Duration, Instant};

fn fail(e: String) -> i32 { eprintln!("centurion-boot-guard: {e}"); 2 }

fn arm() -> i32 {
    centurion_helpers::legion_wmi::log_state("boot-state");
    // Mounts debugfs if nothing did, so the defaults below hold its settings too, and leaves the copy users can read.
    if let Err(e) = centurion_helpers::tune::write_debugfs_snapshot() { eprintln!("centurion-boot-guard: copy of the root-only settings not written: {e}"); }
    // Boot defaults for autotune: before TLP and before any preset service.
    if let Err(e) = centurion_helpers::defaults::capture() { eprintln!("centurion-boot-guard: boot-default snapshot failed: {e}"); }
    // Field stability: close the previous boot (an unclean end is recorded as such; a calibration run
    // that was in flight then becomes an unsafe set of the signature) and open this one.
    for m in centurion_helpers::stability::on_boot() { eprintln!("centurion-boot-guard: {m}"); }
    centurion_helpers::stability::record_now();
    // Risky settings that were being tried when the previous boot died. Before `arm`, which forgets that boot.
    for m in centurion_helpers::tunesuspect::on_boot() { eprintln!("centurion-boot-guard: {m}"); }
    // A crash's pstore records (efi-pstore: ~36 KiB of EFI variables per dump) go to the archive, freeing NVRAM.
    // Never fatal: a record that cannot be archived stays where it is.
    let ps = centurion_helpers::pstore::clear();
    if ps["ok"] != true { eprintln!("centurion-boot-guard: pstore not (fully) archived: {}", ps["error"].as_str().unwrap_or("?")); }
    match bootguard::arm() {
        Ok(v) => {
            if v["tripped"] == true {
                eprintln!("centurion-boot-guard: boot presets PAUSED — {}. Resume them in Centurion (Home).",
                          v["reason"].as_str().unwrap_or("previous boot failed"));
            }
            0
        }
        Err(e) => fail(e),
    }
}

fn watch() -> i32 {
    // Queue shutdown signals before the guard can become armed.
    let mut set: libc::sigset_t = unsafe { std::mem::zeroed() };
    unsafe {
        libc::sigemptyset(&mut set);
        for s in [libc::SIGTERM, libc::SIGINT, libc::SIGHUP] { libc::sigaddset(&mut set, s); }
        if libc::sigprocmask(libc::SIG_BLOCK, &set, std::ptr::null_mut()) != 0 {
            return fail(std::io::Error::last_os_error().to_string());
        }
    }
    let code = arm();
    if code != 0 { return code; }
    let mut disarmed = bootguard::read()["state"] != "armed";
    let mut rec = flight::Recorder::open();
    if rec.is_none() { eprintln!("centurion-boot-guard: flight recorder unavailable"); }
    let mut health = health_history::Recorder::open();
    let mut next_flight = Instant::now();
    let mut disarm_at = Instant::now() + Duration::from_secs(bootguard::WINDOW_SECS);
    loop {
        let interval = Duration::from_secs(flight::interval());
        if Instant::now() >= next_flight {
            if let Some(r) = rec.as_mut() { r.sample(); }
            next_flight = health_history::next_due(next_flight, interval, Instant::now());
        }
        let now = Instant::now();
        if !disarmed && now >= disarm_at {
            match bootguard::disarm() {
                Ok(()) => disarmed = true,
                Err(e) => { fail(e); disarm_at = Instant::now() + interval; }
            }
        }
        if let Some(history) = health.as_mut() { history.sample_if_due(disarmed); }
        // Stay up until the service is stopped: SIGTERM at shutdown is how a clean end of this
        // boot gets recorded (for the GUI's login guard). Without a recorder nothing wakes it.
        let mut wait = Duration::from_secs(86_400);
        if !disarmed { wait = wait.min(disarm_at.saturating_duration_since(now)); }
        if rec.is_some() { wait = wait.min(next_flight.saturating_duration_since(now)); }
        if let Some(history) = &health { wait = wait.min(history.wait()); }
        let ts = libc::timespec { tv_sec: wait.as_secs() as libc::time_t, tv_nsec: wait.subsec_nanos() as libc::c_long };
        if unsafe { libc::sigtimedwait(&set, std::ptr::null_mut(), &ts) } > 0 { break; }
    }
    shutdown()
}

/// Record the clean shutdown before collecting diagnostics that can take longer.
/// The reclaim and stall counters are used by AutoTune on later boots.
fn shutdown() -> i32 {
    let result = bootguard::shutdown();
    centurion_helpers::legion_wmi::log_state("shutdown-state");
    if let Err(e) = centurion_helpers::autotune::evidence_record_boot() { eprintln!("centurion-boot-guard: usage history not saved: {e}"); }
    centurion_helpers::tunesuspect::on_shutdown();
    centurion_helpers::stability::on_shutdown();
    result.map_or_else(fail, |_| 0)
}

fn main() {
    centurion_helpers::init();
    let code = match std::env::args().nth(1).as_deref() {
        Some("arm") => arm(),
        Some("watch") => watch(),
        Some("disarm") => bootguard::disarm().map_or_else(fail, |_| 0),
        Some("shutdown") => shutdown(),
        Some("check") => match bootguard::should_skip() {
            None => 0,
            Some(why) => { eprintln!("centurion-boot-guard: skipping boot presets — {why}"); 1 }
        },
        Some("status") => { println!("{}", bootguard::read()); 0 }
        Some("reset") => bootguard::reset().map_or_else(fail, |v| { println!("{v}"); 0 }),
        Some("dgpu-awake") => {
            centurion_helpers::dgpu::reapply_awake().map_or_else(fail, |()| 0)
        }
        _ => { eprintln!("usage: centurion-boot-guard arm|watch|disarm|shutdown|check|status|reset|dgpu-awake"); 2 }
    };
    std::process::exit(code);
}
