//! Explicit, unprivileged stock capture/verification. Store exact little-endian
//! output words (not an XOR checksum), with the complete shader and device identity.
use crate::{cores::{self,Load,Log,Halt}, ctx::{self,Ctx,Mem}, device, experimental::{Experiment,Options,Profile}, State, end, end_with, init_failed, vk_end, emit};
use ash::vk;
use serde_json::{json,Value};
use std::{fs::{self,OpenOptions},io::{self,Read,Write},os::unix::fs::{OpenOptionsExt,MetadataExt},path::Path,rc::Rc,time::{Duration,Instant}};
const MAX_HEADER:usize=4*1024*1024;
const MAX_DATA:usize=64*1024*1024;
const SEED:u32=0x72c51a91;
const MAGIC:&[u8;8]=b"CENREF01";
const REPEATS:u64=3;

#[derive(Clone,Copy,Debug,PartialEq)]
pub enum Action { Capture, Verify }
impl Action {
    pub fn parse(s:&str)->Option<Self>{match s{"capture"=>Some(Self::Capture),"verify"=>Some(Self::Verify),_=>None}}
}

fn write_reference(path:&Path,identity:&Value,bytes:&[u8])->io::Result<()>{
    let header=serde_json::to_vec(identity)?;
    if header.len()>MAX_HEADER || bytes.len()>MAX_DATA {return Err(io::Error::other("reference too large"));}
    // Exclusive file in the same directory; atomically link it at the final
    // name, never replace an existing reference or follow a destination symlink.
    let parent=path.parent().filter(|p|!p.as_os_str().is_empty()).unwrap_or(Path::new("."));
    let temp=parent.join(format!(".centurion-stock-{}-{}.tmp",std::process::id(),Instant::now().elapsed().as_nanos()));
    let mut f=OpenOptions::new().write(true).create_new(true).mode(0o600).open(&temp)?;
    let result=(||{
        f.write_all(MAGIC)?;
        f.write_all(&(header.len() as u32).to_le_bytes())?;
        f.write_all(&header)?;
        f.write_all(bytes)?;
        f.sync_all()?;
        fs::hard_link(&temp,path)?;
        Ok(())
    })();
    let _=fs::remove_file(&temp);
    result
}
fn read_reference(path:&Path,identity:&Value,size:usize)->io::Result<Vec<u8>>{
    if size>MAX_DATA{return Err(io::Error::other("reference too large"));}
    let mut f=OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK).open(path)?;
    let meta=f.metadata()?;
    if !meta.is_file() || meta.uid()!=unsafe{libc::geteuid()} || meta.len()>(MAX_HEADER+MAX_DATA+12) as u64 {
        return Err(io::Error::other("not an owned regular reference file"));
    }
    let mut prefix=[0u8;12];f.read_exact(&mut prefix)?;
    if &prefix[..8]!=MAGIC{return Err(io::Error::other("unknown reference format"));}
    let n=u32::from_le_bytes(prefix[8..12].try_into().unwrap()) as usize;
    if n>MAX_HEADER || meta.len()!= (12+n+size) as u64{return Err(io::Error::other("reference size mismatch"));}
    let mut header=vec![0;n];f.read_exact(&mut header)?;
    let stored:Value=serde_json::from_slice(&header)?;
    if &stored!=identity{return Err(io::Error::other("reference device, driver, shader or parameters differ"));}
    let mut out=vec![0;size];f.read_exact(&mut out)?;
    let mut extra=[0];if f.read(&mut extra)?!=0{return Err(io::Error::other("trailing reference data"));}
    Ok(out)
}
fn compare(st:&mut State,t0:Instant,expected:&[u8],actual:&[u8],pass:u64){
    let mut stats=ctx::ErrorStats::default();
    let mut first=Vec::new();
    for (i,(a,b)) in expected.chunks_exact(4).zip(actual.chunks_exact(4)).enumerate(){
        let a=u32::from_le_bytes(a.try_into().unwrap());
        let b=u32::from_le_bytes(b.try_into().unwrap());
        if a!=b {
            stats.add(i as u64,a,b);
            if first.len()<16{first.push([i as u64,a as u64,b as u64]);}
        }
    }
    let mut lines=0;st.wrong(t0,&mut lines,pass,"stock_reference",stats.words as u32,&first,&stats);
}

pub fn run(pci:&str,seconds:u64,profile:Profile,options:Options,action:Action,path:&Path)->i32 {
    // The root UV helper must never accept user-writable reference files.
    if unsafe{libc::geteuid()}==0 {init_failed("stock reference is an unprivileged, explicit operation");}
    let (_entry,instance)=device::open().unwrap_or_else(|e|init_failed(&e));
    let gpus=device::list(&instance).unwrap_or_else(|e|init_failed(&e));
    let gpu=device::find(&gpus,pci).unwrap_or_else(|e|init_failed(&e));
    let ctx=Rc::new(Ctx::new(&instance,gpu).unwrap_or_else(|e|init_failed(&format!("Vulkan device: {e}"))));
    let mut load=Experiment::new(ctx.clone(),profile,options).unwrap_or_else(|e|init_failed(&format!("reference load: {e}")));
    if load.bytes()>MAX_DATA as u64{init_failed("stock reference exceeds size bound");}
    let staging=ctx.buffer(load.bytes(),vk::BufferUsageFlags::TRANSFER_DST,Mem::Host)
        .unwrap_or_else(|e|init_failed(&format!("reference staging: {e}")));
    let t0=Instant::now();
    let until=t0.checked_add(Duration::from_secs(seconds));
    let mut st=State::default();
    emit(&json!({"ev":"start","mode":"core","suite":1,"load":profile.name(),"pci":gpu.pci,
        "name":gpu.name,"driver":gpu.driver,"bytes":load.bytes(),"chunks":1,"reference_action":if action==Action::Capture{"capture"}else{"verify"}}));
    st.setup=true;
    let ready=load.ready(SEED,&mut Log::new(t0,&mut st,until));
    st.setup=false;
    let halt=match ready{Ok(h)=>h,Err(e)=>return vk_end(e,t0.elapsed().as_secs_f64(),&st)};
    if st.errors>0{return end("fail",t0.elapsed().as_secs_f64(),&st,"reference calibration found errors");}
    if let Some(h)=halt{return end(if matches!(h,Halt::Stopped){"stopped"}else{"init_failed"},t0.elapsed().as_secs_f64(),&st,"reference calibration did not complete");}
    let identity=load.reference_identity(gpu);
    let mut baseline=if action==Action::Verify {
        match read_reference(path,&identity,load.bytes() as usize){
            Ok(v)=>Some(v),Err(e)=>return end_with("init_failed",t0.elapsed().as_secs_f64(),&st,&e.to_string(),&[("reference_status",json!("invalid"))])
        }
    }else{None};
    for pass in 0..REPEATS{
        if let Some(h)=cores::halt(until){return end(if matches!(h,Halt::Stopped){"stopped"}else{"init_failed"},t0.elapsed().as_secs_f64(),&st,"reference repeats incomplete");}
        let sent=Instant::now();
        if let Err(e)=load.send(pass){return vk_end(e,t0.elapsed().as_secs_f64(),&st);}
        let took=match ctx.wait((pass%ctx::DEPTH as u64) as usize,sent){Ok(t)=>t,Err(e)=>return vk_end(e,t0.elapsed().as_secs_f64(),&st)};
        let mut lines=0;
        for (name,count,first,stats) in load.wrong(pass){st.wrong(t0,&mut lines,pass+1,name,count,&first,&stats);}
        if st.errors>0{return end("fail",t0.elapsed().as_secs_f64(),&st,"checked reference run found errors");}
        if !took.is_some_and(|t|t>0.0&&t<=cores::MAX_S){return end("init_failed",t0.elapsed().as_secs_f64(),&st,"reference dispatch timing invalid or too slow");}
        let data=match load.snapshot(&staging){Ok(d)=>d,Err(e)=>return vk_end(e,t0.elapsed().as_secs_f64(),&st)};
        if let Some(expected)=&baseline{compare(&mut st,t0,expected,&data,pass+1);}else{baseline=Some(data);}
        st.passes+=1;st.bytes_checked+=load.bytes();
        if st.errors>0{return end_with("fail",t0.elapsed().as_secs_f64(),&st,"stock reference mismatch",&[("reference_status",json!("mismatch"))]);}
        st.progress(t0);
    }
    if let Some(h)=cores::halt(until){return end(if matches!(h,Halt::Stopped){"stopped"}else{"init_failed"},t0.elapsed().as_secs_f64(),&st,"reference deadline or stop");}
    if action==Action::Capture {
        if let Err(e)=write_reference(path,&identity,baseline.as_ref().unwrap()){
            return end_with("init_failed",t0.elapsed().as_secs_f64(),&st,&e.to_string(),&[("reference_status",json!("invalid"))]);
        }
    }
    end_with("pass",t0.elapsed().as_secs_f64(),&st,"three checked outputs agree; stock condition is user-asserted, not independently proven",&[
        ("reference_status",json!(if action==Action::Capture{"captured_user_asserted"}else{"matched"})),
        ("reference_repeat_count",json!(REPEATS)),("reference_schema",json!(1)),("coverage_complete",json!(true))])
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test] fn reference_exact_and_never_overwrites(){
        let path=std::env::temp_dir().join(format!("centurion-reference-test-{}",std::process::id()));
        let _=fs::remove_file(&path);
        let identity=json!({"seed":1,"driver":"a"});
        let bytes=[1,2,3,4];
        write_reference(&path,&identity,&bytes).unwrap();
        assert_eq!(read_reference(&path,&identity,4).unwrap(),bytes);
        assert!(read_reference(&path,&json!({"seed":2,"driver":"a"}),4).is_err());
        assert!(read_reference(&path,&identity,8).is_err());
        assert!(write_reference(&path,&identity,&[0;4]).is_err());
        assert_eq!(read_reference(&path,&identity,4).unwrap(),bytes);
        fs::remove_file(path).unwrap();
    }
}
