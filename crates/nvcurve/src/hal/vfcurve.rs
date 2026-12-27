//! Read and write the V/F curve via NvAPI (port of hal/vfcurve.py).
//!
//! Point indices and deltas are bounds-checked at the sink (build_write_buffer)
//! — not only in safety::validate_write — so no caller can ever produce an
//! out-of-entry write into the SetClockBoostTable struct.

use crate::nvapi::*;
use crate::types::{now_secs, CurveState, Domain, VfPoint};
use std::collections::{BTreeMap, HashMap};
use std::sync::Mutex;

pub type PointDeltas = BTreeMap<i64, i64>;

fn check_point(point: i64) -> Result<usize, String> {
    if (0..CT_POINTS as i64).contains(&point) { Ok(point as usize) }
    else { Err(format!("point {point} out of range (0-{})", CT_POINTS - 1)) }
}

fn check_delta(delta: i64, point: i64) -> Result<i32, String> {
    i32::try_from(delta).map_err(|_| format!(
        "delta {delta} kHz for point {point} does not fit the driver's signed 32-bit freqDelta field"))
}

// ── Boost mask + per-point info (static per GPU; cached) ────────────────────
//
// GetClockBoostMask is NvAPI's ClockClientClkVfPointsGetInfo: after the
// 32-byte mask it carries one 0x18-byte record per point — `type` (0 = a
// programmable frequency point) and `bVoltageBased`. That is the driver's own
// answer to "is this a core V/F point or a memory point", and nvcurve used to
// throw it away and guess from the ClockBoostTable flags instead.

pub const INFO_BASE: usize = 0x44;
pub const INFO_STRIDE: usize = 0x18;
pub const POINT_TYPE_PROG: u32 = 0;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PointInfo { pub kind: u32, pub voltage_based: bool }

#[derive(Clone)]
struct BoostInfo { mask: [u8; 32], points: Vec<PointInfo> }

static MASK_CACHE: Mutex<Option<HashMap<Gpu, BoostInfo>>> = Mutex::new(None);

pub fn parse_point_info(d: &[u8]) -> Vec<PointInfo> {
    if d.len() < INFO_BASE { return Vec::new(); }
    (0..(d.len() - INFO_BASE) / INFO_STRIDE).map(|i| {
        let off = INFO_BASE + i * INFO_STRIDE;
        PointInfo { kind: read_u32(d, off), voltage_based: d[off + 4] != 0 }
    }).collect()
}

fn boost_info(gpu: Gpu) -> Result<BoostInfo, String> {
    if let Some(m) = MASK_CACHE.lock().unwrap_or_else(|p| p.into_inner())
        .as_ref().and_then(|c| c.get(&gpu)) {
        return Ok(m.clone());
    }
    let d = nvcall(fid::GET_CLOCK_BOOST_MASK, gpu, MASK_SIZE, 1, |b| {
        b.bytes_mut()[4..36].fill(0xFF);
    })?;
    let mut mask = [0u8; 32];
    mask.copy_from_slice(&d.bytes()[4..36]);
    let info = BoostInfo { mask, points: parse_point_info(d.bytes()) };
    MASK_CACHE.lock().unwrap_or_else(|p| p.into_inner())
        .get_or_insert_with(HashMap::new).insert(gpu, info.clone());
    Ok(info)
}

/// The next read asks the driver again: an answer from right after a resume must not stay for the whole process.
pub fn forget_boost_info() { *MASK_CACHE.lock().unwrap_or_else(|p| p.into_inner()) = None; }

pub fn get_boost_mask(gpu: Gpu) -> Result<[u8; 32], String> { boost_info(gpu).map(|b| b.mask) }
pub fn get_point_info(gpu: Gpu) -> Result<Vec<PointInfo>, String> { boost_info(gpu).map(|b| b.points) }

fn mask_has(mask: &[u8; 32], point: usize) -> bool { point < 256 && mask[point / 8] & (1 << (point % 8)) != 0 }

// ── V3 status: offset-free base frequency ───────────────────────────────────
//
// ClockClientClkVfPointsGetStatus v3 (same entry point as GetVFPCurve, larger
// struct): header 0x68 bytes (mask, bVfTupleBaseSupported at 0x24), then 255
// records of 348 bytes: type, freq, volt, base tuple {freq, volt, 32 rsvd},
// offset tuple, 256 rsvd. Only the base frequency is taken from it.

const V3_HEADER: usize = 0x68;
const V3_STRIDE: usize = 348;
const V3_SIZE: usize = V3_HEADER + 255 * V3_STRIDE;
const V3_BASE_SUPPORTED: usize = 0x24;
const V3_BASE_FREQ: usize = 12;

/// Err carries the reason the tuples are missing; it ends up in `CurveState::base_note`.
pub fn read_base_freqs(gpu: Gpu) -> Result<Vec<u32>, String> {
    // 88 844 bytes: the version word is MAKE_NVAPI_VERSION's (see nvapi::version_word).
    // Without these tuples every base falls back to freq − delta, which is wrong on
    // capped tops and on points the driver holds ~1000 MHz below stock.
    let mask = get_boost_mask(gpu).map_err(|e| format!("GetClockBoostMask failed: {e}"))?;
    let d = nvcall(fid::GET_VFP_CURVE, gpu, V3_SIZE, 3, |b| b.bytes_mut()[4..36].copy_from_slice(&mask))
        .map_err(|e| format!("GetVFPCurve v3 request failed: {e}"))?;
    parse_v3_base(d.bytes()).ok_or_else(|| "the driver reports no base tuples (bVfTupleBaseSupported = 0)".to_owned())
}

pub fn parse_v3_base(d: &[u8]) -> Option<Vec<u32>> {
    if d.len() < V3_SIZE || d[V3_BASE_SUPPORTED] == 0 { return None; }
    Some((0..255).map(|i| read_u32(d, V3_HEADER + i * V3_STRIDE + V3_BASE_FREQ)).collect())
}

fn fill_mask(mask: &[u8; 32]) -> impl FnOnce(&mut Buf) + '_ {
    move |b| b.bytes_mut()[4..36].copy_from_slice(mask)
}

fn set_mask_bit(bytes: &mut [u8], point: usize) {
    bytes[4 + point / 8] |= 1 << (point % 8);
}

// ── Readers ─────────────────────────────────────────────────────────────────

/// Base V/F curve: [(freq_kHz, volt_uV)].
pub fn read_vfp_curve(gpu: Gpu) -> Result<Vec<(u32, u32)>, String> {
    let mask = get_boost_mask(gpu).map_err(|e| format!("GetClockBoostMask failed: {e}"))?;
    let d = nvcall(fid::GET_VFP_CURVE, gpu, VFP_SIZE, 1, fill_mask(&mask))?;
    let n = (d.len() - VFP_BASE) / VFP_STRIDE;
    Ok((0..n).map(|i| {
        let off = VFP_BASE + i * VFP_STRIDE;
        (d.u32_at(off), d.u32_at(off + 4))
    }).collect())
}

pub fn read_clock_table_raw(gpu: Gpu) -> Result<Buf, String> {
    let mask = get_boost_mask(gpu).map_err(|e| format!("GetClockBoostMask failed: {e}"))?;
    nvcall(fid::GET_CLOCK_BOOST_TABLE, gpu, CT_SIZE, 1, fill_mask(&mask))
}

/// (delta_kHz, flags) per entry.
pub fn parse_ct_entries(d: &[u8]) -> Vec<(i32, u32)> {
    if d.len() < CT_BASE { return Vec::new(); }
    (0..(d.len() - CT_BASE) / CT_STRIDE).map(|i| {
        let base = CT_BASE + i * CT_STRIDE;
        (read_i32(d, base + CT_DELTA_OFF), read_u32(d, base))
    }).collect()
}

pub fn read_clock_offsets(gpu: Gpu) -> Result<Vec<i32>, String> {
    let d = read_clock_table_raw(gpu)?;
    Ok(parse_ct_entries(d.bytes()).into_iter().map(|(delta, _)| delta).collect())
}

/// All nine raw u32 fields of one entry (freqDelta signed), for diagnostics.
pub fn read_clock_entry_full(data: &[u8], point: i64) -> Result<Vec<(String, i64)>, String> {
    let p = check_point(point)?;
    let base = CT_BASE + p * CT_STRIDE;
    if base + 36 > data.len() {
        return Err(format!("ClockBoostTable buffer too short for point {point} ({} bytes)", data.len()));
    }
    let mut out: Vec<(String, i64)> = (0..9).map(|j| {
        let off = base + j * 4;
        let v = if j == 5 { read_i32(data, off) as i64 } else { read_u32(data, off) as i64 };
        (format!("field_{j:02}_0x{:02X}", j * 4), v)
    }).collect();
    let delta = out[5].1;
    out.push(("freqDelta_kHz".into(), delta));
    Ok(out)
}

/// Domain per point from the driver's point info, if it is usable: at least
/// one programmable voltage-based point, and every such point before every
/// other one (core curve first, memory after — the layout of every known
/// GPU). Anything else falls back to the flags heuristic, so a driver that
/// fills the records differently can't silently reclassify points.
fn domains_from_info(n: usize, info: &[PointInfo]) -> Option<Vec<Domain>> {
    if info.len() < n { return None; }
    let d: Vec<Domain> = info[..n].iter()
        .map(|p| if p.kind == POINT_TYPE_PROG && p.voltage_based { Domain::Gpu } else { Domain::Memory })
        .collect();
    let first_mem = d.iter().position(|x| *x == Domain::Memory).unwrap_or(n);
    let core_ok = first_mem > 0 && d[first_mem..].iter().all(|x| *x == Domain::Memory);
    core_ok.then_some(d)
}

fn merge(vfp: &[(u32, u32)], ct: &[(i32, u32)], info: Option<&[PointInfo]>, base: Option<&[u32]>,
         gpu_name: &str) -> CurveState {
    let n = vfp.iter().position(|&(f, v)| f == 0 && v == 0).unwrap_or(vfp.len());
    let from_info = info.and_then(|i| domains_from_info(n, i));
    let mut points = Vec::with_capacity(n);
    let mut in_memory = false;
    for (i, &(freq, volt)) in vfp[..n].iter().enumerate() {
        let (delta, flags) = ct.get(i).copied().unwrap_or((0, 0));
        if flags == 1 { in_memory = true; }
        let domain = match &from_info {
            Some(d) => d[i],
            None => if in_memory { Domain::Memory } else { Domain::Gpu },
        };
        let base_khz = base.and_then(|b| b.get(i).copied()).filter(|&b| b > 0);
        points.push(VfPoint { index: i, freq_khz: freq, base_khz, volt_uv: volt, delta_khz: delta, domain });
    }
    CurveState {
        points, timestamp: now_secs(), gpu_name: gpu_name.to_owned(),
        domain_source: if from_info.is_some() { "point-info" } else { "flags" },
        base_note: String::new(),
    }
}

pub fn read_curve(gpu: Gpu, gpu_name: &str) -> Result<CurveState, String> {
    read_curve_with_raw_ct(gpu, gpu_name).map(|(s, _)| s)
}

/// read_curve() plus the raw ClockBoostTable it fetched, so writers can
/// reuse it as the write baseline (one driver round-trip instead of two).
pub fn read_curve_with_raw_ct(gpu: Gpu, gpu_name: &str) -> Result<(CurveState, Buf), String> {
    let vfp = read_vfp_curve(gpu)?;
    let raw = read_clock_table_raw(gpu)?;
    let info = get_point_info(gpu).ok();
    let base = read_base_freqs(gpu);
    let mut state = merge(&vfp, &parse_ct_entries(raw.bytes()), info.as_deref(), base.as_deref().ok(), gpu_name);
    state.base_note = if let Err(e) = &base {
        format!("unavailable: {e}")
    } else if !state.points.iter().any(|p| p.base_khz.is_some()) {
        "unavailable: every V3 base tuple is 0".into()
    } else if !v3_agrees(&state) {
        let why = v3_disagreement(&state);
        log::warn!("V3 base tuples disagree with the V/F status on unmodified points — ignored, freq − delta is used ({why})");
        for p in &mut state.points { p.base_khz = None; }
        format!("unavailable: V3 rejected by the V1 cross-check ({why})")
    } else {
        "V3 base tuples in use".into()
    };
    Ok((state, raw))
}

/// Largest V1/V3 disagreement accepted on an offset-free point (the base moves in 7.5/15 MHz steps).
const V3_AGREE_KHZ: i64 = 30_000;
/// Clocks this close are the same step.
pub const CLOCK_STEP_KHZ: i64 = 15_000;

/// The V3 layout is NVIDIA-private: its base tuples are trusted only where they can be checked —
/// GPU points with no offset that are not on the curve's top plateau (a core cap or the clock
/// ceiling clamps the V1 frequency there, which is exactly why the base tuple is needed).
fn v3_agrees(state: &CurveState) -> bool {
    let gpu = || state.points.iter().filter(|p| p.domain == Domain::Gpu && p.freq_khz > 0);
    let top = gpu().map(|p| p.freq_khz).max().unwrap_or(0);
    // `all()` of an empty set is true: never trust an NVIDIA-private layout
    // without at least two independent, non-plateau zero-offset anchors.
    let anchors: Vec<_> = gpu().filter(|p| p.delta_khz == 0 && p.freq_khz < top).collect();
    let independent: std::collections::HashSet<_> = anchors.iter().map(|p| p.freq_khz).collect();
    if independent.len() >= 2 {
        return anchors.iter().all(|p| p.base_khz.is_some_and(|b|
            (i64::from(b) - i64::from(p.freq_khz)).abs() <= V3_AGREE_KHZ));
    }
    // (Almost) every point carries an offset: below the plateau the driver runs base + delta, which checks
    // the tuple as well. Deep negative offsets are held at other clocks and prove nothing. More agreeing
    // points are asked for than with untouched ones.
    let modified: Vec<_> = gpu().filter(|p| p.freq_khz < top && p.delta_khz >= -500_000).collect();
    let distinct: std::collections::HashSet<_> = modified.iter().map(|p| p.freq_khz).collect();
    distinct.len() >= 4 && modified.iter().all(|p| p.base_khz.is_some_and(|b|
        (i64::from(b) + i64::from(p.delta_khz) - i64::from(p.freq_khz)).abs() <= V3_AGREE_KHZ))
}

/// Why `v3_agrees` said no, for the log and `base_note` only — the decision itself stays in `v3_agrees`.
fn v3_disagreement(state: &CurveState) -> String {
    let gpu = || state.points.iter().filter(|p| p.domain == Domain::Gpu && p.freq_khz > 0);
    let top = gpu().map(|p| p.freq_khz).max().unwrap_or(0);
    let anchors: Vec<&VfPoint> = gpu().filter(|p| p.delta_khz == 0 && p.freq_khz < top).collect();
    let distinct: std::collections::HashSet<_> = anchors.iter().map(|p| p.freq_khz).collect();
    if distinct.len() < 2 {
        return format!("{} zero-offset point(s) below the top plateau at {} distinct frequency(ies), 2 needed",
                       anchors.len(), distinct.len());
    }
    let bad: Vec<&&VfPoint> = anchors.iter()
        .filter(|p| !p.base_khz.is_some_and(|b| (i64::from(b) - i64::from(p.freq_khz)).abs() <= V3_AGREE_KHZ)).collect();
    let shown: Vec<String> = bad.iter().take(4).map(|p| format!("point {} V1 {} vs V3 {} kHz", p.index, p.freq_khz,
        p.base_khz.map_or_else(|| "none".to_owned(), |b| b.to_string()))).collect();
    format!("{} of {} zero-offset anchors differ from V3 by more than {V3_AGREE_KHZ} kHz, e.g. {}",
            bad.len(), anchors.len(), shown.join("; "))
}

// ── Writers ─────────────────────────────────────────────────────────────────

/// Builds a SetClockBoostTable buffer from `current_raw`, changing only the
/// requested entries' freqDelta and (sparse mode) only their mask bits.
/// The whole request is validated before any byte is touched.
pub fn build_write_buffer(
    gpu: Gpu,
    deltas: &PointDeltas,
    full_mask: bool,
    current_raw: Option<&[u8]>,
) -> Result<Buf, String> {
    let mut checked = Vec::with_capacity(deltas.len());
    for (&p, &d) in deltas {
        checked.push((check_point(p).map_err(|e| format!("Rejected unsafe write: {e}"))?,
                      check_delta(d, p).map_err(|e| format!("Rejected unsafe write: {e}"))?));
    }

    let owned;
    let raw = match current_raw {
        Some(r) => r,
        None => {
            owned = read_clock_table_raw(gpu).map_err(|e| format!("Cannot read current ClockBoostTable: {e}"))?;
            owned.bytes()
        }
    };
    if raw.len() < CT_SIZE {
        return Err(format!("ClockBoostTable buffer is {} bytes, expected at least {CT_SIZE} — \
                            refusing to build a write buffer", raw.len()));
    }

    let mut buf = Buf::from_bytes(&raw[..CT_SIZE]);
    buf.put_u32(0, (1 << 16) | CT_SIZE as u32);

    if full_mask {
        let mask = get_boost_mask(gpu).map_err(|e| format!("Cannot read boost mask: {e}"))?;
        buf.bytes_mut()[4..36].copy_from_slice(&mask);
    } else {
        buf.bytes_mut()[4..36].fill(0);
        for &(p, _) in &checked { set_mask_bit(buf.bytes_mut(), p); }
    }
    for &(p, d) in &checked {
        buf.put_i32(CT_BASE + p * CT_STRIDE + CT_DELTA_OFF, d);
    }
    Ok(buf)
}

/// Lowest delta that keeps point `p` at ≥ 1 MHz (kHz), from the offset-free
/// base frequency. Without the V3 base tuple the base is estimated both ways
/// (reported freq, and reported freq − current delta) and the higher floor is
/// used, which is right whichever the driver reports.
pub fn floor_delta_khz(p: &VfPoint) -> i64 {
    let base = match p.base_khz {
        Some(b) => i64::from(b),
        None => (p.freq_khz as i64).min(p.freq_khz as i64 - p.delta_khz as i64),
    };
    // Never positive: with a base under 1 MHz (bad/garbled read) the "floor"
    // turned a requested negative delta into a positive one — an undervolt
    // silently written as an overclock.
    (1000 - base).min(0)
}

/// Raises every delta that would drive its point to 0 MHz or below up to the
/// floor, instead of only warning (the driver's own handling of a negative
/// point frequency is undefined). Returns one note per clamped point.
pub fn clamp_to_floor(deltas: &mut PointDeltas, state: &CurveState) -> Vec<String> {
    let mut notes = Vec::new();
    for (&p, d) in deltas.iter_mut() {
        let Some(pt) = usize::try_from(p).ok().and_then(|i| state.points.get(i)) else { continue };
        if pt.freq_khz == 0 { continue; }
        let floor = floor_delta_khz(pt);
        if *d < floor {
            notes.push(format!("point {p}: {:+} MHz would reach 0 MHz — clamped to {:+} MHz", *d / 1000, floor / 1000));
            *d = floor;
        }
    }
    notes
}

/// No implicit clamp tolerance: a driver-clamped offset has a different shape
/// and must not be reported as an applied profile.
pub fn readback_matches(expected: i64, got: i64) -> bool {
    got == expected
}

/// Missing indices, invalid indices and driver-normalized offsets are failures.
/// Do not use `filter_map` here: that silently discards a failed readback.
pub fn verify_readback(deltas: &PointDeltas, readback: &[i32]) -> Vec<String> {
    deltas.iter().filter_map(|(&p, &expected)| {
        match usize::try_from(p).ok().and_then(|i| readback.get(i)) {
            None => Some(format!("point {p}: missing from ClockBoostTable read-back")),
            Some(&got) if !readback_matches(expected, i64::from(got)) => Some(format!(
                "point {p}: expected {:+} kHz, read {:+} kHz", expected, got)),
            Some(_) => None,
        }
    }).collect()
}

/// The checked, *already prepared* profile write. The floor-clamping helper
/// intentionally does not run here: adjusting a validated offset after the
/// flatten preflight would invalidate that preflight without updating readback.
pub fn write_prepared_offsets(gpu: Gpu, deltas: &PointDeltas, raw: &[u8]) -> (i32, String) {
    if deltas.is_empty() { return (0, "no points to write".into()); }
    let mask = match get_boost_mask(gpu) {
        Ok(m) => m,
        Err(e) => return (-999, format!("Cannot validate GPU point mask: {e}")),
    };
    for &p in deltas.keys() {
        if usize::try_from(p).map_or(true, |i| !mask_has(&mask, i)) {
            return (-998, format!("Refused point {p}: not programmable in GPU point mask"));
        }
    }
    let mut buf = match build_write_buffer(gpu, deltas, false, Some(raw)) {
        Ok(b) => b,
        Err(e) => return (-998, e),
    };
    nvcall_raw(fid::SET_CLOCK_BOOST_TABLE, gpu, &mut buf)
}

/// One best-effort offset restore after an unsuccessful write. An Xid may make
/// even rollback impossible; return that failure instead of claiming recovery.
pub fn restore_offsets_verified(gpu: Gpu, expected: &PointDeltas) -> Result<(), String> {
    let raw = read_clock_table_raw(gpu)?;
    let (rc, why) = write_prepared_offsets(gpu, expected, raw.bytes());
    if rc != 0 { return Err(format!("CT restore write failed {rc}: {why}")); }
    let observed = read_clock_offsets(gpu)?;
    let errors = verify_readback(expected, &observed);
    if errors.is_empty() { Ok(()) }
    else { Err(format!("CT restore verification failed: {}", errors.join("; "))) }
}

/// Whether a failed write may have changed the GPU. Only our own rejections (-998) and setup failures
/// before the driver took the table (-999) surely did not: Linux NvAPI errors are small negative codes.
pub fn write_may_have_landed(rc: i32, detail: &str) -> bool {
    match rc {
        0 | -998 => false,
        -999 => detail.contains("write returned success"),
        _ => true,
    }
}

/// Returns (driver return code, description). -997 = read-back mismatch,
/// -998 = rejected, -999 = setup/verification failure.
/// Deltas below a point's floor are clamped first (reported in the description).
pub fn write_offsets(gpu: Gpu, deltas: &PointDeltas, dry_run: bool, full_mask: bool,
                     current_raw: Option<&[u8]>) -> (i32, String) {
    // Nothing to change (e.g. a domain-wide reset on a GPU that has no point of that domain):
    // never send a ClockBoostTable with an empty mask to the driver.
    if deltas.is_empty() { return (0, "no points to write".into()); }
    // Validate untrusted deltas BEFORE requiring a GPU read, including dry-run.
    // A valid i32 can still be outside the driver's physically supported range.
    let invalid = crate::safety::validate_write(deltas, MAX_DELTA_KHZ);
    if !invalid.is_empty() { return (-998, format!("Rejected unsafe write: {}", invalid.join("; "))); }
    let mut deltas = deltas.clone();
    let mut notes = Vec::new();
    if deltas.values().any(|&d| d < 0) {
        // Without the current base V/F curve, a negative delta may push an
        // unknown point to 0 MHz. Never continue without the floor check.
        match read_curve(gpu, "") {
            Ok(state) => {
                for (&p, &delta) in &deltas {
                    if delta >= 0 { continue; }
                    let active = usize::try_from(p).ok().and_then(|i| state.points.get(i))
                        .is_some_and(|pt| pt.index as i64 == p && pt.freq_khz > 0);
                    if !active {
                        return (-998, format!("Rejected unsafe write: negative delta on unpopulated V/F point {p}"));
                    }
                }
                notes = clamp_to_floor(&mut deltas, &state);
            }
            Err(e) => return (-999, format!("Cannot validate negative delta floor: {e}")),
        }
    }
    // Mask discovery is mandatory: an unreadable mask is NOT an all-points
    // authorization. This is particularly important after a driver Xid.
    let mask = match get_boost_mask(gpu) {
        Ok(mask) => mask,
        Err(e) => return (-999, format!("Cannot validate GPU V/F point mask: {e}")),
    };
    if let Some(&p) = deltas.keys().find(|&&p| usize::try_from(p).map_or(true, |i| !mask_has(&mask, i))) {
        return (-998, format!("Rejected unsafe write: point {p} is not in this GPU's V/F point mask"));
    }
    // If the caller supplied a CT baseline, refuse a stale read-modify-write.
    // A third-party controller may update the curve without our process lock.
    if let Some(raw) = current_raw {
        let before: Vec<i32> = parse_ct_entries(raw).iter().map(|&(d, _)| d).collect();
        match read_clock_offsets(gpu) {
            Ok(now) if now == before => {},
            Ok(_) => return (-999, "ClockBoostTable changed after the supplied baseline; write refused".into()),
            Err(e) => return (-999, format!("Cannot verify ClockBoostTable baseline: {e}")),
        }
    }
    let mut buf = match build_write_buffer(gpu, &deltas, full_mask, current_raw) {
        Ok(b) => b,
        Err(e) if e.starts_with("Rejected") => return (-998, e),
        Err(e) => return (-999, e),
    };
    let suffix = if notes.is_empty() { String::new() } else { format!(" [{}]", notes.join("; ")) };
    if dry_run {
        return (0, format!("DRY RUN — buffer built but not sent to driver{suffix}"));
    }
    let (rc, d) = nvcall_raw(fid::SET_CLOCK_BOOST_TABLE, gpu, &mut buf);
    if rc != 0 { return (rc, format!("{d}{suffix}")); }
    // NvAPI can return success while the driver clamps or drops a delta.
    // No unverified write is allowed to be reported as successful.
    match read_clock_offsets(gpu) {
        Err(e) => (-999, format!("write returned success but read-back failed: {e}{suffix}")),
        Ok(observed) => {
            let mismatches = verify_readback(&deltas, &observed);
            if mismatches.is_empty() { (0, format!("{d}; verified {} CT points{suffix}", deltas.len())) }
            else { (-997, format!("write returned success but CT read-back mismatched: {}{suffix}", mismatches.join("; "))) }
        }
    }
}

fn write_domain(gpu: Gpu, filter: Option<Domain>, delta: i64, dry_run: bool, empty_msg: Option<&str>)
    -> (i32, String)
{
    let (curve, raw) = match read_curve_with_raw_ct(gpu, "") {
        Ok(v) => v,
        Err(e) => return (-999, format!("Failed to read curve: {e}")),
    };
    let deltas: PointDeltas = curve.points.iter()
        .filter(|p| filter.map_or(true, |d| p.domain == d))
        .map(|p| (p.index as i64, delta)).collect();
    if deltas.is_empty() {
        if let Some(m) = empty_msg { return (-999, m.into()); }
    }
    write_offsets(gpu, &deltas, dry_run, false, Some(raw.bytes()))
}

/// Position (among the GPU-core points) from which a global core offset applies — LACT's curve
/// shift works on the points from 30 % of the curve up (127 → 38): idle/low-voltage points stay stock.
pub fn core_offset_start(gpu_points: usize) -> usize { gpu_points * 30 / 100 }

/// Global core offset: every GPU-core point from `core_offset_start` up (the ones below get 0).
pub fn global_offset_deltas(curve: &CurveState, delta_khz: i64) -> PointDeltas {
    let gpu: Vec<i64> = curve.points.iter().filter(|p| p.domain == Domain::Gpu).map(|p| p.index as i64).collect();
    let start = core_offset_start(gpu.len());
    gpu.iter().enumerate().map(|(k, &i)| (i, if k >= start { delta_khz } else { 0 })).collect()
}

/// LACT's "Flatten right" resolved against `curve` (read just before the write): every GPU point
/// from index `from` up gets delta = target − its base, so it runs at exactly `mhz`. The base is
/// the driver's offset-free V3 base tuple (freq − delta without it). Computing this at write time
/// instead of from an earlier read is what keeps the top flat: the base curve moves in 7.5/15 MHz
/// steps with temperature, and stale bases left the top points 8–23 MHz above the target.
pub fn flatten_deltas(curve: &CurveState, from: i64, mhz: i64) -> Result<PointDeltas, String> {
    if from < 0 || mhz <= 0 { return Err("flatten_from / flatten_mhz must be positive and present".into()); }
    let target = mhz.checked_mul(1000).ok_or("flatten MHz overflows kHz")?;
    let mut out = PointDeltas::new();
    for pt in curve.points.iter().filter(|pt| pt.domain == Domain::Gpu && pt.index as i64 >= from && pt.freq_khz > 0) {
        let base = pt.base_freq_khz();
        let delta = target.checked_sub(base).ok_or("flatten delta overflow")?;
        i32::try_from(delta).map_err(|_| format!("flatten point {} overflows i32", pt.index))?;
        out.insert(pt.index as i64, delta);
    }
    if out.is_empty() { return Err(format!("flatten_from {from} selects no active GPU V/F points")); }
    Ok(out)
}

/// Global core offset (see `global_offset_deltas`).
pub fn write_global_offset(gpu: Gpu, delta_khz: i64, dry_run: bool) -> (i32, String) {
    let (curve, raw) = match read_curve_with_raw_ct(gpu, "") {
        Ok(v) => v,
        Err(e) => return (-999, format!("Failed to read curve: {e}")),
    };
    write_offsets(gpu, &global_offset_deltas(&curve, delta_khz), dry_run, false, Some(raw.bytes()))
}

/// Uniform offset on every memory-domain point (discovered, never assumed).
pub fn write_memory_offset(gpu: Gpu, delta_khz: i64, dry_run: bool) -> (i32, String) {
    write_domain(gpu, Some(Domain::Memory), delta_khz, dry_run, Some("No memory-domain points found in curve"))
}

pub fn reset_memory_offsets(gpu: Gpu, dry_run: bool) -> (i32, String) {
    write_domain(gpu, Some(Domain::Memory), 0, dry_run, Some("No memory-domain points found in curve"))
}

pub fn reset_offsets(gpu: Gpu, dry_run: bool) -> (i32, String) {
    write_domain(gpu, Some(Domain::Gpu), 0, dry_run, None)
}

/// Zero every populated point on whatever GPU is present (no hardcoded range).
pub fn reset_all_offsets(gpu: Gpu, dry_run: bool) -> (i32, String) {
    write_domain(gpu, None, 0, dry_run, Some("No populated points found in curve"))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn table() -> Vec<u8> {
        let mut t = vec![0u8; CT_SIZE];
        t[..4].copy_from_slice(&((1u32 << 16) | CT_SIZE as u32).to_le_bytes());
        t[4..36].fill(0xAB);
        t
    }

    #[test]
    fn driver_errors_may_have_landed() {
        for rc in [-1, -5, 1, -997] { assert!(super::write_may_have_landed(rc, ""), "{rc}"); }
        assert!(super::write_may_have_landed(-999, "write returned success but read-back failed: x"));
        for (rc, d) in [(0, ""), (-998, "Rejected"), (-999, "Cannot verify ClockBoostTable baseline")] {
            assert!(!super::write_may_have_landed(rc, d), "{rc}");
        }
    }
    #[test]
    fn sparse_write_touches_only_target() {
        let raw = table();
        let mut d = PointDeltas::new();
        d.insert(0, 150_000);
        d.insert(9, -30_000);
        let b = build_write_buffer(Gpu(0), &d, false, Some(&raw)).unwrap();
        let bytes = b.bytes();
        assert_eq!(bytes[4], 0b0000_0001);
        assert_eq!(bytes[5], 0b0000_0010);
        assert!(bytes[6..36].iter().all(|&x| x == 0));
        assert_eq!(read_i32(bytes, CT_BASE + CT_DELTA_OFF), 150_000);
        assert_eq!(read_i32(bytes, CT_BASE + 9 * CT_STRIDE + CT_DELTA_OFF), -30_000);
        assert_eq!(read_i32(bytes, CT_BASE + CT_STRIDE + CT_DELTA_OFF), 0);
        // untouched region identical
        assert_eq!(&bytes[36..CT_BASE], &raw[36..CT_BASE]);
    }

    #[test]
    fn rejects_bad_points_and_deltas() {
        let raw = table();
        for (p, dl) in [(-1i64, 0i64), (CT_POINTS as i64, 0), (0, i64::from(i32::MAX) + 1)] {
            let mut d = PointDeltas::new();
            d.insert(p, dl);
            let (rc, _) = write_offsets(Gpu(0), &d, true, false, Some(&raw));
            assert_eq!(rc, -998);
        }
    }

    #[test]
    fn short_baseline_refused() {
        let mut d = PointDeltas::new();
        d.insert(0, 0);
        assert!(build_write_buffer(Gpu(0), &d, false, Some(&[0u8; 100])).is_err());
    }

    #[test]
    fn merge_marks_memory_domain() {
        let vfp = vec![(1000, 700), (1100, 710), (5000, 0), (0, 0), (9, 9)];
        let ct = vec![(0, 0), (5, 0), (7, 1)];
        let s = merge(&vfp, &ct, None, None, "x");
        assert_eq!(s.points.len(), 3);
        assert_eq!(s.points[1].domain, Domain::Gpu);
        assert_eq!(s.points[2].domain, Domain::Memory);
        assert_eq!(s.points[1].delta_khz, 5);
        assert_eq!(s.domain_source, "flags");
    }

    fn info(kinds: &[(u32, bool)]) -> Vec<PointInfo> {
        kinds.iter().map(|&(kind, v)| PointInfo { kind, voltage_based: v }).collect()
    }

    #[test]
    fn point_info_decides_the_domain() {
        let vfp = vec![(1000, 700), (1100, 710), (8000, 0), (8000, 0)];
        // flags would call point 1 memory (flags==1); the driver's point info says core
        let ct = vec![(0, 0), (0, 1), (0, 1), (0, 1)];
        let pi = info(&[(0, true), (0, true), (1, false), (1, false)]);
        let s = merge(&vfp, &ct, Some(&pi), None, "x");
        assert_eq!(s.domain_source, "point-info");
        assert_eq!(s.points.iter().map(|p| p.domain).collect::<Vec<_>>(),
                   vec![Domain::Gpu, Domain::Gpu, Domain::Memory, Domain::Memory]);
        // interleaved core/memory records are not trusted → flags
        let bad = info(&[(0, true), (1, false), (0, true), (1, false)]);
        assert_eq!(merge(&vfp, &ct, Some(&bad), None, "x").domain_source, "flags");
        // no core point at all → flags
        let none = info(&[(1, false); 4]);
        assert_eq!(merge(&vfp, &ct, Some(&none), None, "x").domain_source, "flags");
    }

    #[test]
    fn point_info_parsing() {
        let mut d = vec![0u8; INFO_BASE + 3 * INFO_STRIDE];
        d[INFO_BASE + 4] = 1;
        d[INFO_BASE + INFO_STRIDE..INFO_BASE + INFO_STRIDE + 4].copy_from_slice(&1u32.to_le_bytes());
        let p = parse_point_info(&d);
        assert_eq!(p[0], PointInfo { kind: 0, voltage_based: true });
        assert_eq!(p[1], PointInfo { kind: 1, voltage_based: false });
        assert_eq!(MASK_SIZE, INFO_BASE + 255 * INFO_STRIDE);  // the buffer nvcurve already fetches
    }

    #[test]
    fn v3_base() {
        let mut d = vec![0u8; V3_SIZE];
        assert!(parse_v3_base(&d).is_none());          // base tuple not supported
        d[V3_BASE_SUPPORTED] = 1;
        d[V3_HEADER + V3_STRIDE + V3_BASE_FREQ..][..4].copy_from_slice(&1_500_000u32.to_le_bytes());
        assert_eq!(parse_v3_base(&d).unwrap()[1], 1_500_000);
    }

    #[test]
    fn v3_version_word_is_nvidias_macro() {
        // sizeof | ver<<16, exactly as MAKE_NVAPI_VERSION builds the driver's own constant
        assert_eq!(version_word(V3_SIZE, 3), Some(0x0003_5B0C));
        assert_eq!(version_word(CT_SIZE, 1), Some((1 << 16) | CT_SIZE as u32));
        assert_eq!(version_word(16, 0x1_0000), None);
    }

    #[test]
    fn v3_base_checked_against_unmodified_points() {
        let pt = |index: usize, freq: u32, base: Option<u32>, delta: i32| VfPoint {
            index, freq_khz: freq, base_khz: base, volt_uv: 700_000 + index as u32 * 5_000, delta_khz: delta, domain: Domain::Gpu };
        let st = |points| CurveState { points, timestamp: 0.0, gpu_name: String::new(), domain_source: "point-info", base_note: String::new() };
        // agrees on the stock low points; the capped top (V1 clamped at 2500) is not judged
        let good = st(vec![pt(0, 800_000, Some(800_000), 0), pt(1, 900_000, Some(907_500), 0),
                           pt(2, 2_500_000, Some(2_640_000), 0), pt(3, 2_500_000, Some(2_700_000), 150_000)]);
        assert!(v3_agrees(&good));
        // a wrong layout: garbage (or missing) bases on unmodified points
        let bad = st(vec![pt(0, 800_000, Some(17), 0), pt(1, 900_000, Some(907_500), 0), pt(2, 2_500_000, None, 0)]);
        assert!(!v3_agrees(&bad));
        let missing = st(vec![pt(0, 800_000, None, 0), pt(1, 900_000, Some(900_000), 0), pt(2, 2_500_000, None, 0)]);
        assert!(!v3_agrees(&missing));
        // Previously accepted because the reference iterator was empty.
        let all_modified = st(vec![pt(0, 800_000, Some(800_000), 150_000),
                                   pt(1, 900_000, Some(900_000), -30_000),
                                   pt(2, 2_500_000, Some(2_640_000), 0)]);
        assert!(!v3_agrees(&all_modified));
        let one_anchor = st(vec![pt(0, 800_000, Some(800_000), 0),
                                 pt(1, 900_000, Some(900_000), 100_000),
                                 pt(2, 2_500_000, Some(2_640_000), 0)]);
        assert!(!v3_agrees(&one_anchor));
        // Every point has an offset (global offset): base + delta checks the tuples instead.
        let global = |wrong: u32| st((0..6).map(|i| pt(i, 900_000 + i as u32 * 100_000,
            Some(800_000 + i as u32 * 100_000 + if i == 2 { wrong } else { 0 }), 100_000)).collect());
        assert!(v3_agrees(&global(0)));
        assert!(!v3_agrees(&global(200_000)));
        assert!(!v3_agrees(&st(global(0).points[..4].to_vec())));  // three points below the top are too few
    }

    #[test]
    fn v3_rejection_names_its_reason() {
        let pt = |index: usize, freq: u32, base: Option<u32>, delta: i32| VfPoint {
            index, freq_khz: freq, base_khz: base, volt_uv: 700_000 + index as u32 * 5_000, delta_khz: delta, domain: Domain::Gpu };
        let st = |points| CurveState { points, timestamp: 0.0, gpu_name: String::new(), domain_source: "point-info", base_note: String::new() };
        let one_anchor = st(vec![pt(0, 800_000, Some(800_000), 0), pt(1, 900_000, Some(900_000), 100_000),
                                 pt(2, 2_500_000, Some(2_640_000), 0)]);
        assert!(v3_disagreement(&one_anchor).contains("1 distinct frequency(ies), 2 needed"));
        let bad = st(vec![pt(0, 800_000, Some(17), 0), pt(1, 900_000, Some(907_500), 0), pt(2, 2_500_000, None, 0)]);
        assert!(v3_disagreement(&bad).contains("1 of 2 zero-offset anchors"));
        assert!(v3_disagreement(&bad).contains("point 0 V1 800000 vs V3 17 kHz"));
        // a zero base is dropped at merge (None): the reason must say "none", not hide it
        let missing = st(vec![pt(0, 800_000, None, 0), pt(1, 900_000, Some(900_000), 0), pt(2, 2_500_000, None, 0)]);
        assert!(v3_disagreement(&missing).contains("point 0 V1 800000 vs V3 none kHz"));
    }

    #[test]
    fn v3_gate_on_a_real_applied_profile_shape() {
        // RTX 5080 Laptop, post-apply read of 2026-11-27: points 0-27 idle at 180 MHz with no offset,
        // 28-33 stock, 34+ carry +355 MHz and a flat 2887 MHz top. The gate must pass when V3 matches
        // V1 on the zero-offset points, and name the 180 MHz points when V3 has no base for them.
        let curve = |idle_base: Option<u32>| {
            let mut v = Vec::new();
            for i in 0..28 { v.push(VfPoint { index: i, freq_khz: 180_000, base_khz: idle_base, volt_uv: 450_000 + i as u32 * 5_000, delta_khz: 0, domain: Domain::Gpu }); }
            for (k, f) in [285_000u32, 465_000, 652_000, 832_000, 1_020_000, 1_342_000].into_iter().enumerate() {
                v.push(VfPoint { index: 28 + k, freq_khz: f, base_khz: Some(f), volt_uv: 625_000 + k as u32 * 5_000, delta_khz: 0, domain: Domain::Gpu });
            }
            for i in 34..127 { v.push(VfPoint { index: i, freq_khz: 2_887_000, base_khz: Some(2_900_000), volt_uv: 900_000, delta_khz: 100_000, domain: Domain::Gpu }); }
            CurveState { points: v, timestamp: 0.0, gpu_name: String::new(), domain_source: "point-info", base_note: String::new() }
        };
        assert!(v3_agrees(&curve(Some(180_000))));
        let no_idle_base = curve(None);
        assert!(!v3_agrees(&no_idle_base));
        assert!(v3_disagreement(&no_idle_base).contains("28 of 34 zero-offset anchors"));
        assert!(v3_disagreement(&no_idle_base).contains("point 0 V1 180000 vs V3 none kHz"));
    }

    #[test]
    fn flatten_uses_live_base() {
        // RTX 5080 read after a stale flatten at point 72 → 2752 MHz: the base moved, the top ran 8–23 MHz high
        let pt = |index: usize, freq: u32, base: Option<u32>, delta: i32, domain: Domain| VfPoint {
            index, freq_khz: freq, base_khz: base, volt_uv: 900_000, delta_khz: delta, domain };
        let st = CurveState { points: vec![
            pt(71, 2_730_000, Some(2_430_000), 300_000, Domain::Gpu),
            pt(72, 2_752_000, Some(2_452_000), 300_000, Domain::Gpu),
            pt(75, 2_760_000, Some(2_520_000), 240_000, Domain::Gpu),
            pt(126, 2_775_000, Some(3_157_000), -390_000, Domain::Gpu),
            pt(127, 405_000, Some(405_000), 0, Domain::Memory),
        ], timestamp: 0.0, gpu_name: String::new(), domain_source: "point-info", base_note: String::new() };
        let d = flatten_deltas(&st, 72, 2752).unwrap();
        assert_eq!(d.len(), 3);                       // 71 below the anchor and the memory point untouched
        assert_eq!(d[&72], 300_000);
        assert_eq!(d[&75], 232_000);                  // 2520 + 232 = 2752, not the stale +240
        assert_eq!(d[&126], -405_000);
        // no V3 base: freq − delta
        let nob = CurveState { points: vec![pt(80, 2_760_000, None, 240_000, Domain::Gpu)], ..st };
        assert_eq!(flatten_deltas(&nob, 72, 2752).unwrap()[&80], 232_000);
    }

    #[test]
    fn readback_is_exact_and_includes_missing() {
        assert!(readback_matches(-50_000, -50_000));
        assert!(!readback_matches(-270_000, -224_000));
        assert!(!readback_matches(-500_000, 0));
        assert!(!readback_matches(-50_000, 1_000));
        assert!(!readback_matches(50_000, 40_000));
        let mut d = PointDeltas::new();
        d.insert(0, -500_000);
        d.insert(3, 150_000);
        assert_eq!(verify_readback(&d, &[0]).len(), 2);
    }

    #[test]
    fn floor_clamp() {
        let pt = |freq: u32, delta: i32, base: Option<u32>| VfPoint {
            index: 0, freq_khz: freq, base_khz: base, volt_uv: 700_000, delta_khz: delta, domain: Domain::Gpu };
        // base known: 225 MHz → floor −224 MHz
        let st = CurveState { points: vec![pt(200_000, -25_000, Some(225_000))], timestamp: 0.0,
                              gpu_name: String::new(), domain_source: "flags", base_note: String::new() };
        let mut d = PointDeltas::new();
        d.insert(0, -270_000);
        let notes = clamp_to_floor(&mut d, &st);
        assert_eq!(d[&0], -224_000);
        assert_eq!(notes.len(), 1);
        // no base: the stricter of the two readings wins
        assert_eq!(floor_delta_khz(&pt(300_000, 50_000, None)), 1000 - 250_000);
        assert_eq!(floor_delta_khz(&pt(300_000, -50_000, None)), 1000 - 300_000);
        // a delta above the floor is left alone
        let mut ok = PointDeltas::new();
        ok.insert(0, -100_000);
        assert!(clamp_to_floor(&mut ok, &st).is_empty());
        // a sub-1-MHz base must never flip a negative delta positive
        let bad = CurveState { points: vec![pt(500, 0, Some(500))], timestamp: 0.0,
                               gpu_name: String::new(), domain_source: "flags", base_note: String::new() };
        let mut neg = PointDeltas::new();
        neg.insert(0, -50_000);
        clamp_to_floor(&mut neg, &bad);
        assert!(neg[&0] <= 0);
    }
}
