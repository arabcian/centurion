#include "quickpanel.h"

#include "hometab.h"
#include "lighting.h"
#include "lightingaccess.h"
#include "lightingtab.h"
#include "mainwindow.h"
#include "presetstorage.h"
#include "privileged.h"
#include "scenes.h"
#include "sysinfo.h"
#include "telemetryservice.h"
#include "theme.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSlider>
#include <QVBoxLayout>

static constexpr int LIVE_MS = 2000;

static QLabel *caption(const QString &text) {
    auto *l = new QLabel(text);
    l->setProperty("role", "muted");
    return l;
}

static QIcon dot(const QString &color) {
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(color));
    p.drawEllipse(QRectF(1, 1, 10, 10));
    return QIcon(pm);
}

QuickPanel::QuickPanel(MainWindow *win, std::function<bool()> claim, std::function<void()> openWindow)
    : QFrame(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
      win_(win), home_(win->home()), claim_(std::move(claim)), profiles_(new QButtonGroup(this)) {
    setObjectName(QStringLiteral("homeDetailCard"));  // the Home card face: same background and border
    setAttribute(Qt::WA_DeleteOnClose, false);
    setWindowTitle(tr("Centurion Quick Settings"));
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(theme::GAP_M, theme::GAP_M, theme::GAP_M, theme::GAP_M);
    v->setSpacing(theme::GAP_S);

    auto *title = new QLabel(QStringLiteral("Centurion"));
    title->setProperty("role", "value");
    v->addWidget(title);
    live_ = new QLabel(QStringLiteral("—"));
    live_->setProperty("role", "telemetryValue");
    live_->setTextFormat(Qt::PlainText);
    v->addWidget(live_);
    limiter_ = caption(QString());
    limiter_->setWordWrap(true);
    v->addWidget(limiter_);

    v->addWidget(caption(tr("Power Profile")));
    profileRow_ = new QWidget;
    auto *pr = new QHBoxLayout(profileRow_);
    pr->setContentsMargins(0, 0, 0, 0);
    pr->setSpacing(theme::GAP_XS);
    v->addWidget(profileRow_);
    profiles_->setExclusive(true);
    connect(profiles_, &QButtonGroup::buttonClicked, this, [this](QAbstractButton *b) {
        if (!claim_()) { refresh(); return; }
        home_->applyProfile(b->property("profile").toString());
    });

    if (!scenes::names().isEmpty()) {
        v->addWidget(caption(tr("Scene")));
        scene_ = new QComboBox;
        v->addWidget(scene_);
        connect(scene_, &QComboBox::activated, this, [this](int i) {
            // "(none)" is a state, not a scene: applying it failed with "scene '' not found".
            const QString name = scene_->itemData(i).toString();
            if (name.isEmpty()) return;
            if (!claim_()) { refresh(); return; }
            win_->scenes()->apply(name, QStringLiteral("tray"));
        });
    }

    if (LightingTab *lt = win_->lighting()) {
        v->addWidget(caption(tr("Keyboard brightness")));
        auto *row = new QHBoxLayout;
        brightness_ = new QSlider(Qt::Horizontal);
        brightness_->setRange(0, lighting::MAX_BRIGHTNESS);
        brightness_->setPageStep(1);
        brightness_->setAccessibleName(tr("Keyboard brightness"));
        brightnessValue_ = new QLabel;
        brightnessValue_->setMinimumWidth(brightnessValue_->fontMetrics().horizontalAdvance(tr("Off")) + 4);
        row->addWidget(brightness_, 1);
        row->addWidget(brightnessValue_);
        v->addLayout(row);
        // Applied when the handle is let go (or a key moves it), not on every step of a drag.
        auto apply = [this, lt] {
            const int b = brightness_->value();
            brightnessValue_->setText(b ? QString::number(b) : tr("Off"));
            if (b == 0) lt->setLightsOn(false); else lt->setBrightness(b);
        };
        connect(brightness_, &QSlider::sliderReleased, this, apply);
        connect(brightness_, &QSlider::valueChanged, this, [this, apply](int b) {
            brightnessValue_->setText(b ? QString::number(b) : tr("Off"));
            if (!brightness_->isSliderDown()) apply();
        });
        if (auto *access = win_->lightingAccess()) {
            unlock_ = new QPushButton(tr("Allow keyboard control…"));
            unlock_->setToolTip(tr("The keyboard takes changes only with administrator rights."));
            connect(unlock_, &QPushButton::clicked, this, &QuickPanel::unlockRequested);
            v->addWidget(unlock_);
            connect(access, &LightingAccess::changed, this, [this] { if (isVisible()) refresh(); });
        }
        connect(lt, &LightingTab::stateChanged, this, [this] { if (isVisible()) refresh(); });
    }

    if (!home_->chargeTypes().isEmpty()) {
        longLife_ = new QCheckBox(tr("Battery conservation (Long Life, about 80 %)"));
        longLife_->setToolTip(tr("Off = Standard (full charge)."));
        v->addWidget(longLife_);
        connect(longLife_, &QCheckBox::clicked, this, [this](bool on) {
            if (!claim_()) { refresh(); return; }
            home_->setChargeType(on ? QStringLiteral("Long_Life") : QStringLiteral("Standard"));
        });
    }

    auto *open = new QPushButton(tr("Open Centurion"));
    connect(open, &QPushButton::clicked, this, [this, openWindow] { hide(); openWindow(); });
    v->addWidget(open);

    connect(home_, &HomeTab::profileChanged, this, [this] { if (isVisible()) refresh(); });
    liveTimer_.setInterval(LIVE_MS);
    connect(&liveTimer_, &QTimer::timeout, this, &QuickPanel::refreshLive);
}

void QuickPanel::popup(const QPoint &anchor) {
    if (win_) refresh();
    live_->setText(QStringLiteral("—"));
    refreshLimiter();
    adjustSize();
    // Beside the click, inside the screen: above it when the panel sits at the bottom, as most panels do.
    // (A Wayland compositor places the window itself and may ignore this.)
    if (QScreen *s = QGuiApplication::screenAt(anchor) ? QGuiApplication::screenAt(anchor) : QGuiApplication::primaryScreen()) {
        const QRect area = s->availableGeometry();
        QPoint p(anchor.x() - width() / 2, anchor.y() - height() - theme::GAP_S);
        if (p.y() < area.top()) p.setY(anchor.y() + theme::GAP_S);
        p.setX(std::clamp(p.x(), area.left() + theme::GAP_S, std::max(area.left(), area.right() - width() - theme::GAP_S)));
        p.setY(std::clamp(p.y(), area.top() + theme::GAP_S, std::max(area.top(), area.bottom() - height() - theme::GAP_S)));
        move(p);
    }
    show();
    if (!isVisible()) return;
    if (!liveSession_) liveSession_ = std::make_unique<QObject>();
    liveTimer_.start();
    refreshLive();
    raise();
    activateWindow();
}

bool QuickPanel::event(QEvent *e) {
    // Closes like a menu: when it loses focus.
    if (e->type() == QEvent::WindowDeactivate) hide();
    if (e->type() == QEvent::Hide) {
        liveTimer_.stop();
        liveSession_.reset();
        liveBusy_ = false;
        hiddenAt_.start();
        Q_EMIT closed();
    }
    return QFrame::event(e);
}

void QuickPanel::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Escape) { hide(); return; }
    QFrame::keyPressEvent(e);
}

void QuickPanel::refresh() {
    HomeTab *home = home_;
    const bool searching = privileged::coSearchActive();

    // Profiles can change behind our back (driver reload): one button each, rebuilt on every open.
    for (QAbstractButton *b : profiles_->buttons()) { profiles_->removeButton(b); b->deleteLater(); }
    const auto current = home->currentProfile();
    for (const QString &name : home->offeredProfiles()) {
        auto *b = new QPushButton(dot(theme::profileAccent(name)), HomeTab::profileLabel(name));
        b->setCheckable(true);
        b->setChecked(current == name);
        b->setEnabled(!searching && !home->operationActive());
        b->setProperty("profile", name);
        b->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);  // equal widths
        profiles_->addButton(b);
        profileRow_->layout()->addWidget(b);
    }
    profileRow_->setVisible(!profiles_->buttons().isEmpty());

    if (scene_) {
        SceneEngine *eng = win_->scenes();
        scene_->clear();
        const QString active = eng->active();
        if (active.isEmpty()) scene_->addItem(tr("(none)"), QString());
        for (const QString &n : scenes::names()) {
            scene_->addItem(presetstorage::label(n), n);
            if (n == active) scene_->setCurrentIndex(scene_->count() - 1);
        }
        scene_->setEnabled(!eng->busy() && !searching);
    }

    if (brightness_) {
        LightingTab *lt = win_->lighting();
        LightingAccess *access = win_->lightingAccess();
        const bool granted = !access || access->granted();
        if (!brightness_->isSliderDown()) {
            const QSignalBlocker block(brightness_);
            brightness_->setValue(lt->ready() ? lt->brightness() : 0);
            brightnessValue_->setText(!lt->ready() ? QStringLiteral("—") : lt->brightness() ? QString::number(lt->brightness()) : tr("Off"));
        }
        brightness_->setEnabled(granted && lt->ready() && !lt->busy());
        if (unlock_) {
            unlock_->setVisible(!granted);
            unlock_->setEnabled(access && !access->pending());
        }
    }

    if (longLife_) {
        const QSignalBlocker block(longLife_);
        longLife_->setChecked(home->chargeType() == QLatin1String("Long_Life"));
        longLife_->setEnabled(!searching && home->chargeTypes().contains(QStringLiteral("Long_Life")));
    }
}

void QuickPanel::refreshLimiter() {
    const QString limiter = home_->limiterText();
    limiter_->setText(limiter);
    limiter_->setVisible(!limiter.isEmpty());
}

void QuickPanel::refreshLive() {
    if (!isVisible() || !liveSession_) return;
    refreshLimiter();
    if (liveBusy_) return;
    liveBusy_ = true;

    using M = sysinfo::PresentationMetric;
    // The session owns delivery only. Other views can still need the same
    // physical acquisition after this popup has closed.
    TelemetryService::instance().request({M::CpuTemp, M::PackagePower, M::Battery}, liveSession_.get(),
        [this, home = QPointer<HomeTab>(home_)](TelemetryService::Results results) {
            liveBusy_ = false;
            if (!isVisible() || !home) return;
            // TelemetryService expires old samples at delivery. Reuse the EC
            // value only if the GPU is still awake at this point.
            QStringList parts;
            if (auto c = results.value(int(M::CpuTemp)).freshCpuTempC())
                parts << QStringLiteral("CPU %1 °C").arg(*c, 0, 'f', 0);
            if (auto gpu = home->gpuTempC()) parts << QStringLiteral("GPU %1 °C").arg(*gpu);
            const auto power = results.value(int(M::PackagePower));
            if (power.quality == telemetry::Quality::Fresh && power.text)
                parts << QStringLiteral("CPU %1").arg(*power.text);
            const auto battery = results.value(int(M::Battery));
            if (battery.quality == telemetry::Quality::Fresh) {
                const double capacity = battery.values.value(QStringLiteral("battery_percent"), -1);
                const double watts = battery.values.value(QStringLiteral("battery_power_w"), -1);
                if (capacity >= 0 && capacity <= 100) {
                    QString text = QStringLiteral("%1 %").arg(capacity, 0, 'f', 0);
                    if (std::isfinite(watts) && watts > 0.05) text += QStringLiteral(" %1 W").arg(watts, 0, 'f', 1);
                    parts << text;
                }
            }
            live_->setText(parts.isEmpty() ? QStringLiteral("—") : parts.join(QStringLiteral("  ·  ")));
        });
}
