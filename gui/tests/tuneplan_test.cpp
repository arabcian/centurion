// The pure parts of the Experimental Optimize page: plans, words for effects, the catalogue and its search, the history.
#include "../src/effectwords.h"
#include "../src/knobcatalog.h"
#include "../src/tunehistory.h"
#include "../src/tuneplan.h"

#include <QFile>
#include <QRegularExpression>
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
    CHECK(!tuneplan::needsTrial(diff));  // no row says it is risky
    stock[QStringLiteral("cpu.ccd_park")].risk = tuneplan::High;
    CHECK(tuneplan::needsTrial(tuneplan::changes(competitive, stock)));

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
    CHECK(!tuneplan::needsTrial(partial));
    mine.origin = Plan::Autotune;
    CHECK(!tuneplan::needsTrial(partial) && tuneplan::request(mine, partial, now, 20000)["trial_ms"].toInt() == 20000);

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
    CHECK(judge({0.004, 0.001}, KNOB) == Verdict{} && judge({0.01, 0.009}, KNOB) == Verdict{});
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
        CHECK(!keys.contains(QLatin1String(e.key)) && *e.brief && (e.level == 1 || e.level == 2));
        keys.insert(QString::fromLatin1(e.key));
        CHECK(section(QString::fromLatin1(e.key)) < int(std::size(SECTIONS)) - 1);
    }
    CHECK(baseKey("blk.nvme1.scheduler") == "blk.scheduler" && baseKey("pm.nvme2_latency_us") == "pm.nvme_latency_us" && baseKey("pm.nvme_latency_us") == "pm.nvme_latency_us");
    CHECK(baseKey("irq.nvme2") == "irq.nvme" && baseKey("irq.nvme") == "irq.nvme" && baseKey("pci.aspm_nvme1") == "pci.aspm_links" && baseKey("nvme2.temp_warn_c") == "nvme.temp_warn_c");
    CHECK(baseKey("pci.aspm_network") == "pci.aspm_network" && baseKey("irq.nvme1x") == "irq.nvme1x" && find("irq.nvme1") && section("nvme1.temp_warn_c") == section("nvme.temp_warn_c"));
    CHECK(title("blk.nvme1.scheduler") == "Disk queue order · NVMe 1" && title("no.such").isEmpty());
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
    // Lower case i written as i and a combining dot is another letter to a search.
    for (const Entry &e : ENTRIES) CHECK(!QString::fromUtf8(e.words).contains(QChar(0x0307)));
    CHECK(found("izin").contains("net.tcp_max_reordering") && found("ilk").contains("net.tcp_base_mss"));
    CHECK(rank(Searchable::of("vm.swappiness", "Swap tendency", "", "", ""), "swap") > rank(Searchable::of("vm.page_cluster", "Read-ahead", "", "", ""), "swap"));
}

/// Every row of the helper's table has a plain name of its own.
static void names(const QString &table) {
    using namespace knobcatalog;
    QFile file(table);
    CHECK(file.open(QIODevice::ReadOnly));
    const QString source = QString::fromUtf8(file.readAll());
    static const QRegularExpression row(QStringLiteral("\\bt\\(\\s*\"([a-z0-9_.]+)\",\\s*\"[A-Z][A-Za-z]+\","));
    // The helper names the very device in the label of these.
    static const QRegularExpression labelled(QStringLiteral("^(pci\\.link_cap|disk\\.apm_)\\d$"));
    QHash<QString, QString> owner;
    QSet<QString> used;
    int rows = 0;
    for (auto it = row.globalMatch(source); it.hasNext(); ++rows) {
        const QString key = it.next().captured(1), name = title(key);
        used.insert(baseKey(key));
        const bool good = find(key) && !brief(key).isEmpty() && name.isEmpty() == labelled.match(key).hasMatch() && (name.isEmpty() || !owner.contains(name));
        if (!good) std::fprintf(stderr, "%s: no entry, or the name \"%s\" is taken by %s\n", qPrintable(key), qPrintable(name), qPrintable(owner.value(name)));
        CHECK(good);
        owner.insert(name, key);
    }
    CHECK(rows >= 594);
    for (const Entry &e : ENTRIES) CHECK(used.contains(QLatin1String(e.key)));
    CHECK(title("f2fs.fs2.live.gc_idle") == "Cleaning while idle · F2FS 2" && title("zram.1_mem_limit_bytes") == "Most RAM used · zram 1");
    CHECK(baseKey("zram.writeback_batch") == "zram.writeback_batch" && baseKey("disk.apm_0") == "disk.apm" && section("f2fs.fs1.readdir_ra") == section("btrfs.discard_max_size"));
}

static void history() {
    using namespace tunehistory;
    const QList<Record> r = parse(
        R"({"t":10,"boot":"old","op":"boot","source":"boot","preset":"P","ok":true,"changes":[["a","0","1"]],"refused":[]})" "\n"
        "garbage\n"
        R"({"t":20,"boot":"now","op":"apply","source":"user","ok":true,"changes":[["a","1","2"],["b",null,"9"]],"refused":["c"]})" "\n"
        R"({"t":30,"boot":"now","op":"trial","source":"trial","ok":true,"changes":[["a","2","3"],["d","7","8"]],"refused":[],"trial":"x"})" "\n");
    CHECK(r.size() == 3 && r[0].when == 30 && r[2].preset == "P" && r[1].refused == QStringList{"c"});
    CHECK(last(r, "now") == 1 && last(r, "other") == -1);  // what a trial's end wrote is never "the last change"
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
    CHECK(last(all, "now") == 3 && last(all, "other") == -1 && who(all[0]) == Who::You);
    CHECK(before(all, 3, "now").targets.size() == 2 && before(all, 0, "now").targets.isEmpty());
    CHECK(presetBefore(all, 1, "now").isEmpty() && presetBefore(all, 3, "old") == "P" && presetBefore(all, 3, "now").isEmpty());

    // A trial of "Risky" that went back, on top of "Good": undoing must not bring the failed values again.
    const auto line = [](int t, const char *op, const char *source, const char *preset, const char *trial, const char *changes) {
        return QStringLiteral(R"({"t":%1,"boot":"now","op":"%2","source":"%3","preset":"%4","ok":true,"changes":%6,"refused":[],"trial":"%5"})" "\n").arg(t).arg(QLatin1String(op), QLatin1String(source), QLatin1String(preset), QLatin1String(trial), QLatin1String(changes)).toUtf8();
    };
    const QByteArray good = line(1, "apply", "user", "Good", "", R"([["a","1","2"]])");
    const QByteArray tried = line(2, "apply_preset", "user", "Risky", "T", R"([["a","2","9"],["b","0","5"]])");
    const QByteArray gone = line(3, "trial", "trial", "Risky", "T", R"([["a","9","2"],["b","5","0"]])");
    CHECK(last(parse(good + tried + gone), "now") == 2 && last(parse(tried + gone), "now") == -1);
    CHECK(last(parse(good + tried), "now") == 0 && presetBefore(parse(good + tried), 0, "now") == "Good");
    const auto later = parse(good + tried + gone + line(4, "apply", "user", "Next", "", R"([["a","2","3"]])"));
    CHECK(last(later, "now") == 0 && presetBefore(later, 0, "now") == "Good");
    // The guard took all of it back, or a part.
    CHECK(last(parse(good + line(2, "guard", "guard", "Good", "", R"([["a","2","1"]])")), "now") == -1);
    const QByteArray two = line(1, "apply", "user", "Two", "", R"([["a","1","2"],["b","0","5"]])");
    CHECK(last(parse(two + line(2, "guard", "guard", "Two", "", R"([["a","2","1"]])")), "now") == 1);
    // Undo can be undone.
    CHECK(last(parse(good + line(2, "apply", "undo", "", "", R"([["a","2","1"]])")), "now") == 0);
    CHECK(givenBefore(later, 0, "now", "a") == QJsonValue("2") && givenBefore(later, 3, "now", "a").isUndefined() && givenBefore(later, 0, "other", "a").isUndefined());
}

/// The level of a setting and of one value of it.
static void risks() {
    using namespace tuneplan;
    const auto level = [](const char *json) { return risk(QJsonDocument::fromJson(json).object()); };
    CHECK(level(R"({"key":"a","risk":0,"caution":true})") == Low && level(R"({"key":"cpu.ccd_park","risk":1})") == Medium && level(R"({"key":"a","risk":3})") == Critical);
    // A helper from before the levels: its warnings count as high.
    CHECK(level(R"({"key":"a","caution":true})") == High && level(R"({"key":"a","hotplug":true})") == High && level(R"({"key":"cpu.ccd_park"})") == High && level(R"({"key":"vm.swappiness"})") == Low);
    // Only some values are risky; the others are medium. What nobody can judge counts as risky.
    const QJsonObject words{{"values", QJsonArray{"full", 2}}}, above{{"above", 100}};
    CHECK(riskOf(High, words, "full") == High && riskOf(High, words, "2") == High && riskOf(High, words, "lazy") == Medium);
    CHECK(riskOf(Critical, above, 101) == Critical && riskOf(Critical, above, "100") == Medium && riskOf(High, {}, "x") == High && riskOf(Low, words, "full") == Low);

    // One plan: the level goes with each value, and the way back to stock is never risky.
    System now{{"a", Live{"1", "1"}}, {"b", Live{"9", "7", true}}};
    now["a"].risk = now["b"].risk = High;
    now["a"].riskWhen = QJsonObject{{"above", 5}};
    CHECK(!needsTrial(changes({{}, Plan::Partial, Plan::User, {{"a", 4}}}, now)) && needsTrial(changes({{}, Plan::Partial, Plan::User, {{"a", 6}}}, now)));
    CHECK(!needsTrial(changes({{}, Plan::Partial, Plan::User, {{"b", 7}}}, now)));
}

/// What the tray tells about, and what a partly kept trial leaves to undo.
static void news() {
    using namespace tunehistory;
    const QByteArray text =
        R"({"t":1,"boot":"now","op":"apply","source":"scene","ok":true,"changes":[],"failed":[{"key":"a","code":"out_of_range"},{"key":"x","code":"not_here"}]})" "\n"
        R"({"t":2,"boot":"now","op":"apply","source":"user","ok":true,"changes":[["a","1","2"],["b","0","5"]],"failed":[{"key":"c","code":"busy"}],"trial":"T"})" "\n"
        R"({"t":3,"boot":"now","op":"trial","source":"trial","ok":true,"changes":[["b","5","0"]],"trial":"T"})" "\n"
        R"({"t":4,"boot":"now","op":"tune_revert","source":"trial","ok":true,"changes":[["b","5","0"]],"trial":"U"})" "\n"
        R"({"t":5,"boot":"now","op":"apply","source":"scene","ok":true,"changes":[],"failed":[{"key":"a","code":"out_of_range"}]})" "\n"
        R"({"t":6,"boot":"now","op":"crash","source":"guard","ok":false,"changes":[],"failed":[{"key":"b","tried":5,"code":"suspect"}]})" "\n";
    const auto r = parse(text);
    CHECK(r.size() == 6 && crashed(r[0]) && r[4].failed.size() == 1);
    // "a" stayed, so there is something to undo.
    CHECK(!failedTrial(r, 4) && last(r, "now") == 4);
    // An apply with risky settings writes two records: undone together when the trial was kept, else only what stayed.
    const QByteArray stay = R"({"t":7,"boot":"now","op":"apply","source":"user","ok":true,"changes":[["a","1","2"]],"batch":"V"})" "\n",
                     tried = R"({"t":7,"boot":"now","op":"apply","source":"user","ok":true,"changes":[["b","0","5"]],"trial":"V"})" "\n",
                     over = R"({"t":8,"boot":"now","op":"trial","source":"trial","ok":true,"changes":[["b","5","0"]],"trial":"V"})" "\n";
    CHECK(last(parse(stay + tried), "now") == 1 && before(parse(stay + tried), 1, "now").targets.size() == 2);
    CHECK(last(parse(stay + tried + over), "now") == 2 && last(parse(tried), "now") == 0);
    QSet<QString> told;
    const auto all = notices(r, 0, told);
    CHECK(all.size() == 3 && all[0].kind == Notice::Crash && all[0].keys == QStringList{"b"} && all[1].kind == Notice::Skipped && all[1].record == 1
          && all[1].keys == QStringList{"a"} && all[2].kind == Notice::Expired && all[2].record == 3);
    // The same scene leaves the same setting out again: said once. What is older than the last look is not told.
    CHECK(notices(r, 0, told).size() == 2);
    told.clear();
    CHECK(notices(r, 6, told).isEmpty() && notices(r, 5, told).size() == 1);
}

/// Settings of several devices that disagree.
static void mixed() {
    using namespace tuneplan;
    for (const char *w : {"mixed", "custom", "stock (per driver)", "offline 8-15", "4000000 kHz"}) CHECK(summary(QString::fromLatin1(w)));
    for (const char *w : {"", "all", "ccd0", "offline", "offline x", " kHz", "fast kHz", "0"}) CHECK(!summary(QString::fromLatin1(w)));
    CHECK(withoutSummaries({{"irq.affinity", "mixed"}, {"pci.aspm_links", "stock (per driver)"}, {"vm.swappiness", 60}, {"irq.nvme", "ccd1"}}) == QJsonObject({{"vm.swappiness", 60}, {"irq.nvme", "ccd1"}}));
    CHECK(same(true, 1) && same(0, false) && !same(true, 0) && !same(true, 2));

    const auto tables = families({QJsonObject{{"global", "irq.affinity"}, {"when", QJsonValue::Null}, {"keys", QJsonArray{"irq.nvme", "irq.network"}}},
                                  QJsonObject{{"global", "cpu.dynamic_epp"}, {"when", "enabled"}, {"keys", QJsonArray{"cpu.epp"}}}},
                                 {QJsonObject{{"global", "cpu.boost"}, {"keys", QJsonArray{"cpu.boost_ccd0", "cpu.boost_ccd1"}}}});
    CHECK(tables.size() == 3 && tables.last().refines && !tables.first().refines);

    // Written: IRQs on ccd0, then the drive's on ccd1; boost off on one CCD. The books name only the global rows.
    System now{{"irq.affinity", {"mixed", QJsonValue(), true}}, {"irq.nvme", {"ccd1", "ccd1", false}}, {"irq.network", {"ccd0", "ccd0", false}},
               {"cpu.boost", {"mixed", "1", true}}, {"cpu.boost_ccd0", {"1", "1", false}}, {"cpu.boost_ccd1", {"0", "0", false}},
               {"net.eee", {"mixed", "1", true}}};
    for (const char *k : {"irq.affinity", "cpu.boost", "net.eee"}) now[k].loose = true;
    QStringList lost;
    CHECK(saved({}, now, {}, tables, &lost) == QJsonObject({{"irq.nvme", "ccd1"}, {"irq.network", "ccd0"}, {"cpu.boost_ccd0", "1"}, {"cpu.boost_ccd1", "0"}}));
    CHECK(lost == QStringList{"net.eee"});
    // Not even a preset that named them before keeps the word.
    CHECK(!saved({}, now, {"irq.affinity"}, tables).contains("irq.affinity"));

    // One value for all, and one device about to differ: with the global row in the preset the device would be skipped.
    now["irq.affinity"] = {"ccd0", QJsonValue(), true};
    now["irq.nvme"].now = now["irq.nvme"].stock = "ccd0";
    CHECK(saved({}, now, {}, tables).value("irq.affinity") == QJsonValue("ccd0") && !saved({}, now, {}, tables).contains("irq.nvme"));
    const Change drive{"irq.nvme", "ccd0", "ccd1"};
    const QJsonObject parted = saved({drive}, now, {}, tables);
    CHECK(!parted.contains("irq.affinity") && parted.value("irq.nvme") == QJsonValue("ccd1") && parted.value("irq.network") == QJsonValue("ccd0"));
    // Boost of one CCD refines the global row: both stay.
    now["cpu.boost"] = {"0", "1", true};
    now["cpu.boost_ccd1"].now = "0"; now["cpu.boost_ccd0"].now = "0";
    const QJsonObject refined = saved({{"cpu.boost_ccd0", "0", "1"}}, now, {}, tables);
    CHECK(refined.value("cpu.boost") == QJsonValue("0") && refined.value("cpu.boost_ccd0") == QJsonValue("1"));

    // A plan that says "mixed" covers nothing, and releasing the global row writes the devices of the plan again.
    System covered = now;
    cover({{}, Plan::Replace, Plan::User, {{"irq.affinity", "mixed"}, {"irq.nvme", "ccd1"}}}, covered, tables);
    CHECK(!covered["irq.nvme"].shadowed);
    const Plan back{{}, Plan::Partial, Plan::Undo, {{"irq.affinity", {}, true}, {"irq.nvme", "ccd0"}}};
    const auto list = changes(back, now);
    CHECK(list.size() == 1 && list[0].key == "irq.affinity" && list[0].toStock);
    const QJsonObject req = request(back, list, now, 0, {}, tables);
    CHECK(req.value("release").toArray() == QJsonArray{"irq.affinity"} && req.value("values").toObject() == QJsonObject({{"irq.nvme", "ccd0"}}));
}

int main(int argc, char **argv) {
    plans();
    shadowed();
    words();
    catalogue();
    names(QString::fromLocal8Bit(argc > 1 ? argv[1] : ""));
    history();
    risks();
    news();
    mixed();
    return failures ? 1 : 0;
}
