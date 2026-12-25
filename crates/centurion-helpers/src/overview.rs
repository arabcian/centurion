//! Health → Overview, the Home / tray badge, and the dGPU usage view.
//!
//! Every card is decided here from the files the other Health pages keep (health.log, the boot
//! record, battery.json, cooling.json, smart.json, the sleep log, the Backup folders, dgpu.json). Read-only,
//! run as the user, asked for only when the Overview page is shown, once at start-up for the badge,
//! and after a new kernel fault. The GUI words the cards (its texts are translated); this module
//! returns levels and numbers only.
//!
//! Levels: -1 no data yet, 0 ok, 1 attention, 2 problem.
//!
//! stdin:  {"op":"overview", "battery": bool, "dgpu": bool, "backup_dirs": ["/abs/dir", …], "kernel_seen"?: epoch, "unclean_seen"?: epoch}
//! stdout: {"ok": true, "cards": [{"id", "level", …}], "worst": n}
//! stdin:  {"op":"dgpu_usage"}
//! stdout: {"ok": true, "today": {"awake_pct", "hours"}, "wakes": [{"t", "holders"}], "power": {…}}

use crate::cooling::{self, Level};
use crate::stability;
use serde_json::{json, Value};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

pub const NODATA: i64 = -1;
pub const OK: i64 = 0;
pub const WARN: i64 = 1;
pub const BAD: i64 = 2;

const DAY: i64 = 86_400;
const WEEK: i64 = 7 * DAY;
const MONTH: i64 = 30 * DAY;
/// A log is read from its end; this much is more than a week of kernel faults.
const TAIL_BYTES: u64 = 2 << 20;
const JSON_MAX: u64 = 4 << 20;
/// Battery health (full ÷ design capacity) thresholds, in percent.
const BATTERY_OK_PCT: f64 = 80.0;
const BATTERY_WARN_PCT: f64 = 70.0;
/// Backup age thresholds, in days.
const BACKUP_OK_DAYS: i64 = 7;
const BACKUP_WARN_DAYS: i64 = 30;
/// Unexpected shutdowns in the last 30 days: one or two need a look, three or more is a problem.
const DIRTY_WARN: u64 = 1;
const DIRTY_BAD: u64 = 3;
/// Share of battery time the dGPU spent awake, in percent.
const DGPU_WARN_AWAKE_PCT: f64 = 20.0;
/// A sleep that drains faster than this (% per hour) is a warning: the Sleep page's own threshold.
const SLEEP_WARN_PCT_H: f64 = 2.0;
/// Shorter sleeps say nothing about drain (the Sleep page's rule).
const SLEEP_MIN_H: f64 = 0.25;
/// dGPU awake and asleep power are compared only once both sides have this much battery time.
pub const POWER_MIN_SEC: f64 = 1800.0;
/// Wake-ups kept in dgpu.json and shown on the page (newest first).
pub const WAKES_SHOWN: usize = 20;
/// A drive counts while it has a SMART sample this recent: an unplugged or replaced drive leaves the card,
/// and a record nobody refreshed for a month is "no data", not "normal".
const DISK_FRESH_DAYS: i64 = 30;
/// Life used (NVMe "percentage used") from which a drive is worth a look: the Drive health page's line.
const DISK_WORN_PCT: f64 = 80.0;

// ── time ─────────────────────────────────────────────────────────────────────

/// Unix seconds and the local UTC offset in seconds.
pub fn local_clock() -> (i64, i64) {
    let now = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64);
    let t = now as libc::time_t;
    let mut tm: libc::tm = unsafe { std::mem::zeroed() };
    unsafe { libc::localtime_r(&t, &mut tm) };
    // tm_gmtoff is c_long, which can be narrower than i64.
    #[allow(clippy::unnecessary_cast)]
    let offset = tm.tm_gmtoff as i64;
    (now, offset)
}

/// Local calendar date "YYYY-MM-DD" of a unix time.
pub fn ymd(epoch: i64, offset: i64) -> String {
    let (y, m, d) = civil_from_days((epoch + offset).div_euclid(DAY));
    format!("{y:04}-{m:02}-{d:02}")
}

/// Hinnant's days_from_civil: days since 1970-01-01.
fn days_from_civil(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let mp = (m + 9) % 12;
    let doy = (153 * mp + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146_097 + doe - 719_468
}

fn civil_from_days(z: i64) -> (i64, i64, i64) {
    let z = z + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    (if m <= 2 { yoe + era * 400 + 1 } else { yoe + era * 400 }, m, d)
}

/// "YYYY-MM-DD HH:MM:SS" (local wall clock, as the GUI logs write it) → unix seconds.
pub fn parse_local(ts: &str, offset: i64) -> Option<i64> {
    let n = |r: std::ops::Range<usize>| ts.get(r)?.parse::<i64>().ok();
    let (y, m, d) = (n(0..4)?, n(5..7)?, n(8..10)?);
    let (hh, mm, ss) = (n(11..13)?, n(14..16)?, n(17..19)?);
    if !(1..=12).contains(&m) || !(1..=31).contains(&d) { return None; }
    Some(days_from_civil(y, m, d) * DAY + hh * 3600 + mm * 60 + ss - offset)
}

// ── files ────────────────────────────────────────────────────────────────────

/// ~/.local/state/centurion (or $XDG_STATE_HOME/centurion): the user's own Health records.
pub fn state_dir() -> PathBuf {
    let base = std::env::var_os("XDG_STATE_HOME").filter(|v| !v.is_empty()).map(PathBuf::from)
        .or_else(|| std::env::var_os("HOME").filter(|v| !v.is_empty()).map(|h| PathBuf::from(h).join(".local/state")))
        .unwrap_or_else(|| PathBuf::from("/tmp"));
    base.join("centurion")
}

/// The last `max` bytes of a file as whole lines; None when it cannot be read.
pub fn read_tail(path: &Path, max: u64) -> Option<String> {
    let mut f = std::fs::File::open(path).ok()?;
    let len = f.metadata().ok()?.len();
    let cut = len > max;
    if cut { f.seek(SeekFrom::Start(len - max)).ok()?; }
    let mut buf = Vec::with_capacity(len.min(max) as usize);
    f.take(max).read_to_end(&mut buf).ok()?;
    let mut text = String::from_utf8(buf).unwrap_or_else(|e| String::from_utf8_lossy(e.as_bytes()).into_owned());
    if cut {
        if let Some(i) = text.find('\n') { text.drain(..=i); }
    }
    Some(text)
}

/// A whole JSON file (up to JSON_MAX); None when missing, too large or not JSON.
pub fn read_json(path: &Path) -> Option<Value> {
    let meta = std::fs::metadata(path).ok()?;
    if meta.len() > JSON_MAX { return None; }
    serde_json::from_str(&std::fs::read_to_string(path).ok()?).ok()
}

// ── kernel faults (health.log) ───────────────────────────────────────────────

#[derive(Default, Debug, PartialEq)]
pub struct KernelCounts { pub crit24: u64, pub err24: u64, pub crit7: u64, pub err7: u64, pub newest: i64 }

/// Read rotated and current logs successively so only one tail is resident.
pub(crate) fn health_logs(st: &Path) -> impl Iterator<Item = String> + '_ {
    ["health.log.1", "health.log"].into_iter().filter_map(|name| read_tail(&st.join(name), TAIL_BYTES))
}

/// Count unreviewed errors while scanning each file once.
fn kernel_counts(logs: impl IntoIterator<Item = impl AsRef<str>>, now: i64, offset: i64, seen: i64) -> KernelCounts {
    let mut counts = KernelCounts::default();
    for log in logs {
        for line in log.as_ref().lines() {
            let mut fields = line.split_whitespace();
            let (Some(date), Some(time)) = (fields.next(), fields.next()) else { continue };
            let (week, day) = match fields.nth(2) {
                Some("CRITICAL") => (&mut counts.crit7, &mut counts.crit24),
                Some("ERROR") => (&mut counts.err7, &mut counts.err24),
                _ => continue,
            };
            let Some(t) = parse_local(&format!("{date} {time}"), offset) else { continue };
            if seen > 0 && t <= seen { continue; }
            let age = (now - t).max(0);
            if age <= WEEK {
                *week += 1;
                counts.newest = counts.newest.max(t);
            }
            if age <= DAY { *day += 1; }
        }
    }
    counts
}

// ── unexpected shutdowns (exposure.json) ─────────────────────────────────────

#[derive(Default, Debug, PartialEq)]
pub struct Dirty { pub boots: u64, pub unclean: u64, pub reviewed: u64, pub newest: i64 }

/// Boots that started in the last 30 days and how many of them did not end cleanly. `seen` is the
/// start of the newest unclean boot the user marked reviewed (0 = none): unclean boots up to it are
/// counted in `reviewed`, not `unclean`. A later crash starts later, so it is never hidden.
/// `newest`: start of the newest unclean boot (what "Mark reviewed" stores).
pub fn dirty_boots(exposure: &Value, now: i64, seen: i64) -> Dirty {
    let mut d = Dirty::default();
    for b in exposure["boots"].as_array().into_iter().flatten() {
        let start = b["start"].as_i64().unwrap_or(0);
        if !(0..=MONTH).contains(&(now - start)) { continue; }
        d.boots += 1;
        if b["clean"].as_bool() != Some(false) { continue; }
        if start <= seen { d.reviewed += 1; } else { d.unclean += 1; }
        d.newest = d.newest.max(start);
    }
    d
}

// ── battery (battery.json) ───────────────────────────────────────────────────

/// (health %, full Wh, date) from the newest capacity sample that knows its design capacity.
pub fn battery_health(store: &Value) -> Option<(f64, f64, String)> {
    let e = store["capacity"].as_array()?.iter().rev().find(|e| e["design"].as_f64().unwrap_or(0.0) > 0.0)?;
    let (full, design) = (e["full"].as_f64()?, e["design"].as_f64()?);
    Some((100.0 * full / design, full, e["d"].as_str().unwrap_or("").to_owned()))
}

// ── cooling (cooling.json) ───────────────────────────────────────────────────

/// (time of the newest judged run, its verdict) — the same assessment the Cooling page shows.
pub fn cooling_latest(store: &Value) -> Option<(i64, Level)> {
    let runs = cooling::runs(store);
    for r in runs.iter().rev() {
        let Some(key) = r["key"].as_str() else { continue };
        let limit = r["ctx"]["limits"]["cpu_temp"].as_f64().unwrap_or(cooling::DEFAULT_LIMIT_C);
        if let Some((last, a)) = cooling::latest_assessment(&runs, key, limit) {
            return Some((last["t"].as_i64().unwrap_or(0), a.level));
        }
    }
    None
}

// ── drives (smart.json, the GUI's daily SMART record) ────────────────────────

#[derive(Default, Debug, PartialEq)]
pub struct Disks {
    pub disks: u64, pub faulty: u64, pub caution: u64, pub date: String, pub name: String,
    /// Media errors of all judged drives, and the highest life used in whole percent: a finding that was reviewed
    /// reopens when one of them grows, not with every daily sample.
    pub media_errors: u64, pub life_used: u64,
}

/// The drives of smart.json with a sample dated `cutoff` ("YYYY-MM-DD") or later, judged by the rules of the
/// Drive health page: faulty = critical warning, failed self-assessment or spare below its threshold;
/// caution = life used at DISK_WORN_PCT or more, or more media errors than in the first sample since `cutoff`.
/// A drive that reports none of the indicators is not counted (the page calls it "Not checked").
/// `date`: the newest sample; `name`: the model of the worst drive. None: no drive to judge.
pub fn disk_health(store: &Value, cutoff: &str) -> Option<Disks> {
    let mut d = Disks::default();
    let mut worst = NODATA;
    for disk in store["disks"].as_object()?.values() {
        let recent: Vec<&Value> = disk["samples"].as_array().into_iter().flatten()
            .filter(|s| s["d"].as_str().is_some_and(|day| day >= cutoff)).collect();
        let (Some(first), Some(last)) = (recent.first(), recent.last()) else { continue };
        let num = |s: &Value, k: &str| s[k].as_f64();
        let (crit, life, media) = (num(last, "critical_warning"), num(last, "life_used_pct"), num(last, "media_errors"));
        let passed = last["passed"].as_bool();
        if crit.is_none() && passed.is_none() && life.is_none() && media.is_none() && num(last, "temp_c").is_none() { continue; }
        let spare_low = matches!((num(last, "spare_pct"), num(last, "spare_threshold_pct")), (Some(s), Some(t)) if s < t);
        let media_up = matches!((media, num(first, "media_errors")), (Some(now), Some(then)) if now > then);
        let level = if crit.is_some_and(|c| c != 0.0) || passed == Some(false) || spare_low { BAD }
                    else if life.is_some_and(|l| l >= DISK_WORN_PCT) || media_up { WARN }
                    else { OK };
        d.disks += 1;
        d.media_errors += media.unwrap_or(0.0) as u64;
        d.life_used = d.life_used.max(life.unwrap_or(0.0) as u64);
        match level { BAD => d.faulty += 1, WARN => d.caution += 1, _ => {} }
        let day = last["d"].as_str().unwrap_or("");
        if day > d.date.as_str() { d.date = day.to_owned(); }
        if level > worst {
            worst = level;
            d.name = disk["model"].as_str().unwrap_or("").to_owned();
        }
    }
    (d.disks > 0).then_some(d)
}

// ── sleeps (sleep.log) ───────────────────────────────────────────────────────

#[derive(Default, Debug, PartialEq)]
pub struct SleepStats {
    pub sleeps: u64, pub pct: f64, pub hours: f64, pub dgpu_errors: u64, pub newest: i64,
    /// Start of the newest sleep after which the dGPU reported an error; 0 for none.
    pub error_at: i64,
}

/// Sleeps of the last week. Drain counts sleeps that started on battery and lasted SLEEP_MIN_H or more.
pub fn sleep_stats(log: &str, now: i64) -> SleepStats {
    let mut s = SleepStats::default();
    for line in log.lines() {
        let Ok(o) = serde_json::from_str::<Value>(line) else { continue };
        let start = o["start"].as_i64().unwrap_or(0);
        if !(0..=WEEK).contains(&(now - start)) { continue; }
        s.sleeps += 1;
        s.newest = s.newest.max(start);
        if o["dgpu_after"] == "error" { s.dgpu_errors += 1; s.error_at = s.error_at.max(start); }
        let h = (o["end"].as_i64().unwrap_or(start) - start) as f64 / 3600.0;
        let (e0, e1, full) = (o["energy_before"].as_f64().unwrap_or(0.0), o["energy_after"].as_f64().unwrap_or(0.0), o["full"].as_f64().unwrap_or(0.0));
        let compatible = (o.get("unit_after").is_none() || (o["unit_after"].as_str().is_some_and(|u| !u.is_empty()) && o["unit_after"] == o["unit"]))
            && (o.get("status_after").is_none() || o["status_after"] == "Discharging");
        if compatible && o["status_before"] == "Discharging" && full > 0.0 && e0 > 0.0 && e1 > 0.0 && e0 >= e1 && h >= SLEEP_MIN_H {
            s.pct += 100.0 * (e0 - e1) / full;
            s.hours += h;
        }
    }
    s
}

// ── backups ──────────────────────────────────────────────────────────────────

/// The newest backup archive in the folders and the newest one this user verified.
#[derive(Debug, Default, PartialEq)]
pub struct Backups {
    /// Seconds since the newest recognised archive was written.
    pub age: i64,
    pub newest: String,
    /// The newest archive whose verification record still matches the file (same inode, size and
    /// times): its name, when it was verified (the GUI's local ISO time) and whether it passed.
    pub verified: Option<(String, String, bool)>,
    /// The newest archive itself has a matching passed verification.
    pub newest_verified: bool,
}

/// The stat identity BackupPage records with a verification (gui/src/archiveidentity.h).
fn archive_identity(m: &std::fs::Metadata) -> String {
    use std::os::unix::fs::MetadataExt;
    format!("{}:{}:{}:{}:{}:{}:{}", m.dev(), m.ino(), m.size(), m.mtime(), m.mtime_nsec(), m.ctime(), m.ctime_nsec())
}

/// B4: only archives Centurion makes count (`backup-….tar.*`, `centurion-config-….tar.gz`); other files in
/// the folder (notes, downloads, a half-copied file) never make a backup look recent. Symlinks are not
/// followed. `verify`: the GUI's backup-verify.json ({absolute path: {ok, when, identity}}).
pub fn newest_backups(dirs: &[PathBuf], now: i64, verify: &Value) -> Option<Backups> {
    // (written, name, Some((when verified, passed)) when a record still matches the file)
    type Found = (i64, String, Option<(String, bool)>);
    let mut found: Vec<Found> = Vec::new();
    for d in dirs {
        let Ok(rd) = std::fs::read_dir(d) else { continue };
        for e in rd.flatten() {
            let name = e.file_name().to_string_lossy().into_owned();
            if !(crate::backup::is_image_name(&name) || crate::backup::is_config_name(&name)) { continue; }
            let Ok(m) = std::fs::symlink_metadata(e.path()) else { continue };
            if !m.is_file() || m.len() == 0 { continue; }
            let Some(t) = m.modified().ok().and_then(|t| t.duration_since(UNIX_EPOCH).ok()) else { continue };
            let rec = &verify[e.path().to_string_lossy().as_ref()];
            let check = (rec["identity"].as_str() == Some(archive_identity(&m).as_str()))
                .then(|| (rec["when"].as_str().unwrap_or("").to_owned(), rec["ok"].as_bool().unwrap_or(false)));
            found.push((t.as_secs() as i64, name, check));
        }
    }
    let newest = found.iter().max_by(|a, b| a.0.cmp(&b.0).then_with(|| a.1.cmp(&b.1)))?;
    let verified = found.iter().filter(|f| f.2.is_some()).max_by(|a, b| a.0.cmp(&b.0).then_with(|| a.1.cmp(&b.1)));
    Some(Backups {
        age: (now - newest.0).max(0),
        newest: newest.1.clone(),
        newest_verified: newest.2.as_ref().is_some_and(|(_, ok)| *ok),
        verified: verified.map(|(_, n, c)| { let (w, ok) = c.clone().unwrap_or_default(); (n.clone(), w, ok) }),
    })
}

/// Seconds since the newest recognised backup archive in any of the folders (None: none found).
pub fn newest_age(dirs: &[PathBuf], now: i64) -> Option<i64> { newest_backups(dirs, now, &Value::Null).map(|b| b.age) }

// ── dGPU usage (dgpu.json, written by the GUI's usage tracker) ───────────────

/// Today's battery time and awake share, the last wake-ups, and the awake-vs-asleep power difference.
pub fn dgpu_usage(state: &Value, today: &str) -> Value {
    let bat = &state["days"][today]["bat"];
    let (awake, asleep) = (bat["awake_ms"].as_f64().unwrap_or(0.0), bat["asleep_ms"].as_f64().unwrap_or(0.0));
    let total = awake + asleep;
    let pct = (total > 0.0).then_some(100.0 * awake / total);
    let wakes: Vec<Value> = state["wakes"].as_array().map(|a| a.iter().rev().take(WAKES_SHOWN).cloned().collect()).unwrap_or_default();

    let side = |k: &str| {
        let e = &state["power"][k];
        (e["sec"].as_f64().unwrap_or(0.0), e["wh"].as_f64().unwrap_or(0.0))
    };
    let (a_sec, a_wh) = side("awake");
    let (s_sec, s_wh) = side("asleep");
    let watts = |sec: f64, wh: f64| wh / (sec / 3600.0);
    let enough = a_sec >= POWER_MIN_SEC && s_sec >= POWER_MIN_SEC;
    let awake_w = (a_sec > 0.0).then(|| watts(a_sec, a_wh));
    let asleep_w = (s_sec > 0.0).then(|| watts(s_sec, s_wh));
    let delta_w = if enough { Some(watts(a_sec, a_wh) - watts(s_sec, s_wh)) } else { None };
    let level = match pct { None => NODATA, Some(p) if p > DGPU_WARN_AWAKE_PCT => WARN, Some(_) => OK };
    json!({
        "level": level,
        "today": {"awake_pct": pct, "hours": total / 3.6e6},
        "wakes": wakes,
        "power": {"awake_w": awake_w, "asleep_w": asleep_w, "delta_w": delta_w, "awake_h": a_sec / 3600.0, "asleep_h": s_sec / 3600.0},
    })
}

// ── cards ────────────────────────────────────────────────────────────────────

/// Everything the cards need, read from disk by `read_inputs` (or built directly in tests).
#[derive(Default)]
pub struct Inputs {
    pub now: i64,
    pub offset: i64,
    pub today: String,
    pub kernel: KernelCounts,
    pub exposure: Option<Value>,
    /// Start of the newest unclean boot marked reviewed on the Overview (0 = none).
    pub unclean_seen: i64,
    pub battery: Option<Value>,
    pub cooling: Option<Value>,
    /// smart.json: one SMART sample per drive and day, written by the GUI (Drive health, SmartWatch).
    pub smart: Option<Value>,
    pub sleep_log: String,
    pub dgpu_state: Option<Value>,
    pub backup_age: Option<i64>,
    pub backups: Option<Backups>,
    pub has_battery: bool,
    pub has_dgpu: bool,
}

fn card(id: &str, level: i64, fields: Value) -> Value {
    let mut v = json!({"id": id, "level": level});
    if let (Some(dst), Some(src)) = (v.as_object_mut(), fields.as_object()) {
        for (k, x) in src { dst.insert(k.clone(), x.clone()); }
    }
    v
}

fn battery_level(pct: f64) -> i64 {
    if pct >= BATTERY_OK_PCT { OK } else if pct >= BATTERY_WARN_PCT { WARN } else { BAD }
}

/// One card per subsystem that has something to say. Battery and dGPU cards exist only when that
/// hardware is present. The disk card reads the recorded SMART samples only: reading SMART needs root,
/// and the Overview never asks for it.
pub fn cards(i: &Inputs) -> Vec<Value> {
    let mut out = Vec::new();

    let k = &i.kernel;
    let lvl = if k.crit24 > 0 { BAD } else if k.crit7 + k.err7 > 0 { WARN } else { OK };
    out.push(card("kernel", lvl, json!({"crit24": k.crit24, "err24": k.err24, "crit7": k.crit7, "err7": k.err7, "newest": k.newest})));

    let dirty = i.exposure.as_ref().map(|e| dirty_boots(e, i.now, i.unclean_seen)).filter(|d| d.boots > 0);
    match dirty {
        Some(d) => {
            let lvl = if d.unclean >= DIRTY_BAD { BAD } else if d.unclean >= DIRTY_WARN { WARN } else { OK };
            out.push(card("unclean", lvl, json!({"boots": d.boots, "unclean": d.unclean, "reviewed": d.reviewed, "newest": d.newest})));
        }
        None => out.push(card("unclean", NODATA, json!({}))),
    }

    if i.has_battery {
        match i.battery.as_ref().and_then(battery_health) {
            Some((pct, full, date)) => out.push(card("battery", battery_level(pct), json!({"health": pct, "full_wh": full, "date": date}))),
            None => out.push(card("battery", NODATA, json!({}))),
        }
    }

    match i.cooling.as_ref().and_then(cooling_latest) {
        Some((t, level)) => {
            let (lvl, verdict) = match level {
                Level::Better | Level::Ok => (OK, "ok"),
                Level::Watch => (WARN, "watch"),
                Level::Warn => (BAD, "warn"),
                Level::Inconclusive => (NODATA, "inconclusive"),
            };
            out.push(card("cooling", lvl, json!({"verdict": verdict, "t": t})));
        }
        None => out.push(card("cooling", NODATA, json!({}))),
    }

    let since = ymd(i.now - DISK_FRESH_DAYS * DAY, i.offset);
    match i.smart.as_ref().and_then(|s| disk_health(s, &since)) {
        Some(d) => {
            let lvl = if d.faulty > 0 { BAD } else if d.caution > 0 { WARN } else { OK };
            out.push(card("disk", lvl, json!({"disks": d.disks, "faulty": d.faulty, "caution": d.caution, "date": d.date, "name": d.name,
                "media_errors": d.media_errors, "life_used": d.life_used})));
        }
        None => out.push(card("disk", NODATA, json!({}))),
    }

    match i.backup_age {
        Some(age) => {
            let days = age / DAY;
            let lvl = if days <= BACKUP_OK_DAYS { OK } else if days <= BACKUP_WARN_DAYS { WARN } else { BAD };
            let mut fields = json!({"age_days": days, "backup_at": i.now - age});
            if let Some(b) = &i.backups {
                fields["newest"] = json!(b.newest);
                fields["newest_verified"] = json!(b.newest_verified);
                if let Some((name, when, ok)) = &b.verified {
                    fields["verified"] = json!({"name": name, "when": when, "ok": ok});
                }
            }
            out.push(card("backup", lvl, fields));
        }
        None => out.push(card("backup", NODATA, json!({}))),
    }

    if i.has_dgpu {
        let u = dgpu_usage(i.dgpu_state.as_ref().unwrap_or(&Value::Null), &i.today);
        match u["today"]["awake_pct"].as_f64() {
            Some(pct) => out.push(card("dgpu", u["level"].as_i64().unwrap_or(NODATA), json!({"awake_pct": pct, "hours": u["today"]["hours"], "date": i.today}))),
            None => out.push(card("dgpu", NODATA, json!({}))),
        }
    }

    let s = sleep_stats(&i.sleep_log, i.now);
    let per_hour = (s.hours > 0.0).then_some(s.pct / s.hours);
    let lvl = if s.dgpu_errors > 0 { BAD } else if s.sleeps == 0 { NODATA } else if per_hour.is_some_and(|p| p > SLEEP_WARN_PCT_H) { WARN } else { OK };
    out.push(card("sleep", lvl, json!({"sleeps": s.sleeps, "per_hour": per_hour, "dgpu_errors": s.dgpu_errors, "newest": s.newest, "error_at": s.error_at})));

    out
}

/// Worst level of the cards that have data (NODATA when none does).
pub fn worst(cards: &[Value]) -> i64 {
    cards.iter().filter_map(|c| c["level"].as_i64()).filter(|l| *l >= 0).max().unwrap_or(NODATA)
}

/// Reads every input from its file, as the user, and builds the cards.
pub fn read_inputs(req: &Value) -> Inputs {
    let (now, offset) = local_clock();
    let st = state_dir();
    let kernel = kernel_counts(health_logs(&st), now, offset, req["kernel_seen"].as_i64().unwrap_or(0));
    let backup_dirs: Vec<PathBuf> = req["backup_dirs"].as_array().into_iter().flatten()
        .filter_map(|v| v.as_str()).map(PathBuf::from).filter(|p| p.is_absolute()).collect();
    let backups = newest_backups(&backup_dirs, now, &read_json(&st.join("backup-verify.json")).unwrap_or(Value::Null));
    Inputs {
        now,
        offset,
        today: ymd(now, offset),
        kernel,
        exposure: read_json(Path::new(stability::EXPOSURE)),
        unclean_seen: req["unclean_seen"].as_i64().unwrap_or(0),
        battery: read_json(&st.join("battery.json")),
        cooling: read_json(&st.join("cooling.json")),
        smart: read_json(&st.join("smart.json")),
        sleep_log: read_tail(Path::new("/var/log/centurion/sleep.log"), TAIL_BYTES).unwrap_or_default(),
        dgpu_state: read_json(&st.join("dgpu.json")),
        backup_age: backups.as_ref().map(|b| b.age),
        backups,
        has_battery: req["battery"].as_bool().unwrap_or(false),
        has_dgpu: req["dgpu"].as_bool().unwrap_or(false),
    }
}

/// Op "overview".
pub fn request(req: &Value) -> Value {
    let cards = cards(&read_inputs(req));
    let worst = worst(&cards);
    json!({"ok": true, "cards": cards, "worst": worst})
}

/// Op "dgpu_usage".
pub fn dgpu_request(_req: &Value) -> Value {
    let (now, offset) = local_clock();
    let state = read_json(&state_dir().join("dgpu.json")).unwrap_or(Value::Null);
    let mut v = dgpu_usage(&state, &ymd(now, offset));
    v["ok"] = json!(true);
    v
}

#[cfg(test)]
mod tests {
    use super::*;

    // 2000-03-01 00:00:00 UTC.
    const MAR1_2000: i64 = 951_868_800;

    /// "YYYY-MM-DD HH:MM:SS" (UTC) of a unix time, in the format the Health log uses.
    fn stamp(t: i64) -> String {
        let (y, m, d) = civil_from_days(t.div_euclid(DAY));
        let rem = t.rem_euclid(DAY);
        format!("{y:04}-{m:02}-{d:02} {:02}:{:02}:{:02}", rem / 3600, rem / 60 % 60, rem % 60)
    }

    #[test]
    fn calendar_round_trips() {
        assert_eq!(parse_local("2000-03-01 00:00:00", 0), Some(MAR1_2000));
        assert_eq!(parse_local("2000-03-01 03:00:00", 3 * 3600), Some(MAR1_2000));
        assert_eq!(ymd(MAR1_2000, 0), "2000-03-01");
        assert_eq!(ymd(MAR1_2000 - 1, 0), "2000-02-29");
        assert_eq!(ymd(MAR1_2000 - 1, 3 * 3600), "2000-03-01");
        assert_eq!(parse_local("garbage", 0), None);
        assert_eq!(parse_local("2000-13-01 00:00:00", 0), None);
        assert_eq!(stamp(MAR1_2000 + 3661), "2000-03-01 01:01:01");
    }

    fn line(ts: &str, level: &str) -> String {
        format!("{ts}  boot=abcdef12 seq=7  {level:<8} GSP     GSP timeout  |  text")
    }

    #[test]
    fn kernel_counts_split_day_and_week() {
        let now = MAR1_2000 + 10 * DAY;
        let log = [
            line(&stamp(now - 3600), "CRITICAL"),
            line(&stamp(now - 2 * 3600), "ERROR"),
            line(&stamp(now - 3 * DAY), "ERROR"),
            line(&stamp(now - 3 * DAY), "WARN"),
            line(&stamp(now - 10 * DAY), "CRITICAL"),
            "not a log line".to_owned(),
        ]
        .join("\n");
        assert_eq!(kernel_counts([&log], now, 0, 0), KernelCounts { crit24: 1, err24: 1, crit7: 1, err7: 2, newest: now - 3600 });
    }

    #[test]
    fn marking_seen_removes_older_lines_from_the_cards() {
        let now = MAR1_2000 + 10 * DAY;
        let rotated = line(&stamp(now - 1800), "CRITICAL");
        let current = [line(&stamp(now - 600), "ERROR"), "not a log line".to_owned()].join("\n");
        let logs = [&rotated, &current];
        assert_eq!(kernel_counts(logs, now, 0, 0).crit24, 1);
        // The mark includes the event exactly at its timestamp.
        assert_eq!(kernel_counts(logs, now, 0, now - 1800), KernelCounts { crit24: 0, err24: 1, crit7: 0, err7: 1, newest: now - 600 });
    }

    #[test]
    fn dirty_boots_last_thirty_days() {
        let now = MAR1_2000 + 100 * DAY;
        let e = json!({"boots": [
            {"boot": "a", "start": now - 40 * DAY, "clean": false},
            {"boot": "b", "start": now - 5 * DAY, "clean": false},
            {"boot": "c", "start": now - 4 * DAY, "clean": true},
            {"boot": "d", "start": now - DAY},
        ]});
        assert_eq!(dirty_boots(&e, now, 0), Dirty { boots: 3, unclean: 1, reviewed: 0, newest: now - 5 * DAY });
    }

    #[test]
    fn reviewed_unclean_boots_stop_counting_until_the_next_one() {
        let now = MAR1_2000 + 100 * DAY;
        let e = json!({"boots": [
            {"boot": "a", "start": now - 6 * DAY, "clean": false},
            {"boot": "b", "start": now - 5 * DAY, "clean": false},
            {"boot": "c", "start": now - DAY},
        ]});
        // Marked reviewed with the newest unclean start: both are reviewed, nothing is left.
        assert_eq!(dirty_boots(&e, now, now - 5 * DAY), Dirty { boots: 3, unclean: 0, reviewed: 2, newest: now - 5 * DAY });
        // The running boot (started before the mark) crashes later: it counts again.
        let mut e2 = e.clone();
        e2["boots"][2]["clean"] = json!(false);
        assert_eq!(dirty_boots(&e2, now, now - 5 * DAY).unclean, 1);
    }

    #[test]
    fn battery_health_uses_the_newest_sample_with_a_design_value() {
        let s = json!({"capacity": [
            {"d": "2026-01-01", "full": 50.0, "design": 60.0},
            {"d": "2026-02-01", "full": 45.0},
        ]});
        let (pct, full, date) = battery_health(&s).unwrap();
        assert!((pct - 83.333).abs() < 0.01);
        assert_eq!((full, date.as_str()), (50.0, "2026-01-01"));
        assert!(battery_health(&json!({"capacity": []})).is_none());
    }

    fn cooling_run(t: i64, steady: f64, baseline: bool) -> Value {
        json!({"t": t, "key": "k", "ctx": {"limits": {"cpu_temp": 95}}, "start_temp": 40.0, "steady_temp": steady,
               "max_temp": steady + 1.0, "fan_rpm": 3000.0, "mhz": 4000.0, "noisy": false, "secs": 600, "baseline": baseline})
    }

    #[test]
    fn cooling_verdict_compares_with_the_baseline() {
        assert!(cooling_latest(&json!({"runs": []})).is_none());
        assert!(cooling_latest(&json!({"runs": [cooling_run(1, 70.0, true)]})).is_none());
        let ok = json!({"runs": [cooling_run(1, 70.0, true), cooling_run(2, 71.0, false)]});
        assert!(matches!(cooling_latest(&ok), Some((2, Level::Ok))));
        let warn = json!({"runs": [cooling_run(1, 70.0, true), cooling_run(2, 90.0, false)]});
        assert!(matches!(cooling_latest(&warn), Some((2, Level::Warn))));
    }

    fn smart_store(disks: Value) -> Value { json!({"sampled": "2026-11-10", "disks": disks}) }

    #[test]
    fn disk_health_follows_the_drive_health_page() {
        let healthy = json!({"d": "2026-11-10", "critical_warning": 0, "passed": true, "life_used_pct": 3, "spare_pct": 100,
                             "spare_threshold_pct": 10, "media_errors": 0, "temp_c": 41});
        let with = |k: &str, v: Value| { let mut s = healthy.clone(); s[k] = v; s };
        let one = |samples: Value| smart_store(json!({"id": {"model": "Disk A", "samples": samples}}));
        let cutoff = "2026-10-15";

        assert_eq!(disk_health(&one(json!([healthy])), cutoff), Some(Disks { disks: 1, date: "2026-11-10".into(), name: "Disk A".into(), life_used: 3, ..Default::default() }));
        for bad in [with("critical_warning", json!(4)), with("passed", json!(false)), with("spare_pct", json!(5))] {
            assert_eq!(disk_health(&one(json!([bad])), cutoff).unwrap().faulty, 1, "{bad}");
        }
        assert_eq!(disk_health(&one(json!([with("life_used_pct", json!(80))])), cutoff).unwrap().caution, 1);
        // Media errors: the rise since the first sample of the window counts; an old, unchanged total does not.
        let mut earlier = with("media_errors", json!(2));
        earlier["d"] = json!("2026-11-01");
        assert_eq!(disk_health(&one(json!([earlier, with("media_errors", json!(3))])), cutoff).unwrap().caution, 1);
        assert_eq!(disk_health(&one(json!([earlier, with("media_errors", json!(3))])), cutoff).unwrap().media_errors, 3);
        assert_eq!(disk_health(&one(json!([earlier, with("media_errors", json!(2))])), cutoff).unwrap().caution, 0);
    }

    #[test]
    fn disk_health_skips_stale_and_silent_drives_and_names_the_worst() {
        let sample = |d: &str, crit: i64| json!({"d": d, "critical_warning": crit, "passed": true});
        let store = smart_store(json!({
            "a": {"model": "Fine", "samples": [sample("2026-11-10", 0)]},
            "b": {"model": "Failing", "samples": [sample("2026-11-09", 1)]},
            "c": {"model": "Unplugged", "samples": [sample("2026-08-01", 1)]},     // too old: not judged
            "d": {"model": "Silent", "samples": [{"d": "2026-11-10"}]},            // no indicators: not judged
        }));
        assert_eq!(disk_health(&store, "2026-10-15"),
                   Some(Disks { disks: 2, faulty: 1, caution: 0, date: "2026-11-10".into(), name: "Failing".into(), ..Default::default() }));
        // Nothing recent, nothing recorded, not the expected shape: no verdict.
        assert_eq!(disk_health(&store, "2026-12-01"), None);
        assert_eq!(disk_health(&smart_store(json!({})), "2026-10-15"), None);
        assert_eq!(disk_health(&Value::Null, "2026-10-15"), None);
    }

    #[test]
    fn disk_card_levels() {
        let now = MAR1_2000 + 100 * DAY;
        let card = |sample: Value| {
            let smart = Some(smart_store(json!({"id": {"model": "Disk A", "samples": [sample]}})));
            cards(&Inputs { now, smart, ..Default::default() }).into_iter().find(|c| c["id"] == "disk").unwrap()
        };
        let today = ymd(now, 0);
        assert_eq!(card(json!({"d": today, "critical_warning": 0}))["level"], OK);
        assert_eq!(card(json!({"d": today, "life_used_pct": 91}))["level"], WARN);
        let bad = card(json!({"d": today, "passed": false}));
        assert_eq!((bad["level"].as_i64(), bad["faulty"].as_u64(), bad["name"].as_str()), (Some(BAD), Some(1), Some("Disk A")));
        // The window is DISK_FRESH_DAYS: a sample from the day before it opens is no data.
        assert_eq!(card(json!({"d": ymd(now - (DISK_FRESH_DAYS + 1) * DAY, 0), "passed": false}))["level"], NODATA);
    }

    #[test]
    fn sleep_stats_count_drain_on_battery_only() {
        let now = MAR1_2000 + 50 * DAY;
        let log = [
            // Long sleep on battery: 10 % over 10 h.
            json!({"start": now - 3600, "end": now - 3600 + 36000, "status_before": "Discharging", "energy_before": 50.0, "energy_after": 40.0, "full": 100.0}).to_string(),
            // Too short to judge drain, but still a sleep.
            json!({"start": now - 7200, "end": now - 7200 + 600, "status_before": "Discharging", "energy_before": 50.0, "energy_after": 49.0, "full": 100.0}).to_string(),
            // On AC, dGPU did not come back.
            json!({"start": now - 9000, "end": now - 9000 + 36000, "status_before": "Charging", "energy_before": 50.0, "energy_after": 10.0, "full": 100.0, "dgpu_after": "error"}).to_string(),
            // Older than a week: ignored.
            json!({"start": now - 30 * DAY, "end": now - 30 * DAY + 3600, "status_before": "Discharging", "energy_before": 50.0, "energy_after": 1.0, "full": 100.0}).to_string(),
            "{broken".to_owned(),
        ]
        .join("\n");
        assert_eq!(sleep_stats(&log, now), SleepStats { sleeps: 3, pct: 10.0, hours: 10.0, dgpu_errors: 1, newest: now - 3600, error_at: now - 9000 });
    }

    #[test]
    fn dgpu_usage_share_wakes_and_power_difference() {
        let state = json!({
            "days": {"2026-10-29": {"bat": {"awake_ms": 3_600_000.0, "asleep_ms": 9_000_000.0}}},
            "wakes": [{"t": 1, "holders": "a"}, {"t": 2, "holders": "b"}],
            "power": {"awake": {"sec": 3600.0, "wh": 12.0}, "asleep": {"sec": 3600.0, "wh": 8.0}},
        });
        let u = dgpu_usage(&state, "2026-10-29");
        assert_eq!(u["today"]["awake_pct"], 100.0 * 3.6e6 / 1.26e7);
        assert_eq!(u["wakes"][0]["t"], 2, "newest first");
        assert_eq!(u["power"]["delta_w"], 4.0);
        // Too little time on one side: no comparison.
        let thin = json!({"power": {"awake": {"sec": 3600.0, "wh": 12.0}, "asleep": {"sec": 600.0, "wh": 1.0}}});
        assert!(dgpu_usage(&thin, "2026-10-29")["power"]["delta_w"].is_null());
        // No data: nothing to show.
        assert!(dgpu_usage(&Value::Null, "2026-10-29")["today"]["awake_pct"].is_null());
    }

    #[test]
    fn backups_count_only_recognised_archives_and_matching_verifications() {
        use std::os::unix::fs::MetadataExt;
        let dir = std::env::temp_dir().join(format!("centurion-backups-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let now = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_secs() as i64;
        // An unrelated file is never a backup, however new.
        std::fs::write(dir.join("notes.txt"), b"x").unwrap();
        assert_eq!(newest_backups(std::slice::from_ref(&dir), now, &Value::Null), None);
        let image = dir.join("backup-2026-10-29.tar.gz");
        std::fs::write(&image, b"x").unwrap();
        std::os::unix::fs::symlink(&image, dir.join("backup-2026-10-30.tar.gz")).unwrap();
        let m = std::fs::symlink_metadata(&image).unwrap();
        let identity = archive_identity(&m);
        assert!(identity.starts_with(&format!("{}:{}:", m.dev(), m.ino())));
        let verify = json!({image.to_string_lossy(): {"ok": true, "when": "2026-10-29T10:00:00", "identity": identity}});
        let b = newest_backups(std::slice::from_ref(&dir), now, &verify).unwrap();
        assert_eq!(b.newest, "backup-2026-10-29.tar.gz", "the symlink is not counted");
        assert!(b.newest_verified);
        assert_eq!(b.verified, Some(("backup-2026-10-29.tar.gz".into(), "2026-10-29T10:00:00".into(), true)));
        // A record of another file identity (the archive was replaced) does not count.
        let stale = json!({image.to_string_lossy(): {"ok": true, "when": "x", "identity": "1:2:3:4:5:6:7"}});
        let b = newest_backups(std::slice::from_ref(&dir), now, &stale).unwrap();
        assert!(!b.newest_verified && b.verified.is_none());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn newest_age_reads_the_newest_file_and_skips_missing_folders() {
        let dir = std::env::temp_dir().join(format!("centurion-overview-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(dir.join("centurion-config-2026-10-29_142501.tar.gz"), b"x").unwrap();
        let now = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_secs() as i64;
        let age = newest_age(&[PathBuf::from("/nonexistent-centurion-dir"), dir.clone()], now).unwrap();
        assert!((0..60).contains(&age), "{age}");
        assert!(newest_age(&[PathBuf::from("/nonexistent-centurion-dir")], now).is_none());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn cards_follow_the_hardware_and_the_levels() {
        let now = MAR1_2000 + 100 * DAY;
        let quiet = Inputs { now, today: ymd(now, 0), ..Default::default() };
        let c = cards(&quiet);
        let ids: Vec<&str> = c.iter().map(|x| x["id"].as_str().unwrap()).collect();
        assert_eq!(ids, ["kernel", "unclean", "cooling", "disk", "backup", "sleep"], "no battery or dGPU card without that hardware");
        assert_eq!(c[3]["level"], NODATA, "no SMART record: the disk card says so, it does not say normal");
        assert_eq!(c[0]["level"], OK);
        assert_eq!(c[1]["level"], NODATA);
        assert_eq!(worst(&c), OK);

        let busy = Inputs {
            now,
            today: ymd(now, 0),
            kernel: KernelCounts { crit24: 1, crit7: 1, ..Default::default() },
            battery: Some(json!({"capacity": [{"d": "x", "full": 60.0, "design": 100.0}]})),
            backup_age: Some(40 * DAY),
            has_battery: true,
            has_dgpu: true,
            dgpu_state: Some(json!({"days": {ymd(now, 0): {"bat": {"awake_ms": 9.0e6, "asleep_ms": 1.0e6}}}})),
            ..Default::default()
        };
        let c = cards(&busy);
        let level = |id: &str| c.iter().find(|x| x["id"] == id).unwrap()["level"].as_i64().unwrap();
        assert_eq!(level("kernel"), BAD);
        assert_eq!(level("battery"), BAD);
        assert_eq!(level("backup"), BAD);
        assert_eq!(level("dgpu"), WARN);
        assert_eq!(worst(&c), BAD);
        assert!(c.iter().any(|x| x["id"] == "dgpu" && x["awake_pct"].as_f64().unwrap() > 85.0));
    }

    #[test]
    fn sleep_card_warns_on_fast_drain_and_on_a_failed_dgpu() {
        let now = MAR1_2000 + 100 * DAY;
        let fast = json!({"start": now - 3600, "end": now - 3600 + 36000, "status_before": "Discharging", "energy_before": 50.0, "energy_after": 20.0, "full": 100.0}).to_string();
        let level = |log: String| cards(&Inputs { now, sleep_log: log, ..Default::default() }).last().unwrap()["level"].as_i64().unwrap();
        assert_eq!(level(fast.clone()), WARN);
        assert_eq!(level(String::new()), NODATA);
        assert_eq!(level(format!("{fast}\n{}", json!({"start": now - 60, "end": now, "dgpu_after": "error"}))), BAD);
    }
}
