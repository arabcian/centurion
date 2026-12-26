//! VRAM mode (docs/GPUSTRESS.md §4): fills the device-local memory with patterns whose value depends only
//! on (pattern, global word index, pass seed) and reads them back, counting every wrong word.
use crate::ctx::{self, Buf, Ctx, Mem, DEPTH, REGION};
use crate::device;
use crate::{emit, end, end_with, init_failed, vk_end, State, STOP};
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
/// A submission over this is a warning: the next ones start small again. Well under every known driver limit.
const LIMIT_S: f64 = 0.25;
/// The smallest piece of a chunk one dispatch covers, and the size of the first submission.
const SLICE: u64 = 8 * MIB;
/// Dispatches in one submission.
const STEPS: usize = 512;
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
    // As few rows as possible, then as short as possible: 65536 groups are 32768 x 2, not 65535 x 2.
    let y = groups.div_ceil(l.max_compute_work_group_count[0] as u64);
    let x = groups.div_ceil(y);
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

/// One dispatch: `fill` or `verify` over `len` bytes of a chunk from `off` on.
#[derive(Clone, Copy, PartialEq, Debug)]
struct Step { pass: u64, phase: u32, verify: bool, chunk: usize, off: u64, len: u64 }

impl Step {
    const FIRST: Step = Step { pass: 1, phase: 0, verify: false, chunk: 0, off: 0, len: 0 };
    fn pattern(self) -> u32 { ((self.pass - 1) % PATTERNS.len() as u64) as u32 }
    /// The solid pattern runs twice in a pass, with the inverse the second time.
    fn last_phase(self) -> u32 { (self.pattern() == 3) as u32 }
    /// The last dispatch of its pass.
    fn ends_pass(self, sizes: &[u64]) -> bool {
        self.verify && self.phase == self.last_phase() && self.chunk + 1 == sizes.len() && self.off + self.len == sizes[self.chunk]
    }
    /// Dispatches of one stage touch different words and may overlap; a new stage waits for the one before.
    fn stage(self) -> (u64, u32, bool) { (self.pass, self.phase, self.verify) }
    /// Where the next step starts (its `len` is 0 until `batch` sets it). The pattern is written to every chunk,
    /// then every chunk is checked.
    fn next(self, sizes: &[u64]) -> Step {
        let to = Step { off: 0, len: 0, ..self };
        if self.off + self.len < sizes[self.chunk] { Step { off: self.off + self.len, ..to } }
        else if self.chunk + 1 < sizes.len() { Step { chunk: self.chunk + 1, ..to } }
        else if !self.verify { Step { verify: true, chunk: 0, ..to } }
        else if self.phase < self.last_phase() { Step { phase: self.phase + 1, verify: false, chunk: 0, ..to } }
        else { Step { pass: self.pass + 1, ..Step::FIRST } }
    }
}

/// How much a submission may hold, from how long the ones before took.
struct Pace {
    speed: [f64; 2],  // bytes per second of fill and of verify; 0 = not known
    cap: u64,         // bytes: at most twice what is known to have fitted
    round: u32,       // goes up when it starts over
    slow: u32,        // smallest submissions in a row that were over LIMIT_S
}

/// Even the smallest submission takes too long.
#[derive(Debug, PartialEq)]
struct TooSlow;

impl Pace {
    const START: Pace = Pace { speed: [0.0; 2], cap: SLICE, round: 0, slow: 0 };

    /// One at a time until the size is known to be safe.
    fn depth(&self, next: Step, max: usize) -> usize { if self.cap <= SLICE || self.speed[next.verify as usize] == 0.0 { 1 } else { max } }

    /// Takes in a finished submission of `round`. One that could not be timed (None) never makes the next one bigger, nor
    /// does one that was sent before it started over.
    fn done(&mut self, round: u32, steps: &[Step], took: Option<f64>) -> Result<(), TooSlow> {
        let Some(took) = took.filter(|t| *t > 0.0 && round == self.round) else { return Ok(()) };
        let mut bytes = [0u64; 2];
        for s in steps { bytes[s.verify as usize] += s.len; }
        let all = bytes[0] + bytes[1];
        if took > LIMIT_S {
            self.slow = if all <= SLICE { self.slow + 1 } else { 0 };
            (self.speed, self.cap) = ([0.0; 2], SLICE);
            self.round += 1;
            return if self.slow >= 3 { Err(TooSlow) } else { Ok(()) };
        }
        self.slow = 0;
        self.cap = self.cap.max(all.saturating_mul(2));
        if let Some(k) = (0..2).find(|&k| bytes[k] == all && self.speed[k] == 0.0) {
            self.speed[k] = all as f64 / took;
        } else if (0..2).all(|k| bytes[k] == 0 || self.speed[k] > 0.0) {
            // Down at once, up by halves. A submission with both kinds corrects both by the same factor.
            let expected: f64 = (0..2).filter(|&k| bytes[k] > 0).map(|k| bytes[k] as f64 / self.speed[k]).sum();
            let f = expected / took;
            let f = if f > 1.0 { (1.0 + f) / 2.0 } else { f };
            for (speed, _) in self.speed.iter_mut().zip(bytes).filter(|(_, b)| *b > 0) { *speed *= f; }
        }
        Ok(())
    }
}

/// The next submission from `at` on: what should take TARGET_S within the cap, and at least one step.
fn batch(mut at: Step, sizes: &[u64], pace: &Pace) -> Vec<Step> {
    let mut out: Vec<Step> = Vec::new();
    let (first, mut time, mut bytes, mut checked) = (at.pass, 0.0, 0, 0);
    while out.len() < STEPS && at.pass < first + PASSES as u64 {
        let speed = pace.speed[at.verify as usize];
        let rest = sizes[at.chunk] - at.off;
        let room = ((TARGET_S - time).max(0.0) * speed) as u64;  // 0 for an unknown speed: such a step goes alone
        let mut len = rest.min(room.min(pace.cap.saturating_sub(bytes)) / MIB * MIB);
        if rest <= room && bytes + rest <= pace.cap { len = rest; }
        if len < rest.min(SLICE) {
            if !out.is_empty() { break; }
            len = rest.min(SLICE);
        }
        // A pass's mismatch counter has 32 bits: fewer words than that may be checked into it at a time.
        if at.verify {
            if out.last().is_some_and(|l| l.pass != at.pass) { checked = 0; }
            if checked + len / 4 > u32::MAX as u64 { break; }
            checked += len / 4;
        }
        if speed > 0.0 { time += len as f64 / speed; } else { time = TARGET_S; }
        bytes += len;
        let step = Step { len, ..at };
        out.push(step);
        at = step.next(sizes);
    }
    out
}

impl Rig {
    fn new(ctx: Ctx, chunks: Vec<Buf>, stride: u32) -> Result<Rig, vk::Result> {
        let biggest = chunks.iter().map(|c| c.size / 4).max().unwrap_or(0);
        dims(&ctx.limits, biggest).ok_or(vk::Result::ERROR_FEATURE_NOT_PRESENT)?;
        let kinds = [vk::DescriptorType::STORAGE_BUFFER, vk::DescriptorType::STORAGE_BUFFER_DYNAMIC];
        let (dsl, layout) = ctx.layout(&kinds, 28)?;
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

    fn sizes(&self) -> Vec<u64> { self.chunks.iter().map(|c| c.size).collect() }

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
                if s.pass == 3 && s.phase == 0 && s.verify && s.chunk == 0 && s.off == 0 { inject(self, d, cmd, s); }
                let words = (s.len / 4) as u32;
                let (x, y) = dims(&self.ctx.limits, words as u64).expect("Rig::new checked the biggest chunk");
                let base = s.chunk as u64 * self.stride as u64 + s.off / 4;
                let params = [s.pattern(), s.pass as u32, base as u32, words, s.phase, (base >> 32) as u32, (s.off / 4) as u32];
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

enum Halt { Deadline, Stopped, TooSlow }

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
struct Flight { slot: usize, round: u32, sent: Instant, steps: Vec<Step> }

/// Waits for the oldest submission and counts what it found. Returns how long it ran, if that was measured.
/// `lines` is (pass, error lines printed for it): a pass can span submissions.
fn reap(rig: &Rig, f: &Flight, t0: Instant, lines: &mut (u64, u32), st: &mut State) -> Result<Option<f64>, vk::Result> {
    let took = rig.ctx.wait(f.slot, f.sent)?;
    let sizes = rig.sizes();
    for (i, s) in f.steps.iter().enumerate() {
        if s.verify { st.bytes_checked += s.len; }
        if f.steps.get(i + 1).map_or(true, |n| n.pass != s.pass) {  // the pass's last step here
            let (count, first) = rig.wrong(f.slot, (s.pass - f.steps[0].pass) as usize);
            if lines.0 != s.pass { *lines = (s.pass, 0); }
            st.wrong(t0, &mut lines.1, s.pass, PATTERNS[s.pattern() as usize], count, &first);
        }
        if s.ends_pass(&sizes) { st.passes += 1; }
    }
    st.progress(t0);
    Ok(took)
}

fn test(rig: &Rig, t0: Instant, seconds: u64, st: &mut State) -> Result<Halt, vk::Result> {
    let sizes = rig.sizes();
    let mut flying: VecDeque<Flight> = VecDeque::new();
    let (mut at, mut lines, mut sent) = (Step::FIRST, (0, 0), 0);
    let mut pace = Pace::START;
    let halted = loop {
        if let Some(h) = halt(t0, seconds) { break h; }
        if flying.len() >= pace.depth(at, rig.ctx.depth()) {
            let f = flying.pop_front().unwrap();
            let took = reap(rig, &f, t0, &mut lines, st)?;
            if pace.done(f.round, &f.steps, took).is_err() { break Halt::TooSlow; }
            continue;  // the wait was long: look at the clock and the stop flag again before sending more
        }
        let steps = batch(at, &sizes, &pace);
        at = steps[steps.len() - 1].next(&sizes);
        let slot = sent % DEPTH;
        let now = Instant::now();
        rig.send(slot, &steps)?;
        flying.push_back(Flight { slot, round: pace.round, sent: now, steps });
        sent += 1;
    };
    // What is in flight was tested too.
    for f in flying { reap(rig, &f, t0, &mut lines, st)?; }
    Ok(halted)
}

/// How much to allocate: `percent` of what is free, but never the last KEEP_FREE of it, in whole MiB.
fn target(free: u64, percent: u32) -> u64 { (free * percent as u64 / 100).min(free.saturating_sub(KEEP_FREE)) & !(MIB - 1) }

pub fn run(pci: &str, percent: u32, seconds: u64) -> i32 {
    let (_entry, instance) = device::open().unwrap_or_else(|e| init_failed(&e));
    let gpus = device::list(&instance).unwrap_or_else(|e| init_failed(&e));
    let gpu = device::find(&gpus, pci).unwrap_or_else(|e| init_failed(&e));
    let ctx = Ctx::new(&instance, gpu).unwrap_or_else(|e| init_failed(&format!("could not create the Vulkan device: {e}")));

    let (heap, free, told) = ctx.heap_budget();
    if !told { eprintln!("the driver does not say how much memory is free (VK_EXT_memory_budget): assuming three quarters of it"); }
    let target = target(free, percent);
    let most = ctx.limits.max_memory_allocation_count.saturating_sub(8) as usize;  // the small buffers need a few
    let chunk = CHUNK_BYTES.min(ctx.limits.max_storage_buffer_range as u64).min(ctx.max_alloc) & !4095;
    if chunk == 0 { init_failed("the device reports no usable buffer size"); }
    // TRANSFER_DST only for the fault injection's fill.
    let usage = vk::BufferUsageFlags::STORAGE_BUFFER | if cfg!(feature = "fault-inject") { vk::BufferUsageFlags::TRANSFER_DST } else { vk::BufferUsageFlags::empty() };
    let mut chunks = Vec::new();
    let mut got = 0;
    while got < target && chunks.len() < most {
        let size = chunk.min(target - got);
        match ctx.buffer(size, usage, Mem::Device(heap)) {
            Ok(b) => { got += size; chunks.push(b); }
            Err(vk::Result::ERROR_OUT_OF_DEVICE_MEMORY) => break,  // test what was obtained
            Err(e) => init_failed(&format!("could not allocate VRAM: {e}")),
        }
    }
    if got < MIN_BYTES { init_failed("could not allocate enough VRAM"); }

    let rig = Rig::new(ctx, chunks, (chunk / 4) as u32).unwrap_or_else(|e| init_failed(&format!("could not set up the compute pipeline: {e}")));
    emit(&json!({"ev": "start", "mode": "vram", "pci": gpu.pci, "name": gpu.name, "driver": gpu.driver, "bytes": got, "chunks": rig.chunks.len(), "budget_known": told}));

    emit(&json!({"ev": "phase", "phase": "active"}));
    let t0 = Instant::now();  // --seconds counts from here, after the start-up
    let mut st = State::default();
    let outcome = test(&rig, t0, seconds, &mut st);
    let t = t0.elapsed().as_secs_f64();
    st.gpu = rig.ctx.measured();
    match outcome {
        Ok(Halt::Stopped) => end("stopped", t, &st, "stopped"),
        Ok(Halt::TooSlow) if st.errors == 0 => end_with("init_failed", t, &st, "the GPU is too slow for this test: 8 MiB take over 250 ms", &[("reason", json!("too_slow"))]),
        Ok(Halt::Deadline | Halt::TooSlow) => {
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

    /// A pace that knows both speeds and is held back by nothing but the time.
    fn known(speed: f64) -> Pace { Pace { speed: [speed; 2], cap: u64::MAX, round: 0, slow: 0 } }

    #[test]
    fn steps_write_everything_before_checking_any_and_miss_nothing() {
        let sizes = [256 * MIB, 256 * MIB, 100 * MIB];
        // From one slice a submission to many passes a submission, and changing on the way.
        for speeds in [&[0.0][..], &[1e9], &[4e9, 0.0, 9e10], &[1e13]] {
            let (mut at, mut steps, mut k) = (Step::FIRST, Vec::new(), 0);
            while at.pass < 6 {
                let b = batch(at, &sizes, &known(speeds[k % speeds.len()]));
                for s in &b { assert_eq!((s.pass, s.phase, s.verify, s.chunk, s.off), (at.pass, at.phase, at.verify, at.chunk, at.off)); at = s.next(&sizes); }
                steps.extend(b);
                k += 1;
            }
            steps.retain(|s| s.pass < 6);
            let mut stages: Vec<Vec<Step>> = Vec::new();
            for s in steps {
                if stages.last().is_some_and(|l| l[0].stage() == s.stage()) { stages.last_mut().unwrap().push(s); } else { stages.push(vec![s]); }
            }
            let want: Vec<_> = [(1, 0), (2, 0), (3, 0), (4, 0), (4, 1), (5, 0)].iter().flat_map(|&(p, h)| [(p, h, false), (p, h, true)]).collect();
            assert_eq!(stages.iter().map(|s| s[0].stage()).collect::<Vec<_>>(), want);
            for stage in &stages {
                let mut end = (0, 0);  // every byte once, in order
                for s in stage {
                    if s.chunk != end.0 { assert_eq!((s.chunk, end.1), (end.0 + 1, sizes[end.0])); end = (s.chunk, 0); }
                    assert_eq!(s.off, end.1);
                    assert!(s.len > 0 && s.len % 4096 == 0);
                    end.1 += s.len;
                }
                assert_eq!(end, (2, sizes[2]));
            }
            assert_eq!(stages.iter().flatten().filter(|s| s.ends_pass(&sizes)).map(|s| s.pass).collect::<Vec<_>>(), [1, 2, 3, 4, 5]);
        }
    }

    #[test]
    fn a_submission_keeps_to_its_limits() {
        let bytes = |b: &[Step]| b.iter().map(|s| s.len).sum::<u64>();
        let sizes = [256 * MIB; 64];  // 16 GiB
        assert_eq!(bytes(&batch(Step::FIRST, &sizes, &Pace::START)), SLICE);
        for speed in [2e8, 1e9, 1e10, 5e11] {
            let b = batch(Step::FIRST, &sizes, &known(speed));
            assert!(bytes(&b) as f64 / speed <= TARGET_S || bytes(&b) == SLICE, "{speed}: {}", bytes(&b));
            assert!(bytes(&b) as f64 / speed > TARGET_S / 2.0, "{speed}: {}", bytes(&b));
        }
        let b = batch(Step::FIRST, &sizes, &Pace { cap: 100 * MIB, ..known(1e12) });
        assert_eq!(bytes(&b), 100 * MIB);
        // However fast: no counter region takes 2^32 words, also when the solid pattern checks twice.
        for (gib, pass) in [(16, 1), (24, 1), (8, 4), (8, 3)] {
            let sizes = vec![256 * MIB; gib * 4];
            let mut at = Step { pass, ..Step::FIRST };
            while at.pass < pass + 2 {
                let b = batch(at, &sizes, &known(1e15));
                assert!(b.len() <= STEPS);
                for p in b[0].pass..=b[b.len() - 1].pass {
                    assert!(b.iter().filter(|s| s.pass == p && s.verify).map(|s| s.len / 4).sum::<u64>() < 1 << 32);
                }
                at = b[b.len() - 1].next(&sizes);
            }
        }
        // Little memory: many passes, but no more than there are result regions.
        assert_eq!(batch(Step::FIRST, &[64 * MIB], &known(1e15)).last().unwrap().pass, PASSES as u64);
    }

    /// Runs the pacing against a GPU of the given (fill, verify) speeds; returns the longest submission and the last size.
    fn drive(pace: &mut Pace, speed: [f64; 2], rounds: usize) -> (f64, u64) {
        let sizes = [256 * MIB; 24];
        let (mut at, mut longest, mut last) = (Step::FIRST, 0f64, 0);
        for _ in 0..rounds {
            let b = batch(at, &sizes, pace);
            let took = b.iter().map(|s| s.len as f64 / speed[s.verify as usize]).sum::<f64>();
            (longest, last) = (longest.max(took), b.iter().map(|s| s.len).sum());
            pace.done(pace.round, &b, Some(took)).unwrap();
            at = b[b.len() - 1].next(&sizes);
        }
        (longest, last)
    }

    #[test]
    fn pace_finds_the_size_and_backs_off() {
        for speed in [[1e8, 1e8], [1e9, 5e8], [1e10, 4e10], [5e11, 3e11]] {
            let mut p = Pace::START;
            let (longest, last) = drive(&mut p, speed, 400);
            assert!(longest <= LIMIT_S, "{speed:?}: {longest}");
            assert!(last > SLICE || speed[0] < 1e9, "{speed:?}: {last}");
            // Ten times slower from now on: at most the submissions already sized are long, then it settles again.
            let slower = speed.map(|s| s / 10.0);
            if slower[0].min(slower[1]) > 4e7 {
                drive(&mut p, slower, 40);
                assert!(drive(&mut p, slower, 200).0 <= LIMIT_S, "{slower:?}");
            }
        }
    }

    /// Three in flight, the first too long: what the other two say about the old size does not count any more.
    #[test]
    fn work_sent_before_an_overrun_does_not_grow_the_next() {
        let big = vec![Step { len: 256 * MIB, ..Step::FIRST }];
        let mut p = Pace { speed: [4e9; 2], cap: 512 * MIB, ..Pace::START };
        let round = p.round;
        for took in [0.3, 0.07, 0.08] { p.done(round, &big, Some(took)).unwrap(); }
        assert!(batch(Step::FIRST, &[256 * MIB; 4], &p).iter().map(|s| s.len).sum::<u64>() <= SLICE);
        assert_eq!(p.depth(Step::FIRST, 3), 1);
    }

    #[test]
    fn unmeasured_time_never_grows_a_submission() {
        let one = |len| vec![Step { len, ..Step::FIRST }];
        let mut p = Pace::START;
        for bad in [None, Some(0.0), Some(-1.0)] { p.done(p.round, &one(SLICE), bad).unwrap(); }
        assert_eq!((p.cap, p.speed, p.depth(Step::FIRST, DEPTH)), (SLICE, [0.0; 2], 1));
        p.done(p.round, &one(SLICE), Some(0.01)).unwrap();
        let before = (p.cap, p.speed);
        assert_eq!((p.cap, p.depth(Step::FIRST, DEPTH)), (2 * SLICE, DEPTH));
        assert_eq!(p.depth(Step { verify: true, ..Step::FIRST }, DEPTH), 1);  // its speed is not known yet
        p.done(p.round, &one(2 * SLICE), None).unwrap();
        assert_eq!((p.cap, p.speed), before);
        // Over the limit: start again, one at a time. The smallest one three times in a row ends the test.
        p.done(p.round, &one(2 * SLICE), Some(0.3)).unwrap();
        assert_eq!((p.cap, p.speed, p.depth(Step::FIRST, DEPTH)), (SLICE, [0.0; 2], 1));
        p.done(p.round, &one(SLICE), Some(0.3)).unwrap();
        p.done(p.round, &one(SLICE), Some(0.2)).unwrap();
        for _ in 0..2 { p.done(p.round, &one(SLICE), Some(0.3)).unwrap(); }
        assert_eq!(p.done(p.round, &one(SLICE), Some(0.3)), Err(TooSlow));
    }

    #[test]
    fn allocation_leaves_the_desktop_its_share() {
        assert_eq!(target(8192 * MIB, 80), 6553 * MIB);
        assert_eq!(target(1000 * MIB, 95), 744 * MIB);
        assert_eq!((target(200 * MIB, 95), target(0, 95)), (0, 0));
    }

    #[test]
    fn dispatches_have_no_empty_rows() {
        let mut l = vk::PhysicalDeviceLimits { max_compute_work_group_count: [65535; 3], max_compute_work_group_size: [256; 3], max_compute_work_group_invocations: 256, ..Default::default() };
        assert_eq!(dims(&l, 64 * MIB), Some((32768, 2)));  // 256 MiB in words
        assert_eq!((dims(&l, 1), dims(&l, 65535 * 1024)), (Some((1, 1)), Some((65535, 1))));
        l.max_compute_work_group_count[1] = 1;
        assert_eq!(dims(&l, 64 * MIB), None);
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
                    let step = |verify, chunk| Step { pass: seed as u64, phase, verify, chunk, off: 0, len: WORDS as u64 * 4 };
                    let run = |steps: &[Step]| {
                        let t = Instant::now();
                        rig.send(1, steps).unwrap();
                        rig.ctx.wait(1, t).unwrap();
                        rig.wrong(1, 0)
                    };
                    // All chunks in one submission, as the test does it.
                    let whole: Vec<Step> = [false, true].into_iter().flat_map(|v| (0..CHUNKS).map(move |i| (v, i))).map(|(v, i)| step(v, i)).collect();
                    let before = ctx::BARRIERS.get();
                    assert_eq!(run(&whole).0, 0);
                    // One before everything submitted earlier, one between writing and checking.
                    assert_eq!(ctx::BARRIERS.get() - before, 2);
                    // The same in unequal slices: every word is written and checked in its own place.
                    for c in &rig.chunks { for w in 0..WORDS { c.set(w as usize, 0x5a5a_5a5a); } }
                    let cut = |s: &Step| [(0, 4096), (4096, 100_000), (104_096, WORDS as u64 * 4 - 104_096)].map(|(off, len)| Step { off, len, ..*s });
                    let sliced: Vec<Step> = whole.iter().flat_map(cut).collect();
                    assert_eq!(run(&sliced).0, 0);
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
        let steps = batch(Step::FIRST, &[WORDS as u64 * 4; 3], &known(1e15));
        let f = Flight { slot: 2, round: 0, sent: Instant::now(), steps };
        let before = ctx::BARRIERS.get();
        rig.send(f.slot, &f.steps).unwrap();
        assert_eq!(ctx::BARRIERS.get() - before, 2 * (PASSES as u32 + 3));  // every stage, the first against earlier submissions
        let (mut st, mut lines) = (State::default(), (0, 0));
        reap(&rig, &f, f.sent, &mut lines, &mut st).unwrap();
        let injected = cfg!(feature = "fault-inject") as u32;
        for k in 0..PASSES { assert_eq!(rig.wrong(2, k).0, if k == 2 { injected } else { 0 }, "pass {}", k + 1); }
        assert_eq!((st.passes, st.errors), (PASSES as u64, injected as u64));
        assert_eq!(st.bytes_checked, (PASSES as u64 + 3) * 3 * WORDS as u64 * 4);  // passes 4, 9 and 14 check twice
        for w in [0, 1, WORDS - 1] { assert_eq!(rig.chunks[1].get(w as usize), value(0, (WORDS + w) as u64, PASSES as u32, 0)); }
    }
}
