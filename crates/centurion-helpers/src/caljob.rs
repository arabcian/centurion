//! GUI-started calibration lifecycle. The admin helper only acknowledges a bounded
//! request; a detached supervisor owns a specific child and publishes a receipt.
//! Cancellation is a run-id-scoped root file, never a caller-supplied PID/signal.
use serde_json::{json, Value};
use std::{io::Read, os::unix::process::CommandExt, path::Path, process::{Command, Stdio}, sync::{Arc, Mutex, atomic::{AtomicBool, AtomicU64, Ordering}}, time::{Duration, Instant, SystemTime, UNIX_EPOCH}};

const EXE: &str = "/usr/bin/centurion-calibrate";
const STATUS: &str = "/run/centurion/calibrate-now.json";
const CANCEL: &str = "/run/centurion/calibrate-now-stop.json";
const PROGRESS: &str = "/run/centurion/calibrate-now-progress.json";
const SCENE: &str = "/run/centurion/calibrate-now-scene.json";
const VERIFY: &str = "/run/centurion/verify-now-preset.json";
/// What an ended calibration left unmeasured (`note_rest`). On disk, so it outlives a crash and a power cut.
const REST: &str = "/var/lib/centurion/calibrate-resume.json";
const PRESET_MAX: u64 = 256 * 1024;
const VERIFY_ROUNDS: u64 = 4;
const COMMAND_LOCK: &str = "calibrate-now-command";
const MAX: u64 = 8192;
/// Longest unattended run a request may ask for: this many sessions of up to an hour.
pub const MAX_SESSIONS: u64 = 12;
pub const INTERRUPTED: i32 = 130;
static STOP: AtomicBool = AtomicBool::new(false);
static SESSION: AtomicU64 = AtomicU64::new(0);
static WRITE_LIMITED: AtomicBool = AtomicBool::new(false);

fn now() -> u64 { SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default().as_secs() }
fn valid_id(id: &str) -> bool { id.len() == 32 && id.bytes().all(|b| b.is_ascii_hexdigit()) }
fn read(path: &str) -> Option<Value> { crate::read_root_file(path, MAX).and_then(|s| serde_json::from_str(&s).ok()).filter(Value::is_object) }
pub fn status() -> Value { read(STATUS).unwrap_or_else(|| json!({"state":"none"})) }
fn active(state: &Value) -> bool { matches!(state["state"].as_str(), Some("starting" | "running" | "stopping")) }
fn identity(state: &Value) -> Option<(i32, u64)> {
    Some((i32::try_from(state["pid"].as_i64()?).ok().filter(|p| *p > 1)?, state["start"].as_u64()?))
}
fn live(state: &Value) -> bool {
    active(state) && identity(state).is_some_and(|(pid, start)| crate::proc_start_time(pid) == Some(start))
}
fn write_status(s: &mut Value) -> Result<(), String> {
    s["updated"] = json!(now());
    crate::write_root_file(STATUS, s.to_string().as_bytes())
}
fn root() -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 { return Err("calibration control requires administrator authorization".into()); }
    crate::secure_dir("/run/centurion")
}
fn params(req: &Value) -> Result<(u64, u64), String> {
    let sessions = req["sessions"].as_u64().filter(|x| (1..=MAX_SESSIONS).contains(x));
    let budget = req["budget"].as_u64().filter(|x| (5..=60).contains(x));
    match (sessions, budget) { (Some(s), Some(b)) => Ok((s, b)), _ => Err(format!("sessions must be 1..{MAX_SESSIONS} and budget 5..60 whole minutes")) }
}
fn scene_name(req: &Value) -> Result<Option<&str>, String> {
    match req.get("scene") {
        None | Some(Value::Null) => Ok(None),
        Some(Value::String(s)) if s.is_empty() => Ok(None),
        // The legacy CLI checks flags across argv, so even an otherwise valid
        // scene named "--restore" must never be passed as an argument.
        Some(Value::String(s)) if !s.starts_with('-') && crate::calctx::valid_scene_name(s) => Ok(Some(s)),
        _ => Err("invalid calibration scene name".into()),
    }
}
fn scene_snapshot(id: &str, scene: &str) -> Result<Value, String> {
    crate::read_root_file(SCENE, crate::calctx::BOOT_FLAG_MAX)
        .and_then(|s| serde_json::from_str::<Value>(&s).ok())
        .filter(|s| matches_id(s, id) && s["scene"].as_str() == Some(scene) && s["scene_power"].is_object())
        .map(|s| s["scene_power"].clone()).ok_or_else(|| "authorized scene power snapshot unavailable".into())
}
/// Only the root-owned snapshot taken at administrator authorization is used;
/// never reread the user-writable scene after launch.
pub fn scene(scene: &str) -> Result<Value, String> {
    let id = std::env::var("CENTURION_CALIBRATE_RUN_ID").map_err(|_| "missing managed run id")?;
    scene_snapshot(&id, scene)
}
// A managed verification accepts only a named, approved preset snapshot.
/// The caller supplies the exact values it reviewed and goal/weight criteria,
/// not a file path, command line, or arbitrary tuning values.
fn preset_name(v: &Value) -> Result<&str, String> {
    v.as_str().filter(|s| !s.is_empty() && s.len() <= 64 && !s.starts_with(['.', '-'])
        && !s.contains("..") && s.bytes().all(|c| c.is_ascii_alphanumeric() || b" _-.".contains(&c)))
        .ok_or_else(|| "invalid verification preset name".into())
}
pub fn valid_weights(v: &Value) -> bool {
    v.as_object().is_some_and(|o| o.iter().all(|(k, v)| crate::autotune::Weights::KEYS.contains(&k.as_str())
        && v.as_f64().is_some_and(|n| n.is_finite() && (0.0..=3.0).contains(&n))))
}
/// The user's own weights a calibration plans for besides the four goals: `{"goal", "weights"}`.
fn own_weights(req: &Value) -> Result<Option<(&str, &Value)>, String> {
    let own = &req["own"];
    if own.is_null() { return Ok(None); }
    let goal = own["goal"].as_str().filter(|s| crate::autotune::Goal::ALL.iter().any(|g| g.key() == *s)).ok_or("invalid calibration goal")?;
    if !valid_weights(&own["weights"]) { return Err("invalid calibration weights".into()); }
    Ok(Some((goal, &own["weights"])))
}
/// What a request may choose besides time and context, as arguments of centurion-calibrate. Every name and
/// value is checked against a fixed list: nothing of the request reaches the command line as it was written.
/// `{"groups": [id], "phases": [name], "depth": .., "heat": .., "fan_max": b, "strict": b, "thorough": b,
/// "confirm": b, "io_budget": GiB, "measured_margin": number}`; everything is optional and absent means the automatic choice.
pub fn option_args(options: &Value) -> Result<Vec<String>, String> {
    let mut out = Vec::new();
    let o = match options { Value::Null => return Ok(out), Value::Object(o) => o, _ => return Err("invalid calibration options".into()) };
    let list = |v: &Value, known: &[&'static str], what: &str| -> Result<String, String> {
        let names: Option<Vec<&str>> = v.as_array().filter(|a| !a.is_empty()).map(|a| a.iter().map(|x| x.as_str().and_then(|s| known.iter().find(|k| **k == s).copied())).collect()).unwrap_or(None);
        let mut names = names.ok_or_else(|| format!("invalid calibration {what}"))?;
        names.sort_unstable();
        names.dedup();
        Ok(names.join(","))
    };
    for (k, v) in o {
        let flag = || v.as_bool().ok_or_else(|| format!("invalid calibration option {k}"));
        let word = |known: &[&'static str]| v.as_str().and_then(|s| known.iter().find(|x| **x == s).copied()).ok_or_else(|| format!("invalid calibration option {k}"));
        match k.as_str() {
            "groups" => out.extend(["--groups".into(), list(v, &crate::calib::GROUPS, "group")?]),
            "phases" => out.extend(["--phase".into(), list(v, &["idle", "load", "io", "dev"], "phase")?]),
            "depth" => { let d = word(&["auto", "lean", "deep", "max"])?; if d != "auto" { out.extend(["--depth".into(), d.into()]); } }
            "heat" => match word(&["auto", "on", "off"])? { "on" => out.push("--heat".into()), "off" => out.push("--no-heat".into()), _ => {} },
            "fan_max" => if flag()? { out.push("--fan-max".into()); },
            "strict" => if flag()? { out.push("--strict".into()); },
            "thorough" => if flag()? { out.push("--thorough".into()); },
            "confirm" => if !flag()? { out.push("--no-confirm".into()); },
            "measured_margin" => {
                let n = v.as_f64().filter(|x| crate::autotune::valid_margin(*x)).ok_or("invalid calibration measured margin")?;
                out.extend(["--measured-margin".into(), n.to_string()]);
            }
            "io_budget" => { let g = v.as_u64().filter(|g| (1..=200).contains(g)).ok_or("invalid calibration storage budget")?; out.extend(["--io-budget".into(), g.to_string()]); }
            _ => return Err(format!("unknown calibration option {k}")),
        }
    }
    Ok(out)
}
/// Everything about a calibration request that can be judged without touching the machine: asked before the
/// settings are taken back to their defaults for it.
pub fn check(req: &Value) -> Result<(), String> {
    params(req)?;
    scene_name(req)?;
    own_weights(req)?;
    option_args(&req["options"])?;
    Ok(())
}
/// Whole minutes a job still has to measure while `session` (from 1; 0 = none yet) has run for `secs`. A session that
/// ended early, with nothing left to decide, counts as done.
fn rest_minutes(sessions: u64, budget: u64, session: u64, secs: u64) -> u64 {
    if session == 0 { return sessions * budget; }
    sessions.saturating_sub(session) * budget + budget.saturating_sub(secs / 60)
}
/// Sessions and minutes per session for `left` minutes, about as long as the job's own and within what a request may ask.
fn rest_plan(left: u64, budget: u64) -> Option<(u64, u64)> {
    if left < 5 || budget == 0 { return None; }
    let sessions = ((left + budget / 2) / budget).clamp(1, left / 5).max(left.div_ceil(60)).min(MAX_SESSIONS);
    Some((sessions, (left / sessions).min(60)))
}
/// The record of an unfinished calibration: a request like the one that started it, for the time that is left.
/// Nothing in it is trusted: the window shows it and sends it as an ordinary request, checked like any other.
fn rest_record(id: &str, job: &Value, left: u64) -> Option<Value> {
    let (sessions, budget) = rest_plan(left, job["budget"].as_f64()? as u64)?;
    let mut request = json!({"sessions":sessions, "budget":budget});
    for key in ["scene", "own", "options"] { if !job[key].is_null() { request[key] = job[key].clone(); } }
    Some(json!({"version":1, "id":id, "minutes":left, "request":request, "t":now()}))
}
/// Keeps on disk what is left of the job `id`, or takes the record away when that is too little for a session.
/// A failure costs only the offer to go on, never the calibration.
pub fn note_rest(id: &str, job: &Value, left: u64) {
    let done = match rest_record(id, job, left) {
        Some(v) => crate::write_root_file(REST, v.to_string().as_bytes()),
        None => { let _ = std::fs::remove_file(REST); Ok(()) }
    };
    if let Err(e) = done { eprintln!("unfinished calibration not noted: {e}"); }
}
/// Puts back what an interrupted calibration left changed (`centurion-calibrate --restore`), if anything.
pub fn recover() -> Result<(), String> {
    root()?;
    if !recovery_pending() { return Ok(()); }
    if crate::calibration_hold().is_some() { return Err("a calibration is already active".into()); }
    if !crate::trusted_path(Path::new(EXE)) { return Err("centurion-calibrate executable is missing or unsafe".into()); }
    let out = command().arg("--restore").output().map_err(|e| format!("calibration recovery: {e}"))?;
    if out.status.success() && !recovery_pending() { return Ok(()); }
    let text = String::from_utf8_lossy(&out.stderr);
    Err(format!("calibration recovery incomplete: {}", text.trim().lines().last().unwrap_or("no detail")))
}
/// Leaves settings out of calibration (`{"park": [key]}`) or takes them back (`{"unpark": [key]}`): what
/// `centurion-calibrate --park` / `--unpark` does, whose own checks decide which keys are allowed.
pub fn park(req: &Value) -> Result<(), String> {
    root()?;
    let args = park_args(req)?;
    if !crate::trusted_path(Path::new(EXE)) { return Err("centurion-calibrate executable is missing or unsafe".into()); }
    let out = command().args(args).output().map_err(|e| format!("centurion-calibrate: {e}"))?;
    if out.status.success() { return Ok(()); }
    let text = String::from_utf8_lossy(&out.stderr);
    Err(text.trim().lines().last().map_or("centurion-calibrate failed", |l| l.trim_start_matches("centurion-calibrate: ")).to_owned())
}
fn park_args(req: &Value) -> Result<[String; 2], String> {
    let (flag, keys) = match (&req["park"], &req["unpark"]) { (k, Value::Null) => ("--park", k), (Value::Null, k) => ("--unpark", k), _ => return Err("either park or unpark".into()) };
    let known = |k: &str| k.starts_with(|c: char| c.is_ascii_lowercase()) && k.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b"._-".contains(&b));
    let keys: Option<Vec<&str>> = keys.as_array().filter(|a| (1..=500).contains(&a.len())).and_then(|a| a.iter().map(|k| k.as_str().filter(|k| known(k))).collect());
    Ok([flag.into(), keys.ok_or("park / unpark need a list of settings")?.join(",")])
}
fn verify_options(req: &Value) -> Result<(&str, &str, &Value), String> {
    let name = preset_name(&req["preset"])?;
    let goal = req["goal"].as_str().filter(|s| crate::autotune::Goal::ALL.iter().any(|g| g.key() == *s))
        .ok_or("invalid verification goal")?;
    let weights = &req["weights"];
    if !valid_weights(weights) { return Err("invalid verification weights".into()); }
    if !req["expected_values"].as_object().is_some_and(|o| !o.is_empty()) {
        return Err("verification requires the reviewed preset values".into());
    }
    Ok((name, goal, weights))
}
fn verify_snapshot_body(id: &str, req: &Value, approved: &Value) -> Result<Value, String> {
    let (name, goal, weights) = verify_options(req)?;
    if !approved["values"].as_object().zip(req["expected_values"].as_object()).is_some_and(|(a,b)| crate::tune::same_preset_values(a,b)) {
        return Err("approved preset changed or has omitted values; review and approve the exact preset first".into());
    }
    Ok(json!({"run_id":id, "preset":name, "goal":goal, "weights":weights, "values":approved["values"]}))
}
fn read_verify_snapshot(id: &str, name: &str) -> Result<Value, String> {
    crate::read_root_file(VERIFY, PRESET_MAX + MAX)
        .and_then(|s| serde_json::from_str::<Value>(&s).ok())
        .filter(|s| matches_id(s, id) && s["preset"].as_str() == Some(name) && s["values"].is_object())
        .ok_or_else(|| "authorized verification preset snapshot unavailable".into())
}
pub fn run_id() -> Option<String> {
    std::env::var("CENTURION_CALIBRATE_RUN_ID").ok().filter(|id| valid_id(id))
}
pub fn verification_preset(name: &str) -> Result<Value, String> {
    let id = run_id().ok_or("missing managed run id")?;
    read_verify_snapshot(&id, name)
}
fn matches_id(v: &Value, id: &str) -> bool { valid_id(id) && v["run_id"].as_str() == Some(id) }
fn cancelled(id: &str) -> bool { read(CANCEL).is_some_and(|v| matches_id(&v, id)) }
fn recovery_pending() -> bool {
    ["/run/centurion/calibrate.json", "/run/centurion/calibrate-fan.json", crate::calctx::SCENE_JOURNAL, crate::calctx::WIFI_JOURNAL]
        .iter().any(|path| crate::calctx::recovery_exists(path))
}
fn command() -> Command {
    let mut c = Command::new(EXE);
    c.env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").env("LANG", "C").stdin(Stdio::null());
    c
}

/// Serialized launch: the supervisor must acquire the same command lock and
/// see its own PID/start receipt before it is allowed to start the real child.
/// No background hardware writes can happen if the receipt could not be stored.
pub fn start(req: &Value) -> Result<Value, String> {
    launch(req, false)
}
pub fn start_verify(req: &Value) -> Result<Value, String> {
    launch(req, true)
}
fn launch(req: &Value, verify: bool) -> Result<Value, String> {
    root()?;
    let (sessions, budget) = if verify { (VERIFY_ROUNDS, 0) } else { params(req)? };
    let scene = if verify { None } else { scene_name(req)? };
    let own = if verify { None } else { own_weights(req)? };
    let options = if verify { Some(verify_options(req)?) } else { None };
    if !verify { option_args(&req["options"])?; }
    // Named by the helper that restored the settings, never by the caller (tune-helper `op_calibrate_now`).
    let reapply = if verify || req["reapply_preset"].is_null() { None } else { Some(preset_name(&req["reapply_preset"])?) };
    let _lock = crate::helper_lock(COMMAND_LOCK)?;
    if read(STATUS).is_some_and(|s| live(&s)) || crate::calibration_hold().is_some() {
        return Err("a calibration is already active".into());
    }
    if recovery_pending() { return Err("calibration recovery pending; run sudo centurion-calibrate --restore first".into()); }
    if !crate::trusted_path(Path::new(EXE)) { return Err("centurion-calibrate executable is missing or unsafe".into()); }
    let id = std::fs::read_to_string("/proc/sys/kernel/random/uuid").map_err(|e| e.to_string())?.trim().replace('-', "");
    if !valid_id(&id) { return Err("could not generate calibration run id".into()); }
    if let Some(name) = scene {
        let user = std::env::var("PKEXEC_UID").ok().and_then(|u| crate::calctx::user_of(&u))
            .ok_or("calibration scene requires the authenticated owner's account")?;
        let power = crate::calctx::scene_power_part(&crate::calctx::read_scene_for(&user, name)?);
        let body = json!({"run_id":id, "scene":name, "scene_power":power}).to_string();
        if body.len() as u64 > crate::calctx::BOOT_FLAG_MAX { return Err("scene power context too large".into()); }
        crate::write_root_file(SCENE, body.as_bytes())?;
    }
    if let Some((name, _, _)) = options {
        let approved: Value = crate::read_root_file(&format!("/etc/centurion/presets/{name}.json"), PRESET_MAX)
            .and_then(|s| serde_json::from_str(&s).ok()).ok_or("approved preset missing or unreadable")?;
        let body = verify_snapshot_body(&id, req, &approved)?.to_string();
        if body.len() as u64 > PRESET_MAX + MAX { return Err("verification snapshot too large".into()); }
        crate::write_root_file(VERIFY, body.as_bytes())?;
    }
    let mut cmd = command();
    cmd.args(["--managed-supervisor", &id]).stdout(Stdio::null()).stderr(Stdio::null());
    // No GUI/pkexec pipes or controlling terminal survive the launch.
    unsafe { cmd.pre_exec(|| if libc::setsid() < 0 { Err(std::io::Error::last_os_error()) } else { Ok(()) }); }
    let mut child = cmd.spawn().map_err(|e| format!("start calibration supervisor: {e}"))?;
    let pid = child.id() as i32;
    let receipt = crate::proc_start_time(pid).ok_or_else(|| "supervisor exited before registration".to_owned()).and_then(|start| {
        let mut s = json!({"version":1, "run_id":id, "state":"starting", "pid":pid, "start":start, "sessions":sessions, "budget":budget, "scene":scene, "session":0, "phase":"preparing", "started":now()});
        if !verify && req["options"].is_object() { s["options"] = req["options"].clone(); }
        if let Some(name) = reapply { s["reapply"] = json!(name); }
        if let Some((goal, weights)) = own { s["own"] = json!({"goal":goal, "weights":weights}); }
        if let Some((name, goal, _)) = options {
            s["kind"] = json!("verify");
            s["preset"] = json!(name);
            s["goal"] = json!(goal);
        }
        write_status(&mut s)?;
        Ok(s)
    });
    if receipt.is_err() {
        // The supervisor is still behind COMMAND_LOCK and cannot have started
        // calibration. Reap only the just-created child.
        let _ = child.kill();
        let _ = child.wait();
    }
    receipt
}

/// Only accept cancellation of the exact displayed run; stale dialogs must
/// never stop a replacement. Acknowledgement means requested, not restored.
pub fn stop(req: &Value) -> Result<Value, String> {
    root()?;
    let id = req["run_id"].as_str().filter(|id| valid_id(id)).ok_or("invalid calibration run id")?;
    let _lock = crate::helper_lock(COMMAND_LOCK)?;
    let s = read(STATUS).filter(|s| matches_id(s, id)).ok_or("calibration run has changed; refresh status")?;
    if !live(&s) { return Err("calibration is no longer active; refresh status and check recovery".into()); }
    crate::write_root_file(CANCEL, json!({"run_id":id}).to_string().as_bytes())?;
    Ok(json!({"run_id":id, "requested":true}))
}

extern "C" fn signal(_: libc::c_int) { STOP.store(true, Ordering::SeqCst); }
fn managed_result(code: Option<i32>, pending: bool) -> (&'static str, &'static str) {
    if pending { return ("recovery_required", "Restoration incomplete; run sudo centurion-calibrate --restore before starting again."); }
    match code {
        Some(0) => ("done", "Calibration process completed and its recovery journals are clear."),
        Some(INTERRUPTED) => ("stopped", "Calibration stopped; completed measurements kept and recovery journals are clear."),
        Some(75) => ("failed", "Power source was lost; completed measurements kept."),
        _ => ("failed", "Calibration exited unsuccessfully; inspect the error and check system state."),
    }
}

/// The approved preset that was active before the calibration, applied again once everything is restored.
fn reapply(s: &mut Value) {
    let Ok(name) = preset_name(&s["reapply"]).map(str::to_owned) else { return };
    let done = crate::calctx::run_helper("tune-helper", &json!({"op":"apply_preset", "preset":name, "mode":"manual", "replace":true, "strict":true}));
    s["reapplied"] = json!(done.as_ref().is_ok_and(|v| v["ok"] == true));
    if s["reapplied"] == false {
        s["reapply_error"] = json!(done.map_or_else(|e| e, |v| v["error"].as_str().unwrap_or("not confirmed").to_owned()).chars().take(300).collect::<String>());
    }
}

fn finish(s: &mut Value, code: Option<i32>, detail: &str) -> i32 {
    if let Some(id) = s["run_id"].as_str() {
        if let Some(p) = read(PROGRESS).filter(|p| matches_id(p, id)) {
            s["session"] = p["session"].clone();
            s["phase"] = p["phase"].clone();
            if p["write_limited"] == true { s["write_limited"] = json!(true); }
        }
    }
    let (state, message) = managed_result(code, recovery_pending());
    s["state"] = json!(state);
    s["message"] = json!(if s["kind"] == "verify" && state == "done" {
        "Verification measurement completed and recovery journals are clear; inspect history for the result. No preset was applied."
    } else { message });
    s["exit_code"] = json!(code);
    if state != "recovery_required" { reapply(s); }
    if matches!(state, "failed" | "recovery_required") && !detail.is_empty() { s["detail"] = json!(detail); }
    if let Err(e) = write_status(s) { eprintln!("calibration receipt: {e}"); return 1; }
    if matches!(state, "done" | "stopped") { 0 } else { 1 }
}

/// The real calibration is a direct child. SIGINT targets only the unreaped
/// child owned by this supervisor (never a PID from JSON or a GUI process).
/// A dying supervisor also sends SIGTERM to its child via PDEATHSIG; the
/// existing calibration signal handler/restore journals own cleanup.
pub fn supervise(id: &str) -> Result<i32, String> {
    root()?;
    if !valid_id(id) { return Err("invalid supervisor run id".into()); }
    let mut s = {
        let _lock = crate::helper_lock(COMMAND_LOCK)?;
        read(STATUS).filter(|s| matches_id(s, id) && s["state"] == "starting"
            && identity(s).is_some_and(|(pid, start)| pid == std::process::id() as i32 && crate::proc_start_time(pid) == Some(start)))
            .ok_or("no matching supervisor receipt")?
    };
    let verify = s["kind"] == "verify";
    let (sessions, budget) = if verify { (VERIFY_ROUNDS, 0) } else { params(&s)? };
    unsafe {
        libc::signal(libc::SIGINT, signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGTERM, signal as *const () as libc::sighandler_t);
    }
    if cancelled(id) || STOP.load(Ordering::SeqCst) { return Ok(finish(&mut s, Some(INTERRUPTED), "")); }
    if recovery_pending() || crate::calibration_hold().is_some() {
        return Ok(finish(&mut s, Some(1), "Another calibration or recovery became active before launch."));
    }
    if !crate::trusted_path(Path::new(EXE)) { return Ok(finish(&mut s, Some(1), "Calibration executable is missing or unsafe.")); }
    let mut cmd = command();
    cmd.env("CENTURION_CALIBRATE_RUN_ID", id).stdout(Stdio::null()).stderr(Stdio::piped());
    if verify {
        let name = preset_name(&s["preset"])?;
        let snapshot = match read_verify_snapshot(id, name) {
            Ok(v) => v, Err(e) => return Ok(finish(&mut s, Some(1), &e)),
        };
        // Fixed number of rounds: per-objective 95% intervals without optional
        // stopping. A negative result is a completed measurement, not a pass.
        cmd.args(["--verify", name, "--rounds", &VERIFY_ROUNDS.to_string(),
            "--goal", snapshot["goal"].as_str().ok_or("missing verification goal")?,
            "--verify-weights", &snapshot["weights"].to_string()]);
    } else {
        cmd.args(["--sessions", &sessions.to_string(), "--budget", &budget.to_string()]);
        cmd.args(option_args(&s["options"])?);
        if let Some((goal, weights)) = own_weights(&s)? { cmd.args(["--goal", goal, "--own-weights", &weights.to_string()]); }
    }
    if let Some(scene) = scene_name(&s)? {
        if let Err(e) = scene_snapshot(id, scene) { return Ok(finish(&mut s, Some(1), &e)); }
        cmd.args(["--scene", scene]);
    }
    let parent = std::process::id() as i32;
    unsafe { cmd.pre_exec(move || {
        if libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM) != 0 { return Err(std::io::Error::last_os_error()); }
        if libc::getppid() != parent { return Err(std::io::Error::from_raw_os_error(libc::ESRCH)); }
        Ok(())
    }); }
    let mut child = match cmd.spawn() { Ok(c) => c, Err(e) => return Ok(finish(&mut s, Some(1), &format!("start calibration: {e}"))) };
    // Bounded diagnostic tail, continuously drained; no unbounded log or pipe
    // back-pressure and no waiting for a descendant that inherited stderr.
    let tail = Arc::new(Mutex::new(Vec::<u8>::new()));
    if let Some(mut stderr) = child.stderr.take() {
        let tail = tail.clone();
        std::thread::spawn(move || {
            let mut buf = [0u8; 4096];
            while let Ok(n) = stderr.read(&mut buf) {
                if n == 0 { break; }
                if let Ok(mut t) = tail.lock() {
                    t.extend_from_slice(&buf[..n]);
                    let excess = t.len().saturating_sub(2048);
                    t.drain(..excess);
                }
            }
        });
    }
    let mut stopping = false;
    s["state"] = json!("running");
    let (mut measuring, mut since, mut left) = (0, Instant::now(), sessions * budget);
    let mut last = Instant::now() - Duration::from_secs(3);
    loop {
        match child.try_wait() {
            Ok(Some(status)) => {
                // Killed before it could put everything back: its guard does that now (`centurion-calibrate __guard`).
                let t = Instant::now();
                if !verify && status.code() == Some(0) { note_rest(id, &s, 0); }
                while recovery_pending() && t.elapsed() < Duration::from_secs(30) { std::thread::sleep(Duration::from_millis(200)); }
                let detail = tail.lock().ok().map(|t| String::from_utf8_lossy(&t).trim().chars().rev().take(500).collect::<Vec<_>>().into_iter().rev().collect::<String>()).unwrap_or_default();
                return Ok(finish(&mut s, status.code(), &detail));
            }
            Ok(None) => {}
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(e) => {
                // Ownership/liveness cannot be confirmed; never signal a PID
                // from a failed wait. Exit and let PDEATHSIG request cleanup.
                s["state"] = json!("failed");
                s["message"] = json!(format!("Cannot observe calibration child: {e}; check recovery."));
                let _ = write_status(&mut s);
                return Err(e.to_string());
            }
        }
        if !stopping && (cancelled(id) || STOP.load(Ordering::SeqCst)) {
            unsafe { libc::kill(child.id() as i32, libc::SIGINT); }
            stopping = true;
            s["state"] = json!("stopping");
            last = Instant::now() - Duration::from_secs(3);
        }
        if last.elapsed() >= Duration::from_secs(2) {
            if let Some(p) = read(PROGRESS).filter(|p| matches_id(p, id)) {
                s["session"] = p["session"].clone();
                s["phase"] = p["phase"].clone();
                if p["write_limited"] == true { s["write_limited"] = json!(true); }
            }
            let session = s["session"].as_u64().unwrap_or(0);
            if session != measuring { (measuring, since) = (session, Instant::now()); }
            // Once a minute: the time that is left, for a run that is stopped, loses its power source or crashes.
            let rest = rest_minutes(sessions, budget, session, since.elapsed().as_secs());
            if !verify && !stopping && rest < left { left = rest; note_rest(id, &s, left); }
            if write_status(&mut s).is_err() && !stopping {
                // A calibration that cannot be observed must end gracefully.
                unsafe { libc::kill(child.id() as i32, libc::SIGINT); }
                stopping = true;
                s["state"] = json!("stopping");
            }
            last = Instant::now();
        }
        std::thread::sleep(Duration::from_millis(250));
    }
}

pub fn managed_child() -> bool { run_id().is_some() }
pub fn session(n: u64) { SESSION.store(n, Ordering::SeqCst); phase("preparing"); }
/// The session being measured, from 1.
pub fn session_number() -> u64 { SESSION.load(Ordering::SeqCst) }
/// The daily disk write limit shortened the storage phase or left it out; told with the result.
pub fn write_limited() { WRITE_LIMITED.store(true, Ordering::SeqCst); }
pub fn phase(name: &str) {
    let Ok(id) = std::env::var("CENTURION_CALIBRATE_RUN_ID") else { return };
    if !valid_id(&id) || unsafe { libc::geteuid() } != 0 { return; }
    let _ = crate::write_root_file(PROGRESS, json!({"run_id":id, "session":SESSION.load(Ordering::SeqCst), "phase":name, "write_limited":WRITE_LIMITED.load(Ordering::SeqCst)}).to_string().as_bytes());
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn park_requests_name_settings_and_nothing_else() {
        assert_eq!(park_args(&json!({"park":["vm.swappiness","thp.shmem_64k"]})).unwrap(), ["--park", "vm.swappiness,thp.shmem_64k"]);
        assert_eq!(park_args(&json!({"unpark":["thp"]})).unwrap()[0], "--unpark");
        for bad in [json!({}), json!({"park":[]}), json!({"park":"thp"}), json!({"park":["--restore"]}), json!({"park":["a,b"]}), json!({"park":["a b"]}),
                    json!({"park":[1]}), json!({"park":["thp"],"unpark":["thp"]})] {
            assert!(park_args(&bad).is_err(), "{bad}");
        }
    }
    #[test]
    fn verification_snapshot_only_accepts_exact_approved_values_and_bounded_metadata() {
        let id = "0123456789abcdef0123456789abcdef";
        let approved=json!({"values":{"vm.swappiness":"10"}});
        let req=json!({"preset":"Gaming 1","goal":"gaming","weights":{"latency":1.0},"expected_values":approved["values"]});
        let snapshot=verify_snapshot_body(id,&req,&approved).unwrap();
        assert_eq!(snapshot["values"], approved["values"]);
        assert!(matches_id(&snapshot,id));
        let mut edited=approved.clone();edited["values"]["vm.swappiness"]=json!("20");
        assert!(verify_snapshot_body(id,&req,&edited).is_err());
        for bad in ["--restore","../evil",".foo","abc..def","test/other",""] {
            let mut r=req.clone();r["preset"]=json!(bad);
            assert!(verify_options(&r).is_err());
        }
        for bad in [json!("all"),json!("--restore"),json!(5),Value::Null] {
            let mut r=req.clone();r["goal"]=bad;
            assert!(verify_options(&r).is_err());
        }
        for bad in [json!({"--restore":1}),json!({"latency":4}),json!({"latency":-1}),json!({"latency":"1"}),Value::Null] {
            let mut r=req.clone();r["weights"]=bad;
            assert!(verify_options(&r).is_err());
        }
        let mut r=req.clone();r["expected_values"]=json!({});
        assert!(verify_options(&r).is_err());
        assert!(!matches_id(&snapshot,"0123456789abcdef0123456789abcdee"));
    }
    #[test]
    fn managed_requests_are_bounded_and_run_scoped() {
        assert_eq!(own_weights(&json!({"sessions":1})), Ok(None));
        assert!(own_weights(&json!({"own":{"goal":"gaming","weights":{"power":2.0}}})).unwrap().is_some_and(|(g, w)| g == "gaming" && w["power"] == 2.0));
        for bad in [json!({"own":{"goal":"x","weights":{}}}), json!({"own":{"goal":"gaming"}}), json!({"own":{"goal":"gaming","weights":{"power":9}}}), json!({"own":{"goal":"gaming","weights":{"--x":1}}})] { assert!(own_weights(&bad).is_err(), "{bad}"); }
        assert_eq!(params(&json!({"sessions":12,"budget":60})), Ok((12,60)));
        for bad in [json!({}),json!({"sessions":0,"budget":15}),json!({"sessions":13,"budget":15}),json!({"sessions":1,"budget":4}),json!({"sessions":1,"budget":61}),json!({"sessions":1,"budget":5.5}),json!({"sessions":"1","budget":15})] { assert!(params(&bad).is_err()); }
        assert_eq!(scene_name(&json!({})), Ok(None));
        assert!(scene_name(&json!({"scene":"../unsafe"})).is_err());
        assert!(scene_name(&json!({"scene":true})).is_err());
        assert!(scene_name(&json!({"scene":"--restore"})).is_err());
        assert_eq!(scene_name(&json!({"scene":"Quiet gaming"})), Ok(Some("Quiet gaming")));
        let id = "0123456789abcdef0123456789abcdef";
        let s = json!({"run_id":id,"state":"running"});
        assert!(matches_id(&s,id)); assert!(!matches_id(&s,"0123456789abcdef0123456789abcdee"));
        assert!(!matches_id(&s,"../../stop")); assert!(!live(&s)); // no process identity
        assert!(!live(&json!({"state":"done","pid":std::process::id(),"start":crate::proc_start_time(std::process::id() as i32)})));
    }
    #[test]
    fn options_become_known_arguments_only() {
        let args = |v: Value| option_args(&v);
        assert_eq!(args(Value::Null), Ok(vec![]));
        assert_eq!(args(json!({"depth":"auto","heat":"auto","fan_max":false,"strict":false,"confirm":true})), Ok(vec![]));
        // Full fans only when asked for.
        assert_eq!(args(json!({"fan_max":true})), Ok(vec!["--fan-max".to_owned()]));
        assert_eq!(args(json!({"groups":["thp","sched","thp"]})), Ok(vec!["--groups".to_owned(), "sched,thp".to_owned()]));
        assert_eq!(args(json!({"phases":["load","idle"],"io_budget":5})).unwrap().len(), 4);
        assert_eq!(args(json!({"measured_margin":0.035})), Ok(vec!["--measured-margin".to_owned(), "0.035".to_owned()]));
        for bad in [json!(0), json!(0.201), json!("--restore"), Value::Null] {
            assert!(args(json!({"measured_margin":bad})).is_err());
        }
        for bad in [json!([]), json!({"groups":[]}), json!({"groups":["--restore"]}), json!({"groups":"sched"}), json!({"phases":["both"]}), json!({"depth":"--drop"}),
                    json!({"fan_max":1}), json!({"io_budget":0}), json!({"io_budget":"5"}), json!({"dir":"/tmp"})] { assert!(args(bad.clone()).is_err(), "{bad}"); }
        assert!(check(&json!({"sessions":1,"budget":15,"options":{"groups":["cpu"]}})).is_ok());
        assert!(check(&json!({"sessions":1,"budget":15,"options":{"groups":["?"]}})).is_err());
    }
    #[test]
    fn an_interrupted_job_leaves_a_request_for_the_rest() {
        // Two sessions of 15 minutes, cut after 20: ten are left.
        assert_eq!(rest_minutes(2, 15, 2, 5 * 60 + 20), 10);
        assert_eq!((rest_minutes(2, 15, 0, 90), rest_minutes(2, 15, 1, 59), rest_minutes(2, 15, 2, 7200)), (30, 30, 0));
        assert_eq!([4, 5, 10, 22, 23, 40, 89].map(|left| rest_plan(left, 15)), [None, Some((1, 5)), Some((1, 10)), Some((1, 22)), Some((2, 11)), Some((3, 13)), Some((6, 14))]);
        let job = json!({"sessions":2, "budget":15, "scene":"Game", "options":{"groups":["cpu"]}, "own":null, "pid":7, "reapply":"x"});
        let v = rest_record("a", &job, 10).unwrap();
        assert_eq!(v["request"], json!({"sessions":1, "budget":10, "scene":"Game", "options":{"groups":["cpu"]}}));
        assert_eq!(v["minutes"], 10);
        assert!(rest_record("a", &job, 4).is_none());
        // Whatever was left, the record is a request the helper takes, and never one for more time.
        for budget in 5..=60 { for left in 5..=MAX_SESSIONS * budget {
            let (s, b) = rest_plan(left, budget).unwrap();
            assert!(params(&json!({"sessions":s, "budget":b})).is_ok() && s * b <= left && s * b + s > left, "{left} of {budget}: {s} x {b}");
        } }
    }
    #[test]
    fn completion_never_claims_restore_from_signal_or_unresolved_journal() {
        assert_eq!(managed_result(Some(0),false).0,"done");
        assert_eq!(managed_result(Some(INTERRUPTED),false).0,"stopped");
        assert_eq!(managed_result(None,false).0,"failed");
        assert_eq!(managed_result(Some(75),false).0,"failed");
        for code in [None,Some(0),Some(INTERRUPTED)] { assert_eq!(managed_result(code,true).0,"recovery_required"); }
    }
}
