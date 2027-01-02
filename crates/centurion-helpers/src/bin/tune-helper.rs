//! Root helper for the Optimizations tab, `centurion-gamemode` and the boot service.
//!
//! Built twice from this file (Cargo.toml): `tune-helper` serves every op, `tune-profile-helper` only
//! PROFILE_OPS. polkit pins one action per binary path, so "apply a preset the user already approved"
//! and "make the kernel take values just typed" can carry different authentication (install.sh level 3).
//!
//! One JSON object on stdin, one JSON line on stdout:
//!   {"op":"describe"}                                  any user: tunables, live values, state, topology
//!   {"op":"autotune","goal":"gaming","weights":{..}}   any user: hardware profile + derived preset
//!       (goal: powersave | gaming | throughput | desktop; optional objective weights; see centurion_helpers::autotune)
//!   {"op":"autotune_defaults"}                         any user: every goal's default objective weights
//!       ({"keys": Weights::KEYS, "goals": {goal: [weight per key]}, "adapted": {goal: {"weights": [..], "why": {key: note}}}};
//!       the GUI's weight editor reads them; "adapted" = leaned towards this machine's history, as autotune uses them)
//!   {"op":"forecast","goal":"gaming","values":{k:v,..},"table":bool}   any user: what the calibration expects of these
//!       values on this machine, against the live and the boot values (autotune::forecast); decides and writes nothing
//!   {"op":"audit"}                                     any user: safety audit of the root preset store + boot preset
//!   {"op":"preset_check"}                              any user: whether each approved preset copy is still what
//!                                                      this version approves ({"presets":{name:{current,sha256,reason}}});
//!                                                      current is null for an unreadable or malformed copy;
//!                                                      "boot" is the same for the startup preset's own copy, if one is set
//!   {"op":"preset_check","values":{k:v,..}}            any user: what would become of these values, as rows of an apply
//!   {"op":"scene_approvals","payloads":[{..},..]}      any admin, through pkexec: which scene-step requests the caller
//!                                                      has approved ({"approved":[bool,..]}); read-only (centurion_helpers::unlock)
//!   {"op":"capture_defaults"}                          tune-helper only: boot-default snapshot (normally done at boot)
//!   {"op":"io_probe"}                                  tune-helper only: bounded write-rate probe for autotune
//!       (<= 512 MiB O_DIRECT into an unlinked O_TMPFILE on /var/tmp; result in /var/lib/centurion/io-probe.json)
//!   {"op":"hibernate_check"}                           any user: what a hibernate needs (Health → Sleep), findings as codes
//!   {"op":"mem_snapshot"}                              any user: BIOS memory timing settings (Health → Curve stability → Memory test)
//!   {"op":"profile"}                                   any user: the hardware profile autotune uses
//!   {"op":"apply","values":{k:v,..},"mode":"manual"|"game","preset":"name"}
//!       "replace":true (manual only): first restore every knob this request
//!       does not set, so switching presets never leaves the previous one's
//!       extra keys behind; refused while a game session holds game mode
//!       "release":[k,..] (manual, without replace): these knobs go back to their originals under the same lock
//!       Each setting stands for itself: what this computer refuses or does not keep is left out and named in "results"
//!       (with "code", "tried", "now", ..: docs/TECHNICAL.md), the others stay. "partial":true = some are missing.
//!       "trial_ms":5000..60000 (manual, no game running; also on apply_preset): settings of high or critical risk stay
//!       only if tune_keep arrives in time (src/bin/tune/trial.rs); the reply and describe carry
//!       "trial":{id,deadline_ms,keys}. Without trial_ms only risky values already confirmed on this computer are written
//!       "confirm":{k:v,..}: the critical and the suspect values the user agreed to one by one (with trial_ms)
//!       "strict":true (manual; also on apply_preset): all or nothing, and with trial_ms all of it is on trial
//!       "allow_partial": of older windows, has no effect any more
//!       "origin":"autotune"|"undo": what the history record names as the source (centurion_helpers::tunehistory)
//!   {"op":"tune_keep"|"tune_revert","id":ID}           end that trial: the new values stay / the old ones come back
//!   {"op":"apply_preset","mode":"game","scene_only":true,"preset":null,"owner_pid":N}  track only
//!   {"op":"release","owner_pid":N}                     game POST: end one session, restore at 0
//!   {"op":"prune"}                                     end sessions whose launcher died
//!   {"op":"restore"}                                   write every saved original back now
//!   {"op":"restore_keys","keys":[k,..]}                restore only these knobs
//!   {"op":"restore_defaults"}                          restore, then write every knob to the value centurion-boot-guard
//!       captured early in this boot (defaults.json) — also what TLP or anything else changed since; calibration anchor
//!   {"op":"snapshot"}                                  refresh the readable copy of debugfs values (also done after every root op)
//!   {"op":"boost","nice":-5,"autogroup":true}          renice the process that ran pkexec
//!   {"op":"isolate_join","park":"ccd1"?,"weight":400?,"l3_reserve_pct":75?}  game RUN/WRAP: move the caller into the game cgroup (partition without park's CCD and/or cpu.weight) and/or the game's resctrl cache group (the rest of the system keeps 100 - l3_reserve_pct of the L3 ways)
//!   {"op":"zram","action":"mark_idle"|"recompress"}   game start / end: mark zram pages idle, recompress the still-idle ones (bounded)
//!   {"op":"set_boot","values":{..}|null,"preset":".."} store/clear the boot preset (root-owned file)
//!   {"op":"set_wireless_pm_lock","on":bool}            tune-helper only: master switch — Wi-Fi/Bluetooth power management stays off
//!       (root-owned /etc/centurion/wireless-pm-lock; scenes, presets and autotune cannot turn it back on)
//!   {"op":"boot"}                                      apply the boot preset (OpenRC service) + saved wake sources
//!   {"op":"wakeup_set","device":"XHC0","enabled":bool} tune-helper only: ACPI wake source on/off, remembered for every boot
//!   {"op":"apply_preset","preset":"name","mode":"manual"|"game","replace":bool,"soft_park":bool,"owner_pid":N}
//!   {"op":"apply_scene_preset","preset":"name"|null}  with replace; risky values only if confirmed on this computer
//!       like apply, but the values are read from the root-owned store /etc/centurion/presets/<name>.json,
//!       never from the request ("preset":null with replace:true = no preset: restore what the previous one set)
//!   {"op":"preset_save","name":"..","values":{..}} | {"op":"preset_save","presets":{name:{..}}}   tune-helper only:
//!       validate and store presets (root-owned); {"op":"preset_delete","name":".."} removes one
//!   {"op":"testing_keep"|"testing_revert","trial":ID}  tune-helper only: end the trial of a Health → Testing change
//!   {"op":"testing_restore","kind":..,"id":..,"identity":..} | {"op":"testing_restore","all":true}   tune-helper only:
//!       back to the value(s) before Testing, from the root-owned journal (centurion_helpers::testing_journal)
//!   {"op":"testing_preset_save"|"testing_preset_apply"|"testing_preset_delete","name":".."}   tune-helper only: presets of the
//!       Health → Misc settings, taken from that journal (centurion_helpers::testing_presets)
//!   {"op":"testing_preset_boot","name":".."|null}      tune-admin-helper only: the one that "boot" loads
//!   {"op":"guard_reset"}                               resume boot presets paused by centurion-boot-guard
//!   {"op":"calibrate_on_boot","sessions":N,"budget":MIN,"scene":"..","options":{..},"cancel":bool}   tune-helper only:
//!       schedule (or cancel) centurion-calibrate sessions at the next boot (centurion-calibrate-boot service)
//!   {"op":"calibrate_now","sessions":N,"budget":MIN,"scene":"..","own":{..},"options":{..},"restore":"defaults"|"originals",
//!    "recover":bool,"reapply":bool}                   tune-admin-helper only: start a calibration in the background, after
//!       taking the settings back if asked (start_calibration); options: centurion_helpers::caljob::option_args
//!   {"op":"calibration_park","park":[key]|"unpark":[key]}   tune-helper only: leave settings out of the calibrations to
//!       come, or measure them again (centurion_helpers::caljob::park); the list: centurion-calibrate --parked --json
//!   {"op":"flight_interval","seconds":N}               tune-helper only: flight recorder sample / sync interval
//!       (5, 10, 30 or 60 s; omit "seconds" to query), see centurion_helpers::flight
//!   {"op":"pstore_clear"}                              tune-helper only: copy every /sys/fs/pstore record (address-scrubbed) to
//!       /var/lib/centurion/pstore/, remove only those that were archived (frees the EFI variables behind them)
//!
//! Values that fail centurion_helpers::autotune::audit's hard limits (e.g. an int32-
//! wrapped vm.dirty_bytes of 8192) are never stored or written. After an apply
//! that wrote memory/writeback knobs, a detached guard watches PSI for
//! GUARD_SECS and restores exactly those knobs if every task starts stalling
//! (verdict in /run/centurion/tune/guard.json and the kernel log).
//!
//! Keys are looked up in centurion_helpers::tune::TUNABLES; paths never come from a
//! request. The first write to a concrete file records its original value in
//! /run/centurion/tune/state.json (tmpfs: a reboot is a full
//! restore). Game mode is reference counted like lutris-game-tune: the first
//! PRE applies, the last POST restores.
//!
//! Locking: every mutating op runs under an exclusive flock on
//! /run/centurion/tune/lock. The lock is held for the whole
//! operation (state read -> sysfs writes -> state save) so concurrent callers
//! can never interleave their baseline bookkeeping. But a single helper can
//! spend a while inside the kernel (CPU hotplug settle, nvidia-powerd pause,
//! a sysfs write stuck in D-state), so acquisition uses LOCK_NB with a short
//! retry loop and a hard deadline: a stuck helper must not freeze the GUI or
//! the game launcher forever.
#![allow(clippy::type_complexity)]

use centurion_helpers::autotune;
use centurion_helpers::tune::clean_values;
use centurion_helpers::tune::{self, TUNABLES};
use centurion_helpers::tunerefusal::{Code, Refusal};
use centurion_helpers::tunerisk::{self, Risk};
use centurion_helpers::tunesuspect;
use centurion_helpers::*;
use serde_json::{json, Map, Value};
use std::fs;
use std::os::unix::fs::OpenOptionsExt;
use std::os::unix::io::AsRawFd;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
use std::time::{Duration, Instant};

#[path = "tune/trial.rs"]
mod trial;

/// Sized for the largest request: preset_save with 64 presets of every knob.
const MAX_STDIN_BYTES: usize = 4 * 1024 * 1024;
const RUN_DIR: &str = "/run/centurion";
const STATE_DIR: &str = "/run/centurion/tune";
const STATE_FILE: &str = "/run/centurion/tune/state.json";
const LOCK_FILE: &str = "/run/centurion/tune/lock";
const BOOT_RECEIPT: &str = "/run/centurion/tune/boot-receipt.json";
const BOOT_RECEIPT_LOCK: &str = "/run/centurion/tune/boot-receipt.lock";
const BOOT_RECEIPT_LIMIT: usize = 1024 * 1024;
/// Which pressure guard owns each guarded key: {key: generation}. Written under the tune lock.
const GUARD_OWNERS: &str = "/run/centurion/tune/guard-owners.json";
const GUARD_FILE: &str = "/run/centurion/tune/guard.json";
const ETC_DIR: &str = "/etc/centurion";
const BOOT_FILE: &str = "/etc/centurion/tune-boot.json";
const MAX_BASELINE: usize = 16_384;
const MAX_REFCOUNT: u32 = 64;
/// Wait before apply reads its files back (see apply_values): long enough for a synchronous kernel/firmware
/// reaction to show, short enough to hold the tune lock only briefly.
const VERIFY_SETTLE: Duration = Duration::from_millis(500);
/// How long a caller is willing to wait for a busy lock before giving up.
/// Tune ops serialise on this lock; a hung helper (D-state sysfs write,
/// nvidia-powerd pause) must not block every other caller for good.
const LOCK_TIMEOUT: Duration = Duration::from_secs(8);
/// Poll interval while waiting for the lock.
const LOCK_RETRY: Duration = Duration::from_millis(50);

fn is_root() -> bool { unsafe { libc::geteuid() == 0 } }

/// Root-owned, world-readable store of approved presets (values only). Written by `preset_save` (tune-helper),
/// read by `apply_preset` (both binaries) and by centurion-gamemode.
const PRESET_DIR: &str = "/etc/centurion/presets";

fn profile_role() -> bool { env!("CARGO_BIN_NAME") == "tune-profile-helper" }
fn admin_role() -> bool { env!("CARGO_BIN_NAME") == "tune-admin-helper" }

/// Ops that change what root applies at every boot (boot preset, boot calibration, wake sources, wireless power
/// lock) and the unlock PIN: through pkexec only tune-admin-helper serves them (com.centurion.tune.admin: the
/// administrator password every time); root callers without pkexec (centurion-calibrate, the boot service) still
/// reach them through tune-helper. The preset store (preset_save/preset_delete) goes through tune-helper like
/// every other new value: password-free in polkit, refused unless the window was unlocked with the PIN.
const ADMIN_OPS: &[&str] = &["set_boot", "calibrate_on_boot", "calibrate_now", "verify_now", "calibrate_stop", "wakeup_set", "set_wireless_pm_lock", "pin_set", "testing_preset_boot"];

/// The unlock PIN's own ops (centurion_helpers::unlock), served by every role.
const UNLOCK_OPS: &[&str] = &["pin_status", "unlock", "lock"];

/// Ops tune-profile-helper serves as root. None can put a value on the kernel that the user has not approved:
/// stored presets by name, restoring saved originals, game-session bookkeeping, fixed read-only tools, and the
/// root-owned boot preset. Trying a risky value and keeping it are the exception, and take the PIN (`starts_or_keeps_a_trial`).
/// (Read-only ops that need no root are answered before this check.)
const PROFILE_OPS: &[&str] = &["pin_status", "scene_approvals", "unlock", "lock", "snapshot", "apply_preset", "apply_scene_preset", "release", "prune", "restore", "restore_keys", "restore_defaults", "tune_keep", "tune_revert", "boost", "isolate_join", "zram", "tool", "boot"];

/// A risky value that was tried and kept is applied without a question from then on. So starting a trial of a stored preset
/// and keeping one need the live window grant like a new value. Without a trial these write confirmed values only, and
/// every way back (tune_revert, the deadline, the restores) stays open.
fn starts_or_keeps_a_trial(op: &str, req: &Value) -> bool {
    op == "tune_keep" || matches!(op, "apply_preset" | "apply_scene_preset") && !req["trial_ms"].is_null()
}

/// The operation this process serves, for its history record (tunehistory). `origin`: what the window says it applies.
#[derive(Default)]
struct OpInfo { op: String, origin: Option<&'static str>, game: bool }
static OP: OnceLock<OpInfo> = OnceLock::new();

impl OpInfo {
    fn of(req: &Value) -> OpInfo {
        // Only these two: every other source follows from the operation itself.
        let origin = match req["origin"].as_str() { Some("autotune") => Some("autotune"), Some("undo") => Some("undo"), _ => None };
        OpInfo { op: req["op"].as_str().unwrap_or("").to_owned(), origin, game: req["mode"] == "game" }
    }
    fn source(&self) -> &'static str {
        match self.op.as_str() {
            "apply_scene_preset" => "scene",
            "release" | "prune" => "game",
            "boot" => "boot",
            "trial" | "tune_revert" => "trial",
            GUARD_OP => "guard",
            "restore" | "restore_defaults" | "calibrate_now" => "defaults",
            _ if self.game => "game",
            _ => self.origin.unwrap_or("user"),
        }
    }
}

struct Lock(#[allow(dead_code)] fs::File);

/// Acquires the tune lock with a bounded wait. `flock(LOCK_EX)` without
/// `LOCK_NB` blocks indefinitely; a helper stuck in an uninterruptible
/// sysfs write would then freeze every later caller (GUI, game launcher)
/// along with it. Poll `LOCK_NB` until `LOCK_TIMEOUT`, then fail with a
/// clear "busy" error so the caller can surface it instead of hanging.
fn calibration_recovery_pending() -> bool {
    const P: &str = "/run/centurion/calibrate.json";
    if calctx::recovery_exists(calctx::SCENE_JOURNAL) || calctx::recovery_exists("/run/centurion/calibrate-fan.json") { return true; }
    match fs::symlink_metadata(P) {
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => false,
        _ => !read_root_file(P, 8 << 20).and_then(|s| serde_json::from_str::<Value>(&s).ok()).is_some_and(|v| v.as_array().is_some_and(|a| a.is_empty())),
    }
}
fn lock() -> Result<Lock, String> {
    secure_dir(RUN_DIR)?;
    secure_dir(STATE_DIR)?;
    let f = fs::OpenOptions::new().create(true).read(true).write(true).mode(0o600)
    .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC).open(LOCK_FILE)
    .map_err(|e| format!("lock: {e}"))?;
    let deadline = Instant::now() + LOCK_TIMEOUT;
    loop {
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } == 0 {
            if calibration_recovery_pending() { return Err("calibration recovery pending; run centurion-calibrate --restore first".into()); }
            return Ok(Lock(f));
        }
        let err = std::io::Error::last_os_error();
        match err.raw_os_error() {
            // Held by another helper: retry until the deadline. Held by centurion-calibrate (it keeps the lock
            // for its whole run and writes its pid into the file): no point in waiting.
            Some(libc::EWOULDBLOCK) => {
                let holder = fs::read_to_string(LOCK_FILE).unwrap_or_default();
                if let Some(pid) = holder.trim().strip_prefix("calibrate ").and_then(|p| p.parse::<i32>().ok()) {
                    // comm is cut to 15 bytes: "centurion-calibrate" reads back as "centurion-calib".
                    if fs::read_to_string(format!("/proc/{pid}/comm")).is_ok_and(|c| c.trim() == &"centurion-calibrate"[..15]) {
                        return Err(format!("centurion-calibrate is measuring (pid {pid}) and holds the tuning until it ends; \
                                            try again when it has finished, or stop it (Ctrl-C restores its changes)"));
                    }
                }
            }
            // Interrupted by a signal: retry immediately.
            Some(libc::EINTR) => continue,
            _ => return Err(format!("lock: flock failed: {err}")),
        }
        if Instant::now() >= deadline {
            return Err(format!(
                "lock: another tune operation is still running (waited {}s)",
                               LOCK_TIMEOUT.as_secs()
            ));
        }
        std::thread::sleep(LOCK_RETRY);
    }
}

#[derive(Default, Clone)]
struct State {
    /// (key, path, original) in first-write order.
    baseline: Vec<(String, PathBuf, String)>,
    /// file -> (key, value) of the settings that wrote it, the last one last (game mode's layer is in `game`).
    /// `baseline` names only the first: this is what one of them going back leaves to the others.
    writes: std::collections::BTreeMap<PathBuf, Vec<(String, String)>>,
    /// Root-captured, boot-local identity for hotplug-sensitive storage targets.
    storage_stamps: std::collections::BTreeMap<PathBuf, Value>,
    /// Running game sessions: (owner pid, owner start time). The owner is the
    /// process that stays alive for the whole game (centurion-gamemode WRAP, or the
    /// launcher that ran PRE); None = untracked, ended only by a release.
    sessions: Vec<(Option<i32>, Option<u64>)>,
    preset: Option<String>,
    /// Settings `preset` names that are not in place. Empty without a preset.
    partial: Vec<String>,
    /// "manual" | "game" | "boot" — who applied last.
    source: Option<String>,
    /// key -> where its recorded original came from: "tlp" when TLP had already
    /// set it (the original is TLP's state, not the kernel's default), else "system".
    origins: std::collections::BTreeMap<String, String>,
    /// What game mode put on top of the tuning that was active before the first game (boot preset, manual
    /// Apply, scene preset). The last release unwinds exactly this layer instead of the whole baseline.
    game: Option<GameLayer>,
}

#[derive(Default, Clone)]
struct GameLayer {
    /// A scene-only launch saved no knobs and started no isolation services.
    scene_only: bool,
    /// `preset` / `source` as they were before the first game session.
    preset: Option<String>,
    partial: Vec<String>,
    source: Option<String>,
    /// Files game mode was the first to write: their baseline original is the pre-game value.
    fresh: std::collections::BTreeSet<PathBuf>,
    /// Files an earlier layer had already changed: (key, file, value right before the game wrote it).
    prev: Vec<(String, PathBuf, String)>,
}

/// TLP candidate: presence of its runtime directory and an overlapping key family
/// are not evidence that TLP was the last writer.
fn origin_of(key: &str) -> &'static str {
    if Path::new("/run/tlp").is_dir() && centurion_helpers::defaults::tlp_manages(key) { "tlp" } else { "system" }
}

/// The list of missing settings in a state record; older ones have none.
fn missing_keys(v: &Value) -> Vec<String> {
    v["partial"].as_array().into_iter().flatten().filter_map(Value::as_str).filter(|k| tune::find(k).is_some()).map(str::to_owned).collect()
}

fn valid_state_entry(e: &Value) -> bool {
    e.as_array().is_some_and(|a| a.len() == 3)
        && e[0].as_str().is_some_and(|key| tune::find(key).is_some())
        && e[1].as_str().is_some_and(|path| Path::new(path).is_absolute())
        && e[2].is_string()
}

impl State {
    fn load() -> Result<State, String> {
        let text = match read_root_file(STATE_FILE, 8 << 20) {
            Some(text) => text,
            None => match fs::symlink_metadata(STATE_FILE) {
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(State::default()),
                _ => return Err("optimization state is unreadable or unsafe; original records preserved".into()),
            },
        };
        Self::decode(&text)
    }

    fn decode(text: &str) -> Result<State, String> {
        let mut v: Value = serde_json::from_str(text).map_err(|_| "invalid optimization state JSON")?;
        // Written before an update that removed these settings, in this very boot: they must not make the record invalid.
        // The next start lifts such a cap, and Health Center changes it until then.
        for list in ["/baseline", "/game/prev"] {
            if let Some(rows) = v.pointer_mut(list).and_then(Value::as_array_mut) {
                rows.retain(|e| !e[0].as_str().is_some_and(|key| key.starts_with("pci.link_cap") && tune::RETIRED_KEYS.contains(&key)));
            }
        }
        let invalid = || "invalid optimization state schema; original records preserved".to_owned();
        // Never silently discard an original from a corrupted or newer state file.
        if v.get("version").is_some_and(|x| x.as_u64() != Some(2)) { return Err(invalid()); }
        let rows = v["baseline"].as_array().ok_or_else(invalid)?;
        if rows.len() > MAX_BASELINE || rows.iter().any(|e| !valid_state_entry(e)) {
            return Err(invalid());
        }
        if let Some(g) = v.get("game").filter(|g| !g.is_null()) {
            if !g.is_object() || !g["prev"].as_array().is_some_and(|a| a.len() <= MAX_BASELINE && a.iter().all(valid_state_entry))
                || !g["fresh"].as_array().is_some_and(|a| a.len() <= MAX_BASELINE && a.iter().all(Value::is_string)) {
                return Err(invalid());
            }
        }
        if v.get("sessions").is_some_and(|a| !a.as_array().is_some_and(|a| a.len() <= MAX_REFCOUNT as usize && a.iter().all(Value::is_object))) {
            return Err(invalid());
        }
        let baseline = v["baseline"].as_array().map(|a| a.iter().filter_map(|e| {
            let key = e[0].as_str()?;
            tune::find(key)?; // already validated above
            Some((key.to_owned(), PathBuf::from(e[1].as_str()?), e[2].as_str()?.to_owned()))
        }).take(MAX_BASELINE).collect()).unwrap_or_default();
        let sessions: Vec<(Option<i32>, Option<u64>)> = match v["sessions"].as_array() {
            Some(a) => a.iter().take(MAX_REFCOUNT as usize).map(|e| {
                let pid = e["pid"].as_i64().and_then(|p| i32::try_from(p).ok()).filter(|p| *p > 1);
                (pid, pid.and(e["start"].as_u64()))
            }).collect(),
            // state written by an older helper: untracked sessions
            None => vec![(None, None); v["refcount"].as_u64().unwrap_or(0).min(MAX_REFCOUNT as u64) as usize],
        };
        let storage_stamps = match v.get("storage_stamps") {
            None => Default::default(), // legacy originals are retained but not automatically written to storage
            Some(m) => {
                let m = m.as_object().ok_or_else(invalid)?;
                if m.len() > MAX_BASELINE || m.iter().any(|(p, stamp)| !Path::new(p).is_absolute() || !stamp.is_object()) { return Err(invalid()); }
                m.iter().map(|(p, stamp)| (PathBuf::from(p), stamp.clone())).collect()
            }
        };
        let writes = v["writes"].as_object().map(|m| m.iter().map(|(p, w)| (PathBuf::from(p), w.as_array().into_iter().flatten().filter_map(|e| {
            let key = e[0].as_str()?;
            tune::find(key)?;
            Some((key.to_owned(), e[1].as_str()?.to_owned()))
        }).collect())).take(MAX_BASELINE).collect()).unwrap_or_default();
        let mut st = State {
            baseline,
            writes,
            storage_stamps,
            sessions,
            preset: v["preset"].as_str().map(str::to_owned),
            partial: missing_keys(&v),
            source: v["source"].as_str().map(str::to_owned),
            origins: v["origins"].as_object().map(|o| o.iter().filter_map(|(k, x)| Some((k.clone(), x.as_str()?.to_owned()))).collect()).unwrap_or_default(),
            game: v["game"].as_object().map(|g| GameLayer {
                partial: missing_keys(&v["game"]),
                scene_only: g.get("scene_only").and_then(Value::as_bool).unwrap_or(false),
                preset: g.get("preset").and_then(Value::as_str).map(str::to_owned),
                source: g.get("source").and_then(Value::as_str).map(str::to_owned),
                fresh: g.get("fresh").and_then(Value::as_array).map(|a| a.iter().filter_map(|p| p.as_str().map(PathBuf::from)).collect()).unwrap_or_default(),
                prev: g.get("prev").and_then(Value::as_array).map(|a| a.iter().filter_map(|e| {
                    let key = e[0].as_str()?;
                    tune::find(key)?;
                    Some((key.to_owned(), PathBuf::from(e[1].as_str()?), e[2].as_str()?.to_owned()))
                }).take(MAX_BASELINE).collect()).unwrap_or_default(),
            }),
        };
        st.adopt_legacy_controller_stamps();
        Ok(st)
    }

    /// Helpers before storage-target binding recorded the per-controller APST row without an identity
    /// stamp. Such an entry can come only from that older helper (this one never records it unstamped),
    /// so it adopts the controller's current identity once, as the older helper would have restored it
    /// to the same file. Without this the original could not be restored until the next reboot.
    fn adopt_legacy_controller_stamps(&mut self) {
        let legacy: Vec<(String, PathBuf)> = self.baseline.iter()
            .chain(self.game.iter().flat_map(|g| g.prev.iter()))
            .filter(|(key, path, _)| !self.storage_stamps.contains_key(path)
                && tune::find(key).is_some_and(|t| matches!(t.target, tune::Target::NvmeControllerLatency(_))))
            .map(|(key, path, _)| (key.clone(), path.clone())).collect();
        for (key, path) in legacy {
            let Some(t) = tune::find(&key) else { continue };
            if let Some(stamp) = tune::storage_stamp(t, &path) { self.storage_stamps.insert(path, stamp); }
        }
    }

    fn to_json(&self) -> Result<Value, String> {
        let keys: std::collections::HashSet<&str> = self.baseline.iter().map(|(k, _, _)| k.as_str()).collect();
        let paths: std::collections::HashSet<&Path> = self.baseline.iter().map(|(_, p, _)| p.as_path()).collect();
        let origins: Map<String, Value> = self.origins.iter()
            .filter(|(k, _)| keys.contains(k.as_str())).map(|(k, o)| (k.clone(), json!(o))).collect();
        let game = self.game.as_ref().map(|g| json!({"scene_only": g.scene_only, "preset": g.preset, "partial": g.partial, "source": g.source, "fresh": g.fresh,
            "prev": g.prev.iter().map(|(k, p, v)| json!([k, p, v])).collect::<Vec<_>>()}));
        let storage_stamps: Map<String, Value> = self.storage_stamps.iter()
            .filter(|(p, _)| paths.contains(p.as_path())).map(|(p, v)| Ok((p.to_str().ok_or("invalid storage path encoding")?.to_owned(), v.clone())))
            .collect::<Result<_, &str>>()?;
        let writes: Map<String, Value> = self.writes.iter().filter(|(p, _)| paths.contains(p.as_path()))
            .filter_map(|(p, w)| Some((p.to_str()?.to_owned(), json!(w)))).collect();
        Ok(json!({
            "writes": writes,
            "version": 2, "origins": origins, "game": game, "storage_stamps": storage_stamps,
            "baseline": self.baseline.iter().map(|(k, p, v)| json!([k, p, v])).collect::<Vec<_>>(),
                      "refcount": self.refcount(), "preset": self.preset, "partial": self.partial, "source": self.source,
                      "sessions": self.sessions.iter().map(|(p, t)| json!({"pid": p, "start": t})).collect::<Vec<_>>(),
        }))
    }

    fn save(&self) -> Result<(), String> {
        let bytes = serde_json::to_vec_pretty(&self.to_json()?).map_err(|e| e.to_string())?;
        if bytes.len() > (8 << 20) || self.baseline.len() > MAX_BASELINE {
            return Err("optimization state exceeds the readable limit; originals preserved".into());
        }
        write_root_file(STATE_FILE, &bytes)
    }

    fn has(&self, p: &Path) -> bool { self.baseline.iter().any(|(_, q, _)| q == p) }

    fn refcount(&self) -> u32 { self.sessions.len() as u32 }

    /// `key` holds `file` at `value` now.
    fn wrote(&mut self, file: &Path, key: &str, value: &str) {
        let w = self.writes.entry(file.to_owned()).or_default();
        w.retain(|(k, _)| k != key);
        w.push((key.to_owned(), value.to_owned()));
    }

    /// Drops sessions whose owner has exited (launcher killed, crash, POST
    /// hook never ran). Returns how many were dropped.
    fn prune(&mut self) -> usize {
        let before = self.sessions.len();
        self.sessions.retain(|&(p, t)| session_alive(p.map(i64::from), t));
        before - self.sessions.len()
    }
}

fn summary(st: &State) -> Value {
    let mut keys: Vec<&str> = Vec::new();
    for (k, _, _) in &st.baseline { if !keys.contains(&k.as_str()) { keys.push(k); } }
    let tlp: Vec<&String> = st.origins.iter().filter(|(k, o)| *o == "tlp" && keys.contains(&k.as_str())).map(|(k, _)| k).collect();
    // The value before the first change, in the row's own terms; left out where no single value describes it.
    let mut originals = Map::new();
    for key in keys.iter().filter(|k| !tune::is_hotplug(k)) {
        let saved: Vec<(&Path, &str)> = st.baseline.iter().filter(|(k, _, _)| k == key).map(|(_, p, v)| (p.as_path(), v.as_str())).collect();
        if let Some(v) = tune::find(key).and_then(|t| tune::original(t, &saved)) { originals.insert((*key).to_owned(), json!(v)); }
    }
    let mut out = json!({"active": !st.baseline.is_empty() || st.game.is_some(), "refcount": st.refcount(), "preset": st.preset, "originals": originals,
        "pending_game_restore": st.game.is_some() && st.sessions.is_empty(),
        "source": st.source, "saved_files": st.baseline.len(), "keys": keys, "tlp_originals": tlp});
    if st.preset.is_some() && !st.partial.is_empty() { out["preset_partial"] = json!(st.partial); }
    out
}

/// New hardware-specific policies cannot be combined with an older global knob
/// covering the same concrete sysfs/proc file. Detect the overlap before ANY
/// writes: otherwise the last table row silently wins and misleadingly looks
/// like two successful optimizations. Existing old/old presets are unchanged.
/// Backstop only: pairs listed in tune::SHADOWS are resolved before this runs.
fn hardware_policy_overlap(has: impl Fn(&str) -> bool) -> Option<(&'static str, &'static str, PathBuf)> {
    let advanced = |key: &str| -> bool {
        key.starts_with("blk.nvme") || key.starts_with("pm.nvme1") || key.starts_with("pm.nvme2")
            || key.starts_with("cpu.wake_latency_ccd") || key.starts_with("irq.nvme")
            || key.starts_with("irq.network") || key.starts_with("irq.nvidia") || key.starts_with("pci.aspm_n")
            || key.starts_with("nvme1.") || key.starts_with("nvme2.")
    };
    let mut seen: std::collections::BTreeMap<PathBuf, &'static str> = std::collections::BTreeMap::new();
    for t in TUNABLES {
        if !has(t.key) { continue; }
        for p in tune::files(t) {
            let target = p.canonicalize().unwrap_or(p);
            if let Some(&before) = seen.get(&target) {
                if advanced(before) || advanced(t.key) {
                    return Some((before, t.key, target));
                }
            } else {
                seen.insert(target, t.key);
            }
        }
    }
    None
}

/// One setting of a request that this computer takes.
#[derive(Clone)]
struct Planned {
    t: &'static tune::Tunable,
    /// As the kernel takes it.
    value: String,
    /// What was asked for, where the kernel can only keep another number.
    asked: Option<String>,
}

impl Planned {
    fn refuse(&self, r: Refusal) -> Refusal {
        let mut r = r.now(tune::reading(self.t));
        r.tried = Some(self.asked.clone().unwrap_or_else(|| self.value.clone()));
        r
    }
    fn plan(&self) -> Result<Vec<(PathBuf, String)>, Refusal> { Ok(tune::plan_with(self.t, &self.value, tune::files(self.t))?) }
    /// Whether writing it would change a file. What cannot be read counts as a change.
    fn moves(&self) -> bool { self.plan().map_or(true, |p| p.iter().any(|(f, data)| moves(self.t, f, data))) }
}

fn moves(t: &tune::Tunable, f: &Path, data: &str) -> bool { tune::baseline_value(t, f).map_or(true, |live| !tune::same_value(t, &live, data)) }

fn values_of(rows: &[Planned]) -> Map<String, Value> { rows.iter().map(|r| (r.t.key.to_owned(), json!(r.value))).collect() }

/// The reply row of a setting that does not concern this computer or this moment: nothing went wrong.
fn passed_over(key: &str, r: &Refusal) -> Value {
    let mut row = r.to_row(key);
    row["ok"] = json!(true);
    row["skipped"] = json!(r.error);
    if let Some(o) = row.as_object_mut() { o.remove("error"); }
    row
}

fn failed(row: &Value) -> bool { row["ok"] == false }
/// The setting has the value that was asked for, written now or before.
fn in_place(row: &Value) -> bool { row["ok"] == true && row.get("skipped").is_none() }

/// Every value of a request on its own: spelling, list, range, limits of the devices and the safety audit. Writes
/// nothing. Returns what can be written and a reply row for everything else.
/// `scx_active`: a sched_ext scheduler will be running while the values are written.
fn vet(values: &Map<String, Value>, scx_active: bool) -> (Vec<Planned>, Vec<Value>) {
    let _pass = tune::read_pass();
    let mut out = Vec::new();
    let mut values = tune::without_summaries(values);
    values.retain(|k, _| {
        let known = tune::find(k).is_some();
        if !known && !tune::RETIRED_KEYS.contains(&k.as_str()) { out.push(Refusal::new(Code::UnknownKey, "unknown key").to_row(k)); }
        known
    });
    match centurion_helpers::scx::combine(&values, centurion_helpers::scx::current().as_deref()) {
        Ok(v) => values = v,
        Err(error) => {
            out.push(Refusal::new(Code::Conflict, error).tried(setting_word(&values["sched.ext_mode"])).by("sched.ext").to_row("sched.ext_mode"));
            values.remove("sched.ext_mode");
        }
    }
    let mut rows: Vec<Planned> = Vec::new();
    let mut refused: Vec<(&'static str, Value)> = Vec::new();
    for t in TUNABLES {
        let Some(raw) = values.get(t.key) else { continue };
        if tune::wireless_pm_blocks(t.key, &setting_word(raw)) {
            // controlled_by: the user turned the switch on themselves, so a scene must not report this row as partial.
            let mut row = passed_over(t.key, &Refusal::new(Code::HeldBySystem, "held off by the Wi-Fi/Bluetooth power-management master switch").by("wireless_pm_lock"));
            row["controlled_by"] = json!("wireless_pm_lock");
            refused.push((t.key, row));
            continue;
        }
        let debugfs = !t.debugfs || (is_root() && tune::ensure_debugfs());
        let fs = tune::files(t);
        if fs.is_empty() && !(t.debugfs && !is_root()) {
            // Absent hardware/kernel feature is not an error for a portable preset.
            refused.push((t.key, passed_over(t.key, &Refusal::new(Code::NotHere, if debugfs { "not available" } else { "debugfs unavailable" }))));
            continue;
        }
        let named = |r: Refusal| { let r = if r.now.is_none() { r.now(tune::reading(t)) } else { r }; if r.tried.is_none() { r.tried(setting_word(raw)) } else { r } };
        let row = match tune::check(t, raw, &fs) {
            Ok(n) => { let asked = n.asked.clone().filter(|_| n.rounded(tunerisk::unit(t.key))); Planned { t, value: n.value, asked } }
            Err(r) => { refused.push((t.key, named(r).to_row(t.key))); continue; }
        };
        // An ordinary user cannot see the files of debugfs: only the value itself was checked.
        if !fs.is_empty() {
            if let Err(e) = tune::plan_with(t, &row.value, fs) { refused.push((t.key, named(Refusal::new(Code::Refused, e).by("centurion")).to_row(t.key))); continue; }
        }
        rows.push(row);
    }
    // A global row wins over the narrower rows it covers (tune::SHADOWS): those are left out, not the whole preset -
    // scenes filled at boot defaults carry both. One that is refused itself covers nothing.
    for r in &rows { values.insert(r.t.key.to_owned(), json!(r.value)); }
    for (key, by) in tune::shadowed(&values) {
        if !rows.iter().any(|r| r.t.key == by) { continue; }
        rows.retain(|r| r.t.key != key);
        refused.retain(|(k, _)| *k != key);
        let mut row = passed_over(key, &Refusal::new(Code::HeldBySystem, format!("controlled by {by} in the same preset")).by(by));
        row["controlled_by"] = json!(by);
        refused.push((key, row));
    }
    out.extend(refused.into_iter().map(|(_, row)| row));
    let refuse = |rows: &mut Vec<Planned>, out: &mut Vec<Value>, key: &str, r: Refusal| if let Some(i) = rows.iter().position(|x| x.t.key == key) {
        let row = rows.remove(i);
        out.push(row.refuse(r).to_row(key));
    };
    while let Some((first, second, file)) = hardware_policy_overlap(|k| rows.iter().any(|r| r.t.key == k)) {
        refuse(&mut rows, &mut out, second, Refusal::new(Code::Conflict, format!("{first} and {second} both control {}; remove one of these keys from the preset", file.display())).by(first));
    }
    // sched_ext and the fair class: a new scheduler gives way to the fair settings, those to one that runs already.
    if let Some(error) = centurion_helpers::scx::conflict(&values_of(&rows), scx_active) {
        let fair: Vec<&str> = rows.iter().map(|r| r.t.key).filter(|k| centurion_helpers::scx::fair_key(k)).collect();
        refuse(&mut rows, &mut out, "sched.ext", Refusal::new(Code::Conflict, error.as_str()).by(fair[0]));
        if scx_active { for k in fair { refuse(&mut rows, &mut out, k, Refusal::new(Code::Conflict, error.as_str()).by("sched.ext")); } }
    }
    // Hard safety limits (int32-wrapped dirty limits, reserves that OOM the box, ...).
    for i in autotune::audit(&values_of(&rows), &autotune::AuditCtx::live()).into_iter().filter(|i| i.reject) {
        refuse(&mut rows, &mut out, &i.key, Refusal::new(Code::SafetyLimit, format!("refused by the safety audit: {} (run centurion-autotune audit --fix)", i.msg)).by("centurion"));
    }
    (rows, out)
}

fn live_number(key: &str) -> Option<i64> { tune::find(key).and_then(tune::current)?.parse().ok() }

/// What the settings of a request mean for each other and for the ones that stay as they are: takes out every pair that
/// would stand the wrong way round and every setting whose scheduler or governor is not the one in use.
fn relate(rows: &mut Vec<Planned>, out: &mut Vec<Value>) {
    let _pass = tune::read_pass();
    loop {
        let bad = {
            let want = |k: &str| rows.iter().find(|r| r.t.key == k)?.value.parse().ok();
            tunerisk::pair_conflicts(&want, &live_number)
        };
        if bad.is_empty() { break; }
        // Taking one out can leave its partner against another setting.
        for (key, r) in bad {
            let Some(i) = rows.iter().position(|x| x.t.key == key) else { continue };
            out.push(rows.remove(i).refuse(r).to_row(key));
        }
    }
    let unmet: Vec<(&'static str, &tunerisk::Need)> = {
        let want = |k: &str| rows.iter().find(|r| r.t.key == k).map(|r| r.value.clone());
        rows.iter().filter_map(|r| Some((r.t.key, tunerisk::unmet(r.t.key, &want, &|k| tune::find(k).and_then(tune::current))?))).collect()
    };
    for (key, need) in unmet {
        rows.retain(|r| r.t.key != key);
        out.push(waits_for(key, need));
    }
}

fn waits_for(key: &str, need: &tunerisk::Need) -> Value {
    passed_over(key, &tunerisk::need_refusal(need, None).needs(tune::need_row(need), need.value))
}

/// Table order (pstate first, hot-plug last), but no pair the wrong way round at any moment and no setting before the one
/// it needs.
fn arrange(rows: &mut [Planned], live: tunerisk::Lookup) {
    let mut order: Vec<_> = TUNABLES.iter().filter(|t| rows.iter().any(|r| r.t.key == t.key)).collect();
    // Disabling SCX must precede fair-class writes in the same transaction.
    if rows.iter().any(|r| r.t.key == "sched.ext" && r.value == "none") {
        if let Some(i) = order.iter().position(|t| t.key == "sched.ext") { let t = order.remove(i); order.insert(0, t); }
    }
    let want = |k: &str| rows.iter().find(|r| r.t.key == k)?.value.parse().ok();
    tunerisk::write_order(&mut order, &want, live, false);
    rows.sort_by_key(|r| order.iter().position(|t| t.key == r.t.key));
}

/// A preset's value as a word: presets hold numbers, booleans and strings alike.
fn setting_word(v: &Value) -> String { v.as_str().map_or_else(|| v.to_string(), str::to_owned) }

/// The files a set of settings would write.
fn planned_files(rows: &[Planned]) -> Result<Vec<(String, PathBuf, String)>, Vec<Value>> {
    let (mut files, mut errors) = (Vec::new(), Vec::new());
    for r in rows {
        match r.plan() {
            Ok(plan) => files.extend(plan.into_iter().map(|(p, v)| (r.t.key.to_owned(), p, v))),
            Err(e) => errors.push(r.refuse(e).to_row(r.t.key)),
        }
    }
    if errors.is_empty() { Ok(files) } else { Err(errors) }
}

/// Capture the *currently enforced* values of both old and new targets.
/// The existing baseline contains first-seen defaults, not the previous
/// preset's values; using it as a transition rollback would be incorrect.
type StorageStamps = std::collections::BTreeMap<PathBuf, Value>;
#[derive(Default)]
struct ReplaceSnapshot {
    originals: Vec<(String, PathBuf, String)>,
    stamps: StorageStamps,
    targets: std::collections::BTreeMap<String, std::collections::BTreeSet<PathBuf>>,
}

enum ReplaceSnapshotError {
    StorageIdentityUnavailable(String),
    Rejected(String),
}

impl ReplaceSnapshotError {
    fn reply(self) -> Value {
        match self {
            Self::StorageIdentityUnavailable(key) => json!({
                "ok": false,
                "applied": false,
                "no_write_reason": "storage_identity_unavailable",
                "error": format!("{key}: storage target identity unavailable"),
            }),
            Self::Rejected(error) => json!({"ok": false, "applied": false, "error": error}),
        }
    }
}

/// `whole`: also every file that was changed before, for a request that holds entirely or not at all.
fn snapshot_replace(st: &State, plan: &[(String, PathBuf, String)], whole: bool) -> Result<ReplaceSnapshot, ReplaceSnapshotError> {
    let mut old = Vec::new();
    let mut stamps = StorageStamps::new();
    let mut seen = std::collections::HashSet::new();
    // What is gone for good has no value to come back to. A file of the plan was found just now.
    for (key, path, _) in st.baseline.iter().filter(|(_, path, _)| whole && !tune::target_gone(path)).chain(plan.iter()) {
        if !seen.insert(path.clone()) { continue; }
        let t = tune::find(key).ok_or_else(|| ReplaceSnapshotError::Rejected(format!("{key}: tunable disappeared")))?;
        if tune::scoped_storage(t) {
            let stamp = tune::storage_stamp(t, path)
                .ok_or_else(|| ReplaceSnapshotError::StorageIdentityUnavailable(key.clone()))?;
            if st.has(path) && st.storage_stamps.get(path) != Some(&stamp) {
                return Err(ReplaceSnapshotError::Rejected(format!("{key}: saved storage identity does not match; nothing changed")));
            }
            stamps.insert(path.clone(), stamp);
        }
        let Some(live) = tune::original_value(t, path) else {
            // write_rows never writes an unreadable best-effort file (counted as refused): nothing to roll back.
            if tune::best_effort(t) { continue; }
            return Err(ReplaceSnapshotError::Rejected(format!("cannot snapshot {} before replacing preset; nothing changed", path.display())));
        };
        if tune::scoped_storage(t) && tune::storage_stamp(t, path).as_ref() != stamps.get(path) {
            return Err(ReplaceSnapshotError::Rejected(format!("{key}: storage identity changed during snapshot")));
        }
        old.push((key.clone(), path.clone(), live));
    }
    let mut snapshot = ReplaceSnapshot { originals: old, stamps, ..Default::default() };
    for (key, path, _) in plan {
        snapshot.targets.entry(key.clone()).or_default().insert(path.clone());
    }
    Ok(snapshot)
}

fn rollback_replace(st: &mut State, before: State, saved: &ReplaceSnapshot, mut out: Value) -> Value {
    // Only files that actually moved: rewriting an untouched file the kernel refuses (a managed IRQ,
    // a suspended device) would fail again and report an incomplete rollback that changed nothing.
    let changed: Vec<(String, PathBuf, String)> = saved.originals.iter().filter(|(k, p, v)| {
        let Some(t) = tune::find(k) else { return true };
        if tune::scoped_storage(t) && tune::storage_stamp(t, p).as_ref() != saved.stamps.get(p) { return true; }
        tune::baseline_value(t, p).map_or(true, |live| !tune::same_value(t, &live, v))
    }).cloned().collect();
    let report = write_back(&changed, &saved.stamps);
    let complete = report.errors.is_empty() && report.settled();
    out["rollback_per_key"] = Value::Array(report.per_key);
    out["ok"] = json!(false);
    out["applied"] = json!(false);
    out["rolled_back"] = json!(complete);
    if complete {
        *st = before;  // restore the exact previous session/preset/baseline
    } else {
        // Preserve originals for future retry even for stale keys that a
        // partially completed restore had removed from the live state.
        for (key, path, original) in before.baseline {
            if !st.has(&path) {
                if let Some(stamp) = before.storage_stamps.get(&path) { st.storage_stamps.insert(path.clone(), stamp.clone()); }
                st.baseline.push((key, path, original));
            }
        }
        for (path, w) in before.writes { st.writes.entry(path).or_insert(w); }
        st.preset = None;
        st.source = Some("manual".into());
        out["rollback_errors"] = Value::Array(report.errors);
        out["error"] = json!("preset apply failed and rollback was incomplete; inspect live hardware values");
    }
    out
}

/// Storage paths can be reused after hotplug. Accept a value only if both
/// identity checks bracket the read and agree with the captured device.
fn checked_readback(t: &tune::Tunable, path: &Path, stamp: Option<&Value>) -> Option<String> {
    if !tune::scoped_storage(t) { return tune::baseline_value(t, path); }
    let expected = stamp?;
    let matches = || tune::storage_stamp(t, path).as_ref() == Some(expected);
    if !matches() { return None; }
    tune::baseline_value(t, path).filter(|_| matches())
}

struct Readback {
    row: usize,
    tunable: &'static tune::Tunable,
    path: PathBuf,
    expected: String,
    stamp: Option<Value>,
}

fn last_writes<'a>(checks: &'a [Readback], results: &mut [Value]) -> Vec<&'a Readback> {
    let mut seen = std::collections::HashSet::new();
    let mut kept = Vec::with_capacity(checks.len());
    for check in checks.iter().rev() {
        if seen.insert(&check.path) {
            kept.push(check);
        } else {
            let count = &mut results[check.row]["readback_expected"];
            *count = json!(count.as_u64().unwrap_or(1).saturating_sub(1));
        }
    }
    kept.reverse();
    kept
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum StorageReview {
    Live, Preset, Boot,
    /// A preset approved in spite of refusals, or applied setting by setting: a drive that is gone or another one is left out.
    Forced,
}

/// Validate selected slots against the reviewed values before any preset
/// restoration. Skip legacy unbound rows, expired session targets and boot targets unavailable at boot.
/// `refused`: where a live request puts the settings whose drive is gone or was never chosen; without it one stops all.
fn storage_preflight(values: &mut Map<String, Value>, targets: &Value, review: StorageReview, mut refused: Option<&mut Vec<Value>>)
    -> Result<(StorageStamps, Vec<String>), String>
{
    let shadowed = tune::shadowed(values);
    let mut stamps = StorageStamps::new();
    let mut omitted = Vec::new();
    let mut gone = Vec::new();
    let mut stop = |key: &String, error: String| match refused.as_deref_mut() {
        Some(rows) => {
            rows.push(Refusal::new(Code::NotHere, error).tried(setting_word(&values[key])).to_row(key));
            gone.push(key.clone());
            Ok(())
        }
        None => Err(format!("{key}: {error}")),
    };
    for key in values.keys() {
        if shadowed.iter().any(|(k, _)| *k == key) { continue; }
        let Some(t) = tune::find(key).filter(|t| tune::bound_storage(t)) else {
            if key.starts_with("f2fs.") && tune::RETIRED_KEYS.contains(&key.as_str()) {
                omitted.push(key.clone());
            }
            continue;
        };
        let Some(expected) = targets[key].as_str() else {
            if review == StorageReview::Live {
                stop(key, "review and select the current storage target first".into())?;
                continue;
            }
            omitted.push(key.clone());
            continue;
        };
        let fs = tune::files(t);
        let matched = match fs.as_slice() {
            [path] => tune::storage_binding(t, path).and_then(|(target, instance, stamp)| {
                let observed = if review == StorageReview::Live { instance } else { target };
                (expected == observed && (review != StorageReview::Boot || observed.starts_with("device-v1:")))
                    .then_some((path.clone(), stamp))
            }),
            _ => None,
        };
        // A session-scoped target expires with its boot or mount by design: skip and report it like an
        // unbound row. A changed device-scoped target still stops the whole apply.
        let expired = review == StorageReview::Forced || (review == StorageReview::Preset && expected.starts_with("session-"));
        if let Some((path, stamp)) = matched {
            stamps.insert(path, stamp);
        } else if review == StorageReview::Boot || expired {
            omitted.push(key.clone());
        } else {
            stop(key, "storage target unavailable or changed; review the profile and select the intended device".into())?;
        }
    }
    for key in omitted.iter().chain(&gone) { values.remove(key); }
    Ok((stamps, omitted))
}

// PCIe functions often hardwire the legacy latency byte to 00. Do not leave a
// new restore obligation for a successful write that demonstrably did nothing.
// Keep every older original, ambiguous write and unavailable device.
fn forget_unchanged_latency(st: &mut State, written: &std::collections::HashSet<PathBuf>,
                            read: impl Fn(&Path) -> Option<String>) {
    if written.is_empty() { return; }
    let mut fresh = st.game.as_mut().map(|g| &mut g.fresh);
    st.baseline.retain(|(k, p, original)| {
        let unchanged = k == "pci.latency_timer" && original == "00" && written.contains(p)
          && read(p).as_deref() == Some("00");
        if let (true, Some(fresh)) = (unchanged, fresh.as_mut()) { fresh.remove(p); }
        !unchanged
    });
    if !st.baseline.iter().any(|(k, _, _)| k == "pci.latency_timer") {
        st.origins.remove("pci.latency_timer");
    }
}

/// What becomes of the settings that were written when one of them does not hold.
#[derive(Clone, Copy)]
enum Rule<'a> {
    /// They stay, the reply says what they read back as (the way back to the boot defaults).
    Stay,
    /// Each stands for itself: only it goes back, with the partners and the settings that need it.
    Each,
    /// All or none: the caller has the snapshot and takes everything back.
    Whole(&'a ReplaceSnapshot),
}

/// Writes `rows` in a safe order and reads them back. Returns a reply row for each and whether all of them hold.
/// `game`: the writes belong to the game layer (see GameLayer); any other apply made while a game runs
/// takes the files it writes out of that layer, so the game's end leaves them alone.
fn write_rows(st: &mut State, mut rows: Vec<Planned>, game: bool, rule: Rule, approved_storage: &StorageStamps) -> (Vec<Value>, bool) {
    let start = matches!(rule, Rule::Each).then(|| st.clone());
    arrange(&mut rows, &live_number);
    let mut b = Batch::new(st, game, rule, approved_storage);
    let mut first = true;
    for planned in &rows {
        if let Err(row) = b.still_possible(planned) {
            b.all_ok &= !failed(&row);
            b.results.push(row);
            continue;
        }
        if !std::mem::take(&mut first) { std::thread::sleep(tune::KNOB_GAP); }
        match b.target(planned) {
            Ok(target) => b.write_row(planned, target),
            Err(row) => { b.all_ok &= !failed(&row); b.results.push(row); }
        }
    }
    b.read_back();
    let Batch { mut results, all_ok, tried, tried_stamps, .. } = b;
    if let (Some(start), false) = (start, all_ok) { take_back(st, &start, &tried, &tried_stamps, &mut results); }
    (results, all_ok)
}

/// One run of `write_rows`. Each row goes through the same stages: what it is to be written to (`target`), its
/// originals saved (`record`), the daemons in the way stopped (`pause_daemons`), the writes (`write`), and what
/// follows from them (`write_row`). `read_back` judges all rows together at the end.
struct Batch<'a> {
    st: &'a mut State,
    game: bool,
    rule: Rule<'a>,
    approved_storage: &'a StorageStamps,
    results: Vec<Value>,
    all_ok: bool,
    /// (key, file, value right before the write) of everything that was tried, for Rule::Each.
    tried: Vec<(String, PathBuf, String)>,
    tried_stamps: StorageStamps,
    /// Files with a recorded original: IRQ and PCI rows look up hundreds of them under the tune lock.
    recorded: std::collections::HashSet<PathBuf>,
    /// Recorded path -> the file it names, each looked up once per request.
    real: std::collections::HashMap<PathBuf, Option<PathBuf>>,
    /// Read back once all rows are written.
    verify: Vec<Readback>,
    fresh_latency: std::collections::HashSet<PathBuf>,
}

/// Where a row is to be written.
struct Target {
    plan: Vec<(PathBuf, String)>,
    before: Option<String>,
    /// Label of the CCD being parked, taken while it is still resolvable.
    park_label: Option<String>,
}

/// A row on its way through the stages.
#[derive(Default)]
struct Progress {
    /// (file, value, its original was recorded for this row).
    todo: Vec<(PathBuf, String, bool)>,
    /// Files this row should hold its value in afterwards: written ones and those already at it.
    checks: Vec<(PathBuf, String)>,
    stamps: StorageStamps,
    written: usize,
    refused: usize,
    errs: Vec<Refusal>,
    /// Fresh files the row did not change after all: their record goes.
    unchanged: std::collections::HashSet<PathBuf>,
    /// IRQs the kernel places itself.
    held: Vec<PathBuf>,
    fw_owned: bool,
    powerd_note: Option<&'static str>,
    irq_note: Option<String>,
    irq_paused: bool,
}

impl<'a> Batch<'a> {
    fn new(st: &'a mut State, game: bool, rule: Rule<'a>, approved_storage: &'a StorageStamps) -> Self {
        let recorded = st.baseline.iter().map(|(_, p, _)| p.clone()).collect();
        Batch { st, game, rule, approved_storage, results: Vec::new(), all_ok: true, tried: Vec::new(), tried_stamps: StorageStamps::new(),
                recorded, real: Default::default(), verify: Vec::new(), fresh_latency: Default::default() }
    }

    fn replacement(&self) -> Option<&'a ReplaceSnapshot> { match self.rule { Rule::Whole(s) => Some(s), _ => None } }

    /// What an earlier row of this run can have changed for this one. Err: its reply row.
    fn still_possible(&self, planned: &Planned) -> Result<(), Value> {
        let key = planned.t.key;
        if centurion_helpers::scx::fair_key(key) && centurion_helpers::scx::active() {
            return Err(planned.refuse(Refusal::new(Code::Conflict, "fair-class setting refused while sched_ext is active or unknown").by("sched.ext")).to_row(key));
        }
        // The scheduler or governor it needs was refused a moment ago.
        match tunerisk::unmet(key, &|_| None, &|k| tune::find(k).and_then(tune::current)) {
            Some(need) => Err(waits_for(key, need)),
            None => Ok(()),
        }
    }

    /// The files of a row and what goes into each, as they are now. Err: its reply row.
    fn target(&self, planned: &Planned) -> Result<Target, Value> {
        let (t, v) = (planned.t, &planned.value);
        let (fs, before) = { let _pass = tune::read_pass(); (tune::files(t), tune::reading(t)) };
        if let Some(snapshot) = self.replacement().filter(|_| tune::scoped_storage(t)) {
            let expected = snapshot.targets.get(t.key);
            let actual = fs.iter().collect::<std::collections::BTreeSet<_>>();
            if !actual.into_iter().eq(expected.into_iter().flatten()) {
                return Err(planned.refuse("storage target set changed since replacement preflight".into()).to_row(t.key));
            }
        }
        // Went away since it was checked (a CPU taken offline by an earlier row).
        if fs.is_empty() { return Err(passed_over(t.key, &Refusal::new(Code::NotHere, "not available"))); }
        if let Some(why) = tune::held_by_firmware(t, v, &fs) { return Err(passed_over(t.key, &why)); }
        let park_label = (t.key == "cpu.ccd_park")
            .then(|| tune::options(t).into_iter().find(|(k, _)| k == v).map(|(_, l)| l)).flatten();
        let plan = tune::plan_with(t, v, fs)
            .map_err(|e| planned.refuse(Refusal::new(Code::Refused, e).by("centurion")).to_row(t.key))?;
        Ok(Target { plan, before, park_label })
    }

    fn write_row(&mut self, planned: &Planned, target: Target) {
        let (t, v) = (planned.t, &planned.value);
        let Target { plan, before, park_label } = target;
        let park_cpus: Vec<usize> = plan.iter().filter(|(_, d)| d == "0")
            .filter_map(|(f, _)| f.parent()?.file_name()?.to_str()?.strip_prefix("cpu")?.parse().ok()).collect();
        let mut row = Progress::default();
        let tried_n = self.tried.len();
        self.record(t, plan, &mut row, tried_n);
        self.pause_daemons(t, v, &mut row, tried_n);
        self.write(t, &mut row);
        self.forget_untouched(t, &mut row);
        if t.key == "cpu.ccd_park" && row.errs.is_empty() {
            if let Err(e) = tune::record_ccd_park(v, park_label.as_deref(), &park_cpus) { row.errs.push(format!("park record: {e}").into()); }
        }
        if tune::is_hotplug(t.key) {
            // Unpark / SMT on, or an offline write that failed: bring powerd back.
            match tune::powerd_resume() {
                Ok(true) => row.powerd_note = Some("nvidia-powerd restarted"),
                Ok(false) => {}
                Err(e) => row.errs.push(e.into()),
            }
        }
        if row.fw_owned && row.errs.is_empty() && row.written == 0 {
            // Not changeable on this machine: same as an absent feature, not a failure.
            self.results.push(passed_over(t.key, &Refusal::new(Code::NotHere, "firmware owns PCIe ASPM (FADT / _OSC); the policy cannot be changed from Linux")));
            return;
        }
        let written = row.written;
        self.reply(planned, before, row);
        if tune::is_hotplug(t.key) && written > 0 { std::thread::sleep(tune::HOTPLUG_SETTLE); tune::invalidate_topology(); }
    }

    /// Pass 1: read every original, record the fresh ones. They are
    /// persisted in ONE state save *before* any write, so a crash or kill
    /// mid-batch still leaves every touched file restorable — without
    /// re-serialising the whole state once per file (IRQ affinity and the
    /// PCI latency row touch 100+ files each).
    fn record(&mut self, t: &'static tune::Tunable, plan: Vec<(PathBuf, String)>, row: &mut Progress, tried_n: usize) {
        let mut prev_n = 0;
        // Recorded paths that are aliases (not canonical) and the canonical file they name. Rows recorded in this loop are
        // canonical already.
        let mut aliases: Option<std::collections::HashSet<PathBuf>> = None;
        // Numbered storage slots are looked up afresh each time: they can move to another drive.
        let pass = (!tune::scoped_storage(t)).then(tune::read_pass);
        for (f, data) in plan {
            if tune::scoped_storage(t) {
                match self.check_storage(t, &f, &mut aliases) {
                    Ok(stamp) => { row.stamps.insert(f.clone(), stamp); }
                    Err(e) => { row.errs.push(e.into()); continue; }
                }
            }
            let Some(orig) = tune::baseline_value(t, &f) else {
                if tune::best_effort(t) { row.refused += 1; } else { row.errs.push(format!("{}: unreadable", f.display()).into()); }
                continue;
            };
            if tune::scoped_storage(t) && tune::storage_stamp(t, &f).as_ref() != row.stamps.get(&f) {
                row.errs.push("storage identity changed during original read".into()); continue;
            }
            if tune::same_value(t, &orig, &data) {
                if !self.game && self.recorded.contains(&f) { self.st.wrote(&f, t.key, &data); }
                row.checks.push((f, data)); continue;
            }
            // The live value decided whether to write; the record holds what to go back to.
            let orig = if tune::scoped_storage(t) { orig } else { tune::original_value(t, &f).unwrap_or(orig) };
            if matches!(self.rule, Rule::Each) { self.tried.push((t.key.to_owned(), f.clone(), orig.clone())); }
            let fresh = !self.recorded.contains(&f);
            if fresh {
                if self.st.baseline.len() >= MAX_BASELINE { row.errs.push("baseline full".into()); break; }
                self.recorded.insert(f.clone());
                self.st.baseline.push((t.key.to_owned(), f.clone(), orig));
                if let Some(stamp) = row.stamps.get(&f) { self.st.storage_stamps.insert(f.clone(), stamp.clone()); }
                self.st.origins.entry(t.key.to_owned()).or_insert_with(|| origin_of(t.key).to_owned());
                if let (true, Some(g)) = (self.game, self.st.game.as_mut()) { g.fresh.insert(f.clone()); }
            } else if let (true, Some(g)) = (self.game, self.st.game.as_mut()) {
                // Changed by an earlier layer: remember what it held, the game's end writes that back.
                if !g.fresh.contains(&f) && !g.prev.iter().any(|(_, q, _)| *q == f) {
                    g.prev.push((t.key.to_owned(), f.clone(), orig));
                    prev_n += 1;
                }
            }
            row.todo.push((f, data, fresh));
        }
        drop(pass);
        let fresh_n = row.todo.iter().filter(|x| x.2).count();
        if fresh_n == 0 && prev_n == 0 { return; }
        if let Err(e) = self.st.save() {
            self.st.baseline.truncate(self.st.baseline.len() - fresh_n);
            for (f, _, fresh) in &row.todo { if *fresh { self.recorded.remove(f); } }
            if let Some(g) = self.st.game.as_mut() {
                for (f, _, fresh) in &row.todo { if *fresh { g.fresh.remove(f); } }
                g.prev.truncate(g.prev.len() - prev_n);
            }
            row.errs.push(Refusal::new(Code::Refused, format!("state not saved, writes skipped: {e}")).by("centurion"));
            row.todo.clear();
            self.tried.truncate(tried_n);
        }
    }

    /// The identity of a storage file, when it is still the one that was approved, checked and recorded.
    fn check_storage(&mut self, t: &tune::Tunable, f: &Path, aliases: &mut Option<std::collections::HashSet<PathBuf>>) -> Result<Value, &'static str> {
        let stamp = tune::storage_stamp(t, f).ok_or("storage target identity unavailable")?;
        if tune::bound_storage(t) && self.approved_storage.get(f) != Some(&stamp) { return Err("storage target changed after approval"); }
        if let Some(snapshot) = self.replacement() {
            if snapshot.stamps.get(f) != Some(&stamp) || !snapshot.targets.get(t.key).is_some_and(|paths| paths.contains(f)) {
                return Err("replacement storage target differs from preflight");
            }
        }
        let aliases = aliases.get_or_insert_with(|| self.st.baseline.iter()
            .filter_map(|(_, p, _)| self.real.entry(p.clone()).or_insert_with(|| p.canonicalize().ok()).clone().filter(|c| c != p)).collect());
        if aliases.contains(f) { return Err("legacy alias overlaps a current storage target; original preserved"); }
        if self.recorded.contains(f) && self.st.storage_stamps.get(f) != Some(&stamp) {
            return Err("saved storage identity does not match; original preserved");
        }
        Ok(stamp)
    }

    fn pause_daemons(&mut self, t: &tune::Tunable, v: &str, row: &mut Progress, tried_n: usize) {
        // nvidia-powerd must be gone before any CPU goes offline (see tune::powerd_pause).
        if row.todo.iter().any(|(_, d, _)| tune::offlines_cpus(t.key, d)) {
            match tune::powerd_pause() {
                Ok(true) => row.powerd_note = Some("nvidia-powerd stopped while CPUs are offline"),
                Ok(false) => {}
                Err(e) => {
                    row.errs.push(format!("{e}; CPUs left online").into());
                    row.unchanged.extend(row.todo.drain(..).filter(|x| x.2).map(|x| x.0));
                    self.tried.truncate(tried_n);
                }
            }
        }
        // irqbalance would rewrite the affinity within seconds (see tune::irqbalance_pause). It is not started
        // again for "all": other per-device IRQ pins might still be active.
        if (t.key == "irq.affinity" || t.key.starts_with("irq.")) && !row.todo.is_empty() && v != "all" {
            match tune::irqbalance_pause() {
                Ok(true) => {
                    row.irq_paused = true;
                    row.irq_note = Some("irqbalance stopped (it would undo this); restore starts it again".into());
                }
                Ok(false) => {}
                Err(e) => row.irq_note = Some(e),
            }
        }
    }

    /// Pass 2: write. Failure (including timeout) does not establish that
    /// the kernel left the original untouched. Keep those originals for recovery.
    fn write(&mut self, t: &'static tune::Tunable, row: &mut Progress) {
        for (f, data, fresh) in std::mem::take(&mut row.todo) {
            let result = if tune::scoped_storage(t) {
                // A dynamic slot may have moved since planning. Never silently
                // follow its new device or apply to a target no longer in the row.
                if !tune::files(t).contains(&f) { Err("storage slot changed before write".into()) }
                else { row.stamps.get(&f).ok_or_else(|| Refusal::from("storage stamp missing"))
                    .and_then(|stamp| tune::try_write_scoped_storage(t, &f, &data, stamp)) }
            } else { tune::try_write_value(t, &f, &data) };
            match result {
                Ok(()) => {
                    row.written += 1;
                    if fresh && t.key == "pci.latency_timer" { self.fresh_latency.insert(f.clone()); }
                    row.checks.push((f.clone(), data.clone()));
                    if !self.game {
                        self.st.wrote(&f, t.key, &data);
                        if let Some(g) = self.st.game.as_mut() { g.fresh.remove(&f); g.prev.retain(|(_, q, _)| *q != f); }
                    }
                }
                Err(e) => {
                    // A timed-out or rejected operation can have side effects.
                    // Do not remove the saved original on an ambiguous failure.
                    if tune::firmware_owned(t, &e.error) { row.fw_owned = true; }
                    else if tune::irq_held(&f, &e.error) {
                        if fresh { row.unchanged.insert(f.clone()); }
                        row.held.push(f);
                    }
                    else if tune::best_effort(t) { row.refused += 1; } else { row.errs.push(e); }
                }
            }
        }
    }

    /// Drops the records of files that were not changed after all, and starts irqbalance again when nothing is left to undo.
    fn forget_untouched(&mut self, t: &tune::Tunable, row: &mut Progress) {
        if !row.unchanged.is_empty() {
            self.st.baseline.retain(|(k, q, _)| !(k == t.key && row.unchanged.contains(q)));
            if let Some(g) = self.st.game.as_mut() { for f in &row.unchanged { g.fresh.remove(f); } }
            for f in &row.unchanged { self.recorded.remove(f); }
        }
        if !row.held.is_empty() { tune::remember_held_irqs(&row.held); }
        // Nothing was changed after all: no restore will ever start irqbalance again.
        if row.irq_paused && !self.st.baseline.iter().any(|(k, _, _)| k.starts_with("irq.")) {
            row.irq_note = Some(match tune::irqbalance_resume() {
                Ok(_) => "no IRQ could be changed; irqbalance started again".into(),
                Err(e) => e,
            });
        }
    }

    /// The reply row, and what is to be read back for it.
    fn reply(&mut self, planned: &Planned, before: Option<String>, row: Progress) {
        let (t, v) = (planned.t, &planned.value);
        let Progress { checks, mut stamps, written, refused, mut errs, held, powerd_note, irq_note, .. } = row;
        let mut r = json!({"key": t.key, "value": v, "written": written, "before": before, "old": before, "ok": true});
        if refused > 0 { r["refused"] = json!(refused); }
        if !held.is_empty() { r["kept_by_kernel"] = json!(held.len()); }
        if let Some(n) = powerd_note { r["note"] = json!(n); }
        if let Some(n) = irq_note { r["note"] = json!(match r["note"].as_str() { Some(p) => format!("{p}; {n}"), None => n }); }
        if let Some(asked) = &planned.asked {
            explain(&mut r, &Refusal::new(Code::Rounded, "").tried(asked.as_str()).now(Some(v.clone())));
        }
        if !errs.is_empty() {
            self.all_ok = false;
            let text = errs.iter().take(4).map(|e| e.error.as_str()).collect::<Vec<_>>().join("; ");
            let mut why = planned.refuse(errs.swap_remove(0));
            why.error = text;
            explain(&mut r, &why);
        }
        // Best-effort rows already report what the kernel refused; PCIe hardwires the latency byte etc.
        if !tune::best_effort(t) {
            r["readback_expected"] = json!(checks.len());
            r["readback_matched"] = json!(0);
            r["readback_missing"] = json!(0);
            r["mismatch_count"] = json!(0);
            self.verify.extend(checks.into_iter().map(|(f, d)| {
                let stamp = stamps.get(&f).cloned();
                Readback { row: self.results.len(), tunable: t, path: f, expected: d, stamp }
            }));
        }
        self.tried_stamps.append(&mut stamps);
        self.results.push(r);
    }

    /// A successful write() is not proof the value is in effect: the kernel may clamp it, and firmware or
    /// another tool may change it right after (the EC re-programs limits on a power-profile write). Read every
    /// file back once, after a short settle.
    /// A later row may deliberately overwrite a file an earlier one wrote (per-CCD rows follow the global
    /// row): only the last row to write a file is judged by what it reads back.
    fn read_back(&mut self) {
        let Batch { st, rule, results, all_ok, verify, fresh_latency, .. } = self;
        let verify = last_writes(verify, results);
        if verify.is_empty() && fresh_latency.is_empty() { return; }
        std::thread::sleep(VERIFY_SETTLE);
        if !fresh_latency.is_empty() {
            if let Some(t) = tune::find("pci.latency_timer") {
                forget_unchanged_latency(st, fresh_latency, |p| tune::baseline_value(t, p));
            }
        }
        let mut bad: std::collections::BTreeMap<usize, Vec<String>> = std::collections::BTreeMap::new();
        let mut pass = None;
        for check in verify {
            // The identity of a storage target is looked up afresh for every file.
            pass = if tune::scoped_storage(check.tunable) { None } else { pass.or_else(|| Some(tune::read_pass())) };
            let (holds, mismatch) = judge(check, &mut results[check.row], *rule);
            *all_ok &= holds;
            if let Some(m) = mismatch { bad.entry(check.row).or_default().push(m); }
        }
        for (i, mut m) in bad {
            results[i]["mismatch_count"] = json!(m.len());
            m.truncate(4);
            results[i]["mismatch"] = json!(m);
        }
    }
}

/// Compares one file with what was written to it and says so in its reply row `r`. Returns whether the run may
/// still count as whole, and the text of a mismatch.
fn judge(check: &Readback, r: &mut Value, rule: Rule) -> (bool, Option<String>) {
    let Readback { tunable: t, path: f, expected: data, stamp, .. } = check;
    let strict = tune::scoped_storage(t) || t.key == "sched.ext";
    let Some(live) = checked_readback(t, f, stamp.as_ref()) else {
        r["readback_missing"] = json!(r["readback_missing"].as_u64().unwrap_or(0) + 1);
        // A CPU that a later row took offline took its files along.
        let gone = matches!(rule, Rule::Each) && !f.exists();
        let fails = strict || !matches!(rule, Rule::Stay) && !gone;
        if fails && r["ok"] == true {
            explain(r, &Refusal::new(Code::NotKept, format!("{}: could not be read back", f.display())).tried(r["value"].as_str().unwrap_or("")));
        }
        return (!fails, None);
    };
    let capped = t.key == "cpu.min_freq" && tune::nonlinear_capped(f, data, &live);
    if capped { r["capped_policies"] = json!(r["capped_policies"].as_u64().unwrap_or(0) + 1); }
    let says = if capped || tune::boost_capped(f, data, &live) { None } else { tune::outcome(t, data, &live) };
    match says {
        Some(mut why) if !why.code.stands() => {
            let fails = strict || !matches!(rule, Rule::Stay);
            if fails {
                // In the row's own terms, which are not always the file's.
                why.tried = r["value"].as_str().map(str::to_owned);
                why.now = tune::reading(t).or(why.now.take());
                if r["ok"] == true { explain(r, &why); }
            }
            (!fails, Some(format!("{}: set {data}, reads {live}", f.display())))
        }
        says => {
            r["readback_matched"] = json!(r["readback_matched"].as_u64().unwrap_or(0) + 1);
            // The number as it was typed is already there when the rounding was known before.
            if let Some(why) = says.filter(|_| r["ok"] == true && r.get("code").is_none()) { explain(r, &why); }
            (true, None)
        }
    }
}

/// Adds the outcome to a reply row that has more to say than the outcome alone.
fn explain(row: &mut Value, why: &Refusal) {
    let more = why.to_row("");
    let (Some(row), Value::Object(more)) = (row.as_object_mut(), more) else { return };
    row.extend(more.into_iter().filter(|(k, _)| k != "key"));
}

/// The keys that go back with each failed one: the partners it has to agree with and the settings that worked only while
/// it had its new value. `among`: what was written. Returns (key, the failed one it goes with).
fn goes_back(failed: &[&str], among: &[&'static str]) -> Vec<(&'static str, String)> {
    let mut out: Vec<(&'static str, String)> = Vec::new();
    for key in failed {
        let Some(own) = tune::find(key).map(|t| t.key) else { continue };
        let mut group = tunerisk::group(own, &|k| among.contains(&k));
        for need in tunerisk::DEPENDS.iter().filter(|n| n.on == own || tune::narrower(n.on).any(|k| k == own)) {
            group.extend(need.keys.iter().copied().filter(|k| among.contains(k)));
        }
        for k in group { if !out.iter().any(|(x, _)| *x == k) && (k == own || !failed.contains(&k)) { out.push((k, own.to_owned())); } }
    }
    out
}

/// Marks a row whose value was written and went back. `by`: the setting that failed.
fn mark_reverted(row: &mut Value, by: &str, group: &[&str]) {
    let key = row["key"].as_str().unwrap_or("").to_owned();
    let now = tune::find(&key).and_then(tune::reading);
    if row["ok"] == true {
        // Not what the kernel made of it: that value is gone.
        if let Some(o) = row.as_object_mut() { for k in ["code", "tried", "now"] { o.remove(k); } }
        let tried = setting_word(&row["value"]);
        explain(row, &Refusal::new(Code::RevertedWith, format!("went back together with {by}")).tried(tried).by(by));
    }
    if group.len() > 1 { row["group"] = json!(group); }
    // `now` is the value after going back; this is what stood there instead of the new one.
    if row["code"] == Code::NotKept.as_str() { row["read"] = row["now"].clone(); }
    row["reverted"] = json!(row["written"].as_u64().unwrap_or(0) > 0);
    row["now"] = json!(now);
    row["after"] = json!(now);
}

/// Rule::Each: every setting that did not hold gets the value it had before this request, and so do those that belong to
/// it. All the others stay, also in a file that one of these wrote as well.
fn take_back(st: &mut State, start: &State, tried: &[(String, PathBuf, String)], stamps: &StorageStamps, results: &mut [Value]) {
    let bad: Vec<String> = results.iter().filter(|r| failed(r)).filter_map(|r| r["key"].as_str().map(str::to_owned)).collect();
    let bad: Vec<&str> = bad.iter().map(String::as_str).collect();
    let written: Vec<&'static str> = results.iter().filter(|r| in_place(r)).filter_map(|r| tune::find(r["key"].as_str()?).map(|t| t.key)).collect();
    let back = goes_back(&bad, &written);
    let of = |key: &str| back.iter().any(|(k, _)| *k == key);
    let files: Vec<(String, PathBuf, String)> = tried.iter().filter(|(k, _, _)| of(k)).cloned().collect();
    // What each file goes back to: what the last setting that stays had made of it, or else what it held before the request.
    // `tried` has the value from before each write, so that is the one on record with the write after it.
    let mut moved: Vec<(String, PathBuf, String)> = Vec::new();
    for (_, p, _) in &files {
        if moved.iter().any(|(_, q, _)| q == p) { continue; }
        let on_file: Vec<_> = tried.iter().filter(|(_, q, _)| q == p).collect();
        let next = on_file.iter().rposition(|(k, _, _)| !of(k)).map_or(0, |i| i + 1);
        if let Some(&back) = on_file.get(next) { moved.push(back.clone()); }
    }
    // A file the kernel refused still has its value: writing it again would fail again.
    moved.retain(|(k, p, v)| tune::find(k).map_or(true, |t| moves(t, p, v)));
    let report = write_back(&moved, stamps);
    let stuck: Vec<&(String, PathBuf, String)> = moved.iter().zip(&report.evidence).filter(|(_, e)| !e.settled()).map(|(m, _)| m).collect();
    for (_, p, _) in &files {
        if stuck.iter().any(|(_, q, _)| q == p) { continue; }  // its original stays on record
        if let Some((stays, _, _)) = tried.iter().find(|(k, q, _)| q == p && !of(k)) {
            // Still changed: the original stays on record, as the remaining setting's.
            if !start.has(p) { if let Some(row) = st.baseline.iter_mut().find(|(_, q, _)| q == p) { row.0 = stays.clone(); } }
            if let Some(now) = st.writes.remove(p) {
                let mut w: Vec<_> = start.writes.get(p).into_iter().flatten().filter(|(k, _)| of(k)).cloned().collect();
                w.extend(now.into_iter().filter(|(k, _)| !of(k)));
                st.writes.insert(p.clone(), w);
            }
            continue;
        }
        if !start.has(p) { st.baseline.retain(|(_, q, _)| q != p); }
        if let (Some(g), Some(was)) = (st.game.as_mut(), start.game.as_ref()) {
            if was.fresh.contains(p) { g.fresh.insert(p.clone()); } else { g.fresh.remove(p); }
            g.prev.retain(|(_, q, _)| q != p);
            g.prev.extend(was.prev.iter().filter(|(_, q, _)| q == p).cloned());
        }
        match start.writes.get(p) { Some(w) => { st.writes.insert(p.clone(), w.clone()); } None => { st.writes.remove(p); } }
    }
    if files.iter().any(|(k, _, _)| k.starts_with("irq.")) && !st.baseline.iter().any(|(k, _, _)| k.starts_with("irq.")) { let _ = tune::irqbalance_resume(); }
    for row in results.iter_mut() {
        let key = row["key"].as_str().unwrap_or("").to_owned();
        let Some((_, by)) = back.iter().find(|(k, _)| *k == key) else { continue };
        let group: Vec<&str> = back.iter().filter(|(_, b)| b == by).map(|(k, _)| *k).collect();
        mark_reverted(row, by, &group);
        if let Some((by, _, old)) = stuck.iter().find(|(_, p, _)| files.iter().any(|(k, q, _)| *k == key && q == p)) {
            let tried = setting_word(&row["value"]);
            let why = report.errors.iter().find(|e| e["key"] == by.as_str()).and_then(|e| e["error"].as_str()).unwrap_or("could not be written back");
            explain(row, &Refusal::new(Code::RestoreFailed, why).tried(tried).now(tune::reading(tune::find(&key).expect("known key"))).old(Some(old.clone())));
            row["reverted"] = json!(false);
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum RestoreEvidence {
    Failed, Deferred, PolicySkipped, WrittenUnknown, Mismatch, Matched,
    /// Deferred because the PCI device sleeps, which can last for hours.
    Asleep,
    /// The target went away for good (tune::target_gone): nothing is left to restore.
    Gone,
}
impl RestoreEvidence {
    /// The original need not be kept any longer.
    fn settled(self) -> bool { matches!(self, Self::Matched | Self::Gone) }
    /// The end of a game need not wait for it. A sleeping device keeps its original in the baseline for the next restore.
    fn ends_game(self) -> bool { self.settled() || self == Self::Asleep }
}
fn restore_receipts(items: &[(String, PathBuf, String)], evidence: &[RestoreEvidence]) -> Vec<Value> {
    let mut rows: std::collections::BTreeMap<&str, [usize; 6]> = std::collections::BTreeMap::new();
    for ((key, _, _), result) in items.iter().zip(evidence.iter()).filter(|(_, e)| **e != RestoreEvidence::Gone) {
        let c = rows.entry(key).or_default();
        c[match result {
            RestoreEvidence::Failed => 0, RestoreEvidence::Deferred | RestoreEvidence::Asleep => 1, RestoreEvidence::PolicySkipped => 2,
            RestoreEvidence::WrittenUnknown => 3, RestoreEvidence::Mismatch => 4, RestoreEvidence::Matched | RestoreEvidence::Gone => 5,
        }] += 1;
    }
    rows.into_iter().map(|(key, c)| {
        let expected: usize = c.iter().sum();
        json!({"key":key,"ok":c[5]==expected,"written":c[3]+c[4]+c[5],"restored":c[5],
            "refused":c[0]+c[1]+c[2],"deferred":c[1]+c[2],"policy_skipped":c[2],
            "readback_expected":expected,"readback_matched":c[5],"readback_missing":c[0]+c[1]+c[2]+c[3],"mismatch_count":c[4]})
    }).collect()
}

/// Writes `items` (key, file, value) back. Hot-plug knobs first (CPUs must be online
/// before their cpufreq/cpuidle files accept writes), then the rest in the given
/// order (first-write order: pstate mode before governor/EPP).
fn write_back(items: &[(String, PathBuf, String)], stamps: &StorageStamps) -> RestoreReport {
    let mut order: Vec<usize> = (0..items.len()).collect();
    // Pairs and settings that need another one: the opposite way round from an apply.
    let mut keys: Vec<&'static tune::Tunable> = Vec::new();
    for (key, _, _) in items { if let Some(t) = tune::find(key).filter(|t| !keys.iter().any(|k| k.key == t.key)) { keys.push(t); } }
    let want = |k: &str| items.iter().find(|(key, _, _)| key == k)?.2.parse().ok();
    tunerisk::write_order(&mut keys, &want, &live_number, true);
    let mut place = std::collections::HashMap::new();
    for (i, t) in keys.iter().enumerate() { place.insert(t.key, i); }
    order.sort_by_key(|&i| (!tune::is_hotplug(&items[i].0), place.get(items[i].0.as_str()).copied().unwrap_or(usize::MAX), i));
    let mut errs = Vec::new();
    let mut evidence = vec![RestoreEvidence::Failed; items.len()];
    let mut hotplug_done = false;
    let wireless = tune::wireless_lock();
    let mut again = vec![false; items.len()];
    let mut next = 0;
    while let Some(&i) = order.get(next) {
        next += 1;
        let (key, f, orig) = &items[i];
        // A scheduler or governor that this very batch brings back brings its files along: look a second time at the end.
        if tune::target_gone(f) {
            if again[i] { evidence[i] = RestoreEvidence::Gone; } else { again[i] = true; order.push(i); }
            continue;
        }
        // Master switch outranks restore, but do not discard an original that
        // has not been restored. It can be retried after the switch is off.
        if let Some(w) = &wireless {
            if tune::wireless_pm_blocks(key, orig) || w.iter().any(|d| f.starts_with(d.join("power")) || f.starts_with(d.join("link"))) {
                evidence[i] = RestoreEvidence::PolicySkipped; continue;
            }
        }
        // CPUs come back first: give them time before their cpufreq files are written.
        if !hotplug_done && !tune::is_hotplug(key) {
            hotplug_done = true;
            if order.first().is_some_and(|&j| tune::is_hotplug(&items[j].0)) {
                std::thread::sleep(tune::HOTPLUG_SETTLE);
                tune::invalidate_topology();
            }
        }
        // Restoring an "off"/"0" original takes CPUs offline too.
        if tune::offlines_cpus(key, orig) {
            if let Err(e) = tune::powerd_pause() { errs.push(json!({"key": key, "error": e})); continue; }
        }
        let res = match tune::find(key) {
            Some(t) if tune::scoped_storage(t) => stamps.get(f).ok_or_else(|| "saved storage identity unavailable; restore refused".to_owned())
                .and_then(|stamp| tune::write_scoped_storage(t, f, orig, stamp)),
            Some(t) => tune::write_value(t, f, orig),
            None => Err("unknown restore key".into()),
        };
        match res {
            Ok(()) => evidence[i] = RestoreEvidence::WrittenUnknown,
            Err(_) if tune::find(key).is_some_and(|t| tune::restore_moot(t, f)) => evidence[i] = RestoreEvidence::WrittenUnknown,
            Err(_) if !f.exists() => {
                errs.push(json!({"key": key, "error": "restore target no longer available"}));
            }
            // A previously writable PCI function may now be suspended. Never
            // wake it just to restore; keep the original for a later retry.
            Err(e) if matches!(tune::find(key).map(|t| &t.target), Some(tune::Target::PciLatency)) && e.contains("skipped (GPU tree or suspended device)") => { evidence[i] = RestoreEvidence::Asleep; }
            // Best-effort rows (IRQs, PCI/USB devices): not an error, but the
            // original stays recorded for the next restore instead of being lost.
            // Unless the kernel refuses a knob that already holds its original (a managed IRQ never moved):
            // nothing is left to restore, and deferring it would keep a stale game record alive forever. The same for any
            // other row whose write was refused in the first place: one such row would block every later preset.
            Err(_) if tune::find(key).is_some_and(|t| !tune::scoped_storage(t) && tune::baseline_value(t, f).is_some_and(|live| tune::same_value(t, &live, orig))) => { evidence[i] = RestoreEvidence::WrittenUnknown; }
            Err(_) if tune::find(key).is_some_and(tune::best_effort) => { evidence[i] = RestoreEvidence::Deferred; }
            Err(e) => { errs.push(json!({"key": key, "error": e})); }
        }
    }
    if let Err(e) = tune::powerd_resume() { errs.push(json!({"key": "nvidia-powerd", "error": e})); }
    // Verify after the entire batch, including any later rows which may reset
    // earlier ones. A successful write syscall is not sufficient evidence.
    if evidence.contains(&RestoreEvidence::WrittenUnknown) {
        std::thread::sleep(VERIFY_SETTLE);
        for (i, (key, f, orig)) in items.iter().enumerate() {
            if evidence[i] != RestoreEvidence::WrittenUnknown { continue; }
            let mut detail = None;
            if let Some(t) = tune::find(key) {
                if let Some(live) = checked_readback(t, f, stamps.get(f)) {
                    evidence[i] = if tune::same_value(t, &live, orig)
                        || (t.key == "cpu.min_freq" && tune::nonlinear_capped(f, orig, &live))
                        || tune::boost_capped(f, orig, &live)
                        || tune::restore_moot(t, f) { RestoreEvidence::Matched } else {
                            if key == "cpu.min_freq" {
                                detail = Some(format!("restore requested {orig} kHz, reads {live} kHz; check the policy maximum"));
                            }
                            RestoreEvidence::Mismatch
                        };
                } else if tune::target_gone(f) || tune::left_with_choice(f) {
                    // Written back, then gone, for example with the scheduler or governor that was restored after it.
                    evidence[i] = RestoreEvidence::Matched;
                }
            }
            if evidence[i] != RestoreEvidence::Matched { errs.push(json!({"key":key,"error":detail.as_deref().unwrap_or("restore readback missing or different")})); }
        }
    }
    // The daemon comes back with the affinity it would have fought (only if we stopped it).
    // irqbalance resume belongs after state.baseline has dropped the last pinned IRQ entry.
    // Restarting here would race a still-active per-device pin.
    let mut report = RestoreReport::new(items, evidence, errs);
    // A deferral is deliberately not a hard write error. Supply the exact PCI
    // function without opening config space or waking the device for diagnostics.
    for row in &mut report.per_key {
        if row["key"] != "pci.latency_timer" || row["deferred"] == 0 { continue; }
        let devices: Vec<Value> = items.iter().zip(&report.evidence).filter_map(|((k, f, _), result)| {
            if k != "pci.latency_timer" || !matches!(result, RestoreEvidence::Deferred | RestoreEvidence::Asleep) { return None; }
            let dev = f.parent()?;
            let id = dev.file_name()?.to_str()?;
            if !dev.starts_with("/sys/devices") || id.len() != 12 ||
                !id.bytes().all(|b| b.is_ascii_hexdigit() || b == b':' || b == b'.') { return None; }
            let status = std::fs::read_to_string(dev.join("power/runtime_status")).unwrap_or_default();
            let audio = std::fs::read_to_string(dev.join("class")).is_ok_and(|v| v.starts_with("0x0403"));
            Some(json!({"pci":id, "runtime":status.trim(), "audio":audio}))
        }).take(16).collect();
        if !devices.is_empty() { row["deferred_devices"] = Value::Array(devices); }
    }
    report
}

/// Evidence stays in request order even when hotplug rows are written first.
/// Only a matched readback allows us to forget an original.
struct RestoreReport {
    evidence: Vec<RestoreEvidence>,
    errors: Vec<Value>,
    per_key: Vec<Value>,
    /// Keys with a target that went away for good; such targets are not counted in `per_key`.
    gone: std::collections::BTreeSet<String>,
}

impl RestoreReport {
    fn new(items: &[(String, PathBuf, String)], evidence: Vec<RestoreEvidence>, errors: Vec<Value>) -> Self {
        debug_assert_eq!(items.len(), evidence.len());
        let per_key = restore_receipts(items, &evidence);
        let gone = items.iter().zip(&evidence).filter(|(_, e)| **e == RestoreEvidence::Gone).map(|((k, _, _), _)| k.clone()).collect();
        Self { evidence, errors, per_key, gone }
    }

    fn settled(&self) -> bool {
        self.evidence.iter().all(|e| e.settled())
    }

    fn into_json(self) -> Value {
        let restored = self.evidence.iter().filter(|&&e| e == RestoreEvidence::Matched).count();
        let asleep = self.evidence.iter().filter(|&&e| e == RestoreEvidence::Asleep).count();
        let deferred = asleep + self.evidence.iter().filter(|e| matches!(e, RestoreEvidence::Deferred | RestoreEvidence::PolicySkipped)).count();
        let mut reply = json!({"restored": restored, "errors": self.errors, "per_key": self.per_key});
        if deferred > 0 { reply["deferred"] = json!(deferred); }
        if asleep > 0 { reply["asleep"] = json!(asleep); }
        if !self.gone.is_empty() { reply["gone"] = json!(self.gone); }
        reply
    }
}

impl State {
    // A game's earlier-layer values follow the fresh originals in the batch.
    // A match in that suffix must never remove an earlier layer's baseline.
    fn forget_restored(&mut self, indices: &[usize], report: &RestoreReport) {
        let mut remove = vec![false; self.baseline.len()];
        for (&i, result) in indices.iter().zip(&report.evidence) {
            remove[i] = result.settled();
        }
        if let Some(game) = &mut self.game {
            let paths: std::collections::HashSet<_> = indices.iter().filter(|&&i| remove[i])
                .map(|&i| &self.baseline[i].1).collect();
            game.fresh.retain(|p| !paths.contains(p));
            game.prev.retain(|(_, p, _)| !paths.contains(p));
        }
        let mut flags = remove.into_iter();
        self.baseline.retain(|_| !flags.next().unwrap_or(false));
        let left: std::collections::HashSet<&Path> = self.baseline.iter().map(|(_, p, _)| p.as_path()).collect();
        self.writes.retain(|p, _| left.contains(p.as_path()));
    }

    fn restore_batch(&mut self, items: &[(String, PathBuf, String)], indices: &[usize], teardown: bool) -> RestoreReport {
        let read = |k: &str| json!(tune::find(k).and_then(tune::reading));
        let mut was = Map::new();
        for (k, _, _) in items { if !was.contains_key(k) { was.insert(k.clone(), read(k)); } }
        let mut report = write_back(items, &self.storage_stamps);
        for row in &mut report.per_key {
            let Some(k) = row["key"].as_str().map(str::to_owned) else { continue };
            row["before"] = was[&k].clone();
            row["after"] = read(&k);
        }
        if teardown {
            if let Err(e) = centurion_helpers::isolate::teardown() {
                report.errors.push(json!({"key": "game partition", "error": e}));
            }
        }
        self.forget_restored(indices, &report);
        // Resume only after the last pinned IRQ entry is gone.
        if !self.baseline.iter().any(|(k, _, _)| k.starts_with("irq.")) {
            if let Err(e) = tune::irqbalance_resume() {
                report.errors.push(json!({"key": "irqbalance", "error": e}));
            }
        }
        report
    }
}

/// Writes saved originals back (all of them, or only the knobs in `only`). A file that a setting outside `only`
/// wrote as well gets that setting's value and keeps its original.
fn restore_entries(st: &mut State, only: Option<&[String]>) -> Value {
    let selected = |k: &str| only.map_or(true, |o| o.iter().any(|x| x == k) || (k == "sched.ext" && o.iter().any(|x| x == "sched.ext_mode")));
    let (mut idx, mut items, mut held) = (Vec::new(), Vec::new(), Vec::new());
    for (i, (key, path, original)) in st.baseline.iter().enumerate() {
        let writers = st.writes.get(path).map_or(&[][..], Vec::as_slice);
        if !selected(key) && !writers.iter().any(|(k, _)| selected(k)) { continue; }
        let left: Vec<(String, String)> = writers.iter().filter(|(k, _)| only.is_some() && !selected(k)).cloned().collect();
        if left.is_empty() {
            idx.push(i);
            items.push((key.clone(), path.clone(), original.clone()));
        } else {
            held.push((path.clone(), left));
        }
    }
    // Behind the originals, like a game's earlier layer: never removed from the baseline (forget_restored).
    let first_held = items.len();
    items.extend(held.iter().filter_map(|(path, left)| left.last().map(|(k, v)| (k.clone(), path.clone(), v.clone()))));
    // Entries whose original could not be written back stay in the baseline:
    // dropping them would lose the only record of the original value while the
    // knob is still changed. A later restore (GUI, POST, service stop) retries.
    let report = st.restore_batch(&items, &idx, only.is_none());
    for (n, (path, left)) in held.into_iter().enumerate() {
        if !report.evidence.get(first_held + n).is_some_and(|e| e.settled()) { continue; }
        // The record is now the remaining setting's.
        if let Some(row) = st.baseline.iter_mut().find(|(k, p, _)| *p == path && selected(k)) {
            if let Some((k, _)) = left.last() { row.0 = k.clone(); }
        }
        st.writes.insert(path, left);
    }
    // A full restore ends game mode even if some originals could not be
    // written back (those stay recorded for the next restore attempt).
    if only.is_none() { st.sessions.clear(); st.game = None; }
    // An empty baseline is not the end of a game: its requests may all have matched the live values, or a
    // keyed restore took the last row. Only the last POST, stale-game recovery or a full restore end it.
    if st.baseline.is_empty() && st.sessions.is_empty() && st.game.is_none() { st.preset = None; st.partial.clear(); st.source = None; }
    report.into_json()
}

impl GameLayer {
    fn retain_pending(&mut self, items: Vec<(String, PathBuf, String)>, fresh_count: usize, report: &RestoreReport) {
        self.fresh.clear();
        self.prev.clear();
        for (i, row) in items.into_iter().enumerate() {
            if report.evidence.get(i).is_some_and(|e| e.ends_game()) { continue; }
            if i < fresh_count { self.fresh.insert(row.1); } else { self.prev.push(row); }
        }
    }
}

/// The last game session is gone: unwind the game layer only. Files game mode was the first to touch go
/// back to their original; files an earlier layer (boot preset, manual Apply, scene preset) had already
/// set go back to that layer's value and keep their recorded original. Everything else stays as it is.
fn end_game(st: &mut State) -> Value {
    // State written by an older helper has no layer record: the old full restore.
    let Some(mut g) = st.game.take() else { return restore_entries(st, None) };
    let fresh_idx: Vec<usize> = (0..st.baseline.len()).filter(|&i| g.fresh.contains(&st.baseline[i].1)).collect();
    let mut items: Vec<(String, PathBuf, String)> = fresh_idx.iter().map(|&i| st.baseline[i].clone()).collect();
    let recorded: std::collections::HashSet<_> = st.baseline.iter().map(|(_, p, _)| p).collect();
    items.extend(g.prev.iter().filter(|(_, f, _)| recorded.contains(f)).cloned());
    let report = if g.scene_only && items.is_empty() {
        // No tuning to unwind. Do not touch a partition or services we never started.
        RestoreReport::new(&[], vec![], vec![])
    } else {
        st.restore_batch(&items, &fresh_idx, true)
    };
    st.sessions.clear();
    st.preset = g.preset.clone();
    st.partial = g.partial.clone();
    st.source = g.source.clone();
    if st.baseline.is_empty() { st.preset = None; st.partial.clear(); st.source = None; }
    else if st.source.is_none() { st.source = Some("manual".into()); }
    if !report.evidence.iter().all(|e| e.ends_game()) || report.errors.iter().any(|e| !service_restart_error(e)) {
        // Do not lose the pre-game values when restoring only that layer fails.
        g.retain_pending(items, fresh_idx.len(), &report);
        st.game = Some(g);
    }
    report.into_json()
}

fn locked<F: FnOnce(&mut State) -> Value>(f: F) -> Value { locked_mode(false, f) }
fn locked_mode<F: FnOnce(&mut State) -> Value>(full_recovery: bool, f: F) -> Value {
    let _l = match lock() { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    let mut st = match State::load() { Ok(st) => st, Err(e) => return json!({"ok": false, "error": e}) };
    // A game whose launcher was killed never sends POST: end its session here,
    // and when it was the last one, restore exactly as the last POST would.
    let mut stale = Value::Null;
    let pruned = st.prune();
    if !full_recovery && st.sessions.is_empty() && (st.game.is_some() || (pruned > 0 && st.source.as_deref() == Some("game"))) {
        stale = end_game(&mut st);
        if !game_ended(&stale) {
            let saved = st.save().err();
            return json!({"ok": false, "error": "stale game restoration incomplete; retry restore before applying new settings", "stale_game_released": stale, "state_error": saved, "state": summary(&st)});
        }
        record_history("game", None, &stale, &stale, None);
    }
    // A trial nobody kept in time goes back first, whatever became of its timer. So does a running one when something
    // else is about to be written: a value nobody confirmed must not become the ground others build on.
    let ends_trial = OP.get().is_some_and(|i| trial::ENDED_BY.contains(&i.op.as_str()));
    if let Some(t) = trial::load().filter(|t| t.due_in_ms() <= 0 || ends_trial) {
        let preset = st.preset.clone();
        let reverted = t.revert(&mut st);
        if let Err(e) = st.save() { return json!({"ok": false, "error": e, "state": summary(&st)}); }
        record_history("trial", preset, &reverted, &reverted, None);
        // The originals take the place of what the trial would still bring back.
        if full_recovery { trial::clear(); }
        else if ends_trial && trial::load().is_some() {
            return json!({"ok": false, "applied": false, "error": "a trial could not be taken back yet; it is tried again shortly, nothing else was changed", "state": summary(&st)});
        }
    }
    let info = OP.get();
    let preset_before = st.preset.clone();
    let previous_refs = st.refcount();
    let mut out = f(&mut st);
    let wrote = out["results"].as_array().is_some_and(|a| a.iter().any(|r| r["written"].as_u64().unwrap_or(0) > 0 || r["restored"].as_u64().unwrap_or(0) > 0))
        || out["restored"]["restored"].as_u64().unwrap_or(0) > 0;
    if wrote || out["applied"].as_bool() == Some(true) || stale["restored"].as_u64().unwrap_or(0) > 0 {
        let errs = tune::enforce_wireless_pm();
        if !errs.is_empty() { out["wireless_pm_warnings"] = json!(errs); }
    }
    let save_error = st.save().err();
    // A refused PRE may still see another launcher's positive refcount.
    // A partial apply, conversely, may have acquired a reference that needs POST.
    if st.refcount() > 0 {
        out["game_acquired"] = json!(st.refcount() > previous_refs && save_error.is_none());
    }
    record_lock_outcome(&mut out, stale, save_error);
    if let Some(info) = info {
        let source = info.source();
        // A game's end, a restore and a trial's end name the preset that was in place.
        let preset = if matches!(info.op.as_str(), "release" | "prune" | "restore" | "restore_defaults" | "tune_revert") { preset_before } else { st.preset.clone() };
        let mut rows = Vec::new();
        collect_rows(&out, &mut rows);
        // What waits for an answer gets a record of its own: if it goes back, the rest still stands.
        let (tried, stay): (Vec<_>, Vec<_>) = rows.into_iter().partition(|r| out["trial"]["keys"].as_array().is_some_and(|k| k.contains(&r["key"])));
        let mut errors = [record_history(source, preset.clone(), &Value::Array(stay), &out, None)].into_iter().flatten().collect::<Vec<_>>();
        if let Some(id) = out["trial"]["id"].as_str() { errors.extend(record_history(source, preset, &Value::Array(tried), &out, Some(id))); }
        if let Some(e) = errors.pop() { out["history_error"] = json!(e); }
    }
    out["state"] = summary(&st);
    out
}

/// Every per-key row of a reply, in the order the values were written: restores before the values set on top of them.
fn collect_rows(out: &Value, rows: &mut Vec<Value>) {
    if out["reverted"].is_array() {
        rows.extend(out["reverted"].as_array().into_iter().flatten().cloned());
        return;
    }
    // A replacement that went back as a whole changed nothing in the end.
    let undone = out["rolled_back"] == true;
    rows.extend(out["restored"]["per_key"].as_array().filter(|_| !undone).into_iter().flatten().cloned());
    for r in out["results"].as_array().into_iter().flatten() {
        match r["per_key"].as_array() { Some(a) => rows.extend(a.iter().cloned()), None => rows.push(r.clone()) }
    }
    rows.extend(out["applied"].as_array().into_iter().flatten().cloned());
}

/// One line for what `rows` changed or failed to change (none for neither). Returns why it could not be written.
/// `trial`: the id of the trial that `rows` wait for.
fn record_history(source: &str, preset: Option<String>, rows: &Value, reply: &Value, trial: Option<&str>) -> Option<String> {
    let mut nested = Vec::new();
    let rows = match rows.as_array() { Some(a) => a, None => {
        nested.extend(reply["reverted"].as_array().or(reply["per_key"].as_array()).into_iter().flatten().cloned());
        &nested
    } };
    let (changes, refused) = centurion_helpers::tunehistory::changes(rows);
    let failed = centurion_helpers::tunehistory::failures(rows);
    if changes.is_empty() && failed.is_empty() { return None; }
    let mut record = json!({"t": receipt_time().unwrap_or(0), "boot": centurion_helpers::bootguard::boot_id(),
        "op": OP.get().map_or("", |i| i.op.as_str()), "source": source, "preset": preset,
        "ok": refused.is_empty() && reply["ok"] != false, "changes": changes, "refused": refused});
    if !failed.is_empty() { record["failed"] = json!(failed); }
    if let Some(id) = trial.or(reply["trial"].as_str()) { record["trial"] = json!(id); }
    // "Undo last change" takes both records of one apply back.
    else if let Some(id) = reply["trial"]["id"].as_str() { record["batch"] = json!(id); }
    if let Some(why) = reply["reason"].as_str() { record["reason"] = json!(why); }
    centurion_helpers::tunehistory::append(&record).err()
}

fn record_lock_outcome(out: &mut Value, stale: Value, save_error: Option<String>) {
    // Stale game recovery can write before preflight. A failure saving the
    // state is also separate from a clean read-only refusal.
    if !stale.is_null() || save_error.is_some() {
        if let Some(reply) = out.as_object_mut() { reply.remove("no_write_reason"); }
    }
    if !stale.is_null() && out.is_object() { out["stale_game_released"] = stale; }
    if let Some(e) = save_error {
        // Per-key warnings (notably managed IRQs) must never mask a failed
        // state commit in clients that accept partially applied scenes.
        out["state_error"] = json!(e);
        out["ok"] = json!(false);
        out["error"] = json!(e);
    }
}

fn valid_preset(p: &Value) -> Option<String> {
    p.as_str().filter(|s| tune::valid_preset_name(s)).map(str::to_owned)
}

/// An Autotune preset never touches the System tools rows (network / storage / kernel tuning pages):
/// an "Auto …" preset saved by an older version that still holds some has them taken out here.
fn strip_auto_home(preset: &Value, values: &mut Map<String, Value>) -> Vec<String> {
    if preset.as_str().is_some_and(autotune::is_auto_preset) { tune::strip_home(values) } else { Vec::new() }
}
fn note_stripped(mut out: Value, stripped: Vec<String>) -> Value {
    if !stripped.is_empty() && out.is_object() { out["skipped_home_rows"] = json!(stripped); }
    out
}

fn op_apply(req: &Value) -> Value {
    let Some(values) = req["values"].as_object() else { return json!({"ok": false, "error": "values must be an object"}) };
    let mut values = values.clone();
    let stripped = strip_auto_home(&req["preset"], &mut values);
    note_stripped(apply_with(&values, req, false, &req["storage_instances"], StorageReview::Live), stripped)
}

/// A daemon we stopped (irqbalance, nvidia-powerd) that did not start again keeps its mark, and every later
/// restore retries it. It is reported, but the restored values do not depend on it: it must not hold a
/// stale game or a scene switch in the "incomplete restore" state for as long as the daemon cannot start.
fn service_restart_error(e: &Value) -> bool { matches!(e["key"].as_str(), Some("irqbalance" | "nvidia-powerd")) }
fn value_errors(r: &Value) -> bool { r["errors"].as_array().is_some_and(|a| a.iter().any(|e| !service_restart_error(e))) }

/// The scheduler is back to the kernel's own: only then may a scene write fair-class settings.
fn scx_unwound(restored: &Value, active: bool, current: Option<&str>) -> bool {
    obsolete_restore_ok(restored) && !active && current == Some("none")
}

fn obsolete_restore_ok(restored: &Value) -> bool {
    !value_errors(restored)
        && restored["deferred"].as_u64().unwrap_or(0) == 0
}

fn restore_obsolete(st: &mut State, values: &Map<String, Value>) -> Value {
    let mut stale = Vec::new();
    // A file's record names only the first setting that wrote it; the later ones are in `writes`.
    let writers = st.writes.values().flatten().map(|(k, _)| k);
    for key in st.baseline.iter().map(|(k, _, _)| k).chain(writers) {
        if !values.contains_key(key) && !stale.contains(key) { stale.push(key.clone()); }
    }
    if stale.is_empty() { Value::Null } else { restore_entries(st, Some(&stale)) }
}

/// The request's `release`: keys that go back to their original value under the same lock as `values`.
fn released(req: &Value, values: &Map<String, Value>, mode: &str, replace: bool) -> Result<Vec<String>, String> {
    if req["release"].is_null() { return Ok(Vec::new()); }
    let a = req["release"].as_array().filter(|a| a.len() <= TUNABLES.len()).ok_or("release must be an array of known keys")?;
    if mode != "manual" || replace { return Err("release is only valid in manual mode, without replace".into()); }
    let mut keys: Vec<String> = Vec::new();
    for v in a {
        let k = v.as_str().filter(|k| tune::find(k).is_some()).ok_or("release: unknown key")?;
        if values.contains_key(k) { return Err(format!("{k} is both set and released")); }
        if keys.iter().any(|x| x == k) { return Err(format!("{k} is released twice")); }
        keys.push(k.to_owned());
    }
    Ok(keys)
}

/// Settings of a plan whose present value cannot be saved: they could not be taken back.
fn unreadable_rows(plan: &[(String, PathBuf, String)]) -> Vec<Value> {
    let keys: std::collections::BTreeSet<&str> = plan.iter().map(|(k, _, _)| k.as_str()).collect();
    keys.into_iter().filter_map(|key| {
        let rows: Vec<_> = plan.iter().filter(|(k, _, _)| k == key).cloned().collect();
        let error = match snapshot_replace(&State::default(), &rows, true).err()? {
            ReplaceSnapshotError::Rejected(e) => e,
            ReplaceSnapshotError::StorageIdentityUnavailable(_) => "storage target identity unavailable".into(),
        };
        Some(json!({"key": key, "ok": false, "error": error}))
    }).collect()
}

/// Every preset stored on this computer; the startup preset last.
fn stored_presets() -> Vec<Map<String, Value>> {
    let files = fs::read_dir(PRESET_DIR).into_iter().flatten().flatten().map(|e| e.path())
        .filter(|p| p.extension().is_some_and(|e| e == "json")).chain([PathBuf::from(BOOT_FILE)]);
    files.filter_map(|p| serde_json::from_str::<Value>(&read_root_file(p.to_str()?, 256 * 1024)?).ok()?["values"].as_object().cloned()).collect()
}
fn risk_record() -> Option<tunesuspect::Record> { tunesuspect::current(stored_presets) }

/// Whether a high or critical value may be written, and how. A value that changes nothing needs no permission.
struct Gate<'a> {
    /// The values written now are a trial that goes back without an answer.
    trial: bool,
    /// The request's `confirm`: {key: value} the user agreed to one by one.
    confirm: &'a Value,
    record: Option<tunesuspect::Record>,
    boot: String,
}

impl Gate<'_> {
    fn new(confirm: &Value, trial: bool) -> Gate<'_> { Gate { trial, confirm, record: risk_record(), boot: bootguard::boot_id() } }

    fn risky(row: &Planned) -> bool { tunerisk::risk_of(row.t.key, &row.value, tune::reading(row.t).as_deref()) >= Risk::High && row.moves() }

    /// `row` is risky.
    fn refuses(&self, st: &State, row: &Planned) -> Option<Refusal> {
        let (key, value) = (row.t.key, row.value.as_str());
        // The computer started with it.
        if row.plan().is_ok_and(|plan| plan.iter().all(|(f, data)| !moves(row.t, f, data)
            || st.baseline.iter().any(|(k, p, orig)| k == key && p == f && tune::same_value(row.t, orig, data)))) && !self.trial { return None; }
        let agreed = self.trial && self.confirm.get(key).is_some_and(|v| setting_word(v).trim() == value);
        let known = self.record.as_ref().is_some_and(|r| r.confirmed(key, value));
        if self.record.as_ref().is_some_and(|r| r.suspect(key, value, &self.boot)) {
            return (!agreed).then(|| Refusal::new(Code::Suspect, "the computer did not shut down properly after this value was tried").by("centurion"));
        }
        let free = known || agreed || self.trial && tunerisk::risk(key) < Risk::Critical;
        (!free).then(|| Refusal::new(Code::NeedsConfirm, "a risky value that has not been tried and confirmed on this computer").by("centurion"))
    }
}

/// What a request asks for, once its form has been checked.
struct Ask<'a> {
    values: &'a Map<String, Value>,
    /// Keys of the request that never got as far as `values`: a drive that is gone.
    absent: Vec<Value>,
    /// Keys whose drive is another one now or was never chosen: left out before the check, and missing of the preset.
    omitted: &'a [String],
    game: bool,
    replace: bool,
    release: &'a [String],
    trial_ms: Option<i64>,
    confirm: &'a Value,
    preset: Option<String>,
    source: &'a str,
    storage: &'a StorageStamps,
}

/// Whether a replacing request takes the running sched_ext scheduler away before it writes anything.
fn unwinds_scx(st: &State, ask: &Ask) -> bool {
    ask.replace && !ask.values.contains_key("sched.ext")
        && st.baseline.iter().any(|(k, _, orig)| k == "sched.ext" && centurion_helpers::scx::can_restore_disabled(orig))
}

/// Each setting stands for itself. What this computer refuses is left out and named, what does not hold goes back alone,
/// and with `trial_ms` only the risky settings wait for an answer.
fn apply_each(st: &mut State, ask: Ask) -> Value {
    let unwind = unwinds_scx(st, &ask);
    let (mut rows, mut results) = vet(ask.values, centurion_helpers::scx::active() && !unwind);
    results.extend(ask.absent);
    if rows.is_empty() && !ask.game && results.iter().any(failed) {
        let mut out = json!({"ok": false, "applied": false, "partial": false, "error": "every value was refused; nothing changed", "results": results});
        out["counts"] = counts(&results);
        return out;
    }
    // A setting the preset names and this computer refuses is not obsolete: it stays as it is.
    let restored = if ask.replace { restore_obsolete(st, ask.values) }
        else if !ask.release.is_empty() { restore_entries(st, Some(ask.release)) } else { Value::Null };
    if unwind && !scx_unwound(&restored, centurion_helpers::scx::active(), centurion_helpers::scx::current().as_deref()) {
        let (fair, rest): (Vec<_>, Vec<_>) = rows.into_iter().partition(|r| centurion_helpers::scx::fair_key(r.t.key));
        rows = rest;
        results.extend(fair.iter().map(|r| r.refuse(Refusal::new(Code::Conflict, "scheduler restore not verified").by("sched.ext")).to_row(r.t.key)));
    }
    let pass = tune::read_pass();
    relate(&mut rows, &mut results);

    // Risky values: only those known on this computer, or as a trial.
    let mut tried: Vec<Planned> = Vec::new();
    let risky: Vec<&'static str> = rows.iter().filter(|r| Gate::risky(r)).map(|r| r.t.key).collect();
    if !risky.is_empty() {
        let gate = Gate::new(ask.confirm, ask.trial_ms.is_some());
        let n = rows.len();
        rows.retain(|r| match risky.contains(&r.t.key).then(|| gate.refuses(st, r)).flatten() {
            Some(why) => { results.push(r.refuse(why).to_row(r.t.key)); false }
            None => true,
        });
        // The partner of a refused one has to agree with the value that stays now.
        if rows.len() != n { relate(&mut rows, &mut results); }
        if gate.trial {
            let trying: Vec<&str> = rows.iter().map(|r| r.t.key).filter(|k| risky.contains(k)).collect();
            // Partners and what works only with one of them go along, and the fair class with the scheduler on trial.
            let along = goes_back(&trying, &rows.iter().map(|r| r.t.key).collect::<Vec<_>>());
            let scx = trying.contains(&"sched.ext");
            (tried, rows) = rows.into_iter().partition(|r| along.iter().any(|(k, _)| *k == r.t.key) || scx && centurion_helpers::scx::fair_key(r.t.key));
        }
    }

    drop(pass);
    let (written, _) = write_rows(st, rows, ask.game, Rule::Each, ask.storage);
    results.extend(written);
    let omitted: Vec<&str> = ask.omitted.iter().map(String::as_str).filter(|k| tune::find(k).is_some()).collect();
    let waiting: Vec<&str> = tried.iter().map(|r| r.t.key).chain(omitted.iter().copied()).collect();
    name_preset(st, &ask.preset, ask.replace, ask.game, ask.source, &results, &waiting, ask.values);
    let mut trial = Value::Null;
    let mut stuck = None;
    if let (false, Some(ms)) = (tried.is_empty(), ask.trial_ms) {
        let mut rows;
        (rows, trial, stuck) = try_rows(st, tried, ms, ask.storage);
        results.append(&mut rows);
        if stuck.is_none() && !trial.is_null() { name_preset(st, &ask.preset, ask.replace, ask.game, ask.source, &results, &omitted, ask.values); }
    }
    if ask.values.is_empty() && st.baseline.is_empty() && st.refcount() == 0 { st.source = None; }

    let restore_ok = obsolete_restore_ok(&restored);
    let applied = results.iter().any(in_place);
    let whole = restore_ok && !results.iter().any(failed);
    let ok = stuck.is_none() && (whole || applied);
    let mut out = json!({"ok": ok, "applied": applied || whole, "partial": ok && !(whole && omitted.is_empty()), "counts": counts(&results), "results": results, "restored": restored,
        "error": (!ok).then_some("some settings could not be applied")});
    if !trial.is_null() { out["trial"] = trial; }
    if let Some(errors) = stuck {
        out["rolled_back"] = json!(false);
        out["rollback_errors"] = errors;
        out["error"] = json!("a trial failed and could not be taken back completely; inspect live hardware values");
    }
    out
}

fn counts(results: &[Value]) -> Value {
    let n = |f: &dyn Fn(&Value) -> bool| results.iter().filter(|r| f(r)).count();
    let skipped = |r: &Value| r.get("skipped").is_some() || matches!(r["code"].as_str(), Some("needs_confirm" | "suspect"));
    let back = |r: &Value| r["reverted"] == true;
    json!({"applied": n(&in_place), "rounded": n(&|r| in_place(r) && r["code"] == "rounded"), "skipped": n(&skipped),
           "refused": n(&|r| failed(r) && !skipped(r) && !back(r)), "reverted": n(&back)})
}

/// Which preset the tuning is called after now, and what of it is missing. `waiting`: settings about to be tried or left out.
#[allow(clippy::too_many_arguments)]
fn name_preset(st: &mut State, preset: &Option<String>, replace: bool, game: bool, source: &str, results: &[Value], waiting: &[&str], values: &Map<String, Value>) {
    let stands = values.is_empty() || results.iter().any(in_place) || (waiting.is_empty() && !results.iter().any(failed));
    let mut missing: Vec<String> = results.iter().filter(|r| failed(r)).filter_map(|r| r["key"].as_str()).chain(waiting.iter().copied())
        .filter(|k| tune::find(k).is_some()).map(str::to_owned).collect();
    missing.sort_unstable();
    missing.dedup();
    if !game && st.refcount() > 0 {
        // A manual Apply while a game runs: the state stays "game" (stale-launcher cleanup keys on it);
        // the manual layer is what the game's end returns to.
        if let Some(g) = st.game.as_mut() {
            g.source = Some("manual".into());
            if preset.is_some() && stands { g.preset = preset.clone(); g.partial = missing; }
        }
        return;
    }
    // Without a value in place the tuning is still what it was, unless the old one was taken back for it.
    if stands {
        st.source = Some(source.to_owned());
        if preset.is_some() || replace { st.preset = preset.clone(); st.partial = missing; return; }
    } else if replace && st.preset != *preset { st.preset = None; st.partial.clear(); return; }
    if st.partial.is_empty() || preset.is_some() { return; }
    // A single setting: it completes the preset if it has the value the preset names.
    let Some(wanted) = st.preset.as_deref().and_then(|n| store_preset(n).ok()) else { return };
    let done = |k: &String| results.iter().any(|r| r["key"] == k.as_str() && in_place(r))
        && tune::find(k).is_some_and(|t| tune::validate(t, &values[k]).is_ok_and(|v| wanted.values.get(k).is_some_and(|w| tune::validate(t, w) == Ok(v))));
    st.partial.retain(|k| !done(k));
}

/// The risky settings of a request, all or none: name them on the disk, start the timer, then write. Returns their reply
/// rows, the running trial, and what could not be taken back if they did not hold.
fn try_rows(st: &mut State, mut rows: Vec<Planned>, ms: i64, storage: &StorageStamps) -> (Vec<Value>, Value, Option<Value>) {
    let mut results = Vec::new();
    let refuse_all = |rows: &[Planned], why: &str| rows.iter().map(|r| r.refuse(Refusal::new(Code::Refused, why).by("centurion")).to_row(r.t.key)).collect::<Vec<_>>();
    rows.retain(|r| {
        // A value that cannot be saved could not be taken back.
        let unread = r.plan().map(|p| unreadable_rows(&p.into_iter().map(|(f, v)| (r.t.key.to_owned(), f, v)).collect::<Vec<_>>()));
        let why = match unread { Err(e) => e, Ok(rows) => match rows.into_iter().next() { None => return true, Some(row) => Refusal::from(row["error"].as_str().unwrap_or("unreadable")) } };
        results.push(r.refuse(why).to_row(r.t.key));
        false
    });
    if rows.is_empty() { return (results, Value::Null, None); }
    let before = st.clone();
    let started = planned_files(&rows).map_err(|_| "the settings changed while they were being checked".to_owned())
        .and_then(|plan| snapshot_replace(st, &plan, false).map_err(|e| e.reply()["error"].as_str().unwrap_or("snapshot").to_owned()))
        .and_then(|saved| { st.save()?; trial::start(&before, &saved, &rows, rows.iter().map(|r| r.t.key.to_owned()).collect(), ms).map(|id| (saved, id)) });
    let (saved, id) = match started {
        Ok(x) => x,
        Err(e) => { results.extend(refuse_all(&rows, &e)); return (results, Value::Null, None); }
    };
    let (mut tried, ok) = write_rows(st, rows, false, Rule::Whole(&saved), storage);
    if ok {
        let running = trial::extend(&id, ms);
        results.append(&mut tried);
        return (results, running, None);
    }
    let out = rollback_replace(st, before, &saved, json!({}));
    trial::end(out["rolled_back"] == true);
    mark_whole(&mut tried, &out);
    results.append(&mut tried);
    let stuck = (out["rolled_back"] != true).then(|| out["rollback_errors"].clone());
    (results, Value::Null, stuck)
}

/// The rows of a group that was taken back as a whole.
fn mark_whole(rows: &mut [Value], rollback: &Value) {
    let Some(by) = rows.iter().find(|r| failed(r)).and_then(|r| r["key"].as_str().map(str::to_owned)) else { return };
    let keys: Vec<String> = rows.iter().filter(|r| r.get("skipped").is_none()).filter_map(|r| r["key"].as_str().map(str::to_owned)).collect();
    let group: Vec<&str> = keys.iter().map(String::as_str).collect();
    for row in rows.iter_mut().filter(|r| r.get("skipped").is_none()) {
        mark_reverted(row, &by, &group);
        let Some(e) = rollback["rollback_errors"].as_array().into_iter().flatten().find(|e| e["key"] == row["key"]) else { continue };
        let now = row["now"].as_str().map(str::to_owned);
        explain(row, &Refusal::new(Code::RestoreFailed, e["error"].as_str().unwrap_or("could not be written back")).tried(setting_word(&row["value"])).now(now));
        row["reverted"] = json!(false);
    }
}

/// `strict`: everything holds or nothing changes, for a preset that was measured as a whole. With `trial_ms` all of it is
/// on trial.
fn apply_whole(st: &mut State, ask: Ask) -> Value {
    let (mut rows, mut results) = vet(ask.values, centurion_helpers::scx::active());
    results.extend(ask.absent);
    relate(&mut rows, &mut results);
    let risky: Vec<Planned> = rows.iter().filter(|r| Gate::risky(r)).cloned().collect();
    if !risky.is_empty() {
        let gate = Gate::new(ask.confirm, ask.trial_ms.is_some());
        results.extend(risky.iter().filter_map(|r| Some(r.refuse(gate.refuses(st, r)?).to_row(r.t.key))));
    }
    let rejected = |errors: Vec<Value>| json!({"ok": false, "applied": false, "error": "preflight rejected values; nothing changed", "counts": counts(&errors), "results": errors});
    if results.iter().any(failed) { results.retain(failed); return rejected(results); }
    let plan = match planned_files(&rows) { Ok(p) => p, Err(errors) => return rejected(errors) };
    let saved = match snapshot_replace(st, &plan, true) { Ok(s) => s, Err(e) => return e.reply() };
    if ask.storage.iter().any(|(path, stamp)| saved.stamps.get(path) != Some(stamp)) {
        return json!({"ok": false, "applied": false, "no_write_reason": "storage_target_changed",
                      "error": "storage target changed during replacement preflight"});
    }
    let before = st.clone();
    let mut running = None;
    if let Some(ms) = ask.trial_ms {
        let keys = ask.values.keys().chain(before.baseline.iter().map(|(k, _, _)| k).filter(|_| ask.replace)).chain(ask.release).cloned();
        match trial::start(&before, &saved, &risky, keys.collect(), ms) {
            Ok(id) => running = Some((id, ms)),
            // Without the timer there is no trial.
            Err(e) => return json!({"ok": false, "applied": false, "error": e}),
        }
    }
    let back = |st: &mut State, before: State, out: Value| {
        let mut out = rollback_replace(st, before, &saved, out);
        if ask.trial_ms.is_some() { trial::end(out["rolled_back"] == true); }
        if let Some(mut rows) = out["results"].as_array().cloned() { mark_whole(&mut rows, &out); out["counts"] = counts(&rows); out["results"] = json!(rows); }
        out
    };
    let restored = if ask.replace { restore_obsolete(st, ask.values) }
        else if !ask.release.is_empty() { restore_entries(st, Some(ask.release)) } else { Value::Null };
    if !obsolete_restore_ok(&restored) {
        let previous = before.preset.clone();
        return back(st, before, json!({"error": "could not restore obsolete settings before replacement",
            "failure_stage": "restore_previous", "previous_preset": previous, "restored": restored}));
    }
    let (written, ok) = write_rows(st, rows, false, Rule::Whole(&saved), ask.storage);
    results.extend(written);
    if !ok { return back(st, before, json!({"results": results, "restored": restored, "error": "some settings could not be applied"})); }
    if ask.preset.is_some() || ask.replace { st.preset = ask.preset.clone(); st.partial.clear(); }
    st.source = Some(ask.source.to_owned());
    if ask.values.is_empty() && st.baseline.is_empty() { st.source = None; }
    let mut out = json!({"ok": true, "applied": true, "partial": false, "counts": counts(&results), "results": results, "restored": restored, "error": null});
    if let Some((id, ms)) = running { out["trial"] = trial::extend(&id, ms); }
    out
}

/// Core of direct `apply` and the approved-preset operations.
fn apply_with(values: &Map<String, Value>, req: &Value, scene_apply: bool,
              targets: &Value, review: StorageReview) -> Value {
    let refuse = |error: String| json!({"ok": false, "applied": false, "error": error});
    let verified = req["require_verified"].as_bool() == Some(true);
    // `allow_partial` of older windows is what every request does now.
    let strict = verified || req["strict"] == true;
    let mut values = tune::without_summaries(values);
    let mut absent = Vec::new();
    let (approved_storage, omitted) = match storage_preflight(&mut values, targets, review, (!strict).then_some(&mut absent)) {
        Ok(approved) => approved,
        Err(error) => return json!({"ok": false, "applied": false, "no_write_reason": "storage_target_changed", "error": error}),
    };
    let values = &values;
    if values.len() > TUNABLES.len() { return refuse("too many values".into()); }
    let mode = if scene_apply { "manual" } else { req["mode"].as_str().unwrap_or("manual") };
    if !["manual", "game"].contains(&mode) { return refuse("mode must be manual or game".into()); }
    let game = mode == "game";
    if strict && (scene_apply || game) { return refuse("strict is only valid in manual mode".into()); }
    let preset = valid_preset(&req["preset"]);
    let replace = scene_apply || req["replace"].as_bool().unwrap_or(false);
    if replace && game { return refuse("replace is only valid in manual mode".into()); }
    let release = match released(req, values, mode, replace) { Ok(k) => k, Err(e) => return refuse(e) };
    let trial_ms = match trial::asked(req) { Ok(ms) => ms, Err(e) => return refuse(e) };
    if trial_ms.is_some() && (scene_apply || game) { return refuse("trial_ms is only valid in manual mode".into()); }
    if !matches!(req["confirm"], Value::Null | Value::Object(_)) { return refuse("confirm must be an object".into()); }
    let owner = if game { session_owner(req) } else { (None, None) };
    let base = autotune::Pressure::sample();
    let mut out = locked(|st| claim_guard((|| {
        if verified {
            if replace || st.refcount() != 0 || st.game.is_some() || st.baseline.iter().any(|(k, _, _)| k != "pci.latency_timer") {
                return refuse("verified Apply requires the same clean baseline and no game session".into());
            }
            let Some(name) = preset.as_deref() else { return refuse("verified Apply requires a named preset".into()); };
            if let Err(e) = abverify::authorize(name, values, &req["verified_for"]) { return refuse(e); }
        }
        if trial_ms.is_some() && (st.refcount() > 0 || st.game.is_some()) {
            return json!({"ok": false, "applied": false, "game_active": true, "error": "a trial is not possible while a game runs; nothing changed"});
        }
        // A scene switch (e.g. AC → battery) must not yank a running game's tuning.
        if replace && st.refcount() > 0 {
            return json!({"ok": false, "applied": false, "game_active": true,
                "error": format!("game mode is active ({} session(s)); tuning left unchanged", st.refcount())});
        }
        if game { if let Some(reply) = begin_game(st, owner, false) { return reply; } }
        let ask = Ask { values, absent, omitted: &omitted, game, replace, release: &release, trial_ms, confirm: &req["confirm"], preset: preset.clone(), source: mode, storage: &approved_storage };
        if strict { apply_whole(st, ask) } else { apply_each(st, ask) }
    })()));
    if !omitted.is_empty() { out["storage_omitted_keys"] = json!(omitted); }
    guard_after(out, base)
}

/// Guarded knobs this apply wrote and read back.
fn guarded_writes(out: &Value) -> Vec<String> {
    out["results"].as_array().map(|a| a.iter()
        .filter(|r| r["ok"].as_bool() == Some(true) && r["written"].as_u64().unwrap_or(0) > 0)
        .filter_map(|r| r["key"].as_str()).filter(|k| autotune::guarded(k)).map(str::to_owned).collect()).unwrap_or_default()
}

/// Still under the tune lock: the keys this apply wrote become owned by a new guard generation, with the
/// values they hold right now. A guard of an earlier apply loses exactly these keys, nothing else, so it
/// can never take a later apply's value (even the same one) for its own. Stored in `out["guard_claim"]`
/// for guard_after, which starts the guard once the lock is released.
fn claim_guard(mut out: Value) -> Value {
    // A failed replacement may have briefly written values that were undone: nothing to guard.
    if out.get("rolled_back").is_some() || std::env::var_os("CENTURION_NO_GUARD").is_some() { return out; }
    let keys = guarded_writes(&out);
    if keys.is_empty() { return out; }
    let Ok(generation) = read_trimmed(Path::new("/proc/sys/kernel/random/uuid")) else { return out };
    let mut owners = load_guard_owners();
    claim_keys(&mut owners, &keys, &generation);
    if write_root_file(GUARD_OWNERS, Value::Object(owners).to_string().as_bytes()).is_err() { return out; }
    let applied: Vec<(String, Option<String>)> = keys.iter().map(|k| (k.clone(), tune::find(k).and_then(tune::current))).collect();
    if out.is_object() { out["guard_claim"] = json!({"generation": generation, "applied": applied}); }
    out
}

fn load_guard_owners() -> Map<String, Value> {
    read_root_file(GUARD_OWNERS, 64 * 1024).and_then(|t| serde_json::from_str::<Value>(&t).ok())
        .and_then(|v| v.as_object().cloned()).unwrap_or_default()
}
fn claim_keys(owners: &mut Map<String, Value>, keys: &[String], generation: &str) {
    for k in keys { owners.insert(k.clone(), json!(generation)); }
}
/// Keys `generation` still owns and that still hold the value it applied.
fn owned_keys(owners: &Map<String, Value>, generation: &str, applied: &[(String, Option<String>)],
              live: impl Fn(&str) -> Option<String>) -> Vec<String> {
    applied.iter().filter(|(k, v)| owners.get(k).and_then(Value::as_str) == Some(generation) && live(k) == *v)
        .map(|(k, _)| k.clone()).collect()
}
/// A guard removes only its own entries: a newer guard's claim stays.
fn release_keys(owners: &mut Map<String, Value>, generation: &str) {
    owners.retain(|_, g| g.as_str() != Some(generation));
}

/// Starts the pressure guard when the apply wrote guarded knobs (claimed under the lock by claim_guard).
fn guard_after(mut out: Value, base: autotune::Pressure) -> Value {
    let claim = out.as_object_mut().and_then(|o| o.remove("guard_claim"));
    // A failed replacement may have briefly written values that were undone.
    // Neither the defaults ledger nor the detached guard may act on them.
    if out.get("rolled_back").is_some() { return out; }
    let keys = guarded_writes(&out);
    centurion_helpers::defaults::record(&keys, false);
    let claim = claim.and_then(|c| Some((c["generation"].as_str()?.to_owned(), serde_json::from_value::<Vec<(String, Option<String>)>>(c["applied"].clone()).ok()?)));
    if let Some((generation, applied)) = claim {
        if spawn_guard(&keys, base, &applied, &generation) {
            out["guard"] = json!({"keys": keys, "seconds": autotune::GUARD_SECS});
        }
    }
    out
}

/// Internal op of the detached guard (see spawn_guard). Never served through pkexec.
const GUARD_OP: &str = "guard_run";

/// The guard's job as a request: the keys, the pressure sampled before the apply, each key's value right after it
/// (read under the apply's lock) and the generation that owns them.
fn guard_request(keys: &[String], base: &autotune::Pressure, applied: &[(String, Option<String>)], generation: &str) -> Value {
    json!({"op": GUARD_OP, "keys": keys, "base": [base.io_full10, base.mem_full10, base.allocstall],
           "applied": applied.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>(), "generation": generation})
}

type GuardJob = (Vec<String>, autotune::Pressure, Vec<(String, Option<String>)>, String);
fn guard_payload(req: &Value) -> Option<GuardJob> {
    let generation = req["generation"].as_str().filter(|g| !g.is_empty() && g.len() <= 64)?.to_owned();
    let keys: Vec<String> = req["keys"].as_array()?.iter().map(|k| k.as_str().map(str::to_owned)).collect::<Option<_>>()?;
    if keys.is_empty() || keys.len() > TUNABLES.len() || !keys.iter().all(|k| tune::find(k).is_some() && autotune::guarded(k)) { return None; }
    let b = req["base"].as_array().filter(|b| b.len() == 3)?;
    let base = autotune::Pressure { io_full10: b[0].as_f64()?, mem_full10: b[1].as_f64()?, allocstall: b[2].as_u64()? };
    let applied = req["applied"].as_array()?.iter().map(|e| {
        let k = e[0].as_str().filter(|k| keys.iter().any(|x| x == k))?.to_owned();
        let v = match &e[1] { Value::Null => None, Value::String(v) => Some(v.clone()), _ => return None };
        Some((k, v))
    }).collect::<Option<Vec<_>>>()?;
    (applied.len() == keys.len()).then_some((keys, base, applied, generation))
}

/// Starts the detached guard: this binary again, with the job on stdin. A bare fork() of this process (as before)
/// may copy it while another thread (a run_tool reader) holds the allocator lock; the child's first allocation then
/// deadlocks and no rollback ever happens. Returns true when the guard started. No earlier guard is signalled:
/// claim_guard already moved the keys it shares with this apply to the new generation, and it keeps the others.
fn spawn_guard(keys: &[String], base: autotune::Pressure, applied: &[(String, Option<String>)], generation: &str) -> bool {
    use std::io::Write;
    use std::os::unix::process::CommandExt;
    let req = guard_request(keys, &base, applied, generation).to_string();
    let Ok(exe) = std::env::current_exe() else { return false };
    let mut cmd = std::process::Command::new(exe);
    // Own session; no inherited descriptors but the request pipe (everything else is close-on-exec).
    cmd.env_clear().env("PATH", "/usr/sbin:/usr/bin:/sbin:/bin").current_dir("/")
        .stdin(std::process::Stdio::piped()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
    unsafe { cmd.pre_exec(|| { libc::setsid(); Ok(()) }); }
    let Ok(mut child) = cmd.spawn() else { return false };
    let sent = child.stdin.take().is_some_and(|mut w| w.write_all(req.as_bytes()).is_ok());
    if !sent { kill_reap(&mut child); }
    sent
}

/// The guard itself (GUARD_OP): samples PSI at 1 Hz for GUARD_SECS; if the verdict trips, restores the keys its
/// generation still owns and that still hold the value it applied. A later apply of a key (same value or not)
/// takes that key over; a restore changes its value. With no key left the job is over.
fn guard_run(base: autotune::Pressure, applied: &[(String, Option<String>)], generation: &str) {
    let live = |k: &str| tune::find(k).and_then(tune::current);
    let mut window = Vec::with_capacity(autotune::GUARD_SECS);
    let mut verdict = None;
    for _ in 0..autotune::GUARD_SECS {
        std::thread::sleep(Duration::from_secs(1));
        if owned_keys(&load_guard_owners(), generation, applied, live).is_empty() { break; }
        window.push(autotune::Pressure::sample());
        if let Some(v) = autotune::guard_verdict(&base, &window) { verdict = Some(v); break; }
    }
    let mut suspects = Vec::new();
    if let Some(v) = verdict {
        let restored = match lock() {
            Ok(_l) => {
                // Recheck under the same lock used by mutations; the last sample
                // may precede a different Apply or Restore.
                suspects = owned_keys(&load_guard_owners(), generation, applied, live);
                match State::load() {
                    Err(e) => json!({"error": e}),
                    Ok(_) if suspects.is_empty() => json!({"skipped": "settings changed before guard acquired the lock"}),
                    Ok(mut st) => {
                        let preset = st.preset.clone();
                        let mut r = restore_entries(&mut st, Some(&suspects));
                        if let Err(e) = st.save() { r["state_error"] = json!(e); }
                        r["reason"] = json!(v);
                        if let Some(e) = record_history("guard", preset, &Value::Null, &r, None) { r["history_error"] = json!(e); }
                        r
                    }
                }
            }
            Err(e) => json!({"error": e}),
        };
        // Only a key whose every file read back as its original was rolled back; the others keep their
        // failed restore on record (and stay in the state for a later restore).
        let verified: Vec<String> = restored["per_key"].as_array().into_iter().flatten()
            .filter(|r| r["ok"].as_bool() == Some(true) && r["restored"].as_u64().unwrap_or(0) > 0)
            .filter_map(|r| r["key"].as_str().map(str::to_owned)).collect();
        if restored.get("skipped").is_none() && restored.get("error").is_none() {
            centurion_helpers::defaults::record_guard_event(&suspects, &verified);
        }
        let body = json!({"time": std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0),
                          "verdict": v, "keys": suspects, "verified_keys": verified, "restored": restored});
        let _ = write_root_file(GUARD_FILE, &serde_json::to_vec_pretty(&body).unwrap());
        // Warning level: the Health tab keeps it in its kernel-log history.
        let _ = fs::write("/dev/kmsg", format!("<4>centurion: autotune guard verdict {v}; verified restored files: {}\n", restored["restored"].as_u64().unwrap_or(0)));
        let _ = tune::write_debugfs_snapshot();
    }
    if let Ok(_l) = lock() {
        let mut owners = load_guard_owners();
        let before = owners.len();
        release_keys(&mut owners, generation);
        if owners.len() != before { let _ = write_root_file(GUARD_OWNERS, Value::Object(owners).to_string().as_bytes()); }
    }
}

fn restore_confirmed(r: &Value) -> bool {
    r["errors"].is_array() && !value_errors(r) && r["deferred"].as_u64().unwrap_or(0) == 0
}

/// The same for `end_game`, which does not wait for a sleeping device (RestoreEvidence::ends_game).
fn game_ended(r: &Value) -> bool {
    r["errors"].is_array() && !value_errors(r) && r["deferred"].as_u64().unwrap_or(0) == r["asleep"].as_u64().unwrap_or(0)
}

fn apply_readback_confirmed(r: &Value) -> bool {
    let expected = r["readback_expected"].as_u64().unwrap_or(0);
    r["ok"].as_bool() == Some(true) && r.get("skipped").is_none()
        && expected > 0 && r["readback_matched"].as_u64() == Some(expected)
        && r["readback_missing"].as_u64() == Some(0) && r["mismatch_count"].as_u64() == Some(0)
        && r["refused"].as_u64().unwrap_or(0) == 0
}

fn op_release(req: &Value) -> Value {
    let owner = session_owner(req);
    locked(|st| {
        // No game session (PRE failed / already released / pruned): a POST must
        // not restore manual or boot tuning that game mode never owned.
        if st.refcount() == 0 {
            return json!({"ok": true, "restored": false, "message": "no game session active"});
        }
        // Only the caller's own session, also when it is the only one: a second game whose PRE never
        // opened a session (authorization timed out, preset not approved) still runs its POST, and that
        // POST used to end the running game's session and take its tuning away. An untracked caller
        // (no launcher above it) can only end an untracked session.
        let idx = st.sessions.iter().position(|s| owner.0.is_some() && *s == owner)
            .or_else(|| st.sessions.iter().position(|s| s.0.is_none()));
        let Some(i) = idx else {
            return json!({"ok": true, "restored": false,
                "message": format!("no game session of this launcher is active ({} other game(s) running)", st.refcount())});
        };
        if st.refcount() > 1 {
            st.sessions.remove(i);
            return json!({"ok": true, "restored": false, "message": format!("{} game(s) still running", st.refcount())});
        }
        let r = end_game(st);
        let ok = game_ended(&r);
        json!({"ok": ok, "restored": true, "results": [r], "error": (!ok).then_some("some values could not be restored")})
    })
}

fn restore_scope(req: &Value) -> Result<Option<Vec<String>>, &'static str> {
    match req["op"].as_str() {
        Some("restore") if req["keys"].is_null() => Ok(None),
        Some("restore_keys") => {
            let a = req["keys"].as_array().filter(|a| !a.is_empty() && a.len() <= TUNABLES.len())
                .ok_or("restore_keys requires a nonempty array of known keys")?;
            let mut keys = Vec::new();
            for v in a {
                let k = v.as_str().filter(|k| tune::find(k).is_some()).ok_or("unknown restore key")?;
                if keys.iter().any(|x: &String| x == k) { return Err("duplicate restore key"); }
                keys.push(k.to_owned());
            }
            Ok(Some(keys))
        }
        _ => Err("invalid restore scope"),
    }
}

fn op_restore(req: &Value) -> Value {
    let keys = match restore_scope(req) {
        Ok(keys) => keys,
        Err(e) => return json!({"ok": false, "error": e}),
    };
    locked_mode(keys.is_none(), |st| {
        let r = restore_entries(st, keys.as_deref());
        let ok = restore_confirmed(&r);
        json!({"ok": ok, "results": [r], "error": (!ok).then_some("some values could not be restored")})
    })
}

/// Back to the boot defaults centurion-boot-guard captured (defaults.json): first everything Centurion changed goes
/// back (ends game mode), then every knob in the snapshot is written to its boot value, including what TLP
/// or another tool changed after the snapshot. The root-owned snapshot is the only source of values.
fn op_restore_defaults() -> Value {
    let Some(d) = centurion_helpers::defaults::load() else {
        return json!({"ok": false, "error": "no boot-default snapshot yet: centurion-boot-guard writes it early in every boot (enable the centurion-boot-guard service and reboot)"});
    };
    // Snapshots written before capture() filtered them can hold "mixed" / 0-byte dirty limits: not values.
    let values = without_shadowed(d.values.iter()
        .filter(|(k, v)| tune::find(k).is_some_and(|t| !tune::bound_storage(t) && centurion_helpers::defaults::storable(t, v)))
        .map(|(k, v)| (k.clone(), json!(v))).collect());
    if values.is_empty() { return json!({"ok": false, "error": "the boot-default snapshot holds no known settings"}); }
    locked_mode(true, |st| {
        let r = restore_entries(st, None);
        if !restore_confirmed(&r) {
            return json!({"ok": false, "results": [r], "error": "restore of saved originals incomplete; boot defaults not applied"});
        }
        let (rows, mut results) = vet(&values, false);
        let (written, held) = write_rows(st, rows, false, Rule::Stay, &StorageStamps::new());
        let all_ok = held && !results.iter().any(failed);
        results.extend(written);
        let verified: std::collections::BTreeSet<&str> = results.iter().filter(|x| apply_readback_confirmed(x))
            .filter_map(|x| x["key"].as_str()).collect();
        let failed: Vec<String> = values.keys().filter(|k| !verified.contains(k.as_str())).cloned().collect();
        // Only a fully verified row may release its recovery originals.
        st.baseline.retain(|(k, _, _)| !verified.contains(k.as_str()));
        if st.baseline.is_empty() { st.sessions.clear(); st.game = None; st.preset = None; st.partial.clear(); st.source = None; }
        let written: u64 = results.iter().filter_map(|x| x["written"].as_u64()).sum();
        let restore_ok = restore_confirmed(&r);
        let ok = all_ok && restore_ok && failed.is_empty();
        json!({"ok": ok, "results": [r], "applied": results, "written": written, "failed": failed,
               "snapshot": {"clean": d.clean, "kernel": d.kernel, "keys": values.len()},
               "error": (!ok).then_some("some settings could not be returned to their boot default")})
    })
}

/// `calibrate_now`: a calibration measures every knob from the boot state, so with `"restore"` ("defaults": the
/// values centurion-boot-guard captured, "originals": what Centurion changed) the settings go back first, under the
/// same authorization. `"recover"`: first what an interrupted calibration left. `"reapply"`: the approved preset that
/// was active is applied again when the calibration ends. The request is checked before anything is written.
fn start_calibration(req: &Value) -> Result<Value, String> {
    use centurion_helpers::caljob;
    caljob::check(req)?;
    let mut req = req.clone();
    if let Some(o) = req.as_object_mut() { o.remove("reapply_preset"); }
    if req["recover"] == true { caljob::recover()?; }
    let mut from = Value::Null;
    if let Some(how) = req["restore"].as_str() {
        if !matches!(how, "defaults" | "originals") { return Err("restore must be \"defaults\" or \"originals\"".into()); }
        let before = locked(|st| json!({"ok": true, "refcount": st.refcount(), "preset": st.preset}));
        if before["ok"] != true { return Err(before["error"].as_str().unwrap_or("the active settings could not be read").to_owned()); }
        if before["refcount"].as_u64().unwrap_or(0) > 0 { return Err("a game is running: close it before a calibration".into()); }
        let defaults = how == "defaults" && centurion_helpers::defaults::load().is_some();
        if req["reapply"] == true { if let Some(name) = before["preset"].as_str().filter(|n| store_preset(n).is_ok()) { req["reapply_preset"] = json!(name); } }
        from = calibration_baseline(defaults)?;
    }
    let mut status = caljob::start(&req).map_err(|e| if from.is_null() { e } else { format!("{e} (the settings are back at their defaults)") })?;
    if !from.is_null() { status["restored"] = from; }
    Ok(status)
}

/// Everything back to the boot defaults, or to the recorded originals. An error names what stays changed: a
/// calibration refuses to start over it (`preset_baseline` in centurion-calibrate).
fn calibration_baseline(defaults: bool) -> Result<Value, String> {
    let left = |r: &Value| -> Vec<String> {
        r["state"]["keys"].as_array().into_iter().flatten().filter_map(Value::as_str).filter(|k| *k != "pci.latency_timer").map(str::to_owned).collect()
    };
    let originals = || op_restore(&json!({"op": "restore"}));
    let mut r = if defaults { op_restore_defaults() } else { originals() };
    let failed = r["failed"].clone();
    // A default that could not be written keeps its original on record: put that one back instead.
    if defaults && !left(&r).is_empty() { r = originals(); }
    let _ = tune::write_debugfs_snapshot();
    centurion_helpers::stability::record_now();
    if !r["state"].is_object() { return Err(r["error"].as_str().unwrap_or("the settings could not be restored").to_owned()); }
    let left = left(&r);
    if !left.is_empty() { return Err(format!("these settings could not be put back, so a calibration cannot start: {}", left.join(", "))); }
    Ok(json!({"from": if defaults { "defaults" } else { "originals" }, "failed": failed}))
}

/// The snapshot rows to write back. A key that a global key of the same snapshot covers (tune::SHADOWS: blk.scheduler
/// over blk.nvme1.scheduler, ...) is not one: apply leaves it out with a "skipped" result that carries no readback,
/// so it was never "verified" and every return to the boot defaults reported it as one that could not be written back.
fn without_shadowed(mut values: Map<String, Value>) -> Map<String, Value> {
    for (key, _) in tune::shadowed(&values) { values.remove(key); }
    values
}

/// Real uid of `pid` from /proc/<pid>/status.
fn proc_ruid(pid: i32) -> Option<u32> {
    let s = fs::read_to_string(format!("/proc/{pid}/status")).ok()?;
    s.lines().find_map(|l| l.strip_prefix("Uid:"))?.split_whitespace().next()?.parse().ok()
}

/// Owner of a game session: `owner_pid` from the request (centurion-gamemode sends
/// the process that lives as long as the game), accepted only if it belongs to
/// the user pkexec authenticated. Anything else is an untracked session, which
/// behaves exactly like the old plain refcount.
fn session_owner(req: &Value) -> (Option<i32>, Option<u64>) {
    let Some(pid) = req["owner_pid"].as_i64().and_then(|p| i32::try_from(p).ok()).filter(|p| *p > 1) else { return (None, None) };
    let caller = match std::env::var("PKEXEC_UID") {
        Ok(v) => match v.parse::<u32>() { Ok(u) => Some(u), Err(_) => return (None, None) },
        Err(_) => None, // run by root directly (tests, scripts)
    };
    if let Some(uid) = caller { if proc_ruid(pid) != Some(uid) { return (None, None); } }
    match proc_start_time(pid) { Some(t) => (Some(pid), Some(t)), None => (None, None) }
}

fn op_boost(req: &Value) -> Value {
    let Some(nice) = req["nice"].as_i64().filter(|n| (-20..=-1).contains(n)) else {
        return json!({"ok": false, "error": "nice must be an integer in -20..-1"});
    };
    // pkexec execs us in place (polkit >= 0.106; it also sets PKEXEC_UID
    // after clearing the environment, so the caller cannot forge it), so our parent is the program that ran pkexec.
    // Only that process is boosted, and only if it belongs to the user pkexec
    // authenticated (PKEXEC_UID is set by pkexec itself, not by the caller).
    let ppid = unsafe { libc::getppid() };
    let Some(caller) = std::env::var("PKEXEC_UID").ok().and_then(|v| v.parse::<u32>().ok()) else {
        return json!({"ok": false, "error": "boost is only available through pkexec"});
    };
    // While `ppid` is still our parent its PID cannot be recycled (a dead
    // parent reparents us before its PID is freed), so re-checking getppid()
    // right before each privileged step pins the target: a caller that exits
    // mid-request can never make root renice an unrelated process that
    // happened to reuse the number.
    let still_parent = || unsafe { libc::getppid() } == ppid;
    if ppid <= 1 || caller == 0 || proc_ruid(ppid) != Some(caller) || !still_parent() {
        return json!({"ok": false, "error": "caller process does not belong to the authenticated user"});
    }
    if unsafe { libc::setpriority(libc::PRIO_PROCESS, ppid as libc::id_t, nice as libc::c_int) } != 0 {
        return json!({"ok": false, "error": format!("setpriority: {}", std::io::Error::last_os_error())});
    }
    let ag = req["autogroup"].as_bool().unwrap_or(false).then(|| {
        still_parent() && fs::OpenOptions::new().write(true).custom_flags(libc::O_CLOEXEC | libc::O_NOFOLLOW)
        .open(format!("/proc/{ppid}/autogroup"))
        .and_then(|mut f| std::io::Write::write_all(&mut f, nice.to_string().as_bytes())).is_ok()
    });
    json!({"ok": true, "pid": ppid, "nice": nice, "autogroup": ag})
}

/// Moves the process that ran pkexec (centurion-gamemode RUN/WRAP, which then
/// starts the game) into the game CPU partition: every CPU except the
/// soft-parked CCD `park`. Only while a game session holds game mode, so the
/// release that ends it also removes the partition.
fn op_isolate_join(req: &Value) -> Value {
    let park = req["park"].as_str().filter(|s| !s.is_empty() && s.len() <= 16);
    if req["park"].is_string() && park.is_none() { return json!({"ok": false, "error": "park must name a CCD"}); }
    // cpu.weight of the game cgroup against the rest of the system (default 100).
    let weight = req["weight"].as_u64().filter(|w| (1..=10_000).contains(w)).map(|w| w as u32);
    if !req["weight"].is_null() && weight.is_none() { return json!({"ok": false, "error": "weight must be in 1..10000"}); }
    let uclamp_min = req["uclamp_min"].as_u64().filter(|n| *n <= 1024).map(|n| n as u32);
    let uclamp_max = req["uclamp_max"].as_u64().filter(|n| *n <= 1024).map(|n| n as u32);
    if (!req["uclamp_min"].is_null() && uclamp_min.is_none()) || (!req["uclamp_max"].is_null() && uclamp_max.is_none())
        || uclamp_min.unwrap_or(0) > uclamp_max.unwrap_or(1024) {
        return json!({"ok": false, "error": "uclamp values must be 0..1024, minimum <= maximum"});
    }
    let memory_low_mb = req["memory_low_mb"].as_u64().filter(|n| *n <= 65536);
    if !req["memory_low_mb"].is_null() && memory_low_mb.is_none() { return json!({"ok": false, "error": "memory_low_mb must be 0..65536"}); }
    let memory_low = memory_low_mb.map(|n| n * 1024 * 1024);
    if let Some(low) = memory_low {
        let ram = fs::read_to_string("/proc/meminfo").ok().and_then(|s| s.lines()
            .find(|line| line.starts_with("MemTotal:"))?.split_whitespace().nth(1)?.parse::<u64>().ok())
            .unwrap_or(0).saturating_mul(1024);
        if ram == 0 || low > ram / 2 { return json!({"ok": false, "error": "memory.low cannot exceed half of physical RAM"}); }
    }
    // Share of the L3 ways kept for the game through resctrl (the rest of the system gets the remainder).
    let l3_reserve = req["l3_reserve_pct"].as_u64().filter(|n| (10..=90).contains(n)).map(|n| n as u32);
    if !req["l3_reserve_pct"].is_null() && l3_reserve.is_none() { return json!({"ok": false, "error": "l3_reserve_pct must be in 10..90"}); }
    let cgroup_policy = park.is_some() || weight.is_some() || uclamp_min.is_some() || uclamp_max.is_some() || memory_low.is_some();
    if !cgroup_policy && l3_reserve.is_none() {
        return json!({"ok": false, "error": "no game cgroup policy requested"});
    }
    let ppid = unsafe { libc::getppid() };
    let Some(caller) = std::env::var("PKEXEC_UID").ok().and_then(|v| v.parse::<u32>().ok()) else {
        return json!({"ok": false, "error": "isolate_join is only available through pkexec"});
    };
    if ppid <= 1 || caller == 0 || proc_ruid(ppid) != Some(caller) {
        return json!({"ok": false, "error": "caller process does not belong to the authenticated user"});
    }
    locked(|st| {
        if st.source.as_deref() != Some("game") || st.refcount() == 0 {
            return json!({"ok": false, "error": "game mode is not active"});
        }
        let mut cpus: Vec<usize> = Vec::new();
        if let Some(park) = park {
            let groups = tune::ccx_groups();
            let Some(pg) = tune::resolve_ccd(&groups, park) else {
                return json!({"ok": false, "error": format!("'{park}' does not resolve to an online CCD")});
            };
            cpus = groups.iter().flat_map(|g| g.cpus.iter().copied()).filter(|c| !pg.cpus.contains(c)).collect();
            cpus.sort_unstable();
        }
        // Another game can supply a RUN preset while the original scene is still active.
        // From here on the last release must tear down any isolation it created.
        if let Some(g) = st.game.as_mut() { g.scene_only = false; }
        if cgroup_policy {
            if let Err(e) = centurion_helpers::isolate::setup(&cpus, weight, uclamp_min, uclamp_max, memory_low) { return json!({"ok": false, "error": e}); }
        }
        // The cache group is independent of the cgroup: when it cannot be had, the rest still applies.
        let l3 = l3_reserve.map(centurion_helpers::resctrl::setup);
        // Same PID-reuse pin as boost: only while the caller is still our parent.
        if unsafe { libc::getppid() } != ppid { return json!({"ok": false, "error": "caller exited"}); }
        let joined = if cgroup_policy { centurion_helpers::isolate::join(ppid) } else { Ok(()) };
        let l3 = match l3 { Some(Ok(())) => Some(centurion_helpers::resctrl::join(ppid)), other => other };
        match (joined, l3) {
            (Err(e), _) => json!({"ok": false, "error": e}),
            (Ok(()), Some(Err(e))) if !cgroup_policy => json!({"ok": false, "error": e}),
            (Ok(()), l3) => json!({"ok": true, "pid": ppid, "cpus": tune::fmt_cpu_list(&cpus),
                                   "l3": l3.as_ref().map(|r| r.is_ok()), "l3_error": l3.and_then(|r| r.err())}),
        }
    })
}

fn preset_file(name: &str) -> Option<String> { tune::valid_preset_name(name).then(|| format!("{PRESET_DIR}/{name}.json")) }

/// The approved values of a preset; they are validated again knob by knob when applied.
fn preset_omissions(record: &Value, approved: &Map<String, Value>) -> Vec<String> {
    let submitted = record["submitted_values_json"].as_str()
        .and_then(|text| serde_json::from_str::<Map<String, Value>>(text).ok());
    submitted.into_iter().flatten()
        .filter_map(|(key, _)| (!approved.contains_key(&key)).then_some(key)).collect()
}

struct ApprovedPreset {
    values: Map<String, Value>,
    omitted: Vec<String>,
    storage_targets: Value,
}

fn store_preset(name: &str) -> Result<ApprovedPreset, String> {
    let file = preset_file(name).ok_or("invalid preset name")?;
    let text = read_root_file(&file, 256 * 1024).ok_or_else(|| format!(
        "preset '{name}' has no readable approved copy (save it in Centurion → Optimizations)"))?;
    let v: Value = serde_json::from_str(&text).map_err(|e| format!("preset '{name}': {e}"))?;
    let values = v["values"].as_object().cloned().ok_or_else(|| format!("preset '{name}' has no values"))?;
    let omitted = preset_omissions(&v, &values);
    Ok(ApprovedPreset { values, omitted, storage_targets: v["storage_targets"].clone() })
}

/// None means this is the first game and its optional tuning can now be applied.
/// Even a scene-only game needs an empty layer, otherwise end_game would restore
/// the entire manual/boot baseline as if this were a legacy session.
fn begin_game(st: &mut State, owner: (Option<i32>, Option<u64>), scene_only: bool) -> Option<Value> {
    if st.refcount() >= MAX_REFCOUNT { return Some(json!({"ok": false, "error": "too many concurrent game sessions"})); }
    st.sessions.push(owner);
    if st.refcount() > 1 {
        return Some(json!({"ok": true, "applied": false,
            "message": format!("game mode already active ({} games running)", st.refcount())}));
    }
    st.game = Some(GameLayer { scene_only, preset: st.preset.clone(), partial: std::mem::take(&mut st.partial), source: st.source.clone(), ..Default::default() });
    st.source = Some("game".into());
    None
}

fn op_apply_preset(req: &Value, scene_apply: bool) -> Value {
    if !scene_apply && req["mode"] == "game" && req["scene_only"] == true && req.get("preset") == Some(&Value::Null) {
        // Only acquire a reference. Do not run preset writes, replace or reset.
        let owner = session_owner(req);
        return locked(|st| begin_game(st, owner, true).unwrap_or_else(|| json!({
            "ok": true, "applied": false, "message": "game scene active without a game preset"
        })));
    }
    let mode = if scene_apply { "manual" } else { req["mode"].as_str().unwrap_or("manual") };
    let ApprovedPreset { mut values, omitted, storage_targets } = match req["preset"].as_str() {
        Some(n) => match store_preset(n) { Ok(record) => record, Err(e) => return json!({"ok": false, "error": e}) },
        // No preset + replace (a scene that resets tuning): restore what the previous preset had set.
        None if req["preset"].is_null() && (scene_apply || (mode == "manual" && req["replace"].as_bool() == Some(true))) => ApprovedPreset { values: Map::new(), omitted: Vec::new(), storage_targets: Value::Null },
        None => return json!({"ok": false, "error": "preset must be a name"}),
    };
    let stripped = strip_auto_home(&req["preset"], &mut values);
    let parked = if mode == "game" && req["soft_park"].as_bool().unwrap_or(false) { tune::soft_park_values(&mut values) } else { None };
    let strict = req["strict"] == true || req["require_verified"] == true;
    let review = if strict { StorageReview::Preset } else { StorageReview::Forced };
    let mut r = apply_with(&values, req, scene_apply, &storage_targets, review);
    if let (Some(role), true) = (parked, r.is_object()) { r["parked"] = json!(role); }
    let mut omitted = omitted;
    omitted.extend(r["storage_omitted_keys"].as_array().into_iter().flatten().filter_map(|v| v.as_str().map(str::to_owned)));
    if !omitted.is_empty() { r["approval_omitted_keys"] = json!(omitted); }
    note_stripped(r, stripped)
}

/// tune-helper only: validates and stores presets (all-or-nothing). One preset {name, values} or a batch {presets: {name: values}}.
/// "force":true (one preset): refused values are left out and reported in "dropped" instead of refusing the preset.
fn op_preset_save(req: &Value) -> Value {
    let mut items: Vec<(String, &Map<String, Value>)> = Vec::new();
    if let Some(ps) = req["presets"].as_object() {
        if ps.len() > 64 { return json!({"ok": false, "error": "too many presets"}); }
        for (n, v) in ps {
            let Some(m) = v.as_object() else { return json!({"ok": false, "error": format!("{n}: values must be an object")}) };
            items.push((n.clone(), m));
        }
    } else if let Some(m) = req["values"].as_object() {
        items.push((req["name"].as_str().unwrap_or("").to_owned(), m));
    } else {
        return json!({"ok": false, "error": "values must be an object (or presets an object of objects)"});
    }
    let force = req["force"] == true;
    if force && req["presets"].is_object() { return json!({"ok": false, "error": "only one preset at a time can be approved with force"}); }
    let mut prepared: Vec<(String, Vec<u8>)> = Vec::new();
    let mut dropped = Vec::new();
    for (n, m) in &items {
        let Some(file) = preset_file(n) else { return json!({"ok": false, "error": format!("invalid preset name '{n}'")}) };
        if m.len() > TUNABLES.len() { return json!({"ok": false, "error": format!("{n}: too many values")}); }
        let bindings = if req["presets"].is_object() { &req["preset_storage_targets"][n] } else { &req["storage_targets"] };
        match approval_record(m, bindings, force) {
            Ok(Approval { record, dropped: d, .. }) => {
                dropped.extend(d.into_iter().map(|mut x| { x["preset"] = json!(n); x }));
                let body = serde_json::to_vec_pretty(&record).unwrap();
                if body.len() > 256 * 1024 {
                    return json!({"ok": false, "error": format!("{n}: approval record exceeds the preset size limit")});
                }
                prepared.push((file, body));
            }
            Err(mut refusal) => {
                refusal["preset"] = json!(n);
                return refusal;
            }
        }
    }
    // What was stored before the record existed counts as confirmed, what is approved now does not.
    let _ = risk_record();
    if let Err(e) = secure_dir(ETC_DIR).and_then(|_| secure_dir(PRESET_DIR)) { return json!({"ok": false, "error": e}); }
    for (file, body) in &prepared {
        if let Err(e) = write_root_file(file, body) { return json!({"ok": false, "error": e}); }
    }
    let mut out = json!({"ok": true, "saved": prepared.len()});
    if !dropped.is_empty() { out["dropped"] = Value::Array(dropped); }
    out
}

struct Approval {
    record: Value,
    dropped: Vec<Value>,
    /// Keys left out by the storage review (unbound, retired or expired targets).
    omitted: Vec<String>,
}

/// The approval record preset_save stores for these submitted values and storage bindings, as this version
/// builds it: validation, safety audit and storage review. Err is the refusal sent back.
/// `force`: what this computer refuses is left out, as the user decided. The record says so, to be judged the same way later.
fn approval_record(submitted: &Map<String, Value>, bindings: &Value, force: bool) -> Result<Approval, Value> {
    let (mut c, d) = if force { tune::clean_values_forced(submitted) } else { clean_values(submitted) }.map_err(|rej| json!({"ok": false, "error": "invalid values", "results": rej}))?;
    let (_, omitted) = storage_preflight(&mut c, bindings, if force { StorageReview::Forced } else { StorageReview::Preset }, None)
        .map_err(|error| json!({"ok": false, "error": error}))?;
    let mut dropped: Vec<Value> = omitted.iter().map(|key| json!({"key": key, "error": "storage target needs review"})).collect();
    dropped.extend(d);
    let targets = storage_targets_for(&c, bindings);
    let mut record = json!({"values": c, "storage_targets": targets});
    if force { record["forced"] = json!(true); }
    if record["values"].as_object() != Some(submitted) {
        record["submitted_values_json"] = json!(serde_json::to_string(submitted).unwrap());
    }
    Ok(Approval { record, dropped, omitted })
}

/// Why an approved copy is no longer what this version approves from the same submitted values (None: it still is).
/// An update that changes validation, the safety audit or the storage identity makes an earlier approval stale.
/// A session-bound storage target that expired with its boot is no change: apply leaves that key out by design.
fn stale_approval(record: &Value) -> Result<Option<String>, &'static str> {
    let stored = record["values"].as_object().ok_or("the approved copy has no values")?;
    let submitted = match record.get("submitted_values_json") {
        None => stored.clone(),
        Some(text) => match text.as_str().and_then(|t| serde_json::from_str::<Map<String, Value>>(t).ok()) {
            Some(values) => values,
            None => return Err("the approved copy cannot be read"),
        },
    };
    if submitted.len() > TUNABLES.len() { return Ok(Some("too many values".into())); }
    let stored_targets = record["storage_targets"].as_object().cloned().unwrap_or_default();
    let now = match approval_record(&submitted, &record["storage_targets"], record["forced"] == true) {
        Ok(now) => now,
        Err(refusal) => {
            let keys: Vec<&str> = refusal["results"].as_array().into_iter().flatten().filter_map(|r| r["key"].as_str()).collect();
            let error = refusal["error"].as_str().unwrap_or("refused");
            return Ok(Some(if keys.is_empty() { error.to_owned() } else { format!("{error}: {}", keys.join(", ")) }));
        }
    };
    let expired: Vec<String> = now.omitted.iter()
        .filter(|key| stored_targets.get(*key).and_then(Value::as_str).is_some_and(|t| t.starts_with("session-")))
        .cloned().collect();
    let mut was = stored.clone();
    let mut was_targets = stored_targets;
    was.retain(|key, _| !expired.contains(key));
    was_targets.retain(|key, _| !expired.contains(key));
    let values = now.record["values"].as_object().cloned().unwrap_or_default();
    let targets = now.record["storage_targets"].as_object().cloned().unwrap_or_default();
    let mut changed: Vec<&str> = was.keys().chain(values.keys())
        .filter(|key| was.get(*key) != values.get(*key) || was_targets.get(*key) != targets.get(*key))
        .map(String::as_str).collect();
    changed.sort_unstable();
    changed.dedup();
    Ok((!changed.is_empty()).then(|| format!("this version approves different values for: {}", changed.join(", "))))
}

/// Any user, read-only: whether each approved copy in the preset store is still current (stale_approval).
/// "sha256" names the exact copy checked, so a later approval is not taken for this one.
fn op_preset_check() -> Value {
    let _pass = tune::read_pass();
    let mut out = check_preset_dir(Path::new(PRESET_DIR));
    if out["ok"] == true {
        if let Some(boot) = check_boot_copy(Path::new(BOOT_FILE)) { out["boot"] = boot; }
    }
    out
}

/// Any user, read-only: what would become of these values, one row per setting in the form of an apply reply. Whether a
/// risky value is confirmed is not part of it: describe says that.
fn op_check_values(req: &Value) -> Value {
    let _pass = tune::read_pass();
    let Some(values) = req["values"].as_object().filter(|v| v.len() <= TUNABLES.len()) else { return json!({"ok": false, "error": "values must be an object"}) };
    let ending = values.get("sched.ext").is_some_and(|v| v == "none");
    let (mut rows, mut results) = vet(values, centurion_helpers::scx::active() && !ending);
    relate(&mut rows, &mut results);
    results.extend(rows.iter().map(|r| match &r.asked {
        Some(asked) => { let mut row = Refusal::new(Code::Rounded, "").tried(asked.as_str()).now(Some(r.value.clone())).to_row(r.t.key); row["value"] = json!(r.value); row }
        None => json!({"key": r.t.key, "ok": true, "value": r.value}),
    }));
    json!({"ok": true, "results": results})
}

/// The startup preset is a copy of its own: approving the preset again does not renew it. None: none is set.
fn check_boot_copy(file: &Path) -> Option<Value> {
    if fs::symlink_metadata(file).is_err_and(|error| error.kind() == std::io::ErrorKind::NotFound) { return None; }
    let text = file.to_str().and_then(|file| read_root_file(file, 256 * 1024));
    let mut out = checked_preset(text.as_deref());
    out["preset"] = text.and_then(|t| serde_json::from_str::<Value>(&t).ok()).map_or(Value::Null, |v| json!(valid_preset(&v["preset"])));
    Some(out)
}

fn check_preset_dir(dir: &Path) -> Value {
    match fs::read_dir(dir) {
        Ok(entries) => check_preset_entries(entries.map(|entry| entry.map(|entry| entry.path()))),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => json!({"ok": true, "presets": {}}),
        Err(error) => json!({"ok": false, "error": format!("cannot open the approved preset store: {error}")}),
    }
}

fn check_preset_entries(entries: impl IntoIterator<Item = std::io::Result<PathBuf>>) -> Value {
    let mut presets = Map::new();
    for entry in entries {
        let path = match entry {
            Ok(path) => path,
            Err(error) => return json!({"ok": false, "error": format!("cannot enumerate the approved preset store: {error}")}),
        };
        if !path.extension().is_some_and(|extension| extension == "json") { continue; }
        let Some(name) = path.file_stem().and_then(|s| s.to_str()).filter(|n| tune::valid_preset_name(n)) else { continue };
        let text = path.to_str().and_then(|file| read_root_file(file, 256 * 1024));
        presets.insert(name.to_owned(), checked_preset(text.as_deref()));
    }
    json!({"ok": true, "presets": presets})
}

fn checked_preset(text: Option<&str>) -> Value {
    let Some(text) = text else {
        return json!({"current": null, "reason": "the approved copy cannot be read"});
    };
    let digest: String = centurion_helpers::bootlogo::sha256(text.as_bytes()).iter().map(|b| format!("{b:02x}")).collect();
    let result = serde_json::from_str::<Value>(text)
        .map_err(|_| "the approved copy cannot be read")
        .and_then(|record| stale_approval(&record));
    match result {
        Ok(None) => json!({"current": true, "sha256": digest}),
        Ok(Some(reason)) => json!({"current": false, "sha256": digest, "reason": reason}),
        Err(reason) => json!({"current": null, "sha256": digest, "reason": reason}),
    }
}

/// Safety audit of every stored preset and the boot preset (read-only).
fn op_audit() -> Value {
    let ctx = autotune::AuditCtx::live();
    let mut found = Vec::new();
    let mut files: Vec<String> = fs::read_dir(PRESET_DIR).into_iter().flatten().flatten()
        .map(|e| e.path().to_string_lossy().into_owned()).filter(|p| p.ends_with(".json")).collect();
    files.sort();
    files.push(BOOT_FILE.to_owned());
    for f in files {
        let Some(v) = read_root_file(&f, 256 * 1024).and_then(|s| serde_json::from_str::<Value>(&s).ok()) else { continue };
        for (path, i) in autotune::audit_tree(&v, &ctx) {
            let mut j = i.to_json();
            j["file"] = json!(f);
            j["path"] = json!(path);
            found.push(j);
        }
    }
    json!({"ok": true, "issues": found})
}

fn op_preset_delete(req: &Value) -> Value {
    let Some(file) = req["name"].as_str().and_then(preset_file) else { return json!({"ok": false, "error": "invalid preset name"}) };
    match fs::remove_file(&file) {
        Ok(()) => json!({"ok": true}),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => json!({"ok": true}),
        Err(e) => json!({"ok": false, "error": format!("{file}: {e}")}),
    }
}

fn storage_targets_for(values: &Map<String, Value>, bindings: &Value) -> Map<String, Value> {
    values.keys().filter_map(|key| {
        let target = bindings.get(key)?.as_str()?;
        tune::find(key).filter(|t| tune::bound_storage(t))?;
        Some((key.clone(), json!(target)))
    }).collect()
}

fn op_set_boot(req: &Value) -> Value {
    let _ = risk_record();
    if let Err(e) = secure_dir(ETC_DIR) { return json!({"ok": false, "error": e}); }
    match &req["values"] {
        Value::Null => match fs::remove_file(BOOT_FILE) {
            Ok(()) => json!({"ok": true, "boot": null}),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => json!({"ok": true, "boot": null}),
            Err(e) => json!({"ok": false, "error": format!("{BOOT_FILE}: {e}")}),
        },
        Value::Object(values) => {
            let force = req["force"] == true;
            let (mut clean, mut dropped) = match if force { tune::clean_values_forced(values) } else { clean_values(values) } {
                Ok(x) => x,
                Err(rejected) => return json!({"ok": false, "error": "invalid values", "results": rejected}),
            };
            let bindings = &req["storage_targets"];
            let (_, unbound) = match storage_preflight(&mut clean, bindings, StorageReview::Preset, None) {
                Ok(bound) => bound,
                Err(error) => return json!({"ok": false, "error": error}),
            };
            if !unbound.is_empty() {
                return json!({"ok": false, "error": format!("Review these boot storage targets first: {}", unbound.join(", "))});
            }
            let targets = storage_targets_for(&clean, bindings);
            if targets.values().any(|token| token.as_str().is_some_and(|s| s.starts_with("session-"))) {
                return json!({"ok": false, "error": "a selected filesystem can be identified only for this boot"});
            }
            dropped.extend(values.keys().filter(|k| k.starts_with("f2fs.") && tune::RETIRED_KEYS.contains(&k.as_str()))
                .map(|key| json!({"key": key, "error": "legacy slot retired"})));
            let body = json!({"preset": valid_preset(&req["preset"]), "values": clean, "storage_targets": targets});
            match write_root_file(BOOT_FILE, &serde_json::to_vec_pretty(&body).unwrap()) {
                Ok(()) => {
                    let mut out = json!({"ok": true, "boot": body});
                    if !dropped.is_empty() { out["dropped"] = Value::Array(dropped); }
                    out
                }
                Err(e) => json!({"ok": false, "error": e}),
            }
        }
        _ => json!({"ok": false, "error": "values must be an object or null"}),
    }
}

const NM_DROPIN_DIR: &str = "/etc/NetworkManager/conf.d";
const NM_DROPIN: &str = "/etc/NetworkManager/conf.d/90-centurion-wifi-powersave.conf";
const NM_DROPIN_BODY: &str = "# Written by Centurion: Wi-Fi/Bluetooth power-management master switch.\n[connection]\nwifi.powersave = 2\n";

/// {"op":"set_wireless_pm_lock","on":bool}: root-owned marker read by every apply/restore path.
/// NetworkManager re-applies its own Wi-Fi power-save setting on each (re)connect, so while
/// the switch is on it also gets a drop-in that disables it (removed again when switched off).
fn op_set_wireless_pm_lock(req: &Value) -> Value {
    let Some(on) = req["on"].as_bool() else { return json!({"ok": false, "error": "on must be true or false"}) };
    let _l = match lock() { Ok(l) => l, Err(e) => return json!({"ok": false, "error": e}) };
    if let Err(e) = secure_dir(ETC_DIR) { return json!({"ok": false, "error": e}); }
    let mut warnings: Vec<String> = Vec::new();
    if on {
        if let Err(e) = write_root_file(tune::WIRELESS_PM_LOCK, b"1\n") { return json!({"ok": false, "error": e}); }
        if Path::new(NM_DROPIN_DIR).is_dir() {
            if let Err(e) = write_root_file(NM_DROPIN, NM_DROPIN_BODY.as_bytes()) { warnings.push(e); }
        }
    } else {
        match fs::remove_file(tune::WIRELESS_PM_LOCK) {
            Ok(()) => {}
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return json!({"ok": false, "error": format!("{}: {e}", tune::WIRELESS_PM_LOCK)}),
        }
        if read_root_file(NM_DROPIN, 4096).as_deref() == Some(NM_DROPIN_BODY) { let _ = fs::remove_file(NM_DROPIN); }
    }
    warnings.extend(tune::enforce_wireless_pm());
    json!({"ok": true, "wireless_pm_lock": on, "warnings": warnings})
}

fn boot_preset() -> Option<Value> {
    read_root_file(BOOT_FILE, 256 * 1024).and_then(|s| serde_json::from_str(&s).ok())
}

// Evidence only: a separate nonblocking lock prevents interleaved receipts.
// Failure to record must never disable tuning or the existing restore path.
// A pending record survives a killed process for the remainder of this boot.
struct BootReceipt { _lock: fs::File, record: Value }
fn receipt_time() -> Option<u64> {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).ok().map(|d| d.as_secs())
}
fn valid_receipt_boot(id: &str) -> bool {
    id.len() == 36 && id.bytes().enumerate().all(|(i, b)|
        if [8, 13, 18, 23].contains(&i) { b == b'-' } else { b.is_ascii_hexdigit() })
        && id.bytes().any(|b| b.is_ascii_hexdigit() && b != b'0')
}
fn save_boot_receipt(record: &Value) -> Result<(), String> {
    let bytes = serde_json::to_vec(record).map_err(|e| e.to_string())?;
    if bytes.len() > BOOT_RECEIPT_LIMIT { return Err("boot receipt exceeds size limit".into()); }
    write_root_file(BOOT_RECEIPT, &bytes)
}
impl BootReceipt {
    fn begin() -> Result<Self, String> {
        secure_dir(RUN_DIR)?; secure_dir(STATE_DIR)?;
        let f = fs::OpenOptions::new().create(true).read(true).write(true).mode(0o600)
            .custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC | libc::O_NONBLOCK).open(BOOT_RECEIPT_LOCK)
            .map_err(|e| e.to_string())?;
        if !f.metadata().map_err(|e| e.to_string())?.is_file() { return Err("invalid boot receipt lock".into()); }
        if unsafe { libc::flock(f.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 { return Err("another boot receipt is active".into()); }
        let boot = centurion_helpers::bootguard::boot_id();
        if !valid_receipt_boot(&boot) { return Err("boot identity unavailable".into()); }
        let record = json!({"version":1,"boot_id":boot,"started":receipt_time(),"phase":"pending"});
        save_boot_receipt(&record)?;
        Ok(Self { _lock:f, record })
    }
    fn complete(mut self, out: &Value) -> Result<(), String> {
        self.record["phase"] = json!("returned");
        self.record["finished"] = json!(receipt_time());
        for field in ["ok","applied","boot_preset_name","boot_requested","message"] {
            if let Some(v) = out.get(field) { self.record[field] = v.clone(); }
        }
        self.record["has_error"] = json!(out["error"].is_string());
        self.record["wake_error_count"] = json!(out["boot_wake_errors"].as_array().map_or(0, Vec::len));
        self.record["wireless_warning_count"] = json!(out["wireless_pm_warnings"].as_array().map_or(0, Vec::len));
        self.record["guard_armed"] = json!(out["guard"].is_object());
        // Keep the existing per-key readback evidence rather than infer success
        // from a service exit code. No raw sysfs paths or stderr in this record.
        if let Some(rows) = out["results"].as_array() {
            let results: Vec<Value> = rows.iter().map(|r| {
                let mut fields = Map::new();
                for key in ["key","value","ok","written","refused","readback_expected","readback_matched","readback_missing","mismatch_count","skipped"] {
                    if let Some(v) = r.get(key) { fields.insert(key.into(), v.clone()); }
                }
                Value::Object(fields)
            }).collect();
            self.record["results"] = json!(results);
        }
        // A too-large result leaves the earlier pending record, never an
        // unqualified success without receipts.
        save_boot_receipt(&self.record)
    }
}
fn op_boot_receipt() -> Value {
    let Some(record) = read_root_file(BOOT_RECEIPT, BOOT_RECEIPT_LIMIT as u64)
        .and_then(|s| serde_json::from_str::<Value>(&s).ok()) else {
        return json!({"ok":false,"error":"no readable boot helper receipt"});
    };
    let boot = centurion_helpers::bootguard::boot_id();
    if !valid_receipt_boot(&boot) || record["boot_id"].as_str() != Some(boot.as_str()) || record["version"] != 1 ||
        !matches!(record["phase"].as_str(), Some("pending" | "returned")) {
        return json!({"ok":false,"error":"boot helper receipt does not match this boot or schema"});
    }
    json!({"ok":true,"receipt":record})
}

fn op_boot() -> Value {
    // On the day of an update the values this setup already applies by itself count as confirmed.
    let _ = risk_record();
    // Fallback snapshot when centurion-boot-guard is not enabled (runs before the preset).
    let _ = centurion_helpers::defaults::capture();
    // Wake sources the user switched off in Health → Sleep (the kernel forgets them at every boot).
    let wake_errs = centurion_helpers::wakeup::apply_saved();
    if !wake_errs.is_empty() { eprintln!("tune-helper boot: wake sources: {}", wake_errs.join("; ")); }
    // A calibration scheduled for this boot measures from the boot state: the preset waits for it
    // (centurion-calibrate --boot-run applies it when it is done).
    if centurion_helpers::calctx::boot_calibration_pending() {
        return json!({"ok": true, "applied": false, "message": "boot preset held: a calibration is scheduled for this boot (it applies the preset when done)", "boot_wake_errors":wake_errs});
    }
    let Some(b) = boot_preset() else { return json!({"ok": true, "applied": false, "message": "no boot preset", "boot_wake_errors":wake_errs}) };
    let Some(mut values) = b["values"].as_object().cloned() else { return json!({"ok": false, "error": "boot preset has no values", "boot_wake_errors":wake_errs}) };
    let stripped = strip_auto_home(&b["preset"], &mut values);
    let requested: Vec<String> = values.keys().cloned().collect();
    let (approved_storage, omitted) = match storage_preflight(&mut values, &b["storage_targets"], StorageReview::Boot, None) {
        Ok(approved) => approved,
        Err(error) => return json!({"ok": false, "applied": false, "error": error, "boot_wake_errors": wake_errs}),
    };
    let base = autotune::Pressure::sample();
    let mut out = locked(|st| apply_each(st, Ask {
        values: &values, absent: Vec::new(), omitted: &[], game: false, replace: false, release: &[], trial_ms: None, confirm: &Value::Null,
        preset: valid_preset(&b["preset"]), source: "boot", storage: &approved_storage,
    }));
    if let Some(rows) = out["results"].as_array_mut() {
        rows.extend(omitted.iter().map(|key| passed_over(key, &Refusal::new(Code::NotHere, "saved storage target could not be verified at boot"))));
    }
    out["boot_preset_name"] = json!(valid_preset(&b["preset"]));
    out["boot_requested"] = json!(requested);
    out["boot_wake_errors"] = json!(wake_errs);
    if !omitted.is_empty() { out["storage_omitted_keys"] = json!(omitted); }
    guard_after(note_stripped(out, stripped), base)
}

/// Every goal's default weights in `Weights::KEYS` order (read-only: the GUI used to keep a copy).
fn autotune_defaults() -> Value {
    use centurion_helpers::autotune::{effective_weights, Evidence, Goal, Weights};
    let row = |w: &Weights| { let w = w.to_json(); Value::Array(Weights::KEYS.iter().map(|k| w[*k].clone()).collect()) };
    let goals: Map<String, Value> = Goal::ALL.iter().map(|g| (g.key().to_owned(), row(&Weights::for_goal(*g)))).collect();
    let e = Evidence::gather();
    let adapted: Map<String, Value> = Goal::ALL.iter().map(|g| {
        let (w, notes) = effective_weights(*g, &e);
        let why: Map<String, Value> = notes.into_iter().map(|(k, n)| (k.to_owned(), Value::String(n))).collect();
        (g.key().to_owned(), json!({"weights": row(&w), "why": why}))
    }).collect();
    json!({"ok": true, "keys": Weights::KEYS, "goals": goals, "adapted": adapted})
}

fn run() -> Value {
    let req = match read_request(MAX_STDIN_BYTES) { Ok(v) => v, Err(e) => return e };
    let op = req["op"].as_str().unwrap_or("");
    let _ = OP.set(OpInfo::of(&req));
    if op == "describe" {
        let mut d = tune::describe_with(req["light"].as_bool().unwrap_or(false));
        d["state"] = match State::load() {
            Ok(st) => summary(&st),
            Err(e) => json!({"active": false, "unknown": true, "error": e}),
        };
        d["boot"] = boot_preset().unwrap_or(Value::Null);
        d["root"] = json!(is_root());
        d["trial"] = trial::describe();
        d["wireless_pm_lock"] = json!(tune::wireless_pm_locked());
        d["isolation"] = centurion_helpers::isolate::status();
        return d;
    }
    // Read-only ops any user may run; health needs root only when the kernel log is restricted.
    match op {
        "boot_receipt" => return op_boot_receipt(),
        "health" => return centurion_helpers::health::scan(req["since"].as_u64().unwrap_or(0)),
        "klog" => return centurion_helpers::health::klog(req["since"].as_u64().unwrap_or(0)),
        "overview" => return centurion_helpers::overview::request(&req),
        "dgpu_usage" => return centurion_helpers::overview::dgpu_request(&req),
        "battery_trend" => return centurion_helpers::trends::battery_request(&req),
        "event_days" => return centurion_helpers::trends::event_request(&req),
        "diag_report" => return centurion_helpers::diagreport::request(&req),
        "diag_report_page" => return centurion_helpers::diagreport::page_request(&req),
        "hibernate_check" => return centurion_helpers::hibernate::run(std::path::Path::new("/")),
        "mem_snapshot" => return centurion_helpers::memory_spd::aod_snapshot(),
        "nvreg_describe" => return centurion_helpers::nvreg::describe(),
        "autotune" => return match req["goal"].as_str().and_then(centurion_helpers::autotune::Goal::parse) {
            Some(g) => centurion_helpers::autotune::autotune_req(g, &req["weights"], &req),
            None => json!({"ok": false, "error": "goal must be one of powersave, gaming, throughput, desktop"}),
        },
        "autotune_defaults" => return autotune_defaults(),
        "forecast" => return centurion_helpers::autotune::forecast_req(&req),
        "audit" => return op_audit(),
        "preset_check" if req.get("values").is_some() => return op_check_values(&req),
        "preset_check" => return op_preset_check(),
        "profile" => {
            let p = centurion_helpers::autotune::Profile::gather();
            return json!({"ok": true, "profile": p.to_json(), "summary": p.summary()});
        }
        _ => {}
    }
    if op == GUARD_OP {
        // Started by spawn_guard only: root, never through pkexec (pkexec always sets PKEXEC_UID).
        if std::env::var_os("PKEXEC_UID").is_some() || !is_root() { return json!({"ok": false, "error": "internal op"}); }
        let Some((_, base, applied, generation)) = guard_payload(&req) else { return json!({"ok": false, "error": "invalid guard request"}) };
        guard_run(base, &applied, &generation);
        return json!({"ok": true});
    }
    if profile_role() && !PROFILE_OPS.contains(&op) {
        return json!({"ok": false, "error": format!("'{op}' is not available in tune-profile-helper (it needs tune-helper)")});
    }
    let via_pkexec = std::env::var_os("PKEXEC_UID").is_some();
    if admin_role() && !ADMIN_OPS.contains(&op) && !UNLOCK_OPS.contains(&op) {
        return json!({"ok": false, "error": format!("'{op}' is not available in tune-admin-helper (it needs tune-helper)")});
    }
    if !admin_role() && via_pkexec && ADMIN_OPS.contains(&op) {
        return json!({"ok": false, "error": format!("'{op}' is handled by tune-admin-helper (administrator password every time)")});
    }
    if !is_root() { return json!({"ok": false, "error": format!("'{op}' needs root (run through pkexec)")}); }
    match op {
        "pin_status" => return centurion_helpers::unlock::status(),
        "scene_approvals" => return centurion_helpers::unlock::approvals(&req),
        "unlock" => return centurion_helpers::unlock::unlock(req["pin"].as_str().unwrap_or("")),
        "lock" => return centurion_helpers::unlock::lock(req["scenes"].as_bool().unwrap_or(false)),
        "pin_set" => return centurion_helpers::unlock::set_pin(req["pin"].as_str().unwrap_or("")),
        _ => {}
    }
    // Preset deletion and the Testing controls always need the live window grant; they are not replayable scene steps.
    if !profile_role() && !admin_role() && !PROFILE_OPS.contains(&op) {
        let authorization = if op == "preset_delete" || op.starts_with("testing_") { &Value::Null } else { &req };
        // Back to the recorded originals only, like "restore": centurion-safe-mode runs without the PIN.
        let restore_all = op == "testing_restore" && req["all"] == true;
        if let Some(r) = (!restore_all).then(|| centurion_helpers::unlock::refuse(authorization)).flatten() { return r; }
    }
    if starts_or_keeps_a_trial(op, &req) {
        if let Some(r) = centurion_helpers::unlock::refuse(&Value::Null) { return r; }
    }
    let boot_receipt = if op == "boot" {
        match BootReceipt::begin() { Ok(r) => Some(r), Err(e) => { eprintln!("tune-helper: boot receipt unavailable: {e}"); None } }
    } else { None };
    let mut out = match op {
        "snapshot" => json!({"ok": true}),
        // A scene's own command line: nothing is written by root; the gate above (unlock.rs) is the point. The GUI
        // runs the command (as the user) only after this accepts it, so an edited scene file cannot launch a new one.
        "scene_command" => json!({"ok": true}),
        "apply" => op_apply(&req),
        "apply_preset" => op_apply_preset(&req, false),
        "apply_scene_preset" => op_apply_preset(&req, true),
        "release" => op_release(&req),
        // Ends game sessions whose launcher died (pruning runs in every locked op).
        "prune" => locked(|_| json!({"ok": true})),
        "restore" | "restore_keys" => op_restore(&req),
        "restore_defaults" => op_restore_defaults(),
        "tune_keep" => trial::decide(&req, true),
        "tune_revert" => trial::decide(&req, false),
        "boost" => op_boost(&req),
        "isolate_join" => op_isolate_join(&req),
        // Fixed, bounded writes (no value from the request): game start marks, game end recompresses.
        "zram" => match tune::zram_action(req["action"].as_str().unwrap_or("")) {
            Ok(n) => json!({"ok": true, "devices": n}),
            Err(e) => json!({"ok": false, "error": e}),
        },
        "tool" => centurion_helpers::tools::run(req["tool"].as_str().unwrap_or("")),
        "set_boot" => op_set_boot(&req),
        "wakeup_set" => match (req["device"].as_str(), req["enabled"].as_bool()) {
            (Some(d), Some(on)) => centurion_helpers::wakeup::set(d, on),
            _ => json!({"ok": false, "error": "wakeup_set needs 'device' (string) and 'enabled' (bool)"}),
        },
        "set_wireless_pm_lock" => op_set_wireless_pm_lock(&req),
        // Takes nothing from the request: archives /sys/fs/pstore into /var/lib/centurion/pstore, then empties it.
        "pstore_clear" => centurion_helpers::pstore::clear(),
        "flight_interval" => centurion_helpers::flight::interval_op(req.get("seconds").and_then(Value::as_u64)),
        "boot" => op_boot(),
        "guard_reset" => match centurion_helpers::bootguard::reset() {
            Ok(v) => json!({"ok": true, "guard": v}),
            Err(e) => json!({"ok": false, "error": e}),
        },
        "preset_save" => op_preset_save(&req),
        "capture_defaults" => match centurion_helpers::defaults::capture() {
            Ok(v) => json!({"ok": true, "result": v}),
            Err(e) => json!({"ok": false, "error": e}),
        },
        "io_probe" => match centurion_helpers::iorate::probe("/var/tmp") {
            Ok(v) => json!({"ok": true, "probe": v}),
            Err(e) => json!({"ok": false, "error": e}),
        },
        "preset_delete" => op_preset_delete(&req),
        "testing_keep" | "testing_revert" | "testing_restore" => centurion_helpers::testing_knobs::control(&req),
        "testing_preset_save" | "testing_preset_apply" | "testing_preset_delete" | "testing_preset_boot" => centurion_helpers::testing_presets::control(&req),
        "calibrate_now" | "verify_now" | "calibrate_stop" => {
            let result = match op {
                "calibrate_now" => start_calibration(&req),
                "verify_now" => centurion_helpers::caljob::start_verify(&req),
                _ => centurion_helpers::caljob::stop(&req),
            };
            match result {
                Ok(status) => json!({"ok": true, "calibration": status}),
                Err(e) => json!({"ok": false, "error": e}),
            }
        }
        "calibration_park" => match centurion_helpers::caljob::park(&req) {
            Ok(()) => json!({"ok": true}),
            Err(e) => json!({"ok": false, "error": e}),
        },
        // Calibration at the next boot (GUI): the caller's scene, if any, is resolved in its own home.
        "calibrate_on_boot" => {
            let user = std::env::var("PKEXEC_UID").ok().and_then(|u| centurion_helpers::calctx::user_of(&u));
            match centurion_helpers::calctx::schedule_boot(req["cancel"] != true, req["sessions"].as_u64().unwrap_or(2), req["budget"].as_f64().unwrap_or(15.0),
                                                     req["scene"].as_str().filter(|s| !s.is_empty()), user.as_deref(), &req["options"]) {
                Ok(m) => json!({"ok": true, "message": m}),
                Err(e) => json!({"ok": false, "error": e}),
            }
        }
        _ => json!({"ok": false, "error": "unknown op"}),
    };
    // Unprivileged describe reads the debugfs values from this copy (debugfs stays root-only).
    if matches!(op, "snapshot" | "apply" | "apply_preset" | "apply_scene_preset" | "release" | "restore" | "restore_keys" | "restore_defaults" | "tune_keep" | "tune_revert" | "boot" | "prune") { let _ = tune::write_debugfs_snapshot(); }
    // The master switch is enforced while holding the tune lock, not here.
    if matches!(op, "apply" | "apply_preset" | "apply_scene_preset" | "release" | "restore" | "restore_keys" | "restore_defaults" | "tune_keep" | "tune_revert" | "boot") {
        // Field stability record: which knobs are changed from now on (see centurion_helpers::stability).
        centurion_helpers::stability::record_now();
    }
    if let Some(receipt) = boot_receipt {
        if let Err(e) = receipt.complete(&out) { eprintln!("tune-helper: boot receipt incomplete: {e}"); }
    }
    // After the receipt, which covers the Optimizations preset only.
    if op == "boot" {
        if let Some(misc) = centurion_helpers::testing_presets::apply_boot() {
            if misc["ok"] != true { out["ok"] = json!(false); }
            out["testing_preset"] = misc;
        }
    }
    out
}

pub(crate) fn main() {
    init();
    // The rollback timer of a trial, started by the apply itself (never through pkexec).
    let args: Vec<String> = std::env::args().skip(1).collect();
    if let [arg, id] = args.as_slice() {
        if arg == trial::WORKER_ARG { std::process::exit(trial::worker(id)); }
    }
    std::process::exit(finish(run()));
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn originals_speak_the_terms_of_the_row() {
        let summary_of = |rows: &[(&str, &str, &str)]| summary(&State {
            baseline: rows.iter().map(|(k, p, v)| (k.to_string(), PathBuf::from(p), v.to_string())).collect(), ..Default::default() })["originals"].clone();
        // no_turbo = 0 means turbo on.
        assert_eq!(summary_of(&[("cpu.boost", "/sys/devices/system/cpu/intel_pstate/no_turbo", "0")]), json!({"cpu.boost": "1"}));
        assert_eq!(summary_of(&[("cpu.boost", "/sys/devices/system/cpu/cpufreq/boost", "1")]), json!({"cpu.boost": "1"}));
        assert_eq!(summary_of(&[("vm.swappiness", "/proc/sys/vm/swappiness", "60")]), json!({"vm.swappiness": "60"}));
        // Files that differed have no common value.
        assert_eq!(summary_of(&[("cpu.boost", "/a/policy0/boost", "1"), ("cpu.boost", "/a/policy1/boost", "0")]), json!({}));
    }

    fn planned(rows: &[(&str, &str)]) -> Vec<Planned> {
        rows.iter().map(|(k, v)| Planned { t: tune::find(k).unwrap(), value: (*v).into(), asked: None }).collect()
    }
    fn keys(rows: &[Planned]) -> Vec<&'static str> { rows.iter().map(|r| r.t.key).collect() }

    #[test]
    fn a_reply_counts_what_became_of_each_setting() {
        let rows = [json!({"key": "a", "ok": true}), json!({"key": "b", "ok": true, "code": "rounded"}),
            passed_over("c", &Refusal::new(Code::NotHere, "not available")), json!({"key": "d", "ok": false, "code": "needs_confirm"}),
            json!({"key": "e", "ok": false, "code": "refused"}), json!({"key": "f", "ok": false, "code": "reverted_with", "reverted": true})];
        assert_eq!(counts(&rows), json!({"applied": 2, "rounded": 1, "skipped": 2, "refused": 1, "reverted": 1}));
    }

    #[test]
    fn a_failed_setting_takes_only_its_own_partners_along() {
        let among = ["vm.swappiness", "vm.dirty_ratio", "vm.dirty_background_ratio"];
        assert_eq!(goes_back(&["vm.swappiness"], &among), [("vm.swappiness", "vm.swappiness".to_owned())]);
        let back = goes_back(&["vm.dirty_ratio"], &among);
        assert!(back.iter().any(|(k, by)| *k == "vm.dirty_background_ratio" && by == "vm.dirty_ratio"), "{back:?}");
        assert!(!back.iter().any(|(k, _)| *k == "vm.swappiness"));
        // Each of two failed ones is its own reason.
        assert!(goes_back(&["vm.dirty_ratio", "vm.dirty_background_ratio"], &among).iter().all(|(k, by)| k == by));
    }

    #[test]
    fn what_belongs_to_a_risky_setting_goes_on_trial_with_it() {
        for p in tunerisk::PAIRS {
            let (lo, hi) = (tune::find(p.lo).unwrap().key, tune::find(p.hi).unwrap().key);
            for k in [lo, hi] { assert_eq!(goes_back(&[k], &[lo, hi]).len(), 2, "{k}"); }
        }
    }

    #[test]
    fn a_preset_names_what_is_missing_of_it() {
        let ok = |k: &str| json!({"key": k, "ok": true});
        let bad = |k: &str| json!({"key": k, "ok": false, "code": "refused"});
        let values = Map::from_iter([("vm.swappiness".to_owned(), json!(10)), ("vm.page_cluster".to_owned(), json!(0))]);
        let old = State { preset: Some("Old".into()), source: Some("manual".into()), ..Default::default() };
        let name = |st: &mut State, replace, rows: &[Value], waiting: &[&str]| name_preset(st, &Some("New".into()), replace, false, "manual", rows, waiting, &values);
        let mut st = old.clone();
        name(&mut st, true, &[ok("vm.swappiness"), bad("vm.page_cluster")], &[]);
        assert_eq!((st.preset.as_deref(), st.partial.as_slice()), (Some("New"), &["vm.page_cluster".to_owned()][..]));
        // What this computer does not have is not missing.
        let mut st = old.clone();
        name(&mut st, true, &[ok("vm.swappiness"), passed_over("vm.page_cluster", &Refusal::new(Code::NotHere, "not available"))], &[]);
        assert_eq!((st.preset.as_deref(), st.partial.len()), (Some("New"), 0));
        // Nothing came to stand: still the old one, unless that was taken back for it.
        let mut st = old.clone();
        name(&mut st, false, &[bad("vm.swappiness"), bad("vm.page_cluster")], &[]);
        assert_eq!(st.preset.as_deref(), Some("Old"));
        name(&mut st, true, &[bad("vm.swappiness"), bad("vm.page_cluster")], &[]);
        assert_eq!(st.preset, None);
        // Settings on trial are missing until they stand.
        let mut st = old;
        name(&mut st, true, &[ok("vm.swappiness")], &["vm.page_cluster"]);
        assert_eq!(st.partial, ["vm.page_cluster"]);
    }

    #[test]
    fn a_setting_left_out_for_its_drive_makes_the_apply_partial() {
        let key = tune::TUNABLES.iter().find(|t| tune::bound_storage(t)).unwrap().key;
        let apply = |omitted: &[String]| {
            let mut st = State::default();
            let out = apply_each(&mut st, Ask { values: &Map::new(), absent: vec![], omitted, game: false, replace: true, release: &[], trial_ms: None,
                confirm: &Value::Null, preset: Some("P".into()), source: "manual", storage: &StorageStamps::new() });
            assert_eq!((out["ok"].as_bool(), st.preset.as_deref()), (Some(true), Some("P")));
            (out["partial"] == true, st.partial)
        };
        assert_eq!(apply(&[key.to_owned()]), (true, vec![key.to_owned()]));
        assert_eq!(apply(&["f2fs.retired".to_owned()]), (false, vec![]));  // no setting of this version
        assert_eq!(apply(&[]), (false, vec![]));
    }

    #[test]
    fn preset_check_reports_the_startup_copy_only_when_one_is_set() {
        let missing = std::env::temp_dir().join(format!("centurion-missing-boot-{}.json", std::process::id()));
        assert_eq!(check_boot_copy(&missing), None);
        // There, but not a root-owned regular file: unknown, not absent.
        let unreadable = check_boot_copy(Path::new("/dev/null")).unwrap();
        assert_eq!((&unreadable["current"], &unreadable["preset"]), (&Value::Null, &Value::Null));
        assert_eq!(unreadable["reason"], "the approved copy cannot be read");
    }

    #[test]
    fn preset_check_distinguishes_an_empty_store_from_an_incomplete_scan() {
        assert_eq!(check_preset_entries([]), json!({"ok": true, "presets": {}}));
        assert_eq!(check_preset_dir(Path::new("/dev/null/centurion")), json!({
            "ok": false,
            "error": format!("cannot open the approved preset store: {}",
                             std::io::Error::from_raw_os_error(libc::ENOTDIR))
        }));
        let missing = std::env::temp_dir().join(format!("centurion-missing-presets-{}", std::process::id()));
        assert_eq!(check_preset_dir(&missing), json!({"ok": true, "presets": {}}));
        for errno in [libc::EACCES, libc::EIO] {
            let reply = check_preset_entries([
                Ok(missing.join("preset.json")),
                Err(std::io::Error::from_raw_os_error(errno)),
            ]);
            assert_eq!(reply["ok"], false);
            assert!(reply.get("presets").is_none());
        }
    }

    #[test]
    fn preset_check_reports_unknown_for_unreadable_or_malformed_copies() {
        for text in [None, Some("{"), Some("{}"), Some(r#"{"values": {}, "submitted_values_json": 7}"#)] {
            let result = checked_preset(text);
            assert_eq!(result.get("current"), Some(&Value::Null));
            assert_eq!(result.get("sha256").is_some(), text.is_some());
        }
        assert_eq!(checked_preset(Some(r#"{"values": {}}"#))["current"], true);
        assert_eq!(checked_preset(Some(r#"{"values": {"no.such.key": 1}}"#))["current"], false);
    }
    #[test]
    fn disabling_scx_precedes_fair_class_settings() {
        let mut rows = planned(&[("sched.base_slice_ns", "1000000"), ("sched.ext", "none")]);
        arrange(&mut rows, &|_| None);
        assert_eq!(keys(&rows), ["sched.ext", "sched.base_slice_ns"]);
    }
    #[test]
    fn gc_sleep_pairs_respect_live_limits_and_write_order() {
        let dir = std::env::temp_dir().join(format!("centurion-gc-{}-{}", env!("CARGO_BIN_NAME"), std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("gc_min_sleep_time"), "30000").unwrap();
        fs::write(dir.join("gc_max_sleep_time"), "60000").unwrap();
        let lo = "f2fs.fs1.live.gc_min_sleep_time";
        let hi = "f2fs.fs1.gc_max_sleep_time";
        let live = |k: &str| match k { k if k == lo => Some(30000), k if k == hi => Some(60000), _ => None };
        let order = |rows: &[(&str, &str)]| {
            let mut rows = planned(rows);
            let want = |k: &str| rows.iter().find(|r| r.t.key == k)?.value.parse().ok();
            if !tunerisk::pair_conflicts(&want, &live).is_empty() { return None; }
            arrange(&mut rows, &live);
            Some(keys(&rows))
        };
        assert_eq!(order(&[(hi, "20000")]), None);
        assert_eq!(order(&[(lo, "70000")]), None);
        assert_eq!(order(&[(lo, "40000"), (hi, "35000")]), None);
        assert_eq!(order(&[(lo, "70000"), (hi, "90000")]).unwrap(), [hi, lo]);
        assert_eq!(order(&[(lo, "10000"), (hi, "20000")]).unwrap(), [lo, hi]);
        assert_eq!(order(&[(hi, "30000")]).unwrap(), [hi]);
        let check = |key, attr: &str, value| tune::check_gc_write(tune::find(key).unwrap(), &dir.join(attr), value);
        assert!(check(lo, "gc_min_sleep_time", "70000").is_err());
        assert!(check(hi, "gc_max_sleep_time", "20000").is_err());
        fs::write(dir.join("gc_min_sleep_time"), "10000").unwrap();
        assert!(check(hi, "gc_max_sleep_time", "20000").is_ok());
        fs::remove_file(dir.join("gc_min_sleep_time")).unwrap();
        assert!(check(hi, "gc_max_sleep_time", "80000").is_err());
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn scene_only_game_preserves_previous_layer_and_counts_overlapping_launches() {
        let mut st = State { preset: Some("Desktop".into()), source: Some("manual".into()),
            baseline: vec![original("/fake/untouched")], ..Default::default() };
        let before = st.baseline.clone();
        assert!(begin_game(&mut st, (Some(100), Some(1)), true).is_none());
        assert_eq!(st.source.as_deref(), Some("game"));
        assert_eq!(begin_game(&mut st, (Some(101), Some(2)), true).unwrap()["applied"], false);
        assert_eq!(st.refcount(), 2);
        assert!(st.game.as_ref().unwrap().scene_only);
        st.sessions.pop();
        assert_eq!(st.refcount(), 1);
        assert!(restore_confirmed(&end_game(&mut st)));
        assert_eq!(st.refcount(), 0);
        assert_eq!(st.baseline, before);
        assert_eq!(st.preset.as_deref(), Some("Desktop"));
        assert_eq!(st.source.as_deref(), Some("manual"));
        assert!(st.game.is_none());
    }

    #[test]
    fn last_write_wins_without_reordering_other_checks() {
        let check = |row, path: &str| Readback {
            row, path: path.into(), tunable: tune::find("vm.swappiness").unwrap(),
            expected: "60".into(), stamp: None,
        };
        let checks = [check(0, "/a"), check(0, "/b"), check(1, "/a"), check(2, "/a")];
        let mut rows = [json!({"readback_expected": 2}), json!({"readback_expected": 1}), json!({"readback_expected": 1})];
        let kept = last_writes(&checks, &mut rows);
        assert_eq!(kept.iter().map(|c| c.row).collect::<Vec<_>>(), [0, 2]);
        assert_eq!(kept[0].path, Path::new("/b"));
        assert_eq!(rows.map(|r| r["readback_expected"].as_u64().unwrap()), [1, 0, 1]);
    }

    fn original(path: &str) -> (String, PathBuf, String) {
        ("vm.swappiness".into(), PathBuf::from(path), "60".into())
    }

    #[test]
    fn only_new_unchanged_latency_bytes_can_be_forgotten() {
        let mut st = State::default();
        for path in ["fixed", "changed", "asleep", "older", "nonzero"] {
            st.baseline.push(("pci.latency_timer".into(), PathBuf::from(path),
                if path == "nonzero" { "20".into() } else { "00".into() }));
        }
        let written = ["fixed", "changed", "asleep", "nonzero"].map(PathBuf::from).into_iter().collect();
        forget_unchanged_latency(&mut st, &written, |p| match p.to_str().unwrap() {
            "changed" => Some("20".into()), "asleep" => None, "older" => panic!("existing record"),
            _ => Some("00".into())
        });
        assert_eq!(st.baseline.iter().map(|(_, p, _)| p.to_str().unwrap()).collect::<Vec<_>>(),
                   ["changed", "asleep", "older", "nonzero"]);
        // In a game too, and its layer forgets the file with it.
        let mut st = State { baseline: vec![("pci.latency_timer".into(), "fixed".into(), "00".into()), ("pci.latency_timer".into(), "changed".into(), "00".into())],
            game: Some(GameLayer { fresh: ["fixed", "changed"].map(PathBuf::from).into(), ..Default::default() }), ..Default::default() };
        forget_unchanged_latency(&mut st, &written, |p| Some(if p == Path::new("changed") { "20" } else { "00" }.into()));
        assert_eq!((st.baseline.len(), st.game.unwrap().fresh), (1, [PathBuf::from("changed")].into()));
    }

    #[test]
    fn mixed_restore_counts_agree_with_retry_decision() {
        use RestoreEvidence::*;
        let items = vec![original("/a"); 6];
        let report = RestoreReport::new(&items, vec![Failed, Deferred, PolicySkipped, WrittenUnknown, Mismatch, Matched], vec![]);
        assert!(!report.settled());
        assert_eq!(report.into_json(), json!({
            "restored": 1, "deferred": 2, "errors": [], "per_key": [{
                "key": "vm.swappiness", "ok": false, "written": 3, "restored": 1,
                "refused": 3, "deferred": 2, "policy_skipped": 1, "readback_expected": 6,
                "readback_matched": 1, "readback_missing": 4, "mismatch_count": 1
            }]
        }));
        let empty = RestoreReport::new(&[], vec![], vec![]);
        assert!(empty.settled());
        assert_eq!(empty.into_json(), json!({"restored": 0, "errors": [], "per_key": []}));
    }

    /// (key, a file of it on a device, IRQ, mount or scheduler that is not there)
    const VANISHED: [(&str, &str); 10] = [
        ("irq.affinity", "/proc/irq/9999991/smp_affinity_list"), ("irq.nvme", "/proc/irq/9999992/smp_affinity_list"),
        ("irq.nvidia", "/proc/irq/9999993/smp_affinity_list"), ("fs.ext4_stream_req", "/sys/fs/ext4/zz9/mb_stream_req"),
        ("fs.btrfs_reclaim_pct", "/sys/fs/btrfs/zz9/allocation/data/bg_reclaim_threshold"), ("fs.f2fs_ram_thresh", "/sys/fs/f2fs/zz9/cp_interval"),
        ("usb.lpm_u1_u2", "/sys/devices/pci9999:00/zz9/usb9/9-0:1.0/usb9-port1/usb3_lpm_permit"), ("disk.bdi_max_ratio", "/sys/devices/virtual/bdi/999:9/max_ratio"),
        ("disk.dl_prio_aging_ms", "/sys/devices/pci9999:00/zz9/block/sdz/queue/iosched/prio_aging_expire"),
        ("cpu.ondemand_up_threshold", "/sys/devices/system/cpu/cpufreq/ondemand/zz9"),
    ];

    #[test]
    fn a_target_that_is_gone_does_not_hold_up_the_next_preset() {
        for (key, path) in VANISHED {
            assert!(tune::find(key).is_some(), "{key}");
            let row = (key.to_owned(), PathBuf::from(path), "1".to_owned());
            let mut st = State { baseline: vec![row.clone()],
                game: Some(GameLayer { fresh: [row.1.clone()].into(), ..Default::default() }), ..Default::default() };
            assert!(snapshot_replace(&st, &[], true).is_ok(), "{key}");
            let report = write_back(&st.baseline, &StorageStamps::new());
            st.forget_restored(&[0], &report);
            assert!(st.baseline.is_empty() && st.game.unwrap().fresh.is_empty(), "{key}");
            let reply = report.into_json();
            assert!(obsolete_restore_ok(&reply) && restore_confirmed(&reply), "{key}: {reply}");
            assert_eq!(reply, json!({"restored": 0, "errors": [], "per_key": [], "gone": [key]}));
        }
    }

    #[test]
    fn a_target_that_can_return_keeps_its_original() {
        for (key, path) in [("cpu.min_freq", "/sys/devices/system/cpu/cpufreq/policy9999/scaling_min_freq"),
                            ("cpu.cstate_max", "/sys/devices/system/cpu/cpu9999/cpuidle/state1/disable")] {
            assert!(tune::find(key).is_some(), "{key}");
            let row = (key.to_owned(), PathBuf::from(path), "1".to_owned());
            let mut st = State { baseline: vec![row.clone()], ..Default::default() };
            let report = write_back(&[row], &StorageStamps::new());
            st.forget_restored(&[0], &report);
            assert_eq!(st.baseline.len(), 1, "{key}");
            assert!(!obsolete_restore_ok(&report.into_json()), "{key}");
        }
    }

    #[test]
    fn keyed_restore_removes_only_verified_paths_from_both_layers() {
        let mut st = State {
            baseline: vec![original("/a"), original("/b"), original("/c"), original("/d")],
            game: Some(GameLayer {
                fresh: [PathBuf::from("/a"), PathBuf::from("/b")].into(),
                prev: vec![original("/c"), original("/d")],
                ..Default::default()
            }),
            ..Default::default()
        };
        use RestoreEvidence::*;
        let report = RestoreReport::new(&st.baseline[1..], vec![Matched, Mismatch, Matched], vec![]);
        st.forget_restored(&[1, 2, 3], &report);
        assert_eq!(st.baseline, vec![original("/a"), original("/c")]);
        let game = st.game.unwrap();
        assert_eq!(game.fresh, [PathBuf::from("/a")].into());
        assert_eq!(game.prev, vec![original("/c")]);
    }

    #[test]
    fn game_retry_preserves_pre_game_values_and_earlier_originals() {
        use RestoreEvidence::*;
        let mut st = State {
            baseline: vec![original("/a"), original("/b"), original("/c"), original("/d")],
            ..Default::default()
        };
        let mut game = GameLayer::default();
        let mut items = st.baseline.clone();
        items[3].2 = "35".into();
        let report = RestoreReport::new(&items, vec![Deferred, Matched, Matched, WrittenUnknown], vec![]);
        st.forget_restored(&[0, 1], &report);
        game.retain_pending(items, 2, &report);
        assert_eq!(st.baseline, vec![original("/a"), original("/c"), original("/d")]);
        assert_eq!(game.fresh, [PathBuf::from("/a")].into());
        assert_eq!(game.prev, vec![("vm.swappiness".into(), PathBuf::from("/d"), "35".into())]);
    }

    #[test]
    fn unavailable_storage_reports_a_clean_preflight_refusal_only() {
        let unavailable = PathBuf::from("/nonexistent-centurion-test/queue/read_ahead_kb");
        let plan = [("blk.read_ahead_kb".into(), unavailable, "128".into())];
        let result = snapshot_replace(&State::default(), &plan, true).err().unwrap().reply();
        assert_eq!(result["ok"], false);
        assert_eq!(result["applied"], false);
        assert_eq!(result["no_write_reason"], "storage_identity_unavailable");

        let mut unchanged = result.clone();
        record_lock_outcome(&mut unchanged, Value::Null, None);
        assert_eq!(unchanged, result);

        let mut restored = result.clone();
        record_lock_outcome(&mut restored, json!({"restored": 1}), None);
        assert!(restored.get("no_write_reason").is_none());

        let mut save_failed = result;
        record_lock_outcome(&mut save_failed, Value::Null, Some("state save failed".into()));
        assert!(save_failed.get("no_write_reason").is_none());
        assert_eq!(save_failed["error"], "state save failed");
        assert_eq!(save_failed["state_error"], save_failed["error"]);
        let mut partial = json!({"ok":true, "applied":true, "results":[{"key":"irq.nvme","refused":1}]});
        record_lock_outcome(&mut partial, Value::Null, Some("disk full".into()));
        assert_eq!(partial["ok"], false);
        assert_eq!(partial["state_error"], "disk full");
        assert_eq!(partial["results"][0]["refused"], 1);
    }

    #[test]
    fn a_state_with_the_removed_link_caps_stays_usable() {
        let cap = json!(["pci.link_cap1", "/sys/devices/virtual/thermal/cooling_device3/cur_state", "0"]);
        let swap = json!(["vm.swappiness", "/proc/sys/vm/swappiness", "60"]);
        let st = State::decode(&json!({"version": 2, "baseline": [cap, swap], "partial": ["pci.link_cap1"],
            "game": {"fresh": [], "prev": [cap]}}).to_string()).unwrap();
        assert_eq!(st.baseline, [("vm.swappiness".to_owned(), PathBuf::from("/proc/sys/vm/swappiness"), "60".to_owned())]);
        assert!(st.partial.is_empty() && st.game.unwrap().prev.is_empty());
    }

    #[test]
    fn damaged_state_is_not_a_fresh_state() {
        for s in ["{", "{}", "{\"version\":3,\"baseline\":[]}", "{\"baseline\":[[\"unknown\",\"/sys/x\",\"0\"]]}"] { assert!(State::decode(s).is_err(), "{s}"); }
        assert!(State::decode("{\"baseline\":[]}").is_ok());
        assert!(restore_scope(&json!({"op":"restore_keys"})).is_err());
        assert!(restore_scope(&json!({"op":"restore_keys","keys":[]})).is_err());
    }
    #[test]
    fn boot_receipt_identity_is_full_and_nonzero() {
        assert!(valid_receipt_boot("01234567-89ab-cdef-0123-456789abcdef"));
        for id in ["", "01234567", "00000000-0000-0000-0000-000000000000", "01234567-89ab-cdef-0123-456789abcdez"] {
            assert!(!valid_receipt_boot(id));
        }
    }
    #[test]
    fn boot_ops_need_the_password_and_the_preset_store_the_pin() {
        for op in ["set_boot", "calibrate_on_boot", "calibrate_now", "verify_now", "calibrate_stop", "wakeup_set", "set_wireless_pm_lock", "pin_set", "testing_preset_boot"] {
            assert!(ADMIN_OPS.contains(&op), "{op} must need the administrator password (tune-admin-helper)");
        }
        for op in ["preset_save", "preset_delete", "testing_keep", "testing_revert", "testing_restore", "testing_preset_save", "testing_preset_apply", "testing_preset_delete", "calibration_park"] {
            assert!(!ADMIN_OPS.contains(&op) && !PROFILE_OPS.contains(&op), "{op} must stay in tune-helper, behind the PIN");
        }
    }
    #[test]
    fn profile_role_cannot_take_values() {
        for op in ["apply", "set_boot", "wakeup_set", "set_wireless_pm_lock", "guard_reset", "preset_save", "preset_delete", "calibrate_on_boot", "calibrate_now", "verify_now", "calibrate_stop", "pstore_clear", "flight_interval"] {
            assert!(!PROFILE_OPS.contains(&op), "{op} must stay tune-helper only");
        }
    }
    #[test]
    fn isolate_join_checks_park_and_weight_first() {
        let err = |req: Value| op_isolate_join(&req)["error"].as_str().unwrap_or("").to_owned();
        assert_eq!(err(json!({})), "no game cgroup policy requested");
        assert_eq!(err(json!({"park": null, "weight": null})), "no game cgroup policy requested");
        assert_eq!(err(json!({"weight": 0})), "weight must be in 1..10000");
        assert_eq!(err(json!({"weight": 20_000})), "weight must be in 1..10000");
        assert_eq!(err(json!({"park": ""})), "park must name a CCD");
        // Valid arguments get as far as the pkexec check (not run through pkexec here).
        std::env::remove_var("PKEXEC_UID");
        assert!(err(json!({"park": null, "weight": 400})).contains("only available through pkexec"));
    }
    #[test]
    fn autotune_defaults_mirror_the_weights() {
        use centurion_helpers::autotune::{Goal, Weights};
        let v = autotune_defaults();
        assert_eq!(v["keys"].as_array().unwrap().len(), Weights::KEYS.len());
        for g in Goal::ALL {
            let w = Weights::for_goal(g).to_json();
            let row = v["goals"][g.key()].as_array().unwrap();
            for (i, k) in Weights::KEYS.iter().enumerate() { assert_eq!(row[i], w[*k], "{g:?} {k}"); }
        }
        // The GUI's fallback table (gui/src/optimizetab.cpp, defaultWeights) must match: gaming, in KEYS order.
        assert_eq!(v["goals"]["gaming"], json!([1.0, 0.6, 0.15, 0.4, 1.0, 0.5, 0.6, 0.5, 1.0]));
    }
    #[test]
    fn stdin_limit_fits_the_largest_preset_batch() {
        let preset: Map<String, Value> = TUNABLES.iter().map(|t| (t.key.to_owned(), json!("x".repeat(64)))).collect();
        let presets: Map<String, Value> = (0..64).map(|i| (format!("{i:064}"), Value::Object(preset.clone()))).collect();
        let req = json!({"op": "preset_save", "presets": presets}).to_string();
        assert!(req.len() <= MAX_STDIN_BYTES, "{} bytes", req.len());
    }
    #[test]
    fn approval_keeps_rows_absent_right_now() {
        // Per-CCD rows have no files on a machine (or sandbox) without two cpufreq CCDs: the case of a
        // preset approved while a CCD was parked or SMT was off.
        for k in ["cpu.max_freq_ccd0", "cpu.epp_ccd0"] { if !tune::files(tune::find(k).unwrap()).is_empty() { return; } }
        let v: Map<String, Value> = serde_json::from_value(json!({
            "cpu.max_freq_ccd0": 4000000, "cpu.epp_ccd0": "balance_performance", "cpu.max_freq_ccd1": 99})).unwrap();
        let (clean, dropped) = clean_values(&v).unwrap();
        assert_eq!(clean["cpu.max_freq_ccd0"], json!("4000000"));
        assert_eq!(clean["cpu.epp_ccd0"], json!("balance_performance"));
        // Outside the row's range: still left out, now reported instead of vanishing.
        assert!(!clean.contains_key("cpu.max_freq_ccd1"));
        assert!(dropped.iter().any(|d| d["key"] == "cpu.max_freq_ccd1"));
    }
    #[test]
    fn approval_check_flags_only_what_this_version_approves_differently() {
        for k in ["cpu.max_freq_ccd0", "cpu.epp_ccd0"] { if !tune::files(tune::find(k).unwrap()).is_empty() { return; } }
        let submitted: Map<String, Value> = serde_json::from_value(json!({
            "cpu.max_freq_ccd0": "4000000", "cpu.epp_ccd0": "balance_performance"})).unwrap();
        // What preset_save stores now is current, with or without an empty target map (older records).
        let record = approval_record(&submitted, &Value::Null, false).unwrap().record;
        assert_eq!(stale_approval(&record), Ok(None));
        let mut legacy = record.clone();
        legacy.as_object_mut().unwrap().remove("storage_targets");
        assert_eq!(stale_approval(&legacy), Ok(None));
        // An approved value this version stores differently (normalised, clamped or dropped) needs a new approval.
        let mut changed = record.clone();
        changed["values"]["cpu.max_freq_ccd0"] = json!(4000000);
        assert!(stale_approval(&changed).unwrap().unwrap().contains("cpu.max_freq_ccd0"));
        // So does a key this version no longer knows.
        let mut unknown = record.clone();
        unknown["values"]["no.such.key"] = json!("1");
        assert!(stale_approval(&unknown).unwrap().unwrap().contains("no.such.key"));
        // Approved in spite of a value this computer refuses: current as long as the same value is refused.
        let mut refused = submitted.clone();
        refused.insert("no.such.key".into(), json!("1"));
        assert!(approval_record(&refused, &Value::Null, false).is_err());
        let forced = approval_record(&refused, &Value::Null, true).unwrap();
        assert!(forced.dropped.iter().any(|d| d["key"] == "no.such.key"));
        assert_eq!(forced.record["values"], record["values"]);
        assert_eq!(stale_approval(&forced.record), Ok(None));
        let mut unforced = forced.record.clone();
        unforced.as_object_mut().unwrap().remove("forced");
        assert!(stale_approval(&unforced).unwrap().is_some());
        assert!(stale_approval(&json!({"storage_targets": {}})).is_err());
        assert!(stale_approval(&json!({"values": {}, "submitted_values_json": 7})).is_err());
    }
    #[test]
    fn guard_request_round_trips_and_is_bounded() {
        let base = autotune::Pressure { io_full10: 1.5, mem_full10: 0.25, allocstall: 42 };
        let keys = vec!["vm.swappiness".to_owned(), "vm.dirty_ratio".to_owned()];
        let applied = vec![(keys[0].clone(), Some("10".to_owned())), (keys[1].clone(), None)];
        let (k, b, a, g) = guard_payload(&guard_request(&keys, &base, &applied, "gen-1")).unwrap();
        assert_eq!((k, b, a, g.as_str()), (keys.clone(), base, applied.clone(), "gen-1"));
        // Only guarded, known keys; every key with its applied value; a generation.
        assert!(guard_payload(&guard_request(&["cpu.epp".to_owned()], &base, &[("cpu.epp".to_owned(), None)], "gen-1")).is_none());
        assert!(guard_payload(&guard_request(&keys, &base, &applied[..1], "gen-1")).is_none());
        assert!(guard_payload(&guard_request(&keys, &base, &applied, "")).is_none());
        assert!(guard_payload(&json!({"op": GUARD_OP, "keys": keys, "base": [1.0], "applied": []})).is_none());
    }
    #[test]
    fn approval_omissions_exclude_normalized_and_legacy_values() {
        let record = json!({"values": {"kept": "1"}, "submitted_values_json": r#"{"kept":1,"omitted":2}"#});
        let approved = record["values"].as_object().unwrap();
        assert_eq!(preset_omissions(&record, approved), vec!["omitted"]);
        assert!(preset_omissions(&json!({"values": approved}), approved).is_empty());
    }

    #[test]
    fn boot_defaults_do_not_expect_rows_a_global_row_covers() {
        let snapshot = |pairs: &[(&str, &str)]| -> Map<String, Value> { pairs.iter().map(|(k, v)| ((*k).to_owned(), json!(v))).collect() };
        let kept = without_shadowed(snapshot(&[("blk.scheduler", "none"), ("blk.nvme1.scheduler", "none"), ("blk.nvme1.read_ahead_kb", "128"),
                                               ("cpu.dynamic_epp", "enabled"), ("cpu.epp_ccd0", "balance_performance"), ("vm.swappiness", "60")]));
        // blk.nvme1.read_ahead_kb stays: its global row (blk.read_ahead_kb) is not in the snapshot.
        assert_eq!(kept.keys().map(String::as_str).collect::<Vec<_>>(),
                   ["blk.nvme1.read_ahead_kb", "blk.scheduler", "cpu.dynamic_epp", "vm.swappiness"]);
        // Only while the global row is in the snapshot, and (dynamic EPP) at the value that makes the kernel own EPP.
        let alone = snapshot(&[("blk.nvme1.scheduler", "none"), ("cpu.dynamic_epp", "disabled"), ("cpu.epp_ccd0", "balance_performance")]);
        assert_eq!(without_shadowed(alone.clone()), alone);
    }

    #[test]
    fn keyed_restore_keeps_a_running_game_with_an_empty_baseline() {
        let game = || State { sessions: vec![(Some(123), Some(45))], game: Some(GameLayer::default()),
                              source: Some("game".into()), ..Default::default() };
        let mut st = game();
        let r = restore_entries(&mut st, Some(&["vm.swappiness".to_owned()]));
        assert_eq!(r["errors"], json!([]));
        assert_eq!(r["restored"], 0);
        assert_eq!((st.refcount(), st.game.is_some(), st.source.as_deref()), (1, true, Some("game")));
        // Two games: the keyed restore leaves both sessions.
        let mut st = game();
        st.sessions.push((Some(124), Some(46)));
        restore_entries(&mut st, Some(&["vm.swappiness".to_owned()]));
        assert_eq!(st.refcount(), 2);
        // No game: an empty baseline still clears the preset and source.
        let mut st = State { preset: Some("p".into()), source: Some("manual".into()), ..Default::default() };
        restore_entries(&mut st, Some(&["vm.swappiness".to_owned()]));
        assert!(st.preset.is_none() && st.source.is_none());
    }

    #[test]
    fn a_scene_writes_fair_settings_only_after_a_confirmed_scheduler_restore() {
        let done = json!({"restored": 1, "errors": []});
        assert!(scx_unwound(&done, false, Some("none")));
        assert!(!scx_unwound(&json!({"restored": 0, "errors": [{"key": "sched.ext", "error": "x"}]}), false, Some("none")));
        assert!(!scx_unwound(&json!({"restored": 0, "errors": [], "deferred": 1}), false, Some("none")));
        assert!(!scx_unwound(&done, true, Some("none"))); // still, or again, active
        assert!(!scx_unwound(&done, false, Some("lavd")));
        assert!(!scx_unwound(&done, false, None)); // unreadable
    }

    #[test]
    fn a_daemon_that_did_not_restart_does_not_hold_the_restore_open() {
        let r = |errors: Value| json!({"restored": 1, "errors": errors});
        assert!(restore_confirmed(&r(json!([{"key": "irqbalance", "error": "did not start"}, {"key": "nvidia-powerd", "error": "x"}]))));
        assert!(obsolete_restore_ok(&r(json!([{"key": "irqbalance", "error": "did not start"}]))));
        assert!(!restore_confirmed(&r(json!([{"key": "vm.swappiness", "error": "x"}]))));
        assert!(!restore_confirmed(&json!({"restored": 0})));
    }

    #[test]
    fn a_later_apply_takes_over_only_the_keys_it_wrote() {
        let applied = |pairs: &[(&str, &str)]| -> Vec<(String, Option<String>)> { pairs.iter().map(|(k, v)| ((*k).into(), Some((*v).into()))).collect() };
        let a = applied(&[("vm.swappiness", "10"), ("vm.dirty_ratio", "5")]);
        let mut owners = Map::new();
        claim_keys(&mut owners, &["vm.swappiness".into(), "vm.dirty_ratio".into()], "A");
        // A is held at the lock exit while B finishes: B wrote the same swappiness value A did.
        claim_keys(&mut owners, &["vm.swappiness".into()], "B");
        let live = |k: &str| Some(if k == "vm.swappiness" { "10" } else { "5" }.to_owned());
        // A's late decision covers only the key it still owns: B's swappiness is never restored by A.
        assert_eq!(owned_keys(&owners, "A", &a, live), ["vm.dirty_ratio"]);
        assert_eq!(owned_keys(&owners, "B", &applied(&[("vm.swappiness", "10")]), live), ["vm.swappiness"]);
        // B wrote a different value: A still keeps only dirty_ratio, and a changed value ends its claim too.
        let changed = |k: &str| Some(if k == "vm.swappiness" { "30" } else { "7" }.to_owned());
        assert!(owned_keys(&owners, "A", &a, changed).is_empty());
        // A late-exiting A removes only its own record; B's claim stays.
        release_keys(&mut owners, "A");
        assert_eq!(owners, Map::from_iter([("vm.swappiness".to_owned(), json!("B"))]));
    }

    #[test]
    fn preset_names() {
        assert!(preset_file("Gaming 2").is_some());
        let long = "a".repeat(65);
        for bad in ["", ".x", "a/b", "a..b", "x\n", long.as_str()] { assert!(preset_file(bad).is_none(), "{bad:?}"); }
    }
}
