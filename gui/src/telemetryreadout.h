#pragma once

#include "theme.h"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>

namespace telemetryui {
inline QLabel *addReading(QHBoxLayout *row, const QString &caption, const QString &tooltip = {}) {
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("telemetryReading"));
    card->setToolTip(tooltip);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
    layout->setSpacing(1);

    auto *label = new QLabel(caption);
    label->setProperty("role", "muted");
    layout->addWidget(label);

    auto *reading = new QLabel(QStringLiteral("—"));
    reading->setTextFormat(Qt::PlainText);
    reading->setProperty("role", "telemetryValue");
    reading->setAccessibleDescription(caption);
    layout->addWidget(reading);
    row->addWidget(card, 1);
    return reading;
}
}
