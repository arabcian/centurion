//! Address blocks and the configuration file.

use super::*;

/// An address or CIDR block, host bits cleared.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct Net { pub(super) addr: IpAddr, pub(super) prefix: u8 }

pub(super) fn unmap(ip: IpAddr) -> IpAddr {
    match ip { IpAddr::V6(v6) => v6.to_ipv4_mapped().map_or(ip, IpAddr::V4), v4 => v4 }
}

impl Net {
    pub fn parse(s: &str) -> Option<Net> {
        let (a, p) = match s.trim().split_once('/') { Some((a, p)) => (a, Some(p)), None => (s.trim(), None) };
        let mut addr = unmap(a.parse().ok()?);
        let max = if addr.is_ipv4() { 32 } else { 128 };
        let prefix: u8 = match p { Some(p) => p.parse().ok()?, None => max };
        if prefix == 0 || prefix > max { return None; }  // /0 would cut the machine off
        addr = match addr {
            IpAddr::V4(v) => IpAddr::V4(Ipv4Addr::from(u32::from(v) & (!0u32 << (32 - prefix)))),
            IpAddr::V6(v) => IpAddr::V6(Ipv6Addr::from(u128::from(v) & (!0u128 << (128 - prefix)))),
        };
        Some(Net { addr, prefix })
    }

    pub fn is_ipv4(&self) -> bool { self.addr.is_ipv4() }

    pub fn contains(&self, ip: IpAddr) -> bool {
        match (self.addr, unmap(ip)) {
            (IpAddr::V4(n), IpAddr::V4(i)) => (u32::from(i) ^ u32::from(n)) >> (32 - self.prefix) == 0,
            (IpAddr::V6(n), IpAddr::V6(i)) => (u128::from(i) ^ u128::from(n)) >> (128 - self.prefix) == 0,
            _ => false,
        }
    }
}

/// The blacklist as sorted, merged closed ranges, one list per family: for many lookups against many
/// entries (list() of a large blacklist). Same answers as `Config::blacklisted`.
pub(super) struct NetIndex { pub(super) v4: Vec<(u32, u32)>, pub(super) v6: Vec<(u128, u128)> }

impl NetIndex {
    pub(super) fn new(nets: &[Net]) -> NetIndex {
        fn merged<T: Ord + Copy>(mut ranges: Vec<(T, T)>) -> Vec<(T, T)> {
            ranges.sort_unstable();
            let mut out: Vec<(T, T)> = Vec::with_capacity(ranges.len());
            for (start, end) in ranges {
                match out.last_mut() {
                    Some(last) if start <= last.1 => last.1 = last.1.max(end),
                    _ => out.push((start, end)),
                }
            }
            out
        }
        let (mut v4, mut v6) = (Vec::new(), Vec::new());
        for n in nets {
            match n.addr {
                IpAddr::V4(a) => { let a = u32::from(a); v4.push((a, a | u32::MAX.checked_shr(n.prefix.into()).unwrap_or(0))); }
                IpAddr::V6(a) => { let a = u128::from(a); v6.push((a, a | u128::MAX.checked_shr(n.prefix.into()).unwrap_or(0))); }
            }
        }
        NetIndex { v4: merged(v4), v6: merged(v6) }
    }

    pub(super) fn contains(&self, ip: IpAddr) -> bool {
        fn find<T: Ord + Copy>(ranges: &[(T, T)], ip: T) -> bool {
            let j = ranges.partition_point(|r| r.0 <= ip);
            j > 0 && ranges[j - 1].1 >= ip
        }
        match unmap(ip) {
            IpAddr::V4(v) => find(&self.v4, u32::from(v)),
            IpAddr::V6(v) => find(&self.v6, u128::from(v)),
        }
    }

    /// Sorting the entries pays off only when many lookups share them; a few lookups scan the list.
    /// net_index_timing: with no entry matching, the index wins from about 30 lookups on.
    pub(super) fn worth_building(entries: usize, lookups: usize) -> bool { entries >= 64 && lookups >= 32 }
}

/// One blacklist entry as typed: an address, a CIDR block, or a range
/// "first - last" (split into the CIDR blocks that cover exactly it).
pub fn parse_nets(s: &str) -> Option<Vec<Net>> {
    let Some((a, b)) = s.split_once('-') else { return Net::parse(s).map(|n| vec![n]) };
    let (bits, lo, hi) = match (unmap(a.trim().parse().ok()?), unmap(b.trim().parse().ok()?)) {
        (IpAddr::V4(a), IpAddr::V4(b)) => (32u32, u128::from(u32::from(a)), u128::from(u32::from(b))),
        (IpAddr::V6(a), IpAddr::V6(b)) => (128, u128::from(a), u128::from(b)),
        _ => return None,
    };
    if lo > hi { return None; }
    let last_of = |cur: u128, host: u32| if host >= 128 { u128::MAX } else { cur | ((1u128 << host) - 1) };
    let (mut out, mut cur) = (Vec::new(), lo);
    loop {
        // The largest aligned block that starts here and does not pass the end.
        let mut host = if cur == 0 { bits } else { cur.trailing_zeros().min(bits) };
        while host > 0 && last_of(cur, host) > hi { host -= 1; }
        if host == bits { return None; }  // the whole address space
        let addr = if bits == 32 { IpAddr::V4(Ipv4Addr::from(cur as u32)) } else { IpAddr::V6(Ipv6Addr::from(cur)) };
        out.push(Net { addr, prefix: (bits - host) as u8 });
        if last_of(cur, host) >= hi { return Some(out); }
        cur = last_of(cur, host) + 1;
    }
}

/// Private, CGNAT, link-local, multicast, broadcast: not public addresses (blocklist and lookup checks; see guard_exempt).
pub fn is_lan(ip: IpAddr) -> bool {
    match unmap(ip) {
        IpAddr::V4(v) => {
            let o = v.octets();
            v.is_private() || v.is_link_local() || v.is_multicast() || v.is_broadcast() || (o[0] == 100 && o[1] & 0xc0 == 64)
        }
        IpAddr::V6(v) => { let s = v.segments()[0]; s & 0xfe00 == 0xfc00 || s & 0xffc0 == 0xfe80 || s & 0xff00 == 0xff00 }
    }
}

/// What "allow LAN" lets a guarded program reach: is_lan without 100.64.0.0/10, because carrier-grade NAT
/// puts other customers of the provider there (the same rule as the firewall's "lan").
pub(super) fn guard_exempt(ip: IpAddr) -> bool {
    is_lan(ip) && !matches!(unmap(ip), IpAddr::V4(v) if v.octets()[0] == 100 && v.octets()[1] & 0xc0 == 64)
}

impl std::fmt::Display for Net {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        if self.prefix == if self.addr.is_ipv4() { 32 } else { 128 } { write!(f, "{}", self.addr) }
        else { write!(f, "{}/{}", self.addr, self.prefix) }
    }
}

// ── config ─────────────────────────────────────────────────────────────────

#[derive(Clone, Debug)]
pub struct Config {
    /// Block Wine programs that are not on the whitelist.
    pub guard: bool,
    /// Private / link-local / multicast destinations are not "internet".
    pub allow_lan: bool,
    /// Log every new connection, outbound and inbound, to CONN_LOG.
    pub log_conns: bool,
    /// Count bytes per program per day (traffic.rs).
    pub traffic: bool,
    /// Exact path, directory prefix (trailing '/') or bare file name (case-insensitive).
    pub whitelist: Vec<String>,
    /// Native (non-Wine) programs kept off the internet: same entry forms as the whitelist, matched on the executable.
    pub apps: Vec<String>,
    pub blacklist: Vec<Net>,
    /// Blacklist entry (as printed) → group name; entries banned together are removed together.
    pub labels: HashMap<String, String>,
    /// Blacklist entry → the other groups that list it too ("" = also added by hand): it stays until all let go.
    pub shared: HashMap<String, Vec<String>>,
    /// Default policies and port rules.
    pub fw: Firewall,
}

impl Default for Config {
    fn default() -> Self { Config { guard: false, allow_lan: true, log_conns: false, traffic: false, whitelist: Vec::new(), apps: Vec::new(), blacklist: Vec::new(), labels: HashMap::new(), shared: HashMap::new(), fw: Firewall::default() } }
}

pub(super) fn basename(s: &str) -> &str { s.rsplit(['/', '\\']).next().unwrap_or(s) }

/// Exact path, directory prefix (trailing '/') or bare file name (case-insensitive).
fn list_matches(list: &[String], ident: &str) -> bool {
    let base = basename(ident).to_lowercase();
    list.iter().any(|w| {
        if w.ends_with('/') { ident.starts_with(w.as_str()) }
        else if w.contains('/') || w.contains('\\') { w == ident }
        else if w.is_ascii() { w.eq_ignore_ascii_case(&base) }
        else { w.to_lowercase() == base }
    })
}

pub(super) fn valid_entry(s: &str) -> bool { !s.is_empty() && s.len() <= 512 && !s.chars().any(char::is_control) }

impl Config {
    pub fn load() -> Result<Config, String> {
        if matches!(std::fs::symlink_metadata(CONF_FILE), Err(e) if e.kind() == io::ErrorKind::NotFound) {
            return Ok(Config::default());
        }
        let text = crate::read_root_file(CONF_FILE, CONF_MAX).ok_or_else(|| format!("{CONF_FILE} is not a root-owned regular file"))?;
        let v: Value = serde_json::from_str(&text).map_err(|e| format!("{CONF_FILE}: {e}"))?;
        Self::from_json(&v)
    }

    pub(super) fn from_json(v: &Value) -> Result<Config, String> {
        if !v.is_object() { return Err(format!("{CONF_FILE}: expected a configuration object")); }
        for key in ["guard", "allow_lan", "log_conns", "traffic"] {
            if v.get(key).is_some_and(|value| !value.is_boolean()) {
                return Err(format!("{CONF_FILE}: {key} must be a boolean"));
            }
        }
        let list = |key: &str, limit| -> Result<Vec<&str>, String> {
            let Some(value) = v.get(key) else { return Ok(Vec::new()) };
            let entries = value.as_array().ok_or_else(|| format!("{CONF_FILE}: {key} must be an array of strings"))?;
            if entries.len() > limit { return Err(format!("{CONF_FILE}: {key} exceeds {limit} entries")); }
            entries.iter().map(|item| item.as_str().ok_or_else(|| format!("{CONF_FILE}: {key} must be an array of strings"))).collect()
        };
        let programs = |key: &str| -> Result<Vec<String>, String> {
            list(key, MAX_WHITELIST)?.into_iter().enumerate().map(|(idx, entry)| {
                if valid_entry(entry) { Ok(entry.to_owned()) }
                else { Err(format!("{CONF_FILE}: invalid {key} entry {}", idx + 1)) }
            }).collect()
        };
        let blacklist: Vec<Net> = list("blacklist", MAX_BLACKLIST)?.into_iter().enumerate()
            .map(|(idx, entry)| Net::parse(entry).ok_or_else(|| format!("{CONF_FILE}: invalid blacklist entry {}", idx + 1)))
            .collect::<Result<_, _>>()?;
        // Labels are kept only for listed entries; without any labels there is nothing to look up.
        let labeled = |key: &str| v[key].as_object().is_some_and(|m| !m.is_empty());
        let have: HashSet<String> = if labeled("labels") || labeled("shared_labels") {
            blacklist.iter().map(Net::to_string).collect()
        } else { HashSet::new() };
        let labels = v["labels"].as_object().map(|m| m.iter().filter(|(k, _)| have.contains(*k))
            .filter_map(|(k, l)| Some((k.clone(), l.as_str()?.to_owned()))).collect()).unwrap_or_default();
        let shared = v["shared_labels"].as_object().map(|m| m.iter().filter(|(k, _)| have.contains(*k))
            .map(|(k, l)| (k.clone(), strings(l))).collect()).unwrap_or_default();
        Ok(Config {
            guard: v["guard"].as_bool().unwrap_or(false),
            allow_lan: v["allow_lan"].as_bool().unwrap_or(true),
            log_conns: v["log_conns"].as_bool().unwrap_or(false),
            traffic: v["traffic"].as_bool().unwrap_or(false),
            whitelist: programs("whitelist")?,
            apps: programs("block_apps")?,
            blacklist,
            labels,
            shared,
            fw: Firewall::from_json(&v["firewall"]).map_err(|e| format!("{CONF_FILE}: {e}"))?,
        })
    }

    pub fn to_json(&self) -> Value {
        json!({"guard": self.guard, "allow_lan": self.allow_lan, "log_conns": self.log_conns, "traffic": self.traffic, "whitelist": self.whitelist,
               "block_apps": self.apps, "blacklist": self.blacklist.iter().map(Net::to_string).collect::<Vec<_>>(), "labels": self.labels, "shared_labels": self.shared, "firewall": self.fw.to_json()})
    }

    pub(super) fn revision(&self) -> String {
        format!("{:016x}", crate::model::fnv(self.to_json().to_string().as_bytes()))
    }

    /// What the daemon enforces when the saved rules cannot be read: nothing new gets in, and the machine stays online.
    pub(super) fn safe_mode() -> Config {
        Config { fw: Firewall { enabled: true, inbound: Verdict::Block, ..Firewall::default() }, ..Config::default() }
    }

    pub fn save(&self) -> Result<(), String> {
        crate::secure_dir(CONF_DIR)?;
        crate::write_root_file(CONF_FILE, &serde_json::to_vec_pretty(&self.to_json()).map_err(|e| e.to_string())?)
    }

    /// An entry without a path separator matches the program's *file name*, so a program renamed to a listed
    /// name matches too; an entry with a path (or a trailing '/') is compared as a whole. Whitelist full paths
    /// for anything that must not be spoofable by renaming.
    pub fn whitelisted(&self, ident: &str) -> bool { list_matches(&self.whitelist, ident) }

    /// A native program on the block list (same entry forms as the whitelist, compared with its executable).
    pub fn app_blocked(&self, exe: &str) -> bool { list_matches(&self.apps, exe) }

    /// Outbound flows go through the daemon for a verdict: the Wine guard, or a non-empty app block list.
    pub fn guarding(&self) -> bool { self.guard || !self.apps.is_empty() }

    pub fn blacklisted(&self, ip: IpAddr) -> bool { self.blacklist.iter().any(|n| n.contains(ip)) }
}
