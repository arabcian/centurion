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
}
