//! CPU topology: cpufreq policies, CCDs, P and E cores, and the CPUs that are off (shared with centurion-gamemode).

use super::*;

/// Active policies only: a policy whose CPUs are all offline (parked CCD)
/// keeps its files, but every read and write on them returns EBUSY.
///
/// Cached like [`ccx_groups`] (same TTL, dropped by the same hot-plug writes): one
/// `describe` asks a dozen times, each a directory walk plus one read per policy.
pub fn policies() -> Vec<PathBuf> {
    if let Some(v) = POLICIES.with(|t| t.borrow().as_ref().filter(|(at, _)| at.elapsed() < TOPO_TTL).map(|(_, v)| v.clone())) {
        return v;
    }
    let v: Vec<PathBuf> = numbered(&Path::new(CPU_DIR).join("cpufreq"), "policy").into_iter().map(|x| x.1)
        .filter(|p| read(&p.join("affected_cpus")).is_some_and(|s| !s.trim().is_empty()))
        .collect();
    POLICIES.with(|t| *t.borrow_mut() = Some((std::time::Instant::now(), v.clone())));
    v
}

pub fn cpus() -> Vec<(u32, PathBuf)> { numbered(Path::new(CPU_DIR), "cpu") }

/// cpufreq policies whose CPUs all belong to L3 domain `ccd` (none on single-CCD parts).
pub(super) fn ccd_policies(ccd: usize) -> Vec<PathBuf> {
    let groups = ccx_groups();
    if groups.len() < 2 { return vec![]; }
    let Some(g) = groups.get(ccd) else { return vec![] };
    policies_within(&g.cpus)
}

/// cpufreq policies whose CPUs all belong to `set`.
pub(super) fn policies_within(set: &[usize]) -> Vec<PathBuf> {
    if set.is_empty() { return vec![]; }
    policy_cpus().into_iter().filter(|(_, cpus)| !cpus.is_empty() && cpus.iter().all(|c| set.contains(c))).map(|(p, _)| p).collect()
}

/// Each cpufreq policy with its `related_cpus`. Cached like [`policies`]: every per-CCD /
/// per-core-type row of one `describe` would otherwise re-read every policy's file.
fn policy_cpus() -> Vec<(PathBuf, Vec<usize>)> {
    if let Some(v) = POLICY_CPUS.with(|t| t.borrow().as_ref().filter(|(at, _)| at.elapsed() < TOPO_TTL).map(|(_, v)| v.clone())) {
        return v;
    }
    let v: Vec<(PathBuf, Vec<usize>)> = policies().into_iter().map(|p| {
        let cpus = read(&p.join("related_cpus")).map(|s| s.split_whitespace().filter_map(|c| c.parse().ok()).collect::<Vec<usize>>())
            .unwrap_or_default();
        (p, cpus)
    }).collect();
    POLICY_CPUS.with(|t| *t.borrow_mut() = Some((std::time::Instant::now(), v.clone())));
    v
}

/// Intel hybrid core classes from the perf PMU nodes (cpu_core / cpu_atom).
/// Lists are as the kernel reports them (all present CPUs of that class).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hybrid { pub pcores: Vec<usize>, pub ecores: Vec<usize> }

pub fn hybrid() -> Option<Hybrid> {
    let list = |n: &str| read(&Path::new("/sys/devices").join(n).join("cpus")).map(|s| cpu_list(&s)).unwrap_or_default();
    let (p, e) = (list("cpu_core"), list("cpu_atom"));
    (!p.is_empty() && !e.is_empty()).then_some(Hybrid { pcores: p, ecores: e })
}

pub(super) fn core_type_cpus(ct: CoreType) -> Vec<usize> {
    hybrid().map(|h| match ct { CoreType::P => h.pcores, CoreType::E => h.ecores }).unwrap_or_default()
}

/// A hybrid core class as a Ccx-shaped CPU group (online CPUs only), for the
/// same affinity / workqueue / IRQ / park role machinery the CCDs use.
fn hybrid_group(ct: CoreType) -> Option<Ccx> {
    let online = online_cpus();
    let cpus: Vec<usize> = core_type_cpus(ct).into_iter().filter(|c| online.is_empty() || online.contains(c)).collect();
    if cpus.is_empty() { return None; }
    let max_khz = cpus.iter().map(|&c| cpu_max_khz(c)).max().unwrap_or(0);
    let l3_kib = cpus.first().and_then(|c| read(&Path::new(CPU_DIR).join(format!("cpu{c}/cache/index3/size")))).map_or(0, |s| size_kib(&s));
    Some(Ccx { index: if ct == CoreType::P { 0 } else { 1 }, cpus, l3_kib, max_khz })
}

/// More than one steerable CPU domain: 2+ CCDs, or a hybrid P/E split.
pub(super) fn has_domains() -> bool { ccx_groups().len() > 1 || hybrid().is_some() }

/// "0-3,8-11" -> [0,1,2,3,8,9,10,11] (sorted, deduplicated).
pub fn cpu_list(s: &str) -> Vec<usize> {
    let mut v: Vec<usize> = s.split(',').flat_map(|part| {
        let mut it = part.trim().splitn(2, '-');
        let lo: Option<usize> = it.next().and_then(|x| x.parse().ok());
        let hi: Option<usize> = it.next().map_or(lo, |x| x.parse().ok());
        match (lo, hi) { (Some(a), Some(b)) if b >= a && b - a < 4096 => (a..=b).collect(), _ => vec![] }
    }).collect();
    v.sort_unstable();
    v.dedup();
    v
}

/// [0,1,2,3,8] -> "0-3,8"
pub fn fmt_cpu_list(cpus: &[usize]) -> String {
    let mut v = cpus.to_vec();
    v.sort_unstable();
    v.dedup();
    let mut out: Vec<String> = Vec::new();
    let mut i = 0;
    while i < v.len() {
        let mut j = i;
        while j + 1 < v.len() && v[j + 1] == v[j] + 1 { j += 1; }
        out.push(if i == j { v[i].to_string() } else { format!("{}-{}", v[i], v[j]) });
        i = j + 1;
    }
    out.join(",")
}

/// Kernel bitmap text: 32-bit hex words, most significant first, comma separated.
pub fn cpumask_hex(cpus: &[usize]) -> String {
    let n = cpus.iter().copied().max().map_or(1, |m| m / 32 + 1);
    let mut words = vec![0u32; n];
    for &c in cpus { words[c / 32] |= 1 << (c % 32); }
    words.iter().rev().enumerate()
        .map(|(i, w)| if i == 0 { format!("{w:x}") } else { format!("{w:08x}") })
        .collect::<Vec<_>>().join(",")
}

pub fn parse_cpumask(s: &str) -> Vec<usize> {
    let hex: String = s.trim().chars().filter(|c| *c != ',').collect();
    let mut out = Vec::new();
    for (i, ch) in hex.chars().rev().enumerate() {
        let Some(d) = ch.to_digit(16) else { return vec![] };
        for b in 0..4 { if d & (1 << b) != 0 { out.push(i * 4 + b as usize); } }
    }
    out.sort_unstable();
    out
}

pub fn size_kib(s: &str) -> u64 {
    let (n, mul) = match s.chars().last() { Some('K') => (&s[..s.len() - 1], 1), Some('M') => (&s[..s.len() - 1], 1024), _ => (s, 1) };
    n.parse::<u64>().unwrap_or(0).saturating_mul(mul)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Ccx { pub index: usize, pub cpus: Vec<usize>, pub l3_kib: u64, pub max_khz: u64 }

/// Short-lived cache of [`ccx_groups`]. One `describe` asks for the topology
/// dozens of times (files/options/current of every per-CCD, affinity, IRQ
/// and park row), each a walk over ~5 sysfs files per CPU. The cache lives
/// for a fraction of a second and is dropped by every CPU hot-plug write, so
/// long-running callers (centurion-gamemode polling for SMT/CCD parking to settle)
/// still see the live topology.
const TOPO_TTL: std::time::Duration = std::time::Duration::from_millis(250);
type PolicyCpuCache = (std::time::Instant, Vec<(PathBuf, Vec<usize>)>);
thread_local! {
    static TOPO: std::cell::RefCell<Option<(std::time::Instant, Vec<Ccx>)>> = const { std::cell::RefCell::new(None) };
    static POLICIES: std::cell::RefCell<Option<(std::time::Instant, Vec<PathBuf>)>> = const { std::cell::RefCell::new(None) };
    static POLICY_CPUS: std::cell::RefCell<Option<PolicyCpuCache>> = const { std::cell::RefCell::new(None) };
}

/// Forget the cached topology (after writing cpu*/online or smt/control).
pub fn invalidate_topology() {
    TOPO.with(|t| *t.borrow_mut() = None);
    POLICIES.with(|t| *t.borrow_mut() = None);
    POLICY_CPUS.with(|t| *t.borrow_mut() = None);
}

/// L3 domains of the online CPUs, sorted by first CPU. A parked CCD has no
/// online CPU and does not appear.
pub fn ccx_groups() -> Vec<Ccx> {
    if let Some(g) = TOPO.with(|t| t.borrow().as_ref().filter(|(at, _)| at.elapsed() < TOPO_TTL).map(|(_, g)| g.clone())) {
        return g;
    }
    let g = ccx_groups_uncached();
    TOPO.with(|t| *t.borrow_mut() = Some((std::time::Instant::now(), g.clone())));
    g
}

fn ccx_groups_uncached() -> Vec<Ccx> {
    // Built from online CPUs only, and groups whose L3 lists overlap are merged.
    // Deduplicating by the raw shared_cpu_list string is not enough: while SMT
    // or CCD parking hot-plugs CPUs, one CPU can still report "0-7,16-23" and
    // the next "0-7" for the same L3 — two "CCDs" with the same cache size, so
    // resolve_ccd("cache") saw a tie and the game ran unpinned on every CPU.
    let online = online_cpus();
    let is_online = |c: &usize| online.is_empty() || online.contains(c);
    let mut l3 = Vec::new();
    for (n, d) in cpus() {
        if !is_online(&(n as usize)) { continue; }
        let idx = d.join("cache/index3");
        if read(&idx.join("level")).as_deref() != Some("3") { continue; }
        let Some(list) = read(&idx.join("shared_cpu_list")) else { continue };
        l3.push((n as usize, cpu_list(&list), read(&idx.join("size")).map_or(0, |s| size_kib(&s))));
    }
    let mut out = group_l3(l3, &online);
    for g in &mut out {
        g.max_khz = g.cpus.iter().map(|&c| cpu_max_khz(c)).max().unwrap_or(0);
    }
    // CCD order = L3 cache id (the die order the SMU's Curve Optimizer slots follow), the rule the
    // Ryzen tab uses. First-CPU order only when an id is unreadable. The two used to be separate
    // rules -- GUI by id, here by first CPU -- so "CCD0" could mean different dies on a machine
    // where the orders differ.
    let l3_id = |g: &Ccx| g.cpus.iter()
        .find_map(|c| read(&Path::new(CPU_DIR).join(format!("cpu{c}/cache/index3/id"))).and_then(|s| s.parse::<u64>().ok()));
    let ids: Vec<Option<u64>> = out.iter().map(l3_id).collect();
    if ids.iter().all(Option::is_some) && ids.iter().collect::<std::collections::BTreeSet<_>>().len() == ids.len() {
        let mut keyed: Vec<(u64, Ccx)> = ids.into_iter().flatten().zip(out).collect();
        keyed.sort_by_key(|(id, _)| *id);
        out = keyed.into_iter().map(|(_, g)| g).collect();
    } else {
        out.sort_by_key(|g| g.cpus.first().copied().unwrap_or(0));
    }
    for (i, g) in out.iter_mut().enumerate() { g.index = i; }
    out
}

/// Number of CCDs the SMU addresses: the online L3 domains plus a CCD parked by CCD parking (it has
/// no online CPU, so [`ccx_groups`] does not list it). Same count as the Ryzen tab's grid.
pub fn ccd_count() -> usize {
    ccx_groups().len() + usize::from(parked_record().is_some())
}
/// (cpu, its L3 shared_cpu_list, L3 KiB) per online CPU -> merged L3 domains.
pub(super) fn group_l3(entries: Vec<(usize, Vec<usize>, u64)>, online: &[usize]) -> Vec<Ccx> {
    let mut out: Vec<Ccx> = Vec::new();
    for (n, list, l3_kib) in entries {
        let mut cpus: Vec<usize> = list.into_iter().filter(|c| online.is_empty() || online.contains(c)).collect();
        if !cpus.contains(&n) { cpus.push(n); }
        // A CPU list can bridge two existing groups only transiently; absorb all it touches.
        let (hit, mut rest): (Vec<Ccx>, Vec<Ccx>) = out.into_iter().partition(|g| g.cpus.iter().any(|c| cpus.contains(c)));
        let mut merged = Ccx { index: 0, cpus, l3_kib, max_khz: 0 };
        for g in hit { merged.cpus.extend(g.cpus); merged.l3_kib = merged.l3_kib.max(g.l3_kib); }
        merged.cpus.sort_unstable();
        merged.cpus.dedup();
        rest.push(merged);
        out = rest;
    }
    out
}

pub fn resolve_ccd(groups: &[Ccx], role: &str) -> Option<Ccx> {
    match role {
        "pcore" => return hybrid_group(CoreType::P),
        "ecore" => return hybrid_group(CoreType::E),
        _ => {}
    }
    if groups.len() < 2 { return None; }
    let pick = match role {
        "cache" => {
            let best = groups.iter().max_by_key(|c| c.l3_kib)?;
            if groups.iter().filter(|c| c.l3_kib == best.l3_kib).count() > 1 { return None; }
            best
        }
        "frequency" => {
            let best = groups.iter().max_by_key(|c| c.max_khz)?;
            let tied: Vec<&Ccx> = groups.iter().filter(|c| c.max_khz == best.max_khz).collect();
            if tied.len() == 1 { best } else {
                // Same advertised max: the non-V-Cache die clocks higher in practice.
                let small = *tied.iter().min_by_key(|c| c.l3_kib)?;
                if tied.iter().filter(|c| c.l3_kib == small.l3_kib).count() > 1 { return None; }
                small
            }
        }
        m => groups.get(m.strip_prefix("ccd")?.parse::<usize>().ok()?)?,
    };
    Some(pick.clone())
}

pub(super) fn role_options(groups: &[Ccx], park: bool) -> Vec<(String, String)> {
    let usable = |g: &Ccx| !park || !g.cpus.contains(&0);
    // One entry per CCD, named by its role. The old separate "cache" /
    // "frequency" entries duplicated these and re-resolved the role at every
    // apply / read-back; the CCD index is stable, so it is the value now
    // ("cache"/"frequency" are still accepted and mapped, see canonical_ccd).
    let mut v = Vec::new();
    if groups.len() >= 2 {
        let (cache, freq) = (resolve_ccd(groups, "cache").map(|g| g.index), resolve_ccd(groups, "frequency").map(|g| g.index));
        for g in groups.iter().filter(|g| usable(g)) {
            let role = if Some(g.index) == cache { " V-Cache" } else if Some(g.index) == freq { " frequency" } else { "" };
            v.push((format!("ccd{}", g.index), format!("CCD{}{role} ({}, {} MB L3)", g.index, fmt_cpu_list(&g.cpus), g.l3_kib / 1024)));
        }
    }
    for (role, what, ct) in [("pcore", "P-cores", CoreType::P), ("ecore", "E-cores", CoreType::E)] {
        if let Some(g) = hybrid_group(ct).filter(usable) {
            v.push((role.to_owned(), format!("{what} ({})", fmt_cpu_list(&g.cpus))));
        }
    }
    v
}

// ── CCD park record ──────────────────────────────────────────────────────
// Offline CPUs lose their cache/topology directories, so while a CCD is
// parked it cannot be recognised from sysfs any more: the option list shrank
// to "none", the current value read "offline 16-31", and a preset saved or
// loaded in that state silently lost the setting. tune-helper records which
// role it parked; the record counts only while exactly those CPUs are offline.

pub const CCD_PARK_RECORD: &str = "/run/centurion/tune/ccd-park.json";

pub fn offline_cpus() -> Vec<usize> {
    let online = online_cpus();
    present_cpus().into_iter().filter(|c| !online.contains(c)).collect()
}

/// (role, option label) of the parked CCD, if the record matches reality.
pub(super) fn parked_record() -> Option<(String, String, Vec<usize>)> {
    let v: serde_json::Value = serde_json::from_str(&crate::read_root_file(CCD_PARK_RECORD, 4096)?).ok()?;
    match_park_record(&v, &offline_cpus())
}

/// The record describes the current state only if exactly its CPUs are offline.
pub(super) fn match_park_record(v: &serde_json::Value, offline: &[usize]) -> Option<(String, String, Vec<usize>)> {
    let cpus: Vec<usize> = v["cpus"].as_array()?.iter().filter_map(|x| x.as_u64().map(|n| n as usize)).collect();
    // Valid while every parked CPU is still offline (SMT may add more offline CPUs).
    if cpus.is_empty() || !cpus.iter().all(|c| offline.contains(c)) { return None; }
    let role = v["role"].as_str()?.to_owned();
    let label = v["label"].as_str().map(str::to_owned).unwrap_or_else(|| format!("park {role}"));
    Some((role, label, cpus))
}

/// Whether a CCD is parked now.
pub fn ccd_parked() -> bool { parked_record().is_some() }

/// Called by tune-helper (root) after a successful park.
pub fn record_ccd_park(role: &str, label: Option<&str>, cpus: &[usize]) -> Result<(), String> {
    if role == "none" {
        let _ = std::fs::remove_file(CCD_PARK_RECORD);
        return Ok(());
    }
    // Only the CPUs this park took offline: with SMT off, offline_cpus() also
    // holds the other CCD's sibling threads, which "none" must not bring back.
    let cpus: Vec<usize> = if cpus.is_empty() { offline_cpus() } else { cpus.to_vec() };
    let body = serde_json::json!({"role": role, "label": label, "cpus": cpus});
    crate::write_root_file(CCD_PARK_RECORD, body.to_string().as_bytes())
}

pub fn possible_cpus() -> Vec<usize> { read(&Path::new(CPU_DIR).join("possible")).map(|s| cpu_list(&s)).unwrap_or_default() }
pub fn present_cpus() -> Vec<usize> { read(&Path::new(CPU_DIR).join("present")).map(|s| cpu_list(&s)).unwrap_or_default() }
pub fn online_cpus() -> Vec<usize> { read(&Path::new(CPU_DIR).join("online")).map(|s| cpu_list(&s)).unwrap_or_default() }

/// Legacy role names ("cache"/"frequency", older presets and park records)
/// mapped onto the CCD index they resolve to here; anything else unchanged.
pub fn canonical_ccd(v: &str) -> String {
    if v == "cache" || v == "frequency" {
        if let Some(g) = resolve_ccd(&ccx_groups(), v) { return format!("ccd{}", g.index); }
    }
    v.to_owned()
}

/// Which role option describes this CPU set, if any.
pub(super) fn role_matching(groups: &[Ccx], set: &[usize]) -> Option<String> {
    if groups.len() >= 2 {
        if let Some(g) = groups.iter().find(|g| g.cpus == set) { return Some(format!("ccd{}", g.index)); }
    }
    for role in ["pcore", "ecore"] {
        if resolve_ccd(groups, role).is_some_and(|g| g.cpus == set) { return Some(role.into()); }
    }
    groups.iter().find(|g| g.cpus == set).map(|g| format!("ccd{}", g.index))
}
