//! Lenovo Legion Custom-mode fan table, detected by capability rather than model.
//!
//! LENOVO_FAN_METHOD (WMI 92549549-4bde-4f06-ac04-ce8bf898dbaa) is the interface Legion
//! Space / Vantage use on Legion machines; its MOF defines
//!     method 5  Fan_Get_Table: u32 count, then count x u32 levels
//!     method 6  Fan_Set_Table: FSTM u8, FSID u8, FSTL u32, then 10 x u16 levels
//! Nothing here is tied to one model:
//!   * the ACPI method is found through the WMI bus: the block's ACPI device path
//!     (firmware_node/path) + "WM" + its object_id (e.g. \_SB.GZFD.WMAB);
//!   * the machine must answer method 5 with a sane 10-level table, or it is refused;
//!   * every write is read back through method 5, and a mismatch restores the old table.
//!
//! Per-fan RPM/temperature steps (LENOVO_FAN_TABLE_DATA) are parsed from the DSDT
//! when the firmware stores them as static buffers, and the set the firmware serves now is
//! picked by its live RPMs; the curve works without them.
//!
//! Verified on Legion Pro 7 16AFR10H (SMCN19WW/SMCN20WW): the EC keeps the table across
//! reboots, AC changes and profile switches, and follows it in Custom mode (AC only).
//!
//! Legion Pro 5 16IRX8 (82WK), BIOS family KWCN: LenovoLegionToolkit writes this table on any BIOS version, and
//! LenovoLegionLinux measured it on a KWCN54WW laptop (level 9 = 4400/4600 RPM, 10 = 5400/5400 RPM). The calls
//! there are LLT's, byte for byte (see `write_gate`). Not tried by Centurion.
//!
//! Goes through acpi_call, whose reply is cut at 256 chars: method 5's buffer prints as
//! "0xNN, " per byte, so the reply stops around byte 42 — past byte 40, the low byte of
//! the last level, which is all we need (levels are 1..10).

use crate::wmi::{wmi_method_path, wmi_query_path, DSDT};
use serde_json::{json, Value};
use std::fs;
use std::path::Path;

const ACPI_CALL: &str = "/proc/acpi/call";
const FAN_METHOD_GUID: &str = "92549549-4BDE-4F06-AC04-CE8BF898DBAA";
const LEVELS: usize = 10;
/// Lowest allowed fan level for the three hottest temperature steps (third-last, second-last, last).
/// Keep in step with gui/src/fancurvedialog.cpp and fanassist.cpp.
pub const TAIL_FLOORS: [u8; 3] = [3, 5, 7];


fn module() -> Result<(), String> {
    if crate::legion_wmi::acpi_fake().is_some() { return Ok(()); }
    if !Path::new(ACPI_CALL).exists() { crate::modprobe("acpi_call"); }
    if !Path::new(ACPI_CALL).exists() {
        return Err("/proc/acpi/call missing — install the acpi_call module (sys-power/acpi_call)".into());
    }
    Ok(())
}

/// One acpi_call transaction through legion_wmi::acpi_raw: a single
/// descriptor and an exclusive flock around the write→read pair. The module has
/// one global result buffer, so an unlocked caller could read the reply of a
/// concurrent WMAE/WMAA call (Home tab polls) — or have its own reply stolen.
fn acpi_call(cmd: &str) -> Result<String, String> {
    module()?;
    crate::legion_wmi::acpi_raw_fan_table(cmd)
}

/// Same, for pure reads: not recorded in writes.log.
fn acpi_read(cmd: &str) -> Result<String, String> {
    module()?;
    crate::legion_wmi::acpi_raw_read(cmd)
}

/// ACPI path of the LENOVO_FAN_METHOD block's method, e.g. `\_SB.GZFD.WMAB`.
pub fn fan_method_path() -> Result<String, String> {
    wmi_method_path(FAN_METHOD_GUID).map_err(|e| format!("LENOVO_FAN_METHOD: {e}"))
}

fn parse_bytes(out: &str) -> Vec<u8> {
    out.split(|c: char| c == ',' || c == '{' || c == '}' || c.is_whitespace())
        .filter_map(|t| t.strip_prefix("0x").and_then(|h| u8::from_str_radix(h, 16).ok()))
        .collect()
}

/// Whether the table may be written now. A 16IRX8 takes it on a KWCN BIOS and in Custom mode only, as LLT sends it;
/// every other machine is decided by its answer to Fan_Get_Table.
fn write_gate() -> Result<(), String> {
    if !crate::machine::kwcn_family() { return crate::machine::unread_firmware().map_or(Ok(()), Err); }
    if crate::legion_wmi::platform_profile().as_deref() != Some("custom") {
        return Err("switch to the Custom profile first: this model's fan curve is written only there".into());
    }
    Ok(())
}

/// Said when the firmware has not filled the table yet; the interface itself is there.
const EMPTY: &str = "the fan table is still empty: the firmware fills it when the Custom profile is switched on. Switch to Custom, then reload.";

/// Fan_Get_Table through the method; refuses anything that is not a sane 10-level table.
pub fn read_levels(method: &str) -> Result<Vec<u8>, String> {
    // LLT names fan 1 and sensor 1 (two bytes); the other firmware was verified with a plain 0.
    let call = format!("{method} 0 0x05 {}", if crate::machine::kwcn_family() { "b0101" } else { "0" });
    let mut out = acpi_read(&call)?;
    if !out.starts_with('{') {
        // another acpi_call user may have raced us between write and read: retry once
        out = acpi_read(&call)?;
    }
    let b = parse_bytes(&out);
    // count dword + 10 dwords; the tail may be cut by acpi_call, byte 40 is the last we need
    if b.len() < 4 + 4 * (LEVELS - 1) + 1 {
        let raw: String = out.chars().take(120).collect();
        return Err(format!("Fan_Get_Table via {method}: reply too short ({} bytes): '{raw}'", b.len()));
    }
    let count = u32::from_le_bytes([b[0], b[1], b[2], b[3]]);
    if count as usize != LEVELS {
        return Err(format!("Fan_Get_Table reports {count} points, this editor handles {LEVELS}"));
    }
    let levels: Vec<u8> = (0..LEVELS).map(|i| b[4 + 4 * i]).collect();
    // bytes 1..3 of each dword that made it through must be zero
    for i in 0..LEVELS {
        for k in 1..4 {
            if let Some(&x) = b.get(4 + 4 * i + k) {
                if x != 0 { return Err(format!("Fan_Get_Table: level {i} is not a small integer")); }
            }
        }
    }
    if levels.iter().all(|&v| v == 0) { return Err(EMPTY.into()); }
    if levels.iter().any(|&v| !(1..=10).contains(&v)) {
        return Err(format!("Fan_Get_Table returned out-of-range levels {levels:?}"));
    }
    Ok(levels)
}

pub fn validate(levels: &[u8]) -> Result<(), String> {
    if levels.len() != LEVELS { return Err(format!("need exactly {LEVELS} levels")); }
    if levels.iter().any(|&v| !(1..=10).contains(&v)) { return Err("levels must be 1..10".into()); }
    if levels.windows(2).any(|w| w[1] < w[0]) {
        return Err("levels must not decrease (a hotter step may never get a slower fan)".into());
    }
    // Thermal floor: the hottest steps (the EC's last resort before throttling)
    // may never run a slow fan, however quiet the rest of the curve is.
    for (k, &floor) in TAIL_FLOORS.iter().enumerate() {
        let step = LEVELS - TAIL_FLOORS.len() + k;
        if levels[step] < floor {
            return Err(format!("step {} must be at least level {floor} (thermal safety floor: the three hottest steps \
                                need at least {} / {} / {})", step + 1, TAIL_FLOORS[0], TAIL_FLOORS[1], TAIL_FLOORS[2]));
        }
    }
    Ok(())
}

/// Fan_Set_Table's argument. `llt`: as LLT's FanTable.GetBytes sends it, 64 bytes with the length filled in.
fn table_bytes(levels: &[u8], llt: bool) -> Vec<u8> {
    let mut buf = vec![0u8; if llt { 64 } else { 32 }];
    buf[0] = 1; // FSTM
    if llt { buf[2] = LEVELS as u8; } // FSTL
    for (i, &v) in levels.iter().enumerate() { buf[6 + 2 * i] = v; }
    buf
}

fn set_raw(method: &str, levels: &[u8], llt: bool) -> Result<(), String> {
    let hex: String = table_bytes(levels, llt).iter().map(|b| format!("{b:02x}")).collect();
    acpi_call(&format!("{method} 0 0x06 b{hex}")).map(|_| ())
}

pub fn write_levels(method: &str, levels: &[u8]) -> Result<Vec<u8>, String> {
    validate(levels)?;
    write_gate()?;
    let before = read_levels(method)?;
    validate(&before)?;
    let llt = crate::machine::kwcn_family();
    write_checked(&before, levels, |values| set_raw(method, values, llt), || {
        if !llt { return read_levels(method); }
        // LLT trusts the table only when it reads the same 100 ms and 200 ms after the write.
        let read = || { std::thread::sleep(std::time::Duration::from_millis(100)); read_levels(method) };
        let first = read()?;
        if read()? != first { return Err("the table changed by itself after the write".into()); }
        Ok(first)
    })
}

fn write_checked(before: &[u8], levels: &[u8], mut set: impl FnMut(&[u8]) -> Result<(),String>,
                 mut get: impl FnMut() -> Result<Vec<u8>,String>) -> Result<Vec<u8>,String> {
    let result = set(levels).and_then(|_| get());
    if result.as_deref() != Ok(levels) {
        let back = result;
        let _ = set(before);
        let restored = get().ok().as_deref() == Some(before);
        return Err(format!("the firmware did not take the table (read back {back:?}); {}. \
            Extreme mode keeps a fixed table — switch to Custom.",
            if restored { "previous table restored" } else { "could NOT restore the previous table" }));
    }
    Ok(levels.to_vec())
}

fn u16at(b: &[u8], o: usize) -> u16 { u16::from_le_bytes([b[o], b[o + 1]]) }
fn u32at(b: &[u8], o: usize) -> u32 { u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]) }

/// LENOVO_FAN_TABLE_DATA, the WMI data block the DSDT rows below belong to.
const FAN_DATA_GUID: &str = "87FB2A6D-D802-48E7-9208-4576C5F5C8D8";

/// One Custom-mode row: (fan, sensor, rpm[10], temp[10]).
type FanRow = (u16, u32, Vec<u16>, Vec<u16>);

/// The mode a Custom row carries: 0xFF, or 0x100 in some Legion Zone firmware (LenovoLegionLinux names KWCN among them).
const CUSTOM_ROWS: [u16; 2] = [0xFF, 0x100];

/// Custom-mode rows of LENOVO_FAN_TABLE_DATA if the DSDT holds them as static
/// buffers: {u16 mode, u16 fan, u32 10, u16 rpm[10], u32 sensor, u32 10, u16 temp[10]}.
/// The firmware can hold several sets and pick one at run time (16AFR10H: by GPU type, NVS
/// GPTY 7 / 9 / other, which differ in the level-9 RPM); the live block chooses among them.
pub fn fan_data() -> Result<Vec<Value>, String> {
    let aml = fs::read(DSDT).map_err(|e| format!("{DSDT}: {e}"))?;
    let mode = CUSTOM_ROWS.into_iter().find(|&m| !dsdt_rows(&aml, m).is_empty()).unwrap_or(CUSTOM_ROWS[0]);
    let out = pick_rows(dsdt_rows(&aml, mode), &live_rpm(mode));
    if out.is_empty() { return Err("no static fan table data in the DSDT (RPM/°C columns unavailable)".into()); }
    Ok(out)
}

/// Every sane Custom-mode row in the DSDT, in table order, without exact repeats.
fn dsdt_rows(aml: &[u8], mode: u16) -> Vec<FanRow> {
    let mut out: Vec<FanRow> = Vec::new();
    for i in 0..(aml.len() + 1).saturating_sub(56) {
        let b = &aml[i..i + 56];
        if u16at(b, 0) != mode || u32at(b, 4) != 10 || u32at(b, 32) != 10 { continue; }
        let (fid, sensor) = (u16at(b, 2), u32at(b, 28));
        let rpm: Vec<u16> = (0..10).map(|k| u16at(b, 8 + 2 * k)).collect();
        let temp: Vec<u16> = (0..10).map(|k| u16at(b, 36 + 2 * k)).collect();
        let sane = (1..=16).contains(&fid) && sensor < 64
            && rpm.iter().all(|&r| (300..=12000).contains(&r)) && rpm.windows(2).all(|w| w[0] <= w[1])
            && temp.iter().all(|&t| (10..=127).contains(&t)) && temp.windows(2).all(|w| w[0] <= w[1]);
        let row = (fid, sensor, rpm, temp);
        if sane && !out.contains(&row) { out.push(row); }
    }
    out
}

/// One row per (fan, sensor): the one whose RPMs the firmware serves now, else the first
/// in the DSDT (no live data, or none matches).
fn pick_rows(rows: Vec<FanRow>, live: &[(u16, u32, Vec<u16>)]) -> Vec<Value> {
    let mut out: Vec<Value> = Vec::new();
    let mut seen: Vec<(u16, u32)> = Vec::new();
    for (fid, sensor, ..) in &rows {
        if seen.contains(&(*fid, *sensor)) { continue; }
        seen.push((*fid, *sensor));
        let same = |r: &&FanRow| r.0 == *fid && r.1 == *sensor;
        let served = live.iter().find(|l| l.0 == *fid && l.1 == *sensor).map(|l| &l.2);
        let row = served.and_then(|rpm| rows.iter().filter(same).find(|r| &r.2 == rpm))
            .or_else(|| rows.iter().find(same)).expect("seen from rows");
        out.push(json!({"fan": row.0, "sensor": row.1, "rpm": row.2, "temp": row.3}));
    }
    out.sort_by_key(|v| v["fan"].as_u64());
    out
}

/// (fan, sensor, rpm[10]) of the Custom-mode rows the firmware serves now, one acpi_call per
/// instance of LENOVO_FAN_TABLE_DATA. acpi_call cuts the reply near byte 42: past the sensor
/// (bytes 28..31), short of the temperatures, which come from the DSDT row these RPMs pick.
fn live_rpm(mode: u16) -> Vec<(u16, u32, Vec<u16>)> {
    let Ok((path, instances)) = wmi_query_path(FAN_DATA_GUID) else { return Vec::new() };
    (0..instances.min(32)).filter_map(|i| live_row(&parse_bytes(&acpi_read(&format!("{path} 0x{i:x}")).ok()?), mode)).collect()
}

fn live_row(b: &[u8], mode: u16) -> Option<(u16, u32, Vec<u16>)> {
    if b.len() < 32 || u16at(b, 0) != mode || u32at(b, 4) != 10 { return None; }
    Some((u16at(b, 2), u32at(b, 28), (0..10).map(|k| u16at(b, 8 + 2 * k)).collect()))
}

pub fn handle(op: &str, levels: Option<&Value>) -> Value {
    let method = match fan_method_path() {
        Ok(m) => m,
        Err(e) => return json!({"ok": false, "unsupported": true, "error": e}),
    };
    let res = match op {
        "get" => read_levels(&method).map_err(|e| (e != EMPTY, e)),
        "set" => {
            let lv: Option<Vec<u8>> = levels.and_then(Value::as_array).and_then(|a| a.iter()
                .map(|v| v.as_u64().filter(|&x| x <= 255).map(|x| x as u8)).collect());
            match lv {
                // a machine that fails the read probe is unsupported, not merely failing
                Some(lv) => match read_levels(&method) {
                    Err(e) => Err((e != EMPTY, e)),
                    Ok(_) => write_levels(&method, &lv).map_err(|e| (false, e)),
                },
                None => Err((false, "'levels' must be 10 integers".into())),
            }
        }
        _ => Err((false, format!("unknown fan_table op '{op}'"))),
    };
    match res {
        Ok(lv) => {
            let mut v = json!({"ok": true, "levels": lv, "method": method});
            match fan_data() { Ok(f) => v["fans"] = json!(f), Err(e) => v["fans_error"] = json!(e) }
            // The firmware's RPM range per fan (WQAB): the editor marks a level whose RPM lies outside it.
            if let Some(l) = crate::legion_wmi::fan_limits() { v["fan_limits"] = json!(l); }
            v
        }
        Err((unsupported, e)) => json!({"ok": false, "unsupported": unsupported, "error": e}),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    /// A Custom-mode row as the 16AFR10H DSDT stores it (WQA3 buffer layout).
    fn row(fan: u16, sensor: u32, rpm: [u16; 10], temp: [u16; 10]) -> Vec<u8> {
        let mut b = vec![0xFF, 0];
        b.extend(fan.to_le_bytes());
        b.extend(10u32.to_le_bytes());
        for r in rpm { b.extend(r.to_le_bytes()); }
        b.extend(sensor.to_le_bytes());
        b.extend(10u32.to_le_bytes());
        for t in temp { b.extend(t.to_le_bytes()); }
        b.extend([0u8; 16]);  // the buffer's tail
        b
    }

    #[test]
    fn served_rpm_picks_the_gpu_type_set() {
        // 16AFR10H WQA3: GPTY 7 and GPTY 9 differ in the level-9 RPM of fans 1 and 2.
        const T1: [u16; 10] = [38, 41, 44, 47, 127, 127, 127, 127, 127, 127];
        const T2: [u16; 10] = [54, 54, 54, 54, 57, 61, 64, 67, 72, 77];
        let g7 = [1700, 1800, 1900, 2200, 2400, 2800, 3300, 3700, 4000, 5200];
        let g9 = [1700, 1800, 1900, 2200, 2400, 2800, 3300, 3700, 4400, 5200];
        let f2 = [1700, 1800, 1900, 2100, 2400, 2700, 3400, 3800, 4200, 5400];
        let mut aml = vec![0x5B, 0x80];
        for r in [row(1, 1, g7, T1), row(2, 5, f2, T2), row(1, 1, g9, T1), row(1, 1, g7, T1)] { aml.extend(r); }
        let rows = dsdt_rows(&aml, 0xFF);
        assert_eq!(rows.len(), 3, "an exact repeat (the Default case) is one row");
        let first = pick_rows(rows.clone(), &[]);
        assert_eq!(first[0]["rpm"][8], 4000);
        assert_eq!(first[1]["fan"], 2);
        let live = [(1u16, 1u32, g9.to_vec())];
        let served = pick_rows(rows.clone(), &live);
        assert_eq!(served.len(), 2);
        assert_eq!(served[0]["rpm"][8], 4400);
        assert_eq!(served[0]["temp"][0], 38);
        // Live RPMs that match no DSDT row change nothing.
        assert_eq!(pick_rows(rows, &[(1, 1, vec![1; 10])])[0]["rpm"][8], 4000);
        // The live reply is cut near byte 42; the head is enough.
        let head = &row(1, 1, g9, T1)[..42];
        assert_eq!(live_row(head, 0xFF), Some((1, 1, g9.to_vec())));
        assert_eq!(live_row(&head[..30], 0xFF), None);
        let mut other = head.to_vec();
        other[0] = 0x01;
        assert_eq!(live_row(&other, 0xFF), None, "only Custom-mode rows");
        // The same row numbered 0x100.
        let mut zone = row(1, 4, g7, T1);
        zone[..2].copy_from_slice(&0x100u16.to_le_bytes());
        assert!(dsdt_rows(&zone, 0xFF).is_empty() && live_row(&zone, 0xFF).is_none());
        assert_eq!(dsdt_rows(&zone, 0x100), [(1, 4, g7.to_vec(), T1.to_vec())]);
    }

    #[test]
    fn lost_reply_restores_and_verifies() {
        let mut writes = Vec::new();
        let mut reads = [Err("lost reply".to_string()),Ok(vec![8;10])].into_iter();
        let error = write_checked(&[8;10], &[9;10], |v| { writes.push(v.to_vec()); Ok(()) },
            || reads.next().unwrap()).unwrap_err();
        assert_eq!(writes, vec![vec![9;10],vec![8;10]]);
        assert!(error.contains("previous table restored"));
    }
    #[test]
    fn validation() {
        assert!(validate(&[1, 2, 3, 4, 5, 6, 7, 8, 9, 10]).is_ok());
        assert!(validate(&[1, 2, 3, 4, 6, 7, 8, 9, 10, 10]).is_ok());
        assert!(validate(&[2, 1, 3, 4, 5, 6, 7, 8, 9, 10]).is_err());
        assert!(validate(&[0, 1, 3, 4, 5, 6, 7, 8, 9, 10]).is_err());
        assert!(validate(&[1, 2, 3]).is_err());
        assert!(validate(&[1, 1, 1, 1, 1, 1, 1, 3, 5, 6]).is_err());  // last < 7
        assert!(validate(&[1, 1, 1, 1, 1, 1, 1, 1, 1, 7]).is_err());  // second-last and third-last too low
        assert!(validate(&[1, 1, 1, 1, 1, 1, 1, 3, 4, 7]).is_err());  // second-last < 5
        assert!(validate(&[1, 1, 1, 1, 1, 1, 1, 2, 5, 7]).is_err());  // third-last < 3
        assert!(validate(&[1, 1, 1, 1, 1, 1, 1, 3, 5, 7]).is_ok());
    }
    #[test]
    fn truncated_reply() {
        // what acpi_call actually printed on the 16AFR10H (cut at 256 chars)
        let out = "{0x0a, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, \
            0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x07, \
            0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x0a, 0x00,";
        let b = parse_bytes(out);
        assert_eq!(b.len(), 42);
        assert_eq!((0..10).map(|i| b[4 + 4 * i]).collect::<Vec<_>>(), vec![1, 2, 3, 4, 5, 6, 7, 8, 9, 10]);
    }
}

#[cfg(test)]
mod hardening_tests {
    use super::*;
    #[test]
    fn write_error_restores() {
        let mut writes = Vec::new();
        let mut fail = true;
        let e = write_checked(&[5;10], &[6;10], |v| { writes.push(v.to_vec()); if std::mem::take(&mut fail) { Err("EIO".into()) } else { Ok(()) } },
            || Ok(vec![5;10])).unwrap_err();
        assert_eq!(writes, vec![vec![6;10], vec![5;10]]);
        assert!(e.contains("previous table restored"), "{e}");
    }
    #[test]
    fn failed_restore_never_reported_as_success() {
        let e = write_checked(&[5;10], &[6;10], |_| Ok(()), || Err("lost".into())).unwrap_err();
        assert!(e.contains("could NOT restore"), "{e}");
        let mut n = 0;
        let e = write_checked(&[5;10], &[6;10], |_| Ok(()), || { n += 1; if n == 1 { Ok(vec![7;10]) } else { Err("lost after rollback".into()) } }).unwrap_err();
        assert!(e.contains("could NOT restore"), "{e}");
    }
    #[test]
    fn partial_table_is_failure() {
        let mut back = vec![6;10]; back[9] = 5;
        let e = write_checked(&[5;10], &[6;10], |_| Ok(()), { let mut r = vec![Ok(back), Ok(vec![5;10])].into_iter(); move || r.next().unwrap() }).unwrap_err();
        assert!(e.contains("previous table restored"));
    }
    #[test]
    fn tail_floors_enforced() {
        assert!(validate(&[1,1,1,1,1,1,1,1,1,1]).is_err());
    }
}
