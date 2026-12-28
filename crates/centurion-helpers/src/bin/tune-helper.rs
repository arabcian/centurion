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
//!       "trial_ms":5000..60000 (manual, no game running; also on apply_preset): atomic by default.
//!       Values stay only if tune_keep arrives in time (src/bin/tune/trial.rs); the reply and describe carry "trial":{id,deadline_ms}
//!       "allow_partial":true (approved preset by hand, with replace or trial_ms): "Apply anyway". What this computer
//!       refuses is left out and reported, what was written stays; without it one failure takes the whole preset back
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
//!   {"op":"apply_scene_preset","preset":"name"|null}  replace, retaining successful writes on partial failure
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
/// root-owned boot preset. (Read-only ops that need no root are answered before this check.)
const PROFILE_OPS: &[&str] = &["pin_status", "scene_approvals", "unlock", "lock", "snapshot", "apply_preset", "apply_scene_preset", "release", "prune", "restore", "restore_keys", "restore_defaults", "tune_keep", "tune_revert", "boost", "isolate_join", "zram", "tool", "boot"];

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
    /// Root-captured, boot-local identity for hotplug-sensitive storage targets.
    storage_stamps: std::collections::BTreeMap<PathBuf, Value>,
    /// Running game sessions: (owner pid, owner start time). The owner is the
    /// process that stays alive for the whole game (centurion-gamemode WRAP, or the
    /// launcher that ran PRE); None = untracked, ended only by a release.
    sessions: Vec<(Option<i32>, Option<u64>)>,
    preset: Option<String>,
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
        let v: Value = serde_json::from_str(text).map_err(|_| "invalid optimization state JSON")?;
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
        let mut st = State {
            baseline,
            storage_stamps,
            sessions,
            preset: v["preset"].as_str().map(str::to_owned),
            source: v["source"].as_str().map(str::to_owned),
            origins: v["origins"].as_object().map(|o| o.iter().filter_map(|(k, x)| Some((k.clone(), x.as_str()?.to_owned()))).collect()).unwrap_or_default(),
            game: v["game"].as_object().map(|g| GameLayer {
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
        let origins: Map<String, Value> = self.origins.iter()
            .filter(|(k, _)| self.baseline.iter().any(|(b, _, _)| b == *k)).map(|(k, o)| (k.clone(), json!(o))).collect();
        let game = self.game.as_ref().map(|g| json!({"scene_only": g.scene_only, "preset": g.preset, "source": g.source, "fresh": g.fresh,
            "prev": g.prev.iter().map(|(k, p, v)| json!([k, p, v])).collect::<Vec<_>>()}));
        let storage_stamps: Map<String, Value> = self.storage_stamps.iter()
            .filter(|(p, _)| self.has(p)).map(|(p, v)| Ok((p.to_str().ok_or("invalid storage path encoding")?.to_owned(), v.clone())))
            .collect::<Result<_, &str>>()?;
        Ok(json!({
            "version": 2, "origins": origins, "game": game, "storage_stamps": storage_stamps,
            "baseline": self.baseline.iter().map(|(k, p, v)| json!([k, p, v])).collect::<Vec<_>>(),
                      "refcount": self.refcount(), "preset": self.preset, "source": self.source,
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
    json!({"active": !st.baseline.is_empty() || st.game.is_some(), "refcount": st.refcount(), "preset": st.preset, "originals": originals,
        "pending_game_restore": st.game.is_some() && st.sessions.is_empty(),
        "source": st.source, "saved_files": st.baseline.len(), "keys": keys, "tlp_originals": tlp})
}

/// New hardware-specific policies cannot be combined with an older global knob
/// covering the same concrete sysfs/proc file. Detect the overlap before ANY
/// writes: otherwise the last table row silently wins and misleadingly looks
/// like two successful optimizations. Existing old/old presets are unchanged.
/// Backstop only: pairs listed in tune::SHADOWS are resolved before this runs.
fn hardware_policy_overlap(values: &Map<String, Value>) -> Option<String> {
    let advanced = |key: &str| -> bool {
        key.starts_with("blk.nvme") || key.starts_with("pm.nvme1") || key.starts_with("pm.nvme2")
            || key.starts_with("cpu.wake_latency_ccd") || key.starts_with("irq.nvme")
            || key.starts_with("irq.network") || key.starts_with("irq.nvidia") || key.starts_with("pci.aspm_n")
            || key.starts_with("nvme1.") || key.starts_with("nvme2.")
    };
    let mut seen: std::collections::BTreeMap<PathBuf, &'static str> = std::collections::BTreeMap::new();
    for t in TUNABLES {
        if !values.contains_key(t.key) { continue; }
        for p in tune::files(t) {
            let target = p.canonicalize().unwrap_or(p);
            if let Some(&before) = seen.get(&target) {
                if advanced(before) || advanced(t.key) {
                    return Some(format!("{} and {} both control {}; remove one of these keys from the preset",
                        before, t.key, target.display()));
                }
            } else {
                seen.insert(target, t.key);
            }
        }
    }
    None
}

// A preset can move both ends of a GC interval. Expand first when
// raising the minimum above the old maximum. Keep all other table order.
fn gc_sleep_order(values: &Map<String, Value>, resolve: impl Fn(&tune::Tunable) -> Vec<PathBuf>)
    -> Result<Vec<&'static tune::Tunable>, String>
{
    let mut rows: Vec<_> = TUNABLES.iter().filter(|t| values.contains_key(t.key)).collect();
    for slot in 0..2 {
        let pos = |name| rows.iter().position(|t| matches!(t.target, tune::Target::F2fs(a, i) if i == slot && a == name));
        let (lo, hi) = (pos("gc_min_sleep_time"), pos("gc_max_sleep_time"));
        let Some(index) = lo.or(hi) else { continue };
        let files = resolve(rows[index]);
        let Some(path) = files.first() else { continue };
        let live_max = tune::gc_peer(path, "gc_max_sleep_time")?;
        let requested = |i: usize| -> Result<u64, String> {
            let t = rows[i];
            tune::validate(t, &values[t.key])?.parse().map_err(|_| format!("invalid {}", t.key))
        };
        let min = match lo { Some(i) => requested(i)?, None => tune::gc_peer(path, "gc_min_sleep_time")? };
        let max = match hi { Some(i) => requested(i)?, None => live_max };
        if min > max { return Err(format!("F2FS {}: minimum GC sleep {min} ms exceeds maximum {max} ms", slot + 1)); }
        if let (Some(a), Some(b)) = (lo, hi) {
            let max_first = min > live_max;
            if (max_first && b > a) || (!max_first && a > b) { rows.swap(a, b); }
        }
    }
    // Disabling SCX must precede fair-class writes in the same transaction.
    if values.get("sched.ext").and_then(Value::as_str)==Some("none") {
        if let Some(i)=rows.iter().position(|t|t.key=="sched.ext"){let row=rows.remove(i);rows.insert(0,row);}
    }
    Ok(rows)
}

/// A preset's value as a word: presets hold numbers, booleans and strings alike.
fn setting_word(v: &Value) -> String { v.as_str().map_or_else(|| v.to_string(), str::to_owned) }

/// A replacing scene/preset must be completely valid before any earlier
/// optimization is restored. Resolve planned sysfs writes without touching
/// hardware and reject conflicts, invalid values and audit failures up front.
fn preflight_replace(values: &Map<String, Value>) -> Result<Vec<(String, PathBuf, String)>, Vec<Value>> {
    let shadowed = tune::shadowed(values);
    let kept: Map<String, Value> = values.iter()
        .filter(|(k, _)| !shadowed.iter().any(|(s, _)| *s == k.as_str()))
        .map(|(k, v)| (k.clone(), v.clone())).collect();
    let mut errors = Vec::new();
    if let Err(error) = gc_sleep_order(&kept, tune::files) {
        errors.push(json!({"key": "optimization_conflict", "ok": false, "error": error}));
    }
    if let Some(conflict) = hardware_policy_overlap(&kept) {
        errors.push(json!({"key": "optimization_conflict", "ok": false, "error": conflict}));
    }
    let rejects: Vec<autotune::Issue> = autotune::audit(&kept, &autotune::AuditCtx::live())
        .into_iter().filter(|i| i.reject).collect();
    let mut planned = Vec::new();
    for k in kept.keys() {
        if tune::find(k).is_none() && !tune::RETIRED_KEYS.contains(&k.as_str()) {
            errors.push(json!({"key": k, "ok": false, "error": "unknown key"}));
        }
    }
    for t in TUNABLES {
        let Some(raw) = kept.get(t.key) else { continue };
        if let Some(issue) = rejects.iter().find(|i| i.key == t.key) {
            errors.push(json!({"key": t.key, "ok": false, "error": format!("refused by the safety audit: {}", issue.msg)}));
            continue;
        }
        if tune::wireless_pm_blocks(t.key, &setting_word(raw)) { continue; }
        // Unavailable features are intentionally skipped by apply_values for
        // cross-hardware presets; do not mount debugfs just for validation.
        let files = tune::files(t);
        if files.is_empty() { continue; }
        let value = match tune::validate(t, raw) {
            Ok(v) => v,
            Err(e) => { errors.push(json!({"key": t.key, "ok": false, "error": e})); continue; }
        };
        match tune::plan_with(t, &value, files) {
            Ok(plan) => planned.extend(plan.into_iter().map(|(p, v)| (t.key.to_owned(), p, v))),
            Err(e) => errors.push(json!({"key": t.key, "ok": false, "error": e})),
        }
    }
    if errors.is_empty() { Ok(planned) } else { Err(errors) }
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

fn snapshot_replace(st: &State, plan: &[(String, PathBuf, String)]) -> Result<ReplaceSnapshot, ReplaceSnapshotError> {
    let mut old = Vec::new();
    let mut stamps = StorageStamps::new();
    let mut seen = std::collections::HashSet::new();
    // What is gone for good has no value to come back to. A file of the plan was found just now.
    for (key, path, _) in st.baseline.iter().filter(|(_, path, _)| !tune::target_gone(path)).chain(plan.iter()) {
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
            // apply_values never writes an unreadable best-effort file (counted as refused): nothing to roll back.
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

/// Applies `values` in table order. Returns per-key results and all-ok.
/// `game`: the writes belong to the game layer (see GameLayer); any other apply made while a game runs
/// takes the files it writes out of that layer, so the game's end leaves them alone.
#[derive(Clone, Copy, PartialEq, Eq)]
enum StorageReview {
    Live, Preset, Boot,
    /// A preset approved or applied in spite of refusals: a drive that is gone or another one is left out.
    Forced,
}

/// Validate selected slots against the reviewed values before any preset
/// restoration. Skip legacy unbound rows, expired session targets and boot targets unavailable at boot.
fn storage_preflight(values: &mut Map<String, Value>, targets: &Value, review: StorageReview)
    -> Result<(StorageStamps, Vec<String>), String>
{
    let shadowed = tune::shadowed(values);
    let mut stamps = StorageStamps::new();
    let mut omitted = Vec::new();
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
                return Err(format!("{key}: review and select the current storage target first"));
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
            return Err(format!("{key}: storage target unavailable or changed; review the profile and select the intended device"));
        }
    }
    for key in &omitted { values.remove(key); }
    Ok((stamps, omitted))
}

fn apply_values(st: &mut State, values: &Map<String, Value>, game: bool) -> (Vec<Value>, bool) {
    apply_values_checked(st, values, game, None, &StorageStamps::new())
}

// PCIe functions often hardwire the legacy latency byte to 00. Do not leave a
// new restore obligation for a successful write that demonstrably did nothing.
// Keep every older original, game layer, ambiguous write and unavailable device.
fn forget_unchanged_latency(st: &mut State, written: &std::collections::HashSet<PathBuf>,
                            read: impl Fn(&Path) -> Option<String>) {
    if written.is_empty() || st.game.is_some() { return; }
    st.baseline.retain(|(k, p, original)| {
        !(k == "pci.latency_timer" && original == "00" && written.contains(p)
          && read(p).as_deref() == Some("00"))
    });
    if !st.baseline.iter().any(|(k, _, _)| k == "pci.latency_timer") {
        st.origins.remove("pci.latency_timer");
    }
}

fn apply_values_checked(st: &mut State, values: &Map<String, Value>, game: bool,
                        replacement: Option<&ReplaceSnapshot>, approved_storage: &StorageStamps) -> (Vec<Value>, bool) {
    // A boot preset or a scene of an earlier version can say "mixed" for a row: the narrower rows decide.
    let combined = match centurion_helpers::scx::combine(&tune::without_summaries(values), centurion_helpers::scx::current().as_deref()) {
        Ok(v) => v, Err(error) => return (vec![json!({"key":"sched.ext","ok":false,"error":error})], false),
    };
    let values = &combined;
    if let Some(error) = centurion_helpers::scx::conflict(values, centurion_helpers::scx::active()) {
        return (vec![json!({"key":"sched.ext","ok":false,"error":error})], false);
    }
    // A global row wins over the narrower rows it covers (tune::SHADOWS): those are left out, not
    // the whole preset - scenes filled at boot defaults carry both.
    let mut results = Vec::new();
    let shadowed = tune::shadowed(values);
    let kept: Map<String, Value>;
    let values = if shadowed.is_empty() { values } else {
        for (k, g) in &shadowed {
            results.push(json!({"key": k, "ok": true, "controlled_by": g, "skipped": format!("controlled by {g} in the same preset")}));
        }
        kept = values.iter().filter(|(k, _)| !shadowed.iter().any(|(s, _)| s == k)).map(|(k, v)| (k.clone(), v.clone())).collect();
        &kept
    };
    if let Some(conflict) = hardware_policy_overlap(values) {
        return (vec![json!({"key": "optimization_conflict", "ok": false, "error": conflict})], false);
    }
    let mut all_ok = true;
    for k in values.keys() {
        if tune::find(k).is_none() && !tune::RETIRED_KEYS.contains(&k.as_str()) {
            results.push(json!({"key": k, "ok": false, "error": "unknown key"}));
            all_ok = false;
        }
    }
    // Hard safety limits (int32-wrapped dirty limits, reserves that OOM the box, ...).
    let rejects: Vec<autotune::Issue> = autotune::audit(values, &autotune::AuditCtx::live()).into_iter().filter(|i| i.reject).collect();
    // Files with a recorded original: IRQ and PCI rows look up hundreds of them under the tune lock.
    let mut recorded: std::collections::HashSet<PathBuf> = st.baseline.iter().map(|(_, p, _)| p.clone()).collect();
    // (result index, tunable, file, value it should hold): read back once all rows are written.
    let mut verify = Vec::new();
    let mut fresh_latency = std::collections::HashSet::new();
    // Table order except for paired GC intervals: pstate first, hot-plug last.
    let order = match gc_sleep_order(values, tune::files) {
        Ok(order) => order,
        Err(error) => return (vec![json!({"key": "optimization_conflict", "ok": false, "error": error})], false),
    };
    let mut first = true;
    for t in order {
        let raw = &values[t.key];
        if centurion_helpers::scx::fair_key(t.key) && centurion_helpers::scx::active() {
            results.push(json!({"key":t.key,"ok":false,"error":"fair-class setting refused while sched_ext is active or unknown"}));
            all_ok = false;
            continue;
        }
        if tune::wireless_pm_blocks(t.key, &setting_word(raw)) {
            // controlled_by: the user turned the switch on themselves, so a scene must not report this row as partial.
            results.push(json!({"key": t.key, "ok": true, "controlled_by": "wireless_pm_lock", "skipped": "held off by the Wi-Fi/Bluetooth power-management master switch"}));
            continue;
        }
        if let Some(i) = rejects.iter().find(|i| i.key == t.key) {
            results.push(json!({"key": t.key, "ok": false, "error": format!("refused by the safety audit: {} (run centurion-autotune audit --fix)", i.msg)}));
            all_ok = false;
            continue;
        }
        if !std::mem::take(&mut first) { std::thread::sleep(tune::KNOB_GAP); }
        if t.debugfs && !tune::ensure_debugfs() {
            results.push(json!({"key": t.key, "ok": true, "skipped": "debugfs unavailable"}));
            continue;
        }
        let fs = tune::files(t);
        let before = tune::reading(t);
        if let Some(snapshot) = replacement.filter(|_| tune::scoped_storage(t)) {
            let expected = snapshot.targets.get(t.key);
            let actual = fs.iter().collect::<std::collections::BTreeSet<_>>();
            if !actual.into_iter().eq(expected.into_iter().flatten()) {
                results.push(json!({"key": t.key, "ok": false, "error": "storage target set changed since replacement preflight"}));
                all_ok = false;
                continue;
            }
        }
        if fs.is_empty() {
            // Absent hardware/kernel feature is not an error for a portable preset.
            results.push(json!({"key": t.key, "ok": true, "skipped": "not available"}));
            continue;
        }
        let v = match tune::validate(t, raw) {
            Ok(v) => v,
            Err(e) => { results.push(json!({"key": t.key, "ok": false, "error": e})); all_ok = false; continue; }
        };
        // Label of the CCD being parked, taken while it is still resolvable.
        let park_label = (t.key == "cpu.ccd_park")
        .then(|| tune::options(t).into_iter().find(|(k, _)| *k == v).map(|(_, l)| l)).flatten();
        let plan = match tune::plan_with(t, &v, fs) {
            Ok(p) => p,
            Err(e) => { results.push(json!({"key": t.key, "ok": false, "error": e})); all_ok = false; continue; }
        };
        let park_cpus: Vec<usize> = plan.iter().filter(|(_, d)| d == "0")
        .filter_map(|(f, _)| f.parent()?.file_name()?.to_str()?.strip_prefix("cpu")?.parse().ok()).collect();
        let (mut written, mut refused, mut errs) = (0, 0, Vec::new());
        let mut write_errors = 0usize;
        // Pass 1: read every original, record the fresh ones. They are
        // persisted in ONE state save *before* any write, so a crash or kill
        // mid-batch still leaves every touched file restorable — without
        // re-serialising the whole state once per file (IRQ affinity and the
        // PCI latency row touch 100+ files each).
        let mut todo: Vec<(PathBuf, String, bool)> = Vec::new();
        let mut prev_n = 0;
        // Files this row should hold its value in afterwards: written ones and those already at it.
        let mut checks: Vec<(PathBuf, String)> = Vec::new();
        let mut row_stamps = StorageStamps::new();
        // Recorded paths that are aliases (not canonical) and the canonical file they name: resolved once per row,
        // not once per baseline entry for every planned file. Rows recorded in this loop are canonical already.
        let mut aliases: Option<std::collections::HashSet<PathBuf>> = None;
        for (f, data) in plan {
            if tune::scoped_storage(t) {
                let Some(stamp) = tune::storage_stamp(t, &f) else { errs.push("storage target identity unavailable".into()); continue };
                if tune::bound_storage(t) && approved_storage.get(&f) != Some(&stamp) {
                    errs.push("storage target changed after approval".into()); continue;
                }
                if let Some(snapshot) = replacement {
                    if snapshot.stamps.get(&f) != Some(&stamp) || !snapshot.targets.get(t.key).is_some_and(|paths| paths.contains(&f)) {
                        errs.push("replacement storage target differs from preflight".into()); continue;
                    }
                }
                let aliases = aliases.get_or_insert_with(|| st.baseline.iter()
                    .filter_map(|(_, p, _)| p.canonicalize().ok().filter(|c| c != p)).collect());
                if aliases.contains(&f) {
                    errs.push("legacy alias overlaps a current storage target; original preserved".into()); continue;
                }
                if recorded.contains(&f) && st.storage_stamps.get(&f) != Some(&stamp) {
                    errs.push("saved storage identity does not match; original preserved".into()); continue;
                }
                row_stamps.insert(f.clone(), stamp);
            }
            let Some(orig) = tune::baseline_value(t, &f) else {
                if tune::best_effort(t) { refused += 1; } else { errs.push(format!("{}: unreadable", f.display())); }
                continue;
            };
            if tune::scoped_storage(t) && tune::storage_stamp(t, &f).as_ref() != row_stamps.get(&f) {
                errs.push("storage identity changed during original read".into()); continue;
            }
            if tune::same_value(t, &orig, &data) { checks.push((f, data)); continue; }
            // The live value decided whether to write; the record holds what to go back to.
            let orig = if tune::scoped_storage(t) { orig } else { tune::original_value(t, &f).unwrap_or(orig) };
            let fresh = !recorded.contains(&f);
            if fresh {
                if st.baseline.len() >= MAX_BASELINE { errs.push("baseline full".into()); break; }
                recorded.insert(f.clone());
                st.baseline.push((t.key.to_owned(), f.clone(), orig));
                if let Some(stamp) = row_stamps.get(&f) { st.storage_stamps.insert(f.clone(), stamp.clone()); }
                st.origins.entry(t.key.to_owned()).or_insert_with(|| origin_of(t.key).to_owned());
                if let (true, Some(g)) = (game, st.game.as_mut()) { g.fresh.insert(f.clone()); }
            } else if let (true, Some(g)) = (game, st.game.as_mut()) {
                // Changed by an earlier layer: remember what it held, the game's end writes that back.
                if !g.fresh.contains(&f) && !g.prev.iter().any(|(_, q, _)| *q == f) {
                    g.prev.push((t.key.to_owned(), f.clone(), orig));
                    prev_n += 1;
                }
            }
            todo.push((f, data, fresh));
        }
        let fresh_n = todo.iter().filter(|x| x.2).count();
        if fresh_n > 0 || prev_n > 0 {
            if let Err(e) = st.save() {
                st.baseline.truncate(st.baseline.len() - fresh_n);
                for (f, _, fresh) in &todo { if *fresh { recorded.remove(f); } }
                if let Some(g) = st.game.as_mut() {
                    for (f, _, fresh) in &todo { if *fresh { g.fresh.remove(f); } }
                    g.prev.truncate(g.prev.len() - prev_n);
                }
                errs.push(format!("state not saved, writes skipped: {e}"));
                todo.clear();
            }
        }
        // Pass 2: write. Failure (including timeout) does not establish that
        // the kernel left the original untouched. Keep those originals for recovery.
        let mut unchanged: std::collections::HashSet<PathBuf> = std::collections::HashSet::new();
        let mut fw_owned = false;
        let mut held: Vec<PathBuf> = Vec::new();  // IRQs the kernel places itself
        // nvidia-powerd must be gone before any CPU goes offline (see tune::powerd_pause).
        let mut powerd_note = None;
        if todo.iter().any(|(_, d, _)| tune::offlines_cpus(t.key, d)) {
            match tune::powerd_pause() {
                Ok(true) => powerd_note = Some("nvidia-powerd stopped while CPUs are offline"),
                Ok(false) => {}
                Err(e) => {
                    errs.push(format!("{e}; CPUs left online"));
                    unchanged.extend(todo.drain(..).filter(|x| x.2).map(|x| x.0));
                }
            }
        }
        // irqbalance would rewrite the affinity within seconds (see tune::irqbalance_pause).
        let mut irq_note: Option<String> = None;
        let mut irq_paused = false;
        if (t.key == "irq.affinity" || t.key.starts_with("irq.")) && !todo.is_empty() {
            if v == "all" {
                // Do not restart irqbalance while other per-device IRQ pins might still be active.
            } else {
                match tune::irqbalance_pause() {
                    Ok(true) => {
                        irq_paused = true;
                        irq_note = Some("irqbalance stopped (it would undo this); restore starts it again".into());
                    }
                    Ok(false) => {}
                    Err(e) => irq_note = Some(e),
                }
            }
        }
        for (f, data, fresh) in todo {
            let result = if tune::scoped_storage(t) {
                // A dynamic slot may have moved since planning. Never silently
                // follow its new device or apply to a target no longer in the row.
                if !tune::files(t).contains(&f) { Err("storage slot changed before write".into()) }
                else { row_stamps.get(&f).ok_or_else(|| "storage stamp missing".to_owned())
                    .and_then(|stamp| tune::write_scoped_storage(t, &f, &data, stamp)) }
            } else { tune::write_value(t, &f, &data) };
            match result {
                Ok(()) => {
                    written += 1;
                    if fresh && !game && t.key == "pci.latency_timer" { fresh_latency.insert(f.clone()); }
                    checks.push((f.clone(), data.clone()));
                    if !game { if let Some(g) = st.game.as_mut() { g.fresh.remove(&f); g.prev.retain(|(_, q, _)| *q != f); } }
                }
                Err(e) => {
                    // A timed-out or rejected operation can have side effects.
                    // Do not remove the saved original on an ambiguous failure.
                    if tune::firmware_owned(t, &e) { fw_owned = true; }
                    else if tune::irq_held(&f, &e) {
                        if fresh { unchanged.insert(f.clone()); }
                        held.push(f);
                    }
                    else if tune::best_effort(t) { refused += 1; } else {
                        if !tune::scoped_storage(t) && !tune::is_hotplug(t.key) && t.key != "sched.ext" {
                            write_errors += 1;
                        }
                        errs.push(e);
                    }
                }
            }
        }
        if !unchanged.is_empty() {
            st.baseline.retain(|(k, q, _)| !(k == t.key && unchanged.contains(q)));
            if let Some(g) = st.game.as_mut() { for f in &unchanged { g.fresh.remove(f); } }
            for f in &unchanged { recorded.remove(f); }
        }
        if !held.is_empty() { tune::remember_held_irqs(&held); }
        // Nothing was changed after all: no restore will ever start irqbalance again.
        if irq_paused && !st.baseline.iter().any(|(k, _, _)| k.starts_with("irq.")) {
            irq_note = Some(match tune::irqbalance_resume() {
                Ok(_) => "no IRQ could be changed; irqbalance started again".into(),
                Err(e) => e,
            });
        }
        if t.key == "cpu.ccd_park" && errs.is_empty() {
            if let Err(e) = tune::record_ccd_park(&v, park_label.as_deref(), &park_cpus) { errs.push(format!("park record: {e}")); }
        }
        if tune::is_hotplug(t.key) {
            // Unpark / SMT on, or an offline write that failed: bring powerd back.
            match tune::powerd_resume() {
                Ok(true) => powerd_note = Some("nvidia-powerd restarted"),
                Ok(false) => {}
                Err(e) => errs.push(e),
            }
        }
        if fw_owned && errs.is_empty() && written == 0 {
            // Not changeable on this machine: same as an absent feature, not a failure.
            results.push(json!({"key": t.key, "ok": true, "skipped": "firmware owns PCIe ASPM (FADT / _OSC); the policy cannot be changed from Linux"}));
            continue;
        }
        let mut r = json!({"key": t.key, "value": v, "written": written, "before": before});
        if refused > 0 { r["refused"] = json!(refused); }
        if !held.is_empty() { r["kept_by_kernel"] = json!(held.len()); }
        if let Some(n) = powerd_note { r["note"] = json!(n); }
        if let Some(n) = irq_note { r["note"] = json!(match r["note"].as_str() { Some(p) => format!("{p}; {n}"), None => n }); }
        if errs.is_empty() {
            r["ok"] = json!(true);
        } else {
            all_ok = false;
            if errs.len() == write_errors { r["write_refused"] = json!(true); }
            errs.truncate(4);
            r["ok"] = json!(false);
            r["error"] = json!(errs.join("; "));
        }
        // Best-effort rows already report what the kernel refused; PCIe hardwires the latency byte etc.
        if !tune::best_effort(t) {
            r["readback_expected"] = json!(checks.len());
            r["readback_matched"] = json!(0);
            r["readback_missing"] = json!(0);
            r["mismatch_count"] = json!(0);
            verify.extend(checks.into_iter().map(|(f, d)| {
                let stamp = row_stamps.get(&f).cloned();
                Readback { row: results.len(), tunable: t, path: f, expected: d, stamp }
            }));
        }
        results.push(r);
        if tune::is_hotplug(t.key) && written > 0 { std::thread::sleep(tune::HOTPLUG_SETTLE); tune::invalidate_topology(); }
    }
    // A successful write() is not proof the value is in effect: the kernel may clamp it, and firmware or
    // another tool may change it right after (the EC re-programs limits on a power-profile write). Read every
    // file back once, after a short settle; a mismatch is reported, `ok` stays as it was.
    // A later row may deliberately overwrite a file an earlier one wrote (per-CCD rows follow the global
    // row): only the last row to write a file is judged by what it reads back.
    let verify = last_writes(&verify, &mut results);
    if !verify.is_empty() || !fresh_latency.is_empty() {
        std::thread::sleep(VERIFY_SETTLE);
        if !fresh_latency.is_empty() {
            if let Some(t) = tune::find("pci.latency_timer") {
                forget_unchanged_latency(st, &fresh_latency, |p| tune::baseline_value(t, p));
            }
        }
        let mut bad: std::collections::BTreeMap<usize, Vec<String>> = std::collections::BTreeMap::new();
        for Readback { row: i, tunable: t, path: f, expected: data, stamp } in verify {
            let live = checked_readback(t, f, stamp.as_ref());
            let Some(live) = live else {
                let n = results[*i]["readback_missing"].as_u64().unwrap_or(0);
                results[*i]["readback_missing"] = json!(n + 1);
                if tune::scoped_storage(t) || t.key=="sched.ext" || replacement.is_some() { all_ok = false; results[*i]["ok"] = json!(false); }
                continue;
            };
            let capped = t.key == "cpu.min_freq" && tune::nonlinear_capped(f, data, &live);
            if capped {
                let n = results[*i]["capped_policies"].as_u64().unwrap_or(0);
                results[*i]["capped_policies"] = json!(n + 1);
            }
            if !capped && !tune::same_value(t, &live, data) && !tune::boost_capped(f, data, &live) {
                bad.entry(*i).or_default().push(format!("{}: set {data}, reads {live}", f.display()));
                if tune::scoped_storage(t) || t.key=="sched.ext" || replacement.is_some() { all_ok = false; results[*i]["ok"] = json!(false); }
            } else {
                let n = results[*i]["readback_matched"].as_u64().unwrap_or(0);
                results[*i]["readback_matched"] = json!(n + 1);
            }
        }
        for (i, mut m) in bad {
            results[i]["mismatch_count"] = json!(m.len());
            m.truncate(4);
            results[i]["mismatch"] = json!(m);
        }
    }
    (results, all_ok)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum RestoreEvidence {
    Failed, Deferred, PolicySkipped, WrittenUnknown, Mismatch, Matched,
    /// The target went away for good (tune::target_gone): nothing is left to restore.
    Gone,
}
impl RestoreEvidence {
    /// The original need not be kept any longer.
    fn settled(self) -> bool { matches!(self, Self::Matched | Self::Gone) }
}
fn restore_receipts(items: &[(String, PathBuf, String)], evidence: &[RestoreEvidence]) -> Vec<Value> {
    let mut rows: std::collections::BTreeMap<&str, [usize; 6]> = std::collections::BTreeMap::new();
    for ((key, _, _), result) in items.iter().zip(evidence.iter()).filter(|(_, e)| **e != RestoreEvidence::Gone) {
        let c = rows.entry(key).or_default();
        c[match result {
            RestoreEvidence::Failed => 0, RestoreEvidence::Deferred => 1, RestoreEvidence::PolicySkipped => 2,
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
    // Returning to a non-overlapping GC interval may require the opposite
    // order to apply. Delay a blocked end until its peer has been restored.
    // The settings of a disk scheduler or governor go back while it is still the chosen one: they leave with it.
    order.sort_by_cached_key(|&i| {
        let (key, path, value) = &items[i];
        let blocked = tune::find(key).is_some_and(|t| {
            matches!(t.target, tune::Target::F2fs("gc_min_sleep_time" | "gc_max_sleep_time", _))
                && stamps.get(path).is_some_and(|stamp| tune::storage_stamp(t, path).as_ref() == Some(stamp))
                && tune::check_gc_write(t, path, value).is_err()
        });
        (!tune::is_hotplug(key), !tune::belongs_to_choice(path), blocked, i)
    });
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
            Err(e) if matches!(tune::find(key).map(|t| &t.target), Some(tune::Target::PciLatency)) && e.contains("skipped (GPU tree or suspended device)") => { evidence[i] = RestoreEvidence::Deferred; }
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
            if k != "pci.latency_timer" || *result != RestoreEvidence::Deferred { return None; }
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
        let deferred = self.evidence.iter().filter(|e| matches!(e, RestoreEvidence::Deferred | RestoreEvidence::PolicySkipped)).count();
        let mut reply = json!({"restored": restored, "errors": self.errors, "per_key": self.per_key});
        if deferred > 0 { reply["deferred"] = json!(deferred); }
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

/// Writes saved originals back (all of them, or only the knobs in `only`).
fn restore_entries(st: &mut State, only: Option<&[String]>) -> Value {
    let selected = |k: &str| only.map_or(true, |o| o.iter().any(|x| x == k));
    let idx: Vec<usize> = (0..st.baseline.len()).filter(|&i| {
        let key=&st.baseline[i].0;
        selected(key) || (key=="sched.ext" && selected("sched.ext_mode"))
    }).collect();
    let items: Vec<(String, PathBuf, String)> = idx.iter().map(|&i| st.baseline[i].clone()).collect();
    // Entries whose original could not be written back stay in the baseline:
    // dropping them would lose the only record of the original value while the
    // knob is still changed. A later restore (GUI, POST, service stop) retries.
    let report = st.restore_batch(&items, &idx, only.is_none());
    // A full restore ends game mode even if some originals could not be
    // written back (those stay recorded for the next restore attempt).
    if only.is_none() { st.sessions.clear(); st.game = None; }
    // An empty baseline is not the end of a game: its requests may all have matched the live values, or a
    // keyed restore took the last row. Only the last POST, stale-game recovery or a full restore end it.
    if st.baseline.is_empty() && st.sessions.is_empty() && st.game.is_none() { st.preset = None; st.source = None; }
    report.into_json()
}

impl GameLayer {
    fn retain_pending(&mut self, items: Vec<(String, PathBuf, String)>, fresh_count: usize, report: &RestoreReport) {
        self.fresh.clear();
        self.prev.clear();
        for (i, row) in items.into_iter().enumerate() {
            if report.evidence.get(i).is_some_and(|e| e.settled()) { continue; }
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
    st.source = g.source.clone();
    if st.baseline.is_empty() { st.preset = None; st.source = None; }
    else if st.source.is_none() { st.source = Some("manual".into()); }
    if !report.settled() || report.errors.iter().any(|e| !service_restart_error(e)) {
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
        if !restore_confirmed(&stale) {
            let saved = st.save().err();
            return json!({"ok": false, "error": "stale game restoration incomplete; retry restore before applying new settings", "stale_game_released": stale, "state_error": saved, "state": summary(&st)});
        }
        record_history("game", None, &stale, &stale, None);
    }
    // A trial nobody kept in time goes back first, whatever became of its timer.
    if let Some(t) = trial::load().filter(|t| t.left_ms() <= 0) {
        let preset = st.preset.clone();
        let reverted = t.revert(&mut st);
        if let Err(e) = st.save() { return json!({"ok": false, "error": e, "state": summary(&st)}); }
        record_history("trial", preset, &reverted, &reverted, None);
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
    // Whatever wrote on top of a running trial, or a game that started on it, built on its values: they stay.
    let own_trial = out["trial"]["id"].as_str().map(str::to_owned);
    if own_trial.is_none() && out.get("rolled_back").is_none() && (wrote || out["applied"] == true || st.refcount() > 0) { trial::clear(); }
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
        if let Some(e) = record_history(source, preset, &Value::Array(rows), &out, own_trial.as_deref()) { out["history_error"] = json!(e); }
    }
    out["state"] = summary(&st);
    out
}

/// Every per-key row of a reply, in the order the values were written: restores before the values set on top of them.
fn collect_rows(out: &Value, rows: &mut Vec<Value>) {
    if out.get("rolled_back").is_some() {
        rows.extend(out["reverted"].as_array().into_iter().flatten().cloned());
        return;
    }
    rows.extend(out["restored"]["per_key"].as_array().into_iter().flatten().cloned());
    for r in out["results"].as_array().into_iter().flatten() {
        match r["per_key"].as_array() { Some(a) => rows.extend(a.iter().cloned()), None => rows.push(r.clone()) }
    }
    rows.extend(out["applied"].as_array().into_iter().flatten().cloned());
}

/// One line for what `rows` changed (none when nothing did). Returns why it could not be written.
fn record_history(source: &str, preset: Option<String>, rows: &Value, reply: &Value, trial: Option<&str>) -> Option<String> {
    let mut nested = Vec::new();
    let rows = match rows.as_array() { Some(a) => a, None => {
        nested.extend(reply["reverted"].as_array().or(reply["per_key"].as_array()).into_iter().flatten().cloned());
        &nested
    } };
    let (changes, refused) = centurion_helpers::tunehistory::changes(rows);
    if changes.is_empty() { return None; }
    let mut record = json!({"t": receipt_time().unwrap_or(0), "boot": centurion_helpers::bootguard::boot_id(),
        "op": OP.get().map_or("", |i| i.op.as_str()), "source": source, "preset": preset,
        "ok": refused.is_empty() && reply["ok"] != false, "changes": changes, "refused": refused});
    if let Some(id) = trial.or(reply["trial"].as_str()) { record["trial"] = json!(id); }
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
    p.as_str().filter(|s| !s.is_empty() && s.len() <= 64 && s.chars().all(|c| c.is_alphanumeric() || " _-.".contains(c))).map(str::to_owned)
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
    for (key, _, _) in &st.baseline {
        if !values.contains_key(key) && !stale.contains(key) { stale.push(key.clone()); }
    }
    if stale.is_empty() { Value::Null } else { restore_entries(st, Some(&stale)) }
}

fn apply_scene_values(
    st: &mut State,
    values: &Map<String, Value>,
    preset: Option<String>,
    restore: impl FnOnce(&mut State, &Map<String, Value>) -> Value,
    apply: impl FnOnce(&mut State, &Map<String, Value>) -> (Vec<Value>, bool),
) -> Value {
    st.preset = None;
    st.source = Some("manual".into());
    let restored = restore(st, values);
    // Independently validated targets can still be applied after a restore
    // failure. Originals and device identities remain in the shared state.
    let (results, settings_ok) = apply(st, values);
    let ok = settings_ok && obsolete_restore_ok(&restored);
    if ok { st.preset = preset; }
    if values.is_empty() && st.baseline.is_empty() { st.source = None; }
    json!({"ok": ok, "applied": ok, "results": results, "restored": restored,
           "error": (!ok).then_some("some settings could not be applied")})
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

/// The preflight again without the settings `errors` name. An error that belongs to no single setting stands.
fn preflight_without(values: &mut Map<String, Value>, errors: &[Value]) -> Result<Vec<(String, PathBuf, String)>, Vec<Value>> {
    let named = |values: &Map<String, Value>, e: &Value| e["key"].as_str().is_some_and(|k| values.contains_key(k));
    let general: Vec<Value> = errors.iter().filter(|e| !named(values, e)).cloned().collect();
    if !general.is_empty() { return Err(general); }
    for key in errors.iter().filter_map(|e| e["key"].as_str()) { values.remove(key); }
    preflight_replace(values)
}

/// Settings of a plan whose present value cannot be saved: they could not be taken back.
fn unreadable_rows(plan: &[(String, PathBuf, String)]) -> Vec<Value> {
    let keys: std::collections::BTreeSet<&str> = plan.iter().map(|(k, _, _)| k.as_str()).collect();
    keys.into_iter().filter_map(|key| {
        let rows: Vec<_> = plan.iter().filter(|(k, _, _)| k == key).cloned().collect();
        let error = match snapshot_replace(&State::default(), &rows).err()? {
            ReplaceSnapshotError::Rejected(e) => e,
            ReplaceSnapshotError::StorageIdentityUnavailable(_) => "storage target identity unavailable".into(),
        };
        Some(json!({"key": key, "ok": false, "error": error}))
    }).collect()
}

// A trial may tolerate individual device refusals, never audit, identity,
// snapshot or state errors. Require a real, independently confirmed gain.
fn partial_trial_possible(rows: &[Value]) -> bool {
    rows.iter().any(|r| apply_readback_confirmed(r) && r["written"].as_u64().unwrap_or(0) > 0)
        && rows.iter().all(|r| r["ok"] == true || (
            r["readback_missing"] == 0 && r["key"] != "sched.ext"
            && (r["write_refused"] == true || (r.get("error").is_none()
                && r["mismatch_count"].as_u64().unwrap_or(0) > 0))))
}

/// Core of direct `apply` and the approved-preset operations.
fn apply_with(values: &Map<String, Value>, req: &Value, scene_apply: bool,
              targets: &Value, review: StorageReview) -> Value {
    let mut values = tune::without_summaries(values);
    let (approved_storage, omitted) = match storage_preflight(&mut values, targets, review) {
        Ok(approved) => approved,
        Err(error) => return json!({"ok": false, "applied": false, "no_write_reason": "storage_target_changed", "error": error}),
    };
    let values = &values;
    if values.len() > TUNABLES.len() { return json!({"ok": false, "error": "too many values"}); }
    let mode = if scene_apply { "manual" } else { req["mode"].as_str().unwrap_or("manual") };
    if !["manual", "game"].contains(&mode) { return json!({"ok": false, "error": "mode must be manual or game"}); }
    let preset = valid_preset(&req["preset"]);
    let replace = scene_apply || req["replace"].as_bool().unwrap_or(false);
    if replace && mode != "manual" { return json!({"ok": false, "error": "replace is only valid in manual mode"}); }
    let release = match released(req, values, mode, replace) { Ok(k) => k, Err(e) => return json!({"ok": false, "applied": false, "error": e}) };
    let trial_ms = match trial::asked(req) { Ok(ms) => ms, Err(e) => return json!({"ok": false, "applied": false, "error": e}) };
    if trial_ms.is_some() && (scene_apply || mode != "manual") { return json!({"ok": false, "applied": false, "error": "trial_ms is only valid in manual mode"}); }
    let owner = if mode == "game" { session_owner(req) } else { (None, None) };
    let base = autotune::Pressure::sample();
    let verified = req["require_verified"].as_bool() == Some(true);
    let allow_partial = req["allow_partial"] == true;
    if allow_partial && (req["op"] != "apply_preset" || scene_apply || verified || mode != "manual"
        || !(replace || trial_ms.is_some()) || !release.is_empty() || preset.is_none()) {
        return json!({"ok":false,"applied":false,"error":"partial application requires an approved preset applied by hand"});
    }
    let mut out = locked(|st| claim_guard((|| {
        if verified {
            if mode != "manual" || replace || st.refcount() != 0 || st.game.is_some() || st.baseline.iter().any(|(k, _, _)| k != "pci.latency_timer") {
                return json!({"ok":false,"applied":false,"error":"verified Apply requires the same clean baseline and no game session"});
            }
            let Some(name) = preset.as_deref() else { return json!({"ok":false,"applied":false,"error":"verified Apply requires a named preset"}); };
            if let Err(e) = abverify::authorize(name, values, &req["verified_for"]) { return json!({"ok":false,"applied":false,"error":e}); }
        }
        if trial_ms.is_some() && (st.refcount() > 0 || st.game.is_some()) {
            return json!({"ok": false, "applied": false, "game_active": true, "error": "a trial is not possible while a game runs; nothing changed"});
        }
        let combined = match centurion_helpers::scx::combine(values, centurion_helpers::scx::current().as_deref()) {
            Ok(v) => v, Err(error) => return json!({"ok":false,"applied":false,"error":error}),
        };
        let mut combined = combined;
        let named = combined.clone();
        let mut left_out: Vec<Value> = Vec::new();
        let values = &combined;
        let unwind_scx = replace && scene_apply && !values.contains_key("sched.ext")
            && values.keys().any(|k| centurion_helpers::scx::fair_key(k))
            && st.baseline.iter().any(|(k, _, orig)| k == "sched.ext" && centurion_helpers::scx::can_restore_disabled(orig));
        if let Some(error) = centurion_helpers::scx::conflict(values, centurion_helpers::scx::active() && !unwind_scx) {
            return json!({"ok":false,"applied":false,"error":error});
        }
        let mut restored = Value::Null;
        let mut before = None;
        let mut saved = ReplaceSnapshot::default();
        if replace {
            // A scene switch (e.g. AC → battery) must not yank a running game's tuning.
            if st.refcount() > 0 {
                return json!({"ok": false, "applied": false, "game_active": true,
                    "error": format!("game mode is active ({} session(s)); tuning left unchanged", st.refcount())});
            }
            if scene_apply {
                if let Some(raw)=values.get("sched.ext") {
                    let t=tune::find("sched.ext").expect("scheduler tunable");
                    if !tune::files(t).is_empty() {
                        if let Err(error)=tune::validate(t,raw).and_then(|v|tune::plan(t,&v)) {
                            return json!({"ok":false,"applied":false,"error":error});
                        }
                    }
                }
                if unwind_scx {
                    let restored = restore_entries(st, Some(&["sched.ext".into()]));
                    if !scx_unwound(&restored, centurion_helpers::scx::active(), centurion_helpers::scx::current().as_deref()) {
                        return json!({"ok":false,"applied":false,"error":"scheduler restore not verified","restored":restored});
                    }
                }
                return apply_scene_values(st, values, preset.clone(), restore_obsolete,
                    |st, values| apply_values_checked(st, values, false, None, &approved_storage));
            }
        }
        // A verified preset was measured as a whole: like a replacement, it holds entirely or not at all. So does a
        // trial, which needs the way back anyway.
        if replace || verified || trial_ms.is_some() {
            let mut plan = preflight_replace(values);
            if let (true, Err(errors)) = (allow_partial, &plan) {
                left_out = errors.clone();
                plan = preflight_without(&mut combined, &left_out);
            }
            if let (true, Ok(rows)) = (allow_partial, &plan) {
                let unread = unreadable_rows(rows);
                if !unread.is_empty() {
                    plan = preflight_without(&mut combined, &unread);
                    left_out.extend(unread);
                }
            }
            let plan = match plan {
                Ok(p) => p,
                Err(errors) => return json!({"ok": false, "applied": false, "error": "preflight rejected values; nothing changed", "results": errors}),
            };
            saved = match snapshot_replace(st, &plan) {
                Ok(s) => s,
                Err(e) => return e.reply(),
            };
            if approved_storage.iter().any(|(path, stamp)| saved.stamps.get(path) != Some(stamp)) {
                return json!({"ok": false, "applied": false, "no_write_reason": "storage_target_changed",
                              "error": "storage target changed during replacement preflight"});
            }
            before = Some(st.clone());
            let preset_before_restore = st.preset.clone();
            // A setting the preset names and this computer refuses is not obsolete: it stays as it is.
            if replace { restored = restore_obsolete(st, &named); }
            else if !release.is_empty() { restored = restore_entries(st, Some(&release)); }
            if !allow_partial && !obsolete_restore_ok(&restored) {
                return rollback_replace(st, before.take().unwrap(), &saved, json!({
                    "ok": false, "applied": false, "error": "could not restore obsolete settings before replacement",
                    "failure_stage": "restore_previous", "previous_preset": preset_before_restore,
                    "restored": restored,
                }));
            }
            if replace || verified { st.preset = preset.clone(); }
        } else if !release.is_empty() {
            restored = restore_entries(st, Some(&release));
        }
        if mode == "game" {
            if let Some(reply) = begin_game(st, owner, false) { return reply; }
        }
        if mode == "manual" && st.refcount() > 0 {
            // A manual Apply while a game runs: the state stays "game" (stale-launcher cleanup keys on it);
            // the manual layer is what the game's end returns to.
            if let Some(g) = st.game.as_mut() {
                g.source = Some("manual".into());
                if preset.is_some() { g.preset = preset.clone(); }
            }
        } else {
            if !replace { st.preset = preset.clone().or(st.preset.take()); }
            st.source = Some(mode.to_owned());
        }
        // Left out before the check because their drive is another one now. Retired keys are no settings any more.
        let drive_missing = omitted.iter().any(|k| tune::find(k).is_some());
        let values = &combined;
        let (mut results, mut ok) = apply_values_checked(st, values, mode == "game", before.is_some().then_some(&saved), &approved_storage);
        // Best-effort per-device refusals (managed IRQs, suspended PCI/USB devices) stay "refused" in
        // the results but do not fail a replace: the kernel refuses them on every attempt, so a scene
        // switch would always roll back, while the same preset applied by hand succeeds.
        if allow_partial {
            let whole = ok && left_out.is_empty() && !drive_missing && obsolete_restore_ok(&restored);
            if !(replace && whole) { st.preset = None; } // A part must never claim to be the complete preset.
            if !ok { ok = partial_trial_possible(&results); }
            else if restored["restored"].as_u64().unwrap_or(0) == 0 && !results.iter().any(|r| r["written"].as_u64().unwrap_or(0) > 0) {
                results.extend(left_out);
                return rollback_replace(st, before.take().unwrap(), &saved, json!({
                    "ok":false, "applied":false, "results":results,
                    "error":"Nothing was written. Values already match, were skipped or were refused."
                }));
            }
        }
        if !allow_partial { ok &= obsolete_restore_ok(&restored); }
        let mut partial = allow_partial && ok && (!left_out.is_empty() || drive_missing || !obsolete_restore_ok(&restored));
        results.extend(left_out);
        if values.is_empty() && st.baseline.is_empty() && st.refcount() == 0 { st.source = None; }
        partial |= allow_partial && ok && results.iter().any(|r| r["ok"] != true
            || r.get("skipped").is_some() || r["refused"].as_u64().unwrap_or(0) > 0);
        let result = json!({"ok": ok, "applied": ok, "partial": partial, "results": results, "restored": restored,
            "error": (!ok).then_some("some settings could not be applied")});
        match before {
            Some(before) if !ok => rollback_replace(st, before, &saved, result),
            Some(before) => match trial_ms.map(|ms| trial::arm(&before, &saved, ms)) {
                None => result,
                Some(Ok(running)) => { let mut result = result; result["trial"] = running; result }
                // Without the timer there is no trial: the values go back at once.
                Some(Err(e)) => {
                    let mut out = rollback_replace(st, before, &saved, result);
                    if out["rolled_back"] == true { out["error"] = json!(e); }
                    out
                }
            },
            None => result,
        }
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
        let ok = restore_confirmed(&r);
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
        let (results, all_ok) = apply_values(st, &values, false);
        let verified: std::collections::BTreeSet<&str> = results.iter().filter(|x| apply_readback_confirmed(x))
            .filter_map(|x| x["key"].as_str()).collect();
        let failed: Vec<String> = values.keys().filter(|k| !verified.contains(k.as_str())).cloned().collect();
        // Only a fully verified row may release its recovery originals.
        st.baseline.retain(|(k, _, _)| !verified.contains(k.as_str()));
        if st.baseline.is_empty() { st.sessions.clear(); st.game = None; st.preset = None; st.source = None; }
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

fn preset_name(s: &str) -> Option<String> {
    let ok = !s.is_empty() && s.len() <= 64 && s.chars().next().is_some_and(char::is_alphanumeric)
        && s.chars().all(|c| c.is_alphanumeric() || " _-.".contains(c)) && !s.contains("..");
    ok.then(|| s.to_owned())
}

fn preset_file(name: &str) -> Option<String> { preset_name(name).map(|n| format!("{PRESET_DIR}/{n}.json")) }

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
    st.game = Some(GameLayer { scene_only, preset: st.preset.clone(), source: st.source.clone(), ..Default::default() });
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
    let review = if req["allow_partial"] == true { StorageReview::Forced } else { StorageReview::Preset };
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
    let (_, omitted) = storage_preflight(&mut c, bindings, if force { StorageReview::Forced } else { StorageReview::Preset })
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
    let mut out = check_preset_dir(Path::new(PRESET_DIR));
    if out["ok"] == true {
        if let Some(boot) = check_boot_copy(Path::new(BOOT_FILE)) { out["boot"] = boot; }
    }
    out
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
        let Some(name) = path.file_stem().and_then(|s| s.to_str()).filter(|n| preset_name(n).as_deref() == Some(*n)) else { continue };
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
            let (_, unbound) = match storage_preflight(&mut clean, bindings, StorageReview::Preset) {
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
    let (approved_storage, omitted) = match storage_preflight(&mut values, &b["storage_targets"], StorageReview::Boot) {
        Ok(approved) => approved,
        Err(error) => return json!({"ok": false, "applied": false, "error": error, "boot_wake_errors": wake_errs}),
    };
    let base = autotune::Pressure::sample();
    let mut out = locked(|st| {
        st.preset = valid_preset(&b["preset"]);
        st.source = Some("boot".into());
        let (mut results, ok) = apply_values_checked(st, &values, false, None, &approved_storage);
        results.extend(omitted.iter().map(|key| json!({
            "key": key, "ok": true, "skipped": "saved storage target could not be verified at boot",
        })));
        json!({"ok": ok, "applied": true, "results": results, "error": (!ok).then_some("some settings could not be applied")})
    });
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
        if let Some(r) = centurion_helpers::unlock::refuse(authorization) { return r; }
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

    #[test]
    fn partial_trial_requires_success_and_never_ignores_preflight_errors() {
        let success = json!({"ok":true,"written":1,"readback_expected":1,"readback_matched":1,"readback_missing":0,"mismatch_count":0});
        let mismatch = json!({"key":"cpu.min_freq","ok":false,"mismatch_count":1,"readback_missing":0});
        assert!(!partial_trial_possible(std::slice::from_ref(&mismatch)));
        assert!(partial_trial_possible(&[success.clone(), mismatch]));
        assert!(partial_trial_possible(&[success.clone(), json!({"ok":false,"write_refused":true,"readback_missing":0})]));
        assert!(!partial_trial_possible(&[success.clone(), json!({"ok":false,"error":"audit"})]));
        assert!(!partial_trial_possible(&[success, json!({"ok":false,"readback_missing":1,"mismatch_count":1})]));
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
        let v=json!({"sched.ext":"none","sched.base_slice_ns":"1000000"});
        let order=gc_sleep_order(v.as_object().unwrap(), |_|vec![]).unwrap();
        assert_eq!(order.first().unwrap().key,"sched.ext");
    }
    #[test]
    fn gc_sleep_pairs_respect_live_limits_and_write_order() {
        let dir = std::env::temp_dir().join(format!("centurion-gc-{}-{}", env!("CARGO_BIN_NAME"), std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("gc_min_sleep_time"), "30000").unwrap();
        fs::write(dir.join("gc_max_sleep_time"), "60000").unwrap();
        let lo = "f2fs.fs1.live.gc_min_sleep_time";
        let hi = "f2fs.fs1.gc_max_sleep_time";
        let order = |v: Value| gc_sleep_order(v.as_object().unwrap(), |t| {
            if let tune::Target::F2fs(a, 0) = t.target { vec![dir.join(a)] } else { vec![] }
        }).map(|rows| rows.iter().map(|t| t.key).collect::<Vec<_>>());
        assert!(order(json!({(hi): 20000})).is_err());
        assert!(order(json!({(lo): 70000})).is_err());
        assert!(order(json!({(lo): 40000, (hi): 35000})).is_err());
        assert_eq!(order(json!({(lo): 70000, (hi): 90000})).unwrap(), [hi, lo]);
        assert_eq!(order(json!({(lo): 10000, (hi): 20000})).unwrap(), [lo, hi]);
        assert_eq!(order(json!({(hi): "30000"})).unwrap(), [hi]);
        let check = |key, attr: &str, value| tune::check_gc_write(tune::find(key).unwrap(), &dir.join(attr), value);
        assert!(check(lo, "gc_min_sleep_time", "70000").is_err());
        assert!(check(hi, "gc_max_sleep_time", "20000").is_err());
        fs::write(dir.join("gc_min_sleep_time"), "10000").unwrap();
        assert!(check(hi, "gc_max_sleep_time", "20000").is_ok());
        fs::remove_file(dir.join("gc_min_sleep_time")).unwrap();
        assert!(order(json!({(hi): 80000})).is_err());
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
            assert!(snapshot_replace(&st, &[]).is_ok(), "{key}");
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
    fn scene_apply_keeps_writes_and_originals_after_failures() {
        let old = ("blk.read_ahead_kb".into(), PathBuf::from("/sys/example"), "128".into());
        let new = ("vm.swappiness".into(), PathBuf::from("/proc/sys/vm/swappiness"), "60".into());
        let mut st = State { preset: Some("previous".into()), baseline: vec![old.clone()], ..Default::default() };
        let requested = Map::from_iter([("vm.swappiness".into(), json!(10)), ("blk.scheduler".into(), json!("none"))]);
        let reply = apply_scene_values(&mut st, &requested, Some("daily".into()),
            |_, _| json!({"restored": 0, "errors": [{"key": "blk.read_ahead_kb", "error": "identity unavailable"}]}),
            |st, _| {
                st.baseline.push(new.clone());
                (vec![json!({"key": "blk.scheduler", "ok": false, "written": 0}),
                      json!({"key": "vm.swappiness", "ok": true, "written": 1})], false)
            });
        assert_eq!(st.baseline, [old, new]);
        assert!(st.preset.is_none());
        assert_eq!(reply["ok"], false);
        assert_eq!(reply["results"][1]["written"], 1);
        assert!(reply.get("rolled_back").is_none());
        assert_eq!(reply["restored"]["errors"][0]["key"], "blk.read_ahead_kb");
    }

    #[test]
    fn unavailable_storage_reports_a_clean_preflight_refusal_only() {
        let unavailable = PathBuf::from("/nonexistent-centurion-test/queue/read_ahead_kb");
        let plan = [("blk.read_ahead_kb".into(), unavailable, "128".into())];
        let result = snapshot_replace(&State::default(), &plan).err().unwrap().reply();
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
        assert!(preset_name("Gaming 2").is_some());
        let long = "a".repeat(65);
        for bad in ["", ".x", "a/b", "a..b", "x\n", long.as_str()] { assert!(preset_name(bad).is_none(), "{bad:?}"); }
    }
}
