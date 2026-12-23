//! The advanced part of a Ryzen profile. A scene may replay only a complete,
//! previously tested set in the same power mode. Never trust a profile file
//! to approve itself or to provide the rollback values.
use super::{
    before_write, boot_ms, clear, restore, restore_advanced, save, start, Backup, Setting, Trial,
};
use centurion_helpers::{bootguard, calctx, calibration_hold, helper_lock, unlock};
use serde::{Deserialize, Serialize};
use serde_json::{json, Map, Value};

#[derive(Serialize, Deserialize)]
struct Change {
    old: Setting,
    target: Setting,
}

#[derive(Serialize, Deserialize)]
pub(super) struct Plan {
    mode: String,
    changes: Vec<Change>,
    // Persist the prefix *before* each send, including a possibly partial row.
    attempted: usize,
}

fn check_mode(mode: &str) -> Result<(), String> {
    if mode.is_empty() || !calctx::advanced_mode(mode, calctx::current_profile().as_deref()) {
        return Err("Advanced settings require the requested power mode to be active".into());
    }
    if calibration_hold().is_some() {
        return Err("Calibration active".into());
    }
    Ok(())
}

fn check_key(mode: &str, key: &str) -> Result<(), String> {
    if calctx::advanced_key_allowed(mode, key) {
        Ok(())
    } else {
        Err(format!("{key}: not writable in power mode {mode}"))
    }
}

fn read_one(name: &str) -> Result<Value, String> {
    if !calctx::advanced_key_known(name) {
        return Err("Unknown advanced feature".into());
    }
    let old = Setting::read(name)?;
    Ok(json!({"ok":true,"live":old,"qualified":old.qualified(),
        "experimental_chiplet":old.experimental_chiplet(),"trial_bounds":old.trial_bounds()}))
}

fn read_page(feature: &str) -> Result<Value, String> {
    let mode = calctx::current_profile();
    let mut out = if feature == "limits" {
        let inventory = centurion_helpers::smu::advanced::inventory();
        let mut rows = Map::new();
        for key in [
            "ppt", "stapm", "fast", "slow", "tdc", "edc", "tctl", "scalar", "fmax",
        ] {
            if inventory["features"][key]["mapped"] != true {
                continue;
            }
            if key == "fast" && inventory["features"]["ppt"]["mapped"] == true {
                continue;
            }
            rows.insert(
                key.into(),
                read_one(key).unwrap_or_else(|error| json!({"ok":false,"error":error})),
            );
        }
        json!({"ok":true,"rows":rows})
    } else {
        read_one(feature)?
    };
    if calctx::current_profile() != mode {
        return Err("Power mode changed during read".into());
    }
    out["mode"] = json!(mode);
    Ok(out)
}

fn decode(target: &Value) -> Result<Vec<Setting>, String> {
    let map = target
        .as_object()
        .filter(|m| !m.is_empty() && m.len() <= 11)
        .ok_or("Missing advanced settings")?;
    if map.contains_key("ppt") && map.contains_key("fast") {
        return Err("PPT and fast PPT cannot be combined".into());
    }
    map.iter()
        .map(|(key, v)| {
            serde_json::from_value(json!({(key):v}))
                .map_err(|_| format!("Invalid advanced setting: {key}"))
        })
        .collect()
}

fn approval(mode: &str, targets: &Value, grant: bool) -> Value {
    json!({"op":"advanced_preset","scene":true,"approve":grant,
        "params":{"mode":mode,"target":targets}})
}

impl Plan {
    fn targets(&self) -> Value {
        let mut out = json!({});
        for c in &self.changes {
            let key = c.target.name();
            out[key] = json!(c.target)[key].clone();
        }
        out
    }

    fn verify(&self) -> Result<(), String> {
        check_mode(&self.mode)?;
        for c in &self.changes {
            check_key(&self.mode, c.target.name())?;
            if !c.target.experimental_chiplet() || !c.target.permits(&c.old) {
                return Err("Only verified HX settings can be kept".into());
            }
            c.target.check_related_limits()?;
            c.target.verify()?;
        }
        check_mode(&self.mode)
    }

    pub(super) fn rollback(&self) -> Value {
        self.rollback_with(|c| restore_advanced(&c.old, Some(&c.target), Some(&self.mode)))
    }

    fn rollback_with(&self, mut revert: impl FnMut(&Change) -> Value) -> Value {
        let mut errors = Vec::new();
        for c in self.changes.iter().take(self.attempted).rev() {
            if c.old == c.target {
                continue;
            }
            let r = revert(c);
            if r["rollback_verification"] != "verified" {
                errors.push(format!("{}: {}", c.old.name(), r["rollback_detail"]));
            }
        }
        if errors.is_empty() {
            json!({"state":"original","rollback_verification":"verified"})
        } else {
            json!({"state":"unknown","rollback_verification":"failed","rollback_detail":errors.join(", ")})
        }
    }
}

pub(super) fn finish(trial: &Trial, approve: bool) -> Result<Option<String>, String> {
    let Backup::Group(plan) = &trial.baseline else {
        return Err("Missing advanced plan".into());
    };
    if !trial.verified_hx || trial.restored.is_some() || plan.attempted != plan.changes.len() {
        return Err("Incomplete or unverified trial".into());
    }
    plan.verify()?;
    let guard = bootguard::read();
    if !trial.can_confirm_hx(boot_ms()?, &guard) {
        return Err("Trial expired or guard changed".into());
    }
    // The approval request is bound to this trial's verified target set in memory.
    // Do not publish a new persistent permission until the trial is closed.
    let pending = approve.then(|| approval(&plan.mode, &plan.targets(), true));
    if approve {
        unlock::require(&Value::Null).map_err(|e| e["error"].as_str().unwrap_or("Locked").to_owned())?;
    }
    check_mode(&plan.mode)?;
    if trial.expired()? {
        return Err("Trial expired".into());
    }
    close(pending, || bootguard::finish_advanced(&trial.id), clear, |req| unlock::require(req).map(|_| ()))
}

/// Closes the kept trial and only then publishes its approval. The settings are kept by then, so a failed
/// approval is a warning (and an older approval stays as it was).
fn close(
    pending: Option<Value>, guard: impl FnOnce() -> Result<(), String>, journal: impl FnOnce() -> Result<(), String>,
    grant: impl FnOnce(&Value) -> Result<(), Value>,
) -> Result<Option<String>, String> {
    guard()?;
    journal()?;
    Ok(pending.and_then(|req| grant(&req).err())
        .map(|e| e["error"].as_str().unwrap_or("Scene approval failed").to_owned()))
}

fn apply(trial: &mut Trial, replay: bool) -> Result<(), String> {
    loop {
        if trial.expired()? {
            return Err("Trial expired".into());
        }
        let Backup::Group(plan) = &mut trial.baseline else {
            unreachable!()
        };
        let Some(change) = plan.changes.get(plan.attempted) else {
            break;
        };
        let key = change.old.name();
        let target = change.target.clone();
        let old = change.old.clone();
        let mode = plan.mode.clone();
        check_key(&mode, target.name())?;
        if Setting::read(key)? != old {
            return Err(format!("{key}: baseline changed"));
        }
        check_mode(&mode)?;
        if target == old {
            plan.attempted += 1;
            continue;
        }
        if !replay {
            unlock::require(&Value::Null).map_err(|_| "Window locked during trial")?;
        }
        plan.attempted += 1;
        save(trial)?;
        check_mode(&mode)?;
        if trial.expired()? {
            return Err("Trial expired before write".into());
        }
        target
            .write()
            .and_then(|_| target.verify_against(&old))
            .map_err(|e| format!("{key}: {e}"))?;
    }
    let Backup::Group(plan) = &trial.baseline else {
        unreachable!()
    };
    check_mode(&plan.mode)?;
    trial.verified_hx = plan.changes.iter().all(|c| c.target.experimental_chiplet());
    if trial.expired()? {
        return Err("Trial expired".into());
    }
    if replay {
        finish(trial, false).map(|_| ())
    } else {
        save(trial)
    }
}

pub(crate) fn run(params: &Map<String, Value>, op: &str) -> Result<Value, String> {
    let _lock = helper_lock(calctx::CO_LOCK)?;
    if calibration_hold().is_some() {
        return Err("Calibration active".into());
    }
    if op == "advanced_read" {
        return read_page(
            params
                .get("feature")
                .and_then(Value::as_str)
                .ok_or("Missing feature")?,
        );
    }
    before_write(false)?;
    let replay = op == "advanced_preset";
    let mode = params
        .get("mode")
        .and_then(Value::as_str)
        .ok_or("Read the active power mode first")?;
    check_mode(mode)?;
    let targets = decode(params.get("target").ok_or("Missing target")?)?;
    // Clients filter profiles first. Never silently narrow a direct request
    // or approve a different set than the one that was tested.
    for target in &targets {
        check_key(mode, target.name())?;
    }
    let mut plan = Plan {
        mode: mode.into(),
        changes: Vec::new(),
        attempted: 0,
    };
    if replay {
        // Ignore caller-supplied routing/approval flags. Only Keep can grant this.
        let req = approval(mode, &params["target"], false);
        if unlock::require(&req).is_err() {
            return Ok(json!({"ok":false,"scene_approval_required":true,
                "error":"Test the selected Ryzen settings and approve them for presets in this power mode first."}));
        }
    } else if let Some(r) = unlock::refuse(&Value::Null) {
        return Ok(r);
    }
    for target in targets {
        let key = target.name();
        let old = Setting::read(key).map_err(|e| format!("{key}: {e}"))?;
        if !replay && params.get("expected").map(|v| &v[key]) != Some(&json!(old)[key]) {
            return Err(format!("{key}: live settings changed. Read them again."));
        }
        if !old.qualified() || (replay && !old.experimental_chiplet()) || !target.permits(&old) {
            return Err(format!(
                "{key}: unsupported or outside allowed trial limits"
            ));
        }
        target.check_related_limits()?;
        target.preflight_write()?;
        old.verify()?;
        plan.changes.push(Change { old, target });
    }
    // Validate coupled targets against each other as well as the current limits.
    check_pairs(&plan.targets())?;
    if !replay {
        if let Some(r) = unlock::refuse(&Value::Null) {
            return Ok(r);
        }
    }
    check_mode(mode)?;
    if replay && plan.changes.iter().all(|c| c.old == c.target) {
        return Ok(json!({"ok":true,"unchanged":true,"verification":"verified"}));
    }
    let mut trial = start(Backup::Group(plan), None)?;
    if let Err(error) = bootguard::begin_advanced(&trial.id, "preset") {
        clear()?;
        return Err(error);
    }
    let mut out = json!({"ok":false,"trial":trial.id,"deadline_ms":trial.deadline_ms});
    if let Err(error) = apply(&mut trial, replay) {
        let reason = error.rsplit(": ").next().unwrap_or("");
        out["verification"] = json!(match reason {
            "conflict" | "mismatch" | "clamped" => reason,
            _ => "unavailable",
        });
        if reason == "clamped" {
            out["classification_basis"] =
                json!("stable intermediate value on three reads; firmware cause inferred");
        }
        out["error"] = json!(error);
        restore(&mut trial, &mut out)?;
        if out["state"] != "original" {
            out["error"] = json!(format!(
                "{error}. Rollback unverified: {}",
                out["rollback_detail"]
            ));
        }
        return Ok(out);
    }
    if replay {
        return Ok(json!({"ok":true,"verification":"verified"}));
    }
    out["ok"] = json!(true);
    out["can_keep"] = json!(trial.verified_hx);
    out["verification"] = json!("verified");
    out["live"] = params["target"].clone();
    Ok(out)
}

fn check_pairs(v: &Value) -> Result<(), String> {
    for (lo, hi) in [
        ("tdc", "edc"),
        ("stapm", "slow"),
        ("slow", "ppt"),
        ("slow", "fast"),
    ] {
        if let (Some(a), Some(b)) = (v[lo].as_u64(), v[hi].as_u64()) {
            if a > b {
                return Err(format!("{lo} cannot exceed {hi}"));
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn an_approval_is_published_only_after_the_trial_is_closed() {
        // Runs close() with one failing step; returns the result and the steps that ran.
        let run = |fail: &str, approve: bool| {
            let ran = std::cell::RefCell::new(Vec::new());
            let step = |name: &'static str| { ran.borrow_mut().push(name); if fail == name { Err(name.to_owned()) } else { Ok(()) } };
            let r = close(approve.then(|| json!({"op":"advanced_preset"})), || step("guard"), || step("journal"),
                |_| step("grant").map_err(|e| json!({"error": e})));
            (r, ran.into_inner())
        };
        assert_eq!(run("", true), (Ok(None), vec!["guard", "journal", "grant"]));
        assert_eq!(run("", false), (Ok(None), vec!["guard", "journal"]));
        // The boot guard or the journal could not be closed: no permission is written.
        assert_eq!(run("guard", true), (Err("guard".into()), vec!["guard"]));
        assert_eq!(run("journal", true), (Err("journal".into()), vec!["guard", "journal"]));
        // Kept, but the approval was not stored: a warning, not a failure.
        assert_eq!(run("grant", true), (Ok(Some("grant".into())), vec!["guard", "journal", "grant"]));
    }
    #[test]
    fn mode_must_be_known_and_settled() {
        for actual in [None, Some(""), Some("unrecognised")] {
            assert!(!calctx::advanced_mode("", actual));
        }
        for mode in [
            "low-power",
            "cool",
            "quiet",
            "balanced",
            "balanced-performance",
            "performance",
            "max-power",
        ] {
            assert!(calctx::advanced_mode("", Some(mode)));
            assert!(calctx::advanced_mode(mode, Some(mode)));
            assert!(!calctx::advanced_mode("custom", Some(mode)));
            assert!(!calctx::advanced_mode(mode, Some("custom")));
        }
        assert!(!calctx::advanced_mode("performance", Some("quiet")));
        assert!(calctx::advanced_mode("", Some("custom")));
        assert!(calctx::advanced_mode("custom", Some("custom")));
    }
    #[test]
    fn custom_keys_are_explicit_even_for_direct_requests() {
        for key in ["tdc", "edc", "shaper", "igpu", "fmax", "scalar"] {
            assert!(check_key("custom", key).is_ok());
            assert!(check_key("balanced", key).is_ok());
            assert!(check_key("", key).is_err());
            assert!(check_key("unknown", key).is_err());
        }
        for key in ["tctl", "ppt", "fast", "slow", "stapm"] {
            assert!(check_key("custom", key).is_err());
            assert!(check_key("quiet", key).is_ok());
        }
        assert!(check_key("custom", "new_knob").is_err());
    }
    #[test]
    fn only_typed_targets_and_consistent_pairs() {
        let cells = [[-1i8, 0, 1]; 5];
        assert_eq!(
            decode(&json!({"igpu":-1,"shaper":cells,"tdc":90}))
                .unwrap()
                .len(),
            3
        );
        for bad in [
            json!({}),
            json!({"unknown":0}),
            json!({"tdc":0.2}),
            json!({"ppt":75,"fast":75}),
            json!({"edc":-1}),
            json!({"shaper":[[1,2,3]]}),
            json!({"igpu":"-4"}),
        ] {
            assert!(decode(&bad).is_err());
        }
        for bad in [
            json!({"edc":100,"tdc":101}),
            json!({"slow":60,"stapm":61}),
            json!({"slow":61,"ppt":60}),
            json!({"slow":61,"fast":60}),
        ] {
            assert!(check_pairs(&bad).is_err());
        }
        assert!(check_pairs(&json!({"stapm":50,"slow":55,"ppt":55,"tdc":100,"edc":110})).is_ok());
    }
    #[test]
    fn persisted_plan_recovers_only_the_attempted_prefix_in_reverse() {
        let plan = Plan {
            mode: "balanced".into(),
            attempted: 3,
            changes: vec![
                Change {
                    old: Setting::Ppt(75),
                    target: Setting::Ppt(72),
                },
                Change {
                    old: Setting::Tdc(80),
                    target: Setting::Tdc(80),
                },
                Change {
                    old: Setting::Edc(100),
                    target: Setting::Edc(98),
                },
                Change {
                    old: Setting::Fmax(5100),
                    target: Setting::Fmax(5000),
                },
            ],
        };
        let trial: Trial = serde_json::from_value(json!({"id":"id","deadline_ms":123,"owner":7,
            "baseline":plan,"verified_hx":false}))
        .unwrap();
        let Backup::Group(saved) = trial.baseline else {
            panic!()
        };
        let mut calls = Vec::new();
        let out = saved.rollback_with(|c| {
            calls.push(c.old.name());
            if c.old.name() == "edc" {
                json!({"rollback_verification":"conflict","rollback_detail":"changed"})
            } else {
                json!({"rollback_verification":"verified"})
            }
        });
        assert_eq!(calls, ["edc", "ppt"]);
        assert_eq!(out["state"], "unknown");
        assert_eq!(
            saved.rollback_with(|_| json!({"rollback_verification":"verified"}))["state"],
            "original"
        );
        assert_eq!(
            saved.targets(),
            json!({"ppt":72,"tdc":80,"edc":98,"fmax":5000})
        );
    }
    #[test]
    fn approval_is_exact_and_mode_bound() {
        let target = json!({"igpu":-1,"ppt":70});
        let digest = unlock::payload_digest(&approval("balanced", &target, true));
        let shared = json!({"igpu":-1,"tdc":75});
        assert_ne!(
            unlock::payload_digest(&approval("balanced", &shared, true)),
            unlock::payload_digest(&approval("custom", &shared, false))
        );
        assert_eq!(
            digest,
            unlock::payload_digest(&approval("balanced", &target, false))
        );
        assert_ne!(
            digest,
            unlock::payload_digest(&approval("performance", &target, false))
        );
        assert_ne!(
            digest,
            unlock::payload_digest(&approval("balanced", &json!({"igpu":-1,"ppt":71}), false))
        );
        assert_ne!(
            digest,
            unlock::payload_digest(&approval("balanced", &json!({"ppt":70}), false))
        );
    }
}
