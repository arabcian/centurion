#include "decisionmargins.h"
// What the four views of the Optimize page show. The frame around them is in optimizestudio.cpp.
#include "autotunereport.h"
#include "bootadvisor.h"
#include "calibrationdialog.h"
#include "calibrationreportpage.h"
#include "consolelog.h"
#include "diagsources.h"
#include "effectadvice.h"
#include "workloadnote.h"
#include "i18n.h"
#include "knobcatalog.h"
#include "int64spinbox.h"
#include "knobrow.h"
#include "lazywidget.h"
#include "mangohud.h"
#include "optimizeparts.h"
#include "optimizestudio.h"
#include "presetapprovals.h"
#include "tuneissues.h"
#include "scenes.h"
#include "theme.h"
#include "tunerail.h"
#include "tuningviewstate.h"
#include "unlock.h"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

using namespace optimizeparts;
using tuneplan::Change;
using tuneplan::Plan;

namespace optimizestudio {

static constexpr int FOUND = 40, VALUES = 6, HELP = 260;  // matches of a search, values of one setting, letters of a help text at first
static const QString SIGNATURE = QStringLiteral("/var/lib/centurion/signature.json");
static const QString OUTCOMES = QStringLiteral("/var/lib/centurion/outcomes.json");

// ── parts of the panel at the right ─────────────────────────────────────────

/// Its scroll bar has a place of its own, so the content keeps one width and one middle.
class SideArea final : public QScrollArea {
public:
    SideArea() : column_(new QVBoxLayout(host_ = new QWidget)) {
        knobs::steadyBar(this);
        column_->setSpacing(theme::GAP_XS);
        setWidget(host_);
        take(0);
    }
    QVBoxLayout *column() const { return column_; }
protected:
    void resizeEvent(QResizeEvent *e) override { QScrollArea::resizeEvent(e); take(width() - viewport()->width()); }
private:
    void take(int bar) { column_->setContentsMargins(14, 16, std::max(0, 14 - bar), 14); }
    QWidget *host_;
    QVBoxLayout *column_;
};
static SideArea *sidePanel(QVBoxLayout *&column) {
    auto *area = new SideArea;
    column = area->column();
    return area;
}
static void empty(QVBoxLayout *column) {
    while (QLayoutItem *item = column->takeAt(0)) {
        if (QWidget *w = item->widget()) { w->hide(); w->deleteLater(); }
        delete item;
    }
}
/// Empties a side panel and lets it be filled again as one picture: nothing is drawn while the old widgets go and the
/// new ones take their places, and a panel that still tells about the same thing stays where it was scrolled to.
class Refill final {
public:
    Refill(QVBoxLayout *column, const QString &subject) : host_(column->parentWidget()) {
        for (QWidget *w = host_; w && !area_; w = w->parentWidget()) area_ = qobject_cast<QScrollArea *>(w);
        if (area_) {
            area_->setUpdatesEnabled(false);
            if (area_->property("subject").toString() == subject) at_ = area_->verticalScrollBar()->value();
            area_->setProperty("subject", subject);
            knobs::holdFocus(area_);
        }
        empty(column);
    }
    ~Refill() {
        if (!area_) return;
        knobs::placeNow(area_, [this] { return at_; });
        area_->setUpdatesEnabled(true);
    }
    Q_DISABLE_COPY_MOVE(Refill)
private:
    QWidget *host_;
    QScrollArea *area_ = nullptr;
    int at_ = 0;
};
static QLabel *words(QVBoxLayout *column, const QString &text, const char *role = "sensorDetail", Qt::Alignment side = Qt::AlignLeft) {
    auto *l = new QLabel(text);
    l->setProperty("role", role);
    l->setWordWrap(true);
    l->setAlignment(side | Qt::AlignVCenter);
    column->addWidget(l);
    return l;
}

/// A line whose link calls `go`.
static QLabel *linkWords(QVBoxLayout *column, const QString &html, QObject *context, const std::function<void()> &go) {
    QLabel *l = words(column, html);
    l->setTextFormat(Qt::RichText);
    QObject::connect(l, &QLabel::linkActivated, context, go);
    return l;
}
struct Head { dials::GlyphTile *tile; QLabel *title, *under; };
/// What the panel is about: every one starts like this, on the same lines.
static Head head(QVBoxLayout *column, const QString &glyph, const QString &title, const QString &under) {
    auto *tile = new dials::GlyphTile(glyph, 48, &theme::ACCENT);
    column->addWidget(tile, 0, Qt::AlignHCenter);
    column->addSpacing(2);
    QLabel *name = words(column, title, "cardTitle", Qt::AlignHCenter);
    name->setTextFormat(Qt::PlainText);
    QLabel *line = words(column, under, "muted", Qt::AlignHCenter);
    line->setTextFormat(Qt::PlainText);
    line->setTextInteractionFlags(Qt::TextSelectableByMouse);
    line->setVisible(!under.isEmpty());
    column->addSpacing(theme::GAP_XS);
    return {tile, name, line};
}
static void tell(QLabel *line, const QString &text) {
    if (line->text() != text) line->setText(text);
    line->setVisible(!text.isEmpty());
}
static void caption(QVBoxLayout *column, const QString &text) {
    column->addSpacing(theme::GAP_S);
    words(column, text, "groupTitle");
}
static void fact(QVBoxLayout *column, const QString &name, const QString &value, bool under = false) { column->addWidget(new Fact(name, value, under)); }
static QPushButton *key(const QString &text, const char *glyph) {
    auto *k = new QPushButton(text);
    glyphs::button(k, glyph);
    k->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return k;
}
/// Long words of paths and command lines may break, else one of them makes the whole panel wider than its place.
static QString breakable(QString text) {
    for (const char *at : {"/", ",", "=", ".", "_"}) text.replace(QLatin1String(at), QLatin1String(at) + QStringLiteral("\u200b"));
    return text;
}
/// A list of a view: the names of the columns, then the rows. They start at the same height in every view; what a
/// list is about stands in the panel beside it.
static QWidget *listPage(knobs::Heads *heads, knobs::List *list) {
    list->setHeads(heads);
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(0, 6, 0, 6);
    column->setSpacing(0);
    if (heads) column->addWidget(heads);
    column->addWidget(list, 1);
    return page;
}
/// As much of a help text as fits a line: its first sentence.
static QString firstSentence(const QString &help) {
    const qsizetype end = help.indexOf(QStringLiteral(". "));
    return help.left(end < 0 ? help.size() : end).trimmed();
}

/// The unit a plain number of this setting has: "µs", "kHz"…; empty for a count or where it is not known.
static QString unitOf(const auto &r) {
    if (!r.unit.isEmpty()) return r.unit;
    if (OptimizeTab::inBytes(r.key)) return QStringLiteral("B");
    const QByteArray key = r.key.toUtf8();
    if (const auto unit = integerunits::unitName(integerunits::timeUnitForKey({key.constData(), std::size_t(key.size())})); !unit.empty())
        return unit == "us" ? QStringLiteral("µs") : QString::fromLatin1(unit.data(), qsizetype(unit.size()));
    static const QStringList UNITS{QStringLiteral("µs"), QStringLiteral("ns"), QStringLiteral("ms"), QStringLiteral("s"), QStringLiteral("kHz"), QStringLiteral("KiB"), QStringLiteral("KiB/s"),
                                   QStringLiteral("bytes"), QStringLiteral("%"), QStringLiteral("°C"), QStringLiteral("W")};
    const QString last = r.label.section(QLatin1Char('('), -1).section(QLatin1Char(')'), 0, 0);
    return UNITS.contains(last) ? last : QString();
}
static QString groupName(const QString &group) { return QCoreApplication::translate("OptimizationGroups", group.toUtf8().constData()); }
static QString picture(const QString &group) {
    static const QHash<QString, const char *> PICTURES{{QStringLiteral("CPU"), "cores"}, {QStringLiteral("Memory"), "memory"},
        {QStringLiteral("Scheduler"), "clock"}, {QStringLiteral("Storage"), "disk"}, {QStringLiteral("Network"), "wifi"},
        {QStringLiteral("Devices"), "usb"}, {QStringLiteral("Power"), "power"}, {QStringLiteral("Stability"), "shield"}};
    return QString::fromLatin1(PICTURES.value(group, "sliders"));
}
static QString introduction(const QString &group) {
    static const QHash<QString, const char *> TEXTS{
        {QStringLiteral("CPU"), QT_TRANSLATE_NOOP("optimizestudio::Page", "How fast the cores run and how deeply they sleep. More speed costs heat, noise and battery life.")},
        {QStringLiteral("Memory"), QT_TRANSLATE_NOOP("optimizestudio::Page", "When memory is given up, compressed or written to disk. Most short freezes under load start here.")},
        {QStringLiteral("Scheduler"), QT_TRANSLATE_NOOP("optimizestudio::Page", "Which program runs next, on which core and for how long. This decides how quickly the computer answers while it is busy.")},
        {QStringLiteral("Storage"), QT_TRANSLATE_NOOP("optimizestudio::Page", "How requests to the drives are ordered and bundled. NVMe drives need little help, slow drives need more.")},
        {QStringLiteral("Network"), QT_TRANSLATE_NOOP("optimizestudio::Page", "How packets are queued and sent. Matters for ping and Wi-Fi, hardly for download speed.")},
        {QStringLiteral("Devices"), QT_TRANSLATE_NOOP("optimizestudio::Page", "How PCIe, USB, sound and graphics devices save power. Too much saving causes crackling and slow wake-ups.")},
        {QStringLiteral("Power"), QT_TRANSLATE_NOOP("optimizestudio::Page", "Which devices may sleep while they are idle.")},
        {QStringLiteral("Stability"), QT_TRANSLATE_NOOP("optimizestudio::Page", "How often the kernel looks for hardware errors. Useful while an undervolt is being tested.")}};
    const char *text = TEXTS.value(group);
    return text ? Page::tr(text) : QString();
}

// ── Settings ────────────────────────────────────────────────────────────────

QWidget *Page::buildSettings() {
    groups_ = new tunerail::Side;
    left_->addWidget(groups_);
    right_->addWidget(sidePanel(about_));
    heads_ = new knobs::Heads(knobs::Heads::Settings);
    list_ = new knobs::List;
    wireless_ = new QWidget(this);
    auto *row = new QHBoxLayout(wireless_);
    row->setContentsMargins(knobs::PAD, 10, knobs::PAD, 10);
    tab_->wirelessLock_->setText(tr("Keep Wi-Fi and Bluetooth power management off"));
    row->addWidget(tab_->wirelessLock_);
    row->addStretch(1);
    auto *note = new QLabel(tr("applied at once, before every preset and scene"));
    note->setProperty("role", "muted");
    row->addWidget(note);
    wireless_->hide();
    return listPage(heads_, list_);
}

int Page::pageCount() const { return pages_->count(); }

void Page::fillGroups() {
    QHash<QString, int> changed, waiting;
    QStringList names;
    for (const auto &s : std::as_const(tab_->sections_)) if (s.home.isEmpty()) names << s.group;
    QSet<QString> filled;
    for (const Row &r : std::as_const(tab_->rows_)) {
        if (!r.home.isEmpty() || !r.available) continue;
        filled.insert(r.group);
        changed[r.group] += away(r);
        waiting[r.group] += pending(r);
    }
    if (groups_->isEmpty() && !filled.isEmpty()) groups_->caption(tr("What do you want to set?"));
    for (const QString &name : std::as_const(names)) {
        if (!filled.contains(name)) continue;
        tunerail::Key *k = groups_->find(name);
        const int n = changed.value(name), w = waiting.value(name);
        const tunerail::Entry entry{groupName(name), {}, n ? QString::number(n) : QString(), w ? QStringLiteral("+%1").arg(w) : QString(), {}};
        if (k) { k->setEntry(entry); continue; }
        k = groups_->key(name, picture(name), entry);
        connect(k, &QPushButton::clicked, this, [this, name] {
            group_ = name;
            page_ = -1;
            chosen_.clear();
            const QSignalBlocker b(search_);
            search_->clear();
            if (level_ == Level::Changed) { levels_->choose(int(plainLevel_)); level_ = plainLevel_; }
            setView(View::Settings);
            listRows(false);
        });
    }
    if (!groups_->find(QStringLiteral("#0")) && pages_->count() >= 2 && !filled.isEmpty()) {
        groups_->caption(tr("When a game or the system starts"));
        for (const auto &[i, glyph, name] : {std::tuple(0, "play", tr("Game Launch")), std::tuple(1, "terminal", tr("Boot Options"))}) {
            const QString id = QStringLiteral("#%1").arg(i);
            connect(groups_->key(id, QString::fromLatin1(glyph), {name, {}, {}, {}, {}}), &QPushButton::clicked, this, [this, i = i] { openPage(i); });
        }
    }
    const bool searching = !search_->text().trimmed().isEmpty();
    groups_->mark(page_ >= 0 ? QStringLiteral("#%1").arg(page_) : searching || level_ == Level::Changed ? QString() : group_);
}

void Page::openPage(int index) {
    page_ = index;
    setView(View::Settings);
}

void Page::openSettings(int index) {
    const QStringList names = [this] { QStringList out; for (const auto &s : std::as_const(tab_->sections_)) if (s.home.isEmpty()) out << s.group; return out; }();
    if (index >= 0 && index < names.size()) { group_ = names.at(index); page_ = -1; setView(View::Settings); listRows(false); }
    else if (index - int(names.size()) < 2) openPage(index - int(names.size()));
}

void Page::setLevel(Level level) {
    if (level != Level::Changed) plainLevel_ = level;
    level_ = level;
    if (page_ >= 0) { page_ = -1; setView(View::Settings); }
    if (level == Level::Changed && !search_->text().isEmpty()) { const QSignalBlocker b(search_); search_->clear(); }
    listRows(false);
    updateSoon();
    Q_EMIT tab_->moved();
}

/// The settings that answer the search, by group.
Page::Listing Page::searched(const QString &query) const {
    Listing out;
    QList<std::pair<int, int>> found;  // rank, index of the row
    for (int i = 0; i < tab_->rows_.size(); ++i) {
        const Row &r = tab_->rows_.at(i);
        if (!r.home.isEmpty() && !r.available) continue;
        QStringList paths;
        for (const auto &p : r.last.value("paths").toArray()) paths << p.toString();
        if (const int rank = knobcatalog::rank(knobcatalog::Searchable::of(r.key, title(r), r.label, brief(r), paths.join(QLatin1Char(' '))), query)) { if (r.home.isEmpty()) found << std::pair(rank, i); else ++out.elsewhere; }
    }
    std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    // The best match names the first group; inside a group the better match stands first.
    for (const auto &[rank, i] : found.mid(0, FOUND)) {
        const Row &r = tab_->rows_.at(i);
        const QString name = groupName(r.group);
        auto it = std::find_if(out.parts.begin(), out.parts.end(), [&](const auto &p) { return p.first == name; });
        if (it == out.parts.end()) { out.parts << std::pair(name, QStringList{r.key}); } else it->second << r.key;
    }
    return out;
}

QString Page::driftedCaption() { return tr("Changed by another program afterwards"); }

/// What waits for Apply and what differs from stock, from every group.
Page::Listing Page::changedSettings() const {
    Listing out;
    QStringList waiting, changed, others;
    for (const Row &r : std::as_const(tab_->rows_)) {
        if (!r.available) continue;
        if (!r.home.isEmpty()) { out.elsewhere += away(r); continue; }
        if (pending(r)) waiting << r.key;
        else if (drift_.contains(r.key)) others << r.key;
        else if (away(r) || refused_.contains(r.key)) changed << r.key;
    }
    if (!waiting.isEmpty()) out.parts << std::pair(tr("Waiting for Apply"), waiting);
    if (!others.isEmpty()) out.parts << std::pair(driftedCaption(), others);
    if (!changed.isEmpty()) out.parts << std::pair(tr("Away from stock"), changed);
    return out;
}

/// The open group at the chosen level, by section.
Page::Listing Page::groupSettings() const {
    Listing out;
    QMap<int, QStringList> bySection;
    QSet<QString> parted;  // decided one by one: the parts are what matters then
    for (const Row &r : std::as_const(tab_->rows_)) if (r.group == group_ && (r.open || (r.current == OptimizeTab::MIXED && tab_->held(r.key)))) for (const QString &k : tab_->narrower(r.key)) parted.insert(k);
    QStringList missing;
    for (const Row &r : std::as_const(tab_->rows_)) {
        if (!r.home.isEmpty() || r.group != group_) continue;
        if (!r.available) { ++out.absent; if (level_ == Level::All && absentShown_) missing << r.key; continue; }
        const auto *entry = knobcatalog::find(r.key);
        if (level_ == Level::Essential && !parted.contains(r.key) && !(entry && entry->level == 1) && !pending(r) && !away(r) && !strong(r.key)) { ++out.left; continue; }
        bySection[knobcatalog::section(r.key)] << r.key;
    }
    for (auto it = bySection.cbegin(); it != bySection.cend(); ++it)
        out.parts << std::pair(bySection.size() > 1 ? knobcatalog::tr(knobcatalog::SECTIONS[it.key()].title) : QString(), it.value());
    if (!missing.isEmpty()) out.parts << std::pair(tr("Not on this kernel or hardware"), missing);
    return out;
}

/// `keep`: a refresh. What stands in the list stays where it is, so nothing moves under the pointer; only a setting
/// that newly belongs there makes the list new.
void Page::listRows(bool keep) {
    if (tab_->rows_.isEmpty() || page_ >= 0) return;
    const QString query = search_->text().trimmed();
    const Listing listing = !query.isEmpty() ? searched(query) : level_ == Level::Changed ? changedSettings() : groupSettings();
    QSet<QString> keys;
    for (const auto &[name, list] : listing.parts) keys.unite(QSet<QString>(list.cbegin(), list.cend()));
    if (keep && !listed_.isEmpty() && listed_.contains(keys)) return;
    listed_ = keys;

    QSet<int> sections;
    for (const Row &r : std::as_const(tab_->rows_)) if (keys.contains(r.key) && !r.include) sections.insert(r.section);
    for (int s : std::as_const(sections)) tab_->buildSection(s);

    QList<QWidget *> order;
    if (query.isEmpty() && level_ != Level::Changed && group_ == QLatin1String("Network")) { wireless_->setParent(list_->host()); order << wireless_; }
    for (const auto &[name, list] : listing.parts) {
        if (!name.isEmpty()) order << list_->caption(name);
        for (const QString &k : list) if (knobs::Row *w = rows_.value(k)) order << w;
        if (name == driftedCaption())
            order << list_->remark(QStringLiteral("dismiss"), tr("Is this what you want?").toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("d"), tr("Leave it and hide the notice")), [this] { setDrift({}, {}); QTimer::singleShot(0, this, [this] { listRows(false); }); });
    }
    order << remarks(query, listing);
    // More or fewer settings of the same group are no reason to go back to the top.
    list_->setSubject(query.isEmpty() && level_ != Level::Changed ? group_ : QStringLiteral("@") + query);
    list_->arrange(order);
    updateSoon();
}

/// The lines under the list: nothing found, more for experts, not on this computer.
QList<QWidget *> Page::remarks(const QString &query, const Listing &listing) {
    QList<QWidget *> order;
    const QString group = groupName(group_);
    if (!query.isEmpty()) {
        if (listing.parts.isEmpty()) order << list_->empty(QStringLiteral("lens"), tr("Nothing was found. You can also type a problem, such as “stutter”, “battery” or “sound”."));
        if (listing.elsewhere) order << list_->remark(QStringLiteral("found"), tr("%n setting(s) found on the tuning pages of System tools.", nullptr, listing.elsewhere).toHtmlEscaped());
    } else if (level_ == Level::Changed) {
        if (listing.parts.isEmpty()) order << list_->empty(QStringLiteral("check"), tr("Every setting of this page is at its stock value, and nothing is waiting."));
        if (listing.elsewhere) order << list_->remark(QStringLiteral("elsewhere"), tr("%n more changed setting(s) on the pages of System tools.", nullptr, listing.elsewhere).toHtmlEscaped());
    } else {
        const auto all = [this] { levels_->choose(int(Level::All)); setLevel(Level::All); };
        if (listing.left) order << list_->remark(QStringLiteral("more"), tr("%n more setting(s) for experts in %1.", nullptr, listing.left).arg(group).toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("all"), tr("Show all")), all);
        else if (level_ == Level::All && listing.absent) order << list_->remark(QStringLiteral("absent"), absentShown_ ? linked(QStringLiteral("absent"), tr("Hide them"))
            : tr("%n more setting(s) do not exist on this kernel or hardware.", nullptr, listing.absent).toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("absent"), tr("Show them")),
            [this] { absentShown_ = !absentShown_; QTimer::singleShot(0, this, [this] { listRows(false); }); });
        if (group_ == QLatin1String("Scheduler") && level_ == Level::All && !tab_->discovered_.isEmpty()) {
            QStringList items;
            for (const auto &v : std::as_const(tab_->discovered_)) items << QStringLiteral("%1 = %2").arg(v.toObject().value("name").toString(), v.toObject().value("value").toString());
            order << list_->remark(QStringLiteral("discovered"), tr("Also offered by this kernel, unknown to Centurion and shown only: %1").arg(items.join(QStringLiteral(", "))).toHtmlEscaped());
        }
    }
    return order;
}

void Page::choose(const QString &key, bool pressed) {
    if (pressed) setPanel(Panel::View);
    if (key != chosen_) {
        if (knobs::Row *w = rows_.value(chosen_)) w->setChosen(false);
        chosen_ = key;
        longHelp_ = false;
        if (knobs::Row *w = rows_.value(chosen_)) w->setChosen(true);
        about();
    }
    if (pressed && rightPanel_->isHidden()) showSide(rows_.value(key));
}

bool Page::reveal(const QString &key) {
    const Row *r = tab_->row(key);
    if (!r || !r->home.isEmpty()) return false;
    setPanel(Panel::View);
    page_ = -1;
    if (!listed_.contains(key) || view_ != View::Settings) {
        group_ = r->group;
        const QSignalBlocker b(search_);
        search_->clear();
        const auto *entry = knobcatalog::find(key);
        if (level_ == Level::Changed || !entry || entry->level != 1) { level_ = plainLevel_ = Level::All; levels_->choose(int(level_)); }
        setView(View::Settings);
        listRows(false);
    }
    knobs::Row *w = rows_.value(key);
    if (!w) return false;
    choose(key, false);
    // The list takes its place first.
    QTimer::singleShot(0, w, [this, w, key] {
        list_->ensureWidgetVisible(w, 0, list_->height() / 3);
        if (const Row *x = tab_->row(key)) if (QWidget *editor = x->spin ? static_cast<QWidget *>(x->spin) : x->combo) editor->setFocus();
    });
    return true;
}

weightgraph::Estimate Page::guess(const Row &r, const QString &value) const {
    const QString stock = stockOf(r);
    return weightgraph::against(r.effects, stock, value == OptimizeTab::STOCK ? stock : value, r.kind == QLatin1String("int"));
}

void Page::aboutWeights(const Row &r) {
    const QString stock = stockOf(r);
    const auto side = [&](const QString &value) {
        weightgraph::Side s;
        s.stock = value == stock || value == OptimizeTab::STOCK;
        if (const knobs::Known k = known(r.key, value, stock); k.kind == knobs::Known::Measured) s.measured = k.effects;
        s.estimate = guess(r, value);
        return s;
    };
    const bool waiting = pending(r);
    const weightgraph::Graph g = weightgraph::graph(side(r.current), waiting ? std::optional(side(tab_->editorValue(r))) : std::nullopt);
    caption(about_, tr("Effect on the weights"));
    QList<WeightBars::Line> lines;
    for (std::size_t i = 0; i < weightgraph::AXES; ++i) {
        const auto &a = g[i];
        const auto &says = waiting ? a.then : a.now;
        lines.append({weightgraph::axis(i), weightgraph::word(a, waiting), {}, weightgraph::meaning(i), a.now, std::nullopt, a.then, says && !a.unknown ? says->verdict.arrows : 0});
    }
    about_->addWidget(new WeightBars(lines));

    const QString goal = tab_->autoGoal_->currentData().toString(), name = goalName(goal);
    const QList<double> weights = tab_->goalWeights(goal);
    const QLocale locale(i18n::effective());
    const auto number = [&locale](double v) { return locale.toString(v, 'f', 2); };
    QString said = tr("Weights of “%1”: nothing is known to add up.").arg(name);
    if (const auto t = weightgraph::total(g, waiting, weights, r.effects.contains("counts") ? r.effects.value("counts").toDouble() : 1)) {
        const QString worth = (t->estimated ? QStringLiteral("≈ ") : QString()) + (t->worth > 0 ? QStringLiteral("+") : QString()) + locale.toString(t->worth, 'f', 3);
        said = (std::abs(t->worth) < 0.005 ? (waiting ? tr("Weights of “%1”: the change makes hardly a difference (%2).") : tr("Weights of “%1”: hardly a difference to stock (%2)."))
                : t->worth > 0 ? (waiting ? tr("Weights of “%1”: the change is for the better (%2).") : tr("Weights of “%1”: better than stock (%2)."))
                               : (waiting ? tr("Weights of “%1”: the change is for the worse (%2).") : tr("Weights of “%1”: worse than stock (%2)."))).arg(name, worth);
        if (t->partly) said += QLatin1Char(' ') + tr("Not every bar could be counted.");
    }
    linkWords(about_, said.toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("w"), tr("Weights and thresholds…")), this, [this] { tab_->editAutotuneWeights(); });
    if (guess(r, r.current).known && !weightgraph::estimate(r.effects, stock, stock, r.kind == QLatin1String("int")).known)
        words(about_, tr("Nobody has described the stock value of this computer: the estimates count from the kernel's default."), "muted");
    if (weights.size() == 9)
        words(about_, tr("Load share %1, heat share %2 and CPU→GPU budget %3 are no effects of a setting: they decide how measurements count.").arg(number(weights.at(6)), number(weights.at(7)), number(weights.at(8))), "muted");
}

void Page::aboutWaiting(QVBoxLayout *to, const Shown &waiting, const QString &title) {
    QList<std::pair<QString, weightgraph::Estimate>> guessed;
    QStringList unknown;
    int counted = 0;  // changes the calibration knows
    const bool answered = forecast_.state == Forecast::Ready && forecast_.key == QJsonDocument(question(waiting)).toJson(QJsonDocument::Compact);
    for (const Change &c : waiting.changes) {
        const Row *r = tab_->row(c.key);
        if (!r) continue;
        const QString stock = stockOf(*r), will = c.toStock ? stock : text(c.to);
        const auto kind = known(c.key, will, stock).kind;
        // What the calibration knows is in its own forecast, with how the settings act on each other.
        if ((kind == knobs::Known::Measured || kind == knobs::Known::Grouped) && !(answered && forecast_.unknown.contains(c.key))) { ++counted; continue; }
        const auto e = weightgraph::difference(guess(*r, r->current), guess(*r, will));
        if (e.known) guessed.append({c.key, e}); else unknown << titleOf(c.key);
    }
    const auto strongest = weightgraph::strongest(guessed);
    caption(to, title);
    QList<WeightBars::Line> lines;
    for (std::size_t i = 0; i < weightgraph::AXES; ++i) {
        WeightBars::Line l{weightgraph::axis(i), QStringLiteral("–"), {}, weightgraph::meaning(i), {}, {}, {}, 0};
        QStringList names;
        const auto &[good, bad] = strongest[i];
        if (good) names << QStringLiteral("+ ") + titleOf(good->key);
        if (bad) names << QStringLiteral("− ") + titleOf(bad->key);
        const QString said = names.join(QStringLiteral(" · "));
        if (!names.isEmpty()) l.tip += QLatin1Char(' ') + tr("Strongest estimates: %1.").arg(said);
        if (const auto e = answered ? weightgraph::forecastOf(forecast_.change, counted, i) : std::nullopt) {
            l.bar = weightgraph::measured(*e, effectwords::STATE);
            l.word = effectwords::word(l.bar->verdict);
            l.tone = l.bar->verdict.arrows;
            if (!said.isEmpty()) l.under = tr("not in the bar: %1").arg(said);
        } else if (good || bad) {
            l.under = said;
            if (good) l.bar = weightgraph::estimated(good->step);
            if (bad) l.opposite = weightgraph::estimated(bad->step);
            const auto say = [](const weightgraph::Named &n) { return QStringLiteral("≈ ") + effectwords::word(weightgraph::estimated(n.step).verdict); };
            l.word = good && bad ? tr("≈ both ways") : say(good ? *good : *bad);
            l.tone = good && bad ? 0 : good ? 1 : -1;
        }
        lines.append(l);
    }
    to->addWidget(new WeightBars(lines));
    if (!guessed.isEmpty()) words(to, tr("Estimates are not added up. Each hatched bar is the strongest single effect, with the name of its setting."), "muted");
    if (counted && !answered) words(to, tr("Measured settings: %1").arg(forecast_.state == Forecast::Failed ? tr("not worked out") : tr("working out…")), "muted");
    if (!unknown.isEmpty()) {
        constexpr int NAMED = 3;  // a whole proposal can hold dozens; the tooltip has them all
        const int more = int(unknown.size()) > NAMED + 1 ? int(unknown.size()) - NAMED : 0;
        QLabel *l = words(to, tr("Effect unknown: %1").arg((more ? unknown.mid(0, NAMED) : unknown).join(QStringLiteral(", ")) + (more ? QLatin1Char(' ') + tr("and %n more", nullptr, more) : QString())), "muted");
        l->setTextFormat(Qt::PlainText);
        if (more) l->setToolTip(QStringLiteral("<div style='max-width:420px;'>%1</div>").arg(unknown.join(QStringLiteral(", ")).toHtmlEscaped()));
    }
}

/// How many settings of what is open are there, away from stock and waiting.
Page::Tally Page::tally() const {
    Tally t;
    t.searching = !search_->text().trimmed().isEmpty();
    t.all = t.searching || level_ == Level::Changed;
    for (const Row &x : std::as_const(tab_->rows_)) if (x.available && x.home.isEmpty() && (t.all || x.group == group_)) { ++t.there; t.changed += away(x); t.waiting += pending(x); }
    return t;
}

/// Everything the panel shows, so that it is built again only when some of it changed.
QString Page::aboutPrint(const Row *r, const Tally &t, const Shown &shownPlan, const QStringList &proposal) const {
    QStringList signature{chosen_, group_, QString::number(int(t.all) + int(t.searching)), QString::number(listed_.size()), QString::number(t.there), QString::number(t.changed), QString::number(t.waiting), QString::number(longHelp_), QString::number(table_.size()), QString::number(tab_->reportedConflicts_.size()), QString::number(tab_->busy_)};
    signature << QString::fromUtf8(QJsonDocument(tab_->reportedConflicts_).toJson(QJsonDocument::Compact)) << tab_->firmware_ << tab_->swapTiers_;
    if (r) for (const QString &part : tab_->narrower(r->key)) if (const Row *x = tab_->row(part)) signature << x->current;
    if (r) signature << r->conflict << r->current << stockOf(*r) << (pending(*r) ? tab_->editorValue(*r) : QString()) << r->shadowedBy << r->liveTip << refused_.value(r->key)
                     << text(tab_->boot_.value("values").toObject().value(r->key)) << tab_->state_.value("preset").toString() << r->storageInstance;
    if (r) signature << QString::number(r->available) << QString::number(r->min) << QString::number(r->max) << QString::number(r->cached) << r->storageTarget
                     << tunerefusal::sentence(checked_.value(r->key)) << QString::number(r->risk) << QString::fromUtf8(QJsonDocument(QJsonArray{r->blocked, r->limits, r->confirmed, r->suspects}).toJson(QJsonDocument::Compact))
                     << QString::number(QFileInfo(OptimizeTab::presetsDir()).lastModified().toMSecsSinceEpoch());  // a preset was saved or deleted
    const QJsonObject asked = question(shownPlan);
    const QString goal = tab_->autoGoal_->currentData().toString();
    signature << goal << QString::fromUtf8(QJsonDocument(asked.value("values").toObject()).toJson(QJsonDocument::Compact)) << QString::number(int(forecast_.state))
              << QString::number(!shownPlan.changes.isEmpty() && forecast_.key == QJsonDocument(asked).toJson(QJsonDocument::Compact)) << forecast_.unknown;
    for (const double w : tab_->goalWeights(goal)) signature << QString::number(w);
    signature << goal_ << proposal;
    return signature.join(QLatin1Char('\n'));
}

void Page::about() {
    const Row *r = tab_->row(chosen_);
    const Tally t = tally();
    const Shown shownPlan = resolve(rowsPlan({}));
    const QStringList proposal = r ? proposalWords(r->key) : QStringList();
    const QString print = aboutPrint(r, t, shownPlan, proposal);
    if (print == aboutSignature_) return;
    aboutSignature_ = print;
    const Refill refill(about_, r ? chosen_ : QStringLiteral("@") + group_);
    if (!r) {
        aboutGroup(t, shownPlan);
        return;
    }
    const QString stock = stockOf(*r), wanted = pending(*r) ? tab_->editorValue(*r) : r->current;
    head(about_, picture(r->group), title(*r), r->key);
    aboutWeights(*r);
    about_->addSpacing(theme::GAP_S);
    aboutHelp(*r, wanted);
    if (!proposal.isEmpty()) {
        caption(about_, tr("Autotune for “%1”").arg(goalName(goal_)));
        for (const QString &line : proposal) words(about_, line)->setTextFormat(Qt::PlainText);
    }

    aboutMeasured(*r, wanted, stock);
    if (!r->effects.isEmpty()) aboutAdvice(*r, wanted);
    aboutOrigin(*r, wanted, stock);
    aboutParts(tab_->narrower(r->key));
    if (shownPlan.changes.size() > 1) aboutWaiting(about_, shownPlan, tr("%n waiting change(s) together", nullptr, int(shownPlan.changes.size())));

    aboutPresets(*r);
    aboutFiles(*r);
    about_->addStretch(1);
    aboutBack(*r, wanted, stock);
}

/// Nothing is chosen: the open group, the search or the changed settings.
void Page::aboutGroup(const Tally &t, const Shown &shownPlan) {
if (t.searching) {
    head(about_, QStringLiteral("lens"), tr("Search"), tr("%n setting(s) found", nullptr, int(listed_.size())));
    words(about_, tr("Every group is searched, by name and by problem: try “stutter”, “battery” or “sound”."));
} else {
    const QString off = t.changed ? tr("%n away from stock", nullptr, t.changed) : tr("all at stock");
    const QString under = t.all ? (t.waiting ? tr("%n waiting", nullptr, t.waiting) + QStringLiteral(" · ") + off : off) : tr("%n setting(s)", nullptr, t.there) + QStringLiteral(" · ") + off;
    head(about_, t.all ? QStringLiteral("sliders") : picture(group_), t.all ? tr("Changed settings") : groupName(group_), under);
    words(about_, t.all ? tr("What waits for Apply and what differs from stock, from every group.") : introduction(group_));
}
if (!shownPlan.changes.isEmpty()) aboutWaiting(about_, shownPlan, tr("%n waiting change(s) together", nullptr, int(shownPlan.changes.size())));
if (!tab_->reportedConflicts_.isEmpty()) {
    caption(about_, tr("Conflicts"));
    for (const auto &c : std::as_const(tab_->reportedConflicts_)) words(about_, QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), QCoreApplication::translate("OptimizationBackend", c.toObject().value("message").toString().toUtf8().constData()).toHtmlEscaped()));
}
if (!t.all && group_ == QLatin1String("CPU") && !tab_->firmware_.isEmpty()) { caption(about_, tr("Limits set by the firmware")); words(about_, tab_->firmware_)->setTextFormat(Qt::PlainText); }
if (!t.all && group_ == QLatin1String("Memory") && !tab_->swapTiers_.isEmpty()) { caption(about_, tr("Swap, in the order of use")); words(about_, tab_->swapTiers_)->setTextFormat(Qt::PlainText); }
about_->addSpacing(theme::GAP_S);
words(about_, tr("Press a setting to see what it does, what was measured here and where its value comes from."), "muted");
readAgain();
about_->addStretch(1);
}

/// What it does, and what stands against writing it.
void Page::aboutHelp(const Row &r, const QString &wanted) {
    const QString id = r.key;
    QString help = r.help.isEmpty() ? brief(r) : r.help;
    const bool cut = !longHelp_ && help.size() > HELP + 60;
    if (cut) {
        help = help.left(help.lastIndexOf(QLatin1Char(' '), HELP));
        while (help.endsWith(QLatin1Char('.')) || help.endsWith(QLatin1Char(','))) help.chop(1);
        help += QStringLiteral("… ");
    }
    linkWords(about_, help.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")) + (cut ? linked(QStringLiteral("more"), tr("More")) : QString()), this, [this] { longHelp_ = true; about(); });
    const auto warn = [this](const QString &t) { words(about_, QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), t.toHtmlEscaped()))->setTextFormat(Qt::RichText); };
    if (refused_.contains(id)) warn(tr("The last write failed: %1").arg(refused_.value(id)));
    if (pending(r) && checked_.contains(id)) {
        const QJsonObject row = checked_.value(id);
        if (tunerefusal::stands(tunerefusal::code(row))) words(about_, tunerefusal::sentence(row, wording(), true))->setTextFormat(Qt::PlainText);
        else warn(tunerefusal::sentence(row, wording(), true));
    }
    if (!r.blocked.isEmpty() && r.available) {
        QJsonObject row = r.blocked;
        row["key"] = id;
        warn(tunerefusal::sentence(row, wording()));
        if (const auto way = tunerefusal::way(row, r.risk, wording()); way.kind != tunerefusal::Way::None && way.key != id) {
            linkWords(about_, linked(QStringLiteral("way"), way.label), this, [this, way] { take(way); });
        }
    }
    for (const auto &v : r.suspects) warn(tr("%1: the computer did not shut down properly the last time this value was tried. It may have been the reason, so it is not written by itself any more.").arg(shownOf(id, v)));
    if (!r.shadowedBy.isEmpty()) warn(tr("“%1” decides over this setting while it waits.").arg(r.shadowedBy));
    if (!r.conflict.isEmpty()) warn(QCoreApplication::translate("OptimizationBackend", r.conflict.toUtf8().constData()));
    if (r.riskOf(pending(r) ? typed(r, wanted) : QJsonValue()) >= tuneplan::High) warn(riskText(r) + QLatin1Char(' ') + tr("It is tried for 20 seconds first."));
    if (!r.confirmed.isEmpty()) {
        QStringList kept;
        for (const auto &v : r.confirmed) kept << shownOf(id, v);
        words(about_, tr("Tried and kept on this computer: %1").arg(kept.join(QStringLiteral(", "))), "muted")->setTextFormat(Qt::PlainText);
    }
}

void Page::aboutMeasured(const Row &r, const QString &wanted, const QString &stock) {
    const QString id = r.key;
    caption(about_, tr("On this computer"));
    const knobs::Known measured = known(id, wanted, stock);
    switch (measured.kind) {
    case knobs::Known::Measured:
        words(about_, tr("Measured against stock · %n run(s) · Linux %1", nullptr, measuredRows_).arg(measuredKernel_), "muted");
        break;
    case knobs::Known::Grouped: {
        QStringList together;
        for (auto it = owner_.cbegin(); it != owner_.cend(); ++it) if (it.value() == owner_.value(id) && it.key() != id) together << titleOf(it.key());
        together.sort();
        words(about_, tr("Measured only together with: %1").arg(together.join(QStringLiteral(", "))));
        break;
    }
    case knobs::Known::Estimated:
    case knobs::Known::NotMeasured: words(about_, table_.contains(id) ? tr("This value was not measured.") : tr("Not measured.")); break;
    case knobs::Known::NoCalibration: {
        linkWords(about_, tr("Nothing was measured on this computer yet.").toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("c"), tr("Calibrate…")), this, [this] { tab_->openCalibration(false); });
        break;
    }
    }
    if (const auto values = table_.value(id); values.size() > 1) {
        caption(about_, tr("Measured values · press to use one"));
        about_->addWidget(new ValueHeads);
        QStringList names = values.keys();
        const auto size = [&values](const QString &v) { double s = 0; for (const auto &e : values.value(v)) if (e) s = std::max(s, std::abs(e->mean)); return s; };
        std::stable_sort(names.begin(), names.end(), [&](const QString &a, const QString &b) {
            const auto first = [&](const QString &v) { return v == stock || v == wanted; };
            return first(a) != first(b) ? first(a) : size(a) > size(b);
        });
        names = names.mid(0, VALUES);
        std::stable_sort(names.begin(), names.end(), [&r](const QString &a, const QString &b) {
            if (r.kind == QLatin1String("int")) return a.toLongLong() < b.toLongLong();
            const auto at = [&r](const QString &v) { for (int i = 0; i < r.options.size(); ++i) if (r.options.at(i).value == v) return i; return 999; };
            return at(a) < at(b);
        });
        for (const QString &v : std::as_const(names)) {
            auto *k = new ValueKey(shown(r, v), v == stock ? tr("(stock)") : QString(), v == stock ? effectwords::Effects{} : values.value(v), v == wanted);
            k->setEnabled(tab_->validFor(r, v));
            connect(k, &QAbstractButton::clicked, this, [this, id, v] { stage(id, v); });
            about_->addWidget(k);
        }
    }
}

/// The researched estimates of the catalog.
void Page::aboutAdvice(const Row &r, const QString &wanted) {
    const QString id = r.key;
    const auto say = [this, &r](const QString &v) { return shown(r, v); };
    caption(about_, effectadvice::heading());
    const QString origin = effectadvice::origin(r.effects), source = effectadvice::source(r.effects);
    QLabel *basisLine = words(about_, (effectadvice::estimate() + (origin.isEmpty() ? QString() : QStringLiteral(" · ") + origin)).toHtmlEscaped()
                                          + (source.isEmpty() ? QString() : QStringLiteral(" · ") + linked(source.toHtmlEscaped(), tr("Source"))), "muted");
    basisLine->setTextFormat(Qt::RichText);
    basisLine->setOpenExternalLinks(true);
    if (!source.isEmpty()) basisLine->setToolTip(source.toHtmlEscaped());
    if (const QString reach = effectadvice::reach(r.effects, QLocale(i18n::effective())); !reach.isEmpty()) words(about_, reach, "muted")->setTextFormat(Qt::PlainText);
    for (const auto &m : r.effects.value("moves").toArray()) {
        const QString to = m.toObject().value("to").toString(), what = effectadvice::action(m.toObject(), say), does = effectadvice::effects(m.toObject().value("effects").toObject());
        const bool can = r.available && to != wanted && r.shadowedBy.isEmpty() && tab_->validFor(r, to);
        linkWords(about_, (can ? linked(QStringLiteral("to"), what) : what.toHtmlEscaped()) + QStringLiteral(" · ") + does.toHtmlEscaped(), this, [this, id, to] { stage(id, to); });
    }
    if (const QString hand = effectadvice::byHand(r.effects); !hand.isEmpty()) words(about_, hand, "muted")->setTextFormat(Qt::PlainText);
    if (const QString off = effectadvice::whenOff(r.effects); !off.isEmpty()) words(about_, off, "muted")->setTextFormat(Qt::PlainText);
    if (const QString basis = effectadvice::basis(r.effects, r.current, say); !basis.isEmpty()) words(about_, basis, "muted")->setTextFormat(Qt::PlainText);
}

void Page::aboutOrigin(const Row &r, const QString &wanted, const QString &stock) {
    const QString id = r.key;
    caption(about_, tr("Where the value comes from"));
    if (!r.available && !r.last.value("irqs").toObject().value("kept").toInt()) words(about_, tr("Not present on this kernel or hardware."));
    // A numbered drive: which one that is. The label ends with its model and its name.
    if (const QString base = r.last.value("base_label").toString(), name = r.last.value("label").toString(); !base.isEmpty() && name.startsWith(base + QStringLiteral(" · ")))
        fact(about_, r.key.contains(QLatin1String("nvme")) ? tr("Drive") : tr("Device"), name.mid(base.size() + 3));
    if (!stock.isEmpty()) fact(about_, tr("Stock"), shown(r, stock));
    if (!r.current.isEmpty()) fact(about_, tr("Now"), shown(r, r.current));
    else if (r.debugfs && r.available) { fact(about_, tr("Now"), tr("readable by root only")); readAgain(); }
    // A power limit stands in two places, and the CPU follows the lower one; its rated power is no limit.
    const QJsonObject rapl = r.last.value("rapl").toObject();
    for (const auto &s : rapl.value("sources").toArray()) {
        const QJsonObject source = s.toObject();
        const QString watts = tr("%1 W").arg(source.value("watts").toInteger());
        fact(about_, source.value("name").toString(), source.value("enabled").toBool(true) ? watts : tr("%1, switched off").arg(watts));
    }
    if (const qint64 tdp = rapl.value("tdp").toInteger(); tdp > 0) fact(about_, tr("Rated power (TDP)"), tr("%1 W").arg(tdp));
    if (const QString boot = text(tab_->boot_.value("values").toObject().value(id)); !boot.isEmpty()) fact(about_, tr("Written at boot"), shown(r, boot));
    if (pending(r)) fact(about_, tr("Waiting"), shown(r, wanted));
    if (tab_->ownStock(r)) fact(about_, tr("Stock"), tr("each device its own"));
    if (r.kind == QLatin1String("int") && r.available) {
        const auto limit = [&](qint64 n) { return shown(r, QString::number(n)); };
        const QString unit = unitOf(r);
        fact(about_, tr("Allowed"), QStringLiteral("%1 – %2").arg(limit(r.min), limit(r.max)) + (unit.isEmpty() || r.spin->hasExplicitUnits() ? QString() : QStringLiteral(" ") + unit));
        const QString by = r.limits.value("by").toString();
        QStringList more;
        if (!by.isEmpty()) more << (by == QLatin1String("kernel") ? tunerefusal::tr("The limit comes from the kernel.") : by == QLatin1String("driver") ? tunerefusal::tr("The limit comes from the driver.")
                                    : by == QLatin1String("firmware") ? tunerefusal::tr("The limit comes from the firmware.")
                                    : by == QLatin1String("centurion") ? tr("The limit is the safety check of Centurion.") : tunerefusal::tr("The limit comes from “%1”.").arg(titleOf(by)));
        if (r.step.isString()) more << tr("The kernel takes powers of two.");
        else if (r.step.toInteger() > 1) more << tr("In steps of %1.").arg(r.step.toInteger());
        if (!more.isEmpty()) words(about_, more.join(QLatin1Char(' ')), "muted")->setTextFormat(Qt::PlainText);
        if (r.spin->hasExplicitUnits() && !unit.isEmpty())
            words(about_, (OptimizeTab::inBytes(r.key) ? tr("A number without a unit counts as bytes. You can also type “512 MiB” or “4 GiB”.")
                                                       : tr("A number without a unit counts as %1. You can also type “500 us”, “20 ms” or “2 s”.").arg(unit)), "muted")->setTextFormat(Qt::PlainText);
    }
    if (r.liveTip.contains(QLatin1Char('\n'))) words(about_, r.liveTip.section(QLatin1Char('\n'), 1), "muted")->setTextFormat(Qt::PlainText);
}

/// The settings that each set a part of this one.
void Page::aboutParts(const QStringList &parts) {
    if (parts.isEmpty()) return;
    caption(about_, tr("One by one"));
    words(about_, tr("These set a part of it each. A value here is for all of them; “Mixed” leaves it to them."), "muted");
    for (const QString &part : parts) {
        const Row *x = tab_->row(part);
        linkWords(about_, linked(QStringLiteral("p"), titleOf(part)) + (x && !x->current.isEmpty() ? QStringLiteral(" · ") + shown(*x, x->current).toHtmlEscaped() : QString()), this, [this, part] { reveal(part); });
    }
}

/// Which presets set it, and to what: one line per value, in the order of the presets.
void Page::aboutPresets(const Row &r) {
    const QString id = r.key;
    QStringList given;
    QHash<QString, QStringList> givers;
    for (const QString &name : tab_->presetNames()) {
        const QJsonObject preset = tab_->presetObject(name);
        QString v = text(preset.value("values").toObject().value(id));
        // A stored value of a drive belongs to the drive it was saved for, not to whatever has its name now.
        if (v.isEmpty() || (r.storageBound && (r.storageTarget.isEmpty() || preset.value("storage_targets").toObject().value(id).toString() != r.storageTarget))) continue;
        v = tab_->canonicalCcd(v);
        if (!givers.contains(v)) given << v;
        givers[v] << name;
    }
    caption(about_, tr("Value in the presets"));
    if (given.isEmpty()) words(about_, tr("No preset sets this."), "muted");
    for (const QString &v : std::as_const(given)) fact(about_, givers.value(v).join(QStringLiteral(", ")), shown(r, v), true);
}

void Page::aboutFiles(const Row &r) {
    QStringList paths;
    for (const auto &p : r.last.value("paths").toArray()) paths << p.toString();
    if (!paths.isEmpty()) {
        caption(about_, tr("Written to"));
        QLabel *path = words(about_, breakable(paths.first()), "muted");
        path->setTextFormat(Qt::PlainText);
        const int files = r.last.value("files").toInt();
        linkWords(about_, linked(QStringLiteral("copy"), tr("Copy the path")) + (files > 1 ? QStringLiteral(" · ") + tr("%n file(s)", nullptr, files).toHtmlEscaped() : QString()), this, [path = paths.first()] { QGuiApplication::clipboard()->setText(path); });
    }
    if (r.storageBound)
        words(about_, r.storageInstance.isEmpty() || r.cached ? tr("The drive behind this setting could not be identified, so it is not written.")
              : r.storageTarget.startsWith(QLatin1String("session-")) ? tr("The drive is known for this boot only. A preset asks again after a restart.") : tr("Bound to this very drive, also after a restart."), "muted");
}

void Page::aboutBack(const Row &r, const QString &wanted, const QString &stock) {
    auto *back = key(away(r) || pending(r) ? tr("Back to stock") : tr("At its stock value"), "undo");
    // Devices that each had a value of their own go back to it.
    const QString home = tab_->ownStock(r) ? OptimizeTab::STOCK : stock;
    back->setEnabled(r.available && !home.isEmpty() && (wanted != home || away(r)) && r.shadowedBy.isEmpty());
    connect(back, &QPushButton::clicked, this, [this, id = r.key, home] { stage(id, home); });
    about_->addSpacing(theme::GAP_S);
    about_->addWidget(back);
}

// ── the panel after an operation, and before a risky one ────────────────────

QString Page::riskText(const Row &r) const {
    static const QHash<QString, const char *> WHY{
        {QStringLiteral("freeze"), QT_TRANSLATE_NOOP("optimizestudio::Page", "A bad value can freeze the computer or make it stutter badly.")},
        {QStringLiteral("heat"), QT_TRANSLATE_NOOP("optimizestudio::Page", "Can bring heat and power draw to the limit.")},
        {QStringLiteral("memory"), QT_TRANSLATE_NOOP("optimizestudio::Page", "Can use up the memory, so that the system closes programs.")},
        {QStringLiteral("data"), QT_TRANSLATE_NOOP("optimizestudio::Page", "Can cost data. The 20 seconds of a trial do not show this: it happens when the power fails or the drive is busy for long.")},
        {QStringLiteral("device"), QT_TRANSLATE_NOOP("optimizestudio::Page", "A drive or the graphics card can disappear until the next restart.")},
        {QStringLiteral("link"), QT_TRANSLATE_NOOP("optimizestudio::Page", "The picture, the input or a connection can break off.")},
        {QStringLiteral("sleep"), QT_TRANSLATE_NOOP("optimizestudio::Page", "The computer may not wake up from sleep. The 20 seconds of a trial do not show this: it only shows when it wakes up.")}};
    const char *why = WHY.value(r.riskWhy);
    return why ? tr(why) : tr("Can cost stability, heat or idle power.");
}

/// One paragraph for each setting: its name, which opens it, what was asked for and what stands, why, and what helps.
void Page::failures(QVBoxLayout *to, const QList<QJsonObject> &rows) {
    constexpr int SHOWN = 40;
    const tunerefusal::Words say = wording();
    const auto link = [this, to](const QString &html, const std::function<void()> &go) { return linkWords(to, html, this, go); };
    for (const QJsonObject &row : rows.mid(0, SHOWN)) {
        const QString key = row.value("key").toString();
        const Row *r = tab_->row(key);
        to->addSpacing(theme::GAP_S);
        if (r) link(linked(QStringLiteral("open"), titleOf(key)), [this, key] { openSetting(key); })->setToolTip(key);
        else if (!key.isEmpty()) words(to, titleOf(key))->setTextFormat(Qt::PlainText);
        const QJsonValue tried = row.value("tried"), now = tunerefusal::blank(row.value("now")) && r && !r->current.isEmpty() ? QJsonValue(r->current) : row.value("now");
        QStringList values;
        if (!tunerefusal::blank(tried)) values << tr("Asked for: %1").arg(say.value(key, tried));
        if (!tunerefusal::blank(now)) values << tr("now: %1").arg(say.value(key, now));
        if (!values.isEmpty()) words(to, values.join(QStringLiteral(" · ")), "muted")->setTextFormat(Qt::PlainText);
        words(to, tunerefusal::sentence(row, say))->setTextFormat(Qt::PlainText);
        // The name opens the setting already.
        if (const auto way = tunerefusal::way(row, level(key), say); r && way.kind != tunerefusal::Way::None && !(way.kind == tunerefusal::Way::Open && way.key == key))
            link(linked(QStringLiteral("way"), way.label), [this, way] { take(way); });
    }
    if (rows.size() > SHOWN) words(to, tr("and %n more", nullptr, int(rows.size()) - SHOWN), "muted");
}

void Page::fillResults() {
    const Refill refill(resultAbout_, QStringLiteral("results"));
    QList<QJsonObject> wrong, notes;
    QList<tuneplan::Target> tries;
    for (const QJsonObject &row : std::as_const(results_)) {
        (tunerefusal::harmless(tunerefusal::code(row)) ? notes : wrong) << row;
        if (const auto way = tunerefusal::way(row, level(row.value("key").toString())); way.kind == tunerefusal::Way::Try) tries.append({way.key, way.value});
    }
    head(resultAbout_, wrong.isEmpty() ? QStringLiteral("check") : QStringLiteral("notice"), resultTitle_.isEmpty() ? tr("Last change") : resultTitle_,
         wrong.isEmpty() ? tr("%n note(s)", nullptr, int(notes.size())) : tr("%n not applied", nullptr, int(wrong.size())));
    if (!resultNote_.isEmpty()) words(resultAbout_, resultNote_)->setTextFormat(Qt::PlainText);
    if (results_.isEmpty() && resultNote_.isEmpty()) words(resultAbout_, tr("Everything was applied as asked."));
    failures(resultAbout_, wrong);
    if (!notes.isEmpty() && !wrong.isEmpty()) caption(resultAbout_, tr("Notes"));
    failures(resultAbout_, notes);
    resultAbout_->addStretch(1);
    resultAbout_->addSpacing(theme::GAP_S);
    if (tries.size() > 1) {
        auto *all = key(tr("Try all of them…"), "shield");
        connect(all, &QPushButton::clicked, this, [this, tries, preset = resultPreset_] { askToTry(tries, preset); });
        resultAbout_->addWidget(all);
    }
    if (resultGo_.second) {
        auto *go = key(resultGo_.first, "check");
        go->setObjectName(QStringLiteral("wayOn"));
        connect(go, &QPushButton::clicked, this, [this, then = resultGo_.second] { setPanel(Panel::View); then(); });
        resultAbout_->addWidget(go);
    }
    auto *close = key(tr("Close"), "check");
    connect(close, &QPushButton::clicked, this, [this] { setPanel(Panel::View); });
    resultAbout_->addWidget(close);
}

void Page::fillRisk() {
    const Refill refill(riskAbout_, QStringLiteral("risk"));
    const tunerefusal::Words say = wording();
    const auto &changes = risk_.shown.changes;
    const int risky = int(std::count_if(changes.cbegin(), changes.cend(), [](const Change &c) { return c.risky(); })), rest = int(changes.size()) - risky;
    head(riskAbout_, QStringLiteral("shield"), tr("Before you apply"), tr("%n risky setting(s)", nullptr, risky));
    words(riskAbout_, tr("Tried for 20 seconds. Without your answer the old values come back by themselves, also if this window is closed.")
                          + (rest > 0 ? QLatin1Char(' ') + tr("The other %n change(s) are written first and stay.", nullptr, rest) : QString()));
    auto *go = key(tr("Try for 20 seconds"), "shield");
    go->setObjectName(QStringLiteral("tryRisky"));
    // A critical one nobody ticked is left out; there must be something else to write then.
    const auto ready = [this, go] {
        const auto &all = risk_.shown.changes;
        go->setEnabled(std::any_of(all.cbegin(), all.cend(), [this](const Change &c) { return c.risk < tuneplan::Critical || risk_.ticked.contains(c.key); }));
    };
    for (const Change &c : changes) {
        if (!c.risky()) continue;
        const Row *r = tab_->row(c.key);
        if (!r) continue;
        riskAbout_->addSpacing(theme::GAP_S);
        linkWords(riskAbout_, linked(QStringLiteral("open"), titleOf(c.key)), this, [this, key = c.key] { openSetting(key); })->setToolTip(c.key);
        words(riskAbout_, QStringLiteral("%1 → %2").arg(c.unknown ? tr("unknown") : say.value(c.key, c.from), tunerefusal::blank(c.to) ? tr("stock") : say.value(c.key, c.to)), "muted")->setTextFormat(Qt::PlainText);
        words(riskAbout_, riskText(*r))->setTextFormat(Qt::PlainText);
        if (std::any_of(r->suspects.begin(), r->suspects.end(), [&c](const QJsonValue &v) { return tuneplan::same(v, c.to); }))
            words(riskAbout_, QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::DANGER), tunerefusal::sentence({{"key", c.key}, {"code", "suspect"}}, say).toHtmlEscaped()))->setTextFormat(Qt::RichText);
        if (c.risk < tuneplan::Critical) continue;
        auto *box = new QCheckBox(tr("I want to try this one"));
        box->setProperty("setting", c.key);
        box->setChecked(risk_.ticked.contains(c.key));
        box->setToolTip(tr("Without the tick it is left out."));
        connect(box, &QCheckBox::toggled, this, [this, ready, key = c.key](bool on) { if (on) risk_.ticked.insert(key); else risk_.ticked.remove(key); ready(); });
        riskAbout_->addWidget(box);
    }
    riskAbout_->addStretch(1);
    riskAbout_->addSpacing(theme::GAP_S);
    ready();
    connect(go, &QPushButton::clicked, this, [this] { if (const auto then = risk_.go) then(); });
    riskAbout_->addWidget(go);
    auto *no = key(tr("Cancel"), "undo");
    connect(no, &QPushButton::clicked, this, [this] { setPanel(Panel::View); });
    riskAbout_->addWidget(no);
}

/// F5 does the same. Values that only root can read are read this way too.
void Page::readAgain() {
    linkWords(about_, linked(QStringLiteral("read"), tr("Read the values again")), this, [this] { tab_->refreshDebugfs(); })->setToolTip(tr("Asks the kernel for every value again, also for those that only root can read (F5)."));
}

void Page::setFieldSwitches(QWidget *compare, QWidget *record) {
    empty(fieldSlot_);
    for (const auto &[w, name] : {std::pair(compare, tr("Compare game starts")), std::pair(record, tr("Record frame times"))}) {
        if (!w) continue;
        if (auto *box = qobject_cast<QCheckBox *>(w)) box->setText(name);
        fieldSlot_->addWidget(w);
        w->show();
    }
}

// ── game launch and boot options ────────────────────────────────────────────

void Page::buildPages() {
    pagesHost_ = new QWidget;
    auto *host = new QVBoxLayout(pagesHost_);
    host->addWidget(pages_, 1);
    pages_->tabBar()->hide();
    pages_->setDocumentMode(true);
    pageSide_ = sidePanel(pageAbout_);
    right_->addWidget(pageSide_);
    resultSide_ = sidePanel(resultAbout_);
    riskSide_ = sidePanel(riskAbout_);
    for (QWidget *side : {resultSide_, riskSide_}) right_->addWidget(side);
    right_->addWidget(gamesSide_);

    // Beside the calibration report: what the open part of it answers, how far a calibration is and its keys.
    QVBoxLayout *side = nullptr;
    reportSide_ = sidePanel(side);
    right_->addWidget(reportSide_);
    calibrationRuns_ = head(side, QStringLiteral("curve"), tr("Calibration"), {}).under;
    tab_->calLabel_->setWordWrap(true);
    side->addWidget(tab_->calLabel_);
    side->addSpacing(theme::GAP_S);
    calibrationAsk_ = words(side, {}, "groupTitle");
    calibrationTells_ = words(side, {});
    for (QLabel *l : {calibrationAsk_, calibrationTells_}) l->setTextFormat(Qt::PlainText);
    side->addStretch(1);
    auto *foot = new QWidget;
    calibrationFoot_ = new QVBoxLayout(foot);
    calibrationFoot_->setContentsMargins(0, theme::GAP_S, 0, 0);
    calibrationFoot_->setSpacing(theme::GAP_S);
    for (QPushButton *k : {loan_.inspect, loan_.calibration}) { k->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); calibrationFoot_->addWidget(k); }
    side->addWidget(foot);
}

bool Page::launchOpen() const { return view_ == View::Settings && tab_->nice_ && page_ >= 0 && page_ == pageCount() - 3; }

BootAdvisor *Page::bootPage() {
    if (view_ != View::Settings || page_ < 0 || page_ != pageCount() - 2) return nullptr;
    auto *lazy = dynamic_cast<LazyWidget *>(pages_->widget(page_));
    auto *boot = lazy ? qobject_cast<BootAdvisor *>(lazy->content()) : nullptr;
    if (boot && boot != bootSeen_) {
        bootSeen_ = boot;
        connect(boot, &BootAdvisor::changed, this, &Page::updateSoon);
        connect(boot, &BootAdvisor::picked, this, [this] { updateSoon(); if (rightPanel_->isHidden()) showSide(nullptr); });
    }
    return boot;
}

/// The controls of the launch page as rows of one list, like the settings; the tab made them and still reads them.
QWidget *Page::launchList(const QList<LaunchRow> &rows) {
    auto *list = new knobs::List;
    QWidget *page = listPage(new knobs::Heads(knobs::Heads::Launch), list);
    launch_.clear();
    launchChosen_ = -1;
    pageSignature_.clear();
    QList<QWidget *> order;
    QString section;
    for (const LaunchRow &r : rows) {
        if (r.section != section) order << list->caption(section = r.section);
        if (auto *box = qobject_cast<QCheckBox *>(r.editor)) box->setText({});
        auto *row = new knobs::Row(r.editor, list->host(), knobs::Columns::Launch);
        const QString help = QString(r.help).replace(QLatin1Char('\n'), QLatin1Char(' '));
        knobs::Face face;
        face.title = r.title;
        face.brief = r.brief.isEmpty() ? firstSentence(help) : r.brief;
        row->setFace(face);
        if (r.state) { r.state->setParent(page); r.state->hide(); }
        const int i = int(launch_.size());
        connect(row, &knobs::Row::picked, this, [this, i](bool pressed) {
            if (launchChosen_ != i) {
                if (launchChosen_ >= 0 && launch_.at(launchChosen_).row) launch_.at(launchChosen_).row->setChosen(false);
                launchChosen_ = i;
                launch_.at(i).row->setChosen(true);
                showPage();
            }
            if (pressed && rightPanel_->isHidden()) showSide(launch_.at(i).row);
        });
        launch_ << Launch{row, r.title, help, r.state};
        order << row;
    }
    list->arrange(order);
    return page;
}

void Page::launchChanged() { updateSoon(); }

void Page::showPage() {
    const bool launch = launchOpen();
    const BootAdvisor *boot = launch ? nullptr : bootPage();
    const Launch *open = launch && launchChosen_ >= 0 && launchChosen_ < launch_.size() ? &launch_.at(launchChosen_) : nullptr;
    const QString name = tab_->gamePreset(), state = open && open->state ? open->state->text() : QString(), cores = launch && tab_->topoLabel_ ? tab_->topoLabel_->text() : QString();
    const auto option = boot ? boot->chosen() : std::nullopt;
    const QString print = QStringList{QString::number(page_), QString::number(launch), QString::number(launchChosen_), name, state, cores, boot ? boot->running() : QString(),
                                      option ? option->name + option->state : QString()}.join(QLatin1Char('\n'));
    if (print == pageSignature_) return;
    pageSignature_ = print;
    const Refill refill(pageAbout_, QString::number(page_));
    if (launch) {
        head(pageAbout_, QStringLiteral("play"), open ? open->title : tr("Game Launch"), {});
        if (open) {
            words(pageAbout_, open->help)->setTextFormat(Qt::PlainText);
            if (!state.isEmpty()) { caption(pageAbout_, tr("On this computer")); words(pageAbout_, state)->setTextFormat(Qt::RichText); }
        } else words(pageAbout_, tr("Which priority, cores and memory a game gets, and what the computer does when one starts."));
        caption(pageAbout_, tr("Preset for games"));
        QLabel *preset = words(pageAbout_, name.isEmpty() ? tr("No preset is chosen for games").toHtmlEscaped() + QStringLiteral(" · ") + linked(QStringLiteral("presets"), tr("Choose one"))
                                                          : tr("The launch boost is saved in “%1”").arg(name).toHtmlEscaped());
        preset->setTextFormat(Qt::RichText);
        connect(preset, &QLabel::linkActivated, this, &Page::link);
        if (!cores.isEmpty()) { caption(pageAbout_, tr("The cores of this processor")); words(pageAbout_, cores)->setTextFormat(Qt::RichText); }
        if (!open) { pageAbout_->addSpacing(theme::GAP_S); words(pageAbout_, tr("Press a setting to see what it does."), "muted"); }
        pageAbout_->addStretch(1);
        return;
    }
    if (!boot) { pageAbout_->addStretch(1); return; }
    head(pageAbout_, QStringLiteral("terminal"), option ? option->name : tr("Boot Options"), option ? option->state : QString());
    words(pageAbout_, option ? option->why : tr("Options the kernel reads only while the system starts. Switch on what you want: the line under the list grows with it."))->setTextFormat(Qt::PlainText);
    if (!option || option->caution)
        words(pageAbout_, QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(theme::WARN), (option ? tr("Use with caution: test it alone and keep a boot entry that works.")
            : tr("Test one change at a time and keep a boot entry that works. Options with a warning sign need the most care.")).toHtmlEscaped()))->setTextFormat(Qt::RichText);
    caption(pageAbout_, tr("Where the line goes"));
    words(pageAbout_, breakable(tr("GRUB: GRUB_CMDLINE_LINUX_DEFAULT in /etc/default/grub, then grub-mkconfig -o /boot/grub/grub.cfg.\nsystemd-boot or UKI: /etc/kernel/cmdline, then install the kernel again.\nBuilt in: CONFIG_CMDLINE.")))->setTextFormat(Qt::PlainText);
    caption(pageAbout_, tr("Running now"));
    words(pageAbout_, breakable(boot->running()), "muted")->setTextFormat(Qt::PlainText);
    linkWords(pageAbout_, linked(QStringLiteral("copy"), tr("Copy this line")), this, [] { QGuiApplication::clipboard()->setText(BootAdvisor::running()); });
    pageAbout_->addStretch(1);
    pageAbout_->addSpacing(theme::GAP_S);
    auto *service = key(tr("Boot service…"), "history");
    connect(service, &QPushButton::clicked, this, [this] { if (BootAdvisor *b = bootPage()) b->inspectService(); });
    pageAbout_->addWidget(service);
}

void Page::saveLaunch() {
    const QString name = tab_->gamePreset();
    QJsonObject preset = tab_->presetObject(name);
    if (preset.isEmpty() || !tab_->nice_) return;
    preset["run"] = tab_->collectRun();
    QString error;
    if (!tab_->writeUserPreset(name, preset, &error)) { say(tr("Could not save: %1").arg(error), theme::DANGER, 0); return; }
    say(tr("Saved in “%1”. The next game start uses it.").arg(name), theme::OK, 10000);
    tab_->reloadPresets(name);
}

// ── Autotune ────────────────────────────────────────────────────────────────

struct Goal { const char *id, *glyph, *name, *detail; };
static constexpr Goal GOALS[] = {
    {"gaming", "play", QT_TRANSLATE_NOOP("optimizestudio::Page", "Gaming"), QT_TRANSLATE_NOOP("optimizestudio::Page", "steady frames, quick input")},
    {"desktop", "display", QT_TRANSLATE_NOOP("optimizestudio::Page", "Desktop"), QT_TRANSLATE_NOOP("optimizestudio::Page", "quick and cool every day")},
    {"throughput", "boost", QT_TRANSLATE_NOOP("optimizestudio::Page", "Throughput"), QT_TRANSLATE_NOOP("optimizestudio::Page", "compiling, encoding, computing")},
    {"powersave", "battery", QT_TRANSLATE_NOOP("optimizestudio::Page", "Battery"), QT_TRANSLATE_NOOP("optimizestudio::Page", "long battery life, little heat")}};
QString Page::goalName(const QString &id) {
    for (const Goal &g : GOALS) if (id == QLatin1String(g.id)) return tr(g.name);
    return id;
}

QWidget *Page::buildAutotune() {
    goals_ = new tunerail::Side;
    left_->addWidget(goals_);
    goals_->caption(tr("What should get better?"));
    for (const Goal &g : GOALS) {
        const QString id = QString::fromLatin1(g.id);
        connect(goals_->key(id, QString::fromLatin1(g.glyph), {tr(g.name), tr(g.detail), {}, {}, {}}), &QPushButton::clicked, this, [this, id] { chooseGoal(id); });
    }
    goals_->caption(tr("What the proposal rests on"));
    connect(goals_->key(QStringLiteral("#1"), QStringLiteral("curve"), {tr("Calibration"), tr("measured on this computer"), {}, {}, {}}), &QPushButton::clicked, this, [this] { openEvidence(1); });
    connect(goals_->key(QStringLiteral("#2"), QStringLiteral("pulse"), {tr("Game measurements"), tr("frame times of your games"), {}, {}, {}}), &QPushButton::clicked, this, [this] { openEvidence(2); });

    // The panel at the right: what is proposed, other balances, then what the search is told.
    QVBoxLayout *outer = nullptr;
    right_->addWidget(sidePanel(outer));
    const Head top = head(outer, QStringLiteral("play"), {}, {});
    reportTile_ = top.tile;
    reportTitle_ = top.title;
    reportCount_ = top.under;
    reportLine_ = words(outer, {});
    reportLine_->setTextFormat(Qt::PlainText);
    auto *balances = new QWidget;
    reportAbout_ = new QVBoxLayout(balances);
    reportAbout_->setContentsMargins(0, 0, 0, 0);
    reportAbout_->setSpacing(theme::GAP_XS);
    outer->addWidget(balances);
    options_ = new QWidget;
    auto *options = new QVBoxLayout(options_);
    options->setContentsMargins(0, 0, 0, 0);
    options->setSpacing(theme::GAP_XS);
    const auto option = [options](const QString &name, QWidget *w) {
        words(options, name);
        w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        w->setMinimumWidth(0);
        options->addWidget(w);
    };
    caption(options, tr("How it is worked out"));
    // First: it is the one choice that says what the user wants.
    loan_.weights->setText(tr("Weights and thresholds…"));
    loan_.weights->setToolTip(tr("What counts how much for this goal: latency, throughput, power, memory and more."));
    loan_.weights->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    glyphs::button(loan_.weights, "sliders");
    options->addWidget(loan_.weights);
    weightsNote_ = words(options, {}, "muted");
    weightsNote_->setTextFormat(Qt::PlainText);
    tab_->autoCtx_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    option(tr("Power profile"), tab_->autoCtx_);
    option(tr("Depth of the search"), tab_->autoMode_);
    optionsNote_ = words(options, {});
    optionsNote_->setTextFormat(Qt::RichText);
    optionsNote_->hide();
    connect(optionsNote_, &QLabel::linkActivated, this, [this] { tab_->runAutotune(); updateSoon(); });
    for (QComboBox *box : {tab_->autoCtx_, tab_->autoMode_}) connect(box, &QComboBox::currentIndexChanged, this, &Page::updateSoon);
    outer->addWidget(options_);
    outer->addStretch(1);
    reportNote_ = words(outer, {}, "muted");
    reportNote_->setTextFormat(Qt::RichText);
    connect(reportNote_, &QLabel::linkActivated, this, [this] { tab_->openCalibration(false); });

    QVBoxLayout *side = nullptr;
    gamesSide_ = sidePanel(side);
    gamesCount_ = head(side, QStringLiteral("pulse"), tr("Game measurements"), {}).under;
    words(side, tr("A benchmark is not a game. With this comparison every other start of a game skips the game preset, so your own games show whether the preset helps. "
                   "Autotune then trusts the settings more that also helped here."));
    caption(side, tr("How it is measured"));
    auto *switches = new QWidget;
    fieldSlot_ = new QVBoxLayout(switches);
    fieldSlot_->setContentsMargins(0, 0, 0, 0);
    fieldSlot_->setSpacing(theme::GAP_XS);
    side->addWidget(switches);
    side->addStretch(1);
    loan_.import->setText(tr("Read recordings…"));
    loan_.import->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    side->addWidget(loan_.import);
    gamesList_ = new knobs::List;
    measurements_ = listPage(new knobs::Heads(knobs::Heads::Scores), gamesList_);

    again_ = new ShortKey(tr("Work out again"));
    again_->setObjectName(QStringLiteral("tuneSlot"));
    glyphs::button(again_, "sync");
    slot_->addWidget(again_);
    connect(again_, &QPushButton::clicked, this, [this] { if (tab_->autoRunning_) tab_->cancelAutotune(); else tab_->runAutotune(); updateSoon(); });
    reportHeads_ = new knobs::Heads(knobs::Heads::Changes);
    reportList_ = new knobs::List;
    goal_ = tab_->autoGoal_->currentData().toString();
    return listPage(reportHeads_, reportList_);
}

void Page::keepChoices() {
    if (const auto it = reports_.find(goal_); it != reports_.end()) { it->taken = taken_; it->picked = picked_; it->balance = balanceIndex_; }
}

/// What the user chose, carried over to other values: switched off stays off, but the yes to a risky value is for that value.
static QHash<QString, bool> carried(const QHash<QString, bool> &taken, const QJsonObject &before, const QJsonObject &now) {
    QHash<QString, bool> out;
    for (auto it = taken.cbegin(); it != taken.cend(); ++it) if (!it.value() || before.value(it.key()) == now.value(it.key())) out.insert(it.key(), it.value());
    return out;
}

/// The values a report names beside its plan, one for each setting: the one its list shows.
static QHash<QString, QString> offersOf(const QJsonObject &report) {
    QHash<QString, QString> out;
    const auto add = [&out](const QJsonValue &rows, const char *value) {
        for (const auto &v : rows.toArray()) if (const QString to = tuningview::valueText(v[QLatin1String(value)]); !to.isEmpty()) out.insert(v[QLatin1String("key")].toString(), to);
    };
    add(report.value("estimates")["rows"], "to");
    add(report.value("skipped"), "value");
    add(report.value("advice"), "to");
    return out;
}

void Page::chooseGoal(const QString &goal) {
    keepChoices();
    goal_ = goal;
    evidence_ = 0;
    { const int i = tab_->autoGoal_->findData(goal); if (i >= 0) tab_->autoGoal_->setCurrentIndex(i); }
    report_ = reports_.value(goal);
    balanceIndex_ = report_.balance;
    taken_ = report_.taken;
    picked_ = report_.picked;
    reportChosen_.clear();
    openPlaced_ = openLeft_ = openClose_ = openByHand_ = openUnneeded_ = false;
    reportSignature_.clear();
    reportSideSignature_.clear();
    setView(View::Autotune);
}

void Page::openEvidence(int which) {
    evidence_ = which;
    if (which == 2) fillMeasurements();
    setView(View::Autotune);
}
void Page::openVerification() {
    evidence_ = 1;
    setView(View::Autotune);
}

const QJsonObject &Page::signature() const {
    const QFileInfo info(SIGNATURE);
    const qint64 stamp = info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0;
    if (stamp != signatureStamp_) {
        signatureStamp_ = stamp;
        QFile f(SIGNATURE);
        signature_ = f.size() <= (8LL << 20) && f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
    }
    return signature_;
}

void Page::fillGoals() {
    goals_->mark(evidence_ ? QStringLiteral("#%1").arg(evidence_) : goal_);
    const QJsonArray rows = signature().value("rows").toArray();
    if (tunerail::Key *k = goals_->find(QStringLiteral("#1"))) {
        QString detail = tr("not measured yet");
        if (!rows.isEmpty()) {
            QSet<QString> sessions;
            for (const auto &r : rows) sessions.insert(text(r.toObject().value("s")));
            detail = tr("%n session(s)", nullptr, int(sessions.size())) + QStringLiteral(" · ") + tr("%n run(s)", nullptr, int(rows.size()));
        }
        k->setEntry({tr("Calibration"), detail, {}, {}, {}});
    }
    if (tunerail::Key *k = goals_->find(QStringLiteral("#2"))) {
        const int games = int(signature().value("field_summary").toArray().size());
        k->setEntry({tr("Game measurements"), games ? tr("%n game(s) compared", nullptr, games) : tr("no game compared yet"), {}, {}, {}});
    }
}

/// The values of a proposal, or of its other balance `balance`.
static QJsonObject valuesOf(const QJsonObject &report, int balance) {
    QJsonObject values = report.value("preset").toObject().value("values").toObject();
    const QJsonArray others = report.value("alternatives").toArray();
    if (balance < 0 || balance >= others.size()) return values;
    for (const auto &c : others.at(balance).toObject().value("changes").toArray()) {
        const QString key = c.toObject().value("key").toString();
        const QJsonValue v = c.toObject().value("value");
        if (v.isNull()) values.remove(key); else values.insert(key, v);
    }
    return values;
}
QJsonObject Page::reportValues() const { return valuesOf(report_.d, balanceIndex_); }

bool Page::isTaken(const Change &c) const { return taken_.value(c.key, !c.risky()); }

/// What is proposed, and the values the user added to it. `everything`: the switched-off ones too, without the added ones. Settings Centurion changed and the proposal leaves out go back to stock:
/// what a verification measures is the proposal alone.
Plan Page::reportPlan(bool everything, QJsonArray *excluded) const {
    Plan plan;
    plan.origin = Plan::Autotune;
    if (report_.d.isEmpty()) return plan;
    const QJsonObject values = reportValues();
    bool whole = true;
    const auto exclude = [&](const QString &key, const char *code = nullptr) {
        whole = false;
        if (!excluded) return;
        QJsonObject row = leftOut(key, values.value(key));
        if (code) row["code"] = QLatin1String(code);
        excluded->append(row);
    };
    QSet<QString> remaining;
    for (const auto &key : values.keys()) remaining.insert(key);
    const auto take = [&](const Row &r) {
        const bool on = everything || isTaken({r.key, {}, {}, false, r.riskOf(values.value(r.key)), false});
        whole = whole && on;
        return on;
    };
    const QJsonArray held = tab_->state_.value("keys").toArray();
    QList<tuneplan::Target> back;
    for (const Row &r : std::as_const(tab_->rows_)) {
        if (!r.home.isEmpty() || r.userSwitch || !r.available) {
            if (remaining.remove(r.key)) exclude(r.key, !r.available ? "not_here" : "held_by_system");
            continue;
        }
        if (const auto own = picked_.constFind(r.key); own != picked_.cend() && !values.contains(r.key)) {
            if (everything) continue;  // no proposed change: it stays in its own list
            whole = false;
            const QString raw = OptimizeTab::ccdRole(r.key) ? tab_->canonicalCcd(*own) : *own;
            if (raw != r.current && tab_->validFor(r, raw)) plan.targets.append({r.key, typed(r, raw)});
            continue;
        }
        if (const QJsonValue v = values.value(r.key); !v.isUndefined()) {
            remaining.remove(r.key);
            const QString raw = OptimizeTab::ccdRole(r.key) ? tab_->canonicalCcd(text(v)) : text(v);
            if ((v.isDouble() && QJsonValue(v.toInteger()) != v) || !tab_->validFor(r, raw))
                exclude(r.key);
            else if (raw != r.current && take(r)) plan.targets.append({r.key, typed(r, raw)});
        } else if (held.contains(r.key) && take(r)) back.append({r.key, {}, true});
    }
    for (const auto &key : values.keys()) if (remaining.contains(key)) exclude(key, "unknown_key");
    plan.targets += back;
    if (whole && balanceIndex_ < 0) plan.preset = report_.d.value("name").toString();
    return plan;
}

/// Why, in one sentence. The helper writes English with solver notes behind it; those stand in "Technical details".
QString Page::reason(const QString &key) const {
    QString why = report_.d.value("rationale").toObject().value(key).toString();
    static const QRegularExpression notes(QStringLiteral("\\s*(\\[U [^\\]]*\\]|\\(effects measured on this machine\\))"));
    why.remove(notes);
    why = why.trimmed();
    if (why.isEmpty()) return {};
    for (const auto &v : report_.d.value("decisions").toArray())
        if (const QJsonObject d = v.toObject(), e = d.value("estimate").toObject(); d.value("key").toString() == key && !e.isEmpty())
            return tr("No benchmark sees it. Expected from research: %1.").arg(effectadvice::effects(e.value("effects").toObject()));
    if (why.startsWith(QLatin1String("Joint model:"))) return tr("The best of the values measured on this computer for this goal.");
    const QString said = QCoreApplication::translate("TuneReasons", why.toUtf8().constData());
    // Reasons with numbers in them have no translation; the catalogue's sentence is better than a foreign one.
    if (said == why && i18n::effective() != QLatin1String("en")) if (const QString brief = knobcatalog::brief(key); !brief.isEmpty()) return brief;
    return said;
}

/// What the open proposal says about a setting and the workloads of its goal. Empty where it says nothing.
QStringList Page::proposalWords(const QString &key) const {
    QStringList out;
    if (const auto left = autotunereport::leftOut(report_.d, true).value(key); !left.isEmpty()) out << workloadnote::leftWhy(left) << workloadnote::note(left);
    else if (const auto d = autotunereport::decisionsByKey(report_.d).value(key); d.contains("relation")) out << workloadnote::chosenWhy(report_.d, d) << reason(key);
    out.removeAll(QString());
    return out;
}

void Page::showReport(const QJsonObject &report) {
    const QString goal = report.value("goal").toString();
    said_.clear();  // how far the work was
    keepChoices();
    const QJsonObject before = valuesOf(reports_.value(goal).d, reports_.value(goal).balance), now = valuesOf(report, -1);
    reports_[goal] = {report, QDateTime::currentSecsSinceEpoch(), report.value("explore_available").toBool() ? tab_->exploreReq_ : QJsonObject(), tab_->autoOptions_.isEmpty() ? tab_->autotuneOptions(goal) : tab_->autoOptions_,
                      carried(reports_.value(goal).taken, before, now), -1, offersOf(report), reports_.value(goal).picked};
    // A value that is no longer offered has no row to take it back in.
    Report &fresh = reports_[goal];
    fresh.picked.removeIf([&fresh](QHash<QString, QString>::iterator it) { return fresh.offers.value(it.key()) != it.value(); });
    if (goal != goal_ && !goal_.isEmpty()) { updateSoon(); return; }
    goal_.clear();  // its choices are kept already
    chooseGoal(goal);
}
void Page::autotuneFailed(const QString &why) { say(why, theme::WARN, 0); }

/// "latency -30 % -> 60" of the helper, in words.
QString Page::flip(const QString &key, const QString &said) const {
    static const QRegularExpression form(QStringLiteral("^(\\w+) ([-+])30 % -> (.*)$"));
    const auto m = form.match(said);
    if (!m.hasMatch()) return said;
    const QString weight = autotunereport::objectiveName(m.captured(1)), value = m.captured(3);
    const QString to = value == QLatin1String("(leave)") ? tr("left alone") : shownOf(key, value);
    return m.captured(2) == QLatin1String("-") ? tr("less %1: %2").arg(weight, to) : tr("more %1: %2").arg(weight, to);
}

/// What the proposal says about the start of a game: priority, cores, timers.
QString Page::launchBoost() const {
    const QJsonObject run = report_.d.value("preset").toObject().value("run").toObject();
    if (run.isEmpty() || !report_.d.value("rationale").toObject().contains("run")) return {};
    QStringList out{tr("priority (nice) %1").arg(run.value("nice").toInt())};
    const QString cores = tab_->canonicalCcd(run.value("affinity").toString());
    if (!cores.isEmpty() && cores != QLatin1String("none")) {
        const int i = tab_->affinity_ ? tab_->affinity_->findData(cores) : -1;
        out << (i < 0 ? tr("cores: %1").arg(cores) : tab_->affinity_->itemText(i));
    }
    if (run.value("timerslack_ns").toInt() > 0) out << tr("precise timers");
    if (const int slice = run.value("slice_us").toInt(); slice > 0) out << tr("time slice %1 µs").arg(slice);
    return out.join(QStringLiteral(" · "));
}

void Page::fillReport() {
    again_->setEnabled(tab_->autoRunning_ || (!report_.d.isEmpty() && !tab_->busy_));
    again_->setText(tab_->autoRunning_ ? tr("Cancel") : tr("Work out again"));
    again_->setToolTip(tab_->autoRunning_ ? tr("Stops the search. It only reads, so nothing has to be put back.") : QString());
    tellWeights();
    aboutReport();
    const Proposal p = proposal();
    const auto left = tunerefusal::rows({}, {{"results", p.excluded}});
    reportIssues_ = int(left.size());
    tellProposal(p);
    const QString print = proposalPrint(p);
    if (print == reportSignature_) return;
    reportSignature_ = print;
    reportList_->setSubject(goal_ + QString::number(report_.when));
    reportHeads_->setVisible(!report_.d.isEmpty() && !p.all.changes.isEmpty());
    reportHeads_->setMissing(table_.isEmpty(), [this] { tab_->openCalibration(false); });
    reportList_->clear();
    reportRows_.clear();
    QList<QWidget *> order;
    if (report_.d.isEmpty()) {
        reportList_->arrange({reportList_->empty(working() ? QStringLiteral("sync") : QStringLiteral("curve"), working() ? tr("You can go on working meanwhile.")
            : tr("Autotune looks at your processor, memory, drives and at what the calibration measured, then proposes only the settings worth changing for this goal. "
                 "You see each one with its reason and decide. Nothing is written before you press Apply, and risky changes are tried for 20 seconds first."))});
        return;
    }
    if (reportIssues_)
        order << reportList_->remark("excluded", linked("excluded", tr("Show excluded values and reasons (%1)").arg(p.excluded.size())),
            [this, left] { showResults(tr("Excluded from Autotune"), {}, left); });
    const QString query = search_->text().trimmed();
    QList<Change> back;
    for (const Change &c : p.all.changes)
        if (!query.isEmpty() && !knobcatalog::fold(titleOf(c.key) + QLatin1Char(' ') + c.key).contains(knobcatalog::fold(query))) continue;
        else if (c.toStock && !p.values.contains(c.key)) back << c; else order << changeRow(p, c);
    if (!back.isEmpty()) order << reportList_->caption(tr("Going back to stock"));
    for (const Change &c : std::as_const(back)) order << changeRow(p, c);
    if (order.isEmpty()) order << reportList_->empty(QStringLiteral("check"), p.all.changes.isEmpty() ? tr("Every setting of this proposal is in place already.") : tr("No proposed change has this name."));
    addDetails(order, p);
    const QSet<QString> advised = addByHand(order, p);
    const QSet<QString> explained = addUnneeded(order, p, advised);
    addWeighed(order, p, advised + explained);
    reportList_->arrange(order);
}

/// The weights and thresholds of the goal, and whether they changed since the proposal.
void Page::tellWeights() {
    QStringList own;
    const QJsonObject weights = tab_->autotuneWeights(goal_);
    for (auto it = weights.constBegin(); it != weights.constEnd(); ++it) own << autotunereport::objectiveName(it.key()) + QLatin1Char(' ') + QLocale(i18n::effective()).toString(it.value().toDouble());
    const auto margins = decisionmargins::settings();
    auto thresholds = tr("Win thresholds: Autotune %1 · Calibration %2")
        .arg(margins.value("estimate").toDouble(), 0, 'f', 3).arg(margins.value("measured").toDouble(), 0, 'f', 3);
    if (const auto used = report_.d.value("margins").toObject(); !used.isEmpty() && used != margins)
        thresholds += QLatin1Char('\n') + tr("Proposal used: Autotune %1 · Calibration %2")
            .arg(used.value("estimate").toDouble(), 0, 'f', 3).arg(used.value("measured").toDouble(), 0, 'f', 3);
    tell(weightsNote_, (own.isEmpty() ? tr("The usual weights of this goal") : tr("Yours: %1").arg(own.join(QStringLiteral(", ")))) + QLatin1Char('\n') + thresholds);
    const bool old = !report_.d.isEmpty() && !report_.options.isEmpty() && report_.options != tab_->autotuneOptions(goal_) && !tab_->autoRunning_ && !tab_->busy_;
    if (old) tell(optionsNote_, tr("Changed since this proposal.").toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("again"), tr("Work out again")));
    optionsNote_->setVisible(old);
}

Page::Proposal Page::proposal() const {
    Proposal p;
    // A setting another proposed one decides over is no change, until that one is switched off.
    p.all = resolve(reportPlan(true, &p.excluded), reportPlan());
    // Only what the calibration decided is measured. "estimate" is a rule that weighed its own candidates.
    for (const auto &v : report_.d.value("decisions").toArray()) p.source.insert(v.toObject().value("key").toString(), v.toObject().value("source").toString());
    for (const Change &c : p.all.changes)
        if (!c.toStock || p.source.contains(c.key)) { ++p.proposed; p.byMeasurement += p.measured(c.key); p.byEstimate += p.estimated(c.key); }
    p.values = reportValues();
    QSet<QString> ignored;
    for (const auto &item : std::as_const(p.excluded)) ignored.insert(item.toObject().value("key").toString());
    for (const Row &r : std::as_const(tab_->rows_))
        if (!ignored.contains(r.key) && r.home.isEmpty() && r.available && p.values.contains(r.key) && !p.all.system.value(r.key).shadowed && std::none_of(p.all.changes.cbegin(), p.all.changes.cend(), [&r](const Change &c) { return c.key == r.key; })) p.placed << r.key;
    p.decided = autotunereport::decisionsByKey(report_.d);
    p.unneeded = autotunereport::leftOut(report_.d, true);
    return p;
}

/// Everything the list shows, so that it is built again only when some of it changed.
QString Page::proposalPrint(const Proposal &p) const {
    QStringList signature{goal_, QString::number(report_.when), QString::number(balanceIndex_), QString::number(openPlaced_), QString::number(openLeft_), QString::number(openClose_), QString::number(openByHand_), QString::number(openUnneeded_), QString::number(openWeighed_), QString::number(table_.size()), QString::number(working()), search_->text().trimmed()};
    for (const Change &c : p.all.changes) signature << c.key + QLatin1Char('=') + text(c.from) + QLatin1Char('>') + text(c.to);
    signature << QString::fromUtf8(QJsonDocument(p.excluded).toJson(QJsonDocument::Compact));
    for (const Row &r : std::as_const(tab_->rows_)) if (report_.offers.contains(r.key)) signature << r.current + QLatin1Char(p.all.system.value(r.key).shadowed ? '*' : ' ');
    signature << p.placed;
    return signature.join(QLatin1Char('\n'));
}

/// The head of the page: the goal, and the proposal in numbers.
void Page::tellProposal(const Proposal &p) {
    for (const Goal &g : GOALS) if (goal_ == QLatin1String(g.id)) reportTile_->setGlyph(QString::fromLatin1(g.glyph));
    reportTitle_->setText(goalName(goal_));
    if (report_.d.isEmpty()) {
        tell(reportCount_, working() ? tr("Working out a proposal…") : tr("No proposal yet"));
        tell(reportLine_, tr("The measurements of this computer and the rules for its hardware are weighed. This takes from a second to a few minutes."));
    } else {
        tell(reportCount_, (p.all.changes.isEmpty() ? tr("Nothing to change") : tr("%n change(s) proposed", nullptr, int(p.all.changes.size()))) + QStringLiteral(" · ") + ago(report_.when));
        QStringList lines{tr("%n setting(s) are right already.", nullptr, int(p.placed.size()))};
        if (!p.excluded.isEmpty()) lines << tr("%n setting(s) excluded. See details below.", nullptr, int(p.excluded.size()));
        if (p.proposed) lines << (p.byEstimate ? tr("%1 of the changes rest on measurements, %2 on rules for this hardware, %3 on researched estimates.").arg(p.byMeasurement).arg(p.proposed - p.byMeasurement - p.byEstimate).arg(p.byEstimate)
                                       : tr("%1 of the changes rest on measurements, %2 on rules for this hardware.").arg(p.byMeasurement).arg(p.proposed - p.byMeasurement));
        if (const int back = int(p.all.changes.size()) - p.proposed; back > 0) lines << tr("%n go(es) back to stock.", nullptr, back);
        tell(reportLine_, lines.join(QLatin1Char(' ')));
    }
}

/// A row was switched on or off.
void Page::reportTouched() {
    updateSoon();  // the weights beside the list, and what a global setting covers
    updateBars();
    forecastSoon();
}

knobs::ChangeRow *Page::changeRow(const Proposal &p, const Change &c) {
    knobs::ChangeFace f;
    const Row *r = tab_->row(c.key);
    f.key = c.key;
    f.title = titleOf(c.key);
    f.from = c.unknown ? tr("unknown") : shownOf(c.key, c.from);
    f.to = c.to.isNull() || c.to.isUndefined() ? tr("stock") : shownOf(c.key, c.to);
    f.why = reason(c.key);
    f.use = workloadnote::chosenFor(report_.d, p.decided.value(c.key));
    if (f.why.isEmpty() && c.toStock) f.why = workloadnote::leftWhy(p.unneeded.value(c.key));
    if (f.why.isEmpty()) f.why = c.toStock ? tr("Not part of this proposal, so it goes back.") : r ? brief(*r) : QString();
    f.measured = p.measured(c.key);
    f.estimated = p.estimated(c.key);
    f.tag = f.measured ? tr("Measured") : f.estimated ? tr("Estimate") : tr("Rule");
    f.caution = c.risky();
    f.take = isTaken(c);
    f.known = known(c.key, text(c.to), r ? stockOf(*r) : QString());
    // Where nothing was measured, the estimate stands in the same columns, drawn as one.
    if (r && f.known.kind != knobs::Known::Measured && f.known.kind != knobs::Known::Grouped)
        if (const auto e = weightgraph::difference(guess(*r, r->current), guess(*r, c.toStock ? stockOf(*r) : text(c.to))); e.known) {
            f.known = {knobs::Known::Estimated, {}, {}};
            for (std::size_t i = 0; i < f.known.guess.size(); ++i) if (e.steps[i]) f.known.guess[i] = weightgraph::estimated(*e.steps[i]).verdict;
        }
    auto *w = new knobs::ChangeRow(f, true, reportList_->host());
    reportRows_.insert(c.key, w);
    connect(w, &knobs::ChangeRow::taken, this, [this, key = c.key](bool on) { taken_.insert(key, on); reportTouched(); });
    connect(w, &QAbstractButton::clicked, this, [this, key = c.key] { reveal(key); });
    return w;
}

/// A value beside the plan, in the same columns. A press on it adds it to what Apply writes.
knobs::ChangeRow *Page::offered(const Proposal &p, const Row &r, const QString &to, const QString &why, const QJsonObject &effects) {
    knobs::ChangeFace f;
    f.key = r.key;
    f.title = titleOf(r.key);
    f.from = shownOf(r.key, r.current == to ? stockOf(r) : r.current);  // once it runs, the way back
    f.to = shown(r, to);
    f.why = why;
    f.estimated = !effects.isEmpty();
    if (f.estimated) f.tag = tr("Estimate");
    f.caution = r.riskOf(typed(r, to)) >= tuneplan::High;
    f.aside = true;
    if (r.home.isEmpty() && !r.userSwitch && !p.all.system.value(r.key).shadowed && tab_->validFor(r, to)) f.take = picked_.value(r.key) == to;
    f.known.kind = knobs::Known::Estimated;
    for (std::size_t i = 0; i < f.known.guess.size(); ++i)
        if (const int step = effects.value(QLatin1String(weightgraph::KEYS[i])).toInt()) f.known.guess[i] = weightgraph::estimated(step).verdict;
    auto *w = new knobs::ChangeRow(f, true, reportList_->host());
    connect(w, &knobs::ChangeRow::taken, this, [this, key = r.key, to](bool on) { if (on) picked_.insert(key, to); else picked_.remove(key); reportTouched(); });
    connect(w, &QAbstractButton::clicked, this, [this, key = r.key] { reveal(key); });
    return w;
}

QWidget *Page::passage(const QString &id, const QStringList &lines) {
    QWidget *w = reportList_->remark(id, lines.join(QStringLiteral("<br>")));
    static_cast<QLabel *>(w)->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    return w;
}

/// The key of a part that opens; true: it is open and wants its content.
bool Page::part(QList<QWidget *> &order, const QString &id, const QString &name, int count, bool Page::*flag) {
    if (!count) return false;
    order << reportList_->remark(id, linked(id, QStringLiteral("%1 · %2 %3").arg(name).arg(count).arg(this->*flag ? QStringLiteral("▴") : QStringLiteral("▾"))), [this, flag] { this->*flag = !(this->*flag); updateSoon(); });
    return this->*flag;
}

QString Page::settingLine(const QString &key, const QString &value, const QString &why) const {
    return QStringLiteral("<b>%1</b>%2%3").arg(titleOf(key).toHtmlEscaped(), value.isEmpty() ? QString() : QStringLiteral(": ") + value.toHtmlEscaped(), why.isEmpty() ? QString() : QStringLiteral(" · ") + why.toHtmlEscaped());
}

/// Close calls, what is in place already and what is not possible here.
void Page::addDetails(QList<QWidget *> &order, const Proposal &p) {
    QStringList placedLines, leftLines, closeLines;
    for (const QString &key : std::as_const(p.placed)) placedLines << settingLine(key, shownOf(key, p.values.value(key)), reason(key));
    for (const auto &s : report_.d.value("skipped").toArray()) if (!p.unneeded.contains(s.toObject().value("key").toString())) leftLines << settingLine(s.toObject().value("key").toString(), {}, QCoreApplication::translate("TuneReasons", s.toObject().value("why").toString().toUtf8().constData()));
    for (const auto &s : report_.d.value("sensitivity").toArray()) {
        const QString key = s.toObject().value("key").toString();
        QStringList flips;
        for (const auto &f : s.toObject().value("flips").toArray()) flips << flip(key, f.toString());
        closeLines << settingLine(key, shownOf(key, s.toObject().value("value")), flips.join(QStringLiteral("; ")));
    }
    if (!closeLines.isEmpty()) {
        closeLines.prepend(tr("A weight that is 30 % lower or higher would decide these differently:").toHtmlEscaped());
        QStringList untried;
        for (const auto &x : report_.d.value("sensitivity_untried").toArray()) untried << autotunereport::objectiveName(x.toString());
        if (!untried.isEmpty()) closeLines << tr("Not tried: the weights of %1.").arg(untried.join(QStringLiteral(", "))).toHtmlEscaped();
    }
    if (const QString boost = launchBoost(); !boost.isEmpty())
        order << reportList_->remark(QStringLiteral("boost"), tr("For games it also proposes a launch boost: %1. It is saved with the preset.").arg(boost).toHtmlEscaped());
    if (part(order, QStringLiteral("close"), tr("Close calls"), int(report_.d.value("sensitivity").toArray().size()), &Page::openClose_)) order << passage(QStringLiteral("close") + QLatin1Char('+'), closeLines);
    if (part(order, QStringLiteral("placed"), tr("In place already"), int(placedLines.size()), &Page::openPlaced_)) order << passage(QStringLiteral("placed") + QLatin1Char('+'), placedLines);
    if (part(order, QStringLiteral("left"), tr("Not possible here, and why"), int(leftLines.size()), &Page::openLeft_)) order << passage(QStringLiteral("left") + QLatin1Char('+'), leftLines);
}

/// Weighed estimates the plan does not hold. Returns their keys.
QSet<QString> Page::addByHand(QList<QWidget *> &order, const Proposal &p) {
    QSet<QString> advised;
    QList<std::pair<const Row *, QJsonObject>> hand;
    int unknown = 0;  // rules nothing can put a size to
    for (const auto &v : report_.d.value("advice").toArray()) {
        const QJsonObject a = v.toObject();
        const QString to = a.value("to").toString();
        const Row *r = tab_->row(a.value("key").toString());
        if (!r || !r->available || !r->home.isEmpty() || (r->current == to && picked_.value(r->key) != to) || !tab_->validFor(*r, to)) continue;
        advised.insert(r->key);
        unknown += effectadvice::effects(a.value("effects").toObject()).isEmpty();
        hand.append({r, a});
    }
    if (part(order, QStringLiteral("hand"), tr("You can try by hand"), int(hand.size()), &Page::openByHand_)) {
        order << passage(QStringLiteral("hand+"), {(unknown == hand.size() ? tr("Autotune cannot tell whether this goal gains from these, so it leaves them to you. Press a value to choose it.")
            : unknown ? tr("Autotune leaves these to you: some are researched estimates, not measurements, and of others it cannot tell whether this goal gains. Press a value to choose it.")
                      : tr("These are researched estimates, not measurements, and Autotune leaves them to you. Press a value to choose it.")).toHtmlEscaped()});
        for (const auto &[r, a] : std::as_const(hand)) {
            const QJsonObject effects = a.value("effects").toObject();
            const QString note = workloadnote::note(p.unneeded.value(r->key));  // says more than that it cannot be told
            QStringList why{note.isEmpty() ? effectadvice::verdict(a) : note, effectadvice::effects(effects)};
            why.removeAll(QString());
            order << offered(p, *r, a.value("to").toString(), why.join(QStringLiteral(" · ")), effects);
        }
    }
    return advised;
}

/// What the goal has no use for, by the reason. What is offered above or in place already needs no explaining.
/// Returns the keys it explains.
QSet<QString> Page::addUnneeded(QList<QWidget *> &order, const Proposal &p, const QSet<QString> &advised) {
    QStringList whys;
    QHash<QString, QList<QJsonObject>> byWhy;
    QSet<QString> explained;
    for (const auto &v : report_.d.value("skipped").toArray()) {
        const QJsonObject s = v.toObject();
        const QString key = s.value("key").toString(), why = workloadnote::leftWhy(s);
        const Row *r = tab_->row(key);
        if (!p.unneeded.contains(key) || advised.contains(key) || !r || !r->available
            || (s.value("code").toString() == QLatin1String("uncertain") && r->current == text(s.value("value")) && !picked_.contains(key))) continue;
        explained.insert(key);
        if (!byWhy.contains(why)) whys << why;
        byWhy[why] << s;
    }
    if (part(order, QStringLiteral("unneeded"), tr("Left out for this goal, and why"), int(explained.size()), &Page::openUnneeded_))
        for (const QString &why : std::as_const(whys)) {
            QStringList lines{QStringLiteral("<i>%1</i>").arg(why.toHtmlEscaped())};
            QList<QJsonObject> valued;
            for (const QJsonObject &s : std::as_const(byWhy[why])) {
                const QString key = s.value("key").toString(), to = text(s.value("value"));
                if (to.isEmpty() || (tab_->row(key)->current == to && picked_.value(key) != to)) lines << settingLine(key, {}, workloadnote::note(s)); else valued << s;
            }
            order << passage(QStringLiteral("unneeded+") + why, lines);
            for (const QJsonObject &s : std::as_const(valued)) order << offered(p, *tab_->row(s.value("key").toString()), text(s.value("value")), workloadnote::note(s), {});
        }
    return explained;
}

/// Every other estimate that was weighed for this computer, with what became of it.
void Page::addWeighed(QList<QWidget *> &order, const Proposal &p, const QSet<QString> &told) {
    QList<QJsonObject> weighed;
    int stockBest = 0;
    for (const auto &v : report_.d.value("estimates").toObject().value("rows").toArray()) {
        const QJsonObject e = v.toObject();
        const QString key = e.value("key").toString();
        const Row *r = tab_->row(key);
        if (!r || p.values.contains(key) || told.contains(key) || (r->current == e.value("to").toString() && picked_.value(key) != r->current)) continue;
        if (e.value("u").toDouble() > 0) weighed << e; else ++stockBest;
    }
    if (part(order, QStringLiteral("weighed"), tr("Estimates weighed and left out"), int(weighed.size()) + stockBest, &Page::openWeighed_)) {
        for (const QJsonObject &e : std::as_const(weighed)) order << offered(p, *tab_->row(e.value("key").toString()), e.value("to").toString(), effectadvice::verdict(e), e.value("effects").toObject());
        if (stockBest) order << reportList_->remark(QStringLiteral("weighed+"), tr("For %n more, the stock value is the best one for these weights.", nullptr, stockBest).toHtmlEscaped());
    }
}

void Page::aboutReport() {
    askNeed();
    const QJsonArray others = report_.d.value("alternatives").toArray();
    const bool idle = !tab_->autoRunning_ && !tab_->busy_;
    const Shown plan = resolve(reportPlan());
    QString print = QStringLiteral("%1|%2|%3|%4|%5|%6|%7").arg(goal_).arg(report_.when).arg(balanceIndex_).arg(idle).arg(table_.isEmpty()).arg(int(forecast_.state)).arg(QString::fromUtf8(forecast_.key));
    for (const Change &c : plan.changes) print += QLatin1Char('|') + c.key + QLatin1Char('=') + text(c.from) + QLatin1Char('>') + text(c.to);
    if (print == reportSideSignature_) return;
    reportSideSignature_ = print;
    const Refill refill(reportAbout_, goal_);
    reportNote_->clear();
    if (report_.d.isEmpty()) {
        caption(reportAbout_, tr("What will happen"));
        words(reportAbout_, tr("1. The proposal is worked out. This only reads.\n2. You look at the changes and switch off what you do not want.\n3. Apply writes them, the risky ones for 20 seconds at first. Without your answer those go back."));
        return;
    }
    if (const QString direct = workloadnote::goal(report_.d, "direct"); !direct.isEmpty()) {
        caption(reportAbout_, tr("What this goal is for"));
        words(reportAbout_, direct)->setTextFormat(Qt::PlainText);
        if (const QString side = workloadnote::goal(report_.d, "indirect"); !side.isEmpty()) words(reportAbout_, tr("On the side: %1").arg(side), "muted")->setTextFormat(Qt::PlainText);
    }
    if (!plan.changes.isEmpty()) aboutWaiting(reportAbout_, plan, tr("What it does to the weights"));
    caption(reportAbout_, tr("Would you like another balance?"));
    const auto add = [this](int index, const QString &name, const QJsonObject &predicted, int changes) {
        const QString detail = predicted.isEmpty() ? QString() : effectwords::character(effectwords::read(predicted));
        auto *k = new tunerail::Key(index < 0 ? QStringLiteral("check") : name.contains(tr("memory")) ? QStringLiteral("memory") : QStringLiteral("sliders"));
        k->setEntry({name, detail, changes > 0 ? QString::number(changes) : QString(), {}, {}});
        if (changes > 0) k->setToolTip(name + QStringLiteral(" · ") + detail + QStringLiteral(" · ") + tr("%n different", nullptr, changes));
        k->setChecked(index == balanceIndex_);
        connect(k, &QPushButton::clicked, this, [this, index] {
            taken_ = carried(taken_, reportValues(), valuesOf(report_.d, index));
            balanceIndex_ = index;
            update_();
        });
        reportAbout_->addWidget(k);
    };
    add(-1, tr("The proposal"), report_.d.value("predicted").toObject(), 0);
    for (int i = 0; i < others.size(); ++i) {
        const QJsonObject o = others.at(i).toObject();
        const QString label = o.value("label").toString();
        const QString name = label.startsWith(QLatin1String("More performance")) ? tr("More performance") : label.startsWith(QLatin1String("Leaner memory")) ? tr("Less memory")
                             : label.startsWith(QLatin1String("Cooler")) || label.contains(QLatin1String("power"), Qt::CaseInsensitive) ? tr("Cooler and quieter") : label.section(QStringLiteral(" ("), 0, 0);
        add(i, name, o.value("predicted").toObject(), int(o.value("changes").toArray().size()));
    }
    const auto action = [&](const QString &name, const char *glyph, const QString &tip, bool on, const std::function<void()> &then) {
        QPushButton *k = key(name, glyph);
        k->setToolTip(tip);
        k->setEnabled(on);
        connect(k, &QPushButton::clicked, this, then);
        reportAbout_->addSpacing(theme::GAP_XS);
        reportAbout_->addWidget(k);
    };
    if (others.isEmpty()) {
        const bool explorable = !report_.request.isEmpty();
        words(reportAbout_, explorable ? tr("The quick search left the other balances out.") : tr("No other balance was worked out. A deeper search finds them."), "muted");
        if (explorable) action(tr("Explore…"), "compare", tr("Works out the other balances and the close calls for this proposal. This only reads."), idle, [this] {
            tab_->exploreReq_ = report_.request;
            tab_->autoOptions_ = report_.options;
            tab_->runAutotune(true);
            updateSoon();
        });
    } else if (balanceIndex_ >= 0 && balanceIndex_ < others.size()) {
        action(tr("Use these weights"), "save", tr("Saves the weights of this balance for the goal and works the proposal out again. “Weights” changes them back."), idle,
               [this, weights = others.at(balanceIndex_).toObject().value("weights").toObject()] {
            OptimizeTab::storeAutotuneWeights(goal_, weights);
            tab_->runAutotune();
            updateSoon();
        });
    }
    action(tr("Full report…"), "note", tr("Evidence, notes and limits, confidence, scores of every value, risks and predictions."), true, [this] { tab_->showAutotuneReport(report_.d, {}, true); });
    if (table_.isEmpty()) reportNote_->setText(tr("Nothing was measured on this computer, so everything here rests on rules.").toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("c"), tr("Calibrate…")));
    else if (const QString note = needNote(); !note.isEmpty()) reportNote_->setText(note.toHtmlEscaped() + QLatin1Char(' ') + linked(QStringLiteral("c"), tr("Calibrate…")));
}

void Page::askNeed() {
    if (report_.d.isEmpty() || table_.isEmpty() || !seen() || calibrating()) return;
    signature();
    if (needStamp_ == signatureStamp_) return;
    needStamp_ = signatureStamp_;
    const QString program = CalibrationDialog::Setup().program;
    if (!QFileInfo(program).isExecutable()) return;
    // Judged by the model: seconds on a long log. Not a child of the page, which would wait for it when it closes.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    connect(p, &QProcess::finished, p, &QObject::deleteLater);
    connect(p, &QProcess::errorOccurred, p, [p](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) p->deleteLater(); });
    connect(this, &QObject::destroyed, p, [p] { p->kill(); });
    connect(p, &QProcess::finished, this, [this, p, stamp = needStamp_](int code, QProcess::ExitStatus status) {
        if (stamp != needStamp_) return;
        need_ = status == QProcess::NormalExit && code == 0 ? calibrationplan::parse(p->readAllStandardOutput()) : calibrationplan::Plan{};
        reportSideSignature_.clear();
        updateSoon();
    });
    QTimer::singleShot(120000, p, [p] { p->kill(); });
    p->start(program, QStringList{QStringLiteral("--list"), QStringLiteral("--json"), QStringLiteral("--need")} + decisionmargins::calibrationArgs(decisionmargins::settings().value("measured").toDouble()));
}

/// Names the groups that lack data the most, and how many of the proposal's rules a measurement of them could replace.
QString Page::needNote() const {
    QList<const calibrationplan::Group *> groups;
    for (const QString &id : calibrationplan::neediest(need_)) {
        const auto *g = need_.find(id);
        if (const auto lack = calibrationplan::lack(*g); lack == calibrationplan::Lack::Everything || lack == calibrationplan::Lack::Most) groups << g;
    }
    if (groups.isEmpty()) return {};
    std::stable_sort(groups.begin(), groups.end(), [](const auto *a, const auto *b) { return a->need > b->need; });
    groups = groups.mid(0, 2);
    QSet<QString> rules;
    for (const auto &v : report_.d.value("decisions").toArray())
        if (const QJsonObject d = v.toObject(); d.value("source").toString() == QLatin1String("structural")) rules.insert(d.value("key").toString());
    int replaceable = 0;
    for (const auto *g : std::as_const(groups)) for (const auto &k : g->keys) replaceable += rules.contains(k.key);
    const QString first = CalibrationDialog::groupName(groups.first()->id);
    const QString note = tr("There is little data for: %1.").arg(groups.size() == 1 ? first : tr("%1 and %2").arg(first, CalibrationDialog::groupName(groups.last()->id)));
    return replaceable ? note + QLatin1Char(' ') + tr("One more session could put measurements in the place of %n rule(s).", nullptr, replaceable) : note;
}

void Page::fillMeasurements() {
    const QJsonArray games = signature().value("field_summary").toArray();
    gamesList_->clear();
    QList<QWidget *> order;
    for (const auto &entry : games) {
        const QJsonObject o = entry.toObject();
        const QString workload = o.value("workload").toString();
        const auto score = [&o](const char *key) { return autotunereport::frameReduction(o.value(QLatin1String(key)).toObject()); };
        order << new knobs::ScoreRow({o.value("game").toString() + (workload.isEmpty() ? QString() : QStringLiteral(" · ") + workload),
                                      tr("%1 starts without, %2 with the preset").arg(o.value("a").toInt()).arg(o.value("b").toInt()), {score("med"), score("tail"), score("pacing")}}, gamesList_->host());
    }
    if (order.isEmpty()) order << gamesList_->empty(QStringLiteral("pulse"), tr("No game was compared yet. It takes at least two starts without and one with the preset, and their recorded frame times."));
    else order << gamesList_->remark(QStringLiteral("read"), tr("Shorter frame times are better: a number above zero means that the preset helps.").toHtmlEscaped());
    gamesList_->arrange(order);
}

void Page::aboutMeasurements() {
    const int games = int(signature().value("field_summary").toArray().size());
    tell(gamesCount_, games ? tr("%n game(s) compared", nullptr, games) : tr("no game compared yet"));
}

void Page::showCalibration() {
    if (!calibrationReport_) {
        auto *lazy = dynamic_cast<LazyWidget *>(pages_->currentWidget());
        calibrationReport_ = lazy ? qobject_cast<CalibrationReportPage *>(lazy->content()) : nullptr;
        if (!calibrationReport_) return;
        connect(calibrationReport_, &CalibrationReportPage::partChanged, this, &Page::showCalibration);
        int at = 0;
        for (QWidget *w : calibrationReport_->lendFoot()) { calibrationFoot_->insertWidget(at++, w); w->show(); }
    }
    const tunerail::Key *k = goals_->find(QStringLiteral("#1"));
    tell(calibrationRuns_, k ? k->entry().detail : QString());
    const auto [asks, tells] = calibrationReport_->part();
    tell(calibrationAsk_, asks);
    tell(calibrationTells_, tells);
}

// ── Presets ─────────────────────────────────────────────────────────────────

QWidget *Page::buildPresets() {
    presetKeys_ = new tunerail::Side;
    left_->addWidget(presetKeys_);
    right_->addWidget(sidePanel(presetAbout_));
    against_ = new Segments({tr("Against now"), tr("Against stock")}, [this](int) { fillPreset(); });
    slot_->addWidget(against_);
    presetHeads_ = new knobs::Heads(knobs::Heads::Reasons);
    presetList_ = new knobs::List;
    return listPage(presetHeads_, presetList_);
}

QStringList Page::scenesUsing(const QString &name) const {
    QStringList out;
    for (const QString &scene : scenes::names())
        if (const auto s = scenes::load(scene); s && s->tuning.kind == scenes::Choice::Profile && s->tuning.name == name) out << scene;
    return out;
}

void Page::fillPresets() {
    const QString active = tab_->state_.value("active").toBool() ? tab_->state_.value("preset").toString() : QString();
    const QString boot = tab_->boot_.value("preset").toString(), game = tab_->gamePreset(), query = knobcatalog::fold(search_->text().trimmed());
    QStringList mine, ready;
    for (const QString &name : tab_->presetNames()) {
        if (!query.isEmpty() && !knobcatalog::fold(name).contains(query)) continue;
        (QFile::exists(OptimizeTab::presetsDir() + QLatin1Char('/') + name + QStringLiteral(".json")) ? mine : ready) << name;
    }
    if (preset_.isEmpty() || (!mine.contains(preset_) && !ready.contains(preset_))) {
        const QStringList all = mine + ready;
        // Nothing runs from a preset: none is shown until one is picked. A search shows its first find.
        preset_ = all.contains(active) ? active : query.isEmpty() || all.isEmpty() ? QString() : all.contains(game) ? game : all.first();
        presetSignature_.clear();
    }
    QMap<QString, QStringList> used;
    for (const QString &scene : scenes::names()) if (const auto s = scenes::load(scene); s && s->tuning.kind == scenes::Choice::Profile) used[s->tuning.name] << scene;
    const int waiting = int(tab_->waitingApprovals(used).size()) + tab_->otherApprovals();
    const auto entry = [&](const QString &name) {
        tunerail::Entry e{name, tr("%n setting(s)", nullptr, int(tab_->presetObject(name).value("values").toObject().size())), {}, name == active ? tr("active") : QString(), {}};
        if (used.contains(name)) e.marks << QStringLiteral("overview");
        if (name == game) e.marks << QStringLiteral("play");
        if (name == boot && !tab_->boot_.isEmpty()) e.marks << QStringLiteral("power");
        return e;
    };
    // Values written at boot under a name that is no preset (any more): they have no page with a switch.
    const QJsonObject bootValues = tab_->boot_.value("values").toObject();
    const bool stray = !bootValues.isEmpty() && !tab_->presetNames().contains(boot);
    const QString print = (mine + QStringList{QStringLiteral("|")} + ready).join(QLatin1Char('\n')) + QString::number(waiting) + (stray ? boot + QString::number(bootValues.size()) : QString());
    if (print != presetKeysSignature_) {
        presetKeysSignature_ = print;
        presetKeys_->clear();
        const auto add = [&](const QString &name, const QStringList &names, const char *glyph) {
            if (names.isEmpty()) return;
            presetKeys_->caption(name);
            for (const QString &n : names)
                connect(presetKeys_->key(n, QString::fromLatin1(glyph), entry(n)), &QPushButton::clicked, this, [this, n] { preset_ = n; presetSignature_.clear(); update_(); Q_EMIT tab_->moved(); });
        };
        add(tr("Mine"), mine, "star");
        add(tr("Ready-made"), ready, "archive");
        if (waiting || stray) presetKeys_->line();
        if (stray) {
            const QString called = boot.isEmpty() ? tr("unnamed") : boot;
            auto *k = presetKeys_->key(QStringLiteral("#boot"), QStringLiteral("power"), {tr("Written at every boot"), called + QStringLiteral(" · ") + tr("%n setting(s)", nullptr, int(bootValues.size())), {}, {}, {}});
            k->setToolTip(tr("“%1” is written at every boot and is no preset of this list. Press to stop it.").arg(called));
            connect(k, &QPushButton::clicked, this, [this, called] {
                presetKeys_->mark(preset_);
                if (!tab_->busy_ && ask(this, tr("Written at every boot"), tr("“%1” is written at every start of the system. Stop writing it? The values that run now stay.").arg(called), tr("Stop writing at boot"))) setBoot(false);
            });
        }
        if (waiting) {
            connect(presetKeys_->key(QStringLiteral("#waiting"), QStringLiteral("shield"), {tr("Waiting for approval"), {}, QString::number(waiting), {}, {}}), &QPushButton::clicked, this, [this] { presetKeys_->mark(preset_); Q_EMIT tab_->waitingApprovalsRequested(); });
        }
    }
    for (const QString &name : mine + ready) if (tunerail::Key *k = presetKeys_->find(name)) k->setEntry(entry(name));
    presetKeys_->mark(preset_);
}

/// The whole preset: afterwards the system is exactly this, on the pages of System tools too.
Plan Page::presetPlan(const QString &name, bool editing) const {
    Plan plan;
    if (name.isEmpty()) return plan;
    const auto preset = tab_->presetObject(name);
    auto values = preset.value("values").toObject();
    // Named writes use the approved copy. Editing must still expose all submitted values.
    QByteArray record;
    if (!editing && OptimizeTab::storeFresh(name, preset, &record))
        values = QJsonDocument::fromJson(record).object().value("values").toObject();
    if (values.isEmpty()) return plan;
    plan.kind = Plan::Replace;
    plan.preset = name;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        const Row *r = tab_->row(it.key());
        plan.targets.append({it.key(), r ? typed(*r, OptimizeTab::ccdRole(it.key()) ? tab_->canonicalCcd(text(it.value())) : text(it.value())) : it.value()});
    }
    return plan;
}

void Page::fillPreset() {
    if (preset_.isEmpty()) {
        aboutPreset();
        presetSignature_.clear();
        presetHeads_->hide();
        const bool searched = !search_->text().trimmed().isEmpty();
        presetList_->arrange({presetList_->empty(QStringLiteral("archive"), searched ? tr("No preset has this name.") : tr("No preset is loaded"),
                                                 searched ? QString() : tr("Pick one from the list to see what it changes."))});
        return;
    }
    const bool stock = against_->index() == 1;
    Shown s = resolve(presetPlan(preset_));
    if (s.plan.kind != Plan::Replace) {
        presetLine_ = tr("No applicable values");
        aboutPreset();
        presetSignature_.clear();
        presetHeads_->hide();
        presetList_->arrange({presetList_->empty("archive", presetLine_, tr("Check the saved preset and its approval."))});
        return;
    }
    const int waiting = int(s.changes.size());
    if (stock) {
        for (auto &live : s.system) { live.now = live.stock; live.changed = false; }
        s.missing.clear();
        s.changes = tuneplan::changes(s.plan, s.system, &s.missing);
    }
    const int held = int(s.plan.targets.size());
    presetLine_ = !s.missing.isEmpty() && s.changes.isEmpty() ? tr("Some settings unavailable") : stock ? tr("%n setting(s) away from stock", nullptr, int(s.changes.size())) : waiting ? tr("%n setting(s) differ from now", nullptr, waiting) : tr("This is how the computer runs now");
    aboutPreset();
    QStringList signature{preset_, QString::number(stock), QString::number(table_.size()), QString::number(held)};
    signature << s.missing;
    for (const Change &c : std::as_const(s.changes)) signature << c.key + QLatin1Char('=') + text(c.from) + QLatin1Char('>') + text(c.to);
    const QString print = signature.join(QLatin1Char('\n'));
    if (print == presetSignature_) return;
    presetSignature_ = print;
    presetHeads_->setVisible(!s.changes.isEmpty());
    presetHeads_->setMissing(table_.isEmpty(), [this] { tab_->openCalibration(false); });
    presetList_->setSubject(preset_);
    presetList_->clear();
    QList<QWidget *> order;
    QSet<QString> named;
    for (const auto &t : std::as_const(s.plan.targets)) named.insert(t.key);
    bool back = false;
    for (const Change &c : std::as_const(s.changes)) {
        if (!named.contains(c.key) && !std::exchange(back, true)) order << presetList_->caption(tr("Not in this preset, so back to stock"));
        const Row *r = tab_->row(c.key);
        knobs::ChangeFace f;
        f.key = c.key;
        f.title = titleOf(c.key);
        f.from = c.unknown ? tr("unknown") : shownOf(c.key, c.from);
        f.to = c.to.isNull() || c.to.isUndefined() ? tr("stock") : shownOf(c.key, c.to);
        f.why = r ? brief(*r) : QString();
        f.caution = c.risky();
        f.known = known(c.key, text(c.to), r ? stockOf(*r) : QString());
        auto *w = new knobs::ChangeRow(f, false, presetList_->host());
        connect(w, &QAbstractButton::clicked, this, [this, key = c.key] { reveal(key); });
        order << w;
    }
    int covered = 0;
    for (const auto &t : std::as_const(s.plan.targets)) covered += s.system.value(t.key).available && s.system.value(t.key).shadowed && !s.missing.contains(t.key);
    const int same = held - covered - int(s.missing.size()) - int(std::count_if(s.changes.cbegin(), s.changes.cend(), [&named](const Change &c) { return named.contains(c.key); }));
    QStringList rest;
    if (same > 0) rest << (stock ? tr("%n more setting(s) of this preset have the stock value.", nullptr, same) : tr("%n more setting(s) already have the value of this preset.", nullptr, same));
    if (covered) rest << tr("%n setting(s) of this preset are decided by another one in it.", nullptr, covered);
    if (!s.missing.isEmpty()) rest << tr("Unavailable: %1").arg(s.missing.join(", "));
    if (order.isEmpty() && held > 0) order << presetList_->empty(QStringLiteral("check"), !s.missing.isEmpty() ? tr("Some settings are unavailable") : stock ? tr("Everything in this preset is the stock value.") : tr("Every value of this preset is in place."), covered || !s.missing.isEmpty() ? rest.mid(same > 0).join(QLatin1Char(' ')) : QString());
    else if (!rest.isEmpty()) order << presetList_->remark(QStringLiteral("rest"), rest.join(QLatin1Char('\n')).toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
    presetList_->arrange(order);
}

/// What a comparison with stock found: in a word, then in a sentence.
static QString found(const QJsonObject &v, const char **tone) {
    switch (tunehistory::verdict(v)) {
    case tunehistory::Verdict::Unfinished: *tone = theme::WARN; return Page::tr("Not finished");
    case tunehistory::Verdict::Better: *tone = theme::OK; return Page::tr("Proven");
    case tunehistory::Verdict::Worse: *tone = theme::DANGER; return Page::tr("Made it worse");
    case tunehistory::Verdict::Same: break;
    }
    *tone = theme::FG_DIM;
    return Page::tr("No difference found");
}
static QString foundIn(const QJsonObject &v, const QString &when) {
    const QString goal = Page::goalName(v.value("goal").toString());
    switch (tunehistory::verdict(v)) {
    case tunehistory::Verdict::Unfinished: return Page::tr("The last measurement (%1) did not finish.").arg(when);
    case tunehistory::Verdict::Better: return Page::tr("Better than stock for %1, measured %2.").arg(goal, when);
    case tunehistory::Verdict::Worse: return Page::tr("Worse than stock for %1, measured %2.").arg(goal, when);
    case tunehistory::Verdict::Same: break;
    }
    return Page::tr("Measured %1 for %2: no difference from stock that can be relied on.").arg(when, goal);
}

/// The last comparison with stock that measured exactly these values.
QString Page::proof(const QString &name, const QJsonObject &preset, QString *title, const char **tone) const {
    *tone = theme::FG_DIM;
    const QJsonArray records = signature().value("verify").toArray();
    const QJsonObject values = preset.value("values").toObject();
    for (qsizetype i = records.size() - 1; i >= 0; --i) {
        const QJsonObject v = records.at(i).toObject();
        if (v.value("preset").toString() != name || !sameVerificationValues(v.value("verified_values").toObject(), values)) continue;
        const QString when = ago(qint64(v.value("t").toDouble()));
        *title = found(v, tone);
        return foundIn(v, when);
    }
    *title = tr("Not measured yet");
    return tr("Four rounds of stock and preset in turn show whether it helps.");
}

void Page::withPreset(const std::function<void()> &then) {
    whenUnlocked([this, then, name = preset_, preset = tab_->presetObject(preset_)] {
        if (tab_->busy_ || !trial_.isEmpty() || calibrating()) {
            say(tr("Wait for the current operation to finish."), theme::WARN, 10000);
            return;
        }
        if (name.isEmpty() || name != preset_ || preset != tab_->presetObject(name)) {
            say(tr("The selected preset changed. Review it and try again."), theme::WARN, 10000);
            return;
        }
        if (tab_->presetCombo_->findData(name) < 0) tab_->reloadPresets(name);
        tab_->presetCombo_->setCurrentIndex(tab_->presetCombo_->findData(name));
        if (tab_->presetCombo_->currentData().toString() == name) then();
        else say(tr("The preset is no longer available."), theme::WARN, 10000);
    });
}

void Page::aboutPreset() {
    const QJsonObject preset = tab_->presetObject(preset_);
    const bool user = QFile::exists(OptimizeTab::presetsDir() + QLatin1Char('/') + preset_ + QStringLiteral(".json"));
    const bool atBoot = !tab_->boot_.isEmpty() && tab_->boot_.value("preset").toString() == preset_, games = !preset_.isEmpty() && tab_->gamePreset() == preset_;
    const QStringList used = scenesUsing(preset_);
    bool fresh = false;
    const QString badge = tab_->approvalBadge(preset_, &fresh);
    const QString why = presetapprovals::reason(preset_);
    QStringList omitted;
    QByteArray record;
    if (fresh && OptimizeTab::storeFresh(preset_, preset, &record)) {
        const auto approved = QJsonDocument::fromJson(record).object().value("values").toObject();
        const auto submitted = preset.value("values").toObject();
        for (const auto &key : submitted.keys())
            if (!approved.contains(key)) omitted << key + " = " + text(submitted.value(key));
    }
    QString proofTitle;
    const char *tone = nullptr;
    const QString proofText = proof(preset_, preset, &proofTitle, &tone);
    const bool idle = !tab_->busy_ && trial_.isEmpty() && !calibrating();
    QString said = preset.value("summary").toString();
    if (tab_->isBuiltin(preset_)) said = QCoreApplication::translate("OptimizeTab", said.toUtf8().constData());
    const QString print = QStringList{preset_, presetLine_, said, QString::number(user), QString::number(atBoot), QString::number(games), used.join(QLatin1Char(',')), badge, QString::number(fresh),
                                      why, omitted.join(", "), proofTitle, proofText, QString::number(idle), QString::number(preset.value("values").toObject().size())}.join(QLatin1Char('|'));
    if (print == presetSideSignature_) return;
    presetSideSignature_ = print;
    const Refill refill(presetAbout_, preset_);
    if (preset.isEmpty()) { presetAbout_->addStretch(1); return; }
    head(presetAbout_, user ? QStringLiteral("star") : QStringLiteral("archive"), preset_, presetLine_);
    if (!said.isEmpty()) words(presetAbout_, said)->setTextFormat(Qt::PlainText);
    caption(presetAbout_, tr("Where it is used"));
    const auto toggle = [&](const QString &name, bool on, const QString &tip, const std::function<void(bool)> &then) {
        auto *box = new QCheckBox(name);
        box->setChecked(on);
        box->setEnabled(idle);
        box->setToolTip(tip);
        // The check mark follows what was really stored: a refusal leaves it as it was.
        connect(box, &QCheckBox::clicked, this, [this, box, on, then](bool wanted) { box->setChecked(on); presetSideSignature_.clear(); then(wanted); });
        presetAbout_->addWidget(box);
    };
    toggle(tr("Written at every boot"), atBoot, tr("Stored for the start of the system. Asks for the administrator password."), [this](bool on) { setBoot(on); });
    toggle(tr("When a game starts"), games, tr("Applied when the first game starts, and taken back when the last one closes."), [this](bool) { withPreset([this] { tab_->useForGames(); updateSoon(); }); });
    if (used.isEmpty()) words(presetAbout_, tr("No scene uses it."));
    else caption(presetAbout_, tr("Scenes"));
    for (const QString &scene : used) {
        QLabel *l = words(presetAbout_, scene.toHtmlEscaped() + QStringLiteral(" · ") + linked(QStringLiteral("scene:") + QString::fromLatin1(QUrl::toPercentEncoding(scene)), tr("Open")));
        l->setTextFormat(Qt::RichText);
        connect(l, &QLabel::linkActivated, this, &Page::link);
    }

    caption(presetAbout_, tr("Does it help?"));
    words(presetAbout_, QStringLiteral("<b style='color:%1'>%2</b><br>%3").arg(QLatin1String(tone), proofTitle.toHtmlEscaped(), proofText.toHtmlEscaped()))->setTextFormat(Qt::RichText);
    auto *measure = key(proofTitle == tr("Not measured yet") ? tr("Measure…") : tr("Measure again…"), "curve");
    measure->setEnabled(idle && fresh && omitted.isEmpty());
    measure->setToolTip(fresh && omitted.isEmpty() ? QString() : tr("Measurement requires an approved preset without exclusions."));
    connect(measure, &QPushButton::clicked, this, [this] { withPreset([this] { tab_->loadedPreset_ = preset_; tab_->verifyPreset(preset_); updateSoon(); }); });
    presetAbout_->addSpacing(theme::GAP_XS);
    presetAbout_->addWidget(measure);

    caption(presetAbout_, tr("Approval"));
    if (!omitted.isEmpty())
        words(presetAbout_, tr("Excluded from the approved copy: %1").arg(omitted.join(", ")))->setTextFormat(Qt::PlainText);

    if (fresh && omitted.isEmpty() && presetapprovals::status(preset_, record) == presetapprovals::CopyStatus::Current)
        words(presetAbout_, tr("Approved: it can be applied without the PIN, by scenes and by game mode."));
    else {
        if (omitted.isEmpty()) words(presetAbout_, badge.isEmpty() ? tr("Not approved yet. Scenes and game mode apply approved presets only.") : why.isEmpty() ? badge : why)->setTextFormat(Qt::PlainText);
        auto *approve = key(tr("Approve…"), "shield");
        approve->setEnabled(idle);
        connect(approve, &QPushButton::clicked, this, [this] {
            withPreset([this] {
                const QString name = preset_;
                tab_->approvePreset(name, tab_->presetObject(name), [this, name] {
                    say(tr("“%1” is approved.").arg(name).toHtmlEscaped(), theme::OK, 10000);
                    updateSoon();
                });
            });
        });
        presetAbout_->addSpacing(theme::GAP_XS);
        presetAbout_->addWidget(approve);
        presetAbout_->addSpacing(theme::GAP_XS);
    }
    linkWords(presetAbout_, linked(QStringLiteral("check"), tr("Check the approvals again")), this, [this] {
        tab_->presetApprovalCheck_->setProperty("userRequested", true);
        say(tr("Checking preset approvals…"), theme::MUTED, 0);
        Q_EMIT tab_->presetApprovalCheckRequested();
    });
    presetAbout_->addStretch(1);
    auto *copy = key(tr("Copy…"), "copy"), *remove = key(tr("Delete"), "trash");
    copy->setEnabled(idle);
    remove->setEnabled(idle && user);
    remove->setToolTip(user ? QString() : tr("Ready-made presets cannot be deleted."));
    connect(copy, &QPushButton::clicked, this, &Page::copyPreset);
    connect(remove, &QPushButton::clicked, this, [this] { withPreset([this] { tab_->deleteSelected(); presetKeysSignature_.clear(); updateSoon(); }); });
    auto *keys = new QWidget;
    auto *row = new QHBoxLayout(keys);
    row->setContentsMargins(0, 8, 0, 0);
    row->addWidget(copy);
    row->addWidget(remove);
    presetAbout_->addWidget(keys);
}

void Page::copyPreset() {
    const QJsonObject preset = tab_->presetObject(preset_);
    if (preset.isEmpty()) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Copy preset"), tr("Name (letters, digits, space, _ - .):"), QLineEdit::Normal, preset_ + QStringLiteral(" 2"), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    if (!OptimizeTab::validPresetName(name) || tab_->presetNames().contains(name)) { say(tr("This name is taken or cannot be used."), theme::WARN, 10000); return; }
    QString error;
    if (!tab_->writeUserPreset(name, preset, &error)) { say(tr("Could not save: %1").arg(error), theme::DANGER, 0); return; }
    preset_ = name;
    tab_->reloadPresets(name);
    say(tr("“%1” was made. It needs approval before it can be applied.").arg(name), theme::OK, 10000);
    updateSoon();
}

void Page::setBoot(bool on) {
    const QString name = preset_;
    const QJsonObject preset = tab_->presetObject(name), values = preset.value("values").toObject();
    if (on && values.isEmpty()) return;
    if (on) {
        QStringList risky;
        for (const Row &r : std::as_const(tab_->rows_)) if (values.contains(r.key) && r.riskOf(values.value(r.key)) >= tuneplan::High) risky << title(r);
        const QString other = tab_->boot_.value("preset").toString();
        QString question = tr("“%1” is then written early at every start of the system.").arg(name);
        if (!tab_->boot_.isEmpty()) question += QLatin1Char(' ') + tr("It takes the place of “%1”.").arg(other.isEmpty() ? tr("unnamed") : other);
        if (!risky.isEmpty()) question += QStringLiteral("\n\n") + tr("Risky settings are among them: %1. A bad value would be written before you can sign in.").arg(risky.join(QStringLiteral(", ")));
        if (!ask(this, tr("Written at every boot"), question, tr("Write at boot"), !risky.isEmpty())) return;
    }
    const auto boot = tab_->boot_;
    whenUnlocked([this, on, name, preset, values, boot] {
        if (boot != tab_->boot_ || !trial_.isEmpty() || calibrating() ||
            (on && (name != preset_ || preset != tab_->presetObject(name)))) {
            say(tr("The preset or system state changed. Review the startup settings again."), theme::WARN, 10000);
            return;
        }
        const QJsonObject request = on ? QJsonObject{{"op", "set_boot"}, {"values", values}, {"preset", name}, {"storage_targets", preset.value("storage_targets").toObject()}}
                                       : QJsonObject{{"op", "set_boot"}, {"values", QJsonValue::Null}};
        const auto store = [this, on, name](auto &&self, const QJsonObject &request) -> void {
          tab_->runOp(request, tr("Written at every boot"), [this, on, name, request, self](const QJsonObject &reply) {
            if (!reply.value("ok").toBool() && !request.contains("force") && !reply.value("results").toArray().isEmpty()) {
                QStringList refused;
                for (const auto &row : reply.value("results").toArray()) refused << titleOf(row.toObject().value("key").toString());
                QTimer::singleShot(0, this, [this, name, refused, request, self] {
                    if (!ask(this, tr("Written at every boot"), tr("“%1” holds values this computer refuses: %2. Store it without them?").arg(name, refused.join(QStringLiteral(", "))), tr("Store without them"))) return;
                    QJsonObject forced = request;
                    forced["force"] = true;
                    self(self, forced);
                });
            }
            QStringList dropped;
            for (const auto &d : reply.value("dropped").toArray()) dropped << titleOf(d.toObject().value("key").toString());
            if (!reply.value("ok").toBool()) say(tr("Not stored: %1").arg(reply.value("error").toString()), theme::DANGER, 0);
            else if (!dropped.isEmpty()) say(tr("Stored without %1: the safety check refused them.").arg(dropped.join(QStringLiteral(", "))), theme::WARN, 0);
            else say(on ? tr("“%1” is written at every boot.").arg(name) : tr("Nothing is written at boot any more."), theme::OK, 10000);
          });
        };
        store(store, request);
    });
}

// ── History ─────────────────────────────────────────────────────────────────

struct Author { tunehistory::Who who; const char *glyph, *name; };
static constexpr Author AUTHORS[] = {
    {tunehistory::Who::All, "history", QT_TRANSLATE_NOOP("optimizestudio::Page", "Everything")},
    {tunehistory::Who::You, "sliders", QT_TRANSLATE_NOOP("optimizestudio::Page", "You")},
    {tunehistory::Who::Autotune, "curve", QT_TRANSLATE_NOOP("optimizestudio::Page", "Autotune")},
    {tunehistory::Who::Scenes, "overview", QT_TRANSLATE_NOOP("optimizestudio::Page", "Scenes")},
    {tunehistory::Who::Games, "play", QT_TRANSLATE_NOOP("optimizestudio::Page", "Game mode")},
    {tunehistory::Who::Boot, "power", QT_TRANSLATE_NOOP("optimizestudio::Page", "Boot")},
    {tunehistory::Who::Guard, "shield", QT_TRANSLATE_NOOP("optimizestudio::Page", "Taken back by itself")}};

QWidget *Page::buildHistory() {
    authors_ = new tunerail::Side;
    left_->addWidget(authors_);
    authors_->caption(tr("Who changed it?"));
    for (const Author &a : AUTHORS)
        connect(authors_->key(QString::number(int(a.who)), QString::fromLatin1(a.glyph), {tr(a.name), {}, {}, {}, {}}), &QPushButton::clicked, this, [this, who = a.who] { author_ = who; record_ = -1; fillHistory(true); Q_EMIT tab_->moved(); });
    right_->addWidget(sidePanel(recordAbout_));
    technical_ = new ShortKey(tr("Technical details"));
    technical_->setObjectName(QStringLiteral("tuneSlot"));
    glyphs::button(technical_, "terminal");
    auto *menu = new QMenu(technical_);
    menu->addAction(tr("Transaction journal…"), tab_, &OptimizeTab::showTransactionJournal);
    menu->addAction(tr("Last optimization issues…"), this, [this] { link("issues"); });
    menu->addAction(tr("Sources and conflicts…"), tab_, &OptimizeTab::sourceWorkspace);
    menu->addAction(tr("Compare two saved states…"), tab_, &OptimizeTab::showSemanticDiff);
    technical_->setMenu(menu);
    slot_->addWidget(technical_);
    historyHeads_ = new knobs::Heads(knobs::Heads::Events);
    historyList_ = new knobs::List;
    return listPage(historyHeads_, historyList_);
}

void Page::loadHistory() {
    const QFileInfo info(tunehistory::FILE);
    const qint64 stamp = info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0;
    // The comparisons are for the view alone: the band needs only what can be undone, and the file they are in is large.
    const bool compared = view_ == View::History || verifyStamp_ >= 0;
    const QJsonArray verify = compared ? signature().value("verify").toArray() : QJsonArray();
    if (stamp == historyStamp_ && (!compared || verifyStamp_ == signatureStamp_)) return;
    historyStamp_ = stamp;
    if (compared) verifyStamp_ = signatureStamp_;
    // The chosen record moves down when a newer one comes.
    const qint64 when = record_ >= 0 && record_ < history_.size() ? history_.at(record_).when : 0;
    history_ = tunehistory::load();
    tunehistory::addVerifications(history_, verify);
    record_ = -1;
    if (when) for (int i = 0; i < history_.size(); ++i) if (history_.at(i).when == when) { record_ = i; break; }
}

QString Page::recordTitle(const tunehistory::Record &r) const {
    const QString op = r.op;
    if (r.source == QLatin1String("trial")) return tunehistory::declined(r) ? tr("Trial taken back") : tr("Trial ran out");
    if (tunehistory::isVerification(r)) return tr("“%1” compared with stock").arg(r.preset);
    if (tunehistory::crashed(r)) return tr("The computer stopped during a trial");
    if (r.source == QLatin1String("guard")) return tr("The guard took values back");
    if (r.source == QLatin1String("undo")) return tr("Undone");
    if (r.source == QLatin1String("defaults") || op == QLatin1String("restore_defaults")) return tr("Written as at boot");
    if (op == QLatin1String("restore")) return tr("Everything back to stock");
    if (op == QLatin1String("restore_keys")) return tr("Back to stock");
    if (r.source == QLatin1String("boot")) return r.preset.isEmpty() ? tr("Written at boot") : tr("“%1” written at boot").arg(r.preset);
    if (r.source == QLatin1String("game")) return op == QLatin1String("release") || op == QLatin1String("prune") ? tr("Game mode ended") : r.preset.isEmpty() ? tr("Game mode started") : tr("Game mode started with “%1”").arg(r.preset);
    if (r.source == QLatin1String("scene")) return r.preset.isEmpty() ? tr("A scene took the settings back") : tr("A scene applied “%1”").arg(r.preset);
    if (r.source == QLatin1String("autotune")) return tr("Autotune applied");
    return r.preset.isEmpty() ? tr("Changed by hand") : tr("“%1” applied").arg(r.preset);
}
QString Page::recordTag(const tunehistory::Record &r) const {
    if (tunehistory::isVerification(r)) { const char *tone = nullptr; return found(r.measured, &tone); }
    if (r.source == QLatin1String("trial")) return tunehistory::declined(r) ? tr("Taken back") : tr("No answer");
    if (r.source == QLatin1String("guard")) return tr("Taken back automatically");
    if (tunehistory::crashed(r)) return tr("Not written again");
    if (!r.failed.isEmpty()) return tr("%n not applied", nullptr, int(r.failed.size()));
    return r.ok ? r.trial.isEmpty() ? tr("Done") : tr("Tried") : tr("Incomplete");
}

void Page::fillHistory(bool force) {
    QHash<int, int> counts;
    for (const auto &r : std::as_const(history_)) ++counts[int(tunehistory::who(r))];
    for (const Author &a : AUTHORS) if (tunerail::Key *k = authors_->find(QString::number(int(a.who)))) {
        const int n = a.who == tunehistory::Who::All ? int(history_.size()) : counts.value(int(a.who));
        k->setEntry({tr(a.name), {}, n ? QString::number(n) : QString(), {}, {}});
    }
    authors_->mark(QString::number(int(author_)));
    const QString query = knobcatalog::fold(search_->text().trimmed());
    const QString print = QStringLiteral("%1|%2|%3|%4|%5").arg(historyStamp_).arg(verifyStamp_).arg(int(author_)).arg(query, QDate::currentDate().toString(Qt::ISODate));
    if (force || print != historySignature_) {
        historySignature_ = print;
        historyList_->clear();
        QList<QWidget *> order;
        QDate day;
        int first = -1;
        bool listed = false;
        for (int i = 0; i < history_.size(); ++i) {
            const auto &r = history_.at(i);
            if (author_ != tunehistory::Who::All && tunehistory::who(r) != author_) continue;
            QStringList names;
            for (const auto &c : r.changes) names << titleOf(c.key);
            if (names.isEmpty()) for (const auto &x : r.failed) names << titleOf(x.value("key").toString());
            if (!query.isEmpty() && !knobcatalog::fold(recordTitle(r) + QLatin1Char(' ') + names.join(QLatin1Char(' '))).contains(query)
                && std::none_of(r.changes.cbegin(), r.changes.cend(), [&](const auto &c) { return knobcatalog::fold(c.key).contains(query); })
                && std::none_of(r.failed.cbegin(), r.failed.cend(), [&](const auto &x) { return knobcatalog::fold(x.value("key").toString() + QLatin1Char(' ') + titleOf(x.value("key").toString())).contains(query); })) continue;
            const QDateTime when = QDateTime::fromSecsSinceEpoch(r.when);
            if (when.date() != day) {
                day = when.date();
                const qint64 since = day.daysTo(QDate::currentDate());
                order << historyList_->caption(since == 0 ? tr("Today") : since == 1 ? tr("Yesterday") : QLocale(i18n::effective()).toString(day, QStringLiteral("d MMMM yyyy")));
            }
            knobs::EventFace f;
            f.time = when.toString(QStringLiteral("HH:mm"));
            f.glyph = QStringLiteral("sliders");
            for (const Author &a : AUTHORS) if (a.who == tunehistory::who(r)) f.glyph = QString::fromLatin1(a.glyph);
            f.title = recordTitle(r);
            f.detail = tunehistory::isVerification(r) ? tr("Measured for %1").arg(goalName(r.measured.value("goal").toString())) : r.changes.isEmpty() ? (r.failed.isEmpty() ? tr("nothing changed") : tr("nothing changed: %1").arg(names.mid(0, 4).join(QStringLiteral(", ")))) : tr("%n setting(s): %1", nullptr, int(names.size())).arg(names.mid(0, 4).join(QStringLiteral(", ")) + (names.size() > 4 ? QStringLiteral("…") : QString()));
            f.tag = recordTag(r);
            f.tone = !r.failed.isEmpty() || !r.ok || r.source == QLatin1String("trial") || r.source == QLatin1String("guard") ? knobs::EventFace::Warn : knobs::EventFace::Good;
            if (tunehistory::isVerification(r)) {
                const auto v = tunehistory::verdict(r.measured);
                f.glyph = QStringLiteral("curve");
                f.tone = v == tunehistory::Verdict::Better ? knobs::EventFace::Good : v == tunehistory::Verdict::Same ? knobs::EventFace::Plain : knobs::EventFace::Warn;
            }
            auto *w = new knobs::EventRow(f, historyList_->host());
            w->setProperty("record", i);
            if (first < 0) first = i;
            listed = listed || i == record_;
            connect(w, &QAbstractButton::clicked, this, [this, i] {
                record_ = i;
                for (QAbstractButton *b : historyList_->host()->findChildren<QAbstractButton *>(Qt::FindDirectChildrenOnly))
                    if (b->property("record").isValid()) static_cast<knobs::EventRow *>(b)->setChosen(b->property("record").toInt() == record_);
                aboutRecord();
                if (rightPanel_->isHidden()) showSide(nullptr);
            });
            order << w;
        }
        if (!listed) record_ = first;  // the panel at the right tells of an entry of the list
        for (QWidget *w : std::as_const(order)) if (w->property("record").isValid()) static_cast<knobs::EventRow *>(w)->setChosen(w->property("record").toInt() == record_);
        historyHeads_->setVisible(!order.isEmpty());
        if (order.isEmpty()) order << historyList_->empty(QStringLiteral("history"), history_.isEmpty() ? tr("Nothing was changed yet. Every change of these settings is noted here, whoever makes it.") : tr("Nothing here for this choice."));
        historyList_->arrange(order);
    }
    aboutRecord();
}

void Page::aboutRecord() {
    const bool some = record_ >= 0 && record_ < history_.size();
    const bool idle = !tab_->busy_ && trial_.isEmpty();
    const QString print = QStringLiteral("%1|%2|%3|%4|%5").arg(historyStamp_).arg(verifyStamp_).arg(record_).arg(idle).arg(tab_->rows_.size());
    if (print == recordSignature_) return;
    recordSignature_ = print;
    const Refill refill(recordAbout_, QString::number(record_));
    if (some) {
        const auto &r = history_.at(record_);
        QString glyph = QStringLiteral("sliders");
        for (const Author &a : AUTHORS) if (a.who == tunehistory::who(r)) glyph = QString::fromLatin1(a.glyph);
        if (tunehistory::isVerification(r)) glyph = QStringLiteral("curve");
        head(recordAbout_, glyph, recordTitle(r), QLocale(i18n::effective()).toString(QDateTime::fromSecsSinceEpoch(r.when), QStringLiteral("d MMMM yyyy HH:mm")));
        if (r.source == QLatin1String("trial")) words(recordAbout_, tunehistory::declined(r) ? tr("The new values were tried and not kept, so the old ones were written back.")
                                                                      : tr("Nobody confirmed the new values within the time of the trial, so the old ones were written back."));
        if (tunehistory::isVerification(r)) {
            const char *tone = nullptr;
            const QString said = found(r.measured, &tone);
            words(recordAbout_, QStringLiteral("<b style='color:%1'>%2</b><br>%3").arg(QLatin1String(tone), said.toHtmlEscaped(), foundIn(r.measured, ago(r.when)).toHtmlEscaped()))->setTextFormat(Qt::RichText);
            const int rounds = r.measured.value("rounds").toInt(), planned = r.measured.value("planned_rounds").toInt();
            if (planned > 0) fact(recordAbout_, tr("Rounds measured"), tr("%1 of %2").arg(rounds).arg(planned), true);
            words(recordAbout_, tr("Stock and the preset ran in turn. Afterwards the settings were put back as they were."), "muted");
        }
        if (r.source == QLatin1String("guard")) words(recordAbout_, r.reason.isEmpty() ? tr("Every program had to wait too long after the change, so the values were taken back.") : r.reason)->setTextFormat(Qt::PlainText);
        if (tunehistory::crashed(r)) words(recordAbout_, tr("The computer did not shut down properly while these values were being tried. They may have been the reason, so they were not written again."));
        if (!r.failed.isEmpty()) caption(recordAbout_, tr("Not applied"));
        failures(recordAbout_, r.failed);
        if (!r.changes.isEmpty()) caption(recordAbout_, tr("What changed"));
        for (const auto &c : r.changes.mid(0, 60)) fact(recordAbout_, titleOf(c.key), QStringLiteral("%1 → %2").arg(c.from.isNull() ? tr("unknown") : shownOf(c.key, c.from), c.to.isNull() ? tr("unknown") : shownOf(c.key, c.to)), true);
        if (r.changes.size() > 60) words(recordAbout_, tr("and %n more", nullptr, int(r.changes.size() - 60)), "muted");
        // What Autotune learned from it.
        if (tunehistory::who(r) == tunehistory::Who::Guard) {
            QFile f(OUTCOMES);
            const QJsonObject learned = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.read(1 << 20)).object() : QJsonObject();
            for (const auto &c : r.changes)
                if (learned.value(c.key).toObject().value("rollbacks").toInt() > 0) { words(recordAbout_, tr("Autotune remembers that this had to be taken back and is more careful with these settings."), "muted"); break; }
        }
    } else words(recordAbout_, tr("Press an entry to see what it changed."));
    recordAbout_->addStretch(1);
    if (!some || history_.at(record_).changes.isEmpty()) return;
    const bool here = history_.at(record_).boot == diagsrc::bootId();
    auto *back = key(here ? tr("Go back to before this") : tr("Open the old values"), "undo");
    back->setToolTip(tr("The values from before are put into Settings. Nothing is written before you press Apply there."));
    back->setEnabled(idle);
    connect(back, &QPushButton::clicked, this, &Page::bringBack);
    recordAbout_->addSpacing(theme::GAP_S);
    recordAbout_->addWidget(back);
}

void Page::bringBack() {
    Plan plan = planBefore(record_);
    plan.origin = Plan::User;
    if (resolve(plan).changes.isEmpty()) { say(tr("Those values are back already."), theme::FG_DIM, 10000); return; }
    stagePlan(plan, {});
}

// ── the pages of System tools ───────────────────────────────────────────────

void Page::fillHome(const QString &home, QWidget *holder) {
    auto *column = static_cast<QVBoxLayout *>(holder->layout());
    if (homeLists_.contains(home)) return;
    auto *heads = new knobs::Heads(knobs::Heads::Settings);
    auto *list = new knobs::List;
    auto *frame = panel(listPage(heads, list), 0);
    column->addWidget(frame, 1);
    homeLists_.insert(home, list);
    homeHeads_.insert(home, heads);
    heads->setMissing(table_.isEmpty(), [this] { tab_->openCalibration(false); });
    auto *bar = new Bar;
    homeBars_.insert(home, bar);
    bar->onLink([this](const QString &to) { link(to); });
    connect(bar->primary, &QPushButton::clicked, this, [this, home] {
        if (!trial_.isEmpty()) { decideTrial(true); return; }
        const Shown now = resolve(rowsPlan(home));
        const bool trial = tuneplan::needsTrial(now.changes);
        if (now.changes.isEmpty() || !blocked(now, trial).isEmpty()) return;
        const auto go = [this, home, wanted = identity(now), trial] {
            whenUnlocked([this, home, wanted, trial] {
                const Shown again = resolve(rowsPlan(home));
                const auto why = blocked(again, trial);
                if (!why.isEmpty()) say(why.toHtmlEscaped(), theme::WARN, 10000);
                else if (identity(again) != wanted) say(tr("Settings changed. Review them before applying."), theme::WARN, 10000);
                else write(again, trial, home);
            });
        };
        if (trial) askRisk(now, true, go); else go();
    });
    connect(bar->first, &QPushButton::clicked, this, [this, home] { if (trial_.isEmpty()) discard(home); else decideTrial(false); });
    connect(bar->second, &QPushButton::clicked, this, [this, home] { whenUnlocked([this, home] { tab_->setBoot(home); }); });
    column->addWidget(bar);
    for (const auto &section : std::as_const(tab_->sections_)) if (section.home == home && section.built) { arrangeHome(home); break; }
}

/// The rows of a System tools page under the names of its parts, in the order the tab made them.
void Page::arrangeHome(const QString &home) {
    knobs::List *list = homeLists_.value(home);
    if (!list) return;
    QStringList parts;
    QHash<QString, QList<QWidget *>> rows;
    for (const Row &r : std::as_const(tab_->rows_)) {
        if (r.home != home || !r.available || !rows_.contains(r.key)) continue;
        const QString part = OptimizeTab::rowPart(r.group, home, r.key);
        if (!parts.contains(part)) parts << part;
        rows[part] << rows_.value(r.key);
    }
    QList<QWidget *> order;
    for (const QString &part : std::as_const(parts)) {
        if (!part.isEmpty()) order << list->caption(part);
        order += rows.value(part);
    }
    if (order.isEmpty()) order << list->remark(QStringLiteral("none"), tr("This computer offers none of these settings.").toHtmlEscaped());
    list->arrange(order);
}

void Page::openPreset(const QString &name) {
    const QSignalBlocker guard(search_);
    search_->clear();
    preset_ = name;
    presetSignature_.clear();
    setView(View::Presets);
}

}  // namespace optimizestudio
