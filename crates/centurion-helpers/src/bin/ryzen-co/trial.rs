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
enum Backup { Cpu(Baseline), Advanced(Setting), Group(preset::Plan) }

#[path = "preset.rs"]
pub(super) mod preset;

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
            && matches!(self.baseline, Backup::Advanced(_) | Backup::Group(_))
            && guard["tripped"] != true
            && guard["advanced_trial"]["id"] == self.id
            && match &self.baseline {
                Backup::Group(_) => guard["advanced_trial"]["feature"] == "preset",
                _ => self.target.as_ref().is_some_and(|t| guard["advanced_trial"]["feature"] == t.name()),
            }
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
        Backup::Group(plan) => rollback = plan.rollback(),
        Backup::Advanced(advanced) => rollback = restore_advanced(advanced, trial.target.as_ref(), None),
        Backup::Cpu(baseline) => {
        match Smu::open() {
        Ok(mut smu) => baseline.restore(&mut smu, &mut rollback),
        Err(error) => rollback = json!({"state": "unknown", "rollback_verification": "unavailable",
            "rollback_detail": error}),
    }
    update_after_failure(&rollback);
        }
    }
    if !matches!(trial.baseline,Backup::Cpu(_)) && rollback["rollback_verification"]=="verified" {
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
/// (baseline, target or a partial / clamped step between them). Never write
/// without a readable value and a known target establishing trial ownership.
fn restore_advanced(advanced: &Setting, target: Option<&Setting>, mode: Option<&str>) -> Value {
    restore_in_mode(
        advanced, target, mode,
        centurion_helpers::calctx::current_profile,
        || advanced.check_related_limits(),
        || Setting::read(advanced.name()),
        || advanced.restore(),
        || advanced.verify(),
        |ms| std::thread::sleep(std::time::Duration::from_millis(ms)),
    )
}

/// The trial's power mode, that mode's key policy and the related limits are checked before anything is
/// read, and again right before the write and the verification.
#[allow(clippy::too_many_arguments)]
fn restore_in_mode(
    advanced: &Setting, target: Option<&Setting>, mode: Option<&str>,
    profile: impl Fn() -> Option<String>,
    related: impl Fn() -> Result<(), String>,
    read: impl FnMut() -> Result<Setting, String>,
    mut restore: impl FnMut() -> Result<(), String>,
    mut verify: impl FnMut() -> Result<(), String>,
    wait: impl FnMut(u64),
) -> Value {
    let policy = || {
        let mode = mode.ok_or("Legacy trial has no recorded power mode")?;
        use centurion_helpers::calctx;
        if !calctx::advanced_mode(mode, profile().as_deref())
            || !calctx::advanced_key_allowed(mode, advanced.name()) {
            return Err("Power mode no longer matches the trial".into());
        }
        related()
    };
    if let Err(error) = policy() {
        return json!({"state":"unknown","rollback_verification":"conflict","rollback_detail":error});
    }
    restore_advanced_with(advanced, target, read,
        || { policy()?; restore() }, || { policy()?; verify() }, wait)
}

fn restore_advanced_with(
    advanced: &Setting, target: Option<&Setting>,
    mut read: impl FnMut() -> Result<Setting, String>,
    mut restore: impl FnMut() -> Result<(), String>,
    mut verify: impl FnMut() -> Result<(), String>,
    mut wait: impl FnMut(u64),
) -> Value {
    let mut live = read();
    for ms in [50, 100] {
        if live.is_ok() { break; }
        wait(ms);
        live = read();
    }
    let live = match live {
        Ok(value) => value,
        Err(error) => return json!({"state":"unknown","rollback_verification":"unavailable",
            "rollback_detail":format!("Live value unreadable after three attempts; no rollback write: {error}")}),
    };
    if &live == advanced {
        // A value already at baseline needs no write. If verification fails,
        // keep the recovery journal rather than overwriting a possible change.
        return match verify() {
            Ok(()) => json!({"state":"original","rollback_verification":"verified","rollback_detail":null}),
            Err(error) => json!({"state":"unknown","rollback_verification":"failed",
                "rollback_detail":format!("Baseline could not be verified; no rollback write: {error}")}),
        };
    }
    let Some(target) = target else {
        return json!({"state":"unknown","rollback_verification":"conflict",
            "rollback_detail":"Trial target missing; live value ownership unknown; no rollback write"});
    };
    if !live.between(advanced, target) {
        return json!({"state":"unknown","rollback_verification":"conflict",
            "rollback_detail":"Live value changed outside this trial; it was not overwritten"});
    }
    let sent = restore();
    let check = verify();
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
    let Some(mut trial) = read()?.filter(|trial| trial.owner == owner && params.get("trial").and_then(Value::as_str) == Some(trial.id.as_str())) else {
        // The journal is gone: a stock reset (allowed during a trial) or an earlier Keep closed it.
        return Ok(json!({"ok": false, "trial_missing": true, "error": "No matching Ryzen CO trial"}));
    };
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
        if matches!(trial.baseline, Backup::Group(_)) {
            if let Some(error)=centurion_helpers::unlock::refuse(&Value::Null) {
                return Err(error["error"].as_str().unwrap_or("Locked").to_owned());
            }
            let approve = params.get("approve_preset")==Some(&Value::Bool(true));
            let warning = preset::finish(&trial, approve)?;
            return Ok(json!({"ok":true,"kept":true,"approved":approve && warning.is_none(),"approval_warning":warning}));
        }
        // Legacy trials have no power-mode binding. Keep is forbidden; rollback also fails closed until reboot.
        if matches!(trial.baseline, Backup::Advanced(_)) {return Err("Revert the previous advanced trial first".into())}
        if let Some(error)=centurion_helpers::unlock::refuse(&Value::Null) {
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


    // Injectable I/O makes the rollback policy testable without SMU hardware.
    fn simulate_advanced(
        reads: Vec<Result<Setting, String>>, target: Option<Setting>,
        verification: Result<(), String>, write_result: Result<(), String>,
    ) -> (Value, usize, usize, Vec<u64>) {
        let mut reads = reads.into_iter();
        let mut writes = 0;
        let mut checks = 0;
        let mut waits = Vec::new();
        let result = restore_advanced_with(
            &Setting::Ppt(75), target.as_ref(),
            || reads.next().expect("unexpected read"),
            || { writes += 1; write_result.clone() },
            || { checks += 1; verification.clone() },
            |ms| waits.push(ms),
        );
        (result, writes, checks, waits)
    }

    #[test]
    fn legacy_trial_without_power_mode_fails_closed() {
        // No recorded mode: refused before any read or write (no SMU access in this test).
        let r = restore_advanced(&Setting::Ppt(75), Some(&Setting::Ppt(70)), None);
        assert_eq!(r["state"], "unknown");
        assert_eq!(r["rollback_verification"], "conflict");
        assert_eq!(r["rollback_detail"], "Legacy trial has no recorded power mode");
    }

    #[test]
    fn rollback_needs_the_trials_power_mode_and_limits() {
        // PPT 75 -> 70 tried in Performance, 72 live. `modes`: the profile at each check, the last one repeats.
        let run = |mode: &str, modes: &[&str], related: Result<(), String>| {
            let (checks, writes, reads) = (std::cell::Cell::new(0), std::cell::Cell::new(0), std::cell::Cell::new(0));
            let r = restore_in_mode(&Setting::Ppt(75), Some(&Setting::Ppt(70)), Some(mode),
                || { let i = checks.replace(checks.get() + 1); Some(modes[i.min(modes.len() - 1)].to_owned()) },
                || related.clone(),
                || { reads.set(reads.get() + 1); Ok(Setting::Ppt(72)) },
                || { writes.set(writes.get() + 1); Ok(()) }, || Ok(()), |_| {});
            (r["rollback_verification"].as_str().unwrap().to_owned(), r["state"] == "original", reads.get(), writes.get())
        };
        assert_eq!(run("performance", &["performance"], Ok(())), ("verified".into(), true, 1, 1));
        // The mode changed, or PPT is not a key of the mode (Custom): nothing is read or written.
        assert_eq!(run("performance", &["custom"], Ok(())), ("conflict".into(), false, 0, 0));
        assert_eq!(run("custom", &["custom"], Ok(())), ("conflict".into(), false, 0, 0));
        assert_eq!(run("performance", &["performance"], Err("PPT above fast".into())), ("conflict".into(), false, 0, 0));
        // It changed between the read and the write: still no write, and the trial stays unverified.
        assert_eq!(run("performance", &["performance", "custom"], Ok(())), ("failed".into(), false, 1, 0));
    }

    #[test]
    fn rollback_unreadable_never_writes() {
        let (r, writes, checks, waits) = simulate_advanced(
            vec![Err("offline".into()); 3], Some(Setting::Ppt(70)), Ok(()), Ok(()));
        assert_eq!(r["state"], "unknown");
        assert_eq!(r["rollback_verification"], "unavailable");
        assert_eq!((writes, checks, waits), (0, 0, vec![50, 100]));
    }

    #[test]
    fn rollback_transient_read_failure_recovers_owned_value() {
        let (r, writes, checks, waits) = simulate_advanced(
            vec![Err("busy".into()), Ok(Setting::Ppt(72))], Some(Setting::Ppt(70)), Ok(()), Ok(()));
        assert_eq!(r["state"], "original");
        assert_eq!((writes, checks, waits), (1, 1, vec![50]));
    }

    #[test]
    fn rollback_external_change_never_writes() {
        let (r, writes, checks, _) = simulate_advanced(
            vec![Ok(Setting::Ppt(80))], Some(Setting::Ppt(70)), Ok(()), Ok(()));
        assert_eq!(r["rollback_verification"], "conflict");
        assert_eq!((writes, checks), (0, 0));
    }

    #[test]
    fn rollback_missing_legacy_target_never_overwrites() {
        let (r, writes, checks, _) = simulate_advanced(
            vec![Ok(Setting::Ppt(70))], None, Ok(()), Ok(()));
        assert_eq!(r["rollback_verification"], "conflict");
        assert_eq!((writes, checks), (0, 0));
    }

    #[test]
    fn rollback_already_at_baseline_only_verifies() {
        for target in [None, Some(Setting::Ppt(70))] {
            let (r, writes, checks, _) = simulate_advanced(
                vec![Ok(Setting::Ppt(75))], target, Ok(()), Ok(()));
            assert_eq!(r["rollback_verification"], "verified");
            assert_eq!((writes, checks), (0, 1));
        }
    }

    #[test]
    fn rollback_baseline_verification_failure_never_writes() {
        let (r, writes, checks, _) = simulate_advanced(
            vec![Ok(Setting::Ppt(75))], Some(Setting::Ppt(70)), Err("conflict".into()), Ok(()));
        assert_eq!(r["state"], "unknown");
        assert_eq!((writes, checks), (0, 1));
    }

    #[test]
    fn rollback_failed_readback_remains_pending() {
        let (r, writes, checks, _) = simulate_advanced(
            vec![Ok(Setting::Ppt(70))], Some(Setting::Ppt(70)), Err("mismatch".into()), Err("write failed".into()));
        assert_eq!(r["state"], "unknown");
        assert_eq!(r["rollback_verification"], "failed");
        assert_eq!((writes, checks), (1, 1));
    }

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
