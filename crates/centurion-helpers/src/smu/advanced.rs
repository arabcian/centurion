//! Fixed RSMU operations for Fire Range. Protocol reference: brauliobo/zensmu
//! aca7428, hw/profiles and ops/{co,shaper,pbo}. Never accept user opcodes.
use super::*;
use serde::{Deserialize,Serialize};

#[derive(Clone,Debug,PartialEq,Serialize,Deserialize)]
#[serde(rename_all="snake_case")]
pub enum Setting { Shaper([[i8;3];5]), Igpu(i16), Fmax(u32) }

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
    let mut tx = DriverTransaction {kind: DriverMailbox::Rsmu as u32, selector, status:0,args:[arg,0,0,0,0,0]};
    if unsafe { libc::ioctl(dev.as_raw_fd(),SMU_TRANSACTION,&mut tx) } != 0 {
        return Err(io::Error::last_os_error().to_string());
    }
    if tx.status != RSP_OK { return Err(format!("RSMU rejected operation ({:#x})",tx.status)); }
    Ok(tx.args)
}

impl Setting {
    pub fn name(&self) -> &'static str {
        match self {Self::Shaper(_)=>"shaper",Self::Igpu(_)=>"igpu",Self::Fmax(_)=>"fmax"}
    }
    fn valid(&self) -> bool {
        match self {
            Self::Shaper(rows)=>rows.iter().flatten().all(|v| (-50..=30).contains(v)),
            Self::Igpu(v)=>(-30..=20).contains(v),
            Self::Fmax(v)=>(1000..=6500).contains(v),
        }
    }
    pub fn allowed(&self, baseline:&Self) -> bool {
        if !self.valid() || !baseline.valid() {return false}
        match (self,baseline) {
            (Self::Shaper(a),Self::Shaper(b))=>a.iter().flatten().zip(b.iter().flatten())
                .all(|(&v,&old)| v == old || ((-20..=0).contains(&v) && v.abs_diff(old)<=5)),
            (Self::Igpu(v),Self::Igpu(old))=>(-15..=0).contains(v) && v.abs_diff(*old)<=5,
            (Self::Fmax(v),Self::Fmax(old))=>v <= old && *old-*v <= 300,
            _=>false
        }
    }
    pub fn read(name:&str)->Result<Self,String> {
        let op = match name {
            "shaper"=>0x84, "fmax"=>0x6e,
            "igpu" if std::fs::read_dir("/sys/bus/pci/devices").into_iter().flatten().filter_map(Result::ok).any(|d| {
                let field = |key:&str| std::fs::read_to_string(d.path().join(key)).unwrap_or_default();
                field("vendor").trim()=="0x1002" && field("class").starts_with("0x03")
            })=>0xd7,
            _=>return Err("Unknown or unavailable feature".into())
        };
        let words=command(&mailbox()?,op,0)?;
        let value=match name {
            "shaper"=>Self::Shaper(std::array::from_fn(|i| {
                let [_,a,b,c]=words[i].to_le_bytes(); [a as i8,b as i8,c as i8]
            })),
            "igpu"=>Self::Igpu(words[0] as i16),
            _=>Self::Fmax(words[0])
        };
        if value.valid() {Ok(value)} else {Err("Invalid RSMU readback".into())}
    }
    // Root-owned per-feature qualification, independent from support for ordinary CO.
    pub fn qualified(&self)->bool {
        let bios=std::fs::read_to_string("/sys/class/dmi/id/bios_version").unwrap_or_default();
        let fw=std::fs::read_to_string(format!("{KMOD_DIR}/version")).unwrap_or_default();
        let Some((family,model))=cpu_ids() else {return false};
        !fw.trim().is_empty() && crate::read_root_file("/etc/centurion/verified-rsmu",4096)
            .is_some_and(|s| s.lines().any(|line| line == format!("83RU {} {family}:{model} {} 00621202 {}",bios.trim(),fw.trim(),self.name())))
    }
    pub fn write(&self)->Result<(),String> {
        self.send(false)
    }
    pub fn restore(&self)->Result<(),String> {
        self.send(true)
    }
    fn send(&self, restoring:bool)->Result<(),String> {
        if !self.valid() {return Err("Invalid advanced value".into());}
        let mb=mailbox()?;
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
        assert!(Fmax(4900).allowed(&Fmax(5000)));
        assert!(!Fmax(5100).allowed(&Fmax(5000)));
        assert!(!Fmax(4600).allowed(&Fmax(5000)));
        assert!(Igpu(-5).allowed(&Igpu(0)));
        assert!(!Igpu(-6).allowed(&Igpu(0)));
        assert!(!Igpu(0).allowed(&Fmax(5000)));
        let mut matrix=[[0i8;3];5];
        matrix[4][2]=-5;
        assert!(Shaper(matrix).allowed(&Shaper([[0;3];5])));
        matrix[4][2]=-21;
        assert!(!Shaper(matrix).allowed(&Shaper([[0;3];5])));
        assert!(serde_json::from_str::<super::Setting>(r#"{"shaper":[[0,0,0]]}"#).is_err());
    }
}
