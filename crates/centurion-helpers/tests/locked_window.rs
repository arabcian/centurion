//! What a program of the user can write through the helpers polkit runs without a password, while the Centurion window is locked.
//!
//! The requests go to the real helpers as pkexec starts them (PKEXEC_UID, no grant), one for every write they know. Each has
//! to come back "locked" with nothing changed, or be on the list of what stays open, with exactly the change named there.
//! Then the same requests come from an unlocked window: what is refused for another reason proves nothing about the lock.
//!
//! Like tune_trial.rs it runs inside its own mount namespace: /sys, /dev, /run, /var/lib and /etc/centurion are made up and
//! /proc/sys is read-only, so nothing reaches the machine that runs it. nvcurve-root-helper has its own test.

mod common;

use serde_json::{json, Value};
use std::collections::BTreeMap;
use std::io::Write;
use std::path::Path;
use std::process::{Command, Stdio};

const SETUP: &str = r#"set -e
umask 022
for d in null zero urandom random; do touch /tmp/.lab-$$-$d; mount --bind /dev/$d /tmp/.lab-$$-$d; done
mount -t tmpfs -o mode=755 tmpfs /dev
for d in null zero urandom random; do touch /dev/$d; mount --bind /tmp/.lab-$$-$d /dev/$d; umount /tmp/.lab-$$-$d; rm /tmp/.lab-$$-$d; done
mount -t tmpfs -o mode=755 tmpfs /run
mount -t tmpfs -o mode=755 tmpfs /var/lib
if [ ! -d /etc/centurion ]; then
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
[ ! -e /proc/acpi/call ] || mount --bind /dev/null /proc/acpi/call
[ ! -e /proc/driver ] || mount -t tmpfs tmpfs /proc/driver
mkdir -p /run/lab /sys/class/dmi/id
echo LENOVO > /sys/class/dmi/id/sys_vendor
echo 83RU > /sys/class/dmi/id/product_name
echo 'Legion Pro 7 16AFR10H' > /sys/class/dmi/id/product_version
printf 'processor\t: 0\nvendor_id\t: AuthenticAMD\ncpu family\t: 26\nmodel\t\t: 68\nmodel name\t: AMD Ryzen 9 9955HX3D 16-Core Processor\n\n' > /run/lab/cpuinfo
mount --bind /run/lab/cpuinfo /proc/cpuinfo
echo 60 > /run/lab/swappiness
mount --bind /run/lab/swappiness /proc/sys/vm/swappiness
echo 0 > /run/lab/busy_poll
mount --bind /run/lab/busy_poll /proc/sys/net/core/busy_poll
pp=/sys/class/platform-profile/platform-profile-0; mkdir -p $pp
echo lenovo-wmi-gamezone > $pp/name
echo "low-power balanced performance custom" > $pp/choices
echo custom > $pp/profile
mkdir -p /sys/firmware/acpi
echo "low-power balanced performance" > /sys/firmware/acpi/platform_profile_choices
echo balanced > /sys/firmware/acpi/platform_profile
fan=/sys/class/hwmon/hwmon0; mkdir -p $fan
echo lenovo_wmi_other > $fan/name; echo 0 > $fan/fan1_target; echo 2400 > $fan/fan1_input; echo 1600 > $fan/fan1_min; echo 5500 > $fan/fan1_max; echo 100 > $fan/fan1_div; echo 2 > $fan/pwm1_enable
bat=/sys/class/power_supply/BAT0; mkdir -p $bat
echo Battery > $bat/type; echo 'Fast [Standard] Long_Life' > $bat/charge_types
pad=/sys/bus/platform/drivers/ideapad_acpi/VPC2004:00; mkdir -p $pad
echo 0 > $pad/camera_power; echo 0 > $pad/fn_lock; echo 0 > $pad/usb_charging
pl1=/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/ppt_pl1_spl; mkdir -p $pl1
echo integer > $pl1/type; echo 55 > $pl1/current_value; echo 55 > $pl1/default_value; echo 20 > $pl1/min_value; echo 120 > $pl1/max_value; echo 1 > $pl1/scalar_increment
exec "$@"
"#;

const FAN: &str = "/sys/class/hwmon/hwmon0/fan1_target";
const SWAPPINESS: &str = "/run/lab/swappiness";

fn helper(name: &str) -> std::path::PathBuf { Path::new(env!("CARGO_BIN_EXE_tune-helper")).with_file_name(name) }

/// As pkexec starts it for a program of user 1000. `direct`: by this process, which holds the grant in `unlock`.
fn ask(name: &str, request: &Value, direct: bool) -> Value {
    let mut command = if direct { Command::new(helper(name)) } else {
        let mut c = Command::new("sh");
        c.args(["-c", "\"$0\"; exit $?"]).arg(helper(name));  // the shell stays, as the program that called pkexec
        c
    };
    let mut child = command.env("PKEXEC_UID", "1000").stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().unwrap();
    let _ = child.stdin.take().unwrap().write_all(format!("{request}\n").as_bytes());
    let out = child.wait_with_output().unwrap().stdout;
    String::from_utf8_lossy(&out).lines().filter_map(|l| serde_json::from_str(l).ok()).next_back().unwrap_or_else(|| panic!("{name} {request}: no answer"))
}

fn unlock(on: bool) {
    use std::os::unix::fs::PermissionsExt;
    const GRANT: &str = "/run/centurion/unlock.json";
    let _ = std::fs::remove_file(GRANT);
    if !on { return; }
    let pid = std::process::id() as i32;
    std::fs::create_dir_all("/run/centurion").unwrap();
    std::fs::write(GRANT, json!({"pid": pid, "start": centurion_helpers::proc_start_time(pid).unwrap(), "uid": 1000}).to_string()).unwrap();
    std::fs::set_permissions(GRANT, std::fs::Permissions::from_mode(0o600)).unwrap();
}

/// Every file a write could end in: the hardware, the kernel settings and what root applies later.
fn world() -> BTreeMap<String, String> {
    fn walk(dir: &Path, out: &mut BTreeMap<String, String>) {
        for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
            if e.file_type().unwrap().is_dir() { walk(&e.path(), out); }
            else { out.insert(e.path().display().to_string(), String::from_utf8_lossy(&std::fs::read(e.path()).unwrap_or_default()).trim().to_owned()); }
        }
    }
    let mut out = BTreeMap::new();
    for dir in ["/sys", "/run/lab", "/etc/centurion"] { walk(Path::new(dir), &mut out); }
    out.insert("confirmed".into(), std::fs::read_to_string("/var/lib/centurion/tune-risk.json").ok()
        .and_then(|t| serde_json::from_str::<Value>(&t).ok()).map_or(String::new(), |v| v["confirmed"].to_string()));
    out
}

fn changes(before: &BTreeMap<String, String>) -> Vec<(String, String)> {
    let now = world();
    let gone = before.keys().filter(|k| !now.contains_key(*k)).map(|k| (k.clone(), "(gone)".to_owned())).collect::<Vec<_>>();
    now.into_iter().filter(|(k, v)| before.get(k) != Some(v)).chain(gone).collect()
}

/// Every write that puts a new value somewhere, or makes one permanent.
fn new_values() -> Vec<(&'static str, Value)> {
    let tune = "tune-helper";
    let stored = "tune-profile-helper";
    let profile = "legion-profile-helper";
    let gpu = json!({"card": "card1", "device_path": "/sys/devices/x", "incarnation": "x", "pci_id": "1002:7550"});
    let amd = |op: &str| { let mut r = gpu.clone(); r["op"] = json!(op); r["trial"] = json!("t"); r };
    vec![
        (tune, json!({"op": "apply", "values": {"vm.swappiness": 1}})),
        (tune, json!({"op": "apply", "values": {"net.busy_poll": 50}, "trial_ms": 20_000})),
        (tune, json!({"op": "preset_save", "name": "Mine", "values": {"vm.swappiness": 1}})),
        (tune, json!({"op": "preset_delete", "name": "Mild"})),
        (tune, json!({"op": "capture_defaults"})),
        (tune, json!({"op": "scene_command", "command": "/bin/true", "scene": true})),
        (tune, json!({"op": "pstore_clear"})),
        (tune, json!({"op": "flight_interval", "seconds": 30})),
        (tune, json!({"op": "guard_reset"})),
        (tune, json!({"op": "calibration_park"})),
        (tune, json!({"op": "testing_keep", "id": "x"})),
        (tune, json!({"op": "testing_restore", "id": "x"})),
        (tune, json!({"op": "testing_preset_save", "name": "x"})),
        (tune, json!({"op": "testing_preset_apply", "name": "x"})),
        (stored, json!({"op": "apply_preset", "mode": "manual", "preset": "Risky", "replace": true, "trial_ms": 20_000})),
        (stored, json!({"op": "apply_scene_preset", "preset": "Risky", "trial_ms": 20_000, "scene": true})),
        (stored, json!({"op": "tune_keep", "id": "x"})),
        ("intel-uv-helper", json!({"op": "apply", "profile": {"voltage": {"core": -80}}})),
        ("intel-uv-helper", json!({"op": "apply", "profile": {"voltage": {"core": -80}}, "scene": true, "approve": true})),
        ("intel-uv-helper", json!({"op": "probe_uv_lock"})),
        ("intel-uv-helper", json!({"op": "set_boot", "profile": {"voltage": {"core": -80}}})),
        ("intel-uv-helper", json!({"op": "clear_boot"})),
        ("ryzen-co-helper", json!({"op": "set_coall", "params": {"value": -20}})),
        ("ryzen-co-helper", json!({"op": "set_coall", "params": {"value": -20}, "scene": true, "approve": true})),
        ("ryzen-co-helper", json!({"op": "trial_apply", "action": "set_coall", "params": {"value": -20}})),
        ("amdgpu-helper", amd("apply")),
        ("amdgpu-helper", amd("keep")),
        ("legion-gpu-helper", json!({"op": "apply", "values": {"ctgp": 100}})),
        ("legion-gpu-helper", json!({"op": "check", "values": {"ctgp": 100}})),
        ("legion-gpu-helper", json!({"op": "set_igpu_mode", "mode": 1})),
        ("legion-gpu-helper", json!({"op": "dgpu_release"})),
        ("fwattr-helper", json!({"path": "/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/ppt_pl1_spl/current_value", "value": "120"})),
        (profile, json!({"device": "fan1_target", "value": "1600"})),
        (profile, json!({"device": "camera_power", "value": "1"})),
        (profile, json!({"fan_table": "set", "levels": [1, 1, 1, 1, 1, 1, 1, 1, 1, 1]})),
        (profile, json!({"wmae_toggle": "set", "key": "custom_mode_fnq", "on": true})),
        (profile, json!({"wmae_toggle": "set_level", "key": "x", "value": 1})),
        ("lighting-helper", json!({"op": "set", "brightness": 1, "scene": true})),
        ("health-reader", json!({"op": "nvme_load", "controller": "nvme0"})),
        ("health-reader", json!({"op": "hotkeys"})),
        ("health-reader", json!({"op": "ksnap"})),
    ]
}

/// A helper, its request, and the files it may change with their new contents.
type OpenWrite = (&'static str, Value, Vec<(&'static str, &'static str)>);

/// What a locked window and every other program can still do, and the files it ends in.
fn open_writes() -> Vec<OpenWrite> {
    let stored = "tune-profile-helper";
    let profile = "legion-profile-helper";
    vec![
        // The values somebody approved with the PIN, by name; a risky one nobody confirmed stays out.
        (stored, json!({"op": "apply_preset", "mode": "manual", "preset": "Risky", "replace": true, "values": {"vm.swappiness": 99}}), vec![(SWAPPINESS, "20")]),
        (stored, json!({"op": "apply_scene_preset", "preset": "Mild", "confirm": {"net.busy_poll": "50"}}), vec![(SWAPPINESS, "10")]),
        // Ways back.
        (stored, json!({"op": "restore_keys", "keys": ["vm.swappiness"]}), vec![(SWAPPINESS, "60")]),
        (stored, json!({"op": "restore"}), vec![]),
        (stored, json!({"op": "release"}), vec![]),
        (stored, json!({"op": "prune"}), vec![]),
        (stored, json!({"op": "boot"}), vec![]),
        (stored, json!({"op": "tune_revert", "id": "x"}), vec![]),
        ("tune-helper", json!({"op": "testing_restore", "all": true}), vec![]),
        ("intel-uv-helper", json!({"op": "boot"}), vec![]),
        ("intel-uv-helper", json!({"op": "reset"}), vec![]),
        ("ryzen-co-helper", json!({"op": "reset"}), vec![]),
        ("amdgpu-helper", json!({"op": "stock_all"}), vec![]),
        // Switches of the laptop itself, each within what the firmware offers.
        (profile, json!({"profile": "performance"}), vec![("/sys/firmware/acpi/platform_profile", "performance")]),
        (profile, json!({"device": "charge_type", "value": "Fast"}), vec![("/sys/class/power_supply/BAT0/charge_types", "Fast")]),
        (profile, json!({"device": "fn_lock", "value": "1"}), vec![("/sys/bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock", "1")]),
        (profile, json!({"device": "usb_charging", "value": "1"}), vec![("/sys/bus/platform/drivers/ideapad_acpi/VPC2004:00/usb_charging", "1")]),
        (profile, json!({"device": "fan_fullspeed", "value": "1"}), vec![("/sys/class/hwmon/hwmon0/pwm1_enable", "0")]),
        (profile, json!({"device": "fan_fullspeed", "value": "0"}), vec![("/sys/class/hwmon/hwmon0/pwm1_enable", "2")]),
        (profile, json!({"device": FAN.rsplit('/').next(), "value": "0"}), vec![]),
    ]
}

#[test]
fn a_locked_window_writes_only_what_was_approved_or_goes_back() {
    common::isolated(SETUP, "a_locked_window_writes_only_what_was_approved_or_goes_back", &[("test", &[], || {
        std::fs::write("/etc/centurion/pin.json", "{}").unwrap();
        unlock(true);
        for (name, values) in [("Mild", json!({"vm.swappiness": 10})), ("Risky", json!({"vm.swappiness": 20, "net.busy_poll": 50}))] {
            assert_eq!(ask("tune-helper", &json!({"op": "preset_save", "name": name, "values": values}), true)["ok"], true);
        }

        let refused = |program: &str, direct: bool| for (name, request) in new_values() {
            let before = world();
            let reply = ask(name, &request, direct);
            assert!(reply["ok"] == false && reply["locked"] == true, "{program}: {name} {request}: {reply}");
            assert_eq!(changes(&before), [], "{program}: {name} {request}");
        };
        refused("another program beside an unlocked window", false);
        unlock(false);
        refused("the locked window", true);

        for (name, request, expected) in open_writes() {
            let before = world();
            let reply = ask(name, &request, false);
            assert_ne!(reply["locked"], true, "{name} {request}: {reply}");
            let expected: Vec<(String, String)> = expected.into_iter().map(|(f, v)| (f.to_owned(), v.to_owned())).collect();
            assert_eq!(changes(&before), expected, "{name} {request}: {reply}");
        }

        // Only the PIN stood in the way.
        for (name, request) in new_values() {
            if request["scene"] == true && request["approve"] != true || request["op"] == "hotkeys" { continue; }
            unlock(true);
            let reply = ask(name, &request, true);
            assert_ne!(reply["locked"], true, "{name} {request}: {reply}");
        }
        assert_eq!(std::fs::read_to_string(FAN).unwrap().trim(), "1600", "an unlocked window reaches the made-up hardware");
    })]);
}

/// polkit keeps the password of these two for the process that asked. A program that process started can turn into pkexec and has
/// the same parent, but the window starts every program other than pkexec in a session of its own (childsession.h).
#[test]
fn a_kept_password_is_not_lent_to_a_program_the_window_started() {
    common::isolated(SETUP, "a_kept_password_is_not_lent_to_a_program_the_window_started", &[("test", &[], || {
        for (name, request) in [("netguard-helper", json!({"op": "whitelist", "add": ["/home/user/game.exe"]})), ("sysadmin-helper", json!({"op": "rfkill", "index": 0, "block": true}))] {
            let reply = |own_session: bool| {
                let mut command = if own_session { let mut c = Command::new("setsid"); c.arg(helper(name)); c } else { Command::new(helper(name)) };
                let mut child = command.env("PKEXEC_UID", "1000").stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
                child.stdin.take().unwrap().write_all(format!("{request}\n").as_bytes()).unwrap();
                serde_json::from_slice::<Value>(&child.wait_with_output().unwrap().stdout).unwrap()
            };
            let refused = |r: &Value| r["error"].as_str().is_some_and(|e| e.starts_with("only the program that asked"));
            let before = world();
            let lent = reply(true);
            assert!(lent["ok"] == false && refused(&lent), "{name}: {lent}");
            assert_eq!(changes(&before), [], "{name}");
            let own = reply(false);
            assert!(!refused(&own), "{name}: {own}");
        }
        assert!(Path::new("/etc/centurion/netguard.json").exists(), "the window's own request is carried out");
    })]);
}
