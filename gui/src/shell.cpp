#include "shell.h"

#include "dither.h"
#include "tray.h"
#include "theme.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QStyle>
#include <QToolButton>
#include <QMenu>
#include <QStylePainter>
#include <QStyleOptionButton>
#include <QAction>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace shell {

void Backdrop::paintEvent(QPaintEvent *event) {
    if (!theme::richGraphics()) {
        QPainter p(this);
        p.fillRect(event->rect(), QColor(QLatin1String(theme::BG0)));
        return;
    }
    const QSize pixels = size() * devicePixelRatioF();
    if (scene_.size() != pixels || revision_ != theme::revision()) {
        revision_ = theme::revision();
        // Soft light holds no detail: a quarter of the size, in 16 bits, then enlarged without steps.
        const QSize small(std::max(1, pixels.width() / 4), std::max(1, pixels.height() / 4));
        QImage image(small, QImage::Format_RGBX64);
        QPainter p(&image);
        const double w = small.width(), h = small.height();
        QLinearGradient ground(0, 0, 0, h * 0.62);
        ground.setColorAt(0, theme::backdropTop());
        ground.setColorAt(1, theme::backdropBottom());
        p.fillRect(image.rect(), ground);
        // The light is the same on every page. Colours that mean something (green for fine, amber for
        // watch) laid a greenish or yellowish cast over every palette when they lit whole pages.
        const QColor colour = theme::pigment(theme::pageLight());
        // Pools never overlap at full strength, so each keeps the opacity the palette's text allows.
        const auto pool = [&](QPointF at, double rx, double ry, double wanted) {
            const double alpha = theme::readableTint(colour, wanted);
            QRadialGradient light(QPointF(0, 0), 1);
            QColor c = colour;
            // Half a cosine wave: a gradient with a kink in it shows a ring there.
            for (int i = 0; i <= 24; ++i) {
                c.setAlphaF(float(alpha * (1 + std::cos(i / 24.0 * M_PI)) / 2));
                light.setColorAt(i / 24.0, c);
            }
            p.save();
            p.translate(at);
            p.scale(rx, ry);
            p.fillRect(QRectF(-1, -1, 2, 2), light);
            p.restore();
        };
        pool({w * 0.08, h * 0.38}, w * 0.42, h * 0.66, 0.50);
        pool({w * 0.92, h * 0.38}, w * 0.42, h * 0.66, 0.50);
        pool({w * 0.50, h * 0.04}, w * 0.42, h * 0.52, 0.52);
        pool({w * 0.50, h * 1.10}, w * 0.62, h * 0.46, 0.40);
        p.end();
        QImage full = dither::enlarge(image, pixels);
        scene_ = QPixmap::fromImage(std::move(full));
        scene_.setDevicePixelRatio(devicePixelRatioF());
    }
    QPainter p(this);
    p.setClipRegion(event->region());
    p.drawPixmap(0, 0, scene_);
}

// A window in the tray does not need a picture of its full size.
void Backdrop::hideEvent(QHideEvent *event) {
    QWidget::hideEvent(event);
    scene_ = {};
}

void NavigationButton::paintEvent(QPaintEvent *event) {
    if (!property("solo").toBool() || icon().isNull()) {
        QPushButton::paintEvent(event);
        return;
    }
    QStylePainter painter(this);
    QStyleOptionButton option;
    initStyleOption(&option);
    option.icon = {};
    option.text.clear();
    painter.drawControl(QStyle::CE_PushButton, option);
    const auto visual = [this](QRect r) { return QStyle::visualRect(layoutDirection(), rect(), r); };
    icon().paint(&painter, visual(QRect(11, (height() - 20) / 2, 20, 20)), Qt::AlignCenter,
                 isEnabled() ? QIcon::Normal : QIcon::Disabled, isChecked() ? QIcon::On : QIcon::Off);
    if (text().isEmpty() || width() <= 42) return;
    // Reveal the name through a growing window. Never centre or elide a partial label.
    const QRect label = visual(rect().adjusted(37, 0, -5, 0));
    painter.setClipRect(label);
    painter.setPen(isEnabled() ? QColor(QLatin1String(theme::FG)) : option.palette.buttonText().color());
    QFont labelFont = font();
    labelFont.setWeight(QFont::DemiBold);
    painter.setFont(labelFont);
    painter.drawText(label, Qt::AlignLeading | Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextHideMnemonic, text());
}

TopBar::TopBar(QWidget *parent)
    : QFrame(parent), left_(new QWidget(this)), right_(new QWidget(this)), nav_(new QFrame(this)), pill_(new QFrame(nav_)),
      navRow_(new QHBoxLayout(nav_)), rightRow_(new QHBoxLayout(right_)), model_(new QLabel), words_(new QWidget),
      health_(new QPushButton), overflow_(new QToolButton(nav_)) {
    setObjectName(QStringLiteral("expTopbar"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(HEIGHT);
    nav_->setObjectName(QStringLiteral("expNav"));
    navRow_->setContentsMargins(4, 4, 4, 4);
    navRow_->setSpacing(3);
    pill_->setObjectName(QStringLiteral("expNavPill"));
    pill_->setAttribute(Qt::WA_TransparentForMouseEvents);
    pill_->hide();
    startMotion_.setSingleShot(true);
    connect(&startMotion_, &QTimer::timeout, this, [this] { motion_.start(); });
    motion_.setStartValue(0.0);
    motion_.setEndValue(1.0);
    connect(&motion_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        animateSelection(value.toDouble());
    });
    overflow_->setText(QObject::tr("More"));
    overflow_->setAccessibleName(QObject::tr("More pages"));
    overflow_->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(overflow_);
    overflow_->setMenu(menu);
    connect(menu, &QMenu::aboutToShow, this, [this, menu] {
        menu->clear();
        for (auto *key : keys_) {
            if (!key->isHidden()) continue;
            auto *action = menu->addAction(key->icon(), key->accessibleName());
            action->setEnabled(key->isEnabled());
            action->setCheckable(true);
            action->setChecked(key->isChecked());
            connect(action, &QAction::triggered, key, &QPushButton::click);
        }
    });
    overflow_->hide();
    rightRow_->setContentsMargins(0, 0, 0, 0);
    rightRow_->setSpacing(theme::GAP_S);
    auto *row = new QHBoxLayout(left_);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(theme::GAP_M);
    auto *icon = new QLabel;
    theme::bindPresentation(icon, [icon] { icon->setPixmap(appIcon().pixmap(38, 38)); });
    icon->setFixedSize(38, 38);
    icon->setToolTip(QStringLiteral("Centurion Experimental " CENTURION_VERSION));
    row->addWidget(icon);
    auto *column = new QVBoxLayout(words_);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    auto *name = new QLabel(QStringLiteral("CENTURION"));
    name->setObjectName(QStringLiteral("expBrandLabel"));
    name->setToolTip(icon->toolTip());
    model_->setObjectName(QStringLiteral("expBrandVersion"));
    column->addStretch(1);
    column->addWidget(name);
    column->addWidget(model_);
    column->addStretch(1);
    row->addWidget(words_);
    row->addWidget(health_);
    health_->setObjectName(QStringLiteral("expChip"));
    health_->setCursor(Qt::PointingHandCursor);
    health_->setIconSize(QSize(14, 14));
    health_->hide();
}

void TopBar::setModel(const QString &model) {
    model_->setText(model);
    level_ = -1;
    refit();
}
void TopBar::addState(QPushButton *chip) {
    states_.append(chip);
    rightRow_->addWidget(chip);
}
void TopBar::addTool(QWidget *key) { rightRow_->addWidget(key); }

void TopBar::setNavigation(const QList<QPushButton *> &keys) {
    keys_ = keys;
    lit_ = nullptr;
    for (QPushButton *key : keys_) navRow_->addWidget(key);
    navRow_->addWidget(overflow_);
    level_ = -1;
    refit();
}
void TopBar::setNamesWanted(bool on) {
    names_ = on;
    level_ = -1;
    refit();
}

bool TopBar::event(QEvent *e) {
    const bool done = QFrame::event(e);
    // Fitting asks the parts for new widths, which answers with another request: only a part that did change is fitted again.
    if (e->type() == QEvent::LayoutRequest ? parts() != fitted_ : e->type() == QEvent::Resize || e->type() == QEvent::Show || e->type() == QEvent::FontChange) refit();
    return done;
}

/// What the arrangement depends on, as the parts stand now.
QStringList TopBar::parts() const {
    QStringList all;
    const auto note = [&all](const QWidget *w, const char *text) {
        all << (w->isHidden() ? QString() : QStringLiteral("%1 %2").arg(w->sizeHint().width()).arg(text ? w->property(text).toString() : QString()));
    };
    note(model_, nullptr);
    note(health_, "fullText");
    for (int i = 0; i < rightRow_->count(); ++i)
        if (const QWidget *w = rightRow_->itemAt(i)->widget()) note(w, "fullText");
    for (const QPushButton *key : keys_) {
        note(key, "navLabel");
        all << QString::number(key->isChecked());
    }
    return all;
}

// Words leave in this order: equal key widths, health, state chips, brand, the other pages' names, all names.
void TopBar::apply(int level) {
    level_ = level;
    const auto bare = [](QPushButton *b, bool on, const char *text) {
        const QString full = b->property(text).toString();
        const QString want = on ? QString() : full;
        if (b->text() != want) b->setText(want);
        if (b->property("bare").toBool() != on) {
            b->setProperty("bare", on);
            b->style()->unpolish(b);
            b->style()->polish(b);
            b->updateGeometry();  // the width it asks for now, not the one before
        }
    };
    bare(health_, level >= 2, "fullText");
    for (QPushButton *chip : std::as_const(states_)) bare(chip, level >= 3, "fullText");
    words_->setVisible(level < 4);
    int widest = 0;
    for (QPushButton *key : std::as_const(keys_)) {
        // The only key with a name opens from its picture to the right, so the picture has to stay at the left.
        const bool solo = !names_ || level >= 5;
        if (key->property("solo").toBool() != solo) {
            key->setProperty("solo", solo);
            key->style()->unpolish(key);
            key->style()->polish(key);
        }
        bare(key, !names_ ? !key->isChecked() || level >= 6 : level >= 6 || (level == 5 && !key->isChecked()), "navLabel");
        // The current page's name is heavier and the style's size does not count that: every key has the room for it.
        key->ensurePolished();
        QFont heavy = key->font();
        heavy.setWeight(QFont::Bold);
        key->setFixedWidth(key->text().isEmpty() ? 42 : key->iconSize().width() + QFontMetrics(heavy).horizontalAdvance(key->text()) + 32);
        widest = std::max(widest, key->minimumWidth());
    }
    if (level == 0 && names_)
        for (QPushButton *key : std::as_const(keys_)) key->setFixedWidth(std::max(106, widest + 4));
}

int TopBar::navWidth() const {
    int all = 8, count = 0;
    for (const QPushButton *key : keys_) if (!key->isHidden()) { all += key->minimumWidth(); ++count; }
    if (!overflow_->isHidden()) { all += overflow_->sizeHint().width(); ++count; }
    return all + navRow_->spacing() * std::max(0, count - 1);
}

void TopBar::refit() {
    if (fitting_ || keys_.isEmpty() || width() < 100) return;
    // Status refreshes often ask for the same layout during a page switch.
    if ((startMotion_.isActive() || motion_.state() == QAbstractAnimation::Running)
        && level_ >= 0 && size() == fittedSize_ && parts() == fitted_) return;
    fitting_ = true;
    startMotion_.stop();
    motion_.stop();
    fittedSize_ = size();
    navFrom_ = nav_->geometry();
    pillFrom_ = pill_->geometry();
    widthFrom_.clear();
    for (const QPushButton *key : std::as_const(keys_)) widthFrom_ << key->width();
    const bool whole = overflow_->isHidden();
    const int margin = theme::GAP_L, gap = theme::GAP_M;
    int left = 0, right = 0, middle = 0;
    for (auto *key : keys_) key->show();
    overflow_->hide();
    // From the roomiest arrangement down; a chip may have changed its words since the last pass.
    for (int level = 0; level <= 6; ++level) {
        apply(level);
        for (QWidget *w : {left_, right_}) w->layout()->invalidate();
        left = left_->sizeHint().width();
        right = right_->sizeHint().width();
        middle = navWidth();
        if (2 * (std::max(left, right) + gap + margin) + middle <= width()) break;
    }
    const int room = width() - left - right - 2 * (margin + gap);
    if (middle > room) {
        overflow_->show();
        for (auto it = keys_.crbegin(); it != keys_.crend() && navWidth() > room; ++it)
            if (!(*it)->isChecked()) (*it)->hide();
        if (navWidth() > room)
            for (auto *key : keys_) key->hide();
        middle = navWidth();
    }
    const int centred = (width() - middle) / 2;
    const int x = std::max(margin + left + gap, std::min(centred, width() - margin - right - gap - middle));
    left_->setGeometry(margin, 0, left, height() - 1);
    right_->setGeometry(width() - margin - right, 0, right, height() - 1);
    navRow_->invalidate();
    nav_->setGeometry(x, (height() - 1 - 50) / 2, middle, 50);
    navRow_->activate();
    for (QWidget *w : {left_, right_}) w->layout()->activate();  // a group of the same width still moves its parts
    fitted_ = parts();
    fitting_ = false;

    navTo_ = nav_->geometry();
    widthTo_.clear();
    for (const QPushButton *key : std::as_const(keys_)) widthTo_ << key->width();
    const auto on = std::find_if(keys_.cbegin(), keys_.cend(), [](const QPushButton *key) { return key->isChecked() && !key->isHidden(); });
    QPushButton *const before = std::exchange(lit_, on == keys_.cend() ? nullptr : *on);
    pill_->setVisible(lit_);
    // The keyboard's frame does not stay behind on a page that was left with a click or a shortcut.
    if (before && lit_ && before != lit_)
        for (QPushButton *key : std::as_const(keys_)) if (key != lit_ && key->hasFocus()) key->clearFocus();
    if (!lit_) return;
    pillTo_ = lit_->geometry();
    if (!isVisible() || !before || before == lit_ || !whole || !overflow_->isHidden() || !theme::richGraphics()) {
        pill_->setGeometry(pillTo_);
        return;
    }

    // A longer trip gets a little more time. Defer the clock until page construction has returned.
    const int distance = std::abs(pillTo_.center().x() - pillFrom_.center().x());
    motion_.setDuration(190 + std::min(80, distance / 4));
    animateSelection(0);
    startMotion_.start(0);
}

void TopBar::animateSelection(double time) {
    // The label opens slightly ahead of the travelling rim, as in the compact navigation preview.
    const auto ease = [](double t) { return t * t * (3 - 2 * t); };
    const double reveal = 1 - (1 - time) * (1 - time);
    const auto mix = [](int a, int b, double t) { return a + qRound((b - a) * t); };
    for (int i = 0; i < keys_.size(); ++i) {
        const int w = mix(widthFrom_[i], widthTo_[i], reveal);
        if (keys_[i]->width() != w) keys_[i]->setFixedWidth(w);
    }
    const int wide = navWidth();
    const int centre = mix(2 * navFrom_.x() + navFrom_.width(), 2 * navTo_.x() + navTo_.width(), reveal);
    nav_->setGeometry((centre - wide) / 2, navTo_.y(), wide, navTo_.height());
    navRow_->activate();

    // The leading edge pulls ahead by at most eight pixels, then settles without overshoot.
    const double travel = ease(time);
    const int dx = pillTo_.center().x() - pillFrom_.center().x();
    const int stretch = qRound(std::min(8.0, std::abs(dx) * 0.08) * 4 * travel * (1 - travel));
    const int x = mix(pillFrom_.x(), pillTo_.x(), travel) - (dx < 0 ? stretch : 0);
    const int w = mix(pillFrom_.width(), pillTo_.width(), travel) + stretch;
    pill_->setGeometry(std::clamp(x, 0, std::max(0, wide - w)), pillTo_.y(), w, pillTo_.height());
}

}  // namespace shell
