//! Read-only, versioned calibration diagnostics. All fitted quantities come
//! from the same phase models as the text report, never from a GUI approximation.
use super::*;
use std::collections::BTreeSet;


const HISTORY_LIMIT: usize = 100;
const EFFECT_LIMIT: usize = 2000;
const Z90: f64 = 1.644_853_626_951_472_2;

pub(super) fn signature_state(loaded: &calib::Loaded) -> (&'static str, Option<&str>) {
    match loaded {
        calib::Loaded::Ok(_) => ("current", None),
        calib::Loaded::Missing => ("missing", None),
        calib::Loaded::OtherHardware => ("other_hardware", None),
        calib::Loaded::FromBackup(_, why) => ("backup", Some(why)),
        calib::Loaded::Damaged(why) => ("damaged", Some(why)),
    }
}

fn finite(v: f64) -> Option<f64> {
    v.is_finite().then_some(v)
}

fn interval(mean: f64, variance: f64) -> Value {
    if !mean.is_finite() || !variance.is_finite() || variance < 0.0 {
        return Value::Null;
    }
    let sd = variance.sqrt();
    let (lo, hi) = (mean - Z90 * sd, mean + Z90 * sd);
    if !lo.is_finite() || !hi.is_finite() {
        return Value::Null;
    }
    json!({"mean":mean,"sd":sd,"lo90":lo,"hi90":hi})
}

fn progress_data(p: &Progress) -> Value {
    json!({"stage":format!("{:?}",p.stage()).to_lowercase(), "description":p.stage().what(),
           "runs":p.runs,"sessions":p.sessions,"least_measured":(p.main_min*10.0).round()/10.0,"pairs_twice_fraction":p.pairs2,
           "crowded":p.crowded,"crowd_target":p.crowd_need,"refined":p.refined,"numeric":p.numeric,
           "refine_done":p.refine_done,"line":p.line()})
}

fn recent(records: &[Value], keys: &[&str]) -> Value {
    let rows: Vec<Value> = records
        .iter()
        .skip(records.len().saturating_sub(HISTORY_LIMIT))
        .map(|r| {
            Value::Object(
                keys.iter()
                    .filter_map(|key| r.get(*key).map(|v| ((*key).to_owned(), v.clone())))
                    .collect(),
            )
        })
        .collect();
    json!({"total":records.len(),"records":rows})
}

/// The recorded sessions. `weak` is the count of a session's end and stays. `weak_now` counts by the rules of
/// today (`Calibration::run_weight`), and only the `kept` runs: the oldest ones leave the log.
fn quality_history(c: &Calibration) -> Value {
    let mut out = recent(&c.quality,&["t","sess","phase","bv","feature_flags","fast_runs","local_sensitivity","strategy","runs","refs","noise","weak","dropped","refused","ended_early","parasites","baseline_shift","preflight_retries","preflight_skips","restore_s","overrun_s"]);
    for q in out["records"].as_array_mut().into_iter().flatten() {
        let kept: Vec<_> = c.rows.iter().filter(|r| !r.field && q["sess"] == json!(r.sess) && q["phase"] == r.phase.name()).collect();
        q["weak_now"] = json!(kept.iter().filter(|r| c.run_weight(r) < 0.999).count());
        q["kept"] = json!(kept.len());
    }
    out
}

fn phase_report(c: &Calibration, ph: Phase) -> Value {
    let rows: Vec<_> = c
        .rows
        .iter()
        .filter(|r| r.phase == ph && !r.field)
        .collect();
    let active = c.model_bench_version(ph);
    let compatible = rows.iter().filter(|r| calib::protocol_compatible(ph, r.bv, false, active)).count();
    let sessions: BTreeSet<_> = rows.iter().map(|r| r.sess).collect();
    let counts: [usize; 4] =
        std::array::from_fn(|o| rows.iter().filter(|r| r.y[o].is_finite()).count());
    let mut result = json!({"phase":ph.name(),"rows":rows.len(),"sessions":sessions.len(),"objective_rows":counts,
                          "latest":rows.iter().map(|r|r.t).max(), "power_source":c.pwr_source(ph).map(|s|s.name()),
                          "benchmark_version":active,"compatible_design_rows":compatible,"incompatible_design_rows":rows.len()-compatible,
                          "weakened":c.weight_causes(ph).into_iter().map(|(cause,n,w)|json!({"cause":cause,"rows":n,"mean_factor":finite(w)})).collect::<Vec<_>>(),
                          "recovered":c.recovered(ph),"remeasure":[],"progress":null,"model":null,"effects":[],"effect_total":0,"interactions":[]});
    let Some(pf) = c.phase_fit(ph) else {
        return result;
    };
    let Some(m) = Model::new(pf.set.space.clone(), pf.fits.clone(), [1.0; 4]) else {
        return result;
    };
    let factors: Vec<_> = m
        .space
        .factors
        .iter()
        .filter(|f| !model::is_ctx(&f.key))
        .cloned()
        .collect();
    if !factors.is_empty() {
        result["progress"] = progress_data(&progress_for(c, ph, &factors, active));
    }
    let fits: Vec<_>=pf.fits.iter().zip(calib::OBJECTIVES).map(|(f,name)| f.as_ref().map_or(json!({"objective":name,"available":false}),|f|
        json!({"objective":name,"available":true,"nobs":f.nobs,"loo_r2":finite(f.loo_r2),"loo_rmse":finite(f.loo_rmse),
               "cover90":finite(f.cover90),"loso_r2":finite(f.loso_r2),"loso_cover90":finite(f.loso_cover),
               "variance_scale":finite(f.var_scale),"sd_multiplier":finite(f.var_scale.sqrt())}))).collect();
    result["remeasure"] = json!(calib::unpredicted(&pf.fits));
    result["model"] = json!({"rows":pf.set.nrows(),"order":m.space.order,"objectives":fits,
                            "reference_context":"phase_reference", "interval":"posterior_90", "units":"model_log_ratio"});
    // Apply the same conditional contrast test as autotune, to this single
    // phase at its reference context. No goal or historical hysteresis is implied.
    let joint = phase_joint(ph, m.clone(), Cfg::new());
    let mut effects = Vec::new();
    let mut total = 0usize;
    for f in &factors {
        let seen = centurion_helpers::autotune::assess_seen(&joint, &f.key);
        for val in &f.values {
            let Some(p) = m.space.parse(&[(f.key.clone(), val.clone())], true) else {
                continue;
            };
            total += 1;
            if effects.len() >= EFFECT_LIMIT {
                continue;
            }
            let func = model::Func::of(p);
            let objectives: Vec<_> = pf
                .fits
                .iter()
                .map(|fit| {
                    fit.as_ref()
                        .map_or(Value::Null, |fit| interval(fit.mean(&func), fit.var(&func)))
                })
                .collect();
            effects.push(json!({"key":f.key,"reference":f.reference,"value":val,"objectives":objectives,
                "seen":seen.verdict(),"seen_z":seen.z,"seen_tests":seen.tests,
                "seen_threshold":(seen.tests>0).then_some(seen.threshold),
                "unsafe":c.unsafe_cfg(&[(f.key.clone(),val.clone())]),"soft_unsafe":c.soft_unsafe_cfg(&[(f.key.clone(),val.clone())])}));
        }
    }
    result["effects"] = json!(effects);
    result["effect_total"] = json!(total);
    let mut interactions = Vec::new();
    for order in 2..=m.space.order.min(3) {
        for i in m
            .interactions(order as usize, 8)
            .into_iter()
            .filter(|i| i.mean.abs() > 1.5 * i.sd)
        {
            interactions.push(json!({"order":order,"knobs":i.knobs,"label":i.label(),"kind":i.kind(),
                                     "estimate":interval(i.mean,i.sd*i.sd),"per_objective":i.per_obj}));
        }
    }
    result["interactions"] = json!(interactions);
    result
}

fn verify_history(c: &Calibration) -> Value {
    recent(&c.verify,&["t","preset","goal","phase","phases","unmeasured_effects","rounds","planned_rounds","gain","ci95","objectives","objective_intervals","prediction_check","prediction_benchmark_match","bv","run_id","decision_ci","paired","skipped","weight_overrides","complete","passed","restore_confirmed","context_confirmed","coverage_confirmed","ended_early","oom_kills"])
}
pub(super) fn verify_data(c: &Calibration, status: &str, reason: Option<&str>) -> Value {
    json!({"schema":1,"kind":"verification_history","signature_status":status,"reason":reason,
           "generated_at":now(),"verify":verify_history(c)})
}

pub(super) fn show_data(c: &Calibration, status: &str, reason: Option<&str>) -> Value {
    let legacy = c.keys.iter().flat_map(|(key,groups)| groups.iter().flat_map(move |g| g.values.iter().flat_map(move |(value,s)| {
        Phase::ALL.into_iter().filter_map(move |ph|c.get_phase(key,&g.reference,value,ph).map(|m|json!({
            "key":key,"reference":g.reference,"value":value,"phase":ph.name(),"objectives":[m.lat,m.thr,m.pwr,m.mem],"n":m.n,"unsafe":s.unsafe_})))
    }))).take(EFFECT_LIMIT+1).collect::<Vec<_>>();
    let legacy_truncated = legacy.len() > EFFECT_LIMIT;
    let fp = &c.fingerprint;
    json!({"schema":1,"kind":"calibration_report","signature_status":status,"reason":reason,"generated_at":now(),
           "fingerprint":{"product":fp.product,"cpu":fp.cpu,"ram_mib":fp.ram_mib,"bios":fp.bios},
           "rows":c.rows.len(),"legacy_effects":&legacy[..legacy.len().min(EFFECT_LIMIT)],"legacy_truncated":legacy_truncated,"last_on_battery":c.on_battery,
           "migrated":c.migrated,"masked_battery_power_rows":c.masked_battery_power_rows,
           "phases":Phase::ALL.map(|ph|phase_report(c,ph)), "unsafe_sets":c.unsafe_sets,"soft_unsafe":c.soft_unsafe,
           "environment":{"sessions":c.sess_env.len(),"environments":c.envs.len(),"spread":c.env_spread().iter().map(|(w,n)|json!({"weight":w,"rows":n})).collect::<Vec<_>>()},
           "quality":quality_history(c),
           "baselines":recent(&c.baselines,&["t","sess","phase","cx","src","bv","m"]),
           "verify":verify_history(c),
           "predcheck":recent(&c.predcheck,&["t","sess","src","phase","goal","mu","sd","obs"]),
           "predcheck_summary":c.predcheck_summary(50).map(|(n,cov,pit)|json!({"n":n,"within_two_sd":cov,"pit":pit})),
           "evidence":c.evidence_lines()})
}

/// The measured context most like the present one: without root the live one cannot be read in full.
pub(super) fn live_context(c: &Calibration) -> String {
    let power=if centurion_helpers::power::on_ac()==Some(false) {"battery"} else {"ac"};
    c.context_like(centurion_helpers::calctx::current_profile().as_deref(),power).map_or_else(String::new,|d|Calibration::context_id(&d))
}

pub(super) fn plan_data(
    c: &Calibration,
    items: &[Item],
    skipped: &[(String, String)],
    scale: f64,
    budget: f64,
    dp: &Depth,
    progressive: bool,
    dir: &str,
    disk: &Result<String, String>,
    status: &str,
    models: bool,
) -> Value {
    let phases: Vec<_>=split(items,scale,budget).into_iter().map(|(ph,its,secs)|{
        let cost=est_secs(ph,union_benches(ph,&its),scale).max(1.0);
        let p=progress(c,ph,&mixed_factors(&its));
        let d=progressive.then(||Depth::progressive(p.stage(),its.len(),p.polish,surprise_rate(c,ph).is_some_and(|r|r>SURPRISE_HIGH)));
        json!({"phase":ph.name(),"knobs":its.len(),"seconds_per_run":cost,"budget_seconds":finite(secs),
               "max_runs":((secs/cost) as usize).clamp(12,dp.cap),"logged":c.rows.iter().filter(|r|r.phase==ph).count(),
               "benchmark_version":calib::bench_version(ph),"progress":progress_data(&p),"strategy":d.as_ref().map_or(dp.name,|d|d.name)})
    }).collect();
    let power=if centurion_helpers::power::on_ac()==Some(false) {"battery"} else {"ac"};
    let cx=live_context(c);
    if models { c.use_fit_store(); }
    let (groups,judged)=need::groups(c,items,&cx,models,scale);
    if models { c.save_fit_store(); }
    json!({"schema":1,"kind":"calibration_plan","groups":groups,"groups_by":if judged {"model"} else {"coverage"},"power":power,"signature_status":status,"progressive":progressive,"depth":dp.name,
           "budget_seconds":finite(budget),"items":items.iter().map(|i|json!({"phase":i.phase.name(),"key":i.key,"reference":i.reference,"values":i.values,
             "estimated_seconds":i.secs,"coverage":(c.coverage_for(&i.key,i.phase,calib::bench_version(i.phase))*10.0).round()/10.0})).collect::<Vec<_>>(),
           "phases":phases,"skipped":skipped.iter().map(|(key,reason)|json!({"key":key,"reason":reason})).collect::<Vec<_>>(),
           "storage":{"directory":dir,"device":disk.as_ref().ok(),"error":disk.as_ref().err(),
             // For the daily write limit: what the storage suite wrote today and what one run writes.
             "written_today":c.io_days.get(&today()).copied().unwrap_or(0)+calib::IoLedger::load(calib::IO_LEDGER).map_or(0, |l| l.written(today())),
             "run_bytes":io_run_bytes(IO_SIZE)}})
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn verify_history_is_read_only_and_preserves_old_unknowns() {
        let mut c=Calibration::default();
        c.verify.push(json!({"preset":"old","objectives":{"latency":[0.03,0.01]}}));
        c.verify.push(json!({"preset":"new","run_id":"0123456789abcdef0123456789abcdef",
            "objective_intervals":{"latency":{"mean":0.05,"se":0.01,"ci":[0.01,0.09],"blocks":4,"level":0.95},"power":null},
            "prediction_check":{"state":"surprise"},"passed":false,"complete":true}));
        let history=verify_data(&c,"current",None);
        assert_eq!(history["kind"],"verification_history");
        assert!(history.get("phases").is_none()); // no model fits needed
        let rows=history["verify"]["records"].as_array().unwrap();
        assert_eq!(rows.len(),2);
        assert!(rows[0].get("objective_intervals").is_none());
        assert_eq!(rows[1]["objective_intervals"]["latency"]["blocks"],4);
        assert!(rows[1]["objective_intervals"]["power"].is_null());
        assert_eq!(rows[1]["prediction_check"]["state"],"surprise");
        assert_eq!(rows[1]["run_id"],"0123456789abcdef0123456789abcdef");
    }
    #[test]
    fn empty_and_legacy_have_no_invented_model_or_intervals() {
        let c = Calibration::default();
        let r = show_data(&c, "missing", None);
        assert_eq!(r["schema"], 1);
        assert_eq!(r["signature_status"], "missing");
        for ph in r["phases"].as_array().unwrap() {
            assert!(ph["model"].is_null());
            assert_eq!(ph["effects"], json!([]));
        }
        let c = Calibration::from_json(
            &json!({"version":10,"keys":{"vm.swappiness":[{"reference":"60","values":{"10":{"idle":[{"lat":0.1,"n":3}]}}}]}}),
        );
        let r = show_data(&c, "current", None);
        assert_eq!(r["legacy_effects"][0]["objectives"][0], 0.1);
        assert!(r["phases"][0]["model"].is_null());
    }
    #[test]
    fn fitted_report_has_loso_and_posterior_intervals() {
        let mut c = Calibration::default();
        c.refs.insert("vm.swappiness".into(), "60".into());
        c.kernel = "6.18.0".into();
        for i in 0..32u64 {
            let changed = i % 2 == 0;
            c.rows.push(Row {
                phase: Phase::Idle,
                sess: 1 + i / 16,
                pos: (i % 16) as f64 / 16.0,
                t: 100 + i,
                kernel: c.kernel.clone(),
                cfg: if changed {
                    vec![("vm.swappiness".into(), "10".into())]
                } else {
                    vec![]
                },
                y: [
                    if changed { 0.08 } else { 0.0 } + (i % 5) as f64 * 0.002,
                    f64::NAN,
                    f64::NAN,
                    f64::NAN,
                ],
                w: 1.0,
                bv: calib::bench_version(Phase::Idle),
                tc: f64::NAN,
                ..Default::default()
            });
        }
        let r = show_data(&c, "current", None);
        let phase = &r["phases"][0];
        assert_eq!(phase["sessions"], 2);
        assert!(
            phase["model"]["objectives"][0]["loso_cover90"].is_number(),
            "{phase}"
        );
        assert_eq!(phase["model"]["objectives"][1]["available"], false);
        let e = &phase["effects"][0];
        let v = &e["objectives"][0];
        assert!(v["mean"].as_f64().unwrap() > 0.0);
        assert!(v["lo90"].as_f64().unwrap() <= v["mean"].as_f64().unwrap());
        assert!(v["hi90"].as_f64().unwrap() >= v["mean"].as_f64().unwrap());
        assert!(e["objectives"][1].is_null());
        assert!(e["seen_tests"].as_u64().unwrap() > 0);
    }
    #[test]
    fn estimate_and_missing_values() {
        let r = interval(0.1, 0.04);
        assert!((r["lo90"].as_f64().unwrap() - (0.1 - Z90 * 0.2)).abs() < 1e-10);
        assert!(interval(f64::NAN, 1.0).is_null());
        assert!(interval(0.0, -1.0).is_null());
        assert_eq!(finite(f64::NAN), None);
    }
    /// The same file is read by the window's own count (gui/tests/calibrationcoverage_test.cpp).
    #[test]
    fn a_session_says_how_many_of_its_kept_runs_are_weak_now() {
        let v: Value = serde_json::from_str(include_str!("../../../tests/fixtures/weak-now.json")).unwrap();
        let r = show_data(&Calibration::from_json(&v), "current", None);
        let records = r["quality"]["records"].as_array().unwrap();
        let expected = v["expected"].as_array().unwrap();
        assert_eq!(records.len(), expected.len());
        for ((q, e), stored) in records.iter().zip(expected).zip(v["quality"].as_array().unwrap()) {
            assert_eq!((&q["kept"], &q["weak_now"], &q["weak"]), (&e["kept"], &e["weak_now"], &stored["weak"]), "{q}");
        }
    }
    #[test]
    fn bounded_history_and_list_contract() {
        let mut c = Calibration::default();
        for i in 0..120 {
            c.quality
                .push(json!({"sess":i,"parasites":{"cpu":2},"baseline_shift":[{"rel":0.1}]}));
        }
        let r = show_data(&c, "backup", Some("damaged"));
        assert_eq!(r["quality"]["total"], 120);
        assert_eq!(r["quality"]["records"][0]["sess"], 20);
        assert_eq!(r["quality"]["records"][99]["parasites"]["cpu"], 2);
        c.baselines = (0..130).map(|i| json!({"t":1000+i,"sess":i,"phase":"idle","src":"rapl","m":{"lat":[1.5,0.02]},"extra":1})).collect();
        let r = show_data(&c, "current", None);
        assert_eq!(r["baselines"]["total"], 130);
        assert_eq!(r["baselines"]["records"].as_array().unwrap().len(), HISTORY_LIMIT);
        assert_eq!(r["baselines"]["records"][0]["sess"], 30);
        assert_eq!(r["baselines"]["records"][99]["m"]["lat"], json!([1.5, 0.02]));
        assert!(r["baselines"]["records"][0].get("extra").is_none());
        let items = vec![Item {
            key: "vm.swappiness".into(),
            phase: Phase::Idle,
            benches: Benches::default(),
            reference: "60".into(),
            values: vec!["10".into()],
            secs: 12.0,
        }];
        let d = Depth::pick(15.0, 1, None);
        let p = plan_data(
            &c,
            &items,
            &[("x".into(), "unavailable".into())],
            1.0,
            900.0,
            &d,
            true,
            "/var/tmp",
            &Err("off".into()),
            "current",
            false,
        );
        assert_eq!(p["items"][0]["values"], json!(["10"]));
        assert_eq!(p["items"][0]["estimated_seconds"], 12.0);
        assert_eq!(p["skipped"][0]["reason"], "unavailable");
    }
}
