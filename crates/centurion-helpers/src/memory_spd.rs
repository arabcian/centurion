//! Read-only DDR5 SPD decode (JESD400-5) from the kernel's spd5118 driver.
//!
//! Model-independent: any machine whose SMBus the kernel scans (i2c_piix4 on AMD)
//! exposes /sys/bus/i2c/drivers/spd5118/<bus>-<addr>/eeprom. Nothing is written.
//! These are the module's own JEDEC base timings, not what the memory controller
//! actually runs; live UMC timings are a separate, later step.

use serde_json::{json, Value};
use std::fs;
use std::path::Path;

const DRV: &str = "/sys/bus/i2c/drivers/spd5118";

fn modprobe(m: &str) { crate::modprobe(m); }

fn maker(bank: u8, id: u8) -> &'static str {
    match ((bank & 0x7F) as u16) << 8 | id as u16 {
        0x00AD => "SK hynix",
        0x00CE => "Samsung",
        0x002C => "Micron",
        0x0198 => "Kingston",
        0x029E => "Corsair",
        0x04CD => "G.Skill",
        0x0325 => "Kingmax",
        0x06C1 => "ADATA",
        0x0B83 => "Crucial",
        _ => "",
    }
}

/// Cycles at tCK for a minimum time, with JEDEC's 2.5 % rounding guard.
fn cycles(t_ps: u32, tck_ps: u32) -> u32 {
    if tck_ps == 0 { return 0; }
    ((t_ps as u64 * 1000 / tck_ps as u64 + 974) / 1000) as u32
}

// Extension offsets from ZenSMU aca7428 ops/memory/spd. Only display
// complete records. Never feed overclock profiles into AOD safety floors.
fn spd_crc(data:&[u8])->u16 {
    let mut crc=0u16;
    for &byte in data {
        crc^=(byte as u16)<<8;
        for _ in 0..8 {crc=if crc&0x8000!=0 {(crc<<1)^0x1021} else {crc<<1};}
    }
    crc
}

fn extension_profiles(b:&[u8])->Vec<Value> {
    let mut out=Vec::new();
    let mut add=|kind:&str,index:usize,ps:[i32;4],p:&[u8],start:usize| {
        let [ck,aa,rcd,rp]=ps;
        if !(150..=2500).contains(&ck) || ![aa,rcd,rp].iter().all(|v|(4000..=50000).contains(v)) {return}
        let clocks=|v:i32| cycles(v as u32,ck as u32);
        let word=|j:usize| i32::from(u16::from_le_bytes([p[j],p[j+1]]));
        let d4=kind=="XMP 2";
        let (ras,rc,wr,base,scale)=if d4 {
            let ras=(i32::from(p[11]&15)*256+i32::from(p[12]))*125;
            let rc=(i32::from(p[11]>>4)*256+i32::from(p[13]))*125+i32::from(p[34] as i8);
            (ras,rc,0,14,125)
        } else {(word(start+6),word(start+8),word(start+10),start+12,1000)};
        let optional=|v:i32|(v>0).then(||clocks(v));
        let mut profile=json!({"kind":kind,"index":index+1,"speed_mts":(2_000_000+ck/2)/ck,
            "tck_ps":ck,"mclk_mhz":1_000_000.0/ck as f64,
            "cl":clocks(aa),"rcd":clocks(rcd),"rp":clocks(rp),
            "ras":optional(ras),"rc":optional(rc),"wr":optional(wr),
            "rfc1":optional(word(base)*scale),"rfc2":optional(word(base+2)*scale)});
        profile[if d4 {"rfc4"} else {"rfcsb"}]=json!(optional(word(base+4)*scale));
        if d4 && p[0]!=0 {profile["vdd_mv"]=json!(u32::from(p[0]>>7)*1000+u32::from(p[0]&127)*10);}
        // Preserve the raw DDR5 voltage codes instead of guessing their scale.
        if !d4 {profile["voltage_codes"]=json!(&p[..3]);}
        out.push(profile);
    };
    if b.get(2)==Some(&12) && b.get(384..386)==Some(&[12,74][..]) {
        for i in 0..2 {
            let off=393+i*47;
            if let Some(p)=b.get(off..off+47) {
                if b[386] & (1<<i)==0 {continue}
                let t=|m:usize,f:usize| 125*i32::from(p[m])+i32::from(p[f] as i8);
                add("XMP 2",i,[t(3,38),t(8,37),t(9,36),t(10,35)],p,0);
            }
        }
    } else if b.get(2)==Some(&18) {
        let mut parse=|kind:&str,i:usize,off:usize,start:usize| {
            if let Some(p)=b.get(off..off+64) {
                let t=|j:usize| i32::from(u16::from_le_bytes([p[j],p[j+1]]));
                add(kind,i,[t(4),t(start),t(start+2),t(start+4)],p,start);
            }
        };
        if b.get(640..642)==Some(&[12,74][..]) && b.len()>=644 {
            for i in 0..3 {
                if b[643] & (1<<i)!=0 && !(i==2 && b.get(832..836)==Some(&b"EXPO"[..])) {
                    parse("XMP 3",i,704+i*64,16);
                }
            }
        }
        for base in [640,832] {
            if b.get(base..base+4)==Some(&b"EXPO"[..]) && b.len()>=base+8 {
                for i in 0..2 {
                    if b[base+6+i]&1!=0 {parse("EXPO",i,base+64+i*64,8);}
                }
                // ZenSMU stops at the first EXPO block. A second signature is not a second module.
                break;
            }
        }
    }
    out
}

fn xmp_header(b: &[u8], offset: usize) -> Value {
    let Some(h) = b.get(offset..offset+4) else { return Value::Null };
    if h[..2] != [0x0c,0x4a] { return Value::Null; }
    let (rev,flags)=if offset==640 {(h[2],h[3])} else {(h[3],h[2])};
    json!({"revision":format!("{}.{}",rev >> 4,rev & 15),"flags":flags,"offset":offset})
}

fn ddr4(b: &[u8]) -> Result<Value,String> {
    if b.len() < 352 || b[17] & 15 != 0 { return Err("short DDR4 SPD or unknown timebase".into()); }
    let ps = |m: u8, fine: usize| i32::from(m)*125 + i32::from(b[fine] as i8);
    let tck = ps(b[18],125);
    if !(250..=5000).contains(&tck) { return Err("invalid DDR4 tCK".into()); }
    let t = |n: i32| if n <= 0 { Value::Null } else { json!({"ns":n as f64/1000.0,"clk":cycles(n as u32,tck as u32)}) };
    let rfc = |i: usize| u16::from_le_bytes([b[i],b[i+1]]) as f64 / 8.0;
    let form = match b[3]&15 {1=>"RDIMM",2=>"UDIMM",3=>"SODIMM",4=>"LRDIMM",_=>"?"};
    let ranks=1+((b[12]>>3)&7);
    let device=4u32.checked_shl(u32::from(b[12]&7)).filter(|&x|x<=32);
    let bus=8u32.checked_shl(u32::from(b[13]&7)).filter(|&x|x<=64);
    let density=match b[4]&15 {n @ 0..=7=>Some(256u32<<n),8=>Some(12288),9=>Some(24576),_=>None};
    let size=density.zip(device).zip(bus).and_then(|((mb,d),w)|
        (w>=d && b[6]&0x80==0 && b[12]&0x40==0).then_some(mb/8*(w/d)*u32::from(ranks)));
    let cas=u32::from_le_bytes([b[20],b[21],b[22],b[23]]);
    let cls:Vec<u32>=(0..30u32).filter(|i|cas&(1u32<<*i)!=0)
        .map(|i|i+if cas>>31==1 {23} else {7}).collect();
    Ok(json!({"type":"DDR4","form":form,
        "ranks":ranks,"device_width":device,"bus_width":bus,"capacity_mib":size,"cas_supported":cls,
        "crc_valid":spd_crc(&b[..126])==u16::from_le_bytes([b[126],b[127]]),
        "tRFC4_ns":rfc(34),"tFAW":t((i32::from(b[36]&15)*256+i32::from(b[37]))*125),
        "tRRDS":t(ps(b[38],119)),"tRRDL":t(ps(b[39],118)),"tCCDL":t(ps(b[40],117)),
        "tWR":t((i32::from(b[41]&15)*256+i32::from(b[42]))*125),
        "tWTRS":t((i32::from(b[43]&15)*256+i32::from(b[44]))*125),
        "tWTRL":t((i32::from(b[43]>>4)*256+i32::from(b[45]))*125),"manufacturer":maker(b[320],b[321]),
        "manufacturer_id":format!("{:02X}{:02X}", b[320]&127,b[321]),"dram_manufacturer":maker(b[350],b[351]),
        "part":String::from_utf8_lossy(&b[329..349]).trim(),"tck_ps":tck,"speed_mts":2_000_000/tck,
        "tAA":t(ps(b[24],123)),"tRCD":t(ps(b[25],122)),"tRP":t(ps(b[26],121)),
        "tRAS":t(((i32::from(b[27]&15)<<8)+i32::from(b[28]))*125),
        "tRC":t(((i32::from(b[27]>>4)<<8)+i32::from(b[29]))*125+i32::from(b[120] as i8)),
        "tRFC1_ns":rfc(30),"tRFC2_ns":rfc(32),"xmp":xmp_header(b,384),"profiles":extension_profiles(b)}))
}

pub fn decode(b: &[u8]) -> Result<Value, String> {
    if b.get(2) == Some(&0x0c) { return ddr4(b); }
    // Highest byte used below is 553 (DRAM manufacturer ID).
    if b.len() < 554 { return Err(format!("SPD too short ({} bytes)", b.len())); }
    if b[2] != 0x12 { return Err(format!("not DDR5 SPD (type byte {:#04x})", b[2])); }
    let w = |o: usize| u16::from_le_bytes([b[o], b[o + 1]]) as u32;
    let tck = w(20);
    let mt = 2_000_000u32.checked_div(tck).unwrap_or(0);
    let form = match b[3] & 0x0F { 1 => "RDIMM", 2 => "UDIMM", 3 => "SODIMM", 4 => "LRDIMM", 0x0B => "CAMM2", _ => "?" };
    let die_gb = match b[4] & 0x1F { 1 => 4, 2 => 8, 3 => 12, 4 => 16, 5 => 24, 6 => 32, 7 => 48, 8 => 64, _ => 0 };
    let part = String::from_utf8_lossy(&b[521..551]).trim().to_string();
    let t = |o: usize| { let ps = w(o); json!({"ns": ps as f64 / 1000.0, "clk": cycles(ps, tck)}) };
    let expo = [640,832].into_iter().find(|&o| b.get(o..o+4)==Some(&b"EXPO"[..]));
    Ok(json!({
        "type":"DDR5", "form": form,"crc_valid":spd_crc(&b[..510])==u16::from_le_bytes([b[510],b[511]]),"xmp":xmp_header(b,640),
        "expo_header":expo.and_then(|o| b.get(o+4..o+8)), "profiles":extension_profiles(b),
        "die_density_gbit": die_gb,
        "manufacturer": maker(b[512], b[513]),
        "manufacturer_id": format!("{:02X}{:02X}", b[512] & 0x7F, b[513]),
        "dram_manufacturer": maker(b[552], b[553]),
        "part": part,
        "tck_ps": tck,
        "speed_mts": mt,
        "tAA": t(30), "tRCD": t(32), "tRP": t(34), "tRAS": t(36), "tRC": t(38), "tWR": t(40),
        "tRFC1_ns": w(42), "tRFC2_ns": w(44), "tRFCsb_ns": w(46),
        "expo": expo.is_some(),
    }))
}

pub fn read_all() -> Value {
    if !Path::new(DRV).is_dir() { modprobe("spd5118"); }
    let mut mods = Vec::new();
    let mut errs = Vec::new();
    for driver in [DRV,"/sys/bus/i2c/drivers/ee1004"] {
        let Ok(rd) = fs::read_dir(driver) else { continue };
        let mut devs: Vec<_> = rd.filter_map(|e| e.ok()).map(|e| e.path())
            .filter(|p| p.join("eeprom").is_file()).collect();
        devs.sort();
        for d in devs {
            let slot = d.file_name().and_then(|n| n.to_str()).unwrap_or("?").to_string();
            match fs::read(d.join("eeprom")).map_err(|e| e.to_string()).and_then(|b| decode(&b)) {
                Ok(mut v) => { v["slot"] = json!(slot); mods.push(v); }
                Err(e) => errs.push(format!("{slot}: {e}")),
            }
        }
    }
    if mods.is_empty() {
        let why = if errs.is_empty() {
            "no SPD found — needs spd5118 or ee1004 and a scanned SMBus (i2c_piix4 / i2c_i801)".to_string()
        } else { errs.join("; ") };
        return json!({"ok": false, "error": why});
    }
    json!({"ok": true, "modules": mods, "errors": errs})
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn ddr4_crc_and_geometry() {
        let mut b=[0u8;512];
        b[2]=12; b[18]=5; b[4]=5; b[12]=9; b[13]=3; b[20]=1;
        let crc=spd_crc(&b[..126]).to_le_bytes();
        b[126..128].copy_from_slice(&crc);
        let v=decode(&b).unwrap();
        assert_eq!(v["capacity_mib"],16384);
        assert_eq!(v["cas_supported"],json!([7]));
        assert_eq!(v["crc_valid"],true);
        b[40]^=1;
        assert_eq!(decode(&b).unwrap()["crc_valid"],false);
    }
    #[test]
    fn truncated_extension_is_not_a_profile() {
        let mut b=[0u8;1024]; b[2]=18; b[832..836].copy_from_slice(b"EXPO"); b[839]=1;
        for (i,n) in [(4,333u16),(8,10000),(10,12000),(12,12000)] {
            b[960+i..962+i].copy_from_slice(&n.to_le_bytes());
        }
        for n in 0..1024 {assert!(extension_profiles(&b[..n]).is_empty());}
        assert_eq!(extension_profiles(&b)[0]["index"],2);
    }
    #[test]
    fn ddr4_fine_time_and_xmp() {
        let mut b = [0u8;512];
        b[2]=12; b[18]=7; b[125]=(-42i8) as u8;
        b[384..388].copy_from_slice(&[12,74,1,32]);
        let v=decode(&b).unwrap();
        assert_eq!(v["tck_ps"],833);
        assert_eq!(v["xmp"]["revision"],"2.0");
        assert!(decode(&b[..351]).is_err());
        assert!(decode(&b[..352]).unwrap()["xmp"].is_null());
    }
    #[test]
    fn decodes_5600_cl46() {
        let mut b = vec![0u8; 1024];
        b[2] = 0x12; b[3] = 0x03; b[4] = 0x04;
        b[20..22].copy_from_slice(&357u16.to_le_bytes());      // DDR5-5600
        b[30..32].copy_from_slice(&16_000u16.to_le_bytes());   // tAA 16 ns at 357 ps -> 44.8 -> CL 45
        b[512] = 0x80; b[513] = 0xAD;
        b[521..529].copy_from_slice(b"HMCG88AG");
        let v = decode(&b).unwrap();
        assert_eq!(v["speed_mts"], 5602);
        assert_eq!(v["form"], "SODIMM");
        assert_eq!(v["manufacturer"], "SK hynix");
        assert_eq!(v["tAA"]["clk"], 45);
    }
}

// ── live timings from the AMD memory controller (UMC) ─────────────────────────
//
// AM5-family DDR5 UMC register map (Zen 4 / Zen 5), channel 0 at SMN 0x50000,
// channel N at +N*0x100000. Every field below was checked against ZenTimings 1.39
// on a Ryzen 9 9955HX3D (Fire Range, SMCN19WW) with hand-tuned BIOS timings.
// tRFCsb is deliberately absent here: safe_floor() trusts every value in this table. It is only shown (controller_modes).
// Read through ryzen_smu's SMN interface; nothing is written to the UMC.

const SMN: &str = "/sys/kernel/ryzen_smu_drv/smn";
const UMC0: u32 = 0x50000;
const UMC_STRIDE: u32 = 0x100000;

/// (name, register offset from UMC base + 0x200 block, low bit, width)
const UMC_FIELDS: &[(&str, u32, u32, u32)] = &[
    ("tCL", 0x204, 0, 6), ("tRAS", 0x204, 8, 7), ("tRCDRD", 0x204, 16, 6), ("tRCDWR", 0x204, 24, 6),
    ("tRC", 0x208, 0, 8), ("tRP", 0x208, 16, 6),
    ("tRRDS", 0x20C, 0, 5), ("tRRDL", 0x20C, 8, 5), ("tRTP", 0x20C, 24, 5),
    ("tFAW", 0x210, 0, 8),
    ("tCWL", 0x214, 0, 6), ("tWTRS", 0x214, 8, 5), ("tWTRL", 0x214, 16, 7),
    ("tWR", 0x218, 0, 8),
    ("tRdRdScl", 0x220, 24, 6), ("tRdRdSc", 0x220, 16, 4), ("tRdRdSd", 0x220, 8, 4), ("tRdRdDd", 0x220, 0, 4),
    ("tWrWrScl", 0x224, 24, 6), ("tWrWrSc", 0x224, 16, 4), ("tWrWrSd", 0x224, 8, 6), ("tWrWrDd", 0x224, 0, 4),
    ("tWrRd", 0x228, 0, 4), ("tRdWr", 0x228, 8, 6),
    ("tREFI", 0x230, 0, 16),
    // Order from ZenSMU ops/memory/umc.rs and ZenStates-Core DDR5Dictionary.cs, which agree. Our capture runs equal
    // pairs (40/40, 32/32), so it cannot confirm it by itself.
    ("tMRD", 0x234, 0, 6), ("tMOD", 0x234, 8, 6), ("tMRDPDA", 0x234, 16, 6), ("tMODPDA", 0x234, 24, 6),
    // Widths of tSTAG and tPHYWRD (28:29 is PARINL): ZenStates-Core DDR5Dictionary.cs.
    ("tSTAG", 0x250, 16, 11),
    ("tPHYWRL", 0x258, 8, 8), ("tPHYRDL", 0x258, 16, 8), ("tPHYWRD", 0x258, 24, 3),
    // One register per chip select: decode_umc() reads the one in use.
    ("tRFC1", 0x260, 0, 11), ("tRFC2", 0x260, 16, 11),
];

/// One SMN read: address write + value read on ONE descriptor under an
/// exclusive flock. ryzen_smu keeps the SMN address in a single driver-global
/// slot, so two unsynchronised readers (two helper calls, a monitor) could read
/// each other's register — and aod_verify trusts these values before an EFI write.
fn smn_read(addr: u32) -> Result<u32, String> {
    use std::os::unix::fs::{FileExt, OpenOptionsExt};
    let f = fs::OpenOptions::new().read(true).write(true).custom_flags(libc::O_CLOEXEC).open(SMN)
        .map_err(|e| format!("smn open: {e}"))?;
    let _lock = crate::FdLock::exclusive(&f).map_err(|e| format!("smn lock: {e}"))?;
    // ryzen_smu >= 0.1.9 gives the result only to the process that wrote the address (EAGAIN
    // otherwise) and fails the address write itself (EIO) when the SMN read failed.
    for attempt in 0.. {
        if f.write_at(&addr.to_le_bytes(), 0).map_err(|e| format!("smn write: {e}"))? != 4 {
            return Err("smn write: short write".into());
        }
        let mut b = [0u8; 4];
        match f.read_at(&mut b, 0) {
            Ok(4) => return Ok(u32::from_le_bytes(b)),
            Ok(_) => return Err("smn read: short read".into()),
            Err(e) if attempt < 3 && e.raw_os_error() == Some(libc::EAGAIN) => continue,
            Err(e) => return Err(format!("smn read: {e}")),
        }
    }
    unreachable!()
}

/// The SMN node exists only once ryzen_smu's PCI driver has probed, which can
/// trail the module load (async probe, a fresh modprobe, resume rebind). The
/// old single exists() check reported "not loaded" in that window.
fn smn_ready() -> bool {
    if Path::new(SMN).exists() { return true; }
    modprobe("ryzen_smu");
    if !Path::new("/sys/module/ryzen_smu").exists() { return false; }
    for _ in 0..30 {
        if Path::new(SMN).exists() { return true; }
        std::thread::sleep(std::time::Duration::from_millis(100));
    }
    false
}

fn amd_family() -> Option<u32> {
    let info = crate::cpuinfo_head();
    if !info.lines().any(|l| l.starts_with("vendor_id") && l.contains("AuthenticAMD")) { return None; }
    info.lines().find(|l| l.starts_with("cpu family"))
        .and_then(|l| l.split(':').nth(1)).and_then(|v| v.trim().parse().ok())
}

/// The first populated chip select of the channel (bit 0 of its base address register).
fn chip_select(regs: &dyn Fn(u32) -> Result<u32, String>) -> Option<u32> {
    (0..4).find(|cs| regs(cs * 4).is_ok_and(|w| w != u32::MAX && w & 1 != 0))
}

pub fn decode_umc(regs: &dyn Fn(u32) -> Result<u32, String>) -> Result<Value, String> {
    let mclk = regs(0x200)? & 0xFFFF;
    let mut t = serde_json::Map::new();
    let cs = chip_select(regs).unwrap_or(0);
    for &(name, off, lo, w) in UMC_FIELDS {
        let off = if off == 0x260 { off + cs * 4 } else { off };
        t.insert(name.into(), json!((regs(off)? >> lo) & ((1u32 << w) - 1)));
    }
    let g = |k: &str| t[k].as_u64().unwrap_or(0);
    let (cl, cwl, rc, ras, rp, rfc1, rfc2) = (g("tCL"), g("tCWL"), g("tRC"), g("tRAS"), g("tRP"), g("tRFC1"), g("tRFC2"));
    // Sanity: the map must describe a DDR5 controller running plausible timings.
    // Loose on purpose: tCWL and tRC are user-tunable, so only physically
    // impossible combinations are rejected.
    if !(800..=6000).contains(&mclk) || !(10..=80).contains(&cl) || cwl > cl || cwl * 2 < cl
        || rc < ras || rp == 0 || ras == 0 {
        return Err(format!("UMC registers do not look like DDR5 timings on this CPU (MCLK {mclk}, tCL {cl}, tCWL {cwl}) — \
            register map not verified here"));
    }
    let ns = |clk: u64| (clk as f64 * 1000.0 / mclk as f64 * 100.0).round() / 100.0;
    t.insert("tRFC1_ns".into(), json!(ns(rfc1)));
    t.insert("tRFC2_ns".into(), json!(ns(rfc2)));
    Ok(json!({"mclk_mhz": mclk, "speed_mts": mclk * 2, "timings": t}))
}

/// Controller modes and refresh details for display only (bit map: ZenSMU ops/memory/umc.rs, DDR5).
/// Kept out of "timings": the BIOS editor's floors and layout check trust those, and these are not
/// checked against ZenTimings on this machine. A register that cannot be read leaves its keys out.
fn controller_modes(regs: &dyn Fn(u32) -> Result<u32, String>) -> Value {
    let word = |off: u32| regs(off).ok().filter(|w| *w != 0 && *w != u32::MAX);
    let mut m = serde_json::Map::new();
    let mclk = word(0x200).map_or(0, |w| w & 0xFFFF);
    let ns = |clk: u32| (clk as f64 * 1000.0 / mclk as f64 * 100.0).round() / 100.0;
    if let Some(w) = word(0x200) {
        m.insert("command_rate".into(), json!(if w & (1 << 17) != 0 { "2T" } else { "1T" }));
        m.insert("gear_down".into(), json!(w & (1 << 18) != 0));
    }
    if let Some(w) = word(0x12C) {
        // As ZenStates-Core Ddr5Timings.cs: bit 1 per-bank, bit 19 all-bank refresh, 18:16 fine granularity (2 and up reserved).
        let mode = match (w & (1 << 1) != 0, w & (1 << 19) != 0, (w >> 16) & 7) {
            (true, true, _) => Some("mixed"), (true, false, _) => Some("per-bank"),
            (false, _, 0) => Some("1x"), (false, _, 1) => Some("2x (FGR)"), _ => None,
        };
        if let Some(mode) = mode { m.insert("refresh_mode".into(), json!(mode)); }
        // Bit 29 is the kind of power-down, but the sources disagree on what its values mean.
        m.insert("power_down".into(), json!(if w & (1 << 28) != 0 { "on" } else { "off" }));
    }
    if mclk > 0 {
        if let Some(w) = word(0x230).filter(|w| w & 0xFFFF != 0) { m.insert("tREFI_ns".into(), json!(ns(w & 0xFFFF))); }
        if let Some(clk) = chip_select(regs).and_then(|cs| word(0x2C0 + cs * 4)).map(|w| w & 0x7FF).filter(|c| *c != 0) {
            m.insert("tRFCsb".into(), json!(clk));
            m.insert("tRFCsb_ns".into(), json!(ns(clk)));
        }
    }
    Value::Object(m)
}

pub fn read_umc() -> Result<Value, String> {
    match amd_family() {
        Some(f) if f >= 0x19 => {}
        Some(f) => return Err(format!("CPU family {f:#x}: UMC map only verified for AM5-generation (Zen 4/5)")),
        None => return Err("not an AMD CPU: live timings are read from the AMD memory controller".into()),
    }
    if !smn_ready() {
        return Err(if Path::new("/sys/module/ryzen_smu").exists() {
            format!("ryzen_smu is loaded but {SMN} did not appear (driver not bound to the CPU's PCI root yet)")
        } else {
            "ryzen_smu not loaded (needed for live timings)".into()
        });
    }
    let ch0 = decode_umc(&|off| smn_read(UMC0 + off))?;
    // Second channel: report whether it runs the same timings.
    let ch1 = decode_umc(&|off| smn_read(UMC0 + UMC_STRIDE + off)).ok();
    let mut v = ch0.clone();
    v["modes"] = controller_modes(&|off| smn_read(UMC0 + off));
    v["channels_match"] = json!(ch1.as_ref().map(|c| c["timings"] == ch0["timings"]));
    Ok(v)
}

pub fn read_everything() -> Value {
    let mut v = read_all();
    if let Some(c)=crate::pmtable::memory_clocks() {v["memory_clocks"]=c;}
    let spd_ok = v["ok"].as_bool().unwrap_or(false);
    if !spd_ok {
        v["spd_error"] = v["error"].take();
        v.as_object_mut().map(|o| o.remove("error"));
    }
    let ddr4 = v["modules"].as_array().is_some_and(|a| a.iter().any(|m| m["type"] == "DDR4"));
    match if ddr4 { Err("DDR4: DDR5 UMC decoder disabled".to_owned()) } else { read_umc() } {
        Ok(u) => {
            v["umc"] = u;
            if let Some(e) = crate::aod_inventory::memory_electrical() { v["electrical"] = e; }
        }
        Err(e) => v["umc_error"] = json!(e),
    }
    let ok = spd_ok || v.get("umc").is_some();
    v["ok"] = json!(ok);
    if !ok {
        v["error"] = json!(format!("{}; {}", v["spd_error"].as_str().unwrap_or(""), v["umc_error"].as_str().unwrap_or("")));
    }
    v
}

#[cfg(test)]
mod floor_tests {
    use super::*;
    #[test]
    fn floor_from_spd_and_running() {
        // DDR5-5600 module: tAA 16 ns, tRAS 32 ns, tRFC1 295 ns.
        let spd = vec![json!({"tAA": {"ns": 16.0}, "tRAS": {"ns": 32.0}, "tRFC1_ns": 295, "tRFC2_ns": 160, "tRFCsb_ns": 130})];
        let stock = json!({"speed_mts": 5600, "timings": {"tCL": 46, "tRAS": 90, "tRFC1": 826}});
        assert_eq!(safe_floor("tCL", &spd, &stock), Some(46));      // 44.8 -> 45 -> even
        assert_eq!(safe_floor("tRAS", &spd, &stock), Some(90));     // 89.6 -> 90
        assert_eq!(safe_floor("tRFC1", &spd, &stock), Some(826));   // 295 ns at 357 ps
        assert_eq!(safe_floor("tRFCsb", &spd, &stock), Some(365));  // not reported by the controller: SPD only (364.1 rounds up)
        assert_eq!(safe_floor("tRTP", &spd, &stock), None);         // nothing in the SPD, not reported
        // Not in the SPD but reported by the controller: what trained is the floor.
        let with_faw = json!({"speed_mts": 5600, "timings": {"tFAW": 32, "tRTP": 21}});
        assert_eq!(safe_floor("tFAW", &spd, &with_faw), Some(32));
        assert_eq!(safe_floor("tRTP", &[], &with_faw), Some(21));
        // Hand-tuned and running: what already trained is the floor.
        let tuned = json!({"speed_mts": 5600, "timings": {"tCL": 38, "tRAS": 60, "tRFC1": 560}});
        assert_eq!(safe_floor("tCL", &spd, &tuned), Some(38));
        assert_eq!(safe_floor("tRFC1", &spd, &tuned), Some(560));
        // No SPD readable: the running value.
        assert_eq!(safe_floor("tCL", &[], &tuned), Some(38));
        assert_eq!(safe_floor("tRFCsb", &[], &tuned), None);
    }
}

#[cfg(test)]
mod umc_tests {
    use super::*;
    #[test]
    fn decodes_zentimings_capture() {
        // SMN dump from a 9955HX3D, checked against ZenTimings 1.39.
        let regs = |off: u32| -> Result<u32, String> {
            Ok(match off {
                0x200 => 0x80050af0, 0x204 => 0x26263c26, 0x208 => 0x00260062, 0x20C => 0x10000c08,
                0x210 => 0x18, 0x214 => 0x000e0824, 0x218 => 0x36, 0x220 => 0x06010707, 0x224 => 0x0c010c0c,
                0x228 => 0x1008, 0x230 => 0x00c02a8c, 0x234 => 0x20202828, 0x250 => 0x70000,
                0x258 => 0x0622181a, 0x260 => 0x01900230, _ => 0,
            })
        };
        let v = decode_umc(&regs).unwrap();
        let t = &v["timings"];
        assert_eq!(v["speed_mts"], 5600);
        for (k, want) in [("tCL", 38), ("tRCDRD", 38), ("tRCDWR", 38), ("tRP", 38), ("tRAS", 60), ("tRC", 98),
                          ("tRRDS", 8), ("tRRDL", 12), ("tFAW", 24), ("tWTRS", 8), ("tWTRL", 14), ("tWR", 54),
                          ("tRTP", 16), ("tCWL", 36), ("tRdWr", 16), ("tWrRd", 8), ("tRdRdScl", 6), ("tRdRdSc", 1),
                          ("tRdRdSd", 7), ("tRdRdDd", 7), ("tWrWrScl", 12), ("tWrWrSc", 1), ("tWrWrSd", 12),
                          ("tWrWrDd", 12), ("tREFI", 10892), ("tMOD", 40), ("tMRD", 40), ("tMODPDA", 32),
                          ("tMRDPDA", 32), ("tSTAG", 7), ("tPHYWRD", 6), ("tPHYRDL", 34), ("tPHYWRL", 24),
                          ("tRFC1", 560), ("tRFC2", 400)] {
            assert_eq!(t[k], want, "{k}");
        }
        assert_eq!(t["tRFC1_ns"], 200.0);
        // Same capture: GDM on, 1T. Registers it does not hold are left out, not reported as "off".
        let m = controller_modes(&regs);
        assert_eq!(m, json!({"command_rate": "1T", "gear_down": true, "tREFI_ns": 3890.0}));
        assert!(t.get("tRFCsb").is_none());
    }
    /// tWrWrSd is 6 bits wide: a value above 15 must not be cut, or safe_floor() drops with it.
    #[test]
    fn twrwrsd_above_15_is_not_cut() {
        let regs = |off: u32| -> Result<u32, String> {
            Ok(match off { 0x200 => 0x0af0, 0x204 => 0x26263c26, 0x208 => 0x00260062, 0x214 => 0x24, 0x224 => 0x0c01120c, _ => 0 })
        };
        let v = decode_umc(&regs).unwrap();
        assert_eq!(v["timings"]["tWrWrSd"], 18);
        assert_eq!(safe_floor("tWrWrSd", &[], &v), Some(18));
    }
    /// tRFC has one register per chip select; an unused one holds its reset value (0x00C00138), not the running timing.
    #[test]
    fn trfc_comes_from_the_populated_chip_select() {
        let regs = |enabled: u32| move |off: u32| -> Result<u32, String> {
            Ok(match off {
                0x200 => 0x0af0, 0x204 => 0x26263c26, 0x208 => 0x00260062, 0x214 => 0x24,
                0x260 => 0x00C0_0138, 0x264 => 0x00C0_0138, 0x268 => 0x0190_0230, _ if off == enabled => 1, _ => 0,
            })
        };
        let trfc = |enabled| { let v = decode_umc(&regs(enabled)).unwrap(); (v["timings"]["tRFC1"].clone(), v["timings"]["tRFC2"].clone()) };
        assert_eq!(trfc(0x008), (json!(560), json!(400)));
        assert_eq!(trfc(0x000), (json!(312), json!(192)));
        assert_eq!(trfc(u32::MAX), (json!(312), json!(192))); // no chip select readable: the first register, as before
    }
    /// Neighbouring fields: PARINL sits above tPHYWRD, and tSTAG is 11 bits wide.
    #[test]
    fn phywrd_and_stag_field_widths() {
        let regs = |off: u32| -> Result<u32, String> {
            Ok(match off { 0x200 => 0x0af0, 0x204 => 0x26263c26, 0x208 => 0x00260062, 0x214 => 0x24,
                           0x250 => 0x0123_0000, 0x258 => 0x3622_181a, _ => 0 })
        };
        let v = decode_umc(&regs).unwrap();
        assert_eq!((&v["timings"]["tPHYWRD"], &v["timings"]["tSTAG"]), (&json!(6), &json!(0x123)));
    }
    #[test]
    fn refresh_modes() {
        let mode = |w: u32| controller_modes(&|off| if off == 0x12C { Ok(w) } else { Err("x".into()) })["refresh_mode"].clone();
        assert_eq!(mode(1 << 28), "1x");
        assert_eq!(mode(1 << 16), "2x (FGR)");
        assert_eq!(mode(2 << 16), Value::Null); // reserved
        assert_eq!(mode(1 << 1 | 1 << 19), "mixed");
        assert_eq!(mode(1 << 1), "per-bank");
        assert_eq!(mode(1 << 1 | 1 << 16), "per-bank"); // the per-bank bit decides before the FGR field
    }
    #[test]
    fn controller_modes_from_the_populated_chip_select() {
        let regs = |off: u32| -> Result<u32, String> {
            Ok(match off {
                0x200 => 0x00020af0, 0x12C => 0x3001_0000, 0x004 => 1, 0x2C0 => 0x003C_0111, 0x2C4 => 0x003C_017B,
                0x230 => u32::MAX, _ => 0,
            })
        };
        assert_eq!(controller_modes(&regs), json!({"command_rate": "2T", "gear_down": false,
            "refresh_mode": "2x (FGR)", "power_down": "on", "tRFCsb": 379, "tRFCsb_ns": 135.36}));
        assert_eq!(controller_modes(&|_| Err("x".into())), json!({}));
    }
}

// ── AOD (AMD Overclocking) setup variable: boot-time DRAM timing overrides ────
//
// Mapped on Legion Pro 7 16AFR10H (SMCN19WW) by changing one timing in the BIOS
// and diffing the variable. Data (after efivarfs' 4 attribute bytes) at 0x3C holds
// 26 records of {u8 mode (1 = manual, 0 = auto), u16 value LE}: MEMCLK speed, then
// AMD CBS's DDR5 order. Only records whose stored manual value matches the live
// UMC value were verified; only those are editable. tRCD's record holds 8 while the
// controller runs 38, so its meaning is unknown and it is left alone.
// Takes effect on the next boot; the firmware ignores it while
// AmdVariableProtection is on.

const AOD_VAR: &str = "/sys/firmware/efi/efivars/AodSetupRpl-5ed15dc0-edef-4161-9151-6014c4cc630c";
const AOD_SIZE: usize = 804;
const AOD_BASE: usize = 4 + 0x3C;          // file offset of the speed record
const BACKUP_DIR: &str = "/var/lib/centurion";

/// (name, record index, min, max). Index 0 is MEMCLK speed (not editable).
const AOD_FIELDS: &[(&str, usize, u16, u16)] = &[
    ("tCL", 1, 22, 62), ("tRP", 3, 22, 63), ("tRAS", 4, 30, 127), ("tRC", 5, 60, 255),
    ("tWR", 6, 24, 127), ("tRFC1", 7, 200, 2000), ("tRFC2", 8, 150, 1500), ("tRFCsb", 9, 150, 1500),
    ("tRTP", 10, 6, 31), ("tRRDL", 11, 4, 31), ("tRRDS", 12, 4, 31), ("tFAW", 13, 16, 80),
    ("tWTRL", 14, 6, 60), ("tWTRS", 15, 2, 30), ("tRdRdScl", 16, 1, 15), ("tWrWrScl", 20, 1, 63),
    ("tWrWrSd", 22, 1, 15), ("tWrWrDd", 23, 1, 15), ("tRdWr", 25, 4, 63),
];

#[cfg(test)]
mod aod_range_tests {
    use super::*;
    /// A BIOS override must fit the controller register field it ends up in (UMC_FIELDS widths):
    /// a larger value cannot be programmed as written (truncated or rejected at training).
    #[test]
    fn aod_max_fits_umc_field() {
        for &(name, _, lo, hi) in AOD_FIELDS {
            assert!(lo <= hi, "{name}");
            if let Some(&(_, _, _, w)) = UMC_FIELDS.iter().find(|f| f.0 == name) {
                assert!(u32::from(hi) < (1u32 << w), "{name}: max {hi} does not fit a {w}-bit field");
            }
        }
    }
}

/// BIOS releases whose AodSetupRpl layout was mapped/checked. A newer release may move the records,
/// so it stays view-only until it is verified and added here (keep in step with gui/src/memorydialog.cpp).
const AOD_VERIFIED_BIOS: &[&str] = &["SMCN19WW", "SMCN20WW"];

fn aod_supported() -> Result<(), String> {

    let bios = dmi("bios_version");
    if !crate::machine::verified_firmware() {
        return Err(format!("editing is only mapped for Legion Pro 7 16AFR10H with BIOS {} (this one: {}); \
            this machine is view-only", AOD_VERIFIED_BIOS.join(" / "), if bios.is_empty() { "unknown" } else { &bios }));
    }
    Ok(())
}

fn dmi(n: &str) -> String {
    fs::read_to_string(format!("/sys/class/dmi/id/{n}")).map(|s| s.trim().to_string()).unwrap_or_default()
}

fn aod_load() -> Result<Vec<u8>, String> {
    use std::io::Read;
    let mut b = Vec::new();
    fs::File::open(AOD_VAR).and_then(|mut f| f.read_to_end(&mut b)).map_err(|e| format!("AodSetupRpl: {e}"))?;
    if b.len() != AOD_SIZE { return Err(format!("AodSetupRpl is {} bytes, mapped layout is {AOD_SIZE}", b.len())); }
    Ok(b)
}

fn rec(b: &[u8], i: usize) -> (u8, u16) {
    let o = AOD_BASE + 3 * i;
    (b[o], u16::from_le_bytes([b[o + 1], b[o + 2]]))
}

/// Written by aod_write (tmpfs, gone after a reboot): path of the variable image the firmware booted
/// with, i.e. the backup taken before the first write of this boot.
const PENDING: &str = "/run/centurion/aod-pending";

/// The image the firmware applied at this boot when an edit is waiting for a reboot.
fn boot_image() -> Option<Vec<u8>> {
    let p = crate::read_root_file(PENDING, 512)?;
    let p = Path::new(p.trim());
    if p.parent() != Some(Path::new(BACKUP_DIR)) { return None; }
    fs::symlink_metadata(p).ok().filter(|m| m.is_file() && m.len() == AOD_SIZE as u64)?;
    fs::read(p).ok()
}

/// Layout check against the running controller: the speed must agree, and tRAS when its record is in
/// use. An Auto record's stored number is not what the BIOS runs (stock BIOS: every record is Auto),
/// and a record edited since boot is not running yet — comparing those made the editor refuse a
/// machine it had mapped correctly. With an edit pending, the image the firmware booted with is checked.
fn aod_verify(b: &[u8]) -> Result<Value, String> {
    let live = read_umc()?;
    let (_, speed) = rec(b, 0);
    if speed as u64 != live["speed_mts"].as_u64().unwrap_or(0) {
        return Err(format!("AodSetupRpl does not match the running controller (speed {speed}) — layout not trusted"));
    }
    let booted = boot_image();
    let (mode, ras) = rec(booted.as_deref().unwrap_or(b), 4);
    if mode == 1 && ras as u64 != live["timings"]["tRAS"].as_u64().unwrap_or(0) {
        return Err(format!("AodSetupRpl does not match the running controller (tRAS {ras}) — layout not trusted"));
    }
    Ok(live)
}

/// AOD field -> the SPD minimum time it must respect (decode() key; `true` = {"ns"} object, `false` = plain ns).
const SPD_MIN_TIME: &[(&str, &str, bool)] = &[
    ("tCL", "tAA", true), ("tRP", "tRP", true), ("tRAS", "tRAS", true), ("tRC", "tRC", true), ("tWR", "tWR", true),
    ("tRFC1", "tRFC1_ns", false), ("tRFC2", "tRFC2_ns", false), ("tRFCsb", "tRFCsb_ns", false),
];

/// Lowest value known to be safe for a field at the speed the controller runs, in clocks:
/// the minimum time the installed modules declare in their SPD (worst module, JEDEC rounding, tCL even),
/// or the value the controller trained with on this boot when that is lower still (a tighter value that
/// already works here is not a new risk). AOD_FIELDS' fixed minimums ignore the modules entirely — a value
/// between that minimum and this floor can fail memory training, i.e. a machine that does not start —
/// so anything below the floor needs its own confirmation. Fields the SPD says nothing about use the
/// running value alone; a field neither the SPD nor the controller reports has no floor.
fn safe_floor(name: &str, spd: &[Value], live: &Value) -> Option<u64> {
    let running = live["timings"][name].as_u64().filter(|v| *v > 0);
    let Some(&(_, key, obj)) = SPD_MIN_TIME.iter().find(|f| f.0 == name) else { return running };
    let speed = live["speed_mts"].as_u64().filter(|v| *v > 0)?;
    let tck_ps = (2_000_000 / speed) as u32;
    let from_spd = spd.iter().filter_map(|m| {
        let ns = if obj { m[key]["ns"].as_f64() } else { m[key].as_f64() }.filter(|v| *v > 0.0)?;
        let clk = cycles((ns * 1000.0).round() as u32, tck_ps) as u64;
        Some(if name == "tCL" { clk + clk % 2 } else { clk })
    }).max();
    match (from_spd, running) {
        (Some(s), Some(r)) => Some(s.min(r)),
        (s, r) => s.or(r),
    }
}

fn spd_modules() -> Vec<Value> {
    read_all()["modules"].as_array().into_iter().flatten().filter(|m| m["type"] == "DDR5").cloned().collect()
}

const PROT_VAR: &str = "/sys/firmware/efi/efivars/AmdVariableProtection-408f573d-65ee-49ed-8bc5-5a32bbeae745";

/// AmdVariableProtection data byte (after the 4 attribute bytes). Observed 1 while the
/// BIOS option is enabled; any non-zero is treated as "protected".
fn protection() -> Option<bool> {
    fs::read(PROT_VAR).ok().filter(|b| b.len() >= 5).map(|b| b[4] != 0)
}

// Inventory only. AML names are hints, never callable paths or evidence
// that the efivar layout matches. Do not evaluate AML or return raw tables.
pub fn discover_aod() -> Value {
    use std::io::Read;
    let mut hints = Vec::new();
    let mut remaining = 16usize * 1024 * 1024;
    for entry in fs::read_dir("/sys/firmware/acpi/tables").into_iter().flatten().filter_map(Result::ok).take(256) {
        let name = entry.file_name().to_string_lossy().into_owned();
        if name != "DSDT" && !name.starts_with("SSDT") { continue; }
        let Ok(file) = fs::File::open(entry.path()) else { continue };
        let mut data = Vec::new();
        if file.take(remaining.min(4194304) as u64).read_to_end(&mut data).is_err() { continue; }
        remaining -= data.len();
        for tag in ["AOD_", "_AOD", "AOD0", "AOD1", "AodSetup"] {
            if data.windows(tag.len()).any(|w| w == tag.as_bytes()) { hints.push(json!({"table":name,"tag":tag})); }
        }
        if remaining == 0 { break; }
    }
    let mapped = aod_supported().is_ok() && aod_load().is_ok_and(|b| aod_verify(&b).is_ok());
    let fields: Vec<_> = AOD_FIELDS.iter().filter(|_| mapped).map(|&(n,_,lo,hi)| json!({"name":n,"min":lo,"max":hi})).collect();
    json!({"aml_hints":hints,"variable_present":Path::new(AOD_VAR).exists(),"mapped":mapped,"parameters":fields})
}

pub fn aod_get() -> Value {
    if let Err(e) = aod_supported() { return json!({"ok": false, "editable": false, "error": e}); }
    let b = match aod_load() { Ok(b) => b, Err(e) => return json!({"ok": false, "editable": false, "error": e}) };
    let live = match aod_verify(&b) { Ok(l) => l, Err(e) => return json!({"ok": false, "editable": false, "error": e}) };
    let spd = spd_modules();
    let fields: Vec<Value> = AOD_FIELDS.iter().map(|&(n, i, lo, hi)| {
        let (mode, v) = rec(&b, i);
        // "safe_min": values below it (down to "min") need the extra confirmation of aod_set.
        json!({"name": n, "manual": mode == 1, "value": v, "min": lo, "max": hi, "safe_min": safe_floor(n, &spd, &live)})
    }).collect();
    json!({"ok": true, "editable": true, "speed_mts": rec(&b, 0).1, "fields": fields, "protected": protection(),
           "pending": boot_image().is_some_and(|img| img != b),
           "backup": latest_backup().and_then(|p| p.file_name().map(|n| n.to_string_lossy().into_owned()))})
}

/// tune-profile-helper op "mem_snapshot" (any user, read-only; efivarfs files are world-readable): the BIOS
/// memory timing settings for Health → Curve stability → Memory test, kept with each result.
/// {"available": false, "error"} on a machine whose layout is not mapped; otherwise "speed_mts", "manual"
/// ({name: value} of the overridden fields; empty = all Auto) and "pending" (changed this boot: the
/// running timings are still the earlier ones until the next boot).
pub fn aod_snapshot() -> Value {
    match aod_supported().and_then(|_| aod_load()) {
        Ok(b) => aod_snapshot_of(&b, boot_image().is_some_and(|img| img != b)),
        Err(e) => json!({"available": false, "error": e}),
    }
}

fn aod_snapshot_of(b: &[u8], pending: bool) -> Value {
    let manual: serde_json::Map<String, Value> = AOD_FIELDS.iter()
        .filter_map(|&(n, i, _, _)| { let (mode, v) = rec(b, i); (mode == 1).then(|| (n.to_owned(), json!(v))) })
        .collect();
    json!({"available": true, "speed_mts": rec(b, 0).1, "manual": manual, "pending": pending})
}

#[cfg(test)]
mod aod_snapshot_tests {
    use super::*;
    #[test]
    fn only_overridden_fields_are_listed() {
        let mut b = vec![0u8; AOD_SIZE];
        let put = |b: &mut [u8], i: usize, mode: u8, v: u16| {
            let o = AOD_BASE + 3 * i;
            b[o] = mode;
            b[o + 1..o + 3].copy_from_slice(&v.to_le_bytes());
        };
        put(&mut b, 0, 1, 6000);
        put(&mut b, 1, 1, 36);   // tCL manual
        put(&mut b, 3, 0, 40);   // tRP auto: not listed
        let s = aod_snapshot_of(&b, true);
        assert_eq!(s["speed_mts"], 6000);
        assert_eq!(s["manual"], json!({"tCL": 36}));
        assert_eq!(s["pending"], true);
        assert_eq!(aod_snapshot_of(&vec![0u8; AOD_SIZE], false)["manual"], json!({}));
    }
}

fn set_immutable(path: &str, on: bool) -> Result<(), String> {
    use std::os::unix::io::AsRawFd;
    const GET: libc::c_ulong = 0x8008_6601;
    const SET: libc::c_ulong = 0x4008_6602;
    const IMM: libc::c_long = 0x10;
    let f = fs::File::open(path).map_err(|e| format!("{path}: {e}"))?;
    let mut flags: libc::c_long = 0;
    unsafe {
        if libc::ioctl(f.as_raw_fd(), GET as _, &mut flags) != 0 { return Err("FS_IOC_GETFLAGS failed".into()); }
        flags = if on { flags | IMM } else { flags & !IMM };
        if libc::ioctl(f.as_raw_fd(), SET as _, &flags) != 0 { return Err("FS_IOC_SETFLAGS failed".into()); }
    }
    Ok(())
}

/// Backups: AodSetupRpl-<secs>-<nanos>.bin (+ .json with the BIOS version).
fn backup_files() -> Vec<std::path::PathBuf> {
    let mut v: Vec<_> = fs::read_dir(BACKUP_DIR).into_iter().flatten().flatten().map(|e| e.path())
        .filter(|p| p.file_name().and_then(|n| n.to_str())
            .is_some_and(|n| n.starts_with("AodSetupRpl-") && n.ends_with(".bin") && !n.contains(".prerestore")))
        .filter(|p| fs::symlink_metadata(p).is_ok_and(|m| m.is_file() && m.len() == AOD_SIZE as u64))
        .collect();
    // Names sort by time: seconds are zero-padded in new names; old names
    // (AodSetupRpl-<secs>.bin) have the same digit count until 2286.
    v.sort();
    v
}

fn latest_backup() -> Option<std::path::PathBuf> { backup_files().pop() }

/// Saves `data` as a new, never-overwritten backup, synced to disk before the
/// caller touches the variable (the machine may not boot again afterwards).
fn save_backup(data: &[u8], tag: &str) -> Result<String, String> {
    use std::io::Write;
    use std::os::unix::fs::OpenOptionsExt;
    crate::secure_dir(BACKUP_DIR)?;
    let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
    let stem = format!("{BACKUP_DIR}/AodSetupRpl-{:010}-{:09}", t.as_secs(), t.subsec_nanos());
    let bin = format!("{stem}{tag}.bin");
    let mut f = fs::OpenOptions::new().write(true).create_new(true).mode(0o600)
        .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(&bin).map_err(|e| format!("backup {bin}: {e}"))?;
    f.write_all(data).and_then(|_| f.sync_all()).map_err(|e| format!("backup {bin}: {e}"))?;
    let meta = json!({"bios_version": dmi("bios_version"), "product": dmi("product_version"),
        "model":dmi("product_name"),"sha256":crate::bootlogo::sha256(data).to_vec()});
    crate::write_root_file(&format!("{stem}{tag}.json"), meta.to_string().as_bytes())?;
    Ok(bin)
}

/// One whole-variable efivarfs write (4 attribute bytes + data) for a variable
/// that already exists: the immutable flag efivarfs puts on it is cleared for
/// the write and put back afterwards. The caller reads back and logs.
pub(crate) fn efivar_write(path: &str, body: &[u8]) -> Result<(), String> {
    if !path.starts_with("/sys/firmware/efi/efivars/") || !Path::new(path).is_file() {
        return Err(format!("{path}: no such UEFI variable"));
    }
    set_immutable(path, false)?;
    let w = fs::OpenOptions::new().write(true).open(path)
        .and_then(|mut f| { use std::io::Write; f.write_all(body) });
    let _ = set_immutable(path, true);
    w.map_err(|e| format!("{path}: the firmware refused the write ({e}); nothing changed"))
}

/// Raw write of the whole variable (immutable flag cleared and restored).
fn aod_raw_write(b: &[u8]) -> Result<(), std::io::Error> {
    set_immutable(AOD_VAR, false).map_err(std::io::Error::other)?;
    let w = fs::OpenOptions::new().write(true).open(AOD_VAR).and_then(|mut f| { use std::io::Write; f.write_all(b) });
    let _ = set_immutable(AOD_VAR, true);
    w
}

/// Writes the whole variable (attributes + data), reads it back and, if the
/// result is not exactly `b`, puts `prev` back and verifies that too. An error
/// from the write does not prove the firmware is unchanged (it may have stored
/// part of it), so the variable is always re-read. Returns a record
/// {write, readback, rollback, state: original|requested|unknown}; Err carries
/// the same record plus "error".
fn aod_write(b: &[u8], prev: &[u8], backup: &str) -> Result<Value, Value> {
    crate::wlog::log("efivar", &format!("AodSetupRpl write {} bytes (backup {backup})", b.len()));
    let w = aod_raw_write(b);
    let now = aod_load().ok();
    let readback = match &now { Some(n) if n == b => "match", Some(_) => "differs", None => "unreadable" };
    if w.is_ok() && readback == "match" {
        // First write of this boot: `backup` is what the firmware booted with (see aod_verify).
        if !Path::new(PENDING).exists() && crate::secure_dir("/run/centurion").is_ok() {
            let _ = crate::write_root_file(PENDING, backup.as_bytes());
        }
        return Ok(json!({"write": "ok", "readback": readback, "rollback": "not needed", "state": "requested"}));
    }
    let wtxt = match &w { Ok(()) => "ok".to_string(), Err(e) => format!("error: {e}") };
    let (rollback, after) = if now.as_deref() == Some(prev) { ("not needed".to_string(), now.clone()) } else {
        let r = aod_raw_write(prev);
        let again = aod_load().ok();
        let ok = r.is_ok() && again.as_deref() == Some(prev);
        (if ok { "ok".to_string() } else { format!("failed: {}", r.err().map_or("read-back differs".to_string(), |e| e.to_string())) }, again)
    };
    let state = match after.as_deref() { Some(a) if a == prev => "original", Some(a) if a == b => "requested", _ => "unknown" };
    crate::wlog::log("efivar", &format!("AodSetupRpl write failed: write={wtxt} readback={readback} rollback={rollback} state={state}"));
    let prot = w.as_ref().err().is_some_and(|e| e.raw_os_error() == Some(libc::EROFS) || e.raw_os_error() == Some(libc::EPERM));
    let msg = if prot && state == "original" {
        "the firmware refused the write: AMD Variable Protection is on. Disable it in the BIOS \
         (advanced menu) and try again — it cannot be turned off from the OS. Nothing changed.".to_string()
    } else { format!("writing AodSetupRpl failed (write {wtxt}, read-back {readback}, rollback {rollback}); variable is now {state}; backup at {backup}") };
    Err(json!({"ok": false, "error": msg, "write": wtxt, "readback": readback, "rollback": rollback, "state": state}))
}

/// `below_safe_ok`: the caller confirmed, separately, every value below its safe floor (see safe_floor).
pub fn aod_set(values: Option<&Value>, below_safe_ok: bool) -> Value {
    let res = (|| -> Result<Value, String> {
        aod_supported()?;
        let vals = values.and_then(Value::as_object).ok_or("'values' must be an object {name: number}")?;
        let mut b = aod_load()?;
        let live = aod_verify(&b)?;
        let orig = b.clone();
        let spd = spd_modules();
        let mut below: Vec<Value> = Vec::new();
        for (name, v) in vals {
            let &(_, i, lo, hi) = AOD_FIELDS.iter().find(|f| f.0 == name).ok_or(format!("'{name}' is not editable"))?;
            let v = v.as_u64().filter(|&x| x >= lo as u64 && x <= hi as u64)
                .ok_or(format!("{name} must be {lo}..{hi}"))? as u16;
            if name == "tCL" && v % 2 != 0 { return Err("DDR5 tCL must be even".into()); }
            if let Some(floor) = safe_floor(name, &spd, &live).filter(|f| (v as u64) < *f) {
                below.push(json!({"name": name, "value": v, "safe_min": floor}));
            }
            let o = AOD_BASE + 3 * i;
            b[o] = 1;
            b[o + 1..o + 3].copy_from_slice(&v.to_le_bytes());
        }
        let g = |n: &str| AOD_FIELDS.iter().find(|f| f.0 == n).map(|f| rec(&b, f.1).1).unwrap_or(0);
        // Effective values: an Auto record's stored number is not what the BIOS runs, use the live one.
        let eff = |n: &str| -> u64 {
            let (m, v) = AOD_FIELDS.iter().find(|f| f.0 == n).map_or((0, 0), |f| rec(&b, f.1));
            if m == 1 { v as u64 } else { live["timings"][n].as_u64().unwrap_or(0) }
        };
        if ["tRC", "tRAS", "tRP"].iter().any(|k| vals.contains_key(*k)) && eff("tRC") < eff("tRAS") + eff("tRP") {
            return Err("tRC must be ≥ tRAS + tRP".into());
        }
        // Refresh ordering, only between records that are actually in use
        // (manual); an Auto record's stored number is not what the BIOS runs.
        let manual = |n: &str| AOD_FIELDS.iter().find(|f| f.0 == n).is_some_and(|f| rec(&b, f.1).0 == 1);
        for (hi, lo) in [("tRFC1", "tRFC2"), ("tRFC2", "tRFCsb"), ("tRFC1", "tRFCsb")] {
            if manual(hi) && manual(lo) && g(hi) < g(lo) { return Err(format!("{hi} must be ≥ {lo}")); }
        }
        if b == orig { return Ok(json!({"ok": true, "changed": false})); }
        if !below.is_empty() && !below_safe_ok {
            let list = below.iter().map(|x| format!("{} {} (safe minimum {})", x["name"].as_str().unwrap_or(""), x["value"], x["safe_min"]))
                .collect::<Vec<_>>().join(", ");
            return Ok(json!({"ok": false, "needs_confirm": true, "below": below, "error": format!(
                "{list}: tighter than the installed modules declare and than what runs now — the memory may not train \
                 and the machine may not start. Nothing was written; confirm these values separately to write them.")}));
        }
        let backup = save_backup(&orig, "")?;
        let rep = match aod_write(&b, &orig, &backup) { Ok(r) => r, Err(r) => return Ok(r) };
        // Per field: value before, requested, and what the firmware returns now.
        let after = aod_load().unwrap_or_default();
        let fields: Vec<Value> = vals.keys().filter_map(|n| AOD_FIELDS.iter().find(|f| f.0 == n)).map(|f| {
            let (bm, bv) = rec(&orig, f.1);
            json!({"name": f.0, "before": {"manual": bm == 1, "value": bv}, "requested": rec(&b, f.1).1, "readback": rec(&after, f.1).1})
        }).collect();
        Ok(json!({"ok": true, "changed": true, "backup": backup, "write": rep["write"], "readback": rep["readback"], "fields": fields}))
    })();
    res.unwrap_or_else(|e| json!({"ok": false, "error": e}))
}

/// Writes the newest backup back (the variable as it was before the last
/// edit). The current variable is backed up first, so this is reversible too.
pub fn aod_restore() -> Value {
    let res = (|| -> Result<Value, String> {
        crate::secure_dir(BACKUP_DIR)?;
        let src = latest_backup().ok_or("no backup in /var/lib/centurion")?;
        let data = crate::read_root_bytes(src.to_str().ok_or("Invalid backup path")?, AOD_SIZE as u64)
            .ok_or("Unreadable or untrusted AOD backup")?;
        let cur = aod_load()?;
        if data.len() != AOD_SIZE || data[..4] != cur[..4] {
            return Err("the backup does not match this variable's layout/attributes; refusing".into());
        }
        // A backup taken under another BIOS version may use another layout.
        let meta = crate::read_root_file(src.with_extension("json").to_str().ok_or("Invalid metadata path")?,4096)
            .and_then(|t| serde_json::from_str::<Value>(&t).ok());
        let m = meta.as_ref().ok_or("Missing AOD metadata")?;
        let product=dmi("product_version");
        if !dmi("product_name").starts_with("83RU") || product.is_empty() || m["product"]!=product.as_str() || dmi("bios_version").is_empty() {
            return Err("AOD backup product or BIOS identity unavailable or mismatched".into());
        }
        if m.get("sha256").is_some() || m.get("model").is_some() {
            let model=dmi("product_name");
            if model.is_empty() || m["model"]!=model.as_str() ||
                m["sha256"]!=json!(crate::bootlogo::sha256(&data).to_vec()) {
                return Err("AOD backup model or checksum mismatch".into());
            }
        } else {
            // Legacy backups lack the stronger provenance record.
            aod_supported()?;
        }
        let bios = meta.as_ref().and_then(|m| m["bios_version"].as_str())
            .ok_or("the backup has no BIOS version record; refusing")?;
        if bios != dmi("bios_version") {
            return Err(format!("the backup was taken under BIOS {bios}, this is {} — refusing", dmi("bios_version")));
        }
        if data == cur {
            return Ok(json!({"ok": true, "changed": false, "restored": src.display().to_string()}));
        }
        // Kept out of the restore chain (.prerestore): a second Restore steps
        // further back instead of undoing the first one.
        let backup = save_backup(&cur, ".prerestore")?;
        // Back at the image the firmware booted with: nothing is waiting for a reboot any more.
        let back_at_boot = boot_image().is_some_and(|img| img == data);
        if let Err(r) = aod_write(&data, &cur, &backup) { return Ok(r); }
        // Dropped before the rename below takes the file it points to away.
        if back_at_boot { let _ = fs::remove_file(PENDING); }
        // The restored image is now current: retire it so a second restore
        // steps back further instead of re-applying the same file.
        let _ = fs::rename(&src, src.with_extension("bin.restored"));
        Ok(json!({"ok": true, "changed": true, "restored": src.display().to_string(), "backup": backup}))
    })();
    res.unwrap_or_else(|e| json!({"ok": false, "error": e}))
}

// Review ada3751 (items 47, 48): DDR4 geometry/timings and XMP/EXPO extension profiles against the
// JEDEC DDR4 SPD layout and the ZenSMU aca7428 decoder offsets (ops/memory/spd.rs).
#[cfg(test)]
mod review_ada3751 {
    use super::*;

    fn ddr4_base() -> [u8; 512] {
        let mut b = [0u8; 512];
        b[2] = 12; b[3] = 3; b[18] = 5; // SODIMM, tCK 625 ps (DDR4-3200)
        b[4] = 5; b[12] = 1; b[13] = 3; // 8 Gbit, x8, 1 rank, 64-bit bus
        b
    }
    fn with_crc(mut b: [u8; 512]) -> [u8; 512] {
        let crc = spd_crc(&b[..126]).to_le_bytes();
        b[126..128].copy_from_slice(&crc);
        b
    }

    #[test]
    fn ddr4_organizations() {
        // (byte 4, byte 6, byte 12, byte 13) -> capacity MiB
        let cases: &[(u8, u8, u8, u8, Option<u32>)] = &[
            (5, 0, 0x01, 3, Some(8192)),          // 8 Gb x8, 1 rank
            (5, 0, 0x09, 3, Some(16384)),         // 8 Gb x8, 2 ranks
            (6, 0, 0x08, 3, Some(65536)),         // 16 Gb x4, 2 ranks
            (5, 0, 0x02, 3, Some(4096)),          // 8 Gb x16, 1 rank
            (8, 0, 0x01, 3, Some(12288)),         // 12 Gb x8
            (5, 0, 0x49, 3, None),                // asymmetric package: no single size
            (5, 0x80, 0x01, 3, None),             // non-monolithic (3DS): die count unknown here
            (0x0f, 0, 0x01, 3, None),             // reserved density
            (5, 0, 0x03, 0, None),                // x32 device on an 8-bit bus
            (5, 0, 0x05, 3, None),                // reserved device width
        ];
        for &(d, pkg, org, bus, want) in cases {
            let mut b = ddr4_base();
            b[4] = d; b[6] = pkg; b[12] = org; b[13] = bus;
            let v = decode(&with_crc(b)).unwrap();
            assert_eq!(v["capacity_mib"], json!(want), "byte4={d:#x} byte6={pkg:#x} byte12={org:#x}");
            assert_eq!(v["crc_valid"], true);
        }
    }

    #[test]
    fn ddr4_cas_and_fine_timings() {
        let mut b = ddr4_base();
        // CL 22 and 24 in the low range, then the same bits in the high range (bit 31).
        b[20] = 0; b[21] = 0; b[22] = 0b0010_1000; b[23] = 0;
        assert_eq!(decode(&with_crc(b)).unwrap()["cas_supported"], json!([26, 28]));
        b[23] = 0x80;
        assert_eq!(decode(&with_crc(b)).unwrap()["cas_supported"], json!([42, 44]));
        b[23] = 0;
        b[34] = 0x40; b[35] = 0x0b;            // tRFC4 = 0x0b40 * 0.125 = 360 ns
        b[36] = 0x01; b[37] = 0x40;            // tFAW = 320 MTB = 40 ns
        b[38] = 27; b[119] = 0;                // tRRD_S 3.375 ns
        b[39] = 40; b[118] = (-6i8) as u8;     // tRRD_L 4.994 ns (fine correction)
        b[40] = 40; b[117] = (-2i8) as u8;     // tCCD_L 4.998 ns
        b[41] = 0; b[42] = 120;                // tWR 15 ns
        b[43] = 0x10; b[44] = 20; b[45] = 60;  // tWTR_S 2.5 ns, tWTR_L (256+60)*125 = 39.5 ns
        let v = decode(&with_crc(b)).unwrap();
        assert_eq!(v["tRFC4_ns"], json!(360.0));
        assert_eq!(v["tFAW"]["ns"], json!(40.0));
        assert_eq!(v["tRRDS"]["ns"], json!(3.375));
        assert_eq!(v["tRRDL"]["ns"], json!(4.994));
        assert_eq!(v["tCCDL"]["ns"], json!(4.998));
        assert_eq!(v["tCCDL"]["clk"], json!(cycles(4998, 625)));
        assert_eq!(v["tWR"]["ns"], json!(15.0));
        assert_eq!(v["tWTRS"]["ns"], json!(2.5));
        assert_eq!(v["tWTRL"]["ns"], json!(39.5));
        // A zero field stays null instead of becoming 0 cycles.
        b[41] = 0; b[42] = 0;
        assert!(decode(&with_crc(b)).unwrap()["tWR"].is_null());
    }

    #[test]
    fn ddr4_short_buffers_and_crc() {
        let b = with_crc(ddr4_base());
        for n in [0usize, 3, 127, 351] {
            assert!(decode(&b[..n]).is_err(), "{n} bytes");
        }
        // 352 bytes: base block only, no extension, no panic.
        let v = decode(&b[..352]).unwrap();
        assert_eq!(v["profiles"], json!([]));
        let mut bad = b; bad[126] ^= 0xff;
        assert_eq!(decode(&bad).unwrap()["crc_valid"], false);
    }

    fn xmp2_dump(enable: u8) -> [u8; 512] {
        let mut b = ddr4_base();
        b[384] = 0x0c; b[385] = 0x4a; b[386] = enable; b[387] = 0x20;
        let p = &mut b[393..440];
        p[0] = 0x85;               // 1.05 V programmed (not a measurement)
        p[3] = 5;                  // tCK 625 ps
        p[8] = 110; p[9] = 110; p[10] = 110; // 13.75 ns
        p[11] = 0x21; p[12] = 0x00; p[13] = 0x40; // tRAS 32 ns, tRC 72 ns
        p[14..16].copy_from_slice(&2800u16.to_le_bytes()); // tRFC1 350 ns in MTB
        p[16..18].copy_from_slice(&2080u16.to_le_bytes());
        p[18..20].copy_from_slice(&1280u16.to_le_bytes());
        b
    }

    #[test]
    fn xmp2_profile_matches_zensmu_layout() {
        let v = decode(&with_crc(xmp2_dump(1))).unwrap();
        let p = &v["profiles"][0];
        assert_eq!(p["kind"], "XMP 2");
        assert_eq!(p["speed_mts"], 3200);
        assert_eq!(p["cl"], cycles(13750, 625));
        assert_eq!(p["ras"], cycles(32000, 625));
        assert_eq!(p["rc"], cycles(72000, 625));
        assert_eq!(p["rfc1"], cycles(350_000, 625));
        assert_eq!(p["rfc2"], cycles(260_000, 625));
        assert_eq!(p["rfc4"], cycles(160_000, 625));
        assert!(p["wr"].is_null(), "XMP 2.0 has no tWR field");
        assert_eq!(p["vdd_mv"], 1050);
        assert!(p.get("voltage_codes").is_none());
        // Profile flags: profile 1 disabled, profile 2 enabled but empty -> no profiles.
        assert_eq!(decode(&with_crc(xmp2_dump(2))).unwrap()["profiles"], json!([]));
        // A block cut at the end of the buffer is not decoded.
        let b = with_crc(xmp2_dump(1));
        assert_eq!(decode(&b[..400]).unwrap()["profiles"], json!([]));
    }

    fn ddr5_dump() -> Vec<u8> {
        let mut b = vec![0u8; 1024];
        b[2] = 18; b[20..22].copy_from_slice(&416u16.to_le_bytes());
        b
    }
    fn ddr5_profile(p: &mut [u8], start: usize) {
        p[0] = 0x26; p[1] = 0x26; p[2] = 0x3c; // raw voltage codes
        p[4..6].copy_from_slice(&333u16.to_le_bytes()); // DDR5-6000
        for (k, ps) in [(0, 10000u16), (2, 12000), (4, 12000), (6, 32000), (8, 44000), (10, 30000)] {
            p[start + k..start + k + 2].copy_from_slice(&ps.to_le_bytes());
        }
        for (k, ns) in [(12, 295u16), (14, 160), (16, 130)] {
            p[start + k..start + k + 2].copy_from_slice(&ns.to_le_bytes());
        }
    }

    #[test]
    fn xmp3_and_expo_profiles_match_zensmu_layout() {
        let mut b = ddr5_dump();
        b[640] = 0x0c; b[641] = 0x4a; b[642] = 0x30; b[643] = 0b001;
        ddr5_profile(&mut b[704..768], 16);
        let v = decode(&b).unwrap();
        let p = &v["profiles"][0];
        assert_eq!((p["kind"].as_str(), p["speed_mts"].as_u64()), (Some("XMP 3"), Some(6006)));
        assert_eq!(p["cl"], cycles(10000, 333));
        assert_eq!(p["ras"], cycles(32000, 333));
        assert_eq!(p["rc"], cycles(44000, 333));
        assert_eq!(p["wr"], cycles(30000, 333));
        assert_eq!(p["rfc1"], cycles(295_000, 333));
        assert_eq!(p["rfcsb"], cycles(130_000, 333));
        assert_eq!(p["voltage_codes"], json!([0x26, 0x26, 0x3c]));
        assert!(p.get("vdd_mv").is_none(), "raw DDR5 codes are never shown as a measured voltage");

        let mut e = ddr5_dump();
        e[832..836].copy_from_slice(b"EXPO"); e[838] = 1;
        ddr5_profile(&mut e[896..960], 8);
        let v = decode(&e).unwrap();
        assert_eq!(v["profiles"].as_array().unwrap().len(), 1);
        let p = &v["profiles"][0];
        assert_eq!(p["kind"], "EXPO");
        assert_eq!(p["rc"], cycles(44000, 333));
        assert_eq!(p["rfc1"], cycles(295_000, 333));
        // XMP profile 3 and EXPO share bytes 832..: the XMP 3 slot is skipped.
        e[640] = 0x0c; e[641] = 0x4a; e[643] = 0b100;
        let kinds: Vec<_> = decode(&e).unwrap()["profiles"].as_array().unwrap().iter()
            .map(|p| p["kind"].as_str().unwrap().to_owned()).collect();
        assert_eq!(kinds, ["EXPO"]);
        // Boundary: profile 2 of an EXPO block at 832 ends exactly at 1024 bytes.
        e[839] = 1; ddr5_profile(&mut e[960..1024], 8);
        assert_eq!(decode(&e).unwrap()["profiles"].as_array().unwrap().len(), 2);
        assert_eq!(decode(&e[..1000]).unwrap()["profiles"].as_array().unwrap().len(), 1);
    }

    #[test]
    fn expo_signature_in_both_slots_is_listed_once() {
        // ZenSMU stops at the first EXPO block it finds. A dump with the signature at 640 and 832
        // must not list the same profile twice.
        let mut e = ddr5_dump();
        for base in [640usize, 832] {
            e[base..base + 4].copy_from_slice(b"EXPO"); e[base + 6] = 1;
            ddr5_profile(&mut e[base + 64..base + 128], 8);
        }
        assert_eq!(decode(&e).unwrap()["profiles"].as_array().unwrap().len(), 1);
    }
}
