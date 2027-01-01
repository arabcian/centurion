//! The nftables table.

use super::*;

pub(super) fn sys_bin(name: &str) -> Option<PathBuf> {
    crate::trusted_bin(crate::TOOL_DIRS, name)
}

pub(super) fn nft_script(cfg: &Config) -> String { nft_ruleset(cfg, false) }

/// The whole table, replaced atomically (declare → delete → define is one transaction).
/// `log_blocked`: the firewall also reports what it stops to the daemon.
pub(super) fn nft_ruleset(cfg: &Config, log_blocked: bool) -> String {
    let set = |name: &str, ty: &str, v4: bool| {
        let el: Vec<String> = cfg.blacklist.iter().filter(|n| n.addr.is_ipv4() == v4).map(Net::to_string).collect();
        let elements = if el.is_empty() { String::new() } else { format!(" elements = {{ {} }}", el.join(", ")) };
        format!("\tset {name} {{ type {ty}; flags interval; auto-merge;{elements} }}\n")
    };
    let mut s = format!("table inet {TABLE}\ndelete table inet {TABLE}\ntable inet {TABLE} {{\n");
    s += &set("bl4", "ipv4_addr", true);
    s += &set("bl6", "ipv6_addr", false);
    s += &cfg.fw.chains(log_blocked.then_some(NFLOG_GROUP));
    // A missing daemon must never silently allow Wine traffic through the
    // application guard. Logging alone must not interrupt connectivity.
    let log_queue = format!("\t\tmeta l4proto {{ tcp, udp }} queue num {QUEUE_NUM} bypass\n");
    let guard_queue = format!("\t\tmeta l4proto {{ tcp, udp }} queue num {QUEUE_NUM}\n");
    // Loopback first, before the blacklist drops: an entry or range that covers 127.0.0.0/8 or ::1
    // (e.g. "0.0.0.0 - 255.255.255.254") must not cut the machine off from its own local services.
    s += "\tchain in {\n\t\ttype filter hook input priority 0; policy accept;\n\t\tiifname \"lo\" accept\n\t\tip saddr @bl4 drop\n\t\tip6 saddr @bl6 drop\n";
    if cfg.traffic { s += "\t\tct state invalid counter\n"; }
    s += &cfg.fw.hook(true);  // before the queue: the daemon's accept would end this chain
    if cfg.log_conns {
        s += "\t\tct state != new accept\n\t\tmeta pkttype { broadcast, multicast } accept\n";
        s += &log_queue;
    }
    s += "\t}\n\tchain out {\n\t\ttype filter hook output priority 0; policy accept;\n\t\toifname \"lo\" accept\n\t\tip daddr @bl4 drop\n\t\tip6 daddr @bl6 drop\n";
    if cfg.traffic { s += "\t\tct state invalid counter\n"; }
    s += &cfg.fw.hook(false);
    if cfg.guarding() || cfg.log_conns {
        s += "\t\tct state != new accept\n";
        // With the connection log on, LAN flows must reach the daemon too; it applies the exemption itself.
        if cfg.allow_lan && !cfg.log_conns {
            s += "\t\tip daddr { 10.0.0.0/8, 169.254.0.0/16, 172.16.0.0/12, 192.168.0.0/16, 224.0.0.0/4, 255.255.255.255 } accept\n";
            s += "\t\tip6 daddr { fc00::/7, fe80::/10, ff00::/8 } accept\n";
        }
        s += if cfg.guarding() { &guard_queue } else { &log_queue };
    }
    s += "\t}\n}\n";
    s
}

pub(super) fn nft_run(script: &str) -> Result<(), String> { nft_feed(&["-f", "-"], script) }

pub(super) fn nft_input(script: &str) -> io::Result<std::fs::File> {
    // nft can emit diagnostics before reading all of stdin. A pipe here would
    // deadlock if its stderr pipe fills while the parent is writing the rules.
    let fd = unsafe { libc::memfd_create(c"centurion-nft".as_ptr(), libc::MFD_CLOEXEC) };
    if fd < 0 { return Err(io::Error::last_os_error()); }
    let mut input = unsafe { std::fs::File::from_raw_fd(fd) };
    input.write_all(script.as_bytes())?;
    input.rewind()?;
    Ok(input)
}

pub(super) fn nft_feed(args: &[&str], script: &str) -> Result<(), String> {
    let nft = sys_bin("nft").ok_or("nft not found (emerge net-firewall/nftables)")?;
    let input = nft_input(script).map_err(|e| format!("nft input: {e}"))?;
    let out = std::process::Command::new(nft).args(args).env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin")
        .current_dir("/").stdin(input).stdout(std::process::Stdio::null())
        .stderr(std::process::Stdio::piped()).output().map_err(|e| format!("nft: {e}"))?;
    if out.status.success() { Ok(()) } else { Err(format!("nft: {}", String::from_utf8_lossy(&out.stderr).trim())) }
}

/// Loads the table. A kernel without nflog support still gets the rules, only without the blocked-packet log.
pub(super) fn nft_load(cfg: &Config, log_blocked: bool) -> Result<(), String> {
    match nft_run(&nft_ruleset(cfg, log_blocked)) {
        Err(e) if log_blocked => {
            eprintln!("centurion-netguard: blocked packets are not logged: {e}");
            nft_run(&nft_script(cfg))
        }
        r => r,
    }
}

/// Output of a read-only nft command.
pub(super) fn nft_read(args: &[&str]) -> Result<String, String> {
    let nft = sys_bin("nft").ok_or("nft not found (emerge net-firewall/nftables)")?;
    let out = std::process::Command::new(nft).args(args).env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin")
        .current_dir("/").stdin(std::process::Stdio::null()).output().map_err(|e| format!("nft: {e}"))?;
    if out.status.success() { Ok(String::from_utf8_lossy(&out.stdout).into_owned()) } else { Err(format!("nft: {}", String::from_utf8_lossy(&out.stderr).trim())) }
}

pub(super) fn nft_remove() { let _ = nft_run(&format!("table inet {TABLE}\ndelete table inet {TABLE}\n")); }
