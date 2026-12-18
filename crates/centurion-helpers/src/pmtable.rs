//! Read-only Ryzen power, current and thermal limits through ryzen_smu.
//! Field offsets depend on the full table version, even within a CPU family.
//! Layout reference:
//! https://github.com/brauliobo/zensmu/blob/8d1df9fa/crates/zensmu-core/src/ops/pm_table/layouts.rs

use serde_json::{json, Value};
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

pub const DIR: &str = "/sys/kernel/ryzen_smu_drv";
const MAX_TABLE_BYTES: usize = 4096;

#[derive(Clone, Copy)]
enum Metric { ApuSlow, Ppt, Tdc, Edc, Thermal, Stapm, FastPpt, SlowPpt }

impl Metric {
    fn description(self) -> (&'static str, &'static str, f32, f32) {
        match self {
            Self::ApuSlow => ("APU slow", "W", 3.0, 250.0),
            Self::Ppt => ("PPT", "W", 10.0, 500.0),
            Self::Tdc => ("TDC", "A", 5.0, 400.0),
            Self::Edc => ("EDC", "A", 5.0, 600.0),
            Self::Thermal => ("THM", "°C", 50.0, 115.0),
            Self::Stapm => ("STAPM", "W", 3.0, 200.0),
            Self::FastPpt => ("PPT fast", "W", 3.0, 250.0),
            Self::SlowPpt => ("PPT slow", "W", 3.0, 250.0),
        }
    }
}

use Metric::{Edc, FastPpt, Ppt, SlowPpt, Stapm, Tdc, Thermal};

// The measurement is the next little-endian f32 after each limit.
const LEGACY_DESKTOP: &[(Metric, usize)] = &[(Ppt, 0x00), (Tdc, 0x08), (Edc, 0x20), (Thermal, 0x10)];
const RAPHAEL_EARLY: &[(Metric, usize)] = &[(Ppt, 0x00), (Tdc, 0x08), (Edc, 0xa8)];
const RAPHAEL_DC: &[(Metric, usize)] = &[(Ppt, 0x08), (Tdc, 0x20), (Edc, 0xdc), (Thermal, 0x28)];
const RAPHAEL_F4: &[(Metric, usize)] = &[(Ppt, 0x08), (Tdc, 0x20), (Edc, 0xf4), (Thermal, 0x28)];
const RAPHAEL_F8: &[(Metric, usize)] = &[(Ppt, 0x08), (Tdc, 0x20), (Edc, 0xf8), (Thermal, 0x28)];
const GRANITE: &[(Metric, usize)] = &[(Ppt, 0x08), (Tdc, 0x20), (Edc, 0xfc), (Thermal, 0x28)];
const MOBILE: &[(Metric, usize)] = &[(Stapm, 0x00), (FastPpt, 0x08), (SlowPpt, 0x10),
                                    (Tdc, 0x20), (Edc, 0x30), (Thermal, 0x40)];
// ZenSMU ops/pm_table/layouts.rs (citing RyzenAdj lib/api.c): 0x20..0x2C is unmapped
// on Strix Point, VDD TDC sits at 0x30 (SoC TDC 0x38), Tctl at 0x40; no EDC pair.
const STRIX_POINT: &[(Metric, usize)] = &[(Stapm, 0x00), (FastPpt, 0x08), (SlowPpt, 0x10),
                                         (Tdc, 0x30), (Thermal, 0x40)];
const STRIX_HALO: &[(Metric, usize)] = &[(Stapm, 0x00), (FastPpt, 0x08), (SlowPpt, 0x10),
                                        (Tdc, 0x30), (Thermal, 0x58)];

struct Layout {
    name: &'static str,
    min_bytes: usize,
    fields: &'static [(Metric, usize)],
}

fn layout_for(codename: u32, version: u32) -> Option<Layout> {
    let (min_bytes, fields) = match (codename, version) {
        (4 | 6, 0x0024_0802 | 0x0024_0902) => (0x1f8, LEGACY_DESKTOP),
        (4 | 6, 0x0024_0503 | 0x0024_0603 | 0x0024_0703 | 0x0024_0803 | 0x0024_0903)
            => (0x1fc, LEGACY_DESKTOP),
        (12 | 19, 0x002d_0803 | 0x002d_0903) => (0x228, LEGACY_DESKTOP),
        (12 | 19, 0x0038_0505 | 0x0038_0605 | 0x0038_0705 | 0x0038_0804 |
                  0x0038_0805 | 0x0038_0904 | 0x0038_0905) => (0x230, LEGACY_DESKTOP),
        (20, 0x0054_0000) => (0x828, RAPHAEL_EARLY),
        (20, 0x0054_0001) => (0x82c, RAPHAEL_EARLY),
        (20, 0x0054_0100) => (0x618, RAPHAEL_EARLY),
        (20, 0x0054_0101) => (0x61c, RAPHAEL_EARLY),
        (20, 0x0054_0002) => (0x87c, RAPHAEL_DC),
        (20, 0x0054_0003) => (0x89c, RAPHAEL_DC),
        (20, 0x0054_0102) => (0x66c, RAPHAEL_DC),
        (20, 0x0054_0103) => (0x68c, RAPHAEL_DC),
        (20, 0x0054_0004) => (0x8bc, RAPHAEL_F4),
        (20, 0x0054_0005) => (0x8c8, RAPHAEL_F4),
        (20, 0x0054_0104) => (0x6a8, RAPHAEL_F4),
        (20, 0x0054_0105) => (0x6b4, RAPHAEL_F4),
        (20, 0x0054_0108) => (0x6bc, RAPHAEL_F8),
        (20, 0x0054_0208) => (0x8d0, RAPHAEL_F8),
        (23, 0x0062_0105 | 0x0062_1101 | 0x0062_1102) => (0x724, GRANITE),
        (23, 0x0062_0205 | 0x0062_1201 | 0x0062_1202) => (0x994, GRANITE),
        (2 | 17, 0x0037_0000) => (0x794, MOBILE),
        (2 | 17, 0x0037_0001) => (0x884, MOBILE),
        (2 | 17, 0x0037_0002) => (0x88c, MOBILE),
        (2 | 17, 0x0037_0003 | 0x0037_0004) => (0x8ac, MOBILE),
        (2 | 17, 0x0037_0005) => (0x8c8, MOBILE),
        (14, 0x0040_0001) => (0x8d0, MOBILE),
        (14, 0x0040_0002) => (0x928, MOBILE),
        (14, 0x0040_0003) => (0x94c, MOBILE),
        (14, 0x0040_0004 | 0x0040_0005) => (0x944, MOBILE),
        (11, 0x0045_0004) => (0xaa4, MOBILE),
        (11, 0x0045_0005) => (0xab0, MOBILE),
        (21 | 24, 0x004c_0006..=0x004c_0008) => (0x76c, MOBILE),
        (21 | 24, 0x004c_0009) => (0x778, MOBILE),
        (22, 0x005d_0008..=0x005d_000b) => (0xd54, STRIX_POINT),
        (26, 0x0064_0107..=0x0064_010c) => (0xdc0, STRIX_HALO),
        (26, 0x0064_0207..=0x0064_020c) => (0xe50, STRIX_HALO),
        _ => return None,
    };
    let name = if matches!(codename, 4 | 6 | 12 | 19 | 20 | 23) { "desktop" } else { "apu" };
    Some(Layout { name, min_bytes, fields })
}

type Limit = (&'static str, &'static str, f32, f32);

fn decode(layout: &Layout, raw: &[u8]) -> Option<Vec<Limit>> {
    if !(layout.min_bytes..=MAX_TABLE_BYTES).contains(&raw.len()) { return None; }
    layout.fields.iter().map(|&(metric, offset)| decode_pair(raw, metric, offset)).collect()
}

fn decode_pair(raw: &[u8], metric: Metric, offset: usize) -> Option<Limit> {
    let read = |i: usize| Some(f32::from_le_bytes(raw.get(i..i+4)?.try_into().ok()?));
    let (name, unit, lo, hi) = metric.description();
    let (limit, value) = (read(offset)?, read(offset + 4)?);
    if !(lo..=hi).contains(&limit) || !(0.0..=limit * 1.6 + 5.0).contains(&value) {
        return None;
    }
    Some((name, unit, limit, value))
}

// Dragon Range FL1 (ZenSMU a634ccf, ops/pm_table/layouts.rs) and the
// captured 9955HX3D layout. The existing PPT at 0x08 is already Fast PPT.
// Zero or absent optional pairs must not invalidate unrelated PBO readings.
fn with_mobile_limits(layout: &Layout, raw: &[u8], id: u32, version: u32) -> Option<Vec<Limit>> {
    let mut values = decode(layout, raw)?;
    if matches!((id,version), (20,0x0054_0108 | 0x0054_0208) | (23,0x0062_1202))
        && raw.len() == layout.min_bytes {
        for (metric, offset) in [(Stapm,0), (SlowPpt,0x10), (Metric::ApuSlow,0x18)] {
            values.extend(decode_pair(raw,metric,offset));
        }
    }
    Some(values)
}

// Firmware stores integer W/A/°C as f32, sometimes one representable
// step away from the integer (e.g. 108.000007629 A in the 9955HX3D
// capture). Accept at most one ULP; never round genuinely fractional
// limits or use rounded presentation values as rollback baselines.
fn integer_limit(value:f32)->Option<u32> {
    if !value.is_finite() || !(0.0..=1000.0).contains(&value) {return None}
    let rounded=value.round();
    (value.to_bits().abs_diff(rounded.to_bits())<=1).then_some(rounded as u32)
}

pub(crate) fn exact_layout(id: u32, version: u32) -> bool {
    let Some(layout) = layout_for(id, version) else { return false };
    let Ok(raw) = fs::read(format!("{DIR}/pm_table_size")) else { return false };
    size_matches(layout.min_bytes, &raw)
}

fn size_matches(expected: usize, raw: &[u8]) -> bool {
    let bytes = match raw.try_into() {
        Ok(v) => u64::from_le_bytes(v),
        Err(_) => match raw.try_into() {
            Ok(v) => u32::from_le_bytes(v) as u64,
            Err(_) => return false,
        },
    };
    bytes == expected as u64
}

pub(crate) fn read_version() -> Option<u32> {
    let raw = fs::read(format!("{DIR}/pm_table_version")).ok()?;
    if let Ok(text) = std::str::from_utf8(&raw) {
        if let Ok(version) = u32::from_str_radix(text.trim().trim_start_matches("0x"), 16) {
            return Some(version);
        }
    }
    Some(u32::from_le_bytes(raw.as_slice().try_into().ok()?))
}

/// Static metadata suitable for an unprivileged support report.
pub(crate) fn diagnostics() -> Value {
    let text = |name| crate::read_trimmed(std::path::Path::new(&format!("{DIR}/{name}")))
        .ok().filter(|s| s.len() <= 96 && s.bytes().all(|b| b.is_ascii_alphanumeric() || b".+-_".contains(&b)));
    let codename = text("codename").and_then(|s| s.parse::<u32>().ok());
    let version = read_version();
    let layout = codename.zip(version).and_then(|(id, version)| layout_for(id, version));
    json!({
        "driver_version": text("drv_version"),
        "smu_version": text("version"),
        "driver_codename": codename,
        "pm_table_version": version.map(|v| format!("{v:#010x}")),
        "pm_table_layout": layout.as_ref().map(|l| l.name),
        "pm_table_min_bytes": layout.as_ref().map(|l| l.min_bytes),
    })
}

/// Never reconstruct a baseline from rounded presentation values.
pub(crate) fn exact_limits() -> Option<Vec<(&'static str,u32)>> {
    let id=fs::read_to_string(format!("{DIR}/codename")).ok()?.trim().parse().ok()?;
    let version=read_version()?;
    let layout=layout_for(id,version)?;
    let mut raw=Vec::new();
    File::open(format!("{DIR}/pm_table")).ok()?.take((MAX_TABLE_BYTES+1) as u64)
        .read_to_end(&mut raw).ok()?;
    if raw.len()!=layout.min_bytes || read_version()!=Some(version) {return None}
    Some(with_mobile_limits(&layout,&raw,id,version)?.into_iter().filter_map(|(name,_,limit,_)|
        integer_limit(limit).map(|v| (name,v))).collect())
}

/// Clock fields only. Never copy the core sensor map between PM versions.
pub(crate) fn memory_clocks()->Option<Value> {
    let id=fs::read_to_string(format!("{DIR}/codename")).ok()?.trim().parse().ok()?;
    let version=read_version()?;
    let spec=crate::smu::host_spec().ok()?;
    let base=match (spec.family,id,version) {
        (crate::smu::Family::DragonRange,20,0x0054_0004|0x0054_0005|0x0054_0104|0x0054_0105|0x0054_0108)=>0x118,
        (crate::smu::Family::DragonRange,20,0x0054_0208)=>0x11c,
        (crate::smu::Family::FireRange,23,0x0062_1202|0x0062_0105|0x0062_0205)=>0x11c,
        _=>return None,
    };
    let layout=layout_for(id,version)?;
    let mut raw=Vec::new();
    File::open(format!("{DIR}/pm_table")).ok()?.take((MAX_TABLE_BYTES+1) as u64).read_to_end(&mut raw).ok()?;
    if raw.len()!=layout.min_bytes || read_version()!=Some(version) {return None}
    let mhz=|off:usize| {
        let n=f32::from_le_bytes(raw.get(off..off+4)?.try_into().ok()?);
        (100.0..=8000.0).contains(&n).then_some(n)
    };
    let (f,u,m)=(mhz(base)?,mhz(base+16)?,mhz(base+32)?);
    Some(json!({"fclk":f,"uclk":u,"mclk":m,"uclk_mclk":u/m,"fclk_mclk":f/m,
        "fclk_uclk":f/u,"ddr_mts":2.0*m,"version":format!("{version:#010x}")}))
}

/// One sample for the Ryzen monitor. The existing layout and limits fields
/// remain available, with the complete table version on failures as well.
pub fn sample() -> Value {
    if !std::path::Path::new(DIR).is_dir() { return json!({"error": "ryzen_smu is not loaded"}); }
    let Some(version) = read_version() else { return json!({"error": "ryzen_smu exports no PM table here"}) };
    let version_label = format!("{version:#010x}");
    let codename = fs::read_to_string(format!("{DIR}/codename")).ok()
        .and_then(|text| text.trim().parse().ok());
    let Some(layout) = codename.and_then(|id| layout_for(id, version)) else {
        return json!({"error": "PM table layout not recognised for this CPU", "version": version_label});
    };
    let mut raw = Vec::new();
    if let Err(e) = File::open(format!("{DIR}/pm_table"))
        .and_then(|file| file.take((MAX_TABLE_BYTES + 1) as u64).read_to_end(&mut raw))
    {
        return json!({"error": format!("pm_table: {e}"), "version": version_label});
    }
    if codename == Some(23) && raw.len()!=layout.min_bytes {
        return json!({"error":"Unexpected Zen 5 table length","version":version_label,"bytes":raw.len()});
    }
    let Some(values) = with_mobile_limits(&layout, &raw, codename.unwrap_or_default(), version) else {
        return json!({"error": "PM table size or values do not match its layout", "version": version_label});
    };
    let round = |n: f32| (n * 10.0).round() / 10.0;
    let limits: Vec<_> = values.iter().map(|&(name, unit, limit, value)|
        json!({"name": name, "unit": unit, "limit": round(limit), "value": round(value),
               "pct": round(100.0 * value / limit)})).collect();
    let mobile:Vec<_>=limits.iter().filter(|v| matches!(v["name"].as_str(),Some("STAPM"|"PPT fast"|"PPT slow"|"APU slow")))
        .map(|v|json!({"name":v["name"],"headroom_w":v["limit"].as_f64().zip(v["value"].as_f64()).map(|(max,used)|max-used)})).collect();
    json!({"version": version_label, "layout": layout.name, "limits": limits,"dptc":mobile})
}

const FIRE_RANGE_VERSION: u32 = 0x0062_1202;
const FIRE_RANGE_SIZE: usize = 0x994;

fn read_snapshot<R: Read>(mut open: impl FnMut() -> io::Result<R>) -> io::Result<Vec<u8>> {
    let mut retries = 2;
    loop {
        let mut raw = Vec::new();
        match open().and_then(|mut file| file.read_to_end(&mut raw)) {
            Ok(_) => return Ok(raw),
            // The driver reports EAGAIN when a continuation belongs to an old
            // generation. Reopen at offset zero and discard every partial byte.
            Err(e) if e.kind() == io::ErrorKind::WouldBlock && retries > 0 => retries -= 1,
            Err(e) => return Err(e),
        }
    }
}

// Fire Range profile from arabcian/ryzen_smu scripts/monitor_cpu.py (88eb16b).
// PPT Slow, STAPM, EDC value, socket power, L3 temperatures, SVI3 rails and
// per-slot fields are candidate mappings. The UI carries that distinction.
fn decode_fire_range(version: u32, raw: &[u8]) -> Value {
    let version_label = format!("{version:#010x}");
    if version != FIRE_RANGE_VERSION {
        return json!({"error": "unsupported_version", "version": version_label});
    }
    if raw.len() != FIRE_RANGE_SIZE {
        return json!({"error": "table_size", "version": version_label, "bytes": raw.len()});
    }
    let f = |offset: usize| f32::from_le_bytes(raw[offset..offset + 4].try_into().unwrap());
    let pair = |limit: usize| json!({"value": f(limit + 4), "limit": f(limit)});
    let rail = |base: usize| json!({
        "vid": f(base), "voltage": f(base + 4), "current": f(base + 8),
        "power": f(base + 12), "temperature": f(base + 16),
    });
    // Core power is mapped by ZenMaster for the dual-CCD 0x62 layout:
    // https://github.com/HorizonUnix/ZenMaster/blob/7434df1/zenmaster/sensors.py
    // The power and boost-limit blocks also appear at these indices in the
    // related 0x620205 table, as candidates rather than exact-version proof:
    // https://github.com/Kyworn/gnr-smu/blob/def79d6/docs/architectures/granite_ridge/9950X3D.md
    // Core clock and effective clock (GHz) follow ZenMaster's 0x621202 core
    // map. On the dual-CCD 0x620205 table GNR-SMU reads the clock block as
    // FIT-related, so both remain candidates.
    let cores: Vec<_> = (0..16).map(|slot| {
        let offset = slot * 4;
        json!({
            "temperature": f(0x534 + offset), "voltage": f(0x4F4 + offset),
            "c0": f(0x5F4 + offset), "cc1": f(0x634 + offset), "cc6": f(0x674 + offset),
            "power": f(0x4B4 + offset), "boost_limit": f(0x6F4 + offset),
            "clock": f(0x574 + offset), "effective_clock": f(0x5B4 + offset),
        })
    }).collect();
    // Preserve the exact bits for inspection, including non-float fields.
    let raw_words: Vec<_> = raw.chunks_exact(4)
        .map(|word| u32::from_le_bytes(word.try_into().unwrap())).collect();
    json!({
        "version": version_label,
        "raw_words": raw_words,
        "limits": {
            "ppt_fast": pair(0x008), "ppt_slow": pair(0x010), "stapm": pair(0x000),
            "apu_ppt": pair(0x018),
            "tdc": pair(0x020), "edc": pair(0x0FC), "tctl": pair(0x028),
        },
        "socket_power": f(0x068),
        // Candidates. Rail powers and VID: GNR-SMU's 0x620205 profile
        // (gnr_smu/profiles.py, def79d6). APU PPT: the RyzenAdj mobile header.
        // Hotspot and iGPU: GNR-SMU's 0x620105 map. Average clocks: ZenMaster.
        "power": {"cpu": f(0x050), "soc": f(0x054), "vddio": f(0x058), "vdd18": f(0x05C)},
        "vid": {"peak": f(0x048), "current": f(0x04C)},
        "hotspot": f(0x438),
        "igpu": {"power": f(0x1AC), "clock": f(0x1B0)},
        "clocks": {
            "fclk": f(0x11C), "uclk": f(0x12C), "mclk": f(0x13C),
            "fclk_avg": f(0x1C4), "uclk_avg": f(0x1C8), "mclk_avg": f(0x1CC),
        },
        "voltages": {
            "vddcr_soc": f(0x0D8), "vdd_misc": f(0x0EC), "vddp": f(0x434),
            "vddg_iod": f(0x40C), "vddg_ccd": f(0x414),
        },
        "rails": {"cpu": rail(0x0C0), "soc": rail(0x0D4), "misc": rail(0x0E8)},
        "cores": cores,
        "ccd0_l3": f(0x94C),
        "ccd1_l3": f(0x950),
    })
}

fn telemetry_io_error(error: io::Error, source: &str) -> Value {
    let reason = match error.kind() {
        io::ErrorKind::PermissionDenied => "permission",
        io::ErrorKind::NotFound => "missing_file",
        io::ErrorKind::WouldBlock => "stale_read",
        _ => "read_failed",
    };
    json!({"error": reason, "source": source, "detail": error.to_string()})
}

/// A read-only snapshot for the SMU Telemetry tab.
pub fn telemetry() -> Value {
    let dir = Path::new(DIR);
    if let Err(e) = fs::metadata(dir) {
        if e.kind() == io::ErrorKind::NotFound {
            return json!({"error": "missing_driver"});
        }
        return telemetry_io_error(e, DIR);
    }
    let version = match fs::read(dir.join("pm_table_version")) {
        Ok(raw) => match raw.as_slice().try_into() {
            Ok(bytes) => u32::from_le_bytes(bytes),
            Err(_) => return json!({"error": "version_size", "bytes": raw.len()}),
        },
        Err(e) => return telemetry_io_error(e, "pm_table_version"),
    };
    if version != FIRE_RANGE_VERSION {
        return decode_fire_range(version, &[]);
    }
    match read_snapshot(|| File::open(dir.join("pm_table"))) {
        Ok(raw) => {
            let mut sample = decode_fire_range(version, &raw);
            if sample.get("error").is_none() {
                let now = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default();
                sample["sample_ms"] = json!(now.as_millis() as u64);
            }
            sample
        }
        Err(e) => {
            let mut failure = telemetry_io_error(e, "pm_table");
            failure["version"] = json!(format!("{version:#010x}"));
            failure
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn table(v: &[f32]) -> Vec<u8> { v.iter().flat_map(|x| x.to_le_bytes()).collect() }

    #[test]
    fn strix_point_uses_its_own_offsets() {
        // 0x20..0x2C zeroed as on the Zen 5 APUs: the generic MOBILE layout would refuse the table.
        let mut raw = vec![0u8; 0xd54];
        for (offset, value) in [(0x00, 54.0f32), (0x04, 20.0), (0x08, 65.0), (0x0C, 21.0), (0x10, 60.0),
                                (0x14, 20.5), (0x30, 80.0), (0x34, 30.0), (0x40, 95.0), (0x44, 60.0)] {
            raw[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }
        let layout = layout_for(22, 0x005d_000b).unwrap();
        assert!(decode(&Layout { fields: MOBILE, ..layout_for(22, 0x005d_000b).unwrap() }, &raw).is_none());
        let limits = decode(&layout, &raw).unwrap();
        assert!(limits.contains(&("TDC", "A", 80.0, 30.0)));
        assert!(limits.contains(&("THM", "°C", 95.0, 60.0)));
        assert!(!limits.iter().any(|l| l.0 == "EDC"));
    }

    #[test]
    fn fire_range_snapshot_offsets() {
        let mut raw = vec![0; 0x994];
        for (offset, value) in [
            (0x000, 65.0f32), (0x004, 32.5), (0x008, 75.0), (0x00C, 34.875),
            (0x010, 70.0), (0x014, 33.0), (0x020, 90.0), (0x024, 40.0),
            (0x028, 100.0), (0x02C, 66.0), (0x068, 38.0),
            (0x0C0, 1.25), (0x0C4, 1.125), (0x0C8, 24.0), (0x0CC, 27.0), (0x0D0, 50.0),
            (0x0D4, 1.1875), (0x0D8, 1.0625), (0x0DC, 8.0), (0x0E0, 8.5), (0x0E4, 51.0),
            (0x0E8, 0.9375), (0x0EC, 0.875), (0x0F0, 4.0), (0x0F4, 3.5), (0x0F8, 52.0),
            (0x0FC, 125.0), (0x100, 60.0), (0x11C, 2067.0), (0x12C, 2800.0), (0x13C, 3000.0),
            (0x40C, 0.875), (0x414, 0.90625), (0x434, 0.953125),
            (0x4F4, 1.25), (0x534, 65.0), (0x5F4, 19.0), (0x634, 20.0), (0x674, 61.0),
            (0x530, 1.125), (0x570, 75.0), (0x630, 52.0), (0x670, 8.0), (0x6B0, 40.0),
            (0x4B4, 0.25), (0x4F0, 1.5), (0x6F4, 5.5), (0x730, 5.25),
            (0x94C, 58.0), (0x950, 59.0), (0x990, f32::NAN),
            (0x018, 85.0), (0x01C, 0.5), (0x048, 1.375), (0x04C, 0.6875),
            (0x050, 3.25), (0x054, 17.0), (0x058, 9.25), (0x05C, 4.0), (0x438, 67.5),
            (0x1AC, 2.5), (0x1B0, 600.0), (0x1C4, 2066.0), (0x1C8, 2799.0), (0x1CC, 2798.0),
            (0x574, 1.75), (0x5B4, 0.0625), (0x5B0, 1.8125), (0x5F0, 0.046875),
        ] {
            raw[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
        }
        let decoded = decode_fire_range(0x0062_1202, &raw);
        assert_eq!(decoded["version"], "0x00621202");
        assert_eq!(decoded["limits"], json!({
            "ppt_fast": {"limit": 75.0, "value": 34.875}, "ppt_slow": {"limit": 70.0, "value": 33.0},
            "stapm": {"limit": 65.0, "value": 32.5}, "apu_ppt": {"limit": 85.0, "value": 0.5},
            "tdc": {"limit": 90.0, "value": 40.0},
            "edc": {"limit": 125.0, "value": 60.0}, "tctl": {"limit": 100.0, "value": 66.0},
        }));
        assert_eq!(decoded["socket_power"], 38.0);
        assert_eq!(decoded["power"], json!({"cpu": 3.25, "soc": 17.0, "vddio": 9.25, "vdd18": 4.0}));
        assert_eq!(decoded["vid"], json!({"peak": 1.375, "current": 0.6875}));
        assert_eq!(decoded["hotspot"], 67.5);
        assert_eq!(decoded["igpu"], json!({"power": 2.5, "clock": 600.0}));
        assert_eq!(decoded["clocks"], json!({"fclk": 2067.0, "uclk": 2800.0, "mclk": 3000.0,
                                             "fclk_avg": 2066.0, "uclk_avg": 2799.0, "mclk_avg": 2798.0}));
        assert_eq!(decoded["voltages"], json!({
            "vddcr_soc": 1.0625, "vdd_misc": 0.875, "vddp": 0.953125,
            "vddg_iod": 0.875, "vddg_ccd": 0.90625,
        }));
        assert_eq!(decoded["rails"], json!({
            "cpu": {"vid": 1.25, "voltage": 1.125, "current": 24.0, "power": 27.0, "temperature": 50.0},
            "soc": {"vid": 1.1875, "voltage": 1.0625, "current": 8.0, "power": 8.5, "temperature": 51.0},
            "misc": {"vid": 0.9375, "voltage": 0.875, "current": 4.0, "power": 3.5, "temperature": 52.0},
        }));
        assert_eq!(decoded["cores"].as_array().unwrap().len(), 16);
        assert_eq!(decoded["cores"][0], json!({"temperature": 65.0, "voltage": 1.25, "c0": 19.0, "cc1": 20.0,
                                               "cc6": 61.0, "power": 0.25, "boost_limit": 5.5,
                                               "clock": 1.75, "effective_clock": 0.0625}));
        assert_eq!(decoded["cores"][15], json!({"temperature": 75.0, "voltage": 1.125, "c0": 52.0, "cc1": 8.0,
                                                "cc6": 40.0, "power": 1.5, "boost_limit": 5.25,
                                                "clock": 1.8125, "effective_clock": 0.046875}));
        let words = decoded["raw_words"].as_array().unwrap();
        assert_eq!(words.len(), FIRE_RANGE_SIZE / 4);
        assert_eq!(words[0x00C / 4], 34.875f32.to_bits());
        assert_eq!(words[0x990 / 4], f32::NAN.to_bits());
        assert_eq!(decoded["ccd0_l3"], 58.0);
        assert_eq!(decoded["ccd1_l3"], 59.0);
    }

    // Idle Ryzen 9 9955HX3D dump. The checks are the cross-field identities
    // that support the candidate mappings, not just the stored numbers.
    #[test]
    fn fire_range_dump_is_self_consistent() {
        let raw = include_bytes!("../tests/fixtures/pm_table_0x621202.bin");
        let d = decode_fire_range(FIRE_RANGE_VERSION, raw);
        let n = |v: &Value| v.as_f64().unwrap();
        assert!((n(&d["limits"]["tctl"]["value"]) - 65.99).abs() < 0.01);
        assert_eq!(n(&d["limits"]["apu_ppt"]["limit"]), 85.0);
        // Rail power words equal measured voltage times current.
        for rail in ["cpu", "soc", "misc"] {
            let r = &d["rails"][rail];
            let vi = n(&r["voltage"]) * n(&r["current"]);
            assert!((vi - n(&r["power"])).abs() < 0.02 * n(&r["power"]), "{rail}");
        }
        assert_eq!(d["power"]["cpu"], d["rails"]["cpu"]["power"]);
        assert_eq!(d["power"]["soc"], d["rails"]["soc"]["power"]);
        assert_eq!(d["power"]["vddio"], d["rails"]["misc"]["power"]);
        // The four rail powers account for nearly all of socket power.
        let parts: f64 = ["cpu", "soc", "vddio", "vdd18"].iter().map(|k| n(&d["power"][*k])).sum();
        let socket = n(&d["socket_power"]);
        assert!(parts < socket && parts > 0.9 * socket, "{parts} of {socket}");
        assert_eq!(d["vid"]["current"], d["rails"]["cpu"]["vid"]);
        assert!(n(&d["vid"]["peak"]) > n(&d["vid"]["current"]));
        // DDR5-5600: MCLK 2800 MHz, averages track the set clocks.
        assert_eq!(n(&d["clocks"]["mclk"]), 2800.0);
        for clock in ["fclk", "uclk", "mclk"] {
            let (set, avg) = (n(&d["clocks"][clock]), n(&d["clocks"][&format!("{clock}_avg")]));
            assert!((set - avg).abs() < 2.0, "{clock}");
        }
        assert!((n(&d["hotspot"]) - 67.5).abs() < 0.01);
        // On CCD1 the effective clock is the active clock scaled by C0.
        for slot in 8..15 {
            let core = &d["cores"][slot];
            let expected = n(&core["clock"]) * n(&core["c0"]) / 100.0;
            assert!((n(&core["effective_clock"]) / expected - 1.0).abs() < 0.06, "slot {slot}");
            let residency = n(&core["c0"]) + n(&core["cc1"]) + n(&core["cc6"]);
            assert!((residency - 100.0).abs() < 0.6, "slot {slot}");
        }
    }

    #[test]
    fn fire_range_requires_exact_version_and_size() {
        let raw = vec![0; 0x995];
        assert_eq!(decode_fire_range(0x0062_0205, &raw[..0x994]),
            json!({"error": "unsupported_version", "version": "0x00620205"}));
        for size in [0x993, 0x995] {
            assert_eq!(decode_fire_range(0x0062_1202, &raw[..size]),
                json!({"error": "table_size", "version": "0x00621202", "bytes": size}));
        }
    }

    #[test]
    fn snapshot_reopens_after_eagain_in_the_middle() {
        struct Chunks(std::vec::IntoIter<Result<u8, io::ErrorKind>>);
        impl Read for Chunks {
            fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
                match self.0.next().transpose()? {
                    Some(byte) => {
                        buf[0] = byte;
                        Ok(1)
                    }
                    None => Ok(0),
                }
            }
        }
        let mut opens = 0;
        let raw = read_snapshot(|| {
            opens += 1;
            let reads = if opens == 1 {
                vec![Ok(0xaa), Err(io::ErrorKind::WouldBlock)]
            } else {
                vec![Ok(0x11), Ok(0x22)]
            };
            Ok(Chunks(reads.into_iter()))
        });
        assert_eq!(raw.unwrap(), [0x11, 0x22]);
        assert_eq!(opens, 2);
    }

    #[test]
    fn hx_layout_needs_an_exact_size() {
        assert!(size_matches(0x994,&0x994u64.to_le_bytes()));
        assert!(size_matches(0x8d0,&0x8d0u32.to_le_bytes()));
        assert!(!size_matches(0x994,&0x8d0u64.to_le_bytes()));
        assert!(!size_matches(0x994,&[]));
    }

    #[test]
    fn dragon_mobile_limits_are_optional_and_version_specific() {
        for version in [0x0054_0108,0x0054_0208,0x0054_0104] {
            let layout=layout_for(20,version).unwrap();
            let mut v=vec![0.0;layout.min_bytes/4];
            for &(metric,offset) in layout.fields {
                v[offset/4]=match metric { Thermal=>89.0, _=>120.0 };
            }
            let read=|v:&[f32]| with_mobile_limits(&layout,&table(v),20,version).unwrap();
            assert_eq!(read(&v).len(),4);
            v[0]=55.0; v[4]=65.0; v[6]=85.0;
            let d=read(&v);
            if version==0x0054_0104 {assert_eq!(d.len(),4); continue}
            assert_eq!(d[0].0,"PPT");
            assert_eq!(d[4],("STAPM","W",55.0,0.0));
            assert_eq!(d[5],("PPT slow","W",65.0,0.0));
            assert_eq!(d[6],("APU slow","W",85.0,0.0));
            v[0]=f32::NAN;
            assert_eq!(read(&v).len(),6);
        }
    }

    #[test]
    fn desktop_head() {
        let mut v = vec![0.0; 0x994 / 4];
        v[0x08 / 4] = 120.0; v[0x0c / 4] = 85.5;
        v[0x20 / 4] = 95.0; v[0x24 / 4] = 60.0;
        v[0x28 / 4] = 95.0; v[0x2c / 4] = 81.0;
        v[0xfc / 4] = 160.0; v[0x100 / 4] = 140.0;
        let layout = layout_for(23, 0x0062_0205).unwrap();
        let d = decode(&layout, &table(&v)).unwrap();
        assert_eq!(d[0], ("PPT", "W", 120.0, 85.5));
        assert_eq!(d[3].0, "THM");
        assert_eq!(d[2], ("EDC", "A", 160.0, 140.0));
    }

    #[test]
    fn implausible_is_refused() {
        let layout = layout_for(20, 0x0054_0104).unwrap();
        let mut raw = vec![120.0; layout.min_bytes / 4];
        raw[0x08 / 4] = 0.3;
        assert!(decode(&layout, &table(&raw)).is_none());
        assert!(layout_for(20, 0x0099_0000).is_none(), "unknown family");
        assert!(decode(&layout, &table(&[120.0, 85.0])).is_none(), "short table");
    }

    #[test]
    fn apu_head() {
        let mut v = vec![0.0f32; 0xab0 / 4];
        v[0] = 45.0; v[1] = 30.0; v[2] = 65.0; v[3] = 40.0; v[4] = 54.0; v[5] = 35.0;
        v[8] = 60.0; v[9] = 30.0; v[12] = 90.0; v[13] = 50.0; v[16] = 100.0; v[17] = 70.0;
        let layout = layout_for(11, 0x0045_0005).unwrap();
        let d = decode(&layout, &table(&v)).unwrap();
        assert_eq!(d.len(), 6);
        assert_eq!(d[5], ("THM", "°C", 100.0, 70.0));
    }
}


#[cfg(test)]
mod trial_baseline_tests {
    use super::*;
    #[test]
    fn accepts_one_ulp_not_fractional_limits() {
        assert_eq!(integer_limit(108.000_01),Some(108));
        assert_eq!(integer_limit(f32::from_bits(108.0f32.to_bits()-1)),Some(108));
        assert_eq!(integer_limit(f32::from_bits(108.0f32.to_bits()+2)),None);
        assert_eq!(integer_limit(108.01),None);
        assert_eq!(integer_limit(108.5),None);
        assert_eq!(integer_limit(f32::NAN),None);
    }
    #[test]
    fn fire_range_capture_has_usable_pbo_baselines() {
        let raw=include_bytes!("../tests/fixtures/pm_table_0x621202.bin");
        let limits=with_mobile_limits(&layout_for(23,0x0062_1202).unwrap(),raw,23,0x0062_1202).unwrap();
        let exact=|name| limits.iter().find(|v|v.0==name).and_then(|v|integer_limit(v.2));
        assert_eq!(exact("PPT"),Some(75));
        assert_eq!(exact("TDC"),Some(108));
        assert_eq!(exact("EDC"),Some(160));
        assert_eq!(exact("THM"),Some(89));
    }
}
