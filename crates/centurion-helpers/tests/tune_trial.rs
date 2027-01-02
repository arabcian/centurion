//! Applying settings end to end: what is refused, what goes back and what waits for an answer (src/bin/tune/trial.rs),
//! with the real tune-helper, its real detached timer and the real boot guard.
//!
//! Each test runs again inside its own mount namespace. There /run, /var/lib and /etc/centurion are empty, /sys holds only
//! a supported model's name and one made-up disk, /proc/sys is read-only and the few sysctls the tests write are plain
//! files, so nothing reaches the machine that runs them. The number of the boot is such a file too: a test can "reboot".
//! That needs root or unprivileged user namespaces. Without either the tests say so and pass, unless
//! CENTURION_REQUIRE_NAMESPACE is set (CI does, and runs them as root).

mod common;

use centurion_helpers::legion_wmi;
use serde_json::{json, Value};
use std::io::Write;
use std::path::Path;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

const SWAPPINESS: &str = "/proc/sys/vm/swappiness";
const PAGE_CLUSTER: &str = "/proc/sys/vm/page-cluster";
/// High risk: goes through a trial.
const BUSY_POLL: &str = "/proc/sys/net/core/busy_poll";
const OVERCOMMIT: &str = "/proc/sys/vm/overcommit_memory";
/// Critical: has to be agreed to by value.
const EH_TIMEOUT: &str = "/sys/block/sdz/device/eh_timeout";
const RISK: &str = "/var/lib/centurion/tune-risk.json";
const TRIAL: &str = "/run/centurion/tune/trial.json";
const HISTORY: &str = "/var/lib/centurion/tune-history.jsonl";
/// The shortest trial the helper accepts.
const TRIAL_MS: u64 = 5_000;

const SETUP: &str = r#"set -e
umask 022  # a user's 0002 makes group-writable what the helpers only trust as root's own
mount -t tmpfs -o mode=755 tmpfs /run
mount -t tmpfs -o mode=755 tmpfs /var/lib
if [ ! -d /etc/centurion ]; then
    # Not installed here, and an ordinary user cannot make the directory: an /etc of links to the real entries.
    mkdir /run/etc
    mount --rbind /etc /run/etc
    mount -t tmpfs -o mode=755 tmpfs /etc
    for entry in /run/etc/*; do ln -s "$entry" /etc/; done
    mkdir /etc/centurion
fi
mount -t tmpfs -o mode=755 tmpfs /etc/centurion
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
echo 0 > /run/lab/busy_poll
echo 0 > /run/lab/overcommit
echo 11111111-1111-4111-8111-111111111111 > /run/lab/boot_id
mkdir -p /sys/block/sdz/device
echo 10 > /sys/block/sdz/device/eh_timeout
mount --bind /run/lab/busy_poll /proc/sys/net/core/busy_poll
mount --bind /run/lab/overcommit /proc/sys/vm/overcommit_memory
mount --bind /run/lab/boot_id /proc/sys/kernel/random/boot_id
mount --bind /run/lab/swappiness /proc/sys/vm/swappiness
mount --bind /run/lab/page-cluster /proc/sys/vm/page-cluster
exec "$@"
"#;

fn isolated(test: &str, body: fn()) { common::isolated(SETUP, test, &[("test", &[], body)]) }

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

fn row<'a>(reply: &'a Value, key: &str) -> &'a Value {
    reply["results"].as_array().unwrap().iter().find(|r| r["key"] == key).unwrap_or_else(|| panic!("no row for {key}: {reply}"))
}

fn keep(reply: &Value) {
    let id = reply["trial"]["id"].as_str().unwrap_or_else(|| panic!("no trial: {reply}"));
    let kept = helper(json!({"op": "tune_keep", "id": id}));
    assert_eq!(kept["kept"], true, "{kept}");
}

/// Busy poll 0 → 50 for good, then 50 → 100 as a trial. Going back means 50, not the 0 the machine started with.
/// Returns the trial's id, the state record from before it and when it was asked for.
fn start_trial() -> (String, Value, Instant) {
    keep(&helper(json!({"op": "apply", "values": {"net.busy_poll": 50}, "preset": "Before", "trial_ms": TRIAL_MS})));
    let before = helper(json!({"op": "describe", "light": true}))["state"].clone();
    assert_eq!((value(BUSY_POLL).as_str(), &before["preset"]), ("50", &json!("Before")), "{before}");
    let asked = Instant::now();
    let reply = helper(json!({"op": "apply", "values": {"net.busy_poll": 100}, "preset": "Tried", "trial_ms": TRIAL_MS}));
    assert_eq!((reply["ok"].as_bool(), value(BUSY_POLL).as_str()), (Some(true), "100"), "{reply}");
    assert_eq!((&reply["state"]["preset"], &reply["trial"]["keys"]), (&json!("Tried"), &json!(["net.busy_poll"])));
    let id = reply["trial"]["id"].as_str().unwrap_or_else(|| panic!("no trial: {reply}")).to_owned();
    assert!(Path::new(TRIAL).exists());
    (id, before, asked)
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
    assert_eq!(record["changes"], json!([["net.busy_poll", "100", "50"]]));
    assert_eq!(record["failed"], json!([{"key": "net.busy_poll", "tried": "100", "now": "50", "code": "trial_expired"}]));
}

#[test]
fn an_unanswered_trial_goes_back_at_its_deadline() {
    isolated("an_unanswered_trial_goes_back_at_its_deadline", || {
        let (id, before, asked) = start_trial();
        // From here on no operation runs: only the timer can bring the value back.
        while value(BUSY_POLL) == "100" {
            assert!(asked.elapsed() < Duration::from_millis(TRIAL_MS + 10_000), "still on the tried value");
            std::thread::sleep(Duration::from_millis(20));
        }
        assert!(asked.elapsed() >= Duration::from_millis(TRIAL_MS), "went back after only {:?}", asked.elapsed());
        assert_eq!(value(BUSY_POLL), "50");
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
        assert_eq!(value(BUSY_POLL), "100");
        assert!(!Path::new(TRIAL).exists());
    });
}

#[test]
fn the_next_operation_recovers_a_trial_whose_timer_died() {
    isolated("the_next_operation_recovers_a_trial_whose_timer_died", || {
        let (id, _, asked) = start_trial();
        kill_timer(&id);
        wait_past_deadline(asked);
        assert_eq!(value(BUSY_POLL), "100", "something other than the timer put it back");
        assert!(Path::new(TRIAL).exists());

        // An unrelated setting: the stale trial goes back first, then this one is written and stays.
        let reply = helper(json!({"op": "apply", "values": {"vm.page_cluster": 0}}));
        assert_eq!(reply["ok"], true, "{reply}");
        assert_eq!((value(BUSY_POLL).as_str(), value(PAGE_CLUSTER).as_str()), ("50", "0"));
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
        assert_eq!(value(BUSY_POLL), "50");
        assert!(!Path::new(TRIAL).exists());
    });
}

/// Until it is writable again, every write to busy_poll fails.
fn busy_poll_writable(on: bool) {
    let how = if on { "remount,bind,rw" } else { "remount,bind,ro" };
    assert!(Command::new("mount").args(["-o", how, BUSY_POLL]).status().unwrap().success());
}

#[test]
fn a_rollback_that_failed_is_tried_again() {
    isolated("a_rollback_that_failed_is_tried_again", || {
        let (id, before, asked) = start_trial();
        busy_poll_writable(false);
        while !history().iter().any(|r| r["source"] == "trial") {
            assert!(asked.elapsed() < Duration::from_millis(TRIAL_MS + 10_000), "the failure left no trace");
            std::thread::sleep(Duration::from_millis(20));
        }
        let failed = history().pop().unwrap();
        assert_eq!((&failed["ok"], &failed["trial"], &failed["changes"]), (&json!(false), &json!(id), &json!([])), "{failed}");
        assert_eq!(failed["failed"], json!([{"key": "net.busy_poll", "tried": "100", "now": "100", "code": "restore_failed"}]));
        assert_eq!(helper(json!({"op": "describe", "light": true}))["trial"]["id"], json!(id));

        // Nothing is built on a value nobody confirmed, and it is too late to confirm it.
        let reply = helper(json!({"op": "apply", "values": {"vm.page_cluster": 0}}));
        assert_eq!((&reply["ok"], &reply["applied"], value(PAGE_CLUSTER).as_str()), (&json!(false), &json!(false), "3"), "{reply}");
        let reply = helper(json!({"op": "tune_keep", "id": id}));
        assert_eq!((&reply["ok"], reply.get("kept"), Path::new(TRIAL).exists()), (&json!(false), None, true), "{reply}");

        // No operation from here on: the timer does it.
        busy_poll_writable(true);
        let writable = Instant::now();
        while pid_of_timer(&id).is_some() {
            assert!(writable.elapsed() < Duration::from_secs(20), "the timer never ended");
            std::thread::sleep(Duration::from_millis(20));
        }
        assert_eq!((value(BUSY_POLL).as_str(), Path::new(TRIAL).exists()), ("50", false));
        assert_trial_record(history().last().unwrap(), &id);
        assert_eq!(helper(json!({"op": "describe", "light": true}))["state"], before);
    });
}

/// A full /run: the next attempt cannot be put on record. The way back must not be dropped for that.
#[test]
fn a_full_run_does_not_drop_the_way_back() {
    isolated("a_full_run_does_not_drop_the_way_back", || {
        let sh = |c: &str| assert!(Command::new("sh").args(["-c", c]).status().unwrap().success(), "{c}");
        sh("mkdir -p /run/centurion/tune && mount -t tmpfs -o mode=755,size=256k tmpfs /run/centurion/tune");
        let (id, _, asked) = start_trial();
        busy_poll_writable(false);
        sh("dd if=/dev/zero of=/run/centurion/tune/fill bs=4k 2>/dev/null; test -s /run/centurion/tune/fill");
        wait_past_deadline(asked);
        assert!(Path::new(TRIAL).exists(), "the way back is gone while the risky value is still set");
        sh("rm /run/centurion/tune/fill");
        busy_poll_writable(true);
        let writable = Instant::now();
        while pid_of_timer(&id).is_some() {
            assert!(writable.elapsed() < Duration::from_secs(20), "the timer never ended");
            std::thread::sleep(Duration::from_millis(20));
        }
        assert_eq!((value(BUSY_POLL).as_str(), Path::new(TRIAL).exists()), ("50", false));
    });
}

#[test]
fn a_rollback_that_keeps_failing_ends_and_does_not_block() {
    isolated("a_rollback_that_keeps_failing_ends_and_does_not_block", || {
        let (id, _, _) = start_trial();
        kill_timer(&id);
        busy_poll_writable(false);
        let apply = json!({"op": "apply", "values": {"vm.page_cluster": 0}});
        let refused = (0..20).take_while(|_| helper(apply.clone())["ok"] == false).count();
        assert_eq!((refused, value(PAGE_CLUSTER).as_str()), (6, "0"));
        assert!(!Path::new(TRIAL).exists());
        // Still named, so that a freeze is put down to it.
        assert!(std::fs::read_to_string(RISK).unwrap().contains("net.busy_poll"));
        assert_eq!(value(BUSY_POLL), "100");

        // "Back to stock" does not wait for a rollback that fails.
        let reply = helper(json!({"op": "restore"}));
        assert_eq!(reply["ok"], false, "{reply}");
        busy_poll_writable(true);
        let (id, _, _) = start_trial();
        kill_timer(&id);
        busy_poll_writable(false);
        assert_eq!(helper(json!({"op": "restore"}))["ok"], false);
        assert!(!Path::new(TRIAL).exists(), "the old trial would write over the originals later");
        busy_poll_writable(true);
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true);
        assert_eq!((value(BUSY_POLL).as_str(), value(PAGE_CLUSTER).as_str()), ("0", "3"));
    });
}

/// PL1 and PL2 as the EC holds them. PL2 has a ceiling the firmware tells nobody about.
static EC: std::sync::Mutex<[i64; 2]> = std::sync::Mutex::new([90, 100]);
fn capping_ec(expr: &str) -> String {
    let args: Vec<u8> = expr.split(['{', '}']).nth(1).unwrap_or("").split(',')
        .filter_map(|b| u8::from_str_radix(b.trim().trim_start_matches("0x"), 16).ok()).collect();
    let slot = match args.get(..4) { Some([0, 0, 2, 1]) => 0, Some([0, 0, 1, 1]) => 1, _ => return "Error: AE_NOT_FOUND".into() };
    let mut ec = EC.lock().unwrap();
    if expr.contains(" 0x11 ") { return format!("0x{:x}", ec[slot]); }
    ec[slot] = i64::from(args[4]).min(if slot == 1 { 120 } else { 255 });
    "0x0".into()
}

#[test]
fn a_power_limit_the_firmware_caps_goes_back() {
    isolated("a_power_limit_the_firmware_caps_goes_back", || {
        let ids = [0x0102_0000, 0x0101_0000];
        std::fs::create_dir_all("/sys/firmware/acpi").unwrap();
        std::fs::write("/sys/firmware/acpi/platform_profile", "custom\n").unwrap();
        for dir in ["/run/centurion", "/var/lib/centurion"] { std::fs::create_dir_all(dir).unwrap(); }
        std::fs::write("/run/centurion/capdata00.json", json!(ids.map(|id| [id, 7, 0])).to_string()).unwrap();
        std::fs::write("/var/lib/centurion/wmae-verified.json", json!({"key": "83RU|", "ids": ids}).to_string()).unwrap();
        legion_wmi::set_acpi_fake(Some(capping_ec));

        let reply = legion_wmi::apply_with_expected(json!({"spl": 95, "sppt": 150}).as_object().unwrap(), &serde_json::Map::new());
        assert!(reply["results"].as_array().unwrap().iter().any(|r| r["message"] == "readback 120 ≠ 150"), "{reply}");
        assert_eq!((&reply["ok"], &reply["rollback_verified"], *EC.lock().unwrap()), (&json!(false), &json!(true), [90, 100]), "{reply}");
        let reply = legion_wmi::apply_with_expected(json!({"spl": 95, "sppt": 110}).as_object().unwrap(), &serde_json::Map::new());
        assert_eq!((&reply["ok"], *EC.lock().unwrap()), (&json!(true), [95, 110]), "{reply}");
    });
}

/// Read-only in the lab: every write to it fails.
const REFUSED: &str = "vm.vfs_cache_pressure";

/// Values of low risk that this machine takes, one it does not and a risky one.
fn save_mixed_preset() {
    let saved = helper(json!({"op": "preset_save", "name": "Some", "values": {"vm.swappiness": 10, REFUSED: 77}}));
    assert_eq!(saved["ok"], true, "{saved}");
}

#[test]
fn a_refused_setting_leaves_the_others_alone() {
    isolated("a_refused_setting_leaves_the_others_alone", || {
        assert_eq!(helper(json!({"op": "apply", "values": {"vm.page_cluster": 0}}))["ok"], true);
        save_mixed_preset();
        let request = json!({"op": "apply_preset", "mode": "manual", "preset": "Some", "replace": true, "trial_ms": TRIAL_MS});
        let reply = helper(request.clone());
        assert_eq!((&reply["ok"], &reply["partial"], &reply["applied"]), (&json!(true), &json!(true), &json!(true)), "{reply}");
        assert_eq!((reply.get("rolled_back"), reply.get("trial")), (None, None), "nothing risky, nothing to answer: {reply}");
        // What the preset leaves out goes back.
        assert_eq!((value(SWAPPINESS).as_str(), value(PAGE_CLUSTER).as_str()), ("10", "3"));
        let bad = row(&reply, REFUSED);
        assert_eq!((&bad["ok"], &bad["tried"]), (&json!(false), &json!("77")), "{bad}");
        assert!(bad["code"].is_string() && bad["error"].is_string() && bad["now"].is_string(), "{bad}");
        assert_eq!((&reply["counts"]["applied"], &reply["counts"]["refused"]), (&json!(1), &json!(1)));
        // The preset is in place without that one.
        assert_eq!((&reply["state"]["preset"], &reply["state"]["preset_partial"]), (&json!("Some"), &json!([REFUSED])));

        // The history says what was tried and why it did not work. The same failure again only counts.
        let records = history();
        let last = records.last().unwrap();
        assert_eq!((&last["failed"][0]["key"], &last["failed"][0]["tried"], &last["failed"][0]["code"]), (&json!(REFUSED), &json!("77"), &bad["code"]), "{last}");
        helper(request.clone());
        helper(request);
        let again = history();
        assert_eq!((again.len(), &again.last().unwrap()["n"]), (records.len() + 1, &json!(2)), "{again:?}");

        let back = helper(json!({"op": "restore"}));
        assert_eq!((back["ok"].as_bool(), value(SWAPPINESS).as_str()), (Some(true), "60"), "{back}");
        assert_eq!(back["state"].get("preset_partial"), None);
    });
}

#[test]
fn a_strict_preset_goes_back_as_a_whole() {
    isolated("a_strict_preset_goes_back_as_a_whole", || {
        assert_eq!(helper(json!({"op": "apply", "values": {"vm.page_cluster": 0}}))["ok"], true);
        save_mixed_preset();
        let reply = helper(json!({"op": "apply_preset", "mode": "manual", "preset": "Some", "replace": true, "strict": true}));
        assert_eq!((&reply["ok"], &reply["applied"], &reply["rolled_back"]), (&json!(false), &json!(false), &json!(true)), "{reply}");
        assert_eq!((value(SWAPPINESS).as_str(), value(PAGE_CLUSTER).as_str()), ("60", "0"));
        assert_eq!(row(&reply, "vm.swappiness")["code"], "reverted_with", "{reply}");
        let last = history().pop().unwrap();
        assert_eq!((&last["ok"], &last["changes"]), (&json!(false), &json!([])), "{last}");

        // A value that is wrong by itself stops everything before the first write.
        let reply = helper(json!({"op": "apply", "values": {"vm.swappiness": 10, "vm.page_cluster": 999}, "strict": true}));
        assert_eq!((&reply["ok"], reply.get("rolled_back"), value(SWAPPINESS).as_str()), (&json!(false), None, "60"), "{reply}");

        // All of it is on trial, not only the risky part.
        let reply = helper(json!({"op": "apply", "values": {"vm.swappiness": 10, "net.busy_poll": 50}, "strict": true, "trial_ms": TRIAL_MS}));
        assert_eq!((reply["ok"].as_bool(), value(SWAPPINESS).as_str(), value(BUSY_POLL).as_str()), (Some(true), "10", "50"), "{reply}");
        assert_eq!(helper(json!({"op": "tune_revert", "id": reply["trial"]["id"]}))["ok"], true);
        assert_eq!((value(SWAPPINESS).as_str(), value(PAGE_CLUSTER).as_str(), value(BUSY_POLL).as_str()), ("60", "0", "0"));
    });
}

#[test]
fn only_the_risky_settings_go_back_without_an_answer() {
    isolated("only_the_risky_settings_go_back_without_an_answer", || {
        let asked = Instant::now();
        let reply = helper(json!({"op": "apply", "values": {"vm.swappiness": 10, "net.busy_poll": 50}, "preset": "Mine", "trial_ms": TRIAL_MS}));
        assert_eq!((&reply["ok"], &reply["partial"], &reply["trial"]["keys"]), (&json!(true), &json!(false), &json!(["net.busy_poll"])), "{reply}");
        assert_eq!(reply["state"].get("preset_partial"), None);
        // Two records, so that "undo" can take back both and a revert leaves the first one true.
        let records = history();
        let [.., stays, tried] = records.as_slice() else { panic!("{records:?}") };
        assert_eq!((&stays["batch"], &stays["changes"]), (&reply["trial"]["id"], &json!([["vm.swappiness", "60", "10"]])));
        assert_eq!((&tried["trial"], &tried["changes"]), (&reply["trial"]["id"], &json!([["net.busy_poll", "0", "50"]])));

        while value(BUSY_POLL) == "50" {
            assert!(asked.elapsed() < Duration::from_millis(TRIAL_MS + 10_000), "still on the tried value");
            std::thread::sleep(Duration::from_millis(20));
        }
        while Path::new(TRIAL).exists() { std::thread::sleep(Duration::from_millis(20)); }
        assert_eq!((value(BUSY_POLL).as_str(), value(SWAPPINESS).as_str()), ("0", "10"));
        let state = helper(json!({"op": "describe", "light": true}))["state"].clone();
        assert_eq!((&state["preset"], &state["preset_partial"], &state["keys"]), (&json!("Mine"), &json!(["net.busy_poll"]), &json!(["vm.swappiness"])));
        // Applied and kept on its own, it completes nothing: "Mine" is not a stored preset. The value itself stands.
        keep(&helper(json!({"op": "apply", "values": {"net.busy_poll": 50}, "trial_ms": TRIAL_MS})));
        assert_eq!(value(BUSY_POLL), "50");
    });
}

#[test]
fn a_helper_killed_in_the_middle_of_a_trial_is_taken_back() {
    isolated("a_helper_killed_in_the_middle_of_a_trial_is_taken_back", || {
        let mut child = Command::new(env!("CARGO_BIN_EXE_tune-helper")).stdin(Stdio::piped()).stdout(Stdio::null()).spawn().unwrap();
        let request = json!({"op": "apply", "values": {"net.busy_poll": 50, "vm.overcommit_memory": 1}, "trial_ms": TRIAL_MS});
        child.stdin.take().unwrap().write_all(request.to_string().as_bytes()).unwrap();
        let asked = Instant::now();
        while value(BUSY_POLL) != "50" && value(OVERCOMMIT) != "1" {
            assert!(asked.elapsed() < Duration::from_secs(5), "nothing was written");
            std::thread::sleep(Duration::from_millis(1));
        }
        child.kill().unwrap();
        child.wait().unwrap();
        assert!(Path::new(TRIAL).exists(), "the timer has to run before the first write");
        while (value(BUSY_POLL).as_str(), value(OVERCOMMIT).as_str()) != ("0", "0") {
            assert!(asked.elapsed() < Duration::from_millis(TRIAL_MS + 10_000), "nobody took it back");
            std::thread::sleep(Duration::from_millis(20));
        }
    });
}

#[test]
fn risky_values_need_a_trial_or_a_confirmation() {
    isolated("risky_values_need_a_trial_or_a_confirmation", || {
        let both = json!({"net.busy_poll": 50, "disk.scsi_eh_timeout_s": 20, "vm.swappiness": 10});
        // Without a trial nobody could take them back.
        let reply = helper(json!({"op": "apply", "values": both}));
        assert_eq!((&reply["ok"], &reply["partial"]), (&json!(true), &json!(true)), "{reply}");
        for key in ["net.busy_poll", "disk.scsi_eh_timeout_s"] {
            assert_eq!((&row(&reply, key)["ok"], &row(&reply, key)["code"]), (&json!(false), &json!("needs_confirm")), "{reply}");
        }
        assert_eq!((value(BUSY_POLL).as_str(), value(EH_TIMEOUT).as_str(), value(SWAPPINESS).as_str()), ("0", "10", "10"));
        // With one the high risk runs, the critical one has to be named with its value.
        let mut request = json!({"op": "apply", "values": both, "trial_ms": TRIAL_MS, "confirm": {"disk.scsi_eh_timeout_s": 30}});
        let reply = helper(request.clone());
        assert_eq!((&row(&reply, "disk.scsi_eh_timeout_s")["code"], &reply["trial"]["keys"]), (&json!("needs_confirm"), &json!(["net.busy_poll"])), "{reply}");
        request["confirm"] = json!({"disk.scsi_eh_timeout_s": 20});
        let reply = helper(request);
        assert_eq!((reply["ok"].as_bool(), value(EH_TIMEOUT).as_str()), (Some(true), "20"), "{reply}");
        keep(&reply);
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true, "originals need no permission");
        assert_eq!((value(BUSY_POLL).as_str(), value(EH_TIMEOUT).as_str()), ("0", "10"));
        // Kept once, both are known on this computer: no trial, no question. Another value is.
        let reply = helper(json!({"op": "apply", "values": both}));
        assert_eq!((reply["partial"].as_bool(), value(BUSY_POLL).as_str(), value(EH_TIMEOUT).as_str()), (Some(false), "50", "20"), "{reply}");
        let reply = helper(json!({"op": "apply", "values": {"net.busy_poll": 60}}));
        assert_eq!((&reply["ok"], &row(&reply, "net.busy_poll")["code"]), (&json!(false), &json!("needs_confirm")));
        // The value the computer started with is free.
        assert_eq!(helper(json!({"op": "apply", "values": {"net.busy_poll": 0}}))["ok"], true);
    });
}

/// Turns the machine off and on: everything in /run/centurion and the values are gone, the boot has another number.
fn reboot(n: u32, clean: bool) {
    let guard = |arg: &str| {
        let out = Command::new(env!("CARGO_BIN_EXE_centurion-boot-guard")).arg(arg).output().unwrap();
        assert!(out.status.success(), "{arg}: {out:?}");
    };
    if clean { guard("shutdown"); }
    if let Ok(t) = std::fs::read_to_string(TRIAL) { kill_timer(serde_json::from_str::<Value>(&t).unwrap()["id"].as_str().unwrap()); }
    let _ = std::fs::remove_dir_all("/run/centurion");
    for (path, v) in [(BUSY_POLL, "0"), (OVERCOMMIT, "0"), (EH_TIMEOUT, "10"), (SWAPPINESS, "60"), (PAGE_CLUSTER, "3")] { std::fs::write(path, format!("{v}\n")).unwrap(); }
    std::fs::write("/proc/sys/kernel/random/boot_id", format!("{0}{0}{0}{0}{0}{0}{0}{0}-1111-4111-8111-111111111111\n", n)).unwrap();
    guard("arm");
}

#[test]
fn a_value_the_computer_froze_on_is_held_back() {
    isolated("a_value_the_computer_froze_on_is_held_back", || {
        reboot(2, true);
        // A clean shutdown in the middle of a trial is no crash.
        let request = json!({"op": "apply", "values": {"net.busy_poll": 50}, "trial_ms": TRIAL_MS});
        assert_eq!(helper(request.clone())["ok"], true);
        reboot(3, true);
        assert!(!std::path::Path::new(HISTORY).exists() || !history().iter().any(|r| r["op"] == "crash"));
        let reply = helper(request.clone());
        assert_eq!(reply["ok"], true, "{reply}");
        // This one is.
        reboot(4, false);
        let crash = history().pop().unwrap();
        assert_eq!((&crash["op"], &crash["failed"][0]["key"], &crash["failed"][0]["tried"], &crash["failed"][0]["code"]),
            (&json!("crash"), &json!("net.busy_poll"), &json!("50"), &json!("suspect")), "{crash}");
        let reply = helper(request.clone());
        assert_eq!((&reply["ok"], &row(&reply, "net.busy_poll")["code"], value(BUSY_POLL).as_str()), (&json!(false), &json!("suspect"), "0"), "{reply}");
        // Agreed to by value it may be tried again, and kept it is no suspect any more.
        let mut again = request;
        again["confirm"] = json!({"net.busy_poll": 50});
        keep(&helper(again));
        reboot(5, true);
        let reply = helper(json!({"op": "apply", "values": {"net.busy_poll": 50}}));
        assert_eq!((reply["ok"].as_bool(), value(BUSY_POLL).as_str()), (Some(true), "50"), "{reply}");
    });
}

#[test]
fn a_kept_value_waits_one_boot_after_a_crash() {
    isolated("a_kept_value_waits_one_boot_after_a_crash", || {
        reboot(2, true);
        let request = json!({"op": "apply", "values": {"net.busy_poll": 50}});
        let mut trial = request.clone();
        trial["trial_ms"] = json!(TRIAL_MS);
        keep(&helper(trial));
        reboot(3, false);
        assert_eq!(row(&helper(request.clone()), "net.busy_poll")["code"], "suspect");
        reboot(4, true);
        assert_eq!((helper(request)["ok"].as_bool(), value(BUSY_POLL).as_str()), (Some(true), "50"));
        // A record nobody can read confirms nothing.
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true);
        std::fs::write(RISK, "{").unwrap();
        assert_eq!(row(&helper(json!({"op": "apply", "values": {"net.busy_poll": 50}})), "net.busy_poll")["code"], "needs_confirm");
    });
}

#[test]
fn presets_from_before_the_record_keep_working_at_boot() {
    isolated("presets_from_before_the_record_keep_working_at_boot", || {
        // Stored while there was no record: an update must not stop what works.
        std::fs::create_dir_all("/etc/centurion/presets").unwrap();
        for file in ["presets/Old.json", "tune-boot.json"] {
            std::fs::write(format!("/etc/centurion/{file}"), json!({"preset": "Old", "values": {"net.busy_poll": 50, "vm.swappiness": 10}}).to_string()).unwrap();
        }
        let reply = helper(json!({"op": "boot"}));
        assert_eq!((reply["ok"].as_bool(), value(BUSY_POLL).as_str(), value(SWAPPINESS).as_str()), (Some(true), "50", "10"), "{reply}");
        // Stored afterwards: approved is not tried.
        let saved = helper(json!({"op": "preset_save", "name": "New", "values": {"net.busy_poll": 70, "vm.swappiness": 20}}));
        assert_eq!(saved["ok"], true, "{saved}");
        let reply = helper(json!({"op": "apply_scene_preset", "preset": "New"}));
        assert_eq!((&reply["partial"], &row(&reply, "net.busy_poll")["code"]), (&json!(true), &json!("needs_confirm")), "{reply}");
        assert_eq!((value(BUSY_POLL).as_str(), value(SWAPPINESS).as_str()), ("50", "20"));
        assert_eq!(reply["state"]["preset_partial"], json!(["net.busy_poll"]));
    });
}

/// A helper as pkexec starts it for a program that is not the unlocked window.
fn while_locked(helper: &str, request: Value) -> Value {
    let mut child = Command::new(helper).env("PKEXEC_UID", "1000").stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
    child.stdin.take().unwrap().write_all(request.to_string().as_bytes()).unwrap();
    serde_json::from_slice(&child.wait_with_output().unwrap().stdout).unwrap()
}

#[test]
fn a_locked_window_applies_approved_presets_and_nothing_else() {
    isolated("a_locked_window_applies_approved_presets_and_nothing_else", || {
        let (stored, raw) = (env!("CARGO_BIN_EXE_tune-profile-helper"), env!("CARGO_BIN_EXE_tune-helper"));
        std::fs::write("/etc/centurion/pin.json", "{}").unwrap();
        for request in [json!({"op": "apply", "values": {"vm.swappiness": 10}}), json!({"op": "preset_save", "name": "Some", "values": {"vm.swappiness": 10}})] {
            let reply = while_locked(raw, request);
            assert_eq!((&reply["ok"], &reply["locked"], value(SWAPPINESS).as_str()), (&json!(false), &json!(true), "60"), "{reply}");
        }
        // The values come from the approved copy, whatever the request says.
        let by_hand = json!({"op": "apply_preset", "mode": "manual", "preset": "Some", "replace": true, "values": {"vm.swappiness": 99}});
        assert_eq!(while_locked(stored, by_hand.clone())["ok"], false, "not approved");
        assert_eq!(value(SWAPPINESS), "60");
        assert_eq!(helper(json!({"op": "preset_save", "name": "Some", "values": {"vm.swappiness": 10}}))["ok"], true);
        let reply = while_locked(stored, by_hand);
        assert_eq!((&reply["ok"], value(SWAPPINESS).as_str()), (&json!(true), "10"), "{reply}");
        let reply = while_locked(stored, json!({"op": "restore"}));
        assert_eq!((&reply["ok"], value(SWAPPINESS).as_str()), (&json!(true), "60"), "{reply}");
    });
}

/// The grant as `unlock` leaves it for the window that entered the PIN: this process.
fn window(unlocked: bool) {
    use std::os::unix::fs::PermissionsExt;
    const GRANT: &str = "/run/centurion/unlock.json";
    if !unlocked { return std::fs::remove_file(GRANT).unwrap(); }
    let pid = std::process::id() as i32;
    let start = centurion_helpers::proc_start_time(pid).unwrap();
    std::fs::create_dir_all("/run/centurion").unwrap();
    std::fs::write(GRANT, json!({"pid": pid, "start": start, "uid": 1000}).to_string()).unwrap();
    std::fs::set_permissions(GRANT, std::fs::Permissions::from_mode(0o600)).unwrap();
}

/// Trying and keeping a risky value make it one that is applied without a question from then on: both take the PIN.
#[test]
fn a_locked_window_neither_starts_nor_keeps_a_trial() {
    isolated("a_locked_window_neither_starts_nor_keeps_a_trial", || {
        let stored = env!("CARGO_BIN_EXE_tune-profile-helper");
        std::fs::write("/etc/centurion/pin.json", "{}").unwrap();
        assert_eq!(helper(json!({"op": "preset_save", "name": "Risky", "values": {"vm.swappiness": 10, "net.busy_poll": 50}}))["ok"], true);
        let plain = json!({"op": "apply_preset", "mode": "manual", "preset": "Risky", "replace": true});
        let mut tried = plain.clone();
        tried["trial_ms"] = json!(TRIAL_MS);
        let values = || (value(SWAPPINESS), value(BUSY_POLL));
        let is = |swappiness: &str, busy_poll: &str| (swappiness.to_owned(), busy_poll.to_owned());
        let start = || {
            window(true);
            let reply = while_locked(stored, tried.clone());
            assert_eq!((&reply["ok"], values()), (&json!(true), is("10", "50")), "{reply}");
            reply["trial"]["id"].as_str().unwrap().to_owned()
        };

        for tool in [stored, env!("CARGO_BIN_EXE_tune-helper")] {
            for mut request in [tried.clone(), json!({"op": "apply_scene_preset", "preset": "Risky", "trial_ms": TRIAL_MS})] {
                request["confirm"] = json!({"net.busy_poll": "50"});
                let reply = while_locked(tool, request);
                assert_eq!((&reply["ok"], &reply["locked"], values()), (&json!(false), &json!(true), is("60", "0")), "{reply}");
            }
        }
        // Without a trial the preset still works, without the value nobody confirmed.
        let reply = while_locked(stored, plain.clone());
        assert_eq!((&reply["ok"], values()), (&json!(true), is("10", "0")), "{reply}");

        // It locks in the middle: nobody keeps the value, and the way back stays open.
        let id = start();
        window(false);
        let reply = while_locked(stored, json!({"op": "tune_keep", "id": id}));
        assert_eq!((&reply["ok"], &reply["locked"]), (&json!(false), &json!(true)), "{reply}");
        let reply = while_locked(stored, json!({"op": "tune_revert", "id": id}));
        assert_eq!((&reply["ok"], values()), (&json!(true), is("10", "0")), "{reply}");
        // Nobody answers: the deadline does it without the PIN.
        start();
        let asked = Instant::now();
        window(false);
        wait_past_deadline(asked);
        assert_eq!(values(), is("10", "0"));
        assert_eq!(row(&while_locked(stored, plain.clone()), "net.busy_poll")["code"], "needs_confirm");
        // Unlocked again in time: kept, and from then on part of the preset.
        let id = start();
        assert_eq!(while_locked(stored, json!({"op": "tune_keep", "id": id}))["ok"], true);
        window(false);
        assert_eq!(while_locked(stored, json!({"op": "restore"}))["ok"], true);
        assert_eq!(while_locked(stored, plain)["ok"], true);
        assert_eq!(values(), is("10", "50"));
    });
}

#[test]
fn values_can_be_checked_without_writing_them() {
    isolated("values_can_be_checked_without_writing_them", || {
        let reply = helper(json!({"op": "preset_check", "values": {"vm.swappiness": 10, "vm.page_cluster": 999, "net.busy_poll": 50,
            "blk.scheduler": "none", "vm.dirty_background_ratio": 40, "vm.dirty_ratio": 20}}));
        assert_eq!(reply["ok"], true, "{reply}");
        assert_eq!(row(&reply, "vm.swappiness")["ok"], true);
        assert_eq!(row(&reply, "net.busy_poll")["ok"], true, "whether it is confirmed is describe's to say");
        assert_eq!((&row(&reply, "vm.page_cluster")["ok"], &row(&reply, "vm.page_cluster")["tried"]), (&json!(false), &json!("999")));
        assert_eq!((&row(&reply, "blk.scheduler")["ok"], &row(&reply, "blk.scheduler")["code"]), (&json!(true), &json!("not_here")));
        assert_eq!(row(&reply, "vm.dirty_ratio")["code"], "conflict");
        assert_eq!((value(SWAPPINESS).as_str(), value(BUSY_POLL).as_str()), ("60", "0"));
        assert!(!Path::new(HISTORY).exists());
    });
}

#[test]
fn a_preset_is_approved_in_spite_of_refused_values() {
    isolated("a_preset_is_approved_in_spite_of_refused_values", || {
        let mut save = json!({"op": "preset_save", "name": "Auto Gaming", "values": {
            "vm.swappiness": 10, "vm.page_cluster": "many", "cpu.boost": "mixed", "irq.affinity": "mixed", "pci.aspm_links": "stock (per driver)"}});
        let reply = helper(save.clone());
        let refused: Vec<&str> = reply["results"].as_array().unwrap().iter().filter_map(|r| r["key"].as_str()).collect();
        assert_eq!((&reply["ok"], refused), (&json!(false), vec!["vm.page_cluster"]), "the summaries are no errors: {reply}");
        save["force"] = json!(true);
        let reply = helper(save);
        assert_eq!(reply["ok"], true, "{reply}");
        assert!(reply["dropped"].as_array().unwrap().iter().any(|d| d["key"] == "vm.page_cluster"), "{reply}");
        assert_eq!(helper(json!({"op": "preset_check"}))["presets"]["Auto Gaming"]["current"], true);
        let reply = helper(json!({"op": "apply_preset", "mode": "manual", "preset": "Auto Gaming", "replace": true}));
        assert_eq!((&reply["ok"], &reply["state"]["preset"]), (&json!(true), &json!("Auto Gaming")), "{reply}");
        assert_eq!((value(SWAPPINESS).as_str(), value(PAGE_CLUSTER).as_str()), ("10", "3"));
    });
}

/// Two CCDs (CPUs 0-1 and 2-3) and two NVMe drives. Each drive has a control interrupt and two queues the kernel places
/// itself; a Wi-Fi card has one interrupt.
const IRQ_LAB: &str = r#"set -e
cpu=/sys/devices/system/cpu
for c in 0 1 2 3; do
  l3=$cpu/cpu$c/cache/index3; mkdir -p $l3
  echo 3 > $l3/level; echo 32768K > $l3/size; echo $((c / 2)) > $l3/id
  if [ $c -lt 2 ]; then echo 0-1; else echo 2-3; fi > $l3/shared_cpu_list
done
for f in online present possible; do echo 0-3 > $cpu/$f; done
irq() { mkdir -p /run/lab/irq/$1/$3; echo 0-3 > /run/lab/irq/$1/smp_affinity_list; chmod $2 /run/lab/irq/$1/smp_affinity_list; }
device() { mkdir -p /sys/devices/pci0000:00/$1/msi_irqs /sys/bus/pci/devices; echo $2 > /sys/devices/pci0000:00/$1/class; ln -s /sys/devices/pci0000:00/$1 /sys/bus/pci/devices/$1; }
for d in 0 1; do
  pci=0000:0$((d + 1)):00.0; device $pci 0x010802
  mkdir -p /sys/class/nvme/nvme$d /sys/block/nvme${d}n1/device
  ln -s /sys/devices/pci0000:00/$pci /sys/class/nvme/nvme$d/device
  echo SERIAL$d | tee /sys/class/nvme/nvme$d/serial > /sys/block/nvme${d}n1/device/serial
  for q in 0 1 2; do
    if [ $q = 0 ]; then mode=644; else mode=444; fi
    irq $((40 + d * 10 + q)) $mode nvme${d}q$q
    touch /sys/devices/pci0000:00/$pci/msi_irqs/$((40 + d * 10 + q))
  done
done
device 0000:03:00.0 0x028000
irq 60 644 mt7925e
touch /sys/devices/pci0000:00/0000:03:00.0/msi_irqs/60
mount --bind /run/lab/irq /proc/irq
"#;

#[test]
fn interrupts_go_to_the_chosen_ccd_whole_or_drive_by_drive() {
    isolated("interrupts_go_to_the_chosen_ccd_whole_or_drive_by_drive", || {
        assert!(Command::new("sh").args(["-c", IRQ_LAB]).status().unwrap().success());
        let irqs = || [40, 41, 42, 50, 51, 52, 60].map(|n| value(&format!("/proc/irq/{n}/smp_affinity_list")));
        let row = |key: &str| {
            let all = helper(json!({"op": "describe"}));
            all["tunables"].as_array().unwrap().iter().find(|r| r["key"] == key).unwrap_or_else(|| panic!("{key}")).clone()
        };
        let apply = |values: Value| {
            let reply = helper(json!({"op": "apply", "values": values}));
            assert_eq!(reply["ok"], true, "{reply}");
            assert!(reply["results"].as_array().unwrap().iter().all(|r| r.get("refused").is_none()), "{reply}");
        };
        // All of them: what can be moved moves, and the row says so although the disk queues stay.
        apply(json!({"irq.affinity": "ccd1"}));
        assert_eq!(irqs(), ["2-3", "0-3", "0-3", "2-3", "0-3", "0-3", "2-3"]);
        let all = row("irq.affinity");
        assert_eq!((&all["current"], &all["irqs"]), (&json!("ccd1"), &json!({"movable": 3, "kept": 4})), "{all}");
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true);
        assert_eq!(irqs(), ["0-3"; 7]);
        // One drive: the rows above it read "mixed", its own and the other drive's their value.
        apply(json!({"irq.affinity": "mixed", "irq.nvme": "mixed", "irq.nvme2": "ccd0"}));
        assert_eq!(irqs(), ["0-3", "0-3", "0-3", "0-1", "0-3", "0-3", "0-3"]);
        assert_eq!(["irq.affinity", "irq.nvme", "irq.nvme1", "irq.nvme2", "irq.network"].map(|k| row(k)["current"].clone()), ["mixed", "mixed", "all", "ccd0", "all"].map(|v| json!(v)));
        assert_eq!(row("irq.nvme2")["irqs"], json!({"movable": 1, "kept": 2}));
        // Both drives: the drives' own rows are covered in the same request.
        apply(json!({"irq.nvme": "ccd1", "irq.nvme1": "ccd0"}));
        assert_eq!(irqs(), ["2-3", "0-3", "0-3", "2-3", "0-3", "0-3", "0-3"]);
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true);
        assert_eq!(irqs(), ["0-3"; 7]);
    });
}

/// Two settings write one file (irq.nvidia and irq.affinity do): taking one of them back leaves the other's value.
#[test]
fn a_shared_file_keeps_the_value_of_the_setting_that_stays() {
    isolated("a_shared_file_keeps_the_value_of_the_setting_that_stays", || {
        std::fs::create_dir_all("/run/centurion/tune").unwrap();
        let state = |writes: Value| std::fs::write("/run/centurion/tune/state.json", json!({"version": 2,
            "baseline": [["vm.page_cluster", SWAPPINESS, "60"]], "writes": {SWAPPINESS: writes}}).to_string()).unwrap();
        let restore = |key: &str| assert_eq!(helper(json!({"op": "restore_keys", "keys": [key]}))["ok"], true);
        let both = json!([["vm.page_cluster", "30"], ["vm.swappiness", "40"]]);
        // The later writer goes: the first one's value comes back, not the original.
        state(both.clone());
        std::fs::write(SWAPPINESS, "40").unwrap();
        restore("vm.swappiness");
        assert_eq!(value(SWAPPINESS), "30");
        restore("vm.page_cluster");
        assert_eq!(value(SWAPPINESS), "60");
        // The first writer goes: the later one's value stays, and the original with it.
        state(both);
        std::fs::write(SWAPPINESS, "40").unwrap();
        restore("vm.page_cluster");
        assert_eq!(value(SWAPPINESS), "40");
        restore("vm.swappiness");
        assert_eq!(value(SWAPPINESS), "60");
    });
}

/// irq.affinity holds the file's record, irq.nvme wrote it after that: neither is in the next preset.
#[test]
fn a_replaced_preset_takes_every_writer_of_a_file_along() {
    isolated("a_replaced_preset_takes_every_writer_of_a_file_along", || {
        assert!(Command::new("sh").args(["-c", IRQ_LAB]).status().unwrap().success());
        let irqs = || [40, 50, 60].map(|n| value(&format!("/proc/irq/{n}/smp_affinity_list")));
        let apply = |request: Value| { let reply = helper(request); assert_eq!((&reply["ok"], &reply["partial"]), (&json!(true), &json!(false)), "{reply}"); reply };
        let both = || {
            apply(json!({"op": "apply", "preset": "A", "replace": true, "values": {"irq.affinity": "ccd1"}}));
            apply(json!({"op": "apply", "values": {"irq.nvme": "ccd0"}}));
            assert_eq!(irqs(), ["0-1", "0-1", "2-3"]);
        };
        both();
        let reply = apply(json!({"op": "apply", "preset": "B", "replace": true, "values": {"vm.swappiness": 20}}));
        assert_eq!(irqs(), ["0-3"; 3], "{reply}");
        // The next preset keeps the first writer: its value comes back, not the original.
        both();
        let reply = apply(json!({"op": "apply", "preset": "C", "replace": true, "values": {"irq.affinity": "ccd1"}}));
        assert_eq!(irqs(), ["2-3"; 3], "{reply}");
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true);
        assert_eq!(irqs(), ["0-3"; 3]);
    });
}

const LATENCY_LAB: &str = r#"set -e
dev=/sys/devices/pci0000:00/0000:04:00.0
mkdir -p $dev/power /sys/bus/pci/devices
echo 0x10ec > $dev/vendor; echo 0x020000 > $dev/class; echo active > $dev/power/runtime_status
head -c 64 /dev/zero > $dev/config
ln -s $dev /sys/bus/pci/devices/0000:04:00.0
"#;

/// A device that fell asleep during the game is not woken for its latency timer, and nothing waits for it.
#[test]
fn a_sleeping_device_does_not_keep_the_game_open() {
    isolated("a_sleeping_device_does_not_keep_the_game_open", || {
        assert!(Command::new("sh").args(["-c", LATENCY_LAB]).status().unwrap().success());
        let timer = || std::fs::read("/sys/devices/pci0000:00/0000:04:00.0/config").unwrap()[0x0d];
        let power = |s: &str| std::fs::write("/sys/devices/pci0000:00/0000:04:00.0/power/runtime_status", s).unwrap();
        for (name, values) in [("Game", json!({"pci.latency_timer": "tuned", "vm.swappiness": 10})), ("Desk", json!({"vm.swappiness": 30}))] {
            assert_eq!(helper(json!({"op": "preset_save", "name": name, "values": values}))["ok"], true);
        }
        let reply = helper(json!({"op": "apply_preset", "mode": "game", "preset": "Game"}));
        assert_eq!((&reply["ok"], timer(), value(SWAPPINESS).as_str()), (&json!(true), 0x20, "10"), "{reply}");
        power("suspended");
        let reply = helper(json!({"op": "release"}));
        assert_eq!((&reply["ok"], &reply["state"]["refcount"], value(SWAPPINESS).as_str()), (&json!(true), &json!(0), "60"), "{reply}");
        assert_eq!((&reply["results"][0]["asleep"], timer()), (&json!(1), 0x20), "{reply}");
        let reply = helper(json!({"op": "apply_scene_preset", "preset": "Desk"}));
        assert_eq!((&reply["ok"], value(SWAPPINESS).as_str()), (&json!(true), "30"), "{reply}");
        // Awake again: the original was kept all along.
        power("active");
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true);
        assert_eq!((timer(), value(SWAPPINESS).as_str()), (0, "60"));
    });
}

const INTEL_LAB: &str = r#"set -e
printf 'processor\t: 0\nvendor_id\t: GenuineIntel\ncpu family\t: 6\nmodel\t\t: 183\nmodel name\t: 13th Gen Intel(R) Core(TM) i7-13700HX\n\n' > /run/lab/cpuinfo
mount --bind /run/lab/cpuinfo /proc/cpuinfo
cpu=/sys/devices/system/cpu
mkdir -p $cpu/intel_pstate /sys/devices/cpu_core /sys/devices/cpu_atom
echo 0-3 | tee $cpu/online > $cpu/possible
echo active > $cpu/intel_pstate/status
echo 0 > $cpu/intel_pstate/no_turbo
echo 0-1 > /sys/devices/cpu_core/cpus
echo 2-3 > /sys/devices/cpu_atom/cpus
for n in 0 1 2 3; do
  base=2100000 top=5000000
  [ $n -lt 2 ] || base=1500000 top=3700000
  policy=$cpu/cpufreq/policy$n
  mkdir -p $policy $cpu/cpu$n
  echo $n | tee $policy/affected_cpus > $policy/related_cpus
  echo intel_pstate > $policy/scaling_driver
  echo $base > $policy/base_frequency
  echo $top | tee $policy/cpuinfo_max_freq > $policy/scaling_max_freq
  echo 800000 | tee $policy/cpuinfo_min_freq > $policy/scaling_min_freq
  ln -s ../cpufreq/policy$n $cpu/cpu$n/cpufreq
done
"#;

/// What cpufreq and intel_pstate do with the limits of the made-up hybrid processor: each policy keeps the clock it was asked
/// for and shows what is in effect, with turbo off at most the base clock. `new`: cpuinfo_max_freq follows too (Linux 6.10).
/// fanotify holds every open back until the write before it has taken effect, as in sysfs. False: needs root.
fn run_cpufreq(new: bool) -> bool {
    use std::os::{unix::ffi::OsStrExt, unix::fs::FileExt};
    const CPU: &str = "/sys/devices/system/cpu";
    let open = |path: String| std::fs::OpenOptions::new().read(true).write(true).open(path).unwrap();
    let number = |f: &std::fs::File| { let mut b = [0; 32]; let n = f.read_at(&mut b, 0).unwrap(); std::str::from_utf8(&b[..n]).unwrap().trim().parse::<u64>().ok() };
    let store = |f: &std::fs::File, n: u64| { f.set_len(0).unwrap(); f.write_all_at(n.to_string().as_bytes(), 0).unwrap(); };
    let no_turbo = open(format!("{CPU}/intel_pstate/no_turbo"));
    let mut policies = [(0, 2_100_000, 5_000_000), (1, 2_100_000, 5_000_000), (2, 1_500_000, 3_700_000), (3, 1_500_000, 3_700_000)]
        .map(|(n, base, top)| (open(format!("{CPU}/cpufreq/policy{n}/scaling_max_freq")), open(format!("{CPU}/cpufreq/policy{n}/cpuinfo_max_freq")), base, top, top, top));
    let fan = unsafe { libc::fanotify_init(libc::FAN_CLASS_CONTENT, libc::O_RDONLY as u32) };
    if fan < 0 { return false; }
    for file in (0..4).map(|n| format!("{CPU}/cpufreq/policy{n}/scaling_max_freq")).chain([format!("{CPU}/intel_pstate/no_turbo")]) {
        let path = std::ffi::CString::new(Path::new(&file).as_os_str().as_bytes()).unwrap();
        assert_eq!(unsafe { libc::fanotify_mark(fan, libc::FAN_MARK_ADD, libc::FAN_OPEN_PERM | libc::FAN_CLOSE_WRITE, libc::AT_FDCWD, path.as_ptr()) }, 0);
    }
    std::thread::spawn(move || loop {
        let mut event: libc::fanotify_event_metadata = unsafe { std::mem::zeroed() };
        let size = std::mem::size_of_val(&event);
        // Room for one event only, so they come in order.
        assert_eq!(unsafe { libc::read(fan, (&raw mut event).cast(), size) }, size as isize);
        if event.mask & libc::FAN_CLOSE_WRITE != 0 {
            let off = number(&no_turbo) == Some(1);
            for (max, info, base, top, asked, shown) in &mut policies {
                let now = number(max).unwrap();
                if now != *shown { *asked = now; }
                let limit = if off { *base } else { *top };
                *shown = (*asked).min(limit);
                store(max, *shown);
                if new { store(info, limit); }
            }
        }
        if event.mask & libc::FAN_OPEN_PERM != 0 {
            let answer = libc::fanotify_response { fd: event.fd, response: libc::FAN_ALLOW };
            assert!(unsafe { libc::write(fan, (&raw const answer).cast(), std::mem::size_of_val(&answer)) } > 0);
        }
        unsafe { libc::close(event.fd) };
    });
    true
}

/// From a saving preset (turbo off) into a game and back, as centurion-gamemode does it.
#[test]
fn a_game_gives_the_clocks_of_an_intel_processor_back() {
    fn game(new: bool) {
        assert!(Command::new("sh").args(["-c", INTEL_LAB]).status().unwrap().success());
        if !run_cpufreq(new) { return eprintln!("skipped: the made-up cpufreq needs root"); }
        let ecore = || value("/sys/devices/system/cpu/cpufreq/policy2/scaling_max_freq");
        let turbo_off = || value("/sys/devices/system/cpu/intel_pstate/no_turbo");
        for (name, values) in [("Saving", json!({"cpu.boost": 0})), ("Gaming", json!({"cpu.boost": 1, "cpu.max_freq_ecore": 3_000_000}))] {
            assert_eq!(helper(json!({"op": "preset_save", "name": name, "values": values}))["ok"], true);
        }
        keep(&helper(json!({"op": "apply_preset", "mode": "manual", "preset": "Gaming", "replace": true, "trial_ms": TRIAL_MS})));
        let saving = || {
            let reply = helper(json!({"op": "apply_scene_preset", "preset": "Saving"}));
            assert_eq!((&reply["ok"], &reply["partial"]), (&json!(true), &json!(false)), "{reply}");
            assert_eq!((turbo_off().as_str(), ecore().as_str()), ("1", "1500000"), "{reply}");
        };
        saving();
        let reply = helper(json!({"op": "apply_preset", "mode": "game", "preset": "Gaming"}));
        assert_eq!((&reply["ok"], turbo_off().as_str(), ecore().as_str()), (&json!(true), "0", "3000000"), "{reply}");
        let reply = helper(json!({"op": "release"}));
        assert_eq!((&reply["ok"], &reply["state"]["refcount"]), (&json!(true), &json!(0)), "{reply}");
        saving();
        // Nothing of the game is left behind: with turbo the full clock is back, not the base clock.
        assert_eq!(helper(json!({"op": "restore"}))["ok"], true);
        assert_eq!((turbo_off().as_str(), ecore().as_str()), ("0", "3700000"));
    }
    common::isolated(SETUP, "a_game_gives_the_clocks_of_an_intel_processor_back", &[("new", &[], || game(true)), ("old", &[], || game(false))]);
}

/// cpu.epp writes every policy, cpu.epp_ecore two of them again. Whichever does not hold, the other one stays as it was
/// applied, and a restore still knows what the files held at first.
#[test]
fn a_setting_that_goes_back_leaves_the_others_their_originals() {
    fn run(refused: &'static [&'static str], expected: [&str; 4]) {
        assert!(Command::new("sh").args(["-c", INTEL_LAB]).status().unwrap().success());
        let file = |n: usize| format!("/sys/devices/system/cpu/cpufreq/policy{n}/energy_performance_preference");
        for n in 0..4 {
            std::fs::write(file(n), "balance_performance\n").unwrap();
            std::fs::write(format!("/sys/devices/system/cpu/cpufreq/policy{n}/energy_performance_available_preferences"), "default performance balance_performance balance_power power\n").unwrap();
        }
        // A firmware that does not keep these values.
        std::thread::spawn(move || loop {
            for n in 0..4 {
                if std::fs::read_to_string(file(n)).is_ok_and(|v| refused.contains(&v.trim())) { std::fs::write(file(n), "default\n").unwrap(); }
            }
            std::thread::sleep(Duration::from_millis(2));
        });
        let epp = || [0, 1, 2, 3].map(|n| value(&file(n)));
        let reply = helper(json!({"op": "apply", "values": {"cpu.epp": "balance_power", "cpu.epp_ecore": "power"}}));
        assert_eq!(epp(), expected, "{reply}");
        let reply = helper(json!({"op": "restore"}));
        assert_eq!((&reply["ok"], epp()), (&json!(true), ["balance_performance"; 4].map(str::to_owned)), "{reply}");
    }
    const START: &str = "balance_performance";
    common::isolated(SETUP, "a_setting_that_goes_back_leaves_the_others_their_originals", &[
        ("narrow", &[], || run(&["power"], ["balance_power"; 4])),
        ("global", &[], || run(&["balance_power"], [START, START, "power", "power"])),
        ("both", &[], || run(&["power", "balance_power"], [START; 4])),
    ]);
}
