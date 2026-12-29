//! `nvcurve` CLI — offline (direct HAL) subset of cli.py.
//!
//! Ported: read [--full|--json|--raw], inspect, write, snapshot, gpus,
//! profile {save,apply,list,default}, memlock {status,set,reset}, autoload.
//! Server-backed commands (serve, daemon) arrive with the daemon port (2c);
//! the systemd `service` command is intentionally dropped (OpenRC target).

use nvcurve::config::{Config, PERSISTENT_CONFIG_FILE};
use nvcurve::hal::{gpu, limits, monitoring, snapshot, vfcurve};
use nvcurve::nvapi::*;
use nvcurve::profiles::apply::run_autoload;
use nvcurve::profiles::native::{list_profiles, load_profile, profile_path, save_profile, ProfileData};
use nvcurve::safety::validate_write;
use nvcurve::{logging, ops, CurveState, Domain, NvError};
use serde_json::{json, Map, Value};
use std::collections::BTreeMap;
use std::path::Path;
use std::process::exit;

const USAGE: &str = "\
usage: nvcurve [--gpu N] <command> [options]

commands:
  read      [--full] [--json] [--raw]           Read the V/F curve
  inspect   [--point N | --range A-B]            Raw ClockBoostTable fields
  validate-draft                                Read-only JSON draft preflight from stdin
  write     (--point N | --range A-B | --global) --delta MHz [--dry-run] [--max-delta MHz]
  write     --reset | --reset-all [--dry-run]
  snapshot  save | restore [--file F] | list
  gpus                                           List NVIDIA GPUs
  profile   list | save NAME | apply NAME | default (NAME | --clear)
  memlock   status | set (--max MHz | --to-max) [--min MHz] | reset
  sensors   [--json] [--raw]                     Hotspot + VRAM temps, throttle reasons, PowerMizer
  powermizer status | set (auto|adaptive|max|consistent)
  reset-all                                      Everything to stock: curve, offsets in all P-states,
                                                 clock locks, power limit, PowerMizer (root)
  autoload                                       Apply configured auto-load profiles (root)
";

// ── argument handling ───────────────────────────────────────────────────────

struct Args { pos: Vec<String>, opts: BTreeMap<String, Option<String>> }

const VALUED: &[&str] = &["--gpu", "--point", "--range", "--delta", "--max-delta", "--file", "--max", "--min"];

fn die(code: i32, msg: impl AsRef<str>) -> ! {
    eprintln!("{}", msg.as_ref());
    exit(code)
}

fn parse_args() -> Args {
    let mut it = std::env::args().skip(1);
    let mut a = Args { pos: vec![], opts: BTreeMap::new() };
    while let Some(s) = it.next() {
        if s == "-h" || s == "--help" { print!("{USAGE}"); exit(0); }
        if s == "-v" || s == "--version" { println!("nvcurve {}", env!("CARGO_PKG_VERSION")); exit(0); }
        if let Some((k, v)) = s.split_once('=').filter(|_| s.starts_with("--")) {
            a.opts.insert(k.into(), Some(v.into()));
        } else if VALUED.contains(&s.as_str()) {
            let v = it.next().unwrap_or_else(|| die(2, format!("nvcurve: {s} needs a value")));
            a.opts.insert(s, Some(v));
        } else if s.starts_with("--") {
            a.opts.insert(s, None);
        } else {
            a.pos.push(s);
        }
    }
    a
}

impl Args {
    fn flag(&self, k: &str) -> bool { self.opts.contains_key(k) }
    fn val(&self, k: &str) -> Option<&str> { self.opts.get(k).and_then(|v| v.as_deref()) }
    fn num<T: std::str::FromStr>(&self, k: &str) -> Option<T> {
        self.val(k).map(|v| v.parse().unwrap_or_else(|_| die(2, format!("nvcurve: invalid value for {k}: {v}"))))
    }
    fn mhz(&self, k: &str) -> Option<f64> {
        self.num::<f64>(k).map(|f| if f.is_finite() { f } else { die(2, format!("nvcurve: {k} must be finite")) })
    }
    fn range(&self) -> Option<(i64, i64)> {
        let s = self.val("--range")?;
        let (a, b) = s.split_once('-').unwrap_or_else(|| die(2, format!("Expected A-B format, got '{s}'")));
        let (a, b): (i64, i64) = match (a.parse(), b.parse()) {
            (Ok(a), Ok(b)) => (a, b),
            _ => die(2, format!("Non-integer in range: '{s}'")),
        };
        if a > b { die(2, format!("Start > end in range: {a}-{b}")); }
        if a < 0 || b >= CT_POINTS as i64 { die(2, format!("Range {a}-{b} outside 0–{}", CT_POINTS - 1)); }
        Some((a, b))
    }
    fn gpu(&self) -> usize { self.num("--gpu").unwrap_or(0) }
}

/// Re-exec through sudo if not root (like cli.py's require_root).
fn require_root() {
    if unsafe { libc::geteuid() } == 0 { return; }
    let exe = std::env::current_exe().unwrap_or_else(|e| die(1, format!("nvcurve: cannot locate self: {e}")));
    let err = std::os::unix::process::CommandExt::exec(
        std::process::Command::new("sudo").arg("--").arg(exe).args(std::env::args_os().skip(1)));
    die(1, format!("nvcurve: sudo failed: {err}"));
}

fn open_gpu(a: &Args) -> (Gpu, String) {
    gpu::get_gpu(a.gpu()).unwrap_or_else(|e| die(if matches!(e, NvError::GpuIndex(_)) { 2 } else { 1 }, format!("nvcurve: {e}")))
}

fn mhz(khz: i64) -> f64 { khz as f64 / 1000.0 }

// ── read ────────────────────────────────────────────────────────────────────

fn hexdump(d: &[u8], start: usize, len: usize) -> String {
    let end = (start + len).min(d.len());
    (start..end).step_by(16).map(|off| {
        let chunk = &d[off..(off + 16).min(end)];
        let hx: Vec<String> = chunk.iter().map(|b| format!("{b:02x}")).collect();
        let asc: String = chunk.iter().map(|&b| if (32..127).contains(&b) { b as char } else { '.' }).collect();
        format!("  {off:04x}: {:<48}  {asc}", hx.join(" "))
    }).collect::<Vec<_>>().join("\n")
}

fn print_curve(s: &CurveState, voltage: Option<u32>, full: bool) {
    if let Some(v) = voltage { println!("Current voltage: {:.1} mV", v as f64 / 1000.0); }
    let gpu_n = s.points.iter().filter(|p| p.domain == Domain::Gpu).count();
    let mem_n = s.points.len() - gpu_n;
    let mut parts = vec![format!("{gpu_n} GPU core points")];
    if mem_n > 0 { parts.push(format!("{mem_n} memory points")); }
    parts.push(format!("{} total", gpu_n + mem_n));
    println!("Curve: {}  (domains from {})", parts.join(", "), s.domain_source);
    println!("Base clocks: {}\n", s.base_note);

    let current = voltage.and_then(|v| s.points.iter().position(|p| p.volt_uv > 0 && (p.volt_uv as i64 - v as i64).abs() < 10_000));
    let mut prev = None;
    let show: Vec<usize> = s.points.iter().enumerate().filter_map(|(i, p)| {
        let keep = full || p.domain == Domain::Memory || prev != Some(p.freq_khz) || i + 1 == s.points.len();
        prev = Some(p.freq_khz);
        keep.then_some(i)
    }).collect();

    println!("{:>3}  {:>8}  {:>8}  {:>8}  Domain", "#", "Freq", "Voltage", "Offset");
    println!("{}", "-".repeat(56));
    for i in show {
        let p = &s.points[i];
        let off = if p.delta_khz != 0 { format!("{:+.0} MHz", p.delta_mhz()) } else { String::new() };
        let dom = if p.domain == Domain::Gpu { "gpu" } else { "memory" };
        let mark = if Some(i) == current { "  <-- current" } else { "" };
        println!("{i:3}  {:>8}  {:>8}  {off:>8}  {dom}{mark}",
                 format!("{:.0} MHz", p.freq_mhz()), format!("{:.0} mV", p.volt_mv()));
    }
    println!();
    for (label, dom) in [("GPU core:", Domain::Gpu), ("Memory:  ", Domain::Memory)] {
        let act: Vec<_> = s.points.iter().filter(|p| p.domain == dom && p.freq_khz > 0).collect();
        if act.is_empty() { continue; }
        let f = act.iter().map(|p| p.freq_khz);
        let v = act.iter().map(|p| p.volt_uv);
        println!("{label} {:.0} – {:.0} MHz, {:.0} – {:.0} mV ({} points)",
                 f.clone().min().unwrap() as f64 / 1000.0, f.max().unwrap() as f64 / 1000.0,
                 v.clone().min().unwrap() as f64 / 1000.0, v.max().unwrap() as f64 / 1000.0, act.len());
    }
    let offs: Vec<i32> = s.points.iter().filter(|p| p.domain == Domain::Gpu && p.delta_khz != 0).map(|p| p.delta_khz).collect();
    if !offs.is_empty() {
        let (lo, hi) = (*offs.iter().min().unwrap(), *offs.iter().max().unwrap());
        if lo == hi {
            println!("GPU offset: {:+.0} MHz (uniform across {} points)", mhz(lo as i64), offs.len());
        } else {
            println!("GPU offsets: {} points active (range: {:+.0} to {:+.0} MHz)", offs.len(), mhz(lo as i64), mhz(hi as i64));
        }
    }
}

fn output_json(name: &str, s: &CurveState, voltage: Option<u32>, total: usize) {
    let idx = |d: Domain| s.points.iter().filter(|p| p.domain == d).map(|p| p.index).collect::<Vec<_>>();
    let mut v = ops::curve_json(name, s, voltage);
    let m = v.as_object_mut().unwrap();
    m.insert("layout".into(), json!({
        "vfp_curve": {"size": VFP_SIZE, "base": VFP_BASE, "stride": VFP_STRIDE, "max_entries": total},
        "clock_table": {"size": CT_SIZE, "base": CT_BASE, "stride": CT_STRIDE, "delta_offset": CT_DELTA_OFF, "max_entries": CT_POINTS},
    }));
    m.insert("curve_info".into(), json!({"gpu_points": idx(Domain::Gpu), "mem_points": idx(Domain::Memory), "total_points": s.points.len()}));
    println!("{}", serde_json::to_string_pretty(&v).unwrap());
}

fn cmd_read(a: &Args) {
    require_root();
    let (g, name) = open_gpu(a);
    if a.flag("--raw") {
        println!("GPU: {name}");
        let mask = vfcurve::get_boost_mask(g).ok();
        if let Ok(vfp) = nvcall(fid::GET_VFP_CURVE, g, VFP_SIZE, 1, |b| {
            if let Some(m) = mask { b.bytes_mut()[4..36].copy_from_slice(&m); }
        }) {
            println!("\n=== VFP Curve (0x21537AD4) — header + first entries ===\n{}", hexdump(vfp.bytes(), 0, 0x48));
            println!("  --- data at 0x48, stride 0x1C ---\n{}", hexdump(vfp.bytes(), 0x48, VFP_STRIDE * 5));
        }
        if let Ok(ct) = vfcurve::read_clock_table_raw(g) {
            println!("\n=== ClockBoostTable (0x23F1B133) — header + first entries ===\n{}", hexdump(ct.bytes(), 0, 0x44));
            println!("  --- data at 0x44, stride 0x24, freqDelta at +0x14 ---\n{}", hexdump(ct.bytes(), 0x44, CT_STRIDE * 5));
        }
        println!();
    }
    let vfp_total = vfcurve::read_vfp_curve(g).map(|v| v.len()).unwrap_or(VFP_POINTS);
    let s = vfcurve::read_curve(g, &name).unwrap_or_else(|e| die(1, format!("Failed to read V/F curve: {e}")));
    let v = monitoring::read_voltage(g).ok();
    if a.flag("--json") { output_json(&name, &s, v, vfp_total); } else { print_curve(&s, v, a.flag("--full")); }
}

fn cmd_inspect(a: &Args) {
    require_root();
    let (g, name) = open_gpu(a);
    let raw = vfcurve::read_clock_table_raw(g).unwrap_or_else(|e| die(1, format!("Failed to read ClockBoostTable: {e}")));
    let s = vfcurve::read_curve(g, &name).ok();
    let (gpu_i, mem_i): (Vec<usize>, Vec<usize>) = s.as_ref().map(|s| {
        (s.points.iter().filter(|p| p.domain == Domain::Gpu).map(|p| p.index).collect(),
         s.points.iter().filter(|p| p.domain == Domain::Memory).map(|p| p.index).collect())
    }).unwrap_or_default();

    let indices: Vec<i64> = if let Some(p) = a.num::<i64>("--point") { vec![p] }
        else if let Some((x, y)) = a.range() { (x..=y).collect() }
        else {
            let mut d = vec![0, 1, 50, 51, 80, 126];
            match (mem_i.iter().min(), mem_i.iter().max()) {
                (Some(&lo), Some(&hi)) => d.extend([lo as i64 - 1, lo as i64, lo as i64 + 1, hi as i64]),
                _ => d.push(127),
            }
            d.sort_unstable(); d.dedup(); d
        };

    println!("GPU: {name}");
    if s.is_some() {
        let mut parts = vec![format!("{} GPU core points", gpu_i.len())];
        if !mem_i.is_empty() { parts.push(format!("{} memory points", mem_i.len())); }
        parts.push(format!("{} total", gpu_i.len() + mem_i.len()));
        println!("Curve: {}", parts.join(", "));
    }
    println!("ClockBoostTable entry detail (stride=0x{CT_STRIDE:02X}, 9 fields × 4 bytes)\n");
    for p in indices {
        let Ok(fields) = vfcurve::read_clock_entry_full(raw.bytes(), p) else { continue };
        let pu = p as usize;
        let dom = if mem_i.contains(&pu) { " [MEMORY]" } else if gpu_i.contains(&pu) { " [GPU]" } else { "" };
        let vfp = s.as_ref().and_then(|s| s.points.get(pu))
            .map(|q| format!("  (VFP: {:.0} MHz @ {:.0} mV)", q.freq_mhz(), q.volt_mv())).unwrap_or_default();
        println!("Point {p:3} — buffer offset 0x{:04X}{dom}{vfp}", CT_BASE + pu * CT_STRIDE);
        for (k, v) in fields.iter().filter(|(k, _)| k != "freqDelta_kHz") {
            if k.contains("0x14") {
                println!("  {k}: {v:12}  (0x{:08X})  = {:+.0} MHz  ← freqDelta", *v as u32, mhz(*v));
            } else {
                println!("  {k}: {v:12}  (0x{v:08X})");
            }
        }
        println!();
    }
}

// ── write ───────────────────────────────────────────────────────────────────

fn cmd_write(a: &Args, cfg: &Config) {
    let (reset, reset_all, dry) = (a.flag("--reset"), a.flag("--reset-all"), a.flag("--dry-run"));
    let delta = a.mhz("--delta");
    if !reset && !reset_all && delta.is_none() {
        die(2, "Error: --delta is required (use --reset/--reset-all to zero all offsets)");
    }
    if reset || reset_all {
        let what = if reset_all { " (gpu + memory domain)" } else { "" };
        if dry { println!("DRY RUN — would reset all offsets to 0{what}."); return; }
        require_root();
        let domain = if reset_all { None } else { Some(Domain::Gpu) };
        let verified = ops::reset_vf_offsets_verified(a.gpu(), domain)
            .unwrap_or_else(|e| die(1, format!("Reset failed: {e}")));
        println!("{verified}{what}.");
        return;
    }
    let delta = delta.unwrap();
    let dk = (delta * 1000.0) as i64;
    let max_override = a.mhz("--max-delta").map(|m| (m * 1000.0) as i64);
    let glob = a.flag("--global");
    let mut deltas = BTreeMap::new();
    let target = if let Some(p) = a.num::<i64>("--point") {
        deltas.insert(p, dk);
        format!("Target: point {p}, delta {delta:+.0} MHz ({dk:+} kHz)")
    } else if let Some((x, y)) = a.range() {
        for i in x..=y { deltas.insert(i, dk); }
        format!("Target: points {x}–{y} ({} points), delta {delta:+.0} MHz", deltas.len())
    } else if glob {
        format!("Target: GPU points from 30 % of the curve up (global, as LACT), delta {delta:+.0} MHz")
    } else {
        die(2, "Error: specify --point N, --range A-B, --global, or --reset");
    };

    if dry {
        // The same checks the real write makes before it touches the GPU: a preview must not report
        // success for a point or delta the write would refuse. --global picks its points from the live
        // curve, which a dry run does not read: those are checked when written.
        if !glob {
            let errs = validate_write(&deltas, max_override.unwrap_or(cfg.max_delta_khz));
            if !errs.is_empty() {
                println!("{target}");
                for e in errs { eprintln!("Error: {e}"); }
                eprintln!("DRY RUN — this write would be refused.");
                exit(1);
            }
        }
        println!("{target}\n\nDRY RUN — would send:");
        if glob { println!("  Target: Global active points (validated against the live curve when written)"); }
        else {
            let keys: Vec<i64> = deltas.keys().copied().collect();
            let tail = if keys.len() > 5 { format!(" ...and {} more", keys.len() - 5) } else { String::new() };
            println!("  Points: {:?}{tail}", &keys[..keys.len().min(5)]);
        }
        println!("  Delta:  {dk:+} kHz ({delta:+.0} MHz)");
        if let Some(m) = a.mhz("--max-delta") { println!("  Max delta override: {m:+.0} MHz"); }
        return;
    }

    require_root();
    println!("{target}");
    let (g, name) = open_gpu(a);
    let (state, raw) = vfcurve::read_curve_with_raw_ct(g, &name).unwrap_or_else(|e| die(1, format!("Failed to read curve: {e}")));
    if glob {
        deltas = vfcurve::global_offset_deltas(&state, dk);
    }
    let errs = validate_write(&deltas, max_override.unwrap_or(cfg.max_delta_khz));
    if !errs.is_empty() {
        for e in errs { eprintln!("Error: {e}"); }
        exit(1);
    }

    if cfg.auto_snapshot {
        snapshot::save(g, &name, &cfg.snapshot_dir, Some(cfg.max_snapshots), Some(raw.bytes()));
    }
    let (rc, d) = vfcurve::write_offsets(g, &deltas, false, false, Some(raw.bytes()));
    if rc != 0 {
        // The driver may have taken the table (its own error, or the check after it did not hold).
        // Put the previous offsets of the points written back (same rollback profile apply makes).
        // Rejections before the driver call (-998, -999 setup) changed nothing: no second write.
        let rollback = if vfcurve::write_may_have_landed(rc, &d) {
            let before = vfcurve::parse_ct_entries(raw.bytes());
            let previous: vfcurve::PointDeltas = deltas.keys()
                .filter_map(|&i| usize::try_from(i).ok().and_then(|i| before.get(i)).map(|&(d, _)| (i, i64::from(d))))
                .collect();
            Some(match vfcurve::restore_offsets_verified(g, &previous) {
                Ok(()) => "previous offsets restored and verified".to_owned(),
                Err(e) => {
                    nvcurve::ocjournal::record_live(g, "unverified (failed write)");
                    format!("ROLLBACK FAILED ({e}) — read the curve and reset it before continuing")
                }
            })
        } else { None };
        die(1, format!("Write failed ({rc}): {d}{}", rollback.map(|r| format!("\n{r}")).unwrap_or_default()));
    }
    nvcurve::ocjournal::record_live(g, "offsets written with nvcurve");
    println!("Write OK — {} point(s) updated.", deltas.len());
    // Points that would have dropped to 0 MHz were raised to their floor.
    if let Some(notes) = d.split_once(" [").map(|x| x.1.trim_end_matches(']')) {
        for n in notes.split("; ") { println!("NOTE: {n}"); }
    }
}

// ── snapshot / gpus ─────────────────────────────────────────────────────────

fn cmd_snapshot(a: &Args, cfg: &Config) {
    match a.pos.get(1).map(String::as_str) {
        Some("save") => {
            require_root();
            let (g, name) = open_gpu(a);
            match snapshot::save(g, &name, &cfg.snapshot_dir, None, None) {
                Some(p) => println!("Snapshot saved: {}", p.display()),
                None => die(1, "Failed to save snapshot."),
            }
        }
        Some("restore") => {
            require_root();
            let (g, _) = open_gpu(a);
            let notes = snapshot::restore(g, &cfg.snapshot_dir, a.val("--file"))
                .unwrap_or_else(|e| die(1, format!("Restore failed — {e}")));
            nvcurve::ocjournal::record_live(g, "snapshot restored with nvcurve");
            println!("Snapshot restored.");
            for n in notes { println!("NOTE: {n}."); }
        }
        Some("list") => {
            let snaps = snapshot::list_snapshots(&cfg.snapshot_dir);
            if snaps.is_empty() { println!("No snapshots found."); return; }
            println!("Snapshots:");
            for s in snaps {
                println!("  {}  {}  non-zero: {}\n    {}", s.timestamp, s.gpu, s.nonzero_offsets, s.filepath);
            }
        }
        _ => die(2, "usage: nvcurve snapshot save|restore [--file F]|list"),
    }
}

fn cmd_gpus() {
    let gpus = gpu::discover_gpus().unwrap_or_else(|e| die(1, format!("nvcurve: {e}")));
    if gpus.is_empty() { println!("No NVIDIA GPUs detected."); return; }
    for g in gpus {
        let pci = g.pci_address.as_deref().unwrap_or("PCI N/A");
        println!("  [{}] {}  —  {}  —  {pci} ({})", g.index, g.name, g.uuid.as_deref().unwrap_or("N/A"), g.identity_evidence.unwrap_or("identity unavailable"));
    }
}

// ── profile ─────────────────────────────────────────────────────────────────

fn cmd_profile(a: &Args, cfg: &Config) {
    let name = a.pos.get(2).map(String::as_str);
    let need = |what: &str| name.unwrap_or_else(|| die(2, format!("Error: profile name required for {what}")));
    match a.pos.get(1).map(String::as_str) {
        Some("list") => {
            let default = ops::default_profile_for(cfg, a.gpu());
            let profiles = list_profiles(&cfg.profile_dir);
            if profiles.is_empty() { println!("No profiles found."); return; }
            println!("Profiles:");
            for p in profiles {
                let mark = if Some(&p.name) == default.as_ref() { "  [default]" } else { "" };
                println!("  - {} ({} pts){mark}", p.name, p.curve_deltas.len());
            }
        }
        Some("default") => {
            let clear = a.flag("--clear");
            if !clear && name.is_none() { die(2, "Error: profile name required (or use --clear)"); }
            require_root();
            if let Err(e) = ops::set_default_profile(a.gpu(), if clear { None } else { name }) {
                die(1, format!("Error: {e}"));
            }
            if clear { println!("Auto-load profile cleared for GPU {}.", a.gpu()); }
            else { println!("Auto-load profile set to '{}' for GPU {}.", name.unwrap(), a.gpu()); }
        }
        Some("save") => {
            let n = need("save");
            require_root();
            let idx = a.gpu();
            let (g, gname) = open_gpu(a);
            let s = vfcurve::read_curve(g, &gname).unwrap_or_else(|e| die(1, format!("Failed to read curve: {e}")));
            // GPU-core points only: the memory offset is saved as mem_offset_mhz (NVML); memory-domain
            // ClockBoostTable deltas would be applied on top of it.
            let curve_deltas: Map<String, Value> = s.points.iter().filter(|p| p.domain == Domain::Gpu && p.delta_khz != 0)
                .map(|p| (p.index.to_string(), json!(p.delta_khz))).collect();
            // NVML can't report an active core cap or VRAM lock: take the ones last set through nvcurve
            // this boot, else carry them over from an existing profile.
            let existing = profile_path(&cfg.profile_dir, n).filter(|p| p.exists()).and_then(|p| load_profile(&p).ok());
            let mhz = |v: u32| Some(i64::from(v));
            let old_cap = existing.as_ref().and_then(|e| e.gpu_clock_cap_mhz);
            let old_comp = existing.as_ref().and_then(|e| e.gpu_clock_comp_mhz);
            let (cap, comp) = match limits::recorded_lock("core_cap", idx as u32) {
                // The record includes the compensation: keep the profile's split when it gives the same cap.
                Some(Some((_, max))) if old_cap.is_some_and(|c| c + old_comp.unwrap_or(0) == i64::from(max)) => (old_cap, old_comp),
                Some(Some((_, max))) => (mhz(max), None),
                Some(None) => (None, None),
                None => {
                    println!("NOTE: no core cap was set through nvcurve this boot; one set by another tool can't be read{}.",
                             old_cap.map_or(String::new(), |c| format!(". Keeping the profile's {c} MHz")));
                    (old_cap, old_comp)
                }
            };
            let (lock_min, lock_max) = match limits::recorded_lock("mem_lock", idx as u32) {
                Some(Some((min, max))) => (mhz(min), mhz(max)),
                Some(None) => (None, None),
                None => (existing.as_ref().and_then(|e| e.mem_locked_min_mhz), existing.as_ref().and_then(|e| e.mem_locked_max_mhz)),
            };
            let shown = |v: Option<i64>| v.map_or("none".to_owned(), |v| format!("{v} MHz"));
            println!("Core cap: {}, VRAM lock: {}.", shown(cap.map(|c| c + comp.unwrap_or(0))), shown(lock_max));
            let mem_offset = limits::get_clock_offsets(idx as u32).mem_offset_mhz.map(i64::from);
            if mem_offset.is_none() { println!("NOTE: the VRAM offset could not be read: the profile sets it to 0."); }
            if mem_offset.is_none() { die(1,"Cannot save profile: VRAM offset readback missing"); }
            let identity = gpu::curve_device_identity(idx,g,&gname).unwrap_or_else(|e| die(1,format!("Cannot bind profile to GPU: {e}")));
            let layout = s.points.iter().filter(|pt|pt.domain==Domain::Gpu && (pt.freq_khz>0 || pt.volt_uv>0)).map(|pt|(pt.index,pt.volt_uv)).collect();
            let data = ProfileData {
                name: n.into(), gpu_name: gname, curve_deltas,
                gpu_uuid: identity["uuid"].as_str().map(str::to_owned), voltage_layout: Some(layout),
                mem_offset_mhz: mem_offset,
                power_limit_w: limits::get_power_limit(idx as u32).power_limit_w.map(i64::from),
                mem_locked_min_mhz: lock_min, mem_locked_max_mhz: lock_max,
                gpu_clock_cap_mhz: cap, gpu_clock_comp_mhz: comp,
                // a snapshot of the GPU's deltas, not a flatten request
                flatten_from: None, flatten_mhz: None,
            };
            match save_profile(&cfg.profile_dir, &data) {
                Ok(p) => println!("Saved profile '{n}' to {}", p.display()),
                Err(e) => die(1, format!("Error: {e}")),
            }
        }
        Some("apply") => {
            let n = need("apply");
            if n=="_live" { die(1,"Reserved internal profile name"); }
            if a.flag("--dry-run") {
                // Read-only preflight only: no root, no lock, no GPU write.
                let warnings = nvcurve::profiles::apply::dry_run_profile(a.gpu(), n, cfg)
                    .unwrap_or_else(|e| die(1, format!("Profile '{n}': {e}")));
                println!("DRY RUN — profile '{n}' passed the preflight on GPU {}; nothing was written.", a.gpu());
                for w in warnings { println!("NOTE: {w}"); }
                return;
            }
            require_root();
            let msg = ops::apply_profile_verified(a.gpu(), n, cfg, 1)
                .unwrap_or_else(|e| die(1, format!("Profile '{n}': {e}")));
            if let Some(path) = profile_path(&cfg.profile_dir, n) { nvcurve::ocjournal::record_profile(n, &path); }
            println!("{msg}");
        }
        _ => die(2, "usage: nvcurve profile list|save NAME|apply NAME|default (NAME|--clear)"),
    }
}

// ── memlock ─────────────────────────────────────────────────────────────────

fn cmd_memlock(a: &Args) {
    let idx = a.gpu() as u32;
    match a.pos.get(1).map(String::as_str) {
        Some("status") => {
            let c = limits::get_supported_mem_clocks(idx);
            if let (Some(lo), Some(hi)) = (c.first(), c.last()) {
                println!("Supported memory clocks: {lo}–{hi} MHz ({} steps)", c.len());
                println!("Max lock target: {hi} MHz — this is the GPU's stock/VBIOS clock table max, NOT the \
                          offset-boosted max. Requesting a lock above it silently snaps down to it.");
            } else {
                println!("Supported memory clocks: unavailable (NVML not initialized or unsupported GPU)");
            }
            println!("Note: NVML does not expose whether a lock is currently active or its range;\n\
                      this only reports what values are legal to lock to.");
        }
        Some("reset") => {
            require_root();
            limits::reset_mem_locked_clocks(idx).unwrap_or_else(|e| die(1, format!("Error: {e}")));
            println!("Memory clock unlocked (returned to driver/P-state control).");
        }
        Some("set") => {
            require_root();
            let max: u32 = if a.flag("--to-max") {
                limits::get_max_mem_clock(idx).unwrap_or_else(|| die(1,
                    "Error: could not determine max supported memory clock (NVML unavailable or unsupported GPU)"))
            } else {
                a.num("--max").unwrap_or_else(|| die(2, "Error: --max <MHz> or --to-max is required"))
            };
            let min: u32 = a.num("--min").unwrap_or(max);
            if min == 0 || min > max { die(2, "Error: need 0 < --min <= --max"); }
            let ceiling = nvcurve::safety::mem_clock_ceiling(idx);
            if i64::from(max) > ceiling { die(2, format!("Error: --max {max} MHz exceeds the supported maximum of {ceiling} MHz")); }
            limits::set_mem_locked_clocks(min, max, idx).unwrap_or_else(|e| die(1, format!("Error: {e}")));
            match limits::get_current_mem_clock(idx) {
                Some(act) if act != max => println!("Requested lock: {min}–{max} MHz — driver resolved to {act} MHz \
                    (nearest supported stock clock; see 'nvcurve memlock status' for the legal set)."),
                _ => println!("Memory clock locked to {min}–{max} MHz."),
            }
            println!("Note: a memory offset does not push the clock past this lock's ceiling — it changes the \
                      voltage used to reach it. Set the lock BEFORE the offset (`profile apply` does this).");
        }
        _ => die(2, "usage: nvcurve memlock status|set (--max MHz|--to-max) [--min MHz]|reset"),
    }
}

fn cmd_sensors(a: &Args) {
    let v = ops::sensors_json(a.gpu());
    if a.flag("--json") { println!("{}", serde_json::to_string_pretty(&v).unwrap()); return; }
    let c = |k: &str| v[k].as_i64().map_or("—".to_string(), |t| format!("{t} °C"));
    println!("Hotspot:  {}", c("hotspot_c"));
    println!("VRAM:     {}", c("vram_c"));
    if let Some(parts) = v["vram_partitions"].as_array().filter(|p| !p.is_empty()) {
        let s: Vec<String> = parts.iter().filter_map(|p| Some(format!("{} {}°", p[0].as_str()?, p[1].as_i64()?))).collect();
        println!("          {}", s.join("  "));
    }
    if let Some(src) = v["sensor_source"].as_str().filter(|s| !s.is_empty()) { println!("          ({src})"); }
    match v["throttle"]["descriptions"].as_array() {
        Some(d) if d.is_empty() => println!("Limited by: nothing (boosting freely)"),
        Some(d) => println!("Limited by: {}", d.iter().filter_map(Value::as_str).collect::<Vec<_>>().join(", ")),
        None => println!("Limited by: unknown (NVML unavailable)"),
    }
    match v["power_mizer"].as_object() {
        Some(p) => println!("PowerMizer: {} (supported: {})", p["current"].as_str().unwrap_or("?"),
                            p["supported"].as_array().map(|a| a.iter().filter_map(Value::as_str).collect::<Vec<_>>().join(", ")).unwrap_or_default()),
        None => println!("PowerMizer: not available (driver < 580 or unsupported GPU)"),
    }
    if let Some(r) = v["offset_ranges"]["gpc_mhz"].as_array() { println!("Core offset range: {} … {} MHz", r[0], r[1]); }
    if let Some(r) = v["offset_ranges"]["mem_mhz"].as_array() { println!("Memory offset range: {} … {} MHz (effective)", r[0], r[1]); }
    if a.flag("--raw") {
        let ch: Vec<String> = v["channels"].as_array().into_iter().flatten()
            .filter_map(|c| Some(format!("{}:{}°", c[0].as_i64()?, c[1].as_i64()?))).collect();
        println!("Thermal channels: {}", if ch.is_empty() { "none readable".into() } else { ch.join("  ") });
        println!("Architecture id: {}", v["architecture"]);
    }
}

fn cmd_powermizer(a: &Args) {
    let idx = a.gpu() as u32;
    match a.pos.get(1).map(String::as_str) {
        Some("status") | None => match limits::get_power_mizer(idx) {
            Ok(p) => {
                println!("Current: {}", p.current);
                for (_, name, text) in limits::POWER_MIZER_MODES {
                    if p.supported.contains(name) { println!("  {:<11} {text}", name); }
                }
            }
            Err(e) => die(1, format!("PowerMizer not available: {e}")),
        },
        Some("set") => {
            require_root();
            let m = a.pos.get(2).map(String::as_str).unwrap_or_else(|| die(2, "usage: nvcurve powermizer set (auto|adaptive|max|consistent)"));
            limits::set_power_mizer(idx, m).unwrap_or_else(|e| die(1, format!("Error: {e}")));
            println!("PowerMizer set to {m}.");
        }
        _ => die(2, "usage: nvcurve powermizer status | set (auto|adaptive|max|consistent)"),
    }
}

fn cmd_reset_all(a: &Args) {
    if a.flag("--dry-run") {
        println!("DRY RUN — would reset GPU {}: V/F offsets (GPU and memory), core cap, NVML clock offsets in every \
                  P-state, VRAM clock lock, power limit to its default, PowerMizer to auto. Nothing was written.", a.gpu());
        return;
    }
    require_root();
    let r = ops::reset_everything(a.gpu());
    for d in &r.done { println!("✓ {d}"); }
    for (k, v) in &r.components {
        if v != "verified" && v != "unchanged" { eprintln!("· {k}: {}", v.as_str().unwrap_or("?")); }
    }
    for e in &r.errs { eprintln!("✗ {e}"); }
    if let Err(e) = nvcurve::trial::reset_all_ended(r.ok()) { eprintln!("· trial journal: {e}"); }
    if !r.ok() { exit(1); }
}

/// Mirror the root helper's plausible field bounds without replacing its
/// authoritative root-owned configuration and validation on Apply.
fn validate_draft_fields(draft: &Map<String, Value>, max_delta: i64) -> Result<(), String> {
    const BOUNDS: &[(&str, i64, i64)] = &[
        ("mem_offset_mhz", -10_000, 10_000), ("power_limit_w", 1, 1_000),
        ("mem_locked_min_mhz", 1, nvcurve::safety::MAX_MEM_CLOCK_MHZ),
        ("mem_locked_max_mhz", 1, nvcurve::safety::MAX_MEM_CLOCK_MHZ),
        ("gpu_clock_cap_mhz", 210, 4_000), ("gpu_clock_comp_mhz", 0, nvcurve::safety::MAX_CLOCK_COMP_MHZ),
        ("flatten_from", 0, CT_POINTS as i64 - 1), ("flatten_mhz", 1, 10_000),
    ];
    for (key, value) in draft {
        match key.as_str() {
            "name" => if !value.as_str().is_some_and(nvcurve::profiles::native::is_canonical_profile_name) { return Err("invalid draft name".into()); },
            "gpu_name" => if !value.is_null() && !value.as_str().is_some_and(|s| s.len() <= 256) { return Err("invalid GPU name".into()); },
            "curve_deltas" => {
                if value.is_null() { continue; }
                let deltas = value.as_object().ok_or("invalid curve deltas")?;
                let up = max_delta.min(MAX_DELTA_KHZ);
                if deltas.len() > CT_POINTS || deltas.iter().any(|(k, v)|
                    !k.parse::<usize>().is_ok_and(|i| i < CT_POINTS && i.to_string() == *k) ||
                    !v.as_i64().is_some_and(|d| (MIN_DELTA_KHZ..=up).contains(&d))) {
                    return Err("invalid draft curve delta index or value".into());
                }
            },
            _ => match BOUNDS.iter().find(|b| b.0 == key.as_str()) {
                Some(&(_, lo, hi)) if value.is_null() || value.as_i64().is_some_and(|n| (lo..=hi).contains(&n)) => {},
                _ => return Err(format!("unknown or invalid draft field {key}")),
            }
        }
    }
    if let (Some(lo), Some(hi)) = (draft.get("mem_locked_min_mhz").and_then(Value::as_i64), draft.get("mem_locked_max_mhz").and_then(Value::as_i64)) {
        if lo > hi { return Err("VRAM lock minimum exceeds maximum".into()); }
    }
    Ok(())
}

/// Explicit user-requested validation. Never calls require_root or writes a
/// profile, snapshot, journal or GPU setting. It can read/wake the chosen GPU.
fn cmd_validate_draft(a: &Args, cfg: &Config) {
    use std::io::Read;
    let mut invalid_points = Vec::new();
    let result = (|| -> Result<Value, String> {
        let mut input = Vec::new();
        std::io::stdin().lock().take(256 * 1024 + 1).read_to_end(&mut input).map_err(|e| e.to_string())?;
        if input.len() > 256 * 1024 { return Err("draft request too large".into()); }
        let request: Value = serde_json::from_slice(&input).map_err(|e| e.to_string())?;
        let expected_gpu = request["expected_gpu"].as_str().filter(|s| !s.is_empty() && s.len() <= 256).ok_or("missing expected GPU name")?;
        let points = request["expected_points"].as_array().filter(|p| !p.is_empty() && p.len() <= CT_POINTS).ok_or("missing expected point layout")?;
        if points.iter().any(|p| !p.as_array().is_some_and(|p| p.len() == 2 && p[0].as_u64().is_some_and(|i| i < CT_POINTS as u64) && p[1].as_u64().is_some_and(|v| v <= 10_000_000))) {
            return Err("invalid expected point layout".into());
        }
        let draft = request["profile_data"].as_object().ok_or("missing profile data")?;
        validate_draft_fields(draft, cfg.max_delta_khz)?;
        let p = ProfileData::from_value(Value::Object(draft.clone()), "draft")?;
        nvcurve::profiles::apply::validate_profile_draft(a.gpu(), &p, cfg, expected_gpu, &request["expected_points"], &request["expected_device"], &mut invalid_points)
    })();
    match result {
        Ok(v) => println!("{}", json!({"ok": true, "validation": v})),
        Err(e) => { println!("{}", json!({"ok": false, "error": e, "invalid_points": invalid_points})); exit(1); }
    }
}

/// New GPU state only on a recognised machine and without an active CPU curve trial; resets need neither.
/// Nothing while a calibration measures. Holds the hardware lock while the returned file lives.
fn write_allowed(reset: bool) -> Result<std::fs::File, String> {
    use centurion_helpers::{calctx, calibration_hold, machine};
    if !reset { machine::check()?; }
    let lock = if reset { calctx::recovery_lock() } else { calctx::hardware_lock() }?;
    match calibration_hold() {
        Some(pid) => Err(format!("centurion-calibrate (pid {pid}) is measuring: the GPU curve and clocks stay as they are until it ends")),
        None => Ok(lock),
    }
}

fn main() {
    let a = parse_args();
    let default_level = if a.pos.first().map(String::as_str) == Some("autoload") { log::Level::Info } else { log::Level::Warn };
    logging::init(logging::level_from_env(default_level), false);
    let cfg = Config::load(Path::new(PERSISTENT_CONFIG_FILE));
    // GPU writes take the same lock as nvcurve-root-helper (non-root runs re-exec through sudo first).
    let (c0, c1) = (a.pos.first().map(String::as_str), a.pos.get(1).map(String::as_str));
    let writes = matches!((c0, c1), (Some("write" | "reset-all" | "autoload"), _)
        | (Some("snapshot"), Some("restore")) | (Some("profile"), Some("apply"))
        | (Some("memlock"), Some("set" | "reset")) | (Some("powermizer"), Some("set")));
    if c0 == Some("autoload") && a.flag("--dry-run") { die(2, "autoload does not support --dry-run"); }
    let profile_mutation=matches!((c0,c1),(Some("profile"),Some("save"|"default")));
    let sensor_probe = c0 == Some("sensors");
    let as_root = unsafe { libc::geteuid() } == 0;
    let resets = matches!((c0, c1), (Some("reset-all"), _) | (Some("memlock"), Some("reset")))
        || (c0 == Some("write") && (a.flag("--reset") || a.flag("--reset-all")));
    // The same conditions as nvcurve-root-helper, in the same lock order.
    let _hardware = (writes && !a.flag("--dry-run") && as_root)
        .then(|| write_allowed(resets).unwrap_or_else(|e| die(1, format!("nvcurve: {e}"))));
    let _lock = ((writes || sensor_probe || profile_mutation) && !a.flag("--dry-run") && as_root)
        .then(|| ops::gpu_write_lock().unwrap_or_else(|e| die(1, format!("nvcurve: {e}"))));
    // The trial of the GUI is respected here too; reset-all ends it once it succeeded.
    if writes && !a.flag("--dry-run") && as_root && c0 != Some("reset-all") {
        nvcurve::trial::before_write().unwrap_or_else(|e| die(1, format!("nvcurve: {e}")));
    }
    match a.pos.first().map(String::as_str) {
        Some("read") => cmd_read(&a),
        Some("inspect") => cmd_inspect(&a),
        Some("validate-draft") => cmd_validate_draft(&a, &cfg),
        Some("write") => cmd_write(&a, &cfg),
        Some("snapshot") => cmd_snapshot(&a, &cfg),
        Some("gpus") => cmd_gpus(),
        Some("profile") => cmd_profile(&a, &cfg),
        Some("memlock") => cmd_memlock(&a),
        Some("sensors") => cmd_sensors(&a),
        Some("powermizer") => cmd_powermizer(&a),
        Some("reset-all") => cmd_reset_all(&a),
        Some("autoload") => exit(run_autoload(&cfg)),
        Some(c @ ("serve" | "daemon" | "verify" | "setup" | "service")) =>
            die(2, format!("nvcurve: '{c}' is not ported yet in the Rust build")),
        Some(c) => die(2, format!("nvcurve: unknown command '{c}'\n\n{USAGE}")),
        None => { print!("{USAGE}"); exit(2); }
    }
}

#[cfg(test)]
mod draft_tests {
    use super::*;
    #[test]
    fn read_only_draft_schema_rejects_bad_values_before_gpu_access() {
        for bad in [json!({"name":"_live","curve_deltas":{"01":0}}),
            json!({"name":"_live","curve_deltas":{"1":900000}}),
            json!({"name":"_live","curve_deltas":{"1":true}}),
            json!({"name":"_live","mem_locked_min_mhz":2000,"mem_locked_max_mhz":1000}),
            json!({"name":"_live","gpu_clock_cap_mhz":99999}),
            json!({"name":"_live","unknown":null})] {
            assert!(validate_draft_fields(bad.as_object().unwrap(), 200000).is_err());
        }
        let good = json!({"name":"_live","curve_deltas":{"1":-15000},"gpu_clock_cap_mhz":null});
        assert!(validate_draft_fields(good.as_object().unwrap(), 200000).is_ok());
    }
}
