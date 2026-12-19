//! NVIDIA kernel module options (modprobe.d) — a curated, validated subset.
//!
//! Centurion writes its own drop-in. modprobe combines options in filename
//! order, then adds kernel command-line options. Changes take effect on module
//! reload. An initramfs carrying the NVIDIA modules must be rebuilt.

use serde_json::{json, Map, Value};
use std::path::{Path, PathBuf};

pub const CENTURION_FILE: &str = "/etc/modprobe.d/zz-centurion-nvidia.conf";
const DIRS: &[&str] = &["/etc/modprobe.d", "/run/modprobe.d", "/usr/local/lib/modprobe.d", "/usr/lib/modprobe.d", "/lib/modprobe.d"];

#[derive(Clone, Copy)]
pub enum Kind { Bool, Choice(&'static [(&'static str, &'static str)]), Int(i64, i64), Path, Dwords }

pub struct Param { pub module: &'static str, pub name: &'static str, pub kind: Kind, pub desc: &'static str }

const fn p(module: &'static str, name: &'static str, kind: Kind, desc: &'static str) -> Param { Param { module, name, kind, desc } }

pub const PARAMS: &[Param] = &[
    p("nvidia", "NVreg_DynamicPowerManagement", Kind::Choice(&[("0x00", "off (dGPU never powers down)"), ("0x01", "coarse"), ("0x02", "fine (RTD3, laptop default)"), ("0x03", "auto (driver decides)")]),
      "Runtime D3 power management of the dGPU. 'fine' lets the GPU power off when idle (biggest battery win on a hybrid laptop); 'off' keeps it powered - a test when resume from idle misbehaves (GSP timeouts right after a game starts)."),
    p("nvidia", "NVreg_DynamicPowerManagementVideoMemoryThreshold", Kind::Int(0, 1024),
      "MB of video memory in use below which the GPU may still power off (fine mode); contents are copied to system RAM. 0 = never power off with VRAM in use."),
    p("nvidia", "NVreg_PreserveVideoMemoryAllocations", Kind::Bool,
      "Save all video memory across suspend/hibernate (needs the nvidia-suspend hooks). Without it a Wayland session or a running game can lose its GPU state on resume."),
    p("nvidia", "NVreg_TemporaryFilePath", Kind::Path,
      "Where video memory is saved on suspend when PreserveVideoMemoryAllocations=1. Must be on a real disk with room for the whole VRAM (e.g. /var/tmp), not a tmpfs."),
    p("nvidia", "NVreg_EnableS0ixPowerManagement", Kind::Bool,
      "Use S0ix (modern standby) power management for suspend instead of S3. Only when the platform suspends to s2idle."),
    p("nvidia", "NVreg_EnableGpuFirmware", Kind::Bool,
      "Run the resource manager on the GPU's GSP firmware. Blackwell (RTX 50) and the open kernel modules always use GSP - 0 has no effect there."),
    p("nvidia", "NVreg_UsePageAttributeTable", Kind::Bool,
      "Use the kernel's PAT for write-combined mappings (1, recommended) instead of the driver's legacy MTRR path."),
    p("nvidia", "NVreg_InitializeSystemMemoryAllocations", Kind::Bool,
      "Zero system memory before handing it to the GPU (1 = default, safer). 0 saves a little CPU time on large allocations."),
    p("nvidia", "NVreg_EnableMSI", Kind::Bool,
      "Message-signalled interrupts (1, default). 0 falls back to legacy INTx - only for debugging interrupt problems."),
    p("nvidia", "NVreg_EnableResizableBar", Kind::Bool,
      "Let the driver resize BAR1 when the firmware supports Resizable BAR."),
    p("nvidia", "NVreg_RegistryDwords", Kind::Dwords,
      "Raw driver registry keys, 'Key=Value;Key=Value' (e.g. RMUseSwI2c=0x01). Only for keys you know - wrong ones can stop the GPU from initializing."),
    p("nvidia_drm", "modeset", Kind::Bool,
      "Kernel modesetting for nvidia-drm. Required for Wayland and for PRIME sync; recent drivers default to 1."),
    p("nvidia_drm", "fbdev", Kind::Bool,
      "nvidia-drm's own framebuffer console (needs modeset=1). Recent drivers default to 1."),
];

pub fn find(name: &str) -> Option<&'static Param> { PARAMS.iter().find(|p| p.name == name) }

fn num(s: &str) -> Option<i64> {
    let s = s.trim();
    if let Some(h) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) { i64::from_str_radix(h, 16).ok() } else { s.parse().ok() }
}

/// Canonical value or an error.
pub fn validate(p: &Param, v: &str) -> Result<String, String> {
    let v = v.trim();
    match p.kind {
        Kind::Bool => match v { "0" | "N" | "n" => Ok("0".into()), "1" | "Y" | "y" => Ok("1".into()), _ => Err(format!("{}: must be 0 or 1", p.name)) },
        Kind::Choice(opts) => {
            let n = num(v).ok_or_else(|| format!("{}: not a number", p.name))?;
            opts.iter().find(|(o, _)| num(o) == Some(n)).map(|(o, _)| o.to_string()).ok_or_else(|| format!("{}: not offered", p.name))
        }
        Kind::Int(lo, hi) => {
            let n = num(v).filter(|n| (lo..=hi).contains(n)).ok_or_else(|| format!("{}: must be {lo}..{hi}", p.name))?;
            Ok(n.to_string())
        }
        Kind::Path => {
            let ok = v.starts_with('/') && v.len() <= 200 && !v.split('/').any(|c| c == "..")
                && v.bytes().all(|b| b.is_ascii_alphanumeric() || b"/_.-".contains(&b));
            if !ok { return Err(format!("{}: absolute path of letters, digits, / _ . - only", p.name)); }
            // The driver dumps video memory there at suspend: the directory and every parent must be
            // root-owned, and a world-writable one sticky (/var/tmp passes, a user's directory does not).
            let real = std::fs::canonicalize(v).map_err(|e| format!("{}: {v}: {e}", p.name))?;
            let canonical = real.to_str().filter(|s| s.len() <= 200 &&
                s.bytes().all(|b| b.is_ascii_alphanumeric() || b"/_.-".contains(&b)))
                .ok_or_else(|| format!("{}: resolved path is not a valid module option", p.name))?;
            if !root_dir_chain(&real) {
                return Err(format!("{}: {v} must be an existing directory that only root controls (root-owned, \
                                    not writable by other users unless sticky, like /var/tmp)", p.name));
            }
            Ok(canonical.into())
        }
        Kind::Dwords => {
            let ok = !v.is_empty() && v.len() <= 512 && v.bytes().all(|b| b.is_ascii_alphanumeric() || b"_=;,".contains(&b))
                && v.split(';').filter(|e| !e.is_empty()).all(|e| e.split_once('=').is_some_and(|(k, x)| !k.is_empty() && num(x).is_some()));
            if ok { Ok(v.into()) } else { Err(format!("{}: expected Key=Value;Key=Value with numeric values", p.name)) }
        }
    }
}

/// `dir` (resolved) and all its parents are root-owned directories that no other user can
/// rename or replace entries in.
fn root_dir_chain(dir: &Path) -> bool {
    use std::os::unix::fs::MetadataExt;
    dir.ancestors().all(|d| std::fs::symlink_metadata(d).is_ok_and(|m| {
        m.is_dir() && m.uid() == 0
            && (m.mode() & 0o020 == 0 || m.gid() == 0)
            && (m.mode() & 0o002 == 0 || m.mode() & 0o1000 != 0)
    }))
}

/// Value as the running module reports it, normalised like validate().
fn running(p: &Param) -> Option<String> {
    let raw = if p.module == "nvidia" {
        let s = std::fs::read_to_string("/proc/driver/nvidia/params").ok()?;
        let key = p.name.strip_prefix("NVreg_")?;
        s.lines().find_map(|l| l.strip_prefix(key)?.strip_prefix(':').map(|v| v.trim().trim_matches('"').to_owned()))?
    } else {
        std::fs::read_to_string(format!("/sys/module/{}/parameters/{}", p.module, p.name)).ok()?.trim().to_owned()
    };
    Some(match p.kind {
        Kind::Bool => match raw.as_str() { "Y" | "1" => "1".into(), "N" | "0" => "0".into(), _ => raw },
        Kind::Choice(opts) => num(&raw).and_then(|n| opts.iter().find(|(o, _)| num(o) == Some(n))).map_or(raw, |(o, _)| o.to_string()),
        _ => raw,
    })
}

/// modprobe.d files in load order (a same-named file in an earlier directory masks the later one).
fn conf_files(dirs: &[&str]) -> Vec<PathBuf> {
    let mut by_name: std::collections::BTreeMap<String, PathBuf> = std::collections::BTreeMap::new();
    for d in dirs.iter().rev() {
        for e in std::fs::read_dir(d).into_iter().flatten().flatten() {
            let n = e.file_name().to_string_lossy().into_owned();
            if !n.starts_with('.') && n.ends_with(".conf")
                && std::fs::metadata(e.path()).is_ok_and(|m| !m.is_dir()) {
                by_name.insert(n, e.path());
            }
        }
    }
    by_name.into_values().collect()
}

/// Split module arguments at whitespace outside double quotes, as the kernel does.
fn option_words(text: &str) -> impl Iterator<Item = &str> {
    let mut quoted = false;
    text.split(move |c: char| {
        if c == '"' { quoted = !quoted; }
        !quoted && c.is_ascii_whitespace()
    }).filter(|word| !word.is_empty())
}

fn module_name(module: &str) -> Option<&'static str> {
    match module {
        "nvidia" => Some("nvidia"),
        "nvidia-drm" | "nvidia_drm" => Some("nvidia_drm"),
        _ => None,
    }
}

fn option_assignment(word: &str) -> Option<(&str, &str)> {
    let (key, value) = word.strip_prefix('"').and_then(|s| s.strip_suffix('"')).unwrap_or(word).split_once('=')?;
    if key.is_empty() || !key.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_') {
        return None;
    }
    Some((key, value.trim_matches('"')))
}

fn modprobe_options(text: &str) -> Vec<(&'static str, String, String)> {
    let joined = text.replace("\\\r\n", "").replace("\\\n", "");
    let mut options = Vec::new();
    for line in joined.lines() {
        let mut words = option_words(line);
        if words.next() != Some("options") { continue; }
        let Some(module) = words.next().and_then(module_name) else { continue };
        for word in words.take_while(|word| !word.starts_with('#')) {
            if let Some((name, value)) = option_assignment(word) {
                options.push((module, name.into(), value.into()));
            }
        }
    }
    options
}

/// (source, module, name, value) for NVIDIA options in modprobe's file order.
fn configured() -> Vec<(String, &'static str, String, String)> {
    let mut out = Vec::new();
    for f in conf_files(DIRS) {
        // A symlink to /dev/null can mask a vendor file without supplying options.
        if !f.is_file() { continue; }
        let Ok(text) = std::fs::read_to_string(&f) else { continue };
        let source = f.to_string_lossy();
        out.extend(modprobe_options(&text).into_iter()
            .map(|(module, name, value)| (source.to_string(), module, name, value)));
    }
    if let Ok(cmdline) = std::fs::read_to_string("/proc/cmdline") {
        for word in option_words(&cmdline) {
            let Some((module, arg)) = word.strip_prefix('"').and_then(|s| s.strip_suffix('"')).unwrap_or(word).split_once('.') else { continue };
            if let (Some(module), Some((name, value))) = (module_name(module), option_assignment(arg)) {
                out.push(("kernel command line".into(), module, name.into(), value.into()));
            }
        }
    }
    out
}

/// Installed-module metadata is authoritative for discovery, not for semantic safety.
#[derive(Clone, Debug)]
struct Discovered { module: &'static str, name: String, desc: String, ty: String }

fn parse_modinfo(module: &'static str, text: &str) -> Vec<Discovered> {
    let mut out = Vec::new();
    for line in text.lines().take(2048) {
        let Some((name, desc)) = line.split_once(':') else { continue };
        if name.is_empty() || name.len() > 128 || !name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_') { continue; }
        let desc = desc.trim();
        let ty = desc.strip_suffix(')').and_then(|s| s.rsplit_once('(')).map(|(_, t)| t.trim()).unwrap_or("");
        out.push(Discovered { module, name: name.into(), desc: desc.chars().take(2048).collect(), ty: ty.into() });
    }
    out
}
fn discover() -> Vec<Discovered> {
    let Some(bin) = ["/usr/sbin/modinfo", "/sbin/modinfo", "/usr/bin/modinfo", "/bin/modinfo"].iter()
        .map(PathBuf::from).find(|p| crate::trusted_path(p)) else { return vec![] };
    let mut out = Vec::new();
    for module in ["nvidia", "nvidia_drm"] {
        if let Some((true, text)) = crate::tune::run_tool(&bin, &["-p", module], std::time::Duration::from_secs(3)) {
            if text.len() < 64 * 1024 { out.extend(parse_modinfo(module, &text)); }
        }
    }
    out
}
fn unique<'a>(catalog: &'a [Discovered], name: &str) -> Option<&'a Discovered> {
    let mut matches = catalog.iter().filter(|p| p.name == name);
    let p = matches.next()?;
    if matches.next().is_some() { None } else { Some(p) }
}
fn dynamic_kind(ty: &str) -> Option<&'static str> {
    match ty { "bool" => Some("bool"), "int" | "uint" | "long" | "ulong" | "short" | "ushort" | "byte" | "ullong" => Some("scalar"), _ => None }
}
fn validate_dynamic(p: &Discovered, raw: &str) -> Result<String, String> {
    // No unreviewed string/array/command syntax in a root-owned modprobe file.
    let raw = raw.trim();
    let err = || format!("{}: unsupported type or out-of-range value ({})", p.name, p.ty);
    if p.ty == "bool" { return match raw { "0" | "N" | "n" => Ok("0".into()), "1" | "Y" | "y" => Ok("1".into()), _ => Err(err()) }; }
    if raw.len() > 24 { return Err(err()); }
    let n = if let Some(h) = raw.strip_prefix("0x").or_else(|| raw.strip_prefix("0X")) { i128::from_str_radix(h, 16).ok() } else { raw.parse::<i128>().ok() }.ok_or_else(err)?;
    let (lo, hi) = match p.ty.as_str() {
        "int" => (i32::MIN as i128, i32::MAX as i128), "uint" => (0, u32::MAX as i128),
        "short" => (i16::MIN as i128, i16::MAX as i128), "ushort" => (0, u16::MAX as i128),
        "byte" => (0, u8::MAX as i128), "long" => (isize::MIN as i128, isize::MAX as i128),
        "ulong" => (0, usize::MAX as i128), "ullong" => (0, u64::MAX as i128), _ => return Err(err()),
    };
    if !(lo..=hi).contains(&n) { return Err(err()); }
    Ok(n.to_string())
}
fn running_dynamic(p: &Discovered) -> Option<String> {
    if let Some(known) = find(&p.name).filter(|k| k.module == p.module) { return running(known); }
    if p.module == "nvidia" {
        let data = std::fs::read_to_string("/proc/driver/nvidia/params").unwrap_or_default();
        let key = p.name.strip_prefix("NVreg_").unwrap_or(&p.name);
        if let Some(v) = data.lines().find_map(|l| l.strip_prefix(key)?.strip_prefix(':')) { return Some(v.trim().trim_matches('"').to_owned()); }
    }
    std::fs::read_to_string(format!("/sys/module/{}/parameters/{}", p.module, p.name)).ok().map(|v| v.trim().to_owned())
}
pub fn describe() -> Value {
    let conf = configured();
    let catalog = discover();
    let loaded = Path::new("/proc/driver/nvidia/params").is_file();
    let mut params: Vec<Value> = catalog.iter().map(|p| {
        let srcs: Vec<Value> = conf.iter().filter(|c| c.1 == p.module && c.2 == p.name)
            .map(|c| json!({"source": c.0, "value": c.3})).collect();
        let centurion = conf.iter().rfind(|c| c.0 == CENTURION_FILE && c.1 == p.module && c.2 == p.name).map(|c| c.3.clone());
        let next = conf.iter().rfind(|c| c.1 == p.module && c.2 == p.name).map(|c| c.3.clone());
        let known = find(&p.name).filter(|k| k.module == p.module);
        let (kind, extra) = if unique(&catalog, &p.name).is_none() { ("readonly", json!(null)) }
        else if let Some(k) = known { match k.kind {
            Kind::Bool => ("bool", json!(null)),
            Kind::Choice(o) => ("choice", json!(o.iter().map(|(v, l)| json!([v, l])).collect::<Vec<_>>())),
            Kind::Int(lo, hi) => ("int", json!([lo, hi])),
            Kind::Path => ("path", json!(null)), Kind::Dwords => ("dwords", json!(null)),
        }} else { (dynamic_kind(&p.ty).unwrap_or("readonly"), json!(null)) };
        let description = if let Some(k)=known { format!("{} — {}", p.desc, k.desc) } else { p.desc.clone() };
        json!({"module": p.module, "name": p.name, "kind": kind, "options": extra, "desc": description,
               "discovered_type": p.ty, "reviewed": known.is_some(), "running": running_dynamic(p), "sources": srcs, "centurion": centurion, "next_boot": next})
    }).collect();
    let mut extra = std::collections::BTreeMap::<_, Vec<Value>>::new();
    for (source, module, name, value) in &conf {
        if (*module == "nvidia" && !name.starts_with("NVreg_"))
            || catalog.iter().any(|p| p.module == *module && p.name == *name) { continue; }
        extra.entry((*module, name)).or_default().push(json!({"source":source,"value":value}));
    }
    for ((module, name), sources) in extra {
        let centurion = sources.iter().rfind(|s| s["source"] == CENTURION_FILE).map(|s| &s["value"]);
        let next = sources.last().map(|s| &s["value"]);
        params.push(json!({"module":module,"name":name,"kind":"readonly","sources":sources,
                           "centurion":centurion,"next_boot":next}));
    }
    let unavailable: Vec<Value> = conf.iter().filter(|c| c.0 == CENTURION_FILE && (unique(&catalog, &c.2).is_none() || !catalog.iter().any(|p| p.module == c.1 && p.name == c.2)))
        .map(|c| json!({"module":c.1,"name":c.2,"value":c.3})).collect();
    json!({"ok": !params.is_empty(), "can_write": !catalog.is_empty(), "error": if catalog.is_empty() { "modinfo could not discover NVIDIA module parameters" } else { "" },
           "loaded": loaded, "file": CENTURION_FILE, "params": params, "unavailable_saved":unavailable})
}

const TESTING_OPTIONS: &[&str] = &[
    "NVreg_S0ixPowerManagementVideoMemoryThreshold",
    "NVreg_EnablePCIeErrorRecovery",
    "NVreg_RestrictProfilingToAdminUsers",
    "NVreg_EnableGpuFirmwareLogs",
];

fn owned_options() -> Map<String, Value> {
    configured().into_iter().filter(|(source, _, _, _)| source == CENTURION_FILE)
        .map(|(_, _, key, value)| (key, json!(value))).collect()
}

pub(crate) fn testing_rows() -> Result<Vec<Value>, String> {
    let catalog = discover();
    let saved = owned_options();
    Ok(TESTING_OPTIONS.iter().filter_map(|&key| {
        let option = unique(&catalog, key).filter(|p| p.module == "nvidia")?;
        dynamic_kind(&option.ty)?;
        let value = saved.get(key).and_then(Value::as_str).unwrap_or("");
        let running = running_dynamic(option).unwrap_or_default();
        Some(json!({"id":key,"kind":"nvidia","label":key,"identity":"","values":[value],
                    "fields":[{"label":key,"text":true,"running":running}]}))
    }).collect())
}

pub(crate) fn testing_set(key: &str, expected: &Value, values: &Value) -> Result<(), String> {
    if !TESTING_OPTIONS.contains(&key) { return Err("Not an NVIDIA Testing option".into()); }
    fn one(value: &Value) -> Option<&str> {
        let items = value.as_array().filter(|v| v.len() == 1)?;
        items.first()?.as_str()
    }
    let old = one(expected).ok_or("Expected the original NVIDIA override")?;
    let new = one(values).ok_or("Expected one NVIDIA override")?.trim();
    let _lock = crate::helper_lock("nvreg-options")?;
    let mut saved = owned_options();
    if saved.get(key).and_then(Value::as_str).unwrap_or("") != old {
        return Err("The saved NVIDIA override changed. Refresh before applying.".into());
    }
    if new == old { return Ok(()); }
    if new.is_empty() {
        saved.remove(key);
    } else {
        let catalog = discover();
        let option = unique(&catalog, key).filter(|p| p.module == "nvidia").ok_or("Option is unavailable")?;
        let value = validate_dynamic(option, new)?;
        if matches!(key, "NVreg_RestrictProfilingToAdminUsers" | "NVreg_EnablePCIeErrorRecovery")
            && !matches!(value.as_str(), "0" | "1") {
            return Err("This option accepts 0 or 1".into());
        }
        saved.insert(key.to_owned(), json!(value));
    }
    set(&saved)?;
    Ok(())
}

/// Writes only the options the user changed in the Driver options dialog. `changes` maps an option
/// name to {"from": the value the dialog read from Centurion's file, "to": the new value}
/// ("" = not set). Every other option in Centurion's file is kept. Nothing is written when a
/// `from` no longer matches the file (it changed after the dialog read it).
pub fn set_changes(changes: &Map<String, Value>) -> Result<usize, String> {
    set(&merge_changes(owned_options(), changes)?)
}

fn merge_changes(mut saved: Map<String, Value>, changes: &Map<String, Value>) -> Result<Map<String, Value>, String> {
    if changes.is_empty() { return Err("no changed option; file unchanged".into()); }
    for (key, change) in changes {
        let (Some(from), Some(to)) = (change["from"].as_str(), change["to"].as_str()) else {
            return Err(format!("{key}: expected the old and the new value; file unchanged"));
        };
        if saved.get(key).and_then(Value::as_str).unwrap_or("") != from {
            return Err(format!("{key}: Centurion's file changed after it was read; file unchanged. Refresh before applying."));
        }
        let to = to.trim();
        if to.is_empty() { saved.remove(key); } else { saved.insert(key.clone(), json!(to)); }
    }
    Ok(saved)
}

/// Rewrites Centurion's file from `values` (name -> value; null or absent = not set).
pub fn set(values: &Map<String, Value>) -> Result<usize, String> {
    let mut lines: Vec<(&str, Vec<String>)> = vec![("nvidia", vec![]), ("nvidia_drm", vec![])];
    let catalog = discover();
    if catalog.is_empty() { return Err("modinfo could not verify installed NVIDIA options; file unchanged".into()); }
    // Refuse to silently erase a setting which the installed driver no longer exposes.
    for c in configured().iter().filter(|c| c.0 == CENTURION_FILE) {
        let Some(p)=unique(&catalog,&c.2).filter(|p| p.module==c.1) else { return Err(format!("{}: saved option unavailable; file unchanged",c.2)); };
        if find(&p.name).filter(|k| k.module==p.module).is_none() && dynamic_kind(&p.ty).is_none() {
            return Err(format!("{}: saved option has unsupported type; file unchanged",p.name));
        }
    }
    for (k, v) in values {
        let p = unique(&catalog, k).ok_or_else(|| format!("{k}: not an unambiguous installed module option"))?;
        let v = match v {
            Value::Null => continue,
            Value::String(s) => s.clone(),
            Value::Number(n) => n.to_string(),
            Value::Bool(b) => if *b { "1".into() } else { "0".into() },
            _ => return Err(format!("{k}: bad value")),
        };
        let v = if let Some(known)=find(k).filter(|known| known.module==p.module) { validate(known, &v)? } else { validate_dynamic(p, &v)? };
        lines.iter_mut().find(|l| l.0 == p.module).unwrap().1.push(format!("{}={v}", p.name));
    }
    let n: usize = lines.iter().map(|l| l.1.len()).sum();
    if n == 0 {
        return match std::fs::remove_file(CENTURION_FILE) {
            Ok(()) => Ok(0),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(0),
            Err(e) => Err(format!("{CENTURION_FILE}: {e}")),
        };
    }
    let mut body = String::from("# Written by Centurion (NVIDIA → Driver options). Edit in the app;\n\
                                 # applies the next time the module loads. Rebuild the initramfs if it carries nvidia.\n");
    for (m, opts) in &lines { if !opts.is_empty() { body.push_str(&format!("options {m} {}\n", opts.join(" "))); } }
    crate::write_root_file(CENTURION_FILE, body.as_bytes())?;
    Ok(n)
}

/// The managed options found in a saved copy of Centurion's file, validated one by one: (name, canonical value).
/// Everything else in the text — other modules, unknown or invalid options, `install` / `alias` /
/// `blacklist` lines — is dropped. A later occurrence of an option replaces the earlier one.
pub fn parse_saved(text: &str) -> Map<String, Value> {
    parse_saved_with_catalog(text, &[])
}

fn parse_saved_with_catalog(text: &str, catalog: &[Discovered]) -> Map<String, Value> {
    let mut out = Map::new();
    for (module, key, raw) in modprobe_options(text) {
        let value = if let Some(p) = find(&key).filter(|p| p.module == module) {
            validate(p, &raw)
        } else if let Some(p) = unique(catalog, &key).filter(|p| p.module == module) {
            validate_dynamic(p, &raw)
        } else {
            continue;
        };
        if let Ok(value) = value { out.insert(key, json!(value)); }
    }
    out
}

/// Restore only validated options, serialized with both settings editors.
pub fn restore_from(text: &str) -> Result<usize, String> {
    let _lock = crate::helper_lock("nvreg-options")?;
    let values = parse_saved_with_catalog(text, &discover());
    if values.is_empty() { return Ok(0); }
    set(&values)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn reads_continued_nvidia_options_and_quoted_arguments() {
        let text = "options nvidia NVreg_EnableMSI=1 \\\n\tNVreg_TemporaryFilePath=\"/var/tmp/NVIDIA cache\"\n\
                    options nvidia-drm modeset=1 # explanation\n\
                    install nvidia command NVreg_EnableMSI=0\noptions loop NVreg_EnableMSI=0";
        assert_eq!(modprobe_options(text), vec![
            ("nvidia", "NVreg_EnableMSI".into(), "1".into()),
            ("nvidia", "NVreg_TemporaryFilePath".into(), "/var/tmp/NVIDIA cache".into()),
            ("nvidia_drm", "modeset".into(), "1".into()),
        ]);
    }

    #[test]
    fn conf_files_follow_order_and_unmask_vendor_files_after_removal() {
        let fixture = std::env::temp_dir().join(format!("centurion-nvreg-{}", std::process::id()));
        let local = fixture.join("etc");
        let vendor = fixture.join("vendor");
        std::fs::create_dir(&fixture).unwrap();
        std::fs::create_dir(&local).unwrap();
        std::fs::create_dir(&vendor).unwrap();
        let vendor_conf = vendor.join("10-nvidia.conf");
        let mask = local.join("10-nvidia.conf");
        let centurion = local.join("zz-centurion-nvidia.conf");
        std::fs::write(&vendor_conf, "").unwrap();
        std::fs::write(&centurion, "").unwrap();
        std::fs::write(local.join(".hidden.conf"), "").unwrap();
        std::os::unix::fs::symlink("/dev/null", &mask).unwrap();
        let dirs = [local.to_str().unwrap(), vendor.to_str().unwrap()];
        assert_eq!(conf_files(&dirs), vec![mask.clone(), centurion.clone()]);
        std::fs::remove_file(mask).unwrap();
        assert_eq!(conf_files(&dirs), vec![vendor_conf, centurion]);
        std::fs::remove_dir_all(fixture).unwrap();
    }

    #[test]
    fn discovered_types_and_injection() {
        let catalog = parse_modinfo("nvidia", "NVreg_Test:example: description (uint)\nNVreg_Text:(charp)\nnot valid:(int)\nNVreg_Ambiguous:one (int)\nNVreg_Ambiguous:two (uint)\nFlag:(bool)");
        assert_eq!(catalog.len(),5);
        assert!(unique(&catalog,"NVreg_Ambiguous").is_none());
        let p=unique(&catalog,"NVreg_Test").unwrap();
        assert_eq!(validate_dynamic(p,"0xffffffff").unwrap(),"4294967295");
        for bad in ["-1","4294967296","0;foo=1","1\noptions loop max_loop=5","1 2"] {assert!(validate_dynamic(p,bad).is_err());}
        assert!(validate_dynamic(unique(&catalog,"NVreg_Text").unwrap(),"/tmp/x").is_err());
        assert_eq!(validate_dynamic(unique(&catalog,"Flag").unwrap(),"Y").unwrap(),"1");
    }
    #[test]
    fn restore_reads_continuations_and_quoted_dynamic_values() {
        let catalog = parse_modinfo("nvidia", "NVreg_Test:(uint)");
        let options = "options nvidia NVreg_EnableMSI=Y \\\n NVreg_Test=\"0x2\"";
        let parsed = parse_saved_with_catalog(options, &catalog);
        assert_eq!(parsed["NVreg_Test"], "2");
        assert_eq!(parsed["NVreg_EnableMSI"], "1");
    }

    #[test]
    fn validation() {
        let d = find("NVreg_DynamicPowerManagement").unwrap();
        assert_eq!(validate(d, "2").unwrap(), "0x02");
        assert!(validate(d, "7").is_err());
        let r = find("NVreg_RegistryDwords").unwrap();
        assert!(validate(r, "RMUseSwI2c=0x01;Foo=1").is_ok());
        assert!(validate(r, "a=1 b=2").is_err());
        assert!(validate(find("NVreg_TemporaryFilePath").unwrap(), "/var/../etc").is_err());
        assert_eq!(validate(find("modeset").unwrap(), "Y").unwrap(), "1");
    }
    #[test]
    fn changes_touch_only_the_named_options() {
        let saved: Map<String, Value> = serde_json::from_str(r#"{"NVreg_EnableMSI":"1","modeset":"1","NVreg_Test":"7"}"#).unwrap();
        let changes: Map<String, Value> = serde_json::from_str(
            r#"{"NVreg_EnableMSI":{"from":"1","to":""},"NVreg_EnableResizableBar":{"from":"","to":" 1 "}}"#).unwrap();
        let merged = merge_changes(saved.clone(), &changes).unwrap();
        assert_eq!(merged, serde_json::from_str::<Map<String, Value>>(
            r#"{"modeset":"1","NVreg_Test":"7","NVreg_EnableResizableBar":"1"}"#).unwrap());
        // The file changed after the dialog read it: nothing is merged.
        let stale: Map<String, Value> = serde_json::from_str(r#"{"modeset":{"from":"0","to":"1"}}"#).unwrap();
        assert!(merge_changes(saved.clone(), &stale).unwrap_err().contains("changed after it was read"));
        let added_elsewhere: Map<String, Value> = serde_json::from_str(r#"{"NVreg_Other":{"from":"","to":"1"},"NVreg_Test":{"from":"","to":"1"}}"#).unwrap();
        assert!(merge_changes(saved.clone(), &added_elsewhere).is_err());
        for bad in [r#"{}"#, r#"{"modeset":"0"}"#, r#"{"modeset":{"to":"0"}}"#, r#"{"modeset":{"from":"1","to":0}}"#] {
            assert!(merge_changes(saved.clone(), &serde_json::from_str(bad).unwrap()).is_err(), "{bad}");
        }
    }

    #[test]
    fn saved_file_is_reduced_to_managed_options() {
        let m = parse_saved("# x\noptions nvidia NVreg_DynamicPowerManagement=0x02 NVreg_Bogus=1 NVreg_EnableMSI=7\n\
                             install nvidia /bin/sh -c 'id > /tmp/x'\noptions nvidia-drm modeset=1\n\
                             options loop max_loop=64\noptions nvidia modeset=1\nalias foo nvidia\n");
        assert_eq!(m.len(), 2);
        assert_eq!(m["NVreg_DynamicPowerManagement"], "0x02");
        assert_eq!(m["modeset"], "1");
    }
}
