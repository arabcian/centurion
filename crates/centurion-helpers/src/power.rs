//! Power source of the machine, shared by every tool.

use std::time::{Duration, Instant};

use std::ffi::OsString;
use std::path::Path;

const SUPPLIES: &str = "/sys/class/power_supply";

// A missing optional attribute is distinct from an EC read failure.
fn read(dir: &Path, attr: &str) -> Result<Option<String>, ()> {
    match std::fs::read_to_string(dir.join(attr)) {
        Ok(s) if s.trim().is_empty() => Err(()),
        Ok(s) => Ok(Some(s.trim().to_owned())),
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(_) => Err(()),
    }
}

#[derive(PartialEq)]
enum Supply { Mains, Usb, Battery }

fn supply(dir: &Path) -> Result<Option<Supply>, ()> {
    if read(dir, "scope")?.as_deref() == Some("Device") { return Ok(None); }
    Ok(match read(dir, "type")?.as_deref() {
        Some("Mains") => Some(Supply::Mains),
        Some("USB") => Some(Supply::Usb),
        Some("Battery") if read(dir, "present")?.as_deref() != Some("0") => Some(Supply::Battery),
        _ => None,
    })
}

pub(crate) fn system_battery(dir: &Path) -> bool {
    supply(dir) == Ok(Some(Supply::Battery))
}

fn usb_label(dir: &Path) -> String {
    let num = |f: &str| read(dir, f).ok().flatten()?.parse::<f64>().ok().filter(|v| *v > 0.0);
    let watts = num("voltage_max").or_else(|| num("voltage_now")).zip(num("current_max")).map(|(v, i)| v * i / 1e12);
    match watts.filter(|w| (5.0..=500.0).contains(w)) {
        Some(w) => format!("usb-c {} W", ((w / 5.0).round() * 5.0) as u32),
        None => "usb-c".to_owned(),
    }
}

#[derive(PartialEq)]
enum Detail { Source, Inventory, Adapter, Capacities }

#[derive(Default)]
struct Snapshot {
    ac: Option<bool>,
    battery: bool,
    adapter: Option<String>,
    capacities: Vec<(OsString, u8)>,
}

// One directory pass per caller. Polling can stop at the first online
// charger, while inventory and export must visit the remaining batteries.
fn scan(root: &Path, detail: Detail) -> Snapshot {
    let mut result = Snapshot::default();
    let Ok(entries) = std::fs::read_dir(root) else { return result };
    let (mut charger, mut discharging) = (false, false);
    let (mut supply_error, mut battery_error) = (false, false);
    for entry in entries {
        let Ok(entry) = entry else { supply_error = true; continue };
        let dir = entry.path();
        match supply(&dir) {
            Err(()) => supply_error = true,
            Ok(None) => {}
            Ok(Some(Supply::Battery)) => {
                result.battery = true;
                if detail == Detail::Capacities {
                    if let Some(percent) = read(&dir, "capacity").ok().flatten()
                        .and_then(|v| v.parse::<u8>().ok()).filter(|v| *v <= 100) {
                        result.capacities.push((entry.file_name(), percent));
                    }
                }
                if !charger {
                    match read(&dir, "status") {
                        Ok(Some(v)) if v != "Unknown" => discharging |= v == "Discharging",
                        _ => battery_error = true,
                    }
                }
            }
            Ok(Some(kind)) => {
                charger = true;
                match read(&dir, "online") {
                    Ok(Some(v)) if v == "1" => {
                        result.ac = Some(true);
                        if detail == Detail::Source { return result; }
                        if detail == Detail::Adapter && kind == Supply::Usb {
                            result.adapter = Some(usb_label(&dir));
                            return result;
                        }
                    }
                    Ok(Some(v)) if v == "0" => {}
                    _ => supply_error = true,
                }
            }
        }
    }
    if result.ac.is_none() && !supply_error {
        if charger { result.ac = Some(false); }
        else if result.battery && !battery_error { result.ac = Some(!discharging); }
    }
    result
}

/// Online mains or USB-PD takes precedence over battery discharge under load.
/// Without usable evidence the caller keeps its last known power source.
pub fn on_ac() -> Option<bool> { scan(Path::new(SUPPLIES), Detail::Source).ac }

pub(crate) fn inventory() -> (Option<bool>, bool) {
    let s = scan(Path::new(SUPPLIES), Detail::Inventory);
    (s.ac, s.battery)
}

/// Firmware power limits can depend on the negotiated USB-PD wattage.
pub(crate) fn adapter_context() -> (Option<bool>, Option<String>) {
    let s = scan(Path::new(SUPPLIES), Detail::Adapter);
    (s.ac, s.adapter)
}

pub fn usb_pd_source() -> Option<String> { adapter_context().1 }

/// Battery percentages in stable device order for the headless exporter.
pub fn source_and_capacities() -> (Option<bool>, Vec<(OsString, u8)>) {
    let mut s = scan(Path::new(SUPPLIES), Detail::Capacities);
    s.capacities.sort();
    (s.ac, s.capacities)
}

/// on_ac() that rides out a busy EC: a few tries, 200 ms apart, before giving up.
pub fn on_ac_settled() -> Option<bool> {
    for i in 0..5 {
        if let Some(v) = on_ac() { return Some(v); }
        if i < 4 { std::thread::sleep(std::time::Duration::from_millis(200)); }
    }
    None
}

/// Debounce times, same as the GUI's SceneEngine: going to battery waits longer (a USB-C PD hard
/// reset or a brick that browns out under load drops "online" for a couple of seconds).
pub const DEBOUNCE_TO_BATTERY: Duration = Duration::from_millis(4000);
pub const DEBOUNCE_TO_AC: Duration = Duration::from_millis(2000);

/// Debounced power source for a polling loop. An unreadable source keeps the last known one;
/// a change must hold continuously for the debounce time before it is reported.
pub struct Source { ac: bool, candidate: Option<(bool, Instant)> }

impl Source {
    /// `fallback`: what to assume while the source has never been readable (no supplies at all = a desktop).
    pub fn new(fallback: bool) -> Source { Source { ac: on_ac_settled().unwrap_or(fallback), candidate: None } }
    pub fn ac(&self) -> bool { self.ac }
    /// Feeds one reading; returns the (debounced) source.
    pub fn feed(&mut self, now: Option<bool>, at: Instant) -> bool {
        match now {
            None => {}                                   // cannot tell: no change, the candidate keeps waiting
            Some(v) if v == self.ac => self.candidate = None,
            Some(v) => match self.candidate {
                Some((c, since)) if c == v => {
                    let need = if v { DEBOUNCE_TO_AC } else { DEBOUNCE_TO_BATTERY };
                    if at.duration_since(since) >= need { self.ac = v; self.candidate = None; }
                }
                _ => self.candidate = Some((v, at)),
            },
        }
        self.ac
    }
    pub fn poll(&mut self) -> bool { self.feed(on_ac(), Instant::now()) }
    /// Time until a pending change could be committed (poll again then), if one is pending.
    pub fn pending(&self) -> Option<Duration> {
        let (v, since) = self.candidate?;
        let need = if v { DEBOUNCE_TO_AC } else { DEBOUNCE_TO_BATTERY };
        Some(need.saturating_sub(since.elapsed()))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn supply_snapshot_respects_scope_presence_and_charger_priority() {
        let root = std::env::temp_dir().join(format!("centurion-supply-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let set = |name: &str, attrs: &[(&str, &str)]| {
            let dir = root.join(name);
            std::fs::create_dir_all(&dir).unwrap();
            for (attr, value) in attrs { std::fs::write(dir.join(attr), value).unwrap(); }
        };
        set("mouse", &[("type", "Battery"), ("scope", "Device"), ("capacity", "98")]);
        set("empty", &[("type", "Battery"), ("present", "0"), ("capacity", "0")]);
        assert!(!scan(&root, Detail::Inventory).battery);
        assert_eq!(scan(&root, Detail::Source).ac, None);
        set("BAT0", &[("type", "Battery"), ("status", "Unknown"), ("capacity", "57")]);
        assert_eq!(scan(&root, Detail::Source).ac, None);
        set("BAT0", &[("status", "Discharging")]);
        assert_eq!(scan(&root, Detail::Source).ac, Some(false));
        set("AC", &[("type", "Mains"), ("online", "")]);
        assert_eq!(scan(&root, Detail::Source).ac, None);
        set("PD", &[("type", "USB"), ("online", "1"), ("voltage_now", "20000000"), ("current_max", "3250000")]);
        let s = scan(&root, Detail::Adapter);
        assert_eq!(s.ac, Some(true));
        assert_eq!(s.adapter.as_deref(), Some("usb-c 65 W"));
        assert!(s.capacities.is_empty());
        let s = scan(&root, Detail::Capacities);
        assert_eq!(s.ac, Some(true));
        assert_eq!(s.capacities, vec![(OsString::from("BAT0"), 57)]);
        set("AC", &[("online", "0")]);
        set("PD", &[("online", "0")]);
        assert_eq!(scan(&root, Detail::Source).ac, Some(false));
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn debounce() {
        let t0 = Instant::now();
        let mut s = Source { ac: true, candidate: None };
        assert!(s.feed(Some(false), t0));                               // first battery reading: not yet
        assert!(s.feed(None, t0 + Duration::from_secs(1)));             // unreadable: nothing changes
        assert!(s.feed(Some(false), t0 + Duration::from_secs(3)));      // 3 s < 4 s
        assert!(!s.feed(Some(false), t0 + Duration::from_secs(5)));     // held long enough
        assert!(!s.feed(Some(true), t0 + Duration::from_secs(6)));
        assert!(!s.feed(Some(false), t0 + Duration::from_secs(7)));     // blip back: candidate dropped
        assert!(!s.feed(Some(true), t0 + Duration::from_secs(8)));
        assert!(s.feed(Some(true), t0 + Duration::from_secs(10)));      // 2 s on AC
    }
}
