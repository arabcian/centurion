#include "presetapprovals.h"
#include "consolelog.h"
#include "privileged.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHash>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <utility>

namespace presetapprovals {
namespace {
struct Entry {
    QString reason;
    QByteArray sha256;  // hex, of the copy that was checked
};
QHash<QString, Entry> &staleCopies() {
    static QHash<QString, Entry> copies;
    return copies;
}
}  // namespace

void check(QObject *context, std::function<void()> done) {
    auto *p = new QProcess(context);
    consolelog::watch(p);
    auto finish = std::make_shared<bool>(false);
    auto complete = [p, done, finish](const QByteArray &out) {
        if (std::exchange(*finish, true)) return;
        p->deleteLater();
        const QJsonObject reply = QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1)).object();
        // A failed check keeps the previous result: no reply is no evidence either way.
        if (reply.value(QStringLiteral("ok")).toBool()) {
            QHash<QString, Entry> found;
            const QJsonObject presets = reply.value(QStringLiteral("presets")).toObject();
            for (auto it = presets.constBegin(); it != presets.constEnd(); ++it) {
                const QJsonObject r = it.value().toObject();
                if (r.value(QStringLiteral("current")).toBool()) continue;
                found.insert(it.key(), {r.value(QStringLiteral("reason")).toString(),
                                        r.value(QStringLiteral("sha256")).toString().toLatin1()});
            }
            staleCopies() = found;
        }
        if (done) done();
    };
    QObject::connect(p, &QProcess::finished, p, [p, complete](int, QProcess::ExitStatus) { complete(p->readAllStandardOutput().trimmed()); });
    QObject::connect(p, &QProcess::errorOccurred, p, [complete](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) complete({});
    });
    QPointer<QProcess> guard(p);
    QTimer::singleShot(20000, p, [guard] { if (guard && guard->state() != QProcess::NotRunning) guard->kill(); });
    p->start(privileged::helperPath(QStringLiteral("tune-helper")), {});
    p->write(R"({"op":"preset_check"})");
    p->closeWriteChannel();
}

bool stale(const QString &name, const QByteArray &storeBytes) {
    const auto it = staleCopies().constFind(name);
    if (it == staleCopies().constEnd()) return false;
    // No digest (an unreadable copy): stale until the next check says otherwise.
    return it->sha256.isEmpty() || QCryptographicHash::hash(storeBytes, QCryptographicHash::Sha256).toHex() == it->sha256;
}

QList<Stale> list() {
    QList<Stale> out;
    for (auto it = staleCopies().constBegin(); it != staleCopies().constEnd(); ++it) out.append({it.key(), it->reason});
    std::sort(out.begin(), out.end(), [](const Stale &a, const Stale &b) { return a.name.localeAwareCompare(b.name) < 0; });
    return out;
}

void showList(QWidget *parent, std::function<void()> openOptimizations) {
    const auto stale = list();
    if (stale.isEmpty()) return;
    auto *dialog = new QDialog(parent);
    dialog->setObjectName(QStringLiteral("presetApprovalsAfterUpdate"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("PresetApprovals", "Presets to approve again"));
    dialog->resize(760, 420);
    auto *layout = new QVBoxLayout(dialog);
    auto *intro = new QLabel(QCoreApplication::translate("PresetApprovals",
        "This version of Centurion checks some settings differently, so the earlier approval of these presets no "
        "longer covers them. They are no longer marked as approved. Until you approve them again, applying them "
        "(also from a scene or a game launch) can be refused or leave settings out."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto *table = new QTreeWidget;
    table->setRootIsDecorated(false);
    table->setHeaderLabels({QCoreApplication::translate("PresetApprovals", "Preset"),
                            QCoreApplication::translate("PresetApprovals", "What changed")});
    for (const auto &s : stale) {
        auto *item = new QTreeWidgetItem(table, {s.name, s.reason});
        item->setToolTip(1, s.reason);
    }
    table->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->header()->setStretchLastSection(true);
    layout->addWidget(table, 1);
    auto *steps = new QLabel(QCoreApplication::translate("PresetApprovals",
        "To approve a preset again:\n"
        "1. Unlock Centurion with your PIN (the lock button at the top).\n"
        "2. Open Optimizations and pick the preset marked \"Approval needs review\".\n"
        "3. Press Apply preset and answer Yes. Centurion approves the values this version accepts and applies them.\n"
        "A scene that uses the preset can be approved the same way: apply it once from the Scenes tab while unlocked."));
    steps->setWordWrap(true);
    layout->addWidget(steps);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *open = buttons->addButton(QCoreApplication::translate("PresetApprovals", "Open Optimizations"), QDialogButtonBox::AcceptRole);
    QObject::connect(open, &QPushButton::clicked, dialog, [dialog, openOptimizations] {
        if (openOptimizations) openOptimizations();
        dialog->close();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    layout->addWidget(buttons);
    dialog->show();
    dialog->raise();
}
}  // namespace presetapprovals
