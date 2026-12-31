//! sched_ext lifecycle. A scheduler plus its mode is one journalled target.
//! No free-form preset arguments, no process-name sweeps, no fallback on an
//! ambiguous loader/bus failure. Kernel state is independent readback.
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::fs::MetadataExt;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

pub const STATE: &str = "/sys/kernel/sched_ext/state";
const OPS: &str = "/sys/kernel/sched_ext/root/ops";
const SEQ: &str = "/sys/kernel/sched_ext/enable_seq";
const RECORD: &str = "/run/centurion/scx-owned.json";
const RECOVERY: &str = "/run/centurion/scx-recovery.json";
const LOADER_RECORD: &str = "/run/centurion/scx-loader-owned.json";
fn recovery_pending() -> bool {
    !matches!(std::fs::symlink_metadata(RECOVERY),Err(e) if e.kind()==std::io::ErrorKind::NotFound)
}
fn recovery_gate() -> Result<(), String> {
    if recovery_pending() {
        Err("sched_ext recovery pending; inspect scheduler and reboot before retrying".into())
    } else {
        Ok(())
    }
}
const BUS: &str = "/run/dbus/system_bus_socket";
const DIRS: &[&str] = &[
    "/usr/bin",
    "/usr/sbin",
    "/usr/local/bin",
    "/usr/local/sbin",
    "/bin",
    "/sbin",
];
const NAMES: &[&str] = &[
    "lavd", "bpfland", "rusty", "flash", "cosmos", "p2dq", "tickless", "layered",
];
pub const MODES: &[&str] = &["auto", "gaming", "powersave", "lowlatency", "server"];

fn trusted_bin(name: &str) -> Option<PathBuf> {
    DIRS.iter()
        .map(|d| Path::new(d).join(name))
        .filter_map(|p| p.canonicalize().ok())
        .find(|p| {
            DIRS.iter().any(|d| {
                Path::new(d)
                    .canonicalize()
                    .is_ok_and(|dir| p.parent() == Some(dir.as_path()))
            }) && p.file_name().is_some_and(|n| n == name)
                && crate::trusted_path(p)
                && std::fs::metadata(p).is_ok_and(|m| m.mode() & 0o111 != 0)
        })
}
pub fn binary(name: &str) -> Option<PathBuf> {
    if !NAMES.contains(&name) {
        return None;
    }
    trusted_bin(&format!("scx_{name}"))
}
pub fn available() -> Vec<&'static str> {
    if !Path::new(STATE).is_file() {
        return vec![];
    }
    NAMES
        .iter()
        .copied()
        .filter(|n| binary(n).is_some())
        .collect()
}
/// What a calibration compares with the kernel's own scheduler: every installed one as it starts, then its modes
/// that start it differently.
pub fn trials(installed: &[&str]) -> Vec<String> {
    let modes = installed.iter().flat_map(|n| {
        let mut seen = vec![builtin_args(n, "auto")];
        MODES.iter().filter(move |m| { let a = builtin_args(n, m); if seen.contains(&a) { false } else { seen.push(a); true } }).map(move |m| format!("{n}.{m}"))
    });
    installed.iter().map(|n| n.to_string()).chain(modes).collect()
}
fn mode_number(mode: &str) -> Option<u32> {
    MODES.iter().position(|m| *m == mode).map(|i| i as u32)
}
fn known_ops(ops: &str) -> Option<&'static str> {
    let ops = ops.strip_prefix("scx_").unwrap_or(ops);
    NAMES
        .iter()
        .copied()
        .find(|n| ops == *n || ops.strip_prefix(n).is_some_and(|s| s.starts_with('_')))
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct Kernel {
    name: String,
    seq: u64,
}
fn read(p: &str) -> Option<String> {
    crate::read_trimmed(Path::new(p)).ok()
}
fn kernel() -> Result<Kernel, String> {
    let seq = || {
        read(SEQ)
            .and_then(|s| s.parse::<u64>().ok())
            .ok_or("sched_ext enable_seq unavailable")
    };
    let before = seq()?;
    let state = read(STATE).ok_or("sched_ext state unavailable")?;
    let name = match state.as_str() {
        "disabled" => "none".into(),
        "enabled" => read(OPS)
            .filter(|s| !s.is_empty())
            .ok_or("sched_ext ops unavailable")?,
        _ => return Err("sched_ext is transitioning or has unknown state".into()),
    };
    if seq()? != before || read(STATE).as_deref() != Some(state.as_str()) {
        return Err("sched_ext state changed during observation".into());
    }
    Ok(Kernel { name, seq: before })
}
pub fn current() -> Option<String> {
    let k = kernel().ok()?;
    Some(if k.name == "none" {
        k.name
    } else {
        known_ops(&k.name).unwrap_or("unknown").to_owned()
    })
}
pub fn health() -> Value {
    let mut v = match kernel() {
        Ok(k) => {
            json!({"state":if k.name=="none" {"disabled"} else {"enabled"}, "ops":if k.name=="none" {None} else {Some(k.name)}, "enable_seq":k.seq})
        }
        Err(e) => json!({"state":"unknown","error":e,"enable_seq":null}),
    };
    v["recovery_pending"] = json!(recovery_pending());
    v
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
enum Backend {
    Loader,
    Direct,
}
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Spec {
    backend: Backend,
    name: String,
    mode: String,
    args: Vec<String>,
}
impl Spec {
    fn none(backend: Backend) -> Self {
        Self {
            backend,
            name: "none".into(),
            mode: "auto".into(),
            args: vec![],
        }
    }
    fn encode(&self) -> String {
        format!(
            "scx1:{}",
            serde_json::to_string(self).expect("serializable scheduler")
        )
    }
    fn decode(raw: &str) -> Result<Self, String> {
        if raw.len() > 4096 {
            return Err("scheduler receipt too large".into());
        }
        let spec: Self = serde_json::from_str(
            raw.strip_prefix("scx1:")
                .ok_or("legacy scheduler baseline has no verified mode")?,
        )
        .map_err(|_| "invalid scheduler receipt")?;
        spec.validate()?;
        Ok(spec)
    }
    fn validate(&self) -> Result<(), String> {
        if mode_number(&self.mode).is_none()
            || (self.name != "none" && !NAMES.contains(&self.name.as_str()))
        {
            return Err("scheduler or mode not allowlisted".into());
        }
        if self.name == "none" && (self.mode != "auto" || !self.args.is_empty()) {
            return Err("disabled scheduler cannot have a mode".into());
        }
        if self.backend == Backend::Loader && !self.args.is_empty() {
            return Err("custom loader arguments cannot be restored safely".into());
        }
        if self.backend == Backend::Direct {
            validate_args(&self.name, &self.args)?;
            if self.mode != "auto" && self.args.is_empty() {
                return Err("direct mode has no verified arguments".into());
            }
        }
        Ok(())
    }
}

/// A small, explicit argument grammar. No path, shell, arbitrary flag, or
/// freeform preset text is accepted, even from a root-owned config.
fn validate_args(name: &str, args: &[String]) -> Result<(), String> {
    if args.len() > 24 {
        return Err("too many scheduler arguments".into());
    }
    let mut seen = std::collections::BTreeSet::new();
    let mut i = 0;
    while i < args.len() {
        let flag = args[i].as_str();
        if !seen.insert(flag) {
            return Err("duplicate scheduler flag".into());
        }
        let kind = match (name, flag) {
            ("lavd", "--autopilot" | "--powersave" | "--performance")
            | ("cosmos", "-w")
            | ("p2dq", "-f" | "-y" | "--keep-running") => 0,
            ("lavd", "--pinned-slice-us" | "--slice-min-us" | "--slice-max-us")
            | ("bpfland" | "flash" | "cosmos", "-s")
            | ("flash", "-I" | "-t")
            | ("tickless", "-f" | "-s") => 1,
            ("bpfland" | "flash" | "cosmos", "-m") => 2,
            ("p2dq", "--sched-mode") => 3,
            ("p2dq", "--task-slice") => 4,
            _ => return Err(format!("unsupported flag for scx_{name}")),
        };
        i += 1;
        if kind == 0 {
            continue;
        }
        let v = args.get(i).ok_or("missing scheduler flag value")?.as_str();
        let ok = match kind {
            1 => {
                v.len() <= 7
                    && v.bytes().all(|b| b.is_ascii_digit())
                    && v.parse::<u64>().is_ok_and(|n| (1..=1_000_000).contains(&n))
            }
            2 => matches!(v, "auto" | "all" | "performance" | "powersave"),
            3 => matches!(v, "default" | "performance" | "efficiency"),
            4 => matches!(v, "true" | "false"),
            _ => false,
        };
        if !ok {
            return Err("invalid scheduler flag value".into());
        }
        i += 1;
    }
    if name == "lavd"
        && ["--autopilot", "--powersave", "--performance"]
            .iter()
            .filter(|f| seen.contains(**f))
            .count()
            > 1
    {
        return Err("conflicting lavd mode flags".into());
    }
    Ok(())
}
fn builtin_args(name: &str, mode: &str) -> Vec<String> {
    let flags: &[&str] = match (name, mode) {
        // Conservative built-ins matching upstream scx_loader modes.
        ("lavd", "gaming" | "lowlatency") => &["--performance", "--pinned-slice-us", "500"],
        ("lavd", "powersave") => &["--powersave", "--pinned-slice-us", "500"],
        ("lavd", "server") => &[
            "--performance",
            "--slice-min-us",
            "3000",
            "--slice-max-us",
            "10000",
            "--pinned-slice-us",
            "3000",
        ],
        ("bpfland", "gaming") => &["-m", "all"],
        ("bpfland" | "flash", "lowlatency") | ("flash", "gaming") => &["-m", "performance"],
        ("bpfland", "powersave") => &["-s", "20000", "-m", "powersave"],
        ("flash", "powersave") => &["-m", "powersave", "-I", "100", "-t", "100"],
        ("bpfland" | "flash", "server") => &["-s", "20000"],
        _ => &[],
    };
    flags.iter().map(|s| s.to_string()).collect()
}
/// Only the two documented administrator config locations are used in the
/// direct backend. A malformed/untrusted first file is not silently ignored.
fn config_text() -> Result<Option<String>, String> {
    for p in ["/etc/scx_loader/config.toml", "/etc/scx_loader.toml"] {
        match std::fs::symlink_metadata(p) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => continue,
            Err(e) => return Err(format!("scheduler config: {e}")),
            Ok(_) => {
                if !crate::trusted_path(Path::new(p)) {
                    return Err("untrusted scheduler config".into());
                }
                return crate::read_root_file(p, 64 * 1024)
                    .map(Some)
                    .ok_or("unreadable scheduler config".into());
            }
        }
    }
    Ok(None)
}
fn resolve_args(config: Option<&str>, name: &str, mode: &str) -> Result<Vec<String>, String> {
    let mut args = builtin_args(name, mode);
    if let Some(raw) = config {
        let v: toml::Value = raw.parse().map_err(|_| "invalid scx_loader TOML")?;
        if let Some(entry) = v.get("scheds").and_then(|v| v.get(format!("scx_{name}"))) {
            if entry.get("path").is_some() {
                return Err("custom scheduler paths are not supported".into());
            }
            if let Some(list) = entry.get(format!("{mode}_mode")) {
                args = list
                    .as_array()
                    .ok_or("scheduler mode is not an argument array")?
                    .iter()
                    .map(|v| {
                        v.as_str()
                            .map(str::to_owned)
                            .ok_or("non-string scheduler argument")
                    })
                    .collect::<Result<_, _>>()?;
            }
        }
    }
    validate_args(name, &args)?;
    if mode != "auto" && args.is_empty() {
        return Err("mode is not configured for this scheduler".into());
    }
    Ok(args)
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct Loader {
    owner: String,
}
const DBUS_SERVICE: &str = "org.freedesktop.DBus";
const DBUS_PATH: &str = "/org/freedesktop/DBus";
const LOADER_PATH: &str = "/org/scx/Loader";
const IFACE: &str = "org.scx.Loader";
fn dbus(dest: &str, path: &str, method: &str, args: &[String]) -> Result<String, String> {
    let bin = trusted_bin("dbus-send").ok_or("trusted dbus-send unavailable")?;
    let mut av = vec![
        "--system".into(),
        "--print-reply".into(),
        "--reply-timeout=1500".into(),
        format!("--dest={dest}"),
        path.into(),
        method.into(),
    ];
    av.extend_from_slice(args);
    let r = crate::child_output::capture(&bin, &av, Duration::from_secs(2), 16 * 1024, 2048)
        .map_err(|_| "D-Bus execution failed")?;
    if !r.status.is_some_and(|s| s.success()) || r.stdout.incomplete || r.stderr.incomplete {
        return Err(format!("D-Bus {method}: reply unavailable or unsuccessful"));
    }
    let s = String::from_utf8(r.stdout.bytes).map_err(|_| "invalid D-Bus reply")?;
    let (header, body) = s.split_once('\n').ok_or("malformed D-Bus reply")?;
    if !header.starts_with("method return ") {
        return Err("unexpected D-Bus reply".into());
    }
    Ok(body.trim().to_owned())
}
fn string_value(s: &str) -> Option<&str> {
    let s = s.trim().strip_prefix("variant").unwrap_or(s).trim();
    let v = s
        .strip_prefix("string")?
        .trim()
        .strip_prefix('"')?
        .strip_suffix('"')?;
    (!v.contains(['"', '\\', '\n', '\r'])).then_some(v)
}
fn uint_value(s: &str) -> Option<u32> {
    let s = s.trim().strip_prefix("variant").unwrap_or(s).trim();
    s.strip_prefix("uint32")?.trim().parse().ok()
}
fn mode_args(reply: &str, mode: u32) -> Result<Vec<String>, String> {
    let invalid = || "malformed scheduler mode arguments reply".to_owned();
    let mut lines = reply.lines().map(str::trim);
    if lines.next() != Some("array [") {
        return Err(invalid());
    }
    let mut chosen = None;
    while let Some(line) = lines.next() {
        if line == "]" {
            return if lines.next().is_none() {
                chosen.ok_or_else(|| "mode not configured by loader".into())
            } else {
                Err(invalid())
            };
        }
        if line != "struct {" {
            return Err(invalid());
        }
        let n = lines.next().and_then(uint_value).ok_or_else(invalid)?;
        if lines.next() != Some("array [") {
            return Err(invalid());
        }
        let mut args = vec![];
        loop {
            let line = lines.next().ok_or_else(invalid)?;
            if line == "]" {
                break;
            }
            args.push(string_value(line).ok_or_else(invalid)?.to_owned());
        }
        if lines.next() != Some("}") {
            return Err(invalid());
        }
        if n == mode && chosen.replace(args).is_some() {
            return Err(invalid());
        }
    }
    Err(invalid())
}
fn unique_owner(s: &str) -> bool {
    s.len() <= 64
        && s.strip_prefix(':').is_some_and(|v| {
            v.contains('.')
                && v.split('.')
                    .all(|p| !p.is_empty() && p.bytes().all(|b| b.is_ascii_digit()))
        })
}
fn loader() -> Result<Option<Loader>, String> {
    match std::fs::metadata(BUS) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(_) => return Err("cannot establish system bus presence".into()),
        Ok(_) => {}
    }
    let a = [format!("string:{IFACE}")];
    let owned = dbus(
        DBUS_SERVICE,
        DBUS_PATH,
        "org.freedesktop.DBus.NameHasOwner",
        &a,
    )?;
    if owned == "boolean false" {
        return Ok(None);
    }
    if owned != "boolean true" {
        return Err("invalid loader ownership reply".into());
    }
    let owner = dbus(
        DBUS_SERVICE,
        DBUS_PATH,
        "org.freedesktop.DBus.GetNameOwner",
        &a,
    )?;
    let owner = string_value(&owner)
        .filter(|v| unique_owner(v))
        .ok_or("invalid loader owner")?;
    let uid = dbus(
        DBUS_SERVICE,
        DBUS_PATH,
        "org.freedesktop.DBus.GetConnectionUnixUser",
        &[format!("string:{owner}")],
    )?;
    if uint_value(&uid) != Some(0) {
        return Err("scheduler loader is not root-owned".into());
    }
    Ok(Some(Loader {
        owner: owner.into(),
    }))
}
impl Loader {
    fn property(&self, p: &str) -> Result<String, String> {
        dbus(
            &self.owner,
            LOADER_PATH,
            "org.freedesktop.DBus.Properties.Get",
            &[format!("string:{IFACE}"), format!("string:{p}")],
        )
    }
    fn status(&self, k: &Kernel) -> Result<Spec, String> {
        let raw = self.property("CurrentScheduler")?;
        let name = string_value(&raw).ok_or("unknown loader scheduler")?;
        if k.name == "none" {
            if name != "unknown" {
                return Err("loader and kernel disagree about disabled scheduler".into());
            }
            return Ok(Spec::none(Backend::Loader));
        }
        let n = name
            .strip_prefix("scx_")
            .filter(|n| NAMES.contains(n))
            .ok_or("external/unknown loader scheduler")?;
        if known_ops(&k.name) != Some(n) {
            return Err("loader and kernel scheduler disagree".into());
        }
        let num = uint_value(&self.property("SchedulerMode")?).ok_or("unknown loader mode")?;
        let mode = MODES.get(num as usize).ok_or("unknown loader mode")?;
        // A mode alone cannot undo StartSchedulerWithArgs. Older daemons
        // without this property fail closed for running schedulers.
        let args = self.property("CurrentSchedulerArgs")?;
        let a = args.trim().strip_prefix("variant").unwrap_or(&args).trim();
        if a.split_whitespace().collect::<Vec<_>>() != ["array", "[", "]"] {
            return Err("loader scheduler uses custom/unknown arguments; refusing takeover".into());
        }
        Ok(Spec {
            backend: Backend::Loader,
            name: n.into(),
            mode: (*mode).into(),
            args: vec![],
        })
    }
    fn preflight(&self, s: &Spec) -> Result<(), String> {
        if s.name == "none" {
            return Ok(());
        }
        let raw = self.property("SupportedSchedulers")?;
        if !raw
            .lines()
            .any(|l| string_value(l) == Some(format!("scx_{}", s.name).as_str()))
        {
            return Err("scheduler not offered by loader".into());
        }
        if s.mode != "auto" {
            let r = dbus(
                &self.owner,
                LOADER_PATH,
                &format!("{IFACE}.SchedulerModes"),
                &[format!("string:scx_{}", s.name)],
            )?;
            if !r.lines().any(|l| uint_value(l) == mode_number(&s.mode)) {
                return Err("mode not offered by loader".into());
            }
        }
        let r = dbus(
            &self.owner,
            LOADER_PATH,
            &format!("{IFACE}.SchedulerModeArgs"),
            &[format!("string:scx_{}", s.name)],
        )?;
        let args = mode_args(&r, mode_number(&s.mode).ok_or("unknown mode")?)?;
        validate_args(&s.name, &args)?;
        if s.mode != "auto" && args.is_empty() {
            return Err("loader mode has no arguments".into());
        }
        Ok(())
    }
    fn change(&self, from: &Spec, to: &Spec) -> Result<(), String> {
        let (m, a) = if to.name == "none" {
            ("StopScheduler", vec![])
        } else {
            (
                if from.name == "none" {
                    "StartScheduler"
                } else {
                    "SwitchScheduler"
                },
                vec![
                    format!("string:scx_{}", to.name),
                    format!("uint32:{}", mode_number(&to.mode).ok_or("unknown mode")?),
                ],
            )
        };
        dbus(&self.owner, LOADER_PATH, &format!("{IFACE}.{m}"), &a).map(|_| ())
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Owned {
    spec: Spec,
    pid: i32,
    start: u64,
    seq: u64,
    exe: PathBuf,
}
fn record() -> Option<Owned> {
    let s = crate::read_root_file(RECORD, 8192)?;
    serde_json::from_str(&s).ok()
}
fn identity(o: &Owned) -> bool {
    if o.pid <= 1
        || o.spec.backend != Backend::Direct
        || o.spec.name == "none"
        || o.spec.validate().is_err()
    {
        return false;
    }
    if crate::proc_start_time(o.pid) != Some(o.start)
        || binary(&o.spec.name).as_ref() != Some(&o.exe)
    {
        return false;
    }
    if std::fs::read_link(format!("/proc/{}/exe", o.pid))
        .ok()
        .as_ref()
        != Some(&o.exe)
    {
        return false;
    }
    let Ok(cmd) = std::fs::read(format!("/proc/{}/cmdline", o.pid)) else {
        return false;
    };
    let Some(cmd) = cmd.strip_suffix(&[0]) else {
        return false;
    };
    let argv: Vec<_> = cmd.split(|b| *b == 0).collect();
    argv.first()
        .is_some_and(|s| *s == o.exe.as_os_str().as_encoded_bytes())
        && argv
            .iter()
            .skip(1)
            .copied()
            .eq(o.spec.args.iter().map(|s| s.as_bytes()))
}
fn pidfd(o: &Owned) -> Result<OwnedFd, String> {
    if !identity(o) {
        return Err("scheduler process identity changed".into());
    }
    let fd = unsafe { libc::syscall(libc::SYS_pidfd_open, o.pid, 0) };
    if fd < 0 {
        return Err("cannot open scheduler pidfd".into());
    }
    let fd = unsafe { OwnedFd::from_raw_fd(fd as i32) };
    if !identity(o) {
        return Err("scheduler process identity changed".into());
    }
    Ok(fd)
}
fn exited(fd: &OwnedFd) -> bool {
    let mut p = libc::pollfd {
        fd: fd.as_raw_fd(),
        events: libc::POLLIN,
        revents: 0,
    };
    (unsafe { libc::poll(&mut p, 1, 0) }) == 1 && p.revents & libc::POLLIN != 0
}
fn signal(fd: &OwnedFd, s: i32) -> Result<(), String> {
    if unsafe {
        libc::syscall(
            libc::SYS_pidfd_send_signal,
            fd.as_raw_fd(),
            s,
            std::ptr::null::<libc::siginfo_t>(),
            0,
        )
    } < 0
    {
        Err("could not signal owned scheduler".into())
    } else {
        Ok(())
    }
}
#[derive(Debug, Clone, PartialEq, Eq)]
struct Observed {
    spec: Spec,
    kernel: Kernel,
    loader: Option<Loader>,
    owned: Option<Owned>,
}
fn observe() -> Result<Observed, String> {
    let k = kernel()?;
    let l = loader()?;
    let (spec, owned) = if let Some(l) = &l {
        (l.status(&k)?, None)
    } else if k.name == "none" {
        // A launched-but-not-attached scheduler may still attach. Do not
        // mistake that in-flight owned process for a free kernel.
        if record().is_some_and(|o| o.pid > 1 && crate::proc_start_time(o.pid) == Some(o.start)) {
            return Err("owned scheduler process still exists while disabled".into());
        }
        (Spec::none(Backend::Direct), None)
    } else {
        let o = record()
            .filter(|o| {
                o.seq == k.seq && known_ops(&k.name) == Some(o.spec.name.as_str()) && identity(o)
            })
            .ok_or("running direct scheduler is not owned/identifiable; refusing takeover")?;
        (o.spec.clone(), Some(o))
    };
    if kernel()? != k || loader()? != l {
        return Err("scheduler or loader changed during observation".into());
    }
    Ok(Observed {
        spec,
        kernel: k,
        loader: l,
        owned,
    })
}
fn wait_until(mut condition: impl FnMut() -> bool, timeout: Duration) -> bool {
    let end = Instant::now() + timeout;
    loop {
        if condition() {
            return true;
        }
        if Instant::now() >= end {
            return false;
        }
        std::thread::sleep(Duration::from_millis(100));
    }
}
fn stop_direct(o: &Owned) -> Result<(), String> {
    let fd = pidfd(o)?;
    if !kernel().is_ok_and(|k| k.seq == o.seq && known_ops(&k.name) == Some(o.spec.name.as_str())) {
        return Err("scheduler ownership changed before stop".into());
    }
    signal(&fd, libc::SIGINT)?;
    if !wait_until(
        || kernel().is_ok_and(|k| k.name == "none" && k.seq == o.seq) && exited(&fd),
        Duration::from_secs(5),
    ) {
        return Err("owned scheduler did not detach cleanly; recovery required".into());
    }
    std::fs::remove_file(RECORD).map_err(|e| format!("scheduler receipt removal: {e}"))?;
    Ok(())
}
fn start_direct(s: &Spec, k: &Kernel) -> Result<(), String> {
    let exe = binary(&s.name).ok_or("scheduler binary no longer trusted")?;
    if kernel()? != *k || k.name != "none" || loader()?.is_some() {
        return Err("scheduler acquired by another owner".into());
    }
    crate::secure_dir("/run/centurion")?;
    let seq = k
        .seq
        .checked_add(1)
        .ok_or("scheduler enable counter overflow")?;
    let mut cmd = Command::new(&exe);
    cmd.args(&s.args)
        .env_clear()
        .env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin")
        .env("LC_ALL", "C")
        .current_dir("/")
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    unsafe {
        cmd.pre_exec(|| {
            if libc::setsid() < 0 {
                return Err(std::io::Error::last_os_error());
            }
            Ok(())
        });
    }
    let mut child = cmd.spawn().map_err(|e| format!("scheduler spawn: {e}"))?;
    let pid = child.id() as i32;
    let result = (|| {
        let start = crate::proc_start_time(pid).ok_or("scheduler child start time unavailable")?;
        let o = Owned {
            spec: s.clone(),
            pid,
            start,
            seq,
            exe,
        };
        crate::write_root_file(RECORD, &serde_json::to_vec(&o).map_err(|e| e.to_string())?)?;
        if !wait_until(
            || {
                kernel().is_ok_and(|k| k.seq == seq && known_ops(&k.name) == Some(s.name.as_str()))
                    && identity(&o)
            },
            Duration::from_secs(5),
        ) {
            return Err("requested scheduler did not attach with the expected identity".into());
        }
        Ok(())
    })();
    if result.is_err() {
        // The unreaped direct child is ours, not a PID from arbitrary process scanning.
        crate::kill_reap(&mut child);
        if child.try_wait().is_ok_and(|s| s.is_some()) {
            let _ = std::fs::remove_file(RECORD);
        }
    }
    result
}

/// A pure transaction driver shared by live and fake engines. Unknown
/// observation/transport outcomes never authorize a second blind command.
trait Engine {
    fn observe(&self) -> Result<Observed, String>;
    fn preflight(&self, at: &Observed, target: &Spec) -> Result<(), String>;
    fn change(&self, at: &Observed, target: &Spec) -> Result<(), String>;
    fn wait(&self, target: &Spec, owner: &Option<Loader>) -> Result<Observed, String>;
}
struct Live;
impl Engine for Live {
    fn observe(&self) -> Result<Observed, String> {
        observe()
    }
    fn preflight(&self, at: &Observed, target: &Spec) -> Result<(), String> {
        target.validate()?;
        if at.spec.backend != target.backend {
            return Err("scheduler backend changed; cannot restore safely".into());
        }
        for s in [&at.spec, target] {
            if s.name != "none" && binary(&s.name).is_none() {
                return Err(format!("scx_{} is missing or untrusted", s.name));
            }
            if let Some(l) = &at.loader {
                l.preflight(s)?;
            }
        }
        Ok(())
    }
    fn change(&self, at: &Observed, target: &Spec) -> Result<(), String> {
        if observe()? != *at {
            return Err("scheduler changed after preflight".into());
        }
        // Persist uncertainty *before* the first command. A helper crash or
        // generic preset rollback must not authorize a blind second switch.
        crate::secure_dir("/run/centurion")?;
        crate::write_root_file(
            RECOVERY,
            &serde_json::to_vec(
                &json!({"previous":at.spec,"target":target,"enable_seq":at.kernel.seq}),
            )
            .map_err(|e| e.to_string())?,
        )?;
        if let Some(l) = &at.loader {
            return l.change(&at.spec, target);
        }
        if let Some(o) = &at.owned {
            stop_direct(o)?;
        }
        if target.name == "none" {
            return Ok(());
        }
        let k = kernel()?;
        if k.seq != at.kernel.seq {
            return Err("another scheduler attached during switch".into());
        }
        start_direct(target, &k)
    }
    fn wait(&self, target: &Spec, owner: &Option<Loader>) -> Result<Observed, String> {
        let mut got = None;
        if wait_until(
            || {
                if let Ok(o) = observe() {
                    if o.spec == *target && o.loader == *owner {
                        got = Some(o);
                        return true;
                    }
                }
                false
            },
            Duration::from_secs(5),
        ) {
            got.ok_or("scheduler readback missing".into())
        } else {
            Err("scheduler/mode readback did not match".into())
        }
    }
}
/// Proof that the loader scheduler attached right now is the instance a
/// verified Centurion transition started: same loader connection (unique bus
/// names are never reused), same spec and an unchanged kernel enable_seq, so
/// no other start, switch or mode change happened since.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct LoaderOwned {
    spec: Spec,
    owner: String,
    seq: u64,
}
fn loader_receipt(actual: &Observed) -> Option<LoaderOwned> {
    let l = actual.loader.as_ref()?;
    (actual.spec.backend == Backend::Loader && actual.spec.name != "none").then(|| LoaderOwned {
        spec: actual.spec.clone(),
        owner: l.owner.clone(),
        seq: actual.kernel.seq,
    })
}
fn loader_record() -> Option<LoaderOwned> {
    let s = crate::read_root_file(LOADER_RECORD, 8192)?;
    serde_json::from_str(&s).ok()
}
fn centurion_owned(at: &Observed, receipt: Option<&LoaderOwned>) -> bool {
    at.owned.is_some()
        || receipt.is_some_and(|r| {
            at.loader.as_ref().is_some_and(|l| l.owner == r.owner)
                && at.spec == r.spec
                && at.kernel.seq == r.seq
                && at.spec.name != "none"
        })
}
fn restorable(at: &Observed, original: &str, receipt: Option<&LoaderOwned>) -> bool {
    centurion_owned(at, receipt)
        && Spec::decode(original).is_ok_and(|s| s.name == "none" && s.backend == at.spec.backend)
}
fn verified(old: &Observed, target: &Spec, actual: &Observed) -> bool {
    actual.spec == *target
        && actual.loader == old.loader
        && old.kernel.seq.checked_add(u64::from(target.name != "none")) == Some(actual.kernel.seq)
}
/// What a transition that failed left running.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Left {
    Retained,
    Restored,
    Unknown,
}
#[derive(Debug)]
struct Failed {
    message: String,
    left: Left,
}
impl From<String> for Failed {
    fn from(message: String) -> Self {
        Failed { message, left: Left::Unknown }
    }
}
/// The outcome is certain, so the recovery record has done its work.
fn settled(result: &Result<Option<Observed>, Failed>) -> bool {
    !matches!(result, Err(Failed { left: Left::Unknown, .. }))
}
/// `Ok(Some(actual))` is a verified change; `Ok(None)` means the target was
/// already in place and nothing was commanded.
fn transition(e: &impl Engine, target: &Spec) -> Result<Option<Observed>, Failed> {
    let old = e.observe()?;
    e.preflight(&old, target)?;
    if old.spec == *target {
        return Ok(None);
    }
    let command = e.change(&old, target);
    if command.is_ok() {
        if let Ok(actual) = e.wait(target, &old.loader) {
            if verified(&old, target, &actual) {
                return Ok(Some(actual));
            }
        }
    }
    // Do not overwrite a third-party scheduler, or issue another DBus
    // command after an ambiguous transport error (it may still be in flight).
    let detail = command
        .as_ref()
        .err()
        .map(String::as_str)
        .unwrap_or("scheduler readback mismatch");
    if old.spec.backend == Backend::Loader && command.is_err() {
        return Err(format!("{detail}; loader outcome unknown, recovery pending").into());
    }
    let actual = e
        .observe()
        .map_err(|_| format!("{detail}; scheduler ownership unknown, recovery pending"))?;
    if actual == old {
        return Err(Failed { message: format!("{detail}; previous scheduler retained"), left: Left::Retained });
    }
    if actual.loader == old.loader
        && actual.spec == Spec::none(old.spec.backend)
        && actual.kernel.seq <= old.kernel.seq.saturating_add(1)
        && e.preflight(&actual, &old.spec).is_ok()
        && e.change(&actual, &old.spec).is_ok()
        && e.wait(&old.spec, &old.loader)
            .is_ok_and(|o| verified(&actual, &old.spec, &o))
    {
        return Err(Failed { message: format!("{detail}; previous scheduler and mode restored"), left: Left::Restored });
    }
    Err(format!("{detail}; previous scheduler not verified, recovery pending").into())
}
pub fn baseline() -> Option<String> {
    recovery_gate().ok()?;
    observe().ok().map(|o| o.spec.encode())
}
pub fn current_mode() -> Option<String> {
    if recovery_pending() {
        return None;
    }
    if let Ok(o) = observe() {
        return (o.spec.name != "none").then_some(o.spec.mode);
    }
    if unsafe { libc::geteuid() } == 0 || loader().ok()?.is_some() {
        return None;
    }
    let k = kernel().ok()?;
    let o = record()?;
    (o.spec.backend == Backend::Direct
        && o.spec.validate().is_ok()
        && k.name != "none"
        && known_ops(&k.name) == Some(o.spec.name.as_str())
        && o.seq == k.seq
        && crate::proc_start_time(o.pid) == Some(o.start)
        && kernel().ok()? == k)
        .then_some(o.spec.mode)
}
pub fn plan(value: &str) -> Result<String, String> {
    recovery_gate()?;
    let at = observe()?;
    let (name, mode) = request(value)?;
    let mode = mode.unwrap_or(if name == at.spec.name {
        at.spec.mode.as_str()
    } else {
        "auto"
    });
    let s = if name == "none" {
        Spec::none(at.spec.backend)
    } else {
        let args = if at.spec.backend == Backend::Direct {
            resolve_args(config_text()?.as_deref(), name, mode)?
        } else {
            vec![]
        };
        Spec {
            backend: at.spec.backend,
            name: name.into(),
            mode: mode.into(),
            args,
        }
    };
    Live.preflight(&at, &s)?;
    Ok(s.encode())
}
pub fn write(value: &str) -> Result<(), String> {
    if unsafe { libc::geteuid() } != 0 {
        return Err("scheduler writes require administrator authorization".into());
    }
    recovery_gate()?;
    let target = if value == "none" {
        Spec::none(observe()?.spec.backend)
    } else {
        Spec::decode(value)?
    };
    let result = transition(&Live, &target);
    // Ownership proof for a later scene unwind. Only a verified change of ours
    // creates it; a stale one can never match a newer enable_seq. A failed
    // receipt write only loses the unwind (fail-closed), not the transition.
    if let Ok(Some(actual)) = &result {
        let saved = loader_receipt(actual).is_some_and(|r| {
            serde_json::to_vec(&r).is_ok_and(|b| crate::write_root_file(LOADER_RECORD, &b).is_ok())
        });
        if !saved {
            let _ = std::fs::remove_file(LOADER_RECORD);
        }
    }
    if recovery_pending() && settled(&result) {
        std::fs::remove_file(RECOVERY)
            .map_err(|e| format!("sched_ext recovery receipt removal: {e}"))?;
    }
    result.map(|_| ()).map_err(|e| e.message)
}
pub fn same(orig: &str, data: &str) -> bool {
    if orig == data {
        return true;
    }
    matches!((Spec::decode(orig).ok(),data),(Some(s),"none") if s.name=="none")
}
pub fn request(v: &str) -> Result<(&str, Option<&str>), String> {
    let (name, mode) = match v.split_once('.') {
        Some((n, m)) => (n, Some(m)),
        None => (v, None),
    };
    if !(name == "none" || NAMES.contains(&name))
        || mode.is_some_and(|m| mode_number(m).is_none())
        || (name == "none" && mode.is_some_and(|m| m != "auto"))
    {
        return Err("scheduler or mode not allowlisted".into());
    }
    Ok((name, mode))
}
/// Convert the two UI/preset rows into one transaction before any baseline
/// capture, obsolete-key restore or write. Standalone mode is meaningful
/// only for a known current scheduler.
pub fn combine(
    values: &Map<String, Value>,
    current: Option<&str>,
) -> Result<Map<String, Value>, String> {
    let mut out = values.clone();
    let Some(mode) = values.get("sched.ext_mode") else {
        return Ok(out);
    };
    let mode = mode
        .as_str()
        .filter(|m| mode_number(m).is_some())
        .ok_or("invalid scheduler mode")?;
    let raw = match values.get("sched.ext") {
        Some(v) => v.as_str().ok_or("invalid scheduler")?,
        None => current.ok_or("current scheduler unknown")?,
    };
    let (name, existing) = request(raw)?;
    if existing.is_some_and(|m| m != mode) {
        return Err("conflicting scheduler mode selections".into());
    }
    if name == "none" && mode != "auto" {
        return Err("select an active scheduler for this mode".into());
    }
    out.remove("sched.ext_mode");
    out.insert(
        "sched.ext".into(),
        json!(if name == "none" {
            "none".into()
        } else {
            format!("{name}.{mode}")
        }),
    );
    Ok(out)
}
pub fn fair_key(k: &str) -> bool {
    k == "kernel.sched_bore"
        || k.starts_with("kernel.sched_burst_")
        || k.starts_with("sched.feat_")
        || matches!(
            k,
            "sched.base_slice_ns"
                | "sched.min_base_slice_ns"
                | "sched.migration_cost_ns"
                | "sched.nr_migrate"
                | "sched.cgroup_mode"
                | "sched.itmt"
        )
        || k.starts_with("sched.llc_")
        || k.starts_with("kernel.infinity_")
        || k == "launch.slice_us"
}
/// A Centurion-owned scheduler (direct process record, or a loader receipt
/// from our own verified start) may be unwound to a recorded disabled baseline.
pub fn can_restore_disabled(original: &str) -> bool {
    if recovery_pending() { return false; }
    let Ok(at) = observe() else { return false; };
    restorable(&at, original, loader_record().as_ref())
}

pub fn active() -> bool {
    recovery_pending() || (Path::new(STATE).exists() && read(STATE).as_deref() != Some("disabled"))
}
pub fn conflict(values: &Map<String, Value>, currently_active: bool) -> Option<String> {
    let requested = values
        .get("sched.ext")
        .and_then(Value::as_str)
        .and_then(|s| request(s).ok())
        .map(|(n, _)| n != "none");
    if requested.unwrap_or(currently_active) && values.keys().any(|k| fair_key(k)) {
        Some("sched_ext and fair-class (EEVDF/BORE) settings cannot be applied together".into())
    } else {
        None
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::{Cell, RefCell};
    #[test]
    fn a_calibration_tries_every_scheduler_and_the_modes_that_differ() {
        let t = trials(&["lavd", "rusty", "bpfland"]);
        assert_eq!(t[..3], ["lavd", "rusty", "bpfland"], "the schedulers first");
        assert_eq!(t[3..], ["lavd.gaming", "lavd.powersave", "lavd.server", "bpfland.gaming", "bpfland.powersave", "bpfland.lowlatency", "bpfland.server"]);
        for v in &t { assert!(request(v).is_ok(), "{v}"); }
        assert!(trials(&[]).is_empty());
    }
    fn spec(b: Backend, n: &str, m: &str) -> Spec {
        Spec {
            backend: b,
            name: n.into(),
            mode: m.into(),
            args: if b == Backend::Direct {
                builtin_args(n, m)
            } else {
                vec![]
            },
        }
    }
    fn obs(s: Spec, seq: u64) -> Observed {
        Observed {
            kernel: Kernel {
                name: s.name.clone(),
                seq,
            },
            loader: (s.backend == Backend::Loader).then(|| Loader {
                owner: ":1.7".into(),
            }),
            spec: s,
            owned: None,
        }
    }
    struct Fake {
        state: RefCell<Observed>,
        calls: RefCell<Vec<Spec>>,
        reject: Cell<bool>,
        fail: Cell<bool>,
        foreign: Cell<bool>,
        ignored: Cell<bool>,
    }
    impl Engine for Fake {
        fn observe(&self) -> Result<Observed, String> {
            Ok(self.state.borrow().clone())
        }
        fn preflight(&self, at: &Observed, t: &Spec) -> Result<(), String> {
            if self.reject.get() || at.spec.backend != t.backend {
                Err("refused".into())
            } else {
                t.validate()
            }
        }
        fn change(&self, at: &Observed, t: &Spec) -> Result<(), String> {
            self.calls.borrow_mut().push(t.clone());
            if self.ignored.get() {
                return Err("not taken".into());
            }
            if self.fail.replace(false) {
                let s = if self.foreign.get() {
                    spec(at.spec.backend, "rusty", "auto")
                } else {
                    Spec::none(at.spec.backend)
                };
                *self.state.borrow_mut() = obs(s, at.kernel.seq + 1);
                return Err("attach failed".into());
            }
            *self.state.borrow_mut() = obs(t.clone(), at.kernel.seq + u64::from(t.name != "none"));
            Ok(())
        }
        fn wait(&self, t: &Spec, l: &Option<Loader>) -> Result<Observed, String> {
            let o = self.observe()?;
            if o.spec == *t && o.loader == *l {
                Ok(o)
            } else {
                Err("mismatch".into())
            }
        }
    }
    fn fake(b: Backend) -> Fake {
        Fake {
            state: RefCell::new(obs(spec(b, "lavd", "gaming"), 7)),
            calls: RefCell::new(vec![]),
            reject: Cell::new(false),
            fail: Cell::new(false),
            foreign: Cell::new(false),
            ignored: Cell::new(false),
        }
    }
    #[test]
    fn only_a_certain_outcome_ends_the_recovery_record() {
        let run = |b, set: fn(&Fake)| {
            let f = fake(b);
            set(&f);
            transition(&f, &spec(b, "bpfland", "auto"))
        };
        for (backend, set, left, end) in [
            (Backend::Direct, (|f| f.ignored.set(true)) as fn(&Fake), Left::Retained, "previous scheduler retained"),
            (Backend::Direct, |f| f.fail.set(true), Left::Restored, "previous scheduler and mode restored"),
            (Backend::Direct, |f| { f.fail.set(true); f.foreign.set(true); }, Left::Unknown, "previous scheduler not verified, recovery pending"),
            (Backend::Loader, |f| f.fail.set(true), Left::Unknown, "loader outcome unknown, recovery pending"),
            (Backend::Direct, |f| f.reject.set(true), Left::Unknown, "refused"),
        ] {
            let r = run(backend, set);
            assert_eq!(settled(&r), left != Left::Unknown, "{end}");
            let e = r.unwrap_err();
            assert!(e.message.ends_with(end), "{}", e.message);
            assert_eq!(e.left, left, "{end}");
        }
        assert!(settled(&run(Backend::Direct, |_| {})));
    }
    #[test]
    fn exact_scheduler_and_mode_roundtrip() {
        for b in [Backend::Loader, Backend::Direct] {
            let f = fake(b);
            let baseline = f.observe().unwrap().spec.encode();
            let t = spec(b, "bpfland", "powersave");
            transition(&f, &t).unwrap();
            assert_eq!(f.observe().unwrap().spec, t);
            transition(&f, &Spec::decode(&baseline).unwrap()).unwrap();
            assert_eq!(f.observe().unwrap().spec.mode, "gaming");
        }
    }
    #[test]
    fn no_restart_for_same_spec_and_readback_generation_must_match() {
        let f = fake(Backend::Loader);
        let old = f.observe().unwrap();
        transition(&f, &old.spec).unwrap();
        assert!(f.calls.borrow().is_empty());
        let target = spec(Backend::Loader, "bpfland", "gaming");
        assert!(verified(&old, &target, &obs(target.clone(), 8)));
        assert!(!verified(&old, &target, &obs(target.clone(), 9)));
        assert!(!verified(&old, &target, &obs(target.clone(), 7)));
        assert!(verified(
            &old,
            &Spec::none(Backend::Loader),
            &obs(Spec::none(Backend::Loader), 7)
        ));
    }
    #[test]
    fn preflight_failure_does_not_stop_previous() {
        let f = fake(Backend::Direct);
        f.reject.set(true);
        assert!(transition(&f, &spec(Backend::Direct, "bpfland", "gaming")).is_err());
        assert!(f.calls.borrow().is_empty());
    }
    #[test]
    fn direct_failed_attach_restores_and_foreign_state_is_not_overwritten() {
        let f = fake(Backend::Direct);
        f.fail.set(true);
        assert!(transition(&f, &spec(Backend::Direct, "bpfland", "gaming"))
            .unwrap_err()
            .message
            .contains("restored"));
        assert_eq!(f.observe().unwrap().spec.name, "lavd");
        assert_eq!(f.calls.borrow().len(), 2);
        let f = fake(Backend::Direct);
        f.fail.set(true);
        f.foreign.set(true);
        assert!(transition(&f, &spec(Backend::Direct, "bpfland", "gaming")).is_err());
        assert_eq!(f.calls.borrow().len(), 1);
    }
    #[test]
    fn loader_failure_is_not_followed_by_direct_or_blind_command() {
        let f = fake(Backend::Loader);
        f.fail.set(true);
        assert!(transition(&f, &spec(Backend::Loader, "bpfland", "auto")).is_err());
        assert_eq!(f.calls.borrow().len(), 1);
    }
    #[test]
    fn safe_options_and_config() {
        assert!(request("../../bin/sh").is_err());
        assert!(request("chaos").is_err());
        assert!(request("lavd.gaming;sh").is_err());
        assert!(binary("sh").is_none());
        assert_eq!(resolve_args(Some("[scheds.scx_lavd]\ngaming_mode=[\"--performance\", \"--pinned-slice-us\", \"700\"]"),"lavd","gaming").unwrap().last().unwrap(),"700");
        assert!(resolve_args(
            Some("[scheds.scx_lavd]\ngaming_mode=[\"--config\", \"/tmp/x\"]"),
            "lavd",
            "gaming"
        )
        .is_err());
        assert!(resolve_args(Some("[scheds.scx_lavd]\npath=\"/tmp/x\""), "lavd", "auto").is_err());
        assert!(resolve_args(Some("[invalid"), "lavd", "auto").is_err());
        assert!(resolve_args(None, "rusty", "gaming").is_err());
    }
    #[test]
    fn combine_and_fair_exclusion() {
        let v = json!({"sched.ext":"lavd","sched.ext_mode":"gaming","vm.swappiness":"10"});
        let m = combine(v.as_object().unwrap(), None).unwrap();
        assert_eq!(m["sched.ext"], "lavd.gaming");
        assert!(!m.contains_key("sched.ext_mode"));
        assert!(combine(
            json!({"sched.ext_mode":"gaming"}).as_object().unwrap(),
            Some("none")
        )
        .is_err());
        assert!(conflict(
            json!({"sched.ext":"lavd.gaming","kernel.sched_bore":"1"})
                .as_object()
                .unwrap(),
            false
        )
        .is_some());
        assert!(conflict(
            json!({"sched.ext":"none","kernel.sched_bore":"1"})
                .as_object()
                .unwrap(),
            true
        )
        .is_none());
    }
    #[test]
    fn dbus_wire_parsing() {
        assert_eq!(
            string_value("variant       string \"scx_lavd\""),
            Some("scx_lavd")
        );
        assert_eq!(uint_value("variant uint32 3"), Some(3));
        assert_eq!(mode_number("lowlatency"), Some(3));
        let args = "array [
 struct {
 uint32 0
 array [
 ]
 }
 struct {
 uint32 1
 array [
 string \"--performance\"
 ]
 }
 ]";
        assert_eq!(mode_args(args, 1).unwrap(), vec!["--performance"]);
        assert!(mode_args(args, 2).is_err());
        assert!(mode_args("array [", 0).is_err());
        assert!(unique_owner(":1.23"));
        assert!(!unique_owner("org.scx.Loader"));
        assert_eq!(known_ops("lavd_1.2"), Some("lavd"));
        assert!(known_ops("chaos_1").is_none());
    }
    #[test]
    fn loader_receipt_only_from_a_verified_change_to_a_running_scheduler() {
        let f = fake(Backend::Loader);
        let target = spec(Backend::Loader, "bpfland", "gaming");
        let actual = transition(&f, &target).unwrap().expect("verified change");
        let r = loader_receipt(&actual).unwrap();
        assert_eq!((r.spec, r.owner.as_str(), r.seq), (target.clone(), ":1.7", 8));
        // Already in place: nothing commanded, so no new ownership claim.
        assert!(transition(&f, &target).unwrap().is_none());
        // Stopping or a direct backend never yields a loader receipt.
        let stopped = transition(&f, &Spec::none(Backend::Loader)).unwrap().unwrap();
        assert!(loader_receipt(&stopped).is_none());
        let d = fake(Backend::Direct);
        let actual = transition(&d, &spec(Backend::Direct, "bpfland", "gaming")).unwrap().unwrap();
        assert!(loader_receipt(&actual).is_none());
        // Failed / foreign outcome: no Ok(Some), hence no receipt.
        let f = fake(Backend::Loader);
        f.fail.set(true);
        f.foreign.set(true);
        assert!(transition(&f, &target).is_err());
    }
    #[test]
    fn scene_unwind_requires_centurion_ownership_of_loader_scheduler() {
        let none = Spec::none(Backend::Loader).encode();
        let at = obs(spec(Backend::Loader, "lavd", "gaming"), 9);
        let ours = loader_receipt(&at).unwrap();
        assert!(restorable(&at, &none, Some(&ours)));
        // "none" from an old/plain baseline is not an encoded disabled spec.
        assert!(!restorable(&at, "none", Some(&ours)));
        // Started outside Centurion (scxctl, loader default): no receipt.
        assert!(!restorable(&at, &none, None));
        // Restarted/switched since ours: enable_seq moved on.
        let mut moved = at.clone();
        moved.kernel.seq = 10;
        assert!(!restorable(&moved, &none, Some(&ours)));
        // Same scheduler, different mode from someone else.
        let mut mode = obs(spec(Backend::Loader, "lavd", "powersave"), 9);
        assert!(!restorable(&mode, &none, Some(&ours)));
        mode.spec.mode = "gaming".into();
        assert!(restorable(&mode, &none, Some(&ours)));
        // Loader daemon restarted: new unique bus name.
        let mut other = at.clone();
        other.loader = Some(Loader { owner: ":1.99".into() });
        assert!(!restorable(&other, &none, Some(&ours)));
        // Original was an active scheduler, or of the other backend.
        assert!(!restorable(&at, &spec(Backend::Loader, "rusty", "auto").encode(), Some(&ours)));
        assert!(!restorable(&at, &Spec::none(Backend::Direct).encode(), Some(&ours)));
        // A receipt never vouches for a disabled or direct observation.
        let off = obs(Spec::none(Backend::Loader), 9);
        let fake_receipt = LoaderOwned { spec: off.spec.clone(), owner: ":1.7".into(), seq: 9 };
        assert!(!restorable(&off, &none, Some(&fake_receipt)));
        let direct = obs(spec(Backend::Direct, "lavd", "gaming"), 9);
        assert!(!restorable(&direct, &Spec::none(Backend::Direct).encode(), Some(&ours)));
        // Direct ownership keeps its existing process-identity proof.
        let mut owned = direct.clone();
        owned.owned = Some(Owned { spec: direct.spec.clone(), pid: 4242, start: 1, seq: 9, exe: "/usr/bin/scx_lavd".into() });
        assert!(restorable(&owned, &Spec::none(Backend::Direct).encode(), None));
    }
}
