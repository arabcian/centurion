//! NVIDIA curve audit (NVCURVE_AUDIT_CLAUDE_HANDOFF_TR.md in docs/archive.tar.xz): the acceptance criteria of the rows marked
//! "Kod", on the simulated card.

use crate::hal::limits;
use crate::ops;
use crate::profiles::native::ProfileData;
use crate::sim::{self, Card, Fault, MemoryWrite, Quirks, Shows, CORE_POINTS, RTX5080, STATES};

fn tuned(cap: Option<Option<(u32, u32)>>) -> Card {
    let mut c = Card::new(RTX5080);
    c.ct[100] = 100_000;
    if let Some(record) = cap {
        c.records.insert("core_cap".into(), record);
        c.cap = record;
    }
    c
}

#[test]
fn nv03_a_standalone_cap_never_uncovers_a_tuned_curve() {
    // Stock curve: any cap, and no cap.
    sim::install(Card::new(RTX5080));
    for r in [Some((0, 3000)), Some((0, 210)), None] { ops::guard_standalone_cap(r).unwrap(); }
    // Tuned curve under a known cap: only the same or a lower one.
    sim::install(tuned(Some(Some((0, 3100)))));
    for r in [Some((0, 3100)), Some((0, 3000))] { ops::guard_standalone_cap(r).unwrap(); }
    for r in [Some((0, 3101)), Some((500, 3000)), None] { assert!(ops::guard_standalone_cap(r).is_err(), "{r:?}"); }
    // Tuned curve, cap never written or released: nothing.
    for record in [None, Some(None)] {
        sim::install(tuned(record));
        for r in [Some((0, 3000)), None] { assert!(ops::guard_standalone_cap(r).is_err(), "{record:?} {r:?}"); }
    }
    assert!(sim::card(|c| c.writes.is_empty()));
}

#[test]
fn nv10_two_nvml_cards_get_no_mixed_write() {
    let mut c = tuned(Some(Some((0, 3000))));
    c.nvml_gpus = 2;
    sim::install(c);
    assert!(crate::hal::gpu::require_single_profile_target(0).is_err());
    assert!(ops::guard_standalone_cap(Some((0, 2000))).is_err());
    assert!(ops::reset_core_curve_verified(0).is_err());
    assert!(ops::reset_gpu_curve_verified(0).is_err());
    assert!(!ops::reset_everything(0).ok());
    assert!(!ops::reset_scene_verified(0).ok());
    assert!(sim::card(|c| c.writes.is_empty()));
    // The standalone V/F reset the CLI uses (NvAPI only) stays available.
    ops::reset_vf_offsets_verified(0, None).unwrap();
    assert!(sim::card(|c| c.ct[100] == 0));
}

#[test]
fn nv11_only_unsupported_reaches_the_second_memory_api() {
    let mut refused = 0;
    for at in 1..60 {
        sim::install(Card::new(Quirks { legacy_all: false, ..RTX5080 }));
        sim::card(|c| c.fault = Some((at, Fault::Refused, false)));
        let r = limits::set_clock_offsets(None, Some(500), 0);
        let (hit, writes) = sim::card(|c| (c.hit, c.writes.clone()));
        if hit == Some("SetMemClkVfOffset") {
            refused += 1;
            assert!(r.is_err(), "call {at}");
            assert!(!writes.contains(&"SetClockOffsets"), "call {at}: {writes:?}");
        }
    }
    assert!(refused > 0, "the memory setter was never hit");
    // Unsupported (the deprecated call is gone) does fall back.
    sim::install(Card::new(Quirks { no_legacy: true, ..RTX5080 }));
    limits::set_clock_offsets(None, Some(500), 0).unwrap();
    assert_eq!(sim::card(|c| c.mem[0]), 1000);
}

#[test]
fn nv12_reset_curve_keeps_memory_and_reset_all_does_not() {
    for (shows, memory_write) in [(Shows::Nothing, MemoryWrite::TableOnly), (Shows::Effective, MemoryWrite::MovesOffset),
        (Shows::Effective, MemoryWrite::Ignored), (Shows::Effective, MemoryWrite::TableOnly), (Shows::Doubled, MemoryWrite::MovesOffset)] {
        for drops_core in [true, false] {
            let q = Quirks { shows, memory_write, drops_core, ..RTX5080 };
            let mut c = Card::new(q);
            c.set_memory(None, 3000);
            c.ct[..CORE_POINTS].fill(90_000);
            // A table-only offset on a memory point, where the driver shows none there itself.
            if shows == Shows::Nothing { c.ct[CORE_POINTS] = 50_000; }
            c.lock = Some((14001, 14001));
            c.power_w = 120;
            c.cap = Some((0, 3000));
            sim::install(c);
            let memory = sim::card(|c| c.ct[CORE_POINTS..].to_vec());
            ops::reset_core_curve_verified(0).unwrap();
            sim::card(|c| {
                assert!(c.core().iter().all(|&k| k == 0), "{q:?}");
                assert_eq!(c.ct[CORE_POINTS..].to_vec(), memory, "{q:?}");
                assert_eq!(STATES.map(|s| c.mem[s]), [3000; 6], "{q:?}");
                assert_eq!((c.cap, c.lock, c.power_w), (None, Some((14001, 14001)), 120), "{q:?}");
            });
            // A scene's "Reset" and Reset All take the VRAM offset back as well.
            assert!(ops::reset_scene_verified(0).ok(), "{q:?}");
            sim::card(|c| assert_eq!((c.mem[0], c.lock), (0, Some((14001, 14001))), "{q:?}"));
            assert!(ops::reset_everything(0).ok(), "{q:?}");
            sim::card(|c| assert_eq!((c.mem[0], c.lock, c.power_w), (0, None, sim::DEFAULT_POWER_W), "{q:?}"));
        }
    }
}

#[test]
fn nv23_profiles_out_of_range_or_inconsistent_are_refused_not_clamped() {
    let good = || { let mut p = ProfileData { name: "a".into(), ..Default::default() }; p.curve_deltas.insert("1".into(), 100_000.into()); p };
    good().validate_structure().unwrap();
    type Edit = fn(&mut ProfileData);
    let bad: [(&str, Edit); 9] = [
        ("duplicate numeric key", |p| { p.curve_deltas.insert("01".into(), 0.into()); }),
        ("flatten half", |p| p.flatten_from = Some(1)),
        ("lock min alone", |p| p.mem_locked_min_mhz = Some(100)),
        ("lock min above max", |p| { p.mem_locked_min_mhz = Some(200); p.mem_locked_max_mhz = Some(100); }),
        ("compensation without cap", |p| p.gpu_clock_comp_mhz = Some(100)),
        ("point out of range", |p| { p.curve_deltas.insert("255".into(), 0.into()); }),
        ("delta too high", |p| { p.curve_deltas.insert("2".into(), 1_000_001.into()); }),
        ("delta too low", |p| { p.curve_deltas.insert("2".into(), (-10_000_000).into()); }),
        ("name", |p| p.name = "../x".into()),
    ];
    for (what, edit) in bad {
        let mut p = good();
        edit(&mut p);
        assert!(p.validate_structure().is_err(), "{what}");
    }
    // Cap plus compensation above 4000 MHz is refused at apply time, before any write.
    let mut p = good();
    p.gpu_clock_cap_mhz = Some(3900);
    p.gpu_clock_comp_mhz = Some(200);
    sim::install(Card::new(RTX5080));
    let cfg = crate::config::Config { auto_snapshot: false, ..Default::default() };
    assert!(crate::profiles::apply::apply_profile_checked(0, &p, &cfg, None).is_err());
    assert!(sim::card(|c| c.writes.is_empty()));
}

#[test]
fn nv40_nv46_autoload_refuses_index_keys() {
    if unsafe { libc::geteuid() } != 0 { return; }
    for keys in [vec![("idx:0", "a")], vec![("GPU-ffffffff-0000-0000-0000-000000000000", "a")]] {
        sim::install(Card::new(RTX5080));
        let mut cfg = crate::config::Config::default();
        for (k, v) in keys { cfg.auto_load_profiles.insert(k.into(), v.into()); }
        assert_eq!(crate::profiles::apply::run_autoload(&cfg), 1);
        assert!(sim::card(|c| c.writes.is_empty()));
    }
}

#[test]
fn nv09_a_profile_of_another_card_or_layout_is_refused() {
    let cfg = crate::config::Config { auto_snapshot: false, ..Default::default() };
    let layout: Vec<(usize, u32)> = (0..CORE_POINTS).map(|i| (i, sim::volt_uv(i))).collect();
    let mine = "GPU-01234567-89ab-cdef-0123-456789abcdef";
    for (uuid, points, ok) in [(mine, layout.clone(), true), ("GPU-ffffffff-0000-0000-0000-000000000000", layout.clone(), false),
        (mine, layout[1..].to_vec(), false)] {
        let mut p = ProfileData { name: "a".into(), gpu_uuid: Some(uuid.into()), voltage_layout: Some(points), ..Default::default() };
        p.curve_deltas.insert("100".into(), 30_000.into());
        sim::install(Card::new(RTX5080));
        let r = crate::profiles::apply::apply_profile_checked(0, &p, &cfg, None);
        assert_eq!(r.is_ok(), ok, "{uuid}: {:?}", r.as_ref().err());
        assert_eq!(sim::card(|c| c.writes.is_empty()), !ok);
    }
}

#[test]
fn nv35_a_vram_lock_never_written_is_no_lock_but_a_failed_write_is_unknown() {
    sim::install(Card::new(RTX5080));
    assert_eq!((limits::recorded_lock("mem_lock", 0), limits::lock_state("mem_lock", 0)), (None, Some(None)));
    limits::set_mem_locked_clocks(14001, 14001, 0).unwrap();
    assert_eq!(limits::lock_state("mem_lock", 0), Some(Some((14001, 14001))));
    limits::reset_mem_locked_clocks(0).unwrap();
    assert_eq!(limits::lock_state("mem_lock", 0), Some(None));
    // A write that failed on the way may or may not have reached the card.
    let mut failed = 0;
    for at in 1..20 {
        sim::install(Card::new(RTX5080));
        sim::card(|c| c.fault = Some((at, Fault::Refused, false)));
        if limits::set_mem_locked_clocks(14001, 14001, 0).is_ok() { continue; }
        if sim::card(|c| c.unknown_records.contains("mem_lock")) {
            failed += 1;
            assert_eq!((limits::recorded_lock("mem_lock", 0), limits::lock_state("mem_lock", 0)), (None, None), "call {at}");
            sim::card(|c| c.fault = None);
            limits::reset_mem_locked_clocks(0).unwrap();
            assert_eq!(limits::lock_state("mem_lock", 0), Some(None), "call {at}");
        }
    }
    assert!(failed > 0, "the lock setter was never hit");
}
