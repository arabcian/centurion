//! Boot guard: pauses the boot-time presets after a boot that ended badly.
//!
//! An undervolt / curve / tuning preset that is too aggressive can crash the
//! machine every time it is applied at boot — a crash loop the user can only
//! escape from a rescue shell. The guard gives every boot a short "armed"
//! window: `arm` at boot, `disarm` after WINDOW of stable uptime or on a clean
//! shutdown. A boot that never disarmed (panic, hang, forced power-off while
//! the presets were fresh) trips the guard, and from then on the preset
//! services skip until the user resumes them in the app — they are not
//! re-enabled automatically, so there is no crash / skip / crash cycle.
//!
//! State (root-owned, world-readable so the GUI can show it):
//!   /var/lib/centurion/boot-guard.json
//!   {"boot_id", "state": "armed"|"ok"|"paused", "tripped": bool, "reason", "tripped_at",
//!    "clean_shutdown": boot id of the last boot that shut down cleanly}

use serde_json::{json, Value};
use std::time::{SystemTime, UNIX_EPOCH};

pub const GUARD_DIR: &str = "/var/lib/centurion";
pub const GUARD_FILE: &str = "/var/lib/centurion/boot-guard.json";
/// Stable uptime after which the presets are considered good for this boot.
pub const WINDOW_SECS: u64 = 180;

pub fn boot_id() -> String {
    std::fs::read_to_string("/proc/sys/kernel/random/boot_id").map(|s| s.trim().to_owned()).unwrap_or_default()
}

const DAMAGED: &str = "the boot guard state file is damaged or unreadable; resume the presets to start it afresh";

/// No file yet: an empty state. A file that is there but cannot be read as a state: None.
fn state(exists: bool, text: Option<String>) -> Option<Value> {
    if !exists { return Some(json!({})); }
    let v = serde_json::from_str::<Value>(&text?).ok()?;
    let fields = v.as_object()?;
    if fields.is_empty() || fields.get("tripped").is_some_and(|t| !t.is_boolean()) {
        return None;
    }
    match fields.get("state").map(Value::as_str) {
        Some(Some("paused")) if v["tripped"] != true => None,
        Some(Some("armed" | "paused")) if !v["boot_id"].as_str().is_some_and(|id| !id.is_empty()) => None,
        Some(Some("armed" | "ok" | "paused")) => Some(v),
        // A reset or shutdown before the first arm can write a record without a state.
        None if v["boot_id"].as_str().is_some_and(|id| !id.is_empty()) => Some(v),
        _ => None,
    }
}

fn load() -> Option<Value> {
    let exists = !matches!(std::fs::symlink_metadata(GUARD_FILE), Err(e) if e.kind() == std::io::ErrorKind::NotFound);
    state(exists, crate::read_root_file(GUARD_FILE, 16 * 1024))
}

pub fn read() -> Value { load().unwrap_or_else(damaged_state) }

fn write(v: &Value) -> Result<(), String> {
    crate::secure_dir(GUARD_DIR)?;
    crate::write_root_file(GUARD_FILE, &serde_json::to_vec_pretty(v).map_err(|e| e.to_string())?)
}

/// A previous boot left the guard armed (it never reached its stable window).
fn previous_boot_died(v: &Value, current: &str) -> bool {
    (v["state"] == "armed" || !v["advanced_trial"].is_null()) && v["boot_id"].as_str().is_some_and(|b| b != current)
}

/// Presets must be skipped: already tripped, or the previous boot died armed
/// (evaluated here too, so a preset service that starts before `arm` has run
/// still decides correctly).
pub fn should_skip() -> Option<String> {
    let Some(v) = load() else { return Some(DAMAGED.to_owned()) };
    if v["tripped"] == true {
        return Some(v["reason"].as_str().unwrap_or("boot presets are paused").to_owned());
    }
    if !v["advanced_trial"].is_null() {
        return Some("An advanced Ryzen trial has not been restored and verified".into());
    }
    if previous_boot_died(&v, &boot_id()) {
        return Some("the previous boot did not stay up after the presets were applied".into());
    }
    None
}

fn now() -> u64 { SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0) }

fn damaged_state() -> Value {
    json!({"state": "paused", "tripped": true, "tripped_at": now(), "reason": DAMAGED})
}

/// Persist independently of the tmpfs rollback journal and the startup window.
/// A reboot during a trial holds automatic writes until the user reviews it.
pub fn begin_advanced(id:&str,feature:&str)->Result<(),String> {
    let _lock=crate::helper_lock("boot-guard")?;
    let cur=boot_id();
    if cur.is_empty() {return Err("No boot ID".into())}
    if let Some(why)=should_skip() {return Err(why)}
    let mut v=load().ok_or(DAMAGED)?;
    if !v["advanced_trial"].is_null() {return Err("Unresolved advanced trial".into())}
    v["boot_id"]=json!(cur);
    v["advanced_trial"]=json!({"id":id,"feature":feature,"started":now()});
    write(&v)
}

pub fn finish_advanced(id:&str)->Result<(),String> {
    let _lock=crate::helper_lock("boot-guard")?;
    let mut v=load().ok_or(DAMAGED)?;
    if v["advanced_trial"].is_null() {return Ok(())}
    if v["advanced_trial"]["id"]!=id || v["boot_id"]!=boot_id() {
        return Err("Advanced trial ownership changed".into())
    }
    v["advanced_trial"]=Value::Null;
    write(&v)
}

/// Start of a boot: trips the guard if the previous boot died armed, else arms
/// it for this boot. Idempotent within one boot.
pub fn arm() -> Result<Value, String> {
    let _lock = crate::helper_lock("boot-guard")?;
    // A damaged state cannot say how the last boot ended: pause, as after a crash.
    let mut v = read();
    let cur = boot_id();
    if cur.is_empty() { return Err("no boot_id".into()); }
    if v["boot_id"] == json!(cur) { return Ok(v); }
    if previous_boot_died(&v, &cur) {
        v["tripped"] = json!(true);
        v["tripped_at"] = json!(now());
        v["reason"] = json!(format!(
            "the previous boot ended within {} minutes of applying the boot presets without a clean shutdown \
             (crash, hang or forced power-off) — an unstable undervolt or curve is the usual cause",
            WINDOW_SECS / 60));
    }
    if !v["advanced_trial"].is_null() {
        v["reason"]=json!("Reboot during an advanced Ryzen trial. Review firmware settings before resuming presets.");
    }
    v["boot_id"] = json!(cur);
    v["state"] = json!(if v["tripped"] == true { "paused" } else { "armed" });
    write(&v)?;
    Ok(v)
}

/// This boot survived its window (or is shutting down cleanly).
pub fn disarm() -> Result<(), String> {
    let _lock = crate::helper_lock("boot-guard")?;
    let mut v = read();
    if v["boot_id"] == json!(boot_id()) && v["state"] == "armed" {
        v["state"] = json!("ok");
        write(&v)?;
    }
    Ok(())
}

/// Clean shutdown / reboot (OpenRC `stop`, systemd SIGTERM to `watch`):
/// disarms if still armed and records this boot id as having ended cleanly.
/// The GUI's login guard reads `clean_shutdown` so that a normal reboot soon
/// after login is not mistaken for a crash.
pub fn shutdown() -> Result<(), String> {
    let _lock = crate::helper_lock("boot-guard")?;
    let cur = boot_id();
    if cur.is_empty() { return Err("no boot_id".into()); }
    write(&shutdown_state(read(), &cur))
}

fn shutdown_state(mut v: Value, current: &str) -> Value {
    if v["boot_id"] == current && v["state"] == "armed" { v["state"] = json!("ok"); }
    if v["boot_id"].is_null() { v["boot_id"] = json!(current); }
    v["clean_shutdown"] = json!(current);
    v
}

/// User resumed the presets (GUI "Resume" / `centurion-boot-guard reset`).
/// They apply again from the next boot on (or right away via each tab).
pub fn reset() -> Result<Value, String> {
    let _lock = crate::helper_lock("boot-guard")?;
    let mut v = read();
    let cur = boot_id();
    if cur.is_empty() { return Err("no boot_id".into()); }
    if !v["advanced_trial"].is_null() {
        if v["boot_id"]==cur && v["tripped"]!=true {
            return Err("Restore the active advanced trial before clearing its guard".into())
        }
        v["advanced_trial"]=Value::Null;
        v["state"]=json!("ok");
        v["boot_id"]=json!(cur);
    }
    v["tripped"] = json!(false);
    v["reason"] = Value::Null;
    v["tripped_at"] = Value::Null;
    if v["state"] == "paused" || previous_boot_died(&v, &cur) { v["state"] = json!("ok"); }
    if v["boot_id"].is_null() { v["boot_id"] = json!(cur); }
    write(&v)?;
    Ok(v)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn advanced_marker_outlives_boot_window() {
        let v=json!({"state":"ok","boot_id":"a","advanced_trial":{"id":"x"}});
        assert!(previous_boot_died(&v,"b"));
        assert!(!previous_boot_died(&v,"a"));
    }
    #[test]
    fn died_detection() {
        assert!(previous_boot_died(&json!({"state": "armed", "boot_id": "a"}), "b"));
        assert!(!previous_boot_died(&json!({"state": "armed", "boot_id": "b"}), "b"));  // same boot, still in window
        assert!(!previous_boot_died(&json!({"state": "ok", "boot_id": "a"}), "b"));
        assert!(!previous_boot_died(&json!({}), "b"));
    }

    #[test]
    fn damaged_state_is_not_an_empty_one() {
        assert_eq!(state(false, None), Some(json!({})));  // first boot: no file yet
        assert_eq!(state(true, None), None);               // there, but unreadable or not root's
        assert_eq!(state(true, Some("{\"state\": \"ar".into())), None);
        assert_eq!(state(true, Some("[]".into())), None);
        assert_eq!(state(true, Some("{}".into())), None);
        assert_eq!(state(true, Some(r#"{"state":"armed","boot_id":""}"#.into())), None);
        assert_eq!(state(true, Some(r#"{"state":"paused","boot_id":"a","tripped":false}"#.into())), None);
        assert_eq!(state(true, Some(r#"{"state":"ok","tripped":"true"}"#.into())), None);
        assert_eq!(state(true, Some(r#"{"state": "ok"}"#.into())), Some(json!({"state": "ok"})));
        assert!(state(true, Some(r#"{"boot_id":"a","clean_shutdown":"a"}"#.into())).is_some());
    }

    #[test]
    fn shutdown_preserves_the_pause_for_damaged_state() {
        let damaged = state(true, Some("{}".into())).unwrap_or_else(damaged_state);
        let saved = shutdown_state(damaged, "current");
        let next_boot = state(true, Some(saved.to_string())).unwrap();
        assert_eq!(next_boot["state"], "paused");
        assert_eq!(next_boot["tripped"], true);
        assert_eq!(next_boot["reason"], DAMAGED);
        assert_eq!(next_boot["clean_shutdown"], "current");
        let armed = json!({"boot_id":"current","state":"armed","tripped":false});
        assert_eq!(shutdown_state(armed, "current")["state"], "ok");
    }
}

// Review ada3751 (item 51): the advanced trial marker as a persisted state.
#[cfg(test)]
mod review_ada3751 {
    use super::*;
    #[test]
    fn marker_states() {
        let marker = json!({"id":"t1","feature":"ppt","started":1});
        // Written by begin_advanced before the first arm (no "state" field yet): valid.
        let v = state(true, Some(json!({"boot_id":"a","advanced_trial":marker}).to_string())).unwrap();
        assert!(previous_boot_died(&v, "b"));
        assert!(!previous_boot_died(&v, "a"));
        // After the startup window ("ok"), a reboot still counts.
        assert!(previous_boot_died(&json!({"state":"ok","boot_id":"a","advanced_trial":marker}), "b"));
        // Cleared marker after a verified rollback: a later reboot is normal.
        assert!(!previous_boot_died(&json!({"state":"ok","boot_id":"a","advanced_trial":null}), "b"));
        // A marker without a boot ID never looks like the current boot.
        assert!(!previous_boot_died(&json!({"state":"ok","advanced_trial":marker}), "b"));
        // A clean shutdown record does not clear the marker.
        let after = shutdown_state(json!({"state":"ok","boot_id":"a","advanced_trial":marker}), "a");
        assert_eq!(after["advanced_trial"], marker);
        assert!(previous_boot_died(&after, "b"));
    }
}
