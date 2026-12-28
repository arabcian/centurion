//! What changed the tuning, when and from which value: /var/lib/centurion/tune-history.jsonl (root-owned, world-readable).
//!
//! One JSON object per line, oldest first:
//!   {"t": unix seconds, "boot": boot id, "op", "source", "preset"?, "ok", "changes": [[key, old, new], ..],
//!    "refused": [key, ..], "failed"?: [{"key", "tried", "now", "code", "limit"?, "by"?}, ..], "trial"?: id, "batch"?: id,
//!    "reason"?, "n"?}
//! `trial`: these changes wait for an answer. `batch`: they stay, but were asked for together with that trial.
//! `n`: how often in a row the same settings failed for the same reason without anything else happening.
//! `op` "crash": the computer went down while the settings in `failed` were being tried.
//! `source`: user | autotune | scene | game | boot | guard | trial | undo | defaults.
//!
//! Written under the tune lock by the operation itself, so the order of the lines is the order of the writes. A line
//! that cannot be written never fails the operation. The game that was started is not named: any user can read this.

use serde_json::{json, Value};
use std::io::Write;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};

pub const FILE: &str = "/var/lib/centurion/tune-history.jsonl";
pub const MAX_RECORDS: usize = 400;
pub const MAX_BYTES: usize = 512 * 1024;
/// One operation cannot fill the file: a preset holds at most every tunable once.
const MAX_LINE: usize = 64 * 1024;

/// The old and new value of every key the result rows of an operation really changed (first old value, last new one),
/// and the keys the kernel did not take. A row is {"key", "before", "value" | "after", "written" | "restored", "ok"}.
pub fn changes<'a>(rows: impl IntoIterator<Item = &'a Value>) -> (Vec<Value>, Vec<String>) {
    let mut all: Vec<(String, Value, Value)> = Vec::new();
    let mut refused: Vec<String> = Vec::new();
    for r in rows {
        let Some(key) = r["key"].as_str() else { continue };
        let written = r["written"].as_u64().unwrap_or(0) + r["restored"].as_u64().unwrap_or(0) > 0;
        let failed = r["ok"].as_bool() == Some(false);
        if failed && !refused.iter().any(|k| k == key) { refused.push(key.to_owned()); }
        if !failed { refused.retain(|k| k != key); }
        if !written { continue; }
        let new = if r["after"].is_null() { r["value"].clone() } else { r["after"].clone() };
        match all.iter_mut().find(|(k, _, _)| k == key) {
            Some(row) => row.2 = new,
            None => all.push((key.to_owned(), r["before"].clone(), new)),
        }
    }
    (all.into_iter().filter(|(_, old, new)| old != new).map(|(k, old, new)| json!([k, old, new])).collect(), refused)
}

/// What was tried and did not come to stand, with the reason.
pub fn failures(rows: &[Value]) -> Vec<Value> {
    let mut out: Vec<Value> = Vec::new();
    for r in rows.iter().filter(|r| r["code"].is_string() && (r["ok"] == false || r["code"] == "trial_expired")) {
        let mut row = json!({"key": r["key"], "tried": r["tried"], "now": r["now"], "code": r["code"]});
        for k in ["limit", "by"] { if let Some(v) = r.get(k) { row[k] = v.clone(); } }
        out.retain(|x| x["key"] != row["key"]);
        out.push(row);
    }
    out
}

pub fn append(record: &Value) -> Result<(), String> {
    crate::secure_dir(crate::defaults::DIR)?;
    append_to(FILE, record)
}

fn append_to(path: &str, record: &Value) -> Result<(), String> {
    if record.to_string().len() > MAX_LINE { return Err("history record too large".into()); }
    let old = match std::fs::symlink_metadata(path) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
        // A file this helper did not write, or one that grew past any size it writes, starts over.
        _ => crate::read_root_file(path, 4 * MAX_BYTES as u64).unwrap_or_default(),
    };
    // A scene that is refused the same setting at every switch gets one line with a count.
    if let Some((earlier, last)) = old.strip_suffix('\n').map(|o| o.rsplit_once('\n').map_or(("", o), |(e, l)| (e, l))) {
        if let Some(again) = repeated(last, record) {
            let head = if earlier.is_empty() { String::new() } else { format!("{earlier}\n") };
            return crate::write_root_file(path, format!("{head}{again}\n").as_bytes());
        }
    }
    let line = record.to_string();
    let records = old.lines().filter(|l| !l.trim().is_empty()).count();
    if old.is_empty() || !old.ends_with('\n') || records + 1 > MAX_RECORDS || old.len() + line.len() + 1 > MAX_BYTES {
        return crate::write_root_file(path, trimmed(&old, &line).as_bytes());
    }
    let mut f = std::fs::OpenOptions::new().append(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK)
        .open(path).map_err(|e| format!("{path}: {e}"))?;
    let m = f.metadata().map_err(|e| format!("{path}: {e}"))?;
    if !m.is_file() || m.uid() != unsafe { libc::geteuid() } { return Err(format!("{path}: not a regular file of root")); }
    f.write_all(format!("{line}\n").as_bytes()).map_err(|e| format!("{path}: {e}"))
}

/// `record` counted onto the last line, when both are the same failure and nothing was changed.
fn repeated(last: &str, record: &Value) -> Option<Value> {
    let nothing_changed = |v: &Value| v["changes"].as_array().is_some_and(Vec::is_empty) && v["failed"].is_array();
    if !nothing_changed(record) { return None; }
    let last: Value = serde_json::from_str(last).ok().filter(nothing_changed)?;
    if ["boot", "op", "source", "preset", "refused", "failed"].iter().any(|k| last[*k] != record[*k]) { return None; }
    let mut again = record.clone();
    again["n"] = json!(last["n"].as_u64().unwrap_or(1) + 1);
    Some(again)
}

/// `old` with `line` added; when that is too much, the newer half of `old` stays. Damaged lines are left out.
fn trimmed(old: &str, line: &str) -> String {
    let mut rows: Vec<&str> = old.lines().filter(|l| serde_json::from_str::<Value>(l).is_ok_and(|v| v.is_object())).collect();
    let size = |rows: &[&str]| rows.iter().map(|l| l.len() + 1).sum::<usize>() + line.len() + 1;
    while !rows.is_empty() && (rows.len() + 1 > MAX_RECORDS || size(&rows) > MAX_BYTES) { rows.drain(..rows.len().div_ceil(2)); }
    rows.push(line);
    rows.join("\n") + "\n"
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_change_is_the_first_old_and_the_last_new_value() {
        let rows = [
            json!({"key": "a", "before": "1", "after": "2", "restored": 1, "ok": true}),
            json!({"key": "a", "before": "2", "value": "3", "written": 1, "ok": true}),
            json!({"key": "same", "before": "5", "value": "5", "written": 1, "ok": true}),
            json!({"key": "held", "before": "5", "value": "6", "written": 0, "ok": true}),
            json!({"key": "no", "before": "5", "value": "6", "written": 0, "ok": false}),
            json!({"key": "unread", "before": null, "value": "6", "written": 2, "ok": true}),
        ];
        let (changed, refused) = changes(&rows);
        assert_eq!(changed, [json!(["a", "1", "3"]), json!(["unread", null, "6"])]);
        assert_eq!(refused, ["no"]);
    }

    #[test]
    fn the_file_keeps_the_newer_half_and_skips_damaged_lines() {
        let old: String = (0..MAX_RECORDS).map(|i| format!("{{\"t\":{i}}}\n")).collect();
        let kept = trimmed(&old, "{\"t\":\"new\"}");
        assert_eq!(kept.lines().count(), MAX_RECORDS / 2 + 1);
        assert!(kept.starts_with("{\"t\":200}") && kept.ends_with("{\"t\":\"new\"}\n"));
        assert_eq!(trimmed("{\"t\":1}\n{broken\n[3]\n", "{\"t\":2}"), "{\"t\":1}\n{\"t\":2}\n");
        let long = format!("{{\"x\":\"{}\"}}\n", "y".repeat(60_000));
        assert!(trimmed(&long.repeat(9), "{}").len() <= MAX_BYTES);
    }

    #[test]
    fn records_are_appended_in_order() {
        if unsafe { libc::geteuid() } != 0 { return; } // read_root_file accepts files of root only
        let path = std::env::temp_dir().join(format!("centurion-history-{}.jsonl", std::process::id()));
        let path = path.to_str().unwrap();
        for i in 0..3 { append_to(path, &json!({"t": i})).unwrap(); }
        assert_eq!(std::fs::read_to_string(path).unwrap(), "{\"t\":0}\n{\"t\":1}\n{\"t\":2}\n");
        // A torn last line (power loss) does not swallow the next record.
        std::fs::write(path, "{\"t\":0}\n{\"t\":").unwrap();
        append_to(path, &json!({"t": 9})).unwrap();
        assert_eq!(std::fs::read_to_string(path).unwrap(), "{\"t\":0}\n{\"t\":9}\n");
        std::fs::remove_file(path).unwrap();
    }
}
