use super::{smu, CoreUpdate, CurveOffsets, Smu, Spec};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::{thread, time::Duration};

const SETTLE: Duration = Duration::from_millis(150);
const WRITE_PACE: Duration = Duration::from_millis(3);

pub(super) enum CurveWrite {
    All(i64),
    PerCore { entries: Vec<CoreUpdate>, reset_first: bool },
}

/// The complete live curve is retained for verification. An in-place patch
/// restores only its named slots, while an all-core write can affect every slot.
#[derive(Clone, Deserialize, Serialize)]
pub(super) struct Baseline {
    before: CurveOffsets,
    restore: Vec<CoreUpdate>,
    all: Option<i64>,
    /// The curve the write aimed for. With it, a rollback leaves alone any
    /// slot that another writer moved outside the before..target interval.
    #[serde(default)]
    target: Option<CurveOffsets>,
}

pub(super) enum Verification {
    Verified,
    Mismatch(String),
    Unavailable(String),
}

impl Verification {
    pub(super) fn detail(&self) -> Option<&str> {
        match self {
            Self::Verified => None,
            Self::Mismatch(error) | Self::Unavailable(error) => Some(error),
        }
    }

    fn status(&self) -> &'static str {
        match self {
            Self::Verified => "verified",
            Self::Mismatch(_) => "mismatch",
            Self::Unavailable(_) => "unavailable",
        }
    }

    pub(super) fn report(&self, out: &mut Value) {
        out["verification"] = json!(self.status());
        if let Some(error) = self.detail() {
            out["verification_detail"] = json!(error);
        }
    }
}

impl CurveWrite {
    pub(super) fn below(&self, threshold: i64) -> bool {
        match self {
            Self::All(offset) => *offset < threshold,
            Self::PerCore { entries, .. } => entries.iter().any(|entry| entry.3 < threshold),
        }
    }

    pub(super) fn is_per_core(&self) -> bool {
        matches!(self, Self::PerCore { .. })
    }

    pub(super) fn preview(&self) -> Value {
        match self {
            Self::All(offset) => json!({"all_core": offset}),
            Self::PerCore { entries, reset_first } => json!({
                "reset_first": reset_first,
                "entries": entries.iter().map(|&(ccd, ccx, core, coper)|
                    json!({"ccd": ccd, "ccx": ccx, "core": core, "coper": coper})).collect::<Vec<_>>(),
            }),
        }
    }

    pub(super) fn capture(&self, spec: &Spec, before: &CurveOffsets) -> Result<Baseline, String> {
        if let Self::PerCore { entries, .. } = self {
            for &(ccd, _, slot, _) in entries {
                if !before.cores.iter().any(|core| (core.ccd as i64, core.slot as i64) == (ccd, slot)) {
                    return Err(format!("No offsets written: CCD{ccd}/S{slot} is not a verified physical SMU slot"));
                }
            }
        }

        let patch = match self {
            Self::PerCore { entries, reset_first: false } => Some(entries),
            _ => None,
        };
        let all = before.coall.map(i64::from).filter(|_| patch.is_none());
        let mut restore = Vec::new();
        if let Some(value) = all {
            spec.check_coall(value).map_err(unrestorable)?;
        } else {
            for core in &before.cores {
                let (ccd, slot, value) = (core.ccd as i64, core.slot as i64, i64::from(core.coper));
                if patch.is_some_and(|entries| !entries.iter().any(|entry| (entry.0, entry.2) == (ccd, slot))) {
                    continue;
                }
                spec.check_coper(ccd, 0, slot, value).map_err(unrestorable)?;
                restore.push((ccd, 0, slot, value));
            }
        }
        Ok(Baseline { before: before.clone(), restore, all, target: None })
    }

    /// The same baseline, aware of this write's target curve.
    pub(super) fn capture_with_target(&self, spec: &Spec, before: &CurveOffsets) -> Result<Baseline, String> {
        let mut baseline = self.capture(spec, before)?;
        baseline.target = Some(CurveOffsets { coall: None, cores: before.cores.iter().map(|core| smu::CoreOffset {
            ccd: core.ccd, slot: core.slot,
            coper: i16::try_from(self.expected_offset(core)).unwrap_or(core.coper) }).collect() });
        Ok(baseline)
    }

    /// Per-core writes that take the live curve to the target. Every physical slot moves
    /// straight from its current offset to its target: the batch never passes through
    /// stock (an all-core 0 followed by one slot at a time), and a slot that already holds
    /// its target gets no SMU message. None without a live baseline.
    fn core_writes(&self, before: Option<&CurveOffsets>) -> Option<Vec<CoreUpdate>> {
        if !self.is_per_core() { return None; }
        let before = before.filter(|before| !before.cores.is_empty())?;
        Some(before.cores.iter()
            .map(|core| (core.ccd as i64, 0, core.slot as i64, core.coper, self.expected_offset(core)))
            .filter(|&(_, _, _, current, target)| i64::from(current) != target)
            .map(|(ccd, ccx, slot, _, target)| (ccd, ccx, slot, target))
            .collect())
    }

    pub(super) fn send(&self, smu: &mut Smu, before: Option<&CurveOffsets>) -> (Value, Option<String>) {
        match self {
            Self::All(value) => (
                json!({"applied": {"coall": value}}),
                smu.set_coall(*value).err().map(|e| e.message().to_owned()),
            ),
            Self::PerCore { entries, reset_first } => {
                let planned = self.core_writes(before);
                let reset_first = *reset_first && planned.is_none();
                let entries = planned.as_ref().unwrap_or(entries);
                if reset_first {
                    if let Err(error) = smu.set_coall(0) {
                        return (json!({}), Some(format!("Reset before batch failed: {}", error.message())));
                    }
                    thread::sleep(SETTLE);
                }
                let mut results = Vec::with_capacity(entries.len());
                let mut error = None;
                for &(ccd, ccx, core, coper) in entries {
                    if error.is_some() {
                        results.push(json!({"ok": false, "skipped": true, "message": "Skipped after write failure",
                            "ccd": ccd, "ccx": ccx, "core": core, "coper": coper}));
                        continue;
                    }
                    let result = smu.set_coper(ccd, ccx, core, coper);
                    if let Err(e) = &result {
                        error = Some(format!("CCD{ccd}/S{core}: {}", e.message()));
                    }
                    results.push(command_result((ccd, ccx, core, coper), result));
                    thread::sleep(WRITE_PACE);
                }
                let mut out = json!({"results": results});
                if planned.is_some() { out["direct"] = json!(true); }
                (out, error)
            }
        }
    }

    /// A captured baseline already proves that every requested slot exists.
    pub(super) fn matching_offsets<'a>(&self, baseline: &'a Baseline) -> Option<&'a CurveOffsets> {
        let before = &baseline.before;
        (!before.cores.is_empty() && before.cores.iter().all(|core| i64::from(core.coper) == self.expected_offset(core)))
            .then_some(before)
    }

    pub(super) fn expected_offset(&self, core: &smu::CoreOffset) -> i64 {
        match self {
            Self::All(value) => *value,
            Self::PerCore { entries, reset_first } => entries.iter()
                .find(|entry| (entry.0, entry.2) == (core.ccd as i64, core.slot as i64))
                .map_or_else(|| if *reset_first { 0 } else { i64::from(core.coper) }, |entry| entry.3),
        }
    }

    /// Sampled values before any rollback; never describe them as the final state.
    pub(super) fn verification_rows(&self, before: Option<&CurveOffsets>, after: &Result<CurveOffsets, String>) -> Vec<Value> {
        let Ok(after) = after else { return Vec::new(); };
        let reference = before.unwrap_or(after);
        if reference.cores.len() != after.cores.len() ||
            !reference.cores.iter().zip(&after.cores).all(|(a,b)| (a.ccd,a.slot)==(b.ccd,b.slot)) {
            return Vec::new();
        }
        reference.cores.iter().zip(&after.cores).map(|(old, live)| json!({
            "ccd":live.ccd, "slot":live.slot,
            "requested":self.expected_offset(old), "observed":live.coper,
        })).collect()
    }

    pub(super) fn verify(&self, before: Option<&CurveOffsets>, after: &Result<CurveOffsets, String>) -> Verification {
        compare(before, after, |core| self.expected_offset(core))
    }
}

fn unrestorable(error: String) -> String {
    format!("No offsets written: the live curve cannot be restored within this helper's hardware limits: {error}")
}

fn command_result((ccd, ccx, core, coper): CoreUpdate, result: Result<(), smu::SmuError>) -> Value {
    json!({"ok": result.is_ok(), "message": result.as_ref().err().map_or("SMU acknowledged", |e| e.message()),
        "ccd": ccd, "ccx": ccx, "core": core, "coper": coper})
}

pub(super) fn read_settled() -> Result<CurveOffsets, String> {
    thread::sleep(SETTLE);
    smu::read_curve()
}

/// A slot outside the interval between its value before the write and the
/// write's target was changed by someone else: do not overwrite it.
fn foreign_change(before: &CurveOffsets, target: &CurveOffsets, live: &Result<CurveOffsets, String>) -> Option<String> {
    let live = live.as_ref().ok()?;
    let slots = |curve: &CurveOffsets| curve.cores.iter().map(|core| (core.ccd, core.slot)).collect::<Vec<_>>();
    if slots(live) != slots(before) || slots(target) != slots(before) {
        return Some("Physical SMU slots changed; the curve was not overwritten".into());
    }
    live.cores.iter().zip(&before.cores).zip(&target.cores).find(|((now, old), want)| {
        !(old.coper.min(want.coper)..=old.coper.max(want.coper)).contains(&now.coper)
    }).map(|((now, old), want)| format!("CCD{}/S{} is {} (before {}, trial {}): changed by another writer, not overwritten",
        now.ccd, now.slot, now.coper, old.coper, want.coper))
}

fn compare(
    before: Option<&CurveOffsets>,
    after: &Result<CurveOffsets, String>,
    expected: impl Fn(&smu::CoreOffset) -> i64,
) -> Verification {
    let after = match after {
        Ok(after) => after,
        Err(error) => return Verification::Unavailable(error.clone()),
    };
    let reference = before.unwrap_or(after);
    let slots = |curve: &CurveOffsets| curve.cores.iter().map(|core| (core.ccd, core.slot)).collect::<Vec<_>>();
    if slots(reference) != slots(after) {
        return Verification::Unavailable("Physical SMU slots changed during the operation".into());
    }
    for (before, after) in reference.cores.iter().zip(&after.cores) {
        let target = expected(before);
        if i64::from(after.coper) != target {
            return Verification::Mismatch(format!("CCD{}/S{}: expected CO {target}, read {}", after.ccd, after.slot, after.coper));
        }
    }
    Verification::Verified
}

enum OffsetWrite {
    All(i64),
    Core(CoreUpdate),
}

impl Baseline {
    pub(super) fn restore(&self, smu: &mut Smu, out: &mut Value) {
        self.restore_with(
            |command| match command {
                OffsetWrite::All(value) => smu.set_coall(value),
                OffsetWrite::Core((ccd, ccx, core, value)) => {
                    let result = smu.set_coper(ccd, ccx, core, value);
                    thread::sleep(WRITE_PACE);
                    result
                }
            },
            read_settled,
            out,
        );
    }

    fn restore_with(
        &self,
        mut write: impl FnMut(OffsetWrite) -> Result<(), smu::SmuError>,
        mut read: impl FnMut() -> Result<CurveOffsets, String>,
        out: &mut Value,
    ) {
        if let Some(conflict) = self.target.as_ref().and_then(|target| foreign_change(&self.before, target, &read())) {
            out["rollback"] = json!([]);
            out["rollback_verification"] = json!("conflict");
            out["rollback_result"] = json!("rollback_skipped");
            out["state"] = json!("unknown");
            out["rollback_detail"] = json!(conflict);
            return;
        }
        let mut commands = Vec::new();
        if let Some(value) = self.all {
            let result = write(OffsetWrite::All(value));
            commands.push(json!({"ok": result.is_ok(), "coall": value,
                "message": result.as_ref().err().map_or("SMU acknowledged", |e| e.message())}));
        }
        // An error on one core does not prevent the other cores being restored.
        for &target in &self.restore {
            commands.push(command_result(target, write(OffsetWrite::Core(target))));
        }
        let verification = compare(Some(&self.before), &read(), |core| i64::from(core.coper));
        out["rollback"] = json!(commands);
        out["rollback_verification"] = json!(verification.status());
        out["rollback_result"] = json!(if verification.detail().is_none() { "rollback_verified" } else { "rollback_failed" });
        out["state"] = json!("unknown");
        if let Some(error) = verification.detail() {
            out["rollback_detail"] = json!(error);
        } else {
            out["state"] = json!("original");
            out["restored_offsets"] = json!(self.before);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use smu::{CoreOffset, Family};

    fn snapshot(values: &[i16]) -> CurveOffsets {
        let cores = [1, 3, 6].into_iter().zip(values).map(|(slot, &coper)| CoreOffset { ccd: 0, slot, coper }).collect();
        CurveOffsets { coall: values.first().copied().filter(|value| values.iter().all(|v| v == value)), cores }
    }

    #[test]
    fn verification_rows_use_physical_slots_and_preserve_unrequested_cores() {
        let old = snapshot(&[-16, -12, -7]);
        let after = Ok(snapshot(&[-16, -25, -7]));
        let write = CurveWrite::PerCore { entries: vec![(0, 0, 3, -30)], reset_first: false };
        let rows = write.verification_rows(Some(&old), &after);
        assert_eq!(rows[1], json!({"ccd":0,"slot":3,"requested":-30,"observed":-25}));
        assert_eq!(rows[0]["requested"], -16);
        assert_eq!(rows[2]["observed"], -7);
    }

    #[test]
    fn verification_rows_do_not_pair_changed_topology_or_unreadable_values() {
        let old = snapshot(&[-16, -12, -7]);
        let write = CurveWrite::All(-20);
        assert!(write.verification_rows(Some(&old), &Err("offline".into())).is_empty());
        assert!(write.verification_rows(Some(&old), &Ok(snapshot(&[-20]))).is_empty());
        let rows = write.verification_rows(None, &Ok(snapshot(&[-19, -20, -20])));
        assert_eq!(rows[0]["requested"], -20);
        assert_eq!(rows[0]["observed"], -19);
    }

    #[test]
    fn harvested_slots_and_unnamed_cores_use_the_live_baseline() {
        let before = snapshot(&[-16, -12, -7]);
        let spec = smu::spec_for(Family::FireRange);
        let entries = vec![(0, 0, 3, -30)];
        let batch = CurveWrite::PerCore { entries: entries.clone(), reset_first: true };
        let baseline = batch.capture(spec, &before).unwrap();
        assert_eq!(baseline.restore, [(0, 0, 1, -16), (0, 0, 3, -12), (0, 0, 6, -7)]);
        assert!(matches!(batch.verify(Some(&before), &Ok(snapshot(&[0, -30, 0]))), Verification::Verified));
        assert!(matches!(batch.verify(Some(&before), &Ok(snapshot(&[0, -30, -7]))), Verification::Mismatch(_)));
        let patch = CurveWrite::PerCore { entries, reset_first: false };
        assert_eq!(patch.capture(spec, &before).unwrap().restore, [(0, 0, 3, -12)]);
        assert!(matches!(patch.verify(Some(&before), &Ok(snapshot(&[-16, -30, -7]))), Verification::Verified));
        assert!(matches!(patch.verify(Some(&before), &Ok(snapshot(&[0, -30, -7]))), Verification::Mismatch(_)));
    }

    #[test]
    fn per_core_batches_write_only_changed_slots_without_a_stock_pass() {
        let before = snapshot(&[-16, -12, -7]);
        let reset = CurveWrite::PerCore { entries: vec![(0, 0, 3, -30)], reset_first: true };
        // Unnamed slots go straight to 0; no all-core reset precedes them.
        assert_eq!(reset.core_writes(Some(&before)), Some(vec![(0, 0, 1, 0), (0, 0, 3, -30), (0, 0, 6, 0)]));
        let patch = CurveWrite::PerCore { entries: vec![(0, 0, 3, -30), (0, 0, 6, -7)], reset_first: false };
        assert_eq!(patch.core_writes(Some(&before)), Some(vec![(0, 0, 3, -30)]));
        let same = CurveWrite::PerCore { entries: vec![(0, 0, 1, -16), (0, 0, 3, -12), (0, 0, 6, -7)], reset_first: true };
        assert_eq!(same.core_writes(Some(&before)), Some(vec![]));
        // Without a live curve the batch keeps the reset + full write.
        assert_eq!(reset.core_writes(None), None);
        assert_eq!(reset.core_writes(Some(&snapshot(&[]))), None);
        assert_eq!(CurveWrite::All(-20).core_writes(Some(&before)), None);
    }

    #[test]
    fn repeated_all_core_scene_uses_current_offsets() {
        let spec = smu::spec_for(Family::FireRange);
        let preset = CurveWrite::All(-20);
        let first = preset.capture(spec, &snapshot(&[0, 0, 0])).unwrap();
        assert!(preset.matching_offsets(&first).is_none());

        let active = snapshot(&[-20, -20, -20]);
        let repeated = preset.capture(spec, &active).unwrap();
        assert_eq!(preset.matching_offsets(&repeated), Some(&active));
        assert_eq!(CurveWrite::All(-20).matching_offsets(&repeated), Some(&active));
        assert!(CurveWrite::All(-25).matching_offsets(&repeated).is_none());

        let drifted = preset.capture(spec, &snapshot(&[-20, -19, -20])).unwrap();
        assert!(preset.matching_offsets(&drifted).is_none());
        let empty = preset.capture(spec, &snapshot(&[])).unwrap();
        assert!(preset.matching_offsets(&empty).is_none());
    }

    #[test]
    fn per_core_scene_checks_physical_slots_and_reset_semantics() {
        let spec = smu::spec_for(Family::FireRange);
        let entries = vec![(1, 0, 3, -18), (0, 0, 3, -28)];
        let preset = CurveWrite::PerCore { entries: entries.clone(), reset_first: true };
        let patch = CurveWrite::PerCore { entries, reset_first: false };
        let mut active = snapshot(&[0, -28, 0]);
        active.cores.push(CoreOffset { ccd: 1, slot: 3, coper: -18 });
        let repeated = preset.capture(spec, &active).unwrap();
        assert_eq!(preset.matching_offsets(&repeated), Some(&active));

        active.cores[2].coper = -5;
        let unnamed_drift = preset.capture(spec, &active).unwrap();
        assert!(preset.matching_offsets(&unnamed_drift).is_none());
        let unchanged_patch = patch.capture(spec, &active).unwrap();
        assert_eq!(patch.matching_offsets(&unchanged_patch), Some(&active));

        active.cores[3].coper = -28;
        let named_drift = patch.capture(spec, &active).unwrap();
        assert!(patch.matching_offsets(&named_drift).is_none());
        active.cores.pop();
        assert!(preset.capture(spec, &active).is_err());
    }

    #[test]
    fn unverifiable_slots_and_unrestorable_offsets_refuse_writes() {
        let spec = smu::spec_for(Family::DragonRange);
        let unsupported_slot = CurveWrite::PerCore { entries: vec![(0, 0, 2, -20)], reset_first: true };
        assert!(unsupported_slot.capture(spec, &snapshot(&[-10, -10])).is_err());
        assert!(CurveWrite::All(-20).capture(spec, &snapshot(&[22, -10])).is_err());
        let before = snapshot(&[-10, -10, -10]);
        let all = CurveWrite::All(-20);
        assert!(matches!(all.verify(Some(&before), &Ok(snapshot(&[-20, -20]))), Verification::Unavailable(_)));
        assert!(matches!(all.verify(None, &Ok(snapshot(&[-20, -20]))), Verification::Verified));
        assert!(matches!(all.verify(Some(&before), &Err("firmware rejected read".into())), Verification::Unavailable(_)));
    }

    #[test]
    fn rollback_keeps_writing_after_errors_and_requires_independent_readback() {
        let before = snapshot(&[-16, -12, -7]);
        let baseline = CurveWrite::All(-30).capture(smu::spec_for(Family::FireRange), &before).unwrap();
        let mut attempted = Vec::new();
        let mut out = json!({});
        baseline.restore_with(|command| {
            let OffsetWrite::Core(entry) = command else { panic!("mixed baseline must be restored per-core") };
            attempted.push(entry);
            if entry.2 == 3 { Err(smu::SmuError::Fatal("lost SMU reply".into())) } else { Ok(()) }
        }, || Ok(before.clone()), &mut out);
        assert_eq!(attempted, baseline.restore);
        assert_eq!(out["rollback"][1]["ok"], false);
        assert_eq!(out["rollback_verification"], "verified");
        assert_eq!(out["state"], "original");

        let mut out = json!({});
        baseline.restore_with(|_| Ok(()), || Ok(snapshot(&[-16, -30, -7])), &mut out);
        assert_eq!(out["rollback_verification"], "mismatch");
        assert_eq!(out["state"], "unknown");
        assert!(out.get("restored_offsets").is_none());
    }

    #[test]
    fn rollback_never_overwrites_foreign_change() {
        let before = snapshot(&[-10, -10, -10]);
        let spec = smu::spec_for(Family::FireRange);
        let baseline = CurveWrite::All(-30).capture_with_target(spec, &before).unwrap();
        // Clamped / partial values of our own write are restored.
        let mut writes = 0;
        let mut reads = vec![Ok(snapshot(&[-25, -30, -10])), Ok(before.clone())].into_iter();
        let mut out = json!({});
        baseline.restore_with(|_| { writes += 1; Ok(()) }, || reads.next().unwrap(), &mut out);
        assert!(writes > 0);
        assert_eq!(out["state"], "original");
        // Another tool moved a core outside before..target: nothing is written.
        let mut writes = 0;
        let mut out = json!({});
        baseline.restore_with(|_| { writes += 1; Ok(()) }, || Ok(snapshot(&[-30, 5, -30])), &mut out);
        assert_eq!(writes, 0);
        assert_eq!(out["rollback_verification"], "conflict");
        assert_eq!(out["state"], "unknown");
        // An unreadable live curve still gets the rollback (safest known state).
        let mut writes = 0;
        let mut reads = vec![Err("lost".to_string()), Ok(before.clone())].into_iter();
        let mut out = json!({});
        baseline.restore_with(|_| { writes += 1; Ok(()) }, || reads.next().unwrap(), &mut out);
        assert!(writes > 0);
        // Journals written before the target existed still parse.
        let old: Baseline = serde_json::from_value(json!({"before": before, "restore": [], "all": -10})).unwrap();
        assert!(old.target.is_none());
    }

    #[test]
    fn aggressive_confirmation_applies_to_every_requested_offset() {
        assert!(!CurveWrite::All(-35).below(-35));
        assert!(CurveWrite::All(-36).below(-35));
        let batch = CurveWrite::PerCore { entries: vec![(0, 0, 0, -20), (0, 0, 1, -36)], reset_first: false };
        assert!(batch.below(-35));
    }
}
