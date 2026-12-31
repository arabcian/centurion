//! Netlink messages, and the sockets the kernel lists (sock_diag).

use super::*;

pub(super) const NLM_F_REQUEST: u16 = 1;
pub(super) const NLM_F_ACK: u16 = 4;
pub(super) const NLM_F_DUMP: u16 = 0x300;
pub(super) const NLMSG_ERROR: u16 = 2;
pub(super) const NLMSG_DONE: u16 = 3;

pub(super) fn nl_open(proto: libc::c_int) -> io::Result<OwnedFd> {
    let raw = unsafe { libc::socket(libc::AF_NETLINK, libc::SOCK_RAW | libc::SOCK_CLOEXEC, proto) };
    if raw < 0 { return Err(io::Error::last_os_error()); }
    let fd = unsafe { OwnedFd::from_raw_fd(raw) };
    let mut sa: libc::sockaddr_nl = unsafe { std::mem::zeroed() };
    sa.nl_family = libc::AF_NETLINK as libc::sa_family_t;
    let r = unsafe { libc::bind(raw, &sa as *const _ as *const libc::sockaddr, std::mem::size_of::<libc::sockaddr_nl>() as libc::socklen_t) };
    if r < 0 { return Err(io::Error::last_os_error()); }
    Ok(fd)
}

pub(super) fn nl_msg(ty: u16, flags: u16, body: &[u8]) -> Vec<u8> {
    let mut m = Vec::with_capacity(16 + body.len() + 3);
    m.extend_from_slice(&((16 + body.len()) as u32).to_ne_bytes());
    m.extend_from_slice(&ty.to_ne_bytes());
    m.extend_from_slice(&flags.to_ne_bytes());
    m.extend_from_slice(&[0u8; 8]);  // seq, pid
    m.extend_from_slice(body);
    while m.len() % 4 != 0 { m.push(0); }
    m
}

pub(crate) fn nl_attr(out: &mut Vec<u8>, ty: u16, data: &[u8]) {
    out.extend_from_slice(&((4 + data.len()) as u16).to_ne_bytes());
    out.extend_from_slice(&ty.to_ne_bytes());
    out.extend_from_slice(data);
    while out.len() % 4 != 0 { out.push(0); }
}

pub(super) fn nl_send(fd: &OwnedFd, msg: &[u8]) -> io::Result<()> {
    loop {
        let n = unsafe { libc::send(fd.as_raw_fd(), msg.as_ptr().cast(), msg.len(), 0) };
        if n >= 0 { return Ok(()); }
        let e = io::Error::last_os_error();
        if e.kind() != io::ErrorKind::Interrupted { return Err(e); }
    }
}

pub(super) fn nl_recv(fd: &OwnedFd, buf: &mut [u8], flags: libc::c_int) -> io::Result<usize> {
    let n = unsafe { libc::recv(fd.as_raw_fd(), buf.as_mut_ptr().cast(), buf.len(), flags) };
    if n < 0 { Err(io::Error::last_os_error()) } else { Ok(n as usize) }
}

/// Calls `f(type, payload)` for every netlink message in one datagram.
pub(super) fn nl_each(mut buf: &[u8], mut f: impl FnMut(u16, &[u8])) {
    while buf.len() >= 16 {
        let len = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
        if len < 16 || len > buf.len() { break; }
        f(u16::from_ne_bytes([buf[4], buf[5]]), &buf[16..len]);
        buf = &buf[((len + 3) & !3).min(buf.len())..];
    }
}

/// errno of an NLMSG_ERROR payload (0 = plain ACK).
pub(super) fn nl_errno(p: &[u8]) -> i32 { if p.len() >= 4 { -i32::from_ne_bytes([p[0], p[1], p[2], p[3]]) } else { libc::EIO } }

// ── sock_diag ──────────────────────────────────────────────────────────────

const SOCK_DIAG_BY_FAMILY: u16 = 20;
pub(super) const SOCK_DESTROY: u16 = 21;
pub(super) const TCP_LISTEN: u8 = 10;

#[derive(Clone, Debug)]
pub struct Sock {
    pub family: u8,
    pub proto: u8,
    pub state: u8,
    pub src: IpAddr,
    pub sport: u16,
    pub dst: IpAddr,
    pub dport: u16,
    pub uid: u32,
    pub inode: u32,
    pub(super) id: [u8; 48],  // inet_diag_sockid as the kernel reported it (with cookie), for SOCK_DESTROY
}

pub(super) fn ip_of(family: u8, b: &[u8]) -> IpAddr {
    if family == AF_INET { IpAddr::V4(Ipv4Addr::new(b[0], b[1], b[2], b[3])) }
    else { let mut a = [0u8; 16]; a.copy_from_slice(&b[..16]); unmap(IpAddr::V6(Ipv6Addr::from(a))) }
}

/// struct inet_diag_msg (72 bytes) → Sock.
pub(super) fn parse_sock(p: &[u8], proto: u8) -> Option<Sock> {
    if p.len() < 72 || (p[0] != AF_INET && p[0] != AF_INET6) { return None; }
    let mut id = [0u8; 48];
    id.copy_from_slice(&p[4..52]);
    Some(Sock {
        family: p[0], proto, state: p[1],
        sport: u16::from_be_bytes([id[0], id[1]]), dport: u16::from_be_bytes([id[2], id[3]]),
        src: ip_of(p[0], &id[4..20]), dst: ip_of(p[0], &id[20..36]),
        uid: u32::from_ne_bytes([p[64], p[65], p[66], p[67]]),
        inode: u32::from_ne_bytes([p[68], p[69], p[70], p[71]]),
        id,
    })
}

fn put_ip(dst: &mut [u8], ip: IpAddr) {
    match ip { IpAddr::V4(v) => dst[..4].copy_from_slice(&v.octets()), IpAddr::V6(v) => dst[..16].copy_from_slice(&v.octets()) }
}

pub struct Diag { pub(super) fd: OwnedFd, seq: std::cell::Cell<u32> }

/// Sequence number of the first message in a datagram (all messages of one reply carry the request's).
fn dgram_seq(buf: &[u8]) -> Option<u32> { buf.get(8..12).map(|b| u32::from_ne_bytes([b[0], b[1], b[2], b[3]])) }

impl Diag {
    pub fn open() -> io::Result<Diag> {
        let fd = nl_open(libc::NETLINK_SOCK_DIAG)?;
        // A lost reply must never hang the daemon with a packet waiting for its verdict.
        let tv = libc::timeval { tv_sec: 1, tv_usec: 0 };
        unsafe { libc::setsockopt(fd.as_raw_fd(), libc::SOL_SOCKET, libc::SO_RCVTIMEO, &tv as *const _ as *const libc::c_void,
                                  std::mem::size_of::<libc::timeval>() as libc::socklen_t); }
        Ok(Diag { fd, seq: std::cell::Cell::new(0) })
    }

    /// Next datagram that answers request `seq`. A reply that arrives after its request timed out
    /// used to be read as the answer to the *next* query (wrong socket → wrong owner → wrong verdict):
    /// replies are matched by sequence number now and anything else is dropped.
    fn recv_for(&self, seq: u32, buf: &mut [u8]) -> io::Result<usize> {
        for _ in 0..64 {
            let n = nl_recv(&self.fd, buf, 0)?;
            if dgram_seq(&buf[..n]) == Some(seq) { return Ok(n); }
        }
        Err(io::Error::from_raw_os_error(libc::EIO))
    }

    /// struct inet_diag_req_v2.
    /// Returns the request's sequence number.
    fn request(&self, ty: u16, flags: u16, family: u8, proto: u8, states: u32, id: &[u8; 48]) -> io::Result<u32> {
        // Whatever is still queued belongs to an earlier request: drop it before asking again.
        let mut junk = [0u8; 4096];
        for _ in 0..256 { if nl_recv(&self.fd, &mut junk, libc::MSG_DONTWAIT | libc::MSG_TRUNC).is_err() { break; } }
        let seq = self.seq.get().wrapping_add(1).max(1);
        self.seq.set(seq);
        let mut b = Vec::with_capacity(56);
        b.extend_from_slice(&[family, proto, 0, 0]);
        b.extend_from_slice(&states.to_ne_bytes());
        b.extend_from_slice(id);
        let mut m = nl_msg(ty, NLM_F_REQUEST | flags, &b);
        m[8..12].copy_from_slice(&seq.to_ne_bytes());
        nl_send(&self.fd, &m)?;
        Ok(seq)
    }

    /// All sockets of one family/protocol; `sport` != 0 filters by local port in the kernel.
    pub fn dump(&self, family: u8, proto: u8, states: u32, sport: u16) -> io::Result<Vec<Sock>> {
        let mut id = [0u8; 48];
        id[0..2].copy_from_slice(&sport.to_be_bytes());
        let seq = self.request(SOCK_DIAG_BY_FAMILY, NLM_F_DUMP, family, proto, states, &id)?;
        let mut out = Vec::new();
        let mut buf = [0u8; 32768];
        loop {
            let n = self.recv_for(seq, &mut buf)?;
            let (mut done, mut err) = (false, 0);
            nl_each(&buf[..n], |ty, p| match ty {
                NLMSG_DONE => done = true,
                NLMSG_ERROR => { err = nl_errno(p); done = true; }
                SOCK_DIAG_BY_FAMILY => out.extend(parse_sock(p, proto)),
                _ => {}
            });
            if err != 0 { return Err(io::Error::from_raw_os_error(err)); }
            if done { return Ok(out); }
        }
    }

    /// One TCP socket by its 4-tuple (hash lookup in the kernel, no dump).
    fn exact_tcp(&self, family: u8, local: (IpAddr, u16), remote: (IpAddr, u16)) -> Option<Sock> {
        let mut id = [0u8; 48];
        id[0..2].copy_from_slice(&local.1.to_be_bytes());
        id[2..4].copy_from_slice(&remote.1.to_be_bytes());
        put_ip(&mut id[4..20], local.0);
        put_ip(&mut id[20..36], remote.0);
        id[40..48].fill(0xff);  // INET_DIAG_NOCOOKIE
        let seq = self.request(SOCK_DIAG_BY_FAMILY, 0, family, TCP, !0, &id).ok()?;
        let mut buf = [0u8; 4096];
        let n = self.recv_for(seq, &mut buf).ok()?;
        let mut found = None;
        nl_each(&buf[..n], |ty, p| if ty == SOCK_DIAG_BY_FAMILY { found = parse_sock(p, TCP); });
        found
    }

    /// Every UDP socket bound to the port an outgoing packet came from. Several programs can share a port
    /// (SO_REUSEADDR, SO_REUSEPORT, one of them per address family) and the packet does not say which one sent
    /// it: any of them can, whatever it is connected to.
    pub(super) fn udp_senders(&self, f: &Flow) -> Vec<Sock> {
        let fams: &[u8] = if f.src.is_ipv4() { &[AF_INET, AF_INET6] } else { &[AF_INET6] };
        fams.iter().flat_map(|&fam| self.dump(fam, UDP, !0, f.sport).unwrap_or_default()).collect()
    }

    /// The local socket an outgoing packet came from.
    pub fn find_socket(&self, f: &Flow) -> Option<Sock> {
        let v4 = f.src.is_ipv4();
        let fams: &[u8] = if v4 { &[AF_INET, AF_INET6] } else { &[AF_INET6] };  // v4 flows may use a dual-stack socket
        if f.proto == TCP {
            if let Some(s) = self.exact_tcp(fams[0], (f.src, f.sport), (f.dst, f.dport)) { return Some(s); }
            // Device-bound or dual-stack socket: port-filtered dump instead.
            for &fam in fams {
                let hit = self.dump(fam, TCP, !(1u32 << TCP_LISTEN), f.sport).ok()?.into_iter()
                    .find(|s| s.dport == f.dport && s.dst == f.dst);
                if hit.is_some() { return hit; }
            }
            return None;
        }
        for &fam in fams {
            let v = self.dump(fam, UDP, !0, f.sport).ok()?;
            if let Some(s) = likely_sender(&v, f) { return Some(s.clone()); }
        }
        None
    }

    /// The local socket an incoming packet is for: the listener (TCP) or the bound socket (UDP).
    pub fn find_local(&self, f: &Flow) -> Option<Sock> {
        let fams: &[u8] = if f.dst.is_ipv4() { &[AF_INET, AF_INET6] } else { &[AF_INET6] };
        let states = if f.proto == TCP { 1u32 << TCP_LISTEN } else { !0 };
        for &fam in fams {
            let hit = self.dump(fam, f.proto, states, f.dport).ok()?.into_iter().next();
            if hit.is_some() { return hit; }
        }
        None
    }

    /// Aborts the socket (TCP: ECONNABORTED to the owner). Needs CAP_NET_ADMIN
    /// and CONFIG_INET_DIAG_DESTROY (EOPNOTSUPP without it).
    pub fn destroy(&self, s: &Sock) -> io::Result<()> {
        let seq = self.request(SOCK_DESTROY, NLM_F_ACK, s.family, s.proto, !0, &s.id)?;
        let mut buf = [0u8; 4096];
        let n = self.recv_for(seq, &mut buf)?;
        let mut err = libc::EIO;
        nl_each(&buf[..n], |ty, p| if ty == NLMSG_ERROR { err = nl_errno(p); });
        if err == 0 { Ok(()) } else { Err(io::Error::from_raw_os_error(err)) }
    }
}

/// Of the UDP sockets on one port, the one that most likely sent the packet.
pub(super) fn likely_sender<'a>(socks: &'a [Sock], f: &Flow) -> Option<&'a Sock> {
    socks.iter().find(|s| s.dport == f.dport && s.dst == f.dst)  // connected to this peer
        .or_else(|| socks.iter().find(|s| s.dport == 0))          // unconnected (sendto)
        .or(socks.first())
}
