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
//!
//! Speed, read back from the 16AFR10H while it was being driven: a report takes 3 ms, and the
//! controller only shows a frame when it gets idle time after it. All 319 lamps (40 reports) plus
//! 32 ms of idle give 6.6 frames/s, the 102 keys plus 9 reports for the strips 10.3, the keys alone
//! 12.6. Sending without a pause, or keys more than about 15 times a second, shows *fewer* frames
//! (1.5 and 3 per second). Hence [`Painter`] and [`FRAME_PERIOD`]. A frame on a beat carries the keys alone,
//! 13 reports instead of 22, so that it shows 27 ms earlier; the strips follow with the next frame.

use super::{feature_len, hid_ids, hidraw_dirs, is_spectrum_candidate, is_spectrum_product, Error, Result, Rgb, REPORT_ID, REPORT_LEN};
use std::collections::HashSet;
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::path::{Path, PathBuf};
use std::time::Duration;

/// Shortest time from the start of one frame to the start of the next (see the module text).
pub const FRAME_PERIOD: Duration = Duration::from_millis(70);
/// Reports in one frame at most: the 13 of a full set of keys and 9 for the strips.
const FRAME_REPORTS: usize = 22;
/// Spectrum controller known to have the host switch.
const HOST_SWITCH_PRODUCT: u16 = 0xC197;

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
    host: Option<File>,
}

/// Lenovo's own "the computer drives the lights" switch on the Spectrum interface. Not stored.
/// Without it the 16AFR10H reported its stored effect as the shown colours all along.
fn host_switch(on: bool) -> [u8; REPORT_LEN] {
    let mut b = [0u8; REPORT_LEN];
    b[..5].copy_from_slice(&[REPORT_ID, 0xAA, 1, 0, !on as u8]);
    b
}

fn open_host_switch() -> Option<File> {
    let dir = hidraw_dirs().into_iter().find(|d| {
        hid_ids(d).is_some_and(|(v, p)| p == HOST_SWITCH_PRODUCT && is_spectrum_candidate(v, feature_len(d)))
    })?;
    OpenOptions::new().read(true).write(true).open(Path::new("/dev").join(dir.file_name()?)).ok()
}

impl LampArray {
    pub fn open() -> Result<Self> {
        let path = find().ok_or(Error::NotFound)?;
        let file = OpenOptions::new().read(true).write(true).open(&path)?;
        let mut a = LampArray { file, path, count: 0, min_update_us: 0, host: None };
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

    /// Opens the Spectrum interface for the host switch, where the keyboard has one. From then on
    /// [`Self::set_autonomous`] works it too. Needs the rights to open that node, so call it before dropping them.
    pub fn use_host_switch(&mut self) -> bool {
        self.host = open_host_switch();
        self.host.is_some()
    }

    /// Descriptor of the interface with the host switch, -1 without one.
    pub fn host_fd(&self) -> i32 { self.host.as_ref().map_or(-1, |f| f.as_raw_fd()) }

    /// A keyboard that refuses the switch is driven through LampArray alone, so no error is returned.
    fn switch_host(&self, on: bool) {
        let fd = self.host_fd();
        if fd < 0 { return; }
        // Other users hold this lock over a question and its answer; do not write in between.
        unsafe {
            let locked = libc::flock(fd, libc::LOCK_EX) == 0;
            let b = host_switch(on);
            libc::ioctl(fd, ioc(0x06, b.len()) as _, b.as_ptr());
            if locked { libc::flock(fd, libc::LOCK_UN); }
        }
    }

    /// Off = the host drives the lamps (RAM only); on = the controller's own (Spectrum) effect.
    pub fn set_autonomous(&self, on: bool) -> Result<()> {
        if !on { self.switch_host(true); }
        let done = self.set(&control(on));
        if on { self.switch_host(false); }
        done
    }

    /// Sends what [`Painter::reports`] returned.
    pub fn send(&self, reports: &[Vec<u8>]) -> Result<()> { reports.iter().try_for_each(|r| self.set(r)) }

    /// One frame: a colour per lamp, in lamp-id order.
    pub fn show(&self, lamps: &[Lamp], colors: &[Rgb]) -> Result<()> {
        if lamps.len() != self.count as usize || colors.len() != lamps.len() {
            return Err(Error::Range("one colour per lamp"));
        }
        let colors: Vec<_> = lamps.iter().zip(colors).map(|(lamp, color)| rgbi(lamp, *color)).collect();
        frame_reports(&colors).iter().try_for_each(|r| self.set(r))
    }
}

pub fn control(autonomous: bool) -> [u8; 2] { [CONTROL, autonomous as u8] }

/// Autonomous mode back on through a raw fd: one ioctl, nothing else, so it is
/// safe inside a signal handler (the stream's last resort on SIGTERM / abort).
/// `host_fd`: [`LampArray::host_fd`], -1 = none.
pub fn restore_autonomous_fd(fd: i32, host_fd: i32) {
    let b = control(true);
    unsafe { libc::ioctl(fd, ioc(0x06, b.len()) as _, b.as_ptr()); }
    if host_fd >= 0 {
        let b = host_switch(false);
        unsafe { libc::ioctl(host_fd, ioc(0x06, b.len()) as _, b.as_ptr()); }
    }
}

/// Turns frames into the reports worth sending: only lamps whose colour changed, every key in every
/// frame, and the strips in turns when all of them do not fit into [`FRAME_REPORTS`].
pub struct Painter {
    lamps: Vec<Lamp>,
    target: Vec<[u8; 4]>,
    /// What the controller holds. None = not written yet.
    sent: Vec<Option<[u8; 4]>>,
    /// Strip lamp to begin with: the first one that did not fit last time.
    turn: usize,
    /// The last frame left the strips out.
    strips_wait: bool,
}

impl Painter {
    pub fn new(lamps: Vec<Lamp>) -> Self {
        let n = lamps.len();
        Painter { lamps, target: vec![[0; 4]; n], sent: vec![None; n], turn: 0, strips_wait: false }
    }

    /// The newest frame: a colour per lamp, in lamp-id order.
    pub fn set(&mut self, colors: &[Rgb]) -> Result<()> {
        if colors.len() != self.lamps.len() { return Err(Error::Range("one colour per lamp")); }
        for ((to, lamp), color) in self.target.iter_mut().zip(&self.lamps).zip(colors) { *to = rgbi(lamp, *color); }
        Ok(())
    }

    /// Lamps still differ from the newest frame.
    pub fn pending(&self) -> bool { self.sent.iter().zip(&self.target).any(|(s, t)| *s != Some(*t)) }

    /// The next reports, which the caller must send. Empty = the keyboard shows the newest frame.
    /// `beat`: the keys alone, as fast as they go, unless the strips have waited since the last frame.
    pub fn reports(&mut self, beat: bool) -> Vec<Vec<u8>> {
        let (out, first_left, waiting) = self.plan(beat);
        for (_, ids) in &out {
            for &i in ids { self.sent[i] = Some(self.target[i]); }
        }
        if let Some(next) = first_left { self.turn = next; }
        self.strips_wait = waiting;
        let mut out: Vec<Vec<u8>> = out.into_iter().map(|(report, _)| report).collect();
        complete(&mut out);
        out
    }

    /// How many reports the next frame takes.
    pub fn cost(&self) -> usize { self.plan(false).0.len() }

    /// The next reports with their lamps, the first strip lamp that found no room, and whether the strips were left out.
    fn plan(&self, beat: bool) -> (Vec<Packed>, Option<usize>, bool) {
        let n = self.lamps.len();
        let changed = |i: &usize| self.sent[*i] != Some(self.target[*i]);
        let keys: Vec<usize> = (0..n).filter(|&i| self.lamps[i].key != 0).filter(changed).collect();
        let strips: Vec<usize> = (0..n).map(|k| (self.turn + k) % n).filter(|&i| self.lamps[i].key == 0).filter(changed).collect();
        let mut out = pack(&keys, &self.target);
        if beat && !out.is_empty() && !strips.is_empty() && !self.strips_wait { return (out, None, true); }
        let room = FRAME_REPORTS.saturating_sub(out.len()).max(1);
        let packed = pack(&strips, &self.target);
        let left = packed.iter().skip(room).flat_map(|(_, ids)| ids).copied().collect::<HashSet<_>>();
        out.extend(packed.into_iter().take(room));
        (out, strips.into_iter().find(|i| left.contains(i)), false)
    }
}

/// A report and the lamps it carries.
type Packed = (Vec<u8>, Vec<usize>);

/// Reports for `ids` with the lamps each one carries. Runs of 8+ neighbours in one colour go as a range.
fn pack(ids: &[usize], colors: &[[u8; 4]]) -> Vec<Packed> {
    let mut out = Vec::new();
    let mut single = Vec::new();
    let mut rest = ids;
    while !rest.is_empty() {
        let len = 1 + rest.windows(2).take_while(|w| w[1] == w[0] + 1 && colors[w[0]] == colors[w[1]]).count();
        let (run, after) = rest.split_at(len);
        rest = after;
        if run.len() >= MULTI_LAMPS {
            out.push((range(run[0] as u16, run[run.len() - 1] as u16, colors[run[0]]), run.to_vec()));
        } else {
            single.extend_from_slice(run);
        }
    }
    out.extend(single.chunks(MULTI_LAMPS).map(|c| {
        (multi(&c.iter().map(|&i| (i as u16, colors[i])).collect::<Vec<_>>()), c.to_vec())
    }));
    out
}

/// "Update complete" on the last report alone, so the frame shows at once.
fn complete(reports: &mut [Vec<u8>]) {
    if let Some(last) = reports.last_mut() {
        let flags = if last[0] == RANGE_UPDATE { 1 } else { 2 };
        last[flags] |= UPDATE_COMPLETE;
    }
}

fn parse_lamp(b: &[u8]) -> Result<Lamp> {
    if b.len() < 29 || b[0] != LAMP_RESPONSE { return Err(Error::BadReport("LampAttributesResponse")); }
    let u32_at = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    Ok(Lamp { id: u16::from_le_bytes([b[1], b[2]]), x: u32_at(3), y: u32_at(7), z: u32_at(11), purposes: u32_at(19), key: b[28],
              levels: [b[23], b[24], b[25], b[26]], programmable: b[27] != 0 })
}

/// Reports for one whole frame.
fn frame_reports(colors: &[[u8; 4]]) -> Vec<Vec<u8>> {
    let ids: Vec<usize> = (0..colors.len()).collect();
    let mut out: Vec<_> = pack(&ids, colors).into_iter().map(|(report, _)| report).collect();
    complete(&mut out);
    out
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

    /// 102 keys, 217 strip lamps, as on the 16AFR10H.
    fn keyboard() -> Vec<Lamp> {
        (0..319).map(|id| Lamp { id, x: 0, y: 0, z: 0, purposes: 0, key: if id < 102 { 4 } else { 0 },
                                 levels: [255, 255, 255, 1], programmable: true }).collect()
    }

    /// Applies the reports like the controller and returns the lamps they carried.
    fn apply(held: &mut [[u8; 4]], reports: &[Vec<u8>]) -> Vec<usize> {
        let mut ids = Vec::new();
        for r in reports {
            let u16_at = |o: usize| usize::from(u16::from_le_bytes([r[o], r[o + 1]]));
            if r[0] == RANGE_UPDATE {
                held[u16_at(2)..=u16_at(4)].iter_mut().for_each(|c| c.copy_from_slice(&r[6..10]));
                ids.extend(u16_at(2)..=u16_at(4));
            } else {
                for k in 0..r[1] as usize { let i = u16_at(3 + 2 * k); held[i].copy_from_slice(&r[19 + 4 * k..23 + 4 * k]); ids.push(i); }
            }
        }
        ids
    }

    #[test]
    fn painter_sends_all_keys_first_and_the_strips_in_turns() {
        let mut p = Painter::new(keyboard());
        let mut held = vec![[9; 4]; 319];
        let mut strips = std::collections::BTreeSet::new();
        for frame in 0..4u8 {
            let colors: Vec<_> = (0..319).map(|i| Rgb(i as u8, 100 + frame, 1)).collect();
            p.set(&colors).unwrap();
            let reports = p.reports(false);
            assert_eq!(reports.len(), FRAME_REPORTS);
            assert!(reports[..21].iter().all(|r| r[2] == 0));
            assert_eq!(reports[21][2], UPDATE_COMPLETE);
            let ids = apply(&mut held, &reports);
            assert!((0..102).all(|i| ids[i] == i && held[i] == p.target[i]));
            strips.extend(ids[102..].iter().copied());
        }
        assert_eq!(strips.len(), 217);  // 28 reports, 9 a frame: nobody waits longer than four frames
        // Without a new frame the rest follows, then nothing is sent any more.
        while p.pending() { let r = p.reports(false); assert!(!r.is_empty()); apply(&mut held, &r); }
        assert_eq!(held, p.target);
        assert!(p.reports(false).is_empty());
    }

    #[test]
    fn painter_sends_only_changes() {
        let mut p = Painter::new(keyboard());
        let mut colors = vec![Rgb(0, 0, 0); 319];
        p.set(&colors).unwrap();
        assert_eq!(p.reports(false).len(), 2);  // black is written too: what the lamps showed before is unknown
        assert!(!p.pending());
        colors[5] = Rgb(1, 2, 3);
        colors[200] = Rgb(4, 5, 6);
        p.set(&colors).unwrap();
        let mut held = vec![[0; 4]; 319];
        assert_eq!(apply(&mut held, &p.reports(false)), [5, 200]);
        assert!(p.set(&colors[1..]).is_err());
    }

    #[test]
    fn painter_sends_the_keys_alone_on_a_beat() {
        let mut p = Painter::new(keyboard());
        let frame = |n: u8| (0..319).map(|i| Rgb(i as u8, n, 1)).collect::<Vec<_>>();
        let mut held = vec![[9; 4]; 319];
        p.set(&frame(0)).unwrap();
        while p.pending() { let r = p.reports(false); apply(&mut held, &r); }
        p.set(&frame(1)).unwrap();
        assert_eq!(p.cost(), FRAME_REPORTS);
        let reports = p.reports(true);
        assert_eq!((reports.len(), reports[12][2]), (13, UPDATE_COMPLETE));
        assert_eq!(apply(&mut held, &reports), (0..102).collect::<Vec<_>>());
        // A second beat right after it must not keep the strips waiting for ever.
        p.set(&frame(2)).unwrap();
        assert_eq!(p.reports(true).len(), FRAME_REPORTS);
        p.set(&frame(3)).unwrap();
        assert_eq!(p.reports(true).len(), 13);
        // Without another frame the strips follow by themselves.
        assert!(p.pending() && !p.reports(false).is_empty());
        // A beat that changes the strips alone shows them.
        let mut p = Painter::new(keyboard());
        p.set(&frame(0)).unwrap();
        while p.pending() { p.reports(false); }
        let mut colors = frame(0);
        colors[200] = Rgb(1, 2, 3);
        p.set(&colors).unwrap();
        assert_eq!(p.reports(true).len(), 1);
    }

    #[test]
    fn host_switch_report() {
        assert_eq!(host_switch(true)[..6], [7, 0xAA, 1, 0, 0, 0]);
        assert_eq!(host_switch(false)[..6], [7, 0xAA, 1, 0, 1, 0]);
    }
}
