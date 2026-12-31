//! The daemon: verdicts, the logs and the traffic ledger.

use super::*;

static STOP: AtomicBool = AtomicBool::new(false);
static RELOAD: AtomicBool = AtomicBool::new(false);
static WAKE_FD: AtomicI32 = AtomicI32::new(-1);

fn poke() {
    let fd = WAKE_FD.load(Ordering::SeqCst);
    if fd >= 0 { unsafe { libc::write(fd, b"x".as_ptr().cast(), 1); } }
}
extern "C" fn on_stop(_: libc::c_int) { STOP.store(true, Ordering::SeqCst); poke(); }
extern "C" fn on_reload(_: libc::c_int) { RELOAD.store(true, Ordering::SeqCst); poke(); }
fn handler(f: extern "C" fn(libc::c_int)) -> libc::sighandler_t { f as *const () as libc::sighandler_t }

fn now_secs() -> u64 { std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs()) }

pub(super) struct Guard {
    pub(super) cfg: Config,
    pub(super) diag: Diag,
    pub(super) wine: HashSet<i32>,                    // pids running a Wine program, as of the last scan
    pub(super) servers: HashSet<i32>,                 // pids running wineserver, as of the last scan
    pub(super) idents: HashMap<i32, (u64, String)>,   // pid → (start time, .exe path)
    pub(super) images: HashMap<i32, (u64, Vec<String>)>,  // pid → (start time, every mapped .exe)
    pub(super) scanned: Instant,
    pub(super) last_pid: String,
    pub(super) logged: HashMap<String, Instant>,      // same program → same destination: one line a minute
    // connection log
    pub(super) pending: Vec<Seen>,                    // new flows not written yet
    pub(super) flushed: Instant,
    pub(super) seen: HashMap<String, Instant>,        // same program ↔ same peer and port: one line a minute
    pub(super) owners: HashMap<u32, i32>,             // socket inode → pid
    pub(super) owners_at: Instant,
    pub(super) hot: Vec<i32>,                         // pids that owned the last logged sockets, searched first
    pub(super) acct: Option<Acct>,                    // traffic accounting, while switched on
    pub(super) acct_error: Option<String>,
    pub(super) nflog: Option<OwnedFd>,                // packets the firewall stopped, while they are being logged
    pub(super) nft_events: Option<OwnedFd>,           // nftables changes: notices our table being removed
}

/// Per-program traffic accounting: the conntrack socket, the connections open now, and the day ledger.
pub(super) struct Acct {
    pub(super) fd: OwnedFd,
    pub(super) open: HashMap<u32, Conn>,              // conntrack id → owner, from NEW until DESTROY
    pub(super) ledger: traffic::Ledger,
    pub(super) dirty: Option<Instant>,                // totals changed and not written yet
    pub(super) on_disk: bool,                         // the ledger was read from or written to its file
    pub(super) lost_logged: Option<Instant>,          // last "events lost" line (at most one a minute)
}

impl Acct {
    pub(super) fn new(fd: OwnedFd) -> Acct {
        Acct { fd, open: HashMap::new(), ledger: traffic::Ledger::load(traffic::FILE), dirty: None, on_disk: Path::new(traffic::FILE).exists(), lost_logged: None }
    }

    /// "clear_traffic" deleted the file: the totals kept here go too, or the next save would bring them back.
    pub(super) fn forget_if_cleared(&mut self, file: &str) {
        if !self.on_disk || Path::new(file).exists() { return; }
        self.ledger = traffic::Ledger::default();
        self.dirty = None;
        self.on_disk = false;
    }
}

pub(super) struct Conn { exe: String, inbound: bool }

/// One new flow waiting for its connection-log line.
pub(super) struct Seen { ts: u64, inbound: bool, f: Flow, host: String, blocked: bool, firewall: bool, open: bool, inode: u32, uid: Option<u32>, pid: i32, exe: String }

/// Group allowed to read the guard's logs (the GUI reads them directly): `wheel`, as in the polkit
/// rules. Without it the logs stay root-only.
fn log_gid() -> Option<u32> {
    static GID: std::sync::OnceLock<Option<u32>> = std::sync::OnceLock::new();
    *GID.get_or_init(|| std::fs::read_to_string("/etc/group").ok()?.lines().find_map(|l| {
        let f: Vec<&str> = l.split(':').collect();
        (f.len() >= 3 && f[0] == "wheel").then(|| f[2].parse().ok()).flatten()
    }))
}

/// Connection history and DNS names of every user: 0640 root:wheel (0600 without a wheel
/// group), never world-readable. Files created 0644 by older versions are tightened on the next write.
fn append_log(file: &str, max: u64, text: &str) {
    use std::os::unix::fs::MetadataExt;
    let _ = std::fs::DirBuilder::new().recursive(true).mode(0o755).create(LOG_DIR);
    if std::fs::metadata(file).is_ok_and(|m| m.len() > max) { let _ = std::fs::rename(file, format!("{file}.1")); }
    if let Ok(mut f) = std::fs::OpenOptions::new().append(true).create(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(file) {
        let gid = log_gid();
        let mode = if gid.is_some() { 0o640 } else { 0o600 };
        if let Ok(m) = f.metadata() {
            if let Some(g) = gid { if m.gid() != g || m.uid() != 0 { unsafe { libc::fchown(f.as_raw_fd(), 0, g); } } }
            if m.mode() & 0o777 != mode { let _ = f.set_permissions(std::fs::Permissions::from_mode(mode)); }
        }
        let _ = f.write_all(text.as_bytes());
    }
}

/// Newest pid the kernel handed out (5th field of /proc/loadavg).
fn newest_pid() -> String {
    std::fs::read_to_string("/proc/loadavg").ok().and_then(|s| s.split_whitespace().nth(4).map(str::to_owned)).unwrap_or_default()
}

impl Guard {
    /// The Wine program a socket counts against, if any: the one holding it. A socket only wineserver
    /// holds (it makes the connection itself, before the program has the descriptor) could be any of
    /// that user's Wine programs: the first that is not whitelisted answers for it.
    fn owner(&mut self, s: &Sock) -> Option<i32> {
        use std::os::unix::fs::MetadataExt;
        let inode = s.inode;
        let has = |p: &i32| socket_inodes(*p).any(|i| i == inode);
        let live = |p: &&i32| exe_of(**p).is_some_and(|e| is_wine_loader(&e));  // pid not recycled
        if let Some(&p) = self.wine.iter().filter(|p| has(p)).find(live) { return Some(p); }
        if self.rescan() {
            if let Some(&p) = self.wine.iter().find(|p| has(p)) { return Some(p); }
        }
        if !self.servers.iter().any(has) { return None; }
        let same_user: Vec<i32> = self.wine.iter().copied()
            .filter(|p| std::fs::metadata(format!("/proc/{p}")).is_ok_and(|m| m.uid() == s.uid)).collect();
        same_user.into_iter().find(|&p| self.offender(p).is_some())
    }

    /// Looks for the running Wine programs again. false: no process was created since the last scan (and it is
    /// fresh), so the sets are complete.
    pub(super) fn rescan(&mut self) -> bool {
        let np = newest_pid();
        let due = np != self.last_pid || np.is_empty() || self.scanned.elapsed() >= Duration::from_millis(250);
        if due {
            let (servers, wine) = pids().filter_map(|p| Some((p, exe_of(p).filter(|e| is_wine_loader(e))?)))
                .partition::<Vec<_>, _>(|(_, e)| is_wine_server(e));
            self.servers = servers.into_iter().map(|(p, _)| p).collect();
            self.wine = wine.into_iter().map(|(p, _)| p).collect();
            self.scanned = Instant::now();
            self.last_pid = np;
            self.idents.retain(|p, _| self.wine.contains(p));
            self.images.retain(|p, _| self.wine.contains(p));
        }
        due
    }

    /// Whether the Wine guard is on and a program it blocks is running.
    fn offender_running(&mut self) -> bool {
        if !self.cfg.guard { return false; }
        self.rescan();
        let pids: Vec<i32> = self.wine.iter().copied().collect();
        pids.into_iter().any(|p| self.offender(p).is_some())
    }

    /// The image that keeps a Wine process from being allowed online, None if it may. Every mapped .exe
    /// must be whitelisted: mapping a whitelisted file next to one's own does not make a program that file.
    fn offender(&mut self, pid: i32) -> Option<String> {
        let start = crate::proc_start_time(pid).unwrap_or(0);
        let cached = self.images.get(&pid).filter(|(s, _)| *s == start).map(|(_, i)| i.clone());
        let images = cached.unwrap_or_else(|| wine_images(pid));
        if images.is_empty() {  // still starting: only its command line can name it
            let id = self.ident(pid);
            return (!self.cfg.whitelisted(&id)).then_some(id);
        }
        let found = images.iter().find(|i| !self.cfg.whitelisted(i)).cloned();
        self.images.insert(pid, (start, images));
        found
    }

    fn ident(&mut self, pid: i32) -> String {
        let start = crate::proc_start_time(pid).unwrap_or(0);
        if let Some((s, id)) = self.idents.get(&pid) { if *s == start { return id.clone(); } }
        let id = wine_ident(pid, &exe_of(pid).unwrap_or_default());
        if id.to_lowercase().ends_with(".exe") { self.idents.insert(pid, (start, id.clone())); }
        id
    }

    /// true = let the packet through.
    pub(super) fn decide(&mut self, pkt: &[u8], hook: u8) -> bool {
        let inbound = hook == HOOK_LOCAL_IN;
        // Only TCP and UDP are queued: one that cannot be read has no known sender.
        let Some(f) = parse_packet(pkt) else { return inbound || !self.cfg.guarding() };
        let guarded = self.cfg.guarding() && !inbound && !(self.cfg.allow_lan && guard_exempt(f.dst));
        let peer = if inbound { f.src } else { f.dst };
        let log = self.cfg.log_conns && !peer.is_multicast() && peer != IpAddr::V4(Ipv4Addr::BROADCAST) && self.pending.len() < 1024;
        if !guarded && !log { return true; }
        let (sock, block) = if guarded && f.proto == UDP {
            let socks = self.diag.udp_senders(&f);
            let hit = socks.iter().find_map(|s| self.block(&f, pkt, s).map(|b| (s.clone(), b)));
            match hit {
                Some((s, b)) => (Some(s), Some(b)),
                // The socket is closed already (send, then close): the sender cannot be known any more.
                None if socks.is_empty() && self.offender_running() => (None, Some((0, String::new()))),
                None => (likely_sender(&socks, &f).cloned(), None),
            }
        } else {
            let sock = if inbound { self.diag.find_local(&f) } else { self.diag.find_socket(&f) };
            let block = if guarded { sock.as_ref().and_then(|s| self.block(&f, pkt, s)) } else { None };
            (sock, block)
        };
        let accept = block.is_none();
        if log {
            let host = if f.proto == UDP && f.dport == 53 && !inbound { pkt.get(f.l4 + 8..).and_then(dns_qname) } else { None };
            let (pid, exe) = block.unwrap_or_default();
            self.pending.push(Seen { ts: now_secs(), inbound, host: host.unwrap_or_default(), blocked: !accept, firewall: false, open: sock.is_some(),
                                     inode: sock.as_ref().map_or(0, |s| s.inode), uid: sock.as_ref().map(|s| s.uid), pid, exe, f });
        }
        accept
    }

    /// Puts our table back if something removed it (`nft flush ruleset`, a restart of the nftables service).
    fn restore_table(&mut self) {
        if nft_read(&["-t", "list", "table", "inet", TABLE]).is_ok() { return; }
        match load_or_degrade(&self.cfg, self.nflog.is_some()) {
            Ok(err) => {
                eprintln!("centurion-netguard: the nftables table was removed by something else; restored");
                write_state(&self.cfg, err.as_deref(), self.acct_error.as_deref());
            }
            Err(e) => {
                eprintln!("centurion-netguard: the nftables table was removed and cannot be restored: {e}");
                write_state(&self.cfg, Some(&e), self.acct_error.as_deref());
            }
        }
    }

    /// A packet the firewall stopped: one blocked line in the connection log, with the program when one is known.
    fn firewall_blocked(&mut self, pkt: &[u8], hook: u8) {
        let Some(f) = parse_packet(pkt) else { return };
        let inbound = hook == HOOK_LOCAL_IN;
        let broadcast = |ip: IpAddr| ip.is_multicast() || ip == IpAddr::V4(Ipv4Addr::BROADCAST);
        if broadcast(f.dst) || self.pending.len() >= 1024 { return; }
        let sock = if inbound { self.diag.find_local(&f) } else { self.diag.find_socket(&f) };
        self.pending.push(Seen { ts: now_secs(), inbound, host: String::new(), blocked: true, firewall: true, open: sock.is_some(),
                                 inode: sock.as_ref().map_or(0, |s| s.inode), uid: sock.as_ref().map(|s| s.uid), pid: 0, exe: String::new(), f });
    }

    /// Some((pid, program)) when the socket belongs to a non-whitelisted Wine program or to a native program on
    /// the block list: cut off and logged.
    fn block(&mut self, f: &Flow, pkt: &[u8], s: &Sock) -> Option<(i32, String)> {
        if s.inode == 0 { return None; }
        let (pid, ident) = self.wine_offender(s).or_else(|| self.app_offender(s))?;
        let killed = self.diag.destroy(s).is_ok();
        self.log(f, pkt, pid, &ident, killed);
        Some((pid, ident))
    }

    fn wine_offender(&mut self, s: &Sock) -> Option<(i32, String)> {
        if !self.cfg.guard { return None; }
        let pid = match self.owner(s) { Some(p) => p, None => self.wine_parent(s)? };
        Some((pid, self.offender(pid)?))
    }

    /// A native program a Wine program started (`start /unix`, a script, curl …) holding the socket: it answers
    /// for its nearest Wine ancestor, or a program that is not whitelisted could reach the network through a
    /// child that is not a Wine binary. (A child that detaches to init escapes this; the guard is not a sandbox.)
    fn wine_parent(&mut self, s: &Sock) -> Option<i32> {
        if self.wine.is_empty() { return None; }  // no Wine program running: nothing to inherit from
        let mut p = self.socket_owner(s)?;
        for _ in 0..32 {
            p = proc_ppid(p)?;
            if p <= 1 { return None; }
            if exe_of(p).is_some_and(|e| is_wine_loader(&e) && !is_wine_server(&e)) { return Some(p); }
        }
        None
    }

    /// The listed native program holding the socket. Wine programs are left to the Wine guard and its whitelist.
    fn app_offender(&mut self, s: &Sock) -> Option<(i32, String)> {
        if self.cfg.apps.is_empty() { return None; }
        let pid = self.socket_owner(s)?;
        let exe = exe_of(pid)?;
        (!is_wine_loader(&exe) && self.cfg.app_blocked(&exe)).then_some((pid, exe))
    }

    /// The process holding one socket, before the verdict: the cached owner if it still holds it, the recent
    /// owners, then only the processes of the socket's user.
    fn socket_owner(&mut self, s: &Sock) -> Option<i32> {
        use std::os::unix::fs::MetadataExt;
        let inode = s.inode;
        let holds = |p: i32| socket_inodes(p).any(|i| i == inode);
        if let Some(&p) = self.owners.get(&inode) { if holds(p) { return Some(p); } }
        let found = self.hot.iter().copied().find(|&p| holds(p))
            .or_else(|| pids().filter(|p| std::fs::metadata(format!("/proc/{p}")).is_ok_and(|m| m.uid() == s.uid)).find(|&p| holds(p)))?;
        if self.owners.len() > 4096 { self.owners.clear(); }
        self.owners.insert(inode, found);
        if !self.hot.contains(&found) {
            if self.hot.len() >= 16 { self.hot.remove(0); }
            self.hot.push(found);
        }
        Some(found)
    }

    /// Guard switched on (or its rules changed): connections that non-whitelisted Wine programs opened
    /// *before* that are established flows the queue rule never sees again, so they used to stay up for
    /// as long as the program kept them. Abort them once here; new ones go through decide().
    fn sweep(&mut self) {
        if !self.cfg.guarding() { return; }
        let Ok(socks) = dump_all(&self.diag) else { return };
        let mut n = 0;
        for s in socks.iter().filter(|s| s.dport != 0 && s.inode != 0 && s.state != 6 && !s.dst.is_loopback() && !s.src.is_loopback()) {
            if self.cfg.allow_lan && guard_exempt(s.dst) { continue; }
            let f = Flow { proto: s.proto, src: s.src, sport: s.sport, dst: s.dst, dport: s.dport, l4: 0 };
            if self.block(&f, &[], s).is_some() { n += 1; }
        }
        if n > 0 { eprintln!("centurion-netguard: {n} connection(s) of blocked programs were already open — closed"); }
    }

    /// Fills `owners` for the wanted socket inodes: recent owners first, then one /proc pass.
    fn find_owners(&mut self, mut want: HashSet<u32>) {
        if self.owners.len() > 4096 || self.owners_at.elapsed() > Duration::from_secs(60) { self.owners.clear(); self.owners_at = Instant::now(); }
        want.retain(|i| !self.owners.contains_key(i));
        for &pid in &self.hot {
            if want.is_empty() { return; }
            for ino in socket_inodes(pid) { if want.remove(&ino) { self.owners.insert(ino, pid); } }
        }
        if want.is_empty() { return; }
        for (ino, pid) in owners_of(&want) {
            self.owners.insert(ino, pid);
            if !self.hot.contains(&pid) {
                if self.hot.len() >= 16 { self.hot.remove(0); }
                self.hot.push(pid);
            }
        }
    }

    fn program(&mut self, pid: i32, names: &mut HashMap<i32, String>) -> String {
        if let Some(x) = names.get(&pid) { return x.clone(); }
        let x = exe_of(pid).unwrap_or_default();
        let x = if is_wine_loader(&x) { self.ident(pid) } else if x.is_empty() { comm(pid) } else { x };
        names.insert(pid, x.clone());
        x
    }

    /// The connections that are already open when logging is switched on: one
    /// sock_diag dump, written as `existing` lines. A TCP socket on a port this
    /// machine listens on counts as inbound.
    fn snapshot(&mut self) {
        let Ok(socks) = dump_all(&self.diag) else { return };
        let listen: HashSet<u16> = socks.iter().filter(|s| s.proto == TCP && s.state == TCP_LISTEN).map(|s| s.sport).collect();
        let live: Vec<&Sock> = socks.iter().filter(|s| s.dport != 0 && s.state != 6 && !s.dst.is_loopback() && !s.src.is_loopback()
                                                       && !s.dst.is_multicast() && s.dst != IpAddr::V4(Ipv4Addr::BROADCAST)).collect();
        self.find_owners(live.iter().map(|s| s.inode).filter(|&i| i != 0).collect());
        let (ts, mut names, mut out) = (now_secs(), HashMap::new(), String::new());
        for s in live {
            let pid = self.owners.get(&s.inode).copied().unwrap_or(0);
            let exe = if pid == 0 { String::new() } else { self.program(pid, &mut names) };
            let proto = if s.proto == TCP { "tcp" } else { "udp" };
            let inbound = s.proto == TCP && listen.contains(&s.sport);
            let dir = if inbound { "in" } else { "out" };
            let key = format!("{dir}|{proto}|{}|{}|{exe}|{:?}|", s.dst, if inbound { s.sport } else { s.dport }, Some(s.uid));
            if self.seen.insert(key, Instant::now()).is_some() { continue; }
            out += &json!({"ts": ts, "dir": dir, "proto": proto, "remote": s.dst.to_string(), "rport": s.dport, "lport": s.sport,
                           "pid": pid, "uid": s.uid, "exe": exe, "host": "", "blocked": false, "open": true, "existing": true}).to_string();
            out.push('\n');
        }
        if !out.is_empty() { append_log(CONN_LOG, CONN_LOG_MAX, &out); }
    }

    /// Starts or stops traffic accounting to match the configuration.
    fn sync_acct(&mut self) -> Result<(), String> {
        if !self.cfg.traffic {
            self.acct_save();
            self.acct = None;
            return Ok(());
        }
        if self.acct.is_some() { return Ok(()); }
        enable_ct_accounting()?;
        let fd = ct_open().map_err(|e| format!("traffic accounting: conntrack events unavailable: {e} (kernel: NF_CT_NETLINK)"))?;
        self.acct = Some(Acct::new(fd));
        Ok(())
    }

    /// Reads the conntrack events queued so far. A new connection is tied to its owner now, while its socket
    /// exists; a connection that ended is counted under the program it was tied to.
    fn acct_read(&mut self) {
        let mut evs = Vec::new();
        {
            let Some(a) = self.acct.as_mut() else { return };
            let mut buf = vec![0u8; 32768];
            for _ in 0..64 {
                let n = match nl_recv(&a.fd, &mut buf, libc::MSG_DONTWAIT) {
                    Ok(n) => n,
                    // The kernel dropped events because the socket buffer was full (a burst of connections):
                    // those connections are not counted. Said in the daemon log, then reading goes on.
                    Err(e) if e.raw_os_error() == Some(libc::ENOBUFS) => {
                        if a.lost_logged.map_or(true, |t| t.elapsed() >= Duration::from_secs(60)) {
                            eprintln!("centurion-netguard: traffic accounting: conntrack events lost (receive buffer full); some connections are not counted");
                            a.lost_logged = Some(Instant::now());
                        }
                        continue;
                    }
                    Err(_) => break,
                };
                nl_each(&buf[..n], |ty, p| if let Some(ev) = traffic::parse_ct(ty, p) { evs.push(ev) });
            }
        }
        let (mut fresh, mut ended) = (Vec::new(), Vec::new());
        let local = if evs.iter().any(|e| !e.delete) { local_addrs() } else { HashSet::new() };
        for ev in evs {
            if ev.delete { ended.push(ev); continue; }
            let f = Flow { proto: ev.proto, src: ev.src, sport: ev.sport, dst: ev.dst, dport: ev.dport, l4: 0 };
            // The addresses say the direction; a socket lookup alone can hit a local socket that merely has the peer's port number.
            match (local.contains(&ev.src), local.contains(&ev.dst)) {
                (true, false) => if let Some(s) = self.diag.find_socket(&f) { fresh.push((ev.id, false, s.inode)); },
                (false, true) => if let Some(s) = self.diag.find_local(&f) { fresh.push((ev.id, true, s.inode)); },
                _ => {}  // within this machine, or forwarded: not traffic of a program with the network
            }
        }
        self.find_owners(fresh.iter().map(|x| x.2).filter(|&i| i != 0).collect());
        let mut names = HashMap::new();
        let mut opened = Vec::with_capacity(fresh.len());
        for (id, inbound, inode) in fresh {
            let pid = self.owners.get(&inode).copied().unwrap_or(0);
            let exe = if pid == 0 { traffic::UNKNOWN.to_owned() } else { self.program(pid, &mut names) };
            opened.push((id, Conn { exe, inbound }));
        }
        let Some(a) = self.acct.as_mut() else { return };
        if a.open.len() > 16384 { a.open.clear(); }
        a.open.extend(opened);
        for ev in ended {
            let Some(c) = a.open.remove(&ev.id) else { continue };
            let (tx, rx) = if c.inbound { (ev.reply_bytes, ev.orig_bytes) } else { (ev.orig_bytes, ev.reply_bytes) };
            a.ledger.add(&traffic::local_day(now_secs()), &c.exe, tx, rx);
            a.dirty.get_or_insert_with(Instant::now);
        }
    }

    fn acct_save(&mut self) {
        let gid = log_gid();
        let Some(a) = self.acct.as_mut() else { return };
        a.forget_if_cleared(traffic::FILE);
        a.dirty = None;
        match a.ledger.save(gid) {
            Ok(()) => a.on_disk = true,
            Err(e) => eprintln!("centurion-netguard: traffic totals not saved: {e}"),
        }
    }

    /// Writes the pending connection-log lines (runs after the verdicts went out).
    fn flush(&mut self) {
        self.flushed = Instant::now();
        let batch = std::mem::take(&mut self.pending);
        self.find_owners(batch.iter().filter(|e| e.pid == 0 && e.inode != 0).map(|e| e.inode).collect());
        if self.seen.len() > 8192 { self.seen.clear(); }
        let mut names: HashMap<i32, String> = HashMap::new();
        let mut out = String::new();
        for e in batch {
            let pid = if e.pid != 0 { e.pid } else { self.owners.get(&e.inode).copied().unwrap_or(0) };
            let exe = if !e.exe.is_empty() || pid == 0 { e.exe } else { self.program(pid, &mut names) };
            let proto = if e.f.proto == TCP { "tcp" } else { "udp" };
            let (dir, remote, rport, lport) = if e.inbound { ("in", e.f.src, e.f.sport, e.f.dport) } else { ("out", e.f.dst, e.f.dport, e.f.sport) };
            let key = format!("{dir}|{proto}|{remote}|{}|{exe}|{:?}|{}|{}", if e.inbound { lport } else { rport }, e.uid, e.host, e.firewall);
            if self.seen.get(&key).is_some_and(|t| t.elapsed() < Duration::from_secs(60)) { continue; }
            self.seen.insert(key, Instant::now());
            let mut line = json!({"ts": e.ts, "dir": dir, "proto": proto, "remote": remote.to_string(), "rport": rport, "lport": lport,
                                  "pid": pid, "uid": e.uid, "exe": exe, "host": e.host, "blocked": e.blocked, "open": e.open});
            if e.firewall { line["by"] = json!("firewall"); }
            out += &line.to_string();
            out.push('\n');
        }
        if !out.is_empty() { append_log(CONN_LOG, CONN_LOG_MAX, &out); }
    }

    pub(super) fn log(&mut self, f: &Flow, pkt: &[u8], pid: i32, ident: &str, killed: bool) {
        let proto = if f.proto == TCP { "tcp" } else { "udp" };
        let key = format!("{ident}|{proto}|{}|{}", f.dst, f.dport);
        if self.logged.get(&key).is_some_and(|t| t.elapsed() < Duration::from_secs(60)) { return; }
        if self.logged.len() > 4096 { self.logged.clear(); }
        self.logged.insert(key, Instant::now());
        let host = if f.proto == UDP && f.dport == 53 { pkt.get(f.l4 + 8..).and_then(dns_qname) } else { None };
        let line = json!({"ts": now_secs(), "proto": proto, "dst": f.dst.to_string(), "dport": f.dport, "pid": pid,
                          "exe": ident, "host": host.unwrap_or_default(), "killed": killed});
        if cfg!(test) { return; }  // never the real log
        append_log(LOG_FILE, LOG_MAX, &format!("{line}\n"));
    }
}

/// Notifications of nftables changes.
fn nft_events_open() -> io::Result<OwnedFd> {
    let raw = unsafe { libc::socket(libc::AF_NETLINK, libc::SOCK_RAW | libc::SOCK_CLOEXEC, NETLINK_NETFILTER) };
    if raw < 0 { return Err(io::Error::last_os_error()); }
    let fd = unsafe { OwnedFd::from_raw_fd(raw) };
    let mut sa: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
    sa.nl_family = libc::AF_NETLINK as libc::sa_family_t;
    sa.nl_groups = 1 << (NFNLGRP_NFTABLES - 1);
    let r = unsafe { libc::bind(raw, &sa as *const _ as *const libc::sockaddr, std::mem::size_of::<libc::sockaddr_nl>() as libc::socklen_t) };
    if r < 0 { return Err(io::Error::last_os_error()); }
    Ok(fd)
}

/// Was this nftables notification the deletion of our table?
pub(super) fn is_our_table_deleted(ty: u16, p: &[u8]) -> bool {
    if ty != NFT_MSG_DELTABLE || p.first() != Some(&NFPROTO_INET) { return false; }
    let mut a = p.get(4..).unwrap_or(&[]);
    while a.len() >= 4 {
        let len = usize::from(u16::from_ne_bytes([a[0], a[1]]));
        if len < 4 || len > a.len() { break; }
        if u16::from_ne_bytes([a[2], a[3]]) & 0x3fff == NFTA_TABLE_NAME { return a[4..len].strip_suffix(&[0]) == Some(TABLE.as_bytes()); }
        a = &a[((len + 3) & !3).min(a.len())..];
    }
    false
}

/// Loads the table. Firewall rules this kernel refuses must not take the blacklist down with them:
/// Ok(Some(reason)) means the table is in place without the firewall.
fn load_or_degrade(cfg: &Config, log_blocked: bool) -> Result<Option<String>, String> {
    let Err(e) = nft_load(cfg, log_blocked) else { return Ok(None) };
    let without = Config { fw: Firewall { enabled: false, ..cfg.fw.clone() }, ..cfg.clone() };
    if !cfg.fw.active() || nft_run(&nft_script(&without)).is_err() { return Err(e); }
    eprintln!("centurion-netguard: firewall NOT applied: {e}");
    Ok(Some(format!("firewall not applied: {e}")))
}

pub(super) fn wants_nflog(cfg: &Config) -> bool { cfg.log_conns && cfg.fw.active() }

fn open_nflog() -> Option<OwnedFd> {
    nflog_open().map_err(|e| eprintln!("centurion-netguard: blocked packets are not logged: {e} (kernel: NETFILTER_NETLINK_LOG)")).ok()
}

/// Conntrack events for new and destroyed connections (ctnetlink multicast groups).
fn ct_open() -> io::Result<OwnedFd> {
    let raw = unsafe { libc::socket(libc::AF_NETLINK, libc::SOCK_RAW | libc::SOCK_CLOEXEC, NETLINK_NETFILTER) };
    if raw < 0 { return Err(io::Error::last_os_error()); }
    let fd = unsafe { OwnedFd::from_raw_fd(raw) };
    let mut sa: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
    sa.nl_family = libc::AF_NETLINK as libc::sa_family_t;
    sa.nl_groups = (1 << (NFNLGRP_CONNTRACK_NEW - 1)) | (1 << (NFNLGRP_CONNTRACK_DESTROY - 1));
    let r = unsafe { libc::bind(raw, &sa as *const _ as *const libc::sockaddr, std::mem::size_of::<libc::sockaddr_nl>() as libc::socklen_t) };
    if r < 0 { return Err(io::Error::last_os_error()); }
    // A larger receive buffer than the default (~200 KiB) so a burst of connections does not overflow it
    // (ENOBUFS, events lost). The daemon is root: FORCE goes past net.core.rmem_max.
    let size: libc::c_int = 4 << 20;
    unsafe { libc::setsockopt(raw, libc::SOL_SOCKET, libc::SO_RCVBUFFORCE, &size as *const _ as *const libc::c_void, 4); }
    Ok(fd)
}

/// Byte counters per connection need nf_conntrack_acct, which is off by default. Switched on once, and logged.
fn enable_ct_accounting() -> Result<(), String> {
    let cur = std::fs::read_to_string(NF_ACCT_SYSCTL).map_err(|e| format!("{NF_ACCT_SYSCTL}: {e} (kernel: NF_CONNTRACK)"))?;
    if cur.trim() == "1" { return Ok(()); }
    std::fs::write(NF_ACCT_SYSCTL, b"1\n").map_err(|e| format!("{NF_ACCT_SYSCTL}: {e}"))?;
    crate::wlog::log("sysctl", "net.netfilter.nf_conntrack_acct <- 1 (per-program traffic accounting)");
    Ok(())
}

/// Takes the daemon lock and records our pid; None if another daemon holds it.
fn lock_daemon() -> Option<std::fs::File> {
    crate::secure_dir(RUN_DIR).ok()?;
    let mut f = std::fs::OpenOptions::new().read(true).write(true).create(true).mode(0o644)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(LOCK_FILE).ok()?;
    if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 { return None; }
    f.set_len(0).ok()?;
    f.write_all(format!("{}\n", std::process::id()).as_bytes()).ok()?;
    Some(f)
}

/// Pid of the running daemon (its lock is held), readable by any user.
pub fn daemon_pid() -> Option<i32> {
    let mut f = std::fs::OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(LOCK_FILE).ok()?;
    if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_SH | libc::LOCK_NB) } == 0 { return None; }  // nobody holds it
    let mut s = String::new();
    f.read_to_string(&mut s).ok()?;
    s.trim().parse().ok().filter(|&p| p > 1)
}

/// What the running daemon really enforces, for `status`: the helper and the GUI
/// compare it with the saved configuration (an older daemon writes nothing here).
pub(super) fn state_json(cfg: &Config, error: Option<&str>, acct_error: Option<&str>) -> Value {
    json!({"guard": cfg.guard, "allow_lan": cfg.allow_lan, "log_conns": cfg.log_conns, "traffic": cfg.traffic,
           "firewall": cfg.fw.to_json(), "revision": cfg.revision(), "error": error, "accounting_error": acct_error})
}

fn write_state(cfg: &Config, error: Option<&str>, acct_error: Option<&str>) {
    persist_state(&state_json(cfg, error, acct_error));
}

fn persist_state(state: &Value) {
    let _ = crate::write_root_file(STATE_FILE, state.to_string().as_bytes());
}

pub(super) fn applied() -> Value {
    crate::read_root_file(STATE_FILE, 65536).and_then(|s| serde_json::from_str(&s).ok()).unwrap_or(Value::Null)
}

#[derive(Debug, PartialEq, Eq)]
pub(super) enum ReloadState { Applied, Failed, Pending }

pub(super) fn reload_state(revision: &str, a: &Value) -> ReloadState {
    if a["revision"] != revision {
        ReloadState::Pending
    } else if a["error"].is_string() {
        ReloadState::Failed
    } else {
        ReloadState::Applied
    }
}

pub fn run_daemon() -> i32 {
    if unsafe { libc::geteuid() } != 0 { eprintln!("centurion-netguard: the daemon must run as root"); return 1; }
    let Some(_lock) = lock_daemon() else { eprintln!("centurion-netguard: already running (or {LOCK_FILE} is not usable)"); return 1; };
    let mut pipe = [-1 as libc::c_int; 2];
    if unsafe { libc::pipe2(pipe.as_mut_ptr(), libc::O_CLOEXEC | libc::O_NONBLOCK) } != 0 { return 1; }
    WAKE_FD.store(pipe[1], Ordering::SeqCst);
    unsafe {
        libc::signal(libc::SIGTERM, handler(on_stop));
        libc::signal(libc::SIGINT, handler(on_stop));
        libc::signal(libc::SIGHUP, handler(on_reload));
    }
    let mut start_error = None;
    let cfg = Config::load().unwrap_or_else(|e| {
        eprintln!("centurion-netguard: {e}; new incoming connections are blocked until this is fixed");
        start_error = Some(format!("{e} (new incoming connections are blocked until this is fixed)"));
        Config::safe_mode()
    });
    let diag = match Diag::open().and_then(|d| d.dump(AF_INET, TCP, !0, 1).map(|_| d)) {
        Ok(d) => d,
        Err(e) => { eprintln!("centurion-netguard: sock_diag unavailable: {e} (kernel: INET_DIAG, INET_TCP_DIAG, INET_UDP_DIAG)"); return 1; }
    };
    // Preserve the old rules if binding the queue fails. Once open, nft_load
    // replaces the table as a single nftables transaction (no unguarded gap).
    let queue = match Queue::open() {
        Ok(q) => q,
        Err(e) => { eprintln!("centurion-netguard: cannot bind NFQUEUE {QUEUE_NUM}: {e} (kernel: NETFILTER_NETLINK_QUEUE)"); return 1; }
    };
    queue.fail_open(!cfg.guarding());
    let _ = std::fs::remove_file(STATE_FILE);
    let nflog = if wants_nflog(&cfg) { open_nflog() } else { None };
    match load_or_degrade(&cfg, nflog.is_some()) {
        Ok(e) => start_error = start_error.or(e),
        Err(e) => {
            eprintln!("centurion-netguard: {e} (kernel: NF_TABLES, NF_TABLES_INET, NFT_QUEUE, NFT_CT, NF_CONNTRACK)");
            return 1;
        }
    }
    eprintln!("centurion-netguard: started (guard {}, connection log {}, firewall {}, {} blacklisted, {} whitelisted)",
              if cfg.guard { "on" } else { "off" }, if cfg.log_conns { "on" } else { "off" }, if cfg.fw.active() { "on" } else { "off" },
              cfg.blacklist.len(), cfg.whitelist.len());
    let nft_events = nft_events_open().map_err(|e| eprintln!("centurion-netguard: a removed table will not be noticed: {e}")).ok();
    let mut g = Guard { cfg, diag, wine: HashSet::new(), servers: HashSet::new(), idents: HashMap::new(), images: HashMap::new(), scanned: Instant::now(),
                        last_pid: String::new(), logged: HashMap::new(), pending: Vec::new(), flushed: Instant::now(),
                        seen: HashMap::new(), owners: HashMap::new(), owners_at: Instant::now(), hot: Vec::new(),
                        acct: None, acct_error: None, nflog, nft_events };
    g.acct_error = g.sync_acct().err();
    if let Some(e) = &g.acct_error { eprintln!("centurion-netguard: {e}"); }
    write_state(&g.cfg, start_error.as_deref(), g.acct_error.as_deref());
    if g.cfg.log_conns { g.snapshot(); }
    g.sweep();
    let mut buf = [0u8; 8192];
    while !STOP.load(Ordering::SeqCst) {
        if RELOAD.swap(false, Ordering::SeqCst) {
            if let Some(a) = g.acct.as_mut() { a.forget_if_cleared(traffic::FILE); }
            match Config::load() {
                Ok(c) => {
                    let was_logging = g.cfg.log_conns;
                    // Prepare sockets while the old policy remains active. Only
                    // publish cfg after the atomic nft transaction has succeeded.
                    let new_nflog = if wants_nflog(&c) && g.nflog.is_none() {
                        open_nflog()
                    } else { None };
                    let log_blocked = wants_nflog(&c) && (g.nflog.is_some() || new_nflog.is_some());
                    // As at start: accounting that cannot start is reported, it does not hold the rules back.
                    let (new_acct, acct_error) = if c.traffic && g.acct.is_none() {
                        match enable_ct_accounting().and_then(|_| ct_open().map_err(|e| format!(
                            "traffic accounting: conntrack events unavailable: {e} (kernel: NF_CT_NETLINK)"))) {
                            Ok(fd) => (Some(Acct::new(fd)), None),
                            Err(e) => (None, Some(e)),
                        }
                    } else { (None, None) };
                    // Strict before the new rules, relaxed only after them.
                    if c.guarding() { queue.fail_open(false); }
                    match nft_load(&c, log_blocked) {
                        Ok(()) => {
                            if !c.traffic { g.acct_save(); g.acct = None; }
                            else if let Some(a) = new_acct { g.acct = Some(a); }
                            g.cfg = c;
                            if !wants_nflog(&g.cfg) { g.nflog = None; }
                            else if let Some(fd) = new_nflog { g.nflog = Some(fd); }
                            if let Some(e) = &acct_error { eprintln!("centurion-netguard: {e}"); }
                            g.acct_error = acct_error;
                            write_state(&g.cfg, None, g.acct_error.as_deref());
                            eprintln!("centurion-netguard: configuration reloaded");
                            if g.cfg.log_conns && !was_logging { g.snapshot(); }
                            g.sweep();  // guard switched on, or a program left the whitelist
                        }
                        Err(e) => {
                            // The previous sockets and policy remain installed.
                            eprintln!("centurion-netguard: reload failed, old rules retained: {e}");
                            let mut state = state_json(&g.cfg, Some(&format!("reload failed (old rules retained): {e}")), g.acct_error.as_deref());
                            state["revision"] = json!(c.revision());
                            persist_state(&state);
                        }
                    }
                    queue.fail_open(!g.cfg.guarding());
                }
                Err(e) => {
                    eprintln!("centurion-netguard: reload failed, keeping the old rules: {e}");
                    write_state(&g.cfg, Some(&format!("reload failed (old rules retained): {e}")), g.acct_error.as_deref());
                }
            }
        }
        // Pending log lines and traffic totals wake the loop when their batch window ends; otherwise it sleeps
        // until a packet, a conntrack event or a signal.
        let mut wait = if g.pending.is_empty() { None } else { Some(FLUSH_GAP.saturating_sub(g.flushed.elapsed())) };
        if let Some(d) = g.acct.as_ref().and_then(|a| a.dirty) {
            let left = TRAFFIC_FLUSH.saturating_sub(d.elapsed());
            wait = Some(wait.map_or(left, |w| w.min(left)));
        }
        let wait = wait.map_or(-1, |d| d.as_millis() as libc::c_int);
        let ct_fd = g.acct.as_ref().map_or(-1, |a| a.fd.as_raw_fd());  // a negative fd is ignored by poll
        let log_fd = g.nflog.as_ref().map_or(-1, |f| f.as_raw_fd());
        let event_fd = g.nft_events.as_ref().map_or(-1, |f| f.as_raw_fd());
        let mut fds = [libc::pollfd { fd: queue.fd.as_raw_fd(), events: libc::POLLIN, revents: 0 },
                       libc::pollfd { fd: pipe[0], events: libc::POLLIN, revents: 0 },
                       libc::pollfd { fd: ct_fd, events: libc::POLLIN, revents: 0 },
                       libc::pollfd { fd: log_fd, events: libc::POLLIN, revents: 0 },
                       libc::pollfd { fd: event_fd, events: libc::POLLIN, revents: 0 }];
        if unsafe { libc::poll(fds.as_mut_ptr(), 5, wait) } < 0 { continue; }  // EINTR: flags are checked above
        if fds[1].revents != 0 { let mut b = [0u8; 64]; unsafe { libc::read(pipe[0], b.as_mut_ptr().cast(), b.len()); } }
        if fds[0].revents != 0 {
            for _ in 0..64 {  // then back to poll, so a flood cannot starve SIGTERM/SIGHUP
                let Ok(n) = nl_recv(&queue.fd, &mut buf, libc::MSG_DONTWAIT) else { break };
                let mut pkts: Vec<(u32, bool)> = Vec::new();
                nl_each(&buf[..n], |ty, p| if ty == NFQ_PACKET {
                    if let Some((id, hook, payload)) = queued_packet(p) { pkts.push((id, g.decide(payload, hook))); }
                });
                for (id, accept) in pkts { queue.verdict(id, accept); }
            }
        }
        if fds[2].revents != 0 { g.acct_read(); }
        if fds[3].revents != 0 {
            for _ in 0..64 {
                let Some(Ok(n)) = g.nflog.as_ref().map(|f| nl_recv(f, &mut buf, libc::MSG_DONTWAIT)) else { break };
                nflog_each(&buf[..n], |hook, payload| g.firewall_blocked(payload, hook));
            }
        }
        if fds[4].revents != 0 {
            let mut removed = false;
            while let Some(r) = g.nft_events.as_ref().map(|f| nl_recv(f, &mut buf, libc::MSG_DONTWAIT)) {
                match r {
                    Ok(n) => nl_each(&buf[..n.min(buf.len())], |ty, p| removed |= is_our_table_deleted(ty, p)),
                    Err(e) if e.raw_os_error() == Some(libc::ENOBUFS) => removed = true,  // notices were lost: look
                    Err(_) => break,
                }
            }
            if removed { g.restore_table(); }
        }
        if !g.pending.is_empty() && g.flushed.elapsed() >= FLUSH_GAP { g.flush(); }
        if g.acct.as_ref().and_then(|a| a.dirty).is_some_and(|d| d.elapsed() >= TRAFFIC_FLUSH) { g.acct_save(); }
    }
    g.acct_save();
    nft_remove();
    let _ = std::fs::remove_file(STATE_FILE);
    eprintln!("centurion-netguard: stopped");
    0
}
