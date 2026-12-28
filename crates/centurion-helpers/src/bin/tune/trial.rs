//! `trial_ms` on an apply: the new values stay only if someone says so in time.
//!
//! /run/centurion/tune/trial.json: {"id", "deadline_ms" (CLOCK_BOOTTIME: suspended time counts), "before": the state
//! record, "originals": [[key, file, value], ..], "stamps": {file: identity}}. Written under the tune lock once every new
//! value has been read back. It ends in one of four ways:
//!   * `tune_keep`: the file goes, the values stay;
//!   * `tune_revert`: the values and the state record from before come back;
//!   * the deadline: a detached copy of this binary (`--tune-trial-worker`) does the same, with or without a window.
//!     Every other operation does so too before its own work (`locked_mode`), so a killed worker changes nothing;
//!   * another operation wrote on top of it, or a game started: that built on the new values, so they stay.

use super::*;

const FILE: &str = "/run/centurion/tune/trial.json";
pub const WORKER_ARG: &str = "--tune-trial-worker";
pub const RANGE_MS: std::ops::RangeInclusive<u64> = 5_000..=60_000;

/// The request's `trial_ms`: None without one.
pub fn asked(req: &Value) -> Result<Option<i64>, String> {
    match &req["trial_ms"] {
        Value::Null => Ok(None),
        v => v.as_u64().filter(|ms| RANGE_MS.contains(ms)).map(|ms| Some(ms as i64))
            .ok_or_else(|| format!("trial_ms must be {} to {}", RANGE_MS.start(), RANGE_MS.end())),
    }
}

pub struct Trial { pub id: String, pub deadline_ms: i64, before: State, saved: ReplaceSnapshot }

fn decode(text: &str) -> Option<Trial> {
    let v: Value = serde_json::from_str(text).ok()?;
    let originals = v["originals"].as_array().filter(|a| a.len() <= MAX_BASELINE && a.iter().all(valid_state_entry))?.iter()
        .filter_map(|e| Some((e[0].as_str()?.to_owned(), PathBuf::from(e[1].as_str()?), e[2].as_str()?.to_owned()))).collect();
    let stamps = v["stamps"].as_object()?.iter().map(|(p, s)| (PathBuf::from(p), s.clone())).collect();
    Some(Trial {
        id: v["id"].as_str().filter(|s| !s.is_empty() && s.len() <= 64)?.to_owned(), deadline_ms: v["deadline_ms"].as_i64()?,
        before: State::decode(&v["before"].to_string()).ok()?, saved: ReplaceSnapshot { originals, stamps, ..Default::default() },
    })
}

pub fn load() -> Option<Trial> { decode(&read_root_file(FILE, 8 << 20)?) }
pub fn clear() { let _ = fs::remove_file(FILE); }

/// For `describe`: what the countdown needs. An expired trial is on its way out and is still one.
pub fn describe() -> Value { load().map_or(Value::Null, |t| json!({"id": t.id, "deadline_ms": t.deadline_ms})) }

impl Trial {
    pub fn left_ms(&self) -> i64 { self.deadline_ms - centurion_helpers::testing_knobs::boot_ms() }

    /// Puts the values and the record from before back. The reply has the rows a history record is made of.
    pub fn revert(self, st: &mut State) -> Value {
        let keys: std::collections::BTreeSet<&str> = self.saved.originals.iter().map(|(k, _, _)| k.as_str()).collect();
        let read = || -> Vec<(String, Value)> { keys.iter().map(|k| ((*k).to_owned(), json!(tune::find(k).and_then(tune::reading)))).collect() };
        let was = read();
        let mut out = rollback_replace(st, self.before.clone(), &self.saved, json!({}));
        let back = out["rolled_back"] == true;
        let failed: Vec<&str> = out["rollback_errors"].as_array().into_iter().flatten().filter_map(|e| e["key"].as_str()).collect();
        let rows: Vec<Value> = was.into_iter().zip(read()).filter(|((k, a), (_, b))| a != b || failed.contains(&k.as_str()))
            .map(|((k, a), (_, b))| json!({"ok": !failed.contains(&k.as_str()), "key": k, "restored": u64::from(a != b), "before": a, "after": b})).collect();
        out["reverted"] = json!(rows);
        out["ok"] = json!(back);
        out["trial"] = json!(self.id);
        if back { if let Some(o) = out.as_object_mut() { o.remove("error"); } }
        clear();
        out
    }
}

/// After a verified apply, still under its lock: records the way back and starts the timer. On an error nothing is armed.
pub fn arm(before: &State, saved: &ReplaceSnapshot, ms: i64) -> Result<Value, String> {
    let id = read_trimmed(Path::new("/proc/sys/kernel/random/uuid")).map_err(|e| format!("trial id: {e}"))?;
    let deadline = centurion_helpers::testing_knobs::boot_ms() + ms;
    let stamps: Map<String, Value> = saved.stamps.iter().filter_map(|(p, s)| Some((p.to_str()?.to_owned(), s.clone()))).collect();
    let body = json!({"id": id, "deadline_ms": deadline, "before": before.to_json()?, "stamps": stamps,
        "originals": saved.originals.iter().map(|(k, p, v)| json!([k, p, v])).collect::<Vec<_>>()});
    write_root_file(FILE, body.to_string().as_bytes())?;
    if let Err(e) = spawn(&id) { clear(); return Err(e); }
    Ok(json!({"id": id, "deadline_ms": deadline}))
}

fn spawn(id: &str) -> Result<(), String> {
    use std::os::unix::process::CommandExt;
    use std::process::{Command, Stdio};
    let mut worker = Command::new("/proc/self/exe");
    worker.args([WORKER_ARG, id]).env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").current_dir("/")
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    unsafe { worker.pre_exec(|| if libc::setsid() < 0 { Err(std::io::Error::last_os_error()) } else { Ok(()) }); }
    worker.spawn().map(drop).map_err(|e| format!("could not start the rollback timer: {e}"))
}

/// The timer. The way back itself is the one every locked operation takes; this only makes sure one runs in time.
pub fn worker(id: &str) -> i32 {
    if !is_root() || std::env::var_os("PKEXEC_UID").is_some() { return 1; }
    let _ = OP.set(OpInfo { op: "trial".into(), ..Default::default() });
    for _ in 0..600 {
        loop {
            let Some(left) = load().filter(|t| t.id == id).map(|t| t.left_ms()) else { return 0 };
            if left <= 0 { break; }
            std::thread::sleep(Duration::from_millis(left.min(500) as u64));
        }
        let _ = locked(|_| json!({"ok": true}));
        if load().map_or(true, |t| t.id != id) {
            let _ = tune::write_debugfs_snapshot();
            centurion_helpers::stability::record_now();
            return 0;
        }
        std::thread::sleep(Duration::from_millis(500));
    }
    1
}

/// `tune_keep` / `tune_revert`. Neither takes a value, so neither needs the PIN: the window may have locked meanwhile.
pub fn decide(req: &Value, keep: bool) -> Value {
    let Some(id) = req["id"].as_str() else { return json!({"ok": false, "error": "id must name the running trial"}) };
    locked(|st| match load().filter(|t| t.id == id) {
        None => json!({"ok": false, "ended": true, "error": "this trial has already ended"}),
        Some(_) if keep => { clear(); json!({"ok": true, "kept": true}) }
        Some(t) => t.revert(st),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_trial_is_bounded_and_needs_a_number() {
        assert_eq!(asked(&json!({})), Ok(None));
        assert_eq!(asked(&json!({"trial_ms": 20_000})), Ok(Some(20_000)));
        for bad in [json!(0), json!(4_999), json!(60_001), json!(-1), json!("20000"), json!(true)] {
            assert!(asked(&json!({"trial_ms": bad})).is_err());
        }
    }

    #[test]
    fn the_record_brings_back_state_files_and_identities() {
        let before = State { preset: Some("Desktop".into()), source: Some("manual".into()),
            baseline: vec![("vm.swappiness".into(), "/proc/sys/vm/swappiness".into(), "60".into())], ..Default::default() };
        let body = json!({"id": "x", "deadline_ms": 5, "before": before.to_json().unwrap(),
            "originals": [["vm.swappiness", "/proc/sys/vm/swappiness", "10"]], "stamps": {"/sys/a": {"dev": 1}}});
        let t = decode(&body.to_string()).unwrap();
        assert_eq!((t.id.as_str(), t.deadline_ms, t.before.preset.as_deref()), ("x", 5, Some("Desktop")));
        assert_eq!(t.before.baseline, before.baseline);
        assert_eq!(t.saved.originals[0].2, "10");
        assert_eq!(t.saved.stamps[Path::new("/sys/a")], json!({"dev": 1}));
        assert!(t.left_ms() < 0);
        // Nothing half-read: an unknown key or a damaged state record is no trial.
        let mut bad = body.clone();
        bad["originals"] = json!([["no.such.key", "/x", "1"]]);
        assert!(decode(&bad.to_string()).is_none());
        let mut bad = body;
        bad["before"] = json!({});
        assert!(decode(&bad.to_string()).is_none());
    }

    #[test]
    fn released_keys_are_known_single_and_not_also_set() {
        let keys = |v: Value, values: Value| released(&json!({"release": v}), values.as_object().unwrap(), "manual", false);
        assert_eq!(released(&json!({}), &Map::new(), "game", true), Ok(vec![]));
        assert_eq!(keys(json!(["vm.swappiness"]), json!({"vm.page_cluster": 0})), Ok(vec!["vm.swappiness".to_owned()]));
        for (r, v) in [(json!("vm.swappiness"), json!({})), (json!(["no.such.key"]), json!({})), (json!([1]), json!({})),
                       (json!(["vm.swappiness", "vm.swappiness"]), json!({})), (json!(["vm.swappiness"]), json!({"vm.swappiness": 10}))] {
            assert!(keys(r, v).is_err());
        }
        let one = json!({"release": ["vm.swappiness"]});
        assert!(released(&one, &Map::new(), "game", false).is_err() && released(&one, &Map::new(), "manual", true).is_err());
    }
}
