//! The Optimize page's trial (src/bin/tune/trial.rs), end to end: the real tune-helper and its real detached timer.
//!
//! Each test runs again inside its own mount namespace. There /run and /var/lib are empty, /sys holds only
//! a supported model's name, /proc/sys is read-only and the two sysctls the tests write are plain files, so nothing
//! reaches the machine that runs them.
//! That needs root or unprivileged user namespaces. Without either the tests say so and pass, unless
//! CENTURION_REQUIRE_NAMESPACE is set (CI does, and runs them as root).

use serde_json::{json, Value};
use std::io::Write;
use std::path::Path;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

const SWAPPINESS: &str = "/proc/sys/vm/swappiness";
const PAGE_CLUSTER: &str = "/proc/sys/vm/page-cluster";
const TRIAL: &str = "/run/centurion/tune/trial.json";
const HISTORY: &str = "/var/lib/centurion/tune-history.jsonl";
/// The shortest trial the helper accepts.
const TRIAL_MS: u64 = 5_000;

const SETUP: &str = r#"set -e
mount -t tmpfs -o mode=755 tmpfs /run
mount -t tmpfs -o mode=755 tmpfs /var/lib
if [ -d /etc/centurion ]; then mount -t tmpfs -o mode=755 tmpfs /etc/centurion; fi
mount --bind /proc/sys /proc/sys
mount -o remount,bind,ro /proc/sys
mount -t tmpfs -o mode=755 tmpfs /sys
mkdir -p /sys/class/dmi/id
echo LENOVO > /sys/class/dmi/id/sys_vendor
echo 83RU > /sys/class/dmi/id/product_name
echo 'Legion Pro 7 16AFR10H' > /sys/class/dmi/id/product_version
mkdir /run/lab
echo 60 > /run/lab/swappiness
echo 3 > /run/lab/page-cluster
mount --bind /run/lab/swappiness /proc/sys/vm/swappiness
mount --bind /run/lab/page-cluster /proc/sys/vm/page-cluster
exec "$@"
"#;

fn isolated(test: &str, body: fn()) {
    if std::env::var_os("CENTURION_TRIAL_LAB").is_some() { return body(); }
    let mut unshare = vec!["--mount", "--propagation", "private"];
    if unsafe { libc::geteuid() } != 0 { unshare.push("--map-root-user"); }
    let enter = |command: &[&std::ffi::OsStr]| {
        let mut c = Command::new("unshare");
        c.args(&unshare).args(["sh", "-c", SETUP, "sh"]).args(command).env("CENTURION_TRIAL_LAB", "1").env_remove("PKEXEC_UID");
        c
    };
    let probe = enter(&["true".as_ref()]).output();
    if !probe.as_ref().is_ok_and(|o| o.status.success()) {
        assert!(std::env::var_os("CENTURION_REQUIRE_NAMESPACE").is_none(), "no private mount namespace: {probe:?}");
        eprintln!("{test}: skipped, no private mount namespace here: {probe:?}");
        return;
    }
    let exe = std::env::current_exe().unwrap();
    let out = enter(&[exe.as_os_str(), "--exact".as_ref(), test.as_ref(), "--nocapture".as_ref()]).output().unwrap();
    let text = format!("{}{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
    assert!(out.status.success() && text.contains("1 passed"), "{text}");
}

fn helper(request: Value) -> Value {
    let mut child = Command::new(env!("CARGO_BIN_EXE_tune-helper"))
        .stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
    child.stdin.take().unwrap().write_all(request.to_string().as_bytes()).unwrap();
    let out = child.wait_with_output().unwrap();
    serde_json::from_slice(&out.stdout).unwrap_or_else(|e| panic!("{request}: {e}: {}", String::from_utf8_lossy(&out.stdout)))
}

fn value(path: &str) -> String { std::fs::read_to_string(path).unwrap().trim().to_owned() }

fn history() -> Vec<Value> {
    std::fs::read_to_string(HISTORY).unwrap().lines().map(|l| serde_json::from_str(l).unwrap()).collect()
}

/// Swappiness 60 → 30 for good, then 30 → 10 as a trial. Going back means 30, not the 60 the machine started with.
/// Returns the trial's id, the state record from before it and when it was asked for.
fn start_trial() -> (String, Value, Instant) {
    let kept = helper(json!({"op": "apply", "values": {"vm.swappiness": 30}, "preset": "Before"}));
    assert_eq!((kept["ok"].as_bool(), value(SWAPPINESS).as_str()), (Some(true), "30"), "{kept}");
    let asked = Instant::now();
    let reply = helper(json!({"op": "apply", "values": {"vm.swappiness": 10}, "preset": "Tried", "trial_ms": TRIAL_MS}));
    assert_eq!((reply["ok"].as_bool(), value(SWAPPINESS).as_str()), (Some(true), "10"), "{reply}");
    assert_eq!(reply["state"]["preset"], "Tried");
    let id = reply["trial"]["id"].as_str().unwrap_or_else(|| panic!("no trial: {reply}")).to_owned();
    assert!(Path::new(TRIAL).exists());
    (id, kept["state"].clone(), asked)
}

fn pid_of_timer(id: &str) -> Option<i32> {
    std::fs::read_dir("/proc").unwrap().flatten().find_map(|e| {
        let pid = e.file_name().to_str()?.parse().ok()?;
        let args = std::fs::read(e.path().join("cmdline")).ok()?;
        let args: Vec<&[u8]> = args.split(|b| *b == 0).collect();
        (args.get(1) == Some(&&b"--tune-trial-worker"[..]) && args.get(2) == Some(&id.as_bytes())).then_some(pid)
    })
}

/// SIGKILL: the timer gets no chance to put anything back.
fn kill_timer(id: &str) {
    // Between fork and exec it does not carry its arguments yet.
    let started = Instant::now();
    let pid = loop {
        if let Some(pid) = pid_of_timer(id) { break pid; }
        assert!(started.elapsed() < Duration::from_secs(3), "the trial has no timer");
        std::thread::sleep(Duration::from_millis(20));
    };
    assert_eq!(unsafe { libc::kill(pid, libc::SIGKILL) }, 0);
    while pid_of_timer(id).is_some() { std::thread::sleep(Duration::from_millis(20)); }
}

fn wait_past_deadline(asked: Instant) {
    std::thread::sleep((Duration::from_millis(TRIAL_MS) + Duration::from_millis(1_000)).saturating_sub(asked.elapsed()));
}

fn assert_trial_record(record: &Value, id: &str) {
    assert_eq!((&record["source"], &record["trial"], &record["ok"]), (&json!("trial"), &json!(id), &json!(true)), "{record}");
    assert_eq!(record["changes"], json!([["vm.swappiness", "10", "30"]]));
}

#[test]
fn an_unanswered_trial_goes_back_at_its_deadline() {
    isolated("an_unanswered_trial_goes_back_at_its_deadline", || {
        let (id, before, asked) = start_trial();
        // From here on no operation runs: only the timer can bring the value back.
        while value(SWAPPINESS) == "10" {
            assert!(asked.elapsed() < Duration::from_millis(TRIAL_MS + 10_000), "still on the tried value");
            std::thread::sleep(Duration::from_millis(20));
        }
        assert!(asked.elapsed() >= Duration::from_millis(TRIAL_MS), "went back after only {:?}", asked.elapsed());
        assert_eq!(value(SWAPPINESS), "30");
        // The timer leaves once the state and the history are written too.
        while pid_of_timer(&id).is_some() {
            assert!(asked.elapsed() < Duration::from_millis(TRIAL_MS + 20_000), "the timer never ended");
            std::thread::sleep(Duration::from_millis(20));
        }
        assert!(!Path::new(TRIAL).exists());
        assert_trial_record(history().last().unwrap(), &id);
        let now = helper(json!({"op": "describe", "light": true}));
        assert_eq!((&now["state"], &now["trial"]), (&before, &Value::Null));
    });
}

#[test]
fn a_kept_trial_outlives_its_deadline() {
    isolated("a_kept_trial_outlives_its_deadline", || {
        let (id, _, asked) = start_trial();
        let reply = helper(json!({"op": "tune_keep", "id": id}));
        assert_eq!(reply["kept"], true, "{reply}");
        wait_past_deadline(asked);
        assert_eq!(value(SWAPPINESS), "10");
        assert!(!Path::new(TRIAL).exists());
    });
}

#[test]
fn the_next_operation_recovers_a_trial_whose_timer_died() {
    isolated("the_next_operation_recovers_a_trial_whose_timer_died", || {
        let (id, _, asked) = start_trial();
        kill_timer(&id);
        wait_past_deadline(asked);
        assert_eq!(value(SWAPPINESS), "10", "something other than the timer put it back");
        assert!(Path::new(TRIAL).exists());

        // An unrelated setting: the stale trial goes back first, then this one is written and stays.
        let reply = helper(json!({"op": "apply", "values": {"vm.page_cluster": 0}}));
        assert_eq!(reply["ok"], true, "{reply}");
        assert_eq!((value(SWAPPINESS).as_str(), value(PAGE_CLUSTER).as_str()), ("30", "0"));
        assert!(!Path::new(TRIAL).exists());
        assert_eq!(reply["state"]["preset"], "Before", "{reply}");
        let records = history();
        let [.., recovered, applied] = records.as_slice() else { panic!("{records:?}") };
        assert_trial_record(recovered, &id);
        assert_eq!((&applied["source"], &applied["changes"]), (&json!("user"), &json!([["vm.page_cluster", "3", "0"]])));
    });
}

#[test]
fn keeping_a_stale_trial_comes_too_late() {
    isolated("keeping_a_stale_trial_comes_too_late", || {
        let (id, _, asked) = start_trial();
        kill_timer(&id);
        wait_past_deadline(asked);
        let reply = helper(json!({"op": "tune_keep", "id": id}));
        assert_eq!((&reply["ok"], &reply["ended"]), (&json!(false), &json!(true)), "{reply}");
        assert_eq!(value(SWAPPINESS), "30");
        assert!(!Path::new(TRIAL).exists());
    });
}
