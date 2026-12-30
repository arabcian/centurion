//! Health → Overview → Create diagnostic report: one .tar.gz for a bug report, built from what the
//! Health pages already keep (classified kernel faults, kernel-log tails, sleeps, cooling, battery,
//! boot record, dGPU usage, the write log) plus a few lines about the machine. Runs as the user;
//! nothing here needs root, and an unreadable file is listed as such instead of failing the report.
//!
//! Every text passes `sanitize` before it is kept: kernel addresses (health::scrub), the value of any
//! line whose key names a serial number, UUID or asset tag (the rule of the GUI's SERIAL_RE: "Serial
//! Number: X", "UUID=X"), MAC addresses, IPv4 and IPv6 addresses, and the user name in /home/<name>
//! paths. Saved log boot IDs and known structured identity and credential fields are also masked.
//! Placeholders that identify nothing ("Not Specified", "None", "0"…) are left as they are.
//!
//! stdin:  {"op":"diag_report"}                        preview: each file's status and text
//!         {"op":"diag_report","out":"/abs/x.tar.gz"}  writes the archive
//!         optional: "snapshot" (GUI-owned path to preserve preview bytes across requests)
//!         optional: "replace_existing": false (publish only if the output name is free)
//!         optional: "version" (the GUI's version string), "dgpu": bool (NVIDIA status when present)
//!   {"op":"diag_report_page","snapshot":"/abs/snapshot.json","preview_schema":2,
//!    "selected":[{"name":"kernel.log","sha256":"..."}],"page":1}  reads one reviewed file page

use crate::health;
use crate::overview;
use serde_json::{json, Value};
use std::collections::BTreeSet;
use std::ffi::CString;
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::unix::ffi::OsStrExt;
use std::os::unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt};
#[cfg(test)]
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::Command;

/// Tail kept of each kernel/health log.
const LOG_TAIL: u64 = 512 << 10;
/// Whole-file cap for the JSON records (a larger file is left out).
const JSON_MAX: u64 = 4 << 20;
/// Lines kept of the sleep and write logs.
const LINES: usize = 200;
/// Serialized size limit for the GUI-owned report snapshot.
const SNAPSHOT_MAX: u64 = 32 << 20;
/// Text shown per file in the preview (the archive keeps everything).
const PREVIEW_BYTES: usize = 32 << 10;
const MAX_FIELDS: usize = 128;
const MAX_FIELD_BYTES: usize = 256;

/// Where the inputs live. The system paths are the real ones; tests point them at temp folders.
pub struct Sources {
    pub state: PathBuf,
    pub log_dir: PathBuf,
    pub lib_dir: PathBuf,
    pub dmi: PathBuf,
    pub release: PathBuf,
    pub nvidia_version: PathBuf,
}

impl Sources {
    pub fn system() -> Sources {
        Sources {
            state: overview::state_dir(),
            log_dir: PathBuf::from("/var/log/centurion"),
            lib_dir: PathBuf::from("/var/lib/centurion"),
            dmi: PathBuf::from("/sys/class/dmi/id"),
            release: PathBuf::from("/proc/sys/kernel/osrelease"),
            nvidia_version: PathBuf::from("/sys/module/nvidia/version"),
        }
    }
}

pub struct Entry {
    pub name: String,
    /// "included", "not present", "unreadable" or "too large".
    pub status: &'static str,
    pub text: String,
    pub masked: u64,
}

// ── sanitizing ───────────────────────────────────────────────────────────────

const PLACEHOLDERS: [&str; 10] = ["Not Specified", "Not Present", "None", "Unknown", "N/A", "Not Available",
                                  "To Be Filled By O.E.M.", "Default string", "Default String", "0"];

fn is_placeholder(v: &str) -> bool {
    v.is_empty() || v == "00000000" || PLACEHOLDERS.contains(&v) || v.starts_with("Not ") || v.starts_with("To Be Filled")
}

const IDENTITY_KEYS: [&str; 3] = ["serial", "uuid", "asset tag"];
const TEXT_PRIVATE_KEYS: [&str; 10] = ["ssid", "bssid", "hostname", "machine_id", "machine-id",
    "password", "access_token", "client_secret", "session_token", "authorization"];

/// "Serial Number: X", "UUID=X", "POWER_SUPPLY_SERIAL_NUMBER=X", "…  uuid: X": the first word after the
/// ':' or '=' that follows a serial/UUID/asset-tag key becomes <hidden>. Placeholders stay visible.
/// The key may sit anywhere in the line, so a timestamp's colons do not hide it.
fn mask_serials(text: &str) -> (String, u64) {
    let mut out = String::with_capacity(text.len());
    let mut n = 0;
    for line in text.split_inclusive('\n') {
        // Lowercasing ASCII keeps every byte offset, so offsets found here index `line` too.
        let low = line.to_ascii_lowercase();
        let mut spans: Vec<(usize, usize)> = Vec::new();
        for (key, exact) in IDENTITY_KEYS.map(|key| (key, false)).into_iter()
            .chain(TEXT_PRIVATE_KEYS.map(|key| (key, true))) {
            let mut from = 0;
            while let Some(p) = low[from..].find(key) {
                let start = from + p;
                let after = start + key.len();
                from = after;
                let sep = if exact {
                    let part = low[after..].trim_start_matches([' ', '\t']);
                    if start > 0 && (low.as_bytes()[start - 1].is_ascii_alphanumeric()
                        || b"_-".contains(&low.as_bytes()[start - 1])) { continue; }
                    if !part.starts_with([':', '=']) { continue; }
                    low.len() - part.len()
                } else {
                    let Some(sep) = low[after..].find([':', '=']).map(|i| after + i) else { break };
                    sep
                };
                // The value ends at a space or at JSON / list punctuation, so a log record stays well formed.
                let rest = if exact { line[sep + 1..].trim_start_matches([' ', '\t']) }
                    else { line[sep + 1..].trim_start_matches(|c: char| c.is_whitespace() || c == '"' || c == '\'') };
                let word = |s: &str| s.find(|c: char| c.is_whitespace() || "\"',;}])|".contains(c)).unwrap_or(s.len());
                let mut token_len = word(rest);
                let token = &rest[..token_len];
                let placeholder = is_placeholder(token) || is_placeholder(rest.trim_end())
                    || rest.starts_with("Not ") || rest.starts_with("To Be Filled") || rest.starts_with("Default ");
                if !exact && (token_len == 0 || placeholder) { continue; }
                // "Serial Number: ABC DEF": after ':' the value runs on over single spaces, up to a double
                // space, punctuation or the next "key:" / "key=". After '=' (cmdline, uevent) it is one word.
                if exact {
                    // Values can contain spaces and delimiter characters. Stop at the line boundary.
                    token_len = rest.find(['\r', '\n']).unwrap_or(rest.len());
                    token_len = rest[..token_len].trim_end().len();
                    if token_len == 0 || &rest[..token_len] == "<hidden>" { continue; }
                } else if line.as_bytes()[sep] == b':' {
                    while let Some(next) = rest[token_len..].strip_prefix(' ').filter(|n| !n.starts_with(char::is_whitespace)) {
                        let w = &next[..word(next)];
                        if w.is_empty() || w.ends_with(':') || w.contains('=') { break; }
                        token_len += 1 + w.len();
                    }
                }
                let start = line.len() - rest.len();
                spans.push((start, start + token_len));
            }
        }
        spans.sort_unstable();
        let mut pos = 0;
        let mut spans = spans.into_iter().peekable();
        while let Some((s, mut e)) = spans.next() {
            while spans.peek().is_some_and(|&(start, _)| start < e) {
                e = e.max(spans.next().unwrap().1);
            }
            out.push_str(&line[pos..s]);
            out.push_str("<hidden>");
            pos = e;
            n += 1;
        }
        out.push_str(&line[pos..]);
    }
    (out, n)
}

fn is_mac(s: &[u8]) -> bool {
    let sep = s[2];
    (sep == b':' || sep == b'-') && s.iter().enumerate().all(|(k, &c)| if k % 3 == 2 { c == sep } else { c.is_ascii_hexdigit() })
}

/// "00:11:22:33:44:55" or "00-11-22-33-44-55" → <mac>.
fn mask_macs(text: &str) -> (String, u64) {
    let b = text.as_bytes();
    let word = |c: u8| c.is_ascii_alphanumeric() || c == b':' || c == b'-';
    let mut out = String::with_capacity(text.len());
    let (mut i, mut n) = (0, 0);
    while i < b.len() {
        if i + 17 <= b.len() && is_mac(&b[i..i + 17]) && (i == 0 || !word(b[i - 1])) && b.get(i + 17).map_or(true, |&c| !word(c)) {
            out.push_str("<mac>");
            i += 17;
            n += 1;
        } else {
            let ch = text[i..].chars().next().unwrap_or('\0');
            out.push(ch);
            i += ch.len_utf8().max(1);
        }
    }
    (out, n)
}

/// Digits and dots of a dotted-quad starting at `start`; the index after it, or None.
fn ipv4_end(b: &[u8], start: usize) -> Option<usize> {
    let mut i = start;
    for group in 0..4 {
        let s = i;
        while i < b.len() && b[i].is_ascii_digit() && i - s < 3 { i += 1; }
        if i == s { return None; }
        let v: u32 = std::str::from_utf8(&b[s..i]).ok()?.parse().ok()?;
        if v > 255 { return None; }
        if group < 3 {
            if i + 1 < b.len() && b[i] == b'.' && b[i + 1].is_ascii_digit() { i += 1; } else { return None; }
        }
    }
    let more = i < b.len() && (b[i].is_ascii_alphanumeric() || (b[i] == b'.' && i + 1 < b.len() && b[i + 1].is_ascii_digit()));
    (!more).then_some(i)
}

/// 192.168.1.23 → <ip>. Three-part numbers such as kernel versions are left alone.
fn mask_ipv4(text: &str) -> (String, u64) {
    let b = text.as_bytes();
    let mut out = String::with_capacity(text.len());
    let (mut i, mut n) = (0, 0);
    while i < b.len() {
        if b[i].is_ascii_digit() && (i == 0 || !(b[i - 1].is_ascii_alphanumeric() || b[i - 1] == b'.')) {
            if let Some(end) = ipv4_end(b, i) {
                out.push_str("<ip>");
                i = end;
                n += 1;
                continue;
            }
        }
        let ch = text[i..].chars().next().unwrap_or('\0');
        out.push(ch);
        i += ch.len_utf8().max(1);
    }
    (out, n)
}

/// 2001:db8::1, ::ffff:192.168.1.23 → <ip>. A token that parses as an IPv6
/// address; clock times ("10:00:00") and PCI addresses ("0000:01:00.0") have too few groups to be one.
/// Runs after MAC masking and before IPv4 masking so mapped addresses stay one token.
fn mask_ipv6(text: &str) -> (String, u64) {
    let b = text.as_bytes();
    let part = |c: u8| c.is_ascii_hexdigit() || matches!(c, b':' | b'.');
    let mut out = String::with_capacity(text.len());
    let (mut i, mut n) = (0, 0);
    while i < b.len() {
        if part(b[i]) && (i == 0 || !(b[i - 1].is_ascii_alphanumeric() || b[i - 1] == b'.')) {
            let end = i + b[i..].iter().take_while(|&&c| part(c)).count();
            let candidate = &text[i..end];
            let token = candidate.trim_end_matches('.');
            let ends = b.get(end).map_or(true, |c| !c.is_ascii_alphanumeric());
            let digits = token.bytes().any(|c| c != b':');  // a bare "::" is punctuation, not an address
            if ends && digits && token.matches(':').count() >= 2 && token.parse::<std::net::Ipv6Addr>().is_ok() {
                out.push_str("<ip>");
                out.push_str(&candidate[token.len()..]);
                n += 1;
            } else {
                out.push_str(candidate);
            }
            i = end;
            continue;
        }
        let ch = text[i..].chars().next().unwrap_or('\0');
        out.push(ch);
        i += ch.len_utf8().max(1);
    }
    (out, n)
}

/// /home/alice/Games/x.exe → /home/<user>/Games/x.exe: process names and commands in the logs carry the
/// account name with them, and so do the mount points of removable disks (/run/media/alice, /media/alice).
/// Only the path component after `dir` goes; the rest of the path stays readable.
fn mask_user_dir(text: &str, dir: &str) -> (String, u64) {
    let mut out = String::with_capacity(text.len());
    let (mut rest, mut n) = (text, 0);
    while let Some(p) = rest.find(dir) {
        let after = &rest[p + dir.len()..];
        let len = after.find(|c: char| c == '/' || c.is_whitespace() || "\"',;:)]}|".contains(c)).unwrap_or(after.len());
        out.push_str(&rest[..p + dir.len()]);
        // Only at the start of a path: ".../drivers/media/usb" names no account.
        let before = rest[..p].strip_suffix("/run").unwrap_or(&rest[..p]);
        let inside = before.ends_with(|c: char| c.is_alphanumeric() || "_-.".contains(c));
        if len > 0 && !(inside && dir == "/media/") && &after[..len] != "<user>" {
            out.push_str("<user>");
            n += 1;
        } else {
            out.push_str(&after[..len]);
        }
        rest = &after[len..];
    }
    out.push_str(rest);
    (out, n)
}

/// "filesystem 0f3c2a11-7b1e-…" → <hidden>: a UUID without a label names a disk or an installation. A line
/// about WMI or a GUID keeps it: those are the same on every machine of a model.
fn mask_uuids(text: &str) -> (String, u64) {
    let is_uuid = |s: &[u8]| s.iter().enumerate().all(|(k, c)| if [8, 13, 18, 23].contains(&k) { *c == b'-' } else { c.is_ascii_hexdigit() });
    let mut out = String::with_capacity(text.len());
    let mut n = 0;
    for line in text.split_inclusive('\n') {
        let low = line.to_ascii_lowercase();
        let b = line.as_bytes();
        let keep = low.contains("wmi") || low.contains("guid");
        let mut i = 0;
        while i < b.len() {
            let ends = |at: usize| b.get(at).map_or(true, |c| !c.is_ascii_alphanumeric());
            if !keep && i + 36 <= b.len() && is_uuid(&b[i..i + 36]) && (i == 0 || ends(i - 1)) && ends(i + 36) {
                out.push_str("<hidden>");
                i += 36;
                n += 1;
            } else {
                let ch = line[i..].chars().next().unwrap_or('\0');
                out.push(ch);
                i += ch.len_utf8().max(1);
            }
        }
    }
    (out, n)
}

/// systemd's "Hostname set to <name>." at boot.
fn mask_hostname(text: &str) -> (String, u64) {
    const KEY: &str = "Hostname set to ";
    let mut out = String::with_capacity(text.len());
    let (mut rest, mut n) = (text, 0);
    while let Some(p) = rest.find(KEY) {
        let (head, after) = rest.split_at(p + KEY.len());
        let len = after.find(char::is_whitespace).unwrap_or(after.len());
        out.push_str(head);
        if len > 0 && !after.starts_with("<hidden>") {
            out.push_str("<hidden>");
            n += 1;
        } else {
            out.push_str(&after[..len]);
        }
        rest = &after[len..];
    }
    out.push_str(rest);
    (out, n)
}

// Saved health/kernel lines carry the boot identifier as a separate field.
fn mask_boot_tags(text: &str) -> (String, u64) {
    let mut out = String::with_capacity(text.len());
    let mut cursor = 0;
    let mut count = 0;
    for (separator, _) in text.match_indices('=') {
        if separator < cursor { continue; }
        let key = text[..separator].rsplit(char::is_whitespace).next().unwrap_or("");
        if !["boot", "boot_id", "boot-id", "boot_uuid", "boot-uuid"].iter().any(|name| key.eq_ignore_ascii_case(name)) {
            continue;
        }
        let start = separator + 1;
        let rest = &text[start..];
        let len = rest.find(char::is_whitespace).unwrap_or(rest.len());
        let value = &rest[..len];
        if value.is_empty() || is_placeholder(value) || value == "<hidden>" { continue; }
        out.push_str(&text[cursor..start]);
        out.push_str("<hidden>");
        cursor = start + len;
        count += 1;
    }
    out.push_str(&text[cursor..]);
    (out, count)
}

fn private_field_name(key: &str) -> bool {
    // Exact canonical names cover snake_case, camelCase, and labels from
    // udev without hiding unrelated measurements such as serialEnabled.
    let name: String = key.chars().filter(|c| !matches!(*c, '_' | '-' | ' '))
        .map(|c| c.to_ascii_lowercase()).collect();
    matches!(name.as_str(),
        "hostname" | "username" | "machineid" | "bootid" | "bootuuid" | "boot" |
        "ssid" | "bssid" | "mac" | "macaddress" | "permanentmacaddress" | "ipaddress" |
        "ipv4address" | "ipv6address" | "serial" | "serialnumber" | "deviceserial" |
        "diskserial" | "idserial" | "idserialshort" | "uuid" | "gpuuuid" | "diskuuid" |
        "filesystemuuid" | "partuuid" | "assettag" | "wwid" | "idwwn" | "mountpoint" |
        "password" | "passwd" | "apikey" | "accesstoken" | "refreshtoken" | "authorization" | "psk" |
        "clientsecret" | "sessiontoken" | "bearertoken" | "privatekey" | "cookie" | "setcookie" | "proxyauthorization")
}

// Structured records can carry private fields without a textual label delimiter.
fn mask_json_fields(value: &mut Value) -> u64 {
    match value {
        Value::Object(fields) => fields.iter_mut().map(|(key, value)| {
            if private_field_name(key) && !value.is_null() && value.as_str() != Some("<hidden>") {
                *value = Value::String("<hidden>".to_owned());
                1
            } else {
                mask_json_fields(value)
            }
        }).sum(),
        Value::Array(items) => items.iter_mut().map(mask_json_fields).sum(),
        Value::String(text) => {
            let (masked, count) = sanitize(text);
            *text = masked;
            count
        }
        _ => 0,
    }
}

fn mask_structured(raw: &str) -> Option<(String, u64)> {
    let mut json = serde_json::from_str::<Value>(raw).ok()?;
    let count = mask_json_fields(&mut json);
    Some((serde_json::to_string(&json).ok()?, count))
}

fn mask_sleep_log(raw: &str) -> Option<(String, u64)> {
    let mut out = String::new();
    let mut count = 0;
    for line in raw.lines() {
        // There is no fallback to raw text for a malformed structured record.
        let Ok(mut record @ Value::Object(_)) = serde_json::from_str::<Value>(line) else { continue };
        count += mask_json_fields(&mut record);
        out.push_str(&serde_json::to_string(&record).ok()?);
        out.push('\n');
    }
    (raw.trim().is_empty() || !out.is_empty()).then_some((out, count))
}

/// Everything a text goes through before it is kept, with the number of values masked.
pub fn sanitize(text: &str) -> (String, u64) {
    let scrubbed = health::scrub(text);
    let addr = scrubbed.matches("<addr>").count().saturating_sub(text.matches("<addr>").count()) as u64;
    let (tagged, boots) = mask_boot_tags(&scrubbed);
    let (a, serials) = mask_serials(&tagged);
    let (b, macs) = mask_macs(&a);
    let (c, ips6) = mask_ipv6(&b);
    let (d, ips) = mask_ipv4(&c);
    let (e, homes) = mask_user_dir(&d, "/home/");
    let (f, media) = mask_user_dir(&e, "/media/");
    let (g, uuids) = mask_uuids(&f);
    let (h, hosts) = mask_hostname(&g);
    (h, addr + boots + serials + macs + ips + ips6 + homes + media + uuids + hosts)
}

// ── collecting ───────────────────────────────────────────────────────────────

/// (status, text) of one file: the last `lines` lines, or the last `tail` bytes.
// Open the actual descriptor first; reject symlinks, FIFOs and changing whole-file captures.
fn fetch(path: &Path, tail: u64, lines: Option<usize>) -> (&'static str, Option<String>) {
    read_bounded(path, tail, lines, false)
}
fn json_file(path: &Path) -> (&'static str, Option<String>) {
    read_bounded(path, JSON_MAX, None, true)
}
fn same_file_version(before: &std::fs::Metadata, after: &std::fs::Metadata) -> bool {
    before.len() == after.len()
        && before.mtime() == after.mtime() && before.mtime_nsec() == after.mtime_nsec()
        && before.ctime() == after.ctime() && before.ctime_nsec() == after.ctime_nsec()
}

fn read_bounded(path: &Path, cap: u64, lines: Option<usize>, whole: bool) -> (&'static str, Option<String>) {
    let mut file = match std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(path) {
        Ok(f) => f,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return ("not present", None),
        Err(_) => return ("unreadable", None),
    };
    let Ok(before) = file.metadata() else { return ("unreadable", None); };
    if !before.is_file() { return ("unreadable", None); }
    if whole && before.len() > cap { return ("too large", None); }
    let start = before.len().saturating_sub(cap);
    let mut partial_first_line = false;
    if start > 0 {
        let mut previous = [0];
        if file.seek(SeekFrom::Start(start - 1)).is_err() || file.read_exact(&mut previous).is_err() {
            return ("unreadable", None);
        }
        partial_first_line = previous[0] != b'\n';
    }
    let limit = if whole { cap + 1 } else { before.len() - start };
    let mut bytes = Vec::new();
    if (&mut file).take(limit).read_to_end(&mut bytes).is_err() { return ("unreadable", None); }
    let Ok(after) = file.metadata() else { return ("unreadable", None); };
    if whole {
        if bytes.len() as u64 > cap { return ("too large", None); }
        if bytes.len() as u64 != before.len() || !same_file_version(&before, &after) {
            return ("unreadable", None);
        }
    } else {
        if bytes.len() as u64 != limit || !same_file_version(&before, &after) { return ("unreadable", None); }
        if partial_first_line {
            // Never export a partial first log line whose identity key may have been cut away.
            let Some(newline) = bytes.iter().position(|&b| b == b'\n') else { return ("too large", None); };
            bytes.drain(..=newline);
        }
        // Ignore an incomplete final line as well (concurrent append / cap).
        if !bytes.is_empty() && bytes.last() != Some(&b'\n') {
            let Some(newline) = bytes.iter().rposition(|&b| b == b'\n') else { return ("unreadable", None); };
            bytes.truncate(newline + 1);
        }
    }
    let Ok(text) = String::from_utf8(bytes) else { return ("unreadable", None); };
    let text = match lines {
        Some(n) => { let v: Vec<&str> = text.lines().collect(); v[v.len().saturating_sub(n)..].join("\n") + "\n" }
        None => text,
    };
    ("included", Some(text))
}

fn entry(name: &str, status: &'static str, raw: Option<String>) -> Entry {
    let (text, masked) = match raw {
        Some(raw) if name.ends_with(".json") || name == "sleep.log" => {
            let masked = if name == "sleep.log" { mask_sleep_log(&raw) } else { mask_structured(&raw) };
            match masked {
                Some((text, count)) if text.len() as u64 <= JSON_MAX => (text, count),
                other => return Entry { name: name.to_owned(), status: if other.is_some() { "too large" } else { "unreadable" }, text: String::new(), masked: 0 },
            }
        }
        Some(raw) => sanitize(&raw),
        None => (String::new(), 0),
    };
    Entry { name: name.to_owned(), status, text, masked }
}

fn read_trim(p: &Path) -> Option<String> {
    let file = std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(p).ok()?;
    if !file.metadata().ok()?.is_file() { return None; }
    let mut data = Vec::new();
    file.take(4097).read_to_end(&mut data).ok()?;
    if data.len() > 4096 { return None; }
    String::from_utf8(data).ok().map(|s| s.trim().replace(['\r', '\n'], " ")).filter(|s| !s.is_empty())
}

fn system_text(src: &Sources, version: &str, now: i64, offset: i64) -> String {
    let dmi = |f: &str| read_trim(&src.dmi.join(f)).unwrap_or_else(|| "—".to_owned());
    let version = version.replace(['\r', '\n'], " ");
    format!(
        "Centurion {version}\nkernel {}\nNVIDIA driver {}\nproduct {} / {}\nboard {}\nsys_vendor {}\nbios {}\ngenerated {} (local date)\n",
        read_trim(&src.release).unwrap_or_else(|| "—".to_owned()),
        read_trim(&src.nvidia_version).unwrap_or_else(|| "not loaded".to_owned()),
        dmi("product_name"), dmi("product_version"), dmi("board_name"), dmi("sys_vendor"), dmi("bios_version"),
        overview::ymd(now, offset),
    )
}

const README: &str = "Centurion diagnostic report
===========================
Made by Health -> Overview -> Create diagnostic report. Everything here was read as the user;
no administrator rights were used.

Files
  system.txt        Centurion, kernel and NVIDIA driver versions; product, board and BIOS names
  ryzen-smu.json    CPU identity, Linux topology evidence and SMU driver/table metadata (AMD)
  health.log(.1)    classified kernel faults (newest in health.log)
  kernel.log(.1)    kernel-log lines saved per boot (boot=... seq=...)
  sleep.log         the last 200 sleeps
  cooling.json      cooling runs and their baselines
  battery.json      battery capacity history and drain per scene
  dgpu-usage.json   dGPU awake time on battery and its last wake-ups
  dgpu.json         NVIDIA runtime power status (only with an NVIDIA GPU)
  exposure.json     boot record: how each boot ended
  writes.log        the last 200 writes Centurion made to sysfs / firmware

Best-effort redaction before saving (not a guarantee of anonymity)
  boot IDs and known private fields      -> <hidden>
  serial numbers, UUIDs and asset tags   -> <hidden>\n  labelled SSIDs and credentials        -> <hidden>
  MAC addresses                          -> <mac>
  IPv4 and IPv6 addresses                -> <ip>
  user names in home-folder paths        -> <user>
  kernel addresses                       -> <addr>
Only selected files with matching preview digests are archived.\nSystem details and structured files can be limited to selected fields.
Logs are bounded tails. Malformed sleep records are omitted.
Long files are shown in pages when a saved snapshot is available.
Look through the files before you attach them anywhere public.
";

// Linux topology is evidence for investigation, not a verified SMU slot map.
// Keep missing fields null and do not compress sparse physical IDs to slot numbers.
fn ryzen_topology_evidence(root: &Path) -> Value {
    let list = |path: &Path| read_trim(path)
        .filter(|s| s.bytes().all(|b| b.is_ascii_digit() || b",-".contains(&b)));
    let number = |path: &Path| read_trim(path).and_then(|s| s.parse::<i32>().ok());
    let before = list(&root.join("online"));
    let present = list(&root.join("present"));
    let mut dirs = std::collections::BTreeMap::new();
    let mut incomplete = false;
    if let Ok(entries) = std::fs::read_dir(root) {
        for e in entries {
            let Ok(e) = e else { incomplete = true; continue };
            let name = e.file_name();
            let Some(id) = name.to_str().and_then(|s| s.strip_prefix("cpu"))
                .and_then(|s| s.parse::<u32>().ok()) else { continue };
            if dirs.len() >= 512 { incomplete = true; break; }
            dirs.insert(id, e.path());
        }
    } else { incomplete = true; }
    let mut cpus = Vec::new();
    for (cpu, path) in dirs {
        let topo = path.join("topology");
        let mut l3 = Vec::new();
        for index in 0..16 {
            let cache = path.join(format!("cache/index{index}"));
            if number(&cache.join("level")) != Some(3) { continue; }
            l3.push(json!({"id": number(&cache.join("id")), "shared_cpu_list": list(&cache.join("shared_cpu_list"))}));
        }
        cpus.push(json!({
            "linux_cpu": cpu,
            "package_id": number(&topo.join("physical_package_id")),
            "die_id": number(&topo.join("die_id")),
            "core_id": number(&topo.join("core_id")),
            "thread_siblings_list": list(&topo.join("thread_siblings_list")),
            "core_cpus_list": list(&topo.join("core_cpus_list")),
            "l3": l3,
        }));
    }
    let after = list(&root.join("online"));
    json!({"source": "Linux sysfs; not verified SMU slots", "present": present,
        "online_before": before, "online_after": after,
        "online_unchanged": before.is_some() && before == after,
        "enumeration_incomplete": incomplete || cpus.is_empty(), "cpus": cpus})
}

// Driver metadata is evidence only, never authorization for mailbox writes.
fn ryzen_driver_metadata(root: &Path) -> Value {
    let number = |name: &str| read_trim(&root.join(name)).and_then(|s| s.parse::<u32>().ok());
    let version = |name: &str| read_trim(&root.join(name)).filter(|s| {
        !s.is_empty() && s.len() <= 64
            && s.split('.').all(|part| !part.is_empty() && part.bytes().all(|b| b.is_ascii_digit()))
    });
    json!({
        "codename": number("codename"),
        "drv_version": version("drv_version"),
        // Four dotted numbers are a valid IPv4 shape and sanitize() would mask the firmware version as
        // <ip>; the "v" prefix keeps it a version token (see mask_ipv4's alphanumeric-neighbour rule).
        "version": version("version").map(|v| format!("v{v}")),
        "mp1_if_version": number("mp1_if_version"),
    })
}

/// Every entry of the report, sanitized. Missing or unreadable files are kept as entries with a status.
pub fn collect(src: &Sources, version: &str, dgpu: bool, now: i64, offset: i64) -> Vec<Entry> {
    let mut v = vec![
        entry("README.txt", "included", Some(README.to_owned())),
        entry("system.txt", "included", Some(system_text(src, version, now, offset))),
    ];
    if let Some((family, model)) = crate::smu::cpu_ids() {
        let online = read_trim(std::path::Path::new("/sys/devices/system/cpu/online"))
            .filter(|s| s.bytes().all(|b| b.is_ascii_digit() || b",-".contains(&b)));
        let data = serde_json::json!({
            "cpu_family": format!("{family:#x}"),
            "cpu_model": format!("{model:#x}"),
            "online_cpus": online,
            "kernel_lockdown": crate::smu::lockdown_active(),
            "supported_co_family": crate::smu::host_spec().ok().map(|spec| spec.name),
            "smu": crate::pmtable::diagnostics(),
            "ryzen_smu_driver": ryzen_driver_metadata(Path::new("/sys/kernel/ryzen_smu_drv")),
            "linux_topology_evidence": ryzen_topology_evidence(Path::new("/sys/devices/system/cpu")),
        });
        v.push(entry("ryzen-smu.json", "included", Some(data.to_string())));
    }
    for name in ["health.log.1", "health.log", "kernel.log.1", "kernel.log"] {
        let (status, raw) = fetch(&src.state.join(name), LOG_TAIL, None);
        v.push(entry(name, status, raw));
    }
    let (status, raw) = fetch(&src.log_dir.join("sleep.log"), LOG_TAIL, Some(LINES));
    v.push(entry("sleep.log", status, raw));
    for (name, path) in [("cooling.json", src.state.join("cooling.json")), ("battery.json", src.state.join("battery.json")),
                         ("dgpu-usage.json", src.state.join("dgpu.json")), ("exposure.json", src.lib_dir.join("exposure.json"))] {
        let (status, raw) = json_file(&path);
        v.push(entry(name, status, raw));
    }
    let (status, raw) = fetch(&src.log_dir.join("writes.log"), LOG_TAIL, Some(LINES));
    v.push(entry("writes.log", status, raw));
    if dgpu {
        let text = serde_json::to_string_pretty(&crate::dgpu::status()).ok();
        v.push(entry("dgpu.json", if text.is_some() { "included" } else { "unreadable" }, text));
    }
    v
}

// ── output ───────────────────────────────────────────────────────────────────

fn preview_boundary(text: &str, mut offset: usize) -> usize {
    while !text.is_char_boundary(offset) { offset -= 1; }
    offset
}

fn preview_page(text: &str, page: usize) -> &str {
    let start = preview_boundary(text, page * PREVIEW_BYTES);
    let end = preview_boundary(text, ((page + 1) * PREVIEW_BYTES).min(text.len()));
    &text[start..end]
}

// JSON paths skip array indices so one choice applies to every record.
fn field_path(parent: &str, key: &str) -> String {
    format!("{parent}/{}", key.replace('~', "~0").replace('/', "~1"))
}

fn field_paths(value: &Value, path: &str, fields: &mut BTreeSet<String>) -> bool {
    if path.len() > MAX_FIELD_BYTES { return false; }
    match value {
        Value::Object(map) if !map.is_empty() => map.iter().all(|(k, v)| field_paths(v, &field_path(path, k), fields)),
        Value::Array(items) if !items.is_empty() => items.iter().all(|v| field_paths(v, path, fields)),
        _ if !path.is_empty() => {
            fields.insert(path.to_owned());
            fields.len() <= MAX_FIELDS
        }
        _ => true,
    }
}

fn select_json(value: Value, path: &str, fields: &BTreeSet<String>) -> Option<Value> {
    match value {
        Value::Object(map) if !map.is_empty() => {
            let filtered: serde_json::Map<_, _> = map.into_iter().filter_map(|(key, value)| {
                let child = select_json(value, &field_path(path, &key), fields)?;
                Some((key, child))
            }).collect();
            (!filtered.is_empty()).then_some(Value::Object(filtered))
        }
        Value::Array(items) if !items.is_empty() => {
            let filtered: Vec<_> = items.into_iter().filter_map(|v| select_json(v, path, fields)).collect();
            (!filtered.is_empty()).then_some(Value::Array(filtered))
        }
        value => fields.contains(path).then_some(value),
    }
}

const SYSTEM_FIELDS: [&str; 8] = ["Centurion", "kernel", "NVIDIA driver", "product", "board", "sys_vendor", "bios", "generated"];

enum FieldData<'a> { System(Vec<&'a str>), Json(Value), Sleep(Value) }

impl<'a> FieldData<'a> {
    fn read(entry: &'a Entry) -> Option<Self> {
        if entry.status != "included" { return None; }
        if entry.name == "system.txt" {
            let lines: Vec<_> = entry.text.lines().collect();
            return (lines.len() == SYSTEM_FIELDS.len() && lines.iter().zip(SYSTEM_FIELDS).all(|(line, field)|
                line.strip_prefix(field).is_some_and(|v| v.starts_with(' ')))).then_some(Self::System(lines));
        }
        if entry.name == "sleep.log" {
            let records: Vec<Value> = entry.text.lines().map(serde_json::from_str).collect::<Result<_, _>>().ok()?;
            return Some(Self::Sleep(Value::Array(records)));
        }
        entry.name.ends_with(".json").then(|| serde_json::from_str(&entry.text).ok().map(Self::Json)).flatten()
    }

    fn fields(&self) -> BTreeSet<String> {
        let mut fields = BTreeSet::new();
        match self {
            Self::System(_) => fields.extend(SYSTEM_FIELDS.map(str::to_owned)),
            Self::Json(value) | Self::Sleep(value) => {
                if !field_paths(value, "", &mut fields) { fields.clear(); }
            }
        }
        fields
    }

    fn project(self, fields: &BTreeSet<String>) -> Option<String> {
        match self {
            Self::System(lines) => Some(lines.into_iter().zip(SYSTEM_FIELDS)
                .filter(|(_, field)| fields.contains(*field)).map(|(line, _)| format!("{line}\n")).collect()),
            Self::Json(value) => serde_json::to_string(&select_json(value, "", fields)?).ok(),
            Self::Sleep(value) => {
                let Value::Array(records) = select_json(value, "", fields)? else { return None };
                let mut text = String::new();
                for record in records {
                    text.push_str(&serde_json::to_string(&record).ok()?);
                    text.push('\n');
                }
                Some(text)
            }
        }
    }
}

fn project_entry(entry: &mut Entry, requested: Option<&Value>) -> Result<(), &'static str> {
    let Some(requested) = requested else { return Ok(()) };
    let choices = requested.as_array().filter(|v| !v.is_empty() && v.len() <= MAX_FIELDS).ok_or("invalid field selection")?;
    let data = FieldData::read(entry).ok_or("file does not support field selection")?;
    let available = data.fields();
    let mut selected = BTreeSet::new();
    for field in choices {
        let name = field.as_str().ok_or("invalid selected field")?;
        if !available.contains(name) || !selected.insert(name.to_owned()) { return Err("unknown or duplicate selected field"); }
    }
    if selected != available {
        entry.text = data.project(&selected).ok_or("could not select report fields")?;
    }
    Ok(())
}

fn file_preview(e: &Entry) -> Value {
    let first = preview_page(&e.text, 0);
    let mut file = json!({"name": e.name, "status": e.status, "bytes": e.text.len(), "masked": e.masked,
                          "sha256": content_digest(&e.text), "truncated": first.len() < e.text.len(), "text": first});
    if e.status == "included" && first.len() < e.text.len() {
        let digests: Vec<_> = (0..e.text.len().div_ceil(PREVIEW_BYTES))
            .map(|page| content_digest(preview_page(&e.text, page))).collect();
        file["page_sha256"] = json!(digests);
    }
    file
}

fn preview(entries: &[Entry]) -> Value {
    let files: Vec<Value> = entries.iter().map(|entry| {
        let mut file = file_preview(entry);
        if let Some(fields) = FieldData::read(entry).map(|data| data.fields()).filter(|fields| fields.len() > 1) {
            file["fields"] = json!(fields);
        }
        file
    }).collect();
    let masked: u64 = entries.iter().map(|e| e.masked).sum();
    json!({"ok": true, "preview_schema": 2, "files": files, "masked": masked})
}

fn projected_preview(entries: Vec<Entry>, selection: &Value) -> Result<Value, &'static str> {
    let name = selection["name"].as_str().ok_or("invalid selected file")?;
    let mut entry = entries.into_iter().find(|e| e.name == name).ok_or("selected report file unavailable")?;
    project_entry(&mut entry, selection.get("fields"))?;
    Ok(file_preview(&entry))
}

fn content_digest(text: &str) -> String {
    crate::bootlogo::sha256(text.as_bytes()).iter().map(|b| format!("{b:02x}")).collect::<Vec<_>>().join("")
}

// The GUI approves a set of named, sanitized byte streams. A changed source must be reviewed again.
// The caller never supplies archive entry names or contents directly to the packer.
fn reviewed_entries(entries: Vec<Entry>, req: &Value) -> Result<Vec<Entry>, &'static str> {
    if req["preview_schema"].as_u64() != Some(2) { return Err("review the report with the current preview before saving"); }
    let selection = req["selected"].as_array().ok_or("missing report selection")?;
    if selection.is_empty() || selection.len() > entries.len() { return Err("invalid report selection"); }
    let mut selected = std::collections::BTreeMap::new();
    for value in selection {
        let name = value["name"].as_str().ok_or("invalid selected file")?;
        let digest = value["sha256"].as_str().ok_or("missing preview digest")?;
        if name.len() > 128 || digest.len() != 64 || !digest.bytes().all(|b| b.is_ascii_hexdigit()) || selected.insert(name, (digest, value.get("fields"))).is_some() {
            return Err("invalid or duplicate selected file");
        }
    }
    let mut result = Vec::new();
    for mut entry in entries {
        if let Some((digest, fields)) = selected.remove(entry.name.as_str()) {
            project_entry(&mut entry, fields)?;
            if entry.status != "included" || content_digest(&entry.text) != digest {
                return Err("report contents changed after preview; reopen the report and review again");
            }
            result.push(entry);
        }
    }
    if !selected.is_empty() { return Err("selected report file unavailable"); }
    Ok(result)
}

/// Writes the included entries as <root>/<name> in a private staging folder, packs them with tar and
/// copies the archive to `out` (created 0600). Returns the archive size in bytes.
pub fn write_archive(entries: &[Entry], root: &str, out: &Path) -> Result<u64, String> {
    write_archive_with_policy(entries, root, out, true)
}

fn report_component(name: &str) -> bool {
    name.len() <= 128 && name.as_bytes().first().is_some_and(u8::is_ascii_alphanumeric)
        && name.bytes().all(|b| b.is_ascii_alphanumeric() || b".-".contains(&b))
}

fn write_archive_with_policy(entries: &[Entry], root: &str, out: &Path, replace_existing: bool) -> Result<u64, String> {
    let mut names = std::collections::BTreeSet::new();
    if !report_component(root) || entries.iter().filter(|e| e.status == "included")
        .any(|e| !report_component(&e.name) || !names.insert(e.name.as_str())) {
        return Err("invalid or duplicate report entry name".to_owned());
    }
    let name = out.file_name().and_then(|n| n.to_str()).unwrap_or("");
    if !out.is_absolute() || !name.ends_with(".tar.gz") {
        return Err("the report must be saved to an absolute path ending in .tar.gz".to_owned());
    }
    let parent = out.parent().ok_or("bad output path")?;
    if !parent.is_dir() { return Err(format!("{}: no such folder", parent.display())); }
    let tar = ["/usr/bin/tar", "/bin/tar"].iter().map(Path::new).find(|p| p.is_file()).ok_or("tar is not installed")?;

    let nanos = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_nanos());
    let stage = std::env::temp_dir().join(format!("centurion-report-{}-{nanos}", std::process::id()));
    let dir = stage.join(root);
    std::fs::DirBuilder::new().mode(0o700).create(&stage).map_err(|e| format!("{}: {e}", stage.display()))?;
    let result = std::fs::create_dir(&dir).map_err(|e| e.to_string())
        .and_then(|_| pack(entries, root, tar, &stage, &dir, out, replace_existing));
    let _ = std::fs::remove_dir_all(&stage);
    result
}

fn publish_file(tmp: &Path, out: &Path, replace_existing: bool) -> std::io::Result<()> {
    if replace_existing { return std::fs::rename(tmp, out); }
    let from = CString::new(tmp.as_os_str().as_bytes())?;
    let to = CString::new(out.as_os_str().as_bytes())?;
    // Both paths live in the destination directory. This checks for existence
    // in the same operation that publishes the completed file.
    let result = unsafe {
        libc::syscall(libc::SYS_renameat2, libc::AT_FDCWD, from.as_ptr(), libc::AT_FDCWD,
            to.as_ptr(), libc::RENAME_NOREPLACE)
    };
    if result == 0 { return Ok(()); }
    let error = std::io::Error::last_os_error();
    if !matches!(error.raw_os_error(), Some(libc::ENOSYS | libc::EINVAL | libc::EOPNOTSUPP)) {
        return Err(error);
    }
    std::fs::hard_link(tmp, out)?;
    let _ = std::fs::remove_file(tmp);
    Ok(())
}

fn pack(entries: &[Entry], root: &str, tar: &Path, stage: &Path, dir: &Path, out: &Path, replace_existing: bool) -> Result<u64, String> {
    for e in entries.iter().filter(|e| e.status == "included") {
        std::fs::write(dir.join(&e.name), &e.text).map_err(|err| format!("{}: {err}", e.name))?;
    }
    let archive = stage.join("report.tar.gz");
    let status = Command::new(tar).env_clear().env("PATH", "/usr/bin:/bin").env("LC_ALL", "C")
        .arg("-czf").arg(&archive).arg("-C").arg(stage).arg(root)
        .status().map_err(|e| format!("tar: {e}"))?;
    if !status.success() { return Err(format!("tar failed ({status})")); }
    let tmp = out.with_file_name(format!(".centurion-report-{}-{}.partial", std::process::id(),
        std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_nanos())));
    let mut dst = std::fs::OpenOptions::new().write(true).create_new(true).mode(0o600).open(&tmp)
        .map_err(|e| format!("{}: {e}", tmp.display()))?;
    let result = (|| {
        let mut src = std::fs::File::open(&archive).map_err(|e| format!("{}: {e}", archive.display()))?;
        let bytes = std::io::copy(&mut src, &mut dst).map_err(|e| format!("{}: {e}", tmp.display()))?;
        dst.flush().map_err(|e| e.to_string())?;
        dst.sync_all().map_err(|e| e.to_string())?;
        publish_file(&tmp, out, replace_existing).map_err(|e| format!("{}: {e}", out.display()))?;
        Ok(bytes)
    })();
    if result.is_err() { let _ = std::fs::remove_file(&tmp); }
    result
}

/// A writer that fails instead of passing more than `left` bytes on.
struct Limited<W> { inner: W, left: u64 }

impl<W: Write> Write for Limited<W> {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        if buf.len() as u64 > self.left {
            return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput, "invalid or oversized report snapshot"));
        }
        let n = self.inner.write(buf)?;
        self.left -= n as u64;
        Ok(n)
    }
    fn flush(&mut self) -> std::io::Result<()> { self.inner.flush() }
}

// Only included, already sanitized entries are needed by the save request.
fn freeze_entries(path: &Path, entries: &[Entry]) -> std::io::Result<()> {
    if !path.is_absolute() {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput, "invalid or oversized report snapshot"));
    }
    let included: Vec<_> = entries.iter().filter(|e| e.status == "included")
        .map(|e| (&e.name, &e.text)).collect();
    let nanos = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_nanos());
    let tmp = path.with_file_name(format!(".centurion-snapshot-{}-{nanos}.partial", std::process::id()));
    let file = std::fs::OpenOptions::new().write(true).create_new(true).mode(0o600).open(&tmp)?;
    // Streamed through a byte limit: the JSON text, escapes included, is never held whole.
    let mut out = std::io::BufWriter::with_capacity(64 << 10, Limited { inner: &file, left: SNAPSHOT_MAX });
    let result = serde_json::to_writer(&mut out, &included).map_err(std::io::Error::from)
        .and_then(|_| out.flush())
        .and_then(|_| file.sync_all())
        .and_then(|_| publish_file(&tmp, path, false));
    drop(out);
    if result.is_err() { let _ = std::fs::remove_file(&tmp); }
    result
}

fn thaw_entries(path: &Path) -> Option<Vec<Entry>> {
    if !path.is_absolute() { return None; }
    let file = std::fs::OpenOptions::new().read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(path).ok()?;
    let before = file.metadata().ok()?;
    if !before.is_file() || before.uid() != unsafe { libc::geteuid() }
        || before.mode() & 0o077 != 0 || before.nlink() != 1 || before.len() > SNAPSHOT_MAX {
        return None;
    }
    let mut bytes = Vec::new();
    let mut bounded = file.take(before.len() + 1);
    bounded.read_to_end(&mut bytes).ok()?;
    let after = bounded.get_ref().metadata().ok()?;
    if bytes.len() as u64 != before.len() || !same_file_version(&before, &after) {
        return None;
    }
    let entries: Vec<(String, String)> = serde_json::from_slice(&bytes).ok()?;
    if entries.len() > 32 { return None; }
    let mut names = std::collections::BTreeSet::new();
    for (name, _) in &entries {
        if !report_component(name) || !names.insert(name) {
            return None;
        }
    }
    Some(entries.into_iter().map(|(name, text)| Entry { name, text, status: "included", masked: 0 }).collect())
}

/// Return one page from the same private snapshot and digest used for export.
pub fn page_request(req: &Value) -> Value {
    let error = |message| json!({"ok": false, "error": message});
    if unsafe { libc::geteuid() } == 0 {
        return error("the report snapshot is read as the user");
    }
    let Some(path) = req["snapshot"].as_str() else { return error("missing report snapshot"); };
    let Some(page) = req["page"].as_u64().and_then(|n| usize::try_from(n).ok()) else {
        return error("invalid preview page");
    };
    if req["selected"].as_array().map(Vec::len) != Some(1) {
        return error("a preview page requires one selected file");
    }
    let Some(entries) = thaw_entries(Path::new(path)) else { return error("invalid or missing report snapshot"); };
    let entries = match reviewed_entries(entries, req) {
        Ok(entries) => entries,
        Err(message) => return error(message),
    };
    let text = &entries[0].text;
    let page_count = text.len().div_ceil(PREVIEW_BYTES).max(1);
    if page >= page_count { return error("preview page out of range"); }
    json!({"ok": true, "page": page, "page_count": page_count, "text": preview_page(text, page)})
}

/// Op "diag_report": a preview without "out", the archive with it.
pub fn request(req: &Value) -> Value {
    let out = req["out"].as_str();
    let snapshot = req["snapshot"].as_str().map(Path::new);
    // The op is served before tune-helper's root check.
    if (out.is_some() || snapshot.is_some()) && unsafe { libc::geteuid() } == 0 {
        return json!({"ok": false, "error": "the report is written as the user, not as root"});
    }
    if let Some(selection) = req.get("edit_fields") {
        let error = |message| json!({"ok": false, "error": message});
        if out.is_some() { return error("field preview cannot write an archive"); }
        let Some(entries) = snapshot.and_then(thaw_entries) else { return error("invalid or missing report snapshot"); };
        return match projected_preview(entries, selection) {
            Ok(file) => json!({"ok": true, "file": file}),
            Err(message) => error(message),
        };
    }
    let (now, offset) = overview::local_clock();
    let entries = if let (Some(_), Some(snapshot)) = (out, snapshot) {
        match thaw_entries(snapshot) {
            Some(entries) => entries,
            None => return json!({"ok": false, "error": "invalid or missing report snapshot"}),
        }
    } else {
        let version = req["version"].as_str().unwrap_or("unknown");
        collect(&Sources::system(), version, req["dgpu"].as_bool().unwrap_or(false), now, offset)
    };
    match out {
        None => {
            let mut response = preview(&entries);
            if let Some(snapshot) = snapshot {
                if let Err(error) = freeze_entries(snapshot, &entries) {
                    return json!({"ok": false, "error": format!("could not keep report snapshot: {error}")});
                }
                response["frozen"] = json!(true);
                response["page_bytes"] = json!(PREVIEW_BYTES);
            }
            response
        }
        Some(out) => {
            if snapshot.is_none() && req["selected"].as_array().is_some_and(|items| items.iter().any(|item| item.get("fields").is_some())) {
                return json!({"ok": false, "error": "field selection requires a frozen report preview"});
            }
            let entries = match reviewed_entries(entries, req) {
                Ok(entries) => entries,
                Err(error) => return json!({"ok": false, "error": error}),
            };
            let root = format!("centurion-report-{}", overview::ymd(now, offset));
            let output = Path::new(out);
            let archive = match req.get("replace_existing") {
                None | Some(Value::Bool(true)) => write_archive(&entries, &root, output),
                Some(Value::Bool(false)) => write_archive_with_policy(&entries, &root, output, false),
                Some(_) => return json!({"ok": false, "error": "replace_existing must be a boolean"}),
            };
            match archive {
                Ok(bytes) => json!({"ok": true, "file": out, "bytes": bytes,
                                    "included": entries.iter().filter(|e| e.status == "included").count()}),
                Err(error) => json!({"ok": false, "error": error}),
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ryzen_driver_metadata_is_read_only_and_preserves_missing_fields() {
        let root = temp("smu-metadata");
        assert_eq!(ryzen_driver_metadata(&root), json!({"codename": null, "drv_version": null, "version": null, "mp1_if_version": null}));
        for (name, value) in [("codename", "23\n"), ("drv_version", "0.1.9\n"), ("version", "4.98.23.71\n"), ("mp1_if_version", "2\n")] {
            std::fs::write(root.join(name), value).unwrap();
        }
        assert_eq!(ryzen_driver_metadata(&root), json!({"codename": 23, "drv_version": "0.1.9", "version": "v4.98.23.71", "mp1_if_version": 2}));
        // The report text goes through sanitize(): the firmware version must survive it.
        let (clean, masked) = sanitize(&ryzen_driver_metadata(&root).to_string());
        assert_eq!(masked, 0);
        assert!(clean.contains("v4.98.23.71") && !clean.contains("<ip>"));
        // ...whereas the bare form would have been taken for an address.
        assert_eq!(sanitize("\"version\":\"4.98.23.71\"").1, 1);
        std::fs::write(root.join("version"), "invalid").unwrap();
        assert!(ryzen_driver_metadata(&root)["version"].is_null());
        std::fs::remove_dir_all(root).unwrap();
    }

    /// The same samples are checked against the GUI's redaction (gui/tests/diagnostictools_test.cpp).
    #[test]
    fn shared_redaction_samples() {
        for line in include_str!("../tests/redaction-samples.tsv").lines() {
            let [rule, token, text] = line.split('\t').collect::<Vec<_>>()[..] else { panic!("{line}") };
            let (clean, n) = sanitize(text);
            assert_eq!(clean.contains(token), rule == "keep", "{text} -> {clean}");
            assert_eq!(n > 0, rule == "hide", "{text} -> {clean}");
            assert_eq!(sanitize(&clean), (clean.clone(), 0));
        }
    }

    #[test]
    fn overlapping_identity_values_are_masked_in_full() {
        assert_eq!(mask_serials("serial=uuid:alpha beta | end"), ("serial=<hidden> | end".to_owned(), 1));
        assert_eq!(mask_serials("SSID=Private | home network\nssid_counter=9\n"),
                   ("SSID=<hidden>\nssid_counter=9\n".to_owned(), 1));

    }

    fn temp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("centurion-diag-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn identities_go_and_placeholders_and_other_values_stay() {
        let text = "Serial Number: SN-SECRET-1\nUUID: 1234abcd-secret\nID_FS_UUID=abcd-efgh\nPOWER_SUPPLY_SERIAL_NUMBER=BAT-SECRET\n\
                    Asset Tag: AT-SECRET\nSerial Number: Not Specified\nSerial Number: None\n\
                    MAC 00:11:22:33:44:55 and aa-bb-cc-dd-ee-ff\nlink 192.168.1.23 gw 10.0.0.1\n\
                    kernel ffff8881234567ab\nproduct_name: 16ARX8\nkernel 6.18.44\nnvme0: timeout, 0x1 lost\n";
        let (s, n) = sanitize(text);
        for secret in ["SN-SECRET-1", "1234abcd", "abcd-efgh", "BAT-SECRET", "AT-SECRET", "00:11:22", "aa-bb-cc", "192.168.1.23", "10.0.0.1", "ffff8881234567ab"] {
            assert!(!s.contains(secret), "{secret} left in {s}");
        }
        assert!(s.contains("Serial Number: Not Specified") && s.contains("Serial Number: None"), "placeholders stay: {s}");
        assert!(s.contains("product_name: 16ARX8"));
        assert!(s.contains("kernel 6.18.44"), "a version is not an address");
        assert!(s.contains("nvme0: timeout, 0x1 lost"));
        assert!(n >= 8, "masked count {n}");
    }

    #[test]
    fn multi_word_serials_are_hidden_whole() {
        assert_eq!(mask_serials("Serial Number: ABC DEF\n").0, "Serial Number: <hidden>\n");
        assert_eq!(mask_serials("{\"serial\": \"AB CD\", \"x\": 1}").0, "{\"serial\": \"<hidden>\", \"x\": 1}");
        assert_eq!(mask_serials("serial: AB CD  |  model: X").0, "serial: <hidden>  |  model: X");
        assert_eq!(mask_serials("serial: AB model: X").0, "serial: <hidden> model: X");
        // '=' values stay one word, so the rest of a command line survives.
        assert_eq!(mask_serials("root=UUID=12ab-34cd ro quiet").0, "root=UUID=<hidden> ro quiet");
    }

    #[test]
    fn mac_and_ip_boundaries() {
        assert_eq!(mask_macs("x 00:11:22:33:44:55 y").0, "x <mac> y");
        assert_eq!(mask_macs("00:11:22:33:44:5").0, "00:11:22:33:44:5", "too short");
        assert_eq!(mask_macs("a00:11:22:33:44:55").0, "a00:11:22:33:44:55", "part of a longer token");
        assert_eq!(mask_ipv4("ip 10.1.2.3, 300.1.1.1 1.2.3.4.5 v1.2.3").0, "ip <ip>, 300.1.1.1 1.2.3.4.5 v1.2.3");
    }

    #[test]
    fn ipv6_addresses_go_and_look_alikes_stay() {
        assert_eq!(mask_ipv6("from 2001:db8:85a3::8a2e:370:7334 port 22").0, "from <ip> port 22");
        assert_eq!(mask_ipv6("fe80::1c2d:3e4f:5a6b:7c8d%wlan0, ::1").0, "<ip>%wlan0, <ip>");
        assert_eq!(mask_ipv6("[2001:db8::1]:443").0, "[<ip>]:443");
        assert_eq!(mask_ipv6("2001:0db8:0000:0000:0000:ff00:0042:8329").1, 1);
        for keep in ["2026-10-29 10:00:00 up", "nvidia 0000:01:00.0: Xid", "RIP: 0010:foo+0x1/0x2", "std::io and a::b::c", "ratio 16:9",
                     "CPU:2 (1a:44:0) MC1_STATUS", "boot=abcdef12 seq=7", "::", "dead:beef", "ünïcode: ok"] {
            assert_eq!(mask_ipv6(keep), (keep.to_owned(), 0), "{keep}");
        }
        // Through the whole chain: an IPv4-mapped address is masked as one token.
        let (s, n) = sanitize("peer ::ffff:192.168.1.23 via fe80::1");
        assert_eq!(s, "peer <ip> via <ip>");
        assert_eq!(n, 2);
    }

    #[test]
    fn home_paths_lose_the_user_name_only() {
        assert_eq!(mask_user_dir("exe=/home/alice/Games/x.exe arg", "/home/").0, "exe=/home/<user>/Games/x.exe arg");
        assert_eq!(mask_user_dir("\"/home/alice\", '/home/bob' /home/çağrı/x", "/home/").0, "\"/home/<user>\", '/home/<user>' /home/<user>/x");
        assert_eq!(mask_user_dir("cd /home/alice", "/home/").0, "cd /home/<user>");
        assert_eq!(mask_user_dir("ls /home/ and /homework/alice", "/home/"), ("ls /home/ and /homework/alice".to_owned(), 0));
        // Already masked (a second pass, or the README's own text): not counted again.
        assert_eq!(mask_user_dir("/home/<user>/x", "/home/"), ("/home/<user>/x".to_owned(), 0));
        assert_eq!(sanitize(README).1, 0, "the README names the placeholders; none of them is a masked value");
    }

    #[test]
    fn collected_package_has_no_identifiers() {
        let root = temp("collect");
        let (state, logs, lib, dmi) = (root.join("state"), root.join("logs"), root.join("lib"), root.join("dmi"));
        for d in [&state, &logs, &lib, &dmi] { std::fs::create_dir_all(d).unwrap(); }
        std::fs::write(state.join("health.log"), "2026-10-29 10:00:00  boot=abc seq=1  ERROR   NVME   Serial Number: SN-SECRET-2  |  uuid: uuid-secret-9 from 203.0.113.7\n").unwrap();
        std::fs::write(state.join("kernel.log"), "boot=abc seq=2 ether aa:bb:cc:dd:ee:ff ok\n").unwrap();
        std::fs::write(logs.join("sleep.log"), "{\"start\": 1, \"end\": 2, \"woke_by\": \"serial=SN-SECRET-3\"}\n").unwrap();
        std::fs::write(logs.join("writes.log"), "Asset Tag: AT-SECRET-4\n").unwrap();
        std::fs::write(lib.join("exposure.json"), "{\"boots\": [{\"boot\": \"x\", \"start\": 1, \"note\": \"UUID: uuid-secret-5\"}]}").unwrap();
        std::fs::write(state.join("health.log.1"), "boot=previous seq=9 SSID=ARCHIVE-SECRET | old\n").unwrap();
        std::fs::write(state.join("kernel.log.1"), "old kernel UUID: uuid-secret-rotated\n").unwrap();
        for (name, key) in [("cooling.json", "serial_number"), ("battery.json", "machine_id"), ("dgpu.json", "uuid")] {
            std::fs::write(state.join(name), format!(r#"{{"{key}":"JSON-SECRET","sample":42}}"#)).unwrap();
        }
        std::fs::write(dmi.join("product_name"), "16ARX8\n").unwrap();
        std::fs::write(dmi.join("product_serial"), "SN-SECRET-6\n").unwrap();
        let src = Sources { state, log_dir: logs, lib_dir: lib, dmi, release: root.join("none"), nvidia_version: root.join("none") };

        let entries = collect(&src, "2.0.0", false, 1_000, 0);
        let names: Vec<&str> = entries.iter().map(|e| e.name.as_str()).collect();
        assert!(names.contains(&"system.txt") && names.contains(&"exposure.json"));
        assert!(!names.contains(&"dgpu.json"), "no dGPU section unless asked for");
        for name in ["health.log.1", "kernel.log.1", "cooling.json", "battery.json", "dgpu-usage.json"] {
            let file = entries.iter().find(|e| e.name == name).unwrap();
            assert_eq!(file.status, "included", "{name}");
            assert!(file.masked > 0, "{name}");
        }
        let dgpu_status = entry("dgpu.json", "included", Some(r#"{"gpu_uuid":"JSON-SECRET","runtime_status":"active"}"#.into()));
        assert!(dgpu_status.text.contains("<hidden>") && !dgpu_status.text.contains("JSON-SECRET"));
        for e in &entries {
            for secret in ["SN-SECRET", "uuid-secret", "aa:bb:cc:dd:ee:ff", "203.0.113.7", "AT-SECRET", "JSON-SECRET", "ARCHIVE-SECRET"] {
                assert!(!e.text.contains(secret), "{} still has {secret}", e.name);
            }
        }
        let system = &entries.iter().find(|e| e.name == "system.txt").unwrap().text;
        assert!(system.contains("product 16ARX8"), "{system}");
        assert!(!system.contains("SN-SECRET"), "the product_serial file is not read at all");
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn archive_is_written_privately_and_holds_no_identifiers() {
        let root = temp("archive");
        let out = root.join("centurion-report-test.tar.gz");
        let entries = vec![
            Entry { name: "system.txt".into(), status: "included", text: "Serial Number: SN-SECRET-7\nproduct 16ARX8\n".into(), masked: 0 },
            Entry { name: "health.log".into(), status: "not present", text: String::new(), masked: 0 },
        ];
        let text_entries: Vec<Entry> = entries.into_iter().map(|e| { let (t, m) = sanitize(&e.text); Entry { text: t, masked: m, ..e } }).collect();
        let bytes = write_archive(&text_entries, "centurion-report-test", &out).unwrap();
        assert!(bytes > 0);
        let mode = std::fs::metadata(&out).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o600);
        let listing = Command::new("/usr/bin/tar").arg("-tzf").arg(&out).output().unwrap();
        let names = String::from_utf8_lossy(&listing.stdout).to_string();
        assert!(names.contains("centurion-report-test/system.txt") && !names.contains("health.log"), "{names}");
        let body = Command::new("/usr/bin/tar").arg("-xzOf").arg(&out).output().unwrap();
        let body = String::from_utf8_lossy(&body.stdout).to_string();
        assert!(body.contains("product 16ARX8") && !body.contains("SN-SECRET"), "{body}");
        assert!(write_archive(&text_entries, "x", Path::new("relative.tar.gz")).is_err());
        assert!(write_archive(&text_entries, "x", &root.join("report.zip")).is_err());
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn a_planted_fixed_partial_link_is_not_followed() {
        let root = temp("partial-link");
        let victim = root.join("victim.conf");
        std::fs::write(&victim, "ORIGINAL").unwrap();
        std::fs::set_permissions(&victim, std::fs::Permissions::from_mode(0o644)).unwrap();
        std::os::unix::fs::symlink(&victim, root.join("r.tar.gz.partial")).unwrap();
        let entries = vec![Entry { name: "a.txt".into(), status: "included", text: "x".into(), masked: 0 }];
        write_archive(&entries, "r", &root.join("r.tar.gz")).unwrap();
        assert_eq!(std::fs::read_to_string(&victim).unwrap(), "ORIGINAL");
        assert_eq!(std::fs::metadata(&victim).unwrap().permissions().mode() & 0o777, 0o644);
        assert!(std::fs::symlink_metadata(root.join("r.tar.gz")).unwrap().is_file());
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn root_never_writes_the_archive() {
        if unsafe { libc::geteuid() } != 0 { return; }
        let root = temp("as-root");
        let out = root.join("r.tar.gz");
        let r = request(&json!({"op": "diag_report", "out": out}));
        assert_eq!(r["ok"], false, "{r}");
        assert!(!out.exists());
        std::fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn structured_and_bounded_capture() {
        let (text, count) = mask_structured(r#"{"boot":"secret-boot","nested":[{"hostname":"secret-host","ssid":"secret-wifi","value":3}]}"#).unwrap();
        assert!(serde_json::from_str::<Value>(&text).is_ok());
        assert!(mask_structured("{broken").is_none());
        assert_eq!(count, 3); assert!(!text.contains("secret-")); assert!(text.contains("3"));
        let (text, count) = mask_structured(r#"{"headers":{"Proxy-Authorization":"secret-proxy","Set-Cookie":"secret-cookie"},"client_secret":"secret-client","session_token":"secret-session"}"#).unwrap();
        assert_eq!(count, 4);
        assert!(!text.contains("secret-"));
        let (text, count) = mask_boot_tags("BOOT_ID=private boot-uuid=private other_boot=kept");
        assert_eq!(count, 2);
        assert_eq!(text, "BOOT_ID=<hidden> boot-uuid=<hidden> other_boot=kept");
        let root = temp("bounded-capture"); let path = root.join("log");
        std::fs::write(&path, "serial=long-secret-without-newline").unwrap();
        assert_ne!(fetch(&path, 8, None).0, "included");
        std::fs::write(&path, "secret-prefix\ncomplete\npartial").unwrap();
        assert_eq!(fetch(&path, 18, None).1.as_deref(), Some("complete\n"));
        let complete = "first\nlast\n";
        std::fs::write(&path, format!("prior\n{complete}")).unwrap();
        assert_eq!(fetch(&path, complete.len() as u64, None).1.as_deref(), Some(complete));
        assert_eq!(fetch(&path, complete.len() as u64 - 1, None).1.as_deref(), Some("last\n"));
        let link = root.join("link"); std::os::unix::fs::symlink(&path, &link).unwrap();
        assert_eq!(fetch(&link, 32, None).0, "unreadable");
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn reviewed_selection_rejects_changed_duplicate_and_unknown_entries() {
        let capture = || vec![Entry { name: "a.txt".into(), status: "included", text: "first".into(), masked: 0 },
            Entry { name: "b.txt".into(), status: "included", text: "second".into(), masked: 0 }];
        let mut req = json!({"preview_schema": 2, "selected": [{"name": "a.txt", "sha256": content_digest("first")}]});
        assert_eq!(reviewed_entries(capture(), &req).unwrap().len(), 1);
        let mut changed = capture(); changed[0].text.push('!');
        assert!(reviewed_entries(changed, &req).is_err());
        let item = req["selected"][0].clone(); req["selected"].as_array_mut().unwrap().push(item);
        assert!(reviewed_entries(capture(), &req).is_err());
        req["selected"] = json!([{"name": "../secret", "sha256": content_digest("first")}]);
        assert!(reviewed_entries(capture(), &req).is_err());
        assert!(reviewed_entries(capture(), &json!({})).is_err());
    }

    #[test]
    fn frozen_report_archives_the_reviewed_capture() {
        let root = temp("frozen");
        let snapshot = root.join("snapshot.json");
        let source = root.join("source.log");
        std::fs::write(&source, "UUID=private-value\noriginal\n").unwrap();
        let (status, raw) = fetch(&source, LOG_TAIL, None);
        let entries = [entry("source.log", status, raw),
            entry("README.txt", "included", Some(README.to_owned()))];
        let response = preview(&entries);
        freeze_entries(&snapshot, &entries).unwrap();
        let frozen_bytes = std::fs::read(&snapshot).unwrap();
        assert!(freeze_entries(&snapshot, &entries).is_err());
        assert_eq!(std::fs::read(&snapshot).unwrap(), frozen_bytes);
        assert!(std::fs::read_dir(&root).unwrap().all(|entry| {
            !entry.unwrap().file_name().to_string_lossy().ends_with(".partial")
        }));

        std::fs::write(&source, "new content\n").unwrap();
        let out = root.join("report.tar.gz");
        let req = json!({"op": "diag_report", "out": out, "snapshot": snapshot,
            "preview_schema": 2, "selected": [{"name": "source.log", "sha256": response["files"][0]["sha256"]}]});
        if unsafe { libc::geteuid() } != 0 {
            let reply = request(&req);
            assert_eq!(reply["ok"], true, "{reply}");
            let body = Command::new("/usr/bin/tar").arg("-xzOf").arg(&out).output().unwrap();
            assert!(body.status.success());
            assert_eq!(body.stdout, entries[0].text.as_bytes());
            assert!(!String::from_utf8_lossy(&body.stdout).contains("private-value"));
        }

        let link = root.join("link");
        std::os::unix::fs::symlink(&snapshot, &link).unwrap();
        assert!(thaw_entries(&link).is_none());
        std::fs::write(&snapshot, br#"[["../escape","file"]]"#).unwrap();
        assert!(thaw_entries(&snapshot).is_none());
        std::fs::write(&snapshot, br#"[["source.log","tampered"]]"#).unwrap();
        assert!(reviewed_entries(thaw_entries(&snapshot).unwrap(), &req).is_err());
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn snapshot_limit_counts_the_written_json() {
        let root = temp("snapshot-limit");
        let partials = |root: &Path| std::fs::read_dir(root).unwrap()
            .filter(|e| e.as_ref().unwrap().file_name().to_string_lossy().ends_with(".partial")).count();
        // [["a.log","<text>"]] is 14 bytes around the text.
        let max = SNAPSHOT_MAX as usize;
        for (tag, text, ok) in [("below", "x".repeat(max - 15), true), ("exact", "x".repeat(max - 14), true),
                                ("above", "x".repeat(max - 13), false),
                                // Short enough as text, too long once each quote is escaped.
                                ("escaped", "\"".repeat((max - 14) / 2 + 1), false)] {
            let snapshot = root.join(format!("{tag}.json"));
            let entries = [Entry { name: "a.log".into(), status: "included", text, masked: 0 },
                           Entry { name: "b.log".into(), status: "too large", text: "ignored".repeat(1000), masked: 0 }];
            assert_eq!(freeze_entries(&snapshot, &entries).is_ok(), ok, "{tag}");
            assert_eq!(partials(&root), 0, "{tag}");
            if ok {
                assert_eq!(std::fs::metadata(&snapshot).unwrap().len(), (max - if tag == "below" { 1 } else { 0 }) as u64);
                assert_eq!(std::fs::metadata(&snapshot).unwrap().mode() & 0o777, 0o600);
                let thawed = thaw_entries(&snapshot).unwrap();
                assert_eq!((thawed.len(), thawed[0].name.as_str(), thawed[0].text == entries[0].text), (1, "a.log", true));
            } else {
                assert!(!snapshot.exists(), "{tag}");
            }
        }
        // UTF-8 text crosses preview pages unchanged after a round trip.
        let snapshot = root.join("utf8.json");
        let text = "é".repeat(PREVIEW_BYTES / 2) + "x" + &"ğ".repeat(PREVIEW_BYTES);
        freeze_entries(&snapshot, &[Entry { name: "u.log".into(), status: "included", text: text.clone(), masked: 0 }]).unwrap();
        let thawed = thaw_entries(&snapshot).unwrap();
        assert_eq!(thawed[0].text, text);
        for page in 0..3 { assert_eq!(preview_page(&thawed[0].text, page), preview_page(&text, page)); }
        assert!(freeze_entries(Path::new("relative.json"), &[]).is_err());
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn field_preview_paging_and_archive_use_identical_bytes() {
        let root = temp("field-projection");
        let snapshot = root.join("snapshot.json");
        let file = "exposure.json";
        let big = "abé".repeat(PREVIEW_BYTES);
        let entries = [entry(file, "included", Some(json!({"boots": [
            {"boot":"BOOT-SECRET", "text":big, "private":"do not share"},
            {"boot":"OTHER-SECRET", "a/b":1, "a~b":2}
        ]}).to_string()))];
        freeze_entries(&snapshot, &entries).unwrap();
        let catalog = preview(&entries);
        assert_eq!(catalog["files"][0]["fields"], json!(["/boots/a~0b", "/boots/a~1b", "/boots/boot", "/boots/private", "/boots/text"]));
        let mut selection = json!({"name":file,"fields":["/boots/text","/boots/a~1b","/boots/boot"]});
        let filtered = projected_preview(thaw_entries(&snapshot).unwrap(), &selection).unwrap();
        if unsafe { libc::geteuid() } != 0 {
            let reply = request(&json!({"snapshot":snapshot, "edit_fields":selection}));
            assert_eq!(reply["file"], filtered, "{reply}");
        }
        selection["sha256"] = filtered["sha256"].clone();
        assert_eq!(filtered["truncated"], true);
        let req = json!({"snapshot":snapshot, "preview_schema":2, "selected":[selection], "page":1});
        let checked = reviewed_entries(thaw_entries(&snapshot).unwrap(), &req).unwrap();
        assert_eq!(serde_json::from_str::<Value>(&checked[0].text).unwrap(),
            json!({"boots":[{"boot":"<hidden>","text":big},{"a/b":1,"boot":"<hidden>"}]}));
        assert_eq!(filtered["text"], preview_page(&checked[0].text, 0));
        if unsafe { libc::geteuid() } != 0 {
            let p = page_request(&req);
            assert_eq!(p["text"], preview_page(&checked[0].text, 1), "{p}");
        }
        let out = root.join("projected.tar.gz");
        if unsafe { libc::geteuid() } != 0 {
            let mut save = req.clone();
            save["out"] = json!(out);
            let reply = request(&save);
            assert_eq!(reply["ok"], true, "{reply}");
        } else {
            write_archive(&checked, "projected", &out).unwrap();
        }
        let body = Command::new("/usr/bin/tar").arg("-xzOf").arg(&out).output().unwrap();
        assert!(body.status.success());
        assert_eq!(body.stdout, checked[0].text.as_bytes());

        for fields in [json!([]), json!(["/not_available"]), json!(["/boots/text","/boots/text"]), json!(["/boots/private"]), Value::Null] {
            let mut wrong = req.clone();
            wrong["selected"][0]["fields"] = fields;
            assert!(reviewed_entries(thaw_entries(&snapshot).unwrap(), &wrong).is_err());
        }
        let mut wrong = req.clone();
        wrong["selected"][0].as_object_mut().unwrap().remove("fields");
        assert!(reviewed_entries(thaw_entries(&snapshot).unwrap(), &wrong).is_err());
        std::fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn fields_can_be_removed_from_system_details_and_sleep_records() {
        let mut system = entry("system.txt", "included", Some(
            SYSTEM_FIELDS.map(|field| format!("{field} value\n")).join("")));
        project_entry(&mut system, Some(&json!(["kernel", "NVIDIA driver"]))).unwrap();
        assert_eq!(system.text, "kernel value\nNVIDIA driver value\n");
        let mut sleep = entry("sleep.log", "included", Some(concat!(
            r#"{"start":42,"boot":"secret","wake":"key"}"#, "\nmalformed\n",
            r#"{"start":43,"wake":"timer"}"#, "\n").to_owned()));
        project_entry(&mut sleep, Some(&json!(["/start"]))).unwrap();
        assert_eq!(sleep.text, "{\"start\":42}\n{\"start\":43}\n");
        let mut text = entry("kernel.log", "included", Some("example\n".into()));
        assert!(project_entry(&mut text, Some(&json!(["/line"]))).is_err());
    }

    #[test]
    fn preview_lists_every_file_with_its_status() {
        let entries = vec![
            Entry { name: "a.txt".into(), status: "included", text: "é".repeat(PREVIEW_BYTES), masked: 2 },
            Entry { name: "b.log".into(), status: "unreadable", text: String::new(), masked: 0 },
        ];
        let p = preview(&entries);
        assert_eq!(p["masked"], 2);
        assert_eq!(p["files"][1]["status"], "unreadable");
        let shown = p["files"][0]["text"].as_str().unwrap();
        assert!(shown.len() <= PREVIEW_BYTES && shown.is_char_boundary(shown.len()));
        assert_eq!(p["files"][0]["truncated"], true);
        assert_eq!(p["files"][0]["sha256"], content_digest(&entries[0].text));
    }
}
