#include <QSaveFile>
#include "operationevents.h"
#include "onscreen.h"
#include "presetstorage.h"
#include "unlock.h"
#include "navigationtargets.h"
#include "amdgputab.h"
#include "refreshrate.h"
#include <algorithm>
#include "platformprofile.h"
#include <utility>
#include "charts.h"
#include <QDateTime>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include "privileged.h"
#include "glyphs.h"
#include "theme.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QTableWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSettings>
#include <QShowEvent>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QThread>
#include <memory>
#include <QVBoxLayout>
#include <cmath>
#include <time.h>

using namespace amdgpu;

static qint64 bootMs() {
    timespec ts{};
    return ::clock_gettime(CLOCK_BOOTTIME, &ts) == 0 ? qint64(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000 : -1;
}
static constexpr int LIVE_MS = 1500, UV_STEP_MV = 10;
static constexpr int SANE_MHZ = 4000;
static const char *const HELPER = "amdgpu-helper";

static const std::pair<const char *, const char *> PERF_LEVELS[] = {
    {"auto", QT_TRANSLATE_NOOP("AmdGpuTab", "Automatic (driver decides)")},
    {"high", QT_TRANSLATE_NOOP("AmdGpuTab", "High — hold the highest clocks")},
    {"low", QT_TRANSLATE_NOOP("AmdGpuTab", "Low — hold the lowest clocks")},
    {"manual", QT_TRANSLATE_NOOP("AmdGpuTab", "Manual — required for power profiles")},
    {"profile_standard", QT_TRANSLATE_NOOP("AmdGpuTab", "Profiling: standard (fixed, for benchmarks)")},
    {"profile_peak", QT_TRANSLATE_NOOP("AmdGpuTab", "Profiling: peak")},
    {"profile_min_sclk", QT_TRANSLATE_NOOP("AmdGpuTab", "Profiling: minimum GPU clock")},
    {"profile_min_mclk", QT_TRANSLATE_NOOP("AmdGpuTab", "Profiling: minimum memory clock")},
};
static const std::pair<const char *, const char *> FAN_FIELDS[] = {
    {"zero_rpm_stop", QT_TRANSLATE_NOOP("AmdGpuTab", "Zero-RPM stop below (°C)")}, {"min_pwm", QT_TRANSLATE_NOOP("AmdGpuTab", "Minimum fan speed (%)")},
    {"target_temp", QT_TRANSLATE_NOOP("AmdGpuTab", "Target temperature (°C)")}, {"acoustic_limit", QT_TRANSLATE_NOOP("AmdGpuTab", "Acoustic limit (RPM)")},
    {"acoustic_target", QT_TRANSLATE_NOOP("AmdGpuTab", "Acoustic target (RPM)")},
};

static QLabel *muted(const QString &t) {
    auto *l = new QLabel(t);
    l->setProperty("role", "muted");
    l->setWordWrap(true);
    return l;
}
static QSpinBox *spin(int lo, int hi, int v, const QString &suffix) {
    // The current value is always reachable: some firmware reports stock
    // points outside its own OD_RANGE (the helper accepts them unchanged).
    auto *s = new QSpinBox;
    s->setRange(std::min(lo, v), std::max(hi, v));
    s->setValue(v);
    s->setSuffix(suffix);
    s->setKeyboardTracking(false);
    return s;
}
static QString profilesDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/amdgpu");
}
/// Stock reference + last kept summary per card (not the profiles).
static QString storePath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
           + QStringLiteral("/centurion/amdgpu-state.ini");
}
static QString kindName(Od::Kind k) {
    switch (k) {
    case Od::PerState: return AmdGpuTab::tr("per-state clock/voltage table (Polaris / Vega)");
    case Od::Curve: return AmdGpuTab::tr("voltage/frequency curve (Vega 20 / RDNA1)");
    case Od::MinMax: return AmdGpuTab::tr("clock limits (+ voltage offset where the SMU has one) — RDNA2 / RDNA3 / APU");
    case Od::Offset: return AmdGpuTab::tr("clock offset + voltage offset (RDNA4)");
    case Od::None: break;
    }
    return AmdGpuTab::tr("not available");
}

namespace {
const auto PPD = QStringLiteral("org.freedesktop.UPower.PowerProfiles");
const auto PPD_PATH = QStringLiteral("/org/freedesktop/UPower/PowerProfiles");
const auto PROPERTIES = QStringLiteral("org.freedesktop.DBus.Properties");
const auto DPM_ACTION = QStringLiteral("amdgpu_dpm");

// A property of type aa{sv} inside GetAll is returned as a QDBusArgument.
QList<QVariantMap> ppdRows(const QVariant &value) {
    if (value.metaType() != QMetaType::fromType<QDBusArgument>()) return {};
    const auto argument = value.value<QDBusArgument>();
    if (argument.currentSignature() != QLatin1String("aa{sv}")) return {};
    QList<QVariantMap> rows;
    argument.beginArray();
    while (!argument.atEnd()) {
        QVariantMap row;
        argument >> row;
        rows.append(std::move(row));
    }
    argument.endArray();
    return rows;
}

bool ppdIsTuned(const QVariant &profiles) {
    for (const auto &profile : ppdRows(profiles)) {
        const QString driver = profile.value(QStringLiteral("Driver")).toString();
        if (driver == QLatin1String("tuned") || driver == QLatin1String("tuned-ppd")) return true;
    }
    return false;
}
}

// ── construction ────────────────────────────────────────────────────────────

AmdGpuTab::AmdGpuTab(QWidget *parent) : QWidget(parent) {
    cards_ = cards();
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(8, 6, 8, 6);
    outer->setSpacing(5);

    auto *top = new QHBoxLayout;
    top->addWidget(new QLabel(QStringLiteral("GPU")));
    cardCombo_ = new QComboBox;
    for (const Card &c : cards_) cardCombo_->addItem(c.label);
    top->addWidget(cardCombo_, 1);
    kindLabel_ = muted({});
    top->addWidget(kindLabel_, 2);
    auto *capabilities = new QPushButton(tr("Capabilities…"));
    navigationtargets::mark(capabilities, QStringLiteral("amd.capabilities"), QStringLiteral("Capabilities"), QStringLiteral("donanım yetenekleri"));
    connect(capabilities, &QPushButton::clicked, this, [this] {
        if (!card()) return;
        QDialog dlg(this);
        dlg.setObjectName(QStringLiteral("amdGpuCapabilities"));
        dlg.setWindowTitle(tr("AMD GPU — Reported Capabilities"));
        dlg.resize(620, 480);
        auto *layout = new QVBoxLayout(&dlg);
        auto *hint = new QLabel(tr("%1 (%2). Snapshot of controls exposed by the current driver. Availability is not a guarantee that a write will succeed.")
            .arg(card()->label, card()->pciId));
        hint->setTextFormat(Qt::PlainText); hint->setWordWrap(true); layout->addWidget(hint);
        auto *table = new QTableWidget(0, 2);
        table->setHorizontalHeaderLabels({tr("Control"), tr("Availability")});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        const auto add = [table](const QString &name, bool offered) {
            const int r = table->rowCount(); table->insertRow(r);
            table->setItem(r, 0, new QTableWidgetItem(name));
            table->setItem(r, 1, new QTableWidgetItem(offered ? tr("Exposed in editor") : tr("Not exposed")));
        };
        add(tr("Performance level"), perf_ != nullptr);
        add(tr("Power profile"), profile_ != nullptr);
        add(tr("Power limit"), cap_ != nullptr);
        add(tr("GPU frequency bounds"), sclkMin_ || sclkMax_);
        add(tr("Memory frequency bounds"), mclkMin_ || mclkMax_);
        add(tr("GPU clock offset"), sclkOffset_ != nullptr);
        add(tr("Voltage offset"), voltOffset_ != nullptr);
        add(tr("V/F curve"), !curve_.isEmpty());
        add(tr("GPU / memory states"), !sclkStates_.isEmpty() || !mclkStates_.isEmpty());
        add(tr("Fan controls"), !fan_.isEmpty() || zeroRpm_);
        add(tr("Fan curve"), !fanCurve_.isEmpty());
        layout->addWidget(table, 1);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        layout->addWidget(bb); dlg.exec();
    });
    top->addWidget(capabilities);
    outer->addLayout(top);

    banner_ = new QLabel;
    banner_->setWordWrap(true);
    banner_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    theme::setLiveSheet(banner_, [] { return theme::banner(theme::ACCENT) + QStringLiteral(" padding: 6px 10px;"); });
    banner_->hide();
    outer->addWidget(banner_);

    live_ = new QLabel(QStringLiteral("—"));
    theme::setLiveSheet(live_, [] { return QStringLiteral("font-family: monospace; color: %1; padding-left: 2px;").arg(theme::MUTED); });
    auto *liveRow = new QHBoxLayout;
    liveRow->addWidget(live_, 1);
    auto *frequencies = new QPushButton(tr("Frequency overview…"));
    navigationtargets::mark(frequencies, QStringLiteral("amd.frequency"), QStringLiteral("Frequency overview"), QStringLiteral("DPM VRAM frekans inceleme"));
    connect(frequencies, &QPushButton::clicked, this, &AmdGpuTab::frequencyOverview);
    liveRow->addWidget(frequencies);
    auto *processes = new QPushButton(tr("GPU usage by process…"));
    connect(processes, &QPushButton::clicked, this, &AmdGpuTab::processVram);
    liveRow->addWidget(processes);
    recordButton_ = new QPushButton(tr("Record telemetry…"));
    recordButton_->setToolTip(tr("Record live measurements for this GPU. Recording stops when you leave the tab or select another card."));
    connect(recordButton_, &QPushButton::clicked, this, &AmdGpuTab::toggleRecording);
    liveRow->addWidget(recordButton_);
    outer->addLayout(liveRow);

    auto *ppdRow = new QHBoxLayout;
    ppdLabel_ = new QLabel(tr("Checking the Power Profiles AMD GPU action…"));
    ppdLabel_->setTextFormat(Qt::PlainText);
    ppdLabel_->setWordWrap(true);
    ppdRow->addWidget(ppdLabel_, 1);
    ppdButton_ = new QPushButton;
    ppdButton_->hide();
    ppdRow->addWidget(ppdButton_);
    outer->addLayout(ppdRow);
    connect(ppdButton_, &QPushButton::clicked, this, &AmdGpuTab::togglePpdDpm);
    auto bus = QDBusConnection::systemBus();
    bus.connect(PPD, PPD_PATH, PROPERTIES, QStringLiteral("PropertiesChanged"), this,
                SLOT(ppdPropertiesChanged(QString,QVariantMap,QStringList)));
    auto *service = new QDBusServiceWatcher(PPD, bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(service, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
        ppdDpmEnabled_.reset();
        ppdOwner_.clear();
        updatePpdButton();
        if (isVisible()) refreshPpd();
    });

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *host = new QWidget;
    formHost_ = new QVBoxLayout(host);
    formHost_->setContentsMargins(0, 0, 0, 0);
    scroll->setWidget(host);
    outer->addWidget(scroll, 1);

    // Trial bar: shown after Apply until the user keeps or reverts.
    trialBar_ = new QFrame;
    trialBar_->setObjectName("trialBar");
    theme::setLiveSheet(trialBar_, [] { return theme::banner(theme::WARN, QStringLiteral("#trialBar")); });
    auto *tb = new QHBoxLayout(trialBar_);
    trialLabel_ = new QLabel;
    tb->addWidget(trialLabel_, 1);
    auto *keep = new QPushButton(tr("Keep"));
    auto *keepResume = new QPushButton(tr("Keep + resume"));
    keepResume->setToolTip(tr("Keep these settings and allow safe reapplication after sleep in this boot only."));
    keep->setObjectName("btnAccent");
    auto *revert = new QPushButton(tr("Revert now"));
    tb->addWidget(keep);
    tb->addWidget(keepResume);
    tb->addWidget(revert);
    trialBar_->hide();
    outer->addWidget(trialBar_);
    connect(keep, &QPushButton::clicked, this, [this] { endTrial(true); });
    connect(keepResume, &QPushButton::clicked, this, [this] { endTrial(true, false, true); });
    connect(revert, &QPushButton::clicked, this, [this] { endTrial(false); });
    trialTimer_ = new QTimer(this);
    trialTimer_->setInterval(1000);
    connect(trialTimer_, &QTimer::timeout, this, &AmdGpuTab::updateTrialCountdown);

    auto *bottom = new QHBoxLayout;
    bottom->addWidget(new QLabel(tr("Preset")));
    presetCombo_ = new QComboBox;
    presetCombo_->addItems({QStringLiteral("—"), tr("Stock"), tr("Efficiency"), tr("Performance")});
    presetCombo_->setToolTip(tr("Fills the form (nothing is written until Apply):\n"
        "Stock — the values the driver started with.\n"
        "Efficiency — power limit −15 %, max GPU clock −10 %, −30 mV where the card allows it.\n"
        "Performance — highest power limit and the 3D full-screen profile; clocks stay stock."));
    bottom->addWidget(presetCombo_);
    connect(presetCombo_, &QComboBox::activated, this, [this](int i) { if (i > 0) applyPreset(i); presetCombo_->setCurrentIndex(0); });
    bottom->addSpacing(12);
    bottom->addWidget(new QLabel(tr("Profile")));
    profileCombo_ = new QComboBox;
    profileCombo_->setToolTip(tr("✓ Saved profile"));
    profileCombo_->setMinimumWidth(140);
    bottom->addWidget(profileCombo_);
    auto *bLoad = new QPushButton(tr("Load")), *bSave = new QPushButton(tr("Save…")),
         *bDel = new QPushButton(tr("Delete"));
    bDel->setObjectName("btnDanger");
    for (QPushButton *b : {bLoad, bSave, bDel}) bottom->addWidget(b);
    connect(bLoad, &QPushButton::clicked, this, &AmdGpuTab::loadProfile);
    connect(bSave, &QPushButton::clicked, this, &AmdGpuTab::saveProfile);
    connect(bDel, &QPushButton::clicked, this, &AmdGpuTab::deleteProfile);
    auto &lock = unlock::Manager::instance();
    connect(&lock, &unlock::Manager::changed, bDel, &QPushButton::setEnabled);
    bDel->setEnabled(lock.unlocked());
    connect(&lock, &unlock::Manager::changed, bSave, &QPushButton::setEnabled);
    bSave->setEnabled(lock.unlocked());
    bottom->addStretch(1);
    uvBtn_ = new QPushButton(tr("Undervolt step −%1 mV").arg(UV_STEP_MV));
    uvBtn_->setToolTip(tr("Lowers the voltage offset by %1 mV and applies it as a trial. Repeat until the "
                                      "game or stress test crashes, then keep the last step that held.").arg(UV_STEP_MV));
    resetBtn_ = new QPushButton(tr("Reset to stock"));
    applyBtn_ = new QPushButton(tr("Apply"));
    applyBtn_->setObjectName("btnAccent");
    for (QPushButton *b : {uvBtn_, resetBtn_, applyBtn_}) bottom->addWidget(b);
    connect(uvBtn_, &QPushButton::clicked, this, &AmdGpuTab::undervoltStep);
    connect(resetBtn_, &QPushButton::clicked, this, &AmdGpuTab::resetCard);
    connect(applyBtn_, &QPushButton::clicked, this, [this] { apply(collect()); });
    outer->addLayout(bottom);
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this] { setBusy(busy_); });
    applyBtn_->setEnabled(unlock::Manager::instance().unlocked());
    uvBtn_->setEnabled(unlock::Manager::instance().unlocked());
    presetCombo_->setEnabled(unlock::Manager::instance().unlocked());

    auto *st = new QHBoxLayout;
    status_ = muted({});
    stableLabel_ = muted({});
    stableLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    st->addWidget(status_, 2);
    st->addWidget(stableLabel_, 1);
    outer->addLayout(st);

    liveTimer_ = new QTimer(this);
    refreshrate::follow(liveTimer_, refreshrate::Group::Graphics, LIVE_MS);
    connect(liveTimer_, &QTimer::timeout, this, [this] { if (recording_ || !pause_->skip()) pollLive(); });
    pause_ = new onscreen::PollPause(this, [this] { liveTimer_->stop(); },
                                     [this] { if (isVisible()) { pollLive(); liveTimer_->start(); } });
    connect(cardCombo_, &QComboBox::currentIndexChanged, this, &AmdGpuTab::selectCard);

    QDir().mkpath(profilesDir());
    reloadProfiles();
    // Prefer the discrete card when there are several.
    int pick = 0;
    for (int i = 0; i < cards_.size(); ++i) if (!cards_[i].integrated) { pick = i; break; }
    cardCombo_->setCurrentIndex(pick);
    selectCard(pick);
}

void AmdGpuTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    refreshPpd();
    pollLive();
    liveTimer_->start();
}
void AmdGpuTab::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    liveTimer_->stop();
    stopRecording();
}

void AmdGpuTab::ppdPropertiesChanged(const QString &interface, const QVariantMap &changed,
                                      const QStringList &invalidated) {
    if (!isVisible() || interface != PPD) return;
    const auto actions = QStringLiteral("ActionsInfo");
    const auto profiles = QStringLiteral("Profiles");
    if (changed.contains(actions) || changed.contains(profiles) ||
        invalidated.contains(actions) || invalidated.contains(profiles)) refreshPpd();
}

void AmdGpuTab::refreshPpd() {
    if (ppdReading_ || ppdChanging_) {
        ppdRefreshPending_ = true;
        return;
    }
    ppdReading_ = true;
    ppdRefreshPending_ = false;
    updatePpdButton();
    const auto bus = QDBusConnection::systemBus();
    const auto dbus = QStringLiteral("org.freedesktop.DBus");
    auto nameOwner = QDBusMessage::createMethodCall(dbus, QStringLiteral("/org/freedesktop/DBus"),
                                                   dbus, QStringLiteral("GetNameOwner"));
    nameOwner << PPD;
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(nameOwner, 3000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, bus](QDBusPendingCallWatcher *done) {
        const QDBusPendingReply<QString> result = *done;
        done->deleteLater();
        if (result.isError()) {
            completePpdRead({}, {}, result.error().message());
            return;
        }
        const QString owner = result.value();
        auto request = QDBusMessage::createMethodCall(owner, PPD_PATH, PROPERTIES, QStringLiteral("GetAll"));
        request.setAutoStartService(false);
        request << PPD;
        auto *properties = new QDBusPendingCallWatcher(bus.asyncCall(request, 3000), this);
        connect(properties, &QDBusPendingCallWatcher::finished, this, [this, owner](QDBusPendingCallWatcher *reply) {
            const QDBusPendingReply<QVariantMap> state = *reply;
            reply->deleteLater();
            if (state.isError()) completePpdRead({}, {}, state.error().message());
            else completePpdRead(owner, state.value(), {});
        });
    });
}

void AmdGpuTab::completePpdRead(const QString &owner, const QVariantMap &properties, const QString &error) {
    ppdReading_ = false;
    if (ppdRefreshPending_ && isVisible()) {
        refreshPpd();
        return;
    }
    ppdDpmEnabled_.reset();
    ppdOwner_.clear();
    ppdLabel_->setToolTip(error);
    if (owner.isEmpty()) {
        ppdLabel_->setText(tr("Power Profiles AMD GPU status unavailable."));
    } else if (ppdIsTuned(properties.value(QStringLiteral("Profiles")))) {
        ppdLabel_->setText(tr("tuned-ppd provides the power profiles. AMD GPU action controls are unavailable."));
    } else {
        for (const auto &action : ppdRows(properties.value(QStringLiteral("ActionsInfo")))) {
            const auto name = action.value(QStringLiteral("Name"), action.value(QStringLiteral("Action")));
            const auto enabled = action.value(QStringLiteral("Enabled"));
            if (name.toString() == DPM_ACTION && enabled.metaType().id() == QMetaType::Bool) {
                ppdDpmEnabled_ = enabled.toBool();
                ppdOwner_ = owner;
                break;
            }
        }
        if (!ppdDpmEnabled_) {
            ppdLabel_->setText(tr("Power Profiles exposes no configurable AMD GPU action."));
        } else {
            ppdLabel_->setText(*ppdDpmEnabled_
                ? tr("Power Profiles can change AMD GPU performance levels when switching power profiles.")
                : tr("Power Profiles AMD GPU action is disabled."));
        }
    }
    if (ppdExpected_) {
        if (ppdOwner_ != ppdExpectedOwner_ || ppdDpmEnabled_ != ppdExpected_)
            status(tr("The Power Profiles AMD GPU action change could not be confirmed."), theme::WARN);
        else
            status({});
        ppdExpected_.reset();
        ppdExpectedOwner_.clear();
        setBusy(busy_);
    } else {
        updatePpdButton();
    }
}

void AmdGpuTab::updatePpdButton() {
    const bool available = ppdDpmEnabled_.has_value() && ppdOwner_.startsWith(QLatin1Char(':'));
    ppdButton_->setVisible(available);
    if (available) ppdButton_->setText(*ppdDpmEnabled_
        ? tr("Disable AMD GPU action…") : tr("Enable AMD GPU action…"));
    ppdButton_->setEnabled(available && !busy_ && trialId_.isEmpty() &&
                            !ppdReading_ && !ppdChanging_ && !ppdExpected_);
}

void AmdGpuTab::togglePpdDpm() {
    if (!ppdButton_->isEnabled() || !ppdDpmEnabled_) return;
    const bool wasEnabled = *ppdDpmEnabled_;
    const QString owner = ppdOwner_;
    const QString question = wasEnabled
        ? tr("Disable the Power Profiles AMD GPU action system-wide? Power Profiles will stop managing AMD GPU performance levels.")
        : tr("Enable the Power Profiles AMD GPU action system-wide? The current power profile may immediately change AMD GPU performance levels.");
    if (QMessageBox::question(this, tr("Power Profiles AMD GPU action"), question,
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!ppdButton_->isEnabled() || ppdDpmEnabled_ != wasEnabled || ppdOwner_ != owner) return;
    ppdChanging_ = true;
    setBusy(busy_);
    // Address the process that supplied the state, so a replacement daemon
    // cannot receive a decision made for the old instance.
    auto request = QDBusMessage::createMethodCall(owner, PPD_PATH, PPD, QStringLiteral("SetActionEnabled"));
    request.setAutoStartService(false);
    request.setInteractiveAuthorizationAllowed(true);
    request << DPM_ACTION << !wasEnabled;
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(request, 60000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, owner, wasEnabled](QDBusPendingCallWatcher *done) {
        const QDBusPendingReply<> result = *done;
        done->deleteLater();
        ppdChanging_ = false;
        if (result.isError()) {
            status(tr("Power Profiles action change failed. %1").arg(result.error().message()), theme::DANGER);
        } else {
            ppdExpected_ = !wasEnabled;
            ppdExpectedOwner_ = owner;
        }
        setBusy(busy_);
        refreshPpd();
    });
}

const Card *AmdGpuTab::card() const {
    const int i = cardCombo_->currentIndex();
    return i >= 0 && i < cards_.size() ? &cards_[i] : nullptr;
}

void AmdGpuTab::selectCard(int) {
    stopRecording();
    if (!card()) return;
    lastLive_ = {}; lastLiveTime_.clear(); lastLiveBootMs_ = -1;
    snap_ = read(*card());
    rebuildForm();
    profileCombo_->setCurrentIndex(-1);
    const QJsonObject now = settingsOf(snap_);
    fill(now);
    // First sight of this card: what the driver reports is the stock state.
    QSettings st(storePath(), QSettings::IniFormat);
    const QString key = QStringLiteral("amdgpu/stock/") + card()->pciId + '/' + card()->name;
    if (!st.contains(key)) st.setValue(key, QString::fromUtf8(QJsonDocument(now).toJson(QJsonDocument::Compact)));
    kindLabel_->setText(tr("Overdrive: %1").arg(kindName(snap_.od.kind)));
    updateBanner();
    const QString stable = st.value(QStringLiteral("amdgpu/stable/") + card()->pciId).toString();
    stableLabel_->setText(stable.isEmpty() ? QString() : tr("Last kept: %1").arg(stable));
    uvBtn_->setVisible(voltOffset_ != nullptr);
    pollLive();
}

void AmdGpuTab::updateBanner() {
    QStringList lines;
    const auto mask = featureMask();
    if (snap_.od.kind == Od::None) {
        if (mask && !(*mask & OVERDRIVE_BIT)) {
            const QString param = QStringLiteral("amdgpu.ppfeaturemask=0x%1").arg(*mask | OVERDRIVE_BIT, 0, 16);
            lines << tr("<b>Overdrive is disabled.</b> Clock and voltage control needs the overdrive bit in the "
                                    "driver's feature mask. Add <code>%1</code> to the kernel command line "
                                    "(Optimizations → Boot options lists it too) and reboot. Note: the kernel marks itself "
                                    "tainted while overdrive is on.").arg(param);
        } else if (snap_.odFilePresent) {
            lines << tr("The driver exposes no overdrive table for this GPU (firmware-locked or unsupported "
                                    "generation). Power limit, profile and fan settings still work where shown.");
        } else {
            lines << tr("This GPU has no overdrive interface. Performance level and power profile still work.");
        }
    }
    if (card() && card()->integrated && snap_.od.kind != Od::None)
        lines << tr("Integrated GPU: the SMU only lets you move the clock window; there is no voltage "
                                "control and power comes out of the CPU's budget — lowering the maximum clock "
                                "leaves more power for the CPU cores.");
    banner_->setText(lines.join(QStringLiteral("<br>")));
    banner_->setVisible(!lines.isEmpty());
}

// ── form ────────────────────────────────────────────────────────────────────

void AmdGpuTab::rebuildForm() {
    delete form_;  // at once: a deferred delete left the old card's form on screen for a frame
    form_ = nullptr;
    perf_ = profile_ = nullptr;
    capSlider_ = nullptr;
    cap_ = sclkMin_ = sclkMax_ = mclkMin_ = mclkMax_ = sclkOffset_ = voltOffset_ = nullptr;
    curve_.clear(); sclkStates_.clear(); mclkStates_.clear(); fanCurve_.clear(); fan_.clear();
    zeroRpm_ = nullptr;

    form_ = new QWidget;
    form_->setEnabled(!busy_ && unlock::Manager::instance().unlocked());
    auto *v = new QVBoxLayout(form_);
    v->setContentsMargins(0, 0, 0, 0);
    // Experimental keeps the dynamic firmware-dependent controls intact, but
    // lays out the individual power, curve and fan workflows in two columns.
    // Classic retains the original single long-form editor.
    // Boxes are placed row by row in one grid (see the end of this function), so the two boxes of a
    // row always share one height and their contents start at the same top line.
    const bool grid = theme::experimentalEnabled();
    QList<QGroupBox *> boxes;
    auto box = [&](const QString &title, const char *glyph) {
        auto *b = new QGroupBox(title);
        glyphs::title(b, glyph);
        auto *g = new QGridLayout(b);
        g->setColumnStretch(2, 1);
        if (grid) {
            g->setAlignment(Qt::AlignTop);
            boxes << b;
        } else {
            v->addWidget(b);
        }
        return g;
    };
    auto row = [](QGridLayout *g, const char *source, QWidget *w, const QString &hint = {}) {
        const int r = g->rowCount();
        const QString name = QString::fromUtf8(source);
        navigationtargets::markAmd(w, name);
        g->addWidget(new QLabel(tr(source)), r, 0);
        g->addWidget(w, r, 1, Qt::AlignLeft);
        if (!hint.isEmpty()) g->addWidget(muted(hint), r, 2);
    };

    // Power
    QGridLayout *pg = box(tr("Power && performance"), "power");
    if (!snap_.perfLevel.isEmpty()) {
        perf_ = new QComboBox;
        for (const auto &[k, label] : PERF_LEVELS) perf_->addItem(tr(label), QString::fromLatin1(k));
        row(pg, QT_TR_NOOP("Performance level"), perf_, tr("Automatic is right for almost everything; "
            "a power profile switches this to Manual by itself."));
    }
    if (!snap_.profiles.isEmpty()) {
        profile_ = new QComboBox;
        for (const Profile &p : snap_.profiles)
            if (p.name != QLatin1String("CUSTOM")) profile_->addItem(QString(p.name).replace('_', ' ').toLower(), p.index);
        // A non-default profile only takes effect under Manual (the helper enforces it too).
        connect(profile_, &QComboBox::activated, this, [this] {
            if (perf_ && profile_->currentText() != QLatin1String("bootup default") && perf_->currentData() == QStringLiteral("auto"))
                perf_->setCurrentIndex(perf_->findData(QStringLiteral("manual")));
        });
        row(pg, QT_TR_NOOP("Power profile"), profile_, tr("How eagerly the SMU raises clocks. "
            "3D full screen: games · Compute: long GPU jobs · Power saving: battery."));
    }
    if (snap_.capW && snap_.capMinW && snap_.capMaxW && *snap_.capMaxW > *snap_.capMinW) {
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        const int lo = int(std::ceil(*snap_.capMinW)), hi = int(std::floor(*snap_.capMaxW));
        w->setMinimumWidth(280);
        capSlider_ = new QSlider(Qt::Horizontal);
        capSlider_->setRange(lo, hi);
        cap_ = spin(lo, hi, int(*snap_.capW), QStringLiteral(" W"));
        connect(capSlider_, &QSlider::valueChanged, cap_, &QSpinBox::setValue);
        connect(cap_, &QSpinBox::valueChanged, capSlider_, &QSlider::setValue);
        capSlider_->setValue(cap_->value());
        h->addWidget(capSlider_, 1);
        h->addWidget(cap_);
        row(pg, QT_TR_NOOP("Power limit"), w, snap_.capDefaultW
            ? tr("Default %1 W. Lower = cooler and quieter at a small FPS cost.").arg(int(*snap_.capDefaultW)) : QString());
    }
    // QGridLayout::rowCount() is never 0 (a new grid already has one row): count the items instead.
    if (pg->count() == 0) pg->parentWidget()->hide();

    // Overdrive
    const Od &od = snap_.od;
    auto rangeOf = [&](const QString &k, QPair<int, int> fallback) { return od.range(k).value_or(fallback); };
    if (od.kind != Od::None) {
        QGridLayout *og = box(tr("Clocks && voltage (overclock / undervolt)"), "curve");
        const auto sr = rangeOf(QStringLiteral("SCLK"), {0, SANE_MHZ}), mr = rangeOf(QStringLiteral("MCLK"), {0, SANE_MHZ});
        const int shi = std::min(sr.second, SANE_MHZ), mhi = std::min(mr.second, SANE_MHZ);
        if (od.kind == Od::PerState) {
            auto table = [&](const char *title, const QList<State> &states, QPair<int, int> r, QList<Pair> &out) {
                const auto vr = rangeOf(QStringLiteral("VDDC"), {700, 1200});
                auto *w = new QWidget;
                auto *g = new QGridLayout(w);
                g->setContentsMargins(0, 0, 0, 0);
                for (const State &s : states) {
                    const int c = out.size();
                    g->addWidget(muted(QStringLiteral("P%1").arg(s.index)), 0, c, Qt::AlignHCenter);
                    auto *mhz = spin(r.first, std::min(r.second, SANE_MHZ), s.mhz, QStringLiteral(" MHz"));
                    auto *mv = spin(vr.first, vr.second, s.mv, QStringLiteral(" mV"));
                    g->addWidget(mhz, 1, c);
                    g->addWidget(mv, 2, c);
                    out << Pair{mhz, mv};
                }
                row(og, title, w);
            };
            table(QT_TR_NOOP("GPU states"), od.sclk, sr, sclkStates_);
            if (!od.mclk.isEmpty()) table(QT_TR_NOOP("Memory states"), od.mclk, mr, mclkStates_);
            og->addWidget(muted(tr("Undervolt: lower the mV of the top states in 10–25 mV steps. Overclock: raise the "
                                               "top state's MHz. Clocks must not decrease from left to right.")), og->rowCount(), 0, 1, 3);
        } else {
            if (od.kind != Od::Offset) {
                if (od.sclkAt(0)) { sclkMin_ = spin(sr.first, shi, *od.sclkAt(0), QStringLiteral(" MHz"));
                    row(og, QT_TR_NOOP("GPU clock minimum"), sclkMin_, tr("Raise it only to stop down-clocking stutter.")); }
                if (od.sclkAt(1)) { sclkMax_ = spin(sr.first, shi, *od.sclkAt(1), QStringLiteral(" MHz"));
                    row(og, QT_TR_NOOP("GPU clock maximum"), sclkMax_, tr("Lower = efficiency; higher = overclock (needs the power to back it)."));
                }
            }
            if (od.sclkOffset) {
                const auto r = rangeOf(QStringLiteral("SCLK_OFFSET"), {-500, 1000});
                sclkOffset_ = spin(r.first, r.second, *od.sclkOffset, QStringLiteral(" MHz"));
                row(og, QT_TR_NOOP("GPU clock offset"), sclkOffset_, tr("Shifts the whole boost curve."));
            }
            if (od.mclkAt(0) && od.kind != Od::Curve) {
                mclkMin_ = spin(mr.first, mhi, *od.mclkAt(0), QStringLiteral(" MHz"));
                row(og, QT_TR_NOOP("Memory clock minimum"), mclkMin_);
            }
            if (od.mclkAt(1)) { mclkMax_ = spin(mr.first, mhi, *od.mclkAt(1), QStringLiteral(" MHz"));
                row(og, QT_TR_NOOP("Memory clock maximum"), mclkMax_, tr("VRAM overclock: +50 MHz steps; artifacts mean too far."));
            }
            if (od.kind == Od::Curve) {
                auto *w = new QWidget;
                auto *g = new QGridLayout(w);
                g->setContentsMargins(0, 0, 0, 0);
                for (int i = 0; i < od.curve.size(); ++i) {
                    const auto cr = rangeOf(QStringLiteral("VDDC_CURVE_SCLK[%1]").arg(i), sr);
                    const auto vr = rangeOf(QStringLiteral("VDDC_CURVE_VOLT[%1]").arg(i), {700, 1200});
                    auto *mhz = spin(cr.first, std::min(cr.second, SANE_MHZ), od.curve[i].mhz, QStringLiteral(" MHz"));
                    auto *mv = spin(vr.first, vr.second, od.curve[i].mv, QStringLiteral(" mV"));
                    g->addWidget(muted(tr("Point %1").arg(i)), 0, i, Qt::AlignHCenter);
                    g->addWidget(mhz, 1, i);
                    g->addWidget(mv, 2, i);
                    curve_ << Pair{mhz, mv};
                }
                row(og, QT_TR_NOOP("V/F curve"), w, tr("Undervolt: lower the mV of the top point."));
            }
            if (od.voltageOffset) {
                const auto r = od.range(QStringLiteral("VDDGFX_OFFSET")).value_or(QPair<int, int>{-250, 0});
                voltOffset_ = spin(r.first, std::min(r.second, 0), *od.voltageOffset, QStringLiteral(" mV"));
                voltOffset_->setSingleStep(5);
                row(og, QT_TR_NOOP("Voltage offset"), voltOffset_,
                    tr("Undervolt across the whole curve: same clocks at lower power and heat. "
                                   "Typical stable range −30…−100 mV; every chip differs."));
            }
        }
    }

    // PMFW fan (RDNA3+)
    if (!snap_.fan.isEmpty() || snap_.fanCurve) {
        QGridLayout *fg = box(tr("Fan (firmware control)"), "fan");
        if (snap_.fan.contains(QStringLiteral("zero_rpm"))) {
            zeroRpm_ = new QCheckBox(tr("Stop the fans at low temperature"));
            row(fg, QT_TR_NOOP("Zero RPM"), zeroRpm_);
        }
        for (const auto &[k, label] : FAN_FIELDS) {
            const QString key = QString::fromLatin1(k);
            if (!snap_.fan.contains(key)) continue;
            const FanValue f = snap_.fan.value(key);
            fan_.insert(key, spin(f.min, f.max, f.value, {}));
            row(fg, label, fan_.value(key));
            navigationtargets::mark(fan_.value(key), QStringLiteral("amd.fan.") + key, QString::fromUtf8(label), key + QStringLiteral(" fan RPM sıcaklık devir"));
        }
        if (snap_.fanCurve) {
            auto *w = new QWidget;
            auto *g = new QGridLayout(w);
            g->setContentsMargins(0, 0, 0, 0);
            for (int i = 0; i < snap_.fanCurve->points.size(); ++i) {
                const auto &[t, p] = snap_.fanCurve->points[i];
                auto *ts = spin(snap_.fanCurve->temp.first, snap_.fanCurve->temp.second, t, QStringLiteral(" °C"));
                auto *ps = spin(snap_.fanCurve->speed.first, snap_.fanCurve->speed.second, p, QStringLiteral(" %"));
                g->addWidget(ts, 0, i);
                g->addWidget(ps, 1, i);
                fanCurve_ << Pair{ts, ps};
            }
            row(fg, QT_TR_NOOP("Fan curve"), w, tr("Hotspot temperature → fan speed; must not fall."));
        }
    }
    if (grid) {
        // Firmware decides which categories exist (a hidden Power box has no controls). Visible boxes
        // fill rows of two; a single box left over spans the whole width instead of half of it.
        QList<QGroupBox *> shown;
        for (QGroupBox *b : std::as_const(boxes)) {
            // Not isHidden(): these boxes have no parent yet, and a parentless widget that was
            // never shown reports hidden, so every box (and perf_ with it) was deleted.
            if (b->layout()->count() == 0) delete b;
            else shown << b;
        }
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(7);
        g->setVerticalSpacing(7);
        g->setColumnStretch(0, 1);
        g->setColumnStretch(1, 1);
        for (int i = 0; i < shown.size(); ++i) {
            const bool last = i == shown.size() - 1 && i % 2 == 0;
            g->addWidget(shown[i], i / 2, i % 2, 1, last ? 2 : 1);
        }
        v->addLayout(g);
    }
    v->addStretch(1);
    formHost_->addWidget(form_);
}

QJsonObject AmdGpuTab::settingsOf(const Snapshot &s) const {
    QJsonObject o;
    if (!s.perfLevel.isEmpty()) o[QStringLiteral("perf_level")] = s.perfLevel;
    for (const Profile &p : s.profiles) if (p.active && p.name != QLatin1String("CUSTOM")) o[QStringLiteral("profile")] = p.index;
    if (s.capW) o[QStringLiteral("power_cap_w")] = std::round(*s.capW);
    const Od &od = s.od;
    auto pairs = [](const QList<State> &l) { QJsonArray a; for (const State &x : l) a.append(QJsonArray{x.mhz, x.mv}); return a; };
    if (od.kind == Od::PerState) {
        o[QStringLiteral("sclk_states")] = pairs(od.sclk);
        if (!od.mclk.isEmpty()) o[QStringLiteral("mclk_states")] = pairs(od.mclk);
    } else if (od.kind != Od::None) {
        if (od.kind != Od::Offset) {
            if (auto v = od.sclkAt(0)) o[QStringLiteral("sclk_min")] = *v;
            if (auto v = od.sclkAt(1)) o[QStringLiteral("sclk_max")] = *v;
        }
        if (od.kind != Od::Curve) if (auto v = od.mclkAt(0)) o[QStringLiteral("mclk_min")] = *v;
        if (auto v = od.mclkAt(1)) o[QStringLiteral("mclk_max")] = *v;
        if (od.kind == Od::Curve) o[QStringLiteral("vddc_curve")] = pairs(od.curve);
        if (od.sclkOffset) o[QStringLiteral("sclk_offset")] = *od.sclkOffset;
        if (od.voltageOffset) o[QStringLiteral("voltage_offset")] = std::min(*od.voltageOffset, 0);
    }
    QJsonObject fan;
    for (auto it = s.fan.cbegin(); it != s.fan.cend(); ++it)
        fan[it.key()] = it.key() == QLatin1String("zero_rpm") ? QJsonValue(it->value != 0) : QJsonValue(it->value);
    if (s.fanCurve) { QJsonArray a; for (const auto &[t, p] : s.fanCurve->points) a.append(QJsonArray{t, p}); fan[QStringLiteral("curve")] = a; }
    if (!fan.isEmpty()) o[QStringLiteral("fan")] = fan;
    return o;
}

QJsonObject AmdGpuTab::collect() const {
    QJsonObject o;
    if (perf_) o[QStringLiteral("perf_level")] = perf_->currentData().toString();
    if (profile_ && profile_->currentIndex() >= 0) o[QStringLiteral("profile")] = profile_->currentData().toInt();
    if (cap_) o[QStringLiteral("power_cap_w")] = cap_->value();
    auto pairs = [](const QList<Pair> &l) { QJsonArray a; for (const Pair &p : l) a.append(QJsonArray{p.first->value(), p.second->value()}); return a; };
    if (!sclkStates_.isEmpty()) o[QStringLiteral("sclk_states")] = pairs(sclkStates_);
    if (!mclkStates_.isEmpty()) o[QStringLiteral("mclk_states")] = pairs(mclkStates_);
    if (!curve_.isEmpty()) o[QStringLiteral("vddc_curve")] = pairs(curve_);
    const std::pair<QSpinBox *, const char *> ints[] = {
        {sclkMin_, "sclk_min"}, {sclkMax_, "sclk_max"}, {mclkMin_, "mclk_min"}, {mclkMax_, "mclk_max"},
        {sclkOffset_, "sclk_offset"}, {voltOffset_, "voltage_offset"}};
    for (const auto &[w, k] : ints) if (w) o[QLatin1String(k)] = w->value();
    QJsonObject fan;
    if (zeroRpm_) fan[QStringLiteral("zero_rpm")] = zeroRpm_->isChecked();
    for (auto it = fan_.cbegin(); it != fan_.cend(); ++it) fan[it.key()] = (*it)->value();
    if (!fanCurve_.isEmpty()) fan[QStringLiteral("curve")] = pairs(fanCurve_);
    if (!fan.isEmpty()) o[QStringLiteral("fan")] = fan;
    return o;
}

void AmdGpuTab::fill(const QJsonObject &s) {
    auto setPairs = [](const QList<Pair> &w, const QJsonValue &v) {
        const QJsonArray a = v.toArray();
        for (int i = 0; i < w.size() && i < a.size(); ++i) {
            w[i].first->setValue(a[i].toArray().at(0).toInt());
            w[i].second->setValue(a[i].toArray().at(1).toInt());
        }
    };
    if (perf_ && s.contains(QStringLiteral("perf_level"))) {
        const int i = perf_->findData(s.value(QStringLiteral("perf_level")).toString());
        if (i >= 0) perf_->setCurrentIndex(i);
    }
    if (profile_ && s.contains(QStringLiteral("profile"))) {
        const int i = profile_->findData(s.value(QStringLiteral("profile")).toInt());
        if (i >= 0) profile_->setCurrentIndex(i);
    }
    if (cap_ && s.contains(QStringLiteral("power_cap_w"))) cap_->setValue(int(std::round(s.value(QStringLiteral("power_cap_w")).toDouble())));
    setPairs(sclkStates_, s.value(QStringLiteral("sclk_states")));
    setPairs(mclkStates_, s.value(QStringLiteral("mclk_states")));
    setPairs(curve_, s.value(QStringLiteral("vddc_curve")));
    const std::pair<QSpinBox *, const char *> ints[] = {
        {sclkMin_, "sclk_min"}, {sclkMax_, "sclk_max"}, {mclkMin_, "mclk_min"}, {mclkMax_, "mclk_max"},
        {sclkOffset_, "sclk_offset"}, {voltOffset_, "voltage_offset"}};
    for (const auto &[w, k] : ints) if (w && s.contains(QLatin1String(k))) w->setValue(s.value(QLatin1String(k)).toInt());
    const QJsonObject fan = s.value(QStringLiteral("fan")).toObject();
    if (zeroRpm_ && fan.contains(QStringLiteral("zero_rpm"))) zeroRpm_->setChecked(fan.value(QStringLiteral("zero_rpm")).toBool());
    for (auto it = fan_.cbegin(); it != fan_.cend(); ++it) if (fan.contains(it.key())) (*it)->setValue(fan.value(it.key()).toInt());
    setPairs(fanCurve_, fan.value(QStringLiteral("curve")));
}

// ── live readout (only while the tab is on screen) ──────────────────────────

void AmdGpuTab::toggleRecording() {
    if (recording_) {
        stopRecording();
        status(tr("GPU recording saved."), theme::OK);
        return;
    }
    if (!card()) return;
    const Card selected = *card();
    const auto name = QStringLiteral("centurion-amdgpu-%1.csv")
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const auto jsonFilter = tr("JSON Lines files (*.jsonl)");
    QString selectedFilter;
    auto path = QFileDialog::getSaveFileName(this, tr("Record AMD GPU telemetry"),
        QDir::home().filePath(name), tr("CSV files (*.csv)") + QStringLiteral(";;") + jsonFilter, &selectedFilter, QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty()) return;
    if (!isVisible() || !card() || card()->devicePath != selected.devicePath || !sameDevice(selected)) {
        status(tr("The selected GPU changed before recording started."), theme::WARN);
        return;
    }
    const bool json = path.endsWith(QLatin1String(".jsonl"), Qt::CaseInsensitive)
        || (selectedFilter == jsonFilter && QFileInfo(path).suffix().isEmpty());
    if (QFileInfo(path).suffix().isEmpty()) path += json ? QStringLiteral(".jsonl") : QStringLiteral(".csv");
    auto *file = new QFile(path, this);
    if (!file->open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        status(tr("Could not create a new recording file. %1").arg(file->errorString()), theme::DANGER);
        delete file;
        return;
    }
    const QByteArray header = "utc,boottime_ms,pci_slot,pci_id,state,gpu_mhz,vram_mhz,load_pct,voltage_mv,power_w,edge_c,hotspot_c,fan_rpm\n";
    if (!json && (file->write(header) != header.size() || !file->flush())) {
        status(tr("Could not write the recording header. %1").arg(file->errorString()), theme::DANGER);
        delete file;
        return;
    }
    recording_ = file;
    recordingJson_ = json;
    recordButton_->setText(tr("Stop recording"));
    status(tr("Recording GPU telemetry."), theme::OK);
    pollLive();
}

void AmdGpuTab::stopRecording() {
    if (!recording_) return;
    delete recording_;
    recording_ = nullptr;
    recordButton_->setText(tr("Record telemetry…"));
}

void AmdGpuTab::recordSample(const Card &selected, const Live *sample, qint64 bootTime) {
    if (!recording_) return;
    if (!sameDevice(selected)) {
        stopRecording();
        status(tr("Recording stopped because the GPU identity changed."), theme::WARN);
        return;
    }
    const auto number = [](const auto &value) { return value ? QString::number(*value) : QString(); };
    QStringList fields{
        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs),
        bootTime < 0 ? QString() : QString::number(bootTime),
        QFileInfo(selected.devicePath).fileName(), selected.pciId,
        sample ? QStringLiteral("active") : QStringLiteral("inactive"),
    };
    if (sample) {
        fields << number(sample->sclk) << number(sample->mclk) << number(sample->busy)
               << number(sample->vddgfxMv) << number(sample->powerW) << number(sample->edgeC)
               << number(sample->junctionC) << number(sample->fanRpm);
    } else {
        for (int i = 0; i < 8; ++i) fields << QString();
    }
    QByteArray line;
    if (recordingJson_) {
        static const char *const names[]{"gpu_mhz", "vram_mhz", "load_pct", "voltage_mv",
                                         "power_w", "edge_c", "hotspot_c", "fan_rpm"};
        QJsonObject row{{"utc", fields.at(0)}, {"boottime_ms", bootTime < 0 ? QJsonValue() : QJsonValue(bootTime)},
                        {"pci_slot", fields.at(2)}, {"pci_id", fields.at(3)}, {"state", fields.at(4)}};
        for (int i = 0; i < 8; ++i) {
            const auto value = fields.at(5 + i);
            row[QString::fromLatin1(names[i])] = value.isEmpty() ? QJsonValue() : QJsonValue(value.toDouble());
        }
        line = QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n';
    } else {
        line = fields.join(QLatin1Char(',')).toUtf8() + '\n';
    }
    if (recording_->write(line) != line.size() || !recording_->flush()) {
        const QString error = recording_->errorString();
        stopRecording();
        status(tr("GPU recording stopped. %1").arg(error), theme::DANGER);
    }
}

void AmdGpuTab::pollLive() {
    if (!card() || !isVisible()) return;
    // Fail closed for an unidentified card or a discrete GPU without a confirmed active state.
    const Card selected = *card();
    const auto started = bootMs();
    if (!sameDevice(selected) || (!selected.integrated && !runtimeActive(selected))) {
        recordSample(selected, nullptr, started);
        lastLive_ = {}; lastLiveTime_.clear(); lastLiveBootMs_ = -1;
        live_->setText(tr("GPU inactive or identity unavailable"));
        return;
    }
    const Live l = readLive(selected);
    if (!sameDevice(selected) || (!selected.integrated && !runtimeActive(selected))) {
        recordSample(selected, nullptr, started);
        lastLive_ = {}; lastLiveTime_.clear(); lastLiveBootMs_ = -1;
        live_->setText(tr("GPU inactive or identity unavailable")); return;
    }
    recordSample(selected, &l, started);
    lastLive_ = l; lastLiveBootMs_ = started; lastLiveTime_ = QDateTime::currentDateTime().toString(Qt::ISODate);
    QStringList p;
    if (l.sclk) p << QStringLiteral("GPU %1 MHz").arg(*l.sclk);
    if (l.mclk) p << QStringLiteral("MEM %1 MHz").arg(*l.mclk);
    if (l.busy) p << QStringLiteral("load %1 %").arg(*l.busy);
    if (l.vddgfxMv) p << QStringLiteral("%1 mV").arg(*l.vddgfxMv);
    if (l.powerW) p << QStringLiteral("%1 W").arg(*l.powerW, 0, 'f', 1);
    if (l.edgeC) p << QStringLiteral("edge %1 °C").arg(*l.edgeC, 0, 'f', 0);
    if (l.junctionC) p << QStringLiteral("hotspot %1 °C").arg(*l.junctionC, 0, 'f', 0);
    if (l.fanRpm) p << QStringLiteral("fan %1 rpm").arg(*l.fanRpm);
    live_->setText(p.isEmpty() ? QStringLiteral("—") : p.join(QStringLiteral("   ·   ")));
}

void AmdGpuTab::processVram() {
    if (!card()) return;
    if (vramPending_) {
        QMessageBox::information(this, tr("VRAM by process"), tr("A VRAM snapshot is still being read."));
        return;
    }
    const Card selected = *card();
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("amdGpuProcesses"));
    dialog.setWindowTitle(tr("GPU usage by process — %1").arg(selected.label));
    auto *layout = new QVBoxLayout(&dialog);
    auto *summary = new QLabel(tr("Reading a snapshot…"));
    summary->setWordWrap(true);
    layout->addWidget(summary);
    auto *table = new QTableWidget(0, 4);
    table->setHorizontalHeaderLabels({tr("PID"), tr("Process"), tr("Resident VRAM"), tr("Engine usage")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    layout->addWidget(table);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    vramPending_ = true;
    auto snapshot = std::make_shared<std::optional<ProcessSnapshot>>();
    auto *worker = QThread::create([selected, snapshot] { *snapshot = readProcessVram(selected); });
    connect(&dialog, &QDialog::finished, worker, &QThread::requestInterruption);
    connect(worker, &QThread::finished, this, [this] { vramPending_ = false; });
    connect(worker, &QThread::finished, &dialog, [selected, snapshot, summary, table] {
        if (!*snapshot || !sameDevice(selected) || (!selected.integrated && !runtimeActive(selected))) {
            summary->setText(tr("GPU inactive or process information unavailable."));
            return;
        }
        const auto &result = **snapshot;
        const QString scope = tr("Processes readable by your user. Shared buffers and clients may appear under several processes. Engine usage is relative to one engine and can exceed 100%; unavailable counters are not zero.");
        summary->setText(result.partial ? tr("Snapshot incomplete. %1").arg(scope)
            : result.processes.isEmpty() ? tr("No readable processes found for this GPU.") : scope);
        for (const auto &entry : result.processes) {
            const int row = table->rowCount();
            table->insertRow(row);
            table->setItem(row, 0, new QTableWidgetItem(entry.pid));
            table->setItem(row, 1, new QTableWidgetItem(entry.name.isEmpty() ? tr("Unknown") : entry.name));
            const QString memory = entry.residentBytes
                ? tr("%1 MiB").arg(QLocale().toString(double(*entry.residentBytes) / 1048576.0, 'f', 1))
                : tr("Unavailable");
            table->setItem(row, 2, new QTableWidgetItem(memory));
            QStringList engines;
            for (auto it = entry.engineUsage.cbegin(); it != entry.engineUsage.cend(); ++it)
                engines << QStringLiteral("%1: %2%").arg(it.key(), QLocale().toString(it.value(), 'f', 1));
            table->setItem(row, 3, new QTableWidgetItem(engines.isEmpty() ? tr("Unavailable") : engines.join(QStringLiteral(" · "))));
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
    dialog.resize(850, 460);
    dialog.exec();
}

void AmdGpuTab::frequencyOverview() {
    if (!card()) return;
    QDialog dialog(this); dialog.setObjectName(QStringLiteral("amdGpuFrequency")); dialog.setWindowTitle(tr("AMD GPU Frequency Overview")); dialog.resize(680, 480);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(muted(card()->label + QStringLiteral(" · ") + card()->pciId));
    const Card selected = *card();
    const auto now = bootMs();
    const bool fresh = lastLiveBootMs_ >= 0 && now >= lastLiveBootMs_ && now - lastLiveBootMs_ < 2 * refreshrate::ms(refreshrate::Group::Graphics, LIVE_MS)
        && sameDevice(selected) && (selected.integrated || runtimeActive(selected));
    layout->addWidget(muted(lastLiveTime_.isEmpty() ? tr("Current clock sample unavailable (GPU may be asleep).")
        : fresh ? tr("Last clock sample: %1 (snapshot, not live)").arg(lastLiveTime_)
        : tr("Expired clock sample: %1 (excluded from chart)").arg(lastLiveTime_)));
    const bool identity = sameDevice(selected);
    if (!identity) layout->addWidget(muted(tr("Selected device identity changed; reported clock data is unavailable.")));
    auto *scroll = new QScrollArea; scroll->setWidgetResizable(true);
    auto *host = new QWidget; auto *content = new QVBoxLayout(host);
    auto add = [&](const QString &title, const QString &range, const QList<amdgpu::State> &states,
                   std::optional<int> live, QSpinBox *lo, QSpinBox *hi) {
        auto *group = new QGroupBox(title); auto *box = new QVBoxLayout(group);
        QVector<BarChart::Bar> bars;
        auto point = [&](const QString &label, int mhz) { if (mhz >= 0) bars << BarChart::Bar{label, double(mhz), QStringLiteral("%1 MHz").arg(mhz)}; };
        if (const auto reported = snap_.od.range(range); reported && reported->first >= 0 && reported->second >= reported->first) {
            point(tr("Supported minimum"), reported->first); point(tr("Supported maximum"), reported->second);
        } else box->addWidget(muted(tr("Supported range not reported.")));
        if (live) point(tr("Last measured clock"), *live); else box->addWidget(muted(tr("Clock sample unavailable.")));
        for (const auto &state : states) point(tr("Reported OD point %1").arg(state.index), state.mhz);
        if (lo && hi) {
            point(tr("Draft minimum"), lo->value()); point(tr("Draft maximum"), hi->value());
            if (lo->value() > hi->value()) box->addWidget(muted(tr("Invalid draft: minimum exceeds maximum.")));
        }
        if (!bars.isEmpty()) { auto *chart = new BarChart; chart->setBars(bars); box->addWidget(chart); }
        content->addWidget(group);
    };
    if (identity) {
        add(tr("GPU core"), QStringLiteral("SCLK"), snap_.od.sclk, fresh ? lastLive_.sclk : std::nullopt, sclkMin_, sclkMax_);
        add(tr("GPU memory"), QStringLiteral("MCLK"), snap_.od.mclk, fresh ? lastLive_.mclk : std::nullopt, mclkMin_, mclkMax_);
    }
    auto *dpmButton = new QPushButton(tr("Read active-device DPM states…"));
    auto *dpmText = new QLabel; dpmText->setTextFormat(Qt::PlainText); dpmText->setWordWrap(true);
    dpmText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    dpmButton->setEnabled(identity && !dpmPending_);
    if (dpmPending_) dpmText->setText(tr("Previous DPM read is still running; reopen after it finishes."));
    content->addWidget(dpmButton); content->addWidget(dpmText);
    connect(dpmButton, &QPushButton::clicked, &dialog, [this, selected, dpmText, dpmButton, &dialog] {
        if (dpmPending_) return;
        dpmPending_ = true; dpmButton->setEnabled(false);
        dpmText->setText(tr("Reading DPM states…"));
        struct Capture {
            std::optional<std::vector<topologyfields::Dpm>> core, memory;
            qint64 captured = -1;
            QString utc, perfMode;
            QByteArray profileTable;
            bool valid = false;
        };
        auto result = std::make_shared<Capture>();
        auto expired = std::make_shared<bool>(false); // GUI thread only
        const auto started = bootMs();
        auto *worker = QThread::create([selected, result] {
            if (runtimeActive(selected)) {
                const QString modePath = selected.dev + QStringLiteral("/power_dpm_force_performance_level");
                const auto before = pp::readText(modePath);
                if (before && !before->isEmpty() && runtimeActive(selected)) {
                    result->core = readDpm(selected, false);
                    result->memory = readDpm(selected, true);
                    if (runtimeActive(selected)) {
                        const auto raw = readFile(selected.dev + QStringLiteral("/pp_power_profile_mode"));
                        if (raw.size() < 65536 && runtimeActive(selected)) result->profileTable = raw;
                    }
                    const auto after = runtimeActive(selected) ? pp::readText(modePath) : std::nullopt;
                    result->valid = after == before && runtimeActive(selected);
                    result->perfMode = *before;
                }
            }
            result->captured = bootMs();
            result->utc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        });
        connect(worker, &QThread::finished, this, [this] { dpmPending_ = false; });
        connect(worker, &QThread::finished, &dialog, [this, selected, result, expired, started, dpmText, dpmButton] {
            dpmButton->setEnabled(true);
            const auto now = bootMs();
            if (*expired || started < 0 || result->captured < started || now < result->captured || now - started >= 5000) {
                *expired = true; dpmText->setText(tr("DPM read expired; late result discarded.")); return;
            }
            // Stop the pending deadline even on an unavailable result.
            *expired = true;
            const auto *current = card();
            if (!result->valid || !current || current->name != selected.name || current->devicePath != selected.devicePath ||
                current->incarnation != selected.incarnation || !sameDevice(selected)) {
                dpmText->setText(tr("GPU inactive, identity unavailable or performance mode changed/unreadable")); return;
            }
            QStringList lines;
            lines << tr("Performance mode: %1").arg(result->perfMode);
            lines << tr("Read-only: the active marker is instantaneous, not the enabled-state mask. The previous mask cannot be restored from this snapshot.");
            for (bool memory : {false, true}) {
                lines << (memory ? tr("Memory DPM states") : tr("Core DPM states"));
                const auto &states = memory ? result->memory : result->core;
                if (!states) { lines << tr("Unavailable, inactive or unrecognized DPM format."); continue; }
                for (const auto &state : *states) lines << tr("State %1: %2 MHz %3").arg(state.index).arg(state.mhz)
                    .arg(state.active ? tr("(driver-marked active at capture)") : QString());
                if (std::none_of(states->cbegin(), states->cend(), [](const auto &s) { return s.active; }))
                    lines << tr("No active state marked by the driver.");
            }
            lines << tr("Driver power profile table (raw, read-only):");
            lines << (result->profileTable.isEmpty() ? tr("Unavailable") : QString::fromUtf8(result->profileTable));
            lines << tr("CUSTOM parameters are not decoded or writable; a model-specific layout and recoverable previous values are required.");
            lines << tr("Snapshot time: %1").arg(result->utc);
            dpmText->setText(lines.join(QLatin1Char('\n')));
        });
        // A blocked sysfs read cannot be forcibly interrupted safely. Keep the
        // worker slot occupied until it really returns, but expire its GUI result.
        QTimer::singleShot(5000, &dialog, [expired, dpmText] {
            if (*expired) return;
            *expired = true; dpmText->setText(tr("DPM read timed out; waiting for the read worker to return."));
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
    });
    content->addWidget(muted(tr("Read-only snapshot. Reported overdrive points are not necessarily active DPM states. No settings are applied.")));
    content->addStretch(); scroll->setWidget(host); layout->addWidget(scroll, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject); layout->addWidget(buttons); dialog.exec();
}

// ── apply / trial / reset ───────────────────────────────────────────────────

static QJsonObject gpuRequest(const Card &card, const QString &op) {
    return {{"op", op}, {"card", card.name}, {"device_path", card.devicePath},
            {"incarnation", card.incarnation}, {"pci_id", card.pciId}};
}

static QStringList rollbackDetails(const QJsonArray &fields) {
    QStringList details;
    for (const auto &entry : fields) {
        const auto field = entry.toObject();
        const auto state = field.value(QStringLiteral("state")).toString();
        if (state == QLatin1String("previous")) continue;
        const auto name = field.value(QStringLiteral("field")).toString();
        const auto detail = field.value(QStringLiteral("detail")).toString();
        if (state == QLatin1String("driver_default"))
            details << AmdGpuTab::tr("%1 returned to the driver default").arg(name);
        else if (state == QLatin1String("managed"))
            details << AmdGpuTab::tr("Optimizations still manages the performance level (%1)").arg(detail);
        else
            details << AmdGpuTab::tr("%1 could not be verified (%2)").arg(name, detail);
    }
    return details;
}

void AmdGpuTab::setBusy(bool b) {
    busy_ = b;
    operations::notifyChanged();
    const bool ppdChange = ppdChanging_ || ppdExpected_.has_value();
    const bool editing = !b && !ppdChange && unlock::Manager::instance().unlocked();
    const bool trial = !trialId_.isEmpty();
    applyBtn_->setEnabled(editing && !trial);
    uvBtn_->setEnabled(editing);
    presetCombo_->setEnabled(editing && !trial);
    if (form_) form_->setEnabled(editing && !trial);
    resetBtn_->setEnabled(!b && (!trial || trialRecovery_) && !ppdChange);
    cardCombo_->setEnabled(!b && !trial);
    updatePpdButton();
}

void AmdGpuTab::status(const QString &msg, const char *color) {
    theme::setLiveSheet(status_, [color] { return color ? QString::fromLatin1(color) : QString(); });
    status_->setText(msg);
}

void AmdGpuTab::applySceneProfile(const QString &name, SceneCallback done) {
    if (!unlock::Manager::instance().unlocked() || operationActive() || !card() || !savedProfileNames().contains(name)) {
        done(false, tr("AMD GPU locked, busy or profile unavailable"));
        return;
    }
    const auto doc = QJsonDocument::fromJson(readFile(profilesDir() + '/' + name + ".json")).object();
    const auto settings = doc.value("settings").toObject();
    if (settings.isEmpty() || doc.value("pci_id").toString() != card()->pciId ||
        doc.value("pci_slot").toString() != QFileInfo(card()->devicePath).fileName()) {
        done(false, tr("Invalid profile or different PCI device"));
        return;
    }
    sceneCallback_ = std::move(done);
    apply(settings);
}

void AmdGpuTab::completeScene(bool ok, const QString &detail) {
    if (!sceneCallback_) return;
    auto callback = std::move(sceneCallback_);
    sceneCallback_ = {};
    QTimer::singleShot(0, this, [callback, ok, detail] { callback(ok, detail); });
}

void AmdGpuTab::apply(const QJsonObject &settings) {
    if (busy_ || ppdChanging_ || ppdExpected_ || !card() || !trialId_.isEmpty()) return;
    const Card selected = *card();
    setBusy(true);
    status(tr("Applying…"));
    auto req = gpuRequest(selected, QStringLiteral("apply"));
    req[QStringLiteral("settings")] = settings;
    privileged::run(privileged::helperPath(HELPER), req, this, [this, selected](const privileged::Result &r) {
        if (sameDevice(selected)) {
            snap_ = read(selected);
            fill(settingsOf(snap_));
        }
        if (!r.ok()) {
            setBusy(false);
            completeScene(false, r.message());
            const auto details = rollbackDetails(r.json.value(QStringLiteral("restored")).toArray());
            status(details.isEmpty() ? r.message() : r.message() + QStringLiteral(" · ") + details.join(QStringLiteral(" · ")),
                   theme::DANGER);
            return;
        }
        if (r.json.value(QStringLiteral("no_changes")).toBool()) {
            completeScene(true, tr("Already active"));
            setBusy(false);
            QStringList details;
            for (const auto &line : r.json.value(QStringLiteral("applied")).toArray())
                details << line.toString();
            status(details.isEmpty() ? tr("The requested settings are already active.")
                                     : details.join(QStringLiteral(" · ")),
                   details.isEmpty() ? theme::OK : theme::WARN);
            return;
        }
        const QString id = r.json.value(QStringLiteral("trial")).toString();
        const qint64 deadline = r.json.value(QStringLiteral("deadline_ms")).toInteger(-1);
        if (id.isEmpty() || deadline < 0) {
            setBusy(false);
            completeScene(false, tr("Missing trial deadline"));
            status(tr("The helper did not return an AMD GPU trial deadline."), theme::DANGER);
            return;
        }
        trialId_ = id;
        trialDeadlineMs_ = deadline;
        setBusy(false);
        QStringList done;
        for (const QJsonValue &v : r.json.value(QStringLiteral("applied")).toArray()) done << v.toString();
        status(QStringLiteral("✓ ") + done.join(QStringLiteral(" · ")), theme::OK);
        trialBar_->show();
        trialTimer_->start();
        updateTrialCountdown();
    });
}

bool AmdGpuTab::operationActive() const {
    return busy_ || ppdChanging_ || ppdExpected_.has_value() || !trialId_.isEmpty();
}

void AmdGpuTab::updateTrialCountdown() {
    const qint64 now = bootMs();
    if (now < 0) {
        trialLabel_->setText(tr("Testing new settings. The helper will revert them when the trial expires."));
        return;
    }
    const qint64 remaining = trialDeadlineMs_ - now;
    if (remaining <= 0) {
        endTrial(false);
        return;
    }
    trialLabel_->setText(tr("Testing new settings — reverting in %1 s unless you keep them.")
                         .arg((remaining + 999) / 1000));
}

void AmdGpuTab::endTrial(bool keep, bool nextStep, bool resume) {
    if (busy_ || trialId_.isEmpty() || !card()) return;
    const Card selected = *card();
    setBusy(true);
    trialBar_->setEnabled(false);
    auto req = gpuRequest(selected, keep ? QStringLiteral("keep") : QStringLiteral("revert"));
    req[QStringLiteral("trial")] = trialId_;
    if (keep && resume && !nextStep) req[QStringLiteral("resume")] = true;
    privileged::run(privileged::helperPath(HELPER), req, this, [this, selected, keep, nextStep](const privileged::Result &r) {
        trialBar_->setEnabled(true);
        const auto fields = r.json.value(QStringLiteral("restored"));
        if (!r.ok() && !fields.isArray() && bootMs() < trialDeadlineMs_) {
            setBusy(false);
            status(tr("%1. The helper will revert the trial if it expires.").arg(r.message()), theme::WARN);
            return;
        }
        if (r.json.value(QStringLiteral("recovery_pending")).toBool()) {
            // The helper keeps the trial and its backup: Revert retries the failed fields, Reset to stock gives up.
            trialTimer_->stop();
            completeScene(false, tr("AMD GPU recovery pending"));
            trialRecovery_ = true;
            trialLabel_->setText(tr("Some previous GPU settings could not be restored. Revert again, or reset the card to stock."));
            setBusy(false);
            const auto details = rollbackDetails(fields.toArray());
            status(details.isEmpty() ? r.message() : r.message() + QStringLiteral(" · ") + details.join(QStringLiteral(" · ")),
                   theme::DANGER);
            return;
        }

        trialTimer_->stop();
        completeScene(r.ok() && keep, !r.ok() ? r.message() : keep ? tr("Trial kept") : tr("Trial reverted"));
        trialBar_->hide();
        trialId_.clear();
        trialDeadlineMs_ = -1;
        trialRecovery_ = false;
        setBusy(false);
        if (sameDevice(selected)) {
            snap_ = read(selected);
            fill(settingsOf(snap_));
            if (r.ok() && !keep) profileCombo_->setCurrentIndex(-1);
        }
        const auto details = rollbackDetails(fields.toArray());
        if (!r.ok()) {
            status(details.isEmpty() ? r.message() : r.message() + QStringLiteral(" · ") + details.join(QStringLiteral(" · ")),
                   theme::DANGER);
            return;
        }
        if (!keep) {
            status(details.isEmpty() ? tr("Previous GPU settings restored and read back.")
                                    : details.join(QStringLiteral(" · ")),
                   details.isEmpty() ? theme::OK : theme::WARN);
            return;
        }

        const QJsonObject kept = settingsOf(snap_);
        QString summary;
        if (kept.contains(QStringLiteral("voltage_offset"))) summary = QStringLiteral("%1 mV").arg(kept.value(QStringLiteral("voltage_offset")).toInt());
        if (kept.contains(QStringLiteral("sclk_max"))) summary += QStringLiteral("%1max %2 MHz").arg(summary.isEmpty() ? "" : ", ").arg(kept.value(QStringLiteral("sclk_max")).toInt());
        if (kept.contains(QStringLiteral("power_cap_w"))) summary += QStringLiteral("%1%2 W").arg(summary.isEmpty() ? "" : ", ").arg(kept.value(QStringLiteral("power_cap_w")).toInt());
        QSettings(storePath(), QSettings::IniFormat).setValue(QStringLiteral("amdgpu/stable/") + selected.pciId, summary);
        stableLabel_->setText(tr("Last kept: %1").arg(summary));
        status(r.json.value(QStringLiteral("resume_approved")).toBool()
            ? tr("Kept. Eligible for safe resume reapplication this boot.")
            : tr("Kept. Automatic resume reapplication is not enabled for this trial."), theme::OK);
        if (nextStep) undervoltStep();
    });
}

void AmdGpuTab::resetCard() {
    if (busy_ || ppdChanging_ || ppdExpected_ || !card() || (!trialId_.isEmpty() && !trialRecovery_)) return;
    const Card selected = *card();
    setBusy(true);
    privileged::run(privileged::helperPath(HELPER), gpuRequest(selected, QStringLiteral("reset")), this,
                    [this, selected](const privileged::Result &r) {
        if (r.ok() && trialRecovery_) {
            // Back to stock ended the incomplete rollback.
            trialBar_->hide();
            trialId_.clear();
            trialDeadlineMs_ = -1;
            trialRecovery_ = false;
        }
        setBusy(false);
        if (!r.ok()) { status(r.message(), theme::DANGER); return; }
        if (!sameDevice(selected)) { status(tr("AMD GPU identity changed."), theme::WARN); return; }
        snap_ = read(selected);
        fill(settingsOf(snap_));
        profileCombo_->setCurrentIndex(-1);
        // Fresh stock reference for the presets.
        QSettings(storePath(), QSettings::IniFormat).setValue(QStringLiteral("amdgpu/stock/") + selected.pciId + '/' + selected.name,
                             QString::fromUtf8(QJsonDocument(settingsOf(snap_)).toJson(QJsonDocument::Compact)));
        status(tr("Back to stock"), theme::OK);
    });
}

void AmdGpuTab::undervoltStep() {
    if (!voltOffset_ || busy_ || ppdChanging_ || ppdExpected_) return;
    if (voltOffset_->value() - UV_STEP_MV < voltOffset_->minimum()) {
        status(tr("Already at the driver's lowest offset."), theme::WARN);
        return;
    }
    // The next trial starts only after the helper has kept this one.
    if (!trialId_.isEmpty()) {
        endTrial(true, true);
        return;
    }
    voltOffset_->setValue(voltOffset_->value() - UV_STEP_MV);
    apply(collect());
}

void AmdGpuTab::applyPreset(int which) {
    const QString raw = QSettings(storePath(), QSettings::IniFormat).value(QStringLiteral("amdgpu/stock/") + card()->pciId + '/' + card()->name).toString();
    QJsonObject s = QJsonDocument::fromJson(raw.toUtf8()).object();
    if (s.isEmpty()) s = settingsOf(snap_);
    s[QStringLiteral("perf_level")] = QStringLiteral("auto");
    for (const Profile &p : snap_.profiles)
        if (p.name == QLatin1String(which == 3 ? "3D_FULL_SCREEN" : "BOOTUP_DEFAULT")) s[QStringLiteral("profile")] = p.index;
    if (which == 2) {  // Efficiency
        if (snap_.capDefaultW && snap_.capMinW) s[QStringLiteral("power_cap_w")] = std::max(*snap_.capMinW, std::round(*snap_.capDefaultW * 0.85));
        if (s.contains(QStringLiteral("sclk_max"))) s[QStringLiteral("sclk_max")] = int(s.value(QStringLiteral("sclk_max")).toInt() * 0.9);
        if (s.contains(QStringLiteral("voltage_offset"))) s[QStringLiteral("voltage_offset")] = std::min(s.value(QStringLiteral("voltage_offset")).toInt(), -30);
    } else if (which == 3 && snap_.capMaxW) {  // Performance
        s[QStringLiteral("power_cap_w")] = std::floor(*snap_.capMaxW);
    }
    fill(s);
    status(tr("Preset loaded into the form — review it, then Apply."));
}

// ── profiles ────────────────────────────────────────────────────────────────

QStringList AmdGpuTab::savedProfileNames() const {
    QStringList out;
    for (const QString &f : QDir(profilesDir()).entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) out << f.chopped(5);
    return out;
}

void AmdGpuTab::reloadProfiles() {
    profileCombo_->clear();
    for (const QString &name : savedProfileNames()) profileCombo_->addItem(presetstorage::label(name), name);
    profileCombo_->setCurrentIndex(-1);  // the first one is not loaded just because it is in the list
}

void AmdGpuTab::saveProfile() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    if (!card()) return;
    const QString devicePath = card()->devicePath;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save profile"), tr("Name:"), QLineEdit::Normal,
                                               profileCombo_->currentData().toString(), &ok).trimmed();
    static const QRegularExpression valid(QStringLiteral("^[\\w .-]{1,40}\\z"));
    if (!ok || name.isEmpty()) return;
    if (!valid.match(name).hasMatch() || name.startsWith('.')) { status(tr("✗ Use letters, digits, space, . _ -"), theme::DANGER); return; }
    if (QFile::exists(profilesDir() + '/' + name + QStringLiteral(".json"))
        && QMessageBox::question(this, tr("Overwrite Profile"), tr("Profile '%1' already exists. Overwrite?").arg(name),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!unlock::Manager::instance().canWrite(session) || !card() || card()->devicePath != devicePath) return;
    QSaveFile f(profilesDir() + '/' + name + QStringLiteral(".json"));
    const QJsonObject doc{{"pci_id", card()->pciId},
                          {"pci_slot", QFileInfo(card()->devicePath).fileName()},
                          {"settings", collect()}};
    const QByteArray bytes = QJsonDocument(doc).toJson();
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
        status(QStringLiteral("✗ Could not write ") + f.fileName(), theme::DANGER);
        return;
    }
    reloadProfiles();
    if (const int index = profileCombo_->findData(name); index >= 0) profileCombo_->setCurrentIndex(index);
    status(tr("✓ Saved \"%1\"").arg(name), theme::OK);
}

void AmdGpuTab::loadProfile() {
    const QString name = profileCombo_->currentData().toString();
    if (name.isEmpty() || !card()) return;
    const QJsonObject doc = QJsonDocument::fromJson(readFile(profilesDir() + '/' + name + QStringLiteral(".json"))).object();
    const QString savedId = doc.value(QStringLiteral("pci_id")).toString();
    const QString savedSlot = doc.value(QStringLiteral("pci_slot")).toString();
    const QString slot = QFileInfo(card()->devicePath).fileName();
    if (savedId != card()->pciId || (!savedSlot.isEmpty() && savedSlot != slot)) {
        const QString source = savedSlot.isEmpty() ? savedId : savedId + QStringLiteral(" · ") + savedSlot;
        const QString target = card()->pciId + QStringLiteral(" · ") + slot;
        if (QMessageBox::question(this, tr("Different GPU"),
                tr("\"%1\" was saved for GPU %2. The selected GPU is %3. Load this profile?")
                    .arg(name, source, target)) != QMessageBox::Yes)
            return;
    }
    fill(doc.value(QStringLiteral("settings")).toObject());
    status(tr("Loaded \"%1\" into the form — Apply to use it.").arg(name));
}

void AmdGpuTab::deleteProfile() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    const QString name = profileCombo_->currentData().toString();
    if (name.isEmpty() || QMessageBox::question(this, tr("Delete profile"), tr("Delete \"%1\"?").arg(name)) != QMessageBox::Yes) return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    QFile::remove(profilesDir() + '/' + name + QStringLiteral(".json"));
    reloadProfiles();
}
