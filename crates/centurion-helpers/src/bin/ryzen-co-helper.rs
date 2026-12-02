//! Root helper for the Ryzen Curve Optimizer applet.
//! Port of ryzen_curve_optimizer_helper.py -- same JSON protocol:
//!   {"op": "set_coall", "params": {"value": -20}}
//!   {"op": "set_coper_batch", "params": {"entries": [{ccd,ccx,core,coper}, ...]}}
//!       both take an optional "profile": NAME (≤ 64 bytes) — only the curve journal uses it
//!   {"op": "reset"}
//!   {"op": "preview", "action": "set_coall", "params": {"value": -20}}
//!       Also accepts set_coper_batch and reset. Validates without opening the SMU.
//!   {"op": "readback_status"}
//!       CPU identification only; no mailbox commands, no inferred live values.
//!   {"op": "read_curve"}
//!       Read the active offsets by physical SMU slot. No CO writes or journal updates.
//!   {"op": "probe"}
//!       read-only: detected family, SMU transport, kernel lockdown, allowed offset range (no CO write).
//!   {"op": "monitor_stream", "params": {"interval_ms": n, "limits": bool}}   ("limits": + PM table head, see pmtable)
//!       read-only: one line of per-CPU VID volts / core watts + package watts
//!       (ryzen_mon) every interval (500..10000 ms) until stdin reaches EOF.
//!       The request line must end with '\n' so stdin can stay open.
//!
//! The SMU is driven natively (centurion_helpers::smu): family table, mailbox addresses and
//! opcodes are fixed constants cross-checked against RyzenAdj, the answer is polled for at most
//! one second, and no opcode ever comes from the request. Out-of-range values are rejected,
//! never clamped.

use centurion_helpers::*;
use centurion_helpers::smu::{self, Smu, Spec};
use centurion_helpers::stream;
use serde_json::{json, Map, Value};
use std::collections::HashSet;
use std::time::{Duration, Instant};

const MAX_STDIN_BYTES: usize = 64 * 1024;
const MAX_ENTRIES: usize = 64;
const FIELD_MAX: i64 = 0xF;
// Outer sanity bounds only; the per-family range (smu::Spec) is authoritative.
const CO_MIN: i64 = -50;
const CO_MAX: i64 = 20;

struct Invalid(String);

fn require_int(v: Option<&Value>, name: &str, lo: i64, hi: i64) -> Result<i64, Invalid> {
    let n = match v {
        Some(Value::Number(n)) if n.is_i64() || n.is_u64() => n.as_i64(),
        Some(other) => {
            let t = match other {
                Value::Null => "NoneType", Value::Bool(_) => "bool", Value::Number(_) => "float",
                Value::String(_) => "str", Value::Array(_) => "list", Value::Object(_) => "dict",
            };
            return Err(Invalid(format!("{name} must be an integer, got {t}")));
        }
        None => return Err(Invalid(format!("{name} must be an integer, got NoneType"))),
    };
    match n {
        Some(n) if (lo..=hi).contains(&n) => Ok(n),
        _ => Err(Invalid(format!("{name} out of range: {} (allowed {lo}..{hi})",
            v.map(|x| x.to_string()).unwrap_or_default()))),
    }
}

fn open_smu() -> Result<Smu, Value> {
    Smu::open().map_err(|e| json!({"ok": false, "error": e, "message": e}))
}

fn readback_status() -> Value {
    let spec = match smu::host_spec() {
        Ok(s) => s,
        Err(e) => return json!({"ok": false, "error": e, "live_readback": false}),
    };
    let supported = smu::read_curve_supported(spec);
    let reason = if supported { "Use read_curve to check the driver, firmware, topology and active offsets." }
                 else { "No verified live CO query for this CPU family." };
    json!({"ok": true, "family": spec.name, "readback_supported": supported, "live_readback": false,
        "physical_slot_map_verified": false, "verification": "unavailable", "reason": reason})
}

fn op_probe(_: &Map<String, Value>) -> Result<Value, Invalid> {
    Ok(match open_smu() {
        Ok(smu) => {
            let s = smu.spec();
            json!({"ok": true, "family": s.name, "mailbox": s.mailbox, "backend": smu.backend(),
                   "lockdown": centurion_helpers::smu::lockdown_active(),
                   "per_core": s.per_core, "max_ccd": s.max_ccd, "co_min": s.co_min, "co_max": s.co_max})
        }
        Err(e) => e,
    })
}

fn op_set_coall(p: &Map<String, Value>) -> Result<Value, Invalid> {
    let v = require_int(p.get("value"), "value", CO_MIN, CO_MAX)?;
    Ok(apply_coall(v))
}

fn apply_coall(v: i64) -> Value {
    let mut smu = match open_smu() { Ok(s) => s, Err(e) => return e };
    if let Err(e) = smu.spec().check_coall(v) { return json!({"ok": false, "error": e, "message": e}); }
    match smu.set_coall(v) {
        Ok(()) => json!({"ok": true, "message": "OK", "applied": {"coall": v}}),
        Err(e) => json!({"ok": false, "error": e.message(), "message": e.message(), "applied": {"coall": v}}),
    }
}

type CoreUpdate = (i64, i64, i64, i64);

fn parse_core_updates(p: &Map<String, Value>) -> Result<(&[Value], Vec<CoreUpdate>), Invalid> {
    let entries = match p.get("entries") {
        Some(Value::Array(a)) if !a.is_empty() => a,
        _ => return Err(Invalid("entries must be a non-empty list".into())),
    };
    if entries.len() > MAX_ENTRIES {
        return Err(Invalid(format!("too many entries: {} (max {MAX_ENTRIES})", entries.len())));
    }

    // Validate everything before touching the CPU: no half-applied curves.
    let mut validated = Vec::with_capacity(entries.len());
    let mut seen = HashSet::new();
    for (i, e) in entries.iter().enumerate() {
        let e = e.as_object().ok_or_else(|| Invalid(format!("entry[{i}] must be an object")))?;
        let ccd = require_int(e.get("ccd"), &format!("entry[{i}].ccd"), 0, FIELD_MAX)?;
        let ccx = require_int(e.get("ccx"), &format!("entry[{i}].ccx"), 0, FIELD_MAX)?;
        let core = require_int(e.get("core"), &format!("entry[{i}].core"), 0, FIELD_MAX)?;
        let coper = require_int(e.get("coper"), &format!("entry[{i}].coper"), CO_MIN, CO_MAX)?;
        if !seen.insert((ccd, ccx, core)) {
            return Err(Invalid(format!("duplicate slot in batch: ccd={ccd} ccx={ccx} core={core}")));
        }
        validated.push((ccd, ccx, core, coper));
    }

    Ok((entries, validated))
}

fn check_core_updates(spec: &Spec, updates: &[CoreUpdate]) -> Result<(), Invalid> {
    for (i, &(ccd, ccx, core, coper)) in updates.iter().enumerate() {
        spec.check_coper(ccd, ccx, core, coper).map_err(|m| Invalid(format!("entry[{i}]: {m}")))?;
    }
    Ok(())
}

fn reset_before_batch(params: &Map<String, Value>) -> bool {
    params.get("reset").and_then(Value::as_bool).unwrap_or(true)
}

fn preview(op: &str, params: &Map<String, Value>) -> Result<Value, Invalid> {
    let spec = smu::host_spec().map_err(Invalid)?;
    let plan = match op {
        "set_coall" | "reset" => {
            let value = if op == "reset" { 0 } else {
                require_int(params.get("value"), "value", CO_MIN, CO_MAX)?
            };
            spec.check_coall(value).map_err(Invalid)?;
            json!({"all_core": value})
        }
        "set_coper_batch" => {
            let (_, updates) = parse_core_updates(params)?;
            check_core_updates(spec, &updates)?;
            let entries: Vec<_> = updates.iter().map(|&(ccd, ccx, core, coper)|
                json!({"ccd": ccd, "ccx": ccx, "core": core, "coper": coper})).collect();
            json!({"reset_first": reset_before_batch(params), "entries": entries})
        }
        _ => return Err(Invalid("preview supports only Curve Optimizer writes".into())),
    };
    Ok(json!({"ok": true, "dry_run": true, "family": spec.name, "op": op, "plan": plan,
        "live_readback": false, "physical_slot_map_verified": false}))
}

fn op_set_coper_batch(p: &Map<String, Value>) -> Result<Value, Invalid> {
    let (entries, validated) = parse_core_updates(p)?;
    let mut smu = match open_smu() { Ok(s) => s, Err(e) => return Ok(e) };
    check_core_updates(smu.spec(), &validated)?;

    // This write path does not take a live snapshot. Restore the caller's "prev"
    // (the last applied offset it knows of) when provided, or stock otherwise.
    let prevs: Vec<Option<i64>> = entries.iter().zip(&validated).map(|(e, &(ccd, ccx, core, _))| {
        e.get("prev").and_then(Value::as_i64)
            .filter(|&v| smu.spec().check_coper(ccd, ccx, core, v).is_ok())
    }).collect();
    // Stock first: cores the batch does not name must not keep the previous profile's offsets.
    // ("reset": false opts out.) Rolling back then means all-core 0, since the old state is gone.
    let reset_first = reset_before_batch(p);
    if reset_first {
        if let Err(e) = smu.set_coall(0) {
            return Ok(json!({"ok": false, "error": format!("reset to stock failed: {}", e.message()), "state": "unknown"}));
        }
        // The SMU needs a moment to finish applying the all-core reset; the first per-core message
        // sent right behind it can be answered with garbage or ignored.
        std::thread::sleep(Duration::from_millis(150));
    }
    let mut all_ok = true;
    let mut touched: Vec<usize> = Vec::new(); // entries that may have reached the SMU
    let mut results: Vec<Value> = Vec::new();
    for (i, &(ccd, ccx, core, coper)) in validated.iter().enumerate() {
        if i > 0 { std::thread::sleep(Duration::from_millis(3)); } // keep the SMU's command pace
        let (ok, msg) = match smu.set_coper(ccd, ccx, core, coper) {
            Ok(()) => { touched.push(i); (true, "OK".to_owned()) }
            Err(e) => {
                if e.is_fatal() { touched.push(i); } // bus died mid-write: may have landed
                (false, e.message().to_owned())
            }
        };
        all_ok &= ok;
        results.push(json!({"ok": ok, "message": msg, "ccd": ccd, "ccx": ccx, "core": core, "coper": coper}));
        if !ok { break; } // all-or-nothing: stop at the first failure and undo
    }
    if all_ok { return Ok(json!({"ok": true, "results": results})); }
    for &(ccd, ccx, core, coper) in validated.iter().skip(results.len()) {
        results.push(json!({"ok": false, "skipped": true, "message": "not written (earlier entry failed)", "ccd": ccd, "ccx": ccx, "core": core, "coper": coper}));
    }
    if reset_first {
        // Stock is the only safe fallback when the caller lacks a complete prior
        // snapshot. When every entry supplies a
        // previous value, first reset to stock then replay those values. This
        // restores the named slots; unnamed prior slots cannot be reconstructed.
        let reset = smu.set_coall(0);
        let mut rolled = vec![json!({"ok": reset.is_ok(), "message": reset.as_ref().err().map_or("OK", |e| e.message()), "coall": 0})];
        if reset.is_err() {
            return Ok(json!({"ok": false, "results": results, "rollback": rolled, "state": "unknown"}));
        }
        if prevs.iter().all(Option::is_some) {
            std::thread::sleep(Duration::from_millis(150));
            let mut clean = true;
            for (i, &(ccd, ccx, core, _)) in validated.iter().enumerate() {
                let back = prevs[i].expect("checked above");
                let r = smu.set_coper(ccd, ccx, core, back);
                clean &= r.is_ok();
                rolled.push(json!({"ok": r.is_ok(), "message": r.as_ref().err().map_or("OK", |e| e.message()),
                                  "ccd": ccd, "ccx": ccx, "core": core, "coper": back}));
                if !clean { break; }
                std::thread::sleep(Duration::from_millis(3));
            }
            return Ok(json!({"ok": false, "results": results, "rollback": rolled,
                             "state": if clean { "partial_original" } else { "unknown" },
                             "note": "restored caller-provided previous offsets for the listed slots; other prior offsets cannot be recovered"}));
        }
        return Ok(json!({"ok": false, "results": results, "state": "stock", "rollback": rolled,
                         "note": "caller did not supply previous values for every slot; reverted to stock"}));
    }
    let mut rolled: Vec<Value> = Vec::new();
    let mut explicit = true;
    let mut clean = true;
    for &i in touched.iter().rev() {
        let (ccd, ccx, core, _) = validated[i];
        let back = prevs[i].unwrap_or_else(|| { explicit = false; 0 });
        let r = smu.set_coper(ccd, ccx, core, back);
        clean &= r.is_ok();
        rolled.push(json!({"ok": r.is_ok(), "message": r.err().map_or("OK".to_owned(), |e| e.message().to_owned()), "ccd": ccd, "ccx": ccx, "core": core, "coper": back}));
    }
    // This path did not issue an all-core reset. A zero used for one touched
    // slot never establishes the state of the rest of the curve.
    let state = if !clean { "unknown" } else if explicit { "original" } else { "partial_original" };
    Ok(json!({"ok": false, "results": results, "rollback": rolled, "state": state,
              "note": "No live snapshot was taken; undo writes the caller's 'prev' per entry, else 0 (stock)"}))
}

fn op_reset(_: &Map<String, Value>) -> Result<Value, Invalid> {
    Ok(apply_coall(0))
}

/// Samples until the GUI closes stdin (tab hidden / app gone) or stdout goes away.
fn monitor_stream(p: &Map<String, Value>) -> Value {
    let stop_at = stream::monitor_deadline();
    let mut s = match centurion_helpers::ryzen_mon::Sampler::open() {
        Ok(s) => s,
        Err(e) => return json!({"ok": false, "error": e}),
    };
    let interval = p.get("interval_ms").and_then(Value::as_u64).unwrap_or(1000).clamp(500, 10_000);
    let mut pending = Vec::new();
    loop {
        // The SMU's limit view (PPT / TDC / EDC / THM) rides along when ryzen_smu exports its PM table.
        let mut v = s.sample();
        if p.get("limits").and_then(Value::as_bool).unwrap_or(false) { v["pm"] = centurion_helpers::pmtable::sample(); }
        if !stream::emit_line(&v) || Instant::now() >= stop_at { break; }
        if stream::wait_stdin(interval, &mut pending).is_none() { break; }
    }
    json!({"ok": true, "stream_end": true})
}

fn run() -> Value {
    let req = match stream::read_request_line(MAX_STDIN_BYTES) { Ok(v) => v, Err(e) => return e };
    let Some(obj) = req.as_object() else {
        return json!({"ok": false, "error": "payload must be a JSON object"});
    };
    let op = obj.get("op").and_then(Value::as_str).unwrap_or("");
    let empty = Map::new();
    let params = match obj.get("params") {
        None | Some(Value::Null) => &empty,
        Some(Value::Object(m)) => m,
        _ => return json!({"ok": false, "error": "params must be a JSON object"}),
    };
    if op == "readback_status" { return readback_status(); }
    if op == "preview" {
        let action = obj["action"].as_str().unwrap_or("");
        return preview(action, params).unwrap_or_else(|Invalid(m)|
            json!({"ok": false, "dry_run": true, "error": format!("invalid request: {m}")}));
    }
    if op == "monitor_stream" { return monitor_stream(params); }
    if op == "read_curve" {
        // Share the lock with CO writers so a reset/batch cannot split the snapshot.
        let _lock = match helper_lock("ryzen-co-helper") {
            Ok(lock) => lock,
            Err(error) => return json!({"ok": false, "error": error}),
        };
        return match smu::read_curve() {
            Ok(offsets) => json!({"ok": true, "live_readback": true, "offsets": offsets}),
            Err(error) => json!({"ok": false, "error": error}),
        };
    }
    let handler: fn(&Map<String, Value>) -> Result<Value, Invalid> = match op {
        "set_coall" => op_set_coall,
        "set_coper_batch" => op_set_coper_batch,
        "reset" => op_reset,
        "probe" => op_probe,
        _ => return json!({"ok": false, "error": format!("unknown op: {op}")}),
    };
    centurion_helpers::watchdog(120);
    // New Curve Optimizer offsets need the unlocked GUI. Probe and reset to 0 do not.
    if matches!(op, "set_coall" | "set_coper_batch") {
        if let Some(r) = centurion_helpers::unlock::refuse(&req) { return r; }
    }
    if let Some(r) = refuse_during_calibration() { return r; }
    let _lock = match centurion_helpers::helper_lock("ryzen-co-helper") { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    let mut out = handler(params).unwrap_or_else(|Invalid(m)| json!({"ok": false, "error": format!("invalid request: {m}")}));
    if out["ok"] == true && matches!(op, "set_coall" | "set_coper_batch" | "reset") {
        out["verification"] = json!("mailbox_acknowledged");
    }
    if out["ok"] != true {
        if let Some(state) = failure_state(&out) { write_state(&state); }
    }
    if out["ok"] == true {
        // The whole Curve Optimizer state after this write (per-core batches update their cores).
        let values = record_state(op, params);
        let rec = |state: &str| centurion_helpers::ocjournal::record_values("cpu_co", state, values.as_ref());
        // Curve journal (Health → Curve stability). A saved profile applied by name (scenes, tray) is
        // journalled by that name, like the Intel and NVIDIA helpers, so the curve guard can offer it back.
        let profile = params.get("profile").and_then(Value::as_str).filter(|n| !n.is_empty() && n.len() <= 64);
        match (op, profile) {
            ("reset", _) => centurion_helpers::ocjournal::record("cpu_co", "reset"),
            ("set_coall", p) => match (params.get("value").and_then(Value::as_i64), p) {
                (Some(0), _) => centurion_helpers::ocjournal::record("cpu_co", "reset"),
                (Some(_), Some(n)) => rec(&format!("profile:{n}")),
                (Some(v), None) => rec(&format!("all-core {v}")),
                (None, _) => {}
            },
            ("set_coper_batch", Some(n)) => rec(&format!("profile:{n}")),
            ("set_coper_batch", None) => rec("per-core"),
            _ => {}
        }
    }
    out
}

/// A failed write can leave the hardware different from its last recorded state.
fn failure_state(out: &Value) -> Option<Value> {
    match out["state"].as_str() {
        // Caller-supplied rollback values are not hardware evidence and can
        // differ from the last acknowledged record. Invalidate that record.
        Some("original") => Some(json!({"state": "unknown"})),
        Some("stock") => Some(json!({"state": "reset"})),
        Some(_) => Some(json!({"state": "unknown"})),
        None if out.get("applied").is_some() => Some(json!({"state": "unknown"})),
        None => None,
    }
}

fn write_state(state: &Value) {
    if secure_dir("/run/centurion").is_ok() {
        let _ = write_root_file(centurion_helpers::calctx::CO_STATE, state.to_string().as_bytes());
    }
}

/// Last acknowledged CO settings on this boot. Calibration uses this record
/// as context. All-core offsets replace the record, and per-core patches
/// update a known baseline or leave it unknown.
fn record_state(op: &str, params: &Map<String, Value>) -> Option<Value> {
    let mut st: Value = read_root_file(centurion_helpers::calctx::CO_STATE, 64 * 1024).and_then(|s| serde_json::from_str(&s).ok())
        .filter(|v: &Value| v["state"].is_object() || v["state"].is_string())
        .unwrap_or_else(|| json!({"state": "unknown"}));
    match op {
        "reset" => st = json!({"state": "reset"}),
        "set_coall" => st = json!({"state": {"all": params.get("value").cloned().unwrap_or(Value::Null)}}),
        "set_coper_batch" => {
            let reset_first = reset_before_batch(params);
            // Without the stock reset in front, an unknown prior state remains unknown.
            if !reset_first && st["state"] == "unknown" {
                write_state(&st);
                return None;
            }
            if reset_first || !st["state"].is_object() { st["state"] = json!({}); }
            for e in params.get("entries").and_then(Value::as_array).into_iter().flatten() {
                let k = format!("{}.{}.{}", e["ccd"], e["ccx"], e["core"]);
                st["state"][k] = e["coper"].clone();
            }
        }
        _ => return None,
    }
    write_state(&st);
    st["state"].is_object().then(|| st["state"].clone())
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
    fn ints_strict() {
        assert!(require_int(Some(&json!(true)), "v", -50, 20).is_err());
        assert!(require_int(Some(&json!(-20.0)), "v", -50, 20).is_err());
        assert!(require_int(Some(&json!(21)), "v", -50, 20).is_err());
        assert_eq!(require_int(Some(&json!(-50)), "v", -50, 20).ok(), Some(-50));
    }
    #[test]
    fn duplicate_rejected_before_hardware() {
        let p = json!({"entries": [{"ccd":0,"ccx":0,"core":1,"coper":-10},
                                    {"ccd":0,"ccx":0,"core":1,"coper":-5}]});
        assert!(op_set_coper_batch(p.as_object().unwrap()).is_err());
    }

    // ── property tests ──────────────────────────────────────────────────────
    use proptest::prelude::*;

    proptest! {
        #![proptest_config(ProptestConfig { failure_persistence: None, ..ProptestConfig::default() })]

        /// Only a JSON integer inside [lo, hi] is accepted - never a float, string, bool or null,
        /// and never a value outside the bounds, for any bounds.
        #[test]
        fn require_int_is_strict(n in any::<i64>(), lo in -60i64..0, hi in 0i64..30, f in any::<f64>(), s in ".{0,8}") {
            match require_int(Some(&json!(n)), "v", lo, hi) {
                Ok(v) => { prop_assert_eq!(v, n); prop_assert!((lo..=hi).contains(&n)); }
                Err(_) => prop_assert!(!(lo..=hi).contains(&n)),
            }
            if f.is_finite() { prop_assert!(require_int(Some(&json!(f)), "v", lo, hi).is_err()); }
            prop_assert!(require_int(Some(&json!(s)), "v", lo, hi).is_err());
            prop_assert!(require_int(Some(&Value::Null), "v", lo, hi).is_err());
            prop_assert!(require_int(None, "v", lo, hi).is_err());
        }

        /// u64 beyond i64::MAX is refused, not wrapped into range.
        #[test]
        fn require_int_refuses_huge_u64(n in (i64::MAX as u64 + 1)..=u64::MAX) {
            prop_assert!(require_int(Some(&json!(n)), "v", -50, 20).is_err());
        }
    }
}

#[cfg(test)]
mod state_tests {
    use super::*;

    #[test]
    fn failed_writes_never_leave_a_stale_stock_record() {
        assert_eq!(failure_state(&json!({"ok": false, "state": "original"})), Some(json!({"state": "unknown"})));
        assert_eq!(failure_state(&json!({"ok": false, "state": "stock"})), Some(json!({"state": "reset"})));
        for st in ["unknown", "partial_original"] {
            assert_eq!(failure_state(&json!({"ok": false, "state": st})), Some(json!({"state": "unknown"})));
        }
        // set_coall failing on the SMU: the command may have landed and the reply got lost.
        assert_eq!(failure_state(&json!({"ok": false, "error": "timeout", "applied": {"coall": -10}})), Some(json!({"state": "unknown"})));
        // Refused before anything was sent (no SMU, bad range): the record still holds.
        assert_eq!(failure_state(&json!({"ok": false, "error": "no SMU"})), None);
    }
}
