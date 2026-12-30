//! Root helper for the Home tab: set one platform profile on one handler.
//! Port of legion_profile_helper.py -- same JSON protocol:
//!   stdin:  {"profile": "<name>", "handler": "platform-profile-N" | null}
//!   stdout: {"ok": true, "profile": .., "effective": <read back>|null, "verified": bool, "readback_error"?} |
//!   optional "expect": "<profile>" refuses the write (code owner_changed / state_unknown) unless the handler still reads that.
//!           {"ok": false, "error": .., "partial": bool, "effective": <read back>|null}
//!
//! Home-tab device controls (fixed, whitelisted sysfs targets only):
//!   stdin:  {"device": "<key>", "value": "<v>"}
//!   keys:   charge_type            BAT*/charge_types (value must be one it offers)
//!           charge_end_threshold   BAT*/charge_control_end_threshold, 50 .. 100 (%)
//!           charge_behaviour       BAT*/charge_behaviour (value must be one it offers)
//!           fn_lock | camera_power | usb_charging   ideapad_acpi VPC*/<key>, "0"/"1"
//!           fan<N>_target          lenovo_wmi_other hwmon, 0 (= auto) .. fanN_max
//!           fan_fullspeed          "1"/"0": the EC's Full Speed flag (separate from
//!                                  fanN_target; survives reboots, e.g. set from
//!                                  Windows). Backends, first found wins:
//!                                  lenovo_wmi_other pwm1_enable (0 = full, 2 = auto),
//!                                  legion_laptop PNP0C09:*/fan_fullspeed (1/0),
//!                                  Lenovo WMAE feature 0x04020000 (EC FNST) via acpi_call
//!           kbd_backlight          white keyboard backlight (ideapad_laptop's LED
//!                                  platform::kbd_backlight), 0 .. max_brightness
//!   stdin:  {"wmae_toggle": "get"} | {"wmae_toggle": "set", "key": k, "on": bool}
//!           | {"wmae_toggle": "set_level", "key": k, "value": n, "mode": profile the sub-level is for}
//!           firmware switches, only those the machine reports (see legion_wmi):
//!           instant_boot_ac, instant_boot_usbpd, fnq_custom, flip_to_start (Lenovo WMAE /
//!           UEFI FBSWIF), super_key_lock, touchpad_lock, fan_cooling (GameZone), usb_charge_battery (VPC2004),
//!           power_led_sync (WMAE 0x06040000)
//!   stdin:  {"machine": "report"}   read-only: model, series, BIOS, WMI blocks, capability list
//!   stdin:  {"fan_fullspeed": "get"}
//!   stdout: {"ok": true, "on": bool, "backend": "pwm1_enable" | "fan_fullspeed" | "wmae"}
//!   stdout: {"ok": true, "device": .., "effective": ..} | {"ok": false, "error": ..}
//!
//! Fan watch (`--fan-guard`, long-running, held open by a GUI that guards a fixed fan speed):
//!   stdin:  "release" ends it without a write; stdin closing without that line (the GUI crashed or was
//!           killed) writes 0 to every fan target.
//!   stdout: {"ok": true, "armed": true}
//!
//! Custom-mode fan table (Legion 16AFR10H, via acpi_call; see centurion_helpers::fan_table):
//!   stdin:  {"fan_table": "get"} | {"fan_table": "set", "levels": [10 x 1..10, non-decreasing]}
//!   stdout: {"ok": true, "levels": [..], "fans": [{fan, sensor, rpm[10], temp[10]}], "fan_limits"?: [{id, name, min_rpm, max_rpm}]}
//!
//! Memory SPD (read-only, any DDR5 machine; see centurion_helpers::memory_spd):
//!   stdin:  {"memory": "spd"} | {"memory": "all"} (SPD + live UMC timings via ryzen_smu)
//!   stdin:  {"memory": "aod_get"}  BIOS DRAM timing overrides, read-only here (16AFR10H only);
//!           writes (aod_set / aod_restore) are in legion-firmware-helper
//!   stdout: {"ok": true, "modules": [{slot, part, speed_mts, tAA{ns,clk}, ...}]}
//!
//! Writes the per-handler class interface because the legacy
//! /sys/firmware/acpi/platform_profile store rejects "custom" (-EINVAL);
//! lenovo-wmi-gamezone registers it as a hidden choice on the class device.

use centurion_helpers::*;
use serde_json::{json, Value};
use std::io::{self, BufRead, Read};
use std::path::{Path, PathBuf};

const MAX_STDIN_BYTES: usize = 4 * 1024;
const PPROF_CLASS_DIR: &str = "/sys/class/platform-profile";
const LEGACY_PROFILE_PATH: &str = "/sys/firmware/acpi/platform_profile";

/// profile_names[] from drivers/acpi/platform_profile.c
const VALID_PROFILES: &[&str] = &[
    "low-power", "cool", "quiet", "balanced",
    "balanced-performance", "performance", "max-power", "custom",
];

fn valid_node(node: &str) -> bool {
    node.strip_prefix("platform-profile-")
        .map(|n| !n.is_empty() && n.len() <= 6 && n.bytes().all(|b| b.is_ascii_digit()))
        .unwrap_or(false)
}

fn explain(e: &io::Error, profile: &str, target: &Path) -> String {
    let t = target.display();
    match e.raw_os_error() {
        Some(libc::EOPNOTSUPP) => format!(
            "the driver behind {t} does not accept '{profile}'. On Lenovo models Custom \
             mode is exposed only by the lenovo-wmi-gamezone driver; check that it is loaded."),
        Some(libc::EINVAL) => format!(
            "'{profile}' was rejected as invalid by {t}. Writing 'custom' to the legacy \
             /sys/firmware/acpi/platform_profile always fails this way -- it has to go to \
             the per-handler class device instead."),
        Some(libc::EACCES) | Some(libc::EPERM) =>
            format!("permission denied writing {t} (helper is not root?)"),
        Some(libc::ENODEV) =>
            format!("{t} disappeared; the platform driver may have unbound."),
        _ => format!("write failed: {e}"),
    }
}

fn set_profile(node: Option<&str>, profile: &str, expect: Option<&str>) -> Value {
    if !VALID_PROFILES.contains(&profile) {
        return json!({"ok": false, "error": format!("'{profile}' is not a kernel profile name")});
    }

    if centurion_helpers::machine::requires_discovered_wmi() {
        let choices = match node {
            Some(n) if valid_node(n) => Path::new(PPROF_CLASS_DIR).join(n).join("choices"),
            None => PathBuf::from("/sys/firmware/acpi/platform_profile_choices"),
            _ => return json!({"ok":false,"error":"invalid profile handler"}),
        };
        if profile == "custom" || !read_trimmed(&choices).is_ok_and(|v| v.split_whitespace().any(|p| p == profile)) {
            return json!({"ok":false,"error":"NonGaming thermal profile unavailable on this handler"});
        }
    }
    let target: PathBuf = match node {
        Some(node) => {
            if !valid_node(node) {
                return json!({"ok": false, "error": "handler name has an unexpected shape"});
            }
            // Path rebuilt from a fixed prefix + a digits-only name.
            let target = Path::new(PPROF_CLASS_DIR).join(node).join("profile");
            if !target.exists() {
                return json!({"ok": false, "error": format!("no such platform-profile handler: {node}")});
            }
            match canonical_in_sysfs(&target) {
                Some(real) if real.file_name().is_some_and(|n| n == "profile") => real,
                _ => return json!({"ok": false, "error": "handler path resolves outside sysfs"}),
            }
        }
        None => {
            if profile == "custom" {
                return json!({"ok": false, "error":
                    "this kernel has no /sys/class/platform-profile interface, and the legacy \
                     platform_profile file cannot be set to 'custom'. Custom mode needs kernel \
                     6.14+ with the lenovo-wmi-gamezone driver loaded."});
            }
            PathBuf::from(LEGACY_PROFILE_PATH)
        }
    };

    // First-generation Custom mode: broken before a known BIOS release.
    if profile == "custom" {
        let bios = centurion_helpers::machine::bios();
        if let Some(min) = centurion_helpers::machine::custom_mode_needs_bios(&bios) {
            return json!({"ok": false, "error": format!(
                "Custom mode does not work on this board before BIOS {}{min} (installed: {}{:02}); update the BIOS first.",
                bios.prefix, bios.prefix, bios.version.unwrap_or(0))});
        }
    }

    // Ownership check, repeated here under the helper lock: an automatic caller names the profile it
    // saw when it decided to write. TLP, firmware or the user may have moved it since; then nothing is
    // written. sysfs has no compare-and-swap, so a change between this read and the write below cannot
    // be excluded -- this narrows the window to the helper itself, it does not close it.
    if let Some(refusal) = expectation_refusal(expect, read_trimmed(&target)) { return refusal; }

    // Firmware switching bugs on some boards (see machine::profile_detour):
    // pass through an intermediate mode the handler offers, then the target.
    let mut via = None;
    if let Ok(current) = read_trimmed(&target) {
        if let Some(mid) = centurion_helpers::machine::profile_detour(&centurion_helpers::machine::bios(), &current, profile) {
            let choices = target.parent().map(|d| d.join("choices"))
                .filter(|p| p.exists()).unwrap_or_else(|| PathBuf::from("/sys/firmware/acpi/platform_profile_choices"));
            let offered = read_trimmed(&choices).is_ok_and(|c| c.split_whitespace().any(|w| w == mid));
            if offered && sysfs_write(&target, mid.as_bytes()).is_ok() {
                std::thread::sleep(std::time::Duration::from_millis(500));
                via = Some(mid);
            }
        }
    }

    if let Err(e) = sysfs_write(&target, profile.as_bytes()) {
        // The detour write may already have moved the hardware: say where it is now, if readable.
        let now = read_trimmed(&target).ok().filter(|v| VALID_PROFILES.contains(&v.as_str()));
        return write_failed_report(&explain(&e, profile, &target), via, now);
    }

    // Firmware may land elsewhere (e.g. mode unavailable on battery):
    // report what is actually in effect.
    readback_report(profile, via, read_trimmed(&target))
}

/// `expect` = profile the caller observed before deciding to write. None -> no check (manual use).
/// A mismatch or an unreadable profile refuses the write; the caller must not roll back on it.
fn expectation_refusal(expect: Option<&str>, current: io::Result<String>) -> Option<Value> {
    let want = expect?;
    match current {
        Ok(cur) if cur == want => None,
        Ok(cur) => Some(json!({"ok": false, "code": "owner_changed", "effective": cur,
            "error": format!("platform profile is '{cur}', not the expected '{want}': another manager changed it; nothing written")})),
        Err(e) => Some(json!({"ok": false, "code": "state_unknown", "effective": null,
            "error": format!("current platform profile could not be read ({e}); nothing written")})),
    }
}

/// Result of a completed write. `effective` is only ever a profile name that was READ BACK from
/// the handler; a failed or unrecognisable readback gives `effective: null, verified: false` so
/// callers cannot mistake the requested name for the hardware state.
fn readback_report(profile: &str, via: Option<&str>, readback: io::Result<String>) -> Value {
    match readback {
        Ok(v) if VALID_PROFILES.contains(&v.as_str()) => json!({
            "ok": true, "profile": profile, "effective": v, "verified": true, "via": via}),
        Ok(v) => json!({
            "ok": true, "profile": profile, "effective": null, "verified": false, "via": via,
            "readback_error": format!("handler reported an unrecognised profile {:?}", v.chars().take(32).collect::<String>())}),
        Err(e) => json!({
            "ok": true, "profile": profile, "effective": null, "verified": false, "via": via,
            "readback_error": format!("profile written but could not be read back: {e}")}),
    }
}

/// The final write failed. If the intermediate detour step was written, the hardware may have
/// changed even though the request failed: report it (`partial`) instead of a clean failure.
fn write_failed_report(error: &str, via: Option<&str>, now: Option<String>) -> Value {
    json!({"ok": false, "error": error, "via": via, "partial": via.is_some(), "effective": now})
}

// ── device controls ─────────────────────────────────────────────────────────

const PSU_DIR: &str = "/sys/class/power_supply";
const IDEAPAD_DIR: &str = "/sys/bus/platform/drivers/ideapad_acpi";
const HWMON_DIR: &str = "/sys/class/hwmon";
const IDEAPAD_KEYS: &[&str] = &["fn_lock", "camera_power", "usb_charging"];

fn sorted_dir(dir: &str) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = std::fs::read_dir(dir).map(|r| r.flatten().map(|e| e.path()).collect()).unwrap_or_default();
    v.sort();
    v
}

/// "Fast Standard [Long_Life]" -> ["Fast", "Standard", "Long_Life"]
fn bracket_options(raw: &str) -> Vec<String> {
    raw.split_whitespace().map(|w| w.trim_matches(|c| c == '[' || c == ']').to_owned()).filter(|w| !w.is_empty()).collect()
}

fn fan_index(key: &str) -> Option<u32> {
    let n = key.strip_prefix("fan")?.strip_suffix("_target")?;
    (!n.is_empty() && n.len() <= 2 && n.bytes().all(|b| b.is_ascii_digit())).then(|| n.parse().ok()).flatten()
}

const LEGION_DRV_DIR: &str = "/sys/bus/platform/drivers/legion";
const LEDS_DIR: &str = "/sys/class/leds";

/// The white keyboard backlight as the kernel exposes it: an LED class device
/// named platform::kbd_backlight (ideapad_laptop drives it through the EC's
/// own KBLC / HALS interface, so the levels are whatever the firmware has).
fn kbd_backlight_led() -> Option<PathBuf> {
    let d = Path::new(LEDS_DIR).join("platform::kbd_backlight");
    (d.join("brightness").is_file() && d.join("max_brightness").is_file()).then_some(d)
}

/// Full Speed backend: (file, value to write for on, value for off).
fn fullspeed_target() -> Option<(PathBuf, &'static str, &'static str)> {
    for d in sorted_dir(HWMON_DIR) {
        if read_trimmed(&d.join("name")).ok().as_deref() == Some("lenovo_wmi_other") && d.join("pwm1_enable").is_file() {
            return Some((d.join("pwm1_enable"), "0", "2"));
        }
    }
    sorted_dir(LEGION_DRV_DIR).into_iter().map(|d| d.join("fan_fullspeed")).find(|f| f.is_file()).map(|f| (f, "1", "0"))
}

/// Resolves the target file and the literal to write (the UI-level value is
/// translated for backends with a different encoding).
fn device_write(key: &str, value: &str) -> Result<(PathBuf, String), String> {
    if key == "fan_fullspeed" {
        let on = match value { "1" => true, "0" => false, _ => return Err("fan_fullspeed takes 0 or 1".into()) };
        let (f, v_on, v_off) = fullspeed_target().ok_or(
            "no Full Speed interface: this kernel's lenovo_wmi_other has no pwm1_enable and legion_laptop is not loaded")?;
        return Ok((f, (if on { v_on } else { v_off }).to_owned()));
    }
    device_target(key, value).map(|f| (f, value.to_owned()))
}

/// Resolves the target file and validates the value against what that file accepts.
fn device_target(key: &str, value: &str) -> Result<PathBuf, String> {
    if key == "charge_type" {
        for d in sorted_dir(PSU_DIR) {
            let f = d.join("charge_types");
            if read_trimmed(&d.join("type")).ok().as_deref() != Some("Battery") || !f.is_file() { continue; }
            let opts = bracket_options(&read_trimmed(&f).map_err(|e| e.to_string())?);
            if !opts.iter().any(|o| o == value) { return Err(format!("'{value}' is not one of: {}", opts.join(", "))); }
            return Ok(f);
        }
        return Err("no battery exposes charge_types".into());
    }
    // Present only where a driver adds them (on Legion: lenovo_wmi_other's battery extension).
    if key == "charge_end_threshold" || key == "charge_behaviour" {
        let file = if key == "charge_behaviour" { "charge_behaviour" } else { "charge_control_end_threshold" };
        for d in sorted_dir(PSU_DIR) {
            let f = d.join(file);
            if read_trimmed(&d.join("type")).ok().as_deref() != Some("Battery") || !f.is_file() { continue; }
            if key == "charge_behaviour" {
                let opts = bracket_options(&read_trimmed(&f).map_err(|e| e.to_string())?);
                if !opts.iter().any(|o| o == value) { return Err(format!("'{value}' is not one of: {}", opts.join(", "))); }
            } else {
                let pct: u32 = value.parse().map_err(|_| "charge_end_threshold takes a percentage".to_string())?;
                if !(50..=100).contains(&pct) { return Err(format!("{pct}% is outside 50..100")); }
            }
            return Ok(f);
        }
        return Err(format!("no battery exposes {file}"));
    }
    if IDEAPAD_KEYS.contains(&key) {
        if value != "0" && value != "1" { return Err(format!("{key} takes 0 or 1")); }
        return sorted_dir(IDEAPAD_DIR).into_iter()
            .filter(|d| d.file_name().is_some_and(|n| n.to_string_lossy().starts_with("VPC")))
            .map(|d| d.join(key)).find(|f| f.is_file())
            .ok_or_else(|| format!("ideapad_acpi does not expose {key}"));
    }
    if key == "kbd_backlight" {
        let led = kbd_backlight_led().ok_or("no platform::kbd_backlight LED (ideapad_laptop not loaded, or an RGB keyboard)")?;
        let max: u32 = read_trimmed(&led.join("max_brightness")).ok().and_then(|v| v.parse().ok()).filter(|&m| (1..=10).contains(&m))
            .ok_or("the keyboard backlight LED reports no usable max_brightness")?;
        let v: u32 = value.parse().map_err(|_| "kbd_backlight takes a level number".to_string())?;
        if v > max { return Err(format!("level {v} is outside 0..{max}")); }
        return Ok(led.join("brightness"));
    }
    if let Some(n) = fan_index(key) {
        let rpm: i64 = value.parse().map_err(|_| "fan target must be an integer RPM".to_string())?;
        for d in sorted_dir(HWMON_DIR) {
            if read_trimmed(&d.join("name")).ok().as_deref() != Some("lenovo_wmi_other") { continue; }
            let f = d.join(key);
            if !f.is_file() { return Err(format!("{key} not present")); }
            let rd = |s: &str| read_trimmed(&d.join(format!("fan{n}_{s}"))).ok().and_then(|v| v.parse::<i64>().ok());
            // fanN_min is the EC's advertised floor, not a hard limit: requests below
            // it are passed through and the EC decides (it may clamp). Only the
            // ceiling and negatives are refused.
            let hi = rd("max").filter(|m| *m > 0).ok_or("fan maximum unavailable")?;
            if rpm < 0 || rpm > hi { return Err(format!("{rpm} RPM is outside 0..{hi} (0 = auto)")); }
            // 1..min would pin the fan below its lowest stable speed (or stop it)
            // while the EC's own curve is switched off by the manual target.
            if let Some(lo) = rd("min").filter(|&m| m > 0) {
                if rpm > 0 && rpm < lo { return Err(format!("{rpm} RPM is below this fan's minimum {lo} RPM (0 = auto)")); }
            }
            return Ok(f);
        }
        return Err("lenovo_wmi_other hwmon not found".into());
    }
    Err(format!("unknown device control '{key}'"))
}

/// Full Speed through WMAE, for kernels without a sysfs interface.
fn fullspeed_wmae(value: &str) -> Value {
    let on = match value { "1" => true, "0" => false, _ => return json!({"ok": false, "error": "fan_fullspeed takes 0 or 1"}) };
    let backend = centurion_helpers::legion_wmi::fan_fullspeed_backend().map(|(b, _)| b.name()).unwrap_or("wmae");
    match centurion_helpers::legion_wmi::fan_fullspeed_set(on) {
        Ok(now) => json!({"ok": true, "device": "fan_fullspeed", "effective": if now { "1" } else { "0" }, "backend": backend}),
        Err(e) => json!({"ok": false, "error": format!("no Full Speed interface in this kernel, and the firmware fallback failed: {e}")}),
    }
}

fn fullspeed_get() -> Value {
    if let Some((f, v_on, _)) = fullspeed_target() {
        let backend = f.file_name().and_then(|n| n.to_str()).unwrap_or("").to_owned();
        return match read_trimmed(&f) {
            Ok(v) => json!({"ok": true, "on": v == v_on, "backend": backend}),
            Err(e) => json!({"ok": false, "error": format!("{}: {e}", f.display())}),
        };
    }
    match centurion_helpers::legion_wmi::fan_fullspeed_backend() {
        Ok((b, on)) => json!({"ok": true, "on": on, "backend": b.name()}),
        Err(e) => json!({"ok": false, "error": e}),
    }
}

fn set_device(key: &str, value: &str) -> Value {
    if key == "fan_fullspeed" && fullspeed_target().is_none() { return fullspeed_wmae(value); }
    let (f, value) = match device_write(key, value) { Ok(x) => x, Err(e) => return json!({"ok": false, "error": e}) };
    let value = value.as_str();
    let Some(real) = canonical_in_sysfs(&f) else {
        return json!({"ok": false, "error": "target resolves outside sysfs"});
    };
    if let Err(e) = sysfs_write(&real, value.as_bytes()) {
        let why = match e.raw_os_error() {
            Some(libc::EOPNOTSUPP) | Some(libc::EINVAL) => format!("firmware rejected '{value}' ({e}); fan targets usually need the Custom profile"),
            Some(libc::EBUSY) => format!("device busy ({e})"),
            _ => format!("write failed: {e}"),
        };
        return json!({"ok": false, "error": why});
    }
    let mut effective = read_trimmed(&real).unwrap_or_default();
    if key == "fan_fullspeed" {
        // Report in UI terms (1 = full speed) whatever the backend encoding.
        effective = match (real.file_name().and_then(|n| n.to_str()), effective.as_str()) {
            (Some("pwm1_enable"), "0") | (Some("fan_fullspeed"), "1") => "1".into(),
            (Some(_), "") => effective,
            _ => "0".into(),
        };
    }
    json!({"ok": true, "device": key, "effective": effective})
}

fn run() -> Value {
    let req = match read_request(MAX_STDIN_BYTES) { Ok(v) => v, Err(e) => return e };
    let Some(obj) = req.as_object() else {
        return json!({"ok": false, "error": "payload must be a JSON object"});
    };
    match obj.get("memory").and_then(Value::as_str) {
        Some("spd") => return centurion_helpers::memory_spd::read_all(),
        Some("all") => return centurion_helpers::memory_spd::read_everything(),
        Some("aod_get") => return centurion_helpers::memory_spd::aod_get(),
        // BIOS variable writes: legion-firmware-helper (always password-protected).
        Some(op @ ("aod_set" | "aod_restore")) => return json!({"ok": false,
            "error": format!("{op} is handled by legion-firmware-helper (administrator password required)")}),
        Some(_) => return json!({"ok": false, "error": "'memory' must be one of spd, all, aod_get"}),
        None => {}
    }
    if let Some(op) = obj.get("machine") {
        return match op.as_str() {
            Some("report") => centurion_helpers::legion_wmi::device_report(),
            _ => json!({"ok": false, "error": "'machine' must be \"report\""}),
        };
    }
    // Writes wait for a running calibration (it measures under the power context it started with).
    let writes = obj.contains_key("device") || obj.contains_key("profile")
        || obj.get("fan_table").and_then(Value::as_str).is_some_and(|o| o != "get")
        || matches!(obj.get("wmae_toggle").and_then(Value::as_str), Some("set" | "set_level"));
    if needs_unlock(obj) { if let Some(r) = centurion_helpers::unlock::refuse(&req) { return r; } }
    if writes { if let Some(r) = centurion_helpers::refuse_during_calibration() { return r; } }
    // Handing the fans back to the EC (or Full Speed) is never held by a CO trial.
    let _hardware = match writes.then(|| if cooling_recovery(obj) { centurion_helpers::calctx::recovery_lock() }
                                         else { centurion_helpers::calctx::hardware_lock() }).transpose() {
        Ok(lock) => lock,
        Err(error) => return json!({"ok":false,"error":error}),
    };
    let _lock = match writes.then(|| centurion_helpers::helper_lock("legion-profile-helper")).transpose() { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    if writes { if let Some(r) = centurion_helpers::refuse_during_calibration() { return r; } }
    if let Some(op) = obj.get("fan_table") {
        return match op.as_str() {
            Some(op) => centurion_helpers::fan_table::handle(op, obj.get("levels")),
            None => json!({"ok": false, "error": "'fan_table' must be a string"}),
        };
    }
    if let Some(op) = obj.get("wmae_toggle") {
        return match op.as_str() {
            Some("get") => centurion_helpers::legion_wmi::wmae_toggles_get(),
            Some("set") => match (obj.get("key").and_then(Value::as_str), obj.get("on").and_then(Value::as_bool)) {
                (Some(k), Some(on)) => centurion_helpers::legion_wmi::wmae_toggle_set(k, on),
                _ => json!({"ok": false, "error": "'key' (string) and 'on' (bool) required"}),
            },
            Some("set_level") => match (obj.get("key").and_then(Value::as_str), obj.get("value").and_then(Value::as_i64)) {
                (Some(k), Some(v)) => centurion_helpers::legion_wmi::level_set(k, v, obj.get("mode").and_then(Value::as_str)),
                _ => json!({"ok": false, "error": "'key' (string) and 'value' (integer) required"}),
            },
            _ => json!({"ok": false, "error": "'wmae_toggle' must be \"get\", \"set\" or \"set_level\""}),
        };
    }
    if let Some(op) = obj.get("fan_fullspeed") {
        return match op.as_str() {
            Some("get") => fullspeed_get(),
            _ => json!({"ok": false, "error": "'fan_fullspeed' must be \"get\" (set it through 'device')"}),
        };
    }
    if let Some(dev) = obj.get("device") {
        return match (dev.as_str(), obj.get("value").and_then(Value::as_str)) {
            (Some(k), Some(v)) if !k.is_empty() && v.len() <= 32 => set_device(k, v),
            _ => json!({"ok": false, "error": "'device' and 'value' must be strings"}),
        };
    }
    let profile = match obj.get("profile").and_then(Value::as_str) {
        Some(p) if !p.is_empty() => p,
        _ => return json!({"ok": false, "error": "'profile' must be a non-empty string"}),
    };
    let node = match obj.get("handler") {
        None | Some(Value::Null) => None,
        Some(Value::String(s)) => Some(s.as_str()),
        Some(_) => return json!({"ok": false, "error": "'handler' must be a string or absent"}),
    };
    let expect = match obj.get("expect") {
        None | Some(Value::Null) => None,
        Some(Value::String(s)) if VALID_PROFILES.contains(&s.as_str()) => Some(s.as_str()),
        Some(_) => return json!({"ok": false, "error": "'expect' must be a kernel profile name or absent"}),
    };
    set_profile(node, profile, expect)
}

/// Cooling and firmware switches need the unlocked GUI (centurion_helpers::unlock): the fan table, a fan
/// target other than Auto, the firmware toggles, and turning the camera back on (a privacy switch: another program must not
/// undo it). The platform profile, battery charge mode, Fn lock, camera off, USB charging, keyboard backlight,
/// fan full speed and handing the fans back to the EC (the fan guard does that while the window is locked) do not.
fn needs_unlock(obj: &serde_json::Map<String, Value>) -> bool {
    let camera_on = obj.get("device").and_then(Value::as_str) == Some("camera_power")
        && obj.get("value").and_then(Value::as_str) != Some("0");
    obj.get("fan_table").and_then(Value::as_str).is_some_and(|o| o != "get")
        || matches!(obj.get("wmae_toggle").and_then(Value::as_str), Some("set" | "set_level"))
        || obj.get("device").and_then(Value::as_str).is_some_and(|d| fan_index(d).is_some() && !cooling_recovery(obj))
        || camera_on
}

/// Fan writes that only return control to the EC or raise cooling.
fn cooling_recovery(obj: &serde_json::Map<String, Value>) -> bool {
    match (obj.get("device").and_then(Value::as_str), obj.get("value").and_then(Value::as_str)) {
        (Some(d), Some("0")) if fan_index(d).is_some() => true,
        (Some("fan_fullspeed"), Some("1")) => true,
        _ => false,
    }
}

/// True when the GUI gave the watch up itself; false when its end of the pipe just closed.
fn released(mut input: impl BufRead) -> bool {
    loop {
        let mut line = Vec::new();
        // No message is longer; without a limit an endless line fills the memory of a root process.
        match input.by_ref().take(64).read_until(b'\n', &mut line) {
            Ok(1..=63) => if line == b"release\n" { return true; },
            _ => return false,
        }
    }
}

/// The GUI's temperature guard is a timer in its own process. This one outlives it: a fixed speed it
/// leaves behind goes back to the EC.
fn fan_guard() -> i32 {
    // The end of a session signals every process in it: this one goes only after the GUI's pipe has closed.
    for signal in [libc::SIGTERM, libc::SIGHUP, libc::SIGINT] { unsafe { libc::signal(signal, libc::SIG_IGN); } }
    emit(&json!({"ok": true, "armed": true}));
    if released(io::stdin().lock()) { return 0; }
    // A running calibration owns the fans.
    while centurion_helpers::refuse_during_calibration().is_some() { std::thread::sleep(std::time::Duration::from_secs(1)); }
    // Returning the fans is worth more than the lock: go on without one that cannot be had.
    let _hardware = centurion_helpers::calctx::recovery_lock();
    let _lock = centurion_helpers::helper_lock("legion-profile-helper");
    let mut failed = 0;
    for dir in sorted_dir(HWMON_DIR) {
        if read_trimmed(&dir.join("name")).ok().as_deref() != Some("lenovo_wmi_other") { continue; }
        for file in sorted_dir(dir.to_str().unwrap_or_default()) {
            let Some(key) = file.file_name().and_then(|n| n.to_str()) else { continue };
            if fan_index(key).is_some() && set_device(key, "0")["ok"] != true { failed += 1; }
        }
    }
    i32::from(failed > 0)
}

fn main() {
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--fan-guard")) {
        init();
        std::process::exit(fan_guard());
    }
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--machine-policy")) {
        centurion_helpers::emit(&centurion_helpers::machine::policy());
        return;
    }
    init();
    centurion_helpers::watchdog(120);
    std::process::exit(finish(run()));
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn node_shape() {
        assert!(valid_node("platform-profile-0"));
        assert!(valid_node("platform-profile-12"));
        assert!(!valid_node("platform-profile-"));
        assert!(!valid_node("platform-profile-1/../x"));
        assert!(!valid_node("../platform-profile-1"));
        assert!(!valid_node("platform-profile-1\n"));
    }
    #[test]
    fn only_an_explicit_release_keeps_the_fans() {
        assert!(released(&b"{\"fan_guard\":true}\nrelease\n"[..]));
        assert!(!released(&b"{\"fan_guard\":true}\n"[..]));
        assert!(!released(&b""[..]));
        let long = [vec![b'x'; 100], b"\nrelease\n".to_vec()].concat();
        assert!(!released(&long[..]), "a line longer than any message ends the watch");
    }
    #[test]
    fn device_keys() {
        assert_eq!(fan_index("fan1_target"), Some(1));
        assert_eq!(fan_index("fan12_target"), Some(12));
        assert_eq!(fan_index("fan_target"), None);
        assert_eq!(fan_index("fan1/../x_target"), None);
        assert_eq!(bracket_options("Fast Standard [Long_Life]"), vec!["Fast", "Standard", "Long_Life"]);
        assert!(set_device("../../etc", "1")["ok"] == false);
        assert!(set_device("fn_lock", "2")["error"].as_str().unwrap().contains("0 or 1"));
        assert!(set_device("fan1_target", "abc")["ok"] == false);
        assert!(set_device("fan_fullspeed", "2")["error"].as_str().unwrap().contains("0 or 1"));
    }
    #[test]
    fn rejects_unknown_profile() {
        let r = set_profile(None, "turbo", None);
        assert_eq!(r["ok"], false);
    }
    #[test]
    fn readback_failure_is_not_reported_as_requested_profile() {
        let r = readback_report("performance", None, Err(io::Error::from_raw_os_error(libc::ENODEV)));
        assert_eq!(r["ok"], true);
        assert_eq!(r["verified"], false);
        assert!(r["effective"].is_null());
        assert!(r["readback_error"].as_str().unwrap().contains("could not be read back"));
    }
    #[test]
    fn unrecognised_readback_is_unverified() {
        let r = readback_report("balanced", None, Ok("garbage".into()));
        assert_eq!(r["verified"], false);
        assert!(r["effective"].is_null());
        let r = readback_report("balanced", Some("quiet"), Ok(String::new()));
        assert_eq!(r["verified"], false);
    }
    #[test]
    fn verified_readback_reports_actual_profile() {
        let r = readback_report("performance", Some("balanced"), Ok("balanced".into()));
        assert_eq!(r["verified"], true);
        assert_eq!(r["effective"], "balanced");
        assert_eq!(r["via"], "balanced");
    }
    #[test]
    fn failed_final_write_after_detour_is_partial() {
        let r = write_failed_report("boom", Some("balanced"), Some("balanced".into()));
        assert_eq!(r["ok"], false);
        assert_eq!(r["partial"], true);
        assert_eq!(r["effective"], "balanced");
        let r = write_failed_report("boom", None, None);
        assert_eq!(r["partial"], false);
        assert!(r["effective"].is_null());
    }
    #[test]
    fn expectation_blocks_foreign_change() {
        assert!(expectation_refusal(None, Ok("custom".into())).is_none());
        assert!(expectation_refusal(Some("balanced"), Ok("balanced".into())).is_none());
        let r = expectation_refusal(Some("balanced"), Ok("custom".into())).unwrap();
        assert_eq!(r["ok"], false);
        assert_eq!(r["code"], "owner_changed");
        assert_eq!(r["effective"], "custom");
        let r = expectation_refusal(Some("balanced"), Err(io::Error::from_raw_os_error(libc::EIO))).unwrap();
        assert_eq!(r["code"], "state_unknown");
        assert!(r["effective"].is_null());
    }
    #[test]
    fn legacy_custom_refused() {
        let r = set_profile(None, "custom", None);
        assert!(r["error"].as_str().unwrap().contains("6.14+"));
    }

    // ── property tests ──────────────────────────────────────────────────────
    use proptest::prelude::*;

    proptest! {
        #![proptest_config(ProptestConfig { failure_persistence: None, ..ProptestConfig::default() })]

        /// Only "platform-profile-<1..6 digits>" is a valid node name: nothing that could
        /// climb out of the class directory or name another file.
        #[test]
        fn node_names_are_confined(s in prop_oneof![".{0,30}", "platform-profile-[0-9a-z./]{0,9}"]) {
            if valid_node(&s) {
                let n = s.strip_prefix("platform-profile-").expect("prefix");
                prop_assert!(!n.is_empty() && n.len() <= 6 && n.bytes().all(|b| b.is_ascii_digit()));
                prop_assert!(!s.contains('/') && !s.contains(".."));
            }
        }
    }
}

#[cfg(test)]
mod recovery_tests {
    use super::{cooling_recovery, needs_unlock};
    use serde_json::json;
    #[test]
    fn only_auto_or_full_speed_bypass_the_trial_hold() {
        let ok = |v: serde_json::Value| cooling_recovery(v.as_object().unwrap());
        assert!(ok(json!({"device": "fan1_target", "value": "0"})));
        assert!(ok(json!({"device": "fan_fullspeed", "value": "1"})));
        assert!(!ok(json!({"device": "fan1_target", "value": "1800"})));
        assert!(!ok(json!({"device": "fan_fullspeed", "value": "0"})));
        assert!(!ok(json!({"profile": "performance"})));
        assert!(!ok(json!({"fan_table": "set", "levels": [1,2,3,4,5,6,7,8,9,10]})));
        assert!(!ok(json!({"device": "kbd_backlight", "value": "0"})));
    }
    #[test]
    fn the_locked_window_can_only_return_the_fans() {
        let gated = |v: serde_json::Value| needs_unlock(v.as_object().unwrap());
        assert!(!gated(json!({"device": "fan1_target", "value": "0"})));
        assert!(!gated(json!({"device": "fan_fullspeed", "value": "1"})));
        for v in [json!("1800"), json!("00"), json!("-0"), json!(" 0"), json!(0), json!(null)] {
            assert!(gated(json!({"device": "fan1_target", "value": v})), "{v}");
        }
        assert!(gated(json!({"fan_table": "set", "levels": [1,2,3,4,5,6,7,8,9,10]})));
        assert!(gated(json!({"fan_table": "set", "device": "fan1_target", "value": "0"})));
        assert!(gated(json!({"wmae_toggle": "set", "device": "fan1_target", "value": "0"})));
        assert!(gated(json!({"device": "camera_power", "value": "1"})));
        assert!(!gated(json!({"device": "camera_power", "value": "0"})));
    }
}
