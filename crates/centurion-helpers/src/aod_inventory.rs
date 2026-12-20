//! Read-only ryzen_smu AOD ABI. Protocol reference: ZenSMU aca7428,
//! transport/sysfs.rs and ops/memory/aod.rs. Never forward user method IDs.
use serde_json::{json, Value};
use std::fs::{File,OpenOptions};
use std::os::unix::{fs::OpenOptionsExt,io::AsRawFd};
use std::time::{Duration,Instant};

#[repr(C)]
struct Query {
    method:u32, id:u32, reserved:u32, status:u32, kind:u32, len:u32, data:[u8;4096]
}
const _: [();4120]=[();std::mem::size_of::<Query>()];

fn query(dev:&File, method:u32, id:u32) -> Option<Vec<u8>> {
    let kind=match (method,id) {
        (1,0)=>1, (3|8,0)=>3, (4|6,1..)=>2, _=>return None
    };
    let mut q=Query{method,id,reserved:0,status:u32::MAX,kind:0,len:0,data:[0;4096]};
    // The kernel copies a fixed-size, pointer-free request in and out.
    if unsafe {libc::ioctl(dev.as_raw_fd(),0xD018_B701 as libc::c_ulong,&mut q)}!=0
        || q.status!=0 || q.kind!=kind {return None}
    Some(q.data.get(..q.len as usize)?.to_vec())
}

fn entries(mut bytes:&[u8])->Option<Vec<(u32,u32,String)>> {
    let mut items=Vec::new();
    while !bytes.is_empty() {
        let n=u16::from_le_bytes(bytes.get(1..3)?.try_into().ok()?) as usize;
        items.push((bytes[0],bytes.get(3..3+n)?));
        bytes=&bytes[3+n..];
    }
    let number=|i:usize| {
        let &(tag,raw)=items.get(i)?;
        if tag!=1 {return None}
        u32::try_from(u64::from_le_bytes(raw.try_into().ok()?)).ok()
    };
    let n=number(0)? as usize;
    if n>256 || items.len()<1+3*n {return None}
    let mut list=Vec::new();
    for i in 1..=n {
        let id=number(i)?;
        let flag=number(i+n)?;
        let (tag,raw)=items[i+2*n];
        if matches!(id,0|0x40001|0x40002) || tag!=2 || raw.len()>192 {continue}
        let name=std::str::from_utf8(raw).ok()?.trim_end_matches('\0').trim();
        if !name.is_empty() && !name.chars().any(char::is_control) {
            list.push((id,flag,name.to_string()));
        }
    }
    Some(list)
}

fn bounds(method:u32, raw:&[u8])->Option<Value> {
    if raw.len()%4!=0 {return None}
    let words:Vec<_>=raw.chunks_exact(4).map(|w|u32::from_le_bytes([w[0],w[1],w[2],w[3]])).collect();
    match (method,words.as_slice()) {
        (6,[_,cur,min,max,step,..]) if min<=max =>
            Some(json!({"current":cur,"min":min,"max":max,"step":step})),
        // Offsets such as CCLK Fmax (-1000..200) are signed 32-bit values.
        (6,[_,cur,min,max,step,..]) if (*min as i32)<=(*max as i32) =>
            Some(json!({"current":*cur as i32,"min":*min as i32,"max":*max as i32,"step":step})),
        (4,[_,cur,n,values @ ..]) if *n<=128 && *n as usize<=values.len() =>
            Some(json!({"current":cur,"choices":&values[..*n as usize]})),
        _=>None
    }
}

fn open()->Result<File,String> {
    OpenOptions::new().read(true).custom_flags(libc::O_NOFOLLOW|libc::O_CLOEXEC)
        .open("/dev/ryzen_smu").map_err(|e|e.to_string())
}

/// AOD "Set CCLK Fmax": the BIOS's signed Fmax offset in MHz (-1000..200 on
/// the 16AFR10H). None if AOD or the parameter cannot be read.
pub fn cclk_fmax_offset()->Option<i64> {
    let raw=query(&open().ok()?,6,0x0002_0036)?;
    let v=bounds(6,&raw)?;
    let (cur,min,max)=(v["current"].as_i64()?,v["min"].as_i64()?,v["max"].as_i64()?);
    (min..=max).contains(&cur).then_some(cur)
}

pub fn read()->Result<Value,String> {
    let dev=open()?;
    let start=Instant::now();
    let version=query(&dev,1,0).and_then(|b|b.try_into().ok()).map(u64::from_le_bytes)
        .ok_or("AOD version unavailable (requires ryzen_smu AOD ioctl)")?;
    let mut params=Vec::new();
    let mut seen=std::collections::HashSet::new();
    let mut skipped=0;
    let mut tables=Vec::new();
    for table in [3,8] {
        let Some(list)=query(&dev,table,0).and_then(|b|entries(&b)) else {continue};
        tables.push(table);
        for (id,flag,name) in list {
            if !seen.insert(id) {continue}
            if start.elapsed()>Duration::from_secs(6) || params.len()>=256 {skipped+=1;continue}
            let method=if flag==1 {6} else {4};
            let Some(mut row)=query(&dev,method,id).and_then(|b|bounds(method,&b))
                else {skipped+=1;continue};
            row["id"]=json!(id);
            row["name"]=json!(name);
            params.push(row);
        }
    }
    if params.is_empty() {return Err("No readable ACPI AOD parameters".into())}
    Ok(json!({"ok":true,"read_only":true,"version":version,"tables":tables,"skipped":skipped,"parameters":params}))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn malformed_payloads() {
        assert!(entries(&[1,8,0,1]).is_none());
        assert!(bounds(6,&[0;16]).is_none());
        let mut b=[0;12]; b[8]=2;
        assert!(bounds(4,&b).is_none());
        assert_eq!(bounds(6,&[0;20]).unwrap()["step"],0);
    }
    #[test]
    fn signed_ranges() {
        // \AOD.AM06 0x20036 on the 16AFR10H: CCLK Fmax offset 0 in -1000..200, step 25.
        let raw=[0x36,0,2,0, 0,0,0,0, 0x18,0xfc,0xff,0xff, 0xc8,0,0,0, 0x19,0,0,0];
        assert_eq!(bounds(6,&raw).unwrap(),json!({"current":0,"min":-1000,"max":200,"step":25}));
        let mut neg=raw; neg[4..8].copy_from_slice(&(-200i32).to_le_bytes());
        assert_eq!(bounds(6,&neg).unwrap()["current"],-200);
        // Unsigned ranges stay unsigned.
        let open=[5,0,1,0, 0,0,0,0, 0,0,0,0, 0xff,0xff,0xff,0xff, 1,0,0,0];
        assert_eq!(bounds(6,&open).unwrap()["max"],4294967295u32);
    }
}
