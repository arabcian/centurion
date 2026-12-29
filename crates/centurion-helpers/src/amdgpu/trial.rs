//! Per-device AMD GPU trial state. Only the privileged helper prepares and
//! persists the undo plan. The detached worker needs no GUI connection.

use super::*;
use std::io;
use std::os::unix::process::CommandExt;
use std::process::{Command, Stdio};

const SECONDS: i64 = 20;
const STATE_LIMIT: u64 = 64 * 1024;

#[derive(Serialize, Deserialize)]
struct Overdrive {
    before: OdTable,
    restore: Vec<String>,
    was_managed: bool,
}

#[derive(Serialize, Deserialize)]
struct Fan {
    file: String,
    before: Value,
    restore: Vec<String>,
}

#[derive(Serialize, Deserialize)]
pub(super) struct Rollback {
    od: Option<Overdrive>,
    cap_uw: Option<i64>,
    fan: Vec<Fan>,
    profile: Option<u32>,
    level: Option<String>,
}

#[derive(Serialize, Deserialize)]
struct Restored {
    field: String,
    state: String,
    detail: Option<String>,
}

fn put_all(card: &Card, file: &str, commands: &[String]) -> Result<(), String> {
    for command in commands {
        put(card, file, command)?;
    }
    Ok(())
}

fn current_profile(card: &Card) -> Option<(u32, String)> {
    parse_profiles(&read(card, "pp_power_profile_mode")?)
        .into_iter().find(|p| p.2).map(|p| (p.0, p.1))
}

fn current_fan(card: &Card, file: &str) -> Option<Value> {
    let raw = read(card, file)?;
    if file.ends_with("/fan_curve") {
        Some(json!(parse_fan_curve(&raw)?.0))
    } else {
        Some(json!(parse_fan_value(&raw)?.0))
    }
}

fn od_values(mut table: OdTable) -> OdTable {
    table.ranges.clear();
    table
}

fn od_settings(table: &OdTable) -> Map<String, Value> {
    let mut out = Map::new();
    if table.kind() == Kind::PerState {
        for (key, states) in [("sclk_states", &table.sclk), ("mclk_states", &table.mclk)] {
            if !states.is_empty() {
                out.insert(key.into(), json!(states.iter().map(|(_, mhz, mv)| (*mhz, *mv)).collect::<Vec<_>>()));
            }
        }
    } else {
        for (keys, states) in [
            (["sclk_min", "sclk_max"], &table.sclk),
            (["mclk_min", "mclk_max"], &table.mclk),
        ] {
            for (i, key) in keys.into_iter().enumerate() {
                if let Some((_, mhz, _)) = states.iter().find(|(idx, _, _)| *idx == i as u32) {
                    if key != "mclk_min" || table.kind() != Kind::Curve {
                        out.insert(key.into(), json!(mhz));
                    }
                }
            }
        }
        if !table.curve.is_empty() {
            out.insert("vddc_curve".into(), json!(table.curve.iter().map(|(_, mhz, mv)| (*mhz, *mv)).collect::<Vec<_>>()));
        }
        if let Some(value) = table.sclk_offset { out.insert("sclk_offset".into(), json!(value)); }
        if let Some(value) = table.voltage_offset { out.insert("voltage_offset".into(), json!(value)); }
    }
    out
}

impl Rollback {
    pub(super) fn capture(
        card: &Card, od: Option<&OdTable>, fan: &[(String, Vec<String>)],
        cap: bool, profile: bool, level: bool,
    ) -> Result<Self, String> {
        let od = od.map(|table| Overdrive {
            before: od_values(table.clone()),
            restore: od_commands(table, &od_settings(table)).unwrap_or_default(),
            was_managed: Path::new(&od_marker(card)).exists(),
        });
        let mut fans = Vec::new();
        for (file, _) in fan {
            let name = file.rsplit('/').next().ok_or("invalid fan attribute")?;
            let key = if name == "fan_curve" { "curve" } else {
                FAN_VALUES.iter().find(|(_, attribute)| *attribute == name)
                    .map(|(key, _)| *key).ok_or("invalid fan attribute")?
            };
            let before = current_fan(card, file).ok_or_else(|| format!("{file}: previous setting unavailable"))?;
            let restore = fan_commands(card, &Map::from_iter([(key.to_owned(), before.clone())]), false)
                .ok().and_then(|commands| commands.into_iter().next()).map_or_else(Vec::new, |(_, cmds)| cmds);
            fans.push(Fan { file: file.to_owned(), before, restore });
        }
        let cap_uw = if cap { Some(current_cap(card).ok_or("previous power limit unavailable")?) } else { None };
        let profile = if profile {
            let (index, name) = current_profile(card).ok_or("previous power profile unavailable")?;
            if name == "CUSTOM" {
                return Err("the active CUSTOM power profile cannot be restored by this helper".into());
            }
            Some(index)
        } else { None };
        let level = if level {
            Some(read_trimmed(&card.dev.join(LEVEL_FILE))
                .ok().filter(|value| PERF_LEVELS.contains(&value.as_str())).ok_or("previous performance level unavailable")?)
        } else { None };
        card.recheck()?;
        Ok(Self { od, cap_uw, fan: fans, profile, level })
    }

    fn restore(&self, card: &Card) -> Vec<Restored> {
        let mut results = Vec::new();
        let mut record = |field: &str, result: Result<bool, String>, defaulted: bool| {
            let (state, detail) = match result {
                Ok(true) => ("previous", None),
                Ok(false) if defaulted => ("driver_default", None),
                Ok(false) => ("unverified", Some("read back did not match the previous value".to_owned())),
                Err(error) => ("failed", Some(error)),
            };
            results.push(Restored { field: field.to_owned(), state: state.to_owned(), detail });
        };
        let owned_level = self.level.is_some() && tune_owns_level(card);
        let current_level = read_trimmed(&card.dev.join(LEVEL_FILE)).ok();
        let level = if owned_level {
            current_level.as_deref().filter(|value| PERF_LEVELS.contains(value))
        } else {
            self.level.as_deref()
        };
        if owned_level && level.is_none() {
            record("performance level", Err("Optimizations owns the level, but its live value is unavailable".into()), false);
        }
        if (self.od.is_some() || self.profile.is_some()) && level.is_some()
            && current_level.as_deref() != Some("manual")
        {
            if let Err(e) = put(card, LEVEL_FILE, "manual") {
                record("manual performance mode", Err(e), false);
            }
        }
        if let Some(od) = &self.od {
            let result = (|| {
                let file = "pp_od_clk_voltage";
                put(card, file, "r")?;
                put(card, file, "c")?;
                let matches = || {
                    let raw = read(card, file).ok_or("overdrive read back unavailable")?;
                    Ok::<bool, String>(od_values(parse_od(&raw)) == od.before)
                };
                if matches() != Ok(true) && !od.restore.is_empty() {
                    if let Err(error) = put_all(card, file, &od.restore).and_then(|()| put(card, file, "c")) {
                        let reset = put(card, file, "r").and_then(|()| put(card, file, "c"));
                        return Err(match reset {
                            Ok(()) => format!("{error}; reset to driver defaults"),
                            Err(reset) => format!("{error}; driver default reset also failed: {reset}"),
                        });
                    }
                }
                let matched = matches()?;
                if matched && od.was_managed {
                    crate::write_root_file(&od_marker(card), b"1\n")?;
                } else if matched || od.restore.is_empty() {
                    remove_state(&od_marker(card))?;
                }
                Ok(matched)
            })();
            record("overdrive", result, od.restore.is_empty());
        }
        if let Some(uw) = self.cap_uw {
            record("power limit", set_cap(card, uw).map(|()| current_cap(card) == Some(uw)), false);
        }
        for fan in self.fan.iter().rev() {
            let result = if current_fan(card, &fan.file).as_ref() == Some(&fan.before) {
                Ok(true)
            } else {
                let result = if fan.restore.is_empty() {
                    put(card, &fan.file, "r").and_then(|()| put(card, &fan.file, "c"))
                } else {
                    put_all(card, &fan.file, &fan.restore)
                };
                result.and_then(|()| {
                    let current = current_fan(card, &fan.file).ok_or("fan read back unavailable")?;
                    Ok(current == fan.before)
                })
            };
            record(&fan.file, result, fan.restore.is_empty());
        }
        if let Some(index) = self.profile {
            let result = put(card, "pp_power_profile_mode", &index.to_string())
                .map(|()| current_profile(card).is_some_and(|p| p.0 == index));
            record("power profile", result, false);
        }
        if let Some(level) = level {
            let matches = || read(card, LEVEL_FILE).is_some_and(|current| current.trim() == level);
            let result = if matches() { Ok(true) } else { put(card, LEVEL_FILE, level).map(|()| matches()) };
            if owned_level && self.level.as_deref() != Some(level) && result == Ok(true) {
                results.push(Restored {
                    field: "performance level".into(),
                    state: "managed".into(),
                    detail: Some(level.to_owned()),
                });
            } else {
                record("performance level", result, false);
            }
        }
        results
    }
}

/// Every field is back at its previous value, at the driver default, or under Optimizations' control.
/// Anything else ("failed", "unverified") is a rollback still awaiting recovery.
fn restore_settled(results: &[Restored]) -> bool {
    results.iter().all(|r| matches!(r.state.as_str(), "previous" | "driver_default" | "managed"))
}

impl Rollback {
    /// Keeps only the fields an earlier rollback did not settle, so a retry never rewrites one that is already back.
    /// A missing device or a failed switch to manual mode settled nothing: every remaining field stays.
    fn retain_pending(&mut self, results: &[Restored]) {
        let pending = |field: &str| results.iter().any(|r| (r.field == field || r.field == "device" || r.field == "manual performance mode")
            && !matches!(r.state.as_str(), "previous" | "driver_default" | "managed"));
        if !pending("overdrive") { self.od = None; }
        if !pending("power limit") { self.cap_uw = None; }
        self.fan.retain(|fan| pending(&fan.file));
        if !pending("power profile") { self.profile = None; }
        if !pending("performance level") { self.level = None; }
    }
}

#[derive(Serialize, Deserialize)]
struct Trial {
    id: String,
    owner: u32,
    path: PathBuf,
    incarnation: String,
    pci_id: String,
    deadline_ms: i64,
    backup: Rollback,
    restored: Option<Vec<Restored>>,
    #[serde(default)]
    resume: Option<Resume>,
}

// The root-owned approval is valid for one boot and one device incarnation.
// A pre-sleep observation is required; post alone must never replay stale state.
#[derive(Serialize, Deserialize)]
struct Resume {
    boot: String,
    path: PathBuf,
    incarnation: String,
    pci_id: String,
    settings: Map<String, Value>,
    observed: Value,
    armed: Option<String>,
}

fn approval_path(slot: &str) -> String { format!("/run/centurion/amdgpu-approved-{slot}.json") }

fn save_approval(path: &str, approval: &Resume) -> Result<(), String> {
    let bytes = serde_json::to_vec(approval).map_err(|e| e.to_string())?;
    if bytes.len() > STATE_LIMIT as usize { return Err("AMD GPU approval too large".into()); }
    crate::write_root_file(path, &bytes)
}

fn active(dev: &Path) -> bool {
    read_trimmed(&dev.join("power/runtime_status")).is_ok_and(|s| s == "active")
}

// No D-Bus activation or service start from a sleep hook. Conservatively
// defer even to PPD installations with the DPM action disabled while running.
fn owner_name(name: &str) -> bool {
    let name = name.strip_suffix(" (deleted)").unwrap_or(name);
    matches!(name, "lact" | "lact-daemon" | "power-profiles-" | "power-profiles-daemon"
        | "tuned" | "tuned-ppd" | "corectrl" | "corectrl_helper" | "tlp"
        | "asusctl" | "asusd" | "ryzenadj" | "amdgpu-clocks" | "radeon-profile"
        | "radeon-profile-daemon" | "radeon-profile-" | "gamemoded" | "centurion-gamemode")
}

fn external_owner() -> Result<bool, String> {
    let entries = std::fs::read_dir("/proc").map_err(|e| e.to_string())?;
    for entry in entries {
        let entry = entry.map_err(|e| e.to_string())?;
        if !entry.file_name().to_string_lossy().bytes().all(|b| b.is_ascii_digit()) { continue; }
        let path = entry.path();
        let name = match read_trimmed(&path.join("comm")) {
            Ok(name) => name,
            Err(e) if e.kind() == io::ErrorKind::NotFound => continue,
            Err(e) => return Err(e.to_string()),
        };
        if owner_name(&name) { return Ok(true); }
        // comm is limited to 15 bytes and can be renamed. Also inspect the
        // executable and service cgroup (including script-based daemons).
        match std::fs::read_link(path.join("exe")) {
            Ok(exe) if exe.file_name().is_some_and(|n| owner_name(&n.to_string_lossy())) => return Ok(true),
            Ok(_) => {},
            // Kernel threads and exited processes have no executable.
            Err(e) if e.kind() == io::ErrorKind::NotFound => {},
            Err(e) => return Err(e.to_string()),
        }
        match read_trimmed(&path.join("cgroup")) {
            Ok(groups) if groups.lines().any(|line| line.split('/').any(|part|
                part.strip_suffix(".service").is_some_and(owner_name))) => return Ok(true),
            Ok(_) => {},
            Err(e) if e.kind() == io::ErrorKind::NotFound => {},
            Err(e) => return Err(e.to_string()),
        }
    }
    Ok(false)
}

// A post-sleep difference is not proof of a driver reset. Permit replay only
// for the narrow controls with identifiable stock values. OD/fan defaults
// cannot be established non-destructively here, and apply() can reset OD even
// when only another control differs. Leave these approvals untouched on drift.
fn plausible_resume_reset(card: &Card, saved: &Resume, live: &Value) -> Result<(), String> {
    let expected = saved.observed.as_object().ok_or("invalid approved observations")?;
    let current = live.as_object().ok_or("invalid live observations")?;
    if expected.len() != current.len() || expected.keys().any(|k| !current.contains_key(k)) {
        return Err("GPU observation layout changed".into());
    }
    if expected.keys().any(|k| k == "od" || k.starts_with(FAN_DIR)) {
        return Err("OD/fan resume drift has no verified reset baseline".into());
    }
    for (key, before) in expected {
        let now = &current[key];
        if now == before { continue; }
        let stock = match key.as_str() {
            "level" => now.as_str() == Some("auto"),
            "profile" => now.get(1).and_then(Value::as_str) == Some("BOOTUP_DEFAULT"),
            "cap" => card.hwmon.as_ref().and_then(|hw| read_trimmed(&hw.join("power1_cap_default")).ok())
                .and_then(|v| v.parse::<i64>().ok()).is_some_and(|v| now.as_i64() == Some(v)),
            _ => false,
        };
        if !stock { return Err(format!("ambiguous GPU resume drift: {key}")); }
    }
    Ok(())
}

fn resume_allowed(card: &Card) -> Result<(), String> {
    if let Some(reason) = crate::bootguard::should_skip() { return Err(reason); }
    if crate::calibration_hold().is_some()
        || crate::calctx::recovery_exists(crate::calctx::SCENE_JOURNAL)
        || crate::calctx::recovery_exists("/run/centurion/calibrate-fan.json")
        || (crate::calctx::recovery_exists("/run/centurion/calibrate.json")
            && !crate::read_root_file("/run/centurion/calibrate.json", 8 << 20)
                .and_then(|s| serde_json::from_str::<Value>(&s).ok())
                .is_some_and(|v| v.as_array().is_some_and(|a| a.is_empty()))) {
        return Err("calibration or recovery pending".into());
    }
    if !active(&card.dev) { return Err("GPU is not runtime active".into()); }
    if tune_owns_level(card) || external_owner()? { return Err("another GPU settings owner is active".into()); }
    // An unreadable optimization journal cannot establish that the card is free.
    let state = "/run/centurion/tune/state.json";
    match std::fs::symlink_metadata(state) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => {},
        _ => {
            let v: Value = serde_json::from_str(&crate::read_root_file(state, 8 << 20)
                .ok_or("unreadable Optimizations state")?).map_err(|e| e.to_string())?;
            if !v["baseline"].is_array() { return Err("invalid Optimizations state".into()); }
        }
    }
    card.recheck()
}

// Observe only controls included in the approved request, plus the complete
// OD table when the helper would reset it. Profile names protect against
// driver-specific index changes. Never infer values from an absent readback.
const OD_KEYS: &[&str] = &["sclk_states", "mclk_states", "sclk_min", "sclk_max", "mclk_min", "mclk_max",
    "vddc_curve", "sclk_offset", "voltage_offset"];

fn observe(card: &Card, settings: &Map<String, Value>) -> Result<Value, String> {
    if !active(&card.dev) { return Err("GPU is not runtime active".into()); }
    let mut out = Map::new();
    if OD_KEYS.iter().any(|k| settings.contains_key(*k)) || Path::new(&od_marker(card)).exists() {
        let raw = read(card, "pp_od_clk_voltage").ok_or("OD readback unavailable")?;
        let table = parse_od(&raw);
        if od_settings(&table).is_empty() { return Err("OD readback empty".into()); }
        out.insert("od".into(), json!(od_values(table)));
    }
    if settings.contains_key("perf_level") || out.contains_key("od") || settings.contains_key("profile") {
        let level = read_trimmed(&card.dev.join(LEVEL_FILE)).map_err(|e| e.to_string())?;
        if !PERF_LEVELS.contains(&level.as_str()) { return Err("unknown performance level".into()); }
        out.insert("level".into(), json!(level));
    }
    if settings.contains_key("profile") {
        let (id, name) = current_profile(card).ok_or("profile readback unavailable")?;
        if name == "CUSTOM" { return Err("CUSTOM profile not replayable".into()); }
        out.insert("profile".into(), json!([id, name]));
    }
    if settings.contains_key("power_cap_w") {
        out.insert("cap".into(), json!(current_cap(card).ok_or("cap readback unavailable")?));
    }
    if let Some(fan) = settings.get("fan").and_then(Value::as_object) {
        for (key, file) in FAN_VALUES.iter().copied().chain([("curve", "fan_curve")]) {
            if fan.contains_key(key) {
                let rel = format!("{FAN_DIR}/{file}");
                out.insert(rel.clone(), current_fan(card, &rel).ok_or("fan readback unavailable")?);
            }
        }
    }
    card.recheck()?;
    Ok(Value::Object(out))
}

fn candidate(card: &Card, settings: &Map<String, Value>) -> Result<Resume, String> {
    resume_allowed(card)?;
    let boot = crate::bootguard::boot_id();
    if boot.is_empty() { return Err("boot identity unavailable".into()); }
    let observed = observe(card, settings)?;
    let mut replay = settings.clone();
    if let Some(od) = observed.get("od") {
        let table: OdTable = serde_json::from_value(od.clone()).map_err(|e| e.to_string())?;
        let actual = od_settings(&table);
        // A partial OD request resets the rest to stock. Do not infer that
        // those omitted controls are independently approved for replay.
        if OD_KEYS.iter().any(|key| settings.get(*key) != actual.get(*key)) {
            return Err("OD request does not match complete readback".into());
        }
    }
    if let Some(profile) = observed.get("profile") {
        if settings.get("profile") != profile.get(0) { return Err("profile readback mismatch".into()); }
    }
    if let Some(cap) = observed.get("cap") {
        if settings.get("power_cap_w").and_then(Value::as_f64).map(|w| (w * 1e6).round() as i64) != cap.as_i64() {
            return Err("cap readback mismatch".into());
        }
    }
    if let Some(fan) = settings.get("fan").and_then(Value::as_object) {
        for (key, file) in FAN_VALUES.iter().copied().chain([("curve", "fan_curve")]) {
            if let Some(want) = fan.get(key) {
                let normalized = want.as_bool().map(|b| json!(i64::from(b))).unwrap_or_else(|| want.clone());
                if observed.get(format!("{FAN_DIR}/{file}").as_str()) != Some(&normalized) { return Err("fan readback mismatch".into()); }
            }
        }
    }
    if let Some(level) = observed.get("level") {
        // Non-default profiles intentionally force manual, as in apply().
        let manual = observed.get("profile").is_some_and(|p| p[1] != "BOOTUP_DEFAULT");
        if manual && level != "manual" { return Err("profile requires manual mode".into()); }
        if !manual && settings.get("perf_level").is_some_and(|v| v != level) { return Err("level readback mismatch".into()); }
        replay.insert("perf_level".into(), level.clone());
    }
    // Only validated values matching live readback are replayed.
    Ok(Resume { boot, path: card.dev.clone(), incarnation: card.incarnation.clone(),
        pci_id: card.pci_id.clone(), settings: replay, observed, armed: None })
}

fn sleep_card(slot_name: &str, pre: bool, token: &str) -> Result<(), String> {
    use std::os::unix::{fs::OpenOptionsExt, io::AsRawFd};
    let lock_path = format!("/run/centurion/amdgpu-{slot_name}.lock");
    let lock = std::fs::OpenOptions::new().create(true).read(true).write(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(lock_path).map_err(|e| e.to_string())?;
    if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err("GPU operation busy".into());
    }
    let approval = approval_path(slot_name);
    let raw = crate::read_root_file(&approval, STATE_LIMIT).ok_or("invalid approval record")?;
    let mut saved: Resume = serde_json::from_str(&raw).map_err(|e| e.to_string())?;
    let was_armed = saved.armed.as_deref() == Some(token);
    // A late post must not clear a card that has already been armed for a newer cycle.
    if !pre && !was_armed { return Ok(()); }
    saved.armed = None;
    save_approval(&approval, &saved)?;
    if saved.boot.is_empty() || saved.boot != crate::bootguard::boot_id()
        || slot(&saved.path) != Some(slot_name) { return Err("stale GPU approval".into()); }
    let path = state_path(slot_name);
    if read_state(&path)?.is_some() { return Err("GPU trial or rollback record present".into()); }
    let dev = canonical_in_sysfs(&saved.path).filter(|p| *p == saved.path).ok_or("GPU missing")?;
    if !active(&dev) { return Err("GPU is not runtime active".into()); }
    let card = resolve_device(dev)?;
    if card.incarnation != saved.incarnation || card.pci_id != saved.pci_id { return Err("GPU identity changed".into()); }
    resume_allowed(&card)?;
    let live = observe(&card, &saved.settings)?;
    if pre {
        if live != saved.observed { return Err("GPU settings changed since confirmation".into()); }
        saved.armed = Some(token.to_owned());
        return save_approval(&approval, &saved);
    }
    if live == saved.observed { return Ok(()); }
    plausible_resume_reset(&card, &saved, &live)?;
    if let Some(profile) = saved.observed.get("profile") {
        let id = profile[0].as_u64().ok_or("invalid saved profile")?;
        let name = profile[1].as_str().ok_or("invalid saved profile")?;
        if !read(&card, "pp_power_profile_mode").is_some_and(|s| parse_profiles(&s).iter()
            .any(|p| u64::from(p.0) == id && p.1 == name)) { return Err("GPU profile layout changed".into()); }
    }
    let mut armed = None;
    let result = apply(&card, &saved.settings, |backup| {
        resume_allowed(&card)?;
        if observe(&card, &saved.settings)? != live { return Err("GPU state changed while preparing resume".into()); }
        let trial = Trial {
            id: read_trimmed(Path::new("/proc/sys/kernel/random/uuid")).map_err(|e| e.to_string())?,
            owner: 0, path: card.dev.clone(), incarnation: card.incarnation.clone(), pci_id: card.pci_id.clone(),
            deadline_ms: boot_ms()? + SECONDS * 1000, backup, restored: None, resume: None,
        };
        spawn_worker(slot_name, &trial)?;
        save_state(&path, &trial)?;
        armed = Some(trial);
        Ok(())
    }).and_then(|_| {
        if observe(&card, &saved.settings)? != saved.observed { return Err("resume readback differs from confirmation".into()); }
        Ok(())
    });
    match result {
        Ok(()) => { if armed.is_some() { remove_state(&path)?; } Ok(()) },
        Err(error) => {
            if let Some(mut trial) = armed { rollback(&path, &mut trial)?; }
            remove_state(&approval)?;
            Err(error)
        }
    }
}

pub fn sleep(pre: bool) -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 || std::env::var_os("PKEXEC_UID").is_some() {
        return Err("internal AMD GPU operation".into());
    }
    crate::secure_dir("/run/centurion")?;
    // Globally consume the cycle token before acquiring any lock. If either
    // hook is interrupted or busy, a subsequent cycle cannot reuse its token.
    const CYCLE: &str = "/run/centurion/amdgpu-sleep-cycle";
    let token = if pre {
        let token = read_trimmed(Path::new("/proc/sys/kernel/random/uuid")).map_err(|e| e.to_string())?;
        crate::write_root_file(CYCLE, token.as_bytes())?;
        token
    } else {
        let claimed = format!("{CYCLE}.{}", std::process::id());
        if !claim_sleep_cycle(Path::new(CYCLE), Path::new(&claimed))? { return Ok(()); }
        let token = crate::read_root_file(&claimed, 128);
        remove_state(&claimed)?;
        let Some(token) = token else { return Ok(()); };
        token
    };
    // Same lock used by tune-helper, so an Optimizations transaction cannot
    // start while we inspect ownership or replay. Card locks are nested below it.
    crate::secure_dir("/run/centurion/tune")?;
    use std::os::unix::{fs::OpenOptionsExt, io::AsRawFd};
    let tune = std::fs::OpenOptions::new().create(true).read(true).write(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open("/run/centurion/tune/lock")
        .map_err(|e| e.to_string())?;
    if unsafe { libc::flock(tune.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return Err("Optimizations transaction busy".into());
    }
    for entry in std::fs::read_dir("/run/centurion").map_err(|e| e.to_string())? {
        let entry = entry.map_err(|e| e.to_string())?;
        let name = entry.file_name();
        // A trial whose worker gave up (or was killed) is recovered by this root hook as well.
        if let Some(slot_name) = name.to_str().and_then(|n| n.strip_prefix("amdgpu-trial-")).and_then(|n| n.strip_suffix(".json")) {
            if slot(Path::new(slot_name)) == Some(slot_name) {
                if let Err(e) = recover_expired(slot_name) { crate::wlog::log("amdgpu trial", &format!("{slot_name}: {e}")); }
            }
            continue;
        }
        let Some(slot_name) = name.to_str().and_then(|n| n.strip_prefix("amdgpu-approved-")).and_then(|n| n.strip_suffix(".json")) else { continue };
        if slot(Path::new(slot_name)) != Some(slot_name) { continue; }
        if let Err(e) = sleep_card(slot_name, pre, &token) {
            crate::wlog::log("amdgpu sleep", &format!("{slot_name}: {e}"));
        }
    }
    Ok(())
}

/// An expired trial, or one whose rollback was incomplete, is rolled back (again) under its card lock.
fn recover_expired(slot_name: &str) -> Result<(), String> {
    use std::os::unix::{fs::OpenOptionsExt, io::AsRawFd};
    let lock = std::fs::OpenOptions::new().create(true).read(true).write(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(format!("/run/centurion/amdgpu-{slot_name}.lock"))
        .map_err(|e| e.to_string())?;
    if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 { return Err("GPU operation busy".into()); }
    let path = state_path(slot_name);
    match read_state(&path)? {
        Some(mut trial) if !settled(&trial) && (trial.restored.is_some() || boot_ms()? >= trial.deadline_ms) => rollback(&path, &mut trial),
        _ => Ok(()),
    }
}

// Claim the exact named cycle in one operation. Reading followed by removal can
// delete a newer pre hook's token or allow two post hooks to read the same one.
fn claim_sleep_cycle(cycle: &Path, claimed: &Path) -> Result<bool, String> {
    match std::fs::rename(cycle, claimed) {
        Ok(()) => Ok(true),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(e) => Err(format!("{}: {e}", cycle.display())),
    }
}

fn boot_ms() -> Result<i64, String> {
    let mut time = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    if unsafe { libc::clock_gettime(libc::CLOCK_BOOTTIME, &mut time) } != 0 {
        return Err(format!("cannot read boot clock: {}", io::Error::last_os_error()));
    }
    Ok(time.tv_sec * 1000 + time.tv_nsec / 1_000_000)
}

fn slot(path: &Path) -> Option<&str> {
    let name = path.file_name()?.to_str()?;
    let bytes = name.as_bytes();
    (bytes.len() == 12 && bytes.iter().enumerate().all(|(i, b)| match i {
        4 | 7 => *b == b':',
        10 => *b == b'.',
        _ => b.is_ascii_hexdigit(),
    })).then_some(name)
}

fn state_path(slot: &str) -> String { format!("/run/centurion/amdgpu-trial-{slot}.json") }

fn read_state(path: &str) -> Result<Option<Trial>, String> {
    match std::fs::symlink_metadata(path) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(format!("{path}: {e}")),
        Ok(_) => {}
    }
    let text = crate::read_root_file(path, STATE_LIMIT).ok_or("invalid AMD GPU trial state file")?;
    serde_json::from_str(&text).map(Some).map_err(|e| format!("invalid AMD GPU trial state: {e}"))
}

fn save_state(path: &str, trial: &Trial) -> Result<(), String> {
    let bytes = serde_json::to_vec(trial).map_err(|e| e.to_string())?;
    if bytes.len() > STATE_LIMIT as usize { return Err("AMD GPU trial state is too large".into()); }
    crate::write_root_file(path, &bytes)
}

fn remove_state(path: &str) -> Result<(), String> {
    match std::fs::remove_file(path) {
        Ok(()) => Ok(()),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(format!("{path}: {e}")),
    }
}

fn caller() -> Result<u32, String> {
    match std::env::var("PKEXEC_UID") {
        Ok(uid) => uid.parse().map_err(|_| "invalid pkexec caller".to_owned()),
        Err(std::env::VarError::NotPresent) => Ok(0),
        Err(e) => Err(e.to_string()),
    }
}

fn spawn_worker(slot: &str, trial: &Trial) -> Result<(), String> {
    let mut command = Command::new("/proc/self/exe");
    command.args(["--trial-worker", slot, &trial.id, &trial.deadline_ms.to_string()])
        .env_clear().current_dir("/")
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    // Match the tuning helper's detached guard: own session, independent of GUI stdio.
    unsafe { command.pre_exec(|| {
        if libc::setsid() < 0 { return Err(io::Error::last_os_error()); }
        Ok(())
    }); }
    command.spawn().map(|_| ()).map_err(|e| format!("could not start AMD GPU rollback worker: {e}"))
}

/// The trial is over and every field it changed is back (see restore_settled).
fn settled(trial: &Trial) -> bool { trial.restored.as_deref().is_some_and(restore_settled) }

/// The answer to a request that ended in a rollback. While fields are missing, the id lets its owner revert again.
fn rolled_back(trial: &Trial, error: &str, pending: bool) -> Value {
    json!({"ok": false, "error": error, "restored": trial.restored, "recovery_pending": pending,
           "trial": pending.then_some(&trial.id)})
}

fn rollback(path: &str, trial: &mut Trial) -> Result<(), String> {
    rollback_with(path, trial, |trial| {
        // A different device (or incarnation) at the slot is never written.
        let card = canonical_in_sysfs(&trial.path).filter(|p| *p == trial.path)
            .and_then(|p| resolve_device(p).ok())
            .filter(|card| card.incarnation == trial.incarnation && card.pci_id == trial.pci_id);
        match card {
            Some(card) => trial.backup.restore(&card),
            None => vec![Restored {
                field: "device".into(), state: "failed".into(),
                detail: Some("the original AMD GPU is no longer available".into()),
            }],
        }
    })
}

/// Ends the trial (once) and retries only the fields an earlier rollback left failed or unverified.
fn rollback_with(path: &str, trial: &mut Trial, restore: impl FnOnce(&Trial) -> Vec<Restored>) -> Result<(), String> {
    if settled(trial) { return Ok(()); }
    if let Some(previous) = &trial.restored { trial.backup.retain_pending(previous); }
    if let Some(name) = slot(&trial.path) {
        if let Err(e) = remove_state(&approval_path(name)) { crate::wlog::log("amdgpu resume", &e); }
    }
    let results = restore(trial);
    for result in &results {
        crate::wlog::log("amdgpu trial", &format!("{} {}: {} {}",
            trial.path.display(), result.field, result.state, result.detail.as_deref().unwrap_or("")));
    }
    trial.restored = Some(results);
    save_state(path, trial)
}

pub fn run_worker(slot_name: &str, id: &str, deadline: &str) -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 || std::env::var_os("PKEXEC_UID").is_some() {
        return Err("internal AMD GPU operation".into());
    }
    if slot(Path::new(slot_name)) != Some(slot_name) { return Err("invalid PCI slot".into()); }
    let deadline: i64 = deadline.parse().map_err(|_| "invalid GPU trial deadline")?;
    let until = libc::timespec {
        tv_sec: deadline / 1000,
        tv_nsec: (deadline % 1000) * 1_000_000,
    };
    loop {
        // An absolute CLOCK_BOOTTIME deadline includes time spent suspended.
        let result = unsafe {
            libc::clock_nanosleep(libc::CLOCK_BOOTTIME, libc::TIMER_ABSTIME, &until, std::ptr::null_mut())
        };
        match result {
            0 => break,
            libc::EINTR => continue,
            errno => return Err(format!("AMD GPU trial timer: {}", io::Error::from_raw_os_error(errno))),
        }
    }
    let path = state_path(slot_name);
    // A long operation on the card can hold its lock past helper_lock's 30 s: back off and try again
    // (each attempt with its own watchdog) instead of leaving the expired trial applied until the next
    // helper call. Every attempt rereads the record: a newer trial or a finished rollback ends the job.
    retry_locked(WORKER_LOCK_ATTEMPTS,
        || {
            crate::watchdog(120);
            Ok(read_state(&path)?.is_some_and(|t| t.id == id && t.deadline_ms == deadline && !settled(&t)))
        },
        || crate::helper_lock(&format!("amdgpu-{slot_name}")),
        |attempt, e| {
            crate::wlog::log("amdgpu trial", &format!("{slot_name}: {e}; retrying the rollback"));
            std::thread::sleep(std::time::Duration::from_secs(5 << attempt.min(3)));
        },
        |_lock| match read_state(&path)?.filter(|t| t.id == id && t.deadline_ms == deadline) {
            Some(mut trial) => rollback(&path, &mut trial),
            None => Ok(()),
        })
}

/// Runs `job` under the lock, retrying a busy lock up to `attempts` times while `still_needed` holds.
fn retry_locked<L>(
    attempts: u32,
    mut still_needed: impl FnMut() -> Result<bool, String>,
    mut lock: impl FnMut() -> Result<L, String>,
    mut pause: impl FnMut(u32, &str),
    job: impl FnOnce(L) -> Result<(), String>,
) -> Result<(), String> {
    for attempt in 0..attempts {
        if !still_needed()? { return Ok(()); }
        match lock() {
            Ok(held) => return job(held),
            Err(e) if attempt + 1 == attempts => return Err(e),
            Err(e) => pause(attempt, &e),
        }
    }
    Ok(())
}

/// Lock attempts of the rollback worker: about 30 s each plus a 5..40 s back-off, roughly ten minutes in all.
const WORKER_LOCK_ATTEMPTS: u32 = 8;

/// Every amdgpu card back to stock, for safe mode: it knows no card identity, and nothing in the request
/// chooses a value. A trial still waiting is reverted first.
fn stock_all() -> Result<Value, String> {
    let (mut cards, mut errors) = (0, Vec::new());
    for entry in std::fs::read_dir("/sys/class/drm").map_err(|e| e.to_string())?.flatten() {
        let Ok(card) = entry.file_name().into_string().map_err(|_| ()).and_then(|n| resolve(&n).map_err(|_| ())) else { continue };
        let Some(slot_name) = slot(&card.dev) else { continue };
        cards += 1;
        let run = || -> Result<(), String> {
            let _lock = crate::helper_lock(&format!("amdgpu-{slot_name}"))?;
            card.recheck()?;
            let path = state_path(slot_name);
            let existing = read_state(&path)?;
            if let Some(mut trial) = read_state(&path)?.filter(|t| !settled(t)) { rollback(&path, &mut trial)?; }
            remove_state(&approval_path(slot_name))?;
            reset(&card)?;
            if existing.is_some() { remove_state(&path)?; }
            Ok(())
        };
        if let Err(e) = run() { errors.push(format!("{slot_name}: {e}")); }
    }
    Ok(json!({"ok": errors.is_empty(), "cards": cards, "error": (!errors.is_empty()).then(|| errors.join("; "))}))
}

pub(super) fn handle(req: &Value) -> Result<Value, String> {
    if req["op"] == "stock_all" { return stock_all(); }
    let card = resolve(req["card"].as_str().ok_or("missing card")?)?;
    let slot_name = slot(&card.dev).ok_or("AMD GPU does not have a PCI slot identity")?;
    if req["device_path"].as_str().map(Path::new) != Some(card.dev.as_path())
        || req["incarnation"].as_str() != Some(card.incarnation.as_str())
        || req["pci_id"].as_str() != Some(card.pci_id.as_str())
    {
        return Err("AMD GPU identity changed; refresh the card list before writing".into());
    }
    let _lock = crate::helper_lock(&format!("amdgpu-{slot_name}"))?;
    card.recheck()?;
    let path = state_path(slot_name);
    let mut existing = read_state(&path)?;
    if let Some(trial) = &mut existing {
        if !settled(trial) && (trial.restored.is_some() || boot_ms()? >= trial.deadline_ms) {
            // Recover an expired trial even if its detached worker was stopped, and retry an incomplete rollback.
            rollback(&path, trial)?;
        }
    }
    match req["op"].as_str() {
        Some("apply") => {
            if existing.as_ref().is_some_and(|trial| trial.restored.is_none()) {
                return Err("another AMD GPU trial is awaiting confirmation".into());
            }
            // Its backup is the only record of the values before that trial: never overwrite it.
            if let Some(trial) = existing.as_ref().filter(|trial| !settled(trial)) {
                let error = "the previous AMD GPU trial could not be fully reverted; revert it again or reset the card to stock";
                if trial.owner != caller()? { return Err(error.into()); }
                return Ok(rolled_back(trial, error, true));
            }
            let settings = req["settings"].as_object().ok_or("missing GPU settings")?;
            let owner = caller()?;
            let mut armed = None;
            let resume_eligible = resume_allowed(&card).is_ok();
            let applied = apply(&card, settings, |backup| {
                let id = read_trimmed(Path::new("/proc/sys/kernel/random/uuid"))
                    .map_err(|e| format!("cannot create GPU trial id: {e}"))?;
                let trial = Trial {
                    id, owner, path: card.dev.clone(), incarnation: card.incarnation.clone(),
                    pci_id: card.pci_id.clone(),
                    deadline_ms: boot_ms()? + SECONDS * 1000, backup, restored: None, resume: None,
                };
                remove_state(&approval_path(slot_name))?;
                // The worker cannot read this record before we release the device lock.
                spawn_worker(slot_name, &trial)?;
                save_state(&path, &trial)?;
                armed = Some(trial);
                Ok(())
            });
            match (applied, armed) {
                (Ok(done), Some(mut trial)) => {
                    if resume_eligible {
                        trial.resume = candidate(&card, settings).ok();
                        // Failure to record a candidate must not compromise the existing undo journal.
                        if trial.resume.is_some() {
                            if let Err(e) = save_state(&path, &trial) { crate::wlog::log("amdgpu resume", &e); }
                        }
                    }
                    Ok(json!({"ok": true, "applied": done, "trial": trial.id, "deadline_ms": trial.deadline_ms}))
                },
                (Err(error), Some(mut trial)) => {
                    // A record that could not be saved still says "armed": the values may be back, the trial is not over.
                    Ok(match rollback(&path, &mut trial) {
                        Ok(()) => rolled_back(&trial, &error, !settled(&trial)),
                        Err(undo) => rolled_back(&trial, &format!("{error}; rollback: {undo}"), true),
                    })
                }
                (Err(error), None) => Err(error),
                (Ok(done), None) => Ok(json!({"ok": true, "no_changes": true, "applied": done})),
            }
        }
        Some("keep" | "revert") => {
            let mut trial = existing.ok_or("no matching AMD GPU trial")?;
            if req["trial"].as_str() != Some(trial.id.as_str())
                || trial.owner != caller()? || trial.incarnation != card.incarnation || trial.path != card.dev || trial.pci_id != card.pci_id
            {
                return Err("no matching AMD GPU trial".into());
            }
            if req["op"] == "keep" {
                if trial.restored.is_some() || boot_ms()? >= trial.deadline_ms {
                    rollback(&path, &mut trial)?;
                    return Ok(rolled_back(&trial, "the AMD GPU trial expired", !settled(&trial)));
                }
                let mut resume_approved = false;
                if req["resume"] == true {
                    if let Some(saved) = trial.resume.take() {
                        if resume_allowed(&card).is_ok() && observe(&card, &saved.settings).ok().as_ref() == Some(&saved.observed) {
                            // Save before deleting the undo journal; if deletion fails the
                            // pending journal prevents replay, and the worker can still undo.
                            resume_approved = save_approval(&approval_path(slot_name), &saved).is_ok();
                        }
                    }
                }
                remove_state(&path)?;
                return Ok(json!({"ok": true, "resume_approved": resume_approved}));
            }
            rollback(&path, &mut trial)?;
            let ok = settled(&trial);
            Ok(json!({"ok": ok, "restored": trial.restored, "recovery_pending": !ok,
                      "error": (!ok).then_some("some previous GPU settings could not be restored")}))
        }
        Some("reset") => {
            if existing.as_ref().is_some_and(|trial| trial.restored.is_none()) {
                return Err("revert or keep the pending AMD GPU trial before resetting".into());
            }
            remove_state(&approval_path(slot_name))?;
            let applied = reset(&card)?;
            // Back to stock is the explicit way out of an incomplete rollback: its record is no longer needed.
            if existing.as_ref().is_some_and(|trial| !settled(trial)) { remove_state(&path)?; }
            Ok(json!({"ok": true, "applied": applied}))
        }
        _ => Err("unknown AMD GPU operation".into()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn card(hwmon: Option<PathBuf>) -> Card {
        Card { dev: PathBuf::from("/nonexistent"), hwmon, incarnation: "1:2".into(), pci_id: "0x1002:0x1".into() }
    }
    fn saved(observed: Value) -> Resume {
        Resume { boot: "b".into(), path: PathBuf::from("/nonexistent"), incarnation: "1:2".into(), pci_id: "0x1002:0x1".into(),
                 settings: Map::new(), observed, armed: None }
    }

    #[test]
    fn post_claim_owns_one_cycle_without_removing_its_successor() {
        let root = std::env::temp_dir().join(format!("centurion-sleep-cycle-{}", std::process::id()));
        std::fs::create_dir(&root).unwrap();
        let cycle = root.join("cycle");
        let first = root.join("first");
        let second = root.join("second");
        std::fs::write(&cycle, "first-token").unwrap();
        assert!(claim_sleep_cycle(&cycle, &first).unwrap());
        assert!(!claim_sleep_cycle(&cycle, &second).unwrap());
        std::fs::write(&cycle, "second-token").unwrap();
        assert_eq!(std::fs::read_to_string(&first).unwrap(), "first-token");
        std::fs::remove_file(&first).unwrap();
        assert_eq!(std::fs::read_to_string(&cycle).unwrap(), "second-token");
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn resume_drift_is_accepted_only_back_to_identifiable_stock_values() {
        let s = saved(json!({"level": "high", "profile": [1, "3D_FULL_SCREEN"]}));
        assert!(plausible_resume_reset(&card(None), &s, &json!({"level": "high", "profile": [1, "3D_FULL_SCREEN"]})).is_ok());
        assert!(plausible_resume_reset(&card(None), &s, &json!({"level": "auto", "profile": [0, "BOOTUP_DEFAULT"]})).is_ok());
        // Drift to anything but the stock value is not a driver reset.
        assert!(plausible_resume_reset(&card(None), &s, &json!({"level": "low", "profile": [1, "3D_FULL_SCREEN"]})).is_err());
        assert!(plausible_resume_reset(&card(None), &s, &json!({"level": "high", "profile": [5, "COMPUTE"]})).is_err());
        // Layout changes never replay.
        assert!(plausible_resume_reset(&card(None), &s, &json!({"level": "auto"})).is_err());
        assert!(plausible_resume_reset(&card(None), &s, &json!({"level": "auto", "other": 1})).is_err());
        assert!(plausible_resume_reset(&card(None), &saved(json!([])), &json!([])).is_err());
    }

    #[test]
    fn od_and_fan_observations_never_replay() {
        let s = saved(json!({"od": {"sclk": 2000}, "level": "auto"}));
        assert!(plausible_resume_reset(&card(None), &s, &json!({"od": {"sclk": 500}, "level": "auto"})).is_err());
        let key = format!("{FAN_DIR}/fan_curve");
        let s = saved(json!({key.clone(): [1], "level": "auto"}));
        assert!(plausible_resume_reset(&card(None), &s, &json!({key: [2], "level": "auto"})).is_err());
    }

    #[test]
    fn power_cap_drift_needs_the_driver_default_as_evidence() {
        let hw = std::env::temp_dir().join(format!("centurion-amdgpu-resume-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&hw);
        std::fs::create_dir_all(&hw).unwrap();
        let s = saved(json!({"cap": 60_000_000}));
        assert!(plausible_resume_reset(&card(Some(hw.clone())), &s, &json!({"cap": 45_000_000})).is_err()); // no default file
        assert!(plausible_resume_reset(&card(None), &s, &json!({"cap": 45_000_000})).is_err());              // no hwmon
        std::fs::write(hw.join("power1_cap_default"), "45000000\n").unwrap();
        assert!(plausible_resume_reset(&card(Some(hw.clone())), &s, &json!({"cap": 45_000_000})).is_ok());
        assert!(plausible_resume_reset(&card(Some(hw.clone())), &s, &json!({"cap": 50_000_000})).is_err());
        std::fs::remove_dir_all(hw).unwrap();
    }

    fn trial_with(restored: Option<Vec<Restored>>) -> Trial {
        let fan = |file: &str| Fan { file: file.into(), before: json!(1), restore: Vec::new() };
        Trial {
            id: "t1".into(), owner: 0, path: PathBuf::from("/nonexistent"), incarnation: "1:2".into(), pci_id: "0x1002:0x1".into(),
            deadline_ms: 0, restored, resume: None,
            backup: Rollback { od: None, cap_uw: Some(60_000_000), fan: vec![fan("a/fan_curve"), fan("a/fan_target")],
                               profile: Some(1), level: Some("auto".into()) },
        }
    }
    fn row(field: &str, state: &str) -> Restored { Restored { field: field.into(), state: state.into(), detail: None } }

    #[test]
    fn incomplete_rollback_stays_pending_and_retries_only_its_failed_fields() {
        let dir = std::env::temp_dir().join(format!("centurion-amdgpu-trial-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("trial.json").display().to_string();
        let mut trial = trial_with(None);
        rollback_with(&path, &mut trial, |_| vec![row("power limit", "failed"), row("a/fan_curve", "previous"),
            row("a/fan_target", "unverified"), row("power profile", "previous"), row("performance level", "driver_default")]).unwrap();
        assert!(!settled(&trial));
        // The record survives on disk, so a new apply cannot replace the backup.
        // CI runs without root. Verify the ownership boundary independently of
        // serialization, then retry from the persisted record, not the in-memory copy.
        let mut trial: Trial = if unsafe { libc::geteuid() } == 0 {
            read_state(&path).unwrap().unwrap()
        } else {
            assert!(read_state(&path).is_err());
            serde_json::from_slice(&std::fs::read(&path).unwrap()).unwrap()
        };
        assert!(!settled(&trial));
        // Second rollback: only the failed and unverified fields are written again.
        let mut seen = None;
        rollback_with(&path, &mut trial, |t| {
            seen = Some((t.backup.cap_uw, t.backup.fan.iter().map(|f| f.file.clone()).collect::<Vec<_>>(), t.backup.profile, t.backup.level.clone()));
            vec![row("power limit", "previous"), row("a/fan_target", "previous")]
        }).unwrap();
        assert_eq!(seen, Some((Some(60_000_000), vec!["a/fan_target".to_owned()], None, None)));
        assert!(settled(&trial));
        // A settled rollback never writes again.
        rollback_with(&path, &mut trial, |_| panic!("settled rollback rewrote the card")).unwrap();
        // A missing device settled nothing: everything stays pending.
        let mut gone = trial_with(Some(vec![row("device", "failed")]));
        let mut kept = 0;
        rollback_with(&path, &mut gone, |t| { kept = t.backup.fan.len(); vec![row("device", "failed")] }).unwrap();
        assert_eq!((kept, gone.backup.cap_uw.is_some(), gone.backup.level.is_some()), (2, true, true));
        assert!(trial_with(Some(vec![row("performance level", "managed")])).restored.as_deref().is_some_and(restore_settled));
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn an_incomplete_rollback_is_answered_with_what_a_second_revert_needs() {
        let failed = trial_with(Some(vec![row("power limit", "failed")]));
        let reply = rolled_back(&failed, "write failed", !settled(&failed));
        assert_eq!((&reply["ok"], &reply["recovery_pending"], &reply["trial"]), (&json!(false), &json!(true), &json!("t1")));
        assert_eq!(reply["restored"][0]["field"], "power limit");
        let clean = trial_with(Some(vec![row("power limit", "previous")]));
        let reply = rolled_back(&clean, "write failed", !settled(&clean));
        assert_eq!((&reply["recovery_pending"], &reply["trial"]), (&json!(false), &Value::Null));
    }

    #[test]
    fn rollback_worker_retries_a_busy_lock_and_stops_for_a_newer_trial() {
        // The lock stays busy for two attempts (the card held past helper_lock's 30 s), then frees.
        let (mut tries, mut pauses, mut ran) = (0, Vec::new(), 0);
        retry_locked(8, || Ok(true), || { tries += 1; if tries < 3 { Err("busy".to_owned()) } else { Ok(()) } },
                     |a, _| pauses.push(a), |()| { ran += 1; Ok(()) }).unwrap();
        assert_eq!((tries, pauses, ran), (3, vec![0, 1], 1));
        // A newer trial replaced the record while the lock was busy: the old worker writes nothing.
        let (mut checks, mut ran) = (0, 0);
        retry_locked(8, || { checks += 1; Ok(checks == 1) }, || Err::<(), _>("busy".to_owned()), |_, _| {}, |()| { ran += 1; Ok(()) }).unwrap();
        assert_eq!((checks, ran), (2, 0));
        // Bounded: the last busy error is returned.
        assert_eq!(retry_locked(3, || Ok(true), || Err::<(), _>("busy".to_owned()), |_, _| {}, |()| Ok(())), Err("busy".to_owned()));
    }

    #[test]
    fn external_owner_names_cover_truncated_and_deleted_executables() {
        for n in ["lact", "power-profiles-", "power-profiles-daemon", "tlp", "corectrl_helper", "gamemoded", "lact (deleted)"] {
            assert!(owner_name(n), "{n}");
        }
        for n in ["", "lactx", "centurion", "bash", "tlp-stat"] { assert!(!owner_name(n), "{n}"); }
    }
}
