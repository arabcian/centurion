//! legion-ec-sensors — root-only, read-only EC sensor stream for the Home tab.
//!
//! The embedded controller measures the dGPU temperature on its own (thermal
//! sensor on the board), so reading it does not go through the NVIDIA driver
//! and never wakes the GPU or resets its idle timer — unlike nvidia-smi/NVML.
//! Source: Lenovo WMI "Other Method" \_SB.GZFD.WMAE get (0x11), feature
//! 0x05050000 (GPUCurrentTemperature), via acpi_call — hence root.
//!
//! Started through pkexec while the Home tab is visible (read-only polkit
//! action, silent for the active local session); one JSON line every 2 s:
//!   {"gpu_temp_c": 47}        or {"gpu_temp_c": null} while the EC has no reading
//! plus, only where the firmware's capability list offers them and no hwmon
//! driver shows the fans already: "fans": {"cpu": rpm, "gpu": rpm, "pch": rpm, "sys2": rpm};
//! and every 30 s on AC "charger_weak": bool (the firmware's own "this adapter
//! cannot feed full power" verdict).
//!
//! The optional --camera-switch mode streams only the IdeaPad camera switch.
//! No stdin payload. Stops on stdin EOF (tab hidden), when stdout goes
//! away, or when the parent dies. A firmware without the feature → one
//! {"error": …} line and exit 1.

use centurion_helpers::legion_wmi;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::fd::AsRawFd;
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use std::time::Duration;

const INTERVAL: Duration = Duration::from_secs(2);

fn clock_ms(id: libc::clockid_t) -> Option<i64> {
    let mut t = libc::timespec { tv_sec: 0, tv_nsec: 0 };
    if unsafe { libc::clock_gettime(id, &mut t) } != 0 { return None; }
    Some(t.tv_sec as i64 * 1000 + t.tv_nsec as i64 / 1_000_000)
}

fn main() {
    centurion_helpers::init();
    if unsafe { libc::geteuid() } != 0 {
        eprintln!("legion-ec-sensors must run as root (via pkexec)");
        std::process::exit(1);
    }
    unsafe {
        libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM);
        if libc::getppid() == 1 { std::process::exit(0); }  // parent already gone
    }
    match std::env::args_os().skip(1).collect::<Vec<_>>().as_slice() {
        [] => {}
        [arg] if arg == "--camera-switch" => {
            if let Err(e) = camera_events() {
                eprintln!("camera switch: {e}");
                std::process::exit(1);
            }
            return;
        }
        _ => std::process::exit(2),
    }
    // stdin EOF = the tab was hidden.
    std::thread::spawn(|| {
        let mut b = [0u8; 64];
        while matches!(std::io::stdin().read(&mut b), Ok(n) if n > 0) {}
        std::process::exit(0);
    });
    let mut out = std::io::stdout().lock();
    // A single failed EC read (the EC is busy during a profile or limit change, or another
    // acpi_call user got in between) used to end the stream: the Home tab then showed no GPU
    // temperature for the rest of the session. Only a read that never worked, or MAX_FAILS
    // failures in a row, is treated as "this firmware cannot do it".
    const MAX_FAILS: u32 = 5;
    let (mut fails, mut worked) = (0u32, false);
    let fans = legion_wmi::ec_fans();
    let has_extras = !fans.is_empty();
    const CHARGER_EVERY: u32 = 15;  // x INTERVAL = 30 s
    let (mut tick, mut weak) = (0u32, None::<bool>);
    loop {
        let boot = clock_ms(libc::CLOCK_BOOTTIME);
        let mono = clock_ms(libc::CLOCK_MONOTONIC);
        let mut line = match legion_wmi::ec_gpu_temp() {
            Ok(t) => { fails = 0; worked = true; serde_json::json!({"gpu_temp_c": t}) }
            Err(e) => {
                fails += 1;
                // With other EC readings on offer the stream stays useful without a GPU temperature.
                if !has_extras && (!worked || fails >= MAX_FAILS) {
                    let _ = writeln!(out, "{}", serde_json::json!({"error": e}));
                    let _ = out.flush();
                    std::process::exit(1);
                }
                serde_json::json!({"gpu_temp_c": null})
            }
        };
        if has_extras {
            let m = legion_wmi::ec_fans_read(&fans);
            if !m.is_empty() { line["fans"] = serde_json::Value::Object(m); }
        }
        if tick % CHARGER_EVERY == 0 { weak = legion_wmi::charger_weak(); }
        tick = tick.wrapping_add(1);
        if let Some(w) = weak { line["charger_weak"] = serde_json::json!(w); }
        line["captured_boottime_ms"] = serde_json::json!(boot);
        line["suspend_offset_ms"] = serde_json::json!(boot.zip(mono).map(|(b, m)| b - m));
        if writeln!(out, "{line}").and_then(|_| out.flush()).is_err() { break; }
        std::thread::sleep(INTERVAL);
    }
}

// Linux input ABI: EV_SW / SW_CAMERA_LENS_COVER and EV_SYN / SYN_DROPPED.
const CAMERA_SWITCH: u16 = 0x09;
const SWITCH_EVENT: u16 = 0x05;

fn camera_events() -> io::Result<()> {
    let input = fs::read_dir("/sys/class/input")?
        .filter_map(Result::ok)
        .find_map(|entry| camera_input(&entry.path()))
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "IdeaPad camera switch input unavailable"))?;
    let mut out = io::stdout().lock();
    let mut fds = [
        libc::pollfd { fd: libc::STDIN_FILENO, events: libc::POLLIN, revents: 0 },
        libc::pollfd { fd: input.as_raw_fd(), events: libc::POLLIN, revents: 0 },
    ];
    let mut dropped = false;
    loop {
        if unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as _, -1) } < 0 {
            let err = io::Error::last_os_error();
            if err.kind() == io::ErrorKind::Interrupted { continue; }
            return Err(err);
        }
        if fds[0].revents != 0 || fds[1].revents & (libc::POLLERR | libc::POLLHUP | libc::POLLNVAL) != 0 {
            return Ok(());
        }
        if fds[1].revents & libc::POLLIN == 0 { continue; }
        let mut ev: libc::input_event = unsafe { std::mem::zeroed() };
        let size = std::mem::size_of_val(&ev);
        let n = unsafe { libc::read(input.as_raw_fd(), (&mut ev as *mut libc::input_event).cast(), size) };
        if n < 0 {
            let err = io::Error::last_os_error();
            if matches!(err.kind(), io::ErrorKind::Interrupted | io::ErrorKind::WouldBlock) { continue; }
            return Err(err);
        }
        if n as usize != size { return Ok(()); }
        // The driver supplies no trustworthy initial state. After an overflow wait for
        // the next actual movement rather than reporting the default switch bit.
        match (ev.type_, ev.code, ev.value) {
            (0, 3, _) => {
                dropped = true;
                writeln!(out, "{{\"camera_closed\":null}}")?;
                out.flush()?;
            }
            (0, 0, _) => dropped = false,
            (SWITCH_EVENT, CAMERA_SWITCH, value @ (0 | 1)) if !dropped => {
                writeln!(out, "{{\"camera_closed\":{}}}", value == 1)?;
                out.flush()?;
            }
            _ => {}
        }
    }
}

fn camera_input(sys: &Path) -> Option<File> {
    use std::os::unix::fs::{FileTypeExt, MetadataExt};

    let name = sys.file_name()?.to_str()?;
    let index = name.strip_prefix("event")?;
    if index.is_empty() || !index.bytes().all(|b| b.is_ascii_digit()) { return None; }
    let dev = sys.join("device").canonicalize().ok()?;
    if !dev.starts_with("/sys/devices")
        || !dev.ancestors().any(|p| p.file_name().is_some_and(|n| n == "VPC2004:00"))
        || fs::read_to_string(dev.join("name")).ok()?.trim() != "Ideapad extra buttons" {
        return None;
    }
    let sw = fs::read_to_string(dev.join("capabilities/sw")).ok()?;
    let mask = u64::from_str_radix(sw.split_whitespace().last()?, 16).ok()?;
    if mask & (1 << CAMERA_SWITCH) == 0 { return None; }
    let number = fs::read_to_string(sys.join("dev")).ok()?;
    let (major, minor) = number.trim().split_once(':')?;
    let expected = libc::makedev(major.parse().ok()?, minor.parse().ok()?);
    let input = OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC)
        .open(Path::new("/dev/input").join(name)).ok()?;
    let meta = input.metadata().ok()?;
    (meta.file_type().is_char_device() && meta.rdev() == expected).then_some(input)
}
