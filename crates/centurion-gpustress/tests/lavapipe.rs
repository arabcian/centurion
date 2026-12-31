// Runs the real binary against Mesa's lavapipe (a CPU Vulkan device, listed with "type":"cpu"); every
// test is skipped with a message when no such device exists. `cargo test` runs the pass tests,
// `cargo test --features fault-inject` the fault-injection ones (the pass tests would see the fault).
use serde_json::Value;
use std::io::{BufRead, BufReader};
use std::process::{Command, Stdio};
use std::sync::{Mutex, MutexGuard};

const BIN: &str = env!("CARGO_BIN_EXE_centurion-gpustress");

/// The one CPU "GPU", for one test at a time. Run side by side the tools starve each other of cores: on a 4-core CI
/// runner a first submission then overran the 10 s fence timeout ("device_lost"), or was called too slow.
static GPU: Mutex<()> = Mutex::new(());

/// Its PCI id, holding the device until it is dropped.
struct Device(String, #[allow(dead_code)] MutexGuard<'static, ()>);

impl std::ops::Deref for Device {
    type Target = str;
    fn deref(&self) -> &str { &self.0 }
}

fn cpu_device() -> Option<Device> {
    let guard = GPU.lock().unwrap_or_else(|poisoned| poisoned.into_inner());  // a failed test does not fail the rest
    let out = Command::new(BIN).arg("list").output().unwrap();
    let list: Vec<Value> = serde_json::from_slice(&out.stdout).expect("`list` prints a JSON array");
    let pci = list.iter().find(|d| d["type"] == "cpu").map(|d| d["pci"].as_str().unwrap().to_string());
    // CI installs lavapipe and sets this: there, a skipped test would be a silent pass.
    assert!(pci.is_some() || std::env::var_os("CENTURION_REQUIRE_LAVAPIPE").is_none(), "no CPU Vulkan device");
    if pci.is_none() { eprintln!("skipped: no CPU Vulkan device (install Mesa lavapipe): {}", String::from_utf8_lossy(&out.stderr).trim()); }
    pci.map(|pci| Device(pci, guard))
}

/// stdout lines (parsed), exit code, stderr. This "GPU" is the processor: a pass can take longer than the test's seconds on
/// a slow one, or on one that a package build keeps busy. That is no answer about the tool, so it gets more time then.
fn run(args: &[&str]) -> (Vec<Value>, i32, String) {
    let late = |lines: &[Value]| lines.last().is_some_and(|l| matches!(l["reason"].as_str(), Some("too_slow" | "timeout"))
        || l["msg"].as_str().is_some_and(|m| m.starts_with("time expired before")));
    let mut args: Vec<String> = args.iter().map(|a| a.to_string()).collect();
    let mut out = run_once(&args);
    for _ in 0..2 {
        if !late(&out.0) { break; }
        if let Some(i) = args.iter().position(|a| a == "--seconds") { args[i + 1] = (args[i + 1].parse::<u64>().unwrap() * 3).to_string(); }
        out = run_once(&args);
    }
    out
}

fn run_once(args: &[String]) -> (Vec<Value>, i32, String) {
    let out = Command::new(BIN).args(args).output().unwrap();
    let lines = String::from_utf8(out.stdout).unwrap().lines().map(|l| serde_json::from_str(l).expect("one JSON object per line")).collect();
    (lines, out.status.code().unwrap(), String::from_utf8(out.stderr).unwrap())
}

fn end(lines: &[Value]) -> &Value {
    let last = lines.last().unwrap();
    assert_eq!(last["ev"], "end", "the last line is the end line");
    last
}

#[cfg(not(feature = "fault-inject"))]
#[test]
fn invert_and_combined_profiles_require_checked_parts() {
    let Some(dev)=cpu_device() else { return };
    for profile in ["invert","combo-power","combo-droop"] {
        let (lines,code,_)=run(&["vram","--device",&dev,"--percent","10","--seconds","15","--vram-profile",profile]);
        let e=end(&lines);
        assert_eq!(e["vram_profile"],profile);
        assert_eq!((e["status"].as_str(),code),(Some("pass"),0),"{profile}: {lines:?}");
        assert_eq!(e["errors"],0);
        assert!(e["passes"].as_u64().unwrap()>=if profile=="invert" {2} else {1});
        assert_eq!(e["coverage_complete"],true);
        if profile.starts_with("combo-") {
            let name=e["experiment"]["profile"].as_str().unwrap();
            assert!(e["loads"][name]["passes"].as_u64().unwrap()>0);
            assert!(e["loads"][name]["fma_operations"].as_u64().unwrap()>0);
            assert_eq!(e["coverage_complete"],true);
        }
    }
}

#[cfg(feature = "fault-inject")]
#[test]
fn invert_fault_is_reported_before_repair() {
    let Some(dev)=cpu_device() else { return };
    let (lines,code,_)=run(&["vram","--device",&dev,"--percent","10","--seconds","15","--vram-profile","invert"]);
    let e=end(&lines);
    assert_eq!((e["status"].as_str(),code),(Some("fail"),1));
    assert_eq!(e["error_stats"]["invert"]["wrong_words"],1);
    assert_eq!(e["error_stats"]["invert"]["single_bit_words"],1);
}

#[cfg(not(feature = "fault-inject"))]
#[test]
fn vram_passes() {
    let Some(dev) = cpu_device() else { return };
    let (lines, code, _) = run(&["vram", "--device", &dev, "--percent", "10", "--seconds", "10"]);
    assert_eq!(lines[0]["ev"], "start");
    assert!(lines.iter().all(|l| l["ev"] != "error"));
    assert_eq!((end(&lines)["status"].as_str(), code), (Some("pass"), 0));
    assert!(end(&lines)["passes"].as_u64().unwrap() > 0);
    assert_eq!(end(&lines)["errors"], 0);
    assert_measured(end(&lines));
    let t = &end(&lines)["traffic"];
    assert_eq!(t["schema"], 1);
    assert!(t["written_bytes"].as_u64().unwrap() > 0 && t["read_bytes"].as_u64().unwrap() > 0);
    assert!(t["gbps"].as_f64().unwrap() > 0.0);
    assert_eq!(t["gbps"], end(&lines)["gbps"]);
}

#[cfg(feature = "fault-inject")]
#[test]
fn vram_fault_is_found_once() {
    let Some(dev) = cpu_device() else { return };
    // Pass 3 is the first with a fault; a pass takes about a second on lavapipe, so leave room.
    let (lines, code, stderr) = run(&["vram", "--device", &dev, "--percent", "10", "--seconds", "12"]);
    let errors: Vec<&Value> = lines.iter().filter(|l| l["ev"] == "error").collect();
    assert_eq!(errors.len(), 1, "{lines:?}");
    // The binary names the word it corrupted and what it should hold; the shader must agree.
    let injected = stderr.lines().find_map(|l| l.strip_prefix("fault-inject: word ")).expect("fault-inject line on stderr");
    let (word, expected) = injected.split_once(" expected ").unwrap();
    let flipped = u32::from_str_radix(expected.trim_start_matches("0x"), 16).unwrap() ^ 1;
    assert_eq!(errors[0]["word"].as_u64().unwrap().to_string(), word);
    assert_eq!(errors[0]["expected"], expected);
    assert_eq!(errors[0]["actual"].as_str().unwrap(), format!("0x{flipped:08x}"));
    assert_eq!((errors[0]["pass"].as_u64(), errors[0]["pattern"].as_str()), (Some(3), Some("walk0")));
    assert_eq!((end(&lines)["status"].as_str(), code, end(&lines)["errors"].as_u64()), (Some("fail"), 1, Some(1)));
    let stats = &end(&lines)["error_stats"]["walk0"];
    assert_eq!(stats["wrong_words"], 1);
    assert_eq!(stats["single_bit_words"], 1);
    let bits = stats["bit_counts"].as_array().unwrap();
    assert_eq!(bits.len(), 32);
    assert_eq!(bits[0], 1);
    assert!(bits[1..].iter().all(|b| *b == 0));
    let index: u64 = word.parse().unwrap();
    assert_eq!(stats["word_bounds"], serde_json::json!([index,index]));
    assert_eq!(stats["bounds_exact"], true);

}

#[cfg(not(feature = "fault-inject"))]
#[test]
fn core_passes() {
    let Some(dev) = cpu_device() else { return };
    let (lines, code, _) = run(&["core", "--device", &dev, "--seconds", "3", "--load", "classic"]);
    assert_eq!(lines[0]["ev"], "start");
    assert!(lines.iter().all(|l| l["ev"] != "error"));
    assert_eq!((end(&lines)["status"].as_str(), code, end(&lines)["errors"].as_u64()), (Some("pass"), 0, Some(0)));
    assert!(end(&lines)["passes"].as_u64().unwrap() > 0, "the seconds count after start-up, so some runs are compared");
}

#[cfg(feature = "fault-inject")]
#[test]
fn core_perturbation_is_detected() {
    let Some(dev) = cpu_device() else { return };
    // The third run has one invocation's input disturbed; the runs are ~100 ms each.
    let (lines, code, stderr) = run(&["core", "--device", &dev, "--seconds", "5", "--load", "classic"]);
    let errors: Vec<&Value> = lines.iter().filter(|l| l["ev"] == "error").collect();
    assert!(!errors.is_empty(), "{lines:?}");
    // The disturbed invocation has independent lanes: only its first word differs from the reference.
    let word = stderr.lines().find_map(|l| l.strip_prefix("fault-inject: word ")).expect("fault-inject line on stderr");
    assert_eq!(errors.len(), 1, "{lines:?}");
    assert_eq!(errors[0]["word"].as_u64().unwrap().to_string(), word);
    assert_ne!(errors[0]["expected"], errors[0]["actual"]);
    assert_eq!((errors[0]["pass"].as_u64(), errors[0]["pattern"].as_str()), (Some(3), Some("core")));
    assert_eq!((end(&lines)["status"].as_str(), code, end(&lines)["errors"].as_u64()), (Some("fail"), 1, Some(1)));
}

/// The loads with known results need no reference pair, and their data changes every pass.
#[cfg(not(feature = "fault-inject"))]
fn known_load_passes(load: &str) -> Option<Value> {
    let dev = cpu_device()?;
    let (lines, code, _) = run(&["core", "--device", &dev, "--seconds", "3", "--load", load]);
    assert_eq!((lines[0]["ev"].as_str(), lines[0]["mode"].as_str(), lines[0]["load"].as_str()), (Some("start"), Some("core"), Some(load)));
    assert_eq!(lines[0]["suite"], 1, "one load is not the whole suite");
    assert!(lines.iter().all(|l| l["ev"] != "error"), "{lines:?}");
    let end = end(&lines).clone();
    assert_eq!((end["status"].as_str(), code), (Some("pass"), 0), "{lines:?}");
    assert!(end["passes"].as_u64().unwrap() > 0);
    assert_eq!(end["loads"][load]["passes"], end["passes"]);
    Some(end)
}

#[cfg(not(feature = "fault-inject"))]
#[test]
fn exact_passes() { if let Some(end) = known_load_passes("exact") { assert_measured(&end); } }

#[cfg(not(feature = "fault-inject"))]
#[test]
fn droop_passes() { if let Some(end) = known_load_passes("droop") { assert_measured(&end); } }

/// It leaves the GPU idle on purpose, so its occupancy would only look like a fault of the test.
#[cfg(not(feature = "fault-inject"))]
#[test]
fn step_passes() { if let Some(end) = known_load_passes("step") { assert!(end.get("gpu_busy_pct").is_none()); } }

/// Without `--load`: every load gets its turn, even in a test of a few seconds, and the parts add up.
#[cfg(not(feature = "fault-inject"))]
#[test]
fn the_mix_runs_every_load() {
    let Some(dev) = cpu_device() else { return };
    let (lines, code, stderr) = run(&["core", "--device", &dev, "--seconds", "10"]);
    assert_eq!((lines[0]["load"].as_str(), lines[0]["suite"].as_u64()), (Some("mix"), Some(3)), "{stderr}");
    let end = end(&lines);
    assert_eq!((end["status"].as_str(), code, end["errors"].as_u64()), (Some("pass"), 0, Some(0)), "{lines:?}");
    assert!(end["submit_max_in"]["load"].is_string() && lines[0]["droop_table_mib"].as_u64().unwrap() >= 16);
    let passes = ["classic", "exact", "droop", "step"].map(|l| end["loads"][l]["passes"].as_u64().unwrap());
    assert!(passes.iter().all(|p| *p > 0), "{end}");
    assert_eq!(passes.iter().sum::<u64>(), end["passes"].as_u64().unwrap());
}

/// However short the test: a pass has every load in it.
#[cfg(not(feature = "fault-inject"))]
#[test]
fn a_mix_of_one_second_runs_every_load() {
    let Some(dev) = cpu_device() else { return };
    let (lines, code, _) = run(&["core", "--device", &dev, "--seconds", "1"]);
    let end = end(&lines);
    assert_eq!((end["status"].as_str(), code), (Some("pass"), 0), "{lines:?}");
    for load in ["classic", "exact", "droop", "step"] { assert!(end["loads"][load]["passes"].as_u64().unwrap() > 0, "{end}"); }
}

/// Pass 3 disturbs the f32 chain of one word: the shader's own comparison must find it. Pass 5 disturbs both
/// chains of a sampled word alike, which the shader cannot see: the CPU's copy must.
#[cfg(feature = "fault-inject")]
fn faults_are_found_by_the_shader_and_by_the_cpu(load: &str, name: &str) {
    let Some(dev) = cpu_device() else { return };
    let (lines, code, stderr) = run(&["core", "--device", &dev, "--seconds", "8", "--load", load]);
    let named = |prefix: &str| stderr.lines().find_map(|l| l.strip_prefix(prefix)).expect("fault-inject line on stderr").to_string();
    let errors: Vec<_> = lines.iter().filter(|l| l["ev"] == "error").map(|e| {
        assert_ne!(e["expected"], e["actual"]);
        (e["pass"].as_u64().unwrap(), e["pattern"].as_str().unwrap().to_string(), e["word"].as_u64().unwrap().to_string())
    }).collect();
    assert_eq!(errors, [(3, name.to_string(), named("fault-inject: word ")), (5, format!("{name}_cpu"), named("fault-inject: sampled word "))], "{lines:?}");
    assert_eq!((end(&lines)["status"].as_str(), code, end(&lines)["errors"].as_u64()), (Some("fail"), 1, Some(2)));
    let stats = &end(&lines)["error_stats"];
    for key in [name.to_string(),format!("{name}_cpu")] {
        assert_eq!(stats[&key]["wrong_words"],1);
        assert_eq!(stats[&key]["bit_counts"].as_array().unwrap().len(),32);
    }

}

#[cfg(feature = "fault-inject")]
#[test]
fn exact_faults_are_found() { faults_are_found_by_the_shader_and_by_the_cpu("exact", "exact"); }

#[cfg(feature = "fault-inject")]
#[test]
fn droop_faults_are_found() { faults_are_found_by_the_shader_and_by_the_cpu("droop", "droop"); }

#[cfg(feature = "fault-inject")]
#[test]
fn step_faults_are_found() { faults_are_found_by_the_shader_and_by_the_cpu("step", "step"); }

/// In the mix each load's own third and fifth pass are disturbed, and the errors count for that load.
#[cfg(feature = "fault-inject")]
#[test]
fn mix_faults_are_found() {
    let Some(dev) = cpu_device() else { return };
    let (lines, code, _) = run(&["core", "--device", &dev, "--seconds", "20"]);
    let end = end(&lines);
    assert_eq!((end["status"].as_str(), code, end["errors"].as_u64()), (Some("fail"), 1, Some(7)), "{lines:?}");
    assert_eq!(["classic", "droop", "exact", "step"].map(|l| end["loads"][l]["errors"].as_u64().unwrap()), [1, 2, 2, 2]);
    for pattern in ["core", "droop", "droop_cpu", "exact", "exact_cpu", "step", "step_cpu"] {
        assert_eq!(lines.iter().filter(|l| l["pattern"] == pattern).count(), 1, "{pattern}: {lines:?}");
    }
    assert!(end["loads"]["step"]["first_error_t"].as_f64().unwrap() > end["loads"]["classic"]["first_error_t"].as_f64().unwrap());
}

const EXPERIMENTS: [&str; 8] = ["power-1", "power-2", "power-4", "power-mem64", "power-mem256", "droop-fma-control", "droop-fma-barrier", "droop-fma"];

#[cfg(not(feature = "fault-inject"))]
#[test]
fn experiments_pass_and_say_what_they_ran() {
    let Some(dev) = cpu_device() else { return };
    for load in EXPERIMENTS {
        let (lines, code, _) = run(&["core", "--device", &dev, "--seconds", "1", "--load", load]);
        let end = end(&lines);
        assert_eq!((end["status"].as_str(), code, lines[0]["suite"].as_u64()), (Some("pass"), 0, Some(1)), "{load}: {lines:?}");
        assert_eq!(end["experiment"]["profile"], load);
        assert!(end["loads"][load]["fma_operations"].as_u64().unwrap() > 0 && end["coverage_complete"] == true);
    }
}

/// A size the user fixes above the 100 ms the calibration aims at still runs when it stays under the limit.
#[cfg(not(feature = "fault-inject"))]
#[test]
fn fixed_rounds_run_as_asked() {
    let Some(dev) = cpu_device() else { return };
    let base = ["core", "--device", &dev, "--seconds", "1", "--load", "power-1"];
    let (lines, ..) = run(&base);
    let rounds = end(&lines)["experiment"]["rounds"].as_u64().unwrap();
    let asked = (rounds * 5 / 4).to_string();
    let (lines, code, _) = run(&[&base[..], &["--rounds", &asked]].concat());
    assert_eq!((code, end(&lines)["experiment"]["rounds"].as_u64().unwrap().to_string()), (0, asked), "{lines:?}");
}

/// The third pass writes one wrong word; droop-fma also gets a wrong read in the first, middle and last cycle.
#[cfg(feature = "fault-inject")]
#[test]
fn experiment_faults_are_found() {
    let Some(dev) = cpu_device() else { return };
    for load in EXPERIMENTS {
        let (lines, code, _) = run(&["core", "--device", &dev, "--seconds", "3", "--load", load]);
        assert_eq!((end(&lines)["status"].as_str(), code), (Some("fail"), 1), "{load}: {lines:?}");
        let passes: std::collections::BTreeSet<u64> = lines.iter().filter(|l| l["ev"] == "error").map(|e| e["pass"].as_u64().unwrap()).collect();
        let want: &[u64] = if load == "droop-fma" { &[3, 4, 5, 6] } else { &[3] };
        assert_eq!(passes.into_iter().collect::<Vec<_>>(), want, "{load}");
    }
}

/// `gpu_busy_pct` and `submit_ms_max` come from GPU timestamps, which lavapipe has. Their values say nothing
/// about a real GPU here, so only their range is checked.
#[cfg(not(feature = "fault-inject"))]
fn assert_measured(end: &Value) {
    let busy = end["gpu_busy_pct"].as_f64().expect("occupancy");
    assert!(busy > 0.0 && busy <= 100.0, "{busy}");
    assert!(end["submit_ms_max"].as_f64().expect("longest submission") > 0.0);
    assert_eq!(end["timing"], "gpu");
    assert!(end["timing_invalid"].is_u64());
}

#[test]
fn sigterm_stops_at_a_boundary() {
    let Some(dev) = cpu_device() else { return };
    let mut child = Command::new(BIN).args(["vram", "--device", &dev, "--percent", "10", "--seconds", "60"])
        .stdout(Stdio::piped()).stderr(Stdio::null()).spawn().unwrap();
    let mut lines = BufReader::new(child.stdout.take().unwrap()).lines();
    let start: Value = serde_json::from_str(&lines.next().unwrap().unwrap()).unwrap();
    assert_eq!(start["ev"], "start");  // the handler is installed before `start` is printed
    // SAFETY: plain kill(2) of our own child.
    unsafe { libc::kill(child.id() as i32, libc::SIGTERM) };
    let rest: Vec<Value> = lines.map(|l| serde_json::from_str(&l.unwrap()).unwrap()).collect();
    assert_eq!(end(&rest)["status"], "stopped");
    assert_eq!(child.wait().unwrap().code(), Some(4));
}

#[test]
fn bad_arguments_and_unknown_device_are_init_failed() {
    for args in [&["vram", "--device", "x", "--percent", "5", "--seconds", "3"][..], &["core"], &["core", "--device", "x", "--seconds", "3", "--load", "power"],
        &["vram", "--device", "x", "--percent", "10", "--seconds", "3", "--load", "exact"], &["core", "--device", "9999:99:99.9", "--seconds", "3"],
        &["vram", "--device", "9999:99:99.9", "--percent", "10", "--seconds", "3"]] {
        let (lines, code, _) = run(args);
        assert_eq!((end(&lines)["status"].as_str(), code), (Some("init_failed"), 3), "{args:?}");
    }
}


#[cfg(not(feature="fault-inject"))]
#[test]
fn new_coverage_profiles_pass() {
    let Some(dev)=cpu_device() else{return};
    for profile in ["cache","branch"] {
        let (lines,code,_)=run(&["core","--device",&dev,"--seconds","5","--load",profile]);
        assert_eq!((end(&lines)["status"].as_str(),code),(Some("pass"),0),"{profile}: {lines:?}");
        assert_eq!(end(&lines)["coverage_complete"],true);
    }
    // 10 % of this "GPU" is 10 % of the RAM: a slow machine needs longer than 10 s to cover it once.
    let scattered=|seconds:&str| run(&["vram","--device",&dev,"--percent","10","--seconds",seconds,"--vram-profile","scattered"]);
    let (mut lines,mut code,_)=scattered("10");
    if end(&lines)["msg"].as_str().is_some_and(|m| m.starts_with("time expired")) { (lines,code,_)=scattered("120"); }
    assert_eq!((end(&lines)["status"].as_str(),code),(Some("pass"),0),"{lines:?}");
}
#[cfg(feature="fault-inject")]
#[test]
fn new_coverage_profiles_detect_faults() {
    let Some(dev)=cpu_device() else{return};
    for profile in ["cache","branch"] {
        let (lines,code,_)=run(&["core","--device",&dev,"--seconds","10","--load",profile]);
        assert_eq!((end(&lines)["status"].as_str(),code),(Some("fail"),1),"{profile}: {lines:?}");
        assert!(end(&lines)["errors"].as_u64().unwrap()>0);
    }
    let (lines,code,_)=run(&["vram","--device",&dev,"--percent","10","--seconds","15","--vram-profile","scattered"]);
    assert_eq!((end(&lines)["status"].as_str(),code),(Some("fail"),1));
    assert_eq!(end(&lines)["error_stats"]["scattered"]["wrong_words"],1);
}

#[cfg(not(feature = "fault-inject"))]
#[test]
fn wait_answers_every_line_and_ends_with_stdin() {
    use std::io::Write;
    let Some(dev) = cpu_device() else { return };
    let mut c = Command::new(BIN).args(["wait", "--device", &dev]).stdin(Stdio::piped()).stdout(Stdio::piped()).spawn().unwrap();
    let mut out = BufReader::new(c.stdout.take().unwrap()).lines().map(|l| serde_json::from_str::<Value>(&l.unwrap()).unwrap());
    let mut input = c.stdin.take().unwrap();
    assert_eq!(out.next().unwrap()["ev"], "ready");
    for _ in 0..2 {
        writeln!(input).unwrap();
        let v = out.next().unwrap();
        assert_eq!(v["ev"], "wait", "{v}");
        assert!(v["us"].as_f64().unwrap() >= 0.0 && v["waits"].as_u64().unwrap() >= 48, "{v}");
    }
    drop(input);
    assert!(out.next().is_none());
    assert_eq!(c.wait().unwrap().code(), Some(0));
}
