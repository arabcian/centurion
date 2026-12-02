//! The Testing editor uses fixed NVMe admin commands on an open controller.
use std::fs::{self, File, OpenOptions};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{FileTypeExt, MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};

const IDENTIFY: u8 = 0x06;
const GET_FEATURES: u8 = 0x0a;
const SET_FEATURES: u8 = 0x09;
const HCTM: u32 = 0x10;
const SELECT_CAPABILITIES: u32 = 3 << 8;
const FEATURE_CHANGEABLE: u32 = 1 << 2;
const ONCS_SAVE_SELECT: u16 = 1 << 4;

// Linux uapi: include/uapi/linux/nvme_ioctl.h. Keep the explicit padding and
// widths so the same request number is used by both 32- and 64-bit userspace.
#[repr(C)]
#[derive(Default)]
struct AdminCommand {
    opcode: u8,
    flags: u8,
    reserved: u16,
    nsid: u32,
    cdw2: u32,
    cdw3: u32,
    metadata: u64,
    address: u64,
    metadata_len: u32,
    data_len: u32,
    cdw10: u32,
    cdw11: u32,
    cdw12: u32,
    cdw13: u32,
    cdw14: u32,
    cdw15: u32,
    timeout_ms: u32,
    result: u32,
}

const _: () = assert!(std::mem::size_of::<AdminCommand>() == 72);

fn admin(fd: &File, mut cmd: AdminCommand) -> Result<u32, String> {
    cmd.timeout_ms = 2500;
    // The only data pointer is an Identify Controller buffer owned by the
    // caller of this synchronous ioctl. Get/Set Features pass no buffer.
    let rc = unsafe { libc::ioctl(fd.as_raw_fd(), libc::_IOWR::<AdminCommand>(b'N'.into(), 0x41), &mut cmd) };
    match rc {
        0 => Ok(cmd.result),
        n if n < 0 => Err(std::io::Error::last_os_error().to_string()),
        n => Err(format!("NVMe command status 0x{n:x}")),
    }
}

pub(super) struct Controller {
    fd: File,
    path: PathBuf,
    device: PathBuf,
    pub identity: String,
    pub min: u16,
    pub max: u16,
}

fn identity(path: &Path, dev: &Path, file: &File) -> Option<String> {
    let sys = fs::metadata(path).ok()?;
    let on_disk = fs::symlink_metadata(dev).ok()?;
    let open = file.metadata().ok()?;
    if !on_disk.file_type().is_char_device()
        || (on_disk.dev(), on_disk.ino(), on_disk.rdev()) != (open.dev(), open.ino(), open.rdev()) {
        return None;
    }
    let number = crate::read_trimmed(&path.join("dev")).ok()?;
    let (major, minor) = number.split_once(':')?;
    if libc::makedev(major.parse().ok()?, minor.parse().ok()?) != open.rdev() { return None; }
    let boot = crate::read_trimmed(Path::new("/proc/sys/kernel/random/boot_id")).ok()?;
    Some(format!("{boot}:{}:{}:{}:{}", sys.dev(), sys.ino(), open.dev(), open.ino()))
}

impl Controller {
    pub(super) fn open(name: &str, write: bool) -> Result<Self, String> {
        if !crate::health_nvme::controller(name) { return Err("Invalid NVMe controller".into()); }
        let path = Path::new("/sys/class/nvme").join(name);
        let device = Path::new("/dev").join(name);
        if crate::read_trimmed(&path.join("state")).as_deref().ok() != Some("live") {
            return Err("NVMe controller is not live".into());
        }
        let fd = OpenOptions::new().read(true).write(write).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
            .open(&device).map_err(|e| e.to_string())?;
        let stamp = identity(&path, &device, &fd).ok_or("NVMe controller identity is unavailable")?;
        let mut data = [0u8; 4096];
        admin(&fd, AdminCommand { opcode: IDENTIFY, cdw10: 1, address: data.as_mut_ptr() as usize as u64,
            data_len: data.len() as u32, ..Default::default() })?;
        // Identify Controller, HCTMA at 322, MNTMT at 324 and MXTMT at 326.
        let word = |pos| u16::from_le_bytes([data[pos], data[pos + 1]]);
        let min = word(324);
        let max = word(326);
        if word(322) & 1 == 0 || min == 0 || max < min { return Err("No usable HCTM range reported".into()); }
        let out = Self { fd, path, device, identity: stamp, min, max };
        out.check()?;
        // ONCS at 520 advertises Get Features' optional Select field.
        if word(520) & ONCS_SAVE_SELECT != 0 {
            let caps = admin(&out.fd, AdminCommand {
                opcode: GET_FEATURES, cdw10: HCTM | SELECT_CAPABILITIES, ..Default::default()
            })?;
            if caps & FEATURE_CHANGEABLE == 0 { return Err("Controller reports HCTM as read-only".into()); }
            out.check()?;
        }
        Ok(out)
    }

    fn check(&self) -> Result<(), String> {
        if identity(&self.path, &self.device, &self.fd).as_deref() != Some(&self.identity)
            || crate::read_trimmed(&self.path.join("state")).as_deref().ok() != Some("live") {
            return Err("NVMe controller changed or is no longer live".into());
        }
        Ok(())
    }

    pub(super) fn current(&self) -> Result<[u16; 2], String> {
        self.check()?;
        let result = admin(&self.fd, AdminCommand { opcode: GET_FEATURES, cdw10: HCTM, ..Default::default() })?;
        self.check()?;
        Ok([(result >> 16) as u16, result as u16])
    }

    pub(super) fn set(&self, new: [u16; 2]) -> Result<(), String> {
        if !valid_thresholds(self.min, self.max, new) {
            return Err("HCTM requires each enabled threshold within the controller range and T1 below T2".into());
        }
        self.check()?;
        // CDW10 bit 31 (Save) stays clear; this is a live trial.
        admin(&self.fd, AdminCommand { opcode: SET_FEATURES, cdw10: HCTM,
            cdw11: u32::from(new[0]) << 16 | u32::from(new[1]), ..Default::default() })?;
        if self.current()? != new { return Err("The controller did not confirm the requested thresholds. Refresh and check before retrying.".into()); }
        Ok(())
    }
}

fn valid_thresholds(min: u16, max: u16, [first, second]: [u16; 2]) -> bool {
    let valid = |n| n == 0 || (min..=max).contains(&n);
    valid(first) && valid(second) && (first == 0 || second == 0 || first < second)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn thermal_pair_accepts_disabled_thresholds_but_checks_live_limits() {
        assert!(valid_thresholds(318, 356, [330, 340]));
        assert!(valid_thresholds(318, 356, [0, 340]));
        assert!(valid_thresholds(318, 356, [0, 0]));
        assert!(!valid_thresholds(318, 356, [317, 340]));
        assert!(!valid_thresholds(318, 356, [330, 357]));
        assert!(!valid_thresholds(318, 356, [340, 330]));
        assert!(!valid_thresholds(318, 356, [340, 340]));
    }
}
