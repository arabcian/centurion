//! CPU-GPU power coupling: how many GPU watts a CPU watt costs.

use super::*;

fn nvidia_smi() -> Option<&'static std::path::Path> {
    ["/usr/bin/nvidia-smi", "/bin/nvidia-smi", "/opt/bin/nvidia-smi"].into_iter().map(std::path::Path::new).find(|p| centurion_helpers::trusted_path(p))
}

/// One nvidia-smi query, bounded in time and output: a driver that stops answering must not hold the
/// restore of the CPU setting the coupling measurement changed.
fn nvidia_query(exe: &std::path::Path, query: &str) -> Option<String> {
    let out = centurion_helpers::child_output::run(exe, &[format!("--query-gpu={query}"), "--format=csv,noheader,nounits".to_owned()],
                                                   Duration::from_secs(2), 4096).ok()?;
    (out.code == Some(0)).then_some(out.stdout)
}

pub(super) fn nvidia_sample_from(exe: &std::path::Path) -> Option<(f64, f64, f64)> {
    let t = nvidia_query(exe, "power.draw,clocks.gr,utilization.gpu")?;
    let v: Vec<f64> = t.lines().next()?.split(',').filter_map(|x| x.trim().parse().ok()).collect();
    (v.len() == 3).then(|| (v[0], v[1], v[2]))
}

fn nvidia_sample() -> Option<(f64, f64, f64)> { nvidia_sample_from(nvidia_smi()?) }

/// The GPU the coupling measures (bus id and name): the same one must answer at the start and the end.
fn nvidia_identity() -> Option<String> {
    nvidia_query(nvidia_smi()?, "pci.bus_id,name").and_then(|t| t.lines().next().map(str::to_owned))
}

/// CPU, GPU and GPU-clock readings of each CPU state, each pair low -> high CPU power.
pub(super) fn coupling_line(c: [f64; 2], g: [f64; 2], k: [f64; 2], util_min: f64) -> String {
    format!("CPU {:.1} -> {:.1} W, GPU {:.1} -> {:.1} W, GPU clock {:.0} -> {:.0} MHz, GPU busy >= {util_min:.0} %", c[0], c[1], g[0], g[1], k[0], k[1])
}

/// `--gpu-coupling`: while a GPU-bound game or benchmark runs, the CPU's power is switched between
/// two levels (EPP performance / power, else boost on / off) in 15 s blocks, and what the GPU's
/// power and clock do in response is read: how many of the watts the CPU saves the GPU really gets
/// (Dynamic Boost), and how much clock a GPU watt buys. Autotune's gaming goal uses it to credit CPU
/// power savings as GPU throughput.
pub(super) fn coupling_main(cal: &mut Calibration, secs: u64) -> Result<(), String> {
    if !centurion_helpers::dgpu_usable() { return Err("the NVIDIA dGPU is off or not usable".into()); }
    let (_, _, util) = nvidia_sample().ok_or("nvidia-smi gives no reading")?;
    if util < 70.0 { return Err(format!("GPU utilisation {util:.0} %: start a GPU-bound game or benchmark first (windowed is fine), then run this")); }
    // While dynamic EPP is on the kernel owns EPP (writes are refused or undone at the next power event):
    // the boost switch is the lever then.
    let epp_ok = tune::find("cpu.epp").is_some_and(|t| !tune::files(t).is_empty())
        && tune::find("cpu.dynamic_epp").and_then(tune::current).as_deref() != Some("enabled");
    let (key, hi, lo) = if epp_ok { ("cpu.epp", "performance", "power") } else { ("cpu.boost", "1", "0") };
    // The coupling holds for one profile, power source, set of limits, adapter and GPU: recorded with the
    // result, and the same at the end (CPU EPP / boost, which this run switches itself, are not part of it).
    let context0 = centurion_helpers::calctx::coupling_context(&centurion_helpers::calctx::capture(None));
    let gpu0 = nvidia_identity();
    let mut j = Journal::default();
    let blocks = ((secs / 15).max(4) / 2 * 2) as usize;
    eprintln!("coupling: {blocks} blocks of 15 s, {key} {hi} / {lo} alternating; keep the game running");
    let mut acc: [Vec<(f64, f64, f64, f64)>; 2] = [Vec::new(), Vec::new()];
    for b in 0..blocks {
        if STOP.load(Ordering::SeqCst) { break; }
        let high = b % 2 == 0;
        if let Err(e) = j.set(key, if high { hi } else { lo }) {
            let errs = j.restore();
            return Err(if errs.is_empty() { format!("{key}: {e}") } else { format!("{key}: {e}; restoration incomplete: {}", errs.join("; ")) });
        }
        std::thread::sleep(Duration::from_secs(3));
        for _ in 0..12 {
            if STOP.load(Ordering::SeqCst) { break; }
            let ((), cpu) = bench::with_pkg_power(|| std::thread::sleep(Duration::from_millis(800)));
            if let (Some(c), Some((g, clk, u))) = (cpu, nvidia_sample()) { acc[high as usize].push((c, g, clk, u)); }
        }
        eprint!("\r  block {}/{blocks}", b + 1);
    }
    let errs = j.restore();
    if !errs.is_empty() { return Err(format!("restoration incomplete: {}", errs.join("; "))); }
    if STOP.load(Ordering::SeqCst) { return Err("coupling interrupted".into()); }
    eprintln!();
    let context1 = centurion_helpers::calctx::coupling_context(&centurion_helpers::calctx::capture(None));
    if context1 != context0 || nvidia_identity() != gpu0 {
        return Err("the power context (profile, power source, limits, adapter) or the GPU changed during the measurement: nothing stored".into());
    }
    let mean = |v: &[(f64, f64, f64, f64)], f: fn(&(f64, f64, f64, f64)) -> f64| v.iter().map(f).sum::<f64>() / v.len().max(1) as f64;
    let (lo_s, hi_s) = (&acc[0], &acc[1]);
    if lo_s.len() < 10 || hi_s.len() < 10 { return Err("too few readings".into()); }
    let (c_hi, c_lo) = (mean(hi_s, |x| x.0), mean(lo_s, |x| x.0));
    let (g_hi, g_lo) = (mean(hi_s, |x| x.1), mean(lo_s, |x| x.1));
    let (k_hi, k_lo) = (mean(hi_s, |x| x.2), mean(lo_s, |x| x.2));
    let util_min = mean(hi_s, |x| x.3).min(mean(lo_s, |x| x.3));
    let dc = c_hi - c_lo;
    if dc < 3.0 { return Err(format!("the CPU power hardly moved ({dc:.1} W): the game does not load the CPU enough to measure this")); }
    let c = (-(g_hi - g_lo) / dc).clamp(0.0, 1.5);
    let eps = ((g_lo / g_hi).ln().abs() > 0.02).then(|| ((k_lo / k_hi).ln() / (g_lo / g_hi).ln()).clamp(0.0, 1.0));
    let reliable = util_min >= 85.0;
    println!("{}", coupling_line([c_lo, c_hi], [g_lo, g_hi], [k_lo, k_hi], util_min));
    println!("coupling: the GPU gets {:.0} % of a watt the CPU saves; clock per GPU power (elasticity) {}{}", c * 100.0,
             eps.map_or("not measurable (GPU power hardly moved)".into(), |e| format!("{e:.2}")),
             if reliable { "" } else { " - the GPU was not fully busy in both states (CPU-bound moments): treat as a rough figure" });
    cal.coupling = Some(json!({"c": round3(c), "eps": eps.map(round3), "cpu_w": round3(c_hi), "gpu_w": round3(g_hi), "util_min": util_min.round(),
                               "lever": key, "reliable": reliable, "t": now(), "context": context0, "gpu": gpu0}));
    save(cal)
}
