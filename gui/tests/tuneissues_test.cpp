#include "../src/tuneissues.h"
#include <QApplication>
#include <cstdlib>

static void check(bool ok) { if (!ok) std::abort(); }

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    using namespace tuneissues;
    check(restoreBlocked({{"ok", false}, {"applied", false}, {"rolled_back", true}, {"restored", QJsonObject{{"errors", QJsonArray{"x"}}}}, {"error", "any words"}}));
    check(restoreBlocked({{"failure_stage", "restore_previous"}, {"rolled_back", false}}));
    check(!restoreBlocked({{"ok", false}, {"rolled_back", true}, {"results", QJsonArray{}}, {"restored", QJsonObject{}}}));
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
