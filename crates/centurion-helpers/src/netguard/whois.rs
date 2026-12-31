//! The whois client.

use super::*;

/// A whois hostname we are willing to dial: a real DNS name whose first label is `whois`.
/// Stops a registry `refer:` from pointing this process at an arbitrary host on port 43.
fn whois_host_ok(host: &str) -> bool {
    if !(4..254).contains(&host.len()) || host.starts_with('.') || host.ends_with('.') || host.contains("..") {
        return false;
    }
    let mut labels = host.split('.');
    let Some(first) = labels.next() else { return false };
    if first != "whois" { return false; }
    let mut n = 1;
    for l in labels {
        n += 1;
        if l.is_empty() || l.len() > 63 || l.starts_with('-') || l.ends_with('-')
            || !l.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
        {
            return false;
        }
    }
    n >= 2
}

/// Resolved address of a whois server. Private, loopback, link-local and multicast
/// answers are refused so a poisoned referral cannot probe the LAN or localhost.
pub(super) fn public_whois_ip(ip: IpAddr) -> bool {
    let ip = unmap(ip);
    if ip.is_loopback() || ip.is_unspecified() || is_lan(ip) { return false; }
    match ip {
        IpAddr::V4(v) => {
            let o = v.octets();
            o[0] != 0 && o[0] < 224
                && !(o[0] == 192 && o[1] == 0 && o[2] == 2)
                && !(o[0] == 198 && o[1] == 51 && o[2] == 100)
                && !(o[0] == 203 && o[1] == 0 && o[2] == 113)
        }
        IpAddr::V6(v) => { let s = v.segments(); !(s[0] == 0x2001 && s[1] == 0x0db8) }
    }
}

/// One query to a whois server (TCP 43): bounded in time and size.
fn whois_query(server: &str, q: &str) -> Result<String, String> {
    use std::net::{TcpStream, ToSocketAddrs};
    if !whois_host_ok(server) { return Err(format!("{server}: refused whois server")); }
    let addr = (server, 43).to_socket_addrs().map_err(|e| format!("{server}: {e}"))?
        .find(|a| public_whois_ip(a.ip())).ok_or_else(|| format!("{server}: no public address"))?;
    let mut s = TcpStream::connect_timeout(&addr, Duration::from_millis(2500)).map_err(|e| format!("{server}: {e}"))?;
    let _ = s.set_read_timeout(Some(Duration::from_millis(2500)));
    let _ = s.set_write_timeout(Some(Duration::from_millis(2500)));
    s.write_all(format!("{q}\r\n").as_bytes()).map_err(|e| format!("{server}: {e}"))?;
    let (mut out, mut buf, end) = (Vec::new(), [0u8; 8192], Instant::now() + Duration::from_secs(4));
    while out.len() < 256 * 1024 && Instant::now() < end {
        match s.read(&mut buf) { Ok(0) | Err(_) => break, Ok(n) => out.extend_from_slice(&buf[..n]) }
    }
    if out.is_empty() { return Err(format!("{server}: no answer")); }
    Ok(String::from_utf8_lossy(&out).chars().filter(|c| !c.is_control() || *c == '\n' || *c == '\t').collect())
}

fn whois_fields(text: &str) -> Vec<(String, &str)> {
    text.lines().filter(|l| !l.starts_with('%') && !l.starts_with('#'))
        .filter_map(|l| l.split_once(':').map(|(k, v)| (k.trim().to_lowercase(), v.trim()))).filter(|(_, v)| !v.is_empty()).collect()
}

/// The server a reply points to (IANA `refer:`, ARIN `ReferralServer: whois://host`, a registry's `Registrar WHOIS Server:`).
pub(super) fn whois_referral(text: &str) -> Option<String> {
    let v = whois_fields(text).into_iter().find(|(k, _)| matches!(k.as_str(), "refer" | "referralserver" | "registrar whois server" | "whois server"))?.1.to_lowercase();
    let host = v.strip_prefix("whois://").unwrap_or(&v).trim_end_matches('/').trim_end_matches(":43");
    (!v.starts_with("rwhois") && whois_host_ok(host)).then(|| host.to_owned())
}

/// LACNIC writes blocks with the trailing zero octets left out: "200.3.12/22" is 200.3.12.0/22.
pub(super) fn full_cidr(v: &str) -> String {
    match v.split_once('/') {
        Some((a, p)) if !a.contains(':') && a.matches('.').count() < 3 => format!("{a}{}/{p}", ".0".repeat(3 - a.matches('.').count())),
        _ => v.to_owned(),
    }
}

/// The handful of fields worth a glance. ARIN lists the covering networks first, the other registries the closest one first.
pub(super) fn whois_summary(text: &str, last: bool) -> Vec<[String; 2]> {
    let f = whois_fields(text);
    let pick = |keys: &[&str]| keys.iter().find_map(|k| {
        let mut hits = f.iter().filter(|(key, _)| key == k).map(|(_, v)| *v);
        if last { hits.next_back() } else { hits.next() }
    });
    let mut out: Vec<[String; 2]> = Vec::new();
    for (label, keys) in [("Range", &["inetnum", "inet6num", "netrange"][..]), ("CIDR", &["cidr", "route", "route6"]),
                          ("Network", &["netname"]), ("Organisation", &["orgname", "org-name", "organization", "owner", "descr"]),
                          ("Country", &["country"]), ("AS", &["originas", "origin", "aut-num"]),
                          ("Abuse contact", &["orgabuseemail", "abuse-mailbox"]), ("Registered", &["regdate", "created"]),
                          ("Updated", &["updated", "last-modified"]), ("Status", &["nettype", "status"])] {
        if let Some(v) = pick(keys) { out.push([label.to_owned(), if label == "Range" { full_cidr(v) } else { v.to_owned() }]); }
    }
    // RIPE / APNIC: "% Abuse contact for '…' is 'abuse@example.net'"
    if !out.iter().any(|r| r[0] == "Abuse contact") {
        if let Some(a) = text.lines().find(|l| l.starts_with("% Abuse contact")).and_then(|l| l.rsplit('\'').nth(1)) {
            out.push(["Abuse contact".to_owned(), a.to_owned()]);
        }
    }
    out
}

#[derive(Debug, PartialEq)]
pub(super) enum WhoisQuery { Ip(IpAddr), Asn(u32), Domain(String) }

/// An address, a CIDR block (its network address is asked for), `AS123`, or a domain name in ASCII.
pub(super) fn whois_target(q: &str) -> Option<WhoisQuery> {
    let q = q.trim().trim_end_matches('.');
    if let Ok(ip) = q.parse::<IpAddr>() { return Some(WhoisQuery::Ip(unmap(ip))); }
    if q.contains('/') { return Net::parse(q).map(|n| WhoisQuery::Ip(n.addr)); }
    if let Some(n) = q.get(..2).filter(|p| p.eq_ignore_ascii_case("as")).and_then(|_| q[2..].parse().ok()) { return Some(WhoisQuery::Asn(n)); }
    let d = q.to_ascii_lowercase();
    let label_ok = |l: &str| !l.is_empty() && l.len() <= 63 && !l.starts_with('-') && !l.ends_with('-') && l.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_');
    (d.len() <= 253 && d.contains('.') && d.split('.').all(label_ok)).then_some(WhoisQuery::Domain(d))
}

/// The same question as each registry wants it asked.
pub(super) fn whois_question(server: &str, q: &WhoisQuery) -> String {
    match q {
        WhoisQuery::Ip(ip) if server == "whois.arin.net" => format!("n + {ip}"),
        WhoisQuery::Ip(ip) => ip.to_string(),
        WhoisQuery::Asn(n) if server == "whois.arin.net" => format!("a {n}"),
        WhoisQuery::Asn(n) => format!("AS{n}"),
        WhoisQuery::Domain(d) if server == "whois.verisign-grs.com" => format!("domain {d}"),
        WhoisQuery::Domain(d) if server == "whois.denic.de" => format!("-T dn,ace {d}"),
        WhoisQuery::Domain(d) => d.clone(),
    }
}

/// `keys` looked up in the records, last server first (the most specific one answers last).
fn first_of<'a>(records: &[Vec<(String, &'a str)>], keys: &[&str]) -> Option<&'a str> {
    keys.iter().find_map(|k| records.iter().rev().find_map(|f| f.iter().find(|(key, v)| key == k && !v.to_ascii_lowercase().contains("redacted")).map(|(_, v)| *v)))
}

/// Every distinct value of `keys`, from the first record that has any.
fn all_of(records: &[Vec<(String, &str)>], keys: &[&str], clean: fn(&str) -> String) -> String {
    for f in records.iter().rev() {
        let mut out: Vec<String> = Vec::new();
        for (_, v) in f.iter().filter(|(k, _)| keys.contains(&k.as_str())) {
            let c = clean(v);
            if !out.iter().any(|x| x.eq_ignore_ascii_case(&c)) { out.push(c); }
        }
        if !out.is_empty() { return out.join(", "); }
    }
    String::new()
}

pub(super) fn domain_summary(texts: &[&str]) -> Vec<[String; 2]> {
    let records: Vec<_> = texts.iter().map(|t| whois_fields(t)).collect();
    let mut out: Vec<[String; 2]> = Vec::new();
    for (label, keys) in [("Domain", &["domain name", "domain"][..]), ("Registrar", &["registrar", "sponsoring registrar"]),
                          ("Registered", &["creation date", "created", "registered on", "registered"]),
                          ("Updated", &["updated date", "last updated", "last-update", "changed", "modified"]),
                          ("Expires", &["registry expiry date", "registrar registration expiration date", "expiry date", "expires", "expires on", "paid-till"]),
                          ("DNSSEC", &["dnssec"]), ("Organisation", &["registrant organization", "org", "organisation"]),
                          ("Country", &["registrant country", "country"]), ("Abuse contact", &["registrar abuse contact email", "abuse-mailbox"])] {
        if let Some(v) = first_of(&records, keys) { out.push([label.to_owned(), v.to_owned()]); }
    }
    // "clientTransferProhibited https://icann.org/epp#…": the name is the information.
    let status = all_of(&records, &["domain status", "status"], |v| v.split_whitespace().next().unwrap_or("").to_owned());
    if !status.is_empty() { out.push(["Status".to_owned(), status]); }
    let ns = all_of(&records, &["name server", "nserver", "nameserver"], |v| v.split_whitespace().next().unwrap_or("").to_lowercase());
    if !ns.is_empty() { out.push(["Name servers".to_owned(), ns]); }
    out
}

fn asn_summary(text: &str) -> Vec<[String; 2]> {
    let records = [whois_fields(text)];
    let mut out: Vec<[String; 2]> = Vec::new();
    for (label, keys) in [("AS", &["aut-num", "asnumber"][..]), ("AS name", &["as-name", "asname"]), ("Organisation", &["orgname", "org-name", "organization", "owner", "descr"]),
                          ("Country", &["country"]), ("Registered", &["regdate", "created"]), ("Updated", &["updated", "last-modified"]),
                          ("Abuse contact", &["orgabuseemail", "abuse-mailbox"])] {
        if let Some(v) = first_of(&records, keys) { out.push([label.to_owned(), v.to_owned()]); }
    }
    out
}

/// Team Cymru's routing table answer, `AS | IP | BGP Prefix | CC | Registry | Allocated | AS Name`
/// (for an AS query: `AS | CC | Registry | Allocated | AS Name`), as summary rows.
pub(super) fn cymru_summary(text: &str) -> Vec<[String; 2]> {
    let mut out: Vec<[String; 2]> = Vec::new();
    let mut origins: Vec<String> = Vec::new();
    let mut add = |label: &str, v: &str| if !v.is_empty() && v != "NA" && !out.iter().any(|r: &[String; 2]| r[0] == label) { out.push([label.to_owned(), v.to_owned()]); };
    for line in text.lines() {
        let f: Vec<&str> = line.split('|').map(str::trim).collect();
        if f[0].parse::<u32>().is_err() { continue; }  // the header, or "NA": not announced
        let (prefix, reg, alloc, name) = match f.len() { 7 => (f[2], f[4], f[5], f[6]), 5 => ("", f[2], f[3], f[4]), _ => continue };
        if !origins.contains(&format!("AS{}", f[0])) { origins.push(format!("AS{}", f[0])); }
        add("BGP prefix", prefix);
        add("AS name", name);
        add("RIR", reg);
        add("Allocated", alloc);
    }
    if origins.is_empty() { add("Origin AS", "not announced"); } else { add("Origin AS", &origins.join(", ")); }
    out
}

/// Registry record of an address, CIDR block, AS number or domain: IANA names the registry, the registry
/// answers, a domain's registry may name its registrar (at most four servers). With `asn`, Team Cymru's
/// routing data is added. Runs as the calling user; nothing is sent for local addresses.
pub fn lookup(query: &str, asn: bool) -> Value {
    let Some(q) = whois_target(query) else { return json!({"ok": false, "error": "not an IP address, CIDR block, AS number (AS123) or domain name"}) };
    let kind = match q { WhoisQuery::Ip(_) => "ip", WhoisQuery::Asn(_) => "asn", WhoisQuery::Domain(_) => "domain" };
    if let WhoisQuery::Ip(ip) = q {
        if ip.is_loopback() || ip.is_unspecified() || is_lan(ip) {
            return json!({"ok": true, "kind": kind, "ip": ip.to_string(), "server": "", "raw": "", "hops": [],
                          "summary": [["Network", "private / local address — not registered anywhere"]]});
        }
    }
    let (mut next, mut hops, mut warning): (String, Vec<(String, String)>, Option<String>) = ("whois.iana.org".to_owned(), Vec::new(), None);
    for _ in 0..4 {
        match whois_query(&next, &whois_question(&next, &q)) {
            Ok(t) => hops.push((std::mem::take(&mut next), t)),
            Err(e) if hops.is_empty() => return json!({"ok": false, "error": e}),
            Err(e) => { warning = Some(e); break; }
        }
        let (server, text) = &hops[hops.len() - 1];
        match whois_referral(text) { Some(n) if !hops.iter().any(|(s, _)| *s == n) && n != *server => next = n, _ => break }
    }
    let (server, raw) = hops.last().map_or(("", ""), |(s, t)| (s.as_str(), t.as_str()));
    // IANA's own record describes the TLD or the block, not what was asked: used only if nothing else answered.
    let answers: Vec<&str> = hops.iter().filter(|(s, _)| hops.len() == 1 || s != "whois.iana.org").map(|(_, t)| t.as_str()).collect();
    let mut summary = match &q {
        WhoisQuery::Ip(_) => whois_summary(raw, server.ends_with("arin.net")),
        WhoisQuery::Asn(_) => asn_summary(raw),
        WhoisQuery::Domain(_) => domain_summary(&answers),
    };
    let mut asn_error = None;
    let routed = match &q { WhoisQuery::Ip(ip) => Some(ip.to_string()), WhoisQuery::Asn(n) => Some(format!("AS{n}")), WhoisQuery::Domain(_) => None };
    if let Some(target) = routed.filter(|_| asn) {
        match whois_query("whois.cymru.com", &format!(" -v {target}")) {
            Ok(t) => {
                let have: Vec<String> = summary.iter().map(|r| r[0].clone()).collect();
                summary.extend(cymru_summary(&t).into_iter().filter(|r| !have.contains(&r[0])));
                hops.push(("whois.cymru.com".to_owned(), t));
            }
            Err(e) => asn_error = Some(e),
        }
    }
    let server = server_of(&hops);
    let raw = hops.iter().rfind(|(s, _)| s != "whois.cymru.com").map_or("", |(_, t)| t.as_str());
    let mut v = json!({"ok": true, "kind": kind, "query": query.trim(), "server": server, "summary": summary, "raw": raw,
                       "hops": hops.iter().map(|(s, t)| json!({"server": s, "text": t})).collect::<Vec<_>>()});
    if let WhoisQuery::Ip(ip) = q { v["ip"] = json!(ip.to_string()); }
    if let Some(w) = warning.or(asn_error) { v["warning"] = json!(w); }
    v
}

/// The registry that gave the answer (the routing lookup is an addition, not the source).
fn server_of(hops: &[(String, String)]) -> &str {
    hops.iter().rfind(|(s, _)| s != "whois.cymru.com").map_or("", |(s, _)| s.as_str())
}
