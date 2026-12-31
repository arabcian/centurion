//! Which program owns a socket.

use super::*;

pub(super) fn pids() -> impl Iterator<Item = i32> {
    std::fs::read_dir("/proc").into_iter().flatten().flatten().filter_map(|e| e.file_name().to_str()?.parse().ok())
}

pub(super) fn socket_inodes(pid: i32) -> impl Iterator<Item = u32> {
    std::fs::read_dir(format!("/proc/{pid}/fd")).into_iter().flatten().flatten().filter_map(|e| {
        let l = std::fs::read_link(e.path()).ok()?;
        l.to_str()?.strip_prefix("socket:[")?.strip_suffix(']')?.parse().ok()
    })
}

pub(super) fn exe_of(pid: i32) -> Option<String> {
    let p = std::fs::read_link(format!("/proc/{pid}/exe")).ok()?;
    let s = p.to_string_lossy();
    Some(s.strip_suffix(" (deleted)").unwrap_or(&s).to_owned())
}

/// wine, wine64, wine-preloader, wine64-preloader, wineserver, wineloader…
/// (system Wine, Proton, Lutris/Bottles runners, CrossOver).
pub fn is_wine_loader(exe: &str) -> bool { basename(exe).starts_with("wine") }

/// wineserver creates and connects every socket of the programs it serves, so holding one says nothing about who asked.
pub(super) fn is_wine_server(exe: &str) -> bool { basename(exe).starts_with("wineserver") }

pub(super) fn proc_ppid(pid: i32) -> Option<i32> {
    let s = std::fs::read_to_string(format!("/proc/{pid}/stat")).ok()?;
    s[s.rfind(')')? + 1..].split_whitespace().nth(1)?.parse().ok()
}

pub(super) fn comm(pid: i32) -> String {
    std::fs::read_to_string(format!("/proc/{pid}/comm")).map(|s| s.trim().to_owned()).unwrap_or_default()
}

/// What a Wine process really runs: the unix path of the mapped Windows .exe
/// (the image named by argv[0] when several are mapped). Without a mapped
/// .exe yet: argv[0] (Z:\ paths made unix), else the loader path.
pub fn wine_ident(pid: i32, loader: &str) -> String {
    let argv0 = std::fs::read(format!("/proc/{pid}/cmdline")).ok()
        .map(|b| String::from_utf8_lossy(b.split(|&c| c == 0).next().unwrap_or(&[])).into_owned()).unwrap_or_default();
    let want = basename(&argv0).to_lowercase();
    let images = wine_images(pid);
    if let Some(p) = images.iter().find(|p| basename(p).to_lowercase() == want).or(images.first()) { return p.clone(); }
    if argv0.len() > 3 && argv0.as_bytes()[..3].eq_ignore_ascii_case(b"z:\\") { return argv0[2..].replace('\\', "/"); }
    if argv0.to_lowercase().ends_with(".exe") { argv0 } else { loader.to_owned() }
}

/// Every Windows .exe mapped into a process, in the order of its address space.
pub(super) fn wine_images(pid: i32) -> Vec<String> {
    let mut out: Vec<String> = Vec::new();
    if let Ok(f) = std::fs::File::open(format!("/proc/{pid}/maps")) {
        for line in io::BufReader::new(f).lines().map_while(Result::ok).take(100_000) {
            // address perms offset dev inode   pathname
            let Some(path) = line.splitn(6, ' ').nth(5).map(str::trim_start) else { continue };
            let path = path.strip_suffix(" (deleted)").unwrap_or(path);
            if !path.starts_with('/') || path.len() < 5 || !path.as_bytes()[path.len() - 4..].eq_ignore_ascii_case(b".exe") { continue; }
            if !out.iter().any(|p| p == path) { out.push(path.to_owned()); }
        }
    }
    out
}

/// inode → pid for the wanted socket inodes (first owner wins, wineserver only if nobody else
/// holds the socket). Sees only the caller's own processes unless root.
pub(super) fn owners_of(want: &HashSet<u32>) -> HashMap<u32, i32> {
    let mut map = HashMap::new();
    let mut servers = Vec::new();
    for pid in pids() {
        if exe_of(pid).is_some_and(|e| is_wine_server(&e)) { servers.push(pid); continue; }
        for ino in socket_inodes(pid) {
            if want.contains(&ino) { map.entry(ino).or_insert(pid); }
        }
        if map.len() == want.len() { return map; }
    }
    for pid in servers {
        for ino in socket_inodes(pid) {
            if want.contains(&ino) { map.entry(ino).or_insert(pid); }
        }
    }
    map
}

/// The addresses of this machine's interfaces.
pub(super) fn local_addrs() -> HashSet<IpAddr> {
    let mut out = HashSet::new();
    let mut list: *mut libc::ifaddrs = std::ptr::null_mut();
    if unsafe { libc::getifaddrs(&mut list) } != 0 { return out; }
    let mut cur = list;
    while !cur.is_null() {
        let (addr, next) = unsafe { ((*cur).ifa_addr, (*cur).ifa_next) };
        if !addr.is_null() {
            match i32::from(unsafe { (*addr).sa_family }) {
                libc::AF_INET => { out.insert(IpAddr::V4(Ipv4Addr::from(u32::from_be(unsafe { (*addr.cast::<libc::sockaddr_in>()).sin_addr.s_addr })))); }
                libc::AF_INET6 => { out.insert(IpAddr::V6(Ipv6Addr::from(unsafe { (*addr.cast::<libc::sockaddr_in6>()).sin6_addr.s6_addr }))); }
                _ => {}
            }
        }
        cur = next;
    }
    unsafe { libc::freeifaddrs(list); }
    out
}
