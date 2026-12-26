#include "traypopup.h"

#include "theme.h"

#include <QEnterEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QScreen>
#include <QWindow>
#ifdef CENTURION_LAYER_SHELL
#include <LayerShellQt/Window>
#endif

#include <algorithm>

static constexpr int TRAY_GAP = 26;  // from the pointer on the icon to the edge of a usual panel
static constexpr int POINTER_MS = 300;

static bool wayland() { return QGuiApplication::platformName().startsWith(QLatin1String("wayland")); }

bool TrayPopup::supported() {
    if (!qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(QLatin1Char(':')).contains(QStringLiteral("KDE"), Qt::CaseInsensitive)) return false;
#ifdef CENTURION_LAYER_SHELL
    return true;
#else
    return !wayland();
#endif
}

TrayPopup::TrayPopup(QFrame *card)
    : QWidget(nullptr, (wayland() ? Qt::Tool : Qt::Popup) | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint), card_(card), overlay_(wayland()) {
    setAttribute(Qt::WA_TranslucentBackground);
    setWindowTitle(QStringLiteral("Centurion"));
    setMouseTracking(true);
    card_->setParent(this);
    card_->setObjectName(QStringLiteral("trayCard"));
    card_->installEventFilter(this);
    lost_.setSingleShot(true);
    lost_.setInterval(POINTER_MS);
    connect(&lost_, &QTimer::timeout, this, [this] { place({}); });
}

void TrayPopup::popup(const QPoint &anchor, const QSize &size) {
    size_ = size;
    placed_ = drawn_ = false;
    if (overlay_) {
        card_->hide();
        resize(QGuiApplication::primaryScreen()->size());
#ifdef CENTURION_LAYER_SHELL
        winId();
        using Layer = LayerShellQt::Window;
        auto *layer = Layer::get(windowHandle());
        layer->setLayer(Layer::LayerOverlay);
        layer->setWantsToBeOnActiveScreen(true);
        layer->setAnchors({Layer::AnchorTop, Layer::AnchorBottom, Layer::AnchorLeft, Layer::AnchorRight});
        layer->setExclusiveZone(-1);  // over the panels too: the pointer is on one
        // Not exclusive: the menu stays open while an entry acts, and a question for the password must get the keys (event()).
        layer->setKeyboardInteractivity(Layer::KeyboardInteractivityOnDemand);
        layer->setScope(QStringLiteral("centurion-tray"));
#endif
        show();
        lost_.start();
    } else {
        place(anchor);
        show();
    }
    raise();
    activateWindow();
    setFocus();
}

void TrayPopup::place(const QPoint &pointer) {
    if (placed_) return;
    placed_ = true;
    lost_.stop();
    QScreen *screen = overlay_ ? nullptr : QGuiApplication::screenAt(pointer);
    if (!overlay_ && !screen) screen = QGuiApplication::primaryScreen();
    const QRect area = overlay_ ? rect() : screen->availableGeometry();
    const int gap = theme::GAP_S;
    const QSize size(size_.width(), std::min(size_.height(), area.height() - 2 * gap));
    QPoint at;
    if (overlay_ && pointer.isNull()) {
        at = area.center() - QPoint(size.width() / 2, size.height() / 2);
    } else {
        const bool above = pointer.y() > area.center().y();
        at = {pointer.x() - ICON_HALF, above ? pointer.y() - TRAY_GAP - size.height() : pointer.y() + TRAY_GAP};
        at.setX(std::clamp(at.x(), area.left() + gap, std::max(area.left() + gap, area.right() - gap - size.width())));
        at.setY(std::clamp(at.y(), area.top() + gap, std::max(area.top() + gap, area.bottom() - gap - size.height())));
    }
    if (overlay_) {
        card_->setGeometry(QRect(at, size));
        card_->show();
    } else {
        setGeometry(QRect(at, size));
        card_->setGeometry(QRect({}, size));
        card_->show();
    }
}

bool TrayPopup::event(QEvent *e) {
    if (overlay_ && isVisible() && !placed_) {
        if (e->type() == QEvent::Enter) place(static_cast<QEnterEvent *>(e)->position().toPoint());
        else if (e->type() == QEvent::MouseMove) place(static_cast<QMouseEvent *>(e)->position().toPoint());
    }
    // A modal window (a question, an error) blocks this one. On Wayland this surface lies over the whole screen and over that
    // window: left open, it would take every click and pass none on.
    if (e->type() == QEvent::WindowDeactivate || e->type() == QEvent::WindowBlocked) {
        drawn_ = true;  // closed for something else, perhaps before the first picture: not a card that never came up
        hide();
    }
    if (e->type() == QEvent::Hide) {
        lost_.stop();
        hiddenAt_.start();
        Q_EMIT closed();
    }
    return QWidget::event(e);
}

bool TrayPopup::eventFilter(QObject *watched, QEvent *e) {
    if (watched == card_ && e->type() == QEvent::MouseButtonPress) return true;  // between two entries: not outside
    return QWidget::eventFilter(watched, e);
}

void TrayPopup::mousePressEvent(QMouseEvent *e) {
    if (!card_->isVisible() || !card_->geometry().contains(e->position().toPoint())) hide();
}

void TrayPopup::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Escape) hide();
    else QWidget::keyPressEvent(e);
}
