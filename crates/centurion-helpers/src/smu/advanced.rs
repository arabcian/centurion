//! Family-specific RSMU and MP1 operations. Protocol reference: brauliobo/zensmu
//! aca7428, hw/profiles and ops/{co,shaper,pbo}. Never accept user opcodes.
use super::*;
use serde::{Deserialize,Serialize};

#[derive(Clone,Debug,PartialEq,Serialize,Deserialize)]
#[serde(rename_all="snake_case")]
pub enum Setting { Shaper([[i8;3];5]), Igpu(i16), Fmax(u32),
    Ppt(u32), Tdc(u32), Edc(u32), Tctl(u32), Scalar(u32),
    Stapm(u32), Fast(u32), Slow(u32)
}

fn mobile(name:&str)->bool { matches!(name,"stapm"|"fast"|"slow") }

fn mobile_mailbox()->Result<DriverMb,String> {
    let spec=host_spec()?;
    if !matches!(spec.family,Family::Rembrandt|Family::Phoenix|Family::HawkPoint|
        Family::StrixPoint|Family::KrackanPoint|Family::StrixHalo) {
        return Err("No mobile DPTC profile on this CPU".into());
    }
    let mb=DriverMb::open(spec,DriverMailbox::Mp1)?;
    if !matches!(mb.link,DriverLink::Atomic(_)) {return Err("Atomic MP1 required".into())}
    mb.selftest()?;
    Ok(mb)
}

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
        "stapm"|"fast"|"slow"=>!range && f!=Family::Cezanne && !desktop,
        _=>false,
    }
}

fn platform_ready(f:Family)->bool {
    let info=crate::pmtable::diagnostics();
    if info["driver_codename"].as_u64()!=Some(driver_codename(f) as u64) ||
        !info["pm_table_min_bytes"].is_number() {return false}
    if f!=Family::FireRange {return true}
    if granite() {
        matches!(crate::pmtable::read_version(),Some(0x0062_0105|0x0062_0205))
    } else {
        crate::machine::verified_firmware() && crate::pmtable::read_version()==Some(0x0062_1202)
    }
}

fn mailbox(name:&str,writing:bool)->Result<DriverMb,String> {
    let spec=host_spec()?;
    if !supports(spec.family,name,granite()) || !platform_ready(spec.family) {
        return Err("No matching CPU, driver and PM layout for this operation".into())
    }
    if mobile(name) {return mobile_mailbox()}
    // Dragon Range PPT is MP1-only. Never replay a failed operation on another mailbox.
    let kind=if writing && spec.family==Family::DragonRange && name=="ppt" {
        DriverMailbox::Mp1
    } else {DriverMailbox::Rsmu};
    let mb=DriverMb::open(spec,kind)?;
    if !matches!(mb.link,DriverLink::Atomic(_)) {return Err("Atomic ryzen_smu ioctl required".into())}
    mb.selftest()?;
    Ok(mb)
}

pub fn inventory()->serde_json::Value {
    use serde_json::json;
    let Ok(spec)=host_spec() else {return json!({"supported":false})};
    let desktop=granite();
    let ready=crate::machine::check().is_ok() && platform_ready(spec.family)
        && std::path::Path::new("/dev/ryzen_smu").exists();
    let apu=integrated_display_present();
    let mut features=serde_json::Map::<String,serde_json::Value>::new();
    for name in ["shaper","igpu","ppt","tdc","edc","tctl","scalar","fmax","stapm","fast","slow"] {
        let mapped=supports(spec.family,name,desktop) && (name!="igpu" || apu);
        features.insert(name.into(),json!({"mapped":mapped,"probe_allowed":ready && mapped,
            "write_profile":ready && mapped && qualified_name(name)}));
    }
    json!({"family":if desktop {"Granite Ridge"} else {spec.name},"cpuid":cpu_ids(),
        "driver":crate::pmtable::diagnostics(),"features":features,"atomic_node":std::path::Path::new("/dev/ryzen_smu").exists()})
}

fn command(mb:&DriverMb, selector:u32, arg:u32) -> Result<[u32;6],String> {
    let DriverLink::Atomic(dev) = &mb.link else { return Err("Atomic driver required".into()) };
    let _guard = lock_bounded(&mb.lock)?;
    let mut tx = DriverTransaction {kind: mb.mailbox as u32, selector, status:0,args:[arg,0,0,0,0,0]};
    if unsafe { libc::ioctl(dev.as_raw_fd(),SMU_TRANSACTION,&mut tx) } != 0 {
        return Err(io::Error::last_os_error().to_string());
    }
    if tx.status != RSP_OK { return Err(format!("SMU rejected operation ({:#x})",tx.status)); }
    Ok(tx.args)
}

// Fused values are informational. Never use them as a rollback target.
pub fn factory_limits()->Result<serde_json::Value,String> {
    let mb=mailbox("factory",false)?;
    let read=|op|command(&mb,op,0).ok().map(|w|w[0]);
    let fused=|op|read(op).map(|v|if v>=1000 {v as f64/1000.0} else {v as f64})
        .filter(|v|(1.0..=600.0).contains(v));
    let scalar=read(0x6d).map(f32::from_bits).filter(|v|(1.0..=10.0).contains(v));
    Ok(serde_json::json!({"fused_ppt_w":fused(0xd9),"fused_tdc_a":fused(0xdb),
        "fused_edc_a":fused(0xdc),"scalar":scalar,"fmax_mhz":read(0x6e).filter(|v|(1000..=6500).contains(v))}))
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

fn qualified_name(name:&str)->bool {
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
            Self::Tdc(v)|Self::Edc(v)=>(5..=400).contains(v),
            Self::Tctl(v)=>(50..=95).contains(v),
            Self::Scalar(v)=>(1..=10).contains(v),
            Self::Stapm(v)|Self::Slow(v)|Self::Fast(v)=>(5..=200).contains(v),
        }
    }
    pub fn allowed(&self, baseline:&Self) -> bool {
        if !self.valid() || !baseline.valid() {return false}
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
    pub fn read(name:&str)->Result<Self,String> {
        let mb=mailbox(name,false)?;
        let value=match name {
            "ppt"=>Self::Ppt(limit("PPT")?), "tdc"=>Self::Tdc(limit("TDC")?),
            "edc"=>Self::Edc(limit("EDC")?), "tctl"=>Self::Tctl(limit("THM")?),
            "stapm"=>Self::Stapm(limit("STAPM")?), "fast"=>Self::Fast(limit("PPT fast")?),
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
    // Root-owned per-feature qualification, independent from support for ordinary CO.
    pub fn qualified(&self)->bool {
        qualified_name(self.name())
    }
    pub fn check_related_limits(&self)->Result<(),String> {
        let ok=match self {
            Self::Fast(v)=>*v>=limit("PPT slow")?,
            Self::Slow(v)=>*v>=limit("STAPM")? && *v<=limit("PPT fast")?,
            Self::Stapm(v)=>*v<=limit("PPT slow")?,
            Self::Edc(v)=>*v>=limit("TDC")?,
            Self::Tdc(v)=>*v<=limit("EDC")?,
            _=>true,
        };
        if ok {Ok(())} else {Err("Limit would cross another active limit".into())}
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
        let mb=mailbox(self.name(),true)?;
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
            Self::Ppt(v)=>{command(&mb,if matches!(mb.mailbox,DriverMailbox::Mp1) {0x3e} else {0x56},*v*1000)?;},
            Self::Tdc(v)=>{command(&mb,0x57,*v*1000)?;},
            Self::Edc(v)=>{command(&mb,0x58,*v*1000)?;},
            Self::Tctl(v)=>{command(&mb,0x59,*v)?;},
            Self::Scalar(v)=>{command(&mb,0x5b,*v*100)?;},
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
                    assert_eq!(supports(f, n, desktop), !range && f != Cezanne && !desktop, "{f:?} {n}");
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
