//! Core mode (docs/GPUSTRESS.md §5): keeps the shader cores busy with dependent arithmetic and checks every
//! run. This file has the loop both loads share and the `classic` load, which runs core.wgsl and compares
//! each run, word by word on the GPU, with a reference run of the same work: a correct GPU gives the same
//! bits every time, so any difference is a fault. The `exact` load (exact.rs) needs no reference.
use crate::ctx::{self, Buf, Ctx, Mem, DEPTH, REGION};
use crate::device;
use crate::exact::Exact;
use crate::{emit, end, end_with, init_failed, vk_end, State, STOP};
use ash::vk;
use serde_json::json;
use std::time::{Duration, Instant};

pub const INVOCATIONS: u32 = 1 << 20;  // fills any current GPU
pub const GROUP: u32 = 256;
const BYTES: u64 = INVOCATIONS as u64 * 4 * 4;
const ROTATE: Duration = Duration::from_secs(60);  // recalibrated (classic: new seed and reference) this often
pub const NO_PERTURB: u32 = u32::MAX;
const SPV: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/core.spv"));

/// `--load`: what the core test runs.
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Kind { Classic, Exact }

impl Kind {
    pub fn parse(s: &str) -> Option<Kind> { match s { "classic" => Some(Kind::Classic), "exact" => Some(Kind::Exact), _ => None } }
    fn name(self) -> &'static str { match self { Kind::Classic => "classic", Kind::Exact => "exact" } }
}

/// Wrong words of one run: the pattern of the `error` lines, how many, the first few.
pub type Wrong = (&'static str, u32, Vec<[u64; 3]>);

/// One kind of work for the core test. `pass` counts from 0; a pass runs in slot `pass % DEPTH`.
pub trait Load {
    fn ctx(&self) -> &Ctx;
    /// One run of `n` iterations with nothing else in flight: how long it took, and what was wrong when it is
    /// a run that can be checked.
    fn timed(&mut self, n: u32, seed: u32) -> Result<(f64, Vec<Wrong>), vk::Result>;
    /// Whatever the runs of this seed are compared with. False when the GPU cannot even agree with itself.
    fn prepare(&mut self, _n: u32, _seed: u32, _t0: Instant, _st: &mut State) -> Result<bool, vk::Result> { Ok(true) }
    /// Submits one checked run without waiting for it.
    fn send(&mut self, pass: u64, n: u32, seed: u32) -> Result<(), vk::Result>;
    /// The findings of a run that has finished.
    fn wrong(&self, pass: u64) -> Vec<Wrong>;
}

pub fn supported(ctx: &Ctx) -> bool {
    let l = &ctx.limits;
    l.max_compute_work_group_size[0] >= GROUP && l.max_compute_work_group_invocations >= GROUP && l.max_compute_work_group_count[0] >= INVOCATIONS / GROUP
}

struct Classic {
    ctx: Ctx,
    sets: [vk::DescriptorSet; 2],  // [0] burns into `cur`, [1] burns into `reference`; compare reads [0]
    layout: vk::PipelineLayout,
    burn: vk::Pipeline,
    compare: vk::Pipeline,
    found: Buf,  // a region per slot
}

impl Classic {
    fn new(ctx: Ctx, cur: &Buf, reference: &Buf) -> Result<Classic, vk::Result> {
        if !supported(&ctx) { return Err(vk::Result::ERROR_FEATURE_NOT_PRESENT); }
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
        Ok(Classic { ctx, sets: [sets[0], sets[1]], layout, burn, compare, found })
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
    fn ctx(&self) -> &Ctx { &self.ctx }

    fn timed(&mut self, n: u32, seed: u32) -> Result<(f64, Vec<Wrong>), vk::Result> {
        let t = self.ctx.submit(|d, cmd| self.dispatch(d, cmd, self.burn, self.sets[1], 0, [n, seed, NO_PERTURB, 0]))?;
        Ok((t, vec![]))  // the first of the reference pair: nothing to compare it with yet
    }

    /// Two runs of the same work must agree: the first is then the reference. Words that differ are errors; up
    /// to 3 retries. False when no two runs agreed.
    fn prepare(&mut self, n: u32, seed: u32, t0: Instant, st: &mut State) -> Result<bool, vk::Result> {
        for _ in 0..4 {
            self.timed(n, seed)?;
            self.found.set(0, 0);
            self.ctx.submit(|d, cmd| self.checked(d, cmd, 0, [n, seed, NO_PERTURB, 0]))?;
            let (count, first) = self.found.mismatches(0);
            if count == 0 { return Ok(true); }
            st.wrong(t0, &mut 0, st.passes + 1, "core", count, &first);
        }
        Ok(false)
    }

    fn send(&mut self, pass: u64, n: u32, seed: u32) -> Result<(), vk::Result> {
        let slot = (pass % DEPTH as u64) as usize;
        self.found.set(ctx::word(slot, 0), 0);
        self.ctx.send(slot, |d, cmd| self.checked(d, cmd, slot, [n, seed, perturbed(pass), 0]))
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

/// An `n` whose dispatch time is accepted, or failing that the last one timed under the limit. Only an `n`
/// that was timed is returned; None when none stayed under it. Ends early when the user stops the test.
fn calibrate(mut n: u32, mut timed: impl FnMut(u32) -> Result<f64, vk::Result>) -> Result<Option<u32>, vk::Result> {
    let mut fits = None;
    for _ in 0..8 {
        let t = timed(n)?;
        if t <= MAX_S { fits = Some(n); }
        match rescale(n, t) { Some(next) if next != n && halt(None).is_none() => n = next, _ => break }
    }
    Ok(fits)
}

enum Halt { Deadline, Stopped, Unstable, TooSlow }

fn halt(deadline: Option<Instant>) -> Option<Halt> {
    if STOP.load(std::sync::atomic::Ordering::SeqCst) { Some(Halt::Stopped) }
    else if deadline.is_some_and(|d| Instant::now() >= d) { Some(Halt::Deadline) }
    else { None }
}

/// Waits for the oldest run in flight and counts what it found.
fn reap(load: &dyn Load, sent: &[Instant; DEPTH], t0: Instant, st: &mut State) -> Result<(), vk::Result> {
    let slot = (st.passes % DEPTH as u64) as usize;
    load.ctx().wait(slot, sent[slot])?;
    st.bytes_checked += BYTES;
    let mut lines = 0;
    for (pattern, count, first) in load.wrong(st.passes) { st.wrong(t0, &mut lines, st.passes + 1, pattern, count, &first); }
    st.passes += 1;
    st.progress(t0);
    Ok(())
}

fn test(load: &mut dyn Load, t0: Instant, seconds: u64, st: &mut State) -> Result<Halt, vk::Result> {
    // --seconds is the test time after start-up: the first calibration and reference do not count against it.
    let mut deadline = None;
    let mut n = 1024;
    let mut sent = [t0; DEPTH];
    for seed in 1u32.. {
        if let Some(h) = halt(deadline) { return Ok(h); }
        // Clocks may have settled since the last seed.
        let fits = calibrate(n, |n| {
            let (t, wrong) = load.timed(n, seed)?;
            let mut lines = 0;
            for (pattern, count, first) in wrong { st.wrong(t0, &mut lines, st.passes + 1, pattern, count, &first); }
            Ok(t)
        })?;
        if let Some(h) = halt(deadline) { return Ok(h); }
        let Some(fits) = fits else { return Ok(Halt::TooSlow) };
        n = fits;
        if !load.prepare(n, seed, t0, st)? { return Ok(Halt::Unstable); }
        let deadline_now = *deadline.get_or_insert_with(|| {
            load.ctx().reset_meter();
            Instant::now() + Duration::from_secs(seconds)
        });
        let rotate_at = Instant::now() + ROTATE;
        // Every pass finishes in the order it was sent, so st.passes is also the oldest one in flight.
        let mut next = st.passes;
        while halt(deadline).is_none() && Instant::now() < rotate_at.min(deadline_now) {
            if next - st.passes == load.ctx().depth() as u64 {
                reap(load, &sent, t0, st)?;
                continue;  // the wait was long: look at the clock and the stop flag again before sending more
            }
            sent[(next % DEPTH as u64) as usize] = Instant::now();
            load.send(next, n, seed)?;
            next += 1;
        }
        // What is in flight was tested too, and the next seed needs the GPU to itself.
        while st.passes < next { reap(load, &sent, t0, st)?; }
    }
    unreachable!("the seed loop only ends through a return")
}

pub fn run(pci: &str, seconds: u64, kind: Kind) -> i32 {
    let (_entry, instance) = device::open().unwrap_or_else(|e| init_failed(&e));
    let gpus = device::list(&instance).unwrap_or_else(|e| init_failed(&e));
    let gpu = device::find(&gpus, pci).unwrap_or_else(|e| init_failed(&e));
    let ctx = Ctx::new(&instance, gpu).unwrap_or_else(|e| init_failed(&format!("could not create the Vulkan device: {e}")));
    let no_pipeline = |e: vk::Result| -> ! { init_failed(&format!("could not set up the compute pipeline: {e}")) };
    let mut load: Box<dyn Load> = match kind {
        Kind::Classic => {
            let (heap, ..) = ctx.heap_budget();
            let alloc = || ctx.buffer(BYTES, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Device(heap));
            let (Ok(cur), Ok(reference)) = (alloc(), alloc()) else { init_failed("could not allocate the output buffers") };
            Box::new(Classic::new(ctx, &cur, &reference).unwrap_or_else(|e| no_pipeline(e)))
        }
        Kind::Exact => Box::new(Exact::new(ctx).unwrap_or_else(|e| no_pipeline(e))),
    };
    // bytes: what one run checks; there is no chunking in this mode.
    emit(&json!({"ev": "start", "mode": "core", "load": kind.name(), "pci": gpu.pci, "name": gpu.name, "driver": gpu.driver, "bytes": BYTES, "chunks": 1}));

    let t0 = Instant::now();
    let mut st = State::default();
    let outcome = test(load.as_mut(), t0, seconds, &mut st);
    let t = t0.elapsed().as_secs_f64();
    st.gpu = load.ctx().measured();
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
            n = calibrate(n, |n| Ok(time(n))).unwrap().unwrap();
            assert!(time(n) <= 0.25 && (time(n) >= 0.05 || n == 1 << 20), "{per_iteration}: {n} takes {}", time(n));
        }
        // What comes back was timed: a GPU that always says 49 ms, one that gets slower on every try, one too slow.
        let mut timed = vec![];
        let n = calibrate(1024, |n| { timed.push(n); Ok(0.049) }).unwrap().unwrap();
        assert_eq!(timed.last(), Some(&n));
        let mut t = 0.02;
        assert_eq!(calibrate(1024, |_| { t *= 4.0; Ok(t) }), Ok(Some(1024)));  // 80 ms: accepted at once
        assert_eq!(calibrate(1024, |_| Ok(0.3)), Ok(None));
        assert_eq!(calibrate(1, |_| Ok(5.0)), Ok(None));
        assert_eq!(calibrate(1024, |_| Err(vk::Result::ERROR_DEVICE_LOST)), Err(vk::Result::ERROR_DEVICE_LOST));
    }
}
