#pragma once
// Experimental: the CPU, GPU and memory tests stand side by side as three equal cards. These helpers turn the
// one-line layout of a test box (Classic) into such a card; the widgets and their behaviour stay the same.
#include "areaicon.h"

#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace testcard {
/// The program of a test: in PATH, else in `first`, /usr/local/bin and /usr/bin.
inline QString findTool(const QString &name, const QStringList &first = {}) {
    const QString p = QStandardPaths::findExecutable(name);
    return p.isEmpty() ? QStandardPaths::findExecutable(name, first + QStringList{QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/bin")}) : p;
}

/// A picture and one short sentence; the full text of `intro` moves to its tooltip.
inline void head(QVBoxLayout *root, const QString &area, QLabel *intro, const QString &brief) {
    intro->setToolTip(intro->text());
    intro->setText(brief);
    intro->setProperty("tone", "dim");
    auto *line = new QHBoxLayout;
    line->setSpacing(theme::GAP_M);
    line->addWidget(new AreaIcon(area));
    line->addWidget(intro, 1);
    root->insertLayout(0, line);
}

/// `row` as caption | control lines. A label starts a new line; the button goes to the lower right corner,
/// beside what `status` reports.
inline void form(QVBoxLayout *root, QHBoxLayout *row, QLabel *status) {
    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(theme::GAP_M);
    grid->setColumnStretch(1, 1);
    QHBoxLayout *fields = nullptr;
    QPushButton *run = nullptr;
    while (QLayoutItem *item = row->takeAt(0)) {
        QWidget *w = item->widget();
        delete item;
        if (!w) continue;
        if (auto *button = qobject_cast<QPushButton *>(w)) {
            run = button;
        } else if (qobject_cast<QLabel *>(w) && (!fields || fields->count())) {
            const int line = grid->rowCount();
            grid->addWidget(w, line, 0);
            grid->addLayout(fields = new QHBoxLayout, line, 1);
        } else {
            fields->addWidget(w, 1);
        }
    }
    root->insertLayout(root->indexOf(row), grid);
    root->removeWidget(status);
    root->addStretch(1);
    auto *foot = new QHBoxLayout;
    foot->addWidget(status, 1);
    foot->addStretch();
    foot->addWidget(run, 0, Qt::AlignBottom);
    root->addLayout(foot);
}
}
