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

#include <algorithm>
#include <QApplication>
#include <QGridLayout>
#include <QWindow>
#ifdef CENTURION_LAYER_SHELL
#include <LayerShellQt/Window>
#endif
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
    v->setContentsMargins(theme::GAP_L, theme::GAP_L, theme::GAP_L, theme::GAP_L);
    v->setSpacing(theme::GAP_M);
    setMinimumWidth(400);

    auto *header = new QHBoxLayout;
    auto *logo = new QLabel;
    logo->setPixmap(QApplication::windowIcon().pixmap(26, 26));
    if (QApplication::windowIcon().isNull()) logo->hide();  // not setVisible(true): without a parent that is a window
    header->addWidget(logo);
    auto *title = new QLabel(QStringLiteral("Centurion"));
    title->setProperty("role", "title");
    header->addWidget(title, 1);
    auto *open = new QPushButton(tr("Open Centurion"));
    open->setObjectName(QStringLiteral("btnAccent"));
    connect(open, &QPushButton::clicked, this, [this, openWindow] { hide(); openWindow(); });
    header->addWidget(open);
    v->addLayout(header);

    auto *strip = new QFrame;
    strip->setObjectName(QStringLiteral("telemetryReading"));
    auto *readings = new QHBoxLayout(strip);
    auto metric = [readings](const QString &name) {
        auto *cell = new QVBoxLayout;
        cell->setSpacing(theme::GAP_XS);
        cell->addWidget(caption(name), 0, Qt::AlignCenter);
        auto *value = new QLabel(QStringLiteral("—"));
        value->setProperty("role", "telemetryValue");
        value->setAccessibleName(name);
        value->setTextFormat(Qt::PlainText);
        cell->addWidget(value, 0, Qt::AlignCenter);
        readings->addLayout(cell, 1);
        return value;
    };
    cpu_ = metric(QStringLiteral("CPU"));
    gpu_ = metric(QStringLiteral("GPU"));
    power_ = metric(QStringLiteral("CPU Pkg"));
    battery_ = metric(tr("Battery"));
    v->addWidget(strip);
    limiter_ = caption(QString());
    limiter_->setWordWrap(true);
    v->addWidget(limiter_);

    profileRow_ = new QWidget;
    auto *pr = new QGridLayout(profileRow_);
    pr->setContentsMargins(0, 0, 0, 0);
    pr->setSpacing(theme::GAP_S);
    pr->addWidget(caption(tr("Power Profile")), 0, 0, 1, 6);
    for (int i = 0; i < 6; ++i) pr->setColumnStretch(i, 1);
    v->addWidget(profileRow_);
    profiles_->setExclusive(true);
    connect(profiles_, &QButtonGroup::buttonClicked, this, [this](QAbstractButton *b) {
        if (!claim_()) { refresh(); return; }
        home_->applyProfile(b->property("profile").toString());
    });

    if (!scenes::names().isEmpty()) {
        auto *row = new QHBoxLayout;
        row->addWidget(caption(tr("Scene")));
        scene_ = new QComboBox;
        scene_->setAccessibleName(tr("Scene"));
        scene_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        row->addWidget(scene_, 1);
        v->addLayout(row);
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

    connect(home_, &HomeTab::profileChanged, this, [this] { if (isVisible()) refresh(); });
    liveTimer_.setInterval(LIVE_MS);
    connect(&liveTimer_, &QTimer::timeout, this, &QuickPanel::refreshLive);
}

void QuickPanel::popup(const QPoint &anchor) {
    if (win_) refresh();
    for (auto *label : {cpu_, gpu_, power_, battery_}) {
        label->setText(QStringLiteral("—"));
        label->setToolTip({});
    }
    refreshLimiter();
    adjustSize();
    // Wayland has no reliable global cursor for a StatusNotifierItem activation.
    // Ask Plasma to center this surface on the active output, even on an empty desktop.
    if (QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) {
#ifdef CENTURION_LAYER_SHELL
        if (qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':').contains(QStringLiteral("KDE"), Qt::CaseInsensitive)) {
            winId();
            using Layer = LayerShellQt::Window;
            auto *layer = Layer::get(windowHandle());
            layer->setLayer(Layer::LayerTop);
            layer->setWantsToBeOnActiveScreen(true);
            layer->setAnchors(Layer::AnchorNone);
            layer->setExclusiveZone(0);
            layer->setKeyboardInteractivity(Layer::KeyboardInteractivityOnDemand);
        }
#endif
    } else {
        auto *screen = QGuiApplication::screenAt(anchor);
        const QRect area = (screen ? screen : QGuiApplication::primaryScreen())->availableGeometry();
        const int gap = theme::GAP_S;
        const int x = anchor.x() - width() / 2;
        int y = anchor.y() - height() - gap;
        if (y < area.top()) y = anchor.y() + gap;
        auto fit = [gap](int pos, int start, int space, int length) {
            return std::clamp(pos, start + gap, start + std::max(gap, space - length - gap));
        };
        move(fit(x, area.left(), area.width(), width()), fit(y, area.top(), area.height(), height()));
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
    // Closes for a question as well: a modal window blocks this one, which stays on top of it.
    if (e->type() == QEvent::WindowDeactivate || e->type() == QEvent::WindowBlocked) hide();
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
    for (QAbstractButton *b : profiles_->buttons()) {
        profiles_->removeButton(b);
        profileRow_->layout()->removeWidget(b);
        b->hide();
        b->deleteLater();
    }
    const auto current = home->currentProfile();
    const auto names = home->offeredProfiles();
    auto *grid = static_cast<QGridLayout *>(profileRow_->layout());
    const int columns = names.size() == 4 ? 2 : 3;
    for (int i = 0; i < names.size(); ++i) {
        const auto &name = names.at(i);
        auto *b = new QPushButton(dot(theme::profileAccent(name)), HomeTab::profileLabel(name));
        b->setCheckable(true);
        b->setChecked(current == name);
        b->setEnabled(!searching && !home->operationActive());
        b->setProperty("profile", name);
        b->setStyleSheet(QStringLiteral("QPushButton { min-height: 24px; }"));
        b->setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::Fixed);
        profiles_->addButton(b);
        const int span = 6 / std::min(columns, int(names.size()) - (i / columns) * columns);
        grid->addWidget(b, 1 + i / columns, (i % columns) * span, 1, span);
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
            const int level = lt->brightnessTarget();  // not back to the old level while the choice is being written
            brightness_->setValue(lt->ready() ? level : 0);
            brightnessValue_->setText(!lt->ready() ? QStringLiteral("—") : level ? QString::number(level) : tr("Off"));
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
            const auto temp = results.value(int(M::CpuTemp)).freshCpuTempC();
            cpu_->setText(temp ? QStringLiteral("%1 °C").arg(*temp, 0, 'f', 0) : QStringLiteral("—"));
            const auto gpu = home->gpuTempC();
            gpu_->setText(gpu ? QStringLiteral("%1 °C").arg(*gpu) : QStringLiteral("—"));

            const auto power = results.value(int(M::PackagePower));
            const QString detail = power.quality == telemetry::Quality::Fresh && power.text ? *power.text : QString();
            power_->setToolTip(detail);
            power_->setText(power.quality == telemetry::Quality::Fresh && power.packageWatts
                ? QString::number(*power.packageWatts, 'f', 1) + QStringLiteral(" W") : QStringLiteral("—"));

            const auto battery = results.value(int(M::Battery));
            const double capacity = battery.values.value(QStringLiteral("battery_percent"), -1);
            const double watts = battery.values.value(QStringLiteral("battery_power_w"), -1);
            const bool valid = battery.quality == telemetry::Quality::Fresh && capacity >= 0 && capacity <= 100;
            battery_->setText(valid ? QStringLiteral("%1 %").arg(capacity, 0, 'f', 0) : QStringLiteral("—"));
            battery_->setToolTip(valid && std::isfinite(watts) && watts > 0.05
                ? QStringLiteral("%1 W").arg(watts, 0, 'f', 1) : QString());
        });
}
