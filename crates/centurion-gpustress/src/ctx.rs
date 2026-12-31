//! The logical device and the few Vulkan helpers both test modes use: buffers, compute pipelines,
//! descriptor sets and a short queue of fenced submissions. Nothing is destroyed: the process ends right
//! after a test and the driver frees everything.
use crate::device::{self, Gpu};
use ash::{ext, vk, Device, Instance};
use std::cell::{Cell, RefCell};
use std::ffi::CStr;
use std::time::Instant;

/// Submissions in flight: the next ones already wait on the GPU while the host reads a result, so it never
/// idles between two.
pub const DEPTH: usize = 3;
/// Size of one region of a buffer bound with a dynamic offset (a multiple of 256, the largest alignment a
/// driver may ask for). Every submission in flight writes its results to a region of its own.
pub const REGION: u64 = 512;
/// DEPTH submissions take well under a second; 10 s without the fence is a hung GPU.
const FENCE_TIMEOUT_NS: u64 = 10_000_000_000;

pub struct Ctx {
    pub instance: Instance,
    pub phys: vk::PhysicalDevice,
    pub dev: Device,
    pub mem: vk::PhysicalDeviceMemoryProperties,
    pub limits: vk::PhysicalDeviceLimits,
    pub max_alloc: u64,
    queue: vk::Queue,
    slots: Vec<Slot>,
    queries: Option<vk::QueryPool>,  // two timestamps per slot; None when the queue has none
    tick_ns: f64,
    tick_mask: u64,
    meter: RefCell<Meter>,
    doing: Cell<Doing>,
}

/// (load, phase) of a submission of the core test, to say what the longest one was. Empty when not told.
pub type Doing = (&'static str, &'static str);

/// What one submission in flight needs for itself.
struct Slot { cmd: vk::CommandBuffer, fence: vk::Fence, sent: Cell<Option<Instant>> }

/// GPU time of the submissions, from the timestamps at the start and end of each, oldest first.
#[derive(Default, Clone)]
pub struct Meter {
    last_end: Option<u64>,
    busy: u64,     // ticks inside submissions
    idle: u64,     // ticks between one's end and the next one's start
    longest: f64,  // seconds of the longest submission
    longest_in: Doing,
    invalid: u64,  // submissions whose time could not be read
}

/// What `end` reports about the submissions.
pub struct Measured {
    pub busy: Option<f64>,  // 0..1; None without timestamps
    pub longest: f64,       // seconds
    pub longest_in: Doing,
    pub gpu_clock: bool,    // timestamps, else the host's clock
    pub invalid: u64,
}

impl Meter {
    /// Returns the ticks this submission took; None when they cannot be true (none at all, or an end before the
    /// start). Timestamps wrap at `mask`; a start before the previous end (which the recording rules out, but
    /// a driver may round) is no gap rather than a huge one.
    fn add(&mut self, start: u64, end: u64, mask: u64) -> Option<u64> {
        let since = |from: u64, to: u64| { let d = to.wrapping_sub(from) & mask; if d > mask / 2 { 0 } else { d } };
        let took = since(start, end);
        if took == 0 { return None; }
        if let Some(last) = self.last_end { self.idle += since(last, start); }
        self.last_end = Some(end);
        self.busy += took;
        Some(took)
    }
    /// Share of the time from the first submission's start to the last one's end that the GPU spent inside them.
    fn occupancy(&self) -> Option<f64> {
        (self.busy > 0).then(|| self.busy as f64 / (self.busy + self.idle) as f64)
    }
}

pub enum Mem {
    /// Device-local memory of this heap.
    Device(u32),
    /// Host-visible, coherent, mapped for good: the small parameter / result buffers.
    Host,
}

pub struct Buf {
    pub buf: vk::Buffer,
    pub size: u64,
    ptr: *mut u32,  // null unless Mem::Host
}

/// Index of word `i` of a region.
pub fn word(region: usize, i: usize) -> usize { region * (REGION / 4) as usize + i }

/// Counts every reported mismatch, independent of the 16 example slots.
#[derive(Clone, Debug, Default)]
pub struct ErrorStats {
    pub words: u64, pub bits: [u64; 32], pub single: u64,
    pub bounds: Option<(u64, u64)>, pub exact: bool,
}

impl ErrorStats {
    pub fn add(&mut self, word: u64, expected: u32, got: u32) {
        let diff = expected ^ got;
        let mut one = Self { words: 1, single: u64::from(diff.count_ones() == 1),
            bounds: Some((word, word)), exact: true, ..Self::default() };
        for (bit, count) in one.bits.iter_mut().enumerate() { *count = u64::from((diff >> bit) & 1); }
        self.merge(&one);
    }
    pub fn merge(&mut self, other: &Self) {
        if other.words == 0 { return; }
        self.exact = (self.words == 0 || self.exact) && other.exact;
        self.words = self.words.saturating_add(other.words);
        self.single = self.single.saturating_add(other.single);
        for (a, b) in self.bits.iter_mut().zip(other.bits) { *a = a.saturating_add(b); }
        self.bounds = match (self.bounds, other.bounds) {
            (None, b) => b, (a, None) => a,
            (Some((a, b)), Some((c, d))) => Some((a.min(c), b.max(d))),
        };
    }
}

impl Buf {
    /// All result counters belong to the slot returned by its fence. Minima use a sentinel.
    pub fn reset_findings(&self, region: usize) {
        self.set(word(region, 0), 0);
        for i in 65..=101 { self.set(word(region, i), if i == 98 || i == 100 { u32::MAX } else { 0 }); }
    }
    pub fn error_stats(&self, region: usize) -> ErrorStats {
        let at = |i| self.get(word(region, i)) as u64;
        let words = at(0);
        if words == 0 { return ErrorStats::default(); }
        ErrorStats {
            words, bits: std::array::from_fn(|i| at(65+i)), single: at(97),
            // Portable u32 atomics: separate high/low extrema give conservative enclosing
            // bounds when the region crosses a 2^32-word boundary, exact otherwise.
            bounds: Some(((at(100)<<32)|at(98), (at(101)<<32)|at(99))),
            exact: at(100)==at(101),
        }
    }
    pub fn get(&self, i: usize) -> u32 {
        assert!(!self.ptr.is_null() && (i as u64) * 4 < self.size);
        // SAFETY: inside a mapped, coherent allocation; callers only touch regions of a slot that `wait` has returned.
        unsafe { self.ptr.add(i).read_volatile() }
    }
    pub fn set(&self, i: usize, v: u32) {
        assert!(!self.ptr.is_null() && (i as u64) * 4 < self.size);
        // SAFETY: as in `get`.
        unsafe { self.ptr.add(i).write_volatile(v) }
    }
    /// The shaders' result layout: the count of wrong words, then the first 16 as (index, expected, actual).
    /// Widened to u64 so the VRAM test can put the full word index in the index slot.
    pub fn mismatches(&self, region: usize) -> (u32, Vec<[u64; 3]>) {
        let at = |i: usize| self.get(word(region, i)) as u64;
        let n = at(0) as u32;
        (n, (0..n.min(16) as usize).map(|k| [at(1 + 3 * k), at(2 + 3 * k), at(3 + 3 * k)]).collect())
    }
}

impl Ctx {
    pub fn new(instance: &Instance, gpu: &Gpu) -> Result<Ctx, vk::Result> {
        // SAFETY: every handle below comes from this instance / device and is used on one thread.
        unsafe {
            let fams = instance.get_physical_device_queue_family_properties(gpu.phys);
            let fam = fams.iter().position(|f| f.queue_flags.contains(vk::QueueFlags::COMPUTE))
                .ok_or(vk::Result::ERROR_FEATURE_NOT_PRESENT)? as u32;
            let prio = [1.0f32];
            let q = [vk::DeviceQueueCreateInfo::default().queue_family_index(fam).queue_priorities(&prio)];
            let dev = instance.create_device(gpu.phys, &vk::DeviceCreateInfo::default().queue_create_infos(&q), None)?;
            let pool = dev.create_command_pool(&vk::CommandPoolCreateInfo::default()
                .queue_family_index(fam).flags(vk::CommandPoolCreateFlags::RESET_COMMAND_BUFFER), None)?;
            let cmds = dev.allocate_command_buffers(&vk::CommandBufferAllocateInfo::default().command_pool(pool).command_buffer_count(DEPTH as u32))?;
            let slots = cmds.into_iter().map(|cmd| Ok(Slot { cmd, fence: dev.create_fence(&vk::FenceCreateInfo::default(), None)?, sent: Cell::new(None) }))
                .collect::<Result<_, vk::Result>>()?;
            let bits = fams[fam as usize].timestamp_valid_bits;
            let queries = if bits == 0 { None } else {
                Some(dev.create_query_pool(&vk::QueryPoolCreateInfo::default().query_type(vk::QueryType::TIMESTAMP).query_count(2 * DEPTH as u32), None)?)
            };
            let mut m3 = vk::PhysicalDeviceMaintenance3Properties::default();
            let mut p2 = vk::PhysicalDeviceProperties2::default().push_next(&mut m3);
            instance.get_physical_device_properties2(gpu.phys, &mut p2);
            Ok(Ctx {
                instance: instance.clone(), phys: gpu.phys, queue: dev.get_device_queue(fam, 0), dev, slots, queries,
                tick_ns: p2.properties.limits.timestamp_period as f64,
                tick_mask: if bits >= 64 { u64::MAX } else { (1 << bits) - 1 },
                meter: RefCell::default(),
                doing: Cell::default(),
                mem: instance.get_physical_device_memory_properties(gpu.phys),
                limits: p2.properties.limits, max_alloc: m3.max_memory_allocation_size,
            })
        }
    }

    /// The device-local heap (the biggest, when the driver exposes several), what this process may still
    /// allocate from it, and whether the driver said so (else it is a guess, see `free`).
    pub fn heap_budget(&self) -> (u32, u64, bool) {
        let heaps = &self.mem.memory_heaps[..self.mem.memory_heap_count as usize];
        let (heap, size) = heaps.iter().enumerate().filter(|(_, h)| h.flags.contains(vk::MemoryHeapFlags::DEVICE_LOCAL))
            .max_by_key(|(_, h)| h.size).map_or((0, heaps[0].size), |(i, h)| (i, h.size));
        let mut told = None;
        if device::has_ext(&self.instance, self.phys, ext::memory_budget::NAME) {
            let mut b = vk::PhysicalDeviceMemoryBudgetPropertiesEXT::default();
            {
                let mut p2 = vk::PhysicalDeviceMemoryProperties2::default().push_next(&mut b);
                // SAFETY: the extension is supported by this device.
                unsafe { self.instance.get_physical_device_memory_properties2(self.phys, &mut p2) };
            }
            if b.heap_budget[heap] > 0 { told = Some((b.heap_budget[heap], b.heap_usage[heap])); }
        }
        (heap as u32, free(size, told), told.is_some())
    }

    pub fn buffer(&self, size: u64, usage: vk::BufferUsageFlags, mem: Mem) -> Result<Buf, vk::Result> {
        let types = &self.mem.memory_types[..self.mem.memory_type_count as usize];
        // SAFETY: plain create / allocate / bind / map calls on handles made here.
        unsafe {
            let buf = self.dev.create_buffer(&vk::BufferCreateInfo::default().size(size).usage(usage).sharing_mode(vk::SharingMode::EXCLUSIVE), None)?;
            let bits = self.dev.get_buffer_memory_requirements(buf).memory_type_bits;
            let ok = |f: vk::MemoryPropertyFlags, i: usize| (bits >> i) & 1 == 1 && match mem {
                Mem::Device(heap) => f.contains(vk::MemoryPropertyFlags::DEVICE_LOCAL) && types[i].heap_index == heap,
                Mem::Host => f.contains(vk::MemoryPropertyFlags::HOST_VISIBLE | vk::MemoryPropertyFlags::HOST_COHERENT),
            };
            // Device: a type that is not also host-visible, so a resizable-BAR window is not what gets filled.
            // Host: plain system memory rather than the BAR, which is slow to read from the host.
            let avoid = match mem { Mem::Device(_) => vk::MemoryPropertyFlags::HOST_VISIBLE, Mem::Host => vk::MemoryPropertyFlags::DEVICE_LOCAL };
            let Some(ty) = (0..types.len()).filter(|&i| ok(types[i].property_flags, i)).min_by_key(|&i| types[i].property_flags.contains(avoid)) else {
                self.dev.destroy_buffer(buf, None);
                return Err(match mem { Mem::Device(_) => vk::Result::ERROR_OUT_OF_DEVICE_MEMORY, Mem::Host => vk::Result::ERROR_OUT_OF_HOST_MEMORY });
            };
            let req = self.dev.get_buffer_memory_requirements(buf);
            let memory = match self.dev.allocate_memory(&vk::MemoryAllocateInfo::default().allocation_size(req.size).memory_type_index(ty as u32), None) {
                Ok(m) => m,
                Err(e) => { self.dev.destroy_buffer(buf, None); return Err(e); }
            };
            self.dev.bind_buffer_memory(buf, memory, 0)?;
            let ptr = match mem {
                Mem::Device(_) => std::ptr::null_mut(),
                Mem::Host => self.dev.map_memory(memory, 0, vk::WHOLE_SIZE, vk::MemoryMapFlags::empty())? as *mut u32,
            };
            Ok(Buf { buf, size, ptr })
        }
    }

    /// Descriptor set layout + pipeline layout for one binding per entry of `kinds` and `push` bytes of push
    /// constants: parameters recorded with the dispatch need no buffer per submission in flight.
    pub fn layout(&self, kinds: &[vk::DescriptorType], push: u32) -> Result<(vk::DescriptorSetLayout, vk::PipelineLayout), vk::Result> {
        let binds: Vec<_> = kinds.iter().enumerate().map(|(i, &k)| vk::DescriptorSetLayoutBinding::default()
            .binding(i as u32).descriptor_type(k).descriptor_count(1).stage_flags(vk::ShaderStageFlags::COMPUTE)).collect();
        // SAFETY: see `new`.
        unsafe {
            let dsl = self.dev.create_descriptor_set_layout(&vk::DescriptorSetLayoutCreateInfo::default().bindings(&binds), None)?;
            let layouts = [dsl];
            let ranges = [vk::PushConstantRange::default().stage_flags(vk::ShaderStageFlags::COMPUTE).size(push)];
            Ok((dsl, self.dev.create_pipeline_layout(&vk::PipelineLayoutCreateInfo::default().set_layouts(&layouts).push_constant_ranges(&ranges), None)?))
        }
    }

    /// `count` descriptor sets of `layout`; `kinds` is the layout's binding list.
    pub fn sets(&self, layout: vk::DescriptorSetLayout, kinds: &[vk::DescriptorType], count: u32) -> Result<Vec<vk::DescriptorSet>, vk::Result> {
        let sizes: Vec<_> = kinds.iter().map(|&k| vk::DescriptorPoolSize::default().ty(k).descriptor_count(count)).collect();
        let layouts = vec![layout; count as usize];
        // SAFETY: see `new`.
        unsafe {
            let pool = self.dev.create_descriptor_pool(&vk::DescriptorPoolCreateInfo::default().max_sets(count).pool_sizes(&sizes), None)?;
            self.dev.allocate_descriptor_sets(&vk::DescriptorSetAllocateInfo::default().descriptor_pool(pool).set_layouts(&layouts))
        }
    }

    /// Points binding i of `set` at `bufs[i]`: all of it, or one REGION chosen by a dynamic offset.
    pub fn bind(&self, set: vk::DescriptorSet, bufs: &[(vk::DescriptorType, &Buf)]) {
        for (i, (kind, b)) in bufs.iter().enumerate() {
            let range = if *kind == vk::DescriptorType::STORAGE_BUFFER_DYNAMIC { REGION } else { vk::WHOLE_SIZE };
            let info = [vk::DescriptorBufferInfo::default().buffer(b.buf).range(range)];
            let w = [vk::WriteDescriptorSet::default().dst_set(set).dst_binding(i as u32).descriptor_type(*kind).buffer_info(&info)];
            // SAFETY: the sets are written once, before the first submission.
            unsafe { self.dev.update_descriptor_sets(&w, &[]) };
        }
    }

    pub fn module(&self, spv: &[u8]) -> Result<vk::ShaderModule, vk::Result> {
        let words: Vec<u32> = spv.chunks_exact(4).map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]])).collect();
        // SAFETY: see `new`; the SPIR-V comes from build.rs.
        unsafe { self.dev.create_shader_module(&vk::ShaderModuleCreateInfo::default().code(&words), None) }
    }

    pub fn pipeline(&self, layout: vk::PipelineLayout, module: vk::ShaderModule, entry: &CStr) -> Result<vk::Pipeline, vk::Result> {
        let stage = vk::PipelineShaderStageCreateInfo::default().stage(vk::ShaderStageFlags::COMPUTE).module(module).name(entry);
        let info = [vk::ComputePipelineCreateInfo::default().stage(stage).layout(layout)];
        // SAFETY: see `new`.
        unsafe { self.dev.create_compute_pipelines(vk::PipelineCache::null(), &info, None) }.map(|p| p[0]).map_err(|(_, e)| e)
    }

    /// Records with `record` and submits in `slot`, without waiting. Slots are used in turn, and one is free
    /// again once `wait` returned for it.
    pub fn send(&self, slot: usize, record: impl FnOnce(&Device, vk::CommandBuffer)) -> Result<(), vk::Result> {
        let d = &self.dev;
        let Slot { cmd, fence, .. } = self.slots[slot];
        let first = 2 * slot as u32;
        // SAFETY: see `new`; the slot's command buffer is idle because its last submission was waited for.
        unsafe {
            d.begin_command_buffer(cmd, &vk::CommandBufferBeginInfo::default().flags(vk::CommandBufferUsageFlags::ONE_TIME_SUBMIT))?;
            // The previous submission may still run: finish its work and make what it wrote visible first.
            shader_barrier(d, cmd);
            // Bottom of pipe: this start is written once everything submitted before has ended, so the time
            // between two submissions shows as a gap instead of hiding under an overlap.
            if let Some(q) = self.queries {
                d.cmd_reset_query_pool(cmd, q, first, 2);
                d.cmd_write_timestamp(cmd, vk::PipelineStageFlags::BOTTOM_OF_PIPE, q, first);
            }
            record(d, cmd);
            if let Some(q) = self.queries { d.cmd_write_timestamp(cmd, vk::PipelineStageFlags::BOTTOM_OF_PIPE, q, first + 1); }
            let after = [vk::MemoryBarrier::default().src_access_mask(vk::AccessFlags::SHADER_WRITE).dst_access_mask(vk::AccessFlags::HOST_READ)];
            d.cmd_pipeline_barrier(cmd, vk::PipelineStageFlags::COMPUTE_SHADER, vk::PipelineStageFlags::HOST,
                vk::DependencyFlags::empty(), &after, &[], &[]);
            d.end_command_buffer(cmd)?;
            d.reset_fences(&[fence])?;
            let cmds = [cmd];
            self.slots[slot].sent.set(Some(Instant::now()));
            d.queue_submit(self.queue, &[vk::SubmitInfo::default().command_buffers(&cmds)], fence)
        }
    }

    /// How many submissions may be in flight. Without timestamps only one: the host cannot tell when a
    /// submission began that waited behind another, and a guess would size the next one wrong.
    pub fn depth(&self) -> usize { if self.queries.is_some() { DEPTH } else { 1 } }
    pub fn gpu_clock(&self) -> bool { self.queries.is_some() }

    /// Waits for the submission of `slot` (the oldest in flight) and returns how many seconds it ran on the
    /// GPU, None when that could not be measured. Without timestamps it is the time since `sent`.
    pub fn wait(&self, slot: usize, sent: Instant) -> Result<Option<f64>, vk::Result> {
        let sent = self.slots[slot].sent.take().unwrap_or(sent);
        // SAFETY: see `new`; the queries were written by the submission whose fence has signalled.
        let stamps = unsafe {
            self.dev.wait_for_fences(&[self.slots[slot].fence], true, FENCE_TIMEOUT_NS)?;
            let mut t = [0u64; 2];
            match self.queries.map(|q| self.dev.get_query_pool_results(q, 2 * slot as u32, &mut t, vk::QueryResultFlags::TYPE_64)) {
                None => None,
                Some(Ok(())) => Some(Some(t)),
                Some(Err(vk::Result::NOT_READY)) => Some(None),
                Some(Err(e)) => return Err(e),  // a lost device shows here too
            }
        };
        let mut m = self.meter.borrow_mut();
        let took = match stamps {
            Some(t) => t.and_then(|[a, b]| m.add(a & self.tick_mask, b & self.tick_mask, self.tick_mask)).map(|d| d as f64 * self.tick_ns * 1e-9),
            None => Some(sent.elapsed().as_secs_f64()),
        };
        match took {
            Some(t) if t > m.longest => (m.longest, m.longest_in) = (t, self.doing.get()),
            Some(_) => {}
            None => { m.invalid += 1; m.last_end = None; }  // the gap before the next one is unknown as well
        }
        Ok(took)
    }

    /// One submission on its own, with nothing else in flight. Returns how long it took on the host's clock.
    pub fn submit(&self, record: impl FnOnce(&Device, vk::CommandBuffer)) -> Result<f64, vk::Result> {
        let t = Instant::now();
        self.send(0, record)?;
        self.wait(0, t)?;
        Ok(t.elapsed().as_secs_f64())
    }

    /// Starts the occupancy measurement over: the start-up's single submissions are not the test.
    pub fn reset_meter(&self) { *self.meter.borrow_mut() = Meter::default(); }

    /// What the submissions waited for from now on are.
    pub fn doing(&self, load: &'static str, phase: &'static str) { self.doing.set((load, phase)); }
    pub fn phase(&self, phase: &'static str) { self.doing.set((self.doing.get().0, phase)); }

    /// The time until the next submission is a pause on purpose, not a gap to report.
    pub fn pause(&self) { self.meter.borrow_mut().last_end = None; }

    /// The submissions since `reset_meter`; None when there was none.
    pub fn measured(&self) -> Option<Measured> {
        let m = self.meter.borrow();
        (m.longest > 0.0 || m.invalid > 0).then(|| Measured { busy: m.occupancy(), longest: m.longest, longest_in: m.longest_in, gpu_clock: self.queries.is_some(), invalid: m.invalid })
    }
}

#[cfg(test)]
thread_local! { pub static BARRIERS: std::cell::Cell<u32> = const { std::cell::Cell::new(0) }; }

/// Everything the shaders wrote before is finished and visible to the shaders after.
pub fn shader_barrier(d: &Device, cmd: vk::CommandBuffer) {
    let rw = vk::AccessFlags::SHADER_READ | vk::AccessFlags::SHADER_WRITE;
    let b = [vk::MemoryBarrier::default().src_access_mask(rw).dst_access_mask(rw)];
    #[cfg(test)]
    BARRIERS.with(|n| n.set(n.get() + 1));
    // SAFETY: called while `cmd` is being recorded.
    unsafe {
        d.cmd_pipeline_barrier(cmd, vk::PipelineStageFlags::COMPUTE_SHADER, vk::PipelineStageFlags::COMPUTE_SHADER,
            vk::DependencyFlags::empty(), &b, &[], &[]);
    }
}

/// Runs `pipeline` once over `groups` workgroups (x, y) with one descriptor set.
#[allow(clippy::too_many_arguments)]
pub fn dispatch<const N: usize>(d: &Device, cmd: vk::CommandBuffer, layout: vk::PipelineLayout, pipeline: vk::Pipeline,
                                set: vk::DescriptorSet, offsets: &[u32], params: [u32; N], groups: (u32, u32)) {
    // SAFETY: called while `cmd` is being recorded, with handles of the same device that live as long as the rig.
    unsafe {
        d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, pipeline);
        d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, layout, 0, &[set], offsets);
        d.cmd_push_constants(cmd, layout, vk::ShaderStageFlags::COMPUTE, 0, &bytes(params));
        d.cmd_dispatch(cmd, groups.0, groups.1, 1);
    }
}

/// Push constants as bytes.
pub fn bytes<const N: usize>(words: [u32; N]) -> Vec<u8> { words.iter().flat_map(|w| w.to_ne_bytes()).collect() }

/// What can still be allocated from a heap of `size` bytes. `told` is (budget, usage) of VK_EXT_memory_budget: the
/// budget is for the whole process and includes what it already uses. Without it, part of the heap is
/// certainly in use by others (all of an iGPU's is shared with the system), so only three quarters count.
fn free(size: u64, told: Option<(u64, u64)>) -> u64 {
    told.map_or(size / 4 * 3, |(budget, usage)| budget.saturating_sub(usage))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn free_memory_is_the_budget_less_what_is_used() {
        assert_eq!(free(8000, Some((7000, 500))), 6500);
        assert_eq!(free(8000, Some((400, 500))), 0);
        assert_eq!(free(8000, None), 6000);
    }

    #[test]
    fn error_statistics_merge_without_sample_cap() {
        let mut full = ErrorStats::default();
        for i in 0..200 { full.add(i, 0, 1 << (i%32)); }
        let mut more = ErrorStats::default();
        more.add(1<<33, 1, 2);
        full.merge(&more);
        assert_eq!(full.words, 201);
        assert_eq!(full.single, 200);
        assert_eq!(full.bits.iter().sum::<u64>(),202);
        assert_eq!(full.bounds, Some((0,1<<33)));
        assert!(full.exact);
    }

    /// The atomics of the built modules are plain relaxed ones (see build.rs).
    #[test]
    fn shader_atomics_have_no_storage_class_semantics() {
        for (name, spv) in [("core", &include_bytes!(concat!(env!("OUT_DIR"), "/core.spv"))[..]),
                            ("vram", &include_bytes!(concat!(env!("OUT_DIR"), "/vram.spv"))[..]),
                            ("exact", &include_bytes!(concat!(env!("OUT_DIR"), "/exact.spv"))[..]),
                            ("experimental", &include_bytes!(concat!(env!("OUT_DIR"), "/experimental.spv"))[..])] {
            let w: Vec<u32> = spv.chunks_exact(4).map(|c| u32::from_le_bytes(c.try_into().unwrap())).collect();
            let (mut constants, mut atomics, mut i) = (std::collections::HashMap::new(), 0, 5);
            while i < w.len() {
                match w[i] & 0xffff {
                    43 => { constants.insert(w[i + 2], w[i + 3]); }  // OpConstant
                    234 | 237 | 239 => { atomics += 1; assert_eq!(constants.get(&w[i + 5]), Some(&0), "{name}"); }  // OpAtomicIAdd
                    227..=242 => panic!("{name}: another atomic: check its semantics too"),
                    _ => {}
                }
                i += (w[i] >> 16) as usize;
            }
            assert_eq!(atomics, 7, "{name}");
        }
    }

    #[test]
    fn occupancy_counts_the_gaps_between_submissions() {
        let mask = (1u64 << 36) - 1;
        let mut m = Meter::default();
        assert_eq!(m.occupancy(), None);
        assert_eq!(m.add(100, 1000, mask), Some(900));
        assert_eq!(m.occupancy(), Some(1.0));  // nothing before the first counts as idle
        m.add(1100, 2000, mask);
        assert_eq!((m.busy, m.idle), (1800, 100));
        assert_eq!(m.add(1999, 3000, mask), Some(1001));  // starts a tick before the last end: no gap
        assert_eq!(m.idle, 100);
        // No time at all or an end before the start is no measurement, and changes nothing.
        assert_eq!((m.add(4000, 4000, mask), m.add(4000, 3900, mask)), (None, None));
        assert_eq!((m.busy, m.idle), (2801, 100));
        // the counter wraps between start and end
        let mut w = Meter::default();
        assert_eq!(w.add(mask - 9, 10, mask), Some(20));
        w.add(30, 40, mask);
        assert_eq!((w.busy, w.idle), (30, 20));
    }
}
