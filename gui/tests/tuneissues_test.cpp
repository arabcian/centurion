#include "../src/tuneissues.h"
#include <QApplication>
#include <cstdlib>

static void check(bool ok) { if (!ok) std::abort(); }

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    using namespace tuneissues;
    check(value(123456789012LL) == "123456789012");
    check(value("001") == "\"001\"");
    check(reason({{"ok", true}}).isEmpty());
    check(reason({{"error", "unknown key"}}) == "unknown key");
    check(reason({{"ok", true}, {"skipped", "not available"}}) == "not available");
    check(!reason({{"ok", true}, {"refused", 3}}).isEmpty());
    check(!reason({{"ok", true}, {"readback_missing", 1}}).isEmpty());
    check(reason({{"ok", false}, {"mismatch", QJsonArray{"expected 42"}}}).contains("expected 42"));
    check(restoreBlocked({{"error", "could not restore obsolete settings before replacement"}}));
    check(restoreBlocked({{"failure_stage", "restore_previous"}, {"rolled_back", false}}));
    check(!restoreBlocked({{"ok", false}, {"rolled_back", true}, {"results", QJsonArray{}}, {"restored", QJsonObject{}}}));
    const auto pci = restoreReason({{"key", "pci.latency_timer"}, {"deferred", 1}, {"readback_missing", 1},
        {"deferred_devices", QJsonArray{QJsonObject{{"pci", "0000:08:00.6"}, {"runtime", "suspended"}, {"audio", true}}}}});
    check(pci.contains("0000:08:00.6") && pci.contains("Play sound") && !pci.contains("could not be verified"));
    check(restoreReason({{"deferred", 1}, {"policy_skipped", 1}}).contains("Bluetooth"));
    check(restoreReason({{"ok", true}, {"deferred", 0}}).isEmpty());
    const auto lines = conflicts({QJsonObject{{"kind", "power"}, {"message", "EPP <performance>"}},
                                  QJsonObject{{"kind", "swap"}, {"message", "disk priority"}}});
    check(lines == QStringList{"[power] EPP <performance>", "[swap] disk priority"});
    QWidget owner;
    show(&owner, "Conflicts", lines.join("\n\n"));
    auto *dialog = owner.findChild<QDialog *>("optimizationIssues");
    check(dialog && dialog->isVisible() && !dialog->isModal());
    const auto *report = dialog->findChild<QPlainTextEdit *>();
    check(report && report->isReadOnly() && report->toPlainText() == lines.join("\n\n"));
    dialog->close();
    check(!dialog->isVisible());
    // A way on in spite of the report stands beside Close, and only where there is one.
    check(!dialog->findChild<QPushButton *>("wayOn"));
    QWidget other;
    int went = 0;
    show(&other, "Refused", "cpu.boost", "Apply anyway", [&] { ++went; });
    auto *second = other.findChild<QDialog *>("optimizationIssues");
    auto *on = second->findChild<QPushButton *>("wayOn");
    check(on && on->text() == "Apply anyway" && !on->isDefault() && !on->autoDefault());
    on->click();
    check(went == 1 && !second->isVisible());
}
