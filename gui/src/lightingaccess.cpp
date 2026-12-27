#include "lightingaccess.h"
#include "pageparts.h"
#include <QStyle>
#include "glyphs.h"
#include "privileged.h"

#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

void LightingAccess::grant() {
    if (granted_ || pending_) return;
    pending_ = true;
    discardReply_ = false;
    error_.clear();
    Q_EMIT changed();
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("lighting-helper")),
        QJsonObject{{QStringLiteral("op"), QStringLiteral("authorize")}}, this, [this](const privileged::Result &result) {
        pending_ = false;
        if (!discardReply_) {
            granted_ = result.ok();
            if (granted_) {
                ++session_;
            } else {
                const auto reason = result.message();
                error_ = reason.isEmpty() ? tr("Keyboard lighting authorization was cancelled or denied.")
                                          : tr("Could not unlock keyboard lighting. %1").arg(reason);
                Q_EMIT failed(error_);
            }
        }
        Q_EMIT changed();
    });
}

void LightingAccess::release() {
    discardReply_ = pending_;
    if (!granted_ && error_.isEmpty()) return;
    granted_ = false;
    error_.clear();
    Q_EMIT changed();
}

QWidget *LightingAccess::controls(QWidget *parent) {
    const bool studio = theme::experimentalEnabled();
    // Experimental: one line beside the section names instead of a panel of its own.
    QWidget *box = studio ? new QWidget(parent) : new QGroupBox(tr("Keyboard lighting access"), parent);
    if (studio) box->setAccessibleName(tr("Keyboard lighting access"));
    else glyphs::title(static_cast<QGroupBox *>(box), "keyboard");
    auto *row = new QHBoxLayout(box);
    if (studio) { row->setContentsMargins(0, 0, 0, 0); row->setSpacing(theme::GAP_M); }
    QLabel *status = studio ? new pageparts::Note(300) : new QLabel(box);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    auto *mark = studio ? new QLabel(box) : nullptr;
    if (mark) row->addWidget(mark);
    auto *toggle = new QPushButton(box);
    row->addWidget(status, studio ? 0 : 1);
    row->addWidget(toggle);
    if (studio) row->addStretch(1);
    connect(toggle, &QPushButton::clicked, this, [this] {
        if (granted_) release();
        else grant();
    });
    const auto refresh = [this, status, toggle, mark] {
        if (pending_) status->setText(tr("Waiting for administrator authorization…"));
        else if (granted_) status->setText(tr("Keyboard lighting unlocked"));
        else if (!error_.isEmpty()) status->setText(error_);
        else status->setText(tr("Unlock to change keyboard lighting."));
        toggle->setText(granted_ ? tr("Release administrator rights") : tr("Enable administrator rights"));
        if (mark) {
            mark->setPixmap(glyphs::icon(granted_ ? QStringLiteral("check") : QStringLiteral("lock")).pixmap(16, 16));
            status->setProperty("tone", granted_ ? "ok" : !error_.isEmpty() ? "warn" : "");
            status->style()->unpolish(status);
            status->style()->polish(status);
            toggle->setText(granted_ ? tr("Release rights") : tr("Enable administrator rights"));
            toggle->setToolTip(granted_ ? tr("Release administrator rights") : QString());
        }
        toggle->setEnabled(!pending_);
    };
    connect(this, &LightingAccess::changed, box, refresh);
    refresh();
    return box;
}
