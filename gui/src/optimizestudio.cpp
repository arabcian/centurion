// Frame, plans, forecast and writing. What the four views show is in optimizeviews.cpp.
#include "optimizestudio.h"

#include "bootadvisor.h"
#include "consolelog.h"
#include "diagsources.h"
#include "effectadvice.h"
#include "draftidentity.h"
#include "int64spinbox.h"
#include "integerunits.h"
#include "knobcatalog.h"
#include "knobrow.h"
#include "optimizeparts.h"
#include "privileged.h"
#include "theme.h"
#include "trialbar.h"
#include "tunerail.h"
#include "tuneoutcome.h"
#include "tuneissues.h"
#include <unistd.h>
#include "unlock.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QShortcut>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTextDocumentFragment>
#include <QUrl>
#include <QVBoxLayout>

using namespace optimizeparts;
using tuneplan::Change;
using tuneplan::Plan;

namespace optimizestudio {

static constexpr int TRIAL_MS = 20000, FORECAST_WAIT_MS = 400, FORECAST_LIMIT_MS = 120000, SAID_MS = 10000;
static constexpr int ROOMY = 1500, SIDE_PANEL = 1240, NAMES = 1000;  // widths from which the side panels are wide, both there, named
static constexpr int ROW = 34;  // the height of all three parts of the row with the tabs
static const QString SIGNATURE = QStringLiteral("/var/lib/centurion/signature.json");

/// Holds the panel beside the list while a narrow window has no room for it.
class SidePopup final : public QFrame {
public:
    SidePopup(QWidget *parent, std::function<void()> gone) : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint), gone_(std::move(gone)) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName(QStringLiteral("tunePopup"));
        setAttribute(Qt::WA_StyledBackground);
    }
protected:
    void hideEvent(QHideEvent *e) override { if (gone_) std::exchange(gone_, nullptr)(); QFrame::hideEvent(e); }
private:
    std::function<void()> gone_;
};

Page::Page(OptimizeTab *tab, QTabWidget *pages, const Loan &loan) : QWidget(tab), tab_(tab), pages_(pages), loan_(loan) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(theme::GAP_S);
    root->addWidget(buildBand());
    root->addWidget(buildTabRow());

    left_ = new QStackedWidget;
    middle_ = new QStackedWidget;
    right_ = new QStackedWidget;
    for (QStackedWidget *s : {left_, middle_, right_}) s->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    // The order of the views is the order of the pages.
    settings_ = buildSettings();
    middle_->addWidget(settings_);
    middle_->addWidget(buildAutotune());
    middle_->addWidget(buildPresets());
    middle_->addWidget(buildHistory());
    buildPages();
    middle_->addWidget(pagesHost_);
    middle_->addWidget(measurements_);
    leftPanel_ = panel(left_);
    middlePanel_ = panel(middle_, 0);
    rightPanel_ = panel(right_, 0);
    rightLayout_ = static_cast<QVBoxLayout *>(rightPanel_->layout());
    auto *work = new QHBoxLayout;
    work->setSpacing(theme::GAP_M);
    work->addWidget(leftPanel_);
    work->addWidget(middlePanel_, 1);
    work->addWidget(rightPanel_);
    root->addLayout(work, 1);

    bar_ = new Bar;
    connect(bar_->primary, &QPushButton::clicked, this, &Page::act);
    connect(bar_->first, &QPushButton::clicked, this, [this] { actSide(0); });
    connect(bar_->second, &QPushButton::clicked, this, [this] { actSide(1); });
    bar_->onLink([this](const QString &to) { link(to); });
    root->addWidget(bar_);

    for (QTimer *t : {&updateTimer_, &forecastTimer_, &sayTimer_, &draftTimer_}) t->setSingleShot(true);
    updateTimer_.setInterval(0);
    connect(&updateTimer_, &QTimer::timeout, this, &Page::update_);
    forecastTimer_.setInterval(FORECAST_WAIT_MS);
    connect(&forecastTimer_, &QTimer::timeout, this, &Page::forecastNow);
    connect(&sayTimer_, &QTimer::timeout, this, [this] { said_.clear(); updateBars(); });
    draftTimer_.setInterval(1500);
    connect(&draftTimer_, &QTimer::timeout, this, &Page::saveDraft);
    trialTimer_.setInterval(250);
    connect(&trialTimer_, &QTimer::timeout, this, [this] {
        updateBars();
        // The helper takes the values back by itself; its next answer says that it did.
        if (trialDeadline_ - TrialBar::nowMs() < -1200) tab_->refresh();
    });
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, &Page::updateSoon);
    auto *refresh = new QShortcut(QKeySequence(Qt::Key_F5), this);
    connect(refresh, &QShortcut::activated, tab_, &OptimizeTab::refreshDebugfs);
    auto *find = new QShortcut(QKeySequence::Find, this);
    connect(find, &QShortcut::activated, this, [this] { search_->setFocus(); search_->selectAll(); });
    setView(View::Settings);
}

Page::~Page() {
    if (asking_) { asking_->disconnect(this); asking_->kill(); }
    if (popup_) popup_->disconnect();
}

// ── frame ───────────────────────────────────────────────────────────────────

QWidget *Page::panel(QWidget *content, int margin) {
    auto *frame = new QFrame;
    frame->setObjectName(QStringLiteral("tunePanel"));
    auto *box = new QVBoxLayout(frame);
    box->setContentsMargins(margin, margin, margin, margin);
    box->addWidget(content);
    return frame;
}

QWidget *Page::buildBand() {
    ring_ = new dials::Ring(theme::INFO, 54);
    head_ = new pageparts::TwoLines;
    head_->setProperty("role", "title");
    head_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    head_->setTextFormat(Qt::PlainText);
    sub_ = new QLabel;
    sub_->setProperty("role", "sensorDetail");
    sub_->setTextFormat(Qt::RichText);
    sub_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    connect(sub_, &QLabel::linkActivated, this, &Page::link);
    auto *words = new QWidget;
    auto *column = new QVBoxLayout(words);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(1);
    column->addWidget(head_);
    column->addWidget(sub_);
    auto *left = new QWidget;
    auto *row = new QHBoxLayout(left);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(theme::GAP_M);
    row->addWidget(ring_);
    row->addWidget(words, 1);
    balance_ = new Balance([this] { tab_->openCalibration(false); });
    undo_ = new ShortKey(tr("Undo last change"));
    glyphs::button(undo_, "undo");
    connect(undo_, &QPushButton::clicked, this, &Page::undoLast);
    stock_ = new ShortKey(tr("Back to stock"));
    glyphs::button(stock_, "history");
    auto *menu = new QMenu(stock_);
    auto *all = menu->addAction(tr("Everything Centurion changed"), this, [this] {
        tab_->restoreAll(tab_->state_.value(QStringLiteral("refcount")).toInt() > 0);
    });
    menu->setDefaultAction(all);
    menu->addAction(tr("Write every setting as it was at boot…"), tab_, &OptimizeTab::returnToBootDefaults);
    menu->setToolTipsVisible(true);
    all->setToolTip(tr("Writes back the value every changed setting had before Centurion touched it."));
    stock_->setMenu(menu);
    stock_->setToolTip(tr("The ways back to the values this computer started with."));
    band_ = new Trio(left, balance_, pageparts::strip({undo_, stock_}), 78, 18);
    band_->setObjectName(QStringLiteral("tuneBand"));
    band_->setCentreFloor(balance_->minimumSizeHint().width());
    return band_;
}

QWidget *Page::buildTabRow() {
    search_ = new QLineEdit;
    search_->setObjectName(QStringLiteral("optimizeSettingSearch"));
    search_->setProperty("pill", true);
    search_->setClearButtonEnabled(true);
    connect(search_, &QLineEdit::textChanged, this, [this] {
        switch (view_) {
        case View::Autotune:
            if (evidence_ && !search_->text().isEmpty()) { evidence_ = 0; setView(View::Autotune); }
            else fillReport();
            break;
        case View::Presets: presetKeysSignature_.clear(); update_(); break;
        case View::History: fillHistory(true); break;
        case View::Settings: if (page_ >= 0) page_ = -1; setView(View::Settings); listRows(false); break;
        }
    });
    connect(search_, &QLineEdit::returnPressed, this, [this] {
        if (view_ == View::Settings && !listed_.isEmpty() && rows_.contains(chosen_)) reveal(chosen_);
    });
    tabs_ = new QTabBar;
    tabs_->setExpanding(false);
    tabs_->setUsesScrollButtons(false);
    tabs_->setDrawBase(false);
    tabs_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    for (const QString &name : {tr("Settings"), tr("Autotune"), tr("Presets"), tr("History")}) tabs_->addTab(name);
    connect(tabs_, &QTabBar::currentChanged, this, [this](int i) { setView(View(i)); });
    levels_ = new Segments({tr("Essential"), tr("Changed"), tr("All")}, [this](int i) { setLevel(Level(i)); });
    // At the right of the tabs stands what the view offers as a whole, always at one place and in one size.
    slot_ = new QStackedWidget;
    slot_->setObjectName(QStringLiteral("tuneSlots"));
    slot_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    slot_->setFixedHeight(ROW);
    slot_->addWidget(levels_);
    levels_->setToolTip(tr("Essential: the settings most people need, and those that matter on this computer.\nChanged: waiting and away from stock, in every group.\nAll: everything this computer offers."));
    details_ = new ShortKey(tr("Details"));
    glyphs::button(details_, "lens");
    details_->hide();
    connect(details_, &QPushButton::clicked, this, [this] { showSide(details_); });
    auto *left = new QWidget;
    auto *row = new QHBoxLayout(left);
    row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(search_);
    row->addStretch(1);
    search_->setFixedHeight(ROW);
    details_->setFixedHeight(ROW);
    return new Trio(left, tabs_, pageparts::strip({slot_, details_}), std::max(38, tabs_->sizeHint().height()));
}

void Page::resizeEvent(QResizeEvent *e) { QWidget::resizeEvent(e); arrange(); }
void Page::showEvent(QShowEvent *e) { QWidget::showEvent(e); arrange(); update_(); forecastSoon(); }

/// Two equal panels beside the middle one in every view, so that whatever stands in the middle of it stands on the
/// axis of the page: under the four boxes and the tabs, over the primary key.
void Page::arrange() {
    // The longest key of the panel at the right decides with the font how narrow it can be.
    const int key = loan_.weights ? loan_.weights->sizeHint().width() + 2 * 14 + 4 : 0;
    const int side = std::max(width() >= ROOMY ? 264 : 212, key);
    const bool room = width() >= SIDE_PANEL, names = width() >= NAMES;
    leftPanel_->setFixedWidth(names ? side : 64);
    leftPanel_->layout()->setContentsMargins(names ? 8 : 6, 8, names ? 8 : 6, 8);
    rightPanel_->setFixedWidth(side);
    rightPanel_->setVisible(room);
    details_->setVisible(!room);
    const int beside = std::max(0, (width() - tabs_->sizeHint().width()) / 2 - theme::GAP_M);
    search_->setFixedWidth(names ? side : std::min(170, beside));
    const auto free = [&] { return beside - details_->sizeHint().width() - theme::GAP_S; };
    details_->setShort(false);
    if (free() < 150) details_->setShort(true);
    slot_->setFixedWidth(room ? side : std::clamp(free(), 48, 236));
    // Both names or none.
    const bool words = undo_->whole().width() + stock_->whole().width() + theme::GAP_S <= band_->sideRoom();
    for (ShortKey *key : {undo_, stock_}) key->setShort(!words);
    if (room && popup_) popup_->close();
    fitSub();
}

/// A line without links ends in “…” where the four boxes begin. One with links first loses what follows the last link; the
/// links stay whole, so that they can be pressed.
void Page::fitSub() {
    const bool links = subText_.contains(QLatin1Char('<'));
    const QString all = QTextDocumentFragment::fromHtml(subText_).toPlainText();
    QFont strong = sub_->font();
    strong.setBold(true);  // as the links are
    const bool cut = QFontMetrics(strong).horizontalAdvance(all) > sub_->width();
    QString linked = subText_;
    if (links && cut)
        if (const auto tail = linked.lastIndexOf(QStringLiteral(" · ")); tail > linked.lastIndexOf(QStringLiteral("</a>"))) linked.truncate(tail);
    sub_->setToolTip(!subTip_.isEmpty() ? subTip_ : cut ? all : QString());
    const QString text = links ? linked : QFontMetrics(sub_->font()).elidedText(QTextDocumentFragment::fromHtml(subText_).toPlainText(), Qt::ElideRight, std::max(60, sub_->width())).toHtmlEscaped();
    if (sub_->text() != text) sub_->setText(text);
}

void Page::showSide(QWidget *from) {
    if (popup_ || rightPanel_->isVisible()) return;
    auto *box = new SidePopup(this, [this] { rightLayout_->addWidget(right_); right_->show(); });
    popup_ = box;
    auto *l = new QVBoxLayout(box);
    l->setContentsMargins(0, 0, 0, 0);
    l->addWidget(right_);
    right_->show();
    const int h = std::min(620, middlePanel_->height());
    box->setFixedSize(300, h);
    const QPoint at = middlePanel_->mapToGlobal(QPoint(middlePanel_->width() - 300 - 24, 0));
    const int y = from ? std::clamp(from->mapToGlobal(QPoint(0, from->height())).y() + 4, at.y(), at.y() + middlePanel_->height() - h) : at.y();
    box->move(at.x(), y);
    box->show();
}

void Page::setView(View view) {
    view_ = view;
    { const QSignalBlocker b(tabs_); tabs_->setCurrentIndex(int(view)); }
    left_->setCurrentIndex(int(view));
    slot_->setCurrentIndex(int(view));
    const bool page = view == View::Settings && page_ >= 0, report = view == View::Autotune && evidence_ == 1, games = view == View::Autotune && evidence_ == 2;
    levels_->setEnabled(!page);  // they choose among the settings; the other pages have none to choose from
    if (page) pages_->setCurrentIndex(page_);
    if (report)
        for (int i = 0; i < pages_->count(); ++i) if (pages_->widget(i)->property("calibrationReportTab").toBool()) pages_->setCurrentIndex(i);
    pagesHost_->layout()->setContentsMargins(report ? theme::GAP_M : 0, report ? theme::GAP_S : 0, report ? theme::GAP_M : 0, report ? theme::GAP_M : 0);
    middle_->setCurrentWidget(page || report ? pagesHost_ : games ? measurements_ : middle_->widget(int(view)));
    right_->setCurrentWidget(page ? pageSide_ : report ? reportSide_ : games ? gamesSide_ : right_->widget(int(view)));
    if (page) showPage();
    if (report) showCalibration();
    const QString hint = view == View::Presets ? tr("Find a preset") : view == View::History ? tr("Find a setting in the history") : view == View::Autotune ? tr("Find a setting in the proposal") : tr("Find a setting or a problem");
    if (search_->placeholderText() != hint) {
        const QSignalBlocker b(search_);
        search_->clear();
        search_->setPlaceholderText(hint);
        search_->setAccessibleName(hint);
        if (view == View::Settings) listRows(false);
    }
    if (view == View::History) loadHistory();
    arrange();
    update_();
}

void Page::updateSoon() { if (!updateTimer_.isActive()) updateTimer_.start(); }

void Page::update_() {
    updateTimer_.stop();
    if (!isVisible()) { updateBars(); forecastSoon(); return; }
    loadHistory();
    fillGroups();
    if (view_ == View::Settings && page_ < 0) { listRows(true); about(); }
    if (view_ == View::Settings && page_ >= 0) showPage();
    if (view_ == View::Autotune) { fillGoals(); fillReport(); if (evidence_ == 1) showCalibration(); if (evidence_ == 2) aboutMeasurements(); }
    if (view_ == View::Presets) { fillPresets(); fillPreset(); }
    if (view_ == View::History) fillHistory();
    updateBand();
    updateBars();
    forecastSoon();
}

QString Page::ago(qint64 when) {
    const qint64 s = std::max<qint64>(0, QDateTime::currentSecsSinceEpoch() - when);
    if (s < 90) return tr("just now");
    if (s < 90 * 60) return tr("%1 min ago").arg((s + 30) / 60);
    if (s < 36 * 3600) return tr("%1 h ago").arg((s + 1800) / 3600);
    return QDateTime::fromSecsSinceEpoch(when).toString(QStringLiteral("d MMM"));
}

void Page::updateBand() {
    const QJsonObject &state = tab_->state_;
    const bool unknown = state.value("unknown").toBool() || tab_->helperMissing_, active = state.value("active").toBool();
    const int count = active ? int(state.value("keys").toArray().size()) : 0, games = state.value("refcount").toInt();
    const QString preset = state.value("preset").toString();
    int off = 0;  // away from stock on this page, whoever did it
    bool byHand = false;
    const QJsonObject held = preset.isEmpty() ? QJsonObject() : tab_->presetObject(preset).value("values").toObject();
    for (const Row &r : std::as_const(tab_->rows_)) {
        if (!r.available || !away(r)) continue;
        ++off;
        if (!held.isEmpty() && state.value("keys").toArray().contains(r.key) && !held.contains(r.key)) byHand = true;
    }
    QString head, sub;
    if (!trial_.isEmpty()) {
        head = trialCount_ > 0 ? tr("Trying: %n new setting(s)", nullptr, trialCount_) : tr("Trying new settings");
        sub = tr("Keep them if everything runs well. Are sound, picture and mouse smooth?");
    } else if (tab_->helperMissing_) {
        head = tr("The helper is not installed");
        sub = tr("Expected at %1. Run install.sh or the ebuild.").arg(OptimizeTab::helperPathForDescribe());
    } else if (unknown) {
        head = tr("The saved originals cannot be read");
        sub = tr("Do not assume that the system runs with its original values.");
    } else if (games > 0) {
        head = preset.isEmpty() ? tr("Game mode") : tr("Game mode: %1").arg(preset);
        sub = tr("Taken back when the game closes");
    } else if (!active) {
        head = tr("Everything is at its stock value");
        sub = tr("Centurion changes no setting");
    } else {
        head = preset.isEmpty() ? tr("%n setting(s) changed by hand", nullptr, count) : byHand ? tr("%1, changed by hand").arg(preset) : tr("%1 is active").arg(preset);
        sub = tr("%n setting(s) away from stock", nullptr, std::max(off, count));
        if (drift_.isEmpty() && refused_.isEmpty() && !tab_->readbackStale_) sub += tr(", all in place");
        const auto newest = std::find_if_not(history_.cbegin(), history_.cend(), tunehistory::isVerification);
        if (newest != history_.cend() && newest->boot == diagsrc::bootId()) {
            static const char *const WHO[] = {"", QT_TR_NOOP("by hand"), QT_TR_NOOP("by Autotune"), QT_TR_NOOP("by a scene"), QT_TR_NOOP("by game mode"), QT_TR_NOOP("at boot"), QT_TR_NOOP("by the guard")};
            sub += QStringLiteral(" · ") + ago(newest->when) + QStringLiteral(", ") + tr(WHO[int(tunehistory::who(*newest))]);
        }
    }
    sub = sub.toHtmlEscaped();
    if (trial_.isEmpty() && !unknown) {
        if (!drift_.isEmpty()) {
            sub = QStringLiteral("<span style='color:%1'>%2</span> · %3 · %4").arg(QLatin1String(theme::WARN),
                tr("Another program changed %n setting(s) afterwards", nullptr, int(drift_.size())).toHtmlEscaped(), linked(QStringLiteral("drift"), tr("Show")), linked(QStringLiteral("reapply"), tr("Apply again")));
        } else if (const auto n = tab_->reportedConflicts_.size(); n && games <= 0)
            sub = tr("%n conflict(s)", nullptr, int(n)).toHtmlEscaped() + QStringLiteral(" · ") + linked(QStringLiteral("conflicts"), tr("Show")) + QStringLiteral(" · ") + sub;
    }
    head_->setText(head);
    subText_ = sub;
    subTip_ = !drift_.isEmpty() ? tab_->reportedDrift_.join(QLatin1Char('\n')) + (culprits_.isEmpty() ? QString() : QStringLiteral("\n") + tr("Running or enabled: %1").arg(culprits_)) : QString();
    fitSub();
    ring_->setInk(unknown ? theme::DANGER : active ? theme::INFO : theme::OK);
    int offered = 0;
    for (const Row &r : std::as_const(tab_->rows_)) offered += r.available;
    ring_->setValue(unknown || !offered ? std::nullopt : std::optional(active ? std::max(0.03, double(count) / offered) : 1.0), unknown ? QStringLiteral("—") : QString::number(count));
    ring_->setAccessibleName(tr("%n setting(s) changed", nullptr, count));
    const int last = tunehistory::last(history_, diagsrc::bootId());
    const bool idle = !tab_->busy_ && trial_.isEmpty() && !unknown && !calibrating();
    undo_->setEnabled(idle && last >= 0 && games <= 0);
    undo_->setToolTip(last < 0 ? tr("Nothing was changed since this boot.") : tr("Takes back: %1 (%n setting(s)). This can be undone as well.", nullptr, int(history_.at(last).changes.size())).arg(recordTitle(history_.at(last))));
    stock_->setEnabled(idle);
    stock_->menu()->actions().first()->setEnabled(active);
}

// ── rows and values ─────────────────────────────────────────────────────────

QString Page::title(const Row &r) const {
    const QString known = knobcatalog::title(r.key);
    return known.isEmpty() ? OptimizeTab::shortLabel(r) : known;
}
QString Page::brief(const Row &r) const {
    const QString known = knobcatalog::brief(r.key);
    if (!known.isEmpty()) return known;
    const qsizetype end = r.help.indexOf(QStringLiteral(". ")), line = r.help.indexOf(QLatin1Char('\n'));
    return r.help.left(std::min(end < 0 ? r.help.size() : end, line < 0 ? r.help.size() : line)).trimmed();
}
QString Page::titleOf(const QString &key) const {
    const Row *r = tab_->row(key);
    const QString known = knobcatalog::title(key);
    return r ? title(*r) : known.isEmpty() ? key : known;
}

QString Page::text(const QJsonValue &v) {
    return v.isBool() ? QString::fromLatin1(v.toBool() ? "1" : "0") : v.isDouble() ? QString::number(v.toVariant().toLongLong()) : v.toString();
}
QJsonValue Page::typed(const Row &r, const QString &raw) const {
    if (raw.isEmpty()) return QJsonValue::Null;
    bool ok = false;
    qint64 n = r.kind == QLatin1String("int") ? raw.toLongLong(&ok) : 0;
    if (ok && n >= 0 && r.key.startsWith("blk.") && r.key.endsWith(".read_ahead_kb")) {
        const auto step = sysconf(_SC_PAGESIZE) / 1024;
        if (step > 0) n -= n % step;
    }
    return ok ? QJsonValue(n) : QJsonValue(raw);
}

/// The way the editor writes it: a translated choice, or a number with its unit.
QString Page::shown(const Row &r, const QString &raw) const {
    if (raw.isEmpty()) return {};
    if (raw == OptimizeTab::STOCK) return tr("stock");
    for (const auto &o : r.options)
        if (o.value == raw) return QCoreApplication::translate("OptimizationOptions", o.label.toUtf8().constData());
    bool ok = false;
    const qint64 n = raw.toLongLong(&ok);
    if (r.kind != QLatin1String("int") || !ok) return QCoreApplication::translate("OptimizationOptions", raw.toUtf8().constData());
    const QByteArray key = r.key.toUtf8();
    return Int64SpinBox::friendly(n, OptimizeTab::inBytes(r.key), integerunits::timeUnitForKey({key.constData(), std::size_t(key.size())}));
}
QString Page::shownOf(const QString &key, const QJsonValue &value) const {
    const Row *r = tab_->row(key);
    return r ? shown(*r, text(value)) : text(value);
}

/// What the setting goes back to: the value saved before Centurion's first write, for one it never wrote the value
/// of this boot, else what stands there now.
QString Page::stockOf(const Row &r) const {
    const auto clean = [&](const QString &v) { return OptimizeTab::ccdRole(r.key) ? tab_->canonicalCcd(v) : v; };
    const bool held = tab_->state_.value("keys").toArray().contains(r.key);
    if (held) if (const QString v = text(tab_->state_.value("originals").toObject().value(r.key)); !v.isEmpty()) return clean(v);
    if (const QString v = text(tab_->baselineValues_.value(r.key)); !v.isEmpty()) return clean(v);
    return held ? QString() : r.current;
}

bool Page::pending(const Row &r) const { return r.include && r.include->isChecked() && r.available; }
bool Page::away(const Row &r) const {
    if (tab_->state_.value("keys").toArray().contains(r.key)) return true;
    const QString stock = stockOf(r);
    return !r.userSwitch && !stock.isEmpty() && !r.current.isEmpty() && !tuneplan::same(typed(r, stock), typed(r, r.current));
}
int Page::pendingCount(const QString &home) const {
    return int(std::count_if(tab_->rows_.cbegin(), tab_->rows_.cend(), [&](const Row &r) { return r.home == home && pending(r); }));
}

knobs::Known Page::known(const QString &key, const QString &value, const QString &stock) const {
    using K = knobs::Known;
    if (table_.isEmpty()) return {forecast_.state == Forecast::NotCalibrated || forecast_.state == Forecast::Idle || measuredRows_ == 0 ? K::NoCalibration : K::NotMeasured, {}};
    if (owner_.contains(key)) return {K::Grouped, {}};
    const auto values = table_.constFind(key);
    if (values == table_.cend() || value.isEmpty()) return {K::NotMeasured, {}};
    if (value == stock) {
        K none{K::Measured, {}};
        for (const auto &effects : *values) for (std::size_t i = 0; i < effects.size(); ++i) if (effects[i]) none.effects[i] = effectwords::Effect{};
        return none;
    }
    const auto it = values->constFind(value);
    return it == values->cend() ? K{K::NotMeasured, {}} : K{K::Measured, *it};
}
bool Page::strong(const QString &key) const {
    for (const auto &effects : table_.value(key)) for (const auto &e : effects)
        if (e && std::abs(effectwords::judge(*e, effectwords::KNOB).arrows) >= 2) return true;
    return false;
}

void Page::rowsReplaced() {
    // The switch belongs to the tab and outlives the rows.
    if (wireless_) { list_->forget(wireless_); wireless_->setParent(this); wireless_->hide(); }
    for (knobs::Row *w : std::as_const(rows_)) w->deleteLater();
    list_->clear();
    for (knobs::List *l : std::as_const(homeLists_)) l->clear();
    rows_.clear();
    listed_.clear();
    aboutSignature_.clear();
    if (group_.isEmpty() || std::none_of(tab_->rows_.cbegin(), tab_->rows_.cend(), [this](const Row &r) { return r.group == group_ && r.home.isEmpty(); })) {
        group_.clear();
        for (const Row &r : std::as_const(tab_->rows_)) if (r.available && r.home.isEmpty()) { group_ = r.group; break; }
    }
    if (page_ >= pages_->count()) page_ = -1;
    pageSignature_.clear();
    groups_->clear();
    setView(view_);
    buildShownHomes();
}

/// The System tools pages get their rows when they are looked at.
void Page::buildShownHomes() {
    for (auto it = homeBars_.cbegin(); it != homeBars_.cend(); ++it) {
        if (!it.value()->isVisible()) continue;
        for (int i = 0; i < tab_->sections_.size(); ++i) if (tab_->sections_.at(i).home == it.key()) tab_->buildSection(i);
    }
}

void Page::buildEditors(int section) {
    const QString home = tab_->sections_.at(section).home;
    knobs::List *list = home.isEmpty() ? list_ : homeLists_.value(home);
    if (!list) return;
    for (Row &r : tab_->rows_) {
        if (r.section != section || r.include) continue;
        const QString key = r.key;
        r.include = new QCheckBox(list->host());
        r.include->hide();
        QWidget *editor = tab_->makeEditor(r, list->host());
        if (r.spin) r.spin->setFriendly(true);
        auto *row = new knobs::Row(editor, list->host());
        row->hide();
        rows_.insert(key, row);
        connect(r.include, &QCheckBox::toggled, this, [this, key] {
            if (Row *x = tab_->row(key)) rowChanged(*x);
            tab_->applyShadows();
            updateSoon();
            draftTimer_.start();
        });
        connect(row, &knobs::Row::picked, this, [this, key](bool pressed) { choose(key, pressed); });
        connect(row, &knobs::Row::undoPressed, this, [this, key] { undoRow(key); });
        tab_->updateRow(r, r.last);
    }
    if (!home.isEmpty()) arrangeHome(home);
}

void Page::rowChanged(OptimizeTab::Row &r) {
    knobs::Row *w = rows_.value(r.key);
    if (!w) return;
    const QString stock = stockOf(r), value = pending(r) ? tab_->editorValue(r) : r.current;
    knobs::Face f;
    f.title = title(r);
    f.brief = !r.shadowedBy.isEmpty() ? tr("Decided by “%1”").arg(r.shadowedBy)
            : (r.open || (r.current == OptimizeTab::MIXED && !f.staged)) && !tab_->narrower(r.key).isEmpty() ? tr("Set one by one, by the settings of each CCD or device") : brief(r);
    f.stock = shown(r, stock);
    f.live = shown(r, r.current);
    f.caution = r.caution || !r.conflict.isEmpty() || refused_.contains(r.key);
    f.staged = pending(r);
    f.chosen = r.home.isEmpty() && r.key == chosen_;
    f.undo = f.staged || r.open || away(r);
    f.dim = !r.available || !r.shadowedBy.isEmpty();
    // A System tools page has no panel that explains the setting.
    if (!r.home.isEmpty()) f.advice = effectadvice::lines(r.effects, r.current, [&r, this](const QString &v) { return shown(r, v); }).join(QLatin1Char('\n'));
    f.known = known(r.key, value, stock);
    w->setFace(f);
}

void Page::refreshed() {
    buildShownHomes();
    for (Row &r : tab_->rows_) if (r.include) rowChanged(r);
    if (draft_ < 0 && !tab_->rows_.isEmpty() && !tab_->readbackStale_) draft_ = int(draftValues().size());
    updateSoon();
}

void Page::stage(const QString &key, const QString &value) {
    Row *r = tab_->row(key);
    if (!r) return;
    tab_->buildSection(r->section);
    r = tab_->row(key);
    if (!r->include || !(tab_->validFor(*r, value) || (value == OptimizeTab::STOCK && tab_->ownStock(*r))) || !tab_->setEditorValue(*r, value)) return;
    edited(*r);
}
void Page::edited(OptimizeTab::Row &r) {
    // "Mixed" writes nothing itself: it hands the setting to the narrower ones and takes back a waiting value for all.
    r.open = r.combo && tab_->editorValue(r) == OptimizeTab::MIXED && r.current != OptimizeTab::MIXED;
    r.touched = !r.open && tab_->differs(r);
    if (r.include->isChecked() == r.touched) { rowChanged(r); updateSoon(); draftTimer_.start(); }  // no signal: the same switch, another value
    r.include->setChecked(r.touched);
}
void Page::unstage(const QString &key) {
    Row *r = tab_->row(key);
    if (!r || !r->include) return;
    r->touched = r->open = false;
    if (!tab_->setEditorValue(*r, r->current) && r->spin) tab_->setEditorValue(*r, stockOf(*r));
    r->include->setChecked(false);
    rowChanged(*r);
}
void Page::undoRow(const QString &key) {
    const Row *r = tab_->row(key);
    if (!r) return;
    if (pending(*r) || r->open) { unstage(key); return; }
    const QString stock = tab_->ownStock(*r) ? OptimizeTab::STOCK : stockOf(*r);
    if (stock.isEmpty()) say(tr("The stock value of this setting is not known."), theme::WARN, SAID_MS);
    else stage(key, stock);
}

// ── plans ───────────────────────────────────────────────────────────────────

/// `whole`: for a plan that describes the whole state: then whatever Centurion changed goes back, on any page.
tuneplan::System Page::system(bool whole) const {
    tuneplan::System out;
    out.reserve(tab_->rows_.size());
    const QJsonArray held = tab_->state_.value("keys").toArray();
    QSet<QString> changed;
    for (const auto &k : held) changed.insert(k.toString());
    for (const Row &r : std::as_const(tab_->rows_)) {
        const QString now = OptimizeTab::ccdRole(r.key) ? tab_->canonicalCcd(r.current) : r.current;
        const bool lost = r.storageBound && (r.storageInstance.isEmpty() || r.cached);
        out.insert(r.key, {typed(r, now), typed(r, stockOf(r)), changed.contains(r.key), r.available, r.caution || r.hotplug,
                           !whole && (r.userSwitch || lost || !r.home.isEmpty()), false, !now.isEmpty() && !tab_->validFor(r, now)});
    }
    return out;
}

Plan Page::rowsPlan(const QString &home) const {
    Plan plan;
    for (const Row &r : std::as_const(tab_->rows_)) {
        if (r.home != home || !pending(r) || !r.shadowedBy.isEmpty()) continue;
        if (const QString v = tab_->editorValue(r); v == OptimizeTab::STOCK) plan.targets.append({r.key, {}, true});
        else if (tab_->validFor(r, v)) plan.targets.append({r.key, typed(r, v)});
    }
    return plan;
}
Plan Page::viewPlan() const {
    switch (view_) {
    case View::Settings: return rowsPlan({});
    case View::Autotune: return reportPlan();
    case View::Presets: return presetPlan(preset_);
    case View::History: break;
    }
    return {};
}
Page::Shown Page::resolve(const Plan &plan) const { return resolve(plan, plan); }
Page::Shown Page::resolve(const Plan &plan, const Plan &deciding) const {
    Shown s{plan, {}, system(plan.kind == Plan::Replace), {}};
    for (auto &t : s.plan.targets)
        if (const Row *r = tab_->row(t.key); r && r->max > 0 && OptimizeTab::clampsAbove(*r) && text(t.value).toLongLong() > r->max) t.value = typed(*r, QString::number(r->max));
    tuneplan::cover(deciding, s.system, tuneplan::shadows(tab_->shadows_));
    s.changes = tuneplan::changes(s.plan, s.system, &s.missing);
    return s;
}
Plan Page::planBefore(int index) const {
    const QString boot = diagsrc::bootId();
    Plan plan = tunehistory::before(history_, index, boot);
    QSet<QString> named;
    for (const auto &t : std::as_const(plan.targets)) named.insert(t.key);
    QList<tuneplan::Target> targets;
    for (const auto &t : std::as_const(plan.targets)) {
        const Row *r = tab_->row(t.key);
        if (!r || !r->available || t.toStock || tab_->validFor(*r, OptimizeTab::ccdRole(t.key) ? tab_->canonicalCcd(text(t.value)) : text(t.value))) { targets << t; continue; }
        // "mixed", or a limit another form of it had replaced: no value to write. What was saved goes back.
        if (tab_->held(t.key)) targets.append({t.key, {}, true});
        for (const QString &part : tab_->narrower(t.key)) {
            const QJsonValue v = tunehistory::givenBefore(history_, index, boot, part);
            if (!named.contains(part) && !v.isNull() && !v.isUndefined() && !tuneplan::summary(text(v))) targets.append({part, v});
        }
    }
    plan.targets = targets;
    return plan;
}
/// Two plans that would write the same values to the same machine.
QByteArray Page::identity(const Shown &s) {
    QJsonArray a{s.plan.preset, int(s.plan.kind), int(s.plan.origin)};
    for (const Change &c : s.changes) a.append(QJsonArray{c.key, c.to, c.toStock});
    return QJsonDocument(a).toJson(QJsonDocument::Compact);
}

bool Page::calibrating() const { return tab_->calRequest_ || (tab_->calStopAction_ && tab_->calStopAction_->isEnabled()); }

QString Page::blocked(const Shown &shown, bool trial) const {
    if (tab_->busy_) return tr("Writing…");
    if (!trial_.isEmpty()) return tr("Finish the current trial first.");
    if (tab_->helperMissing_) return tr("The helper is not installed.");
    if (privileged::coSearchActive()) return privileged::coSearchUnavailable();
    if (calibrating()) return tr("A calibration is running. Its measurements need the settings as they are.");
    if (trial && !shown.changes.isEmpty() && tab_->state_.value("refcount").toInt() > 0) return tr("Risky settings can be tried when the game is closed.");
    return {};
}

void Page::whenUnlocked(std::function<void()> then) {
    if (!unlock::Manager::instance().requestUnlockFor(this, std::move(then)))
        say(tr("Another PIN operation is in progress. Try again when it finishes."), theme::WARN, SAID_MS);
}

void Page::act() {
    if (!trial_.isEmpty()) { decideTrial(true); return; }
    if (view_ == View::Settings && page_ >= 0) {
        if (launchOpen()) whenUnlocked([this] { saveLaunch(); });
        else if (BootAdvisor *boot = bootPage(); boot && !boot->addition().isEmpty()) {
            QGuiApplication::clipboard()->setText(boot->addition());
            say(tr("Copied. Add it to the command line of your boot loader and restart.").toHtmlEscaped(), theme::OK, SAID_MS);
        }
        return;
    }
    if (view_ == View::Autotune && report_.d.isEmpty()) { tab_->runAutotune(); updateBars(); return; }
    const Shown now = resolve(viewPlan());
    const bool trial = tuneplan::needsTrial(now.plan, now.changes);
    if (now.changes.isEmpty() || !blocked(now, trial).isEmpty()) return;
    const QByteArray wanted = identity(now);
    // The PIN takes a moment: what is written afterwards must still be what the key said.
    const auto still = [this, wanted, trial](const std::function<void(const Shown &)> &go) {
        const Shown again = resolve(viewPlan());
        if (identity(again) == wanted && tuneplan::needsTrial(again.plan, again.changes) == trial && blocked(again, trial).isEmpty()) go(again);
        else say(tr("The settings changed meanwhile. Look again, then apply."), theme::WARN, SAID_MS);
    };
    if (view_ == View::Presets) {
        const QString name = preset_;
        const QJsonObject preset = tab_->presetObject(name);
        if (OptimizeTab::storeFresh(name, preset)) { write(now, trial); return; }
        whenUnlocked([this, still, name, preset, trial] {
            if (preset != tab_->presetObject(name)) {
                say(tr("Preset changed during unlock. Review it before approving."), theme::WARN, 0);
                return;
            }
            still([&](const Shown &) {
                tab_->approvePreset(name, preset, [this, name, preset, trial, still] {
                    QTimer::singleShot(0, this, [this, name, preset, trial, still] {
                        if (view_ != View::Presets || preset_ != name || tab_->presetObject(name) != preset ||
                            !OptimizeTab::storeFresh(name, preset)) {
                            say(tr("The preset or approval changed. Review it before applying."), theme::WARN, 0);
                            return;
                        }
                        still([this, trial](const Shown &s) { write(s, trial); });
                    });
                });
            });
        });
        return;
    }
    whenUnlocked([this, still, trial] { still([&](const Shown &s) { write(s, trial); }); });
}

void Page::applyAnyway(const QString &name) {
    const QJsonObject preset = tab_->presetObject(name);
    if (preset.isEmpty() || tab_->busy_) return;
    if (!OptimizeTab::storeFresh(name, preset)) {
        whenUnlocked([this, name, preset] {
            if (preset == tab_->presetObject(name)) tab_->approvePreset(name, preset, [this, name] { QTimer::singleShot(0, this, [this, name] { applyAnyway(name); }); });
        });
        return;
    }
    const auto now = [this, name] { return resolve(presetPlan(name)); };
    const Shown shown = now();
    const bool trial = tuneplan::needsTrial(shown.plan, shown.changes);
    if (const auto why = blocked(shown, trial); !why.isEmpty()) { say(why.toHtmlEscaped(), theme::WARN, SAID_MS); return; }
    if (shown.plan.kind != Plan::Replace) { say(tr("No applicable values. Review the preset and its approval."), theme::WARN, SAID_MS); return; }
    if (shown.changes.isEmpty()) { say(tr("“%1” is in place already.").arg(name).toHtmlEscaped(), theme::OK, SAID_MS); return; }
    if (!ask(this, tr("Apply anyway"),
             tr("Apply “%1” as far as this computer allows? A setting that is refused is skipped and named afterwards; all the others are written and stay. You can take it back with “Undo last change”.").arg(name)
                 + (trial ? QStringLiteral("\n\n") + tr("Risky settings are among them: they are tried for %1 seconds first.").arg(TRIAL_MS / 1000) : QString()),
             tr("Apply anyway"), true)) return;
    if (identity(now()) != identity(shown) || !OptimizeTab::storeFresh(name, tab_->presetObject(name)) || !blocked(shown, trial).isEmpty()) {
        say(tr("Settings changed. Review the preset before retrying."), theme::WARN, SAID_MS);
        return;
    }
    trialPlan_.reset();
    trialCount_ = 0;
    said_.clear();
    refused_.clear();
    QJsonObject req{{"op", "apply_preset"}, {"mode", "manual"}, {"preset", name}, {"replace", true}, {"allow_partial", true}};
    if (trial) req["trial_ms"] = TRIAL_MS;
    tab_->runOp(req, tr("Apply anyway"), [this, shown, trial](const QJsonObject &reply) { written(reply, shown, trial); });
    updateBars();
}

std::pair<QString, std::function<void()>> Page::wayOn(const QJsonObject &request, const QJsonObject &reply) {
    if (reply.value("ok").toBool()) return {};
    const QString op = request.value("op").toString();
    const bool named = !reply.value("results").toArray().isEmpty();
    if (op == QLatin1String("preset_save") && named && !request.contains("force") && tab_->approving_.then) {
        return {tr("Approve without them"), [this, a = tab_->approving_] {
            whenUnlocked([this, a] {
                if (tab_->presetObject(a.name) != a.preset) { say(tr("Preset changed during unlock. Review it before approving."), theme::WARN, 0); return; }
                tab_->approvePreset(a.name, a.preset, a.then, true);
            });
        }};
    }
    // Something else than single settings stood in the way when nothing is named, and a rollback that got stuck comes first.
    if (op == QLatin1String("apply_preset") && request.value("replace").toBool() && !request.value("allow_partial").toBool()
        && (named || tuneissues::restoreBlocked(reply)) && reply.value("rolled_back").toBool(true)) {
        const QString name = request.value("preset").toString();
        if (!name.isEmpty()) return {tr("Apply anyway"), [this, name] { applyAnyway(name); }};
    }
    return {};
}

void Page::write(const Shown &shown, bool trial, const QString &home) {
    if (shown.changes.isEmpty() || tab_->busy_) return;
    QJsonObject req;
    if (shown.plan.kind == Plan::Replace) {
        req = QJsonObject{{"op", "apply_preset"}, {"mode", "manual"}, {"preset", shown.plan.preset}, {"replace", true}};
        if (trial) req["trial_ms"] = TRIAL_MS;
    } else {
        QJsonObject values;
        for (const Change &c : shown.changes) values.insert(c.key, c.to);
        QJsonObject wanted = values;
        for (const auto &t : shown.plan.targets) wanted.insert(t.key, t.value);
        const QJsonObject instances = tab_->selectedStorage(wanted, true);
        for (const Change &c : shown.changes) {
            const Row *r = tab_->row(c.key);
            if (r && r->storageBound && !instances.contains(c.key)) {
                say(tr("“%1” belongs to a drive that could not be identified. Nothing was written.").arg(title(*r)), theme::WARN, SAID_MS);
                return;
            }
        }
        req = tuneplan::request(shown.plan, shown.changes, shown.system, trial ? TRIAL_MS : 0, instances, families());
    }
    trialCount_ = int(shown.changes.size());
    trialPlan_ = trial && shown.plan.origin == Plan::User && shown.plan.kind == Plan::Partial && home.isEmpty() ? std::optional(shown.plan) : std::nullopt;
    said_.clear();
    refused_.clear();
    tab_->runOp(req, tr("Apply"), [this, shown, trial](const QJsonObject &reply) { written(reply, shown, trial); });
    updateBars();
}

bool Page::applyNamed(const QString &name, bool confirmRisk) {
    const Shown shown = resolve(presetPlan(name));
    if (shown.plan.kind != Plan::Replace || (shown.changes.isEmpty() && !shown.missing.isEmpty())) {
        say(tr("No applicable values. Review the preset and its approval."), theme::WARN, 0);
        return false;
    }
    if (const auto why = blocked(shown, false); !why.isEmpty()) { say(why.toHtmlEscaped(), theme::WARN, 10000); return false; }
    if (shown.changes.isEmpty()) { say(tr("“%1” is in place already.").arg(name), theme::OK, SAID_MS); return true; }
    QStringList risky;
    for (const Change &c : shown.changes) if (c.risky) risky << titleOf(c.key);
    if (confirmRisk && !risky.isEmpty() && !ask(window(), tr("Apply preset"), tr("“%1” changes settings that can make the computer unstable: %2.").arg(name, risky.join(QStringLiteral(", "))), tr("Apply"), true)) return false;
    write(shown, false);
    return tab_->busy_;
}

void Page::written(const QJsonObject &reply, const Shown &shown, bool tried) {
    QJsonObject requested;
    for (const Change &c : shown.changes) requested.insert(c.key, c.to);
    QJsonArray results = reply.value("results").toArray();
    for (const auto &v : reply.value("restored").toObject().value("per_key").toArray()) results.append(v);
    for (const auto &v : results) {
        const QJsonObject row = v.toObject();
        const QString key = row.value("key").toString(), why = row.contains("restored")
            ? tuneissues::restoreReason(row) : tuneissues::reason(row);
        if (!key.isEmpty() && !why.isEmpty()) refused_.insert(key, why);
    }
    for (const auto field : {"approval_omitted_keys", "storage_omitted_keys"})
        for (const auto &key : reply.value(field).toArray()) refused_.insert(key.toString(), tr("Excluded from this operation"));
    const QString details = QStringLiteral(" · ") + linked(QStringLiteral("issues"), tr("Show"));
    // Preflight errors have per-key results even though no write took place.
    // Never infer success for the unreported keys of a failed transaction.
    if (reply.contains("rolled_back") || !reply.value("ok").toBool() || reply.value("state_error").isString()) {
        const bool incomplete = reply.contains("rolled_back") && !reply.value("rolled_back").toBool();
        say((incomplete ? tr("Rollback incomplete. Check the values and use “Back to stock”.")
             : tuneissues::restoreBlocked(reply) ? tr("Could not restore previous settings. The new values were not applied.")
             : reply.contains("rolled_back") ? tr("Apply failed. Changes rolled back.")
             : tr("Apply failed. Check the results before retrying.")).toHtmlEscaped() + details
             + (tab_->wayOn_ ? QStringLiteral(" · ") + linked(QStringLiteral("anyway"), tr("Apply anyway")) : QString()), theme::DANGER, 0);
        refreshed();
        return;
    }
    if (shown.plan.kind == Plan::Partial && shown.plan.origin == Plan::User && shown.plan.preset.isEmpty())
        for (const Change &c : shown.changes) {
            Row *r = tab_->row(c.key);
            if (!r || !r->include || refused_.contains(c.key)) continue;
            r->touched = false;
            r->current = text(c.to).isEmpty() ? r->current : text(c.to);  // until the readback a moment later
            r->include->setChecked(false);
        }
    const int done = int(shown.changes.size());
    if (tried && !reply.value("trial").toObject().isEmpty()) {
        setTrial(reply.value("trial").toObject());
        bar_->primary->setFocus();
    } else if (!refused_.isEmpty()) {
        say(tr("%n setting(s) skipped, incomplete or unverified", nullptr, int(refused_.size())).toHtmlEscaped() + details, theme::WARN, 0);
    } else {
        const bool verified = shown.plan.kind == Plan::Partial && tuneoutcome::applied(reply, requested).verified;
        say(shown.plan.origin == Plan::Undo ? tr("Undone: %n setting(s) as before.", nullptr, done)
            : verified ? tr("%n setting(s) written, all read back.", nullptr, done) : tr("%n setting(s) written.", nullptr, done), theme::OK, SAID_MS);
    }
    draftTimer_.start();
    refreshed();
}

// ── a running trial ─────────────────────────────────────────────────────────

void Page::setTrial(const QJsonObject &trial) {
    const QString id = trial.value("id").toString();
    if (id == trial_) return;
    if (id.isEmpty()) {
        // Nobody here ended it: either its time ran out, or something else was written on top of it.
        const bool ran = trialDeadline_ - TrialBar::nowMs() < 500;
        trial_.clear();
        trialDeadline_ = 0;
        trialTimer_.stop();
        const auto plan = std::exchange(trialPlan_, std::nullopt);
        if (ran && !deciding_) {
            say(tr("Trial expired. Check the current values."), theme::WARN, 0);
            takenBack_ = plan;
        }
    } else {
        trial_ = id;
        trialDeadline_ = qint64(trial.value("deadline_ms").toDouble());
        said_.clear();
        trialTimer_.start();
    }
    updateBand();
    updateBars();
}

void Page::bringTriedBack() {
    if (!trial_.isEmpty()) return;
    if (const auto plan = std::exchange(takenBack_, std::nullopt)) for (const auto &t : plan->targets) stage(t.key, text(t.value));
}

void Page::decideTrial(bool keep) {
    if (trial_.isEmpty() || tab_->busy_) return;
    const QString id = trial_;
    const auto plan = keep ? std::nullopt : trialPlan_;
    deciding_ = true;
    tab_->runOp({{"op", keep ? "tune_keep" : "tune_revert"}, {"id", id}}, keep ? tr("Keep") : tr("Take back"), [this, keep, plan](const QJsonObject &reply) {
        deciding_ = false;
        if (!reply.value("ok").toBool()) {
            // Too late, or not all of it worked: the next readback says what stands.
            const auto why = reply.value("error").toString(tr("Check the current values."));
            say((keep ? tr("Keeping the trial failed: %1") : tr("Taking it back failed: %1")).arg(why).toHtmlEscaped(), theme::DANGER, 0);
            return;
        }
        trialPlan_.reset();
        setTrial({});
        if (keep) say(trialCount_ ? tr("Kept: %n setting(s).", nullptr, trialCount_) : tr("Kept the applied settings."), theme::OK, SAID_MS);
        else {
            say(tr("The old values are back."), theme::OK, SAID_MS);
            takenBack_ = plan;
        }
    }, [this](const QString &error) {
        deciding_ = false;
        say(error.toHtmlEscaped(), theme::DANGER, 0);
    });
    updateBars();
}

void Page::undoLast() {
    loadHistory();
    const QString boot = diagsrc::bootId();
    const int last = tunehistory::last(history_, boot);
    if (last < 0) { say(tr("No recent change is available to undo."), theme::WARN, SAID_MS); return; }
    Plan plan = planBefore(last);
    plan.origin = Plan::Undo;
    plan.preset = tunehistory::presetBefore(history_, last, boot);
    const Shown shown = resolve(plan);
    if (shown.changes.isEmpty()) { say(tr("Those values are back already."), theme::FG_DIM, SAID_MS); return; }
    const QByteArray wanted = identity(shown);
    whenUnlocked([this, plan, wanted] {
        const Shown again = resolve(plan);
        const auto why = blocked(again, false);
        if (!why.isEmpty()) say(why.toHtmlEscaped(), theme::WARN, SAID_MS);
        else if (identity(again) != wanted) say(tr("Settings changed. Review them before undoing."), theme::WARN, SAID_MS);
        else write(again, false);
    });
}

// ── the bar ─────────────────────────────────────────────────────────────────

void Page::say(const QString &text, const char *tone, int ms) {
    said_ = text;
    saidTone_ = tone;
    if (ms > 0) sayTimer_.start(ms); else sayTimer_.stop();
    updateBars();
}

void Page::updateBars() {
    if (!bar_) return;
    const auto fill = [this](Bar *bar, const Shown &shown, const QString &home) {
        const int n = int(shown.changes.size());
        const bool trial = tuneplan::needsTrial(shown.plan, shown.changes);
        const QString why = blocked(shown, trial), apply = tr("Apply %n change(s)", nullptr, n);
        const auto speak = [&](const QString &text, const char *tone = nullptr, const QString &badge = {}) {
            if (!said_.isEmpty()) bar->say(said_, saidTone_); else bar->say(text, tone, badge);
        };
        if (!trial_.isEmpty()) {
            const qint64 left = std::max<qint64>(0, trialDeadline_ - TrialBar::nowMs());
            bar->setDeadline(trialDeadline_, TRIAL_MS);
            bar->setSides(tr("Take back now"), {}, !tab_->busy_ && left > 0);
            bar->setPrimary(tab_->busy_ ? tr("Writing…") : left > 0 ? tr("Keep these settings · %1").arg((left + 999) / 1000) : tr("Taking back…"), !tab_->busy_ && left > 0);
            if (left > 0 && !refused_.isEmpty())
                bar->say(tr("Some settings were skipped or incomplete. ") + linked(QStringLiteral("issues"), tr("Show")) + tr(" · Reverting in %1 s").arg((left + 999) / 1000), theme::WARN);
            else bar->say(left > 0 ? tr("Without an answer the old values are written back in %n second(s)", nullptr, int((left + 999) / 1000)) : tr("The old values are being written back"), theme::WARN);
            return;
        }
        bar->setDeadline(0, 1);
        if (tab_->busy_) { bar->setSides(bar->first->text(), bar->second->text(), false); bar->setPrimary(tr("Writing…"), false); speak({}); return; }
        if (!home.isEmpty() || (view_ == View::Settings && page_ < 0)) {
            bar->setSides(tr("Discard"), home.isEmpty() ? tr("Save as preset…") : tr("Also at boot…"), home.isEmpty() ? n > 0 : false);
            if (!home.isEmpty()) {
                bar->first->setEnabled(n > 0);
                bar->second->setEnabled(std::any_of(tab_->rows_.cbegin(), tab_->rows_.cend(), [&](const Row &r) { return r.home == home && r.available && (pending(r) || away(r)); }));
            }
            bar->setPrimary(n ? apply : tr("No waiting changes"), n && why.isEmpty());
            if (!n) {
                if (home.isEmpty() && draft_ > 0) speak(tr("%n change(s) waited here last time", nullptr, draft_).toHtmlEscaped() + QStringLiteral(" · ") + linked(QStringLiteral("draft"), tr("Bring back")));
                else speak(tr("Change a value: it waits here. Nothing is written before you press Apply.").toHtmlEscaped());
            } else if (!why.isEmpty()) speak(why.toHtmlEscaped(), theme::WARN);
            else if (home.isEmpty() && !question(shown).isEmpty() && forecast_.state == Forecast::Ready && forecast_.key == QJsonDocument(question(shown)).toJson(QJsonDocument::Compact)) {
                const int measured = n - int(forecast_.unknown.size());
                QString text = (measured > 0 ? tr("Forecast: %1").arg(effectwords::forecast(forecast_.change)) : tr("None of these values was measured on this computer")).toHtmlEscaped();
                if (trial) text += QStringLiteral(" · ") + tr("tried for 20 seconds first").toHtmlEscaped();
                speak(text, nullptr, measured > 0 ? tr("%1/%2 measured").arg(measured).arg(n) : QString());
            } else speak((trial ? tr("Risky settings are among them: they are tried for 20 seconds first.") : home.isEmpty() && forecast_.state == Forecast::Working ? tr("Working out what this does…") : tr("Written at once, and easy to undo.")).toHtmlEscaped());
            return;
        }
        switch (view_) {
        case View::Settings: {  // game launch or boot options
            const bool launch = launchOpen();
            const QString name = tab_->gamePreset();
            const bool differs = launch && !name.isEmpty() && tab_->collectRun() != tab_->presetObject(name).value("run").toObject();
            const bool line = !launch && bootPage() && !bootPage()->addition().isEmpty();
            bar->setSides({}, {}, false);
            bar->setPrimary(launch ? tr("Save to the preset") : line ? tr("Copy the line") : tr("Nothing to add"), differs || line);
            speak(!launch ? tr("These options are read once, when the system starts. Copy the line into your boot loader.").toHtmlEscaped()
                  : name.isEmpty() ? tr("No preset is chosen for games").toHtmlEscaped() + QStringLiteral(" · ") + linked(QStringLiteral("presets"), tr("Choose one"))
                  : tr("The launch boost is saved in “%1”").arg(name).toHtmlEscaped());
            break;
        }
        case View::Autotune:
            bar->setSides(tr("Edit in Settings"), tr("Save as preset…"), n > 0);
            if (report_.d.isEmpty()) {
                bar->setPrimary(working() ? tr("Working it out…") : tr("Work out a proposal"), !tab_->autoRunning_ && why.isEmpty() && !tab_->rows_.isEmpty());
                speak((!why.isEmpty() ? why : tab_->autoRunning_ && !working() ? tr("The proposal for “%1” is being worked out first.").arg(goalName(tab_->autoWorking_)) : tr("This only reads. Nothing is written.")).toHtmlEscaped(), why.isEmpty() ? nullptr : theme::WARN);
            } else {
                bar->setPrimary(n ? apply : tr("Nothing to change"), n && why.isEmpty() && !tab_->autoRunning_);
                speak((!why.isEmpty() ? why : n ? tr("Tried for 20 seconds first. Not proven yet: saved as a preset, it can be measured against stock.") : !reportIssues_.isEmpty() ? tr("Review excluded settings in the proposal.") : tr("No selected changes to apply.")).toHtmlEscaped(), why.isEmpty() ? nullptr : theme::WARN);
            }
            break;
        case View::Presets: {
            const int risky = int(std::count_if(shown.changes.cbegin(), shown.changes.cend(), [](const Change &c) { return c.risky; }));
            bar->setSides(tr("Edit in Settings"), tr("Save the current state…"), true);
            bar->first->setEnabled(!preset_.isEmpty());
            bar->setPrimary(shown.plan.kind != Plan::Replace ? tr("No applicable values") : n ? apply : shown.missing.isEmpty() ? tr("Already in place") : tr("Some settings unavailable"), n && why.isEmpty());
            speak((!why.isEmpty() ? why : risky ? tr("%n risky setting(s): tried for 20 seconds first", nullptr, risky)
                   : n ? tr("Afterwards the system is exactly this preset: other changes go back to stock.") : QString()).toHtmlEscaped(), why.isEmpty() ? nullptr : theme::WARN);
            break;
        }
        case View::History:
            bar->setSides({}, {}, false);
            bar->setPrimary(tr("No waiting changes"), false);
            speak(tr("These records stay on this computer.").toHtmlEscaped());
            break;
        }
    };
    if (isVisible() || homeBars_.isEmpty()) {
        const Shown shown = resolve(viewPlan());
        fill(bar_, shown, {});
        updateBalance(shown);
    }
    for (auto it = homeBars_.cbegin(); it != homeBars_.cend(); ++it) fill(it.value(), resolve(rowsPlan(it.key())), it.key());
}

void Page::actSide(int which) {
    if (!trial_.isEmpty()) { if (!which) decideTrial(false); return; }
    if (view_ == View::Settings) { if (which) save(resolve(viewPlan())); else discard(); return; }
    if (view_ == View::History) return;
    if (!which) { editInSettings(); return; }
    save(view_ == View::Presets ? resolve({}) : resolve(viewPlan()));
}

void Page::editInSettings() {
    const Plan plan = view_ == View::Presets ? presetPlan(preset_, true) : viewPlan();
    const QString from = view_ == View::Presets ? preset_ : report_.d.value("name").toString();
    QJsonObject origin;
    if (view_ == View::Autotune) {
        const QJsonObject preset = report_.d.value("preset").toObject();
        for (const char *k : {"autotune", "summary"}) if (preset.contains(QLatin1String(k))) origin[QLatin1String(k)] = preset.value(QLatin1String(k));
    }
    stagePlan(plan, from, origin);
}

void Page::stagePlan(const Plan &plan, const QString &from, const QJsonObject &origin) {
    const Shown shown = resolve(plan);
    const int waiting = pendingCount();
    if (waiting && !ask(this, tr("Edit in Settings"), tr("%n change(s) already wait in Settings. Replace them?", nullptr, waiting), tr("Replace"))) return;
    discard();
    tab_->autotuneOrigin_ = origin;
    QJsonArray rejected;
    QJsonObject requested;
    for (const auto &target : plan.targets) requested.insert(target.key, target.value);
    for (const auto &key : shown.missing) rejected.append(QJsonObject{{"key", key}, {"error", tr("Unavailable here")}});
    int elsewhere = 0;
    for (const Change &c : shown.changes) {
        const Row *r = tab_->row(c.key);
        if (!r) continue;
        if (!r->home.isEmpty()) { ++elsewhere; continue; }
        if (c.toStock && tab_->ownStock(*r)) stage(c.key, OptimizeTab::STOCK);
        else if (!c.to.isNull() && !c.to.isUndefined()) {
            if (!tab_->validFor(*r, text(c.to)))
                rejected.append(QJsonObject{{"key", c.key}, {"error", tr("Invalid value for this editor")}});
            else stage(c.key, text(c.to));
        }
    }
    editing_ = from;
    tab_->loadedPreset_ = from;
    page_ = -1;
    search_->clear();
    setView(View::Settings);
    levels_->choose(int(Level::Changed));
    setLevel(Level::Changed);
    if (!rejected.isEmpty()) {
        tab_->lastIssues_ = tab_->issueDetails({{"name", from}, {"values", requested}}, {{"results", rejected}});
        tuneissues::show(this, tr("Settings left out of the editor"), tab_->lastIssues_);
    }
    if (elsewhere) say(tr("%n of these settings are on the pages of System tools and were left out.", nullptr, elsewhere), theme::WARN, SAID_MS);
}

void Page::discard(const QString &home) {
    QStringList keys;
    for (const Row &r : std::as_const(tab_->rows_)) if (r.home == home && r.include && (r.include->isChecked() || r.touched || r.open)) keys << r.key;
    for (const QString &key : std::as_const(keys)) unstage(key);
    if (home.isEmpty()) { editing_.clear(); tab_->autotuneOrigin_ = {}; draft_ = 0; }
    updateSoon();
}

void Page::save(const Shown &shown) {
    if (tab_->busy_) return;
    if (!unlock::Manager::instance().unlocked()) { whenUnlocked([this, shown] { save(shown); }); return; }
    const quint64 session = unlock::Manager::instance().writeSession();
    const bool report = view_ == View::Autotune;
    const QString base = view_ == View::Settings ? editing_ : QString();
    const QJsonObject edited = base.isEmpty() ? QJsonObject() : tab_->presetObject(base), old = edited.value("values").toObject();
    const QStringList oldKeys = old.keys();
    tuneplan::System now = system(false);
    tuneplan::cover(shown.plan, now, tuneplan::shadows(tab_->shadows_));
    // A preset is a whole state: applying it takes back what it does not name, on the pages of System tools too. So what
    // Centurion changed there belongs in it. A proposal of Autotune stays the proposal.
    if (!report) for (const Row &r : std::as_const(tab_->rows_))
        if (!r.home.isEmpty() && !r.userSwitch && !(r.storageBound && (r.storageInstance.isEmpty() || r.cached)) && now.value(r.key).changed) now[r.key].fixed = false;
    QStringList lost;
    QJsonObject values = tuneplan::saved(shown.changes, now, QSet<QString>(oldKeys.cbegin(), oldKeys.cend()), families(), &lost);
    for (auto it = old.constBegin(); it != old.constEnd(); ++it) if (const Row *r = tab_->row(it.key()); !r || !r->available || !r->home.isEmpty()) values.insert(it.key(), it.value());
    if (values.isEmpty()) { say(tr("Everything is at its stock value: there is nothing to save."), theme::WARN, SAID_MS); return; }
    bool ok = false;
    const QString suggested = report ? report_.d.value("name").toString() : base;
    const QString name = QInputDialog::getText(this, tr("Save as preset"), tr("Name (letters, digits, space, _ - .):"), QLineEdit::Normal, suggested, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (!OptimizeTab::validPresetName(name)) { say(tr("This name cannot be used for a preset."), theme::WARN, SAID_MS); return; }
    if (QFile::exists(OptimizeTab::presetsDir() + QLatin1Char('/') + name + QStringLiteral(".json"))
        && !ask(this, tr("Save as preset"), tr("“%1” exists already. Overwrite it?").arg(name), tr("Overwrite"), true)) return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    QJsonObject preset;
    const QJsonObject source = report ? report_.d.value("preset").toObject() : view_ == View::Settings ? tab_->autotuneOrigin_ : QJsonObject();
    for (const char *k : {"autotune", "summary"}) if (source.contains(QLatin1String(k))) preset[QLatin1String(k)] = source.value(QLatin1String(k));
    const QJsonObject run = report ? source.value("run").toObject() : edited.value("run").toObject();
    preset["run"] = run.isEmpty() ? tab_->collectRun() : run;
    preset["values"] = values;
    QJsonObject targets = edited.value("storage_targets").toObject();
    const QJsonObject live = tab_->selectedStorage(values);
    for (auto it = live.constBegin(); it != live.constEnd(); ++it) targets.insert(it.key(), it.value());
    preset["storage_targets"] = targets;
    QString error;
    if (!tab_->writeUserPreset(name, preset, &error)) { say(tr("Could not save: %1").arg(error), theme::DANGER, 0); return; }
    preset_ = name;
    if (view_ == View::Settings) { editing_ = name; tab_->loadedPreset_ = name; }
    tab_->reloadPresets(name);
    presetKeysSignature_.clear();
    const bool games = report && report_.d.value("goal").toString() == QLatin1String("gaming") && tab_->gamePreset() != name;
    for (QString &key : lost) key = titleOf(key);
    tab_->approvePreset(name, preset, [this, name, games, lost, n = int(values.size())] {
        say(tr("“%1” saved with %n setting(s).", nullptr, n).arg(name).toHtmlEscaped() + (lost.isEmpty() ? QString() : QLatin1Char(' ') + tr("Not in it, because their devices differ: %1.").arg(lost.join(QStringLiteral(", "))).toHtmlEscaped()) + QStringLiteral(" · ") + linked(QStringLiteral("presets"), tr("Show"))
                + (games ? QStringLiteral(" · ") + linked(QStringLiteral("games:") + name, tr("Use for games")) : QString()), theme::OK, SAID_MS);
    });
    updateSoon();
}

// ── what waited when the program was closed ─────────────────────────────────

QHash<QString, QString> Page::draftValues() const {
    QHash<QString, QString> out;
    const QJsonObject record = draftidentity::record(draftidentity::snapshot(OptimizeTab::draftFile()));
    if (!draftidentity::validRecord(record, tab_->draftFingerprint())) return out;
    const QJsonObject values = record.value("values").toObject();
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        const Row *r = tab_->row(it.key());
        const QString v = it.value()[QLatin1String("draft")].toString();
        if (r && r->home.isEmpty() && !r->cached && draftidentity::compatible(record.value("version").toInt(), it.key(), it.value().toObject(), r->draftIdentity)
            && tab_->validFor(*r, v) && v != r->current) out.insert(it.key(), v);
    }
    return out;
}

void Page::saveDraft() {
    if (tab_->rows_.isEmpty() || tab_->readbackStale_ || draft_ < 0 || !trial_.isEmpty()) return;
    QJsonObject values;
    const QJsonObject boot = tab_->boot_.value("values").toObject();
    for (const Row &r : std::as_const(tab_->rows_))
        if (r.home.isEmpty() && pending(r) && !r.draftIdentity.isEmpty() && !r.current.isEmpty())
            values.insert(r.key, QJsonObject{{"draft", tab_->editorValue(r)}, {"live", r.current}, {"boot", text(boot.value(r.key))}, {"identity", r.draftIdentity}});
    if (!values.isEmpty()) draft_ = 0;
    else if (draft_ > 0) return;  // still on offer
    const QString path = OptimizeTab::draftFile(), print = tab_->draftFingerprint();
    if (values.isEmpty()) { QFile::remove(path); return; }
    if (print.isEmpty() || !QDir().mkpath(QFileInfo(path).absolutePath())) return;
    diagsrc::saveJson(path, QJsonObject{{"version", 2}, {"fingerprint", print}, {"saved", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}, {"values", values}});
}

void Page::bringDraftBack() {
    const auto values = draftValues();
    draft_ = 0;
    for (auto it = values.cbegin(); it != values.cend(); ++it) stage(it.key(), it.value());
    levels_->choose(int(Level::Changed));
    setLevel(Level::Changed);
}

void Page::link(const QString &to) {
    if (to == "conflicts") {
        auto lines = tuneissues::conflicts(tab_->reportedConflicts_);
        for (const Row &r : std::as_const(tab_->rows_)) if (!r.conflict.isEmpty())
            lines << title(r) + " (" + r.key + ")\n" + QCoreApplication::translate("OptimizationBackend", r.conflict.toUtf8().constData());
        tuneissues::show(this, tr("Optimization conflicts"), lines.isEmpty() ? tr("No current conflicts.")
            : lines.join("\n\n"));
        return;
    }
    if (to == "issues") {
        tuneissues::show(this, tr("Last optimization issues"), tab_->lastIssues_.isEmpty() ? tr("No issues reported in this session.") : tab_->lastIssues_);
        return;
    }
    said_.clear();
    if (to == QLatin1String("anyway")) { if (const auto go = tab_->wayOn_) go(); return; }
    if (to == QLatin1String("draft")) bringDraftBack();
    else if (to.startsWith(QLatin1String("scene:"))) Q_EMIT tab_->sceneRequested(QUrl::fromPercentEncoding(to.mid(6).toLatin1()));
    else if (to == QLatin1String("reapply")) { if (tab_->driftReapply_) tab_->driftReapply_(); setDrift({}, {}); }
    else if (to == QLatin1String("presets")) setView(View::Presets);
    else if (to.startsWith(QLatin1String("games:"))) {
        preset_ = to.section(QLatin1Char(':'), 1);
        if (tab_->gamePreset() != preset_) withPreset([this] { tab_->useForGames(); updateSoon(); });
    }
    else if (to == QLatin1String("drift")) {
        page_ = -1;
        setView(View::Settings);
        levels_->choose(int(Level::Changed));
        setLevel(Level::Changed);
    }
    updateSoon();
}

bool Page::ask(QWidget *parent, const QString &title, const QString &text, const QString &yes, bool danger) {
    QMessageBox box(danger ? QMessageBox::Warning : QMessageBox::Question, title, text, QMessageBox::Cancel, parent);
    box.setTextFormat(Qt::PlainText);
    QPushButton *go = box.addButton(yes, danger ? QMessageBox::DestructiveRole : QMessageBox::AcceptRole);
    if (danger) go->setObjectName(QStringLiteral("btnDanger"));
    box.setDefaultButton(danger ? static_cast<QPushButton *>(box.button(QMessageBox::Cancel)) : go);
    box.exec();
    return box.clickedButton() == go;
}

void Page::setDrift(const QStringList &keys, const QString &culprits) {
    drift_ = keys;
    culprits_ = culprits;
    updateSoon();
}

// ── forecast ────────────────────────────────────────────────────────────────

/// What the helper is asked: the goal and the values that would change. Empty when nothing would.
QJsonObject Page::question(const Shown &shown) const {
    QJsonObject values;
    for (const Change &c : shown.changes) if (!c.to.isNull() && !c.to.isUndefined()) values.insert(c.key, c.to);
    QCryptographicHash live(QCryptographicHash::Sha1);
    for (const Row &r : std::as_const(tab_->rows_)) live.addData((r.key + QLatin1Char('=') + r.current + QLatin1Char('\n')).toUtf8());
    return {{"op", "forecast"}, {"goal", tab_->autoGoal_->currentData().toString()}, {"values", values}, {"live", QString::fromLatin1(live.result().toHex())}};
}

/// This page or one of the System tools pages is on the screen.
bool Page::seen() const { return isVisible() || std::any_of(homeBars_.cbegin(), homeBars_.cend(), [](const Bar *b) { return b->isVisible(); }); }

void Page::forecastSoon() { if (seen()) forecastTimer_.start(); }

void Page::forecastNow() {
    if (!seen() || asking_ || tab_->busy_ || tab_->rows_.isEmpty() || calibrating() || !trial_.isEmpty()) return;
    QJsonObject ask = question(resolve(viewPlan()));
    const QByteArray key = QJsonDocument(ask).toJson(QJsonDocument::Compact);
    const QByteArray table = ask.value("goal").toString().toUtf8() + ' ' + QByteArray::number(QFileInfo(SIGNATURE).lastModified().toSecsSinceEpoch());
    if ((forecast_.key == key && tableKey_ == table) || failedKey_ == key + table) return;
    const QString program = OptimizeTab::helperPathForDescribe();
    if (!QFileInfo(program).isExecutable()) { forecast_.state = Forecast::Failed; failedKey_ = key + table; updateBars(); return; }
    ask.remove(QStringLiteral("live"));
    if (tableKey_ != table) ask["table"] = true;
    if (forecast_.state != Forecast::NotCalibrated) forecast_.state = Forecast::Working;
    auto *p = new QProcess(this);
    consolelog::watch(p);
    asking_ = p;
    connect(p, &QProcess::errorOccurred, this, [this, p, key, table](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        asking_ = nullptr;
        p->deleteLater();
        forecast_.state = Forecast::Failed;
        failedKey_ = key + table;
        updateBars();
    });
    connect(p, &QProcess::finished, this, [this, p, key, table](int code, QProcess::ExitStatus status) {
        const QByteArray out = p->readAllStandardOutput().trimmed();
        asking_ = nullptr;
        p->deleteLater();
        const QJsonObject d = QJsonDocument::fromJson(out.mid(out.lastIndexOf('\n') + 1)).object();
        if (status != QProcess::NormalExit || code != 0 || !d.value("ok").toBool()) {
            forecast_.state = Forecast::Failed;
            failedKey_ = key + table;
        } else {
            failedKey_.clear();
            forecast_.key = key;
            forecast_.state = d.value("calibrated").toBool() ? Forecast::Ready : Forecast::NotCalibrated;
            forecast_.now = effectwords::read(d.value("now").toObject());
            forecast_.then = effectwords::read(d.value("then").toObject());
            forecast_.change = effectwords::read(d.value("change").toObject());
            forecast_.unknown.clear();
            for (const auto &k : d.value("unknown").toArray()) forecast_.unknown << k.toString();
            if (tableKey_ != table) {
                tableKey_ = table;
                table_.clear();
                owner_.clear();
                measuredRows_ = d.value("rows").toInt();
                measuredKernel_ = d.value("kernel").toString();
                const QJsonObject all = d.value("table").toObject(), groups = d.value("groups").toObject();
                for (auto it = all.constBegin(); it != all.constEnd(); ++it) {
                    const QJsonObject values = it.value().toObject();
                    for (auto v = values.constBegin(); v != values.constEnd(); ++v) table_[it.key()].insert(v.key(), effectwords::read(v.value().toObject()));
                }
                for (auto it = groups.constBegin(); it != groups.constEnd(); ++it)
                    for (const auto &k : it.value().toArray()) if (!table_.contains(k.toString())) owner_.insert(k.toString(), it.key());
                heads_->setMissing(table_.isEmpty(), [this] { tab_->openCalibration(false); });
                for (knobs::Heads *h : std::as_const(homeHeads_)) h->setMissing(table_.isEmpty());
                reportSignature_.clear();
                presetSignature_.clear();
                aboutSignature_.clear();
                for (Row &r : tab_->rows_) if (r.include) rowChanged(r);
            }
        }
        update_();
    });
    QTimer::singleShot(FORECAST_LIMIT_MS, p, [p] { if (p->state() != QProcess::NotRunning) p->kill(); });
    p->start(program, {});
    p->write(QJsonDocument(ask).toJson(QJsonDocument::Compact));
    p->closeWriteChannel();
    updateBars();
}

void Page::updateBalance(const Shown &shown) {
    Balance::State s;
    s.now = forecast_.now;
    if (forecast_.state == Forecast::NotCalibrated) { s.word = tr("not measured"); s.ask = true; }
    else if (forecast_.state == Forecast::Failed && !effectwords::any(forecast_.now)) s.word = tr("not worked out");
    else if (forecast_.state == Forecast::Idle || (forecast_.state == Forecast::Working && !effectwords::any(forecast_.now))) s.word = asking_ ? tr("working out…") : QStringLiteral("–");
    else if (!shown.changes.isEmpty() && !forecast_.key.isEmpty() && effectwords::any(forecast_.change)) s.then = forecast_.then;
    balance_->set(s);
}

}  // namespace optimizestudio
