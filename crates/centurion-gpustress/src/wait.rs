//! `wait`: how long a program waits for the GPU beyond the work itself (docs/GPUSTRESS.md §2a). A short piece of work is
//! sent, the program sleeps until the driver wakes it, and the GPU's own time is taken off: what is left is the
//! submission, the interrupt and the wake-up. centurion-calibrate judges the cores for the NVIDIA interrupts by it.
//!
//! One measurement per line read from stdin, so that the device is opened once for a whole calibration; the end of stdin
//! ends the process.
use crate::ctx::{bytes, Ctx, Mem};
use crate::device;
use ash::vk;
use serde_json::json;
use std::io::BufRead;
use std::time::{Duration, Instant};

/// Work of one submission: long enough that a driver sleeps instead of spinning, short enough for hundreds in a run.
const TARGET_S: f64 = 0.0005;
/// Submissions before a measurement, for the GPU's clocks and the driver.
const WARM: Duration = Duration::from_millis(80);
const MEASURE: Duration = Duration::from_millis(220);
/// Waits averaged together: a result is the median of the blocks, so that one disturbance does not move it.
const BLOCK: usize = 16;

struct Wait { ctx: Ctx, set: vk::DescriptorSet, layout: vk::PipelineLayout, pipe: vk::Pipeline, rounds: u32, seed: u32 }

impl Wait {
    fn new(ctx: Ctx) -> Result<Wait, vk::Result> {
        let kinds = [vk::DescriptorType::STORAGE_BUFFER];
        let (dsl, layout) = ctx.layout(&kinds, 8)?;
        let buf = ctx.buffer(256, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Host)?;
        let set = ctx.sets(dsl, &kinds, 1)?[0];
        ctx.bind(set, &[(kinds[0], &buf)]);
        let module = ctx.module(include_bytes!(concat!(env!("OUT_DIR"), "/wait.spv")))?;
        let pipe = ctx.pipeline(layout, module, c"chain")?;
        Ok(Wait { ctx, set, layout, pipe, rounds: 1000, seed: 1 })
    }

    /// One submission: seconds until it was back, and seconds the GPU worked. None when the GPU's clock gave no time.
    fn once(&mut self) -> Result<Option<(f64, f64)>, vk::Result> {
        self.seed = self.seed.wrapping_add(0x9e37_79b9);
        let (set, layout, pipe, push) = (self.set, self.layout, self.pipe, bytes([self.rounds, self.seed]));
        let t = Instant::now();
        self.ctx.send(0, |d, cmd| {
            // SAFETY: `cmd` is being recorded; every handle belongs to this device and lives as long as the process.
            unsafe {
                d.cmd_bind_pipeline(cmd, vk::PipelineBindPoint::COMPUTE, pipe);
                d.cmd_bind_descriptor_sets(cmd, vk::PipelineBindPoint::COMPUTE, layout, 0, &[set], &[]);
                d.cmd_push_constants(cmd, layout, vk::ShaderStageFlags::COMPUTE, 0, &push);
                d.cmd_dispatch(cmd, 1, 1, 1);
            }
        })?;
        let gpu = self.ctx.wait(0, t)?;
        Ok(gpu.map(|g| (t.elapsed().as_secs_f64(), g)))
    }

    /// Mean wait beyond the work, µs, and the number of waits behind it.
    fn measure(&mut self) -> Result<Option<(f64, usize)>, vk::Result> {
        // The clocks rise during the warm-up: the work follows them, so that it stays `TARGET_S` long.
        let t = Instant::now();
        while t.elapsed() < WARM {
            if let Some((_, gpu)) = self.once()? { self.rounds = resize(self.rounds, gpu); }
        }
        let (mut over, t) = (Vec::new(), Instant::now());
        while t.elapsed() < MEASURE || over.len() < 3 * BLOCK {
            if let Some((host, gpu)) = self.once()? { over.push((host - gpu).max(0.0) * 1e6); }
            if t.elapsed() > 20 * MEASURE { break; }
        }
        Ok(blocks(&over).map(|us| (us, over.len())))
    }
}

/// The rounds that take `TARGET_S`, at most four times as many or as few as before.
fn resize(rounds: u32, gpu_s: f64) -> u32 {
    (rounds as f64 * (TARGET_S / gpu_s.max(1e-9)).clamp(0.25, 4.0)).clamp(16.0, 50_000_000.0) as u32
}

/// Median of the means of whole blocks; None without three of them.
fn blocks(v: &[f64]) -> Option<f64> {
    let mut m: Vec<f64> = v.chunks_exact(BLOCK).map(|b| b.iter().sum::<f64>() / BLOCK as f64).collect();
    if m.len() < 3 { return None; }
    m.sort_by(f64::total_cmp);
    Some((m[(m.len() - 1) / 2] + m[m.len() / 2]) / 2.0)
}

/// Exit code: 0 at the end of stdin, 2 when the GPU failed, 3 when nothing could be measured.
pub fn run(pci: &str) -> i32 {
    let fail = |code: i32, msg: String| { crate::emit(&json!({"ev": "error", "msg": msg})); code };
    let opened = device::open().and_then(|(entry, instance)| {
        let gpus = device::list(&instance)?;
        let ctx = Ctx::new(&instance, device::find(&gpus, pci)?).map_err(|e| format!("could not open the device: {e}"))?;
        if !ctx.gpu_clock() { return Err("the device has no timestamps".into()); }
        Ok::<_, String>((entry, Wait::new(ctx).map_err(|e| format!("Vulkan error: {e}"))?))
    });
    let (_entry, mut w) = match opened { Ok(x) => x, Err(e) => return fail(3, e) };
    crate::emit(&json!({"ev": "ready"}));
    for line in std::io::stdin().lock().lines() {
        if line.is_err() { break; }
        match w.measure() {
            Ok(Some((us, n))) => crate::emit(&json!({"ev": "wait", "us": (us * 1000.0).round() / 1000.0, "waits": n})),
            Ok(None) => return fail(3, "the GPU's clock gave no usable times".into()),
            Err(e) => return fail(2, format!("Vulkan error: {e}")),
        }
    }
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_result_is_the_median_of_whole_blocks() {
        assert_eq!(blocks(&[1.0; 2 * BLOCK]), None);
        let mut v = vec![10.0; 3 * BLOCK];
        v[0] = 100_000.0;  // one disturbance
        assert_eq!(blocks(&v), Some(10.0));
        v.extend([50.0; BLOCK - 1]);  // a block that is not full does not count
        assert_eq!(blocks(&v), Some(10.0));
    }

    #[test]
    fn the_work_follows_the_clock_in_steps() {
        assert_eq!(resize(1000, TARGET_S), 1000);
        assert_eq!(resize(1000, TARGET_S / 2.0), 2000);
        assert_eq!((resize(1000, 1e-9), resize(1000, 1.0)), (4000, 250));
        assert_eq!((resize(16, 1.0), resize(50_000_000, 0.0)), (16, 50_000_000));
    }
}
