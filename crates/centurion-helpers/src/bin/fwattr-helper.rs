//! Privileged writer for the firmware-attributes sysfs class.
//! Port of fwattr_helper.py -- same JSON protocol:
//!   single: {"path": ".../attributes/<attr>/current_value", "value": <int>}
//!   batch:  [ {path, value}, ... ]  ->  {"ok": all_ok, "results": [...]}
//!
//! The range is re-read from the sibling min_value/max_value/scalar_increment
//! files at write time, never taken from the GUI, closing the TOCTOU window.

use centurion_helpers::*;
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::time::Duration;

const MAX_STDIN_BYTES: usize = 64 * 1024;
const MAX_BATCH: usize = 256;
const PREFIX: &str = "/sys/class/firmware-attributes/";
/// Sanity ceiling for attributes that report no range (min==max==step==0).
const UNRANGED_HARD_CAP: i64 = 100_000;

fn seg_ok(s: &str, allow_dot_dash: bool) -> bool {
    !s.is_empty()
        && s != "." && s != ".."
        && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_'
            || (allow_dot_dash && (b == b'.' || b == b'-')))
}

/// ^/sys/class/firmware-attributes/[A-Za-z0-9_.-]+/attributes/[A-Za-z0-9_]+/current_value$
fn path_shape_ok(p: &str) -> bool {
    let Some(rest) = p.strip_prefix(PREFIX) else { return false };
    let parts: Vec<&str> = rest.split('/').collect();
    parts.len() == 4
        && seg_ok(parts[0], true)
        && parts[1] == "attributes"
        && seg_ok(parts[2], false)
        && parts[3] == "current_value"
}

/// Only Lenovo firmware-attributes devices (e.g. lenovo-wmi-other-0) are ever written.
fn lenovo_device(path: &str) -> bool {
    path.strip_prefix(PREFIX).is_some_and(|r| r.starts_with("lenovo-"))
}

/// Accepts JSON integers and integer strings (the Python helper did int(value)).
/// Refuses bools and fractional numbers rather than truncating them.
fn parse_value(v: Option<&Value>) -> Option<i64> {
    match v? {
        Value::Number(n) => n.as_i64().or_else(|| {
            n.as_f64().filter(|f| f.fract() == 0.0 && f.abs() < 9.0e15).map(|f| f as i64)
        }),
        Value::String(s) => s.trim().parse().ok(),
        _ => None,
    }
}

fn read_i64(p: &Path) -> Option<i64> {
    read_trimmed(p).ok()?.parse().ok()
}

/// `<attr>` of a shape-checked .../attributes/<attr>/current_value path.
fn attr_of(p: &str) -> &str { p.rsplit('/').nth(1).unwrap_or_default() }

/// Validated write target: canonical current_value file, attribute name, value.
struct Target { real: PathBuf, attr: String, value: i64 }

fn check_one(path_v: Option<&Value>, value_v: Option<&Value>) -> Result<Target, String> {
    let err = |m: String| Err(m);

    let Some(path) = path_v.and_then(Value::as_str).filter(|p| path_shape_ok(p)) else {
        return err("path does not match the expected firmware-attributes shape".into());
    };
    if !lenovo_device(path) {
        return err("only Lenovo firmware-attributes devices (lenovo-*) are written".into());
    }
    let Some(value) = parse_value(value_v) else {
        return err("value is not an integer".into());
    };
    // Even where the firmware reports min_value 0: writing 0 makes it treat the
    // feature as off, the kernel drops the attribute from sysfs, and it only came
    // back after resetting the power profiles from Windows.
    if value < 1 {
        return err("0 is refused: the firmware treats it as \"feature off\" and the attribute disappears from sysfs".into());
    }

    // Never written: dgpu_enable runs the firmware's dGPU eject / bus-check path
    // (\_SB.GZFD.HTPL), dgpu_didvid is an identifier, gpu_mode is firmware-computed.
    // Also stops an older saved scene that captured them from replaying them.
    if centurion_helpers::FW_READ_ONLY.contains(&attr_of(path)) {
        return err(format!("{} is read-only in Centurion (a write is a hardware action, not a setting)", attr_of(path)));
    }

    let p = Path::new(path);
    if !p.exists() {
        return err("attribute does not exist".into());
    }
    // The resolved file must still be <...>/attributes/<attr>/current_value
    // of a firmware-attributes class device, not merely "somewhere in /sys".
    let Some(real) = canonical_in_sysfs(p)
        .filter(|r| r.file_name().is_some_and(|n| n == "current_value"))
        .filter(|r| r.parent().and_then(|d| d.parent()).and_then(|d| d.file_name()).is_some_and(|n| n == "attributes"))
        .filter(|r| r.components().any(|c| c.as_os_str() == "firmware-attributes")) else {
        return err("path resolves outside sysfs".into());
    };
    if !real.is_file() {
        return err("attribute does not exist".into());
    }

    let dir = real.parent().unwrap_or(Path::new("/sys"));
    let (Some(minv), Some(maxv), Some(step)) = (
        read_i64(&dir.join("min_value")),
        read_i64(&dir.join("max_value")),
        read_i64(&dir.join("scalar_increment")),
    ) else {
        return err("could not read attribute metadata".into());
    };

    if let Err(reason) = centurion_helpers::legion_wmi::check_power_attribute(attr_of(path), value) {
        return err(reason);
    }
    let ranged = !(minv == 0 && maxv == 0 && step == 0);
    if ranged {
        if value < minv || value > maxv {
            return err(format!("value {value} outside firmware range [{minv}, {maxv}]"));
        }
        // The firmware publishes its granularity; an off-grid value was passed
        // straight to the EC before (it rounds, truncates or rejects it
        // depending on the BIOS — never what the slider showed).
        if step > 1 && (value - minv) % step != 0 {
            return err(format!("value {value} is not on the firmware's {step}-step grid from {minv}"));
        }
    } else {
        // No range from the firmware: never above what the firmware itself holds now or as its
        // default (the GUI offers the same bound), and never above the sanity ceiling.
        let cap = [read_i64(&dir.join("current_value")), read_i64(&dir.join("default_value"))]
            .into_iter().flatten().max();
        let Some(cap) = cap.map(|c| c.min(UNRANGED_HARD_CAP)) else {
            return err("attribute reports no range and no current/default value; refusing".into());
        };
        if !(0..=cap).contains(&value) {
            return err(format!("value {value} outside [0, {cap}] (no firmware range: bounded by the current/default value)"));
        }
    }

    Ok(Target { real, attr: attr_of(path).to_owned(), value })
}

/// Gap before the read-back: the EC can drop or clamp a limit a moment after the WMI call returned.
const SETTLE: Duration = Duration::from_millis(150);

/// Writes the targets in firmware-safe order (`fw_write_order`), reads every one back, and
/// writes the ones that did not stick once more after the rest are final (a limit refused
/// because another one was still on its old value). `None` = applied, `Some(err)` otherwise.
fn write_verified(targets: &[&Target]) -> Vec<Option<String>> {
    if targets.is_empty() { return Vec::new(); }
    let cur: Vec<Option<i64>> = targets.iter().map(|t| read_i64(&t.real)).collect();
    let keys: Vec<(&str, Option<i64>, i64)> = targets.iter().zip(&cur).map(|(t, c)| (t.attr.as_str(), *c, t.value)).collect();
    let order = fw_write_order(&keys);
    let mut out: Vec<Option<String>> = vec![None; targets.len()];
    let mut todo = order.clone();
    for pass in 0..2 {
        for &i in &todo {
            // Write the canonical target we validated, not the (re-resolvable) input path.
            out[i] = sysfs_write(&targets[i].real, targets[i].value.to_string().as_bytes()).err()
                .map(|e| format!("write failed: {e}"));
        }
        std::thread::sleep(SETTLE * (pass + 1));
        // Re-read the entire batch. Retrying one coupled power limit can
        // change a neighbour that had already matched on the first pass.
        todo = order.iter().copied().filter(|&i| {
            let t = targets[i];
            match read_i64(&t.real) {
                Some(b) if b == t.value => { out[i] = None; false }
                back => {
                    if out[i].is_none() {
                        out[i] = Some(match back {
                            Some(b) => format!("{}: firmware kept {b} (asked {}) — read back after writing", t.attr, t.value),
                            None => format!("{}: could not read the value back", t.attr),
                        });
                    }
                    true
                }
            }
        }).collect();
        if todo.is_empty() { break; }
    }
    out
}

fn write_one(path_v: Option<&Value>, value_v: Option<&Value>, expected: Option<&Value>, allow_unrecoverable: bool) -> Value {
    let path_json = path_v.cloned().unwrap_or(Value::Null);
    match check_one(path_v, value_v) {
        Err(m) => json!({"path": path_json, "ok": false, "error": m}),
        Ok(t) => {
            let original = read_i64(&t.real);
            if expected.is_some() && (parse_value(expected).is_none() || parse_value(expected) != original) {
                return json!({"path": path_json, "ok": false, "error": "Firmware value changed. Refresh before applying."});
            }
            if !original.is_some_and(|v| v > 0) && !allow_unrecoverable {
                return json!({"path": path_json, "ok": false, "error": "Original value unavailable or zero; explicit individual rollback warning required"});
            }
            match write_verified(&[&t]).pop().flatten() {
                None => json!({"path": path_json, "ok": true}),
                Some(m) => json!({"path": path_json, "ok": false, "error": m}),
            }
        },
    }
}

fn run() -> Value {
    let req = match read_request(MAX_STDIN_BYTES) {
        Ok(v) => v,
        Err(_) => return json!({"ok": false, "error": "malformed request"}),
    };
    // Every request writes firmware power limits: the unlocked GUI only (centurion_helpers::unlock).
    // A scene sends {"scene": true, "batch": [..]}, an array or a single item otherwise.
    if let Some(r) = centurion_helpers::unlock::refuse(&req) { return r; }
    let req = match req { Value::Object(mut o) if o.get("batch").is_some_and(Value::is_array) => o.remove("batch").unwrap_or_default(), v => v };
    if let Some(r) = centurion_helpers::refuse_during_calibration() { return r; }
    let _hardware = match centurion_helpers::calctx::hardware_lock() {
        Ok(lock) => lock, Err(error) => return json!({"ok":false,"error":error}),
    };
    let _lock = match centurion_helpers::helper_lock("fwattr-helper") { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    if let Some(r) = centurion_helpers::refuse_during_calibration() { return r; }
    match &req {
        Value::Array(items) => {
            if items.len() > MAX_BATCH {
                return json!({"ok": false, "error": format!("batch too large (max {MAX_BATCH})")});
            }
            // Batch contract: all inputs must validate before *any* firmware write.
            // On a runtime failure, restore the captured previous values as a
            // best effort. Firmware does not provide transactional sysfs writes:
            // surface rollback errors rather than claiming atomic hardware state.
            let checked: Vec<Result<Target, String>> = items.iter().map(|it| match it.as_object() {
                Some(o) => check_one(o.get("path"), o.get("value")),
                None => Err("malformed batch item".into()),
            }).collect();
            let result_paths = || items.iter().map(|it| it.get("path").cloned().unwrap_or(Value::Null)).collect::<Vec<_>>();
            let paths = result_paths();
            if checked.iter().any(Result::is_err) {
                let results: Vec<Value> = paths.iter().zip(&checked).map(|(p, c)| match c {
                    Ok(_) => json!({"path": p, "ok": false, "error": "batch aborted: another item failed validation (nothing written)"}),
                    Err(e) => json!({"path": p, "ok": false, "error": e}),
                }).collect();
                return json!({"ok": false, "results": results, "written": false});
            }
            let targets: Vec<&Target> = checked.iter().filter_map(|c| c.as_ref().ok()).collect();
            let mut seen = std::collections::HashSet::new();
            if targets.iter().any(|t| !seen.insert(&t.real)) {
                return json!({"ok": false, "results": paths.iter().map(|p| json!({"path": p, "ok": false,
                    "error": "batch contains duplicate firmware attributes (nothing written)"})).collect::<Vec<_>>()});
            }
            // A pre-write readback is mandatory for every target in a batch.
            // A zero/unreadable original cannot safely be restored on this BIOS.
            let originals: Option<Vec<i64>> = targets.iter().map(|t| read_i64(&t.real).filter(|&v| v > 0)).collect();
            let Some(originals) = originals else {
                return json!({"ok": false, "results": paths.iter().map(|p| json!({"path": p, "ok": false,
                    "error": "batch aborted: an original firmware value is unavailable or zero; safe rollback impossible"})).collect::<Vec<_>>()});
            };
            if items.iter().zip(&originals).any(|(item, old)| {
                item.get("expected").is_some() && parse_value(item.get("expected")) != Some(*old)
            }) {
                return json!({"ok": false, "error": "Firmware value changed. Refresh before applying."});
            }
            let writes = write_verified(&targets);
            if writes.iter().all(Option::is_none) {
                return json!({"ok": true, "results": paths.iter().map(|p| json!({"path": p, "ok": true})).collect::<Vec<_>>()});
            }
            let undo: Vec<Target> = targets.iter().zip(&originals).map(|(t, &v)| Target {
                real: t.real.clone(), attr: t.attr.clone(), value: v,
            }).collect();
            let undo_refs: Vec<&Target> = undo.iter().collect();
            let rollbacks = write_verified(&undo_refs);
            let results: Vec<Value> = paths.iter().enumerate().map(|(i, p)| {
                let reason = writes[i].clone().unwrap_or_else(|| "another item failed; batch rolled back".into());
                json!({"path": p, "ok": false, "error": reason,
                       "rolled_back": rollbacks[i].is_none(), "rollback_error": rollbacks[i]})
            }).collect();
            json!({"ok": false, "results": results, "rolled_back": rollbacks.iter().all(Option::is_none)})
        }
        Value::Object(o) => write_one(o.get("path"), o.get("value"), o.get("expected"),
                                     o.get("scene") != Some(&Value::Bool(true)) && o.get("allow_unrecoverable") == Some(&Value::Bool(true))),
        _ => json!({"ok": false, "error": "malformed request"}),
    }
}

fn main() {
    init();
    centurion_helpers::watchdog(120);
    std::process::exit(finish(run()));
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn shape() {
        assert!(path_shape_ok("/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/ppt_pl1_spl/current_value"));
        assert!(!path_shape_ok("/sys/class/firmware-attributes/../attributes/x/current_value"));
        assert!(!path_shape_ok("/sys/class/firmware-attributes/d/attributes/a.b/current_value"));
        assert!(!path_shape_ok("/sys/class/firmware-attributes/d/attributes/a/b/current_value"));
        assert!(!path_shape_ok("/sys/class/firmware-attributes/d/attributes/a/min_value"));
        assert_eq!(attr_of("/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/ppt_cpu_cl/current_value"), "ppt_cpu_cl");
    }
    #[test]
    fn only_lenovo_devices() {
        assert!(lenovo_device("/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/x/current_value"));
        assert!(!lenovo_device("/sys/class/firmware-attributes/dell-wmi-sysman/attributes/x/current_value"));
        assert!(!lenovo_device("/sys/class/firmware-attributes/thinklmi/attributes/x/current_value"));
    }
    #[test]
    fn values() {
        assert_eq!(parse_value(Some(&json!(45))), Some(45));
        assert_eq!(parse_value(Some(&json!("45"))), Some(45));
        assert_eq!(parse_value(Some(&json!(45.0))), Some(45));
        assert_eq!(parse_value(Some(&json!(45.5))), None);
        assert_eq!(parse_value(Some(&json!(true))), None);
    }

    // ── property tests: what may reach a root write ─────────────────────────
    use proptest::prelude::*;

    proptest! {
        #![proptest_config(ProptestConfig { failure_persistence: None, ..ProptestConfig::default() })]

        /// An accepted path is exactly <prefix>/<device>/attributes/<attr>/current_value with
        /// clean segments: no "..", no extra or empty segments, no NUL, whatever the input.
        #[test]
        fn accepted_path_has_the_exact_shape(p in prop_oneof![
            ".{0,80}",
            "/sys/class/firmware-attributes/[a-z0-9_./-]{0,12}/attributes/[a-z0-9_./-]{0,12}/[a-z_.]{0,14}",
            "/sys/class/firmware-attributes/[a-z0-9_.-]{1,10}/attributes/[a-z0-9_]{1,12}/current_value",
        ]) {
            if path_shape_ok(&p) {
                let rest = p.strip_prefix(PREFIX).expect("prefix");
                let parts: Vec<&str> = rest.split('/').collect();
                prop_assert_eq!(parts.len(), 4);
                prop_assert_eq!(parts[1], "attributes");
                prop_assert_eq!(parts[3], "current_value");
                prop_assert!(parts.iter().all(|s| !s.is_empty() && *s != "." && *s != ".."));
                prop_assert!(!p.contains('\0'));
                prop_assert!(parts[2].bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_'));
            }
        }

        /// Well-formed paths are accepted (the shape check is not stricter than documented).
        #[test]
        fn wellformed_path_is_accepted(dev in "[A-Za-z0-9_][A-Za-z0-9_.-]{0,10}", attr in "[A-Za-z0-9_]{1,12}") {
            prop_assume!(dev != "." && dev != "..");
            let p = format!("{PREFIX}{dev}/attributes/{attr}/current_value");
            prop_assert!(path_shape_ok(&p));
        }

        /// A value is only ever an integer: integers, integer strings and whole floats pass;
        /// fractions, booleans, arrays and objects never do.
        #[test]
        fn values_are_integers_only(n in any::<i64>(), f in any::<f64>(), s in ".{0,12}") {
            prop_assert_eq!(parse_value(Some(&json!(n))), Some(n));
            prop_assert_eq!(parse_value(Some(&json!(n.to_string()))), Some(n));
            if f.is_finite() && f.fract() != 0.0 { prop_assert_eq!(parse_value(Some(&json!(f))), None); }
            if let Some(v) = parse_value(Some(&json!(s.clone()))) { prop_assert_eq!(s.trim().parse::<i64>().ok(), Some(v)); }
            prop_assert_eq!(parse_value(Some(&json!([n]))), None);
            prop_assert_eq!(parse_value(None), None);
        }
    }
}
