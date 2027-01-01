//! Which storage device a file belongs to, and writes that only reach that device.

use super::*;

/// These targets are plain sysfs attributes whose names can be reused after
/// device removal. Do not generalize to command-backed or CPU-policy targets.
pub fn scoped_storage(t: &Tunable) -> bool {
    matches!(t.target, Target::NvmeQueue(..) | Target::NvmeControllerLatency(..) | Target::F2fs(..) | Target::ZramMemLimit(..) | Target::PerBlock(..))
}

/// These numbered slots may point at a different device after a topology change.
pub fn bound_storage(t: &Tunable) -> bool {
    matches!(t.target, Target::NvmeQueue(..) | Target::NvmeControllerLatency(..) | Target::F2fs(..))
}

/// Label the actual attribute selected in this describe, never resolve a
/// second slot just for its display name.
pub(super) fn storage_label_at(t: &Tunable, path: &Path) -> Option<String> {
    let device = match t.target {
        Target::F2fs(..) => path.parent()?,
        Target::NvmeQueue(..) | Target::NvmeControllerLatency(..) => path.parent()?.parent()?,
        _ => return None,
    };
    let name = device.file_name()?.to_str()?;
    let model = match t.target {
        Target::NvmeQueue(..) => read(&device.join("device/model")),
        Target::NvmeControllerLatency(..) => read(&device.join("model")),
        _ => None,
    };
    Some(match model {
        Some(model) => format!("{} · {} ({name})", t.label, model.trim()),
        None => format!("{} · {name}", t.label),
    })
}


pub(super) fn storage_token(scope: &str, evidence: &Value) -> String {
    let digest: String = crate::bootlogo::sha256(evidence.to_string().as_bytes())
        .iter().map(|byte| format!("{byte:02x}")).collect();
    format!("{scope}-v1:{digest}")
}

/// Resolve a trusted udev identifier to the same block object as sysfs. Never
/// open the block device. If udev is absent or the link is ambiguous, callers
/// can use the filesystem's current mount incarnation instead.
fn block_id(dir: &Path, block: &Path) -> Option<String> {
    use std::os::unix::fs::{FileTypeExt, MetadataExt};
    let owner = dir.symlink_metadata().ok()?;
    if !owner.is_dir() || owner.uid() != 0 || owner.mode() & 0o022 != 0 { return None; }
    let dev = read(&block.join("dev"))?;
    let (major, minor) = dev.split_once(':')?;
    let expected = libc::makedev(major.parse().ok()?, minor.parse().ok()?);
    let mut found = None;
    for entry in dir.read_dir().ok()?.flatten() {
        let Ok(name) = entry.file_name().into_string() else { continue };
        if !valid_draft_wwid(&format!("uuid.{name}")) { continue; }
        let Ok(link) = entry.path().symlink_metadata() else { continue };
        if !link.is_symlink() || link.uid() != 0 { continue; }
        let Ok(target) = entry.path().metadata() else { continue };
        if !target.file_type().is_block_device() || target.rdev() != expected { continue; }
        if found.replace(name).is_some() { return None; }
    }
    found
}

fn persistent_storage_evidence(t: &Tunable, path: &Path) -> Option<Value> {
    match t.target {
        Target::NvmeQueue(_, slot) | Target::NvmeControllerLatency(slot) => {
            let devices = nvme_namespaces();
            let (serial_ns, namespace) = devices.get(slot)?;
            let wwid = read(&namespace.join("wwid")).filter(|w| valid_draft_wwid(w))?;
            if devices.iter().filter(|(s, _)| s == serial_ns).count() != 1 ||
                devices.iter().filter(|(_, d)| read(&d.join("wwid")).as_deref() == Some(wwid.as_str())).count() != 1 {
                return None;
            }
            Some(json!(["nvme", serial_ns, wwid]))
        }
        Target::F2fs(..) => {
            let name = path.parent()?.file_name()?;
            let block = canonical_in_sysfs(&Path::new("/sys/class/block").join(name))?;
            if !block.join("partition").is_file() { return None; }
            let parent = block.parent()?;
            let wwid = read(&parent.join("wwid")).filter(|w| valid_draft_wwid(w))?;
            if nvme_namespaces().iter().filter(|(_, d)| read(&d.join("wwid")).as_deref() == Some(wwid.as_str())).count() != 1 {
                return None;
            }
            let partition = block_id(Path::new("/dev/disk/by-partuuid"), &block)?;
            let filesystem = block_id(Path::new("/dev/disk/by-uuid"), &block)?;
            Some(json!(["f2fs-nvme-partition", wwid, partition, filesystem]))
        }
        _ => None,
    }
}

/// An opaque profile identity and an opaque identity for the current boot and
/// sysfs inode. Raw identifiers stay inside the helper. The returned stamp is
/// also used for the actual descriptor check immediately before the write.
pub fn storage_binding(t: &Tunable, path: &Path) -> Option<(String, String, Value)> {
    if !bound_storage(t) { return None; }
    let boot = crate::bootguard::boot_id();
    if boot.is_empty() { return None; }
    let stamp = storage_stamp(t, path)?;
    let persistent = persistent_storage_evidence(t, path);
    if !matches!(t.target, Target::F2fs(..)) && persistent.is_none() { return None; }
    if storage_stamp(t, path).as_ref() != Some(&stamp) { return None; }
    let instance = storage_token("session", &json!([boot, t.key, stamp, persistent]));
    let target = persistent.map_or_else(|| instance.clone(), |evidence| {
        storage_token("device", &json!([path.file_name().and_then(|n| n.to_str()), evidence]))
    });
    Some((target, instance, stamp))
}

/// Boot-local incarnation evidence. For NVMe queues also require a non-placeholder
/// namespace WWID. The inode is not a durable physical identifier across boots.
/// Capture is passive; no block-device or PCI configuration file is opened.
pub fn storage_stamp(t: &Tunable, path: &Path) -> Option<Value> {
    if !scoped_storage(t) || !files(t).iter().any(|p| p == path) { return None; }
    let mut stamp = storage_stamp_at(Path::new("/sys"), path, matches!(t.target, Target::NvmeQueue(..)))?;
    if matches!(t.target, Target::NvmeControllerLatency(..)) {
        stamp["controller_identity"] = json!(storage_token("device", &persistent_storage_evidence(t, path)?));
    }
    Some(stamp)
}

pub(super) fn storage_stamp_at(root: &Path, path: &Path, nvme: bool) -> Option<Value> {
    use std::os::unix::fs::MetadataExt;
    let real = path.canonicalize().ok()?;
    if !real.starts_with(root) || real == root { return None; }
    let parent = real.parent()?;
    let first = std::fs::metadata(&real).ok()?;
    let dir = std::fs::metadata(parent).ok()?;
    if !first.is_file() || !dir.is_dir() { return None; }
    let wwid = if nvme {
        if parent.file_name()?.to_str()? != "queue" { return None; }
        Some(read(&parent.parent()?.join("wwid")).filter(|w| valid_draft_wwid(w))?)
    } else { None };
    let second = std::fs::metadata(&real).ok()?;
    let dir2 = std::fs::metadata(parent).ok()?;
    if path.canonicalize().ok()? != real || (first.dev(), first.ino()) != (second.dev(), second.ino())
        || (dir.dev(), dir.ino()) != (dir2.dev(), dir2.ino()) { return None; }
    Some(json!({"path":real,"dev":first.dev(),"ino":first.ino(),"parent_dev":dir.dev(),"parent_ino":dir.ino(),"wwid":wwid}))
}

pub fn gc_peer(path: &Path, attr: &str) -> Result<u64, String> {
    read_trimmed(&path.with_file_name(attr)).ok().and_then(|s| s.parse().ok())
        .ok_or_else(|| format!("cannot verify F2FS {attr}"))
}

// A failed first write or an external edit must not invert the live pair.
pub fn check_gc_write(t: &Tunable, path: &Path, value: &str) -> Result<(), String> {
    let millis = || value.parse::<u64>().map_err(|_| "invalid F2FS sleep time");
    let valid = match t.target {
        Target::F2fs("gc_min_sleep_time", _) => millis()? <= gc_peer(path, "gc_max_sleep_time")?,
        Target::F2fs("gc_max_sleep_time", _) => millis()? >= gc_peer(path, "gc_min_sleep_time")?,
        _ => true,
    };
    if valid { Ok(()) } else { Err("F2FS GC sleep bounds changed before write".into()) }
}

/// An original that means nothing any more. The async depth is a limit of the disk scheduler: with "none" the
/// kernel refuses every write to it (EINVAL) and has put its own default back when the scheduler went away.
/// A device, an interrupt or a mounted file system that went away took its own value with it.
pub fn restore_moot(t: &Tunable, path: &Path) -> bool {
    target_gone(path) || matches!(t.target, Target::PerBlock("async_depth")) && no_disk_scheduler(path)
}

/// The file went away for good, and the value written to it as well: whatever comes back in its place starts with the
/// kernel's own. True for a device on a real bus, a virtual block device, an interrupt, a mounted file system, and the
/// settings of a disk scheduler or CPU governor that is no longer the chosen one. Not for what returns with its old value
/// or cannot be told: the files of a CPU that is offline, debugfs, firmware limits, a network interface with a new name.
pub fn target_gone(path: &Path) -> bool {
    if !not_there(path) { return false; }
    if let Some(owner) = choice_dir(path) { return owner != "schedutil"; }  // schedutil keeps its values for the next time
    let Some(dir) = path.parent() else { return false };
    let under = |roots: &[&str]| roots.iter().any(|r| dir.starts_with(r));
    if under(&["/proc/irq", "/sys/fs/ext4", "/sys/fs/btrfs", "/sys/fs/f2fs",
               "/sys/devices/virtual/bdi", "/sys/devices/virtual/block", "/sys/devices/virtual/nvme-subsystem"]) { return not_there(dir); }
    if !dir.strip_prefix("/sys/devices").is_ok_and(|p| p.to_str().is_some_and(|p| p.starts_with("pci"))) { return false; }
    // A renamed interface leaves the `net` directory of its device where it was.
    if let Some(net) = dir.ancestors().find(|a| a.file_name().is_some_and(|n| n == "net")) { return not_there(net); }
    // Attribute groups come and go on a device that stays.
    let device = if dir.file_name().is_some_and(|n| n == "power" || n == "link") { dir.parent().unwrap_or(dir) } else { dir };
    not_there(device)
}

/// The file belonged to a disk scheduler or CPU governor and went away with it.
pub fn left_with_choice(path: &Path) -> bool { choice_dir(path).is_some() && not_there(path) }

/// Not there. An error that says anything else is no proof of that.
fn not_there(p: &Path) -> bool { std::fs::symlink_metadata(p).is_err_and(|e| e.kind() == std::io::ErrorKind::NotFound) }

/// The directory that only exists while its disk scheduler (`iosched`) or CPU governor is the chosen one.
fn choice_dir(path: &Path) -> Option<&str> {
    let dir = path.parent()?;
    let name = dir.file_name()?.to_str()?;
    let governor = ["ondemand", "conservative", "schedutil"].contains(&name) && dir.starts_with(Path::new(CPU_DIR).join("cpufreq"));
    (governor || name == "iosched" && dir.starts_with("/sys/devices")).then_some(name)
}

/// Keys that share one file, each with a part of its own (the scheduler's feature bits): an original per key.
/// Any other two keys on one file are names of the same value.
pub fn part_of_file(t: &Tunable) -> bool { matches!(t.target, Target::SchedFeature(_)) }

/// Use the actual opened attribute descriptor for the write. Checking a path
/// and then calling the normal writer would reopen it after a hotplug race.
/// No truncate on open: the identity is checked before the first write.
pub fn write_scoped_storage(t: &Tunable, path: &Path, data: &str, expected: &Value) -> Result<(), String> {
    Ok(try_write_scoped_storage(t, path, data, expected)?)
}

/// `write_scoped_storage` with the reason as a code.
pub fn try_write_scoped_storage(t: &Tunable, path: &Path, data: &str, expected: &Value) -> Result<(), Refusal> {
    use std::io::Write;
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
    end_read_pass();
    if storage_stamp(t, path).as_ref() != Some(expected) { return Err("storage target identity changed".into()); }
    let real = Path::new(expected["path"].as_str().ok_or("storage stamp path missing")?);
    let mut fd = std::fs::OpenOptions::new().write(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC)
        .open(real).map_err(|e| WriteError::plain(&e))?;
    let meta = fd.metadata().map_err(|e| WriteError::plain(&e))?;
    if !meta.is_file() || expected["dev"].as_u64() != Some(meta.dev()) || expected["ino"].as_u64() != Some(meta.ino())
        || storage_stamp(t, path).as_ref() != Some(expected) {
        return Err("storage descriptor no longer matches the planned target".into());
    }
    check_gc_write(t, path, data)?;
    check_device_limit(t, path, data)?;
    let n = retry_busy(busy_errno(t), || fd.write(data.as_bytes()).map_err(|e| WriteError::plain(&e)))?;
    if n != data.len() { return Err("short sysfs write".into()); }
    if storage_stamp(t, path).as_ref() != Some(expected) { return Err("storage target changed during write; result unknown".into()); }
    Ok(())
}
