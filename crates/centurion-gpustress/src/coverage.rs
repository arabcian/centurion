//! Optional workgroup/storage working set and branch profiles. Both use a CPU
//! oracle for rotating samples and count shader comparisons in separate slots.
use crate::{cores::{self, Halt, Load, Log, Wrong}, ctx::{self, Buf, Ctx, Mem, DEPTH, REGION}, exact::hash};
use ash::vk;
use std::{rc::Rc, time::Instant};

const SPV: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/coverage.spv"));
const GROUP: u32 = 256;
const GROUPS: u32 = 256;
const INV: u32 = GROUP*GROUPS;
const MAX_ROUNDS: u32 = 128;
/// The CPU oracle checks one invocation in every this many; no dispatch is smaller.
const STRIDE: u32 = 4096;
const MIN_GROUPS: u32 = STRIDE/GROUP;
/// Size steps in a full dispatch. A size up to this takes that many `MIN_GROUPS` for one round (a software or very
/// slow device); a larger one takes all groups and `size / FULL` rounds.
const FULL: u32 = GROUPS/MIN_GROUPS;

fn shape(size:u32) -> (u32,u32) {
    if size<=FULL {(size*MIN_GROUPS,1)} else {(GROUPS,size/FULL)}
}
fn size(groups:u32,rounds:u32) -> u32 {
    if rounds==1 {groups/MIN_GROUPS} else {rounds*FULL}
}

fn branch(seed:u32,id:u32,rounds:u32) -> u32 {
    let mut s=hash(id ^ hash(seed));
    for _ in 0..rounds {
        for _ in 0..1+((s>>16)&15) {
            s=match s&3 {
                0 => (s^0x85ebca6b).wrapping_mul(0x9e3779b1),
                1 => s.rotate_left(7).wrapping_add(0xc2b2ae35),
                2 => s.wrapping_add(0xa511e9b3)^(s>>13),
                _ => (s^(s<<11)).wrapping_add(0x7f4a7c15),
            };
        }
    }
    s
}
fn cache_sample(seed:u32,id:u32,rounds:u32) -> (u32,u32) {
    let r=rounds-1;
    let peer=(id%GROUP+1+(seed&127)+(r&127))&255;
    let addr=id/GROUP*1024+peer*4;
    (addr,hash(addr^hash(seed.wrapping_add(r.wrapping_mul(0x9e3779b9)))))
}

pub struct Coverage {
    ctx:Rc<Ctx>, cache:bool, groups:u32, rounds:u32, sent:u64,
    set:vk::DescriptorSet, layout:vk::PipelineLayout,
    first:vk::Pipeline, second:vk::Pipeline, found:Buf, samples:Buf,
    want:[Vec<(u32,u32)>; DEPTH],
}
impl Coverage {
    pub fn new(ctx:Rc<Ctx>,cache:bool)->Result<Self,vk::Result> {
        let l=&ctx.limits;
        if l.max_compute_work_group_size[0]<GROUP || l.max_compute_work_group_invocations<GROUP ||
            l.max_compute_work_group_count[0]<GROUPS || (cache && l.max_compute_shared_memory_size<4096) {
            return Err(vk::Result::ERROR_FEATURE_NOT_PRESENT);
        }
        let (heap,free,_)=ctx.heap_budget();
        let bytes=if cache {INV as u64*16} else {INV as u64*4};
        if bytes>ctx.max_alloc || bytes>l.max_storage_buffer_range as u64 || bytes>free/4 {
            return Err(vk::Result::ERROR_OUT_OF_DEVICE_MEMORY);
        }
        let usage=vk::BufferUsageFlags::STORAGE_BUFFER;
        let work=ctx.buffer(bytes,usage,Mem::Device(heap))?;
        let host=||ctx.buffer(REGION*2*DEPTH as u64,usage,Mem::Host);
        let (found,samples)=(host()?,host()?);
        let (st,dy)=(vk::DescriptorType::STORAGE_BUFFER,vk::DescriptorType::STORAGE_BUFFER_DYNAMIC);
        let kinds=[st,dy,dy];
        let (dsl,layout)=ctx.layout(&kinds,16)?;
        let set=ctx.sets(dsl,&kinds,1)?[0];
        ctx.bind(set,&[(st,&work),(dy,&found),(dy,&samples)]);
        let module=ctx.module(SPV)?;
        let first=ctx.pipeline(layout,module,if cache {c"shared_test"} else {c"branch_test"})?;
        let second=ctx.pipeline(layout,module,if cache {c"storage_test"} else {c"branch_check"})?;
        Ok(Self{ctx,cache,groups:GROUPS,rounds:1,sent:0,set,layout,first,second,found,samples,want:Default::default()})
    }
    fn submit(&mut self,slot:usize,seed:u32,rounds:u32,fault:u32)->Result<(),vk::Result> {
        let groups=self.groups;
        self.want[slot]=(0..groups*GROUP/STRIDE).map(|k|{
            let id=k*STRIDE+(hash(seed)&(STRIDE-1));
            if self.cache {cache_sample(seed,id,rounds)} else {(id,branch(seed,id,rounds))}
        }).collect();
        for stage in 0..2 {
            let region=slot*2+stage;
            self.found.reset_findings(region);
            for (k,&(_,want)) in self.want[slot].iter().enumerate() {
                self.samples.set(ctx::word(region,k),!want);
            }
        }
        self.ctx.send(slot,|d,cmd|{
            for (stage,pipeline) in [self.first,self.second].into_iter().enumerate() {
                if stage==1 {ctx::shader_barrier(d,cmd);}
                let offset=(slot*2+stage) as u32*REGION as u32;
                unsafe {
                    d.cmd_bind_pipeline(cmd,vk::PipelineBindPoint::COMPUTE,pipeline);
                    d.cmd_bind_descriptor_sets(cmd,vk::PipelineBindPoint::COMPUTE,self.layout,0,&[self.set],&[offset,offset]);
                    d.cmd_push_constants(cmd,self.layout,vk::ShaderStageFlags::COMPUTE,0,&ctx::bytes([rounds,seed,fault,groups]));
                    d.cmd_dispatch(cmd,groups,1,1);
                }
            }
        })
    }
    fn findings(&self,slot:usize)->Vec<Wrong> {
        let mut out=Vec::new();
        for (stage,name,cpu_name) in if self.cache {
            vec![(0,"cache_shared","cache_shared_cpu"),(1,"cache_storage","cache_storage_cpu")]
        } else {vec![(1,"branch","branch_cpu")]} {
            let region=slot*2+stage;
            let (count,first)=self.found.mismatches(region);
            let mut cpu=Vec::new();
            let mut stats=ctx::ErrorStats::default();
            for (k,&(index,want)) in self.want[slot].iter().enumerate() {
                let got=self.samples.get(ctx::word(region,k));
                if got!=want && !(count as usize>first.len() || first.iter().any(|f|f[0]==index as u64)) {
                    stats.add(index as u64,want,got);
                    cpu.push([index as u64,want as u64,got as u64]);
                }
            }
            out.push((name,count,first,self.found.error_stats(region)));
            out.push((cpu_name,cpu.len() as u32,cpu,stats));
        }
        out
    }
}
impl Load for Coverage {
    fn ready(&mut self,seed:u32,log:&mut Log)->Result<Option<Halt>,vk::Result> {
        let result=cores::calibrate_bounded(size(self.groups,self.rounds),1,MAX_ROUNDS*FULL,log.until,|size|{
            let (groups,rounds)=shape(size);
            self.groups=groups;
            let start=Instant::now();
            self.submit(0,seed,rounds,0)?;
            let took=self.ctx.wait(0,start)?;
            log.wrong(self.findings(0));
            Ok(took.unwrap_or(f64::NAN))
        })?;
        if let Some(h)=cores::halt(log.until){return Ok(Some(h));}
        let Some((size,_))=result else{return Ok(Some(Halt::TooSlow));};
        (self.groups,self.rounds)=shape(size);
        Ok(None)
    }
    fn send(&mut self,pass:u64)->Result<(),vk::Result>{
        let fault=if cfg!(feature="fault-inject") {
            match (self.cache,self.sent) {(true,2)=>1,(true,4)=>2,(false,2)=>3,_=>0}
        }else{0};
        self.sent+=1;
        self.submit((pass%DEPTH as u64) as usize,pass as u32+1,self.rounds,fault)
    }
    fn wrong(&self,pass:u64)->Vec<Wrong>{self.findings((pass%DEPTH as u64) as usize)}
    // Count each checked observation, rather than counting the physical cache capacity.
    fn bytes(&self)->u64{
        let inv=(self.groups*GROUP) as u64;
        if self.cache {inv*16*2*self.rounds as u64} else {inv*4}
    }
    fn info(&self)->Option<(&'static str,serde_json::Value)> {
        Some(("experiment",serde_json::json!({"profile":if self.cache{"cache"}else{"branch"},
            "rounds":self.rounds,"invocations":self.groups*GROUP,"oracle_samples":self.groups*GROUP/STRIDE,
            "working_set_bytes":self.groups*GROUP*if self.cache {16}else{4}})))
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test] fn sizes_grow_from_a_few_groups_to_many_rounds(){
        assert_eq!(shape(1),(16,1));
        assert_eq!(shape(FULL),(256,1));
        assert_eq!(shape(2*FULL),(256,2));
        assert_eq!(shape(MAX_ROUNDS*FULL),(256,MAX_ROUNDS));
        for n in 1..=MAX_ROUNDS*FULL {
            let (groups,rounds)=shape(n);
            assert!(size(groups,rounds)<=n && groups*GROUP>=STRIDE);
        }
    }
    #[test] fn oracle_is_deterministic_and_seed_sensitive(){
        assert_eq!(branch(1,2,5),branch(1,2,5));
        assert_ne!(branch(1,2,5),branch(2,2,5));
        for seed in 0..32 {for id in 0..GROUP {
            let (addr,_)=cache_sample(seed,id,1);
            assert!(addr<1024);
        }}
    }
}
