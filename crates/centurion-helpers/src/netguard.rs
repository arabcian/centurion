//! Network guard — Health → Network.
//!
//! Five parts, one module:
//!   * connection list   sock_diag (the kernel interface behind `ss`) + /proc/<pid>/fd
//!   * IP blacklist      nftables table `inet centurion_netguard` (drop in + out)
//!   * firewall          default inbound / outbound policy and port rules (firewall.rs), same table
//!   * app block list    native Linux programs named in `block_apps` (exact path, directory or file name):
//!    the same queue finds the owning process; if its executable is listed: DROP, socket destroyed, logged.
//!    Default allow (a list of what to block), unlike the Wine guard's default deny.
//!   * Wine/.exe guard   the first packet of every new outbound flow is queued
//!    (NFQUEUE) to the daemon; it finds the owning socket
//!    and process, and if that is a Wine program which is
//!    not whitelisted: verdict DROP, socket destroyed
//!    (SOCK_DESTROY), one line in the block log.
//!   * traffic           switchable (`traffic`): conntrack NEW/DESTROY events are matched to the owning program
//!    and its byte counters are added to a per-day ledger (traffic.rs). Nothing is sampled.
//!   * connection log    switchable (`log_conns`): the first packet of every new
//!    flow, outbound and inbound, goes through the same queue,
//!    is accepted at once and written to the connection log
//!    with its program. Plus an on-demand whois client.
//!
//! Config   /etc/centurion/netguard.json   (root-owned, world-readable)
//! Log      /var/log/centurion/netguard.log (JSON lines, rotated at 1 MiB)
//! Traffic  /var/lib/centurion/traffic.json (per-day totals, written at most every TRAFFIC_FLUSH)
//!          /var/log/centurion/connections.log (JSON lines, rotated at 4 MiB)
//! Daemon   centurion-netguard daemon; holds a lock on /run/centurion/netguard.pid,
//!          reloads on SIGHUP (sent by the helper after every rule change).
//!
//! Cost model: nothing is polled. With the guard and the connection log off
//! there is no queue rule at all; with one on, only the first packet(s) of a
//! new non-loopback flow reach the daemon (ct state new), and a flow that does
//! not belong to a Wine process costs one exact socket lookup plus a readlink
//! per known Wine pid. The connection log names the owning process from /proc
//! after the verdict went out, batched: at most one pass per FLUSH_GAP, the
//! processes that opened the last connections first.
//! With Wine guard enabled, the outbound queue deliberately fails closed if
//! the daemon disappears or the queue is full; connection-log-only queues retain
//! `bypass`. The firewall and blacklist rules still take precedence over both queues.
//! A UDP packet whose socket is gone already is dropped while a blocked Wine program runs.
//!
//! Kernel: NETFILTER_NETLINK_QUEUE, NF_TABLES, NF_TABLES_INET, NFT_QUEUE,
//! NF_CONNTRACK, NFT_CT, INET_DIAG, INET_TCP_DIAG, INET_UDP_DIAG,
//! INET_DIAG_DESTROY. Userspace: nft (net-firewall/nftables).

use serde_json::{json, Value};
use std::collections::{HashMap, HashSet};
use std::io::{self, BufRead, Read, Seek, Write};
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr};
use std::os::unix::fs::{DirBuilderExt, OpenOptionsExt, PermissionsExt};
use std::os::unix::io::{AsRawFd, FromRawFd, OwnedFd};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::time::{Duration, Instant};
use crate::firewall::{Firewall, Verdict};
use crate::traffic;

mod config;
mod daemon;
mod netlink;
mod nft;
mod ops;
mod procs;
mod queue;
mod whois;
pub use {config::*, daemon::*, netlink::*, ops::*, procs::*, queue::*, whois::*};
use nft::*;

pub const CONF_DIR: &str = "/etc/centurion";
pub const CONF_FILE: &str = "/etc/centurion/netguard.json";
/// Above what the limits allow: MAX_BLACKLIST entries, each with a 64-character label, plus all rules.
const CONF_MAX: u64 = 64 << 20;
const RUN_DIR: &str = "/run/centurion";
const LOCK_FILE: &str = "/run/centurion/netguard.pid";
const STATE_FILE: &str = "/run/centurion/netguard.state";
const LOG_DIR: &str = "/var/log/centurion";
pub const LOG_FILE: &str = "/var/log/centurion/netguard.log";
const LOG_MAX: u64 = 1 << 20;
pub const CONN_LOG: &str = "/var/log/centurion/connections.log";
const CONN_LOG_MAX: u64 = 4 << 20;
const FLUSH_GAP: Duration = Duration::from_millis(200);
const HOOK_LOCAL_IN: u8 = 1;  // NF_INET_LOCAL_IN
const QUEUE_NUM: u16 = 19536;
const TABLE: &str = "centurion_netguard";
/// Entries in the IP blacklist. Large enough for a published netset (a subscription, Rules → Subscriptions…).
const MAX_BLACKLIST: usize = 100_000;
const MAX_WHITELIST: usize = 1024;
const NETLINK_NETFILTER: libc::c_int = 12;
const NFNLGRP_CONNTRACK_NEW: u32 = 1;
const NFNLGRP_CONNTRACK_DESTROY: u32 = 3;
const NFNLGRP_NFTABLES: u32 = 7;
const NFT_MSG_DELTABLE: u16 = 10 << 8 | 2;  // NFNL_SUBSYS_NFTABLES << 8
const NFPROTO_INET: u8 = 1;
const NFTA_TABLE_NAME: u16 = 1;
const CT_GET: u16 = 1 << 8 | 1;             // NFNL_SUBSYS_CTNETLINK << 8 | IPCTNL_MSG_CT_GET
const NF_ACCT_SYSCTL: &str = "/proc/sys/net/netfilter/nf_conntrack_acct";
const TRAFFIC_FLUSH: Duration = Duration::from_secs(10);
/// nfnetlink_log group of packets the firewall stopped (shown in the connection log).
const NFLOG_GROUP: u16 = QUEUE_NUM;

pub const KCONFIG: &[&str] = &["NETFILTER_NETLINK_QUEUE", "NF_TABLES", "NF_TABLES_INET", "NFT_QUEUE", "NF_CONNTRACK",
                               "NFT_CT", "INET_DIAG", "INET_TCP_DIAG", "INET_UDP_DIAG", "INET_DIAG_DESTROY"];

/// Needed only by the firewall features that use them.
const KCONFIG_REJECT: &[&str] = &["NFT_REJECT", "NFT_REJECT_INET"];
const KCONFIG_FW_LOG: &[&str] = &["NFT_LOG", "NETFILTER_NETLINK_LOG"];

const AF_INET: u8 = libc::AF_INET as u8;
const AF_INET6: u8 = libc::AF_INET6 as u8;
const TCP: u8 = 6;
const UDP: u8 = 17;

#[cfg(test)]
mod tests;
