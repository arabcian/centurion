//! Wi-Fi power save: what it costs in latency.

use super::*;

/// What a probe measured: `lat` = how much shorter the answers are without power save (log-ratio against a
/// frame, + = better without; 0 = no difference the probe can tell); per state the typical answer and
/// the one 9 of 10 stay under (ms).
pub(super) struct WifiEffect { pub(super) lat: f64, pub(super) on: [f64; 2], pub(super) off: [f64; 2], sent: usize, lost: usize }

/// How long an answer is waited for; a lost one counts as this long.
const PING_WAIT_MS: f64 = 1000.0;
/// How long a restarted adapter may take to connect again.
const WIFI_BACK: Duration = Duration::from_secs(45);
/// Share of lost answers in a state above which the gateway or the radio link is no measure of power save.
const WIFI_MAX_LOSS: f64 = 0.10;
/// How far from zero a 95 % interval may reach and still show that power save makes no difference (log-ratio).
const WIFI_NONE: f64 = 0.1;
/// Blocks of one probe per four: off, on, on, off, so a slow drift hits both states alike.
fn wifi_block_on(b: usize) -> bool { b % 4 == 1 || b % 4 == 2 }

/// Typical and 90 % answer time of `v` (sorted here).
fn ping_levels(v: &mut [f64]) -> [f64; 2] {
    v.sort_by(|a, b| a.total_cmp(b));
    let at = |q: f64| v.get(((v.len() as f64 - 1.0) * q).round() as usize).copied().unwrap_or(f64::NAN);
    [at(0.5), at(0.9)]
}

/// The effect of a probe's blocks (power save on?, answer times). Neighbouring blocks are compared in pairs;
/// a 95 % interval that holds zero says "none" only when it is narrow, and nothing at all when it is wide.
pub(super) fn wifi_effect(blocks: &[(bool, Vec<Option<f64>>)]) -> Result<WifiEffect, String> {
    if blocks.len() < 8 { return Err(format!("only {} block(s) measured", blocks.len())); }
    let (mut all, mut sent, mut lost) = ([Vec::new(), Vec::new()], [0usize; 2], [0usize; 2]);
    let mut level = Vec::with_capacity(blocks.len());
    for (on, pings) in blocks {
        let i = usize::from(*on);
        sent[i] += pings.len();
        lost[i] += pings.iter().filter(|p| p.is_none()).count();
        let mut ms: Vec<f64> = pings.iter().map(|p| p.unwrap_or(PING_WAIT_MS)).collect();
        if ms.is_empty() { return Err("a block without pings".into()); }
        let frame = calib::FRAME_US / 1000.0;
        level.push(ping_levels(&mut ms).iter().map(|x| (x + frame).ln()).sum::<f64>() / 2.0);
        all[i].extend(ms);
    }
    for i in 0..2 {
        if sent[i] == 0 || lost[i] as f64 > WIFI_MAX_LOSS * sent[i] as f64 {
            return Err(format!("the gateway left {} of {} pings unanswered {} the sleep", lost[i], sent[i], if i == 1 { "with" } else { "without" }));
        }
    }
    let diffs: Vec<f64> = blocks.chunks_exact(2).zip(level.chunks_exact(2)).filter(|(b, _)| b[0].0 != b[1].0)
        .map(|(b, l)| if b[0].0 { l[0] - l[1] } else { l[1] - l[0] }).collect();
    let p = paired_stats(&diffs).ok_or("too few pairs of blocks")?;
    let lat = if p.lo > 0.0 || p.hi < 0.0 { p.mean.clamp(-1.0, 1.0) }
        else if p.lo >= -WIFI_NONE && p.hi <= WIFI_NONE { 0.0 }
        else { return Err("the answer times were too noisy to tell (keep the network idle, or measure longer with --secs)".into()) };
    let [mut off, mut on] = all;
    Ok(WifiEffect { lat, on: ping_levels(&mut on), off: ping_levels(&mut off), sent: sent[0] + sent[1], lost: lost[0] + lost[1] })
}

pub(super) const WIFI_PS: &str = "net.wifi_power_save";

/// What makes a changed setting count: nothing more, a new start of the interface (it connects again), or of the driver.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) enum WifiRestart { No, Interface, Driver }

/// The two values a probe compares, [sleep off, sleep on], and what makes them count. `adapter` as `bench::wifi_adapter`
/// names it: driver, and on PCI the model.
pub(super) fn wifi_states(key: &str, adapter: &str, live: &str) -> Result<([String; 2], WifiRestart), String> {
    let (driver, pci) = (adapter.split(' ').next().unwrap_or(""), adapter.contains(' '));
    let two = |off: &str, on: &str| [off.to_owned(), on.to_owned()];
    match key {
        WIFI_PS => Ok((two("0", "1"), WifiRestart::No)),
        "net.rtw88_no_deep_sleep" if driver.starts_with("rtw_") => Ok((two("1", "0"), WifiRestart::Interface)),
        // The driver has this sleep on PCI cards only, and settles it once, when it takes the card over.
        "net.rtw89_no_sleep" if driver.starts_with("rtw89_") && pci => Ok((two("1", "0"), WifiRestart::Driver)),
        "net.iwlwifi_uapsd" if driver == "iwlwifi" => {
            // Bit 0: not towards an access point. The other bit is about direct links and stays as it is.
            let bits: u8 = live.parse().ok().filter(|b| *b <= 3).ok_or("its live value cannot be read")?;
            Ok((two(&(bits | 1).to_string(), &(bits & !1).to_string()), WifiRestart::Interface))
        }
        k if calib::WIFI_KEYS.contains(&k) => Err(format!("{k} does nothing for this adapter ({adapter})")),
        k => Err(format!("{k} is no Wi-Fi sleep setting (one of {})", calib::WIFI_KEYS.join(", "))),
    }
}

/// Starts the interface, or the driver on its card, again. The network manager connects as it does after a wake-up.
fn wifi_restart(iface: &str, how: WifiRestart, card: &std::path::Path, driver: &std::path::Path) -> Result<(), String> {
    match how {
        WifiRestart::No => Ok(()),
        WifiRestart::Interface => {
            bench::set_link_up(iface, false)?;
            std::thread::sleep(Duration::from_millis(500));
            bench::set_link_up(iface, true)
        }
        WifiRestart::Driver => {
            let id = card.file_name().and_then(|n| n.to_str()).ok_or("no device name")?;
            let bound = || card.join("driver").exists();
            if bound() { std::fs::write(driver.join("unbind"), id).map_err(|e| format!("{id}: cannot let go of the driver: {e}"))?; }
            for _ in 0..3 {
                std::thread::sleep(Duration::from_millis(500));
                let _ = std::fs::write(driver.join("bind"), id);
                if bound() { return Ok(()); }
            }
            Err(format!("{id}: the driver did not take the card back; Wi-Fi returns with the next start of the computer"))
        }
    }
}

/// The adapter a probe restarts. A process killed between "off" and "on" leaves no Wi-Fi behind, so this is written
/// before the first restart and removed after the last one, with the original setting back in place.
#[derive(Clone, Debug, PartialEq)]
pub(super) struct WifiCard { pub(super) iface: String, pub(super) how: WifiRestart, pub(super) card: PathBuf, pub(super) driver: PathBuf }

impl WifiCard {
    pub(super) fn encode(&self) -> String {
        json!({"iface": self.iface, "restart": if self.how == WifiRestart::Driver { "driver" } else { "interface" }, "card": self.card, "driver": self.driver}).to_string()
    }
    pub(super) fn decode(text: &str) -> Option<WifiCard> {
        let v: Value = serde_json::from_str(text).ok()?;
        let path = |k: &str, root: &str| v[k].as_str().map(PathBuf::from)
            .filter(|p| p.starts_with(root) && p.components().all(|c| c != std::path::Component::ParentDir));
        Some(WifiCard {
            iface: v["iface"].as_str().filter(|i| !i.is_empty() && !i.contains('/') && *i != "." && *i != "..")?.to_owned(),
            how: match v["restart"].as_str()? { "driver" => WifiRestart::Driver, "interface" => WifiRestart::Interface, _ => return None },
            card: path("card", "/sys/devices")?, driver: path("driver", "/sys/bus")?,
        })
    }
    /// Starts the adapter again. One that was taken out meanwhile has nothing to go back to; a name that
    /// belongs to another adapter by now is left alone.
    pub(super) fn back(&self, restart: impl FnOnce(&WifiCard) -> Result<(), String>) -> Result<(), String> {
        if !self.card.exists() { return Ok(()); }
        if self.how == WifiRestart::Interface && !self.card.join("net").join(&self.iface).exists() {
            return Err(format!("{}: the Wi-Fi interface is gone from its adapter", self.iface));
        }
        restart(self)
    }
}

/// Brings back the adapter of an unfinished probe; nothing to do without a record.
pub(super) fn wifi_back() -> Result<(), String> {
    if !centurion_helpers::calctx::recovery_exists(WIFI_JOURNAL) { return Ok(()); }
    let w = centurion_helpers::read_root_file(WIFI_JOURNAL, 4096).as_deref().and_then(WifiCard::decode).ok_or("Wi-Fi journal unreadable; retained")?;
    w.back(|w| wifi_restart(&w.iface, w.how, &w.card, &w.driver))?;
    std::fs::remove_file(WIFI_JOURNAL).map_err(|e| format!("Wi-Fi journal: {e}"))
}

/// `--wifi-probe`: 802.11 power save off and on in 15 s blocks, while the local gateway (and nothing else) is
/// pinged about twice a second: what a packet after a quiet moment waits for the radio. Autotune takes it in place
/// of its estimate. The setting goes back whatever happens; the network's name and addresses are not stored.
/// With one of `calib::WIFI_KEYS` the same for the adapter's own sleep, which needs a new connection at every change.
pub(super) fn wifi_main(cal: &mut Calibration, secs: u64, key: &str) -> Result<(), String> {
    let t = tune::find(WIFI_PS).ok_or("no Wi-Fi power save setting")?;
    let row = tune::find(key).ok_or_else(|| format!("{key}: no such setting"))?;
    if tune::wireless_pm_locked() { return Err("the wireless power management switch holds power save off: turn the switch off first".into()); }
    let live = tune::current(t).ok_or("power save cannot be read (is iw installed, and Wi-Fi on?)")?;
    if live != "0" && live != "1" { return Err("the Wi-Fi interfaces differ in power save: set one value first".into()); }
    if key != WIFI_PS && live != "1" { return Err("Wi-Fi power save is off, and the adapter sleeps only while it is on: turn it on first".into()); }
    let route = || std::fs::read_to_string("/proc/net/route").ok().and_then(|r| bench::wireless_gateway(&r, &bench::is_wireless));
    let (iface, gw) = route().ok_or("no IPv4 gateway behind a Wi-Fi interface: connect to a Wi-Fi network first")?;
    let adapter = bench::wifi_adapter(&iface).ok_or("the Wi-Fi adapter's driver cannot be read")?;
    let (values, restart) = wifi_states(key, &adapter, &tune::current(row).ok_or_else(|| format!("{key} is not on this machine"))?)?;
    let card = std::fs::canonicalize(format!("/sys/class/net/{iface}/device")).map_err(|e| format!("{iface}: {e}"))?;
    let driver = std::fs::canonicalize(card.join("driver")).map_err(|e| format!("{iface}: {e}"))?;
    // Counts every loss and return of the link: a reconnect in between compares two different links.
    let link = || std::fs::read_to_string(format!("/sys/class/net/{iface}/carrier_changes")).ok();
    let mut link0 = link();
    let wait = Duration::from_millis(PING_WAIT_MS as u64);
    let mut pinger = bench::Pinger::new(&iface, gw)?;
    if (0..5).filter(|_| pinger.ping(wait).is_some()).count() < 3 { return Err("the gateway does not answer pings: nothing can be measured on this network".into()); }
    let n = ((secs / 15).max(8) / 4 * 4) as usize;
    eprintln!("wifi: {n} blocks of 15 s, {} off / on alternating on {iface}; only the gateway is pinged. Leave the network idle", if key == WIFI_PS { "power save" } else { "the adapter's sleep" });
    if restart != WifiRestart::No { eprintln!("wifi: the connection drops for some seconds at every change, {} times in all", n / 2 + 2); }
    let connected = || -> Option<bench::Pinger> {
        let t0 = Instant::now();
        while t0.elapsed() < WIFI_BACK && !STOP.load(Ordering::SeqCst) {
            std::thread::sleep(Duration::from_millis(500));
            if route() != Some((iface.clone(), gw)) { continue; }
            if let Some(p) = bench::Pinger::new(&iface, gw).ok().and_then(|mut p| p.ping(wait).map(|_| p)) { return Some(p); }
        }
        None
    };
    // The value the adapter runs with; what it started with is not known.
    let mut running: Option<&str> = None;
    let mut rng = Rng::new(now());
    let mut j = Journal::default();
    let mut blocks = Vec::with_capacity(n);
    let mut failed = None;
    for b in 0..n {
        if STOP.load(Ordering::SeqCst) { failed = Some("interrupted: nothing stored".to_owned()); break; }
        let (on, t0) = (wifi_block_on(b), Instant::now());
        let v = values[usize::from(on)].as_str();
        if let Err(e) = j.set(key, v) { failed = Some(format!("{key}: {e}")); break; }
        let mut t0 = t0;
        if restart != WifiRestart::No && running != Some(v) {
            if running.is_none() {
                let w = WifiCard { iface: iface.clone(), how: restart, card: card.clone(), driver: driver.clone() };
                if let Err(e) = centurion_helpers::write_root_file(WIFI_JOURNAL, w.encode().as_bytes()) { failed = Some(e); break; }
            }
            running = Some(v);
            if let Err(e) = wifi_restart(&iface, restart, &card, &driver) { failed = Some(e); break; }
            let Some(p) = connected() else { failed = Some(format!("Wi-Fi did not connect again within {} s: nothing stored", WIFI_BACK.as_secs())); break };
            pinger = p;
            link0 = link();
            t0 = Instant::now();
        }
        std::thread::sleep(Duration::from_secs(2));
        let mut pings = Vec::new();
        while t0.elapsed() < Duration::from_secs(15) && !STOP.load(Ordering::SeqCst) {
            pings.push(pinger.ping(wait));
            // Uneven gaps: an even one could always meet the same point between two beacons.
            std::thread::sleep(Duration::from_millis(400 + (rng.unit() * 200.0) as u64));
        }
        if tune::current(row).as_deref() != Some(v) || (key != WIFI_PS && tune::current(t).as_deref() != Some("1")) {
            failed = Some("another program changed power save during the probe: nothing stored".into()); break;
        }
        if link() != link0 || route().as_ref() != Some(&(iface.clone(), gw)) { failed = Some("the Wi-Fi connection changed during the probe: nothing stored".into()); break; }
        blocks.push((on, pings));
        eprint!("\r  block {}/{n}", b + 1);
    }
    eprintln!();
    let errs = j.restore();
    // The adapter still runs with the last value tried.
    let back = wifi_back();
    if !errs.is_empty() { return Err(format!("restoration incomplete: {}", errs.join("; "))); }
    back?;
    if let Some(e) = failed { return Err(e); }
    if STOP.load(Ordering::SeqCst) { return Err("interrupted: nothing stored".into()); }
    let e = wifi_effect(&blocks).map_err(|e| format!("{e}: nothing stored"))?;
    println!("gateway answers, typical / 9 of 10 within: with the sleep {:.1} / {:.1} ms, without {:.1} / {:.1} ms ({} pings, {} lost)", e.on[0], e.on[1], e.off[0], e.off[1], e.sent, e.lost);
    println!("{}", if e.lat > 0.0 { "the sleep makes the first packet after a quiet moment wait; autotune weighs that against the radio's power (an estimate)" }
             else if e.lat < 0.0 { "answers were faster with the sleep on" } else { "no difference this probe can tell" });
    let mut found = json!({"adapter": adapter, "lat": round3(e.lat), "on_ms": e.on.map(round3), "off_ms": e.off.map(round3), "sent": e.sent, "lost": e.lost, "t": now()});
    if key == WIFI_PS { cal.wifi = Some(found); } else {
        found["awake"] = json!(values[0]);
        found["asleep"] = json!(values[1]);
        cal.wifi_rows.insert(key.to_owned(), found);
    }
    save(cal)
}
