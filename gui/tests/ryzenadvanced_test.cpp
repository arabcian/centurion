#include "../src/operationclaims.h"
#include "../src/ryzenadvanced.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <cstdio>
#include <utility>

#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c);                                                       \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (false)

static QJsonObject row(const QString &key, int n) {
    return {{"ok", true},
            {"mode", "balanced"},
            {"qualified", true},
            {"experimental_chiplet", true},
            {"live", QJsonObject{{key, n}}},
            {"trial_bounds", QJsonArray{n - 5, n + 5}}};
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    CHECK(!RyzenAdvanced::allowed("custom", "balanced"));
    CHECK(RyzenAdvanced::allowed("", "custom"));
    CHECK(RyzenAdvanced::allowed("custom", "custom"));
    CHECK(!RyzenAdvanced::allowed("balanced", "custom"));
    CHECK(!RyzenAdvanced::knownTargets({{"unknown", 1}}));
    const QJsonObject shared{{"tdc", 80},  {"edc", 90},   {"shaper", QJsonArray{}},
                             {"igpu", -2}, {"scalar", 2}, {"fmax", 5100}};
    auto all = shared;
    for (const auto *key : {"tctl", "ppt", "stapm", "fast", "slow"}) all[key] = 80;
    CHECK(RyzenAdvanced::knownTargets(all));
    CHECK(RyzenAdvanced::forMode("custom", all) == shared);
    CHECK(RyzenAdvanced::forMode("balanced", all) == all);
    CHECK(RyzenAdvanced::forMode("", all).isEmpty());
    CHECK(!RyzenAdvanced::allowed("", ""));
    CHECK(!RyzenAdvanced::allowed("", "other"));
    CHECK(!RyzenAdvanced::allowed("performance", "balanced"));
    CHECK(RyzenAdvanced::allowed("", "quiet"));
    CHECK(RyzenAdvanced::allowed("balanced", "balanced"));
    auto claims = operations::classify("ryzen-co-helper", "advanced_preset");
    CHECK(claims.claims.size() == 1 && claims.claims.front().access == operations::Access::Write);
    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    auto *tabs = new QTabWidget;
    layout->addWidget(tabs);
    tabs->addTab(new QWidget, "CO");
    QList<QJsonObject> calls;
    RyzenAdvanced::Reply pending;
    auto *editor = new RyzenAdvanced(
        tabs, layout, "23",
        [&](QJsonObject req, RyzenAdvanced::Reply reply) {
            calls << req;
            pending = reply;
        },
        [] { return false; }, [] { return quint64(42); });
    auto answer = [&](QJsonObject data) {
        auto cb = std::exchange(pending, {});
        cb(data, {});
        app.processEvents();
    };
    auto feature = [&] { return calls.last().value("params").toObject().value("feature").toString(); };
    editor->setMode("balanced");
    host.resize(850, 540);
    host.show();
    app.processEvents();
    CHECK(calls.isEmpty());
    tabs->setCurrentIndex(1);
    CHECK(calls.size() == 1 && feature() == "shaper");
    auto *combo = host.findChild<QComboBox *>("advancedCurve");
    CHECK(combo && combo->count() == 2);
    QJsonArray matrix;
    for (int i = 0; i < 5; ++i) matrix.append(QJsonArray{-1, -2, -3});
    auto shaper = row("shaper", 0);
    shaper["live"] = QJsonObject{{"shaper", matrix}};
    answer(shaper);
    auto *point = host.findChild<QSpinBox *>("shaper14");
    CHECK(point && point->isEnabled() && point->value() == -3);
    CHECK(editor->targets().isEmpty());
    point->setValue(-4);
    CHECK(editor->targets()["shaper"].toArray()[4].toArray()[2].toInt() == -4);
    CHECK(!editor->includeOffsets());
    combo->setCurrentIndex(1);
    Q_EMIT combo->activated(1);
    CHECK(calls.size() == 2 && feature() == "igpu");
    answer(row("igpu", -2));
    CHECK(host.findChild<QSpinBox *>("igpu0")->value() == -2);
    CHECK(calls.size() == 2);
    tabs->setCurrentIndex(2);
    CHECK(calls.size() == 3 && feature() == "limits");
    QJsonObject limits{{"ok", true},
                       {"mode", "balanced"},
                       {"rows", QJsonObject{{"ppt", row("ppt", 90)},
                                            {"tdc", row("tdc", 80)},
                                            {"edc", row("edc", 100)},
                                            {"scalar", QJsonObject{{"ok", false}, {"error", "unsupported"}}}}}};
    answer(limits);
    auto *ppt = host.findChild<QSpinBox *>("ppt0");
    CHECK(!host.findChild<QSpinBox *>("stapm0"));
    CHECK(ppt->isEnabled() && ppt->value() == 90);
    CHECK(host.findChild<QSpinBox *>("tdc0")->value() == 80 && host.findChild<QSpinBox *>("edc0")->value() == 100);
    CHECK(!host.findChild<QSpinBox *>("scalar0")->isEnabled());
    ppt->setValue(88);
    const auto saved = editor->targets();
    CHECK(saved.size() == 2 && saved["ppt"] == 88);
    auto *read = host.findChild<QPushButton *>("readAdvancedLive");
    read->click();
    CHECK(calls.size() == 4);
    answer(limits);
    CHECK(ppt->value() == 88 && editor->targets() == saved);
    auto *test = host.findChild<QPushButton *>("btnAccent");
    CHECK(test->isEnabled());
    const auto confirm = [] {
        QTimer::singleShot(0, [] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (box) box->button(QMessageBox::Yes)->click();
        });
    };
    confirm();
    test->click();
    CHECK(calls.size() == 5 && calls.last()["op"] == "advanced_trial");
    CHECK(calls.last()["params"].toObject()["target"].toObject() == saved);
    CHECK(calls.last()["params"].toObject()["expected"].toObject()["ppt"] == 90);
    CHECK(editor->active());
    answer({{"ok", true},
            {"verification", "verified"},
            {"trial", "abc"},
            {"can_keep", true},
            {"deadline_ms", 0},
            {"live", saved}});
    CHECK(!ppt->isEnabled());
    for (auto *b : host.findChildren<QPushButton *>())
        if (b->text() == "Revert now") b->click();
    CHECK(calls.last()["op"] == "trial_revert");
    answer({{"ok", true}, {"state", "original"}});
    CHECK(!editor->active() && feature() == "limits");
    answer(limits);
    editor->setMode("custom");
    auto custom = limits;
    custom["mode"] = "custom";
    auto rows = custom["rows"].toObject();
    rows["scalar"] = row("scalar", 2);
    rows["fmax"] = row("fmax", 5100);
    custom["rows"] = rows;
    answer(custom);
    CHECK(!test->isEnabled() && !ppt->isEnabled() && editor->targets() == saved);
    auto *note = host.findChild<QLabel *>("ryzenCustomPolicy");
    CHECK(note && note->isVisible() && note->text().contains("FW Attributes"));
    auto *tctl = host.findChild<QSpinBox *>("tctl0");
    CHECK(tctl && !tctl->isHidden() && !tctl->isEnabled() && tctl->text() == "—");
    rows["tctl"] = row("tctl", 90);
    custom["rows"] = rows;
    read->click();
    answer(custom);
    CHECK(!tctl->isEnabled() && tctl->value() == 90);
    CHECK(!host.findChild<QCheckBox *>("include_tctl")->isEnabled());
    for (const auto *key : {"tdc0", "edc0", "scalar0", "fmax0"}) CHECK(host.findChild<QSpinBox *>(key)->isEnabled());
    editor->load({{"tctl", 88}, {"ppt", 85}}, false);
    CHECK(!test->isEnabled() && !editor->includeOffsets());
    const QJsonObject mixed{{"tctl", 88}, {"ppt", 85}, {"tdc", 79}};
    editor->load(mixed, false);
    CHECK(test->isEnabled() && !tctl->isEnabled() && tctl->value() == 88);
    confirm();
    test->click();
    const auto params = calls.last()["params"].toObject();
    CHECK(calls.last()["op"] == "advanced_trial" && params["mode"] == "custom");
    CHECK((params["target"].toObject() == QJsonObject{{"tdc", 79}}));
    CHECK((params["expected"].toObject() == QJsonObject{{"tdc", 80}}));
    // Switching away and back invalidates a pending trial even when the name matches.
    editor->setMode("balanced");
    editor->setMode("custom");
    answer({{"ok", true},
            {"verification", "verified"},
            {"trial", "stale"},
            {"can_keep", true},
            {"deadline_ms", qint64(9000000000000LL)},
            {"live", params["target"]}});
    CHECK(editor->active() && host.findChild<QPushButton *>("keepAdvanced")->isHidden());
    for (auto *b : host.findChildren<QPushButton *>())
        if (b->text() == "Revert now") b->click();
    CHECK(calls.last()["op"] == "trial_revert");
    answer({{"ok", true}, {"state", "original"}});
    CHECK(!editor->active() && editor->targets() == mixed);
    answer(custom);
    tabs->setCurrentIndex(1);
    auto customGpu = row("igpu", -2);
    customGpu["mode"] = "custom";
    answer(customGpu);
    CHECK(host.findChild<QSpinBox *>("igpu0")->isEnabled());
    combo->setCurrentIndex(0);
    Q_EMIT combo->activated(0);
    auto customShaper = shaper;
    customShaper["mode"] = "custom";
    answer(customShaper);
    CHECK(point->isEnabled() && note->isVisible());
    combo->setCurrentIndex(1);
    tabs->setCurrentIndex(2);
    answer(custom);
    editor->load(saved, false);
    editor->setMode("balanced");
    editor->setMode("custom");
    answer(limits);
    CHECK(!ppt->isEnabled());
    answer(custom);
    editor->load({}, false);
    CHECK(editor->includeOffsets() && editor->targets().isEmpty());
    editor->load(saved, true);
    CHECK(editor->includeOffsets() && editor->targets() == saved);
    editor->setMode("balanced");
    answer(limits);
    CHECK(!note->isVisible());
    CHECK(!test->isEnabled()); // Shaper still needs a fresh snapshot in this mode.
    tabs->setCurrentIndex(1);
    answer(row("igpu", -2));
    combo->setCurrentIndex(0);
    Q_EMIT combo->activated(0);
    answer(shaper);
    CHECK(test->isEnabled() && point->value() == -4);
    // A separate, explicit opt-in is necessary to let scenes replay the group.
    confirm();
    test->click();
    CHECK(calls.last()["op"] == "advanced_trial");
    answer({{"ok", true},
            {"verification", "verified"},
            {"trial", "two"},
            {"can_keep", true},
            {"deadline_ms", qint64(9000000000000LL)},
            {"live", saved}});
    auto *approve = host.findChild<QCheckBox *>("approveAdvanced");
    CHECK(approve && !approve->isChecked() && approve->isVisible());
    approve->click();
    confirm();
    host.findChild<QPushButton *>("keepAdvanced")->click();
    CHECK(calls.last()["op"] == "trial_keep");
    CHECK(calls.last()["params"].toObject()["approve_preset"] == true);
    CHECK(calls.last()["params"].toObject()["trial"] == "two");
    answer({{"ok", true}, {"kept", true}});
    CHECK(!editor->active() && feature() == "shaper");
    answer(shaper);
    auto malformed = shaper;
    malformed["live"] = QJsonObject{{"shaper", QJsonArray{1, 2}}};
    read->click();
    answer(malformed);
    CHECK(!test->isEnabled() && !point->isEnabled() && editor->targets() == saved);
    // A read discarded after a mode change on a hidden page must not leave "Reading…" behind.
    read->click();
    host.hide();
    editor->setMode("custom");
    answer(shaper);
    for (auto *l : host.findChildren<QLabel *>()) CHECK(!l->text().startsWith("Reading live values"));
    QWidget dragon;
    auto *outer = new QVBoxLayout(&dragon);
    auto *pages = new QTabWidget;
    outer->addWidget(pages);
    pages->addTab(new QWidget, "CO");
    auto *mobile = new RyzenAdvanced(
        pages, outer, "20",
        [&](QJsonObject req, RyzenAdvanced::Reply reply) {
            calls << req;
            pending = reply;
        },
        [] { return false; }, [] { return quint64(42); });
    mobile->setMode("balanced");
    dragon.show();
    pages->setCurrentIndex(1);
    CHECK(feature() == "igpu" && dragon.findChild<QComboBox *>("advancedCurve")->count() == 1);
    answer(row("igpu", 0));
    pages->setCurrentIndex(2);
    auto powerRows = limits["rows"].toObject();
    powerRows["stapm"] = row("stapm", 60);
    powerRows["slow"] = row("slow", 70);
    limits["rows"] = powerRows;
    answer(limits);
    CHECK(dragon.findChild<QSpinBox *>("stapm0")->value() == 60);
    CHECK(dragon.findChild<QSpinBox *>("slow0")->value() == 70);
    CHECK(!dragon.findChild<QSpinBox *>("fast0"));
    CHECK(dragon.findChild<QSpinBox *>("ppt0")->value() == 90);
    return 0;
}
