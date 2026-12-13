//! Fixed tracepoint captures for the Runtime Diagnostics page. An isolated
//! tracefs instance keeps active system tracers and their buffers untouched.

use serde_json::{json, Value};
use std::collections::{HashMap, HashSet, VecDeque};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::Duration;

const STORAGE: &[&str] = &["block/block_bio_queue", "writeback/writeback_dirty_folio", "writeback/writeback_dirty_page"];
const LATENCY: &[&str] = &[
    "sched/sched_wakeup", "sched/sched_wakeup_new", "sched/sched_switch", "sched/sched_process_exit",
    "workqueue/workqueue_execute_start", "workqueue/workqueue_execute_end",
    "timer/timer_start", "timer/timer_expire_entry", "timer/timer_cancel",
    "timer/hrtimer_start", "timer/hrtimer_expire_entry", "timer/hrtimer_cancel",
    "power/cpu_idle", "irq/irq_handler_entry",
];
const USB: &[&str] = &["rpm/rpm_status", "rpm/rpm_suspend", "rpm/rpm_resume", "rpm/rpm_return_int"];
const MAX_TRACE: u64 = 8 << 20;

fn write(path: impl AsRef<Path>, data: &str) -> io::Result<()> {
    OpenOptions::new().write(true).open(path)?.write_all(data.as_bytes())
}

struct Instance(PathBuf);
impl Drop for Instance {
    fn drop(&mut self) {
        let _ = write(self.0.join("tracing_on"), "0");
        let _ = write(self.0.join("events/enable"), "0");
        let _ = fs::remove_dir(&self.0);
    }
}

pub fn run(kind: &str) -> Value {
    capture(kind).unwrap_or_else(|error| json!({"ok": false, "error": error}))
}

fn capture(kind: &str) -> Result<Value, String> {
    if unsafe { libc::geteuid() } != 0 {
        return Err("The trace capture requires the privileged helper.".into());
    }
    let (events, seconds) = match kind {
        "runtime_io_trace" => (STORAGE, 4),
        "runtime_latency_trace" => (LATENCY, 4),
        "runtime_usb_trace" => (USB, 10),
        _ => return Err("Unknown runtime trace.".into()),
    };
    let root = ["/sys/kernel/tracing/instances", "/sys/kernel/debug/tracing/instances"].into_iter()
        .map(Path::new).find(|p| p.is_dir()).ok_or("Tracefs instances are unavailable. Check the tracefs mount and kernel tracing support.")?;
    let path = root.join("centurion-runtime");
    // A capture that never reached its cleanup (the release profile aborts on panic, a kill or power loss)
    // leaves the instance behind with its events enabled, and every later capture failed on EEXIST until a
    // reboot. The page starts one capture at a time, so an existing instance is a stale one: switch it off first.
    if path.is_dir() { drop(Instance(path.clone())); }
    fs::create_dir(&path).map_err(|e| format!("Cannot open the Centurion trace instance: {e}"))?;
    let instance = Instance(path);
    let path = &instance.0;
    let configure = |name: &str, value: &str| write(path.join(name), value).map_err(|e| format!("Trace setup ({name}): {e}"));
    configure("tracing_on", "0")?;
    configure("current_tracer", "nop")?;
    configure("events/enable", "0")?;
    configure("trace_clock", "mono")?;
    configure("buffer_size_kb", "128")?;
    let mut enabled = Vec::new();
    for event in events {
        // New kernels renamed the writeback event. Use only one on systems exposing both.
        if *event == "writeback/writeback_dirty_page" && enabled.contains(&"writeback/writeback_dirty_folio") { continue; }
        if write(path.join("events").join(event).join("enable"), "1").is_ok() { enabled.push(*event); }
    }
    if enabled.is_empty() { return Err("The kernel exposes none of the required tracepoints.".into()); }
    let mut usb = if kind == "runtime_usb_trace" { usb_devices() } else { HashSet::new() };
    configure("tracing_on", "1")?;
    std::thread::sleep(Duration::from_secs(seconds));
    configure("tracing_on", "0")?;
    if kind == "runtime_usb_trace" { usb.extend(usb_devices()); }

    let mut data = Vec::new();
    File::open(path.join("trace")).and_then(|f| f.take(MAX_TRACE + 1).read_to_end(&mut data))
        .map_err(|e| format!("Reading trace: {e}"))?;
    let truncated = data.len() as u64 > MAX_TRACE;
    data.truncate(MAX_TRACE as usize);
    let data = String::from_utf8_lossy(&data);
    let overrun = data.lines().find_map(|line| line.strip_prefix("# entries-in-buffer/entries-written: "))
        .and_then(|line| line.split_whitespace().next())
        .and_then(|counts| counts.split_once('/'))
        .and_then(|(in_buffer, written)| Some(written.parse::<u64>().ok()?.saturating_sub(in_buffer.parse().ok()?)))
        .unwrap_or(0);
    let report = summarize(&data, &usb);
    Ok(json!({"ok": true, "seconds": seconds, "events": enabled, "overrun": overrun, "truncated": truncated, "report": report}))
}

fn usb_devices() -> HashSet<String> {
    fs::read_dir("/sys/bus/usb/devices").into_iter().flatten().flatten()
        .filter_map(|entry| entry.file_name().into_string().ok()).collect()
}

struct Event<'a> {
    task: &'a str,
    tid: &'a str,
    cpu: u32,
    time: f64,
    name: &'a str,
    payload: &'a str,
}

fn event(line: &str) -> Option<Event<'_>> {
    if line.trim_start().starts_with('#') { return None; }
    let (task, rest) = line.split_once(" [")?;
    let (task_name, tid) = task.trim().rsplit_once('-')?;
    let tid = tid.trim();
    if !tid.bytes().all(|c| c.is_ascii_digit()) { return None; }
    let (cpu, rest) = rest.split_once(']')?;
    let cpu = cpu.parse().ok()?;
    let (stamped, rest) = rest.split_once(": ")?;
    let time = stamped.split_whitespace().next_back()?.parse::<f64>().ok()?;
    let (name, payload) = rest.split_once(": ")?;
    Some(Event { task: task_name.trim(), tid, cpu, time, name, payload: payload.trim() })
}

fn field<'a>(text: &'a str, key: &str) -> Option<&'a str> {
    text.split_whitespace().find_map(|s| s.strip_prefix(key))
}

fn process_key(e: &Event<'_>) -> String { format!("{} [{}]", e.task, e.tid) }

#[derive(Default)]
struct Timing { count: u64, max_us: u64 }

fn duration(result: &mut HashMap<String, Timing>, key: String, start: f64, end: f64) {
    if end < start { return; }
    let row = result.entry(key).or_default();
    row.count += 1;
    row.max_us = row.max_us.max(((end - start) * 1_000_000.0).round() as u64);
}

fn counts(map: HashMap<(String, String), u64>) -> Vec<Value> {
    let mut rows: Vec<_> = map.into_iter().collect();
    rows.sort_unstable_by(|a, b| b.1.cmp(&a.1).then_with(|| a.0.cmp(&b.0)));
    rows.into_iter().take(32).map(|((task, detail), count)| json!({"task": task, "detail": detail, "count": count})).collect()
}

fn timings(map: HashMap<String, Timing>) -> Vec<Value> {
    let mut rows: Vec<_> = map.into_iter().collect();
    rows.sort_unstable_by(|a, b| b.1.max_us.cmp(&a.1.max_us).then_with(|| a.0.cmp(&b.0)));
    rows.into_iter().take(20).map(|(label, n)| json!({"label": label, "count": n.count, "max_us": n.max_us})).collect()
}

fn block_device(number: &str) -> String {
    let normalized = number.replace(',', ":");
    if normalized.split_once(':').is_some_and(|(major, minor)| major.parse::<u32>().is_ok() && minor.parse::<u32>().is_ok()) {
        if let Ok(target) = fs::read_link(Path::new("/sys/dev/block").join(&normalized)) {
            if let Some(name) = target.file_name() { return name.to_string_lossy().into_owned(); }
        }
    }
    normalized
}

type Counts = HashMap<(String, String), u64>;

// Some architectures trace the interrupt handler before emitting the idle-exit
// marker. Keep a short window on both sides without treating proximity as proof.
const IDLE_WINDOW: f64 = 0.001;

#[derive(Default)]
struct IdleActivity {
    entered: bool,
    last_exit: Option<f64>,
    pending: VecDeque<(f64, String, String)>,
}

impl IdleActivity {
    fn note(&mut self, time: f64, class: &str, source: String, counts: &mut Counts) {
        if self.last_exit.is_some_and(|exit| (0.0..=IDLE_WINDOW).contains(&(time - exit))) {
            *counts.entry((class.to_owned(), source)).or_insert(0) += 1;
        } else if self.entered {
            while self.pending.front().is_some_and(|(t, _, _)| time - t > IDLE_WINDOW) { self.pending.pop_front(); }
            if self.pending.len() >= 64 { self.pending.pop_front(); }
            self.pending.push_back((time, class.to_owned(), source));
        }
    }

    fn transition(&mut self, entering: bool, time: f64, counts: &mut Counts) {
        if !entering && self.entered {
            for (t, class, source) in self.pending.drain(..) {
                if (0.0..=IDLE_WINDOW).contains(&(time - t)) { *counts.entry((class, source)).or_insert(0) += 1; }
            }
            self.last_exit = Some(time);
        } else {
            self.last_exit = None;
            self.pending.clear();
        }
        self.entered = entering;
    }
}

fn summarize(data: &str, usb: &HashSet<String>) -> Value {
    let mut writes = HashMap::new();
    let mut dirty = HashMap::new();
    let mut waiting = HashMap::new();
    let mut waits = HashMap::new();
    let mut work_start = HashMap::new();
    let mut work = HashMap::new();
    let mut armed = HashMap::new();
    let mut timers = HashMap::new();
    let mut runtime_pm = Vec::new();
    let mut idle: HashMap<u32, IdleActivity> = HashMap::new();
    let mut idle_sources = HashMap::new();
    let mut pm_total = 0;
    let mut capture_start = None;

    for e in data.lines().filter_map(event) {
        let first = *capture_start.get_or_insert(e.time);
        let p = e.payload;
        match e.name {
            "cpu_idle" => {
                if let Some(state) = field(p, "state=") {
                    idle.entry(e.cpu).or_default().transition(state != "4294967295" && state != "-1", e.time, &mut idle_sources);
                }
            }
            "irq_handler_entry" => {
                if let (Some(irq), Some((_, name))) = (field(p, "irq="), p.split_once(" name=")) {
                    idle.entry(e.cpu).or_default().note(e.time, "irq", format!("{irq} {name}"), &mut idle_sources);
                }
            }
            "block_bio_queue" => {
                let f: Vec<_> = p.split_whitespace().take(5).collect();
                if let [disk, op, _, "+", sectors] = f.as_slice() {
                    if op.starts_with('W') {
                        if let Ok(n) = sectors.parse::<u64>() {
                            *writes.entry((process_key(&e), disk.to_string())).or_insert(0u64) += n.saturating_mul(512);
                        }
                    }
                }
            }
            "writeback_dirty_folio" | "writeback_dirty_page" => {
                if let Some((dev, _)) = p.strip_prefix("bdi ").and_then(|s| s.split_once(": ")) {
                    *dirty.entry((process_key(&e), dev.into())).or_insert(0) += 1;
                }
            }
            "sched_wakeup" | "sched_wakeup_new" => {
                if let Some(pid) = field(p, "pid=").filter(|n| *n != "0") { waiting.entry(pid).or_insert(e.time); }
            }
            "sched_process_exit" => {
                if let Some(pid) = field(p, "pid=") { waiting.remove(pid); }
            }
            "sched_switch" => {
                if let Some(pid) = field(p, "next_pid=") {
                    if let Some(start) = waiting.remove(pid) {
                        let name = p.split_once("next_comm=").and_then(|(_, s)| s.split_once(" next_pid=")).map_or("?", |(c, _)| c);
                        duration(&mut waits, format!("{name} [{pid}]"), start, e.time);
                    }
                }
                if field(p, "prev_state=").is_some_and(|s| s == "R" || s == "R+") {
                    if let Some(pid) = field(p, "prev_pid=").filter(|n| *n != "0") { waiting.insert(pid, e.time); }
                }
            }
            "workqueue_execute_start" | "workqueue_execute_end" => {
                if let Some((item, function)) = p.strip_prefix("work struct ").and_then(|s| s.split_once(": function ")) {
                    let key = (e.tid, item);
                    if e.name.ends_with("_start") { work_start.insert(key, e.time); }
                    else if let Some(start) = work_start.remove(&key) { duration(&mut work, function.trim().into(), start, e.time); }
                }
            }
            "timer_start" | "hrtimer_start" | "timer_cancel" | "hrtimer_cancel" | "timer_expire_entry" | "hrtimer_expire_entry" => {
                let high_resolution = e.name.starts_with("hr");
                if let Some(address) = field(p, if high_resolution { "hrtimer=" } else { "timer=" })
                    .filter(|a| !matches!(*a, "(ptrval)" | "0000000000000000" | "00000000" | "0x0" | "(null)"))
                {
                    let key = (high_resolution, address);
                    if e.name.ends_with("_start") { armed.insert(key, (process_key(&e), field(p, "function=").unwrap_or("?"))); }
                    else if let Some((task, function)) = armed.remove(&key) {
                        if e.name.ends_with("_expire_entry") && field(p, "function=") == Some(function) {
                            idle.entry(e.cpu).or_default().note(e.time, "timer", format!("{task} · {function}"), &mut idle_sources);
                            *timers.entry((task, function.to_owned())).or_insert(0) += 1;
                        }
                    }
                }
            }
            "rpm_status" | "rpm_suspend" | "rpm_resume" | "rpm_return_int" => {
                let dev = if e.name == "rpm_return_int" { p.split_once(':').and_then(|(_, s)| s.split_whitespace().next()) }
                          else { p.split_whitespace().next() };
                let Some(dev) = dev.filter(|d| usb.contains(*d)) else { continue };
                let (event, value) = match e.name {
                    "rpm_status" => ("status", field(p, "status=").unwrap_or("unknown")),
                    "rpm_suspend" => {
                        let auto = field(p, "flags-").and_then(|n| u32::from_str_radix(n, 16).ok()).is_some_and(|n| n & 8 != 0);
                        ("suspend_request", if auto { "auto" } else { "manual" })
                    }
                    "rpm_resume" => ("resume_request", ""),
                    _ => ("return", field(p, "ret=").unwrap_or("?")),
                };
                pm_total += 1;
                if runtime_pm.len() < 256 {
                    runtime_pm.push(json!({"seconds": (e.time - first).max(0.0), "device": dev, "event": event, "value": value}));
                }
            }
            _ => {}
        }
    }

    let with_devices = |rows: HashMap<(String, String), u64>| {
        let mut result = counts(rows);
        for row in &mut result {
            if let Some(dev) = row["detail"].as_str() { row["device"] = json!(block_device(dev)); }
        }
        result
    };
    json!({"writes": with_devices(writes), "dirty": with_devices(dirty), "waits": timings(waits),
           "work": timings(work), "timers": counts(timers), "idle_sources": counts(idle_sources),
           "usb": runtime_pm, "usb_events": pm_total})
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pairs_runnable_work_and_timer_events() {
        let trace = r#"
        idle-0   [001] ... 50.000000: cpu_idle: state=1 cpu_id=1
     service-712 [002] ... 50.000000: sched_wakeup: comm=writer pid=307 prio=120 target_cpu=002
        idle-0   [002] ... 50.003000: sched_switch: prev_comm=idle prev_pid=0 prev_prio=120 prev_state=R ==> next_comm=writer next_pid=307 next_prio=120
      writer-307 [002] ... 50.003000: hrtimer_start: hrtimer=01234567 function=hrtimer_wakeup expires=999
        idle-0   [001] ... 50.003800: irq_handler_entry: irq=32 name=test-irq
        idle-0   [001] ... 50.003900: cpu_idle: state=4294967295 cpu_id=1
        idle-0   [001] ... 50.004000: hrtimer_expire_entry: hrtimer=01234567 function=hrtimer_wakeup now=999
       kworker-9 [001] ... 50.010000: workqueue_execute_start: work struct 199123: function queue_worker
       kworker-9 [002] ... 50.014000: workqueue_execute_end: work struct 199123: function queue_worker
"#;
        let report = summarize(trace, &HashSet::new());
        assert_eq!(report["waits"][0]["max_us"], 3000);
        assert_eq!(report["work"][0]["max_us"], 4000);
        assert_eq!(report["idle_sources"].as_array().unwrap().len(), 2);
        assert_eq!(report["timers"][0], json!({"task":"writer [307]","detail":"hrtimer_wakeup","count":1}));
    }

    #[test]
    fn reports_block_writes_and_usb_pm_without_confusing_other_devices() {
        let trace = r#"
        writer-307 [002] ... 10.000000: block_bio_queue: 259,0 WS 480928 + 8 [writer]
        reader-301 [002] ... 10.001000: block_bio_queue: 259,0 R 480928 + 8 [reader]
        writer-307 [002] ... 10.002000: writeback_dirty_folio: bdi 259:1: ino=19632 index=2
         worker-12 [000] ... 10.100000: rpm_suspend: 1-2 flags-a cnt-0 dep-0 auto-1 p-0 irq-0 child-0
         worker-12 [000] ... 10.200000: rpm_status: 1-2 status=RPM_SUSPENDED
         worker-12 [000] ... 10.300000: rpm_status: 0000:04:00.0 status=RPM_SUSPENDED
"#;
        let report = summarize(trace, &HashSet::from(["1-2".into()]));
        assert_eq!(report["writes"][0]["count"], 4096);
        assert_eq!(report["dirty"][0]["count"], 1);
        assert_eq!(report["usb_events"], 2);
        assert_eq!(report["usb"][0]["value"], "auto");
        assert_eq!(report["usb"][1]["value"], "RPM_SUSPENDED");
    }

    #[test]
    fn ignores_unpaired_or_cancelled_events() {
        let trace = r#"
       kworker-9 [002] ... 50.014000: workqueue_execute_end: work struct 199123: function queue_worker
      writer-307 [002] ... 50.015000: timer_start: timer=1234 function=timer_test expires=999
      writer-307 [002] ... 50.016000: timer_cancel: timer=1234
        idle-0   [001] ... 50.017000: timer_expire_entry: timer=1234 function=timer_test now=999
"#;
        let report = summarize(trace, &HashSet::new());
        assert_eq!(report["work"], json!([]));
        assert_eq!(report["timers"], json!([]));
    }
}
