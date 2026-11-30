//! Desktop audio controls for the logged-in user, with WirePlumber and PulseAudio backends.

use crate::display::{in_path, run};
use serde_json::{json, Value};
use std::time::Duration;

#[derive(Clone, Copy)]
pub enum Endpoint { Speaker, Microphone }

impl Endpoint {
    pub fn parse(arg: &str) -> Option<Self> {
        match arg {
            "speaker" => Some(Self::Speaker),
            "microphone" => Some(Self::Microphone),
            _ => None,
        }
    }

    fn targets(self) -> (&'static str, &'static str, &'static str) {
        match self {
            Self::Speaker => ("@DEFAULT_AUDIO_SINK@", "@DEFAULT_SINK@", "sink"),
            Self::Microphone => ("@DEFAULT_AUDIO_SOURCE@", "@DEFAULT_SOURCE@", "source"),
        }
    }
}

#[derive(Clone, Copy)]
enum Backend { WirePlumber, PulseAudio }

const LIMIT: Duration = Duration::from_secs(2);

fn wp_volume(raw: &str) -> Option<(u32, bool)> {
    let mut parts = raw.trim().strip_prefix("Volume:")?.split_whitespace();
    let volume = parts.next()?.parse::<f64>().ok()?;
    if !volume.is_finite() || volume < 0.0 { return None; }
    Some(((volume * 100.0).round() as u32, parts.any(|s| s == "[MUTED]")))
}

fn pulse_volume(raw: &str, mute: &str) -> Option<(u32, bool)> {
    let volume = raw.split_whitespace().filter_map(|w| w.strip_suffix('%')?.parse::<u32>().ok()).max()?;
    let muted = match mute.trim() {
        "Mute: yes" => true,
        "Mute: no" => false,
        _ => return None,
    };
    Some((volume, muted))
}

fn state(backend: Backend, endpoint: Endpoint) -> Result<(u32, bool), String> {
    let (wp, pa, kind) = endpoint.targets();
    let parsed = match backend {
        Backend::WirePlumber => wp_volume(&run("wpctl", &["get-volume", wp], LIMIT)?),
        Backend::PulseAudio => pulse_volume(
            &run("pactl", &[&format!("get-{kind}-volume"), pa], LIMIT)?,
            &run("pactl", &[&format!("get-{kind}-mute"), pa], LIMIT)?,
        ),
    };
    parsed.ok_or_else(|| "the audio server returned an unreadable volume or mute state".into())
}

fn find(endpoint: Endpoint) -> Result<(Backend, u32, bool), String> {
    let mut errors = Vec::new();
    for (program, backend) in [("wpctl", Backend::WirePlumber), ("pactl", Backend::PulseAudio)] {
        if !in_path(program) { continue; }
        match state(backend, endpoint) {
            Ok((volume, muted)) => return Ok((backend, volume, muted)),
            Err(error) => errors.push(error),
        }
    }
    if errors.is_empty() { return Err("install wpctl or pactl to control desktop audio".into()); }
    Err(errors.join("\n"))
}

pub fn get(endpoint: Endpoint) -> Result<Value, String> {
    let (_, volume, muted) = find(endpoint)?;
    Ok(json!({"volume": volume, "muted": muted}))
}

pub enum Change { Volume(u32), Mute(bool) }

pub fn set(endpoint: Endpoint, change: Change) -> Result<Value, String> {
    let (backend, _, _) = find(endpoint)?;
    let (wp, pa, kind) = endpoint.targets();
    match (backend, change) {
        (_, Change::Volume(n)) if n > 100 => return Err("volume must be between 0 and 100".into()),
        (Backend::WirePlumber, Change::Volume(n)) =>
            run("wpctl", &["set-volume", wp, &format!("{n}%")], LIMIT)?,
        (Backend::WirePlumber, Change::Mute(muted)) =>
            run("wpctl", &["set-mute", wp, if muted { "1" } else { "0" }], LIMIT)?,
        (Backend::PulseAudio, Change::Volume(n)) =>
            run("pactl", &[&format!("set-{kind}-volume"), pa, &format!("{n}%")], LIMIT)?,
        (Backend::PulseAudio, Change::Mute(muted)) =>
            run("pactl", &[&format!("set-{kind}-mute"), pa, if muted { "1" } else { "0" }], LIMIT)?,
    };
    let (volume, muted) = state(backend, endpoint)?;
    Ok(json!({"volume": volume, "muted": muted}))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn audio_state_parsers() {
        assert_eq!(wp_volume("Volume: 0.47 [MUTED]\n"), Some((47, true)));
        assert_eq!(wp_volume("Volume: 1.10"), Some((110, false)));
        assert_eq!(wp_volume("Volume: NaN"), None);
        assert_eq!(pulse_volume("Volume: front-left: 32768 / 50% / -18.00 dB, front-right: 26214 / 40%", "Mute: no"), Some((50, false)));
        assert_eq!(pulse_volume("Volume: 50%", "unknown"), None);
    }
}
