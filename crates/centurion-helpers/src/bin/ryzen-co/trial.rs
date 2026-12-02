//! Boot-local recovery, independent of the GUI and its pkexec pipe.
use super::{curve::Baseline, update_after_failure, Smu};
use centurion_helpers::calctx::{CO_LOCK, CO_TRIAL};
use centurion_helpers::{helper_lock, read_root_file, watchdog, wlog, write_root_file};
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
use std::ffi::OsStr;
use std::io;
use std::os::unix::process::CommandExt;
use std::process::{Command, Stdio};

const SECONDS: i64 = 30;

#[derive(Deserialize, Serialize)]
pub(super) struct Trial {
    pub(super) id: String,
    pub(super) deadline_ms: i64,
    owner: u32,
    baseline: Baseline,
    restored: Option<Value>,
}

impl Trial {
    pub(super) fn expired(&self) -> Result<bool, String> {
        Ok(boot_ms()? >= self.deadline_ms)
    }
}

fn boot_ms() -> Result<i64, String> {
    let mut time = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    if unsafe { libc::clock_gettime(libc::CLOCK_BOOTTIME, &mut time) } != 0 {
        return Err(format!("Cannot read boot clock: {}", io::Error::last_os_error()));
    }
    Ok(time.tv_sec * 1000 + time.tv_nsec / 1_000_000)
}

fn caller() -> Result<u32, String> {
    match std::env::var("PKEXEC_UID") {
        Ok(uid) => uid.parse().map_err(|_| "Invalid pkexec caller".into()),
        Err(std::env::VarError::NotPresent) => Ok(0),
        Err(e) => Err(e.to_string()),
    }
}

fn read() -> Result<Option<Trial>, String> {
    match std::fs::symlink_metadata(CO_TRIAL) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(format!("{CO_TRIAL}: {e}")),
        Ok(_) => {}
    }
    let data = read_root_file(CO_TRIAL, 64 * 1024).ok_or("Invalid Ryzen CO trial file")?;
    serde_json::from_str(&data).map(Some).map_err(|e| format!("Invalid Ryzen CO trial: {e}"))
}

fn save(trial: &Trial) -> Result<(), String> {
    let bytes = serde_json::to_vec(trial).map_err(|e| e.to_string())?;
    write_root_file(CO_TRIAL, &bytes)
}

pub(super) fn clear() -> Result<(), String> {
    match std::fs::remove_file(CO_TRIAL) {
        Ok(()) => Ok(()),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(format!("{CO_TRIAL}: {e}")),
    }
}

pub(super) fn arm(baseline: Baseline) -> Result<Trial, String> {
    let id = std::fs::read_to_string("/proc/sys/kernel/random/uuid")
        .map_err(|e| format!("Cannot generate trial ID: {e}"))?;
    let trial = Trial {
        id: id.trim().to_owned(),
        deadline_ms: boot_ms()? + SECONDS * 1000,
        owner: caller()?,
        baseline,
        restored: None,
    };
    let mut worker = Command::new("/proc/self/exe");
    worker.args(["--trial-worker", &trial.id, &trial.deadline_ms.to_string()])
        .env_clear().current_dir("/")
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    unsafe {
        worker.pre_exec(|| {
            if libc::setsid() < 0 { return Err(io::Error::last_os_error()); }
            Ok(())
        });
    }
    // The child has to take our CO lock before it can see the journal. If
    // either operation fails, the caller refuses the write.
    worker.spawn().map_err(|e| format!("Could not start Ryzen CO rollback worker: {e}"))?;
    save(&trial)?;
    Ok(trial)
}

pub(super) fn restore(trial: &mut Trial, out: &mut Value) -> Result<(), String> {
    let mut rollback = json!({});
    match Smu::open() {
        Ok(mut smu) => trial.baseline.restore(&mut smu, &mut rollback),
        Err(error) => rollback = json!({"state": "unknown", "rollback_verification": "unavailable",
            "rollback_detail": error}),
    }
    update_after_failure(&rollback);
    wlog::log("Ryzen CO trial", &format!("rollback {} {}", rollback["rollback_verification"],
        rollback["rollback_detail"].as_str().unwrap_or("")));
    out.as_object_mut().unwrap().extend(rollback.as_object().unwrap().clone());
    trial.restored = Some(rollback);
    if let Err(error) = save(trial) {
        out["note"] = json!(format!("Could not record trial completion: {error}"));
        wlog::log("Ryzen CO trial", &error);
        return Err(error);
    }
    Ok(())
}

pub(super) fn before_write(reset: bool) -> Result<(), String> {
    if reset { return Ok(()); }
    if let Some(mut trial) = read()? {
        if trial.restored.is_none() && trial.expired()? {
            restore(&mut trial, &mut json!({}))?;
        }
        match trial.restored {
            None => return Err("Keep or revert the active Ryzen CO trial before applying another curve".into()),
            Some(ref rollback) if rollback["state"] != "original" => {
                return Err("Ryzen CO trial rollback is unverified. Revert again or reset to stock before applying".into());
            }
            _ => {}
        }
    }
    Ok(())
}

pub(super) fn control(op: &str, params: &Map<String, Value>) -> Result<Value, String> {
    let owner = caller()?;
    let _lock = helper_lock(CO_LOCK)?;
    let mut trial = read()?.filter(|trial| trial.owner == owner && params.get("trial").and_then(Value::as_str) == Some(trial.id.as_str()))
        .ok_or("No matching Ryzen CO trial")?;
    let expired = trial.expired()?;
    let mut out = trial.restored.clone().unwrap_or_else(|| json!({}));
    if (op == "trial_revert" && out["state"] != "original") || (expired && trial.restored.is_none()) {
        let _ = restore(&mut trial, &mut out);
    }
    if trial.restored.is_some() {
        out["ok"] = json!(out["state"] == "original" && op != "trial_keep");
        if op == "trial_keep" {
            out["error"] = json!("The trial has already ended");
        } else if out["ok"] != true {
            out["error"] = json!("Previous Ryzen curve could not be verified after rollback");
        }
        return Ok(out);
    }
    if op == "trial_keep" {
        clear()?;
        return Ok(json!({"ok": true, "kept": true}));
    }
    Ok(json!({"ok": true, "trial": trial.id, "deadline_ms": trial.deadline_ms}))
}

pub(super) fn worker(id: &OsStr, deadline: &OsStr) -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 || std::env::var_os("PKEXEC_UID").is_some() {
        return Err("Internal Ryzen CO operation".into());
    }
    let deadline: i64 = deadline.to_str().and_then(|value| value.parse().ok()).ok_or("Invalid Ryzen CO trial deadline")?;
    if !(0..=boot_ms()? + SECONDS * 1000).contains(&deadline) {
        return Err("Invalid Ryzen CO trial deadline".into());
    }
    let until = libc::timespec {
        tv_sec: deadline / 1000,
        tv_nsec: (deadline % 1000) * 1_000_000,
    };
    loop {
        // Include suspend time and use the same deadline as Keep and the UI.
        let result = unsafe {
            libc::clock_nanosleep(libc::CLOCK_BOOTTIME, libc::TIMER_ABSTIME, &until, std::ptr::null_mut())
        };
        match result {
            0 => break,
            libc::EINTR => continue,
            errno => return Err(format!("Ryzen CO trial timer: {}", io::Error::from_raw_os_error(errno))),
        }
    }

    watchdog(240);
    // A wedged in-flight apply can hold the lock until its own watchdog.
    let mut lock = helper_lock(CO_LOCK);
    for _ in 0..3 {
        if lock.is_ok() { break; }
        lock = helper_lock(CO_LOCK);
    }
    let _lock = lock?;
    if let Some(mut trial) = read()?.filter(|trial| {
        id == OsStr::new(&trial.id) && trial.deadline_ms == deadline && trial.restored.is_none()
    }) {
        restore(&mut trial, &mut json!({}))?;
    }
    Ok(())
}
