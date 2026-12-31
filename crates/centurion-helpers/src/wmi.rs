//! WMI blocks and the ACPI objects behind them, found through the kernel's WMI bus.

use std::fs;
use std::path::{Path, PathBuf};

const WMI_DEVICES: &str = "/sys/bus/wmi/devices";
pub(crate) const DSDT: &str = "/sys/firmware/acpi/tables/DSDT";

/// ACPI path of the method behind a WMI method block, found through the WMI bus:
/// the block's ACPI device (firmware_node/path) + "WM" + its object_id.
pub fn wmi_method_path(guid: &str) -> Result<String, String> {
    wmi_node(guid).map(|n| format!("{}.WM{}", n.dev, n.oid))
}

/// A WMI block as the kernel's WMI bus describes it.
pub struct WmiNode {
    pub dev: String,          // ACPI device that owns the block, short form (\_SB.GZFD)
    pub oid: String,          // the block's two-character object id
    pub instances: u32,       // instance_count (data blocks; 1 when the bus does not say)
    pub expensive: bool,      // flagged expensive: switched on through WCxx before a query, if the firmware has one
}

impl WmiNode {
    /// An expensive block wants WCxx(1) before a query. Firmware that names no WCxx has
    /// nothing to switch on and the query is the whole protocol, as in the kernel's wmi.c
    /// (the 16AFR10H flags WQA3, WQA6, WQA9 and WQAD expensive and defines no WC method).
    pub fn queryable(&self) -> bool { !self.expensive || !needs_enable(&self.oid) }
}

/// ACPI path of a data block's query method: device + "WQ" + object_id. Refused
/// for an expensive block whose WCxx exists (or may exist: unreadable tables).
pub fn wmi_query_path(guid: &str) -> Result<(String, u32), String> {
    let n = wmi_node(guid)?;
    if !n.queryable() { return Err("the WMI data block is flagged expensive and the firmware may define its WC method; not queried".into()); }
    Ok((format!("{}.WQ{}", n.dev, n.oid), n.instances))
}

const ACPI_TABLES: &str = "/sys/firmware/acpi/tables";

/// Whether any loaded ACPI table may hold a WC<oid> method. The tables are read once; a DSDT or
/// SSDT that cannot be read counts as "it may".
fn needs_enable(oid: &str) -> bool {
    static NAMES: std::sync::OnceLock<Option<Vec<[u8; 2]>>> = std::sync::OnceLock::new();
    let Some(names) = NAMES.get_or_init(|| {
        let mut tables = vec![fs::read(DSDT).ok()?];
        for dir in [ACPI_TABLES.to_owned(), format!("{ACPI_TABLES}/dynamic")] {
            for e in fs::read_dir(&dir).into_iter().flatten().filter_map(Result::ok) {
                if e.file_name().to_string_lossy().starts_with("SSDT") { tables.push(fs::read(e.path()).ok()?); }
            }
        }
        Some(wc_names(&tables))
    }) else { return true };
    oid.as_bytes().try_into().map_or(true, |id: [u8; 2]| names.contains(&id))
}

/// The xx of every "WCxx" name segment in the tables' bytes.
fn wc_names(tables: &[Vec<u8>]) -> Vec<[u8; 2]> {
    let mut out: Vec<[u8; 2]> = Vec::new();
    for w in tables.iter().flat_map(|t| t.windows(4)) {
        let id = [w[2], w[3]];
        if &w[..2] == b"WC" && id.iter().all(|b| b.is_ascii_uppercase() || b.is_ascii_digit() || *b == b'_') && !out.contains(&id) {
            out.push(id);
        }
    }
    out
}

// CPU OC object IDs are only meaningful on the independently pinned BIOS.
pub(crate) fn has_wmi_object(path: &str) -> bool {
    let Some((dev, method)) = path.rsplit_once('.') else { return false };
    let Some(oid) = method.get(2..) else { return false };
    let names = fs::read_dir(WMI_DEVICES).into_iter().flatten().filter_map(Result::ok)
        .map(|entry| entry.file_name().to_string_lossy().to_ascii_uppercase());
    let guids: std::collections::BTreeSet<String> = names.filter_map(|n| wmi_guid(&n).map(str::to_owned)).collect();
    guids.iter().filter(|guid| wmi_node(guid).is_ok_and(|n| n.dev == dev && n.oid == oid
        && (if method.starts_with("WQ") { n.queryable() && n.instances>=3 } else { n.instances>0 }))).take(2).count()==1
}

/// The GUID in a WMI device name. The bus names a device "GUID", with a "-N" only on a repeated GUID, or, without
/// CONFIG_ACPI_WMI_LEGACY_DEVICE_NAMES (Linux 6.18 of the 16IRX8 archive), always "GUID-N".
fn wmi_guid(name: &str) -> Option<&str> {
    let (guid, rest) = (name.get(..36)?, &name[36..]);
    let numbered = rest.strip_prefix('-').is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()));
    (rest.is_empty() || numbered).then_some(guid)
}

/// The device names that carry this GUID (or GUID prefix). One without a number wins: it is the first of its GUID.
fn wmi_matches(names: Vec<String>, guid: &str) -> Vec<String> {
    let mut found: Vec<String> = names.into_iter()
        .filter(|n| wmi_guid(n).is_some_and(|g| g.to_ascii_uppercase().starts_with(guid))).collect();
    if found.iter().any(|n| n.len() == 36) { found.retain(|n| n.len() == 36); }
    found
}

pub fn wmi_node(guid: &str) -> Result<WmiNode, String> {
    let names = fs::read_dir(WMI_DEVICES).map_err(|e| format!("{WMI_DEVICES}: {e}"))?
        .filter_map(|e| e.ok()?.file_name().into_string().ok()).collect();
    let mut matches = wmi_matches(names, guid).into_iter().map(|n| Path::new(WMI_DEVICES).join(n));
    let dev = matches.next().ok_or("no such WMI interface (not a Lenovo Legion, or lenovo WMI not exposed)")?;
    if matches.next().is_some() {return Err("Ambiguous WMI block".into())}
    let oid = fs::read_to_string(dev.join("object_id")).map(|s| s.trim().to_string())
        .map_err(|_| "the WMI block has no object_id (not a method block)".to_string())?;
    if oid.len() != 2 || !oid.bytes().all(|b| b.is_ascii_alphanumeric()) {
        return Err(format!("unexpected WMI object_id '{oid}'"));
    }
    let instances = fs::read_to_string(dev.join("instance_count")).ok().and_then(|s| s.trim().parse().ok()).unwrap_or(1);
    let expensive = fs::read_to_string(dev.join("expensive")).is_ok_and(|s| s.trim() == "1");
    // Walk up from the WMI device to the PNP0C14 device that owns the ACPI node.
    let mut cur: Option<PathBuf> = fs::canonicalize(&dev).ok();
    while let Some(p) = cur {
        if let Ok(path) = fs::read_to_string(p.join("firmware_node/path")) {
            if let Some(dev) = short_acpi_path(&path) { return Ok(WmiNode { dev, oid, instances, expensive }); }
        }
        cur = p.parent().filter(|q| q.starts_with("/sys/devices")).map(Path::to_path_buf);
    }
    Err("cannot find the ACPI device behind the WMI block".into())
}

/// sysfs pads ACPI name segments to 4 chars ("\\_SB_.GZFD"); this returns the
/// short form ("\\_SB.GZFD") that acpi_call was verified with. None = not an
/// absolute ACPI path made of plain name characters.
pub fn short_acpi_path(path: &str) -> Option<String> {
    let path = path.trim();
    if !path.starts_with('\\') || !path.bytes().all(|b| b.is_ascii_alphanumeric() || b"\\._".contains(&b)) { return None; }
    let segs: Vec<String> = path.split('.')
        .map(|seg| { let t = seg.trim_end_matches('_'); if t.is_empty() || t == "\\" { seg.to_string() } else { t.to_string() } })
        .collect();
    Some(segs.join("."))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wmi_devices_are_found_under_both_naming_schemes() {
        let find = |names: &[&str], guid| wmi_matches(names.iter().map(|n| n.to_string()).collect(), guid);
        const OTHER: &str = "DC2A8805-3A8C-41BA-A6F7-092E0089CD3B";
        const BMOF: &str = "05901221-D566-11D1-B2F0-00A0C9062910";
        let (numbered, b1, b3) = (format!("{OTHER}-8"), format!("{BMOF}-1"), format!("{BMOF}-3"));
        // Linux 6.18 without the legacy names, as on the 16IRX8: every device has a number, a repeated GUID stays ambiguous.
        let new = [numbered.as_str(), &b1, &b3, "C3A03776-51AC-49AA-AD0F-F2F7D62C3F3C-2"];
        assert_eq!(find(&new, OTHER), [numbered.as_str()]);
        assert_eq!(find(&new, "C3A03776").len(), 1);
        assert_eq!(find(&new, BMOF).len(), 2);
        // Legacy names: only a repeated GUID has a number, and the first one is meant.
        assert_eq!(find(&[&b1, BMOF, OTHER], BMOF), [BMOF]);
        assert_eq!(find(&[&b1, BMOF, OTHER], OTHER), [OTHER]);
        for bad in [format!("{OTHER}-"), format!("{OTHER}-8x"), format!("{OTHER}8"), OTHER[..35].to_owned()] { assert!(find(&[&bad], OTHER).is_empty(), "{bad}"); }
    }

    #[test]
    fn wc_methods_found_in_table_bytes() {
        // 16AFR10H: ssdt10 names WCNS (not a WMI enable method), no table names WCA*.
        let t = vec![b"\x14\x0bWCNS\x00 junk WCa6 WC".to_vec(), b"..\x14\x08WCA9\x01..WCA9".to_vec()];
        assert_eq!(wc_names(&t), vec![*b"NS", *b"A9"]);
        assert!(wc_names(&[b"WQA6 WMAA".to_vec()]).is_empty());
    }

    #[test]
    fn acpi_paths() {
        assert_eq!(short_acpi_path("\\_SB_.GZFD\n").as_deref(), Some("\\_SB.GZFD"));
        assert_eq!(short_acpi_path("\\_SB_.PCI0.LPC0.EC0_.VPC0").as_deref(), Some("\\_SB.PCI0.LPC0.EC0.VPC0"));
        assert_eq!(short_acpi_path("_SB.GZFD"), None);
        assert_eq!(short_acpi_path("\\_SB.GZ FD"), None);
    }
}
