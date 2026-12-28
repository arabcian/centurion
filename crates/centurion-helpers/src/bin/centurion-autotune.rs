//! centurion-autotune — profile this machine and derive an Optimizations preset.
//!
//!   centurion-autotune profile [--json]              hardware profile
//!   centurion-autotune <goal> [--json] [--save [NAME]] [--weights latency=1.2,footprint=0.8,...] [--profile P] [--no-explore] [--no-estimates] [--estimate-margin N] [--measured-margin N]
//!   centurion-autotune probe                         (root) measure the disk's sustained write rate
//!   centurion-autotune audit [--fix] [FILE...]       check presets/scenes for unsafe values
//!                                              (default: the user's scenes and tune presets)
//!   centurion-autotune report [SECONDS]              memory/THP/writeback diagnostics + counter
//!                                              deltas over SECONDS (default 10), for bug reports
//!
//! goal: powersave | gaming | throughput | desktop
//! weights: latency, throughput, power, footprint, stability, storage (0..3; stability >= 0.5), load, heat, budget (0..1)
//! --profile: the power profile the preset will run under (a scene's; default: the live one) - decisions
//!            are read in the calibration context measured under that profile.
//! --no-estimates: leave out the settings no benchmark sees, which are chosen on a researched estimate.
//! --no-explore: skip the alternatives (other trade-offs) and the weight sensitivity of the decisions.
//! --save writes ~/.config/centurion/tune-presets/<NAME>.json.
//! Nothing is applied here. Runs unprivileged (except probe).

use centurion_helpers::autotune::{self, AuditCtx, Goal, Profile};
use serde_json::{json, Map, Value};
use std::io::{self, Write};
use std::path::{Path, PathBuf};

fn usage() -> ! {
    eprintln!("usage: centurion-autotune profile [--json]\n       centurion-autotune <powersave|gaming|throughput|desktop> [--json] [--save [NAME]] [--weights k=v,..] [--profile P] [--no-explore] [--no-estimates] [--estimate-margin N] [--measured-margin N]\n       centurion-autotune probe\n       centurion-autotune audit [--fix] [FILE...]\n       centurion-autotune report [SECONDS]");
    std::process::exit(2);
}

/// Same rule as the GUI's validPresetName / centurion-gamemode's valid_name.
fn valid_name(n: &str) -> bool {
    let mut ch = n.chars();
    let first_ok = ch.next().is_some_and(char::is_alphanumeric);
    first_ok && n.len() <= 64 && !n.contains("..") && n.chars().all(|c| c.is_alphanumeric() || " _.-".contains(c))
}

fn config_dir() -> Option<PathBuf> {
    let base = std::env::var_os("XDG_CONFIG_HOME").map(PathBuf::from).filter(|p| p.is_absolute())
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".config")))?;
    Some(base.join("centurion"))
}

fn parse_weights(s: &str) -> Result<Value, String> {
    let mut m = Map::new();
    for kv in s.split(',') {
        let (k, v) = kv.split_once('=').ok_or_else(|| format!("invalid weight {kv:?}: expected key=value"))?;
        let key = k.trim();
        if !autotune::Weights::KEYS.contains(&key) {
            return Err(format!("unknown weight {key:?}; allowed: {}", autotune::Weights::KEYS.join(", ")));
        }
        let n = v.trim().parse::<f64>().map_err(|_| format!("invalid numeric weight for {key}"))?;
        if !n.is_finite() { return Err(format!("weight {key} must be finite")); }
        if m.insert(key.to_owned(), json!(n)).is_some() {
            return Err(format!("duplicate weight {key:?}"));
        }
    }
    if m.is_empty() { return Err("--weights requires at least one key=value".into()); }
    Ok(Value::Object(m))
}

fn main() {
    centurion_helpers::init();
    let args: Vec<String> = std::env::args().skip(1).collect();
    let Some(first) = args.first() else { usage() };
    match first.as_str() {
        "profile" => {
            let p = Profile::gather();
            if args.iter().any(|a| a == "--json") { println!("{}", serde_json::to_string_pretty(&p.to_json()).unwrap()); }
            else { println!("{}", p.summary()); }
        }
        "probe" => match centurion_helpers::iorate::probe("/var/tmp") {
            Ok(v) => println!("{} MiB/s sustained write on {} ({} MiB in {} s, direct I/O: {}) - saved for autotune",
                              v["bps"].as_u64().unwrap_or(0) >> 20, v["device"].as_str().unwrap_or("?"), v["bytes"].as_u64().unwrap_or(0) >> 20,
                              v["secs"], v["direct"]),
            Err(e) => { eprintln!("probe: {e}"); std::process::exit(1); }
        },
        "audit" => audit_cmd(&args[1..]),
        "report" => report(args.get(1).and_then(|s| s.parse().ok()).unwrap_or(10).clamp(1, 120)),
        _ => goal_cmd(&args),
    }
}

fn goal_cmd(args: &[String]) {
    let Some(goal) = Goal::parse(&args[0]) else { usage() };
    let json_out = args.iter().any(|a| a == "--json");
    let save = args.iter().position(|a| a == "--save").map(|i| {
        args.get(i + 1).filter(|n| !n.starts_with("--")).cloned().unwrap_or_else(|| goal.preset_name().to_owned())
    });
    let weights = if let Some(i) = args.iter().position(|a| a == "--weights") {
        let raw = args.get(i + 1).filter(|s| !s.starts_with("--"))
            .unwrap_or_else(|| { eprintln!("--weights requires key=value[,key=value]"); usage() });
        parse_weights(raw).unwrap_or_else(|e| { eprintln!("--weights: {e}"); usage() })
    } else { Value::Null };
    let mut opts = json!({"explore": !args.iter().any(|a| a == "--no-explore"), "progress": args.iter().any(|a| a == "--progress"),
                          "estimates": !args.iter().any(|a| a == "--no-estimates")});
    if let Some(i) = args.iter().position(|a| a == "--profile") {
        let p = args.get(i + 1).filter(|s| !s.starts_with("--"))
            .unwrap_or_else(|| { eprintln!("--profile requires a power profile name"); usage() });
        opts["profile"] = json!(p);
    }
    for (flag, key) in [("--estimate-margin", "estimate"), ("--measured-margin", "measured")] {
        if let Some(i) = args.iter().position(|a| a == flag) {
            let n = args.get(i + 1).and_then(|s| s.parse::<f64>().ok()).filter(|n| autotune::valid_margin(*n))
                .unwrap_or_else(|| { eprintln!("{flag} requires a finite number from 0.001 to 0.200"); usage() });
            opts["margins"][key] = json!(n);
        }
    }
    let out = autotune::autotune_req(goal, &weights, &opts);
    if out["ok"] == json!(false) {
        if json_out { println!("{out}"); } else { eprintln!("{}", out["error"]); }
        std::process::exit(1);
    }
    if json_out {
        println!("{}", serde_json::to_string_pretty(&out).unwrap());
    } else {
        let mut o = std::io::stdout().lock();
        let named = |relation: &str| out["workloads"].as_array().into_iter().flatten().filter(|w| w["relation"] == relation)
            .filter_map(|w| w["label"].as_str()).collect::<Vec<_>>().join(", ");
        let _ = writeln!(o, "Goal:     {}\nFor:      {} (on the side: {})\nMachine:  {}\nWeights:  {}\n", goal.label(), named("direct"), named("indirect"),
                         out["profile_summary"].as_str().unwrap_or(""), out["weights"]);
        if let Some(e) = out["evidence_summary"].as_str().filter(|e| !e.is_empty()) { let _ = writeln!(o, "Observed: {e}\n"); }
        let values = out["preset"]["values"].as_object().cloned().unwrap_or_default();
        let why = out["rationale"].as_object().cloned().unwrap_or_default();
        let w = values.keys().map(String::len).max().unwrap_or(10);
        for (k, v) in &values {
            let val = match v { Value::String(s) => s.clone(), x => x.to_string() };
            let _ = writeln!(o, "  {k:<w$}  {val:<20}  {}", why.get(k).and_then(Value::as_str).unwrap_or(""));
        }
        let run = &out["preset"]["run"];
        let _ = writeln!(o, "\n  launch: nice {} · affinity {}  {}", run["nice"], run["affinity"].as_str().unwrap_or("none"),
                         why.get("run").and_then(Value::as_str).unwrap_or(""));
        for n in out["notes"].as_array().into_iter().flatten() { let _ = writeln!(o, "  note: {}", n.as_str().unwrap_or("")); }
        for n in out["constraints"].as_array().into_iter().flatten() { let _ = writeln!(o, "  constraint: {}", n.as_str().unwrap_or("")); }
        if let Some(a) = out["application_advice"]["text"].as_str() { let _ = writeln!(o, "  advice: {a}"); }
        for c in out["diff_vs_last"].as_array().into_iter().flatten() {
            let _ = writeln!(o, "  changed since last run: {} {} -> {} ({})", c["key"].as_str().unwrap_or(""), c["from"], c["value"], c["why"].as_str().unwrap_or(""));
        }
        for i in out["live_issues"].as_array().into_iter().flatten() {
            let _ = writeln!(o, "  live value: {} - {}", i["key"].as_str().unwrap_or(""), i["message"].as_str().unwrap_or(""));
        }
        for (title, code) in [("not offered here", Value::Null), ("left out, nothing this goal is for notices it", json!("irrelevant")),
                              ("left out, too small for what the goal touches only on the side", json!("indirect_small")),
                              ("left to you, its use for this goal cannot be told", json!("uncertain"))] {
            let keys: Vec<&str> = out["skipped"].as_array().into_iter().flatten().filter(|s| s["code"] == code).filter_map(|s| s["key"].as_str()).collect();
            if !keys.is_empty() { let _ = writeln!(o, "\n  {title}: {}", keys.join(", ")); }
        }
        let pr = |v: &Value| -> String {
            v.as_object().map(|m| m.iter().map(|(k, x)| format!("{k} {:+.1} % ± {:.1}", x[0].as_f64().unwrap_or(0.0) * 100.0, x[1].as_f64().unwrap_or(0.0) * 100.0))
                .collect::<Vec<_>>().join(" · ")).unwrap_or_default()
        };
        if out["predicted"].is_object() { let _ = writeln!(o, "\n  predicted (calibrated part): {}", pr(&out["predicted"])); }
        for a in out["alternatives"].as_array().into_iter().flatten() {
            let ch: Vec<String> = a["changes"].as_array().into_iter().flatten()
                .map(|c| format!("{} {} -> {}", c["key"].as_str().unwrap_or(""), c["from"].as_str().unwrap_or("(leave)"), c["value"].as_str().unwrap_or("(leave)"))).collect();
            let _ = writeln!(o, "\n  alternative: {}\n    {}\n    predicted: {}", a["label"].as_str().unwrap_or(""), ch.join("\n    "), pr(&a["predicted"]));
        }
        if let Some(sn) = out["sensitivity"].as_array().filter(|a| !a.is_empty()) {
            let _ = writeln!(o, "\n  decisions that depend on a weight (each weight -30 % / +30 %):");
            for x in sn { let _ = writeln!(o, "    {} = {}: {}", x["key"].as_str().unwrap_or(""), x["value"].as_str().unwrap_or("(leave)"),
                                           x["flips"].as_array().into_iter().flatten().filter_map(Value::as_str).collect::<Vec<_>>().join("; ")); }
        }
    }
    if let Some(name) = save {
        if !valid_name(&name) { eprintln!("invalid preset name '{name}' (letters, digits, space, _ - .)"); std::process::exit(1); }
        let Some(dir) = config_dir().map(|d| d.join("tune-presets")) else { eprintln!("cannot find the config directory ($HOME unset)"); std::process::exit(1) };
        let mut preset = out["preset"].clone();
        preset["version"] = Value::from(1);
        let file = dir.join(format!("{name}.json"));
        if let Err(e) = write_atomic(&file, &serde_json::to_vec_pretty(&preset).unwrap()) {
            eprintln!("{}: {e}", file.display());
            std::process::exit(1);
        }
        eprintln!("saved {}", file.display());
    }
}

fn write_atomic(file: &Path, body: &[u8]) -> io::Result<()> {
    let dir = file.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new("."));
    std::fs::create_dir_all(dir)?;
    let name = file.file_name().ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "missing filename"))?;
    let nonce = std::fs::read_to_string("/proc/sys/kernel/random/uuid")?;
    let tmp = dir.join(format!(".centurion-{}.tmp", nonce.trim()));
    let mut out = std::fs::OpenOptions::new().write(true).create_new(true).open(&tmp)?;
    let result = out.write_all(body).and_then(|()| out.sync_all());
    drop(out);
    let result = result.and_then(|()| std::fs::rename(&tmp, dir.join(name)));
    if result.is_err() { let _ = std::fs::remove_file(&tmp); }
    result
}

fn audit_cmd(args: &[String]) {
    let fix = args.iter().any(|a| a == "--fix");
    let mut files: Vec<PathBuf> = args.iter().filter(|a| !a.starts_with("--")).map(PathBuf::from).collect();
    if files.is_empty() {
        if let Some(d) = config_dir() {
            for sub in ["scenes", "tune-presets"] {
                let mut v: Vec<PathBuf> = std::fs::read_dir(d.join(sub)).into_iter().flatten().flatten().map(|e| e.path())
                    .filter(|p| p.extension().is_some_and(|x| x == "json")).collect();
                v.sort();
                files.extend(v);
            }
        }
    }
    let ctx = AuditCtx::live();
    let profile = fix.then(Profile::gather);
    let (mut bad, mut rejected) = (0, 0);
    for f in &files {
        let Ok(text) = std::fs::read_to_string(f) else { eprintln!("{}: unreadable", f.display()); continue };
        let Ok(mut v) = serde_json::from_str::<Value>(&text) else { eprintln!("{}: not JSON", f.display()); continue };
        let issues = autotune::audit_tree(&v, &ctx);
        if issues.is_empty() { continue; }
        bad += 1;
        println!("{}", f.display());
        for (path, i) in &issues {
            rejected += i.reject as usize;
            println!("  {} {}{}: {}", if i.reject { "REJECT" } else { "warn  " }, i.key, if path.is_empty() { String::new() } else { format!(" ({path})") }, i.msg);
        }
        if let Some(p) = &profile {
            let log = autotune::repair_tree(&mut v, &ctx, p);
            let bak = f.with_extension("json.bak");
            match std::fs::copy(f, &bak).and_then(|_| write_atomic(f, &serde_json::to_vec_pretty(&v).unwrap())) {
                Ok(()) => { for l in log { println!("  fixed: {l}"); } println!("  backup: {}", bak.display()); }
                Err(e) => eprintln!("  not fixed: {e}"),
            }
        }
    }
    println!("{} file(s) checked, {bad} with issues, {rejected} value(s) the helper refuses{}", files.len(),
             if rejected > 0 && !fix { " - run with --fix, then re-save the scenes/presets in the GUI so the root store is rewritten" } else { "" });
    if rejected > 0 && !fix { std::process::exit(1); }
}

// ── report ─────────────────────────────────────────────────────────────────

fn rd(p: &str) -> String { std::fs::read_to_string(p).map(|s| s.trim().to_owned()).unwrap_or_else(|_| "-".into()) }

fn kv(text: &str, sep: char) -> Map<String, Value> {
    text.lines().filter_map(|l| {
        let (k, v) = l.split_once(sep)?;
        let n: u64 = v.split_whitespace().next()?.parse().ok()?;
        Some((k.trim().to_owned(), json!(n)))
    }).collect()
}

fn report(secs: u64) {
    let mem = kv(&rd("/proc/meminfo"), ':');
    let g = |k: &str| mem.get(k).and_then(Value::as_u64).unwrap_or(0);
    let mib = |kb: u64| format!("{:>8} MiB", kb >> 10);
    println!("== memory (/proc/meminfo)");
    let used = g("MemTotal").saturating_sub(g("MemAvailable"));
    println!("  total {}  available {}  used (total-available) {}", mib(g("MemTotal")), mib(g("MemAvailable")), mib(used));
    for k in ["MemFree", "Cached", "Buffers", "AnonPages", "AnonHugePages", "ShmemHugePages", "Shmem", "SReclaimable", "SUnreclaim",
              "KernelStack", "PageTables", "Zswap", "Zswapped", "SwapTotal", "SwapFree", "Committed_AS"] {
        if mem.contains_key(k) { println!("  {k:<16} {}", mib(g(k))); }
    }
    // Watermarks: kswapd keeps free what the high marks add up to; MemAvailable excludes the reserve.
    let (mut high, mut low, mut min) = (0u64, 0u64, 0u64);
    let mut in_zone = false;
    for l in rd("/proc/zoneinfo").lines() {
        let t = l.trim();
        if t.starts_with("pages free") { in_zone = true; continue; }
        if in_zone {
            let mut w = t.split_whitespace();
            match (w.next(), w.next().and_then(|n| n.parse::<u64>().ok())) {
                (Some("min"), Some(n)) => min += n,
                (Some("low"), Some(n)) => low += n,
                (Some("high"), Some(n)) => { high += n; in_zone = false; }
                _ => {}
            }
        }
    }
    let page_kb = 4;
    println!("  watermarks (sum of zones): min {} low {} high {}", mib(min * page_kb), mib(low * page_kb), mib(high * page_kb));
    println!("\n== reclaim / THP / writeback settings");
    for (k, p) in [("min_free_kbytes", "/proc/sys/vm/min_free_kbytes"), ("watermark_scale_factor", "/proc/sys/vm/watermark_scale_factor"),
                   ("watermark_boost_factor", "/proc/sys/vm/watermark_boost_factor"), ("compaction_proactiveness", "/proc/sys/vm/compaction_proactiveness"),
                   ("swappiness", "/proc/sys/vm/swappiness"), ("vfs_cache_pressure", "/proc/sys/vm/vfs_cache_pressure"),
                   ("dirty_bytes", "/proc/sys/vm/dirty_bytes"), ("dirty_background_bytes", "/proc/sys/vm/dirty_background_bytes"),
                   ("dirty_ratio", "/proc/sys/vm/dirty_ratio"), ("dirty_background_ratio", "/proc/sys/vm/dirty_background_ratio"),
                   ("dirty_writeback_centisecs", "/proc/sys/vm/dirty_writeback_centisecs"),
                   ("thp enabled", "/sys/kernel/mm/transparent_hugepage/enabled"), ("thp defrag", "/sys/kernel/mm/transparent_hugepage/defrag"),
                   ("khugepaged max_ptes_none", "/sys/kernel/mm/transparent_hugepage/khugepaged/max_ptes_none"),
                   ("khugepaged pages_to_scan", "/sys/kernel/mm/transparent_hugepage/khugepaged/pages_to_scan"),
                   ("khugepaged scan_sleep_ms", "/sys/kernel/mm/transparent_hugepage/khugepaged/scan_sleep_millisecs"),
                   ("khugepaged pages_collapsed", "/sys/kernel/mm/transparent_hugepage/khugepaged/pages_collapsed"),
                   ("lru_gen min_ttl_ms", "/sys/kernel/mm/lru_gen/min_ttl_ms")] {
        println!("  {k:<28} {}", rd(p));
    }
    let mut mthp: Vec<String> = std::fs::read_dir("/sys/kernel/mm/transparent_hugepage").into_iter().flatten().flatten()
        .filter_map(|e| { let n = e.file_name().to_string_lossy().into_owned(); n.starts_with("hugepages-").then(|| {
            let st = rd(&format!("{}/enabled", e.path().display()));
            let sel = st.split_whitespace().find(|w| w.starts_with('[')).unwrap_or("-").trim_matches(|c| c == '[' || c == ']').to_owned();
            format!("{}={sel}", n.trim_start_matches("hugepages-"))
        }) }).collect();
    mthp.sort_by_key(|s| s.chars().take_while(char::is_ascii_digit).collect::<String>().parse::<u64>().unwrap_or(0));
    println!("  mTHP                         {}", mthp.join(" "));
    for z in std::fs::read_dir("/sys/block").into_iter().flatten().flatten().filter(|e| e.file_name().to_string_lossy().starts_with("zram")) {
        println!("  {} mm_stat                  {}", z.file_name().to_string_lossy(), rd(&format!("{}/mm_stat", z.path().display())));
    }
    println!("  write rate                   {}", centurion_helpers::iorate::gather().summary());
    println!("  cmdline                      {}", rd("/proc/cmdline"));
    for f in ["memory", "io", "cpu"] { println!("  psi {f:<7} {}", rd(&format!("/proc/pressure/{f}")).replace('\n', " | ")); }
    const KEYS: &[&str] = &["allocstall_normal", "allocstall_movable", "pgscan_direct", "pgscan_kswapd", "pgsteal_direct", "pgsteal_kswapd",
        "compact_stall", "compact_fail", "kswapd_low_wmark_hit_quickly", "workingset_refault_file", "workingset_refault_anon",
        "thp_fault_alloc", "thp_fault_fallback", "thp_collapse_alloc", "thp_split_page", "thp_deferred_split_page",
        "pswpin", "pswpout", "nr_dirty", "nr_writeback", "nr_dirtied", "nr_written", "oom_kill"];
    let a = kv(&rd("/proc/vmstat"), ' ');
    eprintln!("sampling counters for {secs} s ...");
    std::thread::sleep(std::time::Duration::from_secs(secs));
    let b = kv(&rd("/proc/vmstat"), ' ');
    println!("\n== /proc/vmstat: since boot / delta over {secs} s");
    for k in KEYS {
        let (x, y) = (a.get(*k).and_then(Value::as_u64), b.get(*k).and_then(Value::as_u64));
        if let (Some(x), Some(y)) = (x, y) { println!("  {k:<30} {y:>14} {:>+12}", y as i64 - x as i64); }
    }
    let ctx = AuditCtx::live();
    let p = Profile::gather();
    let live: Map<String, Value> = p.current.iter().map(|(k, v)| (k.clone(), v.parse::<i64>().map(Value::from).unwrap_or_else(|_| json!(v)))).collect();
    let issues = autotune::audit(&live, &ctx);
    if !issues.is_empty() {
        println!("\n== live values outside the safe envelope");
        for i in issues { println!("  {} {}: {}", if i.reject { "REJECT" } else { "warn  " }, i.key, i.msg); }
    }
}

#[cfg(test)]
mod cli_tests {
    use super::*;

    #[test]
    fn preset_save_ignores_stale_temp_links() {
        let nonce = std::fs::read_to_string("/proc/sys/kernel/random/uuid").unwrap();
        let dir = std::env::temp_dir().join(format!("centurion-autotune-{}", nonce.trim()));
        std::fs::create_dir(&dir).unwrap();
        let file = dir.join("preset.json");
        let other = dir.join("other.json");
        std::fs::write(&other, b"untouched").unwrap();
        let stale = dir.join(format!(".preset.json.tmp{}", std::process::id()));
        std::os::unix::fs::symlink(&other, &stale).unwrap();
        let result = write_atomic(&file, b"new preset");
        let saved = std::fs::read(&file);
        let untouched = std::fs::read(&other);
        std::fs::remove_dir_all(dir).unwrap();
        result.unwrap();
        assert_eq!(saved.unwrap(), b"new preset");
        assert_eq!(untouched.unwrap(), b"untouched");
    }

    #[test]
    fn rejects_invalid_or_ambiguous_weight_input() {
        for s in ["", "latency", "latency=NaN", "power=inf", "latency=abc", "bogus=0.5",
                  "latency=1,latency=2", "latency=1,"] {
            assert!(parse_weights(s).is_err(), "should reject {s:?}");
        }
    }
    #[test]
    fn parses_valid_weights_without_silent_drop() {
        let w = parse_weights("latency=1.2, throughput=0.8,load=0.6").unwrap();
        assert_eq!(w["latency"], json!(1.2));
        assert_eq!(w["throughput"], json!(0.8));
        assert_eq!(w["load"], json!(0.6));
        assert_eq!(w.as_object().unwrap().len(), 3);
    }
}
