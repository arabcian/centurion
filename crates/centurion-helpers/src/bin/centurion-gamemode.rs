//! centurion-gamemode — Lutris / Steam front end for the Optimizations presets.
//! Replaces lutris-game-tune-wrapper without a setuid binary: it runs as the
//! user and reaches root only through `pkexec tune-helper` (same polkit rule
//! as the other helpers). The game itself never runs with elevated rights.
//!
//!   centurion-gamemode PRE  [preset]            apply preset, refcounted game mode
//!   centurion-gamemode POST                     the last POST restores the originals
//!   centurion-gamemode RUN  [preset] [--] cmd…  nice/autogroup boost + CCD affinity, then exec
//!   centurion-gamemode WRAP [preset] [--] cmd…  PRE + RUN + POST around one command (Steam: %command%)
//!   centurion-gamemode APPLY preset             apply as a manual (non-refcounted) change
//!   centurion-gamemode UNDERVOLT                apply the "GAMING" CPU/GPU curve presets now
//!   centurion-gamemode SCENE name               apply a saved scene now (all components)
//!   centurion-gamemode RESTORE                  restore everything now
//!   centurion-gamemode STATUS                   live values and game-mode state
//!   centurion-gamemode OVERLAY                  one line for MangoHud `exec=`: active scene · power profile
//!   centurion-gamemode AUTO                     headless AC / battery scene switching while the GUI is not
//!                                               running (see auto_decide for every condition it waits on)
//!
//! Without a preset name, the game preset chosen in the GUI is used
//! (~/.config/centurion/tune.json).
//!
//! Game launch settings (Optimizations → Game launch, tune.json):
//!   "game_scene"    a saved scene the first PRE / WRAP switches to; the last
//!                   POST returns to the scene active before the game (or to
//!                   the AC / battery scene when automatic switching is on).
//!                   The scene's Optimizations part is skipped: the game preset
//!                   owns tuning while a game runs. With no game preset selected,
//!                   track the game without changing optimization settings.
//!   "undervolt_cpu" / "undervolt_gpu"
//!                   with a game scene: whether its CPU / GPU curve is applied (a GPU
//!                   curve profile 20 s after the scene, in the background — GPU_DEFER);
//!                   without one: apply the "GAMING" curve profiles (CPU first,
//!                   GPU 2 s later; a missing profile is skipped with a note).
//!   "ntsync"        true: WRAP / RUN set PROTON_USE_NTSYNC=1 for the game when /dev/ntsync is
//!                   usable (and the launch options did not set it).
//!   "field_ab"      true (every game) or a list of game names: A/B comparison -
//!                   launches of a game alternate B (game preset) and A
//!                   (reference: no preset, no launch boost; same game scene).
//!
//!   "field_log"     true: MangoHud records the frame times of those A/B launches (one CSV per launch in
//!                   ~/.local/state/centurion/frametimes, for centurion-calibrate --field).
//!
//! Every first game of a session is recorded for centurion-calibrate --field in
//! ~/.local/state/centurion/game-sessions.jsonl (start, end, game,
//! preset and its values, A/B turn). The game's name comes from CENTURION_GAME,
//! GAME_NAME (Lutris), SteamAppId, else the wrapped program's file name. For comparisons,
//! set CENTURION_GAME_WORKLOAD to the same label for a fixed benchmark route and graphics setup.
#![allow(clippy::type_complexity)]

/// stderr logging that never panics: eprintln! aborts the process on EPIPE
/// (a launcher that stopped reading), which could cut POST off before it had
/// restored anything.
macro_rules! log {
    ($($t:tt)*) => {{ use std::io::Write as _; let _ = writeln!(std::io::stderr(), $($t)*); }};
}

use centurion_helpers::{lighting, tune::{self, valid_preset_name as valid_name}};
use centurion_helpers::calctx;
use serde_json::{json, Value};
use std::io::Write;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicI32, AtomicU64, Ordering};

const HELPER_DIR: &str = match option_env!("CENTURION_HELPER_DIR") { Some(d) => d, None => "/usr/libexec/centurion" };
const PKEXEC: &[&str] = &["/usr/bin/pkexec", "/bin/pkexec"];
const MAX_PRESET_BYTES: u64 = 256 * 1024;

/// Exact, case-sensitive profile name looked up in both curve tools.
const UNDERVOLT_PROFILE: &str = "GAMING";
/// RUN: how long to look for a PRE that has not taken the start lock yet.
const START_DETECT: std::time::Duration = std::time::Duration::from_secs(3);
/// RUN: upper bound for PRE's start sequence (scene, undervolt, preset). Only a live PRE holds the
/// start lock (flock goes with the process), and PRE itself is bounded by HELPER_TIMEOUT per helper,
/// so this is a safety net, not a guess at how long a start takes (90 s cut slow starts short).
const START_WAIT: std::time::Duration = std::time::Duration::from_secs(600);
/// RUN: once game mode is active, how long to wait for a preset's SMT-off to show up. The helper has
/// returned by then, so a still-active SMT means the knob was not applied (refused, not offered).
const SMT_WAIT: std::time::Duration = std::time::Duration::from_secs(3);
/// pkexec still waiting for polkit (real uid still ours, helper not started): cancelled after this.
const PKEXEC_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(60);
/// An authorized helper runs as root and can no longer be cancelled; it is working (CPU hot-plug, a
/// dGPU waking from D3cold, a game loading next to it) and changes the machine whether we wait or
/// not. Giving up on it at PKEXEC_TIMEOUT made PRE leave the game scene while the helper went on and
/// opened the game session: the game then ran on the pre-game scene.
const HELPER_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(180);
/// Marks the error of a helper that was still running when HELPER_TIMEOUT ran out.
const STILL_RUNNING: &str = "still running";
const UNDERVOLT_GAP: std::time::Duration = std::time::Duration::from_secs(2);
/// Same directory nvcurve-root-helper applies from.
const NVCURVE_PROFILES: &str = "/etc/nvcurve/profiles";

/// Everything this tool asks of root goes to tune-profile-helper (approved presets by name, restore, game
/// bookkeeping); only APPROVE talks to tune-helper.
fn helper() -> String { format!("{HELPER_DIR}/tune-profile-helper") }

const STORE_DIR: &str = "/etc/centurion/presets";

/// The approved (root-owned) copy of a preset's values. tune-profile-helper applies from it by name.
fn store_values(name: &str) -> Option<Value> {
    // Tests run in an isolated child process without a root-owned store.
    #[cfg(test)]
    if let Some(dir) = std::env::var_os("CENTURION_TEST_STORE") {
        let mut v: Value = serde_json::from_str(&std::fs::read_to_string(Path::new(&dir).join(format!("{name}.json"))).ok()?).ok()?;
        return v["values"].is_object().then(|| v["values"].take());
    }
    let mut v: Value = serde_json::from_str(&centurion_helpers::read_root_file(&format!("{STORE_DIR}/{name}.json"), 256 * 1024)?).ok()?;
    v["values"].is_object().then(|| v["values"].take())
}

fn xdg_config() -> PathBuf {
    std::env::var_os("XDG_CONFIG_HOME").map(PathBuf::from).filter(|p| p.is_absolute())
        .or_else(|| std::env::var_os("HOME").map(|h| Path::new(&h).join(".config")))
        .unwrap_or_else(|| PathBuf::from("/nonexistent"))
}
fn config_dir() -> PathBuf { xdg_config().join("centurion") }
/// QStandardPaths::GenericConfigLocation + the Ryzen tab's profile folder.
fn ryzen_profiles_dir() -> PathBuf { xdg_config().join("ryzen-curve-optimizer/profiles") }
fn presets_dir() -> PathBuf { config_dir().join("tune-presets") }


fn read_json(p: &Path) -> Option<Value> {
    let m = std::fs::metadata(p).ok()?;
    if !m.is_file() || m.len() > MAX_PRESET_BYTES { return None; }
    serde_json::from_str(&std::fs::read_to_string(p).ok()?).ok()
}

fn default_preset() -> Option<String> {
    read_json(&config_dir().join("tune.json"))?["game_preset"].as_str().filter(|n| valid_name(n)).map(str::to_owned)
}

fn load_preset(name: Option<&str>) -> Result<(String, Value), String> {
    let name = match name {
        Some(n) => n.to_owned(),
        None => default_preset().ok_or("no preset given and no game preset chosen in Centurion → Optimizations")?,
    };
    if !valid_name(&name) { return Err(format!("invalid preset name '{name}'")); }
    let p = presets_dir().join(format!("{name}.json"));
    let mut v = read_json(&p).ok_or_else(|| format!("cannot read preset {}", p.display()))?;
    if !v.is_object() { return Err(format!("preset '{name}' is not a JSON object")); }
    // Only the root-owned copy counts as the preset's values; the user's file may say anything.
    v["values"] = store_values(&name).ok_or_else(|| format!(
        "preset '{name}' is not approved — run: centurion-gamemode APPROVE '{name}' (or save it in the Optimizations tab)"))?;
    Ok((name, v))
}

fn preset_exists(name: &str) -> bool { valid_name(name) && presets_dir().join(format!("{name}.json")).is_file() }

fn pkexec(req: &Value) -> Result<Value, String> { pkexec_helper(&helper(), req) }

fn pkexec_helper(helper: &str, req: &Value) -> Result<Value, String> {
    pkexec_helper_wait(helper, req, false)
}

/// The reply of a helper in HELPER_DIR, or its error when it did not say `ok`.
fn helper_ok(name: &str, req: &Value) -> Result<Value, String> {
    let v = pkexec_helper(&format!("{HELPER_DIR}/{name}"), req)?;
    if v["ok"] == true { Ok(v) } else { Err(v["error"].as_str().unwrap_or("failed").to_owned()) }
}

fn pkexec_helper_wait(helper: &str, req: &Value, wait_for_exit: bool) -> Result<Value, String> {
    let short = helper.rsplit('/').next().unwrap_or(helper);
    let pk = PKEXEC.iter().find(|p| Path::new(p).is_file()).ok_or("pkexec not found (install sys-auth/polkit)")?;
    let mut child = Command::new(pk).arg(helper)
        .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped())
        .spawn().map_err(|e| format!("pkexec: {e}"))?;
    if let Err(e) = child.stdin.take().map_or(Ok(()), |mut s| s.write_all(req.to_string().as_bytes())) {
        // pkexec/helper closed its stdin (EPIPE): reap it if it is already gone, never block on it.
        let _ = child.kill();
        let _ = child.try_wait();
        return Err(format!("pkexec stdin: {e}"));
    }
    // Game hooks run without a terminal and often without a polkit agent in
    // reach: never let a stuck authorization block the game launch forever.
    let pid = child.id() as libc::pid_t;
    let (tx, rx) = std::sync::mpsc::channel();
    std::thread::spawn(move || { let _ = tx.send(child.wait_with_output()); });
    let t0 = std::time::Instant::now();
    let mut cancelled = false;
    let out = loop {
        match rx.recv_timeout(std::time::Duration::from_millis(500)) {
            Ok(r) => break r.map_err(|e| format!("pkexec: {e}"))?,
            Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => return Err(format!("pkexec: lost {short}")),
            Err(std::sync::mpsc::RecvTimeoutError::Timeout) => {
                let waited = t0.elapsed();
                if awaiting_authorization(pid) {
                    // pkexec keeps the caller's real uid until polkit says yes: it can still be signalled.
                    if waited >= PKEXEC_TIMEOUT && !cancelled {
                        unsafe { libc::kill(pid, libc::SIGTERM); }
                        if !wait_for_exit {
                            return Err(format!("{short}: not authorized within {} s — skipped", PKEXEC_TIMEOUT.as_secs()));
                        }
                        cancelled = true;
                    }
                } else if !wait_for_exit && waited >= HELPER_TIMEOUT {
                    return Err(format!("{short}: {STILL_RUNNING} after {} s — its result is unknown", HELPER_TIMEOUT.as_secs()));
                }
            }
        }
    };
    let text = String::from_utf8_lossy(&out.stdout);
    match text.lines().last().and_then(|l| serde_json::from_str::<Value>(l).ok()) {
        Some(v) => Ok(v),
        None => Err(match out.status.code() {
            Some(126) => "authorization dismissed".into(),
            Some(127) => format!("polkit did not authorize {short}: {}", String::from_utf8_lossy(&out.stderr).trim()),
            _ => format!("{short} failed: {}", String::from_utf8_lossy(&out.stderr).trim()),
        }),
    }
}

/// `pid` is still pkexec under our real uid (asking polkit), not the helper it execs as root.
fn awaiting_authorization(pid: libc::pid_t) -> bool {
    let Ok(s) = std::fs::read_to_string(format!("/proc/{pid}/status")) else { return false };
    let field = |k: &str| s.lines().find_map(|l| l.strip_prefix(k)).map(str::trim);
    field("Name:") == Some("pkexec")
        && field("Uid:").and_then(|u| u.split_whitespace().next()).and_then(|u| u.parse::<u32>().ok()) == Some(unsafe { libc::getuid() })
}

/// Whether every setting of a request is in place. tune-helper also says `ok` when only some of them are ("partial").
fn whole(v: &Value) -> bool { v["ok"] == true && v["partial"] != true }

/// Prints helper messages and per-key failures to stderr; returns whether all of it was applied.
fn report(tag: &str, v: &Value) -> bool {
    let ok = whole(v);
    if let Some(m) = v["message"].as_str() { log!("centurion-gamemode {tag}: {m}"); }
    for r in v["results"].as_array().into_iter().flatten() {
        if let Some(e) = r["error"].as_str() { log!("  {}: {e}", r["key"].as_str().unwrap_or("?")); }
        for e in r["errors"].as_array().into_iter().flatten() {
            log!("  {}: {}", e["key"].as_str().unwrap_or("?"), e["error"].as_str().unwrap_or(""));
        }
    }
    let omitted: Vec<_> = v["approval_omitted_keys"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    if !omitted.is_empty() { log!("centurion-gamemode {tag}: omitted from approved preset: {}", omitted.join(", ")); }
    if !ok { log!("centurion-gamemode {tag}: {}", v["error"].as_str().unwrap_or(if v["partial"] == true { "some settings were left out" } else { "failed" })); }
    ok
}

fn scene_only(cfg: &Value, name: Option<&str>) -> bool {
    name.is_none() && cfg["game_preset"].is_null() && cfg["game_scene"].as_str().is_some_and(valid_name)
}

fn apply_manual(name: &str) -> Result<bool, String> {
    // The request names the preset; tune-profile-helper takes the values from the approved store.
    let (name, _) = load_preset(Some(name))?;
    let v = pkexec(&json!({"op": "apply_preset", "mode": "manual", "preset": name}))?;
    Ok(report("APPLY", &v))
}

fn start_reference(name: Option<&str>, only_scene: bool, call: impl FnOnce(&Value) -> Result<Value, String>) -> Result<Value, String> {
    // game_start_with validated the preset before changing scenes. The privileged
    // helper still resolves the approved values by name at apply time.
    let preset = if only_scene { None } else { Some(name.ok_or("missing game preset")?) };
    let v = call(&json!({"op": "apply_preset", "mode": "game", "preset": preset,
                         "scene_only": only_scene, "soft_park": !only_scene, "owner_pid": OWNER.load(Ordering::SeqCst)}))?;
    // A partial preset can own a reference. A preflight refusal or an old helper
    // rejecting scene-only mode cannot. Never mistake those for a live game.
    if v["game_acquired"] == false || v["state"]["refcount"].as_u64().unwrap_or(0) == 0 || !v["state_error"].is_null() {
        return Err(v["error"].as_str().unwrap_or("game session not recorded").to_owned());
    }
    if let Some(r) = v["parked"].as_str() {
        log!("centurion-gamemode PRE: CCD '{r}' parked for the game without hot-unplug (game kept off it, IRQs and kernel work moved onto it)");
    }
    Ok(v)
}

fn release_finished(reply: &Value) -> bool {
    reply["ok"] == true && reply["state"]["refcount"].as_u64() == Some(0)
}

/// Release game mode; only a confirmed last release returns to the previous scene.
fn post() -> Result<bool, String> { post_with(pkexec) }

fn post_with(release: impl FnOnce(&Value) -> Result<Value, String>) -> Result<bool, String> {
    // Same lock as the start sequence: a game started right after this one closed must not enter its
    // scene (and record `before_game`) while this POST is still switching back.
    let _start_lock = user_lock("gamemode-start.lock").ok_or("could not lock game transitions")?;
    let st = read_scene_state();
    // The field record's session ends with the last game (the one that leaves game mode).
    let comparison = st["game_comparison"].as_object().and_then(|comparison| {
        let observed = comparison.get("observed")?;
        let identity = comparison.get("context")?;
        (st["scene_generation"] == comparison["generation"]
            && centurion_helpers::calctx::capture(None) == identity["platform"]
            && centurion_helpers::field::readback(&identity["preset"]).as_ref() == Some(observed))
            .then(|| identity.clone())
    });
    let end_session = || {
        let id = update_scene_state(|st| { let id = st["game_session"].as_str().map(str::to_owned); st["game_session"] = Value::Null; st["game_comparison"] = Value::Null; id });
        if let Some(id) = id { log_session(&json!({"id": id, "end": now_s(), "comparison": comparison})); }
    };
    // Only the A launch's own POST takes this path: the POST of a game started next to it (another
    // launcher) used to clear ab_a and skip its release, leaving its session to the stale-owner prune.
    if ab_launch_of(&st, OWNER.load(Ordering::SeqCst)) {
        // An A launch opened no game session: nothing to release, only the game scene to leave.
        update_scene_state(|st| { st["ab_a"] = Value::Null; st["ab_owner"] = Value::Null; });
        // A game started next to the A launch took a real session: the scene is its POST's to leave.
        if game_refcount() == 0 { end_session(); leave_game_scene("post"); apply_deferred_tuning(); }
        return Ok(true);
    }
    let v = match release(&json!({"op": "release", "owner_pid": OWNER.load(Ordering::SeqCst)})) {
        Ok(reply) => reply,
        Err(e) => { game_decision("POST", false, &e); return Err(e); }
    };
    let ok = report("POST", &v);
    // Also when the session was already gone (launcher pruned by an earlier helper call, GUI not
    // running to clean up): no live session left and a game scene still set means it is ours to leave.
    // Not while an A launch is still running: the scene and the field session are its POST's to end
    // (the mirror of the A path above, which leaves them to a real session's POST).
    let last_closed = release_finished(&v) && !ab_launch_live(&read_scene_state());
    let info = v["error"].as_str().or(v["message"].as_str())
        .unwrap_or(if last_closed { "last release" } else { "scene retained" });
    game_decision("POST", ok, &format!("refcount={} · {info}", v["state"]["refcount"]));
    if last_closed {
        end_session();
        leave_game_scene("post");
        apply_deferred_tuning();
    }
    if last_closed && v["restored"] == true && update_scene_state(|st| st.as_object_mut().and_then(|o| o.remove("zram_marked")).is_some()) {
        match pkexec(&json!({"op": "zram", "action": "recompress"})) {
            Ok(r) if r["ok"] == true => log!("centurion-gamemode: zram idle pages recompressed"),
            Ok(r) => log!("centurion-gamemode: zram recompress: {}", r["error"].as_str().unwrap_or("?")),
            Err(e) => log!("centurion-gamemode: zram recompress: {e}"),
        }
    }
    Ok(ok)
}

/// First PRE / WRAP of a session: the game scene (or the legacy "GAMING"
/// undervolt), then the game-mode preset. Returns whether the helper took the
/// game-mode reference (so POST must run) and the exit code.
fn game_start(name: Option<&str>, game: &str) -> (bool, i32) {
    game_start_with(name, game, game_refcount, pkexec)
}

fn game_start_with(name: Option<&str>, game: &str, count: impl FnOnce() -> i64,
                   acquire: impl FnOnce(&Value) -> Result<Value, String>) -> (bool, i32) {
    // Two games launched at the same moment must not both see "first game"
    // and both switch scenes: serialise the start sequence per user.
    let Some(_start_lock) = user_lock("gamemode-start.lock") else {
        log!("centurion-gamemode: could not lock game transitions");
        return (false, 1);
    };
    let cfg = read_json(&config_dir().join("tune.json")).unwrap_or(Value::Null);
    // An A launch whose launcher died without POST left ab_a behind: every later launch then counted
    // as a second game (no game scene, no field record) and its POST released nothing.
    let st0 = read_scene_state();
    if st0["ab_a"] == true && !ab_launch_live(&st0) {
        update_scene_state(|st| { st["ab_a"] = Value::Null; st["ab_owner"] = Value::Null; });
    }
    let first = count() == 0 && !ab_launch_live(&read_scene_state());
    // Field record (centurion-calibrate --field): which game ran with which values; with A/B on, every
    // other launch of a game runs at the boot defaults (A) under the same game scene.
    let only_scene = scene_only(&cfg, name);
    // A reference turn skips apply, but must still reject an invalid explicit
    // preset. Fail before advancing A/B or touching the current scene/session.
    let (eff, preset) = if only_scene {
        (None, Value::Null)
    } else {
        match load_preset(name.or_else(|| cfg["game_preset"].as_str())) {
            Ok((name, preset)) => (Some(name), preset),
            Err(e) => {
                log!("centurion-gamemode: {e}");
                game_decision("PRE", false, &e);
                return (false, 1);
            }
        }
    };
    let turn = if first && !only_scene { ab_turn(&cfg, game) } else { None };
    let ab = turn.as_ref().map(|(side, _)| *side);
    let values = &preset["values"];
    let boot = if first { centurion_helpers::bootguard::boot_id() } else { String::new() };
    let session = first.then(|| {
        let id = format!("{boot}-{}-{}", now_s(), std::process::id());
        log_session(&json!({"id": id, "start": now_s(), "game": game, "preset": if ab == Some("A") { Value::Null } else { json!(eff) },
                            "values": if ab == Some("A") { json!({}) } else { values.to_owned() }, "ab": ab}));
        id
    });
    update_scene_state(|st| {
        if let Some(id) = &session { st["game_session"] = json!(id); }
        // A second game changes the workload being measured.
        st["game_comparison"] = Value::Null;
    });
    let paused = scenes_paused();
    if paused && cfg["game_scene"].as_str().is_some() { log!("centurion-gamemode: scenes are paused — game scene skipped"); }
    match cfg["game_scene"].as_str().filter(|n| valid_name(n) && !paused) {
        Some(scene) if first => enter_game_scene(scene, cfg["undervolt_cpu"] == true, cfg["undervolt_gpu"] == true),
        Some(_) => log!("centurion-gamemode: another game is running — its scene stays"),
        // Paused scenes with a game scene configured: nothing would undo the undervolt afterwards.
        None if first && !(paused && cfg["game_scene"].as_str().is_some()) => { undervolt(false); }
        None => {}
    }
    let field_context = || -> Option<(Value, Value)> {
        if ab.is_none() || boot.is_empty() || game == "unknown" { return None; }
        let workload = std::env::var("CENTURION_GAME_WORKLOAD").ok()?;
        let workload = workload.trim();
        if workload.is_empty() || workload.len() > 128 || workload.chars().any(char::is_control) { return None; }
        let state = read_scene_state();
        if state["partial"] == true || state["gpu_pending"].is_string() || state["gpu_running"].is_string() { return None; }
        let platform = centurion_helpers::calctx::capture(None);
        if platform["power"] == "?" { return None; }
        let run = &preset["run"];
        if run.as_object().is_some_and(|r| r.iter().any(|(key, value)|
            match key.as_str() {
                "affinity" => value != "none",
                "nice" => value.as_i64() != Some(0),
                "autogroup" => false, // Only used with a nice boost.
                _ => true,
            })) { return None; }
        if values.as_object()?.is_empty() { return None; }
        let baseline = centurion_helpers::field::readback(values)?;
        Some((json!({"boot": boot, "game": game, "workload": workload, "scene": state["active"],
            "platform": platform, "baseline": baseline, "preset": values}), state["scene_generation"].clone()))
    }();
    let record_context = |side: &str| {
        let Some((context, generation)) = &field_context else { return };
        let Some(observed) = centurion_helpers::field::readback(values) else { return };
        let baseline = &context["baseline"];
        if side == "B" {
            if !centurion_helpers::field::applied_targets(baseline, &observed) { return; }
        } else if observed != *baseline {
            return;
        }
        update_scene_state(|st| {
            if st["scene_generation"] == *generation && st["game_session"].as_str() == session.as_deref() {
                st["game_comparison"] = json!({"context": context, "generation": generation, "observed": observed});
            }
        });
    };
    if ab == Some("A") {
        log!("centurion-gamemode: A/B comparison - this launch of {game} skips the game preset");
        // No game session is opened, so the launcher is recorded here: the GUI counts a live A launch as a
        // running game (it used to take the game scene for an orphan and leave it ~15 s into the game).
        let owner = OWNER.load(Ordering::SeqCst);
        let rec = centurion_helpers::proc_start_time(owner).map_or(Value::Null, |t| json!({"pid": owner, "start": t}));
        if !update_scene_state(|st| { st["ab_a"] = json!(true); st["ab_owner"] = rec; true }) {
            game_decision("PRE", false, "could not record A/B owner");
            if first && !paused && cfg["game_scene"].is_string() { leave_game_scene("pre_failed"); }
            finish_incomplete_session(session.as_deref());
            return (false, 1);
        }
        commit_ab_turn(turn);
        game_decision("PRE", true, "A/B · A");
        record_context("A");
        return (true, 0);
    }
    match start_reference(eff.as_deref(), only_scene, acquire) {
        Ok(reply) => {
            let ok = report("PRE", &reply);
            let info = reply["error"].as_str().or(reply["message"].as_str()).unwrap_or("");
            game_decision("PRE", ok, &format!("preset={} · refcount={} · {info}",
                eff.as_deref().unwrap_or("—"), reply["state"]["refcount"]));
            if ok { commit_ab_turn(turn); record_context("B"); }
            (true, (!ok) as i32)
        },
        Err(e) if e.contains(STILL_RUNNING) => {
            // The helper may still open the session: the scene stays, POST (or the GUI's orphan
            // clean-up, if no session ever appears) leaves it. `true` so WRAP still runs POST.
            game_decision("PRE", false, &e);
            log!("centurion-gamemode: {e} — the game scene stays");
            (true, 1)
        }
        Err(e) => {
            log!("centurion-gamemode: {e}");
            game_decision("PRE", false, &e);
            finish_incomplete_session(session.as_deref());
            // No game session exists, so nothing will ever call POST / release: do not leave the
            // game scene (Custom profile + its limits) behind with the machine believing a game runs.
            if first && cfg["game_scene"].as_str().is_some() && !paused {
                log!("centurion-gamemode: game mode could not start — leaving the game scene again");
                leave_game_scene("pre_failed");
            }
            (false, 1)
        }
    }
}

fn pre(name: Option<&str>) -> i32 { game_start(name, &game_name(None)).1 }

/// An A/B "A" launch is running: ab_a set and its recorded launcher still alive (unrecorded = untracked,
/// only its POST ends it — same rule as tune-helper's sessions).
fn ab_launch_live(st: &Value) -> bool {
    st["ab_a"] == true && centurion_helpers::session_alive(st["ab_owner"]["pid"].as_i64(), st["ab_owner"]["start"].as_u64())
}

/// The recorded A launch belongs to `owner` (this launcher). ab_a is one flag for the whole user, so
/// a game started next to an A launch read it as its own: no launch boost / affinity for it, and its
/// POST skipped the release. An unrecorded owner is untracked: taken for any launcher, as before.
/// WRAP's extra launch tuning (nice, CPU binding, zram, slice): only after a fully successful
/// PRE of a real preset. A partial or uncertain start still gets POST, never the boost.
fn launch_boost((entered, status): (bool, i32), preset: bool, st: &Value) -> bool {
    entered && status == 0 && preset && !ab_launch_of(st, OWNER.load(Ordering::SeqCst))
}

fn ab_launch_of(st: &Value, owner: i32) -> bool {
    st["ab_a"] == true && st["ab_owner"]["pid"].as_i64().map_or(true, |p| p == i64::from(owner))
}

fn now_s() -> u64 { std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0) }

fn state_dir() -> PathBuf {
    std::env::var_os("XDG_STATE_HOME").map(PathBuf::from).filter(|p| p.is_absolute())
        .or_else(|| std::env::var_os("HOME").map(|h| Path::new(&h).join(".local/state")))
        .unwrap_or_else(|| PathBuf::from("/nonexistent")).join("centurion")
}

/// The game's name: the launcher's (Lutris exports GAME_NAME to its scripts), CENTURION_GAME, else the
/// wrapped program's file name (past wine / env / shell wrappers).
fn game_name(cmd: Option<&[String]>) -> String {
    for v in ["CENTURION_GAME", "GAME_NAME", "LUTRIS_GAME_NAME", "SteamAppId"] {
        if let Ok(x) = std::env::var(v) { let x = x.trim().to_owned(); if !x.is_empty() && x.len() <= 128 { return x; } }
    }
    let wrappers = ["wine", "wine64", "env", "sh", "bash", "proton", "gamemoderun", "mangohud", "prime-run", "umu-run", "taskset", "nice"];
    cmd.into_iter().flatten().filter(|a| !a.starts_with('-') && !a.contains('=')).map(|a| Path::new(a).file_name().map_or(a.clone(), |f| f.to_string_lossy().into_owned()))
        .find(|b| !wrappers.contains(&b.as_str())).unwrap_or_else(|| "unknown".into())
}

/// The A/B comparison is on for `game` (tune.json "field_ab": true for every game, or a list of game names).
fn ab_on(cfg: &Value, game: &str) -> bool {
    match &cfg["field_ab"] { Value::Bool(b) => *b, Value::Array(a) => a.iter().any(|g| g.as_str() == Some(game)), _ => false }
}

/// A/B turn of a game when the comparison is on: launches alternate B (game preset), A (reference without
/// the preset), B, A, ...
fn ab_turn(cfg: &Value, game: &str) -> Option<(&'static str, Value)> {
    if !ab_on(cfg, game) { return None; }
    let f = state_dir().join("ab.json");
    let mut st = match std::fs::symlink_metadata(&f) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => json!({}),
        Ok(meta) if meta.is_file() => read_json(&f).filter(Value::is_object)?,
        _ => return None,
    };
    let n = st[game].as_u64().unwrap_or(0);
    st[game] = json!(n.wrapping_add(1));
    Some((if n % 2 == 0 { "B" } else { "A" }, st))
}

// The start lock spans selection and commit. A refused or uncertain PRE
// must not silently consume the next comparison turn.
fn commit_ab_turn(turn: Option<(&str, Value)>) {
    let Some((_, state)) = turn else { return };
    let dir = state_dir();
    if let Err(e) = replace_history(&dir.join("ab.json"), state.to_string().as_bytes()) {
        log!("centurion-gamemode: cannot save comparison turn: {e}");
    }
}

fn finish_incomplete_session(expected: Option<&str>) {
    let Some(id) = expected else { return };
    update_scene_state(|st| {
        if st["game_session"].as_str() == Some(id) {
            st["game_session"] = Value::Null;
            st["game_comparison"] = Value::Null;
        }
    });
    log_session(&json!({"id": id, "end": now_s(), "failed": true}));
}

/// Game sessions kept in game-sessions.jsonl; the oldest go first.
const SESSIONS_KEPT: usize = 500;

/// Which game was played when: for this user only, also a file an earlier version made.
fn log_session(v: &Value) {
    use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
    let _ = std::fs::create_dir_all(state_dir());
    let path = state_dir().join("game-sessions.jsonl");
    let lock = user_lock("game-sessions.lock");  // two games may start or end at once
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).mode(0o600).open(&path) {
        let _ = f.set_permissions(std::fs::Permissions::from_mode(0o600));
        let _ = writeln!(f, "{v}");
    }
    if lock.is_none() { return; }
    let Some(kept) = std::fs::read_to_string(&path).ok().and_then(|text| newest_sessions(&text, SESSIONS_KEPT)) else { return };
    let tmp = path.with_extension(format!("{}.tmp", std::process::id()));
    let written = std::fs::OpenOptions::new().create_new(true).write(true).mode(0o600).open(&tmp)
        .and_then(|mut f| f.write_all(kept.as_bytes()).and_then(|_| f.sync_all())).and_then(|_| std::fs::rename(&tmp, &path));
    if written.is_err() { let _ = std::fs::remove_file(tmp); }
}

/// The lines of the newest `keep` sessions (a session has a start and an end line with one id), or None when there are
/// no more than that.
fn newest_sessions(text: &str, keep: usize) -> Option<String> {
    let lines: Vec<(String, &str)> = text.lines()
        .filter_map(|l| Some((serde_json::from_str::<Value>(l).ok()?["id"].as_str()?.to_owned(), l))).collect();
    let mut seen = std::collections::HashSet::new();
    let ids: Vec<&String> = lines.iter().map(|(id, _)| id).filter(|id| seen.insert(id.as_str())).collect();
    let kept: std::collections::HashSet<&String> = ids[ids.len().checked_sub(keep).filter(|&n| n > 0)?..].iter().copied().collect();
    Some(lines.iter().filter(|(id, _)| kept.contains(id)).map(|(_, l)| format!("{l}\n")).collect())
}

// ── scenes ────────────────────────────────────────────────────────────────
// Same files and semantics as the GUI's Scenes tab (scenes.cpp). The shared
// runtime state lets the GUI and this tool agree on the active scene.

fn scenes_dir() -> PathBuf { config_dir().join("scenes") }

fn runtime_dir() -> PathBuf {
    std::env::var_os("XDG_RUNTIME_DIR").map(PathBuf::from).filter(|p| p.is_absolute())
        .unwrap_or_else(|| PathBuf::from(format!("/run/user/{}", unsafe { libc::getuid() })))
        .join("centurion")
}
fn scene_state_file() -> PathBuf { runtime_dir().join("scene.json") }
fn read_scene_state() -> Value { read_json(&scene_state_file()).filter(Value::is_object).unwrap_or_else(|| json!({})) }
fn write_scene_state(v: &Value) -> bool {
    let dir = runtime_dir();
    if std::fs::create_dir_all(&dir).is_err() { return false; }
    let tmp = dir.join(format!("scene.json.{}.tmp", std::process::id()));
    if std::fs::write(&tmp, v.to_string()).and_then(|_| std::fs::rename(&tmp, scene_state_file())).is_ok() {
        return true;
    }
    let _ = std::fs::remove_file(tmp);
    false
}

/// Compare and publish scene ownership under the same lock as the Qt runner.
fn edit_scene_state(edit: impl FnOnce(&mut Value) -> bool) -> bool {
    let Some(_lock) = user_lock("scene.json.lock") else { return false };
    let mut st = read_scene_state();
    edit(&mut st) && write_scene_state(&st)
}
/// Read-modify-write of scene.json under scene.json.lock (the GUI takes the same lock): two writers
/// can no longer drop each other's fields. Never held across a helper call.
fn update_scene_state<R: Default>(f: impl FnOnce(&mut Value) -> R) -> R {
    let Some(_lock) = user_lock("scene.json.lock") else { return R::default() };
    let mut st = read_scene_state();
    let r = f(&mut st);
    if write_scene_state(&st) { r } else { R::default() }
}

/// Message of a scene's Optimizations step that tune-helper refused because a game session owns tuning.
/// Starts with "skipped" (the GUI files such a step under "skipped", never "returned_ok").
const TUNING_DEFERRED_MSG: &str = "skipped: a game is running and its game preset owns the optimizations; \
    this scene's preset is applied when the last game closes";

/// Remembers the preset (None = restore the originals) a scene wanted but could not apply under a running
/// game. Tied to that scene's generation: any later scene switch makes the record stale and it is ignored.
fn defer_tuning(generation: &str, preset: Option<&str>) {
    let record = json!({"generation": generation, "preset": preset});
    edit_scene_state(|st| {
        if st["scene_generation"].as_str() != Some(generation) { return false; }
        st["tuning_deferred"] = record;
        true
    });
}

/// POST holds gamemode-start.lock. Leave the request durable across helper failure
/// or process death. Only acknowledge the exact request the helper accepted.
fn apply_deferred_tuning() {
    retry_scene_tuning(None, guarded_tuning_apply);
}

fn guarded_tuning_apply(req: &Value) -> Result<Value, String> {
    pkexec_helper_wait(&helper(), req, true)
}

fn retry_scene_tuning(expected: Option<&str>, apply: impl FnOnce(&Value) -> Result<Value, String>) -> bool {
    let Some(_write_lock) = user_lock_bounded("scene-write.lock", SCENE_LEASE_WAIT) else { return false };
    let state = read_scene_state();
    let record = &state["tuning_deferred"];
    if expected.is_some_and(|id| state["scene_generation"].as_str() != Some(id)) { return true; }
    if !state["game_scene"].is_null() || record["generation"].as_str().is_none()
        || record["generation"] != state["scene_generation"] {
        return true;
    }
    let Some(preset) = record.get("preset") else { return false };
    if !preset.is_null() && !preset.as_str().is_some_and(valid_name) {
        log!("centurion-gamemode: invalid deferred scene preset");
        return false;
    }
    match apply(&json!({"op": "apply_scene_preset", "preset": preset})) {
        Ok(v) if v["game_active"] == true => false,
        Ok(v) if v["ok"] == true => {
            let saved = edit_scene_state(|st| {
                if st["scene_generation"] != record["generation"] || st["tuning_deferred"] != *record { return false; }
                st["tuning_deferred"] = Value::Null;
                true
            });
            // Trying again would be refused the same settings again.
            report("deferred scene optimizations", &v);
            log!("centurion-gamemode: deferred scene optimizations applied");
            saved
        }
        Ok(v) => { log!("centurion-gamemode: deferred scene optimizations: {}", v["error"].as_str().unwrap_or("failed")); false }
        Err(e) => { log!("centurion-gamemode: deferred scene optimizations: {e}"); false }
    }
}

/// Running game sessions, from tune-helper's world-readable state (sessions
/// whose launcher has died are not counted).
fn game_refcount() -> i64 {
    read_json(Path::new("/run/centurion/tune/state.json")).map_or(0, |v| centurion_helpers::live_game_sessions(&v))
}

/// Exclusive per-user lock in $XDG_RUNTIME_DIR, held until the file drops.
fn user_lock(name: &str) -> Option<std::fs::File> {
    use std::os::unix::io::AsRawFd;
    let dir = runtime_dir();
    std::fs::create_dir_all(&dir).ok()?;
    let f = std::fs::OpenOptions::new().create(true).write(true).truncate(false).open(dir.join(name)).ok()?;
    loop {
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX) } == 0 { return Some(f); }
        if std::io::Error::last_os_error().kind() != std::io::ErrorKind::Interrupted { return None; }
    }
}

/// The scene lease is held across hardware steps, which can wait for a polkit prompt.
/// A game transition gives up after a bounded wait instead of blocking its launcher.
const SCENE_LEASE_WAIT: std::time::Duration = std::time::Duration::from_secs(20);

fn user_lock_bounded(name: &str, wait: std::time::Duration) -> Option<std::fs::File> {
    let dir = runtime_dir();
    std::fs::create_dir_all(&dir).ok()?;
    lock_bounded_at(&dir.join(name), wait)
}

fn lock_bounded_at(path: &Path, wait: std::time::Duration) -> Option<std::fs::File> {
    use std::os::unix::io::AsRawFd;
    let f = std::fs::OpenOptions::new().create(true).write(true).truncate(false).open(path).ok()?;
    let deadline = std::time::Instant::now() + wait;
    loop {
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0 { return Some(f); }
        let error = std::io::Error::last_os_error();
        if error.kind() == std::io::ErrorKind::Interrupted { continue; }
        if error.raw_os_error() != Some(libc::EWOULDBLOCK) { return None; }
        if std::time::Instant::now() >= deadline {
            log!("centurion-gamemode: {} still held after {} s; scene not applied", path.display(), wait.as_secs());
            return None;
        }
        std::thread::sleep(std::time::Duration::from_millis(50));
    }
}

// Held only while changing tuning. A game can still launch during CO Search.
// INTENTIONAL: a protected CO Search keeps writing trial offsets while games and the GUI run.
fn tuning_allowed() -> Option<std::fs::File> {
    use std::os::unix::{fs::OpenOptionsExt, io::AsRawFd};
    let dir = runtime_dir();
    let file = std::fs::create_dir_all(&dir).and_then(|_| {
        std::fs::OpenOptions::new().create(true).read(true).write(true).truncate(false)
            .mode(0o600).custom_flags(libc::O_NOFOLLOW).open(dir.join("co-search.lock"))
    });
    match file {
        Ok(f) if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_SH | libc::LOCK_NB) } == 0 => Some(f),
        _ => {
            log!("centurion-gamemode: tuning unavailable while CO Search owns the session");
            None
        }
    }
}

// ── game-session owner ──────────────────────────────────────────────────────
//
// tune-helper ends a game session on its own when the owner process is gone,
// so a launcher that was killed (or a POST hook that never ran) no longer
// leaves game mode stuck until reboot. WRAP owns its session itself; PRE/POST
// are short-lived hooks, so the owner is the launcher above them (the first
// ancestor that is not a shell or a small exec wrapper).

static OWNER: AtomicI32 = AtomicI32::new(0);

/// comm is cut to 15 bytes (TASK_COMM_LEN - 1): this tool itself reads back as "centurion-gamem".
const WRAPPER_COMMS: &[&str] = &["sh", "bash", "dash", "zsh", "fish", "ksh", "mksh", "busybox", "env", "timeout",
                                 "nice", "ionice", "stdbuf", "xargs", "setsid", "flock", "centurion-gamem"];

/// (comm, ppid) of `pid` from /proc/<pid>/stat.
fn proc_comm_ppid(pid: i32) -> Option<(String, i32)> {
    let s = std::fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    let (l, r) = (s.find('(')?, s.rfind(')')?);
    let ppid = s[r + 1..].split_whitespace().nth(1)?.parse().ok()?;
    Some((s[l + 1..r].to_owned(), ppid))
}

/// Interpreters whose scripts must count as wrappers too.
const SHELL_EXES: &[&str] = &["sh", "bash", "dash", "zsh", "fish", "ksh", "mksh", "busybox"];

/// A script started through its shebang (./start.sh, the usual Linux game launcher) has the
/// *script's file name* as comm ("start.sh"), so comm alone never matches "bash". The real
/// interpreter is in /proc/<pid>/exe. Without this check the game's own start.sh became the
/// session owner; when it exited (it often just spawns the game) the session was dropped,
/// the GUI saw "no game running" and left the game scene while the game was still up.
fn is_wrapper(pid: i32, comm: &str) -> bool {
    WRAPPER_COMMS.contains(&comm)
        || std::fs::read_link(format!("/proc/{pid}/exe")).ok()
            .and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned()))
            .is_some_and(|n| SHELL_EXES.contains(&n.as_str()))
        || is_lutris_wrapper(comm, &std::fs::read(format!("/proc/{pid}/cmdline")).unwrap_or_default())
}

/// Lutris starts the pre-launch script (unless "Wait for pre-launch script completion" is set) and
/// the post-exit script through their own `lutris-wrapper`: a python process that exits as soon as
/// the hook and everything the hook left behind have exited. It is not a shell, so PRE took it for
/// the launcher and made it the session owner. It is also a child subreaper: tune-helper's detached
/// pressure guard (up to 2 min) is re-parented to it and kept it alive that long. So about two
/// minutes into the game the "owner" exited, the session counted as dead, the GUI left the game
/// scene and restored the game tuning under the running game, and automatic AC / battery switching
/// took over again. The owner must be Lutris itself (the wrapper's parent).
/// comm: "lutris-wrapper:" (setproctitle) or "lutris-wrapper" (shebang); without setproctitle and
/// started as `python3 …/lutris-wrapper` only the command line names it.
fn is_lutris_wrapper(comm: &str, cmdline: &[u8]) -> bool {
    comm.starts_with("lutris-wrapper")
        || cmdline.split(|b| *b == 0).take(2).any(|a| {
            let a = String::from_utf8_lossy(a);
            a.starts_with("lutris-wrapper") || a.rsplit('/').next() == Some("lutris-wrapper")
        })
}

/// CENTURION_OWNER_PID: the process that owns the game session when PRE / POST are not run by the
/// launcher itself (the GUI's Heroic / Bottles watcher starts them detached and names itself). Only a
/// live process of this user is accepted (tune-helper checks the uid again).
fn owner_override() -> Option<i32> {
    let pid = std::env::var("CENTURION_OWNER_PID").ok()?.trim().parse::<i32>().ok().filter(|p| *p > 1)?;
    let st = std::fs::read_to_string(format!("/proc/{pid}/status")).ok()?;
    let uid = st.lines().find_map(|l| l.strip_prefix("Uid:"))?.split_whitespace().next()?.parse::<u32>().ok()?;
    (uid == unsafe { libc::getuid() }).then_some(pid)
}

fn launcher_pid() -> i32 {
    let mut pid = unsafe { libc::getppid() };
    for _ in 0..16 {
        if pid <= 1 { return 0; }
        let Some((comm, ppid)) = proc_comm_ppid(pid) else { return 0 };
        if comm == "systemd" || comm == "init" { return 0; }  // no launcher above us: untracked
        if !is_wrapper(pid, &comm) { return pid; }
        pid = ppid;
    }
    0
}

/// Keep completed game transitions available when the Scenes tab opens after POST.
fn apply_game_transition(scene: &str, parts: SceneParts, restore: Option<&str>, reason: &str) -> bool {
    let entering = restore.is_none();
    let mut steps = Vec::new();
    let state = read_scene_state();
    let from = state["active"].as_str().filter(|n| valid_name(n));
    let ok = apply_scene_traced(scene, parts, entering, restore, &mut steps);
    let phase = if entering { "enter" } else { "return" };
    game_event(scene, phase, ok, json!({"reason": reason, "from": from, "steps": steps}));
    ok
}

fn game_decision(phase: &str, ok: bool, detail: &str) {
    let st = read_scene_state();
    if let Some(scene) = st["game_scene"].as_str() {
        game_event(scene, phase, ok, json!({"detail": detail.chars().take(1024).collect::<String>()}));
    }
}

fn game_event(scene: &str, phase: &str, ok: bool, mut event: Value) {
    event["scene"] = json!(scene.chars().take(64).collect::<String>());
    event["t"] = json!(now_s());
    event["phase"] = json!(phase);
    event["ok"] = json!(ok);
    event["owner_pid"] = json!(OWNER.load(Ordering::SeqCst));
    if let Err(error) = record_game_transition(event) {
        log!("centurion-gamemode: could not record scene transition: {error}");
    }
}

fn record_game_transition(event: Value) -> std::io::Result<()> {
    use std::os::unix::fs::OpenOptionsExt;
    let _lock = user_lock("game-scenes.lock")
        .ok_or_else(|| std::io::Error::other("could not lock game scene history"))?;
    let dir = state_dir();
    let path = dir.join("game-scenes.json");
    // Preserve a damaged history for diagnosis instead of replacing it with one event.
    use std::io::Read;
    let events = match std::fs::OpenOptions::new().read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(&path) {
        Ok(file) => {
            if !file.metadata()?.is_file() { return Err(std::io::Error::other("invalid history file")); }
            let mut bytes = Vec::new();
            file.take(MAX_PRESET_BYTES + 1).read_to_end(&mut bytes)?;
            if bytes.len() as u64 > MAX_PRESET_BYTES { return Err(std::io::Error::other("oversized history")); }
            serde_json::from_slice::<Vec<Value>>(&bytes)?
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Vec::new(),
        Err(e) => return Err(e),
    };
    // Serialize each retained event once. Write a single contiguous buffer,
    // avoiding a syscall for each JSON token while the transition lock is held.
    let mut chunks = Vec::new();
    let mut size = 2;
    for item in std::iter::once(&event).chain(events.iter().rev()).take(100) {
        let encoded = serde_json::to_vec(item)?;
        size += encoded.len() + usize::from(!chunks.is_empty());
        if size > MAX_PRESET_BYTES as usize { break; }
        chunks.push(encoded);
    }
    if chunks.is_empty() { return Err(std::io::Error::other("game event exceeds history limit")); }
    let mut bytes = Vec::with_capacity(size.min(MAX_PRESET_BYTES as usize));
    bytes.push(b'[');
    for chunk in chunks.iter().rev() {
        if bytes.len() > 1 { bytes.push(b','); }
        bytes.extend_from_slice(chunk);
    }
    bytes.push(b']');
    replace_history(&path, &bytes)
}

fn replace_history(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    use std::os::unix::fs::OpenOptionsExt;
    if bytes.len() as u64 > MAX_PRESET_BYTES { return Err(std::io::Error::other("oversized history")); }
    if let Some(dir) = path.parent() { std::fs::create_dir_all(dir)?; }
    let tmp = path.with_extension(format!("{}.tmp", std::process::id()));
    let mut file = std::fs::OpenOptions::new().create_new(true).write(true).mode(0o600).open(&tmp)?;
    let result = file.write_all(bytes).and_then(|_| std::fs::rename(&tmp, path));
    if result.is_err() { let _ = std::fs::remove_file(tmp); }
    result
}

fn enter_game_scene(scene: &str, cpu: bool, gpu: bool) {
    let ok = apply_game_transition(scene, SceneParts { cpu, gpu, tuning: false }, None, "pre");
    if !ok { log!("centurion-gamemode: game scene \"{scene}\" was applied only partly — see the lines above"); }
}

fn scenes_paused() -> bool {
    read_json(&config_dir().join("scenes.json")).is_some_and(|v| v["paused"] == true)
}

fn game_scene_generation(st: &Value) -> Option<&str> {
    st["game_scene_generation"].as_str()
        .filter(|id| !id.is_empty() && st["scene_generation"].as_str() == Some(*id))
}

fn forget_game_scene(st: &mut Value) {
    for key in ["game_scene", "game_scene_generation", "before_game"] { st[key] = Value::Null; }
}

fn leave_game_scene(reason: &str) {
    let paused = scenes_paused();
    // Every caller holds gamemode-start.lock, so only one of POST and the GUI's orphan clean-up is in here.
    let st = read_scene_state();
    let Some(scene) = st["game_scene"].as_str() else { return };
    let before = st["before_game"].as_str().map(str::to_owned);
    let generation = game_scene_generation(&st);
    let keep = |why: &str| {
        edit_scene_state(|st| { forget_game_scene(st); true });
        log!("centurion-gamemode: {reason} — {why}");
        game_event(scene, if reason == "pre_failed" { "PRE" } else { "POST" }, true, json!({"detail": format!("{reason} · {why}")}));
    };
    let Some(generation) = generation else { return keep("a newer scene owns the settings") };
    if paused { return keep("scenes paused, no scene change"); }
    let auto = read_json(&config_dir().join("scenes.json")).unwrap_or(Value::Null);
    // A power source without a scene of its own goes back to what ran before the game.
    let for_source = (auto["auto"] == true).then(|| {
        let key = if on_ac_settled().unwrap_or(true) { "on_ac" } else { "on_battery" };
        auto[key].as_str().filter(|n| valid_name(n)).map(|n| (n.to_owned(), key))
    }).flatten();
    let (target, rule) = match for_source {
        Some((name, key)) => (Some(name), key),
        None => (before.filter(|n| valid_name(n)), "before_game"),
    };
    match target {
        Some(t) => {
            // Trying again cannot help a scene that is gone, and its record would hold back automatic switching.
            if let Err(e) = resolve_scene(&t, &mut Vec::new()) { return keep(&format!("return scene \"{t}\": {e}")); }
            log!("centurion-gamemode: {reason} ({rule}) — back to scene \"{t}\"");
            // The record goes when the return scene is published. Until then the next recovery can try again.
            if !apply_game_transition(&t, SceneParts { cpu: true, gpu: true, tuning: true }, Some(generation),
                                      &format!("{reason}/{rule}")) {
                edit_scene_state(|st| {
                    // Another scene took over during the return: nothing is left to go back from.
                    let stale = !st["game_scene"].is_null() && game_scene_generation(st).is_none();
                    if stale { forget_game_scene(st); }
                    stale
                });
            }
        }
        None => keep("no return scene configured"),
    }
}

use centurion_helpers::display::{self, ColorSetting};
use centurion_helpers::power::on_ac_settled;

#[derive(Clone, Copy)]
struct SceneParts { cpu: bool, gpu: bool, tuning: bool }

// Firmware attributes the kernel rejects through sysfs, written by the GPU
// helper over WMI instead (same table as fwattrtab.cpp).
// GPU WMAE keys come from legion_wmi::gpu_wmae_key, shared with the root helper.

/// The handler the GUI uses (platformprofile.cpp primaryHandler): Custom-capable first, then the
/// richer choice list, then the lowest node. Alphabetical order alone picked e.g. an amd-pmf handler
/// on machines that have two, so profiles were written to (and read from) the wrong one.
fn platform_profile_node() -> Option<String> {
    let dir = Path::new("/sys/class/platform-profile");
    let rd = |n: &str, f: &str| std::fs::read_to_string(dir.join(n).join(f)).ok().map(|s| s.trim().to_owned());
    let mut v: Vec<(bool, usize, String)> = std::fs::read_dir(dir).ok()?.flatten().filter_map(|e| {
        let node = e.file_name().to_string_lossy().into_owned();
        let (name, choices) = (rd(&node, "name")?, rd(&node, "choices")?);
        let choices: Vec<&str> = choices.split_whitespace().collect();
        let name = name.to_lowercase();
        let custom = choices.contains(&"custom") || ["lenovo", "gamezone", "legion", "ideapad"].iter().any(|h| name.contains(h));
        Some((custom, choices.len(), node))
    }).collect();
    v.sort_by(|a, b| b.0.cmp(&a.0).then(b.1.cmp(&a.1)).then(a.2.cmp(&b.2)));
    v.into_iter().next().map(|x| x.2)
}

/// Port of the GUI's nvidiaUsable() (scenes.cpp): the NVIDIA dGPU is on the bus with a driver bound
/// and the driver has actually initialised it. In iGPU-only mode / after a firmware power cut every
/// NVIDIA or WMI-GPU call can hang in the kernel (the helper sits in D state until pkexec's timeout),
/// so those steps are skipped instead. Directory listing only: no GPU wake-up.
fn nvidia_usable() -> bool {
    #[cfg(test)]
    if let Some(usable) = tests::NVIDIA_USABLE.get() { return usable; }
    centurion_helpers::dgpu_usable()
}
/// Port of the GUI's nvidiaRuntimeSleeping() (scenes.cpp): the dGPU is runtime suspended. Reading this does not wake it.
fn nvidia_asleep() -> bool {
    centurion_helpers::dgpu::cards().iter().any(|p| std::fs::read_to_string(p.join("power/runtime_status"))
        .is_ok_and(|s| matches!(s.trim(), "suspended" | "suspending" | "resuming")))
}
/// The GUI's soft steps (scenes.cpp, addSoftStep).
const SOFT_STEPS: [&str; 4] = ["lighting", "4-zone lighting", "keyboard light", "brightness"];
const GPU_OFF: &str = "skipped (NVIDIA dGPU is off)";

fn current_platform_profile() -> Option<String> {
    let p = match platform_profile_node() {
        Some(n) => PathBuf::from(format!("/sys/class/platform-profile/{n}/profile")),
        None => PathBuf::from("/sys/firmware/acpi/platform_profile"),
    };
    std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned())
}

/// The profile the firmware runs for the kernel's word. Before Linux 7.0 lenovo-wmi-gamezone had no "max-power":
/// with the Extreme mode, "performance" is Extreme and "balanced-performance" is Performance. The same rule as
/// pp::extremeAsPerformance() in the GUI (platformprofile.h): keep the two equal.
fn extreme_as_performance(handler: &str, choices: &str) -> bool {
    let has = |c: &str| choices.split_whitespace().any(|x| x == c);
    handler.trim() == "lenovo-wmi-gamezone" && has("balanced-performance") && has("performance") && !has("max-power")
}

fn profile_meaning(profile: String) -> String {
    let rd = |f: &str| platform_profile_node().and_then(|n| std::fs::read_to_string(format!("/sys/class/platform-profile/{n}/{f}")).ok());
    if !rd("name").zip(rd("choices")).is_some_and(|(n, c)| extreme_as_performance(&n, &c)) { return profile; }
    match profile.as_str() { "performance" => "max-power".into(), "balanced-performance" => "performance".into(), _ => profile }
}

/// OVERLAY: the line MangoHud shows next to `custom_text=Centurion` (its `exec=` re-runs this while
/// the game runs, so it only reads a few small files). Labels as on the Home tab.
fn overlay_line(scene: Option<&str>, profile: Option<&str>) -> String {
    let label = profile.map(|p| match p {
        "low-power" => "Power Saver".to_owned(), "quiet" => "Quiet".into(), "cool" => "Cool".into(),
        "balanced" => "Balanced".into(), "balanced-performance" => "Balanced Performance".into(),
        "performance" => "Performance".into(), "max-power" => "Extreme".into(), "custom" => "Custom".into(),
        other => other.replace('-', " "),
    });
    [scene.filter(|s| !s.is_empty()).map(str::to_owned), label].into_iter().flatten().collect::<Vec<_>>().join(" · ")
}

/// The state of a firmware-limits step whose writes all succeeded: "skipped" (the scene is partial, not failed) when
/// values were left out because this machine has no such limit or the NVIDIA GPU is off.
fn firmware_state(unknown: usize, gpu_off: bool) -> &'static str { if unknown > 0 || gpu_off { "skipped" } else { "ok" } }

/// Whether the scene's Optimizations step must run before its CPU curve: a CCD is parked, the scene applies a curve
/// profile, and its preset (or "restore originals") does not park one again. A scene that parks keeps the curve first.
fn unparks_before_curve(s: &Value, parked: bool, preset: impl FnOnce(&str) -> Option<Value>) -> bool {
    if !parked || !matches!(scene_choice(&s["cpu_curve"]), Some(Ok(_))) { return false; }
    match scene_choice(&s["tuning"]) {
        None => false,
        Some(Err(())) => true,
        Some(Ok(name)) => preset(&name).is_some_and(|p| matches!(p["values"]["cpu.ccd_park"].as_str(), None | Some("none"))),
    }
}

fn scene_choice(v: &Value) -> Option<Result<String, ()>> {
    if v["reset"] == true { return Some(Err(())); }
    v["profile"].as_str().filter(|n| valid_name(n)).map(|n| Ok(n.to_owned()))
}

/// A profile name this tool cannot use: reported as a failed step instead of being left out silently.
fn invalid_choice(v: &Value) -> Option<&str> {
    if v["reset"] == true { return None; }
    v["profile"].as_str().filter(|n| !n.is_empty() && !valid_name(n))
}

/// The GUI's built-in read-only scene (scenes.cpp, coVerification()): keep the two equal. It has no file.
const CO_VERIFICATION: &str = "CO Verification";

fn co_verification() -> Value {
    let choices = match platform_profile_node() {
        Some(n) => PathBuf::from(format!("/sys/class/platform-profile/{n}/choices")),
        None => PathBuf::from("/sys/firmware/acpi/platform_profile_choices"),
    };
    let mut scene = json!({});
    if std::fs::read_to_string(choices).is_ok_and(|c| c.split_whitespace().any(|c| c == "performance")) {
        scene["platform_profile"] = json!("performance");
    }
    if tune::cpu_vendor() == tune::Vendor::Amd { scene["tuning"] = json!({"profile": "CO validation"}); }
    scene
}

/// Same inheritance as scenes::resolve() in the GUI: parent, then layers, then the scene itself.
/// Command and shortcut stay local; of the Studio options only these are inherited.
fn resolve_scene(name: &str, path: &mut Vec<String>) -> Result<Value, String> {
    const INHERITED: [&str; 6] = ["amd", "effect", "mode", "scale", "hdr", "colorProfile"];
    if path.len() >= 16 || path.iter().any(|n| n == name) { return Err(format!("circular or oversized scene graph at {name}")); }
    let file = scenes_dir().join(format!("{name}.json"));
    let own = if name == CO_VERIFICATION && !file.exists() { Some(co_verification()) }
        else { valid_name(name).then(|| read_json(&file)).flatten() }
        .filter(Value::is_object).ok_or_else(|| format!("missing scene: {name}"))?;
    path.push(name.to_owned());
    let studio = &own["studio"];
    let refs = studio["parent"].as_str().filter(|p| !p.is_empty()).into_iter()
        .chain(studio["layers"].as_array().into_iter().flatten().filter_map(Value::as_str));
    let mut out = json!({});
    for item in refs.map(|r| resolve_scene(r, path)).collect::<Result<Vec<_>, _>>()?.iter().chain([&own]) {
        // One panel choice: the nearer scene's rate replaces an inherited mode, and the other way round.
        let mode = item["studio"]["mode"].as_str().is_some_and(|m| !m.is_empty());
        if mode {
            if let Some(display) = out["display"].as_object_mut() { display.remove("refresh"); }
        } else if item["display"]["refresh"].as_f64().is_some_and(|hz| hz > 0.0) {
            if let Some(studio) = out["studio"].as_object_mut() { studio.remove("mode"); }
        }
        // Firmware limits exist only in Custom: another profile chosen here ends their inheritance.
        if item["platform_profile"].as_str().is_some_and(|p| !p.is_empty() && p != "custom") {
            if let Some(o) = out.as_object_mut() { o.remove("firmware"); o.remove("fan_table"); }
        }
        for (key, value) in item.as_object().into_iter().flatten() {
            match key.as_str() {
                "command" | "shortcut" => {}
                "display" | "lighting" | "firmware" | "studio" => for (k, v) in value.as_object().into_iter().flatten() {
                    if key != "studio" || INHERITED.contains(&k.as_str()) { out[key][k] = v.clone(); }
                },
                _ => out[key] = value.clone(),
            }
        }
    }
    path.pop();
    if !own["command"].is_null() { out["command"] = own["command"].clone(); }
    for (k, v) in studio.as_object().into_iter().flatten() { out["studio"][k] = v.clone(); }
    Ok(out)
}

/// Studio options only the Centurion window can carry out: (missing from this apply, continued by the window later).
/// The first list is also scenes::windowOnly() in the GUI: keep them equal.
fn window_only(studio: &Value) -> (Vec<&'static str>, Vec<&'static str>) {
    let set = |k: &&str| studio[*k] == true || studio[*k].as_str().is_some_and(|v| !v.is_empty());
    (["amd", "effect", "before", "after"].into_iter().filter(set).collect(),
     ["adaptive", "workload", "exit", "restore", "failure", "recover"].into_iter().filter(set).collect())
}

/// CPU limits can take the WMI route too; only the GPU's own values need the GPU. (cpu, gpu)
fn split_wmi(values: serde_json::Map<String, Value>) -> (serde_json::Map<String, Value>, serde_json::Map<String, Value>) {
    values.into_iter().partition(|(k, _)| !matches!(k.as_str(), "ctgp" | "boost_up" | "boost_down" | "gpu_temp" | "ac_offset"))
}

fn apply_keyboard_lighting(req: &Value) -> Result<String, String> {
    let out = Command::new("dbus-send")
        .args(["--session", "--print-reply", "--reply-timeout=65000", "--dest=com.centurion.Centurion",
               "/com/centurion/Centurion", "com.centurion.Centurion.ApplyKeyboardLighting", &format!("string:{req}")])
        .output()
        .map_err(|e| format!("keyboard lighting needs the running Centurion app ({e})"))?;
    if out.status.success() {
        Ok("applied".into())
    } else {
        Err(format!("keyboard lighting not applied ({})",
                    String::from_utf8_lossy(&out.stderr).trim()))
    }
}

fn firmware_error(v: &Value) -> String {
    let mut details = Vec::new();
    if let Some(e) = v["error"].as_str() { details.push(e.to_owned()); }
    for item in v["results"].as_array().into_iter().flatten().filter(|r| r["ok"] != true) {
        let key = item["what"].as_str().or_else(|| item["path"].as_str()
            .and_then(|p| Path::new(p).parent()?.file_name()?.to_str())).unwrap_or("firmware");
        let key = item["requested"].as_i64().map_or_else(|| key.to_owned(), |v| format!("{key} = {v}"));
        if let Some(e) = item["error"].as_str().or_else(|| item["message"].as_str()) {
            details.push(format!("{key}: {e}"));
        }
        if let Some(e) = item["rollback_error"].as_str() { details.push(format!("{key}: rollback: {e}")); }
    }
    if details.is_empty() { "firmware request failed".into() } else { details.join("; ") }
}

/// Applies a saved scene in dependency order, printing one line per part.
/// A failing part is reported and the rest still runs. Returns whether all of the scene was applied.
fn apply_scene(name: &str, parts: SceneParts, entering_game: bool, restore_generation: Option<&str>) -> bool {
    apply_scene_traced(name, parts, entering_game, restore_generation, &mut Vec::new())
}

/// One apply of a scene: the generation it owns and what its steps recorded so far.
struct SceneRun<'a> {
    name: &'a str,
    id: String,
    parts: SceneParts,
    ok: bool,
    /// Something was left out, but nothing failed: the deferred GPU curve still follows.
    partial: bool,
    problems: Vec<String>,
    /// The first failed step that holds the GPU curve back; lighting and screen brightness never do.
    blocker: Option<String>,
    limits_left_out: bool,
    tuning_done: bool,
    cpu_curve_written: bool,
    deferred_gpu: Option<String>,
    /// The history of a game transition: every step when `traced`, otherwise only what ends the apply.
    steps: &'a mut Vec<Value>,
    traced: bool,
}

impl SceneRun<'_> {
    fn superseded(&self) -> bool { read_scene_state()["scene_generation"].as_str() != Some(self.id.as_str()) }

    fn record(&mut self, what: &str, state: &str, msg: String) {
        log!("centurion-gamemode: scene {}: {}{what}: {msg}", self.name, if state == "failed" { "✗ " } else { "" });
        // Command arguments and their output do not belong in persistent history.
        let detail = if what == "command" { String::new() } else { msg.chars().take(512).collect::<String>() };
        if state != "ok" { self.problems.push(format!("{what}: {detail}")); }
        if state == "failed" && !SOFT_STEPS.contains(&what) { self.blocker.get_or_insert_with(|| format!("{what}: {detail}")); }
        match state {
            "failed" => self.ok = false,
            "skipped" => self.partial = true,
            _ => {}
        }
        if self.traced {
            let mut step = json!({"step":what, "ok":state != "failed", "detail":detail});
            if state == "skipped" { step["skipped"] = json!(true); }
            self.steps.push(step);
        }
    }

    fn line(&mut self, what: &str, r: Result<String, String>) {
        match r {
            Ok(msg) => self.record(what, "ok", msg),
            Err(msg) => self.record(what, "failed", msg),
        }
    }
}

/// The steps of a scene in their order. An apply stops between two of them when another scene took over.
const SCENE_STEPS: [fn(&mut SceneRun, &Value); 16] = [
    fan_boost, power_profile, fan_boost_check, firmware_limits, tuning_before_curve, cpu_curve, gpu_curve, tuning,
    fan_curve, keyboard_lighting, zone4_lighting, backlight_and_overdrive, display_mode, display_options,
    user_command, screen_brightness,
];

fn apply_scene_traced(name: &str, parts: SceneParts, entering_game: bool, restore_generation: Option<&str>,
                      steps: &mut Vec<Value>) -> bool {
    let Some(_tuning_guard) = tuning_allowed() else { return false };
    if !valid_name(name) { log!("centurion-gamemode: invalid scene name '{name}'"); return false; }
    let s = match resolve_scene(name, &mut Vec::new()) {
        Ok(s) => s,
        Err(e) => {
            steps.push(json!({"step":"Scene", "ok":false, "detail":e}));
            log!("centurion-gamemode: scene \"{name}\": {e} ({})", scenes_dir().display());
            return false;
        }
    };
    static NEXT_SCENE: AtomicU64 = AtomicU64::new(0);
    let nanos = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_nanos());
    let id = format!("{}-{nanos}-{}", std::process::id(), NEXT_SCENE.fetch_add(1, Ordering::Relaxed));
    // A deferred write that already owns the generation finishes before a new one can claim it.
    let Some(write_lock) = user_lock_bounded("scene-write.lock", SCENE_LEASE_WAIT) else {
        steps.push(json!({"step":"scene-write.lock", "ok":false, "detail":"could not acquire scene lock"}));
        return false;
    };
    if !claim_scene(name, &id, entering_game, restore_generation) {
        steps.push(json!({"step":"Scene", "ok":false, "detail":"scene changed or state unavailable"}));
        return false;
    }
    let mut run = SceneRun {
        name, id, parts, ok: true, partial: false, problems: Vec::new(), blocker: None, limits_left_out: false,
        tuning_done: false, cpu_curve_written: false, deferred_gpu: None, steps,
        traced: entering_game || restore_generation.is_some(),
    };
    for (key, what, used) in [("cpu_curve", "CPU curve", parts.cpu), ("gpu_curve", "GPU curve", parts.gpu), ("tuning", "Optimizations", parts.tuning)] {
        if let Some(bad) = invalid_choice(&s[key]).filter(|_| used) { run.line(what, Err(format!("invalid profile name '{bad}'"))); }
    }
    for step in SCENE_STEPS {
        if run.superseded() { return false; }
        step(&mut run, &s);
    }
    if !publish_scene(&mut run, &s["studio"], restore_generation) { return false; }

    // Keep the same lease as the GUI until publication. Deferred workers
    // reacquire it and validate the generation before touching hardware.
    drop(write_lock);
    let complete = run.ok && !run.partial;
    schedule_gpu_curve(&mut run) && complete
}

/// Makes this apply the owner of the scene state. False: the scene to return from is gone, or the state cannot be saved.
fn claim_scene(name: &str, id: &str, entering_game: bool, restore_generation: Option<&str>) -> bool {
    edit_scene_state(|st| {
        if let Some(expected) = restore_generation {
            if st["scene_generation"].as_str().unwrap_or("") != expected { return false; }
            if !st["game_scene"].is_null() {
                if game_scene_generation(st) != Some(expected) { return false; }
                st["game_scene_generation"] = json!(id);  // an interrupted return can still be recovered
            }
        }
        // A return that failed leaves its record: the way back stays unless another scene was chosen since.
        let returning = !st["game_scene"].is_null() && game_scene_generation(st).is_some();
        st["scene_generation"] = json!(id);
        st["external_pending"] = json!(id);
        st["external_result"] = Value::Null;
        st["gpu_pending"] = Value::Null;
        st["gpu_running"] = Value::Null;
        if entering_game {
            if !returning { st["before_game"] = st["active"].clone(); }
            st["game_scene"] = json!(name);
            st["game_scene_generation"] = json!(id);
            // Publish the game scene before its first step so an interrupted PRE can be recovered.
            st["active"] = json!(name);
            st["partial"] = json!(true);
        }
        true
    })
}

fn fan_boost_request(on: bool) -> Value { json!({"device": "fan_fullspeed", "value": if on { "1" } else { "0" }}) }

/// 0. EC fan boost (Full Speed flag) FIRST: switching it off before the profile change means
///    the fans never spin up for the new profile and then drop again.
fn fan_boost(run: &mut SceneRun, s: &Value) {
    if let Some(on) = s["fan_fullspeed"].as_bool() {
        run.line("Fan boost", helper_ok("legion-profile-helper", &fan_boost_request(on))
            .map(|_| if on { "turbo".into() } else { "auto".into() }));
    }
}

/// 1. power profile (firmware limits below need Custom)
fn power_profile(run: &mut SceneRun, s: &Value) {
    if let Some(p) = s["platform_profile"].as_str().filter(|p| !p.is_empty() && p.len() <= 32) {
        let r = helper_ok("legion-profile-helper", &json!({"profile": p, "handler": platform_profile_node()}))
            .and_then(|v| match v["effective"].as_str() {
                Some(actual) if actual == p => Ok(actual.to_owned()),
                Some(actual) => Err(format!("requested {p}, firmware reports {actual}")),
                None => Err(format!("profile written but not verified: {}", v["readback_error"].as_str().unwrap_or("no readback"))),
            });
        run.line("power profile", r);
    }
}

/// The EC may reset the flag when the profile changes: re-assert only if it no longer matches.
fn fan_boost_check(run: &mut SceneRun, s: &Value) {
    if let (Some(on), Some(_)) = (s["fan_fullspeed"].as_bool(), s["platform_profile"].as_str().filter(|p| !p.is_empty())) {
        let h = format!("{HELPER_DIR}/legion-profile-helper");
        let checked = pkexec_helper(&h, &json!({"fan_fullspeed": "get"})).and_then(|reply| {
            if reply["ok"] != true {
                return Err(reply["error"].as_str().unwrap_or("fan boost readback failed").to_owned());
            }
            let actual = reply["on"].as_bool().ok_or("fan boost readback is missing")?;
            if actual == on { return Ok("unchanged".to_owned()); }
            let reply = pkexec_helper(&h, &fan_boost_request(on))?;
            if reply["ok"] == true {
                Ok("re-applied after the profile change".to_owned())
            } else {
                Err(reply["error"].as_str().unwrap_or("fan boost reapply failed").to_owned())
            }
        });
        run.line("Fan boost check", checked);
    }
}

/// 2. firmware limits
fn firmware_limits(run: &mut SceneRun, s: &Value) {
    if let Some(fw) = s["firmware"].as_object().filter(|m| !m.is_empty()) {
        match apply_limits(fw) {
            Ok((state, msg)) => { run.limits_left_out = state == "skipped"; run.record("firmware limits", state, msg); }
            Err(e) => run.record("firmware limits", "failed", e),
        }
    }
}

/// Where the limits of a scene are written: the kernel's attributes, or the firmware's WMI calls.
#[derive(Default)]
struct LimitRoutes { batch: Vec<Value>, wmi: serde_json::Map<String, Value>, unknown: usize, read_only: usize }

/// Match the GUI's routing: verified CPU fallbacks once the kernel attribute is gone, and the limits this firmware
/// lists (fwattrtab.cpp listedHere). `row`: the attribute in the GUI's range cache. It only selects the route; the
/// privileged helper independently verifies the feature ID on the exact machine and BIOS.
fn cached_route(attr: &str, in_sysfs: bool, row: &Value) -> Option<&'static str> {
    match attr {
        "ppt_pl1_tau" if row["wmi_listed"] == true => Some("pl1_tau"),
        "cpu_temp" if row["wmi_listed"] == true => Some("cpu_temp"),
        "gpu_temp" if row["wmi_listed"] == true => Some("gpu_temp"),
        _ if in_sysfs || row["wmae_verified"] != true => None,
        "ppt_pl1_spl" => Some("spl"),
        "ppt_pl2_sppt" => Some("sppt"),
        "ppt_pl3_fppt" => Some("fppt"),
        "cpu_temp" => Some("cpu_temp"),
        _ => None,
    }
}

fn limit_routes(fw: &serde_json::Map<String, Value>) -> LimitRoutes {
    let mut to = LimitRoutes::default();
    for (attr, val) in fw {
        let Some(v) = val.as_i64() else { to.unknown += 1; continue };
        // Never written (the GUI skips them the same way), so an older scene that captured one is still complete.
        if centurion_helpers::FW_READ_ONLY.contains(&attr.as_str()) { to.read_only += 1; continue; }
        // Match GUI discovery: prefer valid kernel ranges, use the same WMI keys
        // for unranged GPU attributes. Canonical device order is important for approval digests.
        let mut dirs: Vec<_> = std::fs::read_dir("/sys/class/firmware-attributes").into_iter().flatten().flatten()
            .map(|d| d.path().join("attributes").join(attr)).filter(|d| d.join("current_value").is_file()).collect();
        dirs.sort();
        let dir = dirs.last();
        if let Some(dir) = dir {
            let num = |f: &str| std::fs::read_to_string(dir.join(f)).ok().and_then(|x| x.trim().parse::<i64>().ok());
            if let (Some(min), Some(max), Some(_step)) = (num("min_value"), num("max_value"), num("scalar_increment")) {
                if !centurion_helpers::legion_wmi::zero_firmware_range(min, max) && !centurion_helpers::legion_wmi::kernel_id_misses(attr) {
                    to.batch.push(json!({"path": dir.join("current_value"), "value": v}));
                    continue;
                }
            }
        }
        if let Some(key) = centurion_helpers::legion_wmi::gpu_wmae_key(attr) {
            to.wmi.insert(key.into(), json!(v)); continue;
        }
        let cache = std::env::var_os("XDG_CACHE_HOME").map(PathBuf::from).filter(|p| p.is_absolute())
            .or_else(|| std::env::var_os("HOME").map(|h| Path::new(&h).join(".cache")))
            .and_then(|c| read_json(&c.join("centurion/fwattr-ranges.json")))
            .filter(|v| v["_machine"] == json!(centurion_helpers::legion_wmi::verify_key())).unwrap_or_default();
        if let Some(key) = cached_route(attr, dir.is_some(), &cache[attr.as_str()]) {
            to.wmi.insert(key.into(), json!(v)); continue;
        }
        to.unknown += 1;
    }
    to
}

/// (step state, what was written)
fn apply_limits(fw: &serde_json::Map<String, Value>) -> Result<(&'static str, String), String> {
    if current_platform_profile().as_deref() != Some("custom") {
        return Err("needs the Custom power profile (set it in this scene)".into());
    }
    let LimitRoutes { batch, wmi, unknown, read_only } = limit_routes(fw);
    let mut note = if unknown > 0 { format!(" ({unknown} not present here)") } else { String::new() };
    if read_only > 0 { note += &format!(" ({read_only} read-only left alone)"); }
    let mut details = Vec::new();
    let sysfs = (|| -> Result<(), String> {
        if batch.is_empty() { return Ok(()); }
        let v = pkexec_helper(&format!("{HELPER_DIR}/fwattr-helper"), &json!({"scene": true, "batch": batch}))?;
        if v["ok"] == true { return Ok(()); }
        Err(firmware_error(&v))
    })();
    match &sysfs {
        Ok(()) => details.push(format!("{} sysfs value(s)", batch.len())),
        Err(e) => details.push(format!("sysfs: {e}")),
    }
    // Always two requests, as in the GUI: root approves exact payloads, so the CPU part must look
    // the same with the GPU on and off.
    let (cpu, gpu) = split_wmi(wmi);
    let send = |label: &str, values: &serde_json::Map<String, Value>| -> Result<String, String> {
        let v = pkexec_helper(&format!("{HELPER_DIR}/legion-gpu-helper"), &json!({"op": "apply", "values": values, "scene": true}))?;
        if v["ok"] != true { return Err(firmware_error(&v)); }
        Ok(format!("{} {label} value(s) (WMI)", values.len()))
    };
    let (mut ok, mut gpu_off) = (sysfs.is_ok(), false);
    if !(cpu.is_empty() && gpu.is_empty()) && !sysfs.is_ok() {
        details.push("WMI phase not sent because sysfs did not verify".into());
    } else {
        for (label, values) in [("CPU", &cpu), ("GPU", &gpu)] {
            if values.is_empty() { continue; }
            if label == "GPU" && !nvidia_usable() {
                gpu_off = true;
                details.push(format!("{} GPU value(s) {GPU_OFF}", values.len()));
                continue;
            }
            match send(label, values) {
                Ok(msg) => details.push(msg),
                Err(e) => { ok = false; details.push(format!("{label} (WMI): {e}")); break; }
            }
        }
    }
    let summary = details.join("; ") + &note;
    if ok { Ok((firmware_state(unknown, gpu_off), summary)) } else { Err(summary) }
}

/// The curve of a parked CCD cannot be written per core: a preset that brings it back goes first (as in the GUI).
fn tuning_before_curve(run: &mut SceneRun, s: &Value) {
    if run.parts.cpu && unparks_before_curve(s, tune::cpu_vendor() == tune::Vendor::Amd && tune::ccd_parked(),
        |name| load_preset(Some(name)).ok().map(|(_, preset)| preset)) {
        tuning(run, s);
    }
}

/// 5. Optimizations preset — switched, not stacked ("replace"); a preset
///    is applied by name from the approved store (tune-profile-helper).
fn tuning(run: &mut SceneRun, s: &Value) {
    if !run.parts.tuning || run.tuning_done { return; }
    run.tuning_done = true;
    if let Some(c) = scene_choice(&s["tuning"]) {
        let r = apply_tuning(&run.id, c);
        run.line("Optimizations", r);
    }
}

fn apply_tuning(id: &str, c: Result<String, ()>) -> Result<String, String> {
    let preset = match &c { Err(()) => Value::Null, Ok(n) => json!(n) };
    let v = pkexec(&json!({"op": "apply_scene_preset", "preset": preset}))?;
    if v["game_active"] == true {
        defer_tuning(id, c.as_ref().ok().map(String::as_str));
        return Ok(TUNING_DEFERRED_MSG.into());
    }
    if !whole(&v) {
        let mut details = vec![v["error"].as_str().unwrap_or(if v["partial"] == true { "some settings were left out" } else { "failed" }).to_owned()];
        for row in v["results"].as_array().into_iter().flatten()
            .chain(v["restored"]["errors"].as_array().into_iter().flatten()) {
            if let Some(error) = row["error"].as_str() {
                details.push(format!("{}: {error}", row["key"].as_str().unwrap_or("?")));
            }
        }
        return Err(details.join("; "));
    }
    let omitted: Vec<_> = v["approval_omitted_keys"].as_array().into_iter().flatten().filter_map(Value::as_str).collect();
    if !omitted.is_empty() {
        return Err(format!("preset applied with settings omitted from approval: {}", omitted.join(", ")));
    }
    let mut out = match c { Err(()) => "originals restored".to_owned(), Ok(n) => format!("\"{n}\"") };
    // Same note as the GUI scene step: written, but read back differently.
    let stuck: Vec<(&str, u64)> = v["results"].as_array().into_iter().flatten()
        .filter_map(|r| Some((r["key"].as_str()?, r["mismatch_count"].as_u64().filter(|&m| m > 0)?))).collect();
    if !stuck.is_empty() {
        let keys: Vec<&str> = stuck.iter().map(|(k, _)| *k).collect();
        out += &format!(" · ⚠ {} value(s) did not stick ({})", stuck.iter().map(|(_, m)| m).sum::<u64>(), keys.join(", "));
    }
    Ok(out)
}

/// 3. CPU curve, 4. GPU curve — CPU first, GPU a moment later, as for undervolt
fn cpu_curve(run: &mut SceneRun, s: &Value) {
    if !run.parts.cpu { return; }
    let Some(c) = scene_choice(&s["cpu_curve"]) else { return };
    run.cpu_curve_written = true;
    let r = match (tune::cpu_vendor(), c) {
        (tune::Vendor::Intel, Err(())) => helper_ok("intel-uv-helper", &json!({"op": "reset", "hold": true})).map(|_| "reset (0 mV)".into()),
        (tune::Vendor::Intel, Ok(n)) => apply_intel(&config_dir().join(format!("intel-uv-profiles/{n}.json")), true).map(|_| format!("\"{n}\"")),
        (tune::Vendor::Amd, Err(())) => helper_ok("ryzen-co-helper", &json!({"op": "reset"})).map(|_| "reset (0)".into()),
        (tune::Vendor::Amd, Ok(n)) => apply_ryzen(&ryzen_profiles_dir().join(format!("{n}.json")), s["platform_profile"].as_str().unwrap_or("")).map(|note| format!("\"{n}\"{note}")),
        _ => Err("no CPU curve backend for this CPU".into()),
    };
    run.line("CPU curve", r);
}

fn gpu_curve(run: &mut SceneRun, s: &Value) {
    if !run.parts.gpu { return; }
    let Some(c) = scene_choice(&s["gpu_curve"]) else { return };
    let usable = nvidia_usable();
    match c {
        _ if !usable => run.record("GPU curve", "skipped", GPU_OFF.into()),
        Err(()) => {
            if run.cpu_curve_written { std::thread::sleep(UNDERVOLT_GAP); }
            if run.superseded() { return; }
            run.line("GPU curve", helper_ok("nvcurve-root-helper", &json!({"op": "reset_gpu_curve", "origin": "scene"})).map(|_| "reset".into()));
        }
        // A curve profile (undervolt / overclock) is applied GPU_DEFER after the scene, in the
        // background: never in the middle of the power-profile / firmware-limit / CPU-curve switch.
        Ok(n) => run.deferred_gpu = Some(n),
    }
}

/// 5a. Custom-mode fan curve: only while the Custom profile is active (the EC follows the table there only).
fn fan_curve(run: &mut SceneRun, s: &Value) {
    if let Some(lv) = s["fan_table"].as_array().filter(|a| a.len() == 10 && a.iter().all(|x| x.as_u64().is_some_and(|n| (1..=10).contains(&n)))) {
        run.line("Fan curve", if current_platform_profile().as_deref() != Some("custom") {
            Ok("skipped (not the Custom power profile)".into())
        } else {
            helper_ok("legion-profile-helper", &json!({"fan_table": "set", "levels": lv, "scene": true})).map(|_| "table written".into())
        });
    }
}

/// 6. Keyboard lighting goes through the running app, which writes approved scene values only.
///    A machine without the keyboard skips the step (as the GUI does); it is not a failed scene.
///    A scene with a live effect uses its brightness for the stream only (as the GUI does): no stored write.
fn keyboard_lighting(run: &mut SceneRun, s: &Value) {
    let live_effect = s["studio"]["effect"].as_str().is_some_and(|id| !id.is_empty() && id != "off");
    let light = lighting::scene_request(&s["lighting"], live_effect);
    if light.is_some() && !centurion_spectrum::present() {
        run.line("lighting", Ok("no Spectrum keyboard here; skipped".into()));
    } else if let Some(req) = light {
        run.line("lighting", apply_keyboard_lighting(&req));
    }
}

/// 6a. 4-zone RGB keyboard (same request as the Lighting tab's Apply).
fn zone4_lighting(run: &mut SceneRun, s: &Value) {
    if let Some(z) = s["zone4"].as_object().filter(|z| !z.is_empty()) {
        let mut req = Value::Object(z.clone());
        req["op"] = json!("z4_set");
        if !centurion_spectrum::zone4::present() {
            run.line("4-zone lighting", Ok("no 4-zone keyboard here; skipped".into()));
        } else {
            run.line("4-zone lighting", apply_keyboard_lighting(&req));
        }
    }
}

/// 6b. white keyboard backlight level (ideapad LED) and 6c. panel Over Drive.
fn backlight_and_overdrive(run: &mut SceneRun, s: &Value) {
    if let Some(n) = s["kbd_backlight"].as_u64().filter(|n| *n <= 10) {
        run.line("keyboard light", helper_ok("legion-profile-helper", &json!({"device": "kbd_backlight", "value": n.to_string()}))
            .map(|_| format!("level {n}")));
    }
    if let Some(on) = s["panel_od"].as_bool() {
        run.line("panel Over Drive", helper_ok("legion-gpu-helper", &json!({"op": "set_panel_od", "on": on, "scene": true}))
            .map(|_| if on { "on".into() } else { "off".into() }));
    }
}

/// 6d. internal panel — as the user, through the desktop's own tool. A mode includes the refresh rate.
fn display_mode(run: &mut SceneRun, s: &Value) {
    if let Some(mode) = s["studio"]["mode"].as_str().filter(|m| !m.is_empty()) {
        let parsed = mode.split_once('x').and_then(|(w, r)| r.split_once('@').map(|(h, z)| (w, h, z)))
            .and_then(|(w, h, z)| Some((w.parse().ok()?, h.parse().ok()?, z.parse().ok()?)));
        run.line("display mode", parsed.ok_or_else(|| "invalid display mode".to_owned()).and_then(|(w, h, z)| display::set_mode(w, h, z)));
    } else if let Some(hz) = s["display"]["refresh"].as_f64().filter(|h| *h > 0.0) {
        run.line("display", display::set_refresh(hz));
    }
}

fn display_options(run: &mut SceneRun, s: &Value) {
    let studio = &s["studio"];
    if let Some(scale) = studio["scale"].as_f64().filter(|v| (0.5..=4.0).contains(v)) {
        run.line("display scale", display::set_scale(scale));
    }
    if let Some(hdr) = studio["hdr"].as_str().filter(|v| matches!(*v, "on" | "off")) {
        run.line("HDR", display::set_color(ColorSetting::Hdr, hdr == "on"));
    }
    if let Some(source) = studio["colorProfile"].as_str().filter(|v| matches!(*v, "edid" | "srgb")) {
        run.line("color profile", display::set_color(ColorSetting::PanelColorProfile, source == "edid"));
    }
}

/// 7. user command — as the user, no shell, detached
fn user_command(run: &mut SceneRun, s: &Value) {
    if let Some(cmd) = s["command"].as_str().map(str::trim).filter(|c| !c.is_empty()) {
        // Same quoting rules as the GUI (QProcess::splitCommand).
        let result = run_scene_command(cmd, |req| pkexec_helper(&format!("{HELPER_DIR}/tune-helper"), req), || run.superseded());
        run.line("command", result);
    }
}

/// 8. screen brightness — after the command (it may switch display mode / GPU and reset the backlight).
fn screen_brightness(run: &mut SceneRun, s: &Value) {
    if let Some(pct) = s["display"]["brightness"].as_u64().filter(|p| (1..=100).contains(p)) {
        let display_changed = s["display"]["refresh"].as_f64().is_some_and(|h| h > 0.0)
            || ["mode", "scale", "hdr", "colorProfile"].iter().any(|k| !s["studio"][*k].is_null());
        run.line("brightness", if display_changed { display::set_brightness_after_display_change(pct as u32) } else { display::set_brightness(pct as u32) });
    }
}

/// Records what is left to the Centurion window and makes this the active scene. False: another scene took over.
fn publish_scene(run: &mut SceneRun, studio: &Value, restore_generation: Option<&str>) -> bool {
    let (missing, later) = window_only(studio);
    // Nothing failed and nothing else was left out: the window may still continue this scene's thermal control.
    let only_window = run.ok && !run.partial && !missing.is_empty();
    if !missing.is_empty() { run.record("Scene options", "skipped", format!("only the Centurion window applies: {}", missing.join(", "))); }
    if !later.is_empty() { run.line("Scene options (window)", Ok(format!("left to the Centurion window: {}", later.join(", ")))); }

    // As in the GUI (scenepolicy.h, blocksDeferredGpu): no GPU curve on top of limits that are not the scene's.
    if run.blocker.is_some() || run.limits_left_out {
        if let Some(n) = run.deferred_gpu.take() {
            let cause = run.blocker.clone().or_else(|| run.problems.first().cloned()).unwrap_or_default();
            run.record("GPU curve", "skipped", format!("'{n}' not applied: a prerequisite did not complete ({cause})"));
        }
    }
    let complete = run.ok && !run.partial;
    let mut detail = run.problems.join("\n");
    if run.deferred_gpu.is_some() {
        detail = if complete { "Scene applied; GPU curve pending.".into() } else { format!("{detail}\nGPU curve pending.") };
    }
    let (name, id) = (run.name, &run.id);
    // Publish the result and deferred GPU request together while this scene owns the state.
    let published = edit_scene_state(|st| {
        if st["scene_generation"].as_str() != Some(id.as_str()) { return false; }
        st["active"] = json!(name);
        st["partial"] = json!(!complete);
        st["partial_window_only"] = if only_window { json!(id) } else { Value::Null };
        st["external_pending"] = Value::Null;
        st["external_result"] = json!({"generation": id, "receipt": format!("{id}:apply"), "ok": complete,
                                      "detail": detail.chars().take(2048).collect::<String>()});
        st["gpu_pending"] = if run.deferred_gpu.is_some() { json!(id) } else { Value::Null };
        if restore_generation.is_some() { forget_game_scene(st); }
        true
    });
    if !published {
        run.steps.push(json!({"step":"Scene", "ok":false, "detail":"could not publish active scene"}));
        log!("centurion-gamemode: scene {name}: could not publish this scene as active");
    }
    published
}

/// 9. the GPU curve profile, GPU_DEFER after everything above. False: it could not be scheduled.
fn schedule_gpu_curve(run: &mut SceneRun) -> bool {
    let Some(n) = run.deferred_gpu.take() else { return true };
    let (name, id) = (run.name, &run.id);
    match defer_gpu_curve(&n, id) {
        Ok(()) => {
            let detail = format!("{n} · +{} s", GPU_DEFER.as_secs());
            run.steps.push(json!({"step":"GPU curve", "ok":true, "pending":true, "detail":detail}));
            log!("centurion-gamemode: scene {name}: GPU curve: {detail}");
            true
        }
        Err(error) => {
            run.steps.push(json!({"step":"GPU curve", "ok":false, "detail":error.chars().take(512).collect::<String>()}));
            log!("centurion-gamemode: scene {name}: ✗ GPU curve: {error}");
            edit_scene_state(|st| {
                if st["scene_generation"].as_str() != Some(id.as_str()) || st["gpu_pending"].as_str() != Some(id.as_str()) {
                    return false;
                }
                st["gpu_pending"] = Value::Null;
                st["partial"] = json!(true);
                st["partial_window_only"] = Value::Null;
                st["external_result"] = json!({"generation": id, "receipt": format!("{id}:gpu-schedule"),
                                              "ok": false, "detail": "Deferred GPU curve could not be scheduled"});
                true
            });
            false
        }
    }
}

/// How long after a scene its GPU curve profile is applied (centurion-gamemode and the GUI's
/// SceneEngine::GPU_DEFER_MS: keep them equal).
const GPU_DEFER: std::time::Duration = std::time::Duration::from_secs(20);
const GPU_DEFERRED: &str = "GPU-DEFERRED";
/// A sleeping GPU is not woken for its curve: looked at every 5 s for 5 minutes, as in the GUI's gpuDeferredFire().
const GPU_SLEEP_POLL: std::time::Duration = std::time::Duration::from_secs(5);
const GPU_SLEEP_POLLS: u32 = 60;

/// Hands the profile to a detached copy of this tool that applies it GPU_DEFER from now, so the
/// game is not held back. scene.json `gpu_pending` names the one deferred apply still wanted: every
/// later scene (here or in the GUI) replaces or clears it, and a copy whose token is gone does nothing.
fn defer_gpu_curve(name: &str, token: &str) -> Result<(), String> {
    let exe = std::env::current_exe().map_err(|e| format!("cannot locate centurion-gamemode: {e}"))?;
    let mut c = Command::new(exe);
    // No inherited stdio: a launcher reading the hook's output to EOF would otherwise wait for it.
    c.args([GPU_DEFERRED, name, token]).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    unsafe { c.pre_exec(|| { libc::setsid(); Ok(()) }); }
    match c.spawn() {
        // Reaped here while this process lives (WRAP waits for the whole game); after that by init.
        Ok(mut child) => { std::thread::spawn(move || { let _ = child.wait(); }); Ok(()) }
        Err(e) => Err(format!("cannot start the deferred apply: {e}")),
    }
}

fn claim_gpu_curve(token: &str) -> bool {
    edit_scene_state(|st| {
        if token.is_empty() || st["scene_generation"].as_str() != Some(token) || st["gpu_pending"].as_str() != Some(token) {
            return false;
        }
        st["gpu_pending"] = Value::Null;
        st["gpu_running"] = json!(token);
        true
    })
}

/// The detached half of defer_gpu_curve. One line per run in $XDG_STATE_HOME/centurion/gpu-deferred.log
/// (to line up with the kernel log), since nobody reads its stderr.
fn gpu_deferred(name: &str, token: &str) -> i32 {
    gpu_deferred_with(name, token, GPU_DEFER, GPU_SLEEP_POLL, nvidia_asleep)
}

fn gpu_deferred_with(name: &str, token: &str, delay: std::time::Duration, poll: std::time::Duration,
                     asleep: impl Fn() -> bool) -> i32 {
    let note = |m: &str| {
        let _ = std::fs::create_dir_all(state_dir());
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(state_dir().join("gpu-deferred.log")) {
            let _ = writeln!(f, "{} {name}: {m}", now_s());
        }
    };
    if !valid_name(name) { note("invalid profile name"); return 2; }
    let Some(tuning_guard) = tuning_allowed() else { return 1 };
    std::thread::sleep(delay);
    // Waiting for the GPU must not keep CO Search from starting.
    drop(tuning_guard);
    for _ in 0..GPU_SLEEP_POLLS {
        if !asleep() || read_scene_state()["gpu_pending"].as_str() != Some(token) { break; }
        std::thread::sleep(poll);
    }
    // Claim it under the state lock: a scene applied meanwhile replaced or cleared the token.
    let Some(_write_lock) = user_lock("scene-write.lock") else { return 1 };
    if !claim_gpu_curve(token) { note("dropped, the scene changed meanwhile"); return 0; }
    let tuning_guard = tuning_allowed();
    let slept = asleep();
    let (code, partial) = if slept {
        note("skipped (GPU remained asleep; no wake requested)");
        (0, true)
    } else if !nvidia_usable() {
        note(GPU_OFF);
        (0, true)
    } else if tuning_guard.is_none() {
        note("failed: CO Search owns the session");
        (1, true)
    } else {
        match apply_nvidia_named_wait(name, true) {
            Ok(()) => { note("applied"); (0, false) }
            Err(e) => { note(&format!("failed: {e}")); (1, true) }
        }
    };
    edit_scene_state(|st| {
        if st["scene_generation"].as_str() != Some(token) || st["gpu_running"].as_str() != Some(token) {
            return false;
        }
        st["gpu_running"] = Value::Null;
        if partial {
            // A GPU left asleep is no fault: the window's thermal control and rules go on (partialBlocksPolicy in the GUI).
            let blocked = st["partial"] == true && st["partial_window_only"].as_str() != Some(token);
            st["partial"] = json!(true);
            st["partial_window_only"] = if slept && !blocked { json!(token) } else { Value::Null };
            st["external_result"] = json!({"generation": token, "receipt": format!("{token}:gpu"),
                                          "ok": false, "detail": "Deferred GPU curve was not applied; see GPU deferred log"});
        } else if st["partial"] != true {
            st["external_result"] = json!({"generation": token, "receipt": format!("{token}:gpu"),
                                          "ok": true, "detail": "Deferred GPU curve applied."});
        }
        true
    });
    code
}

// ── undervolt ("GAMING" curve presets) ──────────────────────────────────────

/// Build the same saved-profile request as SceneEngine::applyCpuProfile.
fn ryzen_profile_request(p: &Value, name: &str, ccds: usize) -> Option<Value> {
    let ccds = ccds.max(1) as i64;
    let entries: Vec<Value> = p["cores"].as_array().into_iter().flatten()
        .filter(|c| c["disabled"] != true && c["coper"].is_i64() && c["ccx"].as_i64().unwrap_or(0) == 0)
        .filter_map(|c| {
            let ccd = c["ccd"].as_i64().unwrap_or(0);
            let core = if c.get("slot").is_some() { c["slot"].as_i64() } else { c["core"].as_i64() }?;
            (ccd < ccds && core >= 0).then(|| json!({"ccd": ccd, "ccx": 0, "core": core, "coper": c["coper"]}))
        })
        .collect();
    // The per-core batch resets every core first, so use the all-core value
    // only if there are no per-core offsets to apply.
    let threshold = centurion_helpers::smu::CO_EXTREME_THRESHOLD;
    let (op, mut params, extreme) = if entries.is_empty() {
        let value = p["coall"].as_i64()?;
        ("set_coall", json!({"value": value, "profile": name}), value < threshold)
    } else {
        let extreme = entries.iter().any(|entry| entry["coper"].as_i64().is_some_and(|v| v < threshold));
        ("set_coper_batch", json!({"entries": entries, "profile": name}), extreme)
    };
    // Match the GUI's approved payload. The helper checks the approval for this exact profile.
    if extreme { params["allow_extreme"] = json!(true); }
    Some(json!({"op": op, "scene": true, "params": params}))
}

// Filter only the request copy. A mixed profile still carries its fixed-mode
// limits when the same file is used after a power-mode change.
fn ryzen_advanced_targets(mode: &str, saved: &Value) -> Value {
    let mut target = saved.clone();
    if let Some(values) = target.as_object_mut() {
        values.retain(|key, _| calctx::advanced_key_allowed(mode, key));
    }
    target
}

fn apply_ryzen(path: &Path, requested: &str) -> Result<String, String> {
    let p = read_json(path).ok_or_else(|| format!("cannot read {}", path.display()))?;
    let name = path.file_stem().and_then(|n| n.to_str()).ok_or("invalid Ryzen profile name")?;
    let offsets = ryzen_profile_request(&p, name, tune::ccd_count());
    let advanced = p.get("advanced");
    if let Some(saved) = advanced {
        let values = saved.as_object().ok_or("Invalid advanced settings")?;
        if values.is_empty() || values.keys().any(|key| !calctx::advanced_key_known(key)) {
            return Err("Invalid advanced settings".into());
        }
    }
    if offsets.is_none() && advanced.is_none() {return Err("profile contains no offsets".into())}
    let helper = format!("{HELPER_DIR}/ryzen-co-helper");
    // Like the GUI scene step: an advanced failure must not hide that the offsets were written.
    let applied = if offsets.is_some() { "CPU offsets applied. " } else { "" };
    if let Some(request) = offsets {
        let v = pkexec_helper(&helper, &request)?;
        for r in v["results"].as_array().into_iter().flatten().filter(|r| r["ok"] != true) {
            log!("  CCD{}/S{}: {}", r["ccd"], r["core"], r["message"].as_str().unwrap_or("failed"));
        }
        if v["ok"] != true {
            return Err(v["error"].as_str().or(v["message"].as_str()).unwrap_or("failed").to_owned());
        }
    }
    if let Some(saved) = advanced {
        let mode = calctx::current_profile().unwrap_or_default();
        if !calctx::advanced_mode(requested,Some(&mode)) {
            return Err(format!("{applied}Advanced settings skipped: unknown or mismatched power mode"));
        }
        let target = ryzen_advanced_targets(&mode, saved);
        if target == json!({}) {
            return Ok(" (Custom: firmware manages the selected power and temperature limits)".into());
        }
        let filtered = &target != saved;
        let v = pkexec_helper_wait(&helper, &json!({"op":"advanced_preset","scene":true,
            "params":{"mode":mode,"target":target}}),true).map_err(|e| format!("{applied}{e}"))?;
        if v["ok"] != true {
            return Err(format!("{applied}{}", v["error"].as_str().unwrap_or("Advanced settings failed")));
        }
        return Ok(if filtered { " (advanced settings verified, firmware limits skipped in Custom)" }
                  else { " (advanced settings verified)" }.into());
    }
    Ok(String::new())
}

/// Intel undervolt profile (Intel Undervolt tab format) → intel-uv-helper.
/// `hold` (scenes): the helper also records the profile so centurion-intel-uv-daemon keeps *it* alive
/// instead of writing its own boot profile's limits over it at the next interval.
fn apply_intel(path: &Path, hold: bool) -> Result<(), String> {
    let p = read_json(path).ok_or_else(|| format!("cannot read {}", path.display()))?;
    let v = pkexec_helper(&format!("{HELPER_DIR}/intel-uv-helper"), &json!({"op": "apply", "profile": p, "hold": hold, "scene": true}))?;
    for r in v["results"].as_array().into_iter().flatten().filter(|r| r["ok"] != true) {
        log!("  {}: {}", r["what"].as_str().unwrap_or("?"), r["message"].as_str().unwrap_or("failed"));
    }
    if v["ok"] == true { Ok(()) } else { Err(v["error"].as_str().unwrap_or("some values failed").to_owned()) }
}

fn apply_nvidia() -> Result<(), String> { apply_nvidia_named(UNDERVOLT_PROFILE) }

fn apply_nvidia_named(name: &str) -> Result<(), String> {
    apply_nvidia_named_wait(name, false)
}

fn apply_nvidia_named_wait(name: &str, wait_for_exit: bool) -> Result<(), String> {
    let v = pkexec_helper_wait(&format!("{HELPER_DIR}/nvcurve-root-helper"),
        &json!({"op": "apply_named_profile", "name": name, "scene": true}), wait_for_exit)?;
    if v["ok"] == true { Ok(()) } else { Err(v["error"].as_str().unwrap_or("failed").to_owned()) }
}

/// Applies the "GAMING" curve presets enabled in tune.json: CPU first, then
/// GPU UNDERVOLT_GAP later. `forced` (the UNDERVOLT verb) ignores the switches.
fn undervolt(forced: bool) -> bool {
    let cfg = read_json(&config_dir().join("tune.json")).unwrap_or(Value::Null);
    let want_cpu = forced || cfg["undervolt_cpu"] == true;
    let want_gpu = forced || cfg["undervolt_gpu"] == true;
    let ryzen = ryzen_profiles_dir().join(format!("{UNDERVOLT_PROFILE}.json"));
    let nvidia = Path::new(NVCURVE_PROFILES).join(format!("{UNDERVOLT_PROFILE}.json"));

    let mut steps: Vec<(&str, Box<dyn Fn() -> Result<(), String>>)> = Vec::new();
    let intel = xdg_config().join(format!("centurion/intel-uv-profiles/{UNDERVOLT_PROFILE}.json"));
    if want_cpu && tune::cpu_vendor() == tune::Vendor::Intel {
        if intel.is_file() { let r = intel.clone(); steps.push(("CPU", Box::new(move || apply_intel(&r, false)))); }
        else { log!("centurion-gamemode: undervolt CPU skipped — no Intel undervolt profile \"{UNDERVOLT_PROFILE}\" ({})", intel.display()); }
    } else if want_cpu && tune::cpu_vendor() != tune::Vendor::Amd {
        log!("centurion-gamemode: undervolt CPU skipped — no CPU undervolt backend for this vendor");
    } else if want_cpu {
        if ryzen.is_file() { let r = ryzen.clone(); steps.push(("CPU", Box::new(move || apply_ryzen(&r, "").map(|note| { if !note.is_empty() { log!("CPU{note}"); } })))); }
        else { log!("centurion-gamemode: undervolt CPU skipped — no Ryzen profile \"{UNDERVOLT_PROFILE}\" ({})", ryzen.display()); }
    }
    if want_gpu && !nvidia_usable() {
        log!("centurion-gamemode: undervolt GPU {GPU_OFF}");
    } else if want_gpu {
        if nvidia.is_file() { steps.push(("GPU", Box::new(apply_nvidia))); }
        else { log!("centurion-gamemode: undervolt GPU skipped — no NVIDIA profile \"{UNDERVOLT_PROFILE}\" ({})", nvidia.display()); }
    }
    let mut all_ok = true;
    for (i, (what, step)) in steps.iter().enumerate() {
        if i > 0 { std::thread::sleep(UNDERVOLT_GAP); }
        match step() {
            Ok(()) => log!("centurion-gamemode: undervolt {what}: \"{UNDERVOLT_PROFILE}\" applied"),
            Err(e) => { all_ok = false; log!("centurion-gamemode: undervolt {what} failed: {e}"); }
        }
    }
    all_ok && (!forced || !steps.is_empty())
}

// ── CCD park in game mode ─────────────────────────────────────────────────
// A hot-unplugged CCD leaves a hole in the CPU numbers (9955HX3D with CCD1
// parked: online 0-7,16-23). Wine takes the online *count* as its CPU count
// and maps logical CPU i to host CPU i (system affinity mask 0-15), while its
// processor info lists 0-7,16-23: every per-core thread pin of a game hits
// an offline or out-of-mask CPU, and games that check it do not start.
// nvidia-powerd dies on the missing CPUs too. Game mode therefore empties the
// CCD instead of taking it offline: the game is pinned to the other CCD(s),
// IRQs and unbound kernel work are moved onto the parked one. The
// Optimizations tab's manual Apply still hot-unplugs.

/// Turns a game preset's `cpu.ccd_park` into the soft form; returns the role.
/// A CCD that is already offline (parked by hand) is left as it is.
fn soft_park(preset: &mut Value) -> Option<String> {
    tune::soft_park_values(preset["values"].as_object_mut()?)
}

/// Proton's WINE_CPU_TOPOLOGY for this process's CPU set: logical CPU i ->
/// host CPU, SMT siblings as adjacent pairs ("Ns:a,b,…"). None when Wine's
/// own view (host 0..online-1) is already right. Proton rejects host ids
/// >= the online count, so above a hole only the ids below it are mapped.
fn wine_topology() -> Option<String> {
    let n = unsafe { libc::sysconf(libc::_SC_NPROCESSORS_ONLN) };
    if n < 1 { return None; }
    let n = n as usize;
    let mut usable = Vec::new();
    unsafe {
        let mut set: libc::cpu_set_t = std::mem::zeroed();
        if libc::sched_getaffinity(0, std::mem::size_of::<libc::cpu_set_t>(), &mut set) != 0 { return None; }
        for c in 0..n { if libc::CPU_ISSET(c, &set) { usable.push(c); } }
    }
    if usable.is_empty() || usable.len() == n { return None; }
    let siblings = |c: usize| std::fs::read_to_string(format!("/sys/devices/system/cpu/cpu{c}/topology/thread_siblings_list"))
        .map(|s| tune::cpu_list(s.trim())).unwrap_or_default();
    let mut order: Vec<usize> = Vec::new();
    let mut pairs = true;
    for &c in &usable {
        if order.contains(&c) { continue; }
        let s: Vec<usize> = siblings(c).into_iter().filter(|x| usable.contains(x)).collect();
        if s.len() != 2 { pairs = false; break; }
        order.extend(s);
    }
    let list = |v: &[usize]| v.iter().map(usize::to_string).collect::<Vec<_>>().join(",");
    Some(if pairs { format!("{}s:{}", order.len() / 2, list(&order)) } else { format!("{}:{}", usable.len(), list(&usable)) })
}

// ── launch boost ──────────────────────────────────────────────────────────

fn set_affinity(cpus: &[usize]) -> std::io::Result<()> {
    unsafe {
        let mut set: libc::cpu_set_t = std::mem::zeroed();
        for &c in cpus { if c < libc::CPU_SETSIZE as usize { libc::CPU_SET(c, &mut set); } }
        if libc::sched_setaffinity(0, std::mem::size_of::<libc::cpu_set_t>(), &set) != 0 {
            return Err(std::io::Error::last_os_error());
        }
    }
    Ok(())
}

/// Applies the preset's `run` block to this process; the game inherits it.
/// `parked`: soft-parked CCD role, the game is kept off it when the preset
/// pins nothing itself.
/// Adaptive X3D launch placement: follow the explicit preset's X3D mode, or the
/// live kernel hint. Prefer the V-Cache CCD when no reliable hint is available.
/// This is a per-game launch decision, not an unvalidated real-time thread migrator.
fn adaptive_ccd_role(preset: &Value) -> &'static str {
    let from_preset = preset["values"]["cpu.x3d_mode"].as_str();
    let live = tune::x3d_mode_path().and_then(|p| std::fs::read_to_string(p).ok());
    let pref = from_preset.or_else(|| live.as_deref().map(str::trim));
    if pref == Some("frequency") { "frequency" } else { "cache" }
}

fn prepare_run(preset: &Value, parked: Option<&str>) {
    let run = &preset["run"];
    let nice = run["nice"].as_i64().unwrap_or(0);
    if (-20..=-1).contains(&nice) {
        match pkexec(&json!({"op": "boost", "nice": nice, "autogroup": run["autogroup"].as_bool().unwrap_or(true)})) {
            Ok(v) if v["ok"] == true => {}
            Ok(v) => log!("centurion-gamemode: nice boost failed: {}", v["error"].as_str().unwrap_or("?")),
            Err(e) => log!("centurion-gamemode: nice boost failed: {e}"),
        }
    }
    // Soft park: the game gets the other CCD(s) to itself through a cgroup
    // partition (everything else is moved off them); pinning below stays as
    // the fallback when the partition is not available.
    // CPU share: the same game cgroup with a cpu.weight against the rest of the system (default 100).
    let weight = run["cpu_weight"].as_u64().filter(|w| (1..=10_000).contains(w));
    let uclamp_min = run["uclamp_min"].as_u64().filter(|n| *n <= 1024);
    let uclamp_max = run["uclamp_max"].as_u64().filter(|n| *n <= 1024);
    // Presets written by older GUI versions could have inverted bounds.
    let uclamp_min = match (uclamp_min, uclamp_max) {
        (Some(min), Some(max)) if min > max => {
            log!("centurion-gamemode: game uclamp minimum exceeds maximum; using the maximum as both bounds");
            Some(max)
        }
        (min, _) => min,
    };
    let memory_low_mb = run["memory_low_mb"].as_u64().filter(|n| *n <= 65536);
    // Share of the L3 cache kept for the game (resctrl); everything else gets the remainder while it runs.
    let l3_reserve = run["l3_reserve_pct"].as_u64().filter(|n| (10..=90).contains(n));
    if parked.is_some() || weight.is_some() || uclamp_min.is_some() || uclamp_max.is_some() || memory_low_mb.is_some() || l3_reserve.is_some() {
        match pkexec(&json!({"op": "isolate_join", "park": parked, "weight": weight,
            "uclamp_min": uclamp_min, "uclamp_max": uclamp_max, "memory_low_mb": memory_low_mb, "l3_reserve_pct": l3_reserve})) {
            Ok(v) if v["ok"] == true => {
                if let Some(p) = l3_reserve {
                    match v["l3_error"].as_str() {
                        Some(e) => log!("centurion-gamemode: L3 cache reservation not used: {e}"),
                        None => log!("centurion-gamemode: game keeps {p} % of the L3 cache (the rest of the system gets the remainder)"),
                    }
                }
                if parked.is_some() { log!("centurion-gamemode: game CPU partition {} (rest of the system moved off it)", v["cpus"].as_str().unwrap_or("?")); }
                if let Some(w) = weight { log!("centurion-gamemode: game cgroup cpu.weight {w} (rest of the system: 100)"); }
            }
            Ok(v) => log!("centurion-gamemode: game cgroup not used: {}", v["error"].as_str().unwrap_or("?")),
            Err(e) => log!("centurion-gamemode: game cgroup not used: {e}"),
        }
    }
    let requested = run["affinity"].as_str().unwrap_or("none");
    let role = if requested == "adaptive" {
        let chosen = adaptive_ccd_role(preset);
        if parked == Some(chosen) { if chosen == "cache" { "frequency" } else { "cache" } } else { chosen }
    } else { requested };
    if requested == "adaptive" { log!("centurion-gamemode: adaptive X3D selected {role} CCD from the X3D policy"); }
    if role != "none" {
        match tune::resolve_ccd(&tune::ccx_groups(), role) {
            Some(g) => match set_affinity(&g.cpus) {
                Ok(()) if role == "pcore" || role == "ecore" =>
                    log!("centurion-gamemode: pinned to {} ({})", if role == "pcore" { "P-cores" } else { "E-cores" }, tune::fmt_cpu_list(&g.cpus)),
                Ok(()) => log!("centurion-gamemode: pinned to CCD{} ({}, {} MiB L3)", g.index, tune::fmt_cpu_list(&g.cpus), g.l3_kib / 1024),
                Err(e) => log!("centurion-gamemode: sched_setaffinity: {e}"),
            },
            None => log!("centurion-gamemode: affinity '{role}' does not apply to this CPU, skipped"),
        }
    } else if let Some(pr) = parked {
        let groups = tune::ccx_groups();
        if let Some(pg) = tune::resolve_ccd(&groups, pr) {
            let rest: Vec<usize> = groups.iter().flat_map(|g| g.cpus.iter().copied()).filter(|c| !pg.cpus.contains(c)).collect();
            match set_affinity(&rest) {
                Ok(()) => log!("centurion-gamemode: pinned off the parked CCD ({})", tune::fmt_cpu_list(&rest)),
                Err(e) => log!("centurion-gamemode: sched_setaffinity: {e}"),
            }
        }
    }
    // Timer slack of the game's process tree (inherited over fork and exec). The default of 50 µs lets
    // the kernel deliver every sleep and wait time-out of a normal thread that much late; 1 ns = on time.
    if let Some(ns) = run["timerslack_ns"].as_u64().filter(|n| (1..=50_000).contains(n)) {
        if unsafe { libc::prctl(libc::PR_SET_TIMERSLACK, ns as libc::c_ulong) } == 0 { log!("centurion-gamemode: timer slack {ns} ns"); }
        else { log!("centurion-gamemode: timer slack: {}", std::io::Error::last_os_error()); }
    }
    // EEVDF slice request for the game's threads (inherited over clone, fork and exec, like the timer slack).
    if let Some(us) = run["slice_us"].as_u64().filter(|n| (100..=100_000).contains(n)) {
        if !tune::slice_supported() { log!("centurion-gamemode: slice {us} µs skipped (needs EEVDF on 6.12+, not sched_ext / Project C)"); }
        else if let Err(e) = tune::set_thread_slice_us(us) { log!("centurion-gamemode: slice: {e}"); }
        else { log!("centurion-gamemode: slice {us} µs"); }
    }
    // zram: every stored page is marked idle now; the POST that ends game mode recompresses the ones the
    // game session never touched (cold pages) with the secondary algorithm, bounded per device.
    if run["zram_recompress"] == true {
        match pkexec(&json!({"op": "zram", "action": "mark_idle"})) {
            Ok(v) if v["ok"] == true => { update_scene_state(|st| st["zram_marked"] = json!(true)); log!("centurion-gamemode: zram pages marked idle"); }
            Ok(v) => log!("centurion-gamemode: zram recompression skipped: {}", v["error"].as_str().unwrap_or("?")),
            Err(e) => log!("centurion-gamemode: zram recompression skipped: {e}"),
        }
    }
    // Wine/Proton must see exactly the CPUs the game may use (see soft_park).
    if std::env::var_os("WINE_CPU_TOPOLOGY").is_none() {
        if let Some(t) = wine_topology() {
            std::env::set_var("WINE_CPU_TOPOLOGY", &t);
            log!("centurion-gamemode: WINE_CPU_TOPOLOGY={t}");
        }
    }
}

/// [preset] [--] cmd… ; a first word that is not a saved preset is the command.
fn split_cmd(args: &[String]) -> (Option<String>, Vec<String>) {
    let mut i = 0;
    let mut name = None;
    if let Some(a) = args.first() {
        if a != "--" && preset_exists(a) { name = Some(a.clone()); i = 1; }
    }
    if args.get(i).map(String::as_str) == Some("--") { i += 1; }
    (name, args[i..].to_vec())
}

/// Port of QProcess::splitCommand: whitespace separates, double quotes group,
/// and three consecutive quotes give one literal quote. The GUI starts scene
/// commands with the Qt function, so both must split identically.
fn split_command(cmd: &str) -> Vec<String> {
    let (mut args, mut tmp) = (Vec::new(), String::new());
    let (mut quotes, mut in_quote) = (0, false);
    for c in cmd.chars() {
        if c == '"' {
            quotes += 1;
            if quotes == 3 { quotes = 0; tmp.push(c); }
            continue;
        }
        if quotes > 0 {
            if quotes == 1 { in_quote = !in_quote; }
            quotes = 0;
        }
        if !in_quote && c.is_whitespace() {
            if !tmp.is_empty() { args.push(std::mem::take(&mut tmp)); }
        } else {
            tmp.push(c);
        }
    }
    if !tmp.is_empty() { args.push(tmp); }
    args
}

fn run_scene_command(cmd: &str, authorize: impl FnOnce(&Value) -> Result<Value, String>,
                     superseded: impl FnOnce() -> bool) -> Result<String, String> {
    let argv = split_command(cmd);
    let program = argv.first().ok_or("empty command")?;
    let reply = authorize(&json!({"op": "scene_command", "command": cmd, "scene": true}))?;
    if reply["ok"] != true {
        return Err(reply["error"].as_str().unwrap_or("command not approved").to_owned());
    }
    if superseded() { return Err("scene changed during command approval".into()); }
    let mut child = Command::new(program);
    child.args(&argv[1..]).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    unsafe { child.pre_exec(|| { libc::setsid(); Ok(()) }); }
    let mut child = child.spawn().map_err(|e| e.to_string())?;
    std::thread::spawn(move || { let _ = child.wait(); });
    Ok(program.clone())
}

const WRAP_SIGNALS: [i32; 3] = [libc::SIGINT, libc::SIGTERM, libc::SIGHUP];
static WRAP_PENDING: AtomicI32 = AtomicI32::new(0);

extern "C" fn request_stop(sig: libc::c_int) {
    WRAP_PENDING.fetch_or(1 << sig, Ordering::SeqCst);
}

fn spawn_game(cmd: &[String]) -> std::io::Result<std::process::Child> {
    let mut command = Command::new(&cmd[0]);
    command.args(&cmd[1..]);
    // The fork snapshot also catches cancellation between the parent's check and fork.
    unsafe {
        command.pre_exec(|| {
            if WRAP_PENDING.load(Ordering::SeqCst) != 0 {
                return Err(std::io::Error::from_raw_os_error(libc::ECANCELED));
            }
            Ok(())
        });
    }
    command.spawn()
}

fn wait_for_game(mut child: std::process::Child) -> i32 {
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
    let pid = child.id() as i32;
    let raw = unsafe { libc::syscall(libc::SYS_pidfd_open, pid, 0) };
    let fd = (raw >= 0).then(|| unsafe { OwnedFd::from_raw_fd(raw as i32) });
    // Blocked except inside ppoll(): a signal between the check below and the wait is not missed.
    let mut blocked: libc::sigset_t = unsafe { std::mem::zeroed() };
    let mut before: libc::sigset_t = unsafe { std::mem::zeroed() };
    unsafe {
        libc::sigemptyset(&mut blocked);
        for sig in WRAP_SIGNALS { libc::sigaddset(&mut blocked, sig); }
        libc::pthread_sigmask(libc::SIG_BLOCK, &blocked, &mut before);
    }
    let code = loop {
        let pending = WRAP_PENDING.swap(0, Ordering::SeqCst);
        for sig in WRAP_SIGNALS {
            if pending & (1 << sig) == 0 { continue; }
            if let Some(fd) = &fd {
                unsafe { libc::syscall(libc::SYS_pidfd_send_signal, fd.as_raw_fd(), sig, std::ptr::null::<libc::siginfo_t>(), 0); }
            } else {
                // This thread alone reaps the child, and returns immediately after reaping.
                unsafe { libc::kill(pid, sig); }
            }
        }
        match child.try_wait() {
            Ok(Some(st)) => break st.code().unwrap_or(1),
            Ok(None) => {
                // The game's end or a signal wakes this at once. The time limit covers a signal that another
                // thread of this process received; without a pidfd it is the old polling interval.
                let mut wait = libc::pollfd { fd: fd.as_ref().map_or(-1, |fd| fd.as_raw_fd()), events: libc::POLLIN, revents: 0 };
                let limit = if fd.is_some() { libc::timespec { tv_sec: 2, tv_nsec: 0 } } else { libc::timespec { tv_sec: 0, tv_nsec: 100_000_000 } };
                unsafe { libc::ppoll(&mut wait, 1, &limit, &before); }
            }
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(_) => break 1,
        }
    };
    unsafe { libc::pthread_sigmask(libc::SIG_SETMASK, &before, std::ptr::null_mut()); }
    code
}

fn wrap(args: &[String]) -> i32 {
    // Marks the game as already handled by a hook: the GUI's Heroic / Bottles watcher leaves it alone.
    std::env::set_var("CENTURION_WRAPPED", "1");
    ntsync_env();
    OWNER.store(std::process::id() as i32, Ordering::SeqCst);
    let (name, cmd) = split_cmd(args);
    if cmd.is_empty() { log!("centurion-gamemode WRAP: no command"); return 2; }
    let Some(tuning_guard) = tuning_allowed() else { return exec_game(&cmd) };
    let cfg = read_json(&config_dir().join("tune.json")).unwrap_or(Value::Null);
    frame_log_env(&cfg, &cmd);
    let (pname, mut preset) = if scene_only(&cfg, name.as_deref()) {
        (None, Value::Null)
    } else {
        match load_preset(name.as_deref()) {
            Ok((n, p)) => (Some(n), p),
            Err(e) => {
                // Like RUN: a missing or unapproved preset never blocks the launch.
                if let Some(scene) = cfg["game_scene"].as_str().filter(|n| valid_name(n)) {
                    game_event(scene, "PRE", false, json!({"detail": e.chars().take(1024).collect::<String>()}));
                }
                log!("centurion-gamemode: {e} — starting without tuning");
                return exec_game(&cmd);
            }
        }
    };
    for sig in WRAP_SIGNALS {
        if unsafe { libc::signal(sig, request_stop as *const () as libc::sighandler_t) } == libc::SIG_ERR {
            return 1;
        }
    }
    let parked = soft_park(&mut preset);
    // POST may still be necessary for a partial apply or a timed-out helper.
    // Neither case authorizes extra launch tuning.
    let (entered, status) = game_start(pname.as_deref(), &game_name(Some(&cmd)));
    let boost = launch_boost((entered, status), pname.is_some(), &read_scene_state());
    if boost { prepare_run(&preset, parked.as_deref()); }
    let pending = WRAP_PENDING.load(Ordering::SeqCst);
    let spawned = if pending == 0 { Some(spawn_game(&cmd)) } else { None };
    drop(tuning_guard);
    if boost && preset["run"]["slice_us"].as_u64().is_some() { let _ = tune::set_thread_slice_us(0); }
    let code = match spawned {
        None => 128 + pending.trailing_zeros() as i32,
        Some(Ok(child)) => wait_for_game(child),
        Some(Err(e)) if e.raw_os_error() == Some(libc::ECANCELED) =>
            128 + WRAP_PENDING.load(Ordering::SeqCst).trailing_zeros() as i32,
        Some(Err(e)) => { log!("centurion-gamemode: {}: {e}", cmd[0]); 127 }
    };
    if entered {
        if let Some(_tuning_guard) = tuning_allowed() {
            if let Err(e) = post() { log!("centurion-gamemode: {e}"); }
        }
    }
    code
}

/// Lutris runs the pre-launch script (PRE) and the command prefix (RUN) in
/// parallel unless "Wait for pre-launch script completion" is set. RUN must
/// not start the game while PRE is still working: the game scene / "GAMING"
/// undervolt (CPU CO, then the NVIDIA curve reset + write + read-back) would
/// otherwise run while the game is bringing the dGPU up, and a preset that
/// hot-plugs CPUs (SMT off, CCD park) must finish before RUN reads the CCD
/// topology. PRE holds gamemode-start.lock for its whole start sequence, so
/// RUN waits until that lock is free and game mode is active.
fn start_lock_held() -> bool {
    use std::os::unix::io::AsRawFd;
    let Ok(f) = std::fs::OpenOptions::new().write(true).open(runtime_dir().join("gamemode-start.lock")) else { return false };
    
    (unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0)  // our own lock (if taken) is released when `f` drops
}

fn wait_for_start(preset: &Value) {
    let t0 = std::time::Instant::now();
    let hotplug = tune::HOTPLUG_KEYS.iter().any(|k| !preset["values"][*k].is_null());
    let smt_off = preset["values"]["cpu.smt"] == "off";
    let mut active_since: Option<std::time::Instant> = None;
    loop {
        let held = start_lock_held();
        // tune-helper's world-readable state file: no helper process (full sysfs describe) every 200 ms while the game starts.
        let active = !held && read_json(Path::new("/run/centurion/tune/state.json"))
            .is_some_and(|st| st["source"] == "game" && centurion_helpers::live_game_sessions(&st) > 0);
        let smt = !smt_off || read_json_str("/sys/devices/system/cpu/smt/active").as_deref() == Some("0");
        if active && smt { break; }
        if active {
            if active_since.get_or_insert_with(std::time::Instant::now).elapsed() >= SMT_WAIT {
                log!("centurion-gamemode RUN: the preset asks for SMT off but SMT is still active — starting with the current topology");
                break;
            }
        } else {
            active_since = None;
        }
        let waited = t0.elapsed();
        // No PRE hook at all: nothing will ever take the lock.
        if !held && !active && waited >= START_DETECT {
            if hotplug { log!("centurion-gamemode RUN: game mode not applied (is PRE set, and did it succeed?) — pinning with the current topology"); }
            return;
        }
        if waited >= START_WAIT {
            log!("centurion-gamemode RUN: PRE still busy after {} s — starting the game anyway", START_WAIT.as_secs());
            return;
        }
        std::thread::sleep(std::time::Duration::from_millis(200));
    }
    // CPU offlining finishes before tune-helper returns, but give cacheinfo a beat to settle.
    if hotplug { std::thread::sleep(std::time::Duration::from_millis(200)); }
}

fn read_json_str(p: &str) -> Option<String> { std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned()) }


/// tune.json "ntsync": Proton builds that support NTSYNC but use it only when asked (GE-Proton 10:
/// PROTON_USE_NTSYNC=1) get the variable, when /dev/ntsync is usable by this user and the launch options did
/// not set it already. Wine 11 uses /dev/ntsync on its own and ignores the variable.
fn ntsync_env() {
    if !read_json(&config_dir().join("tune.json")).is_some_and(|c| c["ntsync"] == true) { return; }
    if std::env::var_os("PROTON_USE_NTSYNC").is_some() { return; }
    // SAFETY: a NUL-terminated literal.
    if unsafe { libc::access(b"/dev/ntsync\0".as_ptr() as *const libc::c_char, libc::R_OK | libc::W_OK) } == 0 {
        std::env::set_var("PROTON_USE_NTSYNC", "1");
    } else {
        log!("centurion-gamemode: NTSYNC is on, but /dev/ntsync is missing or not read / write for this user — starting without it");
    }
}

/// Frame-time logs kept in the recording folder (a launch writes at most ten minutes, some megabytes).
const KEEP_LOGS: usize = 40;

/// MANGOHUD_CONFIG that logs every frame into `dir`: ten minutes from 30 s after the start, past the
/// loading screens. The user's own settings stay: their variable is extended, else their config file is
/// read first (`read_cfg` has to come first), and a HUD they did not ask for stays hidden. None when they
/// already record on their own terms, or `dir` cannot be written in this comma-separated format.
fn log_config(user: Option<&str>, hud: bool, dir: &str) -> Option<String> {
    let has = |key: &str| user.is_some_and(|u| u.split(',').any(|p| p.split('=').next().is_some_and(|k| k.trim() == key)));
    if has("autostart_log") || has("output_folder") || dir.contains(',') { return None; }
    let base = match user.filter(|u| !u.trim().is_empty()) {
        Some(u) => format!("{u}{}", if hud || has("no_display") { "" } else { ",no_display" }),
        None => format!("read_cfg{}", if hud { "" } else { ",no_display" }),
    };
    Some(format!("{base},autostart_log=30,log_duration=600,log_interval=0,output_folder={dir}"))
}

/// tune.json "field_log": MangoHud records the frame times of A/B launches, so both sides are measured
/// without a key press. A Vulkan game loads its layer from MANGOHUD=1 alone; an OpenGL game only through
/// the `mangohud` wrapper in the launch options.
fn frame_log_env(cfg: &Value, cmd: &[String]) {
    if cfg["field_log"] != true || !ab_on(cfg, &game_name(Some(cmd))) { return; }
    if !std::env::var_os("PATH").is_some_and(|p| std::env::split_paths(&p).any(|d| d.join("mangohud").is_file())) {
        log!("centurion-gamemode: frame-time recording is on, but MangoHud is not installed");
        return;
    }
    let dir = state_dir().join("frametimes");
    let hud = std::env::var("MANGOHUD").is_ok_and(|v| v == "1") || cmd.iter().any(|a| Path::new(a).file_name().is_some_and(|f| f == "mangohud"));
    let Some(config) = log_config(std::env::var("MANGOHUD_CONFIG").ok().as_deref(), hud, &dir.to_string_lossy()) else {
        log!("centurion-gamemode: MANGOHUD_CONFIG already sets a log: frame times are left to it");
        return;
    };
    if let Err(e) = std::fs::create_dir_all(&dir) { log!("centurion-gamemode: {}: {e}", dir.display()); return; }
    let mut logs: Vec<_> = std::fs::read_dir(&dir).into_iter().flatten().flatten().filter(|e| e.path().extension().is_some_and(|x| x == "csv"))
        .filter_map(|e| Some((e.metadata().ok()?.modified().ok()?, e.path()))).collect();
    logs.sort();
    for (_, old) in logs.iter().rev().skip(KEEP_LOGS) { let _ = std::fs::remove_file(old); }
    std::env::set_var("MANGOHUD_CONFIG", config);
    std::env::set_var("MANGOHUD", "1");
}

fn run_exec(args: &[String]) -> i32 {
    // Marks the game as already handled by a hook: the GUI's Heroic / Bottles watcher leaves it alone.
    std::env::set_var("CENTURION_WRAPPED", "1");
    ntsync_env();
    let (name, cmd) = split_cmd(args);
    if cmd.is_empty() { log!("centurion-gamemode RUN: no command"); return 2; }
    let Some(_tuning_guard) = tuning_allowed() else { return exec_game(&cmd) };
    let cfg = read_json(&config_dir().join("tune.json")).unwrap_or(Value::Null);
    frame_log_env(&cfg, &cmd);
    if scene_only(&cfg, name.as_deref()) {
        wait_for_start(&Value::Null);
        return exec_game(&cmd);
    }
    match load_preset(name.as_deref()) {
        Ok((_, mut p)) => {
            let parked = soft_park(&mut p);
            wait_for_start(&p);
            // PRE recorded its launcher as the A launch's owner; RUN finds the same one above itself.
            if !ab_launch_of(&read_scene_state(), launcher_pid()) { prepare_run(&p, parked.as_deref()) }
        }
        Err(e) => log!("centurion-gamemode: {e} — starting without boost"),
    }
    exec_game(&cmd)
}

fn exec_game(cmd: &[String]) -> i32 {
    let err = Command::new(&cmd[0]).args(&cmd[1..]).exec();
    log!("centurion-gamemode: {}: {err}", cmd[0]);
    127
}

fn status() -> i32 {
    let out = Command::new(helper()).stdin(Stdio::piped()).stdout(Stdio::piped()).spawn()
        .and_then(|mut c| { c.stdin.take().unwrap().write_all(br#"{"op":"describe"}"#)?; c.wait_with_output() });
    let Some(v) = out.ok().and_then(|o| serde_json::from_slice::<Value>(&o.stdout).ok()) else {
        log!("centurion-gamemode: cannot run {}", helper());
        return 1;
    };
    let st = &v["state"];
    println!("tuning   : {} (source {}, preset {}, {} game(s), {} file(s) saved)",
        if st["active"] == true { "ACTIVE" } else { "off" }, st["source"].as_str().unwrap_or("-"),
        st["preset"].as_str().unwrap_or("-"), st["refcount"], st["saved_files"]);
    println!("default  : {}", default_preset().unwrap_or_else(|| "-".into()));
    let iso = &v["isolation"];
    if iso["active"] == true {
        println!("partition: {} ({}, {} process(es))", iso["cpus"].as_str().unwrap_or(""), iso["partition"].as_str().unwrap_or(""), iso["procs"]);
    }
    if let Some(b) = v["boot"].as_object() { println!("at boot  : {}", b.get("preset").and_then(Value::as_str).unwrap_or("(unnamed)")); }
    for c in v["topology"]["ccds"].as_array().into_iter().flatten() {
        println!("CCD{}     : cpus {}  L3 {} MB  max {} MHz", c["index"], c["cpus"].as_str().unwrap_or(""),
            c["l3_kib"].as_u64().unwrap_or(0) / 1024, c["max_khz"].as_u64().unwrap_or(0) / 1000);
    }
    let mut group = "";
    for t in v["tunables"].as_array().into_iter().flatten() {
        let g = t["group"].as_str().unwrap_or("");
        if g != group { println!("\n[{g}]"); group = g; }
        let cur = t["current"].as_str().unwrap_or(if t["available"] == true { "(root only)" } else { "n/a" });
        println!("  {:<30} {}", t["key"].as_str().unwrap_or(""), cur);
    }
    0
}

/// APPROVE [preset…]: stores the values of user presets (all of them by default) in the root-owned store the
/// helper applies from. Needs the tune-helper authorization. Migrates presets saved before the store existed.
fn approve(names: &[String]) -> i32 {
    let all: Vec<String> = if names.is_empty() {
        std::fs::read_dir(presets_dir()).into_iter().flatten().flatten()
            .filter_map(|e| e.file_name().to_str().and_then(|s| s.strip_suffix(".json")).map(str::to_owned)).collect()
    } else { names.to_vec() };
    let mut presets = serde_json::Map::new();
    let mut targets = serde_json::Map::new();
    for n in all.into_iter().filter(|n| valid_name(n)) {
        if let Some(v) = read_json(&presets_dir().join(format!("{n}.json"))) {
            if v["values"].is_object() {
                targets.insert(n.clone(), v["storage_targets"].clone());
                presets.insert(n, v["values"].clone());
            }
        }
    }
    if presets.is_empty() { log!("centurion-gamemode APPROVE: no preset to approve"); return 1; }
    let n = presets.len();
    match pkexec_helper(&format!("{HELPER_DIR}/tune-helper"), &json!({"op": "preset_save", "presets": presets, "preset_storage_targets": targets})) {
        Ok(v) => { let ok = report("APPROVE", &v); if ok { log!("centurion-gamemode APPROVE: {n} preset(s) approved"); } (!ok) as i32 }
        Err(e) => { log!("centurion-gamemode: {e}"); 1 }
    }
}

// ── headless automatic scenes (AUTO) ────────────────────────────────────────
//
// Only a debounced power-source CHANGE seen by this process can switch a scene: start-up, login and
// resume stay the GUI's job. Every privileged write still goes through the same helpers, so root
// applies approved values only (no unlocked window here). The switch is generation-checked against
// scene.json; a scene changed by anyone else in between makes it a no-op.

#[derive(Debug, Default)]
struct AutoInputs {
    gui_running: Option<bool>,   // None: presence could not be determined
    auto_enabled: bool,
    paused: bool,
    boot_guard: bool,
    login_guard: bool,
    game: bool,
    active: Option<String>,
    target: Option<String>,
}

#[derive(Debug, PartialEq)]
enum AutoAction { Skip(&'static str), Apply(String) }

fn auto_decide(i: &AutoInputs) -> AutoAction {
    use AutoAction::Skip;
    match i.gui_running {
        Some(false) => {}
        Some(true) => return Skip("the Centurion GUI is running and owns automatic switching"),
        None => return Skip("cannot tell whether the GUI is running"),
    }
    if !i.auto_enabled { return Skip("automatic switching is off"); }
    if i.paused { return Skip("scenes are paused"); }
    if i.boot_guard { return Skip("boot guard tripped"); }
    if i.login_guard { return Skip("login guard tripped"); }
    if i.game { return Skip("a game session owns the scene"); }
    let Some(t) = i.target.as_deref().filter(|t| valid_name(t)) else { return Skip("no scene set for this power source") };
    if i.active.as_deref() == Some(t) { return Skip("already active"); }
    AutoAction::Apply(t.to_owned())
}

fn boot_guard_tripped(v: &Value, boot_id: &str) -> bool {
    v["tripped"] == true || (v["state"] == "armed" && v["boot_id"].as_str() != Some(boot_id))
}

fn gui_running() -> Option<bool> {
    let out = Command::new("dbus-send").args(["--session", "--print-reply", "--dest=org.freedesktop.DBus",
        "/org/freedesktop/DBus", "org.freedesktop.DBus.NameHasOwner", "string:com.centurion.Centurion"])
        .stdin(Stdio::null()).stderr(Stdio::null()).output().ok()?;
    if !out.status.success() { return None; }
    let text = String::from_utf8_lossy(&out.stdout);
    if text.contains("boolean true") { Some(true) } else if text.contains("boolean false") { Some(false) } else { None }
}

fn auto_inputs(on_ac: bool, st: &Value) -> AutoInputs {
    let cfg = read_json(&config_dir().join("scenes.json")).unwrap_or(Value::Null);
    let boot_id = std::fs::read_to_string("/proc/sys/kernel/random/boot_id").unwrap_or_default();
    AutoInputs {
        gui_running: gui_running(),
        auto_enabled: cfg["auto"] == true,
        paused: cfg["paused"] == true,
        boot_guard: read_json(Path::new("/var/lib/centurion/boot-guard.json")).is_some_and(|v| boot_guard_tripped(&v, boot_id.trim())),
        login_guard: read_json(&state_dir().join("login-guard.json")).is_some_and(|v| v["tripped"] == true),
        game: game_refcount() > 0 || !st["game_scene"].is_null() || start_lock_held(),
        active: st["active"].as_str().map(str::to_owned),
        target: cfg[if on_ac { "on_ac" } else { "on_battery" }].as_str().map(str::to_owned),
    }
}

fn auto_loop() -> i32 {
    use std::os::unix::io::AsRawFd;
    let dir = runtime_dir();
    let Some(lock) = std::fs::create_dir_all(&dir).ok()
        .and_then(|_| std::fs::OpenOptions::new().create(true).write(true).truncate(false).open(dir.join("auto.lock")).ok()) else {
        log!("centurion-gamemode AUTO: cannot open the instance lock"); return 1;
    };
    if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        log!("centurion-gamemode AUTO: already running"); return 1;
    }
    let mut source = centurion_helpers::power::Source::new(true);
    let mut seen = source.ac();
    log!("centurion-gamemode AUTO: watching the power source (now {})", if seen { "AC" } else { "battery" });
    loop {
        let wait = source.pending().unwrap_or(std::time::Duration::from_secs(2)).max(std::time::Duration::from_millis(200));
        std::thread::sleep(wait);
        let ac = source.poll();
        if ac == seen { continue; }
        seen = ac;
        let mut snapshot = read_scene_state();
        // A return from a game that could not be applied: without the window nobody else tries it again.
        if snapshot["game_scene"].is_string() && gui_running() == Some(false)
            && recover_scene(snapshot["scene_generation"].as_str().unwrap_or(""), true) {
            snapshot = read_scene_state();
        }
        let inputs = auto_inputs(ac, &snapshot);
        let generation = snapshot["scene_generation"].as_str().unwrap_or("");
        match auto_decide(&inputs) {
            AutoAction::Skip(why) => log!("centurion-gamemode AUTO: power source now {}: {why}", if ac { "AC" } else { "battery" }),
            AutoAction::Apply(t) => {
                log!("centurion-gamemode AUTO: power source now {} — scene \"{t}\"", if ac { "AC" } else { "battery" });
                if !apply_scene(&t, SceneParts { cpu: true, gpu: true, tuning: true }, false, Some(generation)) {
                    log!("centurion-gamemode AUTO: scene \"{t}\" not applied or only partly (no retry, no rollback)");
                }
            }
        }
    }
}

fn recover_scene(expected: &str, orphan: bool) -> bool {
    let Some(_start_lock) = user_lock("gamemode-start.lock") else { return false };
    let st = read_scene_state();
    if st["scene_generation"].as_str() != Some(expected) { return true; }
    if game_refcount() != 0 || ab_launch_live(&st) { return false; }
    if orphan && !st["game_scene"].is_null() && !recover_orphan_game(guarded_tuning_apply) {
        return false;
    }
    retry_scene_tuning(Some(expected), guarded_tuning_apply)
}

fn recover_orphan_game(prune: impl FnOnce(&Value) -> Result<Value, String>) -> bool {
    // Preserve the return target until the helper confirms both restore and state save.
    match prune(&json!({"op": "prune"})) {
        Ok(reply) if release_finished(&reply) => {
            // This launch has no trustworthy end measurement. Do not let its
            // open six-hour matching window shadow the next game's frame log.
            finish_incomplete_session(read_scene_state()["game_session"].as_str());
            leave_game_scene("orphan");
            true
        }
        Ok(reply) => {
            log!("centurion-gamemode: orphan game recovery: {}", reply["error"].as_str().unwrap_or("game session still active"));
            false
        }
        Err(error) => {
            log!("centurion-gamemode: orphan game recovery: {error}");
            false
        }
    }
}

fn usage() -> i32 {
    log!("usage: centurion-gamemode PRE [preset] | POST | RUN [preset] [--] cmd… | WRAP [preset] [--] cmd…\n\
               \x20                   | APPLY preset | UNDERVOLT | SCENE name | RESTORE | STATUS | OVERLAY | AUTO | APPROVE [preset…]");
    2
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if let Err(e) = centurion_helpers::machine::check() {
        log!("centurion-gamemode: {e}");
        // RUN / WRAP still start the game — only without any tuning.
        if let Some(mode) = args.first().map(|s| s.to_ascii_uppercase()).filter(|m| m == "RUN" || m == "WRAP") {
            let (_, cmd) = split_cmd(&args[1..]);
            if cmd.is_empty() { log!("centurion-gamemode {mode}: no command"); std::process::exit(2); }
            let err = Command::new(&cmd[0]).args(&cmd[1..]).exec();
            log!("centurion-gamemode: {}: {err}", cmd[0]);
            std::process::exit(127);
        }
        std::process::exit(1);
    }
    let fail = |e: String| { log!("centurion-gamemode: {e}"); 1 };
    let mode = args.first().map(|s| s.to_ascii_uppercase());
    let _tuning_guard = match mode.as_deref() {
        Some("PRE" | "POST" | "APPLY" | "APPROVE" | "RESTORE" | "UNDERVOLT" | "SCENE"
             | "RECOVER-GAME-SCENE" | "RETRY-SCENE-TUNING") => {
            let Some(guard) = tuning_allowed() else { std::process::exit(1) };
            Some(guard)
        }
        _ => None,
    };
    let code = match mode.as_deref() {
        Some("PRE") => { OWNER.store(owner_override().unwrap_or_else(launcher_pid), Ordering::SeqCst); pre(args.get(1).map(String::as_str)) }
        Some("POST") => { OWNER.store(owner_override().unwrap_or_else(launcher_pid), Ordering::SeqCst); post().map_or_else(fail, |ok| (!ok) as i32) }
        Some("APPLY") if args.len() == 2 => apply_manual(&args[1]).map_or_else(fail, |ok| (!ok) as i32),
        Some("APPROVE") => approve(&args[1..]),
        Some("RESTORE") => pkexec(&json!({"op": "restore"})).map_or_else(fail, |v| (!report("RESTORE", &v)) as i32),
        Some("UNDERVOLT") => (!undervolt(true)) as i32,
        Some("SCENE") if args.len() == 2 =>
            (!apply_scene(&args[1], SceneParts { cpu: true, gpu: true, tuning: true }, false, None)) as i32,
        Some("STATUS") => status(),
        Some("AUTO") if args.len() == 1 => auto_loop(),
        Some("RECOVER-GAME-SCENE" | "RETRY-SCENE-TUNING") if args.len() == 2 =>
            (!recover_scene(&args[1], args[0].eq_ignore_ascii_case("RECOVER-GAME-SCENE"))) as i32,
        Some("OVERLAY") => {
            println!("{}", overlay_line(read_scene_state()["active"].as_str(), current_platform_profile().map(profile_meaning).as_deref()));
            0
        }
        Some("RUN") => run_exec(&args[1..]),
        Some("WRAP") => wrap(&args[1..]),
        // Internal (defer_gpu_curve), not in the usage text.
        Some(v) if v == GPU_DEFERRED && args.len() == 3 => gpu_deferred(&args[1], &args[2]),
        _ => usage(),
    };
    std::process::exit(code);
}

#[cfg(test)]
mod tests {
    #[test]
    fn limits_take_the_cached_route_the_window_takes() {
        let (listed, verified) = (json!({"wmi_listed": true}), json!({"wmae_verified": true}));
        assert_eq!(["ppt_pl1_tau", "cpu_temp", "gpu_temp", "ppt_cpu_cl"].map(|a| cached_route(a, true, &listed)),
            [Some("pl1_tau"), Some("cpu_temp"), Some("gpu_temp"), None]);
        assert_eq!(["ppt_pl1_spl", "cpu_temp", "gpu_temp"].map(|a| cached_route(a, false, &verified)), [Some("spl"), Some("cpu_temp"), None]);
        assert_eq!((cached_route("ppt_pl1_spl", true, &verified), cached_route("cpu_temp", false, &Value::Null)), (None, None));
    }

    #[test]
    fn left_out_firmware_limits_make_a_scene_partial_not_failed() {
        assert_eq!(firmware_state(0, false), "ok");
        assert_eq!(firmware_state(1, false), "skipped");
        assert_eq!(firmware_state(0, true), "skipped");
    }
    #[test]
    fn a_scene_unparks_before_its_cpu_curve_only_when_the_preset_does_not_park() {
        let first = |tuning: Value, cpu: Value, parked: bool, park: Value|
            unparks_before_curve(&json!({"cpu_curve": cpu, "tuning": tuning}), parked, |_| Some(json!({"values": {"cpu.ccd_park": park}})));
        let (preset, curve) = (json!({"profile": "Desk"}), json!({"profile": "CO"}));
        assert!(first(preset.clone(), curve.clone(), true, Value::Null));
        assert!(first(preset.clone(), curve.clone(), true, json!("none")));
        assert!(first(json!({"reset": true}), curve.clone(), true, json!("ccd1")));
        assert!(!first(preset.clone(), curve.clone(), true, json!("ccd1")));
        assert!(!first(preset.clone(), curve.clone(), false, Value::Null));
        assert!(!first(json!({}), curve.clone(), true, Value::Null));
        assert!(!first(preset.clone(), json!({"reset": true}), true, Value::Null));
        // An unapproved preset is refused at its step, so it unparks nothing.
        assert!(!unparks_before_curve(&json!({"cpu_curve": curve, "tuning": preset}), true, |_| None));
    }

    #[test]
    fn firmware_rejection_reports_attribute_and_requested_value() {
        let v = serde_json::json!({"ok":false,"error":"request rejected","results":[
            {"what":"ctgp","requested":135,"ok":false,"message":"firmware capability unavailable"},
            {"path":"/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/ppt_pl1_spl/current_value",
             "ok":false,"error":"write failed","rollback_error":"readback mismatch"}]});
        let message = super::firmware_error(&v);
        assert!(message.contains("ctgp = 135: firmware capability unavailable"));
        assert!(message.contains("ppt_pl1_spl: write failed"));
        assert!(message.contains("rollback: readback mismatch"));
    }

    #[test]
    fn scene_lease_wait_is_bounded() {
        use std::os::unix::io::AsRawFd;
        let path = std::env::temp_dir().join(format!("centurion-lease-{}.lock", std::process::id()));
        let held = std::fs::OpenOptions::new().create(true).write(true).truncate(false).open(&path).unwrap();
        assert_eq!(unsafe { libc::flock(held.as_raw_fd(), libc::LOCK_EX) }, 0);
        let start = std::time::Instant::now();
        assert!(lock_bounded_at(&path, std::time::Duration::from_millis(200)).is_none(), "held by another writer");
        assert!(start.elapsed() >= std::time::Duration::from_millis(200) && start.elapsed() < std::time::Duration::from_secs(2));
        drop(held);
        assert!(lock_bounded_at(&path, std::time::Duration::from_millis(200)).is_some(), "released lease is taken at once");
        let _ = std::fs::remove_file(&path);
    }
    #[test]
    fn wrap_cancel_before_exec_and_after_spawn() {
        super::request_stop(libc::SIGTERM);
        assert_eq!(super::spawn_game(&["/bin/true".into()]).unwrap_err().raw_os_error(), Some(libc::ECANCELED));
        super::WRAP_PENDING.store(0, super::Ordering::SeqCst);
        let child = super::spawn_game(&["/bin/sleep".into(), "2".into()]).unwrap();
        super::request_stop(libc::SIGTERM);
        assert_eq!(super::wait_for_game(child), 1);
    }

    #[test]
    fn custom_ryzen_profiles_keep_only_eligible_targets() {
        let mixed = json!({"tdc":80,"edc":110,"tctl":90,"ppt":75,"stapm":55,"igpu":-1});
        let target = ryzen_advanced_targets("custom",&mixed);
        assert_eq!(target,json!({"tdc":80,"edc":110,"igpu":-1}));
        assert_eq!(ryzen_advanced_targets("balanced",&mixed),mixed);
        assert_eq!(ryzen_advanced_targets("custom",&json!({"tctl":90,"slow":60,"fast":80})),json!({}));
        assert!(!calctx::advanced_key_known("bad"));
    }

    #[test]
    fn game_ryzen_curve_reuses_gui_scene_approval() {
        use centurion_helpers::unlock::payload_digest;
        let profile = json!({"coall": -10, "cores": [
            {"ccd": 0, "slot": 4, "coper": -20},
            {"ccd": 1, "slot": 3, "coper": -25},
            {"ccd": 0, "slot": 5, "coper": -25, "disabled": true}
        ]});
        let gui = json!({"op": "set_coper_batch", "scene": true, "approve": true, "params": {
            "entries": [{"ccd": 0, "ccx": 0, "core": 4, "coper": -20}], "profile": "GAMING"
        }});
        let request = ryzen_profile_request(&profile, "GAMING", 1).unwrap();
        assert_eq!(request["scene"], true);
        assert_eq!(payload_digest(&request), payload_digest(&gui));
        assert_ne!(payload_digest(&ryzen_profile_request(&profile, "GAMING", 2).unwrap()), payload_digest(&gui));
        let mut profile = profile;
        profile["cores"][0]["coper"] = json!(-36);
        let request = ryzen_profile_request(&profile, "GAMING", 1).unwrap();
        let mut gui = gui;
        gui["params"]["entries"][0]["coper"] = json!(-36);
        assert_ne!(payload_digest(&request), payload_digest(&gui));
        gui["params"]["allow_extreme"] = json!(true);
        assert_eq!(payload_digest(&request), payload_digest(&gui));
    }

    #[test]
    fn auto_switch_waits_on_every_owner_and_guard() {
        let base = AutoInputs { gui_running: Some(false), auto_enabled: true, target: Some("Battery".into()),
                                active: Some("Daily".into()), ..Default::default() };
        assert_eq!(auto_decide(&base), AutoAction::Apply("Battery".into()));
        let skip = |f: &dyn Fn(&mut AutoInputs)| { let mut i = AutoInputs { target: base.target.clone(), active: base.active.clone(), ..base }; f(&mut i); auto_decide(&i) };
        for f in [&(|i: &mut AutoInputs| i.gui_running = None) as &dyn Fn(&mut AutoInputs),
                  &|i| i.gui_running = Some(true), &|i| i.auto_enabled = false, &|i| i.paused = true,
                  &|i| i.boot_guard = true, &|i| i.login_guard = true, &|i| i.game = true,
                  &|i| i.target = None, &|i| i.target = Some("../x".into()), &|i| i.active = Some("Battery".into())] {
            assert!(matches!(skip(f), AutoAction::Skip(_)));
        }
    }

    #[test]
    fn boot_guard_rule_matches_the_gui() {
        assert!(boot_guard_tripped(&json!({"tripped": true}), "b"));
        assert!(boot_guard_tripped(&json!({"state": "armed", "boot_id": "a"}), "b"));
        assert!(!boot_guard_tripped(&json!({"state": "armed", "boot_id": "b"}), "b"));
        assert!(!boot_guard_tripped(&json!({"state": "ok"}), "b"));
    }

    use super::*;
    thread_local! { /// Stands in for the GPU state read from /sys and /proc.
        pub(super) static NVIDIA_USABLE: std::cell::Cell<Option<bool>> = const { std::cell::Cell::new(None) }; }
    #[test]
    fn deferred_tuning_belongs_to_the_scene_that_asked() {
        let dir = std::env::temp_dir().join(format!("centurion-defer-{}", std::process::id()));
        std::env::set_var("XDG_RUNTIME_DIR", &dir);
        assert!(write_scene_state(&json!({"scene_generation": "g1", "active": "Daily"})));
        defer_tuning("g1", Some("Quiet"));
        assert_eq!(read_scene_state()["tuning_deferred"], json!({"generation": "g1", "preset": "Quiet"}));
        // A scene switch since then: the record is stale and a new one for the old generation is refused.
        assert!(write_scene_state(&json!({"scene_generation": "g2"})));
        defer_tuning("g1", None);
        assert!(read_scene_state()["tuning_deferred"].is_null());
        let _ = std::fs::remove_dir_all(dir);
    }

    #[test]
    fn post_requires_a_confirmed_last_release() {
        for ok in [true, false] {
            for restored in [true, false] {
                for count in [Value::Null, json!(0), json!(1), json!(2)] {
                    let reply = json!({"ok": ok, "restored": restored, "state": {"refcount": count}});
                    assert_eq!(release_finished(&reply), ok && count == 0);
                }
            }
        }
    }

    #[test]
    fn command_requires_approval_for_the_exact_scene_payload() {
        let cmd = "/bin/true";
        let approve = |req: &Value| {
            assert_eq!(*req, json!({"op": "scene_command", "command": cmd, "scene": true}));
            Ok(json!({"ok": true}))
        };
        assert!(run_scene_command(cmd, approve, || false).is_ok());
        assert!(run_scene_command(cmd, approve, || true).is_err());
        assert!(run_scene_command(cmd, |_| Ok(json!({"ok": false})), || false).is_err());
        assert!(run_scene_command(cmd, |_| Err("helper unavailable".into()), || false).is_err());
    }

    #[test]
    fn simulate_scene_transitions() {
        // Isolate XDG state from parallel tests and from the user's actual configuration.
        if std::env::var_os("CENTURION_TRANSITION_TEST_CHILD").is_none() {
            let dir = std::env::temp_dir().join(format!("centurion-transition-{}", std::process::id()));
            std::fs::create_dir(&dir).unwrap();
            let result = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "tests::simulate_scene_transitions", "--nocapture"])
                .env("CENTURION_TRANSITION_TEST_CHILD", "1")
                .env("XDG_RUNTIME_DIR", dir.join("runtime")).env("XDG_CONFIG_HOME", dir.join("config"))
                .env("XDG_STATE_HOME", dir.join("state")).status().unwrap();
            std::fs::remove_dir_all(dir).unwrap();
            assert!(result.success());
            return;
        }
        std::fs::create_dir_all(scenes_dir()).unwrap();
        for name in ["Daily", "Game", "Manual"] {
            std::fs::write(scenes_dir().join(format!("{name}.json")), "{}").unwrap();
        }
        let parts = || SceneParts { cpu: true, gpu: true, tuning: true };
        assert!(apply_scene("Daily", parts(), false, Some("")));
        assert!(!apply_scene("Manual", parts(), false, Some("")));

        // A scene with no starred preset used to return to Daily during PRE.
        let cfg = json!({"game_scene":"Game", "field_ab":true});
        std::fs::write(config_dir().join("tune.json"), cfg.to_string()).unwrap();
        assert!(!scene_only(&cfg, Some("Named")));
        assert!(!scene_only(&json!({"game_scene":"Game", "game_preset":"Missing"}), None));
        assert!(!scene_only(&json!({}), None));
        let launch = |running: i64| game_start_with(None, "Test", || running, |req| {
            assert_eq!(req["op"], "apply_preset");
            assert_eq!(req["mode"], "game");
            assert_eq!(req["scene_only"], true);
            assert_eq!(req["soft_park"], false);
            assert_eq!(req.get("preset"), Some(&Value::Null));
            Ok(json!({"ok":true,"state":{"refcount":running+1}}))
        });
        assert_eq!(launch(0), (true, 0));
        let active = read_scene_state();
        assert_eq!(active["active"], "Game");
        assert_eq!(active["before_game"], "Daily");
        assert_eq!(launch(1), (true, 0));
        assert_eq!(read_scene_state()["scene_generation"], active["scene_generation"]);
        assert!(post_with(|_| Ok(json!({"ok":true,"state":{"refcount":1}}))).unwrap());
        assert_eq!(read_scene_state()["active"], "Game");
        assert!(post_with(|_| Ok(json!({"ok":true,"state":{"refcount":0}}))).unwrap());
        assert_eq!(read_scene_state()["active"], "Daily");
        let history = || read_json(&state_dir().join("game-scenes.json")).unwrap().as_array().unwrap().clone();
        assert_eq!(history().last().unwrap()["reason"], "post/before_game");
        assert_eq!(game_start_with(None, "Test", || 0, |_| Err("authorization dismissed".into())), (false, 1));
        assert_eq!(read_scene_state()["active"], "Daily");
        let events = history();
        assert_eq!(events[events.len()-2]["detail"], "authorization dismissed");
        assert_eq!(events.last().unwrap()["reason"], "pre_failed/before_game");
        assert_eq!(events.last().unwrap()["from"], "Game");
        assert!(start_reference(None, true, |_| Ok(json!({"ok":false,"error":"refused"}))).is_err());
        assert!(start_reference(None, true, |_| Ok(json!({"ok":false,"state":{"refcount":0}}))).is_err());
        assert_eq!(game_start_with(Some("Missing"), "Test", || 0, |_| panic!("unapproved preset reached helper")), (false, 1));
        assert_eq!(read_scene_state()["active"], "Daily");
        std::fs::remove_file(config_dir().join("tune.json")).unwrap();

        enter_game_scene("Game", true, true);
        assert_eq!(read_scene_state()["before_game"], "Daily");
        assert!(!recover_orphan_game(|req| {
            assert_eq!(req["op"], "prune");
            Ok(json!({"ok": false, "state": {"refcount": 0}}))
        }));
        assert_eq!(read_scene_state()["before_game"], "Daily");
        assert_eq!(read_scene_state()["active"], "Game");
        assert!(recover_orphan_game(|_| Ok(json!({"ok": true, "state": {"refcount": 0}}))));
        assert_eq!(history().last().unwrap()["reason"], "orphan/before_game");
        assert_eq!(read_scene_state()["active"], "Daily");
        enter_game_scene("Game", true, true);
        let old = read_scene_state()["scene_generation"].as_str().unwrap().to_owned();
        update_scene_state(|st| st["gpu_pending"] = json!(old));
        assert!(apply_scene("Manual", parts(), false, None));
        assert!(!claim_gpu_curve(&old));
        leave_game_scene("post");
        leave_game_scene("post");
        assert_eq!(read_scene_state()["active"], "Manual");

        let generation = read_scene_state()["scene_generation"].as_str().unwrap().to_owned();
        update_scene_state(|st| st["gpu_pending"] = json!(generation));
        assert!(claim_gpu_curve(&generation));
        assert!(!claim_gpu_curve(&generation));
        for preset in [Some("Quiet"), None] {
            defer_tuning(&generation, preset);
            let record = read_scene_state()["tuning_deferred"].clone();
            retry_scene_tuning(Some("old GUI callback"), |_| panic!("stale recovery ran"));
            for result in [Err("timeout".into()), Ok(json!({"ok": false})), Ok(json!({"game_active": true}))] {
                retry_scene_tuning(None, |req| { assert_eq!(req["preset"], json!(preset)); result });
                assert_eq!(read_scene_state()["tuning_deferred"], record);
            }
            retry_scene_tuning(None, |_| Ok(json!({"ok": true})));
            retry_scene_tuning(None, |_| panic!("duplicate POST replayed an acknowledged request"));
        }
        defer_tuning(&generation, Some("Quiet"));
        assert!(apply_scene("Manual", parts(), false, None));
        retry_scene_tuning(None, |_| panic!("stale preset was applied"));
        let generation = read_scene_state()["scene_generation"].as_str().unwrap().to_owned();
        defer_tuning(&generation, Some("Manual preset"));
        std::thread::scope(|scope| {
            let (helper_started, in_helper) = std::sync::mpsc::channel();
            let (finish_helper, finish) = std::sync::mpsc::channel();
            let deferred = scope.spawn(move || retry_scene_tuning(None, |_| {
                helper_started.send(()).unwrap();
                finish.recv().unwrap();
                Ok(json!({"ok": true}))
            }));
            in_helper.recv().unwrap();
            let (published, result) = std::sync::mpsc::channel();
            let newer = scope.spawn(move || published.send(apply_scene("Daily", parts(), false, None)).unwrap());
            assert!(result.recv_timeout(std::time::Duration::from_millis(30)).is_err());
            assert_eq!(read_scene_state()["scene_generation"], generation);
            finish_helper.send(()).unwrap();
            assert!(deferred.join().unwrap());
            newer.join().unwrap();
            assert!(result.recv().unwrap());
            assert_eq!(read_scene_state()["active"], "Daily");
        });
        // Two simultaneous returns from the same game snapshot: exactly one can publish.
        for _ in 0..32 {
            let snapshot = read_scene_state()["scene_generation"].as_str().unwrap().to_owned();
            let start = std::sync::Barrier::new(2);
            std::thread::scope(|scope| {
                let compete = |name| {
                    start.wait();
                    apply_scene(name, parts(), false, Some(&snapshot))
                };
                let first = scope.spawn(move || compete("Daily"));
                let second = scope.spawn(move || compete("Manual"));
                let daily = first.join().unwrap();
                assert_ne!(daily, second.join().unwrap());
                assert_eq!(read_scene_state()["active"], if daily { "Daily" } else { "Manual" });
            });
        }
        enter_game_scene("Missing", true, true);
        assert_eq!(history().last().unwrap()["steps"][0]["ok"], false);
        // A failed initial claim must abort before dispatching even a user command.
        let marker = runtime_dir().join("unexpected");
        std::fs::write(scenes_dir().join("Broken.json"), json!({"command": format!("touch {}", marker.display())}).to_string()).unwrap();
        let lock = runtime_dir().join("scene.json.lock");
        std::fs::remove_file(&lock).unwrap();
        std::fs::create_dir(&lock).unwrap();
        assert!(!apply_scene("Broken", parts(), false, None));
        assert!(!marker.exists());
    }

    fn write_scene(name: &str, scene: Value) {
        std::fs::create_dir_all(scenes_dir()).unwrap();
        std::fs::write(scenes_dir().join(format!("{name}.json")), scene.to_string()).unwrap();
    }

    #[test]
    fn child_scene_runs_inherited_steps_and_reports_the_rest() {
        if !isolated("tests::child_scene_runs_inherited_steps_and_reports_the_rest") { return; }
        let parts = || SceneParts { cpu: true, gpu: true, tuning: true };
        let run = |name: &str| {
            let mut steps = Vec::new();
            let complete = apply_scene_traced(name, parts(), true, None, &mut steps);
            (complete, steps)
        };
        let step = |steps: &[Value], what: &str| steps.iter().find(|s| s["step"] == what).cloned();
        // SC-01: the parent's display rate is a step of the child (it fails here: no desktop tool in the test).
        write_scene("Parent", json!({"display": {"refresh": 165}, "command": "/bin/false"}));
        write_scene("Child", json!({"studio": {"parent": "Parent"}}));
        let (complete, steps) = run("Child");
        assert!(!complete);
        assert_eq!(step(&steps, "display").unwrap()["ok"], false);
        assert!(step(&steps, "command").is_none());
        // Window-only options make the scene partial without failing it.
        write_scene("Hooked", json!({"studio": {"after": "/bin/true", "adaptive": true}}));
        let (complete, steps) = run("Hooked");
        assert!(!complete);
        assert!(steps.iter().all(|s| s["ok"] == true));
        assert_eq!(step(&steps, "Scene options").unwrap()["skipped"], true);
        assert!(step(&steps, "Scene options (window)").unwrap()["detail"].as_str().unwrap().contains("adaptive"));
        assert_eq!(read_scene_state()["partial"], true);
        assert_eq!(read_scene_state()["external_result"]["ok"], false);
        // K-01: marked with this apply's generation, so the window continues the thermal control.
        let st = read_scene_state();
        assert!(st["scene_generation"].is_string() && st["partial_window_only"] == st["scene_generation"]);
        // A failed step takes the mark away.
        write_scene("Broken", json!({"tuning": {"profile": "Foo (1)"}, "studio": {"after": "/bin/true", "adaptive": true}}));
        assert!(!run("Broken").0);
        assert!(read_scene_state()["partial"] == true && read_scene_state()["partial_window_only"].is_null());
        // Options the window continues on its own leave the scene complete.
        write_scene("Policy", json!({"studio": {"adaptive": true, "exit": "/bin/true"}}));
        assert!(run("Policy").0);
        assert_eq!(read_scene_state()["partial"], false);
        // SC-18: a GPU curve that cannot run is named, and the scene is partial.
        NVIDIA_USABLE.set(Some(false));
        write_scene("Curve", json!({"gpu_curve": {"profile": "UV"}}));
        let (complete, steps) = run("Curve");
        assert!(!complete);
        assert_eq!(step(&steps, "GPU curve").unwrap()["skipped"], true);
        // So is one that a failed step before it cancels: the record names the profile and the step.
        NVIDIA_USABLE.set(Some(true));
        write_scene("Dropped", json!({"gpu_curve": {"profile": "UV"}, "tuning": {"profile": "Foo (1)"}}));
        let (complete, steps) = run("Dropped");
        NVIDIA_USABLE.set(None);
        assert!(!complete && read_scene_state()["gpu_pending"].is_null());
        let curve = step(&steps, "GPU curve").unwrap();
        assert_eq!(curve["skipped"], true);
        let detail = curve["detail"].as_str().unwrap();
        assert!(detail.contains("'UV' not applied") && detail.contains("Optimizations"), "{detail}");
        // SC-15: a name this tool cannot use is a failed step, not an "applied" scene.
        write_scene("Named", json!({"tuning": {"profile": "Foo (1)"}}));
        let (complete, steps) = run("Named");
        assert!(!complete);
        assert_eq!(step(&steps, "Optimizations").unwrap()["ok"], false);
        write_scene("Orphan", json!({"studio": {"parent": "Gone"}}));
        assert!(!run("Orphan").0);
    }

    #[test]
    fn nearer_scene_replaces_inherited_mode_rate_and_firmware() {
        if !isolated("tests::nearer_scene_replaces_inherited_mode_rate_and_firmware") { return; }
        let resolve = |n: &str| resolve_scene(n, &mut Vec::new());
        write_scene("P", json!({"platform_profile": "custom", "firmware": {"ppt_pl1_spl": 55}, "fan_table": [1,1,1,1,1,1,1,1,1,1],
                                "studio": {"mode": "2560x1600@165", "after": "x"}}));
        write_scene("Rate", json!({"platform_profile": "balanced", "display": {"refresh": 60}, "studio": {"parent": "P"}}));
        let s = resolve("Rate").unwrap();
        assert_eq!(s["display"]["refresh"], 60);
        assert!(s["studio"]["mode"].is_null() && s["studio"]["after"].is_null());
        assert!(s["firmware"].is_null() && s["fan_table"].is_null());
        write_scene("Mode", json!({"studio": {"parent": "Rate", "mode": "1920x1200@120"}}));
        let s = resolve("Mode").unwrap();
        assert_eq!(s["studio"]["mode"], "1920x1200@120");
        assert!(s["display"]["refresh"].is_null());
        write_scene("Keep", json!({"studio": {"parent": "P"}}));
        assert_eq!(resolve("Keep").unwrap()["firmware"]["ppt_pl1_spl"], 55);
        write_scene("Loop", json!({"studio": {"layers": ["Loop"]}}));
        assert!(resolve("Loop").is_err());
    }

    #[test]
    fn cpu_limits_are_separate_from_gpu_limits() {
        let values = json!({"spl": 55, "ctgp": 80, "boost_up": 15, "cpu_temp": 90});
        let (cpu, gpu) = split_wmi(values.as_object().unwrap().clone());
        assert_eq!(Value::Object(cpu), json!({"spl": 55, "cpu_temp": 90}));
        assert_eq!(Value::Object(gpu), json!({"ctgp": 80, "boost_up": 15}));
    }

    #[test]
    fn post_restores_only_the_scene_owned_by_the_game() {
        let mut state = json!({"game_scene": "gaming", "game_scene_generation": "game", "scene_generation": "game"});
        assert_eq!(game_scene_generation(&state), Some("game"));
        state["scene_generation"] = json!("manual");
        assert_eq!(game_scene_generation(&state), None);
        state["game_scene_generation"] = Value::Null;
        assert_eq!(game_scene_generation(&state), None);
    }

    #[test]
    fn names() {
        assert!(valid_name("Gaming X3D"));
        assert!(valid_name("low-latency_2"));
        assert!(!valid_name("../x"));
        assert!(!valid_name("/usr/bin/wine"));
        assert!(!valid_name(""));
        assert!(!valid_name("a..b"));
    }
    #[test]
    fn lutris_wrapper() {
        assert!(is_lutris_wrapper("lutris-wrapper:", b"lutris-wrapper: /usr/bin/centurion-gamemode"));
        assert!(is_lutris_wrapper("lutris-wrapper", b"/usr/bin/python3\0/usr/share/lutris/bin/lutris-wrapper\0x\0"));
        assert!(is_lutris_wrapper("python3.13", b"/usr/bin/python3.13\0/usr/share/lutris/bin/lutris-wrapper\0/usr/bin/centurion-gamemode\x001\x000\0"));
        assert!(!is_lutris_wrapper("lutris", b"/usr/bin/python3.13\0/usr/bin/lutris\0"));
        assert!(!is_lutris_wrapper("steam", b"/home/u/.steam/steam\0"));
    }
    #[test]
    fn frame_logs_extend_the_users_mangohud_settings() {
        let log = "autostart_log=30,log_duration=600,log_interval=0,output_folder=/s/frametimes";
        assert_eq!(log_config(None, false, "/s/frametimes").unwrap(), format!("read_cfg,no_display,{log}"));
        assert_eq!(log_config(None, true, "/s/frametimes").unwrap(), format!("read_cfg,{log}"), "a HUD the user asked for stays");
        assert_eq!(log_config(Some("fps_limit=60"), false, "/s/frametimes").unwrap(), format!("fps_limit=60,no_display,{log}"));
        assert_eq!(log_config(Some("fps_limit=60"), true, "/s/frametimes").unwrap(), format!("fps_limit=60,{log}"));
        assert_eq!(log_config(Some("no_display=0"), false, "/s/frametimes").unwrap(), format!("no_display=0,{log}"), "their own choice stays");
        for own in ["output_folder=/mine", "read_cfg, autostart_log=5"] { assert_eq!(log_config(Some(own), true, "/s/frametimes"), None); }
        assert_eq!(log_config(None, true, "/a,b"), None);
        assert!(ab_on(&json!({"field_ab": ["x"]}), "x") && !ab_on(&json!({"field_ab": ["x"]}), "y") && !ab_on(&json!({}), "x"));
    }
    #[test]
    fn ab_launch_owner() {
        let st = json!({"ab_a": true, "ab_owner": {"pid": 4242, "start": 7}});
        assert!(ab_launch_of(&st, 4242));
        assert!(!ab_launch_of(&st, 5151));                                   // a game started next to it
        assert!(ab_launch_of(&json!({"ab_a": true, "ab_owner": null}), 5151)); // untracked: any launcher
        assert!(!ab_launch_of(&json!({"ab_owner": {"pid": 4242}}), 4242));   // no A launch at all
    }
    #[test]
    fn split_like_qt() {
        assert_eq!(split_command(r#"kscreen-doctor output.eDP-1.mode.2560x1600@240"#),
                   vec!["kscreen-doctor", "output.eDP-1.mode.2560x1600@240"]);
        assert_eq!(split_command(r#"notify-send "Game mode" 'x'"#), vec!["notify-send", "Game mode", "'x'"]);
        assert_eq!(split_command(r#"a """b""" c"#), vec!["a", "\"b\"", "c"]);
        assert!(split_command("   ").is_empty());
    }
    #[test]
    fn overlay() {
        assert_eq!(overlay_line(Some("Gaming"), Some("performance")), "Gaming · Performance");
        assert_eq!(overlay_line(None, Some("low-power")), "Power Saver");
        assert_eq!(overlay_line(Some(""), Some("new-mode")), "new mode");
        assert_eq!(overlay_line(Some("Quiet night"), None), "Quiet night");
        assert_eq!(overlay_line(None, None), "");
        // Linux 6.18 on an Extreme machine; Linux 7.0; a machine without Extreme; another driver.
        assert!(extreme_as_performance("lenovo-wmi-gamezone\n", "low-power balanced balanced-performance performance custom\n"));
        assert!(!extreme_as_performance("lenovo-wmi-gamezone", "low-power balanced performance max-power custom"));
        assert!(!extreme_as_performance("lenovo-wmi-gamezone", "low-power balanced performance"));
        assert!(!extreme_as_performance("ideapad-laptop", "low-power balanced balanced-performance performance"));
    }
    #[test]
    fn split() {
        let a: Vec<String> = ["--", "wine", "game.exe"].iter().map(|s| s.to_string()).collect();
        assert_eq!(split_cmd(&a), (None, vec!["wine".to_string(), "game.exe".to_string()]));
    }

    /// Runs the named test again in a child process with private XDG directories.
    /// Returns true inside the child, which then performs the scenario itself.
    fn isolated(test: &str) -> bool {
        if std::env::var_os("CENTURION_TRANSITION_TEST_CHILD").is_some() { return true; }
        let dir = std::env::temp_dir().join(format!("centurion-{}-{}", test.rsplit(':').next().unwrap(), std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        let result = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", test, "--nocapture"])
            .env("CENTURION_TRANSITION_TEST_CHILD", "1").env("CENTURION_TEST_STORE", dir.join("store"))
            .env("XDG_RUNTIME_DIR", dir.join("runtime")).env("XDG_CONFIG_HOME", dir.join("config"))
            .env("XDG_STATE_HOME", dir.join("state")).status().unwrap();
        std::fs::remove_dir_all(dir).unwrap();
        assert!(result.success());
        false
    }

    /// What a running CO Search holds: no scene can be applied while the file lives.
    fn co_search_lock() -> std::fs::File {
        use std::os::unix::io::AsRawFd;
        let f = std::fs::File::create(runtime_dir().join("co-search.lock")).unwrap();
        assert_eq!(unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) }, 0);
        f
    }

    #[test]
    fn failed_return_keeps_the_way_back() {
        if !isolated("tests::failed_return_keeps_the_way_back") { return; }
        for name in ["Daily", "Game", "Manual"] { write_scene(name, json!({})); }
        let parts = || SceneParts { cpu: true, gpu: true, tuning: true };
        let way_back = || { let st = read_scene_state(); (st["active"].clone(), st["game_scene"].clone(), st["before_game"].clone()) };
        let blocked_return = || { let _search = co_search_lock(); leave_game_scene("post"); };
        assert!(apply_scene("Daily", parts(), false, None));
        enter_game_scene("Game", true, true);
        blocked_return();
        assert_eq!(way_back(), (json!("Game"), json!("Game"), json!("Daily")));
        // The next game must not take the game scene for the one to go back to.
        enter_game_scene("Game", true, true);
        assert_eq!(way_back(), (json!("Game"), json!("Game"), json!("Daily")));
        leave_game_scene("orphan");
        assert_eq!(way_back(), (json!("Daily"), Value::Null, Value::Null));
        // An interrupted return (claimed, never published) can be tried again.
        enter_game_scene("Game", true, true);
        update_scene_state(|st| { st["scene_generation"] = json!("claimed"); st["game_scene_generation"] = json!("claimed"); });
        leave_game_scene("orphan");
        assert_eq!(way_back(), (json!("Daily"), Value::Null, Value::Null));
        // A scene chosen after the failure is the one the next game goes back to.
        enter_game_scene("Game", true, true);
        blocked_return();
        assert!(apply_scene("Manual", parts(), false, None));
        enter_game_scene("Game", true, true);
        assert_eq!(way_back(), (json!("Game"), json!("Game"), json!("Manual")));
        // A return scene that is gone cannot be tried again, and must not hold back automatic switching.
        std::fs::remove_file(scenes_dir().join("Manual.json")).unwrap();
        leave_game_scene("post");
        assert_eq!(way_back(), (json!("Game"), Value::Null, Value::Null));
    }

    #[test]
    fn return_without_a_source_scene_and_to_the_built_in_one() {
        if !isolated("tests::return_without_a_source_scene_and_to_the_built_in_one") { return; }
        for name in ["Daily", "Game"] { write_scene(name, json!({})); }
        // Automatic switching with no scene chosen for either source (D06-04).
        std::fs::write(config_dir().join("scenes.json"), r#"{"auto":true}"#).unwrap();
        for before in ["Daily", CO_VERIFICATION] {
            assert!(write_scene_state(&json!({"active": before, "scene_generation": "g"})));
            enter_game_scene("Game", true, true);
            leave_game_scene("post");
            let st = read_scene_state();
            assert_eq!((&st["active"], &st["game_scene"]), (&json!(before), &Value::Null));
        }
    }

    #[test]
    fn lighting_does_not_hold_back_the_gpu_curve() {
        assert!(["lighting", "4-zone lighting", "keyboard light", "brightness"].iter().all(|s| SOFT_STEPS.contains(s)));
        assert!(!SOFT_STEPS.contains(&"firmware limits"));
    }

    #[test]
    fn deferred_gpu_curve_does_not_wake_the_gpu() {
        if !isolated("tests::deferred_gpu_curve_does_not_wake_the_gpu") { return; }
        NVIDIA_USABLE.set(Some(false));
        let tick = std::time::Duration::from_millis(1);
        let run = |partial: Value, mark: Value, asleep: &dyn Fn() -> bool| {
            assert!(write_scene_state(&json!({"scene_generation": "g", "gpu_pending": "g", "partial": partial, "partial_window_only": mark})));
            let code = gpu_deferred_with("UV", "g", tick, tick, asleep);
            (code, read_scene_state())
        };
        // Asleep to the end: skipped, without holding back the window's thermal control ...
        let polls = std::cell::Cell::new(0);
        let (code, st) = run(json!(false), Value::Null, &|| {
            polls.set(polls.get() + 1);
            if polls.get() <= GPU_SLEEP_POLLS { drop(co_search_lock()); }  // CO Search can start during the wait
            true
        });
        assert_eq!((code, polls.get()), (0, GPU_SLEEP_POLLS + 1));
        assert!(st["partial"] == true && st["partial_window_only"] == "g" && st["gpu_running"].is_null());
        // ... unless another part of the scene already did.
        assert!(run(json!(true), Value::Null, &|| true).1["partial_window_only"].is_null());
        assert_eq!(run(json!(true), json!("g"), &|| true).1["partial_window_only"], "g");
        // Awake again: the usual checks, and their usual result.
        let looks = std::cell::Cell::new(0);
        let (_, st) = run(json!(false), Value::Null, &|| { looks.set(looks.get() + 1); looks.get() < 3 });
        assert!(looks.get() == 4 && st["partial"] == true && st["partial_window_only"].is_null());
        // A newer scene ends the wait.
        let (code, st) = run(json!(false), Value::Null, &|| { update_scene_state(|st| st["gpu_pending"] = Value::Null); true });
        assert!(code == 0 && st["partial"] == false);
    }

    #[test]
    fn wrap_boost_and_ab_turns_follow_pre_outcome() {
        if !isolated("tests::wrap_boost_and_ab_turns_follow_pre_outcome") { return; }
        std::fs::create_dir_all(scenes_dir()).unwrap();
        for name in ["Daily", "Game"] { std::fs::write(scenes_dir().join(format!("{name}.json")), "{}").unwrap(); }
        assert!(apply_scene("Daily", SceneParts { cpu: true, gpu: true, tuning: true }, false, Some("")));
        std::fs::create_dir_all(presets_dir()).unwrap();
        std::fs::write(presets_dir().join("Fast.json"), "{}").unwrap();
        let store = PathBuf::from(std::env::var_os("CENTURION_TEST_STORE").unwrap());
        std::fs::create_dir_all(&store).unwrap();
        std::fs::write(store.join("Fast.json"), json!({"values": {"vm.swappiness": 10}}).to_string()).unwrap();
        std::fs::write(config_dir().join("tune.json"), json!({"game_scene": "Game", "game_preset": "Fast"}).to_string()).unwrap();
        let ab_file = state_dir().join("ab.json");
        let calls = std::cell::RefCell::new(Vec::<Value>::new());
        let start = |reply: Result<Value, String>| game_start_with(None, "Test", || 0, |req| {
            calls.borrow_mut().push(req.clone());
            reply
        });
        let boost = |s: (bool, i32)| launch_boost(s, true, &read_scene_state());
        let leave = || { update_scene_state(|st| st["game_session"] = Value::Null); leave_game_scene("post"); };

        // Refused: no reference, so no POST and no boost.
        let refused = start(Ok(json!({"ok": false, "game_acquired": false, "error": "refused"})));
        assert_eq!(refused, (false, 1));
        assert!(!boost(refused));
        assert_eq!(read_scene_state()["active"], "Daily");
        // Partial apply: the reference exists, so POST is kept, but nothing extra is tuned.
        let partial = start(Ok(json!({"ok": false, "state": {"refcount": 1}, "results": [{"key": "x", "error": "EIO"}]})));
        assert_eq!(partial, (true, 1));
        assert!(!boost(partial));
        leave();
        // A helper still running past its timeout: POST stays possible, no boost.
        let pending = start(Err(format!("tune-helper: {STILL_RUNNING} after 60 s")));
        assert_eq!(pending, (true, 1));
        assert!(!boost(pending));
        leave();
        let full = start(Ok(json!({"ok": true, "state": {"refcount": 1}})));
        assert_eq!(full, (true, 0));
        assert!(boost(full));
        leave();
        assert!(calls.borrow().iter().all(|r| r["op"] == "apply_preset" && r["preset"] == "Fast" && r["scene_only"] == false));
        assert_eq!(calls.borrow().len(), 4);
        assert!(!ab_file.exists(), "A/B off: no turn recorded");

        // A/B: a refused B does not use up the B turn.
        std::fs::write(config_dir().join("tune.json"), json!({"game_scene": "Game", "game_preset": "Fast", "field_ab": true}).to_string()).unwrap();
        assert_eq!(start(Err("authorization dismissed".into())), (false, 1));
        assert!(!ab_file.exists());
        assert_eq!(start(Ok(json!({"ok": false, "state": {"refcount": 1}}))), (true, 1));
        assert!(!ab_file.exists(), "a partial B is not a comparable B turn");
        leave();
        assert_eq!(start(Ok(json!({"ok": true, "state": {"refcount": 1}}))), (true, 0));
        assert_eq!(read_json(&ab_file).unwrap(), json!({"Test": 1}));
        leave();
        // A turn whose owner record cannot be saved: no success, no turn consumed, game scene left.
        let lock = runtime_dir().join("scene.json.lock");
        let _ = std::fs::remove_file(&lock);
        std::fs::create_dir(&lock).unwrap();
        let before = calls.borrow().len();
        assert_eq!(start(Ok(json!({"ok": true}))), (false, 1));
        std::fs::remove_dir(&lock).unwrap();
        assert_eq!(calls.borrow().len(), before, "an A turn never asks the helper");
        assert_eq!(read_json(&ab_file).unwrap(), json!({"Test": 1}));
        assert_ne!(read_scene_state()["ab_a"], true);
        // Retried: A is recorded, the turn advances and WRAP adds no boost to the reference run.
        let a = start(Ok(json!({"ok": true})));
        assert_eq!(a, (true, 0));
        assert_eq!(read_json(&ab_file).unwrap(), json!({"Test": 2}));
        assert_eq!(read_scene_state()["ab_a"], true);
        assert!(!boost(a));
        // A damaged turn file is kept as it is and the comparison stays off.
        std::fs::write(&ab_file, "{").unwrap();
        update_scene_state(|st| { st["ab_a"] = Value::Null; st["ab_owner"] = Value::Null; });
        leave();
        assert_eq!(start(Ok(json!({"ok": true, "state": {"refcount": 1}}))), (true, 0));
        assert_eq!(std::fs::read_to_string(&ab_file).unwrap(), "{");
    }

    #[test]
    fn orphan_session_closes_only_after_confirmed_prune() {
        if !isolated("tests::orphan_session_closes_only_after_confirmed_prune") { return; }
        std::fs::create_dir_all(scenes_dir()).unwrap();
        for name in ["Daily", "Game"] { std::fs::write(scenes_dir().join(format!("{name}.json")), "{}").unwrap(); }
        assert!(apply_scene("Daily", SceneParts { cpu: true, gpu: true, tuning: true }, false, Some("")));
        std::fs::write(config_dir().join("tune.json"), json!({"game_scene": "Game"}).to_string()).unwrap();
        assert_eq!(game_start_with(None, "Test", || 0, |_| Ok(json!({"ok": true, "state": {"refcount": 1}}))), (true, 0));
        let id = read_scene_state()["game_session"].as_str().unwrap().to_owned();
        let sessions = || std::fs::read_to_string(state_dir().join("game-sessions.jsonl")).unwrap();
        for reply in [Err("helper unavailable".to_owned()), Ok(json!({"ok": false, "state": {"refcount": 0}})),
                      Ok(json!({"ok": true, "state": {"refcount": 1}}))] {
            assert!(!recover_orphan_game(|_| reply));
            assert_eq!(read_scene_state()["game_session"], id.as_str(), "still matched to the frame log");
            assert_eq!(read_scene_state()["active"], "Game");
            assert!(!sessions().contains("\"failed\""));
        }
        assert!(recover_orphan_game(|_| Ok(json!({"ok": true, "state": {"refcount": 0}}))));
        assert!(read_scene_state()["game_session"].is_null());
        assert_eq!(read_scene_state()["active"], "Daily");
        let last: Value = serde_json::from_str(sessions().lines().last().unwrap()).unwrap();
        assert_eq!((last["id"].as_str(), last["failed"].as_bool()), (Some(id.as_str()), Some(true)));
    }

    #[test]
    fn game_history_is_for_its_user_only() {
        if !isolated("tests::game_history_is_for_its_user_only") { return; }
        use std::os::unix::fs::PermissionsExt;
        let path = state_dir().join("game-sessions.jsonl");
        std::fs::create_dir_all(state_dir()).unwrap();
        std::fs::write(&path, "{\"id\":\"old\"}\n").unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o644)).unwrap();
        log_session(&json!({"id": "new"}));
        assert_eq!(std::fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);
        assert_eq!(std::fs::read_to_string(&path).unwrap().lines().count(), 2);
        // The oldest sessions go, each with all of its lines.
        let all: String = (0..SESSIONS_KEPT + 20).map(|i| format!("{{\"id\":\"s{i}\",\"start\":{i}}}\n{{\"id\":\"s{i}\",\"end\":{i}}}\n")).collect();
        std::fs::write(&path, all).unwrap();
        log_session(&json!({"id": "s519", "comparison": 1}));  // a session that is on record already
        let text = std::fs::read_to_string(&path).unwrap();
        assert_eq!(text.lines().count(), 2 * SESSIONS_KEPT + 1);
        assert!(text.starts_with("{\"id\":\"s20\",\"start\"") && text.contains("comparison"));
        assert_eq!(std::fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);
        assert_eq!(newest_sessions(&text, SESSIONS_KEPT), None);
    }

    #[test]
    fn game_scene_history_is_bounded_and_kept_when_damaged() {
        if !isolated("tests::game_scene_history_is_bounded_and_kept_when_damaged") { return; }
        let path = state_dir().join("game-scenes.json");
        let history = || serde_json::from_slice::<Vec<Value>>(&std::fs::read(&path).unwrap()).unwrap();
        for i in 0..101 {
            record_game_transition(json!({"n": i, "detail": "quote \" slash \\ line\n tab\t \u{1}"})).unwrap();
        }
        let events = history();
        assert_eq!(events.len(), 100);
        assert!(events.iter().enumerate().all(|(k, e)| e["n"] == k + 1), "newest 100, oldest first");
        assert_eq!(events[0]["detail"], "quote \" slash \\ line\n tab\t \u{1}");
        // Large events: the newest ones that fit in 256 KiB, still in order.
        let big = "\"".repeat(6000); // 12 KB once escaped
        for i in 0..40 { record_game_transition(json!({"n": 1000 + i, "detail": big})).unwrap(); }
        let bytes = std::fs::metadata(&path).unwrap().len();
        assert!(bytes <= MAX_PRESET_BYTES);
        let events = history();
        assert_eq!(events.last().unwrap()["n"], 1039);
        assert!(events.windows(2).all(|w| w[0]["n"].as_u64() < w[1]["n"].as_u64()));
        assert!(bytes + 12_100 > MAX_PRESET_BYTES, "no room left for one more large event");
        assert!(record_game_transition(json!({"detail": "x".repeat(MAX_PRESET_BYTES as usize)})).is_err());
        assert_eq!(std::fs::metadata(&path).unwrap().len(), bytes);
        // Damaged history: the write fails and the file is kept for diagnosis.
        std::fs::write(&path, b"[{\"n\": 1,").unwrap();
        assert!(record_game_transition(json!({"n": 2})).is_err());
        game_event("Game", "PRE", true, json!({}));
        assert_eq!(std::fs::read(&path).unwrap(), b"[{\"n\": 1,");
        let leftovers: Vec<_> = std::fs::read_dir(state_dir()).unwrap().filter_map(|e| e.ok())
            .filter(|e| e.file_name().to_string_lossy().ends_with(".tmp")).collect();
        assert!(leftovers.is_empty());
    }
}
