//! What netguard-helper is asked to do.

use super::*;

fn state_name(s: &Sock) -> &'static str {
    if s.proto == UDP { return if s.dport != 0 { "CONNECTED" } else { "UNCONN" }; }
    match s.state { 1 => "ESTAB", 2 => "SYN-SENT", 3 => "SYN-RECV", 4 => "FIN-WAIT-1", 5 => "FIN-WAIT-2", 6 => "TIME-WAIT",
                    7 => "CLOSE", 8 => "CLOSE-WAIT", 9 => "LAST-ACK", 10 => "LISTEN", 11 => "CLOSING", _ => "?" }
}

pub(super) fn dump_all(d: &Diag) -> Result<Vec<Sock>, String> {
    let mut out = Vec::new();
    let mut err = None;
    for (fam, proto) in [(AF_INET, TCP), (AF_INET6, TCP), (AF_INET, UDP), (AF_INET6, UDP)] {
        match d.dump(fam, proto, !0, 0) { Ok(v) => out.extend(v), Err(e) => err = Some(e) }
    }
    match err { Some(e) if out.is_empty() => Err(format!("sock_diag: {e} (kernel: INET_DIAG, INET_TCP_DIAG, INET_UDP_DIAG)")), _ => Ok(out) }
}

// Only for the presentation snapshot. The daemon's existing ownership and verdict
// algorithms remain unchanged. Read process identity on both sides of the fd scan.
fn proc_start_ticks(pid: i32) -> Option<u64> {
    parse_proc_start_ticks(&std::fs::read_to_string(format!("/proc/{pid}/stat")).ok()?, pid)
}
pub(super) fn parse_proc_start_ticks(stat: &str, pid: i32) -> Option<u64> {
    let (prefix, tail) = stat.rsplit_once(')')?;
    if prefix.split_once(" (")?.0.parse::<i32>().ok()? != pid { return None; }
    tail.split_whitespace().nth(19)?.parse().ok()
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct ProcIdentity { ticks: u64, exe: String }
fn proc_identity(pid: i32) -> Option<ProcIdentity> {
    let ticks = proc_start_ticks(pid)?;
    let exe = std::fs::read_link(format!("/proc/{pid}/exe")).ok()?.into_os_string().into_string().ok()?;
    if exe.is_empty() || proc_start_ticks(pid)? != ticks { return None; }
    Some(ProcIdentity { ticks, exe })
}
struct SnapshotOwner { name: String, exe: String, wine: bool, identity: ProcIdentity, inodes: HashSet<u32> }
pub(super) fn socket_cookie(s: &Sock) -> Option<String> {
    let bytes = &s.id[40..48];
    if bytes.iter().all(|&b| b == 255) { return None; }
    Some(bytes.iter().map(|b| format!("{b:02x}")).collect::<Vec<_>>().join(""))
}

/// Every TCP/UDP socket with its owner. Unprivileged: owners of the caller's own processes only.
pub fn list() -> Value {
    let cfg = Config::load().unwrap_or_default();
    let socks = match Diag::open().map_err(|e| format!("sock_diag: {e}")).and_then(|d| dump_all(&d)) {
        Ok(s) => s,
        Err(e) => return json!({"ok": false, "error": e}),
    };
    let want: HashSet<u32> = socks.iter().map(|s| s.inode).filter(|&i| i != 0).collect();
    let remote = socks.iter().filter(|s| s.dport != 0).count();
    let index = NetIndex::worth_building(cfg.blacklist.len(), remote).then(|| NetIndex::new(&cfg.blacklist));
    let blacklisted = |ip| index.as_ref().map_or_else(|| cfg.blacklisted(ip), |i| i.contains(ip));
    let owners = owners_of(&want);
    let boot = crate::bootguard::boot_id();
    let netns = std::fs::read_link("/proc/self/ns/net").ok().and_then(|p| p.into_os_string().into_string().ok());
    // Recheck ownership and identity after the initial owner lookup; a PID alone is not evidence.
    let mut procs: HashMap<i32, Option<SnapshotOwner>> = HashMap::new();
    let conns: Vec<Value> = socks.iter().map(|s| {
        let pid = owners.get(&s.inode).copied().unwrap_or(0);
        let owner = if pid == 0 { None } else {
            procs.entry(pid).or_insert_with(|| {
                let before = proc_identity(pid)?;
                let inodes: HashSet<u32> = socket_inodes(pid).filter(|i| want.contains(i)).collect();
                let exe = exe_of(pid)?;
                let (name, display, wine) = if is_wine_loader(&exe) {
                    let id = wine_ident(pid, &exe); (basename(&id).to_owned(), id, true)
                } else { (comm(pid), exe, false) };
                if proc_identity(pid)? != before { return None; }
                Some(SnapshotOwner { name, exe: display, wine, identity: before, inodes })
            }).as_ref().filter(|owner| owner.inodes.contains(&s.inode))
        };
        // Preserve the reported PID as a candidate if the owner disappears, but
        // do not attach another process's program name or verified identity.
        let (name, exe, wine) = owner.map(|o| (o.name.as_str(),o.exe.as_str(),o.wine)).unwrap_or(("","",false));
        let mut c = json!({"proto": if s.proto == TCP { "tcp" } else { "udp" }, "state": state_name(s),
               "local": s.src.to_string(), "lport": s.sport,
               "remote": if s.dport == 0 { String::new() } else { s.dst.to_string() }, "rport": s.dport,
               "uid": s.uid, "pid": pid, "name": name, "exe": exe, "wine": wine,
               "bl": s.dport != 0 && blacklisted(s.dst),
               "boot_id": boot, "netns": netns, "family": s.family,
               "socket_cookie": socket_cookie(s), "socket_inode": s.inode});
        if let Some(owner) = owner {
            c["process_start_ticks"] = json!(owner.identity.ticks.to_string());
            c["process_exe"] = json!(owner.identity.exe);
        }
        if s.dport == 0 && (s.proto == UDP || s.state == TCP_LISTEN) {
            let (state, conditional) = cfg.fw.listen_state(s.proto == TCP, s.sport);
            c["fw"] = json!(state);
            c["fw_conditional"] = json!(conditional);
            c["fw_default"] = json!(cfg.fw.relies_on_default(s.proto == TCP, s.sport));
        }
        c
    }).collect();
    list_response(unsafe { libc::geteuid() } == 0, conns)
}

/// Moves the rows into the reply: json!{"conns": conns} would serialize a second copy of every row.
pub(super) fn list_response(root: bool, conns: Vec<Value>) -> Value {
    let mut out = json!({"ok": true, "root": root});
    out["conns"] = Value::Array(conns);
    out
}

/// Kernel options from KCONFIG the running kernel lacks; None when its config is not readable.
fn kconfig_missing(cfg: &Config) -> Option<Vec<&'static str>> {
    let mut u: libc::utsname = unsafe { std::mem::zeroed() };
    unsafe { libc::uname(&mut u); }
    let rel = unsafe { std::ffi::CStr::from_ptr(u.release.as_ptr()) }.to_string_lossy().into_owned();
    let text = sys_bin("gzip").filter(|_| Path::new("/proc/config.gz").exists())
        .and_then(|gz| std::process::Command::new(gz).args(["-dc", "/proc/config.gz"]).env_clear().output().ok())
        .filter(|o| o.status.success()).map(|o| String::from_utf8_lossy(&o.stdout).into_owned())
        .or_else(|| std::fs::read_to_string(format!("/boot/config-{rel}")).ok())?;
    Some(missing_kernel_options(cfg, &text, Path::new("/sys/module/nfnetlink_log").is_dir()))
}

pub(super) fn missing_kernel_options(cfg: &Config, text: &str, nflog_loaded: bool) -> Vec<&'static str> {
    let set: HashSet<&str> = text.lines().filter_map(|line| {
        let (key, value) = line.strip_prefix("CONFIG_")?.split_once('=')?;
        matches!(value, "y" | "m").then_some(key)
    }).collect();
    let reject = if cfg.fw.uses_reject() { KCONFIG_REJECT } else { &[] };
    let log = if wants_nflog(cfg) { KCONFIG_FW_LOG } else { &[] };
    KCONFIG.iter().chain(reject).chain(log).copied().filter(|&key| {
        !set.contains(key) && !(key == "NETFILTER_NETLINK_LOG" && nflog_loaded)
    }).collect()
}

pub fn status(full: bool) -> Value {
    let (cfg, err) = match Config::load() { Ok(c) => (c, None), Err(e) => (Config::default(), Some(e)) };
    let mut v = cfg.to_json();
    v["firewall"]["shadowed"] = json!(cfg.fw.shadowed());
    let pid = daemon_pid();
    v["ok"] = json!(true);
    v["running"] = json!(pid.is_some());
    v["pid"] = json!(pid);
    if pid.is_some() {
        let a = applied();
        v["reload_state"] = json!(match reload_state(&cfg.revision(), &a) {
            ReloadState::Applied => "applied",
            ReloadState::Failed => "error",
            ReloadState::Pending => "pending",
        });
        v["applied"] = a;
    }
    if let Some(e) = err { v["config_error"] = json!(e); }
    if full {
        v["nft"] = json!(sys_bin("nft").is_some());
        if let Some(m) = kconfig_missing(&cfg) { v["missing"] = json!(m); }
    }
    v
}

fn reload_daemon() {
    if let Some(p) = daemon_pid() { unsafe { libc::kill(p, libc::SIGHUP); } }
}

pub(super) fn strings(v: &Value) -> Vec<String> {
    v.as_array().map(|a| a.iter().filter_map(|x| x.as_str().map(|s| s.trim().to_owned())).collect()).unwrap_or_default()
}

/// Aborts every live socket whose peer matches. Returns (destroyed, last error).
fn kill_where(pred: impl Fn(&Sock) -> bool) -> (usize, Option<String>) {
    let Ok(d) = Diag::open() else { return (0, Some("sock_diag unavailable".into())) };
    let (mut n, mut err) = (0, None);
    for s in dump_all(&d).unwrap_or_default().iter().filter(|s| s.dport != 0 && pred(s)) {
        match d.destroy(s) {
            Ok(()) => n += 1,
            Err(e) if e.raw_os_error() == Some(libc::EOPNOTSUPP) => err = Some("kernel lacks CONFIG_INET_DIAG_DESTROY".to_owned()),
            Err(e) => err = Some(e.to_string()),
        }
    }
    (n, err)
}

/// Forgets the tracked flows a new blocking rule now decides, so their next packet meets the rule
/// instead of passing as "established". This is what ends a UDP flow, which has no socket state to abort.
fn forget_blocked_flows(fw: &Firewall, fresh: &[String]) {
    let Ok(fd) = nl_open(NETLINK_NETFILTER) else { return };
    let local = local_addrs();
    if nl_send(&fd, &nl_msg(CT_GET, NLM_F_REQUEST | NLM_F_DUMP, &[0, 0, 0, 0])).is_err() { return; }
    let (mut buf, mut doomed, mut done) = (vec![0u8; 65536], Vec::new(), false);
    while !done {
        let Ok(n) = nl_recv(&fd, &mut buf, 0) else { break };
        nl_each(&buf[..n], |ty, p| {
            if ty == NLMSG_DONE || ty == NLMSG_ERROR { done = true; }
            let Some(ev) = traffic::parse_ct(ty, p) else { return };
            let hit = match (local.contains(&ev.src), local.contains(&ev.dst)) {
                (true, false) => fw.newly_blocks(fresh, false, ev.proto, ev.dport, ev.dst),
                (false, true) => fw.newly_blocks(fresh, true, ev.proto, ev.dport, ev.src),
                _ => false,
            };
            if hit { doomed.push(ev); }
        });
    }
    for ev in doomed { let _ = nl_send(&fd, &nl_msg(traffic::CT_DELETE, NLM_F_REQUEST, &traffic::delete_request(&ev))); }
}

/// Aborts the live connections a new blocking rule now decides: conntrack would keep them alive otherwise.
/// A TCP socket on a port this machine listens on is inbound; inbound UDP has no such marker and is left
/// to forget_blocked_flows.
fn kill_blocked(fw: &Firewall, fresh: &[String]) -> usize {
    forget_blocked_flows(fw, fresh);
    let Ok(d) = Diag::open() else { return 0 };
    let listen: HashSet<u16> = dump_all(&d).unwrap_or_default().iter().filter(|s| s.proto == TCP && s.state == TCP_LISTEN).map(|s| s.sport).collect();
    kill_where(|s| {
        if s.state == 6 || s.dst.is_loopback() || s.src.is_loopback() { return false; }
        let inbound = s.proto == TCP && listen.contains(&s.sport);
        fw.newly_blocks(fresh, inbound, s.proto, if inbound { s.sport } else { s.dport }, s.dst)
    }).0
}

/// What the kernel really holds: this table (terse), hit counters per rule, and every other filter chain
/// on the same hooks. A drop there wins over an allow here. Root only: nft cannot list for other users.
fn fw_inspect(cfg: &Config) -> Value {
    // The text form: `nft -j` exists only when nftables was built with JSON support.
    let text = match nft_read(&["-t", "list", "ruleset"]) { Ok(t) => t, Err(e) => return json!({"ok": false, "error": e}) };
    let (present, hits, others) = parse_ruleset(&text);
    // iptables-legacy rules are invisible to nft; this file lists the tables it has loaded.
    let legacy: Vec<String> = ["/proc/net/ip_tables_names", "/proc/net/ip6_tables_names"].iter()
        .filter_map(|f| std::fs::read_to_string(f).ok()).flat_map(|t| t.lines().map(str::to_owned).collect::<Vec<_>>()).collect();
    let rules = nft_read(&["-t", "list", "table", "inet", TABLE]).unwrap_or_default();
    json!({"ok": true, "present": present, "active": cfg.fw.active(), "hits": hits, "others": others, "legacy": legacy, "rules": rules})
}

/// From `nft list ruleset`: is our table there, its counters by rule comment, and the other tables' input / output chains.
pub(super) fn parse_ruleset(text: &str) -> (bool, serde_json::Map<String, Value>, Vec<Value>) {
    let (mut present, mut hits, mut others) = (false, serde_json::Map::new(), Vec::new());
    let (mut family, mut table, mut chain) = ("", "", "");
    for line in text.lines().map(str::trim) {
        let w: Vec<&str> = line.split_whitespace().collect();
        match w.as_slice() {
            ["table", f, t, "{"] => { (family, table) = (f, t); present |= *f == "inet" && *t == TABLE; continue; }
            ["chain", c, "{"] => { chain = c; continue; }
            ["type", _, "hook", hook, "priority", rest @ ..] if table != TABLE && (*hook == "input" || *hook == "output") => {
                let priority = rest.first().map_or("", |p| p.trim_end_matches(';'));
                let policy = rest.iter().position(|x| *x == "policy").and_then(|i| rest.get(i + 1)).map_or("accept", |p| p.trim_end_matches(';'));
                others.push(json!({"family": family, "table": table, "chain": chain, "hook": hook, "priority": priority, "policy": policy}));
                continue;
            }
            _ => {}
        }
        if table != TABLE { continue; }
        let Some(tag) = line.rsplit_once("comment \"").and_then(|(_, t)| t.strip_suffix('"')) else { continue };
        let Some(i) = w.iter().position(|x| *x == "counter") else { continue };
        let (Some(n), Some(bytes)) = (w.get(i + 2).and_then(|v| v.parse::<u64>().ok()), w.get(i + 4).and_then(|v| v.parse::<u64>().ok())) else { continue };
        let key = if tag == "default" { format!("default_{chain}") } else { tag.to_owned() };
        let slot = hits.entry(key).or_insert_with(|| json!({"packets": 0, "bytes": 0}));
        slot["packets"] = json!(slot["packets"].as_u64().unwrap_or(0) + n);
        slot["bytes"] = json!(slot["bytes"].as_u64().unwrap_or(0) + bytes);
    }
    (present, hits, others)
}

/// Group `label` lets go of its blacklist entries (a removed list, or a subscription update with `replace`):
/// an entry another group or the user also added stays. Done before the new entries of an update are added,
/// so an entry the new list writes differently (a range, "1.2.3.5/24") is not removed again after it was re-added.
pub(super) fn drop_group(cfg: &mut Config, label: &str) {
    for others in cfg.shared.values_mut() { others.retain(|l| l != label); }
    let old: Vec<String> = cfg.labels.iter().filter(|(_, l)| l.as_str() == label).map(|(n, _)| n.clone()).collect();
    let mut gone = HashSet::new();
    for n in old {
        cfg.labels.remove(&n);
        match cfg.shared.get_mut(&n).filter(|o| !o.is_empty()).map(|o| o.remove(0)) {
            Some(next) if !next.is_empty() => { cfg.labels.insert(n, next); }
            Some(_) => {}  // the user added it too: it stays, without a group
            None => { gone.insert(n); }
        }
    }
    cfg.blacklist.retain(|n| !gone.contains(&n.to_string()));
    cfg.shared.retain(|_, o| !o.is_empty());
}

/// An entry of a published list that must not be applied: it reaches this machine's own or local addresses.
/// Bogon lists such as FireHOL level 1 name these ranges because they should not come from the internet.
pub(super) fn covers_local(n: &Net) -> bool {
    let unspecified = matches!(n.addr, IpAddr::V4(v) if v.octets()[0] == 0) || n.addr.is_unspecified();
    unspecified || n.addr.is_loopback() || is_lan(n.addr)
        || ["127.0.0.1", "10.0.0.1", "100.64.0.1", "169.254.0.1", "172.16.0.1", "192.168.0.1", "224.0.0.1", "::1", "fc00::1", "fe80::1", "ff02::1"]
            .iter().filter_map(|a| a.parse().ok()).any(|ip| n.contains(ip))
}

pub(super) fn expected_firewall_matches(req: &Value, fw: &Firewall) -> bool {
    req.get("expected_firewall").map_or(true, |expected| expected == &fw.to_json())
}

/// One request of netguard-helper. `list` and `status` work for any user; the rest is root-only.
pub fn handle(req: &Value) -> Value {
    let op = req["op"].as_str().unwrap_or("");
    match op {
        "list" => return list(),
        "status" => return status(true),
        "whois" => return lookup(req["query"].as_str().or(req["ip"].as_str()).unwrap_or(""), req["asn"] == true),
        "wifi" => return crate::wifi::status(req),
        "wifi_hw" => return crate::wifi::hardware(req),
        "wifi_scan" => return crate::wifi::scan(req),
        "wifi_rescan" => return crate::wifi::rescan(req),
        _ => {}
    }
    if unsafe { libc::geteuid() } != 0 { return json!({"ok": false, "needs_root": true, "error": "this operation needs root (pkexec)"}); }
    // Read, change, write: two requests at once must not overwrite each other.
    let lock = match crate::helper_lock("netguard-helper") { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    let mut cfg = match Config::load() { Ok(c) => c, Err(e) => return json!({"ok": false, "error": e}) };
    let mut killed = 0;
    let mut fresh_blocks = Vec::new();
    let mut skipped = 0;
    match op {
        "set" => {
            if let Some(b) = req["guard"].as_bool() { cfg.guard = b; }
            if let Some(b) = req["allow_lan"].as_bool() { cfg.allow_lan = b; }
            if let Some(b) = req["log_conns"].as_bool() { cfg.log_conns = b; }
            if let Some(b) = req["traffic"].as_bool() { cfg.traffic = b; }
        }
        "blacklist" => {
            let label = req["label"].as_str().map(|l| l.chars().filter(|c| !c.is_control()).take(64).collect::<String>().trim().to_owned())
                .filter(|l| !l.is_empty());
            // Clear first: "replace the list" must keep what this same request adds.
            if req["remove_all"] == true { cfg.blacklist.clear(); }
            if req["replace"] == true { if let Some(l) = &label { drop_group(&mut cfg, l); } }
            for l in strings(&req["drop_groups"]) { drop_group(&mut cfg, &l); }
            let mut have: HashSet<String> = cfg.blacklist.iter().map(Net::to_string).collect();
            let mut added = Vec::new();
            for s in strings(&req["add"]) {
                let Some(nets) = parse_nets(&s) else { return json!({"ok": false, "error": format!("not an IP address, CIDR block or range: {s}")}) };
                for n in nets {
                    if req["public_only"] == true && covers_local(&n) { skipped += 1; continue; }
                    if n.contains(IpAddr::V4(Ipv4Addr::LOCALHOST)) || n.contains(IpAddr::V6(Ipv6Addr::LOCALHOST)) {
                        return json!({"ok": false, "error": format!("{s} covers the loopback address; local programs would stop working")});
                    }
                    let key = n.to_string();
                    let new = have.insert(key.clone());
                    if new { cfg.blacklist.push(n); added.push(n); }
                    let adding = label.clone().unwrap_or_default();
                    match cfg.labels.get(&key) {
                        None if new && !adding.is_empty() => { cfg.labels.insert(key, adding); }
                        Some(first) if *first != adding => {
                            let others = cfg.shared.entry(key).or_default();
                            if !others.contains(&adding) { others.push(adding); }
                        }
                        _ => {}  // already in this group, or already added by hand
                    }
                }
            }
            let del: HashSet<String> = strings(&req["remove"]).iter().filter_map(|s| Net::parse(s)).map(|n| n.to_string()).collect();
            cfg.blacklist.retain(|n| !del.contains(&n.to_string()));
            let have: HashSet<String> = cfg.blacklist.iter().map(Net::to_string).collect();
            cfg.labels.retain(|k, _| have.contains(k));
            cfg.shared.retain(|k, _| have.contains(k));
            if cfg.blacklist.len() > MAX_BLACKLIST { return json!({"ok": false, "error": "blacklist is full"}); }
            if !added.is_empty() { killed = kill_where(|s| added.iter().any(|n| n.contains(s.dst))).0; }
        }
        "whitelist" => {
            for s in strings(&req["add"]) {
                if !valid_entry(&s) { return json!({"ok": false, "error": "invalid whitelist entry"}); }
                if !cfg.whitelist.contains(&s) { cfg.whitelist.push(s); }
            }
            let del = strings(&req["remove"]);
            cfg.whitelist.retain(|w| !del.contains(w));
            if cfg.whitelist.len() > MAX_WHITELIST { return json!({"ok": false, "error": "whitelist is full"}); }
        }
        "block_apps" => {
            for s in strings(&req["add"]) {
                if !valid_entry(&s) { return json!({"ok": false, "error": "invalid program entry"}); }
                if !cfg.apps.contains(&s) { cfg.apps.push(s); }
            }
            let del = strings(&req["remove"]);
            cfg.apps.retain(|w| !del.contains(w));
            if cfg.apps.len() > MAX_WHITELIST { return json!({"ok": false, "error": "program block list is full"}); }
        }
        "firewall" => {
            // Compare under the existing helper lock, before apply, nft validation, save or reload.
            // Optional for compatibility with CLI and older clients.
            if !expected_firewall_matches(req, &cfg.fw) {
                return json!({"ok": false, "conflict": true, "error": "saved firewall changed; refresh and review before applying"});
            }
            let before = cfg.fw.blocking();
            if let Err(e) = cfg.fw.apply(req) { return json!({"ok": false, "error": e}); }
            // Ask the kernel before saving: a rule it refuses would keep the whole new rule set from loading.
            if sys_bin("nft").is_some() {
                let probe = Config { fw: cfg.fw.clone(), ..Config::default() };
                if let Err(e) = nft_feed(&["-c", "-f", "-"], &nft_script(&probe)) { return json!({"ok": false, "error": e}); }
            }
            fresh_blocks = cfg.fw.blocking().into_iter().filter(|s| !before.contains(s)).collect();
        }
        "fw_inspect" => return fw_inspect(&cfg),
        "kill" => {
            let (proto, lport, rport) = (if req["proto"] == "udp" { UDP } else { TCP }, req["lport"].as_u64().unwrap_or(0), req["rport"].as_u64().unwrap_or(0));
            let remote: Option<IpAddr> = req["remote"].as_str().and_then(|s| s.parse().ok());
            let (n, err) = kill_where(|s| s.proto == proto && u64::from(s.sport) == lport && u64::from(s.dport) == rport && Some(s.dst) == remote);
            return match (n, err) {
                (0, Some(e)) => json!({"ok": false, "error": e}),
                (0, None) => json!({"ok": false, "error": "connection no longer exists"}),
                _ => json!({"ok": true, "killed": n}),
            };
        }
        "clear_log" => {
            let _ = std::fs::remove_file(LOG_FILE);
            let _ = std::fs::remove_file(format!("{LOG_FILE}.1"));
            return json!({"ok": true});
        }
        "clear_conn_log" => {
            let _ = std::fs::remove_file(CONN_LOG);
            let _ = std::fs::remove_file(format!("{CONN_LOG}.1"));
            return json!({"ok": true});
        }
        "clear_traffic" => {
            if let Err(e) = std::fs::remove_file(traffic::FILE) {
                if e.kind() != std::io::ErrorKind::NotFound { return json!({"ok": false, "error": format!("{}: {e}", traffic::FILE)}); }
            }
            let _ = std::fs::remove_file(format!("{}.unreadable", traffic::FILE));  // see Ledger::load
            reload_daemon();  // it forgets the totals it holds
            return json!({"ok": true});
        }
        _ => return json!({"ok": false, "error": "unknown op"}),
    }
    if let Err(e) = cfg.save() { return json!({"ok": false, "error": e}); }
    let saved = std::fs::metadata(CONF_FILE).and_then(|m| m.modified()).ok();
    let revision = cfg.revision();
    reload_daemon();
    drop(lock);
    // Wait for the daemon, so the answer says what is really in force. A long blacklist takes seconds;
    // a newer change to the file means this request's state will never be reported.
    for _ in 0..500 {
        if daemon_pid().is_none() || reload_state(&revision, &applied()) != ReloadState::Pending { break; }
        if std::fs::metadata(CONF_FILE).and_then(|m| m.modified()).ok() != saved { break; }
        std::thread::sleep(Duration::from_millis(40));
    }
    // After the reload: a program that reconnects at once must already meet the new rule.
    let state = applied();
    if !fresh_blocks.is_empty() && reload_state(&revision, &state) == ReloadState::Applied { killed += kill_blocked(&cfg.fw, &fresh_blocks); }
    let mut v = status(false);
    v["killed"] = json!(killed);
    v["skipped"] = json!(skipped);
    v
}
