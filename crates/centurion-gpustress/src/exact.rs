//! The `exact` load of the core test (docs/GPUSTRESS.md §5a): f32 arithmetic whose every result is known,
//! checked in exact.wgsl against the integer unit and here, for a few invocations a pass, against the CPU.
//! No run is a reference for another, so a fault that repeats the same way every time is found too.
use crate::cores::{supported, Load, Wrong, GROUP, INVOCATIONS, NO_PERTURB};
use crate::ctx::{self, Buf, Ctx, Mem, DEPTH, REGION};
use ash::vk;
use std::time::Instant;

const SPV: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/exact.spv"));
/// Invocations whose end state the CPU computes too, one per 65536; which ones changes with the seed. Few
/// enough that this takes milliseconds while two more passes wait on the GPU.
const SAMPLES: u32 = INVOCATIONS >> 16;

fn hash(x: u32) -> u32 {
    let mut h = x;
    h ^= h >> 16;
    h = h.wrapping_mul(0x85eb_ca6b);
    h ^= h >> 13;
    h = h.wrapping_mul(0xc2b2_ae35);
    h ^ (h >> 16)
}

/// a, b < 2^12 and c < 2^13 of a state: a * b + c is at most 2^24, so an f32 holds it (and a * b) exactly.
fn operands(s: u32) -> (u32, u32, u32) { (s & 0xfff, (s >> 12) & 0xfff, s >> 19) }

/// End state of one word (lane) of exact.wgsl after `n` steps, with integers only.
fn end_state(seed: u32, word: u32, n: u32) -> u32 {
    let mut s = hash(word ^ hash(seed));
    for _ in 0..n {
        let (a, b, c) = operands(s);
        let x = (s ^ (a * b + c)).wrapping_mul(0x9E37_79B1);
        s = x ^ (x >> 15);
    }
    s
}

/// Low 16 bits of the invocations sampled with this seed.
fn sampled(seed: u32) -> u32 { hash(seed) & 0xffff }

/// The words the CPU checks: (word index, end state).
fn expected(seed: u32, n: u32) -> Vec<(u32, u32)> {
    (0..SAMPLES * 4).map(|k| {
        let word = (((k / 4) << 16) | sampled(seed)) * 4 + k % 4;
        (word, end_state(seed, word, n))
    }).collect()
}

/// The disturbed invocations of a pass, (f32 chain only, both chains), in the fault-inject build. The first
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

pub struct Exact {
    ctx: Ctx,
    set: vk::DescriptorSet,
    layout: vk::PipelineLayout,
    pipeline: vk::Pipeline,
    found: Buf,    // a region per slot
    samples: Buf,  // the same: 16 invocations x (4 end states of the f32 chains, 4 of the integer ones)
    want: [Vec<(u32, u32)>; DEPTH],
}

impl Exact {
    pub fn new(ctx: Ctx) -> Result<Exact, vk::Result> {
        if !supported(&ctx) { return Err(vk::Result::ERROR_FEATURE_NOT_PRESENT); }
        let dy = vk::DescriptorType::STORAGE_BUFFER_DYNAMIC;
        let (dsl, layout) = ctx.layout(&[dy, dy], 24)?;
        let host = || ctx.buffer(REGION * DEPTH as u64, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Host);
        let (found, samples) = (host()?, host()?);
        let set = ctx.sets(dsl, &[dy, dy], 1)?[0];
        ctx.bind(set, &[(dy, &found), (dy, &samples)]);
        let pipeline = ctx.pipeline(layout, ctx.module(SPV)?, c"exact")?;
        Ok(Exact { ctx, set, layout, pipeline, found, samples, want: Default::default() })
    }

    fn record(&self, d: &ash::Device, cmd: vk::CommandBuffer, slot: usize, params: [u32; 6]) {
        let offset = slot as u32 * REGION as u32;
        // SAFETY: recording into a command buffer `Ctx::send` has begun, with handles made by `new`.
        unsafe {
            d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, self.pipeline);
            d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, self.layout, 0, &[self.set], &[offset, offset]);
            d.cmd_push_constants(cmd, self.layout, vk::ShaderStageFlags::COMPUTE, 0, &ctx::bytes(params));
            d.cmd_dispatch(cmd, INVOCATIONS / GROUP, 1, 1);
        }
    }

    /// Submits a checked run in `slot`. `disturb` is (f32 chain only, both chains, lanes of the first).
    fn submit(&mut self, slot: usize, n: u32, seed: u32, disturb: (u32, u32, u32)) -> Result<(), vk::Result> {
        self.want[slot] = expected(seed, n);
        self.found.set(ctx::word(slot, 0), 0);
        // Left at values no pass expects, so a dispatch that never ran does not look like a correct one.
        for (k, &(_, want)) in self.want[slot].iter().enumerate() {
            for at in places(k) { self.samples.set(ctx::word(slot, at), !want); }
        }
        let (one, both, lanes) = disturb;
        self.ctx.send(slot, |d, cmd| self.record(d, cmd, slot, [n, seed, sampled(seed), one, both, lanes]))
    }

    /// The findings of the finished run in `slot`.
    fn findings(&self, slot: usize) -> Vec<Wrong> {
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
        vec![("exact", count, first), ("exact_cpu", cpu.len() as u32, cpu)]
    }
}

/// Where sample `k` is in a region: the end state of its f32 chain and of its integer chain.
fn places(k: usize) -> [usize; 2] { let at = k / 4 * 8 + k % 4; [at, at + 4] }

impl Load for Exact {
    fn ctx(&self) -> &Ctx { &self.ctx }

    /// Checked like any other run: a fault does not wait for the calibration to end.
    fn timed(&mut self, n: u32, seed: u32) -> Result<(f64, Vec<Wrong>), vk::Result> {
        let t = Instant::now();
        self.submit(0, n, seed, (NO_PERTURB, NO_PERTURB, 0))?;
        self.ctx.wait(0, t)?;
        Ok((t.elapsed().as_secs_f64(), self.findings(0)))
    }

    /// The data changes every pass: nothing has to be run twice to be compared.
    fn send(&mut self, pass: u64, n: u32, _seed: u32) -> Result<(), vk::Result> {
        let seed = pass as u32 + 1;
        let (one, both) = perturbed(pass, seed);
        self.submit((pass % DEPTH as u64) as usize, n, seed, (one, both, 1))
    }

    fn wrong(&self, pass: u64) -> Vec<Wrong> { self.findings((pass % DEPTH as u64) as usize) }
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
        let words: Vec<u32> = expected(7, 1).iter().map(|w| w.0).collect();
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
        let mut rig = Exact::new(Ctx::new(&instance, gpu).unwrap()).unwrap();
        fn run(rig: &mut Exact, slot: usize, n: u32, seed: u32, disturb: (u32, u32, u32)) {
            let t = Instant::now();
            rig.submit(slot, n, seed, disturb).unwrap();
            rig.ctx.wait(slot, t).unwrap();
        }
        const NONE: (u32, u32, u32) = (NO_PERTURB, NO_PERTURB, 0);
        for (slot, n, seed) in [(2, 1, 1), (0, 2, 5), (1, 333, 70_001), (2, 64, u32::MAX)] {
            run(&mut rig, slot, n, seed, NONE);
            for (pattern, count, first) in rig.findings(slot) { assert_eq!((count, first), (0, vec![]), "{pattern} n {n} seed {seed}"); }
            rig.want[slot] = expected(seed, n + 1);
            assert_eq!(rig.findings(slot)[1].1, SAMPLES * 4);
        }
        // Each lane alone: its f32 chain is really its own. The word is a sampled one, and is counted once.
        let id = (2 << 16) | sampled(9);
        for lane in 0..4 {
            run(&mut rig, 0, 50, 9, (id, NO_PERTURB, 1 << lane));
            let found = rig.findings(0);
            assert_eq!((found[0].1, found[0].2[0][0], found[1].1), (1, (id * 4 + lane) as u64, 0), "lane {lane}");
        }
        // Both chains alike: only the CPU sees it.
        run(&mut rig, 0, 50, 9, (NO_PERTURB, id, 0));
        let found = rig.findings(0);
        assert_eq!((found[0].1, found[1].1, found[1].2[0][0]), (0, 1, id as u64 * 4));
        // A sample that never arrived, in one chain or in both, without a word from the shader.
        for lost in [&[0][..], &[1], &[0, 1]] {
            run(&mut rig, 0, 50, 9, NONE);
            let (word, want) = rig.want[0][5];
            for &l in lost { rig.samples.set(ctx::word(0, places(5)[l]), !want); }
            let found = rig.findings(0);
            assert_eq!((found[0].1, &found[1].2[..]), (0, &[[word as u64, want as u64, !want as u64]][..]), "{lost:?}");
        }
        // The calibration's runs are checked as well.
        assert!(rig.timed(10, 3).unwrap().1.iter().all(|w| w.1 == 0));
    }
}
