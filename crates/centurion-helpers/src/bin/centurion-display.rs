//! centurion-display — internal-panel and default audio controls. Runs as the user.
//!
//!   centurion-display list              {"ok", "backend", "output", "resolution", "rates": [Hz…], "current"}
//!   centurion-display set-refresh HZ    {"ok", "message"} — closest offered rate at the current resolution
//!   centurion-display brightness        {"ok", "device", "percent"} — the panel backlight now
//!   centurion-display set-brightness PCT [--hold]  {"ok", "message"} — panel backlight to PCT % (1-100);
//!                                       --hold: right after a display change, until the value stays
//!
//! One JSON line on stdout; exit 0 on success, 1 on failure.

use centurion_helpers::{audio, display};
use serde_json::{json, Value};

fn message(result: Result<String, String>) -> Value {
    match result {
        Ok(message) => json!({"ok": true, "message": message}),
        Err(error) => json!({"ok": false, "error": error}),
    }
}

fn switch(arg: &str) -> Result<bool, String> {
    match arg {
        "on" => Ok(true),
        "off" => Ok(false),
        _ => Err("expected on or off".into()),
    }
}

fn audio_control(args: &[String]) -> Result<Value, String> {
    let parts: Vec<_> = args.iter().map(String::as_str).collect();
    let endpoint = parts.first().and_then(|s| audio::Endpoint::parse(s)).ok_or("expected speaker or microphone")?;
    match parts.as_slice() {
        [_] => audio::get(endpoint),
        [_, "volume", percent] => {
            let value = percent.parse().map_err(|_| "expected a volume percentage")?;
            audio::set(endpoint, audio::Change::Volume(value))
        }
        [_, "mute", value] => audio::set(endpoint, audio::Change::Mute(switch(value)?)),
        _ => Err("usage: centurion-display audio speaker|microphone [volume PCT|mute on|off]".into()),
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let v = match args.first().map(String::as_str) {
        Some("list") => display::list_json(),
        Some("set-refresh") => match args.get(1).and_then(|s| s.parse::<f64>().ok()) {
            Some(hz) => match display::set_refresh(hz) {
                Ok(m) => json!({"ok": true, "message": m}),
                Err(e) => json!({"ok": false, "error": e}),
            },
            None => json!({"ok": false, "error": "usage: centurion-display set-refresh HZ"}),
        },
        Some("set-mode") => {
            let mode = args.get(1..4).filter(|_| args.len() == 4)
                .and_then(|a| Some((a[0].parse().ok()?, a[1].parse().ok()?, a[2].parse().ok()?)));
            message(match mode {
                Some((w, h, hz)) => display::set_mode(w, h, hz),
                None => Err("usage: centurion-display set-mode WIDTH HEIGHT HZ".into()),
            })
        }
        Some("set-scale") => message(match args.get(1).and_then(|a| a.parse().ok()) {
            Some(scale) => display::set_scale(scale),
            None => Err("usage: centurion-display set-scale FACTOR".into()),
        }),
        Some(setting @ ("set-hdr" | "set-wcg")) => {
            let color = if setting == "set-hdr" { display::ColorSetting::Hdr } else { display::ColorSetting::WideGamut };
            message(switch(args.get(1).map_or("", String::as_str)).and_then(|enabled| display::set_color(color, enabled)))
        }
        Some("set-color-profile") => {
            let setting = display::ColorSetting::PanelColorProfile;
            message(match args.get(1).map(String::as_str) {
                Some("edid") => display::set_color(setting, true),
                Some("srgb") => display::set_color(setting, false),
                _ => Err("usage: centurion-display set-color-profile edid|srgb".into()),
            })
        }
        Some("audio") => match audio_control(&args[1..]) {
            Ok(mut state) => { state["ok"] = json!(true); state }
            Err(error) => json!({"ok": false, "error": error}),
        },
        Some("brightness") => match display::brightness() {
            Ok((dev, pct)) => json!({"ok": true, "device": dev, "percent": pct}),
            Err(e) => json!({"ok": false, "error": e}),
        },
        Some("set-brightness") => match args.get(1).and_then(|s| s.trim_end_matches('%').parse::<u32>().ok()) {
            Some(pct) => match if args.get(2).is_some_and(|a| a == "--hold") { display::set_brightness_after_display_change(pct) } else { display::set_brightness(pct) } {
                Ok(m) => json!({"ok": true, "message": m}),
                Err(e) => json!({"ok": false, "error": e}),
            },
            None => json!({"ok": false, "error": "usage: centurion-display set-brightness PERCENT [--hold]"}),
        },
        _ => {
            eprintln!("usage: centurion-display list | set-refresh HZ | set-mode WIDTH HEIGHT HZ | set-scale FACTOR | set-hdr on|off | set-wcg on|off | set-color-profile edid|srgb | brightness | set-brightness PERCENT [--hold] | audio speaker|microphone [volume PCT|mute on|off]");
            std::process::exit(2);
        }
    };
    println!("{v}");
    std::process::exit(if v["ok"] == true { 0 } else { 1 });
}
