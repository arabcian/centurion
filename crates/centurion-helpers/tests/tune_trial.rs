//! The Optimize page's trial (src/bin/tune/trial.rs), end to end: the real tune-helper and its real detached timer.
//!
//! Each test runs again inside its own mount namespace. There /run, /var/lib and /etc/centurion are empty, /sys holds only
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

/// Read-only in the lab: every write to it fails.
const REFUSED: &str = "vm.vfs_cache_pressure";

#[test]
fn a_preset_that_cannot_be_written_whole_goes_back_unless_told_to_stay() {
    isolated("a_preset_that_cannot_be_written_whole_goes_back_unless_told_to_stay", || {
        let kept = helper(json!({"op": "apply", "values": {"vm.page_cluster": 0}}));
        assert_eq!(kept["ok"], true, "{kept}");
        let saved = helper(json!({"op": "preset_save", "name": "Some", "values": {"vm.swappiness": 10, REFUSED: 77}}));
        assert_eq!(saved["ok"], true, "{saved}");
        let whole = json!({"op": "apply_preset", "mode": "manual", "preset": "Some", "replace": true});
        let reply = helper(whole.clone());
        assert_eq!((&reply["ok"], &reply["rolled_back"]), (&json!(false), &json!(true)), "{reply}");
        assert_eq!((value(SWAPPINESS).as_str(), value(PAGE_CLUSTER).as_str()), ("60", "0"));

        // "Apply anyway": what was written stays, what the preset leaves out goes back, the failure is named.
        let mut anyway = whole;
        anyway["allow_partial"] = json!(true);
        let reply = helper(anyway.clone());
        assert_eq!((&reply["ok"], &reply["partial"]), (&json!(true), &json!(true)), "{reply}");
        assert_eq!((value(SWAPPINESS).as_str(), value(PAGE_CLUSTER).as_str()), ("10", "3"));
        assert!(reply["results"].as_array().unwrap().iter().any(|r| r["key"] == REFUSED && r["ok"] == false), "{reply}");
        assert_eq!(reply["state"]["preset"], Value::Null, "a part is not the preset");
        assert_eq!(reply.get("trial"), None);
        // And it can still be taken back.
        let back = helper(json!({"op": "restore"}));
        assert_eq!((back["ok"].as_bool(), value(SWAPPINESS).as_str()), (Some(true), "60"), "{back}");

        // The same as a trial: without an answer it goes back as any other.
        anyway["trial_ms"] = json!(TRIAL_MS);
        let reply = helper(anyway);
        let id = reply["trial"]["id"].as_str().unwrap_or_else(|| panic!("no trial: {reply}"));
        assert_eq!(value(SWAPPINESS), "10");
        assert_eq!(helper(json!({"op": "tune_revert", "id": id}))["ok"], true);
        assert_eq!(value(SWAPPINESS), "60");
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
