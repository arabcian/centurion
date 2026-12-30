//! Apply, scene switch, reset and rollback on the simulated card (sim.rs): every driver call of every step
//! fails once, in every way it can, on every kind of driver.

use crate::config::Config;
use crate::ops;
use crate::profiles::{apply, native::ProfileData};
use crate::sim::{self, base_khz, Card, Fault, MemoryWrite, Quirks, Rule, Shows, CORE_POINTS, DEFAULT_POWER_W, RTX5080, STATES};

/// What the card holds, or should hold.
#[derive(Clone, Debug, PartialEq)]
struct Held { core: Vec<i32>, mem_mhz: i32, cap: Option<u32>, lock: Option<(u32, u32)>, power_w: u32 }

#[derive(Clone, Copy, Debug, PartialEq)]
enum Step {
    /// Typed in on the GPU page: raised core points, core cap 3000 + 100, VRAM +1500.
    Manual,
    /// A scene's flattened curve under its own cap, without a VRAM offset.
    Stable,
    /// VRAM offset, VRAM lock and power limit, no cap.
    Game,
    /// The whole core curve moved, VRAM lowered.
    Uniform,
    /// No offset at all.
    Empty,
    ResetCurve,
    ResetScene,
    ResetTrial,
    ResetAll,
}
use Step::*;
const APPLIES: [Step; 5] = [Manual, Stable, Game, Uniform, Empty];
const RESETS: [Step; 4] = [ResetCurve, ResetScene, ResetTrial, ResetAll];

fn profile(s: Step) -> ProfileData {
    let mut p = ProfileData { name: "sim".into(), ..Default::default() };
    let mut raise = |points: std::ops::Range<usize>, khz: i64| for i in points { p.curve_deltas.insert(i.to_string(), khz.into()); };
    match s {
        Manual => raise(60..CORE_POINTS, 200_000),
        Game => raise(70..CORE_POINTS, 90_000),
        Uniform => raise(0..CORE_POINTS, 60_000),
        _ => {}
    }
    match s {
        Manual => { p.mem_offset_mhz = Some(1500); p.gpu_clock_cap_mhz = Some(3000); p.gpu_clock_comp_mhz = Some(100); }
        Stable => { p.flatten_from = Some(100); p.flatten_mhz = Some(2400); p.gpu_clock_cap_mhz = Some(2400); p.gpu_clock_comp_mhz = Some(100); }
        Game => { p.mem_offset_mhz = Some(500); p.mem_locked_max_mhz = Some(14001); p.power_limit_w = Some(120); }
        Uniform => p.mem_offset_mhz = Some(-300),
        _ => {}
    }
    p
}

fn core_of(s: Step) -> Vec<i32> {
    let p = profile(s);
    (0..CORE_POINTS).map(|i| match p.flatten() {
        Some((from, mhz)) if i as i64 >= from => mhz as i32 * 1000 - base_khz(i) as i32,
        _ => p.curve_deltas.get(&i.to_string()).and_then(|v| v.as_i64()).unwrap_or(0) as i32,
    }).collect()
}

/// The state `s` must leave behind when it started from `from`.
fn after(from: &Held, s: Step) -> Held {
    let stock = vec![0; CORE_POINTS];
    match s {
        ResetCurve => Held { core: stock, cap: None, ..from.clone() },
        ResetScene => Held { core: stock, cap: None, mem_mhz: 0, ..from.clone() },
        ResetTrial | ResetAll => Held { core: stock, cap: None, mem_mhz: 0, lock: None, power_w: DEFAULT_POWER_W },
        _ => {
            let p = profile(s);
            Held {
                core: core_of(s), mem_mhz: p.mem_offset_mhz.unwrap_or(0) as i32,
                cap: p.gpu_clock_cap_mhz.map(|c| (c + p.gpu_clock_comp_mhz.unwrap_or(0)) as u32),
                lock: p.mem_locked_max_mhz.map(|m| (m as u32, m as u32)).or(from.lock),
                power_w: p.power_limit_w.map_or(from.power_w, |w| w as u32),
            }
        }
    }
}

fn held() -> Held {
    sim::card(|c| Held { core: c.core().to_vec(), mem_mhz: c.mem[0] / 2, cap: c.cap.map(|r| r.1), lock: c.lock, power_w: c.power_w })
}
/// No P-state holds a memory offset that is not P0's.
fn one_memory_offset() -> bool { sim::card(|c| STATES.iter().all(|&s| c.mem[s] == 0 || c.mem[s] == c.mem[0])) }

/// Err(true, …): something may have been written before it failed.
fn run(s: Step) -> Result<(), (bool, String)> {
    let report = |r: ops::ResetReport| if r.ok() { Ok(()) } else { Err((true, r.errs.join("; "))) };
    match s {
        ResetCurve => ops::reset_gpu_curve_verified(0).map(|_| ()).map_err(|e| (true, e)),
        ResetScene => report(ops::reset_scene_verified(0)),
        ResetTrial => report(ops::reset_trial_verified(0)),
        ResetAll => report(ops::reset_everything(0)),
        _ => {
            let cfg = Config { auto_snapshot: false, ..Config::default() };
            let out = apply::apply_profile_checked(0, &profile(s), &cfg, None).map_err(|e| (false, e))?;
            if out.errors.is_empty() { Ok(()) } else { Err((true, out.errors.join("; "))) }
        }
    }
}

fn card(quirks: Quirks) -> Card {
    let mut c = Card::new(quirks);
    c.rules = APPLIES.into_iter().filter_map(|s| {
        let p = profile(s);
        Some(Rule { name: "curve", core: core_of(s), max_mhz: (p.gpu_clock_cap_mhz? + p.gpu_clock_comp_mhz.unwrap_or(0)) as u32 })
    }).collect();
    c.mem_ceiling = 3000;
    c
}

fn drivers() -> Vec<Quirks> {
    let mut all = Vec::new();
    for (legacy_all, new_all, no_legacy) in [(true, false, false), (false, false, false), (false, true, false), (false, false, true), (false, true, true)] {
        for (shows, memory_write) in [(Shows::Nothing, MemoryWrite::TableOnly), (Shows::Effective, MemoryWrite::MovesOffset),
            (Shows::Effective, MemoryWrite::Ignored), (Shows::Effective, MemoryWrite::TableOnly), (Shows::Doubled, MemoryWrite::MovesOffset)] {
            for drops_core in [true, false] {
                all.push(Quirks { legacy_all, new_all, no_legacy, drops_core, shows, memory_write, v3: true });
            }
        }
    }
    all
}

/// Work through `items` on all processors; each thread has a card of its own.
fn on_all_cores<T: Send + Sync + Copy + 'static>(items: Vec<T>, f: impl Fn(T) + Send + Sync + 'static) {
    let n = std::thread::available_parallelism().map_or(2, |n| n.get());
    let (items, f) = (std::sync::Arc::new(items), std::sync::Arc::new(f));
    let threads: Vec<_> = (0..n).map(|k| { let (items, f) = (items.clone(), f.clone());
        std::thread::spawn(move || for i in (k..items.len()).step_by(n) { f(items[i]); }) }).collect();
    for t in threads { if let Err(e) = t.join() { std::panic::resume_unwind(e); } }
}

/// The report of 2026-12-26: 1500 MHz typed in, then a scene switch was refused because of that very offset.
#[test]
fn a_scene_replaces_what_was_typed_in() {
    sim::install(card(RTX5080));
    run(Manual).unwrap();
    // Once 1500 MHz: 3000 in NVML's own unit, in every P-state.
    assert_eq!(sim::card(|c| STATES.map(|s| c.mem[s])), [3000; 6]);
    assert_eq!(crate::hal::limits::get_clock_offsets(0).mem_offset_mhz, Some(1500));
    run(Stable).unwrap();
    assert_eq!(held().core, core_of(Stable));
    assert_eq!((held().mem_mhz, held().cap), (0, Some(2500)));
    // The same scene again (resume from suspend) sends no curve and no memory offset.
    sim::card(|c| c.writes.clear());
    run(Stable).unwrap();
    assert_eq!(sim::card(|c| c.writes.clone()), ["SetGpuLockedClocks"]);
    run(Manual).unwrap();
    run(ResetScene).unwrap();
    assert_eq!(held(), after(&held(), ResetTrial));
}

#[test]
fn every_switch_ends_in_what_was_asked_for() {
    on_all_cores(drivers(), |q| {
        let all = || APPLIES.into_iter().chain(RESETS);
        for a in APPLIES { for b in all() { for c in all() {
            sim::install(card(q));
            let mut want = held();
            for s in [a, b, c] {
                want = after(&want, s);
                let r = run(s);
                assert!(r.is_ok(), "{a:?} → {b:?} → {c:?} at {s:?}: {r:?} on {q:?}");
                assert_eq!(held(), want, "{a:?} → {b:?} → {c:?} at {s:?} on {q:?}");
                assert!(one_memory_offset(), "{a:?} → {b:?} → {c:?} at {s:?} on {q:?}");
            }
            sim::card(|c| assert!(c.violations.is_empty(), "{:?} on {q:?}", c.violations));
        } } }
    });
}

/// An offset another tool gave one P-state is neither taken over nor cleared without asking; Reset All clears it.
#[test]
fn an_offset_of_another_tool_is_reported() {
    for (p0, p2) in [(0, 1000), (1000, 3000), (1000, -400)] {
        sim::install(card(RTX5080));
        sim::card(|c| { c.set_memory(Some(0), p0); c.set_memory(Some(2), p2); });
        let (wrote, e) = run(Stable).unwrap_err();
        assert!(!wrote && e.contains(&format!("P2: {:+} MHz", p2 / 2)) && e.contains("Reset All"), "{e}");
        assert!(sim::card(|c| c.writes.is_empty()));
        run(ResetAll).unwrap();
        run(Stable).unwrap();
    }
}

/// A snapshot taken under a VRAM offset has that offset in its memory points. Restored later, it must bring
/// back the core curve and leave the memory alone, on every driver.
#[test]
fn a_snapshot_restores_no_memory_offset() {
    let dir = std::env::temp_dir().join(format!("nvc-sim-snap-{}", std::process::id()));
    let d = dir.to_str().unwrap();
    for q in drivers() {
        sim::install(card(q));
        run(Manual).unwrap();
        let (g, name) = crate::hal::gpu::get_gpu(0).unwrap();
        let file = crate::hal::snapshot::save(g, &name, d, None, None).unwrap();
        for then in [Stable, Uniform, ResetAll] {
            run(then).unwrap();
            let want = Held { core: core_of(Manual), ..held() };
            sim::card(|c| c.rules.clear());  // a snapshot has no cap of its own
            crate::hal::snapshot::restore(g, d, file.to_str()).unwrap();
            assert_eq!(held(), want, "over {then:?} on {q:?}");
            assert!(sim::card(|c| c.violations.is_empty()), "{:?}", sim::card(|c| c.violations.clone()));
            run(Stable).unwrap();
        }
    }
    std::fs::remove_dir_all(&dir).unwrap();
}

/// One driver call fails in the middle of `second`, which replaces `first`.
fn fault_case(q: Quirks, first: Step, second: Step, at: usize, fault: Fault, lasting: bool) -> bool {
    let tag = || format!("{first:?} → {second:?}, {fault:?} at call {at} ({:?}), lasting {lasting}, {q:?}", sim::card(|c| c.hit));
    sim::install(card(q));
    run(first).unwrap();
    let before = held();
    sim::card(|c| { c.calls = 0; c.writes.clear(); c.fault = Some((at, fault, lasting)); });
    let result = run(second);
    let hit = sim::card(|c| { c.fault = None; c.hit });
    let Some(hit) = hit else { return false };
    let (now, mut want) = (held(), after(&before, second));
    // Without a readable memory offset, Reset Curve takes that along to stock.
    if second == ResetCurve && now.mem_mhz == 0 { want.mem_mhz = 0; }
    // NVML reports neither lock, so a setter that lies about them cannot be noticed.
    let blind = fault == Fault::Ignored && (lasting || hit.ends_with("LockedClocks"));
    if !blind { assert!(sim::card(|c| c.violations.is_empty()), "{:?}: {}: {result:?}", sim::card(|c| c.violations.clone()), tag()); }
    match &result {
        Ok(()) if blind => {}
        Ok(()) => { assert_eq!(now, want, "reported as applied: {}", tag()); assert!(one_memory_offset(), "{}", tag()); }
        Err((false, _)) => assert_eq!(now, before, "refused, but changed: {}", tag()),
        Err((true, e)) => {
            // The old curve, the new one or stock, never a mixture; the monitor checked the caps.
            let stock = vec![0; CORE_POINTS];
            assert!([&before.core, &want.core, &stock].contains(&&now.core), "mixed curve: {}: {e}", tag());
            assert!([before.mem_mhz, want.mem_mhz, 0].contains(&now.mem_mhz), "memory {}: {}: {e}", now.mem_mhz, tag());
            if e.contains("previous offsets restored and verified") && !blind {
                assert_eq!(now, before, "rollback claimed: {}: {e}", tag());
            }
        }
    }
    // Whatever was left behind, the next scene must get through and end up right. Only a reset that stopped
    // between two P-states, and said so, has to be repeated first.
    if !one_memory_offset() {
        assert!(result.is_err() && matches!(second, ResetScene | ResetTrial | ResetAll), "P-states apart: {}: {result:?}", tag());
        run(ResetAll).unwrap();
    }
    let from = held();
    let next = run(Stable);
    assert!(next.is_ok(), "stuck after {}: {result:?}, then {next:?}", tag());
    assert_eq!(held(), after(&from, Stable), "after {}", tag());
    assert!(one_memory_offset(), "after {}", tag());
    true
}

fn sweep(drivers: Vec<Quirks>, faults: &'static [(Fault, bool)]) {
    let mut cases = Vec::new();
    for q in drivers { for a in APPLIES { for b in APPLIES.into_iter().chain(RESETS) { cases.push((q, a, b)); } } }
    on_all_cores(cases, move |(q, a, b)| {
        sim::install(card(q));
        run(a).unwrap();
        sim::card(|c| c.calls = 0);
        run(b).unwrap();
        for at in 1..=sim::card(|c| c.calls) { for &(fault, lasting) in faults { fault_case(q, a, b, at, fault, lasting); } }
    });
}

#[test]
fn any_driver_call_may_fail() {
    // The user's card, a driver that keeps everything apart, and one with a single offset API.
    let plain = Quirks { legacy_all: false, drops_core: false, shows: Shows::Nothing, memory_write: MemoryWrite::TableOnly, ..RTX5080 };
    let new_only = Quirks { new_all: true, no_legacy: true, shows: Shows::Doubled, ..RTX5080 };
    sweep(vec![RTX5080, plain, new_only], &[(Fault::Refused, false), (Fault::Refused, true), (Fault::Late, false), (Fault::Ignored, false)]);
}

/// 413 000 broken switches; run it after changing apply, rollback or reset:
/// cargo test --release -p nvcurve --lib any_driver -- --ignored
#[test]
#[ignore = "about a minute in release"]
fn any_driver_call_may_fail_on_any_driver() {
    sweep(drivers(), &[(Fault::Refused, false), (Fault::Refused, true), (Fault::Late, false), (Fault::Late, true), (Fault::Ignored, false), (Fault::Ignored, true)]);
}

// ── managed trial ───────────────────────────────────────────────────────────

const TRIAL_ID: &str = "00000000-0000-4000-8000-000000000001";
/// Applies `first`, then arms a trial of `second` without starting its time.
fn armed(first: Step, second: Step) -> Held {
    sim::install(card(RTX5080));
    run(ResetAll).unwrap();
    // A lock is only known once nvcurve wrote it.
    crate::hal::limits::reset_mem_locked_clocks(0).unwrap();
    run(first).unwrap();
    let before = held();
    let ask = serde_json::json!({"trial": true, "request_id": TRIAL_ID});
    crate::trial::arm(ask.as_object().unwrap(), &profile(second)).unwrap();
    before
}
fn trial_state() -> String { sim::card(|c| c.trial.as_ref().unwrap()["state"].as_str().unwrap().to_owned()) }
fn run_out() { sim::card(|c| c.trial.as_mut().unwrap()["deadline_ms"] = 0.into()); }

#[test]
fn an_expired_trial_goes_back_without_its_worker() {
    for (a, b) in [(Empty, Manual), (Manual, Stable), (Stable, Manual), (Manual, Game)] {
        let before = armed(a, b);
        run(b).unwrap();
        crate::trial::finish(Some(TRIAL_ID)).unwrap();
        let on = held();
        assert!(crate::trial::before_write().is_err());
        assert_eq!((held(), trial_state().as_str()), (on, "active"), "a running trial is left alone");
        run_out();
        crate::trial::before_write().unwrap();
        assert_eq!((held(), trial_state().as_str()), (before, "restored"), "{a:?} → {b:?}");
        assert!(sim::card(|c| c.violations.is_empty()), "{:?}", sim::card(|c| c.violations.clone()));
    }
}

#[test]
fn a_trial_whose_apply_died_ends_at_stock() {
    for (a, b) in [(Empty, Manual), (Manual, Stable), (Stable, Manual), (Manual, Game)] {
        let before = armed(a, b);
        run(b).unwrap();  // killed here: no verified target was recorded
        crate::trial::before_write().unwrap();
        let stock = Held { core: vec![0; CORE_POINTS], mem_mhz: 0, cap: None, lock: None, power_w: before.power_w };
        assert_eq!((held(), trial_state().as_str()), (stock, "stock"), "{a:?} → {b:?}");
        assert!(sim::card(|c| c.violations.is_empty()), "{:?}", sim::card(|c| c.violations.clone()));
    }
    // Killed before its first write: nothing to take back.
    let before = armed(Manual, Stable);
    crate::trial::before_write().unwrap();
    assert_eq!((held(), trial_state().as_str()), (before, "restored"));
}

#[test]
fn a_trial_that_cannot_be_recorded_does_not_stay() {
    armed(Empty, Manual);
    run(Manual).unwrap();
    // The first driver call of the read-back after the apply fails.
    sim::card(|c| { c.calls = 0; c.fault = Some((1, Fault::Refused, false)); });
    let result = crate::trial::finish(Some(TRIAL_ID));
    assert!(sim::card(|c| c.hit.is_some()) && result.is_err(), "{result:?}");
    assert_eq!((held().core, held().mem_mhz, held().cap, trial_state().as_str()), (vec![0; CORE_POINTS], 0, None, "stock"));
}

#[test]
fn a_failed_reset_leaves_the_trial_to_its_timer() {
    let before = armed(Stable, Manual);
    run(Manual).unwrap();
    crate::trial::finish(Some(TRIAL_ID)).unwrap();
    sim::card(|c| { c.calls = 0; c.fault = Some((1, Fault::Refused, true)); });
    assert!(run(ResetAll).is_err());
    sim::card(|c| c.fault = None);
    run_out();
    crate::trial::before_write().unwrap();
    assert_eq!((held(), trial_state().as_str()), (before, "restored"));
    // One that succeeded ends it.
    armed(Stable, Manual);
    run(Manual).unwrap();
    crate::trial::finish(Some(TRIAL_ID)).unwrap();
    run(ResetAll).unwrap();
    crate::trial::reset_all_ended(true).unwrap();
    crate::trial::before_write().unwrap();
    assert_eq!(trial_state(), "superseded");
}

/// The stock a trial of `b` over `before` ends at: only the limits its profile named are the trial's to undo.
fn trial_stock(before: &Held, b: Step) -> Held {
    let lock = if profile(b).mem_locked_max_mhz.is_some() { None } else { before.lock };
    Held { core: vec![0; CORE_POINTS], mem_mhz: 0, cap: None, lock, power_w: before.power_w }
}
const TRIALS: [(Step, Step); 5] = [(Empty, Manual), (Manual, Stable), (Stable, Manual), (Manual, Game), (Game, Uniform)];

/// D02-01, D02-02: one driver call fails while a trial ends, by its timer or after its apply died. Nothing of the
/// trial may stay.
#[test]
fn one_failed_call_does_not_keep_a_trial() {
    for (a, b) in TRIALS { for finished in [true, false] { for fault in [Fault::Refused, Fault::Late, Fault::Ignored] { for at in 1.. {
        let before = armed(a, b);
        run(b).unwrap();
        if finished { crate::trial::finish(Some(TRIAL_ID)).unwrap(); run_out(); }
        sim::card(|c| { c.calls = 0; c.fault = Some((at, fault, false)); });
        let result = crate::trial::before_write();
        if sim::card(|c| c.calls) < at { break; }
        let Some(hit) = sim::card(|c| c.hit) else { continue };
        // NVML reports neither lock, so a setter that lies about them cannot be noticed.
        if fault == Fault::Ignored && hit.ends_with("LockedClocks") { continue; }
        let tag = format!("{a:?} → {b:?}, finished {finished}, {fault:?} at call {at} ({hit}): {result:?}");
        assert!(result.is_ok(), "{tag}");
        let want = if trial_state() == "restored" { before } else { trial_stock(&before, b) };
        assert_eq!(held(), want, "{} {tag}", trial_state());
        assert!(["restored", "stock"].contains(&trial_state().as_str()), "{} {tag}", trial_state());
        assert!(sim::card(|c| c.violations.is_empty()), "{:?} {tag}", sim::card(|c| c.violations.clone()));
    } } } }
}

/// The driver refuses everything from one call of the apply on, its own rollback included: the trial is not over until
/// the card is back at the baseline or at stock.
#[test]
fn a_failed_apply_does_not_strand_its_trial() {
    for (a, b) in TRIALS { for fault in [Fault::Refused, Fault::Late] { for on in [false, true] { for at in 1.. {
        let before = armed(a, b);
        sim::card(|c| { c.calls = 0; c.fault = Some((at, fault, on)); });
        let result = run(b);
        if sim::card(|c| c.hit.is_none()) { break; }
        let Err((_, e)) = result else { continue };
        crate::trial::failed(Some(TRIAL_ID), &e);
        sim::card(|c| c.fault = None);
        crate::trial::before_write().unwrap();
        let want = if trial_state() == "restored" { before } else { trial_stock(&before, b) };
        assert_eq!(held(), want, "{a:?} → {b:?}, {fault:?} at call {at}, on {on}, {}: {e}", trial_state());
    } } } }
}

/// While the driver refuses everything the trial stays open and no other write gets through; once it answers, it ends.
#[test]
fn a_trial_that_cannot_end_yet_is_not_given_up() {
    for (a, b) in TRIALS { for at in 1.. {
        let before = armed(a, b);
        run(b).unwrap();
        crate::trial::finish(Some(TRIAL_ID)).unwrap();
        run_out();
        sim::card(|c| { c.calls = 0; c.fault = Some((at, Fault::Refused, true)); });
        let result = crate::trial::before_write();
        if sim::card(|c| c.hit.is_none()) { break; }
        if result.is_err() { assert_eq!(trial_state(), "restoring", "{a:?} → {b:?} from call {at}: {result:?}"); }
        sim::card(|c| c.fault = None);
        crate::trial::before_write().unwrap();
        let want = if trial_state() == "restored" { before } else { trial_stock(&before, b) };
        assert_eq!(held(), want, "{a:?} → {b:?} from call {at}: {result:?}");
    } }
}

/// D02-03: the reset after a driver fault (origin-less reset_gpu_curve) takes back all a running trial set.
#[test]
fn a_fault_during_a_trial_leaves_nothing_of_it() {
    for (a, b) in TRIALS {
        let before = armed(a, b);
        run(b).unwrap();
        crate::trial::finish(Some(TRIAL_ID)).unwrap();
        crate::trial::stop().unwrap();
        assert!(ops::reset_scene_verified(0).ok());
        assert_eq!((held(), trial_state().as_str()), (trial_stock(&before, b), "stock"), "{a:?} → {b:?}");
        crate::trial::before_write().unwrap();
    }
}

/// A Reset All that stopped half way is no foreign change: the trial still ends at stock.
#[test]
fn a_half_done_reset_all_does_not_strand_the_trial() {
    let before = armed(Empty, Manual);
    run(Manual).unwrap();
    crate::trial::finish(Some(TRIAL_ID)).unwrap();
    sim::card(|c| { c.fault = None; c.quirks.drops_core = false; });
    ops::reset_core_curve_verified(0).unwrap();  // as far as it got
    crate::trial::reset_all_ended(false).unwrap();
    crate::trial::before_write().unwrap();
    assert_eq!((held(), trial_state().as_str()), (trial_stock(&before, Manual), "stock"));
}

/// Acceptance step 2.5: right after a resume the card did not read back as the trial had left it.
#[test]
fn a_trial_goes_back_after_a_sleep() {
    // The second pair has no cap: while the driver wakes up, the card looks as if the baseline were already back.
    for (a, b) in [(Empty, Manual), (Empty, Uniform), (Manual, Stable)] {
        for waking in [0, 1, 2, 3, 9] {
            let before = armed(a, b);
            run(b).unwrap();
            crate::trial::finish(Some(TRIAL_ID)).unwrap();
            run_out();
            sim::card(|c| { c.slept_ms += 60_000; c.waking = waking; });
            crate::trial::before_write().unwrap();
            assert_eq!((held(), trial_state().as_str()), (before, "restored"), "{a:?} → {b:?}, {waking}");
            assert!(sim::card(|c| c.violations.is_empty()), "{:?}", sim::card(|c| c.violations.clone()));
        }
    }
}

/// What somebody else wrote stays, with and without a sleep, and the journal says what it was.
#[test]
fn a_foreign_change_is_never_rolled_back() {
    for slept in [0, 60_000] {
        armed(Empty, Manual);
        run(Manual).unwrap();
        crate::trial::finish(Some(TRIAL_ID)).unwrap();
        run_out();
        sim::card(|c| { c.slept_ms += slept; c.ct[70] = 45_000; c.writes.clear(); });
        let foreign = held();
        let e = crate::trial::before_write().unwrap_err();
        assert!(e.contains("no rollback write (ct[70]: 45000 instead of 200000)"), "{e}");
        assert_eq!((held(), trial_state().as_str()), (foreign, "unknown"));
        assert!(sim::card(|c| c.writes.is_empty()));
    }
}

/// A curve whose cap is not known (another tool, a refused cap write) goes to stock before a new cap may rise.
#[test]
fn an_unknown_cap_does_not_block_the_next_profile() {
    sim::install(card(RTX5080));
    run(Stable).unwrap();
    sim::card(|c| { c.records.remove("core_cap"); });
    let from = held();
    run(Manual).unwrap();
    assert_eq!(held(), after(&from, Manual));
    assert!(sim::card(|c| c.violations.is_empty()), "{:?}", sim::card(|c| c.violations.clone()));
}

#[test]
fn a_power_limit_moved_elsewhere_stays_and_the_rest_goes_back() {
    let before = armed(Stable, Game);
    run(Game).unwrap();
    crate::trial::finish(Some(TRIAL_ID)).unwrap();
    let moved = held().power_w + 10;
    sim::card(|c| c.power_w = moved);
    run_out();
    crate::trial::before_write().unwrap();
    assert_eq!((held(), trial_state().as_str()), (Held { power_w: moved, ..before }, "restored"));
}

#[test]
fn the_first_trial_after_a_boot_needs_no_reset_all() {
    sim::install(card(RTX5080));
    let ask = serde_json::json!({"trial": true, "request_id": TRIAL_ID});
    crate::trial::arm(ask.as_object().unwrap(), &profile(Manual)).unwrap();
}


#[test]
fn a_card_without_clock_locks_can_still_be_tried() {
    let mut c = card(RTX5080);
    c.no_cap = true;
    sim::install(c);
    run(ResetAll).unwrap();
    let before = held();
    let ask = serde_json::json!({"trial": true, "request_id": TRIAL_ID});
    crate::trial::arm(ask.as_object().unwrap(), &profile(Uniform)).unwrap();
    run(Uniform).unwrap();
    crate::trial::finish(Some(TRIAL_ID)).unwrap();
    run_out();
    crate::trial::before_write().unwrap();
    assert_eq!((held(), trial_state().as_str()), (before, "restored"));
}
