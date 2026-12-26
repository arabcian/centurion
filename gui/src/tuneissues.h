#pragma once
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <functional>

namespace tuneissues {
inline QString tr(const char *s) { return QCoreApplication::translate("OptimizeTab", s); }

inline QString value(const QJsonValue &v) {
    if (v.isUndefined()) return {};
    auto json = QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(json.mid(1, json.size() - 2));
}

inline QString reason(const QJsonObject &row) {
    QStringList why;
    for (const auto field : {"error", "skipped"})
        if (!row.value(field).toString().isEmpty()) why << row.value(field).toString();
    for (const auto &m : row.value("mismatch").toArray()) why << m.toString();
    if (row.value("refused").toInt() > 0)
        why << tr("Targets refused: %1").arg(row.value("refused").toInt());
    if (row.value("readback_missing").toInt() > 0) why << tr("Incomplete readback");
    if (why.isEmpty() && (row.contains("skipped") || !row.value("ok").toBool() || row.value("mismatch_count").toInt() > 0))
        why << tr("No successful result reported");
    return why.join(QLatin1Char('\n'));
}

inline bool restoreBlocked(const QJsonObject &reply) {
    return reply.value("failure_stage") == "restore_previous"
        || reply.value("error") == "could not restore obsolete settings before replacement"
        || (reply.contains("rolled_back") && reply.value("restored").isObject()
            && !reply.contains("results") && !reply.value("ok").toBool());
}

inline QString restoreReason(const QJsonObject &row) {
    QStringList why;
    const int deferred = row.value("deferred").toInt(), locked = row.value("policy_skipped").toInt();
    if (locked > 0)
        why << tr("The Wi-Fi/Bluetooth power management lock prevents this restore. Review the lock before retrying.");
    if (deferred > locked) {
        why << tr("Deferred targets: %1. Their original values are still saved.").arg(deferred - locked);
        bool audio = false;
        for (const auto &v : row.value("deferred_devices").toArray()) {
            const auto dev = v.toObject();
            why << tr("PCI device %1 · runtime status: %2").arg(dev.value("pci").toString(), dev.value("runtime").toString());
            audio |= dev.value("audio").toBool() && dev.value("runtime") == "suspended";
        }
        if (audio) why << tr("Play sound through the affected audio device and retry while playback continues.");
        else if (row.value("key") == "pci.latency_timer")
            why << tr("PCI configuration access was deferred. Retry when the device is active. Protected GPU devices are skipped.");
        else why << tr("Retry when the device is available. The kernel may manage this setting.");
    }
    if (row.value("mismatch_count").toInt() > 0)
        why << tr("The restored value did not stick. Check for competing power profiles or services.");
    if (row.value("readback_missing").toInt() > deferred)
        why << tr("Some original values could not be verified. Refresh the readings before retrying.");
    if (why.isEmpty()) return reason(row);
    return why.join('\n');
}

inline QStringList conflicts(const QJsonArray &items) {
    QStringList lines;
    for (const auto &item : items) {
        const auto c = item.toObject();
        const QString kind = c.value("kind").toString();
        lines << (kind.isEmpty() ? QString() : "[" + kind + "] ") + c.value("message").toString(item.toString(value(item)));
    }
    return lines;
}

// Non-modal: the trial countdown and the undo button must remain accessible.
// `other`: a way on in spite of what is reported, with a key of that name beside Close.
inline void show(QWidget *owner, const QString &title, const QString &body, const QString &other = {}, std::function<void()> go = {}) {
    auto *dialog = new QDialog(owner);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("optimizationIssues");
    dialog->setWindowTitle(title);
    auto *layout = new QVBoxLayout(dialog);
    auto *report = new QPlainTextEdit(dialog);
    report->setReadOnly(true);
    report->setPlainText(body);
    layout->addWidget(report);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    if (go && !other.isEmpty()) {
        auto *on = buttons->addButton(other, QDialogButtonBox::ActionRole);
        on->setObjectName("wayOn");
        on->setAutoDefault(false);
        // The dialog goes first: what follows may ask for the PIN or a confirmation.
        QObject::connect(on, &QPushButton::clicked, owner, [dialog, go = std::move(go)] { dialog->close(); go(); });
    }
    layout->addWidget(buttons);
    dialog->resize(720, 440);
    dialog->show();
}
}
