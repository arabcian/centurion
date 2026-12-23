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
    CopyStatus status;
    QString reason;
    QByteArray sha256;  // hex, of the copy that was checked
};
struct Scan {
    QHash<QString, Entry> copies;
    bool available = false;
};
Scan &lastScan() {
    static Scan scan;
    return scan;
}

CheckResult cacheReply(const QByteArray &out) {
    auto &scan = lastScan();
    scan.available = false;
    const QJsonObject reply = QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1)).object();
    const auto records = reply.value(QStringLiteral("presets"));
    if (!reply.value(QStringLiteral("ok")).toBool() || !records.isObject()) return CheckResult::Failed;

    QHash<QString, Entry> found;
    auto result = CheckResult::Complete;
    const auto presets = records.toObject();
    for (auto it = presets.constBegin(); it != presets.constEnd(); ++it) {
        const auto record = it.value().toObject();
        const auto current = record.value(QStringLiteral("current"));
        const auto digest = record.value(QStringLiteral("sha256")).toString().toLatin1();
        if ((!current.isBool() && !current.isNull())
            || (!digest.isEmpty() && (digest.size() != 64 || QByteArray::fromHex(digest).toHex() != digest))
            || (current.toBool() && digest.isEmpty())) return CheckResult::Failed;

        auto status = CopyStatus::Unknown;
        if (current.isBool() && !digest.isEmpty())
            status = current.toBool() ? CopyStatus::Current : CopyStatus::Stale;
        if (status == CopyStatus::Unknown) result = CheckResult::Partial;
        found.insert(it.key(), {status, record.value(QStringLiteral("reason")).toString(), digest});
    }
    scan.copies = std::move(found);
    scan.available = true;
    return result;
}

bool matches(const Entry &entry, const QByteArray &bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() == entry.sha256;
}
}  // namespace

void check(QObject *context, std::function<void(CheckResult)> done) {
    // Not a child of `context`: a window deletes its children after its pages, and ~QProcess waits for the program, so
    // its finished() reached `done` with those pages gone. The connections below end with `context`.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    QObject::connect(p, &QProcess::finished, p, &QObject::deleteLater);  // also when `context` is gone
    auto finish = std::make_shared<bool>(false);
    auto timedOut = std::make_shared<bool>(false);
    auto complete = [p, done, finish](const QByteArray &out) {
        if (std::exchange(*finish, true)) return;
        p->deleteLater();
        const auto result = cacheReply(out);
        if (done) done(result);
    };
    QObject::connect(p, &QProcess::finished, context, [p, complete, timedOut](int code, QProcess::ExitStatus status) {
        const bool success = !*timedOut && code == 0 && status == QProcess::NormalExit;
        complete(success ? p->readAllStandardOutput().trimmed() : QByteArray{});
    });
    QObject::connect(p, &QProcess::errorOccurred, context, [complete](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) complete({});
    });
    QTimer::singleShot(20000, p, [p, timedOut] {
        if (p->state() == QProcess::NotRunning) return;
        *timedOut = true;
        p->kill();
    });
    p->start(privileged::helperPath(QStringLiteral("tune-helper")), {});
    p->write(R"({"op":"preset_check"})");
    p->closeWriteChannel();
}

CopyStatus status(const QString &name, const QByteArray &storeBytes) {
    const auto &scan = lastScan();
    if (!scan.available) return CopyStatus::Unknown;
    const auto it = scan.copies.constFind(name);
    return it != scan.copies.constEnd() && matches(*it, storeBytes) ? it->status : CopyStatus::Unknown;
}

bool stale(const QString &name, const QByteArray &storeBytes) {
    const auto &copies = lastScan().copies;
    const auto it = copies.constFind(name);
    return it != copies.constEnd() && it->status != CopyStatus::Current
        && (it->sha256.isEmpty() || matches(*it, storeBytes));
}

QList<Stale> list() {
    QList<Stale> out;
    const auto &scan = lastScan();
    if (!scan.available) return out;
    for (auto it = scan.copies.constBegin(); it != scan.copies.constEnd(); ++it) {
        if (it->status == CopyStatus::Stale) out.append({it.key(), it->reason});
    }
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
