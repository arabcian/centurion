//! Lenovo Legion Spectrum keyboard (ITE 8258; USB 048D:C1xx on Gen10, C9xx on
//! Gen7–9 and Legion 9, C6xx on LOQ Gen10 / Legion 5 Gen11) over Linux hidraw,
//! plus the older 4-zone RGB keyboard (048D:C9xx, 33-byte report) in [`zone4`].
//!
//! Copyright (C) 2026 arabcian — SPDX-License-Identifier: GPL-3.0-or-later
//!
//! Protocol learned from Lenovo Legion Toolkit (GPL-3.0,
//! github.com/LenovoLegionToolkit-Team/LenovoLegionToolkit); this is an
//! independent implementation, no LLT code is included. Verified on a
//! Legion Pro 7 16AFR10H (048d:c197):
//! every transfer is a 960-byte feature report, id 7, header `07 <op> C0 03`.
//! Per-key colour works through firmware "Always" effects (one per colour group, op CB).
//! Host-driven Aurora (D0/A1) is NOT used: Gen10 firmware ignores LLT's A1 frames
//! (tested on 16AFR10H: the per-key state report stays black whatever is sent).
//!
//! Profile writes (CB) land in the controller's non-volatile store and survive
//! reboots and OS switches — never drive animations with them.

use std::collections::HashMap;
use std::fmt;
use std::fs::{self, File, OpenOptions};
use std::io;
use std::os::fd::AsRawFd;
use std::path::{Path, PathBuf};

pub mod lamparray;

pub const VENDOR_ID: u16 = 0x048D;
pub const PRODUCT_MASK: u16 = 0xFF00;
/// Product-id families the Spectrum controller is known to ship under. They are
/// tried first; since LenovoLegionToolkit 2.34 dropped its product-id filter (new
/// models use other families), any other VENDOR_ID interface is tried after them.
/// The id never selects a device on its own: the interface must declare a
/// REPORT_LEN-byte feature report and answer the compatibility query — the 4-zone
/// keyboards share C9xx but declare 33 bytes.
pub const PRODUCT_MATCHES: [u16; 3] = [0xC100, 0xC900, 0xC600];

pub fn is_spectrum_product(vid: u16, pid: u16) -> bool {
    vid == VENDOR_ID && PRODUCT_MATCHES.contains(&(pid & PRODUCT_MASK))
}

/// Vendor and descriptor alone, as LenovoLegionToolkit 2.34 selects Spectrum candidates.
fn is_spectrum_candidate(vid: u16, feature_len: Option<usize>) -> bool {
    vid == VENDOR_ID && feature_len == Some(REPORT_LEN)
}

/// (vendor, product) of a /sys/class/hidraw/<node> entry.
pub fn hid_ids(dir: &Path) -> Option<(u16, u16)> {
    let uevent = fs::read_to_string(dir.join("device/uevent")).ok()?;
    let id = uevent.lines().find_map(|l| l.strip_prefix("HID_ID="))?;
    let mut it = id.split(':').skip(1).map(|s| u32::from_str_radix(s, 16).ok());
    match (it.next(), it.next()) {
        (Some(Some(v)), Some(Some(p))) if v <= 0xFFFF && p <= 0xFFFF => Some((v as u16, p as u16)),
        _ => None,
    }
}

/// Longest feature report the interface's HID descriptor declares (sysfs only).
pub fn feature_len(dir: &Path) -> Option<usize> {
    max_feature_report_len(&fs::read(dir.join("device/report_descriptor")).ok()?)
}

fn hidraw_dirs() -> Vec<PathBuf> { hidraw_dirs_at(Path::new("/sys/class/hidraw")) }

fn hidraw_dirs_at(root: &Path) -> Vec<PathBuf> {
    let mut v: Vec<PathBuf> = fs::read_dir(root).into_iter().flatten().flatten().map(|e| e.path()).collect();
    v.sort();
    v
}
pub const REPORT_ID: u8 = 7;
pub const REPORT_LEN: usize = 960;
/// Marker keycode meaning "all lights" (used by AuroraSync/audio effects).
pub const ALL_KEYS: u16 = 0x65;
pub const MAX_BRIGHTNESS: u8 = 9;
pub const MAX_PROFILE: u8 = 6;

mod op {
    pub const COMPAT: u8 = 0xD1;
    pub const KEY_COUNT: u8 = 0xC4;
    pub const KEY_PAGE: u8 = 0xC5;
    pub const PROFILE_SET: u8 = 0xC8;
    pub const PROFILE_DEFAULT: u8 = 0xC9;
    pub const PROFILE_GET: u8 = 0xCA;
    pub const EFFECT_SET: u8 = 0xCB;
    pub const EFFECT_GET: u8 = 0xCC;
    pub const BRIGHT_GET: u8 = 0xCD;
    pub const BRIGHT_SET: u8 = 0xCE;
    pub const LOGO_GET: u8 = 0xA5;
    pub const LOGO_SET: u8 = 0xA6;
}

pub type Report = [u8; REPORT_LEN];

// ---------------------------------------------------------------- errors

#[derive(Debug)]
pub enum Error {
    Io(io::Error),
    NotFound,
    Range(&'static str),
    TooLarge { needed: usize },
    BadReport(&'static str),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Io(e) => write!(f, "I/O: {e}"),
            Error::NotFound => write!(f, "Spectrum keyboard (048D:C1xx/C6xx/C9xx) not found"),
            Error::Range(w) => write!(f, "value out of range: {w}"),
            Error::TooLarge { needed } => {
                write!(f, "effect set needs {needed} bytes, report holds {REPORT_LEN}")
            }
            Error::BadReport(w) => write!(f, "malformed report: {w}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<io::Error> for Error {
    fn from(e: io::Error) -> Self {
        Error::Io(e)
    }
}

pub type Result<T> = std::result::Result<T, Error>;

// ---------------------------------------------------------------- types

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
pub struct Rgb(pub u8, pub u8, pub u8);

impl Rgb {
    pub fn parse_hex(s: &str) -> Option<Rgb> {
        let s = s.strip_prefix('#').unwrap_or(s);
        if s.len() != 6 || !s.bytes().all(|b| b.is_ascii_hexdigit()) {
            return None;
        }
        let v = u32::from_str_radix(s, 16).ok()?;
        Some(Rgb((v >> 16) as u8, (v >> 8) as u8, v as u8))
    }
}

impl fmt::Display for Rgb {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:02x}{:02x}{:02x}", self.0, self.1, self.2)
    }
}

#[repr(u8)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EffectType {
    ScrewRainbow = 1,
    RainbowWave = 2,
    ColorChange = 3,
    ColorPulse = 4,
    ColorWave = 5,
    Smooth = 6,
    Rain = 7,
    Ripple = 8,
    AudioBounce = 9,
    AudioRipple = 10,
    Always = 11,
    TypeLighting = 12,
    AuroraSync = 13,
}

impl EffectType {
    pub const ALL: [EffectType; 13] = [
        Self::ScrewRainbow, Self::RainbowWave, Self::ColorChange, Self::ColorPulse,
        Self::ColorWave, Self::Smooth, Self::Rain, Self::Ripple, Self::AudioBounce,
        Self::AudioRipple, Self::Always, Self::TypeLighting, Self::AuroraSync,
    ];

    pub fn from_u8(v: u8) -> Option<Self> {
        Self::ALL.iter().copied().find(|e| *e as u8 == v)
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::ScrewRainbow => "Screw Rainbow",
            Self::RainbowWave => "Rainbow Wave",
            Self::ColorChange => "Color Change",
            Self::ColorPulse => "Color Pulse",
            Self::ColorWave => "Color Wave",
            Self::Smooth => "Smooth",
            Self::Rain => "Rain",
            Self::Ripple => "Ripple",
            Self::AudioBounce => "Audio Bounce",
            Self::AudioRipple => "Audio Ripple",
            Self::Always => "Static",
            Self::TypeLighting => "Type Lighting",
            Self::AuroraSync => "Aurora Sync",
        }
    }

    /// Needs host-side audio/screen processing; not usable on Linux yet.
    pub fn needs_host(self) -> bool {
        matches!(self, Self::AudioBounce | Self::AudioRipple | Self::AuroraSync)
    }
    pub fn has_speed(self) -> bool {
        !matches!(self, Self::Always) && !self.needs_host()
    }
    /// Linear direction (up/down/left/right).
    pub fn has_direction(self) -> bool {
        matches!(self, Self::RainbowWave | Self::ColorWave)
    }
    pub fn has_clockwise(self) -> bool {
        matches!(self, Self::ScrewRainbow)
    }
    pub fn has_colors(self) -> bool {
        matches!(
            self,
            Self::Always | Self::ColorChange | Self::ColorPulse | Self::ColorWave
                | Self::Rain | Self::Ripple | Self::TypeLighting | Self::Smooth
        )
    }
}

/// Raw effect as stored by the firmware. Unknown type ids are kept verbatim.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Effect {
    pub kind: u8,
    pub speed: u8,     // 0 none, 1..=3
    pub clockwise: u8, // 0 none, 1 cw, 2 ccw
    pub direction: u8, // 0 none, 1 up, 2 down, 3 right->left, 4 left->right
    pub color_mode: u8, // 0 none, 1 random, 2 list
    pub colors: Vec<Rgb>,
    pub keys: Vec<u16>,
}

impl Effect {
    pub fn solid(color: Rgb, keys: Vec<u16>) -> Self {
        Effect {
            kind: EffectType::Always as u8,
            speed: 0,
            clockwise: 0,
            direction: 0,
            color_mode: 2,
            colors: vec![color],
            keys,
        }
    }

    pub fn kind(&self) -> Option<EffectType> {
        EffectType::from_u8(self.kind)
    }

    fn encoded_len(&self) -> usize {
        1 + 13 + 1 + self.colors.len() * 3 + 1 + self.keys.len() * 2
    }
}

/// Bytes an effect list occupies in a CB report (incl. 4-byte header + 3-byte preamble).
pub fn encoded_len(effects: &[Effect]) -> usize {
    4 + 3 + effects.iter().map(Effect::encoded_len).sum::<usize>()
}

pub fn encode_effects(profile: u8, effects: &[Effect]) -> Result<Report> {
    let needed = encoded_len(effects);
    if needed > REPORT_LEN {
        return Err(Error::TooLarge { needed });
    }
    if effects.len() > 255 {
        return Err(Error::Range("effect count"));
    }
    let mut b = [0u8; REPORT_LEN];
    b[..4].copy_from_slice(&[REPORT_ID, op::EFFECT_SET, 0xC0, 0x03]);
    let mut p = 4;
    let mut put = |v: u8, p: &mut usize| {
        b[*p] = v;
        *p += 1;
    };
    for v in [profile, 1, 1] {
        put(v, &mut p);
    }
    for (i, e) in effects.iter().enumerate() {
        if e.colors.len() > 255 || e.keys.len() > 255 {
            return Err(Error::Range("colors/keys per effect"));
        }
        let hdr = [
            (i + 1) as u8, 0x06, 0x01, e.kind, 0x02, e.speed, 0x03, e.clockwise,
            0x04, e.direction, 0x05, e.color_mode, 0x06, 0x00,
        ];
        for v in hdr {
            put(v, &mut p);
        }
        put(e.colors.len() as u8, &mut p);
        for c in &e.colors {
            for v in [c.0, c.1, c.2] {
                put(v, &mut p);
            }
        }
        put(e.keys.len() as u8, &mut p);
        for k in &e.keys {
            for v in k.to_le_bytes() {
                put(v, &mut p);
            }
        }
    }
    Ok(b)
}

/// Decode a CC (effect get) response. Returns (profile, effects).
pub fn decode_effects(b: &[u8]) -> Result<(u8, Vec<Effect>)> {
    if b.len() < 7 || b[0] != REPORT_ID {
        return Err(Error::BadReport("effect header"));
    }
    let profile = b[4];
    let mut p = 7usize;
    let mut last = 1u8;
    let mut out = Vec::new();
    let take = |p: &mut usize, n: usize| -> Result<&[u8]> {
        let s = b.get(*p..*p + n).ok_or(Error::BadReport("truncated effect"))?;
        *p += n;
        Ok(s)
    };
    while p < b.len() {
        let no = b[p];
        if no < last {
            break;
        }
        last = no;
        p += 1;
        let h = take(&mut p, 13)?;
        let (kind, speed, clockwise, direction, color_mode) = (h[2], h[4], h[6], h[8], h[10]);
        let nc = take(&mut p, 1)?[0] as usize;
        let colors = take(&mut p, nc * 3)?
            .chunks_exact(3)
            .map(|c| Rgb(c[0], c[1], c[2]))
            .collect();
        let nk = take(&mut p, 1)?[0] as usize;
        let keys = take(&mut p, nk * 2)?
            .chunks_exact(2)
            .map(|k| u16::from_le_bytes([k[0], k[1]]))
            .collect();
        out.push(Effect { kind, speed, clockwise, direction, color_mode, colors, keys });
    }
    Ok((profile, out))
}

/// Group a per-key colour map into "Always" effects (one per distinct colour),
/// ordered by first appearance in `order`. Keys missing from `colors` stay dark.
pub fn per_key_effects(order: &[u16], colors: &HashMap<u16, Rgb>) -> Vec<Effect> {
    let mut groups: Vec<(Rgb, Vec<u16>)> = Vec::new();
    for kc in order {
        let Some(c) = colors.get(kc) else { continue };
        match groups.iter_mut().find(|(g, _)| g == c) {
            Some((_, v)) => v.push(*kc),
            None => groups.push((*c, vec![*kc])),
        }
    }
    groups.into_iter().map(|(c, k)| Effect::solid(c, k)).collect()
}

// ---------------------------------------------------------------- key map

/// Physical layout reported by the controller.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct KeyMap {
    pub rows: usize,
    pub cols: usize,
    /// Row-major, 0 = empty cell. A wide key repeats its code in adjacent cells.
    pub grid: Vec<u16>,
    /// Secondary page (logo etc.), 0 = empty.
    pub extra: Vec<u16>,
}

/// Chassis accent LEDs on Gen10: 18 rear-exhaust (grid row 0) + 10 front/side (grid edges).
pub const PERIMETER_REAR: std::ops::RangeInclusive<u16> = 0x03E9..=0x03FA;
pub const PERIMETER_FRONT: std::ops::RangeInclusive<u16> = 0x01F5..=0x01FE;

pub fn is_perimeter(kc: u16) -> bool {
    PERIMETER_REAR.contains(&kc) || PERIMETER_FRONT.contains(&kc)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Zone {
    Keyboard,
    Perimeter,
    Logo,
}

impl KeyMap {
    pub fn at(&self, row: usize, col: usize) -> u16 {
        self.grid[row * self.cols + col]
    }

    /// Every addressable code once, row-major, extras last.
    pub fn unique(&self) -> Vec<u16> {
        let mut seen = std::collections::HashSet::new();
        self.grid
            .iter()
            .chain(self.extra.iter())
            .copied()
            .filter(|&k| k != 0 && seen.insert(k))
            .collect()
    }

    pub fn zone_of(&self, kc: u16) -> Zone {
        if is_perimeter(kc) {
            Zone::Perimeter
        } else if self.extra.contains(&kc) {
            Zone::Logo
        } else {
            Zone::Keyboard
        }
    }

    pub fn zone(&self, z: Zone) -> Vec<u16> {
        self.unique().into_iter().filter(|&k| self.zone_of(k) == z).collect()
    }

    /// Cells covered by each key: (row, first_col, width). For drawing.
    pub fn spans(&self) -> Vec<(u16, usize, usize, usize)> {
        let mut out = Vec::new();
        for r in 0..self.rows {
            let mut c = 0;
            while c < self.cols {
                let k = self.at(r, c);
                let start = c;
                while c < self.cols && self.at(r, c) == k {
                    c += 1;
                }
                if k != 0 {
                    out.push((k, r, start, c - start));
                }
            }
        }
        out
    }
}

// ---------------------------------------------------------------- device

const fn hid_ioc(nr: u64, len: usize) -> u64 {
    // _IOC(_IOC_READ|_IOC_WRITE, 'H', nr, len)
    (3u64 << 30) | ((len as u64) << 16) | ((b'H' as u64) << 8) | nr
}
const HIDIOCSFEATURE: u64 = hid_ioc(0x06, REPORT_LEN);
const HIDIOCGFEATURE: u64 = hid_ioc(0x07, REPORT_LEN);

fn request(opcode: u8, payload: &[u8]) -> Report {
    let mut b = [0u8; REPORT_LEN];
    b[..4].copy_from_slice(&[REPORT_ID, opcode, 0xC0, 0x03]);
    b[4..4 + payload.len()].copy_from_slice(payload);
    b
}

/// Longest Feature report a HID report descriptor declares, in bytes, with the
/// report-ID byte counted when the device uses IDs (Windows'
/// FeatureReportByteLength). Short items only; malformed input → None.
pub fn max_feature_report_len(desc: &[u8]) -> Option<usize> {
    let (mut size, mut count, mut id) = (0u32, 0u32, 0u8);
    let mut stack: Vec<(u32, u32, u8)> = Vec::new();
    let mut bits: std::collections::HashMap<u8, u64> = std::collections::HashMap::new();
    let mut i = 0;
    while i < desc.len() {
        let b = desc[i];
        if b == 0xFE {  // long item: 0xFE, size, tag, data
            i += 3 + *desc.get(i + 1)? as usize;
            continue;
        }
        let n = [0, 1, 2, 4][(b & 3) as usize];
        let data = desc.get(i + 1..i + 1 + n)?;
        let v = data.iter().rev().fold(0u32, |a, &x| (a << 8) | x as u32);
        match b & 0xFC {
            0x74 => size = v,
            0x94 => count = v,
            0x84 => id = v as u8,
            0xA4 => stack.push((size, count, id)),
            0xB4 => (size, count, id) = stack.pop()?,
            0xB0 => *bits.entry(id).or_default() += u64::from(size) * u64::from(count),
            _ => {}
        }
        i += 1 + n;
    }
    bits.iter().map(|(&rid, &b)| (b as usize + 7) / 8 + usize::from(rid != 0)).max()
}

/// A get-feature reply: `n` bytes returned (at most the buffer), at least `need` of them, report id 7.
fn check_reply(b: &[u8], n: usize, need: usize) -> Result<()> {
    if n > b.len() || n < need.max(1) {
        return Err(Error::BadReport("short reply"));
    }
    if b[0] != REPORT_ID {
        return Err(Error::BadReport("reply report id"));
    }
    Ok(())
}

/// Decodes a CC reply and checks that it belongs to the profile that was asked for.
fn effects_for(b: &[u8], profile: u8) -> Result<Vec<Effect>> {
    let (got, fx) = decode_effects(b)?;
    if got != profile {
        return Err(Error::BadReport("effect reply is for another profile"));
    }
    Ok(fx)
}

pub struct Device {
    file: File,
    path: PathBuf,
}

/// Candidate order for [`Device::find`]: interfaces on the USB device that also carries the LampArray
/// go last. On the 16AFR10H that device (C193) has a second 960-byte vendor interface whose answer to
/// D1 is unknown; the Spectrum controller is C197. Without this the pick hinged on hidraw numbering
/// (string order "hidraw10" < "hidraw6"). Product ids outside PRODUCT_MATCHES come after the known
/// families, the LampArray device last. Stable sort: nothing is dropped, other orders are kept.
fn lamparray_last(dirs: &mut [(PathBuf, u16)], lamparray_pid: Option<u16>) {
    dirs.sort_by_key(|&(_, p)| (Some(p) == lamparray_pid, !is_spectrum_product(VENDOR_ID, p)));
}

/// The hidraw interfaces under `root` that may be spoken to, in the order they are tried:
/// vendor id and a REPORT_LEN-byte feature report (sysfs only). Nothing outside this list
/// ever gets an ioctl.
fn candidates_at(root: &Path, lamparray_pid: Option<u16>) -> Vec<PathBuf> {
    let mut dirs: Vec<(PathBuf, u16)> = hidraw_dirs_at(root).into_iter()
        .filter_map(|d| hid_ids(&d).filter(|&(v, _)| is_spectrum_candidate(v, feature_len(&d))).map(|(_, p)| (d, p)))
        .collect();
    lamparray_last(&mut dirs, lamparray_pid);
    dirs.into_iter().map(|(d, _)| d).collect()
}

/// A Spectrum HID interface exists: the vendor id and a REPORT_LEN-byte feature
/// report in its descriptor (sysfs only: nothing is opened, no ioctl is sent).
pub fn present() -> bool {
    hidraw_dirs().iter().any(|d| hid_ids(d).is_some_and(|(v, _)| is_spectrum_candidate(v, feature_len(d))))
}

impl Device {
    pub fn open(path: impl AsRef<Path>) -> Result<Self> {
        let path = path.as_ref().to_path_buf();
        let file = OpenOptions::new().read(true).write(true).open(&path)?;
        // Every exchange is set-feature followed by get-feature: two processes talking to the keyboard at
        // once (GUI helper, centurion-gamemode, a scene switch) would read each other's replies. Held until the
        // device is dropped; all users are short-lived.
        loop {
            if unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX) } == 0 { break; }
            if io::Error::last_os_error().kind() != io::ErrorKind::Interrupted { break; }  // no lock support: as before
        }
        Ok(Device { file, path })
    }

    /// Scan /sys/class/hidraw for a Spectrum controller and pick the interface that answers D1.
    pub fn find() -> Result<Self> {
        let mut last_err = None;
        if !Path::new("/sys/class/hidraw").is_dir() { return Err(Error::NotFound); }
        // Same guard as LenovoLegionToolkit: only an interface whose HID
        // descriptor declares a REPORT_LEN-byte feature report is spoken
        // to. Other interfaces of the controller never get a single ioctl.
        for dir in candidates_at(Path::new("/sys/class/hidraw"), lamparray::product()) {
            let node = Path::new("/dev").join(dir.file_name().unwrap());
            match Device::open(&node).and_then(|d| d.is_compatible().map(|ok| (d, ok))) {
                Ok((d, true)) => return Ok(d),
                Ok(_) => {}
                Err(e) => last_err = Some(e),
            }
        }
        Err(last_err.unwrap_or(Error::NotFound))
    }

    pub fn path(&self) -> &Path {
        &self.path
    }

    pub fn set_feature(&self, buf: &Report) -> Result<()> {
        let r = unsafe { libc::ioctl(self.file.as_raw_fd(), HIDIOCSFEATURE as _, buf.as_ptr()) };
        if r < 0 {
            return Err(io::Error::last_os_error().into());
        }
        Ok(())
    }

    pub fn get_feature(&self) -> Result<Report> {
        self.get_feature_len().map(|(buf, _)| buf)
    }

    /// The reply and the byte count the kernel returned for it.
    fn get_feature_len(&self) -> Result<(Report, usize)> {
        let mut buf = [0u8; REPORT_LEN];
        buf[0] = REPORT_ID;
        let r = unsafe { libc::ioctl(self.file.as_raw_fd(), HIDIOCGFEATURE as _, buf.as_mut_ptr()) };
        if r < 0 {
            return Err(io::Error::last_os_error().into());
        }
        Ok((buf, r as usize))
    }

    /// Set-feature, get-feature, and a reply that holds at least `need` bytes: the buffer is
    /// zero-filled, so a short reply would otherwise read as zeros (compatible, brightness 0…).
    fn xfer(&self, opcode: u8, payload: &[u8], need: usize) -> Result<(Report, usize)> {
        self.set_feature(&request(opcode, payload))?;
        let (b, n) = self.get_feature_len()?;
        check_reply(&b, n, need)?;
        Ok((b, n))
    }

    pub fn is_compatible(&self) -> Result<bool> {
        Ok(self.xfer(op::COMPAT, &[], 5)?.0[4] == 0)
    }

    pub fn brightness(&self) -> Result<u8> {
        Ok(self.xfer(op::BRIGHT_GET, &[], 5)?.0[4])
    }

    pub fn set_brightness(&self, v: u8) -> Result<()> {
        if v > MAX_BRIGHTNESS {
            return Err(Error::Range("brightness 0-9"));
        }
        self.set_feature(&request(op::BRIGHT_SET, &[v]))
    }

    pub fn profile(&self) -> Result<u8> {
        Ok(self.xfer(op::PROFILE_GET, &[], 5)?.0[4])
    }

    pub fn set_profile(&self, p: u8) -> Result<()> {
        if p > MAX_PROFILE {
            return Err(Error::Range("profile 0-6"));
        }
        self.set_feature(&request(op::PROFILE_SET, &[p]))?;
        std::thread::sleep(std::time::Duration::from_millis(100));
        Ok(())
    }

    /// Factory-reset one profile's effect list.
    pub fn reset_profile(&self, p: u8) -> Result<()> {
        if p > MAX_PROFILE {
            return Err(Error::Range("profile 0-6"));
        }
        self.set_feature(&request(op::PROFILE_DEFAULT, &[p]))
    }

    pub fn logo(&self) -> Result<bool> {
        Ok(self.xfer(op::LOGO_GET, &[], 5)?.0[4] == 1)
    }

    pub fn set_logo(&self, on: bool) -> Result<()> {
        self.set_feature(&request(op::LOGO_SET, &[on as u8]))
    }

    pub fn keymap(&self) -> Result<KeyMap> {
        let (r, _) = self.xfer(op::KEY_COUNT, &[7], 7)?;
        let (rows, cols) = (r[5] as usize, r[6] as usize);
        if rows == 0 || cols == 0 || 6 + cols * 3 > REPORT_LEN {
            return Err(Error::BadReport("key count"));
        }
        // Items are packed (Pack=1): u8 index, u16le keycode; array starts at byte 6.
        // The controller may return only the items a page holds (the extras page is short), so
        // only the 6-byte header is required: the missing tail is keycode 0, "no key".
        let page = |param: u8, idx: u8| -> Result<Vec<u16>> {
            let (r, _) = self.xfer(op::KEY_PAGE, &[param, idx], 6)?;
            Ok((0..cols)
                .map(|x| u16::from_le_bytes([r[6 + x * 3 + 1], r[6 + x * 3 + 2]]))
                .collect())
        };
        let mut grid = Vec::with_capacity(rows * cols);
        for y in 0..rows {
            grid.extend(page(7, y as u8)?);
        }
        let extra = page(8, 0)?;
        Ok(KeyMap { rows, cols, grid, extra })
    }

    /// Raw CC response for a profile (use for backup).
    pub fn read_effects_raw(&self, profile: u8) -> Result<Report> {
        Ok(self.xfer(op::EFFECT_GET, &[profile], 7)?.0)
    }

    /// Only the bytes the controller returned are decoded, and they must describe `profile`.
    pub fn read_effects(&self, profile: u8) -> Result<Vec<Effect>> {
        let (b, n) = self.xfer(op::EFFECT_GET, &[profile], 7)?;
        effects_for(&b[..n], profile)
    }

    pub fn write_effects(&self, profile: u8, effects: &[Effect]) -> Result<()> {
        if profile > MAX_PROFILE {
            return Err(Error::Range("profile 0-6"));
        }
        self.set_feature(&encode_effects(profile, effects)?)
    }

    /// Write back a CC dump produced by `read_effects_raw`.
    pub fn restore_effects_raw(&self, dump: &[u8]) -> Result<()> {
        if dump.len() != REPORT_LEN || dump[0] != REPORT_ID || dump[1] != op::EFFECT_GET {
            return Err(Error::BadReport("not a CC dump"));
        }
        let mut b = [0u8; REPORT_LEN];
        b.copy_from_slice(dump);
        b[1] = op::EFFECT_SET;
        self.set_feature(&b)
    }
}

// ---------------------------------------------------------------- tests

#[cfg(test)]
mod tests {
    #[test]
    fn feature_len_from_descriptor() {
        // Report ID 7, 8-bit × 959 feature → 960 bytes with the ID.
        let d = [0x06, 0x89, 0xFF, 0x09, 0x07, 0xA1, 0x01, 0x85, 0x07, 0x75, 0x08, 0x96, 0xBF, 0x03, 0x09, 0x01,
                 0xB1, 0x02, 0xC0];
        assert_eq!(super::max_feature_report_len(&d), Some(super::REPORT_LEN));
        // An input-only interface declares no feature report.
        assert_eq!(super::max_feature_report_len(&[0x85, 0x01, 0x75, 0x08, 0x95, 0x40, 0x81, 0x02]), None);
        assert_eq!(super::max_feature_report_len(&[0x95]), None);  // truncated
    }

    use super::*;

    /// Grid as reported by a Legion Pro 7 16AFR10H.
    fn pro7_gen10() -> KeyMap {
        const G: [[u16; 22]; 9] = [
            [0,0,0x3e9,0x3f3,0x3ea,0x3f4,0x3eb,0x3f5,0x3ec,0x3f6,0x3ed,0x3ee,0x3ef,0x3f7,0x3f0,0x3f8,0x3f1,0x3f9,0x3f2,0x3fa,0,0],
            [0,1,2,3,4,5,6,7,8,9,0xa,0xb,0xc,0xd,0xe,0xf,0x10,0x11,0x12,0x13,0x14,0],
            [0,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0,0x1d,0x1e,0x1f,0x20,0x21,0x22,0x38,0x38,0x26,0x27,0x28,0x29,0],
            [0,0x40,0x42,0,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x4b,0,0x4c,0x4d,0x77,0x4f,0x50,0x51,0x68,0],
            [0,0x55,0x55,0x6d,0x6e,0x58,0x59,0x5a,0x71,0,0x72,0x5b,0x5c,0x5d,0x5f,0xa8,0x77,0x79,0x7b,0x7c,0x68,0],
            [0x1f5,0x6a,0x4e,0x82,0x83,0,0x6f,0x70,0x87,0x88,0x73,0x74,0x75,0,0x76,0x8d,0x8d,0x8e,0x90,0x92,0xa7,0x1fe],
            [0x1f5,0x7f,0x80,0x96,0x97,0x98,0x98,0x98,0x98,0x98,0x98,0x9a,0x9b,0,0,0x9d,0,0xa3,0xa3,0xa5,0xa7,0x1fe],
            [0x1f6,0,0,0,0,0,0,0,0,0,0,0,0,0,0x9c,0x9f,0,0xa1,0,0,0,0x1fd],
            [0x1f6,0x1f7,0x1f7,0x1f7,0x1f7,0x1f8,0x1f8,0x1f8,0x1f9,0x1f9,0x1f9,0x1fa,0x1fa,0x1fa,0x1fb,0x1fb,0x1fb,0x1fc,0x1fc,0x1fc,0x1fc,0x1fd],
        ];
        let mut extra = vec![0u16; 22];
        extra[0] = 0x5dd;
        KeyMap { rows: 9, cols: 22, grid: G.iter().flatten().copied().collect(), extra }
    }

    #[test]
    fn keymap_counts() {
        let m = pro7_gen10();
        assert_eq!(m.unique().len(), 131);
        assert_eq!(m.zone(Zone::Perimeter).len(), 28);
        assert_eq!(m.zone(Zone::Keyboard).len(), 102);
        assert_eq!(m.zone(Zone::Logo), vec![0x5dd]);
        let space = m.spans().into_iter().find(|s| s.0 == 0x98).unwrap();
        assert_eq!((space.1, space.2, space.3), (6, 5, 6));
    }

    #[test]
    fn roundtrip() {
        let fx = vec![
            Effect::solid(Rgb(255, 0, 64), vec![1, 2, 0x3e9]),
            Effect { kind: 2, speed: 2, clockwise: 0, direction: 3, color_mode: 0, colors: vec![], keys: vec![0x1f5] },
        ];
        let mut b = encode_effects(6, &fx).unwrap();
        b[1] = op::EFFECT_GET;
        assert_eq!(decode_effects(&b).unwrap(), (6, fx));
    }

    #[test]
    fn short_or_foreign_replies_are_refused() {
        let mut b = [0u8; REPORT_LEN];
        b[0] = REPORT_ID;
        assert!(check_reply(&b, REPORT_LEN, 5).is_ok());
        assert!(check_reply(&b, 5, 5).is_ok());
        // Four bytes back: byte 4 is still the buffer's zero, which would read as "compatible".
        assert!(matches!(check_reply(&b, 4, 5), Err(Error::BadReport("short reply"))));
        assert!(check_reply(&b, 0, 0).is_err());
        assert!(check_reply(&b, REPORT_LEN + 1, 5).is_err());
        b[0] = 3;
        assert!(matches!(check_reply(&b, REPORT_LEN, 5), Err(Error::BadReport("reply report id"))));
    }

    #[test]
    fn effect_reply_must_match_profile_and_length() {
        let fx = vec![Effect::solid(Rgb(1, 2, 3), vec![1, 2, 3])];
        let mut b = encode_effects(4, &fx).unwrap();
        b[1] = op::EFFECT_GET;
        assert_eq!(effects_for(&b, 4).unwrap(), fx);
        assert!(matches!(effects_for(&b, 5), Err(Error::BadReport(_))));
        // A reply cut inside the key list is truncated, not padded with keycode 0.
        let used = encoded_len(&fx);
        assert!(effects_for(&b[..used - 1], 4).is_err());
        assert_eq!(effects_for(&b[..used], 4).unwrap(), fx);
    }

    #[test]
    fn per_key_capacity() {
        let m = pro7_gen10();
        let order = m.unique();
        // 36 distinct colours over all 131 codes must fit, 40 must not.
        let mk = |n: usize| -> HashMap<u16, Rgb> {
            order.iter().enumerate().map(|(i, &k)| (k, Rgb((i % n) as u8, 0, 0))).collect()
        };
        assert!(encode_effects(1, &per_key_effects(&order, &mk(36))).is_ok());
        assert!(matches!(encode_effects(1, &per_key_effects(&order, &mk(40))), Err(Error::TooLarge { .. })));
    }

    #[test]
    fn hex_colour_is_six_hex_digits() {
        assert_eq!(Rgb::parse_hex("ff0040"), Some(Rgb(255, 0, 64)));
        assert_eq!(Rgb::parse_hex("#ff0040"), Some(Rgb(255, 0, 64)));
        assert_eq!(Rgb::parse_hex("+12345"), None, "from_str_radix takes a sign");
        assert_eq!(Rgb::parse_hex("##ff0040"), None);
        assert_eq!(Rgb::parse_hex("ff00 4"), None);
    }

    #[test]
    fn ioctl_numbers() {
        assert_eq!(HIDIOCSFEATURE, 0xC3C0_4806);
        assert_eq!(HIDIOCGFEATURE, 0xC3C0_4807);
    }

    #[test]
    fn lamparray_device_tried_last() {
        use std::path::PathBuf;
        let names = |d: &[(PathBuf, u16)]| d.iter().map(|(p, _)| p.to_str().unwrap().to_owned()).collect::<Vec<_>>();
        // 16AFR10H today (hidraw10 = C197 sorts first) and after a renumbering (C193 first): C197 first both times.
        for order in [[("hidraw10", 0xC197), ("hidraw6", 0xC193)], [("hidraw5", 0xC193), ("hidraw9", 0xC197)]] {
            let mut d: Vec<(PathBuf, u16)> = order.iter().map(|&(n, p)| (n.into(), p)).collect();
            super::lamparray_last(&mut d, Some(0xC193));
            assert_eq!(d[0].1, 0xC197, "{:?}", names(&d));
            assert_eq!(d.len(), 2, "nothing dropped");
        }
        // No LampArray: order untouched.
        let mut d: Vec<(PathBuf, u16)> = vec![("hidraw6".into(), 0xC193), ("hidraw7".into(), 0xC197)];
        super::lamparray_last(&mut d, None);
        assert_eq!(names(&d), ["hidraw6", "hidraw7"]);
    }

    #[test]
    fn candidate_selection_faults() {
        // Fault simulation on a fake /sys/class/hidraw: only the interfaces in the result may ever get
        // an ioctl, so every malformed, foreign or 4-zone entry must stay out of it.
        const SPECTRUM: &[u8] = &[0x06, 0x89, 0xFF, 0x09, 0x07, 0xA1, 0x01, 0x85, 0x07, 0x75, 0x08, 0x96, 0xBF, 0x03,
                                  0x09, 0x01, 0xB1, 0x02, 0xC0];
        const ZONE4: &[u8] = &[0x06, 0x89, 0xFF, 0x09, 0xCC, 0xA1, 0x01, 0x85, 0xCC, 0x75, 0x08, 0x95, 0x20, 0x09, 0x01,
                               0xB1, 0x02, 0xC0];
        let root = std::env::temp_dir().join(format!("centurion-hidraw-{}", std::process::id()));
        let _ = fs::remove_dir_all(&root);
        let node = |name: &str, uevent: Option<&str>, desc: Option<&[u8]>| {
            let dev = root.join(name).join("device");
            fs::create_dir_all(&dev).unwrap();
            if let Some(u) = uevent { fs::write(dev.join("uevent"), format!("DRIVER=hid-generic\n{u}\n")).unwrap(); }
            if let Some(d) = desc { fs::write(dev.join("report_descriptor"), d).unwrap(); }
        };
        node("hidraw0", Some("HID_ID=0003:0000048D:0000C2A1"), Some(SPECTRUM));  // unknown family (newer model)
        node("hidraw1", Some("HID_ID=0003:0000048D:0000C193"), Some(SPECTRUM));  // LampArray device
        node("hidraw2", Some("HID_ID=0003:0000048D:0000C965"), Some(ZONE4));     // 4-zone keyboard
        node("hidraw3", Some("HID_ID=0003:00001234:0000C197"), Some(SPECTRUM));  // foreign vendor
        node("hidraw4", Some("HID_ID=garbage"), Some(SPECTRUM));                 // malformed uevent
        node("hidraw5", Some("HID_ID=0003:0000048D:0000C197"), None);            // no descriptor
        node("hidraw6", Some("HID_ID=0003:0000048D:0000C197"), Some(&[0x96, 0xBF]));  // truncated descriptor
        node("hidraw7", Some("HID_ID=0003:1000048D:0000C197"), Some(SPECTRUM));  // id past 16 bits
        node("hidraw8", None, Some(SPECTRUM));                                   // no uevent
        node("hidraw9", Some("HID_ID=0003:0000048D:0000C197"), Some(SPECTRUM));  // the known Gen10 controller
        let got: Vec<String> = candidates_at(&root, Some(0xC193)).iter()
            .map(|d| d.file_name().unwrap().to_string_lossy().into_owned()).collect();
        let _ = fs::remove_dir_all(&root);
        assert_eq!(got, ["hidraw9", "hidraw0", "hidraw1"]);
        assert!(candidates_at(Path::new("/nonexistent/hidraw"), None).is_empty());
    }

    #[test]
    fn unknown_product_family() {
        // LLT 2.34 rule: any product id of the vendor, but only with the 960-byte feature report;
        // the 4-zone keyboard's 33-byte report never qualifies.
        assert!(crate::is_spectrum_candidate(0x048D, Some(crate::REPORT_LEN)));
        assert!(crate::is_spectrum_candidate(0x048D, Some(crate::REPORT_LEN)) && !crate::is_spectrum_product(0x048D, 0xC2A1));
        assert!(!crate::is_spectrum_candidate(0x048D, Some(crate::zone4::REPORT_LEN)));
        assert!(!crate::is_spectrum_candidate(0x048D, None));
        assert!(!crate::is_spectrum_candidate(0x1234, Some(crate::REPORT_LEN)));
        // Known families first, an unknown family next, the LampArray device last; nothing dropped.
        let mut d: Vec<(PathBuf, u16)> = vec![("hidraw3".into(), 0xC2A1), ("hidraw4".into(), 0xC193), ("hidraw5".into(), 0xC197)];
        super::lamparray_last(&mut d, Some(0xC193));
        assert_eq!(d.iter().map(|x| x.1).collect::<Vec<_>>(), [0xC197, 0xC2A1, 0xC193]);
    }
}

// ---------------------------------------------------------------- 4-zone RGB

/// Four-zone RGB keyboard of the Legion 5 / 5 Pro / LOQ / IdeaPad Gaming lines
/// (ITE 048D:C9xx whose HID descriptor declares a 33-byte feature report).
///
/// One write-only feature report sets everything; the controller has no
/// "get state":
///
/// ```text
///   0     1     2       3      4           5..16        17  18        19        20..32
///   0xCC  0x16  effect  speed  brightness  4 x (R,G,B)  0   wave LTR  wave RTL  0
/// ```
/// effect 1 static, 3 breath, 4 wave, 6 smooth; speed 1 (slowest) .. 4, 0 for
/// static; brightness 1 low, 2 high; all-zero payload = lights off. Layout as
/// in LenovoLegionToolkit's LENOVO_RGB_KEYBOARD_STATE.
pub mod zone4 {
    use super::{feature_len, hid_ids, hidraw_dirs, Error, Result, Rgb, VENDOR_ID};
    use std::fs::OpenOptions;
    use std::os::fd::AsRawFd;
    use std::path::{Path, PathBuf};

    pub const REPORT_LEN: usize = 33;
    pub const PRODUCT_MASK: u16 = 0xFF00;
    pub const PRODUCT_MATCH: u16 = 0xC900;
    pub const ZONES: usize = 4;

    #[repr(u8)]
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    pub enum Effect { Off = 0, Static = 1, Breath = 3, Wave = 4, Smooth = 6 }

    impl Effect {
        pub fn parse(s: &str) -> Option<Effect> {
            Some(match s { "off" => Effect::Off, "static" => Effect::Static, "breath" => Effect::Breath,
                           "wave" => Effect::Wave, "smooth" => Effect::Smooth, _ => return None })
        }
        /// Static and breath take per-zone colours; wave and smooth cycle the firmware's own.
        pub fn has_colors(self) -> bool { matches!(self, Effect::Static | Effect::Breath) }
        pub fn has_speed(self) -> bool { matches!(self, Effect::Breath | Effect::Wave | Effect::Smooth) }
    }

    #[derive(Debug, Clone, PartialEq, Eq)]
    pub struct State {
        pub effect: Effect,
        pub speed: u8,          // 1..=4, used by animated effects
        pub brightness: u8,     // 1 low, 2 high
        pub zones: [Rgb; ZONES],
        pub right_to_left: bool, // wave direction
    }

    pub fn encode(s: &State) -> Result<[u8; REPORT_LEN]> {
        let mut b = [0u8; REPORT_LEN];
        b[0] = 0xCC;
        b[1] = 0x16;
        if s.effect == Effect::Off { return Ok(b); }
        if !(1..=2).contains(&s.brightness) { return Err(Error::Range("brightness 1-2")); }
        b[2] = s.effect as u8;
        if s.effect.has_speed() {
            if !(1..=4).contains(&s.speed) { return Err(Error::Range("speed 1-4")); }
            b[3] = s.speed;
        }
        b[4] = s.brightness;
        for (i, z) in s.zones.iter().enumerate() {
            let c = if s.effect.has_colors() { *z } else { Rgb(0xFF, 0xFF, 0xFF) };
            b[5 + 3 * i..8 + 3 * i].copy_from_slice(&[c.0, c.1, c.2]);
        }
        if s.effect == Effect::Wave {
            b[18] = !s.right_to_left as u8;
            b[19] = s.right_to_left as u8;
        }
        Ok(b)
    }

    /// The keyboard's hidraw node: matching ids and exactly a 33-byte feature
    /// report in the descriptor (sysfs only, nothing is opened).
    pub fn find() -> Option<PathBuf> {
        hidraw_dirs().into_iter().find(|d| {
            hid_ids(d).is_some_and(|(v, p)| v == VENDOR_ID && p & PRODUCT_MASK == PRODUCT_MATCH) && feature_len(d) == Some(REPORT_LEN)
        }).map(|d| Path::new("/dev").join(d.file_name().unwrap()))
    }

    pub fn present() -> bool { find().is_some() }

    pub fn apply(s: &State) -> Result<PathBuf> {
        let buf = encode(s)?;
        let node = find().ok_or(Error::NotFound)?;
        let f = OpenOptions::new().read(true).write(true).open(&node)?;
        // HIDIOCSFEATURE(33): _IOC(READ|WRITE, 'H', 0x06, len)
        let req: u64 = (3u64 << 30) | ((REPORT_LEN as u64) << 16) | ((b'H' as u64) << 8) | 0x06;
        if unsafe { libc::ioctl(f.as_raw_fd(), req as _, buf.as_ptr()) } < 0 {
            return Err(std::io::Error::last_os_error().into());
        }
        Ok(node)
    }
}

#[cfg(test)]
mod zone4_tests {
    use super::zone4::*;
    use super::Rgb;

    fn state(effect: Effect) -> State {
        State { effect, speed: 3, brightness: 2, zones: [Rgb(1, 2, 3), Rgb(4, 5, 6), Rgb(7, 8, 9), Rgb(10, 11, 12)], right_to_left: false }
    }

    #[test]
    fn report_layout() {
        let b = encode(&state(Effect::Static)).unwrap();
        assert_eq!(b.len(), 33);
        assert_eq!(&b[..5], &[0xCC, 0x16, 1, 0, 2], "static carries no speed");
        assert_eq!(&b[5..17], &[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12]);
        assert!(b[17..].iter().all(|&x| x == 0));

        let b = encode(&state(Effect::Breath)).unwrap();
        assert_eq!(&b[2..5], &[3, 3, 2]);
        assert_eq!(&b[5..8], &[1, 2, 3]);

        let b = encode(&state(Effect::Wave)).unwrap();
        assert_eq!((b[2], b[18], b[19]), (4, 1, 0), "left-to-right");
        assert!(b[5..17].iter().all(|&x| x == 0xFF), "animated effects use the firmware's colours");
        let mut s = state(Effect::Wave);
        s.right_to_left = true;
        let b = encode(&s).unwrap();
        assert_eq!((b[18], b[19]), (0, 1));

        assert_eq!(encode(&state(Effect::Smooth)).unwrap()[2], 6);
        let off = encode(&state(Effect::Off)).unwrap();
        assert_eq!(&off[..2], &[0xCC, 0x16]);
        assert!(off[2..].iter().all(|&x| x == 0));
    }

    #[test]
    fn ranges() {
        let mut s = state(Effect::Breath);
        s.speed = 5;
        assert!(encode(&s).is_err());
        s.speed = 0;
        assert!(encode(&s).is_err());
        let mut s = state(Effect::Static);
        s.brightness = 3;
        assert!(encode(&s).is_err());
        s.brightness = 0;
        assert!(encode(&s).is_err());
        s.speed = 99;  // ignored by static
        s.brightness = 1;
        assert!(encode(&s).is_ok());
    }

    #[test]
    fn descriptor_guard() {
        // Report ID 0xCC, 8-bit x 32 feature -> 33 bytes with the ID.
        let d = [0x06, 0x89, 0xFF, 0x09, 0xCC, 0xA1, 0x01, 0x85, 0xCC, 0x75, 0x08, 0x95, 0x20, 0x09, 0x01, 0xB1, 0x02, 0xC0];
        assert_eq!(super::max_feature_report_len(&d), Some(REPORT_LEN));
        assert!(super::is_spectrum_product(0x048D, 0xC197) && super::is_spectrum_product(0x048D, 0xC968) && super::is_spectrum_product(0x048D, 0xC612));
        assert!(!super::is_spectrum_product(0x048D, 0xC000) && !super::is_spectrum_product(0x1234, 0xC197));
    }
}
