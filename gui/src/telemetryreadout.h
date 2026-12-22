#pragma once

#include "theme.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QVBoxLayout>

namespace telemetryui {
inline QLabel *addReading(QHBoxLayout *row, const QString &caption, const QString &tooltip = {}, QLabel *reading = nullptr) {
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("telemetryReading"));
    card->setToolTip(tooltip);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
    layout->setSpacing(1);

    auto *label = new QLabel(caption);
    label->setProperty("role", "muted");
    layout->addWidget(label);

    if (!reading) reading = new QLabel(QStringLiteral("—"));
    reading->setTextFormat(Qt::PlainText);
    reading->setProperty("role", "telemetryValue");
    reading->setAccessibleDescription(caption);
    layout->addWidget(reading);
    layout->addStretch(1);
    row->addWidget(card, 1);
    return reading;
}

// Under a reading: how much of its limit is in use, 0–100.
inline QProgressBar *addBar(QLabel *reading) {
    auto *bar = new QProgressBar;
    bar->setObjectName(QStringLiteral("meterBar"));
    bar->setRange(0, 100);
    bar->setValue(0);
    bar->setTextVisible(false);
    auto *column = static_cast<QBoxLayout *>(reading->parentWidget()->layout());
    column->insertWidget(column->count() - 1, bar);
    return bar;
}
}
