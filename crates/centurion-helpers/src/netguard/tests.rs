use super::*;

#[test]
fn snapshot_process_lifetime_fields() {
    let line = format!("42 (weird ) name) S{} 18446744073709551615 0", " 0".repeat(18));
    assert_eq!(parse_proc_start_ticks(&line, 42), Some(u64::MAX));
    assert_eq!(parse_proc_start_ticks(&line, 43), None);
    assert_eq!(parse_proc_start_ticks("42 (foo) S 0", 42), None);
    let mut packet = [0u8; 72]; packet[0] = AF_INET;
    packet[44..52].fill(255);
    let s = parse_sock(&packet, TCP).unwrap(); assert!(socket_cookie(&s).is_none());
    packet[44..52].copy_from_slice(&[0,1,2,3,4,5,6,7]);
    let s = parse_sock(&packet, TCP).unwrap(); assert_eq!(socket_cookie(&s).as_deref(), Some("0001020304050607"));
}

#[test]
fn nets() {
    let n = Net::parse("10.1.2.3/8").unwrap();
    assert_eq!(n.to_string(), "10.0.0.0/8");
    assert!(n.contains("10.200.0.1".parse().unwrap()) && !n.contains("11.0.0.1".parse().unwrap()));
    assert!(n.contains("::ffff:10.9.9.9".parse().unwrap()));
    assert_eq!(Net::parse("1.2.3.4").unwrap().to_string(), "1.2.3.4");
    assert_eq!(Net::parse("2001:db8::1/32").unwrap().to_string(), "2001:db8::/32");
    assert!(Net::parse("0.0.0.0/0").is_none() && Net::parse("1.2.3.4/33").is_none() && Net::parse("x; drop").is_none());
}

#[test]
fn whitelist() {
    let c = Config { whitelist: vec!["Game.exe".into(), "/games/a/".into(), "/opt/x/tool.exe".into()], ..Config::default() };
    assert!(c.whitelisted("/home/u/pfx/drive_c/GAME.EXE") && c.whitelisted("C:\\dir\\game.exe"));
    assert!(c.whitelisted("/games/a/bin/launcher.exe") && c.whitelisted("/opt/x/tool.exe"));
    assert!(!c.whitelisted("/opt/y/tool.exe") && !c.whitelisted("/games/b/launcher.exe"));
    let c = Config { whitelist: vec!["Çalis.exe".into()], ..Config::default() };
    assert!(c.whitelisted("C:\\x\\ÇALIS.EXE") && !c.whitelisted("C:\\x\\calis.exe"));
}

#[test]
fn app_block_list() {
    let c = Config { apps: vec!["firefox".into(), "/opt/spotify/".into(), "/usr/bin/curl".into()], ..Config::default() };
    assert!(c.guarding() && !c.guard);
    assert!(c.app_blocked("/usr/lib/firefox/firefox") && c.app_blocked("/opt/spotify/spotify") && c.app_blocked("/usr/bin/curl"));
    assert!(!c.app_blocked("/usr/local/bin/curl") && !c.app_blocked("/usr/bin/wget") && !c.app_blocked("/opt/spotify2/x"));
    assert!(!c.whitelisted("/usr/lib/firefox/firefox"));   // separate lists
    // Round trip through the saved configuration.
    let back = Config { ..c.clone() }.to_json();
    assert_eq!(back["block_apps"], json!(["firefox", "/opt/spotify/", "/usr/bin/curl"]));
}

#[test]
fn packets() {
    let mut p = vec![0x45, 0, 0, 40, 0, 0, 0x40, 0, 64, 17, 0, 0, 192, 168, 1, 5, 8, 8, 8, 8, 0xC0, 0x00, 0, 53, 0, 0, 0, 0];
    p.extend_from_slice(&[0; 12]);
    p.extend_from_slice(b"\x03www\x07example\x03com\x00\x00\x01\x00\x01");
    let f = parse_packet(&p).unwrap();
    assert_eq!((f.proto, f.sport, f.dport, f.dst.to_string().as_str()), (UDP, 0xC000, 53, "8.8.8.8"));
    assert_eq!(dns_qname(&p[f.l4 + 8..]).as_deref(), Some("www.example.com"));
    let mut v6 = vec![0x60, 0, 0, 0, 0, 20, 6, 64];
    v6.extend_from_slice(&[0; 15]); v6.push(1);
    v6.extend_from_slice(&[0x20, 1, 0xd, 0xb8]); v6.extend_from_slice(&[0; 12]);
    v6.extend_from_slice(&[0x9c, 0x40, 0x01, 0xbb]);
    let f = parse_packet(&v6).unwrap();
    // The same packet behind a hop-by-hop options header (8 bytes) and a first fragment header.
    let mut ext = v6[..40].to_vec();
    ext[6] = 0;
    ext.extend_from_slice(&[44, 0, 0, 0, 0, 0, 0, 0]);
    ext.extend_from_slice(&[6, 0, 0, 1, 0, 0, 0, 0]);
    ext.extend_from_slice(&v6[40..]);
    let fe = parse_packet(&ext).unwrap();
    assert!(fe.proto == TCP && fe.sport == f.sport && fe.dport == f.dport);
    ext[50] = 0x01;  // fragment offset != 0: no transport header in this one
    assert!(parse_packet(&ext).is_none());
    assert_eq!((f.proto, f.sport, f.dport, f.dst.to_string().as_str()), (TCP, 40000, 443, "2001:db8::"));
    assert!(parse_packet(&[0x45, 0, 0]).is_none());
}

#[test]
fn drop_group_removes_only_that_group() {
    let mut c = Config::default();
    for s in ["7.7.7.7", "8.8.8.8", "6.6.6.6"] { c.blacklist.push(Net::parse(s).unwrap()); c.labels.insert(s.to_owned(), "FireHOL".to_owned()); }
    c.shared.insert("7.7.7.7".to_owned(), vec!["other".to_owned()]);
    c.shared.insert("8.8.8.8".to_owned(), vec![String::new()]);
    drop_group(&mut c, "FireHOL");
    assert_eq!(c.blacklist.iter().map(Net::to_string).collect::<Vec<_>>(), ["7.7.7.7", "8.8.8.8"]);
    assert_eq!((c.labels.get("7.7.7.7").map(String::as_str), c.labels.get("8.8.8.8")), (Some("other"), None));
    let mut c = Config::default();
    for (s, l) in [("1.2.3.0/24", "FireHOL"), ("5.6.7.8", "FireHOL"), ("9.9.9.9", "manual")] {
        c.blacklist.push(Net::parse(s).unwrap());
        c.labels.insert(s.to_owned(), l.to_owned());
    }
    drop_group(&mut c, "FireHOL");
    assert_eq!(c.blacklist.iter().map(Net::to_string).collect::<Vec<_>>(), vec!["9.9.9.9"]);
    assert_eq!(c.labels.len(), 1);
}

#[test]
fn nft_rules() {
    let mut c = Config::default();
    assert!(!nft_script(&c).contains("queue") && !nft_script(&c).contains("elements"));
    c.guard = true;
    c.blacklist = vec![Net::parse("1.2.3.4").unwrap(), Net::parse("2001:db8::/32").unwrap()];
    let s = nft_script(&c);
    // The application guard queues without `bypass`: a missing daemon must block, not allow (fail-closed).
    assert!(s.contains("elements = { 1.2.3.4 }") && s.contains("elements = { 2001:db8::/32 }")
            && s.contains("queue num 19536\n") && !s.contains("bypass"));
    assert!(s.matches("queue num").count() == 1 && s.contains("192.168.0.0/16"));
    assert!(!s.contains("100.64.0.0/10"), "carrier-grade NAT is not exempt from the guard");
    c.log_conns = true;  // both hooks queued, LAN exemption left to the daemon
    let s = nft_script(&c);
    assert!(s.matches("queue num").count() == 2 && !s.contains("192.168.0.0/16") && s.contains("iifname \"lo\" accept"));
    c.guard = false;
    assert!(nft_script(&c).matches("queue num").count() == 2);
    // A native app block list alone queues outbound flows the same fail-closed way as the Wine guard.
    let mut a = Config { apps: vec!["firefox".into()], ..Config::default() };
    let s = nft_script(&a);
    assert!(s.matches("queue num").count() == 1 && s.contains("queue num 19536\n") && !s.contains("bypass"));
    a.apps.clear();
    assert!(!nft_script(&a).contains("queue"));
    // Loopback is accepted before the blacklist drops in both chains, whatever is enabled.
    for (guard, log) in [(false, false), (true, false), (false, true)] {
        c.guard = guard;
        c.log_conns = log;
        let s = nft_script(&c);
        assert!(s.find("iifname \"lo\" accept").unwrap() < s.find("ip saddr @bl4 drop").unwrap());
        assert!(s.find("oifname \"lo\" accept").unwrap() < s.find("ip daddr @bl4 drop").unwrap());
        assert_eq!(s.matches("ifname \"lo\" accept").count(), 2);
    }
}

#[test]
fn ranges() {
    let p = |s: &str| parse_nets(s).map(|v| v.iter().map(Net::to_string).collect::<Vec<_>>().join(" "));
    assert_eq!(p("1.2.3.0 - 1.2.3.255").as_deref(), Some("1.2.3.0/24"));
    assert_eq!(p("192.0.2.10-192.0.2.20").as_deref(), Some("192.0.2.10/31 192.0.2.12/30 192.0.2.16/30 192.0.2.20"));
    assert_eq!(p("10.0.0.0 - 10.255.255.255").as_deref(), Some("10.0.0.0/8"));
    assert_eq!(p("0.0.0.0 - 0.0.0.3").as_deref(), Some("0.0.0.0/30"));
    assert_eq!(p("2001:db8:: - 2001:db8:ffff:ffff:ffff:ffff:ffff:ffff").as_deref(), Some("2001:db8::/32"));
    assert_eq!(p("255.255.255.254 - 255.255.255.255").as_deref(), Some("255.255.255.254/31"));
    assert_eq!(p("5.6.7.8/16").as_deref(), Some("5.6.0.0/16"));
    assert!(p("0.0.0.0 - 255.255.255.255").is_none() && p(":: - ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff").is_none());
    assert!(p("1.2.3.9 - 1.2.3.1").is_none() && p("1.2.3.4 - ::1").is_none() && p("a - b").is_none());
}

#[test]
fn lan() {
    for a in ["192.168.1.9", "10.0.0.1", "100.64.3.1", "169.254.1.1", "224.0.0.251", "fe80::1", "fd00::5", "::ffff:172.16.0.1"] { assert!(is_lan(a.parse().unwrap()), "{a}"); }
    for a in ["8.8.8.8", "100.128.0.1", "172.32.0.1", "2001:db8::1"] { assert!(!is_lan(a.parse().unwrap()), "{a}"); }
    // "allow LAN" in the guard: the local networks, not other customers behind carrier-grade NAT.
    for a in ["192.168.1.9", "10.0.0.1", "169.254.1.1", "fe80::1", "::ffff:172.16.0.1"] { assert!(guard_exempt(a.parse().unwrap()), "{a}"); }
    for a in ["100.64.3.1", "100.127.255.254", "::ffff:100.64.0.1", "8.8.8.8"] { assert!(!guard_exempt(a.parse().unwrap()), "{a}"); }
}

#[test]
fn whois_parse() {
    assert_eq!(whois_referral("% IANA WHOIS server\nrefer:        whois.ripe.net\n\ninetnum: 1.0.0.0\n").as_deref(), Some("whois.ripe.net"));
    assert_eq!(whois_referral("ReferralServer:  whois://whois.apnic.net:43\n").as_deref(), Some("whois.apnic.net"));
    assert_eq!(whois_referral("refer: whois.nic.ad.jp\n").as_deref(), Some("whois.nic.ad.jp"));
    assert!(whois_referral("ReferralServer: rwhois://rwhois.example.net:4321\n").is_none());
    assert!(whois_referral("refer: bad host;x\n").is_none());
    assert!(whois_referral("refer: evil.example.net\n").is_none());
    assert!(whois_referral("refer: whois.ripe.net.\n").is_none());
    assert!(whois_referral("refer: whois..ripe.net\n").is_none());
    assert!(whois_referral("refer: whois.-bad.net\n").is_none());
    assert!(!public_whois_ip("127.0.0.1".parse().unwrap()));
    assert!(!public_whois_ip("10.1.2.3".parse().unwrap()));
    assert!(!public_whois_ip("169.254.169.254".parse().unwrap()));
    assert!(!public_whois_ip("192.168.1.1".parse().unwrap()));
    assert!(!public_whois_ip("::1".parse().unwrap()));
    assert!(public_whois_ip("193.0.6.135".parse().unwrap()));
    let ripe = "% Abuse contact for '1.2.3.0 - 1.2.3.255' is 'abuse@example.net'\n\ninetnum:  1.2.3.0 - 1.2.3.255\nnetname:  EX-NET\ndescr:    Example\ncountry:  TR\n\nroute:    1.2.0.0/16\ndescr:    other\norigin:   AS64500\n";
    let s = whois_summary(ripe, false);
    assert_eq!(s, [["Range", "1.2.3.0 - 1.2.3.255"], ["CIDR", "1.2.0.0/16"], ["Network", "EX-NET"], ["Organisation", "Example"],
                   ["Country", "TR"], ["AS", "AS64500"], ["Abuse contact", "abuse@example.net"]].map(|r| r.map(str::to_owned)));
    let arin = "NetRange: 8.0.0.0 - 8.127.255.255\nNetName: BIG\nOrgName: Parent\n\nNetRange: 8.8.8.0 - 8.8.8.255\nCIDR: 8.8.8.0/24\nNetName: SMALL\nOrgName: Child\n";
    let s = whois_summary(arin, true);
    assert_eq!((s[0][1].as_str(), s[2][1].as_str(), s[3][1].as_str()), ("8.8.8.0 - 8.8.8.255", "SMALL", "Child"));
}

#[test]
fn local_ranges_of_published_lists() {
    for s in ["127.0.0.0/8", "10.0.0.0/8", "192.168.0.0/16", "224.0.0.0/3", "0.0.0.0/8", "100.64.0.0/10", "8.0.0.0/5", "fe80::/10"] {
        assert!(covers_local(&Net::parse(s).unwrap()), "{s}");
    }
    for s in ["8.8.8.0/24", "1.0.0.0/8", "2001:db8::/32"] { assert!(!covers_local(&Net::parse(s).unwrap()), "{s}"); }
    assert_eq!(full_cidr("200.3.12/22"), "200.3.12.0/22");
    assert_eq!((full_cidr("200/8"), full_cidr("1.2.3.0/24"), full_cidr("2001:db8::/32"), full_cidr("1.2.3.0 - 1.2.3.9")),
               ("200.0.0.0/8".to_owned(), "1.2.3.0/24".to_owned(), "2001:db8::/32".to_owned(), "1.2.3.0 - 1.2.3.9".to_owned()));
}

#[test]
fn ruleset_text() {
    let t = "table inet centurion_netguard {\n\tset bl4 {\n\t\ttype ipv4_addr\n\t}\n\tchain fw_in {\n\t\ttcp dport { 22 } counter packets 3 bytes 180 return comment \"r1\"\n\t\tcounter packets 7 bytes 70 jump fw_drop comment \"default\"\n\t}\n}\ntable inet ufw {\n\tchain input {\n\t\ttype filter hook input priority filter; policy drop;\n\t\tcounter packets 9 bytes 9 comment \"r1\"\n\t}\n}\n";
    let (present, hits, others) = parse_ruleset(t);
    assert!(present);
    assert_eq!((hits["r1"]["packets"].as_u64(), hits["default_fw_in"]["bytes"].as_u64()), (Some(3), Some(70)));
    assert_eq!((others.len(), others[0]["table"].as_str(), others[0]["policy"].as_str(), others[0]["priority"].as_str()), (1, Some("ufw"), Some("drop"), Some("filter")));
    assert!(!parse_ruleset("table inet other {\n}\n").0);
}

#[test]
fn table_deletion_notice() {
    let mut p = vec![NFPROTO_INET, 0, 0, 0];
    nl_attr(&mut p, NFTA_TABLE_NAME, b"centurion_netguard\0");
    assert!(is_our_table_deleted(NFT_MSG_DELTABLE, &p));
    assert!(!is_our_table_deleted(NFT_MSG_DELTABLE + 1, &p));
    let mut other = vec![NFPROTO_INET, 0, 0, 0];
    nl_attr(&mut other, NFTA_TABLE_NAME, b"filter\0");
    assert!(!is_our_table_deleted(NFT_MSG_DELTABLE, &other));
}

#[test]
fn conntrack_delete_request_round_trip() {
    let ev = traffic::CtEvent { delete: false, id: 0, proto: UDP, src: "10.0.0.2".parse().unwrap(), sport: 5000, dst: "10.0.0.1".parse().unwrap(), dport: 53, orig_bytes: 0, reply_bytes: 0 };
    let got = traffic::parse_ct(traffic::CT_NEW, &traffic::delete_request(&ev)).unwrap();
    assert_eq!((got.proto, got.src, got.sport, got.dst, got.dport), (ev.proto, ev.src, ev.sport, ev.dst, ev.dport));
}

#[test]
fn whois_targets() {
    assert_eq!(whois_target(" 8.8.8.8 "), Some(WhoisQuery::Ip("8.8.8.8".parse().unwrap())));
    assert_eq!(whois_target("8.8.8.77/24"), Some(WhoisQuery::Ip("8.8.8.0".parse().unwrap())));
    assert_eq!(whois_target("2001:db8::1"), Some(WhoisQuery::Ip("2001:db8::1".parse().unwrap())));
    assert_eq!(whois_target("as15169"), Some(WhoisQuery::Asn(15169)));
    assert_eq!(whois_target("Example.COM."), Some(WhoisQuery::Domain("example.com".into())));
    assert_eq!(whois_target("xn--bcher-kva.example"), Some(WhoisQuery::Domain("xn--bcher-kva.example".into())));
    assert_eq!(whois_target("as.example"), Some(WhoisQuery::Domain("as.example".into())));
    for bad in ["", "localhost", "exa mple.com", "-x.com", "a\r\nb.com", "x;y.com", "1.2.3.4/99"] { assert_eq!(whois_target(bad), None, "{bad}"); }
    assert_eq!(whois_question("whois.arin.net", &WhoisQuery::Asn(1)), "a 1");
    assert_eq!(whois_question("whois.ripe.net", &WhoisQuery::Asn(1)), "AS1");
    assert_eq!(whois_question("whois.verisign-grs.com", &WhoisQuery::Domain("a.com".into())), "domain a.com");
}

#[test]
fn domain_and_routing_summaries() {
    let registry = "Domain Name: EXAMPLE.COM\nRegistrar WHOIS Server: whois.registrar.example\nRegistrar: Reg Inc\nCreation Date: 1995-08-14T04:00:00Z\nRegistry Expiry Date: 2030-08-13T04:00:00Z\nDomain Status: clientDeleteProhibited https://icann.org/epp#x\nDomain Status: clientTransferProhibited https://icann.org/epp#y\nName Server: A.IANA-SERVERS.NET\nName Server: B.IANA-SERVERS.NET\nDNSSEC: signedDelegation\n";
    assert_eq!(whois_referral(registry).as_deref(), Some("whois.registrar.example"));
    let registrar = "Domain Name: example.com\nRegistrant Organization: REDACTED FOR PRIVACY\nRegistrant Country: TR\nRegistrar Abuse Contact Email: abuse@reg.example\n";
    let s = domain_summary(&[registry, registrar]);
    let get = |k: &str| s.iter().find(|r| r[0] == k).map(|r| r[1].as_str());
    assert_eq!(get("Registrar"), Some("Reg Inc"));
    assert_eq!(get("Expires"), Some("2030-08-13T04:00:00Z"));
    assert_eq!(get("Status"), Some("clientDeleteProhibited, clientTransferProhibited"));
    assert_eq!(get("Name servers"), Some("a.iana-servers.net, b.iana-servers.net"));
    assert_eq!((get("Country"), get("Organisation"), get("Abuse contact")), (Some("TR"), None, Some("abuse@reg.example")));

    let c = cymru_summary("AS      | IP               | BGP Prefix          | CC | Registry | Allocated  | AS Name\n15169   | 8.8.8.8          | 8.8.8.0/24          | US | arin     | 2023-12-28 | GOOGLE, US\n");
    assert_eq!(c[0], ["BGP prefix".to_owned(), "8.8.8.0/24".to_owned()]);
    assert!(c.contains(&["AS name".to_owned(), "GOOGLE, US".to_owned()]) && c.contains(&["Origin AS".to_owned(), "AS15169".to_owned()]));
    let c = cymru_summary("AS      | CC | Registry | Allocated  | AS Name\n15169   | US | arin     | 2000-03-30 | GOOGLE, US\n");
    assert!(c.contains(&["Allocated".to_owned(), "2000-03-30".to_owned()]));
    let c = cymru_summary("AS | IP | BGP Prefix | CC | Registry | Allocated | AS Name\nNA | 192.0.2.1 | NA | | other | | NA\n");
    assert_eq!(c, [["Origin AS".to_owned(), "not announced".to_owned()]]);
}

#[test]
fn firewall_in_the_table() {
    let mut c = Config::default();
    let plain = nft_script(&c);
    assert!(!plain.contains("fw_") && !plain.contains("established"), "off: the table is what it always was");
    c.fw.enabled = true;
    c.fw.inbound = crate::firewall::Verdict::Block;
    c.log_conns = true;
    let s = nft_ruleset(&c, true);
    // The verdict of the queue ends the chain: the firewall must have spoken before it, after the blacklist.
    let chain = &s[s.find("chain in {").unwrap()..s.find("chain out {").unwrap()];
    let at = |t: &str| chain.find(t).unwrap_or_else(|| panic!("{t}"));
    assert!(at("ip saddr @bl4 drop") < at("ct state established,related accept") && at("jump fw_in") < at("queue num"));
    assert!(s.contains("log group 19536") && !nft_ruleset(&c, false).contains("log group"));
    let saved = Config::default().to_json();
    assert_eq!(saved["firewall"]["enabled"], false);
}

#[test]
fn queue_fail_closed_only_when_guarding() {
    let mut c = Config { log_conns: true, ..Default::default() };
    let log_only = nft_script(&c);
    assert!(log_only.contains("queue num 19536 bypass"));
    c.guard = true;
    let guarding = nft_script(&c);
    let outbound = guarding.split("chain out {").nth(1).unwrap();
    assert!(outbound.contains("queue num 19536\n"));
    assert!(!outbound.contains("queue num 19536 bypass"));
    let inbound = guarding.split("chain in {").nth(1).unwrap().split("chain out {").next().unwrap();
    assert!(inbound.contains("queue num 19536 bypass"));
}

#[test]
fn reload_error_is_not_success() {
    let c = Config::default();
    let revision = c.revision();
    let good = state_json(&c, None, None);
    assert_eq!(reload_state(&revision, &good), ReloadState::Applied);
    let mut error = good.clone();
    error["error"] = json!("nft failed");
    assert_eq!(reload_state(&revision, &error), ReloadState::Failed);
    let mut stale = good.clone();
    stale["revision"] = json!("old");
    assert_eq!(reload_state(&revision, &stale), ReloadState::Pending);
}

fn linear_blacklisted(nets: &[Net], ip: IpAddr) -> bool {
    Config { blacklist: nets.to_vec(), ..Config::default() }.blacklisted(ip)
}

#[test]
fn net_index_answers_like_the_linear_scan() {
    let nets: Vec<Net> = ["10.0.0.0/8", "10.1.0.0/16", "10.1.2.3", "10.1.2.3", "128.0.0.0/1", "192.0.2.255/32",
                          "198.51.100.0/24", "198.51.101.0/24", "2001:db8::/32", "2001:db8:1::/48", "::1/128",
                          "8000::/1", "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", "255.255.255.255", "::ffff:203.0.113.7"]
        .iter().map(|s| Net::parse(s).unwrap()).collect();
    let mut probes: Vec<IpAddr> = ["0.0.0.0", "9.255.255.255", "10.0.0.0", "10.1.2.3", "10.255.255.255", "11.0.0.0",
                                   "127.255.255.255", "128.0.0.0", "255.255.255.254", "255.255.255.255", "192.0.2.254",
                                   "192.0.2.255", "198.51.100.255", "198.51.101.0", "198.51.102.0", "203.0.113.7",
                                   "::ffff:10.1.2.3", "::ffff:9.0.0.1", "::ffff:203.0.113.9", "::", "::1", "::2",
                                   "2001:db8::", "2001:db8:ffff:ffff:ffff:ffff:ffff:ffff", "2001:db9::", "7fff::",
                                   "8000::", "ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff"]
        .iter().map(|s| s.parse().unwrap()).collect();
    // Pseudo-random addresses around the entries too.
    let mut x: u64 = 0x9e37_79b9_7f4a_7c15;
    for _ in 0..20_000 {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        probes.push(if x & 1 == 0 { IpAddr::V4(Ipv4Addr::from((x >> 32) as u32)) }
                    else { IpAddr::V6(Ipv6Addr::from(u128::from(x) << 64 | u128::from(x.rotate_left(17)))) });
    }
    for set in [&nets[..], &nets[..1], &nets[2..4], &[][..]] {
        let index = NetIndex::new(set);
        for &ip in &probes { assert_eq!(index.contains(ip), linear_blacklisted(set, ip), "{ip} in {set:?}"); }
    }
    let empty = NetIndex::new(&[]);
    assert!(empty.v4.is_empty() && empty.v6.is_empty());
    // Nested and repeated entries collapse into one range per covered block.
    assert_eq!(NetIndex::new(&nets[..4]).v4, [(0x0a00_0000, 0x0aff_ffff)]);
    assert!(!NetIndex::worth_building(MAX_BLACKLIST, 31) && !NetIndex::worth_building(10, 1000));
    assert!(NetIndex::worth_building(100, 100));
}

/// cargo test -p centurion-helpers --release --lib net_index_timing -- --ignored --nocapture
#[test]
#[ignore]
fn net_index_timing() {
    use std::time::Instant;
    for n in [100usize, 10_000, 100_000] {
        // Probe positions in the permuted list, not numeric address order.
        let address = |i: usize| 0x0a00_0000u32 + 2 * ((i as u32 * 7919) % n as u32);
        let blacklist = (0..n).map(|i| Net::parse(&Ipv4Addr::from(address(i)).to_string()).unwrap()).collect();
        let cfg = Config { blacklist, ..Config::default() };
        for q in [1u32, 32, 100, 1000] {
            for (case, base) in [("first", address(0)), ("last", address(n - 1)), ("none", 0x0b00_0000)] {
                let probes: Vec<IpAddr> = (0..q).map(|i| IpAddr::V4(Ipv4Addr::from(if case == "none" { base + i } else { base }))).collect();
                let (mut a, mut b) = (Vec::new(), Vec::new());
                for _ in 0..31 {
                    let t = Instant::now();
                    let r = probes.iter().filter(|&&ip| cfg.blacklisted(std::hint::black_box(ip))).count();
                    a.push(t.elapsed().as_nanos());
                    let t = Instant::now();
                    let index = NetIndex::new(std::hint::black_box(&cfg.blacklist));
                    let s = probes.iter().filter(|&&ip| index.contains(std::hint::black_box(ip))).count();
                    b.push(t.elapsed().as_nanos());
                    assert_eq!(r, s);
                }
                a.sort(); b.sort();
                println!("rules {n:>6} lookups {q:>4} {case:<5} linear {:>10} ns  index {:>10} ns  p95 {:>10} / {:>10}", a[15], b[15], a[29], b[29]);
            }
        }
    }
}

#[test]
fn list_reply_matches_the_copied_form() {
    for n in [0usize, 1_000, 10_000] {
        let conns: Vec<Value> = (0..n).map(|i| {
            let mut c = json!({"proto": "tcp", "state": "ESTAB", "local": "127.0.0.1", "lport": i, "remote": "192.0.2.1",
                               "rport": 443, "uid": 1000, "pid": if i % 3 == 0 { 0 } else { i }, "name": "", "exe": "",
                               "wine": false, "bl": i % 7 == 0, "boot_id": "b", "netns": null, "family": 2,
                               "socket_cookie": null, "socket_inode": i});
            if i % 3 != 0 { c["process_start_ticks"] = json!(i.to_string()); c["process_exe"] = json!("/usr/bin/x"); }
            if i % 5 == 0 { c["fw"] = json!("open"); c["fw_conditional"] = json!(false); c["fw_default"] = json!(true); }
            c
        }).collect();
        for root in [false, true] {
            let old = json!({"ok": true, "root": root, "conns": conns});
            let new = list_response(root, conns.clone());
            assert_eq!(new, old);
            assert_eq!(new.to_string(), old.to_string());
        }
    }
}

#[test]
fn labels_are_kept_only_for_listed_entries() {
    let c = Config::from_json(&json!({"blacklist": ["192.0.2.1", "10.1.2.3/8", "2001:db8::/32"],
        "labels": {"192.0.2.1": "a", "10.0.0.0/8": "b", "10.1.2.3/8": "c", "198.51.100.1": "d", "2001:db8::/32": 7},
        "shared_labels": {"192.0.2.1": ["x", ""], "203.0.113.1": ["y"]}})).unwrap();
    assert_eq!(c.labels, HashMap::from([("192.0.2.1".to_owned(), "a".to_owned()), ("10.0.0.0/8".to_owned(), "b".to_owned())]));
    assert_eq!(c.shared, HashMap::from([("192.0.2.1".to_owned(), vec!["x".to_owned(), String::new()])]));
    let shared_only = Config::from_json(&json!({"blacklist": ["192.0.2.1"], "labels": {}, "shared_labels": {"192.0.2.1": ["x"]}})).unwrap();
    assert!(shared_only.labels.is_empty() && shared_only.shared.len() == 1);
    for unlabeled in [json!({"blacklist": ["192.0.2.1"]}), json!({"blacklist": ["192.0.2.1"], "labels": {}, "shared_labels": {}}),
                      json!({"blacklist": ["192.0.2.1"], "labels": null, "shared_labels": []})] {
        let c = Config::from_json(&unlabeled).unwrap();
        assert!(c.labels.is_empty() && c.shared.is_empty() && c.blacklisted("192.0.2.1".parse().unwrap()));
        assert_eq!(c.revision(), Config::from_json(&json!({"blacklist": ["192.0.2.1"]})).unwrap().revision());
    }
    let over = vec!["192.0.2.1"; MAX_BLACKLIST + 1];
    assert!(Config::from_json(&json!({"blacklist": over})).is_err());
    assert!(Config::from_json(&json!({"blacklist": over, "labels": {"192.0.2.1": "a"}})).is_err());
}

#[test]
fn malformed_config_is_not_an_empty_policy() {
    for value in [Value::Null, json!([]), json!(true), json!("disabled"),
                  json!({"guard": "true"}), json!({"blacklist": "192.0.2.1"}),
                  json!({"block_apps": [false]}), json!({"block_apps": ["", "/usr/bin/game"]}),
                  json!({"whitelist": vec!["game"; MAX_WHITELIST + 1]}),
                  json!({"blacklist": ["192.0.2.1", "invalid"]})] {
        assert!(Config::from_json(&value).is_err());
    }
    assert_eq!(Config::from_json(&json!({})).unwrap().revision(), Config::default().revision());
    let valid = Config::from_json(&json!({"blacklist": ["192.0.2.1", "2001:db8::/32"], "block_apps": ["/usr/bin/game"]})).unwrap();
    assert_eq!(valid.blacklist.len(), 2);
    assert_eq!(valid.apps, ["/usr/bin/game"]);
}

#[test]
fn nft_input_allows_diagnostics_before_the_child_reads_large_rules() {
    let script = "add table inet centurion_netguard\n".repeat(4096);
    let out = std::process::Command::new("/bin/sh")
        .args(["-c", "head -c 131072 /dev/zero >&2; wc -c"])
        .stdin(nft_input(&script).unwrap()).output().unwrap();
    assert!(out.status.success());
    assert_eq!(out.stderr.len(), 131072);
    assert_eq!(String::from_utf8(out.stdout).unwrap().trim(), script.len().to_string());
}

#[test]
fn changed_program_or_address_lists_need_a_fresh_daemon_ack() {
    let c = Config::default();
    let prior = state_json(&c, None, None);
    let failed = state_json(&c, Some("previous failure"), None);
    for updated in [
        Config { apps: vec!["app".into()], ..c.clone() },
        Config { whitelist: vec!["game.exe".into()], ..c.clone() },
        Config { blacklist: vec![Net::parse("192.0.2.1").unwrap()], ..c },
    ] {
        let revision = updated.revision();
        assert_eq!(reload_state(&revision, &prior), ReloadState::Pending);
        assert_eq!(reload_state(&revision, &failed), ReloadState::Pending);
        assert_eq!(reload_state(&revision, &state_json(&updated, None, None)), ReloadState::Applied);
    }
}

#[test]
fn cleared_traffic_totals_are_not_written_back() {
    let file = std::env::temp_dir().join(format!("centurion-traffic-{}", std::process::id()));
    let path = file.to_str().unwrap();
    let mut a = Acct { fd: std::fs::File::open("/dev/null").unwrap().into(), open: HashMap::new(), ledger: traffic::Ledger::default(),
                       dirty: None, on_disk: false, lost_logged: None };
    a.ledger.add("2026-12-30", "/usr/bin/x", 1, 2);
    // Counted before the first save: there is no file yet, and nothing was cleared.
    a.forget_if_cleared(path);
    assert_ne!(a.ledger, traffic::Ledger::default());
    std::fs::write(path, "{}").unwrap();
    a.on_disk = true;
    a.forget_if_cleared(path);
    assert_ne!(a.ledger, traffic::Ledger::default());
    std::fs::remove_file(path).unwrap();
    a.dirty = Some(Instant::now());
    a.forget_if_cleared(path);
    assert_eq!(a.ledger, traffic::Ledger::default());
    assert!(a.dirty.is_none());
}

#[test]
fn accounting_failure_does_not_mask_rule_status() {
    let c = Config { traffic: true, ..Default::default() };
    let warning = "traffic accounting: conntrack unavailable";
    let applied = state_json(&c, None, Some(warning));
    assert_eq!(reload_state(&c.revision(), &applied), ReloadState::Applied);
    assert_eq!(applied["accounting_error"], warning);
    let failed = state_json(&c, Some("nft failed"), Some(warning));
    assert_eq!(reload_state(&c.revision(), &failed), ReloadState::Failed);
    assert_eq!(failed["error"], "nft failed");
    assert_eq!(failed["accounting_error"], warning);
}

#[test]
fn loaded_nflog_overrides_missing_kernel_config_symbol() {
    let mut cfg = Config { log_conns: true, ..Default::default() };
    cfg.fw.enabled = true;
    cfg.fw.inbound = crate::firewall::Verdict::Block;
    let nflog = "NETFILTER_NETLINK_LOG";
    let text = "# CONFIG_NETFILTER_NETLINK_LOG is not set";
    let missing = missing_kernel_options(&cfg, text, true);
    assert!(!missing.contains(&nflog));
    assert!(missing.contains(&"NFT_LOG"));
    assert!(missing_kernel_options(&cfg, text, false).contains(&nflog));
    for text in ["CONFIG_NETFILTER_NETLINK_LOG=m", "CONFIG_NETFILTER_NETLINK_LOG=y"] {
        assert!(!missing_kernel_options(&cfg, text, false).contains(&nflog));
    }
}

#[test]
fn nflog_message() {
    let mut body = vec![0, 0, 0x4c, 0x50];
    nl_attr(&mut body, NFULA_PACKET_HDR, &[8, 0, 3, 0]);
    nl_attr(&mut body, NFULA_PAYLOAD, &[0x45, 1, 2]);
    assert_eq!(nflog_packet(&body), Some((3, &[0x45u8, 1, 2][..])));
    assert_eq!(nflog_packet(&[0, 0, 0, 0]), None);
}

#[test]
fn nflog_datagram_visits_packets_in_order() {
    let packet = |hook: u8, payload: &[u8]| {
        let mut body = vec![0, 0, 0x4c, 0x50];
        nl_attr(&mut body, NFULA_PACKET_HDR, &[8, 0, hook, 0]);
        nl_attr(&mut body, NFULA_PAYLOAD, payload);
        nl_msg(NFUL_PACKET, 0, &body)
    };
    let seen = |buf: &[u8]| { let mut v = Vec::new(); nflog_each(buf, |hook, p| v.push((hook, p.to_vec()))); v };
    assert!(seen(&[]).is_empty());
    let mut buf = packet(1, &[0x45, 1]);
    buf.extend(nl_msg(NFUL_PACKET, 0, &[0, 0, 0, 0]));  // no header or payload: skipped
    buf.extend(nl_msg(NLMSG_DONE, 0, &[0; 4]));         // another type: skipped
    buf.extend(packet(3, &[0x60, 2, 3]));
    buf.extend(packet(1, &[0x45, 4]));
    assert_eq!(seen(&buf), [(1, vec![0x45, 1]), (3, vec![0x60, 2, 3]), (1, vec![0x45, 4])]);
    let mut cut = packet(1, &[0x45, 1]);
    cut.extend(&packet(3, &[0x60])[..20]);  // a truncated last message ends the datagram
    assert_eq!(seen(&cut), [(1, vec![0x45, 1])]);
}

#[test]
fn queue_message() {
    let mut body = vec![2, 0, 0x4c, 0x50];
    nl_attr(&mut body, NFQA_PACKET_HDR, &[0, 0, 0, 7, 8, 0, 3]);
    nl_attr(&mut body, NFQA_PAYLOAD, &[0x45, 1, 2]);
    assert_eq!(queued_packet(&body), Some((7, 3, &[0x45u8, 1, 2][..])));
}

fn guard_with(cfg: Config) -> Guard {
    Guard { cfg, diag: Diag::open().unwrap(), wine: HashSet::new(), servers: HashSet::new(), idents: HashMap::new(), images: HashMap::new(),
            scanned: Instant::now(), last_pid: String::new(), logged: HashMap::new(), pending: Vec::new(), flushed: Instant::now(),
            seen: HashMap::new(), owners: HashMap::new(), owners_at: Instant::now(), hot: Vec::new(),
            acct: None, acct_error: None, nflog: None, nft_events: None }
}

/// An outgoing IPv4 UDP packet to 192.0.2.1:9.
fn udp_out(sport: u16) -> Vec<u8> {
    let mut p = vec![0x45, 0, 0, 28, 0, 0, 0, 0, 64, 17, 0, 0, 192, 0, 2, 7, 192, 0, 2, 1];
    p.extend_from_slice(&sport.to_be_bytes());
    p.extend_from_slice(&[0, 9, 0, 8, 0, 0]);
    p
}

/// `cat` under a Wine loader's name, holding `sock` as its stdin.
struct FakeWine { dir: PathBuf, child: std::process::Child }
impl FakeWine {
    fn hold(name: &str, sock: Option<std::net::UdpSocket>) -> Option<FakeWine> {
        use std::os::unix::process::CommandExt;
        let cat = std::fs::canonicalize("/bin/cat").ok()?;
        let dir = std::env::temp_dir().join(format!("centurion-{name}-{}", std::process::id()));
        std::fs::create_dir_all(&dir).ok()?;
        let exe = dir.join("wine-test");
        std::fs::copy(cat, &exe).ok()?;
        let stdin = sock.map_or_else(std::process::Stdio::piped, |s| std::process::Stdio::from(OwnedFd::from(s)));
        let child = std::process::Command::new(&exe).arg0("cat").stdin(stdin).stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null()).spawn().ok()?;
        Some(FakeWine { dir, child })
    }
}
impl Drop for FakeWine {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
        let _ = std::fs::remove_dir_all(&self.dir);
    }
}

fn shared_udp(port: u16) -> std::net::UdpSocket {
    unsafe {
        let fd = OwnedFd::from_raw_fd(libc::socket(libc::AF_INET, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0));
        let one: libc::c_int = 1;
        libc::setsockopt(fd.as_raw_fd(), libc::SOL_SOCKET, libc::SO_REUSEPORT, &one as *const _ as *const libc::c_void, 4);
        let mut sa: libc::sockaddr_in = std::mem::zeroed();
        sa.sin_family = libc::AF_INET as libc::sa_family_t;
        sa.sin_port = port.to_be();
        assert_eq!(libc::bind(fd.as_raw_fd(), &sa as *const _ as *const libc::sockaddr, std::mem::size_of_val(&sa) as libc::socklen_t), 0);
        fd.into()
    }
}

#[test]
fn a_shared_port_does_not_hide_a_blocked_program() {
    let guard = || Config { guard: true, ..Config::default() };
    // The native socket is looked at first, whichever was bound first.
    for native_first in [true, false] {
        let (a, b);
        if native_first { a = shared_udp(0); b = shared_udp(a.local_addr().unwrap().port()); }
        else { b = shared_udp(0); a = shared_udp(b.local_addr().unwrap().port()); }
        let port = a.local_addr().unwrap().port();
        assert!(guard_with(guard()).decide(&udp_out(port), HOOK_LOCAL_IN + 2), "only native programs hold the port");
        let Some(_wine) = FakeWine::hold("shared-port", Some(b)) else { return };
        assert!(!guard_with(guard()).decide(&udp_out(port), HOOK_LOCAL_IN + 2));
    }
}

#[test]
fn a_sender_that_is_gone_is_not_waved_through() {
    let port = { shared_udp(0).local_addr().unwrap().port() };  // closed again
    let guard = || Config { guard: true, ..Config::default() };
    let Some(wine) = FakeWine::hold("closed-socket", None) else { return };
    assert!(!guard_with(guard()).decide(&udp_out(port), HOOK_LOCAL_IN + 2));
    // Without the Wine guard it still passes.
    assert!(guard_with(Config::default()).decide(&udp_out(port), HOOK_LOCAL_IN + 2));
    drop(wine);
    // A packet that cannot be read: refused outbound while guarding only.
    assert!(!guard_with(guard()).decide(&[0x45, 0, 0], HOOK_LOCAL_IN + 2));
    assert!(guard_with(guard()).decide(&[0x45, 0, 0], HOOK_LOCAL_IN));
    assert!(guard_with(Config::default()).decide(&[0x45, 0, 0], HOOK_LOCAL_IN + 2));
}

#[test]
fn firewall_expected_snapshot_guard() {
    let fw = Firewall::default();
    assert!(expected_firewall_matches(&json!({}), &fw));
    assert!(expected_firewall_matches(&json!({"expected_firewall": fw.to_json()}), &fw));
    assert!(!expected_firewall_matches(&json!({"expected_firewall": null}), &fw));
    let mut changed = fw.clone(); changed.enabled = true;
    assert!(!expected_firewall_matches(&json!({"expected_firewall": fw.to_json()}), &changed));
}
