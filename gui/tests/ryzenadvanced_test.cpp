#include "../src/operationclaims.h"
#include "../src/pagerefresh.h"
#include "../src/ryzenadvanced.h"
#include "../src/ryzenverification.h"
#include <QApplication>
#include <QCheckBox>
#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QTreeWidget>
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
    {
        using ryzenverification::describe;
        const QJsonArray rows{QJsonObject{{"ccd", 0}, {"slot", 3}, {"requested", -30}, {"observed", -25}}};
        const auto clamp = describe({{"verification", "mismatch"}, {"verification_class", "clamped"},
                                     {"possible_clamp", true}, {"verification_rows", rows}}, false);
        CHECK(clamp.tone == "err");
        CHECK(clamp.summary.contains("not confirmed"));
        CHECK(clamp.samples.size() == 1 && clamp.samples[0].contains("requested -30, observed -25"));
        CHECK(describe({{"verification", "conflict"}, {"possible_clamp", true}}, false).summary.contains("conflict"));
        CHECK(!describe({{"verification", "conflict"}, {"possible_clamp", true}}, false).summary.contains("clamping"));
        CHECK(describe({{"verification", "unavailable"}}, true).tone != "ok");
        CHECK(describe({}, true).tone != "ok");
        CHECK(describe({{"verification", "verified"}}, false).tone != "ok");
        CHECK(describe({{"verification", "verified"}}, true).tone == "ok");
        CHECK(describe({{"verification_rows", QJsonArray{QJsonObject{{"ccd", 0}}}}}, false).samples.isEmpty());
    }

    // Parent stack navigation must emit the same refresh as direct page navigation.
    {
        QStackedWidget parent;
        auto *other = new QWidget;
        auto *remembered = new QWidget;
        parent.addWidget(other);
        parent.addWidget(remembered);
        int refreshes = 0;
        auto *activation = new PageRefresh(remembered, &parent, [&] { ++refreshes; });
        parent.show();
        app.processEvents();
        CHECK(refreshes == 0);
        parent.setCurrentWidget(remembered);
        activation->request();
        activation->request();
        app.processEvents();
        CHECK(refreshes == 1);
        parent.setCurrentWidget(other);
        parent.setCurrentWidget(remembered);
        parent.setCurrentWidget(other);
        app.processEvents();
        CHECK(refreshes == 1);
        parent.setCurrentWidget(remembered);
        app.processEvents();
        CHECK(refreshes == 2);
    }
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
    bool busy = false;
    QString actualMode = "balanced";
    auto *editor = new RyzenAdvanced(
        tabs, layout, "23",
        [&](QJsonObject req, RyzenAdvanced::Reply reply) {
            if (req["op"] == "curve_capabilities") return reply({{"ok", true}}, {});
            calls << req;
            pending = reply;
        },
        [&] { return busy; }, [] { return quint64(42); }, [&] { return actualMode; });
    auto answer = [&](QJsonObject data) {
        app.processEvents(); // activation requests are coalesced after navigation
        auto cb = std::exchange(pending, {});
        cb(data, {});
        app.processEvents();
    };
    auto feature = [&] { return calls.last().value("params").toObject().value("feature").toString(); };
    actualMode = "balanced"; editor->setMode(actualMode);
    host.resize(850, 540);
    host.show();
    app.processEvents();
    CHECK(calls.isEmpty());
    tabs->setCurrentIndex(1);
    app.processEvents();
    CHECK(calls.size() == 1 && feature() == "limits");
    QJsonArray matrix;
    for (int i = 0; i < 5; ++i) matrix.append(QJsonArray{-1, -2, -3});
    auto shaper = row("shaper", 0);
    shaper["live"] = QJsonObject{{"shaper", matrix}};
    QJsonObject limits{{"ok", true},
                       {"mode", "balanced"},
                       {"rows", QJsonObject{{"ppt", row("ppt", 90)},
                                            {"tdc", row("tdc", 80)},
                                            {"edc", row("edc", 100)},
                                            {"scalar", QJsonObject{{"ok", false}, {"error", "unsupported"}}}}}};
    // The page reads the limits, the iGPU and Curve Shaper in turn.
    const auto answerPage = [&](QJsonObject first, const QString &mode, QJsonObject third) {
        app.processEvents();
        if (feature() != "limits") return false;
        answer(first);
        if (feature() != "igpu") return false;
        auto gpu = row("igpu", -2);
        gpu["mode"] = mode;
        answer(gpu);
        if (feature() != "shaper") return false;
        third["mode"] = mode;
        answer(third);
        return !pending;
    };
    CHECK(answerPage(limits, "balanced", shaper));
    CHECK(calls.size() == 3);
    auto *point = host.findChild<QSpinBox *>("shaper14");
    CHECK(point && point->isEnabled() && point->value() == -3);
    CHECK(editor->targets().isEmpty());
    point->setValue(-4);
    CHECK(editor->targets()["shaper"].toArray()[4].toArray()[2].toInt() == -4);
    CHECK(!editor->includeOffsets());
    CHECK(host.findChild<QSpinBox *>("igpu0")->value() == -2);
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
    CHECK(answerPage(limits, "balanced", shaper));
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
    CHECK(calls.size() == 7 && calls.last()["op"] == "advanced_trial");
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
    CHECK(answerPage(limits, "balanced", shaper));
    actualMode = "custom"; editor->setMode(actualMode);
    auto custom = limits;
    custom["mode"] = "custom";
    auto rows = custom["rows"].toObject();
    rows["scalar"] = row("scalar", 2);
    rows["fmax"] = row("fmax", 5100);
    custom["rows"] = rows;
    CHECK(answerPage(custom, "custom", shaper));
    CHECK(test->isEnabled() && !ppt->isEnabled() && point->isEnabled() && editor->targets() == saved);
    auto *note = host.findChild<QLabel *>("ryzenCustomPolicy");
    CHECK(note && note->isVisible() && note->text().contains("FW Attributes"));
    auto *tctl = host.findChild<QSpinBox *>("tctl0");
    CHECK(tctl && !tctl->isHidden() && !tctl->isEnabled() && tctl->text() == "—");
    rows["tctl"] = row("tctl", 90);
    custom["rows"] = rows;
    read->click();
    CHECK(answerPage(custom, "custom", shaper));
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
    actualMode = "balanced"; editor->setMode(actualMode);
    actualMode = "custom"; editor->setMode(actualMode);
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
    CHECK(answerPage(custom, "custom", shaper));
    CHECK(host.findChild<QSpinBox *>("igpu0")->isEnabled() && point->isEnabled() && note->isVisible());
    editor->load(saved, false);
    actualMode = "balanced"; editor->setMode(actualMode);
    app.processEvents(); // let the obsolete request start before changing mode
    actualMode = "custom"; editor->setMode(actualMode);
    answer(limits);
    CHECK(!ppt->isEnabled());
    CHECK(answerPage(custom, "custom", shaper));
    editor->load({}, false);
    CHECK(editor->includeOffsets() && editor->targets().isEmpty());
    editor->load(saved, true);
    CHECK(editor->includeOffsets() && editor->targets() == saved);
    actualMode = "balanced"; editor->setMode(actualMode);
    answer(limits);
    CHECK(!note->isVisible());
    answer(row("igpu", -2));
    CHECK(!test->isEnabled()); // Shaper still needs a fresh snapshot in this mode.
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
    CHECK(!editor->active());
    CHECK(answerPage(limits, "balanced", shaper));
    auto malformed = shaper;
    malformed["live"] = QJsonObject{{"shaper", QJsonArray{1, 2}}};
    read->click();
    CHECK(answerPage(limits, "balanced", malformed));
    CHECK(!test->isEnabled() && !point->isEnabled() && editor->targets() == saved);
    // A read discarded after a mode change on a hidden page must not leave "Reading…" behind.
    read->click();
    host.hide();
    actualMode = "custom"; editor->setMode(actualMode);
    answer(limits);
    for (auto *l : host.findChildren<QLabel *>()) CHECK(!l->text().startsWith("Reading live values"));
    // Reopening with a remembered page must repopulate without a tab change.
    const int hiddenCount = calls.size();
    app.processEvents();
    CHECK(calls.size() == hiddenCount);
    host.show();
    app.processEvents();
    CHECK(calls.size() == hiddenCount + 1 && feature() == "limits");
    CHECK(answerPage(custom, "custom", shaper));
    CHECK(!ppt->isEnabled());
    host.hide();
    // Simulate a change without a watcher notification, as with a delayed Fn+Q event.
    actualMode = "balanced";
    const int beforeReturn = calls.size();
    busy = true;
    host.show();
    app.processEvents();
    CHECK(calls.size() == beforeReturn && !test->isEnabled());
    busy = false;
    editor->retryPending();
    app.processEvents();
    CHECK(calls.size() == beforeReturn + 1 && feature() == "limits");
    CHECK(answerPage(limits, "balanced", shaper));
    CHECK(ppt->isEnabled() && ppt->value() == 88 && editor->targets() == saved);
    CHECK(calls.size() == beforeReturn + 3);
    const int beforeScene = calls.size();
    editor->contextChanged();
    editor->contextChanged();
    app.processEvents();
    CHECK(calls.size() == beforeScene + 1 && feature() == "limits");
    CHECK(answerPage(limits, "balanced", shaper));
    host.hide();
    QWidget dragon;
    auto *outer = new QVBoxLayout(&dragon);
    auto *pages = new QTabWidget;
    outer->addWidget(pages);
    pages->addTab(new QWidget, "CO");
    auto *mobile = new RyzenAdvanced(
        pages, outer, "20",
        [&](QJsonObject req, RyzenAdvanced::Reply reply) {
            if (req["op"] == "curve_capabilities") return reply({{"ok", true}}, {});
            calls << req;
            pending = reply;
        },
        [] { return false; }, [] { return quint64(42); });
    mobile->setMode("balanced");
    dragon.show();
    pages->setCurrentIndex(1);
    app.processEvents();
    CHECK(feature() == "limits" && !dragon.findChild<QSpinBox *>("shaper0"));
    auto powerRows = limits["rows"].toObject();
    powerRows["stapm"] = row("stapm", 60);
    powerRows["slow"] = row("slow", 70);
    limits["rows"] = powerRows;
    answer(limits);
    CHECK(feature() == "igpu");
    answer(row("igpu", 0));
    CHECK(!pending);
    CHECK(dragon.findChild<QSpinBox *>("stapm0")->value() == 60);
    CHECK(dragon.findChild<QSpinBox *>("slow0")->value() == 70);
    CHECK(!dragon.findChild<QSpinBox *>("fast0"));
    CHECK(dragon.findChild<QSpinBox *>("ppt0")->value() == 90);
    // Reset is allowed during a trial and closes its journal: the page must not stay locked afterwards.
    mobile->load({{"ppt", 88}}, false);
    confirm();
    dragon.findChild<QPushButton *>("btnAccent")->click();
    CHECK(calls.last()["op"] == "advanced_trial");
    answer({{"ok", true},
            {"verification", "verified"},
            {"trial", "three"},
            {"can_keep", true},
            {"deadline_ms", qint64(9000000000000LL)},
            {"live", QJsonObject{{"ppt", 88}}}});
    CHECK(mobile->active());
    for (auto *b : dragon.findChildren<QPushButton *>())
        if (b->text() == "Revert now") b->click();
    CHECK(calls.last()["op"] == "trial_revert");
    std::exchange(pending, {})({{"ok", false}, {"trial_missing", true}, {"error", "No matching Ryzen CO trial"}},
                               "No matching Ryzen CO trial");
    app.processEvents();
    CHECK(!mobile->active() && feature() == "limits");
    answer(limits);
    answer(row("igpu", 0));
    CHECK(dragon.findChild<QSpinBox *>("ppt0")->isEnabled());
    // The report, the layout and a processor that refuses Curve Shaper.
    dragon.hide();
    QWidget one;
    auto *oneLayout = new QVBoxLayout(&one);
    auto *onePages = new QTabWidget;
    oneLayout->addWidget(onePages);
    onePages->addTab(new QWidget, "CO");
    bool other = false;
    int reports = 0;
    auto *merged = new RyzenAdvanced(
        onePages, oneLayout, "23",
        [&](QJsonObject req, RyzenAdvanced::Reply reply) {
            if (req["op"] == "curve_capabilities") {
                ++reports;
                reply({{"ok", true}, {"bios", "FIXTURE"}}, {});
                return;
            }
            calls << req;
            pending = reply;
        },
        [&] { return other; }, [] { return quint64(42); });
    CHECK(onePages->count() == 2);
    merged->setMode("balanced");
    one.show();
    onePages->setCurrentIndex(1);
    app.processEvents();
    CHECK(feature() == "limits");
    auto *all15 = one.findChild<QSpinBox *>("shaper14"), *gpuOne = one.findChild<QSpinBox *>("igpu0"),
         *pptOne = one.findChild<QSpinBox *>("ppt0");
    CHECK(all15 && gpuOne && pptOne);
    answer(limits);
    CHECK(feature() == "igpu" && pptOne->value() == 90 && !pptOne->isEnabled());  // still reading
    answer(row("igpu", -2));
    CHECK(feature() == "shaper");
    answer(shaper);
    CHECK(pptOne->isEnabled() && gpuOne->isEnabled() && all15->isEnabled() && all15->isVisible());
    // The capabilities report is open with the page and read once; the ACPI ranges open above it.
    auto *report = one.findChild<QTreeWidget *>("cpuCapabilitiesTree"), *ranges = one.findChild<QTreeWidget *>("acpiAodTree");
    CHECK(report && report->isVisible() && report->topLevelItemCount() > 0 && reports == 1);
    CHECK(ranges && !ranges->isVisible());
    auto *aod = one.findChild<QPushButton *>("readAcpiAodRanges");
    aod->click();
    CHECK(calls.last()["op"] == "aod_inventory");
    answer({{"ok", true}});
    CHECK(ranges->isVisible() && report->isVisible());
    CHECK(ranges->mapTo(&one, QPoint()).y() < report->mapTo(&one, QPoint()).y());
    aod->click();
    CHECK(!ranges->isVisible() && report->isVisible());
    // The tables keep their height when the window grows; the report takes the rest.
    one.resize(1400, 900);
    app.processEvents();
    const int tables = all15->mapTo(&one, QPoint()).y(), tall = report->height();
    one.resize(one.width(), one.height() + 300);
    app.processEvents();
    CHECK(all15->mapTo(&one, QPoint()).y() == tables && report->height() >= tall + 250);
    // One trial over limits and iGPU.
    merged->load({{"ppt", 88}, {"igpu", -3}}, false);
    confirm();
    one.findChild<QPushButton *>("btnAccent")->click();
    CHECK(calls.last()["op"] == "advanced_trial" && calls.last()["params"].toObject()["target"].toObject().size() == 2);
    answer({{"ok", true}, {"verification", "verified"}, {"state", "original"}});
    // Curve Shaper refused by the SMU: its grid stays, greyed out, over the reason; the limits stay usable.
    one.findChild<QPushButton *>("readAdvancedLive")->click();
    answer(limits);
    answer(row("igpu", -2));
    std::exchange(pending, {})({{"ok", false}}, "SMU rejected operation (0xfd)");
    app.processEvents();
    CHECK(all15->isVisible() && !all15->isEnabled() && pptOne->isEnabled());
    CHECK(reports == 2);  // "Read live" reads the report again
    bool reason = false;
    for (auto *l : one.findChildren<QLabel *>()) reason |= l->isVisible() && l->text().contains("0xfd");
    CHECK(reason);
    // A selected target the SMU does not offer can still be taken out, and the others can then be tested.
    auto *shaperUse = one.findChild<QCheckBox *>("include_shaper");
    auto *testOne = one.findChild<QPushButton *>("btnAccent");
    CHECK(!shaperUse->isEnabled());
    merged->load({{"ppt", 88}, {"shaper", matrix}}, false);
    CHECK(shaperUse->isEnabled() && !all15->isEnabled() && !testOne->isEnabled());
    shaperUse->click();
    CHECK(merged->targets() == (QJsonObject{{"ppt", 88}}) && testOne->isEnabled() && !shaperUse->isEnabled());
    // Another CPU operation between two reads: nothing more is sent until it ends.
    one.findChild<QPushButton *>("readAdvancedLive")->click();
    other = true;
    const int before = calls.size();
    answer(limits);
    CHECK(calls.size() == before && !pptOne->isEnabled());
    other = false;
    merged->retryPending();
    app.processEvents();
    CHECK(calls.size() == before + 1 && feature() == "limits");
    answer(limits);
    answer(row("igpu", -2));
    answer(shaper);
    CHECK(all15->isVisible() && all15->isEnabled());
    return 0;
}
