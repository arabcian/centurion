#include "lightingaccess.h"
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
    auto *box = new QGroupBox(tr("Keyboard lighting access"), parent);
    glyphs::title(box, "keyboard");
    auto *row = new QHBoxLayout(box);
    auto *status = new QLabel(box);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    auto *toggle = new QPushButton(box);
    row->addWidget(status, 1);
    row->addWidget(toggle);
    connect(toggle, &QPushButton::clicked, this, [this] {
        if (granted_) release();
        else grant();
    });
    const auto refresh = [this, status, toggle] {
        if (pending_) status->setText(tr("Waiting for administrator authorization…"));
        else if (granted_) status->setText(tr("Keyboard lighting unlocked"));
        else if (!error_.isEmpty()) status->setText(error_);
        else status->setText(tr("Unlock to change keyboard lighting."));
        toggle->setText(granted_ ? tr("Release administrator rights") : tr("Enable administrator rights"));
        toggle->setEnabled(!pending_);
    };
    connect(this, &LightingAccess::changed, box, refresh);
    refresh();
    return box;
}
