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
    record_values(state,Some(&saved))
}
