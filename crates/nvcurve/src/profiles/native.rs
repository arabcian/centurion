//! Profile storage and schema (port of profiles/native.py).

use crate::atomicio::{ensure_dir, write_json};
use log::warn;
use serde_json::{json, Map, Value};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

pub const PROFILE_NAME_MAX_LEN: usize = 64;
const PROFILE_NAME_EXTRA: &str = " _-()";
pub const MAX_PROFILE_BYTES: u64 = 256 * 1024;

/// Canonical on-disk form of a profile name, or "" if unusable.
/// Same policy as native.py (alnum incl. Unicode, space, `_-()`, ≤64 chars).
pub fn safe_profile_name(name: &str) -> String {
    let cleaned: String = name.chars()
        .filter(|c| c.is_alphanumeric() || PROFILE_NAME_EXTRA.contains(*c)).collect();
    cleaned.trim().chars().take(PROFILE_NAME_MAX_LEN).collect::<String>().trim().to_owned()
}

/// Privileged-boundary check: accept only names already in canonical form.
pub fn is_canonical_profile_name(name: &str) -> bool {
    let c = safe_profile_name(name);
    !c.is_empty() && c == name
}

pub fn profile_path(dir: &str, name: &str) -> Option<PathBuf> {
    let safe = safe_profile_name(name);
    (!safe.is_empty()).then(|| Path::new(dir).join(format!("{safe}.json")))
}

#[derive(Debug, Clone, Default, PartialEq)]
pub struct ProfileData {
    pub name: String,
    /// "point index" → delta kHz. Kept as parsed JSON; converted strictly by
    /// `deltas()` at apply time so one malformed key is a reported error.
    pub curve_deltas: Map<String, Value>,
    pub gpu_name: String,
    pub gpu_uuid: Option<String>,
    pub voltage_layout: Option<Vec<(usize,u32)>>,
    pub mem_offset_mhz: Option<i64>,
    pub power_limit_w: Option<i64>,
    pub mem_locked_min_mhz: Option<i64>,
    pub mem_locked_max_mhz: Option<i64>,
    /// NVML core clock cap. A flattened curve needs it: the driver keeps no
    /// point more than ~1000 MHz below stock, whatever freqDelta it stores, so
    /// only a cap holds the flat top. None = no cap (an active one is removed).
    pub gpu_clock_cap_mhz: Option<i64>,
    /// Added to the core cap when it is applied. On Blackwell the GPU runs
    /// ~90-115 MHz below a locked clock / flat top; this makes the cap land
    /// on the value the user entered. None = 0.
    pub gpu_clock_comp_mhz: Option<i64>,
    /// Flatten (LACT "Flatten right"): every GPU point from `flatten_from` up runs at
    /// `flatten_mhz`. Resolved at apply time against the live base curve, so the flat top
    /// lands exactly on the target even though the base curve moves with temperature.
    pub flatten_from: Option<i64>,
    pub flatten_mhz: Option<i64>,
}

const KNOWN: &[&str] = &["name", "curve_deltas", "gpu_name", "mem_offset_mhz", "power_limit_w",
                         "mem_locked_min_mhz", "mem_locked_max_mhz", "gpu_clock_cap_mhz",
                         "gpu_clock_comp_mhz", "flatten_from", "flatten_mhz", "gpu_uuid", "voltage_layout"];
const OBSOLETE: &[&str] = &["gpu_locked_min_mhz", "gpu_locked_max_mhz", "vram_p0_offset_mhz"];

fn opt_int(m: &Map<String, Value>, k: &str) -> Result<Option<i64>, String> {
    match m.get(k) {
        None | Some(Value::Null) => Ok(None),
        Some(Value::Number(n)) if n.is_i64() => Ok(n.as_i64()),
        Some(v) => Err(format!("field {k:?} must be an integer, got {v}")),
    }
}

impl ProfileData {
    pub fn from_value(v: Value, origin: &str) -> Result<Self, String> {
        let Value::Object(mut m) = v else { return Err(format!("profile {origin} is not a JSON object")) };
        if !m.contains_key("mem_offset_mhz") {
            if let Some(old) = m.remove("vram_p0_offset_mhz") { m.insert("mem_offset_mhz".into(), old); }
        }
        for k in OBSOLETE { m.remove(*k); }
        let unknown: Vec<&String> = m.keys().filter(|k| !KNOWN.contains(&k.as_str())).collect();
        if !unknown.is_empty() {
            warn!("Profile {origin} has unknown field(s) {} — ignoring",
                  unknown.iter().map(|s| s.as_str()).collect::<Vec<_>>().join(", "));
        }
        let name = m.get("name").and_then(Value::as_str)
            .ok_or_else(|| format!("profile {origin}: missing string field \"name\""))?.to_owned();
        let curve_deltas = match m.get("curve_deltas") {
            Some(Value::Object(c)) => c.clone(),
            None | Some(Value::Null) => Map::new(),
            Some(_) => return Err(format!("profile {origin}: curve_deltas must be an object")),
        };
        Ok(ProfileData {
            name,
            curve_deltas,
            gpu_name: m.get("gpu_name").and_then(Value::as_str).unwrap_or("").to_owned(),
            gpu_uuid: match m.get("gpu_uuid") { None | Some(Value::Null)=>None, Some(Value::String(s))=>Some(s.clone()), _=>return Err("gpu_uuid must be a string".into()) },
            voltage_layout: match m.get("voltage_layout") { None | Some(Value::Null)=>None, Some(v)=>Some(serde_json::from_value(v.clone()).map_err(|e|format!("Invalid voltage_layout: {e}"))?) },
            mem_offset_mhz: opt_int(&m, "mem_offset_mhz")?,
            power_limit_w: opt_int(&m, "power_limit_w")?,
            mem_locked_min_mhz: opt_int(&m, "mem_locked_min_mhz")?,
            mem_locked_max_mhz: opt_int(&m, "mem_locked_max_mhz")?,
            gpu_clock_cap_mhz: opt_int(&m, "gpu_clock_cap_mhz")?,
            gpu_clock_comp_mhz: opt_int(&m, "gpu_clock_comp_mhz")?,
            flatten_from: opt_int(&m, "flatten_from")?,
            flatten_mhz: opt_int(&m, "flatten_mhz")?,
        })
    }

    /// Hardware-independent schema checks, shared by save, validate and apply.
    pub fn validate_structure(&self) -> Result<(), String> {
        if !is_canonical_profile_name(&self.name) { return Err("Invalid profile name".into()); }
        if self.flatten_from.is_some() != self.flatten_mhz.is_some() {
            return Err("flatten_from and flatten_mhz must be provided together".into());
        }
        if self.mem_locked_min_mhz.is_some() && self.mem_locked_max_mhz.is_none() {
            return Err("mem_locked_min_mhz requires mem_locked_max_mhz".into());
        }
        if self.mem_locked_min_mhz.zip(self.mem_locked_max_mhz).is_some_and(|(lo,hi)| lo > hi) {
            return Err("Memory lock minimum exceeds maximum".into());
        }
        if self.gpu_clock_cap_mhz.is_none() && self.gpu_clock_comp_mhz.unwrap_or(0) != 0 {
            return Err("Clock compensation requires a cap".into());
        }
        if self.gpu_uuid.is_some()!=self.voltage_layout.is_some() { return Err("GPU UUID and voltage layout must be paired".into()); }
        if let Some(uuid)=&self.gpu_uuid {
            if !uuid.starts_with("GPU-") || uuid.len()!=40 || !uuid[4..].bytes().enumerate().all(|(i,b)| if [8,13,18,23].contains(&i) {b==b'-'} else {b.is_ascii_hexdigit()}) { return Err("Invalid GPU UUID".into()); }
        }
        if let Some(layout)=&self.voltage_layout {
            if layout.is_empty() || layout.len()>crate::nvapi::CT_POINTS || layout.iter().any(|&(i,v)| i>=crate::nvapi::CT_POINTS || v==0)
                || layout.windows(2).any(|w|w[0].0>=w[1].0) { return Err("Invalid GPU voltage point layout".into()); }
        }
        for (label,v,lo,hi) in [
            ("mem_offset_mhz",self.mem_offset_mhz,-10000,10000),("power_limit_w",self.power_limit_w,1,1000),
            ("mem_locked_min_mhz",self.mem_locked_min_mhz,1,crate::safety::MAX_MEM_CLOCK_MHZ),
            ("mem_locked_max_mhz",self.mem_locked_max_mhz,1,crate::safety::MAX_MEM_CLOCK_MHZ),
            ("gpu_clock_cap_mhz",self.gpu_clock_cap_mhz,210,4000),
            ("gpu_clock_comp_mhz",self.gpu_clock_comp_mhz,0,crate::safety::MAX_CLOCK_COMP_MHZ),
            ("flatten_from",self.flatten_from,0,crate::nvapi::CT_POINTS as i64-1),("flatten_mhz",self.flatten_mhz,210,4000)] {
            if v.is_some_and(|n|!(lo..=hi).contains(&n)) { return Err(format!("{label} outside {lo}..={hi}")); }
        }
        if self.gpu_clock_cap_mhz.is_some_and(|c|c+self.gpu_clock_comp_mhz.unwrap_or(0)>4000) { return Err("Combined GPU clock cap exceeds 4000 MHz".into()); }
        let offsets = self.deltas()?;
        if offsets.len() != self.curve_deltas.len() { return Err("Duplicate numeric point indices".into()); }
        let errors = crate::safety::validate_write(&offsets, crate::nvapi::MAX_DELTA_KHZ);
        if !errors.is_empty() { return Err(errors.join("; ")); }
        Ok(())
    }

    /// Both flatten fields, or None.
    pub fn flatten(&self) -> Option<(i64, i64)> { self.flatten_from.zip(self.flatten_mhz) }

    pub fn to_value(&self) -> Value {
        json!({
            "name": self.name, "curve_deltas": self.curve_deltas, "gpu_name": self.gpu_name,
            "gpu_uuid": self.gpu_uuid, "voltage_layout": self.voltage_layout,
            "mem_offset_mhz": self.mem_offset_mhz, "power_limit_w": self.power_limit_w,
            "mem_locked_min_mhz": self.mem_locked_min_mhz, "mem_locked_max_mhz": self.mem_locked_max_mhz,
            "gpu_clock_cap_mhz": self.gpu_clock_cap_mhz, "gpu_clock_comp_mhz": self.gpu_clock_comp_mhz,
            "flatten_from": self.flatten_from, "flatten_mhz": self.flatten_mhz,
        })
    }

    /// Strict conversion: every key must be an integer string, every value an
    /// integer (or an integer-valued number / string, as Python int() allowed).
    pub fn deltas(&self) -> Result<BTreeMap<i64, i64>, String> {
        self.curve_deltas.iter().map(|(k, v)| {
            let p: i64 = k.parse().map_err(|_| format!("key {k:?} is not an integer"))?;
            if p.to_string()!=*k { return Err(format!("Noncanonical curve point index {k:?}")); }
            let d = match v {
                Value::Number(n) => n.as_i64().or_else(|| n.as_f64().filter(|f| f.fract() == 0.0).map(|f| f as i64)),
                Value::String(s) => s.trim().parse().ok(),
                _ => None,
            }.ok_or_else(|| format!("value for point {k} is not an integer: {v}"))?;
            Ok((p, d))
        }).collect()
    }
}

pub fn save_profile(dir: &str, data: &ProfileData) -> std::io::Result<PathBuf> {
    ensure_dir(Path::new(dir), 0o755)?;
    let mut safe = safe_profile_name(&data.name);
    if safe.is_empty() { safe = "Unnamed".into(); }
    if safe=="_live" { return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput,"Reserved profile name")); }
    let path = Path::new(dir).join(format!("{safe}.json"));
    let mut d = data.clone();
    d.name = safe;
    d.validate_structure().map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidInput, e))?;
    write_json(&path, &d.to_value(), 0o644)?;
    Ok(path)
}

pub fn load_profile(path: &Path) -> Result<ProfileData, String> {
    let text = crate::atomicio::read_regular(path, MAX_PROFILE_BYTES)
        .map_err(|e| format!("{}: {e}", path.display()))?;
    let v: Value = serde_json::from_str(&text).map_err(|e| format!("{}: {e}", path.display()))?;
    let p = ProfileData::from_value(v, &path.display().to_string())?;
    p.validate_structure()?;
    if path.file_stem().and_then(|v|v.to_str())!=Some(p.name.as_str()) { return Err("Profile embedded name does not match filename".into()); }
    Ok(p)
}

pub fn list_profiles(dir: &str) -> Vec<ProfileData> {
    let mut out: Vec<ProfileData> = std::fs::read_dir(dir).into_iter().flatten().filter_map(|e| e.ok())
        .map(|e| e.path())
        .filter(|p| p.extension().is_some_and(|x| x == "json"))
        .filter_map(|p| load_profile(&p).map_err(|e| warn!("Skipping unreadable profile: {e}")).ok())
        .collect();
    out.sort_by_key(|p| p.name.to_lowercase());
    out
}

pub fn rename_profile(dir: &str, old: &str, new: &str) -> bool {
    let (Some(op), Some(np)) = (profile_path(dir, old), profile_path(dir, new)) else { return false };
    if old=="_live" || new=="_live" || !op.exists() || (op!=np && np.exists()) { return false; }
    let r = (|| -> Result<(), String> {
        let mut p = load_profile(&op)?;
        p.name = safe_profile_name(new);
        write_json(&np, &p.to_value(), 0o644).map_err(|e| e.to_string())?;
        if op != np { std::fs::remove_file(&op).map_err(|e| e.to_string())?; }
        Ok(())
    })();
    if let Err(e) = &r { warn!("rename_profile({old:?} -> {new:?}) failed: {e}"); }
    r.is_ok()
}

pub fn delete_profile(dir: &str, name: &str) -> bool {
    if name=="_live" { return false; }
    profile_path(dir, name).is_some_and(|p| p.exists() && std::fs::remove_file(p).is_ok())
}

#[cfg(test)]
mod tests {
    #[test]
    fn clock_cap_roundtrip() {
        let p = ProfileData { name: "flat".into(), gpu_clock_cap_mhz: Some(2047), ..Default::default() };
        let back = ProfileData::from_value(p.to_value(), "test").unwrap();
        assert_eq!(back.gpu_clock_cap_mhz, Some(2047));
        let f = ProfileData { name: "f".into(), flatten_from: Some(72), flatten_mhz: Some(2752), ..Default::default() };
        assert_eq!(ProfileData::from_value(f.to_value(), "test").unwrap().flatten(), Some((72, 2752)));
        // the obsolete Python-era lock fields are still dropped, not mistaken for the cap
        let old = serde_json::json!({"name": "x", "gpu_locked_max_mhz": 1900});
        assert_eq!(ProfileData::from_value(old, "test").unwrap().gpu_clock_cap_mhz, None);
    }

    use super::*;
    #[test]
    fn names() {
        assert_eq!(safe_profile_name("Silent (UV)"), "Silent (UV)");
        assert_eq!(safe_profile_name("../../etc/passwd"), "etcpasswd");
        assert_eq!(safe_profile_name("..."), "");
        assert_eq!(safe_profile_name("  Günlük  "), "Günlük");
        assert_eq!(safe_profile_name(&"a".repeat(80)).len(), 64);
        assert!(is_canonical_profile_name("Silent (UV)"));
        assert!(!is_canonical_profile_name(" Silent"));
        assert!(!is_canonical_profile_name("a/b"));
    }
    #[test]
    fn roundtrip_and_migration() {
        let v = json!({"name":"x","curve_deltas":{"3":-15000,"4":"20000"},"vram_p0_offset_mhz":500,
                        "gpu_locked_min_mhz":1,"future":true});
        let p = ProfileData::from_value(v, "t").unwrap();
        assert_eq!(p.mem_offset_mhz, Some(500));
        let d = p.deltas().unwrap();
        assert_eq!(d[&3], -15000);
        assert_eq!(d[&4], 20000);
        let back = ProfileData::from_value(p.to_value(), "t").unwrap();
        assert_eq!(back, p);
        let bad = ProfileData::from_value(json!({"name":"x","curve_deltas":{"a":1}}), "t").unwrap();
        assert!(bad.deltas().is_err());
    }
    #[test]
    fn disk_ops() {
        let d = std::env::temp_dir().join(format!("nvc-prof-{}", std::process::id()));
        let ds = d.to_str().unwrap();
        let p = ProfileData { name: "My (OC)".into(), ..Default::default() };
        save_profile(ds, &p).unwrap();
        assert_eq!(list_profiles(ds).len(), 1);
        assert!(rename_profile(ds, "My (OC)", "Daily"));
        assert_eq!(list_profiles(ds)[0].name, "Daily");
        assert!(delete_profile(ds, "Daily"));
        assert!(list_profiles(ds).is_empty());
        std::fs::remove_dir_all(&d).unwrap();
    }
}
