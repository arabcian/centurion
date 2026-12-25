//! Core mode (docs/GPUSTRESS.md §5): keeps the shader cores busy with arithmetic and checks every run. This file has the
//! loop all loads share, the `mix` that takes turns between them, and the `classic` load, which runs core.wgsl and
//! compares each run, word by word on the GPU, with a reference run of the same work: a correct GPU gives the same
//! bits every time, so any difference is a fault. The other loads (exact.rs, droop.rs) need no reference.
use crate::ctx::{self, Buf, Ctx, Mem, DEPTH, REGION};
use crate::device;
use crate::droop::Droop;
use crate::exact::{Exact, Step};
use crate::{emit, end, end_with, init_failed, vk_end, State, STOP};
use ash::vk;
use serde_json::json;
use std::collections::VecDeque;
use std::rc::Rc;
use std::time::{Duration, Instant};

/// Goes up when the core test finds more than it did: a pass of an older one is weaker evidence (the GUI's uvevidence.cpp).
/// 1 is steady loads only (`classic` alone before the field existed), 2 has droop and step in it.
fn suite(loads: &[Entry]) -> u32 {
    if [Kind::Droop, Kind::Step].iter().all(|k| loads.iter().any(|l| l.kind == *k)) { 2 } else { 1 }
}
pub const INVOCATIONS: u32 = 1 << 20;  // fills any current GPU
pub const GROUP: u32 = 256;
const BYTES: u64 = INVOCATIONS as u64 * 4 * 4;
const ROTATE: Duration = Duration::from_secs(60);  // recalibrated (classic: new seed and reference) this often
pub const NO_PERTURB: u32 = u32::MAX;
const SPV: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/core.spv"));

/// `--load`: what the core test runs.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Kind { Mix, Classic, Exact, Droop, Step }

impl Kind {
    const ALL: [Kind; 5] = [Kind::Mix, Kind::Classic, Kind::Exact, Kind::Droop, Kind::Step];
    pub fn parse(s: &str) -> Option<Kind> { Kind::ALL.into_iter().find(|k| k.name() == s) }
    fn name(self) -> &'static str {
        match self { Kind::Mix => "mix", Kind::Classic => "classic", Kind::Exact => "exact", Kind::Droop => "droop", Kind::Step => "step" }
    }
}

/// Wrong words of one run: the pattern of the `error` lines, how many, the first few.
pub type Wrong = (&'static str, u32, Vec<[u64; 3]>);

/// Where a load reports what it finds while it gets ready.
pub struct Log<'a> { t0: Instant, st: &'a mut State }

impl Log<'_> {
    pub fn wrong(&mut self, all: Vec<Wrong>) {
        let mut lines = 0;
        for (pattern, count, first) in all { self.st.wrong(self.t0, &mut lines, self.st.passes + 1, pattern, count, &first); }
    }
}

/// What one load did in a test, for `end`.
pub struct Done { pub name: &'static str, pub passes: u64, pub errors: u64, pub gpu_s: f64 }

/// One kind of work for the core test. `pass` counts from 0 over all loads; a pass runs in slot `pass % DEPTH`.
pub trait Load {
    /// Sizes the work and prepares whatever it is compared with, with nothing else in flight. Some when the test cannot go on.
    fn ready(&mut self, seed: u32, log: &mut Log) -> Result<Option<Halt>, vk::Result>;
    /// How long the GPU is to be idle before the next run; None = it must not be.
    fn pause(&self) -> Option<Duration> { None }
    /// Submits one checked run without waiting for it.
    fn send(&mut self, pass: u64) -> Result<(), vk::Result>;
    /// The findings of a run that has finished.
    fn wrong(&self, pass: u64) -> Vec<Wrong>;
    /// How long a run of it took on the GPU.
    fn took(&mut self, _seconds: f64) {}
}

pub fn supported(ctx: &Ctx) -> bool {
    let l = &ctx.limits;
    l.max_compute_work_group_size[0] >= GROUP && l.max_compute_work_group_invocations >= GROUP && l.max_compute_work_group_count[0] >= INVOCATIONS / GROUP
}

struct Classic {
    ctx: Rc<Ctx>,
    n: u32,
    seed: u32,
    sets: [vk::DescriptorSet; 2],  // [0] burns into `cur`, [1] burns into `reference`; compare reads [0]
    layout: vk::PipelineLayout,
    burn: vk::Pipeline,
    compare: vk::Pipeline,
    found: Buf,  // a region per slot
}

impl Classic {
    fn new(ctx: Rc<Ctx>) -> Result<Classic, vk::Result> {
        if !supported(&ctx) { return Err(vk::Result::ERROR_FEATURE_NOT_PRESENT); }
        let (heap, ..) = ctx.heap_budget();
        let alloc = || ctx.buffer(BYTES, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Device(heap));
        let (cur, reference) = (&alloc()?, &alloc()?);
        let (st, dy) = (vk::DescriptorType::STORAGE_BUFFER, vk::DescriptorType::STORAGE_BUFFER_DYNAMIC);
        let kinds = [st, st, dy];
        let (dsl, layout) = ctx.layout(&kinds, 16)?;
        let found = ctx.buffer(REGION * DEPTH as u64, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Host)?;
        let sets = ctx.sets(dsl, &kinds, 2)?;
        ctx.bind(sets[0], &[(st, cur), (st, reference), (dy, &found)]);
        ctx.bind(sets[1], &[(st, reference), (st, cur), (dy, &found)]);
        let module = ctx.module(SPV)?;
        let burn = ctx.pipeline(layout, module, c"burn")?;
        let compare = ctx.pipeline(layout, module, c"compare")?;
        Ok(Classic { ctx, n: 1024, seed: 0, sets: [sets[0], sets[1]], layout, burn, compare, found })
    }

    fn dispatch(&self, d: &ash::Device, cmd: vk::CommandBuffer, pipeline: vk::Pipeline, set: vk::DescriptorSet, slot: usize, params: [u32; 4]) {
        // SAFETY: recording into a command buffer `Ctx::send` has begun, with handles made by `new`.
        unsafe {
            d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, pipeline);
            d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, self.layout, 0, &[set], &[slot as u32 * REGION as u32]);
            d.cmd_push_constants(cmd, self.layout, vk::ShaderStageFlags::COMPUTE, 0, &ctx::bytes(params));
            d.cmd_dispatch(cmd, INVOCATIONS / GROUP, 1, 1);
        }
    }

    /// Records a run into `cur` and its comparison with the reference, reported in the region of `slot`.
    fn checked(&self, d: &ash::Device, cmd: vk::CommandBuffer, slot: usize, params: [u32; 4]) {
        self.dispatch(d, cmd, self.burn, self.sets[0], slot, params);
        ctx::shader_barrier(d, cmd);
        self.dispatch(d, cmd, self.compare, self.sets[0], slot, params);
    }
}

impl Load for Classic {
    fn ready(&mut self, seed: u32, log: &mut Log) -> Result<Option<Halt>, vk::Result> {
        let params = |n| [n, seed, NO_PERTURB, 0];
        let reference = |n| self.ctx.submit(|d, cmd| self.dispatch(d, cmd, self.burn, self.sets[1], 0, params(n)));
        let Some((n, _)) = calibrate(self.n, reference)? else { return Ok(Some(Halt::TooSlow)) };
        // Two runs of the same work must agree: the first is then the reference. Words that differ are errors; up
        // to 3 retries.
        for _ in 0..4 {
            reference(n)?;
            self.found.set(0, 0);
            self.ctx.submit(|d, cmd| self.checked(d, cmd, 0, params(n)))?;
            let (count, first) = self.found.mismatches(0);
            if count == 0 {
                (self.n, self.seed) = (n, seed);
                return Ok(None);
            }
            log.wrong(vec![("core", count, first)]);
        }
        Ok(Some(Halt::Unstable))
    }

    fn send(&mut self, pass: u64) -> Result<(), vk::Result> {
        let slot = (pass % DEPTH as u64) as usize;
        self.found.set(ctx::word(slot, 0), 0);
        self.ctx.send(slot, |d, cmd| self.checked(d, cmd, slot, [self.n, self.seed, perturbed(pass), 0]))
    }

    fn wrong(&self, pass: u64) -> Vec<Wrong> {
        let (count, first) = self.found.mismatches((pass % DEPTH as u64) as usize);
        vec![("core", count, first)]
    }
}

/// The third run has one invocation's input disturbed (fault-inject build only): word 12345 * 4.
fn perturbed(pass: u64) -> u32 {
    if cfg!(feature = "fault-inject") && pass == 2 {
        eprintln!("fault-inject: word {}", 12345 * 4);
        12345
    } else {
        NO_PERTURB
    }
}

/// Longest dispatch the calibration accepts, in seconds.
pub const MAX_S: f64 = 0.25;

/// What a dispatch of `n` iterations that took `t` seconds says about the next one: None when `n` is right.
/// The aim is 100 ms and anything between 50 and 250 ms is accepted: long enough to load the cores, and far
/// from the driver limits (Intel xe preempts after 640 ms; amdgpu resets a queue after 2 s on current kernels). A timing at a
/// small n is mostly launch overhead, so n grows at most 64x a round; it is capped so a bad timing cannot
/// start a dispatch long enough to trip a driver watchdog.
fn rescale(n: u32, t: f64) -> Option<u32> {
    if (0.05..=MAX_S).contains(&t) { return None; }
    Some((n as f64 * 0.1 / t.max(1e-6)).clamp(1.0, n as f64 * 64.0).min((1 << 20) as f64) as u32)
}

/// An `n` whose dispatch time is accepted, or failing that the last one timed under the limit, and that time. Only an
/// `n` that was timed is returned; None when none stayed under it. Ends early when the user stops the test.
pub fn calibrate(mut n: u32, mut timed: impl FnMut(u32) -> Result<f64, vk::Result>) -> Result<Option<(u32, f64)>, vk::Result> {
    let mut fits = None;
    for _ in 0..8 {
        let t = timed(n)?;
        if t <= MAX_S { fits = Some((n, t)); }
        match rescale(n, t) { Some(next) if next != n && halt(None).is_none() => n = next, _ => break }
    }
    Ok(fits)
}

pub enum Halt { Deadline, Stopped, Unstable, TooSlow }

fn halt(deadline: Option<Instant>) -> Option<Halt> {
    if STOP.load(std::sync::atomic::Ordering::SeqCst) { Some(Halt::Stopped) }
    else if deadline.is_some_and(|d| Instant::now() >= d) { Some(Halt::Deadline) }
    else { None }
}

/// The turns of the mix: in every minute (or in the whole test, when that is shorter) each load gets its share,
/// droop and classic in two parts, so no turn is over 15 s and a test of 5 s still has them all. The shares are a first
/// guess: more droop, which asks most of the voltage; more steady load in the longer tests, which are about heat.
struct Turns { cycle: f64, turns: [(Kind, f64); 6] }

impl Turns {
    fn new(seconds: u64) -> Turns {
        let (exact, classic, droop, step) = match seconds {
            0..=60 => (0.2, 0.2, 0.4, 0.2),
            61..=1799 => (0.1, 0.3, 0.4, 0.2),
            _ => (0.1, 0.35, 0.35, 0.2),
        };
        Turns {
            cycle: seconds.min(60) as f64,
            turns: [(Kind::Droop, droop / 2.0), (Kind::Classic, classic / 2.0), (Kind::Exact, exact),
                    (Kind::Droop, droop / 2.0), (Kind::Classic, classic / 2.0), (Kind::Step, step)],
        }
    }
    fn at(&self, elapsed: f64) -> Kind {
        let mut at = elapsed % self.cycle / self.cycle;
        for (kind, share) in self.turns {
            if at < share { return kind; }
            at -= share;
        }
        self.turns[5].0
    }
}

/// A load in a test: when it has to get ready again, and the seed it does that with.
struct Entry { kind: Kind, load: Box<dyn Load>, seed: u32, due: Instant }

/// Lets a load size and prepare its work; what that finds counts as its errors.
fn ready(entries: &mut [Entry], i: usize, t0: Instant, st: &mut State) -> Result<Option<Halt>, vk::Result> {
    let e = &mut entries[i];
    e.seed += 1;
    let before = st.errors;
    let halted = e.load.ready(e.seed, &mut Log { t0, st });
    st.loads[i].errors += st.errors - before;
    e.due = Instant::now() + ROTATE;
    halted
}

/// Waits for the oldest run in flight and counts what it found. `flying` is (load, when it was sent).
fn reap(ctx: &Ctx, entries: &mut [Entry], flying: &mut VecDeque<(usize, Instant)>, t0: Instant, st: &mut State) -> Result<(), vk::Result> {
    let Some((i, sent)) = flying.pop_front() else { return Ok(()) };
    let took = ctx.wait((st.passes % DEPTH as u64) as usize, sent)?;
    let load = &mut entries[i].load;
    let (before, wrong) = (st.errors, load.wrong(st.passes));
    Log { t0, st: &mut *st }.wrong(wrong);
    let done = &mut st.loads[i];
    done.errors += st.errors - before;
    done.passes += 1;
    if let Some(t) = took {
        done.gpu_s += t;
        load.took(t);
    }
    st.bytes_checked += BYTES;
    st.passes += 1;
    st.progress(t0);
    Ok(())
}

fn test(ctx: &Ctx, entries: &mut [Entry], t0: Instant, seconds: u64, st: &mut State) -> Result<Halt, vk::Result> {
    // --seconds is the test time after start-up: getting every load ready the first time does not count against it.
    for i in 0..entries.len() {
        if let Some(h) = halt(None) { return Ok(h); }
        if let Some(h) = ready(entries, i, t0, st)? { return Ok(halt(None).unwrap_or(h)); }
    }
    ctx.reset_meter();
    let start = Instant::now();
    let deadline = Some(start + Duration::from_secs(seconds));
    let turns = Turns::new(seconds);
    // Every pass finishes in the order it was sent, so st.passes is also the oldest one in flight.
    let mut flying = VecDeque::new();
    let halted = loop {
        if let Some(h) = halt(deadline) { break h; }
        let now = turns.at(start.elapsed().as_secs_f64());
        let i = entries.iter().position(|e| e.kind == now).unwrap_or(0);  // without the mix there is only one
        let (pause, due) = (entries[i].load.pause(), Instant::now() >= entries[i].due);
        // Getting ready and a pause both need the GPU to be idle.
        if flying.len() >= if pause.is_some() || due { 1 } else { ctx.depth() } {
            reap(ctx, entries, &mut flying, t0, st)?;
            continue;  // the wait was long: look at the clock and the stop flag again before sending more
        }
        if due {  // clocks may have settled since the last time
            if let Some(h) = ready(entries, i, t0, st)? { break halt(deadline).unwrap_or(h); }
            continue;
        }
        if let Some(p) = pause {
            ctx.pause();
            std::thread::sleep(p);
            if let Some(h) = halt(deadline) { break h; }
        }
        entries[i].load.send(st.passes + flying.len() as u64)?;
        flying.push_back((i, Instant::now()));
    };
    // What is in flight was tested too.
    while !flying.is_empty() { reap(ctx, entries, &mut flying, t0, st)?; }
    Ok(halted)
}

pub fn run(pci: &str, seconds: u64, kind: Kind) -> i32 {
    let (_entry, instance) = device::open().unwrap_or_else(|e| init_failed(&e));
    let gpus = device::list(&instance).unwrap_or_else(|e| init_failed(&e));
    let gpu = device::find(&gpus, pci).unwrap_or_else(|e| init_failed(&e));
    let ctx = Ctx::new(&instance, gpu).unwrap_or_else(|e| init_failed(&format!("could not create the Vulkan device: {e}")));
    let ctx = Rc::new(ctx);
    let kinds = if kind == Kind::Mix { &Kind::ALL[1..] } else { &[kind][..] };
    let mut entries = Vec::new();
    for &kind in kinds {
        let ctx = ctx.clone();
        let load: Result<Box<dyn Load>, vk::Result> = match kind {
            Kind::Classic => Classic::new(ctx).map(|l| Box::new(l) as _),
            Kind::Droop => Droop::new(ctx).map(|l| Box::new(l) as _),
            Kind::Step => Step::new(ctx).map(|l| Box::new(l) as _),
            _ => Exact::new(ctx).map(|l| Box::new(l) as _),
        };
        let load = match load {
            Ok(l) => l,
            // Its table may find no room on a GPU that is nearly full; the rest of the mix is still a test, of suite 1.
            Err(e) if kinds.len() > 1 && kind == Kind::Droop => { eprintln!("the mix runs without the droop load: {e}"); continue; }
            Err(e) => init_failed(&format!("could not set up the {} load: {e}", kind.name())),
        };
        entries.push(Entry { kind, load, seed: 0, due: Instant::now() });
    }
    // bytes: what one run checks; there is no chunking in this mode.
    emit(&json!({"ev": "start", "mode": "core", "load": kind.name(), "suite": suite(&entries), "pci": gpu.pci, "name": gpu.name, "driver": gpu.driver, "bytes": BYTES, "chunks": 1}));

    let t0 = Instant::now();
    let mut st = State { loads: entries.iter().map(|e| Done { name: e.kind.name(), passes: 0, errors: 0, gpu_s: 0.0 }).collect(), ..State::default() };
    let outcome = test(&ctx, &mut entries, t0, seconds, &mut st);
    let t = t0.elapsed().as_secs_f64();
    st.gpu = ctx.measured();
    if kind == Kind::Step { if let Some(m) = &mut st.gpu { m.busy = None; } }  // it is idle on purpose
    match outcome {
        Ok(Halt::Stopped) => end("stopped", t, &st, "stopped"),
        Ok(Halt::Deadline | Halt::TooSlow) if st.errors > 0 => end("fail", t, &st, &format!("{} wrong word(s)", st.errors)),
        Ok(Halt::TooSlow) => end_with("init_failed", t, &st, "the GPU is too slow for this test: its smallest piece of work takes over 250 ms", &[("reason", json!("too_slow"))]),
        Ok(Halt::Unstable) => end("fail", t, &st, "no two runs of the same work agreed"),
        Ok(Halt::Deadline) => end("pass", t, &st, "no errors"),
        Err(e) => vk_end(e, t, &st),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn calibration_accepts_50_to_250_ms() {
        for t in [0.05, 0.1, 0.25] { assert_eq!(rescale(1000, t), None, "{t}"); }
        assert_eq!(rescale(1000, 0.2501), Some(399));  // accepted before the limit went from 500 to 250 ms
        assert_eq!(rescale(1000, 0.5), Some(200));
        assert_eq!(rescale(1000, 0.04), Some(2500));
        assert_eq!(rescale(1024, 1e-4), Some(1024 * 64));  // at most 64x a round
        assert_eq!(rescale(1 << 19, 0.001), Some(1 << 20));
        assert_eq!(rescale(3, 5.0), Some(1));
    }

    #[test]
    fn calibration_never_settles_above_the_limit() {
        // A GPU of any speed, with some launch overhead: what is accepted took at most 250 ms.
        for per_iteration in [1e-8, 1e-6, 2e-5, 1e-3] {
            let time = |n: u32| 2e-4 + n as f64 * per_iteration;
            let mut n = 1024;
            n = calibrate(n, |n| Ok(time(n))).unwrap().unwrap().0;
            assert!(time(n) <= 0.25 && (time(n) >= 0.05 || n == 1 << 20), "{per_iteration}: {n} takes {}", time(n));
        }
        // What comes back was timed: a GPU that always says 49 ms, one that gets slower on every try, one too slow.
        let mut timed = vec![];
        let n = calibrate(1024, |n| { timed.push(n); Ok(0.049) }).unwrap().unwrap().0;
        assert_eq!(timed.last(), Some(&n));
        let mut t = 0.02;
        assert_eq!(calibrate(1024, |_| { t *= 4.0; Ok(t) }), Ok(Some((1024, 0.08))));  // 80 ms: accepted at once
        assert_eq!(calibrate(1024, |_| Ok(0.3)), Ok(None));
        assert_eq!(calibrate(1, |_| Ok(5.0)), Ok(None));
        assert_eq!(calibrate(1024, |_| Err(vk::Result::ERROR_DEVICE_LOST)), Err(vk::Result::ERROR_DEVICE_LOST));
    }

    #[test]
    fn every_test_has_every_load_in_its_share() {
        for (seconds, droop, longest) in [(5u64, 0.4, 1.0), (60, 0.4, 12.0), (600, 0.4, 12.0), (3600, 0.35, 12.0)] {
            let t = Turns::new(seconds);
            assert!((t.turns.iter().map(|t| t.1).sum::<f64>() - 1.0).abs() < 1e-9);
            assert!(t.turns.iter().all(|x| x.1 * t.cycle <= longest + 1e-9));
            const N: usize = 100_000;
            let at: Vec<Kind> = (0..N).map(|k| t.at(k as f64 / N as f64 * seconds as f64)).collect();
            let share = |kind| at.iter().filter(|k| **k == kind).count() as f64 / N as f64;
            assert!((share(Kind::Droop) - droop).abs() < 0.01 && (share(Kind::Step) - 0.2).abs() < 0.01, "{seconds}");
            assert!(share(Kind::Classic) > 0.19 && share(Kind::Exact) > 0.09, "{seconds}");
        }
    }
}
