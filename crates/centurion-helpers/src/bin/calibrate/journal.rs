//! What a session writes to the machine: the originals on record, the writes in their order, and the way back.

use super::*;

pub(super) const JOURNAL: &str = "/run/centurion/calibrate.json";

pub(super) struct JournalEntry {
    pub(super) key: String,
    pub(super) path: PathBuf,
    pub(super) original: String,
    stamp: Option<Value>,
}

impl JournalEntry {
    pub(super) fn restore(&self) -> Result<(), String> {
        let t = tune::find(&self.key).ok_or("unknown restore key")?;
        Journal::write(t, &self.path, &self.original, self.stamp.as_ref()).or_else(|e| if self.moot(t) { Ok(()) } else { Err(e) })
    }

    fn confirmed(&self) -> bool {
        tune::find(&self.key).is_some_and(|t|
            Journal::confirmed(t, &self.path, &self.original, self.stamp.as_ref()) || self.moot(t))
    }

    /// Nothing is left to put back, on the very device the entry was made for.
    fn moot(&self, t: &tune::Tunable) -> bool { Journal::identity(t, &self.path, self.stamp.as_ref()) && tune::restore_moot(t, &self.path) }
    /// What makes an entry the only one of its kind: the file, and for keys that own a part of one also the key.
    fn slot<'a>(key: &'a str, path: &'a std::path::Path) -> (&'a std::path::Path, &'a str) {
        (path, if tune::find(key).is_some_and(tune::part_of_file) { key } else { "" })
    }
}

/// Originals of every file written, persisted before each write. A legacy
/// three-column entry remains recoverable for static targets, never for storage
/// whose name can be reused by a different device.
#[derive(Default)]
pub(super) struct Journal { pub(super) entries: Vec<JournalEntry> }

/// How long a written value may take to show (ms between the readings, 1 s in all). cpufreq passes
/// `scaling_min_freq` / `scaling_max_freq` to a kernel worker, so the file shows the old value for a moment
/// after the write returned.
pub(super) const SETTLE_MS: [u64; 7] = [2, 8, 20, 70, 200, 300, 400];

/// Which of `n` written values are not in effect. All are read again in each round, so that the last round
/// saw every one of them right at the same time; a value that never arrives is still an error.
pub(super) fn unsettled(n: usize, mut confirm: impl FnMut(usize) -> bool, mut pause: impl FnMut(Duration)) -> Vec<usize> {
    let mut waits = SETTLE_MS.iter();
    loop {
        let bad: Vec<usize> = (0..n).filter(|i| !confirm(*i)).collect();
        if bad.is_empty() { return bad; }
        let Some(ms) = waits.next() else { return bad };
        pause(Duration::from_millis(*ms));
    }
}

impl Journal {
    pub(super) fn load() -> Result<Journal, String> {
        let text = match centurion_helpers::read_root_file(JOURNAL, 8 << 20) {
            Some(s) => s,
            None => match std::fs::symlink_metadata(JOURNAL) {
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(Journal::default()),
                _ => return Err("calibration journal unreadable; preserved".into()),
            },
        };
        Self::decode(&text)
    }
    pub(super) fn decode(text: &str) -> Result<Journal, String> {
        let v: Value = serde_json::from_str(text).map_err(|_| "calibration journal invalid; preserved")?;
        let rows = v.as_array().ok_or("calibration journal not an array")?;
        let mut entries = Vec::new();
        let mut paths = std::collections::BTreeSet::new();
        for e in rows {
            let row = e.as_array().filter(|a| a.len() == 3 || a.len() == 4).ok_or("invalid journal entry")?;
            let key = row[0].as_str().filter(|k| tune::find(k).is_some()).ok_or("invalid journal key")?;
            let path = row[1].as_str().filter(|p| std::path::Path::new(p).is_absolute()).ok_or("invalid journal path")?;
            let orig = row[2].as_str().ok_or("invalid original value")?;
            let stamp = match row.get(3) {
                None | Some(Value::Null) => None,
                Some(v) if v.is_object() => Some(v.clone()),
                _ => return Err("invalid journal target identity".into()),
            };
            if !paths.insert(JournalEntry::slot(key, std::path::Path::new(path))) { return Err("duplicate journal path; preserved".into()); }
            entries.push(JournalEntry { key: key.to_owned(), path: path.into(), original: orig.to_owned(), stamp });
        }
        Ok(Journal { entries })
    }
    pub(super) fn encode(&self) -> Result<Vec<u8>, String> {
        // Keep the array format used by older recovery binaries. Serialize
        // borrowed rows directly instead of cloning all strings into JSON.
        let rows: Vec<_> = self.entries.iter().map(|e| (&e.key, &e.path, &e.original, &e.stamp)).collect();
        let body = serde_json::to_vec(&rows).map_err(|e| e.to_string())?;
        if body.len() > (8 << 20) { return Err("calibration journal exceeds recovery limit".into()); }
        Ok(body)
    }
    pub(super) fn save(&self) -> Result<(), String> {
        let body = self.encode()?;
        centurion_helpers::secure_dir("/run/centurion")?;
        centurion_helpers::write_root_file(JOURNAL, &body)
    }
    fn identity(t: &tune::Tunable, path: &std::path::Path, stamp: Option<&Value>) -> bool {
        !tune::scoped_storage(t) || (stamp.is_some() && tune::storage_stamp(t, path).as_ref() == stamp)
    }
    fn confirmed(t: &tune::Tunable, path: &std::path::Path, expected: &str, stamp: Option<&Value>) -> bool {
        Self::identity(t, path, stamp)
            && tune::baseline_value(t, path).is_some_and(|v| tune::same_value(t, &v, expected))
            && Self::identity(t, path, stamp)
    }
    pub(super) fn write(t: &tune::Tunable, path: &std::path::Path, data: &str, stamp: Option<&Value>) -> Result<(), String> {
        if !tune::files(t).iter().any(|p| p == path) { return Err("journal target no longer belongs to key".into()); }
        if tune::scoped_storage(t) {
            tune::write_scoped_storage(t, path, data, stamp.ok_or("missing storage target identity")?)
        } else { tune::write_value(t, path, data) }
    }
    /// Preflight every concrete target before the first write. Persist the
    /// entire set of originals before a partial application can occur.
    pub(super) fn set(&mut self, key: &str, value: &str) -> Result<(), String> {
        let t = tune::find(key).ok_or_else(|| format!("{key}: unknown"))?;
        let v = tune::validate(t, &Value::String(value.to_owned())).or_else(|_| {
            value.parse::<i64>().map_err(|e| e.to_string()).and_then(|n| tune::validate(t, &json!(n)))
        })?;
        let plan = tune::plan(t, &v)?;
        if plan.is_empty() { return Err(format!("{key}: no target")); }
        let recorded: BTreeMap<_, _> = self.entries.iter().map(|e| (JournalEntry::slot(&e.key, &e.path), e)).collect();
        let mut planned = std::collections::BTreeSet::new();
        let mut pending = Vec::new();
        let mut writes = Vec::with_capacity(plan.len());
        for (f, data) in plan {
            if !planned.insert(f.clone()) { return Err("duplicate planned target".into()); }
            let stamp = if tune::scoped_storage(t) { Some(tune::storage_stamp(t, &f).ok_or("storage target identity unavailable")?) } else { None };
            let orig = tune::baseline_value(t, &f).ok_or_else(|| format!("{key}: original unavailable for {}", f.display()))?;
            if !Self::identity(t, &f, stamp.as_ref()) { return Err("target changed while reading original".into()); }
            if let Some(entry) = recorded.get(&JournalEntry::slot(key, &f)) {
                // A row next to the wider one it refines: whichever wrote first recorded the original.
                if !(entry.key == key || tune::nested(&entry.key, key)) || entry.stamp != stamp { return Err("journal alias or target identity changed".into()); }
            } else {
                pending.push(JournalEntry { key: key.to_owned(), path: f.clone(), original: orig, stamp: stamp.clone() });
            }
            writes.push((f, data, stamp));
        }
        let old_len = self.entries.len();
        self.entries.extend(pending);
        if let Err(e) = self.save() { self.entries.truncate(old_len); return Err(e); }
        let mut held = Vec::new();
        for (f, data, stamp) in &writes {
            if let Err(e) = Self::write(t, f, data, stamp.as_ref()) {
                if !tune::irq_held(f, &e) { return Err(e); }
                held.push(f.clone());
            }
        }
        // Interrupts the kernel places itself took nothing, so there is nothing to put back.
        if !held.is_empty() {
            tune::remember_held_irqs(&held);
            writes.retain(|(f, ..)| !held.contains(f));
            self.entries.retain(|e| e.key != key || !held.contains(&e.path));
            self.save()?;
            if writes.is_empty() { return Err(format!("{key}: the kernel places every interrupt itself")); }
        }
        let late = unsettled(writes.len(), |i| { let (f, data, stamp) = &writes[i]; Self::confirmed(t, f, data, stamp.as_ref()) }, std::thread::sleep);
        late.first().map_or(Ok(()), |i| {
            let (f, data, _) = &writes[*i];
            Err(format!("{key} {}: candidate readback not confirmed (set {data}, reads {})", f.display(),
                        tune::baseline_value(t, f).as_deref().unwrap_or("nothing")))
        })
    }
    /// Records the originals of everything a switch (`calib::SWITCH_KEYS`) resets behind the journal's back, before it
    /// is written: a clock driver starts over with its own governor, limits and EPP, and a CPU that comes back
    /// online with fresh scheduler domains. Nothing is written here, and the restore writes only what differs.
    fn remember_resets(&mut self, key: &str) {
        let irqs = key == "cpu.smt" && !tune::irqbalance_running();
        let mut have: BTreeSet<(PathBuf, String)> = self.entries.iter().map(|e| { let (p, k) = JournalEntry::slot(&e.key, &e.path); (p.to_owned(), k.to_owned()) }).collect();
        // The restore goes backwards, and in the table each row stands behind those it depends on (governor before EPP).
        for t in tune::TUNABLES.iter().rev() {
            if !["CPU", "Scheduler"].contains(&t.group) || !tune::vendor_ok(t) || tune::is_hotplug(t.key) || calib::switch_key(t.key) || tune::scoped_storage(t) { continue; }
            for f in tune::files(t).into_iter().filter(|f| reset_by_switch(f, irqs)) {
                let (p, k) = JournalEntry::slot(t.key, &f);
                if have.contains(&(p.to_owned(), k.to_owned())) { continue; }
                let Some(original) = tune::baseline_value(t, &f) else { continue };
                have.insert((p.to_owned(), k.to_owned()));
                self.entries.push(JournalEntry { key: t.key.to_owned(), path: f, original, stamp: None });
            }
        }
    }
    pub(super) fn restore(&mut self) -> Vec<String> {
        let (had, resets) = (!self.entries.is_empty(), self.entries.iter().any(|e| resets_others(&e.key)));
        let mut errs = self.restore_once(resets);
        // What one row refused because another was not back yet (EPP under the driver's own governor) goes in now.
        if resets && !errs.is_empty() { errs = self.restore_once(resets); }
        // Only when `switch` stopped it and every CPU is back; one that does not start keeps its mark.
        if had { if let Err(e) = tune::powerd_resume() { eprintln!("\n{e}"); } }
        errs
    }
    /// `resets`: the journal holds a switch and, with it, every value the switch may have reset. The switch was
    /// recorded last and goes back first; of the others only those that differ are written.
    fn restore_once(&mut self, resets: bool) -> Vec<String> {
        let write = |e: &JournalEntry| {
            if !resets { return e.restore(); }
            if !resets_others(&e.key) { return if e.confirmed() { Ok(()) } else { e.restore() }; }
            let r = e.restore();
            std::thread::sleep(tune::HOTPLUG_SETTLE);
            tune::invalidate_topology();
            r
        };
        self.restore_with(write, JournalEntry::confirmed, |journal| journal.save(), || {
            match std::fs::remove_file(JOURNAL) {
                Ok(()) => Ok(()),
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
                Err(e) => Err(e.to_string()),
            }
        }, std::thread::sleep)
    }

    // A later scheduler restore can reset queue values that succeeded this
    // time. Retry the whole transaction until every readback and unlink succeeds.
    pub(super) fn restore_with(
        &mut self,
        mut write: impl FnMut(&JournalEntry) -> Result<(), String>,
        mut confirm: impl FnMut(&JournalEntry) -> bool,
        persist: impl FnOnce(&Self) -> Result<(), String>,
        unlink: impl FnOnce() -> Result<(), String>,
        pause: impl FnMut(Duration),
    ) -> Vec<String> {
        let mut errs = Vec::new();
        let mut written = vec![false; self.entries.len()];
        // Schedulers first, then unwind the remaining writes in reverse order.
        let rows = self.entries.iter().enumerate();
        let order = rows.clone().filter(|(_, e)| e.key == "blk.scheduler")
            .chain(rows.rev().filter(|(_, e)| e.key != "blk.scheduler"));
        for (i, entry) in order {
            match write(entry) {
                Ok(()) => written[i] = true,
                Err(e) => errs.push(format!("{} {}: {e}", entry.key, entry.path.display())),
            }
        }
        // A later write may have reset an earlier one. Verify only after the batch.
        let wrote: Vec<&JournalEntry> = self.entries.iter().zip(written).filter(|(_, w)| *w).map(|(e, _)| e).collect();
        for i in unsettled(wrote.len(), |i| confirm(wrote[i]), pause) {
            errs.push(format!("{} {}: restore readback not confirmed", wrote[i].key, wrote[i].path.display()));
        }
        if errs.is_empty() {
            match unlink() {
                Ok(()) => self.entries.clear(),
                Err(e) => errs.push(format!("journal: {e}")),
            }
        } else if let Err(e) = persist(self) {
            errs.push(format!("journal: {e}"));
        }
        errs
    }
}

/// The switches that reset the values of other rows.
pub(super) fn resets_others(key: &str) -> bool { key != "sched.ext" && calib::switch_key(key) }

/// The files such a switch may reset. `irqs`: also the interrupts, which leave a CPU that goes offline.
pub(super) fn reset_by_switch(path: &std::path::Path, irqs: bool) -> bool {
    path.starts_with("/sys/devices/system/cpu") || path.starts_with("/sys/kernel/debug/sched/domains") || irqs && path.starts_with("/proc/irq")
}

/// Writes one switch, with what it resets on record.
pub(super) fn switch(j: &mut Journal, key: &str, value: &str) -> Result<(), String> {
    j.remember_resets(key);
    j.save()?;
    // nvidia-powerd must be gone before a CPU is: it can hang the card's firmware otherwise.
    if tune::offlines_cpus(key, value) { tune::powerd_pause()?; }
    let r = j.set(key, value);
    std::thread::sleep(tune::HOTPLUG_SETTLE);
    tune::invalidate_topology();
    if r.is_err() { let _ = tune::powerd_resume(); }  // does nothing while a CPU is still offline: then the restore does
    r
}

/// Knob group -> writes for one value.
pub(super) fn apply(j: &mut Journal, key: &str, value: &str, rate: u64, ram: u64) -> Result<(), String> {
    if centurion_helpers::scx::fair_key(key) && centurion_helpers::scx::active(){return Err("fair-class calibration unavailable while sched_ext is active".into());}
    match key {
        "vm.dirty" => {
            let w: f64 = value.parse().map_err(|_| "bad window")?;
            let (bg, d) = centurion_helpers::autotune::dirty_pair(rate, ram, w);
            // Background first when shrinking, limit first when growing: bg < dirty at every step.
            let cur: u64 = tune::find("vm.dirty_bytes").and_then(tune::current).and_then(|s| s.parse().ok()).unwrap_or(0);
            if d >= cur { j.set("vm.dirty_bytes", &d.to_string())?; j.set("vm.dirty_background_bytes", &bg.to_string()) }
            else { j.set("vm.dirty_background_bytes", &bg.to_string())?; j.set("vm.dirty_bytes", &d.to_string()) }
        }
        // Nothing system-wide: the game and cache loops request this slice for their own threads.
        "launch.slice_us" => {
            bench::PROBE_SLICE_US.store(value.parse().map_err(|_| "bad slice")?, Ordering::SeqCst);
            Ok(())
        }
        EPP_DIES_KEY => EPP_DIES.iter().try_for_each(|k| j.set(k, value)),
        "thp" => {
            let (mode, mthp) = value.split_once('+').map_or((value, false), |(m, _)| (m, true));
            j.set("thp.enabled", mode)?;
            for k in ["thp.mthp_16k", "thp.mthp_32k", "thp.mthp_64k"] {
                if tune::find(k).is_some_and(|t| !tune::files(t).is_empty()) { j.set(k, if mthp { "inherit" } else { "never" })?; }
            }
            Ok(())
        }
        k if resets_others(k) => switch(j, k, value),
        _ => j.set(key, value),
    }
}

/// Order of a run's writes; the restore goes backwards.
/// First what another row resets or takes away: the elevator resets nr_requests and (bfq) writeback throttling, and
/// the files of ondemand / conservative go with their governor. Last the rows that refine a wider one, which would
/// overwrite them. That also puts a die's clock cap before its boost: with boost off the cap's file reads the base
/// clock, which would be recorded as the original.
pub(super) fn write_rank(key: &str) -> u8 {
    // A switch comes last, so that the restore, which goes backwards, puts it back first.
    if calib::switch_key(key) { u8::MAX } else if key == "blk.scheduler" || key.starts_with("cpu.ondemand_") || key.starts_with("cpu.conservative_") { 0 }
    // One step later for every wider row: a drive's interrupts come after those of all drives, and those after all.
    else { 1 + (tune::REFINES.iter().filter(|(_, k)| k.contains(&key)).count() + tune::SHADOWS.iter().filter(|(_, when, k)| when.is_none() && k.contains(&key)).count()) as u8 }
}
