//! The `droop` load of the core test (docs/GPUSTRESS.md §5b): bursts of arithmetic broken off by reads that miss every
//! cache, the whole workgroup stopping and starting together. The sudden change of current makes the voltage sag, which a
//! steady load never does. How long bursts and stalls have to be differs from card to card, so both are swept.
use crate::cores::{calibrate, Halt, Load, Log, Wrong};
use crate::ctx::{Buf, Ctx, Mem, DEPTH};
use crate::exact::{Known, Names, Work};
use ash::vk;
use std::rc::Rc;

const NAMES: Names = ("droop", "droop_cpu");
const BURSTS: u32 = 10;  // 16, 32, ... 8192 steps
const READS: u32 = 4;    // 1, 2, 4, 8
const TARGET_S: f64 = 0.1;
/// Bigger than any GPU's last cache; smaller only where a quarter of the free memory is less.
const TABLE_MAX: u64 = 256 << 20;
const TABLE_MIN: u64 = 16 << 20;

/// (steps, reads) of the `k`th run. 7 and 40 have no common factor, so 40 runs try every pair, neighbours far apart.
fn shape(k: u32) -> (u32, u32) {
    let c = k.wrapping_mul(7) % (BURSTS * READS);
    (16 << (c / READS), 1 << (c % READS))
}

/// Seconds, measured: one step, and one stall (its two barriers included) with one read and with `most`, which is
/// 8, or less on a GPU too slow for that.
#[derive(Clone, Copy, Debug)]
struct Cost { step: f64, one: f64, all: f64, most: u32 }

impl Cost {
    fn stall(&self, reads: u32) -> f64 {
        self.one + (self.all - self.one).max(0.0) * (reads - 1) as f64 / (self.most - 1).max(1) as f64
    }

    /// How many cycles of this shape take TARGET_S. A burst too long for this GPU is cut to one that fits.
    fn work(&self, (burst, reads): (u32, u32), mask: u32) -> Work {
        let burst = (burst as f64).min(TARGET_S / self.step).max(1.0) as u32;
        let reads = reads.min(self.most);
        let stall = self.stall(reads);
        let n = (TARGET_S / (burst as f64 * self.step + stall)).clamp(1.0, (1 << 20) as f64) as u32;
        Work { n, burst, reads, mask }
    }
}

pub struct Droop { known: Known, mask: u32, cost: Cost, sent: u32, shrink: f64 }

/// Bytes of the table: a power of two within the limits, None when there is no room for a useful one.
fn table_bytes(free: u64, max_buffer: u64) -> Option<u64> {
    let most = (free / 4).min(max_buffer).min(TABLE_MAX);
    (most >= TABLE_MIN).then(|| 1 << most.ilog2())
}

impl Droop {
    pub fn new(ctx: Rc<Ctx>) -> Result<Droop, vk::Result> {
        let (heap, free, _) = ctx.heap_budget();
        let bytes = table_bytes(free, (ctx.limits.max_storage_buffer_range as u64).min(ctx.max_alloc)).ok_or(vk::Result::ERROR_OUT_OF_DEVICE_MEMORY)?;
        let table: Buf = ctx.buffer(bytes, vk::BufferUsageFlags::STORAGE_BUFFER, Mem::Device(heap))?;
        Ok(Droop { known: Known::new(ctx, Some(&table))?, mask: (bytes / 4 - 1) as u32, cost: Cost { step: 0.0, one: 0.0, all: 0.0, most: 1 }, sent: 0, shrink: 1.0 })
    }
}

impl Load for Droop {
    fn ready(&mut self, seed: u32, log: &mut Log) -> Result<Option<Halt>, vk::Result> {
        self.known.fill_table(self.mask)?;  // written anew: a word that went bad is reported once, not for the rest of the test
        let (known, mask) = (&mut self.known, self.mask);
        let Some((n, t)) = calibrate(1024, |n| known.timed(Work::steps(n), seed, NAMES, log))? else { return Ok(Some(Halt::TooSlow)) };
        let step = t / n as f64;
        let mut stall = |reads| -> Result<Option<f64>, vk::Result> {
            let timed = calibrate(1, |n| known.timed(Work { n, burst: 16, reads, mask }, seed, NAMES, log))?;
            Ok(timed.map(|(n, t)| (t / n as f64 - 16.0 * step).max(0.0)))
        };
        let Some(one) = stall(1)? else { return Ok(Some(Halt::TooSlow)) };
        (self.cost, self.shrink) = (Cost { step, one, all: one, most: 1 }, 1.0);
        for most in [8, 4, 2] {
            if let Some(all) = stall(most)? {
                self.cost = Cost { step, one, all, most };
                break;
            }
        }
        Ok(None)
    }

    fn send(&mut self, pass: u64) -> Result<(), vk::Result> {
        let mut w = self.cost.work(shape(self.sent), self.mask);
        w.n = ((w.n as f64 * self.shrink) as u32).max(1);
        self.sent = self.sent.wrapping_add(1);
        self.known.pass(pass, w)
    }

    fn wrong(&self, pass: u64) -> Vec<Wrong> { self.known.findings((pass % DEPTH as u64) as usize, NAMES) }

    /// The cost of a shape is worked out, not timed: when one was far off, all get smaller until the next calibration.
    fn took(&mut self, seconds: f64) { if seconds > crate::cores::MAX_S { self.shrink /= 2.0; } }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn forty_runs_try_every_shape() {
        let mut all: Vec<_> = (0..40).map(shape).collect();
        assert!(all.windows(2).all(|w| w[0].0 != w[1].0));
        all.sort();
        all.dedup();
        assert_eq!((all.len(), all[0], all[39]), (40, (16, 1), (8192, 8)));
    }

    #[test]
    fn runs_take_the_target_time_on_any_gpu() {
        for (step, one, all, most) in [(5e-6, 1e-5, 4e-5, 8), (1e-4, 1e-3, 5e-3, 8), (1e-9, 1e-9, 1e-9, 8), (5e-6, 1e-2, 5e-3, 8), (0.05, 0.1, 0.1, 2), (1e-4, 0.2, 0.2, 1)] {
            let c = Cost { step, one, all, most };
            for k in 0..40 {
                let w = c.work(shape(k), 0xffff);
                let stall = c.stall(w.reads);
                let t = w.n as f64 * (w.burst as f64 * step + stall);
                assert!(w.n >= 1 && w.burst >= 1 && w.reads <= most && t <= TARGET_S + stall + step, "{c:?} {w:?}: {t}");
            }
        }
    }

    #[test]
    fn table_is_a_power_of_two_that_fits() {
        assert_eq!(table_bytes(16 << 30, u32::MAX as u64), Some(256 << 20));
        assert_eq!(table_bytes(600 << 20, u32::MAX as u64), Some(128 << 20));
        assert_eq!(table_bytes(16 << 30, 128 << 20), Some(128 << 20));
        assert_eq!(table_bytes(60 << 20, u32::MAX as u64), None);
    }
}
