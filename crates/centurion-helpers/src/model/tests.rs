use super::*;

#[test]
fn local_sensitivity_missing_objective_and_protected_pool_fall_back() {
    let fs = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"])];
    let mut rng = Rng::new(9);
    let mut d = design(&fs, 24, &mut rng, &Mix::lean(), &[]);
    for _ in 0..8 { d.push(Vec::new()); }
    let rows = rows_of(&d, |_| 0.0, &mut rng, 0.02);
    let m = PhaseSet::build(fs, rows).unwrap().fit([1.0, 0.0, 0.0, 0.0]).unwrap();
    assert!(!m.local_sensitivity_negligible(&vec![c("vm.a", "1")], &vec![], 0.03));
    assert!(!m.local_sensitivity_negligible(&vec![c("vm.a", "9")], &vec![], 0.03));
    let j = joint_of(m);
    let p = Problem::new(&j, vec!["vm.a".into(), "vm.b".into()],
        vec![vec![("0".into(), 0.0), ("1".into(), 0.0)]; 2], vec![], RISK_Z, 0.03, vec![]);
    let sel = vec![1, 0];
    let targets = p.targets(&sel, 0.03);
    let (mut a, mut b) = (Rng::new(31), Rng::new(31));
    let mut protected = BTreeSet::new();
    let ordinary = p.pool(&sel, &targets, 40, &mut a);
    let tagged = p.pool_protected(&sel, &targets, 40, &mut b, &mut protected);
    assert_eq!(tagged, ordinary);
    assert!(protected.contains(&p.cfg(&sel)));
    assert!(protected.iter().all(|c| tagged.contains(c)));
    assert_eq!(a.below(1000), b.below(1000));
}

#[test]
fn local_sensitivity_bound_needs_tight_identified_contrasts() {
    assert!(local_sensitivity_bound(0.0, 0.000001, 0.01, 0.02));
    assert!(local_sensitivity_bound(-0.002, 0.000001, 0.01, 0.02));
    assert!(!local_sensitivity_bound(0.0, 0.000001, 0.0000011, 0.02), "prior-dominated");
    assert!(!local_sensitivity_bound(0.0, 0.001, 0.01, 0.02), "wide interval");
    assert!(!local_sensitivity_bound(0.05, 0.000001, 0.01, 0.02), "strong effect");
    assert!(!local_sensitivity_bound(-0.05, 0.000001, 0.01, 0.02), "strong negative effect");
    assert!(!local_sensitivity_bound(0.0, 0.0, 0.01, 0.02), "degenerate variance");
    assert!(!local_sensitivity_bound(f64::NAN, 0.000001, 0.01, 0.02));
}

#[test]
fn seen_contrast_requires_information_and_keeps_the_calibrated_scale() {
    assert!(matches!(seen_contrast(0.0, 0.0, 0.0), SeenContrast::Unmodelled));
    assert!(matches!(seen_contrast(1.0, 4.0, 3.5), SeenContrast::Insufficient));
    assert!(matches!(seen_contrast(1.0, 4.0, f64::NAN), SeenContrast::Insufficient));
    let SeenContrast::Score(score) = seen_contrast(3.0, 4.0, 3.0) else { panic!("enough information") };
    let SeenContrast::Score(wide) = seen_contrast(3.0, 16.0, 12.0) else { panic!("same information") };
    assert!((score - 3.0 / 0.75_f64.sqrt()).abs() < 1e-12);
    assert!((wide - score / 2.0).abs() < 1e-12);
}

#[test]
fn optimism_requires_independent_consistent_errors_and_is_bounded() {
    assert!(optimism_penalty(&[2.0; 5]).is_none());
    assert!(optimism_penalty(&[-2.0; 20]).is_none());
    assert!(optimism_penalty(&[-1.0, 1.0, -1.0, 1.0, -1.0, 1.0]).is_none());
    assert!(optimism_penalty(&[0.0, 0.0, 0.0, 0.0, 0.0, 1000.0]).is_none());
    assert!(optimism_penalty(&[1.0, 1.0, f64::NAN, 1.0, 1.0, 1.0]).is_none());
    assert_eq!(optimism_penalty(&[2.0; 20]), Some(0.50));
    assert!((optimism_penalty(&[0.6; 6]).unwrap() - 0.3).abs() < 1e-12);
}

#[test]
fn optimism_prune_is_one_way_and_protects_strong_or_exempt_choices() {
    let fs = vec![fac("vm.a", "0", &["1"])];
    let mut rng = Rng::new(14);
    let mut d = design(&fs, 28, &mut rng, &Mix::lean(), &[]);
    for _ in 0..10 { d.push(Vec::new()); }
    let rows = rows_of(&d, |cf| if cf.is_empty() { 0.0 } else { 0.08 }, &mut rng, 0.02);
    let j = joint_of(PhaseSet::build(fs, rows).unwrap().fit([1.0, 0.0, 0.0, 0.0]).unwrap());
    let (mu, var) = j.eval_diff(&[c("vm.a", "1")], &[]);
    let sd = var.sqrt();
    assert!(sd > 0.0);
    // Controlled borderline net marginal: use candidate cost to place it at 1.1 SD.
    let mk = |z: f64| Problem::new(&j, vec!["vm.a".into()], vec![vec![("0".into(), 0.0), ("1".into(), z * sd - mu)]], vec![], RISK_Z, 0.55 * sd, vec![]);
    let p = mk(1.1);
    let mut sel = vec![1];
    assert!(p.prune(&mut sel, RISK_Z, p.margin).is_empty());
    assert!(p.prune_optimism(&mut sel, p.margin, |_, _| 0.0).is_empty());
    assert_eq!(sel, vec![1]);
    assert_eq!(p.prune_optimism(&mut sel, p.margin, |_, _| 0.5).len(), 1);
    assert_eq!(sel, vec![0]);
    let strong = mk(2.0);
    let mut sel = vec![1];
    assert!(strong.prune_optimism(&mut sel, 1.4 * sd, |_, _| 0.5).is_empty());
    assert_eq!(sel, vec![1]);
}

#[test]
fn cache_evicts_by_bytes_and_preserves_an_existing_entry() {
    let mut shard = CacheShard::default();
    let limit = 256;
    assert_eq!(shard.get_or_insert(vec![1], 1, 8, limit).copied(), Some(1));
    assert_eq!(shard.get_or_insert(vec![2], 2, 8, limit).copied(), Some(2));
    assert_eq!(shard.get_or_insert(vec![2], 20, 8, limit).copied(), Some(2));
    assert!(shard.get_or_insert(vec![0; limit], 0, 8, limit).is_none());
    assert_eq!(shard.get(&[1]), Some(&1));
    // This entry needs enough room to evict both old entries, even though there are only two.
    assert_eq!(shard.get_or_insert(vec![3; 16], 3, 8, limit).copied(), Some(3));
    assert!(shard.get(&[1]).is_none());
    assert!(shard.get(&[2]).is_none());
    assert!(shard.bytes <= limit);
    assert_eq!(shard.insertion_order.len(), 1);
}

#[test]
fn kernel_cache_reuses_exact_design_but_not_changed_session_or_temperature() {
    // All values are artificial; never touches hardware or privileged helpers.
    let s = Arc::new(Space::new(vec![Factor { key: "test.k".into(), reference: "0".into(), values: vec!["1".into()] }], None, 1));
    let x = s.parse(&[("test.k".into(), "1".into())], true).unwrap();
    let mut v = (0..6).map(|i| Obs { x: x.clone(), sess: i / 3, whole: i / 3, pos: i as f64 / 6.0, t: i as f64, w: 1.0, y: 0.0, tc: 0.0, budget: 0.0, lim: 0.0 }).collect::<Vec<_>>();
    // The cache itself is opt-in and process-global (other tests may replace its entry), so the
    // test checks its key: what may hit it (a changed response) and what must miss (session, temperature).
    let key0 = kernel_shape(&v);
    let a = kernel_parts(&s, &v);
    v[0].y = 999.0;
    assert_eq!(kernel_shape(&v), key0, "a changed response reuses the kernels");
    let b = kernel_parts(&s, &v);
    assert_eq!(a.kn, b.kn, "response values never enter immutable kernels");
    v[0].sess += 1;
    assert_ne!(kernel_shape(&v), key0, "a changed session misses the cache");
    let c = kernel_parts(&s, &v);
    assert_ne!(a.kn, c.kn, "session offset enters nuisance kernel");
    v[0].sess -= 1;
    v[0].tc = 3.0;
    assert_ne!(kernel_shape(&v), key0, "a changed start temperature misses the cache");
    assert!(kernel_parts(&s, &v).temp && !a.temp);
}
#[test]
fn kernel_cache_hits_only_the_same_space_and_shape() {
    let space = || Arc::new(Space::new(vec![Factor { key: "test.k".into(), reference: "0".into(), values: vec!["1".into(), "2".into()] }], None, 1));
    let s = space();
    let x1 = s.parse(&[("test.k".into(), "1".into())], true).unwrap();
    let x2 = s.parse(&[("test.k".into(), "2".into())], true).unwrap();
    let v: Vec<Obs> = (0..8).map(|i| Obs { x: x1.clone(), sess: i / 4, whole: i / 4, pos: i as f64 / 8.0, t: i as f64, w: 1.0, y: i as f64, tc: 0.0, budget: 0.0, lim: 0.0 }).collect();
    // Flag off: nothing is kept.
    assert!(!Arc::ptr_eq(&kernel_parts_in(&s, &v, None), &kernel_parts_in(&s, &v, None)));
    let cache = std::sync::Mutex::new(None);
    let a = kernel_parts_in(&s, &v, Some(&cache));
    let mut same = v.clone();
    same[3].y = -1.0; same[3].w = 9.0;  // response and weight are not part of the kernels
    assert!(same_shape(&kernel_shape(&v), &same));
    assert!(Arc::ptr_eq(&a, &kernel_parts_in(&s, &same, Some(&cache))));
    let changes: [fn(&mut Obs, &PCfg); 6] = [|o, x2| o.x = x2.clone(), |o, _| o.sess += 1, |o, _| o.pos = -0.0,
                                             |o, _| o.t += 1e-9, |o, _| o.tc = 1.0, |o,_|o.budget=0.5];
    for (k, change) in changes.iter().enumerate() {
        let mut other = v.clone();
        change(&mut other[k], &x2);
        assert_eq!(same_shape(&kernel_shape(&v), &other), kernel_shape(&v) == kernel_shape(&other), "{k}");
        assert!(!same_shape(&kernel_shape(&v), &other), "{k}");
        let b = kernel_parts_in(&s, &other, Some(&cache));
        assert!(!Arc::ptr_eq(&a, &b), "{k}");
        assert!(Arc::ptr_eq(&b, &kernel_parts_in(&s, &other, Some(&cache))), "{k}");
        let back = kernel_parts_in(&s, &v, Some(&cache));  // one entry: the first design is computed again
        assert!(!Arc::ptr_eq(&b, &back) && back.kn == a.kn && back.ko == a.ko, "{k}");
    }
    assert!(!same_shape(&kernel_shape(&v), &v[..7]));
    // Two objectives at once: each gets the same kernels.
    let (p, q) = std::thread::scope(|t| {
        let h = t.spawn(|| kernel_parts_in(&s, &v, Some(&cache)));
        (kernel_parts_in(&s, &v, Some(&cache)), h.join().unwrap())
    });
    assert_eq!((&p.kn, &p.ko, &p.kc), (&q.kn, &q.ko, &q.kc));
    // A new phase: the old Space is gone, its entry with it; kernels still held stay valid.
    let held = kernel_parts_in(&s, &v, Some(&cache));
    let kept = held.kn.clone();
    let old = Arc::downgrade(&held);
    drop((a, p, q, s));
    let s2 = space();
    let x = s2.parse(&[("test.k".into(), "1".into())], true).unwrap();
    let w: Vec<Obs> = v.iter().map(|o| Obs { x: x.clone(), ..o.clone() }).collect();
    let fresh = kernel_parts_in(&s2, &w, Some(&cache));
    assert!(!Arc::ptr_eq(&fresh, &held) && held.kn == kept);
    drop(held);
    assert!(old.upgrade().is_none(), "the cache no longer holds the old phase's kernels");
    assert!(Arc::ptr_eq(&fresh, &kernel_parts_in(&s2, &w, Some(&cache))));
}

/// The block of K^-1 the leave-one-session-out check reads equals solving K e = e_i for every
/// row of the block (the former computation), whatever rows the block holds.
#[test]
fn inverse_block_matches_full_solves() {
    let n = 70;
    let mut rng = Rng::new(5);
    let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
    let mut k = vec![0.0; n * n];
    for i in 0..n { for j in 0..n { k[i * n + j] = dot(&g[i * n..(i + 1) * n], &g[j * n..(j + 1) * n]) + if i == j { 0.5 } else { 0.0 }; } }
    assert!(chol(&mut k, n));
    for b in [vec![0, 1, 2], vec![3, 17, 40, 69], (50..70).collect::<Vec<_>>(), vec![69], (0..n).step_by(7).collect()] {
        let m = b.len();
        let fast = inv_block(&k, n, &b);
        for (c, &i) in b.iter().enumerate() {
            let mut e = vec![0.0; n];
            e[i] = 1.0;
            fwd(&k, n, &mut e); bwd(&k, n, &mut e);
            for (r, &j) in b.iter().enumerate() {
                assert!((fast[r * m + c] - e[j]).abs() <= 1e-9 * e[j].abs().max(1.0), "{b:?} [{r},{c}]: {} vs {}", fast[r * m + c], e[j]);
            }
        }
    }
}

#[test]
fn only_a_change_in_effect_gets_the_head_start() {
    let base = vec![("0".to_owned(), 0.0), ("1".to_owned(), -0.02), ("2".to_owned(), -0.03)];
    let mut c = base.clone();
    favour_incumbent(&mut c, "2", 0.03);
    assert_eq!(c[2].1, 0.0);
    assert_eq!((c[0].1, c[1].1), (0.0, -0.02));
    let mut c = base.clone();
    favour_incumbent(&mut c, "0", 0.03);
    assert_eq!(c, base, "the reference gets no head start");
    favour_incumbent(&mut c, "7", 0.03);
    assert_eq!(c, base, "an unmeasured live value: nothing");
}

/// The block leave-out equals conditioning the Gaussian on the other sessions directly.
#[test]
fn loso_block_formula_matches_direct_conditioning() {
    let n = 9;
    let mut rng = Rng::new(3);
    // SPD matrix: A Aᵀ + I, rows in three sessions of three.
    let a: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
    let kf: Vec<f64> = (0..n * n).map(|ij| { let (i, j) = (ij / n, ij % n); (0..n).map(|q| a[i * n + q] * a[j * n + q]).sum::<f64>() + if i == j { 1.0 } else { 0.0 } }).collect();
    let y: Vec<f64> = (0..n).map(|_| rng.unit() - 0.5).collect();
    let obs: Vec<Obs> = (0..n).map(|i| Obs { x: PCfg::default(), sess: i / 3, whole: i / 3, pos: 0.5, t: i as f64, w: 1.0, y: y[i], tc: 0.0, budget: 0.0, lim: 0.0 }).collect();
    let mut l = kf.clone();
    assert!(chol(&mut l, n));
    let mut alpha = y.clone();
    fwd(&l, n, &mut alpha); bwd(&l, n, &mut alpha);
    let mean_y = y.iter().sum::<f64>() / n as f64;
    let (r2, cover, scale) = loso(&l, n, &alpha, &obs, &obs.iter().map(|o| o.y).collect::<Vec<_>>(), mean_y);
    // Direct: for each session B, mu_B = K_BR K_RR⁻¹ y_R, var_B = diag(K_BB - K_BR K_RR⁻¹ K_RB).
    let (mut sse, mut sst, mut cov, mut z2) = (0.0, 0.0, 0.0, Vec::new());
    for s in 0..3 {
        let rest: Vec<usize> = (0..n).filter(|i| i / 3 != s).collect();
        let m = rest.len();
        let mut krr: Vec<f64> = rest.iter().flat_map(|&i| rest.iter().map(move |&j| (i, j))).map(|(i, j)| kf[i * n + j]).collect();
        assert!(chol(&mut krr, m));
        for i in (0..n).filter(|i| i / 3 == s) {
            let mut v: Vec<f64> = rest.iter().map(|&j| kf[i * n + j]).collect();
            let kb = v.clone();
            fwd(&krr, m, &mut v); bwd(&krr, m, &mut v);
            let mu: f64 = v.iter().zip(&rest).map(|(a, &j)| a * y[j]).sum();
            let var = kf[i * n + i] - v.iter().zip(&kb).map(|(a, b)| a * b).sum::<f64>();
            let e = y[i] - mu;
            sse += e * e; sst += (y[i] - mean_y).powi(2);
            let z = e / var.sqrt();
            if z.abs() < 1.645 { cov += 1.0; }
            z2.push(z * z);
        }
    }
    assert!((r2 - (1.0 - sse / sst)).abs() < 1e-9, "R² {r2} vs {}", 1.0 - sse / sst);
    assert!((cover - cov / n as f64).abs() < 1e-12);
    z2.sort_by(|a, b| a.total_cmp(b));
    let raw = (z2[n / 2] / 0.4549).clamp(1.0, 4.0);
    assert!((scale - (1.0 + (raw - 1.0) * n as f64 / (n as f64 + 60.0))).abs() < 1e-9);
    let one: Vec<Obs> = obs.iter().map(|o| Obs { sess: 0, whole: 0, ..o.clone() }).collect();
    let (r, c, sc) = loso(&l, n, &alpha, &one, &one.iter().map(|o| o.y).collect::<Vec<_>>(), mean_y);
    assert!(r.is_nan() && c.is_nan() && sc == 1.0, "one session: nothing to leave out");
}

/// The blocked, threaded factorisation and LOO diagonal agree with the textbook versions.
#[test]
fn parallel_linear_algebra_matches_reference() {
    fn chol_ref(a: &mut [f64], n: usize) -> bool {
        for i in 0..n { for j in 0..=i {
            let mut s = a[i * n + j];
            for k in 0..j { s -= a[i * n + k] * a[j * n + k]; }
            if i == j { if s <= 1e-12 { return false; } a[i * n + i] = s.sqrt(); } else { a[i * n + j] = s / a[j * n + j]; }
        } }
        true
    }
    let mut rng = Rng::new(3);
    for n in [7usize, 161, 333] {
        let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
        let mut a = vec![0.0; n * n];
        for i in 0..n { for j in 0..n { a[i * n + j] = (0..n).map(|k| g[i * n + k] * g[j * n + k]).sum::<f64>() + if i == j { 0.5 } else { 0.0 }; } }
        let (mut x, mut y) = (a.clone(), a.clone());
        assert!(chol(&mut x, n) && chol_ref(&mut y, n));
        for i in 0..n { for j in 0..=i { assert!((x[i * n + j] - y[i * n + j]).abs() < 1e-9 * (1.0 + y[i * n + j].abs()), "{n} {i} {j}"); } }
        let d = inv_diag(&x, n);
        // diag(K^-1) by solving K z = e_j.
        for j in [0, n / 2, n - 1] {
            let mut e = vec![0.0; n]; e[j] = 1.0;
            fwd(&y, n, &mut e); bwd(&y, n, &mut e);
            assert!((d[j] - e[j]).abs() < 1e-8 * e[j].abs().max(1.0), "{n} {j}: {} vs {}", d[j], e[j]);
        }
    }
    // Not positive definite: refused.
    let mut z = vec![0.0; 200 * 200];
    for i in 0..200 { z[i * 200 + i] = if i == 150 { -1.0 } else { 1.0 }; }
    assert!(!chol(&mut z, 200));
}

/// The factorisation writes through raw pointers / column-disjoint slices (no `&mut` row overlapping
/// a row another reference reads): the result is the same, bit for bit, as the code it replaced
/// (fingerprints taken from that code), on one worker and on many.
#[test]
fn chol_writes_do_not_alias_and_keep_every_bit() {
    let mut rng = Rng::new(29);
    let mut prints = Vec::new();
    for n in [7usize, 161, 333] {
        let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
        let mut a = vec![0.0; n * n];
        for i in 0..n { for j in 0..n { a[i * n + j] = (0..n).map(|k| g[i * n + k] * g[j * n + k]).sum::<f64>() + if i == j { 0.5 } else { 0.0 }; } }
        assert!(chol(&mut a, n));
        let bits: Vec<u8> = (0..n).flat_map(|i| (0..=i).map(move |j| (i, j))).flat_map(|(i, j)| a[i * n + j].to_bits().to_le_bytes()).collect();
        prints.push(fnv(&bits));
    }
    eprintln!("chol fingerprints {prints:x?}");
    assert_eq!(prints, CHOL_PRINTS.to_vec());
}
const CHOL_PRINTS: [u64; 3] = [0xb13974b8e3875a99, 0x520644747ab6c0a2, 0xb52db45ef60e3fa2];

/// Sizes around the column block and the parallel threshold: one worker and many give the same
/// bits, and the same bits as before the panel row moved to a per-worker buffer (fingerprints
/// taken from the code with the per-row Vec).
#[test]
fn chol_block_edges_keep_every_bit_on_one_worker_and_many() {
    let mut rng = Rng::new(31);
    let mut prints = Vec::new();
    for n in [47usize, 48, 49, 159, 160, 161, 1100] {
        let g: Vec<f64> = (0..n * n).map(|_| rng.unit() - 0.5).collect();
        let mut a = vec![0.0; n * n];
        for i in 0..n { for j in 0..=i {
            let v = dot(&g[i * n..i * n + n], &g[j * n..j * n + n]) + if i == j { 0.5 } else { 0.0 };
            a[i * n + j] = v; a[j * n + i] = v;
        } }
        let mut one = a.clone();
        assert!(crate::par::as_worker(|| chol(&mut one, n)));
        assert!(chol(&mut a, n));
        let bits = |m: &[f64]| -> Vec<u8> { (0..n).flat_map(|i| (0..=i).map(move |j| (i, j))).flat_map(|(i, j)| m[i * n + j].to_bits().to_le_bytes()).collect() };
        assert_eq!(bits(&one), bits(&a), "{n}");
        prints.push(fnv(&bits(&a)));
    }
    eprintln!("chol edge fingerprints {prints:x?}");
    assert_eq!(prints, CHOL_EDGE_PRINTS.to_vec());
}
const CHOL_EDGE_PRINTS: [u64; 7] = [0x808f012818949eb3, 0x30a7b65d4b364c21, 0x4a72c8f0835e40c5, 0xeecf8c908882e1cd,
                                    0xb73c590e67612273, 0x8045e80bda60c852, 0xe74c1030c874419a];

fn fac(key: &str, r: &str, v: &[&str]) -> Factor { Factor { key: key.into(), reference: r.into(), values: v.iter().map(|s| s.to_string()).collect() } }
fn c(k: &str, v: &str) -> (String, String) { (k.into(), v.into()) }
fn rows_of(design: &[Cfg], truth: impl Fn(&Cfg) -> f64, rng: &mut Rng, sd: f64) -> Vec<Row> {
    design.iter().enumerate().map(|(i, cfg)| Row {
        cfg: cfg.clone(), y: [truth(cfg) + ((rng.unit() + rng.unit() + rng.unit()) - 1.5) * sd, f64::NAN, f64::NAN, f64::NAN],
        w: 1.0, sess: 1, pos: i as f64 / design.len() as f64, t: i as f64 * 5.0, tc: 0.0, budget: 0.0 }).collect()
}
fn joint_of(m: Model) -> Joint { Joint::new(Some(m), None, None, 0.5) }

/// Synthetic machine: a synergy (a+b), a redundancy (c or d), a dose-response (e), a harmful knob (f), noise.
fn truth(cfg: &Cfg) -> f64 {
    let has = |k: &str, v: &str| cfg.iter().any(|(a, b)| a == k && b == v);
    let val = |k: &str| cfg.iter().find(|(a, _)| a == k).map(|(_, b)| b.parse::<f64>().unwrap_or(0.0));
    let mut y = 0.0;
    if has("vm.a", "1") { y += 0.02; }
    if has("vm.b", "1") { y += 0.02; }
    // Sizes clear the decision cost (margin 0.03 + modesty ~0.03 per change) by a real amount.
    if has("vm.a", "1") && has("vm.b", "1") { y += 0.14; }
    if has("vm.c", "1") { y += 0.09; }
    if has("vm.d", "1") { y += 0.09; }
    if has("vm.c", "1") && has("vm.d", "1") { y -= 0.09; }
    if let Some(e) = val("cpu.e") {
        let pts = [(8.0f64, 0.0f64), (16.0, 0.06), (32.0, 0.11), (64.0, 0.06)];
        for w in pts.windows(2) {
            if e >= w[0].0 && e <= w[1].0 { let t = (e.ln() - w[0].0.ln()) / (w[1].0.ln() - w[0].0.ln()); y += w[0].1 + t * (w[1].1 - w[0].1); }
        }
    }
    if has("cpu.f", "1") { y -= 0.06; }
    y
}

/// A kept build (heredity, order, per objective hyperparameters + final weights + LOO stats)
/// rebuilds the very same fit with one factorisation, and the input fingerprint sees every change.
#[test]
fn kept_fit_is_the_same_fit() {
    let factors = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"]), fac("vm.c", "0", &["1"]), fac("cpu.e", "8", &["16", "32", "64"])];
    let mut rng = Rng::new(11);
    let design = initial_design(&factors, 160, &mut rng);
    let mut rows = rows_of(&design, truth, &mut rng, 0.02);
    for (i, r) in rows.iter_mut().enumerate() { r.tc = (i % 7) as f64 - 3.0; if i == 5 { r.y[0] += 0.4; } }
    let set = PhaseSet::build_screened(factors.clone(), rows.clone(), None, [None; 4], [1; 4]).unwrap();
    let a = set.fit_obj(0, None, 1).unwrap();
    let kept = PhaseSet::build_kept(factors.clone(), rows.clone(), set.space.heredity.clone(), set.space.order, set.screen).unwrap();
    assert_eq!(kept.space, set.space);
    let b = kept.refit_obj(0, &a.meta()).unwrap();
    assert_eq!(a.loglik.to_bits(), b.loglik.to_bits());
    assert_eq!(a.meta(), b.meta());
    for cfg in [vec![c("vm.a", "1"), c("vm.b", "1")], vec![c("cpu.e", "32")], vec![c("vm.c", "1"), c("cpu.e", "64"), c("vm.a", "1")]] {
        let f = Func::of(set.space.parse(&cfg, false).unwrap());
        assert_eq!(a.mean(&f).to_bits(), b.mean(&f).to_bits());
        assert_eq!(a.var(&f).to_bits(), b.var(&f).to_bits());
    }
    // Another number of observations: refused, not misread.
    let mut m = a.meta(); m.w.pop();
    assert!(kept.refit_obj(0, &m).is_none());
    let h0 = input_hash(&factors, &rows, &[None]);
    assert_eq!(h0, input_hash(&factors, &rows.clone(), &[None]));
    let mut r2 = rows.clone(); r2[3].w *= 1.0 + 1e-12;
    assert_ne!(h0, input_hash(&factors, &r2, &[None]));
    assert_ne!(h0, input_hash(&factors, &rows, &[Some(Hyper::START)]));
}

/// A kept fit is bound to the model code that made it: another model version or another value of
/// one of its constants (drift, OU time, temperature prior, risk) is another key.
#[test]
fn kept_fit_key_carries_the_model_version_and_constants() {
    let factors = vec![fac("vm.a", "0", &["1"])];
    let rows: Vec<Row> = (0..8).map(|i| Row { cfg: if i % 2 == 0 { vec![c("vm.a", "1")] } else { Vec::new() }, y: [0.01 * i as f64, f64::NAN, f64::NAN, f64::NAN],
                                              w: 1.0, sess: 1, pos: 0.1 * i as f64, t: i as f64, tc: 0.0, budget: 0.0 }).collect();
    let now = input_hash(&factors, &rows, &[None]);
    assert_eq!(now, input_hash_at(&model_stamp(), &factors, &rows, &[None]));
    let mut older = model_stamp(); older[..4].copy_from_slice(&(MODEL_VERSION - 1).to_le_bytes());
    assert_ne!(now, input_hash_at(&older, &factors, &rows, &[None]), "another model version");
    for at in 0..5 {
        let mut st = model_stamp();
        let o = 4 + 8 * at;
        let x = f64::from_bits(u64::from_le_bytes(st[o..o + 8].try_into().unwrap()));
        st[o..o + 8].copy_from_slice(&(x * 1.5).to_bits().to_le_bytes());
        assert_ne!(now, input_hash_at(&st, &factors, &rows, &[None]), "constant {at}");
    }
    // Before the stamp a fit of the old code read back under the new one.
    let no_stamp = input_hash_at(&[], &factors, &rows, &[None]);
    assert_ne!(now, no_stamp);
}

#[test]
fn observed_budget_reduces_confounded_knob_bias() {
    let fs=vec![fac("vm.a","0",&["1"])];
    let rows:Vec<Row>=(0..60).map(|i|{
        let on=i%2==1;
        let budget=(if on{0.5}else{0.0})+(i/2%10) as f64*0.05;
        let y=if on{0.04}else{0.0};
        Row {cfg:if on{vec![c("vm.a","1")]}else{vec![]},y:[y-0.12*budget,f64::NAN,f64::NAN,f64::NAN],
            w:1.0,sess:1,pos:i as f64/60.0,t:i as f64*5.0,tc:0.0,budget}
    }).collect();
    let space=Arc::new(Space::new(fs.clone(),None,1));
    let set=PhaseSet{space:space.clone(),rows:rows.clone(),screen:[None;4]};
    let estimate=|set:&PhaseSet| {
        let f=fit(space.clone(),&set.obs(Some(0)),Some(Hyper::START),1).unwrap();
        f.mean(&Func::of(space.parse(&[c("vm.a","1")],false).unwrap()))
            - f.mean(&Func::of(space.parse(&[],false).unwrap()))
    };
    let corrected=estimate(&set);
    let mut absent=set;for row in &mut absent.rows{row.budget=0.0;}
    let naive=estimate(&absent);
    eprintln!("budget bias: corrected={:.5}, naive={:.5}",(corrected-0.04).abs(),(naive-0.04).abs());
    assert!((corrected-0.04).abs()<(naive-0.04).abs(),"corrected={corrected}, naive={naive}");
    assert_ne!(input_hash(&fs,&rows,&[None]),input_hash(&fs,&absent.rows,&[None]));
}

/// Heredity follows what a knob does to each objective: a knob that trades latency for throughput
/// (+0.10 / -0.10) is as active as one that moves latency alone, and far from an inert one. The
/// screening of the summed objectives gave the trade-off knob the inert knob's weight (both 0.45,
/// the latency knob 1.61).
#[test]
fn screening_sees_trade_offs_per_objective() {
    let fs: Vec<Factor> = ["vm.trade", "vm.none", "vm.lat", "cpu.x", "cpu.y"].iter().map(|k| fac(k, "0", &["1"])).collect();
    let mut rng = Rng::new(5);
    let mut d = initial_design(&fs, 120, &mut rng);
    for _ in 0..12 { d.push(Vec::new()); }
    let rows: Vec<Row> = d.iter().enumerate().map(|(i, cf)| {
        let on = |k: &str| cf.iter().any(|(a, _)| a == k);
        let mut n = || ((rng.unit() + rng.unit() + rng.unit()) - 1.5) * 0.02;
        let lat = if on("vm.trade") { 0.10 } else { 0.0 } + if on("vm.lat") { 0.10 } else { 0.0 } + n();
        let thr = if on("vm.trade") { -0.10 } else { 0.0 } + n();
        Row { cfg: cf.clone(), y: [lat, thr, f64::NAN, f64::NAN], w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 5.0, tc: 0.0, budget: 0.0 }
    }).collect();
    let set = PhaseSet::build(fs.clone(), rows.clone()).unwrap();
    let h = &set.space.heredity;
    eprintln!("heredity per objective: {h:?}");
    assert!(h[0] > 1.0 && h[2] > 1.0, "both active knobs carry interaction prior: {h:?}");
    assert!(h[1] < 0.6 && h[0] > 2.0 * h[1], "the inert knob does not: {h:?}");
    assert!((h[0] / h[2]).max(h[2] / h[0]) < 1.7, "trade-off and single-objective knob alike: {h:?}");
    assert!(set.screen[0].is_some() && set.screen[1].is_some() && set.screen[2].is_none(), "one screening fit per measured objective");
    // The summed screening (the old one) could not tell the trade-off from nothing.
    let sp = Arc::new(Space::new(fs.clone(), None, 1));
    let tmp = PhaseSet { space: sp.clone(), rows, screen: [None; 4] };
    let sum = fit(sp.clone(), &tmp.obs(None), None, 1).unwrap().main_strength(&sp);
    let mean = sum.iter().sum::<f64>() / sum.len() as f64;
    let old: Vec<f64> = sum.iter().map(|x| (0.2 + 0.8 * x / mean).sqrt().clamp(0.35, 2.5)).collect();
    eprintln!("heredity of the summed screening: {old:?}");
    assert!(old[0] < 0.7 && old[2] > 1.4, "{old:?}");
}

#[test]
fn recovers_synergy_redundancy_dose_and_harm() {
    let factors = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"]), fac("vm.c", "0", &["1"]), fac("vm.d", "0", &["1"]),
                       fac("cpu.e", "8", &["16", "32", "64"]), fac("cpu.f", "0", &["1"]), fac("cpu.g", "0", &["1"]), fac("vm.h", "0", &["1"]),
                       fac("cpu.i", "0", &["1", "2"]), fac("vm.j", "0", &["1"])];
    let mut rng = Rng::new(7);
    let mut design = initial_design(&factors, 90, &mut rng);
    for _ in 0..12 { design.push(Vec::new()); }
    let rows = rows_of(&design, truth, &mut rng, 0.04);
    let ps = PhaseSet::build(factors.clone(), rows).unwrap();
    let m = ps.fit([1.0, 0.0, 0.0, 0.0]).unwrap();
    assert!(m.r2() > 0.3, "model explains the data: {}", m.r2());
    assert!(m.cover90() > 0.75, "calibrated intervals: {}", m.cover90());
    let joint = joint_of(m);
    let keys: Vec<String> = factors.iter().map(|f| f.key.clone()).collect();
    let cands: Vec<Vec<(String, f64)>> = factors.iter().map(|f| {
        let mut v = vec![(f.reference.clone(), 0.0)];
        for x in with_mids(&f.reference, &f.values, 1) { let cst = modest_cost(&f.reference, &x); v.push((x, cst)); }
        v
    }).collect();
    let prob = Problem::new(&joint, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
    let mut sel = prob.optimize(&[0; 10], &mut rng, 6);
    prob.prune(&mut sel, RISK_Z, 0.03);
    let cfg = prob.cfg(&sel);
    let on = |k: &str| cfg.iter().any(|(a, _)| a == k);
    assert!(on("vm.a") && on("vm.b"), "synergy found: {cfg:?}");
    assert!(on("vm.c") != on("vm.d"), "redundant pair keeps exactly one: {cfg:?}");
    assert!(!on("cpu.f"), "harmful knob stays off: {cfg:?}");
    assert!(!on("cpu.g") && !on("vm.h") && !on("vm.j"), "no-effect knobs stay off: {cfg:?}");
    let e: f64 = cfg.iter().find(|(k, _)| k == "cpu.e").map_or(0.0, |(_, v)| v.parse().unwrap());
    assert!((16.0..=45.0).contains(&e), "dose-response knob lands near its optimum: {cfg:?}");
    let (mu, var) = joint.eval(&cfg);
    assert!((mu - truth(&cfg)).abs() < 0.05 && var.sqrt() > 0.0 && var.sqrt() < 0.05, "mu {mu} truth {} sd {}", truth(&cfg), var.sqrt());
    // Doubt targets (decisions and interactions) and acquisition stay finite.
    let mut t = prob.targets(&sel, 0.03);
    t.extend(prob.pair_targets(&sel, 0.03, 6));
    assert!(t.iter().any(|x| x.pair.is_some()));
    let pool = prob.pool(&sel, &t, 40, &mut rng);
    let a = prob.acquisition(&t, &pool, Worth::Calls);
    assert!(!pool.is_empty() && a.iter().all(|x| x.is_finite() && *x >= 0.0));
    // A planned batch: each run once, and the first one is among the best on their own.
    for how in [Worth::Calls, Worth::Gain] {
        let one = prob.acquisition(&t, &pool, how);
        let b = plan_batch(&[(&prob, &t)], &pool, &vec![1.0; pool.len()], 3, how);
        assert!(!b.is_empty() && b.len() <= 3 && b.iter().collect::<std::collections::BTreeSet<_>>().len() == b.len(), "{b:?}");
        assert!(one[b[0]] >= 0.7 * one.iter().copied().fold(0.0, f64::max), "{how:?}: {} of {:?}", one[b[0]], one.iter().copied().fold(0.0, f64::max));
    }
    // Knowing is worth most on the edge of the call, and nothing once it is settled.
    assert!((gain_of_knowing(0.0, 1.0) - 0.39894).abs() < 1e-4 && gain_of_knowing(1.0, 1.0) < gain_of_knowing(0.5, 1.0) && gain_of_knowing(9.0, 1.0) < 1e-9);
    assert!((gain_of_knowing(-0.5, 1.0) - gain_of_knowing(0.5, 1.0)).abs() < 1e-12 && gain_of_knowing(f64::NAN, 1.0) == 0.0);
    // The report names the synergy and the overlap.
    let top = joint.idle.as_ref().unwrap().interactions(2, 6);
    let ab = top.iter().find(|i| i.label() == "vm.a=1 + vm.b=1").expect("a+b reported");
    assert!(ab.mean > 0.04 && ab.kind() == "synergy", "{ab:?}");
    let cd = top.iter().find(|i| i.label() == "vm.c=1 + vm.d=1").expect("c+d reported");
    assert!(cd.mean < -0.03 && cd.kind() == "overlap", "{cd:?}");
}

/// A soft-unsafe set (the memory brake stopped the ballast twice under it) is still allowed, but it
/// pays its stability charge: a combination that gains less than the charge is left out, one that
/// gains more is kept, and the marginal gain of its knobs carries the charge.
#[test]
fn soft_unsafe_sets_pay_their_charge() {
    let fs = vec![fac("vm.a", "0", &["1"]), fac("vm.b", "0", &["1"])];
    let mut rng = Rng::new(8);
    let mut d = design(&fs, 60, &mut rng, &Mix::lean(), &[]);
    for _ in 0..10 { d.push(Vec::new()); }
    let tru = |cf: &Cfg| cf.iter().map(|(k, _)| if k == "vm.a" { 0.12 } else { 0.10 }).sum::<f64>();
    let rows = rows_of(&d, tru, &mut rng, 0.01);
    let j = joint_of(PhaseSet::build(fs.clone(), rows).unwrap().fit([1.0, 0.0, 0.0, 0.0]).unwrap());
    let keys: Vec<String> = fs.iter().map(|f| f.key.clone()).collect();
    let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), 0.0)]; 2];
    let mut p = Problem::new(&j, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
    let free = p.optimize(&[0, 0], &mut rng, 2);
    assert_eq!(free, vec![1, 1]);
    p.soft = vec![vec![c("vm.b", "1")]];
    p.soft_cost = -0.2;
    let sel = p.optimize(&[0, 0], &mut rng, 2);
    assert_eq!(sel, vec![1, 0], "b gains 0.10, less than its charge");
    p.soft_cost = -0.02;
    let mut sel = p.optimize(&[0, 0], &mut rng, 2);
    assert_eq!(sel, vec![1, 1], "a small charge is paid");
    let m = p.marginals(&sel);
    assert!((m[1].1 - (j.eval_diff(&p.cfg(&sel), &p.cfg(&[1, 0])).0 - 0.02)).abs() < 1e-12, "{m:?}");
    p.prune(&mut sel, RISK_Z, 0.03);
    assert_eq!(sel, vec![1, 1]);
}

#[test]
fn features_interpolate_and_functionals_subtract() {
    let s = Space::new(vec![fac("cpu.x", "10", &["5", "40", "160"]), fac("cpu.y", "a", &["b", "c"])], None, 2);
    let p = |cfg: Cfg| s.parse(&cfg, true).unwrap();
    assert!(p(vec![c("cpu.x", "10")]).is_empty());
    let (p40, p160) = (p(vec![c("cpu.x", "40")]), p(vec![c("cpu.x", "160")]));
    assert_eq!((p40.0[0].1.len(), p160.0[0].1.len()), (1, 2), "thermometer coding: 160 includes the step to 40");
    let mid = p(vec![c("cpu.x", "80")]);
    assert!(mid.0[0].1[1].1 > 0.0 && mid.0[0].1[1].1 < 1.0, "a dose between measured values takes a fraction of the next step");
    assert!(s.parse(&[c("cpu.x", "500")], true).is_none() && s.parse(&[c("nope", "1")], true).is_none() && s.parse(&[c("nope", "1")], false).is_some());
    let d = sub(&Func::of(p160.clone()), &Func::of(p40));
    assert_eq!((d.0.len(), d.0[1].1), (2, -1.0));
    assert_eq!(with_mids("128", &["256".into(), "1024".into()], 1).len(), 4);
    assert_eq!(with_mids("2000", &["0".into(), "1000".into()], 1), vec!["0", "1000", "1414"], "nothing between off and a dose");
    assert_eq!(dose_dist("0", "15000"), None);
    assert!((dose_dist("64", "128").unwrap() - (129f64 / 65.0).log2()).abs() < 1e-9);
    assert!(norm_cdf(0.0) - 0.5 < 1e-6 && norm_cdf(3.0) > 0.99);
    assert!(modest_cost("1", "8") < modest_cost("1", "2"));
    assert_eq!(s.step_value(0, 1), "160");
    assert_eq!(s.step_value(0, 2), "5");
}

#[test]
fn dose_midpoints_follow_the_requested_grid() {
    let levels = ["400".into()];
    assert_eq!(with_mids("284", &levels, 1), ["400", "337"]);
    assert_eq!(with_mids("284", &levels, 4), ["400", "336"]);
    assert_eq!(with_mids("284", &levels, 1000), ["400"]);
}

/// The symmetric-polynomial kernel equals the sum over explicit pairs and triples.
#[test]
fn kernel_matches_explicit_pairs_and_triples() {
    let fs: Vec<Factor> = (0..7).map(|i| fac(&format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" }), "1", &["2", "4"])).collect();
    let h: Vec<f64> = (0..7).map(|i| 0.5 + 0.2 * i as f64).collect();
    let s = Space::new(fs.clone(), Some(h.clone()), 3);
    let a = s.parse(&(0..6).map(|i| (fs[i].key.clone(), if i % 3 == 0 { "4".into() } else { "2".into() })).collect::<Cfg>(), true).unwrap();
    let b = s.parse(&(1..7).map(|i| (fs[i].key.clone(), if i % 2 == 0 { "4".into() } else { "3".into() })).collect::<Cfg>(), true).unwrap();
    let k = s.kparts(&a, &b);
    // Brute force: z per shared knob.
    let mut z: Vec<(f64, u8)> = Vec::new();
    for (fa, sa) in &a.0 { if let Some((_, sb)) = b.0.iter().find(|e| e.0 == *fa) {
        let u: f64 = sa.iter().filter_map(|(st, va)| sb.iter().find(|x| x.0 == *st).map(|x| va * x.1)).sum();
        if u != 0.0 { z.push((h[*fa as usize] * u, cluster(&fs[*fa as usize].key))); }
    } }
    let (mut pin, mut px, mut tin, mut tx) = (0.0, 0.0, 0.0, 0.0);
    for i in 0..z.len() { for j in i + 1..z.len() {
        if z[i].1 == z[j].1 { pin += z[i].0 * z[j].0 } else { px += z[i].0 * z[j].0 }
        for l in j + 1..z.len() { let v = z[i].0 * z[j].0 * z[l].0; if z[i].1 == z[j].1 && z[j].1 == z[l].1 { tin += v } else { tx += v } }
    } }
    for (got, want) in [(k[1], pin), (k[2], px), (k[3], tin), (k[4], tx)] { assert!((got - want).abs() < 1e-9, "{k:?} vs {pin} {px} {tin} {tx}"); }
}

/// The explicit coefficients reproduce the kernel posterior mean exactly.
#[test]
fn coefficients_equal_kernel_mean() {
    let fs: Vec<Factor> = (0..8).map(|i| fac(&format!("{}.k{i}", if i < 4 { "vm" } else { "cpu" }), "10", &["5", "20", "40"])).collect();
    let mut rng = Rng::new(4);
    let mix = Mix { crowd: 0.4, crowd_k: (4, 7), ..Mix::lean() };
    let mut d = design(&fs, 150, &mut rng, &mix, &[]);
    for _ in 0..10 { d.push(Vec::new()); }
    let rows = rows_of(&d, |c| c.len() as f64 * 0.01, &mut rng, 0.02);
    let ps = PhaseSet::build_with(fs.clone(), rows, Some(3)).unwrap();
    let f = ps.fit_obj(0, None, 1).unwrap();
    assert!(!f.pair.is_empty() && !f.tri.is_empty());
    for cfg in [vec![c("vm.k0", "20"), c("vm.k1", "40"), c("cpu.k5", "5"), c("cpu.k6", "30")], vec![c("vm.k2", "7")]] {
        let func = ps.space.func(&cfg, true).unwrap();
        let kern: f64 = f.x.iter().zip(&f.alpha).map(|(x, a)| a * f.prior(&Func::of(x.clone()), &func)).sum();
        assert!((f.mean(&func) - kern).abs() < 1e-9, "{} vs {kern}", f.mean(&func));
    }
}

/// A pure three-way effect (only a+b+c together) is found once triples are in the model.
#[test]
fn finds_a_three_way_interaction() {
    let fs: Vec<Factor> = ["vm.a", "vm.b", "vm.c", "vm.d", "cpu.e", "cpu.f", "cpu.g", "vm.h"].iter().map(|k| fac(k, "0", &["1"])).collect();
    let tru = |c: &Cfg| { let on = |k: &str| c.iter().any(|(a, _)| a == k); (if on("vm.a") && on("vm.b") && on("vm.c") { 0.12 } else { 0.0 }) + (if on("cpu.e") { 0.03 } else { 0.0 }) };
    let mut rng = Rng::new(21);
    let mix = Mix { cluster: 0.3, cluster_k: (2, 4), spread_k: (2, 5), crowd: 0.3, crowd_k: (4, 7) };
    let mut d = design(&fs, 200, &mut rng, &mix, &[]);
    for _ in 0..16 { d.push(Vec::new()); }
    let rows = rows_of(&d, tru, &mut rng, 0.03);
    let ps = PhaseSet::build(fs.clone(), rows).unwrap();
    assert_eq!(ps.space.order, 3, "enough rows for triples");
    let m = ps.fit([1.0, 0.0, 0.0, 0.0]).unwrap();
    let tri = m.interactions(3, 3);
    assert_eq!(tri.first().map(|i| i.label()), Some("vm.a=1 + vm.b=1 + vm.c=1".to_string()), "{tri:?}");
    let j = joint_of(m);
    let all3 = vec![c("vm.a", "1"), c("vm.b", "1"), c("vm.c", "1")];
    assert!((j.mean(&all3) - 0.12).abs() < 0.04, "prediction of the triple {}", j.mean(&all3));
    assert!(j.mean(&all3[..2]).abs() < 0.05, "a pair alone is not the effect: {}", j.mean(&all3[..2]));
}

/// Values the log lacks come first: a knob whose value "1" ran 20 times before gets its other
/// values until they catch up. A repeat configuration (dropped by `seen`) gives its values back,
/// so the values stay balanced even when most draws are repeats.
#[test]
fn designs_fill_value_gaps_and_repeats_keep_values_balanced() {
    let fs = vec![fac("vm.a", "0", &["1", "2", "3"]), fac("vm.b", "0", &["1"]), fac("cpu.c", "0", &["1"]), fac("cpu.d", "0", &["1"])];
    let prior: Vec<Cfg> = (0..20).map(|_| vec![c("vm.a", "1")]).collect();
    let d = design(&fs, 24, &mut Rng::new(4), &Mix::lean(), &prior);
    let n = |v: &str| d.iter().filter(|cf| cf.contains(&c("vm.a", v))).count();
    assert!(n("1") * 3 < n("2").min(n("3")), "the measured value waits: 1:{} 2:{} 3:{}", n("1"), n("2"), n("3"));
    // Two knobs, few distinct configurations, many repeats: every value of the ladder still runs alike.
    let fs = vec![fac("vm.a", "0", &["1", "2", "3", "4", "5", "6"]), fac("vm.b", "0", &["1", "2"])];
    for seed in 0..12 {
        let d = design(&fs, 18, &mut Rng::new(seed), &Mix::lean(), &[]);
        let cnt: Vec<usize> = ["1", "2", "3", "4", "5", "6"].iter().map(|v| d[..d.len().min(18)].iter().filter(|cf| cf.contains(&c("vm.a", v))).count()).collect();
        let (lo, hi) = (*cnt.iter().min().unwrap(), *cnt.iter().max().unwrap());
        assert!(hi - lo <= 1, "seed {seed}: value counts {cnt:?}");
    }
}
#[test]
fn designs_balance_knobs_pairs_and_grow_with_the_mix() {
    let factors: Vec<Factor> = (0..12).map(|i| fac(&format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" }), "0", &["1", "2"])).collect();
    let d = initial_design(&factors, 60, &mut Rng::new(3));
    assert_eq!(d.len(), 60);
    let count = |d: &[Cfg], k: &str| d.iter().filter(|c| c.iter().any(|(a, _)| a == k)).count();
    assert!(factors.iter().all(|f| count(&d, &f.key) >= 8), "every knob gets its share");
    assert!(d.iter().any(|c| c.len() >= 2 && c.iter().all(|(k, _)| cluster(k) == 0)), "in-cluster combinations exist");
    assert!(d.iter().all(|c| c.len() <= 7));
    // Crowded mix: larger runs, and every pair of knobs meets.
    let mix = Mix { cluster: 0.25, cluster_k: (2, 6), spread_k: (4, 8), crowd: 0.35, crowd_k: (8, 10) };
    let d2 = design(&factors, 80, &mut Rng::new(5), &mix, &[]);
    assert!(d2.iter().filter(|c| c.len() >= 8).count() >= 15, "crowded runs present");
    let mut co = vec![0usize; 144];
    for c in &d2 { let ids: Vec<usize> = c.iter().map(|(k, _)| k[k.find('k').unwrap() + 1..].parse().unwrap()).collect();
                   for &a in &ids { for &b in &ids { co[a * 12 + b] += 1; } } }
    let pairs: Vec<usize> = (0..12).flat_map(|a| (a + 1..12).map(move |b| (a, b))).map(|(a, b)| co[a * 12 + b]).collect();
    assert!(*pairs.iter().min().unwrap() >= 5, "every pair co-occurs: {pairs:?}");
    // A prior that covered knob 0 heavily shifts the new design to the others.
    let prior: Vec<Cfg> = (0..40).map(|_| vec![(factors[0].key.clone(), "1".into())]).collect();
    let d3 = design(&factors, 40, &mut Rng::new(9), &Mix::lean(), &prior);
    assert!(count(&d3, &factors[0].key) < count(&d3, &factors[1].key), "gaps of earlier runs are filled first");
}

#[test]
fn a_cut_score_bends_at_its_limit_only() {
    assert_eq!(cut(3.0, f64::INFINITY), 3.0);
    assert_eq!(cut_slope(3.0, f64::INFINITY), 1.0);
    for x in [0.0, 0.1, -0.3] { assert!((cut(x, CUT) - x).abs() < 1e-6 && (cut_slope(x, CUT) - 1.0).abs() < 1e-6, "{x}"); }
    for x in [0.7, 5.0] { assert!((cut(x, CUT) - CUT).abs() < 1e-6 && (cut(-x, CUT) + CUT).abs() < 1e-6 && cut_slope(x, CUT) < 1e-6, "{x}"); }
    for x in [0.44, 0.5, 0.53, -0.48] {
        let d = (cut(x + 1e-3, CUT) - cut(x - 1e-3, CUT)) / 2e-3;
        assert!((d - cut_slope(x, CUT)).abs() < 1e-3, "{x}: {d} {}", cut_slope(x, CUT));
    }
    // Short of the limit a run asks for it in full; far beyond it has nothing left to say.
    assert_eq!(cut_site(0.2, -0.5, 0.01), (1.0, -0.5));
    assert_eq!(cut_site(-0.9, -0.5, 0.01), (CUT_IDLE, -0.9));
    let (w, y) = cut_site(0.5, 0.5, 0.01);
    assert!(w > 0.3 && w < 1.0 && y > 0.5, "{w} {y}");
}

/// Three knobs that each reach the limit of the score or nearly do, and a small one: what they do
/// together is the limit, not the sum, also in combinations that were never measured, and the
/// small one keeps its size where the score can show it.
#[test]
fn effects_that_reach_the_limit_of_the_score_do_not_add_up_beyond_it() {
    let fs: Vec<Factor> = (0..14).map(|i| fac(&format!("vm.k{i:02}"), "0", &["1"])).collect();
    let truth = |c: &Cfg| -> f64 {
        c.iter().map(|(k, _)| match k.as_str() { "vm.k00" => -0.9, "vm.k01" => -0.6, "vm.k02" => -0.4, "vm.k03" => 0.1, _ => 0.0 }).sum::<f64>().clamp(-CUT, CUT)
    };
    let mut rng = Rng::new(11);
    let mut d = design(&fs, 90, &mut rng, &Mix::lean(), &[]);
    d.retain(|c| c.iter().filter(|(k, _)| k.as_str() < "vm.k03").count() < 3);
    for _ in 0..16 { d.push(Vec::new()); }
    rng.shuffle(&mut d);
    let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
        let y = (truth(c) + (rng.unit() + rng.unit() - 1.0) * 0.02).clamp(-CUT, CUT);
        let y = if truth(c) <= -CUT { -CUT } else { y };
        Row { cfg: c.clone(), y: [f64::NAN, f64::NAN, f64::NAN, y], w: 1.0, sess: 1 + i as u64 % 2, pos: i as f64 / d.len() as f64, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }
    }).collect();
    let ps = PhaseSet::build(fs.clone(), rows).unwrap();
    let f = ps.fit_obj(3, None, 1).unwrap();
    assert_eq!(f.bound, CUT);
    let func = |ks: &[usize]| ps.space.func(&ks.iter().map(|i| c(&fs[*i].key, "1")).collect::<Vec<_>>(), true).unwrap();
    for ks in [&[0][..], &[1], &[0, 1], &[0, 1, 2], &[0, 1, 2, 5, 6], &[2], &[3], &[2, 3], &[4], &[0, 3]] {
        let want = truth(&ks.iter().map(|i| c(&fs[*i].key, "1")).collect());
        assert!((f.mean(&func(ks)) - want).abs() < 0.03, "{ks:?}: {} instead of {want}", f.mean(&func(ks)));
    }
    // Between two configurations far beyond the limit there is nothing to see, and no doubt about it.
    let far = sub(&func(&[0, 1, 2]), &func(&[0, 1]));
    assert!(f.mean(&far).abs() < 1e-3 && f.var(&far).sqrt() < 0.01, "{} {}", f.mean(&far), f.var(&far).sqrt());
    // A kept fit is rebuilt bit for bit, and not without its fitted values.
    let meta = f.meta();
    let g = ps.refit_obj(3, &meta).unwrap();
    for ks in [&[1][..], &[0, 2, 3], &[3, 7]] {
        assert_eq!(f.mean(&func(ks)).to_bits(), g.mean(&func(ks)).to_bits());
        assert_eq!(f.var(&func(ks)).to_bits(), g.var(&func(ks)).to_bits());
    }
    assert!(ps.refit_obj(3, &FitMeta { y: Vec::new(), ..meta }).is_none());
}

/// Forty knobs, two of which do something, a few runs hit by something else: the large effect is read
/// at nearly its size, the nil ones stay near nil, and a fit from the kept start is the same fit.
#[test]
fn a_large_effect_among_nil_ones_is_not_shrunk() {
    let fs: Vec<Factor> = (0..40).map(|i| fac(&format!("vm.k{i:02}"), "0", &["1"])).collect();
    let mut rng = Rng::new(5);
    let mut d = design(&fs, 160, &mut rng, &Mix::lean(), &[]);
    for _ in 0..24 { d.push(Vec::new()); }
    rng.shuffle(&mut d);
    let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
        let on = |k: &str| c.iter().any(|(x, _)| x == k);
        let hit = if i % 23 == 7 { -0.25 } else { 0.0 };
        let y = if on("vm.k00") { 0.15 } else { 0.0 } + if on("vm.k01") { -0.05 } else { 0.0 } + (rng.unit() + rng.unit() - 1.0) * 0.05 + hit;
        Row { cfg: c.clone(), y: [y, f64::NAN, f64::NAN, f64::NAN], w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }
    }).collect();
    let ps = PhaseSet::build(fs.clone(), rows).unwrap();
    let f = ps.fit_obj(0, None, 1).unwrap();
    let effect = |i: usize| f.mean(&ps.space.func(&[c(&fs[i].key, "1")], true).unwrap());
    assert!((effect(0) - 0.15).abs() < 0.015, "{}", effect(0));
    assert!((effect(1) + 0.05).abs() < 0.02, "{}", effect(1));
    let nil = ((2..40).map(|i| effect(i).powi(2)).sum::<f64>() / 38.0).sqrt();
    assert!(nil < 0.006, "{nil}");
    let hit = f.w.iter().enumerate().filter(|(i, _)| i % 23 == 7).map(|(_, w)| *w).fold(0.0, f64::max);
    assert!(hit < 0.25, "a run that was hit counts little: {hit}");
    assert_eq!(ps.fit_obj(0, Some(f.start), 0).unwrap().meta(), f.meta());
}

/// Two segments of one session have two offsets and are left out together.
#[test]
fn segments_share_their_session_in_the_leave_out() {
    let s = 1_798_341_510;
    assert_eq!((segment_id(s, 0), session_of(segment_id(s, 3))), (s, s));
    let rows: Vec<Row> = [segment_id(s, 1), segment_id(s, 2), s + 900, s + 900, s + 900, s + 900].into_iter().enumerate()
        .map(|(i, sess)| Row { cfg: if i % 2 == 0 { vec![("vm.a".into(), "1".into())] } else { Vec::new() }, y: [0.1, f64::NAN, f64::NAN, f64::NAN], w: 1.0, sess, ..Default::default() }).collect();
    let set = PhaseSet::build_screened(vec![Factor { key: "vm.a".into(), reference: "0".into(), values: vec!["1".into()] }], rows, None, [None; 4], [0; 4]).unwrap();
    let obs = set.obs(Some(0));
    assert!(obs[0].sess != obs[1].sess && obs[0].whole == obs[1].whole, "{obs:?}");
    assert!(obs[2].sess == obs[3].sess && obs[2].whole != obs[0].whole);
}

/// A session whose reference runs credibly scatter more counts less; a handful of references
/// that differ by chance do not; a misspecified model widens its own intervals.
/// The acquisition scores what a run would observe: a heat-soaked run of the same knobs is another
/// experiment than a cool one, and per-objective effects of a trade-off knob are visible on their own.
#[test]
fn acquisition_sees_the_runs_heat_state_and_objectives_stand_alone() {
    let fs = vec![fac("cpu.a", "0", &["1"]), fac("cpu.b", "0", &["1"]), fac("ctx.heat", "cool", &["hot"])];
    let mut rng = Rng::new(3);
    let mut d = design(&fs, 60, &mut rng, &Mix::lean(), &[]);
    for _ in 0..10 { d.push(Vec::new()); }
    let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
        let on = |k: &str| c.iter().any(|(x, _)| x == k);
        let mut n = || (rng.unit() - 0.5) * 0.02;
        Row { cfg: c.clone(), y: [if on("cpu.a") { 0.10 } else { 0.0 } + n(), if on("cpu.a") { -0.10 } else { 0.0 } + if on("ctx.heat") { -0.05 } else { 0.0 } + n(), f64::NAN, f64::NAN],
              w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 7.0, tc: 0.0, budget: 0.0 }
    }).collect();
    let m = PhaseSet::build(fs, rows).unwrap().fit([1.0, 1.0, 0.0, 0.0]).unwrap();
    let mut j = joint_of(m);
    let a = vec![c("cpu.a", "1")];
    // The weighted utility of the trade-off is ~0; each objective on its own is measured clearly.
    let (mu, var) = j.eval_diff(&a, &[]);
    let (ml, vl) = j.eval_diff_obj(&a, &[], 0).unwrap();
    assert!(mu.abs() < 2.0 * var.sqrt() && ml > 5.0 * vl.sqrt(), "{mu} {var} {ml} {vl}");
    let (em,ev)=j.eval_seen_obj(&a,&[],0).unwrap();
    assert!(em>=ml && em<=2.0*ml+1e-12 && ev>=vl && ev<=2.0*vl+1e-12);
    assert!((em/ml-ev/vl).abs()<1e-9, "coherent mean and variance correction");
    assert_eq!(j.eval_diff_obj(&a,&[],0),Some((ml,vl)), "posterior unchanged");
    assert!(j.eval_seen_obj(&a,&[],2).is_none(), "missing objective stays missing");
    assert_eq!(j.eval_seen_obj(&a,&a,0),Some((0.0,0.0)));
    j.ctxs = vec![(0.5, Vec::new()), (0.5, vec![c("ctx.heat", "hot")])];
    let keys = vec!["cpu.a".to_string(), "cpu.b".to_string()];
    let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), -0.02)]; 2];
    let p = Problem::new(&j, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
    // A doubt target with a real spread (an interaction of a and b nobody measured much).
    let t = p.pair_targets(&[0, 0], 0.0, 1);
    let s = p.acquisition(&t, &[vec![c("cpu.a", "1"), c("cpu.b", "1")], vec![c("cpu.a", "1"), c("cpu.b", "1"), c("ctx.heat", "hot")]], Worth::Calls);
    assert!(s.iter().all(|x| x.is_finite() && *x >= 0.0), "{s:?}");
    // What the two runs would teach differs. (Read from the variance they take away: the interaction is
    // nil and the fit knows it well, so the chance of a wrong call moves by less than its integration grid.)
    let learned = |heat: Cfg| p.shrink(&t, &[vec![c("cpu.a", "1"), c("cpu.b", "1")], heat].concat())[0];
    let (cool, hot) = (learned(Vec::new()), learned(vec![c("ctx.heat", "hot")]));
    assert!(cool > 0.0 && hot > 0.0 && (cool / hot - 1.0).abs() > 1e-3, "{cool} {hot}");
}
/// The search scores on borrowed keys and precomputed context terms: the same bits as scoring
/// the owned configuration through the public functionals, with and without a context mixture,
/// a fixed context knob, an unsafe pair and a soft-unsafe value.
#[test]
fn borrowed_scores_match_the_owned_configuration() {
    let fs = vec![fac("cpu.a", "0", &["1", "2"]), fac("cpu.b", "0", &["1"]), fac("ctx.heat", "cool", &["hot"])];
    let mut rng = Rng::new(5);
    let d = design(&fs, 60, &mut rng, &Mix::lean(), &[]);
    let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| {
        let on = |k: &str| c.iter().any(|(x, _)| x == k);
        let mut n = || (rng.unit() - 0.5) * 0.02;
        Row { cfg: c.clone(), y: [if on("cpu.a") { 0.10 } else { 0.0 } + if on("cpu.b") && on("ctx.heat") { -0.04 } else { 0.0 } + n(), n(), f64::NAN, f64::NAN],
              w: 1.0, sess: 1, pos: i as f64 / d.len() as f64, t: i as f64 * 7.0, tc: 0.0, budget: 0.0 }
    }).collect();
    let m = PhaseSet::build(fs, rows).unwrap().fit([1.0, 1.0, 0.0, 0.0]).unwrap();
    let mut j = joint_of(m);
    for ctxs in [Vec::new(), vec![(0.5, Vec::new()), (0.0, vec![c("ctx.heat", "hot")]), (0.5, vec![c("ctx.heat", "hot")])]] {
        j.ctxs = ctxs;
        let keys = vec!["cpu.a".to_string(), "cpu.b".to_string()];
        let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), -0.02), ("2".to_string(), -0.03)], vec![("0".to_string(), 0.0), ("1".to_string(), -0.02)]];
        let mut p = Problem::new(&j, keys, cands, vec![c("ctx.heat", "hot")], RISK_Z, 0.03, vec![vec![c("cpu.a", "2"), c("cpu.b", "1")]]);
        p.soft = vec![vec![c("cpu.a", "1")]];
        p.soft_cost = -0.01;
        for sel in [[0, 0], [1, 0], [2, 0], [0, 1], [1, 1], [2, 1]] {
            for kappa in [0.0, RISK_Z] {
                let cfg = p.cfg(&sel);
                let owned = if p.violates(&cfg) { f64::NEG_INFINITY } else {
                    let (m, v) = if kappa == 0.0 { (j.mean(&cfg), 0.0) } else { j.eval(&cfg) };
                    m - kappa * v.sqrt() + p.cost(&sel) + p.soft_of(&cfg)
                };
                assert_eq!(p.score(&sel, kappa).to_bits(), owned.to_bits(), "{sel:?} {kappa} {}", j.ctxs.len());
            }
        }
        assert_eq!(p.score(&[2, 1], 0.0), f64::NEG_INFINITY);
    }
}
/// A stray run keeps its low weight and does not set the noise. The second round used to judge it
/// by the variance its own low weight had widened, and gave the full weight back.
#[test]
fn a_stray_run_stays_down_weighted() {
    let mut rng = Rng::new(23);
    let fs: Vec<Factor> = ["vm.a", "vm.b", "cpu.c", "cpu.d"].iter().map(|k| fac(k, "0", &["1"])).collect();
    let d = design(&fs, 100, &mut rng, &Mix::lean(), &[]);
    let tru = |c: &Cfg| if c.iter().any(|(k, _)| k == "vm.a") { 0.1 } else { 0.0 };
    let mut rows = rows_of(&d, tru, &mut rng, 0.01);
    let stray = |i: usize| i % 20 == 7;
    for (i, r) in rows.iter_mut().enumerate() { if stray(i) { r.y[0] += if i % 40 == 7 { 0.15 } else { -0.15 }; } }
    let fit = PhaseSet::build(fs, rows.clone()).unwrap().fit_obj(0, None, 1).unwrap();
    assert_eq!(fit.w.len(), rows.len());
    for (i, w) in fit.w.iter().enumerate() { assert!(if stray(i) { *w < 0.2 } else { *w > 0.3 }, "run {i}: weight {w}"); }
    assert!(fit.sigma() < 0.015, "the noise of the other runs: {}", fit.sigma());
}
/// A misspecified fit widens its variances by `var_scale`; what one more run would teach must be
/// widened the same way. Running the target configuration itself is the textbook case: the
/// variance after one observation is var * s² / (s² + var). With only the target's own variance
/// scaled (the run's predictive variance and the covariance not), the shrink was wrong by the
/// scale; and the expected drop in the chance of a wrong call is positive, largest for the run that
/// measures the contrast, and never more than the chance itself.
#[test]
fn one_more_run_is_judged_with_the_fits_own_calibration() {
    let mut rng = Rng::new(17);
    // Same stream as `noisy_sessions_weigh_less_and_misfit_widens_intervals` (its misfit case).
    for _ in 0..(4 * 40 + 5) * 6 { rng.unit(); }
    let fs: Vec<Factor> = ["vm.a", "vm.b", "cpu.c", "cpu.d"].iter().map(|k| fac(k, "0", &["1"])).collect();
    let tru = |c: &Cfg| { let on = |k: &str| c.iter().any(|(a, _)| a == k); if on("vm.a") && on("vm.b") { 0.3 } else { 0.0 } };
    let mut d = design(&fs, 160, &mut rng, &Mix { cluster: 0.5, cluster_k: (2, 3), spread_k: (1, 3), crowd: 0.0, crowd_k: (2, 3) }, &[]);
    for _ in 0..20 { d.push(Vec::new()); }
    let rows = rows_of(&d, tru, &mut rng, 0.01);
    let ps = PhaseSet::build_with(fs.clone(), rows, Some(1)).unwrap();
    let mut fit = Arc::try_unwrap(ps.fit_obj(0, None, 2).unwrap()).expect("one owner");
    fit.var_scale = 1.5; // the calibration a fit can ask for, whatever this one did
    let fit = Arc::new(fit);
    let m = Model::new(ps.space.clone(), [Some(fit.clone()), None, None, None], [1.0, 0.0, 0.0, 0.0]).unwrap();
    let j = joint_of(m.clone());
    let keys: Vec<String> = fs.iter().map(|f| f.key.clone()).collect();
    let cands = vec![vec![("0".to_string(), 0.0), ("1".to_string(), 0.0)]; 4];
    let p = Problem::new(&j, keys, cands, Vec::new(), RISK_Z, 0.03, Vec::new());
    let cfg = vec![c("vm.a", "1"), c("cpu.c", "1")];
    let func = j.feats_raw(&cfg, 0);
    let (mean, var, proj) = m.post(&func);
    let sd = var.sqrt();
    let t = Target { i: 0, alt: 1, pair: None, mean, sd, pwrong: norm_cdf(-(mean - 0.03).abs() / sd), margin: 0.03, func, proj };
    let s2 = fit.sigma().powi(2);
    let after = var - p.shrink(std::slice::from_ref(&t), &cfg)[0];
    let want = var * s2 / (s2 + var);
    assert!((after - want).abs() < 1e-9 * (1.0 + want), "after {after} want {want} (var {var}, scale {})", fit.var_scale);
    // The unscaled run terms gave another answer: the bug this replaces.
    let raw = var / fit.var_scale;
    let old_after = var - raw * raw / (s2 + raw);
    assert!((old_after - want).abs() > 1e-3 * want, "{old_after} vs {want}");
    // Expected drop of a wrong call: positive, at most the chance itself; a run that measures
    // the contrast is worth more than one that does not touch it.
    let a = p.acquisition(std::slice::from_ref(&t), &[cfg.clone(), vec![c("cpu.d", "1")]], Worth::Calls);
    assert!(a[0] > 0.0 && a[0] <= t.pwrong + 1e-12 && a[0] > a[1], "{a:?} (pwrong {})", t.pwrong);
    // A contrast right on its margin (pwrong 0.5) still gains from a run (preposterior mean move).
    let on = Target { mean: 0.03, pwrong: 0.5, ..t };
    assert!(on.pwrong_after(on.sd * on.sd * 0.25) < 0.45);
}
#[test]
fn noisy_sessions_weigh_less_and_misfit_widens_intervals() {
    let mut rng = Rng::new(17);
    let gauss = |rng: &mut Rng| (0..6).map(|_| rng.unit()).sum::<f64>() - 3.0;
    let mut refs: Vec<(u64, f64)> = Vec::new();
    for s in 0..4u64 { for _ in 0..40 { refs.push((s, 0.01 * gauss(&mut rng) * if s == 3 { 3.0 } else { 1.0 })); } }
    for _ in 0..5 { refs.push((9, 0.02 * gauss(&mut rng))); }
    let f = session_noise_factors(refs.into_iter());
    assert!(f[&3] < 0.3, "40 references at 3x the scatter: {f:?}");
    assert!((0..3).all(|s| f[&s] > 0.8), "typical sessions keep their weight: {f:?}");
    assert!(f[&9] > 0.6, "5 references are not enough to condemn a session: {f:?}");
    assert!(session_noise_factors([(1u64, 0.1), (1, 0.2)].into_iter()).is_empty());
    // Truth has a pure pair effect; a mains-only model cannot express it and must say so.
    let fs: Vec<Factor> = ["vm.a", "vm.b", "cpu.c", "cpu.d"].iter().map(|k| fac(k, "0", &["1"])).collect();
    let tru = |c: &Cfg| { let on = |k: &str| c.iter().any(|(a, _)| a == k); if on("vm.a") && on("vm.b") { 0.3 } else { 0.0 } };
    let mut d = design(&fs, 160, &mut rng, &Mix { cluster: 0.5, cluster_k: (2, 3), spread_k: (1, 3), crowd: 0.0, crowd_k: (2, 3) }, &[]);
    for _ in 0..20 { d.push(Vec::new()); }
    let rows = rows_of(&d, tru, &mut rng, 0.01);
    let mains = PhaseSet::build_with(fs.clone(), rows.clone(), Some(1)).unwrap().fit_obj(0, None, 2).unwrap();
    let pairs = PhaseSet::build_with(fs, rows, Some(2)).unwrap().fit_obj(0, None, 2).unwrap();
    // The misfit shows in the noise or in the scale; both widen the intervals, which then hold.
    let spread = |f: &Fit| f.sigma() * f.var_scale.sqrt();
    assert!(spread(&mains) > 0.05 && spread(&mains) > 8.0 * spread(&pairs), "misspecified: {} vs {}", spread(&mains), spread(&pairs));
    assert!(mains.cover90 > 0.85, "misspecified: {}", mains.cover90);
    assert!(pairs.var_scale < 1.15, "well specified: {}", pairs.var_scale);
}

/// Experimental sample must remain stable and retain both reference and changed runs.
#[test]
fn coarse_search_sampling_keeps_sessions_and_references_deterministically() {
    let obs: Vec<Obs> = (0..600).map(|i| Obs {
        x: if i % 3 == 0 { PCfg::default() } else { PCfg(vec![(0, vec![(0, 1.0)])]) },
        sess: i % 8, whole: i % 8, pos: i as f64 / 600.0, t: i as f64,
        w: 1.0 + (i % 7) as f64 / 10.0, y: 0.01 * i as f64, tc: 0.0, budget: 0.0, lim: 0.0 }).collect();
    let first = coarse_observations(&obs, 80);
    let second = coarse_observations(&obs, 80);
    assert_eq!(first.len(), 80);
    assert_eq!(first.iter().map(|r| r.t).collect::<Vec<_>>(), second.iter().map(|r| r.t).collect::<Vec<_>>());
    for session in 0..8 {
        assert!(first.iter().any(|r| r.sess == session && r.x.is_empty()));
        assert!(first.iter().any(|r| r.sess == session && !r.x.is_empty()));
    }
}

/// Fit time at the size of a large calibration (`cargo test --release -- --ignored --nocapture perf`).
#[test]
#[ignore]
fn perf_realistic_size() {
    let factors: Vec<Factor> = (0..46).map(|i| {
        let key = format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" });
        if i % 3 == 0 { fac(&key, "10", &["5", "20", "40", "80"]) } else { fac(&key, "a", &["b", "c"]) }
    }).collect();
    for (n, mix) in [(240, Mix::lean()), (600, Mix { cluster: 0.3, cluster_k: (2, 5), spread_k: (4, 9), crowd: 0.25, crowd_k: (8, 16) }),
                     (1000, Mix { cluster: 0.25, cluster_k: (2, 6), spread_k: (4, 10), crowd: 0.35, crowd_k: (10, 23) })] {
        let mut rng = Rng::new(9);
        let d = design(&factors, n, &mut rng, &mix, &[]);
        let rows: Vec<Row> = d.iter().enumerate().map(|(i, c)| Row { cfg: c.clone(), y: [rng.unit() * 0.1, rng.unit() * 0.1, f64::NAN, 0.0], w: 1.0,
            sess: (i / 200) as u64, pos: (i % 200) as f64 / 200.0, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }).collect();
        let t = std::time::Instant::now();
        let ps = PhaseSet::build(factors.clone(), rows).unwrap();
        let t1 = t.elapsed();
        let f0 = ps.fit_obj(0, None, 1).unwrap();
        let t2 = t.elapsed();
        let f1 = ps.fit_obj(1, Some(f0.start), 0).unwrap();
        let t3 = t.elapsed();
        let m = Model::new(ps.space.clone(), [Some(f0), Some(f1), None, None], [1.0, 0.6, 0.0, 0.0]).unwrap();
        let j = Joint::new(None, Some(m), None, 0.5);
        let cfg: Cfg = d[3].clone();
        let t4 = std::time::Instant::now();
        let mut acc = 0.0;
        for _ in 0..2000 { acc += j.mean(&cfg); }
        let t5 = t4.elapsed();
        for _ in 0..50 { acc += j.eval(&cfg).1; }
        eprintln!("rows {n} order {} | build {t1:?} | fit+search {:?} | refit fixed {:?} | 2000 means {t5:?} | 50 vars {:?} ({acc:.3})",
                  ps.space.order, t2 - t1, t3 - t2, t4.elapsed() - t5);
    }
}

/// Where a phase fit's time goes, and what a cache or a worker pool could save at most.
#[test]
#[ignore]
fn perf_shares() {
    let factors: Vec<Factor> = (0..46).map(|i| fac(&format!("{}.k{i}", if i % 2 == 0 { "vm" } else { "cpu" }), "a", &["b", "c"])).collect();
    for n in [240, 600, 1000] {
        let mut rng = Rng::new(9);
        let rows: Vec<Row> = design(&factors, n, &mut rng, &Mix::lean(), &[]).into_iter().enumerate().map(|(i, cfg)| Row { cfg,
            y: std::array::from_fn(|_| rng.unit() * 0.1), w: 1.0, sess: (i * 8 / n) as u64, pos: 0.5, t: i as f64 * 6.0, tc: 0.0, budget: 0.0 }).collect();
        let ps = PhaseSet::build(factors.clone(), rows).unwrap();
        let obs = ps.obs(Some(0));
        // The best of three: what the step costs, not what else the machine did.
        let best = |f: &dyn Fn()| (0..3).map(|_| { let t = std::time::Instant::now(); f(); t.elapsed().as_secs_f64() * 1e3 }).fold(f64::MAX, f64::min);
        let full = ps.fit_obj(0, None, 1).unwrap();
        let t_full = best(&|| { ps.fit_obj(0, None, 1); });
        let t_known = best(&|| { fit_core(ps.space.clone(), &obs, None, 0, Some(&full.meta())); });
        let t_kernel = best(&|| { kernel_parts_in(&ps.space, &obs, None); });
        let mut k = vec![0.0; obs.len() * obs.len()];
        for i in 0..obs.len() { for j in 0..=i { k[i * obs.len() + j] = full.l[lower_offset(i) + j]; } }
        let alpha: Vec<f64> = obs.iter().map(|o| o.y).collect();
        let t_loso = best(&|| { loso(&k, obs.len(), &alpha, &obs, &obs.iter().map(|o| o.y).collect::<Vec<_>>(), 0.0); });
        // A positive definite matrix of the same size, factorised from scratch.
        let spd: Vec<f64> = (0..k.len()).map(|q| { let (i, j) = (q / obs.len(), q % obs.len()); if i == j { 2.0 } else { 1.0 / (1.0 + i.abs_diff(j) as f64) } }).collect();
        let t_chol = best(&|| { assert!(chol(&mut spd.clone(), obs.len())); });
        eprintln!("rows {n}: full fit {t_full:.1} ms (kernels {t_kernel:.1}, one factorisation {t_chol:.1}, left-out sessions {t_loso:.1}), kept hyperparameters {t_known:.1} ms");
    }
    let t = std::time::Instant::now();
    for _ in 0..1000 { crate::par::map(crate::par::threads(), |i| i); }
    eprintln!("an empty parallel section on {} threads: {:.0} us", crate::par::threads(), t.elapsed().as_secs_f64() * 1e3);
}
