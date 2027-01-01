//! centurion-cpustress - CPU stability test for Curve Optimizer / undervolt offsets. Runs as the user
//! (never through pkexec) and touches no clocks or curves: it only loads the CPU while the user's curve is in effect.
//!
//!   centurion-cpustress info
//!       {"cores": [{"cpus": [0, 16], "l3": 0}, ...], "loads": {"sse": true, "avx2": true, "avx512": true, "power": true}}
//!   centurion-cpustress percore --load <sse|avx2|avx512|power> --seconds <per core> [--cycles N] [--transitions] [--cpus LIST]
//!       one thread, moved from physical core to physical core (the first logical CPU of each; LIST picks some)
//!   centurion-cpustress allcore --load <sse|avx2|avx512|power> --seconds <s> [--transitions]
//!       one thread on every online logical CPU (`power`: the highest-current load, see work.rs)
//!
//!   centurion-cpustress percore|allcore --load co [--cycles N] [--kernel K] [--cpus LIST]
//!       Curve Optimizer cycles default to 60 s (40 s steady, 20 s transitions); 24 s quick
//!       cycles (12 s steady, 12 s transitions) are available for CO search probes.
//!       percore: each core in turn gets N cycles; allcore: N cycles on every online CPU. K = first kernel.
//!
//!   centurion-cpustress percore --load hop --seconds <s> [--cpus LIST]
//!       one thread hopping from core to core every 0.3-60 ms, with and without idle waits, over every ordered
//!       pair of the listed cores (at least two), see hop.rs
//!
//!   centurion-cpustress percore|allcore --load fftram --seconds <s> [--cycles N (percore)] [--transitions] [--cpus LIST (percore)]
//!       the FFT of `--load co` on data larger than the L3 cache, so the memory controller and RAM work as well.
//!       A wrong result here can come from the memory settings, not only from the core that found it.
//!
//!   centurion-cpustress percore|allcore --load <int|fp|cache|mem|transient|mixed> --seconds <s> [...as for sse]
//!       ZenSMU's six workloads, see zen.rs. `mem` works in RAM: a wrong result can come from the memory settings.
//!
//! Output: one JSON object per line on stdout.
//!   {"ev":"start","mode","load","seconds","cycles","transitions","cpus":[...]}
//!   {"ev":"core","t","cpu","cycle"}                     percore: the thread moved to this CPU
//!   {"ev":"progress","t","chunks","errors"[,"cpu"]}       at most once per second
//!   {"ev":"error","t","cpu","seed","kernel_index","data_seed","expected","actual"[,"idle_ms"]}   a chunk that differs from
//!       the reference (at most 200 lines); `idle_ms`: --load co, the pause before the failing wake burst
//!   {"ev":"core_end","t","cpu","chunks","errors"[,"skipped"]}
//!   {"ev":"phase","t","cycle","phase","kernel","mhz_avg","mhz_max"[,"cpu"]}   --load co: a phase just ended
//!   {"ev":"end","status":"pass|fail|stopped|init_failed","t","chunks","errors","failed":[cpu...],"msg"}
//! Exit code: 0 pass, 1 errors found, 3 init failure or bad arguments, 4 stopped.
//!
//! How a result is known to be right: before the test, the reference hash of every seed is computed on two
//! different cores at the same time and must agree (a third core breaks a tie). Every chunk of the test is
//! compared with it. A core that returns one wrong chunk has failed; the per-core test moves on to the next
//! core, the all-core test stops that CPU's thread. Many unstable offsets never return a wrong number but
//! crash the machine or raise a machine check instead: the GUI covers both (kernel events, unfinished runs).
//!
//! `--transitions`: the last third of each core's time (all-core: of the run) alternates single chunks with
//! pauses of 1-200 ms, so the core keeps dropping into idle states and boosting back out of them - where
//! Curve Optimizer offsets often fail although a steady load passes.

mod co;
mod cowork;
mod hop;
mod topo;
mod work;
mod zen;

use serde_json::{json, Value};
use std::io::Write;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use work::Load;

/// Set by SIGTERM / SIGINT; the workers look at it after every chunk.
static STOP: AtomicBool = AtomicBool::new(false);
extern "C" fn on_stop(_: libc::c_int) { STOP.store(true, Ordering::SeqCst); }

const NSEEDS: u64 = 8;
const MAX_ERROR_LINES: u32 = 200;
const PAUSES_MS: [u64; 8] = [1, 3, 10, 30, 200, 2, 50, 100];

fn emit(v: &Value) {
    let mut out = std::io::stdout().lock();
    let _ = writeln!(out, "{v}");
    let _ = out.flush();
}

fn secs(t: Instant) -> f64 { (t.elapsed().as_secs_f64() * 1000.0).round() / 1000.0 }

#[derive(Debug, PartialEq)]
struct Args { per_core: bool, load: Load, seconds: u64, cycles: u32, transitions: bool, cpus: Option<Vec<usize>>, co: bool, kernel: usize, hop: bool, ram: bool, zen: Option<zen::Zen> }

const USAGE: &str = "usage: centurion-cpustress dram <MiB> <seconds> | info | physical --load sse --seconds <s> | percore --load <sse|avx2|avx512|power> --seconds <s> [--cycles N] [--transitions] [--cpus LIST] | allcore --load <sse|avx2|avx512|power> --seconds <s> [--transitions] | percore|allcore --load co [--seconds 24|60] [--cycles N] [--kernel 0-2] [--cpus LIST (percore)] | percore --load hop --seconds <s> [--cpus LIST] | percore|allcore --load fftram --seconds <s> [--cycles N (percore)] [--transitions] [--cpus LIST (percore)] | percore|allcore --load <int|fp|cache|mem|transient|mixed> (as fftram)";

fn parse(argv: &[String]) -> Result<Args, String> {
    let per_core = match argv.first().map(String::as_str) {
        Some("percore") => true,
        Some("allcore" | "physical") => false,
        _ => return Err(USAGE.into()),
    };
    let (mut load, mut seconds, mut cycles, mut transitions, mut cpus, mut kernel) = (None, None, None, false, None, None);
    let mut it = argv[1..].iter();
    while let Some(flag) = it.next() {
        if flag == "--transitions" { transitions = true; continue; }
        let val = it.next().ok_or(format!("{flag} needs a value"))?;
        match flag.as_str() {
            "--load" => load = Some(val.as_str()),
            "--seconds" => seconds = Some(val.parse::<u64>().map_err(|_| "--seconds is not a number")?),
            "--cycles" => cycles = Some(val.parse::<u32>().map_err(|_| "--cycles is not a number")?),
            "--cpus" if per_core => cpus = Some(topo::parse_list(val).filter(|l| !l.is_empty()).ok_or("--cpus is not a CPU list")?),
            "--kernel" => kernel = Some(val.parse::<usize>().map_err(|_| "--kernel is not a number")?),
            _ => return Err(format!("unknown argument {flag}")),
        }
    }
    let load = load.ok_or("--load is required")?;
    let co = load == "co";
    if argv[0]=="physical" && (co || load=="hop") {return Err("physical requires a standard load".into())}
    let cycles = cycles.unwrap_or(1);
    if !(1..=100).contains(&cycles) { return Err("--cycles must be 1..100".into()); }
    if co {
        // The 24-second screening variant still runs ALL ten boost/idle phases.
        if transitions { return Err("--transitions is implicit in --load co".into()); }
        let seconds = seconds.unwrap_or(co::CYCLE.as_secs());
        if seconds != 24 && seconds != co::CYCLE.as_secs() {
            return Err("--load co allows only --seconds 24 or 60".into());
        }
        let kernel = kernel.unwrap_or(0);
        if kernel >= cowork::KERNELS.len() { return Err("--kernel must be 0..2".into()); }
        return Ok(Args { per_core, load: Load::Sse, seconds, cycles, transitions, cpus, co, kernel, hop: false, ram: false, zen: None });
    }
    if load == "hop" {
        if !per_core { return Err("--load hop is per-core only".into()); }
        if transitions || kernel.is_some() || cycles != 1 { return Err("--load hop takes only --seconds and --cpus".into()); }
        let seconds = seconds.ok_or("--seconds is required")?;
        if !(1..=86_400).contains(&seconds) { return Err("--seconds must be 1..86400".into()); }
        return Ok(Args { per_core, load: Load::Sse, seconds, cycles, transitions, cpus, co: false, kernel: 0, hop: true, ram: false, zen: None });
    }
    if kernel.is_some() { return Err("--kernel goes with --load co only".into()); }
    if !per_core && cycles != 1 { return Err("unknown argument --cycles".into()); }
    let seconds = seconds.ok_or("--seconds is required")?;
    if !(1..=86_400).contains(&seconds) { return Err("--seconds must be 1..86400".into()); }
    if argv[0]=="physical" {
        cpus=Some(topo::cores().iter().map(|c|c.cpus[0]).collect());
    }
    let ram = load == "fftram";
    let zen = zen::Zen::parse(load);
    if (ram || zen.is_some()) && argv[0]=="physical" {return Err("physical requires a standard load".into())}
    let load = if ram || zen.is_some() { Load::Sse } else { Load::parse(load).ok_or("--load must be sse, avx2, avx512, power, co, hop, fftram, int, fp, cache, mem, transient or mixed")? };
    Ok(Args { per_core, load, seconds, cycles, transitions, cpus, co, kernel: 0, hop: false, ram, zen })
}

/// A wrong chunk: time, CPU, seed, expected, actual.
type Wrong = (f64, usize, u64, u64, u64);

/// What the workers report; the main thread prints it.
#[derive(Default)]
struct Shared {
    chunks: AtomicU64, errors: AtomicU64, wrong: Mutex<Vec<Wrong>>,
    /// --load co: the idle pause (ms) before the latest wake burst on each CPU, so a wrong wake chunk is reported
    /// with the wait that preceded it. Absent outside the wake phase.
    idle_ms: Mutex<std::collections::HashMap<usize, u64>>,
}

/// What a worker repeats: a load of work.rs, the FFT of 2^log points that does not fit in L3, or a ZenSMU
/// workload with its buffer size in words.
#[derive(Clone, Copy)]
enum Work { Load(Load), Ram(u32), Zen(zen::Zen, usize) }

impl Work {
    fn name(self) -> &'static str { match self { Work::Load(l) => l.name(), Work::Ram(_) => "fftram", Work::Zen(z, _) => z.name() } }
    /// The chunk function with its buffers, for one thread.
    fn chunks(self) -> Box<dyn FnMut(u64) -> u64> {
        match self {
            Work::Load(l) => { let mut buf = vec![0u64; work::BUF_WORDS]; Box::new(move |seed| work::chunk(l, seed, &mut buf)) }
            Work::Ram(log) => { let mut s = cowork::Scratch::new(); Box::new(move |seed| cowork::ram_chunk(log, seed, &mut s)) }
            Work::Zen(z, words) => { let mut buf = vec![0u64; words]; Box::new(move |seed| zen::chunk(z, seed, &mut buf)) }
        }
    }
}

/// FFT length (log2) at which `sharers` threads together take at least 1.5 times an L3 of `l3` bytes.
/// 2^17 points (5 MiB) are more than any L2; 2^23 (320 MiB) bound the memory and the time of one chunk.
fn ram_log(l3: u64, sharers: u64) -> u32 {
    (17..23).find(|&log| (cowork::RAM_POINT_BYTES << log) * sharers >= l3 + l3 / 2).unwrap_or(23)
}

/// The largest L3 in bytes; 0 when sysfs has none.
fn l3_bytes(cores: &[topo::Core]) -> u64 {
    cores.iter().filter_map(|c| {
        let size = std::fs::read_to_string(format!("/sys/devices/system/cpu/cpu{}/cache/index3/size", c.cpus[0])).ok()?;
        size.trim().strip_suffix('K')?.parse::<u64>().ok()
    }).max().unwrap_or(0) * 1024
}

fn available_bytes() -> Option<u64> {
    let info = std::fs::read_to_string("/proc/meminfo").ok()?;
    let line = info.lines().find(|l| l.starts_with("MemAvailable:"))?;
    Some(line.split_whitespace().nth(1)?.parse::<u64>().ok()? * 1024)
}

/// Runs chunks pinned to `cpu` until `until`, the stop flag or the first wrong chunk. Pauses after each chunk
/// from `pause_from` on (transitions). Returns the chunks done, or why the CPU could not be used.
fn worker(cpu: usize, load: Work, refs: &[u64], until: Instant, pause_from: Option<Instant>, t0: Instant, sh: &Shared) -> Result<u64, String> {
    topo::pin(cpu)?;
    let mut chunk = load.chunks();
    let mut n = 0u64;
    while !STOP.load(Ordering::Relaxed) && Instant::now() < until {
        let seed = n % NSEEDS;
        let got = chunk(seed);
        // Test builds only: the 4th chunk on the highest-numbered CPU comes out wrong.
        #[cfg(feature = "fault-inject")]
        let got = if n == 3 && cpu + 1 == topo::cores().iter().flat_map(|c| c.cpus.iter()).count() { got ^ 1 } else { got };
        n += 1;
        sh.chunks.fetch_add(1, Ordering::Relaxed);
        if got != refs[seed as usize] {
            sh.errors.fetch_add(1, Ordering::Relaxed);
            sh.wrong.lock().unwrap().push((secs(t0), cpu, seed, refs[seed as usize], got));
            break;
        }
        if pause_from.is_some_and(|p| Instant::now() >= p) {
            std::thread::sleep(Duration::from_millis(PAUSES_MS[(n % PAUSES_MS.len() as u64) as usize]));
        }
    }
    Ok(n)
}

/// All seeds on one CPU.
fn reference_on(cpu: usize, load: Work) -> Result<Vec<u64>, String> {
    topo::pin(cpu)?;
    Ok((0..NSEEDS).map(load.chunks()).collect())
}

/// The reference hashes, from two CPUs at once (a third on disagreement). A CPU outvoted on a seed is
/// returned with it as wrong. Err when no two agree.
fn reference(load: Work, candidates: &[usize]) -> Result<(Vec<u64>, Vec<Wrong>), String> {
    reference_by(candidates, move |c| reference_on(c, load))
}

/// `reference` for any work: `on(cpu)` computes every reference hash pinned to that CPU.
fn reference_by<F>(candidates: &[usize], on: F) -> Result<(Vec<u64>, Vec<Wrong>), String>
where F: Fn(usize) -> Result<Vec<u64>, String> + Copy + Send + 'static {
    let mut picks: Vec<usize> = Vec::new();
    for &c in [candidates.first(), candidates.last()].into_iter().flatten().chain(candidates.iter()) {
        if !picks.contains(&c) { picks.push(c); }
    }
    let run = |cpus: &[usize]| -> Result<Vec<Vec<u64>>, String> {
        let hs: Vec<_> = cpus.iter().map(|&c| std::thread::spawn(move || on(c))).collect();
        hs.into_iter().map(|h| h.join().map_err(|_| "reference thread panicked".to_string())?).collect()
    };
    let first: Vec<usize> = picks.iter().take(2).copied().collect();
    let mut res = run(&first)?;
    let mut used = first.clone();
    if res.len() == 2 && res[0] != res[1] {
        let Some(&third) = picks.get(2) else { return Err(format!("the reference runs on CPU {} and {} disagree", used[0], used[1])) };
        res.extend(run(&[third])?);
        used.push(third);
    }
    let mut refs = Vec::new();
    let mut wrong = Vec::new();
    for s in 0..res[0].len() {
        let vals: Vec<u64> = res.iter().map(|r| r[s]).collect();
        let Some(&v) = vals.iter().find(|&&v| vals.iter().filter(|&&w| w == v).count() * 2 > vals.len()) else {
            return Err(format!("the reference runs on CPU {used:?} disagree"));
        };
        for (i, &w) in vals.iter().enumerate() { if w != v { wrong.push((0.0, used[i], s as u64, v, w)); } }
        refs.push(v);
    }
    Ok((refs, wrong))
}

/// Prints what the workers reported; `failed` collects the CPUs of every wrong chunk.
struct Printer { lines: u32, last_progress: f64, failed: Vec<usize> }

impl Printer {
    fn drain(&mut self, sh: &Shared) {
        for (t, cpu, seed, exp, act) in sh.wrong.lock().unwrap().drain(..) {
            if !self.failed.contains(&cpu) { self.failed.push(cpu); }
            if self.lines < MAX_ERROR_LINES {
                self.lines += 1;
                // `seed` is the reference index: kernel * NSEEDS + data seed (one kernel outside --load co).
                let mut v = json!({"ev": "error", "t": t, "cpu": cpu, "seed": seed, "kernel_index": seed / NSEEDS, "data_seed": seed % NSEEDS,
                                   "expected": format!("0x{exp:016x}"), "actual": format!("0x{act:016x}")});
                if let Some(ms) = sh.idle_ms.lock().unwrap().get(&cpu) { v["idle_ms"] = json!(ms); }
                emit(&v);
            }
        }
    }
    fn progress(&mut self, sh: &Shared, t0: Instant, cpu: Option<usize>) {
        let t = secs(t0);
        if t - self.last_progress < 1.0 { return; }
        self.last_progress = t;
        let mut v = json!({"ev": "progress", "t": t, "chunks": sh.chunks.load(Ordering::Relaxed), "errors": sh.errors.load(Ordering::Relaxed)});
        if let Some(c) = cpu { v["cpu"] = json!(c); }
        emit(&v);
    }
}

fn worker_issue(cpu: usize, result: std::thread::Result<Result<u64, String>>) -> Option<String> {
    let reason = match result {
        Ok(Ok(0)) => "no chunks completed".into(),
        Ok(Ok(_)) => return None,
        Ok(Err(error)) => error,
        Err(_) => "worker panicked".into(),
    };
    Some(format!("CPU {cpu}: {reason}"))
}

/// Prints the `end` line and returns the exit code that goes with its status.
fn end(status: &str, t: f64, chunks: u64, errors: u64, failed: &[usize], msg: &str) -> i32 {
    emit(&json!({"ev": "end", "status": status, "t": t, "chunks": chunks, "errors": errors, "failed": failed, "msg": msg}));
    match status { "pass" => 0, "fail" => 1, "init_failed" => 3, _ => 4 }
}

/// Ends a run: a wrong result counts before a stop, a stop before a test that could not finish.
fn finish(sh: &Shared, p: Printer, t0: Instant, incomplete: Option<String>) -> i32 {
    let (errors, chunks, t) = (sh.errors.load(Ordering::Relaxed), sh.chunks.load(Ordering::Relaxed), secs(t0));
    let mut failed = p.failed;
    failed.sort_unstable();
    if errors > 0 { end("fail", t, chunks, errors, &failed, "wrong results") }
    else if STOP.load(Ordering::SeqCst) { end("stopped", t, chunks, 0, &[], "stopped") }
    else if let Some(issue) = incomplete { end("init_failed", t, chunks, 0, &[], &issue) }
    else { end("pass", t, chunks, 0, &[], "") }
}

/// The cores of a per-core test, by their first CPU: the ones asked for, or all.
fn tested_cores(asked: Option<&[usize]>, firsts: &[usize]) -> Result<Vec<usize>, String> {
    let Some(l) = asked else { return Ok(firsts.to_vec()) };
    match l.iter().find(|c| !firsts.contains(c)) {
        Some(bad) => Err(format!("CPU {bad} is not the first online CPU of a core")),
        None => Ok(l.to_vec()),
    }
}

fn run(a: &Args) -> i32 {
    if a.co { return co::run(a); }
    if a.hop { return hop::run(a); }
    if !a.load.supported() { return end("init_failed", 0.0, 0, 0, &[], &format!("this CPU has no {}", a.load.name())); }
    if a.zen.is_some_and(|z| !z.supported()) { return end("init_failed", 0.0, 0, 0, &[], "this CPU has no AVX2 / FMA"); }
    let cores = topo::cores();
    let online: Vec<usize> = cores.iter().flat_map(|c| c.cpus.iter().copied()).collect();
    let firsts: Vec<usize> = cores.iter().map(|c| c.cpus[0]).collect();
    let tested: Vec<usize> = if a.per_core {
        match tested_cores(a.cpus.as_deref(), &firsts) {
            Ok(l) => l,
            Err(e) => return end("init_failed", 0.0, 0, 0, &[], &e),
        }
    } else if let Some(requested)=&a.cpus {
        if *requested!=firsts {return end("init_failed",0.0,0,0,&[],"physical topology changed")}
        firsts.clone()
    } else { let mut o = online.clone(); o.sort_unstable(); o };
    if tested.is_empty() { return end("init_failed", 0.0, 0, 0, &[], "no online CPU"); }

    let load = if a.ram {
        let sharers = if a.per_core { 1 } else { cores.iter().map(|c| cores.iter().filter(|d| d.l3 == c.l3).map(|d| d.cpus.len()).sum()).max().unwrap_or(1) };
        Work::Ram(ram_log(l3_bytes(&cores), sharers as u64))
    } else if let Some(z) = a.zen {
        Work::Zen(z, z.words(if a.per_core { 1 } else { tested.len() }))
    } else { Work::Load(a.load) };
    let per_thread = match load { Work::Load(_) => 0, Work::Ram(log) => cowork::RAM_POINT_BYTES << log, Work::Zen(_, words) => words as u64 * 8 };
    // The references are computed on two CPUs at once.
    let need = per_thread * if a.per_core { 2 } else { tested.len().max(2) as u64 };
    if available_bytes().is_some_and(|free| need > free / 2) {
        return end("init_failed", 0.0, 0, 0, &[], &format!("not enough free memory: {} MiB needed", need >> 20));
    }

    // Reference CPUs: the tested ones first, the others as tie-breakers.
    let mut cand = tested.clone();
    cand.extend(firsts.iter().filter(|c| !tested.contains(c)));
    let (refs, outvoted) = match reference(load, &cand) {
        Ok(r) => r,
        Err(e) => return end("fail", 0.0, 0, 1, &[], &e),
    };
    let t0 = Instant::now();
    emit(&json!({"ev": "start", "mode": if a.per_core { "percore" } else { "allcore" }, "load": load.name(),
                 "seconds": a.seconds, "cycles": a.cycles, "transitions": a.transitions, "cpus": tested}));
    let sh = Arc::new(Shared::default());
    sh.errors.fetch_add(outvoted.len() as u64, Ordering::Relaxed);
    sh.wrong.lock().unwrap().extend(outvoted);
    let mut p = Printer { lines: 0, last_progress: -1.0, failed: Vec::new() };
    p.drain(&sh);
    let refs = Arc::new(refs);
    let span = Duration::from_secs(a.seconds);
    let pause_at = |start: Instant| a.transitions.then(|| start + span * 2 / 3);

    let mut incomplete = None;
    if a.per_core {
        'outer: for cycle in 0..a.cycles {
            for &cpu in &tested {
                if STOP.load(Ordering::SeqCst) { break 'outer; }
                if p.failed.contains(&cpu) { continue; }
                emit(&json!({"ev": "core", "t": secs(t0), "cpu": cpu, "cycle": cycle}));
                let errs_before = sh.errors.load(Ordering::Relaxed);
                let chunks_before = sh.chunks.load(Ordering::Relaxed);
                let start = Instant::now();
                let (sh2, refs2, load, pf) = (sh.clone(), refs.clone(), load, pause_at(start));
                let h = std::thread::spawn(move || worker(cpu, load, &refs2, start + span, pf, t0, &sh2));
                while !h.is_finished() {
                    std::thread::sleep(Duration::from_millis(100));
                    p.drain(&sh);
                    p.progress(&sh, t0, Some(cpu));
                }
                let issue = worker_issue(cpu, h.join());
                p.drain(&sh);
                let errs = sh.errors.load(Ordering::Relaxed) - errs_before;
                let mut v = json!({"ev": "core_end", "t": secs(t0), "cpu": cpu, "chunks": sh.chunks.load(Ordering::Relaxed) - chunks_before, "errors": errs});
                if let Some(issue) = issue {
                    v["skipped"] = json!(issue);
                    incomplete.get_or_insert(issue);
                }
                emit(&v);
            }
        }
    } else {
        let start = Instant::now();
        let hs: Vec<_> = tested.iter().map(|&cpu| {
            let (sh2, refs2, load, pf) = (sh.clone(), refs.clone(), load, pause_at(start));
            (cpu, std::thread::spawn(move || worker(cpu, load, &refs2, start + span, pf, t0, &sh2)))
        }).collect();
        while hs.iter().any(|(_, h)| !h.is_finished()) {
            std::thread::sleep(Duration::from_millis(100));
            p.drain(&sh);
            p.progress(&sh, t0, None);
        }
        for (cpu, h) in hs {
            if let Some(issue) = worker_issue(cpu, h.join()) {
                eprintln!("centurion-cpustress: {issue}");
                incomplete.get_or_insert(issue);
            }
        }
        p.drain(&sh);
    }
    finish(&sh, p, t0, incomplete)
}

fn info() -> i32 {
    let cores: Vec<Value> = topo::cores().iter().map(|c| json!({"cpus": c.cpus, "l3": c.l3})).collect();
    let mut out = json!({"cores": cores, "loads": {"sse": Load::Sse.supported(), "avx2": Load::Avx2.supported(), "avx512": Load::Avx512.supported(), "power": Load::Power.supported(), "co": true, "hop": true, "fftram": true}, "co_wide": cowork::wide_isa()});
    for z in zen::ALL { out["loads"][z.name()] = json!(z.supported()); }
    emit(&out);
    0
}

// A bounded unprivileged memory check. Pattern depends on the word address
// and pass, with a complementary pass to exercise both bit polarities.
// Compare each controller separately so errors cannot be hidden by counter resets.
fn edac_counts() -> std::collections::BTreeMap<std::path::PathBuf,u64> {
    let mut counts=std::collections::BTreeMap::new();
    for entry in std::fs::read_dir("/sys/devices/system/edac/mc").into_iter().flatten().flatten() {
        if !entry.file_name().to_string_lossy().starts_with("mc") {continue}
        for file in ["ce_count","ue_count"] {
            let path=entry.path().join(file);
            if let Some(n)=std::fs::read_to_string(&path).ok().and_then(|v|v.trim().parse().ok()) {
                counts.insert(path,n);
            }
        }
    }
    counts
}

fn dram_word(pass:u64,index:usize)->u64 {
    let i=index as u64;
    let word=match (pass/2)%4 {
        0=>i.wrapping_mul(0x9e37_79b9_7f4a_7c15) ^ (pass/8),
        1=>0xaaaa_aaaa_aaaa_aaaau64.rotate_left((i&1) as u32),
        2=>1u64.rotate_left((i.wrapping_add(pass/8)&63) as u32),
        _=> {
            let mix=(i^(pass/8)).wrapping_mul(0xd6e8_feb8_6659_fd93);
            (mix^(mix>>32)).wrapping_mul(0x94d0_49bb_1331_11eb)
        }
    };
    if pass&1==0 {word} else {!word}
}

// CLFLUSH invalidates the line through the coherent cache hierarchy.
// Check CPUID and the line width before using the instruction in a VM.
#[cfg(target_arch="x86_64")]
fn flush_lines(chunk:&[u64])->bool {
    use std::arch::x86_64::{__cpuid,_mm_clflush,_mm_mfence};
    #[allow(unused_unsafe)]
    let info=unsafe {__cpuid(1)};
    if info.edx & (1<<19)==0 || ((info.ebx>>8)&255)!=8 {return false}
    // Every pointer comes from a nonempty, live subslice. Include the trailing
    // line even if the allocator did not align the first word to 64 bytes.
    unsafe {
        _mm_mfence();
        for line in chunk.chunks(8) {_mm_clflush(line.as_ptr().cast());}
        if let Some(last)=chunk.last() {_mm_clflush((last as *const u64).cast());}
        _mm_mfence();
    }
    true
}
#[cfg(not(target_arch="x86_64"))]
fn flush_lines(_: &[u64])->bool {false}

// Flush and single-worker phases do not follow the pattern order. Within the first
// eight sweeps every pattern's inverse is read after a flush, and the next eight flush
// the patterns themselves. Single-worker sweeps cover patterns 0, 1, 2 and 3 in turn.
fn flush_phase(pass:u64)->bool {(pass+pass/8)%2==1}
fn single_worker(pass:u64)->bool {(pass/2)%4==(pass/8)%4}

fn dram_phase(data:&mut [u64], workers:usize, pass:u64, verify:bool)->Result<(),String> {
    let stride=data.len().div_ceil(workers);
    std::thread::scope(|scope| {
        let mut handles=Vec::new();
        for (block,chunk) in data.chunks_mut(stride).enumerate() {
            handles.push(std::thread::Builder::new().spawn_scoped(scope,move || -> Result<(),String> {
                let base=block*stride;
                if verify {
                    for (i,x) in chunk.iter().enumerate().rev() {
                        let got=std::hint::black_box(*x);
                        let wanted=dram_word(pass,base+i);
                        if got!=wanted {
                            let retry=unsafe {std::ptr::read_volatile(x)};
                            let offset=(base+i)*8;
                            let mask=got^wanted;
                            return Err(format!("Hardware Error: data pass={pass} worker={block} offset={offset} xor={mask:#x} repeat={} workers={workers}",retry==got));
                        }
                    }
                } else {
                    for (i,x) in chunk.iter_mut().enumerate() {*x=dram_word(pass,base+i)}
                    if flush_phase(pass) {flush_lines(chunk);}
                }
                Ok(())
            }).map_err(|e|e.to_string())?);
        }
        for handle in handles {handle.join().map_err(|_|"DRAM worker failed")??;}
        Ok(())
    })
}

fn dram(args: &[String]) -> Result<(), String> {
    if args.len() != 2 { return Err("dram <MiB> <seconds>".into()); }
    let mib = args[0].parse::<usize>().map_err(|_| "invalid MiB")?;
    let seconds = args[1].parse::<u64>().map_err(|_| "invalid duration")?;
    let info = std::fs::read_to_string("/proc/meminfo").map_err(|e| e.to_string())?;
    let available = info.lines().find_map(|s| s.strip_prefix("MemAvailable:")?.split_whitespace().next()?.parse::<usize>().ok())
        .ok_or("MemAvailable missing")?;
    if !(1..=8192).contains(&mib) || mib > available / 2048 || !(1..=86400).contains(&seconds) {
        return Err("outside DRAM memory or time budget".into());
    }
    let before=edac_counts();
    if before.is_empty() {eprintln!("EDAC counters unavailable; checking data patterns only");}
    let words = mib * 131072;
    let mut data = Vec::<u64>::new();
    data.try_reserve_exact(words).map_err(|e| e.to_string())?;
    data.resize(words, 0);
    let workers=std::thread::available_parallelism().map_or(1,|n|n.get()).min(8).min(mib);
    println!("DRAM cache flush: {}",flush_lines(&data[..1]));
    let start=Instant::now();
    let mut pass=0;
    loop {
        // Separate phases ensure the entire working set is filled before verification.
        // Alternate low- and high-concurrency memory traffic.
        let width=if single_worker(pass) {1} else {workers};
        dram_phase(&mut data,width,pass,false)?;
        dram_phase(&mut data,width,pass,true)?;
        pass+=1;
        {
            let now=edac_counts();
            for (path,old) in &before {
                match now.get(path) {
                    Some(n) if n>old=>return Err(format!("Hardware Error: EDAC pass={pass} workers={width} {} increased by {}",path.display(),n-old)),
                    Some(n) if n==old=>{},
                    _=>return Err("EDAC counter disappeared or reset; incomplete test".into()),
                }
            }
            if pass>=8 && pass%2==0 && start.elapsed().as_secs()>=seconds {break}
        }
    }
    println!("Status: PASS ({pass} sweeps, {workers} workers)");
    Ok(())
}

fn main() {
    // The GUI that started the test died: stop loading the CPU (the same way as its Cancel).
    unsafe { libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM); }
    let argv: Vec<String> = std::env::args().skip(1).collect();
    if argv.first().map(String::as_str) == Some("dram") {
        if let Err(e) = dram(&argv[1..]) { eprintln!("{e}"); std::process::exit(1); }
        return;
    }
    if argv.first().map(String::as_str) == Some("info") { std::process::exit(info()); }
    match parse(&argv) {
        Ok(a) => {
            // SAFETY: the handler only stores to an atomic.
            unsafe {
                libc::signal(libc::SIGTERM, on_stop as *const () as libc::sighandler_t);
                libc::signal(libc::SIGINT, on_stop as *const () as libc::sighandler_t);
            }
            std::process::exit(run(&a))
        }
        Err(e) => std::process::exit(end("init_failed", 0.0, 0, 0, &[], &e)),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn v(s: &str) -> Vec<String> { s.split_whitespace().map(str::to_owned).collect() }

    #[test]
    fn worker_coverage_requires_a_completed_chunk() {
        assert!(worker_issue(0, Ok(Ok(0))).is_some());
        assert!(worker_issue(0, Ok(Err("affinity failed".into()))).is_some());
        assert!(worker_issue(0, Err(Box::new("worker panic"))).is_some());
        assert!(worker_issue(0, Ok(Ok(1))).is_none());
    }

    #[test]
    fn pattern_pairs_are_complements() {
        for pass in (0..16).step_by(2) {
            for i in [0,63,64,131071] {
                assert_eq!(dram_word(pass,i),!dram_word(pass+1,i));
            }
        }
    }

    #[test]
    fn ram_fft_is_larger_than_the_cache_it_shares() {
        let mib = 1u64 << 20;
        assert_eq!(ram_log(96 * mib, 1), 22);   // 160 MiB on one X3D core
        assert_eq!(ram_log(96 * mib, 16), 18);  // the same from 16 threads together
        assert_eq!(ram_log(32 * mib, 1), 21);
        assert_eq!(ram_log(0, 1), 17);
        assert_eq!(ram_log(1024 * mib, 1), 23);
    }

    #[test]
    fn arguments() {
        assert_eq!(parse(&v("percore --load sse --seconds 60 --cycles 2 --transitions --cpus 0,2")).unwrap(),
                   Args { per_core: true, load: Load::Sse, seconds: 60, cycles: 2, transitions: true, cpus: Some(vec![0, 2]), co: false, kernel: 0, hop: false, ram: false, zen: None });
        assert_eq!(parse(&v("allcore --seconds 5 --load avx2")).unwrap(),
                   Args { per_core: false, load: Load::Avx2, seconds: 5, cycles: 1, transitions: false, cpus: None, co: false, kernel: 0, hop: false, ram: false, zen: None });
        assert!(parse(&v("allcore --load sse --seconds 5 --cpus 1")).is_err());  // per-core only
        assert!(parse(&v("percore --load avx --seconds 5")).is_err());
        assert!(parse(&v("percore --load sse --seconds 0")).is_err());
        assert!(parse(&v("percore --load sse")).is_err());
        assert!(parse(&v("percore --load sse --seconds 5 --cycles 0")).is_err());
        assert!(parse(&v("burn")).is_err());
        assert!(parse(&v("allcore --load sse --seconds 5 --cycles 2")).is_err());  // per-core only, as before
        // --load co: full or short cycles, any mode, a starting kernel.
        assert_eq!(parse(&v("allcore --load co --cycles 3 --kernel 2")).unwrap(),
                   Args { per_core: false, load: Load::Sse, seconds: 60, cycles: 3, transitions: false, cpus: None, co: true, kernel: 2, hop: false, ram: false, zen: None });
        assert_eq!(parse(&v("percore --load co --cpus 4")).unwrap(),
                   Args { per_core: true, load: Load::Sse, seconds: 60, cycles: 1, transitions: false, cpus: Some(vec![4]), co: true, kernel: 0, hop: false, ram: false, zen: None });
        assert_eq!(parse(&v("percore --load co --seconds 24 --kernel 2")).unwrap().seconds, 24);
        assert_eq!(parse(&v("percore --load co --seconds 60")).unwrap().seconds, 60);
        assert!(parse(&v("percore --load co --seconds 12")).is_err());
        assert!(parse(&v("percore --load co --seconds 120")).is_err());
        assert!(parse(&v("percore --load co --transitions")).is_err());
        assert!(parse(&v("percore --load co --kernel 3")).is_err());
        assert!(parse(&v("percore --load sse --seconds 5 --kernel 1")).is_err());
        // --load hop: per-core, --seconds and --cpus only.
        assert_eq!(parse(&v("percore --load hop --seconds 300 --cpus 0,2")).unwrap(),
                   Args { per_core: true, load: Load::Sse, seconds: 300, cycles: 1, transitions: false, cpus: Some(vec![0, 2]), co: false, kernel: 0, hop: true, ram: false, zen: None });
        assert!(parse(&v("allcore --load hop --seconds 5")).is_err());
        assert!(parse(&v("percore --load fftram --seconds 5 --cycles 2 --cpus 0")).unwrap().ram);
        assert!(!parse(&v("allcore --load sse --seconds 5")).unwrap().ram);
        assert!(parse(&v("physical --load fftram --seconds 5")).is_err());
        let z = parse(&v("percore --load transient --seconds 5 --cycles 2 --transitions --cpus 0")).unwrap();
        assert!(z.zen == Some(zen::Zen::Transient) && z.transitions && z.cycles == 2 && !z.ram);
        assert!(parse(&v("physical --load mixed --seconds 5")).is_err());
        assert!(parse(&v("percore --load hop")).is_err());
        assert!(parse(&v("percore --load hop --seconds 5 --transitions")).is_err());
        assert!(parse(&v("percore --load hop --seconds 5 --kernel 1")).is_err());
        assert!(parse(&v("percore --load hop --seconds 5 --cycles 2")).is_err());
    }

    #[test]
    fn reference_agrees_across_cpus() {
        let cpus: Vec<usize> = topo::cores().iter().map(|c| c.cpus[0]).collect();
        let (refs, wrong) = reference(Work::Load(Load::Sse), &cpus).unwrap();
        assert_eq!(refs.len(), NSEEDS as usize);
        assert!(wrong.is_empty());
    }
}

// Review ada3751 (item 45, DRAM test): cache flush helper and pattern coverage.
#[cfg(test)]
mod review_ada3751 {
    use super::*;

    #[test]
    fn flush_accepts_unaligned_and_partial_slices() {
        let data: Vec<u64> = (0..1031).collect();
        let supported = flush_lines(&data[..1]);
        // Every start offset inside a cache line and every short tail, including one word.
        for start in 0..9 {
            for len in [1usize, 2, 7, 8, 9, 15, 16, 17, 1000] {
                assert_eq!(flush_lines(&data[start..start + len]), supported, "start {start} len {len}");
            }
        }
        assert_eq!(data.iter().copied().sum::<u64>(), (0..1031u64).sum::<u64>(), "flush must not change data");
        // Parallel callers on disjoint chunks.
        std::thread::scope(|s| {
            for chunk in data.chunks(100) { s.spawn(move || assert_eq!(flush_lines(chunk), supported)); }
        });
        #[cfg(target_arch = "x86_64")]
        {
            #[allow(unused_unsafe)]
            let info = unsafe { std::arch::x86_64::__cpuid(1) };
            let expect = info.edx & (1 << 19) != 0 && (info.ebx >> 8) & 255 == 8;
            assert_eq!(supported, expect, "support must follow CPUID, never assumed");
        }
    }

    #[test]
    fn four_patterns_and_inverses() {
        for idx in [0usize, 1, 63, 64, 4095] {
            for base in [0u64, 8, 16] {
                for p in 0..4u64 {
                    let pass = base + 2 * p;
                    assert_eq!(dram_word(pass, idx), !dram_word(pass + 1, idx), "pass {pass} word {idx}");
                }
            }
        }
        // The four patterns differ from each other for the same word.
        let w: Vec<u64> = (0..4).map(|p| dram_word(2 * p, 5)).collect();
        for i in 0..4 { for j in i + 1..4 { assert_ne!(w[i], w[j]); } }
    }

    #[test]
    fn every_pattern_is_verified_after_a_cache_flush() {
        // Each of the four patterns (pass / 2 % 4) and its inverse (odd pass) gets a flushed
        // verification within the first 16 passes; the shortest run (8 passes) covers every pattern.
        let mut flushed = [[false; 2]; 4];
        for pass in 0..16u64 {
            if flush_phase(pass) { flushed[((pass / 2) % 4) as usize][(pass % 2) as usize] = true; }
        }
        assert_eq!(flushed, [[true; 2]; 4], "pattern/inverse without a flushed read");
        let early: Vec<u64> = (0..8u64).filter(|&p| flush_phase(p)).map(|p| (p / 2) % 4).collect();
        assert_eq!(early, [0, 1, 2, 3]);
        // Single-worker sweeps are not tied to one pattern.
        let mut single = [false; 4];
        for pass in 0..32u64 { if single_worker(pass) { single[((pass / 2) % 4) as usize] = true; } }
        assert_eq!(single, [true; 4]);
        assert!((0..32u64).filter(|&p| single_worker(p)).count() <= 8, "most sweeps stay parallel");
    }
}
