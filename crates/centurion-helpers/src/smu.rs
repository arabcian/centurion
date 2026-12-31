//! Native SMU mailbox access for the Curve Optimizer (replaces the `ryzenadj` subprocess).
//!
//! Every constant below was taken from the ZenTune/zenmaster extraction (smu_mailboxes.csv,
//! smu_opcodes.csv) **and** cross-checked against RyzenAdj upstream (lib/nb_smu_ops.c, lib/api.c,
//! lib/cpuid.c). A value is used only where both sources agree:
//!
//!  * mailbox addresses: all 9 families agree (MP1 for APUs, PSMU/RSMU for Dragon/Fire Range);
//!  * opcodes: set-coall / set-coper agree for every family below. Not used because upstream does
//!    not confirm them: the CSV's extra RSMU CO opcodes for FP6/FT6 (0xB1, 0x52, 0x5D, 0x53), the
//!    AM5_V1 MP1 CO opcodes (0x35/0x36). The separate readback table follows ZenSMU.
//!  * family detection: RyzenAdj's CPUID family/model table with ZenSMU's Fire Range model IDs;
//!  * arg0 encoding: set-coper is bit-identical to `ryzenadj --set-coper`; set-coall matches
//!    ZenStates-Core/ZenSMU (16-bit value, upper bits zero), see `enc_*`.
//!
//! Zen 2 parts (Renoir/Lucienne/Mendocino/VanGogh) are deliberately absent: no per-core CO in
//! their firmware (the GUI already hides the tab below family 0x19).
//!
//! Transport (chosen in `Smu::open`, first that passes the self-test wins):
//!  1. ryzen_smu's own mailbox (atomic transaction ioctl, or `smu_args` + `rsmu_cmd`/`mp1_smu_cmd`). The driver runs the whole
//!     transaction in the kernel under its `amd_smu_mutex`, the same lock its PM-table refresh takes,
//!     so a CO message can never interleave with a TransferTableToDram on the RSMU mailbox. It works
//!     with kernel lockdown (Secure Boot): the PCI config writes happen inside the signed module.
//!     Used only when the driver's codename for this CPU maps to the same mailbox as our `Spec`.
//!  2. PCI config space of 00:00.0 (index/data 0xC4/0xC8, the pair ryzen_smu uses for every codename), when ryzen_smu is absent and the kernel is
//!     not locked down. The driver's raw SMN window remains available for SPD access.
//!
//! Every path takes /run/lock/access_pci.lock (zenmaster/ZenTune use the same file).
//!
//! Safety rules: opcode and mailbox come only from `Spec` (no caller-supplied opcode), the SMU
//! answer is polled for at most one second (upstream loops forever), the self-test of RyzenAdj
//! (`smu_service_test`) must pass before the first CO write, and every bus transaction runs under
//! an exclusive flock with a bounded wait. On the raw path the mailbox protocol follows ryzen_smu's
//! `smu_send_command`: nothing is written until the response register is non-zero (the previous
//! command has finished), a failed write gives the idle response back so the mailbox is not left
//! looking busy, and an all-ones read is a bus failure, never an answer. Raw SMN writes are
//! limited to the SMU mailbox registers (`smu_write_address` treats 0x3B10000..0x3B11000 as such).

use std::fs::{File, OpenOptions};
use std::io;
use std::os::unix::fs::{FileExt, MetadataExt, OpenOptionsExt};
use std::os::unix::io::AsRawFd;
use std::time::{Duration, Instant};

mod readback;
pub mod advanced;
pub use readback::{read_curve, read_curve_supported, CoreOffset, CurveOffsets};

const SMU_TIMEOUT: Duration = Duration::from_secs(1);
const LOCK_TIMEOUT: Duration = Duration::from_secs(5);
const KMOD_DIR: &str = "/sys/kernel/ryzen_smu_drv";
const LOCKDOWN: &str = "/sys/kernel/security/lockdown";
const PCI_CFG: &str = "/sys/bus/pci/devices/0000:00:00.0/config";
const PCI_LOCKS: [&str; 2] = ["/run/lock/access_pci.lock", "/run/centurion/access_pci.lock"];
const NB_INDEX: u64 = 0xC4; // ryzen_smu SMU_PCI_ADDR_REG
const NB_DATA: u64 = 0xC8;  // ryzen_smu SMU_PCI_DATA_REG
/// A dead or unreachable device answers SMN reads with all ones (ryzen_smu SMU_PCI_ALL_ONES).
const ALL_ONES: u32 = 0xFFFF_FFFF;
/// ryzen_smu SMU_C2PMSG_START/END: the SMU mailbox registers, the only SMN range written here.
const C2PMSG: std::ops::Range<u32> = 0x03B1_0000..0x03B1_1000;
const RSP_OK: u32 = 0x01;
const TEST_MSG: u32 = 0x01;
const TEST_ARG: u32 = 0x47;

// ── families, mailboxes, opcodes ─────────────────────────────────────────────

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Family { Cezanne, Rembrandt, Phoenix, HawkPoint, DragonRange, KrackanPoint, StrixPoint, StrixHalo, FireRange }

/// RyzenAdj lib/cpuid.c (decimal family/model as /proc/cpuinfo prints them), CO-capable parts only.
pub fn detect(family: u32, model: u32) -> Option<Family> {
    use Family::*;
    Some(match (family, model) {
        (0x19, 80) => Cezanne,
        (0x19, 64) | (0x19, 68) => Rembrandt,
        (0x19, 97) => DragonRange,
        (0x19, 116) | (0x19, 120) => Phoenix,
        // 0x7C (124): Hawk Point variant, as in ryzen_smu smu.c and ZenSMU hw/identity.rs.
        (0x19, 117) | (0x19, 124) => HawkPoint,
        (0x1A, 32) | (0x1A, 36) => StrixPoint,
        (0x1A, 68) | (0x1A, 71) => FireRange,
        (0x1A, 96) => KrackanPoint,
        (0x1A, 112) => StrixHalo,
        _ => return None,
    })
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Mbox { pub msg: u32, pub rsp: u32, pub arg: u32 }

const MP1_CEZANNE: Mbox = Mbox { msg: 0x3B10528, rsp: 0x3B10564, arg: 0x3B10998 };
const MP1_REMBRANDT: Mbox = Mbox { msg: 0x3B10528, rsp: 0x3B10578, arg: 0x3B10998 }; // Rembrandt, Phoenix, Hawk Point
const MP1_STRIX: Mbox = Mbox { msg: 0x3B10928, rsp: 0x3B10978, arg: 0x3B10998 };     // Krackan, Strix Point, Strix Halo
const PSMU_RANGE: Mbox = Mbox { msg: 0x3B10524, rsp: 0x3B10570, arg: 0x3B10A40 };    // Dragon / Fire Range (RSMU)

#[derive(Debug)]
pub struct Spec {
    pub family: Family,
    pub name: &'static str,
    pub mailbox: &'static str,
    mbox: Mbox,
    op_all: u32,
    op_per: u32,
    /// Per-core slot layout is known (single L3 up to 8 cores, or 2 CCDs x 8 like Fire Range).
    /// Strix Point / Krackan mix Zen5 and Zen5c cores; no source defines their slot order.
    pub per_core: bool,
    pub max_ccd: i64,
    pub co_min: i64,
    pub co_max: i64,
}

pub const CO_EXTREME_THRESHOLD: i64 = -35;
const CO_MAX: i64 = 20;
static SPECS: [Spec; 9] = [
    Spec { family: Family::Cezanne,      name: "Cezanne/Barcelo", mailbox: "MP1",  mbox: MP1_CEZANNE,   op_all: 0x55, op_per: 0x54, per_core: true,  max_ccd: 1, co_min: -30, co_max: CO_MAX },
    Spec { family: Family::Rembrandt,    name: "Rembrandt",       mailbox: "MP1",  mbox: MP1_REMBRANDT, op_all: 0x4C, op_per: 0x4B, per_core: true,  max_ccd: 1, co_min: -30, co_max: CO_MAX },
    Spec { family: Family::Phoenix,      name: "Phoenix",         mailbox: "MP1",  mbox: MP1_REMBRANDT, op_all: 0x4C, op_per: 0x4B, per_core: true,  max_ccd: 1, co_min: -50, co_max: CO_MAX },
    Spec { family: Family::HawkPoint,    name: "Hawk Point",      mailbox: "MP1",  mbox: MP1_REMBRANDT, op_all: 0x4C, op_per: 0x4B, per_core: true,  max_ccd: 1, co_min: -50, co_max: CO_MAX },
    Spec { family: Family::DragonRange,  name: "Dragon Range",    mailbox: "RSMU", mbox: PSMU_RANGE,    op_all: 0x07, op_per: 0x06, per_core: true,  max_ccd: 2, co_min: -50, co_max: CO_MAX },
    Spec { family: Family::KrackanPoint, name: "Krackan Point",   mailbox: "MP1",  mbox: MP1_STRIX,     op_all: 0x4C, op_per: 0x4B, per_core: false, max_ccd: 1, co_min: -50, co_max: CO_MAX },
    Spec { family: Family::StrixPoint,   name: "Strix Point",     mailbox: "MP1",  mbox: MP1_STRIX,     op_all: 0x4C, op_per: 0x4B, per_core: false, max_ccd: 1, co_min: -50, co_max: CO_MAX },
    // Per-core off: sources disagree on the CCD1 argument (ZenStates-Core ccd<<28,
    // ZenSMU linear APU index<<20), so a per-core write could reach the wrong core.
    Spec { family: Family::StrixHalo,    name: "Strix Halo",      mailbox: "MP1",  mbox: MP1_STRIX,     op_all: 0x4C, op_per: 0x4B, per_core: false, max_ccd: 2, co_min: -50, co_max: CO_MAX },
    Spec { family: Family::FireRange,    name: "Fire Range",      mailbox: "RSMU", mbox: PSMU_RANGE,    op_all: 0x07, op_per: 0x06, per_core: true,  max_ccd: 2, co_min: -50, co_max: CO_MAX },
];

pub fn spec_for(f: Family) -> &'static Spec {
    SPECS.iter().find(|s| s.family == f).expect("every Family has a Spec")
}

/// ryzen_smu `enum smu_processor_codename` (smu.h, 0.1.7) value its `codename` file prints for
/// this CPU, i.e. what smu_resolve_cpu_class() picks from the same CPUID. Fire Range (1Ah/44h) is
/// "GraniteRidge" and Dragon Range (19h/61h) "Raphael" there; Krackan (1Ah/60h) is "StrixPoint".
/// The driver's mailbox for each of these equals our `Spec::mbox` (see test `driver_mailboxes_match`).
fn driver_codename(f: Family) -> u32 {
    use Family::*;
    match f {
        Rembrandt => 11, Cezanne => 14, DragonRange => 20, Phoenix => 21,
        StrixPoint | KrackanPoint => 22, FireRange => 23, HawkPoint => 24, StrixHalo => 26,
    }
}

impl Spec {
    pub fn check_coall(&self, v: i64) -> Result<(), String> {
        if (self.co_min..=self.co_max).contains(&v) { Ok(()) }
        else { Err(format!("all-core offset {v} out of range for {} (allowed {}..{})", self.name, self.co_min, self.co_max)) }
    }

    pub fn check_coper(&self, ccd: i64, ccx: i64, core: i64, v: i64) -> Result<(), String> {
        if !self.per_core {
            return Err(format!("per-core offsets are not enabled for {}: its core-slot order is not defined by any \
                                verified source; use the all-core offset", self.name));
        }
        if !(0..self.max_ccd).contains(&ccd) { return Err(format!("ccd {ccd} does not exist on {} (0..{})", self.name, self.max_ccd - 1)); }
        if ccx != 0 { return Err(format!("ccx {ccx} does not exist on {} (only 0)", self.name)); }
        if !(0..8).contains(&core) { return Err(format!("core {core} out of range (0..7)")); }
        if (self.co_min..=self.co_max).contains(&v) { Ok(()) }
        else { Err(format!("offset {v} out of range for {} (allowed {}..{})", self.name, self.co_min, self.co_max)) }
    }
}

/// arg0 of set-coall: the offset as a 16-bit two's-complement value, upper 16 bits zero
/// (-20 -> 0x0000FFEC). Same encoding as ZenStates-Core and ZenSMU; same low 16 bits as
/// `ryzenadj --set-coall`, which additionally sign-extends into the upper half.
pub fn enc_coall(v: i64) -> u32 { (v as i16 as u16) as u32 }

/// arg0 of set-coper: ((ccd << 4 | ccx) << 4 | core) << 20 | (offset & 0xFFFF).
pub fn enc_coper(ccd: i64, ccx: i64, core: i64, v: i64) -> u32 {
    ((((ccd << 4 | ccx) << 4 | core) as u32) << 20) | ((v as u32) & 0xFFFF)
}

// ── SMN bus ──────────────────────────────────────────────────────────────────

pub trait Smn {
    fn rd(&mut self, addr: u32) -> io::Result<u32>;
    fn wr(&mut self, addr: u32, val: u32) -> io::Result<()>;
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Kind { Kmod, Pci }

fn raw_co_available(kind: Kind, ryzen_smu_present: bool) -> bool {
    kind == Kind::Pci && !ryzen_smu_present
}

fn ryzen_smu_present() -> bool {
    [KMOD_DIR, "/sys/module/ryzen_smu"].into_iter().any(|path| {
        !matches!(std::fs::symlink_metadata(path), Err(e) if e.kind() == io::ErrorKind::NotFound)
    })
}

pub struct Bus {
    kind: Kind,
    dev: File,
    lock: File, // shared /run/lock/access_pci.lock; the smn path also locks its descriptor (memory_spd)
}

struct Guard(libc::c_int);
impl Drop for Guard { fn drop(&mut self) { unsafe { libc::flock(self.0, libc::LOCK_UN); } } }

fn lock_bounded(f: &File) -> Result<Guard, String> {
    let fd = f.as_raw_fd();
    let t = Instant::now();
    loop {
        if unsafe { libc::flock(fd, libc::LOCK_EX | libc::LOCK_NB) } == 0 { return Ok(Guard(fd)); }
        let e = io::Error::last_os_error();
        if !matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted) { return Err(format!("SMN lock: {e}")); }
        if t.elapsed() >= LOCK_TIMEOUT { return Err("SMN bus busy: another tool holds the lock".into()); }
        std::thread::sleep(Duration::from_millis(5));
    }
}

/// Kernel lockdown state from securityfs: Some(true) = PCI config writes from user space are
/// blocked (integrity/confidentiality), Some(false) = "[none]", None = securityfs not readable.
pub fn lockdown_active() -> Option<bool> {
    std::fs::read_to_string(LOCKDOWN).ok().and_then(|t| parse_lockdown(&t))
}

fn parse_lockdown(t: &str) -> Option<bool> {
    let sel = t.split_whitespace().find(|w| w.starts_with('[') && w.ends_with(']'))?;
    Some(sel != "[none]")
}

/// Oldest ryzen_smu this tool talks to. The driver serialises its global `smu_args`/status/smn slots
/// per process only from 0.1.9 on (its CHANGES-0.1.9.md): older versions let another SMU client
/// that writes in between turn our command into one with the wrong arguments or answer. Our own flock
/// covers only tools that take it too, so those versions are refused.
const MIN_DRIVER: (u32, u32, u32) = (0, 1, 9);

fn driver_version_ok(v: &str) -> bool {
    let mut parts = v.trim().split('.');
    let mut number = || {
        let part = parts.next()?;
        if !part.bytes().all(|b| b.is_ascii_digit()) { return None; }
        part.parse::<u32>().ok()
    };
    match (number(), number(), number()) {
        (Some(major), Some(minor), Some(patch)) => parts.next().is_none() && (major, minor, patch) >= MIN_DRIVER,
        _ => false,
    }
}

fn kmod_usable() -> bool {
    std::fs::read_to_string(format!("{KMOD_DIR}/drv_version")).is_ok_and(|v| driver_version_ok(&v))
}

fn open_lock_file(path: &str) -> io::Result<File> {
    let file = OpenOptions::new().read(true).write(true).create(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK).open(path)?;
    let md = file.metadata()?;
    if !md.is_file() || md.uid() != 0 {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "not a root-owned regular file"));
    }
    Ok(file)
}

fn open_lock() -> Result<File, String> {
    let mut last = String::new();
    for (i, p) in PCI_LOCKS.iter().enumerate() {
        if i == 1 { crate::secure_dir("/run/centurion")?; }
        match open_lock_file(p) {
            Ok(f) => return Ok(f),
            Err(e) if e.kind() == io::ErrorKind::InvalidData => return Err(format!("{p}: {e}")),
            Err(e) => last = format!("{p}: {e}"),
        }
    }
    Err(format!("cannot open the SMN lock file ({last})"))
}

impl Bus {
    pub fn open() -> Result<Bus, String> {
        if kmod_usable() {
            if let Ok(dev) = OpenOptions::new().read(true).write(true).custom_flags(libc::O_CLOEXEC).open(format!("{KMOD_DIR}/smn")) {
                return Ok(Bus { kind: Kind::Kmod, dev, lock: open_lock()? });
            }
        }
        if lockdown_active() == Some(true) {
            return Err("kernel lockdown is active (Secure Boot): user-space PCI config writes are blocked; \
                        load a signed ryzen_smu >= 0.1.9".into());
        }
        let dev = OpenOptions::new().read(true).write(true).custom_flags(libc::O_CLOEXEC).open(PCI_CFG).map_err(|e| format!(
            "no SMN access: ryzen_smu >= 0.1.9 not loaded and {PCI_CFG}: {e} \
             (kernel lockdown / Secure Boot blocks PCI config writes; load ryzen_smu)"))?;
        let mut id = [0u8; 12];
        dev.read_exact_at(&mut id, 0).map_err(|e| format!("{PCI_CFG}: {e}"))?;
        // AMD (0x1022) host bridge (class 06:00), the root complex RyzenAdj talks to.
        if u16::from_le_bytes([id[0], id[1]]) != 0x1022 || id[11] != 0x06 || id[10] != 0x00 {
            return Err("00:00.0 is not an AMD host bridge; refusing to use its config space".into());
        }
        Ok(Bus { kind: Kind::Pci, dev, lock: open_lock()? })
    }

    pub fn backend(&self) -> &'static str { if self.kind == Kind::Kmod { "ryzen_smu smn" } else { "pci" } }

    /// Shared tool lock first, then (smn path) the smn inode that memory_spd also locks.
    fn guard(&self) -> Result<(Guard, Option<Guard>), String> {
        let g = lock_bounded(&self.lock)?;
        let s = if self.kind == Kind::Kmod { Some(lock_bounded(&self.dev)?) } else { None };
        Ok((g, s))
    }
}

impl Smn for Bus {
    fn rd(&mut self, addr: u32) -> io::Result<u32> {
        let mut b = [0u8; 4];
        match self.kind {
            Kind::Kmod => {
                // The smn result slot belongs to the last writer (ryzen_smu >= 0.1.9 returns EAGAIN
                // to anyone else); a tool outside our flock can steal it between the two steps.
                let mut attempt = 0;
                loop {
                    self.dev.write_all_at(&addr.to_le_bytes(), 0)?;
                    match self.dev.read_exact_at(&mut b, 0) {
                        Err(e) if attempt < 3 && is_race(&e) => attempt += 1,
                        r => break r?,
                    }
                }
            }
            Kind::Pci => {
                self.dev.write_all_at(&(addr & !3).to_le_bytes(), NB_INDEX)?;
                self.dev.read_exact_at(&mut b, NB_DATA)?;
            }
        }
        Ok(u32::from_le_bytes(b))
    }

    fn wr(&mut self, addr: u32, val: u32) -> io::Result<()> {
        mailbox_register(addr)?;
        match self.kind {
            Kind::Kmod => {
                let mut buf = [0u8; 8];
                buf[..4].copy_from_slice(&addr.to_le_bytes());
                buf[4..].copy_from_slice(&val.to_le_bytes());
                self.dev.write_all_at(&buf, 0)
            }
            Kind::Pci => {
                self.dev.write_all_at(&addr.to_le_bytes(), NB_INDEX)?;
                self.dev.write_all_at(&val.to_le_bytes(), NB_DATA)
            }
        }
    }
}

/// The raw bus writes only SMU mailbox registers; any other SMN address is a bug, not a request.
fn mailbox_register(addr: u32) -> io::Result<()> {
    if addr % 4 == 0 && C2PMSG.contains(&addr) { return Ok(()); }
    Err(io::Error::new(io::ErrorKind::InvalidInput, format!("SMN write to {addr:#x} refused: not an SMU mailbox register")))
}

// ── mailbox protocol ─────────────────────────────────────────────────────────

#[derive(Debug)]
pub enum SmuError {
    /// Bus error or no answer in time: the mailbox state is unknown, stop sending.
    Fatal(String),
    /// The SMU answered with something other than OK.
    Rejected(String),
}
impl SmuError {
    pub fn message(&self) -> &str { match self { SmuError::Fatal(m) | SmuError::Rejected(m) => m } }
    pub fn is_fatal(&self) -> bool { matches!(self, SmuError::Fatal(_)) }
}

fn rsp_text(r: u32) -> String {
    match r {
        0xFF => "SMU: failed (0xFF)".into(),
        0xFE => "SMU: unknown command, this CPU/firmware does not implement it (0xFE)".into(),
        0xFD => "SMU: rejected, prerequisite not met (0xFD)".into(),
        0xFC => "SMU: rejected, busy (0xFC)".into(),
        r => format!("SMU: unexpected response {r:#x}"),
    }
}

/// Polls the response register until it is non-zero, for at most `timeout`. All ones is a failed
/// read, never a firmware answer (ryzen_smu returns PCIFailed for it).
fn poll_rsp<S: Smn>(s: &mut S, rsp: u32, timeout: Duration, expired: &str) -> Result<u32, SmuError> {
    let start = Instant::now();
    let mut spins = 0u32;
    loop {
        let r = s.rd(rsp).map_err(|e| SmuError::Fatal(format!("SMN access: {e}")))?;
        if r == ALL_ONES {
            return Err(SmuError::Fatal("SMN read back 0xFFFFFFFF from the SMU response register: device unreachable".into()));
        }
        if r != 0 { return Ok(r); }
        spins += 1;
        if spins > 100 {
            if start.elapsed() >= timeout { return Err(SmuError::Fatal(format!("{expired} {} ms", timeout.as_millis()))); }
            std::thread::sleep(Duration::from_micros(100));
        }
    }
}

const BUSY: &str = "SMU mailbox busy, nothing sent: response register stayed 0 for";

fn write_request<S: Smn>(s: &mut S, mb: Mbox, opcode: u32, arg0: u32) -> io::Result<()> {
    s.wr(mb.arg, arg0)?;
    for i in 1..6 { s.wr(mb.arg + 4 * i, 0)?; }
    s.wr(mb.msg, opcode)
}

/// One mailbox transaction in ryzen_smu's `smu_send_command` order: wait until the previous
/// command is done (rsp non-zero), clear rsp, 6 args, message, then poll rsp with a deadline.
/// Caller holds the bus lock.
pub fn mailbox<S: Smn>(s: &mut S, mb: Mbox, opcode: u32, arg0: u32, timeout: Duration) -> Result<u32, SmuError> {
    let io = |e: io::Error| SmuError::Fatal(format!("SMN access: {e}"));
    // Arguments written while the SMU still runs the previous command would be handed to it.
    let idle = poll_rsp(s, mb.rsp, timeout, BUSY)?;
    s.wr(mb.rsp, 0).map_err(io)?;
    if let Err(e) = write_request(s, mb, opcode, arg0) {
        // rsp left at 0 looks busy to every later client, the driver included, until the next reboot.
        let restored = s.wr(mb.rsp, idle);
        return Err(SmuError::Fatal(format!("SMN access: {e}{}", if restored.is_err() {
            " (the idle response register could not be restored either)" } else { "" })));
    }
    poll_rsp(s, mb.rsp, timeout, "SMU did not answer within")
}

/// RyzenAdj `smu_service_test`: the arg window must hold a written value, and TestMessage
/// (0x01) must answer OK. Proves the mailbox addresses and the write path before any CO write.
fn selftest<S: Smn>(s: &mut S, mb: Mbox, timeout: Duration) -> Result<(), String> {
    let e = |e: io::Error| format!("SMN access: {e}");
    poll_rsp(s, mb.rsp, timeout, BUSY).map_err(|x| format!("SMU self-test failed: {}", x.message()))?;
    s.wr(mb.arg, TEST_ARG).map_err(e)?;
    if s.rd(mb.arg).map_err(e)? != TEST_ARG {
        return Err("SMN window is not writable (Secure Boot / lockdown?): load ryzen_smu >= 0.1.9".into());
    }
    match mailbox(s, mb, TEST_MSG, TEST_ARG, timeout) {
        Ok(RSP_OK) => Ok(()),
        Ok(r) => Err(format!("SMU self-test failed: {}", rsp_text(r))),
        Err(x) => Err(format!("SMU self-test failed: {}", x.message())),
    }
}

// ── ryzen_smu driver mailbox ─────────────────────────────────────────────────

/// Status codes ryzen_smu adds on top of the SMU's own (smu.h `enum smu_return_val`).
const DRV_TIMEOUT: u32 = 0xFB;
const DRV_INVALID_ARG: u32 = 0xFA;
const DRV_UNSUPPORTED: u32 = 0xF9;
const DRV_PCI_FAILED: u32 = 0xF6;

/// The driver's answer: timeouts and PCI failures leave the mailbox state unknown (fatal, like a
/// raw-path timeout); "unsupported"/"invalid argument" mean nothing was sent (final rejection).
fn driver_status(r: u32) -> Result<u32, SmuError> {
    match r {
        DRV_TIMEOUT => Err(SmuError::Fatal("ryzen_smu: SMU command timed out (0xFB)".into())),
        DRV_PCI_FAILED => Err(SmuError::Fatal("ryzen_smu: PCI access to the SMN failed (0xF6)".into())),
        DRV_UNSUPPORTED => Err(SmuError::Rejected("ryzen_smu: this mailbox is not defined for the CPU (0xF9)".into())),
        DRV_INVALID_ARG => Err(SmuError::Rejected("ryzen_smu: invalid argument (0xFA)".into())),
        r => Ok(r),
    }
}

fn drv_io(what: &str, e: io::Error) -> SmuError {
    if e.raw_os_error() == Some(libc::EPERM) {
        SmuError::Fatal(format!("ryzen_smu {what}: operation not permitted (missing CAP_SYS_RAWIO, \
                                 or the driver restricts this operation under kernel lockdown)"))
    } else {
        SmuError::Fatal(format!("ryzen_smu {what}: {e}"))
    }
}

/// ryzen_smu >= 0.1.9 answers EBUSY/EAGAIN when another process took over smu_args or smn
/// between our two steps; the step is safe to redo.
fn is_race(e: &io::Error) -> bool {
    matches!(e.raw_os_error(), Some(libc::EBUSY) | Some(libc::EAGAIN))
}

#[derive(Clone, Copy)]
#[repr(u32)]
enum DriverMailbox { Rsmu = 0, Mp1 = 1 }

// Linux ryzen_smu >= 0.3.0 ABI (ryzen_smu_ioctl.h, struct ryzen_smu_transaction).
const SMU_TRANSACTION: libc::c_ulong = 0xC024_B700;
#[repr(C)]
struct DriverTransaction { kind: u32, selector: u32, status: u32, args: [u32; 6] }
const _: () = assert!(std::mem::size_of::<DriverTransaction>() == 36);

enum DriverLink {
    Atomic(File),
    Sysfs { args: File, cmd: File },
}

struct DriverMb { mailbox: DriverMailbox, link: DriverLink, lock: File }

impl DriverMb {
    fn open(spec: &Spec, mailbox: DriverMailbox) -> Result<DriverMb, String> {
        if !kmod_usable() { return Err("ryzen_smu >= 0.1.9 not loaded".into()); }
        let code: u32 = std::fs::read_to_string(format!("{KMOD_DIR}/codename")).ok()
            .and_then(|t| t.trim().parse().ok()).ok_or("ryzen_smu: codename unreadable")?;
        let want = driver_codename(spec.family);
        if code != want {
            return Err(format!("ryzen_smu reports codename {code}, expected {want} for {}: its mailbox table \
                                is not the verified one", spec.name));
        }
        let attr = match mailbox { DriverMailbox::Rsmu => "rsmu_cmd", DriverMailbox::Mp1 => "mp1_smu_cmd" };
        let rw = |n: &str| OpenOptions::new().read(true).write(true).custom_flags(libc::O_CLOEXEC)
            .open(format!("{KMOD_DIR}/{n}")).map_err(|e| format!("ryzen_smu {n}: {e}"));
        let link = match OpenOptions::new().read(true).write(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open("/dev/ryzen_smu") {
            Ok(device) => DriverLink::Atomic(device),
            Err(e) if e.kind() == io::ErrorKind::NotFound => {
                let cmd = rw(attr).map_err(|e| if attr == "rsmu_cmd" {
                    format!("{e} (RSMU did not answer at driver probe)") } else { e })?;
                DriverLink::Sysfs { args: rw("smu_args")?, cmd }
            }
            Err(e) => return Err(format!("/dev/ryzen_smu: {e}")),
        };
        Ok(DriverMb { mailbox, link, lock: open_lock()? })
    }

    fn transact(&self, opcode: u32, arg0: u32, read_output: bool, rsmu_rsp: Option<u32>) -> Result<(u32, u32), SmuError> {
        let _g = lock_bounded(&self.lock).map_err(SmuError::Fatal)?;
        let (args, cmd) = match &self.link {
            DriverLink::Atomic(device) => {
                let mut tx = DriverTransaction {
                    kind: self.mailbox as u32, selector: opcode, status: 0, args: [arg0, 0, 0, 0, 0, 0],
                };
                if unsafe { libc::ioctl(device.as_raw_fd(), SMU_TRANSACTION, &mut tx) } != 0 {
                    // The kernel may already have sent the command. Never replay this via sysfs.
                    return Err(drv_io("transaction ioctl", io::Error::last_os_error()));
                }
                return Ok((driver_status(tx.status)?, tx.args[0]));
            }
            DriverLink::Sysfs { args, cmd } => (args, cmd),
        };
        let mut a = [0u8; 24];
        a[..4].copy_from_slice(&arg0.to_le_bytes());
        // ryzen_smu >= 0.1.9 ties smu_args/status to the writing process: a tool outside our flock
        // (RyzenAdj, a monitor) that writes smu_args in between makes the command store return
        // EBUSY (nothing sent) or the status read EAGAIN (sent, answer taken). Both re-run the
        // whole transaction; every opcode sent here is idempotent.
        let mut attempt = 0u32;
        loop {
            let r = (|| -> Result<(u32, u32), (&'static str, io::Error)> {
                args.write_all_at(&a, 0).map_err(|e| ("smu_args", e))?;
                cmd.write_all_at(&opcode.to_le_bytes(), 0).map_err(|e| ("command", e))?;
                let mut b = [0u8; 4];
                cmd.read_exact_at(&mut b, 0).map_err(|e| ("status", e))?;
                let status = u32::from_le_bytes(b);
                if read_output && status == RSP_OK {
                    args.read_exact_at(&mut b, 0).map_err(|e| ("response args", e))?;
                }
                let output = u32::from_le_bytes(b);
                // The legacy interface can report OK even when firmware rejected a command.
                // Only write the SMN address selector (four bytes), which requests a read.
                if let Some(address) = rsmu_rsp.filter(|_| status == RSP_OK) {
                    let smn = OpenOptions::new().read(true).write(true).open(format!("{KMOD_DIR}/smn"))
                        .map_err(|e| ("RSMU response register", e))?;
                    let _smn_guard = lock_bounded(&smn)
                        .map_err(|e| ("RSMU response register", io::Error::other(e)))?;
                    smn.write_all_at(&address.to_le_bytes(), 0).map_err(|e| ("RSMU response register", e))?;
                    smn.read_exact_at(&mut b, 0).map_err(|e| ("RSMU response register", e))?;
                    if u32::from_le_bytes(b) != RSP_OK {
                        return Err(("RSMU response register", io::Error::other("response did not match the driver's acknowledgement")));
                    }
                }
                Ok((status, output))
            })();
            match r {
                Ok((status, output)) => return Ok((driver_status(status)?, output)),
                Err((_, e)) if attempt < 3 && is_race(&e) => {
                    attempt += 1;
                    std::thread::sleep(Duration::from_millis(5 << attempt));
                }
                Err((what, e)) => return Err(drv_io(what, e)),
            }
        }
    }

    fn selftest(&self) -> Result<(), String> {
        match self.transact(TEST_MSG, TEST_ARG, true, None) {
            Ok((RSP_OK, output)) if output == TEST_ARG + 1 => Ok(()),
            Ok((RSP_OK, output)) => Err(format!("SMU self-test returned {output:#x}, expected {:#x}", TEST_ARG + 1)),
            Ok((r, _)) => Err(format!("SMU self-test via ryzen_smu failed: {}", rsp_text(r))),
            Err(e) => Err(format!("SMU self-test via ryzen_smu failed: {}", e.message())),
        }
    }
}

enum Link { Driver(DriverMb), Raw(Bus) }

// ── public API ───────────────────────────────────────────────────────────────

pub struct Smu { spec: &'static Spec, link: Link }

pub(crate) fn cpu_ids() -> Option<(u32, u32)> {
    let info = crate::cpuinfo_head();
    if !info.lines().any(|l| l.starts_with("vendor_id") && l.contains("AuthenticAMD")) { return None; }
    let num = |k: &str| info.lines().find(|l| l.split(':').next().map(str::trim) == Some(k))
        .and_then(|l| l.split(':').nth(1)).and_then(|v| v.trim().parse::<u32>().ok());
    Some((num("cpu family")?, num("model")?))
}

/// Resolve the validated command family using CPU identity only. This can be
/// used for a plan without opening the driver or running a mailbox self-test.
pub fn host_spec() -> Result<&'static Spec, String> {
    let (family, model) = cpu_ids().ok_or("not an AMD CPU")?;
    detect(family, model).map(spec_for).ok_or_else(|| format!(
        "CPU family {family:#x} model {model}: no verified Curve Optimizer interface (supported: Cezanne, \
         Rembrandt, Phoenix, Hawk Point, Dragon Range, Krackan, Strix Point, Strix Halo, Fire Range)"))
}

impl Smu {
    /// Detects the family, picks the transport (see module docs) and runs the self-test on it.
    /// Writes nothing to the CO state.
    pub fn open() -> Result<Smu, String> {
        let spec = host_spec()?;
        if ryzen_smu_present() {
            // Never silently bypass a present kernel driver after its version, codename or
            // mailbox self-test fails. Its PM-table worker may use the same SMU mailbox;
            // raw SMN transactions are not serialized by the kernel's amd_smu_mutex.
            // Users who deliberately need raw access must unload ryzen_smu first.
            if !kmod_usable() {
                return Err("ryzen_smu is present but unsupported/unreadable; raw SMN fallback disabled while the driver is loaded".into());
            }
            let mailbox = if spec.mailbox == "RSMU" { DriverMailbox::Rsmu } else { DriverMailbox::Mp1 };
            let d = DriverMb::open(spec, mailbox)?;
            d.selftest()?;
            return Ok(Smu { spec, link: Link::Driver(d) });
        }
        let raw = Bus::open().and_then(|mut bus| {
            let g = bus.guard()?;
            if !raw_co_available(bus.kind, ryzen_smu_present()) {
                return Err("ryzen_smu became available while opening the raw mailbox; retry with the kernel driver".into());
            }
            selftest(&mut bus, spec.mbox, SMU_TIMEOUT)?;
            drop(g);
            Ok(bus)
        });
        match raw {
            Ok(bus) => Ok(Smu { spec, link: Link::Raw(bus) }),
            Err(e) => Err(e),
        }
    }

    pub fn spec(&self) -> &'static Spec { self.spec }
    pub fn backend(&self) -> &'static str {
        match &self.link { Link::Driver(_) => "ryzen_smu mailbox", Link::Raw(b) => b.backend() }
    }

    fn transact(&mut self, opcode: u32, arg0: u32) -> Result<u32, SmuError> {
        match &mut self.link {
            Link::Driver(d) => d.transact(opcode, arg0, false, None).map(|(status, _)| status),
            Link::Raw(bus) => {
                let _g = bus.guard().map_err(SmuError::Fatal)?;
                if !raw_co_available(bus.kind, ryzen_smu_present()) {
                    return Err(SmuError::Fatal("ryzen_smu became available; refusing raw mailbox access".into()));
                }
                mailbox(bus, self.spec.mbox, opcode, arg0, SMU_TIMEOUT)
            }
        }
    }

    fn send(&mut self, opcode: u32, arg0: u32) -> Result<(), SmuError> {
        // A response that is neither OK nor a defined error code (e.g. 0x59808 seen mid-batch) or
        // "busy" means the answer was read while another SMU client was using the mailbox (on the
        // raw paths, typically ryzen_smu's own PM-table refresh). The CO messages are idempotent,
        // so the same message is re-sent a few times before giving up. Defined rejections are final.
        let mut attempt = 0u32;
        loop {
            match self.transact(opcode, arg0)? {
                RSP_OK => return Ok(()),
                r if attempt < 3 && (r == 0xFC || !matches!(r, 0xFD..=0xFF)) => {
                    attempt += 1;
                    std::thread::sleep(Duration::from_millis(10 << attempt));
                }
                r => return Err(SmuError::Rejected(rsp_text(r))),
            }
        }
    }

    pub fn set_coall(&mut self, v: i64) -> Result<(), SmuError> {
        self.spec.check_coall(v).map_err(SmuError::Rejected)?;
        self.send(self.spec.op_all, enc_coall(v))
    }

    pub fn set_coper(&mut self, ccd: i64, ccx: i64, core: i64, v: i64) -> Result<(), SmuError> {
        self.spec.check_coper(ccd, ccx, core, v).map_err(SmuError::Rejected)?;
        self.send(self.spec.op_per, enc_coper(ccd, ccx, core, v))
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn raw_co_stops_when_a_kernel_driver_appears() {
        assert!(super::raw_co_available(super::Kind::Pci, false));
        assert!(!super::raw_co_available(super::Kind::Pci, true));
        assert!(!super::raw_co_available(super::Kind::Kmod, false));
        assert!(!super::raw_co_available(super::Kind::Kmod, true));
    }

    use super::*;
    use std::collections::HashMap;

    #[test]
    fn driver_floor_is_the_per_process_ownership_release() {
        assert!(driver_version_ok("0.1.9\n"));
        assert!(driver_version_ok("0.2.0"));
        assert!(!driver_version_ok("0.1.8"));
        assert!(!driver_version_ok("0.1.7"));   // no ownership check: another client's args could be used
        assert!(!driver_version_ok("garbage"));
        assert!(!driver_version_ok("0.2.invalid"));
        assert!(!driver_version_ok("1..0"));
        assert!(!driver_version_ok("1.0.4294967296"));
        assert!(!driver_version_ok("0.1.9.1"));
    }

    /// Fake SMU: answers `rsp` for the configured opcodes, records every message sent.
    struct Fake { regs: HashMap<u32, u32>, mb: Mbox, ok_ops: Vec<u32>, silent: bool, sent: Vec<(u32, u32)> }
    impl Fake {
        fn new(mb: Mbox, ok_ops: &[u32]) -> Fake {
            // An idle SMU shows its last response (non-zero) until the next command clears it.
            Fake { regs: HashMap::from([(mb.rsp, RSP_OK)]), mb, ok_ops: ok_ops.to_vec(), silent: false, sent: vec![] }
        }
    }
    impl Smn for Fake {
        fn rd(&mut self, a: u32) -> io::Result<u32> { Ok(*self.regs.get(&a).unwrap_or(&0)) }
        fn wr(&mut self, a: u32, v: u32) -> io::Result<()> {
            self.regs.insert(a, v);
            if a == self.mb.msg && !self.silent {
                self.sent.push((v, self.regs[&self.mb.arg]));
                let r = if v == TEST_MSG || self.ok_ops.contains(&v) { 1 } else { 0xFE };
                self.regs.insert(self.mb.rsp, r);
            }
            Ok(())
        }
    }

    #[test]
    fn encodings_match_zenstates_and_zensmu() {
        // All-core: 16-bit two's complement, upper 16 bits zero.
        assert_eq!(enc_coall(-20), 0x0000_FFEC);
        assert_eq!(enc_coall(-50), 0x0000_FFCE);
        assert_eq!(enc_coall(0), 0);
        assert_eq!(enc_coall(7), 7);
        // Same vectors as the old ryzen-co-helper test.
        assert_eq!(enc_coper(1, 0, 3, -20), 0x10300000 | 0xFFEC);
        assert_eq!(enc_coper(0, 0, 0, 5), 5);
        assert_eq!(enc_coper(15, 15, 15, -50), 0xFFF00000 | 0xFFCE);
    }

    #[test]
    fn detection_matches_ryzenadj_cpuid() {
        use Family::*;
        for (f, m, want) in [(0x19, 80, Cezanne), (0x19, 64, Rembrandt), (0x19, 68, Rembrandt), (0x19, 97, DragonRange),
                             (0x19, 116, Phoenix), (0x19, 120, Phoenix), (0x19, 117, HawkPoint), (0x19, 124, HawkPoint), (0x1A, 32, StrixPoint),
                             (0x1A, 36, StrixPoint), (0x1A, 68, FireRange), (0x1A, 96, KrackanPoint), (0x1A, 112, StrixHalo)] {
            assert_eq!(detect(f, m), Some(want), "{f:#x}/{m}");
        }
        for (f, m) in [(0x17, 96), (0x17, 104), (0x17, 160), (0x19, 33), (0x1A, 0), (0x1B, 68)] {
            assert_eq!(detect(f, m), None, "{f:#x}/{m}");
        }
    }

    #[test]
    fn strix_halo_per_core_stays_off_until_the_ccd_argument_is_verified() {
        let halo = spec_for(Family::StrixHalo);
        assert!(!halo.per_core);
        assert!(halo.check_coper(1, 0, 0, -10).is_err());
        assert!(halo.check_coall(-10).is_ok());
    }

    #[test]
    fn tables_match_both_sources() {
        // (family, mailbox msg/rsp/arg, coall op, coper op) -- identical in RyzenAdj and smu_*.csv.
        let want: [(Family, [u32; 3], u32, u32); 9] = [
            (Family::Cezanne,      [0x3B10528, 0x3B10564, 0x3B10998], 0x55, 0x54),
            (Family::Rembrandt,    [0x3B10528, 0x3B10578, 0x3B10998], 0x4C, 0x4B),
            (Family::Phoenix,      [0x3B10528, 0x3B10578, 0x3B10998], 0x4C, 0x4B),
            (Family::HawkPoint,    [0x3B10528, 0x3B10578, 0x3B10998], 0x4C, 0x4B),
            (Family::KrackanPoint, [0x3B10928, 0x3B10978, 0x3B10998], 0x4C, 0x4B),
            (Family::StrixPoint,   [0x3B10928, 0x3B10978, 0x3B10998], 0x4C, 0x4B),
            (Family::StrixHalo,    [0x3B10928, 0x3B10978, 0x3B10998], 0x4C, 0x4B),
            (Family::DragonRange,  [0x3B10524, 0x3B10570, 0x3B10A40], 0x07, 0x06),
            (Family::FireRange,    [0x3B10524, 0x3B10570, 0x3B10A40], 0x07, 0x06),
        ];
        for (f, a, all, per) in want {
            let s = spec_for(f);
            assert_eq!([s.mbox.msg, s.mbox.rsp, s.mbox.arg], a, "{f:?}");
            assert_eq!((s.op_all, s.op_per), (all, per), "{f:?}");
        }
    }

    #[test]
    fn range_and_slot_checks() {
        let fire = spec_for(Family::FireRange);
        assert!(fire.check_coper(1, 0, 7, -50).is_ok());
        assert!(fire.check_coper(2, 0, 0, 0).is_err());   // no third CCD
        assert!(fire.check_coper(0, 1, 0, 0).is_err());   // ccx must be 0
        assert!(fire.check_coper(0, 0, 8, 0).is_err());
        assert!(fire.check_coper(0, 0, 0, -51).is_err());
        assert!(fire.check_coper(0, 0, 0, 21).is_err());
        assert!(spec_for(Family::Phoenix).check_coper(1, 0, 0, 0).is_err()); // single die
        assert!(spec_for(Family::Cezanne).check_coall(-31).is_err());
        assert!(spec_for(Family::Cezanne).check_coall(-30).is_ok());
        assert!(spec_for(Family::Rembrandt).check_coall(-31).is_err());   // Zen 3+: ±30, not Zen 4's ±50
        assert!(spec_for(Family::Rembrandt).check_coper(0, 0, 0, -31).is_err());
        assert!(spec_for(Family::Rembrandt).check_coall(-30).is_ok());
        assert!(spec_for(Family::Phoenix).check_coall(-50).is_ok());
        assert!(spec_for(Family::StrixPoint).check_coper(0, 0, 0, -10).is_err()); // layout unverified
        assert!(spec_for(Family::StrixPoint).check_coall(-10).is_ok());
    }

    #[test]
    fn mailbox_sequence_and_only_spec_opcodes() {
        let s = spec_for(Family::Phoenix);
        let mut f = Fake::new(s.mbox, &[s.op_all, s.op_per]);
        assert!(selftest(&mut f, s.mbox, Duration::from_millis(50)).is_ok());
        let r = mailbox(&mut f, s.mbox, s.op_per, enc_coper(0, 0, 3, -20), Duration::from_millis(50)).unwrap();
        assert_eq!(r, 1);
        assert_eq!(f.sent.last(), Some(&(0x4B, enc_coper(0, 0, 3, -20))));
        for i in 1..6 { assert_eq!(f.regs[&(s.mbox.arg + 4 * i)], 0, "arg{i} must be zeroed"); }
        // Unknown opcode on this firmware -> 0xFE, reported, not treated as success.
        let r = mailbox(&mut f, s.mbox, 0x99, 0, Duration::from_millis(50)).unwrap();
        assert_eq!(r, 0xFE);
        assert!(rsp_text(r).contains("unknown command"));
    }

    #[test]
    fn silent_smu_times_out_instead_of_hanging() {
        let s = spec_for(Family::FireRange);
        let mut f = Fake::new(s.mbox, &[]);
        f.silent = true;
        let t = Instant::now();
        let e = mailbox(&mut f, s.mbox, s.op_all, 0, Duration::from_millis(60)).unwrap_err();
        assert!(e.is_fatal());
        assert!(t.elapsed() < Duration::from_secs(1));
        assert!(selftest(&mut f, s.mbox, Duration::from_millis(60)).is_err());
    }

    /// Scripted SMN wire: records every write, can fail one address, and answers `answer` once the message is written.
    struct Wire { regs: HashMap<u32, u32>, mb: Mbox, answer: u32, fail_wr: Option<u32>, writes: Vec<(u32, u32)> }
    impl Wire {
        fn new(mb: Mbox, rsp: u32, answer: u32) -> Wire {
            Wire { regs: HashMap::from([(mb.rsp, rsp)]), mb, answer, fail_wr: None, writes: vec![] }
        }
    }
    impl Smn for Wire {
        fn rd(&mut self, a: u32) -> io::Result<u32> { Ok(*self.regs.get(&a).unwrap_or(&0)) }
        fn wr(&mut self, a: u32, v: u32) -> io::Result<()> {
            if self.fail_wr == Some(a) { return Err(io::Error::from_raw_os_error(libc::EIO)); }
            self.writes.push((a, v));
            self.regs.insert(a, v);
            if a == self.mb.msg { self.regs.insert(self.mb.rsp, self.answer); }
            Ok(())
        }
    }

    #[test]
    fn busy_mailbox_is_never_written() {
        // ryzen_smu smu_send_command step 1: rsp == 0 means the previous command still runs; its arguments stay untouched.
        let s = spec_for(Family::Phoenix);
        let mut w = Wire::new(s.mbox, 0, RSP_OK);
        let e = mailbox(&mut w, s.mbox, s.op_all, 0, Duration::from_millis(30)).unwrap_err();
        assert!(e.is_fatal() && e.message().contains("busy"), "{e:?}");
        assert!(w.writes.is_empty(), "{:?}", w.writes);
        assert!(selftest(&mut w, s.mbox, Duration::from_millis(30)).unwrap_err().contains("busy"));
        assert!(w.writes.is_empty(), "the self-test must not touch a busy mailbox either");
    }

    #[test]
    fn failed_write_gives_the_idle_response_back() {
        // ryzen_smu restore_rsp: rsp left at 0 would make every later client time out.
        let s = spec_for(Family::FireRange);
        for failing in [s.mbox.arg, s.mbox.arg + 20, s.mbox.msg] {
            let mut w = Wire::new(s.mbox, 0x1D, RSP_OK);
            w.fail_wr = Some(failing);
            let e = mailbox(&mut w, s.mbox, s.op_all, 0, Duration::from_millis(30)).unwrap_err();
            assert!(e.is_fatal() && e.message().contains("SMN access"), "{e:?}");
            assert_eq!(w.regs[&s.mbox.rsp], 0x1D, "rsp restored after a failed write to {failing:#x}");
        }
    }

    #[test]
    fn all_ones_is_a_bus_failure_not_an_answer() {
        let s = spec_for(Family::Cezanne);
        // Dead device before the command: nothing is written.
        let mut w = Wire::new(s.mbox, ALL_ONES, RSP_OK);
        let e = mailbox(&mut w, s.mbox, s.op_all, 0, Duration::from_millis(30)).unwrap_err();
        assert!(e.is_fatal() && e.message().contains("0xFFFFFFFF"), "{e:?}");
        assert!(w.writes.is_empty());
        // Device lost during the command: the "response" is not a firmware answer.
        let mut w = Wire::new(s.mbox, RSP_OK, ALL_ONES);
        let e = mailbox(&mut w, s.mbox, s.op_all, 0, Duration::from_millis(30)).unwrap_err();
        assert!(e.is_fatal() && e.message().contains("0xFFFFFFFF"), "{e:?}");
    }

    #[test]
    fn raw_writes_stay_inside_the_mailbox_registers() {
        for s in SPECS.iter() {
            for a in [s.mbox.msg, s.mbox.rsp].into_iter().chain((0..6).map(|i| s.mbox.arg + 4 * i)) {
                assert!(mailbox_register(a).is_ok(), "{:?}: {a:#x}", s.family);
            }
        }
        // UMC (memory_spd's read-only window), just outside the range, unaligned, and zero.
        for a in [0x50200, 0x03B1_1000, 0x03B0_FFFC, 0x03B1_0529, 0] {
            assert!(mailbox_register(a).is_err(), "{a:#x}");
        }
    }

    #[test]
    fn selftest_rejects_unwritable_window() {
        struct Ro(Mbox);
        impl Smn for Ro {
            fn rd(&mut self, a: u32) -> io::Result<u32> { Ok(if a == self.0.rsp { RSP_OK } else { 0 }) }
            fn wr(&mut self, _: u32, _: u32) -> io::Result<()> { Ok(()) }
        }
        let s = spec_for(Family::FireRange);
        assert!(selftest(&mut Ro(s.mbox), s.mbox, Duration::from_millis(20)).unwrap_err().contains("not writable"));
    }

    #[test]
    fn gui_co_floor_matches_specs() {
        // gui/src/ryzentopology.h coFloorFor(): -30 for family 0x19 models 80/64/68, -50 otherwise. Keep both in step.
        let gui = |family: u32, model: u32| if family == 0x19 && matches!(model, 80 | 64 | 68) { -30 } else { -50 };
        for family in [0x19, 0x1A] {
            for model in 0..256 {
                if let Some(f) = detect(family, model) {
                    assert_eq!(spec_for(f).co_min, gui(family, model), "family {family:#x} model {model}");
                }
            }
        }
        let header = include_str!("../../../gui/src/ryzentopology.h");
        assert!(header.contains("family == 0x19 && (model == 80 || model == 64 || model == 68) ? -30 : -50"));
    }

    #[test]
    fn driver_mailboxes_match() {
        // ryzen_smu 0.1.7 smu_init(): codename -> (RSMU or MP1 mailbox our Spec uses). Must equal Spec::mbox,
        // otherwise the driver path would deliver the opcode to a different mailbox.
        let drv: [(u32, &str, [u32; 3]); 8] = [
            (11, "MP1",  [0x3B10528, 0x3B10578, 0x3B10998]), // Rembrandt
            (14, "MP1",  [0x3B10528, 0x3B10564, 0x3B10998]), // Cezanne
            (20, "RSMU", [0x3B10524, 0x3B10570, 0x3B10A40]), // Raphael
            (21, "MP1",  [0x3B10528, 0x3B10578, 0x3B10998]), // Phoenix
            (22, "MP1",  [0x3B10928, 0x3B10978, 0x3B10998]), // StrixPoint
            (23, "RSMU", [0x3B10524, 0x3B10570, 0x3B10A40]), // GraniteRidge
            (24, "MP1",  [0x3B10528, 0x3B10578, 0x3B10998]), // HawkPoint
            (26, "MP1",  [0x3B10928, 0x3B10978, 0x3B10998]), // StrixHalo
        ];
        for s in SPECS.iter() {
            let c = driver_codename(s.family);
            let (_, mb, a) = drv.iter().find(|d| d.0 == c).unwrap_or_else(|| panic!("{:?}: codename {c} not in table", s.family));
            assert_eq!(*mb, s.mailbox, "{:?}", s.family);
            assert_eq!([s.mbox.msg, s.mbox.rsp, s.mbox.arg], *a, "{:?}", s.family);
        }
    }

    #[test]
    fn driver_status_classes() {
        assert_eq!(driver_status(1).unwrap(), 1);
        assert_eq!(driver_status(0xFE).unwrap(), 0xFE); // SMU's own code: handled by send()
        assert!(driver_status(DRV_TIMEOUT).unwrap_err().is_fatal());
        assert!(driver_status(DRV_PCI_FAILED).unwrap_err().is_fatal());
        assert!(!driver_status(DRV_UNSUPPORTED).unwrap_err().is_fatal());
        assert!(!driver_status(DRV_INVALID_ARG).unwrap_err().is_fatal());
        assert!(drv_io("command", io::Error::from_raw_os_error(libc::EPERM)).message().contains("lockdown"));
    }

    #[test]
    fn lockdown_parse() {
        assert_eq!(parse_lockdown("[none] integrity confidentiality\n"), Some(false));
        assert_eq!(parse_lockdown("none [integrity] confidentiality\n"), Some(true));
        assert_eq!(parse_lockdown("none integrity [confidentiality]"), Some(true));
        assert_eq!(parse_lockdown(""), None);
    }
}
