//! Curve journal line for the NVIDIA curve: centurion_helpers::ocjournal (same file and format, see there)
//! with kind "gpu_curve". Root only, never fatal.

use crate::nvapi::Gpu;
use serde_json::Value;
use std::path::Path;

pub use centurion_helpers::ocjournal::{fingerprint, FILE};

pub fn record(state: &str) { record_values(state, None) }

/// With the profile that was applied: its fingerprint always, the values themselves up to 8 KiB.
pub fn record_values(state: &str, values: Option<&serde_json::Value>) {
    if cfg!(test) { return; }  // the simulated card must not write the machine's journal
    centurion_helpers::ocjournal::record_values("gpu_curve", state, values)
}

/// What a journal line keeps of a profile: the settings, not its name or dates.
pub fn values(profile: &Value) -> Value {
    let mut v = profile.clone();
    if let Some(o) = v.as_object_mut() { o.remove("name"); o.remove("saved_at"); o.remove("created"); }
    v
}

/// A saved profile that was just applied.
pub fn record_profile(name: &str, path: &Path) {
    let saved = crate::atomicio::read_regular(path, crate::profiles::native::MAX_PROFILE_BYTES).ok()
        .and_then(|t| serde_json::from_str::<Value>(&t).ok());
    record_values(&format!("profile:{name}"), saved.as_ref().map(values).as_ref());
}

/// The offsets the GPU holds now, for writes that are not a profile.
pub fn record_live(gpu: Gpu, state: &str) {
    let Ok(offsets) = crate::hal::vfcurve::read_clock_offsets(gpu) else { return record(state) };
    let deltas: serde_json::Map<String, Value> = offsets.iter().enumerate().filter(|(_, &d)| d != 0)
        .map(|(i, &d)| (i.to_string(), d.into())).collect();
    if deltas.is_empty() { return record("reset"); }
    record_values(state, Some(&serde_json::json!({"curve_deltas": deltas})));
}

/// Record verified identity and the actual points instead of reconstructing
/// historical clocks from a later temperature-dependent stock base.
pub fn record_observed(state:&str, requested:Option<&Value>) {
    let Some(mut saved)=requested.cloned().filter(Value::is_object) else { return record(state); };
    let Ok(live)=crate::ops::read_curve_retry(0,1) else { return record_values(state,Some(&saved)); };
    let rows:Vec<_>=live["vf_curve"].as_array().into_iter().flatten().filter(|p|p["domain"]=="gpu")
        .map(|p|serde_json::json!([p["index"],p["volt_uV"],p["base_kHz"],p["freq_kHz"],p["freq_offset_kHz"]])).collect();
    saved["observed"]=serde_json::json!({
        "device":live["device_identity"],"points":rows,"memory":live["mem_offset_mhz"],
        "power_mw":live["power_limit_mw"],"core_cap":live["core_cap_record"],"mem_lock":live["mem_lock_record"]
    });
    if cfg!(test) { return; }
    centurion_helpers::ocjournal::record_identified("gpu_curve", state, &saved, &identity(&saved))
}

/// What makes two journal lines the same curve: what was asked for, the GPU, its memory offset and limits, and the
/// offset of every point. The clocks read back stay out: they move with the temperature, and the same profile would
/// get a new row in the history each time it is applied.
fn identity(saved: &Value) -> Value {
    let mut id = saved.clone();
    if let Some(points) = id.pointer_mut("/observed/points").and_then(Value::as_array_mut) {
        for p in points { *p = serde_json::json!([p[0], p[4]]); }
    }
    id
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn saved(base: i64, offset: i64, power: i64) -> Value {
        let points: Vec<_> = (0..128).map(|i| json!([i, 1_250_000, base, base + offset, offset])).collect();
        let deltas: serde_json::Map<String, Value> = (0..128).map(|i| (i.to_string(), offset.into())).collect();
        json!({"curve_deltas": deltas, "observed": {"device": {"uuid": "GPU-1"}, "points": points, "memory": 0,
            "power_mw": power, "core_cap": {"range": null}, "mem_lock": {"range": null}}})
    }

    #[test]
    fn a_warmer_card_is_the_same_curve() {
        let fp = |v: &Value| fingerprint(&identity(v));
        let cold = saved(2_700_000, 150_000, 150_000);
        assert_eq!(fp(&cold), fp(&saved(2_685_000, 150_000, 150_000)));
        assert_ne!(fp(&cold), fp(&saved(2_700_000, 135_000, 150_000)));
        assert_ne!(fp(&cold), fp(&saved(2_700_000, 150_000, 175_000)));
        let mut other = cold.clone();
        other["observed"]["device"]["uuid"] = json!("GPU-2");
        assert_ne!(fp(&cold), fp(&other));
        // Not read back: the settings alone.
        assert_eq!(identity(&json!({"curve_deltas": {"1": 5}})), json!({"curve_deltas": {"1": 5}}));
    }
}
