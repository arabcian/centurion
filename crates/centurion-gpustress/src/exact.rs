//! Core test loads whose every result is known (docs/GPUSTRESS.md §5a-§5c): f32 arithmetic checked in exact.wgsl against the integer unit and here, for a few invocations a pass, against the CPU.
//! No run is a reference for another, so a fault that repeats the same way every time is found too.
//! `Known` runs and checks them; `Exact` is the plain load, `Step` the same work in pieces of changing size with
//! pauses between, and droop.rs the one with memory stalls.
use crate::cores::{calibrate, halt, supported, Halt, Load, Log, Wrong, GROUP, INVOCATIONS, NO_PERTURB};
use crate::ctx::{self, Buf, Ctx, Mem, DEPTH, REGION};
use ash::vk;
use std::rc::Rc;
use std::time::{Duration, Instant};

const SPV: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/exact.spv"));
/// Invocations whose end state the CPU computes too, one per 65536; which ones changes with the seed. Few
/// enough that this takes milliseconds while two more passes wait on the GPU.
const SAMPLES: u32 = INVOCATIONS >> 16;

pub fn hash(x: u32) -> u32 {
    let mut h = x;
    h ^= h >> 16;
    h = h.wrapping_mul(0x85eb_ca6b);
    h ^= h >> 13;
    h = h.wrapping_mul(0xc2b2_ae35);
    h ^ (h >> 16)
}

/// a, b < 2^12 and c < 2^13 of a state: a * b + c is at most 2^24, so an f32 holds it (and a * b) exactly.
fn operands(s: u32) -> (u32, u32, u32) { (s & 0xfff, (s >> 12) & 0xfff, s >> 19) }

/// The droop load's table: word i holds next(i), one cycle through all of them (exact.wgsl).
fn next(i: u32, mask: u32) -> u32 { i.wrapping_mul(0x915f_77f5).wrapping_add(0x9e37_79b9) & mask }

/// What one dispatch runs per word: `n` steps, or with `burst` > 0 (droop) `n` times a burst of steps and then `reads`
/// dependent reads of a table of `mask` + 1 words.
#[derive(Clone, Copy, PartialEq, Debug)]
pub struct Work { pub n: u32, pub burst: u32, pub reads: u32, pub mask: u32 }

impl Work {
    pub fn steps(n: u32) -> Work { Work { n, burst: 0, reads: 0, mask: 0 } }
}

/// End state of one word (lane) of exact.wgsl, with integers only.
fn end_state(seed: u32, word: u32, w: Work) -> u32 {
    fn mix(s: u32, result: u32) -> u32 {
        let x = (s ^ result).wrapping_mul(0x9E37_79B1);
        x ^ (x >> 15)
    }
    let steps = |mut s: u32, n: u32| {
        for _ in 0..n {
            let (a, b, c) = operands(s);
            s = mix(s, a * b + c);
        }
        s
    };
    let mut s = hash(word ^ hash(seed));
    if w.burst == 0 { return steps(s, w.n); }
    for _ in 0..w.n {
        s = steps(s, w.burst);
        s = mix(s, (0..w.reads).fold(s, |x, _| next(x & w.mask, w.mask)));
    }
    s
}

/// Low 16 bits of the invocations sampled with this seed.
fn sampled(seed: u32) -> u32 { hash(seed) & 0xffff }

/// The words the CPU checks: (word index, end state).
fn expected(seed: u32, w: Work) -> Vec<(u32, u32)> {
    (0..SAMPLES * 4).map(|k| {
        let word = (((k / 4) << 16) | sampled(seed)) * 4 + k % 4;
        (word, end_state(seed, word, w))
    }).collect()
}

/// The disturbed invocations of the load's `pass`th pass (from 0), (f32 chain only, both chains), in the fault-inject build. The first
/// is what the shader finds; the second it cannot see, only the CPU's samples can.
fn perturbed(pass: u64, seed: u32) -> (u32, u32) {
    if !cfg!(feature = "fault-inject") { return (NO_PERTURB, NO_PERTURB); }
    let both = (3 << 16) | sampled(seed);
    match pass {
        2 => { eprintln!("fault-inject: word {}", 12345 * 4); (12345, NO_PERTURB) }
        4 => { eprintln!("fault-inject: sampled word {}", both * 4); (NO_PERTURB, both) }
        _ => (NO_PERTURB, NO_PERTURB),
    }
}

/// Patterns of the `error` lines: found by the shader, found by the CPU.
pub type Names = (&'static str, &'static str);

pub struct Known {
    pub ctx: Rc<Ctx>,
    set: vk::DescriptorSet,
    layout: vk::PipelineLayout,
    exact: vk::Pipeline,
    droop: vk::Pipeline,
    fill: vk::Pipeline,
    found: Buf,    // a region per slot
    samples: Buf,  // the same: 16 invocations x (4 end states of the f32 chains, 4 of the integer ones)
    want: [Vec<(u32, u32)>; DEPTH],
    sent: u64,     // passes of this load
}

/// Words of the table one dispatch fills.
const FILL_WORDS: u32 = 1 << 23;

impl Known {
    /// `table`: the droop load's, a power of two of words.
    pub fn new(ctx: Rc<Ctx>, table: Option<&Buf>) -> Result<Known, vk::Result> {
        if !supported(&ctx) { return Err(vk::Result::ERROR_FEATURE_NOT_PRESENT); }
        let (st, dy) = (vk::DescriptorType::STORAGE_BUFFER, vk::DescriptorType::STORAGE_BUFFER_DYNAMIC);
        let kinds = [dy, dy, st];
        let (dsl, layout) = ctx.layout(&kinds, 36)?;
        let host = || ctx.buffer(REGION * DEPTH as u64, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Host);
        let (found, samples) = (host()?, host()?);
        let none = host()?;  // the binding needs a buffer; `exact` does not touch it
        let set = ctx.sets(dsl, &kinds, 1)?[0];
        ctx.bind(set, &[(dy, &found), (dy, &samples), (st, table.unwrap_or(&none))]);
        let module = ctx.module(SPV)?;
        let [exact, droop, fill] = [ctx.pipeline(layout, module, c"exact")?, ctx.pipeline(layout, module, c"droop")?, ctx.pipeline(layout, module, c"table_fill")?];
        Ok(Known { ctx, set, layout, exact, droop, fill, found, samples, want: Default::default(), sent: 0 })
    }

    fn record(&self, d: &ash::Device, cmd: vk::CommandBuffer, pipeline: vk::Pipeline, slot: usize, params: [u32; 9], groups: (u32, u32)) {
        let offset = slot as u32 * REGION as u32;
        // SAFETY: recording into a command buffer `Ctx::send` has begun, with handles made by `new`.
        unsafe {
            d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, pipeline);
            d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, self.layout, 0, &[self.set], &[offset, offset]);
            d.cmd_push_constants(cmd, self.layout, vk::ShaderStageFlags::COMPUTE, 0, &ctx::bytes(params));
            d.cmd_dispatch(cmd, groups.0, groups.1, 1);
        }
    }

    /// Writes the table (`mask` + 1 words) unless told to stop. Nothing else may be in flight.
    pub fn fill_table(&self, mask: u32, until: Option<Instant>) -> Result<(), vk::Result> {
        let mut at = 0u32;
        while at <= mask && halt(until).is_none() {
            let words = FILL_WORDS.min(mask - at + 1);
            self.ctx.submit(|d, cmd| self.record(d, cmd, self.fill, 0, [at, 0, 0, NO_PERTURB, NO_PERTURB, 0, words, 0, mask], (words.div_ceil(GROUP * 4), 1)))?;
            at += words;
        }
        Ok(())
    }

    /// Submits a checked run in `slot`. `disturb` is (f32 chain only, both chains, lanes of the first).
    pub fn submit(&mut self, slot: usize, w: Work, seed: u32, disturb: (u32, u32, u32)) -> Result<(), vk::Result> {
        self.want[slot] = expected(seed, w);
        self.found.reset_findings(slot);
        // Left at values no pass expects, so a dispatch that never ran does not look like a correct one.
        for (k, &(_, want)) in self.want[slot].iter().enumerate() {
            for at in places(k) { self.samples.set(ctx::word(slot, at), !want); }
        }
        let (one, both, lanes) = disturb;
        let pipeline = if w.burst == 0 { self.exact } else { self.droop };
        self.ctx.send(slot, |d, cmd| self.record(d, cmd, pipeline, slot,
            [w.n, seed, sampled(seed), one, both, lanes, w.burst, w.reads, w.mask], (INVOCATIONS / GROUP, 1)))
    }

    /// Submits pass `pass` of the test. The data changes every pass: nothing has to be run twice to be compared.
    pub fn pass(&mut self, pass: u64, w: Work) -> Result<(), vk::Result> {
        let seed = pass as u32 + 1;
        let (one, both) = perturbed(self.sent, seed);
        self.sent += 1;
        self.submit((pass % DEPTH as u64) as usize, w, seed, (one, both, 1))
    }

    /// One run on its own. Checked like any other: a fault does not wait for the calibration to end.
    pub fn timed(&mut self, w: Work, seed: u32, names: Names, log: &mut Log) -> Result<f64, vk::Result> {
        let t = Instant::now();
        self.submit(0, w, seed, (NO_PERTURB, NO_PERTURB, 0))?;
        self.ctx.wait(0, t)?;
        let t = t.elapsed().as_secs_f64();
        log.wrong(self.findings(0, names));
        Ok(t)
    }

    /// The findings of the finished run in `slot`.
    pub fn findings(&self, slot: usize, names: Names) -> Vec<Wrong> {
        let (count, first) = self.found.mismatches(slot);
        let mut cpu = Vec::new();
        for (k, &(word, want)) in self.want[slot].iter().enumerate() {
            let [s, t] = places(k).map(|at| self.samples.get(ctx::word(slot, at)));
            if s == want && t == want { continue; }
            // Chains that differ are the shader's to count; only its first 16 say which words those were, so beyond
            // that it is taken at its word. A sample it did not report (a lost write) counts here.
            if s != t && (count as usize > first.len() || first.iter().any(|f| f[0] == word as u64)) { continue; }
            cpu.push([word as u64, want as u64, if s != want { s } else { t } as u64]);
        }
        let mut stats = ctx::ErrorStats::default();
        for &[word, want, got] in &cpu { stats.add(word, want as u32, got as u32); }
        vec![(names.0, count, first, self.found.error_stats(slot)), (names.1, cpu.len() as u32, cpu, stats)]
    }
}

/// Where sample `k` is in a region: the end state of its f32 chain and of its integer chain.
fn places(k: usize) -> [usize; 2] { let at = k / 4 * 8 + k % 4; [at, at + 4] }

const EXACT: Names = ("exact", "exact_cpu");
const STEP: Names = ("step", "step_cpu");

pub struct Exact { known: Known, n: u32 }

impl Exact {
    pub fn new(ctx: Rc<Ctx>) -> Result<Exact, vk::Result> { Ok(Exact { known: Known::new(ctx, None)?, n: 1024 }) }
}

impl Load for Exact {
    fn ready(&mut self, seed: u32, log: &mut Log) -> Result<Option<Halt>, vk::Result> {
        let Some((n, _)) = calibrate(self.n, log.until, |n| self.known.timed(Work::steps(n), seed, EXACT, log))? else { return Ok(Some(Halt::TooSlow)) };
        self.n = n;
        Ok(None)
    }
    fn send(&mut self, pass: u64) -> Result<(), vk::Result> { self.known.pass(pass, Work::steps(self.n)) }
    fn wrong(&self, pass: u64) -> Vec<Wrong> { self.known.findings((pass % DEPTH as u64) as usize, EXACT) }
}

/// Load steps: the exact work in pieces of 10 to 100 % of a calibrated run, each after a pause of 1 to 200 ms with the
/// GPU idle, so it goes through its clocks and voltages. The sizes and pauses are the same every time.
pub struct Step { known: Known, n: u32, sent: u32 }

impl Step {
    pub fn new(ctx: Rc<Ctx>) -> Result<Step, vk::Result> { Ok(Step { known: Known::new(ctx, None)?, n: 1024, sent: 0 }) }
}

/// (percent of a full run, pause before it in ms) of the `k`th piece.
fn piece(k: u32) -> (u32, u64) {
    let h = hash(k ^ 0x5eed_57e9);
    (10 + (h & 0xffff) % 91, 1 + (h >> 16) as u64 % 200)
}

impl Load for Step {
    fn ready(&mut self, seed: u32, log: &mut Log) -> Result<Option<Halt>, vk::Result> {
        let Some((n, _)) = calibrate(self.n, log.until, |n| self.known.timed(Work::steps(n), seed, STEP, log))? else { return Ok(Some(Halt::TooSlow)) };
        self.n = n;
        Ok(None)
    }
    fn pause(&self) -> Option<Duration> { Some(Duration::from_millis(piece(self.sent).1)) }
    fn send(&mut self, pass: u64) -> Result<(), vk::Result> {
        let n = (self.n as u64 * piece(self.sent).0 as u64 / 100).max(1) as u32;
        self.sent += 1;
        self.known.pass(pass, Work::steps(n))
    }
    fn wrong(&self, pass: u64) -> Vec<Wrong> { self.known.findings((pass % DEPTH as u64) as usize, STEP) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::device;

    /// The premise: every a * b + c the test can ask for is exact in f32, fused or not.
    #[test]
    fn every_step_is_exact_in_f32() {
        for a in 0..1u32 << 12 {
            for b in 0..1u32 << 12 {
                for c in [0, 1, 4095, 8191] {
                    let want = a * b + c;
                    let (x, y, z) = (a as f32, b as f32, c as f32);
                    let (separate, fused) = (x * y + z, x.mul_add(y, z));
                    if separate as u32 != want || fused as u32 != want || separate != fused { panic!("{a} * {b} + {c}"); }
                }
            }
        }
        assert_eq!(operands(u32::MAX), (4095, 4095, 8191));
        assert_eq!(4095 * 4095 + 8191, 1 << 24);
    }

    #[test]
    fn samples_are_spread_over_the_run_and_move_with_the_seed() {
        let words: Vec<u32> = expected(7, Work::steps(1)).iter().map(|w| w.0).collect();
        assert_eq!(words.len(), 64);
        assert!(words.iter().all(|w| *w < INVOCATIONS * 4) && words.windows(2).all(|w| w[0] < w[1]));
        assert_ne!(sampled(7), sampled(8));
    }

    /// exact.wgsl on a CPU device (lavapipe) against `end_state`: no word of any invocation differs in the
    /// shader, and the CPU agrees with the samples; with another n than was run it must not.
    #[test]
    fn shader_matches_rust() {
        let Ok((_entry, instance)) = device::open() else { eprintln!("skipped: no Vulkan"); return; };
        let gpus = device::list(&instance).unwrap();
        let Some(gpu) = gpus.iter().find(|g| g.kind == "cpu") else { eprintln!("skipped: no CPU Vulkan device"); return; };
        let mut rig = Known::new(Rc::new(Ctx::new(&instance, gpu).unwrap()), None).unwrap();
        fn run(rig: &mut Known, slot: usize, n: u32, seed: u32, disturb: (u32, u32, u32)) {
            let t = Instant::now();
            rig.submit(slot, Work::steps(n), seed, disturb).unwrap();
            rig.ctx.wait(slot, t).unwrap();
        }
        const NONE: (u32, u32, u32) = (NO_PERTURB, NO_PERTURB, 0);
        for (slot, n, seed) in [(2, 1, 1), (0, 2, 5), (1, 333, 70_001), (2, 64, u32::MAX)] {
            run(&mut rig, slot, n, seed, NONE);
            for (pattern, count, first, _) in rig.findings(slot, EXACT) { assert_eq!((count, first), (0, vec![]), "{pattern} n {n} seed {seed}"); }
            rig.want[slot] = expected(seed, Work::steps(n + 1));
            assert_eq!(rig.findings(slot, EXACT)[1].1, SAMPLES * 4);
        }
        // Each lane alone: its f32 chain is really its own. The word is a sampled one, and is counted once.
        let id = (2 << 16) | sampled(9);
        for lane in 0..4 {
            run(&mut rig, 0, 50, 9, (id, NO_PERTURB, 1 << lane));
            let found = rig.findings(0, EXACT);
            assert_eq!((found[0].1, found[0].2[0][0], found[1].1), (1, (id * 4 + lane) as u64, 0), "lane {lane}");
        }
        // Both chains alike: only the CPU sees it.
        run(&mut rig, 0, 50, 9, (NO_PERTURB, id, 0));
        let found = rig.findings(0, EXACT);
        assert_eq!((found[0].1, found[1].1, found[1].2[0][0]), (0, 1, id as u64 * 4));
        // A sample that never arrived, in one chain or in both, without a word from the shader.
        for lost in [&[0][..], &[1], &[0, 1]] {
            run(&mut rig, 0, 50, 9, NONE);
            let (word, want) = rig.want[0][5];
            for &l in lost { rig.samples.set(ctx::word(0, places(5)[l]), !want); }
            let found = rig.findings(0, EXACT);
            assert_eq!((found[0].1, &found[1].2[..]), (0, &[[word as u64, want as u64, !want as u64]][..]), "{lost:?}");
        }
    }

    /// The droop load against the CPU: every lane, any burst and number of reads, a disturbed chain, and a wrong
    /// word in the table, which only the reads can find.
    #[test]
    fn droop_matches_rust() {
        let Ok((_entry, instance)) = device::open() else { eprintln!("skipped: no Vulkan"); return; };
        let gpus = device::list(&instance).unwrap();
        let Some(gpu) = gpus.iter().find(|g| g.kind == "cpu") else { eprintln!("skipped: no CPU Vulkan device"); return; };
        let ctx = Rc::new(Ctx::new(&instance, gpu).unwrap());
        const MASK: u32 = (1 << 16) - 1;
        let table = ctx.buffer((MASK as u64 + 1) * 4, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Host).unwrap();
        let mut rig = Known::new(ctx, Some(&table)).unwrap();
        rig.fill_table(MASK, None).unwrap();
        // One cycle through every word, so no chain of reads ends in a short loop.
        let mut at = 0;
        for k in 0..=MASK {
            assert_eq!(table.get(at as usize), next(at, MASK));
            at = table.get(at as usize);
            assert!(at != 0 || k == MASK, "back after {k}");
        }
        assert_eq!(at, 0);
        let mut run = |w: Work, disturb: (u32, u32, u32)| {
            let t = Instant::now();
            rig.submit(1, w, 9, disturb).unwrap();
            rig.ctx.wait(1, t).unwrap();
            let f = rig.findings(1, ("droop", "droop_cpu"));
            ((f[0].1, f[0].2.first().map(|w| w[0] as u32)), (f[1].1, f[1].2.first().map(|w| w[0] as u32)))
        };
        const NONE: (u32, u32, u32) = (NO_PERTURB, NO_PERTURB, 0);
        let id = (2 << 16) | sampled(9);
        for (n, burst, reads) in [(1, 1, 1), (3, 16, 8), (5, 7, 2)] {
            let w = Work { n, burst, reads, mask: MASK };
            assert_eq!(run(w, NONE), ((0, None), (0, None)), "{w:?}");
            for lane in 0..4 { assert_eq!(run(w, (id, NO_PERTURB, 1 << lane)), ((1, Some(id * 4 + lane)), (0, None)), "{w:?}"); }
            assert_eq!(run(w, (NO_PERTURB, id, 0)), ((0, None), (1, Some(id * 4))), "{w:?}");
        }
        for w in [777, MASK as usize] {
            table.set(w, table.get(w) ^ 0x8000_0001);  // also points outside the table
            assert!(run(Work { n: 3, burst: 4, reads: 8, mask: MASK }, NONE).0 .0 > 0);
            table.set(w, next(w as u32, MASK));
        }
    }

    #[test]
    fn step_pieces_cover_the_range() {
        let all: Vec<_> = (0..500).map(piece).collect();
        assert!(all.iter().all(|&(p, ms)| (10..=100).contains(&p) && (1..=200).contains(&ms)));
        assert!(all.iter().any(|p| p.0 < 15) && all.iter().any(|p| p.0 > 95) && all.iter().any(|p| p.1 < 10) && all.iter().any(|p| p.1 > 190));
    }
}
