// TestingKnobDialog against a fake helper with one PCIe setting. The test binary is its own pkexec
// (CENTURION_PRIVILEGED_FIXTURE): started with one argument it plays the helper and keeps the "hardware" in $FAKE_HARDWARE.
#include "../src/testingknobdialog.h"
#include "../src/trialbar.h"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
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
    const auto req = QJsonDocument::fromJson(in.readAll()).object();
    const auto op = req.value("op").toString();
    auto hw = hardware();
    QJsonObject reply{{"ok", true}};
    if (op == "testing_knobs") {
        QJsonObject row{{"kind", "pcie"}, {"id", "0000:00:01.1"}, {"identity", "x"}, {"label", "Port"},
            {"values", QJsonArray{hw.value("value")}},
            {"fields", QJsonArray{QJsonObject{{"label", "Target"}, {"choices", QJsonArray{1, 2, 3, 4}}}}}};
        if (hw.contains("original")) row.insert("original", QJsonArray{hw.value("original")});
        reply.insert("items", QJsonArray{row});
        reply.insert("trial", hw.value("trial"));
    } else if (op == "testing_write") {
        if (!hw.contains("original")) hw.insert("original", hw.value("value"));
        hw.insert("before", hw.value("value"));
        hw.insert("value", req.value("values").toArray().at(0));
        const QJsonObject trial{{"id", "t"}, {"deadline_ms", TrialBar::nowMs() + hw.value("trial_ms").toInteger()}};
        hw.insert("trial", trial);
        reply.insert("trial", trial);
    } else if (op == "testing_restore") {
        if (req.value("id") != "0000:00:01.1") return 1;
        hw.insert("value", hw.take("original"));
    } else {
        if (req.value("trial") != "t") return 1;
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

    // No answer in time.
    auto hw = hardware();
    hw.insert("trial_ms", 2500);
    setHardware(hw);
    CHECK(change(2) && hardware().value("value") == 2);
    CHECK(idle() && hardware().value("value") == 4 && !keep->isVisible());

    // Access revoked during a trial: the window goes, root's timer is left to end it.
    CHECK(change(2));
    dialog.revoke();
    CHECK(!dialog.isVisible() && hardware().value("value") == 2);
    if (!failures) std::puts("testingknobdialog: ok");
    return failures ? 1 : 0;
}
