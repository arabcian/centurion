//! Root helper for the Ryzen Curve Optimizer applet.
//! Port of ryzen_curve_optimizer_helper.py -- same JSON protocol:
//!   {"op": "set_coall", "params": {"value": -20}}
//!   {"op": "set_coper_batch", "params": {"entries": [{ccd,ccx,core,coper}, ...]}}
//!       both take an optional "profile": NAME (≤ 64 bytes, used in the curve journal)
//!       Named scene requests return "unchanged": true if verified active offsets already match.
//!   {"op": "trial_apply", "action": "set_coall" | "set_coper_batch", "params": {...}}
//!       Returns a trial ID and boot-clock deadline on success.
//!   {"op": "trial_keep" | "trial_revert" | "trial_status", "params": {"trial": ID}}   trial_keep needs the unlocked window
//!   Offsets below -35 require "allow_extreme": true in params.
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
//!   {"op": "pm_telemetry_stream"}
//!       read-only: one Fire Range PM table sample per second until stdin EOF.
//!
//! The SMU is driven natively (centurion_helpers::smu): family table, mailbox addresses and
//! opcodes are fixed constants cross-checked against RyzenAdj, the answer is polled for at most
//! one second, and no opcode ever comes from the request. Out-of-range values are rejected,
//! never clamped.

use centurion_helpers::*;
use centurion_helpers::calctx::CO_LOCK;
use centurion_helpers::smu::{self, CurveOffsets, Smu, Spec, CO_EXTREME_THRESHOLD};
use centurion_helpers::stream;
use serde_json::{json, Map, Value};
use std::collections::HashSet;
use std::time::Instant;

#[path = "ryzen-co/curve.rs"]
mod curve;
#[path = "ryzen-co/trial.rs"]
mod trial;
use curve::{CurveWrite, Verification};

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

fn probe() -> Value {
    match open_smu() {
        Ok(smu) => {
            let s = smu.spec();
            json!({"ok": true, "family": s.name, "mailbox": s.mailbox, "backend": smu.backend(),
                   "lockdown": centurion_helpers::smu::lockdown_active(),
                   "per_core": s.per_core, "max_ccd": s.max_ccd, "co_min": s.co_min, "co_max": s.co_max})
        }
        Err(e) => e,
    }
}

type CoreUpdate = (i64, i64, i64, i64);

fn parse_core_updates(p: &Map<String, Value>) -> Result<Vec<CoreUpdate>, Invalid> {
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

    Ok(validated)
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

fn parse_write(op: &str, params: &Map<String, Value>, spec: &Spec) -> Result<CurveWrite, Invalid> {
    match op {
        "set_coall" | "reset" => {
            let value = if op == "reset" { 0 } else {
                require_int(params.get("value"), "value", CO_MIN, CO_MAX)?
            };
            spec.check_coall(value).map_err(Invalid)?;
            Ok(CurveWrite::All(value))
        }
        "set_coper_batch" => {
            let entries = parse_core_updates(params)?;
            check_core_updates(spec, &entries)?;
            Ok(CurveWrite::PerCore { entries, reset_first: reset_before_batch(params) })
        }
        _ => Err(Invalid("expected a Curve Optimizer write".into())),
    }
}

fn preview(op: &str, params: &Map<String, Value>) -> Result<Value, Invalid> {
    let spec = smu::host_spec().map_err(Invalid)?;
    let write = parse_write(op, params, spec)?;
    Ok(json!({"ok": true, "dry_run": true, "family": spec.name, "op": op, "plan": write.preview(),
        "requires_extreme_confirmation": write.below(CO_EXTREME_THRESHOLD),
        "extreme_threshold": CO_EXTREME_THRESHOLD,
        "live_readback": false, "physical_slot_map_verified": false}))
}

fn apply(
    op: &str,
    timed: bool,
    write: &CurveWrite,
    spec: &Spec,
    skip_unchanged: bool,
    read_before: impl FnOnce() -> Result<CurveOffsets, String>,
    open_writer: impl FnOnce() -> Result<Smu, String>,
) -> Result<Value, String> {
    let reset = op == "reset";
    let before = if reset {
        None
    } else {
        match read_before() {
            Ok(before) => Some(before),
            Err(error) if timed || write.is_per_core() => {
                return Ok(json!({"ok": false, "verification": "unavailable",
                    "error": format!("No offsets written: cannot capture a restorable live curve: {error}")}));
            }
            // Preserve regular all-core writes on firmware without readback.
            // Without a snapshot there is no supported rollback for this path.
            Err(_) => None,
        }
    };
    let baseline = before.as_ref().map(|before| write.capture_with_target(spec, before)).transpose()?;
    if skip_unchanged {
        if let Some(offsets) = baseline.as_ref().and_then(|baseline| write.matching_offsets(baseline)) {
            return Ok(json!({"ok": true, "unchanged": true, "verification": "verified", "offsets": offsets}));
        }
    }
    let mut smu = open_writer()?;
    // Arm the detached rollback before the first write. The worker and all
    // other Centurion CO requests share the lock held by run().
    let mut pending = if timed {
        Some(trial::arm(baseline.clone().ok_or("No live trial baseline")?)?)
    } else {
        None
    };
    write_state(&json!({"state": "unknown"}));
    let (mut out, write_error) = write.send(&mut smu, before.as_ref());
    let first = curve::read_settled();
    let second = curve::read_settled();
    let after = if matches!(write.verify(before.as_ref(),&second),Verification::Verified) {
        second.clone()
    } else {curve::read_settled()};
    let verification = write.verify(before.as_ref(), &after);
    verification.report(&mut out);
    // Preserve the sampled post-write comparison even when failure triggers rollback.
    out["verification_rows"] = json!(write.verification_rows(before.as_ref(), &after));
    // A changing readback may belong to another writer. Never claim a proven
    // clamp without a firmware limit, or overwrite an external curve blindly.
    let changed = matches!((&first, &after), (Ok(a), Ok(b)) if a != b);
    let changed=changed || matches!((&first,&second),(Ok(a),Ok(b)) if a!=b);
    let lost_target=matches!(write.verify(before.as_ref(),&first),Verification::Verified)
        && matches!(write.verify(before.as_ref(),&second),Verification::Mismatch(_));
    let conflict = (lost_target || (changed && !matches!(verification, Verification::Verified))) && write_error.is_none();
    if conflict && pending.is_some() {
        out["verification"]=json!("conflict");
        out["conflict"] = json!(true);
        out["ok"] = json!(false);
        out["error"] = json!("Unstable readback during timed trial");
        if let Some(trial) = pending.as_mut() { let _ = trial::restore(trial, &mut out); }
        return Ok(out);
    }
    if conflict {
        out["ok"] = json!(false);
        out["verification"] = json!("conflict");
        out["state"] = json!("unknown");
        out["error"] = json!("CO changed between delayed reads; inspect the live curve");
        return Ok(out);
    }
    if let (Some(old), Ok(now)) = (&before, &after) {
        if matches!(verification, Verification::Mismatch(_)) && now.cores.len() == old.cores.len()
            && now.cores.iter().zip(&old.cores).all(|(n,b)| {
                let target = write.expected_offset(b);
                (n.ccd,n.slot) == (b.ccd,b.slot) && (i64::from(n.coper) == target ||
                    ((target.min(i64::from(b.coper))+1..target.max(i64::from(b.coper))).contains(&i64::from(n.coper))))
            }) {
            out["possible_clamp"] = json!(true);
            if first.as_ref().ok()==Some(now) && second.as_ref().ok()==Some(now) {
                out["verification_class"]=json!("clamped");
                out["classification_basis"]=json!("inferred from three stable bounded readbacks");
            }
        }
    }

    let failed = write_error.is_some() || matches!(verification, Verification::Mismatch(_))
        || (baseline.is_some() && !matches!(verification, Verification::Verified));
    if failed {
        out["ok"] = json!(false);
        out["error"] = json!(write_error.as_deref().or(verification.detail()).unwrap_or("CO write failed"));
        out["state"] = json!("unknown");
        if let Some(trial) = pending.as_mut() {
            let _ = trial::restore(trial, &mut out);
        } else if let Some(baseline) = baseline {
            baseline.restore(&mut smu, &mut out);
        }
        return Ok(out);
    }

    out["ok"] = json!(true);
    if let Ok(offsets) = &after {
        out["offsets"] = json!(offsets);
    }
    if let Some(trial) = pending.as_mut() {
        if trial.expired().unwrap_or(true) {
            out["ok"] = json!(false);
            out["error"] = json!("The trial expired before the write could be confirmed");
            let _ = trial::restore(trial, &mut out);
        } else {
            out["trial"] = json!(trial.id);
            out["deadline_ms"] = json!(trial.deadline_ms);
        }
    }
    Ok(out)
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

fn pm_telemetry_stream() -> Value {
    let stop_at = stream::monitor_deadline();
    let mut pending = Vec::new();
    let mut delay_ms = 1;
    while stream::wait_stdin(delay_ms, &mut pending).is_some() {
        let started = Instant::now();
        if started >= stop_at {
            return json!({"ok": true, "stream_end": true, "renew": true});
        }
        let sample = centurion_helpers::pmtable::telemetry();
        if !stream::emit_line(&json!({"pm": sample})) {
            break;
        }
        delay_ms = 1000_u64.saturating_sub(started.elapsed().as_millis() as u64).max(1);
    }
    json!({"ok": true, "stream_end": true})
}

fn run() -> Value {
    let req = match stream::read_request_line(MAX_STDIN_BYTES) { Ok(v) => v, Err(e) => return e };
    let Some(obj) = req.as_object() else {
        return json!({"ok": false, "error": "payload must be a JSON object"});
    };
    let request_op = obj.get("op").and_then(Value::as_str).unwrap_or("");
    let timed = request_op == "trial_apply";
    let op = if timed {
        match obj.get("action").and_then(Value::as_str) {
            Some(action @ ("set_coall" | "set_coper_batch")) => action,
            _ => return json!({"ok": false, "error": "trial_apply requires an offset write action"}),
        }
    } else {
        request_op
    };
    let empty = Map::new();
    let params = match obj.get("params") {
        None | Some(Value::Null) => &empty,
        Some(Value::Object(m)) => m,
        _ => return json!({"ok": false, "error": "params must be a JSON object"}),
    };
    if matches!(op,"advanced_read"|"advanced_trial"|"advanced_preset") {
        if op!="advanced_read" {
            if let Some(error)=bootguard::should_skip() {return json!({"ok":false,"error":error})}
        }
        if let Some(r)=refuse_during_calibration() {return r}
        return trial::preset::run(params,op).unwrap_or_else(|error|json!({"ok":false,"error":error}));
    }
    if op == "aod_inventory" {
        let _guard=match calctx::hardware_lock() {
            Ok(lock)=>lock, Err(error)=>return json!({"ok":false,"error":error}),
        };
        if let Some(r)=refuse_during_calibration() {return r}
        return aod_inventory::read().unwrap_or_else(|error|json!({"ok":false,"error":error}));
    }
    if op == "curve_capabilities" {
        if let Some(r)=refuse_during_calibration() {return r}
        let _lock = match calctx::hardware_lock() {
            Ok(lock) => lock, Err(error) => return json!({"ok":false,"error":error}),
        };
        let limits = pmtable::sample();
        let mobile: Vec<_> = limits["limits"].as_array().into_iter().flatten()
            .filter(|v| matches!(v["name"].as_str(),Some("STAPM"|"PPT fast"|"PPT slow"|"APU slow"))).collect();
        let matrix=smu::advanced::inventory();
        let features=&matrix["features"];
        let policy=|name:&str| {
            if features[name]["mapped"]!=true {"unavailable"}
            else if features[name]["experimental_chiplet"]==true {"experimental_chiplet_trial_keep"}
            else if features[name]["write_profile"]!=true {"read_only"}
            else if name=="ppt" {"qualified_reduction_trial_only"}
            else {"qualified_trial_only"}
        };
        let candidates=|names:&[&'static str]| names.iter().copied()
            .filter(|name|features[*name]["mapped"]==true).collect::<Vec<_>>();
        return json!({"ok":true,"cpu":readback_status(),"bios":machine::info().bios.version,
            "hardware_matrix":matrix,
            "factory":smu::advanced::factory_limits().unwrap_or_else(|error|json!({"error":error})),
            "pm":limits,"mobile_limits":mobile,"mobile_trials":candidates(&["stapm","fast","slow"]),
            "curve_shaper":{"rows":5,"columns":3,"read":if features["shaper"]["mapped"]==true {"advanced_read"} else {"unavailable"},"write":policy("shaper")},
            "igpu_co":policy("igpu"),"live_pbo_write":policy("ppt"),
            "pbo_trials":candidates(&["ppt","tdc","edc","tctl","scalar","fmax"]),"boot_hold":bootguard::should_skip(),
            "aod":memory_spd::discover_aod()});
    }
    if op == "readback_status" { return readback_status(); }
    if op == "preview" {
        let action = obj.get("action").and_then(Value::as_str).unwrap_or("");
        return preview(action, params).unwrap_or_else(|Invalid(m)|
            json!({"ok": false, "dry_run": true, "error": format!("invalid request: {m}")}));
    }
    if op == "monitor_stream" { return monitor_stream(params); }
    if op == "pm_telemetry_stream" { return pm_telemetry_stream(); }
    if matches!(op, "read_curve" | "probe") {
        if op == "probe" {
            if let Some(r) = refuse_during_calibration() { return r; }
        }
        // Share the lock with CO writers so a reset/batch cannot split the snapshot.
        let _lock = match helper_lock(CO_LOCK) {
            Ok(lock) => lock,
            Err(error) => return json!({"ok": false, "error": error}),
        };
        if op == "probe" { return probe(); }
        return match smu::read_curve() {
            Ok(offsets) => json!({"ok": true, "live_readback": true, "offsets": offsets}),
            Err(error) => json!({"ok": false, "error": error}),
        };
    }
    let is_trial_control = matches!(op, "trial_keep" | "trial_revert" | "trial_status");
    if !is_trial_control && !matches!(op, "set_coall" | "set_coper_batch" | "reset") {
        return json!({"ok": false, "error": format!("unknown op: {op}")});
    }
    if is_trial_control {
        return trial::control(op, params).unwrap_or_else(|error| json!({"ok": false, "error": error}));
    }

    let (spec, write) = match smu::host_spec().map_err(Invalid)
        .and_then(|spec| parse_write(op, params, spec).map(|write| (spec, write))) {
        Ok(plan) => plan,
        Err(Invalid(m)) => return json!({"ok": false, "error": format!("invalid request: {m}")}),
    };
    // Validate the confirmation before unlock::refuse can record a scene approval.
    if write.below(CO_EXTREME_THRESHOLD) && params.get("allow_extreme").and_then(Value::as_bool) != Some(true) {
        return json!({"ok": false, "error": format!("Offsets below {CO_EXTREME_THRESHOLD} require explicit confirmation"),
            "requires_extreme_confirmation": true, "extreme_threshold": CO_EXTREME_THRESHOLD});
    }
    if op != "reset" && obj.get("scene").and_then(Value::as_bool) == Some(true) {
        if let Some(error) = bootguard::should_skip() {
            return json!({"ok":false,"boot_guard":true,"error":error});
        }
    }
    if op != "reset" {
        if let Some(r) = unlock::refuse(&req) { return r; }
    }
    let _lock = match helper_lock(CO_LOCK) {
        Ok(l) => l,
        Err(e) => return json!({"ok": false, "error": e}),
    };
    if let Some(r) = refuse_during_calibration() { return r; }
    // Explicit stock recovery supersedes any outstanding trial. Normal
    // applies cannot race a trial's rollback or overwrite its saved curve.
    if let Err(error) = trial::before_write(op == "reset") {
        return json!({"ok": false, "error": error});
    }
    let profile = params.get("profile").and_then(Value::as_str).filter(|n| !n.is_empty() && n.len() <= 64);
    let skip_unchanged = obj.get("scene").and_then(Value::as_bool) == Some(true)
        && profile.is_some() && !timed && op != "reset";
    let mut out = apply(op, timed, &write, spec, skip_unchanged, smu::read_curve, Smu::open)
        .unwrap_or_else(|error| json!({"ok": false, "error": error}));
    if out.get("verification_class").is_none() {out["verification_class"]=out["verification"].clone();}
    report_verification(op, profile, &out);
    if op == "reset" && out["ok"] == true {
        if let Err(error) = trial::clear_after_reset() {
            out["ok"] = json!(false);
            out["error"] = json!(format!("Reset sent, but the Ryzen CO trial could not be cleared: {error}"));
            out["state"] = json!("unknown");
        }
    }
    if out["ok"] != true && !(timed && out.get("rollback_verification").is_some()) {
        update_after_failure(&out);
    }

    if out["ok"] == true {
        // Keep the context current even when the matching curve was applied elsewhere.
        let values = if let Ok(offsets) = serde_json::from_value(out["offsets"].clone()) {
            record_readback(&offsets)
        } else {
            record_state(op, params)
        };
        if out["unchanged"] == true { return out; }
        let rec = |state: &str| centurion_helpers::ocjournal::record_values("cpu_co", state, values.as_ref());
        // Curve journal (Health → Curve stability). A saved profile applied by name (scenes, tray) is
        // journalled by that name, like the Intel and NVIDIA helpers, so the curve guard can offer it back.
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

/// Leaves a mismatched or unavailable live verification for the desktop session to
/// notify, whichever caller (tab, scene, tray, game mode, resume) sent the write.
fn report_verification(op: &str, profile: Option<&str>, out: &Value) {
    if !matches!(out["verification"].as_str(), Some("mismatch" | "unavailable" | "conflict")) { return; }
    let t_ms = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_millis() as u64);
    let alert = json!({"t_ms": t_ms, "op": op, "profile": profile, "verification": out["verification"],
        "detail": out["verification_detail"], "error": out["error"], "state": out["state"],
        "rollback_verification": out["rollback_verification"]});
    if secure_dir("/run/centurion").is_ok() {
        let _ = write_root_file(centurion_helpers::calctx::CO_VERIFY_ALERT, alert.to_string().as_bytes());
    }
}

/// A failed write either restored an observed curve or invalidated the last record.
fn update_after_failure(out: &Value) {
    if let Ok(offsets) = serde_json::from_value(out["restored_offsets"].clone()) {
        let values = record_readback(&offsets);
        let label = match offsets.coall {
            Some(0) => "reset".into(),
            Some(value) => format!("all-core {value}"),
            None => "per-core".into(),
        };
        ocjournal::record_values("cpu_co", &label, values.as_ref());
    } else if out["state"] == "unknown" {
        write_state(&json!({"state": "unknown"}));
        ocjournal::record("cpu_co", "unknown");
    }
}

fn record_readback(offsets: &CurveOffsets) -> Option<Value> {
    let state = match offsets.coall {
        Some(0) => json!("reset"),
        Some(value) => json!({"all": value}),
        None => Value::Object(offsets.cores.iter()
            .map(|core| (format!("{}.0.{}", core.ccd, core.slot), json!(core.coper)))
            .collect()),
    };
    write_state(&json!({"state": state}));
    state.is_object().then_some(state)
}

fn write_state(state: &Value) {
    if secure_dir("/run/centurion").is_ok() {
        let _ = write_root_file(centurion_helpers::calctx::CO_STATE, state.to_string().as_bytes());
    }
}

/// Some processors cannot read active offsets. Keep the existing acknowledged
/// all-core context for those processors, but mark verification in the reply.
fn record_state(op: &str, params: &Map<String, Value>) -> Option<Value> {
    let state = match op {
        "reset" => json!("reset"),
        "set_coall" => json!({"all": params.get("value")}),
        _ => return None,
    };
    write_state(&json!({"state": state}));
    state.is_object().then_some(state)
}

fn main() {
    init();
    centurion_helpers::watchdog(120);
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    if !args.is_empty() {
        let result = match args.as_slice() {
            [flag, id, deadline] if flag == "--trial-worker" => trial::worker(id, deadline),
            _ => Err("invalid Ryzen CO helper arguments".into()),
        };
        if let Err(error) = result {
            eprintln!("{error}");
            std::process::exit(1);
        }
        return;
    }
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
        assert!(parse_core_updates(p.as_object().unwrap()).is_err());
    }

    #[test]
    fn scene_only_skips_opening_writer_on_verified_match() {
        let spec = smu::spec_for(smu::Family::FireRange);
        let live = || Ok(CurveOffsets { coall: Some(-20), cores: vec![smu::CoreOffset { ccd: 0, slot: 3, coper: -20 }] });
        let missing = || Err("readback unavailable".into());
        let writer = || Err("reached writer".into());

        let all = CurveWrite::All(-20);
        let out = apply("set_coall", false, &all, spec, true, live, writer).unwrap();
        assert_eq!(out["ok"], true);
        assert_eq!(out["unchanged"], true);
        assert_eq!(out["verification"], "verified");
        assert_eq!(out["offsets"], json!(live().unwrap()));

        let different = CurveWrite::All(-25);
        assert_eq!(apply("set_coall", false, &different, spec, true, live, writer).unwrap_err(), "reached writer");
        assert_eq!(apply("set_coall", false, &all, spec, true, missing, writer).unwrap_err(), "reached writer");
        assert_eq!(apply("set_coall", false, &all, spec, false, live, writer).unwrap_err(), "reached writer");

        let batch = CurveWrite::PerCore { entries: vec![(0, 0, 3, -20)], reset_first: true };
        let out = apply("set_coper_batch", false, &batch, spec, true, live, writer).unwrap();
        assert_eq!(out["unchanged"], true);
        let out = apply("set_coper_batch", false, &batch, spec, true, missing, writer).unwrap();
        assert_eq!(out["ok"], false);
        assert_eq!(out["verification"], "unavailable");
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
