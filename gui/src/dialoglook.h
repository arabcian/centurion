#pragma once
// Experimental interface: every dialog stands on the same lit backdrop as the main window, and its bottom row reads
// like the bar under a page (keys of one width, the confirming one in the accent). One application filter, so a
// dialog needs no code of its own for it. The classic interface installs nothing.
#include "shell.h"
#include "theme.h"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStyle>

#include <algorithm>
#include <initializer_list>

namespace dialoglook {

class Filter final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        const auto type = event->type();
        if (type != QEvent::Polish && type != QEvent::Show && type != QEvent::Resize) return false;
        auto *dialog = qobject_cast<QDialog *>(object);
        // A frameless one (the command palette) paints its own panel.
        if (!dialog || !dialog->isWindow() || dialog->windowFlags().testFlag(Qt::FramelessWindowHint)) return false;
        auto *ground = dialog->findChild<shell::Backdrop *>(QString(), Qt::FindDirectChildrenOnly);
        if (type == QEvent::Resize) {
            if (ground) ground->setGeometry(dialog->rect());
            return false;
        }
        if (!ground) {
            ground = new shell::Backdrop(dialog);
            ground->setAttribute(Qt::WA_TransparentForMouseEvents);
            ground->setGeometry(dialog->rect());
            ground->lower();
            ground->show();
        }
        if (type == QEvent::Polish) { keys(dialog); forms(dialog); }
        return false;
    }

private:
    /// A form's names on the middle line of their fields: without this they stick to the top of a tall field.
    static void forms(QDialog *dialog) {
        for (auto *form : dialog->findChildren<QFormLayout *>())
            for (int row = 0; row < form->rowCount(); ++row) {
                auto *item = form->itemAt(row, QFormLayout::LabelRole);
                auto *name = item ? qobject_cast<QLabel *>(item->widget()) : nullptr;
                auto *field = form->itemAt(row, QFormLayout::FieldRole);
                if (name && field && field->widget() && !name->wordWrap()) name->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
            }
    }
    static void keys(QDialog *dialog) {
        for (auto *box : dialog->findChildren<QDialogButtonBox *>()) {
            if (box->orientation() != Qt::Horizontal) continue;
            QPushButton *confirm = nullptr;
            bool chosen = false;
            int widest = 0;
            const auto buttons = box->buttons();
            for (auto *b : buttons) {
                b->ensurePolished();
                widest = std::max(widest, b->sizeHint().width());
                auto *key = qobject_cast<QPushButton *>(b);
                if (!key) continue;
                const auto role = box->buttonRole(b);
                const bool accepts = role == QDialogButtonBox::AcceptRole || role == QDialogButtonBox::YesRole;
                if (key->isDefault()) { chosen = true; confirm = accepts ? key : nullptr; }
                else if (!chosen && !confirm && accepts) confirm = key;
            }
            // Two or three keys of one width stay symmetric about the middle; long sentences keep their own.
            if (buttons.size() > 1 && widest <= 200) for (auto *b : buttons) b->setMinimumWidth(std::max({b->minimumWidth(), widest, 96}));
            // A box whose safe answer is the default gets no accent: the eye must not be led to the other one.
            if (!confirm || buttons.size() < 2 || !confirm->objectName().isEmpty()) continue;
            confirm->setObjectName(QStringLiteral("btnAccent"));
            confirm->style()->unpolish(confirm);
            confirm->style()->polish(confirm);
        }
    }
};

/// The row of keys under a dialog that has no QDialogButtonBox: in the middle too in the experimental interface. In the
/// classic one the closing key stays at the right end, the others too unless they stand `apart` from it.
inline QHBoxLayout *foot(std::initializer_list<QWidget *> keys, QWidget *close, bool apart = true) {
    auto *row = new QHBoxLayout;
    row->setSpacing(theme::GAP_S);
    const bool middle = theme::experimentalEnabled();
    if (middle || !apart) row->addStretch(1);
    for (QWidget *key : keys) row->addWidget(key);
    if (!middle && apart) row->addStretch(1);
    row->addWidget(close);
    if (middle) row->addStretch(1);
    return row;
}

inline void install(QApplication &app) {
    if (theme::experimentalEnabled()) app.installEventFilter(new Filter(&app));
}

}  // namespace dialoglook
