#include "optimizetab_builtins.h"

#include "sysinfo.h"

#include <QJsonDocument>

// Templates only: values a machine does not offer are skipped on load. Keep
// the names valid for centurion-gamemode (letters, digits, space, _ - .).
static const Builtin BUILTINS[] = {
    {"amd", "Gaming X3D",
     QT_TRANSLATE_NOOP("OptimizeTab", "Full lutris-game-tune set plus X3D placement: game on the V-Cache CCD, IRQs and kernel work on the other one."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance","cpu.epp_boost":"1",
        "cpu.governor_ccd0":"powersave","cpu.governor_ccd1":"powersave","cpu.epp_ccd0":"performance","cpu.epp_ccd1":"balance_power",
        "cpu.boost":"1","cpu.min_freq":"lowest_nonlinear","cpu.x3d_mode":"cache",
        "thp.enabled":"madvise","thp.shmem_enabled":"advise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,
        "mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,"mm.ksm_run":0,"vm.max_map_count":2147483642,
        "vm.swappiness":10,"vm.compaction_proactiveness":5,"vm.watermark_boost_factor":15000,
        "vm.watermark_scale_factor":50,"vm.min_free_kbytes":262144,"vm.zone_reclaim_mode":0,
        "vm.page_lock_unfairness":1,"vm.stat_interval":10,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,
        "kernel.sched_autogroup":1,"kernel.cfs_bandwidth_slice_us":3000,
        "sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"sched.migration_cost_ns":500000,"sched.nr_migrate":32,
        "wq.cpumask":"frequency","irq.affinity":"frequency",
        "blk.scheduler":"none","pci.aspm":"performance","pci.latency_timer":"tuned",
        "snd.hda_power_save":0,"snd.hda_power_save_controller":"0","usb.autosuspend":-1,"gpu.amdgpu_dpm":"low"},
      "run":{"nice":-5,"autogroup":true,"affinity":"cache"}})"},
    {"amd", "Competitive",
     QT_TRANSLATE_NOOP("OptimizeTab", "Gaming X3D taken to the limit: frequency CCD parked (in game mode emptied, not taken offline), deep C-states off. Maximum determinism, most heat."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance","cpu.epp_boost":"1","cpu.boost":"1",
        "cpu.governor_ccd0":"powersave","cpu.governor_ccd1":"powersave","cpu.epp_ccd0":"performance","cpu.epp_ccd1":"balance_power",
        "cpu.min_freq":"lowest_nonlinear","cpu.x3d_mode":"cache","cpu.cstate_max":"1",
        "thp.enabled":"madvise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,"mm.lru_gen_min_ttl":1000,
        "mm.ksm_run":0,"vm.max_map_count":2147483642,"vm.swappiness":10,"vm.stat_interval":10,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,"kernel.timer_migration":0,
        "sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"blk.scheduler":"none","pci.aspm":"performance","snd.hda_power_save":0,"usb.autosuspend":-1,
        "gpu.amdgpu_dpm":"low","cpu.ccd_park":"frequency"},
      "run":{"nice":-10,"autogroup":true,"affinity":"cache"}})"},
    {"amd", "Low latency desktop",
     QT_TRANSLATE_NOOP("OptimizeTab", "Everyday responsiveness without the power cost: efficient floor clock, full preemption, no compaction stalls."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance",
        "cpu.min_freq":"lowest_nonlinear","thp.enabled":"madvise","thp.defrag":"defer+madvise",
        "mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,"vm.max_map_count":2147483642,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"sched.preempt":"full","snd.hda_power_save":0},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"amd", "Compile throughput",
     QT_TRANSLATE_NOOP("OptimizeTab", "Long parallel builds (emerge, kernel): frequency CCD preferred, throughput preemption, bigger slices."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance","cpu.epp_boost":"1","cpu.boost":"1",
        "cpu.x3d_mode":"frequency","cpu.smt":"on","cpu.ccd_park":"none","cpu.cstate_max":"all",
        "thp.enabled":"always","thp.defrag":"madvise","vm.swappiness":60,
        "sched.preempt":"lazy","sched.base_slice_ns":3000000,"sched.min_base_slice_ns":3000000,"sched.migration_cost_ns":500000,
        "wq.cpumask":"all","irq.affinity":"all","blk.scheduler":"mq-deadline"},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"amd", "CO validation",
     QT_TRANSLATE_NOOP("OptimizeTab", "For proving Curve Optimizer offsets: boost on, every idle state on (idle-to-boost transitions are where CO fails), MCE polled every 10 s."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance","cpu.boost":"1",
        "cpu.min_freq":"cpuinfo_min","cpu.cstate_max":"all","cpu.smt":"on","cpu.ccd_park":"none",
        "kernel.watchdog":1,"mce.check_interval":10},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"amd", "Quiet battery",
     QT_TRANSLATE_NOOP("OptimizeTab", "Unplugged: power EPP, no turbo, lowest floor clock, aggressive device power saving."),
     R"({"values":{
        "cpu.pstate_status":"active","cpu.governor":"powersave","cpu.epp":"power","cpu.boost":"0",
        "cpu.min_freq":"cpuinfo_min","cpu.cstate_max":"all","pci.aspm":"powersupersave",
        "snd.hda_power_save":1,"snd.hda_power_save_controller":"1","usb.autosuspend":2,
        "kernel.watchdog":1,"gpu.amdgpu_dpm":"auto","vm.stat_interval":10,
        "net.wol":"0","gpu.amdgpu_abm":3,
        "pm.ahci_runtime_timeout":15000,"pm.ahci_disk_runtime":"auto","pm.ahci_port_runtime":"auto","disk.apm_0":128,"disk.apm_1":128},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    // ── Intel (hybrid P/E-core) ──────────────────────────────────────────────
    {"intel", "Intel gaming hybrid",
     QT_TRANSLATE_NOOP("OptimizeTab", "lutris-game-tune set for a hybrid Intel CPU: P-cores on performance EPP, E-cores on balance_power, kernel work and IRQs steered to the E-cores."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance",
        "cpu.epp_pcore":"performance","cpu.epp_ecore":"balance_power","cpu.boost":"1","cpu.hwp_dynamic_boost":"1",
        "thp.enabled":"madvise","thp.shmem_enabled":"advise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,
        "mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,"mm.ksm_run":0,"vm.max_map_count":2147483642,
        "vm.swappiness":10,"vm.compaction_proactiveness":5,"vm.watermark_boost_factor":15000,
        "vm.watermark_scale_factor":50,"vm.min_free_kbytes":262144,"vm.zone_reclaim_mode":0,
        "vm.page_lock_unfairness":1,"vm.stat_interval":10,"vm.page_cluster":0,
        "kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,
        "kernel.sched_autogroup":1,"kernel.cfs_bandwidth_slice_us":3000,
        "sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"sched.migration_cost_ns":500000,"sched.nr_migrate":32,
        "wq.cpumask":"ecore","irq.affinity":"ecore",
        "blk.scheduler":"none","pci.aspm":"performance","pci.latency_timer":"tuned",
        "snd.hda_power_save":0,"snd.hda_power_save_controller":"0","usb.autosuspend":-1,
        "gpu.intel_slpc_profile":"power_saving"},
      "run":{"nice":-5,"autogroup":true,"affinity":"none"}})"},
    {"intel", "Intel competitive",
     QT_TRANSLATE_NOOP("OptimizeTab", "Intel gaming hybrid taken further: game pinned to the P-cores, every core on performance EPP, deep C-states off. Most deterministic, most heat."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"performance",
        "cpu.epp_pcore":"performance","cpu.epp_ecore":"balance_performance","cpu.boost":"1","cpu.hwp_dynamic_boost":"1",
        "cpu.cstate_max":"1","thp.enabled":"madvise","thp.defrag":"defer+madvise","thp.khugepaged_defrag":0,
        "mm.lru_gen_min_ttl":1000,"mm.ksm_run":0,"vm.max_map_count":2147483642,"vm.swappiness":10,"vm.stat_interval":10,
        "vm.page_cluster":0,"kernel.split_lock_mitigate":0,"kernel.watchdog":0,"kernel.numa_balancing":0,
        "kernel.timer_migration":0,"sched.preempt":"full","sched.base_slice_ns":1000000,"sched.min_base_slice_ns":1000000,"wq.cpumask":"ecore","irq.affinity":"ecore","blk.scheduler":"none","pci.aspm":"performance",
        "snd.hda_power_save":0,"usb.autosuspend":-1,"gpu.intel_slpc_profile":"power_saving"},
      "run":{"nice":-10,"autogroup":true,"affinity":"pcore"}})"},
    {"intel", "Intel low latency desktop",
     QT_TRANSLATE_NOOP("OptimizeTab", "Everyday responsiveness on Intel: balance_performance EPP, HWP dynamic boost, full preemption, no compaction stalls."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance","cpu.hwp_dynamic_boost":"1",
        "thp.enabled":"madvise","thp.defrag":"defer+madvise","mm.lru_gen":7,"mm.lru_gen_min_ttl":1000,
        "vm.max_map_count":2147483642,"vm.page_cluster":0,"kernel.split_lock_mitigate":0,"sched.preempt":"full",
        "snd.hda_power_save":0},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"intel", "Intel compile throughput",
     QT_TRANSLATE_NOOP("OptimizeTab", "Long parallel builds: every P- and E-core busy, balance_performance EPP, throughput preemption, bigger slices."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"balance_performance",
        "cpu.epp_pcore":"balance_performance","cpu.epp_ecore":"balance_performance","cpu.boost":"1",
        "cpu.ccd_park":"none","cpu.cstate_max":"all","thp.enabled":"always","thp.defrag":"madvise","vm.swappiness":60,
        "sched.preempt":"lazy","sched.base_slice_ns":3000000,"sched.min_base_slice_ns":3000000,"sched.migration_cost_ns":500000,
        "wq.cpumask":"all","irq.affinity":"all","blk.scheduler":"mq-deadline"},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
    {"intel", "Intel quiet battery",
     QT_TRANSLATE_NOOP("OptimizeTab", "Unplugged: power EPP, no turbo, E-cores capped by EPP, iGPU power saving, aggressive device power saving."),
     R"({"values":{
        "cpu.intel_pstate_status":"active","cpu.governor":"powersave","cpu.epp":"power","cpu.epp_pcore":"balance_power",
        "cpu.epp_ecore":"power","cpu.boost":"0","cpu.hwp_dynamic_boost":"0","cpu.min_freq":"cpuinfo_min",
        "cpu.cstate_max":"all","pci.aspm":"powersupersave","snd.hda_power_save":1,"snd.hda_power_save_controller":"1",
        "usb.autosuspend":2,"kernel.watchdog":1,"gpu.intel_slpc_profile":"power_saving",
        "vm.stat_interval":10,"net.wol":"0",
        "pm.ahci_runtime_timeout":15000,"pm.ahci_disk_runtime":"auto","pm.ahci_port_runtime":"auto","disk.apm_0":128,"disk.apm_1":128},
      "run":{"nice":0,"autogroup":true,"affinity":"none"}})"},
};

static bool builtinForThisCpu(const Builtin &b) {
    if (!b.vendor) return true;
    const QLatin1String v(b.vendor);
    return (v == QLatin1String("amd") && sysinfo::isAmd()) || (v == QLatin1String("intel") && sysinfo::isIntel());
}

const Builtin *builtin(const QString &name) {
    for (const Builtin &b : BUILTINS) if (builtinForThisCpu(b) && name == QLatin1String(b.name)) return &b;
    return nullptr;
}

QJsonObject builtinObject(const Builtin &b) {
    QJsonObject o = QJsonDocument::fromJson(QByteArray(b.json)).object();
    o["summary"] = QString::fromUtf8(b.summary);
    return o;
}

QStringList builtinNames() {
    QStringList out;
    for (const Builtin &b : BUILTINS) if (builtinForThisCpu(b)) out << QString::fromLatin1(b.name);
    return out;
}
