use super::*;

#[test]
fn original_of_the_idle_limit_is_a_limit_and_not_a_flag() {
    let t = find("cpu.cstate_max").unwrap();
    let file = |cpu: usize, state: usize| PathBuf::from(format!("{CPU_DIR}/cpu{cpu}/cpuidle/state{state}/disable"));
    let (a, b, c1) = (file(0, 3), file(1, 3), file(0, 2));
    let all: &[(&Path, &str)] = &[(&a, "0"), (&b, "0")];
    // POLL, C1, C2, C3 with C3 switched off by us: everything was on before.
    assert_eq!(original_with(t, all, vec![false, false, false, true]).as_deref(), Some("all"));
    // C3 was off already, we took C2 as well.
    assert_eq!(original_with(t, &[(&c1, "0")], vec![false, false, true, true]).as_deref(), Some("2"));
    // We switched C3 on.
    assert_eq!(original_with(t, &[(&a, "1")], vec![false; 4]).as_deref(), Some("2"));
    assert_eq!(original_with(t, all, vec![]), None);
}

#[test]
fn idle_limit_of_the_disable_flags() {
    for (flags, want) in [(&[false, false, false][..], "all"), (&[false, false, true], "1"), (&[false, true, true], "0"),
                          (&[true, true, true], "0"), (&[false, true, false], "mixed")] {
        assert_eq!(cstate_value(flags), want, "{flags:?}");
    }
}
#[test]
fn a_summary_of_several_devices_is_no_value() {
    for word in ["mixed", " mixed ", "custom", "stock (per driver)", "offline 8-15", "4000000 kHz"] { assert!(is_summary(&json!(word)), "{word}"); }
    for word in [json!("ccd0"), json!("all"), json!("offline"), json!(" kHz"), json!("fast kHz"), json!(0), json!(true), json!("")] { assert!(!is_summary(&word), "{word}"); }
    let m = |v: Value| v.as_object().unwrap().clone();
    // Every global row whose files can disagree, with its narrower rows: the global one must not cover them.
    for &(global, _, keys) in SHADOWS.iter().filter(|s| s.1.is_none()) {
        let mut values = m(json!({global: "mixed"}));
        // One of them can be a global row itself (irq.nvme): left to its own narrower rows here.
        for k in keys { values.insert((*k).into(), json!(if SHADOWS.iter().any(|s| s.0 == *k) { "mixed" } else { "1" })); }
        assert!(shadowed(&values).is_empty(), "{global}");
        values.insert(global.into(), json!("1"));
        assert_eq!(shadowed(&values).len(), keys.len(), "{global}");
    }
    for (global, keys) in REFINES {
        assert!(find(global).is_some() && keys.iter().all(|k| find(k).is_some()), "{global}");
        assert!(narrower(global).eq(keys.iter().copied().chain(SHADOWS.iter().filter(|s| s.0 == *global).flat_map(|s| s.2.iter().copied()))));
    }
    // The three rows a preset of the four-view page could hold, and nothing of them is refused or stored.
    let auto = m(json!({"cpu.boost": "mixed", "irq.affinity": "mixed", "pci.aspm_links": "stock (per driver)", "vm.swappiness": 60, "cpu.boost_ccd1": "0"}));
    let (clean, dropped) = clean_values(&auto).unwrap();
    assert!(["cpu.boost", "irq.affinity", "pci.aspm_links"].iter().all(|k| !clean.contains_key(*k)));
    assert_eq!(clean["vm.swappiness"], "60");
    let said: Vec<&str> = dropped.iter().filter(|d| d["summary"] == true).filter_map(|d| d["key"].as_str()).collect();
    assert_eq!(said, ["irq.affinity", "pci.aspm_links"], "the boost of a CCD stands in the preset, so nothing is lost there");
    assert!(same_preset_values(&auto, &m(json!({"vm.swappiness": "60", "cpu.boost_ccd1": 0}))));
    // Approved in spite of a refused value: the value is left out and named, the rest is stored.
    let bad = m(json!({"vm.swappiness": 60, "thp.enabled": "sometimes", "vm.page_cluster": "many"}));
    assert_eq!(clean_values(&bad).unwrap_err().len(), 2);
    let (clean, dropped) = clean_values_forced(&bad).unwrap();
    assert_eq!((clean.len(), dropped.len(), &clean["vm.swappiness"]), (1, 2, &json!("60")));
    assert!(clean_values_forced(&m(json!({"thp.enabled": "sometimes"}))).is_err(), "nothing is left to approve");
    // An unknown key is still refused, whatever it says.
    assert!(clean_values(&m(json!({"no.such.key": "mixed"}))).is_err());
}
#[test]
fn same_preset_values_matches_integer_json_and_string() {
    let m = |v: Value| v.as_object().unwrap().clone();
    let saved = m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": true, "thp.enabled": "madvise"}));
    // Integer JSON and the approved string are the same value, for Int and Bool.
    assert!(same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": "262144", "kernel.sched_schedstats": "1", "thp.enabled": "madvise"}))));
    assert!(same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": " 262144 ", "kernel.sched_schedstats": 1, "thp.enabled": " madvise"}))));
    // A different value, a missing key, an extra key: no match.
    assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": "262145", "kernel.sched_schedstats": "1", "thp.enabled": "madvise"}))));
    assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "thp.enabled": "madvise"}))));
    assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": true, "thp.enabled": "madvise", "mm.ksm_run": "0"}))));
    assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": false, "thp.enabled": "madvise"}))));
    assert!(!same_preset_values(&saved, &m(json!({"vm.min_free_kbytes": 262144, "kernel.sched_schedstats": true, "thp.enabled": "always"}))));
    // Invalid types, out-of-range and unknown keys never match, not even themselves.
    for bad in [json!({"vm.min_free_kbytes": [262144]}), json!({"vm.min_free_kbytes": 262144.5}), json!({"vm.min_free_kbytes": "x"}),
                json!({"vm.min_free_kbytes": 1}), json!({"vm.min_free_kbytes": true}), json!({"thp.enabled": 1}), json!({"no.such.key": "1"})] {
        assert!(!same_preset_values(&m(bad.clone()), &m(bad.clone())), "{bad}");
    }
    assert!(same_preset_values(&Map::new(), &Map::new()));
}
#[test]
fn storage_stamp_detects_replaced_attribute() {
    let root = std::env::temp_dir().join(format!("centurion-stamp-{}", std::process::id()));
    let dir = root.join("nvme0n1/queue");
    std::fs::create_dir_all(&dir).unwrap();
    std::fs::write(root.join("nvme0n1/wwid"), "eui.0011223344556677").unwrap();
    let file = dir.join("nr_requests");
    std::fs::write(&file, "64").unwrap();
    let old = storage_stamp_at(&root, &file, true).unwrap();
    std::fs::rename(&file, dir.join("old")).unwrap();
    std::fs::write(&file, "64").unwrap();
    assert_ne!(storage_stamp_at(&root, &file, true), Some(old));
    std::fs::write(root.join("nvme0n1/wwid"), "unknown").unwrap();
    assert!(storage_stamp_at(&root, &file, true).is_none());
    std::fs::remove_dir_all(root).unwrap();
}
#[test]
fn persistent_draft_identity_is_not_a_slot_number() {
    assert!(valid_draft_wwid("eui.0011223344556677"));
    for s in ["", "eui.000000", "uuid.0000-0000", "eui.12\n34", "unknown"] { assert!(!valid_draft_wwid(s)); }
    assert!(draft_identity(find("thp.enabled").unwrap(), &[]).is_some());
    for t in TUNABLES.iter().filter(|t| matches!(t.target, Target::NvmeQueue(..) | Target::F2fs(..) | Target::ZramMemLimit(..) | Target::DiskApm(..))) {
        assert!(draft_identity(t, &[]).is_none());
    }
}
fn two_ccd() -> Vec<Ccx> {
    vec![
        Ccx { index: 0, cpus: (0..8).chain(16..24).collect(), l3_kib: 98304, max_khz: 5_200_000 },
        Ccx { index: 1, cpus: (8..16).chain(24..32).collect(), l3_kib: 32768, max_khz: 5_400_000 },
    ]
}
#[test]
fn f2fs_slots_ignore_global_directories_and_keep_missing_attributes_in_place() {
    let root = std::env::temp_dir().join(format!("centurion-f2fs-{}", std::process::id()));
    for name in ["features", "tuning", "nvme1n1p4", "nvme1n1p3"] {
        std::fs::create_dir_all(root.join(name)).unwrap();
    }
    for name in ["nvme1n1p4", "nvme1n1p3"] {
        std::fs::write(root.join(name).join("free_segments"), "100").unwrap();
    }
    std::fs::write(root.join("nvme1n1p4/readdir_ra"), "1").unwrap();
    let dirs = f2fs_instances(&root);
    assert_eq!(dirs, [root.join("nvme1n1p3"), root.join("nvme1n1p4")]);
    let max_path = dirs[0].join("gc_max_sleep_time");
    std::fs::write(dirs[0].join("dirty_segments"), "unavailable").unwrap();
    assert_eq!(f2fs_gc_context(&max_path), json!({"free_segments": 100}));
    std::fs::write(dirs[0].join("pending_discard"), "0").unwrap();
    assert_eq!(f2fs_gc_context(&max_path)["pending_discard"], 0);
    assert!(!dirs[0].join("readdir_ra").exists());
    assert!(dirs[1].join("readdir_ra").is_file());
    assert!(find("f2fs.fs2.gc_idle").is_none());
    assert!(RETIRED_KEYS.contains(&"f2fs.fs2.gc_idle"));
    assert!(matches!(find("f2fs.fs2.live.gc_min_sleep_time").unwrap().target, Target::F2fs("gc_min_sleep_time", 1)));
    std::fs::remove_dir_all(root).unwrap();
}
#[test]
fn nvme_request_size_checks_the_live_queue_before_planning() {
    let dir = std::env::temp_dir().join(format!("centurion-request-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let t = find("blk.nvme1.max_sectors_kb").unwrap();
    let file = dir.join("max_sectors_kb");
    let plan = |v| plan_with(t, v, vec![file.clone()]);
    assert!(plan("128").is_err());
    std::fs::write(dir.join("max_hw_sectors_kb"), "1024").unwrap();
    std::fs::write(dir.join("logical_block_size"), "4096").unwrap();
    assert_eq!(plan("1024").unwrap(), [(file.clone(), "1024".to_owned())]);
    for bad in ["0", "5", "1028"] { assert!(plan(bad).is_err()); }
    std::fs::write(dir.join("max_hw_sectors_kb"), "128").unwrap();
    assert!(plan("1024").is_err());
    std::fs::write(dir.join("logical_block_size"), "512").unwrap();
    assert!(plan("125").is_ok());
    std::fs::write(dir.join("logical_block_size"), "0").unwrap();
    assert!(plan("128").is_err());
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn manual_rows_have_validated_limits_and_owners() {
    for (key, page, min, max) in [
        ("fs.inotify.max_queued_events", "kernel", 1024, 262144),
        ("fs.aio_max_nr", "kernel", 65536, 1048576),
        ("vm.numa_stat", "kernel", 0, 1),
        ("vm.min_slab_ratio", "kernel", 0, 100),
        ("vm.min_unmapped_ratio", "kernel", 0, 100),
        ("net.tx_queue_len", "network", 16, 16384),
        ("net.dev_weight_rx_bias", "network", 1, 8),
        ("net.dev_weight_tx_bias", "network", 1, 8),
        ("net.tcp_tso_rtt_log", "network", 0, 31),
        ("net.tcp_rcvbuf_low_rtt", "network", 0, 100000),
        ("net.tcp_pingpong_thresh", "network", 1, 255),
        ("net.tcp_backlog_ack_defer", "network", 0, 1),
        ("f2fs.fs1.gc_max_sleep_time", "storage", 1, 600000),
        ("f2fs.fs2.gc_max_sleep_time", "storage", 1, 600000),
        ("net.tcp_moderate_rcvbuf", "network", 0, 1),
        ("net.tcp_min_tso_segs", "network", 1, 64),
        ("net.tcp_tso_win_divisor", "network", 1, 64),
        ("net.tcp_rmem_max", "network", 131_072, 1_073_741_824),
        ("net.tcp_wmem_max", "network", 65_536, 1_073_741_824),
        ("vm.lowmem_reserve_ratio_dma32", "kernel", 16, 1024),
        ("nvme.temp_warn_c", "", 40, 95),
        ("fs.f2fs_cp_interval_s", "", 10, 600),
        ("fs.f2fs_wb_interval_ms", "", 100, 30_000),
    ] {
        let t = find(key).unwrap();
        assert_eq!(home(key), page);
        for n in [min - 1, min, max, max + 1] {
            assert_eq!(validate(t, &json!(n)).is_ok(), (min..=max).contains(&n), "{key} {n}");
        }
    }
    for slot in 0..2 {
        for attr in ["nomerges", "wbt_lat_usec", "max_sectors_kb", "iostats"] {
            let key = format!("blk.nvme{}.{attr}", slot + 1);
            assert_eq!(home(&key), "");
            assert!(matches!(find(&key).unwrap().target, Target::NvmeQueue(a, i) if a == attr && i == slot));
            let global = format!("blk.{attr}");
            let mut values = Map::new();
            values.insert(key.clone(), json!(1));
            assert!(shadowed(&values).is_empty());
            values.insert(global.clone(), json!(0));
            assert_eq!(shadowed(&values), [(key.as_str(), global.as_str())]);
        }
        for attr in ["gc_idle_interval", "discard_idle_interval", "readdir_ra", "gc_max_sleep_time"] {
            let key = format!("f2fs.fs{}.{attr}", slot + 1);
            assert_eq!(home(&key), "storage");
            assert!(matches!(find(&key).unwrap().target, Target::F2fs(a, i) if a == attr && i == slot));
        }
    }
}
#[test]
fn shadows_cover_every_per_device_row() {
    for &(g, _, keys) in SHADOWS {
        assert!(find(g).is_some(), "{g}");
        for k in keys {
            assert!(find(k).is_some(), "{k}");
            // The GUI greys in a single pass: what a shadowed row covers stands in the list above it too.
            for below in SHADOWS.iter().filter(|s| s.0 == *k).flat_map(|s| s.2) {
                assert!(keys.contains(below), "{below} is covered by {k} and missing from {g}");
            }
        }
    }
    // Every row tune-helper's overlap guard would refuse next to its global row has an entry.
    let per_device = ["blk.nvme", "pm.nvme1", "pm.nvme2", "cpu.wake_latency_ccd", "irq.nvme", "irq.network", "irq.nvidia",
                      "pci.aspm_n", "nvme1.", "nvme2."];
    for t in TUNABLES.iter().filter(|t| per_device.iter().any(|p| t.key.starts_with(p))) {
        assert!(SHADOWS.iter().any(|s| s.2.contains(&t.key)), "{} has no global row in SHADOWS", t.key);
    }
}
#[test]
fn pcie_link_cap_offers_only_nvme_and_network_ports() {
    let root = std::env::temp_dir().join(format!("centurion-pcie-{}", std::process::id()));
    let (thermal, pci) = (root.join("thermal"), root.join("pci"));
    let mk = |n: usize, port: &str, child: &str, class: &str| {
        let cd = thermal.join(format!("cooling_device{n}"));
        std::fs::create_dir_all(&cd).unwrap();
        std::fs::write(cd.join("type"), format!("PCIe_Port_Link_Speed_{port}\n")).unwrap();
        std::fs::write(cd.join("cur_state"), "0\n").unwrap();
        std::fs::write(cd.join("max_state"), "4\n").unwrap();
        let c = pci.join(port).join(child);
        std::fs::create_dir_all(&c).unwrap();
        std::fs::write(c.join("class"), format!("{class}\n")).unwrap();
    };
    mk(0, "0000:00:01.1", "0000:01:00.0", "0x030000");  // GPU: never offered
    mk(1, "0000:00:02.1", "0000:03:00.0", "0x010802");  // NVMe
    mk(2, "0000:00:01.2", "0000:02:00.0", "0x010802");  // NVMe, lower address
    mk(3, "0000:00:02.2", "0000:04:00.0", "0x028000");  // network
    mk(4, "0000:00:08.1", "0000:08:00.0", "0x060400");  // bridge: not offered
    std::fs::create_dir_all(thermal.join("cooling_device9")).unwrap();
    std::fs::write(thermal.join("cooling_device9/type"), "Processor\n").unwrap();
    let ports: Vec<String> = pcie_cap_ports_in(&thermal, &pci).into_iter().map(|p| p.port).collect();
    assert_eq!(ports, ["0000:00:01.2", "0000:00:02.1", "0000:00:02.2"]);
    std::fs::write(pci.join("0000:00:02.2/0000:04:00.0/class"), "0x028000\n").unwrap();
    std::fs::create_dir_all(pci.join("0000:00:02.2/0000:04:00.0/power")).unwrap();
    std::fs::write(pci.join("0000:00:02.2/0000:04:00.0/power/runtime_status"), "suspended\n").unwrap();
    assert_eq!(pcie_cap_ports_in(&thermal, &pci).len(), 2, "a sleeping device is not woken by a link change");
    std::fs::remove_dir_all(root).unwrap();
}
#[test]
fn pcie_link_cap_steps_are_bounded_by_the_port() {
    let root = std::env::temp_dir().join(format!("centurion-pcie-plan-{}", std::process::id()));
    std::fs::create_dir_all(&root).unwrap();
    std::fs::write(root.join("cur_state"), "1").unwrap();
    std::fs::write(root.join("max_state"), "4").unwrap();
    let t = find("pci.link_cap1").unwrap();
    assert_eq!(plan_with(t, "2", vec![root.join("cur_state")]).unwrap(), vec![(root.join("cur_state"), "2".to_owned())]);
    assert!(plan_with(t, "5", vec![root.join("cur_state")]).is_err());
    // The raw state, so that undoing it writes back what was there; the original is no cap at all.
    assert_eq!(baseline_value(t, &root.join("cur_state")).as_deref(), Some("1"));
    assert!(validate(t, &json!("9")).is_err());
    std::fs::remove_dir_all(root).unwrap();
}
#[test]
fn xps_needs_a_multi_queue_nic() {
    let root = std::env::temp_dir().join(format!("centurion-nic-{}", std::process::id()));
    let mk = |nic: &str, q: &str, f: &str| {
        let d = root.join(nic).join("queues").join(q);
        std::fs::create_dir_all(&d).unwrap();
        std::fs::write(d.join(f), "0").unwrap();
        std::fs::create_dir_all(root.join(nic).join("device")).unwrap();
    };
    mk("wlp4s0", "tx-0", "xps_cpus");
    mk("wlp4s0", "rx-0", "rps_cpus");
    mk("enp5s0", "tx-0", "xps_cpus");
    mk("enp5s0", "tx-1", "xps_cpus");
    let names = |attr: &str| {
        let mut v: Vec<String> = nic_queue_attrs(&root, attr).iter()
            .map(|p| p.strip_prefix(&root).unwrap().display().to_string()).collect();
        v.sort();
        v
    };
    assert_eq!(names("xps_cpus"), vec!["enp5s0/queues/tx-0/xps_cpus", "enp5s0/queues/tx-1/xps_cpus"]);
    assert_eq!(names("rps_cpus"), vec!["wlp4s0/queues/rx-0/rps_cpus"]);  // RPS works on a single queue
    std::fs::remove_dir_all(&root).unwrap();
}
#[test]
fn shadowed_keys() {
    let m = |v: Value| v.as_object().unwrap().clone();
    let v = m(json!({"irq.affinity": "all", "irq.nvme": "ccd1", "irq.network": "all", "blk.nvme1.scheduler": "none"}));
    let mut s = shadowed(&v);
    s.sort();
    assert_eq!(s, vec![("irq.network", "irq.affinity"), ("irq.nvme", "irq.affinity")]);
    // Without the global row the per-device rows stand.
    assert!(shadowed(&m(json!({"irq.nvme": "ccd1", "blk.nvme1.scheduler": "none"}))).is_empty());
    // A drive's row stands under two globals and is named once, under the one that decides.
    assert_eq!(shadowed(&m(json!({"irq.affinity": "all", "irq.nvme": "ccd1", "irq.nvme2": "ccd0"}))), [("irq.nvme", "irq.affinity"), ("irq.nvme2", "irq.affinity")]);
    assert_eq!(shadowed(&m(json!({"irq.affinity": "mixed", "irq.nvme": "ccd1", "irq.nvme2": "ccd0"}))), [("irq.nvme2", "irq.nvme")]);
    assert!(shadowed(&m(json!({"irq.affinity": "mixed", "irq.nvme": "mixed", "irq.nvme1": "ccd1", "irq.nvme2": "ccd0"}))).is_empty());
    // `when`: only dynamic EPP "enabled" owns the EPP rows.
    assert_eq!(shadowed(&m(json!({"cpu.dynamic_epp": "enabled", "cpu.epp": "performance"}))), vec![("cpu.epp", "cpu.dynamic_epp")]);
    assert!(shadowed(&m(json!({"cpu.dynamic_epp": "disabled", "cpu.epp": "performance"}))).is_empty());
    // Layered on purpose: per-CCD EPP refines the global EPP row.
    assert!(shadowed(&m(json!({"cpu.epp": "performance", "cpu.epp_ccd1": "balance_power"}))).is_empty());
}
#[test]
fn interrupts_the_kernel_places_are_left_out() {
    let root = std::env::temp_dir().join(format!("centurion-irq-{}", std::process::id()));
    let mk = |n: u32, mode: u32, handlers: &[&str]| {
        let d = root.join(n.to_string());
        for h in handlers { std::fs::create_dir_all(d.join(h)).unwrap(); }
        let f = d.join("smp_affinity_list");
        std::fs::write(&f, "0-31").unwrap();
        std::fs::set_permissions(&f, std::os::unix::fs::PermissionsExt::from_mode(mode)).unwrap();
        f
    };
    let control = mk(40, 0o644, &["nvme0q0"]);
    let managed = mk(41, 0o444, &["nvme0q1"]);          // a recent kernel says so itself
    let queue = mk(42, 0o644, &["nvme1q12"]);           // an older one does not
    let shared = mk(43, 0o644, &["nvme2q0", "nvme2q1"]);  // one vector for the whole drive: movable
    let wifi = mk(44, 0o644, &["mt7925e"]);
    let gpio = mk(45, 0o644, &["ACPI:Event"]);
    let all = vec![control.clone(), managed, queue, shared.clone(), wifi.clone(), gpio.clone()];
    assert_eq!(movable_irqs(all.clone(), &Value::Null), (vec![control.clone(), shared.clone(), wifi.clone(), gpio.clone()], 2));
    // Refused once: left out until the number belongs to something else.
    assert_eq!(movable_irqs(all.clone(), &json!({"45": "ACPI:Event"})), (vec![control.clone(), shared.clone(), wifi.clone()], 3));
    assert_eq!(movable_irqs(all, &json!({"45": "xhci_hcd"})).1, 2);
    std::fs::remove_dir_all(&root).unwrap();

    let f = Path::new("/proc/irq/41/smp_affinity_list");
    assert!(irq_held(f, "/proc/irq/41/smp_affinity_list: Operation not permitted (os error 1)"));
    assert!(irq_held(f, "x: Input/output error (os error 5)") && !irq_held(f, "x: No space left on device (os error 28)"));
    assert!(!irq_held(Path::new("/proc/sys/vm/swappiness"), "x: (os error 1)"));
}
#[test]
fn nvme_rows_follow_the_drive_behind_their_slot() {
    let root = std::env::temp_dir().join(format!("centurion-nvmeslot-{}", std::process::id()));
    let (blocks, class) = (root.join("block"), root.join("class"));
    let ns = |name: &str, serial: &str| {
        std::fs::create_dir_all(blocks.join(name).join("device")).unwrap();
        std::fs::write(blocks.join(name).join("device/serial"), serial).unwrap();
    };
    let ctl = |name: &str, serial: &str| {
        std::fs::create_dir_all(class.join(name)).unwrap();
        std::fs::write(class.join(name).join("serial"), serial).unwrap();
    };
    // With multipath nvme0n1 is a namespace of subsystem 0, here behind controller 1.
    ns("nvme0n1", "B"); ns("nvme0n2", "B"); ns("nvme1n1", "A");
    ctl("nvme0", "A"); ctl("nvme1", "B");
    let at = |slot| nvme_controller_at(&blocks, &class, slot);
    assert_eq!((at(0), at(1)), (Some(class.join("nvme0")), Some(class.join("nvme1"))));
    assert_eq!((at(2), at(3)), (None, None), "a second namespace is no second drive");
    std::fs::remove_dir_all(&root).unwrap();
}
#[test]
fn aspm_of_one_device() {
    let dev = |d: &str, v: [&str; 3]| ASPM_FILES.iter().zip(v).filter(|(_, v)| !v.is_empty())
        .map(|(f, v)| (PathBuf::from(format!("/sys/devices/{d}/link/{f}")), Some(v.to_owned()))).collect::<Vec<_>>();
    let state = |v: Vec<(PathBuf, Option<String>)>| aspm_state(v.into_iter());
    assert_eq!(state(dev("a", ["1", "1", "1"])), Some("l1ss"));
    assert_eq!(state(dev("a", ["1", "0", "0"])), Some("l1"));
    assert_eq!(state(dev("a", ["1", "", ""])), Some("l1"));
    assert_eq!(state(dev("a", ["0", "0", "0"])), Some("off"));
    assert_eq!(state([dev("a", ["0", "", ""]), dev("b", ["1", "", ""])].concat()), Some("mixed"));
    assert_eq!(state(vec![]), None);
    let t = find("pci.aspm_nvme1").unwrap();
    let mut files: Vec<PathBuf> = dev("a", ["1", "1", "1"]).into_iter().map(|x| x.0).collect();
    files.sort();
    let data = |v: &str| plan_with(t, v, files.clone()).unwrap().into_iter().map(|x| x.1).collect::<Vec<_>>();
    assert!(files[2].ends_with("l1_aspm"));
    assert_eq!((data("off"), data("l1"), data("l1ss")), (vec!["0".into(), "0".into(), "0".into()], vec!["0".into(), "0".into(), "1".into()], vec!["1".into(), "1".into(), "1".to_owned()]));
    assert!(best_effort(t) && best_effort(find("irq.nvme1").unwrap()) && best_effort(find("irq.affinity").unwrap()));
}
#[test]
fn park_record_matching() {
    let rec = serde_json::json!({"role": "frequency", "label": "park frequency CCD (CCD1: 8-15,24-31)",
                                 "cpus": [8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 26, 27, 28, 29, 30, 31]});
    let off: Vec<usize> = (8..16).chain(24..32).collect();
    let (role, label, _) = match_park_record(&rec, &off).unwrap();
    assert_eq!(role, "frequency");
    assert!(label.contains("CCD1"));
    assert!(match_park_record(&rec, &[]).is_none());                 // everything back online: stale
    assert!(match_park_record(&rec, &off[..8]).is_none());           // partially online: not this state
    assert!(match_park_record(&serde_json::json!({"role": "x", "cpus": []}), &[]).is_none());
}
#[test]
fn discovery_lists_only_what_the_table_does_not_know() {
    let root = std::env::temp_dir().join(format!("centurion-sysctl-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    std::fs::create_dir_all(&root).unwrap();
    for (f, v) in [("sched_burst_inherit_type", "2"), ("sched_burst_fork_atavistic", "1"), ("sched_bore", "1"), ("sched_burst_exclude_kthreads", "0")] {
        std::fs::write(root.join(f), format!("{v}\n")).unwrap();
    }
    let d = discover_in(&root, Some("PLACE_LAG NO_HRTICK NEXT_BUDDY NO_SOME_NEW_BIT LATENCY_WARN"));
    let names: Vec<&str> = d.iter().map(|x| x.0.as_str()).collect();
    assert_eq!(names, ["kernel.sched_burst_exclude_kthreads", "kernel.sched_burst_fork_atavistic", "sched feature SOME_NEW_BIT", "sched feature LATENCY_WARN"]);
    assert_eq!(d[2].1, "0");
    let _ = std::fs::remove_dir_all(&root);
}
#[test]
fn runtime_pm_leaves_the_whole_gpu_tree_alone() {
    let root = std::env::temp_dir().join(format!("centurion-gpu-tree-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    let dev = |path: &str, class: &str, driver: &str| {
        let d = root.join(path);
        std::fs::create_dir_all(d.join("power")).unwrap();
        std::fs::write(d.join("class"), format!("{class}\n")).unwrap();
        std::fs::write(d.join("power/control"), "on\n").unwrap();
        if !driver.is_empty() { std::os::unix::fs::symlink(format!("/x/{driver}"), d.join("driver")).unwrap(); }
        d
    };
    let bridge = dev("0000:00:01.0", "0x060400", "pcieport");
    let gpu = dev("0000:00:01.0/0000:01:00.0", "0x030000", "nvidia");
    let hda = dev("0000:00:01.0/0000:01:00.1", "0x040300", "snd_hda_intel");
    let other_bridge = dev("0000:00:02.0", "0x060400", "pcieport");
    let nvme = dev("0000:00:02.0/0000:02:00.0", "0x010802", "nvme");
    let me = dev("0000:00:16.0", "0x078000", "mei_me");
    let devs = [bridge.clone(), gpu.clone(), hda.clone(), other_bridge.clone(), nvme.clone(), me];
    let tree = gpu_tree_of(&devs);
    assert_eq!(tree, [bridge, gpu, hda]);
    assert_eq!(pci_runtime_files_of(&devs, &tree), [nvme.join("power/control"), other_bridge.join("power/control")]);
    let _ = std::fs::remove_dir_all(&root);
}
#[test]
fn irqbalance_is_found_and_only_restarted_when_we_stopped_it() {
    let root = std::env::temp_dir().join(format!("centurion-proc-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    for (pid, comm) in [("1", "init"), ("812", "irqbalance"), ("900", "irqbalance-ui"), ("self", "x")] {
        std::fs::create_dir_all(root.join(pid)).unwrap();
        std::fs::write(root.join(pid).join("comm"), format!("{comm}\n")).unwrap();
    }
    assert_eq!(pids_by_comm(&root, "irqbalance"), vec![812]);
    let _ = std::fs::remove_dir_all(root.join("812"));
    assert!(pids_by_comm(&root, "irqbalance").is_empty());
    let _ = std::fs::remove_dir_all(&root);
}
#[test]
fn a_failed_daemon_restart_keeps_its_mark_for_the_next_restore() {
    use std::cell::Cell;
    let (running, starts, marked) = (Cell::new(false), Cell::new(0), Cell::new(true));
    let attempt = |works: bool| resume_marked(|| running.get(),
        || { starts.set(starts.get() + 1); if works { running.set(true); Ok(()) } else { Err("did not start".into()) } },
        || marked.set(false));
    // The first start fails: the mark stays, so the restart is not lost.
    assert!(attempt(false).is_err());
    assert!(marked.get());
    // The next restore retries and only then drops the mark.
    assert_eq!(attempt(true), Ok(true));
    assert!(!marked.get());
    assert_eq!(starts.get(), 2);
    // A late start (already running at the retry) drops the mark without a second copy.
    let (starts, marked) = (Cell::new(0), Cell::new(true));
    assert_eq!(resume_marked(|| true, || { starts.set(1); Ok(()) }, || marked.set(false)), Ok(false));
    assert_eq!((starts.get(), marked.get()), (0, false));
}
#[test]
fn slice_request_reads_back_and_is_inherited() {
    if !slice_supported() { return; }  // kernel without the EEVDF slice request: the row stays hidden
    std::thread::spawn(|| {
        if set_thread_slice_us(1500).is_err() { return; }  // sandbox refusing sched_setattr
        assert_eq!(thread_slice_ns().unwrap(), 1_500_000);
        assert_eq!(std::thread::spawn(|| thread_slice_ns().unwrap()).join().unwrap(), 1_500_000, "new threads inherit it");
        set_thread_slice_us(0).unwrap();
        assert_ne!(thread_slice_ns().unwrap(), 1_500_000, "0 = back to the default slice");
    }).join().unwrap();
}
#[test]
fn net_if_and_btrfs_discard_files() {
    let root = std::env::temp_dir().join(format!("centurion-netbtrfs-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    let net = root.join("net");
    // eth0: physical, has the attribute; lo: no device link; wlan0: physical, no attribute.
    for (dev, attr) in [("eth0", true), ("lo", true), ("wlan0", false)] {
        std::fs::create_dir_all(net.join(dev)).unwrap();
        if dev != "lo" { std::fs::create_dir_all(net.join(dev).join("device")).unwrap(); }
        if attr { std::fs::write(net.join(dev).join("threaded"), "0\n").unwrap(); }
    }
    assert_eq!(net_if_files(&net, "threaded"), vec![net.join("eth0/threaded")]);
    let fs = root.join("btrfs");
    std::fs::create_dir_all(fs.join("aaaa-1/discard")).unwrap();
    std::fs::write(fs.join("aaaa-1/discard/kbps_limit"), "0\n").unwrap();
    std::fs::create_dir_all(fs.join("features")).unwrap();
    assert_eq!(btrfs_discard_files(&fs, "kbps_limit"), vec![fs.join("aaaa-1/discard/kbps_limit")]);
    assert!(btrfs_discard_files(&fs, "iops_limit").is_empty());
    // zram0: in use with a secondary algorithm; zram1: none configured; zram2: not initialised.
    let blk = root.join("block");
    for (d, size, recomp) in [("zram0", "8589934592", "#1: lzo lz4 [zstd]"), ("zram1", "8589934592", ""), ("zram2", "0", "#1: [zstd]")] {
        std::fs::create_dir_all(blk.join(d)).unwrap();
        std::fs::write(blk.join(d).join("disksize"), size).unwrap();
        std::fs::write(blk.join(d).join("recomp_algorithm"), recomp).unwrap();
    }
    assert_eq!(zram_recomp_devs(&blk), vec![blk.join("zram0")]);
    assert!(zram_action("reset").is_err());
    let _ = std::fs::remove_dir_all(&root);
    for k in ["blk.kyber_read_lat_ns", "blk.dl_fifo_batch", "blk.bfq_slice_idle_ms", "btrfs.discard_kbps_limit", "kernel.yield_type",
              "net.tcp_notsent_lowat", "net.gro_flush_timeout", "net.busy_poll", "net.napi_threaded", "mm.ksm_advisor",
              "thp.khp_max_ptes_shared", "thp.use_zero_page", "vm.compact_unevictable_allowed", "vm.dirtytime_expire_seconds"] {
        assert!(find(k).is_some(), "{k}");
    }
    // Elevator tunables come after the elevator in the table: apply writes them once it is active.
    let pos = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
    assert!(pos("blk.scheduler") < pos("blk.kyber_read_lat_ns") && pos("blk.scheduler") < pos("blk.bfq_low_latency"));
}
#[test]
fn new_targets() {
    assert_eq!(wifi_ifname(Path::new("/sys/class/net/wlan0")).as_deref(), Some("wlan0"));
    assert_eq!(wifi_ifname(Path::new("/sys/class/net/wlp4s0")).as_deref(), Some("wlp4s0"));
    assert!(wifi_ifname(Path::new("/sys/class/net/../../etc")).is_none());
    assert!(wifi_ifname(Path::new("/sys/class/net/a/b")).is_none());
    assert!(wifi_ifname(Path::new("/sys/class/net/averyveryverylongname")).is_none());
    assert!(wifi_ifname(Path::new("/etc/passwd")).is_none());
    assert!(crate::scx::binary("sh").is_none());           // not an allowlisted scheduler
    assert!(crate::scx::binary("../../bin/sh").is_none());
    assert!(wifi_set(Path::new("/sys/class/net/wlan0"), "2").is_err());
    assert!(ata_disk_name_ok("sda") && ata_disk_name_ok("sdaa") && !ata_disk_name_ok("sda1") && !ata_disk_name_ok("nvme0n1"));
    assert_eq!(apm_dev(Path::new("/sys/devices/pci0000:00/0000:00:17.0/ata1/host0/target0:0:0/0:0:0:0/block/sda/dev")).as_deref(), Some("sda"));
    assert!(apm_dev(Path::new("/etc/passwd")).is_none());
    assert!(apm_set(Path::new("/sys/devices/x/block/sda/dev"), "0").is_err());
    for k in ["cpu.idle_governor", "thp.mthp_64k", "thp.khp_max_ptes_none", "net.tcp_congestion",
              "net.default_qdisc", "net.wifi_power_save", "pci.aspm_links", "sched.ext",
              "disk.apm_0", "pm.ahci_runtime_timeout", "pm.ahci_disk_runtime", "pm.ahci_port_runtime",
              "net.wol", "rf.bluetooth", "rf.wlan", "rf.wwan", "gpu.amdgpu_abm", "usb.autosuspend_ms",
              "vm.defrag_mode", "kernel.sched_bore", "kernel.infinity_smt_divisor", "sched.feat_preempt_short", "blk.rq_affinity", "net.eee"] {
        assert!(find(k).is_some(), "{k}");
    }
    assert!(best_effort(find("pci.aspm_links").unwrap()));
    for k in ["rf.wlan", "rf.bluetooth", "rf.wwan"] { assert!(user_switch(find(k).unwrap()), "{k}"); }
    assert!(!user_switch(find("net.wifi_power_save").unwrap()));
}
#[test]
fn nvme_serial_slots() {
    let root = std::env::temp_dir().join(format!("centurion-nvme-sort-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&root);
    for (n, serial) in [("nvme3n1", "Z"), ("nvme2n1", "A"), ("nvme1n1p3", "BAD")] {
        let d = root.join(n).join("device");
        std::fs::create_dir_all(&d).unwrap();
        std::fs::write(d.join("serial"), serial).unwrap();
    }
    let out = nvme_namespaces_at(&root);
    assert_eq!(out.len(), 2);
    assert_eq!(out[0].0, "A:1");
    assert_eq!(out[1].0, "Z:1");
    let _ = std::fs::remove_dir_all(&root);
}
#[test]
fn swap_tier_parser() {
    let v = swap_tiers_from("Filename Type Size Used Priority\n/dev/zram0 partition 10000 200 100\n/dev/nvme0n1p3 partition 20000 0 -2\n");
    assert_eq!(v.len(), 2);
    assert_eq!(v[0]["priority"], 100);
    assert_eq!(v[0]["zram"], true);
    assert_eq!(v[1]["zram"], false);
}
#[test]
fn bracketed() {
    let (s, o) = parse_bracketed("always [madvise] never");
    assert_eq!(s.as_deref(), Some("madvise"));
    assert_eq!(o, vec!["always", "madvise", "never"]);
    assert_eq!(parse_bracketed("none voluntary (full) lazy").0.as_deref(), Some("full"));
    assert_eq!(restorable("[none] mq-deadline kyber"), "none");
    assert_eq!(restorable("2000"), "2000");
}
#[test]
fn l3_groups_during_smt_offline() {
    // Mid-hot-plug snapshot: cpu0 still lists its (now offline) siblings, cpu1 does not.
    let online: Vec<usize> = (0..16).collect();
    let mut e = vec![(0, cpu_list("0-7,16-23"), 98304), (1, cpu_list("0-7"), 98304)];
    for c in 2..8 { e.push((c, cpu_list("0-7"), 98304)); }
    for c in 8..16 { e.push((c, cpu_list("8-15,24-31"), 32768)); }
    let mut g = group_l3(e, &online);
    g.sort_by_key(|g| g.cpus[0]);
    for (i, x) in g.iter_mut().enumerate() { x.index = i; }
    assert_eq!(g.len(), 2);
    assert_eq!(g[0].cpus, (0..8).collect::<Vec<_>>());
    assert_eq!(g[1].cpus, (8..16).collect::<Vec<_>>());
    assert_eq!(resolve_ccd(&g, "cache").unwrap().index, 0);
}
#[test]
fn table_invariants() {
    for (i, a) in TUNABLES.iter().enumerate() {
        assert!(TUNABLES[i + 1..].iter().all(|b| b.key != a.key), "duplicate {}", a.key);
        assert!(a.key.len() <= 64 && a.key.bytes().all(|b| b.is_ascii_alphanumeric() || b"._".contains(&b)));
    }
    // Hot-plug rows last, pstate mode first.
    let n = TUNABLES.len();
    let pos: Vec<usize> = HOTPLUG_KEYS.iter().map(|k| TUNABLES.iter().position(|t| t.key == *k).unwrap()).collect();
    assert_eq!(pos, vec![n - 2, n - 1]);
    assert_eq!(TUNABLES[0].key, "cpu.pstate_status");
    // Per-CCD overrides must be applied after the global rows they override.
    let pos = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
    for (global, per) in [("cpu.governor", "cpu.governor_ccd0"), ("cpu.epp", "cpu.epp_ccd0"),
                          ("cpu.boost", "cpu.boost_ccd0"), ("cpu.min_freq", "cpu.max_freq_ccd0")] {
        assert!(pos(global) < pos(per), "{per} must follow {global}");
    }
}
#[test]
fn validation() {
    let sw = find("vm.swappiness").unwrap();
    assert_eq!(validate(sw, &json!(10)).unwrap(), "10");
    assert!(validate(sw, &json!(999)).is_err());
    assert!(validate(sw, &json!("1; rm")).is_err());
    assert!(validate(sw, &json!("../x")).is_err());
    let b = find("kernel.sched_schedstats").unwrap();
    assert_eq!(validate(b, &json!("Y")).unwrap(), "1");
    assert_eq!(validate(b, &json!("true")).unwrap(), "1");
    assert_eq!(validate(b, &json!("false")).unwrap(), "0");
    assert_eq!(parse_int("0x0007"), Some(7));
    assert_eq!(validate(find("usb.autosuspend").unwrap(), &json!(-1)).unwrap(), "-1");
}
#[test]
fn vendors() {
    assert_eq!(vendor_from_cpuinfo("processor\t: 0\nvendor_id\t: GenuineIntel\n"), Vendor::Intel);
    assert_eq!(vendor_from_cpuinfo("vendor_id : AuthenticAMD"), Vendor::Amd);
    assert_eq!(vendor_from_cpuinfo("model name : x"), Vendor::Any);
    // Vendor-specific rows are tagged; shared rows stay portable.
    assert_eq!(find("cpu.x3d_mode").unwrap().vendor, Vendor::Amd);
    assert_eq!(find("cpu.intel_pstate_status").unwrap().vendor, Vendor::Intel);
    assert_eq!(find("cpu.epp").unwrap().vendor, Vendor::Any);
    let pos = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
    assert!(pos("cpu.intel_pstate_status") < pos("cpu.governor"));
    assert!(pos("cpu.epp") < pos("cpu.epp_pcore") && pos("cpu.max_perf_pct") < pos("cpu.min_perf_pct"));
    assert!(pos("cpu.uncore_max_khz") < pos("cpu.uncore_min_khz"));
    assert!(inverted(Path::new("/sys/devices/system/cpu/intel_pstate/no_turbo")));
}
#[test]
fn mglru_ttl_uses_exact_kernel_ticks() {
    for (hz, step) in [(Some(100), 10), (Some(250), 4), (Some(300), 10), (Some(1000), 1), (Some(1024), 125), (None, 1000)] {
        assert_eq!(mglru_ttl_step_for_hz(hz), step);
        for value in ["0", "1000", "60000"] { assert!(mglru_ttl_supported(value, step)); }
        for value in ["-1", "60001"] { assert!(!mglru_ttl_supported(value, step)); }
    }
    assert!(!mglru_ttl_supported("337", 4));
    assert!(mglru_ttl_supported("340", 4));
    assert!(mglru_ttl_supported("337", 1));
}
#[test]
fn cpu_formats() {
    assert_eq!(cpu_list("0-3,8-11"), vec![0, 1, 2, 3, 8, 9, 10, 11]);
    assert_eq!(fmt_cpu_list(&[17, 0, 1, 2, 3, 8, 16]), "0-3,8,16-17");
    let ccd1: Vec<usize> = (8..16).chain(24..32).collect();
    assert_eq!(cpumask_hex(&ccd1), "ff00ff00");
    assert_eq!(parse_cpumask("ff00ff00"), ccd1);
    assert_eq!(cpumask_hex(&[0, 40]), "100,00000001");
    assert_eq!(parse_cpumask("100,00000001"), vec![0, 40]);
    assert_eq!(parse_cpumask("zz"), Vec::<usize>::new());
    assert_eq!(size_kib("96M"), 98304);
}
#[test]
fn roles() {
    let g = two_ccd();
    assert_eq!(resolve_ccd(&g, "cache").unwrap().index, 0);
    assert_eq!(resolve_ccd(&g, "frequency").unwrap().index, 1);
    assert_eq!(resolve_ccd(&g, "ccd1").unwrap().index, 1);
    assert!(resolve_ccd(&g, "ccd7").is_none());
    assert!(resolve_ccd(&g[..1], "cache").is_none());
    // Same advertised max clock: frequency = the smaller-cache die.
    let mut tied = two_ccd();
    tied[1].max_khz = tied[0].max_khz;
    assert_eq!(resolve_ccd(&tied, "frequency").unwrap().index, 1);
    // Symmetric part: neither role resolves, only ccdN.
    let mut sym = tied.clone();
    sym[1].l3_kib = sym[0].l3_kib;
    assert!(resolve_ccd(&sym, "cache").is_none() && resolve_ccd(&sym, "frequency").is_none());
    // Parking never offers cpu0's CCD.
    assert!(role_options(&g, true).iter().all(|(k, _)| k != "ccd0"));
    assert_eq!(role_matching(&g, &(8..16).chain(24..32).collect::<Vec<_>>()).as_deref(), Some("ccd1"));
    assert_eq!(role_matching(&g, &[0, 1]), None);
}
#[test]
fn homes_name_real_uncalibrated_rows() {
    let all: Vec<&str> = [HOME_NETWORK, HOME_STORAGE, HOME_KERNEL].concat();
    let mut seen = std::collections::HashSet::new();
    for k in &all {
        assert!(seen.insert(*k), "{k} listed twice");
        let t = find(k).unwrap_or_else(|| panic!("{k} is not a tunable"));
        assert_ne!(t.group, "CPU", "{k}: CPU rows stay on the Optimizations tab");
        assert!(!t.key.starts_with("cpu."), "{k}");
        assert_ne!(home(k), "");
    }
    assert_eq!(home("vm.swappiness"), "");
    assert_eq!(home("net.tcp_congestion"), "");
}
#[test]
fn sched_domain_levels() {
    let root = std::env::temp_dir().join(format!("centurion-sd-{}", std::process::id()));
    for (cpu, levels) in [(0, ["SMT", "MC", "PKG"]), (1, ["SMT", "MC", "PKG"])] {
        for (i, l) in levels.iter().enumerate() {
            let d = root.join(format!("cpu{cpu}/domain{i}"));
            std::fs::create_dir_all(&d).unwrap();
            std::fs::write(d.join("name"), format!("{l}\n")).unwrap();
            std::fs::write(d.join("imbalance_pct"), "117\n").unwrap();
        }
    }
    std::fs::remove_file(root.join("cpu1/domain2/imbalance_pct")).unwrap();
    let mc = sched_domain_files(&root, "MC", "imbalance_pct");
    assert_eq!(mc, vec![root.join("cpu0/domain1/imbalance_pct"), root.join("cpu1/domain1/imbalance_pct")]);
    assert_eq!(sched_domain_files(&root, "PKG", "imbalance_pct"), vec![root.join("cpu0/domain2/imbalance_pct")]);
    assert!(sched_domain_files(&root, "NUMA", "imbalance_pct").is_empty());
    assert!(sched_domain_files(&root, "MC", "busy_factor").is_empty());
    std::fs::remove_dir_all(&root).unwrap();
}
#[test]
fn read_ahead_uses_whole_kernel_pages() {
    let kib = unsafe { libc::sysconf(libc::_SC_PAGESIZE) } / 1024;
    for key in ["blk.read_ahead_kb", "blk.nvme1.read_ahead_kb"] {
        let result = plan_with(find(key).unwrap(), "73", vec![PathBuf::from("/fixture")]).unwrap();
        assert_eq!(result[0].1, (73 / kib * kib).to_string());
    }
}

#[test]
fn nonlinear_floor_tracks_each_policy_ceiling() {
    let root = std::env::temp_dir().join(format!("centurion-min-test-{}", std::process::id()));
    std::fs::create_dir(&root).unwrap();
    let mut files = Vec::new();
    for (id, max, live) in [("policy0", "4000000", "1506850"), ("policy8", "1250000", "1250000")] {
        let p = root.join(id);
        std::fs::create_dir(&p).unwrap();
        for (name, val) in [("scaling_min_freq", live), ("cpuinfo_min_freq", "1232877"),
            ("scaling_max_freq", max), ("amd_pstate_lowest_nonlinear_freq", "1506850")] {
            std::fs::write(p.join(name), val).unwrap();
        }
        files.push(p.join("scaling_min_freq"));
    }
    assert_eq!(min_policy_state(&files), Some(("lowest_nonlinear".into(), 1)));
    assert!(!nonlinear_capped(&files[0], "1506850", "1250000"));
    assert!(!nonlinear_capped(&files[1], "1600000", "1250000"));
    assert!(!nonlinear_capped(&files[1], "1506850", "1232877"));
    std::fs::write(files[1].with_file_name("scaling_max_freq"), "4000000").unwrap();
    assert_eq!(min_policy_state(&files).unwrap().0, "mixed");
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn a_zram_limit_is_read_from_the_statistics() {
    let root = std::env::temp_dir().join(format!("centurion-zram-test-{}", std::process::id()));
    std::fs::create_dir(&root).unwrap();
    let (t, f) = (find("zram.1_mem_limit_bytes").unwrap(), root.join("mem_limit"));
    let stat = |limit: &str| std::fs::write(root.join("mm_stat"), format!("    4096       74    12288 {limit:>8}    12288        0        0        0        0\n")).unwrap();
    for limit in ["0", "4294967296"] {
        stat(limit);
        assert_eq!(baseline_value(t, &f).as_deref(), Some(limit));
        assert_eq!(current_with(t, std::slice::from_ref(&f)).as_deref(), Some(limit));
    }
    assert!(same_value(t, "8192", "5000") && !same_value(t, "8192", "0") && !same_value(t, "0", "4096"));
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn a_clock_limit_goes_on_record_as_it_was_asked_for() {
    let root = std::env::temp_dir().join(format!("centurion-max-test-{}", std::process::id()));
    std::fs::create_dir(&root).unwrap();
    let set = |name: &str, v: &str| std::fs::write(root.join(name), v).unwrap();
    let (max, min) = (root.join("scaling_max_freq"), root.join("scaling_min_freq"));
    let (tmax, tmin) = (find("cpu.max_freq_ccd1").unwrap(), find("cpu.min_freq").unwrap());
    for (name, v) in [("amd_pstate_max_freq", "5684932"), ("cpuinfo_max_freq", "2500000"), ("scaling_max_freq", "2500000"),
                      ("cpuinfo_min_freq", "1232877"), ("amd_pstate_lowest_nonlinear_freq", "1506850"), ("scaling_min_freq", "1506850")] { set(name, v); }
    // Boost off: the nominal clock is nobody's limit.
    assert_eq!(original_value(tmax, &max).as_deref(), Some("5684932"));
    assert_eq!(baseline_value(tmax, &max).as_deref(), Some("2500000"));
    assert!(boost_capped(&max, "5684932", "2500000"));
    // More than the CPU can do is its highest clock, also while boost is off.
    let plan = |v: &str| plan_with(tmax, v, vec![max.clone()]).unwrap()[0].1.clone();
    assert_eq!([plan("6000000"), plan("5684932"), plan("4000000")], ["5684932", "5684932", "4000000"]);
    assert!(!boost_capped(&max, "2000000", "2500000"));
    // A limit below it was set by somebody.
    set("scaling_max_freq", "1250000");
    assert_eq!(original_value(tmax, &max).as_deref(), Some("1250000"));
    assert!(!boost_capped(&max, "5684932", "1250000"));
    // ... and holds the minimum down.
    set("scaling_min_freq", "1250000");
    assert_eq!(original_value(tmin, &min).as_deref(), Some("1506850"));
    // Boost on: 2.5 GHz is a real limit, the top clock is the top clock.
    set("cpuinfo_max_freq", "5684932");
    set("scaling_max_freq", "2500000");
    assert_eq!(original_value(tmax, &max).as_deref(), Some("2500000"));
    assert!(!boost_capped(&max, "5684932", "2500000"));
    set("scaling_max_freq", "5684932");
    assert_eq!(original_value(tmax, &max).as_deref(), Some("5684932"));
    std::fs::remove_dir_all(root).unwrap();
}

#[test]
fn dynamic_epp_readback_and_policy_choices() {
    let epp = find("cpu.epp_ccd1").unwrap();
    assert!(same_value(epp, "dynamic(profile:performance)", "dynamic"));
    assert!(same_value(epp, "dynamic", "dynamic(profile:balance_power)"));
    assert!(!same_value(epp, "balance_power", "dynamic"));
    let dir = std::env::temp_dir().join(format!("centurion-epp-{}", std::process::id()));
    let paths: Vec<_> = (0..2).map(|i| dir.join(format!("cpufreq/policy{i}/energy_performance_preference"))).collect();
    for path in &paths {
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path.with_file_name("energy_performance_available_preferences"),
            "default performance balance_power custom dynamic\n").unwrap();
        std::fs::write(path, "dynamic(profile:balance_power)\n").unwrap();
    }
    assert_eq!(baseline_value(epp, &paths[1]).as_deref(), Some("dynamic"));
    assert_eq!(current_with(epp, &paths).as_deref(), Some("dynamic"));
    assert_eq!(epp_options(&paths), ["default", "performance", "balance_power", "dynamic"]);
    std::fs::write(paths[0].with_file_name("energy_performance_available_preferences"), "performance\n").unwrap();
    assert_eq!(epp_options(&paths[1..]), ["default", "performance", "balance_power", "dynamic"]);
    assert_eq!(epp_options(&paths), ["performance"]);
    std::fs::write(&paths[1], "137\n").unwrap();
    assert_eq!(baseline_value(epp, &paths[1]).as_deref(), Some("137"));
    let handler = dir.join("cpu1/platform-profile/platform-profile-7");
    std::fs::create_dir_all(&handler).unwrap();
    std::fs::write(handler.join("name"), "amd-pstate-epp-cpu1\n").unwrap();
    assert_eq!(baseline_value(epp, &paths[1]).as_deref(), Some("dynamic"));
    std::fs::remove_dir_all(dir).unwrap();
}
#[test]
fn patterns_find_every_card_and_skip_hidden_directories() {
    let dir = std::env::temp_dir().join(format!("centurion-glob-{}", std::process::id()));
    let file = |p: &str| { let f = dir.join(p); std::fs::create_dir_all(f.parent().unwrap()).unwrap(); std::fs::write(f, "1").unwrap(); };
    for card in ["card0", "card1"] { for e in ["rcs0", "vcs0", "vcs0/.defaults", ".defaults"] { file(&format!("class/{card}/engine/{e}/ms")); } }
    file("class/card0-eDP-1/other");
    std::os::unix::fs::symlink(dir.join("class/card1"), dir.join("class/card2")).unwrap();
    let found = |p: &[&str]| glob_files(&dir, p).iter().map(|f| f.strip_prefix(&dir).unwrap().display().to_string()).collect::<Vec<_>>();
    assert_eq!(found(&["/class/card*/engine/*/ms"]), ["class/card0/engine/rcs0/ms", "class/card0/engine/vcs0/ms", "class/card1/engine/rcs0/ms",
        "class/card1/engine/vcs0/ms", "class/card2/engine/rcs0/ms", "class/card2/engine/vcs0/ms"]);
    assert_eq!(found(&["/class/card0/engine/rcs*/ms", "/class/card*/engine/rcs0/ms", "/none/*/ms"]).len(), 3);  // merged, no file twice
    assert!(found(&["/class/card*/engine"]).is_empty());  // a directory is no value
    for (p, n, fits) in [("policy*", "policy12", true), ("policy*", "xpolicy1", false), ("*-port*", "usb1-port3", true), ("*-port*", "usb1", false),
                         ("a*a", "a", false), ("*", ".defaults", false), ("md*", "md127", true)] { assert_eq!(component_fits(p, n), fits, "{p} {n}"); }
    // A link that leaves /sys is dropped before anything is read or written.
    assert!(canonical_in_sysfs(&dir.join("class/card2/engine/rcs0/ms")).is_none());
    std::fs::remove_dir_all(dir).unwrap();
    for t in TUNABLES { if let Target::Glob(p) = t.target { assert!(!p.is_empty() && p.iter().all(|p| p.starts_with("/sys/") && !p.contains("..") && p.contains('*') || p.contains("/cpufreq/")), "{}", t.key); } }
}
#[test]
fn values_the_kernel_shows_differently() {
    let policy = find("fs.btrfs_read_policy").unwrap();
    assert!(same_value(policy, "round-robin:262144", "round-robin") && !same_value(policy, "pid", "round-robin"));
    assert!(!same_value(policy, "round-robin:262144", "round-robin:4096"));  // a saved original keeps its parameter
    let ticks = find("disk.bfq_fifo_sync_ms").unwrap();
    assert!(same_value(ticks, "60", "60") && !same_value(ticks, "60", "125") && !same_value(ticks, "0", "1"));
    assert!(!in_ticks("fs.f2fs_discard_min_ms") && !in_ticks("disk.sata_ramp_up_ms"));
}
#[test]
fn the_new_conflicts_and_guards() {
    let of = |v: Value| shadowed(v.as_object().unwrap()).into_iter().map(|x| x.0).collect::<Vec<_>>();
    assert_eq!(of(json!({"mm.damon_reclaim": "1", "mm.damon_lru_sort": "1"})), ["mm.damon_lru_sort"]);
    assert!(of(json!({"mm.damon_reclaim": "0", "mm.damon_lru_sort": "1"})).is_empty());
    assert_eq!(of(json!({"net.ip_early_demux": "0", "net.tcp_early_demux": "1", "net.udp_early_demux": "1"})).len(), 2);
    assert_eq!(of(json!({"fs.btrfs_dynamic_reclaim": "1", "fs.btrfs_reclaim_pct": 30})), ["fs.btrfs_reclaim_pct"]);
    // 1 = no sleep, so the lock refuses 0.
    assert!(wireless_pm_holds("net.rtw89_no_sleep", "0") && !wireless_pm_holds("net.rtw89_no_sleep", "1") && wireless_pm_holds("net.rtw88_no_deep_sleep", "N"));
    assert!(is_pci_link_or_power(Path::new("/sys/devices/pci0000:00/0000:00:01.1/link/clkpm")));
    assert!(!is_pci_link_or_power(Path::new("/sys/devices/pci0000:00/0000:00:01.1/link/other")));
    // DAMON reads its limits when it is switched on, a scheduler brings its own files: the order of the table is the order of the writes.
    let at = |k: &str| TUNABLES.iter().position(|t| t.key == k).unwrap();
    assert!(at("damon.reclaim_quota_ms") < at("mm.damon_reclaim") && at("damon.lru_quota_ms") < at("mm.damon_lru_sort") && at("blk.scheduler") < at("disk.bfq_strict"));
    assert_eq!(TUNABLES[0].key, "cpu.pstate_status");
    assert_eq!(TUNABLES[TUNABLES.len() - 2..].iter().map(|t| t.key).collect::<Vec<_>>(), HOTPLUG_KEYS);
}
#[test]
fn epp_steps_only_where_the_driver_takes_numbers() {
    let dir = std::env::temp_dir().join(format!("centurion-rawepp-{}", std::process::id()));
    let paths: Vec<_> = (0..2).map(|i| dir.join(format!("policy{i}/energy_performance_preference"))).collect();
    let list = |i: usize, names: &str| std::fs::write(paths[i].with_file_name("energy_performance_available_preferences"), names).unwrap();
    for p in &paths { std::fs::create_dir_all(p.parent().unwrap()).unwrap(); }
    let named = "default performance balance_performance balance_power power";
    for i in 0..2 { list(i, &format!("{named} custom dynamic\n")); }
    let values = |fs: &[PathBuf]| epp_choices(fs).into_iter().map(|(v, _)| v).collect::<Vec<_>>();
    assert!(raw_epp(&paths));
    assert_eq!(values(&paths), ["default", "performance", "64", "96", "balance_performance", "160", "balance_power", "power", "dynamic"]);
    assert_eq!(epp_choices(&paths)[2].1, "64 (close to performance)");
    let raw = |s: &str| epp_raw_value(&paths, s, false);
    assert_eq!(raw("77").as_deref(), Some("77"));
    assert_eq!(raw("0").as_deref(), Some("performance"));
    assert_eq!(raw("128").as_deref(), Some("balance_performance"));
    assert_eq!((raw("191").as_deref(), raw("192").as_deref()), (Some("balance_power"), Some("192")));
    assert_eq!((epp_number("191", true).as_deref(), epp_number("192", true).as_deref()), (Some("191"), Some("balance_power")));
    assert_eq!(raw("255").as_deref(), Some("power"));
    for bad in ["256", "-1", "custom", "performance"] { assert_eq!(raw(bad), None, "{bad}"); }
    // One policy that takes names only, or whose governor pins EPP: names only for the row.
    for other in [named, "performance custom"] {
        list(1, other);
        assert!(!raw_epp(&paths), "{other}");
        assert!(values(&paths).iter().all(|v| v.parse::<u8>().is_err()), "{other}");
        assert_eq!(epp_raw_value(&paths, "77", false), None);
    }
    assert!(!raw_epp(&[]));
    std::fs::remove_dir_all(dir).unwrap();
}
#[test]
fn affinity_scope_offers_shards_only_where_the_kernel_has_them() {
    assert_eq!(affinity_scopes(true), ["cpu", "smt", "cache", "cache_shard", "numa", "system"]);
    assert_eq!(affinity_scopes(false), ["cpu", "smt", "cache", "numa", "system"]);
}
#[test]
fn wireless_switch_holds_adapter_sleep_only_when_turned_on() {
    for v in ["0", "1", "off"] { assert!(wireless_pm_holds("net.wifi_power_save", v)); }
    for k in ["net.mt76_runtime_pm", "net.mt76_deep_sleep"] {
        assert!(wireless_pm_holds(k, "1") && wireless_pm_holds(k, "true") && !wireless_pm_holds(k, "0"), "{k}");
    }
    assert!(!wireless_pm_holds("net.mt76_idle_timeout", "1") && !wireless_pm_holds("vm.swappiness", "1"));
}
#[test]
fn f2fs_rows_cover_every_volume_that_has_the_attribute() {
    let root = std::env::temp_dir().join(format!("centurion-f2fsall-{}", std::process::id()));
    for (vol, files) in [("dm-0", &["free_segments", "cp_interval", "cache_wb_interval"][..]), ("nvme0n1p3", &["free_segments", "cp_interval"]),
                         ("features", &["cp_interval"])] {
        std::fs::create_dir_all(root.join(vol)).unwrap();
        for f in files { std::fs::write(root.join(vol).join(f), "60\n").unwrap(); }
    }
    assert_eq!(f2fs_all_files(&root, "cp_interval"), [root.join("dm-0/cp_interval"), root.join("nvme0n1p3/cp_interval")]);
    assert_eq!(f2fs_all_files(&root, "cache_wb_interval"), [root.join("dm-0/cache_wb_interval")]);
    assert!(f2fs_all_files(&root, "nothing").is_empty());
    std::fs::remove_dir_all(&root).unwrap();
    let t = find("fs.f2fs_cp_interval_s").unwrap();
    assert!(!scoped_storage(t) && !bound_storage(t));
}
#[test]
fn a_busy_volume_is_tried_three_times() {
    let tries = |key: &str, errno: i32, ok_at: usize| {
        let mut n = 0;
        let r = retry_busy(busy_errno(find(key).unwrap()), || {
            n += 1;
            if n == ok_at { Ok(()) } else { Err(WriteError::io("/sys/x", &std::io::Error::from_raw_os_error(errno))) }
        });
        (n, r.is_ok())
    };
    for key in ["fs.f2fs_cp_interval_s", "f2fs.fs1.live.gc_idle"] {
        assert_eq!(tries(key, libc::EAGAIN, 3), (3, true), "{key}");
        assert_eq!(tries(key, libc::EAGAIN, 9), (3, false), "{key}");
        assert_eq!(tries(key, libc::EINVAL, 2), (1, false), "{key}");
    }
    for key in ["blk.scheduler", "blk.nr_requests", "blk.nvme1.scheduler", "blk.nvme2.nr_requests"] {
        assert_eq!(tries(key, libc::EBUSY, 3), (3, true), "{key}");
        assert_eq!(tries(key, libc::EINVAL, 2), (1, false), "{key}");
    }
    // Elsewhere "busy" is an answer (another owner), not a moment to wait for.
    assert_eq!(tries("cpu.dynamic_epp", libc::EBUSY, 2), (1, false));
    assert_eq!(String::from(WriteError::io("/sys/x", &std::io::Error::from_raw_os_error(libc::EBUSY))), "/sys/x: Device or resource busy (os error 16)");
}

/// A directory of its own for one test; removed when the test is over.
struct Fixture(PathBuf);
impl Fixture {
    fn new(name: &str) -> Self {
        let dir = std::env::temp_dir().join(format!("centurion-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        Fixture(dir)
    }
    fn put(&self, name: &str, text: &str) -> PathBuf {
        let file = self.0.join(name);
        std::fs::create_dir_all(file.parent().unwrap()).unwrap();
        std::fs::write(&file, text).unwrap();
        file
    }
}
impl Drop for Fixture { fn drop(&mut self) { let _ = std::fs::remove_dir_all(&self.0); } }

#[test]
fn a_refused_value_says_why_in_a_code() {
    let code = |key: &str, v: Value| accept(find(key).unwrap(), &v).unwrap_err();
    let far = code("vm.swappiness", json!(999));
    assert_eq!((far.code, far.tried.as_deref(), far.limit), (Code::OutOfRange, Some("999"), Some((Some(0), Some(200)))));
    assert_eq!(code("vm.swappiness", json!("many")).code, Code::Malformed);
    assert_eq!(code("vm.swappiness", json!([1])).code, Code::Malformed);
    assert_eq!(code("kernel.watchdog", json!("2")).code, Code::Malformed);
    assert_eq!(code("vm.percpu_pagelist_high_fraction", json!(3)).near, ["0", "8"]);
    let word = code("pm.usb_runtime", json!("never"));
    assert_eq!((word.code, word.options.clone()), (Code::NotOffered, vec!["auto".to_owned(), "on".to_owned()]));
    // The text for the log and for older readers is the one `validate` gives.
    assert_eq!(validate(find("vm.swappiness").unwrap(), &json!(999)).unwrap_err(), "999 outside [0, 200]");
}
#[test]
fn a_typed_value_is_put_right_only_where_it_can_do_no_harm() {
    let of = |key: &str, v: &str| check(find(key).unwrap(), &json!(v), &[]);
    assert_eq!(of("fs.pipe_max_size", "100000").unwrap(), tunerisk::Normal { value: "131072".into(), asked: Some("100000".into()) });
    assert_eq!(of("vm.dirty_bytes", "256 MiB").unwrap().value, "268435456");
    assert_eq!(of("pm.usb_runtime", "AUTO").unwrap().value, "auto");
    let far = of("fs.pipe_max_size", "1 GiB").unwrap_err();
    assert_eq!((far.code, far.tried.as_deref()), (Code::OutOfRange, Some("1 GiB")), "never cut to the limit");
    let risky = of("vm.min_free_kbytes", "128 MiB").unwrap_err();
    assert_eq!((risky.code, risky.near.clone()), (Code::Malformed, vec!["131072".to_owned()]));
    assert_eq!(of("vm.min_free_kbytes", "131072").unwrap().asked, None);
}
#[test]
fn the_firmware_names_the_ceiling_of_a_power_limit() {
    let dir = Fixture::new("rapl-ceiling");
    assert_eq!(rapl_ceiling(&dir.0, "long_term"), None);
    dir.put("lenovo-wmi-other-0/attributes/ppt_pl1_spl/max_value", "130");
    dir.put("lenovo-wmi-other-0/attributes/ppt_pl2_sppt/max_value", "0");
    assert_eq!(rapl_ceiling(&dir.0, "long_term"), Some(130));
    assert_eq!(rapl_ceiling(&dir.0, "short_term"), None, "0 is no range");
    assert_eq!(rapl_ceiling(&dir.0, "peak_power"), None);
}
#[test]
fn without_a_firmware_range_a_power_limit_stays_at_the_rated_or_the_startup_power() {
    let dir = Fixture::new("rapl-top");
    let none = dir.0.join("no-firmware");
    let pl1 = dir.put("intel-rapl:0/constraint_0_power_limit_uw", "45000000");
    dir.put("intel-rapl:0/constraint_0_max_power_uw", "55000000");
    let fs = std::slice::from_ref(&pl1);
    assert_eq!(rapl_top(&none, "long_term", fs, None), Some((55, "centurion")));
    assert_eq!(rapl_top(&none, "long_term", fs, Some(80)), Some((80, "centurion")), "a laptop that starts above its TDP can go back there");
    assert_eq!(rapl_top(&none, "long_term", fs, Some(45)), Some((55, "centurion")));
    // Many CPUs report no rated power for the short-term limit.
    let pl2 = dir.put("intel-rapl:0/constraint_1_power_limit_uw", "157000000");
    dir.put("intel-rapl:0/constraint_1_max_power_uw", "0");
    assert_eq!(rapl_top(&none, "short_term", std::slice::from_ref(&pl2), Some(157)), Some((157, "centurion")));
    assert_eq!(rapl_top(&none, "short_term", &[pl2], None), None);
    // A range of the firmware decides alone.
    dir.put("fw/lenovo-wmi-other-0/attributes/ppt_pl1_spl/max_value", "130");
    assert_eq!(rapl_top(&dir.0.join("fw"), "long_term", fs, Some(200)), Some((130, "firmware")));
}
#[test]
fn a_wattage_no_one_vouches_for_is_not_written() {
    // Only a computer without a range of its firmware and without a snapshot shows the fallback here.
    if rapl_ceiling(Path::new(FIRMWARE_ATTRIBUTES), "long_term").is_some() || rapl_boot_watts("cpu.rapl_pl1").is_some() { return; }
    let dir = Fixture::new("rapl-plan");
    let t = find("cpu.rapl_pl1").unwrap();
    let file = dir.put("intel-rapl:0/constraint_0_power_limit_uw", "45000000");
    assert!(plan_with(t, "45", vec![file.clone()]).is_err(), "nothing to judge by");
    dir.put("intel-rapl:0/constraint_0_max_power_uw", "55000000");
    assert!(plan_with(t, "250", vec![file.clone()]).unwrap_err().contains("above 55 W"));
    assert_eq!(plan_with(t, "55", vec![file.clone()]).unwrap(), [(file.clone(), "55000000".to_owned())]);
    assert_eq!(limits(t, &[file]).map(|l| (l.max, l.by)), Some((55, "centurion")));
}
#[test]
fn a_power_limit_reads_as_the_lower_of_its_two_interfaces() {
    let dir = Fixture::new("rapl-sources");
    let zone = |kind: &str, n: u8, uw: &str, enabled: &str| {
        let at = format!("{kind}:{n}");
        dir.put(&format!("{at}/constraint_0_max_power_uw"), "55000000");
        dir.put(&format!("{at}/enabled"), enabled);
        dir.put(&format!("{at}/constraint_0_power_limit_uw"), uw)
    };
    let (msr, mmio) = (zone("intel-rapl", 0, "200000000", "1"), zone("intel-rapl-mmio", 0, "55000000", "1"));
    let both = [msr.clone(), mmio];
    let s = rapl_sources(&both);
    assert_eq!(s.iter().map(|s| (s.name, s.watts, s.enabled, s.tdp)).collect::<Vec<_>>(), [("MSR", 200, true, Some(55)), ("MMIO", 55, true, Some(55))]);
    assert_eq!(rapl_effective(&s).as_deref(), Some("55"));
    // A limit that is switched off holds nothing back.
    let both = [msr.clone(), zone("intel-rapl-mmio", 0, "55000000", "0")];
    assert_eq!(rapl_effective(&rapl_sources(&both)).as_deref(), Some("200"));
    // Two packages of their own do disagree.
    assert_eq!(rapl_effective(&rapl_sources(&[msr, zone("intel-rapl", 1, "90000000", "1")])).as_deref(), Some("mixed"));
    assert_eq!(rapl_effective(&[]), None);
}
#[test]
fn a_slow_device_in_a_fast_port_is_no_cap() {
    let dir = Fixture::new("link-cap");
    let state = dir.put("cool/cur_state", "1");
    dir.put("cool/max_state", "4");
    dir.put("cool/type", "PCIe_Port_Link_Speed_0000:00:06.0");
    let pci = dir.0.join("pci");
    assert_eq!(link_cap(&state, &pci), None, "no device to compare with");
    dir.put("pci/0000:00:06.0/0000:02:00.0/class", "0x010802");
    dir.put("pci/0000:00:06.0/0000:02:00.0/max_link_speed", "16.0 GT/s PCIe");
    // A Gen5 port with a Gen4 drive at full speed.
    assert_eq!((link_cap_offset(&state, &pci), link_cap(&state, &pci)), (Some(1), Some(0)));
    dir.put("cool/cur_state", "2");
    assert_eq!(link_cap(&state, &pci), Some(2));
    dir.put("pci/0000:00:06.0/0000:02:00.0/max_link_speed", "Unknown");
    assert_eq!(link_cap_offset(&state, &pci), None);
}
#[test]
fn accurate_ecn_values_need_a_kernel_that_knows_them() {
    let t = find("net.tcp_ecn").unwrap();
    assert_eq!(limits(t, &[]).map(|l| (l.max, l.by)), Some(if accecn() { (5, "centurion") } else { (2, "kernel") }));
    assert!(validate(t, &json!("5")).is_ok() && validate(t, &json!("6")).is_err());
    assert_eq!((home("net.tcp_ecn_option"), home("kernel.watchdog_cpumask")), ("network", "kernel"));
}
#[test]
fn a_device_narrows_the_range_and_is_named() {
    let dir = Fixture::new("limits");
    let cap = dir.put("cooling/cur_state", "0");
    dir.put("cooling/max_state", "4");
    assert_eq!(limits(find("pci.link_cap1").unwrap(), std::slice::from_ref(&cap)).map(|l| (l.max, l.by)), Some((4, "driver")));
    assert_eq!(check(find("pci.link_cap1").unwrap(), &json!("5"), &[cap]).unwrap_err().limit, Some((Some(0), Some(4))));
    // Without a scheduler the drive's queue is the limit; the same request may set one, so it is not held against the value.
    let queue = dir.put("nvme0n1/queue/nr_requests", "1023");
    dir.put("nvme0n1/mq/0/nr_tags", "1023");
    dir.put("nvme0n1/queue/scheduler", "[none] mq-deadline");
    let t = find("blk.nr_requests").unwrap();
    assert_eq!(limits(t, std::slice::from_ref(&queue)).map(|l| (l.max, l.by)), Some((1023, "blk.scheduler")));
    assert!(check(t, &json!("2048"), std::slice::from_ref(&queue)).is_ok());
    let late = check_device_limit(t, &queue, "2048").unwrap_err();
    assert_eq!((late.code, late.by.as_deref()), (Code::OutOfRange, Some("blk.scheduler")));
    dir.put("nvme0n1/queue/scheduler", "none [mq-deadline]");
    assert_eq!(limits(t, &[queue]).map(|l| l.by), Some("centurion"));
    assert_eq!(limits(find("cpu.smt").unwrap(), &[]), None);
    assert_eq!(limits(find("vm.swappiness").unwrap(), &[]), Some(Limits { min: 0, max: 200, by: "centurion" }));
}
#[test]
fn reading_back_tells_rounding_from_a_lost_value() {
    let of = |key: &str, asked: &str, live: &str| outcome(find(key).unwrap(), asked, live).map(|r| r.code);
    assert_eq!(of("vm.swappiness", "33", "33"), None);
    assert_eq!(of("vm.swappiness", "33", "60"), Some(Code::NotKept));
    assert_eq!(of("fs.pipe_max_size", "100000", "131072"), Some(Code::Rounded));
    assert_eq!(of("fs.pipe_max_size", "100000", "262144"), Some(Code::NotKept));
    assert_eq!(of("vm.nr_hugepages", "512", "300"), Some(Code::AllocatedLess));
    assert_eq!(of("vm.nr_hugepages", "512", "600"), Some(Code::NotKept));
    assert_eq!(of("nvme.temp_warn_c", "80000", "79850"), None);
}
#[test]
fn a_full_describe_carries_the_rules_and_the_light_one_does_not() {
    let rows = |light: bool| describe_with(light)["tunables"].as_array().unwrap().clone();
    let full = rows(false);
    for row in &full {
        let key = row["key"].as_str().unwrap();
        let t = find(key).unwrap();
        assert_eq!(row["risk"], tunerisk::risk(key) as u8, "{key}");
        assert_eq!(row["caution"], row["risk"].as_u64().unwrap() >= 2, "{key}");
        assert_eq!(row.get("risk_why").is_some(), row["caution"] == true, "{key}");
        assert_eq!(row.get("limits").is_some(), matches!(t.kind, Kind::Int { .. }), "{key}");
        assert!(row["available"] == true || row["unavailable"]["code"].is_string(), "{key}");
    }
    let of = |key: &str| full.iter().find(|r| r["key"] == key).unwrap();
    assert_eq!(of("fs.pipe_max_size")["step"], "pow2");
    assert_eq!(of("kernel.sched_rt_runtime_us")["pairs"], json!([{"key": "kernel.sched_rt_period_us", "rel": "<="}]));
    assert_eq!((&of("vm.dirty_bytes")["unit"], &of("vm.dirty_bytes")["pairs"][0]["rel"]), (&json!("B"), &json!(">")));
    for row in rows(true) {
        for name in ["risk", "risk_why", "risk_when", "unit", "step", "limits", "pairs", "options_off", "unavailable", "confirmed", "suspect"] {
            assert!(row.get(name).is_none(), "{} {name}", row["key"]);
        }
    }
}
#[test]
fn a_stretch_of_reads_finds_the_same_files() {
    // The interrupts and what sleeps or wakes come and go on a running machine.
    for t in TUNABLES.iter().filter(|t| !is_irq(t) && !slow_to_read(t)) {
        let alone = files(t);
        let _pass = read_pass();
        assert_eq!((files(t), files(t)), (alone.clone(), alone), "{}", t.key);
    }
    for link in ["/sys/class/net/lo", "/sys/class/net/lo/mtu", "/sys/class/net/lo/no-such-file", "/sys/class/../../etc/hostname", "/etc/hostname", "/sys", "/"] {
        let alone = canonical_in_sysfs(Path::new(link));
        let _pass = read_pass();
        assert_eq!(canonical_in_sysfs(Path::new(link)), alone, "{link}");
    }
}

#[test]
fn a_write_ends_the_stretch_of_reads() {
    let known = || RESOLVED.with(|r| r.borrow().as_ref().map(|r| r.files.len()));
    let swappiness = find("vm.swappiness").unwrap();
    let outer = read_pass();
    files(swappiness);
    { let _inner = read_pass(); assert_eq!(known(), Some(1), "an inner one shares what is known"); }
    assert_eq!(known(), Some(1), "and leaves it");
    assert!(write_checked(Path::new("/etc/hostname"), "x").is_err());
    assert_eq!(known(), None);
    files(swappiness);
    assert_eq!(known(), None, "nothing is kept after it");
    { let _next = read_pass(); assert_eq!(known(), Some(0)); }
    drop(outer);
    let _pass = read_pass();
    files(swappiness);
    assert!(try_write_scoped_storage(find("blk.scheduler").unwrap(), Path::new("/etc/hostname"), "none", &json!({})).is_err());
    assert_eq!(known(), None, "the identity of a drive is never taken from it");
}

#[test]
fn choices_the_kernel_does_not_take_are_named() {
    let offered = |v: &[&str]| v.iter().map(|s| ((*s).to_owned(), (*s).to_owned())).collect::<Vec<_>>();
    assert_eq!(options_off(find("sched.preempt").unwrap(), &offered(&["full", "lazy"])), ["none", "voluntary"]);
    assert!(options_off(find("cpu.governor").unwrap(), &offered(&["performance"])).is_empty());
}

#[test]
fn the_tick_rate_comes_from_the_coarse_clock() {
    for (ns, hz) in [(10_000_000, Some(100)), (4_000_000, Some(250)), (3_333_333, Some(300)), (1_000_000, Some(1000)), (1, None), (0, None)] {
        assert_eq!(hz_from_tick_ns(ns), hz);
    }
}
#[test]
fn values_below_the_kernels_own_limits_are_refused_before_writing() {
    for (key, low, first) in [("net.mem_pcpu_rsv", 255, 256), ("net.wmem_max", 4607, 4608)] {
        let t = find(key).unwrap();
        assert!(validate(t, &json!(low)).is_err() && validate(t, &json!(first)).is_ok(), "{key}");
    }
    let lists = find("vm.percpu_pagelist_high_fraction").unwrap();
    for n in 1..8 { assert!(validate(lists, &json!(n)).is_err(), "{n}"); }
    for n in [0, 8, 1000] { assert!(validate(lists, &json!(n)).is_ok(), "{n}"); }
    let budget = |n: i64, hz: Option<u32>| check_kernel_range("net.netdev_budget_usecs", n, 100_000, hz).is_ok();
    for (hz, min) in [(250, 8000), (300, 6666), (1000, 2000)] {
        assert!(budget(min, Some(hz)) && !budget(min - 1, Some(hz)), "{hz}");
    }
    assert!(budget(100, None));  // unknown tick rate: the kernel decides
}
#[test]
fn the_kernels_own_rounding_is_no_failure_and_a_step_further_is() {
    let kept = |key: &str, want: i64, hz: u32| kernel_rounds_to(key, want, Some(hz)).unwrap_or(want);
    assert_eq!((kept("fs.pipe_max_size", 100_000, 250), kept("fs.pipe_max_size", 131_072, 250), kept("fs.pipe_max_size", 131_073, 250)), (131_072, 131_072, 262_144));
    assert_eq!((kept("mm.fault_around_bytes", 100_000, 250), kept("mm.fault_around_bytes", 65_536, 250)), (65_536, 65_536));
    for key in ["blk.io_timeout_ms", "blk.dl_read_expire_ms", "blk.dl_write_expire_ms", "disk.sata_ramp_up_ms"] {
        assert_eq!([(501, 100), (501, 250), (500, 300), (501, 300), (501, 1000)].map(|(ms, hz)| kept(key, ms, hz)), [510, 504, 500, 504, 501], "{key}");
    }
    for key in ["kernel.rcu_first_fqs", "kernel.rcu_next_fqs"] { assert_eq!((kept(key, 900, 300), kept(key, 299, 300)), (300, 299)); }
    assert_eq!((kept("cpu.uncore_max_khz", 4_250_000, 250), kept("cpu.uncore_min_khz", 800_000, 250)), (4_200_000, 800_000));
    // No rule for a row, no difference allowed; a shortage of memory is no rounding.
    for key in ["vm.swappiness", "vm.nr_hugepages", "vm.nr_hugepages_1g"] { assert_eq!(kernel_rounds_to(key, 101, Some(250)), None); }
    let same = |key: &str, live: i64, want: i64| same_value(find(key).unwrap(), &live.to_string(), &want.to_string());
    assert!(same("fs.pipe_max_size", 131_072, 100_000));
    assert!(!same("fs.pipe_max_size", 262_144, 100_000) && !same("fs.pipe_max_size", 65_536, 100_000));
    assert!(same("mm.fault_around_bytes", 65_536, 100_000));
    assert!(!same("mm.fault_around_bytes", 131_072, 100_000) && !same("mm.fault_around_bytes", 32_768, 100_000));
    assert!(same("cpu.uncore_max_khz", 4_200_000, 4_250_000));
    assert!(!same("cpu.uncore_max_khz", 4_300_000, 4_250_000) && !same("cpu.uncore_max_khz", 4_100_000, 4_250_000));
    assert!(!same("vm.nr_hugepages", 100, 101));
    if let Some(hz) = kernel_hz() {
        let shown = ms_in_ticks(501, i64::from(hz));
        let step = 1000 / i64::from(hz) + 1;
        assert!(same("blk.io_timeout_ms", shown, 501) && !same("blk.io_timeout_ms", shown + step, 501) && !same("blk.io_timeout_ms", shown - step, 501));
        assert!(same("kernel.rcu_first_fqs", i64::from(hz), i64::from(hz) + 1) && !same("kernel.rcu_first_fqs", i64::from(hz) - 1, i64::from(hz) + 1));
    }
}
#[test]
fn a_disk_says_what_it_can_take_before_it_is_written() {
    let dir = Fixture::new("limits");
    let queue = |disk: &str, hw: &str| {
        dir.put(&format!("{disk}/queue/max_hw_sectors_kb"), hw);
        dir.put(&format!("{disk}/queue/logical_block_size"), "512");
        dir.put(&format!("{disk}/queue/max_sectors_kb"), "128")
    };
    let (stick, drive) = (queue("sda", "120"), queue("sdb", "4096"));
    let size = find("blk.max_sectors_kb").unwrap();
    let both = vec![stick.clone(), drive.clone()];
    assert_eq!(row_ceiling(size, &both), Some(4096));
    // Too much for every disk: nothing is planned. For one disk: only that one refuses.
    assert!(plan_with(size, "4097", both.clone()).is_err());
    assert_eq!(plan_with(size, "512", both).unwrap().len(), 2);
    assert!(check_device_limit(size, &stick, "512").is_err() && check_device_limit(size, &drive, "512").is_ok());

    dir.put("sda/mq/0/nr_tags", "32");
    dir.put("sda/queue/scheduler", "[none] mq-deadline bfq");
    let depth_file = dir.put("sda/queue/nr_requests", "32");
    for key in ["blk.nr_requests", "blk.nvme1.nr_requests"] {
        let depth = find(key).unwrap();
        dir.put("sda/queue/scheduler", "[none] mq-deadline bfq");
        assert!(check_device_limit(depth, &depth_file, "32").is_ok() && check_device_limit(depth, &depth_file, "33").is_err());
        // A scheduler has a queue of its own; another row can set it in the same preset, so the plan never refuses.
        dir.put("sda/queue/scheduler", "none [mq-deadline] bfq");
        assert!(check_device_limit(depth, &depth_file, "256").is_ok());
    }
    assert!(plan_with(find("blk.nr_requests").unwrap(), "256", vec![depth_file]).is_ok());

    dir.put("host3/scsi_host/host3/can_queue", "31");
    let sata = dir.put("host3/target3:0:0/3:0:0:0/queue_depth", "31");
    let depth = find("disk.sata_queue_depth").unwrap();
    assert_eq!(row_ceiling(depth, std::slice::from_ref(&sata)), Some(31));
    assert!(plan_with(depth, "32", vec![sata.clone()]).is_err() && plan_with(depth, "31", vec![sata]).is_ok());

    let cpus = i64::try_from(possible_cpus().len()).unwrap();
    for key in ["nvme.poll_queues", "nvme.write_queues"] {
        let t = find(key).unwrap();
        let file = vec![PathBuf::from("/fixture")];
        assert!(plan_with(t, &cpus.to_string(), file.clone()).is_ok());
        if cpus > 0 { assert!(plan_with(t, &(cpus + 1).to_string(), file).is_err(), "{key}"); }
    }
}
#[test]
fn a_choice_is_offered_only_where_every_policy_takes_it() {
    let dir = Fixture::new("governors");
    let policy = |n: usize, list: &str| {
        dir.put(&format!("policy{n}/scaling_available_governors"), list);
        dir.put(&format!("policy{n}/scaling_governor"), "powersave")
    };
    let (a, b) = (policy(0, "performance powersave"), policy(1, "ondemand powersave"));
    assert_eq!(common_list(&[a.clone(), b.clone()], "scaling_available_governors"), ["powersave"]);
    assert_eq!(common_list(std::slice::from_ref(&a), "scaling_available_governors"), ["performance", "powersave"]);
    std::fs::remove_file(b.with_file_name("scaling_available_governors")).unwrap();
    assert!(common_list(&[a, b], "scaling_available_governors").is_empty());
}
#[test]
fn preemption_offers_what_the_kernel_lists() {
    let Options::BracketedOr(known) = find("sched.preempt").unwrap().options else { panic!() };
    assert_eq!(listed_or(Some("(full) lazy"), known), ["full", "lazy"]);
    assert_eq!(listed_or(Some("none voluntary (full)"), known), ["none", "voluntary", "full"]);
    assert_eq!(listed_or(None, known), known);
    assert_eq!(listed_or(Some(""), known), known);
    let mut row = json!({"options": [{"value": "full"}, {"value": "lazy"}], "effects": crate::effects::of("sched.preempt").unwrap().to_json()});
    assert!(row["effects"]["moves"].as_array().unwrap().iter().any(|m| m["to"] == "voluntary"));
    keep_offered_moves(&mut row);
    assert_eq!(row["effects"]["moves"].as_array().unwrap().iter().map(|m| m["to"].as_str().unwrap()).collect::<Vec<_>>(), ["full"]);
}
#[test]
fn switches_keep_their_saved_zero_and_one() {
    for key in ["thp.khugepaged_defrag", "kernel.split_lock_mitigate", "kernel.watchdog", "kernel.nmi_watchdog", "kernel.timer_migration",
                "kernel.sched_autogroup", "kernel.sched_bore", "net.tcp_slow_start_after_idle", "net.napi_threaded"] {
        let t = find(key).unwrap();
        assert_eq!(t.kind, Kind::Bool, "{key}");
        for v in ["0", "1"] {
            assert_eq!(validate(t, &json!(v)).as_deref(), Ok(v));
            assert_eq!(validate(t, &json!(v.parse::<i64>().unwrap())).as_deref(), Ok(v));
        }
        assert!(validate(t, &json!(2)).is_err());
    }
}
include!("../../tests/common/optimizetab.rs");

/// The built-in presets are written by hand in the GUI: every value has to be one the row takes.
#[test]
fn built_in_presets_hold_only_values_their_rows_take() {
    let gui = optimizetab_source();
    let table = gui.split_once("static const Builtin BUILTINS[] = {").unwrap().1.split_once("\n};").unwrap().0;
    let presets: Vec<Value> = table.split("R\"(").skip(1).map(|p| serde_json::from_str(p.split_once(")\"").unwrap().0).unwrap()).collect();
    assert!(presets.len() >= 11, "{}", presets.len());
    for (key, v) in presets.iter().flat_map(|p| p["values"].as_object().unwrap()) {
        let t = find(key).unwrap_or_else(|| panic!("{key}: no such row"));
        match (t.kind, t.options) {
            // Linux 7 on x86.
            (_, Options::BracketedOr(known)) => assert!(listed_or(Some("(full) lazy"), known).iter().any(|o| v == o), "{key} {v}"),
            // The other lists are read from the running kernel or need the hardware.
            (Kind::Choice, o) if !matches!(o, Options::Fixed(_)) => {}
            _ => assert!(validate(t, v).is_ok(), "{key} {v}: {:?}", validate(t, v)),
        }
    }
}
#[test]
fn normal_rcu_waits_shadow_expedited_ones() {
    let m = |v: Value| v.as_object().unwrap().clone();
    assert_eq!(shadowed(&m(json!({"kernel.rcu_normal": "1", "kernel.rcu_expedited": "1"}))), [("kernel.rcu_expedited", "kernel.rcu_normal")]);
    assert!(shadowed(&m(json!({"kernel.rcu_normal": "0", "kernel.rcu_expedited": "1"}))).is_empty());
    assert_eq!(TUNABLES.len(), 594);
}
#[test]
fn column_and_nvme_rows_change_only_their_number() {
    assert_eq!(with_column("4096\t131072\t6291456", 2, "16777216").unwrap(), "4096 131072 16777216");
    assert_eq!(with_column("256 256 32 0 0", 1, "64").unwrap(), "256 64 32 0 0");
    assert!(with_column("4096", 2, "1").is_none());
    let col = find("net.tcp_rmem_max").unwrap();
    assert!(same_value(col, "4096\t131072\t6291456", "4096 131072 6291456"));
    assert!(!same_value(col, "4096\t131072\t6291456", "4096 131072 6291457"));
    let warn = find("nvme.temp_warn_c").unwrap();
    assert!(same_value(warn, "79850", "80000") && !same_value(warn, "79850", "81000"));

    let root = std::env::temp_dir().join(format!("centurion-newrows-{}", std::process::id()));
    let write = |rel: &str, v: &str| {
        let f = root.join(rel);
        std::fs::create_dir_all(f.parent().unwrap()).unwrap();
        std::fs::write(&f, v).unwrap();
        f
    };
    let rw = write("nvme/nvme0/hwmon3/temp1_max", "79850");
    let ro = write("nvme/nvme1/hwmon4/temp1_max", "79850");
    write("nvme/nvme-subsys0/hwmon5/temp1_max", "79850");
    std::fs::set_permissions(&ro, std::os::unix::fs::PermissionsExt::from_mode(0o444)).unwrap();
    assert_eq!(nvme_temp_warn_files(&root.join("nvme")), [rw]);

    let q = write("queue/discard_max_bytes", "2199023255040");
    assert!(check_discard(&q, 0).is_err(), "no hardware limit to compare with");
    write("queue/discard_max_hw_bytes", "134217728");
    write("queue/discard_granularity", "4096");
    for (bytes, ok) in [(0, true), (67_108_864, true), (134_217_728, true), (134_221_824, false), (67_108_865, false)] {
        assert_eq!(check_discard(&q, bytes).is_ok(), ok, "{bytes}");
    }

    for f in ["net/wlan0/device/x", "net/wlan0/queues/rx-0/rps_flow_cnt", "net/wlan0/queues/tx-0/rps_flow_cnt", "net/lo/queues/rx-0/rps_flow_cnt"] { write(f, "0"); }
    assert_eq!(nic_queue_attrs(&root.join("net"), "rps_flow_cnt"), [root.join("net/wlan0/queues/rx-0/rps_flow_cnt")]);
    std::fs::remove_dir_all(&root).unwrap();
}
#[test]
fn same_values() {
    let wq = find("wq.cpumask").unwrap();
    assert!(same_value(wq, "0000ff00", "ff00"));
    let irq = find("irq.affinity").unwrap();
    assert!(same_value(irq, "0-3", "0,1,2,3"));
    let b = find("kernel.sched_schedstats").unwrap();
    assert!(same_value(b, "Y", "1") && !same_value(b, "Y", "N"));
    assert!(same_value(b, "true", "1") && !same_value(b, "true", "false"));
}
#[test]
fn forked_writer() {
    let dir = std::env::temp_dir().join(format!("centurion-x3d-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let path = dir.join("attribute");
    let lock = lock_firmware_writer(&dir.join("lock")).unwrap();
    std::fs::write(&path, b"").unwrap();
    forked_firmware_write(&path, b"cache", None, &lock).unwrap();
    assert_eq!(std::fs::read(&path).unwrap(), b"cache");
    std::fs::remove_file(&path).unwrap();
    assert_eq!(forked_firmware_write(&path, b"x", None, &lock).unwrap_err().kind(),
        std::io::ErrorKind::NotFound);

    let mut expected = [0x34; 32];
    std::fs::write(&path, expected).unwrap();
    forked_firmware_write(&path, &[0x20], Some(PCI_LATENCY_OFFSET as libc::off_t), &lock).unwrap();
    expected[PCI_LATENCY_OFFSET as usize] = 0x20;
    assert_eq!(std::fs::read(&path).unwrap(), expected);
    std::fs::remove_dir_all(dir).unwrap();
}
#[test]
fn write_guard() {
    assert!(write_checked(Path::new("/proc/sys/kernel/core_pattern"), "x").is_err());
    assert!(write_checked(Path::new("/etc/passwd"), "x").is_err());
    assert!(write_checked(Path::new("/proc/irq/../sys/kernel/core_pattern"), "x").is_err());
    assert!(is_irq_file(Path::new("/proc/irq/42/smp_affinity_list")));
    assert!(!is_irq_file(Path::new("/proc/irq/default_smp_affinity")));
    assert!(!is_irq_file(Path::new("/proc/irq/1/../2/smp_affinity_list")));
}

#[test]
fn command_result_does_not_wait_for_a_descendants_pipe() {
    let started = std::time::Instant::now();
    let output = run_tool(Path::new("/bin/sh"), &["-c", "sleep 5 & printf ready"], std::time::Duration::from_secs(2));
    assert_eq!(output, Some((true, "ready".to_owned())));
    assert!(started.elapsed() < std::time::Duration::from_secs(4));
}

#[test]
fn stalled_writer_keeps_no_high_descriptor() {
    // Isolate descriptor allocation and fork inheritance from parallel tests.
    const CHILD: &str = "CENTURION_FD_ISOLATED_TEST";
    if std::env::var_os(CHILD).is_none() {
        let status = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "tune::tests::stalled_writer_keeps_no_high_descriptor", "--nocapture"])
            .env(CHILD, "1")
            .status().unwrap();
        assert!(status.success());
        return;
    }
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
    // This process is private: raise the soft descriptor limit as far as the hard limit allows.
    // Below 5001 even the hard limit cannot hold a descriptor above the old 4096 close loop,
    // so the property cannot be exercised here; say so instead of failing on the environment.
    let mut lim = libc::rlimit { rlim_cur: 0, rlim_max: 0 };
    assert_eq!(unsafe { libc::getrlimit(libc::RLIMIT_NOFILE, &mut lim) }, 0);
    if lim.rlim_max < 5001 {
        eprintln!("SKIPPED: RLIMIT_NOFILE hard limit {} < 5001; high-descriptor case not testable", lim.rlim_max);
        return;
    }
    lim.rlim_cur = lim.rlim_cur.max(5100.min(lim.rlim_max));
    assert_eq!(unsafe { libc::setrlimit(libc::RLIMIT_NOFILE, &lim) }, 0);
    let dir = std::env::temp_dir().join(format!("centurion-fd-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let fifo = dir.join("config");
    let c = std::ffi::CString::new(fifo.to_str().unwrap()).unwrap();
    assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o600) }, 0);
    let mut p = [0i32; 2];
    assert_eq!(unsafe { libc::pipe2(p.as_mut_ptr(), libc::O_CLOEXEC | libc::O_NONBLOCK) }, 0);
    let reader = unsafe { OwnedFd::from_raw_fd(p[0]) };
    let writer_end = unsafe { OwnedFd::from_raw_fd(p[1]) };
    let high = unsafe { libc::fcntl(writer_end.as_raw_fd(), libc::F_DUPFD_CLOEXEC, 5000) };
    assert!(high >= 5000, "test requires RLIMIT_NOFILE above 5000");
    let high = unsafe { OwnedFd::from_raw_fd(high) };
    drop(writer_end);
    let guard = lock_firmware_writer(&dir.join("lock")).unwrap();
    // A private subprocess has no competing forks. Observe the actual
    // firmware child via procfs before releasing the parent's pipe end.
    let (tx, rx) = std::sync::mpsc::channel();
    let writer = std::thread::spawn(move || {
        tx.send(unsafe { libc::syscall(libc::SYS_gettid) }).unwrap();
        forked_firmware_write(&fifo, b"x", None, &guard).err().map(|e| e.kind())
    });
    let tid = rx.recv().unwrap();
    let task = format!("/proc/self/task/{tid}/children");
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(2);
    loop {
        // /proc/<pid>/task/<tid>/children needs CONFIG_PROC_CHILDREN; without it, give the fork time instead.
        let Ok(children) = std::fs::read_to_string(&task) else {
            std::thread::sleep(std::time::Duration::from_millis(300));
            break;
        };
        if children.split_whitespace().next().is_some() { break; }
        assert!(std::time::Instant::now() < deadline, "firmware child did not start");
        std::thread::yield_now();
    }
    drop(high);
    let mut b = [0u8; 1];
    loop {
        let n = unsafe { libc::read(reader.as_raw_fd(), b.as_mut_ptr().cast(), 1) };
        if n == 0 { break; }
        assert_eq!(n, -1);
        assert_eq!(std::io::Error::last_os_error().kind(), std::io::ErrorKind::WouldBlock);
        assert!(std::time::Instant::now() < deadline, "stalled child retained the pipe");
        std::thread::sleep(std::time::Duration::from_millis(5));
    }
    assert_eq!(writer.join().unwrap(), Some(std::io::ErrorKind::TimedOut));
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn failed_descriptor_isolation_writes_nothing() {
    let dir = std::env::temp_dir().join(format!("centurion-iso-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let target = dir.join("attr");
    std::fs::write(&target, b"old").unwrap();
    let guard = lock_firmware_writer(&dir.join("lock")).unwrap();
    TEST_FAIL_ISOLATION.with(|f| f.set(true));
    let err = forked_firmware_write(&target, b"new", None, &guard).unwrap_err();
    TEST_FAIL_ISOLATION.with(|f| f.set(false));
    assert_eq!(err.raw_os_error(), Some(libc::EIO));
    assert_eq!(std::fs::read(&target).unwrap(), b"old", "write happened despite failed isolation");
    // Control: without the injected failure the same call succeeds (lock fd may be any number, incl. 0).
    forked_firmware_write(&target, b"new", None, &guard).unwrap();
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn the_async_depth_is_moot_only_without_a_disk_scheduler() {
    let dir = std::env::temp_dir().join(format!("centurion-moot-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let (depth, other) = (find("blk.async_depth").unwrap(), find("blk.nr_requests").unwrap());
    for (scheduler, moot) in [("[none] mq-deadline kyber bfq", true), ("none", true), ("none [mq-deadline] kyber", false)] {
        std::fs::write(dir.join("scheduler"), scheduler).unwrap();
        assert_eq!(restore_moot(depth, &dir.join("async_depth")), moot, "{scheduler}");
        assert!(!restore_moot(other, &dir.join("nr_requests")));
    }
    std::fs::remove_dir_all(&dir).unwrap();
    assert!(!restore_moot(depth, &dir.join("async_depth")));  // unknown is not moot
    assert!(["blk.async_depth", "blk.write_cache", "blk.io_timeout_ms"].iter().all(|k| crate::calib::excluded(k)));
}

#[test]
fn a_target_is_gone_only_if_its_value_cannot_come_back() {
    let gone = |p: &str| target_gone(Path::new(p));
    for p in ["/proc/irq/9999999/smp_affinity_list", "/sys/fs/ext4/zz9/mb_stream_req", "/sys/fs/f2fs/zz9/cp_interval",
              "/sys/fs/btrfs/zz9/allocation/data/bg_reclaim_threshold", "/sys/devices/virtual/bdi/999:9/max_ratio",
              "/sys/devices/pci9999:00/zz9/host8/block/sdz/queue/nr_requests", "/sys/devices/pci9999:00/zz9/usb9/9-1/power/control",
              "/sys/devices/pci9999:00/zz9/net/eth9/queues/rx-0/rps_cpus", "/sys/devices/virtual/block/zram99/mem_limit",
              "/sys/devices/virtual/block/zz9/queue/iosched/read_expire", "/sys/devices/system/cpu/cpufreq/ondemand/zz9",
              "/sys/devices/system/cpu/cpufreq/policy9999/conservative/zz9"] { assert!(gone(p), "{p}"); }
    for p in ["/sys/devices/system/cpu/cpu9999/cpuidle/state1/disable", "/sys/devices/system/cpu/cpufreq/policy9999/scaling_max_freq",
              "/sys/devices/system/cpu/cpufreq/schedutil/zz9", "/sys/kernel/debug/zz9/features", "/sys/class/net/zz9/tx_queue_len",
              "/sys/devices/virtual/thermal/cooling_device9999/cur_state", "/sys/devices/virtual/powercap/zz9/constraint_0_power_limit_uw",
              "/sys/module/zz9/parameters/x", "/proc/irq/default_smp_affinity", "/proc/irq/zz9"] { assert!(!gone(p), "{p}"); }
    assert!(left_with_choice(Path::new("/sys/devices/system/cpu/cpufreq/schedutil/zz9")));
    assert!(!left_with_choice(Path::new("/sys/devices/virtual/block/zz9/queue/nr_requests")));
}

#[test]
fn timed_out_pci_writer_releases_lock_on_exit() {
    let dir = std::env::temp_dir().join(format!("centurion-pci-lock-{}", std::process::id()));
    std::fs::create_dir(&dir).unwrap();
    let (lock, fifo) = (dir.join("lock"), dir.join("config"));
    let path = std::ffi::CString::new(fifo.to_str().unwrap()).unwrap();
    assert_eq!(unsafe { libc::mkfifo(path.as_ptr(), 0o600) }, 0);

    let guard = lock_firmware_writer(&lock).unwrap();
    // With no reader, open blocks in the child until the deadline.
    let result = forked_firmware_write(&fifo, &[0x20], Some(PCI_LATENCY_OFFSET as libc::off_t), &guard);
    assert_eq!(result.unwrap_err().kind(), std::io::ErrorKind::TimedOut);
    drop(guard);
    assert!(lock_firmware_writer(&lock).is_ok(), "exited child still holds the lock");
    std::fs::remove_dir_all(dir).unwrap();
}

#[test]
fn root_only_rows_are_read_from_roots_copy() {
    for k in ["mm.damon_reclaim", "mm.damon_lru_sort", "gpu.vblank_off_ms"] {
        let t = find(k).unwrap();
        assert!(t.root_only && !t.debugfs && needs_root(t), "{k}");
    }
    assert_eq!(TUNABLES.iter().filter(|t| t.root_only).count(), 13);
    let copy = json!({"sched.llc_epoch_period": "3", "sched.feat_ni_random": "1", "sched.preempt": null});
    let copy = copy.as_object().unwrap();
    assert_eq!(copied(copy, "sched.llc_epoch_period").as_deref(), Some("3"));
    assert_eq!(copied(copy, "sched.feat_ni_random").as_deref(), Some("1"));
    assert_eq!(copied(copy, "sched.preempt"), None);        // there, but root could not read it
    assert_eq!(copied(copy, "sched.base_slice_ns"), None);  // not on that kernel
}

