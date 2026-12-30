//! What reaches the firmware of a Legion Pro 5 16IRX8 (82WK, BIOS KWCN54WW): every WMAE and WMAF write, byte for byte.
//!
//! Like tune_trial.rs, each test runs again inside its own mount namespace, with a made-up laptop in /sys, /run and /proc.
//! acpi_call is replaced by an EC that answers as that BIOS's DSDT does, so nothing reaches real hardware. Without root
//! or unprivileged user namespaces the tests say so and pass, unless CENTURION_REQUIRE_NAMESPACE is set (CI does).

use centurion_helpers::{calctx, legion_wmi as wmi};
use serde_json::{json, Value};
use std::process::Command;
use std::sync::Mutex;

const PROFILE: &str = "/sys/class/platform-profile/platform-profile-0/profile";
const SENT: &str = "/run/requests";
const CTGP: u32 = 0x0202_0000;
const BOOST: u32 = 0x0201_0000;
/// The Dynamic Boost floor: readable, but this BIOS sets it back to 0 after every write.
const FLOOR: u32 = 0x020B_0000;
const TAU: u32 = 0x0107_0000;
/// A plain on/off switch (Custom mode in Fn+Q).
const SWITCH: u32 = 0x0010_0000;

const SETUP: &str = r#"set -e
for d in /sys /run /var/cache /usr/libexec /opt /proc/driver; do [ ! -d $d ] || mount -t tmpfs -o mode=755 tmpfs $d; done
dmi=/sys/class/dmi/id; mkdir -p $dmi
echo LENOVO > $dmi/sys_vendor
echo "${LAB_TYPE:-82WK}" > $dmi/product_name
echo "${LAB_NAME:-Legion Pro 5 16IRX8}" > $dmi/product_version
echo "${LAB_BIOS:-KWCN54WW}" > $dmi/bios_version
pp=/sys/class/platform-profile/platform-profile-0; mkdir -p $pp
echo lenovo-wmi-gamezone > $pp/name
echo "low-power balanced performance custom" > $pp/choices
echo custom > $pp/profile
mkdir -p /sys/bus/wmi/devices /sys/devices/g/firmware_node
printf '%s\n' '\_SB_.GZFD' > /sys/devices/g/firmware_node/path
block() { mkdir /sys/devices/g/$1; echo $2 > /sys/devices/g/$1/object_id; echo $3 > /sys/devices/g/$1/instance_count; ln -s /sys/devices/g/$1 /sys/bus/wmi/devices/$1$LAB_WMI_SUFFIX; }
[ -n "$LAB_NO_WMAE" ] || block DC2A8805-3A8C-41BA-A6F7-092E0089CD3B AE 1
block 91433B17-B7B7-4640-BB40-34C67349FBEC A7 22
gpu=/sys/bus/pci/devices/0000:01:00.0
if [ -z "$LAB_GPU_OFF" ]; then
    mkdir -p $gpu/driver $gpu/power /proc/driver/nvidia/gpus/0000:01:00.0
    echo 0x10de > $gpu/vendor; echo 0x030000 > $gpu/class; echo active > $gpu/power/runtime_status
    echo 'GPU UUID: GPU-aa' > /proc/driver/nvidia/gpus/0000:01:00.0/information
fi
mkdir /opt/bin
printf '#!/bin/sh\necho "GPU 00000000:01:00.0"\necho " Min Power Limit : 5.00 W"\necho " Max Power Limit : %s.00 W"\necho " Current Power Limit : 80.00 W"\n' "${LAB_GPU_MAX:-140}" > /opt/bin/nvidia-smi
mkdir /usr/libexec/centurion
for h in fwattr-helper legion-gpu-helper; do
    printf '#!/bin/sh\necho "%s $(cat)" >> /run/requests\necho "{\\"ok\\": true}"\n' $h > /usr/libexec/centurion/$h
done
chmod 755 /opt/bin/nvidia-smi /usr/libexec/centurion/*
exec "$@"
"#;

/// Its name, the LAB_* variables that change the laptop, and the test itself.
type Part<'a> = (&'a str, &'a [(&'a str, &'a str)], fn());

/// Runs the parts on the made-up laptop, each in a process of its own: what the firmware lists is read once per process.
fn isolated(test: &str, parts: &[Part]) {
    if let Ok(part) = std::env::var("CENTURION_KWCN_LAB") {
        wmi::set_acpi_fake(Some(firmware));
        return parts.iter().find(|p| p.0 == part).unwrap().2();
    }
    let root = unsafe { libc::geteuid() } == 0;
    let enter = |command: &[&std::ffi::OsStr]| {
        let mut c = Command::new("unshare");
        c.args(["--mount", "--propagation", "private"]).args((!root).then_some("--map-root-user"))
            .args(["sh", "-c", SETUP, "sh"]).args(command);
        c
    };
    let probe = enter(&["true".as_ref()]).output();
    if !probe.as_ref().is_ok_and(|o| o.status.success()) {
        assert!(std::env::var_os("CENTURION_REQUIRE_NAMESPACE").is_none(), "no private mount namespace: {probe:?}");
        eprintln!("{test}: skipped, no private mount namespace here: {probe:?}");
        return;
    }
    let exe = std::env::current_exe().unwrap();
    for (part, env, _) in parts {
        let out = enter(&[exe.as_os_str(), "--exact".as_ref(), test.as_ref(), "--nocapture".as_ref()])
            .envs(env.iter().copied()).env("CENTURION_KWCN_LAB", part).output().unwrap();
        let text = format!("{}{}", String::from_utf8_lossy(&out.stdout), String::from_utf8_lossy(&out.stderr));
        assert!(out.status.success() && text.contains("1 passed"), "{part}: {text}");
    }
}

// ── the firmware ────────────────────────────────────────────────────────────

struct Ec { switch: u32, tau: u32, boost: u32, ctgp: u32, lost: u32, unreadable: bool, writes: Vec<(u32, u32)> }
static EC: Mutex<Ec> = Mutex::new(Ec { switch: 0, tau: 56, boost: 25, ctgp: 80, lost: 0, unreadable: false, writes: Vec::new() });
fn ec(change: impl FnOnce(&mut Ec)) { change(&mut EC.lock().unwrap()); }
fn sent() -> Vec<(u32, u32)> { std::mem::take(&mut EC.lock().unwrap().writes) }

const SECONDS: [u32; 13] = [20, 24, 28, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160];

/// WQA7, a part of it: (id | 0xFF00, value).
fn listed() -> Vec<(u32, u32)> {
    let mut v: Vec<_> = SECONDS.iter().map(|s| (TAU | 0xFF00, *s)).collect();
    v.extend([0, 10, 15, 20, 25].map(|w| (BOOST | 0xFF00, w)));
    v.extend([55, 80, 100, 115].map(|w| (CTGP | 0xFF00, w)));
    v
}

fn firmware(call: &str) -> String {
    let mut ec = EC.lock().unwrap();
    let words = |s: &str| -> Vec<u32> {
        let b: Vec<u8> = s.trim_matches(['{', '}']).split(',').map(|x| u8::from_str_radix(x.trim().trim_start_matches("0x"), 16).unwrap()).collect();
        assert_eq!(b.len() % 4, 0, "{s}");
        b.chunks(4).map(|c| u32::from_le_bytes(c.try_into().unwrap())).collect()
    };
    if let Some(i) = call.strip_prefix("\\_SB.GZFD.WQA7 0x") {
        let (id, value) = listed()[usize::from_str_radix(i, 16).unwrap()];
        let bytes: Vec<String> = [id.to_le_bytes(), value.to_le_bytes()].concat().iter().map(|b| format!("0x{b:02X}")).collect();
        return format!("{{{}}}", bytes.join(", "));
    }
    if let Some(id) = call.strip_prefix("\\_SB.GZFD.WMAE 0x0 0x11 ") {
        let value = match words(id)[..] { [TAU] => ec.tau, [BOOST] => ec.boost, [CTGP] => ec.ctgp, [FLOOR] => 0, [SWITCH] => ec.switch, _ => return "Error: AE_NOT_FOUND".into() };
        return if ec.unreadable { "Error: AE_TIME".into() } else { format!("0x{value:x}") };
    }
    if let Some(request) = call.strip_prefix("\\_SB.GZFD.WMAE 0x0 0x12 ") {
        let [id, value] = words(request)[..] else { panic!("{call}") };
        ec.writes.push((id, value));
        if id == ec.lost { return "0x0".into(); }
        match id {
            TAU => ec.tau = if SECONDS.contains(&value) { value } else { 56 },
            BOOST => ec.boost = value & 0xFF,
            CTGP => ec.ctgp = value & 0xFF,
            SWITCH => ec.switch = value,
            _ => panic!("a write to an id nobody asked for: {call}"),
        }
        return "0x0".into();
    }
    "Error: AE_NOT_FOUND".into()
}

fn apply(values: Value) -> bool {
    let reply = wmi::apply_with_expected(values.as_object().unwrap(), &Default::default());
    println!("{values}: {reply}");
    reply["ok"] == true
}

fn kernel_attribute(name: &str, value: i64, min: i64, max: i64) {
    let dir = format!("/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/{name}");
    std::fs::create_dir_all(&dir).unwrap();
    for (file, v) in [("current_value", value), ("default_value", value), ("min_value", min), ("max_value", max), ("scalar_increment", 1)] {
        std::fs::write(format!("{dir}/{file}"), v.to_string()).unwrap();
    }
}

// ── tests ───────────────────────────────────────────────────────────────────

#[test]
fn only_listed_values_reach_the_firmware() {
    fn refused(cases: &[Value]) {
        for values in cases { assert!(!apply(values.clone()), "{values}"); }
        assert_eq!(sent(), [], "a refused request writes nothing");
    }
    isolated("only_listed_values_reach_the_firmware", &[
        ("listed", &[], || {
            assert!(apply(json!({"ctgp": 115, "boost_up": 25, "pl1_tau": 160})));
            let mut writes = sent();
            writes.sort_unstable();
            assert_eq!(writes, [(TAU, 160), (BOOST, 25), (CTGP, 115)]);
            refused(&[json!({"ctgp": 0}), json!({"ctgp": -80}), json!({"ctgp": 80.5}), json!({"ctgp": "80"}), json!({"ctgp": null}), json!({"ctgp": 83}),
                json!({"ctgp": 120}), json!({"ctgp": (1i64 << 32) + 80}), json!({"ctgp": u64::MAX}), json!({"boost_up": 0}), json!({"boost_up": 30}),
                json!({"boost_down": 5}), json!({"pl1_tau": 0}), json!({"pl1_tau": 43}), json!({"pl1_tau": 161}), json!({"pl1_tau": 56, "ctgp": 120}), json!({"other": 1})]);
            std::fs::write(PROFILE, "balanced").unwrap();
            refused(&[json!({"ctgp": 80}), json!({"pl1_tau": 56})]);
        }),
        // A range from the kernel does not widen the list, neither here nor for a sysfs write.
        ("ranged", &[], || {
            kernel_attribute("ppt_pl1_tau", 56, 20, 160);
            kernel_attribute("gpu_nv_ctgp", 80, 55, 115);
            refused(&[json!({"pl1_tau": 43}), json!({"ctgp": 83})]);
            assert!(wmi::check_power_attribute("ppt_pl1_tau", 43).is_err() && wmi::check_power_attribute("gpu_nv_ctgp", 83).is_err());
            assert!(wmi::check_power_attribute("ppt_pl1_tau", 64).is_ok() && wmi::check_power_attribute("gpu_nv_ctgp", 100).is_ok());
        }),
        // Linux 6.18 without the legacy WMI names: every device has a number.
        ("numbered WMI devices", &[("LAB_WMI_SUFFIX", "-8")], || { assert!(apply(json!({"ctgp": 100}))); assert_eq!(sent(), [(CTGP, 100)]); }),
        // The GPU's own maximum counts too: 125 W less 25 W of Dynamic Boost.
        ("smaller GPU", &[("LAB_GPU_MAX", "125")], || { refused(&[json!({"ctgp": 115})]); assert!(apply(json!({"ctgp": 100}))); }),
        ("GPU off", &[("LAB_GPU_OFF", "1")], || { refused(&[json!({"ctgp": 80}), json!({"boost_up": 15})]); assert!(apply(json!({"pl1_tau": 64}))); }),
        ("no WMAE block", &[("LAB_NO_WMAE", "1")], || refused(&[json!({"ctgp": 100}), json!({"pl1_tau": 64})])),
    ]);
}

#[test]
fn rollback_writes_back_only_a_plausible_value() {
    isolated("rollback_writes_back_only_a_plausible_value", &[
        ("plausible", &[], || {
            ec(|e| e.lost = BOOST);
            assert!(!apply(json!({"ctgp": 100, "boost_up": 15})));
            assert_eq!(sent(), [(CTGP, 100), (BOOST, 15), (CTGP, 80)]);
        }),
        ("255 W", &[], || {
            ec(|e| { e.lost = BOOST; e.ctgp = 255; });
            assert!(!apply(json!({"ctgp": 100, "boost_up": 15})));
            assert_eq!(sent(), [], "255 W is no value to go back to");
        }),
        ("unreadable", &[], || {
            ec(|e| e.unreadable = true);
            assert!(!apply(json!({"ctgp": 100})) && !apply(json!({"pl1_tau": 64})));
            assert_eq!(sent(), []);
        }),
    ]);
}

#[test]
fn other_firmware_keeps_its_own_rules() {
    fn untouched() {
        kernel_attribute("ppt_pl1_tau", 8, 1, 28);
        assert_eq!(wmi::check_power_attribute("ppt_pl1_tau", 8), Ok(()), "the kernel's range is the whole rule");
        assert_eq!(wmi::gpu_wmae_key("ppt_pl1_tau"), None);
        for values in [json!({"ctgp": 80}), json!({"boost_up": 15}), json!({"pl1_tau": 56})] { assert!(!apply(values.clone()), "{values}"); }
        assert_eq!(sent(), []);
    }
    isolated("other_firmware_keeps_its_own_rules", &[
        ("other BIOS", &[("LAB_BIOS", "KWCN53WW")], untouched),
        ("other laptop", &[("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW")], untouched),
    ]);
}

/// KWCN47WW: the interfaces of the archive are the kernel's PL1 30-135 W and PL2 55-190 W, and PL3 without a range.
/// Its ACPI tables were not read: its own switches are shown, and nothing is written through them.
#[test]
fn a_bios_with_unread_tables_is_read_only_beside_the_kernel() {
    fn switch_on() -> Value { wmi::wmae_toggle_set("fnq_custom", true) }
    isolated("a_bios_with_unread_tables_is_read_only_beside_the_kernel", &[
        ("KWCN47WW", &[("LAB_BIOS", "KWCN47WW"), ("LAB_WMI_SUFFIX", "-8")], || {
            assert_eq!(wmi::wmae_toggles_get()["toggles"]["fnq_custom"], false, "still readable");
            for reply in [switch_on(), wmi::set_igpu_mode(1, true)] { assert!(reply["error"].as_str().unwrap().contains("read-only on BIOS KWCN47WW"), "{reply}"); }
            for values in [json!({"ctgp": 100}), json!({"boost_up": 15}), json!({"pl1_tau": 64})] { assert!(!apply(values.clone()), "{values}"); }

            assert!(!apply(json!({"spl": 80})), "no kernel attribute, no write");
            kernel_attribute("ppt_pl1_spl", 70, 30, 135);
            kernel_attribute("ppt_pl2_sppt", 119, 55, 190);
            kernel_attribute("ppt_pl3_fppt", 0, 0, 0);
            for values in [json!({"spl": 29}), json!({"spl": 136}), json!({"sppt": 54}), json!({"sppt": 191}), json!({"fppt": 200}), json!({"spl": 80, "sppt": 191})] {
                assert!(!apply(values.clone()), "{values}");
            }
            assert!(apply(json!({"spl": 135, "sppt": 190})) && apply(json!({"spl": 30, "sppt": 55})));
            // Outside Custom the kernel reports 0, as in the archive: no value to go back to, so no write.
            kernel_attribute("ppt_pl1_spl", 0, 30, 135);
            assert!(!apply(json!({"spl": 80})));
            assert_eq!(sent(), []);
        }),
        ("KWCN54WW", &[], || { assert_eq!(switch_on()["ok"], true); assert_eq!(sent(), [(SWITCH, 1)]); }),
        ("other laptop", &[("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW")], || {
            assert_eq!(switch_on()["ok"], true, "other models keep their rules");
            assert_eq!(sent(), [(SWITCH, 1)]);
        }),
    ]);
}

/// fwattr-helper refuses a batch that mixes PL1 tau with kernel attributes, so a calibration scene sends it by itself.
#[test]
fn a_calibration_scene_sends_pl1_tau_by_itself() {
    isolated("a_calibration_scene_sends_pl1_tau_by_itself", &[("scene", &[], || {
        kernel_attribute("ppt_pl1_spl", 70, 30, 135);
        calctx::apply_scene_power(&json!({"firmware": {"ppt_pl1_spl": 80, "ppt_pl1_tau": 64}}));
        let journal: Value = serde_json::from_str(&std::fs::read_to_string(calctx::SCENE_JOURNAL).unwrap()).unwrap();
        assert_eq!(journal["firmware"], json!({"ppt_pl1_spl": 70, "ppt_pl1_tau": 56}));
        let requests = std::fs::read_to_string(SENT).unwrap();
        let requests: Vec<_> = requests.lines().map(|l| l.split_once(' ').unwrap()).collect();
        assert_eq!(requests.len(), 2, "{requests:?}");
        assert!(requests[0].0 == "fwattr-helper" && !requests[0].1.contains("tau"), "{requests:?}");
        assert_eq!((requests[1].0, serde_json::from_str::<Value>(requests[1].1).unwrap()),
            ("legion-gpu-helper", json!({"op": "apply", "values": {"pl1_tau": 64}})));
    })]);
}
