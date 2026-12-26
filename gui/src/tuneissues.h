#pragma once
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QVBoxLayout>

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
