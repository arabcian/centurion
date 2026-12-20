//! centurion-cooltest - cooling health test. Runs as the user (never through pkexec).
//!
//!   centurion-cooltest status               {"ok", "context", "key", "limit_c", "baseline", "runs", "others", "latest", "assessment"}
//!                                           ("others": the newest runs under other settings, each with "differs")
//!   centurion-cooltest run [--seconds N]    JSON lines: {"phase", ...} progress, then {"ok", "run", "assessment"}
//!   centurion-cooltest baseline             make the newest clean run of the current settings the baseline
//!   centurion-cooltest forget               drop every stored run and fan-test result of the current settings
//!   centurion-cooltest fans                 {"ok", "fans": [{"id", "rpm"}]} - a read of the fans now
//!   centurion-cooltest fanmax --key K --peaks-json '{"id": rpm, ...}'
//!                                           the fan test's peak rpm per fan identity; K is the context key
//!                                           from `status` when the test started (a different key now: nothing
//!                                           is stored). The first test under a key is its baseline.
//!
//! `run` loads every CPU thread with a fixed, light-weight floating-point loop (about four minutes by
//! default), samples die temperature, fans and clock every 2 s, and stores the steady-state result.
//! Nothing is written to the hardware; the load stops when the process does.
//! The fan test itself (fans to maximum, then back) is done by the GUI through the Home page, which
//! has the root rights for it; this tool only reads the fans and judges the peaks it is given.
//! How runs are compared (firmware settings, pinned die, noise): see the `cooling` module.

use centurion_helpers::cooling::{self as cool, Context, Fan, LoadEnd, LoadProbe, Sample};
use serde_json::{json, Value};
use std::io::Write;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const DEFAULT_SECONDS: u64 = 240;
const MIN_SECONDS: u64 = 120;
const MAX_SECONDS: u64 = 900;
const SAMPLE_EVERY: Duration = Duration::from_secs(2);
/// Cool-down before the load: down to this die temperature, at most COOLDOWN_MAX.
const COOLDOWN_TARGET_C: f64 = 50.0;
const COOLDOWN_MAX: Duration = Duration::from_secs(120);
/// Runs under other settings listed by `status` (newest first).
const OTHERS_SHOWN: usize = 10;
/// Other programs keeping this many CPUs busy over the run make it noisy.
const NOISY_BUSY_CPUS: f64 = 1.0;

fn emit(v: &Value) {
    let mut out = std::io::stdout().lock();
    let _ = writeln!(out, "{v}");
    let _ = out.flush();
}

fn now_epoch() -> i64 { SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64) }

/// The same fixed work on every run; changing it means bumping `cooling::LOAD_REV`.
fn burn(stop: &AtomicBool) {
    let mut a = [1.0_f64; 8];
    while !stop.load(Ordering::Relaxed) {
        for _ in 0..20_000 {
            for (k, x) in a.iter_mut().enumerate() { *x = *x * 1.000_000_1 + 1e-7 * (k as f64 + 1.0); }
            if a[0] > 1e6 { a = [1.0; 8]; }
        }
        std::hint::black_box(&a);
    }
}

fn status() -> Value {
    let ctx = cool::capture_context();
    let key = ctx.key();
    let runs = match cool::load_runs(&cool::store_path()) {
        Ok(r) => r,
        Err(e) => return json!({"ok": false, "store_error": true, "error": format!("the cooling history cannot be read: {e}"),
                                "context": ctx.to_json(), "key": key, "limit_c": ctx.limit_c()}),
    };
    let mine: Vec<&Value> = runs.iter().filter(|r| r["key"] == key.as_str()).collect();
    // Runs under other settings are kept but never compared; listed so they do not look lost.
    let now_ctx = ctx.to_json();
    let others: Vec<Value> = runs.iter().rev().filter(|r| r["key"] != key.as_str()).take(OTHERS_SHOWN).map(|r| {
        let mut r = r.clone();
        r["differs"] = json!(cool::context_diff(&r["ctx"], &now_ctx));
        r
    }).collect();
    let fans = cool::fans();
    let mut v = json!({
        "ok": true, "context": ctx.to_json(), "key": key, "limit_c": ctx.limit_c(),
        "has_sensor": centurion_helpers::bench::cpu_temp_c().is_some(),
        "fans": fans.len(), "fan_ids": fans.iter().map(|f| &f.id).collect::<Vec<_>>(),
        "baseline": cool::baseline_for(&runs, &key), "runs": mine, "others": others, "total_runs": runs.len(),
    });
    if let Some((last, a)) = cool::latest_assessment(&runs, &key, ctx.limit_c()) {
        v["latest"] = last;
        v["assessment"] = cool::assessment_json(&a);
    }
    v
}

fn run(seconds: u64) -> Value {
    if std::path::Path::new(centurion_helpers::stability::INFLIGHT).exists() {
        return json!({"ok": false, "error": "a calibration run is in progress; try again when it is finished"});
    }
    if centurion_helpers::bench::cpu_temp_c().is_none() {
        return json!({"ok": false, "error": "no CPU temperature sensor found (k10temp / zenpower / coretemp)"});
    }
    let ctx: Context = cool::capture_context();
    let key = ctx.key();
    let limit = ctx.limit_c();
    let abort_at = ctx.abort_c();
    // Refuse before the load when the history cannot be written over safely.
    if let Err(e) = cool::load_runs(&cool::store_path()) {
        return json!({"ok": false, "error": format!("the cooling history cannot be read, so no test was started: {e}")});
    }

    // Low priority: the desktop stays usable while every thread is busy.
    unsafe { libc::setpriority(libc::PRIO_PROCESS, 0, 10); }
    let foreign = centurion_helpers::bench::Foreign::snapshot(&[]);
    let t_all = Instant::now();

    emit(&json!({"phase": "cooldown", "total": COOLDOWN_MAX.as_secs()}));
    let (start, _) = centurion_helpers::bench::thermal_gate(COOLDOWN_TARGET_C, COOLDOWN_MAX);
    // A valid starting temperature is required: without it the warm-start check compares against 0 °C.
    let Some(start_temp) = start.or_else(centurion_helpers::bench::cpu_temp_c) else {
        return json!({"ok": false, "error": "the CPU temperature sensor stopped answering before the load; no test was run"});
    };

    struct Live { t0: Instant, start_temp: f64, seconds: u64 }
    impl LoadProbe for Live {
        fn elapsed(&self) -> f64 { self.t0.elapsed().as_secs_f64() }
        fn wait(&mut self) { std::thread::sleep(SAMPLE_EVERY); }
        fn temp(&mut self) -> Option<f64> { centurion_helpers::bench::cpu_temp_c() }
        fn fans(&mut self) -> Vec<Fan> { cool::fans() }
        fn mhz(&mut self) -> Option<f64> { cool::avg_mhz() }
        fn key(&mut self) -> String { cool::capture_context().key() }
        fn progress(&mut self, s: &Sample) {
            emit(&json!({"phase": "load", "elapsed": s.t, "total": self.seconds, "temp": s.temp, "fan": s.fan, "mhz": s.mhz,
                         "start_temp": self.start_temp}));
        }
    }
    let stop = AtomicBool::new(false);
    let (samples, end) = std::thread::scope(|s| {
        for _ in 0..ctx.threads { s.spawn(|| burn(&stop)); }
        let mut probe = Live { t0: Instant::now(), start_temp, seconds };
        let out = cool::sample_load(&mut probe, seconds as f64, abort_at, &key);
        stop.store(true, Ordering::Relaxed);  // the scope joins the load threads before returning
        out
    });

    match end {
        LoadEnd::Completed => {}
        LoadEnd::TooHot(t) => return json!({"ok": false, "error": format!("stopped for safety: the CPU reached {t:.0} °C (the limit for this test is {abort_at:.0} °C, firmware target {limit:.0} °C)")}),
        LoadEnd::SensorLost(t) => return json!({"ok": false, "error": format!("the CPU temperature sensor stopped answering after {t:.0} s; the load was stopped and nothing was stored")}),
        LoadEnd::ContextChanged(_, _) => {
            let diff = cool::context_diff(&ctx.to_json(), &cool::capture_context().to_json());
            return json!({"ok": false, "context_changed": diff,
                          "error": "the power source, power profile or a firmware limit changed during the test; the result is not comparable and was not stored"});
        }
    }
    if !cool::coverage_ok(&samples, seconds as f64, SAMPLE_EVERY.as_secs_f64()) {
        return json!({"ok": false, "error": "too few temperature samples covered the test; nothing was stored"});
    }
    let Some(m) = cool::summarise(&samples, start_temp) else {
        return json!({"ok": false, "error": "no temperature samples were collected"});
    };
    let busy = foreign.busy_cpus(&[], t_all.elapsed().as_secs_f64());
    let noisy = busy >= NOISY_BUSY_CPUS;

    let path = cool::store_path();
    let _lock = match cool::lock_store(&path) { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    // The settings are checked once more right before the result is stored.
    if cool::capture_context().key() != key {
        return json!({"ok": false, "error": "the settings changed at the end of the test; the result is not comparable and was not stored"});
    }
    let mut runs = match cool::load_runs(&path) {
        Ok(r) => r,
        Err(e) => return json!({"ok": false, "error": format!("the test finished but the cooling history cannot be read, so it was not overwritten: {e}")}),
    };
    let mut r = cool::run_json(now_epoch(), &ctx, &m, noisy, seconds);
    r["other_busy_cpus"] = json!((busy * 10.0).round() / 10.0);
    r["fans"] = json!(cool::fan_means(cool::steady_window(&samples)));
    r["limit_secs"] = json!((cool::secs_at_limit(&samples, limit) * 10.0).round() / 10.0);
    let stored = match cool::add_run(&mut runs, r) {
        Ok(stored) => stored,
        Err(e) => return json!({"ok": false, "error": e}),
    };
    if let Err(e) = cool::save_runs(&path, &runs) {
        return json!({"ok": false, "error": format!("the test finished but its result could not be saved: {e}")});
    }
    let mut out = json!({"ok": true, "run": stored, "limit_c": limit});
    if let Some((_, a)) = cool::latest_assessment(&runs, &key, limit) { out["assessment"] = cool::assessment_json(&a); }
    out
}

fn edit_store(f: impl FnOnce(&mut Vec<Value>, &str) -> Result<(), String>) -> Value {
    let key = cool::capture_context().key();
    let path = cool::store_path();
    let result = cool::lock_store(&path).and_then(|_lock| {
        let mut runs = cool::load_runs(&path)?;
        f(&mut runs, &key).and_then(|_| cool::save_runs(&path, &runs))
    });
    match result {
        Ok(()) => json!({"ok": true}),
        Err(e) => json!({"ok": false, "error": e}),
    }
}

fn forget() -> Value {
    let key = cool::capture_context().key();
    let (path, fan_path) = (cool::store_path(), cool::fanmax_path());
    let result = cool::lock_store(&path).and_then(|_lock| {
        let mut runs = cool::load_runs(&path)?;
        let mut peaks = cool::load_fanmax(&fan_path)?;
        cool::forget(&mut runs, &key);
        if let Some(o) = peaks.as_object_mut() { o.remove(&key); }
        cool::save_runs(&path, &runs).and_then(|_| cool::save_fanmax(&fan_path, &peaks))
    });
    match result {
        Ok(()) => json!({"ok": true}),
        Err(e) => json!({"ok": false, "error": e}),
    }
}

fn fans() -> Value {
    json!({"ok": true, "fans": cool::fans().into_iter().map(|f| json!({"id": f.id, "rpm": f.rpm})).collect::<Vec<_>>()})
}

/// The fan test's peaks against the baseline of the settings the test started under (the first test under
/// them becomes it). Peaks are keyed by fan identity (see `fans`).
fn fanmax(args: &[String]) -> Value {
    let arg = |name: &str| args.iter().position(|a| a == name).and_then(|i| args.get(i + 1));
    let usage = json!({"ok": false, "error": "usage: fanmax --key KEY --peaks-json '{\"fan id\": rpm, ...}'"});
    let (Some(key), Some(raw)) = (arg("--key"), arg("--peaks-json")) else { return usage };
    let Ok(Value::Object(obj)) = serde_json::from_str::<Value>(raw) else { return usage };
    let peaks: Option<std::collections::BTreeMap<String, f64>> = obj.iter().map(|(k, v)| Some((k.clone(), v.as_f64()?))).collect();
    let Some(peaks) = peaks else { return usage };
    if peaks.is_empty() { return json!({"ok": false, "error": "no fan speeds were measured"}); }
    let path = cool::fanmax_path();
    let _lock = match cool::lock_store(&path) { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    if cool::capture_context().key() != *key {
        return json!({"ok": false, "error": "the power source, power profile or a firmware limit changed during the fan test; nothing was stored"});
    }
    let mut store = match cool::load_fanmax(&path) {
        Ok(s) => s,
        Err(e) => return json!({"ok": false, "error": format!("the fan test history cannot be read, so it was not overwritten: {e}")}),
    };
    let base = match cool::fan_peak_baseline(&store, key) {
        cool::PeakBaseline::Fans(b) => b,
        // No baseline, or one from before fans had identities (which number was which fan is unknown):
        // this test becomes the baseline and nothing is compared.
        b => {
            if peaks.values().any(|v| !v.is_finite() || *v < cool::MIN_FAN_RPM) {
                return json!({"ok":false,"error":"One or more fans could not be measured at a valid reference speed; no baseline stored"});
            }
            store[key.as_str()] = json!({"t": now_epoch(), "peaks": peaks});
            return match cool::save_fanmax(&path, &store) {
                Ok(()) => json!({"ok": true, "baseline": true, "replaced_legacy": b == cool::PeakBaseline::Legacy, "peaks": peaks}),
                Err(e) => json!({"ok": false, "error": e}),
            };
        }
    };
    match cool::check_fan_peaks(&base, &peaks) {
        Some(c) => json!({"ok": true, "baseline": false, "peaks": peaks, "base_peaks": base, "drops_pct": c.drops_pct, "warn": c.warn,
                          "warn_pct": cool::FAN_PEAK_WARN_PCT}),
        None => json!({"ok": false, "error": "the fans differ from the baseline or a reference speed could not be measured; press \"Forget results for these settings\" to start over"}),
    }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let v = match args.first().map(String::as_str) {
        Some("status") => status(),
        Some("run") => {
            let secs = match args.iter().position(|a| a == "--seconds") {
                Some(i) => match args.get(i + 1).and_then(|s| s.parse::<u64>().ok()).filter(|n| (MIN_SECONDS..=MAX_SECONDS).contains(n)) {
                    Some(n) => n,
                    None => { emit(&json!({"ok": false, "error": format!("--seconds must be {MIN_SECONDS}..{MAX_SECONDS}")})); std::process::exit(1); }
                },
                None => DEFAULT_SECONDS,
            };
            run(secs)
        }
        Some("baseline") => edit_store(|runs, key| if cool::promote_latest(runs, key) { Ok(()) } else { Err("no clean run for the current settings yet".into()) }),
        Some("forget") => forget(),
        Some("fans") => fans(),
        Some("fanmax") => fanmax(&args),
        _ => {
            eprintln!("usage: centurion-cooltest status | run [--seconds N] | baseline | forget | fans | fanmax --key KEY --peaks-json JSON");
            std::process::exit(2);
        }
    };
    emit(&v);
    std::process::exit(if v["ok"] == true { 0 } else { 1 });
}
