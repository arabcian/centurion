#include "presetapprovals.h"
#include "tuneissues.h"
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
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <memory>
#include <optional>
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
    BootCopy boot;
    bool available = false;
};
Scan &lastScan() {
    static Scan scan;
    return scan;
}

/// tune-helper's reason in the user's language, as far as it is one of the known ones.
QString explain(CopyStatus status, const QString &helper) {
    if (status == CopyStatus::Current) return {};
    if (status == CopyStatus::Unknown) return QCoreApplication::translate("PresetApprovals", "The approved copy cannot be read");
    const auto prefix = QStringLiteral("this version approves different values for: ");
    if (helper.startsWith(prefix)) return QCoreApplication::translate("PresetApprovals", "This version approves different values for: %1").arg(helper.mid(prefix.size()));
    return QCoreApplication::translate("PresetApprovals", "This version no longer accepts the approved copy: %1").arg(helper);
}

/// One record of the reply; nullopt = malformed.
std::optional<Entry> readEntry(const QJsonObject &record) {
    const auto current = record.value(QStringLiteral("current"));
    const auto digest = record.value(QStringLiteral("sha256")).toString().toLatin1();
    if ((!current.isBool() && !current.isNull())
        || (!digest.isEmpty() && (digest.size() != 64 || QByteArray::fromHex(digest).toHex() != digest))
        || (current.toBool() && digest.isEmpty())) return std::nullopt;
    auto status = CopyStatus::Unknown;
    if (current.isBool() && !digest.isEmpty())
        status = current.toBool() ? CopyStatus::Current : CopyStatus::Stale;
    return Entry{status, record.value(QStringLiteral("reason")).toString(), digest};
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
        const auto entry = readEntry(it.value().toObject());
        if (!entry) return CheckResult::Failed;
        if (entry->status == CopyStatus::Unknown) result = CheckResult::Partial;
        found.insert(it.key(), *entry);
    }
    BootCopy bootCopy;
    if (const auto record = reply.value(QStringLiteral("boot")); record.isObject()) {
        const auto entry = readEntry(record.toObject());
        if (!entry) return CheckResult::Failed;
        bootCopy = {true, record.toObject().value(QStringLiteral("preset")).toString(), explain(entry->status, entry->reason)};
    }
    scan.boot = bootCopy;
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

QString reason(const QString &name) {
    const auto &scan = lastScan();
    const auto it = scan.copies.constFind(name);
    return scan.available && it != scan.copies.constEnd() ? explain(it->status, it->reason) : QString();
}

QStringList notCurrent() {
    QStringList out;
    const auto &scan = lastScan();
    if (!scan.available) return out;
    for (auto it = scan.copies.constBegin(); it != scan.copies.constEnd(); ++it)
        if (it->status != CopyStatus::Current) out << it.key();
    out.sort();
    return out;
}

BootCopy boot() { return lastScan().available ? lastScan().boot : BootCopy(); }

static QString kindLabel(Waiting::Kind kind) {
    switch (kind) {
    case Waiting::Preset: return QCoreApplication::translate("PresetApprovals", "Optimizations preset");
    case Waiting::Startup: return QCoreApplication::translate("PresetApprovals", "Startup preset");
    case Waiting::Scene: return QCoreApplication::translate("PresetApprovals", "Scene");
    case Waiting::CpuTrial: return QCoreApplication::translate("PresetApprovals", "Advanced CPU settings");
    case Waiting::GameGpu: return QCoreApplication::translate("PresetApprovals", "GPU profile");
    }
    return {};
}
static QString pageFor(int kind) {
    return kind == Waiting::Scene ? QStringLiteral("Scenes") : kind == Waiting::CpuTrial ? QStringLiteral("Ryzen Curve")
        : kind == Waiting::GameGpu ? QStringLiteral("NVIDIA Curve") : QStringLiteral("Optimizations");
}

void showList(QWidget *parent, const Actions &actions) {
    if (auto *open = parent->findChild<QDialog *>(QStringLiteral("presetApprovalList"))) {
        open->raise();
        open->activateWindow();
        return;
    }
    auto *dialog = new QDialog(parent);
    dialog->setObjectName(QStringLiteral("presetApprovalList"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("PresetApprovals", "Waiting for approval"));
    dialog->resize(900, 600);
    auto *layout = new QVBoxLayout(dialog);
    auto *intro = new QLabel(QCoreApplication::translate("PresetApprovals",
        "Centurion applies only values you have approved with your PIN. Until you approve the entries below, scenes, game "
        "launches and startup skip them, refuse them or keep using the older approved values."));
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto *state = new QLabel;
    state->setObjectName(QStringLiteral("presetApprovalState"));
    state->setWordWrap(true);
    layout->addWidget(state);
    auto *table = new QTreeWidget;
    table->setRootIsDecorated(false);
    table->setWordWrap(true);
    table->setHeaderLabels({QCoreApplication::translate("PresetApprovals", "Name"),
                            QCoreApplication::translate("PresetApprovals", "Kind"),
                            QCoreApplication::translate("PresetApprovals", "Why it waits"),
                            QCoreApplication::translate("PresetApprovals", "Used by")});
    table->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->header()->setStretchLastSection(false);
    table->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    layout->addWidget(table, 1);
    auto *steps = new QLabel(QCoreApplication::translate("PresetApprovals",
        "How to approve: unlock Centurion with your PIN (the lock button at the top), then:\n"
        "• Optimizations preset: press Approve presets…, look at the values and confirm. Nothing is applied by this.\n"
        "• Startup preset: in Optimizations → Presets, turn “Written at every boot” off and on again (Classic: Apply at boot). It asks for the administrator password.\n"
        "• Scene: apply it once from the Scenes tab. This approves every step it names, its preset included. With a GPU curve, stay unlocked until the curve is written (about 20 s).\n"
        "• Advanced CPU settings: test them on the CPU Curve page in that power mode and keep them with the approval box checked.\n"
        "• GPU profile: apply it once on the GPU Curve page, and again after its values change.\n"
        "Built-in presets that you have not used are not listed."));
    steps->setWordWrap(true);
    layout->addWidget(steps);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *open = buttons->addButton(QString(), QDialogButtonBox::ActionRole);
    open->setObjectName(QStringLiteral("presetApprovalOpen"));
    auto *again = buttons->addButton(QCoreApplication::translate("PresetApprovals", "Check again"), QDialogButtonBox::ActionRole);
    auto *approve = buttons->addButton(QCoreApplication::translate("PresetApprovals", "Approve presets…"), QDialogButtonBox::AcceptRole);
    approve->setObjectName(QStringLiteral("btnAccent"));
    approve->setEnabled(false);
    layout->addWidget(buttons);

    const auto selected = [table] { const auto *item = table->currentItem(); return item ? item->data(0, Qt::UserRole).toInt() : int(Waiting::Preset); };
    const auto retitle = [open, selected] {
        const auto kind = selected();
        open->setText(kind == Waiting::Scene ? QCoreApplication::translate("PresetApprovals", "Open Scenes")
                      : kind == Waiting::CpuTrial ? QCoreApplication::translate("PresetApprovals", "Open CPU Curve")
                      : kind == Waiting::GameGpu ? QCoreApplication::translate("PresetApprovals", "Open GPU Curve")
                      : QCoreApplication::translate("PresetApprovals", "Open Optimizations"));
    };
    const auto fill = [table, state, again, approve, retitle](const Report &report) {
        table->clear();
        QStringList presets;
        for (const auto &w : report.waiting) {
            auto *item = new QTreeWidgetItem(table, {w.name, kindLabel(w.kind), w.reason, w.usedBy});
            item->setData(0, Qt::UserRole, int(w.kind));
            item->setToolTip(2, w.reason);
            item->setToolTip(3, w.usedBy);
            if (w.approvable) presets << w.name;
        }
        if (table->topLevelItemCount()) table->setCurrentItem(table->topLevelItem(0));
        QStringList lines{!report.waiting.isEmpty() ? QCoreApplication::translate("PresetApprovals", "%1 waiting for approval.").arg(report.waiting.size())
                          : report.notes.isEmpty() ? QCoreApplication::translate("PresetApprovals", "Nothing is waiting for approval.")
                          : QCoreApplication::translate("PresetApprovals", "Nothing found, but not everything could be checked.")};
        state->setText((lines + report.notes).join(QLatin1Char('\n')));
        again->setEnabled(true);
        approve->setProperty("presets", presets);
        approve->setEnabled(!presets.isEmpty());
        retitle();
    };
    const auto refresh = [dialog = QPointer<QDialog>(dialog), collect = actions.collect, fill, state, again, approve] {
        again->setEnabled(false);
        approve->setEnabled(false);
        state->setText(QCoreApplication::translate("PresetApprovals", "Checking…"));
        collect([dialog, fill](const Report &report) { if (dialog) fill(report); });
    };
    QObject::connect(table, &QTreeWidget::currentItemChanged, dialog, retitle);
    QObject::connect(again, &QPushButton::clicked, dialog, refresh);
    QObject::connect(open, &QPushButton::clicked, dialog, [openPage = actions.openPage, review = actions.reviewPreset, selected, table, dialog] {
        const auto kind = selected();
        const QString name = table->currentItem() ? table->currentItem()->text(0) : QString();
        dialog->close();
        openPage(pageFor(kind));
        if (review && kind == Waiting::Preset && !name.isEmpty()) review(name);
    });
    QObject::connect(approve, &QPushButton::clicked, dialog, [ask = actions.approve, dialog, approve, refresh] {
        ask(dialog, approve->property("presets").toStringList(), [guard = QPointer<QDialog>(dialog), refresh](const QString &error) {
            if (!guard) return;
            refresh();
            if (!error.isEmpty()) tuneissues::show(guard, QCoreApplication::translate("PresetApprovals", "Approve presets"), error);
        });
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    retitle();
    refresh();
    dialog->show();
    dialog->raise();
}
}  // namespace presetapprovals
