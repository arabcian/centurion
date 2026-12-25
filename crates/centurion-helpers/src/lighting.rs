//! Keyboard lighting (Spectrum per-key RGB, and the 4-zone RGB keyboard) — shared by
//! lighting-helper and centurion-gamemode.
//!
//! Read-only requests can run as the user. Writes and opening the live device require root.
//!
//! Request (one JSON object):
//!   {"op": "authorize"}                     -> {"ok"} (root only, no hardware access)
//!   {"op": "probe"}                         -> {"ok", "present"}
//!   {"op": "state", "profile"?: n, "cached_keymap_product"?: n}
//!       -> device state, keymap_product, key map (omitted for a matching cached product), profile effects
//!   {"op": "effects", "profile": n}         -> {"ok", "profile", "effects", "bytes"}
//!   {"op": "set", "profile"?, "brightness"?, "logo"?}
//!   {"op": "write", "profile": n, "effects": [..], "activate"?: bool}
//!       -> {"ok", "profile", "bytes", "written", "activated"}; a failed switch after a good write
//!          is {"ok": false, "written": true, "activated": false, "error"}
//!   {"op": "reset", "profile": n}           factory default for one profile
//!   {"op": "z4_probe"}                      -> {"ok", "present"}   4-zone RGB keyboard (048D:C9xx, 33-byte report)
//!   {"op": "z4_set", "effect": "off"|"static"|"breath"|"wave"|"smooth", "speed"?: 1..4,
//!    "brightness"?: 1..2, "colors"?: ["rrggbb" x4], "right_to_left"?: bool}
//!       the 4-zone controller is write-only: there is no state to read back
//!   {"op": "la_probe"}                      -> {"ok", "present", "node", "lamps", "min_update_us",
//!                                               "map": [[id, x_um, y_um, z_um, purposes, key_usage], ..],
//!                                               "color_modes": [[programmable, [r, g, b, intensity]], ..]}
//!       LampArray interface (usage page 0x59, 048D:C193 on the 16AFR10H)
//!   {"op": "la_restore"}                    -> {"ok", "present"}   autonomous mode back on (the stored effect),
//!       for a stream that died by SIGKILL; refused while a stream is running
//!   {"op": "la_fill", "color": "rrggbb", "seconds"?: 1..30 (default 5)} -> {"ok", "present", "lamps"}
//!       hardware test: every lamp one colour for `seconds`, then autonomous mode back on (RAM only)
//! `lighting-helper stream` (argument, no JSON request): host-driven frames on that interface, see `stream`.
//! Effect: {"type": 1..13, "speed": 0..3, "direction": 0..4, "clockwise": 0..2,
//!          "color_mode": 0..2, "colors": ["rrggbb", ..], "keys": [keycode, ..]}
//!
//! Every write goes to the controller's non-volatile profile store, so the
//! GUI only writes on an explicit Apply (never while dragging a slider).

use centurion_spectrum::{self as sp, lamparray::LampArray, Device, Effect, Rgb};
use serde_json::{json, Map, Value};
use std::io::{BufRead, Read};
use std::path::Path;
use std::sync::atomic::{AtomicI32, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

pub const MAX_REQUEST: usize = 16 * 1024;

fn err(e: sp::Error) -> Value {
    let denied = matches!(&e, sp::Error::Io(io) if io.kind() == std::io::ErrorKind::PermissionDenied);
    let mut v = json!({"ok": false, "error": e.to_string()});
    if denied {
        v["denied"] = json!(true);
        v["error"] = json!("no access to the keyboard's hidraw node (run it through pkexec)");
    }
    if matches!(e, sp::Error::NotFound) {
        v["present"] = json!(false);
    }
    v
}

fn small(v: &Value, key: &str, max: u8) -> Result<Option<u8>, String> {
    match v.get(key) {
        None | Some(Value::Null) => Ok(None),
        Some(x) => x.as_u64().filter(|n| *n <= max as u64).map(|n| Some(n as u8))
            .ok_or_else(|| format!("'{key}' must be an integer 0-{max}")),
    }
}

pub fn effect_to_json(e: &Effect) -> Value {
    json!({
        "type": e.kind, "speed": e.speed, "direction": e.direction, "clockwise": e.clockwise,
        "color_mode": e.color_mode,
        "colors": e.colors.iter().map(|c| c.to_string()).collect::<Vec<_>>(),
        "keys": e.keys,
    })
}

pub fn effect_from_json(v: &Value) -> Result<Effect, String> {
    let kind = small(v, "type", 13)?.filter(|k| *k >= 1).ok_or("effect 'type' must be 1-13")?;
    let colors = match v.get("colors") {
        None | Some(Value::Null) => Vec::new(),
        Some(Value::Array(a)) if a.len() <= 32 => a.iter()
            .map(|c| c.as_str().and_then(Rgb::parse_hex).ok_or("colour must be \"rrggbb\""))
            .collect::<Result<_, _>>()?,
        _ => return Err("'colors' must be an array of at most 32 colours".into()),
    };
    let keys = match v.get("keys") {
        Some(Value::Array(a)) if a.len() <= 255 => a.iter()
            .map(|k| k.as_u64().filter(|n| (1..=0xFFFF).contains(n)).map(|n| n as u16).ok_or("bad keycode"))
            .collect::<Result<Vec<_>, _>>()?,
        _ => return Err("'keys' must be an array of at most 255 keycodes".into()),
    };
    if keys.is_empty() {
        return Err("an effect needs at least one key".into());
    }
    Ok(Effect {
        kind,
        speed: small(v, "speed", 3)?.unwrap_or(0),
        direction: small(v, "direction", 4)?.unwrap_or(0),
        clockwise: small(v, "clockwise", 2)?.unwrap_or(0),
        color_mode: small(v, "color_mode", 2)?.unwrap_or(if colors.is_empty() { 0 } else { 2 }),
        colors,
        keys,
    })
}

fn profile_arg(req: &Value) -> Result<Option<u8>, String> { small(req, "profile", sp::MAX_PROFILE) }

fn effects_json(dev: &Device, profile: u8) -> Result<Value, sp::Error> {
    let fx = dev.read_effects(profile)?;
    Ok(json!({
        "profile": profile,
        "effects": fx.iter().map(effect_to_json).collect::<Vec<_>>(),
        "bytes": sp::encoded_len(&fx),
    }))
}

fn merge(mut a: Value, b: Value) -> Value {
    if let (Some(a), Value::Object(b)) = (a.as_object_mut(), b) { a.extend(b); }
    a
}

/// `profile` / `brightness` / `logo`, in that order (the profile switch
/// re-applies the profile's own brightness on some firmware).
fn set(dev: &Device, req: &Value) -> Result<Value, Value> {
    let bad = |m: String| json!({"ok": false, "error": m});
    let profile = profile_arg(req).map_err(bad)?;
    let brightness = small(req, "brightness", sp::MAX_BRIGHTNESS).map_err(bad)?;
    let logo = match req.get("logo") {
        None | Some(Value::Null) => None,
        Some(Value::Bool(b)) => Some(*b),
        _ => return Err(bad("'logo' must be true/false".into())),
    };
    if let Some(p) = profile { dev.set_profile(p).map_err(err)?; }
    if let Some(b) = brightness { dev.set_brightness(b).map_err(err)?; }
    if let Some(l) = logo { dev.set_logo(l).map_err(err)?; }
    Ok(json!({"ok": true, "profile": dev.profile().map_err(err)?,
              "brightness": dev.brightness().map_err(err)?, "logo": dev.logo().map_err(err)?}))
}

/// Parses a "z4_set" request into the 4-zone state (strict: every field typed and ranged).
pub fn zone4_state(req: &Value) -> Result<sp::zone4::State, String> {
    use sp::zone4::{Effect as Z, State, ZONES};
    let effect = req.get("effect").and_then(Value::as_str).and_then(Z::parse)
        .ok_or("'effect' must be one of off, static, breath, wave, smooth")?;
    let num = |key: &str, lo: u64, hi: u64, def: u8| -> Result<u8, String> {
        match req.get(key) {
            None | Some(Value::Null) => Ok(def),
            Some(x) => x.as_u64().filter(|n| (lo..=hi).contains(n)).map(|n| n as u8)
                .ok_or_else(|| format!("'{key}' must be an integer {lo}-{hi}")),
        }
    };
    let mut zones = [Rgb(0xFF, 0xFF, 0xFF); ZONES];
    match req.get("colors") {
        None | Some(Value::Null) => {}
        Some(Value::Array(a)) if a.len() == ZONES => {
            for (z, c) in zones.iter_mut().zip(a) {
                *z = c.as_str().and_then(Rgb::parse_hex).ok_or("'colors' entries must be \"rrggbb\"")?;
            }
        }
        Some(_) => return Err(format!("'colors' must be an array of {ZONES} \"rrggbb\" strings")),
    }
    let right_to_left = match req.get("right_to_left") {
        None | Some(Value::Null) => false,
        Some(Value::Bool(b)) => *b,
        Some(_) => return Err("'right_to_left' must be true/false".into()),
    };
    Ok(State { effect, speed: num("speed", 1, 4, 2)?, brightness: num("brightness", 1, 2, 2)?, zones, right_to_left })
}

fn handle_zone4(op: &str, req: &Value) -> Value {
    if op == "z4_probe" { return json!({"ok": true, "present": sp::zone4::present()}); }
    let st = match zone4_state(req) { Ok(s) => s, Err(m) => return json!({"ok": false, "error": m}) };
    match sp::zone4::apply(&st) {
        Ok(node) => json!({"ok": true, "node": node.display().to_string()}),
        Err(sp::Error::NotFound) => json!({"ok": false, "present": false, "error": "4-zone RGB keyboard (048D:C9xx) not found"}),
        Err(e) => err(e),
    }
}

pub fn administrator_required() -> Value {
    json!({"ok": false, "denied": true, "error": "administrator rights are required for keyboard lighting"})
}

pub fn handle(req: &Value) -> Value {
    handle_request(req, unsafe { libc::geteuid() } == 0)
}

fn handle_request(req: &Value, administrator: bool) -> Value {
    let op = req.get("op").and_then(Value::as_str).unwrap_or("");
    if matches!(op, "authorize" | "set" | "write" | "reset" | "z4_set" | "la_restore" | "la_fill") && !administrator {
        return administrator_required();
    }
    if matches!(op,"set"|"write"|"reset"|"z4_set"|"la_restore"|"la_fill") {
        if let Some(error) = crate::machine::rgb_firmware_controlled(crate::machine::info()) {
            return json!({"ok":false,"error":error});
        }
    }
    if op == "authorize" { return json!({"ok": true}); }
    if matches!(op, "z4_probe" | "z4_set") { return handle_zone4(op, req); }
    if op == "la_probe" { return la_probe(); }
    if op == "la_restore" { return la_restore(); }
    if op == "la_fill" { return la_fill(req); }
    if !matches!(op, "probe" | "state" | "effects" | "set" | "write" | "reset") {
        return json!({"ok": false, "error": format!("unknown op '{op}'")});
    }
    let dev = match Device::find() {
        Ok(d) => d,
        Err(sp::Error::NotFound) if op == "probe" => return json!({"ok": true, "present": false}),
        Err(e) => return err(e),
    };
    let run = || -> Result<Value, Value> {
        let bad = |m: String| json!({"ok": false, "error": m});
        match op {
            "probe" => Ok(json!({"ok": true, "present": true, "node": dev.path().display().to_string()})),
            "state" => {
                let active = dev.profile().map_err(err)?;
                let profile = profile_arg(req).map_err(bad)?.unwrap_or(active);
                let product = dev.path().file_name()
                    .and_then(|node| sp::hid_ids(&Path::new("/sys/class/hidraw").join(node)))
                    .filter(|&(vendor, product)| vendor == sp::VENDOR_ID && product != 0)
                    .map(|(_, product)| product);
                let mut base = json!({
                    "ok": true, "present": true, "node": dev.path().display().to_string(),
                    "active_profile": active, "brightness": dev.brightness().map_err(err)?,
                    "logo": dev.logo().map_err(err)?, "bytes_max": sp::REPORT_LEN,
                    "keymap_product": product,
                });
                if !product.is_some_and(|p| req["cached_keymap_product"].as_u64() == Some(u64::from(p))) {
                    let m = dev.keymap().map_err(err)?;
                    base["keymap"] = json!({"rows": m.rows, "cols": m.cols, "grid": m.grid, "extra": m.extra});
                }
                Ok(merge(base, effects_json(&dev, profile).map_err(err)?))
            }
            "effects" => {
                let p = profile_arg(req).map_err(bad)?.ok_or_else(|| bad("'profile' required".into()))?;
                Ok(merge(json!({"ok": true}), effects_json(&dev, p).map_err(err)?))
            }
            "set" => set(&dev, req),
            "write" => {
                let p = profile_arg(req).map_err(bad)?.ok_or_else(|| bad("'profile' required".into()))?;
                let list = req.get("effects").and_then(Value::as_array)
                    .filter(|a| a.len() <= 64).ok_or_else(|| bad("'effects' must be an array (max 64)".into()))?;
                let fx = list.iter().map(effect_from_json).collect::<Result<Vec<_>, _>>().map_err(bad)?;
                dev.write_effects(p, &fx).map_err(err)?;
                let activate = req.get("activate").and_then(Value::as_bool).unwrap_or(false);
                let activated = if activate { dev.set_profile(p).map_err(err) } else { Ok(()) };
                Ok(write_reply(p, sp::encoded_len(&fx), activate, activated))
            }
            "reset" => {
                let p = profile_arg(req).map_err(bad)?.ok_or_else(|| bad("'profile' required".into()))?;
                dev.reset_profile(p).map_err(err)?;
                Ok(json!({"ok": true, "profile": p}))
            }
            _ => unreachable!(),
        }
    };
    run().unwrap_or_else(|e| e)
}

/// The profile is stored even when switching to it fails: "written" lets the GUI keep the draft
/// as applied and retry only the switch.
fn write_reply(profile: u8, bytes: usize, activate: bool, activated: Result<(), Value>) -> Value {
    let base = json!({"profile": profile, "bytes": bytes, "written": true});
    match activated {
        Ok(()) => merge(json!({"ok": true, "activated": activate}), base),
        Err(e) => {
            let reason = e["error"].as_str().unwrap_or("unknown error").to_owned();
            merge(merge(e, base), json!({"ok": false, "activated": false,
                                         "error": format!("profile written, but activating it failed: {reason}")}))
        }
    }
}

fn la_err(e: sp::Error) -> Value {
    let missing = matches!(e, sp::Error::NotFound);
    let mut v = err(e);
    if missing { v["error"] = json!("LampArray lighting interface (USB 048D:C1xx, usage page 0x59) not found"); }
    v
}

fn la_probe() -> Value {
    let a = match LampArray::open() {
        Ok(a) => a,
        Err(sp::Error::NotFound) => return json!({"ok": true, "present": false}),
        Err(e) => return la_err(e),
    };
    if unsafe { libc::flock(a.raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return json!({"ok": false, "error": "the LampArray is in use"});
    }
    match a.lamps() {
        Ok(l) => json!({"ok": true, "present": true, "node": a.path().display().to_string(), "lamps": a.count(),
                        "min_update_us": a.min_update_us(),
                        "color_modes": l.iter().map(|lamp| (lamp.programmable, lamp.levels))
                            .collect::<std::collections::BTreeSet<_>>(),
                        "map": l.iter().map(|l| json!([l.id, l.x, l.y, l.z, l.purposes, l.key])).collect::<Vec<_>>()}),
        Err(e) => la_err(e),
    }
}

/// Autonomous mode back on. Takes the stream's lock first, so it never cuts into a live stream.
fn la_restore() -> Value {
    let a = match LampArray::open() {
        Ok(a) => a,
        Err(sp::Error::NotFound) => return json!({"ok": true, "present": false}),
        Err(e) => return la_err(e),
    };
    if unsafe { libc::flock(a.raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return json!({"ok": false, "error": "a lighting stream is running"});
    }
    match a.set_autonomous(true) {
        Ok(()) => json!({"ok": true, "present": true}),
        Err(e) => la_err(e),
    }
}

/// Every lamp one colour for a few seconds, then the stored effect again. `la_probe` never
/// writes colours and a one-frame `stream` restores the stored effect at EOF right after drawing,
/// so neither shows anything on the keyboard; this does.
fn la_fill(req: &Value) -> Value {
    let Some(c) = req.get("color").and_then(Value::as_str).and_then(Rgb::parse_hex) else {
        return json!({"ok": false, "error": "'color' must be \"rrggbb\""});
    };
    let secs = match req.get("seconds") {
        None | Some(Value::Null) => 5,
        Some(x) => match x.as_u64().filter(|n| (1..=30).contains(n)) {
            Some(n) => n,
            None => return json!({"ok": false, "error": "'seconds' must be an integer 1-30"}),
        },
    };
    let a = match LampArray::open() {
        Ok(a) => a,
        Err(sp::Error::NotFound) => return json!({"ok": true, "present": false}),
        Err(e) => return la_err(e),
    };
    if unsafe { libc::flock(a.raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return json!({"ok": false, "error": "a lighting stream is running"});
    }
    let lamps = match a.lamps() { Ok(l) => l, Err(e) => return la_err(e) };
    let mut restore = Restore(Some(&a));
    if let Err(e) = a.set_autonomous(false) { return la_err(e); }
    // HID Usage Tables §26.10.1: wait the minimum update interval before the first update.
    std::thread::sleep(Duration::from_micros(a.min_update_us().into()));
    if let Err(e) = a.show(&lamps, &vec![c; lamps.len()]) { return la_err(e); }
    std::thread::sleep(Duration::from_secs(secs));
    // Checked here rather than in the guard: a test that leaves the keyboard on the host's colours
    // must not report success.
    let back = a.set_autonomous(true);
    restore.0 = None;
    fill_reply(a.count(), back)
}

fn fill_reply(lamps: u16, restored: sp::Result<()>) -> Value {
    match restored {
        Ok(()) => json!({"ok": true, "present": true, "lamps": lamps}),
        Err(e) => {
            let reason = e.to_string();
            merge(la_err(e), json!({"present": true, "lamps": lamps, "restored": false,
                                    "error": format!("colour test shown, but the stored effect could not be switched back on: {reason}")}))
        }
    }
}

/// One frame line: "rrggbb" per lamp, in lamp-id order, no separators.
fn parse_frame(line: &str, lamps: usize) -> Result<Vec<Rgb>, String> {
    let s = line.trim();
    if s.len() != lamps * 6 || !s.is_ascii() {
        return Err(format!("frame must be {lamps} \"rrggbb\" colours ({} hex digits), got {}", lamps * 6, s.len()));
    }
    (0..lamps).map(|i| Rgb::parse_hex(&s[6 * i..6 * i + 6]).ok_or_else(|| format!("lamp {i}: not a hex colour"))).collect()
}

fn read_frame(reader: &mut impl BufRead, line: &mut Vec<u8>, lamps: usize) -> Option<Result<Vec<Rgb>, String>> {
    line.clear();
    // Six digits per lamp plus room for CRLF. A longer unterminated line is rejected.
    match reader.take((lamps * 6 + 2) as u64).read_until(b'\n', line) {
        Ok(0) => None,
        Ok(_) if line.len() == lamps * 6 + 2 && !line.ends_with(b"\n") => Some(Err("lighting frame exceeds size limit".into())),
        Ok(_) => Some(std::str::from_utf8(line).map_err(|e| format!("stdin: {e}")).and_then(|s| parse_frame(s, lamps))),
        Err(e) => Some(Err(format!("stdin: {e}"))),
    }
}

static STREAM_FD: AtomicI32 = AtomicI32::new(-1);

extern "C" fn stream_signal(sig: libc::c_int) {
    let fd = STREAM_FD.load(Ordering::SeqCst);
    if fd >= 0 { sp::lamparray::restore_autonomous_fd(fd); }
    unsafe { libc::_exit(128 + sig) }
}

/// Puts the controller back on its own (Spectrum) effect when the stream ends for any reason it can catch.
struct Restore<'a>(Option<&'a LampArray>);
impl Drop for Restore<'_> {
    fn drop(&mut self) {
        if let Some(array) = self.0 { let _ = array.set_autonomous(true); }
        STREAM_FD.store(-1, Ordering::SeqCst);
    }
}

/// `lighting-helper stream`: host-driven lighting on the LampArray interface. Writes one status
/// line ({"ok", "streaming", "lamps", "min_update_us"}, with `--layout` also "layout": [[id, x_um, y_um,
/// key_usage], ..]), then reads frames from stdin, one per line
/// (see `parse_frame`), and shows the newest one at most once per the controller's minimum update
/// interval (frames arriving faster are dropped, so the colours never lag behind). With `--pace` it asks for each
/// frame with a line {"ok", "due"} just before it can send one, so the writer draws it from its newest input
/// instead of handing over a frame that then waits. Nothing is written
/// to the controller's profile store. Ends at EOF or on a bad frame, with the final status line;
/// autonomous mode (the stored effect) comes back on return, on SIGTERM / SIGINT / SIGHUP / SIGPIPE,
/// and on abort (panics abort in release builds). Only SIGKILL leaves the lamps as last drawn.
pub fn stream(include_layout: bool, pace: bool) -> Value {
    if let Some(error)=crate::machine::rgb_firmware_controlled(crate::machine::info()) {
        return json!({"ok":false,"error":error});
    }
    if unsafe { libc::geteuid() } != 0 { return administrator_required(); }
    let a = match LampArray::open() { Ok(a) => a, Err(e) => return la_err(e) };
    if unsafe { libc::flock(a.raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return json!({"ok": false, "error": "another lighting stream is already running"});
    }
    let lamps = a.count() as usize;
    let interval = Duration::from_micros(a.min_update_us().into());
    let mut status = json!({"ok": true, "streaming": true, "lamps": lamps, "min_update_us": a.min_update_us()});
    if lamps > 1024 { return json!({"ok": false, "error": "unsupported LampArray size"}); }
    let positions = match a.lamps() {
        Ok(positions) => positions,
        Err(e) => return la_err(e),
    };
    // pkexec supplies the caller's UID. Keep the already-open LampArray descriptor
    // and discard administrator credentials before processing any frame data.
    match drop_stream_privileges() {
        Ok(user_stream) => status["user_stream"] = json!(user_stream),
        Err(e) => return json!({"ok": false, "error": format!("could not drop lighting stream privileges: {e}")}),
    }
    if pace { status["paced"] = json!(true); }
    if include_layout {
        status["layout"] = json!(positions.iter().map(|lamp| [u32::from(lamp.id), lamp.x, lamp.y, u32::from(lamp.key)]).collect::<Vec<_>>());
    }
    STREAM_FD.store(a.raw_fd(), Ordering::SeqCst);
    for sig in [libc::SIGTERM, libc::SIGINT, libc::SIGHUP, libc::SIGPIPE, libc::SIGABRT] {
        unsafe { libc::signal(sig, stream_signal as *const () as libc::sighandler_t); }
    }
    let mut restore = Restore(Some(&a));
    if let Err(e) = a.set_autonomous(false) { return la_err(e); }
    // HID Usage Tables §26.10.1 also requires this interval before the first
    // update after autonomous mode is disabled.
    let ready = Instant::now();
    crate::emit(&status);

    let shown = play(std::io::stdin(), &positions, Pacing::new(interval, ready), pace, |r| a.send(r), || crate::emit(&json!({"ok": true, "due": true})));
    if shown["ok"] == false { return shown; }
    if let Err(e) = a.set_autonomous(true) { return merge(la_err(e), json!({"frames": shown["frames"]})); }
    restore.0 = None;
    shown
}

/// Shows the frames read from `input` until it ends: `send` sends one report to the controller, `ask` asks for a frame.
fn play(input: impl std::io::Read + Send + 'static, positions: &[sp::lamparray::Lamp], mut pacing: Pacing, pace: bool,
        send: impl Fn(&[u8]) -> sp::Result<()>, ask: impl Fn()) -> Value {
    let lamps = positions.len();
    // Keep one latest frame even when the writer is faster than the controller.
    let latest = Arc::new((Mutex::new((None, false)), Condvar::new()));
    let reader = Arc::clone(&latest);
    std::thread::spawn(move || {
        let (state, changed) = &*reader;
        let mut input = std::io::BufReader::new(input);
        let mut line = Vec::new();
        while let Some(frame) = read_frame(&mut input, &mut line, lamps) {
            let bad = frame.is_err();
            state.lock().unwrap().0 = Some(frame);
            changed.notify_one();
            if bad { break; }
        }
        let mut slot = state.lock().unwrap();
        if slot.0.as_ref().is_some_and(Result::is_ok) { slot.0 = None; }
        slot.1 = true;
        changed.notify_one();
    });
    let (state, changed) = &*latest;
    let began = Instant::now();
    let (mut shown, mut updates, mut sent) = (0u64, 0u64, 0u64);
    let mut lamps_show = sp::lamparray::Shown::default();
    // The colours the lamps are on their way to, and whether the writer was asked for the next ones.
    let (mut colors, mut arrived, mut asked) = (Vec::new(), true, false);
    loop {
        let mut slot = state.lock().unwrap();
        if pace {
            // Nothing is asked for earlier; the writer's end is still noticed at once.
            let early = pacing.due().saturating_duration_since(Instant::now());
            (slot, _) = changed.wait_timeout_while(slot, early, |(frame, eof)| !*eof && !matches!(frame, Some(Err(_)))).unwrap();
            if slot.0.is_none() && !slot.1 && !asked {
                asked = true;
                drop(slot);
                ask();
                slot = state.lock().unwrap();
            }
        }
        // Lamps still on their way do not wait for a frame that may never come.
        let idle = |(frame, eof): &mut (Option<_>, bool)| frame.is_none() && !*eof;
        slot = if arrived {
            changed.wait_while(slot, idle).unwrap()
        } else {
            let patience = pacing.start().saturating_duration_since(Instant::now()).max(2 * DRAW_TIME);
            changed.wait_timeout_while(slot, patience, idle).unwrap().0
        };
        if slot.0.is_none() && slot.1 { break; }
        let remaining = pacing.start().saturating_duration_since(Instant::now());
        if !remaining.is_zero() {
            (slot, _) = changed.wait_timeout_while(slot, remaining, |(frame, eof)| !*eof && !matches!(frame, Some(Err(_)))).unwrap();
        }
        let frame = slot.0.take();
        if frame.is_none() && slot.1 { break; }
        drop(slot);
        match frame {
            Some(Ok(c)) => { colors = c; asked = false; shown += 1; }
            Some(Err(m)) => return json!({"ok": false, "error": m, "frames": shown}),
            None => {}
        }
        let started = Instant::now();
        let update = lamps_show.next(positions, &colors, pacing.budget()).and_then(|reports| {
            let Some((last, first)) = reports.split_last() else { return Ok((0, Duration::ZERO)); };
            first.iter().try_for_each(|r| send(r))?;
            let sending = started.elapsed();
            // The last report shows the frame: that is what may happen once per interval.
            std::thread::sleep(pacing.ready().saturating_duration_since(Instant::now()));
            let completing = Instant::now();
            send(last)?;
            Ok((reports.len(), sending + completing.elapsed()))
        });
        match update {
            Ok((reports, sending)) => {
                arrived = reports == 0;
                pacing.shown(Instant::now(), reports, sending);
                sent += reports as u64;
                updates += u64::from(reports > 0);
            }
            Err(e) => return merge(la_err(e), json!({"frames": shown})),
        }
    }
    // For the console: how fast this controller really is.
    json!({"ok": true, "frames": shown, "updates": updates, "updates_per_second": (updates as f64 / began.elapsed().as_secs_f64()).round(),
           "reports": sent, "report_ms": (pacing.report.as_secs_f64() * 1e4).round() / 10.0})
}

/// Sending one update may take this long (the controller's interval, where that is longer): about 13 reports of 3 ms, which
/// is every key at once.
const UPDATE_TIME: Duration = Duration::from_millis(40);
/// How long before it can send a frame the helper asks for it: the writer draws it and hands it over in this time.
const DRAW_TIME: Duration = Duration::from_millis(4);

/// When the next frame is asked for, sent and shown. The controller's minimum interval lies between two "update
/// complete" flags (HID Usage Tables §26.11), so the reports before the flag go out while it still runs.
struct Pacing {
    interval: Duration,
    last: Instant,
    /// How long a frame takes to send: the slowest of the recent ones, sinking slowly.
    sending: Duration,
    /// How long one report takes, on average.
    report: Duration,
}
impl Pacing {
    fn new(interval: Duration, now: Instant) -> Self { Pacing { interval, last: now, sending: Duration::ZERO, report: Duration::ZERO } }
    /// The earliest moment the next frame may be shown.
    fn ready(&self) -> Instant { self.last + self.interval }
    /// When sending has to start for the frame to be complete then.
    fn start(&self) -> Instant { self.last + self.interval.saturating_sub(self.sending) }
    fn due(&self) -> Instant { self.last + self.interval.saturating_sub(self.sending + DRAW_TIME) }
    /// How many reports fit into an update.
    fn budget(&self) -> usize {
        if self.report.is_zero() { return usize::MAX; }
        (UPDATE_TIME.max(self.interval).as_nanos() / self.report.as_nanos()).clamp(4, 1024) as usize
    }
    fn shown(&mut self, now: Instant, reports: usize, sending: Duration) {
        self.last = now;
        if reports > 0 {
            let one = sending / reports as u32;
            self.report = if self.report.is_zero() { one } else { (self.report * 7 + one) / 8 };
        }
        self.sending = sending.max(self.sending * 9 / 10);
    }
}

fn drop_stream_privileges() -> std::io::Result<bool> {
    let Some(owner) = std::env::var_os("PKEXEC_UID") else { return Ok(false); };
    let uid = owner.to_str().and_then(|s| s.parse::<libc::uid_t>().ok())
        .filter(|&uid| uid != libc::uid_t::MAX)
        .ok_or_else(|| std::io::Error::new(std::io::ErrorKind::InvalidInput, "invalid pkexec caller"))?;
    if uid == 0 { return Ok(false); }
    // The helper is still single-threaded here. Resolve the primary group using
    // the system account database and discard all supplementary groups.
    let user = unsafe { libc::getpwuid(uid) };
    if user.is_null() {
        return Err(std::io::Error::new(std::io::ErrorKind::NotFound, "pkexec caller has no local account"));
    }
    let gid = unsafe { (*user).pw_gid };
    if gid == 0 || gid == libc::gid_t::MAX {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput, "invalid primary group for lighting stream"));
    }
    unsafe {
        if libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0
            || libc::setgroups(0, std::ptr::null()) != 0
            || libc::setresgid(gid, gid, gid) != 0
            || libc::setresuid(uid, uid, uid) != 0
        {
            return Err(std::io::Error::last_os_error());
        }
    }
    Ok(true)
}

/// A scene's "lighting" object: {"profile"?, "brightness"?, "logo"?}.
/// Returns the request to send (op "set"), or None when it changes nothing.
/// `live_effect`: the scene also selects a live effect. Its brightness then only dims that stream (the GUI's
/// usesLiveLighting); it is no stored Spectrum write.
pub fn scene_request(v: &Value, live_effect: bool) -> Option<Value> {
    let o = v.as_object()?;
    let mut req = Map::new();
    req.insert("op".into(), json!("set"));
    for k in ["profile", "brightness", "logo"] {
        if live_effect && k == "brightness" { continue; }
        if let Some(x) = o.get(k).filter(|x| !x.is_null()) { req.insert(k.into(), x.clone()); }
    }
    (req.len() > 1).then_some(Value::Object(req))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn writes_require_an_administrator_before_device_access() {
        for op in ["authorize", "set", "write", "reset", "z4_set", "la_restore", "la_fill"] {
            assert_eq!(handle_request(&json!({"op": op, "profile": 2}), false), administrator_required(), "{op}");
        }
        assert_eq!(handle_request(&json!({"op": "authorize"}), true), json!({"ok": true}));
    }

    #[test]
    fn write_and_activation_are_reported_apart() {
        let ok = write_reply(3, 120, true, Ok(()));
        assert_eq!(ok, json!({"ok": true, "activated": true, "written": true, "profile": 3, "bytes": 120}));
        assert_eq!(write_reply(3, 120, false, Ok(()))["activated"], json!(false));
        let partial = write_reply(3, 120, true, Err(err(sp::Error::Range("profile 0-6"))));
        assert_eq!(partial["ok"], json!(false));
        assert_eq!(partial["written"], json!(true));
        assert_eq!(partial["activated"], json!(false));
        assert!(partial["error"].as_str().unwrap().starts_with("profile written, but activating it failed: "));
    }

    #[test]
    fn colour_test_reports_a_failed_restore() {
        assert_eq!(fill_reply(319, Ok(())), json!({"ok": true, "present": true, "lamps": 319}));
        let failed = fill_reply(319, Err(sp::Error::Io(std::io::Error::from_raw_os_error(libc::EIO))));
        assert_eq!(failed["ok"], json!(false));
        assert_eq!(failed["restored"], json!(false));
        assert!(failed["error"].as_str().unwrap().contains("could not be switched back on"));
    }

    #[test]
    fn effect_json_roundtrip() {
        let e = Effect { kind: 11, speed: 0, direction: 0, clockwise: 0, color_mode: 2,
                         colors: vec![Rgb(255, 0, 64)], keys: vec![1, 0x3e9] };
        assert_eq!(effect_from_json(&effect_to_json(&e)).unwrap(), e);
    }

    #[test]
    fn effect_validation() {
        assert!(effect_from_json(&json!({"type": 0, "keys": [1]})).is_err());
        assert!(effect_from_json(&json!({"type": 11, "keys": []})).is_err());
        assert!(effect_from_json(&json!({"type": 11, "speed": 4, "keys": [1]})).is_err());
        assert!(effect_from_json(&json!({"type": 11, "colors": ["zz0000"], "keys": [1]})).is_err());
        assert_eq!(effect_from_json(&json!({"type": 2, "keys": [1]})).unwrap().color_mode, 0);
    }

    #[test]
    fn frames_are_paced_by_what_the_controller_shows() {
        let ms = Duration::from_millis;
        let t = Instant::now();
        let mut p = Pacing::new(ms(32), t);
        assert_eq!((p.due(), p.start(), p.ready()), (t + ms(28), t + ms(32), t + ms(32)));
        // Sending takes 10 ms: it starts that much earlier, and the frame is asked for before that.
        p.shown(t + ms(32), 10, ms(10));
        assert_eq!((p.due(), p.start(), p.ready()), (t + ms(50), t + ms(54), t + ms(64)));
        // One quick frame does not make the next one late.
        p.shown(t + ms(64), 1, ms(1));
        assert_eq!(p.start(), t + ms(87));
        // Sending that takes longer than the interval starts at once.
        p.shown(t + ms(100), 50, ms(50));
        assert_eq!((p.due(), p.start(), p.ready()), (t + ms(100), t + ms(100), t + ms(132)));
        // 1 ms per report: 40 fit. The 16AFR10H takes 3 ms.
        assert_eq!((Pacing::new(ms(32), t).budget(), p.budget()), (usize::MAX, 40));
        let mut slow = Pacing::new(ms(32), t);
        slow.shown(t, 40, ms(120));
        assert_eq!(slow.budget(), 13);
    }

    /// The 16AFR10H as its log shows it: 319 lamps, 3 ms per report, 32.2 ms between two frames.
    #[test]
    fn a_slow_controller_still_gets_a_smooth_stream() {
        use std::io::Write;
        let lamps: Vec<_> = (0..319u16).map(|id| sp::lamparray::Lamp { id, x: 0, y: 0, z: 0, purposes: 1, key: u8::from(id < 102),
                                                                      levels: [255, 255, 255, 1], programmable: true }).collect();
        let (input, output) = std::io::pipe().unwrap();
        let writer = Mutex::new((Some(output), 0u32));
        // Every frame changes every lamp, as a turning palette does; the writer ends after 40 frames.
        let ask = || {
            let mut w = writer.lock().unwrap();
            w.1 += 1;
            let n = w.1;
            if n > 40 { w.0 = None; return; }
            let line: String = (0..319).map(|k| format!("{:06x}", (k * 700 + n * 0x030201) & 0xffffff)).collect();
            w.0.as_mut().unwrap().write_all((line + "\n").as_bytes()).unwrap();
        };
        let complete = Mutex::new(Vec::new());
        let send = |r: &[u8]| {
            std::thread::sleep(Duration::from_millis(3));
            if r[if r[0] == 5 { 1 } else { 2 }] & 1 != 0 { complete.lock().unwrap().push(Instant::now()); }
            Ok(())
        };
        let end = play(input, &lamps, Pacing::new(Duration::from_micros(32_200), Instant::now()), true, send, ask);
        assert_eq!((&end["ok"], &end["frames"]), (&json!(true), &json!(40)), "{end}");
        let times = complete.into_inner().unwrap();
        assert!(times.windows(2).all(|t| t[1] - t[0] >= Duration::from_micros(32_000)), "never faster than the controller allows");
        let average = (times[times.len() - 1] - times[1]) / (times.len() - 2) as u32;
        assert!(average < Duration::from_millis(70), "a frame every {average:?}, a whole one would take 120 ms");
    }

    #[test]
    fn stream_frames() {
        assert_eq!(parse_frame("ff0000 00ff00".replace(' ', "").as_str(), 2).unwrap(), vec![Rgb(255, 0, 0), Rgb(0, 255, 0)]);
        assert_eq!(parse_frame("0a0b0c\n", 1).unwrap(), vec![Rgb(10, 11, 12)], "trailing newline is fine");
        assert!(parse_frame("ff0000", 2).is_err(), "too short");
        assert!(parse_frame("ff0000ff0000ff", 2).is_err(), "too long");
        assert!(parse_frame("ff0000zz0000", 2).unwrap_err().contains("lamp 1"));
        assert!(parse_frame("ff0000ffééé", 2).is_err(), "non-ASCII must not split a char");
        let mut line = Vec::new();
        let mut good = &b"001122\r\n112233"[..];
        assert_eq!(read_frame(&mut good, &mut line, 1), Some(Ok(vec![Rgb(0, 17, 34)])));
        assert_eq!(read_frame(&mut good, &mut line, 1), Some(Ok(vec![Rgb(17, 34, 51)])));
        assert_eq!(read_frame(&mut good, &mut line, 1), None);
        let mut oversized = &b"001122       \n"[..];
        assert!(read_frame(&mut oversized, &mut line, 1).unwrap().is_err());
        assert_eq!(line.len(), 8);
    }

    #[test]
    fn zone4_requests() {
        use sp::zone4::Effect as Z;
        let s = zone4_state(&json!({"effect": "static", "brightness": 1, "colors": ["ff0000", "00ff00", "0000ff", "101010"]})).unwrap();
        assert_eq!((s.effect, s.brightness, s.zones[2]), (Z::Static, 1, Rgb(0, 0, 255)));
        assert_eq!(zone4_state(&json!({"effect": "off"})).unwrap().effect, Z::Off);
        assert!(zone4_state(&json!({"effect": "wave", "right_to_left": true, "speed": 4})).unwrap().right_to_left);
        for bad in [json!({}), json!({"effect": "disco"}), json!({"effect": "static", "brightness": 3}),
                    json!({"effect": "breath", "speed": 0}), json!({"effect": "static", "colors": ["ff0000"]}),
                    json!({"effect": "static", "colors": ["ff0000", "x", "0000ff", "101010"]}),
                    json!({"effect": "wave", "right_to_left": 1})] {
            assert!(zone4_state(&bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn scene() {
        assert_eq!(scene_request(&json!({}), false), None);
        assert_eq!(scene_request(&json!({"profile": 3, "brightness": null}), false),
                   Some(json!({"op": "set", "profile": 3})));
        assert_eq!(scene_request(&json!({"brightness": 9}), false), Some(json!({"op": "set", "brightness": 9})));
        // With a live effect the brightness only dims the stream: nothing is left to store.
        assert_eq!(scene_request(&json!({"brightness": 9}), true), None);
        assert_eq!(scene_request(&json!({"profile": 2, "brightness": 4}), true), Some(json!({"op": "set", "profile": 2})));
    }
}
