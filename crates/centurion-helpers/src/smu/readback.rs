//! Active CPU CO readback, using the RSMU opcodes and argument formats documented by
//! ZenSMU (brauliobo/zensmu, `hw/profiles` and `ops/co`). No offset setters are sent here.

use super::{enc_coper, host_spec, lock_bounded, open_lock_file, rsp_text, DriverLink, DriverMailbox, DriverMb, Family, Spec, RSP_OK};
use crate::tune::{ccx_groups, online_cpus, present_cpus, CPU_DIR};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::fs;

const SLOTS: usize = 8;

struct ReadSpec {
    opcode: u32,
    rsp: u32,
    apu: bool,
    max_margin: i16,
}

impl ReadSpec {
    fn for_family(family: Family) -> Option<Self> {
        use Family::*;
        let (opcode, rsp, apu, max_margin) = match family {
            Cezanne => (0xC3, 0x03B1_0A80, true, 30),
            Rembrandt => (0x2F, 0x03B1_0A80, true, 30),
            Phoenix | HawkPoint => (0xE1, 0x03B1_0A80, true, 50),
            DragonRange | FireRange => (0xD5, 0x03B1_0570, false, 50),
            // ZenSMU leaves CO readback disabled on these families: 0xAF returns
            // unrelated data even when the driver reports success.
            KrackanPoint | StrixPoint | StrixHalo => return None,
        };
        Some(Self { opcode, rsp, apu, max_margin })
    }

    fn selector(&self, ccd: usize, slot: usize) -> u32 {
        if self.apu { slot as u32 } else { enc_coper(ccd as i64, 0, slot as i64, 0) }
    }

    fn offset(&self, selector: u32, output: u32) -> Result<i16, String> {
        if !self.apu && selector != 0 && selector == output {
            return Err(format!("the SMU echoed the core selector {selector:#010x}"));
        }
        let margin = output as i16;
        if !(-self.max_margin..=self.max_margin).contains(&margin) {
            return Err(format!("the SMU returned an invalid Curve Optimizer offset ({margin})"));
        }
        Ok(margin)
    }
}

pub fn read_curve_supported(spec: &Spec) -> bool { ReadSpec::for_family(spec.family).is_some() }

#[derive(Clone, Debug, Deserialize, PartialEq, Eq, Serialize)]
pub struct CoreOffset { pub ccd: usize, pub slot: usize, pub coper: i16 }

#[derive(Clone, Debug, Deserialize, PartialEq, Eq, Serialize)]
pub struct CurveOffsets {
    pub coall: Option<i16>,
    pub cores: Vec<CoreOffset>,
}

/// The UI addresses physical SMU slots directly. Linux topology supplies only
/// the number of expected answers in each CCD, never the slot indices.
fn scan_slots(spec: &ReadSpec, counts: &[usize], mut query: impl FnMut(u32) -> Result<(u32, u32), String>)
    -> Result<CurveOffsets, String>
{
    let mut cores = Vec::new();
    for (ccd, &count) in counts.iter().enumerate() {
        let start = cores.len();
        for slot in 0..SLOTS {
            let selector = spec.selector(ccd, slot);
            let (status, output) = query(selector)?;
            match status {
                RSP_OK => cores.push(CoreOffset { ccd, slot, coper: spec.offset(selector, output)? }),
                0xFF => continue, // generic failure on a fused-off slot
                other => return Err(format!("CO readback rejected by the SMU: {} ({other:#04x})", rsp_text(other))),
            }
        }
        let found = cores.len() - start;
        if found != count {
            return Err(format!("CCD{ccd}: the SMU answered for {found} slots, but Linux reports {count} physical cores"));
        }
    }
    let coall = cores.first().map(|core| core.coper)
        .filter(|&offset| cores.iter().all(|core| core.coper == offset));
    Ok(CurveOffsets { coall, cores })
}

pub fn read_curve() -> Result<CurveOffsets, String> {
    let cpu = host_spec()?;
    let spec = ReadSpec::for_family(cpu.family)
        .ok_or_else(|| format!("{} has no verified live CO query", cpu.name))?;
    let online = online_cpus();
    let present = present_cpus();
    let smt_off = fs::read_to_string(format!("{CPU_DIR}/smt/control")).ok()
        .is_some_and(|value| matches!(value.trim(), "off" | "forceoff"));
    let groups = ccx_groups();
    let covered: BTreeSet<_> = groups.iter().flat_map(|group| group.cpus.iter().copied()).collect();
    if groups.is_empty() || groups.len() > cpu.max_ccd as usize || covered.into_iter().ne(online.iter().copied()) {
        return Err("Unable to verify the CPU's CCD topology for live CO readback".into());
    }
    let mut counts = Vec::new();
    for group in groups {
        let mut ids = BTreeSet::new();
        for cpu in group.cpus {
            let id = fs::read_to_string(format!("{CPU_DIR}/cpu{cpu}/topology/core_id")).ok()
                .and_then(|value| value.trim().parse::<u32>().ok())
                .ok_or_else(|| format!("CPU {cpu}: physical core ID is unavailable"))?;
            ids.insert(id);
        }
        if !(1..=SLOTS).contains(&ids.len()) {
            return Err(format!("CCD{} has an unsupported physical core count ({})", group.index, ids.len()));
        }
        counts.push(ids.len());
    }
    // These CPUs have up to two threads per core. With SMT disabled, the
    // present and online counts can still prove that every core is represented.
    let all_cores_online = online == present || (smt_off && present.len() == online.len() * 2
        && counts.iter().sum::<usize>() == online.len());
    if !all_cores_online {
        return Err("Live CO readback requires a complete physical core topology (unpark any offline CCDs)".into());
    }

    let mailbox = DriverMb::open(cpu, DriverMailbox::Rsmu)?;
    // Legacy ZenSMU uses shared sysfs arguments. Hold its lock until the
    // whole snapshot is complete so a cooperating client cannot split it.
    let path = "/run/lock/zensmu.lock";
    let legacy_lock = matches!(mailbox.link, DriverLink::Sysfs { .. }).then(|| open_lock_file(path))
        .transpose().map_err(|e| format!("{path}: {e}"))?;
    let _peer_guard = legacy_lock.as_ref().map(lock_bounded).transpose()?;
    mailbox.selftest()?;
    let offsets = scan_slots(&spec, &counts, |slot| {
        mailbox.transact(spec.opcode, slot, true, Some(spec.rsp)).map_err(|err| err.message().to_owned())
    })?;
    if online_cpus() != online {
        return Err("CPU topology changed during live CO readback".into());
    }
    Ok(offsets)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn harvested_slots_keep_their_physical_addresses_and_mixed_offsets() {
        let spec = ReadSpec::for_family(Family::FireRange).unwrap();
        let offsets = scan_slots(&spec, &[2, 2], |selector| Ok(match selector {
            0x0010_0000 | 0x1060_0000 => (RSP_OK, 0xFFEC),
            0x0030_0000 | 0x1070_0000 => (RSP_OK, 5),
            _ => (0xFF, 0),
        })).unwrap();
        assert_eq!(offsets.coall, None);
        let cores: Vec<_> = offsets.cores.iter().map(|c| (c.ccd, c.slot, c.coper)).collect();
        assert_eq!(cores, [(0, 1, -20), (0, 3, 5), (1, 6, -20), (1, 7, 5)]);
    }

    #[test]
    fn reports_common_value_only_for_a_complete_curve() {
        let spec = ReadSpec::for_family(Family::Cezanne).unwrap();
        let query = |selector| Ok(if selector < 6 { (RSP_OK, 0xFFFF_FFF6) } else { (0xFF, 0) });
        assert_eq!(scan_slots(&spec, &[6], query).unwrap().coall, Some(-10));
        assert!(scan_slots(&spec, &[8], query).is_err());
        assert!(scan_slots(&spec, &[4], query).is_err());
        assert!(scan_slots(&spec, &[8], |_| Ok((0xFE, 0))).is_err());
        assert!(scan_slots(&spec, &[8], |_| Ok((RSP_OK, 600))).is_err());
    }

    #[test]
    fn rejects_echoed_desktop_selectors_and_unsupported_zen5_apus() {
        let spec = ReadSpec::for_family(Family::DragonRange).unwrap();
        assert!(scan_slots(&spec, &[8], |selector| Ok((RSP_OK, selector))).is_err());
        for cpu in [Family::StrixPoint, Family::StrixHalo, Family::KrackanPoint] {
            assert!(ReadSpec::for_family(cpu).is_none());
        }
    }
}
