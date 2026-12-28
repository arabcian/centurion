// The calibration menu: what it reads from `centurion-calibrate --list --json` and what it asks the helper for.
#include "../src/calibrationdialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <algorithm>
#include <cstdio>
#include <functional>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); return 1; } } while (false)

namespace {
const char PLAN[] = R"({"schema":1,"kind":"calibration_plan","groups_by":"%1","power":"ac","storage":{"written_today":7516192768,"run_bytes":402653184},"groups":[
 {"id":"cpu","knobs":4,"open":0,"coverage":1.0,"need":0.04,"minutes_to_cover":0,"keys":[{"key":"cpu.boost","label":"Boost","coverage":1,"open":false}]},
 {"id":"sched","knobs":9,"open":7,"coverage":0.5,"need":1.0,"minutes_to_cover":40,"keys":[]},
 {"id":"memory","knobs":12,"open":3,"coverage":0.8,"need":0.3,"minutes_to_cover":10,"keys":[]},
 {"id":"thp","knobs":3,"open":3,"coverage":0.0,"need":0.5,"minutes_to_cover":25,"keys":[]},
 {"id":"made-up","knobs":3,"open":3,"coverage":0.0,"need":0.5,"minutes_to_cover":25,"keys":[]}]})";

QCheckBox *group(CalibrationDialog &d, const char *id) {
    for (auto *row : d.findChildren<QFrame *>()) if (row->property("group").toString() == QLatin1String(id)) return row->findChild<QCheckBox *>();
    return nullptr;
}
template <class T> T *named(CalibrationDialog &d, const QString &text) {
    for (auto *w : d.findChildren<T *>()) if (w->text() == text) return w;
    return nullptr;
}
bool until(const std::function<bool()> &done) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < 8000) QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return done();
}
}  // namespace

int main(int argc, char **argv) {
    using namespace calibrationplan;
    const Plan plan = parse(QByteArray(PLAN).replace("%1", "model"));
    CHECK(plan.valid && plan.modelled && !plan.battery && plan.groups.size() == 4);
    CHECK(lack(*plan.find("cpu")) == Lack::Little && lack(*plan.find("sched")) == Lack::Most);
    CHECK(lack(*plan.find("memory")) == Lack::Some && lack(*plan.find("thp")) == Lack::Everything);
    CHECK(neediest(plan) == QStringList({"sched", "thp"}));
    CHECK(minutesLeft(plan, {}) == 75 && minutesLeft(plan, {"thp"}) == 25);
    CHECK(!parse("{}").valid && !parse("[1]").valid && !parse(R"({"schema":2,"kind":"calibration_plan","groups":[]})").valid);
    CHECK(toJson({}).isEmpty());  // the automatic calibration asks for nothing
    Options o;
    o.groups = QStringList{"thp"}; o.depth = "deep"; o.fanMax = true; o.confirm = false; o.ioBudget = 5;
    const QJsonObject j = toJson(o);
    CHECK(j.size() == 5 && j["groups"].toArray().size() == 1 && j["fan_max"] == true && j["confirm"] == false && j["io_budget"] == 5);

    // Seven GiB written today, a run writes 0.375: eight leave no room for five runs, twenty do; unknown is no limit.
    Options w;
    w.ioBudget = 8; CHECK(plan.written == 7 && writesUsedUp(plan, w) && !onlyStorage(w) && !writesUsedUp(Plan{}, w));
    w.ioBudget = 9; CHECK(!writesUsedUp(plan, w));
    w.thorough = true; CHECK(writesUsedUp(plan, w));
    w.groups = QStringList{"storage"}; CHECK(onlyStorage(w));
    w.groups.clear(); w.phases = QStringList{"io"}; CHECK(onlyStorage(w));

    QApplication app(argc, argv);
    QTemporaryDir dir;
    QFile tool(dir.filePath("calibrate"));
    CHECK(tool.open(QIODevice::WriteOnly));
    tool.write("#!/bin/sh\nby=coverage\n[ \"$3\" = --need ] && by=model\ncat <<EOF\n" + QByteArray(PLAN).replace("%1", "'$by'").replace("'$by'", "$by") + "\nEOF\n");
    tool.close();
    tool.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    CalibrationDialog::Setup setup;
    setup.program = tool.fileName();
    setup.scenes = {{"Current", ""}, {"Game", "Game"}};
    setup.changed = 5;
    CalibrationDialog d(setup);
    d.show();
    CHECK(d.request() == QJsonObject({{"op", "calibrate_now"}, {"sessions", 1}, {"budget", 15}}));  // full fans are never the default
    auto *pick = named<QRadioButton>(d, "Choose groups");
    auto *start = named<QPushButton>(d, "Start calibration");
    CHECK(pick && start && start->isEnabled());
    pick->setChecked(true);
    // Choosing starts from the groups that need data most, as soon as they are known.
    CHECK(until([&] { return group(d, "thp")->isChecked() && group(d, "sched")->isChecked(); }));
    CHECK(!group(d, "cpu")->isChecked() && group(d, "cpu")->isEnabled() && !group(d, "devices")->isEnabled());
    CHECK(d.request()["options"].toObject()["groups"].toArray() == QJsonArray({"sched", "thp"}));
    group(d, "thp")->setChecked(false);
    group(d, "sched")->setChecked(false);
    CHECK(!start->isEnabled());
    named<QPushButton>(d, "All")->click();
    CHECK(start->isEnabled() && !d.request().contains("options"));  // every group: the automatic choice
    named<QCheckBox>(d, "Run the fans at maximum")->setChecked(true);
    CHECK(d.request()["options"].toObject() == QJsonObject({{"fan_max", true}}));
    const auto says = [&d](const char *words) { const auto all = d.findChildren<QLabel *>(); return std::ranges::any_of(all, [&](const QLabel *l) { return l->text().contains(QLatin1String(words)); }); };
    CHECK(d.writeLimit() == 20 && says("Written today: 7.0 GiB. At the limit"));
    QSpinBox *limit = nullptr;
    for (auto *b : d.findChildren<QSpinBox *>()) if (b->suffix().contains("GiB")) limit = b;
    CHECK(limit);
    limit->setValue(8);
    CHECK(start->isEnabled() && says("The storage tests are left out"));  // the other tests are worth a start
    for (const char *phase : {"At rest", "Under load", "On battery"}) named<QCheckBox>(d, phase)->setChecked(false);
    CHECK(!start->isEnabled() && says("Today's disk writing is used up"));  // storage alone is not
    named<QRadioButton>(d, "At next boot")->setChecked(true);
    CHECK(named<QPushButton>(d, "Schedule")->isEnabled() && !says("Written today"));
    named<QRadioButton>(d, "Now")->setChecked(true);
    limit->setValue(20);
    CHECK(start->isEnabled());
    named<QCheckBox>(d, "Storage work")->setChecked(false);
    CHECK(!start->isEnabled());
    named<QCheckBox>(d, "Under load")->setChecked(true);
    CHECK(start->isEnabled() && d.request()["options"].toObject()["phases"].toArray() == QJsonArray({"load"}));
    named<QRadioButton>(d, "At next boot")->setChecked(true);
    CHECK(d.atBoot() && d.request()["op"] == "calibrate_on_boot" && d.request()["cancel"] == false);

    setup.measuredMargin = 0.035;
    CalibrationDialog custom(setup);
    CHECK(custom.request()["options"].toObject()["measured_margin"] == 0.035);
    named<QRadioButton>(custom, "At next boot")->setChecked(true);
    CHECK(custom.request()["options"].toObject()["measured_margin"] == 0.035 && custom.atBoot());
    CHECK(decisionmargins::calibrationArgs(0.035) == QStringList({"--measured-margin", "0.035"}));

    // An interrupted calibration goes on with what was chosen for it, and only when it is asked to.
    const QJsonObject left{{"sessions", 1}, {"budget", 10}, {"scene", "Game"}, {"options", QJsonObject{{"groups", QJsonArray{"cpu"}}}}};
    QJsonObject record{{"version", 1}, {"id", "a"}, {"minutes", 10}, {"request", left}};
    CHECK(!named<QPushButton>(custom, "Resume"));
    setup.rest = calibrationplan::parseRest(record);
    CHECK(setup.rest.valid());
    CalibrationDialog rest(setup);
    rest.show();
    CHECK(named<QLabel>(rest, "Unfinished calibration: 10 min left") && !rest.resumed() && rest.request()["budget"] == 15);
    named<QRadioButton>(rest, "At next boot")->setChecked(true);
    named<QPushButton>(rest, "Resume")->click();
    QJsonObject wanted = left;
    wanted["op"] = "calibrate_now";
    CHECK(rest.result() == QDialog::Accepted && rest.resumed() && !rest.atBoot() && rest.request() == wanted);
    CalibrationDialog drop(setup);
    drop.show();
    named<QPushButton>(drop, "Discard")->click();
    CHECK(drop.restDiscarded() && !drop.resumed() && drop.isVisible() && !named<QPushButton>(drop, "Resume")->isVisible());
    record["minutes"] = 4;
    CHECK(!calibrationplan::parseRest(record).valid() && !calibrationplan::parseRest({}).valid());
    setup.rest = {};

    setup.program = dir.filePath("missing");  // without the state of the data the menu still works
    setup.atBoot = setup.scheduled = true;
    CalibrationDialog b(setup);
    b.show();
    CHECK(b.request()["op"] == "calibrate_on_boot" && b.request()["sessions"] == 4);
    named<QRadioButton>(b, "Choose groups")->setChecked(true);
    CHECK(group(b, "storage")->isEnabled());
    named<QPushButton>(b, "Cancel the scheduled one")->click();
    CHECK(b.cancelScheduled() && b.request()["cancel"] == true && b.result() == QDialog::Accepted);
    return 0;
}
