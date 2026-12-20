//! Read-only CPU/package telemetry. Missing data stays missing; no GPU access.
use serde_json::{json, Value};
use std::{collections::BTreeMap, fs::{self, File}, io::Read, os::fd::FromRawFd,
    os::unix::fs::FileExt, path::{Path, PathBuf}};
use crate::bench::Rapl;

const MAX_CPUS: usize = 256;
const MAX_STATES: usize = 16;
const MAX_RUNS: usize = 64;
type Counters = BTreeMap<String, u64>;

fn number(path: &Path) -> Option<u64> { fs::read_to_string(path).ok()?.trim().parse().ok() }
fn dirs(root: &Path, prefix: &str) -> Vec<PathBuf> {
    let mut v: Vec<_> = fs::read_dir(root).into_iter().flatten().flatten().map(|e| e.path())
        .filter(|p| p.file_name().and_then(|n| n.to_str()).and_then(|n| n.strip_prefix(prefix))
            .is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()))).collect();
    v.sort(); v
}
fn counters(paths: &[(String, PathBuf)]) -> Counters {
    let all: Option<Counters> = paths.iter().map(|(k,p)| Some((k.clone(),number(p)?))).collect();
    all.unwrap_or_default()
}
fn delta(a: &Counters, b: &Counters) -> Option<u64> {
    if a.is_empty() || a.len()!=b.len() { return None; }
    a.iter().try_fold(0u64, |sum,(k,v)| sum.checked_add(b.get(k)?.checked_sub(*v)?))
}

// Linux perf_event_attr v0: 64 bytes, hardware counter, read_format includes
// enabled/running time. Read-only system-wide per CPU, no sampling or inheritance.
fn state_deltas(a:&Counters,b:&Counters)->Option<BTreeMap<String,u64>>{
    delta(a,b)?;
    let mut out=BTreeMap::<String,u64>::new();
    for (key,old) in a {
        let (_,state)=key.split_once('/')?;
        let n=b.get(key)?.checked_sub(*old)?;
        let sum=out.entry(state.to_owned()).or_default(); *sum=sum.checked_add(n)?;
    }
    Some(out)
}
fn perf(cpu: i32, config: u64) -> Option<File> {
    #[repr(C)]
    struct Attr { kind: u32, size: u32, config: u64, sample_period: u64,
        sample_type: u64, read_format: u64, flags: u64, wakeup: u32, bp_type: u32, bp_addr: u64 }
    let attr = Attr { kind: 0, size: 64, config, sample_period: 0, sample_type: 0,
        read_format: 3, flags: 0, wakeup: 0, bp_type: 0, bp_addr: 0 };
    let fd = unsafe { libc::syscall(libc::SYS_perf_event_open, &attr, -1i32, cpu, -1i32, 8u64) };
    (fd >= 0).then(|| unsafe { File::from_raw_fd(fd as i32) })
}
fn perf_read(mut f: &File) -> Option<[u64;3]> {
    let mut v = [0u8;24]; f.read_exact(&mut v).ok()?;
    Some(std::array::from_fn(|i| u64::from_ne_bytes(v[i*8..i*8+8].try_into().unwrap())))
}
fn msr_read(f: &File, reg: u64) -> Option<u64> {
    let mut v=[0u8;8]; (f.read_at(&mut v,reg).ok()? == 8).then(|| u64::from_le_bytes(v))
}
type ClockSample = Vec<([u64;3],[u64;3])>;
enum Clock { Perf(Vec<(File,File)>), Msr(Vec<File>), None }
impl Clock {
    fn new(cpus: &[PathBuf], dev: &Path) -> Self {
        if cpus.is_empty() { return Self::None; }
        let ids: Vec<i32> = cpus.iter().filter_map(|p|p.file_name()?.to_str()?.strip_prefix("cpu")?.parse().ok()).collect();
        if ids.len()!=cpus.len() {return Self::None;}
        if let Some(fds)=ids.iter().map(|&id| Some((perf(id,0)?,perf(id,9)?))).collect::<Option<Vec<_>>>() {return Self::Perf(fds);}
        if let Some(fds)=ids.iter().map(|id| File::open(dev.join(id.to_string()).join("msr")).ok()).collect::<Option<Vec<_>>>() {return Self::Msr(fds);}
        Self::None
    }
    fn sample(&self) -> Option<ClockSample> {
        match self {
            Self::Perf(fds)=>fds.iter().map(|(a,b)| Some((perf_read(a)?,perf_read(b)?))).collect(),
            Self::Msr(fds)=>fds.iter().map(|f|Some(([msr_read(f,0xe8)?,0,0],[msr_read(f,0xe7)?,0,0]))).collect(),
            Self::None=>None
        }
    }
    fn ratio(&self,a:&ClockSample,b:&ClockSample)->Option<f64>{
        if a.len()!=b.len() || a.is_empty(){return None;}
        let mut n=0f64; let mut d=0f64;
        for ((x,y),(xx,yy)) in a.iter().zip(b) {
            let value=|u:&[u64;3],v:&[u64;3]| -> Option<f64> {
                let count=v[0].checked_sub(u[0])? as f64;
                if matches!(self,Self::Perf(_)){
                    let enabled=v[1].checked_sub(u[1])? as f64;
                    let running=v[2].checked_sub(u[2])? as f64;
                    if enabled<=0.0 || running<0.99*enabled || running>enabled{return None;}
                    Some(count*enabled/running)
                }else{Some(count)}
            };
            n+=value(x,xx)?; d+=value(y,yy)?;
        }
        (d>0.0 && n>0.0).then_some(n/d).filter(|r|r.is_finite() && *r<20.0)
    }
}
fn pm_limits(v:&Value) -> BTreeMap<String,f64> {
    v["limits"].as_array().into_iter().flatten().filter_map(|v|{
        let name=v["name"].as_str()?;
        if !matches!(name,"PPT"|"STAPM"|"PPT fast"|"PPT slow"|"TDC"|"EDC"|"THM"){return None;}
        let pct=v["pct"].as_f64()?;
        (pct.is_finite() && (0.0..=1000.0).contains(&pct)).then(||(name.to_owned(),pct))
    }).collect()
}
pub struct Snapshot { online: bool, clock: Option<ClockSample>, freq: Counters, idle_time: Counters,
    idle_usage: Counters, throttle: Counters, energy: Option<Vec<u64>>, limits: BTreeMap<String,f64> }
pub struct Monitor { root: PathBuf, cpus: Vec<PathBuf>, clock: Clock, freq: Vec<(String,PathBuf)>,
    idle_time: Vec<(String,PathBuf)>, idle_usage: Vec<(String,PathBuf)>,
    throttle: Vec<(String,PathBuf)>, rapl: Rapl, pm: bool }
impl Default for Monitor {
    fn default() -> Self { Self::new() }
}
impl Monitor {
    pub fn new()->Self { Self::from_dirs(Path::new("/sys/devices/system/cpu"),Path::new("/sys/class/powercap"),Path::new("/dev/cpu"),true) }
    pub fn disabled()->Self { Self::from_dirs(Path::new("/nonexistent"),Path::new("/nonexistent"),Path::new("/nonexistent"),false) }
    fn from_dirs(root:&Path,power:&Path,dev:&Path,hardware:bool)->Self {
        let mut cpus=dirs(root,"cpu");
        cpus.retain(|p| number(&p.join("online"))!=Some(0));
        // Do not present a partial CPU population as whole-machine telemetry.
        if cpus.len()>MAX_CPUS{cpus.clear();}
        let mut m=Self { root:root.to_owned(), clock:if hardware{Clock::new(&cpus,dev)}else{Clock::None},cpus,
            freq:vec![],idle_time:vec![],idle_usage:vec![],throttle:vec![],rapl:Rapl::from_dir(power),pm:hardware };
        for p in &m.cpus {
            let cpu=p.file_name().unwrap().to_string_lossy();
            let f=p.join("cpufreq/scaling_cur_freq");
            if f.exists(){m.freq.push((cpu.to_string(),f));}
            for state in dirs(&p.join("cpuidle"),"state").into_iter().take(MAX_STATES){
                let k=format!("{cpu}/{}",state.file_name().unwrap().to_string_lossy());
                m.idle_time.push((k.clone(),state.join("time")));
                m.idle_usage.push((k,state.join("usage")));
            }
            // Core count is per logical CPU (SMT siblings can mirror it). Use
            // presence of any increase, not their sum as a count of events.
            let f=p.join("thermal_throttle/core_throttle_count");
            if f.exists(){m.throttle.push((cpu.to_string(),f));}
            let f=p.join("thermal_throttle/package_throttle_count");
            if f.exists(){m.throttle.push((format!("{cpu}/package"),f));}
        }
        m
    }
    pub fn snapshot(&self)->Snapshot{
        Snapshot{online:!self.cpus.is_empty() && dirs(&self.root,"cpu").into_iter().filter(|p|number(&p.join("online"))!=Some(0)).eq(self.cpus.iter().cloned()),clock:self.clock.sample(),freq:counters(&self.freq),idle_time:counters(&self.idle_time),
            idle_usage:counters(&self.idle_usage),throttle:counters(&self.throttle),energy:self.rapl.read(),
            limits:if self.pm{pm_limits(&crate::pmtable::sample())}else{BTreeMap::new()}}
    }
    pub fn finish(&self,a:Snapshot,secs:f64)->Value{
        let b=self.snapshot();
        let stable=a.online && b.online;
        let ratio=stable.then(||a.clock.as_ref().zip(b.clock.as_ref()).and_then(|(a,b)|self.clock.ratio(a,b))).flatten();
        let freq=stable && a.freq.len()==self.cpus.len() && !a.freq.is_empty() && a.freq.keys().eq(b.freq.keys());
        let khz=freq.then(||a.freq.values().chain(b.freq.values()).map(|v|*v as f64).sum::<f64>()/(2*a.freq.len()) as f64);
        let source=if ratio.is_some(){match self.clock{Clock::Perf(_)=>"perf_cycles_ref",Clock::Msr(_)=>"msr_aperf_mperf",Clock::None=>"unavailable"}}
            else if khz.is_some(){"scaling_cur_freq_endpoints"}else{"unavailable"};
        let joules=a.energy.as_ref().zip(b.energy.as_ref()).and_then(|(a,b)|self.rapl.joules(a,b));
        let throttled=stable.then(||delta(&a.throttle,&b.throttle).map(|n|n>0)).flatten();
        let mut limits=a.limits;
        for (key,pct) in b.limits {limits.entry(key).and_modify(|v|*v=v.max(pct)).or_insert(pct);}
        let capped=limits.values().any(|v|*v>=98.0);
        json!({"clock_source":source,"clock_ratio":ratio,"endpoint_khz":khz,
            "idle_time_us":stable.then(||delta(&a.idle_time,&b.idle_time)).flatten(),
            "idle_entries":stable.then(||delta(&a.idle_usage,&b.idle_usage)).flatten(),
            "idle_state_time_us":stable.then(||state_deltas(&a.idle_time,&b.idle_time)).flatten(),
            "idle_state_entries":stable.then(||state_deltas(&a.idle_usage,&b.idle_usage)).flatten(),
            "throttled":throttled,"limit_endpoint_pct":limits,"limit_capped":capped,
            "package_j":joules,"package_w":joules.filter(|_|secs>0.0).map(|j|j/secs),
            "seconds":secs})
    }
}
/// A recognized cap or throttle is nuisance evidence, not a new objective.
pub fn weight(v:&Value)->f64{if v["limit_capped"]==true || v["throttled"]==true{0.5}else{1.0}}
pub fn low_confidence(v:&Value)->bool{v["clock_ratio"].is_null()}
/// Bounded per-phase diagnostics. The count survives eviction; no signature
/// schema bump, and no raw per-CPU arrays are persisted.
#[derive(Default)]
pub struct History { records: std::collections::VecDeque<Value>, total:usize, capped:usize, low:usize }
impl History{
    pub fn push(&mut self,v:Value){
        self.total+=1; self.capped+=usize::from(weight(&v)<1.0);self.low+=usize::from(low_confidence(&v));
        if self.records.len()==MAX_RUNS{self.records.pop_front();}self.records.push_back(v);
    }
    pub fn report(&self)->Value{json!({"total":self.total,"limited":self.capped,"low_clock_confidence":self.low,"samples":self.records})}
    pub fn clear(&mut self){*self=Self::default();}
}

/// Estimate the preceding package-power budget, not the power of the candidate
/// probe itself. AMD's STAPM reading is already firmware-averaged; otherwise
/// use a time-weighted EWMA of RAPL package power divided by the long-term cap.
/// A missing/reset counter invalidates the estimate rather than implying idle.
#[derive(Default)]
pub struct Ewma { value: Option<f64> }
impl Ewma {
    pub fn update(&mut self, ratio: Option<f64>, elapsed: f64, tau: f64)->Option<f64>{
        self.value=match ratio.filter(|v|v.is_finite() && *v>=0.0 && *v<=20.0) {
            Some(v) if elapsed.is_finite() && elapsed>0.0 && tau.is_finite() && tau>0.0 => {
                let a=1.0-(-elapsed/tau).exp();
                Some(self.value.map_or(v,|old|old+a*(v-old)))
            }
            _=>None
        };
        self.value
    }
}
pub const BUDGET_GATE: f64=0.90;
pub const BUDGET_MAX_WAIT_S: u64=10;
pub struct BudgetMeter {
    rapl: Rapl, previous: Option<(Vec<u64>,std::time::Instant)>, ewma:Ewma,
    limit:Option<(f64,f64)>, hardware:bool, stapm_seen:bool, source:&'static str,
}
impl Default for BudgetMeter {
    fn default() -> Self { Self::new() }
}
impl BudgetMeter {
    pub fn new()->Self {
        let rapl=Rapl::from_dir(Path::new("/sys/class/powercap"));
        Self{rapl,previous:None,ewma:Ewma::default(),limit:None,hardware:true,stapm_seen:false,source:"unavailable"}
    }
    pub fn disabled()->Self {Self{rapl:Rapl::from_dir(Path::new("/nonexistent")),previous:None,ewma:Ewma::default(),limit:None,hardware:false,stapm_seen:false,source:"unavailable"}}
    pub fn sample(&mut self)->Option<f64>{
        if !self.hardware{return None;}
        let at=std::time::Instant::now();
        let now=self.rapl.read();
        let limits=self.rapl.long_term_budget();
        if limits!=self.limit {self.ewma=Ewma::default();self.previous=None;self.limit=limits;}
        let short=self.previous.as_ref().is_some_and(|(_,t)|at.duration_since(*t).as_secs_f64()<0.20) && now.is_some();
        let ratio=self.previous.as_ref().zip(now.as_ref()).zip(limits).and_then(|(((prev,t),cur),(watts,tau))|{
            let elapsed=at.duration_since(*t).as_secs_f64();
            let j=self.rapl.joules(prev,cur)?;
            (elapsed>0.0 && elapsed<=tau*4.0).then_some((j/elapsed/watts,elapsed,tau))
        });
        let ewma=if short{self.ewma.value}else{
            self.previous=now.map(|v|(v,at));
            if let Some((r,dt,tau))=ratio{self.ewma.update(Some(r),dt,tau)}else{self.ewma.update(None,1.0,1.0)}
        };
        let pm=crate::pmtable::sample();
        let stapm=pm_limits(&pm).get("STAPM").copied().map(|p|p/100.0);
        self.stapm_seen |= stapm.is_some();
        let value=if self.stapm_seen {stapm}else{ewma};
        self.source=if value.is_none(){"unavailable"}else if self.stapm_seen{"stapm"}else{"rapl_long_term_ewma"};
        value
    }
    pub fn source(&self)->&'static str{self.source}
    /// Do not extend the existing thermal gate without bound. Missing data
    /// bypasses the extra gate; Stop is honored at each poll.
    pub fn cool(&mut self, stopped:impl Fn()->bool)->(Option<f64>,f64){
        let t=std::time::Instant::now();
        let mut ratio=self.sample();
        while ratio.is_some_and(|v|v>=BUDGET_GATE) && t.elapsed()<std::time::Duration::from_secs(BUDGET_MAX_WAIT_S) && !stopped(){
            std::thread::sleep(std::time::Duration::from_millis(250));
            ratio=self.sample();
        }
        (ratio,t.elapsed().as_secs_f64())
    }
}

#[cfg(test)]
mod tests{
    use super::*;
    #[test]fn ewma_time_constant_and_missing(){
        let mut e=Ewma::default();
        assert_eq!(e.update(Some(1.0),1.0,60.0),Some(1.0));
        let v=e.update(Some(0.0),60.0,60.0).unwrap();
        assert!((v-(-1.0f64).exp()).abs()<1e-9);
        assert_eq!(e.update(None,1.0,60.0),None);
        assert_eq!(e.update(Some(0.5),1.0,60.0),Some(0.5));
    }
    #[test]fn missing_reset_and_delta(){
        let a=BTreeMap::from([("cpu0".into(),5)]);
        assert_eq!(delta(&a,&BTreeMap::from([("cpu0".into(),9)])),Some(4));
        assert_eq!(delta(&a,&BTreeMap::new()),None);
        assert_eq!(delta(&a,&BTreeMap::from([("cpu0".into(),2)])),None);
    }
    #[test]fn limits_and_weight(){
        let m=pm_limits(&json!({"limits":[{"name":"PPT","pct":98.0},{"name":"GPU","pct":100},{"name":"TDC","pct":-5}]}));
        assert_eq!(m.len(),1);assert_eq!(m["PPT"],98.0);
        assert_eq!(weight(&json!({"limit_capped":true})),0.5);
        assert_eq!(weight(&json!({})),1.0);
    }
    #[test]fn clock_ratios_reject_reset_and_multiplex(){
        let a=vec![([100,100,100],[100,100,100])];
        let b=vec![([300,200,200],[200,200,200])];
        assert_eq!(Clock::Perf(vec![]).ratio(&a,&b),Some(2.0));
        assert_eq!(Clock::Msr(vec![]).ratio(&a,&b),Some(2.0));
        let multiplex=vec![([300,200,120],[200,200,200])];
        assert_eq!(Clock::Perf(vec![]).ratio(&a,&multiplex),None);
        assert_eq!(Clock::Msr(vec![]).ratio(&b,&a),None);
    }
    #[test]fn bounded_history(){
        let mut h=History::default();for _ in 0..100{h.push(json!({"throttled":true}));}
        let r=h.report();assert_eq!(r["total"],100);assert_eq!(r["limited"],100);
        assert_eq!(r["samples"].as_array().unwrap().len(),64);
    }
    #[test]fn fake_sysfs_no_gpu_and_missing_not_zero(){
        let root=std::env::temp_dir().join(format!("centurion-runtel-{}",std::process::id()));
        let cpu=root.join("cpu0");let st=cpu.join("cpuidle/state0");fs::create_dir_all(&st).unwrap();
        fs::create_dir_all(cpu.join("cpufreq")).unwrap();
        fs::write(st.join("usage"),"12").unwrap();fs::write(st.join("time"),"100").unwrap();
        fs::write(cpu.join("cpufreq/scaling_cur_freq"),"2000000").unwrap();
        let power=root.join("power/intel-rapl:0"); fs::create_dir_all(&power).unwrap();
        fs::write(power.join("name"),"package-0").unwrap();fs::write(power.join("energy_uj"),"9000000").unwrap();
        fs::write(power.join("max_energy_range_uj"),"10000000").unwrap();
        fs::write(power.join("constraint_0_name"),"long_term").unwrap();
        fs::write(power.join("constraint_0_power_limit_uw"),"45000000").unwrap();
        fs::write(power.join("constraint_0_time_window_us"),"28000000").unwrap();
        let rapl=Rapl::from_dir(&root.join("power"));assert_eq!(rapl.long_term_budget(),Some((45.0,28.0)));
        fs::write(power.join("enabled"),"0").unwrap();assert_eq!(rapl.long_term_budget(),None);
        fs::write(power.join("enabled"),"1").unwrap();
        let m=Monitor::from_dirs(&root,&root.join("power"),&root.join("dev"),false);let a=m.snapshot();
        fs::write(st.join("usage"),"14").unwrap();fs::write(st.join("time"),"300").unwrap();
        fs::write(power.join("energy_uj"),"1000000").unwrap();
        let v=m.finish(a,1.0);assert_eq!(v["idle_time_us"],200);assert_eq!(v["idle_entries"],2);assert_eq!(v["idle_state_time_us"]["state0"],200);
        assert_eq!(v["clock_source"],"scaling_cur_freq_endpoints");assert_eq!(v["package_j"],2.0);assert_eq!(v["package_w"],2.0);
        assert!(v["throttled"].is_null());
        let a=m.snapshot();fs::remove_file(power.join("energy_uj")).unwrap();
        assert!(m.finish(a,1.0)["package_j"].is_null());let _=fs::remove_dir_all(root);
    }
}
