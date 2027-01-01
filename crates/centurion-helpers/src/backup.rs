//! Backup engine behind Health → Backup (backup-helper).
//!
//! Two kinds of archive:
//!
//! * System image — the whole root file system through
//!   `tar --acls --xattrs --xattrs-include='*' -cpf - / | <compressor>`,
//!   written as `backup-YYYY-MM-DD.tar.<ext>` (0600 root: it holds /etc/shadow),
//!   and the matching restore `<decompressor> | tar … -xpf - -C <target>`.
//!   Root only; progress lines are streamed while it runs.
//!
//! * Centurion configuration — everything Centurion has stored (user
//!   config, root-owned presets/boot profiles/NVIDIA curves/calibration) plus an
//!   optional "system profile" (package manager configuration — Portage, pacman, apt, dnf, zypper, xbps,
//!   apk —, kernel/initramfs config, fstab, boot/module/sysctl configuration, package lists; see
//!   `distro`), as one small dated
//!   `centurion-config-YYYY-MM-DD_HHMMSS.tar.gz`. Made unprivileged from readable files.
//!   Restore: the user part unprivileged; the root part through a whitelist,
//!   every file re-created root:root 0644 (owner/mode in the archive are never
//!   trusted). The system profile is reference material and is never restored.
//!
//! Cancel: the GUI closes our stdin; the children (own process groups) are
//! terminated and the partial archive is removed.
//!
//! Encryption (optional): the image goes through age, to a public key (`age -r <age1…>`) or with a
//! passphrase (`age -p`). Secrets arrive in the request on stdin and never touch a disk: a secret key is
//! handed to age through a pipe (`-i /dev/fd/3`), a passphrase is typed into age's own prompt on a
//! private pseudo-terminal (age reads passphrases only from a terminal). Both are wiped when dropped.
//!
//! Increments (optional): every image has a snapshot (`<image>.snar`, GNU tar's listed-incremental;
//! for an encrypted image a private root-only copy under /var/lib/centurion/backup-snar, so the
//! list of every path on the system does not travel next to the ciphertext). An increment is one
//! level above the image it continues and keeps its chain's encryption; retention keeps whole chains,
//! and a restore unpacks the full image and then each increment in order. tar's own incremental
//! extraction is NOT used: it deletes everything in an archived directory that was not there at
//! backup time — new users under /home, the disks mounted under /mnt (the backup disk itself).
//! `ChainRestore` applies the recorded renames and deletes only what the chain itself restored.
//!
//! config_diff: what changed between two configuration archives, or one and the live configuration
//! (read only).

use crate::tarscan;
use serde_json::{json, Value};
use std::collections::{BTreeMap, HashSet, VecDeque};
use std::fs::{self, File};
use std::hash::{BuildHasher, Hasher};
use std::io::{BufRead, BufReader, Read, Write};
use std::os::fd::{FromRawFd, OwnedFd, RawFd};
use std::os::unix::ffi::{OsStrExt, OsStringExt};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt};
use std::os::unix::io::AsRawFd;
use std::os::unix::process::{CommandExt, ExitStatusExt};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitStatus, Stdio};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime};

// The default exclude list of the system image is per distribution: `distro::image_excludes`. `/x/*`
// rather than `/x`: the (empty) mount points stay in the archive, so a restore onto a fresh file system
// still has /proc, /sys, /dev, /run and /tmp to mount on.
pub const HOME_EXCLUDE: &str = "/home/*";
/// Mount points created in the restore target when the archive lacks them
/// (archives made with plain `--exclude=/proc`): (path, mode).
pub(crate) const MOUNT_POINTS: &[(&str, u32)] = &[("proc", 0o755), ("sys", 0o755), ("dev", 0o755), ("run", 0o755),
    ("tmp", 0o1777), ("var/tmp", 0o1777), ("mnt", 0o755), ("media", 0o755), ("home", 0o755)];

pub const CONFIG_FORMAT: &str = "centurion-config-backup";
const MANIFEST: &str = "Centurion-BACKUP.json";
/// Root-owned Centurion state saved in a configuration backup (relative to /).
const SYS_CENTURION: &[&str] = &["etc/centurion", NVCURVE, "var/lib/centurion", NVIDIA_CONF];
const SYS_CENTURION_LOGS: &[&str] = &["var/log/centurion"];
/// /etc/centurion files a restore may write (everything the helpers keep there); anything else in an archive is skipped.
pub(crate) const ETC_RESTORE: &[&str] = &["tune-boot.json", "intel-uv-boot.json", "netguard.json", "wakeup.json", "dgpu-awake", "wireless-pm-lock"];
/// /var/lib/centurion files worth restoring; the rest (boot guard
/// state, boot-default snapshot, pending GPU mode) belongs to the boot it was made in.
pub(crate) const VARLIB_RESTORE: &[&str] = &["signature.json", "calibration.json", "outcomes.json", "io-probe.json", "wmae-verified.json"];
/// The directories whose files a root restore installs, in this order, relative to /: these names, or with None any
/// file with a safe name.
const ROOT_RESTORE: &[(&str, Option<&[&str]>)] = &[("etc/centurion", Some(ETC_RESTORE)), ("etc/centurion/presets", None),
    (NVCURVE, Some(&["config.json"])), ("etc/nvcurve/profiles", None), ("var/lib/centurion", Some(VARLIB_RESTORE))];
const NVCURVE: &str = "etc/nvcurve";
/// Read for its managed options, never copied.
const NVIDIA_CONF: &str = "etc/modprobe.d/zz-centurion-nvidia.conf";

/// Whether config_restore_root takes this file of the archive's system section (path relative to /).
fn restorable(path: &str) -> bool {
    path == NVIDIA_CONF || ROOT_RESTORE.iter().any(|(dir, only)| {
        path.strip_prefix(dir).and_then(|p| p.strip_prefix('/')).is_some_and(|name| match only {
            Some(names) => names.contains(&name),
            None => !name.contains('/') && safe_name(std::ffi::OsStr::new(name)).is_some(),
        })
    })
}
// "System profile": how this installation is put together, reference only — `distro::PROFILE_COMMON` plus
// `distro::profile_paths(family)`. Left out: `distro::PROFILE_SKIP` (Portage's / pacman's GnuPG homes, which
// hold private keys and agent sockets, and repository credentials).
const MAX_FILE: u64 = 32 << 20;       // one staged file
const MAX_STAGE: u64 = 256 << 20;     // a whole configuration backup
const MAX_ROOT_FILE: u64 = 16 << 20;  // one root file on restore

// ── cancel / children ───────────────────────────────────────────────────────

static CANCEL: AtomicBool = AtomicBool::new(false);
static PGIDS: Mutex<Vec<i32>> = Mutex::new(Vec::new());

fn kill_all(sig: libc::c_int) {
    for &p in PGIDS.lock().unwrap_or_else(|e| e.into_inner()).iter() { unsafe { libc::kill(-p, sig); } }
}
/// A stage could not be started: end the ones that run.
fn kill_and_wait(kids: &mut [Child]) {
    kill_all(libc::SIGKILL);
    for k in kids { let _ = k.wait(); }
}
fn cancelled() -> bool { CANCEL.load(Ordering::Relaxed) }

/// After the request line: anything else on stdin is ignored, EOF cancels.
pub fn cancel_on_stdin_eof() {
    std::thread::spawn(|| {
        let mut b = [0u8; 256];
        while matches!(std::io::stdin().read(&mut b), Ok(n) if n > 0) {}
        CANCEL.store(true, Ordering::Relaxed);
        kill_all(libc::SIGTERM);
    });
}

fn is_root() -> bool { unsafe { libc::geteuid() == 0 } }

/// tar / compressors from the system directories only. As root the binary and
/// every directory above it must be root-owned and not group/other-writable.
fn tool(name: &str) -> Option<PathBuf> {
    ["/usr/bin", "/bin", "/usr/sbin", "/sbin"].iter().map(|d| Path::new(d).join(name))
        .find(|p| if is_root() { crate::trusted_path(p) } else { p.is_file() })
}

/// The name and environment every child gets.
fn bare_command(path: &Path) -> Command {
    let mut c = Command::new(path);
    // argv[0] = bare name: tar prefixes its messages with it ("tar: …"), which is
    // how the readers tell messages from member names.
    if let Some(n) = path.file_name() { c.arg0(n); }
    c.env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").env("LC_ALL", "C");
    c
}

/// Runs in the child between fork and exec: system calls only.
fn lower_priority() {
    unsafe {
        libc::setpriority(libc::PRIO_PROCESS as _, 0, 19);
        libc::syscall(libc::SYS_ioprio_set, 1, 0, (2 << 13) | 7);  // best-effort, lowest level
    }
}

fn command(path: &Path, low_priority: bool) -> Command {
    let mut c = bare_command(path);
    c.process_group(0);
    if low_priority { unsafe { c.pre_exec(|| { lower_priority(); Ok(()) }); } }
    c
}

fn spawn(mut c: Command, what: &str) -> Result<Child, String> {
    let child = c.spawn().map_err(|e| format!("{what}: {e}"))?;
    PGIDS.lock().unwrap_or_else(|e| e.into_inner()).push(child.id() as i32);
    Ok(child)  // `c` (and the pipe ends it holds) is dropped here
}

// ── progress shared with the reader threads ─────────────────────────────────

#[derive(Default)]
struct Progress {
    files: AtomicU64,
    current: Mutex<String>,
    msg_count: AtomicU64,
    msgs: Mutex<VecDeque<String>>,   // last lines tar / the compressor printed
}

impl Progress {
    fn message(&self, line: String) {
        if line.contains("Removing leading") { return; }  // tar's note about "/" member names
        self.msg_count.fetch_add(1, Ordering::Relaxed);
        let mut m = self.msgs.lock().unwrap_or_else(|e| e.into_inner());
        if m.len() >= 60 { m.pop_front(); }
        m.push_back(line);
    }
    fn tail(&self) -> Vec<String> { self.msgs.lock().unwrap_or_else(|e| e.into_inner()).iter().cloned().collect() }
    fn has(&self, needle: &str) -> bool { self.msgs.lock().unwrap_or_else(|e| e.into_inner()).iter().any(|l| l.contains(needle)) }
}

/// Lines of a child's stream: "tar: …" (or everything, with `names` false) are
/// messages; the rest are member names from -v / -t.
fn reader<R: Read + Send + 'static>(stream: R, p: Arc<Progress>, names: bool) -> std::thread::JoinHandle<()> {
    std::thread::spawn(move || {
        for raw in BufReader::with_capacity(64 * 1024, stream).split(b'\n').flatten() {
            if names && !raw.starts_with(b"tar: ") {
                p.files.fetch_add(1, Ordering::Relaxed);
                if let Ok(mut c) = p.current.try_lock() { *c = String::from_utf8_lossy(&raw[..raw.len().min(300)]).into_owned(); }
            } else if !raw.is_empty() {
                p.message(String::from_utf8_lossy(&raw[..raw.len().min(500)]).into_owned());
            }
        }
    })
}

/// Waits for every child, calling `tick` about once a second. A cancel sends
/// SIGTERM (done by the stdin watcher), then SIGKILL after 5 s.
fn wait_all(children: &mut [Child], mut tick: impl FnMut()) -> Vec<ExitStatus> {
    let mut st: Vec<Option<ExitStatus>> = children.iter().map(|_| None).collect();
    let mut since_tick = Instant::now();
    let mut cancel_at: Option<Instant> = None;
    loop {
        for (i, c) in children.iter_mut().enumerate() {
            if st[i].is_none() { if let Ok(Some(s)) = c.try_wait() { st[i] = Some(s); } }
        }
        if st.iter().all(Option::is_some) { break; }
        if cancelled() {
            let t = *cancel_at.get_or_insert_with(|| { kill_all(libc::SIGTERM); Instant::now() });
            if t.elapsed() > Duration::from_secs(5) { kill_all(libc::SIGKILL); }
        }
        if since_tick.elapsed() >= Duration::from_secs(1) { since_tick = Instant::now(); tick(); }
        std::thread::sleep(Duration::from_millis(100));
    }
    PGIDS.lock().unwrap_or_else(|e| e.into_inner()).clear();
    st.into_iter().map(|s| s.unwrap()).collect()
}

fn fail(msg: impl Into<String>) -> Value {
    json!({"ok": false, "error": msg.into(), "cancelled": cancelled()})
}

// ── small helpers ───────────────────────────────────────────────────────────

struct Stamp { date: String, time: String, iso: String }

fn stamp() -> Stamp {
    let mut tm: libc::tm = unsafe { std::mem::zeroed() };
    let t = unsafe { libc::time(std::ptr::null_mut()) };
    unsafe { libc::localtime_r(&t, &mut tm) };
    let off = tm.tm_gmtoff;
    let date = format!("{:04}-{:02}-{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    Stamp {
        time: format!("{:02}{:02}{:02}", tm.tm_hour, tm.tm_min, tm.tm_sec),
        iso: format!("{date}T{:02}:{:02}:{:02}{}{:02}:{:02}", tm.tm_hour, tm.tm_min, tm.tm_sec,
                     if off < 0 { '-' } else { '+' }, off.abs() / 3600, off.abs() / 60 % 60),
        date,
    }
}

fn uname() -> (String, String) {
    let mut u: libc::utsname = unsafe { std::mem::zeroed() };
    if unsafe { libc::uname(&mut u) } != 0 { return (String::new(), String::new()); }
    let s = |p: &[libc::c_char]| unsafe { std::ffi::CStr::from_ptr(p.as_ptr()) }.to_string_lossy().into_owned();
    (s(&u.nodename), s(&u.release))
}

fn free_bytes(dir: &Path) -> Option<u64> {
    let c = std::ffi::CString::new(dir.as_os_str().as_bytes()).ok()?;
    let mut s: libc::statvfs = unsafe { std::mem::zeroed() };
    if unsafe { libc::statvfs(c.as_ptr(), &mut s) } != 0 { return None; }
    u64::try_from(u128::from(s.f_bavail) * u128::from(s.f_frsize)).ok()
}

fn abs_dir(v: &Value, what: &str) -> Result<PathBuf, String> {
    let s = v.as_str().filter(|s| s.starts_with('/') && s.len() < 1024 && !s.contains('\0'))
        .ok_or_else(|| format!("{what}: an absolute path is required"))?;
    let p = fs::canonicalize(s).map_err(|e| format!("{s}: {e}"))?;
    if p.is_dir() { Ok(p) } else { Err(format!("{}: not a directory", p.display())) }
}

fn abs_file(v: &Value) -> Result<PathBuf, String> {
    let s = v.as_str().filter(|s| s.starts_with('/') && s.len() < 1024 && !s.contains('\0'))
        .ok_or("archive: an absolute path is required")?;
    let p = fs::canonicalize(s).map_err(|e| format!("{s}: {e}"))?;
    if p.is_file() { Ok(p) } else { Err(format!("{}: not a regular file", p.display())) }
}

/// Escapes tar's exclude wildcards in a literal path.
fn literal(p: &Path) -> String {
    let mut o = String::new();
    for c in p.to_string_lossy().chars() { if matches!(c, '*' | '?' | '[' | '\\') { o.push('\\'); } o.push(c); }
    o
}

fn fsync_dir(dir: &Path) {
    if let Ok(d) = fs::OpenOptions::new().read(true).custom_flags(libc::O_DIRECTORY | libc::O_CLOEXEC).open(dir) { let _ = d.sync_all(); }
}

/// 0700 scratch directory `<base>/<prefix>XXXXXX`.
fn mkdtemp(base: &Path, prefix: &str) -> Result<PathBuf, String> {
    let t = base.join(format!("{prefix}XXXXXX"));
    let mut c = std::ffi::CString::new(t.as_os_str().as_bytes()).map_err(|e| e.to_string())?.into_bytes_with_nul();
    if unsafe { libc::mkdtemp(c.as_mut_ptr() as *mut libc::c_char) }.is_null() {
        return Err(format!("{}: {}", t.display(), std::io::Error::last_os_error()));
    }
    c.pop();
    Ok(PathBuf::from(std::ffi::OsString::from_vec(c)))
}

struct Scratch(PathBuf);
impl Drop for Scratch { fn drop(&mut self) { let _ = fs::remove_dir_all(&self.0); } }

// ── compression ─────────────────────────────────────────────────────────────

#[derive(Clone, Copy, PartialEq, Debug)]
enum Comp { Gzip, Zstd, Xz, Bzip2, Age, None }

/// The first bytes of an age file (format v1, the only one).
const AGE_HEADER: &[u8] = b"age-encryption.org/v1";

impl Comp {
    fn from_magic(f: &File) -> Comp {
        use std::os::unix::fs::FileExt;
        let mut m = [0u8; 22];
        let n = f.read_at(&mut m, 0).unwrap_or(0);
        Comp::from_bytes(&m[..n])
    }
    fn from_bytes(m: &[u8]) -> Comp {
        match m {
            [0x1f, 0x8b, ..] => Comp::Gzip,
            [0x28, 0xb5, 0x2f, 0xfd, ..] => Comp::Zstd,
            [0xfd, b'7', b'z', b'X', b'Z', 0, ..] => Comp::Xz,
            [b'B', b'Z', b'h', ..] => Comp::Bzip2,
            _ if m.starts_with(AGE_HEADER) => Comp::Age,
            _ => Comp::None,
        }
    }
    /// Decompressor writing to stdout.
    fn decompressor(self) -> Result<(PathBuf, Vec<&'static str>), String> {
        let (names, args): (&[&str], Vec<&str>) = match self {
            Comp::Gzip => (&["pigz", "gzip"], vec!["-dc"]),
            Comp::Zstd => (&["zstd"], vec!["-dc", "-T0"]),
            Comp::Xz => (&["xz"], vec!["-dc", "-T0"]),
            Comp::Bzip2 => (&["pbzip2", "bzip2"], vec!["-dc"]),
            Comp::None | Comp::Age => return Err("not a compressed stream".into()),
        };
        names.iter().find_map(|n| tool(n)).map(|p| (p, args))
            .ok_or_else(|| format!("{} is not installed", names[0]))
    }
}

fn sniff(p: &Path) -> Comp { File::open(p).map(|f| Comp::from_magic(&f)).unwrap_or(Comp::None) }

/// Compression of the tar stream inside an encrypted image. age only encrypts, so the name is the record of
/// what was compressed before it: `backup-….tar.gz.age`, `….tar.zst.age`, `….tar.xz.age`.
fn inner_comp(archive: &Path) -> Result<Comp, String> {
    let n = archive.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    [(".tar.gz.age", Comp::Gzip), (".tar.zst.age", Comp::Zstd), (".tar.xz.age", Comp::Xz)].iter()
        .find(|(e, _)| n.ends_with(e)).map(|(_, c)| *c)
        .ok_or_else(|| "an encrypted image must be named …tar.gz.age, …tar.zst.age or …tar.xz.age".to_string())
}

/// The age recipient of a request: a public key (`age1…`), passed to `age -r` as an argument.
fn recipient_of(req: &Value) -> Result<Option<String>, String> {
    let Some(r) = req["recipient"].as_str().map(str::trim).filter(|s| !s.is_empty()) else { return Ok(None) };
    if r.len() != 62 || !r.starts_with("age1") || !r.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit()) {
        return Err("the recipient is not an age public key (it starts with age1)".into());
    }
    Ok(Some(r.to_owned()))
}

/// A secret from the request: never logged, never written to a file, wiped when dropped.
struct Secret(Vec<u8>);
impl Drop for Secret {
    fn drop(&mut self) { for b in self.0.iter_mut() { unsafe { std::ptr::write_volatile(b, 0) }; } }
}

/// What reads (or, for a passphrase, also writes) an encrypted image.
enum Key {
    /// Every "AGE-SECRET-KEY-1…" line of what was pasted or loaded (an age-keygen file has comments around it).
    Identity(Secret),
    Passphrase(Secret),
}

/// {"passphrase":"…"} or {"identity":"AGE-SECRET-KEY-1…" (or a whole key file)}; neither = no key.
fn key_of(req: &Value) -> Result<Option<Key>, String> {
    if let Some(p) = req["passphrase"].as_str().filter(|p| !p.is_empty()) {
        if p.len() > 1024 || p.contains(['\0', '\n', '\r']) { return Err("the passphrase must be one line of at most 1024 bytes".into()); }
        return Ok(Some(Key::Passphrase(Secret(p.as_bytes().to_vec()))));
    }
    let Some(text) = req["identity"].as_str().filter(|s| !s.trim().is_empty()) else { return Ok(None) };
    let keys: Vec<&str> = text.lines().map(str::trim).filter(|l| l.starts_with("AGE-SECRET-KEY-")).collect();
    let valid = |k: &&str| k.len() <= 128 && k.starts_with("AGE-SECRET-KEY-1") && k.bytes().all(|c| c.is_ascii_uppercase() || c.is_ascii_digit() || c == b'-');
    if keys.is_empty() || keys.len() > 16 || !keys.iter().all(valid) {
        return Err("the key is not an age secret key (AGE-SECRET-KEY-1…)".into());
    }
    let mut v = keys.join("\n").into_bytes();
    v.push(b'\n');
    Ok(Some(Key::Identity(Secret(v))))
}

fn cloexec_pipe() -> Result<(OwnedFd, OwnedFd), String> {
    let mut fds = [0 as RawFd; 2];
    if unsafe { libc::pipe2(fds.as_mut_ptr(), libc::O_CLOEXEC) } != 0 { return Err(std::io::Error::last_os_error().to_string()); }
    Ok(unsafe { (OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1])) })
}

/// Resources an age child needs while it runs. Dropped after the child has been waited for: the slave
/// side of the terminal closes first, so the prompt-answering thread sees the end and is joined.
#[derive(Default)]
struct AgeAux {
    key_pipe: Option<OwnedFd>,  // read end of the key pipe: closed right after the spawn
    tty_slave: Option<OwnedFd>,
    stop: Arc<AtomicBool>,
    answerer: Option<std::thread::JoinHandle<()>>,
}
impl Drop for AgeAux {
    fn drop(&mut self) {
        self.tty_slave = None;
        self.stop.store(true, Ordering::Relaxed);
        if let Some(h) = self.answerer.take() { let _ = h.join(); }
    }
}

/// Answers every passphrase prompt age writes to its terminal (age asks twice when encrypting), at most
/// four times. The passphrase goes nowhere else; the terminal's echo is off (age_command turns it off first).
fn answer_prompts(master: OwnedFd, pass: Secret, stop: Arc<AtomicBool>) {
    let fd = master.as_raw_fd();
    let mut seen: Vec<u8> = Vec::new();
    let (mut pos, mut answered) = (0usize, 0);
    let mut buf = [0u8; 512];
    while !stop.load(Ordering::Relaxed) {
        let mut p = libc::pollfd { fd, events: libc::POLLIN, revents: 0 };
        if unsafe { libc::poll(&mut p, 1, 200) } <= 0 { continue; }
        let n = unsafe { libc::read(fd, buf.as_mut_ptr() as *mut libc::c_void, buf.len()) };
        if n <= 0 { break; }  // EIO: every slave descriptor is closed, age is gone
        seen.extend_from_slice(&buf[..n as usize]);
        while answered < 4 {
            let Some(i) = find(&seen[pos..], b"assphrase").map(|i| pos + i) else { break };
            let Some(j) = seen[i..].iter().position(|&b| b == b':').map(|j| i + j) else { break };
            let mut line = Secret([pass.0.as_slice(), b"\n"].concat());
            let _ = unsafe { libc::write(fd, line.0.as_ptr() as *const libc::c_void, line.0.len()) };
            line.0.iter_mut().for_each(|b| *b = 0);
            answered += 1;
            pos = j + 1;
        }
        if seen.len() > 64 << 10 { break; }
    }
}

fn find(hay: &[u8], needle: &[u8]) -> Option<usize> { hay.windows(needle.len()).position(|w| w == needle) }

// Called only in the child after fork. dup2(fd, fd) would be a no-op and
// leave CLOEXEC set, closing the identity pipe as soon as age starts.
fn inherit_identity_pipe(fd: RawFd) -> std::io::Result<()> {
    let result = unsafe {
        if fd == 3 { libc::fcntl(fd, libc::F_SETFD, 0) } else { libc::dup2(fd, 3) }
    };
    if result < 0 { Err(std::io::Error::last_os_error()) } else { Ok(()) }
}

/// `age` as a stage of the pipe: encrypting (`recipient`, or the `Key::Passphrase`) or decrypting (`key`).
/// The returned AgeAux must outlive the child.
fn age_command(age: &Path, low: bool, decrypt: bool, recipient: Option<&str>, key: Option<&Key>) -> Result<(Command, AgeAux), String> {
    let mut aux = AgeAux::default();
    let cmd = match (decrypt, key) {
        (true, Some(Key::Identity(k))) => {
            let (r, w) = cloexec_pipe()?;
            // The key is small: it fits the pipe buffer, so it is written whole before age starts.
            let n = unsafe { libc::write(w.as_raw_fd(), k.0.as_ptr() as *const libc::c_void, k.0.len()) };
            if n != k.0.len() as isize { return Err("could not hand the key to age".into()); }
            drop(w);
            let rfd = r.as_raw_fd();
            let mut c = command(age, low);
            c.args(["-d", "-i", "/dev/fd/3"]);
            unsafe { c.pre_exec(move || inherit_identity_pipe(rfd)); }
            aux.key_pipe = Some(r);
            c
        }
        (_, Some(Key::Passphrase(p))) if decrypt || recipient.is_none() => {
            let (mut m, mut s) = (0 as RawFd, 0 as RawFd);
            if unsafe { libc::openpty(&mut m, &mut s, std::ptr::null_mut(), std::ptr::null(), std::ptr::null()) } != 0 {
                return Err(format!("no pseudo-terminal for the passphrase: {}", std::io::Error::last_os_error()));
            }
            let (master, slave) = unsafe { (OwnedFd::from_raw_fd(m), OwnedFd::from_raw_fd(s)) };
            for fd in [m, s] { unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC); } }
            // Echo off from the start: the answer may arrive before age turns echo off itself, and an echoed
            // passphrase would come back through the master into answer_prompts' buffer.
            let mut t: libc::termios = unsafe { std::mem::zeroed() };
            if unsafe { libc::tcgetattr(s, &mut t) } == 0 {
                t.c_lflag &= !(libc::ECHO | libc::ECHONL);
                unsafe { libc::tcsetattr(s, libc::TCSANOW, &t) };
            }
            let mut c = command_tty(age, low, s);
            c.arg(if decrypt { "-d" } else { "-p" });
            let stop = aux.stop.clone();
            let pass = Secret(p.0.clone());
            aux.answerer = Some(std::thread::spawn(move || answer_prompts(master, pass, stop)));
            aux.tty_slave = Some(slave);
            c
        }
        (false, _) => {
            let r = recipient.ok_or("no recipient or passphrase to encrypt with")?;
            let mut c = command(age, low);
            c.arg("-r").arg(r);
            c
        }
        (true, None) => return Err("the archive is encrypted: its passphrase or age key is needed to read it".into()),
        (true, Some(_)) => unreachable!(),
    };
    Ok((cmd, aux))
}

/// Like `command`, but the child gets a session of its own with `tty` as its controlling terminal — age opens
/// /dev/tty for the passphrase. setsid also makes it a process group leader, so the cancel still reaches it.
fn command_tty(path: &Path, low_priority: bool, tty: RawFd) -> Command {
    let mut c = bare_command(path);
    unsafe {
        c.pre_exec(move || {
            if libc::setsid() < 0 || libc::ioctl(tty, libc::TIOCSCTTY as _, 0) < 0 { return Err(std::io::Error::last_os_error()); }
            if low_priority { lower_priority(); }
            Ok(())
        });
    }
    c
}

/// The first `n` bytes of an encrypted image after decryption (age decrypts and authenticates the first chunk,
/// nothing more); empty when `key` does not open it.
fn age_head(archive: &Path, key: &Key, n: usize) -> Vec<u8> {
    let (Some(age), Ok(f)) = (tool("age"), File::open(archive)) else { return Vec::new() };
    let Ok((mut c, aux)) = age_command(&age, true, true, None, Some(key)) else { return Vec::new() };
    c.stdin(Stdio::from(f)).stdout(Stdio::piped()).stderr(Stdio::null());
    let Ok(mut ch) = c.spawn() else { return Vec::new() };
    let mut aux = aux;
    aux.key_pipe = None;
    let mut buf = vec![0u8; n];
    let got = ch.stdout.take().map_or(0, |mut o| o.read_exact(&mut buf).map_or(0, |_| n));
    let _ = ch.kill();
    let _ = ch.wait();
    buf.truncate(got);
    buf
}

/// Whether `key` opens an encrypted image.
fn key_opens(archive: &Path, key: &Key) -> bool { age_head(archive, key, 1).len() == 1 }

// ── system image: create ────────────────────────────────────────────────────

/// An increment is one level above the image it continues. After MAX_LEVEL increments the next image is a full
/// one again, so a chain is at most a full image and a week of dailies.
const MAX_LEVEL: u64 = 6;

/// How an image is encrypted, as its sidecar records it: what an increment must match to continue its chain.
#[derive(Clone, Debug, PartialEq)]
enum Enc { None, Recipient(String), Passphrase }

impl Enc {
    fn of_info(info: &Value) -> Enc {
        match (info["encryption"].as_str(), info["recipient"].as_str()) {
            (Some("passphrase"), _) => Enc::Passphrase,
            (_, Some(r)) if !r.is_empty() => Enc::Recipient(r.to_owned()),
            _ if info["encrypted"].as_bool() == Some(true) => Enc::Passphrase,  // encrypted, no key recorded
            _ => Enc::None,
        }
    }
    fn label(&self) -> &'static str {
        match self { Enc::None => "not encrypted", Enc::Recipient(_) => "encrypted to a public key", Enc::Passphrase => "encrypted with a passphrase" }
    }
}

/// An image a new increment could continue.
/// `rules`: the exclude list and /home choice the tip was made with (None: a sidecar from before they were kept).
struct Tip { image: PathBuf, snar: PathBuf, level: u64, chain: String, enc: Enc, rules: Option<Value> }

/// The newest image in a folder that has a snapshot and the given encryption: the next increment continues
/// from it. A folder may hold chains of several kinds (an older passphrase chain next to a newer plain image):
/// an image continues the newest chain made the same way. None: no such image (`any` tells whether there was
/// another kind).
fn chain_tip(dir: &Path, enc: &Enc) -> (Option<Tip>, bool) {
    let mut best: Option<(SystemTime, Tip)> = None;
    let mut any = false;
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let n = e.file_name().to_string_lossy().into_owned();
        let p = e.path();
        if !is_image_name(&n) || !fs::symlink_metadata(snar_of(&p)).is_ok_and(|m| m.is_file()) || known_bad(&p) { continue; }
        let Some(info) = read_info(&p) else { continue };
        let (Some(level), Some(chain)) = (info["level"].as_u64(), info["chain"].as_str()) else { continue };
        any = true;
        let tip_enc = Enc::of_info(&info);
        if tip_enc != *enc { continue; }
        let mtime = fs::symlink_metadata(&p).and_then(|m| m.modified()).unwrap_or(SystemTime::UNIX_EPOCH);
        if best.as_ref().map_or(true, |(t, _)| mtime > *t) {
            let rules = (!info["rules"].is_null()).then(|| info["rules"].clone());
            best = Some((mtime, Tip { snar: snar_of(&p), image: p, level, chain: chain.to_owned(), enc: tip_enc, rules }));
        }
    }
    (best.map(|(_, t)| t), any)
}

/// Whether a new image may continue the chain of `tip`: same encryption, and for a passphrase the same
/// passphrase (a restore asks for one). Err stops the backup; Ok(Some(note)) starts a new chain instead.
fn continues(tip: &Tip, enc: &Enc, key: Option<&Key>, rules: &Value) -> Result<Option<String>, String> {
    if tip.level >= MAX_LEVEL { return Ok(Some(format!("the chain has {MAX_LEVEL} increments: a new full image starts the next one"))); }
    // Another exclude list or /home choice: an increment would leave out (or newly take in) whole trees that
    // the full image holds differently, and a chain restore would mix the two. A new chain is consistent.
    if tip.rules.as_ref().is_some_and(|r| r != rules) {
        return Ok(Some("a new full image: the exclude list or the /home choice changed since the chain began".into()));
    }
    if *enc != tip.enc {
        return Ok(Some(format!("a new full image: the chain is {}, this image is {}", tip.enc.label(), enc.label())));
    }
    if *enc == Enc::Passphrase && !key.is_some_and(|k| key_opens(&tip.image, k)) {
        return Err(format!("this passphrase does not open {}, the image this increment would continue. Use the chain's \
                            passphrase, or untick Incremental to start a new chain.", tip.image.file_name().unwrap_or_default().to_string_lossy()));
    }
    Ok(None)
}

/// {"op":"system_backup","dest_dir":"/…","compressor":"pigz|zstd|xz","level":6,"threads":0,
///  "include_home":false,"excludes":[…],"low_priority":true,"verify":true,"keep":0,"incremental":false,
///  "recipient":"age1…" | "passphrase":"…", "identity":"AGE-SECRET-KEY-1…" (only to verify a recipient image)}
/// An image that is not encrypted, on a filesystem that cannot keep it from other users: nothing is written and the
/// answer has "needs_confirm"; the same request with "confirm_readable": true writes it anyway.
pub fn system_backup(req: &Value) -> Value {
    match system_backup_inner(req) { Ok(v) => v, Err(e) => fail(e) }
}

/// Whether other users cannot read this file: some filesystems (FAT, exFAT) ignore the 0600 it was created with.
fn owner_only(f: &File) -> std::io::Result<bool> {
    let m = f.metadata()?;
    Ok(m.uid() == unsafe { libc::geteuid() } && m.mode() & 0o077 == 0)
}

/// The compressor's path, its arguments and the file name ending of what it writes.
fn compressor_of(req: &Value) -> Result<(PathBuf, Vec<String>, &'static str), String> {
    let level = req["level"].as_i64();
    let threads = req["threads"].as_u64().filter(|&t| (1..=256).contains(&t))
        .unwrap_or_else(|| std::thread::available_parallelism().map_or(1, |n| n.get() as u64));
    let lvl = |lo: i64, hi: i64, def: i64| level.filter(|l| (lo..=hi).contains(l)).unwrap_or(def);
    Ok(match req["compressor"].as_str().unwrap_or("pigz") {
        "pigz" | "gzip" => match tool("pigz") {
            Some(p) => (p, vec![format!("-p{threads}"), format!("-{}", lvl(1, 9, 6))], "gz"),
            None => (tool("gzip").ok_or("neither pigz nor gzip is installed")?, vec![format!("-{}", lvl(1, 9, 6))], "gz"),
        },
        "zstd" => (tool("zstd").ok_or("zstd is not installed")?,
                   vec![format!("-T{threads}"), format!("-{}", lvl(1, 19, 3)), "-q".into()], "zst"),
        "xz" => (tool("xz").ok_or("xz is not installed")?, vec![format!("-T{threads}"), format!("-{}", lvl(0, 9, 6))], "xz"),
        o => return Err(format!("unknown compressor: {o}")),
    })
}

/// The request's exclude patterns, or this distribution's list.
fn excludes_of(req: &Value) -> Result<Vec<String>, String> {
    Ok(match req["excludes"].as_array() {
        Some(a) => {
            if a.len() > 128 { return Err("too many exclude patterns".into()); }
            a.iter().map(|v| v.as_str().map(str::trim).filter(|s| !s.is_empty() && s.len() <= 512 && !s.contains(['\0', '\n']))
                .map(str::to_owned).ok_or_else(|| "invalid exclude pattern".to_string())).collect::<Result<_, _>>()?
        }
        None => crate::distro::image_excludes(crate::distro::this_family()).iter().map(|s| s.to_string()).collect(),
    })
}

/// A file being written: removed on drop until it is kept (`true`).
struct Partial<'a>(&'a Path, bool);
impl Drop for Partial<'_> { fn drop(&mut self) { if !self.1 { let _ = fs::remove_file(self.0); } } }

/// The new image's snapshot file: empty for a full image, a copy of the tip's for an increment.
fn start_snapshot(snar_part: &Path, tip: Option<&Tip>) -> Result<File, String> {
    let _ = fs::remove_file(snar_part);  // a leftover from a crashed run would make this a wrong increment
    // The folder may be the user's: the snapshot is created here once (no symlink followed) and from then on
    // reached only through this descriptor, never by name, so a link planted later cannot redirect root's writes.
    let mut snap_file = fs::OpenOptions::new().read(true).write(true).create_new(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(snar_part)
        .map_err(|e| format!("{}: {e}", snar_part.display()))?;
    if let Some(t) = tip {
        let mut from = open_root_snar(&t.snar).map_err(|e| format!("{}: {e}", t.snar.display()))?;
        std::io::copy(&mut from, &mut snap_file).map_err(|e| format!("{}: {e}", t.snar.display()))?;
    }
    Ok(snap_file)
}

struct ImageRun { prog: Arc<Progress>, status: i32, started: Instant }

/// `tar | compressor [| age]` into `out`. The answer's status is tar's.
fn run_image(tc: Command, (comp_path, comp_args): (&Path, &[String]), age: Option<&Path>, recipient: Option<&str>, key: Option<&Key>,
             low: bool, out: &File) -> Result<ImageRun, String> {
    let mut t = spawn(tc, "tar")?;
    let prog = Arc::new(Progress::default());
    let mut readers = vec![reader(t.stderr.take().unwrap(), prog.clone(), true)];
    let mut cc = command(comp_path, low);
    cc.args(comp_args).stdin(Stdio::from(t.stdout.take().unwrap())).stderr(Stdio::piped())
        .stdout(if age.is_some() { Stdio::piped() } else { Stdio::from(out.try_clone().map_err(|e| e.to_string())?) });
    let mut c = match spawn(cc, "compressor") {
        Ok(c) => c,
        Err(e) => { kill_and_wait(&mut [t]); return Err(e); }
    };
    readers.push(reader(c.stderr.take().unwrap(), prog.clone(), false));
    let mut kids = vec![t, c];
    let mut _age_aux = None;
    if let Some(age) = age {
        let built = age_command(age, low, false, recipient, key);
        let (mut ac, aux) = match built {
            Ok(x) => x,
            Err(e) => { kill_and_wait(&mut kids); return Err(e); }
        };
        ac.stdin(Stdio::from(kids[1].stdout.take().unwrap()))
            .stdout(Stdio::from(out.try_clone().map_err(|e| e.to_string())?)).stderr(Stdio::piped());
        let mut a = match spawn(ac, "age") {
            Ok(a) => a,
            Err(e) => { kill_and_wait(&mut kids); return Err(e); }
        };
        _age_aux = Some(aux);
        readers.push(reader(a.stderr.take().unwrap(), prog.clone(), false));
        kids.push(a);
    }

    let started = Instant::now();
    let status = wait_all(&mut kids, || {
        crate::emit(&json!({"event": "progress", "phase": "backup", "bytes": out.metadata().map_or(0, |m| m.len()),
                            "files": prog.files.load(Ordering::Relaxed), "current": prog.current.lock().unwrap_or_else(|e| e.into_inner()).clone(),
                            "elapsed": started.elapsed().as_secs()}));
    });
    drop(_age_aux);
    for r in readers { let _ = r.join(); }
    if cancelled() { return Err("cancelled — the partial archive was removed".into()); }
    let last = || prog.tail().last().map(|l| format!(": {l}")).unwrap_or_default();
    let (ts, cs) = (status[0], status[1]);
    if !cs.success() { return Err(format!("the compressor failed ({cs}){}", last())); }
    if let Some(a) = status.get(2).filter(|a| !a.success()) { return Err(format!("age failed ({a}){}", last())); }
    // tar: 0 = clean, 1 = files changed while being read (normal on a live
    // system), 2 = errors on some files — the archive is still usable, flagged.
    let tcode = ts.code().ok_or_else(|| format!("tar was killed ({ts})"))?;
    if tcode > 2 { return Err(format!("tar failed with status {tcode}")); }
    Ok(ImageRun { prog, status: tcode, started })
}

/// Hand-restore instructions next to the image (best effort: the image is good without them).
fn write_guide(fin: &Path, name: &str, include_home: bool, created: &str, host: &str, enc: &Enc) -> Option<String> {
    let steps: Vec<String> = restore_sequence(fin).map_or_else(|_| vec![name.to_owned()], |s| s.iter()
        .map(|(p, _)| p.file_name().unwrap_or_default().to_string_lossy().into_owned()).collect());
    let guide = crate::restore_guide::guide_path(fin);
    let guide_text = crate::restore_guide::image_guide(&crate::restore_guide::Image {
        dir: &fin.parent().unwrap_or(fin).to_string_lossy(), steps: &steps, include_home,
        created, host,
        crypt: match enc { Enc::None => crate::restore_guide::Crypt::None, Enc::Recipient(_) => crate::restore_guide::Crypt::Key,
                            Enc::Passphrase => crate::restore_guide::Crypt::Passphrase } });
    crate::write_root_file(&guide, guide_text.as_bytes()).is_ok().then_some(guide)
}

/// Read the finished image back and compare its entry count; the sidecar keeps the result.
fn read_back(fin: &Path, info: &mut Value, files: u64, low: bool, key: Option<&Key>) -> Result<(), String> {
    let side = sidecar(fin);
    match read_archive(fin, None, low, key, None, false) {
        Ok(r) if r.files == files => {
            info["verified"] = json!(stamp().iso);
            let _ = crate::write_root_file(&side, info.to_string().as_bytes());
            Ok(())
        }
        Ok(r) => {
            mark_bad(&side, info);
            Err(format!("verification failed: {} entries written, {} read back — {} was kept, do not rely on it",
                               files, r.files, fin.display()))
        }
        Err(e) => {
            if says_damaged(&e) { mark_bad(&side, info); }
            Err(format!("verification failed: {e} — {} was kept, do not rely on it", fin.display()))
        }
    }
}

fn system_backup_inner(req: &Value) -> Result<Value, String> {
    let dest = abs_dir(&req["dest_dir"], "dest_dir")?;
    let tar = tool("tar").ok_or("tar is not installed")?;
    let (comp_path, comp_args, ext) = compressor_of(req)?;
    let recipient = recipient_of(req)?;
    let key = key_of(req)?;
    let enc = match (&recipient, &key) {
        (Some(_), Some(Key::Passphrase(_))) => return Err("choose a public key or a passphrase, not both".into()),
        (Some(r), _) => Enc::Recipient(r.clone()),
        (None, Some(Key::Passphrase(_))) => Enc::Passphrase,
        (None, _) => Enc::None,
    };
    let age = if enc != Enc::None { Some(tool("age").ok_or("age is not installed (needed to encrypt the image)")?) } else { None };
    let mut excludes = excludes_of(req)?;
    // What decides the image's contents (before the per-run entries below): kept in the sidecar, compared by
    // the next increment. Order-insensitive.
    let rules = {
        let mut sorted = excludes.clone();
        sorted.sort();
        sorted.dedup();
        json!({"excludes": sorted, "include_home": req["include_home"].as_bool().unwrap_or(false)})
    };
    if !req["include_home"].as_bool().unwrap_or(false) { excludes.push(HOME_EXCLUDE.into()); }
    let low = req["low_priority"].as_bool().unwrap_or(true);
    // Swap files in use: gigabytes of meaningless pages, whatever the list says.
    let mut swap_notes: Vec<String> = Vec::new();
    for f in crate::distro::swap_files(&fs::read_to_string("/proc/swaps").unwrap_or_default()) {
        swap_notes.push(format!("swap file {f} left out (in use as swap)"));
        excludes.push(literal(Path::new(&f)));
    }

    let mut notes: Vec<String> = swap_notes;
    notes.extend(clear_leftovers(&dest));
    if free_bytes(&dest).is_some_and(|f| f < 1 << 30) {
        return Err(format!("less than 1 GiB free in {}", dest.display()));
    }
    // An increment continues from the snapshot of the newest image, when the chain allows it (see `continues`).
    let tip = if req["incremental"].as_bool().unwrap_or(false) {
        match chain_tip(&dest, &enc) {
            (Some(t), _) => match continues(&t, &enc, key.as_ref(), &rules)? { None => Some(t), Some(n) => { notes.push(n); None } },
            (None, true) => { notes.push(format!("a new full image: the earlier images here were made another way (this one is {})", enc.label())); None }
            (None, false) => { notes.push("no earlier image with a snapshot to continue here: this one is the full image of a new chain".into()); None }
        }
    } else { None };
    let level_out = tip.as_ref().map_or(0, |t| t.level + 1);
    let st = stamp();
    let ext_full = format!("tar.{ext}{}", if age.is_some() { ".age" } else { "" });
    let mut stem = if level_out == 0 { format!("backup-{}", st.date) } else { format!("backup-{}_{}-i{level_out}", st.date, st.time) };
    if level_out == 0 && dest.join(format!("{stem}.{ext_full}")).exists() { stem = format!("backup-{}_{}", st.date, st.time); }
    let name = format!("{stem}.{ext_full}");
    let chain = tip.as_ref().map_or_else(|| name.clone(), |t| t.chain.clone());
    let fin = dest.join(&name);
    let partial = dest.join(format!("{name}.partial"));
    let snar_fin = snar_of(&fin);
    let snar_part = partial_snar_of(&fin);
    if age.is_some() {
        crate::secure_dir("/var/lib/centurion")?;
        crate::secure_dir(PRIVATE_SNAR)?;
        let _ = fs::set_permissions(PRIVATE_SNAR, fs::Permissions::from_mode(0o700));  // even the image names stay private
    }
    // The archive must not swallow itself, its snapshot, the older images next to it or the private snapshots.
    excludes.push(literal(&fin));
    excludes.push(literal(&partial));
    excludes.push(literal(&snar_fin));
    excludes.push(literal(&snar_part));
    excludes.push(format!("{}/backup-*.tar.*", literal(&dest).trim_end_matches('/')));
    excludes.push(format!("{PRIVATE_SNAR}/*"));

    let out = fs::OpenOptions::new().write(true).create_new(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(&partial)
        .map_err(|e| format!("{}: {e}", partial.display()))?;
    hold_partial(&out, &partial)?;
    let mut guard = Partial(&partial, false);
    if enc == Enc::None && req["confirm_readable"].as_bool() != Some(true)
        && !owner_only(&out).map_err(|e| format!("{}: {e}", partial.display()))? {
        return Ok(json!({"ok": false, "needs_confirm": true, "error": format!("{} cannot keep the image from other users of this computer", dest.display())}));
    }
    let mut snap = Partial(&snar_part, false);
    let snap_file = start_snapshot(&snar_part, tip.as_ref())?;

    let mut tc = command(&tar, low);
    tc.current_dir("/").args(["--acls", "--xattrs", "--xattrs-include=*", "--ignore-failed-read"]);
    // GNU tar's snapshot: empty = a full dump (and it is written); a snapshot = only what changed since it.
    // tar opens it through this process's descriptor (it rewrites the file in place).
    tc.arg(format!("--listed-incremental=/proc/{}/fd/{}", std::process::id(), snap_file.as_raw_fd()));
    for e in &excludes { tc.arg(format!("--exclude={e}")); }
    tc.args(["-cvpf", "-", "/"]).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    let pipe = format!("{} {}{}", comp_path.display(), comp_args.join(" "), match &enc {
        Enc::None => String::new(), Enc::Recipient(r) => format!(" | age -r {r}"), Enc::Passphrase => " | age -p".into() });
    crate::emit(&json!({"event": "start", "phase": "backup", "archive": fin, "excludes": excludes, "level": level_out, "notes": notes,
                        "command": format!("tar --acls --xattrs --xattrs-include='*' --listed-incremental=… --exclude=… -cpf - / | {pipe}")}));
    let ImageRun { prog, status: tcode, started } = run_image(tc, (&comp_path, &comp_args), age.as_deref(), recipient.as_deref(), key.as_ref(), low, &out)?;
    out.sync_all().map_err(|e| format!("{}: {e}", partial.display()))?;
    let bytes = out.metadata().map_or(0, |m| m.len());
    drop(out);
    fs::rename(&partial, &fin).map_err(|e| format!("{}: {e}", fin.display()))?;
    guard.1 = true;
    fsync_dir(&dest);
    // The snapshot lists the system's paths and times: as private as the image (0600 root).
    let _ = snap_file.set_permissions(fs::Permissions::from_mode(0o600));
    let _ = snap_file.sync_all();
    drop(snap_file);
    fs::rename(&snar_part, &snar_fin)
        .map_err(|e| format!("{name} was kept, but its snapshot could not be: {e} — the next increment will be a full image"))?;
    snap.1 = true;

    let files = prog.files.load(Ordering::Relaxed);
    let (host, kernel) = uname();
    let (encryption, rec) = match &enc { Enc::None => (Value::Null, Value::Null), Enc::Recipient(r) => (json!("recipient"), json!(r)), Enc::Passphrase => (json!("passphrase"), Value::Null) };
    let mut info = json!({"format": "centurion-system-backup", "version": 1, "created": st.iso,
        "host": host, "kernel": kernel, "archive": name, "bytes": bytes, "files": files,
        "compressor": comp_path.file_name().map(|n| n.to_string_lossy().into_owned()), "excludes": excludes,
        "include_home": req["include_home"].as_bool().unwrap_or(false), "tar_status": tcode,
        "messages": prog.msg_count.load(Ordering::Relaxed),
        "level": level_out, "chain": chain, "snapshot": true, "encrypted": age.is_some(), "encryption": encryption, "recipient": rec,
        "rules": rules,
        "parent": tip.as_ref().map(|t| t.image.file_name().unwrap_or_default().to_string_lossy().into_owned())});
    let side = sidecar(&fin);
    crate::write_root_file(&side, info.to_string().as_bytes())
        .map_err(|e| format!("{name} was kept, but its restore metadata could not be saved: {e}"))?;
    let guide = write_guide(&fin, &name, req["include_home"].as_bool().unwrap_or(false), &st.iso, &host, &enc);
    crate::wlog::log("backup", &format!("system_backup {} level {level_out}{}", log_name(&fin),
                                        if age.is_some() { format!(" ({})", enc.label()) } else { String::new() }));

    // An encrypted image is read back with what opens it: the passphrase it was made with, or a secret key
    // sent along for this purpose. Without one it is verified later, from the list.
    let mut verified = Value::Null;
    let can_read = age.is_none() || matches!(&key, Some(Key::Passphrase(_))) || matches!(&key, Some(Key::Identity(_)));
    if req["verify"].as_bool().unwrap_or(false) && can_read {
        read_back(&fin, &mut info, files, low, key.as_ref())?;
        verified = json!(true);
    }
    let removed = prune(&dest, req["keep"].as_u64().unwrap_or(0) as usize, &chain);
    if !removed.is_empty() { crate::wlog::log("backup", &format!("retention removed {}", removed.join(" "))); }
    Ok(json!({"ok": true, "archive": fin, "bytes": bytes, "files": files, "tar_status": tcode,
              "restore_guide": guide,
              "degraded": tcode == 2, "verified": verified, "encrypted": age.is_some(), "encryption": info["encryption"],
              "level": level_out, "chain": chain, "notes": notes,
              "removed": removed, "message_count": prog.msg_count.load(Ordering::Relaxed), "messages": prog.tail(),
              "elapsed": started.elapsed().as_secs()}))
}

/// Snapshots of encrypted images: root-only, here rather than next to the image (a snapshot names every
/// archived path). One per image, named by the image's name and folder.
const PRIVATE_SNAR: &str = "/var/lib/centurion/backup-snar";

/// The snapshot of `archive` while its image is being written.
fn partial_snar_of(archive: &Path) -> PathBuf {
    let snar = snar_of(archive);
    snar.with_file_name(format!(".{}.partial", snar.file_name().unwrap_or_default().to_string_lossy()))
}

/// Marks a `.partial` image as being written: the lock lasts as long as this process or its compressor has the file.
/// Where the filesystem has no locks nobody can take one either, and `clear_leftovers` leaves such files alone.
fn hold_partial(out: &File, partial: &Path) -> Result<(), String> {
    let busy = unsafe { libc::flock(out.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0
        && std::io::Error::last_os_error().kind() == std::io::ErrorKind::WouldBlock;
    // Another backup that starts now may have taken the new file for a leftover, before the lock.
    let gone = !out.metadata().is_ok_and(|a| fs::symlink_metadata(partial).is_ok_and(|b| (a.dev(), a.ino()) == (b.dev(), b.ino())));
    if busy || gone { Err("another backup is starting in this folder — try again".into()) } else { Ok(()) }
}

/// Deletes the `.partial` images a power cut or a kill left in `dir`, with their snapshots: they block a new image of
/// the same day and cannot be continued. Only files with this program's name pattern, of this user (root), that no
/// running backup holds. Returns a note for each.
fn clear_leftovers(dir: &Path) -> Vec<String> {
    let mut notes = Vec::new();
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let file_name = e.file_name();
        let Some(image) = file_name.to_str().and_then(|n| n.strip_suffix(".partial")).filter(|n| is_image_name(n)) else { continue };
        let path = e.path();
        let Ok(f) = fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC).open(&path) else { continue };
        let Ok(m) = f.metadata() else { continue };
        if !m.is_file() || m.uid() != unsafe { libc::geteuid() } { continue; }
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 { continue; }
        // Finished and renamed since it was listed: the name is gone, and what it became stays.
        if !fs::symlink_metadata(&path).is_ok_and(|n| (n.dev(), n.ino()) == (m.dev(), m.ino())) || fs::remove_file(&path).is_err() { continue; }
        let _ = fs::remove_file(partial_snar_of(&dir.join(image)));
        crate::wlog::log("backup", "removed the unfinished image of an interrupted backup");
        notes.push(format!("removed {image}.partial, left by an interrupted backup ({} MiB)", m.len() >> 20));
    }
    notes
}

/// The root-owned snapshot of an image: GNU tar's listed-incremental file, which the next increment starts from.
/// Next to the image, or for an encrypted image in PRIVATE_SNAR (moving such an image makes the next one full).
fn snar_of(archive: &Path) -> PathBuf {
    let name = archive.file_name().unwrap_or_default().to_string_lossy();
    if !name.ends_with(".age") { return PathBuf::from(format!("{}.snar", archive.display())); }
    let dir = archive.parent().map(|d| d.as_os_str().as_bytes().to_vec()).unwrap_or_default();
    // FNV-1a of the folder: stable across runs (unlike std's hasher), and the name alone keeps it readable.
    let h = dir.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, &b| (h ^ b as u64).wrapping_mul(0x0100_0000_01b3));
    PathBuf::from(format!("{PRIVATE_SNAR}/{h:016x}-{name}.snar"))
}

/// A snapshot to continue from: a regular root-owned file, opened without following a symlink (the folder may be
/// the user's, and root copies what it reads into the new snapshot).
fn open_root_snar(path: &Path) -> std::io::Result<File> {
    let f = fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(path)?;
    let m = f.metadata()?;
    if !m.is_file() || (is_root() && m.uid() != 0) {
        return Err(std::io::Error::other("not a root-owned snapshot file"));
    }
    Ok(f)
}

fn sidecar(archive: &Path) -> String { format!("{}.info.json", archive.display()) }

/// The info sidecar of an image. As root only a root-owned, non-symlink sidecar counts (the archive's directory may
/// be the user's: a link there must not make root read, and then copy, another root file).
fn read_info(archive: &Path) -> Option<Value> {
    let side = sidecar(archive);
    let text = if is_root() { crate::read_root_file(&side, 1 << 20) } else { fs::read_to_string(&side).ok() };
    text.and_then(|s| serde_json::from_str::<Value>(&s).ok()).filter(Value::is_object)
}

/// Whether an error of `read_archive` is about the archive's contents, not about the run (cancelled, wrong key,
/// a missing tool).
fn says_damaged(e: &str) -> bool {
    ["the archive is damaged", "tar failed with status", "age could not decrypt"].iter().any(|p| e.starts_with(p))
}

/// Records in the sidecar that an image failed its verification: no increment continues it (`chain_tip`) and
/// retention does not count it as a good one (`prune`). A later successful verification clears it.
fn mark_bad(side: &str, info: &mut Value) {
    info["bad"] = json!(true);
    if let Some(o) = info.as_object_mut() { o.remove("verified"); }
    if let Err(e) = crate::write_root_file(side, info.to_string().as_bytes()) {
        crate::wlog::log("backup", &format!("could not record the failed verification: {e}"));
    }
}

/// Whether this image, or one it needs for a restore, failed its verification.
fn known_bad(archive: &Path) -> bool {
    let bad = |p: &Path| read_info(p).is_some_and(|i| i["bad"] == json!(true));
    bad(archive) || restore_sequence(archive).is_ok_and(|s| s.iter().any(|(p, _)| bad(p)))
}

const IMAGE_EXT: &[&str] = &[".tar.gz.age", ".tar.zst.age", ".tar.xz.age", ".tar.gz", ".tar.zst", ".tar.xz"];

/// What writes.log says about an archive: every user can read that file, so never its directory, and its name only
/// when Centurion chose it.
fn log_name(p: &Path) -> &str {
    p.file_name().and_then(|n| n.to_str()).filter(|n| is_image_name(n)).unwrap_or("an archive")
}

/// `backup-YYYY-MM-DD[_HHMMSS][-iN].tar.<ext>[.age]` — the only names retention ever deletes.
pub(crate) fn is_image_name(n: &str) -> bool {
    let Some(rest) = n.strip_prefix("backup-") else { return false };
    let Some(rest) = IMAGE_EXT.iter().find_map(|e| rest.strip_suffix(e)) else { return false };
    match rest.rfind("-i") {
        Some(p) => is_stamp(&rest[..p]) && !rest[p + 2..].is_empty() && rest[p + 2..].bytes().all(|c| c.is_ascii_digit()),
        None => is_stamp(rest),
    }
}

/// `centurion-config-YYYY-MM-DD_HHMMSS[-tag].tar.gz`, as `config_backup` names them.
pub(crate) fn is_config_name(n: &str) -> bool {
    let Some(rest) = n.strip_prefix("centurion-config-").and_then(|r| r.strip_suffix(".tar.gz")) else { return false };
    rest.len() >= 17 && is_stamp(&rest[..17]) && (rest.len() == 17 || rest.as_bytes()[17] == b'-')
}

/// `YYYY-MM-DD` or `YYYY-MM-DD_HHMMSS`.
fn is_stamp(s: &str) -> bool {
    let b = s.as_bytes();
    let date = b.len() >= 10 && b[..10].iter().enumerate().all(|(i, c)| if i == 4 || i == 7 { *c == b'-' } else { c.is_ascii_digit() });
    date && (b.len() == 10 || (b.len() == 17 && b[10] == b'_' && b[11..].iter().all(u8::is_ascii_digit)))
}

/// The chain an image belongs to: the name of its full image (a full image is its own chain).
fn chain_of(archive: &Path, name: &str) -> String {
    read_info(archive).and_then(|i| i["chain"].as_str().filter(|c| is_image_name(c)).map(str::to_owned))
        .unwrap_or_else(|| name.to_owned())
}

/// Keeps the newest `keep` chains in `dir` (0 = keep everything). A chain is a full image with its increments
/// and is only ever removed whole, so no kept increment is left without the image it continues from. The chain
/// `kept` (the one just made) is always kept and counts as one of them. Chains whose images all failed their
/// verification are the first to go, so they never push out one that can be restored.
fn prune(dir: &Path, keep: usize, kept: &str) -> Vec<String> {
    if keep == 0 { return Vec::new(); }
    // chain → (newest modification time, its images)
    let mut chains: BTreeMap<String, (SystemTime, Vec<String>)> = BTreeMap::new();
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let n = e.file_name().to_string_lossy().into_owned();
        let p = e.path();
        let Ok(m) = fs::symlink_metadata(&p) else { continue };
        if !(m.is_file() && is_image_name(&n)) { continue; }
        let c = chains.entry(chain_of(&p, &n)).or_insert((SystemTime::UNIX_EPOCH, Vec::new()));
        c.0 = c.0.max(m.modified().unwrap_or(SystemTime::UNIX_EPOCH));
        c.1.push(n);
    }
    let mut others: Vec<(bool, SystemTime, String)> = chains.iter().filter(|(c, _)| c.as_str() != kept)
        .map(|(c, v)| (v.1.iter().all(|n| known_bad(&dir.join(n))), v.0, c.clone())).collect();
    others.sort_by_key(|(bad, t, _)| (*bad, std::cmp::Reverse(*t)));
    let mut removed = Vec::new();
    for (_, _, c) in others.into_iter().skip(keep.saturating_sub(1)) {
        for n in &chains[&c].1 {
            let p = dir.join(n);
            if fs::remove_file(&p).is_ok() {
                let _ = fs::remove_file(sidecar(&p));
                let _ = fs::remove_file(snar_of(&p));
                let _ = fs::remove_file(crate::restore_guide::guide_path(&p));
                removed.push(n.clone());
            }
        }
    }
    removed
}

// ── system image: verify / restore ──────────────────────────────────────────

struct ReadResult { files: u64, tar_status: i32, prog: Arc<Progress>, elapsed: u64 }

type Stages = Vec<(Command, Comp)>;

/// The stages between the file and tar, in order: [age -d], then the decompressor.
fn decoders(archive: &Path, comp: Comp, low: bool, key: Option<&Key>) -> Result<(Stages, Vec<AgeAux>), String> {
    let mut stages: Stages = Vec::new();
    let mut auxes: Vec<AgeAux> = Vec::new();
    let inner = if comp == Comp::Age {
        let age = tool("age").ok_or("age is not installed (needed to read an encrypted image)")?;
        let (c, aux) = age_command(&age, low, true, None, key)?;
        stages.push((c, Comp::Age));
        auxes.push(aux);
        inner_comp(archive)?
    } else {
        comp
    };
    if inner != Comp::None {
        let (path, args) = inner.decompressor()?;
        let mut c = command(&path, low);
        c.args(args);
        stages.push((c, inner));
    }
    Ok((stages, auxes))
}

/// tar's exit status, or what went wrong. `kinds` are the stages before tar, whose status is the last one.
fn check_read(status: &[ExitStatus], kinds: &[Comp], prog: &Progress) -> Result<i32, String> {
    let last = || prog.tail().last().map(|l| format!(": {l}")).unwrap_or_default();
    let ts = *status.last().unwrap();
    let tcode = ts.code().ok_or_else(|| format!("tar was killed ({ts})"))?;
    for (i, kind) in kinds.iter().enumerate() {
        let ds = status[i];
        if *kind == Comp::Age && !ds.success() {
            return Err(if prog.has("no identity matched") { "this key does not open the archive".to_string() }
                       else if prog.has("incorrect passphrase") { "this passphrase does not open the archive".to_string() }
                       else if prog.has("passphrase-encrypted") { "the archive is encrypted with a passphrase, not to a key".to_string() }
                       else { format!("age could not decrypt the archive ({ds}){}", last()) });
        }
        // gzip exits 2 for warnings; a decompressor cut off by SIGPIPE after tar
        // finished cleanly had only padding left to write.
        let fine = ds.success() || (*kind == Comp::Gzip && ds.code() == Some(2)) || (ds.signal() == Some(libc::SIGPIPE) && tcode == 0);
        if !fine { return Err(format!("the archive is damaged or truncated (decompressor: {ds}){}", last())); }
    }
    if prog.has("Unexpected EOF") || prog.has("does not look like a tar archive") {
        return Err(format!("the archive is damaged or truncated{}", last()));
    }
    // tar exit 2 is fatal even when extracting into an existing directory:
    // permissions, I/O failures and truncated members can leave a partial system.
    if tcode != 0 { return Err(format!("tar failed with status {tcode}; restore may be incomplete{}", last())); }
    Ok(tcode)
}

/// `[age -d] | <decompressor> | tar -t` (target None) or `… | tar -xp -C target`. Compression comes from the
/// file's magic bytes; an encrypted image is decrypted with `key` first, and its inner compression is read
/// from its name. With `chain`, the tar stream also passes through `ChainRestore` (an image of a chain being
/// restored step by step); `true` = this step is an increment, whose renames and deletions are applied.
/// `only_roots`: refuse a file that somebody other than root could have changed (see `system_restore`).
fn read_archive(archive: &Path, target: Option<&Path>, low: bool, key: Option<&Key>,
                chain: Option<(&mut ChainRestore, bool)>, only_roots: bool) -> Result<ReadResult, String> {
    let tar = tool("tar").ok_or("tar is not installed")?;
    let file = File::open(archive).map_err(|e| format!("{}: {e}", archive.display()))?;
    if only_roots && !roots_file(&file) { return Err(format!("{} was replaced while the restore was running", archive.display())); }
    let total = file.metadata().map_or(0, |m| m.len());
    let comp = Comp::from_magic(&file);
    let phase = if target.is_some() { "restore" } else { "verify" };
    let prog = Arc::new(Progress::default());
    let (stages, mut auxes) = decoders(archive, comp, low, key)?;
    let kinds: Vec<Comp> = stages.iter().map(|(_, k)| *k).collect();
    let mut kids: Vec<Child> = Vec::new();
    let mut readers = Vec::new();
    // The children read through a duplicate of `file`: one shared offset, so
    // our own descriptor tells how far into the archive they are.
    let mut src: Box<dyn Read + Send> = Box::new(file.try_clone().map_err(|e| e.to_string())?);
    let mut src_stdio: Option<Stdio> = Some(Stdio::from(file.try_clone().map_err(|e| e.to_string())?));
    for (mut c, _) in stages {
        c.stdin(src_stdio.take().unwrap()).stdout(Stdio::piped()).stderr(Stdio::piped());
        let mut ch = match spawn(c, "decompressor") {
            Ok(ch) => ch,
            Err(e) => { kill_and_wait(&mut kids); return Err(e); }
        };
        for a in &mut auxes { a.key_pipe = None; }  // age holds its own copy now
        readers.push(reader(ch.stderr.take().unwrap(), prog.clone(), false));
        let out = ch.stdout.take().unwrap();
        src_stdio = Some(Stdio::from(out.try_clone_fd()?));
        src = Box::new(out);
        kids.push(ch);
    }
    let mut tc = command(&tar, low);
    match target {
        Some(t) => {
            // No --listed-incremental here: see ChainRestore for why the deletions are not tar's.
            tc.args(["--acls", "--xattrs", "--xattrs-include=*", "--numeric-owner", "-xvpf", "-"]);
            tc.arg("-C").arg(t);
        }
        None => { tc.args(["-tf", "-"]); }
    }
    let tee = chain.is_some();
    tc.stdin(if tee { drop(src_stdio.take()); Stdio::piped() } else { src_stdio.take().unwrap() })
        .stdout(Stdio::piped()).stderr(Stdio::piped());
    if !tee { drop(src); src = Box::new(std::io::empty()); }
    let mut t = match spawn(tc, "tar") {
        Ok(t) => t,
        Err(e) => { kill_and_wait(&mut kids); return Err(e); }
    };
    readers.push(reader(t.stdout.take().unwrap(), prog.clone(), true));
    readers.push(reader(t.stderr.take().unwrap(), prog.clone(), false));
    let sink = t.stdin.take();
    kids.push(t);

    let started = Instant::now();
    let fd = file.as_raw_fd();
    let (status, scanned) = std::thread::scope(|sc| {
        let handle = match (chain, sink) {
            (Some((state, apply)), Some(sink)) => Some(sc.spawn(move || state.pass(src, sink, apply).map(|s| (s, state, apply)))),
            _ => None,
        };
        let status = wait_all(&mut kids, || {
            let pos = unsafe { libc::lseek(fd, 0, libc::SEEK_CUR) }.max(0) as u64;
            crate::emit(&json!({"event": "progress", "phase": phase, "bytes": pos, "total": total,
                                "files": prog.files.load(Ordering::Relaxed), "current": prog.current.lock().unwrap_or_else(|e| e.into_inner()).clone(),
                                "elapsed": started.elapsed().as_secs()}));
        });
        (status, handle.and_then(|h| h.join().ok()))
    });
    drop(auxes);
    for r in readers { let _ = r.join(); }
    if cancelled() { return Err("cancelled".into()); }
    let tcode = check_read(&status, &kinds, &prog)?;
    // tar has finished this step: now the deletions it recorded, then what it brought in becomes "known".
    if let Some((s, state, apply)) = scanned.transpose().map_err(|e| format!("reading the archive stream: {e}"))? {
        state.finish(s, apply);
    }
    Ok(ReadResult { files: prog.files.load(Ordering::Relaxed), tar_status: tcode, prog, elapsed: started.elapsed().as_secs() })
}

trait TryCloneFd { fn try_clone_fd(&self) -> Result<OwnedFd, String>; }
impl TryCloneFd for std::process::ChildStdout {
    fn try_clone_fd(&self) -> Result<OwnedFd, String> {
        let fd = unsafe { libc::fcntl(self.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 3) };
        if fd < 0 { return Err(std::io::Error::last_os_error().to_string()); }
        Ok(unsafe { OwnedFd::from_raw_fd(fd) })
    }
}

// ── chain restore: renames and deletions, done safely ─────────────────────────

/// One restore of an image chain (full image, then each increment). It remembers every path the chain has
/// put into the target (hashed), so an increment can delete what was deleted on the system between two
/// images — and nothing else: not files the target had of its own, not what the images excluded (/home/*,
/// /mnt/*…), never across a mount point, never through a symbolic link. Directory renames recorded by an
/// increment are applied before tar writes into the new name.
struct ChainRestore {
    root: OwnedFd,
    /// File system of the target: renames and deletions never reach a directory on another one.
    root_dev: libc::dev_t,
    hasher: std::collections::hash_map::RandomState,
    known: HashSet<u64>,
    deleted: u64,
    renamed: u64,
    notes: Vec<String>,
    /// Some stream could not be read: its paths are missing from `known`, so later deletions are fewer.
    partial: bool,
}

/// What one pass over a stream found.
struct Scanned { members: Vec<u64>, dumpdirs: Vec<tarscan::Dumpdir>, broken: bool }

impl ChainRestore {
    fn new(target: &Path) -> Result<ChainRestore, String> {
        let c = std::ffi::CString::new(target.as_os_str().as_bytes()).map_err(|e| e.to_string())?;
        let fd = unsafe { libc::open(c.as_ptr(), libc::O_RDONLY | libc::O_DIRECTORY | libc::O_CLOEXEC) };
        if fd < 0 { return Err(format!("{}: {}", target.display(), std::io::Error::last_os_error())); }
        let root = unsafe { OwnedFd::from_raw_fd(fd) };
        let root_dev = fstat(&root).map(|s| s.st_dev).ok_or_else(|| format!("{}: {}", target.display(), std::io::Error::last_os_error()))?;
        Ok(ChainRestore { root, root_dev, hasher: Default::default(), known: HashSet::new(),
                          deleted: 0, renamed: 0, notes: Vec::new(), partial: false })
    }

    fn hash(&self, p: &[u8]) -> u64 { let mut h = self.hasher.build_hasher(); h.write(p); h.finish() }

    fn note(&mut self, n: String) { if self.notes.len() < 50 { self.notes.push(n); } }

    /// Copies `src` to tar's stdin, reading the headers on the way. Renames are applied the moment their
    /// listing is complete, before the bytes that follow reach tar.
    fn pass(&mut self, mut src: Box<dyn Read + Send>, mut sink: std::process::ChildStdin, apply: bool) -> std::io::Result<Scanned> {
        let mut scan = tarscan::Scanner::new();
        let mut out = Scanned { members: Vec::new(), dumpdirs: Vec::new(), broken: false };
        let mut buf = vec![0u8; 256 << 10];
        loop {
            let n = match src.read(&mut buf) { Ok(0) => break, Ok(n) => n, Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue, Err(e) => return Err(e) };
            let mut events = Vec::new();
            scan.feed(&buf[..n], &mut |e| events.push(e));
            for e in events {
                match e {
                    tarscan::Event::Member(m) => out.members.push(self.hash(&m)),
                    tarscan::Event::Dumpdir(d) => {
                        if apply && d.ok { for (o, n) in &d.renames { self.rename(o, n); } }
                        out.dumpdirs.push(d);
                    }
                }
            }
            if sink.write_all(&buf[..n]).is_err() { break; }  // tar stopped reading: its status tells why
            if cancelled() { break; }
        }
        out.broken = !scan.complete();
        Ok(out)
    }

    /// After tar finished a step: an increment's deletions, then everything it brought counts as the chain's.
    fn finish(&mut self, s: Scanned, apply: bool) {
        if s.broken {
            self.partial = true;
            self.note("part of an archive could not be read for its directory listings: nothing was deleted for it".into());
        } else if apply {
            for d in s.dumpdirs.iter().filter(|d| d.ok) { self.purge(d); }
        }
        self.known.extend(s.members);
    }

    /// A directory of the target by its archive path, on the target's own file system. Err(true): the path
    /// goes through a mount point (another file system); Err(false): it cannot be opened.
    fn open_dir(&self, rel: &[u8]) -> Result<OwnedFd, bool> {
        let mut cur = dup(&self.root).ok_or(false)?;
        if rel.is_empty() { return Ok(cur); }
        if !tarscan::plain_path(rel) { return Err(false); }
        for comp in rel.split(|&b| b == b'/') {
            cur = open_at(&cur, comp).ok_or(false)?;
            if fstat(&cur).map(|s| s.st_dev) != Some(self.root_dev) { return Err(true); }
        }
        Ok(cur)
    }

    /// Deletes the entries of directory `d.dir` that the chain restored earlier and that this increment's
    /// listing no longer has.
    fn purge(&mut self, d: &tarscan::Dumpdir) {
        let dir = match self.open_dir(&d.dir) {
            Ok(dir) => dir,
            Err(true) => {
                self.note(format!("/{}: on another file system (a mount point): nothing deleted there", String::from_utf8_lossy(&d.dir)));
                return;
            }
            Err(false) => return,
        };
        let dev = self.root_dev;
        let present: HashSet<&[u8]> = d.names.iter().map(|n| n.as_slice()).collect();
        for name in list_dir(&dir) {
            if present.contains(name.as_slice()) { continue; }
            let path = join(&d.dir, &name);
            if self.known.contains(&self.hash(&path)) { self.remove(&dir, &name, &path, dev, 0); }
        }
    }

    /// Removes `name` (in `parent`) if the chain put it there; a directory only with what it alone holds.
    fn remove(&mut self, parent: &OwnedFd, name: &[u8], path: &[u8], parent_dev: libc::dev_t, depth: u32) -> bool {
        let Ok(c) = std::ffi::CString::new(name) else { return false };
        let Some(st) = fstatat(parent, &c) else { return false };
        if st.st_mode & libc::S_IFMT == libc::S_IFDIR {
            if st.st_dev != parent_dev {
                self.note(format!("/{}: a mount point, kept", String::from_utf8_lossy(path)));
                return false;
            }
            if depth > 64 { return false; }
            let Some(fd) = open_at(parent, name) else { return false };
            let mut all = true;
            for child in list_dir(&fd) {
                let cp = join(path, &child);
                all &= self.known.contains(&self.hash(&cp)) && self.remove(&fd, &child, &cp, st.st_dev, depth + 1);
            }
            if all && unsafe { libc::unlinkat(parent.as_raw_fd(), c.as_ptr(), libc::AT_REMOVEDIR) } == 0 {
                self.deleted += 1;
                return true;
            }
            self.note(format!("/{}: deleted between the images, kept because it holds files the images do not have",
                              String::from_utf8_lossy(path)));
            return false;
        }
        let ok = unsafe { libc::unlinkat(parent.as_raw_fd(), c.as_ptr(), 0) } == 0;
        if ok { self.deleted += 1; }
        ok
    }

    /// A directory renamed between two images: moved inside the target, if the chain made the old one and
    /// nothing is in the way. What was known under the old name is known under the new one.
    fn rename(&mut self, old: &[u8], new: &[u8]) {
        let split = |p: &[u8]| -> Option<(Vec<u8>, Vec<u8>)> {
            if !tarscan::plain_path(p) { return None; }
            let i = p.iter().rposition(|&b| b == b'/');
            Some(match i { Some(i) => (p[..i].to_vec(), p[i + 1..].to_vec()), None => (Vec::new(), p.to_vec()) })
        };
        let show = |p: &[u8]| String::from_utf8_lossy(p).into_owned();
        let (Some((op, on)), Some((np, nn))) = (split(old), split(new)) else { return };
        let done = (|| {
            if !self.known.contains(&self.hash(old)) { return None; }
            let (od, nd) = (self.open_dir(&op).ok()?, self.open_dir(&np).ok()?);
            let (oc, nc) = (std::ffi::CString::new(on).ok()?, std::ffi::CString::new(nn).ok()?);
            let st = fstatat(&od, &oc)?;
            if st.st_mode & libc::S_IFMT != libc::S_IFDIR || fstatat(&nd, &nc).is_some() { return Some(false); }
            Some(unsafe { libc::renameat(od.as_raw_fd(), oc.as_ptr(), nd.as_raw_fd(), nc.as_ptr()) } == 0)
        })();
        if done == Some(true) {
            self.renamed += 1;
            if let Ok(fd) = self.open_dir(new) { self.rekey(&fd, old, new, 0); }
        } else {
            self.note(format!("/{} → /{}: rename recorded by the image not applied (not restored by it, or the new name exists)", show(old), show(new)));
        }
    }

    fn rekey(&mut self, dir: &OwnedFd, old: &[u8], new: &[u8], depth: u32) {
        if depth > 64 { return; }
        self.known.insert(self.hash(new));
        for child in list_dir(dir) {
            let (o, n) = (join(old, &child), join(new, &child));
            if !self.known.contains(&self.hash(&o)) { continue; }
            self.known.insert(self.hash(&n));
            if let Some(fd) = open_at(dir, &child) { self.rekey(&fd, &o, &n, depth + 1); }
        }
    }
}

fn join(dir: &[u8], name: &[u8]) -> Vec<u8> { if dir.is_empty() { name.to_vec() } else { [dir, b"/", name].concat() } }

fn dup(fd: &OwnedFd) -> Option<OwnedFd> {
    let n = unsafe { libc::fcntl(fd.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 3) };
    (n >= 0).then(|| unsafe { OwnedFd::from_raw_fd(n) })
}

/// A directory below `dir`, never through a symbolic link.
fn open_at(dir: &OwnedFd, name: &[u8]) -> Option<OwnedFd> {
    let c = std::ffi::CString::new(name).ok()?;
    let fd = unsafe { libc::openat(dir.as_raw_fd(), c.as_ptr(), libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC) };
    (fd >= 0).then(|| unsafe { OwnedFd::from_raw_fd(fd) })
}

fn fstat(fd: &OwnedFd) -> Option<libc::stat> {
    let mut st: libc::stat = unsafe { std::mem::zeroed() };
    (unsafe { libc::fstat(fd.as_raw_fd(), &mut st) } == 0).then_some(st)
}

fn fstatat(dir: &OwnedFd, name: &std::ffi::CStr) -> Option<libc::stat> {
    let mut st: libc::stat = unsafe { std::mem::zeroed() };
    (unsafe { libc::fstatat(dir.as_raw_fd(), name.as_ptr(), &mut st, libc::AT_SYMLINK_NOFOLLOW) } == 0).then_some(st)
}

fn list_dir(dir: &OwnedFd) -> Vec<Vec<u8>> {
    let mut out = Vec::new();
    let Some(d) = dup(dir) else { return out };
    let dp = unsafe { libc::fdopendir(d.as_raw_fd()) };
    if dp.is_null() { return out; }
    std::mem::forget(d);  // closedir closes it
    loop {
        let e = unsafe { libc::readdir(dp) };
        if e.is_null() { break; }
        let name = unsafe { std::ffi::CStr::from_ptr((*e).d_name.as_ptr()) }.to_bytes();
        if name != b"." && name != b".." { out.push(name.to_vec()); }
    }
    unsafe { libc::closedir(dp) };
    out
}

/// {"op":"verify","archive":"/…"} or {"op":"verify","archives":["/…", …]} — reads whole archives back (compressed
/// stream + tar structure) and compares the entry count with the one recorded when each was made. An encrypted
/// image needs its key or passphrase ({"identity":…} / {"passphrase":…}). Several archives: one result per archive.
/// An increment is also checked for the images it continues (`chain_error`): alone it restores nothing.
pub fn verify(req: &Value) -> Value {
    let key = match key_of(req) { Ok(k) => k, Err(e) => return fail(e) };
    let low = req["low_priority"].as_bool().unwrap_or(true);
    if let Some(list) = req["archives"].as_array() {
        if list.is_empty() || list.len() > 64 { return fail("choose between 1 and 64 archives"); }
        let results: Vec<Value> = list.iter().map(|a| verify_one(a, key.as_ref(), low)).collect();
        return json!({"ok": results.iter().all(|r| r["ok"] == json!(true)), "results": results});
    }
    verify_one(&req["archive"], key.as_ref(), low)
}

fn verify_one(archive_v: &Value, key: Option<&Key>, low: bool) -> Value {
    let archive = match abs_file(archive_v) { Ok(a) => a, Err(e) => return fail(e) };
    if key.is_none() && sniff(&archive) == Comp::Age {
        return json!({"ok": false, "needs_key": true, "archive": archive, "error": "the archive is encrypted: its passphrase or age key is needed"});
    }
    crate::emit(&json!({"event": "start", "phase": "verify", "archive": archive}));
    let r = match read_archive(&archive, None, low, key, None, false) {
        Ok(r) => r,
        Err(e) => {
            if let Some(mut i) = read_info(&archive).filter(|_| is_root() && says_damaged(&e)) { mark_bad(&sidecar(&archive), &mut i); }
            let mut f = fail(e);
            f["archive"] = json!(archive);
            return f;
        }
    };
    let side = sidecar(&archive);
    let mut info = read_info(&archive);
    if let Some(expect) = info.as_ref().and_then(|i| i["files"].as_u64()) {
        if expect != r.files {
            if let Some(i) = info.as_mut().filter(|_| is_root()) { mark_bad(&side, i); }
            let mut f = fail(format!("{} entries recorded when the backup was made, {} read back", expect, r.files));
            f["archive"] = json!(archive);
            return f;
        }
    }
    let chain_error = restore_sequence(&archive).err();
    if let Some(i) = info.as_mut().filter(|_| is_root()) {
        i["verified"] = json!(stamp().iso);
        if let Some(o) = i.as_object_mut() { o.remove("bad"); }
        let _ = crate::write_root_file(&side, i.to_string().as_bytes());
    }
    json!({"ok": true, "archive": archive, "files": r.files, "compared": info.is_some(), "elapsed": r.elapsed, "chain_error": chain_error})
}

/// The archives to unpack, in order, to restore `archive`: its full image, then every increment up to it.
/// The flag marks an increment. A full image is restored alone.
fn restore_sequence(archive: &Path) -> Result<Vec<(PathBuf, bool)>, String> {
    let info = read_info(archive).unwrap_or(Value::Null);
    let level = info["level"].as_u64().unwrap_or(0);
    let named_increment = archive.file_name().and_then(|name| name.to_str())
        .and_then(|name| IMAGE_EXT.iter().find_map(|ext| name.strip_suffix(ext)))
        .and_then(|stem| stem.rsplit_once("-i"))
        .filter(|(base, _)| base.strip_prefix("backup-").is_some_and(is_stamp))
        .filter(|(_, suffix)| !suffix.is_empty() && suffix.bytes().all(|c| c.is_ascii_digit()));
    if let Some((_, suffix)) = named_increment {
        if level == 0 || suffix.parse::<u64>().ok() != Some(level) {
            return Err(format!("{}: missing or inconsistent increment metadata", archive.display()));
        }
    }
    if level == 0 { return Ok(vec![(archive.to_path_buf(), false)]); }
    if level > MAX_LEVEL { return Err(format!("{}: increment {level} is beyond the chain limit", archive.display())); }
    let chain = info["chain"].as_str().filter(|c| is_image_name(c))
        .ok_or("this increment does not name its full image: restore the full image instead")?.to_owned();
    let dir = archive.parent().ok_or("the archive has no folder")?;
    // Each increment names the image it continued ("parent"): follow those links, so two increments of the
    // same level (an image made again after its snapshot was lost) cannot be mixed up.
    if info["parent"].is_string() {
        let mut seq = vec![(archive.to_path_buf(), true)];
        let (mut inf, mut l) = (info.clone(), level);
        while l > 0 {
            let p = inf["parent"].as_str().filter(|n| is_image_name(n)).map(|n| dir.join(n))
                .ok_or_else(|| format!("increment {l} of this chain does not name the image it continues"))?;
            inf = read_info(&p).filter(|_| fs::symlink_metadata(&p).is_ok_and(|m| m.is_file()))
                .filter(|i| i["chain"].as_str() == Some(chain.as_str()) && i["level"].as_u64() == Some(l - 1))
                .ok_or_else(|| format!("increment {} of this chain is missing from {}", l - 1, dir.display()))?;
            l -= 1;
            seq.push((p, l > 0));
        }
        seq.reverse();
        return Ok(seq);
    }
    let mut found: Vec<Option<PathBuf>> = vec![None; level as usize + 1];
    for e in fs::read_dir(dir).map_err(|e| format!("{}: {e}", dir.display()))?.flatten() {
        let n = e.file_name().to_string_lossy().into_owned();
        let p = e.path();
        if !is_image_name(&n) { continue; }
        let Some(inf) = read_info(&p) else { continue };
        if inf["chain"].as_str() != Some(chain.as_str()) { continue; }
        if let Some(l) = inf["level"].as_u64().filter(|&l| l <= level) {
            if found[l as usize].is_none() { found[l as usize] = Some(p); }
        }
    }
    found.into_iter().enumerate()
        .map(|(l, p)| p.map(|p| (p, l > 0)).ok_or_else(|| format!("increment {l} of this chain is missing from {}", dir.display())))
        .collect()
}

/// What every image of `seq` needs, checked before the first one is unpacked. Each image is a stream of its own and
/// a chain may mix them (an increment can be made with another compressor or level than the image it continues, and
/// an encrypted chain names each image's compression only in its file name), so a missing decompressor, a key that
/// does not open a later image or a file that is not what its name says would otherwise surface at step 3, after
/// steps 1–2 had overwritten the target — which may be the running system.
fn restore_preflight(seq: &[(PathBuf, bool)], key: Option<&Key>) -> Result<(), String> {
    tool("tar").ok_or("tar is not installed")?;
    for (i, (file, _)) in seq.iter().enumerate() {
        let at = |e: String| if seq.len() > 1 { format!("{} (step {} of {}): {e}", file.display(), i + 1, seq.len()) } else { format!("{}: {e}", file.display()) };
        let f = File::open(file).map_err(|e| at(e.to_string()))?;
        let comp = Comp::from_magic(&f);
        let inner = if comp == Comp::Age {
            tool("age").ok_or_else(|| at("age is not installed (needed to read an encrypted image)".into()))?;
            let inner = inner_comp(file).map_err(at)?;
            let head = key.map(|k| age_head(file, k, 6)).unwrap_or_default();
            if head.is_empty() { return Err(at("this key or passphrase does not open the archive".into())); }
            // The name is the only record of what is inside the encryption: it must match the bytes.
            if Comp::from_bytes(&head) != inner { return Err(at("the compression inside the encryption is not what the file name says".into())); }
            inner
        } else {
            let named = file.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
            if comp == Comp::None && is_image_name(&named) { return Err(at("the archive is empty or not compressed the way its name says".into())); }
            comp
        };
        if inner != Comp::None { inner.decompressor().map_err(at)?; }
    }
    Ok(())
}

fn roots_file(f: &File) -> bool { f.metadata().is_ok_and(|m| m.is_file() && m.uid() == 0 && m.mode() & 0o022 == 0) }

/// Lies in the target while a system restore unpacks into it; one that stays says the restore did not finish.
pub const RESTORE_INCOMPLETE: &str = "CENTURION-RESTORE-INCOMPLETE";

fn mark_incomplete(target: &Path, archive: &Path) -> std::io::Result<()> {
    let mut f = fs::OpenOptions::new().write(true).create(true).truncate(true).mode(0o644).custom_flags(libc::O_NOFOLLOW)
        .open(target.join(RESTORE_INCOMPLETE))?;
    writeln!(f, "Centurion was restoring {} here and did not finish: files are missing or a mix of old and new. Restore again.", archive.display())?;
    f.sync_all()?;
    File::open(target)?.sync_all()
}

/// {"op":"system_restore","archive":"/…","target":"/mnt/gentoo","confirm":"/mnt/gentoo","identity":"AGE-SECRET-KEY-1…"}
/// `confirm` must repeat the target: a request cannot restore somewhere by accident.
/// Images are made by root for root only. One that belongs to another user, or that others may write, may have been
/// changed since: the answer then has "needs_confirm" and nothing is written; "confirm_owner": true restores it.
pub fn system_restore(req: &Value) -> Value {
    let (archive, target) = match (abs_file(&req["archive"]), abs_dir(&req["target"], "target")) {
        (Ok(a), Ok(t)) => (a, t),
        (Err(e), _) | (_, Err(e)) => return fail(e),
    };
    if req["confirm"].as_str().map(Path::new) != Some(target.as_path()) {
        return fail(format!("confirm must repeat the resolved target ({})", target.display()));
    }
    let key = match key_of(req) { Ok(k) => k, Err(e) => return fail(e) };
    let seq = match restore_sequence(&archive) { Ok(s) => s, Err(e) => return fail(e) };
    if key.is_none() && seq.iter().any(|(f, _)| sniff(f) == Comp::Age) {
        return json!({"ok": false, "needs_key": true, "archive": archive, "error": "the archive is encrypted: its passphrase or age key is needed"});
    }
    if let Err(e) = restore_preflight(&seq, key.as_ref()) { return fail(format!("{e} — nothing was written to {}", target.display())); }
    let only_roots = req["confirm_owner"].as_bool() != Some(true);
    let foreign: Vec<String> = seq.iter().filter(|(f, _)| !File::open(f).is_ok_and(|f| roots_file(&f))).map(|(f, _)| f.display().to_string()).collect();
    if only_roots && !foreign.is_empty() {
        return json!({"ok": false, "needs_confirm": true, "archive": archive, "foreign": foreign,
                      "error": format!("not owned by root, so it may have been changed since it was made: {}", foreign.join(", "))});
    }
    crate::wlog::log("backup", &format!("system_restore {}{}", log_name(&archive),
                                        if seq.len() > 1 { format!(" ({} steps)", seq.len()) } else { String::new() }));
    crate::emit(&json!({"event": "start", "phase": "restore", "archive": archive, "target": target, "steps": seq.len(),
                        "command": format!("tar --acls --xattrs --xattrs-include='*' --numeric-owner -xpf {} -C {}", archive.display(), target.display())}));
    let low = req["low_priority"].as_bool().unwrap_or(false);
    let (mut files, mut elapsed, mut degraded) = (0u64, 0u64, false);
    let mut messages: Vec<String> = Vec::new();
    let mut message_count = 0u64;
    // A chain is restored through ChainRestore: the increments' renames and deletions, limited to what the chain restored.
    let mut chain = if seq.len() > 1 {
        match ChainRestore::new(&target) { Ok(c) => Some(c), Err(e) => return fail(e) }
    } else { None };
    if let Err(e) = mark_incomplete(&target, &archive) { return fail(format!("{}: {e} — nothing was restored", target.display())); }
    let stopped = |e: String| fail(format!("{e} — {} is only partly restored; the file {RESTORE_INCOMPLETE} in it says so", target.display()));
    for (i, (file, incremental)) in seq.iter().enumerate() {
        if seq.len() > 1 {
            crate::emit(&json!({"event": "start", "phase": "restore", "archive": file, "step": i + 1, "steps": seq.len()}));
        }
        let r = match read_archive(file, Some(&target), low, key.as_ref(), chain.as_mut().map(|c| (c, *incremental)), only_roots) {
            Ok(r) => r,
            Err(e) => return stopped(if seq.len() > 1 { format!("{} (step {} of {}): {e}", file.display(), i + 1, seq.len()) } else { e }),
        };
        files += r.files;
        elapsed += r.elapsed;
        degraded |= r.tar_status != 0;
        message_count += r.prog.msg_count.load(Ordering::Relaxed);
        messages = r.prog.tail();
    }
    let (deleted, renamed, notes) = chain.as_ref().map_or((0, 0, Vec::new()), |c| (c.deleted, c.renamed, c.notes.clone()));
    if deleted + renamed > 0 { crate::wlog::log("backup", &format!("system_restore: {deleted} deleted, {renamed} renamed as the increments recorded")); }
    let mut created = Vec::new();
    for (d, mode) in MOUNT_POINTS {
        let p = target.join(d);
        if fs::symlink_metadata(&p).is_err() && fs::create_dir(&p).is_ok() {
            let _ = fs::set_permissions(&p, fs::Permissions::from_mode(*mode));
            created.push(format!("/{d}"));
        }
    }
    unsafe { libc::sync(); }
    let _ = fs::remove_file(target.join(RESTORE_INCOMPLETE));  // only now: everything is on the disk
    json!({"ok": true, "archive": archive, "target": target, "files": files, "steps": seq.len(),
           "degraded": degraded, "created_dirs": created, "deleted": deleted, "renamed": renamed, "notes": notes,
           "message_count": message_count, "messages": messages, "elapsed": elapsed})
}

// ── Centurion configuration backup ────────────────────────────────────────────────

fn xdg(var: &str, fallback: &str) -> Option<PathBuf> {
    std::env::var_os(var).map(PathBuf::from).filter(|p| p.is_absolute())
        .or_else(|| std::env::var_os("HOME").map(PathBuf::from).filter(|p| p.is_absolute()).map(|h| h.join(fallback)))
}
/// Directories under $XDG_CONFIG_HOME that hold Centurion data (the Ryzen tab shares
/// its profile folder with the standalone Curve Optimizer applet).
const USER_CONFIG_DIRS: &[&str] = &["centurion", "ryzen-curve-optimizer"];
/// Permission grants kept under $XDG_CONFIG_HOME, relative to it: the screen-sharing portal's restore token
/// (gui/src/screenportal.cpp) lets Centurion capture the screen without asking again. It belongs to this login on
/// this machine: it is never copied into a backup, restored from one or shown in a comparison.
pub(crate) const USER_CONFIG_PRIVATE: &[&str] = &["centurion/screen-restore-token"];

/// `rel`: a path under $XDG_CONFIG_HOME ("centurion/…"). True for the permission grants above.
pub(crate) fn private_user_file(rel: &str) -> bool { USER_CONFIG_PRIVATE.contains(&rel) }
fn config_home() -> Option<PathBuf> { xdg("XDG_CONFIG_HOME", ".config") }
fn user_state() -> Option<PathBuf> { xdg("XDG_STATE_HOME", ".local/state").map(|p| p.join("centurion")) }

#[derive(Default)]
struct Copier { files: u64, bytes: u64, skipped: Vec<String>, unread: Vec<PathBuf>, unread_overflow: bool, links: bool,
                /// Copy next to the destination and rename: a live file is never left half-written.
                atomic: bool,
                /// Source paths that are left out silently (permission grants, never copied).
                private: Vec<PathBuf> }

impl Copier {
    /// Copies a file or tree. The path named by the caller is followed if it
    /// is a symlink (/usr/src/linux); links inside a tree are copied as links
    /// (`links`) or left out. Unreadable or oversized entries are listed.
    fn copy(&mut self, src: &Path, dst: &Path, depth: u32) {
        if crate::distro::PROFILE_SKIP.iter().any(|p| src == Path::new(p)) || self.private.iter().any(|p| p == src) { return; }
        let md = match if depth == 0 { fs::metadata(src) } else { fs::symlink_metadata(src) } {
            Ok(m) => m,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return,
            Err(e) => return self.skip(src, &e.to_string()),
        };
        let ft = md.file_type();
        if ft.is_symlink() {
            if self.links { if let Ok(t) = fs::read_link(src) { let _ = std::os::unix::fs::symlink(t, dst); } }
        } else if ft.is_dir() {
            if depth > 16 { return self.skip(src, "too deep"); }
            let rd = match fs::read_dir(src) { Ok(r) => r, Err(e) => return self.skip(src, &e.to_string()) };
            if fs::create_dir_all(dst).is_err() { return self.skip(src, "cannot stage"); }
            let mut names = Vec::new();
            for entry in rd {
                match entry {
                    Ok(e) => names.push(e.file_name()),
                    Err(e) => self.skip(src, &e.to_string()),
                }
            }
            names.sort();
            for n in names { self.copy(&src.join(&n), &dst.join(&n), depth + 1); }
        } else if ft.is_file() {
            if md.len() > MAX_FILE || self.bytes + md.len() > MAX_STAGE { return self.skip(src, "too large"); }
            if let Some(p) = dst.parent() { let _ = fs::create_dir_all(p); }
            match if self.atomic { copy_atomic(src, dst) } else { fs::copy(src, dst) } {
                Ok(n) => { self.files += 1; self.bytes += n; }
                Err(e) => self.skip(src, &e.to_string()),
            }
        }
    }
    fn skip(&mut self, p: &Path, why: &str) {
        if self.skipped.len() < 200 { self.skipped.push(format!("{} ({why})", p.display())); }
        if self.unread.len() < 1000 { self.unread.push(p.to_path_buf()); } else { self.unread_overflow = true; }
    }
}

/// `fs::copy` through a temporary file and a rename. A destination that is a symlink keeps being one.
fn copy_atomic(src: &Path, dst: &Path) -> std::io::Result<u64> {
    let dst = fs::canonicalize(dst).unwrap_or_else(|_| dst.to_path_buf());
    let mut tmp = dst.clone().into_os_string();
    tmp.push(format!(".{}.tmp", std::process::id()));
    let r = fs::copy(src, &tmp).and_then(|n| File::open(&tmp)?.sync_all().map(|_| n)).and_then(|n| fs::rename(&tmp, &dst).map(|_| n));
    if r.is_err() { let _ = fs::remove_file(&tmp); }
    r
}

fn write_text(p: &Path, body: &str) { if let Some(d) = p.parent() { let _ = fs::create_dir_all(d); } let _ = fs::write(p, body); }

/// Generated part of the system profile: facts no config file holds.
fn profile_facts(dir: &Path) {
    let (host, kernel) = uname();
    write_text(&dir.join("uname.txt"), &format!("host: {host}\nkernel: {kernel}\n"));
    for (name, src) in [("cmdline.txt", "/proc/cmdline"), ("mounts.txt", "/proc/mounts"), ("partitions.txt", "/proc/partitions"),
                        ("swaps.txt", "/proc/swaps")] {
        if let Ok(s) = fs::read_to_string(src) { write_text(&dir.join(name), &s); }
    }
    write_text(&dir.join("cpu.txt"), crate::cpuinfo_head());
    let dmi: String = ["sys_vendor", "product_name", "product_version", "product_family", "board_name", "bios_version",
                       "bios_date", "ec_firmware_release"].iter()
        .filter_map(|f| crate::read_trimmed(&Path::new("/sys/class/dmi/id").join(f)).ok().map(|v| format!("{f}: {v}\n"))).collect();
    write_text(&dir.join("dmi.txt"), &dmi);
    if let Ok(m) = fs::read_to_string("/proc/modules") {
        let mut names: Vec<&str> = m.lines().filter_map(|l| l.split_whitespace().next()).collect();
        names.sort_unstable();
        write_text(&dir.join("modules.txt"), &(names.join("\n") + "\n"));
    }
    let _ = fs::copy("/proc/config.gz", dir.join("running-kernel-config.gz"));
    // Installed packages from this distribution's package database (Portage VDB, pacman, dpkg, rpm, xbps, apk),
    // and the ones asked for by name (world set, pacman's explicit, apt's manual, apk's world).
    let family = crate::distro::this_family();
    write_text(&dir.join("distro.txt"), &format!("family: {}\n", if family.is_empty() { "unknown" } else { family }));
    let pkgs = crate::distro::installed_packages(family);
    if !pkgs.is_empty() { write_text(&dir.join("packages.txt"), &(pkgs.join("\n") + "\n")); }
    let explicit = crate::distro::explicit_packages(family);
    if !explicit.is_empty() { write_text(&dir.join("packages-explicit.txt"), &(explicit.join("\n") + "\n")); }
    let foreign = crate::distro::foreign_packages(family);
    if !foreign.is_empty() { write_text(&dir.join("packages-foreign.txt"), &(foreign.join("\n") + "\n")); }
    if family == "nixos" {
        // Which generation runs, and the ones that can be booted back to (system-N-link -> store path).
        if let Ok(v) = fs::read_to_string("/run/current-system/nixos-version") { write_text(&dir.join("nixos-version.txt"), &v); }
        let mut gens: Vec<(u64, String)> = fs::read_dir("/nix/var/nix/profiles").into_iter().flatten().flatten().filter_map(|e| {
            let n = e.file_name().into_string().ok()?;
            let num = n.strip_prefix("system-")?.strip_suffix("-link")?.parse::<u64>().ok()?;
            Some((num, format!("{n} -> {}", fs::read_link(e.path()).ok()?.display())))
        }).collect();
        gens.sort();
        if !gens.is_empty() { write_text(&dir.join("nixos-generations.txt"), &(gens.into_iter().map(|(_, l)| l).collect::<Vec<_>>().join("\n") + "\n")); }
    }
}

fn safe_tag(v: &Value) -> Option<&str> {
    v.as_str().filter(|t| !t.is_empty() && t.len() <= 24 && t.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'-'))
}

/// Copies taken right before a firmware-persistent write (GUI: prewrite). Only these are pruned.
const PRE_WRITE_TAGS: &[&str] = &["pre-memtiming", "pre-biosoc", "pre-gpumux", "pre-igpu"];
const PRE_WRITE_KEEP: usize = 5;

fn is_pre_write_name(n: &str) -> bool {
    n.starts_with("centurion-config-") && n.ends_with(".tar.gz") && PRE_WRITE_TAGS.iter().any(|t| n.ends_with(&format!("-{t}.tar.gz")))
}

/// The pre-write copies in `names` that fall outside the newest `keep` (oldest first). The names start
/// with the date and time, so sorting them sorts by age. Every other file is left alone.
fn pre_write_victims(mut names: Vec<String>, keep: usize) -> Vec<String> {
    names.retain(|n| is_pre_write_name(n));
    names.sort_unstable();
    let outside = names.len().saturating_sub(keep);
    names.truncate(outside);
    names
}

fn prune_pre_write(dir: &Path, keep: usize) -> Vec<String> {
    let names: Vec<String> = fs::read_dir(dir).into_iter().flatten().flatten().filter_map(|e| e.file_name().into_string().ok()).collect();
    pre_write_victims(names, keep).into_iter().filter(|n| fs::remove_file(dir.join(n)).is_ok())
        .inspect(|n| { let _ = fs::remove_file(crate::restore_guide::guide_path(&dir.join(n))); }).collect()
}

/// {"op":"config_backup","dest_dir":"/…","include_profile":true,"include_logs":false,"tag":"pre-restore","centurion_version":"2.0.0"}
/// Runs as the user: only readable files are saved; the rest is listed in `skipped`.
pub fn config_backup(req: &Value) -> Value {
    match config_backup_inner(req) { Ok(v) => v, Err(e) => fail(e) }
}

struct Staged { user: Copier, state: Copier, sys: Copier, prof: Copier }

/// Copies what a configuration backup holds into `s`, in the archive's layout (see config_backup).
/// `centurion` false: the system profile alone (Backup → "System configuration").
fn stage_config(s: &Path, centurion: bool, profile: bool, logs: bool) -> Staged {
    let mut user = Copier::default();
    let mut state = Copier::default();
    let mut sys = Copier::default();
    if centurion {
        if let Some(c) = config_home() {
            user.private = USER_CONFIG_PRIVATE.iter().map(|p| c.join(p)).collect();
            for d in USER_CONFIG_DIRS { user.copy(&c.join(d), &s.join("user/config").join(d), 0); }
        }
        if logs { if let Some(c) = user_state() { state.copy(&c, &s.join("user/state/centurion"), 0); } }
        for p in SYS_CENTURION.iter().chain(if logs { SYS_CENTURION_LOGS } else { &[] }) {
            sys.copy(&Path::new("/").join(p), &s.join("system").join(p), 0);
        }
    }
    let mut prof = Copier { links: true, ..Default::default() };
    if profile {
        let family = crate::distro::this_family();
        for p in crate::distro::profile_list(family) {
            prof.copy(&Path::new("/").join(p), &s.join("system-profile/root").join(p), 0);
        }
        // Gentoo: local overlays (repos.conf entries without a sync source) are kept whole: nothing fetches them again.
        if family == "gentoo" {
            for (_, loc) in crate::distro::gentoo_local_overlays(&crate::distro::repos_conf_text()) {
                prof.copy(Path::new(&loc), &s.join("system-profile/root").join(loc.trim_start_matches('/')), 0);
            }
        }
        profile_facts(&s.join("system-profile"));
    }
    Staged { user, state, sys, prof }
}

fn config_backup_inner(req: &Value) -> Result<Value, String> {
    if is_root() { return Err("config_backup runs as the user, not through pkexec".into()); }
    let d = req["dest_dir"].as_str().filter(|s| s.starts_with('/') && s.len() < 1024).ok_or("dest_dir: an absolute path is required")?;
    fs::create_dir_all(d).map_err(|e| format!("{d}: {e}"))?;
    let dest = abs_dir(&req["dest_dir"], "dest_dir")?;
    let tar = tool("tar").ok_or("tar is not installed")?;
    let stage = Scratch(mkdtemp(&std::env::temp_dir(), "centurion-backup-")?);
    let s = &stage.0;
    // profile_only: the distribution's configuration alone, as reference (nothing in it is ever restored).
    let profile_only = req["profile_only"].as_bool().unwrap_or(false);
    let Staged { user, state, sys, prof } = stage_config(s, !profile_only, profile_only || req["include_profile"].as_bool().unwrap_or(true),
                                                          !profile_only && req["include_logs"].as_bool().unwrap_or(false));
    if user.files + sys.files + prof.files == 0 { return Err("nothing to back up yet".into()); }

    let st = stamp();
    let (host, kernel) = uname();
    let dmi = |f: &str| crate::read_trimmed(&Path::new("/sys/class/dmi/id").join(f)).unwrap_or_default();
    let skipped: Vec<String> = [&user, &state, &sys, &prof].iter().flat_map(|c| c.skipped.iter().cloned()).collect();
    let manifest = json!({"format": CONFIG_FORMAT, "version": 1, "created": st.iso, "host": host,
        "centurion_version": req["centurion_version"].as_str().filter(|v| v.len() <= 32).unwrap_or(""),
        "machine": {"product": dmi("product_version"), "bios": dmi("bios_version"), "kernel": kernel},
        "contents": {"user_config": user.files, "user_state": state.files, "system": sys.files, "system_profile": prof.files},
        "profile_only": profile_only, "distro": crate::distro::this_family(), "skipped": skipped});
    fs::write(s.join(MANIFEST), serde_json::to_vec_pretty(&manifest).unwrap_or_default()).map_err(|e| e.to_string())?;

    let family = crate::distro::this_family();
    let tag = if profile_only { format!("-system-{}", if family.is_empty() { "linux" } else { family }) }
              else { safe_tag(&req["tag"]).map(|t| format!("-{t}")).unwrap_or_default() };
    let fin = dest.join(format!("centurion-config-{}_{}{tag}.tar.gz", st.date, st.time));
    // Stage on the destination filesystem for an atomic rename. Each job has
    // its own directory, and tar only sees the already-open private file.
    let archive_stage = Scratch(mkdtemp(&dest, ".centurion-archive-")?);
    let partial = archive_stage.0.join("archive.tar.gz");
    let out = fs::OpenOptions::new().write(true).create_new(true).mode(0o600)
        .open(&partial).map_err(|e| format!("{}: {e}", partial.display()))?;
    out.set_permissions(fs::Permissions::from_mode(0o600))
        .map_err(|e| format!("{}: cannot make backup private: {e}", partial.display()))?;
    let mode = out.metadata().map_err(|e| format!("{}: {e}", partial.display()))?.permissions().mode();
    if mode & 0o777 != 0o600 {
        return Err(format!("{}: backup destination does not support owner-only permissions", dest.display()));
    }
    let mut tc = command(&tar, false);
    tc.args(["-czf", "-", "-C"]).arg(s).arg(MANIFEST);
    for top in ["user", "system", "system-profile"] { if s.join(top).exists() { tc.arg(top); } }
    let o = tc.stdin(Stdio::null()).stdout(Stdio::from(out)).output().map_err(|e| format!("tar: {e}"))?;
    if !o.status.success() {
        return Err(format!("tar failed: {}", String::from_utf8_lossy(&o.stderr).trim()));
    }
    // On the disk before it has its name: the copies made before a firmware write or a restore are needed after a crash.
    File::open(&partial).and_then(|f| f.sync_all()).map_err(|e| format!("{}: {e}", partial.display()))?;
    fs::rename(&partial, &fin).map_err(|e| format!("{}: {e}", fin.display()))?;
    fsync_dir(&dest);
    // Hand-restore instructions next to the archive (best effort).
    let guide = crate::restore_guide::guide_path(&fin);
    let c = &manifest["contents"];
    let guide_text = crate::restore_guide::config_guide(&crate::restore_guide::Config {
        archive: &fin.to_string_lossy(), created: &st.iso, host: &host, profile_only,
        user_config: c["user_config"].as_u64().unwrap_or(0), user_state: c["user_state"].as_u64().unwrap_or(0),
        system: c["system"].as_u64().unwrap_or(0), system_profile: c["system_profile"].as_u64().unwrap_or(0) });
    let guide_ok = fs::write(&guide, guide_text).is_ok();
    let removed = match safe_tag(&req["tag"]) {
        Some(t) if PRE_WRITE_TAGS.contains(&t) => prune_pre_write(&dest, PRE_WRITE_KEEP),
        _ => Vec::new(),
    };
    Ok(json!({"ok": true, "archive": fin, "restore_guide": guide_ok.then_some(guide), "bytes": fs::metadata(&fin).map_or(0, |m| m.len()),
              "contents": manifest["contents"], "skipped": manifest["skipped"], "removed": removed}))
}

/// The first bytes of a child's stderr, read on a thread (the rest is drained) so the child never blocks on it.
fn stderr_head(e: std::process::ChildStderr) -> std::thread::JoinHandle<String> {
    std::thread::spawn(move || {
        let mut e = e;
        let mut b = Vec::new();
        let _ = (&mut e).take(4096).read_to_end(&mut b);
        let _ = std::io::copy(&mut e, &mut std::io::sink());
        String::from_utf8_lossy(&b).trim().to_owned()
    })
}

fn read_manifest(tar: &Path, archive: &Path) -> Result<Value, String> {
    const MAX: u64 = 1 << 20;
    // Read through a pipe with a cap: the archive is not trusted, and an oversized "manifest" must not be
    // taken into memory whole before it is refused.
    let mut c = command(tar, false);
    c.arg("-xOf").arg(archive).arg(MANIFEST).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    let mut ch = spawn(c, "tar")?;
    let err = stderr_head(ch.stderr.take().unwrap());
    let mut body = Vec::new();
    let read = ch.stdout.take().unwrap().take(MAX + 1).read_to_end(&mut body);
    let over = body.len() as u64 > MAX;
    if over { unsafe { libc::kill(-(ch.id() as i32), libc::SIGKILL); } }
    let status = ch.wait().map_err(|e| format!("tar: {e}"))?;
    let err = err.join().unwrap_or_default();
    if over { return Err("not a Centurion configuration backup (its manifest is too large)".into()); }
    read.map_err(|e| format!("tar: {e}"))?;
    if !status.success() {
        return Err(format!("not a Centurion configuration backup ({})", if err.is_empty() { status.to_string() } else { err }));
    }
    let m: Value = serde_json::from_slice(&body).map_err(|_| "not a Centurion configuration backup")?;
    if m["format"] != CONFIG_FORMAT || m["version"] != 1 { return Err("not a Centurion configuration backup (or a newer format)".into()); }
    Ok(m)
}

/// {"op":"config_inspect","archive":"/…"} → {"ok":true,"manifest":{…}}
pub fn config_inspect(req: &Value) -> Value {
    let r = (|| read_manifest(&tool("tar").ok_or("tar is not installed")?, &abs_file(&req["archive"])?))();
    match r { Ok(m) => json!({"ok": true, "manifest": m}), Err(e) => fail(e) }
}

/// An unprivileged, bounded stream listing. No extraction, target stat, writes
/// or restore permission. Only ordinary GNU/ustar configuration archives are
/// supported; the existing restore engine is independent of this advisory view.
pub fn config_preview(req: &Value) -> Value {
    let result: Result<Value,String>=(||{
        if is_root(){return Err("configuration preview runs as the user".into());}
        let path=abs_file(&req["archive"])?;
        let file=fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW|libc::O_NONBLOCK).open(&path).map_err(|e|e.to_string())?;
        let initial=file.metadata().map_err(|e|e.to_string())?;
        if !initial.is_file(){return Err("not a regular archive".into());}
        let mut child=None;
        let mut src: Box<dyn Read + '_> = match Comp::from_magic(&file){
            Comp::None=>Box::new(&file),
            Comp::Gzip=>{
                let (p,args)=Comp::Gzip.decompressor()?;
                let mut cmd=command(&p,false);cmd.args(args).stdin(file.try_clone().map_err(|e|e.to_string())?).stdout(Stdio::piped()).stderr(Stdio::null());
                let mut ch=spawn(cmd,"decompressor")?;
                let out=ch.stdout.take().unwrap();child=Some(ch);Box::new(out)
            },
            _=>return Err("configuration preview supports gzip or uncompressed tar".into()),
        };
        let mut scan=tarscan::Scanner::configuration_preview();let mut buf=[0u8;64*1024];let mut bytes=0u64;
        let start=Instant::now();
        let read:Result<(),String>=(||{
            loop {
                if cancelled()||start.elapsed()>Duration::from_secs(30){return Err("configuration preview cancelled or timed out".into());}
                let n=src.read(&mut buf).map_err(|e|e.to_string())?;if n==0{break;}
                bytes+=n as u64;if bytes>MAX_UNPACK_BYTES{return Err("configuration preview exceeds decompression budget".into());}
                scan.feed(&buf[..n],&mut |_|{});if scan.broken{return Err("unsupported, unsafe or oversized configuration archive listing".into());}
            } Ok(())
        })();
        drop(src);
        if let Some(mut ch)=child {
            if read.is_err(){unsafe{libc::kill(-(ch.id() as i32),libc::SIGKILL);}}
            let status=ch.wait().map_err(|e|e.to_string())?;
            if read.is_ok()&&!status.success(){return Err("decompression failed".into());}
        }
        read?;
        if cancelled(){return Err("configuration preview cancelled".into());}
        let final_meta=file.metadata().map_err(|e|e.to_string())?;
        if (initial.dev(),initial.ino(),initial.size(),initial.mtime(),initial.mtime_nsec(),initial.ctime(),initial.ctime_nsec()) != (final_meta.dev(),final_meta.ino(),final_meta.size(),final_meta.mtime(),final_meta.mtime_nsec(),final_meta.ctime(),final_meta.ctime_nsec()) {return Err("archive changed during preview".into());}
        let preview=scan.into_preview().ok_or("incomplete configuration archive")?;
        let manifest:Value=serde_json::from_slice(&preview.manifest.ok_or("configuration manifest missing")?).map_err(|_|"invalid configuration manifest")?;
        if manifest["format"]!=CONFIG_FORMAT || manifest["version"]!=1{return Err("unsupported configuration manifest".into());}
        let rows:Vec<Value>=preview.members.into_iter().map(|m|{
            let regular=matches!(m.kind,0|b'0');
            let kind=if regular{"file"}else if m.kind==b'5'{"directory"}else{"link"};
            let scope=if let Some(p)=m.path.strip_prefix("user/config/"){
                if !private_user_file(p)&&USER_CONFIG_DIRS.iter().any(|d|p.strip_prefix(*d).is_some_and(|rest|rest.starts_with('/'))){"user_candidate"}else{"not_restored"}
            }else if let Some(p)=m.path.strip_prefix("system/"){
                if restorable(p){"system_candidate"}else{"not_restored"}
            }else{"not_restored"};
            json!({"path":m.path,"kind":kind,"bytes":m.size,"archive_mode":format!("{:04o}",m.mode&0o7777),"scope":if regular{scope}else{"not_restored"}})
        }).collect();
        Ok(json!({"ok":true,"manifest":manifest,"members":rows,"advisory":true}))
    })();result.unwrap_or_else(fail)
}

fn has_section(manifest: &Value, section: &str) -> bool {
    let present = |key: &str| manifest["contents"][key].as_u64().unwrap_or(0) > 0;
    match section {
        "user" => present("user_config") || present("user_state"),
        "system" => present("system"),
        "system-profile" => present("system_profile"),
        _ => false,
    }
}

/// Restore always requires a plain tree. Comparison uses its own read-only index.
fn unpack_for_restore(archive: &Path, top: &str, base: &Path) -> Result<Option<Scratch>, String> {
    let tar = tool("tar").ok_or("tar is not installed")?;
    if !has_section(&read_manifest(&tar, archive)?, top) { return Ok(None); }
    let stage = Scratch(mkdtemp(base, ".centurion-restore-")?);
    extract_limited(&tar, archive, &stage.0, &[top], MAX_UNPACK_BYTES, MAX_UNPACK_MEMBERS)?;
    plain_tree(&stage.0, 0)?;
    Ok(Some(stage))
}

/// What a configuration archive may unpack to: the decompressed tar stream of four staged parts of at most
/// MAX_STAGE each (stage_config) with room for their headers, and more members than a real one has.
const MAX_UNPACK_BYTES: u64 = 4 * MAX_STAGE + (256 << 20);
const MAX_UNPACK_MEMBERS: usize = 100_000;

/// `tar -x` of selected sections into `dir`, fed through a pipe that counts the decompressed bytes and the members on
/// the way: an archive past either budget is stopped before it fills the disk (/var/lib as root).
fn extract_limited(tar: &Path, archive: &Path, dir: &Path, sections: &[&str], max_bytes: u64, max_members: usize) -> Result<(), String> {
    if sections.is_empty() { return Err("no archive sections selected".into()); }
    let file = File::open(archive).map_err(|e| format!("{}: {e}", archive.display()))?;
    let mut kids: Vec<Child> = Vec::new();
    let mut src: Box<dyn Read> = match Comp::from_magic(&file) {
        Comp::None => Box::new(file),
        Comp::Age => return Err("not a Centurion configuration backup".into()),
        c => {
            let (p, args) = c.decompressor()?;
            let mut dc = command(&p, false);
            dc.args(args).stdin(file).stdout(Stdio::piped()).stderr(Stdio::null());
            let mut ch = spawn(dc, "decompressor")?;
            let out = ch.stdout.take().unwrap();
            kids.push(ch);
            Box::new(out)
        }
    };
    let mut tc = command(tar, false);
    tc.arg("-xf").arg("-").arg("-C").arg(dir).args(["--no-same-owner", "--no-same-permissions", "--"]).args(sections)
        .stdin(Stdio::piped()).stdout(Stdio::null()).stderr(Stdio::piped());
    let kill = |kids: &[Child]| for k in kids { unsafe { libc::kill(-(k.id() as i32), libc::SIGKILL); } };
    let mut t = match spawn(tc, "tar") {
        Ok(t) => t,
        Err(e) => { kill(&kids); for k in &mut kids { let _ = k.wait(); } return Err(e); }
    };
    let err = stderr_head(t.stderr.take().unwrap());
    let mut sink = t.stdin.take().unwrap();
    let mut scan = tarscan::Scanner::new();
    let (mut bytes, mut members, mut over) = (0u64, 0usize, false);
    let mut buf = vec![0u8; 64 << 10];
    let copied: std::io::Result<()> = loop {
        let n = match src.read(&mut buf) {
            Ok(0) => break Ok(()),
            Ok(n) => n,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(e) => break Err(e),
        };
        bytes += n as u64;
        scan.feed(&buf[..n], &mut |e| if matches!(e, tarscan::Event::Member(_)) { members += 1; });
        // Past a header it cannot read the scan counts no members any more.
        if bytes > max_bytes || members > max_members || scan.broken { over = true; break Ok(()); }
        if sink.write_all(&buf[..n]).is_err() { break Ok(()); }  // tar stopped reading: its status tells why
    };
    drop(sink);
    drop(src);
    kids.push(t);
    if over { kill(&kids); }
    let status: Vec<_> = kids.iter_mut().map(|k| k.wait()).collect();
    let err = err.join().unwrap_or_default();
    if over && scan.broken { return Err("the backup contains a file header that cannot be read; refusing to restore from it".into()); }
    if over {
        return Err(format!("the backup unpacks to more than {} MiB or {max_members} files; refusing to restore from it", max_bytes >> 20));
    }
    copied.map_err(|e| format!("reading the archive: {e}"))?;
    let ts = status.last().unwrap().as_ref().map_err(|e| format!("tar: {e}"))?;
    if !ts.success() { return Err(format!("tar failed: {}", if err.is_empty() { ts.to_string() } else { err })); }
    // gzip exits 2 for warnings (trailing garbage); anything else means the stream was damaged.
    if let Some(Ok(ds)) = status.first().filter(|_| status.len() > 1) {
        if !(ds.success() || ds.code() == Some(2)) { return Err(format!("the archive is damaged or truncated (decompressor: {ds})")); }
    }
    Ok(())
}

/// The archive is not trusted: a backup holds directories and regular files only. A symbolic link in it
/// (e.g. system/etc/centurion -> /etc) would make the restore read through it — as root that
/// copied any file of the link's target, world-readable, into Centurion's directories. Hard links (a second name
/// for a file elsewhere on the same filesystem) and special files are refused the same way. The stage
/// directory is 0700 and owned by the caller, so nothing can be swapped in after this walk.
fn plain_tree(dir: &Path, depth: usize) -> Result<(), String> {
    if depth > 16 { return Err("the backup nests directories too deeply; refusing".into()); }
    for e in fs::read_dir(dir).map_err(|e| format!("{}: {e}", dir.display()))? {
        let e = e.map_err(|e| e.to_string())?;
        let md = fs::symlink_metadata(e.path()).map_err(|e| e.to_string())?;
        let ft = md.file_type();
        if ft.is_dir() { plain_tree(&e.path(), depth + 1)?; }
        else if !ft.is_file() || md.nlink() != 1 {
            return Err(format!("the backup contains a link or special file ({}); refusing to restore from it",
                               e.file_name().to_string_lossy()));
        }
    }
    Ok(())
}

/// {"op":"config_restore_user","archive":"/…"} — as the user: the saved
/// ~/.config/{centurion,ryzen-curve-optimizer} files overwrite the
/// current ones; files that are not in the backup stay.
pub fn config_restore_user(req: &Value) -> Value {
    let r: Result<Value, String> = (|| {
        if is_root() { return Err("config_restore_user runs as the user".to_string()); }
        let archive = abs_file(&req["archive"])?;
        let Some(stage) = unpack_for_restore(&archive, "user", &std::env::temp_dir())? else { return Ok(json!({"ok": true, "files": 0})) };
        let dst = config_home().ok_or("no home directory")?;
        // A scene's "command" step runs a program at the next scene switch: one that arrives from
        // an archive is dropped (the user re-enters it in the scene editor if it is theirs).
        let (dropped, unreadable) = strip_scene_commands(&stage.0.join("user/config/centurion/scenes"));
        // An archive made before permission grants were left out may still hold one: it stays out.
        let mut c = Copier { private: USER_CONFIG_PRIVATE.iter().map(|p| stage.0.join("user/config").join(p)).collect(),
                             atomic: true, ..Default::default() };
        for d in USER_CONFIG_DIRS { c.copy(&stage.0.join("user/config").join(d), &dst.join(d), 0); }
        Ok(json!({"ok": true, "files": c.files, "dir": dst, "skipped": c.skipped, "commands_dropped": dropped, "scenes_dropped": unreadable}))
    })();
    r.unwrap_or_else(fail)
}

/// Scene Studio action hooks: programs the scene engine starts like "command" (gui/src/scenestudio.inc).
const SCENE_HOOKS: &[&str] = &["before", "after", "exit", "restore", "failure"];

/// Removes the "command" field and the Studio action hooks from the staged scene files; returns the scenes
/// that had one, and those removed from the stage because they could not be read or rewritten: the GUI's parser
/// accepts files this one does not, and would run the command left in them.
fn strip_scene_commands(dir: &Path) -> (Vec<String>, Vec<String>) {
    let (mut out, mut unreadable) = (Vec::new(), Vec::new());
    if !fs::symlink_metadata(dir).is_ok_and(|m| m.is_dir()) { return (out, unreadable); }
    for e in fs::read_dir(dir).into_iter().flatten().flatten() {
        let p = e.path();
        if !fs::symlink_metadata(&p).is_ok_and(|m| m.is_file()) { continue; }
        let name = e.file_name().to_string_lossy().trim_end_matches(".json").to_owned();
        let parsed = fs::read_to_string(&p).ok().and_then(|t| serde_json::from_str::<Value>(&t).ok()).filter(Value::is_object);
        let Some(mut v) = parsed else { let _ = fs::remove_file(&p); unreadable.push(name); continue };
        let Some(o) = v.as_object_mut() else { continue };
        let mut had = o.remove("command").is_some();
        if let Some(studio) = o.get_mut("studio").and_then(Value::as_object_mut) {
            for k in SCENE_HOOKS { had |= studio.remove(*k).is_some(); }
        }
        if had {
            let ok = serde_json::to_vec_pretty(&v).ok().is_some_and(|b| fs::write(&p, b).is_ok());
            if ok { out.push(name); } else { let _ = fs::remove_file(&p); unreadable.push(name); }
        }
    }
    (out, unreadable)
}

fn safe_name(n: &std::ffi::OsStr) -> Option<&str> {
    n.to_str().filter(|s| !s.is_empty() && s.len() <= 128 && !s.starts_with('.')
        && s.chars().all(|c| c.is_ascii_alphanumeric() || " _.()+-".contains(c)))
}

/// Installs the regular files of `src` (no symlinks, safe names) into the
/// root-owned directory `dst`, each root:root 0644 through an atomic write.
fn install_dir(src: &Path, dst: &str, only: Option<&[&str]>, done: &mut Vec<String>, refused: &mut Vec<String>) -> Result<(), String> {
    // `src` itself must be a real directory (never a link to one); files are opened without following links.
    if !fs::symlink_metadata(src).is_ok_and(|m| m.is_dir()) { return Ok(()); }
    let Ok(rd) = fs::read_dir(src) else { return Ok(()) };
    let mut made = false;
    for e in rd.flatten() {
        let Some(name) = e.file_name().to_str().map(str::to_owned) else { continue };
        if safe_name(&e.file_name()).is_none() || only.is_some_and(|o| !o.contains(&name.as_str())) { continue; }
        let Ok(md) = fs::symlink_metadata(e.path()) else { continue };
        if !md.is_file() || md.len() > MAX_ROOT_FILE { continue; }
        if !made { crate::secure_dir(dst)?; made = true; }
        let body = read_nofollow(&e.path())?;
        // Every restorable config file is JSON (the presets directory only holds presets): the consumers parse
        // them again at use, but a file that is not even JSON is dropped here instead of being installed.
        if (dst.ends_with("/presets") && !name.ends_with(".json"))
            || (name.ends_with(".json") && serde_json::from_slice::<Value>(&body).is_err()) { continue; }
        let to = format!("{dst}/{name}");
        let body = if dst == "/etc/centurion" {
            match restored_boot_file(&name, &body) { Ok(b) => b, Err(e) => { refused.push(format!("{to}: {e}")); continue; } }
        } else { body };
        crate::write_root_file(&to, &body)?;
        done.push(to);
    }
    Ok(())
}

/// The boot files root applies at every boot pass the checks their own save op runs (tune-helper set_boot:
/// `tune::clean_values`; intel-uv-helper set_boot: the GUI's undervolt floor), not only a JSON parse: an
/// archive from another machine or edited by hand must not install what the GUI refuses to save.
/// The tune preset is written back with the cleaned values, as set_boot stores it. Other files pass as they are.
fn restored_boot_file(name: &str, body: &[u8]) -> Result<Vec<u8>, String> {
    match name {
        "intel-uv-boot.json" => {
            let v: Value = serde_json::from_slice(body).map_err(|e| e.to_string())?;
            crate::intel_uv_daemon::boot_within_gui_floor(&v)?;
            Ok(body.to_vec())
        }
        "tune-boot.json" => {
            let mut v: Value = serde_json::from_slice(body).map_err(|e| e.to_string())?;
            let values = v["values"].as_object().ok_or("no values")?;
            let (clean, _) = crate::tune::clean_values(values).map_err(|r| format!("invalid values: {}", Value::Array(r)))?;
            v["values"] = Value::Object(clean);
            serde_json::to_vec_pretty(&v).map_err(|e| e.to_string())
        }
        _ => Ok(body.to_vec()),
    }
}

fn read_nofollow(p: &Path) -> Result<Vec<u8>, String> {
    let f = fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK).open(p)
        .map_err(|e| format!("{}: {e}", p.display()))?;
    let md = f.metadata().map_err(|e| e.to_string())?;
    if !md.is_file() || md.len() > MAX_ROOT_FILE { return Err(format!("{}: not a regular file", p.display())); }
    let mut body = Vec::new();
    (&f).take(MAX_ROOT_FILE + 1).read_to_end(&mut body).map_err(|e| e.to_string())?;
    Ok(body)
}

/// {"op":"config_restore_root","archive":"/…"} — root: presets, boot profiles,
/// network guard rules, NVIDIA curve profiles, calibration data and Centurion's
/// NVIDIA module options. Whitelisted paths only.
pub fn config_restore_root(req: &Value) -> Value {
    let (mut done, mut refused) = (Vec::new(), Vec::new());
    let r: Result<Value, String> = (|| {
        let archive = abs_file(&req["archive"])?;
        crate::secure_dir("/var/lib/centurion")?;
        let Some(stage) = unpack_for_restore(&archive, "system", Path::new("/var/lib/centurion"))? else {
            return Ok(json!({"ok": true, "files": 0, "restored": []}));
        };
        let s = stage.0.join("system");
        crate::secure_dir("/etc/centurion")?;
        for (dir, only) in ROOT_RESTORE {
            if *dir == NVCURVE && s.join(dir).is_dir() { crate::secure_dir("/etc/nvcurve")?; }
            install_dir(&s.join(dir), &format!("/{dir}"), *only, &mut done, &mut refused)?;
        }
        // modprobe.d is executable configuration (an `install` line runs a command as root at module load):
        // the saved file is never copied. Its managed options are validated and the file is written anew.
        let conf = s.join(NVIDIA_CONF);
        if fs::symlink_metadata(&conf).is_ok_and(|m| m.is_file()) {
            let text = String::from_utf8_lossy(&read_nofollow(&conf)?).into_owned();
            if crate::nvreg::restore_from(&text)? > 0 { done.push(crate::nvreg::CENTURION_FILE.to_owned()); }
        }
        crate::wlog::log("backup", &format!("config_restore_root ({} files)", done.len()));
        if done.iter().any(|p| p.ends_with("/netguard.json")) {
            if let Some(p) = crate::netguard::daemon_pid() { unsafe { libc::kill(p, libc::SIGHUP); } }
        }
        Ok(json!({"ok": true, "files": done.len(), "restored": done, "refused": refused}))
    })();
    // What was already replaced when it failed: the caller must not say that nothing changed.
    r.unwrap_or_else(|e| { let mut f = fail(e); f["restored"] = json!(done); f })
}

mod config_diff;
pub use config_diff::config_diff;

#[cfg(test)]
mod tests {
    use super::*;
    use std::process::Command;

    #[test]
    fn only_listed_system_files_are_restorable() {
        for p in ["etc/centurion/wakeup.json", "etc/centurion/presets/a b.json", "etc/nvcurve/config.json", "etc/nvcurve/profiles/p.json",
                  "var/lib/centurion/signature.json", "etc/modprobe.d/zz-centurion-nvidia.conf"] { assert!(restorable(p), "{p}"); }
        for p in ["etc/centurion/other.json", "etc/centurion/presets", "etc/centurion/presets/", "etc/centurion/presets/d/e.json",
                  "etc/centurion/presets/.x", "etc/centurionx/wakeup.json", "etc/nvcurve/x.json", "var/lib/centurion/config.json",
                  "etc/modprobe.d/x.conf", "etc/shadow"] { assert!(!restorable(p), "{p}"); }
    }

    #[test]
    fn restored_boot_files_pass_the_save_checks() {
        let b = |v: Value| serde_json::to_vec(&v).unwrap();
        // Undervolt: the same floor as intel-uv-helper's set_boot.
        assert!(restored_boot_file("intel-uv-boot.json", &b(json!({"ac": {"voltage": {"core": -40}}, "battery": null}))).is_ok());
        assert!(restored_boot_file("intel-uv-boot.json", &b(json!({"ac": {"voltage": {"core": -400}}}))).is_err());
        assert!(restored_boot_file("intel-uv-boot.json", b"[]").is_err());
        // Boot preset: tune-helper's clean_values (unknown keys refused, values validated).
        let ok = restored_boot_file("tune-boot.json", &b(json!({"preset": "Gaming", "values": {"vm.swappiness": 60}}))).unwrap();
        let ok: Value = serde_json::from_slice(&ok).unwrap();
        assert_eq!((ok["preset"].as_str(), ok["values"]["vm.swappiness"].as_str()), (Some("Gaming"), Some("60")));
        assert!(restored_boot_file("tune-boot.json", &b(json!({"values": {"no.such_key": 1}}))).is_err());
        assert!(restored_boot_file("tune-boot.json", &b(json!({"values": {"vm.swappiness": 999}}))).is_err());
        assert!(restored_boot_file("tune-boot.json", &b(json!({"values": 5}))).is_err());
        // Every other file passes through as it is.
        assert_eq!(restored_boot_file("netguard.json", b"{}").unwrap(), b"{}");
    }

    #[test]
    fn snapshot_to_continue_is_never_a_symlink() {
        let dir = std::env::temp_dir().join(format!("centurion-snar-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let real = dir.join("real.snar");
        fs::write(&real, b"GNU tar-1.35-2\n").unwrap();
        std::os::unix::fs::symlink(&real, dir.join("link.snar")).unwrap();
        assert!(open_root_snar(&dir.join("link.snar")).is_err());
        assert!(open_root_snar(&dir).is_err());
        assert_eq!(open_root_snar(&real).is_ok(), !is_root() || fs::metadata(&real).unwrap().uid() == 0);
        fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn increment_names() {
        assert!(is_config_name("centurion-config-2026-10-29_142501.tar.gz"));
        assert!(is_config_name("centurion-config-2026-10-29_142501-system-gentoo.tar.gz"));
        assert!(!is_config_name("centurion-config-2026-10-29.tar.gz") && !is_config_name("notes.tar.gz"));
        assert!(!is_config_name("centurion-config-2026-10-29_142501x.tar.gz"));
        assert!(is_image_name("backup-2026-10-29.tar.gz"));
        assert!(is_image_name("backup-2026-10-29_142501.tar.zst"));
        assert!(is_image_name("backup-2026-10-29_142501-i3.tar.zst"));
        assert!(is_image_name("backup-2026-10-29.tar.xz.age"));
        assert!(is_image_name("backup-2026-10-29_142501-i1.tar.gz.age"));
        assert!(!is_image_name("backup-2026-10-29-i.tar.gz"));
        assert!(!is_image_name("backup-2026-10-29_142501-x1.tar.gz"));
        assert!(!is_image_name("backup-2026-10-29.tar.gz.snar"));
        assert!(!is_image_name("backup-2026-10-29.tar.gz.age.partial"));
    }

    #[test]
    fn the_log_names_no_directory_and_no_name_of_the_users() {
        assert_eq!(log_name(Path::new("/run/media/someone/Disk/backup-2026-10-01.tar.gz")), "backup-2026-10-01.tar.gz");
        assert_eq!(log_name(Path::new("/home/someone/private name.tar.gz")), "an archive");
        assert_eq!(log_name(Path::new("/")), "an archive");
    }

    #[test]
    fn prune_removes_whole_chains_only() {
        let dir = std::env::temp_dir().join(format!("centurion-prune-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        // chain A (full + one increment, older) and chain B (a full image, newest)
        let mk = |name: &str, level: u64, chain: &str| {
            let p = dir.join(name);
            fs::write(&p, b"x").unwrap();
            fs::write(snar_of(&p), b"s").unwrap();
            fs::write(sidecar(&p), json!({"level": level, "chain": chain}).to_string()).unwrap();
            std::thread::sleep(Duration::from_millis(20));
        };
        mk("backup-2026-10-01.tar.gz", 0, "backup-2026-10-01.tar.gz");
        mk("backup-2026-10-02_100000-i1.tar.gz", 1, "backup-2026-10-01.tar.gz");
        mk("backup-2026-10-05.tar.gz", 0, "backup-2026-10-05.tar.gz");
        assert!(prune(&dir, 2, "backup-2026-10-05.tar.gz").is_empty());
        let mut removed = prune(&dir, 1, "backup-2026-10-05.tar.gz");
        removed.sort();
        assert_eq!(removed, vec!["backup-2026-10-01.tar.gz", "backup-2026-10-02_100000-i1.tar.gz"]);
        assert!(dir.join("backup-2026-10-05.tar.gz").exists());
        assert!(!snar_of(&dir.join("backup-2026-10-01.tar.gz")).exists());
        assert!(!sidecar(&dir.join("backup-2026-10-02_100000-i1.tar.gz")).is_empty());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_file_others_can_read_is_not_owner_only() {
        let dir = tmp("owner-only");
        let f = File::create(dir.join("f")).unwrap();
        for (mode, private) in [(0o600, true), (0o700, true), (0o644, false), (0o755, false), (0o640, false)] {
            f.set_permissions(fs::Permissions::from_mode(mode)).unwrap();
            assert_eq!(owner_only(&f).unwrap(), private, "{mode:o}");
        }
        fs::remove_dir_all(&dir).unwrap();
    }

    /// A is good, B failed its verification: the next increment continues A, and retention removes B, not A.
    #[test]
    fn a_bad_image_is_not_continued_and_does_not_push_out_a_good_one() {
        let dir = tmp("bad-image");
        let mk = |name: &str, info: Value| {
            let p = dir.join(name);
            fs::write(&p, b"x").unwrap();
            fs::write(snar_of(&p), b"s").unwrap();
            fs::write(sidecar(&p), info.to_string()).unwrap();
            std::thread::sleep(Duration::from_millis(20));
        };
        let (a, b, c) = ("backup-2026-10-01.tar.gz", "backup-2026-10-02.tar.gz", "backup-2026-10-03.tar.gz");
        mk(a, json!({"level": 0, "chain": a}));
        mk(b, json!({"level": 0, "chain": b, "bad": true}));
        assert_eq!(chain_tip(&dir, &Enc::None).0.unwrap().image, dir.join(a));
        // An increment that itself read back well is no better than the bad image under it.
        let inc = "backup-2026-10-02_100000-i1.tar.gz";
        mk(inc, json!({"level": 1, "chain": b, "parent": b}));
        assert_eq!(chain_tip(&dir, &Enc::None).0.unwrap().image, dir.join(a));
        mk(c, json!({"level": 0, "chain": c}));
        let mut removed = prune(&dir, 2, c);
        removed.sort();
        assert_eq!(removed, vec![b, inc]);
        assert!(dir.join(a).exists() && dir.join(c).exists());
        fs::remove_dir_all(&dir).unwrap();
    }

    /// Only root writes sidecars, so this part of the test needs root.
    #[test]
    fn verification_marks_and_clears_a_damaged_image() {
        if !is_root() || !(have("tar") && have("gzip")) { return; }
        let dir = tmp("mark-bad");
        fs::set_permissions(&dir, fs::Permissions::from_mode(0o755)).unwrap();
        let p = dir.join("backup-2026-10-01.tar.gz");
        sh(&format!("cd {0} && head -c 300000 /dev/urandom > f && tar -czf {1} f", dir.display(), p.display()));
        crate::write_root_file(&sidecar(&p), json!({"level": 0, "files": 1, "verified": "x"}).to_string().as_bytes()).unwrap();
        let whole = fs::read(&p).unwrap();
        fs::write(&p, &whole[..whole.len() / 2]).unwrap();
        assert_eq!(verify(&json!({"archive": p}))["ok"], false);
        assert!(known_bad(&p) && read_info(&p).unwrap()["verified"].is_null());
        fs::write(&p, &whole).unwrap();
        assert_eq!(verify(&json!({"archive": p}))["ok"], true);
        assert!(!known_bad(&p) && read_info(&p).unwrap()["verified"].is_string());
        assert!(says_damaged("the archive is damaged or truncated") && !says_damaged("cancelled")
                && !says_damaged("this passphrase does not open the archive"));
        fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn named_increment_requires_matching_metadata_before_restore() {
        let dir = tmp("missing-increment-metadata");
        let archive = dir.join("backup-2026-10-02_100000-i1.tar.gz");
        let target = fs::canonicalize(&dir).unwrap().join("target");
        fs::write(&archive, []).unwrap();
        fs::create_dir(&target).unwrap();
        let result = system_restore(&json!({"archive": archive, "target": target, "confirm": target}));
        assert_eq!(result["ok"], false);
        assert!(result["error"].as_str().unwrap().contains("increment metadata"));
        assert!(fs::read_dir(&target).unwrap().next().is_none());
        if !is_root() {
            fs::write(sidecar(&archive), r#"{"level":0}"#).unwrap();
            assert!(restore_sequence(&archive).unwrap_err().contains("increment metadata"));
        }
        let full = dir.join("backup-2026-10-01.tar.gz");
        assert_eq!(restore_sequence(&full).unwrap(), vec![(full, false)]);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn restore_sequence_full_then_increments() {
        let dir = std::env::temp_dir().join(format!("centurion-seq-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let mk = |name: &str, level: u64| {
            let p = dir.join(name);
            fs::write(&p, b"x").unwrap();
            fs::write(sidecar(&p), json!({"level": level, "chain": "backup-2026-10-01.tar.gz"}).to_string()).unwrap();
        };
        mk("backup-2026-10-01.tar.gz", 0);
        mk("backup-2026-10-02_100000-i1.tar.gz", 1);
        mk("backup-2026-10-03_100000-i2.tar.gz", 2);
        let seq = restore_sequence(&dir.join("backup-2026-10-03_100000-i2.tar.gz")).unwrap();
        let names: Vec<String> = seq.iter().map(|(p, _)| p.file_name().unwrap().to_string_lossy().into_owned()).collect();
        assert_eq!(names, ["backup-2026-10-01.tar.gz", "backup-2026-10-02_100000-i1.tar.gz", "backup-2026-10-03_100000-i2.tar.gz"]);
        assert_eq!(seq.iter().map(|(_, i)| *i).collect::<Vec<_>>(), [false, true, true]);
        // a missing increment is named, never skipped
        fs::remove_file(dir.join("backup-2026-10-02_100000-i1.tar.gz")).unwrap();
        assert!(restore_sequence(&dir.join("backup-2026-10-03_100000-i2.tar.gz")).unwrap_err().contains("increment 1"));
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn restore_sequence_follows_parents_past_a_twin_increment() {
        let dir = std::env::temp_dir().join(format!("centurion-seq-parent-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        let mk = |name: &str, level: u64, parent: Option<&str>| {
            let p = dir.join(name);
            fs::write(&p, b"x").unwrap();
            fs::write(sidecar(&p), json!({"level": level, "chain": "backup-2026-10-01.tar.gz", "parent": parent}).to_string()).unwrap();
        };
        mk("backup-2026-10-01.tar.gz", 0, None);
        mk("backup-2026-10-02_100000-i1.tar.gz", 1, Some("backup-2026-10-01.tar.gz"));
        // its snapshot was lost, so the next increment continued the full image again: a second level 1
        mk("backup-2026-10-03_100000-i1.tar.gz", 1, Some("backup-2026-10-01.tar.gz"));
        mk("backup-2026-10-04_100000-i2.tar.gz", 2, Some("backup-2026-10-03_100000-i1.tar.gz"));
        let seq = restore_sequence(&dir.join("backup-2026-10-04_100000-i2.tar.gz")).unwrap();
        let names: Vec<String> = seq.iter().map(|(p, _)| p.file_name().unwrap().to_string_lossy().into_owned()).collect();
        assert_eq!(names, ["backup-2026-10-01.tar.gz", "backup-2026-10-03_100000-i1.tar.gz", "backup-2026-10-04_100000-i2.tar.gz"]);
        assert_eq!(seq.iter().map(|(_, i)| *i).collect::<Vec<_>>(), [false, true, true]);
        fs::remove_file(dir.join("backup-2026-10-03_100000-i1.tar.gz")).unwrap();
        assert!(restore_sequence(&dir.join("backup-2026-10-04_100000-i2.tar.gz")).unwrap_err().contains("increment 1"));
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn recipient_and_key_shapes() {
        assert!(recipient_of(&json!({"recipient": "age1"})).is_err());
        assert!(recipient_of(&json!({})).unwrap().is_none());
        assert!(key_of(&json!({"identity": "not-a-key"})).is_err());
        assert!(key_of(&json!({})).unwrap().is_none());
        assert!(key_of(&json!({"identity": "  "})).unwrap().is_none());
        assert!(key_of(&json!({"passphrase": "two\nlines"})).is_err());
        assert!(matches!(key_of(&json!({"passphrase": "correct horse"})), Ok(Some(Key::Passphrase(_)))));
        // A whole age-keygen file: comments around the key are fine.
        let file = "# created: 2026-10-29\n# public key: age1xyz\nAGE-SECRET-KEY-1QQQQ\n";
        match key_of(&json!({"identity": file})) {
            Ok(Some(Key::Identity(k))) => assert_eq!(k.0, b"AGE-SECRET-KEY-1QQQQ\n"),
            _ => panic!("key file not accepted"),
        }
    }

    fn have(t: &str) -> bool { tool(t).is_some() }

    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("centurion-{tag}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    fn sh(cmd: &str) { assert!(Command::new("sh").arg("-c").arg(cmd).status().unwrap().success(), "{cmd}"); }

    #[test]
    fn manifest_is_read_with_a_cap_and_tars_status() {
        if !(have("tar") && have("gzip")) { return; }
        let base = tmp("manifest-cap");
        let tar = tool("tar").unwrap();
        let good = json!({"format": CONFIG_FORMAT, "version": 1, "contents": {}});
        fs::write(base.join(MANIFEST), good.to_string()).unwrap();
        sh(&format!("tar -C {} -czf {}/ok.tar.gz {MANIFEST}", base.display(), base.display()));
        assert!(read_manifest(&tar, &base.join("ok.tar.gz")).is_ok());
        // Over 1 MiB: refused without reading it whole (the JSON itself would be valid).
        fs::write(base.join(MANIFEST), format!("{{\"format\": \"{CONFIG_FORMAT}\", \"version\": 1, \"pad\": \"{}\"}}", "x".repeat(2 << 20))).unwrap();
        sh(&format!("tar -C {} -czf {}/big.tar.gz {MANIFEST}", base.display(), base.display()));
        assert!(read_manifest(&tar, &base.join("big.tar.gz")).unwrap_err().contains("too large"));
        // A manifest followed by a damaged stream: tar fails, so the archive is not accepted.
        let ok = fs::read(base.join("ok.tar.gz")).unwrap();
        let mut cut = ok.clone();
        cut.truncate(ok.len() - 12);
        fs::write(base.join("cut.tar.gz"), &cut).unwrap();
        assert!(read_manifest(&tar, &base.join("cut.tar.gz")).is_err());
        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn extraction_stops_at_its_budget() {
        if !(have("tar") && have("gzip")) { return; }
        let base = tmp("unpack-budget");
        let tar = tool("tar").unwrap();
        fs::create_dir_all(base.join("src/user/many")).unwrap();
        fs::write(base.join("src/user/big"), vec![0u8; 3 << 20]).unwrap();
        for i in 0..40 { fs::write(base.join(format!("src/user/many/{i}")), "x").unwrap(); }
        sh(&format!("tar -C {}/src -czf {}/a.tar.gz user", base.display(), base.display()));
        let a = base.join("a.tar.gz");
        let out = |n: &str| { let d = base.join(n); fs::create_dir_all(&d).unwrap(); d };
        extract_limited(&tar, &a, &out("all"), &["user"], 8 << 20, 100).unwrap();
        assert_eq!(fs::metadata(base.join("all/user/big")).unwrap().len(), 3 << 20);
        let e = extract_limited(&tar, &a, &out("bytes"), &["user"], 1 << 20, 100).unwrap_err();
        assert!(e.contains("refusing"), "{e}");
        let e = extract_limited(&tar, &a, &out("members"), &["user"], 8 << 20, 10).unwrap_err();
        assert!(e.contains("refusing"), "{e}");
        // tar itself reads on after a block that is no header: the limits would not see what follows.
        fs::write(base.join("odd.tar"), [b'x'; 512]).unwrap();
        sh(&format!("tar -C {}/src -cf - user >> {}/odd.tar", base.display(), base.display()));
        let e = extract_limited(&tar, &base.join("odd.tar"), &out("odd"), &["user"], 8 << 20, 10).unwrap_err();
        assert!(e.contains("cannot be read"), "{e}");
        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn identity_pipe_already_at_three_survives_exec_only_in_child() {
        let (reader, writer) = cloexec_pipe().unwrap();
        File::from(writer).write_all(b"fixture").unwrap();
        let fd = reader.as_raw_fd();
        let mut child = Command::new("/bin/cat");
        child.arg("/dev/fd/3");
        // Force the same layout even when other tests have fd 3 open.
        unsafe {
            child.pre_exec(move || {
                if fd != 3 && libc::dup3(fd, 3, libc::O_CLOEXEC) < 0 {
                    return Err(std::io::Error::last_os_error());
                }
                inherit_identity_pipe(3)
            });
        }
        let output = child.output().unwrap();
        assert!(output.status.success());
        assert_eq!(output.stdout, b"fixture");
        assert_eq!(unsafe { libc::fcntl(fd, libc::F_GETFD) }, libc::FD_CLOEXEC);
    }

    #[test]
    fn encrypted_image_reads_back_with_its_key_only() {
        if !(have("age") && have("tar") && have("gzip")) { return; }
        let dir = tmp("age-test");
        fs::create_dir_all(dir.join("src/etc")).unwrap();
        fs::write(dir.join("src/etc/a.txt"), "hello").unwrap();
        let keygen = |p: &Path| Command::new("age-keygen").arg("-o").arg(p).output().is_ok_and(|o| o.status.success());
        if !keygen(&dir.join("key.txt")) || !keygen(&dir.join("other.txt")) { let _ = fs::remove_dir_all(&dir); return; }
        let text = fs::read_to_string(dir.join("key.txt")).unwrap();
        let recipient = text.lines().find_map(|l| l.strip_prefix("# public key: ")).unwrap().trim().to_owned();
        let other = fs::read_to_string(dir.join("other.txt")).unwrap();
        let img = dir.join("backup-2026-10-29.tar.gz.age");
        sh(&format!("tar -C {} -cf - etc | gzip -c | age -r {} > {}", dir.join("src").display(), recipient, img.display()));

        assert_eq!(sniff(&img), Comp::Age);
        assert!(read_archive(&img, None, true, None, None, false).is_err());
        // The whole key file is accepted; the key travels through a pipe, never a file.
        let key = key_of(&json!({"identity": text})).unwrap().unwrap();
        assert_eq!(read_archive(&img, None, true, Some(&key), None, false).unwrap().files, 2);
        assert!(key_opens(&img, &key));
        let wrong = key_of(&json!({"identity": other})).unwrap().unwrap();
        assert!(!key_opens(&img, &wrong));
        let e = read_archive(&img, None, true, Some(&wrong), None, false).err().unwrap();
        assert!(e.contains("does not open"), "{e}");
        let _ = fs::remove_dir_all(&dir);
    }

    /// age -p through the private terminal: encrypt, then read back with the right and a wrong passphrase.
    #[test]
    fn passphrase_image_round_trip() {
        if !(have("age") && have("tar") && have("gzip")) { return; }
        let dir = tmp("pass-test");
        fs::create_dir_all(dir.join("src/etc")).unwrap();
        fs::write(dir.join("src/etc/shadow"), "root:x").unwrap();
        let plain = dir.join("plain.tar.gz");
        sh(&format!("tar -C {} -cf - etc | gzip -c > {}", dir.join("src").display(), plain.display()));
        let img = dir.join("backup-2026-10-29.tar.gz.age");
        let pass = key_of(&json!({"passphrase": "correct horse battery"})).unwrap().unwrap();
        let (mut c, aux) = age_command(&tool("age").unwrap(), false, false, None, Some(&pass)).unwrap();
        c.stdin(File::open(&plain).unwrap()).stdout(File::create(&img).unwrap()).stderr(Stdio::piped());
        let o = c.spawn().unwrap().wait_with_output().unwrap();
        drop(aux);
        assert!(o.status.success(), "{}", String::from_utf8_lossy(&o.stderr));
        assert!(!fs::read(&img).unwrap().windows(6).any(|w| w == b"root:x"));
        assert!(key_opens(&img, &pass));
        assert_eq!(read_archive(&img, None, true, Some(&pass), None, false).unwrap().files, 2);
        let wrong = key_of(&json!({"passphrase": "nope"})).unwrap().unwrap();
        assert!(!key_opens(&img, &wrong));
        let e = read_archive(&img, None, true, Some(&wrong), None, false).err().unwrap();
        assert!(e.contains("passphrase does not open"), "{e}");
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn chains_keep_their_encryption() {
        let tip = |enc: Enc| Tip { image: PathBuf::from("/nonexistent/backup-2026-10-01.tar.gz"), snar: PathBuf::new(), level: 1,
                                   chain: "backup-2026-10-01.tar.gz".into(), enc, rules: None };
        let r = json!({"excludes": ["/proc/*"], "include_home": false});
        assert_eq!(continues(&tip(Enc::None), &Enc::None, None, &r), Ok(None));
        assert!(continues(&tip(Enc::None), &Enc::Recipient("age1a".into()), None, &r).unwrap().is_some());
        assert!(continues(&tip(Enc::Recipient("age1a".into())), &Enc::Recipient("age1b".into()), None, &r).unwrap().is_some());
        // A passphrase that cannot be checked against the chain stops the backup instead of guessing.
        assert!(continues(&tip(Enc::Passphrase), &Enc::Passphrase, None, &r).is_err());
        let mut full = tip(Enc::None);
        full.level = MAX_LEVEL;
        assert!(continues(&full, &Enc::None, None, &r).unwrap().is_some());
        // Same rules continue; another exclude list or /home choice starts a new chain; an old sidecar (no rules) continues.
        let mut same = tip(Enc::None);
        same.rules = Some(r.clone());
        assert_eq!(continues(&same, &Enc::None, None, &r), Ok(None));
        let other = json!({"excludes": ["/proc/*", "/var/db/repos/gentoo/*"], "include_home": false});
        assert!(continues(&same, &Enc::None, None, &other).unwrap().unwrap().contains("exclude list"));
        let home = json!({"excludes": ["/proc/*"], "include_home": true});
        assert!(continues(&same, &Enc::None, None, &home).unwrap().is_some());
        assert_eq!(Enc::of_info(&json!({"encrypted": true, "encryption": "passphrase"})), Enc::Passphrase);
        assert_eq!(Enc::of_info(&json!({"encrypted": true, "recipient": "age1q"})), Enc::Recipient("age1q".into()));
        assert_eq!(Enc::of_info(&json!({"encrypted": false})), Enc::None);
    }

    #[test]
    fn encrypted_snapshots_are_private() {
        assert_eq!(snar_of(Path::new("/b/backup-2026-10-29.tar.gz")), PathBuf::from("/b/backup-2026-10-29.tar.gz.snar"));
        let p = snar_of(Path::new("/media/usb/backup-2026-10-29.tar.gz.age"));
        assert!(p.starts_with(PRIVATE_SNAR) && p.to_string_lossy().ends_with("-backup-2026-10-29.tar.gz.age.snar"));
        assert_ne!(p, snar_of(Path::new("/media/other/backup-2026-10-29.tar.gz.age")));
    }

    /// The data-loss case: an increment restored over a target must apply what changed between the images
    /// (a deletion, a directory rename) and leave everything else alone — files the target has of its own,
    /// and what the images excluded (here home/*, like /home/* on a real system).
    #[test]
    fn chain_restore_touches_only_what_the_chain_restored() {
        if !(have("tar") && have("gzip")) { return; }
        let base = tmp("chain-test");
        let (src, arch, dst) = (base.join("src"), base.join("arch"), base.join("dst"));
        for d in ["etc/old", "d1/sub", "home/alice", "var"] { fs::create_dir_all(src.join(d)).unwrap(); }
        fs::create_dir_all(&arch).unwrap();
        fs::write(src.join("etc/keep"), "k").unwrap();
        fs::write(src.join("etc/gone"), "g").unwrap();
        fs::write(src.join("etc/old/x"), "x").unwrap();
        fs::write(src.join("d1/g"), "unchanged").unwrap();
        fs::write(src.join("d1/sub/f"), "f").unwrap();
        fs::write(src.join("home/alice/data"), "a").unwrap();
        let mk = |name: &str, level: u64, from: Option<&str>| {
            let snar = arch.join(format!("{name}.snar"));
            if let Some(f) = from { fs::copy(arch.join(format!("{f}.snar")), &snar).unwrap(); }
            std::thread::sleep(Duration::from_millis(1100));  // tar's change detection works in whole seconds
            // posix + xattrs: what system_backup writes (GNU.dumpdir pax records)
            sh(&format!("tar -C {} --xattrs --listed-incremental={} --exclude='./home/*' -cf - . | gzip -c > {}",
                        src.display(), snar.display(), arch.join(name).display()));
            fs::write(sidecar(&arch.join(name)), json!({"level": level, "chain": "backup-2026-10-01.tar.gz"}).to_string()).unwrap();
            // File times come from the kernel's coarse clock: a change made right after tar started could look older.
            std::thread::sleep(Duration::from_millis(50));
        };
        mk("backup-2026-10-01.tar.gz", 0, None);
        fs::remove_file(src.join("etc/gone")).unwrap();
        fs::remove_dir_all(src.join("etc/old")).unwrap();
        fs::rename(src.join("d1"), src.join("d2")).unwrap();
        fs::write(src.join("etc/new"), "n").unwrap();
        mk("backup-2026-10-02_100000-i1.tar.gz", 1, Some("backup-2026-10-01.tar.gz"));
        fs::write(src.join("etc/keep"), "k2").unwrap();
        mk("backup-2026-10-03_100000-i2.tar.gz", 2, Some("backup-2026-10-02_100000-i1.tar.gz"));

        // The target already holds things of its own.
        for d in ["home/bob", "etc/local", "mnt/usb"] { fs::create_dir_all(dst.join(d)).unwrap(); }
        fs::write(dst.join("home/bob/thesis"), "precious").unwrap();
        fs::write(dst.join("home/loose"), "precious").unwrap();
        fs::write(dst.join("etc/local/mine"), "precious").unwrap();
        fs::write(dst.join("etc/mine.conf"), "precious").unwrap();
        fs::write(dst.join("mnt/usb/backups"), "precious").unwrap();

        let t = fs::canonicalize(&dst).unwrap();
        let r = system_restore(&json!({"archive": arch.join("backup-2026-10-03_100000-i2.tar.gz"), "target": t, "confirm": t, "confirm_owner": true}));
        assert_eq!(r["ok"], true, "{r}");
        assert_eq!(r["steps"], 3);
        let read = |p: &str| fs::read_to_string(dst.join(p)).ok();
        // what the images say
        assert_eq!(read("etc/keep").as_deref(), Some("k2"));
        assert_eq!(read("etc/new").as_deref(), Some("n"));
        assert_eq!(read("etc/gone"), None, "{r}");
        assert!(!dst.join("etc/old").exists(), "{r}");
        assert_eq!(read("d2/g").as_deref(), Some("unchanged"), "the renamed directory keeps its unchanged files: {r}");
        assert_eq!(read("d2/sub/f").as_deref(), Some("f"));
        assert!(!dst.join("d1").exists(), "{r}");
        // what they must not touch
        for p in ["home/bob/thesis", "home/loose", "etc/local/mine", "etc/mine.conf", "mnt/usb/backups"] {
            assert_eq!(read(p).as_deref(), Some("precious"), "{p} was removed: {r}");
        }
        assert!(r["deleted"].as_u64().unwrap() >= 3, "{r}");
        assert_eq!(r["renamed"], 1, "{r}");
        let _ = fs::remove_dir_all(&base);
    }

    /// A full image and one increment, each through its own `filter` (compressor, optionally `| age …`): etc/a is "1"
    /// in the full image and "2" in the increment, etc/b only exists in the increment. Returns the increment.
    fn two_image_chain(base: &Path, full: (&str, &str), inc: (&str, &str)) -> PathBuf {
        let (src, arch) = (base.join("src"), base.join("arch"));
        fs::create_dir_all(src.join("etc")).unwrap();
        fs::create_dir_all(&arch).unwrap();
        fs::write(src.join("etc/a"), "1").unwrap();
        let snar = arch.join("chain.snar");
        let dump = |name: &str, filter: &str| {
            sh(&format!("tar -C {} --xattrs --listed-incremental={} -cf - . | {} > {}", src.display(), snar.display(), filter, arch.join(name).display()));
        };
        dump(full.0, full.1);
        // Ensure the write itself is newer than the full snapshot on coarse clocks.
        std::thread::sleep(Duration::from_millis(1100));
        fs::write(src.join("etc/a"), "2").unwrap();
        fs::write(src.join("etc/b"), "new").unwrap();
        dump(inc.0, inc.1);
        fs::write(sidecar(&arch.join(full.0)), json!({"level": 0, "chain": full.0}).to_string()).unwrap();
        fs::write(sidecar(&arch.join(inc.0)), json!({"level": 1, "chain": full.0, "parent": full.0}).to_string()).unwrap();
        arch.join(inc.0)
    }

    const FULL_GZ: &str = "backup-2026-10-01.tar.gz";
    const INC_XZ: &str = "backup-2026-10-02_100000-i1.tar.xz";

    /// Needs root: only root can own the images.
    #[test]
    fn an_image_of_another_user_is_restored_only_when_confirmed() {
        if !is_root() || !(have("tar") && have("gzip")) { return; }
        let base = fs::canonicalize(tmp("foreign-image")).unwrap();
        let (img, target) = (base.join("backup-2026-10-01.tar.gz"), base.join("target"));
        fs::create_dir(&target).unwrap();
        sh(&format!("cd {0} && echo a > f && tar -czf {1} f && chmod 600 {1}", base.display(), img.display()));
        let req = json!({"archive": img, "target": target, "confirm": target});
        std::os::unix::fs::chown(&img, Some(1000), None).unwrap();
        let r = system_restore(&req);
        assert_eq!((r["ok"].as_bool(), r["needs_confirm"].as_bool()), (Some(false), Some(true)), "{r}");
        assert!(fs::read_dir(&target).unwrap().next().is_none());
        // Swapped after the check: the open file is looked at again.
        assert!(read_archive(&img, Some(&target), true, None, None, true).err().unwrap().contains("replaced"));
        let mut yes = req.clone();
        yes["confirm_owner"] = json!(true);
        assert_eq!(system_restore(&yes)["ok"], true);
        assert!(target.join("f").exists());
        std::os::unix::fs::chown(&img, Some(0), None).unwrap();
        assert_eq!(system_restore(&req)["ok"], true);
        fs::remove_dir_all(&base).unwrap();
    }

    #[test]
    fn leftovers_of_an_interrupted_backup_are_removed() {
        let d = tmp("leftovers");
        let left = d.join("backup-2026-10-01.tar.gz.partial");
        let snar = partial_snar_of(&d.join("backup-2026-10-01.tar.gz"));
        let running = d.join("backup-2026-10-02_100000-i1.tar.zst.partial");
        let others = ["backup-2026-10-01.tar.gz", "backup-2026-10-01.tar.gz.snar", "notes.partial", "backup-mine.tar.gz.partial", "target"];
        for p in [&left, &snar, &running] { fs::write(p, b"x").unwrap(); }
        for n in others { fs::write(d.join(n), b"x").unwrap(); }
        let link = d.join("backup-2026-10-03.tar.gz.partial");
        std::os::unix::fs::symlink(d.join("target"), &link).unwrap();
        let out = File::open(&running).unwrap();
        hold_partial(&out, &running).unwrap();
        let notes = clear_leftovers(&d);
        assert!(notes.len() == 1 && notes[0].contains("backup-2026-10-01.tar.gz.partial"), "{notes:?}");
        assert!(!left.exists() && !snar.exists() && running.exists() && link.is_symlink());
        assert!(others.iter().all(|n| d.join(n).exists()));
        // Held no longer: a leftover, too. A file somebody removed before it was locked is no place to write to.
        drop(out);
        assert_eq!(clear_leftovers(&d).len(), 1);
        let out = File::create(&left).unwrap();
        fs::remove_file(&left).unwrap();
        assert!(hold_partial(&out, &left).is_err());
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_restore_that_stops_leaves_its_marker() {
        if !(have("tar") && have("gzip")) { return; }
        let base = fs::canonicalize(tmp("partial-restore")).unwrap();
        let (img, target) = (base.join("backup-2026-10-01.tar.gz"), base.join("target"));
        fs::create_dir(&target).unwrap();
        sh(&format!("cd {0} && head -c 3000000 /dev/urandom > f && tar -czf {1} f && chmod 600 {1}", base.display(), img.display()));
        let whole = fs::read(&img).unwrap();
        let req = json!({"archive": img, "target": target, "confirm": target, "confirm_owner": true});
        fs::write(&img, &whole[..whole.len() / 2]).unwrap();
        let r = system_restore(&req);
        assert_eq!(r["ok"], false, "{r}");
        assert!(r["error"].as_str().unwrap().contains(RESTORE_INCOMPLETE), "{r}");
        assert!(fs::read_to_string(target.join(RESTORE_INCOMPLETE)).unwrap().contains("backup-2026-10-01.tar.gz"));
        fs::write(&img, &whole).unwrap();
        assert_eq!(system_restore(&req)["ok"], true);
        assert!(target.join("f").exists() && !target.join(RESTORE_INCOMPLETE).exists());
        fs::remove_dir_all(&base).unwrap();
    }

    /// An increment may be made with another compressor or level than the image it continues: each image is
    /// its own stream, so the restore picks the decompressor per file.
    #[test]
    fn chain_with_mixed_compression_restores() {
        if !(have("tar") && have("gzip") && have("xz")) { return; }
        let base = tmp("mixed-comp");
        let inc = two_image_chain(&base, (FULL_GZ, "gzip -1 -c"), (INC_XZ, "xz -9 -c"));
        let dst = base.join("dst");
        fs::create_dir_all(&dst).unwrap();
        let t = fs::canonicalize(&dst).unwrap();
        let r = system_restore(&json!({"archive": inc, "target": t, "confirm": t, "confirm_owner": true}));
        assert_eq!(r["ok"], true, "{r}");
        assert_eq!(r["steps"], 2);
        assert_eq!(fs::read_to_string(dst.join("etc/a")).unwrap(), "2");
        assert_eq!(fs::read_to_string(dst.join("etc/b")).unwrap(), "new");
        let _ = fs::remove_dir_all(&base);
    }

    /// The same chain, encrypted: the compressor inside age is read from each file's name.
    #[test]
    fn encrypted_chain_with_mixed_compression_restores_and_refuses_a_foreign_key_before_writing() {
        if !(have("tar") && have("gzip") && have("xz") && have("age")) { return; }
        let base = tmp("mixed-age");
        let keygen = |n: &str| -> Option<(String, String)> {
            let p = base.join(n);
            Command::new("age-keygen").arg("-o").arg(&p).output().ok().filter(|o| o.status.success())?;
            let text = fs::read_to_string(&p).ok()?;
            let rec = text.lines().find_map(|l| l.strip_prefix("# public key: "))?.trim().to_owned();
            Some((rec, text))
        };
        let (Some((r1, k1)), Some((r2, _))) = (keygen("k1.txt"), keygen("k2.txt")) else { let _ = fs::remove_dir_all(&base); return };
        let full = "backup-2026-10-01.tar.gz.age";
        let inc_name = "backup-2026-10-02_100000-i1.tar.xz.age";
        // Same key throughout, two compressors.
        let inc = two_image_chain(&base, (full, &format!("gzip -c | age -r {r1}")), (inc_name, &format!("xz -c | age -r {r1}")));
        let (ok_dst, bad_dst) = (base.join("ok"), base.join("bad"));
        for d in [&ok_dst, &bad_dst] { fs::create_dir_all(d).unwrap(); }
        let t = fs::canonicalize(&ok_dst).unwrap();
        let r = system_restore(&json!({"archive": inc, "target": t, "confirm": t, "confirm_owner": true, "identity": k1}));
        assert_eq!(r["ok"], true, "{r}");
        assert_eq!(fs::read_to_string(ok_dst.join("etc/a")).unwrap(), "2");
        // The increment encrypted to another key: nothing may be unpacked from the full image first.
        fs::remove_file(&inc).unwrap();
        sh(&format!("tar -C {}/src -cf - etc | xz -c | age -r {r2} > {}", base.display(), inc.display()));
        let t = fs::canonicalize(&bad_dst).unwrap();
        let r = system_restore(&json!({"archive": inc, "target": t, "confirm": t, "confirm_owner": true, "identity": k1}));
        assert_eq!(r["ok"], false, "{r}");
        assert!(r["error"].as_str().unwrap().contains("step 2 of 2"), "{r}");
        assert!(!bad_dst.join("etc").exists(), "the full image was unpacked before the increment was found unreadable: {r}");
        let _ = fs::remove_dir_all(&base);
    }

    /// The compression inside age is known only from the file name: a name that disagrees with the bytes is refused up front.
    #[test]
    fn encrypted_image_named_for_another_compressor_is_refused_before_writing() {
        if !(have("tar") && have("gzip") && have("xz") && have("age")) { return; }
        let base = tmp("age-name");
        let kp = base.join("k.txt");
        if !Command::new("age-keygen").arg("-o").arg(&kp).output().is_ok_and(|o| o.status.success()) { let _ = fs::remove_dir_all(&base); return; }
        let text = fs::read_to_string(&kp).unwrap();
        let r = text.lines().find_map(|l| l.strip_prefix("# public key: ")).unwrap().trim().to_owned();
        let (full, inc_name) = ("backup-2026-10-01.tar.gz.age", "backup-2026-10-02_100000-i1.tar.xz.age");
        let inc = two_image_chain(&base, (full, &format!("gzip -c | age -r {r}")), (inc_name, &format!("gzip -c | age -r {r}")));
        let dst = base.join("dst");
        fs::create_dir_all(&dst).unwrap();
        let t = fs::canonicalize(&dst).unwrap();
        let res = system_restore(&json!({"archive": inc, "target": t, "confirm": t, "confirm_owner": true, "identity": text}));
        assert_eq!(res["ok"], false, "{res}");
        assert!(res["error"].as_str().unwrap().contains("not what the file name says"), "{res}");
        assert!(!dst.join("etc").exists(), "{res}");
        let _ = fs::remove_dir_all(&base);
    }

    /// A decompressor missing for a later image (zstd here, absent on a minimal live system) must stop the restore
    /// before the first image is unpacked, not after it.
    #[test]
    fn missing_decompressor_of_a_later_image_stops_before_anything_is_written() {
        if !(have("tar") && have("gzip") && have("xz")) || have("zstd") { return; }
        let base = tmp("no-zstd");
        let inc = two_image_chain(&base, (FULL_GZ, "gzip -c"), (INC_XZ, "xz -c"));
        fs::write(&inc, [0x28u8, 0xb5, 0x2f, 0xfd, 0, 0, 0, 0]).unwrap();  // a zstd frame header
        let dst = base.join("dst");
        fs::create_dir_all(&dst).unwrap();
        let t = fs::canonicalize(&dst).unwrap();
        let r = system_restore(&json!({"archive": inc, "target": t, "confirm": t, "confirm_owner": true}));
        assert_eq!(r["ok"], false, "{r}");
        let e = r["error"].as_str().unwrap();
        assert!(e.contains("zstd") && e.contains("step 2 of 2") && e.contains("nothing was written"), "{e}");
        assert!(!dst.join("etc").exists(), "the full image was unpacked before the missing decompressor was found: {r}");
        let _ = fs::remove_dir_all(&base);
    }

    /// An image whose name says it is compressed but whose bytes are not (cut to nothing, wrong file): refused up
    /// front, instead of being read as an empty tar that unpacks nothing and reports success.
    #[test]
    fn an_empty_or_uncompressed_image_is_refused_before_anything_is_written() {
        if !(have("tar") && have("gzip") && have("xz")) { return; }
        let base = tmp("empty-img");
        let inc = two_image_chain(&base, (FULL_GZ, "gzip -c"), (INC_XZ, "xz -c"));
        fs::write(&inc, b"").unwrap();
        let dst = base.join("dst");
        fs::create_dir_all(&dst).unwrap();
        let t = fs::canonicalize(&dst).unwrap();
        let r = system_restore(&json!({"archive": inc, "target": t, "confirm": t, "confirm_owner": true}));
        assert_eq!(r["ok"], false, "{r}");
        assert!(r["error"].as_str().unwrap().contains("step 2 of 2"), "{r}");
        assert!(!dst.join("etc").exists(), "{r}");
        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn config_backup_then_diff() {
        // User operations: as root both refuse to run, so the test only proves anything as a user.
        if is_root() { return; }
        let base = std::env::temp_dir().join(format!("centurion-cfg-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let cfg = base.join("cfg/centurion");
        let dest = base.join("arch");
        fs::create_dir_all(&cfg).unwrap();
        fs::create_dir_all(&dest).unwrap();
        std::env::set_var("XDG_CONFIG_HOME", base.join("cfg"));
        let dest_s = dest.to_str().unwrap();
        fs::write(cfg.join("gpu.json"), r#"{"gpu":{"offset":-30},"keep":1}"#).unwrap();
        fs::write(cfg.join("screen-restore-token"), "portal-token-a").unwrap();
        let a = config_backup(&json!({"dest_dir": dest_s, "include_profile": false, "tag": "a"}));
        assert_eq!(a["ok"], true, "{a}");
        let archive = Path::new(a["archive"].as_str().unwrap());
        // The portal's permission grant never enters a backup.
        let listing = Command::new("tar").arg("-tzf").arg(archive).output().unwrap();
        assert!(!String::from_utf8_lossy(&listing.stdout).contains("screen-restore-token"));
        assert!(String::from_utf8_lossy(&listing.stdout).contains("user/config/centurion/gpu.json"));
        assert_eq!(fs::metadata(archive).unwrap().permissions().mode() & 0o777, 0o600);
        assert!(!fs::read_dir(&dest).unwrap().any(|e| e.unwrap().file_name().to_string_lossy().starts_with(".centurion-archive-")));
        std::thread::sleep(Duration::from_millis(1100));  // "created" has whole seconds
        fs::write(cfg.join("gpu.json"), r#"{"gpu":{"offset":-25},"keep":1}"#).unwrap();
        fs::write(cfg.join("added.json"), "{}").unwrap();
        let b = config_backup(&json!({"dest_dir": dest_s, "include_profile": false, "tag": "b"}));
        assert_eq!(b["ok"], true, "{b}");
        let d = config_diff(&json!({"a": a["archive"], "b": b["archive"]}));
        assert_eq!(d["ok"], true, "{d}");
        // Running services may update system/var/lib/centurion between
        // snapshots. Match the fixture by path, independent of system rows.
        let check_gpu = |diff: &Value, old: &str, new: &str| {
            let gpu = diff["changed"].as_array().unwrap().iter()
                .find(|row| row["path"] == "user/config/centurion/gpu.json")
                .expect("missing gpu.json change");
            assert_eq!(gpu["keys"], json!([{"key": "gpu.offset", "old": old, "new": new}]));
        };
        let check_added = |diff: &Value| {
            let added: Vec<_> = diff["added"].as_array().unwrap().iter().filter_map(Value::as_str)
                .filter(|p| p.starts_with("user/config/")).collect();
            assert_eq!(added, ["user/config/centurion/added.json"]);
        };
        check_added(&d);
        check_gpu(&d, "-30", "-25");
        // Picked newest first: still compared oldest to newest.
        let r = config_diff(&json!({"a": b["archive"], "b": a["archive"]}));
        assert_eq!(r["swapped"], true);
        check_added(&r);
        check_gpu(&r, "-30", "-25");
        // Against what is here now.
        fs::write(cfg.join("gpu.json"), r#"{"gpu":{"offset":-20},"keep":1}"#).unwrap();
        fs::write(cfg.join("screen-restore-token"), "portal-token-b").unwrap();
        let c = config_diff(&json!({"a": b["archive"], "b": "current"}));
        assert_eq!(c["ok"], true, "{c}");
        assert_eq!(c["b"]["current"], true);
        check_gpu(&c, "-25", "-20");
        assert!(!c.to_string().contains("screen-restore-token") && !c.to_string().contains("portal-token"), "{c}");
        // A restore leaves the current grant alone.
        let r = config_restore_user(&json!({"archive": a["archive"]}));
        assert_eq!(r["ok"], true, "{r}");
        assert_eq!(fs::read_to_string(cfg.join("screen-restore-token")).unwrap(), "portal-token-b");
        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn a_restored_file_is_replaced_whole_and_a_failed_one_is_listed() {
        let base = tmp("atomic-copy");
        let (src, dst) = (base.join("src"), base.join("dst"));
        fs::create_dir_all(&src).unwrap();
        fs::create_dir_all(dst.join("blocked.json")).unwrap();  // a directory where a file should go
        for f in ["a.json", "blocked.json", "linked.json"] { fs::write(src.join(f), "new").unwrap(); }
        fs::write(dst.join("a.json"), "old").unwrap();
        fs::write(base.join("dotfile"), "old").unwrap();
        std::os::unix::fs::symlink(base.join("dotfile"), dst.join("linked.json")).unwrap();
        let old = File::open(dst.join("a.json")).unwrap();
        let mut c = Copier { atomic: true, ..Default::default() };
        c.copy(&src, &dst, 0);
        assert_eq!((c.files, c.skipped.len()), (2, 1), "{:?}", c.skipped);
        assert!(c.skipped[0].contains("blocked.json"));
        assert_eq!(fs::read_to_string(dst.join("a.json")).unwrap(), "new");
        assert_eq!(std::io::read_to_string(old).unwrap(), "old");  // another file took its place
        assert!(fs::symlink_metadata(dst.join("linked.json")).unwrap().is_symlink());
        assert_eq!(fs::read_to_string(base.join("dotfile")).unwrap(), "new");
        assert_eq!(fs::read_dir(&dst).unwrap().count(), 3);  // no temporary file left
        fs::remove_dir_all(&base).unwrap();
    }

    #[test]
    fn restore_strips_scene_programs_and_skips_old_grants() {
        let base = std::env::temp_dir().join(format!("centurion-strip-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let dir = base.join("user/config/centurion/scenes");
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("A.json"), r#"{"name":"A","studio":{"after":"x","icon":"I","effect":"screen"}}"#).unwrap();
        fs::write(dir.join("B.json"), r#"{"name":"B","studio":{"icon":"I"}}"#).unwrap();
        // The GUI's parser reads these three; this one does not, or finds no object.
        fs::write(dir.join("C.json"), r#"{"name":"\ud800","command":"x"}"#).unwrap();
        fs::write(dir.join("D.json"), format!(r#"{{"command":"x","deep":{}{}}}"#, "[".repeat(200), "]".repeat(200))).unwrap();
        fs::write(dir.join("E.json"), "[]").unwrap();
        let (dropped, mut unreadable) = strip_scene_commands(&dir);
        unreadable.sort();
        assert_eq!((dropped, unreadable), (vec!["A".to_string()], vec!["C".to_string(), "D".to_string(), "E".to_string()]));
        assert!(!dir.join("C.json").exists() && !dir.join("D.json").exists() && dir.join("B.json").exists());
        let a: Value = serde_json::from_str(&fs::read_to_string(dir.join("A.json")).unwrap()).unwrap();
        assert_eq!(a["studio"], json!({"icon": "I", "effect": "screen"}));
        // An old archive's grant is skipped by the restore's copier.
        fs::write(base.join("user/config/centurion/screen-restore-token"), "old").unwrap();
        let dst = base.join("dst");
        let mut c = Copier { private: USER_CONFIG_PRIVATE.iter().map(|p| base.join("user/config").join(p)).collect(), ..Default::default() };
        c.copy(&base.join("user/config/centurion"), &dst.join("centurion"), 0);
        assert!(dst.join("centurion/scenes/A.json").exists() && !dst.join("centurion/screen-restore-token").exists());
        assert!(private_user_file("centurion/screen-restore-token") && !private_user_file("centurion/scenes.json"));
        let _ = fs::remove_dir_all(&base);
    }

    #[test]
    fn image_names() {
        assert!(is_image_name("backup-2026-09-26.tar.gz"));
        assert!(is_image_name("backup-2026-09-26_142501.tar.zst"));
        assert!(is_image_name("backup-2026-09-26.tar.xz"));
        assert!(!is_image_name("backup-2026-09-26.tar.gz.partial"));
        assert!(!is_image_name("backup-2026-09-26.tar.gz.info.json"));
        assert!(!is_image_name("backup-notes.tar.gz"));
        assert!(!is_image_name("my-backup-2026-09-26.tar.gz"));
        assert!(!is_image_name("backup-2026-09-26_x.tar.gz"));
    }
    #[test]
    fn exclude_literal() {
        assert_eq!(literal(Path::new("/mnt/usb [1]/a*b")), "/mnt/usb \\[1]/a\\*b");
    }
    #[test]
    fn names() {
        use std::ffi::OsStr;
        assert!(safe_name(OsStr::new("Gaming (max).json")).is_some());
        assert!(safe_name(OsStr::new(".hidden")).is_none());
        assert!(safe_name(OsStr::new("a/b")).is_none());
        assert_eq!(safe_tag(&json!("pre-restore")), Some("pre-restore"));
        assert_eq!(safe_tag(&json!("../x")), None);
    }
    #[test]
    fn pre_write_prune_keeps_newest_copies_only() {
        let s = |n: &str| n.to_string();
        let names = vec![
            s("centurion-config-2026-10-04_100000-pre-gpumux.tar.gz"),
            s("centurion-config-2026-10-01_100000-pre-memtiming.tar.gz"),
            s("centurion-config-2026-10-03_100000-pre-restore.tar.gz"), // the restore's own copy: never pruned
            s("centurion-config-2026-10-02_100000.tar.gz"),             // a manual backup
            s("centurion-config-2026-10-05_100000-pre-igpu.tar.gz"),
            s("backup-2026-10-06.tar.gz"),
            s("centurion-config-2026-10-07_100000-pre-biosoc.tar.gz"),
        ];
        assert!(is_pre_write_name("centurion-config-2026-10-01_100000-pre-memtiming.tar.gz"));
        assert!(!is_pre_write_name("centurion-config-2026-10-03_100000-pre-restore.tar.gz"));
        assert_eq!(pre_write_victims(names.clone(), 5), Vec::<String>::new());
        assert_eq!(
            pre_write_victims(names, 2),
            vec![s("centurion-config-2026-10-01_100000-pre-memtiming.tar.gz"), s("centurion-config-2026-10-04_100000-pre-gpumux.tar.gz")]
        );
    }
}
