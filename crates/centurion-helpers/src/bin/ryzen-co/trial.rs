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

use centurion_helpers::smu::advanced::Setting;
#[derive(Deserialize,Serialize)]
#[serde(untagged)]
enum Backup { Cpu(Baseline), Advanced(Setting) }

const SECONDS: i64 = 30;

#[derive(Deserialize, Serialize)]
pub(super) struct Trial {
    pub(super) id: String,
    pub(super) deadline_ms: i64,
    owner: u32,
    baseline: Backup,
    #[serde(default)]
    target: Option<Setting>,
    // Old and interrupted journals cannot be confirmed.
    #[serde(default)]
    verified_hx: bool,
    restored: Option<Value>,
}

impl Trial {
    fn can_confirm_hx(&self, now: i64, guard: &Value) -> bool {
        self.verified_hx && self.restored.is_none() && now < self.deadline_ms
            && matches!(self.baseline, Backup::Advanced(_))
            && guard["tripped"] != true
            && guard["advanced_trial"]["id"] == self.id
            && self.target.as_ref().is_some_and(|target|
                guard["advanced_trial"]["feature"] == target.name())
    }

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
    start(Backup::Cpu(baseline),None)
}

pub(super) fn advanced(params:&Map<String,Value>, apply:bool) -> Result<Value,String> {
    let _lock=helper_lock(CO_LOCK)?;
    let name=params.get("feature").and_then(Value::as_str).ok_or("Missing feature")?;
    if centurion_helpers::calibration_hold().is_some() {return Err("Calibration active".into())}
    if apply { before_write(false)?; }
    if !matches!(name,"shaper"|"igpu"|"fmax"|"ppt"|"tdc"|"edc"|"scalar"|"tctl"|"stapm"|"fast"|"slow") {
        return Err("Unknown advanced feature".into());
    }
    let old=Setting::read(name)?;
    if !apply {return Ok(json!({"ok":true,"live":old,"qualified":old.qualified(),
        "experimental_chiplet":old.experimental_chiplet(),"trial_bounds":old.trial_bounds()}))}
    if !old.qualified() {return Err("This CPU, SMU and BIOS have no validated write profile for this feature".into())}
    let expected:Setting=serde_json::from_value(params.get("expected").cloned().ok_or("Read live before applying")?)
        .map_err(|e| e.to_string())?;
    if expected!=old {
        return Ok(json!({"ok":false,"verification":"conflict","error":"Live settings changed. Read them again."}));
    }
    let target:Setting=serde_json::from_value(params.get("target").cloned().ok_or("Missing target")?)
        .map_err(|e| e.to_string())?;
    if !target.permits(&old) {return Err("Outside allowed trial limits".into())}
    if target==old {return Ok(json!({"ok":true,"unchanged":true,"live":old}))}
    if centurion_helpers::calibration_hold().is_some() {return Err("Calibration active".into())}
    old.verify()?;
    if let Some(error)=centurion_helpers::unlock::refuse(&Value::Null) {
        return Err(error["error"].as_str().unwrap_or("Locked").to_owned());
    }
    target.check_related_limits()?;
    target.preflight_write()?;
    if Setting::read(name)?!=old {
        return Ok(json!({"ok":false,"verification":"conflict","error":"Baseline changed before trial"}));
    }
    let mut trial=start(Backup::Advanced(old),Some(target.clone()))?;
    if let Err(error)=centurion_helpers::bootguard::begin_advanced(&trial.id,name) {
        clear()?;
        return Err(error);
    }
    let mut out=json!({"ok":false,"trial":trial.id,"deadline_ms":trial.deadline_ms});
    let result=if trial.expired().unwrap_or(true) {Err("Trial expired before write".into())}
        else {
            let Backup::Advanced(ref original)=trial.baseline else {unreachable!()};
            target.write().and_then(|_|target.verify_against(original))
        };
    if result.is_err() || trial.expired().unwrap_or(true) {
        let reason=result.err().unwrap_or_else(||"Trial expired".into());
        out["verification"]=json!(match reason.as_str() {
            "conflict" | "mismatch" | "clamped" => reason.as_str(),
            _ => "unavailable"
        });
        if reason=="clamped" {
            out["classification_basis"]=json!("stable intermediate value on three reads; firmware cause inferred");
        }
        out["error"]=json!(reason);
        restore(&mut trial,&mut out)?;
    } else {
        out["ok"]=json!(true);
        if target.experimental_chiplet() {
            trial.verified_hx=true;
            if let Err(error)=save(&trial) {
                out["ok"]=json!(false);
                out["error"]=json!(error);
                restore(&mut trial,&mut out)?;
                return Ok(out);
            }
        }
        out["can_keep"]=json!(trial.verified_hx);
        out["verification"]=json!("verified");
        out["live"]=json!(target);
    }
    Ok(out)
}

fn start(baseline:Backup,target:Option<Setting>)->Result<Trial,String> {
    let id = std::fs::read_to_string("/proc/sys/kernel/random/uuid")
        .map_err(|e| format!("Cannot generate trial ID: {e}"))?;
    let trial = Trial {
        id: id.trim().to_owned(),
        deadline_ms: boot_ms()? + SECONDS * 1000,
        owner: caller()?,
        baseline,
        target,
        verified_hx: false,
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
    match &trial.baseline {
        Backup::Advanced(advanced) => rollback = restore_advanced(advanced, trial.target.as_ref()),
        Backup::Cpu(baseline) => {
        match Smu::open() {
        Ok(mut smu) => baseline.restore(&mut smu, &mut rollback),
        Err(error) => rollback = json!({"state": "unknown", "rollback_verification": "unavailable",
            "rollback_detail": error}),
    }
    update_after_failure(&rollback);
        }
    }
    if matches!(trial.baseline,Backup::Advanced(_)) && rollback["rollback_verification"]=="verified" {
        if let Err(error)=centurion_helpers::bootguard::finish_advanced(&trial.id) {
            rollback=json!({"state":"unknown","rollback_verification":"guard_pending","rollback_detail":error});
        }
    }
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

/// Restores the advanced baseline only while the live value is still ours
/// (baseline, target or a partial / clamped step between them). Another
/// writer's value is reported as a conflict instead of being overwritten.
fn restore_advanced(advanced: &Setting, target: Option<&Setting>) -> Value {
    if let (Some(target), Ok(live)) = (target, Setting::read(advanced.name())) {
        if &live == advanced && advanced.verify().is_ok() {
            return json!({"state":"original","rollback_verification":"verified","rollback_detail":null});
        }
        if !live.between(advanced, target) {
            return json!({"state":"unknown","rollback_verification":"conflict",
                "rollback_detail":"Live value changed outside this trial; it was not overwritten"});
        }
    }
    let sent = advanced.restore();
    let check = advanced.verify();
    json!({"state":if check.is_ok() {"original"} else {"unknown"},
        "rollback_verification":if check.is_ok() {"verified"} else {"failed"},
        "rollback_detail":check.err().or(sent.err())})
}

/// After a successful stock reset: drop the journal unless an unverified
/// advanced trial still needs its own revert.
pub(super) fn clear_after_reset() -> Result<(), String> {
    match read() {
        Ok(Some(trial)) if !matches!(&trial.baseline,Backup::Cpu(_))
            && trial.restored.as_ref().map_or(true,|r|r["state"]!="original") => Ok(()),
        _ => clear(),
    }
}

pub(super) fn before_write(reset: bool) -> Result<(), String> {
    if let Some(mut trial) = read()? {
        if reset {
            // Stock CPU CO recovery is always possible. An advanced trial is
            // reverted first (once more if unverified), but its outcome never
            // blocks the reset of the independent per-core curve.
            if !matches!(&trial.baseline,Backup::Cpu(_))
                && trial.restored.as_ref().map_or(true,|r|r["state"]!="original") {
                let _ = restore(&mut trial,&mut json!({}));
            }
            return Ok(());
        }
        if trial.restored.is_none() && trial.expired()? {
            restore(&mut trial, &mut json!({}))?;
        }
        match trial.restored {
            None => return Err("Keep or revert the active Ryzen CO trial before applying another curve".into()),
            Some(ref rollback) if rollback["state"] != "original" => {
                return Err(if matches!(&trial.baseline,Backup::Cpu(_)) {
                    "Ryzen CO trial rollback is unverified. Revert again or reset to stock before applying"
                } else {
                    "Advanced Ryzen trial rollback is unverified. Use Revert now again or restart the computer"
                }.into());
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
        if let Backup::Advanced(original) = &trial.baseline {
            let target=trial.target.as_ref().ok_or("Missing advanced target")?;
            if !trial.verified_hx || !target.experimental_chiplet() || !target.permits(original) {
                return Err("This advanced trial must revert".into());
            }
            if centurion_helpers::calibration_hold().is_some() {return Err("Calibration active".into())}
            if let Some(error)=centurion_helpers::unlock::refuse(&Value::Null) {
                return Err(error["error"].as_str().unwrap_or("Locked").to_owned());
            }
            target.check_related_limits()?;
            target.verify()?;
            let guard=centurion_helpers::bootguard::read();
            if !trial.can_confirm_hx(boot_ms()?,&guard) {
                return Err("Trial expired or advanced trial guard changed".into());
            }
            centurion_helpers::bootguard::finish_advanced(&trial.id)?;
        } else if let Some(error)=centurion_helpers::unlock::refuse(&Value::Null) {
            // Keep cancels the automatic rollback: the same unlocked window as the write (the trial ID is world-readable).
            return Err(error["error"].as_str().unwrap_or("Locked").to_owned());
        }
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_confirm_the_verified_hx_trial_before_its_deadline() {
        let mut trial: Trial=serde_json::from_value(json!({
            "id":"one", "owner":42, "deadline_ms":30000,
            "baseline":{"ppt":75}, "target":{"ppt":70}
        })).unwrap();
        let mut guard=json!({"advanced_trial":{"id":"one","feature":"ppt"}});
        assert!(!trial.can_confirm_hx(100,&guard), "legacy or interrupted journal");
        trial.verified_hx=true;
        assert!(trial.can_confirm_hx(29999,&guard));
        assert!(!trial.can_confirm_hx(30000,&guard));
        assert!(!trial.can_confirm_hx(0,&json!({})));
        guard["advanced_trial"]["feature"]=json!("tdc");
        assert!(!trial.can_confirm_hx(0,&guard));
        guard["advanced_trial"]["feature"]=json!("ppt");
        guard["advanced_trial"]["id"]=json!("two");
        assert!(!trial.can_confirm_hx(0,&guard));
        guard["advanced_trial"]["id"]=json!("one");
        guard["tripped"]=json!(true);
        assert!(!trial.can_confirm_hx(0,&guard));
        guard["tripped"]=json!(false);
        trial.restored=Some(json!({"state":"original"}));
        assert!(!trial.can_confirm_hx(0,&guard));
    }
}
