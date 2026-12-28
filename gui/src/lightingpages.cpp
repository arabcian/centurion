#include "lightingpages.h"
#include "pageparts.h"
#include "theme.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QFocusEvent>
#include <QHBoxLayout>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>
#include <QStackedWidget>
#include <QVBoxLayout>

namespace {
constexpr auto PageKey = "lighting/page";

QSettings guiSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}

QColor themed(const char *hex) { return QColor(QString::fromLatin1(hex)); }

// One segment: a title over a muted line, an accent bar along the bottom while it is open.
class Segment : public QAbstractButton {
public:
    Segment(const QString &title, const QString &subtitle, QWidget *parent) : QAbstractButton(parent), subtitle_(subtitle) {
        setText(title);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::TabFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAccessibleName(title);
        setAccessibleDescription(subtitle);
        setToolTip(subtitle);
        setAttribute(Qt::WA_Hover);
    }
    QSize sizeHint() const override {
        if (theme::experimentalEnabled()) {  // a segment of the rail: the title alone, its line as the tooltip
            QFont bold = font();
            bold.setWeight(QFont::Bold);
            return {QFontMetrics(bold).horizontalAdvance(text()) + 36, 30};
        }
        const QFontMetrics fm(font());
        QFont title = font();
        title.setBold(true);
        title.setPointSizeF(font().pointSizeF() * 1.12);
        const QFontMetrics tm(title);
        return {fm.horizontalAdvance(text()) + 48, tm.height() + fm.height() + 16};
    }
    QSize minimumSizeHint() const override { return theme::experimentalEnabled() ? sizeHint() : QSize(120, sizeHint().height()); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        const bool on = isChecked(), hover = underMouse();
        if (theme::experimentalEnabled()) {
            const bool light = dials::light();
            const double round = r.height() / 2;
            if (on || hover) {
                QLinearGradient face(r.topLeft(), r.bottomLeft());
                const QColor ink = light ? QColor(Qt::white) : themed(theme::FG);
                face.setColorAt(0, dials::alpha(ink, on ? (light ? 0.95 : 0.24) : (light ? 0.45 : 0.08)));
                face.setColorAt(1, dials::alpha(ink, on ? (light ? 0.80 : 0.10) : (light ? 0.45 : 0.08)));
                p.setPen(on ? QPen(dials::alpha(themed(light ? theme::ACCENT : theme::FG), light ? 0.35 : 0.30), 1) : QPen(Qt::NoPen));
                p.setBrush(theme::shade(face));
                p.drawRoundedRect(r, round, round);
            }
            if (hasFocus() && keyboardFocus_) {
                p.setPen(QPen(themed(theme::ACCENT), 1.5));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(r.adjusted(1, 1, -1, -1), round, round);
            }
            QFont f = font();
            f.setWeight(on ? QFont::DemiBold : QFont::Medium);
            p.setFont(f);
            p.setPen(themed(on || hover ? theme::FG : theme::FG_DIM));
            p.drawText(rect(), Qt::AlignCenter, text());
            return;
        }
        QColor fill = themed(on ? theme::BG3 : hover ? theme::BG2 : theme::BG1);
        p.setPen(QPen(themed(on ? theme::ACCENT_SOFT : theme::BORDER_SOFT), 1));
        p.setBrush(fill);
        p.drawRoundedRect(r, theme::RADIUS, theme::RADIUS);
        if (on) {
            // The open section's accent: a bar along the bottom edge.
            QPainterPath clip;
            clip.addRoundedRect(r, theme::RADIUS, theme::RADIUS);
            p.setClipPath(clip);
            p.fillRect(QRectF(r.left(), r.bottom() - 3, r.width(), 3), themed(theme::ACCENT));
            p.setClipping(false);
        }
        if (hasFocus() && keyboardFocus_) {
            p.setPen(QPen(themed(theme::ACCENT), 1, Qt::DotLine));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(3, 3, -3, -3), theme::RADIUS - 3, theme::RADIUS - 3);
        }
        QFont title = font();
        title.setBold(true);
        title.setPointSizeF(font().pointSizeF() * 1.12);
        const QFontMetrics tm(title), sm(font());
        const int block = tm.height() + 2 + sm.height();
        const int top = (height() - block) / 2 - (on ? 1 : 0);
        p.setFont(title);
        p.setPen(themed(on ? theme::FG : theme::FG_DIM));
        p.drawText(QRect(12, top, width() - 24, tm.height()), Qt::AlignHCenter | Qt::AlignVCenter,
                   tm.elidedText(text(), Qt::ElideRight, width() - 24));
        p.setFont(font());
        p.setPen(themed(theme::MUTED));
        p.drawText(QRect(12, top + tm.height() + 2, width() - 24, sm.height()), Qt::AlignHCenter | Qt::AlignVCenter,
                   sm.elidedText(subtitle_, Qt::ElideRight, width() - 24));
    }

    void focusInEvent(QFocusEvent *e) override {
        // The outline is for keyboard use; the focus a window hands its first button on opening shows none.
        keyboardFocus_ = e->reason() == Qt::TabFocusReason || e->reason() == Qt::BacktabFocusReason;
        QAbstractButton::focusInEvent(e);
    }

private:
    QString subtitle_;
    bool keyboardFocus_ = false;
};
}

LightingPages::LightingPages(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("lightingPages"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(theme::GAP_S);
    if (theme::experimentalEnabled()) {
        auto *rail = new QFrame;
        rail->setObjectName(QStringLiteral("segmentRail"));
        bar_ = new QHBoxLayout(rail);
        bar_->setContentsMargins(3, 3, 3, 3);
        bar_->setSpacing(2);
        QWidget *wing[2];
        for (int i : {0, 1}) {
            wing[i] = new QWidget;
            wings_[i] = new QHBoxLayout(wing[i]);
            wings_[i]->setContentsMargins(0, 0, 0, 0);
            wings_[i]->setSpacing(theme::GAP_S);
        }
        root->addWidget((new pageparts::ActionBar(wing[0], rail, wing[1]))->bare());
    } else {
        bar_ = new QHBoxLayout;
        bar_->setSpacing(theme::GAP_S);
        root->addLayout(bar_);
    }
    stack_ = new QStackedWidget(this);
    root->addWidget(stack_, 1);
    buttons_ = new QButtonGroup(this);
    buttons_->setExclusive(true);
    connect(buttons_, &QButtonGroup::idClicked, this, [this](int index) {
        setCurrent(index);
        if (index >= 0 && index < keys_.size()) guiSettings().setValue(QLatin1String(PageKey), keys_[index]);
    });
}

void LightingPages::addPage(QWidget *page, const QString &key, const QString &title, const QString &subtitle) {
    auto *segment = new Segment(title, subtitle, this);
    segment->setObjectName(QStringLiteral("lightingPage:") + key);
    buttons_->addButton(segment, int(keys_.size()));
    bar_->addWidget(segment, 1);  // equal widths, whatever the titles
    keys_.append(key);
    stack_->addWidget(page);
    if (keys_.size() == 1) setCurrent(0);
}

void LightingPages::setWings(QWidget *left, QWidget *right) {
    if (left && wings_[0]) wings_[0]->addWidget(left);
    if (right && wings_[1]) wings_[1]->addWidget(right);
}

int LightingPages::count() const { return int(keys_.size()); }

int LightingPages::current() const { return stack_->currentIndex(); }

void LightingPages::setCurrent(int index) {
    if (index < 0 || index >= keys_.size()) return;
    stack_->setCurrentIndex(index);
    if (auto *button = buttons_->button(index)) button->setChecked(true);
}

void LightingPages::restore() {
    const int saved = int(keys_.indexOf(guiSettings().value(QLatin1String(PageKey)).toString()));
    setCurrent(saved >= 0 ? saved : 0);
}

QPixmap LightingPages::colorDisc(const QColor &c) {
    QPixmap pm(22, 22);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawEllipse(QRectF(1, 1, 20, 20));
    return pm;
}

QWidget *LightingPages::side(QWidget *top, QWidget *foot) {
    auto *host = new QWidget;
    auto *v = new QVBoxLayout(host);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(theme::GAP_M);
    v->addWidget(top, 1);
    v->addWidget(foot);
    return host;
}

QListWidget *LightingPages::effectList() {
    auto *list = new QListWidget;
    list->setObjectName(QStringLiteral("effectList"));
    list->setMinimumHeight(90);
    list->setIconSize({30, 30});
    return list;
}
