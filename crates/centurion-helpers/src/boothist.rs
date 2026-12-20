//! Boot history for Health → Boot history: one row per boot Centurion has seen (exposure.json),
//! with how it ended, its kernel events, the curve states in effect (oc-journal.jsonl) and the
//! pstore records of the crash that ended it.
//!
//! Pure assembly (`build`, testable with fixtures); `load` only reads the root-owned files.
//! A boot is "clean" (closed by centurion-boot-guard at shutdown), "unclean" (the next guarded
//! boot found it never closed), "running" (the current boot) or "unknown" (left open: the guard did
//! not run in it, so nothing can be said). Kernel events are recorded only at a clean shutdown, so
//! an unclean boot has none; its last kernel-log lines come from the GUI's saved kernel.log.

use serde::Deserialize;
use serde_json::{json, value::RawValue, Map, Value};
use std::collections::BTreeMap;

const JOURNAL_MAX: u64 = 512 * 1024;
/// A pstore record this far from any unclean boot's lifetime is not attributed to it.
const LINK_SLACK_S: u64 = 24 * 3600;
const MAX_STATES: usize = 8;
/// Flight-recorder samples handed to the GUI: the last 120 (10 min at the default 5 s interval).
const FLIGHT_KEEP: usize = 120;

fn now() -> u64 { std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0) }

pub fn load() -> Value {
    let journal = crate::read_root_file(crate::ocjournal::FILE, JOURNAL_MAX).unwrap_or_default();
    let mut out = build(&crate::stability::load(), &journal, &crate::bootguard::boot_id(), now(), &crate::pstore::list());
    attach_flight(&mut out, &crate::flight::load_prev(FLIGHT_KEEP));
    // The running boot's entry may predate its first FPDT record (written with the next exposure update).
    if let Some(b) = out["boots"].as_array_mut().and_then(|b| b.iter_mut().find(|b| b["state"] == "running")) {
        if b["fpdt"].is_null() { if let Some(f) = fpdt_now() { b["fpdt"] = f; } }
    }
    out
}

const FPDT: &str = "/sys/firmware/acpi/fpdt/boot";
/// Longer than any firmware or loader phase: a value past it is a broken record, not a slow boot.
const FPDT_MAX_NS: u64 = 600_000_000_000;

/// The firmware's own boot timing (ACPI FPDT boot record) of the running boot: "firmware_ms" from the
/// platform timer's zero to the OS loader's start (what systemd-analyze calls firmware time), and
/// "loader_ms" from there to the end of ExitBootServices. The kernel keeps only the running boot's
/// record, so stability::this_boot stores it with the boot's entry.
pub(crate) fn fpdt_now() -> Option<Value> {
    fpdt_from(|k| std::fs::read_to_string(format!("{FPDT}/{k}_ns")).ok()?.trim().parse().ok())
}

fn fpdt_from(read: impl Fn(&str) -> Option<u64>) -> Option<Value> {
    let launch = read("bootloader_launch").filter(|&l| l > read("firmware_start").unwrap_or(0) && l <= FPDT_MAX_NS)?;
    let mut o = json!({"firmware_ms": launch / 1_000_000});
    if let Some(d) = read("exitbootservice_end").and_then(|e| e.checked_sub(launch)).filter(|&d| d <= FPDT_MAX_NS) {
        o["loader_ms"] = json!(d / 1_000_000);
    }
    Some(o)
}

/// The startup banner needs only the exit state of the immediately preceding boot.
pub fn load_summary() -> Value {
    let exposure = crate::read_root_file(crate::stability::EXPOSURE, crate::stability::EXPOSURE_BYTES).unwrap_or_default();
    json!({"ok": true, "previous_unclean": summarize(&exposure, &crate::bootguard::boot_id())})
}

fn summarize(exposure: &str, current: &str) -> Option<Value> {
    #[derive(Deserialize)]
    struct Exposure<'a> {
        #[serde(borrow)]
        boots: Vec<&'a RawValue>,
    }

    #[derive(Deserialize)]
    struct Header {
        boot: String,
        start: Option<Value>,
        end: Option<Value>,
        clean: Option<Value>,
    }

    // Borrow each entry so an invalid old row can be skipped independently. The
    // header decoder skips calibration segments and saved diagnostics entirely.
    let index: Exposure<'_> = serde_json::from_str(exposure).ok()?;
    let headers: Vec<_> = index.boots.into_iter().filter_map(|row| {
        let h: Header = serde_json::from_str(row.get()).ok()?;
        Some(json!({"boot": h.boot, "start": h.start, "end": h.end, "clean": h.clean}))
    }).collect();
    let mut headers: Vec<_> = headers.iter().collect();
    sort_boots(&mut headers);
    previous_unclean(&headers, current)
}

fn sorted_boots(exposure: &Value) -> Vec<&Value> {
    let mut boots: Vec<_> = exposure["boots"].as_array().into_iter().flatten().filter(|b| b["boot"].is_string()).collect();
    sort_boots(&mut boots);
    boots
}

fn sort_boots(boots: &mut [&Value]) { boots.sort_by_key(|b| b["start"].as_u64().unwrap_or(0)); }

fn previous_unclean(boots: &[&Value], current: &str) -> Option<Value> {
    let prev = boots.iter().position(|b| b["boot"].as_str() == Some(current))
        .unwrap_or(boots.len()).checked_sub(1)?;
    let boot = boots[prev];
    (boot["clean"].as_bool() == Some(false))
        .then(|| json!({"boot": boot["boot"], "end": boot["end"].as_u64()}))
}

/// The flight recorder's samples (flight::parse) go to the boot they were recorded in, as "flight".
pub fn attach_flight(out: &mut Value, flight: &Value) {
    let Some(id) = flight["boot"].as_str() else { return };
    if out["current"].as_str().is_some_and(|current| id.eq_ignore_ascii_case(current)) { return; }
    for b in out["boots"].as_array_mut().into_iter().flatten() {
        if b["boot"].as_str().is_some_and(|boot| id.eq_ignore_ascii_case(boot)) {
            b["flight"] = flight["samples"].clone();
            // The flight recorder interval may be configured as 5/10/30/60s.
            // Preserve it to avoid false missing-sample warnings for slower cadences.
            b["flight_interval"] = flight["interval"].clone();
        }
    }
}

/// Index (into `spans`: (start, next boot's start) of each unclean boot) of the boot a record written at
/// `t` belongs to: the one whose lifetime contains it, else the nearest within a day.
fn link_dirty(spans: &[(u64, u64)], t: u64) -> Option<usize> {
    let dist = |&(s, n): &(u64, u64)| if t < s { s - t } else if t >= n { t - n + 1 } else { 0 };
    spans.iter().enumerate().map(|(i, sp)| (dist(sp), i)).min().filter(|(d, _)| *d <= LINK_SLACK_S).map(|(_, i)| i)
}

/// One curve journal line: its state, and (newer helpers) the values written with their fingerprint.
struct JLine { boot: String, kind: String, state: String, fp: Option<String>, values: Value }

/// Curve states per kind in the order they were applied during one boot: {"cpu_co": "profile:a → reset"};
/// a state recorded with values carries its fingerprint ("profile:a #1f2e3d4c"), so the same name with
/// other values reads as another curve.
fn curve_states(journal: &[JLine], boot: &str) -> Value {
    let mut per: BTreeMap<&str, Vec<String>> = BTreeMap::new();
    for l in journal {
        if l.boot != boot { continue; }
        let s = l.fp.as_ref().map_or_else(|| l.state.clone(), |fp| format!("{} #{fp}", l.state));
        let v = per.entry(&l.kind).or_default();
        if v.last() != Some(&s) && v.len() < MAX_STATES { v.push(s); }
    }
    Value::Object(per.into_iter().map(|(k, v)| (k.to_owned(), json!(v.join(" → ")))).collect::<Map<_, _>>())
}

/// The curve in effect at the end of one boot, per kind, with the values written (what a crash ran under):
/// {"cpu_co": {"state", "fp"?, "values"?}}. Kinds never written in the boot are absent (stock).
fn curve_values(journal: &[JLine], boot: &str) -> Value {
    let mut last: BTreeMap<&str, &JLine> = BTreeMap::new();
    for l in journal.iter().filter(|l| l.boot == boot) { last.insert(&l.kind, l); }
    Value::Object(last.into_iter().map(|(k, l)| {
        let mut o = json!({"state": l.state});
        if let Some(fp) = &l.fp { o["fp"] = json!(fp); }
        if !l.values.is_null() { o["values"] = l.values.clone(); }
        (k.to_owned(), o)
    }).collect::<Map<_, _>>())
}

/// {"ok", "current", "boots": [newest first], "previous_unclean": {"boot","end"}|null, "pstore": {"available", "entries"}}.
/// boot: {"boot", "start", "end"?, "duration"?, "state", "events": {kind:level: n}, "event_total", "curves": {kind: states}, "pstore": [entry indexes], "versions"?: {kernel, bios, microcode, nvidia}, "fpdt"?: {firmware_ms, loader_ms?}}
/// (`load` adds "flight": [samples] to the previous boot, see `attach_flight`).
/// Every pstore entry gains "boot" (the unclean boot it was attributed to) when there is one.
pub fn build(exposure: &Value, journal: &str, current: &str, now: u64, pstore: &Value) -> Value {
    let jl: Vec<JLine> = journal.lines().filter_map(|l| {
        let v: Value = serde_json::from_str(l).ok()?;
        let fp = v["fp"].as_str().filter(|f| f.len() == 8 && f.bytes().all(|b| b.is_ascii_hexdigit())).map(str::to_owned);
        Some(JLine { boot: v["boot"].as_str()?.to_owned(), kind: v["kind"].as_str()?.to_owned(), state: v["state"].as_str()?.to_owned(),
                     fp, values: v["values"].clone() })
    }).collect();
    let src = sorted_boots(exposure);

    let state_of = |b: &Value| match b["clean"].as_bool() {
        Some(true) => "clean",
        Some(false) => "unclean",
        None if b["boot"].as_str() == Some(current) => "running",
        None => "unknown",
    };
    let mut boots: Vec<Value> = Vec::new();
    let mut spans: Vec<(u64, u64)> = Vec::new();   // unclean boots only
    let mut span_boot: Vec<usize> = Vec::new();    // their index in `boots`
    for (i, b) in src.iter().enumerate() {
        let id = b["boot"].as_str().unwrap_or("");
        let (start, state) = (b["start"].as_u64().unwrap_or(0), state_of(b));
        let end = b["end"].as_u64();
        let events = b["events"].as_object().cloned().unwrap_or_default();
        let total: u64 = events.values().filter_map(Value::as_u64).sum();
        let mut o = json!({"boot": id, "start": start, "state": state, "events": events, "event_total": total,
                           "curves": curve_states(&jl, id),
                           "curve_values": curve_values(&jl, id), "pstore": []});
        if b["versions"].is_object() { o["versions"] = b["versions"].clone(); }
        if b["fpdt"].is_object() { o["fpdt"] = b["fpdt"].clone(); }
        if let Some(e) = end { o["end"] = json!(e); o["duration"] = json!(e.saturating_sub(start)); }
        else if state == "running" { o["duration"] = json!(now.saturating_sub(start)); }
        if state == "unclean" {
            spans.push((start, src.get(i + 1).and_then(|n| n["start"].as_u64()).unwrap_or(u64::MAX)));
            span_boot.push(boots.len());
        }
        boots.push(o);
    }

    let mut entries: Vec<Value> = pstore["entries"].as_array().cloned().unwrap_or_default();
    for (ei, e) in entries.iter_mut().enumerate() {
        let Some(si) = e["t"].as_u64().and_then(|t| link_dirty(&spans, t)) else { continue };
        let bi = span_boot[si];
        e["boot"] = boots[bi]["boot"].clone();
        boots[bi]["pstore"].as_array_mut().unwrap().push(json!(ei));
    }

    boots.reverse();
    json!({"ok": true, "current": current, "boots": boots, "previous_unclean": previous_unclean(&src, current),
           "pstore": {"available": pstore["available"].as_bool().unwrap_or(false), "entries": entries}})
}

#[cfg(test)]
mod tests {
    use super::*;

    fn exposure() -> Value {
        json!({"boots": [
            {"boot": "b1", "start": 1000, "end": 5000, "clean": true, "events": {"aer:warn": 3, "xid:critical": 1}, "segs": []},
            {"boot": "b2", "start": 10000, "end": 12000, "clean": false, "segs": []},
            {"boot": "b3", "start": 20000, "segs": []},
            {"boot": "b4", "start": 30000, "end": 31000, "clean": false, "segs": []},
            {"boot": "b5", "start": 40000, "segs": []},
        ]})
    }
    const JOURNAL: &str = concat!(
        "{\"t\":1100,\"boot\":\"b1\",\"kind\":\"cpu_co\",\"state\":\"profile:mild\"}\n",
        "{\"t\":1200,\"boot\":\"b1\",\"kind\":\"cpu_co\",\"state\":\"profile:mild\"}\n",
        "{\"t\":1300,\"boot\":\"b1\",\"kind\":\"cpu_co\",\"state\":\"reset\"}\n",
        "{\"t\":1400,\"boot\":\"b1\",\"kind\":\"gpu_curve\",\"state\":\"profile:oc\"}\n",
        "not json\n",
        "{\"t\":10100,\"boot\":\"b2\",\"kind\":\"cpu_co\",\"state\":\"profile:hard\"}\n",
        "{\"t\":30100,\"boot\":\"b4\",\"kind\":\"cpu_co\",\"state\":\"profile:daily\",\"fp\":\"0a1b2c3d\",\"values\":{\"0.0.0\":-25,\"0.0.1\":-20}}\n");

    #[test]
    fn flight_attachment_preserves_interval_only_on_matching_boot() {
        let mut out = json!({"boots": [
            {"boot":"a", "state":"unclean"},
            {"boot":"b", "state":"clean"}]});
        let flight = json!({"boot":"a", "interval":60,
            "samples":[{"s":1,"t":1000},{"s":2,"t":1060}]});
        attach_flight(&mut out, &flight);
        assert_eq!(out["boots"][0]["flight_interval"],60);
        assert_eq!(out["boots"][0]["flight"].as_array().unwrap().len(),2);
        assert!(out["boots"][1].get("flight").is_none());
        assert!(out["boots"][1].get("flight_interval").is_none());
    }

    #[test]
    fn fpdt_boot_record() {
        let rec = |fs: u64, launch: u64, ebs: u64| move |k: &str| match k {
            "firmware_start" => Some(fs), "bootloader_launch" => Some(launch), "exitbootservice_end" => Some(ebs), _ => None };
        assert_eq!(fpdt_from(rec(2_000_000, 12_345_678_901, 13_600_000_000)), Some(json!({"firmware_ms": 12345, "loader_ms": 1254})));
        assert_eq!(fpdt_from(rec(0, 9_000_000_000, 0)), Some(json!({"firmware_ms": 9000})));   // no ExitBootServices yet
        assert_eq!(fpdt_from(rec(0, 0, 0)), None);                                             // an empty record
        assert_eq!(fpdt_from(rec(5_000_000_000, 4_000_000_000, 6_000_000_000)), None);         // loader before reset end
        assert_eq!(fpdt_from(rec(0, 700_000_000_000, 0)), None);
        assert_eq!(fpdt_from(|_| None), None);
        let mut ex = exposure();
        ex["boots"][0]["fpdt"] = json!({"firmware_ms": 12345});
        let r = build(&ex, "", "b5", 40600, &json!({}));
        assert_eq!(r["boots"][4]["fpdt"]["firmware_ms"], 12345);
        assert!(r["boots"][3].get("fpdt").is_none());
    }

    #[test]
    fn rows_states_and_curves() {
        let r = build(&exposure(), JOURNAL, "b5", 40600, &json!({"available": false, "entries": []}));
        let b = r["boots"].as_array().unwrap();
        assert_eq!(b.len(), 5);
        assert_eq!(b[0]["boot"], "b5");   // newest first
        assert_eq!(b[0]["state"], "running");
        assert_eq!(b[0]["duration"], 600);
        assert_eq!(b[1]["state"], "unclean");
        assert_eq!(b[2]["state"], "unknown");   // left open: the guard did not run
        assert!(b[2].get("duration").is_none());
        assert_eq!(b[3]["state"], "unclean");
        assert_eq!(b[3]["curves"]["cpu_co"], "profile:hard");
        assert!(b[3]["curve_values"]["cpu_co"].get("values").is_none());   // an older line: no values
        // A crash under per-core values: the boot keeps which core had which offset, and the fingerprint.
        assert_eq!(b[1]["curves"]["cpu_co"], "profile:daily #0a1b2c3d");
        assert_eq!(b[1]["curve_values"]["cpu_co"]["values"]["0.0.1"], -20);
        assert_eq!(b[4]["state"], "clean");
        assert_eq!(b[4]["duration"], 4000);
        assert_eq!(b[4]["event_total"], 4);
        assert_eq!(b[4]["curves"]["cpu_co"], "profile:mild → reset");   // repeats collapsed
        assert_eq!(b[4]["curves"]["gpu_curve"], "profile:oc");
        assert_eq!(b[2]["curves"], json!({}));   // no journal lines = stock
        assert_eq!(r["previous_unclean"]["boot"], "b4");
        assert_eq!(r["previous_unclean"]["end"], 31000);
        assert_eq!(r["pstore"]["available"], false);
    }

    #[test]
    fn previous_unclean_only_when_the_boot_before_is() {
        let ok = build(&exposure(), "", "b3", 20100, &json!({}));
        assert_eq!(ok["previous_unclean"]["boot"], "b2");
        let none = build(&exposure(), "", "b2", 10100, &json!({}));
        assert!(none["previous_unclean"].is_null());   // b1 was clean
        // The current boot has no entry yet: the last one listed is the previous boot.
        let missing = build(&exposure(), "", "b6", 50000, &json!({}));
        assert!(missing["previous_unclean"].is_null());   // b5 is only "unknown"
        let empty = build(&json!({}), "", "b1", 1, &json!({}));
        assert_eq!(empty["boots"].as_array().unwrap().len(), 0);
        assert!(empty["previous_unclean"].is_null());
        let broken = build(&json!({"boots": [{"start": 1}, "x", {"boot": 5}]}), "garbage\n{", "b1", 1, &Value::Null);
        assert_eq!(broken["boots"].as_array().unwrap().len(), 0);
    }

    #[test]
    fn summary_uses_boot_order_and_normalizes_a_missing_end() {
        let exposure = json!({"boots": [
            {"boot": "current", "start": 30},
            {"boot": "crashed", "start": 20, "clean": false, "end": "invalid", "segs": [{"state": "large data"}]},
            "legacy junk",
            {"boot": "clean", "start": 10, "clean": true, "end": 19},
        ]});
        let fixture = exposure.to_string();
        let summary = summarize(&fixture, "current");
        assert_eq!(summary, Some(json!({"boot": "crashed", "end": null})));
        assert_eq!(build(&exposure, "", "current", 40, &Value::Null)["previous_unclean"], summary.unwrap());
        assert!(summarize(&fixture, "clean").is_none());
        assert!(summarize(&fixture, "unrecorded").is_none());
    }

    #[test]
    fn pstore_records_go_to_the_unclean_boot_they_belong_to() {
        let p = json!({"available": true, "entries": [
            {"name": "in-b2", "t": 11500},
            {"name": "gap-after-b2", "t": 15000},     // between b2's end and b3's start: still b2's lifetime
            {"name": "in-b4", "t": 30500},
            {"name": "near-b4", "t": 29800},          // before b4 started, within a day: nearest unclean boot
            {"name": "far-away", "t": 500000}         // more than a day from every unclean boot: not attributed
        ]});
        let r = build(&exposure(), "", "b5", 40100, &p);
        let e = r["pstore"]["entries"].as_array().unwrap();
        assert_eq!(e[0]["boot"], "b2");
        assert_eq!(e[1]["boot"], "b2");
        assert_eq!(e[2]["boot"], "b4");
        assert_eq!(e[3]["boot"], "b4");
        assert!(e[4].get("boot").is_none());
        let b = r["boots"].as_array().unwrap();
        assert_eq!(b[3]["pstore"], json!([0, 1]));
        assert_eq!(b[1]["pstore"], json!([2, 3]));
        assert_eq!(b[0]["pstore"], json!([]));
    }

    #[test]
    fn link_picks_the_containing_then_the_nearest() {
        let spans = [(100, 200), (200, 300)];
        assert_eq!(link_dirty(&spans, 150), Some(0));
        assert_eq!(link_dirty(&spans, 200), Some(1));
        assert_eq!(link_dirty(&spans, 99), Some(0));
        assert_eq!(link_dirty(&spans, 300 + LINK_SLACK_S + 1), None);
        assert_eq!(link_dirty(&[], 5), None);
        assert_eq!(link_dirty(&[(100, u64::MAX)], 5_000_000), Some(0));   // the last boot has no upper bound
    }
}
