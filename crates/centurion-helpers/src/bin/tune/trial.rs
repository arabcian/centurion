//! `trial_ms` on an apply: risky values stay only if someone says so in time.
//!
//! /run/centurion/tune/trial.json: {"id", "deadline_ms" (CLOCK_BOOTTIME: suspended time counts), "keys": the settings on
//! trial, "values": [[key, value], ..] the risky ones among them, "before": the state record, "originals": [[key, file,
//! value], ..], "stamps": {file: identity}}. Written under the tune lock BEFORE the first value, so a helper that dies
//! half-way is taken back like everything else. It ends in one of three ways:
//!   * `tune_keep`: the file goes, the values stay and count as confirmed on this computer (tunesuspect). It takes the PIN:
//!     when the window locks in the middle, unlocking in time or the old values are the two ways on;
//!   * `tune_revert`: the values and what the state record said about them before come back;
//!   * the deadline: a detached copy of this binary (`--tune-trial-worker`) does the same, with or without a window.
//!     Every other operation does so too before its own work (`locked_mode`), so a killed worker changes nothing. An
//!     operation that writes (ENDED_BY) does not even wait for the deadline.
//!
//! When not everything could be written back, the file stays with "tries" and "retry_ms" (CLOCK_BOOTTIME), and the same
//! way back is taken again after each of RETRY_MS. Until then an ENDED_BY operation is refused, and nothing can be kept.

use super::*;

const FILE: &str = "/run/centurion/tune/trial.json";
pub const WORKER_ARG: &str = "--tune-trial-worker";
/// Operations that write settings of their own: they take a running trial back first.
pub const ENDED_BY: &[&str] = &["apply", "apply_preset", "apply_scene_preset", "restore", "restore_keys", "restore_defaults", "boot", "calibrate_now"];
/// The waits between the attempts to take a trial back. After the last one the values stay, named in the risk record.
const RETRY_MS: [i64; 6] = [1_000, 2_000, 4_000, 8_000, 15_000, 30_000];
pub const RANGE_MS: std::ops::RangeInclusive<u64> = 5_000..=60_000;

/// The request's `trial_ms`: None without one.
pub fn asked(req: &Value) -> Result<Option<i64>, String> {
    match &req["trial_ms"] {
        Value::Null => Ok(None),
        v => v.as_u64().filter(|ms| RANGE_MS.contains(ms)).map(|ms| Some(ms as i64))
            .ok_or_else(|| format!("trial_ms must be {} to {}", RANGE_MS.start(), RANGE_MS.end())),
    }
}

pub struct Trial { pub id: String, pub deadline_ms: i64, retry_ms: Option<i64>, pub keys: Vec<String>, values: Vec<(String, String)>, before: State, saved: ReplaceSnapshot }

fn decode(text: &str) -> Option<Trial> {
    let v: Value = serde_json::from_str(text).ok()?;
    let originals = v["originals"].as_array().filter(|a| a.len() <= MAX_BASELINE && a.iter().all(valid_state_entry))?.iter()
        .filter_map(|e| Some((e[0].as_str()?.to_owned(), PathBuf::from(e[1].as_str()?), e[2].as_str()?.to_owned()))).collect();
    let keys = v["keys"].as_array()?.iter().map(|k| k.as_str().filter(|k| tune::find(k).is_some()).map(str::to_owned)).collect::<Option<_>>()?;
    let values = v["values"].as_array()?.iter().map(|e| Some((e[0].as_str()?.to_owned(), e[1].as_str()?.to_owned()))).collect::<Option<_>>()?;
    let stamps = v["stamps"].as_object()?.iter().map(|(p, s)| (PathBuf::from(p), s.clone())).collect();
    Some(Trial {
        id: v["id"].as_str().filter(|s| !s.is_empty() && s.len() <= 64)?.to_owned(), deadline_ms: v["deadline_ms"].as_i64()?, retry_ms: v["retry_ms"].as_i64(), keys, values,
        before: State::decode(&v["before"].to_string()).ok()?, saved: ReplaceSnapshot { originals, stamps, ..Default::default() },
    })
}

pub fn load() -> Option<Trial> { decode(&read_root_file(FILE, 8 << 20)?) }
pub fn clear() { let _ = fs::remove_file(FILE); }

/// For `describe`: what the countdown needs. An expired trial is on its way out and is still one.
pub fn describe() -> Value { load().map_or(Value::Null, |t| json!({"id": t.id, "deadline_ms": t.deadline_ms, "keys": t.keys})) }

impl Trial {
    pub fn left_ms(&self) -> i64 { self.deadline_ms - centurion_helpers::testing_knobs::boot_ms() }

    /// Until its values go back by themselves: at the deadline, or at the next attempt.
    pub fn due_in_ms(&self) -> i64 { self.retry_ms.unwrap_or(self.deadline_ms) - centurion_helpers::testing_knobs::boot_ms() }

    /// Puts the values of the trial back, with what the record said about them. What happened to other settings meanwhile
    /// (the pressure guard may have taken some back) stays. The reply has the rows a history record is made of.
    pub fn revert(self, st: &mut State) -> Value {
        let expired = self.left_ms() <= 0;
        let keys: std::collections::BTreeSet<&str> = self.saved.originals.iter().map(|(k, _, _)| k.as_str()).collect();
        let read = || -> Vec<(String, Value)> { keys.iter().map(|k| ((*k).to_owned(), json!(tune::find(k).and_then(tune::reading)))).collect() };
        let was = read();
        let before = merged(st, self.before.clone(), &self.saved);
        let mut out = rollback_replace(st, before, &self.saved, json!({}));
        let back = out["rolled_back"] == true;
        if back && !st.baseline.iter().any(|(k, _, _)| k.starts_with("irq.")) { let _ = tune::irqbalance_resume(); }
        let failed: Vec<&str> = out["rollback_errors"].as_array().into_iter().flatten().filter_map(|e| e["key"].as_str()).collect();
        let rows: Vec<Value> = was.into_iter().zip(read()).filter(|((k, a), (_, b))| a != b || failed.contains(&k.as_str()))
            .map(|((k, a), (_, b))| {
                let stuck = failed.contains(&k.as_str());
                let mut row = json!({"ok": !stuck, "key": k, "restored": u64::from(a != b), "before": a, "after": b});
                let code = if stuck { Some(Code::RestoreFailed) } else { expired.then_some(Code::TrialExpired) };
                if let Some(code) = code { row["code"] = json!(code.as_str()); row["tried"] = a; row["now"] = b; }
                row
            }).collect();
        out["reverted"] = json!(rows);
        out["ok"] = json!(back);
        out["trial"] = json!(self.id);
        if back { if let Some(o) = out.as_object_mut() { o.remove("error"); } }
        end(back);
        out
    }
}

/// The state record after a trial: `before` for the files of the trial and the preset, `now` for everything else.
fn merged(now: &State, before: State, saved: &ReplaceSnapshot) -> State {
    let tried: std::collections::HashSet<&PathBuf> = saved.originals.iter().map(|(_, p, _)| p).collect();
    let mut st = now.clone();
    let gone = |p: &PathBuf| tried.contains(p) && !before.has(p);
    st.baseline.retain(|(_, p, _)| !gone(p));
    st.storage_stamps.retain(|p, _| !gone(p));
    for (k, p, v) in &before.baseline {
        if !tried.contains(p) || st.has(p) { continue; }
        if let Some(stamp) = before.storage_stamps.get(p) { st.storage_stamps.insert(p.clone(), stamp.clone()); }
        if let Some(o) = before.origins.get(k) { st.origins.insert(k.clone(), o.clone()); }
        st.baseline.push((k.clone(), p.clone(), v.clone()));
    }
    (st.preset, st.partial, st.source) = (before.preset, before.partial, before.source);
    st
}

/// Names the risky values on the disk, records the way back and starts the timer, all before the first write. On an error
/// nothing is armed. Returns the id.
pub fn start(before: &State, saved: &ReplaceSnapshot, rows: &[Planned], keys: Vec<String>, ms: i64) -> Result<String, String> {
    let risky: Vec<&Planned> = rows.iter().filter(|r| Gate::risky(r)).collect();
    let id = read_trimmed(Path::new("/proc/sys/kernel/random/uuid")).map_err(|e| format!("trial id: {e}"))?;
    let stamps: Map<String, Value> = saved.stamps.iter().filter_map(|(p, s)| Some((p.to_str()?.to_owned(), s.clone()))).collect();
    let body = json!({"id": id, "deadline_ms": centurion_helpers::testing_knobs::boot_ms() + ms, "before": before.to_json()?, "stamps": stamps,
        "keys": keys, "values": risky.iter().map(|r| json!([r.t.key, r.value])).collect::<Vec<_>>(),
        "originals": saved.originals.iter().map(|(k, p, v)| json!([k, p, v])).collect::<Vec<_>>()});
    if !risky.is_empty() {
        // A damaged record confirms nothing; the new one starts with this trial.
        let mut record = risk_record().unwrap_or_default();
        record.trying = Some(tunesuspect::Trying { boot: centurion_helpers::bootguard::boot_id(), t: receipt_time().unwrap_or(0),
            keys: risky.iter().map(|r| (r.t.key.to_owned(), tune::reading(r.t).unwrap_or_default(), r.value.clone())).collect() });
        record.save().map_err(|e| format!("a risky value is not tried without a record of it: {e}"))?;
    }
    if let Err(e) = write_root_file(FILE, body.to_string().as_bytes()).and_then(|()| spawn(&id)) { end(true); return Err(e); }
    Ok(id)
}

/// Everything reads back as it should: the time to answer starts now. Returns what the window needs.
pub fn extend(id: &str, ms: i64) -> Value {
    let deadline = centurion_helpers::testing_knobs::boot_ms() + ms;
    let longer = || {
        let mut v: Value = serde_json::from_str(&read_root_file(FILE, 8 << 20)?).ok()?;
        v["deadline_ms"] = json!(deadline);
        write_root_file(FILE, v.to_string().as_bytes()).ok()
    };
    // Otherwise the first deadline stands, and describe has the file's.
    let _ = longer();
    match load() {
        Some(t) => json!({"id": id, "deadline_ms": t.deadline_ms, "keys": t.keys}),
        None => json!({"id": id, "deadline_ms": deadline}),
    }
}

/// Leaves the trial for another attempt. False when there was the last one.
fn postpone() -> bool {
    let Some(mut v) = read_root_file(FILE, 8 << 20).and_then(|t| serde_json::from_str::<Value>(&t).ok()) else { return false };
    let tries = v["tries"].as_u64().unwrap_or(0) as usize;
    let Some(wait) = RETRY_MS.get(tries) else { return false };
    let now = centurion_helpers::testing_knobs::boot_ms();
    v["tries"] = json!(tries + 1);
    v["retry_ms"] = json!(now + wait);
    // Taken back before its time: from here on it is over all the same.
    v["deadline_ms"] = json!(v["deadline_ms"].as_i64().unwrap_or(now).min(now));
    // Not on record (a full /run): the file stays as it is and the next round tries again.
    let _ = write_root_file(FILE, v.to_string().as_bytes());
    true
}

/// The trial is over without a confirmation. `back`: its values are gone; otherwise they are taken back again later, and
/// stay named meanwhile and afterwards, so that a freeze is still put down to them.
pub fn end(back: bool) {
    if !back && postpone() { return; }
    clear();
    if !back { return; }
    if let Some(mut record) = risk_record().filter(|r| r.trying.is_some()) {
        record.trying = None;
        let _ = record.save();
    }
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
            let Some(left) = load().filter(|t| t.id == id).map(|t| t.due_in_ms()) else { return 0 };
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

/// `tune_keep` / `tune_revert`. Taking back never needs the PIN, keeping does (`starts_or_keeps_a_trial`).
pub fn decide(req: &Value, keep: bool) -> Value {
    let Some(id) = req["id"].as_str() else { return json!({"ok": false, "error": "id must name the running trial"}) };
    locked(|st| match load().filter(|t| t.id == id) {
        None => json!({"ok": false, "ended": true, "error": "this trial has already ended"}),
        Some(t) if keep && t.left_ms() <= 0 => json!({"ok": false, "error": "this trial is over; its old values are being written back"}),
        Some(t) if keep => {
            clear();
            let mut out = json!({"ok": true, "kept": true});
            if !t.values.is_empty() {
                let mut record = risk_record().unwrap_or_default();
                record.trying = None;
                record.confirm(&t.values, &centurion_helpers::bootguard::boot_id());
                // The values stay; without the record they only have to be confirmed again next time.
                if let Err(e) = record.save() { out["record_error"] = json!(e); }
            }
            out
        }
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
        let body = json!({"id": "x", "deadline_ms": 5, "before": before.to_json().unwrap(), "keys": ["vm.swappiness"], "values": [["vm.swappiness", "20"]],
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
    fn a_trial_takes_only_its_own_files_back() {
        let row = |k: &str, p: &str, v: &str| (k.to_owned(), PathBuf::from(p), v.to_owned());
        let before = State { preset: Some("Old".into()), partial: vec!["vm.page_cluster".into()], baseline: vec![
            row("vm.swappiness", "/a", "60"), row("vm.page_cluster", "/b", "3"), row("vm.stat_interval", "/c", "1")], ..Default::default() };
        // Meanwhile: the guard took /a back, the trial wrote /c again and /d for the first time.
        let now = State { preset: Some("New".into()), baseline: vec![row("vm.page_cluster", "/b", "3"), row("vm.stat_interval", "/c", "1"),
            row("vm.overcommit_memory", "/d", "0")], ..Default::default() };
        let saved = ReplaceSnapshot { originals: vec![row("vm.stat_interval", "/c", "10"), row("vm.overcommit_memory", "/d", "0")], ..Default::default() };
        let st = merged(&now, before, &saved);
        assert_eq!(st.baseline, vec![row("vm.page_cluster", "/b", "3"), row("vm.stat_interval", "/c", "1")]);
        assert_eq!((st.preset.as_deref(), st.partial.as_slice()), (Some("Old"), &["vm.page_cluster".to_owned()][..]));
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
