//! Family-specific RSMU and MP1 operations. Protocol reference: brauliobo/zensmu
//! a634ccf, hw/profiles and ops/{co,shaper,pbo}. Never accept user opcodes.
use super::*;
use serde::{Deserialize,Serialize};

#[derive(Clone,Debug,PartialEq,Serialize,Deserialize)]
#[serde(rename_all="snake_case")]
pub enum Setting { Shaper([[i8;3];5]), Igpu(i16), Fmax(u32),
    Ppt(u32), Tdc(u32), Edc(u32), Tctl(u32), Scalar(u32),
    Stapm(u32), Fast(u32), Slow(u32)
}

fn mobile(name:&str)->bool { matches!(name,"stapm"|"fast"|"slow") }

// Family::FireRange covers CPUID 1Ah/44h shared with Granite Ridge.
// A desktop command table must never be selected just by the PM buffer length.
fn granite() -> bool {
    if cpu_ids()!=Some((0x1a,0x44)) {return false}
    let info=crate::cpuinfo_head();
    let brand=info.lines().find_map(|l|l.strip_prefix("model name")?.split_once(':').map(|p|p.1)).unwrap_or("");
    brand.split_whitespace().any(|w|matches!(w,"9600X"|"9700X"|"9800X3D"|"9900X"|"9900X3D"|"9950X"|"9950X3D"))
}

fn igpu_ops(f:Family)->(u32,u32) {
    match f {
        Family::Cezanne=>(0xc6,0x53),
        Family::Rembrandt=>(0x30,0xb7),
        Family::DragonRange|Family::FireRange=>(0xd7,0xa7),
        Family::Phoenix|Family::HawkPoint|Family::StrixPoint|Family::KrackanPoint|Family::StrixHalo=>(0x20,0x1f),
    }
}

fn supports(f:Family,name:&str,desktop:bool)->bool {
    let range=matches!(f,Family::DragonRange|Family::FireRange);
    match name {
        "shaper"=>f==Family::FireRange,
        "igpu"=>true,
        "ppt"|"tdc"|"edc"|"tctl"|"fmax"|"scalar"|"factory"=>range,
        "stapm"|"fast"|"slow"=>!desktop && !matches!(f,Family::FireRange|Family::Cezanne),
        _=>false,
    }
}

// CPUID alone cannot distinguish mobile chiplets from the desktop dies.
fn mobile_chiplet(f:Family, brand:&str)->bool {
    brand.split_whitespace().any(|word| {
        let sku=word.strip_suffix("HX3D").or_else(||word.strip_suffix("HX"));
        sku.is_some_and(|id| id.len()==4 && id.bytes().all(|b|b.is_ascii_digit())
            && match f {
                Family::DragonRange => id.starts_with('7') || id.starts_with('8'),
                Family::FireRange => id.starts_with('9'),
                _=>false,
            })
    })
}
fn host_mobile_chiplet(f:Family)->bool {
    let info=crate::cpuinfo_head();
    let brand=info.lines().find_map(|l|l.strip_prefix("model name")?.split_once(':').map(|p|p.1)).unwrap_or("");
    mobile_chiplet(f,brand)
}
fn hx_version(f: Family, version: u32) -> bool {
    match f {
        Family::DragonRange => matches!(version,0x0054_0108|0x0054_0208),
        Family::FireRange => matches!(version,0x0062_0105|0x0062_0205|0x0062_1101|0x0062_1102|0x0062_1201|0x0062_1202),
        _ => false,
    }
}

fn platform_ready(f:Family)->bool {
    let info=crate::pmtable::diagnostics();
    let id=driver_codename(f);
    if info["driver_codename"].as_u64()!=Some(id as u64) ||
        !info["pm_table_min_bytes"].is_number() {return false}
    let Some(version)=crate::pmtable::read_version() else {return false};
    if host_mobile_chiplet(f) {
        return hx_version(f,version) && crate::pmtable::exact_layout(id,version);
    }
    f!=Family::FireRange || (granite() && matches!(version,0x0062_0105|0x0062_0205))
        || (crate::machine::verified_firmware() && version==0x0062_1202)
}

// ZenSMU dragon_range_capabilities: PPT and Fast PPT are the same
// control. Never replay a rejected operation on an alternate mailbox.
fn dragon_power(name:&str)->Option<u32> {
    match name {
        "ppt"|"fast"=>Some(0x3e),
        "stapm"=>Some(0x4f),
        "slow"=>Some(0x5f),
        _=>None,
    }
}

fn mailbox(name:&str)->Result<DriverMb,String> {
    let spec=host_spec()?;
    let dragon=spec.family==Family::DragonRange;
    if !supports(spec.family,name,granite()) || !platform_ready(spec.family)
        || (dragon && mobile(name) && !host_mobile_chiplet(spec.family)) {
        return Err("No matching CPU, driver and PM layout for this operation".into())
    }
    let use_mp1=mobile(name) || (dragon && name=="ppt");
    let kind=if use_mp1 {DriverMailbox::Mp1} else {DriverMailbox::Rsmu};
    let mb=DriverMb::open(spec,kind)?;
    if !matches!(mb.link,DriverLink::Atomic(_)) {return Err("Atomic /dev/ryzen_smu ioctl required (ryzen_smu 0.3 or newer)".into())}
    mb.selftest()?;
    Ok(mb)
}

pub fn inventory()->serde_json::Value {
    use serde_json::json;
    let Ok(spec)=host_spec() else {return json!({"supported":false})};
    let desktop=granite();
    let hx=host_mobile_chiplet(spec.family);
    let ready=crate::machine::check().is_ok() && kmod_usable() && platform_ready(spec.family)
        && std::path::Path::new("/dev/ryzen_smu").exists();
    let apu=integrated_display_present();
    let mut features=serde_json::Map::<String,serde_json::Value>::new();
    for name in ["shaper","igpu","ppt","tdc","edc","tctl","scalar","fmax","stapm","fast","slow"] {
        let mapped=supports(spec.family,name,desktop) && (name!="igpu" || apu)
            && (spec.family!=Family::DragonRange || !mobile(name) || hx);
        features.insert(name.into(),json!({"mapped":mapped,"probe_allowed":ready && mapped,
            "write_profile":ready && mapped && (hx || manual_profile(name)),
            "experimental_chiplet":ready && mapped && hx}));
    }
    json!({"family":if desktop {"Granite Ridge"} else {spec.name},"cpuid":cpu_ids(),
        "driver":crate::pmtable::diagnostics(),"features":features,"atomic_node":std::path::Path::new("/dev/ryzen_smu").exists()})
}

fn transaction(mb:&DriverMb, selector:u32, arg:u32) -> Result<DriverTransaction,String> {
    let DriverLink::Atomic(dev) = &mb.link else { return Err("Atomic driver required".into()) };
    let _guard = lock_bounded(&mb.lock)?;
    let mut tx = DriverTransaction {kind: mb.mailbox as u32, selector, status:0,args:[arg,0,0,0,0,0]};
    if unsafe { libc::ioctl(dev.as_raw_fd(),SMU_TRANSACTION,&mut tx) } != 0 {
        return Err(io::Error::last_os_error().to_string());
    }
    Ok(tx)
}

fn response(tx: DriverTransaction) -> Result<[u32;6],String> {
    if tx.status != RSP_OK { return Err(format!("SMU rejected operation ({:#x})",tx.status)); }
    Ok(tx.args)
}

fn command(mb:&DriverMb, selector:u32, arg:u32) -> Result<[u32;6],String> {
    response(transaction(mb,selector,arg)?)
}

// ZenSMU's Raphael/Granite profile defines explicit MP1 alternatives.
// Retry only a definitive unknown-command response (0xFE), not a timeout,
// I/O failure, prerequisite rejection or generic failure: that write may
// have reached hardware. Dragon Range PPT remains MP1-first/only here.
fn pbo_mp1_alternative(name:&str)->Option<u32> {
    match name {"ppt"=>Some(0x3e),"tdc"=>Some(0x3c),"edc"=>Some(0x3d),
        "tctl"=>Some(0x3f),"scalar"=>Some(0x2f),_=>None}
}
fn pbo_command(mb:&DriverMb,name:&str,opcode:u32,arg:u32)->Result<(),String> {
    let tx=transaction(mb,opcode,arg)?;
    if tx.status==0xfe && matches!(mb.mailbox,DriverMailbox::Rsmu) && chiplet_trial(name) {
        if let Some(op)=pbo_mp1_alternative(name) {
            let alternate=DriverMb::open(host_spec()?,DriverMailbox::Mp1)?;
            if !matches!(alternate.link,DriverLink::Atomic(_)) {return Err("Atomic MP1 required".into())}
            alternate.selftest()?;
            return command(&alternate,op,arg).map(|_|());
        }
    }
    response(tx).map(|_|())
}

// Fused values are informational. Never use them as a rollback target.
pub fn factory_limits()->Result<serde_json::Value,String> {
    let mb=mailbox("factory")?;
    let read=|op|command(&mb,op,0).ok().map(|w|w[0]);
    let fused=|op|read(op).map(|v|if v>=1000 {v as f64/1000.0} else {v as f64})
        .filter(|v|(1.0..=600.0).contains(v));
    let scalar=read(0x6d).map(f32::from_bits).filter(|v|(1.0..=10.0).contains(v));
    // Additional optional AM5 queries from ZenSMU ops/pbo.rs.
    // A rejected query is unknown, not false or zero.
    let flag=|op|read(op).and_then(|v|match v {0=>Some(false),1=>Some(true),_=>None});
    let sustained=DriverMb::open(host_spec()?,DriverMailbox::Mp1).ok()
        .filter(|m|matches!(m.link,DriverLink::Atomic(_)) && m.selftest().is_ok())
        .and_then(|m|command(&m,0x23,0).ok()).map(|a|a[0]);
    Ok(serde_json::json!({"fused_ppt_w":fused(0xd9),"fused_tdc_a":fused(0xdb),
        "fused_edc_a":fused(0xdc),"fused_apu_slow_w":fused(0xda),
        "scalar":scalar,"fmax_mhz":read(0x6e).filter(|v|(1000..=6500).contains(v)),
        "overclockable":flag(0x6f),"expo_active":flag(0x35),"ln2_mode":flag(0xdd),
        "tdp_w":sustained.map(|v|(v>>16)&0xff).filter(|&v|v>0),
        "tjmax_c":sustained.map(|v|v&0xff).filter(|v|(40..=115).contains(v))}))
}

fn limit(name:&str)->Result<u32,String> {
    crate::pmtable::exact_limits().and_then(|v|v.into_iter().find(|(k,_)|*k==name))
        .map(|(_,n)|n).ok_or_else(||format!("Missing or fractional {name} baseline"))
}

/// The qualification inventory counts only in a root-owned directory nobody else can write.
fn root_only_dir(path:&str) -> bool {
    use std::os::unix::fs::MetadataExt;
    std::fs::symlink_metadata(path).is_ok_and(|m| m.is_dir() && m.uid() == 0 && m.mode() & 0o022 == 0)
}

/// The APU's own display function: AMD, display class, and directly behind
/// the internal GPP bridge 00:08.x of the root complex. A discrete card or an
/// eGPU (slot bridge, Thunderbolt/USB4 chain) never matches.
fn integrated_display_present() -> bool {
    std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().filter_map(Result::ok).any(|d| {
        let field = |key:&str| std::fs::read_to_string(d.path().join(key)).unwrap_or_default();
        let real = std::fs::canonicalize(d.path()).unwrap_or_default();
        is_apu_display(&real.to_string_lossy(), field("vendor").trim(), field("class").trim())
    })
}

pub(crate) fn is_apu_display(path:&str, vendor:&str, class:&str) -> bool {
    let parts: Vec<&str> = path.trim_end_matches('/').split('/').collect();
    let n = parts.len();
    vendor == "0x1002" && class.starts_with("0x03") && n >= 3
        && parts[n-3].starts_with("pci0000:") && parts[n-2].len() == 12 && parts[n-2].starts_with("0000:00:08.")
}

// A kept trial becomes the next trial's baseline, so a live-relative window alone
// would let repeated keeps ratchet a limit up to the absolute ceiling. Raising stops
// at ZenSMU's soft limits (safety/bounds: PPT 230 W, TDC 180 A, EDC 240 A);
// a firmware value already above one is kept but never raised. Scalar has its own
// fixed 1-7 window in bounds_at().
fn soft_ceiling(s:&Setting)->i64 {
    match s {Setting::Ppt(_)=>230, Setting::Tdc(_)=>180, Setting::Edc(_)=>240, _=>i64::MAX}
}

/// AMD's largest Max CPU Boost Clock Override on Zen 4 and Zen 5 (the AOD
/// "Set CCLK Fmax" range on the 16AFR10H ends at +200).
const BOOST_OVERRIDE_MHZ:i64=200;
const FMAX_BOOT_FILE:&str="/var/lib/centurion/fmax-boot.json";

/// Highest Fmax the SMU accepts: stock + 200. The Fmax the SMU starts with
/// already holds the BIOS override (PBO on: 5450 + 200 = 5650), so
/// stock = boot Fmax - override. None (no increase) when either is unknown.
fn fmax_ceiling()->Option<i64> {
    fmax_from(fmax_boot()?,boost_override())
}
fn fmax_from(boot:i64,boost:Option<i64>)->Option<i64> {
    // A negative or larger-than-possible override does not fit this model.
    let boost=boost.filter(|b|(0..=BOOST_OVERRIDE_MHZ).contains(b))?;
    let stock=boot-boost;
    (1000..=6500).contains(&stock).then_some(stock+BOOST_OVERRIDE_MHZ)
}

/// Fmax as the SMU started this boot, recorded on the first call of the boot.
/// send() calls it before every Fmax write, so a kept lower Fmax cannot pull
/// the ceiling down.
fn fmax_boot()->Option<i64> {
    let boot=crate::bootguard::boot_id();
    if boot.is_empty() {return None}
    let saved=crate::read_root_file(FMAX_BOOT_FILE,256)
        .and_then(|s|serde_json::from_str::<serde_json::Value>(&s).ok());
    if let Some(v)=saved.filter(|v|v["boot_id"]==boot.as_str()) {return v["fmax_mhz"].as_i64()}
    let Ok(Setting::Fmax(live))=Setting::read("fmax") else {return None};
    crate::secure_dir("/var/lib/centurion").ok()?;
    crate::write_root_file(FMAX_BOOT_FILE,serde_json::json!({"boot_id":boot,"fmax_mhz":live}).to_string().as_bytes()).ok()?;
    Some(live.into())
}

/// BIOS Fmax override in MHz: the Lenovo boost override (WQA6 1, ignored
/// while BIOS OC mode is off) plus the AMD AOD CCLK Fmax offset. The Lenovo
/// value is the stored one; a change waits for the next boot, so it is
/// wrong until the reboot. None if either cannot be read.
fn boost_override()->Option<i64> {
    let fw=crate::legion_wmi::fw_oc_status();
    let lenovo=match fw["bios_oc_mode"].as_u64()? {
        0=>0,
        _=>fw["tunes"]["boost_mhz"]["value"].as_i64()?,
    };
    Some(lenovo+crate::aod_inventory::cclk_fmax_offset()?)
}

fn chiplet_trial(name:&str)->bool {
    let Ok(spec)=host_spec() else {return false};
    host_mobile_chiplet(spec.family) && supports(spec.family,name,false) && name!="factory"
        && (name!="igpu" || integrated_display_present())
        && crate::machine::check().is_ok() && platform_ready(spec.family)
        && kmod_usable() && std::path::Path::new("/dev/ryzen_smu").exists()
}



fn qualified_name(name:&str)->bool {
    chiplet_trial(name) || (crate::machine::check().is_ok() && manual_profile(name))
}

fn manual_profile(name:&str)->bool {
        let bios=std::fs::read_to_string("/sys/class/dmi/id/bios_version").unwrap_or_default();
        let fw=std::fs::read_to_string(format!("{KMOD_DIR}/version")).unwrap_or_default();
        let Some((family,model))=cpu_ids() else {return false};
        let Some(pm)=crate::pmtable::read_version() else {return false};
        let product=std::fs::read_to_string("/sys/class/dmi/id/product_name").unwrap_or_default();
        let mt=if crate::machine::verified_firmware() && !granite() {"83RU"} else {product.trim()};
        if !root_only_dir("/etc/centurion") {return false}
        if [mt,bios.trim(),fw.trim()].iter().any(|v|v.is_empty() || v.chars().any(char::is_whitespace)) {return false}
        crate::read_root_file("/etc/centurion/verified-rsmu",4096)
            .is_some_and(|s| s.lines().any(|line| line == format!("{mt} {} {family}:{model} {} {pm:08x} {}",bios.trim(),fw.trim(),name)))
    }

impl Setting {
    pub fn name(&self) -> &'static str {
        match self {Self::Shaper(_)=>"shaper",Self::Igpu(_)=>"igpu",Self::Fmax(_)=>"fmax",
            Self::Ppt(_)=>"ppt",Self::Tdc(_)=>"tdc",Self::Edc(_)=>"edc",Self::Tctl(_)=>"tctl",
            Self::Scalar(_)=>"scalar",Self::Stapm(_)=>"stapm",Self::Fast(_)=>"fast",Self::Slow(_)=>"slow"}
    }
    fn valid(&self) -> bool {
        match self {
            Self::Shaper(rows)=>rows.iter().flatten().all(|v| (-50..=30).contains(v)),
            Self::Igpu(v)=>(-30..=20).contains(v),
            Self::Fmax(v)=>(1000..=6500).contains(v),
            Self::Ppt(v)=>(10..=250).contains(v),
            Self::Tdc(v)|Self::Edc(v)=>(10..=400).contains(v),
            Self::Tctl(v)=>(50..=105).contains(v),
            Self::Scalar(v)=>(1..=10).contains(v),
            Self::Stapm(v)|Self::Slow(v)|Self::Fast(v)=>(5..=200).contains(v),
        }
    }
    pub fn allowed(&self, baseline:&Self) -> bool {
        if !self.valid() || !baseline.valid() || matches!(self,Self::Tctl(96..)) {return false}
        match (self,baseline) {
            (Self::Shaper(a),Self::Shaper(b))=>a.iter().flatten().zip(b.iter().flatten())
                .all(|(&v,&old)| v == old || ((-20..=0).contains(&v) && v.abs_diff(old)<=5)),
            (Self::Igpu(v),Self::Igpu(old))=>(-15..=0).contains(v) && v.abs_diff(*old)<=5,
            (Self::Fmax(v),Self::Fmax(old))=>v <= old && *old-*v <= 300,
            (Self::Ppt(v),Self::Ppt(old))|(Self::Tdc(v),Self::Tdc(old))|
            (Self::Edc(v),Self::Edc(old))|(Self::Tctl(v),Self::Tctl(old))|
            (Self::Stapm(v),Self::Stapm(old))|(Self::Fast(v),Self::Fast(old))|
            (Self::Slow(v),Self::Slow(old))=>v<=old && old-v<=5 && *v*10>=*old*9,
            (Self::Scalar(v),Self::Scalar(old))=>v<=old && old-v<=1,
            _=>false
        }
    }
    /// The two mobile chiplet families can take bounded adjustments in either
    /// direction. All other families retain their conservative manual profile.
    pub fn experimental_chiplet(&self)->bool {chiplet_trial(self.name())}
    pub fn permits(&self, baseline:&Self)->bool {
        self.allowed_for(baseline,self.experimental_chiplet())
    }
    fn allowed_for(&self,baseline:&Self,chiplet:bool)->bool {
        if !chiplet {return self.allowed(baseline)}
        if !self.valid() || !baseline.valid() || self.name()!=baseline.name() {return false}
        match (self,baseline) {
            (Self::Shaper(a),Self::Shaper(b))=>a.iter().flatten().zip(b.iter().flatten())
                .all(|(&v,&old)| v==old || ((-35..=20).contains(&v) && v.abs_diff(old)<=5)),
            _=>matches!((self.scalar(),baseline.bounds(true)),(Some(v),Some((lo,hi))) if (lo..=hi).contains(&v)),
        }
    }

    // Send the same window to Qt that the privileged helper enforces.
    pub fn trial_bounds(&self)->Option<(i64,i64)> {
        let hx=self.experimental_chiplet();
        let (lo,hi)=self.bounds(hx)?;
        if !hx {return Some((lo,hi))}
        let dragon=host_spec().ok()?.family==Family::DragonRange;
        self.related_window(lo,hi,dragon,|key|limit(key).ok().map(i64::from))
    }
    fn related_window(&self,lo:i64,hi:i64,dragon:bool,read:impl Fn(&str)->Option<i64>)->Option<(i64,i64)> {
        let (min,max)=match self {
            Self::Ppt(_) if dragon => (lo.max(read("PPT slow")?),hi),
            Self::Fast(_) => (lo.max(read("PPT slow")?),hi),
            Self::Slow(_) => (lo.max(read("STAPM")?),hi.min(read(if dragon {"PPT"} else {"PPT fast"})?)),
            Self::Stapm(_) => (lo,hi.min(read("PPT slow")?)),
            Self::Edc(_) => (lo.max(read("TDC")?),hi),
            Self::Tdc(_) => (lo,hi.min(read("EDC")?)),
            _=>(lo,hi),
        };
        (min<=max).then_some((min,max))
    }
    fn bounds(&self,hx:bool)->Option<(i64,i64)> {
        let ceiling=if hx && matches!(self,Self::Fmax(_)) {fmax_ceiling()} else {None};
        self.bounds_at(hx,ceiling)
    }
    /// `fmax_ceiling`: the highest Fmax the SMU accepts, if known (see fmax_ceiling()).
    fn bounds_at(&self,hx:bool,fmax_ceiling:Option<i64>)->Option<(i64,i64)> {
        let n=self.scalar()?;
        // Mobile chiplets: power and current limits move up to 40 units per trial.
        let power=if hx {40} else {5.min(n/10)};
        let (floor,ceiling,step)=match self {
            Self::Igpu(_)=>return Some(if hx {((n-5).max(-30),(n+5).min(20))}
                else {((n-5).max(-15).min(n),(n+5).min(0).max(n))}),
            // An unknown ceiling allows no increase. A live value above the
            // ceiling can be kept or lowered, never raised.
            Self::Fmax(_) if hx=>return Some(((n-200).max(1000),(n+200).min(6500).min(fmax_ceiling.unwrap_or(n).max(n)))),
            // Fixed windows; a live value outside one can be kept, never pushed further out.
            Self::Tctl(_) if hx=>return Some((79.min(n),100.max(n))),
            Self::Scalar(_) if hx=>return Some((1,7.max(n))),
            Self::Fmax(_)=>(1000,6500,300),
            Self::Ppt(_)=>(10,250,power),
            Self::Fast(_)|Self::Slow(_)|Self::Stapm(_)=>(5,200,power),
            Self::Tdc(_)|Self::Edc(_)=>(10,400,power),
            // Some laptops ship a 100 C limit. Preserve it for rollback,
            // never use a high factory value to authorize an increase.
            Self::Tctl(_)=>(50,n.max(95),5.min(n/10)),
            Self::Scalar(_)=>(1,10,1),
            Self::Shaper(_)=>return None,
        };
        Some(((n-step).max(floor),if hx {(n+step).min(ceiling).min(soft_ceiling(self).max(n))} else {n}))
    }
    pub fn read(name:&str)->Result<Self,String> {
        let mb=mailbox(name)?;
        let value=match name {
            "ppt"=>Self::Ppt(limit("PPT")?), "tdc"=>Self::Tdc(limit("TDC")?),
            "edc"=>Self::Edc(limit("EDC")?), "tctl"=>Self::Tctl(limit("THM")?),
            "stapm"=>Self::Stapm(limit("STAPM")?), "fast"=>Self::Fast(limit(if host_spec()?.family==Family::DragonRange {"PPT"} else {"PPT fast"})?),
            "slow"=>Self::Slow(limit("PPT slow")?),
            "scalar"=>{
                let scalar=f32::from_bits(command(&mb,0x6d,0)?[0]);
                if !scalar.is_finite() || scalar.fract()!=0.0 {return Err("Invalid scalar".into())}
                Self::Scalar(scalar as u32)
            }
            _=>{
        let op = match name {
            "shaper"=>0x84, "fmax"=>0x6e,
            "igpu" if integrated_display_present()=>igpu_ops(host_spec()?.family).0,
            _=>return Err("Unknown or unavailable feature".into())
        };
        let words=command(&mb,op,0)?;
        match name {
            "shaper"=>Self::Shaper(std::array::from_fn(|i| {
                let [_,a,b,c]=words[i].to_le_bytes(); [a as i8,b as i8,c as i8]
            })),
            "igpu"=>Self::Igpu(words[0] as i16),
            _=>Self::Fmax(words[0])
        }
            }
        };
        if value.valid() {Ok(value)} else {Err("Invalid RSMU readback".into())}
    }
    // Runtime HX detection and manual profiles are independent of ordinary CO.
    pub fn qualified(&self)->bool {
        qualified_name(self.name())
    }
    pub fn check_related_limits(&self)->Result<(),String> {
        let Some(n)=self.scalar() else {return Ok(())};
        let dragon=host_spec()?.family==Family::DragonRange && host_mobile_chiplet(Family::DragonRange);
        self.related_window(n,n,dragon,|key|limit(key).ok().map(i64::from))
            .map(|_|()).ok_or_else(||"Related limit missing or target crosses an active limit".into())
    }
    // After an interrupted row write, each row must be ours or the original.
    pub fn owns(&self,original:&Self,live:&Self)->bool {
        match (self,original,live) {
            (Self::Shaper(target),Self::Shaper(old),Self::Shaper(now))=>
                (0..5).all(|i|now[i]==target[i] || now[i]==old[i]),
            _=>live==self || live==original,
        }
    }
    /// Every value lies between `a` and `b` (inclusive): a full, partial or
    /// clamped step of the change from `a` to `b`.
    pub fn between(&self, a:&Self, b:&Self)->bool {
        let within=|v:i64,x:i64,y:i64| (x.min(y)..=x.max(y)).contains(&v);
        match (self,a,b) {
            (Self::Shaper(v),Self::Shaper(x),Self::Shaper(y))=>v.iter().flatten().zip(x.iter().flatten()).zip(y.iter().flatten())
                .all(|((&v,&x),&y)| within(v.into(),x.into(),y.into())),
            (Self::Shaper(_),_,_)=>false,
            _=>a.name()==self.name() && b.name()==self.name()
                && matches!((self.scalar(),a.scalar(),b.scalar()),(Some(v),Some(x),Some(y)) if within(v,x,y)),
        }
    }
    fn scalar(&self)->Option<i64> {
        match self {
            Self::Shaper(_)=>None,
            Self::Igpu(v)=>Some((*v).into()),
            Self::Fmax(v)|Self::Ppt(v)|Self::Tdc(v)|Self::Edc(v)|Self::Tctl(v)|Self::Scalar(v)|
            Self::Stapm(v)|Self::Fast(v)|Self::Slow(v)=>Some((*v).into()),
        }
    }
    pub fn preflight_write(&self)->Result<(),String> {
        if !self.valid() || !self.qualified() {return Err("Invalid or unavailable advanced write".into())}
        mailbox(self.name()).map(|_|())
    }
    pub fn write(&self)->Result<(),String> {
        self.check_related_limits()?;
        self.send(false)
    }
    pub fn restore(&self)->Result<(),String> {
        self.send(true)
    }
    fn send(&self, restoring:bool)->Result<(),String> {
        if !self.valid() {return Err("Invalid advanced value".into());}
        if !restoring && !self.qualified() {return Err("Qualification missing".into())}
        // Record the boot Fmax before Centurion changes it (see fmax_ceiling).
        if matches!(self,Self::Fmax(_)) {let _=fmax_boot();}
        let mb=mailbox(self.name())?;
        if host_spec()?.family==Family::DragonRange {
            if let Some(op)=dragon_power(self.name()) {
                if !matches!(mb.mailbox,DriverMailbox::Mp1) {return Err("Dragon power requires MP1".into())}
                let watts=self.scalar().ok_or("Missing power target")? as u32;
                return command(&mb,op,watts*1000).map(|_|());
            }
        }
        let mut failure = None;
        match self {
            Self::Shaper(rows)=>for (i,&[a,b,c]) in rows.iter().enumerate() {
                let payload=u32::from_le_bytes([0x80|i as u8,a as u8,b as u8,c as u8]);
                if let Err(error)=command(&mb,0xa6,payload) {
                    if !restoring { return Err(error); }
                    failure.get_or_insert(error);
                }
            },
            Self::Igpu(v)=>{command(&mb,igpu_ops(host_spec()?.family).1,*v as u16 as u32)?;},
            Self::Ppt(v)=>{pbo_command(&mb,"ppt",0x56,*v*1000)?;},
            Self::Tdc(v)=>{pbo_command(&mb,"tdc",0x57,*v*1000)?;},
            Self::Edc(v)=>{pbo_command(&mb,"edc",0x58,*v*1000)?;},
            Self::Tctl(v)=>{pbo_command(&mb,"tctl",0x59,*v)?;},
            Self::Scalar(v)=>{pbo_command(&mb,"scalar",0x5b,*v*100)?;},
            Self::Stapm(v)=>{command(&mb,0x14,*v*1000)?;},
            Self::Fast(v)=>{command(&mb,0x15,*v*1000)?;},
            Self::Slow(v)=>{command(&mb,0x16,*v*1000)?;},
            Self::Fmax(v)=>{command(&mb,0x70,*v)?;},
        }
        failure.map_or(Ok(()), Err)
    }
    pub fn verify_against(&self,old:&Self)->Result<(),String> {
        let mut previous=None;
        for ms in [150,350,500] {
            std::thread::sleep(Duration::from_millis(ms));
            let live=Self::read(self.name()).map_err(|_|"unavailable")?;
            if previous.as_ref().is_some_and(|v|v!=&live) && &live!=self {
                return Err("conflict".into());
            }
            previous=Some(live);
        }
        match previous {
            Some(ref v) if v==self=>Ok(()),
            Some(ref v) if v!=old && v.between(old,self)=>Err("clamped".into()),
            _=>Err("mismatch".into())
        }
    }
    pub fn verify(&self)->Result<(),String> {
        let mut first=None;
        for ms in [150,350] {
            std::thread::sleep(std::time::Duration::from_millis(ms));
            let live=Self::read(self.name()).map_err(|_|"unavailable")?;
            if first.as_ref().is_some_and(|a| a != &live) && &live != self {return Err("conflict".into())}
            first=Some(live);
        }
        if first.as_ref()==Some(self) {Ok(())} else {Err("mismatch".into())}
    }
}

#[cfg(test)]
mod tests {
    use super::Setting::*;
    #[test]
    fn family_boundaries() {
        use super::{supports,igpu_ops,Family::*};
        assert!(supports(FireRange,"shaper",true));
        assert!(!supports(DragonRange,"shaper",false));
        assert!(!supports(StrixPoint,"shaper",false));
        assert!(!supports(FireRange,"stapm",false));
        assert!(supports(DragonRange,"ppt",false));
        assert_eq!(igpu_ops(Rembrandt),(0x30,0xb7));
        assert_eq!(igpu_ops(Phoenix),(0x20,0x1f));
    }
    #[test]
    fn bounded_trials() {
        assert!(Ppt(95).allowed(&Ppt(100)));
        assert!(!Ppt(94).allowed(&Ppt(100)));
        assert!(!Scalar(2).allowed(&Scalar(1)));
        assert!(!Fast(20).allowed(&Slow(21)));
        assert!(Ppt(95).owns(&Ppt(100),&Ppt(95)));
        assert!(!Ppt(95).owns(&Ppt(100),&Ppt(97)));
        assert!(!Stapm(15).allowed(&Stapm(20)));
        assert!(Fmax(4900).allowed(&Fmax(5000)));
        assert!(!Fmax(5100).allowed(&Fmax(5000)));
        assert!(!Fmax(4600).allowed(&Fmax(5000)));
        assert!(Igpu(-5).allowed(&Igpu(0)));
        assert!(!Igpu(-6).allowed(&Igpu(0)));
        assert!(!Igpu(0).allowed(&Fmax(5000)));
        let mut matrix=[[0i8;3];5];
        matrix[4][2] = -5;
        assert!(Shaper(matrix).allowed(&Shaper([[0;3];5])));
        let mut mixed=matrix;
        mixed[0][0] = -2;
        assert!(Shaper(mixed).owns(&Shaper([[0;3];5]),&Shaper(matrix)));
        assert!(!Shaper(matrix).owns(&Shaper([[0;3];5]),&Shaper(mixed)));
        matrix[4][2] = -21;
        assert!(!Shaper(matrix).allowed(&Shaper([[0;3];5])));
        assert!(serde_json::from_str::<super::Setting>(r#"{"shaper":[[0,0,0]]}"#).is_err());
    }
    #[test]
    fn igpu_topology() {
        use super::is_apu_display as apu;
        assert!(apu("/sys/devices/pci0000:00/0000:00:08.1/0000:c5:00.0", "0x1002", "0x030000"));
        assert!(!apu("/sys/devices/pci0000:00/0000:00:01.1/0000:01:00.0", "0x1002", "0x030000"), "discrete AMD card");
        assert!(!apu("/sys/devices/pci0000:00/0000:00:08.1/0000:c5:00.0/0000:c6:00.0/0000:c7:00.0", "0x1002", "0x030000"), "eGPU chain");
        assert!(!apu("/sys/devices/pci0000:00/0000:00:03.1/0000:62:00.0/0000:63:01.0/0000:65:00.0", "0x1002", "0x038000"), "USB4 eGPU");
        assert!(!apu("/sys/devices/pci0000:00/0000:00:08.1/0000:c5:00.0", "0x10de", "0x030000"), "NVIDIA");
        assert!(!apu("/sys/devices/pci0000:00/0000:00:08.1/0000:c5:00.1", "0x1002", "0x040300"), "HDMI audio");
    }
    #[test]
    fn between_marks_own_values() {
        assert!(Fmax(4800).between(&Fmax(5000),&Fmax(4700)));
        assert!(!Fmax(5100).between(&Fmax(5000),&Fmax(4700)), "raised by another tool");
        assert!(Igpu(-3).between(&Igpu(0),&Igpu(-5)));
        assert!(!Igpu(-8).between(&Igpu(0),&Igpu(-5)));
        let (base, mut target) = ([[0i8;3];5], [[0i8;3];5]);
        target[0] = [-5,-5,-5]; target[3] = [-4,-4,-4];
        let mut partial = base; partial[0] = target[0];
        assert!(Shaper(partial).between(&Shaper(base),&Shaper(target)), "row 0 written, row 3 failed");
        partial[1][1] = 7;
        assert!(!Shaper(partial).between(&Shaper(base),&Shaper(target)));
        assert!(!Igpu(0).between(&Fmax(1),&Fmax(2)));
        assert!(Ppt(118).between(&Ppt(120),&Ppt(115)), "clamped PBO step");
        assert!(!Ppt(125).between(&Ppt(120),&Ppt(115)));
        assert!(!Tdc(118).between(&Ppt(120),&Ppt(115)));
        assert!(Slow(40).between(&Slow(42),&Slow(40)));
    }
}

#[cfg(test)]
mod hardening_tests {
    use super::Setting::{self, *};
    #[test]
    fn shaper_bounds() {
        let base = [[0i8;3];5];
        let with = |r: usize, c: usize, v: i8| { let mut m = base; m[r][c] = v; Shaper(m) };
        assert!(with(0,0,-5).allowed(&Shaper(base)));
        assert!(!with(0,0,-6).allowed(&Shaper(base)), "step > 5");
        assert!(!with(0,0,1).allowed(&Shaper(base)), "positive change");
        let mut deep = base; deep[2][1] = -18;
        let mut deeper = deep; deeper[2][1] = -20;
        assert!(Shaper(deeper).allowed(&Shaper(deep)));
        deeper[2][1] = -21;
        assert!(!Shaper(deeper).allowed(&Shaper(deep)), "below -20");
        // Unchanged cells outside the trial window stay allowed.
        let mut odd = base; odd[4][2] = 25;
        let mut next = odd; next[0][0] = -3;
        assert!(Shaper(next).allowed(&Shaper(odd)));
        // Moving an out-of-window cell back towards the window is refused.
        let mut low = base; low[1][1] = -30;
        let mut up = low; up[1][1] = -25;
        assert!(!Shaper(up).allowed(&Shaper(low)));
    }
    #[test]
    fn igpu_and_fmax_bounds() {
        assert!(Igpu(-15).allowed(&Igpu(-10)));
        assert!(!Igpu(-16).allowed(&Igpu(-11)));
        assert!(!Igpu(1).allowed(&Igpu(0)));
        assert!(Fmax(4700).allowed(&Fmax(5000)));
        assert!(!Fmax(4699).allowed(&Fmax(5000)));
        assert!(Fmax(5000).allowed(&Fmax(5000)));
        assert!(!Fmax(999).allowed(&Fmax(1200)), "below valid range");
        assert!(!Fmax(5000).allowed(&Igpu(0)));
    }
    #[test]
    fn json_shapes() {
        assert!(serde_json::from_str::<Setting>(r#"{"shaper":[[0,0,0],[0,0,0],[0,0,0],[0,0,0]]}"#).is_err());
        assert!(serde_json::from_str::<Setting>(r#"{"shaper":[[0,0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0]]}"#).is_err());
        assert!(serde_json::from_str::<Setting>(r#"{"igpu":70000}"#).is_err());
        assert!(serde_json::from_str::<Setting>(r#"{"fmax":-1}"#).is_err());
        assert!(serde_json::from_str::<Setting>(r#"{"igpu":"-5"}"#).is_err());
        assert!(serde_json::from_str::<Setting>(r#"{"shaper":[[-200,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0]]}"#).is_err());
    }
}

// Review ada3751 (items 42, 43, 44): family boundaries and command pairs against
// brauliobo/zensmu aca7428 hw/profiles/mod.rs (apu1_base, apu1_rembrandt, apu1_phoenix,
// apu1_strix, apu1_strix_halo, zen4_desktop, dragon_range_capabilities, zen5_desktop).
#[cfg(test)]
mod review_ada3751 {
    use super::{supports,igpu_ops,Family,Family::*};
    const ALL: &[Family] = &[Cezanne,Rembrandt,Phoenix,HawkPoint,StrixPoint,KrackanPoint,StrixHalo,DragonRange,FireRange];

    #[test]
    fn igpu_pairs_match_zensmu() {
        let want = |f: Family| match f {
            Cezanne => (0xc6, 0x53),                 // get RSMU 0xC6, set RSMU 0x53 (MP1 0x64 alternative unused)
            Rembrandt => (0x30, 0xb7),
            Phoenix | HawkPoint | StrixPoint | KrackanPoint | StrixHalo => (0x20, 0x1f),
            DragonRange | FireRange => (0xd7, 0xa7), // zen4_desktop, inherited by zen5_desktop
        };
        for &f in ALL { assert_eq!(igpu_ops(f), want(f), "{f:?}"); }
    }

    #[test]
    fn feature_matrix() {
        for &f in ALL {
            let range = matches!(f, DragonRange | FireRange);
            for desktop in [false, true] {
                assert_eq!(supports(f, "shaper", desktop), f == FireRange, "{f:?} shaper");
                for n in ["ppt","tdc","edc","tctl","fmax","scalar","factory"] {
                    assert_eq!(supports(f, n, desktop), range, "{f:?} {n}");
                }
                for n in ["stapm","fast","slow"] {
                    assert_eq!(supports(f, n, desktop), !matches!(f,FireRange|Cezanne) && !desktop, "{f:?} {n}");
                }
                for n in ["", "co", "AM02", "raw", "ppt "] { assert!(!supports(f, n, desktop), "{f:?} {n:?}"); }
            }
        }
    }

    #[test]
    fn apu_display_requires_the_internal_bridge() {
        use super::is_apu_display;
        let ok = "/sys/devices/pci0000:00/0000:00:08.1/0000:c4:00.0";
        assert!(is_apu_display(ok, "0x1002", "0x030000"));
        assert!(!is_apu_display(ok, "0x10de", "0x030000"), "NVIDIA");
        assert!(!is_apu_display(ok, "0x1002", "0x040300"), "audio function");
        assert!(!is_apu_display("/sys/devices/pci0000:00/0000:00:01.1/0000:01:00.0", "0x1002", "0x030000"), "slot dGPU");
        assert!(!is_apu_display("/sys/devices/pci0000:00/0000:00:08.1/0000:c4:00.0/0000:c5:00.0", "0x1002", "0x030000"), "behind a bridge");
        assert!(!is_apu_display("/sys/devices/pci0000:00/0000:00:07.1/0000:c4:00.0", "0x1002", "0x030000"), "wrong bridge");
        assert!(!is_apu_display("", "0x1002", "0x030000"), "missing sysfs");
    }
}

#[cfg(test)]
mod range_unlock_tests {
    use super::*;
    use Setting::*;
    #[test]
    fn mobile_brand_and_layout_allowlist() {
        assert!(mobile_chiplet(Family::DragonRange,"AMD Ryzen 9 7845HX with Radeon Graphics"));
        assert!(mobile_chiplet(Family::FireRange,"AMD Ryzen 9 9955HX3D 16-Core Processor"));
        assert!(mobile_chiplet(Family::FireRange,"AMD Ryzen 9 9850HX"));
        assert!(!mobile_chiplet(Family::FireRange,"AMD Ryzen 9 9950X3D"));
        assert!(!mobile_chiplet(Family::StrixPoint,"AMD Ryzen 9 9955HX3D"));
        for v in [0x0062_1101,0x0062_1102,0x0062_1201,0x0062_1202] {
            assert!(hx_version(Family::FireRange,v));
            assert!(!hx_version(Family::DragonRange,v));
        }
        assert!(!hx_version(Family::FireRange,0x0062_9999));
    }
    #[test]
    fn dragon_power_window_respects_neighbours() {
        let read=|name:&str|match name {"STAPM"=>Some(64),"PPT slow"=>Some(65),"PPT"=>Some(66),_=>None};
        assert_eq!(Slow(65).related_window(60,70,true,read),Some((64,66)));
        assert_eq!(Stapm(64).related_window(66,66,true,read),None);
        assert_eq!(Ppt(66).related_window(61,71,true,read),Some((65,71)));
        assert_eq!(Ppt(66).related_window(61,71,false,read),Some((61,71)));
        assert_eq!(Slow(65).related_window(60,70,true,|_|None),None);
    }
    #[test]
    fn dragon_power_uses_only_fl1_routes() {
        assert!(mobile_chiplet(Family::DragonRange,"AMD Ryzen 9 8940HX"));
        assert!(!mobile_chiplet(Family::DragonRange,"AMD Ryzen 9 7950X"));
        assert!(hx_version(Family::DragonRange,0x0054_0208));
        assert!(hx_version(Family::DragonRange,0x0054_0108));
        assert!(!hx_version(Family::DragonRange,0x0054_0004));
        for (name,op) in [("fast",0x3e),("ppt",0x3e),("slow",0x5f),("stapm",0x4f)] {
            assert_eq!(dragon_power(name),Some(op));
        }
        assert_eq!(dragon_power("tdc"),None);
        assert_eq!(Slow(65).bounds(true),Some((25,105)));
        assert!(Stapm(90).allowed_for(&Stapm(50),true));
        assert!(!Stapm(91).allowed_for(&Stapm(50),true));
        assert_eq!(Tctl(100).bounds(true),Some((79,100)));
        assert_eq!(Tctl(89).bounds(true),Some((79,100)));
        assert_eq!(Tctl(105).bounds(true),Some((79,105)), "a factory 105 C can be kept, never raised");
    }
    #[test]
    fn mp1_alternatives_match_zensmu() {
        for (name,op) in [("ppt",0x3e),("tdc",0x3c),("edc",0x3d),("tctl",0x3f),("scalar",0x2f)] {
            assert_eq!(pbo_mp1_alternative(name),Some(op));
        }
        for name in ["fmax","igpu","shaper","raw","slow"] {assert_eq!(pbo_mp1_alternative(name),None);}
    }
    #[test]
    fn chiplet_bidirectional_bounded_changes() {
        assert!(Ppt(140).allowed_for(&Ppt(100),true));
        assert!(Ppt(60).allowed_for(&Ppt(100),true));
        assert!(!Ppt(141).allowed_for(&Ppt(100),true));
        assert!(!Ppt(59).allowed_for(&Ppt(100),true));
        assert!(!Ppt(105).allowed_for(&Ppt(100),false));
        assert_eq!(Tdc(108).bounds(true),Some((68,148)));
        assert_eq!(Edc(160).bounds(true),Some((120,200)));
        assert!(Scalar(7).allowed_for(&Scalar(1),true));
        assert!(!Scalar(8).allowed_for(&Scalar(7),true));
        assert!(!Scalar(11).allowed_for(&Scalar(10),true));
        assert!(Tctl(100).allowed_for(&Tctl(79),true));
        assert!(!Tctl(101).allowed_for(&Tctl(95),true));
        assert!(!Tctl(78).allowed_for(&Tctl(89),true));
        assert!(!Tdc(103).allowed_for(&Edc(100),true));
        assert!(Igpu(5).allowed_for(&Igpu(0),true));
        // Repeated keeps cannot ratchet past the soft ceilings.
        assert_eq!(Ppt(228).bounds(true),Some((188,230)));
        assert_eq!(Ppt(240).bounds(true),Some((200,240)));
        assert!(!Ppt(231).allowed_for(&Ppt(230),true));
        assert!(!Tdc(181).allowed_for(&Tdc(180),true));
        assert!(!Edc(241).allowed_for(&Edc(240),true));
        assert!(!Tdc(9).valid() && Tdc(10).valid());
        assert!(!Igpu(6).allowed_for(&Igpu(0),true));
    }
    #[test]
    fn fmax_window_stops_at_the_boost_override_ceiling() {
        // 16AFR10H, PBO on: boot Fmax 5650, Lenovo boost override 200, AOD offset 0.
        let ceiling=fmax_from(5650,Some(200));
        assert_eq!(ceiling,Some(5650));
        // BIOS OC off: no override, stock 5450 has the full +200.
        assert_eq!(fmax_from(5450,Some(0)),Some(5650));
        assert_eq!(fmax_from(5600,Some(150)),Some(5650));
        // Unknown or implausible override: no ceiling, so no increase.
        assert_eq!(fmax_from(5650,None),None);
        assert_eq!(fmax_from(5650,Some(-100)),None);
        assert_eq!(fmax_from(5650,Some(225)),None);
        assert_eq!(fmax_from(1100,Some(200)),None);
        // PBO on in the BIOS: live 5650 already holds the override.
        assert_eq!(Fmax(5650).bounds_at(true,ceiling),Some((5450,5650)));
        // A kept lower Fmax can return to the ceiling.
        assert_eq!(Fmax(5450).bounds_at(true,ceiling),Some((5250,5650)));
        assert_eq!(Fmax(5550).bounds_at(true,ceiling),Some((5350,5650)));
        // Above the ceiling: keep or lower, never raise.
        assert_eq!(Fmax(5700).bounds_at(true,ceiling),Some((5500,5700)));
        // Unknown ceiling: no increase.
        assert_eq!(Fmax(5650).bounds_at(true,None),Some((5450,5650)));
        // The non-HX profile keeps its reduction-only 300 MHz step.
        assert_eq!(Fmax(5000).bounds_at(false,ceiling),Some((4700,5000)));
    }
}
