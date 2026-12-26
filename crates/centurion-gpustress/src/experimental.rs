//! Opt-in FMA experiments. Their results must not change the default mix's suite.
use crate::cores::{calibrate_bounded, halt, Halt, Load, Log, Wrong, GROUP, INVOCATIONS, MAX_S};
use crate::ctx::{self, Buf, Ctx, Mem, DEPTH, REGION};
use ash::vk;
use serde_json::{json, Value};
use std::{ffi::CStr, rc::Rc};

const SPV: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/experimental.spv"));
const MIB: u64 = 1 << 20;
const NO_INJECT: u32 = u32::MAX;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Profile { Power1, Power2, Power4, PowerMem64, PowerMem256, DroopControl, DroopBarrier, DroopFma }

impl Profile {
    pub const ALL: [Self; 8] = [Self::Power1, Self::Power2, Self::Power4, Self::PowerMem64, Self::PowerMem256,
        Self::DroopControl, Self::DroopBarrier, Self::DroopFma];
    pub fn name(self) -> &'static str {
        match self {
            Self::Power1 => "power-1", Self::Power2 => "power-2", Self::Power4 => "power-4",
            Self::PowerMem64 => "power-mem64", Self::PowerMem256 => "power-mem256",
            Self::DroopControl => "droop-fma-control", Self::DroopBarrier => "droop-fma-barrier", Self::DroopFma => "droop-fma",
        }
    }
    pub fn parse(name: &str) -> Option<Self> {
        if name == "power" { Some(Self::Power4) } else { Self::ALL.into_iter().find(|p| p.name() == name) }
    }
    fn entry(self) -> &'static CStr {
        match self {
            Self::Power1 => c"power1", Self::Power2 => c"power2", Self::Power4 => c"power4",
            Self::PowerMem64 => c"power_mem64", Self::PowerMem256 => c"power_mem256",
            Self::DroopControl => c"droop_control", Self::DroopBarrier => c"droop_barrier", Self::DroopFma => c"droop_fma",
        }
    }
    pub fn droop(self) -> bool { matches!(self, Self::DroopControl | Self::DroopBarrier | Self::DroopFma) }
    pub fn min_rounds(self) -> u32 { match self { Self::PowerMem64 => 8, Self::PowerMem256 => 32, _ => 1 } }
    fn table(self) -> bool { self.droop() || matches!(self, Self::PowerMem64 | Self::PowerMem256) }
    fn chains(self) -> u32 { match self { Self::Power2 => 2, Self::Power4 | Self::PowerMem64 | Self::PowerMem256 => 4, _ => 1 } }
    fn stride(self) -> u32 { if self.droop() { 16 } else { 12 * self.chains() } }
    fn flag_period(self) -> u32 { if self.droop() { 16 } else { 12 } }
}

#[derive(Clone, Copy, Debug)]
pub struct Options { pub burst: u32, pub reads: u32, pub rounds: Option<u32> }
impl Default for Options {
    fn default() -> Self { Self { burst: 512, reads: 4, rounds: None } }
}
impl Options {
    fn steps(self, profile: Profile) -> u32 { if profile.droop() { self.burst } else { 8 } }
    pub fn max_rounds(self, profile: Profile) -> u32 { (1 << 20) / self.steps(profile) }
}

// The output and reference use identical storage sizes for the three droop variants.
// Keep part of the free budget available to the desktop and cap each descriptor.
fn allocation(profile: Profile, free: u64, buffer_limit: u64, max_groups: u32) -> Option<(u32, u64)> {
    let table = if profile.table() {
        let cap = (free / 4).min(buffer_limit).min(256 * MIB);
        if cap < 16 * MIB { return None; }
        1u64 << cap.ilog2()
    } else { 4 };
    let per_invocation = u64::from(profile.stride()) * 4;
    let count = (u64::from(INVOCATIONS)).min(u64::from(max_groups) * u64::from(GROUP))
        .min(buffer_limit / per_invocation)
        .min((free / 2).saturating_sub(table) / (2 * per_invocation));
    let count = (count / u64::from(GROUP) * u64::from(GROUP)) as u32;
    (count >= GROUP).then_some((count, table))
}

pub struct Experiment {
    ctx: Rc<Ctx>, profile: Profile, options: Options, invocations: u32, table_bytes: u64,
    rounds: u32, seed: u32, sent: u64, overrun_fixed: bool, next_rounds: Option<u32>, table_ready: bool,
    sets: [vk::DescriptorSet; 2], layout: vk::PipelineLayout, burn: vk::Pipeline,
    compare: vk::Pipeline, fill: vk::Pipeline, found: Buf, cur: Buf,
}
impl Experiment {
    pub fn new(ctx: Rc<Ctx>, profile: Profile, options: Options) -> Result<Self, vk::Result> {
        let l = &ctx.limits;
        if l.max_compute_work_group_size[0] < GROUP || l.max_compute_work_group_invocations < GROUP
            || l.max_per_stage_descriptor_storage_buffers < 4 || l.max_push_constants_size < 48 {
            return Err(vk::Result::ERROR_FEATURE_NOT_PRESENT);
        }
        let (heap, free, _) = ctx.heap_budget();
        let (mut invocations, table_bytes) = allocation(profile, free, (l.max_storage_buffer_range as u64).min(ctx.max_alloc),
            l.max_compute_work_group_count[0]).ok_or(vk::Result::ERROR_OUT_OF_DEVICE_MEMORY)?;
        // Bound the first, uncalibrated FMA burst even with a large CLI burst.
        if profile.droop() {
            invocations = invocations.min(((1 << 25) / options.burst / GROUP).max(1) * GROUP);
        } else {
            invocations = invocations.min(1 << 18);
        }
        let usage = vk::BufferUsageFlags::STORAGE_BUFFER;
        let bytes = invocations as u64 * profile.stride() as u64 * 4;
        let cur = ctx.buffer(bytes, usage | vk::BufferUsageFlags::TRANSFER_SRC, Mem::Device(heap))?;
        let reference = ctx.buffer(bytes, usage, Mem::Device(heap))?;
        let table = ctx.buffer(table_bytes, usage, Mem::Device(heap))?;
        let found = ctx.buffer(REGION * DEPTH as u64, usage, Mem::Host)?;
        let (st, dy) = (vk::DescriptorType::STORAGE_BUFFER, vk::DescriptorType::STORAGE_BUFFER_DYNAMIC);
        let kinds = [st, st, dy, st];
        let (dsl, layout) = ctx.layout(&kinds, 48)?;
        let sets = ctx.sets(dsl, &kinds, 2)?;
        ctx.bind(sets[0], &[(st, &cur), (st, &reference), (dy, &found), (st, &table)]);
        ctx.bind(sets[1], &[(st, &reference), (st, &cur), (dy, &found), (st, &table)]);
        let module = ctx.module(SPV)?;
        let (burn, compare, fill) = (ctx.pipeline(layout, module, profile.entry())?,
            ctx.pipeline(layout, module, c"compare")?, ctx.pipeline(layout, module, c"fill")?);
        Ok(Self { ctx, profile, options, invocations, table_bytes, rounds: options.rounds.unwrap_or(profile.min_rounds()), seed: 0,
            sent: 0, overrun_fixed: false, next_rounds: None, table_ready: false, sets: [sets[0], sets[1]], layout, burn, compare, fill, found, cur })
    }

    /// A stock-reference operation has no other work in flight. Copy the
    /// checked output to a separate coherent staging buffer, not the workload's reference.
    pub(crate) fn snapshot(&self, staging: &Buf) -> Result<Vec<u8>, vk::Result> {
        let size = self.bytes();
        self.ctx.doing(self.profile.name(), "stock_readback");
        self.ctx.submit(|d,cmd| unsafe {
            let before = vk::MemoryBarrier::default().src_access_mask(vk::AccessFlags::SHADER_WRITE)
                .dst_access_mask(vk::AccessFlags::TRANSFER_READ);
            d.cmd_pipeline_barrier(cmd,vk::PipelineStageFlags::COMPUTE_SHADER,vk::PipelineStageFlags::TRANSFER,
                vk::DependencyFlags::empty(),&[before],&[],&[]);
            d.cmd_copy_buffer(cmd,self.cur.buf,staging.buf,&[vk::BufferCopy::default().size(size)]);
            let after = vk::MemoryBarrier::default().src_access_mask(vk::AccessFlags::TRANSFER_WRITE)
                .dst_access_mask(vk::AccessFlags::HOST_READ);
            d.cmd_pipeline_barrier(cmd,vk::PipelineStageFlags::TRANSFER,vk::PipelineStageFlags::HOST,
                vk::DependencyFlags::empty(),&[after],&[],&[]);
        })?;
        let mut out=Vec::with_capacity(size as usize);
        for i in 0..size as usize/4 { out.extend_from_slice(&staging.get(i).to_le_bytes()); }
        Ok(out)
    }
    pub(crate) fn reference_identity(&self, gpu:&crate::device::Gpu) -> Value {
        let mut ids=vk::PhysicalDeviceIDProperties::default();
        let mut properties=vk::PhysicalDeviceProperties2::default().push_next(&mut ids);
        unsafe { self.ctx.instance.get_physical_device_properties2(self.ctx.phys,&mut properties); }
        let driver_version=properties.properties.driver_version;
        // Include the complete module bytes: no colliding short checksum or
        // additional hash dependency. Header is bounded by the file reader.
        let shader:String=SPV.iter().map(|b|format!("{b:02x}")).collect();
        json!({"schema":1,"device_uuid":ids.device_uuid,"driver_uuid":ids.driver_uuid,
            "pci":gpu.pci,"vendor_id":gpu.vendor_id,"device_id":gpu.device_id,
            "driver":gpu.driver,"driver_version":driver_version,"shader_spirv":shader,
            "seed":self.seed,"params":self.params(self.rounds,self.seed),
            "profile":self.profile.name(),"invocations":self.invocations,"bytes":self.bytes()})
    }

    /// Conservative requested payload reservation for a shared VRAM test, including both output buffers.
    pub(crate) fn reserved_bytes(&self) -> u64 {
        self.bytes().saturating_mul(2).saturating_add(self.table_bytes)
            .saturating_add(REGION * DEPTH as u64).saturating_add(16 * MIB)
    }
    fn params(&self, rounds: u32, seed: u32) -> [u32; 12] {
        [rounds, seed, self.options.burst, self.options.reads, (self.table_bytes / 4 - 1) as u32,
            self.profile.stride(), 8, self.profile.flag_period(), 0, 0, NO_INJECT, NO_INJECT]
    }
    #[allow(clippy::too_many_arguments)]
    fn dispatch(&self, d: &ash::Device, cmd: vk::CommandBuffer, pipeline: vk::Pipeline,
                set: usize, slot: usize, params: [u32; 12], groups: u32) {
        // SAFETY: recording into a command buffer `Ctx::send` has begun, with handles made by `new`.
        unsafe {
            d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, pipeline);
            d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, self.layout, 0,
                &[self.sets[set]], &[slot as u32 * REGION as u32]);
            d.cmd_push_constants(cmd, self.layout, vk::ShaderStageFlags::COMPUTE, 0, &ctx::bytes(params));
            d.cmd_dispatch(cmd, groups, 1, 1);
        }
    }
    fn check(&self, d: &ash::Device, cmd: vk::CommandBuffer, slot: usize, params: [u32; 12]) {
        let groups = self.invocations / GROUP;
        self.dispatch(d, cmd, self.burn, 0, slot, params, groups);
        ctx::shader_barrier(d, cmd);
        self.dispatch(d, cmd, self.compare, 0, slot, params, groups);
    }
    fn fill_table(&self, log: &Log<'_>) -> Result<Option<Halt>, vk::Result> {
        if !self.profile.table() { return Ok(None); }
        self.ctx.phase("table");
        let total = (self.table_bytes / 4) as u32;
        let mut off = 0;
        let mut slice = (1 << 18).min(self.ctx.limits.max_compute_work_group_count[0].saturating_mul(GROUP));
        while off < total {
            if let Some(h) = halt(log.until) { return Ok(Some(h)); }
            let words = slice.min(total - off);
            let mut params = self.params(1, 0);
            params[8] = off; params[9] = words;
            let t = self.ctx.submit(|d, cmd| self.dispatch(d, cmd, self.fill, 0, 0, params, words.div_ceil(GROUP)))?;
            if t > MAX_S {
                if slice <= GROUP { return Ok(Some(Halt::TooSlow)); }
                slice = (slice / 2 / GROUP * GROUP).max(GROUP);
            }
            off += words;
        }
        Ok(None)
    }
    fn measure(&self, n: u32, seed: u32, log: &mut Log<'_>) -> Result<(f64, u32), vk::Result> {
        let p = self.params(n, seed);
        self.ctx.phase("reference");
        let r = self.ctx.submit(|d, cmd| self.dispatch(d, cmd, self.burn, 1, 0, p, self.invocations / GROUP))?;
        if halt(log.until).is_some() || r > MAX_S { return Ok((if r > MAX_S { r } else { f64::INFINITY }, 0)); }
        self.ctx.phase("calibration");
        self.found.reset_findings(0);
        let t = self.ctx.submit(|d, cmd| self.check(d, cmd, 0, p))?;
        let (count, first) = self.found.mismatches(0);
        if count > 0 { log.wrong(vec![(self.profile.name(), count, first, self.found.error_stats(0))]); }
        Ok((r.max(t), count))
    }
}

impl Load for Experiment {
    fn ready(&mut self, seed: u32, log: &mut Log<'_>) -> Result<Option<Halt>, vk::Result> {
        if self.overrun_fixed { return Ok(Some(Halt::TooSlow)); }
        if !self.table_ready {
            if let Some(h) = self.fill_table(log)? { return Ok(Some(h)); }
            self.table_ready = true;
        }
        let until = log.until;
        let max = self.options.max_rounds(self.profile);
        let min = self.profile.min_rounds();
        let mut rounds = self.next_rounds.take().unwrap_or(self.rounds).clamp(min, max);
        if let Some(requested) = self.options.rounds {
            // Never start a large user-supplied fixed dispatch without a small measured probe.
            let Some((safe, t)) = calibrate_bounded(min, min, requested, until, |n| self.measure(n, seed, log).map(|v| v.0))?
                else { return Ok(halt(until).or(Some(Halt::TooSlow))) };
            // The probe stops at the first size in the accepted range; more than that must be expected to fit as well.
            if t * f64::from(requested) / f64::from(safe) > MAX_S {
                return Ok(Some(Halt::TooSlow));
            }
            rounds = requested;
        } else {
            let Some((n, _)) = calibrate_bounded(rounds, min, max, until, |n| self.measure(n, seed, log).map(|v| v.0))?
                else { return Ok(halt(until).or(Some(Halt::TooSlow))) };
            rounds = n.clamp(min, max);
        }
        let mut unstable = false;
        for _ in 0..8 {
            if let Some(h) = halt(until) { return Ok(Some(h)); }
            let (t, count) = self.measure(rounds, seed, log)?;
            if let Some(h) = halt(until) { return Ok(Some(h)); }
            unstable |= count != 0;
            if t > MAX_S {
                if self.options.rounds.is_some() || rounds == min { return Ok(Some(Halt::TooSlow)); }
                rounds = (rounds / 2).max(min);
            } else if count == 0 {
                self.rounds = rounds; self.seed = seed;
                return Ok(None);
            }
        }
        Ok(Some(if unstable { Halt::Unstable } else { Halt::TooSlow }))
    }
    fn send(&mut self, pass: u64) -> Result<(), vk::Result> {
        let slot = (pass % DEPTH as u64) as usize;
        let mut p = self.params(self.rounds, self.seed);
        if cfg!(feature = "fault-inject") {
            if self.sent == 2 { p[10] = 0; }
            if self.profile == Profile::DroopFma {
                p[11] = match self.sent { 3 => 0, 4 => self.rounds / 2, 5 => self.rounds - 1, _ => NO_INJECT };
            }
        }
        self.sent += 1;
        self.found.reset_findings(slot);
        self.ctx.send(slot, |d, cmd| self.check(d, cmd, slot, p))
    }
    fn wrong(&self, pass: u64) -> Vec<Wrong> {
        let (n, first) = self.found.mismatches((pass % DEPTH as u64) as usize);
        vec![(self.profile.name(), n, first, self.found.error_stats((pass % DEPTH as u64) as usize))]
    }
    fn took(&mut self, seconds: f64) -> bool {
        if seconds <= MAX_S { return false; }
        if self.options.rounds.is_some() { self.overrun_fixed = true; }
        // Half of the size in use, however many runs of it that were in flight are slow. It is only where the next
        // calibration starts: that measures again and may grow back.
        else { self.next_rounds = Some((self.rounds / 2).max(self.profile.min_rounds())); }
        true
    }
    fn bytes(&self) -> u64 { self.invocations as u64 * self.profile.stride() as u64 * 4 }
    fn fma_per_pass(&self) -> u64 {
        u64::from(self.invocations) * u64::from(self.profile.chains()) * 4
            * u64::from(self.rounds) * u64::from(self.options.steps(self.profile))
    }
    fn info(&self) -> Option<(&'static str, Value)> {
        Some(("experiment", json!({"profile": self.profile.name(), "invocations": self.invocations,
            "chains": self.profile.chains(), "table_bytes": if self.profile.table() { self.table_bytes } else { 0 },
            "burst": self.options.steps(self.profile), "reads": if self.profile.droop() { self.options.reads } else { 0 },
            "requested_rounds": self.options.rounds, "rounds": self.rounds, "checked_bytes_per_pass": self.bytes()})))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn slow_runs_of_one_size_halve_it_once() {
        let require = std::env::var_os("CENTURION_REQUIRE_LAVAPIPE").is_some();
        let Ok((_entry, instance)) = crate::device::open() else { assert!(!require, "CPU Vulkan required"); return; };
        let gpus = crate::device::list(&instance).unwrap();
        let Some(gpu) = gpus.iter().find(|g| g.kind == "cpu") else { assert!(!require, "CPU Vulkan required"); return; };
        let ctx = Rc::new(Ctx::new(&instance, gpu).unwrap());
        let mut load = Experiment::new(ctx, Profile::Power4, Options::default()).unwrap();
        load.rounds = 8000;
        for _ in 0..3 { assert!(load.took(MAX_S * 2.0)); }
        assert_eq!(load.next_rounds, Some(4000));
    }
    #[test]
    fn experimental_shader_controls_and_injection() {
        let require = std::env::var_os("CENTURION_REQUIRE_LAVAPIPE").is_some();
        let Ok((_entry, instance)) = crate::device::open() else {
            assert!(!require, "CPU Vulkan required"); eprintln!("skipped: no Vulkan"); return;
        };
        let gpus = crate::device::list(&instance).unwrap();
        let Some(gpu) = gpus.iter().find(|g| g.kind == "cpu") else {
            assert!(!require, "CPU Vulkan required"); eprintln!("skipped: no CPU Vulkan"); return;
        };
        let ctx = Ctx::new(&instance, gpu).unwrap();
        let usage = vk::BufferUsageFlags::STORAGE_BUFFER;
        let buf = |size| ctx.buffer(size, usage, Mem::Host).unwrap();
        let (cur, reference, found, table) = (buf(GROUP as u64 * 48 * 4), buf(GROUP as u64 * 48 * 4),
                                                buf(REGION), buf(4096 * 4));
        let (st, dy) = (vk::DescriptorType::STORAGE_BUFFER, vk::DescriptorType::STORAGE_BUFFER_DYNAMIC);
        let kinds = [st, st, dy, st];
        let (dsl, layout) = ctx.layout(&kinds, 48).unwrap();
        let sets = ctx.sets(dsl, &kinds, 2).unwrap();
        ctx.bind(sets[0], &[(st, &cur), (st, &reference), (dy, &found), (st, &table)]);
        ctx.bind(sets[1], &[(st, &reference), (st, &cur), (dy, &found), (st, &table)]);
        let module = ctx.module(SPV).unwrap();
        let pipeline = |entry| ctx.pipeline(layout, module, entry).unwrap();
        let compare = pipeline(c"compare");
        let launch = |pipe, set: usize, params: [u32;12], groups| {
            ctx.submit(|d, cmd| unsafe {
                d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, pipe);
                d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, layout, 0, &[sets[set]], &[0]);
                d.cmd_push_constants(cmd, layout, vk::ShaderStageFlags::COMPUTE, 0, &ctx::bytes(params));
                d.cmd_dispatch(cmd, groups, 1, 1);
            }).unwrap();
        };
        let mut p = [3, 9, 7, 4, 4095, 16, 8, 16, 0, 4096, NO_INJECT, NO_INJECT];
        launch(pipeline(c"fill"), 0, p, 16);
        for i in 0u32..4096 { assert_eq!(table.get(i as usize), i.wrapping_mul(0x915f77f5).wrapping_add(0x9e3779b9)&4095); }
        launch(pipeline(c"droop_control"), 0, p, 1);
        let control: Vec<_> = (0..GROUP as usize * 16).map(|i|cur.get(i)).collect();
        launch(pipeline(c"droop_barrier"), 1, p, 1);
        launch(pipeline(c"droop_fma"), 0, p, 1);
        for (i, &word) in control.iter().enumerate() {
            if i%16 < 12 { assert_eq!(cur.get(i), word); }
            assert_eq!(cur.get(i), reference.get(i));
        }
        for cycle in 0..3 {
            p[11] = cycle; found.reset_findings(0);
            launch(pipeline(c"droop_fma"), 0, p, 1);
            launch(compare, 0, p, 1);
            assert!(found.mismatches(0).0 > 0);
            assert_ne!(cur.get(8), 0); // sticky discrepancy cannot cancel
        }
        p[11] = NO_INJECT;
        // A permanently wrong table seen by both runs must still fail.
        for i in 0..4096 { table.set(i, table.get(i) ^ 1); }
        launch(pipeline(c"droop_fma"), 1, p, 1);
        launch(pipeline(c"droop_fma"), 0, p, 1);
        found.reset_findings(0); launch(compare, 0, p, 1);
        assert!(found.mismatches(0).0 > 16);
        let stats=found.error_stats(0);
        assert_eq!(stats.words,found.mismatches(0).0 as u64);
        assert!(stats.bits.iter().sum::<u64>()>=stats.words);
        launch(pipeline(c"fill"), 0, p, 16);
        for profile in Profile::ALL.into_iter().filter(|p| !p.droop()) {
            p[0]=profile.min_rounds(); p[5]=profile.stride(); p[7]=profile.flag_period();
            let burn = pipeline(profile.entry());
            launch(burn, 1, p, 1);
            launch(burn, 0, p, 1);
            found.reset_findings(0); launch(compare, 0, p, 1);
            assert_eq!(found.mismatches(0).0,0);
            p[10]=0; launch(burn, 0, p, 1);
            found.reset_findings(0); launch(compare, 0, p, 1);
            assert_eq!(found.mismatches(0).0,1);
            p[10]=NO_INJECT;
        }
    }
    #[test]
    fn allocation_and_profiles() {
        let limit = 128 * MIB;
        let power = allocation(Profile::Power4, 16 << 30, limit, 65535).unwrap();
        assert_eq!(power.0 % GROUP, 0);
        assert!(power.0 as u64 * 48 * 4 <= limit);
        assert_eq!(allocation(Profile::DroopFma, 16 << 30, limit, 65535),
                   allocation(Profile::DroopControl, 16 << 30, limit, 65535));
        assert!(allocation(Profile::DroopFma, 8 * MIB, limit, 65535).is_none());
        assert!(allocation(Profile::Power1, 16 << 30, limit, 0).is_none());
        for p in Profile::ALL { assert_eq!(Profile::parse(p.name()), Some(p)); }
        assert_eq!(Options::default().max_rounds(Profile::DroopFma), 2048);
    }
}
