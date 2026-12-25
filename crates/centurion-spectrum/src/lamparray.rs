//! HID LampArray (usage page 0x59, Windows "Dynamic Lighting") on the Legion
//! lighting controller — USB 048D:C193 on the Legion Pro 7 16AFR10H, next to
//! the Spectrum interface. Host-driven: colours live in the controller's RAM
//! while autonomous mode is off and the stored Spectrum profile is untouched
//! (verified on 16AFR10H: the Spectrum state read back identical, and the
//! keyboard resumed its own effect once autonomous mode was switched back on).
//!
//! 16AFR10H: 319 lamps (0–101 bound to keys by HID usage, 102–318 the front
//! and rear accent strips), minimum update interval 32.2 ms.
//!
//! Report ids are the ones that controller declares; [`find`] only accepts an
//! interface whose descriptor maps the same ids to the same LampArray usages.
//! LampMultiUpdate is taken to carry 8 lamps, as that descriptor declares.

use super::{hid_ids, hidraw_dirs, is_spectrum_product, Error, Result, Rgb};
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::path::{Path, PathBuf};

const ATTRIBUTES: u8 = 1; // LampArrayAttributesReport
const LAMP_REQUEST: u8 = 2; // LampAttributesRequestReport
const LAMP_RESPONSE: u8 = 3; // LampAttributesResponseReport
const MULTI_UPDATE: u8 = 4; // LampMultiUpdateReport
const RANGE_UPDATE: u8 = 5; // LampRangeUpdateReport
const CONTROL: u8 = 6; // LampArrayControlReport
const MULTI_LAMPS: usize = 8;
const UPDATE_COMPLETE: u8 = 1;
/// Report id → usage pairs (`85 id 09 usage`) the descriptor must contain.
const LAYOUT: [[u8; 4]; 6] = [
    [0x85, ATTRIBUTES, 0x09, 0x02], [0x85, LAMP_REQUEST, 0x09, 0x20], [0x85, LAMP_RESPONSE, 0x09, 0x22],
    [0x85, MULTI_UPDATE, 0x09, 0x50], [0x85, RANGE_UPDATE, 0x09, 0x60], [0x85, CONTROL, 0x09, 0x70],
];

fn ioc(nr: u64, len: usize) -> u64 { super::hid_ioc(nr, len) }

/// Descriptor of a LampArray top-level collection with the expected report ids.
fn is_lamparray(desc: &[u8]) -> bool {
    desc.starts_with(&[0x05, 0x59, 0x09, 0x01]) && LAYOUT.iter().all(|p| desc.windows(4).any(|w| w == p))
}

fn find_dir() -> Option<PathBuf> {
    hidraw_dirs().into_iter().find(|d| {
        hid_ids(d).is_some_and(|(v, p)| is_spectrum_product(v, p))
            && fs::read(d.join("device/report_descriptor")).is_ok_and(|b| is_lamparray(&b))
    })
}

/// hidraw node of the LampArray interface (sysfs only, nothing is opened).
pub fn find() -> Option<PathBuf> {
    find_dir().map(|d| Path::new("/dev").join(d.file_name().unwrap()))
}

/// USB product id of the device carrying the LampArray interface (sysfs only).
pub(crate) fn product() -> Option<u16> {
    hid_ids(&find_dir()?).map(|(_, p)| p)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Lamp {
    pub id: u16,
    /// Position in micrometres.
    pub x: u32,
    pub y: u32,
    pub z: u32,
    /// LampPurposes bits: 1 control, 2 accent, 4 branding, 8 status, 0x10 illumination.
    pub purposes: u32,
    /// HID keyboard usage the lamp sits under, 0 = not on a key.
    pub key: u8,
    /// Maximum red, green, blue and overall intensity values for this lamp.
    pub levels: [u8; 4],
    pub programmable: bool,
}

pub struct LampArray {
    file: File,
    path: PathBuf,
    count: u16,
    min_update_us: u32,
}

impl LampArray {
    pub fn open() -> Result<Self> {
        let path = find().ok_or(Error::NotFound)?;
        let file = OpenOptions::new().read(true).write(true).open(&path)?;
        let mut a = LampArray { file, path, count: 0, min_update_us: 0 };
        let b = a.get(ATTRIBUTES, 23)?;
        a.count = u16::from_le_bytes([b[1], b[2]]);
        a.min_update_us = u32::from_le_bytes([b[19], b[20], b[21], b[22]]);
        if a.count == 0 { return Err(Error::BadReport("LampArray reports 0 lamps")); }
        Ok(a)
    }

    pub fn path(&self) -> &Path { &self.path }
    pub fn count(&self) -> u16 { self.count }
    pub fn min_update_us(&self) -> u32 { self.min_update_us }
    pub fn raw_fd(&self) -> i32 { self.file.as_raw_fd() }

    fn set(&self, buf: &[u8]) -> Result<()> {
        if unsafe { libc::ioctl(self.file.as_raw_fd(), ioc(0x06, buf.len()) as _, buf.as_ptr()) } < 0 {
            return Err(io::Error::last_os_error().into());
        }
        Ok(())
    }

    fn get(&self, id: u8, len: usize) -> Result<Vec<u8>> {
        let mut b = vec![0u8; len];
        b[0] = id;
        if unsafe { libc::ioctl(self.file.as_raw_fd(), ioc(0x07, len) as _, b.as_mut_ptr()) } < 0 {
            return Err(io::Error::last_os_error().into());
        }
        Ok(b)
    }

    pub fn lamps(&self) -> Result<Vec<Lamp>> {
        (0..self.count).map(|i| {
            self.set(&[LAMP_REQUEST, i as u8, (i >> 8) as u8])?;
            let lamp = parse_lamp(&self.get(LAMP_RESPONSE, 29)?)?;
            if lamp.id != i { return Err(Error::BadReport("unexpected LampAttributesResponse lamp ID")); }
            Ok(lamp)
        }).collect()
    }

    /// Off = the host drives the lamps (RAM only); on = the controller's own (Spectrum) effect.
    pub fn set_autonomous(&self, on: bool) -> Result<()> { self.set(&control(on)) }

    /// One frame: a colour per lamp, in lamp-id order.
    pub fn show(&self, lamps: &[Lamp], colors: &[Rgb]) -> Result<()> {
        if lamps.len() != self.count as usize || colors.len() != lamps.len() {
            return Err(Error::Range("one colour per lamp"));
        }
        let colors: Vec<_> = lamps.iter().zip(colors).map(|(lamp, color)| rgbi(lamp, *color)).collect();
        frame_reports(&colors).iter().try_for_each(|r| self.send(r))
    }

    pub fn send(&self, report: &[u8]) -> Result<()> { self.set(report) }
}

pub fn control(autonomous: bool) -> [u8; 2] { [CONTROL, autonomous as u8] }

/// Autonomous mode back on through a raw fd: one ioctl, nothing else, so it is
/// safe inside a signal handler (the stream's last resort on SIGTERM / abort).
pub fn restore_autonomous_fd(fd: i32) {
    let b = control(true);
    unsafe { libc::ioctl(fd, ioc(0x06, b.len()) as _, b.as_ptr()); }
}

fn parse_lamp(b: &[u8]) -> Result<Lamp> {
    if b.len() < 29 || b[0] != LAMP_RESPONSE { return Err(Error::BadReport("LampAttributesResponse")); }
    let u32_at = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    Ok(Lamp { id: u16::from_le_bytes([b[1], b[2]]), x: u32_at(3), y: u32_at(7), z: u32_at(11), purposes: u32_at(19), key: b[28],
              levels: [b[23], b[24], b[25], b[26]], programmable: b[27] != 0 })
}

/// Reports for one frame. Runs of 8+ equal colours go as one range update, everything else as
/// multi updates of 8 lamps; only the last report carries "update complete", so the frame shows at once.
fn frame_reports(colors: &[[u8; 4]]) -> Vec<Vec<u8>> {
    let mut out = Vec::new();
    let mut pending: Vec<(u16, [u8; 4])> = Vec::new();
    for (i, j) in runs(colors) {
        if j - i >= MULTI_LAMPS {
            out.push(range(i as u16, (j - 1) as u16, colors[i]));
        } else {
            pending.extend((i..j).map(|k| (k as u16, colors[k])));
        }
    }
    out.extend(pending.chunks(MULTI_LAMPS).map(multi));
    complete(out)
}

/// The runs of equal colours, as `first..end`.
fn runs(colors: &[[u8; 4]]) -> Vec<(usize, usize)> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < colors.len() {
        let j = (i + 1..colors.len()).find(|&j| colors[j] != colors[i]).unwrap_or(colors.len());
        out.push((i, j));
        i = j;
    }
    out
}

/// Marks the last report: it shows the frame.
fn complete(mut reports: Vec<Vec<u8>>) -> Vec<Vec<u8>> {
    if let Some(last) = reports.last_mut() {
        let flags = if last[0] == RANGE_UPDATE { 1 } else { 2 };
        last[flags] |= UPDATE_COMPLETE;
    }
    reports
}

/// What the lamps of a stream show. A report takes about 3 ms on the 16AFR10H, so a whole frame of its 319 lamps
/// takes 120 ms: too long for lights that follow sound. Each update therefore carries only as many reports as fit, for
/// the lamps that are furthest from the colour they should have; the others keep theirs and get their turn in the next.
#[derive(Default)]
pub struct Shown {
    colors: Vec<[u8; 4]>,
    /// For how many updates each lamp has been waiting for its colour.
    waiting: Vec<u16>,
    /// The next lamp of the slow round that repeats every lamp, should the controller ever have missed one.
    round: usize,
}

impl Shown {
    /// The next at most `budget` reports on the way to `colors` (one per lamp), to be sent in order: the controller
    /// shows them all when the last one arrives. Empty once every lamp shows its colour.
    pub fn next(&mut self, lamps: &[Lamp], colors: &[Rgb], budget: usize) -> Result<Vec<Vec<u8>>> {
        if colors.len() != lamps.len() { return Err(Error::Range("one colour per lamp")); }
        let target: Vec<_> = lamps.iter().zip(colors).map(|(lamp, color)| rgbi(lamp, *color)).collect();
        Ok(self.advance(&target, |k| lamps[k].key != 0, budget))
    }

    /// `key`: the lamp is under a key; those go before the strips.
    fn advance(&mut self, target: &[[u8; 4]], key: impl Fn(usize) -> bool, budget: usize) -> Vec<Vec<u8>> {
        if self.colors.len() != target.len() {
            *self = Shown { colors: target.to_vec(), waiting: vec![0; target.len()], round: 0 };
            return frame_reports(target);
        }
        let urgency: Vec<u32> = (0..target.len()).map(|k| {
            let away = target[k].iter().zip(&self.colors[k]).map(|(a, b)| u32::from(a.abs_diff(*b))).max().unwrap_or(0);
            if away == 0 { 0 } else { away * if key(k) { 3 } else { 2 } + 2 * u32::from(self.waiting[k]) }
        }).collect();
        // One colour over many lamps is one report; the rest go by urgency, eight to a report.
        let mut reports: Vec<(u32, Vec<usize>, Vec<u8>)> = Vec::new();
        let mut single: Vec<usize> = Vec::new();
        for (i, j) in runs(target) {
            let changed: Vec<usize> = (i..j).filter(|&k| urgency[k] > 0).collect();
            if changed.len() >= MULTI_LAMPS {
                reports.push((changed.iter().map(|&k| urgency[k]).sum(), changed, range(i as u16, (j - 1) as u16, target[i])));
            } else {
                single.extend(changed);
            }
        }
        if reports.is_empty() && single.is_empty() { return Vec::new(); }
        single.sort_by_key(|&k| std::cmp::Reverse(urgency[k]));
        for lamps in single.chunks(MULTI_LAMPS) {
            let colors: Vec<_> = lamps.iter().map(|&k| (k as u16, target[k])).collect();
            reports.push((lamps.iter().map(|&k| urgency[k]).sum(), lamps.to_vec(), multi(&colors)));
        }
        reports.sort_by_key(|r| std::cmp::Reverse(r.0));
        // One report of the budget is for the slow round.
        reports.truncate(budget.saturating_sub(1).max(1));
        let again: Vec<usize> = (0..MULTI_LAMPS.min(target.len())).map(|n| (self.round + n) % target.len()).collect();
        self.round = (self.round + MULTI_LAMPS) % target.len();
        for (wait, urgent) in self.waiting.iter_mut().zip(&urgency) { *wait = if *urgent > 0 { wait.saturating_add(1) } else { 0 }; }
        for &k in reports.iter().flat_map(|r| &r.1).chain(&again) {
            self.colors[k] = target[k];
            self.waiting[k] = 0;
        }
        let mut out: Vec<_> = reports.into_iter().map(|r| r.2).collect();
        if budget > 1 { out.push(multi(&again.iter().map(|&k| (k as u16, target[k])).collect::<Vec<_>>())); }
        complete(out)
    }
}

fn rgbi(lamp: &Lamp, color: Rgb) -> [u8; 4] {
    let [red, green, blue, intensity] = lamp.levels;
    let scale = |value: u8, max: u8| ((u16::from(value) * u16::from(max) + 127) / 255) as u8;
    if lamp.programmable {
        let r = scale(color.0, red);
        let g = scale(color.1, green);
        let b = scale(color.2, blue);
        [r, g, b, if r | g | b == 0 { 0 } else { intensity }]
    } else {
        [0, 0, 0, scale(color.0.max(color.1).max(color.2), intensity)]
    }
}

fn range(first: u16, last: u16, c: [u8; 4]) -> Vec<u8> {
    let mut b = vec![RANGE_UPDATE, 0];
    b.extend(first.to_le_bytes());
    b.extend(last.to_le_bytes());
    b.extend(c);
    b
}

fn multi(lamps: &[(u16, [u8; 4])]) -> Vec<u8> {
    let mut b = vec![0u8; 3 + 2 * MULTI_LAMPS + 4 * MULTI_LAMPS];
    b[0] = MULTI_UPDATE;
    b[1] = lamps.len() as u8;
    for (k, (id, c)) in lamps.iter().enumerate() {
        b[3 + 2 * k..5 + 2 * k].copy_from_slice(&id.to_le_bytes());
        b[19 + 4 * k..23 + 4 * k].copy_from_slice(c);
    }
    b
}

#[cfg(test)]
mod tests {
    use super::*;

    // hidraw7 of a Legion Pro 7 16AFR10H (048D:C193).
    const DESC_16AFR10H: &str = "05 59 09 01 a1 01 85 01 09 02 a1 02 09 03 15 00 27 ff ff 00 00 75 10 95 01 b1 03 09 04 09 05 09 \
        06 09 07 09 08 15 00 27 ff ff ff 7f 75 20 95 05 b1 03 c0 85 02 09 20 a1 02 09 21 15 00 27 ff ff \
        00 00 75 10 95 01 b1 02 c0 85 03 09 22 a1 02 09 21 15 00 27 ff ff 00 00 75 10 95 01 b1 02 09 23 \
        09 24 09 25 09 27 09 26 15 00 27 ff ff ff 7f 75 20 95 05 b1 02 09 28 09 29 09 2a 09 2b 09 2c 09 \
        2d 15 00 26 ff 00 75 08 95 06 b1 02 c0 85 04 09 50 a1 02 09 03 09 55 15 00 25 08 75 08 95 02 b1 \
        02 09 21 15 00 27 ff ff 00 00 75 10 95 08 b1 02 09 51 09 52 09 53 09 54 09 51 09 52 09 53 09 54 \
        15 00 26 ff 00 75 08 95 20 b1 02 c0 85 05 09 60 a1 02 09 55 15 00 25 08 75 08 95 01 b1 02 09 61 \
        09 62 15 00 27 ff ff 00 00 75 10 95 02 b1 02 09 51 09 52 09 53 09 54 15 00 26 ff 00 75 08 95 04 \
        b1 02 c0 85 06 09 70 a1 02 09 71 15 00 25 01 75 08 95 01 b1 02 c0 c0";

    fn bytes(s: &str) -> Vec<u8> { s.split_whitespace().map(|h| u8::from_str_radix(h, 16).unwrap()).collect() }

    #[test]
    fn descriptor_match() {
        let d = bytes(DESC_16AFR10H);
        assert!(is_lamparray(&d));
        // The Spectrum interface of the same device (vendor page 0xFF89) is not a LampArray.
        assert!(!is_lamparray(&bytes("06 89 ff 09 11 a1 01 85 5a 09 01 15 00 26 ff 00")));
        // Same usages under other report ids: refused rather than guessed.
        let mut moved = d.clone();
        let at = moved.windows(4).position(|w| w == [0x85, 0x06, 0x09, 0x70]).unwrap();
        moved[at + 1] = 0x07;
        assert!(!is_lamparray(&moved));
    }

    #[test]
    fn lamp_response() {
        // Lamp 0 of the 16AFR10H: Esc at (21.8, 67.0, 10.0) mm, purpose control, usage 0x29.
        let mut b = vec![3u8, 0, 0];
        for v in [21_800u32, 67_000, 10_000, 0, 1] { b.extend(v.to_le_bytes()); }
        b.extend([0xff, 0xff, 0xff, 1, 1, 0x29]);
        assert_eq!(parse_lamp(&b).unwrap(), Lamp { id: 0, x: 21_800, y: 67_000, z: 10_000, purposes: 1, key: 0x29, levels: [255, 255, 255, 1], programmable: true });
        assert!(parse_lamp(&b[..20]).is_err());
    }

    #[test]
    fn encodes_each_lamps_supported_levels() {
        let mut lamp = Lamp { id: 0, x: 0, y: 0, z: 0, purposes: 0, key: 0,
                              levels: [7, 0, 15, 32], programmable: true };
        assert_eq!(rgbi(&lamp, Rgb(255, 255, 128)), [7, 0, 8, 32]);
        assert_eq!(rgbi(&lamp, Rgb(0, 255, 0)), [0, 0, 0, 0]);
        let mut colors = vec![rgbi(&lamp, Rgb(255, 255, 128)); 8];
        lamp.programmable = false;
        assert_eq!(rgbi(&lamp, Rgb(0, 128, 0)), [0, 0, 0, 16]);
        colors.push(rgbi(&lamp, Rgb(255, 255, 128)));
        let reports = frame_reports(&colors);
        assert_eq!(reports.len(), 2);
        assert_eq!(&reports[0][6..10], &[7, 0, 8, 32]);
        assert_eq!(&reports[1][19..23], &[0, 0, 0, 32]);
    }

    #[test]
    fn control_report() {
        assert_eq!(control(false), [6, 0]);
        assert_eq!(control(true), [6, 1]);
    }

    #[test]
    fn uniform_frame_is_one_range_update() {
        let r = frame_reports(&[[1, 2, 3, 1]; 319]);
        assert_eq!(r, vec![vec![5, 1, 0, 0, 0x3e, 0x01, 1, 2, 3, 1]]);
    }

    #[test]
    fn mixed_frame() {
        // 3 single lamps, a run of 10, 1 single: one range + one multi (4 lamps), complete on the last.
        let mut c = vec![[9, 0, 0, 1], [0, 9, 0, 1], [0, 0, 9, 1]];
        c.extend([[5, 5, 5, 1]; 10]);
        c.push([7, 7, 7, 1]);
        let r = frame_reports(&c);
        assert_eq!(r.len(), 2);
        assert_eq!(r[0], vec![5, 0, 3, 0, 12, 0, 5, 5, 5, 1]);
        let m = &r[1];
        assert_eq!(m.len(), 51);
        assert_eq!(&m[..3], &[4, 4, UPDATE_COMPLETE]);
        assert_eq!(&m[3..11], &[0, 0, 1, 0, 2, 0, 13, 0]);
        assert_eq!(&m[19..35], &[9, 0, 0, 1, 0, 9, 0, 1, 0, 0, 9, 1, 7, 7, 7, 1]);
        assert!(m[35..].iter().all(|&x| x == 0));
    }

    #[test]
    fn multi_updates_split_by_eight() {
        let c: Vec<_> = (0..20u8).map(|i| [i, 0, 0, 1]).collect();
        let r = frame_reports(&c);
        assert_eq!(r.iter().map(|m| m[1]).collect::<Vec<_>>(), vec![8, 8, 4]);
        assert_eq!(r.iter().map(|m| m[2]).collect::<Vec<_>>(), vec![0, 0, UPDATE_COMPLETE]);
    }

    /// Applies reports the way the controller does.
    fn apply(state: &mut [[u8; 4]], reports: &[Vec<u8>]) {
        for r in reports {
            if r[0] == RANGE_UPDATE {
                let at = |o: usize| u16::from_le_bytes([r[o], r[o + 1]]) as usize;
                for lamp in &mut state[at(2)..=at(4)] { lamp.copy_from_slice(&r[6..10]); }
            } else {
                for k in 0..r[1] as usize {
                    let id = u16::from_le_bytes([r[3 + 2 * k], r[4 + 2 * k]]) as usize;
                    state[id].copy_from_slice(&r[19 + 4 * k..23 + 4 * k]);
                }
            }
        }
    }

    #[test]
    fn a_long_frame_is_spread_and_the_largest_changes_go_first() {
        let start: Vec<_> = (0..319u32).map(|i| [(i % 200) as u8, 10, 0, 1]).collect();
        let mut shown = Shown::default();
        let mut lamps = vec![[0; 4]; 319];
        apply(&mut lamps, &shown.advance(&start, |k| k < 102, 5));
        assert_eq!(lamps, start, "the first frame is a whole one");
        assert!(shown.advance(&start, |k| k < 102, 5).is_empty(), "nothing changes: nothing is sent");
        // Every lamp drifts a little, sixteen keys jump.
        let mut target: Vec<_> = start.iter().map(|c| [c[0], 14, 0, 1]).collect();
        for c in &mut target[40..56] { c[2] = 200; }
        let first = shown.advance(&target, |k| k < 102, 5);
        assert_eq!(first.len(), 5);
        assert_eq!(first.iter().map(|r| r[2]).collect::<Vec<_>>(), [0, 0, 0, 0, UPDATE_COMPLETE]);
        apply(&mut lamps, &first);
        assert_eq!(lamps[40..56], target[40..56], "the jump is in the first update");
        let mut updates = 1;
        loop {
            let next = shown.advance(&target, |k| k < 102, 5);
            if next.is_empty() { break; }
            assert!(next.len() <= 5);
            apply(&mut lamps, &next);
            updates += 1;
        }
        assert_eq!(lamps, target, "every lamp arrives");
        assert!(updates <= 11, "{updates} updates");
    }

    #[test]
    fn a_waiting_lamp_gets_its_turn_beside_constant_large_changes() {
        let mut target = vec![[0, 0, 0, 1]; 80];
        for (i, c) in target.iter_mut().enumerate() { c[1] = i as u8; }
        let mut shown = Shown::default();
        let mut lamps = target.clone();
        shown.advance(&target, |_| true, 2);
        target[79][0] = 1;
        let arrived = (0..200).find(|n| {
            for (i, c) in target[..16].iter_mut().enumerate() { c[2] = if n % 2 == 0 { 100 + i as u8 } else { 0 }; }
            apply(&mut lamps, &shown.advance(&target, |_| true, 2));
            lamps[79] == target[79]
        });
        assert!(arrived.is_some_and(|n| n <= 10), "{arrived:?}");
    }

    #[test]
    fn one_colour_is_one_range() {
        let mut shown = Shown::default();
        shown.advance(&[[5, 5, 5, 1]; 40], |_| true, 1);
        assert_eq!(shown.advance(&[[6, 5, 5, 1]; 40], |_| true, 1), vec![vec![5, 1, 0, 0, 39, 0, 6, 5, 5, 1]]);
    }
}
