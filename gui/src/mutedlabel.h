#pragma once
// A line of explanation in the muted text colour that wraps.
#include <QLabel>
#include <QVariant>

inline QLabel *muted(const QString &text, QWidget *parent = nullptr) {
    auto *label = new QLabel(text, parent);
    label->setProperty("role", "muted");
    label->setWordWrap(true);
    return label;
}
