//! AMD XDNA NPU through the mainline `amdxdna` driver: what it reports, and the firmware's power mode.
//!
//! There is no clock or voltage control to offer: the driver only passes one of five modes to the firmware. Reading
//! needs access to /dev/accel/accelN (usually the `render` group); setting the mode is refused without root.
//! The ioctls are those of the kernel's drm/amdxdna_accel.h, worked out by ZenSMU's ops/npu.rs (MIT, see NOTICE).

use serde_json::{json, Value};
use std::io::{Error, ErrorKind};
use std::os::fd::AsRawFd;
use std::path::{Path, PathBuf};

pub const MODES: &[&str] = &["default", "low", "medium", "high", "turbo"];

const GET_INFO: libc::c_ulong = 0xC010_6447;
const SET_STATE: libc::c_ulong = 0xC010_6448;
const AIE_METADATA: u32 = 1;
const CLOCKS: u32 = 3;
const SENSORS: u32 = 4;
const FIRMWARE: u32 = 8;
const POWER_MODE: u32 = 9;
const RESOURCES: u32 = 12;
const SET_POWER_MODE: u32 = 0;

/// `struct amdxdna_drm_get_info` and `amdxdna_drm_set_state` have the same layout.
#[repr(C)]
struct Request { param: u32, buffer_size: u32, buffer: u64 }

/// Every accel device bound to amdxdna, as its /sys/class/accel/accelN path.
pub fn devices() -> Vec<PathBuf> { devices_in(Path::new("/sys/class/accel")) }

fn devices_in(class: &Path) -> Vec<PathBuf> {
    let mut found: Vec<PathBuf> = std::fs::read_dir(class).into_iter().flatten().flatten().map(|e| e.path())
        .filter(|p| node(p).is_some() && std::fs::read_link(p.join("device/driver")).is_ok_and(|d| d.ends_with("amdxdna")))
        .collect();
    found.sort();
    found
}

/// /dev/accel/accelN of a /sys/class/accel/accelN path; None for any other name.
fn node(dev: &Path) -> Option<PathBuf> {
    let name = dev.file_name()?.to_str()?;
    let n = name.strip_prefix("accel")?;
    ((1..=3).contains(&n.len()) && n.bytes().all(|b| b.is_ascii_digit())).then(|| Path::new("/dev/accel").join(name))
}

fn open(dev: &Path) -> std::io::Result<std::fs::File> {
    let node = node(dev).ok_or_else(|| Error::from(ErrorKind::InvalidInput))?;
    std::fs::OpenOptions::new().read(true).write(true).open(node)
}

fn ioctl(f: &std::fs::File, op: libc::c_ulong, param: u32, buf: &mut [u8]) -> std::io::Result<()> {
    let mut r = Request { param, buffer_size: buf.len() as u32, buffer: buf.as_mut_ptr() as u64 };
    // SAFETY: `r` has the kernel's layout and points at `buffer_size` writable bytes that outlive the call.
    if unsafe { libc::ioctl(f.as_raw_fd(), op, &mut r) } < 0 { return Err(Error::last_os_error()); }
    Ok(())
}

fn info<const N: usize>(f: &std::fs::File, param: u32) -> std::io::Result<[u8; N]> {
    let mut buf = [0u8; N];
    ioctl(f, GET_INFO, param, &mut buf).map(|()| buf)
}

pub fn mode(dev: &Path) -> std::io::Result<&'static str> {
    let raw = info::<8>(&open(dev)?, POWER_MODE)?[0];
    MODES.get(usize::from(raw)).copied().ok_or_else(|| Error::from(ErrorKind::InvalidData))
}

pub fn set_mode(dev: &Path, value: &str) -> Result<(), String> {
    let raw = MODES.iter().position(|m| *m == value).ok_or_else(|| format!("'{value}' is not an NPU power mode"))?;
    if !devices().iter().any(|d| d == dev) { return Err(format!("{}: not an amdxdna device", dev.display())); }
    let fail = |e: Error| format!("{}: {e}", dev.display());
    let mut buf = [0u8; 8];
    buf[0] = raw as u8;
    ioctl(&open(dev).map_err(fail)?, SET_STATE, SET_POWER_MODE, &mut buf).map_err(fail)?;
    match mode(dev).map_err(fail)? {
        now if now == value => Ok(()),
        now => Err(format!("{}: the NPU stayed at '{now}'", dev.display())),
    }
}

fn u32_at(b: &[u8], at: usize) -> u32 { u32::from_le_bytes(b[at..at + 4].try_into().unwrap()) }
fn u16_at(b: &[u8], at: usize) -> u16 { u16::from_le_bytes(b[at..at + 2].try_into().unwrap()) }
fn u64_at(b: &[u8], at: usize) -> u64 { u64::from_le_bytes(b[at..at + 8].try_into().unwrap()) }

/// `struct amdxdna_drm_query_sensor`: watts of a power sensor.
fn watts(s: &[u8; 168]) -> Option<f64> {
    const TYPE_POWER: u8 = 0;
    let w = f64::from(u32_at(s, 64)) * 10f64.powi(i32::from(s[160] as i8));
    // An empty reply also has type 0: the units string tells it from a sensor.
    (s[161] == TYPE_POWER && s[144] != 0 && w <= 500.0).then(|| (w * 100.0).round() / 100.0)
}

/// What the device reports, for display; a value the driver does not give is left out.
pub fn describe(dev: &Path) -> Value {
    let mut out = json!({});
    if let Ok(v) = crate::read_trimmed(&dev.join("device/vbnv")) { out["name"] = json!(v); }
    if let Ok(v) = crate::read_trimmed(&dev.join("device/fw_version")) { out["firmware"] = json!(v); }
    let Ok(f) = open(dev) else { return out };
    if let Ok(b) = info::<16>(&f, FIRMWARE) {
        if b.iter().any(|&x| x != 0) {
            out["firmware"] = json!(format!("{}.{}.{}.{}", u32_at(&b, 0), u32_at(&b, 4), u32_at(&b, 8), u32_at(&b, 12)));
        }
    }
    if let Ok(b) = info::<64>(&f, AIE_METADATA) { out["columns"] = json!(u16_at(&b, 4)); out["rows"] = json!(u16_at(&b, 6)); }
    if let Ok(b) = info::<48>(&f, CLOCKS) { out["npu_mhz"] = json!(u32_at(&b, 16)); out["h_mhz"] = json!(u32_at(&b, 40)); }
    if let Some(w) = info::<168>(&f, SENSORS).ok().and_then(|b| watts(&b)) { out["watts"] = json!(w); }
    if let Ok(b) = info::<40>(&f, RESOURCES) {
        for (key, at) in [("tops_max", 8), ("tasks_max", 16), ("tops", 24), ("tasks", 32)] { out[key] = json!(u64_at(&b, at)); }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_devices_of_the_amdxdna_driver() {
        let dir = std::env::temp_dir().join(format!("centurion-npu-{}", std::process::id()));
        for (name, driver) in [("accel0", "habanalabs"), ("accel1", "amdxdna"), ("accelx", "amdxdna")] {
            let d = dir.join(name).join("device");
            std::fs::create_dir_all(&d).unwrap();
            std::os::unix::fs::symlink(format!("/sys/bus/pci/drivers/{driver}"), d.join("driver")).unwrap();
        }
        let found = devices_in(&dir);
        std::fs::remove_dir_all(&dir).unwrap();
        assert_eq!(found, vec![dir.join("accel1")]);
        assert_eq!(node(&found[0]).unwrap(), Path::new("/dev/accel/accel1"));
    }

    #[test]
    fn sensor_units_and_an_empty_reply() {
        let mut s = [0u8; 168];
        assert_eq!(watts(&s), None);
        s[64..68].copy_from_slice(&4500u32.to_le_bytes());
        s[144] = b'm';
        s[160] = -3i8 as u8;
        assert_eq!(watts(&s), Some(4.5));
        s[161] = 1;
        assert_eq!(watts(&s), None);
    }

    #[test]
    fn unknown_modes_and_paths_are_refused() {
        assert_eq!(std::mem::size_of::<Request>(), 16);
        assert!(set_mode(Path::new("/sys/class/accel/accel0"), "max").is_err());
        assert!(set_mode(Path::new("/sys/class/net/eth0"), "turbo").is_err());
    }
}
