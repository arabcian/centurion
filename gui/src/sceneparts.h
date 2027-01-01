#pragma once
// The small controls that the option window and the rule window of the Scenes page share.
#include "pageparts.h"
#include "theme.h"

#include <QToolButton>
#include <QWheelEvent>

namespace sceneparts {

/// A choice the wheel does not change: the page scrolls instead.
class QuietBox final : public pageparts::Choice {
protected:
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }
};

/// The small key of a list row: "↑", "↓" or "✕", with its name for the tooltip and screen readers.
inline QToolButton *signKey(const char *sign, const QString &name) {
    auto *b = new QToolButton;
    b->setText(QString::fromUtf8(sign));
    b->setToolTip(name);
    b->setAccessibleName(name);
    b->setAutoRaise(true);
    b->setFixedSize(24, theme::CONTROL_H);
    return b;
}

} // namespace sceneparts
