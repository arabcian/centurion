//! VRAM mode (docs/GPUSTRESS.md §4): fills the device-local memory with patterns whose value depends only
//! on (pattern, global word index, pass seed) and reads them back, counting every wrong word.
use crate::ctx::{self, Buf, Ctx, Mem, DEPTH, REGION};
use crate::device;
use crate::{emit, end, init_failed, vk_end, State, STOP};
use ash::vk;
use serde_json::json;
use std::collections::VecDeque;
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

const MIB: u64 = 1 << 20;
const MIN_BYTES: u64 = 64 * MIB;   // less than this tests too little to mean anything
const KEEP_FREE: u64 = 256 * MIB;  // the desktop is using this GPU too
const CHUNK_BYTES: u64 = 256 * MIB;
/// What one submission should take: many chunks together, so the GPU does not wait for the host after each.
const TARGET_S: f64 = 0.075;
/// Passes one submission may touch (small amounts of memory on a fast card): each reports in its own region.
const PASSES: usize = 16;
const GROUP_WORDS: u64 = 256 * 4;  // one workgroup of vram.wgsl: 256 invocations x 4 words
const PATTERNS: [&str; 5] = ["addr", "walk1", "walk0", "solid", "random"];
const SPV: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/vram.spv"));

// The patterns in Rust: the fault injection and the unit test need the expected value on the host, and
// the test runs vram.wgsl to prove both copies agree. The shader only has 32-bit integers, so the global
// word index (u64) travels as two halves and addr / random mix hash(high half) in: words 2^32 apart (16 GiB)
// still differ. walk1 / walk0 depend on the index mod 32 only, which 2^32 does not change.
#[cfg(any(test, feature = "fault-inject"))]
fn hash(x: u32) -> u32 {
    let mut h = x;
    h ^= h >> 16;
    h = h.wrapping_mul(0x85eb_ca6b);
    h ^= h >> 13;
    h = h.wrapping_mul(0xc2b2_ae35);
    h ^ (h >> 16)
}

#[cfg(any(test, feature = "fault-inject"))]
fn value(pattern: u32, word: u64, seed: u32, phase: u32) -> u32 {
    let (index, hi) = (word as u32, (word >> 32) as u32);
    match pattern {
        0 => index ^ hash(seed) ^ hash(hi),
        1 => 1u32 << (index.wrapping_add(seed) % 32),
        2 => !(1u32 << (index.wrapping_add(seed) % 32)),
        3 => if seed.wrapping_add(phase) & 1 == 1 { u32::MAX } else { 0 },
        _ => hash(index ^ hash(seed.wrapping_add(0x9e37_79b9)) ^ hash(hi)),
    }
}

/// 2D dispatch size for `words` words, None when the device cannot run 256-wide groups or that many.
fn dims(l: &vk::PhysicalDeviceLimits, words: u64) -> Option<(u32, u32)> {
    let groups = words.div_ceil(GROUP_WORDS).max(1);
    let x = groups.min(l.max_compute_work_group_count[0] as u64);
    let y = groups.div_ceil(x);
    (y <= l.max_compute_work_group_count[1] as u64 && l.max_compute_work_group_size[0] >= 256 && l.max_compute_work_group_invocations >= 256)
        .then_some((x as u32, y as u32))
}

struct Rig {
    ctx: Ctx,
    chunks: Vec<Buf>,
    sets: Vec<vk::DescriptorSet>,
    stride: u32,  // words per chunk in the global word index (every chunk but the last is this big)
    layout: vk::PipelineLayout,
    fill: vk::Pipeline,
    verify: vk::Pipeline,
    found: Buf,  // PASSES regions per slot: mismatch count, the first 16 as (index, expected, actual), their high halves
}

/// One dispatch: `fill` or `verify` over one chunk.
#[derive(Clone, Copy, PartialEq, Debug)]
struct Step { pass: u64, phase: u32, verify: bool, chunk: usize }

impl Step {
    const FIRST: Step = Step { pass: 1, phase: 0, verify: false, chunk: 0 };
    fn pattern(self) -> u32 { ((self.pass - 1) % PATTERNS.len() as u64) as u32 }
    /// The solid pattern runs twice in a pass, with the inverse the second time.
    fn last_phase(self) -> u32 { (self.pattern() == 3) as u32 }
    /// The last dispatch of its pass.
    fn ends_pass(self, chunks: usize) -> bool { self.verify && self.phase == self.last_phase() && self.chunk + 1 == chunks }
    /// Dispatches of one stage touch different chunks and may overlap; a new stage waits for the one before.
    fn stage(self) -> (u64, u32, bool) { (self.pass, self.phase, self.verify) }
    /// The pattern is written to every chunk, then every chunk is checked.
    fn next(self, chunks: usize) -> Step {
        if self.chunk + 1 < chunks { Step { chunk: self.chunk + 1, ..self } }
        else if !self.verify { Step { verify: true, chunk: 0, ..self } }
        else if self.phase < self.last_phase() { Step { phase: self.phase + 1, verify: false, chunk: 0, ..self } }
        else { Step { pass: self.pass + 1, ..Step::FIRST } }
    }
}

/// The next submission from `at` on: as many steps as `budget` bytes allow, at least one.
fn batch(mut at: Step, sizes: &[u64], budget: u64) -> Vec<Step> {
    let (mut out, mut bytes) = (Vec::new(), 0);
    let first = at.pass;
    while out.is_empty() || (bytes + sizes[at.chunk] <= budget && at.pass < first + PASSES as u64) {
        bytes += sizes[at.chunk];
        out.push(at);
        at = at.next(sizes.len());
    }
    out
}

impl Rig {
    fn new(ctx: Ctx, chunks: Vec<Buf>, stride: u32) -> Result<Rig, vk::Result> {
        let biggest = chunks.iter().map(|c| c.size / 4).max().unwrap_or(0);
        dims(&ctx.limits, biggest).ok_or(vk::Result::ERROR_FEATURE_NOT_PRESENT)?;
        let kinds = [vk::DescriptorType::STORAGE_BUFFER, vk::DescriptorType::STORAGE_BUFFER_DYNAMIC];
        let (dsl, layout) = ctx.layout(&kinds, 24)?;
        let found = ctx.buffer(REGION * (PASSES * DEPTH) as u64, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Host)?;
        let sets = ctx.sets(dsl, &kinds, chunks.len() as u32)?;
        for (s, c) in sets.iter().zip(&chunks) {
            ctx.bind(*s, &[(kinds[0], c), (kinds[1], &found)]);
        }
        let module = ctx.module(SPV)?;
        let fill = ctx.pipeline(layout, module, c"fill")?;
        let verify = ctx.pipeline(layout, module, c"verify")?;
        Ok(Rig { ctx, chunks, sets, stride, layout, fill, verify, found })
    }

    /// Submits `steps` together in `slot`, without waiting.
    fn send(&self, slot: usize, steps: &[Step]) -> Result<(), vk::Result> {
        let region = |s: &Step| slot * PASSES + (s.pass - steps[0].pass) as usize;
        for s in steps { self.found.set(ctx::word(region(s), 0), 0); }
        self.ctx.send(slot, |d, cmd| {
            let mut stage = steps[0].stage();
            for s in steps {
                if s.stage() != stage { ctx::shader_barrier(d, cmd); }
                stage = s.stage();
                #[cfg(feature = "fault-inject")]
                if s.pass == 3 && s.phase == 0 && s.verify && s.chunk == 0 { inject(self, d, cmd, s); }
                let words = (self.chunks[s.chunk].size / 4) as u32;
                let (x, y) = dims(&self.ctx.limits, words as u64).expect("Rig::new checked the biggest chunk");
                let base = s.chunk as u64 * self.stride as u64;
                let params = [s.pattern(), s.pass as u32, base as u32, words, s.phase, (base >> 32) as u32];
                // SAFETY: recording into the command buffer `send` has begun, with handles made by `new`.
                unsafe {
                    d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, if s.verify { self.verify } else { self.fill });
                    d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, self.layout, 0, &[self.sets[s.chunk]], &[(region(s) as u64 * REGION) as u32]);
                    d.cmd_push_constants(cmd, self.layout, vk::ShaderStageFlags::COMPUTE, 0, &ctx::bytes(params));
                    d.cmd_dispatch(cmd, x, y, 1);
                }
            }
        })
    }

    /// How many words of the `k`th pass of the finished submission in `slot` were wrong, and the first few.
    fn wrong(&self, slot: usize, k: usize) -> (u32, Vec<[u64; 3]>) {
        let region = slot * PASSES + k;
        let (n, mut first) = self.found.mismatches(region);
        for (i, f) in first.iter_mut().enumerate() { f[0] |= (self.found.get(ctx::word(region, 49 + i)) as u64) << 32; }
        (n, first)
    }
}

enum Halt { Deadline, Stopped }

fn halt(t0: Instant, seconds: u64) -> Option<Halt> {
    if STOP.load(Ordering::SeqCst) { Some(Halt::Stopped) }
    else if t0.elapsed() >= Duration::from_secs(seconds) { Some(Halt::Deadline) }
    else { None }
}

/// Pass 3 only: after its write dispatch a fill flips one bit of one word (the last chunk, so the global
/// index is beyond the first chunk's range whenever there is more than one). The word and the value it
/// should hold go to stderr for the integration test to compare with the `error` line.
#[cfg(feature = "fault-inject")]
fn inject(rig: &Rig, d: &ash::Device, cmd: vk::CommandBuffer, step: &Step) {
    let last = rig.chunks.len() - 1;
    let off = 12345.min(rig.chunks[last].size / 4 - 1);
    let index = last as u64 * rig.stride as u64 + off;
    let want = value(step.pattern(), index, step.pass as u32, step.phase);
    eprintln!("fault-inject: word {index} expected 0x{want:08x}");
    let to_fill = vk::MemoryBarrier::default().src_access_mask(vk::AccessFlags::SHADER_WRITE).dst_access_mask(vk::AccessFlags::TRANSFER_WRITE);
    let from_fill = vk::MemoryBarrier::default().src_access_mask(vk::AccessFlags::TRANSFER_WRITE).dst_access_mask(vk::AccessFlags::SHADER_READ);
    // SAFETY: recording into the command buffer `Ctx::send` has begun.
    unsafe {
        d.cmd_pipeline_barrier(cmd, vk::PipelineStageFlags::COMPUTE_SHADER, vk::PipelineStageFlags::TRANSFER,
            vk::DependencyFlags::empty(), &[to_fill], &[], &[]);
        d.cmd_fill_buffer(cmd, rig.chunks[last].buf, off * 4, 4, want ^ 1);
        d.cmd_pipeline_barrier(cmd, vk::PipelineStageFlags::TRANSFER, vk::PipelineStageFlags::COMPUTE_SHADER,
            vk::DependencyFlags::empty(), &[from_fill], &[], &[]);
    }
}

/// A submission in flight.
struct Flight { slot: usize, sent: Instant, steps: Vec<Step> }

/// Waits for the oldest submission and counts what it found. Returns its speed in bytes per second.
/// `lines` is (pass, error lines printed for it): a pass can span submissions.
fn reap(rig: &Rig, f: &Flight, t0: Instant, lines: &mut (u64, u32), st: &mut State) -> Result<f64, vk::Result> {
    let took = rig.ctx.wait(f.slot, f.sent)?;
    let mut bytes = 0;
    for (i, s) in f.steps.iter().enumerate() {
        bytes += rig.chunks[s.chunk].size;
        if s.verify { st.bytes_checked += rig.chunks[s.chunk].size; }
        if f.steps.get(i + 1).map_or(true, |n| n.pass != s.pass) {  // the pass's last step here
            let (count, first) = rig.wrong(f.slot, (s.pass - f.steps[0].pass) as usize);
            if lines.0 != s.pass { *lines = (s.pass, 0); }
            st.wrong(t0, &mut lines.1, s.pass, PATTERNS[s.pattern() as usize], count, &first);
        }
        if s.ends_pass(rig.chunks.len()) { st.passes += 1; }
    }
    st.progress(t0);
    Ok(bytes as f64 / took.max(1e-6))
}

fn test(rig: &Rig, t0: Instant, seconds: u64, st: &mut State) -> Result<Halt, vk::Result> {
    let sizes: Vec<u64> = rig.chunks.iter().map(|c| c.size).collect();
    let mut flying: VecDeque<Flight> = VecDeque::new();
    let (mut at, mut lines, mut sent) = (Step::FIRST, (0, 0), 0);
    let mut speed = 0.0;  // not known yet: one chunk at a time
    let halted = loop {
        if let Some(h) = halt(t0, seconds) { break h; }
        if flying.len() == DEPTH {
            let now = reap(rig, &flying.pop_front().unwrap(), t0, &mut lines, st)?;
            // Down at once, up by halves: a submission that turns out slower must not come near the driver limits.
            speed = if speed == 0.0 || now < speed { now } else { (speed + now) / 2.0 };
        }
        let steps = batch(at, &sizes, (speed * TARGET_S) as u64);
        at = steps[steps.len() - 1].next(sizes.len());
        let slot = sent % DEPTH;
        let now = Instant::now();
        rig.send(slot, &steps)?;
        flying.push_back(Flight { slot, sent: now, steps });
        sent += 1;
    };
    // What is in flight was tested too.
    for f in flying { reap(rig, &f, t0, &mut lines, st)?; }
    Ok(halted)
}

pub fn run(pci: &str, percent: u32, seconds: u64) -> i32 {
    let (_entry, instance) = device::open().unwrap_or_else(|e| init_failed(&e));
    let gpus = device::list(&instance).unwrap_or_else(|e| init_failed(&e));
    let gpu = device::find(&gpus, pci).unwrap_or_else(|e| init_failed(&e));
    let ctx = Ctx::new(&instance, gpu).unwrap_or_else(|e| init_failed(&format!("could not create the Vulkan device: {e}")));

    let (heap, budget) = ctx.heap_budget();
    let target = (budget * percent as u64 / 100).min(budget.saturating_sub(KEEP_FREE)) & !(MIB - 1);
    let chunk = CHUNK_BYTES.min(ctx.limits.max_storage_buffer_range as u64).min(ctx.max_alloc) & !4095;
    if chunk == 0 { init_failed("the device reports no usable buffer size"); }
    // TRANSFER_DST only for the fault injection's fill.
    let usage = vk::BufferUsageFlags::STORAGE_BUFFER | if cfg!(feature = "fault-inject") { vk::BufferUsageFlags::TRANSFER_DST } else { vk::BufferUsageFlags::empty() };
    let mut chunks = Vec::new();
    let mut got = 0;
    while got < target {
        let size = chunk.min(target - got);
        match ctx.buffer(size, usage, Mem::Device(heap)) {
            Ok(b) => { got += size; chunks.push(b); }
            Err(vk::Result::ERROR_OUT_OF_DEVICE_MEMORY) => break,  // test what was obtained
            Err(e) => init_failed(&format!("could not allocate VRAM: {e}")),
        }
    }
    if got < MIN_BYTES { init_failed("could not allocate enough VRAM"); }

    let rig = Rig::new(ctx, chunks, (chunk / 4) as u32).unwrap_or_else(|e| init_failed(&format!("could not set up the compute pipeline: {e}")));
    emit(&json!({"ev": "start", "mode": "vram", "pci": gpu.pci, "name": gpu.name, "driver": gpu.driver, "bytes": got, "chunks": rig.chunks.len()}));

    let t0 = Instant::now();  // --seconds counts from here, after the start-up
    let mut st = State::default();
    let outcome = test(&rig, t0, seconds, &mut st);
    let t = t0.elapsed().as_secs_f64();
    st.gpu = rig.ctx.measured();
    match outcome {
        Ok(Halt::Stopped) => end("stopped", t, &st, "stopped"),
        Ok(Halt::Deadline) => {
            let (status, message) = deadline_verdict(&st);
            end(status, t, &st, &message)
        }
        Err(e) => vk_end(e, t, &st),
    }
}

fn deadline_verdict(st: &State) -> (&'static str, String) {
    if st.errors > 0 {
        ("fail", format!("{} wrong word(s)", st.errors))
    } else if st.passes == 0 {
        ("init_failed", format!("time expired before a full VRAM pass ({} bytes checked)", st.bytes_checked))
    } else {
        ("pass", "no errors".into())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn deadline_requires_a_full_verified_pass() {
        let mut st = State::default();
        assert_eq!(deadline_verdict(&st).0, "init_failed");
        st.bytes_checked = 4096;
        assert_eq!(deadline_verdict(&st).0, "init_failed");
        st.errors = 1;
        assert_eq!(deadline_verdict(&st).0, "fail");
        st.errors = 0;
        st.passes = 1;
        assert_eq!(deadline_verdict(&st).0, "pass");
    }

    #[test]
    fn steps_write_every_chunk_before_checking_any() {
        let mut at = Step::FIRST;
        let mut seen = Vec::new();
        while at.pass < 6 { seen.push(at); at = at.next(3); }
        assert_eq!(seen.len(), 5 * 6 + 6);  // the solid pass (4) runs twice
        for (i, s) in seen.iter().enumerate() {
            assert_eq!((s.verify, s.chunk), (i % 6 >= 3, i % 3));
        }
        assert_eq!(seen.iter().filter(|s| s.phase == 1).map(|s| s.pass).collect::<Vec<_>>(), [4; 6]);
        assert_eq!(seen.iter().filter(|s| s.ends_pass(3)).map(|s| s.pass).collect::<Vec<_>>(), [1, 2, 3, 4, 5]);
    }

    #[test]
    fn batches_follow_on_and_keep_to_the_budget() {
        let sizes = [256, 256, 100];
        assert_eq!(batch(Step::FIRST, &sizes, 0), [Step::FIRST]);  // speed unknown: one chunk
        let mut at = Step::FIRST;
        for budget in [600, 612, 5000, u64::MAX] {
            let steps = batch(at, &sizes, budget);
            assert!(steps.iter().map(|s| sizes[s.chunk]).sum::<u64>() <= budget);
            for s in &steps { assert_eq!(*s, at); at = at.next(sizes.len()); }
            assert!(at.pass - steps[0].pass <= PASSES as u64);
        }
        assert_eq!(batch(Step::FIRST, &sizes, u64::MAX).last().unwrap().pass, PASSES as u64);
    }

    /// The Rust patterns must equal vram.wgsl: run the shader on a CPU device (lavapipe) and compare every word,
    /// then check that `verify` accepts the data and reports one corrupted word exactly.
    #[test]
    fn shader_matches_rust() {
        for pattern in [0, 4] {
            assert_ne!(value(pattern, 5, 1, 0), value(pattern, 5 + (1 << 32), 1, 0), "pattern {pattern}: words 2^32 apart must differ");
        }
        let Ok((_entry, instance)) = device::open() else { eprintln!("skipped: no Vulkan"); return; };
        let gpus = device::list(&instance).unwrap();
        let Some(gpu) = gpus.iter().find(|g| g.kind == "cpu") else { eprintln!("skipped: no CPU Vulkan device"); return; };
        let ctx = Ctx::new(&instance, gpu).unwrap();
        const WORDS: u32 = 1 << 16;
        // Not a power of two, and 2 x STRIDE is 200 words short of 2^32: chunk 2 straddles the 2^32 boundary and
        // chunk 3 lies above it, so the carry and a nonzero base_hi are both exercised.
        const STRIDE: u32 = 0x8000_0000 - 100;
        const CHUNKS: usize = 4;
        let chunks: Vec<Buf> = (0..CHUNKS).map(|_| ctx.buffer(WORDS as u64 * 4, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Host).unwrap()).collect();
        let rig = Rig::new(ctx, chunks, STRIDE).unwrap();
        for pattern in 0..5 {
            for seed in [1, 3, 4, 14_000] {
                for phase in 0..2 {
                    // The pattern follows from the pass number, which is the seed as well.
                    let seed = seed * 5 + pattern + 1;
                    let step = |verify, chunk| Step { pass: seed as u64, phase, verify, chunk };
                    let run = |steps: &[Step]| {
                        let t = Instant::now();
                        rig.send(1, steps).unwrap();
                        rig.ctx.wait(1, t).unwrap();
                        rig.wrong(1, 0)
                    };
                    // All chunks in one submission, as the test does it.
                    let whole: Vec<Step> = [false, true].into_iter().flat_map(|v| (0..CHUNKS).map(move |i| (v, i))).map(|(v, i)| step(v, i)).collect();
                    assert_eq!(run(&whole).0, 0);
                    for (i, chunk) in rig.chunks.iter().enumerate() {
                        let base = i as u64 * STRIDE as u64;
                        for w in 0..WORDS {
                            assert_eq!(chunk.get(w as usize), value(pattern, base + w as u64, seed, phase),
                                "pattern {pattern} seed {seed} phase {phase} chunk {i} word {w}");
                        }
                        assert_eq!(run(&[step(true, i)]).0, 0);
                        let w = 4321 + i as u32;
                        let want = value(pattern, base + w as u64, seed, phase);
                        chunk.set(w as usize, want ^ 0x10);
                        assert_eq!(run(&[step(true, i)]), (1, vec![[base + w as u64, want as u64, (want ^ 0x10) as u64]]));
                    }
                }
            }
        }
    }

    /// A small amount of memory on a fast card: one submission spans many passes, and each reports in its own
    /// region. In the fault-inject build pass 3 has one wrong word, and no other pass may show it.
    #[test]
    fn one_submission_spans_many_passes() {
        let Ok((_entry, instance)) = device::open() else { eprintln!("skipped: no Vulkan"); return; };
        let gpus = device::list(&instance).unwrap();
        let Some(gpu) = gpus.iter().find(|g| g.kind == "cpu") else { eprintln!("skipped: no CPU Vulkan device"); return; };
        let ctx = Ctx::new(&instance, gpu).unwrap();
        const WORDS: u32 = 1 << 16;
        let usage = vk::BufferUsageFlags::STORAGE_BUFFER | vk::BufferUsageFlags::TRANSFER_DST;
        let chunks: Vec<Buf> = (0..3).map(|_| ctx.buffer(WORDS as u64 * 4, usage, Mem::Host).unwrap()).collect();
        let rig = Rig::new(ctx, chunks, WORDS).unwrap();
        let steps = batch(Step::FIRST, &[WORDS as u64 * 4; 3], u64::MAX);
        let f = Flight { slot: 2, sent: Instant::now(), steps };
        rig.send(f.slot, &f.steps).unwrap();
        let (mut st, mut lines) = (State::default(), (0, 0));
        reap(&rig, &f, f.sent, &mut lines, &mut st).unwrap();
        let injected = cfg!(feature = "fault-inject") as u32;
        for k in 0..PASSES { assert_eq!(rig.wrong(2, k).0, if k == 2 { injected } else { 0 }, "pass {}", k + 1); }
        assert_eq!((st.passes, st.errors), (PASSES as u64, injected as u64));
        assert_eq!(st.bytes_checked, (PASSES as u64 + 3) * 3 * WORDS as u64 * 4);  // passes 4, 9 and 14 check twice
        for w in [0, 1, WORDS - 1] { assert_eq!(rig.chunks[1].get(w as usize), value(0, (WORDS + w) as u64, PASSES as u32, 0)); }
    }
}
