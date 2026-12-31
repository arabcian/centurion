//! nvcurve root helper — pkexec target for the NVIDIA tab.
//! Port of apps/nvcurve/root_helper.py; same JSON protocol:
//!   stdin  {"op": "<name>", ...op fields at top level...}
//!   stdout {"ok": bool, "message"|"error": str}
//!
//! Everything runs in-process on one NvAPI session. Unlike the Python
//! version nothing is delegated to `python3 -m nvcurve` subprocesses, so
//! there is no interpreter, PYTHONPATH or child environment to harden.

use nvcurve::atomicio::{ensure_dir, write_bytes, write_json};
use nvcurve::config::{Config, PERSISTENT_CONFIG_FILE};
use nvcurve::hal::limits;
use nvcurve::profiles::apply::run_autoload;
use nvcurve::profiles::native::{is_canonical_profile_name, ProfileData};
use nvcurve::{logging, ops, trial};
use serde_json::{json, Map, Value};
use std::io::Read;
use std::path::{Path, PathBuf};

const PROFILES_DIR: &str = "/etc/nvcurve/profiles";
const RESULT_DIR: &str = "/run/nvcurve-gui";
const READ_RESULT: &str = "nvcurve_read.json";
const APPLY_RESULT: &str = "nvcurve_apply_result.json";
const RESET_RESULT: &str = "nvcurve_reset_result.json";

const MAX_PROFILE_BYTES: usize = 256 * 1024;
const MAX_STDIN_BYTES: usize = 1024 * 1024;
const MAX_CURVE_POINTS: i64 = 255; // == CT_POINTS

type Obj = Map<String, Value>;
type OpResult = Result<String, String>;

// ── helpers ─────────────────────────────────────────────────────────────────

fn config() -> Config {
    let mut cfg = Config::load(Path::new(PERSISTENT_CONFIG_FILE));
    // Writes always land in PROFILES_DIR; apply must read the same place.
    cfg.profile_dir = PROFILES_DIR.into();
    cfg
}

fn profile_file(name: &str) -> PathBuf { Path::new(PROFILES_DIR).join(format!("{name}.json")) }

fn name_param<'a>(p: &'a Obj, key: &str) -> Result<&'a str, String> {
    p.get(key).and_then(Value::as_str).filter(|n| is_canonical_profile_name(n))
        .ok_or_else(|| "Invalid profile name".to_string())
}

/// Result files for the unprivileged GUI: root-owned 0755 dir that must not
/// be a symlink; the file is replaced atomically (never opened through a
/// pre-planted link).
fn write_result(file: &str, v: &Value, request: &Obj) {
    // Correlate the atomic result with the caller, not filesystem wall-clock time.
    let mut result = v.clone();
    if let Some(id) = request.get("request_id").and_then(Value::as_str)
        .filter(|id| id.len() == 36 && id.bytes().all(|b| b.is_ascii_hexdigit() || b == b'-')) {
        result["request_id"] = json!(id);
    }
    let dir = Path::new(RESULT_DIR);
    if let Ok(md) = std::fs::symlink_metadata(dir) {
        if !md.is_dir() { log::warn!("{RESULT_DIR} is not a directory — result not written"); return; }
    }
    if ensure_dir(dir, 0o755).is_err() { return; }
    if let Err(e) = write_json(&dir.join(file), &result, 0o644) { log::warn!("result write failed: {e}"); }
}

fn refresh_result(file: &str, request: &Obj) {
    if let Ok(v) = ops::read_curve_retry(0, 2) { write_result(file, &v, request); }
}

fn is_int(v: &Value) -> Option<i64> { v.as_i64().filter(|_| v.is_i64() || v.is_u64()) }

/// Schema for profile_data (port of _validate_profile_data).
fn validate_profile_data(d: &Obj) -> Result<(), String> {
    const BOUNDS: &[(&str, i64, i64)] = &[
        // Plausibility only: power limit and memory offset are re-checked against the
        // driver's live range at apply time (safety::validate_limits).
        ("mem_offset_mhz", -10_000, 10_000), ("power_limit_w", 1, 1_000),
        ("mem_locked_min_mhz", 1, nvcurve::safety::MAX_MEM_CLOCK_MHZ), ("mem_locked_max_mhz", 1, nvcurve::safety::MAX_MEM_CLOCK_MHZ),
        ("gpu_clock_cap_mhz", 210, 4_000), ("gpu_clock_comp_mhz", 0, nvcurve::safety::MAX_CLOCK_COMP_MHZ),
        ("flatten_from", 0, MAX_CURVE_POINTS - 1), ("flatten_mhz", 1, 10_000),
    ];
    for (k, v) in d {
        if v.is_null() {
            if !["gpu_uuid","voltage_layout","gpu_name","curve_deltas","mem_offset_mhz","power_limit_w","mem_locked_min_mhz","mem_locked_max_mhz","gpu_clock_cap_mhz","gpu_clock_comp_mhz","flatten_from","flatten_mhz"].contains(&k.as_str()) { return Err(format!("Unknown or required null field {k}")); }
            continue;
        }
        match k.as_str() {
            "name" | "gpu_name" => if !v.as_str().is_some_and(|s| s.len() <= 256) {
                return Err(format!("field {k:?} must be a str of at most 256 bytes"));
            },
            "gpu_uuid" => if !v.is_string() { return Err("gpu_uuid must be a string".into()); },
            "voltage_layout" => if !v.is_array() { return Err("voltage_layout must be an array".into()); },
            "curve_deltas" => if !v.is_object() { return Err(format!("field {k:?} must be dict")); },
            _ => match BOUNDS.iter().find(|b| b.0 == k) {
                Some(&(_, lo, hi)) => {
                    let n = is_int(v).ok_or_else(|| format!("field {k:?} must be an integer"))?;
                    if !(lo..=hi).contains(&n) {
                        return Err(format!("field {k:?} value {n} outside plausible range ({lo}..{hi})"));
                    }
                }
                None => return Err(format!("unknown profile field: {k:?}")),
            },
        }
    }
    if let Some(n) = d.get("name").and_then(Value::as_str) {
        if !is_canonical_profile_name(n) { return Err("profile_data 'name' field has an invalid name".into()); }
    }
    if let Some(Value::Object(deltas)) = d.get("curve_deltas") {
        // The helper's own overclock cap, independent of the GUI: root-owned config, never
        // above the driver's +1000 MHz.
        let up = config().max_delta_khz.min(nvcurve::nvapi::MAX_DELTA_KHZ);
        if deltas.len() as i64 > MAX_CURVE_POINTS {
            return Err(format!("curve_deltas has too many entries (max {MAX_CURVE_POINTS})"));
        }
        for (pk, dv) in deltas {
            let digits = pk.strip_prefix('-').unwrap_or(pk);
            if digits.is_empty() || !digits.bytes().all(|b| b.is_ascii_digit()) {
                return Err(format!("curve_deltas key {pk:?} is not an integer string"));
            }
            match pk.parse::<i64>() {
                Ok(i) if (0..MAX_CURVE_POINTS).contains(&i) => {}
                _ => return Err(format!("curve_deltas point index {pk} out of range")),
            }
            let dl = is_int(dv).ok_or_else(|| format!("curve_deltas value for point {pk} must be an integer"))?;
            if !(nvcurve::nvapi::MIN_DELTA_KHZ..=up).contains(&dl) {
                return Err(format!("curve_deltas delta for point {pk} ({dl} kHz) is outside {}..{up} kHz \
                                    (overclock cap: max_delta_khz in {})", nvcurve::nvapi::MIN_DELTA_KHZ,
                                   nvcurve::config::PERSISTENT_CONFIG_FILE));
            }
        }
    }
    if let (Some(lo), Some(hi)) = (d.get("mem_locked_min_mhz").and_then(is_int), d.get("mem_locked_max_mhz").and_then(is_int)) {
        if lo > hi {
            return Err(format!("mem_locked_min_mhz ({lo}) is greater than mem_locked_max_mhz ({hi})"));
        }
    }
    ProfileData::from_value(Value::Object(d.clone()), "helper profile")?.validate_structure()?;
    Ok(())
}

// ── ops ─────────────────────────────────────────────────────────────────────

fn op_read_gpu_curve(p: &Obj) -> OpResult {
    let v = ops::read_curve_retry(0, 2).map_err(|e| format!("Failed to read V/F curve: {e}"))?;
    write_result(READ_RESULT, &v, p);
    Ok("Curve read successfully.".into())
}

// Optional preflight for the GUI's edited curve. Legacy named profiles keep their
// existing hardware validation path. This is layout/name identity, not a UUID.
fn check_expected_curve(p: &Obj, observed: &Value) -> Result<(), String> {
    let (Some(name), Some(points)) = (p.get("expected_gpu").and_then(Value::as_str), p.get("expected_points").and_then(Value::as_array)) else {
        return Err("Incomplete curve identity".into());
    };
    if name.is_empty() || points.is_empty() || points.len() > MAX_CURVE_POINTS as usize || observed["gpu"].as_str() != Some(name) {
        return Err("GPU or curve identity changed; read the curve again".into());
    }
    let rows = observed["vf_curve"].as_array().ok_or("Missing live curve")?;
    let live: Vec<Value> = rows.iter().filter(|r| r["domain"] == "gpu")
        .map(|r| json!([r["index"], r["volt_uV"]])).collect();
    if &live != points { return Err("GPU voltage layout changed; read the curve again".into()); }
    Ok(())
}

fn op_apply_gpu_offsets(p: &Obj) -> OpResult {
    let name = name_param(p, "profile_name")?;
    let data = p.get("profile_data").and_then(Value::as_object).ok_or("profile_data must be an object")?;
    let text = serde_json::to_string_pretty(data).map_err(|e| e.to_string())?;
    if text.len() > MAX_PROFILE_BYTES { return Err("profile_data too large".into()); }
    validate_profile_data(data).map_err(|e| format!("Invalid profile_data: {e}"))?;
    if let Some(embedded) = data.get("name").and_then(Value::as_str) {
        if embedded != name {
            return Err(format!("profile_data 'name' ({embedded:?}) does not match profile_name ({name:?})"));
        }
    }
    let expected_gpu = p.get("expected_gpu").and_then(Value::as_str).ok_or("Missing expected GPU")?;
    let expected_points = p.get("expected_points").ok_or("Missing expected points")?;
    let expected_device = p.get("expected_device").filter(|v| v.is_object()).ok_or("Missing verified GPU identity; update GUI and read curve again")?;
    let observed = ops::read_curve_retry(0, 2)?;
    check_expected_curve(p, &observed)?;
    if &observed["device_identity"] != expected_device { return Err("GPU device identity changed; read curve again".into()); }
    let profile = ProfileData::from_value(Value::Object(data.clone()), name)?;
    profile.validate_structure()?;
    let trial_id = trial::arm(p, &profile)?;
    let mut out = match nvcurve::profiles::apply::apply_profile_checked(0,&profile,&config(),Some((expected_gpu,expected_points,expected_device))) {
        Ok(out) => out, Err(e) => { trial::failed(trial_id.as_deref(), &e); return Err(e); }
    };
    if !out.errors.is_empty() { let e=out.errors.join("; "); trial::failed(trial_id.as_deref(), &e); return Err(e); }
    trial::finish(trial_id.as_deref()).map_err(|e| format!("GPU apply succeeded but trial verification failed: {e}"))?;
    // Stored only now: a refused or rolled back draft must not replace the last one that was applied.
    if let Err(e) = ensure_dir(Path::new(PROFILES_DIR), 0o755).and_then(|()| write_bytes(&profile_file(name), text.as_bytes(), 0o644)) {
        out.warnings.push(format!("the applied curve could not be stored as {name}: {e}"));
    }
    let mut msg = format!("Profile '{name}' applied and verified.");
    for warning in out.warnings { msg.push('\n'); msg.push_str(&warning); }
    if let Ok(mut v) = ops::read_curve_retry(0, 2) {
        // Receipt belongs to the actual checked apply, not the earlier Validate button.
        v["apply_plan"] = json!({"schema":1,"device_identity":expected_device,
            "points":out.point_plan,"scope":"gpu_point_plan_only"});
        write_result(APPLY_RESULT, &v, p);
    }
    Ok(msg)
}

fn op_apply_named_profile(p: &Obj) -> OpResult {
    let name = name_param(p, "name")?;
    if name=="_live" { return Err("Reserved internal profile name".into()); }
    if !profile_file(name).is_file() { return Err(format!("Profile not found: {name}")); }
    let profile = nvcurve::profiles::native::load_profile(&profile_file(name))?;
    let trial_id = trial::arm(p, &profile)?;
    // Apply the same parsed data used to derive the scoped rollback.
    let out = match nvcurve::profiles::apply::apply_profile_checked(0, &profile, &config(), None) {
        Ok(out) => out, Err(e) => { trial::failed(trial_id.as_deref(), &e); return Err(e); }
    };
    if !out.errors.is_empty() { let e=out.errors.join("; "); trial::failed(trial_id.as_deref(), &e); return Err(e); }
    trial::finish(trial_id.as_deref()).map_err(|e| format!("GPU apply succeeded but trial verification failed: {e}"))?;
    let mut msg = format!("Profile '{name}' applied and verified.");
    for warning in out.warnings { msg.push('\n'); msg.push_str(&warning); }
    if let Ok(v) = ops::read_curve_retry(0, 2) {
        write_result(APPLY_RESULT, &v, p);
    }
    Ok(msg)
}

thread_local! {
    /// Per-component reset outcome, merged into the reply by `run` (the GUI clears only the settings
    /// whose release was verified).
    static COMPONENTS: std::cell::RefCell<Option<Value>> = const { std::cell::RefCell::new(None) };
}

fn report_result(r: ops::ResetReport) -> OpResult {
    COMPONENTS.with(|c| *c.borrow_mut() = Some(Value::Object(r.components.clone())));
    let mut msg = r.done.join("; ");
    if !r.ok() { return Err(format!("{}{}{}", msg, if msg.is_empty() { "" } else { "\n" }, r.errs.join("; "))); }
    if msg.is_empty() { msg = "Already at stock.".into(); }
    Ok(msg)
}

fn op_reset_gpu_curve(p: &Obj) -> OpResult {
    let result = match p.get("origin").and_then(Value::as_str) {
        Some("trial") => trial::decide(p,false),
        Some("scene") => report_result(ops::reset_scene_verified(0)),
        // The guard after a driver fault: the VRAM offset may be the cause as well, and so may a running trial.
        _ => {
            let trial = trial::stop();
            let reset = report_result(ops::reset_scene_verified(0));
            trial.and(reset)
        }
    };
    refresh_result(RESET_RESULT, p);
    result
}

fn op_set_vram_memlock(p: &Obj) -> OpResult {
    let (Some(lo), Some(hi)) = (p.get("min_mhz").and_then(is_int), p.get("max_mhz").and_then(is_int)) else {
        return Err("min_mhz/max_mhz must be integers".into());
    };
    if lo <= 0 || hi <= 0 || lo > hi || hi > nvcurve::safety::mem_clock_ceiling(0) {
        return Err("Invalid min_mhz/max_mhz range".into());
    }
    nvcurve::hal::gpu::require_single_profile_target(0)?;
    limits::set_mem_locked_clocks(lo as u32, hi as u32, 0)?;
    Ok(match limits::get_current_mem_clock(0) {
        Some(actual) if actual as i64 != hi => format!(
            "Requested lock: {lo}–{hi} MHz — driver resolved to {actual} MHz (nearest supported stock clock)."),
        _ => format!("Memory clock locked to {lo}–{hi} MHz."),
    })
}

/// Core clock cap. min defaults to the lowest clock (0 lets the driver pick),
/// so the GPU still idles down; only the top is held.
fn op_set_gpu_clocklock(p: &Obj) -> OpResult {
    let Some(hi) = p.get("max_mhz").and_then(is_int) else { return Err("max_mhz must be an integer".into()) };
    let lo = p.get("min_mhz").and_then(is_int).unwrap_or(0);
    if !(210..=4000).contains(&hi) || lo < 0 || lo > hi {
        return Err("max_mhz must be 210–4000 and min_mhz 0–max_mhz".into());
    }
    ops::guard_standalone_cap(Some((lo as u32, hi as u32)))?;
    limits::set_gpu_locked_clocks(lo as u32, hi as u32, 0)?;
    Ok(format!("GPU core clock capped at {hi} MHz (until unlocked, reboot or driver reload)."))
}

fn op_reset_gpu_clocklock(_: &Obj) -> OpResult {
    ops::guard_standalone_cap(None)?;
    limits::reset_gpu_locked_clocks(0)?;
    Ok("GPU core clock unlocked (back to the V/F curve's own maximum).".into())
}

fn op_reset_all(p: &Obj) -> OpResult {
    let report = ops::reset_everything(0);
    refresh_result(RESET_RESULT, p);
    report_result(report)
}

fn op_set_powermizer(p: &Obj) -> OpResult {
    let mode = p.get("mode").and_then(Value::as_str).ok_or("mode must be a string")?;
    if limits::power_mizer_mode_id(mode).is_none() { return Err(format!("unknown PowerMizer mode {mode:?}")); }
    nvcurve::hal::gpu::require_single_profile_target(0)?;
    limits::set_power_mizer(0, mode)?;
    Ok(format!("PowerMizer set to {mode}."))
}

/// Sensors that may need root on some drivers (register reads) — the GUI
/// reads them in-process first and only falls back to this.
fn op_read_sensors(_: &Obj) -> OpResult {
    Ok(ops::sensors_json(0).to_string())
}

fn op_reset_vram_memlock(_: &Obj) -> OpResult {
    nvcurve::hal::gpu::require_single_profile_target(0)?;
    limits::reset_mem_locked_clocks(0)?;
    Ok("Memory clock unlocked (returned to driver/P-state control).".into())
}

fn op_write_nvcurve_profile(p: &Obj) -> OpResult {
    let name = name_param(p, "name")?;
    if name == "_live" { return Err("Reserved internal profile name".into()); }
    let content = p.get("content").and_then(Value::as_str).ok_or("content must be a string")?;
    if content.len() > MAX_PROFILE_BYTES { return Err("content too large".into()); }
    let parsed: Value = serde_json::from_str(content).map_err(|e| format!("content is not valid JSON: {e}"))?;
    // Stricter than the Python helper (which only checked "is JSON"): the file
    // is later read and applied by root, so it gets the same schema check as
    // apply_gpu_offsets.
    let obj = parsed.as_object().ok_or("content must be a JSON object")?;
    validate_profile_data(obj).map_err(|e| format!("Invalid profile content: {e}"))?;
    let profile = ProfileData::from_value(parsed.clone(), name)?;
    if profile.name != name { return Err("Embedded profile name does not match filename".into()); }
    profile.validate_structure()?;
    ensure_dir(Path::new(PROFILES_DIR), 0o755).map_err(|e| format!("Could not prepare {PROFILES_DIR}: {e}"))?;
    let target = profile_file(name);
    if p.get("replace_existing").and_then(Value::as_bool) == Some(false) && target.exists() {
        return Err(format!("Profile already exists: {name}"));
    }
    write_json(&target, &parsed, 0o644).map_err(|e| format!("Could not write profile: {e}"))?;
    Ok(format!("Profile written: {}", target.display()))
}

fn op_delete_nvcurve_profile(p: &Obj) -> OpResult {
    let name = name_param(p, "name")?;
    let target = profile_file(name);
    if !target.is_file() { return Err(format!("Profile not found: {name}")); }
    if name == "_live" { return Err("Reserved internal profile name".into()); }
    // Clear the boot reference before unlinking: a failure must not leave a default pointing
    // at a deleted file. If unlink fails the profile remains available, but no longer autoloads.
    let previous=ops::persistent_load(PERSISTENT_CONFIG_FILE)?;
    let cleared = ops::clear_default_references(name)?;
    if let Err(e)=std::fs::remove_file(&target) {
        if cleared {
            ops::persistent_save(PERSISTENT_CONFIG_FILE,&previous)
                .map_err(|restore|format!("Profile delete failed ({e}); default reference restore also failed: {restore}"))?;
        }
        return Err(format!("Could not delete profile: {e}"));
    }
    Ok(format!("Profile '{name}' deleted.{}", if cleared { " Default cleared too." } else { "" }))
}

fn op_set_default_gpu_profile(p: &Obj) -> OpResult {
    let clear = p.get("clear").and_then(Value::as_bool).unwrap_or(false);
    let name = if clear { None } else {
        let n = name_param(p, "name")?;
        if n == "_live" { return Err("Reserved internal profile name".into()); }
        if !profile_file(n).is_file() { return Err(format!("Profile not found: {n}")); }
        nvcurve::profiles::native::load_profile(&profile_file(n))?;
        Some(n)
    };
    ops::set_default_profile(0, name)?;
    Ok(match name {
        None => "Auto-load profile cleared for GPU 0.".into(),
        Some(n) => format!("Auto-load profile set to '{n}' for GPU 0."),
    })
}

fn op_run_gpu_autoload(_: &Obj) -> OpResult {
    let code = run_autoload(&config());
    let text = logging::take_captured().join("\n");
    if code != 0 {
        return Err(if text.is_empty() { format!("autoload failed (code {code})") } else { text });
    }
    Ok(if text.is_empty() { "No default GPU profile configured.".into() } else { text })
}

fn dispatch(op: &str) -> Option<fn(&Obj) -> OpResult> {
    Some(match op {
        "read_gpu_curve" => op_read_gpu_curve,
        "apply_gpu_offsets" => op_apply_gpu_offsets,
        "apply_named_profile" => op_apply_named_profile,
        "reset_gpu_curve" => op_reset_gpu_curve,
        "keep_gpu_trial" => |p| trial::decide(p,true),
        "reset_all" => op_reset_all,
        "set_powermizer" => op_set_powermizer,
        "read_sensors" => op_read_sensors,
        "set_vram_memlock" => op_set_vram_memlock,
        "reset_vram_memlock" => op_reset_vram_memlock,
        "set_gpu_clocklock" => op_set_gpu_clocklock,
        "reset_gpu_clocklock" => op_reset_gpu_clocklock,
        "write_nvcurve_profile" => op_write_nvcurve_profile,
        "delete_nvcurve_profile" => op_delete_nvcurve_profile,
        "set_default_gpu_profile" => op_set_default_gpu_profile,
        "run_gpu_autoload" => op_run_gpu_autoload,
        _ => return None,
    })
}

/// Ops that put a new value on the GPU or change what loads at boot: only from the Centurion window that was
/// unlocked with the PIN (centurion_helpers::unlock). Reads and resets are not. A scene or game mode may repeat a stored
/// profile that was applied from the unlocked window before (`authorization`). The boot service is `nvcurve autoload`.
const NEW_VALUE_OPS: &[&str] = &["apply_gpu_offsets", "apply_named_profile", "run_gpu_autoload", "set_powermizer", "set_vram_memlock",
                                 "set_gpu_clocklock", "write_nvcurve_profile", "set_default_gpu_profile"];

/// What the PIN gate is asked about. A stored profile is approved by its name alone (its values change only through the
/// unlocked window); applying it by hand needs that window and approves it for scenes, like a saved CPU profile.
fn authorization(op: &str, payload: &Value) -> Value {
    if op != "apply_named_profile" { return payload.clone(); }
    json!({"op": op, "name": payload["name"], "scene": true, "approve": payload["scene"] != true || payload["approve"] == true})
}

/// Ops that change the GPU's live state. While centurion-calibrate holds the machine
/// (/run/centurion/calibrating.json, centurion_helpers::calibration_hold) they are refused, like the other
/// hardware helpers do. Unlike centurion_helpers::refuse_during_calibration there is no exception for the
/// holder itself: centurion-calibrate does not drive the GPU curve through this helper.
const CURVE_WRITES: &[&str] = &["keep_gpu_trial", "apply_gpu_offsets", "apply_named_profile", "run_gpu_autoload", "reset_gpu_curve", "reset_all", "set_powermizer",
                                "set_vram_memlock", "reset_vram_memlock", "set_gpu_clocklock", "reset_gpu_clocklock"];

fn run() -> Value {
    if unsafe { libc::geteuid() } != 0 {
        return json!({"ok": false, "error": "root_helper must run as root"});
    }
    // pkexec passes the caller's umask through; pin it once for every op.
    // No core dumps either (same as centurion_helpers::init): a crash must not leave
    // root memory (NvAPI session state) in a file other tools might pick up.
    unsafe {
        libc::umask(0o022);
        let zero = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
        libc::setrlimit(libc::RLIMIT_CORE, &zero);
        // Hard run-time bound (see centurion_helpers::watchdog): the GUI cannot kill a root helper.
        libc::alarm(180);
    }
    logging::init(log::Level::Info, true);

    let mut raw = Vec::new();
    if let Err(e) = std::io::stdin().lock().take(MAX_STDIN_BYTES as u64 + 1).read_to_end(&mut raw) {
        return json!({"ok": false, "error": format!("failed to read stdin: {e}")});
    }
    if raw.len() > MAX_STDIN_BYTES { return json!({"ok": false, "error": "stdin payload too large"}); }
    let text = match String::from_utf8(raw) {
        Ok(t) => t,
        Err(e) => return json!({"ok": false, "error": format!("stdin is not valid UTF-8: {e}")}),
    };
    let payload: Value = match serde_json::from_str(&text) {
        Ok(v) => v,
        Err(e) => return json!({"ok": false, "error": format!("Invalid JSON on stdin: {e}")}),
    };
    let Some(obj) = payload.as_object() else {
        return json!({"ok": false, "error": "Payload must be a JSON object"});
    };
    let op = obj.get("op").and_then(Value::as_str).unwrap_or("");
    let Some(handler) = dispatch(op) else {
        return json!({"ok": false, "error": format!("Unknown or disallowed op: {}", obj.get("op").cloned().unwrap_or(Value::Null))});
    };
    let profile_change = matches!(op, "delete_nvcurve_profile" | "write_nvcurve_profile" | "set_default_gpu_profile");
    if !profile_change && NEW_VALUE_OPS.contains(&op) {
        if let Some(r) = centurion_helpers::unlock::refuse(&authorization(op, &payload)) { return r; }
    }
    if CURVE_WRITES.contains(&op) {
        if let Some(pid) = centurion_helpers::calibration_hold() {
            return json!({"ok": false, "calibrating": true, "error": format!(
                "centurion-calibrate (pid {pid}) is measuring: power profile, firmware limits, fan and curves stay as they are until it ends")});
        }
    }
    // New GPU state only on a recognised machine (as every other helper); resets stay available everywhere.
    if CURVE_WRITES.contains(&op) && !op.starts_with("reset") && op!="keep_gpu_trial" {
        if let Err(error) = centurion_helpers::machine::check() {
            return json!({"ok": false, "unsupported": true, "error": error});
        }
    }
    let _hardware = match CURVE_WRITES.contains(&op)
        .then(|| if op.starts_with("reset") || op=="keep_gpu_trial" { centurion_helpers::calctx::recovery_lock() } else { centurion_helpers::calctx::hardware_lock() }).transpose() {
        Ok(lock) => lock, Err(error) => return json!({"ok":false,"error":error}),
    };
    // Raw sensor register reads take the same GPU write lock as the writes.
    let _lock = match ops::gpu_write_lock() {
        Ok(f) => f,
        Err(e) => return json!({"ok": false, "error": e}),
    };
    // Recheck the live window grant after waiting for the GPU resource.
    // Profile edits and deletion never replay a scene approval.
    if profile_change {
        if let Some(r) = centurion_helpers::unlock::refuse(&Value::Null) { return r; }
    } else if NEW_VALUE_OPS.contains(&op) {
        if let Some(r) = centurion_helpers::unlock::refuse(&authorization(op, &payload)) { return r; }
    }
    // A calibration may have acquired its hold while this request waited.
    if CURVE_WRITES.contains(&op) {
        if let Some(pid) = centurion_helpers::calibration_hold() {
            return json!({"ok": false, "calibrating": true, "error": format!("calibration (pid {pid}) started while waiting for GPU lock")});
        }
    }
    // Refuse new writes while a verified trial owns the GPU. Reset All supersedes it once it
    // succeeded, the guard's reset ends it itself; Keep/Revert are ID-bound decisions.
    let origin = obj.get("origin").and_then(Value::as_str);
    let ends_trial = matches!(op, "keep_gpu_trial" | "reset_all") || (op == "reset_gpu_curve" && origin != Some("scene"));
    if CURVE_WRITES.contains(&op) && !ends_trial {
        if let Err(error) = trial::before_write() { return json!({"ok": false, "error": error}); }
    }
    COMPONENTS.with(|c| *c.borrow_mut() = None);
    let mut result = handler(obj);
    if op == "reset_all" {
        if let Err(e) = trial::reset_all_ended(result.is_ok()) { result = result.map(|m| format!("{m}\nThe trial journal could not be closed: {e}")); }
    }
    let components = COMPONENTS.with(|c| c.borrow_mut().take());
    let mut reply = match result {
        Ok(m) => {
            // Curve journal (Health → Curve stability): which curve is in effect from now on.
            match op {
                "apply_gpu_offsets" => nvcurve::ocjournal::record_observed("custom", obj.get("profile_data").map(nvcurve::ocjournal::values).as_ref()),
                "apply_named_profile" => if let Ok(name) = name_param(obj, "name") {
                    let profile=nvcurve::profiles::native::load_profile(&profile_file(name)).ok().map(|p|nvcurve::ocjournal::values(&p.to_value()));
                    nvcurve::ocjournal::record_observed(&format!("profile:{name}"),profile.as_ref());
                },
                // Resets write their own line (ops::reset_vf_offsets_verified).
                _ => {}
            }
            json!({"ok": true, "message": m})
        }
        Err(e) => json!({"ok": false, "error": e}),
    };
    if let Some(c) = components { reply["components"] = c; }
    reply
}

fn main() {
    let args:Vec<_>=std::env::args().collect();
    if args.len()==3 && args[1]==trial::WORKER_ARG {
        logging::init(log::Level::Info,true);
        std::process::exit(if trial::worker(&args[2]).is_ok() {0} else {1});
    }
    let mut v = run();
    if let Some(o) = v.as_object_mut() { o.insert("helper_version".into(), json!(env!("CARGO_PKG_VERSION"))); }
    println!("{v}");
    std::process::exit(if v["ok"] == true { 0 } else { 1 });
}

#[cfg(test)]
mod tests {
    use super::*;
    fn o(v: Value) -> Obj { v.as_object().unwrap().clone() }
    #[test]
    fn stored_profiles_need_the_window_or_an_approval() {
        assert!(NEW_VALUE_OPS.contains(&"apply_named_profile") && NEW_VALUE_OPS.contains(&"run_gpu_autoload"));
        assert!(!NEW_VALUE_OPS.iter().any(|op| op.starts_with("reset") || op.starts_with("keep") || op.starts_with("read")));
        // By hand: needs the unlocked window, whatever else the request says.
        let by_hand = authorization("apply_named_profile", &json!({"op":"apply_named_profile","name":"A","trial":true,"request_id":"x"}));
        assert_eq!(by_hand, json!({"op":"apply_named_profile","name":"A","scene":true,"approve":true}));
        // A scene: only a profile that was applied from the unlocked window before.
        let scene = authorization("apply_named_profile", &json!({"op":"apply_named_profile","name":"A","scene":true}));
        assert_eq!(scene["approve"], false);
        let digest = centurion_helpers::unlock::payload_digest;
        assert_eq!(digest(&by_hand), digest(&scene));
        assert_eq!(digest(&scene), digest(&json!({"op":"apply_named_profile","name":"A"})), "what the window asks scene_approvals about");
        assert_ne!(digest(&scene), digest(&authorization("apply_named_profile", &json!({"name":"B","scene":true}))));
        let typed = json!({"op":"set_powermizer","mode":"auto"});
        assert_eq!(authorization("set_powermizer", &typed), typed);
    }
    /// Audit NV-43/44: each is refused before anything is written under /etc.
    #[test]
    fn reserved_and_mismatched_profile_names() {
        let write = |name: &str, content: &str| op_write_nvcurve_profile(&o(json!({"name":name,"content":content})));
        assert!(write("_live", r#"{"name":"_live"}"#).is_err());
        assert!(write("audit-a", "{}").is_err());
        assert!(write("audit-a", r#"{"name":"audit-b"}"#).is_err());
        assert!(op_set_default_gpu_profile(&o(json!({"name":"_live"}))).is_err());
    }
    #[test]
    fn edited_curve_identity() {
        let observed = json!({"gpu":"A", "vf_curve":[{"domain":"gpu","index":3,"volt_uV":600000}]});
        assert!(check_expected_curve(&o(json!({"expected_gpu":"A","expected_points":[[3,600000]]})), &observed).is_ok());
        assert!(check_expected_curve(&o(json!({"expected_gpu":"B","expected_points":[[3,600000]]})), &observed).is_err());
        assert!(check_expected_curve(&o(json!({"expected_gpu":"A","expected_points":[[4,600000]]})), &observed).is_err());
    }
    #[test]
    fn schema() {
        assert!(validate_profile_data(&o(json!({"name":"A (b)","curve_deltas":{"0":-15000,"126":0},
            "mem_offset_mhz":500,"power_limit_w":175,"gpu_name":"RTX","mem_locked_min_mhz":null}))).is_ok());
        for bad in [
            json!({"evil": 1}),
            json!({"power_limit_w": true}),
            json!({"power_limit_w": 99999}),
            json!({"mem_offset_mhz": 1.5}),
            json!({"curve_deltas": {"x": 1}}),
            json!({"curve_deltas": {"600": 1}}),
            json!({"curve_deltas": {"-1": 1}}),
            json!({"curve_deltas": {"1": 3000000}}),
            json!({"curve_deltas": {"1": false}}),
            json!({"mem_locked_min_mhz": 9000, "mem_locked_max_mhz": 8000}),
            json!({"name": "../x"}),
        ] {
            assert!(validate_profile_data(&o(bad.clone())).is_err(), "{bad}");
        }
    }
}
