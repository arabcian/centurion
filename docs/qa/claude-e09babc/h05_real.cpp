#include "../../../gui/src/evidencereports.h"
#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
namespace er = evidencereports;
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QFile f(argv[1]); f.open(QIODevice::ReadOnly);
    QJsonObject scan = QJsonDocument::fromJson(f.readAll()).object();
    auto show = [](const char *label, const diag::Report &r) {
        qInfo().noquote() << "==" << label << "verdict" << int(r.verdict());
        for (const auto &x : r.findings) qInfo().noquote() << "  finding" << int(x.level) << x.title;
        for (const auto &t : r.tables) for (int i = 0; i < t.rows.size(); ++i)
            qInfo().noquote() << "  row" << int(t.levels.value(i)) << t.rows[i].join(" | ");
    };
    auto vols = er::fsVolumes(scan);
    show("real", er::fsGuard(scan, vols, {}));
    auto eperm = QJsonObject{{"ok", false}, {"needs_root", true}, {"error", "the kernel log is restricted"}};
    show("eperm", er::fsGuard(eperm, er::fsVolumes(eperm), {}));
    auto noLog = scan; noLog["fs_log_complete"] = false;
    show("log-incomplete", er::fsGuard(noLog, vols, {}));
}
