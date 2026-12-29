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
    let mut a = match LampArray::open() {
        Ok(a) => a,
        Err(sp::Error::NotFound) => return json!({"ok": true, "present": false}),
        Err(e) => return la_err(e),
    };
    if unsafe { libc::flock(a.raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return json!({"ok": false, "error": "a lighting stream is running"});
    }
    a.use_host_switch();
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
    let mut a = match LampArray::open() {
        Ok(a) => a,
        Err(sp::Error::NotFound) => return json!({"ok": true, "present": false}),
        Err(e) => return la_err(e),
    };
    if unsafe { libc::flock(a.raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return json!({"ok": false, "error": "a lighting stream is running"});
    }
    a.use_host_switch();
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

/// A line of the stream's input.
#[derive(Debug, PartialEq)]
enum Line {
    /// The newest frame; `beat`: it belongs to a beat and must show at once.
    Frame { colors: Vec<Rgb>, beat: bool },
    /// A frame on a beat is about to come, in this many milliseconds.
    Next(u16),
}

/// "rrggbb" per lamp is a frame, the same after "!" one on a beat, "n120" announces one in 120 ms.
fn read_line(reader: &mut impl BufRead, line: &mut Vec<u8>, lamps: usize) -> Option<Result<Line, String>> {
    line.clear();
    // Six digits per lamp plus room for the mark and CRLF. A longer unterminated line is rejected.
    match reader.take((lamps * 6 + 3) as u64).read_until(b'\n', line) {
        Ok(0) => None,
        Ok(_) if line.len() == lamps * 6 + 3 && !line.ends_with(b"\n") => Some(Err("lighting frame exceeds size limit".into())),
        Ok(_) => Some(std::str::from_utf8(line).map_err(|e| format!("stdin: {e}")).and_then(|s| {
            if let Some(ms) = s.strip_prefix('n') {
                return ms.trim_end().parse().map(Line::Next).map_err(|e| format!("next beat: {e}"));
            }
            let (s, beat) = s.strip_prefix('!').map_or((s, false), |s| (s, true));
            parse_frame(s, lamps).map(|colors| Line::Frame { colors, beat })
        })),
        Err(e) => Some(Err(format!("stdin: {e}"))),
    }
}

/// An announced frame that is this late is not waited for any longer.
const BEAT_GRACE: Duration = Duration::from_millis(25);

/// A frame begun now would keep the keyboard busy for `busy`. If a beat is due before that, wait for it: until when.
fn hold(now: Instant, busy: Duration, beat: Option<Instant>) -> Option<Instant> {
    beat.filter(|&due| now < due + BEAT_GRACE && now + busy > due).map(|due| due + BEAT_GRACE)
}

/// How long the keyboard takes for a frame, measured while streaming.
struct Pace {
    /// One report.
    report: Duration,
    /// All reports of a frame on a beat, and what was last told of it.
    beat: Duration,
    told: Duration,
}

impl Pace {
    /// `keys`: lamps under keys. Until a beat has been sent it is worked out from the reports.
    fn new(keys: usize) -> Self {
        let report = Duration::from_millis(3);
        Pace { report, beat: report * keys.div_ceil(8).max(1) as u32, told: Duration::ZERO }
    }

    fn sent(&mut self, reports: usize, took: Duration, beat: bool) {
        self.report = (self.report * 7 + took / reports.max(1) as u32) / 8;
        if beat { self.beat = (self.beat * 7 + took) / 8; }
    }

    /// The time of a frame on a beat, when it is news.
    fn news(&mut self) -> Option<Duration> {
        let apart = if self.beat > self.told { self.beat - self.told } else { self.told - self.beat };
        if apart < Duration::from_millis(3) { return None; }
        self.told = self.beat;
        Some(self.beat)
    }
}

/// What the reading thread hands over.
#[derive(Default)]
struct Inbox {
    /// The newest frame. It stays one of a beat when a later frame replaces it unseen.
    frame: Option<Result<Vec<Rgb>, String>>,
    beat: bool,
    next_beat: Option<Instant>,
    eof: bool,
}

impl Inbox {
    fn put(&mut self, line: Result<Line, String>, now: Instant) {
        match line {
            Ok(Line::Next(ms)) => self.next_beat = Some(now + Duration::from_millis(ms.into())),
            Ok(Line::Frame { colors, beat }) => {
                self.frame = Some(Ok(colors));
                if beat { (self.beat, self.next_beat) = (true, None); }
            }
            Err(e) => self.frame = Some(Err(e)),
        }
    }
}

static STREAM_FD: AtomicI32 = AtomicI32::new(-1);
static STREAM_HOST_FD: AtomicI32 = AtomicI32::new(-1);
/// The switch and host control are renewed this often: the controller may take them back.
const KEEP_CONTROL: Duration = Duration::from_secs(2);

extern "C" fn stream_signal(sig: libc::c_int) {
    let fd = STREAM_FD.load(Ordering::SeqCst);
    if fd >= 0 { sp::lamparray::restore_autonomous_fd(fd, STREAM_HOST_FD.load(Ordering::SeqCst)); }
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
/// line ({"ok", "streaming", "lamps", "min_update_us", "beats"}, with `--layout` also "layout": [[id, x_um, y_um,
/// key_usage], ..]), then reads frames from stdin, one per line
/// (see `read_line`), and shows the newest one at the pace the controller can follow
/// (`lamparray::FRAME_PERIOD`, and its minimum update interval of silence after every frame). Frames
/// arriving faster are dropped, so the colours never lag behind. A frame on a beat sends the keys before the
/// strips, and the keyboard is kept free for one that is announced. {"ok", "beat_us"} tells how long sending such
/// a frame really takes, at the start and whenever it changes. Nothing is written
/// to the controller's profile store. Ends at EOF or on a bad frame, with the final status line;
/// autonomous mode (the stored effect) comes back on return, on SIGTERM / SIGINT / SIGHUP / SIGPIPE,
/// and on abort (panics abort in release builds). Only SIGKILL leaves the lamps as last drawn.
pub fn stream(include_layout: bool) -> Value {
    if let Some(error)=crate::machine::rgb_firmware_controlled(crate::machine::info()) {
        return json!({"ok":false,"error":error});
    }
    if unsafe { libc::geteuid() } != 0 { return administrator_required(); }
    let mut a = match LampArray::open() { Ok(a) => a, Err(e) => return la_err(e) };
    if unsafe { libc::flock(a.raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
        return json!({"ok": false, "error": "another lighting stream is already running"});
    }
    let lamps = a.count() as usize;
    let interval = Duration::from_micros(a.min_update_us().into());
    let mut status = json!({"ok": true, "streaming": true, "lamps": lamps, "min_update_us": a.min_update_us(), "beats": true});
    if lamps > 1024 { return json!({"ok": false, "error": "unsupported LampArray size"}); }
    let positions = match a.lamps() {
        Ok(positions) => positions,
        Err(e) => return la_err(e),
    };
    status["host_switch"] = json!(a.use_host_switch());
    // pkexec supplies the caller's UID. Keep the already-open LampArray descriptor
    // and discard administrator credentials before processing any frame data.
    match drop_stream_privileges() {
        Ok(user_stream) => status["user_stream"] = json!(user_stream),
        Err(e) => return json!({"ok": false, "error": format!("could not drop lighting stream privileges: {e}")}),
    }
    if include_layout {
        status["layout"] = json!(positions.iter().map(|lamp| [u32::from(lamp.id), lamp.x, lamp.y, u32::from(lamp.key)]).collect::<Vec<_>>());
    }
    STREAM_HOST_FD.store(a.host_fd(), Ordering::SeqCst);
    STREAM_FD.store(a.raw_fd(), Ordering::SeqCst);
    for sig in [libc::SIGTERM, libc::SIGINT, libc::SIGHUP, libc::SIGPIPE, libc::SIGABRT] {
        unsafe { libc::signal(sig, stream_signal as *const () as libc::sighandler_t); }
    }
    let mut restore = Restore(Some(&a));
    if let Err(e) = a.set_autonomous(false) { return la_err(e); }
    // HID Usage Tables §26.10.1 also requires this interval before the first
    // update after autonomous mode is disabled.
    let mut ready = Instant::now() + interval;
    let mut renew = Instant::now() + KEEP_CONTROL;
    crate::emit(&status);

    // Keep one latest frame even when the writer is faster than the controller.
    let latest = Arc::new((Mutex::new(Inbox::default()), Condvar::new()));
    let reader = Arc::clone(&latest);
    std::thread::spawn(move || {
        let (state, changed) = &*reader;
        let mut stdin = std::io::stdin().lock();
        let mut line = Vec::new();
        while let Some(input) = read_line(&mut stdin, &mut line, lamps) {
            let bad = input.is_err();
            state.lock().unwrap().put(input, Instant::now());
            changed.notify_one();
            if bad { break; }
        }
        let mut inbox = state.lock().unwrap();
        if inbox.frame.as_ref().is_some_and(Result::is_ok) { inbox.frame = None; }
        inbox.eof = true;
        changed.notify_one();
    });
    let (state, changed) = &*latest;
    let mut pace = Pace::new(positions.iter().filter(|lamp| lamp.key != 0).count());
    let mut painter = sp::lamparray::Painter::new(positions);
    let mut shown = 0u64;
    loop {
        if let Some(beat) = pace.news() { crate::emit(&json!({"ok": true, "beat_us": beat.as_micros() as u64})); }
        // Until something is to be sent (a frame, the strip lamps left over from the last one, or the renewal), the
        // controller is ready for it, and no beat is about to come. The reader keeps replacing the frame meanwhile.
        let mut inbox = state.lock().unwrap();
        let beat = loop {
            if let Some(Err(m)) = &inbox.frame { return json!({"ok": false, "error": m, "frames": shown}); }
            if inbox.eof { break None; }
            let now = Instant::now();
            let until = if inbox.frame.is_none() && !painter.pending() && now < renew { renew }
                else if now < ready { ready }
                else {
                    if let Some(Ok(colors)) = inbox.frame.take() {
                        if let Err(e) = painter.set(&colors) { return merge(la_err(e), json!({"frames": shown})); }
                        shown += 1;
                    }
                    let beat = std::mem::take(&mut inbox.beat);
                    let busy = (pace.report * painter.cost() as u32 + interval).max(sp::lamparray::FRAME_PERIOD);
                    match hold(now, busy, inbox.next_beat).filter(|_| !beat && painter.pending()) {
                        Some(until) => until,
                        None => break Some(beat),
                    }
                };
            inbox = changed.wait_timeout(inbox, until.saturating_duration_since(now)).unwrap().0;
        };
        drop(inbox);
        let Some(beat) = beat else { break };
        let began = Instant::now();
        if began >= renew {
            if let Err(e) = a.set_autonomous(false) { return merge(la_err(e), json!({"frames": shown})); }
            renew = began + KEEP_CONTROL;
        }
        let reports = painter.reports(beat);
        if reports.is_empty() { continue; }
        let sending = Instant::now();
        if let Err(e) = a.send(&reports) { return merge(la_err(e), json!({"frames": shown})); }
        pace.sent(reports.len(), sending.elapsed(), beat);
        ready = (began + sp::lamparray::FRAME_PERIOD).max(Instant::now() + interval);
    }
    if let Err(e) = a.set_autonomous(true) { return merge(la_err(e), json!({"frames": shown})); }
    restore.0 = None;
    json!({"ok": true, "frames": shown})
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
    fn stream_frames() {
        assert_eq!(parse_frame("ff0000 00ff00".replace(' ', "").as_str(), 2).unwrap(), vec![Rgb(255, 0, 0), Rgb(0, 255, 0)]);
        assert_eq!(parse_frame("0a0b0c\n", 1).unwrap(), vec![Rgb(10, 11, 12)], "trailing newline is fine");
        assert!(parse_frame("ff0000", 2).is_err(), "too short");
        assert!(parse_frame("ff0000ff0000ff", 2).is_err(), "too long");
        assert!(parse_frame("ff0000zz0000", 2).unwrap_err().contains("lamp 1"));
        assert!(parse_frame("ff0000ffééé", 2).is_err(), "non-ASCII must not split a char");
        let mut line = Vec::new();
        let mut good = &b"001122\r\n112233"[..];
        let frame = |r, g, b, beat| Some(Ok(Line::Frame { colors: vec![Rgb(r, g, b)], beat }));
        assert_eq!(read_line(&mut good, &mut line, 1), frame(0, 17, 34, false));
        assert_eq!(read_line(&mut good, &mut line, 1), frame(17, 34, 51, false));
        assert_eq!(read_line(&mut good, &mut line, 1), None);
        let mut marked = &b"n120\n!001122\r\nb01122\r\nn9x\nn70000\n"[..];
        assert_eq!(read_line(&mut marked, &mut line, 1), Some(Ok(Line::Next(120))));
        assert_eq!(read_line(&mut marked, &mut line, 1), frame(0, 17, 34, true));
        assert_eq!(read_line(&mut marked, &mut line, 1), frame(0xb0, 17, 34, false), "a colour may begin with any digit");
        for _ in 0..2 { assert!(read_line(&mut marked, &mut line, 1).unwrap().is_err()); }
        let mut oversized = &b"001122       \n"[..];
        assert!(read_line(&mut oversized, &mut line, 1).unwrap().is_err());
        assert_eq!(line.len(), 9);
    }

    #[test]
    fn keyboard_is_kept_free_for_a_beat() {
        let (now, ms) = (Instant::now(), Duration::from_millis);
        assert_eq!(hold(now, ms(98), None), None);
        assert_eq!(hold(now, ms(98), Some(now + ms(120))), None, "there is time for a frame before the beat");
        assert_eq!(hold(now, ms(98), Some(now + ms(60))), Some(now + ms(60) + BEAT_GRACE));
        assert_eq!(hold(now + ms(200), ms(98), Some(now + ms(60))), None, "a beat that did not come is forgotten");
        let mut inbox = Inbox::default();
        inbox.put(Ok(Line::Next(60)), now);
        assert_eq!(inbox.next_beat, Some(now + ms(60)));
        inbox.put(Ok(Line::Frame { colors: vec![Rgb(1, 1, 1)], beat: true }), now);
        inbox.put(Ok(Line::Frame { colors: vec![Rgb(2, 2, 2)], beat: false }), now);
        assert_eq!((inbox.frame, inbox.beat, inbox.next_beat), (Some(Ok(vec![Rgb(2, 2, 2)])), true, None));
    }

    #[test]
    fn frame_time_is_measured() {
        let mut pace = Pace::new(102);
        assert_eq!(pace.news(), Some(Duration::from_millis(39)));
        assert_eq!(pace.news(), None);
        for _ in 0..40 { pace.sent(13, Duration::from_millis(26), true); }
        assert!(pace.news().unwrap() < Duration::from_millis(27) && pace.report < Duration::from_micros(2100));
        pace.sent(22, Duration::from_millis(400), false);
        assert_eq!(pace.news(), None, "an ordinary frame says nothing about one on a beat");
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
