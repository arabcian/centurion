//! Health → Advanced → Testing → WMI Events: the keys and switches that hotkey devices report ("Ideapad extra buttons",
//! "Video Bus", lid and power buttons).
//!
//! An input device that can type (letters, digits, keypad) or point is never opened, so this cannot see what is typed.
//! Plain reads: nothing is grabbed, the desktop still gets every event.

use serde_json::{json, Value};
use std::fs::{self, File, OpenOptions};
use std::os::fd::AsRawFd;
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;

// Linux input ABI (linux/input-event-codes.h).
const EV_SYN: u16 = 0;
const EV_KEY: u16 = 1;
const EV_MSC: u16 = 4;
const EV_SW: u16 = 5;
const SYN_DROPPED: u16 = 3;
const MSC_SCAN: u16 = 4;

/// Whether bit `n` is set in a sysfs capability bitmap: hexadecimal 64-bit words, the highest first.
fn bit(caps: &str, n: usize) -> bool {
    caps.split_whitespace().rev().nth(n / 64).and_then(|w| u64::from_str_radix(w, 16).ok()).is_some_and(|w| w >> (n % 64) & 1 == 1)
}

/// The name of a device that has keys or switches and can neither type nor point. Anything unreadable counts as a no.
fn hotkey_device(dev: &Path) -> Option<String> {
    let caps = |kind: &str| Some(fs::read_to_string(dev.join("capabilities").join(kind)).ok()?.trim().to_string());
    let (keys, switches) = (caps("key")?, caps("sw")?);
    let empty = |c: &str| c.split_whitespace().all(|w| w == "0");
    // KEY_1..KEY_SPACE without Esc, and the keypad.
    let types = (2..=57).chain(71..=83).any(|n| bit(&keys, n));
    if types || !empty(&caps("rel")?) || !empty(&caps("abs")?) || (empty(&keys) && empty(&switches)) { return None; }
    Some(fs::read_to_string(dev.join("name")).ok()?.trim().to_string())
}

fn open_all() -> Vec<(String, File)> {
    let nodes = fs::read_dir("/sys/class/input").into_iter().flatten().flatten();
    nodes.filter(|e| e.file_name().to_string_lossy().starts_with("event")).filter_map(|e| {
        let name = hotkey_device(&e.path().join("device"))?;
        let file = OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC)
            .open(Path::new("/dev/input").join(e.file_name())).ok()?;
        Some((name, file))
    }).take(32).collect()
}

/// One device's events as reply lines: key presses with the driver's scan code, and switch positions.
#[derive(Default)]
struct Decoder { scan: Option<i32>, dropped: bool }

impl Decoder {
    fn feed(&mut self, kind: u16, code: u16, value: i32) -> Option<Value> {
        match (kind, code) {
            (EV_SYN, SYN_DROPPED) => { self.dropped = true; return Some(json!({"gap": true})); }
            (EV_SYN, _) => *self = Self::default(),
            _ if self.dropped => {}
            (EV_MSC, MSC_SCAN) => self.scan = Some(value),
            (EV_KEY, _) if value == 1 => return Some(json!({"key": code, "scan": self.scan})),
            (EV_SW, _) => return Some(json!({"switch": code, "value": value})),
            _ => {}
        }
        None
    }
}

/// First the device names, then one line per event until stdin closes.
pub fn run() -> Value {
    if let Some(reply) = crate::unlock::refuse(&Value::Null) { return reply; }
    let mut devices: Vec<_> = open_all().into_iter().map(|(name, file)| (name, file, Decoder::default())).collect();
    if !crate::stream::emit_line(&json!({"devices": devices.iter().map(|d| &d.0).collect::<Vec<_>>()})) { return json!({"ok": true}); }
    loop {
        let mut fds = vec![libc::pollfd { fd: libc::STDIN_FILENO, events: libc::POLLIN, revents: 0 }];
        fds.extend(devices.iter().map(|d| libc::pollfd { fd: d.1.as_raw_fd(), events: libc::POLLIN, revents: 0 }));
        if unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, -1) } < 0 {
            if std::io::Error::last_os_error().kind() == std::io::ErrorKind::Interrupted { continue; }
            return json!({"ok": false, "error": "The input devices could not be watched"});
        }
        if fds[0].revents != 0 { return json!({"ok": true}); }
        let mut index = 0;
        let mut open = true;
        devices.retain_mut(|(name, file, decoder)| {
            index += 1;
            if fds[index].revents == 0 { return true; }
            loop {
                let mut event: libc::input_event = unsafe { std::mem::zeroed() };
                let size = std::mem::size_of_val(&event);
                let n = unsafe { libc::read(file.as_raw_fd(), (&mut event as *mut libc::input_event).cast(), size) };
                // A device that went away ends its own part only.
                if n < 0 { return std::io::Error::last_os_error().kind() == std::io::ErrorKind::WouldBlock; }
                if n as usize != size { return false; }
                if let Some(mut line) = decoder.feed(event.type_, event.code, event.value) {
                    line["device"] = json!(name);
                    open &= crate::stream::emit_line(&line);
                }
            }
        });
        if !open { return json!({"ok": true}); }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn devices_that_type_or_point_are_left_alone() {
        let root = std::env::temp_dir().join(format!("centurion-hotkeys-{}", std::process::id()));
        let device = |key: &str, rel: &str, abs: &str, sw: &str| {
            fs::create_dir_all(root.join("capabilities")).unwrap();
            for (kind, value) in [("key", key), ("rel", rel), ("abs", abs), ("sw", sw)] {
                fs::write(root.join("capabilities").join(kind), format!("{value}\n")).unwrap();
            }
            fs::write(root.join("name"), "Test\n").unwrap();
            hotkey_device(&root)
        };
        // KEY_PROG4 (203) and Esc; a lid switch without keys.
        assert_eq!(device("800 0 0 2", "0", "0", "200").as_deref(), Some("Test"));
        assert_eq!(device("2000000000000 0", "0", "0", "0").as_deref(), Some("Test")); // KEY_MUTE
        assert_eq!(device("0", "0", "0", "1").as_deref(), Some("Test"));
        // A PC keyboard, one letter, a keypad, a mouse, a touch device, and nothing at all.
        assert_eq!(device("402000000 3803078f800d001 feffffdfffefffff fffffffffffffffe", "0", "0", "0"), None);
        assert_eq!(device("40000000", "0", "0", "0"), None);
        assert_eq!(device("80", "0", "0", "0"), None);
        assert_eq!(device("200 0", "0", "0", "0"), None);
        assert_eq!(device("80 0", "0", "0", "0"), None);
        assert_eq!(device("70000 0 0 0 0", "903", "0", "0"), None);
        assert_eq!(device("800 0 0 0", "0", "3", "0"), None);
        assert_eq!(device("0", "0", "0", "0"), None);
        fs::remove_file(root.join("capabilities/abs")).unwrap();
        assert_eq!(hotkey_device(&root), None);
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn presses_carry_their_scan_code_and_an_overflow_is_a_gap() {
        let mut decoder = Decoder::default();
        // sparse-keymap: scan code, press, sync, release, sync.
        assert_eq!(decoder.feed(EV_MSC, MSC_SCAN, 0x13d), None);
        assert_eq!(decoder.feed(EV_KEY, 203, 1), Some(json!({"key": 203, "scan": 0x13d})));
        assert_eq!(decoder.feed(EV_SYN, 0, 0), None);
        assert_eq!(decoder.feed(EV_KEY, 203, 0), None);
        assert_eq!(decoder.feed(EV_KEY, 203, 2), None);
        assert_eq!(decoder.feed(EV_KEY, 148, 1), Some(json!({"key": 148, "scan": null})));
        assert_eq!(decoder.feed(EV_SW, 9, 0), Some(json!({"switch": 9, "value": 0})));
        assert_eq!(decoder.feed(EV_SYN, SYN_DROPPED, 0), Some(json!({"gap": true})));
        assert_eq!(decoder.feed(EV_KEY, 148, 1), None);
        decoder.feed(EV_SYN, 0, 0);
        assert!(decoder.feed(EV_KEY, 148, 1).is_some());
    }
}
