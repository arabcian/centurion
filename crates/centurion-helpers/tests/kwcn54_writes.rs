//! What reaches the firmware of a Legion Pro 5 16IRX8 (82WK, BIOS KWCN54WW or KWCN47WW): every WMAE and WMAF write, byte for byte.
//!
//! Like tune_trial.rs, each test runs again inside its own mount namespace, with a made-up laptop in /sys, /run and /proc.
//! acpi_call is replaced by an EC that answers as their DSDT does (the same `\_SB.GZFD` in both), so nothing reaches real hardware. Without root
//! or unprivileged user namespaces the tests say so and pass, unless CENTURION_REQUIRE_NAMESPACE is set (CI does).

mod common;

use centurion_helpers::{calctx, legion_wmi as wmi};
use serde_json::{json, Value};
use std::sync::Mutex;

const PROFILE: &str = "/sys/class/platform-profile/platform-profile-0/profile";
const SENT: &str = "/run/requests";
const CTGP: u32 = 0x0202_0000;
const BOOST: u32 = 0x0201_0000;
/// The Dynamic Boost floor: readable, but this BIOS sets it back to 0 after every write.
const FLOOR: u32 = 0x020B_0000;
const TAU: u32 = 0x0107_0000;
const PL1: u32 = 0x0102_0000;
const PL2: u32 = 0x0101_0000;
/// CPU power under CPU+GPU load, CPU and GPU temperature limit, CPU+GPU total offset.
const CPU_CL: u32 = 0x0106_0000;
const CPU_TEMP: u32 = 0x0104_0000;
const GPU_TEMP: u32 = 0x0203_0000;
const AC_OFFSET: u32 = 0x0204_0000;
/// A plain on/off switch (Custom mode in Fn+Q). This BIOS's method has no such id.
const SWITCH: u32 = 0x0010_0000;
/// Another one, which it has (start when the charger is plugged in).
const BOOT: u32 = 0x0301_0001;

const SETUP: &str = r#"set -e
umask 022  # a user's 0002 makes group-writable what the helpers only trust as root's own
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
block 92549549-4BDE-4F06-AC04-CE8BF898DBAA AB 1
[ -n "$LAB_NO_LIST" ] || block 91433B17-B7B7-4640-BB40-34C67349FBEC A7 22
[ -n "$LAB_NO_RANGES" ] || block 7A8F5407-CB67-4D6E-B547-39B3BE018154 A5 7
block 887B54E3-DDDC-4B2C-8B88-68A26A8835D0 AA 1
if [ -z "$LAB_BATTERY" ]; then ac=/sys/class/power_supply/ACAD; mkdir -p $ac; echo Mains > $ac/type; echo 1 > $ac/online; fi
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
# An ordinary user's namespace shows the real / and /usr as nobody's, and a tool counts only where every directory above it is root's.
new=/run/newroot; mkdir $new; mount -t tmpfs -o mode=755 tmpfs $new; mkdir $new/usr
for e in /* /usr/*; do
    [ $e != /usr ] || continue
    if [ -L $e ]; then cp -P $e $new$e; elif [ -d $e ]; then mkdir $new$e; mount --rbind $e $new$e; fi
done
exec chroot $new "$@"
"#;

/// Runs the parts on the made-up laptop, each in a process of its own: what the firmware lists is read once per process.
fn isolated(test: &str, parts: &[common::Part]) {
    wmi::set_acpi_fake(Some(firmware));
    common::isolated(SETUP, test, parts);
}

// ── the firmware ────────────────────────────────────────────────────────────

struct Ec { cl: u32, cpu_temp: u32, gpu_temp: u32, offset: u32, weak: bool, boot: u32, switch: u32, tau: u32, boost: u32, ctgp: u32, pl1: u32, pl2: u32, lost: u32, unreadable: bool, small_gpu: bool, denied: bool, list_reads: u32, writes: Vec<(u32, u32)>, fans: [u8; 10], stuck: bool, fan_calls: Vec<String> }
static EC: Mutex<Ec> = Mutex::new(Ec { cl: 55, cpu_temp: 97, gpu_temp: 87, offset: 80, weak: false, boot: 0, switch: 0, tau: 56, boost: 25, ctgp: 80, pl1: 70, pl2: 119, lost: 0, unreadable: false, small_gpu: false, denied: false, list_reads: 0, writes: Vec::new(),
    fans: [1, 2, 3, 4, 5, 6, 7, 8, 8, 8], stuck: false, fan_calls: Vec::new() });
fn ec(change: impl FnOnce(&mut Ec)) { change(&mut EC.lock().unwrap()); }
fn sent() -> Vec<(u32, u32)> { std::mem::take(&mut EC.lock().unwrap().writes) }

const SECONDS: [u32; 13] = [20, 24, 28, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160];

/// WQA7, a part of it: (id | 0xFF00, value).
fn listed(small_gpu: bool) -> Vec<(u32, u32)> {
    let mut v: Vec<_> = SECONDS.iter().map(|s| (TAU | 0xFF00, *s)).collect();
    v.extend(if small_gpu { [0, 5, 5, 10, 15] } else { [0, 10, 15, 20, 25] }.map(|w| (BOOST | 0xFF00, w)));
    v.extend(if small_gpu { [50, 75, 90, 100] } else { [55, 80, 100, 115] }.map(|w| (CTGP | 0xFF00, w)));
    v
}

const CPU_TEMP_ROW: u32 = CPU_TEMP | 0xFF00;
const GPU_TEMP_ROW: u32 = GPU_TEMP | 0xFF00;

/// WQA5, a part of it: id with the mode byte, flags, default, step, min, max.
const RANGES: [[u32; 6]; 7] = [
    [PL1 | 0x0100, 1, 65, 1, 30, 135], [CPU_CL | 0xE000, 1, 60, 1, 15, 110], [CPU_CL | 0xFF00, 7, 55, 1, 15, 110],
    [CPU_TEMP | 0xFF00, 7, 97, 1, 85, 100], [GPU_TEMP | 0xFF00, 7, 87, 1, 75, 87], [AC_OFFSET | 0xFF00, 7, 80, 1, 10, 110],
    [0x0108_0100, 16, 0, 0, 0, 0],
];

fn firmware(call: &str) -> String {
    let mut ec = EC.lock().unwrap();
    let words = |s: &str| -> Vec<u32> {
        let b: Vec<u8> = s.trim_matches(['{', '}']).split(',').map(|x| u8::from_str_radix(x.trim().trim_start_matches("0x"), 16).unwrap()).collect();
        assert_eq!(b.len() % 4, 0, "{s}");
        b.chunks(4).map(|c| u32::from_le_bytes(c.try_into().unwrap())).collect()
    };
    if let Some(i) = call.strip_prefix("\\_SB.GZFD.WQA7 0x") {
        ec.list_reads += 1;
        let (id, value) = listed(ec.small_gpu)[usize::from_str_radix(i, 16).unwrap()];
        let bytes: Vec<String> = [id.to_le_bytes(), value.to_le_bytes()].concat().iter().map(|b| format!("0x{b:02X}")).collect();
        return format!("{{{}}}", bytes.join(", "));
    }
    if let Some(i) = call.strip_prefix("\\_SB.GZFD.WQA5 0x") {
        let mut row = RANGES[usize::from_str_radix(i, 16).unwrap()];
        if ec.denied {
            if row[0] == 0x0108_0100 { row = [CTGP | 0xFF00, 3, 80, 0, 0, 0]; }
            if row[0] == CPU_CL | 0xE000 { row = [TAU | 0xFF00, 3, 56, 0, 0, 0]; }
            if matches!(row[0], CPU_TEMP_ROW | GPU_TEMP_ROW) { row[1] = 3; }
        }
        let bytes: Vec<String> = row.iter().flat_map(|v| v.to_le_bytes()).map(|b| format!("0x{b:02X}")).collect();
        return format!("{{{}}}", bytes.join(", "));
    }
    // GameZone: smart fan support, "adapter fits" and "charge mode".
    if let Some(call) = call.strip_prefix("\\_SB.GZFD.WMAA ") {
        let method = u32::from_str_radix(call.split_whitespace().nth(1).unwrap().trim_start_matches("0x"), 16).unwrap();
        return match method { 0x2B => "0x6", 0x3E => if ec.weak { "0x0" } else { "0x1" }, 0x2F => if ec.weak { "0x2" } else { "0x1" }, _ => "0x0" }.into();
    }
    if let Some(id) = call.strip_prefix("\\_SB.GZFD.WMAE 0x0 0x11 ") {
        let value = match words(id)[..] { [TAU] => ec.tau, [BOOST] => ec.boost, [CTGP] => ec.ctgp, [PL1] => ec.pl1, [PL2] => ec.pl2, [FLOOR] => 0, [SWITCH] => ec.switch, [BOOT] => ec.boot,
            [CPU_CL] => ec.cl, [CPU_TEMP] => ec.cpu_temp, [GPU_TEMP] => ec.gpu_temp, [AC_OFFSET] => ec.offset, _ => return "Error: AE_NOT_FOUND".into() };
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
            PL1 => ec.pl1 = value & 0xFF,
            PL2 => ec.pl2 = value & 0xFF,
            SWITCH => ec.switch = value,
            BOOT => ec.boot = value,
            CPU_CL => ec.cl = value & 0xFF,
            CPU_TEMP => ec.cpu_temp = value & 0xFF,
            GPU_TEMP => ec.gpu_temp = value & 0xFF,
            AC_OFFSET => ec.offset = value & 0xFF,
            _ => panic!("a write to an id nobody asked for: {call}"),
        }
        return "0x0".into();
    }
    // WMAB: 5 answers with a count and ten dwords, cut as acpi_call cuts them; 6 copies FSS0..FSS9.
    if let Some(call) = call.strip_prefix("\\_SB.GZFD.WMAB 0 0x0") {
        ec.fan_calls.push(call.into());
        if let Some(hex) = call.strip_prefix("6 b") {
            let byte = |i: usize| u8::from_str_radix(&hex[2 * i..2 * i + 2], 16).unwrap();
            if !ec.stuck { ec.fans = std::array::from_fn(|i| byte(6 + 2 * i)); }
            return "0x0".into();
        }
        let bytes: Vec<String> = std::iter::once(10).chain(ec.fans).flat_map(|v| [v, 0, 0, 0]).take(42).map(|b| format!("0x{b:02x}")).collect();
        return format!("{{{},", bytes.join(", "));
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
    fn listed_only() {
        assert!(apply(json!({"ctgp": 115, "boost_up": 25, "pl1_tau": 160})));
        let mut writes = sent();
        writes.sort_unstable();
        assert_eq!(writes, [(TAU, 160), (BOOST, 25), (CTGP, 115)]);
        // Every watt in between, and no Dynamic Boost at all.
        assert!(apply(json!({"ctgp": 83, "boost_up": 0})) && apply(json!({"boost_up": 12})));
        assert_eq!(sent().len(), 3);
        refused(&[json!({"ctgp": 0}), json!({"ctgp": -80}), json!({"ctgp": 80.5}), json!({"ctgp": "80"}), json!({"ctgp": null}), json!({"ctgp": 4}),
            json!({"ctgp": 120}), json!({"ctgp": (1i64 << 32) + 80}), json!({"ctgp": u64::MAX}), json!({"boost_up": -1}), json!({"boost_up": 26}), json!({"boost_up": 30}),
            json!({"boost_down": 5}), json!({"pl1_tau": 0}), json!({"pl1_tau": 43}), json!({"pl1_tau": 161}), json!({"pl1_tau": 56, "ctgp": 120}), json!({"other": 1})]);
        std::fs::write(PROFILE, "balanced").unwrap();
        refused(&[json!({"ctgp": 80}), json!({"pl1_tau": 56})]);
    }
    isolated("only_listed_values_reach_the_firmware", &[
        ("listed", &[], listed_only),
        ("listed on KWCN47WW", &[("LAB_BIOS", "KWCN47WW")], listed_only),
        // A range from the kernel does not widen the list, neither here nor for a sysfs write.
        ("ranged", &[], || {
            kernel_attribute("ppt_pl1_tau", 56, 20, 160);
            kernel_attribute("gpu_nv_ctgp", 80, 55, 115);
            refused(&[json!({"pl1_tau": 43}), json!({"ctgp": 54})]);
            assert!(wmi::check_power_attribute("ppt_pl1_tau", 43).is_err() && wmi::check_power_attribute("gpu_nv_ctgp", 116).is_err());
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

/// The kernel's attribute gives the range; its current_value (0, its id is none of this BIOS's) is not used.
#[test]
fn pl1_and_pl2_go_through_the_firmware_method() {
    fn both_limits() {
        for values in [json!({"spl": 80}), json!({"sppt": 100})] { assert!(!apply(values.clone()), "no kernel range, no write: {values}"); }
        kernel_attribute("ppt_pl1_spl", 0, 30, 135);
        kernel_attribute("ppt_pl2_sppt", 0, 55, 190);
        for values in [json!({"spl": 0}), json!({"spl": 29}), json!({"spl": 136}), json!({"sppt": 54}), json!({"sppt": 191}), json!({"spl": 80, "sppt": 191})] {
            assert!(!apply(values.clone()), "{values}");
        }
        assert_eq!(sent(), []);
        assert_eq!((wmi::read_feature("spl"), wmi::read_feature("sppt")), (Ok(70), Ok(119)));
        let status = &wmi::status(false)["values"];
        assert_eq!([&status["spl"]["value"], &status["spl"]["min"], &status["spl"]["max"], &status["spl"]["writable"]], [&json!(70), &json!(30), &json!(135), &json!(true)]);
        assert!(apply(json!({"spl": 130, "sppt": 150})));
        let mut writes = sent();
        writes.sort_unstable();
        assert_eq!(writes, [(PL2, 150), (PL1, 130)]);
        // One is not taken: the other goes back.
        ec(|e| e.lost = PL1);
        assert!(!apply(json!({"spl": 60, "sppt": 100})));
        assert_eq!(EC.lock().unwrap().pl2, 150);
        ec(|e| { e.lost = 0; e.pl1 = 0; e.writes.clear(); });
        assert!(!apply(json!({"spl": 80})), "0 W is no value to go back to");
        ec(|e| e.pl1 = 70);
        std::fs::write(PROFILE, "balanced").unwrap();
        assert!(!apply(json!({"spl": 80})));
        assert_eq!(sent(), []);
    }
    isolated("pl1_and_pl2_go_through_the_firmware_method", &[
        ("KWCN54WW", &[], both_limits),
        ("KWCN47WW", &[("LAB_BIOS", "KWCN47WW")], both_limits),
        ("unread tables", &[("LAB_BIOS", "KWCN53WW")], || {
            kernel_attribute("ppt_pl1_spl", 0, 30, 135);
            assert!(!wmi::kernel_id_misses("ppt_pl1_spl") && !apply(json!({"spl": 80})));
            assert_eq!(sent(), []);
        }),
    ]);
}

/// The limits this kernel has no attribute for: the firmware's own list is the range, Custom the only mode.
#[test]
fn limits_without_a_kernel_attribute_follow_the_firmware_list() {
    fn refused(cases: &[Value]) {
        for values in cases { assert!(!apply(values.clone()), "{values}"); }
        assert_eq!(sent(), [], "a refused request writes nothing");
    }
    fn all_four() {
        let status = wmi::status(false);
        for (key, value, min, max) in [("cpu_cl", 55, 15, 110), ("cpu_temp", 97, 85, 100), ("gpu_temp", 87, 75, 87), ("ac_offset", 80, 10, 110)] {
            let row = &status["values"][key];
            assert_eq!([&row["value"], &row["min"], &row["max"], &row["step"], &row["default"], &row["writable"]],
                [&json!(value), &json!(min), &json!(max), &json!(1), &json!(value), &json!(true)], "{key}: {row}");
            refused(&[json!({key: min - 1}), json!({key: max + 1}), json!({key: 0}), json!({key: "80"}), json!({key: (1i64 << 32) + value})]);
        }
        assert!(apply(json!({"cpu_cl": 90})));
        assert!(apply(json!({"cpu_temp": 90, "gpu_temp": 80, "ac_offset": 60})));
        let mut writes = sent();
        writes.sort_unstable();
        assert_eq!(writes, [(CPU_TEMP, 90), (CPU_CL, 90), (GPU_TEMP, 80), (AC_OFFSET, 60)]);
        // One is not taken: the other goes back.
        ec(|e| e.lost = CPU_CL);
        assert!(!apply(json!({"cpu_temp": 95, "cpu_cl": 40})));
        ec(|e| assert_eq!((e.cpu_temp, e.cl), (90, 90)));
        ec(|e| { e.lost = 0; e.cl = 0; e.writes.clear(); });
        refused(&[json!({"cpu_cl": 40})]);
        ec(|e| e.cl = 55);
        std::fs::write(PROFILE, "balanced").unwrap();
        refused(&[json!({"cpu_cl": 40}), json!({"cpu_temp": 90}), json!({"gpu_temp": 80}), json!({"ac_offset": 60})]);
    }
    isolated("limits_without_a_kernel_attribute_follow_the_firmware_list", &[
        ("KWCN54WW", &[], all_four),
        ("KWCN47WW", &[("LAB_BIOS", "KWCN47WW"), ("LAB_WMI_SUFFIX", "-8")], all_four),
        ("no list", &[("LAB_NO_RANGES", "1")], || {
            refused(&[json!({"cpu_cl": 40}), json!({"cpu_temp": 90}), json!({"gpu_temp": 80}), json!({"ac_offset": 60})]);
            assert!(wmi::status(false)["values"].get("cpu_cl").is_none(), "no row without a range");
        }),
        ("GPU off", &[("LAB_GPU_OFF", "1")], || {
            refused(&[json!({"gpu_temp": 80}), json!({"ac_offset": 60})]);
            let status = wmi::status(false);
            assert!(status["values"]["gpu_temp"].get("value").is_none(), "not read either: {status}");
            assert!(apply(json!({"cpu_cl": 40})));
        }),
        ("on battery", &[("LAB_BATTERY", "1")], || { refused(&[json!({"ac_offset": 60})]); assert!(apply(json!({"cpu_cl": 40, "gpu_temp": 80}))); }),
        ("weak adapter", &[], || {
            ec(|e| e.weak = true);
            refused(&[json!({"ac_offset": 60}), json!({"ac_offset": 60, "cpu_cl": 40})]);
            assert_eq!(wmi::status(false)["values"]["ac_offset"]["writable"], false);
        }),
        // A kernel whose attribute answers is used, and its writes do not reach WMAE; one that reads 0 is not.
        ("kernel attribute", &[], || {
            kernel_attribute("cpu_temp", 97, 85, 100);
            assert_eq!(wmi::gpu_wmae_key("cpu_temp"), None);
            assert!(apply(json!({"cpu_temp": 90})));
            assert_eq!(sent(), []);
            assert_eq!(std::fs::read_to_string("/sys/class/firmware-attributes/lenovo-wmi-other-0/attributes/cpu_temp/current_value").unwrap(), "90");
            kernel_attribute("cpu_temp", 0, 85, 100);
            assert_eq!(wmi::gpu_wmae_key("cpu_temp"), Some("cpu_temp"));
            assert!(apply(json!({"cpu_temp": 92})));
            assert_eq!(sent(), [(CPU_TEMP, 92)]);
        }),
        ("unread tables", &[("LAB_BIOS", "KWCN53WW")], || {
            assert_eq!(wmi::gpu_wmae_key("ppt_cpu_cl"), None);
            refused(&[json!({"cpu_cl": 40}), json!({"cpu_temp": 90}), json!({"gpu_temp": 80}), json!({"ac_offset": 60})]);
        }),
        ("other laptop", &[("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW")], || {
            assert!(wmi::gpu_wmae_key("ppt_cpu_cl").is_none() && wmi::feat("cpu_cl").is_none() && wmi::feat("ac_offset").unwrap().id == 0);
            refused(&[json!({"cpu_cl": 40}), json!({"ac_offset": 60})]);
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
        ("other laptop without the list", &[("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW"), ("LAB_NO_LIST", "1")], untouched),
    ]);
}

/// cTGP and Dynamic Boost on a laptop whose tables nobody read: the firmware's list gives the maximum.
#[test]
fn gpu_limits_follow_the_firmware_list_on_every_model() {
    const OTHER: [(&str, &str); 3] = [("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW")];
    const PRO7: [(&str, &str); 3] = [("LAB_TYPE", "83RU"), ("LAB_NAME", "Legion Pro 7 16AFR10H"), ("LAB_BIOS", "SMCN20WW")];
    fn refused(cases: &[Value]) {
        for values in cases { assert!(!apply(values.clone()), "{values}"); }
        assert_eq!(sent(), [], "a refused request writes nothing");
    }
    isolated("gpu_limits_follow_the_firmware_list_on_every_model", &[
        ("other laptop", &OTHER, || {
            let status = &wmi::status(false)["values"];
            assert_eq!([&status["ctgp"]["min"], &status["ctgp"]["max"], &status["ctgp"]["writable"]], [&json!(5), &json!(115), &json!(true)], "{status}");
            assert_eq!(status["boost_up"]["allowed"], json!((0..=25).collect::<Vec<_>>()));
            refused(&[json!({"ctgp": 4}), json!({"ctgp": 120}), json!({"boost_up": 26}), json!({"pl1_tau": 43}), json!({"ctgp": 80, "boost_up": 26})]);
            assert!(wmi::check_power_attribute("gpu_nv_ctgp", 116).is_err() && wmi::check_power_attribute("gpu_nv_ctgp", 83).is_ok());
            assert!(apply(json!({"ctgp": 83, "boost_up": 0})) && apply(json!({"boost_up": 12})));
            let mut writes = sent();
            writes.sort_unstable();
            assert_eq!(writes, [(BOOST, 0), (BOOST, 12), (CTGP, 83)]);
        }),
        // 115 W with 15 W of Dynamic Boost: cTGP goes to 100 W, not to 115 - 25.
        ("smaller Dynamic Boost", &[OTHER[0], OTHER[1], OTHER[2], ("LAB_GPU_MAX", "115")], || {
            ec(|e| { e.small_gpu = true; e.boost = 15; e.ctgp = 75; });
            let status = &wmi::status(false)["values"];
            assert_eq!([&status["ctgp"]["max"], &status["boost_up"]["max"]], [&json!(100), &json!(15)], "{status}");
            refused(&[json!({"boost_up": 16}), json!({"boost_up": 20}), json!({"ctgp": 101})]);
            assert!(apply(json!({"ctgp": 100})));
            assert_eq!(sent(), [(CTGP, 100)]);
        }),
        ("firmware says not writable", &OTHER, || {
            ec(|e| e.denied = true);
            assert_eq!(wmi::status(false)["values"]["ctgp"]["writable"], false);
            refused(&[json!({"ctgp": 80})]);
        }),
        ("GPU off", &[OTHER[0], OTHER[1], OTHER[2], ("LAB_GPU_OFF", "1")], || {
            let status = &wmi::status(false)["values"];
            assert!(status["ctgp"].get("value").is_none() && status["ctgp"].get("allowed").is_none(), "{status}");
            refused(&[json!({"ctgp": 80}), json!({"boost_up": 15})]);
        }),
        ("unread 16IRX8", &[("LAB_BIOS", "KWCN53WW")], || { refused(&[json!({"ctgp": 80})]); assert_eq!(EC.lock().unwrap().list_reads, 0); }),
        // Its method takes every watt: the list only gives the maximum.
        ("16AFR10H", &PRO7, || {
            let status = &wmi::status(false)["values"];
            assert_eq!([&status["ctgp"]["min"], &status["ctgp"]["max"], &status["boost_up"]["min"], &status["boost_up"]["max"]],
                [&json!(5), &json!(115), &json!(0), &json!(25)], "{status}");
            refused(&[json!({"ctgp": 4}), json!({"ctgp": 0}), json!({"ctgp": 116}), json!({"boost_up": -1}), json!({"boost_up": 26}), json!({"ctgp": 99, "boost_up": 26})]);
            assert!(wmi::check_power_attribute("gpu_nv_ctgp", 99).is_ok() && wmi::check_power_attribute("gpu_nv_ppab", 1).is_ok());
            assert!(apply(json!({"ctgp": 99, "boost_up": 1})));
            let mut writes = sent();
            writes.sort_unstable();
            assert_eq!(writes, [(BOOST, 1), (CTGP, 99)]);
        }),
        // 0 W of Dynamic Boost, without a kernel attribute: it can be left again, and a failed write goes back to it.
        ("16AFR10H at 0 W", &PRO7, || {
            assert!(apply(json!({"boost_up": 0})));
            let status = &wmi::status(false)["values"]["boost_up"];
            assert_eq!([&status["value"], &status["writable"]], [&json!(0), &json!(true)], "{status}");
            assert!(status.get("baseline_issue").is_none() && wmi::check_power_attribute("gpu_nv_ppab", 0).is_ok());
            assert!(apply(json!({"boost_up": 20})) && apply(json!({"boost_up": 0})));
            assert_eq!(sent(), [(BOOST, 0), (BOOST, 20), (BOOST, 0)]);
            ec(|e| e.lost = CTGP);
            assert!(!apply(json!({"boost_up": 10, "ctgp": 99})));
            ec(|e| assert_eq!(e.boost, 0));
        }),
        ("16AFR10H with a smaller Dynamic Boost", &[PRO7[0], PRO7[1], PRO7[2], ("LAB_GPU_MAX", "115")], || {
            ec(|e| { e.small_gpu = true; e.boost = 15; e.ctgp = 75; });
            refused(&[json!({"boost_up": 16}), json!({"ctgp": 101})]);
            assert!(apply(json!({"boost_up": 14, "ctgp": 99})));
        }),
        // No list: the fixed limits, as before.
        ("16AFR10H without the list", &[PRO7[0], PRO7[1], PRO7[2], ("LAB_NO_LIST", "1")], || {
            kernel_attribute("gpu_nv_ctgp", 80, 0, 0);
            kernel_attribute("gpu_nv_ppab", 25, 0, 0);
            let status = &wmi::status(false)["values"];
            assert_eq!([&status["ctgp"]["min"], &status["ctgp"]["max"], &status["boost_up"]["max"]], [&json!(5), &json!(115), &json!(25)], "{status}");
            refused(&[json!({"ctgp": 116}), json!({"boost_up": 26}), json!({"boost_up": 0})]);
            assert!(apply(json!({"ctgp": 83, "boost_up": 12})));
        }),
    ]);
}

/// PL1 tau and the two temperature limits on a laptop whose tables nobody read: only what the firmware lists, and only
/// where the kernel has no range.
#[test]
fn tau_and_temperature_limits_follow_the_firmware_list_on_every_model() {
    const OTHER: [(&str, &str); 3] = [("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW")];
    const PRO7: [(&str, &str); 3] = [("LAB_TYPE", "83RU"), ("LAB_NAME", "Legion Pro 7 16AFR10H"), ("LAB_BIOS", "SMCN20WW")];
    fn refused(cases: &[Value]) {
        for values in cases { assert!(!apply(values.clone()), "{values}"); }
        assert_eq!(sent(), [], "a refused request writes nothing");
    }
    fn all_three() -> [Value; 3] { [json!({"pl1_tau": 64}), json!({"cpu_temp": 90}), json!({"gpu_temp": 80})] }
    fn open() {
        let status = &wmi::status(false)["values"];
        assert_eq!([&status["pl1_tau"]["allowed"], &status["pl1_tau"]["writable"]], [&json!(SECONDS), &json!(true)], "{status}");
        for (key, min, max) in [("cpu_temp", 85, 100), ("gpu_temp", 75, 87)] {
            assert_eq!([&status[key]["min"], &status[key]["max"], &status[key]["writable"]], [&json!(min), &json!(max), &json!(true)], "{key}: {status}");
            refused(&[json!({key: min - 1}), json!({key: max + 1}), json!({key: 0})]);
        }
        refused(&[json!({"pl1_tau": 43}), json!({"pl1_tau": 0}), json!({"cpu_temp": 90, "pl1_tau": 43}), json!({"cpu_cl": 40}), json!({"ac_offset": 60})]);
        assert_eq!(["ppt_pl1_tau", "cpu_temp", "gpu_temp"].map(wmi::gpu_wmae_key), [Some("pl1_tau"), Some("cpu_temp"), Some("gpu_temp")]);
        assert!(apply(json!({"pl1_tau": 64, "cpu_temp": 90, "gpu_temp": 80})));
        let mut writes = sent();
        writes.sort_unstable();
        assert_eq!(writes, [(CPU_TEMP, 90), (TAU, 64), (GPU_TEMP, 80)]);
        ec(|e| e.lost = CPU_TEMP);
        assert!(!apply(json!({"cpu_temp": 95, "pl1_tau": 56})));
        ec(|e| { assert_eq!((e.cpu_temp, e.tau), (90, 64)); e.writes.clear(); });
        std::fs::write(PROFILE, "balanced").unwrap();
        refused(&all_three());
    }
    isolated("tau_and_temperature_limits_follow_the_firmware_list_on_every_model", &[
        ("other laptop", &OTHER, open),
        ("16AFR10H", &PRO7, open),
        ("kernel range", &OTHER, || {
            kernel_attribute("ppt_pl1_tau", 8, 1, 28);
            kernel_attribute("cpu_temp", 97, 85, 100);
            kernel_attribute("gpu_temp", 85, 75, 87);
            assert_eq!(["ppt_pl1_tau", "cpu_temp", "gpu_temp"].map(wmi::gpu_wmae_key), [None; 3]);
            assert!(wmi::status(false)["values"].get("pl1_tau").is_none());
            assert!(!apply(json!({"pl1_tau": 64})) && apply(json!({"cpu_temp": 90, "gpu_temp": 80})));
            assert_eq!(sent(), [], "the kernel's attributes were used");
        }),
        ("kernel without a range", &OTHER, || {
            kernel_attribute("cpu_temp", 0, 0, 0);
            assert!(apply(json!({"cpu_temp": 90})));
            assert_eq!(sent(), [(CPU_TEMP, 90)]);
        }),
        ("firmware says not writable", &OTHER, || { ec(|e| e.denied = true); refused(&all_three()); }),
        ("16AFR10H says not writable", &PRO7, || { ec(|e| e.denied = true); refused(&all_three()); }),
        ("no lists", &[OTHER[0], OTHER[1], OTHER[2], ("LAB_NO_LIST", "1"), ("LAB_NO_RANGES", "1")], || refused(&all_three())),
        ("16AFR10H without lists", &[PRO7[0], PRO7[1], PRO7[2], ("LAB_NO_LIST", "1"), ("LAB_NO_RANGES", "1")], || refused(&all_three())),
        ("GPU off", &[OTHER[0], OTHER[1], OTHER[2], ("LAB_GPU_OFF", "1")], || {
            refused(&[json!({"gpu_temp": 80})]);
            assert!(wmi::status(false)["values"]["gpu_temp"].get("value").is_none());
            assert!(apply(json!({"pl1_tau": 64, "cpu_temp": 90})));
        }),
        ("unread 16IRX8", &[("LAB_BIOS", "KWCN53WW")], || { refused(&all_three()); assert_eq!(EC.lock().unwrap().list_reads, 0); }),
    ]);
}

/// KWCN53WW: the kernel's PL1 30-135 W and PL2 55-190 W, and PL3 without a range, as in the archive of a KWCN47WW.
/// Its ACPI tables were not read: its own switches are shown, and nothing is written through them.
#[test]
fn a_bios_with_unread_tables_is_read_only_beside_the_kernel() {
    fn switch_on() -> Value { wmi::wmae_toggle_set("fnq_custom", true) }
    fn boot_on() -> Value { wmi::wmae_toggle_set("instant_boot_ac", true) }
    /// The method has no such id: not offered, and no request reaches it.
    fn on_this_laptop() {
        assert_eq!(switch_on()["ok"], false);
        assert!(wmi::wmae_toggles_get()["toggles"].get("fnq_custom").is_none());
        assert_eq!(sent(), []);
        assert_eq!(boot_on()["ok"], true);
        assert_eq!(sent(), [(BOOT, 1)]);
    }
    isolated("a_bios_with_unread_tables_is_read_only_beside_the_kernel", &[
        ("KWCN53WW", &[("LAB_BIOS", "KWCN53WW"), ("LAB_WMI_SUFFIX", "-8")], || {
            assert_eq!(wmi::wmae_toggles_get()["toggles"]["instant_boot_ac"], false, "still readable");
            for reply in [boot_on(), wmi::set_igpu_mode(1, true)] { assert!(reply["error"].as_str().unwrap().contains("read-only on BIOS KWCN53WW"), "{reply}"); }
            for values in [json!({"ctgp": 100}), json!({"boost_up": 15}), json!({"pl1_tau": 64})] { assert!(!apply(values.clone()), "{values}"); }

            assert!(!apply(json!({"spl": 80})), "no kernel attribute, no write");
            kernel_attribute("ppt_pl1_spl", 70, 30, 135);
            kernel_attribute("ppt_pl2_sppt", 119, 55, 190);
            kernel_attribute("ppt_pl3_fppt", 0, 0, 0);
            for values in [json!({"spl": 29}), json!({"spl": 136}), json!({"sppt": 54}), json!({"sppt": 191}), json!({"fppt": 200}), json!({"spl": 80, "sppt": 191})] {
                assert!(!apply(values.clone()), "{values}");
            }
            assert!(apply(json!({"spl": 135, "sppt": 190})) && apply(json!({"spl": 30, "sppt": 55})));
            // The kernel reports 0, as in the archive: no value to go back to, so no write.
            kernel_attribute("ppt_pl1_spl", 0, 30, 135);
            assert!(!apply(json!({"spl": 80})));
            assert_eq!(sent(), []);
        }),
        ("KWCN54WW", &[], on_this_laptop),
        ("KWCN47WW", &[("LAB_BIOS", "KWCN47WW"), ("LAB_WMI_SUFFIX", "-8")], on_this_laptop),
        ("other laptop", &[("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW")], || {
            assert_eq!(switch_on()["ok"], true, "other models keep their rules");
            assert_eq!(sent(), [(SWITCH, 1)]);
        }),
    ]);
}

/// The fan curve is open on every KWCN BIOS, in Custom only, with LenovoLegionToolkit's own calls (FanTable.GetBytes).
#[test]
fn the_fan_curve_is_written_as_llt_does() {
    const LEVELS: [u8; 10] = [1, 1, 2, 3, 4, 5, 6, 8, 9, 10];
    fn set(levels: &[u8]) -> Value { centurion_helpers::fan_table::handle("set", Some(&json!(levels))) }
    fn writes() -> Vec<String> { EC.lock().unwrap().fan_calls.drain(..).filter(|c| c.starts_with('6')).collect() }
    fn refused(reply: Value, why: &str) { assert!(reply["ok"] == false && reply["error"].as_str().unwrap().contains(why), "{reply}"); assert_eq!(writes(), [""; 0]); }
    isolated("the_fan_curve_is_written_as_llt_does", &[
        ("KWCN47WW", &[("LAB_BIOS", "KWCN47WW"), ("LAB_WMI_SUFFIX", "-8")], || {
            let reply = centurion_helpers::fan_table::handle("get", None);
            assert_eq!(reply["levels"], json!([1, 2, 3, 4, 5, 6, 7, 8, 8, 8]), "{reply}");
            assert_eq!(EC.lock().unwrap().fan_calls, ["5 b0101"]);
            assert_eq!(set(&LEVELS)["levels"], json!(LEVELS));
            let bytes = format!("01000a000000{}{}", LEVELS.map(|v| format!("{v:02x}00")).concat(), "00".repeat(38));
            assert_eq!(writes(), [format!("6 b{bytes}")], "FSTM 1, FSID 0, FSTL 10, ten u16, 64 bytes");

            for bad in [&[1, 1, 1, 1, 1, 1, 1, 1, 3, 5][..], &[0, 1, 2, 3, 4, 5, 6, 8, 9, 10], &[1, 2, 3, 4, 5, 6, 7, 8, 9, 11], &[2, 1, 2, 3, 4, 5, 6, 8, 9, 10], &[5; 9]] {
                assert_eq!(set(bad)["ok"], false, "{bad:?}");
                assert_eq!(writes(), [""; 0]);
            }
            // A table the EC does not take is reported, and the old one is sent again.
            ec(|e| e.stuck = true);
            assert!(set(&[1, 2, 3, 4, 5, 6, 7, 8, 9, 10])["error"].as_str().unwrap().contains("previous table restored"));
            assert_eq!(writes().len(), 2);
            // Never been in Custom: no table to go back to. The interface is there, so the editor may read again.
            ec(|e| { e.stuck = false; e.fans = [0; 10]; });
            assert_eq!(set(&LEVELS)["unsupported"], false);
            refused(set(&LEVELS), "still empty");
            ec(|e| e.fans = LEVELS);
            std::fs::write(PROFILE, "balanced").unwrap();
            refused(set(&LEVELS), "Custom profile first");
        }),
        ("unknown BIOS", &[("LAB_BIOS", "XXCN47WW")], || refused(set(&LEVELS), "read-only on BIOS XXCN47WW")),
        // Models that had the curve before keep their calls and rules.
        ("other laptop", &[("LAB_TYPE", "83F2"), ("LAB_NAME", "Legion Pro 5 16IRX9"), ("LAB_BIOS", "N0CN30WW")], || {
            std::fs::write(PROFILE, "balanced").unwrap();
            assert_eq!(set(&LEVELS)["ok"], true);
            let calls = std::mem::take(&mut EC.lock().unwrap().fan_calls);
            let bytes = format!("010000000000{}{}", LEVELS.map(|v| format!("{v:02x}00")).concat(), "00".repeat(6));
            assert_eq!(calls, ["5 0".into(), "5 0".into(), format!("6 b{bytes}"), "5 0".into()]);
        }),
    ]);
}

/// fwattr-helper refuses a batch that mixes firmware-method limits with kernel attributes, so a calibration scene sends two.
#[test]
fn a_calibration_scene_sends_firmware_method_limits_by_themselves() {
    isolated("a_calibration_scene_sends_firmware_method_limits_by_themselves", &[("scene", &[], || {
        kernel_attribute("gpu_temp", 87, 75, 87);
        kernel_attribute("ppt_pl1_spl", 0, 30, 135);
        calctx::apply_scene_power(&json!({"firmware": {"gpu_temp": 80, "ppt_pl1_spl": 80, "ppt_pl1_tau": 64}}));
        let journal: Value = serde_json::from_str(&std::fs::read_to_string(calctx::SCENE_JOURNAL).unwrap()).unwrap();
        assert_eq!(journal["firmware"], json!({"gpu_temp": 87, "ppt_pl1_spl": 70, "ppt_pl1_tau": 56}));
        let requests = std::fs::read_to_string(SENT).unwrap();
        let requests: Vec<_> = requests.lines().map(|l| l.split_once(' ').unwrap()).collect();
        assert_eq!(requests.len(), 2, "{requests:?}");
        assert!(requests[0].0 == "fwattr-helper" && !requests[0].1.contains("ppt_pl1"), "{requests:?}");
        assert_eq!((requests[1].0, serde_json::from_str::<Value>(requests[1].1).unwrap()),
            ("legion-gpu-helper", json!({"op": "apply", "values": {"pl1_tau": 64, "spl": 80}})));
    })]);
}
