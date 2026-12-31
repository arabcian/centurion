//! Measurement context of a calibration session, and the power context a scene sets.
//!
//! A knob's effect depends on what the firmware lets the CPU do: EPP and boost act differently
//! under a 45 W Quiet limit than under 130 W Performance, a locked fan changes how fast the die
//! heats, an undervolt changes the clock a temperature buys. centurion-calibrate records this context
//! with every session (`Calibration::contexts`); the model learns a knob's effect per context
//! (context pseudo-knobs, `ctx.*`), and autotune reads its decisions in the context the goal will
//! run in.
//!
//! `--scene NAME` measures in a scene's power context: its power profile, firmware limits and
//! fan mode are written before the session (directly through the same root helpers the GUI uses)
//! and put back afterwards; the scene's Optimizations preset is not applied - those knobs are
//! what is being measured. CPU/GPU curves are recorded, never changed by a calibration.

use serde_json::{json, Map, Value};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

/// Last Curve Optimizer state ryzen-co-helper applied (tmpfs: a reboot resets the SMU too).
pub const CO_STATE: &str = "/run/centurion/co-state.json";
/// The CO helper and calibration take this lock before arming a trial or a hold.
pub const CO_LOCK: &str = "ryzen-co-helper";

/// Preserve the existing CO lock inode and acquisition order used by
/// calibration and the rollback worker. Never hold this across user input.
/// Refuses while a Ryzen trial runs or its rollback is unverified: new hardware
/// state is not layered on an unknown curve. Recovery writes use `recovery_lock`.
pub fn hardware_lock() -> Result<std::fs::File,String> {
    let lock = crate::helper_lock(CO_LOCK)?;
    match std::fs::symlink_metadata(CO_TRIAL) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(lock),
        Err(e) => Err(format!("Cannot verify CO trial state: {e}")),
        Ok(_) => {
            let state=crate::read_root_file(CO_TRIAL,65536)
                .and_then(|s|serde_json::from_str::<serde_json::Value>(&s).ok());
            if trial_allows_hardware(state.as_ref()) { Ok(lock) }
            else {Err("Finish or revert the active Ryzen CO trial first (fan auto, Full Speed, stock CO reset and firmware restores stay available)".into())}
        }
    }
}

/// Same lock, without the trial hold: only for writes that return hardware to a
/// safe or recorded state (fan auto / Full Speed, CO reset, firmware restores).
pub fn recovery_lock() -> Result<std::fs::File,String> { crate::helper_lock(CO_LOCK) }

pub(crate) fn trial_allows_hardware(state: Option<&serde_json::Value>) -> bool {
    state.is_some_and(|v| v["restored"]["state"]=="original" && v["restored"]["rollback_verification"]=="verified")
}

pub const CO_TRIAL: &str = "/run/centurion/ryzen-co-trial.json";
/// Last Ryzen CO write whose live readback did not verify; the desktop session notifies it.
pub const CO_VERIFY_ALERT: &str = "/run/centurion/ryzen-co-verify-alert.json";
/// What `apply_scene_power` changed, for `restore` after an interrupted run.
pub const SCENE_JOURNAL: &str = "/run/centurion/calibrate-scene.json";
/// The Wi-Fi adapter a probe restarts, on record until it runs with the original setting again.
pub const WIFI_JOURNAL: &str = "/run/centurion/calibrate-wifi.json";
const HELPER_DIR: &str = match option_env!("CENTURION_HELPER_DIR") { Some(d) => d, None => "/usr/libexec/centurion" };

/// Firmware attributes recorded as context (read through sysfs; never woken, never written here).
const FW_ATTRS: &[&str] = &["ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt", "ppt_cpu_cl", "cpu_temp", "gpu_nv_ac_offset", "gpu_temp"];
/// GPU knobs behind WMI: read only while the dGPU is usable.
const GPU_KEYS: &[(&str, &str)] = &[("gpu_nv_ctgp", "ctgp"), ("gpu_nv_ppab", "boost_up"), ("gpu_nv_cpu_boost", "boost_down")];

fn fw_dir(attr: &str) -> Option<PathBuf> {
    std::fs::read_dir("/sys/class/firmware-attributes").ok()?.flatten()
        .map(|d| d.path().join("attributes").join(attr)).find(|d| d.join("current_value").is_file())
}
pub fn fw_read(attr: &str) -> Option<i64> { std::fs::read_to_string(fw_dir(attr)?.join("current_value")).ok()?.trim().parse().ok() }

/// The platform-profile node the GUI and centurion-gamemode use (Custom-capable first).
pub fn profile_node() -> Option<String> {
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

/// A named mode must have actually settled. An unchanged scene inherits the
/// effective mode. This checks mode identity only. Each target must also
/// pass advanced_key_allowed, including an inherited Custom mode.
pub fn advanced_mode(requested: &str, actual: Option<&str>) -> bool {
    matches!(actual, Some("low-power" | "cool" | "quiet" | "balanced" |
        "balanced-performance" | "performance" | "max-power" | "custom"))
        && (requested.is_empty() || actual == Some(requested))
}

// Keep in sync with RyzenAdvanced::keyAllowed. New SMU controls need
// explicit review before being made available in Custom.
const SHARED_KEYS: &[&str] = &["tdc", "edc", "shaper", "igpu", "fmax", "scalar"];
const FIRMWARE_KEYS: &[&str] = &["tctl", "ppt", "fast", "slow", "stapm"];

pub fn advanced_key_known(key: &str) -> bool {
    SHARED_KEYS.contains(&key) || FIRMWARE_KEYS.contains(&key)
}

pub fn advanced_key_allowed(mode: &str, key: &str) -> bool {
    advanced_mode(mode, Some(mode))
        && (SHARED_KEYS.contains(&key) || (mode != "custom" && FIRMWARE_KEYS.contains(&key)))
}

pub fn current_profile() -> Option<String> {
    let p = match profile_node() {
        Some(n) => PathBuf::from(format!("/sys/class/platform-profile/{n}/profile")),
        None => PathBuf::from("/sys/firmware/acpi/platform_profile"),
    };
    std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned()).filter(|s| !s.is_empty())
}

/// The context of this moment (root for the WMI/EC reads; without root those parts are null).
/// `fan_locked`: the session holds the EC fan at full speed itself.
pub fn capture(scene: Option<&str>) -> Value {
    let mut limits = Map::new();
    for a in FW_ATTRS { if let Some(v) = fw_read(a) { limits.insert((*a).into(), json!(v)); } }
    let root = unsafe { libc::geteuid() } == 0;
    if root && crate::dgpu_usable() {
        for (attr, key) in GPU_KEYS { if let Ok(v) = crate::legion_wmi::read_feature(key) { limits.insert((*attr).into(), json!(v)); } }
    }
    let fan = if root { crate::legion_wmi::fan_fullspeed_get().ok().map(|on| if on { "full" } else { "auto" }) } else { None };
    // No record since boot on AMD = the SMU's own zero offsets (a reboot resets both).
    let co = crate::read_root_file(CO_STATE, 64 * 1024).and_then(|s| serde_json::from_str::<Value>(&s).ok()).map(|v| v["state"].clone())
        .or_else(|| (crate::tune::cpu_vendor() == crate::tune::Vendor::Amd).then(|| json!("reset")));
    let (on_ac, adapter) = crate::power::adapter_context();
    let mut d = json!({
        "profile": current_profile(),
        "power": match on_ac { Some(true) => "ac", Some(false) => "battery", None => "?" },
        "limits": if limits.is_empty() { Value::Null } else { Value::Object(limits) },
        "fan": fan, "co": co,
    });
    if let Some(s) = scene { d["scene"] = json!(s); }
    // On a USB-C charger the firmware caps the power whatever the limits read (kept out of the
    // description on the barrel adapter, so the contexts of earlier sessions stay the same).
    if let Some(a) = adapter { d["adapter"] = json!(a); }
    d
}

/// The part of a context the CPU-GPU power coupling depends on: platform profile, power source, the
/// firmware's power limits (CPU PPT, GPU cTGP / Dynamic Boost) and a USB-C adapter. A coupling measured
/// in one of these is not evidence for another.
pub fn coupling_context(d: &Value) -> Value {
    json!({"profile": d["profile"], "power": d["power"], "limits": d["limits"], "adapter": d["adapter"]})
}

/// One line for logs and `--show`.
pub fn describe(d: &Value) -> String {
    let mut p = vec![format!("profile {}", d["profile"].as_str().unwrap_or("?")), format!("on {}", d["power"].as_str().unwrap_or("?"))];
    if let Some(l) = d["limits"].as_object() {
        let g = |k: &str| l.get(k).and_then(Value::as_i64).map(|v| v.to_string()).unwrap_or_else(|| "-".into());
        p.push(format!("PL1/PL2/PL3 {}/{}/{} W", g("ppt_pl1_spl"), g("ppt_pl2_sppt"), g("ppt_pl3_fppt")));
        if l.contains_key("ppt_cpu_cl") { p.push(format!("CPU CL {} W", g("ppt_cpu_cl"))); }
        if l.contains_key("gpu_nv_ctgp") { p.push(format!("cTGP {} W + boost {} W", g("gpu_nv_ctgp"), g("gpu_nv_ppab"))); }
    }
    if let Some(a) = d["adapter"].as_str() { p.push(a.to_owned()); }
    if let Some(f) = d["fan"].as_str() { p.push(format!("fan {f}")); }
    match &d["co"] { Value::Null => {}, v => p.push(format!("CPU curve {}", if v == "reset" { "0".to_owned() } else { v.to_string().chars().take(40).collect() })) }
    if let Some(s) = d["scene"].as_str() { p.push(format!("scene \"{s}\"")); }
    p.join(" · ")
}

/// Runs a root helper directly (we are root: no pkexec) with the calibration-owner mark, so the
/// helpers' calibration hold lets this process through.
pub fn run_helper(name: &str, req: &Value) -> Result<Value, String> {
    let exe = format!("{HELPER_DIR}/{name}");
    if !crate::trusted_path(Path::new(&exe)) {
        return Err(format!("{exe} is missing or not a root-owned helper (parent directories must not be writable)"));
    }
    let mut child = Command::new(&exe).env_clear().env("PATH", "/usr/bin:/bin:/usr/sbin:/sbin")
        .env("CENTURION_CALIBRATE_OWNER", std::env::var("CENTURION_CALIBRATE_OWNER").unwrap_or_else(|_| std::process::id().to_string()))
        .stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped()).spawn().map_err(|e| format!("{name}: {e}"))?;
    child.stdin.take().ok_or("no stdin")?.write_all(req.to_string().as_bytes()).map_err(|e| format!("{name}: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("{name}: {e}"))?;
    if !out.status.success() { return Err(format!("{name}: process failed ({})", out.status)); }
    let text = String::from_utf8_lossy(&out.stdout);
    text.lines().last().and_then(|l| serde_json::from_str::<Value>(l).ok())
        .ok_or_else(|| format!("{name}: {}", String::from_utf8_lossy(&out.stderr).trim()))
}

fn ok(v: &Value) -> Result<(), String> { if v["ok"] == true { Ok(()) } else { Err(v["error"].as_str().unwrap_or("failed").to_owned()) } }

/// The first line of /etc/passwd, as its fields, that `pick` takes.
pub fn passwd_find<T>(pick: impl Fn(&[&str]) -> Option<T>) -> Option<T> {
    passwd_find_in(&std::fs::read_to_string("/etc/passwd").ok()?, pick)
}

fn passwd_find_in<T>(passwd: &str, pick: impl Fn(&[&str]) -> Option<T>) -> Option<T> {
    passwd.lines().find_map(|l| pick(&l.split(':').collect::<Vec<_>>()))
}

/// Home directory of a user (passwd).
pub fn home_of(user: &str) -> Option<String> {
    passwd_find(|f| (f.len() >= 6 && (f[0] == user || f[2] == user)).then(|| f[5].to_owned()))
}

/// Name of a user id (passwd).
pub fn user_of(uid: &str) -> Option<String> {
    passwd_find(|f| (f.len() >= 3 && f[2] == uid).then(|| f[0].to_owned()))
}

pub fn valid_scene_name(name: &str) -> bool {
    !name.is_empty() && name.len() <= 64 && name.chars().all(|c| c.is_ascii_alphanumeric() || " _-.".contains(c)) && !name.starts_with('.')
}

/// Uid of a user name (or numeric uid string), from passwd.
fn uid_of(user: &str) -> Option<u32> {
    passwd_find(|f| (f.len() >= 3 && (f[0] == user || f[2] == user)).then(|| f[2].parse().ok()).flatten())
}

/// Uid and gid of a user name (or numeric uid string), from passwd.
fn ids_of(user: &str) -> Option<(u32, u32)> {
    passwd_find(|f| (f.len() >= 4 && (f[0] == user || f[2] == user)).then(|| Some((f[2].parse().ok()?, f[3].parse().ok()?))).flatten())
}

/// While alive, this thread's file-system checks (open, stat, path walk) run as the user, so a
/// symlinked `~/.config` or `scenes` pointing at something the user cannot read is refused by the
/// kernel instead of followed with root's rights. Restores root's fsuid/fsgid on drop.
struct FsAs { uid: libc::uid_t, gid: libc::gid_t }
impl FsAs {
    fn user(user: &str) -> Result<FsAs, String> {
        let (u, g) = ids_of(user).ok_or_else(|| format!("unknown user {user}"))?;
        // setfsgid first: after the uid change root can no longer change the gid.
        let gid = unsafe { libc::setfsgid(g) } as libc::gid_t;
        let uid = unsafe { libc::setfsuid(u) } as libc::uid_t;
        Ok(FsAs { uid, gid })
    }
}
impl Drop for FsAs {
    fn drop(&mut self) { unsafe { libc::setfsuid(self.uid); libc::setfsgid(self.gid); } }
}

/// A user's scene file (scenes are per user: ~/.config/centurion/scenes).
/// The file itself must not be a symlink (root reads it), and every directory on the way is
/// resolved with the user's own rights.
pub fn scene_file_for(user: &str, name: &str) -> Result<PathBuf, String> {
    if !valid_scene_name(name) { return Err(format!("invalid scene name '{name}'")); }
    let home = home_of(user).ok_or_else(|| format!("no home directory for {user}"))?;
    let p = Path::new(&home).join(".config/centurion/scenes").join(format!("{name}.json"));
    let _as_user = FsAs::user(user)?;
    if !std::fs::symlink_metadata(&p).is_ok_and(|m| m.is_file()) {
        return Err(format!("scene \"{name}\" not found or not a regular file ({})", p.display()));
    }
    Ok(p)
}

/// Reads and parses a user's scene as root: O_NOFOLLOW, regular file owned by that user (or
/// root), size-capped. The open fd is checked, so a swap after `scene_file_for` cannot redirect it.
pub fn read_scene_for(user: &str, name: &str) -> Result<Value, String> {
    use std::io::Read;
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
    const MAX: u64 = 1024 * 1024;
    let p = scene_file_for(user, name)?;
    let uid = uid_of(user).ok_or_else(|| format!("unknown user {user}"))?;
    let f = {
        let _as_user = FsAs::user(user)?;
        std::fs::OpenOptions::new().read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK).open(&p)
            .map_err(|e| format!("{}: {e}", p.display()))?
    };
    let m = f.metadata().map_err(|e| format!("{}: {e}", p.display()))?;
    if !m.is_file() || (m.uid() != uid && m.uid() != 0) || m.len() > MAX {
        return Err(format!("{}: not a regular file owned by {user} (or too large)", p.display()));
    }
    let mut s = String::new();
    (&f).take(MAX + 1).read_to_string(&mut s).map_err(|e| format!("{}: {e}", p.display()))?;
    serde_json::from_str(&s).map_err(|e| format!("{}: {e}", p.display()))
}

/// The scene-shaped power part of a scene (what `apply_scene_power` reads), for storing it
/// root-side at schedule time.
pub fn scene_power_part(scene: &Value) -> Value {
    let (profile, fw, fan) = scene_power(scene);
    json!({"platform_profile": profile, "firmware": fw, "fan_fullspeed": fan})
}

/// The scene file of the user who ran sudo.
pub fn scene_file(name: &str) -> Result<PathBuf, String> {
    if !valid_scene_name(name) { return Err(format!("invalid scene name '{name}'")); }
    let user = std::env::var("SUDO_USER").ok().filter(|u| !u.is_empty() && u != "root")
        .ok_or("--scene needs the scene owner's account: run it with sudo from that account")?;
    scene_file_for(&user, name)
}

// ── calibration at the next boot ─────────────────────────────────────────────

pub const BOOT_FLAG: &str = "/var/lib/centurion/calibrate-on-boot.json";
pub const BOOT_TAKEN: &str = "/var/lib/centurion/calibrate-on-boot.json.taken";
/// Size cap of the boot flag (it carries the scene's power part).
pub const BOOT_FLAG_MAX: u64 = 64 * 1024;
pub const BOOT_STATUS: &str = "/run/centurion/calibrate-status.json";
/// The one-shot boot service: added to the boot when a calibration is scheduled, removed again
/// by the service itself once it has taken the schedule (or when the schedule is cancelled).
pub const BOOT_SERVICE: &str = "centurion-calibrate-boot";

/// A boot calibration is scheduled or under way (the boot preset waits for it). The taken flag
/// counts only in the boot that took it: one left behind by a shutdown or crash mid-calibration
/// would otherwise hold the boot preset at every later boot (the boot service only starts when
/// the plain flag exists, so nothing would ever remove it).
pub fn boot_calibration_pending() -> bool {
    if Path::new(BOOT_FLAG).exists() { return true; }
    crate::read_root_file(BOOT_TAKEN, BOOT_FLAG_MAX).and_then(|s| serde_json::from_str::<serde_json::Value>(&s).ok())
        .is_some_and(|v| v["boot_id"].as_str() == Some(crate::bootguard::boot_id().as_str()))
}

/// Schedules (or cancels) a calibration at the next boot. `user`: whose scene `scene` is.
pub fn schedule_boot(on: bool, sessions: u64, budget: f64, scene: Option<&str>, user: Option<&str>, options: &Value) -> Result<String, String> {
    if !on {
        let _ = std::fs::remove_file(BOOT_FLAG);
        crate::tune::service_boot(BOOT_SERVICE, false);
        return Ok("boot calibration cancelled".into());
    }
    crate::caljob::option_args(options)?;
    let sessions = sessions.clamp(1, 12);
    let budget = budget.clamp(5.0, 60.0);
    // The scene's power part is copied into the root-owned flag now (the moment the request was
    // authorised): the boot run never re-reads the user's file, which may change after approval.
    let scene_pw = match scene {
        Some(sc) => {
            let u = user.ok_or("a scene needs its owner's account")?;
            Some(scene_power_part(&read_scene_for(u, sc)?))
        }
        None => None,
    };
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    let body = json!({"sessions": sessions, "budget": budget, "scene": scene, "user": user, "scene_power": scene_pw, "options": options, "t": now});
    crate::secure_dir(crate::defaults::DIR)?;
    crate::write_root_file(BOOT_FLAG, body.to_string().as_bytes())?;
    if !crate::tune::service_boot(BOOT_SERVICE, true) {
        let _ = std::fs::remove_file(BOOT_FLAG);
        return Err(format!("could not add the {BOOT_SERVICE} service to the boot (rc-update / systemctl)"));
    }
    Ok(format!("next boot: the boot preset and scenes are held, and {sessions} calibration session(s) of {budget:.0} min run once the machine is on AC and \
                nobody has touched it for 5 min (status: centurion-calibrate --status)"))
}

/// What a scene asks of the power context: (profile, firmware limits, fan full speed).
pub fn scene_power(scene: &Value) -> (Option<String>, Map<String, Value>, Option<bool>) {
    let profile = scene["platform_profile"].as_str().filter(|p| !p.is_empty() && p.len() <= 32).map(str::to_owned);
    let mut fw = scene["firmware"].as_object().cloned().unwrap_or_default();
    // Never written (fwattr-helper refuses them): an older scene that captured one is not an error.
    fw.retain(|k, _| !crate::FW_READ_ONLY.contains(&k.as_str()));
    (profile, fw, scene["fan_fullspeed"].as_bool())
}

/// The originals a scene's power context replaced.
fn snapshot(fw: &Map<String, Value>) -> Value {
    let mut lim = Map::new();
    for a in fw.keys() {
        if let Some((_, key)) = GPU_KEYS.iter().find(|(x, _)| x == a) {
            if crate::dgpu_usable() { if let Ok(v) = crate::legion_wmi::read_feature(key) { lim.insert(a.clone(), json!(v)); } }
        } else if let Some(key) = crate::legion_wmi::gpu_wmae_key(a) {  // PL1 tau: the kernel attribute may be missing
            if crate::legion_wmi::is_gpu_key(key) && !crate::dgpu_usable() { continue; }
            if let Ok(v) = crate::legion_wmi::read_feature(key) { lim.insert(a.clone(), json!(v)); }
        } else if let Some(v) = fw_read(a) { lim.insert(a.clone(), json!(v)); }
    }
    json!({"profile": current_profile(), "firmware": lim, "fan": crate::legion_wmi::fan_fullspeed_get().ok()})
}

fn write_power(profile: Option<&str>, fw: &Map<String, Value>, fan: Option<bool>) -> Vec<String> {
    let mut errs = Vec::new();
    // Fan first (as a scene does): the fans never spin up for the new profile and then drop again.
    if let Some(on) = fan {
        if let Err(e) = run_helper("legion-profile-helper", &json!({"device": "fan_fullspeed", "value": if on { "1" } else { "0" }})).and_then(|v| ok(&v)) { errs.push(format!("fan: {e}")); }
    }
    if let Some(p) = profile {
        if let Err(e) = run_helper("legion-profile-helper", &json!({"profile": p, "handler": profile_node()})).and_then(|v| ok(&v).and_then(|()| if v["verified"] == false { Err("written but not verified by readback".to_owned()) } else { Ok(()) })) { errs.push(format!("power profile {p}: {e}")); }
    }
    if !fw.is_empty() {
        if current_profile().as_deref() != Some("custom") {
            errs.push("firmware limits need the Custom power profile".into());
        } else {
            let (mut batch, mut wmi, mut cpu_wmi) = (Vec::new(), Map::new(), Map::new());
            for (attr, val) in fw {
                let Some(v) = val.as_i64() else { errs.push(format!("{attr}: invalid firmware value")); continue };
                if let Some((_, key)) = GPU_KEYS.iter().find(|(a, _)| a == attr) { wmi.insert((*key).into(), json!(v)); continue; }
                // fwattr-helper refuses a batch that mixes this one with kernel attributes.
                if let Some(key) = crate::legion_wmi::gpu_wmae_key(attr) {
                    if crate::legion_wmi::is_gpu_key(key) { &mut wmi } else { &mut cpu_wmi }.insert(key.into(), json!(v));
                    continue;
                }
                if let Some(d) = fw_dir(attr) { batch.push(json!({"path": d.join("current_value"), "value": v})); }
                else { errs.push(format!("{attr}: firmware target unavailable")); }
            }
            if !batch.is_empty() { if let Err(e) = run_helper("fwattr-helper", &Value::Array(batch)).and_then(|v| ok(&v)) { errs.push(format!("firmware limits: {e}")); } }
            if !cpu_wmi.is_empty() {
                if let Err(e) = run_helper("legion-gpu-helper", &json!({"op": "apply", "values": cpu_wmi})).and_then(|v| ok(&v)) { errs.push(format!("CPU limits: {e}")); }
            }
            if !wmi.is_empty() {
                if crate::dgpu_usable() {
                    if let Err(e) = run_helper("legion-gpu-helper", &json!({"op": "apply", "values": wmi})).and_then(|v| ok(&v)) { errs.push(format!("GPU limits: {e}")); }
                } else { errs.push("GPU firmware limits unavailable".into()); }
            }
        }
    }
    // The EC may reset the fan flag on a profile change.
    if let (Some(on), Some(_)) = (fan, profile) {
        if crate::legion_wmi::fan_fullspeed_get().ok() != Some(on) {
            if let Err(e) = run_helper("legion-profile-helper", &json!({"device": "fan_fullspeed", "value": if on { "1" } else { "0" }})).and_then(|v| ok(&v)) { errs.push(format!("fan: {e}")); }
        }
    }
    if let Some(p) = profile { if current_profile().as_deref() != Some(p) { errs.push("profile readback mismatch".into()); } }
    if let Some(on) = fan { if crate::legion_wmi::fan_fullspeed_get().ok() != Some(on) { errs.push("fan readback mismatch".into()); } }
    if !fw.is_empty() {
        let after = snapshot(fw);
        for (k, v) in fw { if after["firmware"].get(k) != Some(v) { errs.push(format!("{k}: firmware readback mismatch")); } }
    }
    errs
}

/// Writes a scene's power context, journaling the complete original first.
/// No mutation is attempted if a required baseline cannot be captured.
pub fn apply_scene_power(scene: &Value) -> Vec<String> {
    let (profile, fw, fan) = scene_power(scene);
    if profile.is_none() && fw.is_empty() && fan.is_none() { return vec!["the scene sets no power profile, firmware limits or fan mode".into()]; }
    if recovery_exists(SCENE_JOURNAL) { return vec!["scene recovery pending; restore first".into()]; }
    let orig = snapshot(&fw);
    if (profile.is_some() && orig["profile"].as_str().is_none()) || (fan.is_some() && orig["fan"].as_bool().is_none())
        || fw.iter().any(|(k,v)| v.as_i64().is_none() || orig["firmware"][k].as_i64().is_none()) {
        return vec!["scene original or target value unavailable; no write".into()];
    }
    if !fw.is_empty() && profile.as_deref().or_else(|| orig["profile"].as_str()) != Some("custom") {
        return vec!["firmware limits require a Custom scene".into()];
    }
    if let Err(e) = crate::secure_dir("/run/centurion").and_then(|_| crate::write_root_file(SCENE_JOURNAL, orig.to_string().as_bytes())) { return vec![e]; }
    write_power(profile.as_deref(), &fw, fan)
}

pub fn recovery_exists(path: &str) -> bool {
    !matches!(std::fs::symlink_metadata(path), Err(e) if e.kind() == std::io::ErrorKind::NotFound)
}

/// Puts back what `apply_scene_power` changed (no-op only when absent).
pub fn restore_scene_power() -> Vec<String> {
    if !recovery_exists(SCENE_JOURNAL) { return Vec::new(); }
    let Some(orig) = crate::read_root_file(SCENE_JOURNAL, 64 * 1024).and_then(|s| serde_json::from_str::<Value>(&s).ok()) else { return vec!["scene journal unreadable; retained".into()] };
    let Some(fw) = orig["firmware"].as_object() else { return vec!["scene journal schema invalid; retained".into()] };
    if fw.values().any(|v| v.as_i64().is_none()) || !(orig["profile"].is_null() || orig["profile"].is_string()) || !(orig["fan"].is_null() || orig["fan"].is_boolean()) {
        return vec!["scene journal schema invalid; retained".into()];
    }
    // Limits are only writable in Custom. Do not switch away while any
    // limit is still unrestored; retain the journal for an explicit retry.
    let mut errs = if fw.is_empty() { Vec::new() } else { write_power(None, fw, None) };
    if errs.is_empty() { errs.extend(write_power(orig["profile"].as_str(), &Map::new(), orig["fan"].as_bool())); }
    if errs.is_empty() { if let Err(e) = std::fs::remove_file(SCENE_JOURNAL) { errs.push(format!("scene journal: {e}")); } }
    errs
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn passwd_lines_are_taken_in_order_and_short_ones_reach_the_caller() {
        let text = "root:x:0:0:root:/root:/bin/sh\nshort:x\n\nada:x:1000:1000::/home/ada:/bin/sh\nada:x:1001:1001::/home/other:/bin/sh";
        let home = |user: &str| passwd_find_in(text, |f| (f.len() >= 6 && (f[0] == user || f[2] == user)).then(|| f[5].to_owned()));
        assert_eq!(home("ada").as_deref(), Some("/home/ada"));
        assert_eq!(home("1001").as_deref(), Some("/home/other"));
        assert_eq!(home("short"), None);
        assert_eq!(passwd_find_in(text, |f| (f.len() < 3).then(|| f[0].to_owned())).as_deref(), Some("short"));
    }
    #[test]
    fn scene_power_and_description() {
        let s = json!({"platform_profile": "custom", "firmware": {"ppt_pl1_spl": 80, "gpu_nv_ctgp": 150}, "fan_fullspeed": true, "tuning": {"profile": "x"}});
        let (p, fw, fan) = scene_power(&s);
        assert_eq!(p.as_deref(), Some("custom"));
        assert_eq!(fw.len(), 2);
        assert_eq!(fan, Some(true));
        let d = json!({"profile": "performance", "power": "ac", "limits": {"ppt_pl1_spl": 80, "ppt_pl2_sppt": 110, "ppt_pl3_fppt": 120}, "fan": "full", "co": "reset"});
        let t = describe(&d);
        assert!(t.contains("80/110/120") && t.contains("fan full") && t.contains("CPU curve 0"), "{t}");
        let mut cl = d.clone();
        cl["limits"]["ppt_cpu_cl"] = json!(70);
        assert!(describe(&cl).contains("CPU CL 70 W"));
        // ppt_cpu_cl is its own dimension: the ctx.limits id of earlier sessions (no field) stays the same.
        let dims = |d: &Value| crate::calib::Calibration::ctx_dims(d);
        let lim = |d: &Value| dims(d).into_iter().find(|(k, _)| k == "ctx.limits");
        assert_eq!(lim(&d), lim(&cl));
        assert!(dims(&cl).contains(&("ctx.cl".to_owned(), "70".to_owned())));
        assert!(!dims(&d).iter().any(|(k, _)| k == "ctx.cl"));
        assert!(scene_file("../x").is_err() && scene_file("").is_err());
    }
}

#[cfg(test)]
mod trial_hold_tests {
    use super::trial_allows_hardware;
    use serde_json::json;
    #[test]
    fn hold_follows_trial_state() {
        assert!(!trial_allows_hardware(None), "unreadable journal");
        assert!(!trial_allows_hardware(Some(&json!({"restored": null}))), "trial running");
        assert!(!trial_allows_hardware(Some(&json!({"restored": {"state":"unknown","rollback_verification":"failed"}}))));
        assert!(trial_allows_hardware(Some(&json!({"restored": {"state":"original","rollback_verification":"verified"}}))));
    }
}
