#include "pageparts.h"
#include "bootpage.h"
#include "bootwidgets.h"
#include "cardgrid.h"
#include "homeparts.h"
#include "i18n.h"
#include "verdict.h"
#include "glyphs.h"
#include "curvevalues.h"
#include "flightrec.h"
#include "klogview.h"
#include "eventinfo.h"
#include "bootcomparison.h"
#include "privileged.h"
#include "theme.h"
#include "workspacestate.h"

#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QSet>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QMap>
#include <QMenu>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSplitter>
#include <QScrollBar>
#include <QScrollArea>
#include <QCheckBox>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <memory>
#include <map>

static constexpr qint64 TAIL_BYTES = 512 << 10;   // same bound as KlogPage: only the end of the saved log is read
static constexpr int LOG_LINES = 50;
static const char *FLIGHT_CONF = "/etc/centurion/flight-interval";   // flight.rs CONF; absent = 5 s
static constexpr int ROLE_BOOT = Qt::UserRole;      // boot id of a row ("" = the unattributed-pstore row)

static QString when(qint64 t) { return QDateTime::fromSecsSinceEpoch(t).toString(QStringLiteral("yyyy-MM-dd HH:mm")); }

static QString duration(qint64 s) {
    return s < 60 ? BootPage::tr("%1 s").arg(s) : BootPage::tr("%1 h %2 min").arg(s / 3600).arg(s / 60 % 60);
}

static QString stateText(const QString &s) {
    if (s == QLatin1String("clean")) return BootPage::tr("clean");
    if (s == QLatin1String("unclean")) return BootPage::tr("unclean (crash, hang or power loss)");
    if (s == QLatin1String("running")) return BootPage::tr("running");
    return BootPage::tr("not tracked");   // left open: centurion-boot-guard did not run in that boot
}

static QString eventsText(const QJsonObject &ev) {
    QStringList p;
    for (auto it = ev.begin(); it != ev.end(); ++it) p << QStringLiteral("%1 ×%2").arg(it.key()).arg(it.value().toInt());
    return p.join(QStringLiteral(", "));
}

static QString curvesText(const QJsonObject &c) {
    QStringList p;
    for (auto it = c.begin(); it != c.end(); ++it) p << it.key() + QStringLiteral(": ") + it.value().toString();
    return p.join(QStringLiteral("; "));
}

// The curve of each kind in effect when the boot ended (or crashed): the last of its " → " states.
static QString lastCurvesText(const QJsonObject &c) {
    QStringList p;
    for (auto it = c.begin(); it != c.end(); ++it) p << it.key() + QStringLiteral(": ") + it.value().toString().section(QStringLiteral(" → "), -1);
    return p.join(QStringLiteral("; "));
}

BootPage::BootPage(QWidget *parent) : QWidget(parent), studio_(theme::experimentalEnabled()) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(6);

    auto *top = new QHBoxLayout;
    info_ = new QLabel;
    info_->setWordWrap(true);
    info_->setProperty("tone", "muted");
    top->addWidget(info_, 1);
    bClear_ = new QPushButton(tr("Archive and clear pstore…"));
    glyphs::button(bClear_, "archive");
    bClear_->setVisible(false);
    connect(bClear_, &QPushButton::clicked, this, &BootPage::clearPstore);
    auto *settings = new QPushButton(tr("Recording options"));
    glyphs::button(settings, "sliders");
    settings->setCheckable(true);
    top->addWidget(settings);
    auto *panel = new QWidget;
    auto *options = new QHBoxLayout(panel);
    options->setContentsMargins(0, 0, 0, 0);
    options->addWidget(new QLabel(tr("Flight recorder:")));
    interval_ = new QComboBox;
    for (int sec : {5, 10, 30, 60})   // flight.rs CHOICES
        interval_->addItem(sec < 60 ? tr("every %1 s").arg(sec) : tr("every %1 min").arg(sec / 60), sec);
    interval_->setToolTip(tr("How often centurion-boot-guard takes a sensor sample and syncs it to disk. Shorter: at most that much "
                             "is lost when the machine hangs, but one disk flush per sample. Longer: fewer writes, and the hour-long "
                             "ring covers more time (up to 12 h at 1 min). Applies from the next sample."));
    interval_->setCurrentIndex(qMax(0, interval_->findData(flightInterval())));
    connect(interval_, &QComboBox::activated, this, &BootPage::setFlightInterval);
    options->addWidget(interval_);
    options->addStretch();
    options->addWidget(bClear_);
    panel->hide();
    connect(settings, &QPushButton::toggled, panel, &QWidget::setVisible);
    auto *bRefresh = new QPushButton(tr("Refresh"));
    glyphs::button(bRefresh, "sync");
    connect(bRefresh, &QPushButton::clicked, this, &BootPage::reload);
    top->addWidget(bRefresh);
    root->addLayout(top);
    root->addWidget(panel);

    // Set when a finding about boots was clicked: which rows below are the ones it is about.
    highlightBar_ = new QFrame;
    highlightBar_->setVisible(false);
    theme::setLiveSheet(highlightBar_, [] { return QStringLiteral("QFrame{background:%1;border:1px solid %2;border-radius:6px}QLabel{border:none}").arg(theme::BG2, theme::WARN); });
    auto *highlightRow = new QHBoxLayout(highlightBar_);
    highlightRow->setContentsMargins(8, 4, 8, 4);
    highlightText_ = new QLabel;
    highlightText_->setWordWrap(true);
    highlightRow->addWidget(highlightText_, 1);
    auto *bClearHighlight = new QPushButton(tr("Clear highlight"));
    glyphs::button(bClearHighlight, "off");
    connect(bClearHighlight, &QPushButton::clicked, this, [this] { highlight_.clear(); applyHighlight(false); });
    highlightRow->addWidget(bClearHighlight);
    root->addWidget(highlightBar_);

    auto *tools = new QHBoxLayout;
    if (!studio_) tools->addWidget(new QLabel(tr("Show:")));
    filter_ = studio_ ? new homeparts::SegmentCombo : new QComboBox;
    filter_->addItem(tr("All boots"), QStringLiteral("all"));
    filter_->addItem(tr("Unclean only"), QStringLiteral("unclean"));
    filter_->addItem(tr("With kernel events"), QStringLiteral("events"));
    filter_->addItem(tr("With a CPU/GPU curve in effect"), QStringLiteral("curves"));

    filter_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    filter_->setMinimumContentsLength(11);
    tools->addWidget(filter_, 1);
    bKlog_ = new QPushButton(tr("Kernel log of this boot"));
    glyphs::button(bKlog_, "list");
    bKlog_->setToolTip(tr("Open the saved kernel log filtered to the selected boot."));
    connect(bKlog_, &QPushButton::clicked, this, [this] {
        if (auto *it = list_->currentItem(); it && !it->isHidden() && klogview::fullBootId(it->data(0, ROLE_BOOT).toString()))
            Q_EMIT openKernelLog(it->data(0, ROLE_BOOT).toString());
    });
    tools->addWidget(bKlog_);
    auto *compare = new QPushButton(tr("Compare boots…"));
    glyphs::button(compare, "compare");
    connect(compare, &QPushButton::clicked, this, &BootPage::compareSelectedBoots);
    tools->addWidget(compare);
    compare_ = compare;
    auto *exportButton = new QPushButton(tr("Export"));
    glyphs::button(exportButton, "export");
    auto *menu = new QMenu(exportButton);
    menu->addAction(tr("Copy details"), this, [this] { QApplication::clipboard()->setText(detailText(currentBoot())); });
    menu->addAction(tr("Save report…"), this, &BootPage::saveReport);
    exportButton->setMenu(menu);
    tools->addWidget(exportButton);
    if (!theme::experimentalEnabled()) root->addLayout(tools);

    auto *split = split_ = new QSplitter(studio_ ? Qt::Horizontal : Qt::Vertical);
    list_ = new QTreeWidget;
    list_->setColumnCount(5);
    list_->setHeaderLabels({tr("Started"), tr("Lasted"), tr("Ended"), tr("Kernel Events"), tr("Curves in Effect")});
    list_->setRootIsDecorated(false);
    list_->setAlternatingRowColors(true);
    list_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    list_->header()->setStretchLastSection(true);
    connect(list_, &QTreeWidget::currentItemChanged, this, &BootPage::showDetail);
    split->addWidget(list_);
    detail_ = new QPlainTextEdit;
    detail_->setReadOnly(true);
    detail_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    split->addWidget(detail_);
    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 3);
    root->addWidget(split, 1);
    if (studio_) detail_->hide();
    const QString stateKey = workspace::key(theme::experimentalEnabled(), QStringLiteral("boot/view"));
    const auto saved = workspace::read(stateKey);
    const int filterIndex = filter_->findData(saved.value("filter").toString());
    if (filterIndex >= 0) filter_->setCurrentIndex(filterIndex);
    savedBoot_ = saved.value("boot").toString();
    if (!klogview::fullBootId(savedBoot_)) savedBoot_.clear();
    workspace::rememberSplitter(split, workspace::key(studio_, studio_ ? QStringLiteral("boot/splitter_h") : QStringLiteral("boot/splitter")));
    connect(filter_, &QComboBox::currentIndexChanged, this, [this,stateKey]{
        applyFilter();
        auto state = workspace::read(stateKey); state.insert("filter",filter_->currentData().toString()); workspace::write(stateKey,state);
    });
    connect(list_, &QTreeWidget::currentItemChanged, this, [this,stateKey](QTreeWidgetItem *item){
        if (restoringWorkspace_ || !item || item->isHidden()) return;
        const QString id = item->data(0, ROLE_BOOT).toString();
        auto state = workspace::read(stateKey);
        if (klogview::fullBootId(id)) state.insert("boot",id); else state.remove("boot");
        workspace::write(stateKey,state);
    });
    patterns_ = new QLabel;
    patterns_->setWordWrap(true);
    patterns_->setTextFormat(Qt::RichText);
    patterns_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(patterns_);

    auto *hint = new QLabel(tr("A boot is \"unclean\" when the next boot found it never closed: a crash, hang or forced power-off. "
                               "Kernel events are recorded when a boot ends cleanly, so an unclean boot has none; its last saved "
                               "kernel-log lines and the pstore records of the crash are shown instead. A repeatedly unclean boot "
                               "with the same curve in effect points at that curve."));
    hint->setWordWrap(true);
    hint->setProperty("tone", "muted");
    root->addWidget(hint);
    if (studio_) {
        delete hint;  // said by the calendar's legend
        auto *keys = new pageparts::Keys(bKlog_, pageparts::primary(bRefresh), compare);
        buildStudio(root, panel, settings, keys, exportButton);
        delete tools;
        delete top;
    }
}

// ── Experimental ────────────────────────────────────────────────────────────

void BootPage::buildStudio(QVBoxLayout *root, QWidget *panel, QWidget *left, QWidget *keys, QWidget *right) {
    using namespace pageparts;
    while (QLayoutItem *item = root->takeAt(0)) if (!item->layout()) delete item;  // the two rows go with their layouts
    root->setContentsMargins(8, 7, 8, 7);
    root->setSpacing(theme::GAP_S);
    for (QWidget *w : std::initializer_list<QWidget *>{info_, patterns_}) w->hide();
    for (auto *l : findChildren<QLabel *>(QString(), Qt::FindDirectChildrenOnly)) if (l != info_ && l != patterns_) l->hide();
    filter_->setItemText(0, tr("All"));
    filter_->setItemText(1, tr("Without shutdown"));
    filter_->setItemText(3, tr("With a curve"));
    filter_->setMinimumHeight(HEAD_ROW - 4);
    filter_->setMaximumWidth(620);  // that wide where the page has the room
    filter_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    filter_->setAccessibleName(tr("Boots to show"));
    auto *choice = new QWidget;
    choice->setMinimumHeight(HEAD_ROW);
    auto *line = new QHBoxLayout(choice);
    line->setContentsMargins(0, 0, 0, 0);
    line->addWidget(filter_);
    root->addWidget(choice);

    auto *tiles = new ReadingTiles;
    tileRow_ = tiles;
    auto *ring = new dials::Ring(theme::OK, 50);
    cleanRing_ = [ring](double share) { ring->setValue(share < 0 ? std::nullopt : std::optional(share), share < 0 ? QString() : QStringLiteral("%1%").arg(int(share * 100 + 0.5))); };
    for (const auto &[name, picture] : {std::pair<QString, QWidget *>{tr("Boots recorded"), nullptr}, {tr("Shut down normally"), ring}, {tr("Ended without shutdown"), nullptr},
                                        {tr("Average session"), nullptr}, {tr("Longest session"), nullptr}, {tr("Crash records"), nullptr}}) {
        auto *value = tiles->add(name, picture);
        value->setTextFormat(Qt::RichText);
        value->setMinimumWidth(1);
        tiles_ << value;
    }
    root->addWidget(tiles);

    strip_ = new verdict::Strip;
    stripKey_ = new QPushButton;
    strip_->addKey(stripKey_);
    connect(stripKey_, &QPushButton::clicked, this, [this] { if (const auto act = stripAction_) act(); });
    strip_->hide();
    root->addWidget(strip_);

    empty_ = new QLabel(tr("No boots recorded yet. The first entry appears after the next start."));
    empty_->setObjectName(QStringLiteral("healthCard"));
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setWordWrap(true);
    empty_->hide();
    root->addWidget(empty_, 1);

    calendarCard_ = new QFrame;
    calendarCard_->setObjectName(QStringLiteral("healthCard"));
    auto *inside = new QVBoxLayout(calendarCard_);
    inside->setContentsMargins(0, 0, 0, 0);
    calendar_ = new bootwidgets::Calendar;
    inside->addWidget(calendar_);
    root->addWidget(calendarCard_);
    connect(calendar_, &bootwidgets::Calendar::picked, this, [this](const QString &id) {
        for (int i = 0; i < list_->topLevelItemCount(); ++i) {
            auto *it = list_->topLevelItem(i);
            if (it->data(0, ROLE_BOOT).toString() != id) continue;
            if (it->isHidden()) filter_->setCurrentIndex(filter_->findData(QStringLiteral("all")));
            list_->setCurrentItem(it);
            list_->scrollToItem(it);
            return;
        }
    });

    rows_ = new bootwidgets::Rows(list_);
    list_->setItemDelegate(rows_);
    list_->setHeaderHidden(true);
    list_->setAlternatingRowColors(false);
    list_->setUniformRowHeights(true);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setFrameShape(QFrame::NoFrame);
    list_->setAccessibleName(tr("Recorded boots"));
    for (int c = 1; c < list_->columnCount(); ++c) list_->hideColumn(c);
    list_->header()->setStretchLastSection(false);
    list_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    theme::setLiveSheet(list_, [] { return QStringLiteral("QTreeWidget { background: transparent; border: none; }"); });
    noMatch_ = new QLabel(tr("No boots match."));
    noMatch_->setAlignment(Qt::AlignCenter);
    noMatch_->setProperty("role", "muted");
    noMatch_->hide();
    story_ = new QScrollArea;
    story_->setFrameShape(QFrame::NoFrame);
    story_->setWidgetResizable(true);
    story_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    const auto card = [](std::initializer_list<QWidget *> parts) {
        auto *frame = new QFrame;
        frame->setObjectName(QStringLiteral("healthCard"));
        auto *column = new QVBoxLayout(frame);
        column->setContentsMargins(6, 8, 6, 8);
        for (QWidget *w : parts) column->addWidget(w, 1);
        return frame;
    };
    listCard_ = card({list_, noMatch_});
    storyCard_ = card({story_});
    detail_->setParent(this);
    split_->addWidget(listCard_);
    split_->addWidget(storyCard_);
    split_->setHandleWidth(theme::GAP_S);
    split_->setChildrenCollapsible(false);
    split_->setStretchFactor(0, 44);
    split_->setStretchFactor(1, 56);
    root->addWidget(split_, 1);
    root->addWidget(panel);
    finish(root, new ActionBar(left, keys, right));
    arrangeStudio();
}

void BootPage::arrangeStudio() {
    if (!studio_ || !split_) return;
    const bool stacked = width() < 1000;
    if (const auto wanted = stacked ? Qt::Vertical : Qt::Horizontal; split_->orientation() != wanted) {
        split_->setOrientation(wanted);
        if (stacked) split_->setSizes({260, 420});
        else split_->setSizes({width() * 44 / 100, width() * 56 / 100});
    }
    if (!stacked && !split_->property("placed").toBool() && isVisible()) {
        split_->setProperty("placed", true);
        const QString key = workspace::key(true, QStringLiteral("boot/splitter_h"));
        if (!workspace::settings().contains(key)) split_->setSizes({width() * 44 / 100, width() * 56 / 100});
    }
    listCard_->setMinimumSize(220, stacked ? 200 : 150);
    storyCard_->setMinimumSize(260, stacked ? 340 : 150);
    split_->setMinimumHeight(stacked ? 620 : 330);
    calendar_->setMinimumHeight(height() < 700 ? 160 : 206);
}

void BootPage::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    arrangeStudio();
}

void BootPage::showTotals() {
    const QLocale words(i18n::effective());
    const auto t = bootmodel::totals(boots_);
    const auto put = [this](int i, const QString &value, const QString &aside = {}, const QString &tip = {}) {
        tiles_.at(i)->setText(value.toHtmlEscaped() + (aside.isEmpty() ? QString() : QStringLiteral("<span style='font-size:8pt; font-weight:400;'> &nbsp;%1</span>").arg(aside.toHtmlEscaped())));
        tiles_.at(i)->setToolTip(tip.isEmpty() ? aside : tip);
    };
    const auto day = [&words](qint64 at, const QString &format) { return words.toString(QDateTime::fromSecsSinceEpoch(at).date(), format); };
    const QString none = QStringLiteral("—");
    put(0, QString::number(t.recorded), t.since ? tr("since %1").arg(day(t.since, QStringLiteral("d MMMM"))) : QString());
    const auto share = t.cleanShare();
    put(1, share ? tr("%1 of %2").arg(t.clean).arg(t.clean + t.unclean) : none);
    cleanRing_(share.value_or(-1));
    put(2, QString::number(t.unclean), t.lastUnclean >= 0 ? tr("last: %1").arg(day(boots_.at(t.lastUnclean).start, QStringLiteral("ddd d MMM")) + QStringLiteral(", ") + bootmodel::clock(boots_.at(t.lastUnclean).start)) : QString());
    put(3, t.average ? bootmodel::lasted(*t.average) : none);
    if (t.longest >= 0) {
        const auto &b = boots_.at(t.longest);
        const QString from = day(b.start, QStringLiteral("d MMM")), to = day(b.start + *b.duration, QStringLiteral("d MMM"));
        put(4, bootmodel::lasted(*b.duration), from == to ? from : from + QStringLiteral(" – ") + to);
    } else put(4, none);
    const auto records = data_.value(QStringLiteral("pstore")).toObject().value(QStringLiteral("entries")).toArray().size();
    put(5, QString::number(records), records ? tr("kept by the firmware") : QString(), tr("Records the kernel left in the firmware's memory (pstore) when it crashed."));

    int events = 0, curves = 0;
    for (const auto &b : std::as_const(boots_)) { events += b.events > 0; curves += !b.states.isEmpty(); }
    filter_->setItemText(0, tr("All  %1").arg(t.recorded));
    filter_->setItemText(1, tr("Without shutdown  %1").arg(t.unclean));
    filter_->setItemText(2, tr("With kernel events  %1").arg(events));
    filter_->setItemText(3, tr("With a curve  %1").arg(curves));

    const bool any = list_->topLevelItemCount() > 0;
    empty_->setVisible(!any);
    split_->setVisible(any);
    calendarCard_->setVisible(any);
}

void BootPage::complain(const QString &why) {
    if (!studio_) { info_->setText(why); return; }
    complaint_ = why;
    showStrip();
}

void BootPage::showStrip() {
    using healthboard::Mark;
    compare_->setEnabled(boots_.size() > 1);
    const auto say = [this](Mark mark, const QString &strong, const QString &text, const QString &key, std::function<void()> action) {
        strip_->say(mark, strong, text);
        stripKey_->setText(key);
        stripAction_ = std::move(action);
        strip_->show();
    };
    if (!complaint_.isEmpty()) {
        say(Mark::Problem, complaint_, boots_.isEmpty() ? QString() : tr("The boots below are from an earlier reading."), tr("Refresh"), [this] { reload(); });
        return;
    }
    if (!highlight_.isEmpty()) {
        say(Mark::Watch, highlightText_->text(), {}, tr("Clear highlight"), [this] { highlight_.clear(); applyHighlight(false); });
        return;
    }
    if (const auto w = bootmodel::warning(bootmodel::suspects(boots_))) {
        say(Mark::Watch, w->strong, w->text, tr("Show these boots"), [this, ids = w->ids, why = w->strong] { highlightBoots(ids, why); });
        return;
    }
    strip_->hide();
}

void BootPage::showStory() {
    const auto *it = list_->currentItem();
    if (!it || it->isHidden()) {
        calendar_->select({});
        story_->setWidget(bootwidgets::emptyState(tr("Choose a boot to see what happened in it.")));
        return;
    }
    const QString id = it->data(0, ROLE_BOOT).toString();
    calendar_->select(id);
    bootwidgets::Story s;
    const QJsonArray entries = data_.value(QStringLiteral("pstore")).toObject().value(QStringLiteral("entries")).toArray();
    if (id.isEmpty()) {
        for (const auto &e : entries) if (!e.toObject().contains(QStringLiteral("boot"))) s.records << e.toObject();
    } else {
        const QJsonArray boots = data_.value(QStringLiteral("boots")).toArray();  // newest first
        for (int i = 0; i < boots.size(); ++i) {
            if (boots.at(i).toObject().value(QStringLiteral("boot")).toString() != id) continue;
            s.boot = boots.at(i).toObject();
            s.before = boots.at(i + 1).toObject();
            break;
        }
        for (const auto &i : s.boot.value(QStringLiteral("pstore")).toArray())
            if (const int at = i.toInt(-1); at >= 0 && at < entries.size() && entries.at(at).isObject()) s.records << entries.at(at).toObject();
        s.ambiguous = bootmodel::ambiguousNames(boots_);
        s.details = [this, id] { return detailText(id); };
        s.kernelMessages = [id] {
            const QStringList tail = klogview::fullBootId(id) ? kernelLogTail(id, LOG_LINES) : QStringList();
            return tail.isEmpty() ? tr("No kernel messages of this boot were saved.") : tail.join(QLatin1Char('\n'));
        };
    }
    auto *page = bootwidgets::story(s);
    page->setMinimumWidth(1);
    story_->setWidget(page);
    story_->verticalScrollBar()->setValue(0);
}

void BootPage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    if (!age_.isValid() || age_.elapsed() > 30000) reload();
}

void BootPage::reload() {
    if (busy_) return;
    const QString helper = privileged::helperPath(QStringLiteral("health-reader"));
    if (!QFileInfo(helper).isExecutable()) { complain(tr("health-reader is not installed.")); return; }
    busy_ = true;
    privileged::run(helper, QJsonObject{{QStringLiteral("op"), QStringLiteral("boots")}}, this, [this](const privileged::Result &r) {
        busy_ = false;
        if (!r.reached) { complain(tr("Could not read the boot history: %1").arg(r.message())); return; }
        if (!r.json.value(QStringLiteral("ok")).toBool()) { complain(tr("Could not read the boot history: %1").arg(r.message())); return; }
        if (!r.json.contains(QStringLiteral("boots"))) { complain(tr("The installed health-reader is too old for this page — reinstall Centurion.")); return; }
        apply(r.json);
    });
}

void BootPage::apply(const QJsonObject &r) {
    data_ = r;
    age_.start();
    complaint_.clear();
    const QJsonArray boots = r.value(QStringLiteral("boots")).toArray();
    const QJsonObject ps = r.value(QStringLiteral("pstore")).toObject();
    const QJsonArray entries = ps.value(QStringLiteral("entries")).toArray();

    restoringWorkspace_ = true;
    const bool fromSaved = !list_->currentItem() && !savedBoot_.isEmpty();
    const QString previous = list_->currentItem() ? list_->currentItem()->data(0, ROLE_BOOT).toString() : savedBoot_;
    savedBoot_.clear();
    int retainedMatches = 0;
    const int scroll = list_->verticalScrollBar()->value();
    list_->blockSignals(true);
    list_->clear();
    QTreeWidgetItem *pick = nullptr, *retained = nullptr;
    if (studio_) {  // before the rows: their delegate draws from it
        boots_ = bootmodel::parseAll(boots);
        rows_->setBoots(boots_);
        calendar_->setBoots(boots_);
    }
    const QString prevBoot = r.value(QStringLiteral("previous_unclean")).toObject().value(QStringLiteral("boot")).toString();
    int unclean = 0;
    for (const QJsonValue &v : boots) {
        const QJsonObject b = v.toObject();
        const QString state = b.value(QStringLiteral("state")).toString();
        const QJsonObject curves = b.value(QStringLiteral("curves")).toObject();
        auto *it = new QTreeWidgetItem({when(qint64(b.value(QStringLiteral("start")).toDouble())),
                                        b.contains(QStringLiteral("duration")) ? duration(qint64(b.value(QStringLiteral("duration")).toDouble())) : QStringLiteral("—"),
                                        stateText(state),
                                        b.value(QStringLiteral("event_total")).toInt() ? eventsText(b.value(QStringLiteral("events")).toObject()) : QStringLiteral("—"),
                                        curves.isEmpty() ? QStringLiteral("—") : curvesText(curves)});
        it->setData(0, ROLE_BOOT, b.value(QStringLiteral("boot")).toString());
        it->setData(0, ROLE_BOOT + 1, state);
        it->setData(0, ROLE_BOOT + 2, b.value(QStringLiteral("event_total")).toInt());
        it->setData(0, ROLE_BOOT + 3, !curves.isEmpty());
        if (studio_) {
            const bootmodel::Boot &boot = boots_.at(list_->topLevelItemCount());
            it->setData(0, bootwidgets::Rows::ROLE_INDEX, list_->topLevelItemCount());
            it->setData(0, Qt::AccessibleTextRole, bootmodel::sentence(boot, QDate::currentDate(), QLocale(i18n::effective())));
            it->setToolTip(0, curves.isEmpty() ? QString() : curvesText(curves));
        }
        it->setToolTip(4, tr("Empty: no curve was applied in this boot (stock), or the record is older than the curve journal."));
        const char *c = state == QLatin1String("unclean") ? theme::DANGER : state == QLatin1String("running") ? theme::OK
                        : state == QLatin1String("unknown") ? theme::MUTED : nullptr;
        if (c) for (int i = 0; i < 5; ++i) it->setForeground(i, QColor(QLatin1String(c)));
        glyphs::cell(it, 2, state == QLatin1String("unclean") ? QStringLiteral("missing") : state == QLatin1String("running") ? QStringLiteral("play")
                            : state == QLatin1String("unknown") ? QStringLiteral("off") : QStringLiteral("ok"));
        if (b.value(QStringLiteral("event_total")).toInt()) glyphs::cell(it, 3, QStringLiteral("notice"));
        if (!curves.isEmpty()) glyphs::cell(it, 4, QStringLiteral("curve"));
        list_->addTopLevelItem(it);
        if (!previous.isEmpty() && it->data(0, ROLE_BOOT).toString() == previous) { retained = it; ++retainedMatches; }
        if (state == QLatin1String("unclean")) ++unclean;
        if (!pick && (b.value(QStringLiteral("boot")).toString() == prevBoot && !prevBoot.isEmpty())) pick = it;
    }
    int loose = 0;
    for (const QJsonValue &e : entries) if (!e.toObject().contains(QStringLiteral("boot"))) ++loose;
    if (loose) {
        auto *it = new QTreeWidgetItem({tr("pstore records without a matching boot (%1)").arg(loose), QString(), QString(), QString(), QString()});
        it->setData(0, ROLE_BOOT, QString());
        list_->addTopLevelItem(it);
    }
    if (!pick && list_->topLevelItemCount()) pick = list_->topLevelItem(0);
    list_->blockSignals(false);
    applyFilter();
    applyHighlight(selectHighlight_);
    selectHighlight_ = false;
    if (studio_) { showTotals(); showStrip(); }
    else patterns_->setText(patterns(false));
    if (retainedMatches != 1) retained = nullptr;
    if (retained && !retained->isHidden()) list_->setCurrentItem(retained);
    else if (pick && !pick->isHidden()) list_->setCurrentItem(pick);
    // applyFilter already selected the first visible boot or displayed the empty state.
    if (list_->currentItem() && !list_->currentItem()->isHidden()) showDetail();
    if (retained && !retained->isHidden()) {
        if (fromSaved) list_->scrollToItem(retained);
        else list_->verticalScrollBar()->setValue(scroll);
    }
    restoringWorkspace_ = false;

    bool clearable = false;
    for (const QJsonValue &e : entries) if (e.toObject().value(QStringLiteral("src")).toString() == QLatin1String("pstore")) clearable = true;
    bClear_->setVisible(clearable);   // no pstore records to free: the control does not appear
    info_->setText(boots.isEmpty() ? tr("No boot history yet — centurion-boot-guard records each boot once it is enabled.")
                                   : tr("%1 boot(s) recorded, %2 ended uncleanly. pstore records found: %3.").arg(boots.size()).arg(unclean).arg(entries.size()));
    const QJsonObject pu = r.value(QStringLiteral("previous_unclean")).toObject();
    Q_EMIT previousUnclean(pu.value(QStringLiteral("boot")).toString(), qint64(pu.value(QStringLiteral("end")).toDouble()));
}

void BootPage::showDetail() {
    auto *it = list_->currentItem();
    if (!it || it->isHidden()) { bKlog_->setEnabled(false); detail_->clear(); if (studio_) showStory(); return; }
    const QString id = it->data(0, ROLE_BOOT).toString();
    bKlog_->setEnabled(klogview::fullBootId(id));
    bKlog_->setToolTip(tr("Open exact boot UUID records; legacy tags are separate candidates."));
    if (studio_) showStory();
    else detail_->setPlainText(detailText(id));
}

QString BootPage::currentBoot() const {
    const auto *it = list_->currentItem();
    return it && !it->isHidden() ? it->data(0, ROLE_BOOT).toString() : QStringLiteral("-");
}

QString BootPage::detailText(const QString &id) const {
    const QJsonArray entries = data_.value(QStringLiteral("pstore")).toObject().value(QStringLiteral("entries")).toArray();
    auto entryText = [](const QJsonObject &e) {
        return tr("── pstore: %1 (%2, %3, %4) ──\n%5\n").arg(e.value(QStringLiteral("name")).toString(), e.value(QStringLiteral("kind")).toString(),
                   e.value(QStringLiteral("src")).toString(), when(qint64(e.value(QStringLiteral("t")).toDouble())), e.value(QStringLiteral("text")).toString());
    };
    QString out;
    if (id.isEmpty()) {   // the unattributed pstore records
        for (const QJsonValue &v : entries) if (!v.toObject().contains(QStringLiteral("boot"))) out += entryText(v.toObject()) + QLatin1Char('\n');
        return out;
    }
    QJsonObject b;
    for (const QJsonValue &v : data_.value(QStringLiteral("boots")).toArray()) if (v.toObject().value(QStringLiteral("boot")).toString() == id) b = v.toObject();
    if (b.isEmpty()) return {};
    const QString state = b.value(QStringLiteral("state")).toString();
    out += tr("Boot %1 — %2\n").arg(id, stateText(state));
    out += tr("Started: %1").arg(when(qint64(b.value(QStringLiteral("start")).toDouble())));
    if (b.contains(QStringLiteral("end"))) out += tr("   Last seen alive: %1").arg(when(qint64(b.value(QStringLiteral("end")).toDouble())));
    out += QLatin1String("\n");
    // ACPI FPDT: the firmware's own timing of this boot (recorded only while the boot was running).
    const QJsonObject fw = b.value(QStringLiteral("fpdt")).toObject();
    if (fw.value(QStringLiteral("firmware_ms")).isDouble()) {
        out += tr("Firmware (FPDT): %1 s until the OS loader started").arg(fw.value(QStringLiteral("firmware_ms")).toDouble() / 1000.0, 0, 'f', 1);
        if (fw.value(QStringLiteral("loader_ms")).isDouble())
            out += tr(", then %1 s in the loader").arg(fw.value(QStringLiteral("loader_ms")).toDouble() / 1000.0, 0, 'f', 1);
        out += QLatin1String("\n");
    }
    const QJsonObject ev = b.value(QStringLiteral("events")).toObject();
    if (!ev.isEmpty()) out += tr("Kernel events: %1\n").arg(eventsText(ev));
    const QJsonObject cv = b.value(QStringLiteral("curves")).toObject();
    if (!cv.isEmpty()) out += tr("Curves: %1\n").arg(curvesText(cv));
    // The values each curve had at the end of the boot (newer journal lines): for a crash, which core ran which offset.
    const QJsonObject vals = b.value(QStringLiteral("curve_values")).toObject();
    for (auto it = vals.begin(); it != vals.end(); ++it) {
        const QStringList lines = curvevalues::lines(it.key(), it.value().toObject().value(QStringLiteral("values")));
        if (lines.isEmpty()) continue;
        out += tr("%1 at the end of this boot:\n").arg(curvevalues::label(it.value().toObject().value(QStringLiteral("state")).toString(),
                                                                           it.value().toObject().value(QStringLiteral("fp")).toString()));
        for (const QString &l : lines) out += QStringLiteral("  ") + l + QLatin1Char('\n');
    }
    out += comparedWithPrevious(b);
    const QJsonArray flight = b.value(QStringLiteral("flight")).toArray();
    if (!flight.isEmpty()) out += QLatin1Char('\n') + flightrec::text(flight);
    if (state == QLatin1String("unclean")) {
        out += QLatin1Char('\n');
        for (const QJsonValue &i : b.value(QStringLiteral("pstore")).toArray()) {
            const int index = i.toInt(-1);
            if (index >= 0 && index < entries.size() && entries.at(index).isObject()) out += entryText(entries.at(index).toObject()) + QLatin1Char('\n');
        }
        const QStringList tail = klogview::fullBootId(id) ? kernelLogTail(id,LOG_LINES) : QStringList{};
        if (!uniqueBootPrefix(id)) out += tr("Legacy log attribution unavailable: boot prefix is missing or ambiguous.\n");
        out += tail.isEmpty() ? tr("── no saved kernel-log lines for this boot ──\n")
                              : tr("── last %1 saved kernel-log lines of this boot ──\n%2\n").arg(tail.size()).arg(tail.join(QLatin1Char('\n')));
        if (uniqueBootPrefix(id)) {
            const auto legacy=kernelLogTail(id.left(8),LOG_LINES);
            if (!legacy.isEmpty()) out += tr("── Legacy prefix candidates (not verified as this boot) ──\n%1\n").arg(legacy.join(QLatin1Char('\n')));
        }
    }
    return out;
}

void BootPage::clearPstore() {
    const QJsonArray entries = data_.value(QStringLiteral("pstore")).toObject().value(QStringLiteral("entries")).toArray();
    int n = 0;
    for (const QJsonValue &e : entries) if (e.toObject().value(QStringLiteral("src")).toString() == QLatin1String("pstore")) ++n;
    if (QMessageBox::question(this, tr("Archive and clear pstore"),
            tr("Copy %1 pstore record(s) to /var/lib/centurion/pstore (kernel addresses removed) and then delete them from /sys/fs/pstore?\n\n"
               "Deleting them frees the EFI variables they occupy. Records that cannot be archived are left where they are.").arg(n))
        != QMessageBox::Yes) return;
    bClear_->setEnabled(false);
    privileged::run(privileged::helperPath(QStringLiteral("tune-helper")), QJsonObject{{QStringLiteral("op"), QStringLiteral("pstore_clear")}}, this,
                    [this](const privileged::Result &r) {
        bClear_->setEnabled(true);
        if (!r.ok()) QMessageBox::warning(this, tr("Archive and clear pstore"), tr("pstore was not (fully) cleared: %1").arg(r.message()));
        age_.invalidate();
        reload();
    }, 120000);
}

int BootPage::flightInterval() {
    QFile f(QString::fromLatin1(FLIGHT_CONF));
    const int v = f.open(QIODevice::ReadOnly) ? f.read(16).trimmed().toInt() : 0;
    return QList<int>{5, 10, 30, 60}.contains(v) ? v : 5;
}

void BootPage::setFlightInterval() {
    const int want = interval_->currentData().toInt();
    if (want == flightInterval()) return;
    interval_->setEnabled(false);
    privileged::run(privileged::helperPath(QStringLiteral("tune-helper")), QJsonObject{{"op", "flight_interval"}, {"seconds", want}}, this,
                    [this](const privileged::Result &r) {
        interval_->setEnabled(true);
        if (!r.ok()) QMessageBox::warning(this, tr("Flight recorder"), tr("The interval was not changed: %1").arg(r.message()));
        interval_->setCurrentIndex(qMax(0, interval_->findData(flightInterval())));   // show what is in effect
    });
}

QString BootPage::logPath() {
    QString dir = qEnvironmentVariable("XDG_STATE_HOME");  // GenericStateLocation needs Qt 6.7
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
    return dir + QStringLiteral("/centurion/kernel.log");
}

QStringList BootPage::kernelLogTail(const QString &bootId, int lines) {
    QStringList out;
    for (const QString &path : {logPath() + QStringLiteral(".1"), logPath()}) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        if (f.size() > TAIL_BYTES) { f.seek(f.size() - TAIL_BYTES); f.readLine(); }
        while (!f.atEnd()) {
            const QString l = QString::fromUtf8(f.readLine()).trimmed();
            const auto parsed=klogview::parse(l);
            if (!parsed || parsed->boot!=bootId.toLower()) continue;
            out << l;
            if (out.size() > lines) out.removeFirst();
        }
    }
    return out;
}

void BootPage::applyFilter() {
    const QString mode = filter_ ? filter_->currentData().toString() : QStringLiteral("all");
    for (int i = 0; i < list_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *it = list_->topLevelItem(i);
        bool show = true;
        if (mode == QLatin1String("unclean")) show = it->data(0, ROLE_BOOT + 1).toString() == QLatin1String("unclean");
        else if (mode == QLatin1String("events")) show = it->data(0, ROLE_BOOT + 2).toInt() > 0;
        else if (mode == QLatin1String("curves")) show = it->data(0, ROLE_BOOT + 3).toBool();
        it->setHidden(!show);
    }
    if (studio_) {
        QSet<QString> ids;
        for (int i = 0; i < list_->topLevelItemCount(); ++i) if (!list_->topLevelItem(i)->isHidden()) ids.insert(list_->topLevelItem(i)->data(0, ROLE_BOOT).toString());
        calendar_->setShown(ids);
        noMatch_->setVisible(ids.isEmpty() && list_->topLevelItemCount());
        list_->setVisible(noMatch_->isHidden());
    }
    if (!list_->currentItem() || list_->currentItem()->isHidden()) {
        QTreeWidgetItem *first = nullptr;
        for (int i = 0; i < list_->topLevelItemCount() && !first; ++i)
            if (!list_->topLevelItem(i)->isHidden()) first = list_->topLevelItem(i);
        list_->setCurrentItem(first);   // none: the detail of a hidden boot must not stay on screen
        if (!first) { bKlog_->setEnabled(false); detail_->setPlainText(list_->topLevelItemCount() ? tr("No recorded boot matches this filter.") : QString()); if (studio_) showStory(); }
    }
}

void BootPage::highlightBoots(const QStringList &bootIds, const QString &why) {
    highlight_ = QSet<QString>(bootIds.cbegin(), bootIds.cend());
    highlightWhy_ = why;
    if (filter_ && filter_->currentData().toString() != QLatin1String("all")) {
        // A filter must not hide the boots that were asked for; the saved choice is not touched.
        const QSignalBlocker blocker(filter_);
        filter_->setCurrentIndex(filter_->findData(QStringLiteral("all")));
        applyFilter();
    }
    if (list_->topLevelItemCount()) applyHighlight(true);
    else selectHighlight_ = true;
    if (!age_.isValid() || age_.elapsed() > 30000) reload();
}

void BootPage::applyHighlight(bool select) {
    QColor tint{QLatin1String(theme::WARN)};
    tint.setAlpha(70);
    int shown = 0;
    QTreeWidgetItem *first = nullptr;
    for (int i = 0; i < list_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *it = list_->topLevelItem(i);
        const QString id = it->data(0, ROLE_BOOT).toString();
        const bool on = !id.isEmpty() && highlight_.contains(id);
        for (int c = 0; c < list_->columnCount(); ++c) it->setBackground(c, on ? QBrush(tint) : QBrush());
        if (studio_) it->setData(0, bootwidgets::Rows::ROLE_MARKED, on);
        if (on) { ++shown; if (!first) first = it; }
    }
    highlightBar_->setVisible(!studio_ && !highlight_.isEmpty());
    if (highlight_.isEmpty()) { if (studio_) showStrip(); return; }
    QString text = tr("%1 boot(s) highlighted: %2").arg(shown).arg(highlightWhy_);
    if (shown < highlight_.size() && list_->topLevelItemCount())
        text += QLatin1Char(' ') + tr("(%1 no longer in the recorded history)").arg(highlight_.size() - shown);
    highlightText_->setText(text);
    if (studio_) showStrip();
    if (select && first) {
        list_->setCurrentItem(first);
        list_->scrollToItem(first, QAbstractItemView::PositionAtCenter);
    }
}

QString BootPage::patterns(bool everyCurve) const {
    const QJsonArray boots = data_.value(QStringLiteral("boots")).toArray();
    int ended = 0, unclean = 0, timed = 0;
    qint64 total = 0, longest = 0;
    QMap<QString, QPair<int, int>> byCurves;   // curves in effect at the end → (ended boots, unclean)
    for (const QJsonValue &v : boots) {
        const QJsonObject b = v.toObject();
        const QString state = b.value(QStringLiteral("state")).toString();
        if (state != QLatin1String("clean") && state != QLatin1String("unclean")) continue;
        ++ended;
        const bool bad = state == QLatin1String("unclean");
        unclean += bad;
        if (b.contains(QStringLiteral("duration"))) {   // a boot without an end time has no length to average
            const qint64 d = qint64(b.value(QStringLiteral("duration")).toDouble());
            total += d;
            longest = std::max(longest, d);
            ++timed;
        }
        const QJsonObject c = b.value(QStringLiteral("curves")).toObject();
        auto &slot = byCurves[c.isEmpty() ? tr("stock (no curve)") : lastCurvesText(c)];
        ++slot.first;
        slot.second += bad;
    }
    if (!ended) return {};
    QStringList lines;
    lines << tr("<b>Patterns</b> over %1 finished boot(s): %2 unclean (%3%), average session %4, longest %5.")
                 .arg(ended).arg(unclean).arg(unclean * 100 / ended)
                 .arg(timed ? duration(total / timed) : QStringLiteral("—"), timed ? duration(longest) : QStringLiteral("—"));
    if (unclean && byCurves.size() > 1) {
        QStringList rows;
        for (auto it = byCurves.cbegin(); it != byCurves.cend(); ++it) {
            const int pct = it.value().second * 100 / it.value().first;
            const bool flagged = pct >= 50 && it.value().second >= 2;
            if (!everyCurve && !flagged) continue;   // on screen: one row per curve sequence would bury the page
            const QString row = tr("%1: %2 of %3 unclean").arg(it.key().toHtmlEscaped()).arg(it.value().second).arg(it.value().first);
            rows << (flagged ? QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::DANGER), row) : row);
        }
        if (!rows.isEmpty()) {
            lines << tr("By curve in effect — %1").arg(rows.join(QStringLiteral(" · ")));
            lines << QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::MUTED),
                         tr("Red: half or more of the boots with that curve ended uncleanly — test it at stock before blaming hardware."));
        }
    }
    return lines.join(QStringLiteral("<br>"));
}

QString BootPage::comparedWithPrevious(const QJsonObject &boot) const {
    const QJsonArray boots = data_.value(QStringLiteral("boots")).toArray();   // newest first
    int at = -1;
    for (int i = 0; i < boots.size(); ++i)
        if (boots.at(i).toObject().value(QStringLiteral("boot")) == boot.value(QStringLiteral("boot"))) { at = i; break; }
    if (at < 0 || at + 1 >= boots.size()) return {};
    const QJsonObject prev = boots.at(at + 1).toObject();
    return tr("Compared with the boot before (%1):\n%2\n").arg(when(prev.value(QStringLiteral("start")).toInteger()), compareBoots(prev, boot));
}

bool BootPage::uniqueBootPrefix(const QString &id) const {
    if (id.size() < 8) return false;
    int matches = 0;
    for (const auto &v : data_.value(QStringLiteral("boots")).toArray())
        if (v.toObject().value(QStringLiteral("boot")).toString().startsWith(id.left(8))) ++matches;
    return matches == 1;
}

QString BootPage::compareBoots(const QJsonObject &before, const QJsonObject &after) const {
    QStringList out;
    const auto unknown = tr("unknown / not recorded");
    const auto text = [&unknown](const QJsonValue &v) -> QString {
        if (v.isString() && !v.toString().isEmpty()) return v.toString();
        if (v.isDouble() && v.toInteger(-1) >= 0) return QString::number(v.toInteger());
        return unknown;
    };
    out << tr("Before: %1").arg(text(before.value(QStringLiteral("boot")))) << tr("After: %1").arg(text(after.value(QStringLiteral("boot"))));
    auto compareObject = [&](const QString &title, const QJsonObject &a, const QJsonObject &b, const QStringList &expected = {}) {
        out << QString() << title;
        QStringList keys = a.keys() + b.keys() + expected;
        keys.removeDuplicates(); keys.sort();
        if (keys.isEmpty()) out << unknown;
        for (const auto &key : keys) {
            const auto x = text(a.value(key)), y = text(b.value(key));
            if (x == unknown || y == unknown || x != y) out << QStringLiteral("  %1: %2 → %3").arg(key, x, y);
            else out << tr("  %1: %2 (unchanged)").arg(key, x);
        }
    };
    compareObject(tr("Recorded versions"), before.value(QStringLiteral("versions")).toObject(), after.value(QStringLiteral("versions")).toObject(), {QStringLiteral("kernel"), QStringLiteral("bios"), QStringLiteral("microcode"), QStringLiteral("nvidia")});
    compareObject(tr("Recorded curve states (missing does not establish stock)"), before.value(QStringLiteral("curves")).toObject(), after.value(QStringLiteral("curves")).toObject());
    const auto sa = before.value(QStringLiteral("state")).toString(), sb = after.value(QStringLiteral("state")).toString();
    out << QString() << tr("Boot state: %1 → %2").arg(stateText(sa), stateText(sb));
    out << tr("Recorded duration (seconds): %1 → %2").arg(text(before.value(QStringLiteral("duration"))), text(after.value(QStringLiteral("duration"))));
    out << tr("Firmware time until the OS loader (ms, FPDT): %1 → %2").arg(text(before.value(QStringLiteral("fpdt")).toObject().value(QStringLiteral("firmware_ms"))),
                                                                         text(after.value(QStringLiteral("fpdt")).toObject().value(QStringLiteral("firmware_ms"))));
    if (sa == QLatin1String("clean") && sb == QLatin1String("clean")) {
        out << tr("Recorded kernel event total: %1 → %2").arg(text(before.value(QStringLiteral("event_total"))), text(after.value(QStringLiteral("event_total"))));
        compareObject(tr("Recorded event categories"), before.value(QStringLiteral("events")).toObject(), after.value(QStringLiteral("events")).toObject());
    } else out << tr("Kernel event counts are not comparable: both boots must have a clean recorded end.");
    const auto pstoreCount = [&unknown](const QJsonObject &boot) {
        const auto v = boot.value(QStringLiteral("pstore"));
        return v.isArray() ? QString::number(v.toArray().size()) : unknown;
    };
    out << tr("Attributed pstore entries (not a crash count): %1 → %2").arg(pstoreCount(before), pstoreCount(after));
    out << tr("Boot guard / preset history: unavailable in this snapshot.");
    return out.join(QLatin1Char('\n'));
}

void BootPage::compareSelectedBoots() {
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("compareBoots")); dlg.setWindowTitle(tr("Compare boots")); dlg.resize(800, 620);
    auto *layout = new QVBoxLayout(&dlg);
    auto *before = studio_ ? new pageparts::Choice : new QComboBox; auto *after = studio_ ? new pageparts::Choice : new QComboBox;
    // Freeze the visible records; a subsequent helper refresh cannot replace one of the selected boots.
    QMap<QString, QJsonObject> captured;
    QSet<QString> duplicate;
    for (const auto &v : data_.value(QStringLiteral("boots")).toArray()) {
        const auto b = v.toObject(); const auto id = b.value(QStringLiteral("boot")).toString();
        if (!klogview::fullBootId(id)) continue;
        if (captured.contains(id)) duplicate.insert(id);
        captured.insert(id, b);
    }
    for (int i = 0; i < list_->topLevelItemCount(); ++i) {
        auto *row = list_->topLevelItem(i); const auto id = row->data(0, ROLE_BOOT).toString();
        if (row->isHidden() || !captured.contains(id) || duplicate.contains(id)) continue;
        const auto label = row->text(0) + QStringLiteral(" · ") + id;
        before->addItem(label, id); after->addItem(label, id);
    }
    // Freeze the bounded saved log once, not on each combo-box change. Only
    // full UUIDs are comparable; a lexical address is not physical device identity.
    std::map<QString, bootcomparison::Boot> evidence;
    bool logLimited = false, logRead = false;
    const QRegularExpression device(QStringLiteral(R"((?:\b[0-9a-fA-F]{4}:)?\b[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-7]\b|\bnvme[0-9]+(?:n[0-9]+)?\b)"));
    for (const QString &path : {logPath() + QStringLiteral(".1"), logPath()}) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        logRead = true;
        if (f.size() > TAIL_BYTES) { logLimited = true; if (!f.seek(f.size()-TAIL_BYTES)) continue; f.readLine(65537); }
        qint64 remaining = TAIL_BYTES;
        while (!f.atEnd() && remaining > 0) {
            const auto raw = f.readLine(qMin(qint64(65537),remaining+1));
            if (raw.isEmpty()) break;
            remaining -= raw.size();
            if (remaining < 0 || raw.size() > 65536 || !raw.endsWith('\n')) { logLimited=true; break; }
            const auto line = klogview::parse(QString::fromUtf8(raw));
            if (!line || !klogview::fullBootId(line->boot) || !captured.contains(line->boot) || duplicate.contains(line->boot)) continue;
            const QString message = line->message().toString();
            const auto ev = eventinfo::classifyLine(message);
            QString category;
            if (!ev.isEmpty()) {
                const auto m = device.match(message);
                const auto code = ev.value(QStringLiteral("code"));
                category = ev.value(QStringLiteral("kind")).toString() + QStringLiteral(" / ") + ev.value(QStringLiteral("level")).toString() + QStringLiteral(" / ") + ev.value(QStringLiteral("title")).toString();
                if (code.isDouble()) category += QStringLiteral(" / ") + QString::number(code.toInt());
                category += QStringLiteral(" / ") + (m.hasMatch() ? m.captured().toLower() : tr("Device not identified"));
            }
            evidence[line->boot].add(line->seq, {line->text.toStdString(),category.toStdString()});
        }
        if (!f.atEnd()) logLimited=true;
    }
    const auto observations = std::make_shared<const std::map<QString,bootcomparison::Boot>>(std::move(evidence));
    layout->addWidget(new QLabel(tr("Before"))); layout->addWidget(before);
    layout->addWidget(new QLabel(tr("After"))); layout->addWidget(after);
    auto *detail = new QPlainTextEdit; detail->setReadOnly(true); layout->addWidget(detail, 1);
    QTreeWidget *table = nullptr;
    QCheckBox *onlyChanged = nullptr;
    QLabel *said = nullptr;
    if (studio_) {
        while (QLayoutItem *item = layout->takeAt(0)) { if (auto *label = qobject_cast<QLabel *>(item->widget())) delete label; delete item; }
        detail->hide();
        dlg.resize(900, 660);
        auto *choice = new QHBoxLayout;
        auto *arrow = new QLabel(QStringLiteral("→"));
        for (QComboBox *box : {before, after}) {
            for (int i = 0; i < box->count(); ++i) {
                const auto id = box->itemData(i).toString();
                box->setItemData(i, id, Qt::ToolTipRole);
                box->setItemText(i, bootmodel::sentence(bootmodel::parse(captured.value(id)), QDate::currentDate(), QLocale(i18n::effective())));
            }
            box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        }
        before->setAccessibleName(tr("Before"));
        after->setAccessibleName(tr("After"));
        choice->addWidget(before, 1);
        choice->addWidget(arrow);
        choice->addWidget(after, 1);
        layout->addLayout(choice);
        onlyChanged = new QCheckBox(tr("Only differences"));
        onlyChanged->setChecked(true);
        layout->addWidget(onlyChanged);
        table = new QTreeWidget;
        table->setHeaderLabels({QString(), tr("Before"), tr("After")});
        table->setRootIsDecorated(false);
        table->setUniformRowHeights(true);
        table->setSelectionMode(QAbstractItemView::ExtendedSelection);
        layout->addWidget(table, 1);
        said = cards::remark();
        layout->addWidget(said);
    }
    if (before->count() > 1) before->setCurrentIndex(1);
    if (const auto *row = list_->currentItem(); row && !row->isHidden()) after->setCurrentIndex(qMax(0, after->findData(row->data(0, ROLE_BOOT))));
    // The boot before the chosen one stands beside it.
    if (studio_ && after->currentIndex() + 1 < before->count()) before->setCurrentIndex(after->currentIndex() + 1);
    auto update = [=, this] {
        const QString a = before->currentData().toString(), b = after->currentData().toString();
        if (table) {
            table->clear();
            said->clear();
            if (a.isEmpty() || b.isEmpty() || a == b) { said->setText(tr("Select two different visible boot records.")); return; }
            auto rows = bootmodel::changes(captured.value(a), captured.value(b));
            const auto counts = [&](const QString &id) {
                const auto it = observations->find(id);
                return it == observations->end() ? std::map<std::string, uint64_t>{} : it->second.counts();
            };
            const auto left = counts(a), right = counts(b);
            QSet<QString> keys;
            for (const auto *side : {&left, &right}) for (const auto &[key, count] : *side) { Q_UNUSED(count); keys.insert(QString::fromStdString(key)); }
            QStringList sorted = keys.values();
            sorted.sort();
            for (const QString &key : std::as_const(sorted)) {
                const auto shown = [&key](const auto &side) {
                    const auto count = bootcomparison::observed(side, key.toStdString());
                    return count ? QString::number(qulonglong(*count)) : BootPage::tr("not seen in the saved log");
                };
                rows.append({tr("Saved kernel messages"), key, shown(left), shown(right), shown(left) != shown(right)});
            }
            QTreeWidgetItem *group = nullptr;
            int differences = 0;
            for (const auto &row : std::as_const(rows)) {
                differences += row.changed;
                if (onlyChanged->isChecked() && !row.changed) continue;
                if (!group || group->text(0) != row.group) {
                    group = new QTreeWidgetItem(table, {row.group});
                    QFont strong = table->font();
                    strong.setWeight(QFont::DemiBold);
                    group->setFont(0, strong);
                    group->setFirstColumnSpanned(true);
                }
                auto *item = new QTreeWidgetItem(group, {row.label, row.before, row.after});
                if (row.changed) glyphs::cell(item, 0, QStringLiteral("compare"));
                for (int c = 0; c < 3; ++c) item->setToolTip(c, item->text(c));
            }
            table->expandAll();
            QStringList notes{differences ? tr("%1 difference(s).").arg(differences) : tr("Nothing changed.")};
            if (!logRead) notes << tr("Saved kernel log unavailable.");
            else if (logLimited) notes << tr("Only the newest part of the saved kernel log was compared.");
            said->setText(notes.join(QLatin1Char(' ')));
            return;
        }
        if (a.isEmpty() || b.isEmpty() || a == b) { detail->setPlainText(tr("Select two different visible boot records.")); return; }
        QString text = compareBoots(captured.value(a), captured.value(b));
        text += QStringLiteral("\n\n") + tr("Saved kernel observations by kind, severity, code and reported device label (not physical identity):");
        text += QStringLiteral("\n") + tr("Only retained classified records are counted; an absent observation is not zero incidents.");
        if (!logRead) text += QStringLiteral("\n") + tr("Saved kernel log unavailable.");
        if (logLimited) text += QStringLiteral("\n") + tr("Saved log comparison is bounded or incomplete.");
        const auto counts = [&](const QString &id) {
            const auto it = observations->find(id);
            if (it == observations->end()) return std::map<std::string,uint64_t>{};
            text += QStringLiteral("\n") + tr("%1: %2 retained sequences, %3 duplicates, %4 conflicting sequences discarded.").arg(id).arg(qulonglong(it->second.records.size())).arg(qulonglong(it->second.duplicates)).arg(qulonglong(it->second.conflicts));
            if (it->second.capped) text += QStringLiteral("\n") + tr("Sequence limit reached.");
            return it->second.counts();
        };
        const auto left = counts(a), right = counts(b);
        QSet<QString> keys;
        for (const auto &[key,count] : left) { Q_UNUSED(count); keys.insert(QString::fromStdString(key)); }
        for (const auto &[key,count] : right) { Q_UNUSED(count); keys.insert(QString::fromStdString(key)); }
        QStringList sorted = keys.values(); sorted.sort();
        const auto display = [&](const auto &map, const QString &key) {
            const auto count=bootcomparison::observed(map,key.toStdString());
            return count ? QString::number(qulonglong(*count)) : tr("Not observed / unknown");
        };
        for (const auto &key : sorted) text += QStringLiteral("\n  %1: %2 → %3").arg(key,display(left,key),display(right,key));
        if (sorted.isEmpty()) text += QStringLiteral("\n") + tr("No classified observations in the retained log for these boots.");
        detail->setPlainText(text);
    };
    connect(before, &QComboBox::currentIndexChanged, &dlg, update);
    connect(after, &QComboBox::currentIndexChanged, &dlg, update);
    if (table) {
        connect(onlyChanged, &QCheckBox::toggled, &dlg, update);
        table->header()->setSectionResizeMode(QHeaderView::Interactive);
        table->setColumnWidth(0, 300);
        table->setColumnWidth(1, 270);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    update(); dlg.exec();
}

void BootPage::saveReport() {
    const QString file = QFileDialog::getSaveFileName(this, tr("Save boot report"),
        QDir::homePath() + QStringLiteral("/centurion-boots-%1.txt").arg(QDate::currentDate().toString(Qt::ISODate)),
        tr("Text files (*.txt);;All files (*)"));
    if (file.isEmpty()) return;
    QStringList out{tr("Centurion boot history — %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))), QString()};
    for (const QJsonValue &v : data_.value(QStringLiteral("boots")).toArray()) {
        const QJsonObject b = v.toObject();
        out << QStringLiteral("%1  %2  %3  %4  %5").arg(when(qint64(b.value(QStringLiteral("start")).toDouble())),
                   b.contains(QStringLiteral("duration")) ? duration(qint64(b.value(QStringLiteral("duration")).toDouble())) : QStringLiteral("—"),
                   stateText(b.value(QStringLiteral("state")).toString()),
                   eventsText(b.value(QStringLiteral("events")).toObject()), curvesText(b.value(QStringLiteral("curves")).toObject()));
    }
    QString plain = patterns(true);
    plain.replace(QStringLiteral("<br>"), QStringLiteral("\n")).remove(QRegularExpression(QStringLiteral("<[^>]*>")));
    out << QString() << plain;
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QMessageBox::warning(this, tr("Save boot report"), tr("Cannot write %1: %2").arg(file, f.errorString()));
        return;
    }
    f.write((out.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8());
}
