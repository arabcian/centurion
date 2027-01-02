// The Firmware page against a fake firmware-attributes tree, a fake EC and a fake BIOS, one scenario per process
// (centurion-hometab-test --firmware NAME). Nothing here reaches real hardware. Built with -fno-access-control.
// The test binary is its own pkexec: started with a helper path it plays the helper.
#include "../src/fwattrtab.h"
#include "../src/limitrow.h"
#include "../src/mainwindow.h"
#include "../src/platformprofile.h"
#include "../src/privileged.h"
#include "../src/scenes.h"
#include "../src/theme.h"
#include "../src/unlock.h"
#include "../src/userhelper.h"

#include <QtWidgets>
#include <unistd.h>

namespace pp { extern QString testClassDir; }
extern QString fwattrTestWmiDevices, fwattrTestMachine;
extern std::function<QHash<QString, int>()> testFirmware;
extern std::function<std::optional<QJsonObject>()> testHistoryReader;
extern std::function<bool()> testOverviewGpu;
extern std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); std::fflush(nullptr); ::_exit(1); } } while (false)

static QString root;

static void put(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly) && f.write(data) == data.size());
}
static QByteArray get(const QString &path) { QFile f(path); return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray(); }
static QJsonObject json(const QString &name) { return QJsonDocument::fromJson(get(root + '/' + name)).object(); }
static void put(const QString &name, const QJsonObject &o) { put(root + '/' + name, QJsonDocument(o).toJson(QJsonDocument::Compact)); }
static bool has(const char *flag) { return QFile::exists(root + '/' + flag); }

// ── the fake helpers ────────────────────────────────────────────────────────
// ec.json = what the EC holds; oc.json = the BIOS's CPU OC reply. Flags: refuse = the EC refuses writes, clamp = it
// takes them 5 W lower, deaf = it does not answer, slow = a BIOS write takes a while.
int firmwareHelper(char **argv) {
    root = qEnvironmentVariable("CENTURION_FIRMWARE_TEST_ROOT");
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) return 1;
    const auto doc = QJsonDocument::fromJson(in.readLine());
    const auto request = doc.object();
    const QString op = request.value("op").toString(), helper = QFileInfo(QString::fromLocal8Bit(argv[1])).fileName();
    {
        QFile log(root + "/requests.jsonl");
        if (log.open(QIODevice::Append))
            log.write(QJsonDocument(QJsonObject{{"helper", helper}, {"op", op}, {"request", doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(request)}}).toJson(QJsonDocument::Compact) + '\n');
    }
    QJsonObject reply{{"ok", true}};
    auto ec = json("ec.json");
    if (helper == "fwattr-helper") {
        QJsonArray results;
        const QJsonArray items = doc.isArray() ? doc.array() : QJsonArray{request};
        for (const auto &item : items)
            if (get(item.toObject().value("path").toString()).toInt() != item.toObject().value("expected").toInt()) reply = {{"ok", false}, {"error", "changed"}};
        if (reply.value("ok").toBool())
            for (const auto &item : items) {
                put(item.toObject().value("path").toString(), QByteArray::number(item.toObject().value("value").toInt()));
                results << QJsonObject{{"ok", true}, {"path", item.toObject().value("path")}};
            }
        if (doc.isArray() && !results.isEmpty()) reply["results"] = results;
    } else if (op == "status") {
        QJsonObject values;
        for (const char *key : {"ctgp", "boost_up", "boost_down"}) {
            QJsonObject o{{"min", key == QByteArray("ctgp") ? 5 : 1}, {"max", key == QByteArray("ctgp") ? 150 : 25}};
            if (ec.contains(key) && !has("deaf")) { o["value"] = ec.value(key); o["writable"] = !has("fixed"); }
            else { o["error"] = "no answer"; o["writable"] = false; }
            if (has("list") && key == QByteArray("ctgp")) { o["min"] = 80; o["max"] = 150; o["allowed"] = QJsonArray{80, 85, 120, 130, 135, 150}; }
            if (has("zero") && key == QByteArray("boost_up")) {
                QJsonArray all;
                for (int w = 0; w <= 25; ++w) all << w;
                o["min"] = 0; o["allowed"] = all;
            }
            values[key] = o;
        }
        if (ec.contains("pl1_tau")) {
            values["pl1_tau"] = QJsonObject{{"min", 20}, {"max", 160}, {"value", ec.value("pl1_tau")}, {"writable", true}, {"allowed", QJsonArray{20, 24, 28, 32, 40, 48, 56, 160}}};
            reply["pl1_tau_s"] = ec.value("pl1_tau");
        }
        if (ec.contains("spl")) values["spl"] = QJsonObject{{"min", 15}, {"max", 120}, {"value", ec.value("spl")}, {"writable", true}};
        if (ec.contains("cpu_cl")) values["cpu_cl"] = QJsonObject{{"min", 15}, {"max", 110}, {"step", 1}, {"default", 55}, {"value", ec.value("cpu_cl")}, {"writable", true}};
        if (ec.contains("cpu_temp")) values["cpu_temp"] = QJsonObject{{"min", 85}, {"max", 100}, {"step", 1}, {"default", 97}, {"value", ec.value("cpu_temp")}, {"writable", true}, {"cpu_holds", 90}};
        for (const auto &[key, attr] : {std::pair{"pl1_tau", "ppt_pl1_tau"}, {"cpu_temp", "cpu_temp"}})
            if (auto o = values.value(key).toObject(); !o.isEmpty()) { o["attr"] = attr; o["via_acpi"] = true; values[key] = o; }
        reply["acpi"] = true;
        reply["values"] = values;
    } else if (op == "check" || op == "apply") {
        const auto values = request.value("values").toObject(), expected = request.value("expected").toObject();
        for (auto it = values.begin(); it != values.end(); ++it)
            if (expected.value(it.key()) != ec.value(it.key())) reply = {{"ok", false}, {"error", "WMAE value changed"}};
        if (reply.value("ok").toBool() && op == "apply") {
            if (has("refuse")) reply = {{"ok", false}, {"error", "EC refused"}, {"rollback_verified", true}};
            else {
                for (auto it = values.begin(); it != values.end(); ++it) ec[it.key()] = it.value().toInt() - (has("clamp") ? 5 : 0);
                put("ec.json", ec);
                reply["results"] = QJsonArray{QJsonObject{{"ok", true}, {"message", "written"}}};
            }
        }
    } else if (op == "fw_oc") {
        reply = json("oc.json");
    } else if (op == "set_fw_oc_many") {
        if (has("slow")) ::usleep(400000);
        auto oc = json("oc.json"), tunes = oc.value("tunes").toObject();
        const auto values = request.value("values").toObject();
        for (auto it = values.begin(); it != values.end(); ++it) {
            auto tune = tunes.value(it.key()).toObject();
            tune["value"] = it.value();
            tunes[it.key()] = tune;
        }
        oc["tunes"] = tunes;
        put("oc.json", oc);
    } else reply = {{"ok", false}, {"error", "unknown op"}};
    std::puts(QJsonDocument(reply).toJson(QJsonDocument::Compact).constData());
    return 0;
}

// ── helpers of the scenarios ────────────────────────────────────────────────
static void until(auto ready) {
    QElapsedTimer t;
    t.start();
    while (!ready()) {
        CHECK(t.elapsed() < 15000);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(1000);
    }
}
static QStringList dialogs;       // the texts of the message boxes that were answered
static QString refuse;            // a box with this title is answered with No
static void answerDialogs() {
    auto *timer = new QTimer(qApp);
    QObject::connect(timer, &QTimer::timeout, [] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) return;
        dialogs << box->text() + '\n' + box->informativeText();
        const bool no = !refuse.isEmpty() && box->windowTitle() == refuse;
        for (const auto button : {no ? QMessageBox::No : QMessageBox::Yes, QMessageBox::Ok})
            if (auto *b = box->button(button)) { b->click(); return; }
    });
    timer->start(20);
}
static int asked(const char *text) { int n = 0; for (const QString &d : std::as_const(dialogs)) n += d.contains(QLatin1String(text)); return n; }
/// Requests with `op` ("" = sysfs) since the last call of clear().
static QList<QJsonObject> requests(const char *op) {
    QList<QJsonObject> out;
    for (const auto &line : get(root + "/requests.jsonl").split('\n')) {
        const auto o = QJsonDocument::fromJson(line).object();
        if (!o.isEmpty() && o.value("op").toString() == QLatin1String(op)) out << o;
    }
    return out;
}
static QJsonValue sent(const char *op, const char *part, const char *key) {
    return requests(op).first().value("request").toObject().value(QLatin1String(part)).toObject().value(QLatin1String(key));
}
static void clear() { QFile::remove(root + "/requests.jsonl"); dialogs.clear(); }
static void idle(const FwattrTab &f) { until([&] { QCoreApplication::processEvents(); return !f.operationActive(); }); }
static FwattrTab::Row &row(FwattrTab &f, const char *name) {
    for (auto &r : f.rows_) if (r.info.name == QLatin1String(name)) return r;
    CHECK(false && "row");
    return f.rows_.first();
}
static QString base() { return qEnvironmentVariable("CENTURION_FWATTR_BASE"); }
static QString attribute(const char *name) { return base() + "/lenovo-wmi-other-0/attributes/" + QLatin1String(name) + '/'; }
static void attribute(const char *name, int current, int def, int min, int max, int step) {
    for (const auto &[file, value] : {std::pair{"current_value", current}, {"default_value", def}, {"min_value", min}, {"max_value", max}, {"scalar_increment", step}})
        put(attribute(name) + QLatin1String(file), QByteArray::number(value));
    put(attribute(name) + "display_name", name);
}
static QString shown(const QSpinBox *s) { return s->findChild<QLineEdit *>()->text(); }

static void limits(FwattrTab &f) {
    // Before the first read, and whenever the EC does not answer, no number stands in for the value (FW-09).
    CHECK(shown(row(f, "gpu_nv_ctgp").spin) == "—" && !row(f, "gpu_nv_ctgp").baselineNote->isHidden());
    f.show();
    idle(f);
    CHECK(row(f, "gpu_nv_ctgp").wmiKnown && row(f, "gpu_nv_ctgp").spin->value() == 125 && row(f, "gpu_nv_ctgp").baselineNote->isHidden());
    // No default in the firmware, none on offer; a real one is (FW-04).
    CHECK(!row(f, "gpu_nv_ctgp").def->isEnabled() && row(f, "gpu_nv_ctgp").apply->isEnabled());
    CHECK(row(f, "ppt_pl1_spl").def->isEnabled());
    // A read-only 0 is shown as 0 (FW-11).
    CHECK(shown(row(f, "dgpu_enable").spin) == "0" && !row(f, "dgpu_enable").spin->isEnabled() && !row(f, "dgpu_enable").def->isEnabled());

    // The budget follows the value that would be sent, not the off-grid one in the box (FW-14).
    row(f, "ppt_pl3_fppt").spin->setValue(103);
    CHECK(f.planned(row(f, "ppt_pl3_fppt")) == 105);
    CHECK(f.waiting_->text().contains("100 → 105"));
    row(f, "ppt_pl3_fppt").spin->setValue(100);

    // A single sysfs write renews the time of the reading (FW-12).
    row(f, "ppt_pl1_spl").info.capturedAt.clear();
    row(f, "ppt_pl1_spl").spin->setValue(60);
    row(f, "ppt_pl1_spl").apply->click();
    idle(f);
    CHECK(get(attribute("ppt_pl1_spl") + "current_value") == "60" && !row(f, "ppt_pl1_spl").info.capturedAt.isEmpty());

    // The EC changed after the read: the request names the old value and nothing is written (FW-01).
    clear();
    put("ec.json", QJsonObject{{"ctgp", 90}, {"boost_up", 15}, {"boost_down", 10}});
    row(f, "gpu_nv_ctgp").spin->setValue(130);
    row(f, "gpu_nv_ctgp").apply->click();
    idle(f);
    CHECK(requests("apply").size() == 1 && sent("apply", "expected", "ctgp") == 125);
    CHECK(json("ec.json").value("ctgp") == 90 && asked("WMAE value changed") == 1);
    CHECK(row(f, "gpu_nv_ctgp").info.current == 90 && row(f, "gpu_nv_ctgp").spin->value() == 130);

    // Apply All with a WMI value that no longer holds writes neither part (FW-03).
    clear();
    put("ec.json", QJsonObject{{"ctgp", 95}, {"boost_up", 15}, {"boost_down", 10}});
    row(f, "ppt_pl1_spl").spin->setValue(70);
    f.applyAll_->click();
    idle(f);
    CHECK(asked("Nothing was written") == 1 && requests("").isEmpty() && requests("apply").isEmpty());
    CHECK(get(attribute("ppt_pl1_spl") + "current_value") == "60" && row(f, "ppt_pl1_spl").spin->value() == 70);
    // The check passes and the write fails: the sysfs part goes back, or stays when that is the answer.
    put(root + "/refuse", "1");
    for (const bool keep : {false, true}) {
        clear();
        refuse = keep ? "Only part of the changes was applied" : "";
        f.applyAll_->click();
        idle(f);
        CHECK(asked("EC refused") == 1 && requests("check").size() == 1 && requests("").size() == (keep ? 1 : 2));
        CHECK(get(attribute("ppt_pl1_spl") + "current_value") == (keep ? "70" : "60"));
        CHECK(row(f, "ppt_pl1_spl").info.current == (keep ? 70 : 60) && json("ec.json").value("ctgp") == 95);
    }
    QFile::remove(root + "/refuse");
    // All of it succeeds, and the values read afterwards are compared with the ones asked for (FW-08).
    clear();
    row(f, "ppt_pl1_spl").spin->setValue(75);
    f.applyAll_->click();
    idle(f);
    CHECK(json("ec.json").value("ctgp") == 130 && get(attribute("ppt_pl1_spl") + "current_value") == "75" && dialogs.size() == 1);
    CHECK(f.status_->text().contains("gpu_nv_ctgp = 130 (readback matches)"));
    put(root + "/clamp", "1");
    row(f, "gpu_nv_ctgp").spin->setValue(140);
    row(f, "gpu_nv_ctgp").apply->click();
    idle(f);
    CHECK(f.status_->text().contains("140 requested, the firmware holds 135") && row(f, "gpu_nv_ctgp").info.current == 135);
    QFile::remove(root + "/clamp");

    // Firmware that lists its values instead of a range: only those are sent, a value in between goes to the nearest one.
    put(root + "/list", "1");
    f.rebuild();
    idle(f);
    CHECK(row(f, "gpu_nv_ctgp").spin->minimum() == 80 && row(f, "gpu_nv_ctgp").spin->singleStep() == 5);
    row(f, "gpu_nv_ctgp").spin->setValue(123);
    CHECK(f.snapped(row(f, "gpu_nv_ctgp")) == 120);
    row(f, "gpu_nv_ctgp").apply->click();
    idle(f);
    CHECK(json("ec.json").value("ctgp") == 120 && row(f, "gpu_nv_ctgp").info.current == 120);
    // PL1 tau: a row of its own on the 16IRX8's BIOS only, instead of the read-only one.
    const auto hasTau = [&] { return std::any_of(f.rows_.cbegin(), f.rows_.cend(), [](const auto &r) { return r.info.name == QLatin1String("ppt_pl1_tau"); }); };
    const QString machine = std::exchange(fwattrTestMachine, QStringLiteral("82WK|KWCN47WW"));
    auto withTau = json("ec.json");
    withTau["pl1_tau"] = 56;
    withTau["spl"] = 72;
    withTau["cpu_cl"] = 60;
    withTau["cpu_temp"] = 97;
    put("ec.json", withTau);
    CHECK(!hasTau() && f.tauSlider_);
    f.rebuild();
    idle(f);
    CHECK(hasTau() && !f.tauSlider_ && row(f, "ppt_pl1_tau").spin->value() == 56);
    row(f, "ppt_pl1_tau").spin->setValue(43);
    row(f, "ppt_pl1_tau").apply->click();
    idle(f);
    CHECK(json("ec.json").value("pl1_tau") == 40 && row(f, "ppt_pl1_tau").info.current == 40 && f.status_->text().contains("ppt_pl1_tau = 40 (readback matches)"));
    // There the kernel's PL1 value is not the firmware's: the row reads and writes the firmware's own, in the kernel's range.
    const QByteArray kernelPl1 = get(attribute("ppt_pl1_spl") + "current_value");
    CHECK(kernelPl1 != "72" && row(f, "ppt_pl1_spl").info.current == 72);
    CHECK(row(f, "ppt_pl1_spl").spin->minimum() == 15 && row(f, "ppt_pl1_spl").spin->maximum() == 120);
    row(f, "ppt_pl1_spl").spin->setValue(66);
    row(f, "ppt_pl1_spl").apply->click();
    idle(f);
    CHECK(json("ec.json").value("spl") == 66 && row(f, "ppt_pl1_spl").info.current == 66);
    CHECK(get(attribute("ppt_pl1_spl") + "current_value") == kernelPl1);
    // The limits no kernel attribute stands for: range and default are the firmware's own, not the ones of the table here.
    auto &cl = row(f, "ppt_cpu_cl");
    CHECK(cl.spin->minimum() == 15 && cl.spin->maximum() == 110 && cl.info.current == 60 && cl.info.def == 55 && cl.def->isEnabled());
    cl.def->click();
    CHECK(cl.spin->value() == 55);
    cl.apply->click();
    idle(f);
    CHECK(json("ec.json").value("cpu_cl") == 55 && row(f, "ppt_cpu_cl").info.current == 55);
    // Another page wrote the CPU's temperature register: said, not hidden.
    CHECK(row(f, "cpu_temp").spin->toolTip().contains("90 °C"));
    // Not answered: no number, and nothing to write.
    CHECK(!row(f, "gpu_temp").spin->isEnabled() && !row(f, "gpu_nv_ac_offset").apply->isEnabled());
    // Another model whose firmware lists PL1 tau and the CPU temperature: both rows come with the first read and are there
    // before the next one, as a scene needs them. Not the 16IRX8's other limits.
    fwattrTestMachine = QStringLiteral("83F2|N0CN30WW");
    const auto shows = [&](const char *name) { return std::any_of(f.rows_.cbegin(), f.rows_.cend(), [&](const auto &r) { return r.info.name == QLatin1String(name); }); };
    const auto discovered = [](const char *name) { const auto all = FwattrTab::discover(); return std::any_of(all.cbegin(), all.cend(), [&](const auto &a) { return a.name == QLatin1String(name) && a.viaWmi(); }); };
    CHECK(!discovered("ppt_pl1_tau") && !discovered("cpu_temp"));
    f.rebuild();
    idle(f);
    CHECK(hasTau() && !f.tauSlider_ && shows("cpu_temp") && !shows("ppt_cpu_cl") && !shows("gpu_temp") && !shows("gpu_nv_ac_offset"));
    CHECK(discovered("ppt_pl1_tau") && discovered("cpu_temp"));
    row(f, "ppt_pl1_tau").spin->setValue(48);
    row(f, "ppt_pl1_tau").apply->click();
    idle(f);
    CHECK(json("ec.json").value("pl1_tau") == 48 && row(f, "ppt_pl1_tau").info.current == 48);
    // A range from the kernel is used as soon as there is one.
    attribute("cpu_temp", 95, 97, 85, 100, 1);
    CHECK(!discovered("cpu_temp"));
    CHECK(QDir(attribute("cpu_temp")).removeRecursively());
    fwattrTestMachine = machine;
    withTau = json("ec.json");
    withTau.remove("pl1_tau");
    withTau.remove("spl");
    withTau.remove("cpu_cl");
    withTau.remove("cpu_temp");
    put("ec.json", withTau);
    QFile::remove(root + "/list");
    f.rebuild();
    idle(f);
    CHECK(row(f, "gpu_nv_ctgp").info.wmiAllowed.isEmpty() && row(f, "gpu_nv_ctgp").spin->singleStep() == 1);

    // Dynamic Boost of 0 W where the helper lists it: set, shown, kept for a scene and left again.
    const int boost = json("ec.json").value("boost_up").toInt();
    put(root + "/zero", "1");
    f.rebuild();
    idle(f);
    CHECK(row(f, "gpu_nv_ppab").spin->minimum() == 0 && row(f, "gpu_nv_ppab").spin->value() == boost);
    for (const int watts : {0, boost}) {
        row(f, "gpu_nv_ppab").spin->setValue(watts);
        row(f, "gpu_nv_ppab").apply->click();
        idle(f);
        CHECK(json("ec.json").value("boost_up") == watts && row(f, "gpu_nv_ppab").wmiWritable && row(f, "gpu_nv_ppab").spin->value() == watts);
        CHECK(f.wmiValues().value("gpu_nv_ppab", -1) == watts);
    }
    QFile::remove(root + "/zero");
    f.rebuild();
    idle(f);
    CHECK(row(f, "gpu_nv_ppab").spin->minimum() == 1);

    // The inspector's access column: the app lock and a row that may not be written (FW-10).
    bool sourcesShown = false;  // the power limit sources button is in the dialog, not just created
    const auto access = [&] {
        QString out;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d || d->objectName() != "firmwareParameterInspector") return;
            auto *table = d->findChild<QTableWidget *>();
            for (int i = 0; i < table->rowCount(); ++i) if (table->item(i, 0)->text().contains("gpu_nv_ctgp")) out = table->item(i, 6)->text();
            for (auto *b : d->findChildren<QPushButton *>()) if (b->text() == "Read Power Limit Sources…") sourcesShown = b->isVisible();
            d->reject();
        });
        poll.start(20);
        for (auto *b : f.findChildren<QPushButton *>()) if (b->text() == "Parameter inspector…") { b->click(); break; }
        return out;
    };
    CHECK(access() == "Reported available");
    CHECK(sourcesShown);
    put(root + "/fixed", "1");
    f.rebuild();
    idle(f);
    CHECK(access() == "Not writable");
    QFile::remove(root + "/fixed");
    unlock::Manager::instance().unlocked_ = false;
    CHECK(access() == "Centurion is locked");
    unlock::Manager::instance().unlocked_ = true;

    put(root + "/deaf", "1");
    f.rebuild();
    idle(f);
    CHECK(row(f, "gpu_nv_ctgp").baselineNote->text() == "Unavailable" && shown(row(f, "gpu_nv_ctgp").spin) == "—" && !row(f, "gpu_nv_ctgp").apply->isEnabled());

    // The cache of another BIOS is not used (FW-07).
    const QString cache = root + "/cache/centurion/fwattr-ranges.json";
    auto saved = QJsonDocument::fromJson(get(cache)).object();
    CHECK(saved.value("_machine") == "83RU|OLD");
    auto pl2 = saved.value("ppt_pl2_sppt").toObject();
    pl2["wmae_verified"] = true;
    saved["ppt_pl2_sppt"] = pl2;
    put(cache, QJsonDocument(saved).toJson());
    CHECK(QDir(attribute("ppt_pl2_sppt")).removeRecursively());
    const auto offered = [] { for (const auto &a : FwattrTab::discover()) if (a.name == "ppt_pl2_sppt") return true; return false; };
    CHECK(offered());
    fwattrTestMachine = "83RU|NEW";
    CHECK(!offered());

    // The device is gone: nothing of it stays in the bar (FW-13).
    row(f, "ppt_pl1_spl").spin->setValue(80);
    CHECK(!f.waitingCount_->isHidden());
    CHECK(QDir(base()).removeRecursively() && QDir(fwattrTestWmiDevices).removeRecursively());
    f.rebuild();
    CHECK(f.rows_.isEmpty());
    CHECK(f.waitingCount_->isHidden() && f.findChild<QLabel *>("fwSource")->text() == base());
    idle(f);
}

static void oc(FwattrTab &f) {
    const auto spin = [&](const char *key) { for (const auto &[k, sb] : f.ocSpins_) if (k == QLatin1String(key)) return sb; CHECK(false && "tune"); return f.ocSpins_.first().second; };
    f.show();
    idle(f);
    CHECK(spin("curve_optimizer")->value() == 0 && !f.ocApply_->isEnabled());
    // The BIOS changed elsewhere: Rescan shows it, and a value that waits for Apply stays (FW-05).
    auto reply = json("oc.json"), tunes = reply.value("tunes").toObject();
    tunes["pbo_scalar"] = QJsonObject{{"value", 4}, {"min", 1}, {"max", 10}};
    reply["tunes"] = tunes;
    put("oc.json", reply);
    spin("curve_optimizer")->setValue(-10);
    f.rescan_->click();
    idle(f);
    CHECK(spin("pbo_scalar")->value() == 4 && spin("curve_optimizer")->value() == -10 && f.ocApply_->isEnabled());

    // While it is written: counted as an operation, nothing editable, no second request (FW-02, FW-06).
    put(root + "/slow", "1");
    clear();
    f.ocApply_->click();
    CHECK(f.operationActive() && !f.ocApply_->isEnabled() && !spin("curve_optimizer")->isEnabled() && !f.rescan_->isEnabled());
    f.applyOc();
    spin("curve_optimizer")->setValue(-20);  // even a value that changes now is not the one that was saved
    idle(f);
    CHECK(requests("set_fw_oc_many").size() == 1 && sent("set_fw_oc_many", "values", "curve_optimizer") == -10);
    CHECK(spin("curve_optimizer")->property("stored").toInt() == -10 && f.ocApply_->isEnabled() && f.ocNote_->text().contains("1 change(s) saved"));

    // The report of the first start after the reboot is still there after the next read.
    const QString pending = root + "/state/centurion/fw-nextboot.json";
    auto record = QJsonDocument::fromJson(get(pending)).object();
    record["boot"] = "an earlier boot";
    put(pending, QJsonDocument(record).toJson());
    for (int i = 0; i < 2; ++i) {
        f.rebuild();
        idle(f);
        CHECK(f.ocNote_->text().contains("-10 requested = -10 read back"));
    }
    CHECK(!QFile::exists(pending));

    // No answer: nothing old stays, and the next read brings it back.
    put("oc.json", QJsonObject{{"ok", false}, {"error", "acpi_call is not loaded"}});
    f.rebuild();
    idle(f);
    CHECK(f.ocSpins_.isEmpty() && !f.ocApply_ && f.ocNote_->text().contains("acpi_call is not loaded"));
    put("oc.json", reply);
    f.rebuild();
    idle(f);
    CHECK(spin("curve_optimizer")->value() == -20);
}

// What the page does while it stays open: every event that moves, hides, replaces or greys out a part of it.
struct Unrest : QObject {
    QStringList seen;
    bool eventFilter(QObject *o, QEvent *e) override {
        auto *w = qobject_cast<QWidget *>(o);
        const char *what = nullptr;
        switch (e->type()) {
        case QEvent::Resize: what = "resize"; break;
        case QEvent::Move: what = "move"; break;
        case QEvent::Hide: what = "hide"; break;
        case QEvent::Show: what = "show"; break;
        case QEvent::EnabledChange: what = "enabled"; break;
        case QEvent::ChildRemoved: what = "removed"; break;
        default: break;
        }
        if (w && what && !w->isWindow()) seen << QStringLiteral("%1 %2 %3 \"%4\" in %5").arg(QLatin1String(what), QLatin1String(w->metaObject()->className()), w->objectName(),
                                     w->property("text").toString(), QLatin1String(w->parentWidget()->metaObject()->className()));
        return false;
    }
    void watch(QWidget &page) {
        seen.clear();
        for (auto *w : page.findChildren<QWidget *>()) w->installEventFilter(this);
    }
};

// A scene rewrites the limits while the page is open: the new values come in, and nothing else on the page changes.
static void steady(FwattrTab &f) {
    f.resize(1200, 420);  // lower than its rows, so that there is something to scroll
    f.show();
    idle(f);
    for (int i = 0; i < 20; ++i) { QCoreApplication::processEvents(); ::usleep(2000); }
    auto *bar = qobject_cast<QScrollArea *>(f.tabs_->currentWidget())->verticalScrollBar();
    CHECK(bar->maximum() > 20);
    bar->setValue(20);
    row(f, "ppt_pl2_sppt").spin->setValue(90);  // not applied yet
    f.activateWindow();
    row(f, "ppt_pl1_spl").spin->setFocus();
    const QPointer<QWidget> typing = QApplication::focusWidget();
    CHECK(typing);
    const auto settle = [] { for (int i = 0; i < 20; ++i) { QCoreApplication::processEvents(); ::usleep(2000); } };
    settle();
    Unrest unrest;
    unrest.watch(f);
    QSpinBox *spin = row(f, "gpu_nv_ctgp").spin, *tune = f.ocSpins_.first().second;
    put(attribute("ppt_pl1_spl") + "current_value", "70");
    put("ec.json", QJsonObject{{"ctgp", 100}, {"boost_up", 15}, {"boost_down", 10}});
    f.refreshOnEntry();
    idle(f);
    for (int i = 0; i < 20; ++i) { QCoreApplication::processEvents(); ::usleep(2000); }
    std::fprintf(stderr, "unrest: %d events; rows %s, strip %s, scroll %d, focus %s\n", int(unrest.seen.size()), row(f, "gpu_nv_ctgp").spin == spin ? "kept" : "replaced",
                 f.ocSpins_.first().second == tune ? "kept" : "replaced", f.tabs_->currentWidget()->findChild<QScrollBar *>() ? qobject_cast<QScrollArea *>(f.tabs_->currentWidget())->verticalScrollBar()->value() : -1,
                 typing && QApplication::focusWidget() == typing ? "kept" : "lost");
    for (const QString &s : std::as_const(unrest.seen).mid(0, 12)) std::fprintf(stderr, "  %s\n", qPrintable(s));
    CHECK(row(f, "ppt_pl1_spl").spin->value() == 70 && row(f, "ppt_pl1_spl").info.current == 70);
    CHECK(row(f, "gpu_nv_ctgp").spin->value() == 100 && row(f, "gpu_nv_ctgp").info.current == 100);
    CHECK(row(f, "ppt_pl2_sppt").spin->value() == 90 && row(f, "ppt_pl2_sppt").info.current == 80);
    CHECK(row(f, "gpu_nv_ctgp").spin == spin && f.ocSpins_.first().second == tune && unrest.seen.isEmpty() && bar->value() == 20 && QApplication::focusWidget() == typing);
    // Apply pressed while the values are read again: it waits for them and asks about the new ones.
    clear();
    put(attribute("ppt_pl1_spl") + "current_value", "65");
    spin->setValue(110);
    f.refreshOnEntry();
    CHECK(f.wmiReading_);
    row(f, "gpu_nv_ctgp").apply->click();
    until([&] { return json("ec.json").value("ctgp") == 110; });
    idle(f);
    CHECK(asked("gpu_nv_ctgp: 100 ") == 1 && row(f, "ppt_pl1_spl").spin->value() == 65 && spin->value() == 110);
    // Rescan: the new values go into the rows that are there, and values not applied are dropped.
    settle();
    Unrest rows;  // the part over the bar, whose count of waiting changes goes
    rows.watch(*f.tabs_);
    const QSize room = f.tabs_->size();
    put("ec.json", QJsonObject{{"ctgp", 105}, {"boost_up", 15}, {"boost_down", 10}});
    f.rescan_->click();
    CHECK(f.wmiReading_ && row(f, "gpu_nv_ctgp").baselineNote->isHidden() && spin->value() == 110);
    idle(f);
    settle();
    CHECK(row(f, "gpu_nv_ctgp").spin == spin && spin->value() == 105 && row(f, "ppt_pl2_sppt").spin->value() == 80);
    for (const QString &s : std::as_const(rows.seen)) std::fprintf(stderr, "rescan: %s\n", qPrintable(s));
    CHECK(f.tabs_->size() == room && bar->value() == 20 && std::none_of(rows.seen.cbegin(), rows.seen.cend(), [](const QString &s) { return s.startsWith("resize") || s.startsWith("removed") || s.startsWith("hide"); }));
    // No answer is said in the row, and neither that nor any other note changes a size on the page.
    const auto still = [&](const char *when) {
        settle();
        QStringList moved = rows.seen.filter(QRegularExpression("^(resize|move) "));
        const QString own = '"' + row(f, "gpu_nv_ctgp").baselineNote->text() + '"';  // the note takes its own place
        moved.removeIf([&](const QString &s) { return s.contains(own); });
        for (const QString &s : moved) std::fprintf(stderr, "%s: %s\n", when, qPrintable(s));
        CHECK(moved.isEmpty() && bar->value() == 20);
        rows.seen.clear();
    };
    for (const int width : {1200, 700}) {  // with and without the difference to the factory value
        f.resize(width, 420);
        settle();
        bar->setValue(20);
        rows.watch(*f.tabs_);
        put(root + "/deaf", "1");
        f.rescan_->click();
        idle(f);
        CHECK(row(f, "gpu_nv_ctgp").baselineNote->isVisible() && row(f, "gpu_nv_ctgp").baselineNote->text() == "Unavailable" && shown(spin) == "—");
        still("unavailable");
        for (const QString &note : {QStringLiteral("Not read yet"), QString(300, QLatin1Char('x')) + ' ' + QString(300, QLatin1Char('y'))}) {
            f.showUnknown(row(f, "gpu_nv_ctgp"), note, {});
            still("note");
        }
        QFile::remove(root + "/deaf");
        f.rescan_->click();
        idle(f);
        CHECK(row(f, "gpu_nv_ctgp").baselineNote->isHidden() && spin->value() == 105);
        still("read again");
    }
    f.resize(1200, 420);
    settle();
    // Neither a message under the page nor another power profile takes room from it.
    const QSize page = f.tabs_->size();
    f.showStatus(QString(300, QLatin1Char('x')) + ' ' + QString(300, QLatin1Char('y')), 0);
    for (int i = 0; i < 5; ++i) QCoreApplication::processEvents();
    CHECK(f.tabs_->size() == page);
    put(root + "/platform-profile/platform-profile-0/profile", "balanced");
    f.refreshLockState();
    for (int i = 0; i < 5; ++i) QCoreApplication::processEvents();
    CHECK(f.locked_ && f.banner_->isVisible() && !spin->isEnabled() && f.tabs_->size() == page);
}

// The window tells the open page that a scene or another power profile has rewritten the limits; a page that is not shown waits.
static void window() {
    testFirmware = [] { return QHash<QString, int>(); };
    testHistoryReader = [] { return std::optional<QJsonObject>{}; };
    testOverviewGpu = [] { return false; };
    testOverviewHelper = [](const QJsonObject &, const userhelper::Callback &) {};
    MainWindow w;
    w.show();
    FwattrTab &f = *w.fwattr_;
    const auto shows = [&](int value) { return row(f, "ppt_pl1_spl").spin->value() == value && !f.operationActive(); };
    const auto pause = [] { QElapsedTimer t; t.start(); while (t.elapsed() < 800) QCoreApplication::processEvents(QEventLoop::AllEvents, 20); };
    w.tabs_->setCurrentWidget(&f);
    until([&] { return shows(55); });
    put(attribute("ppt_pl1_spl") + "current_value", "70");
    Q_EMIT w.scenes()->finished("Gaming", true, {});
    until([&] { return shows(70); });
    put(attribute("ppt_pl1_spl") + "current_value", "75");  // applied outside the window, by a game's start
    Q_EMIT w.scenes()->activeSceneChanged("Travel", true);
    until([&] { return shows(75); });
    put(attribute("ppt_pl1_spl") + "current_value", "40");  // Fn+Q
    put(root + "/platform-profile/platform-profile-0/profile", "balanced");
    pp::Watcher::instance().check();
    until([&] { return shows(40) && f.locked_; });
    w.tabs_->setCurrentIndex(0);
    pause();
    clear();
    Q_EMIT w.scenes()->finished("Gaming", true, {});
    pause();
    CHECK(requests("status").isEmpty());
}

/// Built before the sheet is there, as when Centurion starts in the tray; then the window takes every width.
static void sizes() {
    qApp->setStyleSheet({});
    FwattrTab f;
    theme::applySheet(*qApp);
    f.resize(900, 900);
    f.show();
    idle(f);
    for (int width = 900; width <= 3840; width += 20) {
        f.resize(width, 900);
        QCoreApplication::processEvents();
        for (const auto &r : std::as_const(f.rows_)) {
            CHECK(r.spin->width() >= r.spin->sizeHint().width());  // the value with its unit
            CHECK(!r.slider || r.slider->width() >= r.line->width() - 30);  // the rail has the whole row
        }
    }
}

int firmwareTest(int argc, char **argv) {
    const QByteArray test = argc > 2 ? argv[2] : "";
    QTemporaryDir dir;
    CHECK(dir.isValid());
    root = dir.path();
    qputenv("CENTURION_FIRMWARE_TEST_ROOT", root.toUtf8());
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    for (const auto &[var, sub] : {std::pair{"XDG_RUNTIME_DIR", "/run"}, {"XDG_CONFIG_HOME", "/config"}, {"XDG_STATE_HOME", "/state"},
                                   {"XDG_CACHE_HOME", "/cache"}, {"XDG_DATA_HOME", "/data"}, {"HOME", "/home"}})
        qputenv(var, (root + sub).toUtf8());
    pp::testClassDir = root + "/platform-profile";
    put(root + "/platform-profile/platform-profile-0/name", "lenovo-wmi-gamezone");
    put(root + "/platform-profile/platform-profile-0/choices", "low-power balanced performance custom");
    put(root + "/platform-profile/platform-profile-0/profile", "custom");
    CHECK(!base().isEmpty() && !base().startsWith("/sys"));
    QDir(base()).removeRecursively();
    attribute("ppt_pl1_spl", 55, 50, 15, 120, 1);
    attribute("ppt_pl2_sppt", 80, 80, 15, 140, 1);
    attribute("ppt_pl3_fppt", 100, 100, 15, 160, 5);
    attribute("dgpu_enable", 0, 1, 0, 1, 1);
    fwattrTestMachine = "83RU|OLD";
    fwattrTestWmiDevices = root + "/wmi";
    QDir().mkpath(fwattrTestWmiDevices + "/DC2A8805-3A8C-41BA-A6F7-092E0089CD3B");
    put("ec.json", QJsonObject{{"ctgp", 125}, {"boost_up", 15}, {"boost_down", 10}});
    put("oc.json", QJsonObject{{"ok", true}, {"bios_oc_mode", 1}, {"tunes", QJsonObject{
        {"pbo_scalar", QJsonObject{{"value", 1}, {"min", 1}, {"max", 10}}}, {"curve_optimizer", QJsonObject{{"value", 0}, {"min", -50}, {"max", 30}}}}}});

    QApplication app(argc, argv);
    theme::load();
    theme::apply(app);
    unlock::Manager::instance().unlocked_ = true;
    unlock::Manager::instance().session_ = 1;
    answerDialogs();
    if (test == "window") window();
    else if (test == "sizes") sizes();
    else {
        FwattrTab f;
        f.resize(1200, 800);
        if (test == "limits") limits(f);
        else if (test == "oc") oc(f);
        else if (test == "steady") steady(f);
        else CHECK(false && "unknown scenario");
    }
    QDir(base()).removeRecursively();
    return 0;
}
