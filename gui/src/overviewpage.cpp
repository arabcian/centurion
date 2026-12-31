#include "overviewpage.h"
#include "guisettings.h"
#include "onscreen.h"
#include "glyphs.h"

#include "advanceddiagnostics.h"
#include "areaicon.h"
#include "batterypage.h"
#include "healthcenter.h"
#include "monitorstatus.h"
#include "overviewcards.h"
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
#include <QPushButton>
#include <QScrollArea>
#include <QEvent>
#include <QFont>
#include <algorithm>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QStyle>
#include <QTreeView>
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

using overviewcards::kAttention;
using overviewcards::kNoData;
using overviewcards::kOk;
using overviewcards::kWatch;
constexpr int DEBOUNCE_MS = 3000;  // a burst of kernel faults is one refresh

struct OverviewInputs {
    QJsonObject request;
    QString coverage;
    QList<healthcenter::Coverage::Row> checks;
};

QSettings guiSettings() {
    return QSettings(guisettings::file(), QSettings::IniFormat);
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

    QVBoxLayout *more = nullptr;  // under "Check details"
    outer->addWidget(buildVerdict(more));
    watchTemperature();
    outer->addWidget(buildAdvice());
    outer->addLayout(buildAreaHeading());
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

    buildDetailsFoot(more);
    if (theme::experimentalEnabled()) {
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

/// The verdict in words, what stands behind it, and the first actions.
QFrame *OverviewPage::buildVerdict(QVBoxLayout *&more) {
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
    if (theme::experimentalEnabled()) summary_->setProperty("role", "hero");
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
    if (theme::experimentalEnabled())
        sensorStatus_ = new healthboard::TemperatureLabel(tr("Current CPU temperature: %1 °C").arg(QStringLiteral("888.8")),
                                                          tr("Current CPU temperature: unavailable"));
    else
        sensorStatus_ = new QLabel;
    sensorStatus_->setTextFormat(Qt::PlainText); sensorStatus_->setWordWrap(true); sensorStatus_->setProperty("tone", "muted");

    coverage_ = new QLabel;
    coverage_->setTextFormat(Qt::PlainText);
    coverage_->setWordWrap(true);
    coverage_->setProperty("tone", "muted");

    auto *actions = new QHBoxLayout;
    auto *details = new QToolButton;
    details->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    details->setText(tr("Check details"));
    details->setArrowType(Qt::RightArrow);
    details->setCheckable(true);
    details->setAutoRaise(true);
    auto *extra = new QWidget;
    more = new QVBoxLayout(extra);
    more->setContentsMargins(0, 0, 0, 0);
    more->addWidget(sensorStatus_);
    more->addWidget(coverage_);
    extra->hide();
    connect(details, &QToolButton::toggled, extra, [extra, details](bool open) {
        extra->setVisible(open);
        details->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    });
    buildTriageButton();
    actions->addWidget(triage_);
    actions->addStretch();
    actions->addWidget(details);
    heroLayout->addLayout(actions);
    heroLayout->addWidget(extra);
    return hero;
}

void OverviewPage::buildTriageButton() {
    // Keep every guided check accessible without pushing findings below the fold.
    triage_ = new QPushButton(tr("Diagnose a symptom…"));
    glyphs::button(triage_, "lens");
    auto *menu = new QMenu(triage_);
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
    triage_->setMenu(menu);
    triage_->setToolTip(tr("Nothing is changed and a sleeping dGPU is not woken."));
}

/// Reads the CPU temperature every second while the page is on screen.
void OverviewPage::watchTemperature() {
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
}

/// "Suggested next step", hidden while there is none.
QFrame *OverviewPage::buildAdvice() {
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
    return recommend;
}

QHBoxLayout *OverviewPage::buildAreaHeading() {
    auto *row = new QHBoxLayout;
    areaFilter_ = theme::experimentalEnabled() ? new homeparts::SegmentCombo : new QComboBox;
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
    return row;
}

void OverviewPage::buildDetailsFoot(QVBoxLayout *more) {
    auto *bottom = new QHBoxLayout;
    hint_ = new QLabel(tr("Results reflect available logs and measurements, not a complete hardware test. "
                            "Details remain available for troubleshooting."));
    hint_->setWordWrap(true);
    hint_->setProperty("tone", "muted");
    more->addWidget(hint_);
    tools_ = new QPushButton(tr("Browse System Tools"));
    glyphs::button(tools_, "wrench");
    tools_->setToolTip(tr("Open the searchable tool directory without running any diagnostic."));
    connect(tools_, &QPushButton::clicked, this, [this] { Q_EMIT openPage(QStringLiteral("tools")); });
    bottom->addWidget(tools_);
    report_ = new QPushButton(tr("Diagnostic report…"));
    glyphs::button(report_, "note");
    connect(report_, &QPushButton::clicked, this, &OverviewPage::report);
    bottom->addWidget(report_);
    bottom->addStretch();
    more->addLayout(bottom);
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
        const QStringList configured{st.value(QStringLiteral("backup/config_dir"), QDir::homePath() + QStringLiteral("/Backups/centurion")).toString(),
                                     st.value(QStringLiteral("backup/system_dir"), QStringLiteral("/")).toString()};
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
    recommendedTarget_ = overviewcards::target(id);
    recommendButton_->setVisible(true);
    recommendation_->setText(tr("Suggested next step: %1").arg(overviewcards::advice(id)));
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
        const auto place = [](const QJsonObject &c) {
            const auto areas = overviewcards::all();
            const auto *area = overviewcards::find(c.value(QStringLiteral("id")).toString());
            return area ? area - areas.data() : std::ptrdiff_t(areas.size());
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
    for (const QJsonObject &c : std::as_const(sorted)) cards_.append(classicCard(c));
    layoutCards();
    scheduleCardLayout();
}

QFrame *OverviewPage::classicCard(const QJsonObject &c) {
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
    auto *title = new QLabel(overviewcards::title(id));
    QFont titleFont = title->font();
    titleFont.setBold(true);
    title->setFont(titleFont);
    title->setWordWrap(true);
    title->setTextFormat(Qt::PlainText);
    head->addWidget(title, 1);
    const bool acknowledged = c.value(QStringLiteral("acknowledged")).toBool();
    auto *tag = new QLabel(stateWord(c));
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
        toggle->setAccessibleName(tr("Details for %1").arg(overviewcards::title(id)));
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
    auto *body = new QLabel(overviewcards::body(c));
    body->setObjectName(QStringLiteral("healthCardBody"));
    body->setWordWrap(true);
    body->setTextFormat(Qt::PlainText);
    body->setProperty("tone", "dim");
    detailLayout->addWidget(body);
    auto *buttons = new QHBoxLayout;
    buttons->addStretch(1);
    if (level > kOk && !acknowledged) {
        auto *reviewed = reviewButton(c);
        glyphs::button(reviewed, "ok");
        if (!reviewed->isEnabled()) {
            auto *reason = new QLabel(reviewed->accessibleDescription());
            reason->setObjectName(QStringLiteral("healthReviewUnavailable"));
            reason->setWordWrap(true);
            reason->setProperty("tone", "muted");
            detailLayout->addWidget(reason);
        }
        buttons->addWidget(reviewed);
    }
    if (canReopen(c)) buttons->addWidget(reopenButton(id));
    auto *show = new QPushButton(tr("View details"));
    glyphs::button(show, "list");
    const QString target = overviewcards::target(id);
    connect(show, &QPushButton::clicked, this, [this, target] { Q_EMIT openPage(target); });
    buttons->addWidget(show);
    detailLayout->addLayout(buttons);
    return card;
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
    const auto *area = overviewcards::find(id);
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("healthCard"));
    if (!acknowledged && level > kOk) {
        card->setProperty("tint", area ? area->tint : "");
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
    col->addWidget(new dials::GlyphTile(QString::fromLatin1(area ? area->picture : "note"), 44), 0, Qt::AlignHCenter);
    centred(overviewcards::title(id))->setProperty("role", "groupTitle");
    auto *figure = centred(overviewcards::figure(c));
    figure->setObjectName(QStringLiteral("healthCardFigure"));
    figure->setProperty("role", "tileValue");
    // A longer figure is set smaller, so that it stays on one line in the reference window.
    if (figure->text().size() > 18) figure->setStyleSheet(QStringLiteral("font-size: 13pt;"));
    auto *tag = new QLabel(stateWord(c));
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
    const auto facts = overviewcards::facts(c);
    auto *body = centred(overviewcards::body(c));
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
        auto *reviewed = reviewButton(c);
        if (!reviewed->isEnabled()) {
            auto *reason = centred(reviewed->accessibleDescription());
            reason->setObjectName(QStringLiteral("healthReviewUnavailable"));
            reason->setProperty("tone", "muted");
        }
        col->addWidget(reviewed);
    }
    if (canReopen(c)) col->addWidget(reopenButton(id));
    auto *show = new QPushButton(tr("View details"));
    show->setAccessibleName(tr("Details for %1").arg(overviewcards::title(id)));
    connect(show, &QPushButton::clicked, this, [this, target = overviewcards::target(id)] { Q_EMIT openPage(target); });
    col->addWidget(show);
    return card;
}

/// "Mark reviewed" of a card, off with the reason as its description where the finding cannot be reviewed.
QPushButton *OverviewPage::reviewButton(const QJsonObject &card) {
    auto *button = new QPushButton(tr("Mark reviewed"));
    button->setObjectName(QStringLiteral("healthMarkReviewed"));
    if (card.value(QStringLiteral("id")).toString() == QLatin1String("unclean") && !uncleanReviewTime(card)) {
        button->setAccessibleDescription(tr("A valid shutdown event time is required to mark this warning as reviewed."));
        button->setEnabled(false);
    }
    connect(button, &QPushButton::clicked, this, [this, card] { markReviewed(card); });
    return button;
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
                        tr("Are you sure you want to mark this warning as reviewed?\n%1").arg(overviewcards::title(id)),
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

QString OverviewPage::levelWord(int level) {
    if (level == kAttention) return tr("Needs attention");
    if (level == kWatch) return tr("Review");
    if (level == kOk) return tr("Normal");
    return tr("Not checked");
}

QString OverviewPage::stateWord(const QJsonObject &card) {
    const int level = card.value(QStringLiteral("level")).toInt(kNoData);
    if (!card.value(QStringLiteral("acknowledged")).toBool()) return levelWord(level);
    return level > kOk ? tr("Reviewed · %1").arg(levelWord(level)) : tr("Reviewed");
}
