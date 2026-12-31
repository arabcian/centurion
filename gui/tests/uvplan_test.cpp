// The undervolt planner's knowledge: goals, recorded curves, what a test proves about another curve, the next step,
// and reading the records. Files only in a temporary directory; no GPU, no helper.
#include "../src/uvevidence.h"
#include "../src/gpustress.h"
#include "../src/diagsources.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)

using namespace uvplan;
using vfshape::undervoltSteps;

static constexpr int START = 38, MAX_OFFSET = 500;
// 127 points, 450–1080 mV in 5 mV steps, 15 MHz each up to a 2790 MHz top; the driver's indices start at 3.
static QVector<QPointF> base() {
    QVector<QPointF> b;
    for (int i = 0; i < 127; ++i) b.append(QPointF(450 + i * 5, i ? std::min(2790, 915 + 15 * i) : 210));
    return b;
}
static QVector<qint64> volts() { QVector<qint64> v; for (int i = 0; i < 127; ++i) v.append(450000 + i * 5000); return v; }
static QVector<int> ids() { QVector<int> v; for (int i = 0; i < 127; ++i) v.append(i + 3); return v; }

/// What the helper's journal keeps of an applied plan.
static QJsonObject written(const QVector<QPointF> &curve, int from, int mhz) {
    QJsonObject deltas;
    const auto b = base();
    for (int i = 0; i < curve.size(); ++i)
        if (const int d = int(curve[i].y() - b[i].y())) deltas.insert(QString::number(ids()[i]), d * 1000);
    QJsonObject out{{"curve_deltas", deltas}, {"mem_offset_mhz", 0}, {"flatten_mhz", QJsonValue()}, {"gpu_clock_cap_mhz", QJsonValue()}};
    if (from >= 0) { out["flatten_from"] = ids()[from]; out["flatten_mhz"] = mhz; out["gpu_clock_cap_mhz"] = mhz; }
    return out;
}

// The points, memory offset and limits the helper read back after writing `values` (audit NV-34/35/38).
static QJsonObject observedDevice() { return {{"uuid", "GPU-test"}, {"pci", "00000000:01:00.0"}}; }
static QJsonObject observedReadback() { return {{"memory", 0}, {"power_mw", 150000}, {"mem_lock", QJsonObject{{"range", QJsonValue()}}}}; }
static QJsonObject observed(QJsonObject values) {
    const auto b = base();
    const auto curve = curveOf(values, b, ids());
    if (!curve) return values;
    QJsonArray points;
    for (int i = 0; i < b.size(); ++i)
        points.append(QJsonArray{ids()[i], qRound(b[i].x() * 1000), qRound(b[i].y() * 1000), qRound(curve->at(i).y() * 1000),
                                 qRound((curve->at(i).y() - b[i].y()) * 1000)});
    auto seen = observedReadback();
    seen["device"] = observedDevice();
    seen["points"] = points;
    values["observed"] = seen;
    return values;
}

static int shapes() {
    const auto b = base();
    CHECK(goalClock(b, START, Goal::Speed) == 2790);
    const int balanced = goalClock(b, START, Goal::Balanced), quiet = goalClock(b, START, Goal::Quiet);
    CHECK(balanced <= 2790 * 0.93 && balanced > 2790 * 0.93 - 15 && quiet <= 2790 * 0.82 && quiet > 2790 * 0.82 - 15);
    CHECK(goalClock({}, 0, Goal::Speed) == 0 && goalClock(b, 126, Goal::Quiet) == 2790);

    const auto steps = undervoltSteps(b, volts(), START, 2400, MAX_OFFSET);
    const auto stop = planned(b, START, steps[10], 2400, Top::Stop), boost = planned(b, START, steps[10], 2400, Top::Boost);
    CHECK(stop.last().y() == 2400 && boost.last().y() == 2790);
    for (int i = 0; i < b.size(); ++i) {
        CHECK(boost[i].y() >= stop[i].y() && (i == 0 || boost[i].y() >= boost[i-1].y()));
        if (i < steps[10].point) CHECK(boost[i] == stop[i]);
        else CHECK(boost[i].y() == std::max(2400.0, b[i].y()));  // no point above the stock curve needs an offset
    }
    // f·V²: the plan of 2400 MHz at 895 mV against stock 2400 MHz at 945 mV.
    CHECK(std::abs(corePower(2400, 895, 2400, 945) - steps[10].power) < 1e-12);
    CHECK(corePower(1200, 900, 2400, 900) == 0.5);
    // A GPU held at 2100 MHz by its power limit runs faster on the undervolted curve, never slower.
    const double mv = voltageFor(b, 2100);
    CHECK(mv == 845 && clockAtPower(b, 2100, mv) == 2100);
    CHECK(clockAtPower(stop, 2100, mv) > 2150 && clockAtPower(stop, 2100, mv) <= 2400);
    CHECK(voltageFor(b, 5000) == 0);
    CHECK(profileName(stop, b, steps[10].point, 2400) == QStringLiteral("2400 MHz 895 mV"));
    CHECK(profileName(b, b, 99, 2400).isEmpty() && profileName(stop, b, -1, 0).isEmpty());  // no undervolt, no plan
    return EXIT_SUCCESS;
}

static int records() {
    const auto b = base();
    const auto steps = undervoltSteps(b, volts(), START, 2400, MAX_OFFSET);
    const auto plan = planned(b, START, steps[10], 2400, Top::Stop);
    const auto values = written(plan, steps[10].point, 2400);
    CHECK(curveOf(values, b, ids()) == plan);
    CHECK(curveOf({}, b, ids()) == b);
    // The base moved 15 MHz with temperature since: the flat top stays at its clock, as the helper writes it.
    auto warm = b;
    for (auto &p : warm) p.setY(p.y() - 15);
    const auto moved = curveOf(values, warm, ids());
    CHECK(moved && moved->last().y() == 2400 && (*moved)[60].y() == plan[60].y() - 15);
    // A cap with its compensation cuts the curve; legacy profiles hold offsets as text.
    const auto capped = curveOf({{"curve_deltas", QJsonObject{{"103", "30000"}}}, {"gpu_clock_cap_mhz", 2500}, {"gpu_clock_comp_mhz", 90}}, b, ids());
    CHECK(capped && (*capped)[100].y() == b[100].y() + 30 && capped->last().y() == 2590);
    // Another GPU's points, a broken number, a flatten that starts nowhere: nothing is concluded.
    CHECK(!curveOf({{"curve_deltas", QJsonObject{{"200", 15000}}}}, b, ids()));
    CHECK(!curveOf({{"curve_deltas", QJsonObject{{"50", "x"}}}}, b, ids()));
    CHECK(!curveOf({{"curve_deltas", QJsonObject{{"50", QJsonArray{}}}}}, b, ids()));
    CHECK(!curveOf({{"flatten_mhz", 2400}, {"flatten_from", 1}}, b, ids()));
    CHECK(!curveOf(values, b, {}));
    return EXIT_SUCCESS;
}

static int judging() {
    const auto b = base();
    const auto steps = undervoltSteps(b, volts(), START, 2400, MAX_OFFSET);
    const auto plan = [&](int row, int clock = 2400, Top top = Top::Stop) {
        return planned(b, START, undervoltSteps(b, volts(), START, clock, MAX_OFFSET)[row], clock, top);
    };
    const auto evidence = [&](int row, Evidence::Kind kind, qint64 t) {
        Evidence e;
        e.curve = plan(row);
        e.kind = kind;
        e.t = t;
        return e;
    };
    const auto states = [&](const QVector<Evidence> &all) {
        QVector<Verdict> out;
        for (int i = 0; i < steps.size(); ++i) out.append(judge(plan(i), all, START));
        return out;
    };
    using State = Verdict::State;
    using Kind = Advice::Kind;
    auto advice = advise(steps, states({}));
    CHECK(advice.kind == Kind::Start && advice.row == 10 && advice.passed == -1 && advice.failed == -1);  // 50 mV

    // A pass covers every higher voltage and says nothing about lower ones.
    auto v = states({evidence(10, Evidence::Kind::Pass, 1)});
    for (int i = 0; i <= 10; ++i) CHECK(v[i].state == State::Passed);
    CHECK(v[11].state == State::Unknown);
    advice = advise(steps, v);
    CHECK(advice.kind == Kind::Deeper && advice.passed == 10 && advice.row == 15);
    // A failure covers every lower voltage.
    v = states({evidence(10, Evidence::Kind::Pass, 1), evidence(20, Evidence::Kind::Crash, 2)});
    CHECK(v[19].state == State::Unknown && v[20].state == State::Failed && v.last().state == State::Failed && v[20].evidence == 1);
    advice = advise(steps, v);
    CHECK(advice.kind == Kind::Between && advice.row == 15 && advice.passed == 10 && advice.failed == 20);
    // 10 mV between them: found. Two rows above the last pass for every day.
    advice = advise(steps, states({evidence(18, Evidence::Kind::Pass, 1), evidence(20, Evidence::Kind::Fail, 2)}));
    CHECK(advice.kind == Kind::Done && advice.row == 16);
    // Only failures: 25 mV back, never past stock.
    advice = advise(steps, states({evidence(10, Evidence::Kind::Use, 1)}));
    CHECK(advice.kind == Kind::Safer && advice.row == 5 && advice.failed == 10);
    advice = advise(steps, states({evidence(2, Evidence::Kind::Fail, 1)}));
    CHECK(advice.kind == Kind::Safer && advice.row == 0);
    advice = advise(steps, states({evidence(int(steps.size()) - 1, Evidence::Kind::Pass, 1)}));
    CHECK(advice.kind == Kind::End && advice.row == steps.size() - 1);
    CHECK(advise({}, {}).kind == Kind::None);
    // The same curve passed later: the failure still counts.
    v = states({evidence(10, Evidence::Kind::Fail, 1), evidence(10, Evidence::Kind::Pass, 2)});
    CHECK(v[10].state == State::Failed && v[9].state == State::Passed);
    // Of equal results the newest is named.
    v = states({evidence(10, Evidence::Kind::Pass, 5), evidence(10, Evidence::Kind::Pass, 3)});
    CHECK(v[10].evidence == 0);
    // A weak pass (older core test, short run) is history only: no verdict rests on it (audit NV-37).
    auto old = evidence(12, Evidence::Kind::Pass, 9);
    old.weak = true;
    v = states({evidence(10, Evidence::Kind::Pass, 1), old});
    CHECK(v[10].evidence == 0 && v[12].state == State::Unknown);
    v = states({old, evidence(10, Evidence::Kind::Pass, 1), evidence(11, Evidence::Kind::Fail, 1)});
    CHECK(v[10].evidence == 1 && v[12].state == State::Failed);

    // Another clock at the same voltage: lower asks for less, higher asks for more.
    const auto at2400 = evidence(10, Evidence::Kind::Pass, 1);
    auto failed = at2400;
    failed.kind = Evidence::Kind::Fail;
    const auto at = [&](int clock, Top top = Top::Stop) {
        const auto s = undervoltSteps(b, volts(), START, clock, MAX_OFFSET);
        for (const auto &step : s) if (step.point == steps[10].point) return planned(b, START, step, clock, top);
        return QVector<QPointF>();
    };
    CHECK(judge(at(2340), {at2400}, START).state == State::Passed && judge(at(2460), {at2400}, START).state == State::Unknown);
    CHECK(judge(at(2340), {failed}, START).state == State::Unknown && judge(at(2460), {failed}, START).state == State::Failed);
    // Boosting on asks for more above the clock: a pass of the flat curve does not cover it, a failure does.
    CHECK(judge(at(2400, Top::Boost), {at2400}, START).state == State::Unknown && judge(at(2400, Top::Boost), {failed}, START).state == State::Failed);
    // Stock results prove nothing about an undervolt, in either direction.
    Evidence stock;
    stock.curve = b;
    stock.stock = true;
    stock.kind = Evidence::Kind::Fail;
    CHECK(judge(at(2400), {stock}, START).state == State::Unknown);
    CHECK(!covers(b, {}, START) && !covers(b, b, 500));
    return EXIT_SUCCESS;
}

static int files() {
    QTemporaryDir dir;
    CHECK(dir.isValid());
    qputenv("XDG_STATE_HOME", dir.path().toUtf8());
    const auto b = base();
    const auto steps = undervoltSteps(b, volts(), START, 2400, MAX_OFFSET);
    const uvevidence::Gpu gpu{b, ids(), QStringLiteral("00000000:01:00.0"), QStringLiteral("NVIDIA GeForce RTX 5080 Laptop GPU"),
                              observedDevice(), observedReadback()};
    const QString boot = diagsrc::bootId();
    CHECK(!boot.isEmpty());
    const auto record = [&](int row, const char *verdict, const QString &inBoot) {
        return QJsonObject{{"id", row}, {"boot", inBoot}, {"t", 1000 + row}, {"mode", "core"}, {"pci", "0000:01:00.0"},
                           {"device", "NVIDIA GeForce RTX 5080 Laptop GPU (0000:01:00.0)"}, {"seconds", 600}, {"errors", QString::fromLatin1(verdict)=="pass" ? 0.0 : 5e9}, {"faults", QString::fromLatin1(verdict)=="pass" ? 0 : 1},
                           {"verdict", verdict}, {"curve", "custom"},
                           {"curve_values", observed(written(planned(b, START, steps[row], 2400, Top::Stop), steps[row].point, 2400))},
                           {"curve_unchanged", true}, {"requested_seconds", 600},
                           {"load", QJsonObject{{"mhz", 2280}, {"watts", 82.5}, {"celsius", 71}, {"power_limited", true}}}};
    };
    using Kind = Evidence::Kind;
    const auto pass = uvevidence::fromTest(record(10, "pass", boot), gpu, boot);
    CHECK(pass && pass->kind == Kind::Pass && pass->mhz == 2280 && pass->watts == 82.5 && pass->powerLimited && !pass->stock);
    CHECK(pass->errors == 0);
    CHECK(uvevidence::fromTest(record(10,"fail",boot), gpu, boot)->errors == 1000000000);
    // Without the number of the test, or with a lower one, the pass is of a weaker test. A failure stays a failure.
    auto graded = record(10, "pass", boot);
    CHECK(pass->weak);
    graded["suite"] = 1;
    CHECK(uvevidence::fromTest(graded, gpu, boot)->weak);
    graded["suite"] = 2;  // droop and step, but little classic
    CHECK(uvevidence::fromTest(graded, gpu, boot)->weak);
    graded["suite"] = 3;
    CHECK(uvevidence::fromTest(graded, gpu, boot)->weak);
    graded["test_load"]="mix"; graded["active_s"]=600; graded["kernel_log"]=true; graded["curve_journal_verified"]=true;
    graded["submissions"]=QJsonObject{{"timing","gpu"},{"timing_invalid",0},{"coverage_complete",true}};
    const QJsonObject full{{"classic",QJsonObject{{"passes",100},{"gpu_s",350},{"errors",0}}},
        {"exact",QJsonObject{{"passes",100},{"gpu_s",55},{"errors",0}}},
        {"droop",QJsonObject{{"passes",100},{"gpu_s",110},{"errors",0}}},
        {"step",QJsonObject{{"passes",100},{"gpu_s",40},{"errors",0}}}};
    graded["test_loads"]=full;
    CHECK(!uvevidence::fromTest(graded, gpu, boot)->weak && !uvevidence::fromTest(record(10, "fail", boot), gpu, boot)->weak);
    // GPU seconds of a clean 300 s mix on an RTX 5080 Laptop: step idles most of its turn, the pass is still a strong one.
    auto real = graded;
    real["requested_seconds"]=300; real["seconds"]=300; real["active_s"]=300.5;
    const auto withStep = [&](double gpuSeconds) {
        real["test_loads"]=QJsonObject{{"classic",QJsonObject{{"passes",1722},{"gpu_s",178.8},{"errors",0}}},
            {"exact",QJsonObject{{"passes",309},{"gpu_s",30.1},{"errors",0}}},
            {"droop",QJsonObject{{"passes",725},{"gpu_s",58.2},{"errors",0}}},
            {"step",QJsonObject{{"passes",197},{"gpu_s",gpuSeconds},{"errors",0}}}};
        return uvevidence::fromTest(real, gpu, boot);
    };
    CHECK(!withStep(9.7)->weak);
    CHECK(withStep(3)->weak);  // hardly ran
    // A load on its own can only show that a curve fails.
    for (const char *load : {"power-4", "droop-fma", "exact", "step"}) {
        auto single = record(10, "pass", boot);
        single["test_load"] = load;
        CHECK(!uvevidence::fromTest(single, gpu, boot));
        single["verdict"] = "fail";
        CHECK(uvevidence::fromTest(single, gpu, boot)->kind == Kind::Fail);
    }
    graded["test_load"] = "mix";
    CHECK(uvevidence::fromTest(graded, gpu, boot)->kind == Kind::Pass);
    auto unread=graded; unread["curve_journal_verified"]=false;
    CHECK(uvevidence::fromTest(unread,gpu,boot)->weak);
    auto shortRun=graded; shortRun["active_s"]=120;
    CHECK(uvevidence::fromTest(shortRun,gpu,boot)->weak);
    auto missing=graded; auto partial=full; partial.remove("droop"); missing["test_loads"]=partial;
    CHECK(uvevidence::fromTest(missing,gpu,boot)->weak);
    auto wrong=graded; wrong["errors"]=1;
    CHECK(uvevidence::fromTest(wrong,gpu,boot)->kind==Kind::Fail);
    wrong=graded; wrong["pci"]="0001:01:00.0";
    CHECK(!uvevidence::fromTest(wrong,gpu,boot));
    auto older=*uvevidence::fromTest(graded,gpu,boot), newer=older;
    older.t=1; older.classicSeconds=350; newer.t=2; newer.classicSeconds=250;
    CHECK(judge(older.curve,{older,newer},START).evidence==0);
    older.weak=true; newer.weak=true;
    CHECK(judge(older.curve,{older,newer},START).state==Verdict::State::Unknown);
    CHECK(judge(older.curve,{older,newer},START,true).evidence==0);
    // Work that did not finish in time still counts against the curve, but is told apart from wrong results.
    auto late = record(10, "fail", boot);
    late["reason"] = "timeout";
    CHECK(!uvevidence::fromTest(late, gpu, boot)->timeout);  // with errors
    late["errors"] = late["faults"] = 0;
    CHECK(uvevidence::fromTest(late, gpu, boot)->timeout && uvevidence::fromTest(late, gpu, boot)->kind == Kind::Fail);
    // Still "running": in this boot it says nothing yet, from another boot the machine went down under it.
    CHECK(!uvevidence::fromTest(record(10, "running", boot), gpu, boot));
    CHECK(uvevidence::fromTest(record(10, "running", "other"), gpu, boot)->kind == Kind::Crash);
    CHECK(uvevidence::fromTest(record(10, "crashed", "other"), gpu, boot)->kind == Kind::Crash);
    CHECK(!uvevidence::fromTest(record(10, "incomplete", boot), gpu, boot));
    // An unreadable power limit on both sides leaves a weak pass; a failure holds under any limit.
    {
        auto blind = gpu;
        blind.readback["power_mw"] = QJsonValue();
        auto blindValues = graded["curve_values"].toObject();
        auto seen = blindValues["observed"].toObject();
        seen["power_mw"] = QJsonValue();
        blindValues["observed"] = seen;
        auto unreadable = graded;
        unreadable["curve_values"] = blindValues;
        CHECK(uvevidence::fromTest(unreadable, blind, boot)->weak);
        CHECK(!uvevidence::fromTest(unreadable, gpu, boot));
        CHECK(!uvevidence::fromTest(graded, blind, boot));
        auto failed = unreadable;
        failed["errors"] = 1;
        CHECK(uvevidence::fromTest(failed, gpu, boot)->kind == Kind::Fail);
    }
    // The base moves in steps of 7.5 / 15 MHz with temperature: the same offsets are still the same curve.
    {
        auto warm = gpu;
        for (QPointF &p : warm.base) p.ry() += 30;
        const auto then = uvevidence::fromTest(graded, gpu, boot), now = uvevidence::fromTest(graded, warm, boot);
        CHECK(now && now->curve.size() == then->curve.size());
        CHECK(now->curve.first().y() == then->curve.first().y() + 30);  // an untouched point
        CHECK(now->curve.last().y() == then->curve.last().y());        // the flat top is a clock
        for (QPointF &p : warm.base) p.ry() += 1;
        CHECK(!uvevidence::fromTest(graded, warm, boot));
    }
    auto other = record(10, "pass", boot);
    other["pci"] = "0000:06:00.0";  // the integrated GPU, tested while the curve was applied to this one
    CHECK(!uvevidence::fromTest(other, gpu, boot));
    other = record(10, "pass", boot);
    other["mode"] = "vram";
    CHECK(!uvevidence::fromTest(other, gpu, boot));
    other = record(10, "pass", boot);
    other.remove("curve_values");  // an old record: only a name
    CHECK(!uvevidence::fromTest(other, gpu, boot));
    other["curve"] = "stock";
    // Stock is only evidence with its own observed points.
    CHECK(!uvevidence::fromTest(other, gpu, boot));
    other["curve_values"] = observed({});
    CHECK(uvevidence::fromTest(other, gpu, boot)->stock);
    other = record(10, "pass", boot);
    other["curve_unchanged"] = false;  // something else wrote the curve during the test
    CHECK(!uvevidence::fromTest(other, gpu, boot));
    // The helper names a VRAM lock never written this boot as "no lock"; null is an unknown one, on either side.
    auto unknownLock = observed(written(planned(b, START, steps[10], 2400, Top::Stop), steps[10].point, 2400));
    auto unknownSeen = unknownLock["observed"].toObject();
    unknownSeen["mem_lock"] = QJsonValue();
    unknownLock["observed"] = unknownSeen;
    other = record(10, "pass", boot);
    other["curve_values"] = unknownLock;
    CHECK(!uvevidence::fromTest(other, gpu, boot));
    uvevidence::Gpu lockUnknown = gpu;
    lockUnknown.readback["mem_lock"] = QJsonValue();
    CHECK(!uvevidence::fromTest(record(10, "pass", boot), lockUnknown, boot));
    uvevidence::Gpu unnamed = gpu;
    unnamed.pci.clear();  // no address, no match by name alone
    CHECK(!uvevidence::fromTest(record(10, "pass", boot), unnamed, boot));

    // The journal and the kernel log: a curve with many errors in use counts, stock and a single error do not.
    const qint64 now = QDateTime::currentSecsSinceEpoch(), h = 3600;
    const auto line = [&](qint64 t, const QString &state, int row) {
        QJsonObject o{{"t", t}, {"boot", boot}, {"kind", "gpu_curve"}, {"state", state}, {"fp", QStringLiteral("0000%1").arg(row, 4, 10, QLatin1Char('0'))}};
        if (row) o["values"] = observed(written(planned(b, START, steps[row], 2400, Top::Stop), steps[row].point, 2400));
        return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
    };
    curvehistory::Sources sources{dir.filePath("journal"), dir.filePath("exposure"), dir.filePath("log")};
    CHECK(QDir().mkpath(sources.logDir));
    QFile journal(sources.journal), log(sources.logDir + "/health.log");
    CHECK(journal.open(QIODevice::WriteOnly) && log.open(QIODevice::WriteOnly));
    journal.write(line(now - 9 * h, "reset", 0) + line(now - 6 * h, "custom", 20) + line(now - 3 * h, "profile:Day", 12));
    journal.close();
    const auto xid = [&](qint64 t, int code) {
        log.write(QStringLiteral("%1 boot=%2 seq=1 err XID Xid %3: GPU fault | raw\n")
                      .arg(QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")), boot.left(8)).arg(code).toUtf8());
    };
    xid(now - 5 * h, 13); xid(now - 4 * h, 109); xid(now - 4 * h, 154); xid(now - 2 * h, 13); xid(now - 90 * h, 13);
    log.close();
    int unmatched = 0;
    const auto stats = curvehistory::stats(&unmatched, sources);
    CHECK(unmatched == 1 && stats.size() >= 3);
    CHECK(stats.value("gpu|custom|00000020").errors == 2 && stats.value("gpu|profile:Day|00000012").errors == 1);
    CHECK(curvehistory::current("gpu", sources).value("state") == QJsonValue("profile:Day"));
    CHECK(curvehistory::current("cpu", sources).value("state") == QJsonValue("stock"));

    CHECK(gpustress::store(record(10, "pass", boot)) && gpustress::store(record(25, "running", "other")));
    const auto all = uvevidence::collect(gpu, sources);
    CHECK(all.size() == 3 && all[0].kind == Kind::Use && all[0].errors == 2 && all[1].kind == Kind::Pass && all[2].kind == Kind::Crash);
    const auto verdict = judge(planned(b, START, steps[22], 2400, Top::Stop), all, START);
    CHECK(verdict.state == Verdict::State::Failed && verdict.evidence == 0);
    CHECK(uvevidence::collect({}, sources).isEmpty());
    return EXIT_SUCCESS;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    for (auto test : {shapes, records, judging, files})
        if (test() != EXIT_SUCCESS) return EXIT_FAILURE;
    return EXIT_SUCCESS;
}
