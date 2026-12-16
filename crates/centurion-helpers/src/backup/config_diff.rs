//! Configuration comparisons. The staged files live as long as their index.
use super::{abs_file, config_home, extract_limited, fail, has_section, is_root, mkdtemp, private_user_file, read_manifest,
            stage_config, stamp, tool, Scratch, MAX_FILE, MAX_UNPACK_BYTES, MAX_UNPACK_MEMBERS, SCENE_HOOKS};
use serde_json::{json, Value};
use std::borrow::Cow;
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::Read;
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

/// Longest list of files / keys / packages a diff reports; the rest is counted.
const DIFF_MAX: usize = 200;
/// Lines shown per changed text file, each way.
const LINES_MAX: usize = 40;
const TEXT_MAX: usize = 256 << 10;
/// Stands for a changed text line that may hold a secret (has_secret_word); the GUI shows it as hidden.
const REDACTED_LINE: &str = "\u{2039}redacted\u{203a}";
/// Not compared: logs (they change all the time) and generated profile facts that differ on every boot.
const DIFF_SKIP: &[&str] = &["user/state/", "system/var/log/", "system-profile/mounts.txt", "system-profile/swaps.txt",
                             "system-profile/modules.txt", "system-profile/running-kernel-config.gz"];
const PACKAGES: &str = "system-profile/packages.txt";

/// {"op":"config_diff","a":"/…","b":"/…"|"current","profile":true} — what changed between two configuration
/// archives, or between one and the configuration as it is now ("current"): files added, removed and changed;
/// for JSON, .ini and KEY=value files (kernel .config, conf.d, make.conf) the keys; for other text the lines; and
/// with `profile` the system profile too, installed packages as added / removed / upgraded. Two archives are
/// put in time order (older first, `swapped` says so). Reads only, as the user; restores nothing.
pub fn config_diff(req: &Value) -> Value {
    compare(req).unwrap_or_else(fail)
}

struct Archive {
    path: PathBuf,
    manifest: Value,
    modified: SystemTime,
}

impl Archive {
    fn open(tar: &Path, input: &Value) -> Result<Self, String> {
        let path = abs_file(input)?;
        let manifest = read_manifest(tar, &path)?;
        let modified = fs::metadata(&path).and_then(|m| m.modified()).unwrap_or(SystemTime::UNIX_EPOCH);
        Ok(Self { path, manifest, modified })
    }

    fn order(&self) -> (&str, SystemTime) {
        (self.manifest["created"].as_str().unwrap_or(""), self.modified)
    }

    fn info(&self) -> Value {
        json!({"created": self.manifest["created"], "centurion_version": self.manifest["centurion_version"],
               "name": self.path.file_name().map(|n| n.to_string_lossy())})
    }

    fn index(&self, tar: &Path, profile: bool) -> Result<Index, String> {
        // One bounded decompression for all selected sections. An empty
        // selector list would make tar extract everything, so skip it entirely.
        let sections: Vec<_> = ["user", "system", "system-profile"].into_iter()
            .filter(|&top| (profile || top != "system-profile") && has_section(&self.manifest, top)).collect();
        let mut index = Index::empty()?;
        if !sections.is_empty() {
            extract_limited(tar, &self.path, &index.stage.0, &sections, MAX_UNPACK_BYTES, MAX_UNPACK_MEMBERS)?;
            for top in sections { index.collect(top)?; }
        }
        Ok(index)
    }
}

type Files = BTreeMap<String, DiffFile>;

struct Index {
    stage: Scratch,
    files: Files,
    unreadable: BTreeSet<String>,
}

impl Index {
    fn empty() -> Result<Self, String> {
        let stage = Scratch(mkdtemp(&std::env::temp_dir(), "centurion-diff-")?);
        Ok(Self { stage, files: Files::new(), unreadable: BTreeSet::new() })
    }

    fn collect(&mut self, top: &str) -> Result<(), String> {
        let dir = self.stage.0.join(top);
        if !fs::symlink_metadata(&dir).map_err(|e| e.to_string())?.is_dir() {
            return Err(format!("{top}: expected an archive directory"));
        }
        collect_files(&dir, top, 0, &mut self.files)
    }

    fn live(profile: bool) -> Result<Self, String> {
        let mut index = Self::empty()?;
        let st = stage_config(&index.stage.0, true, profile, false);
        if st.user.unread_overflow || st.sys.unread_overflow || st.prof.unread_overflow {
            return Err("too many unreadable paths for a reliable live comparison".into());
        }
        for top in ["user", "system", "system-profile"] {
            if index.stage.0.join(top).is_dir() { index.collect(top)?; }
        }
        if let Some(home) = config_home() {
            for path in st.user.unread {
                if let Ok(rel) = path.strip_prefix(&home) {
                    index.unreadable.insert(format!("user/config/{}", rel.display()));
                }
            }
        }
        index.unreadable.extend(st.sys.unread.iter().map(|p| format!("system{}", p.display())));
        index.unreadable.extend(st.prof.unread.iter().map(|p| format!("system-profile/root{}", p.display())));
        // A failed copy can leave a partial file. Never compare its bytes.
        if !index.unreadable.is_empty() {
            index.files.retain(|key, _| !unreadable(key, &index.unreadable));
        }
        Ok(index)
    }
}

fn compare(req: &Value) -> Result<Value, String> {
    if is_root() { return Err("config_diff runs as the user, not through pkexec".into()); }
    let tar = tool("tar").ok_or("tar is not installed")?;
    let mut a = Archive::open(&tar, &req["a"])?;
    let mut b = if req["b"].as_str() == Some("current") { None } else { Some(Archive::open(&tar, &req["b"])?) };
    let swapped = b.as_ref().is_some_and(|other| a.order() > other.order());
    if let Some(other) = b.as_mut().filter(|_| swapped) { std::mem::swap(&mut a, other); }
    let profile = req["profile"].as_bool().unwrap_or(true) && has_section(&a.manifest, "system-profile")
        && b.as_ref().map_or(true, |other| has_section(&other.manifest, "system-profile"));
    let mut left = a.index(&tar, profile)?;
    let (mut right, info) = match b {
        Some(other) => (other.index(&tar, profile)?, other.info()),
        None => (Index::live(profile)?, json!({"current": true, "created": stamp().iso, "name": "current"})),
    };
    // Permission grants (an archive made before they were left out may hold one) are not compared at all.
    let skip = |k: &String| DIFF_SKIP.iter().any(|s| k.starts_with(s))
        || k.strip_prefix("user/config/").is_some_and(private_user_file);
    let ignored = left.files.keys().chain(right.files.keys()).filter(|k| skip(k)).collect::<BTreeSet<_>>().len();
    left.files.retain(|k, _| !skip(k));
    right.files.retain(|k, _| !skip(k));
    let mut d = compare_files(&left.files, &right.files, &right.unreadable, profile)?;
    d["profile_compared"] = json!(profile);
    d["ignored"] = json!(ignored);
    d["swapped"] = json!(swapped);
    d["a"] = a.info();
    d["b"] = info;
    d["ok"] = json!(true);
    Ok(d)
}

enum DiffFile {
    Staged(PathBuf),
    Inline(Vec<u8>),  // the original text representation of a symlink's target
}

impl DiffFile {
    fn read(&self) -> Result<Cow<'_, [u8]>, String> {
        let path = match self {
            Self::Staged(path) => path,
            Self::Inline(text) => return Ok(Cow::Borrowed(text)),
        };
        let read = || -> std::io::Result<Vec<u8>> {
            let file = fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(path)?;
            let meta = file.metadata()?;
            if !meta.is_file() || meta.len() > MAX_FILE {
                return Err(std::io::Error::other("not a regular file within the size limit"));
            }
            let mut bytes = Vec::with_capacity(meta.len() as usize + 1);
            file.take(MAX_FILE + 1).read_to_end(&mut bytes)?;
            if bytes.len() as u64 > MAX_FILE {
                return Err(std::io::Error::other("file exceeds the size limit"));
            }
            Ok(bytes)
        };
        read().map(Cow::Owned).map_err(|e| format!("{}: {e}", path.display()))
    }
}

fn collect_files(dir: &Path, key: &str, depth: usize, out: &mut BTreeMap<String, DiffFile>) -> Result<(), String> {
    if depth > 16 { return Ok(()); }
    for entry in fs::read_dir(dir).map_err(|e| format!("{}: {e}", dir.display()))? {
        let e = entry.map_err(|e| format!("{}: {e}", dir.display()))?;
        let k = format!("{key}/{}", e.file_name().to_string_lossy());
        let p = e.path();
        let md = fs::symlink_metadata(&p).map_err(|e| format!("{}: {e}", p.display()))?;
        if md.is_dir() { collect_files(&p, &k, depth + 1, out)?; }
        else if md.is_file() && md.len() <= MAX_FILE { out.insert(k, DiffFile::Staged(p)); }
        else if md.file_type().is_symlink() {
            // A link is compared by where it points.
            if let Ok(t) = fs::read_link(&p) { out.insert(k, DiffFile::Inline(format!("symbolic link → {}", t.display()).into_bytes())); }
        }
    }
    Ok(())
}

/// Keep exact totals independently of the bounded detail lists.
struct List<T> {
    count: usize,
    rows: Vec<T>,
}

impl<T> List<T> {
    fn new() -> Self { Self { count: 0, rows: Vec::new() } }
    fn push(&mut self, make: impl FnOnce() -> T) {
        self.count += 1;
        if self.rows.len() < DIFF_MAX { self.rows.push(make()); }
    }
    fn truncated(&self) -> bool { self.count > self.rows.len() }
}

fn unreadable(key: &str, prefixes: &BTreeSet<String>) -> bool {
    !prefixes.is_empty() && Path::new(key).ancestors().any(|p| p.to_str().is_some_and(|s| prefixes.contains(s)))
}

/// Read one pair at a time. Reformatting alone does not count, even beyond
/// the display limit. Expensive line/key details are built only for visible rows.
fn compare_files(a: &Files, b: &Files, prefixes: &BTreeSet<String>, profile: bool) -> Result<Value, String> {
    let mut added = List::new();
    let mut removed = List::new();
    let mut unread = List::new();
    let mut changed = List::new();
    let mut packages = None;
    let mut same = 0u64;
    for k in b.keys().filter(|k| !a.contains_key(*k)) { added.push(|| k); }
    for (k, old) in a {
        let Some(new) = b.get(k) else {
            if unreadable(k, prefixes) { unread.push(|| k); } else { removed.push(|| k); }
            continue;
        };
        let (old, new) = (old.read()?, new.read()?);
        if profile && k == PACKAGES {
            packages = Some(package_changes(&String::from_utf8_lossy(&old), &String::from_utf8_lossy(&new)));
        }
        if old == new { same += 1; continue; }
        if k == PACKAGES {
            changed.push(|| json!({"path": k, "kind": "packages", "keys": []}));
        } else if let (Some((kind, x)), Some((_, y))) = (keys_of(k, &old), keys_of(k, &new)) {
            if x == y { same += 1; continue; }
            changed.push(|| json!({"path": k, "kind": kind, "keys": key_changes(k, &x, &y)}));
        } else if sensitive_file(k) {
            changed.push(|| json!({"path": k, "kind": "redacted", "keys": []}));
        } else {
            changed.push(|| text_change(k, &old, &new));
        }
    }
    let truncated = added.truncated() || removed.truncated() || unread.truncated() || changed.truncated();
    let mut result = json!({
        "added": added.rows, "removed": removed.rows, "changed": changed.rows, "same": same, "truncated": truncated,
        "counts": {"added": added.count, "removed": removed.count, "changed": changed.count}
    });
    if !prefixes.is_empty() {
        result["unreadable"] = json!(unread.rows);
        result["counts"]["unreadable"] = json!(unread.count);
    }
    if profile && !unreadable(PACKAGES, prefixes) {
        // When only one snapshot has a package list, compare it with an empty list.
        let package_diff = match packages {
            Some(diff) => diff,
            None => {
                let old = a.get(PACKAGES).map(DiffFile::read).transpose()?.unwrap_or_default();
                let new = b.get(PACKAGES).map(DiffFile::read).transpose()?.unwrap_or_default();
                package_changes(&String::from_utf8_lossy(&old), &String::from_utf8_lossy(&new))
            }
        };
        if ["added", "removed", "changed"].iter().any(|&k| package_diff["counts"][k].as_u64().unwrap_or(0) > DIFF_MAX as u64) {
            result["truncated"] = json!(true);
        }
        result["packages"] = package_diff;
    }
    Ok(result)
}

fn text_change(path: &str, old: &[u8], new: &[u8]) -> Value {
    let (Some(x), Some(y)) = (text_of(old), text_of(new)) else {
        return json!({"path": path, "kind": "binary", "keys": []});
    };
    let lines = line_changes(x, y);
    if lines["removed"].as_array().is_some_and(Vec::is_empty) && lines["added"].as_array().is_some_and(Vec::is_empty) {
        json!({"path": path, "kind": "text", "keys": [], "reordered": true})
    } else {
        json!({"path": path, "kind": "text", "keys": [], "lines": lines})
    }
}

fn text_of(b: &[u8]) -> Option<&str> {
    if b.len() > TEXT_MAX || b.contains(&0) { return None; }
    std::str::from_utf8(b).ok()
}

/// The lines only in `a` and only in `b`, each in file order (a line that only moved is not a change).
fn line_changes(a: &str, b: &str) -> Value {
    fn count(t: &str) -> BTreeMap<&str, i64> { let mut m = BTreeMap::new(); for l in t.lines() { *m.entry(l).or_default() += 1; } m }
    let (ca, cb) = (count(a), count(b));
    let only = |t: &str, mine: &BTreeMap<&str, i64>, other: &BTreeMap<&str, i64>| {
        let mut extra: BTreeMap<&str, i64> = mine.iter().map(|(l, n)| (*l, n - other.get(l).copied().unwrap_or(0))).filter(|(_, n)| *n > 0).collect();
        let mut out = Vec::new();
        let mut more = 0;
        for l in t.lines() {
            if let Some(n) = extra.get_mut(l).filter(|n| **n > 0) {
                *n -= 1;
                if out.len() < LINES_MAX {
                    // A changed line that may hold a secret is counted, not shown.
                    out.push(if has_secret_word(l) { REDACTED_LINE.to_owned() } else { l.chars().take(200).collect::<String>() });
                }
                else { more += 1; }
            }
        }
        (out, more)
    };
    let (removed, more_removed) = only(a, &ca, &cb);
    let (added, more_added) = only(b, &cb, &ca);
    json!({"removed": removed, "added": added, "more": more_removed + more_added})
}

/// The key → value view of a JSON, .ini or KEY=value file, with its kind; None for anything else.
fn keys_of(path: &str, bytes: &[u8]) -> Option<(&'static str, BTreeMap<String, String>)> {
    let text = std::str::from_utf8(bytes).ok()?;
    if path.ends_with(".json") {
        let v: Value = serde_json::from_str(text).ok()?;
        let mut out = BTreeMap::new();
        flatten_json("", &v, &mut out);
        Some(("json", out))
    } else if path.ends_with(".ini") {
        Some(("ini", flatten_ini(text)))
    } else {
        flatten_kv(text).map(|m| ("keys", m))
    }
}

fn flatten_json(prefix: &str, v: &Value, out: &mut BTreeMap<String, String>) {
    match v {
        Value::Object(m) if !m.is_empty() => {
            for (k, x) in m { flatten_json(&join_key(prefix, k), x, out); }
        }
        Value::Array(a) if !a.is_empty() => {
            for (i, x) in a.iter().enumerate() { flatten_json(&format!("{prefix}[{i}]"), x, out); }
        }
        leaf => { out.insert(prefix.to_owned(), leaf.to_string()); }
    }
}

fn flatten_ini(text: &str) -> BTreeMap<String, String> {
    let mut out = BTreeMap::new();
    let mut section = String::new();
    for line in text.lines().map(str::trim) {
        if line.is_empty() || line.starts_with(['#', ';']) { continue; }
        if let Some(s) = line.strip_prefix('[').and_then(|l| l.strip_suffix(']')) {
            section = s.trim().to_owned();
        } else if let Some((k, v)) = line.split_once('=') {
            out.insert(join_key(&section, k.trim()), v.trim().to_owned());
        }
    }
    out
}

fn is_kv_key(k: &str) -> bool {
    k.len() <= 128 && k.chars().next().is_some_and(|c| c.is_ascii_alphabetic() || c == '_')
        && k.chars().all(|c| c.is_ascii_alphanumeric() || "_.-".contains(c))
}

/// KEY=value text — a kernel .config ("# CONFIG_X is not set" counts as a value), conf.d, make.conf, sysctl,
/// /etc/environment — when at least 80 % of its non-comment lines are assignments. Anything else is None.
fn flatten_kv(text: &str) -> Option<BTreeMap<String, String>> {
    let mut out = BTreeMap::new();
    let (mut lines, mut kv) = (0usize, 0usize);
    for l in text.lines().map(str::trim) {
        if l.is_empty() { continue; }
        if let Some(k) = l.strip_prefix("# ").and_then(|r| r.strip_suffix(" is not set")).filter(|k| is_kv_key(k)) {
            out.insert(k.to_owned(), "is not set".to_owned());
            lines += 1;
            kv += 1;
            continue;
        }
        if l.starts_with(['#', ';']) { continue; }
        lines += 1;
        let l = l.strip_prefix("export ").unwrap_or(l);
        if let Some((k, v)) = l.split_once('=') {
            let k = k.trim().trim_end_matches('+').trim();
            if is_kv_key(k) {
                out.insert(k.to_owned(), v.trim().trim_matches('"').to_owned());
                kv += 1;
            }
        }
    }
    (lines > 0 && kv * 10 >= lines * 8).then_some(out)
}

fn join_key(prefix: &str, k: &str) -> String {
    if prefix.is_empty() { k.to_owned() } else { format!("{prefix}.{k}") }
}

/// Words that mark a value as a secret: in a key's last part, in a file's name or in a text line.
const SECRET_WORDS: &[&str] = &["token", "secret", "password", "passwd", "passphrase", "credential", "apikey", "api_key",
                                "api-key", "auth", "cookie", "psk", "private_key", "private-key"];

fn has_secret_word(text: &str) -> bool {
    let t = text.to_ascii_lowercase();
    SECRET_WORDS.iter().any(|w| t.contains(w))
}

/// A file whose whole contents are a secret (by its name): only "changed" is reported.
fn sensitive_file(path: &str) -> bool {
    path.rsplit('/').next().is_some_and(has_secret_word)
}

/// A value that is shown as "changed" only: credentials and tokens by their key, and in scene files the programs
/// a scene starts (its "command" and Studio action hooks), whose arguments can carry secrets.
fn sensitive_key(path: &str, key: &str) -> bool {
    let last = key.rsplit('.').next().unwrap_or(key);
    let last = last.split('[').next().unwrap_or(last);
    if has_secret_word(last) || sensitive_file(path) { return true; }
    let scene = path.contains("/centurion/scenes/") && path.ends_with(".json");
    scene && (key == "command" || key.strip_prefix("studio.").is_some_and(|h| SCENE_HOOKS.contains(&h)))
}

/// The keys whose value differs (a missing key counts as null), values cut to keep the report readable.
/// Sensitive values (sensitive_key) are left out: the row only says that they changed.
fn key_changes(path: &str, a: &BTreeMap<String, String>, b: &BTreeMap<String, String>) -> Vec<Value> {
    let keys: BTreeSet<&String> = a.keys().chain(b.keys()).collect();
    keys.into_iter().filter(|k| a.get(*k) != b.get(*k)).take(DIFF_MAX)
        .map(|k| if sensitive_key(path, k) {
            json!({"key": k, "redacted": true, "added": !a.contains_key(k), "removed": !b.contains_key(k)})
        } else {
            json!({"key": k, "old": a.get(k).map(|v| v.chars().take(160).collect::<String>()),
                   "new": b.get(k).map(|v| v.chars().take(160).collect::<String>())})
        })
        .collect()
}

/// "category/name-1.2.3-r1" → ("category/name", "1.2.3-r1"): the version starts at the first "-digit" after the
/// category. A line without one is a name alone. "name version" (the other distributions' lists, whose names
/// may hold "-digit") splits at the space.
fn split_atom(atom: &str) -> (&str, &str) {
    if let Some((n, v)) = atom.split_once(' ') { return (n, v.trim()); }
    let b = atom.as_bytes();
    let from = atom.find('/').map_or(0, |i| i + 1);
    (from..b.len()).find(|&i| b[i] == b'-' && b.get(i + 1).is_some_and(u8::is_ascii_digit))
        .map_or((atom, ""), |i| (&atom[..i], &atom[i + 1..]))
}

/// Installed packages (the profile's packages.txt) between two backups: added, removed and upgraded or
/// downgraded (same name, another version; slots are paired in version order).
fn package_changes(a: &str, b: &str) -> Value {
    // Borrow names and versions from the two input buffers. One ordered
    // map keeps output deterministic without a separate union of names.
    let mut groups: BTreeMap<&str, [Vec<&str>; 2]> = BTreeMap::new();
    for (side, text) in [a, b].into_iter().enumerate() {
        for line in text.lines().map(str::trim).filter(|s| !s.is_empty()) {
            let (name, version) = split_atom(line);
            groups.entry(name).or_default()[side].push(version);
        }
    }
    let mut added = List::new();
    let mut removed = List::new();
    let mut changed = List::new();
    let atom = |n: &str, v: &str| if v.is_empty() { n.to_owned() } else { format!("{n}-{v}") };
    for (name, [mut old, mut new]) in groups {
        if old == new { continue; }
        old.sort_unstable();
        new.sort_unstable();
        // Remove versions present on both sides before pairing upgrades.
        let common: BTreeSet<_> = old.iter().copied().filter(|v| new.binary_search(v).is_ok()).collect();
        old.retain(|v| !common.contains(v));
        new.retain(|v| !common.contains(v));
        let pairs = old.len().min(new.len());
        for i in 0..pairs { changed.push(|| json!({"name": name, "old": old[i], "new": new[i]})); }
        for v in &old[pairs..] { removed.push(|| atom(name, v)); }
        for v in &new[pairs..] { added.push(|| atom(name, v)); }
    }
    json!({"added": added.rows, "removed": removed.rows, "changed": changed.rows,
           "counts": {"added": added.count, "removed": removed.count, "changed": changed.count}})
}

#[cfg(test)]
mod tests {
    use super::*;

    fn diff_files(a: &Files, b: &Files) -> Result<Value, String> {
        compare_files(a, b, &BTreeSet::new(), false)
    }

    fn files(list: &[(&str, &str)]) -> BTreeMap<String, DiffFile> {
        list.iter().map(|(k, v)| (k.to_string(), DiffFile::Inline(v.as_bytes().to_vec()))).collect()
    }

    #[test]
    fn unreadable_files_do_not_consume_the_removed_list_or_its_count() {
        let mut a = files(&[("system/hidden-other/config", "old"), ("system/private", "old")]);
        for i in 0..=DIFF_MAX {
            a.insert(format!("system/hidden/{i}"), DiffFile::Inline(vec![]));
        }
        let prefixes = BTreeSet::from(["system/hidden".to_owned(), "system/private".to_owned()]);
        let d = compare_files(&a, &Files::new(), &prefixes, false).unwrap();
        assert_eq!(d["removed"], json!(["system/hidden-other/config"]));
        assert_eq!(d["counts"]["removed"], 1);
        assert_eq!(d["counts"]["unreadable"], DIFF_MAX + 2);
        assert_eq!(d["unreadable"].as_array().unwrap().len(), DIFF_MAX);
        assert_eq!(d["truncated"], true);
    }

    #[test]
    fn package_details_are_bounded_with_one_or_both_sides_present() {
        let before = (0..=DIFF_MAX).map(|i| format!("cat/p{i}-1\n")).collect::<String>();
        let after = before.replace("-1\n", "-2\n");
        let a = files(&[(PACKAGES, &before)]);
        let b = files(&[(PACKAGES, &after)]);
        for (right, field) in [(&b, "changed"), (&Files::new(), "removed")] {
            let d = compare_files(&a, right, &BTreeSet::new(), true).unwrap();
            assert_eq!(d["truncated"], true);
            assert_eq!(d["packages"]["counts"][field], DIFF_MAX + 1);
            assert_eq!(d["packages"][field].as_array().unwrap().len(), DIFF_MAX);
        }
    }

    #[test]
    fn comparison_rejects_a_link_in_place_of_a_section() {
        let mut index = Index::empty().unwrap();
        std::os::unix::fs::symlink(".", index.stage.0.join("system")).unwrap();
        assert!(index.collect("system").is_err());
        assert!(index.files.is_empty());
    }

    #[test]
    fn archive_index_owns_selected_sections_until_drop() {
        let Some(tar) = tool("tar") else { return };
        let base = Scratch(mkdtemp(&std::env::temp_dir(), "centurion-test-archive-").unwrap());
        let path = base.0.join("fixture.tar");
        for top in ["user", "system", "system-profile"] {
            fs::create_dir(base.0.join(top)).unwrap();
            fs::write(base.0.join(top).join("item"), top).unwrap();
        }
        let manifest = json!({"format":super::super::CONFIG_FORMAT, "version":1,
            "contents":{"user_state":1,"system":1,"system_profile":1}});
        fs::write(base.0.join(super::super::MANIFEST), manifest.to_string()).unwrap();
        assert!(std::process::Command::new(&tar).current_dir(&base.0)
            .args(["-cf","fixture.tar",super::super::MANIFEST,"user","system","system-profile"])
            .status().unwrap().success());
        let archive = Archive::open(&tar, &json!(path)).unwrap();
        for profile in [false, true] {
            let index = archive.index(&tar, profile).unwrap();
            let stage = index.stage.0.clone();
            assert_eq!(index.files.len(), if profile { 3 } else { 2 });
            assert_eq!(index.files["user/item"].read().unwrap().as_ref(), b"user");
            assert_eq!(stage.join("system-profile").exists(), profile);
            drop(index);
            assert!(!stage.exists());
        }
    }

    #[test]
    fn diff_reports_changed_keys() {
        let a = files(&[("user/config/centurion/x.json", r#"{"gpu":{"offset":-30,"name":"A"},"keep":1}"#)]);
        let b = files(&[("user/config/centurion/x.json", r#"{"gpu":{"offset":-25,"name":"A"},"keep":1,"new":true}"#)]);
        let d = diff_files(&a, &b).unwrap();
        assert_eq!(d["changed"], json!([{"path": "user/config/centurion/x.json", "kind": "json", "keys": [
            {"key": "gpu.offset", "old": "-30", "new": "-25"},
            {"key": "new", "old": null, "new": "true"}]}]));
        assert_eq!(d["same"], 0);
    }

    #[test]
    fn diff_masks_secrets_and_scene_programs() {
        let scene = "user/config/centurion/scenes/Work.json";
        let a = files(&[(scene, r#"{"command":"tool --token=abc","studio":{"before":"x --pw 1","icon":"A"}}"#),
                        ("system-profile/root/etc/environment", "PATH=/bin\nAPI_TOKEN=s3cr3t-old\n"),
                        ("user/config/centurion/notes.txt", "plain\npassword: hunter2\n"),
                        ("user/config/centurion/some-token", "aaa\n")]);
        let b = files(&[(scene, r#"{"command":"tool --token=xyz","studio":{"before":"x --pw 2","icon":"B"}}"#),
                        ("system-profile/root/etc/environment", "PATH=/bin\nAPI_TOKEN=s3cr3t-new\n"),
                        ("user/config/centurion/notes.txt", "plain\npassword: swordfish\n"),
                        ("user/config/centurion/some-token", "bbb\n")]);
        let d = diff_files(&a, &b).unwrap();
        let text = d.to_string();
        for secret in ["abc", "xyz", "--pw", "s3cr3t", "hunter2", "swordfish", "aaa", "bbb"] {
            assert!(!text.contains(secret), "{secret} leaked: {text}");
        }
        let row = |p: &str| d["changed"].as_array().unwrap().iter().find(|r| r["path"] == p).cloned().unwrap();
        assert_eq!(row(scene)["keys"], json!([
            {"key": "command", "redacted": true, "added": false, "removed": false},
            {"key": "studio.before", "redacted": true, "added": false, "removed": false},
            {"key": "studio.icon", "old": "\"A\"", "new": "\"B\""}]));
        assert_eq!(row("system-profile/root/etc/environment")["keys"],
                   json!([{"key": "API_TOKEN", "redacted": true, "added": false, "removed": false}]));
        assert_eq!(row("user/config/centurion/notes.txt")["lines"]["added"], json!([REDACTED_LINE]));
        assert_eq!(row("user/config/centurion/some-token"), json!({"path": "user/config/centurion/some-token", "kind": "redacted", "keys": []}));
    }

    #[test]
    fn diff_ignores_reformatting() {
        let a = files(&[("system/etc/centurion/a.json", "{\"x\":1}")]);
        let b = files(&[("system/etc/centurion/a.json", "{\n  \"x\": 1\n}\n")]);
        let d = diff_files(&a, &b).unwrap();
        assert_eq!(d["changed"], json!([]));
        assert_eq!(d["same"], 1);
    }

    #[test]
    fn diff_added_removed_and_opaque_files() {
        let a = files(&[("user/config/centurion/old.json", "{}"), ("system/etc/centurion/blob", "1")]);
        let b = files(&[("user/config/centurion/new.json", "{}"), ("system/etc/centurion/blob", "2")]);
        let d = diff_files(&a, &b).unwrap();
        assert_eq!(d["added"], json!(["user/config/centurion/new.json"]));
        assert_eq!(d["removed"], json!(["user/config/centurion/old.json"]));
        assert_eq!(d["changed"], json!([{"path": "system/etc/centurion/blob", "kind": "text", "keys": [],
                                         "lines": {"removed": ["1"], "added": ["2"], "more": 0}}]));
        assert_eq!(d["truncated"], false);
    }

    #[test]
    fn diff_reads_staged_pairs_and_counts_changes_beyond_the_display_limit() {
        let stage = Scratch(mkdtemp(&std::env::temp_dir(), "centurion-test-diff-").unwrap());
        let (a_dir, b_dir) = (stage.0.join("a"), stage.0.join("b"));
        fs::create_dir(&a_dir).unwrap();
        fs::create_dir(&b_dir).unwrap();
        let name = |i| format!("sample-{i:03}");
        for i in 0..DIFF_MAX + 1 {
            fs::write(a_dir.join(name(i)), b"old file\n").unwrap();
            fs::write(b_dir.join(name(i)), b"new file\n").unwrap();
        }
        std::os::unix::fs::symlink("missing-before", a_dir.join("unchanged-link")).unwrap();
        std::os::unix::fs::symlink("missing-before", b_dir.join("unchanged-link")).unwrap();
        let (mut a, mut b) = (BTreeMap::new(), BTreeMap::new());
        collect_files(&a_dir, "system", 0, &mut a).unwrap();
        collect_files(&b_dir, "system", 0, &mut b).unwrap();
        let diff = diff_files(&a, &b).unwrap();
        assert_eq!(diff["same"], 1);
        assert_eq!(diff["counts"]["changed"], DIFF_MAX + 1);
        assert_eq!(diff["changed"].as_array().unwrap().len(), DIFF_MAX);
        assert_eq!(diff["truncated"], true);
    }

    #[test]
    fn ini_keys_by_section() {
        let a = keys_of("x.ini", b"[gpu]\n# note\nclock = 1\n").unwrap().1;
        let b = keys_of("x.ini", b"[gpu]\nclock=2\n[cpu]\nvolt=3\n").unwrap().1;
        let keys: Vec<Value> = key_changes("x.ini", &a, &b);
        assert_eq!(keys.len(), 2);
        assert_eq!(keys[0]["key"], "cpu.volt");
        assert_eq!(keys[1]["key"], "gpu.clock");
    }

    #[test]
    fn kernel_config_and_conf_files_by_key() {
        let a = b"# Linux kernel config\nCONFIG_A=y\n# CONFIG_B is not set\nCONFIG_C=\"x\"\n";
        let b = b"# Linux kernel config\nCONFIG_A=m\nCONFIG_B=y\nCONFIG_C=\"x\"\n";
        let d = diff_files(&files(&[("system-profile/root/usr/src/linux/.config", std::str::from_utf8(a).unwrap())]),
                           &files(&[("system-profile/root/usr/src/linux/.config", std::str::from_utf8(b).unwrap())])).unwrap();
        assert_eq!(d["changed"][0]["kind"], "keys");
        assert_eq!(d["changed"][0]["keys"], json!([{"key": "CONFIG_A", "old": "y", "new": "m"},
                                                    {"key": "CONFIG_B", "old": "is not set", "new": "y"}]));
        // prose is not mistaken for assignments
        assert!(flatten_kv("This is a note.\nIt has a=b once.\nAnd more words.\n").is_none());
        assert!(flatten_kv("export PATH=/bin\nLANG=C\n").is_some());
    }

    #[test]
    fn text_files_by_line() {
        let l = line_changes("a\nb\nc\nb\n", "c\nb\na\nd\n");
        assert_eq!(l, json!({"removed": ["b"], "added": ["d"], "more": 0}));
        let l = line_changes(&"old\n".repeat(LINES_MAX + 5), &"new\n".repeat(LINES_MAX + 3));
        assert_eq!(l, json!({"removed": vec!["old"; LINES_MAX], "added": vec!["new"; LINES_MAX], "more": 8}));
        let d = diff_files(&files(&[("system-profile/root/var/lib/portage/world", "x/a\ny/b\n")]),
                           &files(&[("system-profile/root/var/lib/portage/world", "y/b\nx/a\n")])).unwrap();
        assert_eq!(d["changed"][0]["reordered"], true);
    }

    #[test]
    fn package_lists() {
        assert_eq!(split_atom("sys-kernel/gentoo-sources-6.6.30"), ("sys-kernel/gentoo-sources", "6.6.30"));
        assert_eq!(split_atom("media-libs/libsdl2-2.30.1-r1"), ("media-libs/libsdl2", "2.30.1-r1"));
        assert_eq!(split_atom("dev-qt/qt6-base-6.7.2"), ("dev-qt/qt6-base", "6.7.2"));
        assert_eq!(split_atom("app-misc/foo"), ("app-misc/foo", ""));
        assert_eq!(split_atom("gcc-14-base 14.2.0-4"), ("gcc-14-base", "14.2.0-4"));
        let p = package_changes("a/x-1.0\nb/y-2.0\nc/slot-1.0\nc/slot-2.0\nd/gone-1\n",
                                "a/x-1.1\nb/y-2.0\nc/slot-2.0\nc/slot-3.0\ne/new-5\n");
        assert_eq!(p["changed"], json!([{"name": "a/x", "old": "1.0", "new": "1.1"}, {"name": "c/slot", "old": "1.0", "new": "3.0"}]));
        assert_eq!(p["added"], json!(["e/new-5"]));
        assert_eq!(p["removed"], json!(["d/gone-1"]));
    }

}
