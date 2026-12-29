//! Boot-local managed GPU trial. All journal transitions and recovery writes
//! are serialized by the same hardware/GPU locks as normal profile applies. A "pending" or "restoring"
//! journal seen by someone who holds those locks therefore belongs to a process that died.
use crate::atomicio::{ensure_dir, read_regular, write_json};
use crate::hal::{gpu, limits, vfcurve};
use crate::ops;
use crate::profiles::native::ProfileData;
use serde_json::{json, Map, Value};
use std::{path::Path, process::{Command, Stdio}, os::unix::process::CommandExt, time::Duration, io};

type Obj = Map<String, Value>;
const DIR: &str = "/run/nvcurve-gui";
/// The argument that makes nvcurve-root-helper the rollback timer of one trial.
pub const WORKER_ARG: &str = "--gpu-trial-worker";

fn path() -> std::path::PathBuf { Path::new(DIR).join("nvcurve_trial_owner.json") }
fn now() -> Result<i64,String> {
    let mut t = libc::timespec { tv_sec:0, tv_nsec:0 };
    if unsafe { libc::clock_gettime(libc::CLOCK_BOOTTIME, &mut t) } != 0 { return Err(io::Error::last_os_error().to_string()); }
    Ok(t.tv_sec * 1000 + t.tv_nsec / 1_000_000)
}
/// How long the machine has slept since it booted. A trial that finds more than its journal says slept meanwhile.
fn slept() -> Result<i64,String> {
    #[cfg(test)]
    if crate::sim::installed() { return Ok(crate::sim::card(|c| c.slept_ms)); }
    let mut t = libc::timespec { tv_sec:0, tv_nsec:0 };
    if unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut t) } != 0 { return Err(io::Error::last_os_error().to_string()); }
    Ok(now()? - t.tv_sec * 1000 - t.tv_nsec / 1_000_000)
}
fn caller() -> Result<u32,String> {
    match std::env::var("PKEXEC_UID") {
        Ok(s) => s.parse().map_err(|_| "Invalid PKEXEC_UID".into()),
        Err(std::env::VarError::NotPresent) => Ok(0),
        Err(e) => Err(e.to_string()),
    }
}
fn read() -> Result<Option<Value>,String> {
    #[cfg(test)]
    if crate::sim::installed() { return Ok(crate::sim::card(|c| c.trial.clone())); }
    match std::fs::symlink_metadata(path()) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(e) => return Err(e.to_string()),
        Ok(_) => {}
    }
    let s = read_regular(&path(), 256 * 1024).map_err(|e| e.to_string())?;
    serde_json::from_str(&s).map(Some).map_err(|e| e.to_string())
}
fn save(v:&Value) -> Result<(),String> {
    #[cfg(test)]
    if crate::sim::installed() { return crate::sim::card(|c| { c.trial = Some(v.clone()); Ok(()) }); }
    let dir = Path::new(DIR);
    if let Ok(m) = std::fs::symlink_metadata(dir) {
        if !m.is_dir() { return Err("Invalid GPU trial directory".into()); }
    }
    ensure_dir(dir,0o755).and_then(|()| write_json(&path(),v,0o644)).map_err(|e| e.to_string())
}
fn power_mw() -> Result<u32,String> {
    let n = crate::nvml::ready()?;
    n.power_limit_mw(n.handle(0)?)
}
fn set_power_mw(mw:u32) -> Result<(),String> {
    let n = crate::nvml::ready()?;
    let h = n.handle(0)?;
    let (lo,hi) = n.power_limit_constraints_mw(h)?;
    if !(lo..=hi).contains(&mw) { return Err("Previous power outside live constraints".into()); }
    n.set_power_limit_mw(h,mw)?;
    if n.power_limit_mw(h)? != mw { return Err("Previous power limit readback differs".into()); }
    Ok(())
}
type Range = Option<(u32,u32)>;
fn capture(power:bool, mem_lock:bool) -> Result<Value,String> {
    gpu::require_single_profile_target(0)?;
    let (g,name) = gpu::get_gpu(0).map_err(|e| e.to_string())?;
    let device = gpu::curve_device_identity(0,g,&name)?;
    let (curve,raw) = vfcurve::read_curve_with_raw_ct(g,&name)?;
    let ct:Vec<_> = vfcurve::parse_ct_entries(raw.bytes()).into_iter().map(|(d,_)|d).collect();
    let points:Vec<_> = curve.points.iter().map(|p|json!([p.index,p.domain,p.volt_uv])).collect();
    let mask = vfcurve::get_boost_mask(g)?;
    let memory = limits::get_clock_offsets(0).mem_offset_mhz.ok_or("VRAM offset unavailable")?;
    if !limits::foreign_memory_offsets(0)?.is_empty() { return Err("Foreign memory P-state offsets; trial refused".into()); }
    let core = limits::lock_state("core_cap",0).ok_or("Prior core lock unknown; use Reset All before Trial")?;
    let lock = if mem_lock { limits::lock_state("mem_lock",0).ok_or("Prior memory lock unknown; unlock VRAM before Trial")? } else { None };
    let pw = if power { Some(power_mw()?) } else { None };
    if gpu::curve_device_identity(0,g,&name)? != device || vfcurve::read_clock_offsets(g)? != ct {
        return Err("GPU changed during trial capture".into());
    }
    Ok(json!({"device":device,"layout":points,"ct":ct,"mask":mask,"memory":memory,"core":core,"memory_lock":lock,"power_mw":pw}))
}
fn snapshot(v:&Value) -> Result<Value,String> {
    capture(v["touch_power"].as_bool().unwrap_or(false),v["touch_mem_lock"].as_bool().unwrap_or(false))
}
/// How often the card is read again after a sleep, half a second apart.
const WAKE_READS: usize = 30;
/// The live state for a decision about the trial. Right after a resume the driver can answer with something else than
/// the settings it is about to run again, so one read decides nothing then, not even that the baseline is back: the
/// trial's state counts once it was read twice in a row, any other only when the time is up. Without a sleep one read
/// is enough.
fn settled(v:&Value) -> Result<Value,String> {
    let mut live=snapshot(v);
    if v["slept_ms"].as_i64().is_some_and(|before| slept().is_ok_and(|s| s-before<100)) { return live; }
    let on_trial=|l:&Result<Value,String>| l.as_ref().is_ok_and(|l| *l==v["target"]);
    for _ in 0..WAKE_READS {
        std::thread::sleep(Duration::from_millis(if cfg!(test) {0} else {500}));
        vfcurve::forget_boost_info();
        let seen=on_trial(&live);
        live=snapshot(v);
        if seen && on_trial(&live) { break; }
    }
    live
}
/// Where two captured states differ, with the first value of each list that does.
fn difference(want:&Value,live:&Value) -> String {
    let Some(w)=want.as_object() else { return "no verified state".into(); };
    w.iter().filter(|(k,a)| live[k.as_str()]!=**a).map(|(k,a)| {
        let b=&live[k.as_str()];
        match (a.as_array(),b.as_array()) {
            (Some(x),Some(y)) => match x.iter().zip(y).position(|(p,q)|p!=q) {
                Some(i)=>format!("{k}[{i}]: {} instead of {}",y[i],x[i]),
                None=>format!("{k}: {} entries instead of {}",y.len(),x.len()),
            },
            _=>format!("{k}: {b} instead of {a}"),
        }
    }).collect::<Vec<_>>().join(", ")
}
fn valid_id(s:&str) -> bool { s.len()==36 && s.bytes().all(|b| b.is_ascii_hexdigit() || b==b'-') }
pub fn arm(p:&Obj, profile:&ProfileData) -> Result<Option<String>,String> {
    if p.get("trial").and_then(Value::as_bool)!=Some(true) { return Ok(None); }
    let id = p.get("request_id").and_then(Value::as_str).filter(|s| valid_id(s)).ok_or("Invalid trial request ID")?.to_owned();
    let touch_power = profile.power_limit_w.is_some();
    let touch_mem_lock = profile.mem_locked_max_mhz.is_some();
    let base = capture(touch_power,touch_mem_lock)?;
    let v = json!({"schema":2,"request_id":id,"owner":caller()?,"state":"pending","deadline_ms":now()?+240_000,
        "slept_ms":slept()?,"baseline":base,"touch_power":touch_power,"touch_mem_lock":touch_mem_lock});
    save(&v)?;
    if let Err(e)=spawn(&id) { failed(Some(&id), &e); return Err(format!("Could not start GPU recovery worker: {e}")); }
    Ok(Some(id))
}
fn spawn(id:&str) -> Result<(),String> {
    if cfg!(test) { return Ok(()); }
    // Child detaches from pkexec and its GUI pipes; no hardware work until it acquires our locks.
    let mut c = Command::new("/proc/self/exe");
    c.args([WORKER_ARG,id]).env_clear().current_dir("/")
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null());
    unsafe { c.pre_exec(|| { if libc::setsid()<0 { Err(io::Error::last_os_error()) } else { Ok(()) } }); }
    c.spawn().map(drop).map_err(|e|e.to_string())
}
/// The apply was verified: the trial's time starts. When its result cannot be recorded nothing could end the
/// trial later, so it ends here.
pub fn finish(id:Option<&str>) -> Result<(),String> {
    let Some(id)=id else { return Ok(()); };
    let mut v=read()?.ok_or("Trial journal missing")?;
    if v["request_id"]!=id || v["state"]!="pending" { return Err("Trial ownership changed".into()); }
    let started=(|| {
        v["target"]=snapshot(&v)?;
        v["slept_ms"]=json!(slept()?);
        v["deadline_ms"]=json!(now()?+30_000);
        v["state"]=json!("active");
        save(&v)
    })();
    started.map_err(|e:String| match recover(v,&e) { Ok(m)=>format!("{e}; {m}"), Err(r)=>format!("{e}; {r}") })
}
pub fn failed(id:Option<&str>, why:&str) {
    if let Some(id)=id {
        if let Ok(Some(mut v))=read() {
            if v["request_id"]==id && v["state"]=="pending" {
                v["state"]=json!("unknown");
                v["detail"]=json!(why);
                let _=save(&v);
            }
        }
    }
}
/// Writes the baseline over the trial, or over what an earlier try left of it: it starts from a stock core curve.
fn restore(v:&Value) -> Result<(),String> {
    let baseline=&v["baseline"];
    let (g,name)=gpu::get_gpu(0).map_err(|e|e.to_string())?;
    if gpu::curve_device_identity(0,g,&name)?!=baseline["device"] { return Err("GPU identity changed".into()); }
    let old:Vec<i32>=serde_json::from_value(baseline["ct"].clone()).map_err(|e|e.to_string())?;
    let mask:[u8;32]=serde_json::from_value(baseline["mask"].clone()).map_err(|e|e.to_string())?;
    if vfcurve::get_boost_mask(g)?!=mask { return Err("GPU mask changed".into()); }
    let core:Range=serde_json::from_value(baseline["core"].clone()).map_err(|e|e.to_string())?;
    let lock:Range=serde_json::from_value(baseline["memory_lock"].clone()).map_err(|e|e.to_string())?;
    let memory=baseline["memory"].as_i64().and_then(|x|i32::try_from(x).ok()).ok_or("Invalid VRAM baseline")?;
    // Never raise/release a cap over the trial curve. Clear only GPU-domain CT,
    // restore its old cap, then memory and the exact prior CT entries.
    ops::reset_vf_offsets_verified(0,Some(crate::types::Domain::Gpu))?;
    match core {
        Some((lo,hi))=>limits::set_gpu_locked_clocks(lo,hi,0)?,
        // A driver without clock locks has none to release.
        None=>if let Err(e)=limits::reset_gpu_locked_clocks(0) { if !crate::nvml::unsupported(&e) { return Err(e); } }
    }
    if v["touch_mem_lock"]==true {
        match lock { Some((lo,hi))=>limits::set_mem_locked_clocks(lo,hi,0)?,None=>limits::reset_mem_locked_clocks(0)? }
    }
    if limits::get_clock_offsets(0).mem_offset_mhz!=Some(memory) { limits::set_clock_offsets(None,Some(memory),0)?; }
    let current=vfcurve::read_clock_offsets(g)?;
    if current.len()!=old.len() { return Err("CT size changed".into()); }
    let changes:vfcurve::PointDeltas=old.iter().zip(&current).enumerate().filter(|(_, (a,b))|a!=b)
        .map(|(i,(&d,_))|(i as i64,i64::from(d))).collect();
    if changes.keys().any(|&i|i<0 || i as usize>=mask.len()*8 || mask[i as usize/8] & (1<<(i as usize%8))==0) {
        return Err("CT baseline contains a changed inactive point".into());
    }
    // Memory-domain CT entries may mirror NVML and must never be replayed on top of it.
    let layout=baseline["layout"].as_array().ok_or("Missing baseline layout")?;
    if changes.keys().any(|&i| !layout.iter().any(|row|row[0].as_i64()==Some(i) && row[1]=="gpu")) {
        return Err("Memory or unclassified CT baseline could not be restored safely; no additional CT write".into());
    }
    if !changes.is_empty() { vfcurve::restore_offsets_verified(g,&changes)?; }
    crate::ocjournal::record_live(g,"previous curve (trial rollback)");
    if let Some(mw)=baseline["power_mw"].as_u64().and_then(|x|u32::try_from(x).ok()) { set_power_mw(mw)?; }
    if snapshot(v)?!=*baseline { return Err("Restored GPU state does not match the captured baseline".into()); }
    Ok(())
}
fn rollback(mut v:Value) -> Result<String,String> {
    if v["state"]!="active" { return Err("Trial not active; see journal".into()); }
    let live=ops::retry(||settled(&v));
    // A power limit that somebody else moved (nvidia-powerd, firmware) stays as it is; the rest still goes back.
    let mut moved=None;
    if let Ok(l)=&live {
        if v["touch_power"]==true && l["power_mw"]!=v["target"]["power_mw"] {
            moved=l["power_mw"].as_u64();
            v["touch_power"]=json!(false);
            v["baseline"]["power_mw"]=Value::Null;
            v["target"]["power_mw"]=Value::Null;
        }
    }
    let live=live.map(|mut l| { if moved.is_some() { l["power_mw"]=Value::Null; } l });
    // Only what somebody else wrote is left alone. A driver that does not answer proves no such thing.
    let foreign=match &live {
        Ok(live) if *live==v["baseline"] || *live==v["target"] => None,
        Ok(live) => Some(difference(&v["target"],live)),
        Err(_) => limits::foreign_memory_offsets(0).ok().filter(|o|!o.is_empty()),
    };
    if let Some(what)=foreign {
        let e=format!("GPU changed outside the verified trial; no rollback write ({what})");
        v["state"]=json!("unknown");
        v["detail"]=json!(e);
        save(&v)?;
        return Err(e);
    }
    // From here on the card may hold half of each: whoever finds this state ends it at stock.
    v["state"]=json!("restoring");
    save(&v)?;
    let r=live.and_then(|live| if live==v["baseline"] { Ok(()) } else { ops::retry(||restore(&v)) });
    if let Err(e)=r { return recover(v,&format!("The previous settings could not be put back ({e})")); }
    let note=moved.map(|mw|format!("The power limit was changed elsewhere and stays at {} W.",mw/1000));
    v["state"]=json!("restored");
    v["detail"]=json!(note);
    save(&v)?;
    let done="Previous GPU settings restored and verified (lock ranges based on nvcurve records).";
    Ok(match note { Some(n)=>format!("{done} {n}"), None=>done.into() })
}
/// Ends a trial that has no verified target: its apply or its rollback died, or was never recorded. Nobody else
/// writes the GPU meanwhile, so what differs from the baseline is the trial's. The previous curve cannot be put
/// back over a half-written one, and leaving an overclock nobody confirmed is worse than stock. When not even stock
/// can be reached the trial stays "restoring": the worker and the next write try again.
fn recover(mut v:Value,why:&str) -> Result<String,String> {
    let r=if settled(&v).ok().as_ref()==Some(&v["baseline"]) { Ok("restored") } else { ops::retry(||to_stock(&v)).map(|()|"stock") };
    v["state"]=json!(r.as_ref().map_or("restoring",|s|*s));
    v["detail"]=json!(match &r { Err(e)=>format!("{why}; return to stock failed: {e}"), Ok("stock")=>format!("{why}; the GPU was returned to stock"), Ok(_)=>why.to_owned() });
    save(&v)?;
    r.map_err(|e|format!("GPU trial not ended yet, return to stock failed: {e}. Use Reset All if this stays"))
        .map(|s| if s=="stock" { "the GPU was returned to stock".into() } else { "the previous GPU settings are in place".into() })
}
fn to_stock(v:&Value) -> Result<(),String> {
    // Curve and cap, the VRAM offset every profile sets, and only those other limits the profile named.
    let r=ops::reset_trial_scoped(0,true,v["touch_mem_lock"]==true,None);
    let mut errors=r.errs;
    if let Some(mw)=v["baseline"]["power_mw"].as_u64().and_then(|x|u32::try_from(x).ok()) {
        if let Err(e)=set_power_mw(mw) { errors.push(format!("power limit: {e}")); }
    }
    if errors.is_empty() { Ok(()) } else { Err(errors.join("; ")) }
}
fn expired(v:&Value) -> Result<bool,String> { Ok(now()?>=v["deadline_ms"].as_i64().unwrap_or(0)) }
/// Ends a trial that is over. The caller holds the hardware and GPU locks. Ok(false): it still runs.
fn settle(v:Value) -> Result<bool,String> {
    match v["state"].as_str() {
        Some("pending"|"restoring") => recover(v,"The GPU write of this trial ended before its result was recorded").map(|_|true),
        Some("active") if expired(&v)? => rollback(v).map(|_|true),
        Some("active") => Ok(false),
        _ => Ok(true),
    }
}
pub fn decide(p:&Obj,keep:bool) -> Result<String,String> {
    let id=p.get("trial_request_id").and_then(Value::as_str).ok_or("Missing trial ID")?;
    let mut v=read()?.ok_or("No GPU trial")?;
    if v["request_id"]!=id || v["owner"]!=caller()? { return Err("Trial ownership mismatch".into()); }
    if v["state"]!="active" { return Err(format!("Trial is {}",v["state"])); }
    if keep && now()?<v["deadline_ms"].as_i64().unwrap_or(0) {
        if snapshot(&v)?!=v["target"] { return Err("Trial state changed; cannot keep".into()); }
        v["state"]=json!("kept"); save(&v)?; return Ok("Trial kept.".into());
    }
    rollback(v)
}
/// Before any GPU write but a stock reset. A trial that is over and whose worker is gone is ended first.
pub fn before_write() -> Result<(),String> {
    let Some(v)=read()? else { return Ok(()); };
    if settle(v)? { Ok(()) } else { Err("GPU trial pending: keep or revert it before another write".into()) }
}
fn unfinished() -> Result<Option<Value>,String> {
    Ok(read()?.filter(|v| matches!(v["state"].as_str(),Some("pending"|"active"|"restoring"))))
}
/// After Reset All. One that failed may have stopped half way, which is no foreign change: the trial ends at stock.
pub fn reset_all_ended(ok:bool) -> Result<(),String> {
    let Some(mut v)=unfinished()? else { return Ok(()); };
    v["state"]=json!(if ok {"superseded"} else {"restoring"});
    save(&v)
}
/// Before the curve reset after a driver fault: that one does not cover all a trial may have set.
pub fn stop() -> Result<(),String> {
    let Some(mut v)=unfinished()? else { return Ok(()); };
    v["state"]=json!("restoring");
    save(&v)?;
    recover(v,"The GPU curve was reset during this trial").map(drop)
}
pub fn worker(id:&str) -> Result<(),String> {
    if unsafe { libc::geteuid() }!=0 || !valid_id(id) { return Err("Invalid worker invocation".into()); }
    // No inherited GUI or pkexec pipe. Use the normal lock order; retry lock contention rather than write concurrently.
    let mut failures=0;
    loop {
        std::thread::sleep(Duration::from_millis(500));
        let Some(v)=read()? else { return Ok(()); };
        if v["request_id"]!=id { return Ok(()); }
        match v["state"].as_str() {
            Some("active") => if !expired(&v)? { continue; },
            // Its writer holds the GPU lock until it is done: once the lock is free, that process is gone.
            Some("pending"|"restoring") => if !matches!(ops::gpu_try_lock(),Ok(Some(_))) { continue; },
            _ => return Ok(()),
        }
        let Ok(_hardware)=centurion_helpers::calctx::recovery_lock() else { continue; };
        let Ok(_gpu)=ops::gpu_write_lock() else { continue; };
        if centurion_helpers::calibration_hold().is_some() { continue; }
        let Some(v)=read()? else { return Ok(()); };
        if v["request_id"]!=id { return Ok(()); }
        match settle(v) {
            Ok(true) => return Ok(()),
            Ok(false) => {}
            // Further and further apart, about four minutes in all; after that the next GPU write tries again.
            Err(e) => {
                failures+=1;
                if failures==8 { return Err(e); }
                drop((_gpu,_hardware));
                std::thread::sleep(Duration::from_secs(1<<failures));
            }
        }
    }
}
