#include "shell.h"

#include "tray.h"
#include "theme.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <array>

namespace shell {

namespace {
struct Hues { const char *left, *right, *centre; };
Hues hues(const QString &page) {
    if (page == QLatin1String("Home")) return {theme::INFO, theme::OK, theme::ACCENT};
    if (page == QLatin1String("Ryzen Curve") || page == QLatin1String("AMD GPU")) return {theme::INFO, theme::PURPLE, theme::DANGER};
    if (page == QLatin1String("Intel Undervolt")) return {theme::INFO, theme::PURPLE, theme::INFO};
    if (page == QLatin1String("NVIDIA Curve") || page == QLatin1String("Health")) return {theme::OK, theme::OK, theme::OK};
    if (page == QLatin1String("Firmware")) return {theme::ACCENT, theme::PURPLE, "#2fb8ac"};
    if (page == QLatin1String("Optimizations")) return {theme::INFO, theme::INFO, theme::ACCENT};
    if (page == QLatin1String("Scenes")) return {theme::WARN, theme::PURPLE, theme::OK};
    if (page == QLatin1String("Lighting")) return {theme::INFO, theme::DANGER, theme::PURPLE};
    return {theme::ACCENT, theme::ACCENT, theme::ACCENT};
}
}  // namespace

void Backdrop::setPage(const QString &page) {
    if (page == page_) return;
    page_ = page;
    scene_ = {};
    update();
}

void Backdrop::paintEvent(QPaintEvent *event) {
    const QSize pixels = size() * devicePixelRatioF();
    if (scene_.size() != pixels || revision_ != theme::revision()) {
        revision_ = theme::revision();
        // Soft light holds no detail: a quarter of the size, then scaled up.
        const QSize small(std::max(1, pixels.width() / 4), std::max(1, pixels.height() / 4));
        QImage image(small, QImage::Format_RGB32);
        QPainter p(&image);
        const double w = small.width(), h = small.height();
        QLinearGradient ground(0, 0, 0, h * 0.62);
        ground.setColorAt(0, theme::backdropTop());
        ground.setColorAt(1, theme::backdropBottom());
        p.fillRect(image.rect(), ground);
        const Hues hue = hues(page_);
        // Pools never overlap at full strength, so each keeps the opacity the palette's text allows.
        const auto pool = [&](const char *hex, QPointF at, double rx, double ry, double wanted) {
            const QColor colour = theme::pigment(QColor(QString::fromLatin1(hex)));
            const double alpha = theme::readableTint(colour, wanted);
            QRadialGradient light(QPointF(0, 0), 1);
            QColor c = colour;
            for (const auto &[stop, part] : {std::pair(0.0, 1.0), std::pair(0.35, 0.72), std::pair(0.70, 0.22), std::pair(1.0, 0.0)}) {
                c.setAlphaF(float(alpha * part));
                light.setColorAt(stop, c);
            }
            p.save();
            p.translate(at);
            p.scale(rx, ry);
            p.fillRect(QRectF(-1, -1, 2, 2), light);
            p.restore();
        };
        pool(hue.left, {w * 0.08, h * 0.38}, w * 0.42, h * 0.66, 0.50);
        pool(hue.right, {w * 0.92, h * 0.38}, w * 0.42, h * 0.66, 0.50);
        pool(hue.centre, {w * 0.50, h * 0.04}, w * 0.42, h * 0.52, 0.52);
        pool(theme::ACCENT, {w * 0.50, h * 1.10}, w * 0.62, h * 0.46, 0.40);
        p.end();
        QImage full(pixels, QImage::Format_RGB32);
        QPainter scale(&full);
        scale.setRenderHint(QPainter::SmoothPixmapTransform);
        scale.setCompositionMode(QPainter::CompositionMode_Source);
        scale.drawImage(full.rect(), image);
        scale.end();
        // A trace of fixed grain keeps the long gradients from showing steps on an 8-bit panel.
        static const std::array<signed char, 4096> grain = [] {
            std::array<signed char, 4096> g{};
            QRandomGenerator random(7);
            for (auto &v : g) v = static_cast<signed char>(random.bounded(3) - 1);
            return g;
        }();
        // No channel can leave its byte where none is at an end of the range: one addition per pixel then.
        const bool roomy = [&image] {
            for (int y = 0; y < image.height(); ++y) {
                const auto *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
                for (int x = 0; x < image.width(); ++x)
                    for (const int v : {qRed(line[x]), qGreen(line[x]), qBlue(line[x])})
                        if (v < 2 || v > 253) return false;
            }
            return true;
        }();
        for (int y = 0; y < full.height(); ++y) {
            auto *line = reinterpret_cast<QRgb *>(full.scanLine(y));
            const int row = y * 61, shift = y >> 3;
            const auto at = [row, shift](int x) { return grain[size_t((row ^ (x * 7 + shift)) & 4095)]; };
            if (roomy) for (int x = 0; x < full.width(); ++x) line[x] += QRgb(int(at(x)) * 0x010101);
            else for (int x = 0; x < full.width(); ++x) {
                const int d = at(x);
                line[x] = qRgb(std::clamp(qRed(line[x]) + d, 0, 255), std::clamp(qGreen(line[x]) + d, 0, 255), std::clamp(qBlue(line[x]) + d, 0, 255));
            }
        }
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

TopBar::TopBar(QWidget *parent)
    : QFrame(parent), left_(new QWidget(this)), right_(new QWidget(this)), nav_(new QFrame(this)),
      navRow_(new QHBoxLayout(nav_)), rightRow_(new QHBoxLayout(right_)), model_(new QLabel), words_(new QWidget),
      health_(new QPushButton) {
    setObjectName(QStringLiteral("expTopbar"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(HEIGHT);
    nav_->setObjectName(QStringLiteral("expNav"));
    navRow_->setContentsMargins(4, 4, 4, 4);
    navRow_->setSpacing(3);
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
    for (QPushButton *key : keys_) navRow_->addWidget(key);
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
    int all = 8 + navRow_->spacing() * int(keys_.size() - 1);
    for (const QPushButton *key : keys_) all += key->minimumWidth();
    return all;
}

void TopBar::refit() {
    if (fitting_ || keys_.isEmpty() || width() < 100) return;
    fitting_ = true;
    const int margin = theme::GAP_L, gap = theme::GAP_M;
    int left = 0, right = 0, middle = 0;
    // From the roomiest arrangement down; a chip may have changed its words since the last pass.
    for (int level = 0; level <= 6; ++level) {
        apply(level);
        for (QWidget *w : {left_, right_}) w->layout()->invalidate();
        left = left_->sizeHint().width();
        right = right_->sizeHint().width();
        middle = navWidth();
        if (2 * (std::max(left, right) + gap + margin) + middle <= width()) break;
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
}

}  // namespace shell
