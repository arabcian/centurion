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

fn current_cap(card: &Card) -> Option<i64> {
    read_trimmed(&cap_path(card)?).ok()?.parse().ok()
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
            let restore = fan_commands(card, &Map::from_iter([(key.to_owned(), before.clone())]))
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

fn rollback(path: &str, trial: &mut Trial) -> Result<(), String> {
    if trial.restored.is_some() { return Ok(()); }
    let card = canonical_in_sysfs(&trial.path).filter(|p| *p == trial.path)
        .and_then(|p| resolve_device(p).ok())
        .filter(|card| card.incarnation == trial.incarnation && card.pci_id == trial.pci_id);
    let results = match card {
        Some(card) => trial.backup.restore(&card),
        None => vec![Restored {
            field: "device".into(), state: "failed".into(),
            detail: Some("the original AMD GPU is no longer available".into()),
        }],
    };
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
    crate::watchdog(120);
    let _lock = crate::helper_lock(&format!("amdgpu-{slot_name}"))?;
    let path = state_path(slot_name);
    if let Some(mut trial) = read_state(&path)?.filter(|t| t.id == id && t.deadline_ms == deadline) {
        rollback(&path, &mut trial)?;
    }
    Ok(())
}

pub(super) fn handle(req: &Value) -> Result<Value, String> {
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
        if trial.restored.is_none() && boot_ms()? >= trial.deadline_ms {
            // Recover an expired trial even if its detached worker was stopped.
            rollback(&path, trial)?;
        }
    }
    match req["op"].as_str() {
        Some("apply") => {
            if existing.is_some_and(|trial| trial.restored.is_none()) {
                return Err("another AMD GPU trial is awaiting confirmation".into());
            }
            let settings = req["settings"].as_object().ok_or("missing GPU settings")?;
            let owner = caller()?;
            let id = read_trimmed(Path::new("/proc/sys/kernel/random/uuid"))
                .map_err(|e| format!("cannot create GPU trial id: {e}"))?;
            let mut armed = None;
            let applied = apply(&card, settings, |backup| {
                let trial = Trial {
                    id, owner, path: card.dev.clone(), incarnation: card.incarnation.clone(),
                    pci_id: card.pci_id.clone(),
                    deadline_ms: boot_ms()? + SECONDS * 1000, backup, restored: None,
                };
                // The worker cannot read this record before we release the device lock.
                spawn_worker(slot_name, &trial)?;
                save_state(&path, &trial)?;
                armed = Some(trial);
                Ok(())
            });
            match (applied, armed) {
                (Ok(done), Some(trial)) => Ok(json!({
                    "ok": true, "applied": done, "trial": trial.id, "deadline_ms": trial.deadline_ms,
                })),
                (Err(error), Some(mut trial)) => {
                    rollback(&path, &mut trial).map_err(|undo| format!("{error}; rollback: {undo}"))?;
                    Ok(json!({"ok": false, "error": error, "restored": trial.restored}))
                }
                (Err(error), None) => Err(error),
                (Ok(_), None) => Err("AMD GPU trial was not armed".into()),
            }
        }
        Some("keep" | "revert") => {
            let mut trial = existing.ok_or("no matching AMD GPU trial")?;
            if req["trial"].as_str() != Some(trial.id.as_str())
                || trial.owner != caller()? || trial.incarnation != card.incarnation || trial.path != card.dev
            {
                return Err("no matching AMD GPU trial".into());
            }
            if req["op"] == "keep" {
                if trial.restored.is_some() || boot_ms()? >= trial.deadline_ms {
                    rollback(&path, &mut trial)?;
                    return Ok(json!({"ok": false, "error": "the AMD GPU trial expired", "restored": trial.restored}));
                }
                remove_state(&path)?;
                return Ok(json!({"ok": true}));
            }
            rollback(&path, &mut trial)?;
            Ok(json!({"ok": true, "restored": trial.restored}))
        }
        Some("reset") => {
            if existing.is_some_and(|trial| trial.restored.is_none()) {
                return Err("revert or keep the pending AMD GPU trial before resetting".into());
            }
            Ok(json!({"ok": true, "applied": reset(&card)?}))
        }
        _ => Err("unknown AMD GPU operation".into()),
    }
}
