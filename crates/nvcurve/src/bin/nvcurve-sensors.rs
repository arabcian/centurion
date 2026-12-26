//! nvcurve-sensors — root-only NVIDIA temperatures for the NVIDIA tab.
//!
//! Blackwell's hotspot and the per-partition GDDR7 sensors are GPU register
//! reads that the driver only allows a privileged client. The tab starts this
//! through pkexec once per show (a read-only polkit action, no password for
//! the active local session) and it streams one JSON line every 2 s:
//!   {"hotspot_c": 45, "vram_c": 52, "vram_partitions": [["A0", 50], …]}
//!
//! It takes no arguments and no input: the only thing it can do is read the
//! fixed sensor offsets in hal::sensors. It stops when the tab closes its
//! stdin (EOF), when stdout goes away, when its parent dies, or after an hour.

use nvcurve::hal::{gpu, sensors};
use nvcurve::nvml;
use nvcurve::ops;
use std::io::{Read, Write};
use std::time::{Duration, Instant};

const INTERVAL: Duration = Duration::from_secs(2);
const MAX_RUNTIME: Duration = Duration::from_secs(3600);

fn main() {
    if unsafe { libc::geteuid() } != 0 {
        eprintln!("nvcurve-sensors must run as root (via pkexec)");
        std::process::exit(1);
    }
    unsafe {
        let zero = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
        libc::setrlimit(libc::RLIMIT_CORE, &zero);
        libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGTERM);
        if libc::getppid() == 1 { std::process::exit(0); }  // parent already gone
    }
    // stdin EOF = the tab was hidden.
    std::thread::spawn(|| {
        let mut b = [0u8; 64];
        while matches!(std::io::stdin().read(&mut b), Ok(n) if n > 0) {}
        std::process::exit(0);
    });
    let mut target:Option<(nvcurve::nvapi::Gpu,String)>=None;
    let start = Instant::now();
    let mut out = std::io::stdout().lock();
    while start.elapsed() < MAX_RUNTIME {
        // Never sample registers while another nvcurve process is writing an OC table.
        // Sysfs only: an idle/suspended GPU must not be woken by the root stream.
        if !single_awake() { break; }
        let line=match ops::gpu_try_lock() {
            Ok(Some(_lock)) => {
                let (g,name)=match &target {
                    Some((g,name))=>(*g,name.clone()),
                    None=>match gpu::get_gpu(0) { Ok(t)=>{target=Some(t.clone()); t}, Err(_)=>break }
                };
                let Ok(identity)=gpu::curve_device_identity(0,g,&name) else { break; };
                let arch=nvml::ready().ok().and_then(|n| n.architecture(n.handle(0).ok()?).ok());
                let s=sensors::read(g,arch);
                if gpu::curve_device_identity(0,g,&name).ok().as_ref()!=Some(&identity) { break; }
                serde_json::json!({"device_identity":identity,
                    "hotspot_c":s.hotspot_c,"vram_c":s.vram_c,"vram_partitions":s.vram_partitions})
            },
            Ok(None)=>serde_json::json!({"error":"GPU busy"}),
            Err(e)=>serde_json::json!({"error":e})
        };
        if writeln!(out, "{line}").and_then(|_| out.flush()).is_err() { break; }
        std::thread::sleep(INTERVAL);
    }
}

/// Passive discovery only; a missing or ambiguous status is not awake.
fn single_awake()->bool {
    let Ok(entries)=std::fs::read_dir("/sys/bus/pci/devices") else { return false; };
    let mut count=0;
    let mut awake=false;
    for entry in entries.flatten() {
        let p=entry.path();
        let read=|n:&str|std::fs::read_to_string(p.join(n)).unwrap_or_default();
        if read("vendor").trim()!="0x10de" || !read("class").starts_with("0x03") { continue; }
        count+=1;
        awake=read("power/runtime_status").trim()=="active";
    }
    count==1 && awake
}
