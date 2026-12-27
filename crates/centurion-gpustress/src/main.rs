//! centurion-gpustress - GPU stability test over Vulkan compute. Runs as the user (never through pkexec),
//! touches no clocks or curves: it only loads the GPU while the user's curve is in effect.
//!
//!   centurion-gpustress list                                           JSON array of the Vulkan devices
//!   centurion-gpustress vram --device <pci> --percent <10..95> --seconds <s> [--vram-profile patterns|invert|combo-power|combo-droop|scattered|retention]
//!   centurion-gpustress core --device <pci> --seconds <s> [--load mix|classic|exact|droop|step|cache|branch|power-1|power-2|power-4|power-mem64|power-mem256|droop-fma-control|droop-fma-barrier|droop-fma]
//!   centurion-gpustress wait --device <pci>                            time a program waits for the GPU, once per line of stdin
//!
//! `vram` / `core` print one JSON object per line on stdout (`start`, `progress`, `error`, `end`);
//! diagnostics go to stderr. Exit code: 0 pass, 1 errors found, 2 device lost, 3 init failure or bad
//! arguments, 4 stopped. The full specification is docs/GPUSTRESS.md.

mod cores;
mod coverage;
mod stock;
mod ctx;
mod device;
mod droop;
mod exact;
mod experimental;
mod vram;
mod wait;

use ash::vk;
use serde_json::{json, Value};
use std::io::Write;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Instant;

/// Set by SIGTERM / SIGINT; the tests look at it between submissions.
static STOP: AtomicBool = AtomicBool::new(false);

extern "C" fn on_stop(_: libc::c_int) { STOP.store(true, Ordering::SeqCst); }

fn emit(v: &Value) {
    let mut out = std::io::stdout().lock();
    let _ = writeln!(out, "{v}");
    let _ = out.flush();
}

const LINES_PER_PASS: u32 = 16;
const LINES_PER_RUN: u32 = 200;

/// What `progress` and `end` report, and the caps on `error` lines.
#[derive(Default)]
struct State { passes: u64, errors: u64, bytes_checked: u64, lines: u32, last_progress: f64,
    /// The core test is sizing its work: `error` lines say so, their `pass` is the one that would come next.
    setup: bool,
    /// How long the submissions took, for `end`; None when none was measured.
    gpu: Option<ctx::Measured>,
    /// The core test: what each load did.
    loads: Vec<cores::Done>, experiment: Option<Value>,
    error_stats: std::collections::BTreeMap<&'static str, ctx::ErrorStats>,
    vram_traffic: Option<VramTraffic>, active_start: Option<Instant>, vram_profile: Option<&'static str>, retention_holds: u64, retention_hold_s: f64 }

/// Logical payload traffic, not a hardware DRAM-bus performance counter. Only completed submissions count.
#[derive(Default)]
struct VramTraffic { written: u64, read: u64, gpu_s: f64, gpu_timing_complete: bool }
impl VramTraffic {
    fn summary(&self, elapsed: f64) -> Value {
        let bytes = self.written.saturating_add(self.read);
        let mut v = json!({"schema": 1, "written_bytes": self.written, "read_bytes": self.read, "elapsed_s": secs(elapsed)});
        if elapsed > 0.0 && bytes > 0 { v["gbps"] = json!((bytes as f64 / elapsed / 1e9 * 100.0).round()/100.0); }
        if self.gpu_timing_complete && self.gpu_s > 0.0 && bytes > 0 {
            v["gpu_s"] = json!(secs(self.gpu_s));
            v["gpu_gbps"] = json!((bytes as f64 / self.gpu_s / 1e9 * 100.0).round()/100.0);
        }
        v
    }
}

impl State {
    /// At most one `progress` line per second.
    fn progress(&mut self, t0: Instant) {
        let t = t0.elapsed().as_secs_f64();
        if t - self.last_progress >= 1.0 {
            self.last_progress = t;
            let mut line = json!({"ev": "progress", "t": secs(t), "passes": self.passes, "bytes_checked": self.bytes_checked, "errors": self.errors});
            if let Some(v) = &self.vram_traffic { line["traffic"] = v.summary(self.active_start.map_or(t, |a| a.elapsed().as_secs_f64())); if let Some(gbps)=line["traffic"].get("gbps").cloned() { line["gbps"]=gbps; } }
            emit(&line);
        }
    }

    /// Counts `count` wrong words; prints the first few as `error` lines within the caps (16 per pass, 200 per
    /// run). `in_pass` is how many lines this pass has printed.
    #[allow(clippy::too_many_arguments)]
    fn wrong(&mut self, t0: Instant, in_pass: &mut u32, pass: u64, pattern: &'static str, count: u32, first: &[[u64; 3]], stats: &ctx::ErrorStats) {
        self.errors += count as u64;
        if count != 0 { self.error_stats.entry(pattern).or_default().merge(stats); }
        for &[word, expected, actual] in first {
            if *in_pass < LINES_PER_PASS && self.lines < LINES_PER_RUN {
                *in_pass += 1;
                self.lines += 1;
                let mut line = json!({"ev": "error", "t": secs(t0.elapsed().as_secs_f64()), "pass": pass, "pattern": pattern,
                    "word": word, "expected": format!("0x{expected:08x}"), "actual": format!("0x{actual:08x}")});
                if self.setup { line["phase"] = json!("setup"); }
                emit(&line);
            }
        }
    }
}

/// Seconds to milliseconds precision, for the JSON lines.
fn secs(t: f64) -> f64 { (t * 1000.0).round() / 1000.0 }

/// Prints the `end` line and returns the exit code that goes with `status`, so the two always agree.
fn end(status: &str, t: f64, st: &State, msg: &str) -> i32 { end_with(status, t, st, msg, &[]) }

/// `end` with more fields.
fn end_with(status: &str, t: f64, st: &State, msg: &str, more: &[(&str, Value)]) -> i32 {
    let mut line = json!({"ev": "end", "status": status, "t": secs(t), "passes": st.passes, "errors": st.errors, "msg": msg});
    if let Some(m) = &st.gpu {
        if let Some(busy) = m.busy { line["gpu_busy_pct"] = json!((busy * 10_000.0).round() / 100.0); }
        line["submit_ms_max"] = json!((m.longest * 10_000.0).round() / 10.0);
        if !m.longest_in.0.is_empty() { line["submit_max_in"] = json!({"load": m.longest_in.0, "phase": m.longest_in.1}); }
        line["timing"] = json!(if m.gpu_clock { "gpu" } else { "host" });
        line["timing_invalid"] = json!(m.invalid);
    }
    if let Some(start) = st.active_start { line["active_s"] = json!(secs(start.elapsed().as_secs_f64())); }
    if let Some(profile) = st.vram_profile {
        line["vram_profile"] = json!(profile);
        line["coverage_complete"] = json!(vram::coverage_complete(st));
        if profile == "retention" { line["retention_holds"] = json!(st.retention_holds); line["retention_hold_s"] = json!(secs(st.retention_hold_s)); }
    }
    if let Some(v) = &st.vram_traffic { line["traffic"] = v.summary(st.active_start.map_or(0.0, |a| a.elapsed().as_secs_f64())); if let Some(gbps)=line["traffic"].get("gbps").cloned() { line["gbps"]=gbps; } }
    if !st.error_stats.is_empty() {
        line["error_stats"] = st.error_stats.iter().map(|(&pattern, s)| {
            let mut value = json!({"wrong_words": s.words, "bit_counts": s.bits, "single_bit_words": s.single});
            if let Some((lo, hi)) = s.bounds { value["word_bounds"] = json!([lo, hi]); value["bounds_exact"] = json!(s.exact); }
            (pattern.to_string(), value)
        }).collect::<serde_json::Map<_, _>>().into();
    }
    if let Some(v) = &st.experiment { line["experiment"] = v.clone(); }
    if !st.loads.is_empty() {
        if st.vram_profile.is_none() { line["coverage_complete"] = json!(st.loads.iter().all(|l| l.passes > 0)); }
        line["loads"] = st.loads.iter().map(|l| {
            let mut o = json!({"passes": l.passes, "errors": l.errors, "checked_bytes": l.checked_bytes, "fma_operations": l.fma, "gpu_s": secs(l.gpu_s), "host_s": secs(l.host_s), "submit_ms_max": (l.longest * 10_000.0).round() / 10.0});
            if let Some((t, gpu_s)) = l.first_error { o["first_error_t"] = json!(secs(t)); o["first_error_gpu_s"] = json!(secs(gpu_s)); }
            (l.name.to_string(), o)
        }).collect::<serde_json::Map<_, _>>().into();
    }
    for (k, v) in more { line[*k] = v.clone(); }
    emit(&line);
    match status { "pass" => 0, "fail" => 1, "device_lost" => 2, "init_failed" => 3, _ => 4 }
}

/// `end` line and exit code 3: nothing was tested.
fn init_failed(msg: &str) -> ! {
    std::process::exit(end("init_failed", 0.0, &State::default(), msg))
}

/// A Vulkan error after the test started. A lost device (or a hung one, see below) is itself a failed test and is not recreated;
/// any other error ends the run as `init_failed` (not a verdict about the GPU).
fn vk_end(e: vk::Result, t: f64, st: &State) -> i32 {
    let (status, reason, msg) = match e {
        vk::Result::ERROR_DEVICE_LOST => ("device_lost", "device_lost", "the device was lost".to_string()),
        // Work that does not finish in 10 s is a failed test, but `reason` keeps it apart: the driver has not
        // said that the device is gone, and another program or the driver can be what holds it up.
        vk::Result::TIMEOUT => ("device_lost", "timeout", "the GPU stopped responding".to_string()),
        _ => ("init_failed", "vulkan_error", format!("Vulkan error: {e}")),
    };
    end_with(status, t, st, &msg, &[("reason", json!(reason)), ("vk_result", json!(e.as_raw()))])
}

#[derive(Debug)]
struct Args { vram: bool, vram_profile: vram::VramProfile, load: cores::Kind, device: String, percent: u32, seconds: u64, hold_seconds: u64, experiment: experimental::Options, reference: Option<(stock::Action, std::path::PathBuf)> }

fn parse(argv: &[String]) -> Result<Args, String> {
    let vram = match argv.first().map(String::as_str) {
        Some("vram") => true,
        Some("core") => false,
        _ => return Err("usage: centurion-gpustress list | vram --device <pci> --percent <10..95> --seconds <s> [--vram-profile patterns|invert|combo-power|combo-droop|scattered|retention] [--hold-seconds 30..60] | core --device <pci> --seconds <s> [--load mix|classic|exact|droop|step|cache|branch|power-1|power-2|power-4|power-mem64|power-mem256|droop-fma-control|droop-fma-barrier|droop-fma] [--rounds N --reference-action capture|verify --reference-file PATH]".into()),
    };
    let (mut device, mut percent, mut seconds) = (None, None, None);
    let mut load = cores::Kind::Mix;
    let mut hold = None;
    let (mut reference_action, mut reference_file) = (None,None);
    let mut vram_profile = vram::VramProfile::Patterns;
    let (mut burst, mut reads, mut rounds) = (None, None, None);
    let mut it = argv[1..].iter();
    while let Some(flag) = it.next() {
        let val = it.next().ok_or(format!("{flag} needs a value"))?;
        match flag.as_str() {
            "--device" => device = Some(val.clone()),
            "--percent" if vram => percent = Some(val.parse::<u32>().map_err(|_| "--percent is not a number")?),
            "--seconds" => seconds = Some(val.parse::<u64>().map_err(|_| "--seconds is not a number")?),
            "--vram-profile" if vram => vram_profile = vram::VramProfile::parse(val).ok_or("unknown VRAM profile")?,
            "--hold-seconds" if vram => hold = Some(val.parse::<u64>().map_err(|_| "invalid --hold-seconds")?),
            "--reference-action" if !vram => reference_action=Some(stock::Action::parse(val).ok_or("invalid reference action")?),
            "--reference-file" if !vram => reference_file=Some(std::path::PathBuf::from(val)),
            "--load" if !vram => load = cores::Kind::parse(val).ok_or("unknown --load profile")?,
            "--burst" if !vram => burst = Some(val.parse::<u32>().map_err(|_| "invalid --burst")?),
            "--reads" if !vram => reads = Some(val.parse::<u32>().map_err(|_| "invalid --reads")?),
            "--rounds" if !vram => rounds = Some(val.parse::<u32>().map_err(|_| "invalid --rounds")?),
            _ => return Err(format!("unknown argument {flag}")),
        }
    }
    let percent = if vram { percent.ok_or("--percent is required")? } else { 0 };
    if vram && !(10..=95).contains(&percent) { return Err("--percent must be 10..95".into()); }
    let seconds = seconds.ok_or("--seconds is required")?;
    if seconds == 0 { return Err("--seconds must be at least 1".into()); }
    let hold_seconds = hold.unwrap_or(30);
    if hold.is_some() && vram_profile != vram::VramProfile::Retention { return Err("--hold-seconds requires retention".into()); }
    if vram_profile == vram::VramProfile::Retention && (!(30..=60).contains(&hold_seconds) || seconds <= hold_seconds) { return Err("retention needs 30..60 hold seconds and a longer total duration".into()); }
    let mut experiment = experimental::Options::default();
    match load {
        cores::Kind::Experimental(p) => {
            if !p.droop() && (burst.is_some() || reads.is_some()) { return Err("--burst and --reads require a droop-fma profile".into()); }
            if let Some(b) = burst { if !(1..=8192).contains(&b) { return Err("--burst must be 1..8192".into()); } experiment.burst = b; }
            if let Some(r) = reads { if !(1..=8).contains(&r) { return Err("--reads must be 1..8".into()); } experiment.reads = r; }
            if let Some(n) = rounds {
                if n < p.min_rounds() || n > experiment.max_rounds(p) { return Err("--rounds outside the supported work range".into()); }
                experiment.rounds = Some(n);
            }
        }
        _ if burst.is_some() || reads.is_some() || rounds.is_some() => return Err("experiment options require an experimental load".into()),
        _ => {}
    }
    let reference=match (reference_action,reference_file) {
        (None,None)=>None,
        (Some(action),Some(path)) if matches!(load,cores::Kind::Experimental(p) if !p.droop()) && experiment.rounds.is_some() && !path.as_os_str().is_empty()=>Some((action,path)),
        _=>return Err("stock reference requires a power profile, fixed --rounds, --reference-action capture|verify and --reference-file".into()),
    };
    Ok(Args { vram, vram_profile, load, device: device.ok_or("--device is required")?, percent, seconds, hold_seconds, experiment, reference })
}

fn list() -> i32 {
    let gpus = device::open().and_then(|(entry, instance)| device::list(&instance).map(|g| (entry,instance,g)));
    match gpus {
        Ok((_entry,instance,g)) => {
            let arr: Vec<Value> = g.iter().map(|g| json!({
                "pci": g.pci, "name": g.name, "vendor_id": g.vendor_id, "device_id": g.device_id,
                "type": g.kind, "vram_mib": g.vram_mib, "driver": g.driver,
                "reported_arithmetic": device::arithmetic_features(&instance,g)})).collect();
            println!("{}", Value::Array(arr));
            0
        }
        Err(e) => {
            eprintln!("centurion-gpustress: {e}");
            println!("[]");  // still valid JSON for the GUI; the exit code says it failed
            3
        }
    }
}

fn main() {
    let argv: Vec<String> = std::env::args().skip(1).collect();
    if argv.first().map(String::as_str) == Some("list") {
        std::process::exit(list());
    }
    if let [mode, flag, pci] = argv.as_slice() {
        if mode == "wait" && flag == "--device" { std::process::exit(wait::run(pci)); }
    }
    match parse(&argv) {
        Ok(a) => {
            // SAFETY: the handler only stores to an atomic.
            unsafe {
                libc::signal(libc::SIGTERM, on_stop as *const () as libc::sighandler_t);
                libc::signal(libc::SIGINT, on_stop as *const () as libc::sighandler_t);
            }
            if let Some((action,path)) = a.reference {
                if let cores::Kind::Experimental(profile)=a.load { std::process::exit(stock::run(&a.device,a.seconds,profile,a.experiment,action,&path)); }
            }
            std::process::exit(if a.vram { vram::run(&a.device, a.percent, a.seconds, a.vram_profile, a.hold_seconds) } else { cores::run(&a.device, a.seconds, a.load, a.experiment) })
        }
        Err(e) => init_failed(&e),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn vram_profiles_are_opt_in_and_mode_checked() {
        let args = |s: &str| parse(&s.split(' ').map(String::from).collect::<Vec<_>>());
        let base="vram --device vk:0 --percent 10 --seconds 60";
        assert_eq!(args(base).unwrap().vram_profile,vram::VramProfile::Patterns);
        for profile in ["invert","combo-power","combo-droop","scattered","retention"] {
            assert_eq!(args(&format!("{base} --vram-profile {profile}")).unwrap().vram_profile.name(),profile);
        }
        assert!(args(&format!("{base} --vram-profile nonsense")).is_err());
        assert!(args(&format!("{base} --hold-seconds 30")).is_err());
        assert!(args(&format!("{base} --vram-profile retention --hold-seconds 60")).is_err());
        assert!(args(&format!("{base} --vram-profile retention --hold-seconds 29")).is_err());
        assert!(args("core --device vk:0 --seconds 60 --vram-profile invert").is_err());
    }

    #[test]
    fn vram_traffic_is_completed_logical_payload() {
        let mut t = VramTraffic { written: 20_000_000_000, read: 10_000_000_000, gpu_s: 1.0, gpu_timing_complete: true };
        assert_eq!(t.summary(2.0)["gbps"], 15.0);
        assert_eq!(t.summary(2.0)["gpu_gbps"], 30.0);
        t.gpu_timing_complete = false;
        assert!(t.summary(2.0).get("gpu_gbps").is_none());
    }

    #[test]
    fn load_is_for_the_core_test_and_mix_by_default() {
        let args = |s: &str| parse(&s.split(' ').map(String::from).collect::<Vec<_>>());
        assert_eq!(args("core --device x --seconds 5").unwrap().load, cores::Kind::Mix);
        assert_eq!(args("core --device x --seconds 5 --load classic").unwrap().load, cores::Kind::Classic);
        assert_eq!(args("core --load exact --device x --seconds 5").unwrap().load, cores::Kind::Exact);
        assert_eq!(args("core --device x --seconds 5 --load power").unwrap().load, cores::Kind::Experimental(experimental::Profile::Power4));
        assert!(args("core --device x --seconds 5 --load power-mem256 --rounds 1").is_err());
        assert!(args("core --device x --seconds 5 --load mix --burst 64").is_err());
        assert!(args("core --device x --seconds 5 --load droop-fma --burst 0").is_err());
        let d = args("core --device x --seconds 5 --load droop-fma --burst 64 --reads 4 --rounds 8").unwrap();
        assert_eq!((d.experiment.burst, d.experiment.reads, d.experiment.rounds), (64,4,Some(8)));
        assert!(args("vram --device x --percent 10 --seconds 5 --load exact").is_err());
    }

    #[test]
    fn vk_errors_map_to_exit_codes() {
        assert_eq!(vk_end(vk::Result::ERROR_DEVICE_LOST, 0.0, &State::default()), 2);
        assert_eq!(vk_end(vk::Result::TIMEOUT, 0.0, &State::default()), 2);  // fence timeout = hung GPU
        assert_eq!(vk_end(vk::Result::ERROR_OUT_OF_HOST_MEMORY, 0.0, &State::default()), 3);
    }
}
