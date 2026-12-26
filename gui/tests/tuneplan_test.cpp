// The pure parts of the Experimental Optimize page: plans, words for effects, the catalogue and its search, the history.
#include "../src/effectwords.h"
#include "../src/knobcatalog.h"
#include "../src/tunehistory.h"
#include "../src/tuneplan.h"

#include <cstdio>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

using tuneplan::Live;
using tuneplan::Plan;

static void plans() {
    CHECK(tuneplan::same(60, "60") && tuneplan::same("60", 60) && tuneplan::same(true, "1") && tuneplan::same("0", false));
    CHECK(!tuneplan::same(60, "61") && !tuneplan::same("a", "b") && !tuneplan::same(true, "0") && !tuneplan::same(QJsonValue(), 0));

    // The built-in preset "Competitive" on an untouched dual-CCD Legion: 25 settings change, not every row of the table.
    struct Row { const char *key; QJsonValue wanted; const char *live; };
    const Row rows[] = {
        {"cpu.pstate_status", QJsonValue("active"), "active"},
        {"cpu.governor", QJsonValue("powersave"), "powersave"},
        {"cpu.epp", QJsonValue("performance"), "balance_performance"},
        {"cpu.epp_boost", QJsonValue("1"), "0"},
        {"cpu.boost", QJsonValue("1"), "1"},
        {"cpu.governor_ccd0", QJsonValue("powersave"), "powersave"},
        {"cpu.governor_ccd1", QJsonValue("powersave"), "powersave"},
        {"cpu.epp_ccd0", QJsonValue("performance"), "balance_performance"},
        {"cpu.epp_ccd1", QJsonValue("balance_power"), "balance_performance"},
        {"cpu.min_freq", QJsonValue("lowest_nonlinear"), "cpuinfo_min"},
        {"cpu.x3d_mode", QJsonValue("cache"), "frequency"},
        {"cpu.cstate_max", QJsonValue("1"), "all"},
        {"thp.enabled", QJsonValue("madvise"), "always"},
        {"thp.defrag", QJsonValue("defer+madvise"), "madvise"},
        {"thp.khugepaged_defrag", QJsonValue(qint64(0LL)), "1"},
        {"mm.lru_gen_min_ttl", QJsonValue(qint64(1000LL)), "0"},
        {"mm.ksm_run", QJsonValue(qint64(0LL)), "0"},
        {"vm.max_map_count", QJsonValue(qint64(2147483642LL)), "1048576"},
        {"vm.swappiness", QJsonValue(qint64(10LL)), "60"},
        {"vm.stat_interval", QJsonValue(qint64(10LL)), "1"},
        {"vm.page_cluster", QJsonValue(qint64(0LL)), "3"},
        {"kernel.split_lock_mitigate", QJsonValue(qint64(0LL)), "1"},
        {"kernel.watchdog", QJsonValue(qint64(0LL)), "1"},
        {"kernel.timer_migration", QJsonValue(qint64(0LL)), "1"},
        {"sched.preempt", QJsonValue("full"), "full"},
        {"sched.base_slice_ns", QJsonValue(qint64(1000000LL)), "2800000"},
        {"sched.min_base_slice_ns", QJsonValue(qint64(1000000LL)), "2800000"},
        {"blk.scheduler", QJsonValue("none"), "none"},
        {"pci.aspm", QJsonValue("performance"), "default"},
        {"snd.hda_power_save", QJsonValue(qint64(0LL)), "1"},
        {"usb.autosuspend", QJsonValue(qint64(-1LL)), "2"},
        {"gpu.amdgpu_dpm", QJsonValue("low"), "auto"},
        {"cpu.ccd_park", QJsonValue("frequency"), "none"}};
    tuneplan::System stock;
    Plan competitive{QStringLiteral("Competitive"), Plan::Replace, Plan::User, {}};
    for (const Row &r : rows) {
        const QString key = QString::fromLatin1(r.key);
        stock.insert(key, Live{QString::fromLatin1(r.live), QString::fromLatin1(r.live)});
        competitive.targets.append({key, r.wanted});
    }
    competitive.targets.append({QStringLiteral("kernel.numa_balancing"), 0});
    QStringList missing;
    const auto diff = tuneplan::changes(competitive, stock, &missing);
    CHECK(diff.size() == 25);
    CHECK(missing == QStringList{QStringLiteral("kernel.numa_balancing")});
    CHECK(tuneplan::needsTrial(competitive, diff));  // it parks a CCD

    // A value and back again is no change; a changed setting that goes back to stock is released, not written.
    tuneplan::System now{{"a", Live{"1", "1"}}, {"b", Live{"5", "3", true}}, {"c", Live{"9", "7", true}}, {"d", Live{"4", "2"}},
                         {"rf.wlan", Live{"0", "1", true, true, false, true}}, {"gone", Live{"1", "2", true, false}}};
    Plan mine;
    mine.targets = {{"a", 1}, {"b", 3}, {"d", "2"}};
    const auto partial = tuneplan::changes(mine, now);
    CHECK(partial.size() == 2 && partial[0].key == "b" && partial[0].toStock && partial[1].key == "d");
    const QJsonObject req = tuneplan::request(mine, partial, now, 0);
    CHECK(req["release"].toArray() == QJsonArray{"b"} && req["values"].toObject() == (QJsonObject{{"d", "2"}}));
    CHECK(!req.contains("trial_ms") && !req.contains("preset") && !req.contains("origin"));
    CHECK(!tuneplan::needsTrial(mine, partial));
    mine.origin = Plan::Autotune;
    CHECK(tuneplan::needsTrial(mine, partial) && tuneplan::request(mine, partial, now, 20000)["trial_ms"].toInt() == 20000);

    // A whole state: what Centurion changed and the plan leaves out goes back, the radio stays as it is.
    Plan whole{QStringLiteral("P"), Plan::Replace, Plan::User, {{"b", 5}}};
    const auto back = tuneplan::changes(whole, now);
    CHECK(back.size() == 1 && back[0].key == "c" && back[0].toStock && back[0].to == QJsonValue("7"));

    // Shadowed rows are decided by another setting, unknown values are written.
    now["a"].shadowed = true;
    now["d"].now = QJsonValue();
    Plan odd;
    odd.targets = {{"a", 2}, {"d", 6}};
    const auto rest = tuneplan::changes(odd, now);
    CHECK(rest.size() == 1 && rest[0].key == "d" && rest[0].unknown);

    // A preset made of this state holds what is away from stock and what the edited preset names.
    now["a"].shadowed = false;
    now["d"].now = "2";
    Plan edit;
    edit.targets = {{"a", 8}};
    const QJsonObject kept = tuneplan::saved(tuneplan::changes(edit, now), now, {"d"});
    CHECK(kept == (QJsonObject{{"a", 8}, {"b", "5"}, {"c", "9"}, {"d", "2"}}));
}

static void shadowed() {
    const auto table = tuneplan::shadows(QJsonArray{
        QJsonObject{{"global", "blk.scheduler"}, {"when", QJsonValue::Null}, {"keys", QJsonArray{"blk.nvme1.scheduler", "blk.nvme2.scheduler"}}},
        QJsonObject{{"global", "cpu.dynamic_epp"}, {"when", "enabled"}, {"keys", QJsonArray{"cpu.epp"}}}});
    const tuneplan::System machine{{"blk.scheduler", Live{"none", "none"}}, {"blk.nvme1.scheduler", Live{"none", "none"}}, {"blk.nvme2.scheduler", Live{"none", "none"}},
                                   {"cpu.dynamic_epp", Live{"disabled", "disabled"}}, {"cpu.epp", Live{"power", "power"}}};
    const auto keys = [&](const Plan &plan, tuneplan::System now) {
        tuneplan::cover(plan, now, table);
        QStringList out;
        for (const auto &c : tuneplan::changes(plan, now)) out << c.key;
        return out;
    };
    // The helper writes one of these two.
    Plan preset{QStringLiteral("P"), Plan::Replace, Plan::User, {{"blk.nvme1.scheduler", "kyber"}, {"blk.scheduler", "bfq"}}};
    CHECK(keys(preset, machine) == QStringList{"blk.scheduler"});
    // Sent whole: the wide setting decides also when it is in place already.
    preset.targets[1].value = "none";
    CHECK(keys(preset, machine).isEmpty());
    // Of a partial plan only the differences are sent, so there it decides over nothing.
    preset.kind = Plan::Partial;
    CHECK(keys(preset, machine) == QStringList{"blk.nvme1.scheduler"});
    preset.targets[1].value = "bfq";
    CHECK(keys(preset, machine) == QStringList{"blk.scheduler"});
    // One that is released is not among the values either.
    tuneplan::System held = machine;
    held["blk.scheduler"] = Live{"bfq", "none", true};
    preset.targets[1] = {"blk.scheduler", {}, true};
    CHECK(keys(preset, held) == (QStringList{"blk.nvme1.scheduler", "blk.scheduler"}));
    // `when`: only at that value.
    CHECK(keys({{}, Plan::Replace, Plan::User, {{"cpu.dynamic_epp", "enabled"}, {"cpu.epp", "performance"}}}, machine) == QStringList{"cpu.dynamic_epp"});
    CHECK(keys({{}, Plan::Replace, Plan::User, {{"cpu.dynamic_epp", "disabled"}, {"cpu.epp", "performance"}}}, machine) == QStringList{"cpu.epp"});
    // Left out of the plan and changed before: the wide setting is written over it, so it does not go back.
    held = machine;
    held["blk.nvme2.scheduler"] = Live{"kyber", "none", true};
    CHECK(keys({{}, Plan::Replace, Plan::User, {{"blk.scheduler", "bfq"}}}, held) == QStringList{"blk.scheduler"});
    // Nor is it saved in a preset beside the one that decides.
    const Plan wide{{}, Plan::Partial, Plan::User, {{"blk.scheduler", "bfq"}}};
    tuneplan::cover(wide, held, table);
    CHECK(tuneplan::saved(tuneplan::changes(wide, held), held, {}) == (QJsonObject{{"blk.scheduler", "bfq"}}));
}

static void words() {
    using namespace effectwords;
    CHECK(judge({0.07, 0.005}, KNOB) == (Verdict{3, false}) && judge({-0.03, 0.005}, KNOB) == (Verdict{-2, false}) && judge({0.01, 0.002}, KNOB) == (Verdict{1, false}));
    CHECK(judge({0.004, 0.001}, KNOB) == Verdict{} && judge({0.01, 0.01}, KNOB) == Verdict{});
    CHECK(judge({0.01, 0.05}, KNOB) == (Verdict{0, true}));
    CHECK(judge({0.07, 0.005}, STATE).arrows == 2);
    CHECK(word({3, false}) == "very good" && word({-1, false}) == "slightly bad" && word({0, true}) == "unclear" && word({}) == "same");
    CHECK(share({0.3, 0}, STATE) == 1 && share({-0.05, 0}, KNOB) == -0.5);
    const Effects e = read(QJsonObject{{"latency", QJsonArray{0.05, 0.005}}, {"power", QJsonArray{-0.02, 0.004}}, {"memory", QJsonValue::Null}});
    CHECK(e[0] && !e[1] && e[2] && !e[3]);
    CHECK(forecast(e) == "latency improves, power use rises a little");
    CHECK(forecast({}) == "no measurable difference expected");
    CHECK(character(e) == "Latency good, Power slightly bad");
    CHECK(std::abs(sum(e, e)[0]->mean - 0.1) < 1e-9 && !sum(e, e)[1]);
}

static void catalogue() {
    using namespace knobcatalog;
    QSet<QString> keys;
    for (const Entry &e : ENTRIES) {
        CHECK(!keys.contains(QLatin1String(e.key)) && *e.title && *e.brief && (e.level == 1 || e.level == 2));
        keys.insert(QString::fromLatin1(e.key));
        CHECK(section(QString::fromLatin1(e.key)) < int(std::size(SECTIONS)) - 1);
    }
    CHECK(baseKey("blk.nvme1.scheduler") == "blk.scheduler" && baseKey("pm.nvme2_latency_us") == "pm.nvme_latency_us" && baseKey("pm.nvme_latency_us") == "pm.nvme_latency_us");
    CHECK(title("blk.nvme1.scheduler") == "Disk queue order · nvme1" && title("no.such").isEmpty());
    const auto found = [&keys](const char *query) {
        QStringList out;
        for (const QString &k : std::as_const(keys))
            if (rank(Searchable::of(k, title(k), k, brief(k), QStringLiteral("/proc/sys/") + QString(k).replace('.', '/')), QString::fromUtf8(query))) out << k;
        out.sort();
        return out;
    };
    CHECK(!found("takılma").isEmpty() && found("takılma") == found("takilma") && found("takılma") == found("stutter"));
    CHECK(found("ses çıtırtısı").isEmpty() == false && found("ses çıtırtısı").contains("snd.hda_power_save"));
    CHECK(found("vm.swappiness") == QStringList{"vm.swappiness"} && found("swappiness zram").contains("vm.swappiness") && found("xyzzy").isEmpty() && found("  ").isEmpty());
    CHECK(rank(Searchable::of("vm.swappiness", "Swap tendency", "", "", ""), "swap") > rank(Searchable::of("vm.page_cluster", "Read-ahead", "", "", ""), "swap"));
}

static void history() {
    using namespace tunehistory;
    const QList<Record> r = parse(
        R"({"t":10,"boot":"old","op":"boot","source":"boot","preset":"P","ok":true,"changes":[["a","0","1"]],"refused":[]})" "\n"
        "garbage\n"
        R"({"t":20,"boot":"now","op":"apply","source":"user","ok":true,"changes":[["a","1","2"],["b",null,"9"]],"refused":["c"]})" "\n"
        R"({"t":30,"boot":"now","op":"trial","source":"trial","ok":true,"changes":[["a","2","3"],["d","7","8"]],"refused":[],"trial":"x"})" "\n");
    CHECK(r.size() == 3 && r[0].when == 30 && r[2].preset == "P" && r[1].refused == QStringList{"c"});
    CHECK(last(r, "now") == 0 && last(r, "other") == -1);
    const auto oldest = before(r, 1, "now");
    CHECK(oldest.targets.size() == 2 && oldest.targets[0].key == "a" && oldest.targets[0].value == QJsonValue("1") && oldest.targets[1].key == "d");
    CHECK(before(r, 0, "now").targets.size() == 2 && before(r, 2, "now").targets.size() == 1);
    CHECK(who(r[0]) == Who::Guard && who(r[1]) == Who::You && who(r[2]) == Who::Boot);

    // "Take back now" is the user's own; the deadline is not.
    Record mine = r[0];
    mine.op = "tune_revert";
    CHECK(declined(mine) && who(mine) == Who::You && !declined(r[0]));

    // A comparison with stock stands in its place and is nothing to take back.
    const auto measured = [](int t, bool complete, bool passed, double lo, double hi) {
        return QJsonObject{{"t", t}, {"preset", "P"}, {"goal", "gaming"}, {"boot_id", "now"}, {"complete", complete}, {"passed", passed}, {"decision_ci", QJsonArray{lo, hi}}};
    };
    CHECK(verdict(measured(1, true, true, 0.01, 0.03)) == Verdict::Better && verdict(measured(1, true, false, -0.03, -0.01)) == Verdict::Worse);
    CHECK(verdict(measured(1, true, false, -0.01, 0.01)) == Verdict::Same && verdict(measured(1, false, false, 0.01, 0.03)) == Verdict::Unfinished);
    CHECK(verdict(QJsonObject{{"complete", true}, {"passed", true}, {"decision_ci", QJsonValue::Null}}) == Verdict::Unfinished);
    QList<Record> all = r;
    addVerifications(all, {measured(5, true, true, 0.01, 0.03), measured(25, true, true, 0.01, 0.03), measured(40, true, true, 0.01, 0.03), QJsonObject{{"t", 50}}});
    CHECK(all.size() == 6 && isVerification(all[0]) && all[1].when == 30 && isVerification(all[2]) && all[3].when == 20 && all[4].when == 10 && isVerification(all[5]));
    CHECK(last(all, "now") == 1 && last(all, "other") == -1 && who(all[0]) == Who::You);
    CHECK(before(all, 3, "now").targets.size() == 2 && before(all, 0, "now").targets.isEmpty());
    CHECK(presetBefore(all, 1, "now").isEmpty() && presetBefore(all, 3, "old") == "P" && presetBefore(all, 3, "now").isEmpty());
}

int main() {
    plans();
    shadowed();
    words();
    catalogue();
    history();
    return failures ? 1 : 0;
}
