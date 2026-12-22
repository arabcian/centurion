// TestingKnobDialog, TestingExperiment, NvmeLoad and LimitWatch against a fake helper with one PCIe setting. The test binary is its own pkexec
// (CENTURION_PRIVILEGED_FIXTURE): started with one argument it plays the helper and keeps the "hardware" in $FAKE_HARDWARE.
#include "../src/limitwatch.h"
#include "../src/nvmeload.h"
#include "../src/testingexperiment.h"
#include "../src/testingknobdialog.h"
#include "../src/trialbar.h"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <functional>

namespace systools { QString installCommand(const QString &tool) { return tool; } }

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static QJsonObject hardware() {
    QFile f(qEnvironmentVariable("FAKE_HARDWARE"));
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject{};
}
static void setHardware(const QJsonObject &hw) {
    QFile f(qEnvironmentVariable("FAKE_HARDWARE"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QJsonDocument(hw).toJson());
}

static int helper() {
    QFile in, out;
    if (!in.open(stdin, QIODevice::ReadOnly) || !out.open(stdout, QIODevice::WriteOnly)) return 1;
    const auto req = QJsonDocument::fromJson(in.readLine()).object();
    const auto op = req.value("op").toString();
    auto hw = hardware();
    QJsonObject reply{{"ok", true}};
    if (op == "nvme_load") {
        const auto say = [&](const QJsonObject &line) { out.write(QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n'); out.flush(); };
        if (req.value("controller") != "nvme0") { say({{"ok", false}, {"error", "The controller is not live"}}); return 1; }
        say({{"thermal", QJsonObject{{"warning_k", 355}}}, {"limit_c", 82}, {"seconds", 180}});
        for (int t = 0; t < 3; ++t) say({{"t", t}, {"temp_c", 40 + t}});
        in.readAll(); // until stdin closes
        hw.insert("load_ended", true);
        setHardware(hw);
        say({{"ok", true}, {"stopped", "stopped"}, {"read_mb", 5000}, {"other_mb", 7}});
        return 0;
    }
    if (op == "monitor_stream") {
        if (!req.value("params").toObject().value("limits").toBool()) return 1;
        const auto say = [&](double watts) {
            out.write(QJsonDocument(QJsonObject{{"cores", QJsonArray{}}, {"pm", QJsonObject{{"limits", QJsonArray{QJsonObject{
                {"name", "PPT fast"}, {"unit", "W"}, {"limit", watts}, {"value", 12.0}}}}}}}).toJson(QJsonDocument::Compact) + '\n');
            out.flush();
        };
        say(75);
        in.readAll();
        return 0;
    }
    if (req.value("section") == "nvidia" || req.value("kind") == "nvidia") {
        const QString id = "NVreg_EnablePCIeErrorRecovery";
        if (op == "testing_write") hw.insert("override", req.value("values").toArray().at(0));
        else if (op == "testing_restore")
            reply.insert("results", QJsonArray{QJsonObject{{"kind", "nvidia"}, {"label", id}, {"original", QJsonArray{""}},
                {"applied", QJsonArray{hw.take("override")}}, {"live", QJsonArray{""}}}});
        QJsonObject row{{"kind", "nvidia"}, {"id", id}, {"identity", ""}, {"label", id}, {"values", QJsonArray{hw.value("override").toString()}},
            {"fields", QJsonArray{QJsonObject{{"label", id}, {"text", true}, {"running", "0"}}}}};
        if (hw.contains("override")) row.insert("original", QJsonArray{""});
        reply.insert("items", QJsonArray{row});
    } else if (op == "testing_knobs") {
        QJsonObject row{{"kind", "pcie"}, {"id", "0000:00:01.1"}, {"identity", "x"}, {"label", "Port"},
            {"values", QJsonArray{hw.value("value")}},
            {"fields", QJsonArray{QJsonObject{{"label", "Target"}, {"choices", QJsonArray{1, 2, 3, 4}}}}}};
        if (hw.contains("original")) row.insert("original", QJsonArray{hw.value("original")});
        reply.insert("items", QJsonArray{row});
        reply.insert("trial", hw.value("trial"));
    } else if (op == "disk_latency") {
        if (req.value("target") != "0000:00:01.1") return 1;
        // Generation 1 answers 2 ms later after a long pause.
        const double slow = hw.value("value") == 1 ? 2100 : 100;
        reply.insert("disks", QJsonArray{QJsonObject{{"name", "nvme0n1"}, {"short", QJsonArray{90, 91, 92, 93}}, {"long", QJsonArray{slow, slow + 1, slow + 2, slow + 3}}}});
    } else if (op == "testing_write") {
        if (!hw.contains("original")) hw.insert("original", hw.value("value"));
        hw.insert("before", hw.value("value"));
        hw.insert("trial_s", req.value("trial_s"));
        hw.insert("value", req.value("values").toArray().at(0));
        const QJsonObject trial{{"id", "t"}, {"deadline_ms", TrialBar::nowMs() + hw.value("trial_ms").toInteger()}};
        hw.insert("trial", trial);
        reply.insert("trial", trial);
    } else if (op == "testing_restore") {
        if (req.value("id") != "0000:00:01.1") return 1;
        const auto set = hw.value("value");
        hw.insert("value", hw.take("original"));
        reply.insert("results", QJsonArray{QJsonObject{{"kind", "pcie"}, {"label", "Port"}, {"original", QJsonArray{hw.value("value")}},
            {"applied", QJsonArray{set}}, {"live", QJsonArray{hw.value("value")}}}});
    } else {
        if (req.value("trial") != "t") return 1;
        if (!hw.contains("trial")) reply.insert("already_ended", true);
        hw.remove("trial");
        if (op == "testing_revert") hw.insert("value", hw.value("before"));
        else if (op != "testing_keep") return 1;
    }
    setHardware(hw);
    out.write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
    return 0;
}

static bool waitFor(const std::function<bool()> &done, int ms = 15000) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

static void loads() {
    const auto program = QCoreApplication::applicationFilePath();
    NvmeLoad load("nvme0");
    int ended = 0;
    QObject::connect(&load, &NvmeLoad::finished, [&] { ++ended; });
    load.start(program);
    CHECK(waitFor([&] { return load.run().value("samples").toArray().size() == 3; }));
    CHECK(!ended && load.run().value("limit_c") == 82 && load.run().value("thermal").toObject().value("warning_k") == 355);
    load.stop();
    CHECK(waitFor([&] { return ended > 0; }));
    CHECK(load.run().value("stopped") == "stopped" && load.run().value("other_mb") == 7 && !load.run().contains("error"));

    // Nobody is left to stop it: the load still ends.
    auto hw = hardware();
    hw.remove("load_ended");
    setHardware(hw);
    auto *orphan = new NvmeLoad("nvme0");
    orphan->start(program);
    CHECK(waitFor([&] { return orphan->run().contains("samples"); }));
    delete orphan;
    CHECK(waitFor([] { return hardware().value("load_ended").toBool(); }));

    for (const QString drive : {"nvme9", ""}) {
        NvmeLoad refused(drive);
        bool done = false;
        QObject::connect(&refused, &NvmeLoad::finished, [&] { done = true; });
        refused.start(drive.isEmpty() ? QString() : program);
        CHECK(waitFor([&] { return done; }) && !refused.run().value("error").toString().isEmpty());
    }
    CHECK(ended == 1);
}

static void watches() {
    using namespace healthtesting;
    double pl1 = 60;
    const LimitWatch::Sampler sampler = [&](auto done) {
        QTimer::singleShot(0, [&pl1, done] { done(LimitSample{{"boot", "balanced", "AC", {}}, {{"PL1 (W)", pl1}}, {}}); });
    };
    const auto finished = [](LimitWatch &watch) {
        auto count = std::make_shared<int>(0);
        QObject::connect(&watch, &LimitWatch::finished, [count] { ++*count; });
        return count;
    };
    LimitWatch watch(sampler, 60000, 50, nullptr);
    const auto count = finished(watch);
    watch.start(QCoreApplication::applicationFilePath());
    CHECK(waitFor([&] { return watch.log().report().toText().contains("SMU PPT fast (W)"); }));
    pl1 = 45;
    CHECK(waitFor([&] { return watch.log().changes() == 1; }) && *count == 0);
    watch.stop();
    watch.stop();
    CHECK(*count == 1 && !watch.log().report().toText().contains("effective limits were not read"));
    CHECK(watch.log().ended == "Stopped before the planned length");

    // Without ryzen_smu it still watches, says so, and ends by itself.
    LimitWatch firmware(sampler, 300, 50, nullptr);
    const auto over = finished(firmware);
    firmware.start({});
    CHECK(waitFor([&] { return *over == 1; }) && firmware.log().samples() >= 3 && firmware.log().ended == "Planned length reached");
    CHECK(firmware.log().report().toText().contains("effective limits were not read. ryzen_smu is not loaded."));
}

static void experiments(const QJsonObject &write) {
    using namespace healthtesting;
    PowerSample now{"boot", "balanced", "battery", 0.0};
    int reading = 0;
    std::function<void()> onSample = [] {};
    const TestingExperiment::Readers readers{
        [&](auto done) {
            // Generation 1 saves 2 W. Every reading is new.
            onSample();
            auto sample = now;
            if (sample.watts) sample.watts = (hardware().value("value") == 1 ? 8.0 : 10.0) + 0.01 * (reading++ % 5);
            done(sample);
        },
        [](auto done) { QTimer::singleShot(0, [done] { done(LinkRun{}); }); }};
    const auto run = [&](const std::function<void(TestingExperiment &)> &during = {}) {
        TestingExperiment experiment(write, "Gen 4", "Gen 1", readers, {100, 400, 40}, nullptr);
        std::optional<AbRun> result;
        QObject::connect(&experiment, &TestingExperiment::finished, [&](const AbRun &r) { CHECK(!result); result = r; });
        experiment.start();
        if (during) during(experiment);
        CHECK(waitFor([&] { return result.has_value(); }));
        return result.value_or(AbRun{});
    };
    const auto onB = [] { return waitFor([] { return hardware().value("value") == 1; }); };

    auto result = run();
    CHECK(result.error.isEmpty() && result.blocks.size() == 4);
    for (int i = 0; i < 4 && result.blocks.size() == 4; ++i) {
        CHECK(result.blocks[i].size() >= 3);
        for (const auto &sample : result.blocks[i]) CHECK((*sample.watts < 9) == (i == 1 || i == 2));
    }
    CHECK(hardware().value("value") == 4 && !hardware().contains("trial") && hardware().value("trial_s") == 75);
    const auto text = abReport(result).toText();
    CHECK(result.latencyError.isEmpty() && text.contains("nvme0n1 took 2.00 ms longer to answer with B after a 3 s pause"));

    // Stopped while B is on, and while B is being written: A comes back both times.
    result = run([&](TestingExperiment &e) { CHECK(onB()); e.stop("stopped"); });
    CHECK(result.error == "stopped" && hardware().value("value") == 4);
    bool writing = false;
    result = run([&](TestingExperiment &e) {
        QObject::connect(&e, &TestingExperiment::progress, [&](const QString &text) { writing |= text.contains("password"); });
        CHECK(waitFor([&] { return writing; }));
        e.stop("stopped");
    });
    CHECK(result.error == "stopped" && hardware().value("value") == 4 && !hardware().contains("trial"));

    // The profile changes during B.
    onSample = [&] { if (hardware().value("value") == 1) now.profile = "performance"; };
    result = run();
    CHECK(!result.error.isEmpty() && hardware().value("value") == 4);
    onSample = [] {};
    now.profile = "balanced";

    // Root's timer was first: B's blocks cannot be trusted.
    result = run([&](TestingExperiment &) { CHECK(onB()); auto hw = hardware(); hw.remove("trial"); setHardware(hw); });
    CHECK(result.error.contains("ended before"));

    // On the charger nothing is written.
    now.supply = "AC";
    now.watts.reset();
    auto hw = hardware();
    hw.insert("trial_s", 0);
    setHardware(hw);
    result = run();
    CHECK(result.error.contains("battery") && hardware().value("trial_s") == 0);
}

int main(int argc, char **argv) {
    if (argc == 2) return helper();
    QTemporaryDir state;
    qputenv("XDG_STATE_HOME", state.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", state.path().toUtf8());
    qputenv("FAKE_HARDWARE", state.filePath("hw.json").toUtf8());
    QApplication app(argc, argv);
    setHardware({{"value", 4}, {"trial_ms", 60000}});

    TestingKnobDialog dialog(QStringLiteral("pcie"), nullptr);
    dialog.open();
    const auto button = [&](const QString &text) -> QPushButton * {
        for (auto *b : dialog.findChildren<QPushButton *>()) if (b->text() == text) return b;
        qFatal("no button %s", qPrintable(text));
    };
    auto *apply = button("Apply"), *restore = button("Restore original value"), *keep = button("Keep"), *revert = button("Revert now");
    const auto field = [&]() -> QComboBox * {
        for (auto *box : dialog.findChildren<QComboBox *>()) if (box->count() == 4) return box;
        return nullptr;
    };
    const auto idle = [&] { return waitFor([&] { return button("Refresh")->isEnabled(); }); };
    const auto change = [&](int generation) {
        CHECK(field() && field()->isEnabled());
        field()->setCurrentText(QStringLiteral("Gen %1").arg(generation));
        CHECK(apply->isEnabled());
        apply->click();
        return waitFor([&] { return keep->isVisible() && keep->isEnabled(); });
    };
    CHECK(idle() && !restore->isEnabled() && !keep->isVisible());

    // A trial blocks everything but its two answers, Close included.
    CHECK(change(3) && !apply->isEnabled() && !restore->isEnabled() && !field()->isEnabled());
    dialog.close();
    CHECK(dialog.isVisible());
    keep->click();
    CHECK(idle() && !keep->isVisible() && hardware().value("value") == 3 && restore->isEnabled());

    // Revert goes back one step, "original" to the first value.
    CHECK(change(1));
    revert->click();
    CHECK(idle() && hardware().value("value") == 3 && restore->isEnabled());
    restore->click();
    CHECK(idle() && hardware().value("value") == 4 && !restore->isEnabled());
    const auto says = [](const QDialog &d, const QString &text) { for (auto *l : d.findChildren<QLabel *>()) if (l->text().contains(text)) return true; return false; };
    CHECK(says(dialog, "Port: original 4 · set in Testing 3 · now 4. Restored"));

    // No answer in time.
    auto hw = hardware();
    hw.insert("trial_ms", 2500);
    setHardware(hw);
    CHECK(change(2) && hardware().value("value") == 2);
    CHECK(idle() && hardware().value("value") == 4 && !keep->isVisible());

    // A/B hands the write for the edited value over and closes; nothing is written here.
    QJsonObject write;
    {
        TestingKnobDialog other(QStringLiteral("pcie"), nullptr);
        other.open();
        QObject::connect(&other, &TestingKnobDialog::compareRequested, [&](const QJsonObject &w, const QString &setting, const QString &a, const QString &b) {
            write = w;
            CHECK(setting == "Port" && a == "Gen 4" && b == "Gen 1");
        });
        QPushButton *compare = nullptr;
        QComboBox *box = nullptr;
        CHECK(waitFor([&] { for (auto *c : other.findChildren<QComboBox *>()) if (c->count() == 4 && c->isEnabled()) box = c; return box; }));
        for (auto *b : other.findChildren<QPushButton *>()) if (b->text() == "Run A/B…") compare = b;
        CHECK(compare && !compare->isEnabled());
        box->setCurrentText("Gen 1");
        CHECK(compare->isEnabled());
        QTimer::singleShot(0, [&] { for (auto *w : QApplication::topLevelWidgets()) if (auto *m = qobject_cast<QMessageBox *>(w)) m->button(QMessageBox::Ok)->click(); });
        compare->click();
        CHECK(!other.isVisible() && write.value("values") == QJsonArray{1} && write.value("expected") == QJsonArray{4} && hardware().value("value") == 4);
    }
    // A driver option: the save and its restore are both announced, with the override before and after.
    {
        TestingKnobDialog other(QStringLiteral("nvidia"), nullptr);
        other.open();
        QStringList saved;
        QObject::connect(&other, &TestingKnobDialog::nvidiaSaved, [&](const QString &name, const QString &old, const QString &now) { saved << name + ":" + old + ">" + now; });
        const auto button = [&](const char *text) { for (auto *b : other.findChildren<QPushButton *>()) if (b->text() == text) return b; return static_cast<QPushButton *>(nullptr); };
        QLineEdit *edit = nullptr;
        const auto ready = [&](const QString &value) { return waitFor([&] { edit = other.findChild<QLineEdit *>(); return edit && edit->isEnabled() && edit->text() == value; }); };
        CHECK(ready(""));
        edit->setText("1");
        button("Save for next load")->click();
        CHECK(waitFor([&] { return saved.size() == 1; }) && ready("1"));
        button("Restore original value")->click();
        CHECK(waitFor([&] { return saved.size() == 2; }) && ready(""));
        // The saved file is back, the running module is not claimed to be.
        CHECK(says(other, "now — (saved). Saved value restored. The running module keeps its value"));
        CHECK(saved == QStringList({"NVreg_EnablePCIeErrorRecovery:>1", "NVreg_EnablePCIeErrorRecovery:1>"}));
    }
    hw = hardware();
    hw.insert("trial_ms", 60000);
    setHardware(hw);
    experiments(write);
    loads();
    watches();

    // Access revoked during a trial: the window goes, root's timer is left to end it.
    CHECK(change(2));
    dialog.revoke();
    CHECK(!dialog.isVisible() && hardware().value("value") == 2);
    if (!failures) std::puts("testingknobdialog: ok");
    return failures ? 1 : 0;
}
