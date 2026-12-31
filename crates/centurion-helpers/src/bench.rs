//! Short benchmarks for centurion-calibrate. Every figure comes from a workload that
//! is gone afterwards: the heap probe is a child process (its memory - THP
//! bloat included - is returned when it exits), the I/O files are unlinked
//! O_TMPFILEs, and the caller drops caches + compacts between runs. Nothing
//! depends on how much memory the rest of the system happens to use.

use crate::calib::{Metric, Sample};
use serde_json::{json, Value};
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::os::unix::io::AsRawFd;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

const MIB: usize = 1 << 20;

pub fn p99(v: &mut [f64]) -> Option<f64> {
    if v.is_empty() { return None; }
    v.sort_by(|a, b| a.total_cmp(b));
    // Nearest-rank p99 is the ceil(0.99*n)-th observation (1-based).
    // floor(0.99*n) selected the maximum for n=100, over-reporting tail latency.
    Some(v[((v.len() as f64 * 0.99).ceil() as usize).saturating_sub(1).min(v.len() - 1)])
}

// A validity floor, not a confidence interval for p99: five worst observations
// must not stand for a whole tiny or strongly serially dependent window.
const MIN_TAIL_RAW: usize = 20;
const MIN_TAIL_EFFECTIVE: f64 = 10.0;
const MIN_WINDOW_RAW: usize = 5;
const MIN_WINDOW_EFFECTIVE: f64 = 2.0;

/// Conservative short-lag effective count estimate, on the original time order.
/// Positive autocorrelation reduces evidence; negative correlation never adds it.
/// The bounded lag horizon is a screening heuristic, not proof of independence.
fn effective_samples(v: &[f64]) -> f64 {
    if v.len() < MIN_WINDOW_RAW || v.iter().any(|x| !x.is_finite() || *x < 0.0) { return 0.0; }
    let n = v.len() as f64;
    let mean = v.iter().sum::<f64>() / n;
    let var = v.iter().map(|x| (x - mean).powi(2)).sum::<f64>();
    if !var.is_finite() { return 0.0; }
    if var == 0.0 { return 1.0; } // no information about independence in a constant series
    let mut inflation = 1.0;
    for lag in 1..=(v.len() / 4).min(64) {
        let cov = v[..v.len() - lag].iter().zip(&v[lag..])
            .map(|(a, b)| (a - mean) * (b - mean)).sum::<f64>();
        inflation += 2.0 * (cov / var).max(0.0);
    }
    n / inflation
}

/// Preserve window boundaries when assessing evidence. Counts are estimates
/// within each separate burst, not independent replicates for a confidence test.
#[derive(Default)]
struct TailPool { samples: Vec<f64>, effective: f64, weak: bool }
impl TailPool {
    fn push(&mut self, part: Vec<f64>) -> f64 {
        let effective = effective_samples(&part);
        self.weak |= effective < MIN_WINDOW_EFFECTIVE;
        self.effective += effective;
        self.samples.extend(part);
        effective
    }
    fn supported(&self) -> bool {
        !self.weak && self.samples.len() >= MIN_TAIL_RAW && self.effective >= MIN_TAIL_EFFECTIVE
    }
    fn tail(mut self) -> Option<f64> {
        if !self.supported() { return None; }
        tail_mean(&mut self.samples)
    }
    fn stats(mut self) -> Option<(f64, Option<f64>)> {
        let supported = self.supported();
        // Preserve the median even when its tail is not supported.
        let (median, tail) = median_and_tail(&mut self.samples)?;
        Some((median, supported.then_some(tail)))
    }
}

/// Latency tail: the mean of the worst 1 % of a supported window, at least 5.
/// Keep the established statistic for accepted samples; missing evidence is not zero.
pub fn tail(v: &mut [f64]) -> Option<f64> {
    if v.len() < MIN_TAIL_RAW || effective_samples(v) < MIN_TAIL_EFFECTIVE { return None; }
    tail_mean(v)
}

/// The existing expected-shortfall estimator, after evidence has been checked.
fn tail_mean(v: &mut [f64]) -> Option<f64> {
    if v.is_empty() { return None; }
    v.sort_by(|a, b| b.total_cmp(a));
    let k = ((v.len() as f64 * 0.01).ceil() as usize).max(5).min(v.len());
    Some(v[..k].iter().sum::<f64>() / k as f64)
}

/// tail_mean leaves the samples in descending order, so the midpoint needs no second sort.
fn median_and_tail(samples: &mut [f64]) -> Option<(f64, f64)> {
    if samples.iter().any(|x| !x.is_finite() || *x < 0.0) { return None; }
    let worst = tail_mean(samples)?;
    let mid = samples.len() / 2;
    let median = if samples.len() % 2 == 0 {
        (samples[mid] + samples[mid - 1]) / 2.0
    } else {
        samples[mid]
    };
    Some((median, worst))
}

fn anon(len: usize) -> Option<&'static mut [u8]> {
    let p = unsafe { libc::mmap(std::ptr::null_mut(), len, libc::PROT_READ | libc::PROT_WRITE,
                                libc::MAP_PRIVATE | libc::MAP_ANONYMOUS, -1, 0) };
    (p != libc::MAP_FAILED).then(|| unsafe { std::slice::from_raw_parts_mut(p as *mut u8, len) })
}
fn unmap(s: &mut [u8]) { unsafe { libc::munmap(s.as_mut_ptr() as *mut libc::c_void, s.len()); } }

/// Timer wake-up overshoot upper-tail mean (µs) of a 500 µs sleep loop while another
/// thread churns anonymous memory (faults, THP allocation, reclaim paths).
/// The sleeper is a fresh thread in each of 3 sub-windows: where the scheduler
/// happens to place it (V-Cache or frequency CCD, SMT sibling of a busy core)
/// is averaged over instead of deciding the whole run.
pub fn wake_p99_us(dur: Duration) -> Option<f64> {
    let stop = Arc::new(AtomicBool::new(false));
    let s2 = stop.clone();
    let churn = std::thread::spawn(move || {
        while !s2.load(Ordering::Relaxed) {
            if let Some(m) = anon(64 * MIB) {
                for i in (0..m.len()).step_by(4096) { m[i] = 1; }
                unmap(m);
            }
        }
    });
    let adaptive = adaptive_probes_enabled() && dur >= Duration::from_millis(500);
    let window = if adaptive { dur / 4 } else { dur / 3 };
    let (lat, _) = windowed_samples(adaptive, |_| std::thread::spawn(move || {
        let mut v = Vec::with_capacity(1024);
        let t0 = Instant::now();
        while t0.elapsed() < window {
            let a = Instant::now();
            std::thread::sleep(Duration::from_micros(500));
            v.push((a.elapsed().as_nanos() as f64 / 1000.0 - 500.0).max(0.0));
        }
        v
    }).join().unwrap_or_default());
    stop.store(true, Ordering::Relaxed);
    let _ = churn.join();
    lat.tail()
}

/// The wake-up probe's windows: 3 fixed ones, or with adaptive probes up to 6 that stop once the
/// tails agree. Assess each window in time order before any sorting. Only the adaptive
/// stop reads a window's own tail, sorting its pooled slice in place without copying.
fn windowed_samples(adaptive: bool, mut window: impl FnMut(usize) -> Vec<f64>) -> (TailPool, usize) {
    let mut lat = TailPool { samples: Vec::with_capacity(4096), ..Default::default() };
    let mut windows = Vec::new();
    let max_windows = if adaptive { 6 } else { 3 };
    for i in 0..max_windows {
        let part = window(i);
        let count = part.len();
        let start = lat.samples.len();
        let effective = lat.push(part);
        if adaptive {
            windows.push(if count >= 100 && effective >= MIN_TAIL_EFFECTIVE {
                tail_mean(&mut lat.samples[start..]).unwrap_or(f64::NAN)
            } else { f64::NAN });
        }
        // At least four windows (the full established duration: windows are dur/4)
        // and 600 timer events are required before making any decision about a
        // p99 tail. The 95% t-interval on independent sub-window tails must be
        // within 12% of their mean; unstable tails extend the measurement, never shorten it.
        if adaptive && i >= 3 && count >= 100 && lat.samples.len() >= 600 && lat.supported() &&
            tail_ci_stable(&windows, 0.12) { break; }
    }
    let sorted = windows.iter().filter(|x| x.is_finite()).count();
    (lat, sorted)
}

/// Independent-window 95% t-interval (conservative df=2 critical value).
/// A large pooled sample without agreement across scheduler placements is
/// never enough to call a p99 measurement stable.
fn tail_ci_stable(w: &[f64], rel: f64) -> bool {
    if w.len() < 3 || w.iter().any(|x| !x.is_finite() || *x < 0.0) { return false; }
    let n = w.len() as f64;
    let mean = w.iter().sum::<f64>() / n;
    if mean <= 0.0 { return false; }
    let var = w.iter().map(|x| (x - mean).powi(2)).sum::<f64>() / (n - 1.0);
    // 4.303 is the 95% two-sided t critical value at df=2. Keeping that
    // critical value for extra windows errs toward longer measurements.
    4.303 * (var / n).sqrt() <= rel * mean
}

pub fn adaptive_probes_enabled() -> bool {
    matches!(std::env::var("CENTURION_ADAPTIVE_PROBES").as_deref(), Ok("1" | "true" | "yes"))
}

fn smaps_kb(field: &str) -> Option<f64> { smaps_of("self", field) }
fn smaps_of(pid: &str, field: &str) -> Option<f64> {
    std::fs::read_to_string(format!("/proc/{pid}/smaps_rollup")).ok()?.lines()
        .find_map(|l| l.strip_prefix(field)?.trim().trim_end_matches("kB").trim().parse().ok())
}

/// Anonymous mapping of `len` bytes starting on a 2 MiB boundary (so THP can back all of it).
fn anon_aligned(len: usize) -> Option<&'static mut [u8]> {
    const H: usize = 2 * MIB;
    let raw = anon(len + H)?;
    let p = raw.as_mut_ptr() as usize;
    let a = (p + H - 1) & !(H - 1);
    unsafe {
        if a > p { libc::munmap(p as *mut libc::c_void, a - p); }
        let end = p + len + H;
        if end > a + len { libc::munmap((a + len) as *mut libc::c_void, end - a - len); }
        Some(std::slice::from_raw_parts_mut(a as *mut u8, len))
    }
}

/// Dependent random loads over `m` (one per 4 KiB page, pages visited in one random cycle,
/// the line inside each page varied): ns per load. The chain defeats prefetch, so every
/// step pays DRAM latency plus the page walk a TLB miss costs; huge pages shrink the walk.
fn chase(m: &mut [u8], steps: usize, seed: u64) -> Option<f64> {
    let n = m.len() / 4096;
    if n < 64 { return None; }
    let line = |p: u32| (p as usize * 7) & 63;
    let start = link(m, (0..n as u32).collect(), seed, line);
    Some(walk(m, start, n, steps, line))
}

/// Links `pages` of `m` into one random cycle, touching nothing else; returns its first page. The next page's
/// number is in cache line `line(page)` of each page.
fn link(m: &mut [u8], mut pages: Vec<u32>, seed: u64, line: impl Fn(u32) -> usize) -> u32 {
    let n = pages.len();
    let mut x = seed | 1;
    let mut rnd = || { x ^= x << 13; x ^= x >> 7; x ^= x << 17; x };
    for i in (1..n).rev() { let j = (rnd() % i as u64) as usize; pages.swap(i, j); }  // Sattolo: one cycle
    let words = m.as_mut_ptr() as *mut u64;
    for i in 0..n { unsafe { *words.add(pages[i] as usize * 512 + line(pages[i]) * 8) = pages[(i + 1) % n] as u64; } }
    pages[0]
}

/// Follows a cycle of `n` pages made by `link` for `steps` loads, after a warm-up: ns per load.
fn walk(m: &[u8], start: u32, n: usize, steps: usize, line: impl Fn(u32) -> usize) -> f64 {
    let words = m.as_ptr() as *const u64;
    let next = |p: u32| unsafe { std::ptr::read_volatile(words.add(p as usize * 512 + line(p) * 8)) as u32 };
    let mut at = start;
    for _ in 0..n.min(steps / 4) { at = next(at); }  // warm-up
    let t = Instant::now();
    for _ in 0..steps { at = next(at); }
    std::hint::black_box(at);
    t.elapsed().as_nanos() as f64 / steps as f64
}

/// Faults `m` in, timing each 2 MiB: (p99 µs, total ms).
fn fault_in(m: &mut [u8]) -> (Option<f64>, f64) {
    let mut per = Vec::with_capacity(m.len() / (2 * MIB) + 1);
    let t0 = Instant::now();
    for chunk in (0..m.len()).step_by(2 * MIB) {
        let a = Instant::now();
        for i in (chunk..(chunk + 2 * MIB).min(m.len())).step_by(4096) { m[i] = 1; }
        per.push(a.elapsed().as_nanos() as f64 / 1000.0);
    }
    (tail(&mut per), t0.elapsed().as_secs_f64() * 1000.0)
}

/// Runs inside the disposable child (`centurion-calibrate __probe`): sparse heap footprint, dense
/// fault latency, memcpy bandwidth, and what THP does to TLB reach and fault cost for a plain
/// heap, a heap that opts in (MADV_HUGEPAGE) and shared memory (memfd). Prints one JSON line.
pub fn probe_main(heap_mib: usize) -> Value {
    let heap: usize = heap_mib.clamp(64, 1024) * MIB;
    let steps = heap / 1024;  // 512 MiB -> 512 k dependent loads per heap (~50 ms)
    let Some(h) = anon_aligned(heap) else { return json!({"error": "mmap failed"}) };
    // Sparse: one byte per 64 KiB - what a fragmented heap looks like. With THP
    // "always" every touched 2 MiB range may become a whole huge page.
    let base = smaps_kb("Rss:").unwrap_or(0.0);
    for i in (0..heap).step_by(64 * 1024) { h[i] = 1; }
    let sparse_rss = (smaps_kb("Rss:").unwrap_or(0.0) - base).max(0.0) / 1024.0;
    let thp_kb = smaps_kb("AnonHugePages:").unwrap_or(0.0);
    unmap(h);
    // Dense, plain: fault a fresh heap in, timing each 2 MiB.
    let Some(d) = anon_aligned(heap) else { return json!({"error": "mmap failed"}) };
    let (fault_p99, alloc_ms) = fault_in(d);
    // Huge-page coverage of the dense heap (THP success under fragmentation).
    let thp_pct = smaps_kb("AnonHugePages:").unwrap_or(0.0) * 1024.0 * 100.0 / heap as f64;
    // Bandwidth: copy between two halves.
    let (a, b) = d.split_at_mut(heap / 2);
    let t1 = Instant::now();
    let rounds = 6;
    for r in 0..rounds { if r % 2 == 0 { b.copy_from_slice(a) } else { a.copy_from_slice(b) } }
    let gbs = (rounds * heap / 2) as f64 / t1.elapsed().as_secs_f64() / 1e9;
    std::hint::black_box(&d[heap - 1]);
    let tlb_rand = chase(d, steps, 0x5EED_0001);
    unmap(d);
    // Opted in: MADV_HUGEPAGE heap (thp.enabled=madvise|always, defrag decides the stalls).
    let (mut fault_huge, mut tlb_huge) = (None, None);
    if let Some(m) = anon_aligned(heap) {
        unsafe { libc::madvise(m.as_mut_ptr() as *mut libc::c_void, heap, libc::MADV_HUGEPAGE); }
        fault_huge = fault_in(m).0;
        tlb_huge = chase(m, steps, 0x5EED_0002);
        unmap(m);
    }
    // Shared memory (memfd, not madvised): thp.shmem_enabled.
    let mut shm_rand = None;
    let len = heap / 2;
    let fd = unsafe { libc::memfd_create(b"centurion-probe\0".as_ptr() as *const libc::c_char, 0) };
    if fd >= 0 {
        if unsafe { libc::ftruncate(fd, len as libc::off_t) } == 0 {
            let p = unsafe { libc::mmap(std::ptr::null_mut(), len, libc::PROT_READ | libc::PROT_WRITE, libc::MAP_SHARED, fd, 0) };
            if p != libc::MAP_FAILED {
                let m = unsafe { std::slice::from_raw_parts_mut(p as *mut u8, len) };
                let _ = fault_in(m);
                shm_rand = chase(m, steps / 2, 0x5EED_0003);
                unmap(m);
            }
        }
        unsafe { libc::close(fd); }
    }
    json!({"probe_rss_mib": sparse_rss, "anon_huge_kb": thp_kb, "fault_p99_us": fault_p99, "alloc_ms": alloc_ms, "membw_gbs": gbs,
           "thp_pct": thp_pct, "tlb_rand_ns": tlb_rand, "tlb_huge_ns": tlb_huge, "fault_huge_p99_us": fault_huge, "shm_rand_ns": shm_rand})
}

/// Runs the probe in a child process (`exe __probe`) and folds it into `s`.
pub fn probe_child(exe: &std::path::Path, heap_mib: usize, s: &mut Sample) -> Result<(), String> {
    let out = std::process::Command::new(exe).arg("__probe").arg(heap_mib.to_string()).output().map_err(|e| format!("probe: {e}"))?;
    let v: Value = serde_json::from_slice(&out.stdout).map_err(|_| "probe: bad output".to_string())?;
    if let Some(e) = v["error"].as_str() { return Err(format!("probe: {e}")); }
    for (m, k) in [(Metric::ProbeRssMib, "probe_rss_mib"), (Metric::FaultP99Us, "fault_p99_us"), (Metric::AllocMs, "alloc_ms"),
                   (Metric::MemBwGbs, "membw_gbs"), (Metric::ThpPct, "thp_pct"), (Metric::TlbRandNs, "tlb_rand_ns"),
                   (Metric::TlbHugeNs, "tlb_huge_ns"), (Metric::FaultHugeP99Us, "fault_huge_p99_us"), (Metric::ShmRandNs, "shm_rand_ns")] {
        if let Some(x) = v[k].as_f64() { s.insert(m, x); }
    }
    Ok(())
}

// ── khugepaged ─────────────────────────────────────────────────────────────

const KHUGEPAGED: &str = "/sys/kernel/mm/transparent_hugepage/khugepaged";

/// Lets khugepaged look at every opted-in heap at once instead of within minutes: writing its pause back unchanged
/// ends the current pause, so no setting changes and nothing needs restoring after a crash. It goes round the
/// programs in turn and a new one joins at the end, so only the second completed round has surely seen the caller's
/// heap. False when that takes longer than `limit` (its place is kept: the next run starts there).
fn khugepaged_rounds(limit: Duration) -> bool {
    let rounds = || std::fs::read_to_string(format!("{KHUGEPAGED}/full_scans")).ok()?.trim().parse::<u64>().ok();
    let pause = format!("{KHUGEPAGED}/scan_sleep_millisecs");
    let (Some(from), Ok(ms)) = (rounds(), std::fs::read_to_string(&pause)) else { return false };
    let t0 = Instant::now();
    while rounds().is_some_and(|n| n < from + 2) {
        if t0.elapsed() > limit || std::fs::write(&pause, ms.trim()).is_err() { return false; }
        std::thread::sleep(Duration::from_micros(100));
    }
    true
}

/// Pages of the collapse probe's heap in use: four parts of 12 huge-page ranges. The first two are a full heap with
/// a few holes (one page in 8 never touched) and an almost empty one (one in 8 touched), the others are full.
fn collapse_pages() -> Vec<u32> {
    (0..4 * COLLAPSE_PART as u32 / 4096).filter(|p| match *p as usize * 4096 / COLLAPSE_PART { 0 => p % 8 != 7, 1 => p % 8 == 0, _ => true }).collect()
}
const COLLAPSE_PART: usize = 24 * MIB;
/// The line read in page `p`, unrelated to the page's place in its huge page. With a line that repeats every 64 pages
/// a huge page puts all of them in 64 sets of the L2 cache, and the misses hide what the shorter page walk saves.
fn scattered_line(p: u32) -> usize { (p.wrapping_mul(0x9E37_79B9) >> 26) as usize }

/// Runs inside a disposable child (`centurion-calibrate __collapse`): a heap that asks for huge pages after it was
/// filled with small ones, as khugepaged finds it, and what one visit makes of it - the memory it then holds and the
/// time of a random load. Each part of the heap is accepted or refused by one limit: empty pages
/// (`max_ptes_none`, `collapse_pages`), pages still shared with a forked child (192 of 512, `max_ptes_shared`)
/// and pages in swap (32 of 512, `max_ptes_swap`; none are swapped out on a machine without swap).
/// Both results are null when khugepaged is off or does not get to the heap in time.
pub fn collapse_main() -> Value {
    const RANGE: usize = 2 * MIB;
    let none = json!({"collapse_mib": null, "collapse_ns": null});
    let base = smaps_kb("Pss:").unwrap_or(0.0);
    let Some(h) = anon_aligned(4 * COLLAPSE_PART) else { return json!({"error": "mmap failed"}) };
    let at = h.as_mut_ptr();
    let advise = |from: usize, len: usize, how: libc::c_int| unsafe { libc::madvise(at.add(from).cast(), len, how) == 0 };
    advise(0, 4 * COLLAPSE_PART, libc::MADV_NOHUGEPAGE);
    let pages = collapse_pages();
    let n = pages.len();
    let start = link(h, pages, 0x5EED_0801, scattered_line);
    // Only the third part is shared with the child: this process is single-threaded, so it may simply fork.
    advise(0, 2 * COLLAPSE_PART, libc::MADV_DONTFORK);
    advise(3 * COLLAPSE_PART, COLLAPSE_PART, libc::MADV_DONTFORK);
    let child = unsafe { libc::fork() };
    if child == 0 {
        unsafe { libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL); loop { libc::pause(); } }
    }
    if child < 0 { return json!({"error": "fork failed"}); }
    for r in 0..COLLAPSE_PART / RANGE {
        // Written again after the fork: this process has its own copy.
        for i in 192..512 { unsafe { let p = at.add(2 * COLLAPSE_PART + r * RANGE + i * 4096); p.write_volatile(p.read_volatile()); } }
        advise(3 * COLLAPSE_PART + r * RANGE, 32 * 4096, libc::MADV_PAGEOUT);
    }
    let seen = advise(0, 4 * COLLAPSE_PART, libc::MADV_HUGEPAGE) && khugepaged_rounds(Duration::from_millis(1500));
    // What the child still holds counts too: a copied page exists twice.
    let held = smaps_kb("Pss:").zip(smaps_of(&child.to_string(), "Pss:")).map(|(a, b)| (a + b - base) / 1024.0);
    unsafe { libc::kill(child, libc::SIGKILL); libc::waitpid(child, std::ptr::null_mut(), 0); }
    if !seen { return none; }
    let mut ns: Vec<f64> = (0..3).map(|_| walk(h, start, n, 100_000, scattered_line)).collect();
    json!({"collapse_mib": held, "collapse_ns": crate::calib::median(&mut ns)})
}

/// Runs the collapse probe in a child process and folds it into `s`.
pub fn collapse_child(exe: &std::path::Path, s: &mut Sample) -> Result<(), String> {
    let out = std::process::Command::new(exe).arg("__collapse").output().map_err(|e| format!("collapse probe: {e}"))?;
    let v: Value = serde_json::from_slice(&out.stdout).map_err(|_| "collapse probe: bad output".to_string())?;
    if let Some(e) = v["error"].as_str() { return Err(format!("collapse probe: {e}")); }
    for (m, k) in [(Metric::CollapseMib, "collapse_mib"), (Metric::CollapseNs, "collapse_ns")] {
        if let Some(x) = v[k].as_f64() { s.insert(m, x); }
    }
    Ok(())
}

/// The `wait` mode of centurion-gpustress on the NVIDIA card, kept open between runs: a line in, a result out.
struct GpuWait { ask: std::process::ChildStdin, answers: std::sync::mpsc::Receiver<Value> }
enum GpuState { Closed, Open(GpuWait), Failed }
static GPU: std::sync::Mutex<GpuState> = std::sync::Mutex::new(GpuState::Closed);

impl GpuWait {
    fn open() -> Result<GpuWait, String> {
        let tool = || crate::intel_uv_search::gpustress().ok_or("centurion-gpustress is not installed");
        let list = tool()?.arg("list").output().map_err(|e| e.to_string())?;
        let pci = serde_json::from_slice(&list.stdout).ok().as_ref().and_then(nvidia_in).ok_or("no NVIDIA card with a Vulkan driver")?;
        let mut child = tool()?.args(["wait", "--device", &pci]).stdin(std::process::Stdio::piped()).stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::null()).spawn().map_err(|e| e.to_string())?;
        let (Some(ask), Some(out)) = (child.stdin.take(), child.stdout.take()) else { return Err("no pipe".into()) };
        let (tx, answers) = std::sync::mpsc::channel();
        // Ends with the child, which ends when `ask` is closed.
        std::thread::spawn(move || {
            use std::io::BufRead;
            for l in std::io::BufReader::new(out).lines().map_while(Result::ok) {
                if tx.send(serde_json::from_str(&l).unwrap_or(Value::Null)).is_err() { break; }
            }
            let _ = child.wait();
        });
        let w = GpuWait { ask, answers };
        w.answer("ready")?;
        Ok(w)
    }
    /// Its own timeout for a hung GPU is 10 s.
    fn answer(&self, kind: &str) -> Result<Value, String> {
        let v = self.answers.recv_timeout(Duration::from_secs(15)).map_err(|_| "no answer from the GPU")?;
        if v["ev"] == kind { Ok(v) } else { Err(v["msg"].as_str().unwrap_or("unexpected answer").to_owned()) }
    }
    fn measure(&mut self) -> Result<f64, String> {
        self.ask.write_all(b"\n").map_err(|e| e.to_string())?;
        self.answer("wait")?["us"].as_f64().ok_or_else(|| "unexpected answer".into())
    }
}

/// PCI address of the NVIDIA card in `centurion-gpustress list`.
fn nvidia_in(list: &Value) -> Option<String> {
    list.as_array()?.iter().find(|g| g["vendor_id"] == 0x10de)?["pci"].as_str().map(str::to_owned)
}

/// What a program waits for the NVIDIA card beyond the work itself (about 0.3 s). None when it cannot be measured, which
/// is said once: the session goes on without it.
pub fn gpu_wait_us() -> Option<f64> {
    let mut g = GPU.lock().unwrap_or_else(|e| e.into_inner());
    if matches!(*g, GpuState::Closed) { *g = GpuWait::open().map_or_else(gpu_failed, GpuState::Open); }
    let GpuState::Open(w) = &mut *g else { return None };
    match w.measure() { Ok(us) => Some(us), Err(e) => { *g = gpu_failed(e); None } }
}
fn gpu_failed(e: String) -> GpuState { eprintln!("\nthe wait for the GPU is not measured: {e}"); GpuState::Failed }

/// Whether the NVIDIA card is in runtime sleep, which a benchmark must not end.
pub fn nvidia_asleep() -> bool {
    std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().flatten().any(|d| {
        let rd = |f: &str| std::fs::read_to_string(d.path().join(f)).unwrap_or_default();
        rd("vendor").trim() == "0x10de" && rd("class").starts_with("0x03") && rd("power/runtime_status").trim() == "suspended"
    })
}

/// Whether khugepaged runs: huge pages are on for all programs or for those that ask.
pub fn khugepaged_on() -> bool {
    std::path::Path::new(KHUGEPAGED).exists()
        && std::fs::read_to_string("/sys/kernel/mm/transparent_hugepage/enabled").is_ok_and(|s| !s.contains("[never]"))
}

/// CPU time used by everything that is not this measurement: user-space processes other than
/// this one and its children (kernel threads - kswapd, kcompactd, kworkers - are part of what
/// the knobs change and stay out). `snapshot` then `busy_cpus(&snap, secs)` = CPUs kept busy.
pub struct Foreign(std::collections::HashMap<u32, u64>);

impl Foreign {
    pub fn snapshot(skip: &[u32]) -> Foreign {
        let me = std::process::id();
        let mut m = std::collections::HashMap::new();
        let Ok(rd) = std::fs::read_dir("/proc") else { return Foreign(m) };
        for e in rd.flatten() {
            let Some(pid) = e.file_name().to_str().and_then(|s| s.parse::<u32>().ok()) else { continue };
            if pid == me || skip.contains(&pid) { continue; }
            let Ok(st) = std::fs::read_to_string(format!("/proc/{pid}/stat")) else { continue };
            let Some(rest) = st.rfind(')').map(|i| &st[i + 1..]) else { continue };
            let f: Vec<&str> = rest.split_whitespace().collect();
            if f.len() < 13 { continue; }
            let num = |i: usize| f[i].parse::<u64>().unwrap_or(0);
            if num(6) & 0x0020_0000 != 0 || num(1) as u32 == me || skip.contains(&(num(1) as u32)) { continue; }  // PF_KTHREAD, our children
            m.insert(pid, num(11) + num(12));
        }
        Foreign(m)
    }
    /// CPUs the others kept busy between `self` and now.
    pub fn busy_cpus(&self, skip: &[u32], secs: f64) -> f64 {
        let hz = unsafe { libc::sysconf(libc::_SC_CLK_TCK) }.max(1) as f64;
        let now = Foreign::snapshot(skip);
        let ticks: u64 = now.0.iter().map(|(p, t)| t.saturating_sub(self.0.get(p).copied().unwrap_or(0))).sum();
        ticks as f64 / hz / secs.max(0.1)
    }
}

/// Machine-wide activity counters around a run (A6): interrupts + softirqs, whole-disk sectors
/// read + written, network bytes (no loopback), this process's own I/O bytes, and the busy share
/// of an amdgpu GPU that is already awake (never woken to be read).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SysCounters { pub irq: u64, pub sectors: u64, pub net: u64, pub own_io: u64, pub gpu_busy: Option<f64> }

/// What the rest of the machine did during a run.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Activity { pub irq_per_s: f64, pub disk_mb_s: f64, pub net_mb_s: f64, pub gpu_busy: Option<f64> }

/// Thresholds of [`disturbances`], in one place: interrupt rate against the session's reference
/// runs (ratio), others' disk traffic outside the storage suite, network traffic, GPU busy share.
pub const IRQ_RATIO: f64 = 2.0;
pub const DISK_MB_S: f64 = 20.0;
pub const NET_MB_S: f64 = 5.0;
pub const GPU_BUSY_PCT: f64 = 20.0;

/// `intr` + `softirq` totals of /proc/stat.
pub fn parse_stat_irq(text: &str) -> u64 {
    text.lines().filter(|l| l.starts_with("intr ") || l.starts_with("softirq ")).filter_map(|l| l.split_whitespace().nth(1)?.parse::<u64>().ok()).sum()
}

/// Sectors read + written by whole disks in /proc/diskstats (partitions, loop, ram, dm and zram left out:
/// they would count the same traffic twice or are not disks).
pub fn parse_diskstats(text: &str) -> u64 {
    let whole = |n: &str| {
        let digits_after = |p: &str| n.strip_prefix(p).is_some_and(|r| !r.is_empty() && r.bytes().all(|b| b.is_ascii_digit()));
        (n.starts_with("nvme") && n.contains('n') && !n.contains('p') && n[4..].split('n').count() == 2)
            || ((n.starts_with("sd") || n.starts_with("vd") || n.starts_with("hd")) && n[2..].bytes().all(|b| b.is_ascii_lowercase()) && n.len() > 2)
            || (digits_after("mmcblk"))
    };
    text.lines().filter_map(|l| {
        let f: Vec<&str> = l.split_whitespace().collect();
        (f.len() >= 10 && whole(f[2])).then(|| f[5].parse::<u64>().unwrap_or(0) + f[9].parse::<u64>().unwrap_or(0))
    }).sum()
}

/// Received + sent bytes of every interface but loopback in /proc/net/dev.
pub fn parse_netdev(text: &str) -> u64 {
    text.lines().filter_map(|l| {
        let (name, rest) = l.split_once(':')?;
        if name.trim() == "lo" { return None; }
        let f: Vec<&str> = rest.split_whitespace().collect();
        (f.len() >= 9).then(|| f[0].parse::<u64>().unwrap_or(0) + f[8].parse::<u64>().unwrap_or(0))
    }).sum()
}

/// read_bytes + write_bytes of /proc/self/io.
pub fn parse_self_io(text: &str) -> u64 {
    text.lines().filter(|l| l.starts_with("read_bytes:") || l.starts_with("write_bytes:")).filter_map(|l| l.split_whitespace().nth(1)?.parse::<u64>().ok()).sum()
}

impl SysCounters {
    pub fn read() -> SysCounters {
        let rd = |p: &str| std::fs::read_to_string(p).unwrap_or_default();
        let gpu_busy = std::fs::read_dir("/sys/class/drm").ok().into_iter().flatten().flatten().find_map(|e| {
            let d = e.path().join("device");
            if !e.file_name().to_string_lossy().starts_with("card") || e.file_name().to_string_lossy().contains('-') { return None; }
            // Only a GPU that is awake: reading a suspended dGPU's counters would wake it.
            if std::fs::read_to_string(d.join("power/runtime_status")).map(|s| s.trim() != "active").unwrap_or(false) { return None; }
            std::fs::read_to_string(d.join("gpu_busy_percent")).ok()?.trim().parse::<f64>().ok()
        });
        SysCounters { irq: parse_stat_irq(&rd("/proc/stat")), sectors: parse_diskstats(&rd("/proc/diskstats")), net: parse_netdev(&rd("/proc/net/dev")),
                      own_io: parse_self_io(&rd("/proc/self/io")), gpu_busy }
    }
    /// Rates between `self` (start) and `end` over `secs`; disk traffic is net of this process's own I/O.
    pub fn activity(&self, end: &SysCounters, secs: f64) -> Activity {
        let s = secs.max(0.1);
        let disk = (end.sectors.saturating_sub(self.sectors) * 512).saturating_sub(end.own_io.saturating_sub(self.own_io));
        Activity { irq_per_s: end.irq.saturating_sub(self.irq) as f64 / s, disk_mb_s: disk as f64 / 1e6 / s,
                   net_mb_s: end.net.saturating_sub(self.net) as f64 / 1e6 / s, gpu_busy: end.gpu_busy }
    }
}

/// Which kinds of outside activity disturbed a run: "irq" (interrupt rate above IRQ_RATIO x the
/// session's reference runs, when known), "disk" (others' disk traffic; not checked in the storage
/// suite), "net", "gpu".
pub fn disturbances(a: &Activity, ref_irq_per_s: Option<f64>, check_disk: bool) -> Vec<&'static str> {
    let mut out = Vec::new();
    if ref_irq_per_s.is_some_and(|r| r > 0.0 && a.irq_per_s > IRQ_RATIO * r) { out.push("irq"); }
    if check_disk && a.disk_mb_s > DISK_MB_S { out.push("disk"); }
    if a.net_mb_s > NET_MB_S { out.push("net"); }
    if a.gpu_busy.is_some_and(|g| g > GPU_BUSY_PCT) { out.push("gpu"); }
    out
}

fn tmpfile(dir: &str, direct: bool) -> std::io::Result<std::fs::File> {
    std::fs::OpenOptions::new().read(true).write(true).mode(0o600)
        .custom_flags(libc::O_TMPFILE | libc::O_CLOEXEC | if direct { libc::O_DIRECT } else { 0 }).open(dir)
}

fn dev_split(dev: u64) -> (u64, u64) { (((dev >> 8) & 0xfff) | ((dev >> 32) & !0xfff), (dev & 0xff) | ((dev >> 12) & !0xff)) }

/// The mount `dir` is on: device number ("259:2"), file system type and source.
fn mount_of(dir: &str) -> Result<(String, String, String), String> {
    let path = std::fs::canonicalize(dir).map_err(|e| format!("{dir}: {e}"))?;
    let mi = std::fs::read_to_string("/proc/self/mountinfo").map_err(|e| format!("mountinfo: {e}"))?;
    let unesc = |s: &str| s.replace("\\040", " ").replace("\\011", "\t").replace("\\134", "\\");
    let mut best: Option<(usize, String, String, String)> = None;
    for l in mi.lines() {
        let Some((pre, post)) = l.split_once(" - ") else { continue };
        let f: Vec<&str> = pre.split_whitespace().collect();
        let g: Vec<&str> = post.split_whitespace().collect();
        if f.len() < 5 || g.len() < 2 { continue; }
        let mp = unesc(f[4]);
        if !path.starts_with(&mp) { continue; }
        // Later lines win on the same mount point (stacked mounts).
        if best.as_ref().map_or(true, |b| mp.len() >= b.0) { best = Some((mp.len(), f[2].to_owned(), g[0].to_owned(), unesc(g[1]))); }
    }
    best.map(|(_, majmin, fstype, source)| (majmin, fstype, source)).ok_or_else(|| format!("{dir}: no mount found"))
}

/// The file system type and the volume (nvme0n1p2, dm-0) that hold `dir`, as /sys/fs names them.
pub fn volume_of(dir: &str) -> Option<(String, String)> {
    let (majmin, fstype, _) = mount_of(dir).ok()?;
    let node = std::fs::canonicalize(format!("/sys/dev/block/{majmin}")).ok()?;
    Some((fstype, node.file_name()?.to_string_lossy().into_owned()))
}

/// Whole disk (nvme0n1, sda, ...) holding `dir`'s file system: the mount from mountinfo
/// (btrfs and overlay report an anonymous st_dev), through device-mapper / md slaves (LUKS,
/// LVM, RAID: the first member) and partitions. Err for tmpfs, network and other file systems
/// without a local disk: the storage benchmark would measure RAM or the network there.
pub fn disk_of(dir: &str) -> Result<String, String> {
    let (majmin, fstype, source) = mount_of(dir)?;
    if ["tmpfs", "ramfs", "devtmpfs", "overlay", "nfs", "nfs4", "cifs", "smb3", "9p", "virtiofs", "zfs", "squashfs", "fuse"].contains(&fstype.as_str()) {
        return Err(format!("{dir} is on {fstype}, not on a local disk"));
    }
    let mut mm = majmin.clone();
    if mm.starts_with("0:") {
        use std::os::unix::fs::MetadataExt;
        let rdev = std::fs::metadata(&source).map_err(|_| format!("{dir}: {fstype} on {source}, no block device"))?.rdev();
        let (a, b) = dev_split(rdev);
        if a == 0 { return Err(format!("{dir}: {fstype} on {source}, no block device")); }
        mm = format!("{a}:{b}");
    }
    let mut node = std::fs::canonicalize(format!("/sys/dev/block/{mm}")).map_err(|_| format!("{dir}: block device {mm} not in sysfs"))?;
    for _ in 0..8 {
        if node.join("partition").is_file() { node = node.parent().map(|p| p.to_path_buf()).unwrap_or(node); continue; }
        let slave = std::fs::read_dir(node.join("slaves")).ok().and_then(|d| d.flatten().map(|e| e.file_name()).min());
        match slave {
            Some(sl) => node = std::fs::canonicalize(std::path::Path::new("/sys/class/block").join(sl)).map_err(|e| e.to_string())?,
            None => break,
        }
    }
    let name = node.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    if crate::tune::block_devs().iter().any(|d| d.file_name().is_some_and(|n| n.to_string_lossy() == name)) { Ok(name) }
    else { Err(format!("{dir} is on {name}, which the Storage rows do not cover")) }
}

/// Busy CPU time of the whole machine (user, system, irq, softirq; µs) from /proc/stat:
/// block-layer completion work runs in interrupt context, outside any process's own time.
fn busy_cpu_us() -> Option<f64> {
    let st = std::fs::read_to_string("/proc/stat").ok()?;
    let f: Vec<u64> = st.lines().next()?.split_whitespace().skip(1).filter_map(|x| x.parse().ok()).collect();
    if f.len() < 7 { return None; }
    let hz = unsafe { libc::sysconf(libc::_SC_CLK_TCK) }.max(1) as f64;
    Some((f[0] + f[1] + f[2] + f[5] + f[6]) as f64 * 1e6 / hz)
}

/// 4 KiB O_DIRECT reads at random page offsets of `fd` (queue depth 1) until `max_n` reads,
/// `until` or `stop`: latency of each in µs.
pub(crate) fn rand_reads(fd: i32, pages: u64, max_n: usize, until: Instant, seed: u64, stop: Option<&AtomicBool>) -> Vec<f64> {
    let layout = std::alloc::Layout::from_size_align(4096, 4096).unwrap();
    let p = unsafe { std::alloc::alloc(layout) };
    if p.is_null() || pages == 0 { return Vec::new(); }
    let mut x = seed | 1;
    let mut lat = Vec::with_capacity(max_n.min(1 << 16));
    while lat.len() < max_n && Instant::now() < until && !stop.is_some_and(|s| s.load(Ordering::Relaxed)) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        let off = (x % pages) * 4096;
        let a = Instant::now();
        if unsafe { libc::pread(fd, p as *mut libc::c_void, 4096, off as libc::off_t) } != 4096 { break; }
        lat.push(a.elapsed().as_nanos() as f64 / 1000.0);
    }
    unsafe { std::alloc::dealloc(p, layout) };
    lat
}

/// How long an NVMe drive is left alone before a wake-up read: the kernel lets a drive enter its deepest
/// states after 2 s without I/O (nvme_core.apst_secondary_timeout_ms), the shallow ones after 0.1 s.
const DEV_IDLE: Duration = Duration::from_millis(2500);

/// Median of `want` readings, each taken after a wait in which the I/O counter stood still: any other I/O
/// keeps the drive awake, and the read after it would report a wake-up that never happened. None when
/// `tries` waits did not give enough of them, or a read failed.
pub fn settled_reads(want: usize, tries: usize, ios: &mut dyn FnMut() -> Option<u64>, wait: &mut dyn FnMut(), read: &mut dyn FnMut() -> Option<f64>) -> Option<f64> {
    let mut got = Vec::with_capacity(want);
    for _ in 0..tries {
        let before = ios()?;
        wait();
        if ios()? != before { continue; }
        got.push(read()?);
        if got.len() == want { return crate::calib::median(&mut got); }
    }
    None
}

/// I/O requests a drive has finished plus those under way; None while the kernel does not count them.
fn io_count(dev: &str) -> Option<u64> {
    let read = |f: &str| std::fs::read_to_string(format!("/sys/block/{dev}/{f}")).ok();
    counted_ios(&read("stat")?, &read("queue/iostats")?)
}
/// `io_count` from the text of the drive's `stat` and `queue/iostats`.
fn counted_ios(stat: &str, iostats: &str) -> Option<u64> {
    if iostats.trim() == "0" { return None; }
    let v: Vec<u64> = stat.split_whitespace().map_while(|x| x.parse().ok()).collect();
    if v.len() < 9 { return None; }
    Some([0, 4, 8, 11, 15].iter().filter_map(|i| v.get(*i)).sum())
}

/// What the first read costs after the NVMe drives were left alone (µs; the slowest drive): one 4 KiB direct
/// read at a random place of each, read-only. None without such a drive or without a quiet moment.
pub fn dev_wake_us() -> Option<f64> {
    let mut devs: Vec<String> = std::fs::read_dir("/sys/block").ok()?.flatten().filter_map(|e| e.file_name().into_string().ok())
        .filter(|n| n.starts_with("nvme") && std::fs::read_to_string(format!("/sys/block/{n}/hidden")).map_or(true, |h| h.trim() == "0")).collect();
    devs.sort();
    let drives: Vec<(std::fs::File, u64)> = devs.iter().filter_map(|d| {
        let sectors: u64 = std::fs::read_to_string(format!("/sys/block/{d}/size")).ok()?.trim().parse().ok()?;
        let f = std::fs::OpenOptions::new().read(true).custom_flags(libc::O_DIRECT | libc::O_CLOEXEC).open(format!("/dev/{d}")).ok()?;
        (sectors >= 8).then_some((f, sectors / 8))
    }).collect();
    if drives.is_empty() || drives.len() != devs.len() { return None; }
    settled_reads(2, 4, &mut || devs.iter().map(|d| io_count(d)).sum(), &mut || std::thread::sleep(DEV_IDLE), &mut || {
        let mut worst = 0.0f64;
        for (f, pages) in &drives {
            let seed = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(1, |d| d.as_nanos() as u64);
            worst = worst.max(*rand_reads(f.as_raw_fd(), *pages, 1, Instant::now() + Duration::from_secs(2), seed, None).first()?);
        }
        Some(worst)
    })
}

// ── Wi-Fi power save: the way to the gateway ────────────────────────────────

/// The IPv4 default gateway behind a wireless interface (/proc/net/route), the lowest metric first.
pub fn wireless_gateway(routes: &str, wireless: &dyn Fn(&str) -> bool) -> Option<(String, std::net::Ipv4Addr)> {
    routes.lines().skip(1).filter_map(|l| {
        let f: Vec<&str> = l.split_whitespace().collect();
        let hex = |i: usize| f.get(i).and_then(|x| u32::from_str_radix(x, 16).ok());
        let (dest, gw, flags, mask) = (hex(1)?, hex(2)?, hex(3)?, hex(7)?);
        let metric: u32 = f.get(6)?.parse().ok()?;
        // RTF_UP | RTF_GATEWAY; the kernel prints addresses as the machine's own integers.
        (dest == 0 && mask == 0 && flags & 3 == 3 && gw != 0 && wireless(f[0])).then(|| (metric, f[0].to_owned(), std::net::Ipv4Addr::from(gw.to_ne_bytes())))
    }).min_by_key(|r| r.0).map(|(_, i, g)| (i, g))
}

pub fn is_wireless(iface: &str) -> bool {
    let d = std::path::Path::new("/sys/class/net").join(iface);
    d.join("wireless").is_dir() || d.join("phy80211").exists()
}

/// What tells a Wi-Fi adapter from another: its driver and, on PCI, its model. Nothing about the network.
pub fn wifi_adapter(iface: &str) -> Option<String> {
    let d = std::path::Path::new("/sys/class/net").join(iface).join("device");
    let driver = std::fs::read_link(d.join("driver")).ok()?.file_name()?.to_str()?.to_owned();
    let id = |n: &str| crate::read_trimmed(&d.join(n)).ok().map(|v| v.trim_start_matches("0x").to_owned());
    Some(match (id("vendor"), id("device")) { (Some(v), Some(m)) => format!("{driver} {v}:{m}"), _ => driver })
}

pub fn wifi_adapters() -> Vec<String> {
    let mut v: Vec<String> = std::fs::read_dir("/sys/class/net").into_iter().flatten().flatten().filter_map(|e| e.file_name().into_string().ok())
        .filter(|n| is_wireless(n)).filter_map(|n| wifi_adapter(&n)).collect();
    v.sort(); v.dedup();
    v
}

fn echo_request(id: u16, seq: u16) -> [u8; 16] {
    let mut p = [0u8; 16];
    p[0] = 8;
    p[4..6].copy_from_slice(&id.to_be_bytes());
    p[6..8].copy_from_slice(&seq.to_be_bytes());
    let mut sum: u32 = p.chunks(2).map(|c| u32::from(u16::from_be_bytes([c[0], c[1]]))).sum();
    while sum >> 16 != 0 { sum = (sum & 0xFFFF) + (sum >> 16); }
    p[2..4].copy_from_slice(&(!(sum as u16)).to_be_bytes());
    p
}

/// Whether an IPv4 packet is `from`'s answer to `echo_request(id, seq)`.
fn is_echo_reply(p: &[u8], from: std::net::Ipv4Addr, id: u16, seq: u16) -> bool {
    let Some(first) = p.first() else { return false };
    let h = usize::from(first & 0x0F) * 4;
    let Some(icmp) = p.get(h..h + 8) else { return false };
    first >> 4 == 4 && h >= 20 && p[12..16] == from.octets() && icmp[0] == 0 && icmp[4..6] == id.to_be_bytes() && icmp[6..8] == seq.to_be_bytes()
}

/// Switches an interface on or off, as `ip link set` does.
pub fn set_link_up(iface: &str, up: bool) -> Result<(), String> {
    use std::os::fd::FromRawFd;
    let err = || format!("{iface}: cannot switch the interface {}: {}", if up { "on" } else { "off" }, std::io::Error::last_os_error());
    let raw = unsafe { libc::socket(libc::AF_INET, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0) };
    if raw < 0 { return Err(err()); }
    let _fd = unsafe { std::os::fd::OwnedFd::from_raw_fd(raw) };
    let mut req: libc::ifreq = unsafe { std::mem::zeroed() };
    if iface.len() >= req.ifr_name.len() { return Err(format!("{iface}: no interface name")); }
    for (to, from) in req.ifr_name.iter_mut().zip(iface.bytes()) { *to = from as libc::c_char; }
    if unsafe { libc::ioctl(raw, libc::SIOCGIFFLAGS as _, &mut req) } != 0 { return Err(err()); }
    let flag = libc::IFF_UP as libc::c_short;
    let now = unsafe { req.ifr_ifru.ifru_flags };
    req.ifr_ifru.ifru_flags = if up { now | flag } else { now & !flag };
    if unsafe { libc::ioctl(raw, libc::SIOCSIFFLAGS as _, &req) } != 0 { return Err(err()); }
    Ok(())
}

/// Pings one host through one interface (needs CAP_NET_RAW).
pub struct Pinger { fd: std::os::fd::OwnedFd, to: std::net::Ipv4Addr, id: u16, seq: u16 }

impl Pinger {
    pub fn new(iface: &str, to: std::net::Ipv4Addr) -> Result<Pinger, String> {
        use std::os::fd::FromRawFd;
        let err = |what: &str| format!("{what}: {}", std::io::Error::last_os_error());
        let raw = unsafe { libc::socket(libc::AF_INET, libc::SOCK_RAW | libc::SOCK_CLOEXEC | libc::SOCK_NONBLOCK, libc::IPPROTO_ICMP) };
        if raw < 0 { return Err(err("ping socket")); }
        let fd = unsafe { std::os::fd::OwnedFd::from_raw_fd(raw) };
        if unsafe { libc::setsockopt(raw, libc::SOL_SOCKET, libc::SO_BINDTODEVICE, iface.as_ptr().cast(), iface.len() as libc::socklen_t) } != 0 { return Err(err(iface)); }
        Ok(Pinger { fd, to, id: std::process::id() as u16, seq: 0 })
    }
    /// Milliseconds until the answer; None = none within `wait`.
    pub fn ping(&mut self, wait: Duration) -> Option<f64> {
        self.seq = self.seq.wrapping_add(1);
        let (raw, q) = (self.fd.as_raw_fd(), echo_request(self.id, self.seq));
        let mut to: libc::sockaddr_in = unsafe { std::mem::zeroed() };
        to.sin_family = libc::AF_INET as libc::sa_family_t;
        to.sin_addr.s_addr = u32::from_ne_bytes(self.to.octets());
        let t0 = Instant::now();
        let n = unsafe { libc::sendto(raw, q.as_ptr().cast(), q.len(), 0, (&to as *const libc::sockaddr_in).cast(), std::mem::size_of::<libc::sockaddr_in>() as libc::socklen_t) };
        if n != q.len() as isize { return None; }
        let mut buf = [0u8; 1500];
        loop {
            let left = wait.checked_sub(t0.elapsed())?;
            let mut pfd = libc::pollfd { fd: raw, events: libc::POLLIN, revents: 0 };
            if unsafe { libc::poll(&mut pfd, 1, left.as_millis() as libc::c_int + 1) } <= 0 { continue; }
            let n = unsafe { libc::recv(raw, buf.as_mut_ptr().cast(), buf.len(), 0) };
            if n > 0 && is_echo_reply(&buf[..n as usize], self.to, self.id, self.seq) { return Some(t0.elapsed().as_secs_f64() * 1000.0); }
        }
    }
}

/// Storage suite for the Storage rows and the dirty window: `size` bytes on `dir`'s disk.
///  * streaming buffered write + fsync, a 4 KiB fsync prober every 10 ms alongside
///    (WriteMbs; FsyncP99Ms = what a save waits for behind a big write);
///  * cold sequential read in 128 KiB reads (ReadMbs: read-ahead, merging);
///  * 4 KiB O_DIRECT random reads at queue depth 1 (RandReadP99Us);
///  * the same from several threads at once (IopsK; IoCpuUs = busy CPU per read, interrupt
///    time included: accounting, entropy hook, merge lookups, completion placement);
///  * random reads while a second writer streams and commits (MixedReadP99Us: asset loading
///    during a download or a shader-cache write - writeback throttling, scheduler, queue depth);
///  * random first touches of a cold mmap of the file (MmapFaultP99Us; RaFootprintMib = page
///    cache the fault read-around brought in, i.e. what read-ahead costs a program that maps
///    a big pack and touches it sparsely).
///
/// Every file is an unlinked O_TMPFILE: nothing is left behind.
const SLC_PART: usize = 32 * MIB;
static SLC_DROP: AtomicBool = AtomicBool::new(false);

/// Whether the last storage suite's write fell by more than half (and clears it).
pub fn slc_drop_taken() -> bool { SLC_DROP.swap(false, Ordering::Relaxed) }

/// Write speed per part (MB/s) fell by more than half: the median of the last three parts
/// under half the median of the first three (an exhausted SLC cache). Fewer than 6 parts: no.
pub fn slc_drop(parts: &[f64]) -> bool {
    if parts.len() < 6 { return false; }
    let med3 = |v: &[f64]| { let mut a = v.to_vec(); a.sort_by(f64::total_cmp); a[1] };
    med3(&parts[parts.len() - 3..]) < 0.5 * med3(&parts[..3])
}

pub fn io(dir: &str, size: usize, s: &mut Sample) -> Result<(), String> {
    let size = size.max(16 * MIB) / MIB * MIB;
    let mut f = tmpfile(dir, false).map_err(|e| format!("{dir}: {e}"))?;
    let stop = Arc::new(AtomicBool::new(false));
    let s2 = stop.clone();
    let d2 = dir.to_owned();
    let prober = std::thread::spawn(move || {
        let mut lat = Vec::new();
        let Ok(mut g) = tmpfile(&d2, false) else { return lat };
        let buf = [7u8; 4096];
        while !s2.load(Ordering::Relaxed) {
            let _ = g.seek(SeekFrom::Start(0));
            let a = Instant::now();
            if g.write_all(&buf).is_err() || g.sync_data().is_err() { break; }
            lat.push(a.elapsed().as_secs_f64() * 1000.0);
            std::thread::sleep(Duration::from_millis(10));
        }
        lat
    });
    let mut buf = vec![0u8; MIB];
    let mut x: u64 = 0x2545_F491_4F6C_DD1D;
    for b in buf.iter_mut() { x ^= x << 13; x ^= x >> 7; x ^= x << 17; *b = x as u8; }
    // In 32 MiB parts, each committed: the drive's speed per part (buffered, the first parts only
    // filled the page cache and every run showed a "drop" at the dirty limit).
    let t0 = Instant::now();
    let mut res = Ok(());
    let mut parts = Vec::new();
    for _ in 0..size.div_ceil(SLC_PART) {
        let tp = Instant::now();
        let n = SLC_PART.min(size - parts.len() * SLC_PART) / MIB;
        for _ in 0..n { if let Err(e) = f.write_all(&buf) { res = Err(format!("write: {e}")); break; } }
        if res.is_ok() { res = f.sync_data().map_err(|e| format!("fdatasync: {e}")); }
        if res.is_err() { break; }
        parts.push((n * MIB) as f64 / MIB as f64 / tp.elapsed().as_secs_f64());
    }
    if res.is_ok() { res = f.sync_all().map_err(|e| format!("fsync: {e}")); }
    let wsecs = t0.elapsed().as_secs_f64();
    SLC_DROP.store(slc_drop(&parts), Ordering::Relaxed);
    stop.store(true, Ordering::Relaxed);
    let mut fl = prober.join().unwrap_or_default();
    res?;
    s.insert(Metric::WriteMbs, size as f64 / MIB as f64 / wsecs);
    if let Some(p) = tail(&mut fl) { s.insert(Metric::FsyncP99Ms, p); }
    // Cold read: clean pages dropped from the cache, 128 KiB reads so read-ahead matters.
    unsafe { libc::posix_fadvise(f.as_raw_fd(), 0, 0, libc::POSIX_FADV_DONTNEED); }
    let _ = f.seek(SeekFrom::Start(0));
    let mut rb = vec![0u8; 128 * 1024];
    let t1 = Instant::now();
    let mut got = 0usize;
    while got < size { match f.read(&mut rb) { Ok(0) | Err(_) => break, Ok(n) => got += n } }
    s.insert(Metric::ReadMbs, got as f64 / MIB as f64 / t1.elapsed().as_secs_f64());
    let pages = (size / 4096) as u64;
    // Direct reads through /proc/self/fd (the file has no name). Without O_DIRECT (some file
    // systems refuse it) only the buffered figures are taken.
    if let Ok(g) = std::fs::OpenOptions::new().read(true).custom_flags(libc::O_DIRECT).open(format!("/proc/self/fd/{}", f.as_raw_fd())) {
        let fd = g.as_raw_fd();
        let mut lat = rand_reads(fd, pages, 1500, Instant::now() + Duration::from_secs(2), 0x5EED_0101, None);
        if let Some(v) = tail(&mut lat) { s.insert(Metric::RandReadP99Us, v); }
        // Parallel: completion work, accounting and lock contention scale with the request rate.
        let threads = (std::thread::available_parallelism().map_or(4, |n| n.get()) / 2).clamp(2, 16);
        let (c0, t2) = (busy_cpu_us(), Instant::now());
        let until = t2 + Duration::from_millis(600);
        let hs: Vec<_> = (0..threads as u64).map(|i| std::thread::spawn(move || rand_reads(fd, pages, usize::MAX, until, 0x5EED_0200 + i, None).len())).collect();
        let n: usize = hs.into_iter().map(|h| h.join().unwrap_or(0)).sum();
        let (c1, secs) = (busy_cpu_us(), t2.elapsed().as_secs_f64());
        if n > 0 {
            s.insert(Metric::IopsK, n as f64 / secs / 1000.0);
            if let (Some(a), Some(b)) = (c0, c1) { if b > a { s.insert(Metric::IoCpuUs, (b - a) / n as f64); } }
        }
        // Mixed: a second writer streams 1 MiB writes and commits every 16 MiB (a download or
        // installer) while the reader keeps reading; only reads issued while it writes count.
        let wstop = Arc::new(AtomicBool::new(false));
        let written = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        let (ws, wn, d3, wbuf) = (wstop.clone(), written.clone(), dir.to_owned(), buf.clone());
        let wmax = (size / 2).max(32 * MIB);
        let writer = std::thread::spawn(move || {
            let Ok(mut b) = tmpfile(&d3, false) else { ws.store(true, Ordering::Relaxed); return };
            let mut done = 0usize;
            while done < wmax && !ws.load(Ordering::Relaxed) {
                if b.write_all(&wbuf).is_err() { break; }
                done += MIB;
                wn.store(done, Ordering::Relaxed);
                if done % (16 * MIB) == 0 && b.sync_data().is_err() { break; }
            }
            let _ = b.sync_data();
            ws.store(true, Ordering::Relaxed);
        });
        let t3 = Instant::now();
        while written.load(Ordering::Relaxed) < 16 * MIB && !wstop.load(Ordering::Relaxed) && t3.elapsed() < Duration::from_millis(500) {
            std::thread::sleep(Duration::from_millis(1));
        }
        let mut mixed = rand_reads(fd, pages, 4000, Instant::now() + Duration::from_secs(3), 0x5EED_0300, Some(&wstop));
        wstop.store(true, Ordering::Relaxed);
        let _ = writer.join();
        if let Some(v) = tail(&mut mixed) { s.insert(Metric::MixedReadP99Us, v); }
    }
    // Cold mmap, sparse touches: each fault reads around it as far as read-ahead allows.
    unsafe { libc::posix_fadvise(f.as_raw_fd(), 0, 0, libc::POSIX_FADV_DONTNEED); }
    let p = unsafe { libc::mmap(std::ptr::null_mut(), size, libc::PROT_READ, libc::MAP_SHARED, f.as_raw_fd(), 0) };
    if p != libc::MAP_FAILED {
        let mut lat = Vec::with_capacity(256);
        let mut acc = 0u8;
        for _ in 0..256 {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            let off = (x % pages) as usize * 4096;
            let a = Instant::now();
            acc ^= unsafe { std::ptr::read_volatile((p as *const u8).add(off)) };
            lat.push(a.elapsed().as_nanos() as f64 / 1000.0);
        }
        std::hint::black_box(acc);
        if let Some(v) = tail(&mut lat) { s.insert(Metric::MmapFaultP99Us, v); }
        let mut vec = vec![0u8; size / 4096];
        if unsafe { libc::mincore(p, size, vec.as_mut_ptr()) } == 0 {
            s.insert(Metric::RaFootprintMib, vec.iter().filter(|b| **b & 1 != 0).count() as f64 * 4096.0 / MIB as f64);
        }
        unsafe { libc::munmap(p, size); }
    }
    Ok(())
}

// ── grace periods ──────────────────────────────────────────────────────────

/// membarrier(2) commands (linux/membarrier.h).
const MEMBARRIER_QUERY: libc::c_int = 0;
const MEMBARRIER_GLOBAL: libc::c_int = 1;
fn membarrier(cmd: libc::c_int) -> libc::c_long { unsafe { libc::syscall(libc::SYS_membarrier, cmd, 0, 0) } }

/// Whether `rcu_wait_ms` can work: a kernel with nohz_full CPUs does not offer the call.
pub fn rcu_wait_supported() -> bool {
    let offered = membarrier(MEMBARRIER_QUERY);
    offered > 0 && offered & libc::c_long::from(MEMBARRIER_GLOBAL) != 0
}

/// Mean wait (ms) for an RCU grace period: the global membarrier is `synchronize_rcu()` and nothing else, the same
/// wait that loading a module or changing a network namespace or a cgroup sits through. One thread computes
/// alongside, because on an empty machine the first check finds every CPU idle and the later ones never happen.
/// Every wait starts at another point of the tick: started back to back they lock to it and only ever last a whole
/// number of ticks, now one more and now one less.
pub fn rcu_wait_ms(dur: Duration) -> Option<f64> {
    if !rcu_wait_supported() { return None; }
    let stop = Arc::new(AtomicBool::new(false));
    let s2 = stop.clone();
    let busy = std::thread::spawn(move || { let mut x = 1; while !s2.load(Ordering::Relaxed) { x = std::hint::black_box(spin(20_000, x)); } });
    std::thread::sleep(Duration::from_millis(20));
    let r = mean_wait(dur, || membarrier(MEMBARRIER_GLOBAL) == 0);
    stop.store(true, Ordering::Relaxed);
    let _ = busy.join();
    r
}

/// Mean of the waits that fit in `dur`: 8 to 64 of them, 0 to 4 ms apart. None when one fails.
fn mean_wait(dur: Duration, mut wait: impl FnMut() -> bool) -> Option<f64> {
    let (t0, mut x, mut n, mut sum) = (Instant::now(), 0x5EED_0601u64, 0u32, 0.0);
    while n < 8 || (n < 64 && t0.elapsed() < dur) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        std::thread::sleep(Duration::from_micros(x % 4000));
        let a = Instant::now();
        if !wait() { return None; }
        sum += a.elapsed().as_secs_f64() * 1000.0;
        n += 1;
    }
    Some(sum / f64::from(n))
}

// ── small files ────────────────────────────────────────────────────────────

const TREE_DIRS: usize = 64;
const TREE_FILES: usize = 128;
const TREE_PREFIX: &str = ".centurion-files-";

/// The session's file tree on the measured disk: 8192 empty files in 64 directories, for the cold listing. Made
/// once, because making it writes far more than listing it does. It has names, so unlike the other benchmark
/// files it must be removed: when the session ends, or by the next one after a crash.
/// `dir` may belong to a user, who could put something else under the tree's name: it is only reached through the
/// descriptor opened when it was made (`path`), except to remove it.
struct FileTree(std::path::PathBuf, std::fs::File);
impl Drop for FileTree { fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); } }
static TREE: std::sync::Mutex<Option<FileTree>> = std::sync::Mutex::new(None);

impl FileTree {
    fn new(dir: &str) -> std::io::Result<FileTree> {
        use std::os::unix::ffi::OsStringExt;
        remove_stale_trees(dir);
        // A fresh private directory: `dir` may be writable by everyone.
        let mut name = format!("{dir}/{TREE_PREFIX}{}-XXXXXX\0", std::process::id()).into_bytes();
        if unsafe { libc::mkdtemp(name.as_mut_ptr().cast()) }.is_null() { return Err(std::io::Error::last_os_error()); }
        name.pop();
        let tree = FileTree::open(std::ffi::OsString::from_vec(name).into())?;
        for d in 0..TREE_DIRS {
            let sub = tree.path().join(format!("dir-{d:02}"));
            std::fs::create_dir(&sub)?;
            for f in 0..TREE_FILES { std::fs::File::create(sub.join(format!("file-{f:03}")))?; }
        }
        Ok(tree)
    }
    /// The directory `mkdtemp` just made: no symlink, ours, and nobody else's to write.
    fn open(made: std::path::PathBuf) -> std::io::Result<FileTree> {
        use std::os::unix::fs::MetadataExt;
        let dir = std::fs::OpenOptions::new().read(true).custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC).open(&made)?;
        let m = dir.metadata()?;
        if m.uid() != unsafe { libc::geteuid() } || m.mode() & 0o077 != 0 { return Err(std::io::Error::other("the test directory was replaced")); }
        Ok(FileTree(made, dir))
    }
    fn path(&self) -> std::path::PathBuf { format!("/proc/self/fd/{}", self.1.as_raw_fd()).into() }
    /// Reads every name and every file's record; the number of files.
    fn list(&self) -> std::io::Result<usize> {
        let mut n = 0;
        for d in 0..TREE_DIRS {
            for e in std::fs::read_dir(self.path().join(format!("dir-{d:02}")))? { std::hint::black_box(e?.metadata()?); n += 1; }
        }
        Ok(n)
    }
    /// Milliseconds until 256 new files are on the disk: 192 of 4 KiB, 48 of 32 KiB, 16 of 128 KiB (the sizes on both
    /// sides of ext4's small-file limit), one in eight fsynced as a program saving its state does, the rest committed
    /// together as an unpacked archive is. The median of three rounds, 13 MiB in all.
    fn write_small(&self) -> std::io::Result<f64> {
        let mut x = 0x5EED_0701u64;
        let buf: Vec<u8> = (0..128 * 1024).map(|_| { x ^= x << 13; x ^= x >> 7; x ^= x << 17; x as u8 }).collect();
        let commit = || if unsafe { libc::syncfs(self.1.as_raw_fd()) } == 0 { Ok(()) } else { Err(std::io::Error::last_os_error()) };
        commit()?;  // what the storage suite left behind
        let mut ms = Vec::new();
        for r in 0..3 {
            let sub = self.path().join(format!("new-{r}"));
            let t = Instant::now();
            std::fs::create_dir(&sub)?;
            for i in 0..256 {
                let len = if i % 16 == 0 { 128 } else if i % 4 == 0 { 32 } else { 4 } * 1024;
                let mut f = std::fs::File::create(sub.join(format!("file-{i:03}")))?;
                f.write_all(&buf[..len])?;
                if i % 8 == 7 { f.sync_all()?; }
            }
            commit()?;
            ms.push(t.elapsed().as_secs_f64() * 1000.0);
        }
        for r in 0..3 { std::fs::remove_dir_all(self.path().join(format!("new-{r}")))?; }
        Ok(crate::calib::median(&mut ms).unwrap_or(f64::NAN))
    }
}

/// Trees of calibrations that no longer run. Only our own directories: `dir` may be writable by everyone.
fn remove_stale_trees(dir: &str) {
    use std::os::unix::fs::MetadataExt;
    for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
        let name = e.file_name();
        let Some(pid) = name.to_str().and_then(|n| n.strip_prefix(TREE_PREFIX)?.split('-').next()?.parse::<u32>().ok()) else { continue };
        let ours = e.path().symlink_metadata().is_ok_and(|m| m.is_dir() && m.uid() == unsafe { libc::geteuid() });
        if ours && !std::path::Path::new(&format!("/proc/{pid}")).exists() { let _ = std::fs::remove_dir_all(e.path()); }
    }
}

fn with_tree<T>(f: impl FnOnce(&FileTree) -> std::io::Result<T>) -> Result<T, String> {
    let tree = TREE.lock().unwrap_or_else(|e| e.into_inner());
    f(tree.as_ref().ok_or("small files: no file tree")?).map_err(|e| format!("small files: {e}"))
}

/// Makes the session's file tree in `dir` unless it is there. Before the page cache is dropped.
pub fn file_tree(dir: &str) -> Result<(), String> {
    let mut tree = TREE.lock().unwrap_or_else(|e| e.into_inner());
    if tree.is_none() { *tree = Some(FileTree::new(dir).map_err(|e| format!("small files in {dir}: {e}"))?); }
    Ok(())
}
pub fn drop_file_tree() { TREE.lock().unwrap_or_else(|e| e.into_inner()).take(); }

/// Milliseconds to list the tree with every file's record. Cold only right after the global page-cache drop.
pub fn file_scan_ms() -> Result<f64, String> {
    with_tree(|t| { let t0 = Instant::now(); t.list()?; Ok(t0.elapsed().as_secs_f64() * 1000.0) })
}
pub fn small_files_ms() -> Result<f64, String> { with_tree(FileTree::write_small) }

/// Power source: battery discharge rate (whole machine) or the RAPL package
/// counter (CPU only; device power states are invisible there).
pub fn power_source() -> &'static str {
    if battery_uw().is_some() { "battery" } else if !Rapl::new().zones.is_empty() { "rapl" } else { "none" }
}

pub fn battery_uw() -> Option<f64> { battery_uw_in(std::path::Path::new("/sys/class/power_supply")) }

/// Above this the reading is a unit or firmware error, not a laptop's discharge.
const MAX_BATTERY_W: f64 = 300.0;

/// Discharging batteries under `dir` (BAT0 + BAT1 machines discharge both).
fn discharging(dir: &std::path::Path) -> Vec<std::path::PathBuf> {
    let Ok(rd) = std::fs::read_dir(dir) else { return Vec::new() };
    let mut v: Vec<_> = rd.flatten().map(|e| e.path()).filter(|p| {
        crate::power::system_battery(p) && std::fs::read_to_string(p.join("status")).is_ok_and(|s| s.trim() == "Discharging")
    }).collect();
    v.sort();
    v
}
fn sys_f64(p: &std::path::Path, n: &str) -> Option<f64> { std::fs::read_to_string(p.join(n)).ok()?.trim().parse().ok() }

/// Discharge power (µW) of every discharging battery under `dir`, summed. None when none
/// discharges, one of them has no reading, or the sum is implausible (> 300 W).
pub fn battery_uw_in(dir: &std::path::Path) -> Option<f64> {
    let bats = discharging(dir);
    if bats.is_empty() { return None; }
    let mut sum = 0.0;
    for p in &bats {
        // Some firmware reports the discharge as a negative current/power.
        sum += match sys_f64(p, "power_now") {
            Some(w) => w.abs(),
            None => (sys_f64(p, "current_now")? * sys_f64(p, "voltage_now")? / 1e6).abs(),
        };
    }
    (sum.is_finite() && sum <= MAX_BATTERY_W * 1e6).then_some(sum)
}

/// Remaining energy (µWh) of the discharging batteries under `dir`: `energy_now`, else
/// `charge_now` × `voltage_now`. None when any of them has neither.
pub fn battery_energy_uwh_in(dir: &std::path::Path) -> Option<f64> {
    let bats = discharging(dir);
    if bats.is_empty() { return None; }
    bats.iter().map(|p| sys_f64(p, "energy_now").or_else(|| Some(sys_f64(p, "charge_now")? * sys_f64(p, "voltage_now")? / 1e6))).sum()
}
pub fn battery_energy_uwh() -> Option<f64> { battery_energy_uwh_in(std::path::Path::new("/sys/class/power_supply")) }

/// Watts from two energy readings `secs` apart; None when the counter did not move (too coarse
/// for the window) or went up.
pub fn energy_watts(e0_uwh: f64, e1_uwh: f64, secs: f64) -> Option<f64> {
    let d = e0_uwh - e1_uwh;
    (d > 0.0 && secs > 0.0).then_some(d * 3600.0 / secs / 1e6)
}

/// The power reading and the energy difference disagree by more than 20 %.
pub fn battery_estimates_disagree(power_w: f64, energy_w: f64) -> bool {
    (power_w - energy_w).abs() > 0.2 * power_w.max(energy_w)
}

/// RAPL package energy counters. Only package domains of the MSR interface: on Intel
/// `intel-rapl-mmio:0` is the same package again and `psys` (platform) already contains
/// it, so summing every top-level zone counted the CPU two or three times. The counters
/// wrap (AMD: every ~10 min at 100 W), which is corrected per zone.
pub(crate) struct Rapl { zones: Vec<(std::path::PathBuf, u64)> }

impl Rapl {
    fn new() -> Rapl { Rapl::from_dir(std::path::Path::new("/sys/class/powercap")) }
    pub(crate) fn from_dir(root: &std::path::Path) -> Rapl {
        // Some sockets expose both MSR and MMIO, others only one. Choose
        // one counter per named package, with deterministic MSR preference.
        let mut packages = std::collections::BTreeMap::new();
        for entry in std::fs::read_dir(root).into_iter().flatten().flatten() {
            let p = entry.path();
            let fname = entry.file_name();
            let zone = fname.to_string_lossy();
            if zone.matches(':').count() != 1 || !p.join("energy_uj").exists() { continue; }
            let Ok(name) = std::fs::read_to_string(p.join("name")) else { continue };
            let name = name.trim();
            if !name.starts_with("package") { continue; }
            let candidate = (!zone.starts_with("intel-rapl:"), p);
            let best = packages.entry(name.to_owned()).or_insert_with(|| candidate.clone());
            if candidate < *best { *best = candidate; }
        }
        Rapl { zones: packages.into_values().map(|(_, p)| {
            let range = std::fs::read_to_string(p.join("max_energy_range_uj")).ok().and_then(|s| s.trim().parse().ok()).unwrap_or(0);
            (p, range)
        }).collect() }
    }
    /// Aggregate package long-term constraints; use the largest time window
    /// for a conservative decay on multi-package hosts. No package is skipped.
    pub(crate) fn long_term_budget(&self) -> Option<(f64,f64)> {
        if self.zones.is_empty(){return None;}
        let mut watts=0.0f64; let mut tau=0.0f64;
        for (p,_) in &self.zones {
            if std::fs::read_to_string(p.join("enabled")).is_ok_and(|v|v.trim()=="0"){return None;}
            let mut found=None;
            for i in 0..16 {
                let name=std::fs::read_to_string(p.join(format!("constraint_{i}_name"))).unwrap_or_default();
                if name.trim()!="long_term"{continue;}
                let w=std::fs::read_to_string(p.join(format!("constraint_{i}_power_limit_uw"))).ok()?.trim().parse::<u64>().ok()? as f64/1e6;
                let t=std::fs::read_to_string(p.join(format!("constraint_{i}_time_window_us"))).ok().and_then(|s|s.trim().parse::<u64>().ok()).filter(|v|*v>0).map_or(60.0,|v|v as f64/1e6);
                if !(0.1..=2000.0).contains(&w){return None;}
                found=Some((w,t.clamp(1.0,600.0)));break;
            }
            let (w,t)=found?; watts+=w; tau=tau.max(t);
        }
        Some((watts,tau))
    }
    pub(crate) fn read(&self) -> Option<Vec<u64>> {
        if self.zones.is_empty() { return None; }
        self.zones.iter().map(|(p, _)| std::fs::read_to_string(p.join("energy_uj")).ok()?.trim().parse().ok()).collect()
    }
    /// Joules between two readings.
    pub(crate) fn joules(&self, a: &[u64], b: &[u64]) -> Option<f64> {
        if self.zones.is_empty() || a.len()!=self.zones.len() || b.len()!=self.zones.len(){return None;}
        let mut uj = 0u64;
        for ((x, y), (_, range)) in a.iter().zip(b).zip(&self.zones) {
            uj += if y >= x { y - x } else if *range > *x { range - x + y } else { return None };
        }
        Some(uj as f64 / 1e6)
    }
    /// Average watts while `f` runs, and its result.
    fn watts<T>(&self, f: impl FnOnce() -> T) -> (T, Option<f64>) {
        let (e0, t0) = (self.read(), Instant::now());
        let r = f();
        let (e1, secs) = (self.read(), t0.elapsed().as_secs_f64());
        // None = no package counter (or a failed read); Some(0.0) = a counter that did not move. The
        // two used to be one None, so a machine without RAPL looked like one that drew nothing.
        let w = match (e0, e1) { (Some(a), Some(b)) if !self.zones.is_empty() && secs > 0.0 => self.joules(&a, &b).map(|j| j / secs), _ => None };
        (r, w.filter(|w| w.is_finite() && *w >= 0.0))
    }
}

/// Whether this machine has a RAPL package energy counter at all.
pub fn rapl_available() -> bool { !Rapl::new().zones.is_empty() }

/// Average idle watts over `dur` (after the caller let things settle). `battery` is the
/// source chosen when the session started: a charger plugged in or pulled out mid-session
/// would otherwise switch between whole-machine and package power from one run to the next.
pub fn idle_w(dur: Duration, battery: bool) -> Option<f64> { idle_w_with(dur, battery, None) }

/// `idle_w` with the battery reading's measured update period (see `battery_cadence`).
pub fn idle_w_with(dur: Duration, battery: bool, period: Option<f64>) -> Option<f64> {
    if let (true, Some(p)) = (battery, period) { return idle_w_battery(dur, p); }
    if battery {
        let mut v = Vec::new();
        let t0 = Instant::now();
        while t0.elapsed() < dur {
            v.push(battery_uw()? / 1e6);
            std::thread::sleep(Duration::from_millis(250));
        }
        return (!v.is_empty()).then(|| v.iter().sum::<f64>() / v.len() as f64);
    }
    Rapl::new().watts(|| std::thread::sleep(dur)).1.filter(|w| *w > 0.0)
}

// ── measurement conditions: die temperature, display, battery cadence ──────

/// The CPU's own temperature sensor: k10temp Tctl (AMD), zenpower Tdie/Tctl, coretemp's
/// package sensor (Intel); else the x86_pkg_temp thermal zone. Found once.
fn cpu_temp_path() -> Option<&'static std::path::PathBuf> {
    static P: std::sync::OnceLock<Option<std::path::PathBuf>> = std::sync::OnceLock::new();
    P.get_or_init(|| {
        let rd = |p: &std::path::Path| std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned());
        let mut best: Option<(u8, std::path::PathBuf)> = None;
        for e in std::fs::read_dir("/sys/class/hwmon").into_iter().flatten().flatten() {
            let d = e.path();
            let name = rd(&d.join("name")).unwrap_or_default();
            for i in 1..=16 {
                let input = d.join(format!("temp{i}_input"));
                if !input.is_file() { continue; }
                let label = rd(&d.join(format!("temp{i}_label"))).unwrap_or_default();
                let rank = match (name.as_str(), label.as_str()) {
                    ("k10temp", "Tctl") | ("k10temp", "") => 3,
                    ("zenpower", "Tdie") | ("zenpower", "Tctl") => 2,
                    ("coretemp", l) if l.starts_with("Package") => 3,
                    _ => 0,
                };
                if rank > 0 && best.as_ref().map_or(true, |b| rank > b.0) { best = Some((rank, input)); }
            }
        }
        best.map(|b| b.1).or_else(|| {
            std::fs::read_dir("/sys/class/thermal").into_iter().flatten().flatten().map(|e| e.path())
                .find(|z| rd(&z.join("type")).as_deref() == Some("x86_pkg_temp")).map(|z| z.join("temp"))
        })
    }).as_ref()
}

/// CPU temperature in °C (None without a sensor).
pub fn cpu_temp_c() -> Option<f64> {
    let v: f64 = std::fs::read_to_string(cpu_temp_path()?).ok()?.trim().parse().ok()?;
    Some(v / 1000.0)
}

/// Waits (at most `max`) until the die is no warmer than `target` °C, or has stopped cooling
/// (less than 0.15 °C/s over the last second: a loaded phase sits at its own equilibrium, and
/// waiting longer only wastes the budget). Returns the temperature then and the seconds waited.
pub fn thermal_gate(target: f64, max: Duration) -> (Option<f64>, f64) { gate_on(&cpu_temp_c, target, max) }

/// `thermal_gate` on any temperature sensor (the CPU die, a drive).
pub fn gate_on(read: &dyn Fn() -> Option<f64>, target: f64, max: Duration) -> (Option<f64>, f64) {
    let t0 = Instant::now();
    let mut hist: std::collections::VecDeque<(f64, f64)> = std::collections::VecDeque::new();
    loop {
        let Some(t) = read() else { return (None, t0.elapsed().as_secs_f64()) };
        let now = t0.elapsed().as_secs_f64();
        hist.push_back((now, t));
        while hist.front().is_some_and(|(a, _)| now - a > 1.05) { hist.pop_front(); }
        let cooling = match (hist.front(), hist.len() >= 4) { (Some((a, ta)), true) if now - a >= 0.9 => (ta - t) / (now - a) >= 0.15, _ => true };
        if t <= target || !cooling || t0.elapsed() >= max { return (Some(t), now); }
        std::thread::sleep(Duration::from_millis(250));
    }
}

/// Temperature sensor of a whole disk (`nvme0n1`, `sda`): the NVMe composite temperature (the
/// controller's hwmon), or drivetemp's for an ATA disk. Returns (temp*_input, warning threshold °C):
/// the drive's own warning composite temperature (WCTEMP, temp1_max) - where the controller starts
/// to throttle - else its critical one minus 5, else 70 °C.
fn disk_sensor(disk: &str) -> Option<(std::path::PathBuf, f64)> {
    if disk.is_empty() || disk.contains('/') || disk.starts_with('.') { return None; }
    let dev = std::path::Path::new("/sys/block").join(disk).join("device");
    let mut dirs: Vec<std::path::PathBuf> = Vec::new();
    for base in [dev.clone(), dev.join("hwmon")] {
        for e in std::fs::read_dir(&base).into_iter().flatten().flatten() {
            if e.file_name().to_string_lossy().starts_with("hwmon") && e.path().join("temp1_input").is_file() { dirs.push(e.path()); }
        }
    }
    dirs.sort();
    let d = dirs.into_iter().next()?;
    let milli = |f: &str| std::fs::read_to_string(d.join(f)).ok()?.trim().parse::<f64>().ok().map(|v| v / 1000.0).filter(|v| (40.0..=110.0).contains(v));
    let warn = milli("temp1_max").or_else(|| milli("temp1_crit").map(|c| c - 5.0)).unwrap_or(70.0);
    Some((d.join("temp1_input"), warn))
}

/// A disk's temperature in °C (None without a sensor).
/// Bytes written to a whole disk since boot (`/sys/block/<disk>/stat`, sectors written x 512).
pub fn disk_written_bytes(disk: &str) -> Option<u64> {
    parse_block_stat_written(&std::fs::read_to_string(format!("/sys/block/{disk}/stat")).ok()?)
}

/// Sectors written (7th field) x 512 of a block device's stat line.
pub fn parse_block_stat_written(text: &str) -> Option<u64> { text.split_whitespace().nth(6)?.parse::<u64>().ok().map(|s| s * 512) }

pub fn disk_temp_c(disk: &str) -> Option<f64> {
    let (p, _) = disk_sensor(disk)?;
    let v: f64 = std::fs::read_to_string(p).ok()?.trim().parse().ok()?;
    Some(v / 1000.0).filter(|t| (-20.0..150.0).contains(t))
}

/// The temperature at which the disk starts to protect itself (see `disk_sensor`).
pub fn disk_temp_warn(disk: &str) -> Option<f64> { disk_sensor(disk).map(|s| s.1) }

/// CPUs the firmware is forcing idle right now through the ACPI processor aggregator (acpi_pad,
/// `ACPI000C`): on a platform request (_PUR) it parks CPUs in a forced-idle loop the scheduler does
/// not see as busy. A run measured during it reads as a knob that lost clock or throughput. None =
/// no such device. `idlecpus` is a hex CPU mask ("00000000,0000000f" = 4 CPUs).
pub fn forced_idle_cpus() -> Option<u32> {
    for dir in ["/sys/bus/platform/drivers/processor_aggregator", "/sys/bus/acpi/drivers/processor_aggregator", "/sys/bus/acpi/drivers/acpi_pad"] {
        for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
            let Ok(s) = std::fs::read_to_string(e.path().join("idlecpus")) else { continue };
            return Some(parse_cpumask(&s));
        }
    }
    None
}

fn parse_cpumask(s: &str) -> u32 { s.trim().chars().filter_map(|c| c.to_digit(16)).map(|d| d.count_ones()).sum() }

/// Kernel-side samplers that wake every CPU from kernel timers - invisible to the run's CPU meter,
/// which counts user-space programs only. CoreFreq's driver samples while its daemon holds it.
pub fn kernel_samplers() -> Vec<String> {
    let mut v = Vec::new();
    let refs = |m: &str| std::fs::read_to_string(format!("/sys/module/{m}/refcnt")).ok().and_then(|s| s.trim().parse::<u32>().ok()).unwrap_or(0);
    if refs("corefreqk") > 0 { v.push("CoreFreq (corefreqk is in use - stop corefreqd)".to_owned()); }
    v
}

/// Keeps every CPU busy for `dur` (a heat soak before a "hot" run).
pub fn preheat(dur: Duration) {
    let threads = std::thread::available_parallelism().map_or(1, |n| n.get());
    let hs: Vec<_> = (0..threads).map(|i| std::thread::spawn(move || { std::hint::black_box(spin_for(dur, 77 + i as u64)); })).collect();
    for h in hs { let _ = h.join(); }
}

/// What the display is doing: the requested backlight level of every panel and the DPMS state of every
/// internal connector.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct DisplayState { pub backlight: Vec<(String, String)>, pub power: Vec<(String, String)> }

/// What a changed display does to the runs after it (`DisplayState::change`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DisplayChange { None, Brightness, Power }

impl DisplayState {
    /// A panel that went off or on moves the package power also on AC (the iGPU's display engine): 4.2 W of
    /// 22 W on an idle Legion, where 80 % against 10 % brightness moved it by 0.05 W (28 Dec 2026).
    pub fn change(&self, now: &DisplayState) -> DisplayChange {
        if self.power != now.power { DisplayChange::Power } else if self.backlight != now.backlight { DisplayChange::Brightness } else { DisplayChange::None }
    }
    pub fn to_json(&self) -> serde_json::Value {
        let map = |v: &[(String, String)]| v.iter().map(|(k, x)| (k.clone(), serde_json::json!(x))).collect::<serde_json::Map<_, _>>();
        serde_json::json!({"backlight": map(&self.backlight), "power": map(&self.power)})
    }
}

pub fn display_state() -> DisplayState { display_state_in(std::path::Path::new("/sys/class")) }

/// `brightness`, not `actual_brightness`: the panel's own power saving (ABM), which a calibration tries as a
/// knob, and the hardware's rounding move the actual level without anyone touching the brightness.
fn display_state_in(class: &std::path::Path) -> DisplayState {
    let rd = |p: std::path::PathBuf| std::fs::read_to_string(p).ok().map(|s| s.trim().to_owned());
    let list = |dir: &str| std::fs::read_dir(class.join(dir)).into_iter().flatten().flatten().map(|e| (e.file_name().to_string_lossy().into_owned(), e.path()));
    let mut d = DisplayState {
        backlight: list("backlight").filter_map(|(n, p)| Some((n, rd(p.join("brightness"))?))).collect(),
        power: list("drm").filter(|(n, _)| n.contains("-eDP-") || n.contains("-LVDS-") || n.contains("-DSI-")).filter_map(|(n, p)| Some((n, rd(p.join("dpms"))?))).collect(),
    };
    d.backlight.sort();
    d.power.sort();
    d
}

/// One battery reading: (seconds since `t0`, watts discharged).
pub type BatSample = (f64, f64);

/// Update period of the firmware's discharge reading (s): the median spacing of its changes. The
/// EC refreshes `power_now` far more slowly than anyone reads it (0.5-5 s), so a 2 s window
/// polled every 250 ms held one or two real readings - one of them often from the run before.
/// None = no change seen (a flat reading: the caller assumes a slow cadence).
pub fn cadence_of(samples: &[BatSample]) -> Option<f64> {
    let mut changes: Vec<f64> = Vec::new();
    for w in samples.windows(2) { if (w[1].1 - w[0].1).abs() > 1e-6 { changes.push(w[1].0); } }
    if changes.len() < 3 { return None; }
    let mut gaps: Vec<f64> = changes.windows(2).map(|w| w[1] - w[0]).collect();
    crate::calib::median(&mut gaps).map(|g| g.clamp(0.1, 15.0))
}

/// Mean of the readings that arrived as fresh updates, skipping the first `skip` updates (they
/// may straddle the knob change). None without at least one counted update.
pub fn mean_of_updates(samples: &[BatSample], skip: usize) -> Option<f64> {
    let mut ups: Vec<f64> = Vec::new();
    for w in samples.windows(2) { if (w[1].1 - w[0].1).abs() > 1e-6 { ups.push(w[1].1); } }
    let used: Vec<f64> = ups.into_iter().skip(skip).collect();
    if used.is_empty() { return None; }
    Some(used.iter().sum::<f64>() / used.len() as f64)
}

/// Measures the battery reading's update period (s) on a quiet machine, sampling for at most `max`.
pub fn battery_cadence(max: Duration) -> Option<f64> {
    let t0 = Instant::now();
    let mut v: Vec<BatSample> = Vec::new();
    while t0.elapsed() < max {
        v.push((t0.elapsed().as_secs_f64(), battery_uw()? / 1e6));
        if let Some(c) = cadence_of(&v) { if v.len() > 8 && t0.elapsed().as_secs_f64() > 4.0 * c + 0.5 { return Some(c); } }
        std::thread::sleep(Duration::from_millis(50));
    }
    cadence_of(&v)
}

/// Idle watts on battery: waits for fresh updates of the reading (the first one is dropped: it
/// may average over the knob change) and averages at least three of them, and at least `dur`.
pub fn idle_w_battery(dur: Duration, period: f64) -> Option<f64> {
    let t0 = Instant::now();
    let need = Duration::from_secs_f64((4.2 * period).max(dur.as_secs_f64()) + 0.3);
    let cap = need + Duration::from_secs_f64(3.0 * period + 1.0);
    let mut v: Vec<BatSample> = Vec::new();
    let poll = Duration::from_millis(((period * 1000.0 / 8.0) as u64).clamp(40, 250));
    loop {
        v.push((t0.elapsed().as_secs_f64(), battery_uw()? / 1e6));
        let ups = v.windows(2).filter(|w| (w[1].1 - w[0].1).abs() > 1e-6).count();
        if (t0.elapsed() >= need && ups >= 4) || t0.elapsed() >= cap { break; }
        std::thread::sleep(poll);
    }
    // A reading that never changed (EC holds it, or a perfectly flat load): its plain mean.
    mean_of_updates(&v, 1).or_else(|| (!v.is_empty()).then(|| v.iter().map(|x| x.1).sum::<f64>() / v.len() as f64))
}

/// Default: keep the rest of the system's caches intact. Explicit cold-cache runs can
/// opt in with CENTURION_COLD_CACHE=1; do not perturb unrelated workloads silently.
pub fn settle() {
    if std::env::var_os("CENTURION_COLD_CACHE").as_deref() == Some(std::ffi::OsStr::new("1")) {
        unsafe { libc::sync(); }
        let _ = std::fs::write("/proc/sys/vm/drop_caches", "3");
        let _ = std::fs::write("/proc/sys/vm/compact_memory", "1");
    }
    std::thread::sleep(Duration::from_millis(500));
}

// ── load phase ─────────────────────────────────────────────────────────────

pub fn meminfo_kb(field: &str) -> Option<u64> {
    std::fs::read_to_string("/proc/meminfo").ok()?.lines()
        .find_map(|l| l.strip_prefix(field)?.trim().trim_end_matches("kB").trim().parse().ok())
}

/// Direct-reclaim stall and OOM-kill counters of one `/proc/vmstat` read.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VmCounters { pub allocstall: u64, pub oom_kill: u64 }

/// The kernel's allocation-stall counters: one total on old kernels, one per zone since 4.9.
const ALLOCSTALL_NAMES: [&str; 6] = ["allocstall", "allocstall_dma", "allocstall_dma32", "allocstall_normal", "allocstall_movable", "allocstall_device"];

/// Both counters from one `/proc/vmstat` text. A missing or unreadable field is an error, never 0:
/// a 0 read before a run turned every earlier OOM kill into one of this run's.
pub fn parse_vm_counters(text: &str) -> Result<VmCounters, String> {
    let (mut stall, mut oom) = (None::<u64>, None::<u64>);
    for l in text.lines() {
        let mut it = l.split_whitespace();
        let (Some(name), Some(v)) = (it.next(), it.next()) else { continue };
        let known_stall = ALLOCSTALL_NAMES.contains(&name);
        if !known_stall && name != "oom_kill" { continue; }
        let v: u64 = v.parse().map_err(|_| format!("/proc/vmstat: {name} is not a number"))?;
        if known_stall { stall = Some(stall.unwrap_or(0).checked_add(v).ok_or("/proc/vmstat: allocstall overflow")?); } else { oom = Some(v); }
    }
    Ok(VmCounters { allocstall: stall.ok_or("/proc/vmstat has no allocstall counter")?, oom_kill: oom.ok_or("/proc/vmstat has no oom_kill counter")? })
}

pub fn vm_counters() -> Result<VmCounters, String> {
    parse_vm_counters(&std::fs::read_to_string("/proc/vmstat").map_err(|e| format!("/proc/vmstat: {e}"))?)
}

/// What the OOM counter says about a run: no kill, a kill, or unknown (a read failed, or the counter
/// went backwards). Unknown is never read as "no kill".
#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub enum Oom { #[default] None, Killed, Unknown }

/// OOM verdict and stall count between two counter reads (stalls None when unknown).
pub fn vm_delta(a: &Result<VmCounters, String>, b: &Result<VmCounters, String>) -> (Oom, Option<u64>) {
    match (a, b) {
        (Ok(a), Ok(b)) => {
            let oom = match b.oom_kill.checked_sub(a.oom_kill) { Some(0) => Oom::None, Some(_) => Oom::Killed, None => Oom::Unknown };
            (oom, b.allocstall.checked_sub(a.allocstall))
        }
        _ => (Oom::Unknown, None),
    }
}

/// The ballast child (`centurion-calibrate __ballast <MiB> <threads> <floor MiB> [perforate]`):
/// fills anonymous memory in 64 MiB blocks until it holds <MiB> or MemAvailable falls to
/// <floor>, prints "ready <MiB held>", then keeps re-faulting one block after another
/// (continuous reclaim / compaction / fault work) and runs <threads> integer spinners.
/// `perforate` = 1: every 4th block is small pages with every other page freed again - free
/// memory with no free 2 MiB block in it, re-made now and then because compaction heals it:
/// what huge-page allocation (THP defrag, khugepaged, compaction knobs) meets on a machine
/// that has been up for days. It is the OOM killer's first choice (oom_score_adj 1000) and
/// dies with its parent.
pub fn ballast_main(target_mib: usize, threads: usize, floor_mib: u64, perforate: bool) -> ! {
    unsafe { libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL); }
    let _ = std::fs::write("/proc/self/oom_score_adj", "1000");
    const BLOCK: usize = 64 * MIB;
    let holey = |k: usize| perforate && k % 4 == 3;
    let fill = |k: usize| -> Option<&'static mut [u8]> {
        let b = anon(BLOCK)?;
        if holey(k) { unsafe { libc::madvise(b.as_mut_ptr() as *mut libc::c_void, BLOCK, libc::MADV_NOHUGEPAGE); } }
        for i in (0..BLOCK).step_by(4096) { b[i] = 1; }
        if holey(k) {
            for i in (0..BLOCK).step_by(8192) { unsafe { libc::madvise(b.as_mut_ptr().add(i) as *mut libc::c_void, 4096, libc::MADV_DONTNEED); } }
        }
        Some(b)
    };
    let mut blocks: Vec<&'static mut [u8]> = Vec::new();
    while blocks.len() * 64 < target_mib {
        if meminfo_kb("MemAvailable:").map_or(true, |kb| kb / 1024 <= floor_mib) { break; }
        let Some(b) = fill(blocks.len()) else { break };
        blocks.push(b);
    }
    let held: usize = (0..blocks.len()).map(|k| if holey(k) { 32 } else { 64 }).sum();
    println!("ready {held}");
    let _ = std::io::stdout().flush();
    for t in 0..threads {
        std::thread::spawn(move || {
            let mut x = 0x9E37_79B9u64 ^ t as u64;
            loop { for _ in 0..1_000_000 { x ^= x << 13; x ^= x >> 7; x ^= x << 17; } std::hint::black_box(x); }
        });
    }
    let (mut i, mut h) = (0usize, 0usize);
    loop {
        let n = blocks.len();
        if n > 0 {
            // Plain blocks churn every tick; a perforated one is re-made every 8th.
            let k = if perforate && i % 8 == 7 && n >= 4 { h += 1; ((h - 1) % (n / 4)) * 4 + 3 }
                    else { let mut k = i % n; while holey(k) && n > 1 { i += 1; k = i % n; } k };
            unmap(blocks[k]);
            match fill(k) { Some(b) => blocks[k] = b, None => { blocks.swap_remove(k); } }
            i += 1;
        }
        std::thread::sleep(Duration::from_millis(40));
    }
}

/// CPU package watts over a closure's run (RAPL), and its result.
pub fn with_pkg_power<T>(f: impl FnOnce() -> T) -> (T, Option<f64>) { Rapl::new().watts(f) }

// ── CPU / scheduler ───────────────────────────────────────────────────────────

fn spin(iters: u64, seed: u64) -> u64 {
    let mut x = seed | 1;
    for _ in 0..iters { x ^= x << 13; x ^= x >> 7; x ^= x << 17; }
    x
}

/// Work of one thread for `dur`: (iterations, seconds actually spent).
fn spin_for(dur: Duration, seed: u64) -> (u64, f64) {
    let (t0, mut n) = (Instant::now(), 0u64);
    while t0.elapsed() < dur { std::hint::black_box(spin(200_000, n ^ seed)); n += 200_000; }
    (n, t0.elapsed().as_secs_f64())
}

/// Integer work per second on one thread: 4 fresh threads one after another, so the
/// result is what a new thread typically gets (placement by the scheduler's core
/// ranking) rather than wherever the calibrator's own thread happened to sit.
pub fn cpu_single(dur: Duration) -> f64 {
    let (mut n, mut secs) = (0u64, 0.0);
    for i in 0..4u64 {
        let (a, b) = std::thread::spawn(move || spin_for(dur / 4, i)).join().unwrap_or((0, 0.0));
        n += a; secs += b;
    }
    if secs > 0.0 { n as f64 / secs } else { 0.0 }
}

/// Integer work per second on every logical CPU, and work per joule (RAPL).
pub fn cpu_multi(dur: Duration) -> (f64, Option<f64>) {
    let threads = std::thread::available_parallelism().map_or(1, |n| n.get());
    let (total, w) = with_pkg_power(|| {
        // Each thread's own rate: threads start a little apart and overrun `dur` by up to one chunk.
        let hs: Vec<_> = (0..threads).map(|i| std::thread::spawn(move || {
            let (n, secs) = spin_for(dur, i as u64);
            if secs > 0.0 { n as f64 / secs } else { 0.0 }
        })).collect();
        hs.into_iter().map(|h| h.join().unwrap_or(0.0)).sum::<f64>()
    });
    let rate = total;
    (rate, w.filter(|w| *w > 0.0).map(|w| rate / w))
}

/// Round trip p99 (µs) of two threads waking each other through pipes:
/// scheduler wake-up + context-switch latency. 4 bursts, each with a fresh pair:
/// whether a pair lands on one core, two cores of a CCD or two CCDs changes the
/// latency several-fold, and one placement must not decide the whole run. The
/// first rounds of a burst (threads starting up) are not counted.
pub fn pingpong_p99_us(rounds: usize) -> Option<f64> {
    let mut lat = TailPool { samples: Vec::with_capacity(rounds), ..Default::default() };
    for _ in 0..4 {
        let burst = std::thread::spawn(move || pingpong_burst(rounds / 4 + 8)).join().ok().flatten()?;
        lat.push(burst.into_iter().skip(8).collect());
    }
    lat.tail()
}

fn pingpong_burst(rounds: usize) -> Option<Vec<f64>> {
    let mut a = [0i32; 2];
    let mut b = [0i32; 2];
    unsafe { if libc::pipe(a.as_mut_ptr()) != 0 || libc::pipe(b.as_mut_ptr()) != 0 { return None; } }
    let (ar, aw, br, bw) = (a[0], a[1], b[0], b[1]);
    let echo = std::thread::spawn(move || {
        let mut c = [0u8; 1];
        for _ in 0..rounds {
            if unsafe { libc::read(ar, c.as_mut_ptr() as *mut libc::c_void, 1) } != 1 { break; }
            if unsafe { libc::write(bw, c.as_ptr() as *const libc::c_void, 1) } != 1 { break; }
        }
    });
    let mut lat = Vec::with_capacity(rounds);
    let c = [1u8; 1];
    let mut r = [0u8; 1];
    for _ in 0..rounds {
        let t = Instant::now();
        if unsafe { libc::write(aw, c.as_ptr() as *const libc::c_void, 1) } != 1 { break; }
        if unsafe { libc::read(br, r.as_mut_ptr() as *mut libc::c_void, 1) } != 1 { break; }
        lat.push(t.elapsed().as_nanos() as f64 / 1000.0);
    }
    let _ = echo.join();
    unsafe { for fd in [ar, aw, br, bw] { libc::close(fd); } }
    Some(lat)
}

fn mono_ns() -> i64 {
    let mut ts = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut ts); }
    ts.tv_sec * 1_000_000_000 + ts.tv_nsec
}

/// Work of one frame: fixed (never scaled to the clock), so a core that is still ramping up
/// takes visibly longer. About 0.3 ms at 5 GHz.
const FRAME_WORK: u64 = 250_000;
const FRAME_NS: i64 = 4_000_000;

fn sleep_until(ns: i64) {
    let t = libc::timespec { tv_sec: (ns / 1_000_000_000) as libc::time_t, tv_nsec: (ns % 1_000_000_000) as libc::c_long };
    unsafe { libc::clock_nanosleep(libc::CLOCK_MONOTONIC, libc::TIMER_ABSTIME, &t, std::ptr::null_mut()); }
}

/// Fixed work over a working set: `iters` of integer work, then one pass over `buf`.
fn work(iters: u64, seed: u64, buf: &[u8]) -> u64 {
    let mut acc = spin(iters, seed);
    for j in (0..buf.len()).step_by(64) { acc = acc.wrapping_add(unsafe { std::ptr::read_volatile(buf.as_ptr().add(j)) } as u64); }
    acc
}

/// One thread's 240 Hz frame loop for `dur`: deadline -> work done, µs per frame. A missed
/// deadline is recorded and the loop re-aligns to the next period.
fn frame_part(dur: Duration, seed: u64) -> Vec<f64> {
    let buf = vec![1u8; 256 * 1024];
    let mut v = Vec::with_capacity(256);
    let mut next = mono_ns() + FRAME_NS;
    let end = next + dur.as_nanos() as i64;
    let mut acc = seed;
    while next < end {
        sleep_until(next);
        acc = work(FRAME_WORK, acc, &buf);
        let done = mono_ns();
        v.push((done - next).max(0) as f64 / 1000.0);
        next += FRAME_NS;
        if done >= next { next += ((done - next) / FRAME_NS + 1) * FRAME_NS; }
    }
    std::hint::black_box(acc);
    v
}

/// Burst response (µs): a thread wakes every 4 ms (240 Hz) on an absolute deadline, runs a
/// fixed piece of work over a 256 KiB working set and records deadline -> work done. That is
/// what a compositor or a light game thread meets: timer wake-up, C-state exit and how fast
/// the clock comes up for a short burst after idling (EPP, boost, idle governor, wake-up
/// latency QoS). Returns (tail, median): the tail is the stutter, the median the typical
/// response - it moves with the clock a mostly idle core is given, at a fraction of the
/// tail's noise. The tail is optional when evidence is insufficient. Three fresh threads
/// one after another, so one placement does not decide the run.
pub fn frame_us(dur: Duration) -> Option<(Option<f64>, f64)> {
    let mut all = TailPool { samples: Vec::with_capacity(512), ..Default::default() };
    for i in 0..3u64 {
        all.push(std::thread::spawn(move || frame_part(dur / 3, i)).join().unwrap_or_default());
    }
    all.stats().map(|(median, tail)| (tail, median))
}

pub fn frame_tail_us(dur: Duration) -> Option<f64> { frame_us(dur).and_then(|x| x.0) }

static UNIT: std::sync::OnceLock<u64> = std::sync::OnceLock::new();

/// `spin` iterations one core does per millisecond at its full clock: the best of 12 short
/// windows after a warm-up, measured once per process. centurion-calibrate calls it before it
/// touches any knob, so the game loop's and the jobs' work is the same in every run of a
/// session (work that scaled with the clock would hide exactly what EPP and boost change).
pub fn unit() -> u64 {
    *UNIT.get_or_init(|| {
        std::hint::black_box(spin_for(Duration::from_millis(60), 1));
        let mut best = 0.0f64;
        for i in 0..12u64 {
            let (n, secs) = spin_for(Duration::from_millis(8), i);
            if secs > 0.0 { best = best.max(n as f64 / secs); }
        }
        ((best / 1000.0) as u64).max(50_000)
    })
}

const GAME_NS: i64 = 8_000_000;
const GAME_WORKERS: usize = 3;

/// Frame gate of the game loop: (frame number, workers finished, stop).
struct Gate { m: std::sync::Mutex<(u64, usize, bool)>, go: std::sync::Condvar, done: std::sync::Condvar }

/// One thread set running gated 125 Hz frames for `dur`: on every deadline the calling thread
/// opens the gate, does `main()`, waits until each of the GAME_WORKERS job threads has done
/// its `job()` once, and records deadline -> all done (ms). The first `skip` frames start the
/// threads up (and fill their caches) and are not counted; a missed deadline is recorded and
/// the loop re-aligns to the next period.
fn gated_frames<M: FnMut(), J: FnMut() + Send + 'static>(dur: Duration, skip: u64, mut main: M, mk_job: impl Fn(usize) -> J) -> Vec<f64> {
    let gate = Arc::new(Gate { m: std::sync::Mutex::new((0, 0, false)), go: std::sync::Condvar::new(), done: std::sync::Condvar::new() });
    let workers: Vec<_> = (0..GAME_WORKERS).map(|w| {
        let g = gate.clone();
        let mut job = mk_job(w);
        std::thread::spawn(move || {
            let mut seen = 0u64;
            loop {
                {
                    let mut st = g.m.lock().unwrap();
                    while st.0 == seen && !st.2 { st = g.go.wait(st).unwrap(); }
                    if st.2 { break; }
                    seen = st.0;
                }
                job();
                let mut st = g.m.lock().unwrap();
                st.1 += 1;
                g.done.notify_one();
            }
        })
    }).collect();
    let mut v = Vec::with_capacity(64);
    let mut next = mono_ns() + GAME_NS;
    let end = next + dur.as_nanos() as i64;
    let mut frame = 0u64;
    while next < end {
        sleep_until(next);
        frame += 1;
        { let mut st = gate.m.lock().unwrap(); st.0 = frame; st.1 = 0; gate.go.notify_all(); }
        main();
        { let mut st = gate.m.lock().unwrap(); while st.1 < GAME_WORKERS { st = gate.done.wait(st).unwrap(); } }
        let done = mono_ns();
        if frame > skip { v.push((done - next).max(0) as f64 / 1e6); }
        next += GAME_NS;
        if done >= next { next += ((done - next) / GAME_NS + 1) * GAME_NS; }
    }
    { let mut st = gate.m.lock().unwrap(); st.2 = true; gate.go.notify_all(); }
    for h in workers { let _ = h.join(); }
    v
}

/// EEVDF slice (µs) the game and cache loops request for their own threads (0 = default): how
/// centurion-calibrate measures the launch block's `slice_us` without touching the rest of the system.
pub static PROBE_SLICE_US: AtomicU64 = AtomicU64::new(0);

/// Requests PROBE_SLICE_US for the calling probe thread; the job threads it spawns inherit it.
fn probe_slice() {
    let us = PROBE_SLICE_US.load(Ordering::SeqCst);
    if us > 0 { let _ = crate::tune::set_thread_slice_us(us); }
}

fn game_part(dur: Duration, seed: u64, unit: u64) -> Vec<f64> {
    probe_slice();
    let buf = vec![1u8; 1024 * 1024];
    let mut acc = seed;
    let v = gated_frames(dur, 2, || { acc = work(unit * 48 / 10, acc, &buf); }, |w| {  // 4.8 ms at full clock: the 60 % busy main thread
        // The job's working set is first touched by its own thread.
        let (mut buf, mut acc): (Option<Vec<u8>>, u64) = (None, seed ^ (w as u64 + 1));
        move || {
            let b = buf.get_or_insert_with(|| vec![1u8; 256 * 1024]);
            acc = work(unit * 24 / 10, acc, b);  // 2.4 ms at full clock: a 30 % busy job thread
            std::hint::black_box(acc);
        }
    });
    std::hint::black_box(acc);
    v
}

/// What `game_loop` measured: typical frame time and its tail (ms), frame pacing (µs) and the
/// CPU package power the loop drew (RAPL; None without it).
pub struct Game { pub med_ms: f64, pub tail_ms: Option<f64>, pub jitter_us: f64, pub watts: Option<f64> }

/// Frame pacing (µs): the mean change of the frame time from one frame to the next, inside each
/// thread set. The tail is the mean of the five worst frames of a window; this figure uses every
/// frame, so it carries the same stutter at a fraction of the noise.
fn pacing_us(parts: &[Vec<f64>]) -> Option<f64> {
    let (mut s, mut n) = (0.0f64, 0usize);
    for p in parts { for w in p.windows(2) { s += (w[1] - w[0]).abs(); n += 1; } }
    (n > 0).then(|| (s / n as f64 * 1000.0).max(1.0))
}

/// Game loop: a 125 Hz frame whose main thread is about 60 % busy (4.8 ms of fixed work
/// over a 1 MiB working set) and hands a 2.4 ms job to each of three worker threads at the
/// start of every frame; the frame ends when the main thread and all jobs are done. That is
/// the load a CPU-bound game puts on the machine and the one the light frame loop (7 % busy)
/// and the sustained spins (100 % busy, one thread or all) both miss: cores that are busy but
/// never saturated, where EPP, per-core EPP boost (it acts on cores more than half busy), core
/// boost, idle states and wake-up placement of the job threads decide the frame time. The
/// work per frame is fixed, so the package power over the loop is the cost of those frames:
/// a setting that buys the same frames with fewer watts shows up there. Three fresh thread
/// sets one after another.
pub fn game_loop(dur: Duration) -> Option<Game> {
    let unit = unit();
    let (parts, watts) = with_pkg_power(|| (0..3u64).map(|i| {
        std::thread::spawn(move || game_part(dur / 3, 0x6A3E + i, unit)).join().unwrap_or_default()
    }).collect::<Vec<Vec<f64>>>());
    let jitter_us = pacing_us(&parts)?;
    let mut all = TailPool::default();
    for part in parts { all.push(part); }
    let (med_ms, tail_ms) = all.stats()?;
    Some(Game { med_ms, tail_ms, jitter_us, watts: watts.filter(|w| *w > 0.0) })
}

// ── cache-bound game loop ─────────────────────────────────────────────────────

/// A working set walked by dependent loads: one 4-byte link in every 64-byte line, all lines on
/// one random cycle - a prefetcher cannot follow it, and every line is visited before any is
/// visited again, so the set's whole size has to stay cached. Read-only once built: threads on
/// one L3 share its lines, threads on another L3 need their own copy of them.
struct Chain { p: *mut u8, len: usize, lines: u32 }
unsafe impl Send for Chain {}
unsafe impl Sync for Chain {}
impl Drop for Chain { fn drop(&mut self) { unsafe { libc::munmap(self.p as *mut libc::c_void, self.len); } } }

impl Chain {
    fn new(bytes: usize, seed: u64) -> Option<Chain> {
        let n = bytes / 64;
        if n < 1024 || n > u32::MAX as usize { return None; }
        let m = anon(bytes)?;
        let p = m.as_mut_ptr();
        let mut x = seed | 1;
        let mut rnd = || { x ^= x << 13; x ^= x >> 7; x ^= x << 17; x };
        let mut perm: Vec<u32> = (0..n as u32).collect();
        for i in (1..n).rev() { let j = (rnd() % i as u64) as usize; perm.swap(i, j); }
        for i in 0..n { unsafe { (p.add(perm[i] as usize * 64) as *mut u32).write(perm[(i + 1) % n]); } }
        Some(Chain { p, len: bytes, lines: n as u32 })
    }
    #[inline]
    fn walk(&self, mut at: u32, steps: u64) -> u32 {
        for _ in 0..steps { at = unsafe { std::ptr::read_volatile(self.p.add(at as usize * 64) as *const u32) }; }
        at
    }
}

/// Working set of the cache-bound loop: half the largest L3 of this machine (8..64 MiB). On a
/// V-Cache part (96 + 32 MiB) that is 48 MiB: inside the V-Cache die's L3, more than the
/// frequency die's; with equal L3s it fits either, and a thread on the other one still has to
/// fetch everything again.
pub fn cache_set_bytes() -> usize {
    let l3 = crate::tune::ccx_groups().iter().map(|g| g.l3_kib).max().unwrap_or(0) as usize * 1024;
    (if l3 == 0 { 16 * MIB } else { l3 / 2 }).clamp(8 * MIB, 64 * MIB) / MIB * MIB
}

fn pin(cpus: &[usize]) {
    if cpus.is_empty() { return; }
    unsafe {
        let mut set: libc::cpu_set_t = std::mem::zeroed();
        for &c in cpus { if c < libc::CPU_SETSIZE as usize { libc::CPU_SET(c, &mut set); } }
        libc::sched_setaffinity(0, std::mem::size_of::<libc::cpu_set_t>(), &set);
    }
}

static CACHE_UNIT: std::sync::OnceLock<u64> = std::sync::OnceLock::new();

/// Dependent loads per millisecond over the cache set where it fits best: one thread pinned to
/// each L3 domain in turn walks a full lap (the set is then in that domain's caches) and times
/// six further stretches; the best stretch of the best domain counts. Measured once per
/// process - centurion-calibrate calls it before it touches any knob - so the cache-bound loop's
/// work per frame is the same in every run of a session. 0 = no memory for the set.
pub fn cache_unit() -> u64 {
    *CACHE_UNIT.get_or_init(|| {
        let Some(chain) = Chain::new(cache_set_bytes(), 0xC0FFEE).map(Arc::new) else { return 0 };
        let mut domains: Vec<Vec<usize>> = crate::tune::ccx_groups().into_iter().map(|g| g.cpus).collect();
        if domains.is_empty() { domains.push(Vec::new()); }
        let mut best = 0.0f64;
        for cpus in domains {
            let c = chain.clone();
            let r = std::thread::spawn(move || {
                pin(&cpus);
                let n = c.lines as u64;
                let mut at = c.walk(0, n);
                let mut best = 0.0f64;
                for _ in 0..6 {
                    let t = Instant::now();
                    at = c.walk(at, n / 8);
                    let secs = t.elapsed().as_secs_f64();
                    if secs > 0.0 { best = best.max((n / 8) as f64 / secs); }
                }
                std::hint::black_box(at);
                best
            }).join().unwrap_or(0.0);
            best = best.max(r);
        }
        ((best / 1000.0) as u64).max(1000)
    })
}

fn cache_part(dur: Duration, seed: u64, unit: u64, chain: Arc<Chain>) -> Vec<f64> {
    probe_slice();
    let n = chain.lines as u64;
    // Four walkers a quarter lap apart (another offset per thread set).
    let start = |k: u64| ((n / 4 * k + n / 16 * seed) % n) as u32;
    let mut at = start(0);
    let c = chain.clone();
    let v = gated_frames(dur, 3, || { at = c.walk(at, unit * 24 / 10); }, |w| {  // 2.4 ms where the set is cached
        let (c, mut at) = (chain.clone(), start(w as u64 + 1));
        move || { at = c.walk(at, unit * 12 / 10); std::hint::black_box(at); }  // 1.2 ms
    });
    std::hint::black_box(at);
    v
}

/// Cache-bound game loop (ms): the game loop's frame - 125 Hz, a main thread and three job
/// threads - but the work is dependent loads over one shared set of half the largest L3
/// (`cache_set_bytes`), the fixed count sized where the set is cached (`cache_unit`: 2.4 ms for
/// the main thread, 1.2 ms per job). The game loop and every other CPU probe work inside L2,
/// so they could not tell a 96 MiB V-Cache die from a 32 MiB frequency die except by its
/// clock, and a spin loop always prefers the clock. Here the frame time is what a game's
/// simulation or draw-call thread pays for where its threads sit: all four on the L3 that
/// holds the set, on the smaller L3, split over two L3s that each have to hold it, or freshly
/// migrated. That is the ground the cache-aware scheduler knobs (LLC balancing and its
/// tolerances), the V-Cache preference, preferred-core ranking, wake-up placement, buddy and
/// migration-cost settings, workqueue scope and THP (the set is a plain heap) act on.
/// Returns (median frame time, optional tail). Three fresh thread sets over one freshly built set.
pub fn cache_loop(dur: Duration) -> Option<(f64, Option<f64>)> {
    let unit = cache_unit();
    if unit == 0 { return None; }
    let chain = Arc::new(Chain::new(cache_set_bytes(), 0x5EED_CAFE)?);
    let mut all = TailPool::default();
    for i in 0..3u64 {
        let c = chain.clone();
        all.push(std::thread::spawn(move || cache_part(dur / 3, i, unit, c)).join().unwrap_or_default());
    }
    all.stats()
}

/// What `contended` measured: all-thread work per second, work per joule (RAPL) and the
/// frame loop's tail (µs) while every CPU was taken.
pub struct Contended { pub rate: f64, pub eff: Option<f64>, pub frame_tail: Option<f64> }

/// Every CPU taken: 1.5 runnable threads per logical CPU spin over a small working set
/// while the 240 Hz frame loop runs next to them. The spinners' total is the all-thread work
/// figure (and, with RAPL, work per joule); the frame loop's tail is what an interactive
/// thread gets when it has to preempt its way onto a CPU - the only place where the
/// scheduler knobs (slice, preemption, wake-up placement, migration cost, BORE) act at all:
/// on a machine with free CPUs they have nothing to decide.
pub fn contended(dur: Duration) -> Contended {
    let cpus = std::thread::available_parallelism().map_or(1, |n| n.get());
    let threads = cpus + cpus / 2;
    let ((rate, parts), w) = with_pkg_power(|| {
        let hogs: Vec<_> = (0..threads).map(|i| std::thread::spawn(move || {
            let buf = vec![1u8; 128 * 1024];
            let (t0, mut n, mut acc) = (Instant::now(), 0u64, i as u64);
            while t0.elapsed() < dur { acc = work(100_000, acc ^ n, &buf); n += 100_000; }
            std::hint::black_box(acc);
            let secs = t0.elapsed().as_secs_f64();
            if secs > 0.0 { n as f64 / secs } else { 0.0 }
        })).collect();
        let parts: Vec<_> = (0..2u64).map(|i| {
            std::thread::spawn(move || frame_part(dur / 2, 0xB5 + i)).join().unwrap_or_default()
        }).collect();
        (hogs.into_iter().map(|h| h.join().unwrap_or(0.0)).sum::<f64>(), parts)
    });
    let mut all = TailPool::default();
    for part in parts { all.push(part); }
    Contended { rate, eff: w.filter(|w| *w > 0.0).map(|w| rate / w), frame_tail: all.tail() }
}

/// Short processes while every CPU is taken, the ground BORE acts on: 1.5 spinning threads per CPU
/// have long bursts (BORE penalises them), 4 launcher threads keep starting `exe __job` and time
/// each child from spawn to exit (a build system, a launcher tree, a shader-compile child). A
/// new process inherits its relatives' penalty (`sched_burst_inherit_type`), so the tail shows
/// whether children of a busy tree start behind the hogs or ahead of them. Returns the tail in ms.
pub fn burst_job_tail_ms(exe: &std::path::Path, dur: Duration) -> Option<f64> {
    let iters = (unit() * 2).to_string();
    let run = |exe: &std::path::Path, iters: &str| -> Option<f64> {
        let t = Instant::now();
        let ok = std::process::Command::new(exe).arg("__job").arg(iters)
            .stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null())
            .status().is_ok_and(|s| s.success());
        ok.then(|| t.elapsed().as_secs_f64() * 1e3)
    };
    run(exe, &iters)?;  // brings the binary back into the page cache
    let cpus = std::thread::available_parallelism().map_or(1, |n| n.get());
    let t0 = Instant::now();
    let hogs: Vec<_> = (0..cpus + cpus / 2).map(|i| std::thread::spawn(move || {
        let buf = vec![1u8; 128 * 1024];
        let (mut n, mut acc) = (0u64, i as u64);
        while t0.elapsed() < dur { acc = work(100_000, acc ^ n, &buf); n += 100_000; }
        std::hint::black_box(acc);
    })).collect();
    let launchers: Vec<_> = (0..4).map(|_| {
        let (exe, iters) = (exe.to_path_buf(), iters.clone());
        std::thread::spawn(move || { let mut v = Vec::new(); while t0.elapsed() < dur { if let Some(x) = run(&exe, &iters) { v.push(x); } } v })
    }).collect();
    let parts: Vec<_> = launchers.into_iter().map(|h| h.join().unwrap_or_default()).collect();
    for h in hogs { let _ = h.join(); }
    let mut all = TailPool::default();
    // The launchers overlap under the same CPU pressure; do not count their
    // effective observations as four independent time windows.
    let mut effective = 0.0_f64;
    for part in parts { effective = effective.max(all.push(part)); }
    all.effective = effective;
    all.tail()
}

/// The short job (`centurion-calibrate __job <iters>`): a fresh 8 MiB heap touched page by page,
/// then `iters` of integer work - a compiler or a shader-compile child in miniature.
pub fn job_main(iters: u64) {
    if let Some(m) = anon(8 * MIB) {
        for i in (0..m.len()).step_by(4096) { m[i] = 1; }
        std::hint::black_box(work(iters, 7, &m[..256 * 1024]));
    }
}

/// Short jobs per second: half the CPUs (2..12) each keep starting `exe __job` and waiting
/// for it. A build, a game launcher or a shader cache is thousands of processes that live a
/// few milliseconds: exec, page faults of a fresh heap, 2 ms of work on a core that was
/// idle, exit. Sustained spins see none of it - where a new task is placed, how fast its
/// core's clock comes up, what a fault costs (THP, reclaim under pressure).
pub fn jobs_per_sec(exe: &std::path::Path, dur: Duration) -> Option<f64> {
    let iters = (unit() * 2).to_string();
    let spawn = |exe: &std::path::Path, iters: &str| std::process::Command::new(exe).arg("__job").arg(iters)
        .stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null())
        .status().is_ok_and(|s| s.success());
    if !spawn(exe, &iters) { return None; }  // also brings the binary back into the page cache
    let threads = (std::thread::available_parallelism().map_or(4, |n| n.get()) / 2).clamp(2, 12);
    let t0 = Instant::now();
    let hs: Vec<_> = (0..threads).map(|_| {
        let (exe, iters) = (exe.to_path_buf(), iters.clone());
        std::thread::spawn(move || { let mut n = 0u64; while t0.elapsed() < dur { if !spawn(&exe, &iters) { break; } n += 1; } n })
    }).collect();
    let n: u64 = hs.into_iter().map(|h| h.join().unwrap_or(0)).sum();
    let secs = t0.elapsed().as_secs_f64();
    (n > 0 && secs > 0.0).then_some(n as f64 / secs)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn wake_windows_keep_their_result_without_the_copies() {
        // Recorded windows: 6 of 200 overshoots each, a pseudo-random spread with a heavier tail.
        let mut x = 0x2545_F491_4F6C_DD1Du64;
        let rec: Vec<Vec<f64>> = (0..6).map(|w| (0..200).map(|_| { x ^= x << 13; x ^= x >> 7; x ^= x << 17; 20.0 + (x % 1000) as f64 / 10.0 + if x % 97 == 0 { 300.0 + w as f64 } else { 0.0 } }).collect()).collect();
        // The old loop: copy and sort every window, pool the unsorted samples.
        let old = |adaptive: bool| {
            let (mut lat, mut windows, mut used) = (Vec::new(), Vec::new(), 0);
            for (i, part) in rec.iter().enumerate().take(if adaptive { 6 } else { 3 }) {
                windows.push({ let mut c = part.clone(); tail_mean(&mut c).unwrap_or(f64::NAN) });
                lat.extend(part.iter().copied());
                used = i + 1;
                if adaptive && i >= 3 && part.len() >= 100 && lat.len() >= 600 && tail_ci_stable(&windows, 0.12) { break; }
            }
            (tail_mean(&mut lat), used)
        };
        for adaptive in [false, true] {
            let mut used = 0;
            let (lat, sorted) = windowed_samples(adaptive, |i| { used = i + 1; rec[i].clone() });
            let (t_old, used_old) = old(adaptive);
            assert_eq!(lat.tail(), t_old, "adaptive {adaptive}");
            assert_eq!(used, used_old, "same stopping window (adaptive {adaptive})");
            assert_eq!(sorted, if adaptive { used } else { 0 }, "no window tail when nothing reads it");
        }
    }

    #[test]
    fn p99_uses_nearest_rank_for_exact_hundred_sample_windows() {
        let mut samples: Vec<f64> = (1..=100).map(f64::from).collect();
        assert_eq!(p99(&mut samples), Some(99.0));
        let mut small = vec![1.0, 2.0, 100.0];
        assert_eq!(p99(&mut small), Some(100.0));
        assert_eq!(p99(&mut []), None);
    }

    #[test]
    fn one_sort_preserves_both_frame_statistics() {
        for n in [0, 1, 2, 5, 6, 511, 512, 1001] {
            let mut v: Vec<_> = (0..n).map(|i| ((i * 43) % 79) as f64).collect();
            let expected = crate::calib::median(&mut v.clone()).zip(tail_mean(&mut v.clone()));
            assert_eq!(median_and_tail(&mut v), expected);
        }
    }

    #[test]
    fn tail_support_rejects_small_and_correlated_samples() {
        assert_eq!(tail(&mut [1.0, 2.0, 3.0, 4.0]), None);
        assert_eq!(tail(&mut [1.0; 1000]), None);
        let mut correlated = vec![10.0; 500];
        correlated.extend(vec![20.0; 500]);
        assert!(effective_samples(&correlated) < MIN_TAIL_EFFECTIVE);
        assert_eq!(tail(&mut correlated), None);
        let mut invalid = vec![10.0; 30];
        invalid[3] = f64::NAN;
        assert_eq!(tail(&mut invalid), None);
        let mut seed = 0x2545_F491_4F6C_DD1Du64;
        let mut independent: Vec<f64> = (0..1000).map(|_| {
            seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
            (seed % 10000) as f64
        }).collect();
        assert!(effective_samples(&independent) >= MIN_TAIL_EFFECTIVE);
        assert_eq!(tail(&mut independent.clone()), tail_mean(&mut independent));
    }

    #[test]
    fn pooled_tail_requires_adequate_windows_but_keeps_median() {
        let mut pool = TailPool::default();
        pool.push(vec![1.0, 4.0, 2.0, 3.0]);
        pool.push(vec![10.0; 1000]);
        assert!(!pool.supported());
        let (median, tail) = pool.stats().unwrap();
        assert_eq!(median, 10.0);
        assert_eq!(tail, None);
        let mut used = 0;
        let (pool, _) = windowed_samples(true, |_| { used += 1; vec![5.0; 200] });
        assert_eq!(used, 6, "raw count and agreeing constant windows do not justify early stopping");
        assert_eq!(pool.tail(), None);
    }

    #[test]
    fn adaptive_tail_stops_only_with_independent_agreement() {
        assert!(tail_ci_stable(&[100.0, 101.0, 99.0], 0.12));
        assert!(!tail_ci_stable(&[100.0, 101.0], 0.12));
        assert!(!tail_ci_stable(&[100.0, 10.0, 100.0], 0.12));
        assert!(!tail_ci_stable(&[f64::NAN, 100.0, 100.0], 0.12));
    }
    #[test]
    fn slc_drop_from_part_speeds() {
        assert!(!slc_drop(&[900.0; 5]), "too few parts");
        assert!(!slc_drop(&[900.0, 950.0, 880.0, 870.0, 860.0, 910.0, 890.0, 900.0]), "a steady drive");
        assert!(!slc_drop(&[900.0, 950.0, 880.0, 870.0, 860.0, 300.0, 890.0, 900.0]), "one slow part is not a drop");
        assert!(slc_drop(&[2000.0, 2100.0, 1900.0, 2000.0, 1200.0, 600.0, 580.0, 620.0]), "the cache ran out");
    }
    #[test]
    fn outside_activity_from_fixture_counters() {
        let stat = "cpu  1 2 3\nintr 1000 5 6 7\nctxt 99\nsoftirq 500 1 2\n";
        assert_eq!(parse_stat_irq(stat), 1500);
        let disk = "\
 259       0 nvme0n1 100 0 2000 10 50 0 4000 20 0 30 30 0 0 0 0
 259       1 nvme0n1p1 90 0 1800 9 40 0 3600 18 0 25 25 0 0 0 0
   8       0 sda 10 0 100 1 5 0 200 2 0 3 3 0 0 0 0
   8       1 sda1 10 0 100 1 5 0 200 2 0 3 3 0 0 0 0
   7       0 loop0 1 0 999 0 0 0 0 0 0 0 0 0 0 0 0
 253       0 dm-0 1 0 777 0 1 0 777 0 0 0 0 0 0 0 0
 179       0 mmcblk0 1 0 10 0 1 0 20 0 0 0 0 0 0 0 0
 179       1 mmcblk0p1 1 0 10 0 1 0 20 0 0 0 0 0 0 0 0
";
        assert_eq!(parse_diskstats(disk), 2000 + 4000 + 100 + 200 + 10 + 20, "whole disks only");
        let net = "Inter-|   Receive\n face |bytes packets\n    lo: 5000 10 0 0 0 0 0 0 5000 10 0 0 0 0 0 0\n  wlan0: 1000 3 0 0 0 0 0 0 300 2 0 0 0 0 0 0\n";
        assert_eq!(parse_netdev(net), 1300);
        assert_eq!(parse_self_io("rchar: 5\nread_bytes: 4096\nwrite_bytes: 8192\ncancelled_write_bytes: 0\n"), 12288);
        let a = SysCounters { irq: 1000, sectors: 0, net: 0, own_io: 0, gpu_busy: None };
        // 10 s: 30000 irq/s, 100 MB of others' disk traffic (our own 20 MB taken out), 1 MB of network.
        let b = SysCounters { irq: 301_000, sectors: 120_000_000 / 512 + 1, net: 1_000_000, own_io: 20_000_000, gpu_busy: Some(35.0) };
        let act = a.activity(&b, 10.0);
        assert!((act.irq_per_s - 30_000.0).abs() < 1e-9 && (act.disk_mb_s - 10.0).abs() < 0.01 && (act.net_mb_s - 0.1).abs() < 1e-9);
        assert_eq!(disturbances(&act, Some(10_000.0), true), ["irq", "gpu"]);
        assert_eq!(disturbances(&act, None, true), ["gpu"], "no reference runs yet: interrupts not judged");
        let busy_disk = Activity { disk_mb_s: 50.0, net_mb_s: 8.0, ..Activity::default() };
        assert_eq!(disturbances(&busy_disk, Some(1.0), true), ["disk", "net"]);
        assert_eq!(disturbances(&busy_disk, Some(1.0), false), ["net"], "the storage suite's own traffic is not a disturbance");
        assert!(disturbances(&Activity { irq_per_s: 15_000.0, ..Activity::default() }, Some(10_000.0), true).is_empty());
    }
    #[test]
    fn cpu_benches() {
        assert!(cpu_single(Duration::from_millis(100)) > 0.0);
        assert!(cpu_multi(Duration::from_millis(100)).0 > 0.0);
        assert!(pingpong_burst(58).is_some_and(|v| v.len() == 58));
        if let Some(p) = pingpong_p99_us(200) { assert!(p > 0.0); }
    }

    #[test]
    fn io_and_wake_produce_metrics() {
        let mut s = Sample::new();
        io("/tmp", 16 << 20, &mut s).unwrap();
        assert!(s[&Metric::WriteMbs] > 0.0 && s[&Metric::ReadMbs] > 0.0);
        assert!(s.get(&Metric::RaFootprintMib).is_some_and(|m| *m > 0.0));
        if let Some(p) = s.get(&Metric::MmapFaultP99Us) { assert!(*p >= 0.0); }
        if let Some(p) = wake_p99_us(Duration::from_millis(200)) { assert!(p >= 0.0); }
        if let Some(p) = frame_tail_us(Duration::from_millis(120)) { assert!(p > 0.0); }
        let (t, m) = frame_us(Duration::from_millis(120)).unwrap();
        assert!(m > 0.0);
        if let Some(t) = t { assert!(t >= m, "the tail is never below the median"); }
        assert_eq!(p99(&mut []), None);
        assert_eq!(tail(&mut []), None);
        // Worst 1 %, at least 5: 1000 samples -> the 10 largest; 8 samples -> the 5 largest.
        let mut v: Vec<f64> = (1..=1000).map(|x| x as f64).collect();
        assert!((tail_mean(&mut v).unwrap() - 995.5).abs() < 1e-9);
        let mut w: Vec<f64> = (1..=8).map(|x| x as f64).collect();
        assert!((tail_mean(&mut w).unwrap() - 6.0).abs() < 1e-9);
        assert_eq!(tail(&mut w), None);
    }

    #[test]
    fn grace_period_waits_are_averaged_over_a_bounded_number() {
        let count = |dur| { let mut n = 0; assert!(mean_wait(dur, || { n += 1; true }).is_some_and(|m| m >= 0.0)); n };
        assert_eq!(count(Duration::ZERO), 8, "never fewer, however long one takes");
        assert_eq!(count(Duration::from_secs(60)), 64, "expedited waits end at once");
        let mut left = 3;
        assert_eq!(mean_wait(Duration::ZERO, || { left -= 1; left > 0 }), None, "a refused call is no measurement");
        assert_eq!(rcu_wait_ms(Duration::ZERO).is_some(), rcu_wait_supported());
    }

    /// Every part of the heap must sit on one side of its own limit at stock and on the other at the tested value.
    #[test]
    fn collapse_heap_has_a_part_for_every_limit() {
        let mut empty = vec![512usize; 4 * COLLAPSE_PART / (2 * MIB)];
        for p in collapse_pages() { empty[p as usize / 512] -= 1; }
        let k = empty.len() / 4;
        assert!(empty[..k].iter().all(|n| *n == 64), "accepted at 64 and 511, refused at 0");
        assert!(empty[k..2 * k].iter().all(|n| *n == 448), "accepted at 511 only");
        assert!(empty[2 * k..].iter().all(|n| *n == 0), "never refused for empty pages");
    }

    #[test]
    fn a_chain_visits_its_pages_once_and_touches_no_other() {
        let m = anon_aligned(4 * MIB).unwrap();
        let pages: Vec<u32> = (0..1024).filter(|p| p % 3 == 0).collect();
        let (n, start) = (pages.len(), link(m, pages.clone(), 7, scattered_line));
        let (mut at, mut seen) = (start, Vec::new());
        for _ in 0..n { seen.push(at); at = unsafe { *(m.as_ptr() as *const u64).add(at as usize * 512 + scattered_line(at) * 8) } as u32; }
        assert_eq!(at, start);
        seen.sort();
        assert_eq!(seen, pages);
        assert!((0..1024usize).filter(|p| p % 3 != 0).all(|p| m[p * 4096..(p + 1) * 4096].iter().all(|b| *b == 0)));
        assert!(walk(m, start, n, 1000, scattered_line) > 0.0);
        unmap(m);
    }

    #[test]
    fn small_files_are_measured_and_nothing_stays_behind() {
        let mut base = *b"/tmp/centurion-tree-test-XXXXXX\0";
        assert!(!unsafe { libc::mkdtemp(base.as_mut_ptr().cast()) }.is_null());
        let base = std::str::from_utf8(&base[..base.len() - 1]).unwrap();
        // A crashed calibration's tree goes (no process has this number), a running one's and other names stay.
        for d in ["4194305-dead", "1-live", "x"] { std::fs::create_dir_all(format!("{base}/{TREE_PREFIX}{d}/dir-00")).unwrap(); }
        let names = || { let mut v: Vec<_> = std::fs::read_dir(base).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect(); v.sort(); v };
        let tree = FileTree::new(base).unwrap();
        assert_eq!(names().len(), 3);
        assert_eq!(tree.list().unwrap(), TREE_DIRS * TREE_FILES);
        assert!(tree.write_small().unwrap() > 0.0);
        assert_eq!(std::fs::read_dir(&tree.0).unwrap().count(), TREE_DIRS, "the new files are gone");
        drop(tree);
        assert_eq!(names(), [format!("{TREE_PREFIX}1-live"), format!("{TREE_PREFIX}x")]);
        // The owner of the folder swaps the tree for a link: nothing is written where the link points.
        let victim = format!("{base}/victim");
        std::fs::create_dir(&victim).unwrap();
        let tree = FileTree::new(base).unwrap();
        let aside = format!("{base}/aside");
        std::fs::rename(&tree.0, &aside).unwrap();
        std::os::unix::fs::symlink(&victim, &tree.0).unwrap();
        assert!(FileTree::open(tree.0.clone()).is_err());
        tree.write_small().unwrap();
        assert_eq!(tree.list().unwrap(), TREE_DIRS * TREE_FILES);
        assert_eq!(std::fs::read_dir(&victim).unwrap().count(), 0);
        drop(tree);
        std::fs::remove_dir_all(&aside).unwrap();
        std::fs::remove_dir_all(&victim).unwrap();
        std::fs::remove_dir_all(base).unwrap();
        assert!(FileTree::new("/nonexistent").is_err());
    }

    /// Other I/O during the wait kept the drive awake: that read says nothing about waking it.
    #[test]
    fn a_drive_whose_requests_are_not_counted_is_never_called_quiet() {
        let stat = "10 0 80 5 20 0 160 9 1 12 14 3 0 24 0 4 2\n";
        assert_eq!(counted_ios(stat, "1\n"), Some(38));
        assert_eq!(counted_ios(stat, "0\n"), None);
        assert_eq!(counted_ios("10 0", "1\n"), None);
    }

    #[test]
    fn a_wake_reading_counts_only_after_an_undisturbed_wait() {
        let run = |ios: &[u64], reads: &[f64]| {
            let (mut io, mut rd) = (ios.iter().copied(), reads.iter().copied());
            settled_reads(2, 4, &mut || io.next(), &mut || (), &mut || rd.next())
        };
        // I/O counter before and after each wait; the second wait is disturbed and is not read.
        assert_eq!(run(&[5, 5, 6, 9, 9, 9], &[8000.0, 6000.0]), Some(7000.0));
        // Never quiet, or quiet only once: no figure rather than a doubtful one.
        assert_eq!(run(&[1, 2, 3, 4, 5, 6, 7, 8], &[1.0, 1.0]), None);
        assert_eq!(run(&[1, 1, 2, 3, 4, 5, 6, 7], &[1.0, 1.0]), None);
        assert_eq!(run(&[5, 5], &[]), None, "a failed read");
    }

    /// A real echo over the loopback interface, where this process may open such a socket (root).
    #[test]
    fn a_ping_is_answered_and_timed() {
        let Ok(mut p) = Pinger::new("lo", std::net::Ipv4Addr::LOCALHOST) else { return };
        for _ in 0..3 { assert!(p.ping(Duration::from_secs(1)).is_some_and(|ms| ms > 0.0 && ms < 1000.0)); }
        let t0 = Instant::now();
        let mut nobody = Pinger::new("lo", std::net::Ipv4Addr::new(192, 0, 2, 1)).unwrap();
        assert_eq!(nobody.ping(Duration::from_millis(50)), None);
        assert!(t0.elapsed() < Duration::from_secs(1));
    }

    #[test]
    fn the_gateway_is_the_one_behind_the_wireless_interface() {
        let head = "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n";
        let line = |i: &str, dst: &str, gw: u32, flags: &str, metric: u32| format!("{i}\t{dst}\t{gw:08X}\t{flags}\t0\t0\t{metric}\t00000000\t0\t0\t0\n");
        let ip = |a, b, c, d| u32::from_ne_bytes([a, b, c, d]);
        let wifi = |i: &str| i.starts_with("wl");
        let t = format!("{head}{}{}{}{}", line("eth0", "00000000", ip(10, 0, 0, 1), "0003", 100), line("wlp4s0", "0001A8C0", 0, "0001", 600),
                        line("wlp4s0", "00000000", ip(192, 168, 1, 254), "0003", 700), line("wlp4s0", "00000000", ip(192, 168, 1, 1), "0003", 600));
        assert_eq!(wireless_gateway(&t, &wifi), Some(("wlp4s0".into(), std::net::Ipv4Addr::new(192, 168, 1, 1))));
        assert_eq!(wireless_gateway(&format!("{head}{}", line("eth0", "00000000", ip(10, 0, 0, 1), "0003", 100)), &wifi), None);
        assert_eq!(wireless_gateway("", &wifi), None);
    }

    #[test]
    fn only_the_answer_to_this_echo_is_taken() {
        // Request 0x1234/1: type 8, and a sum over the whole packet of 0xFFFF.
        let q = echo_request(0x1234, 1);
        assert_eq!(&q[..2], &[8, 0]);
        assert_eq!(&q[4..8], &[0x12, 0x34, 0, 1]);
        let mut sum: u32 = q.chunks(2).map(|c| u32::from(c[0]) << 8 | u32::from(c[1])).sum();
        while sum >> 16 != 0 { sum = (sum & 0xFFFF) + (sum >> 16); }
        assert_eq!(sum, 0xFFFF);
        let gw = std::net::Ipv4Addr::new(192, 168, 1, 1);
        let packet = |src: [u8; 4], kind: u8, id: [u8; 2], seq: [u8; 2]| {
            let mut p = vec![0u8; 20]; p[0] = 0x45; p[12..16].copy_from_slice(&src);
            p.extend([kind, 0, 0, 0, id[0], id[1], seq[0], seq[1]]); p
        };
        let ok = packet([192, 168, 1, 1], 0, [0x12, 0x34], [0, 1]);
        assert!(is_echo_reply(&ok, gw, 0x1234, 1));
        assert!(!is_echo_reply(&packet([192, 168, 1, 9], 0, [0x12, 0x34], [0, 1]), gw, 0x1234, 1), "another host");
        assert!(!is_echo_reply(&packet([192, 168, 1, 1], 8, [0x12, 0x34], [0, 1]), gw, 0x1234, 1), "a request");
        assert!(!is_echo_reply(&packet([192, 168, 1, 1], 0, [0x12, 0x35], [0, 1]), gw, 0x1234, 1), "another ping program");
        assert!(!is_echo_reply(&packet([192, 168, 1, 1], 0, [0x12, 0x34], [0, 0]), gw, 0x1234, 1), "a late answer");
        for n in 0..ok.len() { assert!(!is_echo_reply(&ok[..n], gw, 0x1234, 1), "cut at {n}"); }
        let mut long = ok.clone(); long[0] = 0x4F;
        assert!(!is_echo_reply(&long, gw, 0x1234, 1), "a header longer than the packet");
    }

    #[test]
    fn disk_of_refuses_ram_file_systems() {
        // /dev/shm is tmpfs on every Linux system that has it.
        if std::path::Path::new("/dev/shm").is_dir() { assert!(disk_of("/dev/shm").is_err()); }
        assert_eq!(dev_split((259u64 << 8) | 3), (259, 3));
        assert_eq!(dev_split(((300u64 & 0xfff) << 8) | ((1000u64 & 0xff) | ((1000u64 & !0xff) << 12))), (300, 1000));
    }

    #[test]
    fn battery_sums_every_discharging_battery_and_rejects_nonsense() {
        let root = std::env::temp_dir().join(format!("centurion-bat-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let dev = |name: &str, files: &[(&str, &str)]| {
            let d = root.join(name);
            std::fs::create_dir_all(&d).unwrap();
            for (f, v) in files { std::fs::write(d.join(f), format!("{v}\n")).unwrap(); }
        };
        dev("AC", &[("type", "Mains"), ("online", "0")]);
        dev("BAT0", &[("type", "Battery"), ("status", "Discharging"), ("power_now", "-8000000"), ("energy_now", "50000000")]);
        dev("BAT1", &[("type", "Battery"), ("status", "Discharging"), ("current_now", "500000"), ("voltage_now", "12000000"),
                      ("charge_now", "4000000")]);
        dev("mouse", &[("type", "Battery"), ("status", "Discharging"), ("scope", "Device")]);
        dev("absent", &[("type", "Battery"), ("status", "Discharging"), ("present", "0")]);
        assert_eq!(battery_uw_in(&root), Some(14_000_000.0));
        assert_eq!(battery_energy_uwh_in(&root), Some(50_000_000.0 + 48_000_000.0));
        // A charging battery is not counted.
        dev("BAT1", &[("status", "Charging")]);
        assert_eq!(battery_uw_in(&root), Some(8_000_000.0));
        // Implausible (wrong unit): rejected.
        dev("BAT0", &[("power_now", "800000000")]);
        assert_eq!(battery_uw_in(&root), None);
        let _ = std::fs::remove_dir_all(&root);
        assert_eq!(battery_uw_in(&root), None);
        // 10 Wh in an hour is 10 W; a counter that did not move gives nothing.
        assert_eq!(energy_watts(20e6, 10e6, 3600.0), Some(10.0));
        assert_eq!(energy_watts(10e6, 10e6, 12.0), None);
        assert!(!battery_estimates_disagree(10.0, 11.0) && battery_estimates_disagree(10.0, 13.0));
    }

    #[test]
    fn rapl_counts_the_package_once_and_survives_wrap() {
        let root = std::env::temp_dir().join(format!("centurion-rapl-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let zone = |dir: &str, name: &str| {
            let d = root.join(dir);
            std::fs::create_dir_all(&d).unwrap();
            std::fs::write(d.join("name"), format!("{name}\n")).unwrap();
            std::fs::write(d.join("energy_uj"), "1000\n").unwrap();
            std::fs::write(d.join("max_energy_range_uj"), "65532610987\n").unwrap();
        };
        // Intel laptop layout: MSR package, its core subzone, platform (psys), and the same package over MMIO.
        zone("intel-rapl:0", "package-0"); zone("intel-rapl:0:0", "core"); zone("intel-rapl:1", "psys"); zone("intel-rapl-mmio:0", "package-0");
        let r = Rapl::from_dir(&root);
        assert_eq!(r.zones.iter().map(|z| z.0.file_name().unwrap().to_string_lossy().into_owned()).collect::<Vec<_>>(), vec!["intel-rapl:0"]);
        // The counter wrapped between the two readings.
        assert_eq!(r.joules(&[65_532_000_000], &[1_389_013]), Some(2.0));
        assert_eq!(r.joules(&[5_000_000], &[7_000_000]), Some(2.0));
        // Only an MMIO zone: it is used; psys alone is never taken as package power.
        let _ = std::fs::remove_dir_all(&root);
        zone("intel-rapl-mmio:0", "package-0"); zone("intel-rapl:1", "psys");
        assert_eq!(Rapl::from_dir(&root).zones.len(), 1);
        assert!(Rapl::from_dir(&root).zones[0].0.ends_with("intel-rapl-mmio:0"));
        zone("intel-rapl:0", "package-0");
        zone("intel-rapl-mmio:2", "package-1");
        zone("other:0", "dram");
        let both = Rapl::from_dir(&root);
        assert_eq!(both.zones.len(), 2);
        assert_eq!(both.joules(&[1_000_000, 3_000_000], &[2_000_000, 5_000_000]), Some(3.0));
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn game_loop_contention_and_jobs_produce_metrics() {
        assert!(unit() >= 50_000 && unit() == unit(), "measured once");
        // On a busy machine (a package build) a short window can hold too few frames: a longer one then.
        let g = [240, 960, 3840].into_iter().find_map(|ms| game_loop(Duration::from_millis(ms))).expect("frames");
        let (med, tl) = (g.med_ms, g.tail_ms);
        assert!(g.jitter_us >= 1.0 && g.jitter_us.is_finite());
        assert!(med > 0.0);
        if let Some(tl) = tl { assert!(tl >= med); }
        let c = contended(Duration::from_millis(120));
        assert!(c.rate > 0.0);
        if let Some(p) = c.frame_tail { assert!(p > 0.0); }
        // The test binary is not centurion-calibrate: a child that fails to run the job yields None, never a figure.
        assert_eq!(jobs_per_sec(std::path::Path::new("/nonexistent/centurion-calibrate"), Duration::from_millis(50)), None);
        job_main(10_000);
    }

    #[test]
    fn cache_loop_walks_one_cycle_and_produces_frames() {
        let c = Chain::new(1 << 20, 7).expect("chain");
        // One cycle over every line: a full lap returns to the start, no shorter walk does.
        assert_eq!(c.walk(5, c.lines as u64), 5);
        assert_ne!(c.walk(5, c.lines as u64 / 2), 5);
        assert!((8 * MIB..=64 * MIB).contains(&cache_set_bytes()) && cache_set_bytes() % MIB == 0);
        assert!(cache_unit() >= 1000 && cache_unit() == cache_unit(), "measured once");
        let (med, tl) = [300, 1200, 4800].into_iter().find_map(|ms| cache_loop(Duration::from_millis(ms))).expect("frames");
        assert!(med > 0.0);
        if let Some(tl) = tl { assert!(tl >= med); }
        assert_eq!(pacing_us(&[vec![1.0, 1.5, 1.0], vec![2.0]]), Some(500.0));
    }

    /// The panel's own power saving moves `actual_brightness` only: no change of the display.
    #[test]
    fn the_display_is_read_as_it_was_set() {
        let root = std::env::temp_dir().join(format!("centurion-display-{}", std::process::id()));
        let put = |p: &str, v: &str| { let p = root.join(p); std::fs::create_dir_all(p.parent().unwrap()).unwrap(); std::fs::write(p, v).unwrap(); };
        put("backlight/amdgpu_bl1/brightness", "80\n");
        put("backlight/amdgpu_bl1/actual_brightness", "80\n");
        put("drm/card1-eDP-1/dpms", "On\n");
        put("drm/card1-HDMI-A-1/dpms", "On\n");
        let first = display_state_in(&root);
        assert_eq!(first.to_json(), serde_json::json!({"backlight": {"amdgpu_bl1": "80"}, "power": {"card1-eDP-1": "On"}}));
        put("backlight/amdgpu_bl1/actual_brightness", "71\n");
        put("drm/card1-HDMI-A-1/dpms", "Off\n");
        assert_eq!(first.change(&display_state_in(&root)), DisplayChange::None);
        put("backlight/amdgpu_bl1/brightness", "10\n");
        assert_eq!(first.change(&display_state_in(&root)), DisplayChange::Brightness);
        put("drm/card1-eDP-1/dpms", "Off\n");
        assert_eq!(first.change(&display_state_in(&root)), DisplayChange::Power);
        std::fs::remove_dir_all(&root).unwrap();
        assert_eq!(display_state_in(&root), DisplayState::default());
    }

    #[test]
    fn battery_cadence_and_fresh_updates() {
        // EC updates every 2 s, polled every 0.25 s: changes at 2, 4, 6, 8.
        let s: Vec<BatSample> = (0..40).map(|i| { let t = i as f64 * 0.25; (t, 10.0 + (t / 2.0).floor()) }).collect();
        assert!((cadence_of(&s).unwrap() - 2.0).abs() < 1e-9);
        // Updates carry 11, 12, 13, 14; the first one (may straddle the change) is skipped.
        assert!((mean_of_updates(&s, 1).unwrap() - 13.0).abs() < 1e-9);
        assert!(cadence_of(&s[..10]).is_none(), "one change is no cadence");
        assert_eq!(mean_of_updates(&[(0.0, 5.0), (1.0, 5.0)], 1), None);
        if let Some(t) = cpu_temp_c() { assert!((-20.0..150.0).contains(&t)); }
        assert_eq!((parse_cpumask("00000000,00000000\n"), parse_cpumask("00000000,0000000f"), parse_cpumask("3,1")), (0, 4, 3));
        assert!(disk_sensor("../sda").is_none() && disk_temp_c("").is_none());
        let n = std::cell::Cell::new(0);
        let falling = || { n.set(n.get() + 1); Some(60.0 - n.get() as f64) };
        assert_eq!(gate_on(&falling, 58.0, Duration::from_secs(5)).0, Some(58.0), "stops once the sensor is at the target");
    }

    #[test]
    fn sub_runs_pool_their_samples() {
        assert!(cpu_single(Duration::from_millis(40)) > 0.0);
        let (rate, _) = cpu_multi(Duration::from_millis(40));
        assert!(rate > 0.0);
        // A real short probe may lack effective samples; a completed burst still has all rounds.
        assert!(pingpong_burst(58).is_some_and(|v| v.len() == 58));
        if let Some(p) = pingpong_p99_us(200) { assert!(p > 0.0); }
    }

    /// CAL-K02: how often each latency tail of the CPU suite, at its real length, has enough independent
    /// samples to count. On an otherwise idle machine; it changes no setting.
    #[test]
    #[ignore]
    fn tail_acceptance() {
        const ROUNDS: usize = 12;
        let ms = Duration::from_millis;
        let mut kept = [0; 6];
        for _ in 0..ROUNDS {
            let tails = [pingpong_p99_us(2000).is_some(), frame_us(ms(600)).is_some_and(|f| f.0.is_some()), game_loop(ms(720)).is_some_and(|g| g.tail_ms.is_some()),
                         cache_loop(ms(600)).is_some_and(|c| c.1.is_some()), wake_p99_us(ms(600)).is_some(), contended(ms(600)).frame_tail.is_some()];
            for (k, t) in kept.iter_mut().zip(tails) { *k += usize::from(t); }
        }
        for (name, k) in ["ping-pong", "frame", "game loop", "cache loop", "wake-up", "busy frame"].iter().zip(kept) { eprintln!("TAIL {name}: {k} of {ROUNDS} kept"); }
    }
}
