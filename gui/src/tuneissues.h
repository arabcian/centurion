#pragma once
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QVBoxLayout>

namespace tuneissues {
/// The step before the new values failed: what an earlier preset had changed could not all be written back.
inline bool restoreBlocked(const QJsonObject &reply) {
    return reply.value("failure_stage") == "restore_previous"
        || (reply.contains("rolled_back") && reply.value("restored").isObject()
            && !reply.contains("results") && !reply.value("ok").toBool());
}

inline QStringList conflicts(const QJsonArray &items) {
    QStringList lines;
    for (const auto &item : items) {
        const auto c = item.toObject();
        const QString kind = c.value("kind").toString();
        lines << (kind.isEmpty() ? QString() : "[" + kind + "] ") + c.value("message").toString(item.toString());
    }
    return lines;
}

// Non-modal: the trial countdown and the undo button must remain accessible.
inline void show(QWidget *owner, const QString &title, const QString &body) {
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
    layout->addWidget(buttons);
    dialog->resize(720, 440);
    dialog->show();
}
}
