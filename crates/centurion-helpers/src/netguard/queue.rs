//! Packets the kernel hands over: NFQUEUE, and NFLOG for those the firewall stopped.

use super::*;

#[derive(Debug, PartialEq)]
pub struct Flow { pub proto: u8, pub src: IpAddr, pub sport: u16, pub dst: IpAddr, pub dport: u16, pub(super) l4: usize }

/// IPv4/IPv6 + TCP/UDP header of a packet starting at the network header.
pub fn parse_packet(p: &[u8]) -> Option<Flow> {
    let (proto, src, dst, l4) = match p.first()? >> 4 {
        4 if p.len() >= 20 => {
            if u16::from_be_bytes([p[6], p[7]]) & 0x1fff != 0 { return None; }  // not the first fragment
            (p[9], ip_of(AF_INET, &p[12..16]), ip_of(AF_INET, &p[16..20]), usize::from(p[0] & 0xf) * 4)
        }
        6 if p.len() >= 40 => {
            // Walk the extension headers to the transport header. A packet with any of them used to
            // come back as "not TCP/UDP" and was accepted without a look at its owner.
            let (mut nh, mut off) = (p[6], 40usize);
            for _ in 0..8 {
                match nh {
                    0 | 43 | 60 => { let h = p.get(off..off + 2)?; nh = h[0]; off += (usize::from(h[1]) + 1) * 8; }  // hop-by-hop, routing, destination options
                    51 => { let h = p.get(off..off + 2)?; nh = h[0]; off += (usize::from(h[1]) + 2) * 4; }           // authentication header
                    44 => {                                                                                             // fragment
                        let h = p.get(off..off + 4)?;
                        if u16::from_be_bytes([h[2], h[3]]) & 0xfff8 != 0 { return None; }  // not the first fragment
                        nh = h[0];
                        off += 8;
                    }
                    _ => break,
                }
            }
            (nh, ip_of(AF_INET6, &p[8..24]), ip_of(AF_INET6, &p[24..40]), off)
        }
        _ => return None,
    };
    if proto != TCP && proto != UDP { return None; }
    let h = p.get(l4..l4 + 4)?;
    Some(Flow { proto, src, dst, sport: u16::from_be_bytes([h[0], h[1]]), dport: u16::from_be_bytes([h[2], h[3]]), l4 })
}

/// Question name of a DNS query (UDP payload).
pub(super) fn dns_qname(p: &[u8]) -> Option<String> {
    let (mut i, mut name) = (12usize, String::new());
    loop {
        let l = usize::from(*p.get(i)?);
        if l == 0 { break; }
        if l > 63 || name.len() > 253 { return None; }
        if !name.is_empty() { name.push('.'); }
        name.extend(p.get(i + 1..i + 1 + l)?.iter().map(|&c| if c.is_ascii_alphanumeric() || c == b'-' || c == b'_' { c as char } else { '?' }));
        i += 1 + l;
    }
    (!name.is_empty()).then_some(name)
}

// ── NFQUEUE ────────────────────────────────────────────────────────────────

pub(super) const NFQ_PACKET: u16 = 3 << 8;       // NFNL_SUBSYS_QUEUE << 8 | NFQNL_MSG_PACKET
const NFQ_VERDICT: u16 = 3 << 8 | 1;
const NFQ_CONFIG: u16 = 3 << 8 | 2;
pub(super) const NFQA_PACKET_HDR: u16 = 1;
const NFQA_VERDICT_HDR: u16 = 2;
pub(super) const NFQA_PAYLOAD: u16 = 10;
const NFQA_CFG_CMD: u16 = 1;
const NFQA_CFG_PARAMS: u16 = 2;
const NFQA_CFG_MASK: u16 = 4;
const NFQA_CFG_FLAGS: u16 = 5;

pub(super) struct Queue { pub(super) fd: OwnedFd }

impl Queue {
    fn nfgen() -> Vec<u8> { let q = QUEUE_NUM.to_be_bytes(); vec![0, 0, q[0], q[1]] }  // AF_UNSPEC, NFNETLINK_V0, res_id

    fn config(&self, attrs: &[u8]) -> io::Result<()> {
        let mut body = Self::nfgen();
        body.extend_from_slice(attrs);
        nl_send(&self.fd, &nl_msg(NFQ_CONFIG, NLM_F_REQUEST | NLM_F_ACK, &body))?;
        let mut buf = [0u8; 4096];
        loop {
            let n = nl_recv(&self.fd, &mut buf, 0)?;
            let mut err = None;
            nl_each(&buf[..n], |ty, p| if ty == NLMSG_ERROR { err = Some(nl_errno(p)); });
            match err { Some(0) => return Ok(()), Some(e) => return Err(io::Error::from_raw_os_error(e)), None => {} }
        }
    }

    pub(super) fn open() -> io::Result<Queue> {
        let q = Queue { fd: nl_open(libc::NETLINK_NETFILTER)? };
        let mut a = Vec::new();
        nl_attr(&mut a, NFQA_CFG_CMD, &[1, 0, 0, 0]);  // NFQNL_CFG_CMD_BIND
        q.config(&a)?;
        a.clear();
        let mut params = 256u32.to_be_bytes().to_vec();  // copy_range: headers + a DNS question
        params.push(2);                                  // NFQNL_COPY_PACKET
        nl_attr(&mut a, NFQA_CFG_PARAMS, &params);
        q.config(&a)?;
        // Do not segment GSO packets for us. Optional.
        a.clear();
        let gso = (1u32 << 2).to_be_bytes();  // NFQA_CFG_F_GSO
        nl_attr(&mut a, NFQA_CFG_FLAGS, &gso);
        nl_attr(&mut a, NFQA_CFG_MASK, &gso);
        let _ = q.config(&a);
        let one: libc::c_int = 1;
        unsafe { libc::setsockopt(q.fd.as_raw_fd(), libc::SOL_NETLINK, libc::NETLINK_NO_ENOBUFS,
                                  &one as *const _ as *const libc::c_void, 4); }
        Ok(q)
    }

    /// What happens to a new flow while the queue is full: let through when the queue only feeds the connection
    /// log, dropped (the kernel's default) while programs are guarded, or a flood would open the guard.
    /// No acknowledgement is asked for: waiting for one here would swallow packets already queued.
    pub(super) fn fail_open(&self, on: bool) {
        let mut body = Self::nfgen();
        nl_attr(&mut body, NFQA_CFG_FLAGS, &u32::from(on).to_be_bytes());  // NFQA_CFG_F_FAIL_OPEN
        nl_attr(&mut body, NFQA_CFG_MASK, &1u32.to_be_bytes());
        let _ = nl_send(&self.fd, &nl_msg(NFQ_CONFIG, NLM_F_REQUEST, &body));
    }

    pub(super) fn verdict(&self, id: u32, accept: bool) {
        let mut body = Self::nfgen();
        let mut v = (accept as u32).to_be_bytes().to_vec();  // NF_DROP 0, NF_ACCEPT 1
        v.extend_from_slice(&id.to_be_bytes());
        nl_attr(&mut body, NFQA_VERDICT_HDR, &v);
        let _ = nl_send(&self.fd, &nl_msg(NFQ_VERDICT, NLM_F_REQUEST, &body));
    }
}

/// (packet id, netfilter hook, payload) of an NFQNL_MSG_PACKET message body.
pub(super) fn queued_packet(p: &[u8]) -> Option<(u32, u8, &[u8])> {
    let (mut a, mut id, mut hook, mut payload) = (p.get(4..)?, None, 0u8, &[][..]);
    while a.len() >= 4 {
        let len = usize::from(u16::from_ne_bytes([a[0], a[1]]));
        if len < 4 || len > a.len() { break; }
        match u16::from_ne_bytes([a[2], a[3]]) & 0x3fff {
            NFQA_PACKET_HDR if len >= 8 => {  // nfqnl_msg_packet_hdr: be32 id, be16 hw_protocol, u8 hook
                id = Some(u32::from_be_bytes([a[4], a[5], a[6], a[7]]));
                if len >= 11 { hook = a[10]; }
            }
            NFQA_PAYLOAD => payload = &a[4..len],
            _ => {}
        }
        a = &a[((len + 3) & !3).min(a.len())..];
    }
    Some((id?, hook, payload))
}

// ── NFLOG (packets the firewall stopped) ───────────────────────────────────

pub(super) const NFUL_PACKET: u16 = 4 << 8;      // NFNL_SUBSYS_ULOG << 8 | NFULNL_MSG_PACKET
const NFUL_CONFIG: u16 = 4 << 8 | 1;
pub(super) const NFULA_PACKET_HDR: u16 = 1;
pub(super) const NFULA_PAYLOAD: u16 = 9;
const NFULA_CFG_CMD: u16 = 1;
const NFULA_CFG_MODE: u16 = 2;

/// The socket bound to NFLOG_GROUP.
pub(super) fn nflog_open() -> io::Result<OwnedFd> {
    let fd = nl_open(libc::NETLINK_NETFILTER)?;
    let config = |attr: u16, data: &[u8]| -> io::Result<()> {
        let g = NFLOG_GROUP.to_be_bytes();
        let mut body = vec![0, 0, g[0], g[1]];
        nl_attr(&mut body, attr, data);
        nl_send(&fd, &nl_msg(NFUL_CONFIG, NLM_F_REQUEST | NLM_F_ACK, &body))?;
        let mut buf = [0u8; 4096];
        loop {
            let n = nl_recv(&fd, &mut buf, 0)?;
            let mut err = None;
            nl_each(&buf[..n], |ty, p| if ty == NLMSG_ERROR { err = Some(nl_errno(p)); });
            match err { Some(0) => return Ok(()), Some(e) => return Err(io::Error::from_raw_os_error(e)), None => {} }
        }
    };
    config(NFULA_CFG_CMD, &[1])?;  // NFULNL_CFG_CMD_BIND
    let mut mode = 128u32.to_be_bytes().to_vec();  // copy_range: the headers
    mode.extend_from_slice(&[2, 0]);               // NFULNL_COPY_PACKET
    config(NFULA_CFG_MODE, &mode)?;
    Ok(fd)
}

/// Calls `f(hook, payload)` for every logged packet of one datagram, in order, straight from the receive buffer.
pub(super) fn nflog_each(buf: &[u8], mut f: impl FnMut(u8, &[u8])) {
    nl_each(buf, |ty, p| if ty == NFUL_PACKET {
        if let Some((hook, payload)) = nflog_packet(p) { f(hook, payload); }
    });
}

/// (netfilter hook, payload) of an NFULNL_MSG_PACKET message body.
pub(super) fn nflog_packet(p: &[u8]) -> Option<(u8, &[u8])> {
    let (mut a, mut hook, mut payload) = (p.get(4..)?, None, None);
    while a.len() >= 4 {
        let len = usize::from(u16::from_ne_bytes([a[0], a[1]]));
        if len < 4 || len > a.len() { break; }
        match u16::from_ne_bytes([a[2], a[3]]) & 0x3fff {
            NFULA_PACKET_HDR if len >= 7 => hook = Some(a[6]),  // nfulnl_msg_packet_hdr: be16 hw_protocol, u8 hook
            NFULA_PAYLOAD => payload = Some(&a[4..len]),
            _ => {}
        }
        a = &a[((len + 3) & !3).min(a.len())..];
    }
    Some((hook?, payload?))
}
