//! Fixed Fire Range RSMU and mobile APU MP1 operations. Protocol reference: brauliobo/zensmu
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

fn mailbox() -> Result<DriverMb,String> {
    let spec = host_spec()?;
    if spec.family != Family::FireRange || !crate::machine::verified_firmware()
        || crate::pmtable::read_version() != Some(0x0062_1202) {
        return Err("Requires Fire Range, verified Lenovo firmware and PM 0x00621202".into());
    }
    let mb = DriverMb::open(spec,DriverMailbox::Rsmu)?;
    if !matches!(mb.link,DriverLink::Atomic(_)) { return Err("Atomic ryzen_smu ioctl required".into()); }
    mb.selftest()?;
    Ok(mb)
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
    let mb=mailbox()?;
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
        let mb=if mobile(name) {mobile_mailbox()?} else {mailbox()?};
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
            "igpu" if std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().filter_map(Result::ok).any(|d| {
                let field = |key:&str| std::fs::read_to_string(d.path().join(key)).unwrap_or_default();
                field("vendor").trim()=="0x1002" && field("class").starts_with("0x03")
            })=>0xd7,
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
        let bios=std::fs::read_to_string("/sys/class/dmi/id/bios_version").unwrap_or_default();
        let fw=std::fs::read_to_string(format!("{KMOD_DIR}/version")).unwrap_or_default();
        let Some((family,model))=cpu_ids() else {return false};
        let Some(pm)=crate::pmtable::read_version() else {return false};
        let product=std::fs::read_to_string("/sys/class/dmi/id/product_name").unwrap_or_default();
        let mt=if mobile(self.name()) {product.trim()} else {"83RU"};
        if [mt,bios.trim(),fw.trim()].iter().any(|v|v.is_empty() || v.chars().any(char::is_whitespace)) {return false}
        crate::read_root_file("/etc/centurion/verified-rsmu",4096)
            .is_some_and(|s| s.lines().any(|line| line == format!("{mt} {} {family}:{model} {} {pm:08x} {}",bios.trim(),fw.trim(),self.name())))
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
        let mb=if mobile(self.name()) {mobile_mailbox()?} else {mailbox()?};
        let mut failure = None;
        match self {
            Self::Shaper(rows)=>for (i,&[a,b,c]) in rows.iter().enumerate() {
                let payload=u32::from_le_bytes([0x80|i as u8,a as u8,b as u8,c as u8]);
                if let Err(error)=command(&mb,0xa6,payload) {
                    if !restoring { return Err(error); }
                    failure.get_or_insert(error);
                }
            },
            Self::Igpu(v)=>{command(&mb,0xa7,*v as u16 as u32)?;},
            Self::Ppt(v)=>{command(&mb,0x56,*v*1000)?;},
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
        matrix[4][2]=-5;
        assert!(Shaper(matrix).allowed(&Shaper([[0;3];5])));
        let mut mixed=matrix;
        mixed[0][0]=-2;
        assert!(Shaper(mixed).owns(&Shaper([[0;3];5]),&Shaper(matrix)));
        assert!(!Shaper(matrix).owns(&Shaper([[0;3];5]),&Shaper(mixed)));
        matrix[4][2]=-21;
        assert!(!Shaper(matrix).allowed(&Shaper([[0;3];5])));
        assert!(serde_json::from_str::<super::Setting>(r#"{"shaper":[[0,0,0]]}"#).is_err());
    }
}
