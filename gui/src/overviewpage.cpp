#include "overviewpage.h"
#include "onscreen.h"
#include "glyphs.h"

#include "advanceddiagnostics.h"
#include "areaicon.h"
#include "batterypage.h"
#include "healthcenter.h"
#include "monitorstatus.h"
#include "perfprobe.h"
#include "dgpupage.h"
#include "healthboard.h"
#include "homeparts.h"
#include "pageparts.h"
#include "reportpreview.h"
#include "sysinfo.h"
#include "telemetryservice.h"
#include "theme.h"
#include "userhelper.h"

#include <QAction>
#include <QComboBox>
#include <QMenu>
#include <QSet>
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QEvent>
#include <QFont>
#include <algorithm>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QStyle>
#include <QHash>
#include <QTreeView>
#include <QTreeWidget>
#include <QPointer>
#include <QPromise>
#include <QThreadPool>
#include <QVBoxLayout>

#include <memory>
#include <optional>
#include <utility>

static bool overviewGpuPresent() {
#ifdef CENTURION_HOME_TEST
    extern std::function<bool()> testOverviewGpu;
    return testOverviewGpu();
#else
    return DgpuPage::present();
#endif
}

static void runOverview(const QJsonObject &req, QObject *context, userhelper::Callback reply) {
#ifdef CENTURION_HOME_TEST
    Q_UNUSED(context);
    extern std::function<void(QJsonObject, userhelper::Callback)> testOverviewHelper;
    testOverviewHelper(req, std::move(reply));
#else
    userhelper::run(req, context, std::move(reply));
#endif
}

namespace {

// The levels of overview.rs.
enum { kNoData = -1, kOk = 0, kWatch = 1, kAttention = 2 };
constexpr int DEBOUNCE_MS = 3000;  // a burst of kernel faults is one refresh

struct OverviewInputs {
    QJsonObject request;
    QString coverage;
    QList<healthcenter::Coverage::Row> checks;
};

QSettings guiSettings() {
    return QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"), QSettings::IniFormat);
}

QString reviewKey(const QString &id) {
    return QStringLiteral("health/overview_reviewed/") + id;
}

qint64 uncleanReviewTime(const QJsonObject &card) {
    const qint64 start = card.value(QStringLiteral("newest")).toInteger();
    return start > 0 && start <= QDateTime::currentSecsSinceEpoch() ? start : 0;
}

QByteArray reviewEvidence(QJsonObject card) {
    const QString id = card.value(QStringLiteral("id")).toString();
    if (id == QLatin1String("kernel") && card.value(QStringLiteral("newest")).toInteger() > 0) {
        // The counts can decrease as old events age out of the rolling windows.
        return QByteArray::number(card.value(QStringLiteral("newest")).toInteger());
    }
    // These values drift while the same day's usage or the same backup is displayed.
    if (id == QLatin1String("dgpu")) {
        card.remove(QStringLiteral("awake_pct"));
        card.remove(QStringLiteral("hours"));
    } else if (id == QLatin1String("backup") && card.contains(QStringLiteral("backup_at"))) {
        card.remove(QStringLiteral("age_days"));
    } else if (id == QLatin1String("disk") && card.contains(QStringLiteral("media_errors"))) {
        card.remove(QStringLiteral("date"));  // a new daily sample with the same wear and errors is no news
    }
    return QJsonDocument(card).toJson(QJsonDocument::Compact);
}

/// Whether the review saved for this card still covers what it says now. Readings that move a little every day
/// (battery health, drain while asleep) reopen it only when they got worse by more than their usual spread.
bool stillReviewed(const QByteArray &saved, const QJsonObject &card) {
    if (saved.isEmpty()) return false;
    if (saved == reviewEvidence(card)) return true;
    const QJsonObject then = QJsonDocument::fromJson(saved).object();
    const auto same = [&](const char *key) { return then.value(QLatin1String(key)) == card.value(QLatin1String(key)); };
    const auto both = [&](const char *key) { return then.value(QLatin1String(key)).isDouble() && card.value(QLatin1String(key)).isDouble(); };
    if (then.isEmpty() || !same("id") || !same("level")) return false;
    const QString id = card.value(QStringLiteral("id")).toString();
    if (id == QLatin1String("battery"))
        return both("health") && card.value(QStringLiteral("health")).toDouble() > then.value(QStringLiteral("health")).toDouble() - 1.0;
    if (id == QLatin1String("sleep") && card.contains(QStringLiteral("error_at"))) {
        if (!same("error_at")) return false;  // another sleep ended with a dGPU error
        return !card.value(QStringLiteral("per_hour")).isDouble()
            || (both("per_hour") && card.value(QStringLiteral("per_hour")).toDouble() < then.value(QStringLiteral("per_hour")).toDouble() + 0.5);
    }
    return false;
}

const char *levelColor(int level) {
    if (level == kAttention) return theme::DANGER;
    if (level == kWatch) return theme::WARN;
    if (level == kOk) return theme::OK;
    return theme::MUTED;
}

} // namespace

OverviewPage::OverviewPage(QWidget *parent, QWidget *navigation) : QWidget(parent), navigation_(navigation) {
    const bool studio = theme::experimentalEnabled();
    // One scroll surface keeps both the actions and the findings reachable at large font sizes.
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    scroll_ = new QScrollArea;
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    root->addWidget(scroll_, 1);
    auto *content = new QWidget;
    auto *outer = new QVBoxLayout(content);
    outer->setAlignment(Qt::AlignTop);
    outer->setContentsMargins(8, 6, 8, 6);
    outer->setSpacing(6);

    // Prominent health verdict: explicitly describes logged/checked areas only,
    // not a guarantee that every physical component has been tested.
    auto *hero = new QFrame;
    hero->setObjectName(QStringLiteral("healthHero"));
    theme::setLiveSheet(hero, [] {
        return QStringLiteral("QFrame#healthHero{background:%1;border:1px solid %2;border-radius:10px}"
                              "QFrame#healthHero QLabel{border:none;background:transparent}")
            .arg(theme::BG1, theme::BORDER);
    });
    auto *heroLayout = new QVBoxLayout(hero);
    heroLayout->setContentsMargins(18, 15, 18, 15);
    heroLayout->setSpacing(7);
    summary_ = new QLabel;
    summary_->setWordWrap(true);
    QFont titleFont = summary_->font();
    titleFont.setPointSize(titleFont.pointSize() + 5);
    titleFont.setBold(true);
    summary_->setFont(titleFont);
    if (studio) summary_->setProperty("role", "hero");
    theme::bindPresentation(summary_, [this] {
        summary_->setStyleSheet(QStringLiteral("color:%1").arg(stale_ ? theme::WARN : levelColor(worst_)));
    });
    auto *headline = new QHBoxLayout;
    headline->addWidget(summary_, 1);
    refreshButton_ = new QPushButton(tr("Check now"));
    glyphs::button(refreshButton_, "sync");
    connect(refreshButton_, &QPushButton::clicked, this, &OverviewPage::refresh);
    headline->addWidget(refreshButton_);
    heroLayout->addLayout(headline);
    counts_ = new QLabel;
    counts_->setWordWrap(true);
    counts_->setProperty("tone", "dim");
    heroLayout->addWidget(counts_);
    status_ = new QLabel;
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    status_->setProperty("tone", "muted");
    heroLayout->addWidget(status_);
    if (studio)
        sensorStatus_ = new healthboard::TemperatureLabel(tr("Current CPU temperature: %1 °C").arg(QStringLiteral("888.8")),
                                                          tr("Current CPU temperature: unavailable"));
    else
        sensorStatus_ = new QLabel;
    sensorStatus_->setTextFormat(Qt::PlainText); sensorStatus_->setWordWrap(true); sensorStatus_->setProperty("tone", "muted");

    coverage_ = new QLabel;
    coverage_->setTextFormat(Qt::PlainText);
    coverage_->setWordWrap(true);
    coverage_->setProperty("tone", "muted");

    sensorTimer_ = new QTimer(this);
    sensorTimer_->setInterval(1000);
    pause_ = new onscreen::PollPause(this, [this] { sensorTimer_->stop(); }, [this] { if (isVisible()) sensorTimer_->start(); });
    connect(sensorTimer_, &QTimer::timeout, this, [this] {
        if (!isVisible()) { sensorStatus_->clear(); return; }
        if (pause_->skip()) return;
        // Keep only still-fresh evidence visible while the shared flight runs;
        // do not flash unavailable on every timer tick before its reply arrives.
        if (!lastCpuReading_ || !lastCpuReading_->fresh()) {
            lastCpuReading_.reset();
            sensorStatus_->setText(tr("Current CPU temperature: unavailable"));
        }
        if (sensorPending_) return;
        sensorPending_ = true;
        using M = sysinfo::PresentationMetric;
        TelemetryService::instance().request({M::CpuTemp},sensorContext_.get(),[this](TelemetryService::Results results) {
            sensorPending_ = false;
            if (!isVisible()) return;
            const auto r = results.value(int(M::CpuTemp));
            const auto value = r.freshCpuTempC();
            if (value) {
                lastCpuReading_ = r;
                sensorStatus_->setText(tr("Current CPU temperature: %1 °C").arg(value.value(),0,'f',1));
                const auto left = r.captured + r.ttl - sysinfo::presentationClock();
                // Expire the display independently of the next acquisition.
                QTimer::singleShot(int(std::clamp<qint64>(left.count() + 1, 1, 30000)), sensorContext_.get(), [this] {
                    if (isVisible() && lastCpuReading_ && !lastCpuReading_->fresh()) {
                        lastCpuReading_.reset();
                        sensorStatus_->setText(tr("Current CPU temperature: unavailable"));
                    }
                });
            } else if (!lastCpuReading_ || !lastCpuReading_->fresh()) {
                lastCpuReading_.reset();
                sensorStatus_->setText(tr("Current CPU temperature: unavailable"));
            }
        });
    });

    auto *actions = new QHBoxLayout;
    auto *details = new QToolButton;
    details->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    details->setText(tr("Check details"));
    details->setArrowType(Qt::RightArrow);
    details->setCheckable(true);
    details->setAutoRaise(true);
    auto *extra = new QWidget;
    auto *more = new QVBoxLayout(extra);
    more->setContentsMargins(0, 0, 0, 0);
    more->addWidget(sensorStatus_);
    more->addWidget(coverage_);
    extra->hide();
    connect(details, &QToolButton::toggled, extra, [extra, details](bool open) {
        extra->setVisible(open);
        details->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    });
    outer->addWidget(hero);

    // Keep every guided check accessible without pushing findings below the fold.
    auto *triageButton = new QPushButton(tr("Diagnose a symptom…"));
    glyphs::button(triageButton, "lens");
    auto *menu = new QMenu(triageButton);
    menu->setToolTipsVisible(true);
    for (const auto &c : advanceddiagnostics::triageCategories()) {
        auto *action = menu->addAction(QCoreApplication::translate("advanceddiagnostics", c.shortLabel));
        action->setToolTip(QCoreApplication::translate("advanceddiagnostics", c.label));
        if (theme::experimentalEnabled()) {
            static constexpr const char *pictures[] = {"card", "cores", "bug", "disk", "wifi", "moon", "usb"};  // triageCategories()
            action->setIcon(glyphs::icon(QString::fromLatin1(pictures[std::min<int>(menu->actions().size() - 1, 6)])));
        }
        connect(action, &QAction::triggered, this, [this, key = c.key] { Q_EMIT triage(key); });
    }
    triageButton->setMenu(menu);
    triageButton->setToolTip(tr("Nothing is changed and a sleeping dGPU is not woken."));

    actions->addWidget(triageButton);
    actions->addStretch();
    actions->addWidget(details);
    heroLayout->addLayout(actions);
    heroLayout->addWidget(extra);
    triage_ = triageButton;

    auto *recommend = advice_ = new QFrame;
    recommend->hide();
    recommend->setObjectName(QStringLiteral("healthAdvice"));
    theme::setLiveSheet(recommend, [] {
        return QStringLiteral("QFrame#healthAdvice{background:%1;border-left:3px solid %2;border-radius:6px}"
                              "QFrame#healthAdvice QLabel{background:transparent;border:none}")
            .arg(theme::BG2, theme::WARN);
    });
    auto *adviceLayout = new QHBoxLayout(recommend);
    adviceLayout->setContentsMargins(14, 11, 14, 11);
    recommendation_ = new QLabel;
    recommendation_->setWordWrap(true);
    recommendation_->setTextFormat(Qt::PlainText);
    adviceLayout->addWidget(recommendation_, 1);
    recommendButton_ = new QPushButton(tr("Inspect"));
    glyphs::button(recommendButton_, "lens");
    connect(recommendButton_, &QPushButton::clicked, this, [this] {
        if (!recommendedTarget_.isEmpty()) Q_EMIT openPage(recommendedTarget_);
    });
    adviceLayout->addWidget(recommendButton_);
    outer->addWidget(recommend);

    auto *row = new QHBoxLayout;
    areaFilter_ = studio ? new homeparts::SegmentCombo : new QComboBox;
    areaFilter_->setObjectName(QStringLiteral("healthAreaFilter"));
    areaFilter_->addItems({tr("All areas"), tr("Needs review"), tr("Not checked"), tr("Reviewed")});
    glyphs::items(areaFilter_, {"list", "notice", "off", "ok"});
    connect(areaFilter_, &QComboBox::currentIndexChanged, this, [this] { rebuildCards(shown_); });
    auto *areas = new QLabel(tr("Health by area"));
    auto sectionFont = areas->font();
    sectionFont.setBold(true);
    areas->setFont(sectionFont);
    areas->setProperty("role", "heading");
    row->addWidget(areas);
    row->addStretch();
    row->addWidget(areaFilter_);
    outer->addLayout(row);
    empty_ = new QLabel(tr("No areas match this filter."));
    empty_->hide();
    outer->addWidget(empty_);
    grid_ = new QGridLayout;
    grid_->setSpacing(8);
    outer->addLayout(grid_);
    scroll_->setWidget(content);
    // Experimental hangs its own content in (buildStudio).
    // The viewport receives its final size after the page's own resize,
    // and can resize independently when a scrollbar appears or disappears.
    scroll_->viewport()->installEventFilter(this);
    content->installEventFilter(this);

    auto *bottom = new QHBoxLayout;
    auto *hint = new QLabel(tr("Results reflect available logs and measurements, not a complete hardware test. "
                               "Details remain available for troubleshooting."));
    hint->setWordWrap(true);
    hint->setProperty("tone", "muted");
    more->addWidget(hint);
    auto *bTools = new QPushButton(tr("Browse System Tools"));
    glyphs::button(bTools, "wrench");
    bTools->setToolTip(tr("Open the searchable tool directory without running any diagnostic."));
    connect(bTools, &QPushButton::clicked, this, [this] { Q_EMIT openPage(QStringLiteral("tools")); });
    bottom->addWidget(bTools);
    auto *bReport = new QPushButton(tr("Diagnostic report…"));
    glyphs::button(bReport, "note");
    connect(bReport, &QPushButton::clicked, this, &OverviewPage::report);
    bottom->addWidget(bReport);
    bottom->addStretch();
    more->addLayout(bottom);
    if (studio) {
        hint_ = hint;
        tools_ = bTools;
        report_ = bReport;
        scroll_->takeWidget();
        buildStudio(root);
        delete content;  // the empty frames of the Classic column; every control has moved
    }

    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(DEBOUNCE_MS);
    connect(debounce_, &QTimer::timeout, this, &OverviewPage::refresh);
    summary_->setText(tr("Checking system indicators…"));
    counts_->setText(tr("Results will appear when the first check completes."));
}

OverviewPage::~OverviewPage() {
    if (discovery_) discovery_->cancel();
}

void OverviewPage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    scheduleCardLayout();
    if (!sensorContext_) sensorContext_ = std::make_unique<QObject>();
    sensorTimer_->start();
    refresh();
}

void OverviewPage::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    sensorTimer_->stop();
    sensorContext_.reset();
    sensorPending_ = false;
    lastCpuReading_.reset();
    sensorStatus_->clear();
    // A visible check belongs to this visit. Requests made while hidden
    // still refresh the tray and Home badge.
    if (busy_ && foregroundRefresh_) {
        ++requestedRefresh_;
        if (discovery_) discovery_->cancel();
        else if (helperContext_) finishRefresh();
    }
}

void OverviewPage::scheduleRefresh() { if (!debounce_->isActive()) debounce_->start(); }

bool OverviewPage::eventFilter(QObject *watched, QEvent *event) {
    if (scroll_ && ((watched == scroll_->viewport() &&
                     (event->type() == QEvent::Resize || event->type() == QEvent::Show)) ||
                    (watched == scroll_->widget() && event->type() == QEvent::LayoutRequest)))
        event->type() == QEvent::Resize && isVisible() ? layoutCards() : scheduleCardLayout();
    return QWidget::eventFilter(watched, event);
}

void OverviewPage::scheduleCardLayout() {
    if (cardLayoutPending_ || !isVisible()) return;
    cardLayoutPending_ = true;
    QTimer::singleShot(0, this, [this] {
        cardLayoutPending_ = false;
        if (isVisible()) layoutCards();
    });
}

void OverviewPage::layoutCards() {
    if (!scroll_) return;
    if (board_) { placeStudio(); return; }
    if (cards_.isEmpty()) {
        // QGridLayout retains explicit minima even when every item has been removed.
        for (int r = 0; r < grid_->rowCount(); ++r)
            if (grid_->rowMinimumHeight(r) != 0) grid_->setRowMinimumHeight(r, 0);
        return;
    }
    const int width = scroll_->viewport()->width();
    const int columns = width >= 760 ? 2 : 1;
    if (columns_ != columns) {
        columns_ = columns;
        for (QFrame *card : cards_) grid_->removeWidget(card);
        for (int i = 0; i < cards_.size(); ++i)
            grid_->addWidget(cards_.at(i), i / columns, i % columns, Qt::AlignTop);
        for (int c = 0; c < std::max(4, grid_->columnCount()); ++c) grid_->setColumnStretch(c, c < columns ? 1 : 0);
    }
}

QJsonArray OverviewPage::cards() const { return shown_; }

void OverviewPage::refresh() {
    ++requestedRefresh_;
    debounce_->stop();
    if (busy_) {
        refreshPending_ = true;
        if (discovery_) discovery_->cancel();
        return;
    }
    startRefresh();
}

void OverviewPage::startRefresh() {
    perfprobe::HealthSpan refreshPerf("health_overview_dispatch");
    activeRefresh_ = requestedRefresh_;
    foregroundRefresh_ = isVisible();
    busy_ = true;
    refreshButton_->setEnabled(false);
    auto *watcher = new QFutureWatcher<OverviewInputs>(this);
    discovery_ = watcher;
    connect(watcher, &QFutureWatcher<OverviewInputs>::finished, this, [this, watcher, generation = activeRefresh_] {
        discovery_ = nullptr;
        watcher->deleteLater();
        if (watcher->isCanceled() || generation != requestedRefresh_) {
            finishRefresh();
            return;
        }
        const OverviewInputs inputs = watcher->result();
        if (checkList_) {
            const auto running = std::count_if(inputs.checks.begin(), inputs.checks.end(), [](const auto &c) { return c.running; });
            const auto all = inputs.checks.size();
            checkRing_->setInk(running == all ? theme::OK : theme::WARN);
            checkRing_->setValue(all ? std::optional<double>(double(running) / double(all)) : std::nullopt, QStringLiteral("%1 / %2").arg(running).arg(all));
            checkRing_->setAccessibleName(tr("%1 of %2 checks can run.").arg(running).arg(all));
            checkRing_->setToolTip(inputs.coverage);
            auto *list = static_cast<QVBoxLayout *>(checkList_->layout());
            while (QLayoutItem *item = list->takeAt(0)) {
                if (QWidget *w = item->widget()) { w->hide(); w->deleteLater(); }
                delete item;
            }
            const auto line = [list](const char *glyph, const QString &name, const QString &why) {
                auto *row = new QWidget;
                auto *h = new QHBoxLayout(row);
                h->setContentsMargins(0, 0, 0, 0);
                h->setSpacing(theme::GAP_S);
                auto *mark = new QLabel;
                mark->setPixmap(glyphs::icon(QString::fromLatin1(glyph)).pixmap(15, 15));
                h->addWidget(mark, 0, Qt::AlignTop);
                auto *text = new QVBoxLayout;
                text->setSpacing(0);
                auto *title = new QLabel(name);
                title->setWordWrap(true);
                text->addWidget(title);
                if (!why.isEmpty()) {
                    auto *reason = new QLabel(why);
                    reason->setProperty("role", "muted");
                    reason->setTextFormat(Qt::PlainText);
                    reason->setWordWrap(true);
                    text->addWidget(reason);
                }
                h->addLayout(text, 1);
                list->addWidget(row);
            };
            for (const auto &check : inputs.checks) if (check.running) line("check", check.name, {});
            if (running != all) {
                auto *head = new QLabel(tr("Not covered on this computer"));
                head->setProperty("tone", "warn");
                head->setWordWrap(true);
                auto bold = head->font();
                bold.setBold(true);
                head->setFont(bold);
                head->setContentsMargins(0, running ? theme::GAP_S : 0, 0, 0);
                list->addWidget(head);
                for (const auto &check : inputs.checks) if (!check.running) line("notice", check.name, check.reason);
            }
            list->addStretch(1);
        }
        requestCards(generation, inputs.request, inputs.coverage);
    });

    const QJsonObject monitor = monitorstatus::toJson();
    auto result = std::make_shared<QPromise<OverviewInputs>>();
    result->start();
    watcher->setFuture(result->future());
    QThreadPool::globalInstance()->start([monitor, result] {
        perfprobe::HealthSpan discoveryPerf("health_overview_discovery");
        if (result->isCanceled()) {
            result->finish();
            return;
        }
        QSettings st = guiSettings();
        QJsonArray dirs;
        // The same folders the Backup page uses; the system image is not read from "/".
        const QStringList configured{st.value(QStringLiteral("config_dir"), QDir::homePath() + QStringLiteral("/Backups/centurion")).toString(),
                                     st.value(QStringLiteral("system_dir"), QStringLiteral("/")).toString()};
        for (const QString &d : configured) {
            if (!d.isEmpty() && d != QLatin1String("/")) dirs.append(d);
        }
        // Kernel errors marked seen (Health → Mark all seen) are left out of the kernel card, unclean
        // boots marked reviewed (the card's own button) out of the unclean card.
        const QJsonObject req{{QStringLiteral("op"), QStringLiteral("overview")},
                              {QStringLiteral("battery"), BatteryPage::present()},
                              {QStringLiteral("dgpu"), overviewGpuPresent()},
                              {QStringLiteral("backup_dirs"), dirs},
                              {QStringLiteral("kernel_seen"), st.value(QStringLiteral("health/seen_ms"), 0).toLongLong() / 1000},
                              {QStringLiteral("unclean_seen"), st.value(QStringLiteral("health/unclean_seen"), 0).toLongLong()}};
        // Keep the coverage text and helper inputs in the same generation.
        if (!result->isCanceled()) {
            const auto sources = healthcenter::overviewSources(monitor);
            result->addResult(OverviewInputs{req, healthcenter::overviewLine(sources), healthcenter::coverage(sources).checks});
        }
        result->finish();
    });
}

void OverviewPage::finishRefresh() {
    helperContext_.reset();
    if (std::exchange(refreshPending_, false)) {
        startRefresh();
        return;
    }
    busy_ = false;
    refreshButton_->setEnabled(true);
}

void OverviewPage::requestCards(quint64 generation, const QJsonObject &req, const QString &coverage) {
    helperContext_ = std::make_unique<QObject>();
    runOverview(req, helperContext_.get(), [self = QPointer<OverviewPage>(this), generation, coverage](const QJsonObject &r) {
        if (!self || !self->busy_ || self->activeRefresh_ != generation) return;
        if (generation == self->requestedRefresh_) {
            self->coverage_->setText(coverage);
            self->onReply(r);
        }
        // worstChanged may hide or destroy the page, or request another refresh.
        if (self && self->busy_ && self->activeRefresh_ == generation) self->finishRefresh();
    });
}

void OverviewPage::onReply(const QJsonObject &r) {
    perfprobe::HealthSpan replyPerf("health_overview_reply");
    const auto incoming = r.value(QStringLiteral("cards")).toArray();
    QSet<QString> ids;
    bool valid = r.value(QStringLiteral("ok")).toBool() && !incoming.isEmpty();
    for (const auto &value : incoming) {
        const auto card = value.toObject();
        const auto id = card.value(QStringLiteral("id")).toString();
        const auto level = card.value(QStringLiteral("level")).toInt(-2);
        if (id.isEmpty() || ids.contains(id) || level < kNoData || level > kAttention) valid = false;
        ids.insert(id);
    }
    stale_ = !valid;
    if (!valid) {
        const auto error = r.value(QStringLiteral("error")).toString(tr("Invalid health data."));
        status_->setText(tr("Could not read the logs: %1").arg(error));
        summary_->setText(checkedAt_.isEmpty() ? tr("Health check unavailable") : tr("Showing previous results from %1").arg(checkedAt_));
        summary_->setStyleSheet(QStringLiteral("color:%1").arg(theme::WARN));
        if (checkedAt_.isEmpty()) counts_->clear();
        advice_->hide();
        if (!shown_.isEmpty() && !cardsStale_) rebuildCards(shown_);  // each card says it was not updated
        syncSeal();
        return;
    }
    checkedAt_ = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    latestCards_ = incoming;
    status_->setText(tr("Last checked %1 · Only logged and available indicators are assessed").arg(checkedAt_));
    updateCards();
}

void OverviewPage::setEvents(QAbstractItemModel *events) {
    if (!events_) return;  // Classic has no such list
    events_->setModel(events);
    events_->setColumnHidden(2, true);  // the component: the sentence names it
    for (int column : {0, 1}) events_->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    const auto show = [this, events] {
        recent_->setVisible(events->rowCount() > 0);
        noEvents_->setText(events->rowCount() ? tr("%n kernel or driver event(s) recorded.", nullptr, events->rowCount())
                                              : tr("No kernel or driver events recorded."));
    };
    connect(events, &QAbstractItemModel::rowsInserted, this, show);
    connect(events, &QAbstractItemModel::rowsRemoved, this, show);
    connect(events, &QAbstractItemModel::modelReset, this, show);
    show();
}

void OverviewPage::setKernelAvailable(bool available) {
    if (kernelAvailable_ == available) return;
    kernelAvailable_ = available;
    if (!latestCards_.isEmpty()) updateCards();
}

void OverviewPage::updateCards() {
    const QSettings settings = guiSettings();
    const qint64 uncleanSeen = settings.value(QStringLiteral("health/unclean_seen")).toLongLong();
    QJsonArray cards;
    worst_ = kNoData;
    int normal = 0, watch = 0, attention = 0, unknown = 0, reviewed = 0;
    for (const QJsonValue &value : latestCards_) {
        QJsonObject card = value.toObject();
        const QString id = card.value(QStringLiteral("id")).toString();
        int level = card.value(QStringLiteral("level")).toInt(kNoData);
        // A quiet saved log cannot certify a working live monitor.
        // Preserve known problems even if the most recent scan failed.
        if (!kernelAvailable_ && id == QLatin1String("kernel") && level == kOk) {
            level = kNoData;
            card.insert(QStringLiteral("level"), level);
        }
        bool seen = false;
        if (level > kOk && id == QLatin1String("unclean")) {
            const qint64 newest = uncleanReviewTime(card);
            seen = newest > 0 && newest <= uncleanSeen;
            if (seen) {
                card.insert(QStringLiteral("reviewed"), card.value(QStringLiteral("reviewed")).toInt()
                            + card.value(QStringLiteral("unclean")).toInt());
                card.insert(QStringLiteral("unclean"), 0);
            }
        } else if (level > kOk) {
            seen = stillReviewed(settings.value(reviewKey(id)).toByteArray(), card);
        }
        if (id == QLatin1String("unclean") && level == kOk)
            seen = card.value(QStringLiteral("unclean")).toInt() == 0
                && card.value(QStringLiteral("reviewed")).toInt() > 0;
        // B8: the finding keeps its severity ("level"); being reviewed is a separate field. Only the
        // summary, the badge and the suggested next step leave reviewed findings out.
        if (seen) {
            ++reviewed;
            card.insert(QStringLiteral("acknowledged"), true);
        } else if (level == kOk) ++normal;
        else if (level == kWatch) ++watch;
        else if (level == kAttention) ++attention;
        else ++unknown;
        worst_ = std::max(worst_, seen ? int(kOk) : level);
        cards.append(card);
    }
    if (cards != shown_ || cardsStale_ != stale_) {
        shown_ = cards;
        rebuildCards(cards);
    }
    if (stale_) {
        syncSeal();
        Q_EMIT worstChanged(worst_);
        return;
    }
    QString text;
    switch (worst_) {
    case kAttention: text = tr("A problem needs attention"); break;
    case kWatch: text = tr("Some items need a closer look"); break;
    case kOk: text = board_ ? tr("No open issues") : tr("No unreviewed issues in checked areas"); break;
    default: text = tr("More information is needed"); break;
    }
    summary_->setText(text);
    summary_->setStyleSheet(QStringLiteral("color:%1").arg(QString::fromLatin1(levelColor(worst_))));
    QString counts = tr("%1 normal  ·  %2 to review  ·  %3 needing attention  ·  %4 not checked")
                         .arg(normal).arg(watch).arg(attention).arg(unknown);
    if (reviewed > 0) counts += tr("  ·  %1 reviewed").arg(reviewed);
    if (board_) {
        // Around the emblem only what there is; a nought is no news.
        QStringList parts;
        if (attention) parts << tr("%1 needing attention").arg(attention);
        if (watch) parts << tr("%1 to review").arg(watch);
        if (normal) parts << tr("%1 normal").arg(normal);
        if (unknown) parts << tr("%1 not checked").arg(unknown);
        if (reviewed) parts << tr("%1 reviewed").arg(reviewed);
        counts = parts.join(QStringLiteral(" · "));
    }
    counts_->setText(counts);
    showRecommendation(cards);
    syncSeal();
    Q_EMIT worstChanged(worst_);
}

void OverviewPage::showRecommendation(const QJsonArray &cards) {
    QJsonObject selected;
    int highest = kOk;
    for (const QJsonValue &v : cards) {
        const QJsonObject c = v.toObject();
        const int level = c.value(QStringLiteral("level")).toInt(kNoData);
        if (c.value(QStringLiteral("acknowledged")).toBool()) continue;
        if (level > highest) { selected = c; highest = level; }
    }

    advice_->setVisible(!selected.isEmpty());
    if (selected.isEmpty()) {
        recommendedTarget_.clear();
        return;
    }
    const QString id = selected.value(QStringLiteral("id")).toString();
    recommendedTarget_ = targetFor(id);
    recommendButton_->setVisible(true);
    QString detail;
    if (id == QLatin1String("kernel"))
        detail = tr("A recent kernel or driver error was recorded. Review the events before changing any tuning settings.");
    else if (id == QLatin1String("unclean"))
        detail = tr("One or more sessions ended unexpectedly. Check the boot history for timing and possible causes.");
    else if (id == QLatin1String("battery"))
        detail = tr("Battery capacity or behavior may need attention. Compare the measured values with previous readings.");
    else if (id == QLatin1String("cooling"))
        detail = tr("Review the last cooling test and temperatures. A missing test is not evidence of faulty cooling.");
    else if (id == QLatin1String("disk"))
        detail = tr("A drive reports a SMART warning or wear. Back up important files, then review the drive's values.");
    else if (id == QLatin1String("backup"))
        detail = tr("Check your most recent backup before making further system changes.");
    else if (id == QLatin1String("dgpu"))
        detail = tr("The discrete GPU may be staying awake. Inspect processes keeping it active.");
    else if (id == QLatin1String("sleep"))
        detail = tr("Sleep or wake behavior deserves inspection; check the recorded battery drain and resume events.");
    else detail = tr("Review the recorded details of the highlighted item.");
    recommendation_->setText(tr("Suggested next step: %1").arg(detail));
}

void OverviewPage::rebuildCards(const QJsonArray &cards) {
    if (board_) for (QFrame *card : std::as_const(cards_)) { grid_->removeWidget(card); card->hide(); card->deleteLater(); }
    while (QLayoutItem *item = grid_->takeAt(0)) {
        item->widget()->hide();
        item->widget()->deleteLater();
        delete item;
    }
    cards_.clear();
    columns_ = 0;
    cardsStale_ = stale_;
    QList<QJsonObject> sorted;
    for (const QJsonValue &v : cards) {
        const auto card = v.toObject();
        const int level = card.value(QStringLiteral("level")).toInt(kNoData);
        const int filter = areaFilter_->currentIndex();
        const bool acknowledged = card.value(QStringLiteral("acknowledged")).toBool();
        if ((filter == 1 && (level <= kOk || acknowledged)) || (filter == 2 && level != kNoData)
            || (filter == 3 && !card.value(QStringLiteral("acknowledged")).toBool())) continue;
        sorted.append(card);
    }
    empty_->setVisible(sorted.isEmpty() && !cards.isEmpty());
    const auto priority = [](const QJsonObject &card) {
        const int level = card.value(QStringLiteral("level")).toInt(kNoData);
        if (card.value(QStringLiteral("acknowledged")).toBool()) return 0;
        return level > kOk ? level + 1 : (level == kNoData ? 1 : 0);
    };
    if (board_) {
        // Every area keeps its place around the emblem; what needs a look is lit, not moved.
        static const QStringList order{QStringLiteral("kernel"), QStringLiteral("unclean"), QStringLiteral("battery"), QStringLiteral("disk"),
                                       QStringLiteral("cooling"), QStringLiteral("sleep"), QStringLiteral("dgpu"), QStringLiteral("backup")};
        const auto place = [](const QJsonObject &c) {
            const auto at = order.indexOf(c.value(QStringLiteral("id")).toString());
            return at < 0 ? order.size() : at;
        };
        std::stable_sort(sorted.begin(), sorted.end(), [place](const auto &a, const auto &b) { return place(a) < place(b); });
        for (const QJsonObject &c : std::as_const(sorted)) cards_.append(studioCard(c));
        for (QFrame *card : std::as_const(cards_)) { card->setParent(board_); card->show(); }
        layoutCards();
        scheduleCardLayout();
        return;
    }
    std::stable_sort(sorted.begin(), sorted.end(), [priority](const auto &a, const auto &b) {
        return priority(a) > priority(b);
    });
    for (const QJsonObject &c : sorted) {
        const QString id = c.value(QStringLiteral("id")).toString();
        const int level = c.value(QStringLiteral("level")).toInt(kNoData);
        auto *card = new QFrame;
        card->setObjectName(QStringLiteral("healthCard"));
        theme::setLiveSheet(card, [] {
            return QStringLiteral("QFrame#healthCard{background:%1;border:1px solid %2;border-radius:9px}"
                                  "QFrame#healthCard QLabel{border:none;background:transparent}")
                .arg(theme::BG2, theme::BORDER);
        });
        auto *col = new QVBoxLayout(card);
        col->setContentsMargins(12, 8, 12, 8);
        col->setSpacing(6);
        auto *head = new QHBoxLayout;
        auto *title = new QLabel(cardTitle(id));
        QFont titleFont = title->font();
        titleFont.setBold(true);
        title->setFont(titleFont);
        title->setWordWrap(true);
        title->setTextFormat(Qt::PlainText);
        head->addWidget(title, 1);
        const bool acknowledged = c.value(QStringLiteral("acknowledged")).toBool();
        auto *tag = new QLabel(acknowledged && level > kOk ? tr("Reviewed · %1").arg(levelWord(level))
                              : acknowledged ? tr("Reviewed") : levelWord(level));
        theme::setLiveSheet(tag, [level] { return QStringLiteral("color:%1;font-weight:600").arg(levelColor(level)); });
        tag->setWordWrap(true);
        head->addWidget(tag);
        col->addLayout(head);
        if (stale_ && !checkedAt_.isEmpty()) {
            // The last reading failed: the summary says so, and so does every card, open or closed.
            auto *old = new QLabel(tr("Not updated · result from %1").arg(checkedAt_));
            old->setObjectName(QStringLiteral("healthCardStale"));
            old->setWordWrap(true);
            theme::setLiveSheet(old, [] { return QStringLiteral("color:%1").arg(theme::WARN); });
            col->addWidget(old);
        }
        auto *detail = new QWidget;
        auto *detailLayout = new QVBoxLayout(detail);
        detailLayout->setContentsMargins(0, 0, 0, 0);
        col->addWidget(detail);
        // Keep actionable findings open. The other rows still show their state in words.
        if (acknowledged || level <= kOk) {
            auto *toggle = new QToolButton;
            toggle->setAutoRaise(true);
            toggle->setCheckable(true);
            toggle->setAccessibleName(tr("Details for %1").arg(cardTitle(id)));
            toggle->setToolTip(toggle->accessibleName());
            head->addWidget(toggle);
            connect(toggle, &QToolButton::toggled, detail, [this, id, detail, toggle](bool open) {
                if (open) expanded_.insert(id);
                else expanded_.remove(id);
                detail->setVisible(open);
                toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
            });
            toggle->setArrowType(Qt::RightArrow);
            detail->hide();
            toggle->setChecked(expanded_.contains(id));
        }
        auto *body = new QLabel(cardBody(c));
        body->setObjectName(QStringLiteral("healthCardBody"));
        body->setWordWrap(true);
        body->setTextFormat(Qt::PlainText);
        body->setProperty("tone", "dim");
        detailLayout->addWidget(body);
        auto *buttons = new QHBoxLayout;
        buttons->addStretch(1);
        if (level > kOk && !acknowledged) {
            auto *reviewed = new QPushButton(tr("Mark reviewed"));
            glyphs::button(reviewed, "ok");
            reviewed->setObjectName(QStringLiteral("healthMarkReviewed"));
            if (id == QLatin1String("unclean") && !uncleanReviewTime(c)) {
                const QString text = tr("A valid shutdown event time is required to mark this warning as reviewed.");
                auto *reason = new QLabel(text);
                reason->setObjectName(QStringLiteral("healthReviewUnavailable"));
                reason->setWordWrap(true);
                reason->setProperty("tone", "muted");
                detailLayout->addWidget(reason);
                reviewed->setAccessibleDescription(text);
                reviewed->setEnabled(false);
            }
            connect(reviewed, &QPushButton::clicked, this, [this, c] { markReviewed(c); });
            buttons->addWidget(reviewed);
        }
        if (canReopen(c)) buttons->addWidget(reopenButton(id));
        auto *show = new QPushButton(tr("View details"));
        glyphs::button(show, "list");
        const QString target = targetFor(id);
        connect(show, &QPushButton::clicked, this, [this, target] { Q_EMIT openPage(target); });
        buttons->addWidget(show);
        detailLayout->addLayout(buttons);
        cards_.append(card);
    }
    layoutCards();
    scheduleCardLayout();
}

// ── Experimental ──

void OverviewPage::buildStudio(QVBoxLayout *root) {
    using namespace pageparts;
    // The verdict: a seal, one line in words, what stands behind it, and the page's one primary action.
    emblem_ = new QFrame;
    emblem_->setObjectName(QStringLiteral("healthEmblem"));
    auto *middle = new QVBoxLayout(emblem_);
    middle->setContentsMargins(18, 18, 18, 18);
    middle->setSpacing(theme::GAP_S);
    seal_ = new healthboard::Seal;
    middle->addStretch(1);
    seal_->setMaximumHeight(healthboard::Seal::MaxDiameter);
    middle->addWidget(seal_, 12);
    for (QLabel *l : {summary_, counts_, status_, sensorStatus_, recommendation_}) l->setAlignment(Qt::AlignCenter);
    middle->addWidget(summary_);
    middle->addWidget(counts_);
    middle->addWidget(status_);
    middle->addWidget(sensorStatus_);
    auto *adviceLayout = static_cast<QBoxLayout *>(advice_->layout());
    adviceLayout->setDirection(QBoxLayout::TopToBottom);
    adviceLayout->setContentsMargins(12, 9, 12, 9);
    adviceLayout->setAlignment(recommendButton_, Qt::AlignHCenter);
    middle->addWidget(advice_);
    refreshButton_->setObjectName(QStringLiteral("btnAccent"));
    refreshButton_->setProperty("pill", true);
    auto *buttons = new QVBoxLayout;
    buttons->setSpacing(theme::GAP_S);
    buttons->addWidget(refreshButton_);
    buttons->addWidget(triage_);
    middle->addLayout(buttons);
    middle->setAlignment(buttons, Qt::AlignHCenter);
    middle->addStretch(1);

    board_ = new healthboard::Board(emblem_);
    grid_ = board_->grid();  // the Classic grid goes with its column

    auto *checked = new QGroupBox(tr("What Was Checked"));
    glyphs::title(checked, "checklist");
    auto *checkedLayout = new QVBoxLayout(checked);
    checkedLayout->setSpacing(theme::GAP_M);
    checkRing_ = new dials::Ring(theme::OK, 88);
    checkedLayout->addWidget(checkRing_, 0, Qt::AlignHCenter);
    checkList_ = new QWidget;
    checkList_->setObjectName(QStringLiteral("healthChecks"));
    checkList_->setAccessibleName(tr("What Was Checked"));
    auto *list = new QVBoxLayout(checkList_);
    list->setContentsMargins(0, 0, 4, 0);
    list->setSpacing(5);
    auto *listScroll = new QScrollArea;
    listScroll->setFrameShape(QFrame::NoFrame);
    listScroll->setWidgetResizable(true);
    listScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    listScroll->setMinimumHeight(180);
    listScroll->setWidget(checkList_);
    checkedLayout->addWidget(listScroll, 1);
    hint_->setAlignment(Qt::AlignCenter);
    hint_->setProperty("role", "muted");
    checkedLayout->addWidget(hint_);

    events_ = new QTreeView;
    events_->setObjectName(QStringLiteral("healthRecentEvents"));
    events_->setAccessibleName(tr("Recent Events"));
    events_->setRootIsDecorated(false);
    events_->setAlternatingRowColors(true);
    events_->setUniformRowHeights(true);
    events_->setMinimumHeight(fontMetrics().height() * 6);
    connect(events_, &QTreeView::activated, this, [this] { Q_EMIT openPage(QStringLiteral("monitor")); });
    recent_ = new QGroupBox(tr("Recent Events"));
    glyphs::title(recent_, "bell");
    (new QVBoxLayout(recent_))->addWidget(events_);
    recent_->hide();  // only while there is something to list; the bar below says when there is not

    coverage_->setParent(this);  // its sentence is the tooltip of the ring
    coverage_->hide();
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(theme::GAP_M);
    column->addWidget(empty_, 0, Qt::AlignHCenter);
    auto *halves = new QWidget;
    halves_ = new QBoxLayout(QBoxLayout::LeftToRight, halves);
    halves_->setContentsMargins(0, 0, 0, 0);
    halves_->setSpacing(theme::GAP_M);
    halves_->addWidget(board_, 1);
    halves_->addWidget(checked);
    side_ = checked;
    column->addWidget(halves, 1);
    column->addWidget(recent_);
    scroll_->setWidget(page);
    page->installEventFilter(this);
    even(scroll_);

    noEvents_ = new Note(300);
    noEvents_->setProperty("tone", "dim");
    noEvents_->setText(tr("No kernel or driver events recorded."));
    areaFilter_->setAccessibleName(tr("Health by area"));
    auto *bar = new ActionBar(strip({pageparts::cardTitle(tr("Recent Events"), "bell"), noEvents_}), areaFilter_, strip({tools_, report_}));
    root->setSpacing(theme::GAP_M);
    root->addWidget(bar);
    syncSeal();
}

void OverviewPage::placeStudio() {
    // The checks stand beside the board, as wide as the page list at the other end, or below it.
    const int railWidth = navigation_ ? navigation_->width() : 236;
    const bool beside = scroll_->viewport()->width() >= healthboard::Board::WideMinimum + theme::GAP_M + railWidth;
    const auto way = beside ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
    if (halves_->direction() != way || side_->minimumWidth() != (beside ? railWidth : 0)) {
        halves_->setDirection(way);
        side_->setMinimumWidth(beside ? railWidth : 0);
        side_->setMaximumWidth(beside ? railWidth : QWIDGETSIZE_MAX);
        halves_->activate();
    }
    // Four words side by side, or the list it is anywhere else.
    if (const int filter = width() >= 1250 ? 440 : 190; areaFilter_->minimumWidth() != filter) areaFilter_->setFixedWidth(filter);
    const int recentHeight = recent_->isHidden() ? 0 : recent_->minimumSizeHint().height() + theme::GAP_M;
    board_->arrange(cards_, isVisible() && scroll_->viewport()->width() > 0, scroll_->viewport()->height() - recentHeight);
}

void OverviewPage::syncSeal() {
    if (!seal_) return;
    using healthboard::Mark;
    const Mark mark = checkedAt_.isEmpty() ? (stale_ ? Mark::Watch : Mark::Unknown)
                    : worst_ == kAttention ? Mark::Problem : worst_ == kWatch ? Mark::Watch : worst_ == kOk ? Mark::Fine : Mark::Unknown;
    seal_->setMark(mark);
    seal_->setFaded(stale_ || checkedAt_.isEmpty());
    const char *tint = mark == Mark::Fine ? "gpu" : mark == Mark::Watch ? "warn" : mark == Mark::Problem ? "danger" : "";
    if (emblem_->property("tint").toString() != QLatin1String(tint)) {
        emblem_->setProperty("tint", tint);
        emblem_->style()->unpolish(emblem_);
        emblem_->style()->polish(emblem_);
    }
}

QFrame *OverviewPage::studioCard(const QJsonObject &c) {
    const QString id = c.value(QStringLiteral("id")).toString();
    const int level = c.value(QStringLiteral("level")).toInt(kNoData);
    const bool acknowledged = c.value(QStringLiteral("acknowledged")).toBool();
    static const QHash<QString, std::pair<const char *, const char *>> looks{
        {QStringLiteral("kernel"), {"bug", "danger"}}, {QStringLiteral("unclean"), {"plug", "warn"}},
        {QStringLiteral("battery"), {"battery", "gpu"}}, {QStringLiteral("disk"), {"disk", "cpu"}},
        {QStringLiteral("cooling"), {"fan", "cpu"}}, {QStringLiteral("sleep"), {"moon", "purple"}},
        {QStringLiteral("dgpu"), {"gpu", "gpu"}}, {QStringLiteral("backup"), {"archive", "accent"}}};
    const auto look = looks.value(id, {"note", ""});
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("healthCard"));
    if (!acknowledged && level > kOk) {
        card->setProperty("tint", look.second);
        card->setProperty("alert", level == kAttention ? "problem" : "watch");
    }
    auto *col = new QVBoxLayout(card);
    col->setContentsMargins(14, 10, 14, 10);
    col->setSpacing(4);
    const auto centred = [col](const QString &text) {
        auto *label = new QLabel(text);
        label->setTextFormat(Qt::PlainText);
        label->setAlignment(Qt::AlignCenter);
        label->setWordWrap(true);
        col->addWidget(label);
        return label;
    };
    col->addWidget(new dials::GlyphTile(QString::fromLatin1(look.first), 44), 0, Qt::AlignHCenter);
    centred(cardTitle(id))->setProperty("role", "groupTitle");
    auto *figure = centred(cardFigure(c));
    figure->setObjectName(QStringLiteral("healthCardFigure"));
    figure->setProperty("role", "tileValue");
    // A longer figure is set smaller, so that it stays on one line in the reference window.
    if (figure->text().size() > 18) figure->setStyleSheet(QStringLiteral("font-size: 13pt;"));
    auto *tag = new QLabel(acknowledged && level > kOk ? tr("Reviewed · %1").arg(levelWord(level)) : acknowledged ? tr("Reviewed") : levelWord(level));
    tag->setObjectName(QStringLiteral("healthPill"));
    tag->setProperty("state", level == kAttention ? "problem" : level == kWatch ? "watch" : level == kOk ? "fine" : "none");
    col->addWidget(tag, 0, Qt::AlignHCenter);
    if (stale_ && !checkedAt_.isEmpty()) {
        // The last reading failed: the summary says so, and so does every card.
        auto *old = centred(tr("Not updated · result from %1").arg(checkedAt_));
        old->setObjectName(QStringLiteral("healthCardStale"));
        old->setProperty("tone", "warn");
    }
    col->addStretch(1);
    // The recorded values, one per line; the sentence that lists them where there are none.
    const auto facts = cardFacts(c);
    auto *body = centred(cardBody(c));
    body->setObjectName(QStringLiteral("healthCardBody"));
    body->setProperty("tone", "dim");
    body->setVisible(facts.isEmpty());
    if (facts.isEmpty()) col->addStretch(1);
    else card->setToolTip(body->text());
    for (const auto &[name, value] : facts) {
        auto *fact = new QFrame;
        fact->setObjectName(QStringLiteral("healthFact"));
        auto *row = new QHBoxLayout(fact);
        row->setContentsMargins(0, 4, 0, 3);
        row->setSpacing(theme::GAP_S);
        auto *caption = new QLabel(name);
        caption->setProperty("role", "sensorDetail");
        auto *reading = new QLabel(value);
        reading->setProperty("role", "rowValue");
        reading->setTextFormat(Qt::PlainText);
        reading->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        // Whichever is longer wraps, so no card asks for more than its share of the width.
        const bool longValue = value.size() > name.size();
        (longValue ? reading : caption)->setWordWrap(true);
        row->addWidget(caption, longValue ? 0 : 1);
        row->addWidget(reading, longValue ? 1 : 0);
        col->addWidget(fact);
    }
    col->addSpacing(theme::GAP_XS);
    if (level > kOk && !acknowledged) {
        auto *reviewed = new QPushButton(tr("Mark reviewed"));
        reviewed->setObjectName(QStringLiteral("healthMarkReviewed"));
        if (id == QLatin1String("unclean") && !uncleanReviewTime(c)) {
            auto *reason = centred(tr("A valid shutdown event time is required to mark this warning as reviewed."));
            reason->setObjectName(QStringLiteral("healthReviewUnavailable"));
            reason->setProperty("tone", "muted");
            reviewed->setAccessibleDescription(reason->text());
            reviewed->setEnabled(false);
        }
        connect(reviewed, &QPushButton::clicked, this, [this, c] { markReviewed(c); });
        col->addWidget(reviewed);
    }
    if (canReopen(c)) col->addWidget(reopenButton(id));
    auto *show = new QPushButton(tr("View details"));
    show->setAccessibleName(tr("Details for %1").arg(cardTitle(id)));
    connect(show, &QPushButton::clicked, this, [this, target = targetFor(id)] { Q_EMIT openPage(target); });
    col->addWidget(show);
    return card;
}

bool OverviewPage::canReopen(const QJsonObject &card) {
    return card.value(QStringLiteral("acknowledged")).toBool();
}

QPushButton *OverviewPage::reopenButton(const QString &id) {
    auto *button = new QPushButton(tr("Undo review"));
    button->setObjectName(QStringLiteral("healthUndoReview"));
    glyphs::button(button, "undo");
    button->setToolTip(tr("Counts this finding as open again."));
    connect(button, &QPushButton::clicked, this, [this, id] { undoReview(id); });
    return button;
}

void OverviewPage::undoReview(const QString &id) {
    QSettings settings = guiSettings();
    if (id == QLatin1String("unclean")) {
        // Back to what was reviewed before this one, so that older boots stay reviewed.
        const QString before = QStringLiteral("health/unclean_seen_before");
        settings.setValue(QStringLiteral("health/unclean_seen"), settings.value(before, 0));
        settings.remove(before);
    } else settings.remove(reviewKey(id));
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        QMessageBox::warning(this, tr("Undo review"), tr("Could not save the review."));
        return;
    }
    // The helper leaves reviewed shutdowns out of the count, so that card has to be read again.
    if (id == QLatin1String("unclean")) refresh();
    else updateCards();
}

void OverviewPage::markReviewed(QJsonObject card) {
    if (card.value(QStringLiteral("level")).toInt(kNoData) <= kOk) return;
    const QString id = card.value(QStringLiteral("id")).toString();
    const bool unclean = id == QLatin1String("unclean");
    if (unclean && !uncleanReviewTime(card)) return;
    QMessageBox confirm(QMessageBox::Question, tr("Mark reviewed"),
                        tr("Are you sure you want to mark this warning as reviewed?\n%1").arg(cardTitle(id)),
                        QMessageBox::Yes | QMessageBox::No, this);
    confirm.setTextFormat(Qt::PlainText);
    confirm.setDefaultButton(QMessageBox::No);
    if (confirm.exec() != QMessageBox::Yes) return;

    QSettings settings = guiSettings();
    if (unclean) {
        const qint64 newest = uncleanReviewTime(card);
        if (!newest) return;
        const QString key = QStringLiteral("health/unclean_seen");
        const qint64 before = settings.value(key).toLongLong();
        settings.setValue(QStringLiteral("health/unclean_seen_before"), before);
        settings.setValue(key, std::max(before, newest));
    } else {
        settings.setValue(reviewKey(id), reviewEvidence(card));
    }
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        QMessageBox::warning(this, tr("Mark reviewed"), tr("Could not save the review."));
        return;
    }
    updateCards();
}

void OverviewPage::report() {
    if (reporting_) return;
    const auto snapshot = std::make_shared<QTemporaryDir>();
    if (!snapshot->isValid()) {
        QMessageBox::warning(this, tr("Diagnostic Report"), tr("The report could not be built: %1").arg(snapshot->errorString()));
        return;
    }
    reporting_ = true;
    const QString snapshotPath = snapshot->filePath(QStringLiteral("snapshot.json"));
    // Preview first: the same files, with the masked text, are shown before anything is written.
    const QJsonObject preview{{QStringLiteral("op"), QStringLiteral("diag_report")},
                              {QStringLiteral("version"), QStringLiteral(CENTURION_VERSION)},
                              {QStringLiteral("dgpu"), DgpuPage::present()},
                              {QStringLiteral("snapshot"), snapshotPath}};
    userhelper::run(preview, this, [this, preview, snapshot](const QJsonObject &p) {
        if (!p.value(QStringLiteral("ok")).toBool()) {
            reporting_ = false;
            QMessageBox::warning(this, tr("Diagnostic Report"), tr("The report could not be built: %1").arg(p.value(QStringLiteral("error")).toString()));
            return;
        }
        const bool frozen = p.value(QStringLiteral("frozen")).toBool();
        const QString reportSnapshot = frozen ? preview.value(QStringLiteral("snapshot")).toString() : QString();
        ReportPreview dialog(p, reportSnapshot, this);
        if (dialog.exec() != QDialog::Accepted) { reporting_ = false; return; }

        QString tag;
        for (const QChar ch : sysinfo::dmiClean(QStringLiteral("product_name")).value_or(QString())) {
            if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_')) tag += ch;
        }
        if (tag.isEmpty()) tag = QStringLiteral("unknown");
        const QString name = QStringLiteral("centurion-report-%1-%2.tar.gz").arg(tag, QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd")));
        QFileDialog save(this, tr("Save diagnostic report"), QDir::homePath(), tr("Compressed archives (*.tar.gz)"));
        save.setAcceptMode(QFileDialog::AcceptSave);
        save.setOption(QFileDialog::DontConfirmOverwrite);
        save.setDefaultSuffix(QStringLiteral("tar.gz"));
        save.selectFile(name);
        QString path;
        bool replaceExisting = false;
        while (save.exec() == QDialog::Accepted) {
            path = save.selectedFiles().value(0);
            if (path.isEmpty()) break;
            if (!path.endsWith(QLatin1String(".tar.gz"))) path += QLatin1String(".tar.gz");
            const QFileInfo target(path);
            replaceExisting = target.exists() || target.isSymLink();
            if (!replaceExisting) break;
            QMessageBox confirm(QMessageBox::Question, tr("Save diagnostic report"),
                tr("Replace the existing file at %1?").arg(path), QMessageBox::Yes | QMessageBox::No, this);
            confirm.setTextFormat(Qt::PlainText);
            confirm.setDefaultButton(QMessageBox::No);
            if (confirm.exec() == QMessageBox::Yes) break;
            save.selectFile(target.fileName());
            path.clear();
        }
        if (path.isEmpty()) { reporting_ = false; return; }

        QJsonObject out{{QStringLiteral("op"), QStringLiteral("diag_report")},
                              {QStringLiteral("version"), QStringLiteral(CENTURION_VERSION)},
                              {QStringLiteral("dgpu"), preview.value(QStringLiteral("dgpu"))},
                              {QStringLiteral("preview_schema"), 2},
                              {QStringLiteral("selected"), dialog.selection()},
                              {QStringLiteral("replace_existing"), replaceExisting},
                              {QStringLiteral("out"), path}};
        if (frozen) out.insert(QStringLiteral("snapshot"), reportSnapshot);
        userhelper::run(out, this, [this, snapshot](const QJsonObject &w) {
            snapshot->remove();
            reporting_ = false;
            if (!w.value(QStringLiteral("ok")).toBool()) {
                QMessageBox::warning(this, tr("Diagnostic Report"), tr("The archive could not be written: %1").arg(w.value(QStringLiteral("error")).toString()));
                return;
            }
            QMessageBox::information(this, tr("Diagnostic Report"),
                tr("Saved %1 (%2 KiB, %3 files).\n\nSelected files matched the preview. Automatic redaction is best effort; review before sharing.")
                    .arg(w.value(QStringLiteral("file")).toString())
                    .arg((w.value(QStringLiteral("bytes")).toInteger() + 1023) / 1024)
                    .arg(w.value(QStringLiteral("included")).toInt()));
        }, 30000);
    }, 20000);
}

QString OverviewPage::cardTitle(const QString &id) {
    if (id == QLatin1String("kernel")) return tr("Kernel errors");
    if (id == QLatin1String("unclean")) return tr("Unclean shutdowns");
    if (id == QLatin1String("battery")) return tr("Battery Health");
    if (id == QLatin1String("cooling")) return tr("Cooling test");
    if (id == QLatin1String("disk")) return tr("Drive Health");
    if (id == QLatin1String("backup")) return tr("Last backup");
    if (id == QLatin1String("dgpu")) return tr("dGPU awake time today");
    if (id == QLatin1String("sleep")) return tr("Sleep drain");
    return id;
}

// The one number or word of a card; the body says it in full.
QString OverviewPage::cardFigure(const QJsonObject &c) {
    const QString id = c.value(QStringLiteral("id")).toString();
    const auto count = [&c](const char *key) { return c.value(QLatin1String(key)).toInt(); };
    if (c.value(QStringLiteral("level")).toInt(kNoData) == kNoData) return QStringLiteral("—");
    if (id == QLatin1String("kernel")) return tr("%1 in 24 h").arg(count("crit24") + count("err24"));
    if (id == QLatin1String("unclean")) return tr("%1 of %2 boots").arg(count("unclean")).arg(count("boots"));
    if (id == QLatin1String("battery")) return QStringLiteral("%1 %").arg(c.value(QStringLiteral("health")).toDouble(), 0, 'f', 0);
    if (id == QLatin1String("cooling")) {
        const QString verdict = c.value(QStringLiteral("verdict")).toString();
        return verdict == QLatin1String("ok") ? tr("Stable") : verdict == QLatin1String("watch") ? tr("Near the limit")
             : verdict == QLatin1String("warn") ? tr("At the limit") : tr("Inconclusive");
    }
    if (id == QLatin1String("disk")) return tr("%1 of %2 clean").arg(count("disks") - count("faulty") - count("caution")).arg(count("disks"));
    if (id == QLatin1String("backup")) {
        const qint64 age = c.value(QStringLiteral("age_days")).toInteger(-1);
        return age < 0 ? QStringLiteral("—") : age == 0 ? tr("Today") : age == 1 ? tr("1 day ago") : tr("%1 days ago").arg(age);
    }
    if (id == QLatin1String("dgpu")) return tr("%1 % awake").arg(c.value(QStringLiteral("awake_pct")).toDouble(), 0, 'f', 0);
    if (id == QLatin1String("sleep")) {
        const QJsonValue perHour = c.value(QStringLiteral("per_hour"));
        return perHour.isDouble() ? tr("%1 % per hour").arg(perHour.toDouble(), 0, 'f', 1) : tr("%1 sleep(s)").arg(count("sleeps"));
    }
    return QStringLiteral("—");
}

// Name and value of everything the helper recorded for a card. Empty where only the sentence of cardBody() fits:
// nothing recorded, or an archive whose verification needs explaining.
QList<std::pair<QString, QString>> OverviewPage::cardFacts(const QJsonObject &c) {
    const QString id = c.value(QStringLiteral("id")).toString();
    if (c.value(QStringLiteral("level")).toInt(kNoData) == kNoData) return {};
    if (id == QLatin1String("backup")) {
        const QJsonObject v = c.value(QStringLiteral("verified")).toObject();
        const bool verified = c.value(QStringLiteral("newest_verified")).toBool();
        QList<std::pair<QString, QString>> facts{{tr("Verified"), verified ? tr("Yes") : v.isEmpty() || v.value(QStringLiteral("ok")).toBool() ? tr("Not yet") : tr("Failed")}};
        if (v.isEmpty()) return facts;
        const QDateTime when = QDateTime::fromString(v.value(QStringLiteral("when")).toString(), Qt::ISODate);
        facts.append({v.value(QStringLiteral("ok")).toBool() || verified ? tr("Last verified") : tr("Last tried"),
                      when.isValid() ? when.date().toString(Qt::ISODate) : tr("Unknown")});
        return facts;
    }
    const auto count = [&c](const char *key) { return QString::number(c.value(QLatin1String(key)).toInt()); };
    const QDate sampled = QDate::fromString(c.value(QStringLiteral("date")).toString(), Qt::ISODate);
    const QString date = sampled.isValid() ? sampled.toString(Qt::ISODate) : tr("Unknown");
    if (id == QLatin1String("kernel"))
        return {{tr("Critical, last 24 h"), count("crit24")}, {tr("Errors, last 24 h"), count("err24")},
                {tr("Critical, last 7 days"), count("crit7")}, {tr("Errors, last 7 days"), count("err7")}};
    if (id == QLatin1String("unclean"))
        return {{tr("Boots checked"), count("boots")}, {tr("Ended unexpectedly"), count("unclean")}, {tr("Marked reviewed"), count("reviewed")}};
    if (id == QLatin1String("battery"))
        return {{tr("Full charge"), QStringLiteral("%1 Wh").arg(c.value(QStringLiteral("full_wh")).toDouble(), 0, 'f', 1)}, {tr("Measured"), date}};
    if (id == QLatin1String("cooling")) {
        const qint64 stamp = c.value(QStringLiteral("t")).toInteger();
        return {{tr("Last load test"), stamp > 0 && stamp <= QDateTime::currentSecsSinceEpoch()
                     ? QDateTime::fromSecsSinceEpoch(stamp).date().toString(Qt::ISODate) : tr("Unknown")}};
    }
    if (id == QLatin1String("disk")) {
        QList<std::pair<QString, QString>> facts{{tr("Drives"), count("disks")}, {tr("SMART warnings"), count("faulty")},
                                                 {tr("Wear or new media errors"), count("caution")}, {tr("Checked"), date}};
        if (const QString name = c.value(QStringLiteral("name")).toString(); !name.isEmpty()) facts.append({tr("Drive"), name});
        return facts;
    }
    if (id == QLatin1String("dgpu")) {
        // "hours" is the battery time watched today; "awake_pct" the GPU's awake share of it.
        const double hours = c.value(QStringLiteral("hours")).toDouble();
        const double awake = hours * c.value(QStringLiteral("awake_pct")).toDouble() / 100;
        const auto h = [](double v) { return QStringLiteral("%1 h").arg(v, 0, 'f', 1); };
        return {{tr("Time on battery"), h(hours)}, {tr("Awake"), h(awake)}, {tr("Asleep"), h(hours - awake)}};
    }
    if (id == QLatin1String("sleep")) {
        const QJsonValue perHour = c.value(QStringLiteral("per_hour"));
        return {{tr("Sleeps, last 7 days"), count("sleeps")},
                {tr("Drain on battery"), perHour.isDouble() ? tr("%1 % per hour").arg(perHour.toDouble(), 0, 'f', 1) : tr("Not measured")},
                {tr("dGPU errors on wake"), count("dgpu_errors")}};
    }
    return {};
}

QString OverviewPage::cardBody(const QJsonObject &c) {
    const QString id = c.value(QStringLiteral("id")).toString();
    if (c.value(QStringLiteral("level")).toInt(kNoData) == kNoData) {
        // SMART needs the administrator helper, so the Overview never reads it itself: say where the check is.
        if (id == QLatin1String("disk")) return tr("No drive check in the last 30 days. Open the details to run one.");
        if (id == QLatin1String("kernel")) return tr("Live monitoring is unconfirmed. Check Events & Alerts.");
        if (id == QLatin1String("cooling")) return tr("No conclusive result. Open Cooling to run a test.");
        if (id == QLatin1String("sleep")) return tr("No recent sleep sessions. Check Sleep & Wake after resuming.");
        if (id == QLatin1String("battery")) return tr("Capacity data unavailable. Check the battery history.");
        if (id == QLatin1String("backup")) return tr("No backup found in the configured folders. Check the backup paths.");
        if (id == QLatin1String("dgpu")) return tr("No usable GPU activity sample today. Check dGPU Power.");
        if (id == QLatin1String("unclean")) return tr("No usable boot history. Inspect the recorded sessions.");
        return tr("No data yet.");
    }
    const QString unknown = tr("Unknown");
    const auto sampleDate = [&c, &unknown] {
        const QString raw = c.value(QStringLiteral("date")).toString();
        const QDate day = QDate::fromString(raw, Qt::ISODate);
        return day.isValid() && day.toString(Qt::ISODate) == raw ? raw : unknown;
    };
    if (id == QLatin1String("kernel")) {
        return tr("Last 24 h: %1 critical, %2 errors. Last 7 days: %3 critical, %4 errors.")
            .arg(c.value(QStringLiteral("crit24")).toInt()).arg(c.value(QStringLiteral("err24")).toInt())
            .arg(c.value(QStringLiteral("crit7")).toInt()).arg(c.value(QStringLiteral("err7")).toInt());
    }
    if (id == QLatin1String("unclean")) {
        QString text = tr("%1 of the last %2 boots ended unexpectedly.")
                           .arg(c.value(QStringLiteral("unclean")).toInt()).arg(c.value(QStringLiteral("boots")).toInt());
        if (const int reviewed = c.value(QStringLiteral("reviewed")).toInt()) text += QLatin1Char(' ') + tr("%1 more marked reviewed.").arg(reviewed);
        return text;
    }
    if (id == QLatin1String("battery")) {
        return tr("%1 % of design capacity (%2 Wh full, measured %3).")
            .arg(QString::number(c.value(QStringLiteral("health")).toDouble(), 'f', 0))
            .arg(QString::number(c.value(QStringLiteral("full_wh")).toDouble(), 'f', 1))
            .arg(sampleDate());
    }
    if (id == QLatin1String("cooling")) {
        const qint64 stamp = c.value(QStringLiteral("t")).toInteger();
        // The helper uses zero when no cooling run time was recorded.
        const QDate day = stamp > 0 && stamp <= QDateTime::currentSecsSinceEpoch()
            ? QDateTime::fromSecsSinceEpoch(stamp).date() : QDate();
        const QString when = day.isValid() ? day.toString(Qt::ISODate) : unknown;
        const QString verdict = c.value(QStringLiteral("verdict")).toString();
        if (verdict == QLatin1String("ok")) return tr("Last load test (%1): stable.").arg(when);
        if (verdict == QLatin1String("watch")) return tr("Last load test (%1): ran close to the limit.").arg(when);
        if (verdict == QLatin1String("warn")) return tr("Last load test (%1): reached the limit.").arg(when);
        return tr("Last load test (%1): inconclusive.").arg(when);
    }
    if (id == QLatin1String("disk")) {
        // From the recorded SMART samples (Drive health keeps one per day); nothing is read from the drives here.
        const int disks = c.value(QStringLiteral("disks")).toInt();
        const QString date = sampleDate();
        const QString name = c.value(QStringLiteral("name")).toString();
        if (const int faulty = c.value(QStringLiteral("faulty")).toInt())
            return tr("%1 of %2 drive(s) report a SMART warning (%3; checked %4).").arg(faulty).arg(disks).arg(name, date);
        if (const int caution = c.value(QStringLiteral("caution")).toInt())
            return tr("%1 of %2 drive(s) show wear or new media errors (%3; checked %4).").arg(caution).arg(disks).arg(name, date);
        return tr("%1 drive(s), no SMART warnings (checked %2).").arg(disks).arg(date);
    }
    if (id == QLatin1String("backup")) {
        // Feature 53: the newest archive, and the newest one whose verification still matches the file.
        const qint64 age = c.value(QStringLiteral("age_days")).toInteger(-1);
        QString text = age >= 0 ? tr("Last backup %1 day(s) ago.").arg(age) : tr("Last backup date unknown.");
        const QJsonObject v = c.value(QStringLiteral("verified")).toObject();
        const QString rawWhen = v.value(QStringLiteral("when")).toString();
        QString when = unknown;
        if (rawWhen.size() == 10) {
            const QDate day = QDate::fromString(rawWhen, Qt::ISODate);
            if (day.isValid()) when = day.toString(Qt::ISODate);
        } else {
            const QDateTime checked = QDateTime::fromString(rawWhen, Qt::ISODate);
            if (checked.isValid()) when = checked.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        }
        if (c.value(QStringLiteral("newest_verified")).toBool())
            text += QLatin1Char(' ') + (when == unknown ? tr("Archive verified. Verification date unknown.")
                                                      : tr("It was verified on %1.").arg(when));
        else if (!v.isEmpty())
            text += QLatin1Char(' ') + (v.value(QStringLiteral("ok")).toBool()
                ? tr("Not verified yet; the last verified archive is %1 (%2).").arg(v.value(QStringLiteral("name")).toString(), when)
                : tr("Not verified yet; verification of %1 FAILED (%2).").arg(v.value(QStringLiteral("name")).toString(), when));
        else if (c.contains(QStringLiteral("newest")))
            text += QLatin1Char(' ') + tr("No archive has a matching verification record.");
        return text;
    }
    if (id == QLatin1String("dgpu")) {
        return tr("Awake %1 % of the time today (%2 h).")
            .arg(QString::number(c.value(QStringLiteral("awake_pct")).toDouble(), 'f', 0))
            .arg(QString::number(c.value(QStringLiteral("hours")).toDouble(), 'f', 1));
    }
    if (id == QLatin1String("sleep")) {
        // "sleeps" counts every sleep of the week; the drain comes only from those on battery that were long
        // enough to measure. Without one there is no rate: it used to read "draining 0.0 % per hour".
        const QJsonValue perHour = c.value(QStringLiteral("per_hour"));
        if (!perHour.isDouble())
            return tr("%1 sleep(s) in the last 7 days, none long enough on battery to measure the drain; %2 dGPU error(s) on wake.")
                .arg(c.value(QStringLiteral("sleeps")).toInt())
                .arg(c.value(QStringLiteral("dgpu_errors")).toInt());
        return tr("%1 sleep(s) in the last 7 days, draining %2 % per hour on battery; %3 dGPU error(s) on wake.")
            .arg(c.value(QStringLiteral("sleeps")).toInt())
            .arg(QString::number(perHour.toDouble(), 'f', 1))
            .arg(c.value(QStringLiteral("dgpu_errors")).toInt());
    }
    return QString();
}

QString OverviewPage::levelWord(int level) {
    if (level == kAttention) return tr("Needs attention");
    if (level == kWatch) return tr("Review");
    if (level == kOk) return tr("Normal");
    return tr("Not checked");
}

QString OverviewPage::targetFor(const QString &id) {
    if (id == QLatin1String("unclean")) return QStringLiteral("boot");
    if (id == QLatin1String("disk")) return QStringLiteral("smart");
    if (id == QLatin1String("battery") || id == QLatin1String("cooling") || id == QLatin1String("backup") ||
        id == QLatin1String("dgpu") || id == QLatin1String("sleep")) return id;
    return QStringLiteral("monitor");
}
